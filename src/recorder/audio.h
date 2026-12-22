// Records every sound-making app separately, sorts them into tracks, mixes and compresses them.
#pragma once

#include "replay_buffer.h"
#include "../common/settings.h"

#include <array>
#include <atomic>
#include <functional>
#include <string>

struct AudioStats {
    std::array<std::atomic<float>, kStreams> peak{};     // loudest sample since last read, per track
    std::atomic<bool> micWorking{false}, micFellBack{false};
    std::atomic<float> micPeak{0};
    std::atomic<double> micLastSound{0};                 // last time the mic was above digital silence
    std::atomic<int> apps{0}, resyncs{0}, glitches{0};
    std::atomic<double> soundFailedAt{0};                // last time mixing broke down (it starts again by itself); 0 = never
};

class AudioRecorder {
public:
    // gameProcess 0 = no game: everything except voice chat goes to "Everything else".
    AudioRecorder(const Settings& settings, DWORD gameProcess, ReplayBuffer& buffer, double clockStart);
    ~AudioRecorder();
    void start();
    void stop();
    void update(const Settings& settings);               // new volumes, apps or mic, without losing what's recorded
    AudioStats stats;

private:
    struct Impl;
    std::unique_ptr<Impl> impl;
};

struct MicInfo { std::wstring name; bool isDefault; };
std::vector<MicInfo> listMicrophones();
// Reports one mic's level 20 times a second until `level` returns false. For the settings window.
void meterMicrophone(const std::wstring& name, const std::function<bool(float)>& level);
