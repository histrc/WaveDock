#pragma once

#include "core/RxActivity.hpp"
#include "protocol/ProtocolParser.hpp"
#include "serial/SerialPort.hpp"

#include <cstdint>
#include <string>
#include <vector>

namespace wavedock {

struct TopBarMetrics {
    double rx_kbps = 0.0;
    double sample_hz = 0.0;
    float fps = 0.0f;
    RxActivityState rx_state = RxActivityState::Disconnected;
    double last_rx_age_sec = -1.0;
    uint64_t total_rx_bytes = 0;
    uint64_t raw_rx_bytes = 0;
    ProtocolType protocol = ProtocolType::FireWater;
    bool simulator_paused = false;
    uint64_t total_parsed_frames = 0;
    uint64_t dropped_bytes = 0;
    uint64_t comm_errors = 0;
};

struct TopBarState {
    std::vector<SerialPortInfo> ports;
    int selected_port_idx = -1;

    int baud_combo_idx = 1; // 115200
    int custom_baud = 115200;
    int data_bits_idx = 3;  // 8
    int parity_idx = 0;     // None
    int stop_bits_idx = 0;  // 1
    bool dtr = true;
    bool rts = false;

    ProtocolType protocol = ProtocolType::FireWater;
    int sim_rate_idx = 2; // 1000 Hz
};

struct TopBarActions {
    bool refresh_ports = false;
    bool toggle_connect = false;
    bool toggle_simulator = false;
    bool protocol_changed = false;
    bool sim_rate_changed = false;
    bool dtr_changed = false;
    bool rts_changed = false;
    bool toggle_theme = false;
    bool reset_layout = false;
};

class TopBar {
public:
    static float bar_height(float dpi_scale) noexcept;

    TopBarState& state() { return state_; }
    const TopBarState& state() const { return state_; }

    void refresh_port_list();
    SerialConfig build_serial_config() const;
    int selected_sim_rate_hz() const;

    TopBarActions render(bool serial_connected,
                         bool simulator_active,
                         const TopBarMetrics& metrics,
                         float dpi_scale,
                         bool dark_mode,
                         const std::string& status_msg);

private:
    TopBarState state_;
};

} // namespace wavedock
