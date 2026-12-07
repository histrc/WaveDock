#pragma once

#include <cstdint>
#include <functional>
#include <span>
#include <string>
#include <vector>

struct ImFont;

namespace wavedock {

struct ParamSlider {
    std::string name;
    float min_val = 0.0f;
    float max_val = 10.0f;
    float value = 1.0f;
    std::string format = "kp=%.3f\\n";
    bool send_on_drag = false;
};

struct CmdButton {
    std::string label;
    std::string payload;
    bool is_hex = false;
    bool append_crlf = true;
};

class ControlPanel {
public:
    ControlPanel();

    void render(ImFont* mono_font,
                const std::function<void(std::span<const uint8_t>)>& send_callback);

private:
    void send_slider(const ParamSlider& slider,
                     const std::function<void(std::span<const uint8_t>)>& send_callback);
    void send_button(const CmdButton& btn,
                     const std::function<void(std::span<const uint8_t>)>& send_callback);

    std::vector<ParamSlider> sliders_;
    std::vector<CmdButton> buttons_;
    bool edit_mode_ = false;
    std::string last_status_;
};

} // namespace wavedock
