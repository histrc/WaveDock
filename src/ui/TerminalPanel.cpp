#include "ui/TerminalPanel.hpp"

#include "imgui.h"

#include <algorithm>
#include <cctype>
#include <cstdio>
#include <ctime>

namespace wavedock {

namespace {

constexpr size_t kMaxTerminalEntries = 3000;
constexpr size_t kMaxTerminalBytes = 512 * 1024;
constexpr size_t kMaxRxLinesPerBatch = 256;
constexpr size_t kMaxLineSliceBytes = 256;

std::string current_time_hms() {
    auto now = std::chrono::system_clock::now();
    auto ms = std::chrono::duration_cast<std::chrono::milliseconds>(now.time_since_epoch()) % 1000;
    std::time_t t = std::chrono::system_clock::to_time_t(now);
    std::tm tm_now{};
    localtime_s(&tm_now, &t);
    char buf[24];
    std::snprintf(buf, sizeof(buf), "%02d:%02d:%02d.%03lld",
                  tm_now.tm_hour, tm_now.tm_min, tm_now.tm_sec,
                  static_cast<long long>(ms.count()));
    return buf;
}

std::string format_hex(std::span<const uint8_t> bytes) {
    std::string out;
    out.reserve(bytes.size() * 3);
    constexpr char kHex[] = "0123456789ABCDEF";
    for (size_t i = 0; i < bytes.size(); ++i) {
        if (i > 0) {
            out.push_back(' ');
        }
        out.push_back(kHex[(bytes[i] >> 4) & 0x0F]);
        out.push_back(kHex[bytes[i] & 0x0F]);
    }
    return out;
}

std::string sanitize_ascii_utf8(std::span<const uint8_t> bytes) {
    std::string out;
    out.reserve(bytes.size());
    for (uint8_t b : bytes) {
        if (b == '\r') {
            continue;
        }
        if (b == '\n' || b == '\t' || (b >= 0x20 && b < 0x7F) || b >= 0x80) {
            out.push_back(static_cast<char>(b));
        } else {
            out.push_back('.');
        }
    }
    while (!out.empty() && out.back() == '\n') {
        out.pop_back();
    }
    return out;
}

size_t utf8_safe_split_len(std::span<const uint8_t> data, size_t max_bytes) {
    if (data.size() <= max_bytes) {
        return data.size();
    }
    size_t cut = max_bytes;
    // Back off from UTF-8 continuation bytes (10xxxxxx) so multi-byte glyphs are never severed.
    size_t back = 0;
    while (cut > 0 && back < 4 && (data[cut] & 0xC0) == 0x80) {
        --cut;
        ++back;
    }
    if (cut == 0) {
        return max_bytes;
    }
    return cut;
}

bool parse_hex_string(const char* str, std::vector<uint8_t>& out, std::string& err) {
    out.clear();
    err.clear();
    std::string cleaned;
    for (const char* p = str; *p; ++p) {
        if (!std::isspace(static_cast<unsigned char>(*p))) {
            cleaned.push_back(*p);
        }
    }
    if (cleaned.empty()) {
        err = "HEX 发送内容为空";
        return false;
    }
    if (cleaned.size() % 2 != 0) {
        err = "HEX 字符串长度必须为偶数";
        return false;
    }
    auto hex_val = [](char ch) -> int {
        if (ch >= '0' && ch <= '9') return ch - '0';
        if (ch >= 'a' && ch <= 'f') return ch - 'a' + 10;
        if (ch >= 'A' && ch <= 'F') return ch - 'A' + 10;
        return -1;
    };
    for (size_t i = 0; i < cleaned.size(); i += 2) {
        int hi = hex_val(cleaned[i]);
        int lo = hex_val(cleaned[i + 1]);
        if (hi < 0 || lo < 0) {
            err = "包含非法十六进制字符";
            out.clear();
            return false;
        }
        out.push_back(static_cast<uint8_t>((hi << 4) | lo));
    }
    return true;
}

bool icontains(const std::string& haystack, const char* needle) {
    if (!needle || *needle == '\0') {
        return true;
    }
    auto it = std::search(
        haystack.begin(), haystack.end(),
        needle, needle + std::char_traits<char>::length(needle),
        [](char a, char b) {
            return std::tolower(static_cast<unsigned char>(a)) ==
                   std::tolower(static_cast<unsigned char>(b));
        });
    return it != haystack.end();
}

} // namespace

void TerminalPanel::ensure_hex_line(TerminalEntry& e) {
    if (e.hex_line.empty() && !e.raw_bytes.empty()) {
        e.hex_line = format_hex(e.raw_bytes);
        total_stored_bytes_ += e.hex_line.size();
    }
}

bool TerminalPanel::matches_filter(TerminalEntry& e) {
    if (filter_buf_[0] == '\0') {
        return true;
    }
    if (hex_display_) {
        ensure_hex_line(e);
        return icontains(e.hex_line, filter_buf_);
    }
    return icontains(e.text_line, filter_buf_);
}

void TerminalPanel::ensure_filter_cache() {
    if (!filter_cache_dirty_ &&
        cached_filter_hex_ == hex_display_ &&
        cached_filter_str_ == filter_buf_) {
        return;
    }

    cached_filter_str_ = filter_buf_;
    cached_filter_hex_ = hex_display_;
    filter_cache_dirty_ = false;
    filtered_seqs_.clear();

    if (!cached_filter_str_.empty()) {
        for (size_t i = 0; i < entries_.size(); ++i) {
            if (matches_filter(entries_[i])) {
                filtered_seqs_.push_back(first_entry_seq_ + i);
            }
        }
    }
    enforce_memory_budget();
}

void TerminalPanel::push_entry(TerminalEntry&& entry) {
    const size_t entry_bytes = entry.raw_bytes.size() + entry.text_line.size() + entry.hex_line.size();
    total_stored_bytes_ += entry_bytes;
    const uint64_t seq = next_entry_seq_++;
    entries_.push_back(std::move(entry));

    if (!filter_cache_dirty_ && !cached_filter_str_.empty()) {
        if (matches_filter(entries_.back())) {
            filtered_seqs_.push_back(seq);
        }
    }

    enforce_memory_budget();
}

void TerminalPanel::enforce_memory_budget() {
    if (!hex_display_ && total_stored_bytes_ > kMaxTerminalBytes) {
        for (auto& entry : entries_) {
            if (!entry.raw_bytes.empty() && !entry.hex_line.empty()) {
                total_stored_bytes_ -= entry.hex_line.size();
                std::string{}.swap(entry.hex_line);
            }
            if (total_stored_bytes_ <= kMaxTerminalBytes) {
                break;
            }
        }
    }
    while (entries_.size() > kMaxTerminalEntries || total_stored_bytes_ > kMaxTerminalBytes) {
        const auto& front = entries_.front();
        const size_t front_bytes = front.raw_bytes.size() + front.text_line.size() + front.hex_line.size();
        total_stored_bytes_ = (total_stored_bytes_ >= front_bytes) ? (total_stored_bytes_ - front_bytes) : 0;
        entries_.pop_front();
        ++first_entry_seq_;
    }

    if (!filtered_seqs_.empty()) {
        auto it = std::lower_bound(filtered_seqs_.begin(), filtered_seqs_.end(), first_entry_seq_);
        if (it != filtered_seqs_.begin()) {
            filtered_seqs_.erase(filtered_seqs_.begin(), it);
        }
    }
}

void TerminalPanel::append_rx(std::span<const uint8_t> bytes) {
    if (pause_log_ || bytes.empty()) {
        return;
    }

    rx_line_buf_.insert(rx_line_buf_.end(), bytes.begin(), bytes.end());
    rx_buf_last_time_ = std::chrono::steady_clock::now();
    if (rx_line_buf_.size() > 65536) {
        const size_t drop = rx_line_buf_.size() - 8192;
        rx_line_buf_.erase(rx_line_buf_.begin(), rx_line_buf_.begin() + static_cast<ptrdiff_t>(drop));
        ++dropped_log_lines_;
    }

    const std::string ts = current_time_hms();
    size_t consumed = 0;
    size_t lines_added = 0;

    while (consumed < rx_line_buf_.size()) {
        auto rem = std::span<const uint8_t>(rx_line_buf_).subspan(consumed);
        auto nl = std::find(rem.begin(), rem.end(), static_cast<uint8_t>('\n'));

        size_t slice_len = 0;
        if (nl != rem.end()) {
            const size_t line_bytes = static_cast<size_t>(std::distance(rem.begin(), nl)) + 1;
            if (line_bytes <= kMaxLineSliceBytes) {
                slice_len = line_bytes;
            } else {
                slice_len = utf8_safe_split_len(rem, kMaxLineSliceBytes);
            }
        } else if (rem.size() >= kMaxLineSliceBytes || hex_display_) {
            slice_len = utf8_safe_split_len(rem, kMaxLineSliceBytes);
        } else {
            // Wait briefly for '\n' or idle timeout so UTF-8 and lines stay intact.
            break;
        }

        if (lines_added >= kMaxRxLinesPerBatch) {
            // Count skipped remaining lines explicitly instead of silent truncation.
            size_t extra_lines = 0;
            for (size_t i = consumed; i < rx_line_buf_.size(); ++i) {
                if (rx_line_buf_[i] == '\n') {
                    ++extra_lines;
                }
            }
            dropped_log_lines_ += std::max<size_t>(1, extra_lines);
            consumed = rx_line_buf_.size();
            break;
        }

        auto slice = rem.subspan(0, slice_len);
        TerminalEntry e;
        e.kind = TerminalEntry::Kind::Rx;
        e.time_str = ts;
        e.raw_bytes.assign(slice.begin(), slice.end());
        e.text_line = sanitize_ascii_utf8(slice);
        push_entry(std::move(e));
        consumed += slice_len;
        ++lines_added;
    }

    if (consumed > 0) {
        rx_line_buf_.erase(rx_line_buf_.begin(), rx_line_buf_.begin() + static_cast<ptrdiff_t>(consumed));
    }
}

void TerminalPanel::append_tx(std::span<const uint8_t> bytes) {
    if (bytes.empty()) {
        return;
    }
    TerminalEntry e;
    e.kind = TerminalEntry::Kind::Tx;
    e.time_str = current_time_hms();
    e.raw_bytes.assign(bytes.begin(), bytes.end());
    e.text_line = sanitize_ascii_utf8(bytes);
    push_entry(std::move(e));
}

void TerminalPanel::append_system(const std::string& msg, bool is_error) {
    TerminalEntry e;
    e.kind = is_error ? TerminalEntry::Kind::Error : TerminalEntry::Kind::Info;
    e.time_str = current_time_hms();
    e.text_line = msg;
    e.hex_line = msg;
    push_entry(std::move(e));
}

void TerminalPanel::flush_pending_rx(bool discard_only) {
    if (rx_line_buf_.empty()) {
        return;
    }
    if (discard_only || pause_log_) {
        rx_line_buf_.clear();
        return;
    }

    const std::string ts = current_time_hms();
    size_t consumed = 0;
    while (consumed < rx_line_buf_.size()) {
        auto rem = std::span<const uint8_t>(rx_line_buf_).subspan(consumed);
        const size_t slice_len = utf8_safe_split_len(rem, kMaxLineSliceBytes);
        auto slice = rem.subspan(0, slice_len);
        TerminalEntry e;
        e.kind = TerminalEntry::Kind::Rx;
        e.time_str = ts;
        e.raw_bytes.assign(slice.begin(), slice.end());
        e.text_line = sanitize_ascii_utf8(slice);
        push_entry(std::move(e));
        consumed += slice_len;
    }
    rx_line_buf_.clear();
}

void TerminalPanel::tick_idle_flush() {
    if (rx_line_buf_.empty() || pause_log_) {
        return;
    }
    const auto now = std::chrono::steady_clock::now();
    if ((now - rx_buf_last_time_) >= std::chrono::milliseconds(120)) {
        flush_pending_rx(false);
    }
}

void TerminalPanel::clear() {
    entries_.clear();
    rx_line_buf_.clear();
    filtered_seqs_.clear();
    total_stored_bytes_ = 0;
    dropped_log_lines_ = 0;
    first_entry_seq_ = next_entry_seq_;
    filter_cache_dirty_ = true;
}

void TerminalPanel::stop_timed_send() {
    timed_send_ = false;
}

void TerminalPanel::tick_timed_send(bool session_active,
                                    const std::function<void(std::span<const uint8_t>)>& send_callback) {
    if (!timed_send_) {
        return;
    }
    if (!session_active || !send_callback) {
        timed_send_ = false;
        return;
    }
    const auto now = std::chrono::steady_clock::now();
    const auto elapsed = std::chrono::duration_cast<std::chrono::milliseconds>(now - last_timed_send_).count();
    if (elapsed >= std::max(10, timed_interval_ms_)) {
        last_timed_send_ = now;
        emit_tx(send_callback);
    }
}

void TerminalPanel::emit_tx(const std::function<void(std::span<const uint8_t>)>& send_callback) {
    if (!send_callback) {
        return;
    }
    std::vector<uint8_t> payload;
    if (tx_hex_mode_) {
        if (!parse_hex_string(tx_buf_, payload, tx_error_)) {
            return;
        }
    } else {
        tx_error_.clear();
        std::string s(tx_buf_);
        if (line_ending_idx_ == 0) {
            s += "\r\n";
        } else if (line_ending_idx_ == 1) {
            s += "\n";
        }
        payload.assign(s.begin(), s.end());
    }
    if (!payload.empty()) {
        send_callback(payload);
    }
}

void TerminalPanel::render(ImFont* mono_font,
                           const std::function<void(std::span<const uint8_t>)>& send_callback) {
    if (!ImGui::Begin("串口终端")) {
        ImGui::End();
        return;
    }

    // Top controls
    if (ImGui::Checkbox("HEX 显示", &hex_display_)) {
        filter_cache_dirty_ = true;
    }
    ImGui::SameLine();
    ImGui::Checkbox("时间戳", &show_timestamp_);
    ImGui::SameLine();
    ImGui::Checkbox("自动滚屏", &auto_scroll_);
    ImGui::SameLine();
    if (ImGui::Checkbox("暂停显示", &pause_log_)) {
        rx_line_buf_.clear();
    }
    ImGui::SameLine(0.0f, 10.0f);
    ImGui::SetNextItemWidth(160.0f);
    if (ImGui::InputTextWithHint("##Filter", "过滤关键字...", filter_buf_, sizeof(filter_buf_))) {
        filter_cache_dirty_ = true;
    }
    ImGui::SameLine();
    if (ImGui::Button("清空")) {
        clear();
    }
    ImGui::SameLine();
    if (dropped_log_lines_ > 0) {
        ImGui::TextColored(ImVec4(0.98f, 0.75f, 0.14f, 1.0f),
                           "(%zu 条 · 已折叠 %zu 行)", entries_.size(), dropped_log_lines_);
    } else {
        ImGui::TextDisabled("(%zu 条)", entries_.size());
    }

    // Log area with horizontal scrollbar
    const float tx_bar_h = ImGui::GetFrameHeightWithSpacing() * 2.1f + 8.0f;
    if (ImGui::BeginChild("##TerminalScroll", ImVec2(0.0f, -tx_bar_h),
                          ImGuiChildFlags_Borders, ImGuiWindowFlags_HorizontalScrollbar)) {
        if (mono_font) {
            ImGui::PushFont(mono_font);
        }

        ensure_filter_cache();
        const bool has_filter = (filter_buf_[0] != '\0');
        const int row_count = has_filter ? static_cast<int>(filtered_seqs_.size())
                                         : static_cast<int>(entries_.size());

        ImGuiListClipper clipper;
        clipper.Begin(row_count);
        while (clipper.Step()) {
            for (int row = clipper.DisplayStart; row < clipper.DisplayEnd; ++row) {
                const size_t entry_idx = has_filter
                    ? static_cast<size_t>(filtered_seqs_[static_cast<size_t>(row)] - first_entry_seq_)
                    : static_cast<size_t>(row);
                TerminalEntry& e = entries_[entry_idx];

                const std::string* body_ptr = &e.text_line;
                if (hex_display_) {
                    ensure_hex_line(e);
                    body_ptr = &e.hex_line;
                }

                ImVec4 tag_col(0.55f, 0.65f, 0.78f, 1.0f);
                const char* tag = "[RX]";
                if (e.kind == TerminalEntry::Kind::Tx) {
                    tag = "[TX]";
                    tag_col = ImVec4(0.13f, 0.83f, 0.93f, 1.0f);
                } else if (e.kind == TerminalEntry::Kind::Info) {
                    tag = "[SYS]";
                    tag_col = ImVec4(0.98f, 0.75f, 0.14f, 1.0f);
                } else if (e.kind == TerminalEntry::Kind::Error) {
                    tag = "[ERR]";
                    tag_col = ImVec4(0.98f, 0.44f, 0.52f, 1.0f);
                }

                if (show_timestamp_) {
                    ImGui::TextDisabled("%s", e.time_str.c_str());
                    ImGui::SameLine(0.0f, 6.0f);
                }
                ImGui::TextColored(tag_col, "%s", tag);
                ImGui::SameLine(0.0f, 6.0f);
                ImGui::TextUnformatted(body_ptr->c_str());
            }
        }

        if (total_stored_bytes_ > kMaxTerminalBytes) {
            enforce_memory_budget();
        }

        if (auto_scroll_ && ImGui::GetScrollY() >= ImGui::GetScrollMaxY() - 24.0f) {
            ImGui::SetScrollHereY(1.0f);
        }

        if (mono_font) {
            ImGui::PopFont();
        }
    }
    ImGui::EndChild();

    // Bottom TX composer
    const float send_controls_w = 395.0f;
    const float input_w = std::max(140.0f, ImGui::GetContentRegionAvail().x - send_controls_w);
    if (mono_font) {
        ImGui::PushFont(mono_font);
    }
    ImGui::SetNextItemWidth(input_w);
    const bool enter_pressed = ImGui::InputText("##TxInput", tx_buf_, sizeof(tx_buf_),
                                                ImGuiInputTextFlags_EnterReturnsTrue);
    if (mono_font) {
        ImGui::PopFont();
    }

    if (enter_pressed) {
        emit_tx(send_callback);
    }

    ImGui::SameLine(0.0f, 6.0f);
    ImGui::Checkbox("HEX发", &tx_hex_mode_);
    ImGui::SameLine(0.0f, 6.0f);
    ImGui::BeginDisabled(tx_hex_mode_);
    const char* line_endings[] = {"\\r\\n", "\\n", "无"};
    ImGui::SetNextItemWidth(64.0f);
    ImGui::Combo("##LineEnd", &line_ending_idx_, line_endings, 3);
    ImGui::EndDisabled();

    ImGui::SameLine(0.0f, 6.0f);
    if (ImGui::Checkbox("定时", &timed_send_)) {
        last_timed_send_ = std::chrono::steady_clock::now();
    }
    ImGui::SameLine(0.0f, 4.0f);
    ImGui::SetNextItemWidth(58.0f);
    ImGui::InputInt("##TimedMs", &timed_interval_ms_, 0, 0);
    timed_interval_ms_ = std::clamp(timed_interval_ms_, 10, 60000);
    ImGui::SameLine(0.0f, 2.0f);
    ImGui::TextDisabled("ms");

    ImGui::SameLine(0.0f, 8.0f);
    if (ImGui::Button("发送", ImVec2(64.0f, 0.0f))) {
        emit_tx(send_callback);
    }

    if (!tx_error_.empty()) {
        ImGui::TextColored(ImVec4(0.98f, 0.44f, 0.52f, 1.0f), "%s", tx_error_.c_str());
    }

    ImGui::End();
}

} // namespace wavedock
