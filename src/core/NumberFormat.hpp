#pragma once

#include <cstddef>
#include <string>
#include <utility>

namespace wavedock {

/**
 * Formats a double as a plain decimal number (without scientific notation for
 * values with magnitude in [1e-10, 1e15)), trimming trailing fractional zeros.
 * Returns the number of characters written (excluding the NUL terminator).
 */
int format_plain_number(double value, char* buf, size_t buf_size, int max_decimals = 4);

/**
 * Convenience wrapper around format_plain_number returning a std::string.
 */
std::string format_plain_string(double value, int max_decimals = 4);

/**
 * Preserves the exact IEEE-754 value of finite numbers, normalizing -0.0 to "0".
 * Magnitudes in [1e-10, 1e15) use plain decimal notation. Other nonzero finite
 * values use the shortest round-trip scientific notation.
 */
int format_csv_number(double value, char* buf, size_t buf_size);

std::pair<double, double> compute_safe_auto_y_limits(double y_min, double y_max) noexcept;

} // namespace wavedock
