#include "ui/TopBar.hpp"

#include "imgui.h"

#include <algorithm>
#include <array>
#include <cstdio>

namespace wavedock {

namespace {

constexpr std::array<int, 8> kBaudPresets = {
    9600, 115200, 230400, 460800, 921600, 1000000, 2000000, 0
};
constexpr std::array<const char*, 8> kBaudLabels = {
    "9600", "115200", "230400", "460800", "921600", "1000000", "2000000", "自定义..."
};

constexpr std::array<int, 4> kSimRates = {100, 500, 1000, 5000};
constexpr std::array<const char*, 4> kSimRateLabels = {"100Hz", "500Hz", "1kHz", "5kHz"};

} // namespace

void TopBar::refresh_port_list() {
    std::string prev_port;
    if (state_.selected_port_idx >= 0 &&
        state_.selected_port_idx < static_cast<int>(state_.ports.size())) {
        prev_port = state_.ports[static_cast<size_t>(state_.selected_port_idx)].port_name;
    }

    state_.ports = enumerate_ports();
    state_.selected_port_idx = -1;
    if (!state_.ports.empty()) {
        state_.selected_port_idx = 0;
        if (!prev_port.empty()) {
            for (size_t i = 0; i < state_.ports.size(); ++i) {
                if (state_.ports[i].port_name == prev_port) {
                    state_.selected_port_idx = static_cast<int>(i);
                    break;
                }
            }
        }
    }
}

SerialConfig TopBar::build_serial_config() const {
    SerialConfig cfg;
    if (state_.selected_port_idx >= 0 &&
        state_.selected_port_idx < static_cast<int>(state_.ports.size())) {
        cfg.port = state_.ports[static_cast<size_t>(state_.selected_port_idx)].port_name;
    }

    if (state_.baud_combo_idx >= 0 && state_.baud_combo_idx < 7) {
        cfg.baud_rate = static_cast<uint32_t>(kBaudPresets[static_cast<size_t>(state_.baud_combo_idx)]);
    } else {
        cfg.baud_rate = static_cast<uint32_t>(std::max(300, state_.custom_baud));
    }

    constexpr uint8_t kDataBits[] = {5, 6, 7, 8};
    cfg.data_bits = kDataBits[std::clamp(state_.data_bits_idx, 0, 3)];
    cfg.parity = static_cast<uint8_t>(std::clamp(state_.parity_idx, 0, 4));
    cfg.stop_bits = static_cast<uint8_t>(std::clamp(state_.stop_bits_idx, 0, 2));
    cfg.dtr = state_.dtr;
    cfg.rts = state_.rts;
    return cfg;
}

int TopBar::selected_sim_rate_hz() const {
    return kSimRates[static_cast<size_t>(std::clamp(state_.sim_rate_idx, 0, 3))];
}

TopBarActions TopBar::render(bool serial_connected,
                             bool simulator_active,
                             double rx_kbps,
                             double sample_hz,
                             float fps,
                             bool dark_mode,
                             const std::string& status_msg) {
    TopBarActions actions;

    const ImGuiViewport* vp = ImGui::GetMainViewport();
    const float bar_height = ImGui::GetFrameHeight() + 18.0f;

    ImGui::SetNextWindowPos(vp->WorkPos);
    ImGui::SetNextWindowSize(ImVec2(vp->WorkSize.x, bar_height));
    ImGui::SetNextWindowViewport(vp->ID);

    ImGuiWindowFlags flags =
        ImGuiWindowFlags_NoDocking |
        ImGuiWindowFlags_NoTitleBar |
        ImGuiWindowFlags_NoCollapse |
        ImGuiWindowFlags_NoResize |
        ImGuiWindowFlags_NoMove |
        ImGuiWindowFlags_NoScrollbar |
        ImGuiWindowFlags_NoSavedSettings;

    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(12.0f, 8.0f));
    ImGui::PushStyleVar(ImGuiStyleVar_WindowRounding, 0.0f);
    ImGui::PushStyleVar(ImGuiStyleVar_WindowBorderSize, 1.0f);

