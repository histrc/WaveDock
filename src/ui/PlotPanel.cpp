#include "ui/PlotPanel.hpp"

#include "imgui.h"

#include <algorithm>
#include <cmath>
#include <cstdio>

namespace wavedock {

namespace {

bool draw_toggle_button(const char* label, bool& state, const ImVec4& active_col) {
    const bool was_active = state;
    if (was_active) {
        ImGui::PushStyleColor(ImGuiCol_Button, active_col);
        ImGui::PushStyleColor(ImGuiCol_ButtonHovered,
                              ImVec4(std::min(1.0f, active_col.x + 0.08f),
                                     std::min(1.0f, active_col.y + 0.08f),
                                     std::min(1.0f, active_col.z + 0.08f), 1.0f));
        ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(1.0f, 1.0f, 1.0f, 1.0f));
    }
    const bool clicked = ImGui::Button(label);
    if (was_active) {
        ImGui::PopStyleColor(3);
    }
    if (clicked) {
        state = !state;
    }
    return clicked;
}

} // namespace

void PlotPanel::render(TimeSeriesStore& store, ImFont* mono_font, float dpi_scale) {
    if (!ImGui::Begin("波形示波器")) {
        ImGui::End();
        return;
    }

    const float scale = std::clamp(dpi_scale, 1.0f, 3.0f);
    const ImGuiIO& io = ImGui::GetIO();

    // Keyboard shortcuts when user is not typing into a text input
    if (!io.WantTextInput) {
        if (ImGui::IsKeyPressed(ImGuiKey_Space, false)) {
            paused_ = !paused_;
        }
        if (ImGui::IsKeyPressed(ImGuiKey_F, false)) {
            follow_x_ = !follow_x_;
            pending_manual_x_limits_ = false;
        }
        if (ImGui::IsKeyPressed(ImGuiKey_A, false)) {
            auto_fit_y_ = !auto_fit_y_;
        }
        if (ImGui::IsKeyPressed(ImGuiKey_R, false)) {
            follow_x_ = true;
            auto_fit_y_ = true;
            pending_manual_x_limits_ = false;
            pending_fit_all_ = false;
        }
        if (ImGui::IsKeyPressed(ImGuiKey_S, false)) {
            snap_to_points_ = !snap_to_points_;
        }
    }

    // Toolbar
    draw_toggle_button(paused_ ? "继续 [Space]" : "暂停 [Space]",
                       paused_, ImVec4(0.86f, 0.48f, 0.08f, 1.0f));
    ImGui::SameLine(0.0f, 6.0f);

    if (draw_toggle_button("实时追踪 [F]", follow_x_, ImVec4(0.15f, 0.52f, 0.92f, 1.0f))) {
        pending_manual_x_limits_ = false;
        pending_fit_all_ = false;
    }
    ImGui::SameLine(0.0f, 6.0f);

    draw_toggle_button("自动Y轴 [A]", auto_fit_y_, ImVec4(0.15f, 0.52f, 0.92f, 1.0f));
    ImGui::SameLine(0.0f, 6.0f);

    if (ImGui::Button("复位 [R]")) {
        follow_x_ = true;
        auto_fit_y_ = true;
        pending_manual_x_limits_ = false;
        pending_fit_all_ = false;
    }
    ImGui::SameLine(0.0f, 4.0f);
    if (ImGui::Button("全览")) {
        follow_x_ = false;
        auto_fit_y_ = true;
        pending_manual_x_limits_ = false;
        pending_fit_all_ = true;
    }

    ImGui::SameLine(0.0f, 10.0f);
    constexpr double kWindowPresets[] = {1.0, 5.0, 15.0, 60.0};
    constexpr const char* kWindowLabels[] = {"1s", "5s", "15s", "60s"};
    for (int i = 0; i < 4; ++i) {
        const bool is_sel = follow_x_ && std::abs(follow_window_sec_ - kWindowPresets[i]) < 0.01;
        if (is_sel) {
            ImGui::PushStyleColor(ImGuiCol_Button, ImVec4(0.20f, 0.42f, 0.72f, 1.0f));
            ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(1.0f, 1.0f, 1.0f, 1.0f));
        }
        const bool clicked = ImGui::SmallButton(kWindowLabels[i]);
        if (is_sel) {
            ImGui::PopStyleColor(2);
        }
        if (clicked) {
            follow_window_sec_ = kWindowPresets[i];
            follow_x_ = true;
            pending_manual_x_limits_ = false;
            pending_fit_all_ = false;
        }
        ImGui::SameLine(0.0f, 3.0f);
    }

    ImGui::SameLine(0.0f, 4.0f);
    float win_f = static_cast<float>(follow_window_sec_);
    ImGui::SetNextItemWidth(76.0f * scale);
    if (ImGui::DragFloat("##WindowSec", &win_f, 0.1f, 0.05f, 3600.0f, "%.2f s",
                         ImGuiSliderFlags_Logarithmic)) {
        follow_window_sec_ = std::clamp(static_cast<double>(win_f), 0.05, 3600.0);
        pending_manual_x_limits_ = false;
    }

    ImGui::SameLine(0.0f, 10.0f);
    draw_toggle_button("锁X", lock_x_, ImVec4(0.45f, 0.36f, 0.75f, 1.0f));
    ImGui::SameLine(0.0f, 4.0f);
    draw_toggle_button("锁Y", lock_y_, ImVec4(0.45f, 0.36f, 0.75f, 1.0f));

    ImGui::SameLine(0.0f, 8.0f);
    const bool prev_cursors = show_cursors_;
    draw_toggle_button("游标 A/B", show_cursors_, ImVec4(0.08f, 0.62f, 0.46f, 1.0f));
    if (!prev_cursors && show_cursors_) {
        cursors_initialized_ = false;
    }

    ImGui::SameLine(0.0f, 4.0f);
    draw_toggle_button("吸附点 [S]", snap_to_points_, ImVec4(0.08f, 0.62f, 0.46f, 1.0f));

    ImGui::SameLine(0.0f, 4.0f);
    draw_toggle_button("数据点", show_markers_, ImVec4(0.24f, 0.48f, 0.78f, 1.0f));

    ImGui::SameLine(0.0f, 6.0f);
    ImGui::SetNextItemWidth(68.0f * scale);
    ImGui::SliderFloat("##LineScale", &line_weight_scale_, 0.6f, 2.5f, "%.1fx");
    if (ImGui::IsItemHovered()) {
        ImGui::SetTooltip("全局波形线宽倍率");
    }

    ImGui::SameLine(0.0f, 8.0f);
    if (ImGui::Button("清空")) {
        store.clear_data();
        clear_requested_ = true;
        follow_x_ = true;
        auto_fit_y_ = true;
        pending_manual_x_limits_ = false;
        pending_fit_all_ = false;
        cursors_initialized_ = false;
        timeline_drag_mode_ = TimelineDragMode::None;
    }

    ImGui::SameLine(0.0f, 8.0f);
    ImGui::TextDisabled("(?)");
    if (ImGui::IsItemHovered()) {
        ImGui::SetTooltip(
            "缩放与导航快捷键:\n"
            "• 滚轮缩放 | 鼠标悬停在 X/Y 轴刻度上滚轮可单轴独立缩放\n"
            "• Shift + 滚轮: 仅缩放 X 轴时间窗 | Ctrl + 滚轮: 仅缩放 Y 轴幅值\n"
            "• Alt + 滚轮: 在保持「实时追踪」的同时缩放实时窗口宽度\n"
            "• 右键框选区域放大 | 左键拖拽平移 (自动暂停追踪)\n"
            "• 移动鼠标或拖动 A/B 游标自动吸附最近采样点 (S 开关吸附)\n"
            "• 双击画布自适应复位 | Space 暂停采集 | F 恢复追踪 | R 一键复位");
    }

    bool has_y2 = false;
    const size_t n_ch = store.channel_count();
    for (size_t i = 0; i < n_ch; ++i) {
        const ChannelMeta& m = store.channel_meta(i);
        if (m.visible && m.y_axis == 1) {
            has_y2 = true;
            break;
        }
    }

    // Reserve geometry for plot, timeline scrubber, and optional cursor table
    const float track_h = 20.0f * scale;
    const float timeline_gap = 4.0f * scale;
    const float timeline_total_h = track_h + timeline_gap + 2.0f * scale;
    const float cursor_bar_h = show_cursors_ ? (88.0f * scale) : 0.0f;
    const ImVec2 avail = ImGui::GetContentRegionAvail();
    const float plot_w = std::max(120.0f, avail.x);
    const float plot_h = std::max(120.0f * scale, avail.y - timeline_total_h - cursor_bar_h);
    const ImVec2 plot_size(plot_w, plot_h);

    const ImVec2 plot_top = ImGui::GetCursorScreenPos();
    const ImVec2 timeline_pos(plot_top.x, plot_top.y + plot_h + timeline_gap);

    // 1. Process timeline input BEFORE BeginPlot so curve & slider stay in the exact same frame
    ImGui::SetCursorScreenPos(timeline_pos);
    handle_timeline_input(store, timeline_pos, plot_w, track_h, scale);

    // 2. Evaluate plot hover geometry against current mouse position BEFORE BeginPlot
    const bool win_hovered = ImGui::IsWindowHovered(ImGuiHoveredFlags_AllowWhenBlockedByActiveItem);
    const bool mouse_in_canvas = has_canvas_rect_ && win_hovered &&
                                 ImGui::IsMouseHoveringRect(last_canvas_min_, last_canvas_max_, false);
    const bool mouse_in_x_axis = has_canvas_rect_ && win_hovered &&
                                 io.MousePos.x >= last_canvas_min_.x &&
                                 io.MousePos.x <= last_canvas_max_.x &&
                                 io.MousePos.y > last_canvas_max_.y &&
                                 io.MousePos.y <= last_frame_max_.y;
    const bool mouse_in_y_axis = has_canvas_rect_ && win_hovered &&
                                 io.MousePos.y >= last_canvas_min_.y &&
                                 io.MousePos.y <= last_canvas_max_.y &&
                                 ((io.MousePos.x >= last_frame_min_.x && io.MousePos.x < last_canvas_min_.x) ||
                                  (has_y2 && io.MousePos.x > last_canvas_max_.x && io.MousePos.x <= last_frame_max_.x));

    const bool wheel_moved = (std::abs(io.MouseWheel) > 0.0f);
    const bool left_dragging = ImGui::IsMouseDragging(ImGuiMouseButton_Left, 1.0f);
    const bool right_dragging = ImGui::IsMouseDragging(ImGuiMouseButton_Right, 1.0f);

    if (mouse_in_canvas && !was_cursor_held_ && !timeline_active_) {
        if (follow_x_) {
            if (left_dragging || right_dragging) {
                follow_x_ = false;
            } else if (wheel_moved) {
                if (io.KeyAlt) {
                    follow_window_sec_ = std::clamp(
                        follow_window_sec_ * std::pow(0.85, static_cast<double>(io.MouseWheel)),
                        0.05, 3600.0);
                } else if (!io.KeyCtrl) {
                    follow_x_ = false;
                }
            }
        }
        if (auto_fit_y_) {
            if (right_dragging || (wheel_moved && !io.KeyShift && !io.KeyAlt)) {
                auto_fit_y_ = false;
            }
        }
    }

    if (mouse_in_x_axis && !timeline_active_) {
        if (follow_x_ && wheel_moved) {
            follow_window_sec_ = std::clamp(
                follow_window_sec_ * std::pow(0.85, static_cast<double>(io.MouseWheel)),
                0.05, 3600.0);
        } else if (follow_x_ && (left_dragging || right_dragging)) {
            follow_x_ = false;
        }
    }

    if (mouse_in_y_axis && auto_fit_y_ && (wheel_moved || left_dragging || right_dragging)) {
        auto_fit_y_ = false;
    }

    if ((mouse_in_canvas || mouse_in_x_axis || mouse_in_y_axis) &&
        ImGui::IsMouseDoubleClicked(ImGuiMouseButton_Left)) {
        auto_fit_y_ = true;
        if (mouse_in_x_axis) {
            follow_x_ = true;
            pending_manual_x_limits_ = false;
        } else if (!follow_x_ && mouse_in_canvas) {
            pending_fit_all_ = true;
            pending_manual_x_limits_ = false;
        }
    }

    ImPlotAxisFlags x_flags = ImPlotAxisFlags_None;
    ImPlotAxisFlags y1_flags = ImPlotAxisFlags_None;
    ImPlotAxisFlags y2_flags = ImPlotAxisFlags_Opposite;

    if (lock_x_) {
        x_flags |= ImPlotAxisFlags_Lock;
    }
    if (lock_y_) {
        y1_flags |= ImPlotAxisFlags_Lock;
        y2_flags |= ImPlotAxisFlags_Lock;
    }
    if (mouse_in_canvas) {
        if (follow_x_ && io.KeyAlt) {
            // Alt+Wheel in follow mode modifies live window width without zooming Y
            y1_flags |= ImPlotAxisFlags_Lock;
            y2_flags |= ImPlotAxisFlags_Lock;
        } else if (io.KeyShift && !io.KeyCtrl) {
            y1_flags |= ImPlotAxisFlags_Lock;
            y2_flags |= ImPlotAxisFlags_Lock;
        } else if (io.KeyCtrl && !io.KeyShift) {
            x_flags |= ImPlotAxisFlags_Lock;
        }
    }

    if (auto_fit_y_) {
        y1_flags |= ImPlotAxisFlags_AutoFit | ImPlotAxisFlags_RangeFit;
        y2_flags |= ImPlotAxisFlags_AutoFit | ImPlotAxisFlags_RangeFit;
    }

    // 3. Render ImPlot canvas at plot_top
    ImGui::SetCursorScreenPos(plot_top);

    bool cur_cursor_held = false;
    bool has_hover_snap = false;
    size_t snap_ch = 0;
    size_t snap_idx = 0;

    const ImPlotFlags plot_flags = snap_to_points_ ? ImPlotFlags_None : ImPlotFlags_Crosshairs;
    if (ImPlot::BeginPlot("##Oscilloscope", plot_size, plot_flags)) {
        ImPlot::SetupAxis(ImAxis_X1, "时间 (s)", x_flags);
        ImPlot::SetupAxis(ImAxis_Y1, "幅值 (Y1)", y1_flags);
        if (has_y2) {
            ImPlot::SetupAxis(ImAxis_Y2, "幅值 (Y2)", y2_flags);
        }
        ImPlot::SetupLegend(ImPlotLocation_NorthWest,
                            ImPlotLegendFlags_Horizontal | ImPlotLegendFlags_NoButtons);

        const auto [t_first, t_last] = store.time_bounds();
        if (pending_manual_x_limits_) {
            pending_manual_x_limits_ = false;
            ImPlot::SetupAxisLimits(ImAxis_X1, manual_x_min_, manual_x_max_, ImPlotCond_Always);
        } else if (pending_fit_all_) {
            pending_fit_all_ = false;
            if (!store.empty()) {
                const double span = std::max(0.05, t_last - t_first);
                ImPlot::SetupAxisLimits(ImAxis_X1, t_first, t_first + span, ImPlotCond_Always);
            }
        } else if (follow_x_) {
            double x_min = 0.0;
            double x_max = follow_window_sec_;
            if (!store.empty()) {
                if ((t_last - t_first) >= follow_window_sec_) {
                    x_max = t_last;
                    x_min = t_last - follow_window_sec_;
                } else {
                    x_min = t_first;
                    x_max = t_first + follow_window_sec_;
                }
            }
            ImPlot::SetupAxisLimits(ImAxis_X1, x_min, x_max, ImPlotCond_Always);
        } else {
            ImPlot::SetupAxisLimits(ImAxis_X1, 0.0, follow_window_sec_, ImPlotCond_Once);
        }

        ImPlot::SetupAxisLimits(ImAxis_Y1, -2.0, 2.0, ImPlotCond_Once);
        if (has_y2) {
            ImPlot::SetupAxisLimits(ImAxis_Y2, -2.0, 2.0, ImPlotCond_Once);
        }

        last_plot_limits_ = ImPlot::GetPlotLimits(ImAxis_X1, ImAxis_Y1);
        const ImVec2 canvas_pos = ImPlot::GetPlotPos();
        const ImVec2 canvas_sz = ImPlot::GetPlotSize();
        has_canvas_rect_ = true;
        last_canvas_min_ = canvas_pos;
        last_canvas_max_ = ImVec2(canvas_pos.x + canvas_sz.x, canvas_pos.y + canvas_sz.y);
        last_frame_min_ = plot_top;
        last_frame_max_ = ImVec2(plot_top.x + plot_w, plot_top.y + plot_h);

        const int pixel_width = std::max(256, static_cast<int>(canvas_sz.x));

        for (size_t i = 0; i < n_ch; ++i) {
            const ChannelMeta& m = store.channel_meta(i);
            if (!m.visible) {
                continue;
            }
            store.extract_decimated(i, last_plot_limits_.X.Min, last_plot_limits_.X.Max,
                                    pixel_width, scratch_x_, scratch_y_);
            if (scratch_x_.empty()) {
                continue;
            }

            ImPlot::SetAxes(ImAxis_X1, (has_y2 && m.y_axis == 1) ? ImAxis_Y2 : ImAxis_Y1);
            ImPlotSpec spec;
            spec.LineColor = ImVec4(m.color[0], m.color[1], m.color[2], m.color[3]);
            spec.LineWeight = m.line_weight * line_weight_scale_;
            if (show_markers_) {
                spec.Marker = ImPlotMarker_Circle;
                spec.MarkerSize = 2.5f * scale;
            }
            const std::string plot_id = m.name + "##ch_" + std::to_string(i);
            ImPlot::PlotLine(plot_id.c_str(), scratch_x_.data(), scratch_y_.data(),
                             static_cast<int>(scratch_x_.size()), spec);
        }

        if (show_cursors_) {
            if (!cursors_initialized_) {
                const double span = last_plot_limits_.X.Max - last_plot_limits_.X.Min;
                cursor_a_ = last_plot_limits_.X.Min + span * 0.30;
                cursor_b_ = last_plot_limits_.X.Min + span * 0.70;
                cursors_initialized_ = true;
            }
            bool held_a = false;
            bool held_b = false;
            ImPlot::DragLineX(0, &cursor_a_, ImVec4(0.13f, 0.83f, 0.93f, 0.95f), 1.6f,
                              ImPlotDragToolFlags_NoFit, nullptr, nullptr, &held_a);
            ImPlot::DragLineX(1, &cursor_b_, ImVec4(0.98f, 0.75f, 0.14f, 0.95f), 1.6f,
                              ImPlotDragToolFlags_NoFit, nullptr, nullptr, &held_b);
            cur_cursor_held = held_a || held_b;

            if (snap_to_points_ && !store.empty()) {
                if (const auto idx_a = store.nearest_index(cursor_a_)) {
                    cursor_a_ = store.timestamp_at(*idx_a);
                }
                if (const auto idx_b = store.nearest_index(cursor_b_)) {
                    cursor_b_ = store.timestamp_at(*idx_b);
                }
            }

            if (!store.empty()) {
                ImDrawList* dl = ImPlot::GetPlotDrawList();
                ImPlot::PushPlotClipRect();
                const ImU32 ring_col = ImGui::GetColorU32(ImGuiCol_WindowBg);
                for (size_t i = 0; i < n_ch; ++i) {
                    const ChannelMeta& m = store.channel_meta(i);
                    if (!m.visible) {
                        continue;
                    }
                    const ImAxis y_ax = (has_y2 && m.y_axis == 1) ? ImAxis_Y2 : ImAxis_Y1;
                    const ImU32 ch_col = ImGui::ColorConvertFloat4ToU32(
                        ImVec4(m.color[0], m.color[1], m.color[2], 1.0f));
                    if (const auto ya = store.sample_at(i, cursor_a_)) {
                        const ImVec2 p = ImPlot::PlotToPixels(cursor_a_, *ya, ImAxis_X1, y_ax);
                        dl->AddCircleFilled(p, 4.2f * scale, ch_col);
                        dl->AddCircle(p, 4.6f * scale, ring_col, 0, 1.3f);
                    }
                    if (const auto yb = store.sample_at(i, cursor_b_)) {
                        const ImVec2 p = ImPlot::PlotToPixels(cursor_b_, *yb, ImAxis_X1, y_ax);
                        dl->AddCircleFilled(p, 4.2f * scale, ch_col);
                        dl->AddCircle(p, 4.6f * scale, ring_col, 0, 1.3f);
                    }
                }
                ImPlot::PopPlotClipRect();
            }
        }

        const bool plot_hovered = ImPlot::IsPlotHovered();
        const bool can_hover_snap =
            snap_to_points_ && plot_hovered && !store.empty() && !cur_cursor_held &&
            !timeline_active_ &&
            !ImGui::IsMouseDown(ImGuiMouseButton_Left) &&
            !ImGui::IsMouseDown(ImGuiMouseButton_Right);

        if (can_hover_snap) {
            const ImVec2 mouse_px = io.MousePos;
            const double px_x0 = ImPlot::PixelsToPlot(mouse_px.x - 28.0f * scale, mouse_px.y, ImAxis_X1, ImAxis_Y1).x;
            const double px_x1 = ImPlot::PixelsToPlot(mouse_px.x + 28.0f * scale, mouse_px.y, ImAxis_X1, ImAxis_Y1).x;
            const double x_lo = std::min(px_x0, px_x1);
            const double x_hi = std::max(px_x0, px_x1);
            const double mouse_x = ImPlot::GetPlotMousePos(ImAxis_X1, ImAxis_Y1).x;

            const auto [idx_lo, idx_hi] = store.index_range(x_lo, x_hi);
            const auto nearest_opt = store.nearest_index(mouse_x);

            float best_dist2 = 0.0f;
            ImVec2 snap_pt_px(0.0f, 0.0f);

            auto test_candidate = [&](size_t ch, size_t idx) {
                const double y = store.value_at(ch, idx);
                if (!std::isfinite(y)) {
                    return;
                }
                const ImAxis y_ax = (has_y2 && store.channel_meta(ch).y_axis == 1) ? ImAxis_Y2 : ImAxis_Y1;
                const ImVec2 pt_px = ImPlot::PlotToPixels(store.timestamp_at(idx), y, ImAxis_X1, y_ax);
                const float dx = pt_px.x - mouse_px.x;
                const float dy = pt_px.y - mouse_px.y;
                const float d2 = dx * dx + dy * dy;
                if (!has_hover_snap || d2 < best_dist2) {
                    has_hover_snap = true;
                    best_dist2 = d2;
                    snap_ch = ch;
                    snap_idx = idx;
                    snap_pt_px = pt_px;
                }
            };

            for (size_t i = 0; i < n_ch; ++i) {
                if (!store.channel_meta(i).visible) {
                    continue;
                }
                if (nearest_opt) {
                    test_candidate(i, *nearest_opt);
                }
                if (idx_hi > idx_lo) {
                    const size_t cnt = idx_hi - idx_lo;
                    if (cnt <= 256) {
                        for (size_t k = idx_lo; k < idx_hi; ++k) {
                            test_candidate(i, k);
                        }
                    } else {
                        constexpr size_t kBuckets = 64;
                        for (size_t b = 0; b < kBuckets; ++b) {
                            const size_t b0 = idx_lo + (b * cnt) / kBuckets;
                            const size_t b1 = idx_lo + ((b + 1) * cnt) / kBuckets;
                            bool found = false;
                            size_t min_k = b0;
                            size_t max_k = b0;
                            double min_v = 0.0;
                            double max_v = 0.0;
                            for (size_t k = b0; k < b1; ++k) {
                                const double v = store.value_at(i, k);
                                if (!std::isfinite(v)) {
                                    continue;
                                }
                                if (!found) {
                                    found = true;
                                    min_k = max_k = k;
                                    min_v = max_v = v;
                                } else {
                                    if (v < min_v) {
                                        min_v = v;
                                        min_k = k;
                                    }
                                    if (v > max_v) {
                                        max_v = v;
                                        max_k = k;
                                    }
                                }
                            }
                            if (found) {
                                test_candidate(i, min_k);
                                if (max_k != min_k) {
                                    test_candidate(i, max_k);
                                }
                            }
                        }
                    }
                }
            }

            if (has_hover_snap) {
                ImDrawList* dl = ImPlot::GetPlotDrawList();
                ImPlot::PushPlotClipRect();

                ImVec4 guide_v4 = ImGui::GetStyleColorVec4(ImGuiCol_TextDisabled);
                guide_v4.w = 0.45f;
                const ImU32 guide_col = ImGui::ColorConvertFloat4ToU32(guide_v4);
                dl->AddLine(ImVec2(snap_pt_px.x, canvas_pos.y),
                            ImVec2(snap_pt_px.x, canvas_pos.y + canvas_sz.y), guide_col, 1.0f);
                dl->AddLine(ImVec2(canvas_pos.x, snap_pt_px.y),
                            ImVec2(canvas_pos.x + canvas_sz.x, snap_pt_px.y), guide_col, 1.0f);

                const ImU32 ring_col = ImGui::GetColorU32(ImGuiCol_WindowBg);
                const double t_snap = store.timestamp_at(snap_idx);
                for (size_t i = 0; i < n_ch; ++i) {
                    if (i == snap_ch) {
                        continue;
                    }
                    const ChannelMeta& m = store.channel_meta(i);
                    if (!m.visible) {
                        continue;
                    }
                    const double y = store.value_at(i, snap_idx);
                    if (!std::isfinite(y)) {
                        continue;
                    }
                    const ImAxis y_ax = (has_y2 && m.y_axis == 1) ? ImAxis_Y2 : ImAxis_Y1;
                    const ImVec2 pt = ImPlot::PlotToPixels(t_snap, y, ImAxis_X1, y_ax);
                    const ImU32 ch_col = ImGui::ColorConvertFloat4ToU32(
                        ImVec4(m.color[0], m.color[1], m.color[2], 0.90f));
                    dl->AddCircleFilled(pt, 3.5f * scale, ch_col);
                    dl->AddCircle(pt, 4.0f * scale, ring_col, 0, 1.1f);
                }

                const ChannelMeta& pm = store.channel_meta(snap_ch);
                const ImU32 halo_col = ImGui::ColorConvertFloat4ToU32(
                    ImVec4(pm.color[0], pm.color[1], pm.color[2], 0.35f));
                const ImU32 core_col = ImGui::ColorConvertFloat4ToU32(
                    ImVec4(pm.color[0], pm.color[1], pm.color[2], 1.0f));
                dl->AddCircleFilled(snap_pt_px, 8.5f * scale, halo_col);
                dl->AddCircle(snap_pt_px, 5.2f * scale, IM_COL32(255, 255, 255, 235), 0, 1.6f);
                dl->AddCircleFilled(snap_pt_px, 3.6f * scale, core_col);

                ImPlot::PopPlotClipRect();
            }
        }

        ImPlot::EndPlot();
    }

    was_cursor_held_ = cur_cursor_held;

    if (has_hover_snap) {
        ImGui::BeginTooltip();
        if (mono_font) {
            ImGui::PushFont(mono_font);
        }
        ImGui::Text("t = %.5f s  (#%zu)", store.timestamp_at(snap_idx), snap_idx);
        ImGui::Separator();
        for (size_t i = 0; i < n_ch; ++i) {
            const ChannelMeta& m = store.channel_meta(i);
            if (!m.visible) {
                continue;
            }
            const double y = store.value_at(i, snap_idx);
            if (!std::isfinite(y)) {
                continue;
            }
            const ImVec4 col(m.color[0], m.color[1], m.color[2], 1.0f);
            if (i == snap_ch) {
                ImGui::TextColored(col, "> %s: %.6g", m.name.c_str(), y);
            } else {
                ImGui::TextColored(col, "  %s: %.6g", m.name.c_str(), y);
            }
        }
        if (mono_font) {
            ImGui::PopFont();
        }
        ImGui::EndTooltip();
    }

    // 4. Draw timeline thumb visuals synchronized with current frame's last_plot_limits_
    draw_timeline_visuals(store, timeline_pos, plot_w, track_h, scale);

    // Advance cursor cleanly below the timeline bar so parent bounds stay valid
    ImGui::SetCursorScreenPos(ImVec2(plot_top.x, timeline_pos.y + track_h + 2.0f * scale));
    if (show_cursors_) {
        if (ImGui::BeginChild("##CursorReadout", ImVec2(0.0f, 0.0f), ImGuiChildFlags_Borders)) {
            if (mono_font) {
                ImGui::PushFont(mono_font);
            }
            const double dt = cursor_b_ - cursor_a_;
            const double abs_dt = std::abs(dt);
            const double freq = (abs_dt > 1e-9) ? (1.0 / abs_dt) : 0.0;
            ImGui::TextColored(ImVec4(0.13f, 0.83f, 0.93f, 1.0f), "A=%.4fs", cursor_a_);
            ImGui::SameLine(0.0f, 14.0f);
            ImGui::TextColored(ImVec4(0.98f, 0.75f, 0.14f, 1.0f), "B=%.4fs", cursor_b_);
            ImGui::SameLine(0.0f, 14.0f);
            ImGui::Text("Δt=%.4fs  |  Freq=%.2f Hz", dt, freq);

            const double r_min = std::min(cursor_a_, cursor_b_);
            const double r_max = std::max(cursor_a_, cursor_b_);

            if (ImGui::BeginTable("##CursorChTable", 6,
                                  ImGuiTableFlags_RowBg | ImGuiTableFlags_ScrollY | ImGuiTableFlags_SizingStretchProp)) {
                ImGui::TableSetupColumn("通道");
                ImGui::TableSetupColumn("Y(A)");
                ImGui::TableSetupColumn("Y(B)");
                ImGui::TableSetupColumn("ΔY");
                ImGui::TableSetupColumn("区间 Min / Max");
                ImGui::TableSetupColumn("区间 RMS");
                ImGui::TableHeadersRow();

                for (size_t i = 0; i < n_ch; ++i) {
                    const ChannelMeta& m = store.channel_meta(i);
                    if (!m.visible) {
                        continue;
                    }
                    const auto ya = store.sample_at(i, cursor_a_);
                    const auto yb = store.sample_at(i, cursor_b_);
                    const RangeStats stats = store.compute_range_stats(i, r_min, r_max);

                    ImGui::TableNextRow();
                    ImGui::TableSetColumnIndex(0);
                    ImGui::TextColored(ImVec4(m.color[0], m.color[1], m.color[2], 1.0f), "%s", m.name.c_str());

                    ImGui::TableSetColumnIndex(1);
                    if (ya) ImGui::Text("%.4g", *ya); else ImGui::TextDisabled("---");

                    ImGui::TableSetColumnIndex(2);
                    if (yb) ImGui::Text("%.4g", *yb); else ImGui::TextDisabled("---");

                    ImGui::TableSetColumnIndex(3);
                    if (ya && yb) ImGui::Text("%.4g", *yb - *ya); else ImGui::TextDisabled("---");

                    ImGui::TableSetColumnIndex(4);
                    if (stats.valid) {
                        ImGui::Text("%.4g / %.4g", stats.min, stats.max);
                    } else {
                        ImGui::TextDisabled("---");
                    }

                    ImGui::TableSetColumnIndex(5);
                    if (stats.valid) {
                        ImGui::Text("%.4g", stats.rms);
                    } else {
                        ImGui::TextDisabled("---");
                    }
                }
                ImGui::EndTable();
            }

            if (mono_font) {
                ImGui::PopFont();
            }
        }
        ImGui::EndChild();
    } else {
        ImGui::Dummy(ImVec2(0.0f, 0.0f));
    }

    ImGui::End();
}

