#include "core/FormatTemplate.hpp"

#include <algorithm>
#include <cctype>
#include <charconv>
#include <cmath>
#include <cstdint>

namespace wavedock {

namespace {

bool format_number(double value,
                   bool plus_flag,
                   bool space_flag,
                   int precision,
                   char spec,
                   std::string& out,
                   std::string& out_error) {
    char buf[128];

    if (spec == 'd' || spec == 'i') {
        if (std::abs(value) > 9.0e18) {
            out_error = "数值超出整数格式化范围";
            return false;
        }
        const long long iv = std::llround(value);
        if (iv >= 0) {
            if (plus_flag) {
                out.push_back('+');
            } else if (space_flag) {
                out.push_back(' ');
            }
        }
        auto [ptr, ec] = std::to_chars(buf, buf + sizeof(buf), iv);
        if (ec != std::errc{}) {
            out_error = "整数格式化失败";
            return false;
        }
        out.append(buf, static_cast<size_t>(ptr - buf));
        return true;
    }

    std::chars_format fmt = std::chars_format::general;
    bool uppercase = false;
    int eff_prec = precision;

    switch (spec) {
    case 'f':
        fmt = std::chars_format::fixed;
        if (eff_prec < 0) eff_prec = 6;
        break;
    case 'F':
        fmt = std::chars_format::fixed;
        uppercase = true;
        if (eff_prec < 0) eff_prec = 6;
        break;
    case 'e':
        fmt = std::chars_format::scientific;
        if (eff_prec < 0) eff_prec = 6;
        break;
    case 'E':
        fmt = std::chars_format::scientific;
        uppercase = true;
        if (eff_prec < 0) eff_prec = 6;
        break;
    case 'g':
        fmt = std::chars_format::general;
        if (eff_prec < 0) eff_prec = 6;
        break;
    case 'G':
        fmt = std::chars_format::general;
        uppercase = true;
        if (eff_prec < 0) eff_prec = 6;
        break;
    default:
        out_error = "不支持的格式占位符";
        return false;
    }

    eff_prec = std::clamp(eff_prec, 0, 9);
    auto [ptr, ec] = std::to_chars(buf, buf + sizeof(buf), value, fmt, eff_prec);
    if (ec != std::errc{}) {
        out_error = "浮点格式化失败";
        return false;
    }

    if (!std::signbit(value) && buf[0] != '-') {
        if (plus_flag) {
            out.push_back('+');
        } else if (space_flag) {
            out.push_back(' ');
        }
    }

    const size_t len = static_cast<size_t>(ptr - buf);
    const size_t start_pos = out.size();
    out.append(buf, len);
    if (uppercase) {
        for (size_t i = start_pos; i < out.size(); ++i) {
            if (out[i] == 'e') {
                out[i] = 'E';
            }
        }
    }
    return true;
}

} // namespace

bool format_param_template(std::string_view tmpl,
                           double value,
                           std::string& out,
                           std::string& out_error,
                           size_t max_output_bytes) {
    out.clear();
    out_error.clear();

    if (!std::isfinite(value)) {
        out_error = "滑块数值非有限数";
        return false;
    }

    out.reserve(std::min<size_t>(tmpl.size() + 32, max_output_bytes));
    bool used_placeholder = false;

    for (size_t i = 0; i < tmpl.size(); ++i) {
        const char ch = tmpl[i];
        if (ch == '\\') {
            if (i + 1 >= tmpl.size()) {
                out_error = "模板末尾存在孤立的反斜杠";
                return false;
            }
            const char next = tmpl[++i];
            switch (next) {
            case 'n': out.push_back('\n'); break;
            case 'r': out.push_back('\r'); break;
            case 't': out.push_back('\t'); break;
            case '\\': out.push_back('\\'); break;
            default:
                out.push_back('\\');
                out.push_back(next);
                break;
            }
        } else if (ch == '%') {
            if (i + 1 >= tmpl.size()) {
                out_error = "格式模板末尾存在不完整的 '%'";
                return false;
            }
            if (tmpl[i + 1] == '%') {
                out.push_back('%');
                ++i;
            } else {
                if (used_placeholder) {
                    out_error = "模板最多只允许包含一个数值占位符";
                    return false;
                }
                used_placeholder = true;
                size_t j = i + 1;
                bool plus_flag = false;
                bool space_flag = false;

                while (j < tmpl.size() && (tmpl[j] == '+' || tmpl[j] == ' ' || tmpl[j] == '-')) {
                    if (tmpl[j] == '+') plus_flag = true;
                    if (tmpl[j] == ' ') space_flag = true;
                    ++j;
                }

                int precision = -1;
                if (j < tmpl.size() && tmpl[j] == '.') {
                    ++j;
                    if (j >= tmpl.size() || !std::isdigit(static_cast<unsigned char>(tmpl[j]))) {
                        out_error = "小数点精度缺少数字";
                        return false;
                    }
                    int p = 0;
                    while (j < tmpl.size() && std::isdigit(static_cast<unsigned char>(tmpl[j]))) {
                        p = std::min(100, p * 10 + (tmpl[j] - '0'));
                        ++j;
                    }
                    precision = std::clamp(p, 0, 9);
                }

                if (j >= tmpl.size()) {
                    out_error = "格式占位符未结束";
                    return false;
                }

                const char spec = tmpl[j];
                if (spec != 'f' && spec != 'F' &&
                    spec != 'g' && spec != 'G' &&
                    spec != 'e' && spec != 'E' &&
                    spec != 'd' && spec != 'i') {
                    out_error = std::string("不支持的格式占位符: %") + spec +
                                "（仅支持 f/g/e/d/i）";
                    return false;
                }

                if (!format_number(value, plus_flag, space_flag, precision, spec, out, out_error)) {
                    return false;
                }
                i = j;
            }
        } else {
            out.push_back(ch);
        }

        if (out.size() > max_output_bytes) {
            out.clear();
            out_error = "格式化输出超过最大长度限制";
            return false;
        }
    }

    return true;
}

} // namespace wavedock