    if (ImGui::Begin("##WaveDockTopBar", nullptr, flags)) {
        // Port selector
        ImGui::BeginDisabled(serial_connected);
        ImGui::SetNextItemWidth(190.0f);
        const char* port_preview = "无可用串口";
        if (state_.selected_port_idx >= 0 &&
            state_.selected_port_idx < static_cast<int>(state_.ports.size())) {
            port_preview = state_.ports[static_cast<size_t>(state_.selected_port_idx)].friendly_name.c_str();
        }
        if (ImGui::BeginCombo("##PortCombo", port_preview)) {
            for (size_t i = 0; i < state_.ports.size(); ++i) {
                const bool selected = (static_cast<int>(i) == state_.selected_port_idx);
                if (ImGui::Selectable(state_.ports[i].friendly_name.c_str(), selected)) {
                    state_.selected_port_idx = static_cast<int>(i);
                }
                if (selected) {
                    ImGui::SetItemDefaultFocus();
                }
            }
            ImGui::EndCombo();
        }
        ImGui::SameLine(0.0f, 4.0f);
        if (ImGui::Button("刷新")) {
            actions.refresh_ports = true;
        }

        // Baud selector
        ImGui::SameLine(0.0f, 8.0f);
        ImGui::SetNextItemWidth(100.0f);
        ImGui::Combo("##BaudCombo", &state_.baud_combo_idx, kBaudLabels.data(),
                     static_cast<int>(kBaudLabels.size()));
        if (state_.baud_combo_idx == 7) {
            ImGui::SameLine(0.0f, 4.0f);
            ImGui::SetNextItemWidth(80.0f);
            ImGui::InputInt("##CustomBaud", &state_.custom_baud, 0, 0);
            state_.custom_baud = std::clamp(state_.custom_baud, 300, 12000000);
        }
        ImGui::EndDisabled();

        // Serial params popup (8N1 / DTR / RTS)
        ImGui::SameLine(0.0f, 6.0f);
        constexpr const char* kParityShort[] = {"N", "O", "E", "M", "S"};
        constexpr const char* kStopShort[] = {"1", "1.5", "2"};
        constexpr int kDataNums[] = {5, 6, 7, 8};
        char param_label[32];
        std::snprintf(param_label, sizeof(param_label), "%d%s%s##SerialParamsBtn",
                      kDataNums[std::clamp(state_.data_bits_idx, 0, 3)],
                      kParityShort[std::clamp(state_.parity_idx, 0, 4)],
                      kStopShort[std::clamp(state_.stop_bits_idx, 0, 2)]);
        if (ImGui::Button(param_label)) {
            ImGui::OpenPopup("##SerialParamsPopup");
        }
        if (ImGui::IsItemHovered()) {
            ImGui::SetTooltip("串口数据位 / 校验位 / 停止位 / DTR & RTS");
        }
        if (ImGui::BeginPopup("##SerialParamsPopup")) {
            ImGui::BeginDisabled(serial_connected);
            const char* data_items[] = {"5", "6", "7", "8"};
            const char* parity_items[] = {"None (无)", "Odd (奇)", "Even (偶)", "Mark", "Space"};
            const char* stop_items[] = {"1", "1.5", "2"};
            ImGui::SetNextItemWidth(120.0f);
            ImGui::Combo("数据位", &state_.data_bits_idx, data_items, 4);
            ImGui::SetNextItemWidth(120.0f);
            ImGui::Combo("校验位", &state_.parity_idx, parity_items, 5);
            ImGui::SetNextItemWidth(120.0f);
            ImGui::Combo("停止位", &state_.stop_bits_idx, stop_items, 3);
            ImGui::EndDisabled();
            ImGui::Separator();
            if (ImGui::Checkbox("DTR", &state_.dtr)) {
                actions.dtr_changed = true;
            }
            ImGui::SameLine();
            if (ImGui::Checkbox("RTS", &state_.rts)) {
                actions.rts_changed = true;
            }
            ImGui::EndPopup();
        }

        // Connect / Disconnect button
        ImGui::SameLine(0.0f, 8.0f);
        const ImVec4 conn_col = serial_connected
            ? ImVec4(0.86f, 0.24f, 0.24f, 1.0f)
            : ImVec4(0.15f, 0.52f, 0.92f, 1.0f);
        const ImVec4 conn_hover = serial_connected
            ? ImVec4(0.94f, 0.32f, 0.32f, 1.0f)
            : ImVec4(0.24f, 0.60f, 0.98f, 1.0f);
        ImGui::PushStyleColor(ImGuiCol_Button, conn_col);
        ImGui::PushStyleColor(ImGuiCol_ButtonHovered, conn_hover);
        ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(1.0f, 1.0f, 1.0f, 1.0f));
        if (ImGui::Button(serial_connected ? "断开串口" : "连接串口", ImVec2(88.0f, 0.0f))) {
            actions.toggle_connect = true;
        }
        ImGui::PopStyleColor(3);

