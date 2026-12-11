#include "ui/ControlPanel.hpp"

#include "core/FormatTemplate.hpp"
#include "imgui.h"

#include <algorithm>
#include <cctype>
#include <cstdio>

namespace wavedock {

namespace {

std::string unescape_escapes(const std::string& src) {
    std::string out;
    out.reserve(src.size());
    for (size_t i = 0; i < src.size(); ++i) {
        if (src[i] == '\\' && i + 1 < src.size()) {
            char next = src[i + 1];
            if (next == 'n') {
                out.push_back('\n');
                ++i;
                continue;
            }
            if (next == 'r') {
                out.push_back('\r');
                ++i;
                continue;
            }
            if (next == 't') {
                out.push_back('\t');
                ++i;
                continue;
            }
            if (next == '\\') {
                out.push_back('\\');
                ++i;
                continue;
            }
        }
        out.push_back(src[i]);
    }
    return out;
}

bool decode_hex_payload(const std::string& hex, std::vector<uint8_t>& out) {
    out.clear();
    std::string cleaned;
    for (char ch : hex) {
        if (!std::isspace(static_cast<unsigned char>(ch))) {
            cleaned.push_back(ch);
        }
    }
    if (cleaned.empty() || cleaned.size() % 2 != 0) {
        return false;
    }
    auto val = [](char c) -> int {
        if (c >= '0' && c <= '9') return c - '0';
        if (c >= 'a' && c <= 'f') return c - 'a' + 10;
        if (c >= 'A' && c <= 'F') return c - 'A' + 10;
        return -1;
    };
    for (size_t i = 0; i < cleaned.size(); i += 2) {
        int hi = val(cleaned[i]);
        int lo = val(cleaned[i + 1]);
        if (hi < 0 || lo < 0) {
            out.clear();
            return false;
        }
        out.push_back(static_cast<uint8_t>((hi << 4) | lo));
    }
    return true;
}

void edit_std_string(const char* label, std::string& s, size_t max_len = 128) {
    std::vector<char> buf(max_len, '\0');
    std::snprintf(buf.data(), buf.size(), "%s", s.c_str());
    if (ImGui::InputText(label, buf.data(), buf.size())) {
        s = buf.data();
    }
}

} // namespace

ControlPanel::ControlPanel() {
    sliders_ = {
        {"Kp (比例)", 0.0f, 50.0f, 2.500f, "kp=%.3f\\n", false},
        {"Ki (积分)", 0.0f, 20.0f, 0.150f, "ki=%.3f\\n", false},
        {"Kd (微分)", 0.0f, 10.0f, 0.040f, "kd=%.3f\\n", false},
    };
    buttons_ = {
        {"Start", "CMD:START", false, true},
        {"Stop",  "CMD:STOP",  false, true},
        {"Reset", "CMD:RESET", false, true},
    };
}

void ControlPanel::send_slider(const ParamSlider& slider,
                               const std::function<void(std::span<const uint8_t>)>& send_callback) {
    if (!send_callback) {
        return;
    }
    std::string formatted;
    std::string err;
    if (!format_param_template(slider.format, static_cast<double>(slider.value), formatted, err)) {
        last_status_ = "滑块格式错误 (" + slider.name + "): " + err;
        return;
    }
    last_status_.clear();
    if (!formatted.empty()) {
        std::vector<uint8_t> bytes(formatted.begin(), formatted.end());
        send_callback(bytes);
    }
}

void ControlPanel::send_button(const CmdButton& btn,
                               const std::function<void(std::span<const uint8_t>)>& send_callback) {
    if (!send_callback) {
        return;
    }
    if (btn.is_hex) {
        std::vector<uint8_t> bytes;
        if (!decode_hex_payload(btn.payload, bytes)) {
            last_status_ = "按钮 HEX 格式错误: " + btn.label;
            return;
        }
        last_status_.clear();
        send_callback(bytes);
    } else {
        std::string s = unescape_escapes(btn.payload);
        if (btn.append_crlf) {
            s += "\r\n";
        }
        std::vector<uint8_t> bytes(s.begin(), s.end());
        last_status_.clear();
        send_callback(bytes);
    }
}

void ControlPanel::render(ImFont* mono_font,
                          const std::function<void(std::span<const uint8_t>)>& send_callback) {
    if (!ImGui::Begin("快捷调参")) {
        ImGui::End();
        return;
    }

    if (ImGui::Button("+ 添加滑块")) {
        sliders_.push_back({"Param", 0.0f, 100.0f, 10.0f, "param=%.2f\\n", false});
    }
    ImGui::SameLine(0.0f, 6.0f);
    if (ImGui::Button("+ 添加按钮")) {
        buttons_.push_back({"Ping", "PING", false, true});
    }
    ImGui::SameLine(0.0f, 12.0f);
    ImGui::Checkbox("编辑模式", &edit_mode_);
    if (!last_status_.empty()) {
        ImGui::SameLine(0.0f, 12.0f);
        ImGui::TextColored(ImVec4(0.98f, 0.44f, 0.52f, 1.0f), "%s", last_status_.c_str());
    }

    ImGui::Separator();

    const float half_w = ImGui::GetContentRegionAvail().x * 0.58f;

    // Left: Parameter Sliders
    if (ImGui::BeginChild("##SlidersCol", ImVec2(half_w, 0.0f), ImGuiChildFlags_Borders)) {
        ImGui::TextDisabled("参数滑块 (类似 VOFA+ PID 调参)");
        ImGui::Spacing();

        int delete_idx = -1;
        for (size_t i = 0; i < sliders_.size(); ++i) {
            ParamSlider& s = sliders_[i];
            ImGui::PushID(static_cast<int>(i));

            if (!edit_mode_) {
                ImGui::AlignTextToFramePadding();
                ImGui::Text("%s", s.name.c_str());
                ImGui::SameLine(115.0f);
                if (mono_font) {
                    ImGui::PushFont(mono_font);
                }
                ImGui::SetNextItemWidth(std::max(100.0f, ImGui::GetContentRegionAvail().x - 64.0f));
                const bool changed = ImGui::SliderFloat("##val", &s.value, s.min_val, s.max_val, "%.3f");
                if (mono_font) {
                    ImGui::PopFont();
                }
                const bool should_send = s.send_on_drag ? changed : ImGui::IsItemDeactivatedAfterEdit();
                if (should_send) {
                    send_slider(s, send_callback);
                }
                ImGui::SameLine(0.0f, 6.0f);
                if (ImGui::Button("发送")) {
                    send_slider(s, send_callback);
                }
            } else {
                ImGui::SetNextItemWidth(100.0f);
                edit_std_string("名称", s.name, 64);
                ImGui::SameLine();
                ImGui::SetNextItemWidth(70.0f);
                ImGui::InputFloat("Min", &s.min_val);
                ImGui::SameLine();
                ImGui::SetNextItemWidth(70.0f);
                ImGui::InputFloat("Max", &s.max_val);
                ImGui::SetNextItemWidth(160.0f);
                edit_std_string("格式", s.format, 96);
                ImGui::SameLine();
                ImGui::Checkbox("拖动即发", &s.send_on_drag);
                ImGui::SameLine();
                if (ImGui::Button("删除")) {
                    delete_idx = static_cast<int>(i);
                }
                ImGui::Separator();
            }

            ImGui::PopID();
        }
        if (delete_idx >= 0) {
            sliders_.erase(sliders_.begin() + delete_idx);
        }
    }
    ImGui::EndChild();

    ImGui::SameLine();

    // Right: Command Buttons
    if (ImGui::BeginChild("##ButtonsCol", ImVec2(0.0f, 0.0f), ImGuiChildFlags_Borders)) {
        ImGui::TextDisabled("快捷指令按钮");
        ImGui::Spacing();

        int delete_idx = -1;
        for (size_t i = 0; i < buttons_.size(); ++i) {
            CmdButton& b = buttons_[i];
            ImGui::PushID(static_cast<int>(i));

            if (!edit_mode_) {
                if (i > 0 && (i % 3 != 0)) {
                    ImGui::SameLine(0.0f, 8.0f);
                }
                if (ImGui::Button(b.label.c_str(), ImVec2(96.0f, 34.0f))) {
                    send_button(b, send_callback);
                }
                if (ImGui::IsItemHovered()) {
                    ImGui::SetTooltip("%s: %s", b.is_hex ? "HEX" : "ASCII", b.payload.c_str());
                }
            } else {
                ImGui::SetNextItemWidth(90.0f);
                edit_std_string("标签", b.label, 48);
                ImGui::SameLine();
                ImGui::SetNextItemWidth(140.0f);
                edit_std_string("内容", b.payload, 128);
                ImGui::SameLine();
                ImGui::Checkbox("HEX", &b.is_hex);
                ImGui::SameLine();
                ImGui::Checkbox("CRLF", &b.append_crlf);
                ImGui::SameLine();
                if (ImGui::Button("删除")) {
                    delete_idx = static_cast<int>(i);
                }
            }

            ImGui::PopID();
        }
        if (delete_idx >= 0) {
            buttons_.erase(buttons_.begin() + delete_idx);
        }
    }
    ImGui::EndChild();

    ImGui::End();
}

} // namespace wavedock
