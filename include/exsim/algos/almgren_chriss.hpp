#pragma once

#include <cmath>
#include <memory>
#include <random>
#include <vector>

#include "exsim/algos/schedule_algo.hpp"
#include "exsim/algos/twap.hpp"

namespace exsim::algos {

// Almgren-Chriss optimal-liquidation parameters. Same linear impact model as
// impact::LinearModel, plus sigma (per-unit-time volatility) and lambda
// (risk aversion) which the schedule itself needs.
struct AcParams {
    double sigma{0.0};    // per-sqrt(time) volatility of the mid
    double gamma{0.0};    // permanent impact coefficient
    double eta{0.0};      // temporary impact coefficient
    double epsilon{0.0};  // fixed cost per share (~half-spread)
    double lambda{0.0};   // risk aversion; lambda=0 => TWAP
};

// eta_tilde = eta - gamma*tau/2, per DESIGN.md.
inline double ac_eta_tilde(const AcParams& p, double tau) { return p.eta - p.gamma * tau / 2.0; }

// kappa from 2/tau^2 * (cosh(kappa*tau) - 1) = kappa_tilde^2, kappa_tilde^2 = lambda*sigma^2/eta_tilde.
// Returns 0 when lambda<=0 (risk-neutral => linear/TWAP) or when eta_tilde<=0
// (degenerate impact params -- treated as risk-neutral rather than dividing
// by a non-positive number).
inline double ac_kappa(const AcParams& p, double tau) {
    const double eta_t = ac_eta_tilde(p, tau);
    if (p.lambda <= 0.0 || eta_t <= 0.0 || tau <= 0.0) return 0.0;
    const double kappa_tilde_sq = p.lambda * p.sigma * p.sigma / eta_t;
    const double rhs = 1.0 + kappa_tilde_sq * tau * tau / 2.0;  // cosh(kappa*tau)
    if (rhs <= 1.0) return 0.0;
    return std::acosh(rhs) / tau;
}

// x(t) = X * sinh(kappa*(T-t)) / sinh(kappa*T); kappa=0 collapses to the
// linear TWAP trajectory (the sinh ratio -> (T-t)/T as kappa->0, but we take
// the exact limit directly to avoid a 0/0 near kappa*T ~ 1e-8).
//
// Evaluating that ratio literally as sinh(a)/sinh(b) overflows: sinh saturates
// to +inf around its argument ~710, so a high-risk-aversion schedule (large
// kappa) on a horizon calibrated in larger time units silently returned
// inf/inf = NaN. Factoring e^a out of the numerator and e^b out of the
// denominator gives the algebraically identical
//
//   sinh(k*r)/sinh(k*T) = e^(k*(r-T)) * (1 - e^(-2*k*r)) / (1 - e^(-2*k*T))
//
// which is bounded for every kappa >= 0, since r <= T makes the leading
// exponent <= 0. expm1 keeps the (1 - e^-x) factors accurate when they're
// small. Guarded by the AC-trajectory-monotonicity property test.
inline double ac_trajectory_value(double kappa, double X, double T, double t) {
    const double remaining = T - t;
    if (kappa * T < 1e-8) return X * remaining / T;
    const double lead = std::exp(kappa * (remaining - T));       // <= 1, never overflows
    const double num = std::expm1(-2.0 * kappa * remaining);     // = -(1 - e^-2kr)
    const double den = std::expm1(-2.0 * kappa * T);             // = -(1 - e^-2kT)
    return X * lead * (num / den);                                // the two signs cancel
}

// `T` is the horizon in whatever time unit sigma/gamma/eta were calibrated
// for -- deliberately NOT derived from parent.t1-parent.t0, which is a raw
// nanosecond count in this sim. sigma/gamma/eta calibrated for "T ~ O(1)"
// (as in the unit tests) would make eta_tilde = eta - gamma*tau/2 go
// negative the instant tau is a nanosecond-scale number in the tens of
// thousands, silently collapsing kappa to 0 (pure TWAP) for every lambda.
// Passing T explicitly and mapping the Timestamp onto it via a [0,1]
// fraction keeps the formula's time unit independent of the replay clock's.
inline std::function<double(Timestamp)> ac_trajectory(const ParentOrder& parent, const AcParams& p,
                                                       double T, int n_intervals) {
    const Timestamp t0 = parent.t0, t1 = parent.t1;
    const double X = static_cast<double>(parent.qty);
    const double tau = T / static_cast<double>(n_intervals);
    const double kappa = ac_kappa(p, tau);
    return [t0, t1, X, T, kappa](Timestamp t) -> double {
        if (t <= t0) return X;
        if (t >= t1) return 0.0;
        const double frac = static_cast<double>(t - t0) / static_cast<double>(t1 - t0);
        return ac_trajectory_value(kappa, X, T, frac * T);
    };
}

// Default T=1.0: sigma/gamma/eta/epsilon are then calibrated as "over the
// whole parent-order horizon," independent of how long that horizon is in
// literal nanoseconds -- the natural unit for a CLI that doesn't know in
// advance how long a given replay file's clock spans.
inline std::unique_ptr<ScheduleAlgo> make_almgren_chriss(ParentOrder parent, AcParams p, double T = 1.0,
                                                         int n_intervals = 100) {
    auto traj = ac_trajectory(parent, p, T, n_intervals);
    return std::make_unique<ScheduleAlgo>(parent, std::move(traj), "IS-AlmgrenChriss");
}

// --- Analytic cost moments (closed form, no simulation needed) -------------
//
//   E[cost]   = eps*X + (gamma/2)*X^2 + (eta_tilde/tau) * sum_j n_j^2
//   Var[cost] = sigma^2 * tau * sum_j x_j^2
//
// Discretized over n_intervals equal buckets of [t0,t1]. This is the curve
// the efficient-frontier experiment sweeps lambda over.
struct AcMoments {
    double e_cost{0.0};
    double std_cost{0.0};
};

inline AcMoments ac_moments(double X, double T, const AcParams& p, int n_intervals) {
    const int N = n_intervals;
    const double tau = T / static_cast<double>(N);
    const double eta_t = ac_eta_tilde(p, tau);
    const double kappa = ac_kappa(p, tau);

    std::vector<double> x(N + 1);
    for (int j = 0; j <= N; ++j) x[j] = ac_trajectory_value(kappa, X, T, j * tau);

    double sum_n2 = 0.0;
    for (int j = 1; j <= N; ++j) {
        const double n = x[j - 1] - x[j];
        sum_n2 += n * n;
    }
    double sum_x2 = 0.0;
    for (int j = 0; j < N; ++j) sum_x2 += x[j] * x[j];  // x_N = 0 contributes nothing

    AcMoments m;
    m.e_cost = p.epsilon * X + 0.5 * p.gamma * X * X + (eta_t / tau) * sum_n2;
    const double var = p.sigma * p.sigma * tau * sum_x2;
    m.std_cost = var > 0.0 ? std::sqrt(var) : 0.0;
    return m;
}

// --- Monte-Carlo verification of the closed form ---------------------------
//
// Simulates the model's own price SDE directly (not the LOB replay): for each
// path, S_j = S_{j-1} + sigma*sqrt(tau)*xi_j - tau*gamma*(n_j/tau), fill price
// Shat_j = S_{j-1} - h(n_j/tau), cost = X*S0 - sum(n_j*Shat_j). This is how
// Almgren-Chriss's own paper validates the closed form, and it's the honest
// way to get a real Monte-Carlo variance estimate: repeating the single
// historical LOB replay doesn't give independent draws, only a synthetic
// price path does.
inline AcMoments ac_monte_carlo(double X, double T, const AcParams& p, int n_intervals,
                                int num_paths, std::uint64_t seed = 42) {
    const int N = n_intervals;
    const double tau = T / static_cast<double>(N);
    const double kappa = ac_kappa(p, tau);

    std::vector<double> x(N + 1);
    for (int j = 0; j <= N; ++j) x[j] = ac_trajectory_value(kappa, X, T, j * tau);

    std::mt19937_64 rng(seed);
    std::normal_distribution<double> normal(0.0, 1.0);

    std::vector<double> costs(num_paths);
    for (int path = 0; path < num_paths; ++path) {
        double S = 0.0;  // arrival price normalized to 0; cost is relative
        double cost = 0.0;
        for (int j = 1; j <= N; ++j) {
            const double n = x[j - 1] - x[j];
            const double v = n / tau;
            const double S_prev = S;
            S = S_prev + p.sigma * std::sqrt(tau) * normal(rng) - tau * p.gamma * v;
            const double fill_px = S_prev - ((v >= 0 ? p.epsilon : -p.epsilon) + p.eta * v);
            cost += n * (0.0 - fill_px);  // vs arrival price 0
        }
        costs[path] = cost;
    }

    double mean = 0.0;
    for (double c : costs) mean += c;
    mean /= num_paths;
    double var = 0.0;
    for (double c : costs) var += (c - mean) * (c - mean);
    var /= num_paths > 1 ? (num_paths - 1) : 1;

    AcMoments m;
    m.e_cost = mean;
    m.std_cost = var > 0.0 ? std::sqrt(var) : 0.0;
    return m;
}

}  // namespace exsim::algos
