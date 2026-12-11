#pragma once

#include <chrono>
#include <cstdint>
#include <deque>
#include <functional>
#include <span>
#include <string>
#include <vector>

struct ImFont;

namespace wavedock {

struct TerminalEntry {
    enum class Kind { Rx, Tx, Info, Error };
    Kind kind = Kind::Rx;
    std::string time_str;
    std::vector<uint8_t> raw_bytes;
    std::string text_line;
    std::string hex_line;
};

class TerminalPanel {
public:
    void append_rx(std::span<const uint8_t> bytes);
    void append_tx(std::span<const uint8_t> bytes);
    void append_system(const std::string& msg, bool is_error = false);
    void flush_pending_rx(bool discard_only = false);
    void tick_idle_flush();
    void clear();

    void tick_timed_send(bool session_active,
                         const std::function<void(std::span<const uint8_t>)>& send_callback);
    void stop_timed_send();

    void render(ImFont* mono_font,
                const std::function<void(std::span<const uint8_t>)>& send_callback);

private:
    void push_entry(TerminalEntry&& entry);
    void emit_tx(const std::function<void(std::span<const uint8_t>)>& send_callback);
    void ensure_hex_line(TerminalEntry& e);
    void ensure_filter_cache();
    void enforce_memory_budget();
    bool matches_filter(TerminalEntry& e);

    std::deque<TerminalEntry> entries_;
    std::vector<uint8_t> rx_line_buf_;
    std::chrono::steady_clock::time_point rx_buf_last_time_{};
    size_t total_stored_bytes_ = 0;
    size_t dropped_log_lines_ = 0;
    uint64_t next_entry_seq_ = 0;
    uint64_t first_entry_seq_ = 0;

    bool hex_display_ = false;
    bool show_timestamp_ = true;
    bool auto_scroll_ = true;
    bool pause_log_ = false;
    char filter_buf_[128]{};

    std::vector<uint64_t> filtered_seqs_;
    std::string cached_filter_str_;
    bool cached_filter_hex_ = false;
    bool filter_cache_dirty_ = true;

    char tx_buf_[1024] = "kp=1.200\n";
    bool tx_hex_mode_ = false;
    int line_ending_idx_ = 0; // 0=\r\n, 1=\n, 2=None
    bool timed_send_ = false;
    int timed_interval_ms_ = 200;
    std::chrono::steady_clock::time_point last_timed_send_{};
    std::string tx_error_;
};

} // namespace wavedock
