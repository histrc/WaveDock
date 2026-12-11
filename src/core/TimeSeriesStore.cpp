#include "core/TimeSeriesStore.hpp"

#include <algorithm>
#include <cmath>
#include <limits>
#include <new>

namespace wavedock {

namespace {

constexpr std::array<std::array<float, 4>, 12> kDefaultOscilloscopePalette = {{
    {0.13f, 0.83f, 0.93f, 1.0f}, // Cyan
    {0.98f, 0.75f, 0.14f, 1.0f}, // Amber
    {0.20f, 0.83f, 0.60f, 1.0f}, // Emerald
    {0.98f, 0.44f, 0.52f, 1.0f}, // Coral
    {0.65f, 0.55f, 0.98f, 1.0f}, // Violet
    {0.22f, 0.74f, 0.97f, 1.0f}, // Sky
    {0.64f, 0.90f, 0.21f, 1.0f}, // Lime
    {0.96f, 0.45f, 0.71f, 1.0f}, // Pink
    {0.98f, 0.57f, 0.24f, 1.0f}, // Orange
    {0.18f, 0.83f, 0.75f, 1.0f}, // Teal
    {0.51f, 0.55f, 0.97f, 1.0f}, // Indigo
    {0.99f, 0.88f, 0.28f, 1.0f}  // Yellow
}};

size_t memory_block_limit(size_t channels) noexcept {
    const size_t bytes_per_block = sizeof(TimeSeriesBlock) +
                                   std::max<size_t>(1, channels) * sizeof(TimeSeriesChannelBlock);
    return std::max<size_t>(1, TimeSeriesStore::kMaxMemoryBytes / bytes_per_block);
}

struct StatAccumulator {
    size_t count = 0;
    double min = 0.0;
    double max = 0.0;
    double mean = 0.0;
    double scale = 0.0;
    double sum_sq_scaled = 0.0;

    void add_sample(double v) {
        if (!std::isfinite(v)) {
            return;
        }
        if (count == 0) {
            count = 1;
            min = max = mean = v;
            scale = std::abs(v);
            sum_sq_scaled = (scale > 0.0) ? 1.0 : 0.0;
            return;
        }
        min = std::min(min, v);
        max = std::max(max, v);
        ++count;
        const double inv_n = 1.0 / static_cast<double>(count);
        mean = mean * (1.0 - inv_n) + v * inv_n;

        const double av = std::abs(v);
        if (av > 0.0) {
            if (av > scale) {
                const double r = scale / av;
                sum_sq_scaled = sum_sq_scaled * (r * r) + 1.0;
                scale = av;
            } else {
                const double r = av / scale;
                sum_sq_scaled += r * r;
            }
        }
    }

    void merge_summary(size_t b_count,
                       double b_min,
                       double b_max,
                       double b_mean,
                       double b_scale,
                       double b_sum_sq_scaled) {
        if (b_count == 0) {
            return;
        }
        if (count == 0) {
            count = b_count;
            min = b_min;
            max = b_max;
            mean = b_mean;
            scale = b_scale;
            sum_sq_scaled = b_sum_sq_scaled;
            return;
        }
        min = std::min(min, b_min);
        max = std::max(max, b_max);
        const double total = static_cast<double>(count + b_count);
        const double w1 = static_cast<double>(count) / total;
        const double w2 = static_cast<double>(b_count) / total;
        mean = mean * w1 + b_mean * w2;
        count += b_count;

        if (b_scale > 0.0) {
            if (b_scale > scale) {
                const double r = (scale > 0.0) ? (scale / b_scale) : 0.0;
                sum_sq_scaled = sum_sq_scaled * (r * r) + b_sum_sq_scaled;
                scale = b_scale;
            } else {
                const double r = b_scale / scale;
                sum_sq_scaled += b_sum_sq_scaled * (r * r);
            }
        }
    }

