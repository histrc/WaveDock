#pragma once

#include "core/TimeSeriesStore.hpp"
#include "implot.h"

#include <vector>

struct ImFont;

namespace wavedock {

class PlotPanel {
public:
    void render(TimeSeriesStore& store, ImFont* mono_font, float dpi_scale = 1.0f);

    bool is_paused() const noexcept { return paused_; }
    void set_paused(bool paused) noexcept { paused_ = paused; }

    bool is_following() const noexcept { return follow_x_; }
    void set_following(bool follow) noexcept { follow_x_ = follow; }

    bool show_cursors() const noexcept { return show_cursors_; }
    void set_show_cursors(bool show) noexcept { show_cursors_ = show; }

    bool snap_to_points() const noexcept { return snap_to_points_; }
    void set_snap_to_points(bool snap) noexcept { snap_to_points_ = snap; }

    bool consume_clear_requested() noexcept {
        const bool r = clear_requested_;
        clear_requested_ = false;
        return r;
    }

private:
    enum class TimelineDragMode { None, Pan, ResizeLeft, ResizeRight };

    void handle_timeline_input(const TimeSeriesStore& store,
                               const ImVec2& bar_pos,
                               float bar_w,
                               float track_h,
                               float dpi_scale);
    void draw_timeline_visuals(const TimeSeriesStore& store,
                               const ImVec2& bar_pos,
                               float bar_w,
                               float track_h,
                               float dpi_scale) const;

    bool paused_ = false;
    bool follow_x_ = true;
    bool auto_fit_y_ = true;
    double follow_window_sec_ = 10.0;
    bool clear_requested_ = false;

    TimelineDragMode timeline_drag_mode_ = TimelineDragMode::None;
    bool timeline_hovered_ = false;
    bool timeline_active_ = false;
    double drag_start_mouse_x_ = 0.0;
    double drag_start_x_min_ = 0.0;
    double drag_start_x_max_ = 0.0;
    bool pending_manual_x_limits_ = false;
    double manual_x_min_ = 0.0;
    double manual_x_max_ = 10.0;

    bool lock_x_ = false;
    bool lock_y_ = false;
    bool show_cursors_ = false;
    bool snap_to_points_ = true;
    bool cursors_initialized_ = false;
    double cursor_a_ = 0.0;
    double cursor_b_ = 0.0;

    bool show_markers_ = false;
    float line_weight_scale_ = 1.0f;

    bool has_canvas_rect_ = false;
    ImVec2 last_canvas_min_{0.0f, 0.0f};
    ImVec2 last_canvas_max_{0.0f, 0.0f};
    ImVec2 last_frame_min_{0.0f, 0.0f};
    ImVec2 last_frame_max_{0.0f, 0.0f};
    bool was_cursor_held_ = false;
    bool pending_fit_all_ = false;

    ImPlotRect last_plot_limits_{0.0, 10.0, -1.0, 1.0};
    std::vector<double> scratch_x_;
    std::vector<double> scratch_y_;
};

} // namespace wavedock
