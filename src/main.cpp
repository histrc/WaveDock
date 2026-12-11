#include "app/App.hpp"
#include "resource.h"
#include "ui/Theme.hpp"

#include "imgui.h"
#include "imgui_impl_dx11.h"
#include "imgui_impl_win32.h"
#include "implot.h"

#include <d3d11.h>
#include <objbase.h>
#include <windows.h>

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>

extern IMGUI_IMPL_API LRESULT ImGui_ImplWin32_WndProcHandler(
    HWND hWnd, UINT msg, WPARAM wParam, LPARAM lParam);

namespace {

ID3D11Device* g_pd3dDevice = nullptr;
ID3D11DeviceContext* g_pd3dDeviceContext = nullptr;
IDXGISwapChain* g_pSwapChain = nullptr;
bool g_SwapChainOccluded = false;
bool g_Dx11BackendInitialized = false;
UINT g_ResizeWidth = 0;
UINT g_ResizeHeight = 0;
float g_PendingDpiScale = 0.0f;
ID3D11RenderTargetView* g_mainRenderTargetView = nullptr;

void CleanupRenderTarget() {
    if (g_pd3dDeviceContext) {
        g_pd3dDeviceContext->OMSetRenderTargets(0, nullptr, nullptr);
    }
    if (g_mainRenderTargetView) {
        g_mainRenderTargetView->Release();
        g_mainRenderTargetView = nullptr;
    }
}

bool CreateRenderTarget() {
    CleanupRenderTarget();
    if (!g_pSwapChain || !g_pd3dDevice) {
        return false;
    }
    ID3D11Texture2D* pBackBuffer = nullptr;
    HRESULT hr = g_pSwapChain->GetBuffer(0, IID_PPV_ARGS(&pBackBuffer));
    if (FAILED(hr) || !pBackBuffer) {
        return false;
    }
    hr = g_pd3dDevice->CreateRenderTargetView(pBackBuffer, nullptr, &g_mainRenderTargetView);
    pBackBuffer->Release();
    if (FAILED(hr) || !g_mainRenderTargetView) {
        g_mainRenderTargetView = nullptr;
        return false;
    }
    return true;
}

bool CreateDeviceD3D(HWND hWnd, bool smoke_test) {
    DXGI_SWAP_CHAIN_DESC sd{};
    sd.BufferCount = 2;
    sd.BufferDesc.Width = 0;
    sd.BufferDesc.Height = 0;
    sd.BufferDesc.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
    sd.BufferDesc.RefreshRate.Numerator = 60;
    sd.BufferDesc.RefreshRate.Denominator = 1;
    sd.Flags = DXGI_SWAP_CHAIN_FLAG_ALLOW_MODE_SWITCH;
    sd.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT;
    sd.OutputWindow = hWnd;
    sd.SampleDesc.Count = 1;
    sd.SampleDesc.Quality = 0;
    sd.Windowed = TRUE;
    // The smoke run can submit frames on an unattended desktop with a flip-model chain.
    sd.SwapEffect = smoke_test ? DXGI_SWAP_EFFECT_FLIP_DISCARD : DXGI_SWAP_EFFECT_DISCARD;

    const D3D_FEATURE_LEVEL feature_levels[] = {
        D3D_FEATURE_LEVEL_11_0,
        D3D_FEATURE_LEVEL_10_0
    };
    D3D_FEATURE_LEVEL feature_level{};

    HRESULT res = D3D11CreateDeviceAndSwapChain(
        nullptr, D3D_DRIVER_TYPE_HARDWARE, nullptr, 0,
        feature_levels, 2, D3D11_SDK_VERSION,
        &sd, &g_pSwapChain, &g_pd3dDevice, &feature_level, &g_pd3dDeviceContext);

    if (res == DXGI_ERROR_UNSUPPORTED || FAILED(res)) {
        res = D3D11CreateDeviceAndSwapChain(
            nullptr, D3D_DRIVER_TYPE_WARP, nullptr, 0,
            feature_levels, 2, D3D11_SDK_VERSION,
            &sd, &g_pSwapChain, &g_pd3dDevice, &feature_level, &g_pd3dDeviceContext);
    }

    if (FAILED(res)) {
        return false;
    }

    return CreateRenderTarget();
}

void CleanupDeviceD3D() {
    CleanupRenderTarget();
    if (g_pSwapChain) {
        g_pSwapChain->Release();
        g_pSwapChain = nullptr;
    }
    if (g_pd3dDeviceContext) {
        g_pd3dDeviceContext->Release();
        g_pd3dDeviceContext = nullptr;
    }
    if (g_pd3dDevice) {
        g_pd3dDevice->Release();
        g_pd3dDevice = nullptr;
    }
}

void ShutdownDx11Backend() {
    if (g_Dx11BackendInitialized) {
        ImGui_ImplDX11_Shutdown();
        g_Dx11BackendInitialized = false;
    }
}

bool RecreateDeviceD3D(HWND hWnd, bool smoke_test) {
    ShutdownDx11Backend();
    CleanupDeviceD3D();
    if (!CreateDeviceD3D(hWnd, smoke_test)) {
        CleanupDeviceD3D();
        return false;
    }
    if (!ImGui_ImplDX11_Init(g_pd3dDevice, g_pd3dDeviceContext)) {
        CleanupDeviceD3D();
        return false;
    }
    g_Dx11BackendInitialized = true;
    return true;
}

LRESULT WINAPI WndProc(HWND hWnd, UINT msg, WPARAM wParam, LPARAM lParam) {
    if (ImGui_ImplWin32_WndProcHandler(hWnd, msg, wParam, lParam)) {
        return TRUE;
    }

    switch (msg) {
    case WM_SIZE:
        if (wParam == SIZE_MINIMIZED) {
            return 0;
        }
        g_ResizeWidth = LOWORD(lParam);
        g_ResizeHeight = HIWORD(lParam);
        return 0;

    case WM_SYSCOMMAND:
        if ((wParam & 0xfff0) == SC_KEYMENU) {
            return 0;
        }
        break;

    case WM_DPICHANGED: {
        const UINT new_dpi = HIWORD(wParam);
        if (new_dpi > 0) {
            g_PendingDpiScale = static_cast<float>(new_dpi) / 96.0f;
        }
        const RECT* suggested = reinterpret_cast<const RECT*>(lParam);
        SetWindowPos(
            hWnd, nullptr,
            suggested->left, suggested->top,
            suggested->right - suggested->left,
            suggested->bottom - suggested->top,
            SWP_NOZORDER | SWP_NOACTIVATE);
        return 0;
    }

    case WM_DESTROY:
        PostQuitMessage(0);
        return 0;
    }

    return DefWindowProcW(hWnd, msg, wParam, lParam);
}

} // namespace