        // Protocol selector
        ImGui::SameLine(0.0f, 10.0f);
        ImGui::SetNextItemWidth(150.0f);
        int proto_idx = static_cast<int>(state_.protocol);
        const char* proto_items[] = {
            "FireWater (CSV)",
            "JustFloat (Float32)",
            "KeyValue (键值对)",
            "RawText (纯文本)"
        };
        if (ImGui::Combo("##ProtocolCombo", &proto_idx, proto_items, 4)) {
            state_.protocol = static_cast<ProtocolType>(proto_idx);
            actions.protocol_changed = true;
        }

        // Built-in Signal Simulator
        ImGui::SameLine(0.0f, 10.0f);
        if (simulator_active) {
            ImGui::PushStyleColor(ImGuiCol_Button, ImVec4(0.08f, 0.62f, 0.46f, 1.0f));
            ImGui::PushStyleColor(ImGuiCol_ButtonHovered, ImVec4(0.10f, 0.72f, 0.54f, 1.0f));
            ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(1.0f, 1.0f, 1.0f, 1.0f));
        }
        if (ImGui::Button(simulator_active ? "停止模拟" : "模拟信号")) {
            actions.toggle_simulator = true;
        }
        if (simulator_active) {
            ImGui::PopStyleColor(3);
        }
        ImGui::SameLine(0.0f, 4.0f);
        ImGui::SetNextItemWidth(74.0f);
        if (ImGui::Combo("##SimRate", &state_.sim_rate_idx, kSimRateLabels.data(),
                         static_cast<int>(kSimRateLabels.size()))) {
            actions.sim_rate_changed = true;
        }

        if (!status_msg.empty()) {
            ImGui::SameLine(0.0f, 10.0f);
            ImGui::TextColored(ImVec4(0.98f, 0.55f, 0.25f, 1.0f), "%s", status_msg.c_str());
        }

        // Right-aligned metrics + theme + layout reset
        char metrics_buf[96];
        std::snprintf(metrics_buf, sizeof(metrics_buf), "RX %.1f KB/s | %.0f Hz | %.0f FPS",
                      rx_kbps, sample_hz, fps);
        const float metrics_w = ImGui::CalcTextSize(metrics_buf).x;
        const float buttons_w = 156.0f;
        const float target_x = ImGui::GetWindowWidth() - metrics_w - buttons_w - 28.0f;
        if (target_x > ImGui::GetCursorPosX() + 8.0f) {
            ImGui::SameLine(target_x);
        } else {
            ImGui::SameLine(0.0f, 12.0f);
        }

        ImGui::TextDisabled("%s", metrics_buf);
        ImGui::SameLine(0.0f, 10.0f);
        if (ImGui::Button(dark_mode ? "浅色" : "深色")) {
            actions.toggle_theme = true;
        }
        ImGui::SameLine(0.0f, 6.0f);
        if (ImGui::Button("重置布局")) {
            actions.reset_layout = true;
        }
    }
    ImGui::End();
    ImGui::PopStyleVar(3);

    return actions;
}

} // namespace wavedock
