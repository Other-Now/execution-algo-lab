#pragma once

#include <cstddef>
#include <cstdint>
#include <string>

// Reuses itch-orderbook's decode primitives -- the part that's genuinely hard
// to get right (endianness, framing, ITCH field layout) and already has a
// golden-file test suite behind it. Everything past decode (the depth book,
// the replay clock, trade-print capture) is new: itch-orderbook's own book
// types only expose best-of-book, not depth/sizes/trade prints.
#include "itch/core/endian.hpp"
#include "itch/protocol/messages.hpp"

#include "exsim/core/types.hpp"
#include "exsim/replay/mapped_file.hpp"  // itch::MmapFile on POSIX, Win32 mapping elsewhere

namespace exsim::replay {

// ITCH 5.0 Trade Message ('P'): type,locate(2),tracking(2),ts(6),ref(8),
// side(1),shares(4),stock(8),price(4),match(8) = 44 bytes. Not decoded by
// itch-orderbook (it only counts non-book message types), but the sim needs
// it: non-displayed (hidden/reserve) orders trade via 'P' with no matching
// Add in the book, and that volume still belongs in a VWAP/POV profile.
struct TradeMsg {
    const unsigned char* p;
    std::uint64_t timestamp() const noexcept { return itch::load_be48(p + 5); }
    char side() const noexcept { return static_cast<char>(p[19]); }
    std::uint32_t shares() const noexcept { return itch::load_be32(p + 20); }
    std::uint32_t price() const noexcept { return itch::load_be32(p + 32); }
};

inline Side to_side(char c) { return c == 'B' ? Side::kBuy : Side::kSell; }

// Handler concept (duck-typed, no virtual dispatch on the hot path):
//   void on_add(uint64_t ref, Side side, Price price, Qty shares, Timestamp t);
//   void on_execute(uint64_t ref, Qty shares, Timestamp t);              // E
//   void on_execute_with_price(uint64_t ref, Qty shares, Price px, Timestamp t);  // C
//   void on_cancel(uint64_t ref, Qty shares, Timestamp t);               // X
//   void on_delete(uint64_t ref, Timestamp t);                           // D
//   void on_replace(uint64_t old_ref, uint64_t new_ref, Price price, Qty shares, Timestamp t);  // U
//   void on_trade(Side side, Price price, Qty shares, Timestamp t);      // P (hidden liquidity)
//   void on_message(Timestamp t);                                       // called for every frame, incl. ones ignored above
template <class Handler>
inline void replay_walk(const unsigned char* data, std::size_t size, Handler& h) {
    std::size_t off = 0;
    while (off + 2 <= size) {
        const std::uint16_t len = itch::load_be16(data + off);
        if (len == 0) break;
        if (off + 2 + len > size) break;
        const unsigned char* msg = data + off + 2;
        const char type = static_cast<char>(msg[0]);
        // Universal header: type(1),locate(2),tracking(2),ts(6) -- every ITCH
        // message carries its timestamp at this offset, but only a few of
        // itch-orderbook's per-type structs bother exposing it.
        const Timestamp ts = static_cast<Timestamp>(itch::load_be48(msg + 5));
        h.on_message(ts);

        switch (type) {
            case 'A':
            case 'F': {
                itch::AddOrder m{msg};
                h.on_add(m.order_ref(), to_side(m.side()), static_cast<Price>(m.price()),
                         static_cast<Qty>(m.shares()), ts);
                break;
            }
            case 'E': {
                itch::OrderExecuted m{msg};
                h.on_execute(m.order_ref(), static_cast<Qty>(m.executed_shares()), ts);
                break;
            }
            case 'C': {
                itch::OrderExecutedWithPrice m{msg};
                h.on_execute_with_price(m.order_ref(), static_cast<Qty>(m.executed_shares()),
                                        static_cast<Price>(m.exec_price()), ts);
                break;
            }
            case 'X': {
                itch::OrderCancel m{msg};
                h.on_cancel(m.order_ref(), static_cast<Qty>(m.canceled_shares()), ts);
                break;
            }
            case 'D': {
                itch::OrderDelete m{msg};
                h.on_delete(m.order_ref(), ts);
                break;
            }
            case 'U': {
                itch::OrderReplace m{msg};
                h.on_replace(m.original_ref(), m.new_ref(), static_cast<Price>(m.price()),
                             static_cast<Qty>(m.shares()), ts);
                break;
            }
            case 'P': {
                TradeMsg m{msg};
                h.on_trade(to_side(m.side()), static_cast<Price>(m.price()),
                           static_cast<Qty>(m.shares()), ts);
                break;
            }
            default:
                break;
        }
        off += 2 + len;
    }
}

// Convenience: map a BinaryFILE-framed ITCH file and walk it.
template <class Handler>
inline void replay_file(const std::string& path, Handler& h) {
    MappedFile file(path);
    replay_walk(file.data(), file.size(), h);
}

}  // namespace exsim::replay
