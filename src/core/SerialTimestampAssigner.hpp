#pragma once

#include <cstddef>

namespace wavedock {

struct BatchTimestamps {
    bool insert_gap = false;
    double gap_ts = 0.0;
    double first_ts = 0.0;
    double last_ts = 0.0;

    double timestamp_for(size_t index, size_t count) const noexcept {
        if (count <= 1) {
            return last_ts;
        }
        const double alpha = static_cast<double>(index) / static_cast<double>(count - 1);
        return first_ts + (last_ts - first_ts) * alpha;
    }
};

/**
 * Assigns monotonic per-frame timestamps to serial arrival batches while
 * detecting idle/discontinuity gaps without stretching resumed batches across
 * silence periods or squashing initial multi-frame bursts.
 */
class SerialTimestampAssigner {
public:
    static constexpr double kMinIdleGapSec = 0.25;
    static constexpr double kIdleGapBatchMultiplier = 4.5;
    static constexpr double kInitMaxBatchSpanSec = 0.002;
    static constexpr double kMaxResumeBatchSpanSec = 0.05;
    static constexpr double kDefaultFrameDtSec = 1e-4;
    static constexpr double kEmaAlpha = 0.2;

    void reset() noexcept;

    BatchTimestamps assign(double arrival_sec,
                           size_t frame_count,
                           bool explicit_discontinuity) noexcept;

private:
    bool dt_trusted_ = false;
    bool has_last_ = false;
    double last_ts_ = 0.0;
    double last_arrival_sec_ = 0.0;
    double est_frame_dt_ = 0.0;
    double est_batch_dt_ = 0.0;
    size_t continuous_batches_ = 0;
};

} // namespace wavedock
