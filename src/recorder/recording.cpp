#include "recording.h"
#include "clip_writer.h"

#include <algorithm>

namespace fs = std::filesystem;

static constexpr double kGap = 30000;                      // longer than this without anything means the PC slept: use a new file

struct LongRecording::File {
    fs::path path, unfinished;
    bool elsewhere = false;
    std::shared_ptr<const Formats> formats;
    std::array<AVStream*, kStreams> out{};
    std::array<int64_t, kStreams> last{};
    double start = 0, end = 0;
    Packet packet{av_packet_alloc()};
    AVFormatContext* mux = nullptr;
    ~File() {
        if (mux && mux->pb) avio_closep(&mux->pb);
        avformat_free_context(mux);
    }

    void write(int stream, const Stored& stored) {
        if (!out[stream] || stored.time < start - 0.01) return;
        stampPacket(packet.get(), stored, start, (*formats)[stream].timeBase, out[stream]);
        if (packet->dts <= last[stream]) { av_packet_unref(packet.get()); return; }     // a clock that stepped back must not end the recording
        last[stream] = packet->dts;
        if (stream == kVideo) end = stored.time + 1000.0 / 60;
        checkAv(av_interleaved_write_frame(mux, packet.get()), "writing");
    }
};

static uint64_t freeOn(const fs::path& folder) {
    std::error_code problem;
    const auto space = fs::space(folder, problem);
    if (problem) throw std::runtime_error("can't use the folder " + utf8(folder.wstring()));
    return space.available;
}

std::unique_ptr<LongRecording::File> LongRecording::open(const fs::path& folder, std::shared_ptr<const Formats> formats, double start) {
    auto make = [&](const fs::path& root, bool elsewhere) {
        std::error_code problem;
        fs::create_directories(root, problem);
        freeOn(root);                                      // throws if it isn't there
        auto file = std::make_unique<File>();
        file->path = clipPath(root, name, L" recording");
        file->unfinished = file->path.wstring() + L".recording";
        file->elsewhere = elsewhere;
        file->formats = formats;
        file->start = file->end = start;
        file->last.fill(INT64_MIN);
        fs::create_directories(file->path.parent_path());

        const std::string target = utf8(file->unfinished.wstring());
        checkAv(avformat_alloc_output_context2(&file->mux, nullptr, "mp4", target.c_str()), "MP4");
        for (int i = 0; i < kStreams; ++i) if ((*formats)[i].params) file->out[i] = addStream(file->mux, i, (*formats)[i]);
        av_dict_set(&file->mux->metadata, "title", utf8(name).c_str(), 0);
        file->mux->flags |= AVFMT_FLAG_FLUSH_PACKETS;
        file->mux->max_interleave_delta = 1000000;         // don't hold the picture back for long when the sound stops
        checkAv(avio_open(&file->mux->pb, target.c_str(), AVIO_FLAG_WRITE), "opening the file");
        AVDictionary* options = nullptr;
        // Every second is complete on its own. At the end the index is added and it becomes an ordinary MP4.
        av_dict_set(&options, "movflags", "+hybrid_fragmented+frag_keyframe", 0);
        const int header = avformat_write_header(file->mux, &options);
        av_dict_free(&options);
        checkAv(header, "MP4 header");
        return file;
    };
    std::unique_ptr<File> file;
    try { file = make(folder, false); }
    catch (const std::exception& e) {
        logLine("can't record to %ls: %s", folder.c_str(), e.what());
        const fs::path other = fallbackClips();
        if (other.empty() || other == folder) throw;
        file = make(other, true);
    }
    say("recording\t" + utf8(file->path.wstring()) + (file->elsewhere ? "\telsewhere" : ""));
    return file;
}

void LongRecording::close(std::unique_ptr<File>& file, const std::string& reason) {
    // If this fails, because the drive is full or gone, everything up to the last second is still there and playable.
    if (const int e = av_write_trailer(file->mux); e < 0) logLine("the recording's index couldn't be written (%d)", e);
    avio_closep(&file->mux->pb);
    fs::path path = file->path;
    try { settle(file->unfinished, path); }
    catch (const std::exception& e) { logLine("the recording keeps its unfinished name: %s", e.what()); path = file->unfinished; }
    char seconds[32];
    snprintf(seconds, sizeof seconds, "%.1f", (file->end - file->start) / 1000);
    last = "recorded\t" + utf8(path.wstring()) + "\t" + seconds + "\t";
    lastElsewhere = file->elsewhere;
    say(last + reason + (lastElsewhere ? "\telsewhere" : ""));
    file.reset();
}

void LongRecording::take(Fed fed) {
    {
        std::lock_guard lock(mutex);
        if (slow) return;
        if (fed.data.packet) queued += size_t(fed.data.packet->size);
        if (queued > mostQueued) { slow = fellBehind = true; if (ending.empty()) ending = "slow"; }
        else queue.push_back(std::move(fed));
    }
    wake.notify_all();
}

