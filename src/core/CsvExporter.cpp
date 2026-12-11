#include "core/CsvExporter.hpp"
#include "core/NumberFormat.hpp"

#include <windows.h>

#include <atomic>
#include <cmath>
#include <filesystem>
#include <mutex>
#include <string>
#include <system_error>

namespace wavedock {

namespace {

std::atomic<uint64_t> g_temp_seq{0};
std::mutex g_replace_mutex;

struct ExclusiveTempFile {
    HANDLE handle = INVALID_HANDLE_VALUE;
    std::filesystem::path path;

    ~ExclusiveTempFile() {
        close_handle();
        if (!path.empty()) {
            std::error_code ec;
            std::filesystem::remove(path, ec);
        }
    }

    void close_handle() {
        if (handle != INVALID_HANDLE_VALUE) {
            CloseHandle(handle);
            handle = INVALID_HANDLE_VALUE;
        }
    }

    void release_ownership() {
        close_handle();
        path.clear();
    }
};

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

bool create_exclusive_temp_file(const std::filesystem::path& target_path,
                                ExclusiveTempFile& out_tmp,
                                std::string* out_error) {
    const DWORD pid = GetCurrentProcessId();
    const uint64_t tick = static_cast<uint64_t>(GetTickCount64());

    for (int attempt = 0; attempt < 64; ++attempt) {
        const uint64_t seq = g_temp_seq.fetch_add(1, std::memory_order_relaxed);
        std::filesystem::path cand = target_path;
        cand += L".wavedock_" + std::to_wstring(pid) + L"_" +
                std::to_wstring(tick) + L"_" + std::to_wstring(seq) + L".tmp";

        HANDLE h = CreateFileW(
            cand.c_str(),
            GENERIC_WRITE,
            0,
            nullptr,
            CREATE_NEW,
            FILE_ATTRIBUTE_NORMAL,
            nullptr);
        if (h != INVALID_HANDLE_VALUE) {
            out_tmp.handle = h;
            out_tmp.path = std::move(cand);
            return true;
        }
        const DWORD err = GetLastError();
        if (err != ERROR_FILE_EXISTS) {
            if (out_error) {
                *out_error = "无法创建临时导出文件 (Win32 error " + std::to_string(err) + ")";
            }
            return false;
        }
    }

    if (out_error) {
        *out_error = "无法生成唯一临时导出文件名";
    }
    return false;
}

bool write_all_bytes(HANDLE h, std::string& buf, std::string* out_error) {
    size_t written_total = 0;
    while (written_total < buf.size()) {
        const DWORD chunk = static_cast<DWORD>(
            std::min<size_t>(buf.size() - written_total, 1024U * 1024U));
        DWORD written = 0;
        if (!WriteFile(h, buf.data() + written_total, chunk, &written, nullptr) || written == 0) {
            const DWORD err = GetLastError();
            if (out_error) {
                *out_error = "写入 CSV 临时文件失败 (Win32 error " + std::to_string(err) + ")";
            }
            buf.clear();
            return false;
        }
        written_total += written;
    }
    buf.clear();
    return true;
}

template <typename EmitRowsFn>
bool export_csv_impl(const std::filesystem::path& filepath,
                     const std::vector<std::string>& channel_names,
                     EmitRowsFn&& emit_rows,
                     std::string* out_error) {
    if (filepath.empty()) {
        if (out_error) {
            *out_error = "文件路径为空";
        }
        return false;
    }

    ExclusiveTempFile tmp;
    if (!create_exclusive_temp_file(filepath, tmp, out_error)) {
        return false;
    }

    std::string buf;
    buf.reserve(65536);

    buf += "Time(s)";
    for (const auto& name : channel_names) {
        buf.push_back(',');
        append_csv_escaped(buf, name, true);
    }
    buf += "\r\n";

    auto flush_if_needed = [&](bool force) -> bool {
        if (!force && buf.size() < 60000) {
            return true;
        }
        return write_all_bytes(tmp.handle, buf, out_error);
    };

    if (!emit_rows(buf, flush_if_needed)) {
        return false;
    }

    if (!buf.empty() && !write_all_bytes(tmp.handle, buf, out_error)) {
        return false;
    }

    if (!FlushFileBuffers(tmp.handle)) {
        const DWORD err = GetLastError();
        if (out_error) {
            *out_error = "刷新 CSV 临时文件失败 (Win32 error " + std::to_string(err) + ")";
        }
        return false;
    }
    tmp.close_handle();

    {
        // Distinct temp files can be written concurrently. Serialize replacement
        // so two exports to the same target cannot race inside MoveFileExW.
        std::lock_guard lock(g_replace_mutex);
        if (!MoveFileExW(tmp.path.c_str(), filepath.c_str(),
                         MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH)) {
            const DWORD err = GetLastError();
            if (out_error) {
                *out_error = "替换目标 CSV 文件失败 (Win32 error " + std::to_string(err) + ")";
            }
            return false;
        }
    }

    tmp.release_ownership();
    return true;
}

void append_csv_lossless_value(std::string& dst, double val) {
    char tmp[96];
    const int n = format_csv_number(val, tmp, sizeof(tmp));
    if (n > 0) {
        dst.append(tmp, static_cast<size_t>(n));
    }
}

} // namespace

bool export_csv(const std::filesystem::path& filepath,
                const StoreSnapshot& snapshot,
                std::string* out_error) {
    return export_csv_impl(
        filepath,
        snapshot.channel_names,
        [&](std::string& buf, const auto& flush_fn) -> bool {
            const size_t n_rows = snapshot.timestamps.size();
            const size_t n_cols = snapshot.channel_names.size();
            for (size_t r = 0; r < n_rows; ++r) {
                append_csv_lossless_value(buf, snapshot.timestamps[r]);
                for (size_t c = 0; c < n_cols; ++c) {
                    buf.push_back(',');
                    if (c < snapshot.channels.size() && r < snapshot.channels[c].size()) {
                        const double val = snapshot.channels[c][r];
                        if (std::isfinite(val)) {
                            append_csv_lossless_value(buf, val);
                        }
                    }
                }
                buf += "\r\n";
                if (!flush_fn(false)) {
                    return false;
                }
            }
            return true;
        },
        out_error);
}

bool export_csv(const std::filesystem::path& filepath,
                const ExportSnapshot& snapshot,
                std::string* out_error) {
    return export_csv_impl(
        filepath,
        snapshot.channel_names,
        [&](std::string& buf, const auto& flush_fn) -> bool {
            const size_t n_cols = snapshot.channel_names.size();
            size_t emitted = 0;
            for (size_t b = 0; b < snapshot.blocks.size() && emitted < snapshot.total_samples; ++b) {
                const TimeSeriesBlock& blk = *snapshot.blocks[b];
                const size_t start_off = (b == 0) ? snapshot.head_offset : 0;
                const size_t end_off = blk.count;
                for (size_t off = start_off; off < end_off && emitted < snapshot.total_samples; ++off, ++emitted) {
                    append_csv_lossless_value(buf, blk.ts[off]);
                    for (size_t c = 0; c < n_cols; ++c) {
                        buf.push_back(',');
                        if (c < blk.ch.size()) {
                            const double val = blk.ch[c].values[off];
                            if (std::isfinite(val)) {
                                append_csv_lossless_value(buf, val);
                            }
                        }
                    }
                    buf += "\r\n";
                    if (!flush_fn(false)) {
                        return false;
                    }
                }
            }
            return true;
        },
        out_error);
}

bool export_csv(const std::filesystem::path& filepath,
                const TimeSeriesStore& store,
                std::string* out_error) {
    return export_csv(filepath, store.create_export_snapshot(), out_error);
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
                      store.create_export_snapshot(), out_error);
}

} // namespace wavedock
