#include "core/RateMeter.hpp"

#include <algorithm>

namespace wavedock {

void RateMeter::reset() noexcept {
    head_ = 0;
    size_ = 0;
    total_count_ = 0;
}

void RateMeter::pop_front() noexcept {
    total_count_ -= buckets_[head_].count;
    head_ = (head_ + 1) & (kCapacity - 1);
    --size_;
}

bool RateMeter::has_estimate() const noexcept {
    if (size_ < 2) {
        return false;
    }
    const double span = std::chrono::duration<double>(back().t_end - front().t_end).count();
    return span >= kMinSpanSec;
}

void RateMeter::record(TimePoint timestamp, uint64_t count) noexcept {
    if (count == 0) {
        return;
    }

    if (size_ > 0) {
        if (timestamp < back().t_end) {
            timestamp = back().t_end;
        }
        const double bucket_span = std::chrono::duration<double>(timestamp - back().t_start).count();
        if (bucket_span < kCoalesceStepSec) {
            back().t_end = timestamp;
            back().count += count;
            total_count_ += count;
            return;
        }
    }

    if (size_ == kCapacity) {
        pop_front();
    }

    const size_t tail = (head_ + size_) & (kCapacity - 1);
    buckets_[tail] = Bucket{timestamp, timestamp, count};
    ++size_;
    total_count_ += count;
}

double RateMeter::rate(TimePoint now) noexcept {
    if (size_ == 0) {
        return 0.0;
    }

    if (now < back().t_end) {
        now = back().t_end;
    }

    while (size_ > 0 &&
           std::chrono::duration<double>(now - front().t_end).count() > kMaxRetentionSec) {
        pop_front();
    }

    while (size_ > 2 &&
           std::chrono::duration<double>(now - front().t_end).count() > kWindowSec) {
        pop_front();
    }

    if (size_ < 2) {
        return 0.0;
    }

    const double span = std::chrono::duration<double>(back().t_end - front().t_end).count();
    const double avg_bucket_dt = span / static_cast<double>(size_ - 1);
    const double idle = std::chrono::duration<double>(now - back().t_end).count();
    const double stop_timeout = std::clamp(2.5 * avg_bucket_dt, kWindowSec, kMaxRetentionSec);

    if (idle >= stop_timeout) {
        reset();
        return 0.0;
    }

    const double overdue_sec = std::max(0.25, 2.0 * avg_bucket_dt);
    const double effective_dt =
        (idle > overdue_sec) ? std::chrono::duration<double>(now - front().t_end).count() : span;
    if (effective_dt < kMinSpanSec) {
        return 0.0;
    }

    const uint64_t delta_count = total_count_ - front().count;
    return static_cast<double>(delta_count) / effective_dt;
}

} // namespace wavedock