int main(int argc, char** argv) {
    bool smoke_test = false;
    for (int i = 1; i < argc; ++i) {
        if (std::strcmp(argv[i], "--smoke-test") == 0) {
            smoke_test = true;
        }
    }

    const HRESULT com_hr = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED | COINIT_DISABLE_OLE1DDE);
    const bool com_initialized = SUCCEEDED(com_hr);

    ImGui_ImplWin32_EnableDpiAwareness();

    WNDCLASSEXW wc{};
    wc.cbSize = sizeof(WNDCLASSEXW);
    wc.style = CS_CLASSDC;
    wc.lpfnWndProc = WndProc;
    wc.hInstance = GetModuleHandleW(nullptr);
    wc.hIcon = static_cast<HICON>(LoadImageW(
        wc.hInstance,
        MAKEINTRESOURCEW(IDI_WAVEDOCK_ICON),
        IMAGE_ICON,
        GetSystemMetrics(SM_CXICON),
        GetSystemMetrics(SM_CYICON),
        LR_DEFAULTCOLOR | LR_SHARED));
    wc.hIconSm = static_cast<HICON>(LoadImageW(
        wc.hInstance,
        MAKEINTRESOURCEW(IDI_WAVEDOCK_ICON),
        IMAGE_ICON,
        GetSystemMetrics(SM_CXSMICON),
        GetSystemMetrics(SM_CYSMICON),
        LR_DEFAULTCOLOR | LR_SHARED));
    if (smoke_test && (wc.hIcon == nullptr || wc.hIconSm == nullptr)) {
        if (com_initialized) CoUninitialize();
        return 2;
    }
    wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
    wc.lpszClassName = L"WaveDockWindowClass";
    RegisterClassExW(&wc);

    const float sys_dpi = ImGui_ImplWin32_GetDpiScaleForHwnd(nullptr);
    const int init_w = static_cast<int>(1440.0f * std::clamp(sys_dpi, 1.0f, 2.5f));
    const int init_h = static_cast<int>(900.0f * std::clamp(sys_dpi, 1.0f, 2.5f));

    HWND hwnd = CreateWindowW(
        wc.lpszClassName,
        L"WaveDock - 现代高性能串口示波器",
        WS_OVERLAPPEDWINDOW,
        CW_USEDEFAULT, CW_USEDEFAULT,
        init_w, init_h,
        nullptr, nullptr, wc.hInstance, nullptr);

    if (!hwnd) {
        UnregisterClassW(wc.lpszClassName, wc.hInstance);
        if (com_initialized) CoUninitialize();
        return 1;
    }

    if (!CreateDeviceD3D(hwnd, smoke_test)) {
        CleanupDeviceD3D();
        DestroyWindow(hwnd);
        UnregisterClassW(wc.lpszClassName, wc.hInstance);
        if (com_initialized) CoUninitialize();
        return 1;
    }

    ShowWindow(hwnd, smoke_test ? SW_SHOWNOACTIVATE : SW_SHOWDEFAULT);
    UpdateWindow(hwnd);

    IMGUI_CHECKVERSION();
    ImGui::CreateContext();
    ImPlot::CreateContext();

    ImGuiIO& io = ImGui::GetIO();
    io.ConfigFlags |= ImGuiConfigFlags_NavEnableKeyboard;
    io.ConfigFlags |= ImGuiConfigFlags_DockingEnable;
    io.IniFilename = smoke_test ? nullptr : "wavedock_layout.ini";

    float current_dpi = std::clamp(ImGui_ImplWin32_GetDpiScaleForHwnd(hwnd), 1.0f, 3.0f);
    wavedock::ThemeFonts fonts = wavedock::load_fonts(io, current_dpi);
    wavedock::apply_theme(true, hwnd, current_dpi);

    ImGui_ImplWin32_Init(hwnd);
    if (ImGui_ImplDX11_Init(g_pd3dDevice, g_pd3dDeviceContext)) {
        g_Dx11BackendInitialized = true;
    } else {
        ImGui_ImplWin32_Shutdown();
        ImPlot::DestroyContext();
        ImGui::DestroyContext();
        CleanupDeviceD3D();
        DestroyWindow(hwnd);
        UnregisterClassW(wc.lpszClassName, wc.hInstance);
        if (com_initialized) CoUninitialize();
        return 1;
    }

    int exit_code = 0;

    {
        wavedock::App app(hwnd, current_dpi, fonts);
        if (smoke_test) {
            app.enable_smoke_test_mode();
        }

        const float clear_col[4] = {0.06f, 0.07f, 0.09f, 1.00f};
        bool done = false;
        int smoke_rendered_frames = 0;
        int smoke_occluded_ticks = 0;
        bool smoke_resized = false;
        bool smoke_dpi_rebuilt = false;

        while (!done) {
            MSG msg;
            while (PeekMessageW(&msg, nullptr, 0U, 0U, PM_REMOVE)) {
                TranslateMessage(&msg);
                DispatchMessageW(&msg);
                if (msg.message == WM_QUIT) {
                    done = true;
                }
            }
            if (done) {
                break;
            }

            if (g_SwapChainOccluded) {
                if (g_pSwapChain->Present(0, DXGI_PRESENT_TEST) == DXGI_STATUS_OCCLUDED) {
                    app.tick();
                    if (smoke_test && ++smoke_occluded_ticks > 200) {
                        break;
                    }
                    Sleep(10);
                    continue;
                }
                g_SwapChainOccluded = false;
            }

            const bool smoke_resize_now = smoke_test && smoke_rendered_frames == 5 && !smoke_resized;
            const bool smoke_dpi_now = smoke_test && smoke_rendered_frames == 7 && !smoke_dpi_rebuilt;
            if (smoke_resize_now) {
                g_ResizeWidth = 1280;
                g_ResizeHeight = 720;
            }
            if (smoke_dpi_now) {
                g_PendingDpiScale = std::abs(current_dpi - 1.25f) > 0.01f ? 1.25f : 1.5f;
            }

            if (g_ResizeWidth != 0 && g_ResizeHeight != 0) {
                const UINT rw = g_ResizeWidth;
                const UINT rh = g_ResizeHeight;
                g_ResizeWidth = 0;
                g_ResizeHeight = 0;

                CleanupRenderTarget();
                const HRESULT rhr = g_pSwapChain->ResizeBuffers(0, rw, rh, DXGI_FORMAT_UNKNOWN, 0);
                if (rhr == DXGI_ERROR_DEVICE_REMOVED || rhr == DXGI_ERROR_DEVICE_RESET) {
                    if (!RecreateDeviceD3D(hwnd, smoke_test)) {
                        exit_code = 1;
                        break;
                    }
                } else if (SUCCEEDED(rhr)) {
                    if (!CreateRenderTarget()) {
                        exit_code = 1;
                        break;
                    }
                    if (smoke_resize_now) {
                        smoke_resized = true;
                    }
                } else {
                    // Attempt recovery of RTV on transient resize failure
                    if (!CreateRenderTarget()) {
                        exit_code = 1;
                        break;
                    }
                }
            }

            if (g_PendingDpiScale > 0.0f) {
                const float next_dpi = std::clamp(g_PendingDpiScale, 1.0f, 3.0f);
                g_PendingDpiScale = 0.0f;
                if (std::abs(next_dpi - current_dpi) > 0.01f) {
                    current_dpi = next_dpi;
                    fonts = wavedock::load_fonts(io, current_dpi);
                    wavedock::apply_theme(app.dark_mode(), hwnd, current_dpi);
                    app.on_dpi_changed(current_dpi, fonts);
                    if (smoke_dpi_now) {
                        smoke_dpi_rebuilt = true;
                    }
                }
            }

            if (smoke_test) {
                app.step_smoke_test_frame(smoke_rendered_frames);
            }
            app.tick();

            ImGui_ImplDX11_NewFrame();
            ImGui_ImplWin32_NewFrame();
            ImGui::NewFrame();

            app.render();

            ImGui::Render();
            ImDrawData* draw_data = ImGui::GetDrawData();
            const bool can_render = g_mainRenderTargetView && g_pd3dDeviceContext;
            if (can_render) {
                g_pd3dDeviceContext->OMSetRenderTargets(1, &g_mainRenderTargetView, nullptr);
                g_pd3dDeviceContext->ClearRenderTargetView(g_mainRenderTargetView, clear_col);
                ImGui_ImplDX11_RenderDrawData(draw_data);
            }

            const UINT sync_interval = smoke_test ? 0u : 1u;
            const HRESULT phr = g_pSwapChain->Present(sync_interval, 0);
            if (phr == DXGI_ERROR_DEVICE_REMOVED || phr == DXGI_ERROR_DEVICE_RESET) {
                if (!RecreateDeviceD3D(hwnd, smoke_test)) {
                    exit_code = 1;
                    break;
                }
            }
            g_SwapChainOccluded = (phr == DXGI_STATUS_OCCLUDED);

            if (smoke_test) {
                if (g_SwapChainOccluded) {
                    if (++smoke_occluded_ticks > 200) {
                        break;
                    }
                } else if (phr == S_OK && can_render && draw_data && draw_data->TotalVtxCount > 0) {
                    smoke_occluded_ticks = 0;
                    if (++smoke_rendered_frames >= 10) {
                        done = true;
                    }
                } else {
                    exit_code = 1;
                    break;
                }
            }
        }
        if (smoke_test) {
            const bool passed = exit_code == 0 && smoke_rendered_frames >= 10 &&
                                smoke_resized && smoke_dpi_rebuilt;
            std::fprintf(passed ? stdout : stderr,
                         "WaveDock smoke test %s: rendered=%d, resize(frame 5)=%s, DPI(frame 7)=%s, "
                         "consecutive occluded ticks=%d\n",
                         passed ? "passed" : "failed", smoke_rendered_frames,
                         smoke_resized ? "ok" : "missing", smoke_dpi_rebuilt ? "ok" : "missing",
                         smoke_occluded_ticks);
            if (!passed) {
                exit_code = 1;
            }
        }
    }

    ImPlot::DestroyContext();
    ShutdownDx11Backend();
    ImGui_ImplWin32_Shutdown();
    ImGui::DestroyContext();

    CleanupDeviceD3D();
    DestroyWindow(hwnd);
    UnregisterClassW(wc.lpszClassName, wc.hInstance);
    if (com_initialized) {
        CoUninitialize();
    }

    return exit_code;
}
