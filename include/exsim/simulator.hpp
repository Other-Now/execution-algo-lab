#pragma once

#include <cmath>
#include <cstdint>
#include <optional>
#include <string>

#include "exsim/core/blotter.hpp"
#include "exsim/core/parent_order.hpp"
#include "exsim/fill/matching.hpp"
#include "exsim/replay/book.hpp"
#include "exsim/replay/feed.hpp"
#include "exsim/replay/source.hpp"

namespace exsim {

struct SimConfig {
    Timestamp tick_interval{1000};   // ns between algo.on_tick() calls
    std::size_t depth_levels{5};     // book depth levels handed to the algo
    // Permanent-impact price shift (in price ticks) per share, applied only
    // to OUR marketable fills: they inject volume beyond what's on the
    // historical tape, so without this the sim would be unrealistically
    // cheap for large parents (DESIGN.md's "modeled impact feedback"). Our
    // passive fills are not given extra impact -- they ride volume that was
    // already going to trade on the tape regardless of us.
    double impact_gamma{0.0};
};

// Drives one parent order against one replay file: feeds ITCH messages into
// a depth book, calls the algo on a fixed time cadence, executes whatever it
// returns through fill/matching.hpp, and tracks everything TCA needs. Models
// the replay::replay_walk Handler concept directly (see feed.hpp).
class Simulator {
public:
    Simulator(ParentOrder parent, ExecutionAlgo& algo, SimConfig cfg)
        : parent_(parent), algo_(algo), cfg_(cfg), next_tick_(parent.t0) {}

    void run(const std::string& path) {
        replay::replay_file(path, *this);
        finalize();
    }

    // Same, over either feed. For a LOBSTER symbol-day depth arrives through
    // on_snapshot instead of order-by-order events; everything past that -- the
    // tick loop, the fill engine, impact, TCA -- is identical.
    void run(const replay::Source& src) {
        // Only the parent's own horizon can affect it: every handler here
        // already discards events outside [t0,t1], so restricting the replay is
        // a speed hint that cannot change a result. See Source::replay_window.
        src.replay_window(*this, parent_.t0, parent_.t1);
        finalize();
    }

    // Same, over an already-in-memory ITCH buffer -- lets tests drive a whole
    // parent order end to end without needing a data file on disk.
    void run(const unsigned char* data, std::size_t size) {
        replay::replay_walk(data, size, *this);
        finalize();
    }

    // --- replay::replay_walk Handler interface -----------------------------

    void on_message(Timestamp t) {
        last_ts_ = t;
        while (next_tick_ <= t && next_tick_ <= parent_.t1 && filled_ < parent_.qty) {
            do_tick(next_tick_);
            next_tick_ += cfg_.tick_interval;
        }
    }

    void on_add(std::uint64_t ref, Side side, Price price, Qty shares, Timestamp) {
        book_.add(side, price, shares, ref);
    }

    void on_execute(std::uint64_t ref, Qty shares, Timestamp t) {
        handle_trade_touch(book_.reduce(ref, shares), t, -1);
    }

    void on_execute_with_price(std::uint64_t ref, Qty shares, Price px, Timestamp t) {
        handle_trade_touch(book_.reduce(ref, shares), t, px);
    }

    void on_cancel(std::uint64_t ref, Qty shares, Timestamp) {
        const auto touch = book_.reduce(ref, shares);
        if (touch.ok) fill::on_cancel_at_level(working_, parent_.side, touch.side, touch.price, touch.qty);
    }

    void on_delete(std::uint64_t ref, Timestamp) {
        const auto touch = book_.remove(ref);
        if (touch.ok) fill::on_cancel_at_level(working_, parent_.side, touch.side, touch.price, touch.qty);
    }

    void on_replace(std::uint64_t old_ref, std::uint64_t new_ref, Price price, Qty shares, Timestamp) {
        const auto touch = book_.replace(old_ref, new_ref, price, shares);
        if (touch.ok) fill::on_cancel_at_level(working_, parent_.side, touch.side, touch.price, touch.qty);
    }

