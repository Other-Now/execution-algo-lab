#pragma once

#include <vector>

#include "exsim/core/market_state.hpp"
#include "exsim/core/types.hpp"

namespace exsim {

// What the trader asked for.
struct ParentOrder {
    Side side{Side::kBuy};
    Qty qty{0};
    Timestamp t0{0}, t1{0};  // execution horizon
};

enum class ChildAction { kNone, kMarketable, kPostLimit, kCancel };

// What an algo wants to do this tick. At most one *working* passive order is
// modeled at a time (see fill/matching.hpp) -- simple, but honest about the
// ceiling: this sim doesn't model multiple simultaneous resting child orders.
struct ChildOrder {
    ChildAction action{ChildAction::kNone};
    Qty qty{0};
    Price limit_price{0};
};

// A working passive order's queue state, visible to the algo so it can decide
// to cancel/re-peg.
struct WorkingOrder {
    bool active{false};
    Price price{0};
    Qty qty{0};
    Qty shares_ahead{0};  // resting size ahead of us at `price`, decays to 0
    Timestamp posted_t{0};  // when we joined this price; how long we've waited
};

// What the algo sees of its own progress.
struct ExecState {
    Qty remaining{0};
    Timestamp t_now{0}, t0{0}, t1{0};
    WorkingOrder working;
};

class ExecutionAlgo {
public:
    virtual ~ExecutionAlgo() = default;
    virtual std::vector<ChildOrder> on_tick(const MarketState& market, const ExecState& state) = 0;
    virtual const char* name() const = 0;
};

}  // namespace exsim
