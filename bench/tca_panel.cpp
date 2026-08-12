// The headline number: slippage in bps for every algorithm, across a panel of
// real symbol-window-side-size combinations, with the standard error and the
// paired t-statistic against TWAP.
//
// Three things make this a measurement rather than a demo:
//
//  * BOTH SIDES of every window. Half an hour in which the price fell makes any
//    buyer look brilliant and any seller look hopeless; running a buy and a sell
//    of the same size over the same window cancels that drift, and it is the
//    single most important control here. A single-sided panel is how an
//    execution backtest accidentally measures the market's direction.
//  * PAIRED comparisons. Every algo trades the same (symbol, window, side, size)
//    cell, so the t-statistic is on the per-cell difference, not on the
//    difference of two independent-looking averages.
//  * TWO BENCHMARKS. Arrival price captures the whole cost of the decision to
//    trade; interval VWAP asks the narrower question of whether the schedule
//    beat the market over the same window. Algorithms that look good on one and
//    bad on the other are the interesting ones.
//
// "Sessions" here means symbol x window: LOBSTER's free sample is a single
// trading day, so this is a cross-section, not a time series of days. The
// standard errors below describe variation across those cells and nothing more.

#include <cmath>
#include <cstdio>
#include <map>
#include <memory>
#include <string>
#include <vector>

#include "exsim/algos/almgren_chriss.hpp"
#include "exsim/algos/liquidity_seeking.hpp"
#include "exsim/algos/pov.hpp"
#include "exsim/algos/twap.hpp"
#include "exsim/algos/volume_curve.hpp"
#include "exsim/algos/vwap.hpp"
#include "exsim/core/parent_order.hpp"
#include "exsim/replay/source.hpp"
#include "exsim/simulator.hpp"
#include "exsim/tca/tca.hpp"

#include "lobster_study.hpp"

using namespace exsim;

namespace {

struct Cell {
    std::string algo;
    double is_bps{0.0};
    double vs_vwap_bps{0.0};
    double participation{0.0};
    double passive_share{0.0};
};

// Every algo the panel runs, built fresh per cell (they carry per-order state).
std::vector<Cell> run_all_algos(const replay::Source& src, const ParentOrder& parent,
                                const algos::VolumeCurve& curve, const algos::VolumeProfile& oracle,
                                const tca::MarketVwap& full_day) {
    std::vector<Cell> out;

    auto measure = [&](ExecutionAlgo& algo) {
        SimConfig cfg;
        cfg.tick_interval = 1000000000ULL;  // 1 s
        cfg.impact_gamma = 0.0;
        Simulator sim(parent, algo, cfg);
        sim.run(src);
        const auto rep =
            tca::make_report(algo.name(), parent, sim.blotter(), sim.arrival_mid(),
                             sim.interval_vwap(), full_day.vwap(), sim.participation_volume());
        Qty passive = 0;
        for (const auto& fill : sim.blotter().fills())
            if (fill.kind == FillKind::kPassive) passive += fill.qty;
        Cell c;
        c.algo = rep.algo_name;
        c.is_bps = rep.implementation_shortfall_bps;
        c.vs_vwap_bps = rep.vs_interval_vwap_bps;
        c.participation = rep.participation_rate;
        c.passive_share =
            rep.filled_qty > 0 ? static_cast<double>(passive) / static_cast<double>(rep.filled_qty) : 0.0;
        // A cell where the parent did not complete is not comparable with one
        // where it did, so drop it rather than average an unfinished order in.
        if (rep.filled_qty != parent.qty) c.algo.clear();
        return c;
    };

    auto twap = algos::make_twap(parent);
    out.push_back(measure(*twap));

    auto vwap_fc = algos::make_vwap_from_curve(parent, curve);
    out.push_back(measure(*vwap_fc));

    // make_vwap names itself plain "VWAP"; relabel so the panel can tell the
    // perfect-foresight upper bound apart from the forecast that has to earn it.
    auto vwap_oracle = algos::make_vwap(parent, oracle);
    auto oracle_cell = measure(*vwap_oracle);
    if (!oracle_cell.algo.empty()) oracle_cell.algo = "VWAP-oracle";
    out.push_back(oracle_cell);

    algos::PovAlgo pov(parent, 0.10, false, 0.2);
    out.push_back(measure(pov));

    algos::LiquiditySeekingAlgo::Params lp;
    lp.use_signal = false;
    algos::LiquiditySeekingAlgo ls(parent, lp);
    out.push_back(measure(ls));

    lp.use_signal = true;
    algos::LiquiditySeekingAlgo lss(parent, lp);
    out.push_back(measure(lss));

    algos::AcParams ac_params{/*sigma=*/0.05, /*gamma=*/1e-7, /*eta=*/5e-6, /*epsilon=*/0.01,
                             /*lambda=*/1e-2};
    auto ac = algos::make_almgren_chriss(parent, ac_params);
    out.push_back(measure(*ac));

    return out;
}

}  // namespace

