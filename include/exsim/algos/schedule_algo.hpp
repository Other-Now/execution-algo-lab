#pragma once

#include <algorithm>
#include <cmath>
#include <functional>
#include <string>
#include <vector>

#include "exsim/core/parent_order.hpp"

namespace exsim::algos {

// Shared driver for any algo expressible as a pre-committed trajectory
// x(t) = target shares REMAINING at time t (x(t0)=X, x(t1)=0, monotonic
// decreasing). TWAP, VWAP, and Almgren-Chriss are all just different x(t);
// this class turns x(t) into marketable catch-up child orders each tick.
// POV is deliberately NOT built on this -- it's reactive to realized volume,
// not a pre-set schedule (see pov.hpp).
class ScheduleAlgo : public ExecutionAlgo {
public:
    ScheduleAlgo(ParentOrder parent, std::function<double(Timestamp)> trajectory, std::string name)
        : parent_(parent), trajectory_(std::move(trajectory)), name_(std::move(name)) {}

    std::vector<ChildOrder> on_tick(const MarketState&, const ExecState& s) override {
        if (s.remaining <= 0) return {};

        Qty to_trade;
        if (s.t_now >= s.t1) {
            to_trade = s.remaining;  // force-complete at horizon end
        } else {
            const double target_remaining = std::clamp(trajectory_(s.t_now), 0.0,
                                                        static_cast<double>(parent_.qty));
            const Qty target_traded =
                parent_.qty - static_cast<Qty>(std::llround(target_remaining));
            const Qty already_traded = parent_.qty - s.remaining;
            to_trade = target_traded - already_traded;
        }
        to_trade = std::clamp<Qty>(to_trade, 0, s.remaining);
        if (to_trade <= 0) return {};
        return {ChildOrder{ChildAction::kMarketable, to_trade, 0}};
    }

    const char* name() const override { return name_.c_str(); }

private:
    ParentOrder parent_;
    std::function<double(Timestamp)> trajectory_;
    std::string name_;
};

}  // namespace exsim::algos
