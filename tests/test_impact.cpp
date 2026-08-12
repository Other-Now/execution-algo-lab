#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>

#include "exsim/impact/impact.hpp"

using namespace exsim::impact;

TEST_CASE("linear impact: permanent scales linearly with rate", "[impact]") {
    LinearModel m{/*gamma=*/2e-6, /*eta=*/5e-6, /*epsilon=*/0.01};
    REQUIRE(m.permanent(0.0) == 0.0);
    REQUIRE(m.permanent(1000.0) == Catch::Approx(2e-3));
    REQUIRE(m.permanent(2000.0) == Catch::Approx(2.0 * m.permanent(1000.0)));
}

TEST_CASE("linear impact: temporary cost has the sign of the trade + a fixed cost", "[impact]") {
    LinearModel m{0.0, /*eta=*/5e-6, /*epsilon=*/0.01};
    REQUIRE(m.temporary(1000.0) == Catch::Approx(0.01 + 5e-6 * 1000.0));
    REQUIRE(m.temporary(-1000.0) == Catch::Approx(-0.01 - 5e-6 * 1000.0));
}

TEST_CASE("square-root impact: grows with sqrt(participation), not linearly", "[impact]") {
    SquareRootModel m{/*k=*/1.0, /*sigma=*/0.02, /*adv=*/1'000'000.0};
    const double c1 = m.cost_per_share(10'000.0);   // 1% ADV
    const double c4 = m.cost_per_share(40'000.0);   // 4% ADV = 4x participation
    REQUIRE(c1 > 0.0);
    // sqrt(4x) = 2x, not 4x -- the whole point of the sqrt model.
    REQUIRE(c4 == Catch::Approx(2.0 * c1).margin(1e-9));
}

TEST_CASE("square-root impact: zero participation costs nothing", "[impact]") {
    SquareRootModel m{1.0, 0.02, 1'000'000.0};
    REQUIRE(m.cost_per_share(0.0) == Catch::Approx(0.0));
}
