#pragma once

#include "protocol/ProtocolParser.hpp"
#include "serial/SerialPort.hpp"

#include <string>
#include <vector>

namespace wavedock {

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
    TopBarState& state() { return state_; }
    const TopBarState& state() const { return state_; }

    void refresh_port_list();
    SerialConfig build_serial_config() const;
    int selected_sim_rate_hz() const;

    TopBarActions render(bool serial_connected,
                         bool simulator_active,
                         double rx_kbps,
                         double sample_hz,
                         float fps,
                         bool dark_mode,
                         const std::string& status_msg);

private:
    TopBarState state_;
};

} // namespace wavedock
