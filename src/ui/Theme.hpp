#pragma once

#include "imgui.h"
#include <windows.h>

#include <array>

namespace wavedock {

struct ThemeFonts {
    ImFont* ui = nullptr;
    ImFont* mono = nullptr;
};

/**
 * Loads Segoe UI + Microsoft YaHei for UI text and Consolas + Microsoft YaHei for monospace readouts.
 * Requires an active ImGui context (ImGui::CreateContext() must be called first).
 */
ThemeFonts load_fonts(ImGuiIO& io, float dpi_scale);

/**
 * Applies the modern Obsidian Dark or Slate Light palette to ImGui, ImPlot, and the Windows title bar.
 */
void apply_theme(bool dark_mode, HWND hwnd, float dpi_scale);

/**
 * Returns the 12-color high-contrast oscilloscope waveform palette for the active theme.
 */
const std::array<std::array<float, 4>, 12>& theme_waveform_palette(bool dark_mode);

} // namespace wavedock
