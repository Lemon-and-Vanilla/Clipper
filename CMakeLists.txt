cmake_minimum_required(VERSION 3.24)
project(clipper CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_MSVC_RUNTIME_LIBRARY "MultiThreaded")
add_compile_options(/W4 /permissive- /utf-8 /EHsc /Zi /MP)
add_link_options(/DEBUG /OPT:REF /OPT:ICF)
add_compile_definitions(UNICODE _UNICODE NOMINMAX WIN32_LEAN_AND_MEAN _WIN32_WINNT=0x0A00 _CRT_SECURE_NO_WARNINGS)

set(FFMPEG_DIR "" CACHE PATH "Unpacked FFmpeg LGPL shared build")

add_library(common STATIC src/common/base.cpp src/common/process.cpp src/common/settings.cpp)
target_link_libraries(common PUBLIC windowsapp ole32 shell32 user32)

add_library(clips STATIC src/recorder/clip_writer.cpp src/recorder/recording.cpp)
target_include_directories(clips SYSTEM PUBLIC "${FFMPEG_DIR}/include")
target_link_directories(clips PUBLIC "${FFMPEG_DIR}/lib")
target_link_libraries(clips PUBLIC common avcodec avformat avutil swresample)

add_executable(recorder src/recorder/main.cpp src/recorder/video.cpp src/recorder/audio.cpp)
target_link_libraries(recorder PRIVATE clips d3d11 dxgi dxguid dwmapi avrt mmdevapi)

include(cmake_lumen.cmake)
add_executable(agent WIN32 src/agent/main.cpp src/agent/games.cpp src/agent/recorder_process.cpp src/agent/ui.cpp src/agent/agent.rc)
target_include_directories(agent PRIVATE "${CMAKE_BINARY_DIR}/generated" "${CMAKE_SOURCE_DIR}/design/icon")
target_link_libraries(agent PRIVATE common gdiplus gdi32 shcore winmm advapi32)

add_executable(tests tests/tests.cpp src/agent/games.cpp)
target_link_libraries(tests PRIVATE clips psapi)
