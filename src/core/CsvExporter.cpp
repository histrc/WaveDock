#include "core/CsvExporter.hpp"

#include <windows.h>

#include <charconv>
#include <cmath>
#include <fstream>
#include <system_error>

namespace wavedock {

namespace {

std::wstring utf8_to_wide(const std::string& s) {
    if (s.empty()) {
        return {};
    }
    int len = MultiByteToWideChar(CP_UTF8, 0, s.data(), static_cast<int>(s.size()), nullptr, 0);
    if (len <= 0) {
        return {};
    }
    std::wstring out(static_cast<size_t>(len), L'\0');
    MultiByteToWideChar(CP_UTF8, 0, s.data(), static_cast<int>(s.size()), out.data(), len);
    return out;
}

void append_csv_escaped(std::string& dst, std::string_view field, bool neutralize_formula) {
    std::string sanitized;
    if (neutralize_formula && !field.empty()) {
        const char first = field.front();
        if (first == '=' || first == '+' || first == '-' || first == '@' ||
            first == '\t' || first == '\r') {
            sanitized.reserve(field.size() + 1);
            sanitized.push_back('\'');
            sanitized.append(field);
            field = sanitized;
        }
    }

    const bool needs_quotes = field.find_first_of(",\"\r\n") != std::string_view::npos;
    if (!needs_quotes) {
        dst.append(field);
        return;
    }
    dst.push_back('"');
    for (char ch : field) {
        if (ch == '"') {
            dst.push_back('"');
        }
        dst.push_back(ch);
    }
    dst.push_back('"');
}

bool append_double(std::string& dst, double v, std::chars_format fmt, int precision) {
    if (!std::isfinite(v)) {
        return false;
    }
    char buf[64];
    auto [ptr, ec] = std::to_chars(buf, buf + sizeof(buf), v, fmt, precision);
    if (ec != std::errc{}) {
        return false;
    }
    dst.append(buf, static_cast<size_t>(ptr - buf));
    return true;
}

bool flush_buffer(std::ofstream& ofs, std::string& buf, std::string* out_error) {
    if (buf.empty()) {
        return true;
    }
    ofs.write(buf.data(), static_cast<std::streamsize>(buf.size()));
    buf.clear();
    if (!ofs.good()) {
        if (out_error) {
            *out_error = "写入 CSV 临时文件失败";
        }
        return false;
    }
    return true;
}

} // namespace

bool export_csv(const std::filesystem::path& filepath,
                const StoreSnapshot& snapshot,
                std::string* out_error) {
    if (filepath.empty()) {
        if (out_error) {
            *out_error = "文件路径为空";
        }
        return false;
    }

    std::filesystem::path tmp_path = filepath;
    tmp_path += L".tmp";

    {
        std::ofstream ofs(tmp_path, std::ios::binary | std::ios::trunc);
        if (!ofs.is_open()) {
            if (out_error) {
                *out_error = "无法创建临时导出文件";
            }
            return false;
        }

        const size_t n_rows = snapshot.timestamps.size();
        const size_t n_cols = snapshot.channel_names.size();

        std::string buf;
        buf.reserve(65536);

        buf += "Time(s)";
        for (size_t c = 0; c < n_cols; ++c) {
            buf.push_back(',');
            append_csv_escaped(buf, snapshot.channel_names[c], true);
        }
        buf += "\r\n";

        for (size_t r = 0; r < n_rows; ++r) {
            const double t = snapshot.timestamps[r];
            if (!append_double(buf, t, std::chars_format::fixed, 6)) {
                if (!append_double(buf, t, std::chars_format::general, 9)) {
                    buf += "0";
                }
            }
            for (size_t c = 0; c < n_cols; ++c) {
                buf.push_back(',');
                if (c < snapshot.channels.size() && r < snapshot.channels[c].size()) {
                    append_double(buf, snapshot.channels[c][r], std::chars_format::general, 8);
                }
            }
            buf += "\r\n";

            if (buf.size() >= 60000 && !flush_buffer(ofs, buf, out_error)) {
                ofs.close();
                std::error_code ec;
                std::filesystem::remove(tmp_path, ec);
                return false;
            }
        }

        if (!flush_buffer(ofs, buf, out_error)) {
            ofs.close();
            std::error_code ec;
            std::filesystem::remove(tmp_path, ec);
            return false;
        }

        ofs.flush();
        ofs.close();
        if (ofs.fail()) {
            std::error_code ec;
            std::filesystem::remove(tmp_path, ec);
            if (out_error) {
                *out_error = "关闭 CSV 临时文件时发生错误";
            }
            return false;
        }
    }

    if (!MoveFileExW(tmp_path.c_str(), filepath.c_str(),
                     MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH)) {
        const DWORD err = GetLastError();
        std::error_code ec;
        std::filesystem::remove(tmp_path, ec);
        if (out_error) {
            *out_error = "替换目标 CSV 文件失败 (Win32 error " + std::to_string(err) + ")";
        }
        return false;
    }

    return true;
}

bool export_csv(const std::filesystem::path& filepath,
                const TimeSeriesStore& store,
                std::string* out_error) {
    return export_csv(filepath, store.create_snapshot(), out_error);
}

bool export_csv(const std::string& filepath_utf8,
                const TimeSeriesStore& store,
                std::string* out_error) {
    if (filepath_utf8.empty()) {
        if (out_error) {
            *out_error = "文件路径为空";
        }
        return false;
    }
    return export_csv(std::filesystem::path(utf8_to_wide(filepath_utf8)),
                      store.create_snapshot(), out_error);
}

} // namespace wavedock
