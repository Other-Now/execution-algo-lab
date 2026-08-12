#pragma once

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <numeric>
#include <random>
#include <string>
#include <vector>

#include "exsim/signals/predictive_check.hpp"

// Scoring a predictive signal properly: not just "what is the IC" but "is that
// IC distinguishable from zero", which on overlapping intraday samples is a
// different and harder question.
//
// The trap: sampling a signal every 100 ms and regressing it on the next 30 s
// of return means consecutive observations share 299 of their 300 sampling
// intervals. They are nowhere near independent, so the textbook
// SE(rho) = sqrt((1-rho^2)/(n-2)) is far too small -- with n in the hundreds of
// thousands it would call an IC of 0.004 significant. A moving-block bootstrap
// resamples contiguous BLOCKS instead of points, so the autocorrelation inside
// a block is preserved and the resulting interval is honest about how much
// independent information the sample really carries.
namespace exsim::signals {

struct SignalStats {
    std::string signal;
    std::string horizon;
    std::size_t n{0};
    std::size_t decided{0};

    double ic{0.0};           // Pearson
    double ic_lo{0.0};        // bootstrap 95% CI
    double ic_hi{0.0};
    double rank_ic{0.0};      // Spearman -- robust to the fat tails of returns
    double hit_rate{0.0};
    double hit_rate_p{1.0};   // two-sided binomial p-value against a coin flip
};

// Ranks with ties averaged, which is what makes this Spearman rather than
// "Pearson on whatever order std::sort happened to produce". Book imbalance is
// full of exact ties (empty side, equal sizes), so this matters here.
inline std::vector<double> average_ranks(const std::vector<double>& v) {
    const std::size_t n = v.size();
    std::vector<std::size_t> idx(n);
    std::iota(idx.begin(), idx.end(), 0);
    std::sort(idx.begin(), idx.end(), [&](std::size_t a, std::size_t b) { return v[a] < v[b]; });

    std::vector<double> ranks(n, 0.0);
    std::size_t i = 0;
    while (i < n) {
        std::size_t j = i;
        while (j + 1 < n && v[idx[j + 1]] == v[idx[i]]) ++j;
        const double avg = 0.5 * (static_cast<double>(i) + static_cast<double>(j)) + 1.0;
        for (std::size_t k = i; k <= j; ++k) ranks[idx[k]] = avg;
        i = j + 1;
    }
    return ranks;
}

inline double pearson(const std::vector<double>& a, const std::vector<double>& b) {
    const std::size_t n = std::min(a.size(), b.size());
    if (n < 2) return 0.0;
    double ma = 0, mb = 0;
    for (std::size_t i = 0; i < n; ++i) {
        ma += a[i];
        mb += b[i];
    }
    ma /= static_cast<double>(n);
    mb /= static_cast<double>(n);
    double cov = 0, va = 0, vb = 0;
    for (std::size_t i = 0; i < n; ++i) {
        const double da = a[i] - ma, db = b[i] - mb;
        cov += da * db;
        va += da * da;
        vb += db * db;
    }
    return (va > 0 && vb > 0) ? cov / std::sqrt(va * vb) : 0.0;
}

inline double spearman(const std::vector<double>& a, const std::vector<double>& b) {
    return pearson(average_ranks(a), average_ranks(b));
}

// Moving-block bootstrap percentile interval for the IC. `block` should be at
// least the forward horizon in samples, so that the dependence the overlap
// creates lives inside a block rather than across the resampling boundary.
inline void bootstrap_ic_ci(const std::vector<double>& signal, const std::vector<double>& fwd,
                            std::size_t block, int replicates, double& lo, double& hi,
                            std::uint64_t seed = 12345) {
    lo = hi = 0.0;
    const std::size_t n = std::min(signal.size(), fwd.size());
    if (n < 10 || block == 0) return;
    block = std::min(block, n);
    const std::size_t n_blocks = n / block;
    if (n_blocks < 2) return;

    std::mt19937_64 rng(seed);
    std::uniform_int_distribution<std::size_t> pick(0, n - block);

    std::vector<double> ics;
    ics.reserve(static_cast<std::size_t>(replicates));
    std::vector<double> bs, bf;
    bs.reserve(n_blocks * block);
    bf.reserve(n_blocks * block);
    for (int r = 0; r < replicates; ++r) {
        bs.clear();
        bf.clear();
        for (std::size_t b = 0; b < n_blocks; ++b) {
            const std::size_t start = pick(rng);
            for (std::size_t k = 0; k < block; ++k) {
                bs.push_back(signal[start + k]);
                bf.push_back(fwd[start + k]);
            }
        }
        ics.push_back(pearson(bs, bf));
    }
    std::sort(ics.begin(), ics.end());
    const auto at = [&](double q) {
        const auto i = static_cast<std::size_t>(q * static_cast<double>(ics.size() - 1));
        return ics[i];
    };
    lo = at(0.025);
    hi = at(0.975);
}

// Normal approximation to the two-sided binomial test of hit rate = 1/2. The
// counts here are in the thousands, so the approximation is comfortable, and it
// avoids a lgamma summation over every k.
inline double binomial_p_two_sided(std::size_t hits, std::size_t trials) {
    if (trials == 0) return 1.0;
    const double n = static_cast<double>(trials);
    const double z = (static_cast<double>(hits) - 0.5 * n) / (0.5 * std::sqrt(n));
    return std::erfc(std::abs(z) / std::sqrt(2.0));
}

// One (signal, horizon) cell of the study.
inline SignalStats score_signal(std::string signal_name, std::string horizon_name,
                                const std::vector<double>& signal, const std::vector<double>& fwd,
                                std::size_t block, int bootstrap_replicates = 400) {
    SignalStats s;
    s.signal = std::move(signal_name);
    s.horizon = std::move(horizon_name);

    const auto base = evaluate(signal, fwd);
    s.n = base.n;
    s.decided = base.decided;
    s.ic = base.ic;
    s.hit_rate = base.hit_rate;
    s.rank_ic = spearman(signal, fwd);

    const auto hits = static_cast<std::size_t>(std::llround(base.hit_rate * static_cast<double>(base.decided)));
    s.hit_rate_p = binomial_p_two_sided(hits, base.decided);

    bootstrap_ic_ci(signal, fwd, block, bootstrap_replicates, s.ic_lo, s.ic_hi);
    return s;
}

}  // namespace exsim::signals
