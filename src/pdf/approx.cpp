// SPDX-License-Identifier: Apache-2.0
#include "pdf/approx.h"

#include "common/exact_math.h"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <cstring>

namespace rgui::pdf::approx {
namespace {

using RayoMd::ExactMath::Floor;

constexpr double kLn2 = 0.693147180559945309;
constexpr double kPi = 3.14159265358979324;
constexpr double kHuge = 1e300;

double Bounded(double v) {
    return v > -kHuge ? (v < kHuge ? v : kHuge) : -kHuge;  // NaN becomes -kHuge
}

// terms[0] q^(N - 1) + ... + terms[N - 1].
template <size_t N>
double Series(const double (&terms)[N], double q) {
    double sum = terms[0];
    for (size_t i = 1; i < N; i++) sum = sum * q + terms[i];
    return sum;
}

// e^x: 2^n e^r with |r| <= ln 2 / 2, e^r by its series.
double Exp(double x) {
    if (!(x > -700)) return 0;
    if (x > 690) return kHuge;
    const int64_t n = static_cast<int64_t>(x * (1 / kLn2) + (x < 0 ? -0.5 : 0.5));
    constexpr double kTerms[] = {1.0 / 362880, 1.0 / 40320, 1.0 / 5040, 1.0 / 720, 1.0 / 120, 1.0 / 24, 1.0 / 6, 0.5, 1, 1};
    const uint64_t bits = static_cast<uint64_t>(n + 1023) << 52;
    double scale;
    std::memcpy(&scale, &bits, sizeof scale);
    return Series(kTerms, x - static_cast<double>(n) * kLn2) * scale;
}

// The sine of r radians, |r| <= pi / 4.
double SinSmall(double r) {
    constexpr double kTerms[] = {-1.0 / 39916800, 1.0 / 362880, -1.0 / 5040, 1.0 / 120, -1.0 / 6, 1};
    return r * Series(kTerms, r * r);
}

double CosSmall(double r) {
    constexpr double kTerms[] = {1.0 / 479001600, -1.0 / 3628800, 1.0 / 40320, -1.0 / 720, 1.0 / 24, -0.5, 1};
    return Series(kTerms, r * r);
}

} // namespace

double Ln(double x) {
    if (!(x > 0)) return 0;
    x = std::min(x, kHuge);
    int exponent = 0;
    if (x < 1e-300) {  // subnormal numbers
        x *= 18014398509481984.0;  // 2^54
        exponent = -54;
    }
    uint64_t bits;
    std::memcpy(&bits, &x, sizeof bits);
    exponent += static_cast<int>(bits >> 52) - 1023;
    bits = (bits & 0xFFFFFFFFFFFFFull) | uint64_t(1023) << 52;
    double m;
    std::memcpy(&m, &bits, sizeof m);
    if (m > 1.41421356237309505) {
        m /= 2;
        exponent++;
    }
    // ln m = 2 (s + s^3 / 3 + s^5 / 5 + ...), |s| < 0.172.
    const double s = (m - 1) / (m + 1), q = s * s;
    constexpr double kTerms[] = {1.0 / 11, 1.0 / 9, 1.0 / 7, 1.0 / 5, 1.0 / 3, 1};
    return exponent * kLn2 + 2 * s * Series(kTerms, q);
}

double Power(double x, double y) {
    x = Bounded(x);
    y = Bounded(y);
    if (y == 0) return 1;
    if (y == Floor(y) && y >= -1024 && y <= 1024) {
        double result = 1, square = x;
        for (unsigned n = static_cast<unsigned>(y < 0 ? -y : y); n > 0; n >>= 1) {
            if (n & 1) result = Bounded(result * square);
            square = Bounded(square * square);
        }
        if (y > 0) return result;
        return result == 0 ? 0 : Bounded(1 / result);
    }
    return x > 0 ? Exp(Bounded(y * Ln(x))) : 0;
}

double SinDegrees(double degrees) {
    if (!(degrees > -1e15 && degrees < 1e15)) return 0;
    const double quarter = Floor(degrees / 90 + 0.5);
    const double r = (degrees - quarter * 90) * (kPi / 180);
    const int q = static_cast<int>(quarter - 4 * Floor(quarter / 4));
    const double value = (q & 1) != 0 ? CosSmall(r) : SinSmall(r);
    return (q & 2) != 0 ? -value : value;
}

double CosDegrees(double degrees) {
    return degrees > -1e15 && degrees < 1e15 ? SinDegrees(degrees + 90) : 0;
}

double AtanDegrees(double y, double x) {
    x = Bounded(x);
    y = Bounded(y);
    const double ax = x < 0 ? -x : x, ay = y < 0 ? -y : y;
    if (ax == 0 && ay == 0) return 0;
    // atan t, t in [0, 1], about 0 or about pi / 4; z is at most tan(pi / 8).
    double t = ax > ay ? ay / ax : ax / ay;
    const bool upper = t > 0.4142135623730950;
    if (upper) t = (t - 1) / (t + 1);
    constexpr double kTerms[] = {-1.0 / 23, 1.0 / 21, -1.0 / 19, 1.0 / 17, -1.0 / 15, 1.0 / 13,
                                 -1.0 / 11, 1.0 / 9,  -1.0 / 7,  1.0 / 5,  -1.0 / 3,  1};
    double angle = t * Series(kTerms, t * t) * (180 / kPi) + (upper ? 45 : 0);
    if (ay >= ax) angle = 90 - angle;
    if (x < 0) angle = 180 - angle;
    if (y < 0) angle = 360 - angle;
    return angle < 360 ? angle : 0;
}

} // namespace rgui::pdf::approx
