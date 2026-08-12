// Experiments 2-4 (README): cost vs order size, POV participation sweep, and
// the order-book-imbalance signal's own predictive value plus what it buys
// POV in realized shortfall.

#include <cmath>
#include <cstdio>
#include <string>
#include <vector>

#include "exsim/algos/pov.hpp"
#include "exsim/algos/twap.hpp"
#include "exsim/core/parent_order.hpp"
#include "exsim/replay/book.hpp"
#include "exsim/replay/feed.hpp"
#include "exsim/signals/predictive_check.hpp"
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

tca::Report run_twap(const std::string& path, ParentOrder parent, const tca::MarketVwap& full_day,
                    Timestamp tick_interval = 5000, double impact_gamma = 1e-9) {
    auto algo = algos::make_twap(parent);
    SimConfig cfg;
    cfg.tick_interval = tick_interval;
    cfg.impact_gamma = impact_gamma;
    Simulator sim(parent, *algo, cfg);
    sim.run(path);
    return tca::make_report(algo->name(), parent, sim.blotter(), sim.arrival_mid(), sim.interval_vwap(),
                            full_day.vwap(), sim.participation_volume());
}

tca::Report run_pov(const std::string& path, ParentOrder parent, double rho, bool use_signal,
                    const tca::MarketVwap& full_day, Timestamp tick_interval = 5000,
                    double impact_gamma = 1e-9) {
    algos::PovAlgo algo(parent, rho, use_signal, 0.2);
    SimConfig cfg;
    cfg.tick_interval = tick_interval;
    cfg.impact_gamma = impact_gamma;
    Simulator sim(parent, algo, cfg);
    sim.run(path);
    return tca::make_report(algo.name(), parent, sim.blotter(), sim.arrival_mid(), sim.interval_vwap(),
                            full_day.vwap(), sim.participation_volume());
}

// Samples order-book imbalance on a fixed tick cadence and pairs it with the
// mid move to the NEXT sample -- exactly the "regress next-tick move on the
// signal" check the README calls for before wiring a signal into an algo.
struct SignalSampler {
    Timestamp t0, t1, tick_interval;
    replay::Book book;
    Timestamp next_tick;
    std::vector<double> imbalance_series;
    std::vector<double> mid_series;

    SignalSampler(Timestamp t0_, Timestamp t1_, Timestamp tick) : t0(t0_), t1(t1_), tick_interval(tick), next_tick(t0_) {}

    void sample(Timestamp) {
        auto bb = book.best_bid();
        auto ba = book.best_ask();
        if (!bb || !ba) return;
        MarketState m;
        m.bid = *bb;
        m.ask = *ba;
        m.bid_sz = book.best_bid_size();
        m.ask_sz = book.best_ask_size();
        imbalance_series.push_back(m.imbalance());
        mid_series.push_back(static_cast<double>(m.mid()));
    }

    void on_message(Timestamp t) {
        while (next_tick <= t && next_tick <= t1) {
            sample(next_tick);
            next_tick += tick_interval;
        }
    }
    void on_add(std::uint64_t ref, Side side, Price price, Qty shares, Timestamp) { book.add(side, price, shares, ref); }
    void on_execute(std::uint64_t ref, Qty shares, Timestamp) { book.reduce(ref, shares); }
    void on_execute_with_price(std::uint64_t ref, Qty shares, Price, Timestamp) { book.reduce(ref, shares); }
    void on_cancel(std::uint64_t ref, Qty shares, Timestamp) { book.reduce(ref, shares); }
    void on_delete(std::uint64_t ref, Timestamp) { book.remove(ref); }
    void on_replace(std::uint64_t old_ref, std::uint64_t new_ref, Price price, Qty shares, Timestamp) {
        book.replace(old_ref, new_ref, price, shares);
    }
    void on_trade(Side, Price, Qty, Timestamp) {}
};

}  // namespace

