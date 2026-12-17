// Keeps one audio source locked to the shared clock.
//
// Every audio device runs slightly fast or slow. Over a two-hour session that adds up to visible lip-sync error, so
// each source is stretched by a tiny, inaudible amount to stay on time. Big jumps (device hiccups) are re-synced at once.
#pragma once

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <vector>

// When a packet of sound started, in milliseconds on the PC's clock. `stamp` is what the device says, in 100 ns units.
// Some virtual devices (SteelSeries Sonar's and Oculus' microphones) calculate it in a 64-bit number that overflows once
// the PC has been on for 51.2 hours. From then on it is too early by 2^64 / 10^7, or a multiple of that. Trusting it would
// put the sound days in the past, and the track would be silent.
inline double packetStart(uint64_t stamp, bool unusable, double now, double length) {
    constexpr double wrap = 184467440.73709551616;                                    // milliseconds
    if (unusable || stamp == 0) return now - length;
    double ms = double(stamp) / 10000.0;
    ms += std::round((now - ms) / wrap) * wrap;
    return std::abs(now - ms) > 2000 ? now - length : ms;                             // still nonsense: go by when it arrived
}

class DriftResampler {
public:
    static constexpr double kRate = 48000;

    // `samples`: interleaved stereo. `stampPos`: where the first one belongs on the shared timeline, in samples.
    // Calls emit(int64_t position, const float* stereo, size_t frames) with evenly spaced output.
    template <class Emit>
    void feed(const float* samples, size_t frames, double stampPos, Emit&& emit) {
        if (!frames) return;
        if (!started || std::abs(stampPos - expected) > kRate * 0.06) {
            started = true;
            expected = stampPos;
            error = 0;
            outPos = int64_t(std::ceil(stampPos));
            phase = double(outPos) - stampPos;
            std::fill(std::begin(history), std::end(history), 0.f);
            ++resyncs;
        }
        // Smooth out timestamp jitter, then correct about 1/4 of the remaining error each second, at most 0.2%.
        error += (stampPos - expected - error) * std::min(1.0, double(frames) / (kRate * 0.5));
        const double stretch = 1 + std::clamp(error / kRate * 0.25, -0.002, 0.002);   // output samples per input sample
        const double step = 1 / stretch;

        out.clear();
        auto at = [&](ptrdiff_t i, int c) { return i < 0 ? history[(i + 3) * 2 + c] : samples[i * 2 + c]; };
        double p = phase;                                                             // position within this block, 2 samples delayed
        const double end = double(frames);
        while (p < end) {
            const auto i = ptrdiff_t(std::floor(p));
            const float t = float(p - double(i));
            for (int c = 0; c < 2; ++c) {
                const float a = at(i - 3, c), b = at(i - 2, c), d = at(i - 1, c), e = at(i, c);
                // Catmull-Rom interpolation between b and d
                out.push_back(b + 0.5f * t * (d - a + t * (2 * a - 5 * b + 4 * d - e + t * (3 * (b - d) + e - a))));
            }
            p += step;
        }
        phase = p - end;
        for (int i = 0; i < 3; ++i)
            for (int c = 0; c < 2; ++c) next[i * 2 + c] = at(ptrdiff_t(frames) - 3 + i, c);
        std::copy(std::begin(next), std::end(next), std::begin(history));

        const size_t produced = out.size() / 2;
        if (produced) emit(outPos - 2, out.data(), produced);                         // undo the 2-sample delay
        outPos += int64_t(produced);
        expected += double(frames) * stretch;
    }

    int resyncs = 0;
    double error = 0;       // smoothed timing error in samples, for diagnostics

private:
    bool started = false;
    double expected = 0, phase = 0;
    int64_t outPos = 0;
    float history[6]{}, next[6]{};
    std::vector<float> out;
};
