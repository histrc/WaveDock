#include "core/SerialTimestampAssigner.hpp"

#include <algorithm>

namespace wavedock {

void SerialTimestampAssigner::reset() noexcept {
    dt_trusted_ = false;
    has_last_ = false;
    last_ts_ = 0.0;
    last_arrival_sec_ = 0.0;
    est_frame_dt_ = 0.0;
    est_batch_dt_ = 0.0;
    continuous_batches_ = 0;
}

BatchTimestamps SerialTimestampAssigner::assign(double arrival_sec,
                                                size_t frame_count,
                                                bool explicit_discontinuity) noexcept {
    arrival_sec = std::max(0.0, arrival_sec);
    if (frame_count == 0) {
        return {};
    }

    if (!has_last_) {
        BatchTimestamps out{};
        if (frame_count == 1) {
            out.first_ts = out.last_ts = arrival_sec;
        } else {
            const double init_span = std::min(
                kInitMaxBatchSpanSec, kDefaultFrameDtSec * static_cast<double>(frame_count - 1));
            out.first_ts = arrival_sec;
            out.last_ts = arrival_sec + init_span;
        }
        has_last_ = true;
        last_ts_ = out.last_ts;
        last_arrival_sec_ = arrival_sec;
        continuous_batches_ = 0;
        return out;
    }

    const double raw_gap = std::max(0.0, arrival_sec - last_arrival_sec_);
    const bool had_idle_gap =
        (dt_trusted_ && est_batch_dt_ > 0.0 &&
         raw_gap > std::max(kMinIdleGapSec, kIdleGapBatchMultiplier * est_batch_dt_)) ||
        (!dt_trusted_ && frame_count > 1 && raw_gap > kMinIdleGapSec);

    if (explicit_discontinuity || had_idle_gap) {
        BatchTimestamps out{};
        out.insert_gap = true;
        out.gap_ts = last_ts_ + 1e-6;

        const double t_end = std::max(arrival_sec, out.gap_ts + 1e-6 * static_cast<double>(frame_count));
        if (frame_count == 1) {
            out.first_ts = out.last_ts = t_end;
        } else {
            const double intervals = static_cast<double>(frame_count - 1);
            const double desired_span = dt_trusted_
                ? std::min(est_frame_dt_ * intervals, kMaxResumeBatchSpanSec)
                : std::min(kDefaultFrameDtSec * intervals, kInitMaxBatchSpanSec);
            const double max_avail = std::max(0.0, t_end - (out.gap_ts + 1e-6));
            const double span = std::min(desired_span, max_avail);
            out.first_ts = t_end - span;
            out.last_ts = t_end;
        }

        if (!dt_trusted_) {
            continuous_batches_ = 0;
        }
        last_ts_ = out.last_ts;
        last_arrival_sec_ = std::max(last_arrival_sec_, arrival_sec);
        return out;
    }

    BatchTimestamps out{};
    const double t_prev = last_ts_;
    const double n_dbl = static_cast<double>(frame_count);
    const double t_end = std::max(arrival_sec, t_prev + 1e-7 * n_dbl);
    out.last_ts = t_end;
    out.first_ts = (frame_count == 1) ? t_end : (t_prev + (t_end - t_prev) / n_dbl);

    if (raw_gap > 1e-6) {
        const double obs_frame_dt = raw_gap / n_dbl;
        if (continuous_batches_ == 0 ||
            (!dt_trusted_ && est_batch_dt_ > kMinIdleGapSec && raw_gap <= kMinIdleGapSec)) {
            est_batch_dt_ = raw_gap;
            est_frame_dt_ = obs_frame_dt;
        } else {
            est_batch_dt_ = (1.0 - kEmaAlpha) * est_batch_dt_ + kEmaAlpha * raw_gap;
            est_frame_dt_ = (1.0 - kEmaAlpha) * est_frame_dt_ + kEmaAlpha * obs_frame_dt;
        }
        if (!dt_trusted_) {
            dt_trusted_ = ++continuous_batches_ >= 2;
        }
    }

    last_ts_ = out.last_ts;
    last_arrival_sec_ = std::max(last_arrival_sec_, arrival_sec);
    return out;
}

} // namespace wavedock
