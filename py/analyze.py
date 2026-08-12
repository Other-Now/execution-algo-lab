#!/usr/bin/env python3
"""TCA analysis + plots over the CSVs the C++ drivers write.

Usage:
    python3 analyze.py [results_dir]   (default: ../results relative to this file)

Synthetic sample (exsim_frontier / exsim_experiments, no download needed):
    frontier.csv             - lambda sweep: analytic + Monte-Carlo E[cost]/std[cost]
    frontier_overlay.csv     - one realized-TCA row per algo (TWAP/VWAP/POV/AC)
    size_sweep.csv           - cost vs order size (as % ADV)
    participation_sweep.csv  - cost vs POV participation rate
    signal_value.csv         - imbalance signal hit-rate/IC + POV with/without

Real LOBSTER data (exsim_calibrate_impact / exsim_signal_study / exsim_tca_panel):
    volume_curve.csv         - realized vs leave-one-symbol-out fitted intraday U
    impact_calibration.csv   - the (participation, cost) panel
    impact_fits.csv          - fitted sqrt / linear / free-exponent coefficients
    signal_stats.csv         - IC, rank IC, hit rate + bootstrap CIs by horizon
    tca_summary.csv          - mean slippage per algo across the panel

Every plot is missing-data tolerant: a CSV that was never generated is skipped.

Palette: the dataviz reference categorical order (blue, orange, aqua, yellow,
magenta), used unchanged and only in adjacent-pairlist forms (bars and lines),
which is the configuration that palette is validated for. Series values are
always written as text in ink tokens, never left to color alone.
"""

import sys
from pathlib import Path

import matplotlib
import numpy as np
import pandas as pd

matplotlib.use("Agg")
import matplotlib.pyplot as plt

# Validated categorical palette (see dataviz skill references/palette.md) --
# fixed hue order, never reassigned per-filter.
BLUE = "#2a78d6"
ORANGE = "#eb6834"
AQUA = "#1baf7a"
YELLOW = "#eda100"
MAGENTA = "#e87ba4"
TEXT_PRIMARY = "#0b0b0b"
TEXT_SECONDARY = "#52514e"
TEXT_MUTED = "#8a8981"
GRID = "#e3e2dc"

# Fixed slot order -- a series keeps its hue no matter how many are drawn, so a
# chart with four symbols never repaints the ones a five-symbol chart shared.
SERIES = [BLUE, ORANGE, AQUA, YELLOW, MAGENTA]

plt.rcParams.update({
    "figure.facecolor": "#fcfcfb",
    "axes.facecolor": "#fcfcfb",
    "axes.edgecolor": GRID,
    "axes.labelcolor": TEXT_PRIMARY,
    "text.color": TEXT_PRIMARY,
    "xtick.color": TEXT_SECONDARY,
    "ytick.color": TEXT_SECONDARY,
    "axes.grid": True,
    "grid.color": GRID,
    "grid.linewidth": 0.8,
    "axes.spines.top": False,
    "axes.spines.right": False,
    "font.size": 11,
})


def savefig(fig, out_dir: Path, name: str):
    out_dir.mkdir(parents=True, exist_ok=True)
    path = out_dir / name
    fig.savefig(path, dpi=150, bbox_inches="tight")
    plt.close(fig)
    print(f"wrote {path}")


def plot_frontier(results_dir: Path, out_dir: Path):
    path = results_dir / "frontier.csv"
    if not path.exists():
        return
    df = pd.read_csv(path)

    fig, ax = plt.subplots(figsize=(6.5, 5))
    ax.plot(df["e_cost_analytic"], df["std_cost_analytic"], color=BLUE, linewidth=2,
           marker="o", markersize=5, label="analytic (closed form)")
    ax.plot(df["e_cost_mc"], df["std_cost_mc"], color=AQUA, linewidth=0, marker="o",
           markersize=7, markerfacecolor="none", markeredgewidth=1.5,
           label="Monte-Carlo (2,000 paths)")

    # Direct-label 3 well-separated points instead of every lambda -- the
    # smallest lambdas cluster too tightly in E[cost] to label individually.
    label_idx = sorted({0, len(df) - 3, len(df) - 1})
    for i in label_idx:
        ax.annotate(f"λ={df['lambda'].iloc[i]:g}", (df["e_cost_analytic"].iloc[i], df["std_cost_analytic"].iloc[i]),
                   textcoords="offset points", xytext=(8, 8), fontsize=9, color=TEXT_SECONDARY)

    ax.set_xlabel("E[cost]  (risk-neutral trader trades TWAP-like here)")
    ax.set_ylabel("std[cost]  (timing risk)")
    ax.set_title("Almgren-Chriss efficient frontier: cost vs. risk across λ")
    ax.legend(frameon=False, loc="center right")
    fig.text(0.01, -0.02,
             "Abstract AC cost units (normalized horizon T=1) -- not bps-comparable to the LOB overlay chart.",
             fontsize=8, color=TEXT_SECONDARY)
    savefig(fig, out_dir, "frontier.png")


