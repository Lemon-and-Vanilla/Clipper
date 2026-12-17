cmake_minimum_required(VERSION 3.24)
project(milestone0 CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_MSVC_RUNTIME_LIBRARY "MultiThreaded")
add_compile_options(/W4 /permissive- /utf-8 /EHsc)
add_compile_definitions(UNICODE _UNICODE NOMINMAX WIN32_LEAN_AND_MEAN _WIN32_WINNT=0x0A00)

set(FFMPEG_DIR "" CACHE PATH "Unpacked FFmpeg LGPL shared build")

add_executable(capture_spike capture_spike.cpp)
target_include_directories(capture_spike SYSTEM PRIVATE "${FFMPEG_DIR}/include")
target_link_directories(capture_spike PRIVATE "${FFMPEG_DIR}/lib")
target_link_libraries(capture_spike PRIVATE avcodec avformat avutil d3d11 dxgi windowsapp user32 shell32 dwmapi winmm)

add_executable(audio_spike audio_spike.cpp)
target_link_libraries(audio_spike PRIVATE windowsapp ole32 mmdevapi user32)

add_executable(fake_game fake_game.cpp)
target_link_libraries(fake_game PRIVATE d3d11 dxgi d3dcompiler windowsapp user32 winmm)
