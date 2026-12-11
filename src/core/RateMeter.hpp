#pragma once

#include <array>
#include <chrono>
#include <cstddef>
#include <cstdint>

namespace wavedock {

/**
 * Adaptive event rate estimator with 512 fixed buckets and no heap allocation.
 * Uses a nominal 1-second window and retains the two latest buckets at low
 * rates for up to kMaxRetentionSec (2.5 seconds). Uses monotonic arrival times.
 */
class RateMeter {
public:
    using Clock = std::chrono::steady_clock;
    using TimePoint = Clock::time_point;

    static constexpr double kWindowSec = 1.0;
    static constexpr double kMaxRetentionSec = 2.5;
    static constexpr double kMinSpanSec = 0.02;
    static constexpr double kCoalesceStepSec = 0.005;
    static constexpr size_t kCapacity = 512;

    static_assert((kCapacity & (kCapacity - 1)) == 0, "kCapacity must be a power of two");

    void reset() noexcept;

    bool has_estimate() const noexcept;

    void record(TimePoint timestamp, uint64_t count) noexcept;

    double rate(TimePoint now) noexcept;

private:
    struct Bucket {
        TimePoint t_start{};
        TimePoint t_end{};
        uint64_t count = 0;
    };

    const Bucket& front() const noexcept { return buckets_[head_]; }
    Bucket& front() noexcept { return buckets_[head_]; }
    const Bucket& back() const noexcept { return buckets_[(head_ + size_ - 1) & (kCapacity - 1)]; }
    Bucket& back() noexcept { return buckets_[(head_ + size_ - 1) & (kCapacity - 1)]; }

    void pop_front() noexcept;

    std::array<Bucket, kCapacity> buckets_{};
    size_t head_ = 0;
    size_t size_ = 0;
    uint64_t total_count_ = 0;
};

} // namespace wavedock
