#include "ui/ChannelPanel.hpp"

#include "core/CsvExporter.hpp"
#include "imgui.h"

#include <shobjidl.h>

#include <algorithm>
#include <cstdio>
#include <filesystem>
#include <string>

namespace wavedock {

namespace {

enum class SaveDialogOutcome { Selected, Cancelled, Failed };

SaveDialogOutcome show_save_csv_dialog(HWND owner, std::filesystem::path& out_path, std::string& out_err) {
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

    hr = dlg->Show(owner);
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

void ChannelPanel::render(TimeSeriesStore& store, ImFont* mono_font, HWND owner_hwnd) {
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
        const SaveDialogOutcome outcome = show_save_csv_dialog(owner_hwnd, path, dlg_err);
        if (outcome == SaveDialogOutcome::Selected) {
            if (export_thread_.joinable()) {
                export_thread_.join();
            }
            StoreSnapshot snap = store.create_snapshot();
            const size_t pt_count = snap.timestamps.size();
            {
                std::lock_guard<std::mutex> lock(export_mutex_);
                export_in_progress_ = true;
                export_status_ok_ = true;
                export_status_ = "正在导出 " + std::to_string(pt_count) + " 点...";
            }
            export_thread_ = std::thread([this, path = std::move(path), snap = std::move(snap), pt_count]() {
                std::string err;
                const bool ok = export_csv(path, snap, &err);
                std::lock_guard<std::mutex> lock(export_mutex_);
                export_in_progress_ = false;
                export_status_ok_ = ok;
                export_status_ = ok ? ("已导出 " + std::to_string(pt_count) + " 点") : err;
            });
        } else if (outcome == SaveDialogOutcome::Failed) {
            std::lock_guard<std::mutex> lock(export_mutex_);
            export_status_ok_ = false;
            export_status_ = dlg_err;
        }
    }
    ImGui::EndDisabled();

    // Buffer capacity selector
    constexpr size_t kCapValues[] = {100000, 500000, 1000000};
    const char* kCapLabels[] = {"100k 点", "500k 点", "1M 点"};
    ImGui::SetNextItemWidth(105.0f);
    if (ImGui::Combo("缓存深度", &buffer_preset_idx_, kCapLabels, 3)) {
        store.set_max_points(kCapValues[std::clamp(buffer_preset_idx_, 0, 2)]);
    }
    ImGui::SameLine();
    ImGui::TextDisabled("(%zu 点)", store.size());

    if (!status_copy.empty()) {
        ImGui::TextColored(
            status_ok_copy ? ImVec4(0.20f, 0.83f, 0.60f, 1.0f) : ImVec4(0.98f, 0.44f, 0.52f, 1.0f),
            "%s", status_copy.c_str());
    }

    ImGui::Separator();

    const size_t n_ch = store.channel_count();
    if (n_ch == 0) {
        ImGui::Spacing();
        ImGui::TextWrapped("暂无通道数据。\n\n可点击顶部「模拟信号」立即体验波形，或连接串口发送 FireWater / JustFloat / KeyValue 数据。");
        ImGui::End();
        return;
    }

    if (ImGui::BeginChild("##ChannelList", ImVec2(0, 0), ImGuiChildFlags_None)) {
        for (size_t i = 0; i < n_ch; ++i) {
            ChannelMeta& m = store.channel_meta(i);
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
                ImGui::Text("%10.4g", m.latest);
            } else {
                ImGui::TextDisabled("       ---");
            }
            if (mono_font) {
                ImGui::PopFont();
            }

            if (m.has_data) {
                if (mono_font) {
                    ImGui::PushFont(mono_font);
                }
                ImGui::TextDisabled("  缓存 Min %.4g  Max %.4g  Avg %.4g",
                                    m.min_val, m.max_val, m.avg_val);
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
