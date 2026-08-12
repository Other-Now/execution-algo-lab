# execution-algo-lab — execution algorithms, calibrated and measured on real order books

A single-symbol equity execution simulator and TCA harness. Five execution
algorithms (TWAP, VWAP on a forecast volume curve, POV, liquidity-seeking,
Implementation Shortfall via Almgren–Chriss) run against real limit-order-book
data; fills are modelled honestly (book-walk for aggressive orders, FIFO
queue-position for passive ones, re-peg and cancel order management); and the
results are reported with the standard errors that decide whether a difference
is real.

The point of the repo is the **measurement discipline**, not the algorithm count.
Most of the interesting findings here are negative, and they are reported as
such.

```
parent order (side, qty, horizon [t0,t1])
        │
        ▼
┌───────────────────────────────────────────────────────────┐
│  Replay clock  ──drives──►  ExecutionAlgo.on_tick(...)     │
│  (depth book, trade prints)        │                       │
│   ITCH file ─┐                     ▼ child order actions   │
│              ├─► one Handler concept                       │
│   LOBSTER  ──┘              Fill/Matching engine           │
│                                     │  fills (px, qty, t)  │
│                                     ▼                      │
│                              Impact model (perturbs mid)   │
│                                     │                      │
│                                     ▼                      │
│                              Blotter → TCA report          │
└───────────────────────────────────────────────────────────┘
```

---

## Headline results

