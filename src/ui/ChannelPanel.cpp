#include "ui/ChannelPanel.hpp"

#include "core/CsvExporter.hpp"
#include "core/NumberFormat.hpp"
#include "imgui.h"

#include <shobjidl.h>

#include <algorithm>
#include <cstdio>
#include <filesystem>
#include <new>
#include <string>

namespace wavedock {

namespace {

enum class SaveDialogOutcome { Selected, Cancelled, Failed };

constexpr UINT_PTR kModalTickTimerId = 0x5744;
const std::function<void()>* g_modal_tick_cb = nullptr;
bool g_in_modal_timer = false;

struct BoolReset {
    bool& flag;
    ~BoolReset() { flag = false; }
};

VOID CALLBACK modal_tick_timer_proc(HWND, UINT, UINT_PTR, DWORD) {
    if (g_in_modal_timer || !g_modal_tick_cb || !(*g_modal_tick_cb)) {
        return;
    }
    g_in_modal_timer = true;
    BoolReset reset{g_in_modal_timer};
    (*g_modal_tick_cb)();
}

struct ScopedModalTickTimer {
    HWND hwnd = nullptr;
    UINT_PTR timer_id = 0;

    ScopedModalTickTimer(HWND owner, const std::function<void()>& cb) {
        if (owner && cb) {
            g_modal_tick_cb = &cb;
            hwnd = owner;
            timer_id = SetTimer(owner, kModalTickTimerId, 20, modal_tick_timer_proc);
        }
    }

    bool active() const noexcept { return timer_id != 0; }

