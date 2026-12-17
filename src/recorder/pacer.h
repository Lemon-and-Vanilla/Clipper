// Decides which captured frame to show at each 1/60 s step.
//
// Games rarely draw in step with our 60 fps grid, so simply taking the newest frame makes a 60 fps game stutter:
// sometimes two frames arrive in one step, then none. The pacer sees frames slightly after the fact, so it can line
// them up properly:
//   - game slower than about 75 fps: show every frame in order, repeating only when there really is nothing new
//   - game faster than that: pick the frame closest to each step, so motion stays even
#pragma once

#include <cmath>
#include <deque>
#include <optional>

template <class Frame>
class Pacer {
public:
    static constexpr double kStep = 1000.0 / 60;

    struct Entry { double stamp; Frame frame; };

    void add(double stamp, Frame frame) {
        if (lastStamp > 0) {
            const double gap = std::min(stamp - lastStamp, 100.0);
            interval = interval == 0 ? gap : interval * 0.93 + gap * 0.07;
        }
        lastStamp = stamp;
        waiting.push_back({stamp, std::move(frame)});
    }

    // Which new frame to show at this content time? nullopt means repeat the previous one.
    // Frames that will never be shown are handed to `drop`.
    template <class Drop>
    std::optional<Entry> pick(double contentTime, Drop&& drop) {
        if (waiting.empty()) return std::nullopt;
        size_t choice = 0;
        if (interval < kStep * 0.8) {
            while (choice + 1 < waiting.size() &&
                   std::abs(waiting[choice + 1].stamp - contentTime) <= std::abs(waiting[choice].stamp - contentTime)) ++choice;
            // The closest frame may still belong to a later step.
            if (waiting[choice].stamp > contentTime + kStep * 0.75) return std::nullopt;
        } else {
            // Too far behind (a hiccup, or the game sped up): catch up, but never by skipping more than needed.
            while (choice + 1 < waiting.size() && waiting[choice].stamp < contentTime - kStep * 1.5) ++choice;
            if (waiting[choice].stamp > contentTime + kStep * 0.9) return std::nullopt;
        }
        for (size_t i = 0; i < choice; ++i) { drop(waiting.front().frame); waiting.pop_front(); }
        Entry result = std::move(waiting.front());
        waiting.pop_front();
        return result;
    }

    template <class Drop>
    void clear(Drop&& drop) {
        for (auto& e : waiting) drop(e.frame);
        waiting.clear();
        interval = lastStamp = 0;
    }

    size_t size() const { return waiting.size(); }

private:
    std::deque<Entry> waiting;
    double interval = 0, lastStamp = 0;
};
