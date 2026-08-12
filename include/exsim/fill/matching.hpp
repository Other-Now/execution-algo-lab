#pragma once

#include <algorithm>
#include <cmath>
#include <optional>

#include "exsim/core/blotter.hpp"
#include "exsim/core/parent_order.hpp"
#include "exsim/replay/book.hpp"

namespace exsim::fill {

// Marketable (aggressive) child order: walk the opposite side of the book,
// consuming displayed liquidity top-down. Fill price is the size-weighted
// average of what got consumed. Partial if the book doesn't have enough
// displayed depth -- left for the algo to notice via ExecState.remaining on
// its next tick, per DESIGN.md ("either stop, or model slippage into the
// next tick" -- this sim stops; slippage-into-next-tick is not modeled).
inline Fill fill_marketable(replay::Book& book, Side side, Qty qty, Timestamp t) {
    const auto w = book.consume(side, qty);
    return Fill{t, static_cast<Price>(std::llround(w.avg_price)), w.filled, FillKind::kMarketable};
}

// Passive (limit) child order: record the displayed size already resting
// ahead of us at `price` right now. We do not insert our own size into the
// shared Book (which models the market excluding us), so there's nothing to
// undo on cancel -- the WorkingOrder itself is the only state.
inline WorkingOrder post_passive(const replay::Book& book, Side side, Qty qty, Price price) {
    WorkingOrder w;
    w.active = true;
    w.price = price;
    w.qty = qty;
    w.shares_ahead = book.size_at(side, price);
    return w;
}

// A TRADE (Execute/ExecuteWithPrice, or a Trade print) at our own resting
// price/side: depletes shares_ahead, and anything beyond what was ahead of
// us becomes our own (partial) fill. This is the FIFO queue-position model:
// we only start filling once cumulative volume traded at our price meets or
// exceeds what was resting ahead of us when we posted.
inline std::optional<Fill> on_trade_at_level(WorkingOrder& w, Side working_side, Side event_side,
                                             Price event_price, Qty event_qty, Timestamp t) {
    if (!w.active || working_side != event_side || w.price != event_price || event_qty <= 0)
        return std::nullopt;
    const Qty overflow = event_qty - w.shares_ahead;
    w.shares_ahead = std::max<Qty>(0, w.shares_ahead - event_qty);
    if (overflow <= 0) return std::nullopt;
    const Qty filled = std::min(overflow, w.qty);
    if (filled <= 0) return std::nullopt;
    w.qty -= filled;
    const Fill f{t, event_price, filled, FillKind::kPassive};
    if (w.qty <= 0) w.active = false;
    return f;
}

// A non-trade removal (Cancel/Delete/the vacated side of a Replace) at our
// resting price/side: moves us up in the queue (fewer shares ahead) but,
// unlike a trade, can never itself produce a fill.
inline void on_cancel_at_level(WorkingOrder& w, Side working_side, Side event_side,
                               Price event_price, Qty event_qty) {
    if (!w.active || working_side != event_side || w.price != event_price || event_qty <= 0) return;
    w.shares_ahead = std::max<Qty>(0, w.shares_ahead - event_qty);
}

}  // namespace exsim::fill
