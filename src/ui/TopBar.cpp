#include "ui/TopBar.hpp"

#include "imgui.h"

#include <algorithm>
#include <array>
#include <cstdio>

namespace wavedock {

namespace {

constexpr std::array<int, 9> kBaudPresets = {
    9600, 115200, 230400, 460800, 921600, 1000000, 2000000, 3000000, 0
};
constexpr std::array<const char*, 9> kBaudLabels = {
    "9600", "115200", "230400", "460800", "921600", "1000000", "2000000", "3000000", "自定义..."
};
constexpr int kCustomBaudIdx = static_cast<int>(kBaudPresets.size()) - 1;

constexpr std::array<int, 4> kSimRates = {100, 500, 1000, 5000};
constexpr std::array<const char*, 4> kSimRateLabels = {"100Hz", "500Hz", "1kHz", "5kHz"};

std::string format_bytes_human(uint64_t bytes) {
    char buf[48];
    if (bytes < 1024ULL) {
        std::snprintf(buf, sizeof(buf), "%llu B", static_cast<unsigned long long>(bytes));
    } else if (bytes < 1024ULL * 1024ULL) {
        std::snprintf(buf, sizeof(buf), "%.1f KB", static_cast<double>(bytes) / 1024.0);
    } else if (bytes < 1024ULL * 1024ULL * 1024ULL) {
        std::snprintf(buf, sizeof(buf), "%.2f MB", static_cast<double>(bytes) / (1024.0 * 1024.0));
    } else {
        std::snprintf(buf, sizeof(buf), "%.2f GB", static_cast<double>(bytes) / (1024.0 * 1024.0 * 1024.0));
    }
    return buf;
}

} // namespace

float TopBar::bar_height(float dpi_scale) noexcept {
    const float scale = std::clamp(dpi_scale, 1.0f, 3.0f);
    return ImGui::GetFrameHeight() + 18.0f * scale;
}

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

    if (state_.baud_combo_idx >= 0 && state_.baud_combo_idx < kCustomBaudIdx) {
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
                             const TopBarMetrics& metrics,
                             float dpi_scale,
                             bool dark_mode,
                             const std::string& status_msg) {
    TopBarActions actions;

    const float scale = std::clamp(dpi_scale, 1.0f, 3.0f);
    const ImGuiViewport* vp = ImGui::GetMainViewport();
    const float h = bar_height(scale);

    ImGui::SetNextWindowPos(vp->WorkPos);
    ImGui::SetNextWindowSize(ImVec2(vp->WorkSize.x, h));
    ImGui::SetNextWindowViewport(vp->ID);

    ImGuiWindowFlags flags =
        ImGuiWindowFlags_NoDocking |
        ImGuiWindowFlags_NoTitleBar |
        ImGuiWindowFlags_NoCollapse |
        ImGuiWindowFlags_NoResize |
        ImGuiWindowFlags_NoMove |
        ImGuiWindowFlags_NoScrollbar |
        ImGuiWindowFlags_NoSavedSettings;

    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(12.0f * scale, 8.0f * scale));
    ImGui::PushStyleVar(ImGuiStyleVar_WindowRounding, 0.0f);
    ImGui::PushStyleVar(ImGuiStyleVar_WindowBorderSize, 1.0f);

