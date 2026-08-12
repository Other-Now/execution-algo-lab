#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>

#include <cmath>
#include <vector>

#include "exsim/algos/volume_curve.hpp"
#include "exsim/math/nelder_mead.hpp"

using namespace exsim;
using Catch::Approx;

TEST_CASE("Nelder-Mead finds the minimum of a quadratic bowl", "[math]") {
    // f(x,y) = (x-3)^2 + (y+1)^2, minimum 0 at (3,-1).
    auto f = [](const std::vector<double>& v) {
        return (v[0] - 3.0) * (v[0] - 3.0) + (v[1] + 1.0) * (v[1] + 1.0);
    };
    const auto r = math::nelder_mead(f, {0.0, 0.0});
    CHECK(r.converged);
    CHECK(r.x[0] == Approx(3.0).margin(1e-5));
    CHECK(r.x[1] == Approx(-1.0).margin(1e-5));
    CHECK(r.f == Approx(0.0).margin(1e-9));
}

TEST_CASE("Nelder-Mead handles the Rosenbrock valley", "[math]") {
    // The standard hard case for a derivative-free method: a curved, nearly flat
    // valley with the minimum at (1,1). Worth testing because the volume-curve
    // objective is also a long thin valley -- amplitude and decay rate trade off
    // against each other almost exactly.
    auto f = [](const std::vector<double>& v) {
        const double a = 1.0 - v[0];
        const double b = v[1] - v[0] * v[0];
        return a * a + 100.0 * b * b;
    };
    math::NelderMeadOptions opt;
    opt.max_iterations = 20000;
    const auto r = math::nelder_mead(f, {-1.2, 1.0}, opt);
    CHECK(r.x[0] == Approx(1.0).margin(1e-3));
    CHECK(r.x[1] == Approx(1.0).margin(1e-3));
}

TEST_CASE("r_squared is 1 for an exact fit and 0 against the mean", "[math]") {
    const std::vector<double> obs = {1.0, 2.0, 3.0, 4.0};
    CHECK(math::r_squared(obs, obs) == Approx(1.0));
    CHECK(math::r_squared(obs, {2.5, 2.5, 2.5, 2.5}) == Approx(0.0));
}

TEST_CASE("a fitted volume curve is a normalized, monotonic CDF", "[volume_curve]") {
    algos::UCurveParams p;
    p.a = 2.0;
    p.b = 8.0;
    p.c = 3.0;
    p.d = 10.0;
    p.e = 0.5;
    const algos::VolumeCurve c(p);

    CHECK(c.cum_fraction(0.0) == Approx(0.0));
    CHECK(c.cum_fraction(1.0) == Approx(1.0));
    // Monotonic: a decreasing CDF would make the VWAP schedule buy shares back.
    double prev = 0.0;
    for (int i = 0; i <= 100; ++i) {
        const double v = c.cum_fraction(i / 100.0);
        CHECK(v >= prev - 1e-12);
        prev = v;
    }

    // Bucket fractions partition the session exactly.
    double total = 0.0;
    for (int i = 0; i < 26; ++i) total += c.bucket_fraction(i, 26);
    CHECK(total == Approx(1.0).margin(1e-9));
}

TEST_CASE("a U-shaped curve puts more volume at the open and close than midday",
          "[volume_curve]") {
    algos::UCurveParams p;
    p.a = 2.0;
    p.b = 8.0;
    p.c = 3.0;
    p.d = 10.0;
    p.e = 0.5;
    const algos::VolumeCurve c(p);
    const double open = c.bucket_fraction(0, 13);
    const double midday = c.bucket_fraction(6, 13);
    const double close = c.bucket_fraction(12, 13);
    CHECK(open > midday);
    CHECK(close > midday);
}

TEST_CASE("the curve fit recovers a shape it was generated from", "[volume_curve]") {
    // Generate bucket fractions from known parameters, fit them back, and check
    // the fitted SHAPE matches. The parameters themselves are not identifiable
    // one-for-one -- swapping which exponential covers the open is an equivalent
    // fit -- so asserting on a,b,c,d would be testing the optimizer's tie-break
    // rather than the fit.
    algos::UCurveParams truth;
    truth.a = 1.5;
    truth.b = 7.0;
    truth.c = 2.5;
    truth.d = 9.0;
    truth.e = 0.4;
    const algos::VolumeCurve gen(truth);

    const int nb = 78;
    std::vector<double> shape(nb);
    for (int i = 0; i < nb; ++i) shape[i] = gen.bucket_fraction(i, nb);

    const auto fit = algos::fit_volume_curve({shape});
    CHECK(fit.r_squared > 0.999);

    for (int i = 0; i < nb; ++i)
        CHECK(fit.curve.bucket_fraction(i, nb) == Approx(shape[i]).margin(1e-4));
}

TEST_CASE("pooling averages the cross-section before fitting", "[volume_curve]") {
    // Two symbols with opposite skews should fit to something between them, not
    // to either one -- that is what makes the leave-one-out curve a consensus
    // shape rather than whichever symbol happened to be listed first.
    const int nb = 10;
    std::vector<double> front(nb, 0.0), back(nb, 0.0);
    for (int i = 0; i < nb; ++i) {
        front[i] = (nb - i);
        back[i] = (i + 1);
    }
    auto norm = [](std::vector<double>& v) {
        double s = 0;
        for (double x : v) s += x;
        for (double& x : v) x /= s;
    };
    norm(front);
    norm(back);

    const auto fit = algos::fit_volume_curve({front, back});
    const double first = fit.curve.bucket_fraction(0, nb);
    const double last = fit.curve.bucket_fraction(nb - 1, nb);
    CHECK(first < front[0]);
    CHECK(last > front[nb - 1]);
}

TEST_CASE("normalized_shape turns raw buckets into fractions summing to one",
          "[volume_curve]") {
    algos::VolumeProfile p(0, 1000, 4);
    p.add(50, 100);
    p.add(300, 300);
    p.add(600, 400);
    p.add(800, 200);
    p.finalize();

    const auto shape = algos::normalized_shape(p);
    REQUIRE(shape.size() == 4);
    double total = 0.0;
    for (double v : shape) total += v;
    CHECK(total == Approx(1.0));
    CHECK(shape[0] == Approx(0.10));
    CHECK(shape[2] == Approx(0.40));
}

TEST_CASE("an empty profile normalizes to zeros rather than dividing by zero",
          "[volume_curve]") {
    algos::VolumeProfile p(0, 1000, 4);
    p.finalize();
    const auto shape = algos::normalized_shape(p);
    REQUIRE(shape.size() == 4);
    for (double v : shape) CHECK(v == 0.0);
}