    ~ScopedModalTickTimer() {
        if (hwnd && timer_id != 0) {
            KillTimer(hwnd, timer_id);
        }
        g_modal_tick_cb = nullptr;
    }
};

SaveDialogOutcome show_save_csv_dialog(HWND owner,
                                       const std::function<void()>& modal_tick_cb,
                                       std::filesystem::path& out_path,
                                       std::string& out_err) {
    out_path.clear();
    out_err.clear();

    IFileSaveDialog* dlg = nullptr;
    HRESULT hr = CoCreateInstance(CLSID_FileSaveDialog, nullptr, CLSCTX_INPROC_SERVER,
                                  IID_PPV_ARGS(&dlg));
    if (FAILED(hr) || !dlg) {
        out_err = "无法初始化文件保存对话框";
        return SaveDialogOutcome::Failed;
    }

    const COMDLG_FILTERSPEC filters[] = {
        {L"CSV 文件 (*.csv)", L"*.csv"},
        {L"所有文件 (*.*)", L"*.*"}
    };
    dlg->SetFileTypes(2, filters);
    dlg->SetDefaultExtension(L"csv");
    dlg->SetFileName(L"wavedock_capture.csv");
    dlg->SetOptions(FOS_OVERWRITEPROMPT | FOS_PATHMUSTEXIST | FOS_NOCHANGEDIR);

    {
        ScopedModalTickTimer modal_timer(owner, modal_tick_cb);
        if (owner && modal_tick_cb && !modal_timer.active()) {
            dlg->Release();
            out_err = "无法创建采集保活定时器，已取消打开保存对话框";
            return SaveDialogOutcome::Failed;
        }
        hr = dlg->Show(owner);
    }

    if (hr == HRESULT_FROM_WIN32(ERROR_CANCELLED)) {
        dlg->Release();
        return SaveDialogOutcome::Cancelled;
    }
    if (FAILED(hr)) {
        dlg->Release();
        out_err = "文件保存对话框调用失败";
        return SaveDialogOutcome::Failed;
    }

    IShellItem* item = nullptr;
    hr = dlg->GetResult(&item);
    dlg->Release();
    if (FAILED(hr) || !item) {
        out_err = "无法获取目标保存路径";
        return SaveDialogOutcome::Failed;
    }

    PWSTR raw_path = nullptr;
    hr = item->GetDisplayName(SIGDN_FILESYSPATH, &raw_path);
    item->Release();
    if (FAILED(hr) || !raw_path) {
        out_err = "无法读取目标文件路径";
        return SaveDialogOutcome::Failed;
    }

    out_path = std::filesystem::path(raw_path);
    CoTaskMemFree(raw_path);
    return SaveDialogOutcome::Selected;
}

} // namespace

ChannelPanel::~ChannelPanel() {
    if (export_thread_.joinable()) {
        export_thread_.join();
    }
}

void ChannelPanel::render(TimeSeriesStore& store,
                          ImFont* mono_font,
                          HWND owner_hwnd,
                          const std::function<void()>& modal_tick_cb) {
    if (!ImGui::Begin("通道与统计")) {
        ImGui::End();
        return;
    }

    bool busy = false;
    std::string status_copy;
    bool status_ok_copy = true;
    {
        std::lock_guard<std::mutex> lock(export_mutex_);
        busy = export_in_progress_;
        status_copy = export_status_;
        status_ok_copy = export_status_ok_;
    }

    // Header actions
    if (ImGui::Button("全选")) {
        store.set_all_visible(true);
    }
    ImGui::SameLine(0.0f, 4.0f);
    if (ImGui::Button("全不选")) {
        store.set_all_visible(false);
    }
    ImGui::SameLine(0.0f, 6.0f);
    ImGui::BeginDisabled(busy);
    if (ImGui::Button(busy ? "导出中..." : "导出 CSV...")) {
        std::filesystem::path path;
        std::string dlg_err;
        const SaveDialogOutcome outcome = show_save_csv_dialog(owner_hwnd, modal_tick_cb, path, dlg_err);
        if (outcome == SaveDialogOutcome::Selected) {
            if (export_thread_.joinable()) {
                export_thread_.join();
            }
            bool snap_ok = true;
            ExportSnapshot snap;
            try {
                snap = store.create_export_snapshot();
            } catch (const std::bad_alloc&) {
                snap_ok = false;
            }

            if (!snap_ok) {
                std::lock_guard<std::mutex> lock(export_mutex_);
                export_status_ok_ = false;
                export_status_ = "内存不足，无法创建导出快照";
            } else {
                const size_t pt_count = snap.total_samples;
                try {
                    {
                        std::lock_guard lock(export_mutex_);
                        export_status_ = "正在导出 " + std::to_string(pt_count) + " 点...";
                        export_status_ok_ = true;
                        export_in_progress_ = true;
                    }
                    export_thread_ = std::thread([this, path = std::move(path), snap = std::move(snap), pt_count]() {
                        std::string status;
                        bool ok = false;
                        try {
                            if (export_csv(path, snap, &status)) {
                                status = "已导出 " + std::to_string(pt_count) + " 点";
                                ok = true;
                            }
                        } catch (...) {
                            status.clear();
                        }
                        std::lock_guard lock(export_mutex_);
                        export_status_.swap(status);
                        export_status_ok_ = ok;
                        export_in_progress_ = false;
                    });
                } catch (...) {
                    std::lock_guard lock(export_mutex_);
                    export_status_.clear();
                    export_status_ok_ = false;
                    export_in_progress_ = false;
                }
            }
        } else if (outcome == SaveDialogOutcome::Failed) {
            std::lock_guard<std::mutex> lock(export_mutex_);
            export_status_ok_ = false;
            export_status_ = dlg_err;
        }
    }
    ImGui::EndDisabled();

    // Buffer capacity selector
    constexpr size_t kCapValues[] = {
        100000, 500000, 1000000, 2000000, 5000000, 10000000, 20000000
    };
    const char* kCapLabels[] = {
        "100k 点", "500k 点", "1M 点", "2M 点", "5M 点", "10M 点", "20M 点"
    };
    constexpr int kCapCount = static_cast<int>(std::size(kCapValues));
    ImGui::SetNextItemWidth(105.0f);
    const size_t selected_cap = kCapValues[std::clamp(buffer_preset_idx_, 0, kCapCount - 1)];
    if (ImGui::Combo("缓存深度", &buffer_preset_idx_, kCapLabels, kCapCount)) {
        store.set_max_points(kCapValues[std::clamp(buffer_preset_idx_, 0, kCapCount - 1)]);
    }
    if (ImGui::IsItemHovered()) {
        const size_t eff_cap = store.effective_max_points();
        if (eff_cap < selected_cap) {
            ImGui::SetTooltip(
                "按需动态分配内存（每 100 万点每通道约占 8 MB）\n"
                "活动缓存上限 1 GiB（导出 CSV 快照或动态扩列期间会有短时额外内存占用）\n"
                "当前通道数最多保留 %zu 点",
                eff_cap);
        } else {
            ImGui::SetTooltip("活动缓存上限 1 GiB（导出 CSV 快照或动态扩列期间会有短时额外内存占用）");
        }
    }
    ImGui::SameLine();
    ImGui::TextDisabled("(%zu 点)", store.size());

    if (!status_copy.empty() || !status_ok_copy) {
        ImGui::TextColored(
            status_ok_copy ? ImVec4(0.20f, 0.83f, 0.60f, 1.0f) : ImVec4(0.98f, 0.44f, 0.52f, 1.0f),
            "%s", status_copy.empty() ? "无法启动或完成 CSV 导出" : status_copy.c_str());
    }

    ImGui::Separator();

    const size_t n_ch = store.channel_count();
    if (editing_channel_ >= static_cast<int>(n_ch)) {
        editing_channel_ = -1;
    }
    if (n_ch == 0) {
        ImGui::Spacing();
        ImGui::TextWrapped("暂无通道数据。\n\n可点击顶部「模拟信号」立即体验波形，或连接串口发送 FireWater / JustFloat / KeyValue 数据。");
        ImGui::End();
        return;
    }

    const auto now = std::chrono::steady_clock::now();
    const bool refresh_stats_now =
        (last_stats_refresh_ == std::chrono::steady_clock::time_point{}) ||
        ((now - last_stats_refresh_) >= std::chrono::milliseconds(250));
    if (refresh_stats_now) {
        last_stats_refresh_ = now;
    }

    if (ImGui::BeginChild("##ChannelList", ImVec2(0, 0), ImGuiChildFlags_None,
                          ImGuiWindowFlags_HorizontalScrollbar)) {
        for (size_t i = 0; i < n_ch; ++i) {
            ChannelMeta& m = refresh_stats_now ? store.channel_meta(i) : store.channel_info(i);
            ImGui::PushID(static_cast<int>(i));

            ImGui::ColorEdit4("##col", m.color,
                              ImGuiColorEditFlags_NoInputs |
                              ImGuiColorEditFlags_NoLabel |
                              ImGuiColorEditFlags_AlphaPreview);
            ImGui::SameLine(0.0f, 5.0f);
            ImGui::Checkbox("##vis", &m.visible);
            ImGui::SameLine(0.0f, 6.0f);

            if (editing_channel_ == static_cast<int>(i)) {
                ImGui::SetNextItemWidth(110.0f);
                if (ImGui::InputText("##rename", edit_name_buf_, sizeof(edit_name_buf_),
                                     ImGuiInputTextFlags_EnterReturnsTrue |
                                     ImGuiInputTextFlags_AutoSelectAll)) {
                    store.set_channel_name(i, edit_name_buf_);
                    editing_channel_ = -1;
                } else if (!ImGui::IsItemActive() && ImGui::IsMouseClicked(ImGuiMouseButton_Left)) {
                    if (edit_name_buf_[0] != '\0') {
                        store.set_channel_name(i, edit_name_buf_);
                    }
                    editing_channel_ = -1;
                }
            } else {
                ImGui::AlignTextToFramePadding();
                ImGui::Selectable(m.name.c_str(), false, ImGuiSelectableFlags_AllowDoubleClick,
                                  ImVec2(95.0f, 0.0f));
                if (ImGui::IsItemHovered() && ImGui::IsMouseDoubleClicked(ImGuiMouseButton_Left)) {
                    editing_channel_ = static_cast<int>(i);
                    std::snprintf(edit_name_buf_, sizeof(edit_name_buf_), "%s", m.name.c_str());
                }
                if (ImGui::IsItemHovered()) {
                    ImGui::SetTooltip("双击可重命名通道");
                }
            }

            ImGui::SameLine();
            if (ImGui::SmallButton(m.y_axis == 0 ? "Y1" : "Y2")) {
                m.y_axis = (m.y_axis == 0) ? 1 : 0;
            }
            if (ImGui::IsItemHovered()) {
                ImGui::SetTooltip("点击切换左轴 (Y1) / 右轴 (Y2)");
            }

            ImGui::SameLine();
            if (mono_font) {
                ImGui::PushFont(mono_font);
            }
            if (m.has_data) {
                char latest_buf[64];
                format_plain_number(m.latest, latest_buf, sizeof(latest_buf), 4);
                ImGui::TextUnformatted(latest_buf);
                if (ImGui::IsItemHovered()) {
                    char full_buf[64];
                    format_plain_number(m.latest, full_buf, sizeof(full_buf), 6);
                    ImGui::SetTooltip("当前值: %s", full_buf);
                }
            } else {
                ImGui::TextDisabled("---");
            }
            if (mono_font) {
                ImGui::PopFont();
            }

            if (m.has_data) {
                if (mono_font) {
                    ImGui::PushFont(mono_font);
                }
                char min_buf[64];
                char max_buf[64];
                char avg_buf[64];
                format_plain_number(m.min_val, min_buf, sizeof(min_buf), 4);
                format_plain_number(m.max_val, max_buf, sizeof(max_buf), 4);
                format_plain_number(m.avg_val, avg_buf, sizeof(avg_buf), 4);
                ImGui::TextDisabled("  缓存 Min %s  Max %s  Avg %s",
                                    min_buf, max_buf, avg_buf);
                if (ImGui::IsItemHovered()) {
                    char min_full[64];
                    char max_full[64];
                    char avg_full[64];
                    format_plain_number(m.min_val, min_full, sizeof(min_full), 6);
                    format_plain_number(m.max_val, max_full, sizeof(max_full), 6);
                    format_plain_number(m.avg_val, avg_full, sizeof(avg_full), 6);
                    ImGui::SetTooltip("Min: %s\nMax: %s\nAvg: %s", min_full, max_full, avg_full);
                }
                if (mono_font) {
                    ImGui::PopFont();
                }
            }

            if (ImGui::BeginPopupContextItem("##ChCtx")) {
                ImGui::SliderFloat("线宽", &m.line_weight, 0.5f, 5.0f, "%.1f px");
                if (ImGui::MenuItem("重命名")) {
                    editing_channel_ = static_cast<int>(i);
                    std::snprintf(edit_name_buf_, sizeof(edit_name_buf_), "%s", m.name.c_str());
                }
                ImGui::EndPopup();
            }

            ImGui::Separator();
            ImGui::PopID();
        }
    }
    ImGui::EndChild();

    ImGui::End();
}

} // namespace wavedock
