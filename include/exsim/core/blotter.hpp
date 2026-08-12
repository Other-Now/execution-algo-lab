#pragma once

#include <vector>

#include "exsim/core/types.hpp"

namespace exsim {

enum class FillKind { kMarketable, kPassive };

struct Fill {
    Timestamp t{0};
    Price price{0};
    Qty qty{0};
    FillKind kind{FillKind::kMarketable};
    // Contemporaneous mid (impact-adjusted) and the cumulative permanent-
    // impact offset already baked into it at the moment of this fill. Together
    // with `price` and the arrival mid, these give an exact, no-residual cost
    // decomposition -- see tca/tca.hpp.
    Price mid_at_fill{0};
    Price impact_offset_at_fill{0};
};

// All fills for one parent-order run, plus the context TCA needs.
class Blotter {
public:
    void record(Fill f) {
        filled_qty_ += f.qty;
        notional_ += static_cast<double>(f.price) * static_cast<double>(f.qty);
        fills_.push_back(f);
    }

    const std::vector<Fill>& fills() const { return fills_; }
    Qty filled_qty() const { return filled_qty_; }
    double notional() const { return notional_; }
    double avg_price() const { return filled_qty_ > 0 ? notional_ / static_cast<double>(filled_qty_) : 0.0; }

private:
    std::vector<Fill> fills_;
    Qty filled_qty_{0};
    double notional_{0.0};
};

}  // namespace exsim