    double rms() const {
        if (count == 0 || scale == 0.0) {
            return 0.0;
        }
        return scale * std::sqrt(sum_sq_scaled / static_cast<double>(count));
    }
};

void update_channel_block_on_push(double v, uint16_t off, TimeSeriesChannelBlock& cb) {
    cb.values[off] = v;
    if (!std::isfinite(v)) {
        cb.has_nan = true;
        return;
    }
    if (cb.finite_count == 0) {
        cb.finite_count = 1;
        cb.min_off = off;
        cb.max_off = off;
        cb.min_v = v;
        cb.max_v = v;
        cb.mean_v = v;
        cb.scale = std::abs(v);
        cb.sum_sq_scaled = (cb.scale > 0.0) ? 1.0 : 0.0;
        return;
    }
    if (v < cb.min_v) {
        cb.min_v = v;
        cb.min_off = off;
    }
    if (v > cb.max_v) {
        cb.max_v = v;
        cb.max_off = off;
    }
    ++cb.finite_count;
    const double inv_n = 1.0 / static_cast<double>(cb.finite_count);
    cb.mean_v = cb.mean_v * (1.0 - inv_n) + v * inv_n;

    const double av = std::abs(v);
    if (av > 0.0) {
        if (av > cb.scale) {
            const double r = cb.scale / av;
            cb.sum_sq_scaled = cb.sum_sq_scaled * (r * r) + 1.0;
            cb.scale = av;
        } else {
            const double r = av / cb.scale;
            cb.sum_sq_scaled += r * r;
        }
    }
}

bool block_has_any_finite(const TimeSeriesBlock& blk) noexcept {
    for (const auto& cb : blk.ch) {
        if (cb.finite_count > 0) {
            return true;
        }
    }
    return false;
}

} // namespace

TimeSeriesStore::TimeSeriesStore(size_t max_points)
    : max_points_(std::clamp<size_t>(max_points, 1000, kMaxAllowedPoints)),
      palette_(kDefaultOscilloscopePalette) {}

size_t TimeSeriesStore::effective_max_points_for(size_t ch_count) const noexcept {
    const size_t mem_cap = memory_block_limit(ch_count) * kBlockSize;
    return std::clamp<size_t>(std::min(max_points_, mem_cap), 1000, kMaxAllowedPoints);
}

size_t TimeSeriesStore::effective_max_points() const noexcept {
    return effective_max_points_for(meta_.size());
}

bool TimeSeriesStore::ensure_channels(size_t num_channels) {
    if (num_channels <= meta_.size()) {
        return true;
    }
    const size_t old_count = meta_.size();
    const double nan_val = std::numeric_limits<double>::quiet_NaN();

    // Respect byte budget before expanding per-block channel arrays.
    const size_t next_limit = effective_max_points_for(num_channels);
    if (total_samples_ > next_limit) {
        evict_excess(next_limit);
    }
    if (blocks_.size() > memory_block_limit(num_channels)) {
        // A partially evicted head still consumes a full block.
        evict_excess(total_samples_ - (blocks_.front()->count - head_offset_));
    }

    try {
        meta_.resize(num_channels);
        for (size_t c = old_count; c < num_channels; ++c) {
            meta_[c].name = "CH" + std::to_string(c);
            const auto& col = palette_[c % palette_.size()];
            std::copy(col.begin(), col.end(), meta_[c].color);
        }

        for (auto& blk : blocks_) {
            if (blk.use_count() > 1) {
                blk = std::make_shared<DataBlock>(*blk);
            }
            blk->ch.reserve(num_channels);
            blk->ch.resize(num_channels);
            for (size_t c = old_count; c < num_channels; ++c) {
                blk->ch[c].values.fill(nan_val);
                blk->ch[c].has_nan = (blk->count > 0);
            }
        }
        return true;
    } catch (const std::bad_alloc&) {
        meta_.resize(old_count);
        for (auto& blk : blocks_) {
            if (blk && blk->ch.size() > old_count) {
                blk->ch.resize(old_count);
            }
        }
        return false;
    }
}

void TimeSeriesStore::append_frame(double timestamp_sec,
                                   const std::vector<double>& values,
                                   const std::vector<std::string>& names) {
    if (values.empty()) {
        return;
    }
    const size_t target_ch = std::min(values.size(), kMaxChannels);
    (void)ensure_channels(target_ch);
    const size_t num_ch = std::min(target_ch, meta_.size());
    if (num_ch == 0) {
        return;
    }

    if (names.size() >= num_ch) {
        for (size_t c = 0; c < num_ch; ++c) {
            if (!names[c].empty() && !meta_[c].user_renamed && meta_[c].protocol_key.empty()) {
                meta_[c].name = names[c];
            }
        }
    }

    append_row_values(timestamp_sec, values);
}

void TimeSeriesStore::append_keyed_frame(double timestamp_sec,
                                         const std::vector<std::string>& keys,
                                         const std::vector<double>& values) {
    if (keys.empty() || keys.size() != values.size()) {
        return;
    }

    const double nan_val = std::numeric_limits<double>::quiet_NaN();
    std::vector<double> row(meta_.size(), nan_val);
    bool any_mapped = false;

    for (size_t i = 0; i < keys.size(); ++i) {
        const std::string& key = keys[i];
        if (key.empty() || !std::isfinite(values[i])) {
            continue;
        }
        auto it = key_to_channel_.find(key);
        size_t ch_idx = 0;
        if (it != key_to_channel_.end()) {
            ch_idx = it->second;
        } else {
            if (meta_.size() >= kMaxChannels) {
                continue;
            }
            ch_idx = meta_.size();
            if (!ensure_channels(ch_idx + 1) || ch_idx >= meta_.size()) {
                continue;
            }
            meta_[ch_idx].protocol_key = key;
            if (!meta_[ch_idx].user_renamed) {
                meta_[ch_idx].name = key;
            }
            key_to_channel_.emplace(key, ch_idx);
            row.resize(meta_.size(), nan_val);
        }
        if (ch_idx < row.size()) {
            row[ch_idx] = values[i];
            any_mapped = true;
        }
    }

    if (!any_mapped) {
        return;
    }
    append_row_values(timestamp_sec, row);
}

void TimeSeriesStore::append_row_values(double timestamp_sec, const std::vector<double>& values) {
    if (!std::isfinite(timestamp_sec)) {
        return;
    }
    if (total_samples_ > 0) {
        const double last_ts = timestamp_at(total_samples_ - 1);
        if (timestamp_sec < last_ts) {
            timestamp_sec = last_ts;
        }
    }

    if (blocks_.empty() || blocks_.back()->count == kBlockSize) {
        if (blocks_.size() >= memory_block_limit(meta_.size())) {
            evict_excess(total_samples_ - (blocks_.front()->count - head_offset_));
        }
        std::shared_ptr<DataBlock> blk;
        try {
            blk = std::make_shared<DataBlock>();
            blk->ch.resize(meta_.size());
            blocks_.push_back(std::move(blk));
        } catch (const std::bad_alloc&) {
            // Release a partial new allocation before reclaiming whole old blocks.
            blk.reset();
            if (blocks_.size() > 1) {
                for (size_t reclaimed = 0; reclaimed < 64 && blocks_.size() > 1; ++reclaimed) {
                    const bool exclusive = blocks_.front().use_count() == 1;
                    total_samples_ -= blocks_.front()->count - head_offset_;
                    blocks_.pop_front();
                    head_offset_ = 0;
                    if (exclusive) {
                        break;
                    }
                }
                for (auto& m : meta_) {
                    m.stats_dirty = true;
                }
                try {
                    blk = std::make_shared<DataBlock>();
                    blk->ch.resize(meta_.size());
                    blocks_.push_back(std::move(blk));
                } catch (const std::bad_alloc&) {
                    return;
                }
            } else {
                return;
            }
        }
    }

    DataBlock& back = *blocks_.back();
    const uint16_t off = back.count;
    back.ts[off] = timestamp_sec;
    back.count = static_cast<uint16_t>(off + 1);
    ++total_samples_;

    const double nan_val = std::numeric_limits<double>::quiet_NaN();
    for (size_t c = 0; c < meta_.size(); ++c) {
        const double v = (c < values.size() && std::isfinite(values[c])) ? values[c] : nan_val;
        update_channel_block_on_push(v, off, back.ch[c]);

        if (std::isfinite(v)) {
            ChannelMeta& m = meta_[c];
            m.latest = v;
            if (!m.stats_dirty) {
                if (!m.has_data) {
                    m.min_val = v;
                    m.max_val = v;
                    m.avg_val = v;
                    m.sample_count = 1;
                    m.has_data = true;
                } else {
                    m.min_val = std::min(m.min_val, v);
                    m.max_val = std::max(m.max_val, v);
                    ++m.sample_count;
                    const double inv_n = 1.0 / static_cast<double>(m.sample_count);
                    m.avg_val = m.avg_val * (1.0 - inv_n) + v * inv_n;
                }
            }
        }
    }

    const size_t limit = effective_max_points();
    if (total_samples_ > limit) {
        evict_excess(limit);
    }
}

void TimeSeriesStore::append_gap(double timestamp_sec) {
    if (empty() || meta_.empty() || !std::isfinite(timestamp_sec)) {
        return;
    }
    const size_t last_idx = total_samples_ - 1;
    bool already_gap = true;
    for (size_t c = 0; c < meta_.size(); ++c) {
        if (std::isfinite(value_at(c, last_idx))) {
            already_gap = false;
            break;
        }
    }
    if (already_gap) {
        return;
    }

    std::vector<double> empty_row;
    append_row_values(timestamp_sec, empty_row);
}

void TimeSeriesStore::evict_excess(size_t limit) {
    while (total_samples_ > limit && !blocks_.empty()) {
        const size_t excess = total_samples_ - limit;
        const DataBlock& front = *blocks_.front();
        const size_t front_avail = front.count - head_offset_;

        if (excess >= front_avail) {
            for (size_t c = 0; c < meta_.size(); ++c) {
                if (front.ch[c].finite_count > 0) {
                    meta_[c].stats_dirty = true;
                }
            }
            total_samples_ -= front_avail;
            blocks_.pop_front();
            head_offset_ = 0;
        } else {
            for (size_t i = 0; i < excess; ++i) {
                const size_t off = head_offset_ + i;
                for (size_t c = 0; c < meta_.size(); ++c) {
                    if (std::isfinite(front.ch[c].values[off])) {
                        meta_[c].stats_dirty = true;
                    }
                }
            }
            head_offset_ += excess;
            total_samples_ -= excess;
        }
    }

    if (total_samples_ == 0) {
        blocks_.clear();
        head_offset_ = 0;
    }
}

void TimeSeriesStore::evict_excess() {
    evict_excess(effective_max_points());
}

void TimeSeriesStore::refresh_channel_stats(size_t c) const {
    ChannelMeta& m = meta_[c];
    m.stats_dirty = false;
    if (total_samples_ == 0 || blocks_.empty()) {
        m.latest = 0.0;
        m.min_val = 0.0;
        m.max_val = 0.0;
        m.avg_val = 0.0;
        m.sample_count = 0;
        m.has_data = false;
        return;
    }

    StatAccumulator acc;
    for (size_t b = 0; b < blocks_.size(); ++b) {
        const DataBlock& blk = *blocks_[b];
        const ChannelBlock& cb = blk.ch[c];
        const size_t start_off = (b == 0) ? head_offset_ : 0;
        const size_t end_off = blk.count;

        if (start_off == 0 && end_off == kBlockSize) {
            acc.merge_summary(cb.finite_count, cb.min_v, cb.max_v,
                              cb.mean_v, cb.scale, cb.sum_sq_scaled);
        } else {
            for (size_t off = start_off; off < end_off; ++off) {
                acc.add_sample(cb.values[off]);
            }
        }
    }

    if (acc.count == 0) {
        m.min_val = 0.0;
        m.max_val = 0.0;
        m.avg_val = 0.0;
        m.sample_count = 0;
        m.has_data = false;
        m.latest = 0.0;
    } else {
        m.min_val = acc.min;
        m.max_val = acc.max;
        m.avg_val = acc.mean;
        m.sample_count = acc.count;
        m.has_data = true;
        bool found_latest = false;
        for (size_t b_rev = blocks_.size(); b_rev-- > 0 && !found_latest;) {
            const DataBlock& blk = *blocks_[b_rev];
            if (blk.ch[c].finite_count == 0) {
                continue;
            }
            const size_t start_off = (b_rev == 0) ? head_offset_ : 0;
            for (size_t off = blk.count; off-- > start_off;) {
                const double v = blk.ch[c].values[off];
                if (std::isfinite(v)) {
                    m.latest = v;
                    found_latest = true;
                    break;
                }
            }
        }
    }
}

void TimeSeriesStore::clear_data() {
    head_offset_ = 0;
    total_samples_ = 0;
    blocks_.clear();
    for (auto& m : meta_) {
        m.latest = 0.0;
        m.min_val = 0.0;
        m.max_val = 0.0;
        m.avg_val = 0.0;
        m.sample_count = 0;
        m.has_data = false;
        m.stats_dirty = false;
    }
}

void TimeSeriesStore::clear_all() {
    head_offset_ = 0;
    total_samples_ = 0;
    blocks_.clear();
    meta_.clear();
    key_to_channel_.clear();
}

void TimeSeriesStore::set_max_points(size_t max_points) {
    max_points_ = std::clamp<size_t>(max_points, 1000, kMaxAllowedPoints);
    const size_t limit = effective_max_points();
    if (total_samples_ > limit) {
        evict_excess(limit);
    }
}

double TimeSeriesStore::timestamp_at(size_t logical_idx) const noexcept {
    const size_t g = head_offset_ + logical_idx;
    return blocks_[g / kBlockSize]->ts[g % kBlockSize];
}

double TimeSeriesStore::value_at(size_t channel_idx, size_t logical_idx) const noexcept {
    const size_t g = head_offset_ + logical_idx;
    return blocks_[g / kBlockSize]->ch[channel_idx].values[g % kBlockSize];
}

std::pair<double, double> TimeSeriesStore::time_bounds() const noexcept {
    if (total_samples_ == 0) {
        return {0.0, 0.0};
    }
    return {timestamp_at(0), timestamp_at(total_samples_ - 1)};
}

size_t TimeSeriesStore::lower_bound_ts(double x) const noexcept {
    size_t lo = 0;
    size_t hi = total_samples_;
    while (lo < hi) {
        const size_t mid = lo + (hi - lo) / 2;
        if (timestamp_at(mid) < x) {
            lo = mid + 1;
        } else {
            hi = mid;
        }
    }
    return lo;
}

size_t TimeSeriesStore::upper_bound_ts(double x) const noexcept {
    size_t lo = 0;
    size_t hi = total_samples_;
    while (lo < hi) {
        const size_t mid = lo + (hi - lo) / 2;
        if (timestamp_at(mid) <= x) {
            lo = mid + 1;
        } else {
            hi = mid;
        }
    }
    return lo;
}

void TimeSeriesStore::extract_decimated(size_t channel_idx,
                                        double x_min,
                                        double x_max,
                                        int pixel_width,
                                        std::vector<double>& out_x,
                                        std::vector<double>& out_y) const {
    out_x.clear();
    out_y.clear();

    if (channel_idx >= meta_.size() || total_samples_ == 0 || x_max < x_min) {
        return;
    }

    size_t i0 = lower_bound_ts(x_min);
    size_t i1 = upper_bound_ts(x_max);
    if (i0 > 0) {
        --i0;
    }
    if (i1 < total_samples_) {
        ++i1;
    }
    if (i1 <= i0) {
        return;
    }

    const size_t visible_count = i1 - i0;
    const size_t max_raw = static_cast<size_t>(std::max(2048, pixel_width * 2));
    const double nan_val = std::numeric_limits<double>::quiet_NaN();

    if (visible_count <= max_raw) {
        out_x.reserve(visible_count);
        out_y.reserve(visible_count);
        bool last_was_finite = false;
        for (size_t i = i0; i < i1; ++i) {
            const double y = value_at(channel_idx, i);
            if (std::isfinite(y)) {
                out_x.push_back(timestamp_at(i));
                out_y.push_back(y);
                last_was_finite = true;
            } else if (last_was_finite) {
                out_x.push_back(timestamp_at(i));
                out_y.push_back(nan_val);
                last_was_finite = false;
            }
        }
        return;
    }

    // Hard cap <= 20 points/bucket so saturated NaN-storm buckets never exhaust budget.
    constexpr size_t kMaxBudgetPerBucket = 20;
    const size_t buckets = static_cast<size_t>(std::max(256, pixel_width));
    const size_t output_budget = buckets * kMaxBudgetPerBucket + 32;
    const double t_lo = std::min(x_min, timestamp_at(i0));
    const double t_hi = std::max(x_max, timestamp_at(i1 - 1));
    const double t_span = std::max(1e-12, t_hi - t_lo);

    out_x.reserve(std::min<size_t>(output_budget, visible_count));
    out_y.reserve(std::min<size_t>(output_budget, visible_count));

    struct SegTrack {
        bool active = false;
        size_t first_idx = 0;
        size_t min_idx = 0;
        size_t max_idx = 0;
        size_t last_idx = 0;
        double min_v = 0.0;
        double max_v = 0.0;

        void add(size_t idx, double v) {
            if (!active) {
                active = true;
                first_idx = min_idx = max_idx = last_idx = idx;
                min_v = max_v = v;
            } else {
                last_idx = idx;
                if (v < min_v) {
                    min_v = v;
                    min_idx = idx;
                }
                if (v > max_v) {
                    max_v = v;
                    max_idx = idx;
                }
            }
        }

        double span() const noexcept { return active ? (max_v - min_v) : -1.0; }
        double max_abs() const noexcept {
            return active ? std::max(std::abs(min_v), std::abs(max_v)) : -1.0;
        }
    };

    size_t cur_bucket = 0;
    size_t bucket_emitted = 0;
    bool bucket_saturated = false;
    bool has_emitted_finite = false;
    size_t last_emitted_finite_idx = 0;
    bool has_seen_nan = false;
    size_t last_seen_nan_idx = 0;
    double last_seen_nan_ts = 0.0;
    SegTrack seg;
    SegTrack best_overflow_seg;

    auto bucket_of = [&](double t) -> size_t {
        const double norm = std::clamp((t - t_lo) / t_span, 0.0, 0.9999999);
        return static_cast<size_t>(norm * static_cast<double>(buckets));
    };

    auto emit_seg = [&](const SegTrack& s) {
        if (!s.active || out_x.size() >= output_budget) {
            return;
        }
        std::array<size_t, 4> pts = {s.first_idx, s.min_idx, s.max_idx, s.last_idx};
        std::sort(pts.begin(), pts.end());
        size_t prev = SIZE_MAX;
        for (size_t idx : pts) {
            if (idx != prev) {
                if (out_x.size() >= output_budget) {
                    break;
                }
                out_x.push_back(timestamp_at(idx));
                out_y.push_back(value_at(channel_idx, idx));
                ++bucket_emitted;
                prev = idx;
                has_emitted_finite = true;
                last_emitted_finite_idx = idx;
            }
        }
    };

    auto emit_nan = [&](double t) {
        if (!out_y.empty() && std::isfinite(out_y.back()) && out_x.size() < output_budget) {
            out_x.push_back(t);
            out_y.push_back(nan_val);
            ++bucket_emitted;
        }
    };

    auto consider_overflow_seg = [&](SegTrack& s) {
        if (!s.active) {
            return;
        }
        if (!best_overflow_seg.active ||
            s.span() > best_overflow_seg.span() ||
            (s.span() == best_overflow_seg.span() && s.max_abs() > best_overflow_seg.max_abs())) {
            best_overflow_seg = s;
        }
        s.active = false;
    };

    auto finish_bucket = [&]() {
        if (!bucket_saturated) {
            emit_seg(seg);
            seg.active = false;
        } else {
            consider_overflow_seg(seg);
            if (best_overflow_seg.active) {
                if (!out_y.empty() && std::isfinite(out_y.back())) {
                    emit_nan(timestamp_at(best_overflow_seg.first_idx));
                }
                emit_seg(best_overflow_seg);
                best_overflow_seg.active = false;
            }
            if (has_emitted_finite && has_seen_nan && last_seen_nan_idx > last_emitted_finite_idx) {
                emit_nan(last_seen_nan_ts);
            }
        }
        bucket_emitted = 0;
        bucket_saturated = false;
        best_overflow_seg.active = false;
    };

    size_t idx = i0;
    bool initialized_bucket = false;

    while (idx < i1) {
        const size_t g = head_offset_ + idx;
        const size_t blk_idx = g / kBlockSize;
        const size_t off = g % kBlockSize;
        const DataBlock& blk = *blocks_[blk_idx];
        const size_t blk_end_idx = idx + (blk.count - off);
        const size_t end_in_blk = std::min(i1, blk_end_idx);

        // Fast-path: an entire clean block residing within a single pixel column
        if (off == 0 && end_in_blk == blk_end_idx && blk.count == kBlockSize &&
            !blk.ch[channel_idx].has_nan) {
            const size_t b_start = bucket_of(blk.ts[0]);
            const size_t b_end = bucket_of(blk.ts[kBlockSize - 1]);
            if (b_start == b_end && blk.ch[channel_idx].finite_count == kBlockSize) {
                if (!initialized_bucket) {
                    cur_bucket = b_start;
                    initialized_bucket = true;
                } else if (b_start != cur_bucket) {
                    finish_bucket();
                    cur_bucket = b_start;
                }
                const ChannelBlock& cb = blk.ch[channel_idx];
                seg.add(idx, cb.values[0]);
                seg.add(idx + cb.min_off, cb.min_v);
                seg.add(idx + cb.max_off, cb.max_v);
                seg.add(idx + kBlockSize - 1, cb.values[kBlockSize - 1]);
                idx = end_in_blk;
                continue;
            }
        }

        const ChannelBlock& cb = blk.ch[channel_idx];
        const size_t end_off = off + (end_in_blk - idx);
        for (size_t k = off; k < end_off; ++k, ++idx) {
            const double t = blk.ts[k];
            const double y = cb.values[k];
            const size_t b = bucket_of(t);
            if (!initialized_bucket) {
                cur_bucket = b;
                initialized_bucket = true;
            } else if (b != cur_bucket) {
                finish_bucket();
                cur_bucket = b;
            }

            if (std::isfinite(y)) {
                seg.add(idx, y);
            } else {
                has_seen_nan = true;
                last_seen_nan_idx = idx;
                last_seen_nan_ts = t;
                if (!bucket_saturated && bucket_emitted + 11 <= kMaxBudgetPerBucket) {
                    emit_seg(seg);
                    seg.active = false;
                    emit_nan(t);
                } else {
                    bucket_saturated = true;
                    consider_overflow_seg(seg);
                }
            }
        }
    }

    finish_bucket();
}

RangeStats TimeSeriesStore::compute_range_stats(size_t channel_idx, double x_min, double x_max) const {
    RangeStats stats;
    if (channel_idx >= meta_.size() || total_samples_ == 0 || x_max < x_min) {
        return stats;
    }

    const size_t i0 = lower_bound_ts(x_min);
    const size_t i1 = upper_bound_ts(x_max);
    if (i1 <= i0) {
        return stats;
    }

    StatAccumulator acc;
    size_t idx = i0;
    while (idx < i1) {
        const size_t g = head_offset_ + idx;
        const size_t blk_idx = g / kBlockSize;
        const size_t off = g % kBlockSize;
        const DataBlock& blk = *blocks_[blk_idx];
        const size_t blk_end_idx = idx + (blk.count - off);
        const size_t end_in_blk = std::min(i1, blk_end_idx);
        const ChannelBlock& cb = blk.ch[channel_idx];

        if (off == 0 && end_in_blk == blk_end_idx && blk.count == kBlockSize) {
            acc.merge_summary(cb.finite_count, cb.min_v, cb.max_v,
                              cb.mean_v, cb.scale, cb.sum_sq_scaled);
            idx = end_in_blk;
        } else {
            const size_t n = end_in_blk - idx;
            for (size_t k = off; k < off + n; ++k) {
                acc.add_sample(cb.values[k]);
            }
            idx = end_in_blk;
        }
    }

    if (acc.count > 0) {
        stats.valid = true;
        stats.count = acc.count;
        stats.min = acc.min;
        stats.max = acc.max;
        stats.mean = acc.mean;
        stats.rms = acc.rms();
    }
    return stats;
}

std::optional<double> TimeSeriesStore::sample_at(size_t channel_idx, double x) const {
    if (channel_idx >= meta_.size() || total_samples_ == 0) {
        return std::nullopt;
    }

    const double t_first = timestamp_at(0);
    const double t_last = timestamp_at(total_samples_ - 1);
    if (x < t_first || x > t_last) {
        return std::nullopt;
    }

    const size_t idx_right = lower_bound_ts(x);
    if (idx_right < total_samples_ && std::abs(timestamp_at(idx_right) - x) <= 1e-12) {
        const double y = value_at(channel_idx, idx_right);
        return std::isfinite(y) ? std::optional<double>(y) : std::nullopt;
    }
    if (idx_right == 0) {
        const double y = value_at(channel_idx, 0);
        return std::isfinite(y) ? std::optional<double>(y) : std::nullopt;
    }
    if (idx_right >= total_samples_) {
        const double y = value_at(channel_idx, total_samples_ - 1);
        return std::isfinite(y) ? std::optional<double>(y) : std::nullopt;
    }

    const size_t idx_left = idx_right - 1;
    const double t0 = timestamp_at(idx_left);
    const double t1 = timestamp_at(idx_right);
    const double y0 = value_at(channel_idx, idx_left);
    const double y1 = value_at(channel_idx, idx_right);

    if (!std::isfinite(y0) || !std::isfinite(y1)) {
        return std::nullopt;
    }

    const double dt = t1 - t0;
    if (dt <= 1e-12) {
        return y1;
    }
    const double alpha = (x - t0) / dt;
    return std::lerp(y0, y1, alpha);
}

std::optional<size_t> TimeSeriesStore::nearest_index(double x) const {
    if (total_samples_ == 0 || meta_.empty()) {
        return std::nullopt;
    }

    auto row_has_finite = [&](size_t logical_idx) -> bool {
        const size_t g = head_offset_ + logical_idx;
        const DataBlock& blk = *blocks_[g / kBlockSize];
        const size_t off = g % kBlockSize;
        for (const auto& ch : blk.ch) {
            if (std::isfinite(ch.values[off])) {
                return true;
            }
        }
        return false;
    };

    const size_t r = lower_bound_ts(x);
    size_t best = 0;
    if (r == 0) {
        best = 0;
    } else if (r >= total_samples_) {
        best = total_samples_ - 1;
    } else {
        const size_t l = r - 1;
        best = (std::abs(timestamp_at(l) - x) <= std::abs(timestamp_at(r) - x)) ? l : r;
    }

    if (row_has_finite(best)) {
        return best;
    }

    std::optional<size_t> left_opt;
    size_t i = best;
    while (i > 0) {
        const size_t cand = i - 1;
        const size_t g = head_offset_ + cand;
        const size_t blk_idx = g / kBlockSize;
        const size_t off = g % kBlockSize;
        const DataBlock& blk = *blocks_[blk_idx];
        if (!block_has_any_finite(blk)) {
            const size_t skip = off + 1;
            i = (cand + 1 > skip) ? (cand + 1 - skip) : 0;
            continue;
        }
        if (row_has_finite(cand)) {
            left_opt = cand;
            break;
        }
        --i;
    }

    std::optional<size_t> right_opt;
    size_t j = best + 1;
    while (j < total_samples_) {
        const size_t g = head_offset_ + j;
        const size_t blk_idx = g / kBlockSize;
        const size_t off = g % kBlockSize;
        const DataBlock& blk = *blocks_[blk_idx];
        if (!block_has_any_finite(blk)) {
            const size_t rem_in_blk = blk.count - off;
            j += rem_in_blk;
            continue;
        }
        if (row_has_finite(j)) {
            right_opt = j;
            break;
        }
        ++j;
    }

    if (left_opt && right_opt) {
        const double dl = std::abs(timestamp_at(*left_opt) - x);
        const double dr = std::abs(timestamp_at(*right_opt) - x);
        return (dl <= dr) ? left_opt : right_opt;
    }
    return left_opt ? left_opt : right_opt;
}

std::optional<size_t> TimeSeriesStore::find_nearest_sample_in_range(
    size_t channel_idx,
    size_t idx_lo,
    size_t idx_hi,
    double target_x,
    double target_y,
    double x_scale_px,
    double y_scale_px) const noexcept {
    if (channel_idx >= meta_.size() || idx_lo >= idx_hi || idx_hi > total_samples_ ||
        !std::isfinite(target_x) || !std::isfinite(target_y) ||
        !std::isfinite(x_scale_px) || !std::isfinite(y_scale_px)) {
        return std::nullopt;
    }

    std::optional<size_t> best_idx;
    long double best_d2 = std::numeric_limits<long double>::infinity();
    const auto pixel_delta = [](double value, double target, double scale) -> long double {
        if (scale == 0.0) {
            return 0.0L;
        }
        const long double delta = static_cast<long double>(value) - target;
        if (std::isinf(delta)) {
            return static_cast<long double>(value) * scale - static_cast<long double>(target) * scale;
        }
        return delta * scale;
    };
    const auto squared = [](long double value) { return value * value; };

    const size_t begin = head_offset_ + idx_lo;
    const size_t end = head_offset_ + idx_hi;
    const size_t first_block = begin / kBlockSize;
    const size_t last_block = (end - 1) / kBlockSize;
    const size_t center = (head_offset_ + std::clamp(lower_bound_ts(target_x), idx_lo, idx_hi - 1)) /
                          kBlockSize;

    auto visit = [&](size_t block_idx) {
        const DataBlock& blk = *blocks_[block_idx];
        const size_t block_base = block_idx * kBlockSize;
        const size_t first = block_idx == first_block ? begin - block_base : 0;
        const size_t last = std::min<size_t>(blk.count, end - block_base);
        const long double dx2 = squared(pixel_delta(
            std::clamp(target_x, blk.ts[first], blk.ts[last - 1]), target_x, x_scale_px));
        const bool can_improve_tie = best_idx && block_base + first - head_offset_ < *best_idx;
        if (best_idx && (dx2 > best_d2 || (dx2 == best_d2 && !can_improve_tie))) {
            return false;
        }
        const ChannelBlock& cb = blk.ch[channel_idx];
        if (cb.finite_count == 0) {
            return true;
        }
        const long double dy2 = squared(pixel_delta(
            std::clamp(target_y, cb.min_v, cb.max_v), target_y, y_scale_px));
        const long double lower_d2 = dx2 + dy2;
        if (best_idx && (lower_d2 > best_d2 || (lower_d2 == best_d2 && !can_improve_tie))) {
            return true;
        }
        for (size_t off = first; off < last; ++off) {
            const double y = cb.values[off];
            if (!std::isfinite(y)) {
                continue;
            }
            const long double d2 = squared(pixel_delta(blk.ts[off], target_x, x_scale_px)) +
                                   squared(pixel_delta(y, target_y, y_scale_px));
            const size_t idx = block_base + off - head_offset_;
            if (!best_idx || d2 < best_d2 || (d2 == best_d2 && idx < *best_idx)) {
                best_idx = idx;
                best_d2 = d2;
            }
        }
        return true;
    };

    visit(center);
    for (size_t b = center; b > first_block && visit(b - 1); --b) {
    }
    for (size_t b = center + 1; b <= last_block && visit(b); ++b) {
    }

    return best_idx;
}

std::pair<size_t, size_t> TimeSeriesStore::index_range(double x_min, double x_max) const {
    if (total_samples_ == 0 || x_max < x_min) {
        return {0, 0};
    }
    return {lower_bound_ts(x_min), upper_bound_ts(x_max)};
}

ChannelMeta& TimeSeriesStore::channel_meta(size_t idx) {
    if (meta_[idx].stats_dirty) {
        refresh_channel_stats(idx);
    }
    return meta_[idx];
}

const ChannelMeta& TimeSeriesStore::channel_meta(size_t idx) const {
    if (meta_[idx].stats_dirty) {
        refresh_channel_stats(idx);
    }
    return meta_[idx];
}

void TimeSeriesStore::set_channel_name(size_t idx, const std::string& name) {
    if (idx < meta_.size() && !name.empty()) {
        meta_[idx].name = name;
        meta_[idx].user_renamed = true;
    }
}

void TimeSeriesStore::set_all_visible(bool visible) {
    for (auto& m : meta_) {
        m.visible = visible;
    }
}

void TimeSeriesStore::apply_palette(const std::array<std::array<float, 4>, 12>& palette) {
    palette_ = palette;
    for (size_t c = 0; c < meta_.size(); ++c) {
        const auto& col = palette_[c % palette_.size()];
        std::copy(col.begin(), col.end(), meta_[c].color);
    }
}

StoreSnapshot TimeSeriesStore::create_snapshot() const {
    StoreSnapshot snap;
    snap.channel_names.reserve(meta_.size());
    for (const auto& m : meta_) {
        snap.channel_names.push_back(m.name);
    }
    snap.timestamps.reserve(total_samples_);
    snap.channels.resize(meta_.size());
    for (auto& ch_vec : snap.channels) {
        ch_vec.reserve(total_samples_);
    }

    for (size_t b = 0; b < blocks_.size(); ++b) {
        const DataBlock& blk = *blocks_[b];
        const size_t start_off = (b == 0) ? head_offset_ : 0;
        const size_t end_off = blk.count;
        for (size_t off = start_off; off < end_off; ++off) {
            snap.timestamps.push_back(blk.ts[off]);
            for (size_t c = 0; c < meta_.size(); ++c) {
                snap.channels[c].push_back(blk.ch[c].values[off]);
            }
        }
    }
    return snap;
}

ExportSnapshot TimeSeriesStore::create_export_snapshot() const {
    ExportSnapshot snap;
    snap.channel_names.reserve(meta_.size());
    for (const auto& m : meta_) {
        snap.channel_names.push_back(m.name);
    }
    snap.total_samples = total_samples_;
    snap.head_offset = head_offset_;
    snap.blocks.reserve(blocks_.size());
    for (size_t b = 0; b < blocks_.size(); ++b) {
        const auto& blk = blocks_[b];
        const bool is_last_partial = (b + 1 == blocks_.size()) && (blk->count < kBlockSize);
        if (is_last_partial) {
            snap.blocks.push_back(std::make_shared<const DataBlock>(*blk));
        } else {
            snap.blocks.push_back(blk);
        }
    }
    return snap;
}

} // namespace wavedock
