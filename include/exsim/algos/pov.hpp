#pragma once

#include <algorithm>
#include <cmath>

#include "exsim/core/parent_order.hpp"

namespace exsim::algos {

// Participation-of-volume / liquidity-seeking. Reactive, not a pre-set
// schedule: each tick it targets rho * (market volume since last tick),
// capped at what's left of the parent, and sends it in as a marketable
// child order. When `use_signal` is set, order-book imbalance modulates HOW
// MUCH of that target to send this tick: a signal predicting a move in our
// favor (e.g. a buyer sees the signal pointing up) scales participation up
// -- act before the price gets worse -- and a signal against us scales it
// down, deferring to a later tick instead.
//
// Honest simplification: this modulates size/timing, not order type. An
// earlier version tried "aggressive when favorable, passive otherwise," but
// this sim only models a single working passive order with no re-peg/cancel
// timeout (see fill/matching.hpp): in a trending book a passive order can
// get stranded behind the touch and only unwind in the final forced-complete
// dump at t1, which swamps whatever the signal saved. Modulating size keeps
// every fill marketable (same order-type as the no-signal baseline), so the
// comparison isolates the signal's timing value instead of conflating it
// with that missing order-management feature.
class PovAlgo : public ExecutionAlgo {
public:
    PovAlgo(ParentOrder parent, double rho, bool use_signal, double imbalance_threshold)
        : parent_(parent), rho_(rho), use_signal_(use_signal), imbalance_threshold_(imbalance_threshold) {}

    std::vector<ChildOrder> on_tick(const MarketState& m, const ExecState& s) override {
        if (s.remaining <= 0) return {};
        if (s.t_now >= s.t1) return {ChildOrder{ChildAction::kMarketable, s.remaining, 0}};
        if (!m.has_book()) return {};

        double mult = 1.0;
        if (use_signal_) {
            const double imb = m.imbalance();
            const double favorable = (parent_.side == Side::kBuy) ? imb : -imb;
            // Dead zone: a weak/ambiguous signal changes nothing. Past the
            // threshold, favorable in [-1,1] -> mult in [0.2, 2.0] -- trade
            // up to 2x target when the signal strongly favors us, down to a
            // fifth when it strongly doesn't, symmetric around unmodulated 1x.
            if (std::abs(favorable) > imbalance_threshold_) mult = std::clamp(1.0 + favorable, 0.2, 2.0);
        }

        Qty target = static_cast<Qty>(
            std::llround(mult * rho_ * static_cast<double>(m.volume_since_last_tick)));
        target = std::clamp<Qty>(target, 0, s.remaining);
        if (target <= 0) return {};
        return {ChildOrder{ChildAction::kMarketable, target, 0}};
    }

    const char* name() const override { return use_signal_ ? "POV+signal" : "POV"; }

private:
    ParentOrder parent_;
    double rho_;
    bool use_signal_;
    double imbalance_threshold_;
};

}  // namespace exsim::algos
