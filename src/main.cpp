#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <limits>
#include <memory>
#include <string>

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

namespace {

void usage(const char* argv0) {
    std::fprintf(stderr,
                "usage: %s <itch_file> --algo twap|vwap|vwap-forecast|pov|ls|ac [options]\n"
                "       %s --lobster DIR --symbol SYM --algo ... [options]\n"
                "  --side buy|sell        (default buy)\n"
                "  --qty N                (default 5000)\n"
                "  --t0-frac F --t1-frac F  horizon as a fraction of the file's time range (default 0.0 1.0)\n"
                "  --tick NS              algo tick interval, ns (default 5000; use 1e9 on LOBSTER)\n"
                "  --rho R                POV participation rate (default 0.1)\n"
                "  --use-signal           POV/ls: gate aggression on order-book imbalance\n"
                "  --lambda L             AC risk aversion (default 1e-6)\n"
                "  --sigma S --gamma G --eta E --eps EPS   AC/impact params\n"
                "  --gen-impact G         permanent impact applied to the LOB itself (default 0)\n"
                "  --csv path             append the TCA report as a CSV row\n"
                "\n"
                "vwap reads this session's own volume (a perfect-foresight oracle);\n"
                "vwap-forecast uses a U-curve fitted to OTHER symbols -- on a single\n"
                "ITCH file there are no other symbols, so it falls back to the shape\n"
                "fitted on that file and says so.\n",
                argv0, argv0);
}

}  // namespace

int main(int argc, char** argv) {
    if (argc < 2) { usage(argv[0]); return 2; }

    // A leading positional argument is an ITCH file; otherwise --lobster/--symbol
    // must name a symbol-day.
    std::string path;
    int first_flag = 1;
    if (argv[1][0] != '-') {
        path = argv[1];
        first_flag = 2;
    }

    std::string lobster_dir, symbol;
    std::string algo_name = "twap";
    std::string side_str = "buy";
    exsim::Qty qty = 5000;
    double t0_frac = 0.0, t1_frac = 1.0;
    exsim::Timestamp tick_interval = 5000;
    double rho = 0.1;
    bool use_signal = false;
    double lambda = 1e-6, sigma = 0.05, gamma = 1e-7, eta = 5e-6, eps = 0.01;
    double gen_impact = 0.0;
    std::string csv_path;

    for (int i = first_flag; i < argc; ++i) {
        std::string a = argv[i];
        auto next = [&]() -> std::string { return (i + 1 < argc) ? argv[++i] : std::string(); };
        if (a == "--lobster") lobster_dir = next();
        else if (a == "--symbol") symbol = next();
        else if (a == "--algo") algo_name = next();
        else if (a == "--side") side_str = next();
        else if (a == "--qty") qty = std::stoll(next());
        else if (a == "--t0-frac") t0_frac = std::stod(next());
        else if (a == "--t1-frac") t1_frac = std::stod(next());
        else if (a == "--tick") tick_interval = std::stoull(next());
        else if (a == "--rho") rho = std::stod(next());
        else if (a == "--use-signal") use_signal = true;
        else if (a == "--lambda") lambda = std::stod(next());
        else if (a == "--sigma") sigma = std::stod(next());
        else if (a == "--gamma") gamma = std::stod(next());
        else if (a == "--eta") eta = std::stod(next());
        else if (a == "--eps") eps = std::stod(next());
        else if (a == "--gen-impact") gen_impact = std::stod(next());
        else if (a == "--csv") csv_path = next();
        else { std::fprintf(stderr, "unknown option: %s\n", a.c_str()); usage(argv[0]); return 2; }
    }

    const exsim::Side side = (side_str == "sell") ? exsim::Side::kSell : exsim::Side::kBuy;

    if (path.empty() && (lobster_dir.empty() || symbol.empty())) {
        std::fprintf(stderr, "give an ITCH file, or --lobster DIR --symbol SYM\n");
        usage(argv[0]);
        return 2;
    }
    const auto src = path.empty() ? exsim::replay::Source::lobster(lobster_dir, symbol)
                                  : exsim::replay::Source::itch(path);

    const auto range = exsim::replay::scan_time_range(src);
    exsim::ParentOrder parent;
    parent.side = side;
    parent.qty = qty;
    parent.t0 = range.first + static_cast<exsim::Timestamp>(t0_frac * (range.last - range.first));
    parent.t1 = range.first + static_cast<exsim::Timestamp>(t1_frac * (range.last - range.first));

    std::unique_ptr<exsim::ExecutionAlgo> algo;
    if (algo_name == "twap") {
        algo = exsim::algos::make_twap(parent);
    } else if (algo_name == "vwap") {
        auto profile = exsim::algos::build_volume_profile(src.tape_only(), parent.t0, parent.t1, 20);
        algo = exsim::algos::make_vwap(parent, profile);
    } else if (algo_name == "vwap-forecast") {
        // One file gives one symbol, so there is no held-out cross-section to
        // fit on here -- that is what bench/tca_panel.cpp does. This fits the U
        // to this session's own shape, which makes it a smoothed oracle rather
        // than a forecast; the CLI says so rather than quietly implying more.
        const auto profile =
            exsim::algos::build_volume_profile(src.tape_only(), parent.t0, parent.t1, 78);
        const auto fit = exsim::algos::fit_volume_curve({exsim::algos::normalized_shape(profile)});
        std::printf("note: single-source fit (R2 %.3f) -- not out-of-sample. "
                    "See bench/exsim_tca_panel for the leave-one-symbol-out version.\n",
                    fit.r_squared);
        algo = exsim::algos::make_vwap_from_curve(parent, fit.curve);
    } else if (algo_name == "pov") {
        algo = std::make_unique<exsim::algos::PovAlgo>(parent, rho, use_signal, 0.2);
    } else if (algo_name == "ls") {
        exsim::algos::LiquiditySeekingAlgo::Params p;
        p.use_signal = use_signal;
        algo = std::make_unique<exsim::algos::LiquiditySeekingAlgo>(parent, p);
    } else if (algo_name == "ac") {
        exsim::algos::AcParams p{sigma, gamma, eta, eps, lambda};
        algo = exsim::algos::make_almgren_chriss(parent, p);
    } else {
        std::fprintf(stderr, "unknown algo: %s\n", algo_name.c_str());
        return 2;
    }

    exsim::SimConfig cfg;
    cfg.tick_interval = tick_interval;
    cfg.impact_gamma = gen_impact;

    exsim::Simulator sim(parent, *algo, cfg);
    sim.run(src);

    const exsim::tca::MarketVwap full_day = exsim::tca::compute_full_day_vwap(src.tape_only());
    const auto report = exsim::tca::make_report(algo->name(), parent, sim.blotter(), sim.arrival_mid(),
                                                sim.interval_vwap(), full_day.vwap(),
                                                sim.participation_volume());
    exsim::tca::print_report(report);

    if (!csv_path.empty()) {
        std::FILE* probe = std::fopen(csv_path.c_str(), "r");
        const bool exists = probe != nullptr;
        if (probe) std::fclose(probe);
        std::FILE* f = std::fopen(csv_path.c_str(), "a");
        if (!f) { std::fprintf(stderr, "cannot open %s\n", csv_path.c_str()); return 1; }
        if (!exists) exsim::tca::write_csv_header(f);
        exsim::tca::write_csv_row(f, report);
        std::fclose(f);
    }
    return 0;
}