def plot_overlay(results_dir: Path, out_dir: Path):
    path = results_dir / "frontier_overlay.csv"
    if not path.exists():
        return
    df = pd.read_csv(path)

    # IS bps by algo -- one magnitude series, sequential blue.
    fig, ax = plt.subplots(figsize=(6, 4.5))
    bars = ax.bar(df["algo"], df["is_bps"], color=BLUE, width=0.55)
    for b, v in zip(bars, df["is_bps"]):
        ax.annotate(f"{v:.2f}", (b.get_x() + b.get_width() / 2, v), textcoords="offset points",
                   xytext=(0, 4), ha="center", fontsize=10, color=TEXT_PRIMARY)
    ax.set_ylabel("implementation shortfall (bps)")
    ax.set_title("Realized shortfall by algorithm (one LOB replay)")
    ax.axhline(0, color=GRID, linewidth=1)
    savefig(fig, out_dir, "is_bps_by_algo.png")

    # Cost decomposition -- stacked bars, one segment per component, 2px
    # surface gap between segments (mark-spec: stacked segments need a gap).
    fig, ax = plt.subplots(figsize=(6.5, 4.5))
    components = [
        ("spread_temp_impact_bps", "spread + temporary impact", BLUE),
        ("permanent_impact_bps", "permanent impact", ORANGE),
        ("timing_drift_bps", "timing / drift", AQUA),
    ]
    x = np.arange(len(df))
    bottom_pos = np.zeros(len(df))
    bottom_neg = np.zeros(len(df))
    gap = 0.06
    for col, label, color in components:
        vals = df[col].to_numpy()
        pos = np.where(vals > 0, vals, 0.0)
        neg = np.where(vals < 0, vals, 0.0)
        ax.bar(x, pos, bottom=bottom_pos + np.where(pos > 0, gap, 0), color=color, width=0.55, label=label)
        ax.bar(x, neg, bottom=bottom_neg - np.where(neg < 0, gap, 0), color=color, width=0.55)
        bottom_pos += pos
        bottom_neg += neg
    ax.set_xticks(x)
    ax.set_xticklabels(df["algo"])
    ax.axhline(0, color=TEXT_SECONDARY, linewidth=1)
    ax.set_ylabel("cost contribution (bps)")
    ax.set_title("Cost decomposition by algorithm (sums exactly to shortfall)")
    ax.legend(frameon=False, loc="upper left", bbox_to_anchor=(1.02, 1), borderaxespad=0, fontsize=9)
    savefig(fig, out_dir, "cost_decomposition.png")


def plot_size_sweep(results_dir: Path, out_dir: Path):
    path = results_dir / "size_sweep.csv"
    if not path.exists():
        return
    df = pd.read_csv(path)
    fig, ax = plt.subplots(figsize=(6, 4.5))
    ax.plot(df["pct_adv"] * 100, df["is_bps"], color=BLUE, linewidth=2, marker="o", markersize=6)
    ax.set_xlabel("order size (% of ADV)")
    ax.set_ylabel("implementation shortfall (bps)")
    ax.set_title("Cost grows with order size (TWAP)")
    savefig(fig, out_dir, "size_sweep.png")


def plot_participation_sweep(results_dir: Path, out_dir: Path):
    path = results_dir / "participation_sweep.csv"
    if not path.exists():
        return
    df = pd.read_csv(path)
    fig, ax = plt.subplots(figsize=(6, 4.5))
    ax.plot(df["realized_participation"] * 100, df["is_bps"], color=BLUE, linewidth=2, marker="o",
           markersize=6)
    for _, row in df.iterrows():
        ax.annotate(f"ρ={row['rho']:g}", (row["realized_participation"] * 100, row["is_bps"]),
                   textcoords="offset points", xytext=(6, 4), fontsize=9, color=TEXT_SECONDARY)
    ax.set_xlabel("realized participation rate (%)")
    ax.set_ylabel("implementation shortfall (bps)")
    ax.set_title("POV: cost of buying back timing risk with participation")
    savefig(fig, out_dir, "participation_sweep.png")


