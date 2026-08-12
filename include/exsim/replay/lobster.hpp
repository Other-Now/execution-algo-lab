#pragma once

#include <charconv>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <string>
#include <type_traits>
#include <vector>

#include "exsim/core/market_state.hpp"
#include "exsim/core/types.hpp"
#include "exsim/replay/lobster_book_csv.hpp"
#include "exsim/replay/mapped_file.hpp"

// A second replay SOURCE behind the same Handler concept as the ITCH walker in
// feed.hpp. Nothing downstream -- Simulator, the volume-profile pass, the VWAP
// benchmark handler, the signal samplers -- knows which one produced the events,
// which is the same transport-agnostic split itch-orderbook draws between its
// framers and its book.
//
// Why a second source: the only real ITCH file available here is a truncated
// pre-market head (03:03 -> 09:04), so it has no regular session, no intraday
// volume shape and unrepresentative depth. LOBSTER publishes a free sample day
// reconstructed from NASDAQ TotalView-ITCH covering exactly the regular session
// (09:30:00 -> 16:00:00), which is what every statistic here needs.
//
// LOBSTER ships two row-aligned CSVs per symbol -- for AAPL 2012-06-21 both are
// exactly 400,391 rows. The message file, one row per event, no header:
//     time_seconds, event_type, order_id, size, price(1/10000 $), direction
// Event types: 1 submit, 2 partial cancel, 3 delete, 4 execute visible limit
// order, 5 execute hidden order, 6 cross trade, 7 trading halt.
// direction: 1 = the resting order is on the BID, -1 = on the ASK. Note that is
// the side of the *resting* order, so an execution with direction=1 is
// seller-initiated.
//
// --- Why depth comes from the orderbook file, not from replay::Book ----------
//
// This repo reconstructs books from raw events everywhere else, so consuming
// LOBSTER's published book instead is a deliberate exception, and it is forced:
// a level-10 message file is NOT a complete order-by-order log. It omits the
// submission of any order that was outside the top 10 levels when it arrived
// (and every order resting from the pre-open), then happily cancels and executes
// against those orders later. Measured on AAPL 2012-06-21: 9.3% of executions
// and 3.6% of deletions reference an order id the file never submits, covering
// 11.8% of all executed shares.
//
// That is not a small drift to paper over. Reconstructing from the message file
// alone and diffing against LOBSTER's own book, row by row over all 400,390
// comparable rows, reproduces its BBO on **0.85% of rows** -- the missing
// pre-open depth sits above the reconstructed touch almost immediately and never
// heals. Seeding the first published snapshot does not rescue it (0.49%), since
// the omitted orders are spread through the day, not just at the open.
//
// So depth is taken from the published snapshot on every row, and the message
// file supplies the tape (which trades happened, at what price and size). The
// from-scratch book reconstruction remains exercised end to end by the ITCH path
// and its golden tests -- see replay/book.hpp and feed.hpp.
namespace exsim::replay {

enum class LobsterEvent : int {
    kSubmit = 1,
    kCancel = 2,
    kDelete = 3,
    kExecuteVisible = 4,
    kExecuteHidden = 5,
    kCross = 6,
    kHalt = 7,
};

// Drives a Handler from a LOBSTER symbol-day (message CSV + orderbook CSV).
//
// Handlers get the feed.hpp events they already implement, plus two optional
// hooks detected with a requires-expression so that no existing handler has to
// change to compile against this source:
//
//   on_snapshot(const std::vector<Level>& bids, const std::vector<Level>& asks, Timestamp)
//       the published depth after this row, best-first.
//   on_visible_trade(Side resting_side, Price, Qty, Timestamp)
//       an execution against DISPLAYED liquidity, which is what depletes a
//       resting child order's queue position. Hidden executions deliberately do
//       not fire it: they consume no displayed size, exactly as ITCH 'P' prints
//       don't in the ITCH path.
//
// Every execution -- visible, hidden or cross -- is also reported through the
// ordinary `on_trade`, so volume-counting handlers written for ITCH (the VWAP
// benchmark, the volume profile) total the tape correctly with no changes.
// `book_csv` may be null: the message file alone carries the tape, which is all
// a volume-profile or VWAP pass needs. Anything that has to see DEPTH -- the
// simulator, the signal study -- does need it, and gets no snapshots without it.
//
// [from, to] restricts dispatch to a time window. Rows outside it are skipped
// after reading only their timestamp, and the orderbook row is stepped over
// without decoding. This is what makes a panel of hundreds of 30-minute runs
// practical: depth arrives as a per-row snapshot, so a window needs no warm-up
// from earlier in the session -- the first snapshot inside it already describes
// the book completely.
template <class Handler>
inline void lobster_walk(const char* messages, std::size_t messages_size, LobsterBookCsv* book_csv,
                         Handler& h, Timestamp from = 0,
                         Timestamp to = ~Timestamp{0}) {
    LobsterBookRow row;

    const char* p = messages;
    const char* const end = p + messages_size;

    while (p < end) {
        const char* eol = detail::find_char(p, end, '\n');

        // Cheap gate: parse the leading time field only.
        const char* time_end = detail::find_char(p, eol, ',');
        const Timestamp ts = detail::parse_time_ns(p, time_end);
        if (ts < from || ts > to) {
            if (book_csv) book_csv->skip();
            p = eol + 1;
            continue;
        }

        const bool have_book = book_csv != nullptr && book_csv->next(row);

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
                const auto shares = detail::parse_int<Qty>(f[3], g[3]);
                const Price price = detail::parse_int<Price>(f[4], g[4]);
                const int direction = detail::parse_int<int>(f[5], g[5]);
                const Side side = direction > 0 ? Side::kBuy : Side::kSell;

                h.on_message(t);

                const auto event = static_cast<LobsterEvent>(type);
                const bool priced = price > 0 && price < kLobsterNoPrice;
                if (shares > 0 && priced) {
                    if (event == LobsterEvent::kExecuteVisible) {
                        h.on_trade(side, price, shares, t);
                        if constexpr (requires { h.on_visible_trade(side, price, shares, t); }) {
                            h.on_visible_trade(side, price, shares, t);
                        }
                    } else if (event == LobsterEvent::kExecuteHidden || event == LobsterEvent::kCross) {
                        h.on_trade(side, price, shares, t);
                    }
                    // Submit / cancel / delete move displayed size around, which
                    // the snapshot below already reflects in full. A halt row's
                    // price field is a status code, not a price.
                }

                if (have_book) {
                    if constexpr (requires { h.on_snapshot(row.bids, row.asks, t); }) {
                        h.on_snapshot(row.bids, row.asks, t);
                    }
                }
            }
        }
        p = eol + 1;
    }
}

// An empty or missing `orderbook_path` replays the tape without depth.
template <class Handler>
inline void lobster_walk_files(const std::string& message_path, const std::string& orderbook_path,
                               Handler& h, Timestamp from = 0, Timestamp to = ~Timestamp{0}) {
    MappedFile messages(message_path);
    std::unique_ptr<LobsterBookCsv> book_csv;
    if (!orderbook_path.empty()) book_csv = std::make_unique<LobsterBookCsv>(orderbook_path);
    lobster_walk(reinterpret_cast<const char*>(messages.data()), messages.size(), book_csv.get(), h,
                 from, to);
}

// Conventional file names produced by tools/fetch_lobster.py.
inline std::string lobster_message_path(const std::string& dir, const std::string& symbol,
                                        const std::string& date = "2012-06-21", int levels = 10) {
    return dir + "/" + symbol + "_" + date + "_message_" + std::to_string(levels) + ".csv";
}

inline std::string lobster_orderbook_path(const std::string& dir, const std::string& symbol,
                                          const std::string& date = "2012-06-21", int levels = 10) {
    return dir + "/" + symbol + "_" + date + "_orderbook_" + std::to_string(levels) + ".csv";
}

}  // namespace exsim::replay
