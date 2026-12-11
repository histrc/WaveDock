#include "core/SignalSimulator.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdio>

namespace wavedock {

namespace {

constexpr double kTwoPi = 6.28318530717958647692;

} // namespace

SignalSimulator::SignalSimulator(ClockFn clock_fn)
    : clock_fn_(std::move(clock_fn)) {}

std::chrono::steady_clock::time_point SignalSimulator::now() const {
    if (clock_fn_) {
        return clock_fn_();
    }
    return std::chrono::steady_clock::now();
}

void SignalSimulator::reset() {
    started_ = false;
    paused_ = false;
    pause_start_ = {};
    generated_samples_ = 0;
    pid_y_ = 0.0;
    pid_dy_ = 0.0;
}

void SignalSimulator::set_paused(bool paused) {
    if (paused_ == paused) {
        return;
    }
    if (paused) {
        paused_ = true;
        pause_start_ = now();
    } else {
        if (started_) {
            start_time_ += (now() - pause_start_);
        }
        paused_ = false;
    }
}

void SignalSimulator::set_sample_rate(int hz) {
    const int clamped = std::clamp(hz, 10, 10000);
    if (sample_rate_hz_ != clamped) {
        sample_rate_hz_ = clamped;
        reset();
    }
}

SignalSimulator::SampleValues SignalSimulator::step_sample() {
    const double dt = 1.0 / static_cast<double>(sample_rate_hz_);
    const double t = static_cast<double>(generated_samples_) * dt;

    const double target = (std::fmod(t, 4.0) < 2.0) ? 1.0 : -1.0;

    constexpr double omega_n = 14.0;
    constexpr double zeta = 0.28;
    const double ddy = omega_n * omega_n * (target - pid_y_) - 2.0 * zeta * omega_n * pid_dy_;
    pid_dy_ += ddy * dt;
    pid_y_ += pid_dy_ * dt;
    const double noise = 0.018 * std::sin(kTwoPi * 37.0 * t + 0.4) +
                         0.010 * std::cos(kTwoPi * 113.0 * t);
    const double pid_out = pid_y_ + noise;

    const double motor_rpm = 1200.0 +
                             350.0 * std::sin(kTwoPi * 0.75 * t) +
                             85.0 * std::sin(kTwoPi * 2.25 * t + 0.6);

    double current_a = 1.8 * std::sin(kTwoPi * 6.0 * t) +
                       0.35 * std::sin(kTwoPi * 48.0 * t);
    const double cycle = std::fmod(t, 3.5);
    if (cycle > 1.500 && cycle < 1.506) {
        current_a += 6.5;
    }

    ++generated_samples_;
    return {target, pid_out, motor_rpm, current_a};
}

void SignalSimulator::encode_sample(const SampleValues& s,
                                    ProtocolType protocol,
                                    std::vector<uint8_t>& out) {
    char buf[192];
    switch (protocol) {
    case ProtocolType::FireWater: {
        int n = std::snprintf(buf, sizeof(buf), "%.4f,%.4f,%.2f,%.4f\r\n",
                              s.target, s.pid_out, s.motor_rpm, s.current_a);
        if (n > 0) {
            out.insert(out.end(), buf, buf + n);
        }
        break;
    }
    case ProtocolType::JustFloat: {
        const float vals[4] = {
            static_cast<float>(s.target),
            static_cast<float>(s.pid_out),
            static_cast<float>(s.motor_rpm),
            static_cast<float>(s.current_a)
        };
        const uint8_t* raw = reinterpret_cast<const uint8_t*>(vals);
        out.insert(out.end(), raw, raw + sizeof(vals));
        constexpr std::array<uint8_t, 4> kTail = {0x00, 0x00, 0x80, 0x7F};
        out.insert(out.end(), kTail.begin(), kTail.end());
        break;
    }
    case ProtocolType::KeyValue: {
        int n = std::snprintf(buf, sizeof(buf),
                              "Target=%.4f,PID=%.4f,RPM=%.2f,Current=%.4f\r\n",
                              s.target, s.pid_out, s.motor_rpm, s.current_a);
        if (n > 0) {
            out.insert(out.end(), buf, buf + n);
        }
        break;
    }
    case ProtocolType::RawText: {
        if (generated_samples_ % static_cast<uint64_t>(std::max(1, sample_rate_hz_ / 10)) == 1) {
            int n = std::snprintf(buf, sizeof(buf),
                                  "[SIM] Target=%.2f PID=%.3f RPM=%.1f Current=%.3fA\r\n",
                                  s.target, s.pid_out, s.motor_rpm, s.current_a);
            if (n > 0) {
                out.insert(out.end(), buf, buf + n);
            }
        }
        break;
    }
    }
}

SimBatch SignalSimulator::generate_pending_batch(ProtocolType protocol) {
    SimBatch batch;
    batch.sample_rate_hz = sample_rate_hz_;
    if (paused_) {
        return batch;
    }

    const auto cur = now();
    batch.timestamp = cur;
    if (!started_) {
        started_ = true;
        start_time_ = cur;
        const size_t init_count = std::min<size_t>(20, static_cast<size_t>(sample_rate_hz_ / 20 + 1));
        batch.first_sample_index = generated_samples_;
        batch.sample_count = init_count;
        batch.bytes = generate_samples(init_count, protocol);
        return batch;
    }

    const double elapsed = std::chrono::duration<double>(cur - start_time_).count();
    if (elapsed <= 0.0) {
        return batch;
    }

    const uint64_t target_samples = static_cast<uint64_t>(elapsed * static_cast<double>(sample_rate_hz_));
    if (target_samples <= generated_samples_) {
        return batch;
    }

    uint64_t delta = target_samples - generated_samples_;
    if (delta > 5000) {
        const double skip_sec = static_cast<double>(delta - 5000) / static_cast<double>(sample_rate_hz_);
        start_time_ += std::chrono::duration_cast<std::chrono::steady_clock::duration>(
            std::chrono::duration<double>(skip_sec));
        delta = 5000;
    }

    batch.first_sample_index = generated_samples_;
    batch.sample_count = static_cast<size_t>(delta);
    batch.bytes = generate_samples(static_cast<size_t>(delta), protocol);
    return batch;
}

std::vector<uint8_t> SignalSimulator::generate_pending(ProtocolType protocol) {
    return generate_pending_batch(protocol).bytes;
}

std::vector<uint8_t> SignalSimulator::generate_samples(size_t count, ProtocolType protocol) {
    std::vector<uint8_t> out;
    out.reserve(count * 36);
    for (size_t i = 0; i < count; ++i) {
        const SampleValues s = step_sample();
        encode_sample(s, protocol, out);
    }
    return out;
}

} // namespace wavedock
