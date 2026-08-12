#pragma once

#include <algorithm>
#include <cmath>
#include <vector>

#include "exsim/core/parent_order.hpp"

namespace exsim::algos {

// Liquidity-seeking: rest passively at the near touch by default, and cross the
// spread only when the book says the liquidity is worth taking or that waiting
// is about to get expensive.
//
// The other four algos here are all takers -- TWAP/VWAP/AC follow a schedule and
// POV chases realized volume, but every one of them pays the spread on every
// child order. This one tries to EARN the spread, and the interesting part is
// the escalation rule, because a passive order that never fills is just a
// slower, riskier way of trading at the close.
//
//   cross if  the far touch is unusually deep for this name            (1)
//        and ( adverse imbalance > adverse_theta                       (2a)
//           or behind schedule by > urgency_frac of the parent         (2b)
//           or the resting order has waited longer than max_rest )     (2c)
//   else rest at the near touch, re-pegging when the touch moves away
//
// (1) is the "liquidity-seeking" half: only take when there is enough displayed
// size to fill the clip at the touch, so we lift one price level instead of
// walking three. (2a) is the signal half -- book imbalance pointing against us
// means the price is about to leave, so the spread is now the cheaper cost.
// (2b) and (2c) are the safety valves that stop passive posting from turning
// into a giant forced trade at t1.
//
// Sign convention for (2a): MarketState::imbalance() is positive when the bid
// holds more size, which predicts an uptick. An uptick is adverse for a BUYER
// and favourable for a seller, hence the flip on side.
class LiquiditySeekingAlgo : public ExecutionAlgo {
public:
    struct Params {
        // Child-order size, as a fraction of the parent. 2% -> 50 clips.
        double clip_frac{0.02};
        // How deep the far touch must be, as a multiple of its own recent
        // average, before it counts as liquidity worth seeking.
        //
        // Measuring against the name's own recent depth rather than against our
        // clip is what makes this portable across the panel: AAPL in 2012 shows
        // 100-300 shares at the touch while INTC shows thousands, so any fixed
        // share threshold is either unsatisfiable on one name or meaningless on
        // the other. A first attempt gated on `far_size >= clip` and, on AAPL,
        // never once let the imbalance signal act -- every crossing it allowed
        // was already forced by the schedule.
        double depth_mult{1.5};
        // ...and its averaging window, in ticks.
        double depth_halflife_ticks{100.0};
        // Imbalance against us, in [0,1], past which we stop waiting.
        double adverse_theta{0.20};
        // Fall this far behind a linear schedule (as a fraction of the parent)
        // and cross regardless of what the book looks like. This is a safety
        // valve, not the steady state -- set it too tight and it latches on
        // permanently, which silently turns the algo into a pure taker and
        // makes the signal gate below dead code.
        double urgency_frac{0.25};
        // Give up on a resting order after this long and take instead.
        Timestamp max_rest{5'000'000'000ULL};  // 5 s
        // Set false to disable (2a) alone, which is what isolates the signal's
        // contribution from the rest of the policy in the TCA panel.
        bool use_signal{true};
    };

    // Which gate actually drove each crossing decision. Reported by the TCA
    // panel: an algo whose escalations are 100% "late" is a schedule follower
    // wearing a liquidity-seeking hat, and this is how that shows up.
    struct Stats {
        long ticks{0};
        long posted{0};
        long crossed{0};
        long crossed_signal{0};   // (2a) fired, and it was the only reason
        long crossed_late{0};     // (2b)
        long crossed_stale{0};    // (2c)
        long blocked_no_depth{0}; // wanted to cross, but (1) said no
    };
    const Stats& stats() const { return stats_; }

    LiquiditySeekingAlgo(ParentOrder parent, Params p) : parent_(parent), p_(p) {}

    std::vector<ChildOrder> on_tick(const MarketState& m, const ExecState& s) override {
        if (s.remaining <= 0) return {};

        // Horizon reached: cancel anything resting and take the remainder. The
        // cancel matters -- leaving it working would let it fill on top of the
        // marketable order and over-fill the parent.
        if (s.t_now >= s.t1) {
            return {ChildOrder{ChildAction::kCancel, 0, 0},
                    ChildOrder{ChildAction::kMarketable, s.remaining, 0}};
        }
        if (!m.has_book()) return {};

        const bool buying = parent_.side == Side::kBuy;
        const Price near_touch = buying ? m.bid : m.ask;
        const Qty far_size = buying ? m.ask_sz : m.bid_sz;

        const Qty clip = std::clamp<Qty>(
            static_cast<Qty>(std::llround(p_.clip_frac * static_cast<double>(parent_.qty))), 1,
            s.remaining);

        // Linear reference schedule, purely as a "how late am I?" yardstick --
        // this algo does not otherwise follow a trajectory.
        const double elapsed = (s.t1 > s.t0)
                                   ? static_cast<double>(s.t_now - s.t0) /
                                         static_cast<double>(s.t1 - s.t0)
                                   : 1.0;
        const double target_traded = elapsed * static_cast<double>(parent_.qty);
        const double already_traded = static_cast<double>(parent_.qty - s.remaining);
        const double behind = target_traded - already_traded;

        const double adverse = buying ? m.imbalance() : -m.imbalance();

        // Recent average far-touch depth, updated every tick so the gate below
        // tracks the name's own regime rather than a hard-coded share count.
        const double alpha = 1.0 - std::pow(0.5, 1.0 / std::max(1.0, p_.depth_halflife_ticks));
        if (far_size > 0) {
            depth_ewma_ = depth_ewma_ > 0.0
                              ? (1.0 - alpha) * depth_ewma_ + alpha * static_cast<double>(far_size)
                              : static_cast<double>(far_size);
        }

        // Cross when the touch is unusually deep for this name, or when it can
        // simply absorb the whole clip outright.
        const bool depth_ok = depth_ewma_ > 0.0 &&
                              (static_cast<double>(far_size) >= p_.depth_mult * depth_ewma_ ||
                               far_size >= clip);
        const bool signalled = p_.use_signal && adverse > p_.adverse_theta;
        const bool late = behind > p_.urgency_frac * static_cast<double>(parent_.qty);
        const bool stale = s.working.active && s.t_now > s.working.posted_t &&
                           (s.t_now - s.working.posted_t) > p_.max_rest;

        ++stats_.ticks;
        if (signalled || late || stale) {
            if (!depth_ok) {
                ++stats_.blocked_no_depth;
            } else {
                // Take no more than is actually displayed at the touch: that is
                // the whole point of waiting for (1), and it keeps one child
                // order from sweeping several levels.
                const Qty take = std::min({clip, far_size, s.remaining});
                if (take > 0) {
                    ++stats_.crossed;
                    if (late) ++stats_.crossed_late;
                    if (stale) ++stats_.crossed_stale;
                    if (signalled && !late && !stale) ++stats_.crossed_signal;
                    return {ChildOrder{ChildAction::kCancel, 0, 0},
                            ChildOrder{ChildAction::kMarketable, take, 0}};
                }
            }
        }

        // Rest at the near touch. Re-asserting the same price is free (the
        // simulator keeps our queue position); only a genuine re-peg costs it,
        // so there is no need to check whether we are already there.
        ++stats_.posted;
        return {ChildOrder{ChildAction::kPostLimit, std::min(clip, s.remaining), near_touch}};
    }

    const char* name() const override { return p_.use_signal ? "LiqSeek+signal" : "LiqSeek"; }

private:
    ParentOrder parent_;
    Params p_;
    Stats stats_;
    double depth_ewma_{0.0};
};

}  // namespace exsim::algos
