#include "core/NumberFormat.hpp"

#include <algorithm>
#include <charconv>
#include <cmath>
#include <cstring>

namespace wavedock {

int format_plain_number(double value, char* buf, size_t buf_size, int max_decimals) {
    if (!buf || buf_size == 0) {
        return 0;
    }
    if (buf_size == 1) {
        buf[0] = '\0';
        return 0;
    }

    auto write_cstr = [&](const char* src, size_t len) -> int {
        const size_t copy_len = std::min(len, buf_size - 1);
        if (copy_len > 0) {
            std::memcpy(buf, src, copy_len);
        }
        buf[copy_len] = '\0';
        return static_cast<int>(copy_len);
    };

    if (std::isnan(value)) {
        return write_cstr("NaN", 3);
    }
    if (!std::isfinite(value)) {
        return (value > 0.0) ? write_cstr("Inf", 3) : write_cstr("-Inf", 4);
    }
    if (value == 0.0) {
        return write_cstr("0", 1);
    }

    const double abs_v = std::abs(value);
    if (abs_v >= 1e-10 && abs_v < 1e15) {
        max_decimals = std::clamp(max_decimals, 0, 10);
        int decimals = max_decimals;
        if (abs_v >= 1.0) {
            const int int_digits = static_cast<int>(std::floor(std::log10(abs_v))) + 1;
            const int safe_max = std::max(0, 13 - int_digits);
            decimals = std::min(max_decimals, safe_max);
        } else {
            const double threshold = std::pow(10.0, -max_decimals);
            if (abs_v < threshold) {
                const int lead = static_cast<int>(std::floor(-std::log10(abs_v)));
                decimals = std::min(13, lead + 4);
            }
        }

        char tmp[96];
        auto [ptr, ec] = std::to_chars(tmp, tmp + sizeof(tmp) - 1,
                                       value, std::chars_format::fixed, decimals);
        if (ec == std::errc{}) {
            size_t len = static_cast<size_t>(ptr - tmp);
            const char* dot = static_cast<const char*>(std::memchr(tmp, '.', len));
            if (dot != nullptr) {
                while (len > 0 && tmp[len - 1] == '0') {
                    --len;
                }
                if (len > 0 && tmp[len - 1] == '.') {
                    --len;
                }
            }
            if (len == 2 && tmp[0] == '-' && tmp[1] == '0') {
                return write_cstr("0", 1);
            }
            return write_cstr(tmp, len);
        }
    }

    char tmp[64];
    auto [ptr, ec] = std::to_chars(tmp, tmp + sizeof(tmp) - 1,
                                   value, std::chars_format::general, 6);
    if (ec != std::errc{}) {
        return write_cstr("0", 1);
    }
    size_t len = static_cast<size_t>(ptr - tmp);
    if (len == 2 && tmp[0] == '-' && tmp[1] == '0') {
        return write_cstr("0", 1);
    }
    return write_cstr(tmp, len);
}

std::string format_plain_string(double value, int max_decimals) {
    char buf[96];
    const int n = format_plain_number(value, buf, sizeof(buf), max_decimals);
    return std::string(buf, static_cast<size_t>(std::max(0, n)));
}

int format_csv_number(double value, char* buf, size_t buf_size) {
    if (!buf || buf_size == 0) {
        return 0;
    }
    if (buf_size == 1) {
        buf[0] = '\0';
        return 0;
    }

    auto write_cstr = [&](const char* src, size_t len) -> int {
        const size_t copy_len = std::min(len, buf_size - 1);
        if (copy_len > 0) {
            std::memcpy(buf, src, copy_len);
        }
        buf[copy_len] = '\0';
        return static_cast<int>(copy_len);
    };

    if (std::isnan(value)) {
        return write_cstr("NaN", 3);
    }
    if (!std::isfinite(value)) {
        return (value > 0.0) ? write_cstr("Inf", 3) : write_cstr("-Inf", 4);
    }
    if (value == 0.0) {
        return write_cstr("0", 1);
    }

    char raw[48];
    const double abs_v = std::abs(value);
    const bool use_scientific = abs_v < 1e-10 || abs_v >= 1e15;
    auto [ptr, ec] = use_scientific
        ? std::to_chars(raw, raw + sizeof(raw) - 1, value, std::chars_format::scientific)
        : std::to_chars(raw, raw + sizeof(raw) - 1, value);
    if (ec != std::errc{}) {
        return write_cstr("0", 1);
    }
    size_t raw_len = static_cast<size_t>(ptr - raw);
    if (raw_len == 2 && raw[0] == '-' && raw[1] == '0') {
        return write_cstr("0", 1);
    }

    if (use_scientific) {
        return write_cstr(raw, raw_len);
    }

    size_t e_pos = raw_len;
    for (size_t i = 0; i < raw_len; ++i) {
        if (raw[i] == 'e' || raw[i] == 'E') {
            e_pos = i;
            break;
        }
    }
    if (e_pos == raw_len) {
        return write_cstr(raw, raw_len);
    }

    int exp_val = 0;
    const char* exp_begin = raw + e_pos + 1;
    if (exp_begin < raw + raw_len && *exp_begin == '+') {
        ++exp_begin;
    }
    auto [ep, eec] = std::from_chars(exp_begin, raw + raw_len, exp_val);
    if (eec != std::errc{} || ep != raw + raw_len) {
        return write_cstr(raw, raw_len);
    }

    const bool neg = (raw[0] == '-');
    char digits[32];
    size_t digit_count = 0;
    int orig_int_digits = -1;
    for (size_t i = neg ? 1 : 0; i < e_pos; ++i) {
        if (raw[i] == '.') {
            orig_int_digits = static_cast<int>(digit_count);
        } else if (digit_count < sizeof(digits)) {
            digits[digit_count++] = raw[i];
        }
    }
    if (orig_int_digits < 0) {
        orig_int_digits = static_cast<int>(digit_count);
    }

    const int new_int_digits = orig_int_digits + exp_val;
    char out[64];
    size_t out_len = 0;
    auto push_ch = [&](char ch) {
        if (out_len < sizeof(out)) {
            out[out_len++] = ch;
        }
    };

    if (neg) {
        push_ch('-');
    }
    if (new_int_digits <= 0) {
        push_ch('0');
        push_ch('.');
        for (int z = 0; z < -new_int_digits; ++z) {
            push_ch('0');
        }
        for (size_t i = 0; i < digit_count; ++i) {
            push_ch(digits[i]);
        }
    } else if (new_int_digits >= static_cast<int>(digit_count)) {
        for (size_t i = 0; i < digit_count; ++i) {
            push_ch(digits[i]);
        }
        for (int z = static_cast<int>(digit_count); z < new_int_digits; ++z) {
            push_ch('0');
        }
    } else {
        const size_t split = static_cast<size_t>(new_int_digits);
        for (size_t i = 0; i < split; ++i) {
            push_ch(digits[i]);
        }
        push_ch('.');
        for (size_t i = split; i < digit_count; ++i) {
            push_ch(digits[i]);
        }
    }

    return write_cstr(out, out_len);
}

std::pair<double, double> compute_safe_auto_y_limits(double y_min, double y_max) noexcept {
    constexpr double kMaxPlotBound = 8e307;
    if (std::isnan(y_min) || std::isnan(y_max)) {
        return {-0.5, 0.5};
    }
    if (y_max < y_min) {
        std::swap(y_min, y_max);
    }
    const double lo = std::clamp(y_min, -kMaxPlotBound, kMaxPlotBound);
    const double hi = std::clamp(y_max, -kMaxPlotBound, kMaxPlotBound);
    const double half_span = hi * 0.5 - lo * 0.5;
    const double magnitude = std::max(std::abs(lo), std::abs(hi));
    const double pad = (half_span <= std::max(5e-13, magnitude * 1e-15))
        ? std::max(0.5, magnitude * 0.05)
        : half_span * 0.16;
    return {std::max(-kMaxPlotBound, lo - pad), std::min(kMaxPlotBound, hi + pad)};
}

} // namespace wavedock
