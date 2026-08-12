// Scores three order-book signals against forward mid returns at 1 s, 5 s and
// 30 s on real LOBSTER books, with bootstrap confidence intervals -- then wires
// the best one into a child-order timing decision and measures what it is
// actually worth in fill price.
//
// The two halves matter separately. A signal can have a statistically
// bulletproof IC and still be worth nothing to an execution algo, because
// predicting the next tick is not the same as being able to trade on it once
// spread and queue position are paid. Reporting only the IC would be the more
// flattering and less useful result.

#include <cmath>
#include <cstdio>
#include <string>
#include <vector>

#include "exsim/algos/liquidity_seeking.hpp"
#include "exsim/core/market_state.hpp"
#include "exsim/replay/source.hpp"
#include "exsim/signals/signal_study.hpp"
#include "exsim/simulator.hpp"
#include "exsim/tca/tca.hpp"

#include "lobster_study.hpp"

using namespace exsim;

namespace {

constexpr Timestamp kSampleInterval = 100'000'000ULL;  // 100 ms

// Samples the book on a fixed wall-clock grid. A grid, not per-message: message
// arrival is itself informative (bursts cluster with volatility), so sampling
// per event would let the signal borrow predictive power from the clock.
struct GridSampler {
    Timestamp next{0}, t1{0};
    std::vector<double> imbalance, depth_imbalance, micro_premium, mid;

    std::vector<Level> bids, asks;

    void on_message(Timestamp t) {
        if (next == 0) next = t;
        while (next <= t && next <= t1) {
            sample();
            next += kSampleInterval;
        }
    }
    void on_add(std::uint64_t, Side, Price, Qty, Timestamp) {}
    void on_execute(std::uint64_t, Qty, Timestamp) {}
    void on_execute_with_price(std::uint64_t, Qty, Price, Timestamp) {}
    void on_cancel(std::uint64_t, Qty, Timestamp) {}
    void on_delete(std::uint64_t, Timestamp) {}
    void on_replace(std::uint64_t, std::uint64_t, Price, Qty, Timestamp) {}
    void on_trade(Side, Price, Qty, Timestamp) {}
    void on_snapshot(const std::vector<Level>& b, const std::vector<Level>& a, Timestamp) {
        bids = b;
        asks = a;
    }

    void sample() {
        if (bids.empty() || asks.empty()) return;
        MarketState m;
        m.bid = bids[0].price;
        m.ask = asks[0].price;
        m.bid_sz = bids[0].shares;
        m.ask_sz = asks[0].shares;
        if (!m.has_book()) return;

        imbalance.push_back(m.imbalance());

        // Same statistic over five levels: a deep book can be balanced at the
        // touch and lopsided behind it.
        Qty b5 = 0, a5 = 0;
        for (std::size_t i = 0; i < bids.size() && i < 5; ++i) b5 += bids[i].shares;
        for (std::size_t i = 0; i < asks.size() && i < 5; ++i) a5 += asks[i].shares;
        depth_imbalance.push_back(b5 + a5 > 0 ? static_cast<double>(b5 - a5) /
                                                    static_cast<double>(b5 + a5)
                                              : 0.0);

        // Micro-price displacement as a fraction of the spread: where inside the
        // quote the size-weighted fair value sits.
        const double spread = static_cast<double>(m.ask - m.bid);
        micro_premium.push_back(spread > 0 ? (m.micro_price() - static_cast<double>(m.mid())) / spread
                                           : 0.0);

        mid.push_back(0.5 * (static_cast<double>(m.bid) + static_cast<double>(m.ask)));
    }
};

// Forward return in bps, `lag` samples ahead. Trimmed so every series lines up
// with the same set of observations.
std::vector<double> forward_returns(const std::vector<double>& mid, std::size_t lag) {
    std::vector<double> out;
    if (mid.size() <= lag) return out;
    out.reserve(mid.size() - lag);
    for (std::size_t i = 0; i + lag < mid.size(); ++i)
        out.push_back(1e4 * std::log(mid[i + lag] / mid[i]));
    return out;
}

std::vector<double> head(const std::vector<double>& v, std::size_t n) {
    return std::vector<double>(v.begin(), v.begin() + std::min(n, v.size()));
}

}  // namespace