    if (ImGui::Begin("##WaveDockTopBar", nullptr, flags)) {
        // Port selector
        ImGui::BeginDisabled(serial_connected);
        ImGui::SetNextItemWidth(190.0f * scale);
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
        ImGui::SameLine(0.0f, 4.0f * scale);
        if (ImGui::Button("刷新")) {
            actions.refresh_ports = true;
        }

        // Baud selector
        ImGui::SameLine(0.0f, 8.0f * scale);
        ImGui::SetNextItemWidth(100.0f * scale);
        ImGui::Combo("##BaudCombo", &state_.baud_combo_idx, kBaudLabels.data(),
                     static_cast<int>(kBaudLabels.size()));
        if (state_.baud_combo_idx == kCustomBaudIdx) {
            ImGui::SameLine(0.0f, 4.0f * scale);
            ImGui::SetNextItemWidth(80.0f * scale);
            ImGui::InputInt("##CustomBaud", &state_.custom_baud, 0, 0);
            state_.custom_baud = std::clamp(state_.custom_baud, 300, 12000000);
        }
        ImGui::EndDisabled();

        // Serial params popup (8N1 / DTR / RTS)
        ImGui::SameLine(0.0f, 6.0f * scale);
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
            ImGui::SetNextItemWidth(120.0f * scale);
            ImGui::Combo("数据位", &state_.data_bits_idx, data_items, 4);
            ImGui::SetNextItemWidth(120.0f * scale);
            ImGui::Combo("校验位", &state_.parity_idx, parity_items, 5);
            ImGui::SetNextItemWidth(120.0f * scale);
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
        ImGui::SameLine(0.0f, 8.0f * scale);
        const ImVec4 conn_col = serial_connected
            ? ImVec4(0.86f, 0.24f, 0.24f, 1.0f)
            : ImVec4(0.15f, 0.52f, 0.92f, 1.0f);
        const ImVec4 conn_hover = serial_connected
            ? ImVec4(0.94f, 0.32f, 0.32f, 1.0f)
            : ImVec4(0.24f, 0.60f, 0.98f, 1.0f);
        ImGui::PushStyleColor(ImGuiCol_Button, conn_col);
        ImGui::PushStyleColor(ImGuiCol_ButtonHovered, conn_hover);
        ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(1.0f, 1.0f, 1.0f, 1.0f));
        if (ImGui::Button(serial_connected ? "断开串口" : "连接串口", ImVec2(88.0f * scale, 0.0f))) {
            actions.toggle_connect = true;
        }
        ImGui::PopStyleColor(3);

        // Protocol selector
        ImGui::SameLine(0.0f, 10.0f * scale);
        ImGui::SetNextItemWidth(150.0f * scale);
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
        ImGui::SameLine(0.0f, 10.0f * scale);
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
        ImGui::SameLine(0.0f, 4.0f * scale);
        ImGui::SetNextItemWidth(74.0f * scale);
        if (ImGui::Combo("##SimRate", &state_.sim_rate_idx, kSimRateLabels.data(),
                         static_cast<int>(kSimRateLabels.size()))) {
            actions.sim_rate_changed = true;
        }

        const float left_controls_end_x = ImGui::GetItemRectMax().x - ImGui::GetWindowPos().x;

        // Right-aligned live RX badge + metrics + theme + layout reset
        const char* badge_text = "未连接";
        ImVec4 led_col(0.50f, 0.54f, 0.60f, 0.85f);
        switch (metrics.rx_state) {
        case RxActivityState::ReceivingFrames:
            badge_text = "接收中";
            led_col = ImVec4(0.18f, 0.85f, 0.56f, 1.0f);
            break;
        case RxActivityState::ReceivingBytesOnly:
            badge_text = "收字节";
            led_col = ImVec4(0.22f, 0.74f, 0.97f, 1.0f);
            break;
        case RxActivityState::ReceivingErrorBytes:
            badge_text = "收误码";
            led_col = ImVec4(0.98f, 0.42f, 0.34f, 1.0f);
            break;
        case RxActivityState::NoData:
            badge_text = "无数据";
            led_col = ImVec4(0.96f, 0.68f, 0.16f, 1.0f);
            break;
        case RxActivityState::Disconnected:
            badge_text = "未连接";
            led_col = ImVec4(0.50f, 0.54f, 0.60f, 0.85f);
            break;
        }

        char hz_buf[32];
        if (metrics.sample_hz >= 0.05 && metrics.sample_hz < 99.95) {
            std::snprintf(hz_buf, sizeof(hz_buf), "%.1f Hz", metrics.sample_hz);
        } else {
            std::snprintf(hz_buf, sizeof(hz_buf), "%.0f Hz", metrics.sample_hz);
        }

