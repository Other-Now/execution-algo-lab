#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>

#include <cstdint>
#include <vector>

#include "exsim/algos/almgren_chriss.hpp"
#include "exsim/algos/pov.hpp"
#include "exsim/algos/twap.hpp"
#include "exsim/simulator.hpp"

using namespace exsim;

namespace {

// Minimal ITCH 5.0 BinaryFILE builder -- same shape as the generator in
// tools/gen_sample.cpp, but small and inline so these tests need no data file.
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

void add_order(std::vector<unsigned char>& out, std::uint64_t ts, std::uint64_t ref, char side,
               std::uint32_t shares, std::int32_t price) {
    std::vector<unsigned char> m;
    m.push_back('A');
    be16(m, 1);
    be16(m, 0);
    be48(m, ts);
    be64(m, ref);
    m.push_back(static_cast<unsigned char>(side));
    be32(m, shares);
    for (int i = 0; i < 8; ++i) m.push_back(' ');
    be32(m, static_cast<std::uint32_t>(price));
    frame(out, m);
}

void execute(std::vector<unsigned char>& out, std::uint64_t ts, std::uint64_t ref, std::uint32_t shares) {
    std::vector<unsigned char> m;
    m.push_back('E');
    be16(m, 1);
    be16(m, 0);
    be48(m, ts);
    be64(m, ref);
    be32(m, shares);
    be64(m, ts);  // match number
    frame(out, m);
}

// A book with plenty of resting depth on both sides, refreshed over time, plus
// a steady trickle of executions so volume-driven algos (POV) have volume to
// participate in. Timestamps span [0, 100000] ns.
std::vector<unsigned char> make_feed() {
    std::vector<unsigned char> out;
    std::uint64_t ref = 1;
    for (int round = 0; round < 100; ++round) {
        const std::uint64_t ts = static_cast<std::uint64_t>(round) * 1000;
        // Deep book: 5 levels a side, 1,000 shares each, so a parent order of a
        // few thousand shares can always be filled from displayed liquidity.
        for (int lvl = 1; lvl <= 5; ++lvl) {
            add_order(out, ts, ref++, 'B', 1000, 1000000 - lvl * 100);
            add_order(out, ts, ref++, 'S', 1000, 1000000 + lvl * 100);
        }
        // Some of that resting size trades away -> market volume for POV.
        if (round > 0) execute(out, ts + 500, ref - 4, 200);
    }
    return out;
}

SimConfig test_cfg() {
    SimConfig cfg;
    cfg.tick_interval = 1000;
    cfg.impact_gamma = 1e-6;
    return cfg;
}

// Checks that hold for ANY algo on ANY feed, per DESIGN.md's property list.
void check_fill_invariants(const Simulator& sim, const ParentOrder& parent) {
    Qty summed = 0;
    for (const auto& f : sim.blotter().fills()) {
        REQUIRE(f.qty > 0);            // no zero or negative fills
        REQUIRE(f.price > 0);          // every fill has a real price
        summed += f.qty;
    }
    // Blotter's running total agrees with the individual fills.
    REQUIRE(summed == sim.blotter().filled_qty());
    // No over-fill, and (because the horizon-end tick force-completes) no
    // under-fill either. The under-fill half is a regression guard: the tick
    // grid rarely lands exactly on t1, so before Simulator::finalize() existed
    // a small remainder was silently left untraded.
    REQUIRE(sim.blotter().filled_qty() == parent.qty);
}

}  // namespace

TEST_CASE("TWAP fills the parent exactly, with well-formed fills", "[simulator][property]") {
    const auto feed = make_feed();
    const ParentOrder parent{Side::kBuy, 3000, 0, 100000};
    auto algo = algos::make_twap(parent);
    Simulator sim(parent, *algo, test_cfg());
    sim.run(feed.data(), feed.size());
    check_fill_invariants(sim, parent);
}

TEST_CASE("Almgren-Chriss fills the parent exactly, at both low and high risk aversion",
          "[simulator][property]") {
    const auto feed = make_feed();
    for (double lambda : {0.0, 1e-2, 1.0}) {
        const ParentOrder parent{Side::kBuy, 3000, 0, 100000};
        algos::AcParams p{0.05, 1e-7, 5e-6, 0.01, lambda};
        auto algo = algos::make_almgren_chriss(parent, p);
        Simulator sim(parent, *algo, test_cfg());
        sim.run(feed.data(), feed.size());
        check_fill_invariants(sim, parent);
    }
}

TEST_CASE("POV fills the parent exactly and never exceeds 100% participation",
          "[simulator][property]") {
    const auto feed = make_feed();
    const ParentOrder parent{Side::kBuy, 3000, 0, 100000};
    algos::PovAlgo algo(parent, /*rho=*/0.2, /*use_signal=*/false, /*imbalance_threshold=*/0.2);
    Simulator sim(parent, algo, test_cfg());
    sim.run(feed.data(), feed.size());
    check_fill_invariants(sim, parent);

    // Participation is our filled qty over market volume; it is a rate and
    // cannot exceed 1 (we never trade more than the whole market did).
    REQUIRE(sim.participation_volume() > 0);
    const double participation =
        static_cast<double>(sim.blotter().filled_qty()) / static_cast<double>(sim.participation_volume());
    REQUIRE(participation <= 1.0);
}

TEST_CASE("a sell parent fills exactly too (sign handling is symmetric)", "[simulator][property]") {
    const auto feed = make_feed();
    const ParentOrder parent{Side::kSell, 3000, 0, 100000};
    auto algo = algos::make_twap(parent);
    Simulator sim(parent, *algo, test_cfg());
    sim.run(feed.data(), feed.size());
    check_fill_invariants(sim, parent);
}

TEST_CASE("the AC trajectory is monotonically decreasing to zero for every lambda",
          "[simulator][property][ac]") {
    const ParentOrder parent{Side::kBuy, 100000, 0, 100};
    for (double lambda : {0.0, 1e-6, 1e-3, 1.0, 10.0}) {
        algos::AcParams p{0.05, 1e-7, 5e-6, 0.01, lambda};
        auto traj = algos::ac_trajectory(parent, p, /*T=*/100.0, /*n_intervals=*/100);

        double prev = traj(0);
        REQUIRE(prev == Catch::Approx(100000.0));  // x(t0) = X
        for (Timestamp t = 1; t <= 100; ++t) {
            const double x = traj(t);
            REQUIRE(x <= prev + 1e-9);  // never increases: we only ever buy more
            REQUIRE(x >= -1e-9);        // never goes negative
            prev = x;
        }
        REQUIRE(traj(100) == Catch::Approx(0.0));  // x(t1) = 0
    }
}
