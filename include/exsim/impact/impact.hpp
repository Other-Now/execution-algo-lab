#pragma once

#include <cmath>

namespace exsim::impact {

// Almgren-Chriss linear impact model. `v` is trade rate (shares/unit time).
// gamma = permanent impact coefficient (moves the mid, persists).
// eta    = temporary impact coefficient (only your own fill, doesn't persist).
// epsilon = fixed cost per share (~ half-spread).
struct LinearModel {
    double gamma{0.0};
    double eta{0.0};
    double epsilon{0.0};

    double permanent(double v) const { return gamma * v; }
    double temporary(double v) const { return (v >= 0 ? epsilon : -epsilon) + eta * v; }
};

// Square-root impact (empirically the better fit for real markets: impact
// grows with sqrt(participation), not linearly). cost_per_share(v, adv) ~
// k * sigma * sqrt(v / adv). Used as an alternative cost curve for the
// cost-vs-size experiment; the AC schedule itself is derived under the linear
// model (that's what has the closed form).
struct SquareRootModel {
    double k{1.0};       // dimensionless calibration constant, O(1)
    double sigma{0.0};   // per-unit-time volatility
    double adv{1.0};     // average daily volume (shares), rate normalizer

    double cost_per_share(double v) const {
        if (adv <= 0.0) return 0.0;
        const double participation = v / adv;
        return k * sigma * std::sqrt(std::max(0.0, participation));
    }
};

}  // namespace exsim::impact
