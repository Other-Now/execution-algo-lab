#pragma once

#include <algorithm>
#include <cstdint>
#include <map>
#include <optional>
#include <unordered_map>
#include <vector>

#include "exsim/core/market_state.hpp"
#include "exsim/core/types.hpp"

namespace exsim::replay {

namespace detail {

template <class Map>
inline std::optional<Price> best_of(const Map& m) {
    return m.empty() ? std::nullopt : std::optional<Price>(m.begin()->first);
}

template <class Map>
inline Qty size_at(const Map& m, Price p) {
    auto it = m.find(p);
    return it == m.end() ? 0 : static_cast<Qty>(it->second);
}

template <class Map>
inline void add_amt(Map& m, Price p, Qty shares) {
    m[p] += shares;
}

template <class Map>
inline void erase_amt(Map& m, Price p, Qty shares) {
    auto it = m.find(p);
    if (it == m.end()) return;
    if (shares >= static_cast<Qty>(it->second))
        m.erase(it);
    else
        it->second -= shares;
}

struct WalkResult {
    double avg_price{0.0};
    Qty filled{0};
};

template <class Map>
inline WalkResult walk_of(const Map& m, Qty qty) {
    WalkResult w;
    double notional = 0.0;
    for (auto it = m.begin(); it != m.end() && w.filled < qty; ++it) {
        const Qty take = std::min<Qty>(qty - w.filled, static_cast<Qty>(it->second));
        notional += static_cast<double>(it->first) * static_cast<double>(take);
        w.filled += take;
    }
    w.avg_price = w.filled > 0 ? notional / static_cast<double>(w.filled) : 0.0;
    return w;
}

template <class Map>
inline WalkResult consume_of(Map& m, Qty qty) {
    WalkResult w;
    double notional = 0.0;
    while (w.filled < qty && !m.empty()) {
        auto it = m.begin();
        const Qty take = std::min<Qty>(qty - w.filled, static_cast<Qty>(it->second));
        notional += static_cast<double>(it->first) * static_cast<double>(take);
        w.filled += take;
        if (take >= static_cast<Qty>(it->second))
            m.erase(it);
        else
            it->second -= take;
    }
    w.avg_price = w.filled > 0 ? notional / static_cast<double>(w.filled) : 0.0;
    return w;
}

template <class Map>
inline std::vector<Level> depth_of(const Map& m, std::size_t n) {
    std::vector<Level> out;
    out.reserve(n);
    for (auto it = m.begin(); it != m.end() && out.size() < n; ++it)
        out.push_back({it->first, static_cast<Qty>(it->second)});
    return out;
}

}  // namespace detail

using WalkResult = detail::WalkResult;

// Aggregated market-by-price book for a single symbol (this sim is
// single-symbol, per DESIGN.md). Tracks resting orders by reference so
// Execute/Cancel/Delete/Replace can be reversed against the right side/price,
// but only aggregates *displayed* shares per level -- no per-order FIFO.
//
// Honest simplification: this gives BBO + depth + "shares resting at a price
// when I posted there" (what the passive fill model needs), but not exact
// intra-level time priority against other live orders at that price. See
// fill/matching.hpp for how that's approximated.
class Book {
public:
    void add(Side side, Price price, Qty shares, std::uint64_t ref) {
        if (shares <= 0) return;
        orders_[ref] = OrderRef{side, price, shares};
        if (side == Side::kBuy)
            detail::add_amt(bids_, price, shares);
        else
            detail::add_amt(asks_, price, shares);
    }

    // What level (side, price) a reduce/remove/replace touched, and how much
    // -- the fill engine needs this to tell whether a book event depleted the
    // queue at a price where our own passive child order is resting.
    struct LevelTouch {
        bool ok{false};
        Side side{Side::kBuy};
        Price price{0};
        Qty qty{0};
    };

