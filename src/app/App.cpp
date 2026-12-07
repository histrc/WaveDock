#include "app/App.hpp"

#include "imgui.h"
#include "imgui_internal.h"

#include <algorithm>
#include <filesystem>

namespace wavedock {

App::App(HWND hwnd, float dpi_scale, ThemeFonts fonts)
    : hwnd_(hwnd),
      dpi_scale_(dpi_scale),
      fonts_(fonts),
      metric_window_start_(std::chrono::steady_clock::now()) {
    top_bar_.refresh_port_list();
    store_.apply_palette(theme_waveform_palette(dark_mode_));

    const ImGuiIO& io = ImGui::GetIO();
    if (!io.IniFilename || !std::filesystem::exists(io.IniFilename)) {
        needs_layout_reset_ = true;
    }

    terminal_panel_.append_system(
        "WaveDock 已就绪 — 请选择串口连接，或点击顶部「模拟信号」立即测试波形缩放与游标测量。");
}

void App::on_dpi_changed(float dpi_scale, ThemeFonts fonts) {
    dpi_scale_ = dpi_scale;
    fonts_ = fonts;
}

void App::enable_smoke_test_mode() {
    simulator_active_ = true;
    simulator_.reset();
    simulator_.set_sample_rate(top_bar_.selected_sim_rate_hz());
    plot_panel_.set_show_cursors(true);

    // Pre-populate a tiny 2ms initial batch first (tests tiny <5ms timeline span clamping on frame 0)
    const std::vector<uint8_t> init_bytes =
        simulator_.generate_samples(3, parser_.protocol());
    batch_frames_.clear();
    parser_.feed(init_bytes, [&](const ParsedFrame& frame) {
        batch_frames_.push_back(frame);
    });

    if (!batch_frames_.empty()) {
        capture_started_ = true;
        capture_start_ = std::chrono::steady_clock::now();
        sim_time_base_ = 0.0;
        sim_anchor_sample_ = 0;
        has_sim_anchor_ = true;
        const double dt = 1.0 / static_cast<double>(simulator_.sample_rate());
        for (size_t i = 0; i < batch_frames_.size(); ++i) {
            const double t = static_cast<double>(i) * dt;
            ingest_parsed_frame(t, batch_frames_[i]);
            last_sample_time_sec_ = t;
        }
    }
}

void App::step_smoke_test_frame(int frame_idx) {
    if (frame_idx == 2 && store_.channel_count() > 2) {
        store_.channel_meta(2).y_axis = 1;
    } else if (frame_idx == 4) {
        plot_panel_.set_following(false);
    } else if (frame_idx == 7) {
        plot_panel_.set_following(true);
    }
}

void App::begin_discontinuity(bool reset_parser) {
    if (reset_parser) {
        parser_.notify_discontinuity();
    }
    if (!store_.empty()) {
        pending_gap_break_ = true;
    }
}

void App::ingest_parsed_frame(double timestamp_sec, const ParsedFrame& frame) {
    if (frame.is_keyed) {
        store_.append_keyed_frame(timestamp_sec, frame.names, frame.values);
    } else {
        store_.append_frame(timestamp_sec, frame.values, frame.names);
    }
}

void App::send_bytes(std::span<const uint8_t> bytes) {
    if (bytes.empty()) {
        return;
    }
    if (serial_.is_open()) {
        std::string err;
        if (!serial_.write(bytes, &err)) {
            status_msg_ = err;
            terminal_panel_.append_system(err, true);
            return;
        }
        status_msg_.clear();
        terminal_panel_.append_tx(bytes);
    } else if (simulator_active_) {
        terminal_panel_.append_tx(bytes);
        terminal_panel_.append_system("模拟模式下已回显发送指令（未连接物理串口）。");
    } else {
        terminal_panel_.append_system("发送失败：串口未连接。", true);
    }
}

void App::update_metrics(size_t new_rx_bytes, size_t new_frames) {
    metric_rx_bytes_ += new_rx_bytes;
    metric_frames_ += new_frames;

    const auto now = std::chrono::steady_clock::now();
    const double elapsed = std::chrono::duration<double>(now - metric_window_start_).count();
    if (elapsed >= 0.25) {
        rx_kbps_ = (static_cast<double>(metric_rx_bytes_) / 1024.0) / elapsed;
        sample_hz_ = static_cast<double>(metric_frames_) / elapsed;
        metric_rx_bytes_ = 0;
        metric_frames_ = 0;
        metric_window_start_ = now;
    }
}

void App::tick() {
    if (store_.empty() && capture_started_) {
        capture_started_ = false;
        has_prev_arrival_ = false;
        has_sim_anchor_ = false;
        last_sample_time_sec_ = 0.0;
        prev_arrival_sec_ = 0.0;
        sim_time_base_ = 0.0;
        pending_gap_break_ = false;
    }

    const bool is_paused = plot_panel_.is_paused();
    if (simulator_active_) {
        simulator_.set_paused(is_paused);
    }
    if (is_paused && !was_paused_) {
        begin_discontinuity(false);
    }
    was_paused_ = is_paused;

    const bool session_active = serial_.is_open() || simulator_active_;
    terminal_panel_.tick_timed_send(session_active, [this](std::span<const uint8_t> bytes) {
        send_bytes(bytes);
    });

    size_t rx_bytes_tick = 0;
    size_t decoded_frames = 0;

    // Drain serial events even if open_ just flipped to false so trailing RX data is preserved.
    serial_events_.clear();
    serial_.drain_events(serial_events_);
    for (const SerialEvent& ev : serial_events_) {
        switch (ev.kind) {
        case SerialEvent::Kind::Data: {
            rx_bytes_tick += ev.bytes.size();
            terminal_panel_.append_rx(ev.bytes);

            batch_frames_.clear();
            parser_.feed(ev.bytes, [&](const ParsedFrame& frame) {
                batch_frames_.push_back(frame);
            });
            decoded_frames += batch_frames_.size();

            if (!batch_frames_.empty() && !is_paused) {
                if (!capture_started_) {
                    capture_started_ = true;
                    capture_start_ = ev.arrival_time;
                    last_sample_time_sec_ = 0.0;
                    prev_arrival_sec_ = 0.0;
                    has_prev_arrival_ = false;
                    has_sim_anchor_ = false;
                }
                const double arr_sec = std::max(
                    0.0, std::chrono::duration<double>(ev.arrival_time - capture_start_).count());

                double t_start = store_.empty() ? 0.0 : last_sample_time_sec_;
                if (has_prev_arrival_ && prev_arrival_sec_ > t_start) {
                    t_start = prev_arrival_sec_;
                }

                const bool had_idle_gap = !store_.empty() && ((t_start - last_sample_time_sec_) > 0.15);
                if (!store_.empty() && (pending_gap_break_ || had_idle_gap)) {
                    store_.append_gap(last_sample_time_sec_ + 1e-6);
                }
                pending_gap_break_ = false;

                const double n_dbl = static_cast<double>(batch_frames_.size());
                const double t1 = std::max(arr_sec, t_start + 1e-7 * n_dbl);
                for (size_t i = 0; i < batch_frames_.size(); ++i) {
                    const double alpha = static_cast<double>(i + 1) / n_dbl;
                    const double t = t_start + (t1 - t_start) * alpha;
                    ingest_parsed_frame(t, batch_frames_[i]);
                }
                last_sample_time_sec_ = t1;
                prev_arrival_sec_ = t1;
                has_prev_arrival_ = true;
            }
            break;
        }
        case SerialEvent::Kind::RxOverflow:
            begin_discontinuity(true);
            terminal_panel_.append_system(ev.message, true);
            break;

        case SerialEvent::Kind::TxError:
            status_msg_ = ev.message;
            terminal_panel_.append_system(ev.message, true);
            break;

        case SerialEvent::Kind::ControlStatus:
            top_bar_.state().dtr = ev.dtr;
            top_bar_.state().rts = ev.rts;
            if (!ev.message.empty()) {
                status_msg_ = ev.message;
                terminal_panel_.append_system(ev.message, true);
            }
            break;

        case SerialEvent::Kind::Disconnected:
            serial_was_open_ = false;
            begin_discontinuity(true);
            terminal_panel_.stop_timed_send();
            status_msg_ = ev.message;
            terminal_panel_.append_system(ev.message, true);
            break;
        }
    }

    if (simulator_active_) {
        const SimBatch sim = simulator_.generate_pending_batch(parser_.protocol());
        if (!sim.bytes.empty()) {
            rx_bytes_tick += sim.bytes.size();
            terminal_panel_.append_rx(sim.bytes);

            batch_frames_.clear();
            parser_.feed(sim.bytes, [&](const ParsedFrame& frame) {
                batch_frames_.push_back(frame);
            });
            decoded_frames += batch_frames_.size();

            if (!batch_frames_.empty() && !is_paused) {
                const auto now = std::chrono::steady_clock::now();
                if (!capture_started_) {
                    capture_started_ = true;
                    capture_start_ = now;
                    last_sample_time_sec_ = 0.0;
                    has_sim_anchor_ = true;
                    sim_anchor_sample_ = sim.first_sample_index;
                    sim_time_base_ = 0.0;
                } else if (!has_sim_anchor_ || pending_gap_break_) {
                    if (!store_.empty() && pending_gap_break_) {
                        store_.append_gap(last_sample_time_sec_ + 1e-6);
                    }
                    const double elapsed_wall =
                        std::chrono::duration<double>(now - capture_start_).count();
                    sim_time_base_ = std::max(last_sample_time_sec_ + 0.002, elapsed_wall);
                    sim_anchor_sample_ = sim.first_sample_index;
                    has_sim_anchor_ = true;
                    pending_gap_break_ = false;
                }

                const double dt = 1.0 / static_cast<double>(std::max(1, sim.sample_rate_hz));
                for (size_t i = 0; i < batch_frames_.size(); ++i) {
                    const uint64_t sample_offset =
                        (sim.first_sample_index + i) - sim_anchor_sample_;
                    const double t = sim_time_base_ + static_cast<double>(sample_offset) * dt;
                    ingest_parsed_frame(t, batch_frames_[i]);
                    last_sample_time_sec_ = t;
                }
                prev_arrival_sec_ = last_sample_time_sec_;
                has_prev_arrival_ = true;
            }
        }
    }

    update_metrics(rx_bytes_tick, decoded_frames);
}

void App::build_default_dock_layout(unsigned int dockspace_id, float width, float height) {
    ImGui::DockBuilderRemoveNode(dockspace_id);
    ImGui::DockBuilderAddNode(dockspace_id, ImGuiDockNodeFlags_DockSpace);
    ImGui::DockBuilderSetNodeSize(dockspace_id, ImVec2(width, height));

    ImGuiID main_id = dockspace_id;
    ImGuiID left_id = 0;
    ImGuiID right_id = 0;
    ImGui::DockBuilderSplitNode(main_id, ImGuiDir_Left, 0.22f, &left_id, &right_id);

    ImGuiID bottom_id = 0;
    ImGuiID center_id = 0;
    ImGui::DockBuilderSplitNode(right_id, ImGuiDir_Down, 0.28f, &bottom_id, &center_id);

    ImGui::DockBuilderDockWindow("通道与统计", left_id);
    ImGui::DockBuilderDockWindow("波形示波器", center_id);
    ImGui::DockBuilderDockWindow("串口终端", bottom_id);
    ImGui::DockBuilderDockWindow("快捷调参", bottom_id);

    ImGui::DockBuilderFinish(dockspace_id);
}

void App::render() {
    const TopBarActions actions = top_bar_.render(
        serial_.is_open(),
        simulator_active_,
        rx_kbps_,
        sample_hz_,
        ImGui::GetIO().Framerate,
        dark_mode_,
        status_msg_);

    if (actions.refresh_ports) {
        top_bar_.refresh_port_list();
        status_msg_.clear();
    }

    if (actions.toggle_connect) {
        terminal_panel_.stop_timed_send();
        if (serial_.is_open()) {
            serial_.close();
            serial_was_open_ = false;
            begin_discontinuity(true);
            status_msg_.clear();
            terminal_panel_.append_system("串口已断开。");
        } else {
            simulator_active_ = false;
            has_sim_anchor_ = false;
            const SerialConfig cfg = top_bar_.build_serial_config();
            std::string err;
            if (serial_.open(cfg, &err)) {
                serial_was_open_ = true;
                begin_discontinuity(true);
                status_msg_.clear();
                terminal_panel_.append_system(
                    "已连接到 " + cfg.port + " (" + std::to_string(cfg.baud_rate) + " bps)");
            } else {
                serial_was_open_ = false;
                status_msg_ = err;
                terminal_panel_.append_system(err, true);
            }
        }
    }

    if (actions.toggle_simulator) {
        terminal_panel_.stop_timed_send();
        if (simulator_active_) {
            simulator_active_ = false;
            has_sim_anchor_ = false;
            begin_discontinuity(true);
            terminal_panel_.append_system("已停止信号模拟。");
        } else {
            if (serial_.is_open()) {
                serial_.close();
                serial_was_open_ = false;
            }
            simulator_active_ = true;
            simulator_.reset();
            simulator_.set_sample_rate(top_bar_.selected_sim_rate_hz());
            has_sim_anchor_ = false;
            begin_discontinuity(true);
            status_msg_.clear();
            terminal_panel_.append_system(
                "已开启模拟信号 (" + std::to_string(simulator_.sample_rate()) + " Hz)");
        }
    }

    if (actions.sim_rate_changed) {
        simulator_.set_sample_rate(top_bar_.selected_sim_rate_hz());
        has_sim_anchor_ = false;
        begin_discontinuity(true);
    }

    if (actions.protocol_changed) {
        parser_.set_protocol(top_bar_.state().protocol);
        begin_discontinuity(true);
        has_sim_anchor_ = false;
        terminal_panel_.append_system(
            std::string("解析协议切换为: ") + protocol_display_name(top_bar_.state().protocol));
    }

    if (actions.dtr_changed && serial_.is_open()) {
        serial_.set_dtr(top_bar_.state().dtr);
    }
    if (actions.rts_changed && serial_.is_open()) {
        serial_.set_rts(top_bar_.state().rts);
    }

    if (actions.toggle_theme) {
        dark_mode_ = !dark_mode_;
        apply_theme(dark_mode_, hwnd_, dpi_scale_);
        store_.apply_palette(theme_waveform_palette(dark_mode_));
    }

    if (actions.reset_layout) {
        needs_layout_reset_ = true;
    }

    // Main DockSpace below TopBar
    const ImGuiViewport* vp = ImGui::GetMainViewport();
    const float bar_height = ImGui::GetFrameHeight() + 18.0f * std::clamp(dpi_scale_, 1.0f, 3.0f);
    const ImVec2 dock_pos(vp->WorkPos.x, vp->WorkPos.y + bar_height);
    const ImVec2 dock_size(vp->WorkSize.x, std::max(100.0f, vp->WorkSize.y - bar_height));

    ImGui::SetNextWindowPos(dock_pos);
    ImGui::SetNextWindowSize(dock_size);
    ImGui::SetNextWindowViewport(vp->ID);

    ImGuiWindowFlags host_flags =
        ImGuiWindowFlags_NoDocking |
        ImGuiWindowFlags_NoTitleBar |
        ImGuiWindowFlags_NoCollapse |
        ImGuiWindowFlags_NoResize |
        ImGuiWindowFlags_NoMove |
        ImGuiWindowFlags_NoBringToFrontOnFocus |
        ImGuiWindowFlags_NoNavFocus |
        ImGuiWindowFlags_NoBackground;

    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(0.0f, 0.0f));
    ImGui::PushStyleVar(ImGuiStyleVar_WindowRounding, 0.0f);
    ImGui::PushStyleVar(ImGuiStyleVar_WindowBorderSize, 0.0f);

