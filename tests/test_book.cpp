#include <catch2/catch_test_macros.hpp>

#include "exsim/replay/book.hpp"

using namespace exsim;
using namespace exsim::replay;

TEST_CASE("Book: best bid/ask and sizes track adds", "[book]") {
    Book b;
    b.add(Side::kBuy, 100, 500, 1);
    b.add(Side::kBuy, 99, 300, 2);
    b.add(Side::kSell, 101, 200, 3);

    REQUIRE(b.best_bid().value() == 100);
    REQUIRE(b.best_ask().value() == 101);
    REQUIRE(b.best_bid_size() == 500);
    REQUIRE(b.best_ask_size() == 200);
    REQUIRE(b.size_at(Side::kBuy, 99) == 300);
    REQUIRE(b.size_at(Side::kBuy, 42) == 0);
}

TEST_CASE("Book: reduce partially, then fully, removes the level", "[book]") {
    Book b;
    b.add(Side::kBuy, 100, 500, 1);
    auto t1 = b.reduce(1, 200);
    REQUIRE(t1.ok);
    REQUIRE(t1.qty == 200);
    REQUIRE(b.size_at(Side::kBuy, 100) == 300);

    auto t2 = b.reduce(1, 1000);  // over-reduce clamps to what's left
    REQUIRE(t2.qty == 300);
    REQUIRE(b.best_bid() == std::nullopt);
}

TEST_CASE("Book: reduce on an unknown ref is a no-op", "[book]") {
    Book b;
    auto t = b.reduce(999, 10);
    REQUIRE_FALSE(t.ok);
}

TEST_CASE("Book: remove deletes the whole order and reports the level touched", "[book]") {
    Book b;
    b.add(Side::kSell, 101, 400, 5);
    auto t = b.remove(5);
    REQUIRE(t.ok);
    REQUIRE(t.side == Side::kSell);
    REQUIRE(t.price == 101);
    REQUIRE(t.qty == 400);
    REQUIRE(b.best_ask() == std::nullopt);
}

TEST_CASE("Book: replace moves an order to a new price/ref, same side", "[book]") {
    Book b;
    b.add(Side::kBuy, 100, 500, 1);
    auto t = b.replace(1, 2, 105, 300);
    REQUIRE(t.ok);
    REQUIRE(t.price == 100);
    REQUIRE(b.size_at(Side::kBuy, 100) == 0);
    REQUIRE(b.size_at(Side::kBuy, 105) == 300);
    REQUIRE(b.best_bid().value() == 105);
}

TEST_CASE("Book: walk reads liquidity without mutating; consume removes it", "[book]") {
    Book b;
    b.add(Side::kSell, 101, 100, 1);
    b.add(Side::kSell, 102, 100, 2);

    auto w = b.walk(Side::kBuy, 150);  // buyer takes from asks_
    REQUIRE(w.filled == 150);
    REQUIRE(b.size_at(Side::kSell, 101) == 100);  // untouched

    auto c = b.consume(Side::kBuy, 150);
    REQUIRE(c.filled == 150);
    REQUIRE(c.avg_price == w.avg_price);
    REQUIRE(b.size_at(Side::kSell, 101) == 0);
    REQUIRE(b.size_at(Side::kSell, 102) == 50);
}

TEST_CASE("Book: consume is a size-weighted average across levels", "[book]") {
    Book b;
    b.add(Side::kSell, 100, 100, 1);
    b.add(Side::kSell, 200, 100, 2);
    auto c = b.consume(Side::kBuy, 200);
    REQUIRE(c.filled == 200);
    REQUIRE(c.avg_price == 150.0);
}

TEST_CASE("Book: consume caps at available displayed depth (partial fill)", "[book]") {
    Book b;
    b.add(Side::kSell, 100, 50, 1);
    auto c = b.consume(Side::kBuy, 200);
    REQUIRE(c.filled == 50);
    REQUIRE(c.avg_price == 100.0);
}
