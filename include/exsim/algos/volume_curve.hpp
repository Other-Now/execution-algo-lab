#pragma once

#include <algorithm>
#include <cmath>
#include <memory>
#include <string>
#include <vector>

#include "exsim/algos/schedule_algo.hpp"
#include "exsim/algos/vwap.hpp"
#include "exsim/math/nelder_mead.hpp"

// A real intraday volume curve, estimated from data and then used to schedule a
// VWAP order -- as opposed to vwap.hpp's VolumeProfile, which reads the volume
// of the very session it is about to trade and is therefore an oracle.
//
// The shape is the textbook intraday U: heavy at the open as overnight
// information gets traded out, quiet through midday, heavy again into the close
// as index and hedging flow lands. Fitted as a double exponential plus a floor,
//
//     f(u) = a.exp(-b.u) + c.exp(-d.(1-u)) + e,      u in [0,1]
//
// where the first term is the open decay, the second the close ramp, and `e`
// the midday plateau. Five parameters, no closed-form least squares, so it is
// fitted numerically (math/nelder_mead.hpp).
//
// --- How this is kept out-of-sample ----------------------------------------
//
// LOBSTER's free sample is a single trading day, so there is no prior day to
// estimate from. Fitting on the same session that is then traded would just be
// the oracle again with extra steps. Instead the curve is fitted on the pooled
// cross-section of the OTHER symbols and applied to the held-out one -- so the
// symbol being traded contributed nothing to the parameters used to trade it.
//
// That tests the part of the claim that is actually testable here (does a shape
// estimated elsewhere transfer?) and is honest about the part that is not
// (whether today's shape resembles yesterday's, which needs more than one day).
// make_vwap in vwap.hpp remains available as the perfect-foresight oracle, and
// the gap between the two is the forecast error's true cost.
namespace exsim::algos {

struct UCurveParams {
    double a{1.0};  // open-side amplitude
    double b{6.0};  // open-side decay rate
    double c{1.0};  // close-side amplitude
    double d{6.0};  // close-side decay rate
    double e{1.0};  // midday floor

    double density(double u) const {
        return a * std::exp(-b * u) + c * std::exp(-d * (1.0 - u)) + e;
    }
};

// A fitted curve, plus the cumulative distribution the scheduler actually
// needs. The CDF is precomputed on a fixed grid and interpolated: the algo asks
// for it on every tick, and integrating the density each time would dominate
// the tick loop.
class VolumeCurve {
public:
    VolumeCurve() = default;

    explicit VolumeCurve(UCurveParams p, int grid = 2048) : p_(p) {
        cdf_.assign(static_cast<std::size_t>(grid) + 1, 0.0);
        // Trapezoid, then normalize so the curve integrates to exactly 1 -- the
        // scheduler interprets it as "fraction of the day's volume traded by
        // time u", so an unnormalized tail would leave the parent unfinished.
        double acc = 0.0;
        double prev = std::max(0.0, p_.density(0.0));
        for (int i = 1; i <= grid; ++i) {
            const double u = static_cast<double>(i) / grid;
            const double cur = std::max(0.0, p_.density(u));
            acc += 0.5 * (prev + cur) / grid;
            cdf_[static_cast<std::size_t>(i)] = acc;
            prev = cur;
        }
        if (acc > 0.0)
            for (auto& v : cdf_) v /= acc;
    }

    const UCurveParams& params() const { return p_; }
    bool valid() const { return !cdf_.empty(); }

    // Fraction of the session's volume expected by fraction-of-session u.
    double cum_fraction(double u) const {
        if (cdf_.empty()) return std::clamp(u, 0.0, 1.0);
        if (u <= 0.0) return 0.0;
        if (u >= 1.0) return 1.0;
        const double x = u * static_cast<double>(cdf_.size() - 1);
        const auto i = static_cast<std::size_t>(x);
        const double frac = x - static_cast<double>(i);
        const double lo = cdf_[i];
        const double hi = cdf_[std::min(i + 1, cdf_.size() - 1)];
        return lo + frac * (hi - lo);
    }

