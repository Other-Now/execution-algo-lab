#pragma once

#include <algorithm>
#include <cmath>
#include <functional>
#include <vector>

// Nelder-Mead simplex minimization: derivative-free, a few dozen lines, no
// dependency. Used to fit the intraday volume curve (algos/volume_curve.hpp),
// whose 5-parameter double-exponential has no closed-form least-squares
// solution.
//
// Derivative-free is the right trade here: the objective is a sum of squares
// over ~78 bins, evaluating it is microseconds, and the alternative
// (Levenberg-Marquardt) would mean hand-deriving and maintaining a Jacobian for
// a model that may well change shape.
namespace exsim::math {

struct NelderMeadOptions {
    int max_iterations{5000};
    double tol_x{1e-10};  // simplex collapsed in parameter space
    double tol_f{1e-12};  // objective flat across the simplex
    double initial_step{0.1};
};

struct NelderMeadResult {
    std::vector<double> x;
    double f{0.0};
    int iterations{0};
    bool converged{false};
};

// Minimizes `objective` from `start`. Standard coefficients: reflect 1,
// expand 2, contract 0.5, shrink 0.5.
inline NelderMeadResult nelder_mead(const std::function<double(const std::vector<double>&)>& objective,
                                    std::vector<double> start,
                                    NelderMeadOptions opt = {}) {
    const std::size_t n = start.size();
    NelderMeadResult out;
    if (n == 0) return out;

    std::vector<std::vector<double>> simplex(n + 1, start);
    for (std::size_t i = 0; i < n; ++i) {
        // A step proportional to the coordinate keeps the initial simplex sane
        // when parameters differ by orders of magnitude; the additive fallback
        // covers a coordinate that starts at exactly zero.
        const double step = start[i] != 0.0 ? opt.initial_step * std::abs(start[i]) : opt.initial_step;
        simplex[i + 1][i] += step;
    }

    std::vector<double> f(n + 1);
    for (std::size_t i = 0; i <= n; ++i) f[i] = objective(simplex[i]);

    std::vector<std::size_t> order(n + 1);
    auto sort_simplex = [&]() {
        for (std::size_t i = 0; i <= n; ++i) order[i] = i;
        std::sort(order.begin(), order.end(), [&](std::size_t a, std::size_t b) { return f[a] < f[b]; });
        std::vector<std::vector<double>> s2(n + 1);
        std::vector<double> f2(n + 1);
        for (std::size_t i = 0; i <= n; ++i) {
            s2[i] = simplex[order[i]];
            f2[i] = f[order[i]];
        }
        simplex.swap(s2);
        f.swap(f2);
    };

    auto centroid_excluding_worst = [&]() {
        std::vector<double> c(n, 0.0);
        for (std::size_t i = 0; i < n; ++i)
            for (std::size_t j = 0; j < n; ++j) c[j] += simplex[i][j];
        for (std::size_t j = 0; j < n; ++j) c[j] /= static_cast<double>(n);
        return c;
    };

    auto combine = [&](const std::vector<double>& c, const std::vector<double>& x, double t) {
        std::vector<double> r(n);
        for (std::size_t j = 0; j < n; ++j) r[j] = c[j] + t * (c[j] - x[j]);
        return r;
    };

    int it = 0;
    for (; it < opt.max_iterations; ++it) {
        sort_simplex();

        double spread_f = std::abs(f[n] - f[0]);
        double spread_x = 0.0;
        for (std::size_t i = 1; i <= n; ++i)
            for (std::size_t j = 0; j < n; ++j)
                spread_x = std::max(spread_x, std::abs(simplex[i][j] - simplex[0][j]));
        if (spread_f < opt.tol_f && spread_x < opt.tol_x) {
            out.converged = true;
            break;
        }

        const auto c = centroid_excluding_worst();

        const auto xr = combine(c, simplex[n], 1.0);
        const double fr = objective(xr);
        if (fr < f[0]) {
            const auto xe = combine(c, simplex[n], 2.0);
            const double fe = objective(xe);
            if (fe < fr) {
                simplex[n] = xe;
                f[n] = fe;
            } else {
                simplex[n] = xr;
                f[n] = fr;
            }
            continue;
        }
        if (fr < f[n - 1]) {
            simplex[n] = xr;
            f[n] = fr;
            continue;
        }

        const auto xc = combine(c, simplex[n], -0.5);
        const double fc = objective(xc);
        if (fc < f[n]) {
            simplex[n] = xc;
            f[n] = fc;
            continue;
        }

        for (std::size_t i = 1; i <= n; ++i) {
            for (std::size_t j = 0; j < n; ++j)
                simplex[i][j] = simplex[0][j] + 0.5 * (simplex[i][j] - simplex[0][j]);
            f[i] = objective(simplex[i]);
        }
    }

    sort_simplex();
    out.x = simplex[0];
    out.f = f[0];
    out.iterations = it;
    return out;
}

// Coefficient of determination of a fit against observations.
inline double r_squared(const std::vector<double>& observed, const std::vector<double>& predicted) {
    const std::size_t n = std::min(observed.size(), predicted.size());
    if (n == 0) return 0.0;
    double mean = 0.0;
    for (std::size_t i = 0; i < n; ++i) mean += observed[i];
    mean /= static_cast<double>(n);
    double ss_res = 0.0, ss_tot = 0.0;
    for (std::size_t i = 0; i < n; ++i) {
        const double r = observed[i] - predicted[i];
        ss_res += r * r;
        const double d = observed[i] - mean;
        ss_tot += d * d;
    }
    return ss_tot > 0.0 ? 1.0 - ss_res / ss_tot : 0.0;
}

}  // namespace exsim::math