    if (ImGui::Begin("##WaveDockHost", nullptr, host_flags)) {
        const ImGuiID dockspace_id = ImGui::GetID("WaveDockSpace");
        if (needs_layout_reset_) {
            needs_layout_reset_ = false;
            build_default_dock_layout(dockspace_id, dock_size.x, dock_size.y);
        }
        ImGui::DockSpace(dockspace_id, ImVec2(0.0f, 0.0f), ImGuiDockNodeFlags_None);
    }
    ImGui::End();
    ImGui::PopStyleVar(3);

    auto tx_fn = [this](std::span<const uint8_t> bytes) {
        send_bytes(bytes);
    };

    channel_panel_.render(store_, fonts_.mono, hwnd_);
    plot_panel_.render(store_, fonts_.mono, dpi_scale_);
    if (plot_panel_.consume_clear_requested()) {
        parser_.notify_discontinuity();
        capture_started_ = false;
        has_prev_arrival_ = false;
        has_sim_anchor_ = false;
        last_sample_time_sec_ = 0.0;
        prev_arrival_sec_ = 0.0;
        sim_time_base_ = 0.0;
        pending_gap_break_ = false;
    }
    terminal_panel_.render(fonts_.mono, tx_fn);
    control_panel_.render(fonts_.mono, tx_fn);
}

} // namespace wavedock
