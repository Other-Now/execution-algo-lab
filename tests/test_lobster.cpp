#include <catch2/catch_test_macros.hpp>
#include <catch2/matchers/catch_matchers_floating_point.hpp>

#include <cstdio>
#include <string>
#include <vector>

#include "exsim/replay/book.hpp"
#include "exsim/replay/lobster.hpp"
#include "exsim/replay/lobster_book_csv.hpp"
#include "exsim/replay/source.hpp"

using namespace exsim;
using namespace exsim::replay;

namespace {

// Records everything a handler can be told, so a test can assert on which hooks
// fired for which row rather than only on the end state.
struct Recorder {
    struct Trade {
        Side side;
        Price price;
        Qty qty;
        Timestamp t;
    };
    std::vector<Timestamp> ticks;
    std::vector<Trade> trades;
    std::vector<Trade> visible_trades;
    std::vector<LobsterBookRow> snapshots;

    void on_message(Timestamp t) { ticks.push_back(t); }
    void on_add(std::uint64_t, Side, Price, Qty, Timestamp) {}
    void on_execute(std::uint64_t, Qty, Timestamp) {}
    void on_execute_with_price(std::uint64_t, Qty, Price, Timestamp) {}
    void on_cancel(std::uint64_t, Qty, Timestamp) {}
    void on_delete(std::uint64_t, Timestamp) {}
    void on_replace(std::uint64_t, std::uint64_t, Price, Qty, Timestamp) {}
    void on_trade(Side s, Price p, Qty q, Timestamp t) { trades.push_back({s, p, q, t}); }
    void on_visible_trade(Side s, Price p, Qty q, Timestamp t) { visible_trades.push_back({s, p, q, t}); }
    void on_snapshot(const std::vector<Level>& bids, const std::vector<Level>& asks, Timestamp) {
        snapshots.push_back(LobsterBookRow{asks, bids});
    }
};

// A handler with none of the optional hooks: it must still compile against the
// LOBSTER source, which is the whole point of detecting them with `requires`.
struct MinimalHandler {
    int trades{0};
    void on_message(Timestamp) {}
    void on_add(std::uint64_t, Side, Price, Qty, Timestamp) {}
    void on_execute(std::uint64_t, Qty, Timestamp) {}
    void on_execute_with_price(std::uint64_t, Qty, Price, Timestamp) {}
    void on_cancel(std::uint64_t, Qty, Timestamp) {}
    void on_delete(std::uint64_t, Timestamp) {}
    void on_replace(std::uint64_t, std::uint64_t, Price, Qty, Timestamp) {}
    void on_trade(Side, Price, Qty, Timestamp) { ++trades; }
};

template <class Handler>
void walk(const std::string& messages, const std::string& book, Handler& h) {
    LobsterBookCsv csv(book.data(), book.size());
    lobster_walk(messages.data(), messages.size(), &csv, h);
}

bool file_exists(const std::string& path) {
    std::FILE* f = std::fopen(path.c_str(), "rb");
    if (!f) return false;
    std::fclose(f);
    return true;
}

}  // namespace

TEST_CASE("LOBSTER timestamps parse to nanoseconds", "[lobster]") {
    auto ns = [](const std::string& s) {
        return detail::parse_time_ns(s.data(), s.data() + s.size());
    };
    // 09:30:00.004241176 -- the first row of the AAPL sample.
    CHECK(ns("34200.004241176") == 34200004241176ULL);
    // A short fraction is a fraction, not a nanosecond count: .5 s is 5e8 ns.
    CHECK(ns("34200.5") == 34200500000000ULL);
    CHECK(ns("34200") == 34200000000000ULL);
    // More than nanosecond precision is truncated, not misread.
    CHECK(ns("1.0000000009") == 1000000000ULL);
}

TEST_CASE("LOBSTER integers parse with the right signedness", "[lobster]") {
    auto i64 = [](const std::string& s) {
        return detail::parse_int<std::int64_t>(s.data(), s.data() + s.size());
    };
    auto u64 = [](const std::string& s) {
        return detail::parse_int<std::uint64_t>(s.data(), s.data() + s.size());
    };
    CHECK(i64("-1") == -1);
    CHECK(i64("5853300") == 5853300);
    CHECK(u64("16113575") == 16113575ULL);
    // A negative into an unsigned must not wrap to ~1.8e19.
    CHECK(u64("-1") == 0ULL);
}