    void on_trade(Side, Price price, Qty qty, Timestamp t) {
        if (t < parent_.t0 || t > parent_.t1 || qty <= 0) return;
        volume_since_tick_ += qty;
        market_volume_total_ += qty;
        interval_notional_ += static_cast<double>(price) * static_cast<double>(qty);
        interval_qty_ += qty;
        last_trade_price_ = price;
    }

    // --- optional hooks, used by the LOBSTER source only --------------------

    // Published depth replaces the book wholesale. Our own marketable fills
    // consumed liquidity from the previous snapshot; this restores it, which is
    // the same "the historical tape does not react to our orders" simplification
    // the ITCH path makes -- just visible sooner, since a snapshot lands on
    // every message rather than only where the tape happened to refill.
    // Permanent impact is still carried separately, as a price offset.
    void on_snapshot(const std::vector<Level>& bids, const std::vector<Level>& asks, Timestamp) {
        book_.apply_snapshot(bids, asks);
    }

    // An execution against DISPLAYED size at a price where our own passive child
    // order may be resting: this is what advances its queue position. Volume is
    // already counted by on_trade, which fires for the same event, so this does
    // the queue work only.
    void on_visible_trade(Side resting_side, Price price, Qty qty, Timestamp t) {
        if (t < parent_.t0 || t > parent_.t1 || qty <= 0) return;
        auto f = fill::on_trade_at_level(working_, parent_.side, resting_side, price, qty, t);
        record_passive(f);
    }

    // --- results ------------------------------------------------------------

    const Blotter& blotter() const { return blotter_; }
    Qty filled() const { return filled_; }
    Price arrival_mid() const { return arrival_mid_; }
    Qty market_volume_total() const { return market_volume_total_; }
    double interval_vwap() const {
        return interval_qty_ > 0 ? interval_notional_ / static_cast<double>(interval_qty_) : 0.0;
    }

    // Market volume to use as the participation-rate denominator: if the
    // parent finished before t1, participation should be measured against
    // volume up to THAT point, not the whole horizon -- otherwise a fast,
    // aggressive algo and a slow one that only just squeaks in by t1 would
    // wrongly report the same participation rate (both are filled_qty over
    // the SAME full-day total) even though the fast one traded a much bigger
    // share of the volume while it was actually working the order.
    Qty participation_volume() const { return completed_ ? market_volume_at_completion_ : market_volume_total_; }

private:
    // The tick grid (t0, t0+interval, t0+2*interval, ...) generally doesn't
    // land exactly on t1, so the "force-complete" branch in do_tick
    // (t_now >= t1) would otherwise never fire and a small leftover remainder
    // would silently never trade. Guarantee one last tick at the horizon end.
    void finalize() {
        if (filled_ < parent_.qty) do_tick(parent_.t1);
    }

    void note_progress() {
        if (!completed_ && filled_ >= parent_.qty) {
            completed_ = true;
            market_volume_at_completion_ = market_volume_total_;
        }
    }

    void handle_trade_touch(const replay::Book::LevelTouch& touch, Timestamp t, Price px_hint) {
        if (!touch.ok || t < parent_.t0 || t > parent_.t1) return;
        volume_since_tick_ += touch.qty;
        market_volume_total_ += touch.qty;
        const Price px = px_hint >= 0 ? px_hint : touch.price;
        interval_notional_ += static_cast<double>(px) * static_cast<double>(touch.qty);
        interval_qty_ += touch.qty;
        last_trade_price_ = px;

        auto f = fill::on_trade_at_level(working_, parent_.side, touch.side, touch.price, touch.qty, t);
        record_passive(f);
    }

    // A passive child order can still be resting when the parent is otherwise
    // complete (an algo that escalated to crossing rather than cancelling first,
    // say). Filling it anyway would over-fill the parent, so the remainder is
    // clamped and the order retired.
    void record_passive(std::optional<Fill>& f) {
        if (!f) return;
        const Qty room = parent_.qty - filled_;
        if (room <= 0) {
            working_ = WorkingOrder{};
            return;
        }
        if (f->qty > room) f->qty = room;
        f->mid_at_fill = current_mid();
        f->impact_offset_at_fill = rounded_offset();
        blotter_.record(*f);
        filled_ += f->qty;
        note_progress();
        if (filled_ >= parent_.qty) working_ = WorkingOrder{};
    }

