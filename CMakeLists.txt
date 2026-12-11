cmake_minimum_required(VERSION 3.24)
project(WaveDock LANGUAGES CXX RC)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

include(FetchContent)
include(CTest)

FetchContent_Declare(
    imgui
    GIT_REPOSITORY https://github.com/ocornut/imgui.git
    GIT_TAG v1.93.0-docking
    GIT_SHALLOW TRUE
)

FetchContent_Declare(
    implot
    GIT_REPOSITORY https://github.com/epezent/implot.git
    GIT_TAG v1.1
    GIT_SHALLOW TRUE
)

FetchContent_MakeAvailable(imgui implot)

add_library(imgui_implot STATIC
    ${imgui_SOURCE_DIR}/imgui.cpp
    ${imgui_SOURCE_DIR}/imgui_draw.cpp
    ${imgui_SOURCE_DIR}/imgui_tables.cpp
    ${imgui_SOURCE_DIR}/imgui_widgets.cpp
    ${imgui_SOURCE_DIR}/backends/imgui_impl_win32.cpp
    ${imgui_SOURCE_DIR}/backends/imgui_impl_dx11.cpp
    ${implot_SOURCE_DIR}/implot.cpp
    ${implot_SOURCE_DIR}/implot_items.cpp
)

target_include_directories(imgui_implot PUBLIC
    ${imgui_SOURCE_DIR}
    ${imgui_SOURCE_DIR}/backends
    ${implot_SOURCE_DIR}
)

target_compile_definitions(imgui_implot PUBLIC
    NOMINMAX
    UNICODE
    _UNICODE
)

if(MSVC)
    target_compile_options(imgui_implot PRIVATE /W0 /utf-8)
else()
    target_compile_options(imgui_implot PRIVATE -w -finput-charset=UTF-8 -fexec-charset=UTF-8)
endif()

add_library(wavedock_core STATIC
    src/core/TimeSeriesStore.cpp
    src/core/SignalSimulator.cpp
    src/core/CsvExporter.cpp
    src/core/FormatTemplate.cpp
    src/core/NumberFormat.cpp
    src/core/RateMeter.cpp
    src/core/SerialTimestampAssigner.cpp
    src/protocol/ProtocolParser.cpp
    src/serial/SerialPort.cpp
)

target_include_directories(wavedock_core PUBLIC
    ${CMAKE_CURRENT_SOURCE_DIR}/src
)

target_compile_definitions(wavedock_core PUBLIC
    NOMINMAX
    UNICODE
    _UNICODE
    WIN32_LEAN_AND_MEAN
)

target_link_libraries(wavedock_core PUBLIC
    setupapi
    advapi32
)

if(MSVC)
    target_compile_options(wavedock_core PRIVATE /W4 /utf-8)
else()
    target_compile_options(wavedock_core PRIVATE -Wall -Wextra -Wpedantic -finput-charset=UTF-8 -fexec-charset=UTF-8)
endif()

add_executable(WaveDock
    src/main.cpp
    src/app/App.cpp
    src/ui/Theme.cpp
    src/ui/TopBar.cpp
    src/ui/PlotPanel.cpp
    src/ui/ChannelPanel.cpp
    src/ui/TerminalPanel.cpp
    src/ui/ControlPanel.cpp
    assets/wavedock.rc
)

target_include_directories(WaveDock PRIVATE
    ${CMAKE_CURRENT_SOURCE_DIR}/src
    ${CMAKE_CURRENT_SOURCE_DIR}/assets
)

target_link_libraries(WaveDock PRIVATE
    wavedock_core
    imgui_implot
    d3d11
    d3dcompiler
    dxgi
    dwmapi
    setupapi
    imm32
    comdlg32
    ole32
    uuid
    gdi32
    user32
    shell32
)

if(MSVC)
    target_compile_options(WaveDock PRIVATE $<$<COMPILE_LANGUAGE:CXX>:/W4 /utf-8>)
    set_target_properties(WaveDock PROPERTIES WIN32_EXECUTABLE TRUE)
    target_link_options(WaveDock PRIVATE /ENTRY:mainCRTStartup)
else()
    target_compile_options(WaveDock PRIVATE
        $<$<COMPILE_LANGUAGE:CXX>:-Wall -Wextra -Wpedantic -finput-charset=UTF-8 -fexec-charset=UTF-8>
    )
    target_link_options(WaveDock PRIVATE
        -mwindows
        -static-libgcc
        -static-libstdc++
        -Wl,-Bstatic,--whole-archive,-lwinpthread,--no-whole-archive,-Bdynamic
    )
endif()

if(BUILD_TESTING)
    add_executable(wavedock_tests
        tests/test_core.cpp
    )

    target_link_libraries(wavedock_tests PRIVATE
        wavedock_core
        setupapi
    )

    if(MSVC)
        target_compile_options(wavedock_tests PRIVATE /W4 /utf-8)
    else()
        target_compile_options(wavedock_tests PRIVATE -Wall -Wextra -Wpedantic -finput-charset=UTF-8 -fexec-charset=UTF-8)
        target_link_options(wavedock_tests PRIVATE
            -static-libgcc
            -static-libstdc++
            -Wl,-Bstatic,--whole-archive,-lwinpthread,--no-whole-archive,-Bdynamic
        )
    endif()

    add_test(NAME wavedock_tests COMMAND wavedock_tests)
endif()
