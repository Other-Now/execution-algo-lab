#include <catch2/catch_test_macros.hpp>

#include "exsim/fill/matching.hpp"
#include "exsim/replay/book.hpp"

using namespace exsim;
using namespace exsim::replay;
using namespace exsim::fill;

TEST_CASE("post_passive snapshots the displayed size resting ahead at that price", "[fill]") {
    Book b;
    b.add(Side::kBuy, 100, 700, 1);
    auto w = post_passive(b, Side::kBuy, 300, 100);
    REQUIRE(w.active);
    REQUIRE(w.shares_ahead == 700);
    REQUIRE(w.qty == 300);
}

TEST_CASE("queue-position: no fill until cumulative traded volume clears shares_ahead", "[fill]") {
    WorkingOrder w{true, /*price=*/100, /*qty=*/300, /*shares_ahead=*/700};

    // 400 shares trade at our price -- still 300 ahead of us.
    auto f1 = on_trade_at_level(w, Side::kBuy, Side::kBuy, 100, 400, 1);
    REQUIRE_FALSE(f1.has_value());
    REQUIRE(w.shares_ahead == 300);
    REQUIRE(w.qty == 300);  // untouched

    // Another 300 clears the queue exactly -- still no overflow into us.
    auto f2 = on_trade_at_level(w, Side::kBuy, Side::kBuy, 100, 300, 2);
    REQUIRE_FALSE(f2.has_value());
    REQUIRE(w.shares_ahead == 0);

    // Now trades start filling us.
    auto f3 = on_trade_at_level(w, Side::kBuy, Side::kBuy, 100, 120, 3);
    REQUIRE(f3.has_value());
    REQUIRE(f3->qty == 120);
    REQUIRE(f3->kind == FillKind::kPassive);
    REQUIRE(w.qty == 180);
    REQUIRE(w.active);

    // A big trade finishes us off; excess beyond our remaining qty is not ours.
    auto f4 = on_trade_at_level(w, Side::kBuy, Side::kBuy, 100, 1000, 4);
    REQUIRE(f4.has_value());
    REQUIRE(f4->qty == 180);
    REQUIRE(w.qty == 0);
    REQUIRE_FALSE(w.active);
}

TEST_CASE("a trade at a different price or side never touches our working order", "[fill]") {
    WorkingOrder w{true, 100, 300, 700};
    auto f = on_trade_at_level(w, Side::kBuy, Side::kBuy, 101, 400, 1);
    REQUIRE_FALSE(f.has_value());
    REQUIRE(w.shares_ahead == 700);

    auto f2 = on_trade_at_level(w, Side::kBuy, Side::kSell, 100, 400, 1);
    REQUIRE_FALSE(f2.has_value());
    REQUIRE(w.shares_ahead == 700);
}

TEST_CASE("cancels move us up in queue but can never themselves produce a fill", "[fill]") {
    WorkingOrder w{true, 100, 300, 50};
    // A cancel bigger than what's left ahead of us must not overflow into a fill.
    on_cancel_at_level(w, Side::kBuy, Side::kBuy, 100, 500);
    REQUIRE(w.shares_ahead == 0);
    REQUIRE(w.qty == 300);  // still fully unfilled
    REQUIRE(w.active);
}

TEST_CASE("fill_marketable walks and consumes the book, returns a marketable Fill", "[fill]") {
    Book b;
    b.add(Side::kSell, 100, 100, 1);
    b.add(Side::kSell, 101, 100, 2);
    auto f = fill_marketable(b, Side::kBuy, 150, 42);
    REQUIRE(f.qty == 150);
    REQUIRE(f.kind == FillKind::kMarketable);
    REQUIRE(f.t == 42);
    REQUIRE(b.size_at(Side::kSell, 100) == 0);
    REQUIRE(b.size_at(Side::kSell, 101) == 50);
}
