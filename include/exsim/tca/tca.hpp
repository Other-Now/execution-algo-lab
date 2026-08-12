#pragma once

#include <cstdio>
#include <string>

#include "exsim/core/blotter.hpp"
#include "exsim/core/parent_order.hpp"
#include "exsim/replay/book.hpp"
#include "exsim/replay/feed.hpp"
#include "exsim/replay/source.hpp"

namespace exsim::tca {

// Total market volume/notional over an entire replay file, independent of
// any parent order's [t0,t1] -- the "full-day VWAP" benchmark. (For a single
// synthetic trading file, "full day" just means the whole file.)
struct MarketVwap {
    Qty qty{0};
    double notional{0.0};
    double vwap() const { return qty > 0 ? notional / static_cast<double>(qty) : 0.0; }
};

namespace detail {
// Maintains a book purely so plain 'E' executions can be priced. An 'E'
// message carries no price on the wire -- the trade happened at the resting
// order's price, which only the book knows. Skipping them instead would drop
// real traded volume out of the benchmark: 'E' is the *ordinary* execution
// message on a real NASDAQ feed ('C' is only for the non-standard price
// case), so a VWAP built from 'C' + 'P' alone would be badly wrong. This
// mirrors how Simulator prices the same events for its interval VWAP, so the
// two benchmarks stay consistent with each other.
struct MarketVwapHandler {
    MarketVwap* out{nullptr};
    replay::Book book;

    void accumulate(Price px, Qty shares) {
        if (px <= 0 || shares <= 0) return;
        out->qty += shares;
        out->notional += static_cast<double>(px) * static_cast<double>(shares);
    }

    void on_message(Timestamp) {}
    void on_add(std::uint64_t ref, Side side, Price price, Qty shares, Timestamp) {
        book.add(side, price, shares, ref);
    }
    void on_execute(std::uint64_t ref, Qty shares, Timestamp) {
        const auto touch = book.reduce(ref, shares);
        if (touch.ok) accumulate(touch.price, touch.qty);
    }
    void on_execute_with_price(std::uint64_t ref, Qty shares, Price px, Timestamp) {
        const auto touch = book.reduce(ref, shares);
        accumulate(px, touch.ok ? touch.qty : shares);
    }
    // Cancels/deletes/replaces remove liquidity without trading -- they must
    // be applied to keep the book (and so 'E' pricing) correct, but they
    // contribute no volume.
    void on_cancel(std::uint64_t ref, Qty shares, Timestamp) { book.reduce(ref, shares); }
    void on_delete(std::uint64_t ref, Timestamp) { book.remove(ref); }
    void on_replace(std::uint64_t old_ref, std::uint64_t new_ref, Price price, Qty shares, Timestamp) {
        book.replace(old_ref, new_ref, price, shares);
    }
    void on_trade(Side, Price price, Qty shares, Timestamp) { accumulate(price, shares); }
};
}  // namespace detail

inline MarketVwap compute_full_day_vwap(const std::string& path) {
    MarketVwap out;
    detail::MarketVwapHandler h;
    h.out = &out;
    replay::replay_file(path, h);
    return out;
}

// Same, over either feed. On the LOBSTER path every execution -- visible,
// hidden and cross -- arrives through on_trade already priced, so the book
// maintained above simply goes unused there.
inline MarketVwap compute_full_day_vwap(const replay::Source& src) {
    MarketVwap out;
    detail::MarketVwapHandler h;
    h.out = &out;
    src.replay(h);
    return out;
}

// Same, over an in-memory ITCH buffer (mirrors Simulator::run's overload).
inline MarketVwap compute_full_day_vwap(const unsigned char* data, std::size_t size) {
    MarketVwap out;
    detail::MarketVwapHandler h;
    h.out = &out;
    replay::replay_walk(data, size, h);
    return out;
}

// One parent-order run's TCA numbers, in bps vs. arrival mid unless noted.
struct Report {
    std::string algo_name;
    Qty parent_qty{0};
    Qty filled_qty{0};
    double avg_fill_price{0.0};
    double arrival_mid{0.0};

    double implementation_shortfall_bps{0.0};
    double vs_interval_vwap_bps{0.0};
    double vs_full_day_vwap_bps{0.0};
    double participation_rate{0.0};  // filled_qty / market_volume_total over [t0,t1]

