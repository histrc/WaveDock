#pragma once

#include <chrono>

namespace wavedock {

enum class RxActivityState {
    Disconnected = 0,
    NoData,
    ReceivingErrorBytes,
    ReceivingBytesOnly,
    ReceivingFrames
};

struct RxActivityInput {
    using TimePoint = std::chrono::steady_clock::time_point;

    bool active = false;
    bool has_rx_frame = false;
    TimePoint last_rx_frame_time{};
    bool has_valid_rx_byte = false;
    TimePoint last_valid_rx_byte_time{};
    bool has_raw_rx_byte = false;
    TimePoint last_raw_rx_byte_time{};
    TimePoint now{};
    double active_timeout_sec = 1.5;
};

inline RxActivityState classify_rx_activity(const RxActivityInput& in) noexcept {
    if (!in.active) {
        return RxActivityState::Disconnected;
    }
    const auto recent = [&](RxActivityInput::TimePoint timestamp) {
        return std::chrono::duration<double>(in.now - timestamp).count() <= in.active_timeout_sec;
    };
    if (in.has_rx_frame && recent(in.last_rx_frame_time)) {
        return RxActivityState::ReceivingFrames;
    }
    if (in.has_valid_rx_byte && recent(in.last_valid_rx_byte_time)) {
        return RxActivityState::ReceivingBytesOnly;
    }
    if (in.has_raw_rx_byte && recent(in.last_raw_rx_byte_time)) {
        return RxActivityState::ReceivingErrorBytes;
    }
    return RxActivityState::NoData;
}

} // namespace wavedock