def plot_signal_value(results_dir: Path, out_dir: Path):
    path = results_dir / "signal_value.csv"
    if not path.exists():
        return
    df = pd.read_csv(path).set_index("metric")["value"]
    without = df["pov_is_bps_without_signal"]
    with_ = df["pov_is_bps_with_signal"]

    fig, ax = plt.subplots(figsize=(5, 4.5))
    bars = ax.bar(["POV", "POV + imbalance signal"], [without, with_], color=[BLUE, ORANGE], width=0.5)
    for b, v in zip(bars, [without, with_]):
        ax.annotate(f"{v:.2f}", (b.get_x() + b.get_width() / 2, v), textcoords="offset points",
                   xytext=(0, 4), ha="center", fontsize=10)
    ax.set_ylabel("implementation shortfall (bps)")
    ax.set_title(f"Signal value: hit-rate {df['hit_rate']:.0%}, IC {df['ic']:.2f}")
    savefig(fig, out_dir, "signal_value.png")


def plot_volume_curve(results_dir: Path, out_dir: Path):
    path = results_dir / "volume_curve.csv"
    if not path.exists():
        return
    df = pd.read_csv(path)
    nb = df["bucket"].max() + 1

    fig, ax = plt.subplots(figsize=(7, 4.5))
    # The individual symbols are context, not identity: they are drawn in a
    # single muted ink with no legend entry, so the two things the reader is
    # meant to compare -- the cross-sectional mean and the fitted curve -- are
    # the only coloured marks on the chart.
    for i, (sym, g) in enumerate(df.groupby("symbol")):
        g = g.sort_values("bucket")
        ax.plot(g["bucket"], g["realized_share"] * 100, color=TEXT_MUTED, linewidth=0.9,
                alpha=0.55, zorder=1,
                label="realized, per symbol" if i == 0 else None)

    mean_realized = df.groupby("bucket")["realized_share"].mean() * 100
    ax.plot(mean_realized.index, mean_realized.values, color=BLUE, linewidth=0, marker="o",
            markersize=4, zorder=3, label="realized, cross-sectional mean")

    # One fitted curve per held-out symbol; they nearly coincide, so drawing them
    # all in one hue shows the spread without implying five identities.
    for i, (sym, g) in enumerate(df.groupby("symbol")):
        g = g.sort_values("bucket")
        ax.plot(g["bucket"], g["fitted_share"] * 100, color=ORANGE, linewidth=1.8, alpha=0.8,
                zorder=2, label="fitted U (leave-one-symbol-out)" if i == 0 else None)

    ax.axhline(100.0 / nb, color=TEXT_SECONDARY, linewidth=1, linestyle="--", zorder=1,
               label="flat schedule (what TWAP assumes)")

    r2 = df.groupby("symbol")["oos_r2"].first()
    ax.set_xlabel(f"5-minute bucket through the session  (0 = 09:30, {nb - 1} = 16:00)")
    ax.set_ylabel("share of session volume (%)")
    ax.set_title("Intraday volume curve: fitted out-of-sample on a held-out symbol")
    ax.legend(frameon=False, fontsize=9)
    fig.text(0.01, -0.03,
             "Out-of-sample R² per held-out symbol: "
             + ", ".join(f"{s} {v:.2f}" for s, v in r2.items())
             + f"; flat schedule {df['flat_r2'].iloc[0]:.2f}.",
             fontsize=8, color=TEXT_SECONDARY)
    savefig(fig, out_dir, "volume_curve.png")


def plot_impact(results_dir: Path, out_dir: Path):
    panel = results_dir / "impact_calibration.csv"
    fits = results_dir / "impact_fits.csv"
    if not panel.exists():
        return
    df = pd.read_csv(panel)

    slice_counts = sorted(df["n_slices"].unique()) if "n_slices" in df else [None]

    fig, ax = plt.subplots(figsize=(7, 4.8))
    for slot, n in enumerate(slice_counts):
        sub = df if n is None else df[df["n_slices"] == n]
        # Bin by participation so the shape of the cost curve is visible; a
        # scatter of 700 points per series would be a cloud, not a curve.
        bins = np.geomspace(max(sub["realized_participation"].min(), 1e-4),
                            sub["realized_participation"].max(), 12)
        sub = sub.assign(bin=np.digitize(sub["realized_participation"], bins))
        g = sub.groupby("bin").agg(x=("realized_participation", "mean"),
                                   y=("spread_temp_bps", "mean")).dropna()
        ax.plot(g["x"] * 100, g["y"], color=SERIES[slot % len(SERIES)], linewidth=2,
                marker="o", markersize=5, label=f"{n} child orders" if n is not None else "cost")

    ax.set_xscale("log")
    ax.set_xlabel("realized participation, % of window volume (log scale)")
    ax.set_ylabel("spread + temporary impact (bps)")
    ax.set_title("Cost vs. order size, by how finely the parent is sliced")
    ax.legend(frameon=False, fontsize=9, title="parent cut into")

    caption = ("Slicing finely enough hides impact entirely: every child order is then "
               "smaller than the touch and pays only the half-spread.")
    if fits.exists():
        fdf = pd.read_csv(fits)
        pw = fdf[fdf["model"] == "power-law exponent"]
        if not pw.empty and "n_slices" in pw:
            caption += ("  Fitted exponent δ: "
                        + ", ".join(f"{int(r.n_slices)} slices {r.coefficient:.3f}"
                                    for r in pw.itertuples())
                        + "  (square-root law predicts 0.5).")
    fig.text(0.01, -0.06, caption, fontsize=8, color=TEXT_SECONDARY, wrap=True)
    savefig(fig, out_dir, "impact_calibration.png")


