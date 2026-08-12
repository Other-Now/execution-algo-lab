#pragma once

#include <algorithm>
#include <memory>
#include <string>
#include <vector>

#include "exsim/algos/schedule_algo.hpp"
#include "exsim/replay/feed.hpp"
#include "exsim/replay/source.hpp"

namespace exsim::algos {

// Intraday volume curve, bucketed over [t0,t1]. Built by a first pass over
// the replay file counting executed + trade-print shares per bucket.
//
// Honest simplification: a real VWAP algo predicts today's volume curve from
// a PRIOR day (or an online estimator); it doesn't get to see today's actual
// volume in advance. Here there's only one synthetic trading file, so this
// profile is built from the same day's realized volume -- a standard
// backtesting shortcut ("perfect volume forecast"), not a claim that this
// algo is causal. It isolates "trade proportional to volume shape" from
// "volume forecasting error," which is a separate, harder problem.
class VolumeProfile {
public:
    VolumeProfile(Timestamp t0, Timestamp t1, int n_buckets)
        : t0_(t0), t1_(t1), n_(n_buckets), bucket_vol_(static_cast<std::size_t>(n_buckets), 0.0) {}

    void add(Timestamp t, Qty qty) {
        if (t < t0_ || t >= t1_ || qty <= 0) return;
        bucket_vol_[bucket_index(t)] += static_cast<double>(qty);
    }

    void finalize() {
        cum_.assign(static_cast<std::size_t>(n_) + 1, 0.0);
        for (int i = 0; i < n_; ++i) cum_[i + 1] = cum_[i] + bucket_vol_[i];
        total_ = cum_.back();
    }

    // Cumulative fraction of the day's volume traded by time t, in [0,1].
    double cum_fraction(Timestamp t) const {
        if (t <= t0_) return 0.0;
        if (t >= t1_) return 1.0;
        if (total_ <= 0.0) return static_cast<double>(t - t0_) / static_cast<double>(t1_ - t0_);
        const int b = bucket_index(t);
        const Timestamp bucket_len = (t1_ - t0_) / static_cast<Timestamp>(n_);
        const Timestamp bucket_start = t0_ + static_cast<Timestamp>(b) * bucket_len;
        const double frac_in_bucket =
            bucket_vol_[b] > 0.0
                ? static_cast<double>(t - bucket_start) / static_cast<double>(bucket_len)
                : 0.0;
        return (cum_[b] + frac_in_bucket * bucket_vol_[b]) / total_;
    }

    double total_volume() const { return total_; }

    // Per-bucket shares, in bucket order. The cross-sectional curve fit
    // (algos/volume_curve.hpp) normalizes these into a shape it can pool across
    // symbols.
    const std::vector<double>& buckets() const { return bucket_vol_; }
    int n_buckets() const { return n_; }

private:
    int bucket_index(Timestamp t) const {
        const Timestamp bucket_len = (t1_ - t0_) / static_cast<Timestamp>(n_);
        if (bucket_len == 0) return 0;
        int b = static_cast<int>((t - t0_) / bucket_len);
        return std::clamp(b, 0, n_ - 1);
    }

    Timestamp t0_, t1_;
    int n_;
    std::vector<double> bucket_vol_;
    std::vector<double> cum_;
    double total_{0.0};
};

namespace detail {
struct VolumeProfileHandler {
    VolumeProfile* profile;
    void on_message(Timestamp) {}
    void on_add(std::uint64_t, Side, Price, Qty, Timestamp) {}
    void on_execute(std::uint64_t, Qty shares, Timestamp t) { profile->add(t, shares); }
    void on_execute_with_price(std::uint64_t, Qty shares, Price, Timestamp t) { profile->add(t, shares); }
    void on_cancel(std::uint64_t, Qty, Timestamp) {}
    void on_delete(std::uint64_t, Timestamp) {}
    void on_replace(std::uint64_t, std::uint64_t, Price, Qty, Timestamp) {}
    void on_trade(Side, Price, Qty shares, Timestamp t) { profile->add(t, shares); }
};
}  // namespace detail

inline VolumeProfile build_volume_profile(const std::string& path, Timestamp t0, Timestamp t1,
                                          int n_buckets) {
    VolumeProfile profile(t0, t1, n_buckets);
    detail::VolumeProfileHandler h{&profile};
    replay::replay_file(path, h);
    profile.finalize();
    return profile;
}

// Same, over either feed. The profile only accumulates inside [t0,t1], so the
// replay is restricted to the same span.
inline VolumeProfile build_volume_profile(const replay::Source& src, Timestamp t0, Timestamp t1,
                                          int n_buckets) {
    VolumeProfile profile(t0, t1, n_buckets);
    detail::VolumeProfileHandler h{&profile};
    src.replay_window(h, t0, t1);
    profile.finalize();
    return profile;
}

inline std::unique_ptr<ScheduleAlgo> make_vwap(ParentOrder parent, VolumeProfile profile) {
    const double X = static_cast<double>(parent.qty);
    // Captured by value: the trajectory closure must outlive this call.
    auto traj = [X, profile](Timestamp t) -> double { return X * (1.0 - profile.cum_fraction(t)); };
    return std::make_unique<ScheduleAlgo>(parent, std::move(traj), "VWAP");
}

}  // namespace exsim::algos