    Price current_mid() const {
        const auto bb = book_.best_bid();
        const auto ba = book_.best_ask();
        if (!bb || !ba) return 0;
        return adj((*bb + *ba) / 2);
    }

    // impact_offset_ accumulates as a double (see field comment): gamma*qty
    // for one child slice is routinely a fraction of a price tick, and
    // rounding it to an integer before accumulating would silently zero out
    // permanent impact for any gradual (small-slice) execution schedule.
    Price rounded_offset() const { return static_cast<Price>(std::llround(impact_offset_)); }
    Price adj(Price raw) const { return raw + rounded_offset(); }

    MarketState make_market_state(Timestamp t) const {
        MarketState m;
        m.t = t;
        if (auto bb = book_.best_bid()) m.bid = adj(*bb);
        if (auto ba = book_.best_ask()) m.ask = adj(*ba);
        m.bid_sz = book_.best_bid_size();
        m.ask_sz = book_.best_ask_size();
        for (const auto& lv : book_.depth(Side::kBuy, cfg_.depth_levels))
            m.depth_bid.push_back({adj(lv.price), lv.shares});
        for (const auto& lv : book_.depth(Side::kSell, cfg_.depth_levels))
            m.depth_ask.push_back({adj(lv.price), lv.shares});
        m.volume_since_last_tick = volume_since_tick_;
        m.last_trade_price = last_trade_price_;
        return m;
    }

    double signed_impact(Qty qty) const {
        const double shift = cfg_.impact_gamma * static_cast<double>(qty);
        return parent_.side == Side::kBuy ? shift : -shift;
    }

    void do_tick(Timestamp t) {
        const MarketState market = make_market_state(t);
        if (arrival_mid_ == 0 && market.has_book()) arrival_mid_ = market.mid();

        ExecState state;
        state.remaining = parent_.qty - filled_;
        state.t_now = t;
        state.t0 = parent_.t0;
        state.t1 = parent_.t1;
        state.working = working_;

        for (const auto& a : algo_.on_tick(market, state)) {
            if (a.action == ChildAction::kMarketable && a.qty > 0) {
                const auto w = book_.consume(parent_.side, a.qty);
                if (w.filled > 0) {
                    const Price px = adj(static_cast<Price>(std::llround(w.avg_price)));
                    const Price mid_for_decomp = market.has_book() ? market.mid() : px;
                    blotter_.record(Fill{t, px, w.filled, FillKind::kMarketable, mid_for_decomp, rounded_offset()});
                    filled_ += w.filled;
                    note_progress();
                    impact_offset_ += signed_impact(w.filled);
                }
            } else if (a.action == ChildAction::kPostLimit && a.qty > 0) {
                // Re-asserting the SAME price keeps our place in the queue: an
                // exchange only sends an order to the back of the line when its
                // price changes. Re-pegging to a new price is a cancel/replace,
                // and pays for it -- shares_ahead is re-snapshotted from
                // whatever is resting at the new level.
                if (working_.active && working_.price == a.limit_price) {
                    working_.qty = a.qty;
                } else {
                    working_ = fill::post_passive(book_, parent_.side, a.qty, a.limit_price);
                    working_.posted_t = t;
                }
            } else if (a.action == ChildAction::kCancel) {
                working_ = WorkingOrder{};
            }
        }
        volume_since_tick_ = 0;
    }

    ParentOrder parent_;
    ExecutionAlgo& algo_;
    SimConfig cfg_;

    replay::Book book_;
    WorkingOrder working_;
    Blotter blotter_;

    Timestamp next_tick_;
    Timestamp last_ts_{0};
    Qty filled_{0};
    double impact_offset_{0.0};
    Price arrival_mid_{0};

    Qty volume_since_tick_{0};
    Qty market_volume_total_{0};
    double interval_notional_{0.0};
    Qty interval_qty_{0};
    Price last_trade_price_{0};

    bool completed_{false};
    Qty market_volume_at_completion_{0};
};

}  // namespace exsim
