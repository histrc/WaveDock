#pragma once

#include "core/TimeSeriesStore.hpp"

#include <windows.h>

#include <mutex>
#include <string>
#include <thread>

struct ImFont;

namespace wavedock {

class ChannelPanel {
public:
    ChannelPanel() = default;
    ~ChannelPanel();

    ChannelPanel(const ChannelPanel&) = delete;
    ChannelPanel& operator=(const ChannelPanel&) = delete;

    void render(TimeSeriesStore& store, ImFont* mono_font, HWND owner_hwnd);

private:
    int editing_channel_ = -1;
    char edit_name_buf_[64]{};
    int buffer_preset_idx_ = 1; // 500k

    std::thread export_thread_;
    std::mutex export_mutex_;
    bool export_in_progress_ = false;
    std::string export_status_;
    bool export_status_ok_ = true;
};

} // namespace wavedock
