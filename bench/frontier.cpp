// Experiment 1 (README): sweep Almgren-Chriss risk aversion lambda, trace the
// closed-form E[cost] vs std[cost] efficient frontier (cross-checked against
// a Monte-Carlo simulation of the model's own price SDE), then overlay
// TWAP/VWAP/POV/AC as single realized-shortfall points from the actual LOB
// replay -- the "money plot" the whole project is building toward.

#include <cstdio>
#include <string>
#include <vector>

#include "exsim/algos/almgren_chriss.hpp"
#include "exsim/algos/pov.hpp"
#include "exsim/algos/twap.hpp"
#include "exsim/algos/vwap.hpp"
#include "exsim/core/parent_order.hpp"
#include "exsim/replay/feed.hpp"
#include "exsim/simulator.hpp"
#include "exsim/tca/tca.hpp"

using namespace exsim;

namespace {

struct TimeRange {
    Timestamp first{0}, last{0};
};
struct TimeRangeHandler {
    TimeRange* out;
    bool seen{false};
    void on_message(Timestamp t) {
        if (!seen) { out->first = t; seen = true; }
        out->last = t;
    }
    void on_add(std::uint64_t, Side, Price, Qty, Timestamp) {}
    void on_execute(std::uint64_t, Qty, Timestamp) {}
    void on_execute_with_price(std::uint64_t, Qty, Price, Timestamp) {}
    void on_cancel(std::uint64_t, Qty, Timestamp) {}
    void on_delete(std::uint64_t, Timestamp) {}
    void on_replace(std::uint64_t, std::uint64_t, Price, Qty, Timestamp) {}
    void on_trade(Side, Price, Qty, Timestamp) {}
};
TimeRange scan_time_range(const std::string& path) {
    TimeRange r;
    TimeRangeHandler h{&r};
    replay::replay_file(path, h);
    return r;
}

void run_and_report(const std::string& path, const ParentOrder& parent, ExecutionAlgo& algo,
                    const tca::MarketVwap& full_day, std::FILE* out_csv) {
    SimConfig cfg;
    // Coarser ticks (bigger catch-up clips) so permanent impact actually
    // accumulates past a full price tick between fills instead of always
    // rounding a sub-tick contribution back to zero -- see simulator.hpp's
    // note on why impact_offset_ has to accumulate in double regardless.
    cfg.tick_interval = 50000;
    // Illustrative, not calibrated to a real market: sized so permanent
    // impact is visible in the cost-decomposition chart for a 20,000-share
    // parent on this synthetic book (bps = ticks/100 at this price level, so
    // a coefficient tuned for tick-scale offsets is bps-invisible -- see the
    // simulator.hpp / analyze.py notes on this same scale issue).
    cfg.impact_gamma = 0.01;
    Simulator sim(parent, algo, cfg);
    sim.run(path);
    const auto rep = tca::make_report(algo.name(), parent, sim.blotter(), sim.arrival_mid(),
                                      sim.interval_vwap(), full_day.vwap(), sim.participation_volume());
    tca::print_report(rep);
    tca::write_csv_row(out_csv, rep);
}

}  // namespace

int main(int argc, char** argv) {
    const std::string path = argc > 1 ? argv[1] : "data/sample.NASDAQ_ITCH50";
    const std::string frontier_csv = argc > 2 ? argv[2] : "results/frontier.csv";
    const std::string overlay_csv = argc > 3 ? argv[3] : "results/frontier_overlay.csv";

    const TimeRange range = scan_time_range(path);
    ParentOrder parent{Side::kBuy, 20000, range.first, range.last};
    // T=1.0: the analytic AC formulas are evaluated on a horizon normalized
    // to 1 unit, independent of how long this replay file's clock actually
    // spans in nanoseconds (see ac_trajectory's comment for why coupling the
    // two silently breaks the model at nanosecond-scale tau). sigma/gamma/eta
    // below are calibrated for that normalized horizon, so this frontier is
    // on its own abstract cost scale -- not bps-comparable to the realized
    // LOB overlay below, which is why they're written to separate files.
    const algos::AcParams base{/*sigma=*/0.05, /*gamma=*/1e-7, /*eta=*/5e-6, /*epsilon=*/0.01, 0.0};
    const double X = static_cast<double>(parent.qty);
    const double T = 1.0;

    std::FILE* f = std::fopen(frontier_csv.c_str(), "w");
    if (!f) { std::fprintf(stderr, "cannot open %s\n", frontier_csv.c_str()); return 1; }
    std::fprintf(f, "lambda,e_cost_analytic,std_cost_analytic,e_cost_mc,std_cost_mc\n");

    const std::vector<double> lambdas = {0, 1e-6, 1e-5, 1e-4, 1e-3, 1e-2, 1e-1, 1.0, 10.0};
    for (double lam : lambdas) {
        algos::AcParams p = base;
        p.lambda = lam;
        const auto an = algos::ac_moments(X, T, p, 100);
        const auto mc = algos::ac_monte_carlo(X, T, p, 100, 2000, 123);
        std::fprintf(f, "%.10g,%.6f,%.6f,%.6f,%.6f\n", lam, an.e_cost, an.std_cost, mc.e_cost, mc.std_cost);
        std::printf("lambda=%.2e  E[cost]=%.4f std[cost]=%.4f  (MC: %.4f / %.4f)\n", lam, an.e_cost,
                   an.std_cost, mc.e_cost, mc.std_cost);
    }
    std::fclose(f);
    std::printf("wrote %s\n\n", frontier_csv.c_str());

    // Overlay: realized shortfall from the actual LOB replay, one point per algo.
    std::FILE* fo = std::fopen(overlay_csv.c_str(), "w");
    if (!fo) { std::fprintf(stderr, "cannot open %s\n", overlay_csv.c_str()); return 1; }
    tca::write_csv_header(fo);
    const auto full_day = tca::compute_full_day_vwap(path);

    auto twap = algos::make_twap(parent);
    run_and_report(path, parent, *twap, full_day, fo);

    const auto profile = algos::build_volume_profile(path, parent.t0, parent.t1, 20);
    auto vwap = algos::make_vwap(parent, profile);
    run_and_report(path, parent, *vwap, full_day, fo);

    algos::PovAlgo pov(parent, 0.1, false, 0.2);
    run_and_report(path, parent, pov, full_day, fo);

    algos::AcParams p_mid = base;
    p_mid.lambda = 1e-2;  // where the analytic frontier above visibly starts bending
    auto ac = algos::make_almgren_chriss(parent, p_mid);
    run_and_report(path, parent, *ac, full_day, fo);

    std::fclose(fo);
    std::printf("wrote %s\n", overlay_csv.c_str());
    return 0;
}
