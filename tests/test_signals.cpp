#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>

#include "exsim/core/market_state.hpp"
#include "exsim/signals/predictive_check.hpp"

using namespace exsim;
using namespace exsim::signals;

TEST_CASE("imbalance is +1/-1 at the extremes and 0 when balanced", "[signals]") {
    MarketState m;
    m.bid_sz = 100;
    m.ask_sz = 0;
    REQUIRE(m.imbalance() == Catch::Approx(1.0));
    m.bid_sz = 0;
    m.ask_sz = 100;
    REQUIRE(m.imbalance() == Catch::Approx(-1.0));
    m.bid_sz = 50;
    m.ask_sz = 50;
    REQUIRE(m.imbalance() == Catch::Approx(0.0));
}

TEST_CASE("micro-price sits between bid and ask, weighted toward the thinner side", "[signals]") {
    MarketState m;
    m.bid = 100;
    m.ask = 102;
    m.bid_sz = 100;
    m.ask_sz = 300;  // more size resting on the ask -> more resistance above, fair value leans toward bid
    // micro = (bid*ask_sz + ask*bid_sz) / (bid_sz+ask_sz) = (100*300+102*100)/400 = 100.5
    REQUIRE(m.micro_price() == Catch::Approx(100.5));
    REQUIRE(m.micro_price() < static_cast<double>(m.mid()));  // mid is 101; micro leans toward the heavier (ask) side's price being less likely to move, i.e. toward bid
    REQUIRE(m.micro_price() >= 100.0);
    REQUIRE(m.micro_price() <= 102.0);
}

TEST_CASE("predictive_check: a perfectly correlated signal scores IC=1 and hit-rate=1", "[signals]") {
    std::vector<double> signal = {1.0, -1.0, 2.0, -0.5, 0.3};
    std::vector<double> move = {2.0, -2.0, 4.0, -1.0, 0.6};  // exactly 2x the signal
    const auto pc = evaluate(signal, move);
    REQUIRE(pc.ic == Catch::Approx(1.0).margin(1e-9));
    REQUIRE(pc.hit_rate == Catch::Approx(1.0));
}

TEST_CASE("predictive_check: an inverted signal scores IC=-1 and hit-rate=0", "[signals]") {
    std::vector<double> signal = {1.0, -1.0, 2.0, -0.5};
    std::vector<double> move = {-1.0, 1.0, -2.0, 0.5};
    const auto pc = evaluate(signal, move);
    REQUIRE(pc.ic == Catch::Approx(-1.0).margin(1e-9));
    REQUIRE(pc.hit_rate == Catch::Approx(0.0));
}

TEST_CASE("predictive_check: a coin-flip-like signal scores near zero IC", "[signals]") {
    std::vector<double> signal = {1.0, 1.0, 1.0, 1.0};
    std::vector<double> move = {1.0, -1.0, 1.0, -1.0};  // uncorrelated with a constant signal
    const auto pc = evaluate(signal, move);
    REQUIRE(pc.ic == Catch::Approx(0.0).margin(1e-9));  // zero variance in signal -> defined as 0
}
