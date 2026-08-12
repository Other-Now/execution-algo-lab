// Fits the square-root impact law to this simulator's own realized costs on
// real LOBSTER order books, and scores it against the Almgren-Chriss linear
// alternative on the same panel.
//
// The dependent variable is the SPREAD + TEMPORARY IMPACT component of the cost
// decomposition, not total shortfall. Total shortfall is dominated by where the
// mid happened to drift during the window, which is noise with respect to order
// size -- including it would mostly fit the day's price path. The spread+temp
// term is precisely what the order paid to consume liquidity, which is what an
// impact law is about.
//
// Runs with impact_gamma = 0, so nothing in the measured cost comes from an
// impact coefficient this repo imposed: it is entirely the price of walking
// real displayed depth. What is being calibrated is therefore the simulator's
// cost of consuming a real book, not the market's reaction to a real parent
// order -- see the README's caveat.
//
// --- Why the slice count is fixed, and why it matters ----------------------
//
// The parent is cut into a FIXED number of child orders regardless of horizon,
// so clip size scales one-for-one with parent size. That is the whole
// experiment: impact has to come from somewhere, and here the only mechanism
// available is a child order consuming more than one level of displayed depth.
//
// The first version of this study sliced on a 1-second clock -- 1,800 children
// per 30-minute window -- and measured a fitted exponent of 0.005 +- 0.007,
// i.e. cost completely independent of size. That was not a market finding, it
// was an artefact: every clip was a fraction of the touch, so every clip paid
// exactly the half-spread and nothing else. Depth also republishes on the next
// snapshot (the tape does not react to us), so slicing finely enough makes any
// order free by construction. Reporting a flat impact curve from that setup
// would have been measuring the tick interval, not the book.

#include <cmath>
#include <cstdio>
#include <map>
#include <string>
#include <vector>

#include "exsim/algos/twap.hpp"
#include "exsim/core/parent_order.hpp"
#include "exsim/impact/calibration.hpp"
#include "exsim/replay/source.hpp"
#include "exsim/simulator.hpp"
#include "exsim/tca/tca.hpp"

#include "lobster_study.hpp"

using namespace exsim;