int main(int argc, char** argv) {
    const std::string dir = argc > 1 ? argv[1] : "data/lobster";
    const std::string results_dir = argc > 2 ? argv[2] : "results";

    if (!study::have_data(dir)) {
        study::explain_missing_data(dir);
        return 0;
    }

    const std::vector<double> rhos = {0.01, 0.05, 0.15};

    // Volume curves first: each symbol trades against a curve fitted on the
    // OTHER four, so nothing it trades on was estimated from its own session.
    std::printf("fitting leave-one-symbol-out volume curves...\n");
    std::map<std::string, std::vector<double>> shapes;
    std::map<std::string, replay::TimeRange> ranges;
    for (const auto& sym : study::symbols()) {
        const auto src = replay::Source::lobster(dir, sym).tape_only();
        const auto range = replay::scan_time_range(src);
        ranges[sym] = range;
        shapes[sym] = algos::normalized_shape(algos::build_volume_profile(src, range.first, range.last, 78));
    }
    std::map<std::string, algos::VolumeCurve> curves;
    const std::string curve_path = results_dir + "/volume_curve.csv";
    std::FILE* fc = std::fopen(curve_path.c_str(), "w");
    if (fc) std::fprintf(fc, "symbol,bucket,realized_share,fitted_share,oos_r2,flat_r2\n");

    for (const auto& sym : study::symbols()) {
        std::vector<std::vector<double>> train;
        for (const auto& other : study::symbols())
            if (other != sym) train.push_back(shapes[other]);
        const auto fit = algos::fit_volume_curve(train);
        curves[sym] = fit.curve;

        std::vector<double> pred(78);
        for (int i = 0; i < 78; ++i) pred[i] = fit.curve.bucket_fraction(i, 78);
        const double oos = math::r_squared(shapes[sym], pred);
        // A flat schedule is what TWAP implicitly assumes; scoring it on the
        // same held-out shape is the only way the R2 above means anything.
        const std::vector<double> flat(78, 1.0 / 78.0);
        const double flat_r2 = math::r_squared(shapes[sym], flat);
        std::printf("  %-5s out-of-sample R2 %.3f  (flat schedule %.3f)\n", sym.c_str(), oos,
                    flat_r2);
        if (fc)
            for (int i = 0; i < 78; ++i)
                std::fprintf(fc, "%s,%d,%.8f,%.8f,%.4f,%.4f\n", sym.c_str(), i, shapes[sym][i],
                             pred[i], oos, flat_r2);
    }
    if (fc) {
        std::fclose(fc);
        std::printf("wrote %s\n", curve_path.c_str());
    }

    const std::string out_path = results_dir + "/tca_panel.csv";
    std::FILE* f = std::fopen(out_path.c_str(), "w");
    if (!f) {
        std::fprintf(stderr, "cannot open %s\n", out_path.c_str());
        return 1;
    }
    std::fprintf(f, "symbol,window,side,rho,qty,algo,is_bps,vs_interval_vwap_bps,participation,"
                    "passive_share\n");

    // Per-algo series, and the per-cell key that pairs them up.
    std::map<std::string, std::vector<double>> is_by_algo, vwap_by_algo, passive_by_algo;
    std::map<std::string, std::vector<double>> is_by_algo_rho[3];
    long cells = 0;

    for (const auto& sym : study::symbols()) {
        const auto src = replay::Source::lobster(dir, sym);
        const auto range = ranges[sym];
        const auto full_day = tca::compute_full_day_vwap(src.tape_only());
        const auto oracle = algos::build_volume_profile(src.tape_only(), range.first, range.last, 78);

        for (const auto& w : study::windows(range, 30)) {
            const auto ws = study::window_stats(src, w);
            if (ws.volume <= 0) continue;

            for (std::size_t ri = 0; ri < rhos.size(); ++ri) {
                const auto qty = static_cast<Qty>(rhos[ri] * static_cast<double>(ws.volume));
                if (qty <= 0) continue;

                for (Side side : {Side::kBuy, Side::kSell}) {
                    ParentOrder parent{side, qty, w.t0, w.t1};
                    // The oracle profile is built over the whole session; the
                    // schedule only reads the part inside [t0,t1].
                    auto window_oracle =
                        algos::build_volume_profile(src.tape_only(), w.t0, w.t1, 30);
                    const auto results =
                        run_all_algos(src, parent, curves[sym], window_oracle, full_day);

                    for (const auto& c : results) {
                        if (c.algo.empty()) continue;
                        is_by_algo[c.algo].push_back(c.is_bps);
                        vwap_by_algo[c.algo].push_back(c.vs_vwap_bps);
                        passive_by_algo[c.algo].push_back(c.passive_share);
                        is_by_algo_rho[ri][c.algo].push_back(c.is_bps);
                        std::fprintf(f, "%s,%d,%s,%.4f,%lld,%s,%.6f,%.6f,%.6f,%.6f\n", sym.c_str(),
                                     w.index, side == Side::kBuy ? "buy" : "sell", rhos[ri],
                                     (long long)qty, c.algo.c_str(), c.is_bps, c.vs_vwap_bps,
                                     c.participation, c.passive_share);
                        ++cells;
                    }
                }
            }
        }
        std::printf("  %-5s done\n", sym.c_str());
    }
    std::fclose(f);
    std::printf("\nwrote %s (%ld rows)\n\n", out_path.c_str(), cells);

    // --- Summary -----------------------------------------------------------
    const std::string ref = "TWAP";
    std::printf("slippage vs arrival mid, lower is better, both sides pooled\n");
    std::printf("%-16s %10s %8s %12s %8s %9s %8s %7s\n", "algo", "IS bps", "se", "vs intVWAP", "se",
                "passive", "t vs TWAP", "n");
    for (const auto& [algo, series] : is_by_algo) {
        const auto s = study::summarize(series);
        const auto v = study::summarize(vwap_by_algo[algo]);
        const auto p = study::summarize(passive_by_algo[algo]);
        const double t = algo == ref ? 0.0 : study::paired_t(is_by_algo[ref], series);
        std::printf("%-16s %+10.3f %8.3f %+12.3f %8.3f %8.1f%% %9.2f %7zu\n", algo.c_str(), s.mean,
                    s.stderr_, v.mean, v.stderr_, 100 * p.mean, t, s.n);
    }

    std::printf("\nby participation rate (IS bps vs arrival):\n");
    std::printf("%-16s", "algo");
    for (double rho : rhos) std::printf(" %13.0f%%", 100 * rho);
    std::printf("\n");
    for (const auto& [algo, series] : is_by_algo) {
        (void)series;
        std::printf("%-16s", algo.c_str());
        for (std::size_t ri = 0; ri < rhos.size(); ++ri) {
            const auto s = study::summarize(is_by_algo_rho[ri][algo]);
            std::printf(" %+9.2f+-%.2f", s.mean, s.stderr_);
        }
        std::printf("\n");
    }

    const std::string sum_path = results_dir + "/tca_summary.csv";
    std::FILE* fs = std::fopen(sum_path.c_str(), "w");
    if (fs) {
        std::fprintf(fs, "algo,is_bps_mean,is_bps_se,vs_interval_vwap_mean,vs_interval_vwap_se,"
                         "passive_share,t_vs_twap,n\n");
        for (const auto& [algo, series] : is_by_algo) {
            const auto s = study::summarize(series);
            const auto v = study::summarize(vwap_by_algo[algo]);
            const auto p = study::summarize(passive_by_algo[algo]);
            const double t = algo == ref ? 0.0 : study::paired_t(is_by_algo[ref], series);
            std::fprintf(fs, "%s,%.6f,%.6f,%.6f,%.6f,%.6f,%.4f,%zu\n", algo.c_str(), s.mean,
                         s.stderr_, v.mean, v.stderr_, p.mean, t, s.n);
        }
        std::fclose(fs);
        std::printf("\nwrote %s\n", sum_path.c_str());
    }
    return 0;
}
