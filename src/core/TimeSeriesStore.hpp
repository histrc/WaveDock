#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <deque>
#include <optional>
#include <string>
#include <unordered_map>
#include <utility>
#include <vector>

namespace wavedock {

inline constexpr size_t kMaxChannels = 64;

struct ChannelMeta {
    std::string protocol_key;
    std::string name;
    float color[4] = {0.22f, 0.78f, 0.98f, 1.0f};
    bool visible = true;
    float line_weight = 1.75f;
    int y_axis = 0; // 0 = Y1 (left), 1 = Y2 (right)
    bool user_renamed = false;

    mutable double latest = 0.0;
    mutable double min_val = 0.0;
    mutable double max_val = 0.0;
    mutable double avg_val = 0.0;
    mutable uint64_t sample_count = 0;
    mutable bool has_data = false;
    mutable bool stats_dirty = false;
};

struct RangeStats {
    size_t count = 0;
    double min = 0.0;
    double max = 0.0;
    double mean = 0.0;
    double rms = 0.0;
    bool valid = false;
};

struct StoreSnapshot {
    std::vector<std::string> channel_names;
    std::vector<double> timestamps;
    std::vector<std::vector<double>> channels;
};

/**
 * Chunked block-ring time-series buffer with O(1) eviction,
 * overflow-free block summaries, stable KeyValue channel identity,
 * and segment-aware Min-Max envelope decimation.
 */
class TimeSeriesStore {
public:
    static constexpr size_t kBlockSize = 1024;

    explicit TimeSeriesStore(size_t max_points = 500000);

    void append_frame(double timestamp_sec,
                      const std::vector<double>& values,
                      const std::vector<std::string>& names = {});

    void append_keyed_frame(double timestamp_sec,
                            const std::vector<std::string>& keys,
                            const std::vector<double>& values);

    void append_gap(double timestamp_sec);

    void clear_data();
    void clear_all();

    void set_max_points(size_t max_points);
    size_t max_points() const noexcept { return max_points_; }

    size_t size() const noexcept { return total_samples_; }
    bool empty() const noexcept { return total_samples_ == 0; }
    size_t channel_count() const noexcept { return meta_.size(); }

    double timestamp_at(size_t logical_idx) const noexcept;
    double value_at(size_t channel_idx, size_t logical_idx) const noexcept;

    std::pair<double, double> time_bounds() const noexcept;

    void extract_decimated(size_t channel_idx,
                           double x_min,
                           double x_max,
                           int pixel_width,
                           std::vector<double>& out_x,
                           std::vector<double>& out_y) const;

    RangeStats compute_range_stats(size_t channel_idx, double x_min, double x_max) const;
    std::optional<double> sample_at(size_t channel_idx, double x) const;
    std::optional<size_t> nearest_index(double x) const;
    std::pair<size_t, size_t> index_range(double x_min, double x_max) const;

    ChannelMeta& channel_meta(size_t idx);
    const ChannelMeta& channel_meta(size_t idx) const;

    void set_channel_name(size_t idx, const std::string& name);
    void set_all_visible(bool visible);
    void apply_palette(const std::array<std::array<float, 4>, 12>& palette);

    StoreSnapshot create_snapshot() const;

private:
    struct ChannelBlock {
        std::array<double, kBlockSize> values{};
        uint16_t finite_count = 0;
        bool has_nan = false;
        uint16_t min_off = 0;
        uint16_t max_off = 0;
        double min_v = 0.0;
        double max_v = 0.0;
        double mean_v = 0.0;
        double scale = 0.0;
        double sum_sq_scaled = 0.0;
    };

    struct DataBlock {
        uint16_t count = 0;
        std::array<double, kBlockSize> ts{};
        std::vector<ChannelBlock> ch;
    };

    void ensure_channels(size_t num_channels);
    void append_row_values(double timestamp_sec, const std::vector<double>& padded_values);
    void evict_excess();
    void refresh_channel_stats(size_t ch_idx) const;
    size_t lower_bound_ts(double x) const noexcept;
    size_t upper_bound_ts(double x) const noexcept;

    size_t max_points_ = 500000;
    size_t head_offset_ = 0;
    size_t total_samples_ = 0;
    std::deque<DataBlock> blocks_;
    mutable std::vector<ChannelMeta> meta_;
    std::unordered_map<std::string, size_t> key_to_channel_;
    std::array<std::array<float, 4>, 12> palette_{};
};

} // namespace wavedock