void PlotPanel::handle_timeline_input(const TimeSeriesStore& store,
                                      const ImVec2& bar_pos,
                                      float bar_w,
                                      float track_h,
                                      float dpi_scale) {
    const float min_thumb_w = 24.0f * dpi_scale;
    const float handle_hit_w = 8.0f * dpi_scale;
    constexpr double kDesiredMinSpan = 0.005;

    ImGui::InvisibleButton("##TimelineScrubber", ImVec2(bar_w, track_h));
    timeline_hovered_ = ImGui::IsItemHovered();
    timeline_active_ = ImGui::IsItemActive();
    const bool activated = ImGui::IsItemActivated();

    const auto [t_first, t_last] = store.time_bounds();
    if (store.empty() || t_last <= t_first + 1e-9) {
        timeline_drag_mode_ = TimelineDragMode::None;
        return;
    }

    const double total_span = t_last - t_first;
    const double eff_min_span = std::min(kDesiredMinSpan, total_span);

    const double cur_x_min = pending_manual_x_limits_ ? manual_x_min_ : last_plot_limits_.X.Min;
    const double cur_x_max = pending_manual_x_limits_ ? manual_x_max_ : last_plot_limits_.X.Max;

    const double norm_lo = std::clamp((cur_x_min - t_first) / total_span, 0.0, 1.0);
    const double norm_hi = std::clamp((cur_x_max - t_first) / total_span, norm_lo, 1.0);

    const float p0x = bar_pos.x;
    const float p1x = bar_pos.x + bar_w;
    float thumb_x0 = p0x + static_cast<float>(norm_lo) * bar_w;
    float thumb_x1 = p0x + static_cast<float>(norm_hi) * bar_w;
    if (thumb_x1 - thumb_x0 < min_thumb_w) {
        const float mid = 0.5f * (thumb_x0 + thumb_x1);
        thumb_x0 = std::clamp(mid - min_thumb_w * 0.5f, p0x, std::max(p0x, p1x - min_thumb_w));
        thumb_x1 = std::min(p1x, thumb_x0 + min_thumb_w);
    }

    const float mouse_x = ImGui::GetIO().MousePos.x;
    const bool in_thumb = (mouse_x >= thumb_x0 && mouse_x <= thumb_x1);
    const bool in_left_handle = in_thumb && (mouse_x <= thumb_x0 + handle_hit_w);
    const bool in_right_handle = in_thumb && (mouse_x >= thumb_x1 - handle_hit_w);

    if (timeline_hovered_ || timeline_active_) {
        if (timeline_drag_mode_ == TimelineDragMode::ResizeLeft ||
            timeline_drag_mode_ == TimelineDragMode::ResizeRight ||
            (!timeline_active_ && (in_left_handle || in_right_handle))) {
            ImGui::SetMouseCursor(ImGuiMouseCursor_ResizeEW);
        } else if (timeline_drag_mode_ == TimelineDragMode::Pan || (!timeline_active_ && in_thumb)) {
            ImGui::SetMouseCursor(ImGuiMouseCursor_Hand);
        }
    }

    if (timeline_hovered_) {
        ImGui::SetTooltip(
            "拖动滑块浏览历史波形 | 拖动左右边缘缩放时间轴 | 点击空白处快速跳转 | 双击恢复实时追踪");
    }

    if (timeline_hovered_ && ImGui::IsMouseDoubleClicked(ImGuiMouseButton_Left)) {
        follow_x_ = true;
        pending_manual_x_limits_ = false;
        timeline_drag_mode_ = TimelineDragMode::None;
        return;
    }

    if (activated) {
        drag_start_mouse_x_ = static_cast<double>(mouse_x);
        const double max_start = std::max(t_first, t_last - eff_min_span);
        double clamped_min = std::clamp(cur_x_min, t_first, max_start);
        double clamped_max = std::clamp(cur_x_max, std::min(t_last, clamped_min + eff_min_span), t_last);

        if (in_left_handle) {
            timeline_drag_mode_ = TimelineDragMode::ResizeLeft;
            drag_start_x_min_ = clamped_min;
            drag_start_x_max_ = clamped_max;
        } else if (in_right_handle) {
            timeline_drag_mode_ = TimelineDragMode::ResizeRight;
            drag_start_x_min_ = clamped_min;
            drag_start_x_max_ = clamped_max;
        } else if (in_thumb) {
            timeline_drag_mode_ = TimelineDragMode::Pan;
            drag_start_x_min_ = clamped_min;
            drag_start_x_max_ = clamped_max;
        } else {
            const double click_norm = std::clamp(static_cast<double>(mouse_x - p0x) / std::max(1.0f, bar_w), 0.0, 1.0);
            const double t_click = t_first + click_norm * total_span;
            const double span = std::clamp(cur_x_max - cur_x_min, eff_min_span, total_span);
            double new_min = std::clamp(t_click - span * 0.5, t_first, std::max(t_first, t_last - span));
            double new_max = std::min(t_last, new_min + span);
            drag_start_x_min_ = new_min;
            drag_start_x_max_ = new_max;
            manual_x_min_ = new_min;
            manual_x_max_ = new_max;
            follow_x_ = false;
            pending_manual_x_limits_ = true;
            timeline_drag_mode_ = TimelineDragMode::Pan;
        }
    }

    if (timeline_active_ && timeline_drag_mode_ != TimelineDragMode::None &&
        ImGui::IsMouseDragging(ImGuiMouseButton_Left, 0.5f)) {
        const double delta_t = (static_cast<double>(mouse_x) - drag_start_mouse_x_) /
                               std::max(1.0, static_cast<double>(bar_w)) * total_span;

        if (timeline_drag_mode_ == TimelineDragMode::Pan) {
            const double span = std::clamp(drag_start_x_max_ - drag_start_x_min_, eff_min_span, total_span);
            const double max_start = std::max(t_first, t_last - span);
            const double new_min = std::clamp(drag_start_x_min_ + delta_t, t_first, max_start);
            manual_x_min_ = new_min;
            manual_x_max_ = std::min(t_last, new_min + span);
        } else if (timeline_drag_mode_ == TimelineDragMode::ResizeLeft) {
            if (drag_start_x_max_ < t_first + eff_min_span) {
                timeline_drag_mode_ = TimelineDragMode::None;
                return;
            }
            const double anchor_max = std::min(t_last, drag_start_x_max_);
            const double hi = std::max(t_first, anchor_max - eff_min_span);
            const double new_min = std::clamp(drag_start_x_min_ + delta_t, std::min(t_first, hi), hi);
            manual_x_min_ = new_min;
            manual_x_max_ = anchor_max;
            follow_window_sec_ = std::clamp(manual_x_max_ - manual_x_min_, 0.05, 3600.0);
        } else if (timeline_drag_mode_ == TimelineDragMode::ResizeRight) {
            if (drag_start_x_min_ > t_last - eff_min_span) {
                timeline_drag_mode_ = TimelineDragMode::None;
                return;
            }
            const double anchor_min = std::max(t_first, drag_start_x_min_);
            const double lo = std::min(t_last, anchor_min + eff_min_span);
            const double new_max = std::clamp(drag_start_x_max_ + delta_t, lo, std::max(lo, t_last));
            manual_x_min_ = anchor_min;
            manual_x_max_ = new_max;
            follow_window_sec_ = std::clamp(manual_x_max_ - manual_x_min_, 0.05, 3600.0);
        }
        follow_x_ = false;
        pending_manual_x_limits_ = true;
    }

    if (!timeline_active_) {
        timeline_drag_mode_ = TimelineDragMode::None;
    }
}

