// Screen capture -> GPU color conversion -> GPU encoder -> replay buffer.
#pragma once

#include "pacer.h"
#include "replay_buffer.h"

#include <atomic>
#include <thread>

#include <winrt/Windows.Foundation.h>
#include <winrt/Windows.Graphics.Capture.h>
#include <winrt/Windows.Graphics.DirectX.Direct3D11.h>

struct Target {
    HWND window = nullptr;         // capture this window...
    HMONITOR monitor = nullptr;    // ...or this whole monitor
};

struct VideoOptions {
    double megabitsPerSecond = 0;  // 0 = choose from the picture size
    int batch = 6;                 // frames handled per GPU visit; see "Results" in DESIGN.md
    std::string preset = "p4";
};

struct VideoStats {
    std::atomic<int64_t> shown{0}, repeated{0}, delivered{0};
    std::atomic<double> lastPicture{0};     // when Windows last gave us a new picture
    std::atomic<double> brightness{-1};     // 16 = black, -1 = not measured yet
    std::atomic<int> width{0}, height{0};
    std::atomic<bool> targetGone{false}, usingMonitor{false};
};

class VideoRecorder {
public:
    VideoRecorder(Target target, VideoOptions options, ReplayBuffer& buffer, double clockStart);
    ~VideoRecorder();
    VideoRecorder(const VideoRecorder&) = delete;

    void start();                           // throws if the target can't be captured or no encoder works
    void stop();
    void switchToMonitor();                 // black-window fallback; pictures freeze while the game is in the background
    VideoStats stats;
    std::atomic<bool> failed{false};
    std::string failure;

private:
    struct Impl;
    std::unique_ptr<Impl> impl;
};

// One-off brightness check of the monitor a window is on, to tell a blocked window from a loading screen.
double monitorBrightness(HWND window);
