#pragma once

// Scaffolding shared by the three real-data studies (calibrate_impact,
// signal_study, tca_panel): which symbols, how a session is cut into windows,
// and the per-window statistics they all condition on.
//
// All three must degrade cleanly when data/lobster/ is absent -- the sample is
// fetched, never redistributed (tools/fetch_lobster.py) -- so CI can build and
// run them on a clone with no download and still get exit 0.

#include <cmath>
#include <cstdio>
#include <string>
#include <vector>

#include "exsim/core/market_state.hpp"
#include "exsim/replay/source.hpp"

namespace exsim::study {

inline const std::vector<std::string>& symbols() {
    static const std::vector<std::string> s = {"AAPL", "AMZN", "GOOG", "INTC", "MSFT"};
    return s;
}

inline bool file_exists(const std::string& path) {
    std::FILE* f = std::fopen(path.c_str(), "rb");
    if (!f) return false;
    std::fclose(f);
    return true;
}

// True when every symbol has both of its files. Anything less and the studies
// print how to get them and exit 0 rather than half-running on a partial panel.
inline bool have_data(const std::string& dir) {
    for (const auto& s : symbols()) {
        const auto src = replay::Source::lobster(dir, s);
        if (!file_exists(src.message_path()) || !file_exists(src.orderbook_path())) return false;
    }
    return true;
}

inline void explain_missing_data(const std::string& dir) {
    std::printf("no LOBSTER sample under %s -- nothing to study.\n", dir.c_str());
    std::printf("  fetch it with:  python tools/fetch_lobster.py --dest %s\n", dir.c_str());
    std::printf("  (free academic sample, ~470 MB; it is not redistributed in this repo)\n");
}

struct Window {
    Timestamp t0{0}, t1{0};
    int index{0};
};

// Non-overlapping windows of `minutes`, skipping the first and last one of the
// session. The open is a different liquidity regime and the close is dominated
// by the closing auction -- on this sample the last 30 minutes carry 22-28% of
// the day's volume -- so including them would let two outlier windows drive
// every average.
inline std::vector<Window> windows(const replay::TimeRange& range, int minutes) {
    std::vector<Window> out;
    const Timestamp len = static_cast<Timestamp>(minutes) * 60ULL * 1000000000ULL;
    if (range.last <= range.first || len == 0) return out;
    const auto n = static_cast<int>((range.last - range.first) / len);
    for (int i = 1; i + 1 < n; ++i) {
        Window w;
        w.index = i;
        w.t0 = range.first + static_cast<Timestamp>(i) * len;
        w.t1 = w.t0 + len;
        out.push_back(w);
    }
    return out;
}

// What a window looked like, independent of any order sent into it: how much
// traded, where the mid started, and how much it moved. The impact fits need
// volume (to size a participation rate) and volatility (the square-root law's
// scale factor); the TCA panel needs the same volume to size its parents.
struct WindowStats {
    Qty volume{0};
    Price arrival_mid{0};
    double sigma_bps{0.0};  // realized volatility of the mid ACROSS the window
    std::size_t samples{0};
};

namespace detail {
class WindowStatsHandler {
public:
    WindowStatsHandler(Timestamp t0, Timestamp t1, Timestamp sample_interval, WindowStats* out)
        : t0_(t0), t1_(t1), interval_(sample_interval), next_(t0), out_(out) {}

    void on_message(Timestamp t) {
        while (next_ <= t && next_ <= t1_) {
            sample();
            next_ += interval_;
        }
    }
    void on_add(std::uint64_t, Side, Price, Qty, Timestamp) {}
    void on_execute(std::uint64_t, Qty, Timestamp) {}
    void on_execute_with_price(std::uint64_t, Qty, Price, Timestamp) {}
    void on_cancel(std::uint64_t, Qty, Timestamp) {}
    void on_delete(std::uint64_t, Timestamp) {}
    void on_replace(std::uint64_t, std::uint64_t, Price, Qty, Timestamp) {}
    void on_trade(Side, Price, Qty qty, Timestamp t) {
        if (t >= t0_ && t <= t1_ && qty > 0) out_->volume += qty;
    }
    void on_snapshot(const std::vector<Level>& bids, const std::vector<Level>& asks, Timestamp) {
        bid_ = bids.empty() ? 0 : bids[0].price;
        ask_ = asks.empty() ? 0 : asks[0].price;
    }

    // Per-sample return variance scaled up to the whole window: the square-root
    // law wants "volatility over the execution horizon", not per-second.
    void finish() {
        if (n_ < 2) return;
        const double var = m2_ / static_cast<double>(n_ - 1);
        out_->sigma_bps = std::sqrt(var) * std::sqrt(static_cast<double>(n_));
        out_->samples = n_;
    }

private:
    void sample() {
        if (bid_ <= 0 || ask_ <= 0) return;
        const double mid = 0.5 * (static_cast<double>(bid_) + static_cast<double>(ask_));
        if (out_->arrival_mid == 0) out_->arrival_mid = static_cast<Price>(mid);
        if (prev_mid_ > 0.0) {
            // Welford on log-returns in bps.
            const double r = 1e4 * std::log(mid / prev_mid_);
            ++n_;
            const double delta = r - mean_;
            mean_ += delta / static_cast<double>(n_);
            m2_ += delta * (r - mean_);
        }
        prev_mid_ = mid;
    }

    Timestamp t0_, t1_, interval_, next_;
    WindowStats* out_;
    Price bid_{0}, ask_{0};
    double prev_mid_{0.0}, mean_{0.0}, m2_{0.0};
    std::size_t n_{0};
};
}  // namespace detail

inline WindowStats window_stats(const replay::Source& src, const Window& w,
                                Timestamp sample_interval = 1000000000ULL) {
    WindowStats out;
    detail::WindowStatsHandler h(w.t0, w.t1, sample_interval, &out);
    src.replay_window(h, w.t0, w.t1);
    h.finish();
    return out;
}

// Mean, standard error and a paired t-statistic -- the summary every panel row
// gets, so that "algo A beat algo B" is reported with the spread it was
// measured over rather than as a bare difference of two averages.
struct Summary {
    double mean{0.0};
    double stderr_{0.0};
    std::size_t n{0};
};

inline Summary summarize(const std::vector<double>& v) {
    Summary s;
    s.n = v.size();
    if (v.empty()) return s;
    for (double x : v) s.mean += x;
    s.mean /= static_cast<double>(v.size());
    if (v.size() < 2) return s;
    double m2 = 0.0;
    for (double x : v) m2 += (x - s.mean) * (x - s.mean);
    s.stderr_ = std::sqrt(m2 / static_cast<double>(v.size() - 1) / static_cast<double>(v.size()));
    return s;
}

// t-statistic of the mean difference of paired observations (same window, same
// symbol, same side -- so the market's own drift cancels instead of being
// mistaken for skill).
inline double paired_t(const std::vector<double>& a, const std::vector<double>& b) {
    const std::size_t n = std::min(a.size(), b.size());
    if (n < 2) return 0.0;
    std::vector<double> d(n);
    for (std::size_t i = 0; i < n; ++i) d[i] = a[i] - b[i];
    const auto s = summarize(d);
    return s.stderr_ > 0.0 ? s.mean / s.stderr_ : 0.0;
}

}  // namespace exsim::study