def plot_signal_stats(results_dir: Path, out_dir: Path):
    path = results_dir / "signal_stats.csv"
    if not path.exists():
        return
    df = pd.read_csv(path)
    df = df[df["signal"] == "imbalance_L1"]
    if df.empty:
        return

    horizons = ["1s", "5s", "30s"]
    symbols = sorted(df["symbol"].unique())
    x = np.arange(len(horizons))
    width = 0.8 / max(len(symbols), 1)

    fig, ax = plt.subplots(figsize=(7.5, 4.8))
    for slot, sym in enumerate(symbols):
        g = df[df["symbol"] == sym].set_index("horizon").reindex(horizons)
        offs = x + (slot - (len(symbols) - 1) / 2) * width
        # Error bars are the bootstrap CI, not +-1 SE: on overlapping forward
        # returns the textbook SE is far too small, which is the whole point.
        ax.bar(offs, g["ic"], width=width * 0.88, color=SERIES[slot % len(SERIES)], label=sym,
               yerr=[g["ic"] - g["ic_lo"], g["ic_hi"] - g["ic"]],
               error_kw={"ecolor": TEXT_SECONDARY, "elinewidth": 1, "capsize": 2})

    ax.axhline(0, color=TEXT_SECONDARY, linewidth=1)
    ax.set_xticks(x)
    ax.set_xticklabels(horizons)
    ax.set_xlabel("forward horizon")
    ax.set_ylabel("information coefficient")
    ax.set_title("Order-book imbalance: IC by horizon, with block-bootstrap 95% CIs")
    ax.legend(frameon=False, fontsize=9, ncol=len(symbols))
    fig.text(0.01, -0.03,
             "Bars whose interval crosses zero are not distinguishable from no signal. "
             "The tick-constrained names (INTC, MSFT) carry nearly all of the predictability.",
             fontsize=8, color=TEXT_SECONDARY)
    savefig(fig, out_dir, "signal_ic.png")


def plot_tca_panel(results_dir: Path, out_dir: Path):
    path = results_dir / "tca_summary.csv"
    if not path.exists():
        return
    df = pd.read_csv(path).sort_values("is_bps_mean")

    fig, ax = plt.subplots(figsize=(7.5, 4.8))
    y = np.arange(len(df))
    ax.barh(y, df["is_bps_mean"], xerr=df["is_bps_se"], height=0.55, color=BLUE,
            error_kw={"ecolor": TEXT_SECONDARY, "elinewidth": 1, "capsize": 3})
    for i, (v, se) in enumerate(zip(df["is_bps_mean"], df["is_bps_se"])):
        ax.annotate(f"{v:+.2f} ± {se:.2f}", (v, i), textcoords="offset points",
                    xytext=(6 if v >= 0 else -6, 0), ha="left" if v >= 0 else "right",
                    va="center", fontsize=9, color=TEXT_PRIMARY)
    ax.set_yticks(y)
    ax.set_yticklabels(df["algo"])
    ax.axvline(0, color=TEXT_SECONDARY, linewidth=1)
    ax.set_xlabel("slippage vs arrival mid (bps) — lower is better")
    ax.set_title("Slippage by algorithm across the panel (both sides pooled)")
    ax.margins(x=0.18)
    fig.text(0.01, -0.03,
             f"n = {int(df['n'].max())} parent orders per algorithm; error bars are ±1 standard "
             "error across symbol × window × side × size cells.",
             fontsize=8, color=TEXT_SECONDARY)
    savefig(fig, out_dir, "tca_panel.png")


def main():
    results_dir = Path(sys.argv[1]) if len(sys.argv) > 1 else Path(__file__).resolve().parent.parent / "results"
    out_dir = results_dir / "plots"
    plot_frontier(results_dir, out_dir)
    plot_overlay(results_dir, out_dir)
    plot_size_sweep(results_dir, out_dir)
    plot_participation_sweep(results_dir, out_dir)
    plot_signal_value(results_dir, out_dir)
    plot_volume_curve(results_dir, out_dir)
    plot_impact(results_dir, out_dir)
    plot_signal_stats(results_dir, out_dir)
    plot_tca_panel(results_dir, out_dir)


if __name__ == "__main__":
    main()
