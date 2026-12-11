#pragma once

#include "core/RateMeter.hpp"
#include "core/SerialTimestampAssigner.hpp"
#include "core/SignalSimulator.hpp"
#include "core/TimeSeriesStore.hpp"
#include "protocol/ProtocolParser.hpp"
#include "serial/SerialPort.hpp"
#include "ui/ChannelPanel.hpp"
#include "ui/ControlPanel.hpp"
#include "ui/PlotPanel.hpp"
#include "ui/TerminalPanel.hpp"
#include "ui/Theme.hpp"
#include "ui/TopBar.hpp"

#include <windows.h>

#include <chrono>
#include <cstdint>
#include <span>
#include <string>
#include <vector>

namespace wavedock {

class App {
public:
    App(HWND hwnd, float dpi_scale, ThemeFonts fonts);

    void tick();
    void render();

    bool dark_mode() const noexcept { return dark_mode_; }
    void on_dpi_changed(float dpi_scale, ThemeFonts fonts);

    void enable_smoke_test_mode();
    void step_smoke_test_frame(int frame_idx);

private:
    enum class CaptureSource { None, Serial, Simulator };

    void build_default_dock_layout(unsigned int dockspace_id, float width, float height);
    void send_bytes(std::span<const uint8_t> bytes);
    void refresh_metrics_display();
    void reset_metrics();
    TopBarMetrics build_topbar_metrics() const;
    void begin_discontinuity(bool reset_parser, bool discard_first_line = false);
    void reset_capture_session(bool discard_first_text_line = false);
    void ingest_parsed_frame(double timestamp_sec, const ParsedFrame& frame);

    HWND hwnd_ = nullptr;
    float dpi_scale_ = 1.0f;
    ThemeFonts fonts_;
    bool dark_mode_ = true;
    bool needs_layout_reset_ = false;

    SerialPort serial_;
    uint64_t active_serial_session_ = 0;
    bool serial_was_open_ = false;
    SignalSimulator simulator_;
    bool simulator_active_ = false;
    CaptureSource last_capture_source_ = CaptureSource::None;
    std::string last_serial_port_;

    ProtocolParser parser_;
    bool has_protocol_cutoff_ = false;
    std::chrono::steady_clock::time_point protocol_cutoff_time_{};
    TimeSeriesStore store_{500000};

    TopBar top_bar_;
    PlotPanel plot_panel_;
    ChannelPanel channel_panel_;
    TerminalPanel terminal_panel_;
    ControlPanel control_panel_;

    std::vector<SerialEvent> serial_events_;
    std::vector<ParsedFrame> batch_frames_;
    std::string status_msg_;

    bool capture_started_ = false;
    std::chrono::steady_clock::time_point capture_start_{};
    double last_sample_time_sec_ = 0.0;
    SerialTimestampAssigner serial_ts_assigner_;

    bool has_sim_anchor_ = false;
    uint64_t sim_anchor_sample_ = 0;
    double sim_time_base_ = 0.0;

    bool was_paused_ = false;
    bool pending_gap_break_ = false;
    bool in_tick_ = false;

    RateMeter rx_byte_rate_meter_;
    RateMeter frame_rate_meter_;
    std::chrono::steady_clock::time_point metric_display_time_{};
    bool metric_primed_ = false;
    double rx_kbps_ = 0.0;
    double sample_hz_ = 0.0;

    bool has_valid_rx_byte_ = false;
    std::chrono::steady_clock::time_point last_valid_rx_byte_time_{};
    bool has_raw_rx_byte_ = false;
    std::chrono::steady_clock::time_point last_raw_rx_byte_time_{};
    bool has_rx_frame_ = false;
    std::chrono::steady_clock::time_point last_rx_frame_time_{};
    uint64_t sim_rx_bytes_total_ = 0;
    uint64_t total_parsed_frames_ = 0;
};

} // namespace wavedock
