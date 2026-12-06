cmake_minimum_required(VERSION 3.24)
project(LiteMediaViewer LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

if(NOT DEFINED MPV_ROOT)
    set(MPV_ROOT "${CMAKE_SOURCE_DIR}/third_party/mpv")
endif()

find_path(MPV_INCLUDE_DIR
    NAMES mpv/client.h
    PATHS "${MPV_ROOT}/include" "${MPV_ROOT}"
    REQUIRED
)

find_library(MPV_LIBRARY
    NAMES mpv libmpv
    PATHS "${MPV_ROOT}" "${MPV_ROOT}/lib"
    REQUIRED
)

add_executable(LiteMediaViewer WIN32
    src/main.cpp
    src/system_controls.cpp
    src/mpv_engine.cpp
    src/folder_scanner.cpp
    src/overlay_ui.cpp
    src/app.rc
)

target_include_directories(LiteMediaViewer PRIVATE
    "${CMAKE_SOURCE_DIR}/src"
    "${MPV_INCLUDE_DIR}"
)

target_compile_definitions(LiteMediaViewer PRIVATE
    UNICODE
    _UNICODE
    WIN32_LEAN_AND_MEAN
    NOMINMAX
    _WIN32_WINNT=0x0A00
    WINVER=0x0A00
)

if(MSVC)
    # Baseline x86_64 (SSE2 only — NO /arch:AVX2) for older Celeron/Pentium compatibility
    target_compile_options(LiteMediaViewer PRIVATE
        /W4
        /permissive-
        /EHsc
        /utf-8
        $<$<CONFIG:Release>:/O2 /Oi /GL /Gy>
    )
    target_link_options(LiteMediaViewer PRIVATE
        /SUBSYSTEM:WINDOWS
        /MANIFEST:NO
        $<$<CONFIG:Release>:/LTCG /OPT:REF /OPT:ICF>
    )
endif()

target_link_libraries(LiteMediaViewer PRIVATE
    "${MPV_LIBRARY}"
    d2d1
    dwrite
    dxva2
    ole32
    oleaut32
    wbemuuid
    shlwapi
    shell32
    dwmapi
    mmdevapi
    comdlg32
    user32
    gdi32
    advapi32
)