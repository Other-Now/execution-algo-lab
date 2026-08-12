// Generates a small, valid BinaryFILE-framed ITCH 5.0 stream for one
// synthetic symbol: enough Add/Execute/Cancel/Replace/Delete/Trade activity
// on both sides of a non-crossing book to drive the sim end-to-end without
// needing gigabytes of real feed. Same technique as itch-orderbook's
// tools/gen_synthetic.cpp (a live-order mirror so every op references an
// order the book actually has), extended with occasional 'P' Trade prints
// (non-displayed liquidity), randomized inter-message timestamp gaps so a
// tick cadence in nanoseconds is meaningful, and touch-biased removals (see
// below) so the best price actually moves over the file instead of just
// accumulating size forever at a fixed touch.
//
//   usage: exsim_gen [num_adds] [out_file]   (default: 200000 -> data/sample.NASDAQ_ITCH50)

#include <cstdint>
#include <cstdio>
#include <random>
#include <string>
#include <vector>

#include "exsim/replay/book.hpp"

namespace {

void be16(std::vector<unsigned char>& v, std::uint16_t x) {
    v.push_back(static_cast<unsigned char>(x >> 8));
    v.push_back(static_cast<unsigned char>(x));
}
void be32(std::vector<unsigned char>& v, std::uint32_t x) {
    v.push_back(static_cast<unsigned char>(x >> 24));
    v.push_back(static_cast<unsigned char>(x >> 16));
    v.push_back(static_cast<unsigned char>(x >> 8));
    v.push_back(static_cast<unsigned char>(x));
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

int main(int argc, char** argv) {
    const long num_adds = argc > 1 ? std::stol(argv[1]) : 200000;
    const std::string out_path = argc > 2 ? argv[2] : "data/sample.NASDAQ_ITCH50";

    std::vector<unsigned char> out;
    std::mt19937_64 rng(42);
    std::uniform_int_distribution<int> depth_ticks(1, 20);
    std::uniform_int_distribution<int> shares_d(1, 500);
    std::uniform_int_distribution<int> coin(0, 99);
    std::uniform_int_distribution<int> ts_gap(50, 300);  // ns between messages
    constexpr std::int32_t kMid = 1000000;                // $100.0000
    constexpr std::uint16_t kLocate = 1;
    std::uint64_t ts = 0;

    auto stamp = [&](std::vector<unsigned char>& m) {
        be16(m, kLocate);
        be16(m, 0);
        be48(m, ts);
        ts += static_cast<std::uint64_t>(ts_gap(rng));
    };

    { std::vector<unsigned char> m; m.push_back('S'); stamp(m); m.push_back('O'); frame(out, m); }

    struct Live {
        std::uint64_t ref;
        char side;
        std::int32_t price;
        std::uint32_t shares;
    };
    std::vector<Live> live;
    std::uint64_t next_ref = 1;

    // Mirrors the same book any replay of this file will build, purely so the
    // generator can find "what's resting at the current best price" in O(1)
    // instead of rescanning `live` for it.
    exsim::replay::Book book;

    auto price_for = [&](char side) {
        return (side == 'B') ? kMid - depth_ticks(rng) * 100 : kMid + depth_ticks(rng) * 100;
    };

    auto emit_add = [&](char side) {
        const auto sh = static_cast<std::uint32_t>(shares_d(rng));
        const auto px = static_cast<std::int32_t>(price_for(side));
        std::vector<unsigned char> m;
        m.push_back('A');
        stamp(m);
        be64(m, next_ref);
        m.push_back(static_cast<unsigned char>(side));
        be32(m, sh);
        for (int i = 0; i < 8; ++i) m.push_back(' ');
        be32(m, static_cast<std::uint32_t>(px));
        frame(out, m);
        book.add(side == 'B' ? exsim::Side::kBuy : exsim::Side::kSell, px, sh, next_ref);
        live.push_back({next_ref++, side, px, sh});
    };

    // Real books churn fastest right at the touch (that's where marketable
    // flow and cancel/replace activity concentrate); a removal that's uniform
    // over ALL live orders instead lets the touch level's resting size just
    // random-walk upward forever without ever hitting zero, so the best price
    // never moves for the entire file. Bias removals toward the current best
    // price on a random side most of the time, with a uniform fallback so
    // deeper levels still churn occasionally too.
    auto pick_index = [&]() -> std::size_t {
        if (std::uniform_int_distribution<int>(0, 99)(rng) < 70) {
            const char side = std::uniform_int_distribution<int>(0, 1)(rng) == 0 ? 'B' : 'S';
            const auto best = (side == 'B') ? book.best_bid() : book.best_ask();
            if (best) {
                std::vector<std::size_t> at_touch;
                for (std::size_t k = 0; k < live.size(); ++k)
                    if (live[k].side == side && live[k].price == *best) at_touch.push_back(k);
                if (!at_touch.empty())
                    return at_touch[std::uniform_int_distribution<std::size_t>(0, at_touch.size() - 1)(rng)];
            }
        }
        return std::uniform_int_distribution<std::size_t>(0, live.size() - 1)(rng);
    };
    auto swap_remove = [&](std::size_t i) {
        live[i] = live.back();
        live.pop_back();
    };

    for (long i = 0; i < num_adds; ++i) {
        emit_add((i & 1) ? 'B' : 'S');

        if (live.size() < 8) continue;
        const int r = coin(rng);
        if (r < 40) {  // Delete
            const std::size_t idx = pick_index();
            std::vector<unsigned char> m;
            m.push_back('D');
            stamp(m);
            be64(m, live[idx].ref);
            frame(out, m);
            book.remove(live[idx].ref);
            swap_remove(idx);
        } else if (r < 55) {  // Cancel 1 share
            const std::size_t idx = pick_index();
            std::vector<unsigned char> m;
            m.push_back('X');
            stamp(m);
            be64(m, live[idx].ref);
            be32(m, 1);
            frame(out, m);
            book.reduce(live[idx].ref, 1);
            if (--live[idx].shares == 0) swap_remove(idx);
        } else if (r < 68) {  // Execute 1 share (no price on the wire -- it's the resting order's price)
            const std::size_t idx = pick_index();
            std::vector<unsigned char> m;
            m.push_back('E');
            stamp(m);
            be64(m, live[idx].ref);
            be32(m, 1);
            be64(m, ts);  // match number, unused by this sim
            frame(out, m);
            book.reduce(live[idx].ref, 1);
            if (--live[idx].shares == 0) swap_remove(idx);
        } else if (r < 76) {  // Replace: retire old ref, install new on the same side
            const std::size_t idx = pick_index();
            const Live old = live[idx];
            const auto sh = static_cast<std::uint32_t>(shares_d(rng));
            const auto px = static_cast<std::int32_t>(price_for(old.side));
            std::vector<unsigned char> m;
            m.push_back('U');
            stamp(m);
            be64(m, old.ref);
            be64(m, next_ref);
            be32(m, sh);
            be32(m, static_cast<std::uint32_t>(px));
            frame(out, m);
            book.replace(old.ref, next_ref, px, sh);
            live[idx] = {next_ref++, old.side, px, sh};
        } else if (r < 82) {  // Trade print: non-displayed liquidity trading near mid
            const char side = (i & 1) ? 'B' : 'S';
            const auto sh = static_cast<std::uint32_t>(shares_d(rng));
            std::vector<unsigned char> m;
            m.push_back('P');
            stamp(m);
            be64(m, 0);  // order ref: unused (non-displayed order, not in our book)
            m.push_back(static_cast<unsigned char>(side));
            be32(m, sh);
            for (int k = 0; k < 8; ++k) m.push_back(' ');
            be32(m, static_cast<std::uint32_t>(kMid + (side == 'B' ? -50 : 50)));
            be64(m, ts);  // match number, unused
            frame(out, m);
        }
    }

    FILE* f = std::fopen(out_path.c_str(), "wb");
    if (!f) {
        std::fprintf(stderr, "cannot open %s\n", out_path.c_str());
        return 1;
    }
    std::fwrite(out.data(), 1, out.size(), f);
    std::fclose(f);
    std::printf("wrote %s: %zu bytes, %ld adds, %zu still resting, ts range [0, %llu]\n", out_path.c_str(),
               out.size(), num_adds, live.size(), static_cast<unsigned long long>(ts));
    return 0;
}
