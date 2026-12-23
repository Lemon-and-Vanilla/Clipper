// The last N seconds of compressed video and audio, held in RAM.
//
// Packets are reference counted, so saving a clip just takes references: nothing is copied, recording never pauses,
// and old packets stay valid for as long as a slow hard drive needs to write them.
#pragma once

#include "../common/av.h"

#include <array>
#include <deque>
#include <functional>
#include <mutex>
#include <vector>

enum StreamId { kVideo, kMix, kGame, kMic, kVoice, kOther, kStreams };
inline const char* streamTitle(int id) {
    static const char* titles[] = {"Video", "Full mix", "Game", "Microphone", "Voice chat", "Everything else"};
    return titles[id];
}

struct StreamFormat {
    Params params;
    AVRational timeBase{1, 1};
};

struct Stored {
    double time;                       // shared-clock ms
    std::shared_ptr<AVPacket> packet;
};

using Formats = std::array<StreamFormat, kStreams>;

struct Snapshot {
    Formats formats;
    std::array<std::vector<Stored>, kStreams> packets;
    double start = 0, end = 0;
    bool empty() const { return packets[kVideo].empty(); }
};

// What a long recording is fed: every packet as it arrives, or (stream -1) new formats, which need a new file.
struct Fed {
    int stream = -1;
    Stored data{};
    std::shared_ptr<const Formats> formats;
};

class ReplayBuffer {
public:
    ReplayBuffer(double keepMs, size_t maxBytes) : keep(keepMs), limit(maxBytes) {}

    void setFormat(int stream, StreamFormat format) {
        std::lock_guard lock(mutex);
        formats[stream] = std::move(format);
        if (stream == kVideo) {                // a clip can't span two video formats
            dropAll();
            if (feed) feed({-1, {}, std::make_shared<Formats>(formats)});
        }
    }

    void push(int stream, double time, Packet packet) {
        std::lock_guard lock(mutex);
        bytes += size_t(packet->size);
        const bool key = packet->flags & AV_PKT_FLAG_KEY;
        streams[stream].push_back({time, std::shared_ptr<AVPacket>(packet.release(), AvDelete{})});
        newest[stream] = time;
        if (feed) feed({stream, streams[stream].back(), nullptr});
        if (stream == kVideo && key) keys.push_back(time);
        trim();
    }

    // Video from the last keyframe at or before `from`, with matching audio, up to `to`.
    Snapshot snapshot(double from, double to) {
        std::lock_guard lock(mutex);
        Snapshot s;
        s.formats = formats;
        if (keys.empty()) return s;
        s.start = keys.front();
        for (double k : keys) if (k <= from) s.start = k;
        for (int i = 0; i < kStreams; ++i)
            for (auto& p : streams[i]) if (p.time >= s.start - 0.01 && p.time < to) s.packets[i].push_back(p);
        s.end = s.packets[kVideo].empty() ? s.start : s.packets[kVideo].back().time + 1000.0 / 60;
        return s;
    }

    // Feeds `to` with everything from the last keyframe on, and from then on with each new packet; an empty one stops it.
    // It is called with the buffer locked, on the video and sound threads, so it must only take the packet and return.
    void follow(std::function<void(Fed)> to) {
        std::lock_guard lock(mutex);
        feed = std::move(to);
        if (!feed) return;
        feed({-1, {}, std::make_shared<Formats>(formats)});
        if (keys.empty()) return;
        for (int i = 0; i < kStreams; ++i)
            for (auto& p : streams[i]) if (p.time >= keys.back() - 0.01) feed({i, p, nullptr});
    }

    double newestTime(int stream) { std::lock_guard lock(mutex); return newest[stream]; }
    size_t size() { std::lock_guard lock(mutex); return bytes; }
    double seconds() { std::lock_guard lock(mutex); return keys.empty() ? 0 : (newest[kVideo] - keys.front()) / 1000; }
    void setKeep(double ms) { std::lock_guard lock(mutex); keep = ms; trim(); }

private:
    void popFront(int stream) { bytes -= size_t(streams[stream].front().packet->size); streams[stream].pop_front(); }
    void dropAll() {
        for (int i = 0; i < kStreams; ++i) while (!streams[i].empty()) popFront(i);
        keys.clear();
    }
    // Whole keyframe groups are dropped at once, and only when the next group alone still covers the full length.
    void trim() {
        while (keys.size() > 1 && (keys[1] <= newest[kVideo] - keep || bytes > limit)) {
            keys.pop_front();
            while (!streams[kVideo].empty() && streams[kVideo].front().time < keys.front()) popFront(kVideo);
        }
        // An encoder that never sends a second keyframe would otherwise grow without end: start over instead of eating the PC's memory.
        if (bytes > limit + limit / 2) dropAll();
        const double oldest = keys.empty() ? newest[kMix] - keep : keys.front();
        for (int i = kMix; i < kStreams; ++i) while (!streams[i].empty() && streams[i].front().time < oldest - 50) popFront(i);
    }

    std::mutex mutex;
    double keep;
    size_t limit, bytes = 0;
    Formats formats;
    std::function<void(Fed)> feed;
    std::array<std::deque<Stored>, kStreams> streams;
    std::array<double, kStreams> newest{};
    std::deque<double> keys;
};
