#include "ui/Theme.hpp"

#include "implot.h"
#include <dwmapi.h>

#include <algorithm>
#include <cmath>
#include <filesystem>

namespace wavedock {

namespace {

constexpr DWORD kDwmwaUseImmersiveDarkMode = 20;

constexpr std::array<std::array<float, 4>, 12> kDarkPalette = {{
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

constexpr std::array<std::array<float, 4>, 12> kLightPalette = {{
    {0.01f, 0.52f, 0.78f, 1.0f}, // Deep Cyan
    {0.85f, 0.47f, 0.02f, 1.0f}, // Deep Amber
    {0.02f, 0.59f, 0.41f, 1.0f}, // Deep Emerald
    {0.88f, 0.11f, 0.28f, 1.0f}, // Crimson
    {0.49f, 0.23f, 0.93f, 1.0f}, // Deep Violet
    {0.15f, 0.39f, 0.92f, 1.0f}, // Royal Blue
    {0.30f, 0.49f, 0.06f, 1.0f}, // Olive Green
    {0.86f, 0.15f, 0.47f, 1.0f}, // Magenta
    {0.92f, 0.35f, 0.05f, 1.0f}, // Burnt Orange
    {0.05f, 0.58f, 0.53f, 1.0f}, // Deep Teal
    {0.26f, 0.22f, 0.79f, 1.0f}, // Deep Indigo
    {0.63f, 0.38f, 0.03f, 1.0f}  // Ochre
}};

ImVec4 hex_rgb(uint32_t rgb, float alpha = 1.0f) {
    return ImVec4(
        static_cast<float>((rgb >> 16) & 0xFF) / 255.0f,
        static_cast<float>((rgb >> 8) & 0xFF) / 255.0f,
        static_cast<float>(rgb & 0xFF) / 255.0f,
        alpha);
}

} // namespace

ThemeFonts load_fonts(ImGuiIO& io, float dpi_scale) {
    io.Fonts->Clear();
    ThemeFonts fonts;
    const float scale = std::clamp(dpi_scale, 1.0f, 3.0f);
    const float ui_size = std::round(16.5f * scale);
    const float mono_size = std::round(15.0f * scale);

    const char* segoe_path = "C:\\Windows\\Fonts\\segoeui.ttf";
    const char* msyh_path = "C:\\Windows\\Fonts\\msyh.ttc";
    const char* consola_path = "C:\\Windows\\Fonts\\consola.ttf";

    const bool has_segoe = std::filesystem::exists(segoe_path);
    const bool has_msyh = std::filesystem::exists(msyh_path);
    const bool has_consola = std::filesystem::exists(consola_path);

    if (has_segoe) {
        ImFontConfig cfg;
        cfg.OversampleH = 2;
        cfg.OversampleV = 1;
        fonts.ui = io.Fonts->AddFontFromFileTTF(segoe_path, ui_size, &cfg, nullptr);
        if (has_msyh) {
            ImFontConfig merge_cfg;
            merge_cfg.MergeMode = true;
            merge_cfg.OversampleH = 1;
            merge_cfg.OversampleV = 1;
            io.Fonts->AddFontFromFileTTF(msyh_path, ui_size, &merge_cfg, nullptr);
        }
    } else if (has_msyh) {
        fonts.ui = io.Fonts->AddFontFromFileTTF(msyh_path, ui_size, nullptr, nullptr);
    }

    if (!fonts.ui) {
        fonts.ui = io.Fonts->AddFontDefault();
    }

    if (has_consola) {
        ImFontConfig cfg;
        cfg.OversampleH = 2;
        cfg.OversampleV = 1;
        fonts.mono = io.Fonts->AddFontFromFileTTF(consola_path, mono_size, &cfg, nullptr);
        if (has_msyh) {
            ImFontConfig merge_cfg;
            merge_cfg.MergeMode = true;
            merge_cfg.OversampleH = 1;
            merge_cfg.OversampleV = 1;
            io.Fonts->AddFontFromFileTTF(msyh_path, mono_size, &merge_cfg, nullptr);
        }
    }

    if (!fonts.mono) {
        fonts.mono = fonts.ui;
    }

    io.FontDefault = fonts.ui;
    return fonts;
}

void apply_theme(bool dark_mode, HWND hwnd, float dpi_scale) {
    ImGuiStyle style;
    ImVec4* colors = style.Colors;

    style.WindowRounding = 6.0f;
    style.ChildRounding = 6.0f;
    style.FrameRounding = 5.0f;
    style.PopupRounding = 6.0f;
    style.ScrollbarRounding = 6.0f;
    style.GrabRounding = 4.0f;
    style.TabRounding = 5.0f;

    style.WindowBorderSize = 1.0f;
    style.ChildBorderSize = 1.0f;
    style.PopupBorderSize = 1.0f;
    style.FrameBorderSize = 1.0f;
    style.TabBorderSize = 0.0f;

    style.WindowPadding = ImVec2(10.0f, 10.0f);
    style.FramePadding = ImVec2(8.0f, 5.0f);
    style.CellPadding = ImVec2(6.0f, 4.0f);
    style.ItemSpacing = ImVec2(8.0f, 6.0f);
    style.ItemInnerSpacing = ImVec2(6.0f, 4.0f);
    style.ScrollbarSize = 12.0f;
    style.GrabMinSize = 10.0f;
    style.DockingSeparatorSize = 2.0f;

    ImPlotStyle plot_style;
    plot_style.PlotPadding = ImVec2(10.0f, 10.0f);
    plot_style.LabelPadding = ImVec2(5.0f, 5.0f);
    plot_style.LegendPadding = ImVec2(8.0f, 6.0f);
    plot_style.LegendInnerPadding = ImVec2(6.0f, 4.0f);
    plot_style.MajorGridSize = ImVec2(1.0f, 1.0f);
    plot_style.MinorGridSize = ImVec2(1.0f, 1.0f);
    plot_style.PlotBorderSize = 1.0f;

    if (dark_mode) {
        // Obsidian Dark
        const ImVec4 bg_base = hex_rgb(0x0F1117);
        const ImVec4 bg_panel = hex_rgb(0x161A22);
        const ImVec4 bg_elevated = hex_rgb(0x1E2430);
        const ImVec4 bg_hover = hex_rgb(0x273041);
        const ImVec4 bg_active = hex_rgb(0x313C52);
        const ImVec4 border = hex_rgb(0x2A3241);
        const ImVec4 text = hex_rgb(0xE6EDF3);
        const ImVec4 text_muted = hex_rgb(0x8B949E);
        const ImVec4 accent = hex_rgb(0x3B82F6);
        const ImVec4 accent_hover = hex_rgb(0x60A5FA);
        const ImVec4 accent_active = hex_rgb(0x2563EB);

        colors[ImGuiCol_Text] = text;
        colors[ImGuiCol_TextDisabled] = text_muted;
        colors[ImGuiCol_WindowBg] = bg_panel;
        colors[ImGuiCol_ChildBg] = bg_base;
        colors[ImGuiCol_PopupBg] = bg_elevated;
        colors[ImGuiCol_Border] = border;
        colors[ImGuiCol_BorderShadow] = ImVec4(0, 0, 0, 0);

        colors[ImGuiCol_FrameBg] = bg_elevated;
        colors[ImGuiCol_FrameBgHovered] = bg_hover;
        colors[ImGuiCol_FrameBgActive] = bg_active;

        colors[ImGuiCol_TitleBg] = bg_base;
        colors[ImGuiCol_TitleBgActive] = bg_base;
        colors[ImGuiCol_TitleBgCollapsed] = bg_base;
        colors[ImGuiCol_MenuBarBg] = bg_base;

        colors[ImGuiCol_ScrollbarBg] = bg_base;
        colors[ImGuiCol_ScrollbarGrab] = hex_rgb(0x303848);
        colors[ImGuiCol_ScrollbarGrabHovered] = hex_rgb(0x414C62);
        colors[ImGuiCol_ScrollbarGrabActive] = hex_rgb(0x52607B);

        colors[ImGuiCol_CheckMark] = hex_rgb(0x38BDF8);
        colors[ImGuiCol_SliderGrab] = accent;
        colors[ImGuiCol_SliderGrabActive] = accent_hover;

        colors[ImGuiCol_Button] = bg_elevated;
        colors[ImGuiCol_ButtonHovered] = bg_hover;
        colors[ImGuiCol_ButtonActive] = bg_active;

        colors[ImGuiCol_Header] = hex_rgb(0x222B3B);
        colors[ImGuiCol_HeaderHovered] = hex_rgb(0x2A364B);
        colors[ImGuiCol_HeaderActive] = hex_rgb(0x33435E);

        colors[ImGuiCol_Separator] = border;
        colors[ImGuiCol_SeparatorHovered] = accent;
        colors[ImGuiCol_SeparatorActive] = accent_hover;

        colors[ImGuiCol_ResizeGrip] = hex_rgb(0x3B82F6, 0.25f);
        colors[ImGuiCol_ResizeGripHovered] = hex_rgb(0x3B82F6, 0.65f);
        colors[ImGuiCol_ResizeGripActive] = hex_rgb(0x3B82F6, 0.90f);

        colors[ImGuiCol_Tab] = bg_base;
        colors[ImGuiCol_TabHovered] = bg_hover;
        colors[ImGuiCol_TabSelected] = bg_elevated;
        colors[ImGuiCol_TabSelectedOverline] = accent;
        colors[ImGuiCol_TabDimmed] = bg_base;
        colors[ImGuiCol_TabDimmedSelected] = bg_panel;

        colors[ImGuiCol_DockingPreview] = hex_rgb(0x3B82F6, 0.45f);
        colors[ImGuiCol_DockingEmptyBg] = bg_base;

        colors[ImGuiCol_TableHeaderBg] = bg_elevated;
        colors[ImGuiCol_TableBorderStrong] = border;
        colors[ImGuiCol_TableBorderLight] = hex_rgb(0x212836);
        colors[ImGuiCol_TableRowBg] = ImVec4(0, 0, 0, 0);
        colors[ImGuiCol_TableRowBgAlt] = hex_rgb(0xFFFFFF, 0.02f);

        colors[ImGuiCol_TextSelectedBg] = hex_rgb(0x3B82F6, 0.35f);
        colors[ImGuiCol_NavCursor] = accent_hover;

        plot_style.Colors[ImPlotCol_PlotBg] = hex_rgb(0x0B0E14);
        plot_style.Colors[ImPlotCol_PlotBorder] = border;
        plot_style.Colors[ImPlotCol_FrameBg] = bg_panel;
        plot_style.Colors[ImPlotCol_LegendBg] = hex_rgb(0x161A22, 0.88f);
        plot_style.Colors[ImPlotCol_LegendBorder] = border;
        plot_style.Colors[ImPlotCol_LegendText] = text;
        plot_style.Colors[ImPlotCol_TitleText] = text;
        plot_style.Colors[ImPlotCol_InlayText] = text_muted;
        plot_style.Colors[ImPlotCol_AxisText] = text_muted;
        plot_style.Colors[ImPlotCol_AxisGrid] = hex_rgb(0x232B3A, 0.85f);
        plot_style.Colors[ImPlotCol_AxisTick] = hex_rgb(0x3E4B63);
        plot_style.Colors[ImPlotCol_AxisBg] = ImVec4(0, 0, 0, 0);
        plot_style.Colors[ImPlotCol_AxisBgHovered] = hex_rgb(0x3B82F6, 0.14f);
        plot_style.Colors[ImPlotCol_AxisBgActive] = hex_rgb(0x3B82F6, 0.25f);
        plot_style.Colors[ImPlotCol_Selection] = hex_rgb(0x38BDF8, 0.28f);
        plot_style.Colors[ImPlotCol_Crosshairs] = hex_rgb(0x94A3B8, 0.55f);
        (void)accent_active;
    } else {
        // Slate Light
        const ImVec4 bg_base = hex_rgb(0xF1F5F9);
        const ImVec4 bg_panel = hex_rgb(0xFFFFFF);
        const ImVec4 bg_elevated = hex_rgb(0xE2E8F0);
        const ImVec4 bg_hover = hex_rgb(0xCBD5E1);
        const ImVec4 bg_active = hex_rgb(0x94A3B8);
        const ImVec4 border = hex_rgb(0xCBD5E1);
        const ImVec4 text = hex_rgb(0x0F172A);
        const ImVec4 text_muted = hex_rgb(0x64748B);
        const ImVec4 accent = hex_rgb(0x2563EB);
        const ImVec4 accent_hover = hex_rgb(0x3B82F6);

        colors[ImGuiCol_Text] = text;
        colors[ImGuiCol_TextDisabled] = text_muted;
        colors[ImGuiCol_WindowBg] = bg_panel;
        colors[ImGuiCol_ChildBg] = hex_rgb(0xF8FAFC);
        colors[ImGuiCol_PopupBg] = bg_panel;
        colors[ImGuiCol_Border] = border;
        colors[ImGuiCol_BorderShadow] = ImVec4(0, 0, 0, 0);

        colors[ImGuiCol_FrameBg] = hex_rgb(0xF8FAFC);
        colors[ImGuiCol_FrameBgHovered] = bg_elevated;
        colors[ImGuiCol_FrameBgActive] = bg_hover;

        colors[ImGuiCol_TitleBg] = bg_base;
        colors[ImGuiCol_TitleBgActive] = bg_elevated;
        colors[ImGuiCol_TitleBgCollapsed] = bg_base;
        colors[ImGuiCol_MenuBarBg] = bg_base;

        colors[ImGuiCol_ScrollbarBg] = bg_base;
        colors[ImGuiCol_ScrollbarGrab] = hex_rgb(0xCBD5E1);
        colors[ImGuiCol_ScrollbarGrabHovered] = hex_rgb(0x94A3B8);
        colors[ImGuiCol_ScrollbarGrabActive] = hex_rgb(0x64748B);

        colors[ImGuiCol_CheckMark] = accent;
        colors[ImGuiCol_SliderGrab] = accent;
        colors[ImGuiCol_SliderGrabActive] = accent_hover;

        colors[ImGuiCol_Button] = hex_rgb(0xF1F5F9);
        colors[ImGuiCol_ButtonHovered] = bg_elevated;
        colors[ImGuiCol_ButtonActive] = bg_hover;

        colors[ImGuiCol_Header] = hex_rgb(0xE2E8F0);
        colors[ImGuiCol_HeaderHovered] = hex_rgb(0xCBD5E1);
        colors[ImGuiCol_HeaderActive] = bg_active;

        colors[ImGuiCol_Separator] = border;
        colors[ImGuiCol_SeparatorHovered] = accent;
        colors[ImGuiCol_SeparatorActive] = accent_hover;

        colors[ImGuiCol_ResizeGrip] = hex_rgb(0x2563EB, 0.25f);
        colors[ImGuiCol_ResizeGripHovered] = hex_rgb(0x2563EB, 0.65f);
        colors[ImGuiCol_ResizeGripActive] = hex_rgb(0x2563EB, 0.90f);

        colors[ImGuiCol_Tab] = bg_base;
        colors[ImGuiCol_TabHovered] = bg_elevated;
        colors[ImGuiCol_TabSelected] = bg_panel;
        colors[ImGuiCol_TabSelectedOverline] = accent;
        colors[ImGuiCol_TabDimmed] = bg_base;
        colors[ImGuiCol_TabDimmedSelected] = bg_base;

        colors[ImGuiCol_DockingPreview] = hex_rgb(0x2563EB, 0.35f);
        colors[ImGuiCol_DockingEmptyBg] = bg_base;

        colors[ImGuiCol_TableHeaderBg] = bg_base;
        colors[ImGuiCol_TableBorderStrong] = border;
        colors[ImGuiCol_TableBorderLight] = hex_rgb(0xE2E8F0);
        colors[ImGuiCol_TableRowBg] = ImVec4(0, 0, 0, 0);
        colors[ImGuiCol_TableRowBgAlt] = hex_rgb(0x000000, 0.025f);

        colors[ImGuiCol_TextSelectedBg] = hex_rgb(0x2563EB, 0.25f);
        colors[ImGuiCol_NavCursor] = accent;

        plot_style.Colors[ImPlotCol_PlotBg] = hex_rgb(0xFFFFFF);
        plot_style.Colors[ImPlotCol_PlotBorder] = border;
        plot_style.Colors[ImPlotCol_FrameBg] = bg_base;
        plot_style.Colors[ImPlotCol_LegendBg] = hex_rgb(0xFFFFFF, 0.92f);
        plot_style.Colors[ImPlotCol_LegendBorder] = border;
        plot_style.Colors[ImPlotCol_LegendText] = text;
        plot_style.Colors[ImPlotCol_TitleText] = text;
        plot_style.Colors[ImPlotCol_InlayText] = text_muted;
        plot_style.Colors[ImPlotCol_AxisText] = text_muted;
        plot_style.Colors[ImPlotCol_AxisGrid] = hex_rgb(0xE2E8F0);
        plot_style.Colors[ImPlotCol_AxisTick] = hex_rgb(0x94A3B8);
        plot_style.Colors[ImPlotCol_AxisBg] = ImVec4(0, 0, 0, 0);
        plot_style.Colors[ImPlotCol_AxisBgHovered] = hex_rgb(0x2563EB, 0.12f);
        plot_style.Colors[ImPlotCol_AxisBgActive] = hex_rgb(0x2563EB, 0.22f);
        plot_style.Colors[ImPlotCol_Selection] = hex_rgb(0x2563EB, 0.20f);
        plot_style.Colors[ImPlotCol_Crosshairs] = hex_rgb(0x64748B, 0.55f);
    }

    const float scale = std::clamp(dpi_scale, 1.0f, 3.0f);
    style.ScaleAllSizes(scale);

    plot_style.PlotPadding = ImVec2(10.0f * scale, 10.0f * scale);
    plot_style.LabelPadding = ImVec2(5.0f * scale, 5.0f * scale);
    plot_style.LegendPadding = ImVec2(8.0f * scale, 6.0f * scale);
    plot_style.LegendInnerPadding = ImVec2(6.0f * scale, 4.0f * scale);
    plot_style.MousePosPadding = ImVec2(10.0f * scale, 10.0f * scale);
    plot_style.FitPadding = ImVec2(0.0f, 0.12f);
    plot_style.MajorTickLen = ImVec2(10.0f * scale, 10.0f * scale);
    plot_style.MinorTickLen = ImVec2(5.0f * scale, 5.0f * scale);

    ImGui::GetStyle() = style;
    ImPlot::GetStyle() = plot_style;
    ImPlot::GetInputMap().OverrideMod = ImGuiMod_None;
    ImPlot::GetInputMap().Fit = ImGuiMouseButton_Middle;

    if (hwnd) {
        BOOL dark = dark_mode ? TRUE : FALSE;
        DwmSetWindowAttribute(hwnd, kDwmwaUseImmersiveDarkMode, &dark, sizeof(dark));
    }
}

const std::array<std::array<float, 4>, 12>& theme_waveform_palette(bool dark_mode) {
    return dark_mode ? kDarkPalette : kLightPalette;
}

} // namespace wavedock