TEST_CASE("the orderbook CSV drops absent levels and orders them best-first", "[lobster]") {
    // Two levels per side; the second ask is LOBSTER's "no such level" sentinel,
    // paired with its usual -9999999999 size.
    const std::string book =
        "5859400,200,5853300,18,9999999999,0,5853000,150\n";
    LobsterBookCsv csv(book.data(), book.size());
    LobsterBookRow row;
    REQUIRE(csv.next(row));

    REQUIRE(row.asks.size() == 1);
    CHECK(row.asks[0].price == 5859400);
    CHECK(row.asks[0].shares == 200);

    REQUIRE(row.bids.size() == 2);
    CHECK(row.bids[0].price == 5853300);
    CHECK(row.bids[0].shares == 18);
    CHECK(row.bids[1].price == 5853000);
    CHECK(row.bids[1].shares == 150);

    CHECK_FALSE(csv.next(row));
}

TEST_CASE("only executions reach the tape, and only visible ones touch the queue", "[lobster]") {
    // One row of each event type that matters. Columns:
    //   time, type, order_id, size, price, direction
    const std::string messages =
        "34200.0,1,111,18,5853300,1\n"    // submit    -> no trade
        "34200.1,2,111,5,5853300,1\n"     // cancel    -> no trade
        "34200.2,3,111,13,5853300,1\n"    // delete    -> no trade
        "34200.3,4,222,100,5853400,1\n"   // visible execution
        "34200.4,5,0,50,5853500,-1\n"     // hidden execution
        "34200.5,7,0,0,-1,-1\n";          // halt -- price field is a status code
    const std::string book =
        "5859400,200,5853300,18\n"
        "5859400,200,5853300,13\n"
        "5859400,200,5853000,150\n"
        "5859400,200,5853400,100\n"
        "5859500,300,5853400,100\n"
        "5859500,300,5853400,100\n";

    Recorder r;
    walk(messages, book, r);

    // Every row ticks the clock exactly once -- that is what keeps the message
    // and orderbook files aligned.
    CHECK(r.ticks.size() == 6);
    CHECK(r.snapshots.size() == 6);

    // Submits, cancels and deletes move displayed size, which the snapshot
    // already carries in full; they are not trades.
    REQUIRE(r.trades.size() == 2);
    CHECK(r.trades[0].price == 5853400);
    CHECK(r.trades[0].qty == 100);
    CHECK(r.trades[0].side == Side::kBuy);
    CHECK(r.trades[1].price == 5853500);
    CHECK(r.trades[1].side == Side::kSell);

    // Hidden liquidity consumes no displayed size, so it must not advance a
    // resting child order's queue position.
    REQUIRE(r.visible_trades.size() == 1);
    CHECK(r.visible_trades[0].price == 5853400);
    CHECK(r.visible_trades[0].qty == 100);

    CHECK(r.ticks[0] == 34200000000000ULL);
    CHECK(r.snapshots[0].bids.at(0).price == 5853300);
    CHECK(r.snapshots[2].bids.at(0).shares == 150);
}

TEST_CASE("a handler without the optional hooks still compiles and sees the tape", "[lobster]") {
    const std::string messages =
        "34200.3,4,222,100,5853400,1\n"
        "34200.4,5,0,50,5853500,-1\n";
    const std::string book =
        "5859400,200,5853400,100\n"
        "5859500,300,5853400,100\n";

    MinimalHandler h;
    walk(messages, book, h);
    CHECK(h.trades == 2);
}

TEST_CASE("CRLF line endings parse identically", "[lobster]") {
    const std::string messages = "34200.3,4,222,100,5853400,1\r\n";
    const std::string book = "5859400,200,5853400,100\r\n";

    Recorder r;
    walk(messages, book, r);
    REQUIRE(r.trades.size() == 1);
    CHECK(r.trades[0].qty == 100);
    CHECK(r.trades[0].side == Side::kBuy);
    REQUIRE(r.snapshots.size() == 1);
    CHECK(r.snapshots[0].bids.at(0).shares == 100);
}

TEST_CASE("snapshots replace the book wholesale", "[lobster][book]") {
    Book b;
    b.add(Side::kBuy, 100, 500, 1);
    b.add(Side::kSell, 200, 500, 2);

    b.apply_snapshot({{99, 10}, {98, 20}}, {{201, 30}});
    CHECK(b.best_bid().value() == 99);
    CHECK(b.best_bid_size() == 10);
    CHECK(b.best_ask().value() == 201);
    CHECK(b.size_at(Side::kBuy, 100) == 0);  // the pre-snapshot level is gone

    // References cannot survive a snapshot: it carries no order identities, so
    // reducing by the old ref must be a no-op rather than silently hitting a
    // level that now belongs to different orders.
    CHECK_FALSE(b.reduce(1, 10).ok);
    CHECK(b.best_bid_size() == 10);
}

