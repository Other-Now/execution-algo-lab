#pragma once

#include <memory>

#include "exsim/algos/schedule_algo.hpp"

namespace exsim::algos {

// Linear trajectory: trade evenly across [t0,t1]. The control every other
// algo here is measured against, and the lambda->0 limit of Almgren-Chriss
// (see almgren_chriss.hpp) -- a risk-neutral trader spreads out to minimize
// impact with no regard for timing risk, which is exactly TWAP.
inline std::function<double(Timestamp)> twap_trajectory(const ParentOrder& parent) {
    const Timestamp t0 = parent.t0, t1 = parent.t1;
    const double X = static_cast<double>(parent.qty);
    const double T = static_cast<double>(t1 - t0);
    return [t0, t1, X, T](Timestamp t) -> double {
        if (t <= t0) return X;
        if (t >= t1) return 0.0;
        return X * static_cast<double>(t1 - t) / T;
    };
}

inline std::unique_ptr<ScheduleAlgo> make_twap(ParentOrder parent) {
    auto traj = twap_trajectory(parent);
    return std::make_unique<ScheduleAlgo>(parent, std::move(traj), "TWAP");
}

}  // namespace exsim::algos
