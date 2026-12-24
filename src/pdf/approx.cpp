// SPDX-License-Identifier: Apache-2.0
#include "pdf/approx.h"

#include "common/exact_math.h"

#include <algorithm>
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

// e^x: 2^n e^r with |r| <= ln 2 / 2, e^r by its series.
double Exp(double x) {
    if (!(x > -700)) return 0;
    if (x > 690) return kHuge;
    const double n = Floor(x / kLn2 + 0.5), r = x - n * kLn2;
    double sum = 1;
    for (int k = 11; k > 0; k--) sum = 1 + sum * r / k;
    const uint64_t bits = static_cast<uint64_t>(static_cast<int64_t>(n) + 1023) << 52;
    double scale;
    std::memcpy(&scale, &bits, sizeof scale);
    return sum * scale;
}

// The sine of r radians, |r| <= pi / 4.
double SinSmall(double r) {
    const double s = r * r;
    return r * (1 - s / 6 * (1 - s / 20 * (1 - s / 42 * (1 - s / 72 * (1 - s / 110)))));
}

double CosSmall(double r) {
    const double s = r * r;
    return 1 - s / 2 * (1 - s / 12 * (1 - s / 30 * (1 - s / 56 * (1 - s / 90 * (1 - s / 132)))));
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
    double sum = 0;
    for (int k = 13; k > 0; k -= 2) sum = sum * q + 1.0 / k;
    return exponent * kLn2 + 2 * s * sum;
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
    const double q = t * t;
    double sum = 0;
    for (int k = 23; k > 0; k -= 2) sum = 1.0 / k - sum * q;
    double angle = t * sum * (180 / kPi) + (upper ? 45 : 0);
    if (ay >= ax) angle = 90 - angle;
    if (x < 0) angle = 180 - angle;
    if (y < 0) angle = 360 - angle;
    return angle < 360 ? angle : 0;
}

} // namespace rgui::pdf::approx