void LongRecording::start(const fs::path& folder) {
    std::lock_guard one(control);
    if (over) { say("record-failed\tthe game has closed"); return; }
    {
        std::lock_guard lock(mutex);
        if (running && ending.empty()) return;             // already recording
        // The one before is still being finished, maybe on a drive that is stuck. Don't wait: saves and "status" come through here too.
        if (running) { again = folder; return; }
        running = true;
        reset();
    }
    if (thread.joinable()) thread.join();                  // it has ended
    thread = std::thread([this, to = folder]() mutable {
        while (true) {
            run(to);
            std::lock_guard lock(mutex);
            if (!again) { running = false; return; }
            to = *again;
            reset();
        }
    });
}

void LongRecording::reset() {
    again.reset();
    queue.clear();
    queued = 0;
    slow = false;
    endAt = giveUp = 0;
    ending.clear();
}

void LongRecording::stop(const char* reason, bool live) {
    std::lock_guard one(control);
    end(reason, live);
}

void LongRecording::end(const char* reason, bool live) {
    {
        std::lock_guard lock(mutex);
        again.reset();
        if (ending.empty()) { ending = reason; endAt = nowMs(); giveUp = endAt + 2000; }
        if (!live) giveUp = 0;
    }
    wake.notify_all();
}

void LongRecording::finish(const char* reason, bool live) {
    std::lock_guard one(control);
    over = true;
    end(reason, live);
    if (thread.joinable()) thread.join();
}

void LongRecording::run(fs::path folder) {
    SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_BELOW_NORMAL);
    std::unique_ptr<File> file;
    std::string reason;
    bool any = false;
    try {
        fs::path root = folder;
        std::error_code ignored;
        fs::create_directories(root, ignored);
        uint64_t left = UINT64_MAX;
        try { left = freeOn(root); } catch (const std::exception&) {}      // open() then tries the other folder
        if (left < keepFree) throw std::runtime_error("the drive has less than " + std::to_string(keepFree >> 30) + " GB free");

        std::shared_ptr<const Formats> formats;
        std::vector<Fed> early;                            // sound that arrived before the picture it belongs to
        double seenVideo = 0, seenSound = 0, checked = nowMs();
        buffer.follow([this](Fed fed) { take(std::move(fed)); });
        while (reason.empty()) {
            std::deque<Fed> now;
            double until = 0, limit = 0;
            std::string why;
            {
                std::unique_lock lock(mutex);
                wake.wait_for(lock, std::chrono::milliseconds(50), [&] { return !queue.empty(); });
                now.swap(queue);
                queued = 0;
                why = ending; until = endAt; limit = giveUp;
            }
            for (auto& fed : now) {
                if (fed.stream < 0) {                      // the picture has a new size
                    if (file) close(file, "next");
                    formats = fed.formats;
                    early.clear();
                    continue;
                }
                const double time = fed.data.time;
                (fed.stream == kVideo ? seenVideo : seenSound) = time;
                if (until > 0 && time >= until) continue;
                if (file && time > file->end + kGap) close(file, "next");
                if (!file) {
                    if (fed.stream != kVideo) { early.push_back(std::move(fed)); if (early.size() > 5000) early.clear(); continue; }
                    if (!(fed.data.packet->flags & AV_PKT_FLAG_KEY)) continue;
                    file = open(root, formats, time);
                    any = true;
                    file->write(kVideo, fed.data);
                    for (auto& e : early) file->write(e.stream, e.data);
                    early.clear();
                } else file->write(fed.stream, fed.data);
            }
            if (!why.empty()) {
                const bool sound = formats && (*formats)[kMix].params;
                if (until == 0 || nowMs() > limit || (seenVideo >= until && (!sound || seenSound >= until))) reason = why;
            } else if (file && nowMs() - checked > 2000) {
                checked = nowMs();
                if (freeOn(file->path.parent_path()) < keepFree) reason = "full";
            }
        }
    }
    catch (const winrt::hresult_error& e) { reason = "error " + utf8(e.message()); }
    catch (const std::exception& e) { reason = std::string("error ") + e.what(); }
    buffer.follow({});
    {
        std::lock_guard lock(mutex);
        if (ending.empty()) ending = reason;               // from here on a new one can be asked for; it waits for this thread
        queue.clear();
    }
    const bool failed = reason.rfind("error ", 0) == 0;
    if (file) close(file, reason);
    else if (any && !failed) say(last + reason + (lastElsewhere ? "\telsewhere" : ""));      // ended just as it was moving to a new file
    else say("record-failed\t" + (failed ? reason.substr(6) : "nothing has been recorded yet"));
}

void rescueRecording(const fs::path& unfinished) {
    std::error_code e;
    // Only the header: it was cut off before the first second was complete. Fails, like the rename, while someone is writing it.
    if (fs::file_size(unfinished, e) < 16384 && !e) { fs::remove(unfinished, e); return; }
    const fs::path wanted = unfinished.parent_path() / unfinished.stem();      // without ".recording"
    fs::path path = wanted;
    for (int n = 2; fs::exists(path, e); ++n) path = wanted.parent_path() / (wanted.stem().wstring() + L" (" + std::to_wstring(n) + L").mp4");
    fs::rename(unfinished, path, e);
    if (!e) logLine("kept the recording cut off at %ls", path.c_str());
}