        char metrics_buf[96];
        std::snprintf(metrics_buf, sizeof(metrics_buf), "RX %.1f KB/s | %s | %.0f FPS",
                      metrics.rx_kbps, hz_buf, metrics.fps);

        const ImGuiStyle& st = ImGui::GetStyle();
        const float frame_h = ImGui::GetFrameHeight();
        const ImVec2 badge_txt_sz = ImGui::CalcTextSize(badge_text);
        const float led_r = 3.8f * scale;
        const float badge_pad_x = 8.0f * scale;
        const float badge_w = badge_pad_x * 2.0f + led_r * 2.0f + 5.0f * scale + badge_txt_sz.x;
        const float badge_gap = 8.0f * scale;

        const char* theme_lbl = dark_mode ? "浅色" : "深色";
        const char* reset_lbl = "重置布局";
        const float theme_btn_w = ImGui::CalcTextSize(theme_lbl).x + st.FramePadding.x * 2.0f;
        const float reset_btn_w = ImGui::CalcTextSize(reset_lbl).x + st.FramePadding.x * 2.0f;
        const float metrics_w = ImGui::CalcTextSize(metrics_buf).x;

        const float right_cluster_w =
            badge_w + badge_gap + metrics_w + 10.0f * scale + theme_btn_w + 6.0f * scale + reset_btn_w;
        const float target_x = ImGui::GetWindowWidth() - right_cluster_w - st.WindowPadding.x;
        float cur_row_end_x = left_controls_end_x;
        if (!status_msg.empty() && target_x - left_controls_end_x > 48.0f * scale) {
            const float width = target_x - left_controls_end_x - 20.0f * scale;
            ImGui::SameLine(0.0f, 10.0f * scale);
            const ImVec2 pos = ImGui::GetCursorScreenPos();
            ImGui::InvisibleButton("##TopBarStatus", ImVec2(width, frame_h));
            ImDrawList* dl = ImGui::GetWindowDrawList();
            dl->PushClipRect(pos, ImVec2(pos.x + width, pos.y + frame_h), true);
            dl->AddText(ImVec2(pos.x, pos.y + st.FramePadding.y),
                        ImGui::GetColorU32(ImVec4(0.98f, 0.55f, 0.25f, 1.0f)), status_msg.c_str());
            dl->PopClipRect();
            if (ImGui::IsItemHovered()) {
                ImGui::SetTooltip("%s", status_msg.c_str());
            }
            cur_row_end_x = ImGui::GetItemRectMax().x - ImGui::GetWindowPos().x;
        }
        if (target_x > cur_row_end_x + 8.0f * scale) {
            ImGui::SameLine(target_x);
        } else {
            ImGui::SameLine(0.0f, 12.0f * scale);
        }