    // Reduce a resting order by `shares` (Execute/Cancel share this path).
    LevelTouch reduce(std::uint64_t ref, Qty shares) {
        auto it = orders_.find(ref);
        if (it == orders_.end()) return {};
        OrderRef& o = it->second;
        const Qty hit = shares >= o.shares ? o.shares : shares;
        if (o.side == Side::kBuy)
            detail::erase_amt(bids_, o.price, hit);
        else
            detail::erase_amt(asks_, o.price, hit);
        LevelTouch t{true, o.side, o.price, hit};
        if (hit >= o.shares)
            orders_.erase(it);
        else
            o.shares -= hit;
        return t;
    }

    // Remove the whole remaining order (Delete).
    LevelTouch remove(std::uint64_t ref) {
        auto it = orders_.find(ref);
        if (it == orders_.end()) return {};
        const OrderRef o = it->second;
        if (o.side == Side::kBuy)
            detail::erase_amt(bids_, o.price, o.shares);
        else
            detail::erase_amt(asks_, o.price, o.shares);
        orders_.erase(it);
        return LevelTouch{true, o.side, o.price, o.shares};
    }

    LevelTouch replace(std::uint64_t old_ref, std::uint64_t new_ref, Price price, Qty shares) {
        auto it = orders_.find(old_ref);
        if (it == orders_.end()) return {};
        const Side side = it->second.side;
        const Price old_price = it->second.price;
        const Qty old_shares = it->second.shares;
        if (side == Side::kBuy)
            detail::erase_amt(bids_, old_price, old_shares);
        else
            detail::erase_amt(asks_, old_price, old_shares);
        orders_.erase(it);
        add(side, price, shares, new_ref);
        return LevelTouch{true, side, old_price, old_shares};
    }

    // Replace the whole book with a published depth snapshot, best-first.
    //
    // Used only by the LOBSTER path, where depth arrives as a per-row snapshot
    // rather than as order-by-order events -- see replay/lobster.hpp for the
    // measurement that forced that. The by-reference index is cleared too: a
    // snapshot carries no order identities, so any reference retained across one
    // would name an order this book can no longer account for.
    void apply_snapshot(const std::vector<Level>& bids, const std::vector<Level>& asks) {
        bids_.clear();
        asks_.clear();
        orders_.clear();
        for (const auto& lv : bids)
            if (lv.price > 0 && lv.shares > 0) bids_[lv.price] = lv.shares;
        for (const auto& lv : asks)
            if (lv.price > 0 && lv.shares > 0) asks_[lv.price] = lv.shares;
    }

    std::optional<Price> best_bid() const { return detail::best_of(bids_); }
    std::optional<Price> best_ask() const { return detail::best_of(asks_); }

    Qty size_at(Side side, Price price) const {
        return side == Side::kBuy ? detail::size_at(bids_, price) : detail::size_at(asks_, price);
    }

    Qty best_bid_size() const { return bids_.empty() ? 0 : static_cast<Qty>(bids_.begin()->second); }
    Qty best_ask_size() const { return asks_.empty() ? 0 : static_cast<Qty>(asks_.begin()->second); }

    std::vector<Level> depth(Side side, std::size_t n) const {
        return side == Side::kBuy ? detail::depth_of(bids_, n) : detail::depth_of(asks_, n);
    }

    // Read-only walk of the opposite side's displayed liquidity from the top;
    // does not mutate the book. `taker_side` is the side of the incoming
    // marketable order (a buy takes from asks_).
    WalkResult walk(Side taker_side, Qty qty) const {
        return taker_side == Side::kBuy ? detail::walk_of(asks_, qty) : detail::walk_of(bids_, qty);
    }

    // Same, but actually removes the consumed liquidity from the book (used
    // when a marketable child order fills against the live book).
    WalkResult consume(Side taker_side, Qty qty) {
        return taker_side == Side::kBuy ? detail::consume_of(asks_, qty) : detail::consume_of(bids_, qty);
    }

private:
    struct OrderRef {
        Side side;
        Price price;
        Qty shares;
    };

    std::map<Price, Qty, std::greater<Price>> bids_;  // highest first
    std::map<Price, Qty, std::less<Price>> asks_;     // lowest first
    std::unordered_map<std::uint64_t, OrderRef> orders_;
};

}  // namespace exsim::replay
