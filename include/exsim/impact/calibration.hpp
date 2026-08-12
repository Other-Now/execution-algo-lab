#pragma once

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <string>
#include <vector>

// Fitting market-impact laws to observed execution costs, with the standard
// errors that decide whether a fitted coefficient means anything.
//
// The three models compared, all on the same panel of (participation, cost)
// observations:
//
//   square root   cost_bps = Y . sigma . sqrt(Q/V)     one parameter, through 0
//   linear (A-C)  cost_bps = a . (Q/V)                 one parameter, through 0
//   free exponent cost_bps = c . x^delta               two, fitted in log-log
//
// The free exponent is the interesting one: the square-root law is the claim
// that delta = 1/2, so fitting delta and reporting its standard error tests the
// law rather than assuming it. Almgren-Chriss's linear term is the null it is
// tested against, and both are scored on the same data by R-squared and RMSE.
namespace exsim::impact {

struct Observation {
    double x{0.0};     // regressor: sigma*sqrt(participation), or participation
    double y{0.0};     // realized cost, bps
};

struct OlsFit {
    std::string model;
    double coefficient{0.0};      // slope
    double coefficient_se{0.0};
    double t_stat{0.0};
    double intercept{0.0};        // 0 for the through-origin fits
    double intercept_se{0.0};
    double r_squared{0.0};
    double rmse{0.0};
    std::size_t n{0};
};

// y = b*x, no intercept. Impact must vanish as size does, so forcing the line
// through the origin is the model, not a convenience -- an intercept here would
// be a fixed cost per order, which the spread term already accounts for.
inline OlsFit fit_through_origin(const std::vector<Observation>& obs, std::string model) {
    OlsFit f;
    f.model = std::move(model);
    f.n = obs.size();
    if (obs.size() < 2) return f;

    double sxy = 0.0, sxx = 0.0;
    for (const auto& o : obs) {
        sxy += o.x * o.y;
        sxx += o.x * o.x;
    }
    if (sxx <= 0.0) return f;
    f.coefficient = sxy / sxx;

    double ss_res = 0.0, ss_tot = 0.0, mean_y = 0.0;
    for (const auto& o : obs) mean_y += o.y;
    mean_y /= static_cast<double>(obs.size());
    for (const auto& o : obs) {
        const double r = o.y - f.coefficient * o.x;
        ss_res += r * r;
        const double d = o.y - mean_y;
        ss_tot += d * d;
    }
    const auto dof = static_cast<double>(obs.size() - 1);  // one fitted parameter
    const double sigma2 = dof > 0 ? ss_res / dof : 0.0;
    f.coefficient_se = std::sqrt(sigma2 / sxx);
    f.t_stat = f.coefficient_se > 0.0 ? f.coefficient / f.coefficient_se : 0.0;
    // Against the mean of y, so it is comparable with the two-parameter fit
    // below rather than flattered by the missing intercept.
    f.r_squared = ss_tot > 0.0 ? 1.0 - ss_res / ss_tot : 0.0;
    f.rmse = std::sqrt(ss_res / static_cast<double>(obs.size()));
    return f;
}

// y = intercept + slope*x.
inline OlsFit fit_linear(const std::vector<Observation>& obs, std::string model) {
    OlsFit f;
    f.model = std::move(model);
    f.n = obs.size();
    if (obs.size() < 3) return f;

    const auto n = static_cast<double>(obs.size());
    double sx = 0, sy = 0, sxx = 0, sxy = 0;
    for (const auto& o : obs) {
        sx += o.x;
        sy += o.y;
        sxx += o.x * o.x;
        sxy += o.x * o.y;
    }
    const double denom = n * sxx - sx * sx;
    if (denom == 0.0) return f;
    f.coefficient = (n * sxy - sx * sy) / denom;
    f.intercept = (sy - f.coefficient * sx) / n;

    double ss_res = 0.0, ss_tot = 0.0;
    const double mean_y = sy / n;
    for (const auto& o : obs) {
        const double r = o.y - (f.intercept + f.coefficient * o.x);
        ss_res += r * r;
        const double d = o.y - mean_y;
        ss_tot += d * d;
    }
    const double sigma2 = ss_res / (n - 2.0);
    f.coefficient_se = std::sqrt(sigma2 * n / denom);
    f.intercept_se = std::sqrt(sigma2 * sxx / denom);
    f.t_stat = f.coefficient_se > 0.0 ? f.coefficient / f.coefficient_se : 0.0;
    f.r_squared = ss_tot > 0.0 ? 1.0 - ss_res / ss_tot : 0.0;
    f.rmse = std::sqrt(ss_res / n);
    return f;
}

struct PowerLawFit {
    double exponent{0.0};      // delta in cost = c * x^delta
    double exponent_se{0.0};
    double coefficient{0.0};   // c
    double r_squared{0.0};     // in log space, where it was fitted
    std::size_t n{0};
    // How far the fitted exponent sits from the square-root law's 1/2, in
    // standard errors. |t| under ~2 means the data are consistent with it.
    double t_vs_half{0.0};
};

// log y = log c + delta * log x. Observations with a non-positive cost or
// regressor cannot be taken to logs and are dropped -- `n` reports how many
// survived, which matters: dropping the cheap tail biases delta downward, so a
// large drop count is a reason to distrust the fit rather than a detail.
inline PowerLawFit fit_power_law(const std::vector<Observation>& obs) {
    std::vector<Observation> logs;
    logs.reserve(obs.size());
    for (const auto& o : obs)
        if (o.x > 0.0 && o.y > 0.0) logs.push_back({std::log(o.x), std::log(o.y)});

    const auto lin = fit_linear(logs, "power-law");
    PowerLawFit f;
    f.n = logs.size();
    f.exponent = lin.coefficient;
    f.exponent_se = lin.coefficient_se;
    f.coefficient = std::exp(lin.intercept);
    f.r_squared = lin.r_squared;
    f.t_vs_half = lin.coefficient_se > 0.0 ? (lin.coefficient - 0.5) / lin.coefficient_se : 0.0;
    return f;
}

}  // namespace exsim::impact
