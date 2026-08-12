#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>

#include <cstdint>
#include <vector>

#include "exsim/tca/tca.hpp"

using namespace exsim;
using namespace exsim::tca;

namespace {

void be16(std::vector<unsigned char>& v, std::uint16_t x) {
    v.push_back(static_cast<unsigned char>(x >> 8));
    v.push_back(static_cast<unsigned char>(x));
}
void be32(std::vector<unsigned char>& v, std::uint32_t x) {
    for (int i = 3; i >= 0; --i) v.push_back(static_cast<unsigned char>((x >> (i * 8)) & 0xff));
}
void be48(std::vector<unsigned char>& v, std::uint64_t x) {
    for (int i = 5; i >= 0; --i) v.push_back(static_cast<unsigned char>((x >> (i * 8)) & 0xff));
}
void be64(std::vector<unsigned char>& v, std::uint64_t x) {
    for (int i = 7; i >= 0; --i) v.push_back(static_cast<unsigned char>((x >> (i * 8)) & 0xff));
}
void frame(std::vector<unsigned char>& out, const std::vector<unsigned char>& m) {
    be16(out, static_cast<std::uint16_t>(m.size()));
    out.insert(out.end(), m.begin(), m.end());
}

}  // namespace

TEST_CASE("signed_bps: buying above benchmark is a cost (positive bps)", "[tca]") {
    const double bps = signed_bps(Side::kBuy, 100.10, 100.00, 100.00);
    REQUIRE(bps == Catch::Approx(10.0));
}

TEST_CASE("signed_bps: selling below benchmark is a cost (positive bps)", "[tca]") {
    const double bps = signed_bps(Side::kSell, 99.90, 100.00, 100.00);
    REQUIRE(bps == Catch::Approx(10.0));
}

TEST_CASE("signed_bps: trading at the benchmark is exactly zero cost", "[tca]") {
    REQUIRE(signed_bps(Side::kBuy, 100.0, 100.0, 100.0) == 0.0);
    REQUIRE(signed_bps(Side::kSell, 100.0, 100.0, 100.0) == 0.0);
}

TEST_CASE("make_report: cost decomposition sums exactly to implementation shortfall", "[tca]") {
    const ParentOrder parent{Side::kBuy, 1000, 0, 1000};
    Blotter blot;
    // arrival mid = 1,000,000 ticks ($100.00).
    // Fill 1: contemporaneous mid drifted to 1,000,050 (our own impact
    // offset baked in = 20), fill paid 1,000,080 (30 above that mid).
    blot.record(Fill{10, 1000080, 500, FillKind::kMarketable, 1000050, 20});
    // Fill 2: mid drifted further to 1,000,100 (offset now 40), filled
    // right at that mid (no extra spread cost on this one).
    blot.record(Fill{20, 1000100, 500, FillKind::kMarketable, 1000100, 40});

    const auto r = make_report("test", parent, blot, /*arrival_mid=*/1000000, /*interval_vwap=*/1000000,
                               /*full_day_vwap=*/1000000, /*market_volume_total=*/10000);

    const double sum = r.spread_temp_impact_bps + r.permanent_impact_bps + r.timing_drift_bps;
    REQUIRE(sum == Catch::Approx(r.implementation_shortfall_bps).margin(1e-6));
    REQUIRE(r.filled_qty == 1000);
    REQUIRE(r.participation_rate == Catch::Approx(0.1));
    REQUIRE(r.implementation_shortfall_bps > 0.0);  // paid more than arrival on a buy
}

TEST_CASE("make_report: zero fills gives a zero-cost, well-defined report", "[tca]") {
    const ParentOrder parent{Side::kBuy, 1000, 0, 1000};
    const Blotter blot;
    const auto r = make_report("test", parent, blot, 1000000, 1000000, 1000000, 10000);
    REQUIRE(r.filled_qty == 0);
    REQUIRE(r.implementation_shortfall_bps == 0.0);
    REQUIRE(r.participation_rate == 0.0);
}

TEST_CASE("full-day VWAP prices plain 'E' executions off the book", "[tca][vwap]") {
    // An 'E' message carries no price on the wire -- it trades at the resting
    // order's price. Regression guard: an earlier version skipped 'E'
    // entirely, silently dropping the bulk of real traded volume out of the
    // benchmark ('E' is the ordinary execution message on a live feed).
    std::vector<unsigned char> feed;

    // Add 1,000 shares resting at $100.0000 (ref 1), then execute 400 of them.
    {
        std::vector<unsigned char> m;
        m.push_back('A');
        be16(m, 1); be16(m, 0); be48(m, 1000);
        be64(m, 1);
        m.push_back('B');
        be32(m, 1000);
        for (int i = 0; i < 8; ++i) m.push_back(' ');
        be32(m, 1000000);
        frame(feed, m);
    }
    {
        std::vector<unsigned char> m;
        m.push_back('E');
        be16(m, 1); be16(m, 0); be48(m, 2000);
        be64(m, 1);
        be32(m, 400);
        be64(m, 2000);
        frame(feed, m);
    }

    const auto v = compute_full_day_vwap(feed.data(), feed.size());
    REQUIRE(v.qty == 400);                              // the 'E' volume is counted
    REQUIRE(v.vwap() == Catch::Approx(1000000.0));      // priced at the resting order's price
}

TEST_CASE("full-day VWAP is the size-weighted average of E and P volume", "[tca][vwap]") {
    std::vector<unsigned char> feed;
    // Resting 100 @ $100.0000, fully executed via 'E'.
    {
        std::vector<unsigned char> m;
        m.push_back('A');
        be16(m, 1); be16(m, 0); be48(m, 1000);
        be64(m, 1);
        m.push_back('B');
        be32(m, 100);
        for (int i = 0; i < 8; ++i) m.push_back(' ');
        be32(m, 1000000);
        frame(feed, m);
    }
    {
        std::vector<unsigned char> m;
        m.push_back('E');
        be16(m, 1); be16(m, 0); be48(m, 2000);
        be64(m, 1); be32(m, 100); be64(m, 2000);
        frame(feed, m);
    }
    // Plus a 100-share hidden trade print at $102.0000.
    {
        std::vector<unsigned char> m;
        m.push_back('P');
        be16(m, 1); be16(m, 0); be48(m, 3000);
        be64(m, 0);
        m.push_back('B');
        be32(m, 100);
        for (int i = 0; i < 8; ++i) m.push_back(' ');
        be32(m, 1020000);
        be64(m, 3000);
        frame(feed, m);
    }

    const auto v = compute_full_day_vwap(feed.data(), feed.size());
    REQUIRE(v.qty == 200);
    REQUIRE(v.vwap() == Catch::Approx(1010000.0));  // (100*100.00 + 100*102.00)/200 = 101.00
}
