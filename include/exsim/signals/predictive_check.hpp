#pragma once

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <vector>

// Order-book imbalance and micro-price themselves live on MarketState
// (core/market_state.hpp) since they're pure functions of one snapshot. This
// header is the "prove it predicts" half the README insists on: don't wire a
// signal into an algo without first showing it beats a coin flip.
namespace exsim::signals {

struct PredictiveCheck {
    double hit_rate{0.0};  // P(sign(signal) == sign(forward move)) over decided cases
    double ic{0.0};        // Pearson correlation between signal and forward move
    std::size_t n{0};
    std::size_t decided{0};
};

inline PredictiveCheck evaluate(const std::vector<double>& signal, const std::vector<double>& fwd_move) {
    PredictiveCheck out;
    const std::size_t n = std::min(signal.size(), fwd_move.size());
    if (n == 0) return out;

    double mean_s = 0.0, mean_m = 0.0;
    for (std::size_t i = 0; i < n; ++i) {
        mean_s += signal[i];
        mean_m += fwd_move[i];
    }
    mean_s /= static_cast<double>(n);
    mean_m /= static_cast<double>(n);

    double cov = 0.0, var_s = 0.0, var_m = 0.0;
    std::size_t hits = 0, decided = 0;
    for (std::size_t i = 0; i < n; ++i) {
        const double ds = signal[i] - mean_s;
        const double dm = fwd_move[i] - mean_m;
        cov += ds * dm;
        var_s += ds * ds;
        var_m += dm * dm;
        if (signal[i] != 0.0 && fwd_move[i] != 0.0) {
            ++decided;
            if ((signal[i] > 0.0) == (fwd_move[i] > 0.0)) ++hits;
        }
    }

    out.n = n;
    out.decided = decided;
    out.hit_rate = decided > 0 ? static_cast<double>(hits) / static_cast<double>(decided) : 0.0;
    out.ic = (var_s > 0.0 && var_m > 0.0) ? cov / std::sqrt(var_s * var_m) : 0.0;
    return out;
}

}  // namespace exsim::signals