    // Expected share of volume in bucket `i` of `n` -- what the fit is scored
    // against, and what the plot draws.
    double bucket_fraction(int i, int n) const {
        const double lo = static_cast<double>(i) / n;
        const double hi = static_cast<double>(i + 1) / n;
        return cum_fraction(hi) - cum_fraction(lo);
    }

private:
    UCurveParams p_;
    std::vector<double> cdf_;
};

// One symbol's realized shape: bucket shares normalized to sum to 1, so names
// of wildly different volume can be pooled.
inline std::vector<double> normalized_shape(const VolumeProfile& profile) {
    const auto& raw = profile.buckets();
    double total = 0.0;
    for (double v : raw) total += v;
    std::vector<double> out(raw.size(), 0.0);
    if (total <= 0.0) return out;
    for (std::size_t i = 0; i < raw.size(); ++i) out[i] = raw[i] / total;
    return out;
}

struct CurveFit {
    VolumeCurve curve;
    double sse{0.0};
    double r_squared{0.0};
    int iterations{0};
    bool converged{false};
};

// Least-squares fit of the U to the mean of `shapes` (each already normalized).
inline CurveFit fit_volume_curve(const std::vector<std::vector<double>>& shapes) {
    CurveFit out;
    if (shapes.empty()) return out;
    const std::size_t n = shapes.front().size();
    if (n == 0) return out;

    std::vector<double> target(n, 0.0);
    for (const auto& s : shapes)
        for (std::size_t i = 0; i < n && i < s.size(); ++i) target[i] += s[i];
    for (auto& v : target) v /= static_cast<double>(shapes.size());

    // Amplitudes and the floor are fitted in log space so the optimizer cannot
    // wander into a negative density, which would make the CDF non-monotonic
    // and the resulting schedule buy shares back.
    auto unpack = [](const std::vector<double>& x) {
        UCurveParams p;
        p.a = std::exp(x[0]);
        p.b = std::exp(x[1]);
        p.c = std::exp(x[2]);
        p.d = std::exp(x[3]);
        p.e = std::exp(x[4]);
        return p;
    };

    auto objective = [&](const std::vector<double>& x) {
        const VolumeCurve c(unpack(x), 512);
        double sse = 0.0;
        for (std::size_t i = 0; i < n; ++i) {
            const double r = target[i] - c.bucket_fraction(static_cast<int>(i), static_cast<int>(n));
            sse += r * r;
        }
        return sse;
    };

    // Start from a plainly U-shaped guess: both humps present, decaying over
    // roughly the first and last sixth of the session.
    std::vector<double> start = {std::log(1.0), std::log(6.0), std::log(1.0), std::log(6.0),
                                 std::log(1.0)};
    math::NelderMeadOptions opt;
    opt.max_iterations = 20000;
    const auto res = math::nelder_mead(objective, start, opt);

    out.curve = VolumeCurve(unpack(res.x));
    out.sse = res.f;
    out.iterations = res.iterations;
    out.converged = res.converged;

    std::vector<double> predicted(n);
    for (std::size_t i = 0; i < n; ++i)
        predicted[i] = out.curve.bucket_fraction(static_cast<int>(i), static_cast<int>(n));
    out.r_squared = math::r_squared(target, predicted);
    return out;
}

// VWAP against a curve that never saw this session's volume. Same
// trajectory-follower as every other scheduled algo; only x(t) differs.
inline std::unique_ptr<ScheduleAlgo> make_vwap_from_curve(ParentOrder parent, VolumeCurve curve,
                                                          std::string name = "VWAP-forecast") {
    const double X = static_cast<double>(parent.qty);
    const Timestamp t0 = parent.t0, t1 = parent.t1;
    auto traj = [X, t0, t1, curve](Timestamp t) -> double {
        if (t <= t0) return X;
        if (t >= t1 || t1 <= t0) return 0.0;
        const double u = static_cast<double>(t - t0) / static_cast<double>(t1 - t0);
        return X * (1.0 - curve.cum_fraction(u));
    };
    return std::make_unique<ScheduleAlgo>(parent, std::move(traj), std::move(name));
}

}  // namespace exsim::algos
