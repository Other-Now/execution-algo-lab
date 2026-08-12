#pragma once

#include <string>

#include "exsim/replay/feed.hpp"
#include "exsim/replay/lobster.hpp"

// One handle for "where the events come from", so every driver -- the CLI, the
// frontier, the sweeps, the three real-data studies -- can be pointed at either
// a BinaryFILE-framed ITCH file or a LOBSTER symbol-day without caring which.
//
// This is the same duck-typed Handler concept on both sides (feed.hpp:35), so
// `replay` is a template, not a virtual call: no dispatch cost on a path that
// runs hundreds of millions of events.
namespace exsim::replay {

class Source {
public:
    static Source itch(std::string path) {
        Source s;
        s.itch_path_ = std::move(path);
        return s;
    }

    // `dir` is what tools/fetch_lobster.py wrote into (default data/lobster).
    static Source lobster(const std::string& dir, const std::string& symbol,
                          const std::string& date = "2012-06-21", int levels = 10) {
        Source s;
        s.symbol_ = symbol;
        s.message_path_ = lobster_message_path(dir, symbol, date, levels);
        s.orderbook_path_ = lobster_orderbook_path(dir, symbol, date, levels);
        return s;
    }

    bool is_lobster() const { return !message_path_.empty(); }

    // The same source with depth dropped. A volume profile or VWAP benchmark
    // only reads the tape, and LOBSTER's orderbook file is ~90 MB per symbol --
    // worth not touching when nothing is going to look at it.
    Source tape_only() const {
        Source s = *this;
        s.orderbook_path_.clear();
        return s;
    }

    template <class Handler>
    void replay(Handler& h) const {
        replay_window(h, 0, ~Timestamp{0});
    }

    // Replay only [from, to]. On the LOBSTER path this is a large win -- rows
    // outside the window are skipped without decoding, and depth needs no
    // warm-up because it arrives as a per-row snapshot -- which is what makes a
    // panel of hundreds of 30-minute runs finish in minutes instead of hours.
    //
    // The ITCH path ignores the bounds and replays the file: there the book is
    // reconstructed from order-by-order events, so starting mid-file would mean
    // starting with an empty book. Handlers already filter by their own horizon,
    // so this is a speed hint, never a correctness one.
    template <class Handler>
    void replay_window(Handler& h, Timestamp from, Timestamp to) const {
        if (is_lobster())
            lobster_walk_files(message_path_, orderbook_path_, h, from, to);
        else
            replay_file(itch_path_, h);
    }

    // For error messages and CSV columns.
    const std::string& symbol() const { return symbol_; }
    const std::string& message_path() const { return message_path_; }
    const std::string& orderbook_path() const { return orderbook_path_; }
    const std::string& itch_path() const { return itch_path_; }

    std::string describe() const {
        return is_lobster() ? symbol_ + " (LOBSTER)" : itch_path_;
    }

private:
    std::string itch_path_;
    std::string symbol_;
    std::string message_path_;
    std::string orderbook_path_;
};

// First and last timestamp in a source -- the natural default horizon, and what
// every driver needs before it can express t0/t1 as fractions of the session.
struct TimeRange {
    Timestamp first{0}, last{0};
};

namespace detail {
struct TimeRangeHandler {
    TimeRange* out;
    bool seen{false};
    void on_message(Timestamp t) {
        if (!seen) {
            out->first = t;
            seen = true;
        }
        out->last = t;
    }
    void on_add(std::uint64_t, Side, Price, Qty, Timestamp) {}
    void on_execute(std::uint64_t, Qty, Timestamp) {}
    void on_execute_with_price(std::uint64_t, Qty, Price, Timestamp) {}
    void on_cancel(std::uint64_t, Qty, Timestamp) {}
    void on_delete(std::uint64_t, Timestamp) {}
    void on_replace(std::uint64_t, std::uint64_t, Price, Qty, Timestamp) {}
    void on_trade(Side, Price, Qty, Timestamp) {}
};
}  // namespace detail

inline TimeRange scan_time_range(const Source& src) {
    TimeRange r;
    detail::TimeRangeHandler h{&r};
    src.replay(h);
    return r;
}

}  // namespace exsim::replay
