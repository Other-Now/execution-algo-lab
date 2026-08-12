#pragma once

#include <cstdint>

namespace exsim {

// Prices are ITCH-style integer ticks: 1/10000 of a dollar (matches
// itch-orderbook's on-wire representation, so no conversion at the boundary).
using Price = std::int64_t;
using Qty = std::int64_t;
using Timestamp = std::uint64_t;  // nanoseconds since midnight, per ITCH

enum class Side { kBuy, kSell };

inline Side opposite(Side s) { return s == Side::kBuy ? Side::kSell : Side::kBuy; }

constexpr Price kPriceScale = 10000;

inline double to_dollars(Price p) { return static_cast<double>(p) / kPriceScale; }

}  // namespace exsim