void PlotPanel::draw_timeline_visuals(const TimeSeriesStore& store,
                                      const ImVec2& bar_pos,
                                      float bar_w,
                                      float track_h,
                                      float dpi_scale) const {
    const float min_thumb_w = 24.0f * dpi_scale;
    const ImVec2 p0 = bar_pos;
    const ImVec2 p1(bar_pos.x + bar_w, bar_pos.y + track_h);

    ImDrawList* dl = ImGui::GetWindowDrawList();
    const ImU32 track_bg = ImGui::GetColorU32(ImGuiCol_FrameBg);
    const ImU32 track_border = ImGui::GetColorU32(ImGuiCol_Border);
    const ImU32 text_muted = ImGui::GetColorU32(ImGuiCol_TextDisabled);
    const ImU32 text_col = ImGui::GetColorU32(ImGuiCol_Text);

    dl->AddRectFilled(p0, p1, track_bg, 4.0f * dpi_scale);
    dl->AddRect(p0, p1, track_border, 4.0f * dpi_scale);

    const auto [t_first, t_last] = store.time_bounds();
    if (store.empty() || t_last <= t_first + 1e-9) {
        const char* hint = "时间轴滑条 (等待数据...)";
        const ImVec2 ts = ImGui::CalcTextSize(hint);
        dl->AddText(ImVec2(p0.x + (bar_w - ts.x) * 0.5f, p0.y + (track_h - ts.y) * 0.5f),
                    text_muted, hint);
        return;
    }

    const double total_span = t_last - t_first;
    const double draw_min = last_plot_limits_.X.Min;
    const double draw_max = last_plot_limits_.X.Max;
    const double draw_lo = std::clamp((draw_min - t_first) / total_span, 0.0, 1.0);
    const double draw_hi = std::clamp((draw_max - t_first) / total_span, draw_lo, 1.0);

    float dx0 = p0.x + static_cast<float>(draw_lo) * bar_w;
    float dx1 = p0.x + static_cast<float>(draw_hi) * bar_w;
    if (dx1 - dx0 < min_thumb_w) {
        const float mid = 0.5f * (dx0 + dx1);
        dx0 = std::clamp(mid - min_thumb_w * 0.5f, p0.x, std::max(p0.x, p1.x - min_thumb_w));
        dx1 = std::min(p1.x, dx0 + min_thumb_w);
    }

    const ImU32 thumb_fill = timeline_active_
        ? IM_COL32(59, 130, 246, 170)
        : (timeline_hovered_ ? IM_COL32(59, 130, 246, 135) : IM_COL32(59, 130, 246, 100));
    const ImU32 thumb_border = follow_x_ ? IM_COL32(56, 189, 248, 220) : IM_COL32(96, 165, 250, 230);

    dl->AddRectFilled(ImVec2(dx0, p0.y + 1.0f), ImVec2(dx1, p1.y - 1.0f), thumb_fill, 3.0f * dpi_scale);
    dl->AddRect(ImVec2(dx0, p0.y + 1.0f), ImVec2(dx1, p1.y - 1.0f), thumb_border, 3.0f * dpi_scale, 0, 1.2f);

    const ImU32 grip_col = IM_COL32(230, 237, 243, 210);
    const float grip_pad = 4.0f * dpi_scale;
    const float grip_v = 5.0f * dpi_scale;
    dl->AddLine(ImVec2(dx0 + grip_pad, p0.y + grip_v), ImVec2(dx0 + grip_pad, p1.y - grip_v), grip_col, 1.5f);
    dl->AddLine(ImVec2(dx1 - grip_pad, p0.y + grip_v), ImVec2(dx1 - grip_pad, p1.y - grip_v), grip_col, 1.5f);

    if (bar_w > 240.0f * dpi_scale) {
        char left_lbl[32];
        char right_lbl[32];
        char mid_lbl[48];
        std::snprintf(left_lbl, sizeof(left_lbl), "%.2fs", t_first);
        std::snprintf(right_lbl, sizeof(right_lbl), "%.2fs", t_last);
        std::snprintf(mid_lbl, sizeof(mid_lbl), "视图: %.2fs - %.2fs (宽 %.2fs)",
                      draw_min, draw_max, std::max(0.0, draw_max - draw_min));

        const ImVec2 lsz = ImGui::CalcTextSize(left_lbl);
        const ImVec2 rsz = ImGui::CalcTextSize(right_lbl);
        const ImVec2 msz = ImGui::CalcTextSize(mid_lbl);
        const float ty = p0.y + (track_h - msz.y) * 0.5f;

        dl->AddText(ImVec2(p0.x + 8.0f * dpi_scale, ty), text_muted, left_lbl);
        dl->AddText(ImVec2(p1.x - rsz.x - 8.0f * dpi_scale, ty), text_muted, right_lbl);
        if (bar_w > lsz.x + rsz.x + msz.x + 48.0f * dpi_scale) {
            dl->AddText(ImVec2(p0.x + (bar_w - msz.x) * 0.5f, ty), text_col, mid_lbl);
        }
    }
}

} // namespace wavedock