Real NASDAQ-derived order books: AAPL, AMZN, GOOG, INTC, MSFT on 2012-06-21,
regular session only, from the free [LOBSTER](https://lobsterdata.com) sample.
The panel is 5 symbols × 10 non-overlapping 30-minute windows × 3 sizes ×
**both sides** × 7 algorithms = 2,100 cells, of which **2,002 parent orders
completed** and are reported (a cell where the parent could not fill against 10
published levels is dropped rather than averaged in as a cheap execution).

| finding | number |
|---|---|
| Slippage vs arrival, pooled over both sides | **+2.0 bps**, and no algorithm beats TWAP (\|t\| ≤ 0.23) |
| VWAP tracking error, TWAP → forecast curve → oracle | **4.15 → 2.87 → 0.85 bps** |
| Intraday volume curve, out-of-sample R² on a held-out symbol | **0.50 – 0.79** (flat schedule: 0.00) |
| Order-book imbalance IC at 1 s | **0.036 – 0.178**, and it buys **nothing** in fill price (−0.07 ± 0.56 bps, t = −0.12) |
| Fitted market-impact exponent δ | **0.04 – 0.20**, not the square-root law's 0.5 |

**Both sides of every window is the single most important control here.** Half an
hour in which the price fell makes any buyer look brilliant and any seller look
hopeless. An early single-sided run had the liquidity-seeking algo "beating" TWAP
by 20 bps; pooling both sides showed that entire margin was the market's own
drift. Every number above is drift-neutral.

---

## What the data can and cannot support

The honest framing matters more than the numbers, so it goes first.

**One trading day.** LOBSTER's free sample is 2012-06-21. "N sessions" here means
symbol × intraday window — a cross-section, not a time series of days. The
standard errors describe variation across those cells and nothing else.

**The tape does not react to us.** Depth is replayed from the historical book, so
a parent order consumes liquidity that is then republished on the next snapshot.
This is why the fitted impact exponent lands well below ½ (see below): the only
impact channel available is a child order eating more than one level of displayed
depth, while the square-root law's magnitude in real markets comes largely from
mechanisms a fixed-tape replay cannot reproduce — information leakage, liquidity
providers stepping away, and the order's own footprint persisting.

**Ten levels, one venue.** LOBSTER publishes 10 levels of NASDAQ depth. Orders
large enough to walk past that are censored, which is reported per configuration
rather than silently averaged in.

---

## Data

Two feeds behind one Handler concept (`include/exsim/replay/feed.hpp:35`), so
`Simulator`, the volume-profile pass, the VWAP benchmark and the signal samplers
are identical on both:

- **NASDAQ TotalView-ITCH 5.0** — reuses
  [`itch-orderbook`](https://github.com/Other-Now/itch-orderbook)'s decode
  primitives (endianness, framing, message layout), and reconstructs the book
  from order-by-order events. A committed synthetic sample means the repo runs
  end-to-end on clone with no download.
- **LOBSTER** — the real regular-session data every statistic above is computed
  on. Fetched, never redistributed:

```bash
python tools/fetch_lobster.py          # ~470 MB into data/lobster/ (gitignored)
```

### Why LOBSTER depth is read, not reconstructed

This repo reconstructs books from raw events everywhere else, so consuming
LOBSTER's published book instead is a deliberate exception — and a forced one. A
level-10 message file is **not a complete order-by-order log**: it omits the
submission of any order that was outside the top 10 levels when it arrived, and
every order resting from the pre-open, then cancels and executes against those
orders later. Measured on AAPL: **9.3% of executions and 3.6% of deletions
reference an order id the file never submits**, covering 11.8% of executed shares.

Reconstructing from the message file alone and diffing against LOBSTER's own book,
row by row over all 400,390 comparable rows, reproduces its BBO on **0.85% of
rows**. Seeding the first published snapshot does not rescue it (0.49%) — the
omitted orders are spread through the day, not just at the open. So depth comes
from the published snapshot and the message file supplies the tape.

That measurement is a test, not a footnote: `tests/test_lobster.cpp` asserts the
match rate stays below 10%, so if a future LOBSTER file ever were a complete log,
the test fails loudly and the design note gets revisited.

---

## Results

### 1. The intraday volume curve is real, and it transfers

![volume curve](results/plots/volume_curve.png)

Volume by 30-minute block, as a share of the session (%):

| | 09:30 | 10:00 | 10:30 | 11:00 | 11:30 | 12:00 | 12:30 | 13:00 | 13:30 | 14:00 | 14:30 | 15:00 | 15:30 |
|---|---|---|---|---|---|---|---|---|---|---|---|---|---|
| AAPL | 9.8 | 8.9 | 6.7 | 6.5 | 6.1 | 6.4 | 4.2 | 4.0 | 4.2 | 7.3 | 5.4 | 8.5 | **21.9** |
| AMZN | 8.4 | 8.4 | 12.7 | 8.4 | 3.7 | 4.9 | 4.2 | 4.5 | 4.7 | 6.0 | 3.7 | 8.4 | **21.8** |
| GOOG | 7.6 | 6.6 | 5.9 | 8.5 | 5.5 | 5.2 | 5.9 | 3.7 | 3.9 | 4.0 | 4.0 | 11.3 | **27.9** |
| INTC | 10.4 | 6.8 | 3.9 | 5.9 | 6.4 | 6.7 | 5.4 | 5.0 | 7.4 | 2.8 | 5.2 | 8.7 | **25.5** |
| MSFT | 9.3 | 10.6 | 6.4 | 6.4 | 4.9 | 5.6 | 5.3 | 4.2 | 4.0 | 4.4 | 4.0 | 9.4 | **25.3** |

The textbook U, with the close carrying 22–28% of the day.

A five-parameter double exponential `f(u) = a·e^(−bu) + c·e^(−d(1−u)) + e` is
fitted by Nelder–Mead (`include/exsim/math/nelder_mead.hpp`) on the **pooled
cross-section of the other four symbols**, then applied to the held-out one — so
the symbol being traded contributed nothing to the parameters used to trade it:

| held out | out-of-sample R² | flat schedule (what TWAP assumes) |
|---|---:|---:|
| AAPL | 0.540 | 0.000 |
| AMZN | 0.503 | 0.000 |
| GOOG | 0.706 | −0.000 |
| INTC | 0.779 | 0.000 |
| MSFT | 0.794 | 0.000 |

**What it is worth.** A VWAP order is judged on tracking the benchmark, not on
beating arrival, and that is exactly where it shows up — as dispersion, not mean:

![VWAP tracking error](results/plots/vwap_tracking.png)

| algo | VWAP tracking error (bps) |
|---|---:|
| TWAP (flat schedule) | 4.15 |
| **VWAP on the forecast curve** | **2.87** |
| VWAP with perfect foresight (oracle) | 0.85 |

The forecast closes **39%** of the gap between a flat schedule and perfect
knowledge of the day's volume. Since only one day is available, this tests the
part of the claim that is testable — does a shape estimated elsewhere transfer? —
and is silent on whether today's shape resembles yesterday's.

### 2. Market impact: square-root beats linear, but the exponent is not ½

![impact calibration](results/plots/impact_calibration.png)

Fitted on the **spread + temporary impact** component of the cost decomposition,
not total shortfall — total shortfall is dominated by where the mid drifted, which
is noise with respect to order size. Run with `impact_gamma = 0`, so no part of
the measured cost comes from a coefficient this repo imposed; it is entirely the
price of walking real displayed depth.

| child orders per parent | sqrt Ŷ | sqrt R² | sqrt RMSE | linear â | linear R² | linear RMSE | fitted δ̂ ± se | n | censored |
|---:|---:|---:|---:|---:|---:|---:|---:|---:|---:|
| 5 | 0.363 | **0.104** | **1.33** | 20.21 | −1.117 | 2.04 | 0.200 ± 0.011 | 526 | 174 |
| 10 | 0.294 | −0.676 | **1.39** | 15.72 | −2.268 | 1.93 | 0.138 ± 0.010 | 586 | 114 |
| 30 | 0.239 | −1.194 | **1.33** | 12.39 | −2.862 | 1.76 | 0.086 ± 0.009 | 666 | 34 |
| 100 | 0.199 | −2.911 | **1.23** | 9.60 | −5.728 | 1.61 | 0.041 ± 0.007 | 700 | 0 |

Parents that could not complete against 10 published levels are **excluded from
the fits** (the `censored` column): the cost of shares they never bought is
unobserved, so keeping them would bias the exponent at exactly the sizes the
exponent is about. They stay in the CSV, since the censoring is itself part of
the result.

Two results, one of them a warning:

- **The square-root form fits better than the Almgren–Chriss linear form at every
  slicing** — lower RMSE and higher R², uniformly, by a wide margin.
- **The fitted free exponent is 0.04–0.20, nowhere near 0.5**, and rises
  monotonically as slicing coarsens.

(Both through-origin fits post negative R² at fine slicing. That is not a bug: R²
is measured against the mean of the data, and a one-parameter line forced through
the origin can easily do worse than the mean when nearly all the variation in cost
is cross-sectional — different names have different spreads — rather than
size-driven. It is a blunt statement that neither law explains much here, and the
ranking between them is still meaningful.)

That second row is the honest finding, and the mechanism is clear. Slicing is the
only channel through which size can reach the price in a fixed-tape replay, so the
exponent is a function of it. The first version of this study sliced on a
1-second clock — 1,800 children per window — and measured δ̂ = 0.005 ± 0.007, i.e.
cost completely independent of size. That was not a market finding, it was an
artefact: every clip was smaller than the touch, so every clip paid exactly the
half-spread. **Reporting a single calibrated coefficient without showing that
dependence would have been reporting the tick interval, not the book.**

### 3. Signals: a real IC that is worth nothing to trade

![signal IC](results/plots/signal_ic.png)

Order-book imbalance, 5-level depth imbalance, and micro-price premium, sampled on
a 100 ms wall-clock grid and scored against forward mid returns at 1 s / 5 s /
30 s. ~234,000 observations per symbol-horizon.

Confidence intervals are **moving-block bootstrap**, not the textbook
`SE(ρ) = √((1−ρ²)/(n−2))`. Sampling every 100 ms and regressing on the next 30 s
means consecutive observations share 299 of their 300 sampling intervals; with
n in the hundreds of thousands, the textbook standard error would call an IC of
0.004 significant. Blocks preserve that dependence.

Level-1 imbalance IC, with 95% CI:

| symbol | 1 s | 5 s | 30 s | hit rate @1s |
|---|---|---|---|---:|
| AAPL | +0.036 [+0.027, +0.046] | +0.028 [+0.011, +0.045] | +0.007 [−0.022, +0.036] | 0.557 |
| AMZN | +0.044 [+0.033, +0.054] | +0.039 [+0.019, +0.059] | +0.006 [−0.032, +0.040] | 0.566 |
| GOOG | +0.040 [+0.030, +0.050] | +0.039 [+0.019, +0.059] | +0.013 [−0.027, +0.051] | 0.567 |
| INTC | +0.165 [+0.156, +0.178] | +0.235 [+0.214, +0.258] | +0.205 [+0.161, +0.244] | 0.775 |
| MSFT | +0.178 [+0.166, +0.189] | +0.252 [+0.231, +0.273] | +0.167 [+0.130, +0.208] | 0.781 |

Three things worth saying out loud:

- **The tick-constrained names carry all of it.** INTC and MSFT traded near $27
  and $30 against a 1-cent tick, so the touch holds ~7,000–10,000 shares and the
  queue is genuinely informative — hit rate 0.78. AAPL and GOOG at $570–$586 show
  a median touch of *100 shares* and ICs around 0.04. The signal is largely a fact
  about tick size, not about equities.
- **It decays.** By 30 s the CI covers zero for all three high-priced names.
- **Micro-price premium at level 1 is not a separate signal.** With one level it
  is an exact linear transform of imbalance, and its Pearson IC is identical to
  four decimals. Reporting them as two signals would be double-counting.

**And it is worth nothing in fill price.** Wiring the imbalance gate into the
liquidity-seeking algo's crossing decision, paired on the same symbol, window,
side and size (n = 100):

| | shortfall (bps) |
|---|---:|
| gate off | +1.926 ± 1.135 |
| gate on | +1.994 ± 0.799 |
| **saving** | **−0.068 ± 0.557, paired t = −0.12** |

A statistically bulletproof IC and no tradeable edge, which is the more useful
result: predicting the next tick is not the same as being able to trade on it once
the spread and queue position are paid.

### 4. The TCA panel: no algorithm beats TWAP

![TCA panel](results/plots/tca_panel.png)

| algo | slippage vs arrival (bps) | vs interval VWAP | VWAP tracking | passive fills | t vs TWAP | n |
|---|---:|---:|---:|---:|---:|---:|
| VWAP-oracle | +1.987 ± 1.181 | +1.987 | 0.85 | 0.0% | +0.08 | 300 |
| LiqSeek+signal | +1.997 ± 0.476 | +1.978 | 18.00 | 3.8% | +0.02 | 281 |
| TWAP | +2.004 ± 1.047 | +2.004 | 4.16 | 0.0% | — | 300 |
| VWAP-forecast | +2.006 ± 1.113 | +2.006 | 2.87 | 0.0% | −0.01 | 300 |
| Almgren–Chriss | +2.020 ± 0.832 | +2.020 | 7.69 | 0.0% | −0.06 | 300 |
| LiqSeek | +2.166 ± 0.670 | +1.928 | 14.79 | 6.9% | −0.12 | 276 |
| POV (ρ=10%) | +2.366 ± 0.932 | +2.319 | 13.56 | 0.0% | −0.23 | 245 |

Every algorithm lands within 0.4 bps of every other, and no |t| exceeds 0.23.
**On this panel, algorithm choice does not move arrival slippage.** That is the
correct result rather than a disappointing one: once both sides are pooled, every
marketable-only schedule pays the same thing — the spread — and TWAP, VWAP and
Almgren–Chriss differ only in *when* they pay it. The mean is the wrong statistic
to separate them; tracking error is the right one, and there the spread between
0.85 and 18.0 bps is enormous.

Cost does grow with size, but only for the algorithms whose clip size scales with
the parent:

| algo | ρ = 1% | ρ = 5% | ρ = 15% |
|---|---:|---:|---:|
| LiqSeek | +1.88 | +2.25 | +2.43 |
| LiqSeek+signal | +1.64 | +1.96 | +2.48 |
| POV | +2.22 | +2.23 | +2.99 |
| TWAP | +1.99 | +2.00 | +2.02 |
| VWAP-forecast | +1.99 | +2.00 | +2.03 |

TWAP/VWAP/AC are flat because they slice on a fixed clock — the same artefact the
impact study isolates, showing up here independently.

### 5. Liquidity-seeking

`include/exsim/algos/liquidity_seeking.hpp`. Rests passively at the near touch,
and crosses only when the book says the liquidity is worth taking or that waiting
is about to get expensive:

```
cross if  the far touch is unusually deep for this name          (1)
     and ( adverse imbalance > θ                                 (2a)
        or behind schedule by > urgency_frac of the parent       (2b)
        or the resting order has waited longer than max_rest )   (2c)
else rest at the near touch, re-pegging when the touch moves away
```

(1) is measured against a **running average of the name's own far-touch depth**,
not against a share count. That detail is the difference between the algo working
and not: a first version gated on `far_size >= clip` and, on AAPL, never once let
the imbalance signal act — every crossing it allowed was already forced by the
schedule, and `use_signal` was silently dead code producing byte-identical
results with the gate on and off.

The reason is the same tick-size split that dominates the signal study. Median
displayed size at the touch on this day:

| | AAPL | GOOG | INTC | MSFT |
|---|---:|---:|---:|---:|
| price | $585.57 | $569.75 | $27.36 | $30.89 |
| median touch (bid / ask) | 100 / 100 | 100 / 100 | 8,300 / 7,000 | 9,400 / 9,974 |

Any fixed share threshold is unsatisfiable on AAPL and meaningless on MSFT.
Measuring depth against the name's own recent average is what makes one parameter
set portable across the panel.

This is the only algo here that earns spread — 3.8–6.9% of its fills are passive —
and the only one that needed real order management: re-posting at the same price
keeps queue position, a genuine re-peg re-snapshots `shares_ahead` from the new
level, and a stale resting order escalates to taking.

### 6. The Almgren–Chriss frontier (theory, on the synthetic path)

![efficient frontier](results/plots/frontier.png)

The closed-form `E[cost]` vs `std[cost]` trade-off as risk aversion λ is swept
0 → 10, cross-checked against a 2,000-path Monte-Carlo simulation of the model's
*own* price SDE — which is how Almgren–Chriss validate the closed form in the
paper, and the only honest way to get an independent variance estimate, since
replaying one historical session repeatedly gives no independent draws.

λ=0 reproduces the linear TWAP trajectory exactly (a golden test asserts this to
1e-9). Pushing λ to 10 front-loads the schedule, paying **30×** the expected cost
(2,220 → 66,883 units) to buy **5×** less timing risk (582 → 115) — a steeply
diminishing trade, which is what an efficient frontier should look like.

*This one is on an abstract cost scale normalized to a unit horizon (T=1), and is
deliberately not bps-comparable to the panel above.* Coupling the model's time
unit to the replay clock's raw nanoseconds collapsed every λ to the same
TWAP-like schedule, because the temporary-impact term needed for a stable κ went
negative at nanosecond-scale τ. Decoupling the two was the fix — see
`ac_trajectory` in `include/exsim/algos/almgren_chriss.hpp`.

---

## Layout

```
execution-algo-lab/
  include/exsim/
    core/        ParentOrder, ChildOrder, ExecState, MarketState, Blotter
    replay/      Book (depth MBP book), ITCH feed, LOBSTER feed, Source, MappedFile
    fill/        marketable book-walk + passive FIFO queue-position model
    impact/      linear (Almgren-Chriss) + square-root impact, and their calibration
    algos/       TWAP, VWAP (oracle + forecast curve), POV, liquidity-seeking, Almgren-Chriss
    math/        Nelder-Mead simplex
    signals/     IC / rank IC / hit rate, block-bootstrap CIs
    simulator.hpp  ties book + feed + fill + impact + algo together
    tca/         cost decomposition + CSV/JSON report
  src/main.cpp   CLI: one algo, one replay, one TCA report
  bench/         frontier, experiments (synthetic); calibrate_impact, signal_study,
                 tca_panel (real data)
  tools/         gen_sample.cpp (synthetic ITCH), fetch_lobster.py
  tests/         Catch2 unit, golden, and end-to-end property tests
  py/            pandas/matplotlib TCA analysis + plots
```

## Build & run

Reuses `itch-orderbook`'s ITCH decode headers, so it expects that repo as a
sibling (override with `-DITCH_ORDERBOOK_DIR=...`). Builds on Linux, macOS and
Windows/MSVC; Catch2 is fetched automatically if not installed.

```bash
git clone https://github.com/Other-Now/itch-orderbook.git
git clone https://github.com/Other-Now/execution-algo-lab.git
cd execution-algo-lab

cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build -j
ctest --test-dir build --output-on-failure
```

Runs immediately on the committed synthetic sample:

```bash
./build/exsim_run data/sample.NASDAQ_ITCH50 --algo ls --qty 20000 --side buy
./build/exsim_frontier   data/sample.NASDAQ_ITCH50 results/frontier.csv results/frontier_overlay.csv
./build/exsim_experiments data/sample.NASDAQ_ITCH50 results
```

The real-data studies need the LOBSTER download, and exit cleanly without it:

```bash
python tools/fetch_lobster.py
./build/exsim_run --lobster data/lobster --symbol AAPL --algo ls --qty 20000 --tick 1000000000
./build/exsim_calibrate_impact data/lobster results
./build/exsim_signal_study     data/lobster results
./build/exsim_tca_panel        data/lobster results
cd py && pip install -r requirements.txt && python analyze.py ../results
```

## The fill engine — honest simplifications

- **Marketable** child orders walk the opposite side's displayed depth top-down;
  fill price is the size-weighted average of what was consumed. Partial if the
  book lacks the depth (no slippage-into-next-tick model).
- **Passive** child orders snapshot the size resting ahead at post time
  (`shares_ahead`); trades at that exact price/side deplete the queue and only the
  overflow becomes a fill. Cancels move us up the queue but can never themselves
  fill. Re-asserting the same price keeps queue position; a re-peg loses it.
- **One working passive order at a time.** No layering.
- **Hidden liquidity does not deplete the queue.** LOBSTER's hidden executions and
  ITCH `P` prints are real volume for VWAP and participation, but they consume no
  displayed size, so they must not advance a resting order's queue position.
- **Permanent impact** is applied only to our own marketable fills, and accumulates
  as a floating-point offset — rounding a single small slice's impact to an integer
  tick before accumulating silently zeroed it out for any gradual schedule.
- Single venue, single symbol, no pro-rata, no iceberg beyond published prints.

## Tests

2,492 assertions across 79 Catch2 cases, clean under `-Werror` and `/WX`, and
under ASan + UBSan. Beyond the unit tests:

- **Golden:** Almgren–Chriss at λ=0 reproduces TWAP to 1e-9.
- **Monte-Carlo cross-check** of the closed-form AC cost moments against direct
  simulation of the model's own price SDE.
- **End-to-end property tests:** every algorithm, both sides, fills the parent
  *exactly*; no zero/negative/priceless fill; the blotter total matches its fills;
  participation never exceeds 100%; the AC trajectory is monotone at every λ.
- **The LOBSTER reconstruction measurement**, asserted (see above).
- **Numerics:** Nelder–Mead recovers a known minimum including the Rosenbrock
  valley; the curve fit recovers a shape it generated; the power-law fit recovers
  a known exponent *and* rejects a wrong one; the block bootstrap widens its
  interval on autocorrelated data where a textbook SE would not.

Three tests earned their keep during development: the exact-fill property test
caught a tick grid that rarely landed on `t1`, leaving a remainder untraded; the
AC-monotonicity test caught `sinh(κT)` overflowing to `inf` and returning a NaN
schedule; and a deliberately noiseless power-law test was *wrong* — with zero
residuals the standard error collapses and the t-statistic reads 17 despite the
exponent being correct to six decimals, so significance is asserted only on the
noisy case.

## Not done

- **A second trading day**, which is what "estimated from history" really wants.
  Everything here is one session's cross-section.
- **A reacting tape.** Until the book responds to our own flow, the impact
  exponent cannot reach ½ and this simulator will keep understating the cost of
  size. This is the single biggest gap.
- **Order-type gated signals beyond the crossing decision** — the re-peg machinery
  now exists, so a fuller passive/aggressive policy is finally testable.
- **A q/kdb cross-check** of the volume profile and interval VWAP, as a genuine
  second implementation.

## Data attribution

The LOBSTER sample (lobsterdata.com) is provided for academic/non-commercial use
and is **not redistributed here** — `tools/fetch_lobster.py` fetches it and
`data/lobster/` is gitignored. The committed `data/sample.NASDAQ_ITCH50` is fully
synthetic, generated by `tools/gen_sample.cpp`, seeded and byte-for-byte
reproducible. No proprietary data anywhere.
