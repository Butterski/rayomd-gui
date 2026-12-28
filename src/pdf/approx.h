// SPDX-License-Identifier: Apache-2.0
// The transcendental functions that colours and PDF functions need, by short series, to a relative
// error under 1e-9: far below a step of an 8-bit colour, and the same on every machine, without
// libm. Any argument gives a finite result.
#pragma once

namespace rgui::pdf::approx {

// x^y for x >= 0 (a negative x counts as 0 unless y is a whole number); exact products where y is
// a whole number up to 1,024. 0^0 is 1, 0 to a negative power 0.
double Power(double x, double y);
// The natural logarithm; 0 for x <= 0.
double Ln(double x);
// Of an angle in degrees, exact at multiples of 90.
double SinDegrees(double degrees);
double CosDegrees(double degrees);
// The angle of (x, y) in degrees, [0, 360); 0 for (0, 0).
double AtanDegrees(double y, double x);

} // namespace rgui::pdf::approx