        // Pill badge
        const ImVec2 badge_pos = ImGui::GetCursorScreenPos();
        const ImVec2 badge_sz(badge_w, frame_h);
        ImGui::InvisibleButton("##RxStatusBadge", badge_sz);
        const bool badge_hovered = ImGui::IsItemHovered();
        {
            ImDrawList* dl = ImGui::GetWindowDrawList();
            const ImVec2 p1(badge_pos.x + badge_sz.x, badge_pos.y + badge_sz.y);
            const ImU32 bg_col = ImGui::ColorConvertFloat4ToU32(
                ImVec4(led_col.x, led_col.y, led_col.z, badge_hovered ? 0.22f : 0.14f));
            const ImU32 border_col = ImGui::ColorConvertFloat4ToU32(
                ImVec4(led_col.x, led_col.y, led_col.z, 0.55f));
            const ImU32 dot_col = ImGui::ColorConvertFloat4ToU32(led_col);
            const ImU32 txt_col = ImGui::GetColorU32(ImGuiCol_Text);

            const float rounding = badge_sz.y * 0.5f;
            dl->AddRectFilled(badge_pos, p1, bg_col, rounding);
            dl->AddRect(badge_pos, p1, border_col, rounding, 0, 1.0f);
            dl->AddCircleFilled(
                ImVec2(badge_pos.x + badge_pad_x + led_r, badge_pos.y + badge_sz.y * 0.5f),
                led_r, dot_col);
            dl->AddText(
                ImVec2(badge_pos.x + badge_pad_x + led_r * 2.0f + 5.0f * scale,
                       badge_pos.y + (badge_sz.y - badge_txt_sz.y) * 0.5f),
                txt_col, badge_text);
        }
        if (badge_hovered) {
            const char* detail = "当前未连接串口或信号模拟器";
            switch (metrics.rx_state) {
            case RxActivityState::ReceivingFrames:
                detail = "最近 1.5 s 内已解析出有效波形帧";
                break;
            case RxActivityState::ReceivingBytesOnly:
                detail = metrics.protocol == ProtocolType::RawText
                    ? "当前为 RawText 纯文本模式，正在接收原始字节（不解析波形通道）"
                    : "正在接收字节，近期未解析出有效帧（请检查协议、波特率或帧尾）";
                break;
            case RxActivityState::ReceivingErrorBytes:
                detail = "检测到串口有字节到达，但近期批次均因底层通信错误或队列溢出被丢弃"
                         "（请检查波特率、校验位或接线）";
                break;
            case RxActivityState::NoData:
                detail = simulator_active
                    ? (metrics.simulator_paused ? "模拟信号已暂停" : "模拟信号等待生成")
                    : "串口已打开但最近 1.5 s 未检测到传入数据";
                break;
            case RxActivityState::Disconnected:
                break;
            }

            std::string tip = detail;
            if (metrics.last_rx_age_sec >= 0.0) {
                char age_buf[48];
                if (metrics.last_rx_age_sec < 0.1) {
                    std::snprintf(age_buf, sizeof(age_buf), "< 0.1 s 前");
                } else {
                    std::snprintf(age_buf, sizeof(age_buf), "%.1f s 前", metrics.last_rx_age_sec);
                }
                tip += std::string("\n最近收到字节: ") + age_buf;
            } else if (serial_connected || simulator_active) {
                tip += "\n最近收到字节: 尚无记录";
            }
            if (serial_connected || simulator_active || metrics.total_rx_bytes > 0) {
                tip += "\n有效入队字节: " + format_bytes_human(metrics.total_rx_bytes);
                if (metrics.raw_rx_bytes != metrics.total_rx_bytes) {
                    tip += "\n物理原始字节: " + format_bytes_human(metrics.raw_rx_bytes);
                }
                tip += "\n丢弃字节: " + format_bytes_human(metrics.dropped_bytes);
                tip += "\n底层通信错误次数: " + std::to_string(metrics.comm_errors);
                tip += "\n累计有效帧: " + std::to_string(metrics.total_parsed_frames);
            }
            ImGui::SetTooltip("%s", tip.c_str());
        }

        ImGui::SameLine(0.0f, badge_gap);
        ImGui::TextDisabled("%s", metrics_buf);
        if (ImGui::IsItemHovered()) {
            ImGui::SetTooltip(
                "实时接收吞吐量 | 有效解析帧率 (自适应窗口估算，低频自动保持) | 界面帧率\n"
                "测量波形信号频率请开启「游标 A/B」查看底部 Freq");
        }
        ImGui::SameLine(0.0f, 10.0f * scale);
        if (ImGui::Button(theme_lbl)) {
            actions.toggle_theme = true;
        }
        ImGui::SameLine(0.0f, 6.0f * scale);
        if (ImGui::Button(reset_lbl)) {
            actions.reset_layout = true;
        }
    }
    ImGui::End();
    ImGui::PopStyleVar(3);

    return actions;
}

} // namespace wavedock