// The measurement that decided the LOBSTER design (see replay/lobster.hpp): a
// level-10 message file is not a complete order-by-order log, so a book
// reconstructed from it alone cannot track LOBSTER's own. Tagged out of the
// default run -- it needs the ~110 MB AAPL download -- but it is the evidence
// behind that choice, so it stays runnable: `exsim_tests "[.real]"`.
TEST_CASE("reconstruction from the message file alone cannot track the published book",
          "[.real][lobster]") {
    const std::string dir = "data/lobster";
    const std::string msg = lobster_message_path(dir, "AAPL");
    const std::string ob = lobster_orderbook_path(dir, "AAPL");
    if (!file_exists(msg) || !file_exists(ob)) {
        WARN("data/lobster not present -- run tools/fetch_lobster.py --with-orderbook");
        return;
    }

    struct Reconstructor {
        Book book;
        LobsterBookCsv* csv;
        LobsterBookRow row;
        long compared = 0, bbo_match = 0;
        bool primed = false;

        void check() {
            if (!primed) return;
            if (!csv->next(row)) return;
            if (row.bids.empty() || row.asks.empty()) return;
            ++compared;
            auto bb = book.best_bid();
            auto ba = book.best_ask();
            if (bb && ba && *bb == row.bids[0].price && *ba == row.asks[0].price) ++bbo_match;
        }

        void on_message(Timestamp) {
            check();
            primed = true;
        }
        void on_add(std::uint64_t r, Side s, Price p, Qty q, Timestamp) { book.add(s, p, q, r); }
        void on_execute(std::uint64_t r, Qty q, Timestamp) { book.reduce(r, q); }
        void on_execute_with_price(std::uint64_t r, Qty q, Price, Timestamp) { book.reduce(r, q); }
        void on_cancel(std::uint64_t r, Qty q, Timestamp) { book.reduce(r, q); }
        void on_delete(std::uint64_t r, Timestamp) { book.remove(r); }
        void on_replace(std::uint64_t o, std::uint64_t n, Price p, Qty q, Timestamp) {
            book.replace(o, n, p, q);
        }
        void on_trade(Side, Price, Qty, Timestamp) {}
    };

    // Drive the reconstruction off the raw message rows, mapping them the way an
    // order-by-order feed would, and diff against the published book.
    LobsterBookCsv published(ob);
    Reconstructor rec;
    rec.csv = &published;

    struct ToOrderEvents {
        Reconstructor* rec;
        void on_message(Timestamp t) { rec->on_message(t); }
        void on_add(std::uint64_t, Side, Price, Qty, Timestamp) {}
        void on_execute(std::uint64_t, Qty, Timestamp) {}
        void on_execute_with_price(std::uint64_t, Qty, Price, Timestamp) {}
        void on_cancel(std::uint64_t, Qty, Timestamp) {}
        void on_delete(std::uint64_t, Timestamp) {}
        void on_replace(std::uint64_t, std::uint64_t, Price, Qty, Timestamp) {}
        void on_trade(Side, Price, Qty, Timestamp) {}
    };

    MappedFile messages(msg);
    const char* p = reinterpret_cast<const char*>(messages.data());
    const char* const end = p + messages.size();
    while (p < end) {
        const char* eol = detail::find_char(p, end, '\n');
        const char* line_end = eol;
        while (line_end > p && (line_end[-1] == '\r' || line_end[-1] == '\n')) --line_end;
        if (line_end > p) {
            const char* f[6];
            const char* g[6];
            int n = 0;
            const char* cur = p;
            while (n < 6 && cur <= line_end) {
                const char* comma = detail::find_char(cur, line_end, ',');
                f[n] = cur;
                g[n] = comma;
                ++n;
                cur = comma + 1;
            }
            if (n == 6) {
                const Timestamp t = detail::parse_time_ns(f[0], g[0]);
                const int type = detail::parse_int<int>(f[1], g[1]);
                const auto ref = detail::parse_int<std::uint64_t>(f[2], g[2]);
                const auto shares = detail::parse_int<Qty>(f[3], g[3]);
                const Price price = detail::parse_int<Price>(f[4], g[4]);
                const int direction = detail::parse_int<int>(f[5], g[5]);
                rec.on_message(t);
                const Side side = direction > 0 ? Side::kBuy : Side::kSell;
                if (shares > 0 && price > 0 && price < kLobsterNoPrice) {
                    if (type == 1) rec.on_add(ref, side, price, shares, t);
                    else if (type == 2) rec.on_cancel(ref, shares, t);
                    else if (type == 3) rec.on_delete(ref, t);
                    else if (type == 4) rec.on_execute(ref, shares, t);
                }
            }
        }
        p = eol + 1;
    }

    REQUIRE(rec.compared > 100000);
    const double match = static_cast<double>(rec.bbo_match) / static_cast<double>(rec.compared);
    WARN("BBO match rate from message-file reconstruction: " << 100.0 * match << "%");
    // Nowhere near usable. This asserts the finding, so that if a future LOBSTER
    // file ever were a complete log the test fails loudly and the design note in
    // replay/lobster.hpp gets revisited.
    CHECK(match < 0.10);
}
