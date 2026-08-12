#include <catch2/catch_test_macros.hpp>

#include <cstdint>
#include <vector>

#include "exsim/algos/liquidity_seeking.hpp"
#include "exsim/core/parent_order.hpp"
#include "exsim/fill/matching.hpp"
#include "exsim/replay/book.hpp"

using namespace exsim;

namespace {

MarketState make_book(Price bid, Qty bid_sz, Price ask, Qty ask_sz, Timestamp t = 0) {
    MarketState m;
    m.t = t;
    m.bid = bid;
    m.ask = ask;
    m.bid_sz = bid_sz;
    m.ask_sz = ask_sz;
    m.depth_bid = {{bid, bid_sz}};
    m.depth_ask = {{ask, ask_sz}};
    return m;
}

ExecState state_at(Timestamp now, Qty remaining, Timestamp t1, WorkingOrder w = {}) {
    ExecState s;
    s.remaining = remaining;
    s.t_now = now;
    s.t0 = 0;
    s.t1 = t1;
    s.working = w;
    return s;
}

// The depth gate is measured against a running average of far-touch size, so a
// single tick has no baseline to compare against. Feed it a quiet book first.
void warm_up(algos::LiquiditySeekingAlgo& algo, Qty far_size, int ticks = 50) {
    for (int i = 0; i < ticks; ++i)
        algo.on_tick(make_book(100, far_size, 101, far_size), state_at(1, 10000, 1'000'000'000ULL));
}

}  // namespace

TEST_CASE("liquidity-seeking rests passively on a quiet book", "[liquidity_seeking]") {
    ParentOrder parent{Side::kBuy, 10000, 0, 1'000'000'000ULL};
    algos::LiquiditySeekingAlgo algo(parent, {});
    warm_up(algo, 200);

    const auto actions = algo.on_tick(make_book(100, 200, 101, 200),
                                      state_at(1, 10000, 1'000'000'000ULL));
    REQUIRE(actions.size() == 1);
    CHECK(actions[0].action == ChildAction::kPostLimit);
    // A buyer joins the bid; posting on the ask would be crossing.
    CHECK(actions[0].limit_price == 100);
    CHECK(actions[0].qty > 0);
}

TEST_CASE("an unusually deep far touch plus an adverse signal triggers a cross",
          "[liquidity_seeking]") {
    ParentOrder parent{Side::kBuy, 10000, 0, 1'000'000'000ULL};
    algos::LiquiditySeekingAlgo::Params p;
    p.use_signal = true;
    algos::LiquiditySeekingAlgo algo(parent, p);
    warm_up(algo, 200);

    // Ask side suddenly five times its usual depth, and the bid holds far more
    // size than the ask -- an uptick is coming, which is adverse for a buyer.
    const auto actions = algo.on_tick(make_book(100, 5000, 101, 1000),
                                      state_at(1, 10000, 1'000'000'000ULL));
    REQUIRE(actions.size() == 2);
    CHECK(actions[0].action == ChildAction::kCancel);
    CHECK(actions[1].action == ChildAction::kMarketable);
    // Never take more than is displayed at the touch.
    CHECK(actions[1].qty <= 1000);
    CHECK(algo.stats().crossed == 1);
    CHECK(algo.stats().crossed_signal == 1);
}

TEST_CASE("the same deep book with no adverse signal keeps resting",
          "[liquidity_seeking]") {
    ParentOrder parent{Side::kBuy, 10000, 0, 1'000'000'000ULL};
    algos::LiquiditySeekingAlgo::Params p;
    p.use_signal = true;
    algos::LiquiditySeekingAlgo algo(parent, p);
    warm_up(algo, 200);

    // Deep ask, but the ask holds more size than the bid: the next tick is more
    // likely down, which is in a buyer's favour, so there is no hurry.
    const auto actions = algo.on_tick(make_book(100, 500, 101, 5000),
                                      state_at(1, 10000, 1'000'000'000ULL));
    REQUIRE(actions.size() == 1);
    CHECK(actions[0].action == ChildAction::kPostLimit);
    CHECK(algo.stats().crossed == 0);
}

TEST_CASE("disabling the signal removes signal-driven crossings",
          "[liquidity_seeking]") {
    ParentOrder parent{Side::kBuy, 10000, 0, 1'000'000'000ULL};
    algos::LiquiditySeekingAlgo::Params p;
    p.use_signal = false;
    algos::LiquiditySeekingAlgo algo(parent, p);
    warm_up(algo, 200);

    // Identical to the crossing case above; only the gate is off. Early in the
    // horizon nothing else is urgent, so it must rest.
    const auto actions = algo.on_tick(make_book(100, 5000, 101, 1000),
                                      state_at(1, 10000, 1'000'000'000ULL));
    REQUIRE(actions.size() == 1);
    CHECK(actions[0].action == ChildAction::kPostLimit);
    CHECK(algo.stats().crossed_signal == 0);
}

TEST_CASE("falling behind schedule forces a cross even with no signal",
          "[liquidity_seeking]") {
    ParentOrder parent{Side::kBuy, 10000, 0, 1'000'000'000ULL};
    algos::LiquiditySeekingAlgo::Params p;
    p.use_signal = false;
    algos::LiquiditySeekingAlgo algo(parent, p);
    warm_up(algo, 2000);

    // 80% through the horizon with nothing done: far past urgency_frac.
    const auto actions = algo.on_tick(make_book(100, 500, 101, 2000),
                                      state_at(800'000'000ULL, 10000, 1'000'000'000ULL));
    REQUIRE(actions.size() == 2);
    CHECK(actions[1].action == ChildAction::kMarketable);
    CHECK(algo.stats().crossed_late == 1);
}

TEST_CASE("a thin far touch blocks crossing however urgent things are",
          "[liquidity_seeking]") {
    ParentOrder parent{Side::kBuy, 10000, 0, 1'000'000'000ULL};
    algos::LiquiditySeekingAlgo::Params p;
    p.use_signal = false;
    algos::LiquiditySeekingAlgo algo(parent, p);
    warm_up(algo, 5000);

    // Very late, but the ask has collapsed to a fraction of its usual depth --
    // crossing here would walk the book, which is the cost this algo exists to
    // avoid. It waits and the blocked attempt is recorded.
    const auto actions = algo.on_tick(make_book(100, 500, 101, 10),
                                      state_at(900'000'000ULL, 10000, 1'000'000'000ULL));
    REQUIRE(actions.size() == 1);
    CHECK(actions[0].action == ChildAction::kPostLimit);
    CHECK(algo.stats().blocked_no_depth == 1);
    CHECK(algo.stats().crossed == 0);
}

TEST_CASE("a stale resting order escalates to taking", "[liquidity_seeking]") {
    ParentOrder parent{Side::kBuy, 10000, 0, 100'000'000'000ULL};
    algos::LiquiditySeekingAlgo::Params p;
    p.use_signal = false;
    p.max_rest = 1'000'000'000ULL;  // 1 s
    algos::LiquiditySeekingAlgo algo(parent, p);
    warm_up(algo, 2000);

    WorkingOrder w;
    w.active = true;
    w.price = 100;
    w.qty = 200;
    w.posted_t = 0;

    // Only 2% through the horizon, so not late; the order has simply sat for
    // 10 s without filling.
    const auto actions = algo.on_tick(make_book(100, 500, 101, 2000),
                                      state_at(10'000'000'000ULL, 10000, 100'000'000'000ULL, w));
    REQUIRE(actions.size() == 2);
    CHECK(actions[1].action == ChildAction::kMarketable);
    CHECK(algo.stats().crossed_stale == 1);
    CHECK(algo.stats().crossed_late == 0);
}

TEST_CASE("at the horizon it cancels first, then takes the whole remainder",
          "[liquidity_seeking]") {
    ParentOrder parent{Side::kBuy, 10000, 0, 1'000'000'000ULL};
    algos::LiquiditySeekingAlgo algo(parent, {});

    WorkingOrder w;
    w.active = true;
    w.price = 100;
    w.qty = 500;

    const auto actions = algo.on_tick(make_book(100, 500, 101, 10),
                                      state_at(1'000'000'000ULL, 4000, 1'000'000'000ULL, w));
    REQUIRE(actions.size() == 2);
    // The cancel has to come first: leaving the passive order working would let
    // it fill on top of the marketable one and over-fill the parent.
    CHECK(actions[0].action == ChildAction::kCancel);
    CHECK(actions[1].action == ChildAction::kMarketable);
    CHECK(actions[1].qty == 4000);
}

TEST_CASE("a completed parent stops producing orders", "[liquidity_seeking]") {
    ParentOrder parent{Side::kBuy, 10000, 0, 1'000'000'000ULL};
    algos::LiquiditySeekingAlgo algo(parent, {});
    CHECK(algo.on_tick(make_book(100, 500, 101, 500), state_at(1, 0, 1'000'000'000ULL)).empty());
}

TEST_CASE("a seller mirrors the buyer's logic", "[liquidity_seeking]") {
    ParentOrder parent{Side::kSell, 10000, 0, 1'000'000'000ULL};
    algos::LiquiditySeekingAlgo::Params p;
    p.use_signal = true;
    algos::LiquiditySeekingAlgo algo(parent, p);
    warm_up(algo, 200);

    // A seller rests on the ask.
    auto actions = algo.on_tick(make_book(100, 200, 101, 200),
                                state_at(1, 10000, 1'000'000'000ULL));
    REQUIRE(actions.size() == 1);
    CHECK(actions[0].limit_price == 101);

    // For a seller the adverse case is a DOWNtick, i.e. the ask holding more
    // size than the bid -- the opposite of the buyer's trigger.
    actions = algo.on_tick(make_book(100, 1000, 101, 5000), state_at(1, 10000, 1'000'000'000ULL));
    REQUIRE(actions.size() == 2);
    CHECK(actions[1].action == ChildAction::kMarketable);
    CHECK(actions[1].qty <= 1000);  // capped by the bid it is hitting
}

TEST_CASE("re-posting at the same price keeps queue position, a re-peg loses it",
          "[liquidity_seeking][fill]") {
    // The order-management rule the algo depends on: only a genuine price change
    // sends us to the back of the queue.
    replay::Book book;
    book.add(Side::kBuy, 100, 300, 1);
    book.add(Side::kBuy, 99, 700, 2);

    auto w = fill::post_passive(book, Side::kBuy, 500, 100);
    CHECK(w.shares_ahead == 300);

    // Some of the queue ahead of us cancels.
    fill::on_cancel_at_level(w, Side::kBuy, Side::kBuy, 100, 200);
    CHECK(w.shares_ahead == 100);

    // Re-pegging down to 99 re-snapshots against that level's resting size.
    auto repegged = fill::post_passive(book, Side::kBuy, 500, 99);
    CHECK(repegged.shares_ahead == 700);
}