int main(int argc, char** argv) {
    const std::string dir = argc > 1 ? argv[1] : "data/lobster";
    const std::string results_dir = argc > 2 ? argv[2] : "results";

    if (!study::have_data(dir)) {
        study::explain_missing_data(dir);
        return 0;
    }

    const std::string out_path = results_dir + "/signal_stats.csv";
    std::FILE* f = std::fopen(out_path.c_str(), "w");
    if (!f) {
        std::fprintf(stderr, "cannot open %s\n", out_path.c_str());
        return 1;
    }
    std::fprintf(f, "symbol,signal,horizon,n,decided,ic,ic_lo,ic_hi,rank_ic,hit_rate,hit_rate_p\n");

    struct Horizon {
        const char* name;
        std::size_t lag;  // in 100 ms samples
    };
    const Horizon horizons[] = {{"1s", 10}, {"5s", 50}, {"30s", 300}};

    std::printf("%-6s %-16s %-5s %9s %8s %17s %8s %8s %9s\n", "sym", "signal", "hz", "n", "IC",
                "IC 95% CI", "rankIC", "hit", "p");
    for (const auto& sym : study::symbols()) {
        const auto src = replay::Source::lobster(dir, sym);
        const auto range = replay::scan_time_range(src);

        GridSampler s;
        s.t1 = range.last;
        src.replay(s);

        for (const auto& hz : horizons) {
            const auto fwd = forward_returns(s.mid, hz.lag);
            if (fwd.empty()) continue;
            const std::size_t n = fwd.size();

            const std::pair<const char*, const std::vector<double>*> sigs[] = {
                {"imbalance_L1", &s.imbalance},
                {"imbalance_L5", &s.depth_imbalance},
                {"microprice_prem", &s.micro_premium},
            };
            for (const auto& [name, series] : sigs) {
                // Block length = the forward horizon, so the overlap that makes
                // consecutive observations dependent stays inside one block.
                const auto st = signals::score_signal(name, hz.name, head(*series, n), fwd, hz.lag);
                std::printf("%-6s %-16s %-5s %9zu %+8.4f  [%+.4f,%+.4f] %+8.4f %8.3f %9.2e\n",
                            sym.c_str(), st.signal.c_str(), st.horizon.c_str(), st.n, st.ic,
                            st.ic_lo, st.ic_hi, st.rank_ic, st.hit_rate, st.hit_rate_p);
                std::fprintf(f, "%s,%s,%s,%zu,%zu,%.6f,%.6f,%.6f,%.6f,%.6f,%.6g\n", sym.c_str(),
                             st.signal.c_str(), st.horizon.c_str(), st.n, st.decided, st.ic,
                             st.ic_lo, st.ic_hi, st.rank_ic, st.hit_rate, st.hit_rate_p);
            }
        }
    }
    std::fclose(f);
    std::printf("\nwrote %s\n\n", out_path.c_str());

    // --- What the signal is worth in fill price -----------------------------
    //
    // Paired: same symbol, same window, same side, same size, the only
    // difference being whether the imbalance gate is allowed to trigger a
    // crossing. Pairing is what makes this a measurement rather than a
    // comparison of two different half-hours of the market.
    // Deliberately not signal_value.csv: bench/experiments.cpp already owns that
    // name on the synthetic path, with a different (metric,value) schema.
    const std::string val_path = results_dir + "/signal_trading_value.csv";
    std::FILE* fv = std::fopen(val_path.c_str(), "w");
    if (fv) std::fprintf(fv, "symbol,window,side,is_bps_no_signal,is_bps_signal,delta_bps\n");

    std::vector<double> without, with;
    for (const auto& sym : study::symbols()) {
        const auto src = replay::Source::lobster(dir, sym);
        const auto range = replay::scan_time_range(src);
        const auto full_day = tca::compute_full_day_vwap(src.tape_only());

        for (const auto& w : study::windows(range, 30)) {
            const auto ws = study::window_stats(src, w);
            if (ws.volume <= 0) continue;
            const auto qty = static_cast<Qty>(0.05 * static_cast<double>(ws.volume));
            if (qty <= 0) continue;

            for (Side side : {Side::kBuy, Side::kSell}) {
                double is_bps[2] = {0, 0};
                bool ok = true;
                for (int variant = 0; variant < 2; ++variant) {
                    ParentOrder parent{side, qty, w.t0, w.t1};
                    algos::LiquiditySeekingAlgo::Params p;
                    p.use_signal = (variant == 1);
                    algos::LiquiditySeekingAlgo algo(parent, p);
                    SimConfig cfg;
                    cfg.tick_interval = 1000000000ULL;
                    Simulator sim(parent, algo, cfg);
                    sim.run(src);
                    const auto rep = tca::make_report(algo.name(), parent, sim.blotter(),
                                                      sim.arrival_mid(), sim.interval_vwap(),
                                                      full_day.vwap(), sim.participation_volume());
                    if (rep.filled_qty <= 0) {
                        ok = false;
                        break;
                    }
                    is_bps[variant] = rep.implementation_shortfall_bps;
                }
                if (!ok) continue;
                without.push_back(is_bps[0]);
                with.push_back(is_bps[1]);
                if (fv)
                    std::fprintf(fv, "%s,%d,%s,%.6f,%.6f,%.6f\n", sym.c_str(), w.index,
                                 side == Side::kBuy ? "buy" : "sell", is_bps[0], is_bps[1],
                                 is_bps[0] - is_bps[1]);
            }
        }
    }
    if (fv) std::fclose(fv);

    const auto s_without = study::summarize(without);
    const auto s_with = study::summarize(with);
    // Positive delta = the signal saved money (shortfall is signed so that lower
    // is better for both sides).
    std::vector<double> delta(without.size());
    for (std::size_t i = 0; i < without.size(); ++i) delta[i] = without[i] - with[i];
    const auto s_delta = study::summarize(delta);
    const double t = study::paired_t(without, with);

    std::printf("liquidity-seeking, imbalance gate off vs on (paired, n=%zu):\n", without.size());
    std::printf("  shortfall off  : %+7.3f bps (se %.3f)\n", s_without.mean, s_without.stderr_);
    std::printf("  shortfall on   : %+7.3f bps (se %.3f)\n", s_with.mean, s_with.stderr_);
    std::printf("  saving         : %+7.3f bps (se %.3f)  paired t = %+.2f\n", s_delta.mean,
                s_delta.stderr_, t);
    std::printf("wrote %s\n", val_path.c_str());
    return 0;
}