int main(int argc, char** argv) {
    const std::string dir = argc > 1 ? argv[1] : "data/lobster";
    const std::string results_dir = argc > 2 ? argv[2] : "results";
    if (!study::have_data(dir)) {
        study::explain_missing_data(dir);
        return 0;
    }

    // Swept, not fixed. How finely the parent is sliced is the only channel
    // through which order size can reach the price in this simulator, so the
    // fitted exponent is a function of it -- and reporting a single number
    // without showing that dependence would be hiding the main caveat.
    const std::vector<int> slice_counts = {5, 10, 30, 100};

    // Participation rates spanning nearly two orders of magnitude: a power law
    // fitted over a narrow range of x is indistinguishable from a straight line.
    const std::vector<double> rhos = {0.005, 0.01, 0.02, 0.05, 0.10, 0.20, 0.35};

    const std::string out_path = results_dir + "/impact_calibration.csv";
    std::FILE* f = std::fopen(out_path.c_str(), "w");
    if (!f) {
        std::fprintf(stderr, "cannot open %s\n", out_path.c_str());
        return 1;
    }
    std::fprintf(f, "symbol,window,side,rho,qty,window_volume,sigma_bps,realized_participation,"
                    "spread_temp_bps,is_bps,fill_rate,n_slices\n");

    std::map<int, std::vector<impact::Observation>> sqrt_obs, linear_obs;
    std::map<int, long> rows_by_slices, incomplete_by_slices;
    std::map<int, double> fill_rate_sum;
    long rows = 0;

    for (const auto& sym : study::symbols()) {
        const auto src = replay::Source::lobster(dir, sym);
        const auto range = replay::scan_time_range(src);
        const auto wins = study::windows(range, 30);
        const auto full_day = tca::compute_full_day_vwap(src.tape_only());

        for (const auto& w : wins) {
            const auto ws = study::window_stats(src, w);
            if (ws.volume <= 0 || ws.arrival_mid <= 0 || ws.sigma_bps <= 0.0) continue;

            for (int n_slices : slice_counts)
            for (double rho : rhos) {
                // Both sides, always. A buy and a sell of the same size in the
                // same window pay the same liquidity cost but opposite drift, so
                // running both is what keeps the fit about size rather than
                // about which way the market went that half hour.
                for (Side side : {Side::kBuy, Side::kSell}) {
                    const auto qty = static_cast<Qty>(rho * static_cast<double>(ws.volume));
                    if (qty <= 0) continue;

                    ParentOrder parent{side, qty, w.t0, w.t1};
                    auto algo = algos::make_twap(parent);
                    SimConfig cfg;
                    cfg.tick_interval = (w.t1 - w.t0) / static_cast<Timestamp>(n_slices);
                    cfg.impact_gamma = 0.0;
                    Simulator sim(parent, *algo, cfg);
                    sim.run(src);

                    const auto rep =
                        tca::make_report(algo->name(), parent, sim.blotter(), sim.arrival_mid(),
                                         sim.interval_vwap(), full_day.vwap(),
                                         sim.participation_volume());
                    if (rep.filled_qty <= 0) continue;

                    const double participation = rep.participation_rate;
                    const double y = rep.spread_temp_impact_bps;
                    const double fill_rate =
                        static_cast<double>(rep.filled_qty) / static_cast<double>(qty);
                    std::fprintf(f, "%s,%d,%s,%.4f,%lld,%lld,%.4f,%.6f,%.6f,%.6f,%.4f,%d\n",
                                 sym.c_str(), w.index, side == Side::kBuy ? "buy" : "sell", rho,
                                 (long long)qty, (long long)ws.volume, ws.sigma_bps, participation,
                                 y, rep.implementation_shortfall_bps, fill_rate, n_slices);
                    ++rows;
                    ++rows_by_slices[n_slices];
                    fill_rate_sum[n_slices] += fill_rate;
                    if (fill_rate < 0.999) ++incomplete_by_slices[n_slices];

                    sqrt_obs[n_slices].push_back({ws.sigma_bps * std::sqrt(participation), y});
                    linear_obs[n_slices].push_back({participation, y});
                }
            }
        }
        std::printf("  %-5s %zu windows\n", sym.c_str(), wins.size());
    }
    std::fclose(f);
    std::printf("wrote %s (%ld rows)\n\n", out_path.c_str(), rows);

    const std::string fit_path = results_dir + "/impact_fits.csv";
    std::FILE* ff = std::fopen(fit_path.c_str(), "w");
    if (ff)
        std::fprintf(ff, "n_slices,model,coefficient,se,t_stat,r_squared,rmse,n,mean_fill_rate,"
                         "incomplete\n");

    std::printf("cost = spread + temporary impact, bps. Sliced N ways over a 30-minute window:\n\n");
    std::printf("%8s %10s %10s %9s %10s %9s %10s %9s\n", "slices", "sqrt Y", "sqrt R2", "linear a",
                "linear R2", "delta", "se(delta)", "t vs 1/2");
    for (int n_slices : slice_counts) {
        const auto sqrt_fit =
            impact::fit_through_origin(sqrt_obs[n_slices], "sqrt: cost = Y*sigma*sqrt(Q/V)");
        const auto lin_fit =
            impact::fit_through_origin(linear_obs[n_slices], "linear: cost = a*(Q/V)");
        const auto power = impact::fit_power_law(linear_obs[n_slices]);

        std::printf("%8d %10.4f %10.3f %9.3f %10.3f %9.4f %9.4f %+9.1f\n", n_slices,
                    sqrt_fit.coefficient, sqrt_fit.r_squared, lin_fit.coefficient, lin_fit.r_squared,
                    power.exponent, power.exponent_se, power.t_vs_half);

        if (ff) {
            const long r = rows_by_slices[n_slices];
            const double mfr = r > 0 ? fill_rate_sum[n_slices] / static_cast<double>(r) : 0.0;
            for (const auto& fit : {sqrt_fit, lin_fit})
                std::fprintf(ff, "%d,%s,%.6f,%.6f,%.4f,%.4f,%.6f,%zu,%.4f,%ld\n", n_slices,
                             fit.model.c_str(), fit.coefficient, fit.coefficient_se, fit.t_stat,
                             fit.r_squared, fit.rmse, fit.n, mfr, incomplete_by_slices[n_slices]);
            std::fprintf(ff, "%d,power-law exponent,%.6f,%.6f,%.4f,%.4f,,%zu,%.4f,%ld\n", n_slices,
                         power.exponent, power.exponent_se, power.t_vs_half, power.r_squared,
                         power.n, mfr, incomplete_by_slices[n_slices]);
        }
    }

    // A parent that could not complete has walked past the 10 published levels;
    // its cost is censored, so a high count here means the largest sizes are
    // beyond what this data can price and that row should not be trusted.
    std::printf("\n%8s %14s %12s\n", "slices", "mean fill", "incomplete");
    for (int n_slices : slice_counts) {
        const long r = rows_by_slices[n_slices];
        std::printf("%8d %14.4f %8ld/%ld\n", n_slices,
                    r > 0 ? fill_rate_sum[n_slices] / static_cast<double>(r) : 0.0,
                    incomplete_by_slices[n_slices], r);
    }

    if (ff) {
        std::fclose(ff);
        std::printf("\nwrote %s\n", fit_path.c_str());
    }
    return 0;
}
