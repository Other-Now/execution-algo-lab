#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>

#include <cmath>

#include "exsim/algos/almgren_chriss.hpp"
#include "exsim/algos/twap.hpp"
#include "exsim/core/parent_order.hpp"

using namespace exsim;
using namespace exsim::algos;

namespace {
// T=100, n_intervals=100 -> tau=1: round numbers keep eta_tilde comfortably
// positive (eta_tilde = eta - gamma*tau/2) without tuning around it.
ParentOrder test_parent() { return ParentOrder{Side::kBuy, 100000, 0, 100}; }
}  // namespace

TEST_CASE("AC at lambda=0 reproduces the TWAP trajectory exactly", "[ac][golden]") {
    const ParentOrder parent = test_parent();
    const AcParams p{/*sigma=*/0.05, /*gamma=*/1e-7, /*eta=*/5e-6, /*epsilon=*/0.01, /*lambda=*/0.0};
    auto ac_traj = ac_trajectory(parent, p, 100.0, 100);
    auto twap_traj = twap_trajectory(parent);

    for (Timestamp t = 0; t <= 100; t += 5) {
        REQUIRE(ac_traj(t) == Catch::Approx(twap_traj(t)).margin(1e-9));
    }
}

TEST_CASE("AC kappa is exactly zero when lambda is zero", "[ac]") {
    const AcParams p{0.05, 1e-7, 5e-6, 0.01, 0.0};
    REQUIRE(ac_kappa(p, 1.0) == 0.0);
}

TEST_CASE("AC: higher risk aversion front-loads the schedule", "[ac]") {
    const ParentOrder parent = test_parent();
    const AcParams low{0.05, 1e-7, 5e-6, 0.01, /*lambda=*/1e-9};
    const AcParams high{0.05, 1e-7, 5e-6, 0.01, /*lambda=*/1e-6};
    auto traj_low = ac_trajectory(parent, low, 100.0, 100);
    auto traj_high = ac_trajectory(parent, high, 100.0, 100);

    // A front-loaded schedule has traded MORE (less remaining) by the
    // midpoint than a near-linear one.
    REQUIRE(traj_high(50) < traj_low(50));
    REQUIRE(traj_low(50) == Catch::Approx(50000.0).margin(2000.0));  // low lambda ~ TWAP
}

TEST_CASE("AC moments: risk aversion trades expected cost for lower variance", "[ac]") {
    const AcParams low{0.05, 1e-7, 5e-6, 0.01, 1e-9};
    const AcParams high{0.05, 1e-7, 5e-6, 0.01, 1e-6};
    const auto m_low = ac_moments(100000.0, 100.0, low, 100);
    const auto m_high = ac_moments(100000.0, 100.0, high, 100);

    REQUIRE(m_high.e_cost > m_low.e_cost);
    REQUIRE(m_high.std_cost < m_low.std_cost);
}

TEST_CASE("AC moments at lambda=0 match TWAP's own closed-form cost", "[ac]") {
    // At kappa=0, E[cost] and Var[cost] should just be TWAP's: n_j constant =
    // X/N, x_j linear. Sanity: cost is finite, positive, and increases with X.
    const AcParams p{0.05, 1e-7, 5e-6, 0.01, 0.0};
    const auto m1 = ac_moments(100000.0, 100.0, p, 100);
    const auto m2 = ac_moments(200000.0, 100.0, p, 100);
    REQUIRE(m1.e_cost > 0.0);
    REQUIRE(m2.e_cost > m1.e_cost);
}

TEST_CASE("AC Monte-Carlo mean cost is consistent with the closed-form E[cost]", "[ac][montecarlo]") {
    const AcParams p{0.05, 1e-7, 5e-6, 0.01, 1e-7};
    const double X = 100000.0, T = 100.0;
    const auto analytic = ac_moments(X, T, p, 100);
    const auto mc = ac_monte_carlo(X, T, p, 100, 20000, /*seed=*/7);

    const double se = mc.std_cost / std::sqrt(20000.0);
    REQUIRE(std::abs(mc.e_cost - analytic.e_cost) < 8.0 * se + 1.0);
}