    // Cost decomposition, in bps of arrival notional, summing exactly to
    // implementation_shortfall_bps (see Fill::mid_at_fill / impact_offset_at_fill).
    double spread_temp_impact_bps{0.0};
    double permanent_impact_bps{0.0};
    double timing_drift_bps{0.0};
};

inline double signed_bps(Side side, double a, double b, double denom) {
    if (denom <= 0.0) return 0.0;
    const double diff = (side == Side::kBuy) ? (a - b) : (b - a);
    return diff / denom * 1e4;
}

inline Report make_report(const std::string& algo_name, const ParentOrder& parent,
                          const Blotter& blotter, Price arrival_mid, double interval_vwap,
                          double full_day_vwap, Qty market_volume_total) {
    Report r;
    r.algo_name = algo_name;
    r.parent_qty = parent.qty;
    r.filled_qty = blotter.filled_qty();
    r.avg_fill_price = blotter.avg_price() / kPriceScale;  // avg_price() is in raw price ticks
    r.arrival_mid = to_dollars(arrival_mid);

    const double arrival_d = to_dollars(arrival_mid);
    if (r.filled_qty > 0) {
        r.implementation_shortfall_bps = signed_bps(parent.side, r.avg_fill_price, arrival_d, arrival_d);
        r.vs_interval_vwap_bps =
            signed_bps(parent.side, r.avg_fill_price, interval_vwap / kPriceScale, arrival_d);
        r.vs_full_day_vwap_bps =
            signed_bps(parent.side, r.avg_fill_price, full_day_vwap / kPriceScale, arrival_d);
    }
    r.participation_rate =
        market_volume_total > 0 ? static_cast<double>(r.filled_qty) / static_cast<double>(market_volume_total)
                                 : 0.0;

    if (arrival_mid > 0 && r.filled_qty > 0) {
        double spread_notional = 0.0, perm_notional = 0.0, timing_notional = 0.0;
        for (const auto& f : blotter.fills()) {
            const double sign = (parent.side == Side::kBuy) ? 1.0 : -1.0;
            const double qty = static_cast<double>(f.qty);
            spread_notional += sign * static_cast<double>(f.price - f.mid_at_fill) * qty;
            perm_notional += sign * static_cast<double>(f.impact_offset_at_fill) * qty;
            const double exogenous_mid = static_cast<double>(f.mid_at_fill - f.impact_offset_at_fill);
            timing_notional += sign * (exogenous_mid - static_cast<double>(arrival_mid)) * qty;
        }
        const double denom = arrival_d * static_cast<double>(r.filled_qty) * kPriceScale;
        r.spread_temp_impact_bps = denom > 0 ? spread_notional / denom * 1e4 : 0.0;
        r.permanent_impact_bps = denom > 0 ? perm_notional / denom * 1e4 : 0.0;
        r.timing_drift_bps = denom > 0 ? timing_notional / denom * 1e4 : 0.0;
    }
    return r;
}

inline void print_report(const Report& r) {
    std::printf("=== TCA: %s ===\n", r.algo_name.c_str());
    std::printf("  parent qty          : %lld\n", static_cast<long long>(r.parent_qty));
    std::printf("  filled qty          : %lld (%.1f%%)\n", static_cast<long long>(r.filled_qty),
               r.parent_qty > 0 ? 100.0 * r.filled_qty / r.parent_qty : 0.0);
    std::printf("  arrival mid         : %.4f\n", r.arrival_mid);
    std::printf("  avg fill price      : %.4f\n", r.avg_fill_price);
    std::printf("  implementation shortfall : %+.2f bps\n", r.implementation_shortfall_bps);
    std::printf("  vs interval VWAP    : %+.2f bps\n", r.vs_interval_vwap_bps);
    std::printf("  vs full-day VWAP    : %+.2f bps\n", r.vs_full_day_vwap_bps);
    std::printf("  participation rate  : %.2f%%\n", 100.0 * r.participation_rate);
    std::printf("  cost decomposition (bps): spread+temp %.2f | permanent %.2f | timing/drift %.2f\n",
               r.spread_temp_impact_bps, r.permanent_impact_bps, r.timing_drift_bps);
}

inline void write_csv_row(std::FILE* f, const Report& r) {
    std::fprintf(f, "%s,%lld,%lld,%.6f,%.6f,%.4f,%.4f,%.4f,%.6f,%.4f,%.4f,%.4f\n", r.algo_name.c_str(),
                static_cast<long long>(r.parent_qty), static_cast<long long>(r.filled_qty), r.arrival_mid,
                r.avg_fill_price, r.implementation_shortfall_bps, r.vs_interval_vwap_bps,
                r.vs_full_day_vwap_bps, r.participation_rate, r.spread_temp_impact_bps,
                r.permanent_impact_bps, r.timing_drift_bps);
}

inline void write_csv_header(std::FILE* f) {
    std::fprintf(f,
                "algo,parent_qty,filled_qty,arrival_mid,avg_fill_price,is_bps,vs_interval_vwap_bps,"
                "vs_full_day_vwap_bps,participation_rate,spread_temp_impact_bps,permanent_impact_bps,"
                "timing_drift_bps\n");
}

}  // namespace exsim::tca
