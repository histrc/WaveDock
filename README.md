<p align="center">
  <img src="assets/wavedock.png" width="96" alt="WaveDock Logo">
</p>

# WaveDock — 现代高性能 Windows 串口示波器与调参助手

基于 **C++20 + DirectX 11 + Dear ImGui (Docking) + ImPlot v1.1** 从零构建的轻量级现代串口上位机，专为解决传统工具（如 VOFA+）在**高频波形缩放手感、轴锁定、追踪解耦与 UI 自由定制**上的痛点而设计。

## 核心特性

- **极致丝滑的波形缩放体验**：
  - **追踪与回看自动解耦**：在画布中拖动或滚轮放大时自动暂停「实时追踪」，彻底避免查看历史毛刺时被新数据强行拉走。
  - **多维度单轴缩放**：悬停 X/Y 轴刻度滚轮直接单轴缩放；或使用 `Shift + 滚轮` 仅缩 X 轴时间窗、`Ctrl + 滚轮` 仅缩 Y 轴幅值、`Alt + 滚轮` 在保持实时追踪的同时缩放窗口宽度。
  - **VOFA+ 风格 Auto 自动缩放 & 无损追踪**：`Auto [A]` 仅持续自动适配当前滑块/视野范围内可见曲线的 Y 轴幅值，不改变 X 轴滑块位置；开启 `实时追踪 [F]` 完整保留当前 X 缩放时间窗宽与 Y 轴范围；支持 `Space` 暂停、`全览` 查看全部缓存、`R` 一键复位。
  - **底部交互式时间轴滑条**：在示波器下方实时显示全局缓存缩略图与当前可视窗口，支持拖动视口平移、拖拽左右边缘缩放时间窗口、点击轨道快速跳转。
  - **Min-Max 包络降采样**：支持 100k ~ 20M 点内存缓存，缩放百万点时保留全部高频尖刺与跳变边沿，帧率稳定。
- **双游标测量 & 智能点吸附 (Cursor A/B)**：支持游标与悬停自动吸附真实采样点（快捷键 `S` 切换 `吸附点 [S]`），实时拖拽测量 `A`、`B`、`Δt`、频率 `1/|Δt|`，以及各通道 `Y(A)`、`Y(B)`、`ΔY`、区间 `Min/Max` 和 `RMS`。
- **原生兼容 VOFA+ 协议**：支持 `FireWater (CSV)`、`JustFloat (Float32 + 00 00 80 7F)`、`KeyValue (键值对)`、`RawText (纯文本)`。
- **内置仿真信号发生器**：无需硬件即可开启 `100Hz ~ 5kHz` 多通道（阶跃目标、欠阻尼 PID 响应、转速、带尖峰电流）模拟测试。
- **VOFA+ 风格调参控件 & 收发终端**：支持参数滑块（拖动即发/松手发送）、自定义指令按钮、ASCII/HEX 收发、关键字过滤、定时发送与 UTF-8 CSV 导出。
- **原生 Win32 + DX11 便携单文件**：无 Qt/Electron/MSYS2 运行库依赖，自带深色/浅色主题及 Windows 沉浸式深色标题栏，支持任意窗口拖拽停靠分屏。

## 目录结构（二次开发与 UI 魔改指南）

```text
├── CMakeLists.txt                # CMake 构建配置（自动 FetchContent 拉取 ImGui & ImPlot）
├── assets/
│   ├── wavedock.ico              # Windows 多尺寸应用图标（16~256px）
│   ├── wavedock.png              # 512px 高清图标原图
│   └── wavedock.rc               # Windows 资源脚本（将图标嵌入 exe）
├── src/
│   ├── main.cpp                  # Win32 窗口、DPI 感知、DirectX 11 初始化与主循环
│   ├── resource.h                # Windows 资源 ID 定义
│   ├── app/
│   │   ├── App.hpp / .cpp        # 主应用协调器、数据管线、默认 Docking 布局定义
│   ├── serial/
│   │   ├── SerialPort.hpp / .cpp # Win32 SetupAPI 串口枚举与后台异步高吞吐读取线程
│   ├── protocol/
│   │   ├── ProtocolParser.hpp/.cpp # FireWater / JustFloat / KeyValue 增量协议解析器
│   ├── core/
│   │   ├── TimeSeriesStore.hpp/.cpp # 时序环形存储、Min-Max 降采样、区间统计、线性插值
│   │   ├── SignalSimulator.hpp/.cpp # 多通道内建模拟信号生成器
│   │   ├── CsvExporter.hpp / .cpp   # UTF-8 CSV 导出
│   │   └── FormatTemplate.hpp/.cpp  # 安全数值模板格式化
│   └── ui/                       # ★ 修改 UI 外观、布局和交互只需改这里 ★
│       ├── Theme.hpp / .cpp      # 主题配色（Obsidian Dark / Slate Light）、字体加载、波形色板
│       ├── TopBar.hpp / .cpp     # 顶部连接控制条与性能状态栏
│       ├── PlotPanel.hpp / .cpp  # 核心示波器画布、缩放状态机、双游标测量 HUD
│       ├── ChannelPanel.hpp/.cpp # 左侧通道开关、颜色、Y1/Y2 双轴切换、统计与导出
│       ├── TerminalPanel.hpp/.cpp# 收发日志终端、HEX/过滤/定时发送
│       └── ControlPanel.hpp/.cpp # VOFA+ 风格 PID 滑块与快捷指令按钮面板
└── tests/
    └── test_core.cpp             # 协议解析、降采样、统计与 CSV 导出单元测试
```

## 编译与运行（Windows · CMake + Ninja + MSYS2 UCRT64）

```powershell
# 0. 确保 MSYS2 UCRT64 在 PATH 最前（请按本机实际安装目录调整，例如 D:\msys64\ucrt64\bin）
$env:PATH = "C:\msys64\ucrt64\bin;$env:PATH"

# 1. 配置构建（Release 模式，首次配置会自动下载 ImGui v1.93.0-docking 与 ImPlot v1.1）
cmake -S . -B build -G Ninja -DCMAKE_BUILD_TYPE=Release `
  -DCMAKE_C_COMPILER=C:/msys64/ucrt64/bin/gcc.exe `
  -DCMAKE_CXX_COMPILER=C:/msys64/ucrt64/bin/g++.exe

# 2. 编译（生成零外部 MSYS2 DLL 依赖的纯便携单文件 WaveDock.exe）
cmake --build build --parallel

# 3. 运行单元测试
ctest --test-dir build --output-on-failure

# 4. 启动程序
.\build\WaveDock.exe
```

> 也可以直接把项目用 MSVC / Visual Studio 2022 打开 `CMakeLists.txt` 进行构建。
