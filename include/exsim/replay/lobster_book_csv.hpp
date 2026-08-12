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
#include "exsim/replay/mapped_file.hpp"

// LOBSTER's "orderbook" CSV: one row per row of the companion message file, in
// the same order, giving the displayed book AFTER that message as
//
//     ask_px_1, ask_sz_1, bid_px_1, bid_sz_1, ask_px_2, ... (levels 1..N)
//
// This is the depth source for the LOBSTER path -- see the long comment in
// lobster.hpp for the measurement that forced that choice over reconstructing
// the book from the message file.
namespace exsim::replay {

// LOBSTER writes this sentinel for a level that doesn't exist (a book thinner
// than the requested depth). It is not a tradeable price.
constexpr Price kLobsterNoPrice = 9999999999LL;

// Shared by lobster.hpp, which parses the message CSV with the same primitives.
namespace detail {

inline const char* find_char(const char* p, const char* end, char c) {
    while (p < end && *p != c) ++p;
    return p;
}

// from_chars on the two halves of "34200.004241176". The fraction is
// right-padded to nanoseconds, so a short fraction ("34200.5") scales correctly
// instead of being read as 5 ns.
inline Timestamp parse_time_ns(const char* p, const char* end) {
    const char* dot = find_char(p, end, '.');
    std::int64_t secs = 0;
    std::from_chars(p, dot, secs);
    std::int64_t frac = 0;
    int digits = 0;
    if (dot < end) {
        for (const char* fp = dot + 1; fp < end && digits < 9; ++fp, ++digits) {
            if (*fp < '0' || *fp > '9') break;
            frac = frac * 10 + (*fp - '0');
        }
    }
    for (; digits < 9; ++digits) frac *= 10;
    return static_cast<Timestamp>(secs * 1000000000LL + frac);
}

// The sign is handled here rather than left to from_chars so that a negative
// value read into an unsigned T (an order id, say) comes back as 0 -- plainly
// invalid -- instead of wrapping to ~1.8e19 and looking like a real reference.
template <class T>
inline T parse_int(const char* p, const char* end) {
    bool neg = false;
    if (p < end && (*p == '-' || *p == '+')) {
        neg = (*p == '-');
        ++p;
    }
    T v = 0;
    std::from_chars(p, end, v);
    if constexpr (std::is_signed_v<T>) {
        return neg ? static_cast<T>(-v) : v;
    } else {
        return neg ? T{0} : v;
    }
}

}  // namespace detail

struct LobsterBookRow {
    // Best-first. Levels LOBSTER marked absent (the sentinel above) are dropped,
    // so these can be shorter than the file's level count.
    std::vector<Level> asks;
    std::vector<Level> bids;
};

// Reads rows lazily off a mapped file: AAPL's 10-level book is 93 MB over
// 400,391 rows, fine to map but wasteful to materialize all at once.
class LobsterBookCsv {
public:
    explicit LobsterBookCsv(const std::string& path)
        : file_(std::make_unique<MappedFile>(path)),
          p_(reinterpret_cast<const char*>(file_->data())),
          end_(p_ + file_->size()) {}

    // Over an already-in-memory CSV, so tests can drive whole scenarios from an
    // inline string instead of needing a file on disk.
    LobsterBookCsv(const char* data, std::size_t size) : p_(data), end_(data + size) {}

    // Fills `out` with the next row; false at end of file.
    bool next(LobsterBookRow& out) {
        if (p_ >= end_) return false;
        const char* eol = detail::find_char(p_, end_, '\n');
        parse_row(p_, eol, out);
        p_ = eol + 1;
        return true;
    }

    // Advance one row without decoding its 40 integers. The two files are
    // row-aligned, so a caller replaying only part of a session still has to
    // walk every row of this one -- but it does not have to parse them, and
    // parsing is nearly all of the cost on a 170 MB book.
    bool skip() {
        if (p_ >= end_) return false;
        p_ = detail::find_char(p_, end_, '\n') + 1;
        return true;
    }

private:
    static void parse_row(const char* p, const char* end, LobsterBookRow& out) {
        while (end > p && (end[-1] == '\r' || end[-1] == '\n')) --end;
        out.asks.clear();
        out.bids.clear();

        // Fields cycle ask_px, ask_sz, bid_px, bid_sz; `field % 4` says which.
        Price ask_px = 0, bid_px = 0;
        int field = 0;
        const char* cur = p;
        while (cur <= end) {
            const char* comma = detail::find_char(cur, end, ',');
            const auto v = detail::parse_int<std::int64_t>(cur, comma);
            switch (field % 4) {
                case 0: ask_px = v; break;
                case 1:
                    if (ask_px > 0 && ask_px < kLobsterNoPrice && v > 0)
                        out.asks.push_back({ask_px, v});
                    break;
                case 2: bid_px = v; break;
                default:
                    if (bid_px > 0 && bid_px < kLobsterNoPrice && v > 0)
                        out.bids.push_back({bid_px, v});
                    break;
            }
            ++field;
            if (comma >= end) break;
            cur = comma + 1;
        }
    }

    // Held by pointer purely so the in-memory constructor can leave it null;
    // when set it owns the mapping the row pointers walk over.
    std::unique_ptr<MappedFile> file_;
    const char* p_{nullptr};
    const char* end_{nullptr};
};

}  // namespace exsim::replay
