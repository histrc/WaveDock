#pragma once

#include "protocol/ProtocolParser.hpp"

#include <chrono>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <vector>

namespace wavedock {

struct SimBatch {
    std::vector<uint8_t> bytes;
    uint64_t first_sample_index = 0;
    size_t sample_count = 0;
    int sample_rate_hz = 1000;
    std::chrono::steady_clock::time_point timestamp{};
};

/**
 * Generates realistic multi-channel embedded telemetry streams
 * encoded directly into the active protocol bytes.
 */
class SignalSimulator {
public:
    using ClockFn = std::function<std::chrono::steady_clock::time_point()>;

    explicit SignalSimulator(ClockFn clock_fn = {});

    void reset();

    void set_sample_rate(int hz);
    int sample_rate() const noexcept { return sample_rate_hz_; }

    void set_paused(bool paused);
    bool is_paused() const noexcept { return paused_; }

    SimBatch generate_pending_batch(ProtocolType protocol);
    std::vector<uint8_t> generate_pending(ProtocolType protocol);

    /**
     * Generates an exact deterministic count of frames for testing or smoke tests.
     */
    std::vector<uint8_t> generate_samples(size_t count, ProtocolType protocol);

private:
    struct SampleValues {
        double target;
        double pid_out;
        double motor_rpm;
        double current_a;
    };

    std::chrono::steady_clock::time_point now() const;
    SampleValues step_sample();
    void encode_sample(const SampleValues& s, ProtocolType protocol, std::vector<uint8_t>& out);

    ClockFn clock_fn_;
    int sample_rate_hz_ = 1000;
    bool started_ = false;
    bool paused_ = false;
    std::chrono::steady_clock::time_point start_time_{};
    std::chrono::steady_clock::time_point pause_start_{};
    uint64_t generated_samples_ = 0;

    // 2nd-order step-response plant state for realistic PID waveform
    double pid_y_ = 0.0;
    double pid_dy_ = 0.0;
};

} // namespace wavedock
