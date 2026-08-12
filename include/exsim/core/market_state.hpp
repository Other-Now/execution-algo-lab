#pragma once

#include <vector>

#include "exsim/core/types.hpp"

namespace exsim {

struct Level {
    Price price{0};
    Qty shares{0};
};

// Snapshot of the book handed to an algo on every clock tick. `depth_bid` and
// `depth_ask` are best-first, as many levels as the book has (usually capped
// by the caller). `volume_since_last_tick` is total market shares traded
// (displayed executes + trade prints) since the previous tick -- what POV/VWAP
// bucket against.
struct MarketState {
    Timestamp t{0};
    Price bid{0}, ask{0};
    Qty bid_sz{0}, ask_sz{0};
    std::vector<Level> depth_bid;
    std::vector<Level> depth_ask;
    Qty volume_since_last_tick{0};
    Price last_trade_price{0};

    bool has_book() const { return bid > 0 && ask > 0; }
    Price mid() const { return (bid + ask) / 2; }

    // (bid*ask_sz + ask*bid_sz) / (bid_sz+ask_sz) -- weights the touch price by
    // the side with LESS size, since that's the side more likely to move next.
    double micro_price() const {
        const double denom = static_cast<double>(bid_sz + ask_sz);
        if (denom <= 0) return static_cast<double>(mid());
        return (static_cast<double>(bid) * static_cast<double>(ask_sz) +
                static_cast<double>(ask) * static_cast<double>(bid_sz)) /
               denom;
    }

    // (bid_sz - ask_sz) / (bid_sz + ask_sz) in [-1, 1]; >0 means buy pressure.
    double imbalance() const {
        const double denom = static_cast<double>(bid_sz + ask_sz);
        if (denom <= 0) return 0.0;
        return static_cast<double>(bid_sz - ask_sz) / denom;
    }
};

}  // namespace exsim