int main(int argc, char** argv) {
    const std::string path = argc > 1 ? argv[1] : "data/sample.NASDAQ_ITCH50";
    const std::string results_dir = argc > 2 ? argv[2] : "results";

    const TimeRange range = scan_time_range(path);
    const Timestamp t0 = range.first, t1 = range.last;
    const auto full_day = tca::compute_full_day_vwap(path);
    const Qty adv = full_day.qty > 0 ? full_day.qty : 1;

    // --- Experiment 2: cost vs order size -----------------------------------
    {
        const std::string out = results_dir + "/size_sweep.csv";
        std::FILE* f = std::fopen(out.c_str(), "w");
        std::fprintf(f, "pct_adv,qty,is_bps,participation_rate\n");
        // Coarser ticks (bigger catch-up clips per call) and a visible
        // permanent-impact coefficient are needed to actually see cost grow
        // with size on this synthetic book: at the default fine tick cadence
        // TWAP dribbles ~1 share at a time and never outruns the book's own
        // continuous replenishment, so size alone doesn't show up as cost.
        for (double pct : {0.01, 0.05, 0.15, 0.30}) {
            const Qty qty = static_cast<Qty>(pct * static_cast<double>(adv));
            ParentOrder parent{Side::kBuy, qty, t0, t1};
            const auto rep = run_twap(path, parent, full_day, /*tick_interval=*/200000, /*impact_gamma=*/1e-5);
            std::fprintf(f, "%.4f,%lld,%.4f,%.4f\n", pct, static_cast<long long>(qty),
                        rep.implementation_shortfall_bps, rep.participation_rate);
            std::printf("size %.1f%% ADV (qty=%lld): IS=%.2f bps, participation=%.2f%%\n", pct * 100,
                       static_cast<long long>(qty), rep.implementation_shortfall_bps,
                       100 * rep.participation_rate);
        }
        std::fclose(f);
        std::printf("wrote %s\n\n", out.c_str());
    }

    // --- Experiment 3: POV participation sweep ------------------------------
    {
        const std::string out = results_dir + "/participation_sweep.csv";
        std::FILE* f = std::fopen(out.c_str(), "w");
        std::fprintf(f, "rho,is_bps,realized_participation\n");
        const Qty qty = static_cast<Qty>(0.02 * static_cast<double>(adv));
        for (double rho : {0.05, 0.10, 0.20, 0.30, 0.50}) {
            ParentOrder parent{Side::kBuy, qty, t0, t1};
            const auto rep = run_pov(path, parent, rho, false, full_day);
            std::fprintf(f, "%.2f,%.4f,%.4f\n", rho, rep.implementation_shortfall_bps, rep.participation_rate);
            std::printf("rho=%.2f: IS=%.2f bps, realized participation=%.2f%%\n", rho,
                       rep.implementation_shortfall_bps, 100 * rep.participation_rate);
        }
        std::fclose(f);
        std::printf("wrote %s\n\n", out.c_str());
    }

    // --- Experiment 4: signal value ------------------------------------------
    {
        // Coarser than the default sim tick: at very fine cadence the touch
        // price rarely moves between consecutive samples, so almost every
        // pair is a "no decision" (move==0) and the hit-rate/IC is measured
        // on too few real observations to mean anything.
        SignalSampler sampler(t0, t1, 20000);
        replay::replay_file(path, sampler);
        std::vector<double> signal;
        if (sampler.imbalance_series.size() > 1)
            signal.assign(sampler.imbalance_series.begin(), sampler.imbalance_series.end() - 1);
        std::vector<double> move;
        for (std::size_t i = 1; i < sampler.mid_series.size(); ++i)
            move.push_back(sampler.mid_series[i] - sampler.mid_series[i - 1]);
        const auto pc = signals::evaluate(signal, move);
        std::printf("imbalance signal: n=%zu decided=%zu hit_rate=%.3f IC=%.4f\n", pc.n, pc.decided,
                   pc.hit_rate, pc.ic);

        const Qty qty = static_cast<Qty>(0.02 * static_cast<double>(adv));
        ParentOrder parent{Side::kBuy, qty, t0, t1};
        const auto without_signal = run_pov(path, parent, 0.10, false, full_day);
        const auto with_signal = run_pov(path, parent, 0.10, true, full_day);
        std::printf("POV without signal: IS=%.2f bps\nPOV with signal   : IS=%.2f bps\ndelta: %.2f bps\n",
                   without_signal.implementation_shortfall_bps, with_signal.implementation_shortfall_bps,
                   without_signal.implementation_shortfall_bps - with_signal.implementation_shortfall_bps);

        const std::string out = results_dir + "/signal_value.csv";
        std::FILE* f = std::fopen(out.c_str(), "w");
        std::fprintf(f, "metric,value\n");
        std::fprintf(f, "hit_rate,%.4f\n", pc.hit_rate);
        std::fprintf(f, "ic,%.4f\n", pc.ic);
        std::fprintf(f, "pov_is_bps_without_signal,%.4f\n", without_signal.implementation_shortfall_bps);
        std::fprintf(f, "pov_is_bps_with_signal,%.4f\n", with_signal.implementation_shortfall_bps);
        std::fclose(f);
        std::printf("wrote %s\n", out.c_str());
    }

    return 0;
}
