#include "clip_writer.h"

#include <algorithm>

#include <shlobj.h>

namespace fs = std::filesystem;

std::wstring safeName(std::wstring name) {
    for (auto& c : name) if (c < 32 || wcschr(L"<>:\"/\\|?*", c)) c = L' ';
    while (!name.empty() && (name.back() == L' ' || name.back() == L'.')) name.pop_back();
    while (!name.empty() && name.front() == L' ') name.erase(name.begin());
    if (name.size() > 80) name.resize(80);
    // Windows reserves these names even with an extension.
    static const wchar_t* reserved[] = {L"CON", L"PRN", L"AUX", L"NUL", L"COM1", L"LPT1"};
    for (auto* r : reserved) if (_wcsicmp(name.c_str(), r) == 0) name += L"_";
    return name.empty() ? L"Clip" : name;
}

fs::path clipPath(const fs::path& root, const std::wstring& game, const wchar_t* kind) {
    const std::wstring name = safeName(game);
    SYSTEMTIME t;
    GetLocalTime(&t);
    wchar_t stamp[64];
    swprintf_s(stamp, L"%s %04d-%02d-%02d %02d-%02d-%02d", kind, t.wYear, t.wMonth, t.wDay, t.wHour, t.wMinute, t.wSecond);
    const fs::path folder = root / name;
    fs::path path = folder / (name + stamp + L".mp4");
    for (int n = 2; fs::exists(path) || fs::exists(path.wstring() + L".partial") || fs::exists(path.wstring() + L".recording"); ++n)
        path = folder / (name + stamp + L" (" + std::to_wstring(n) + L").mp4");
    return path;
}

fs::path fallbackClips() {
    wchar_t* videos = nullptr;
    SHGetKnownFolderPath(FOLDERID_Videos, 0, nullptr, &videos);
    const fs::path to = videos ? fs::path(videos) / L"Clips" : fs::path();
    CoTaskMemFree(videos);
    return to;
}

AVStream* addStream(AVFormatContext* mux, int stream, const StreamFormat& format) {
    AVStream* out = avformat_new_stream(mux, nullptr);
    checkAv(avcodec_parameters_copy(out->codecpar, format.params.get()), "stream");
    out->codecpar->codec_tag = 0;
    out->time_base = format.timeBase;
    if (stream == kVideo) out->avg_frame_rate = {60, 1};
    if (stream <= kMix) out->disposition = AV_DISPOSITION_DEFAULT;
    av_dict_set(&out->metadata, "handler_name", streamTitle(stream), 0);
    return out;
}

void stampPacket(AVPacket* packet, const Stored& stored, double start, AVRational tb, const AVStream* to) {
    checkAv(av_packet_ref(packet, stored.packet.get()), "packet");
    // Video is stamped on the frame grid; audio by its exact sample position relative to the first video frame.
    packet->pts = packet->dts = llround((stored.time - start) / 1000.0 * tb.den / tb.num);
    packet->stream_index = to->index;
    av_packet_rescale_ts(packet, tb, to->time_base);
}

void settle(const fs::path& unfinished, const fs::path& path) {
    // Make sure the data is really on disk before the final name appears.
    winrt::file_handle file{CreateFileW(unfinished.c_str(), GENERIC_WRITE, 0, nullptr, OPEN_EXISTING, 0, nullptr)};
    if (file) FlushFileBuffers(file.get());
    file.close();
    fs::rename(unfinished, path);
}

static void writeFile(const Snapshot& clip, const fs::path& path, const std::string& game, bool reserveIndex) {
    AVFormatContext* mux = nullptr;
    const std::string target = utf8(path.wstring());
    checkAv(avformat_alloc_output_context2(&mux, nullptr, "mp4", target.c_str()), "MP4");
    std::unique_ptr<AVFormatContext, void (*)(AVFormatContext*)> owner(mux, [](AVFormatContext* m) {
        if (m->pb) avio_closep(&m->pb);
        avformat_free_context(m);
    });

    std::array<AVStream*, kStreams> out{};
    size_t samples = 0;
    for (int i = 0; i < kStreams; ++i) {
        if (!clip.formats[i].params || (i != kVideo && clip.packets[i].empty())) continue;
        out[i] = addStream(mux, i, clip.formats[i]);
        samples += clip.packets[i].size();
    }
    av_dict_set(&mux->metadata, "title", game.c_str(), 0);

    checkAv(avio_open(&mux->pb, target.c_str(), AVIO_FLAG_WRITE), "opening the clip file");
    AVDictionary* options = nullptr;
    // Put the index at the start, so players and Discord can begin instantly. Reserving room for it up front
    // avoids writing the whole file twice on a hard drive.
    if (reserveIndex) av_dict_set_int(&options, "moov_size", int64_t(samples * 40 + kStreams * 4096 + 16384), 0);
    else av_dict_set(&options, "movflags", "+faststart", 0);
    const int header = avformat_write_header(mux, &options);
    av_dict_free(&options);
    checkAv(header, "MP4 header");

    // Interleave by time, which keeps playback smooth from a slow disk.
    std::array<size_t, kStreams> next{};
    Packet packet(av_packet_alloc());
    while (true) {
        int pick = -1;
        for (int i = 0; i < kStreams; ++i)
            if (out[i] && next[i] < clip.packets[i].size() &&
                (pick < 0 || clip.packets[i][next[i]].time < clip.packets[pick][next[pick]].time)) pick = i;
        if (pick < 0) break;
        const Stored& stored = clip.packets[pick][next[pick]++];
        stampPacket(packet.get(), stored, clip.start, clip.formats[pick].timeBase, out[pick]);
        checkAv(av_interleaved_write_frame(mux, packet.get()), "writing the clip");
    }
    checkAv(av_write_trailer(mux), "finishing the clip");
    checkAv(avio_closep(&mux->pb), "closing the clip");
}

void writeClip(const Snapshot& clip, const fs::path& path, const std::string& game) {
    if (clip.empty()) throw std::runtime_error("nothing recorded yet");
    fs::create_directories(path.parent_path());
    const fs::path partial = path.wstring() + L".partial";
    try {
        try {
            writeFile(clip, partial, game, true);
        } catch (const std::exception& e) {
            logLine("clip write retry without reserved index: %s", e.what());
            writeFile(clip, partial, game, false);
        }
        settle(partial, path);
    } catch (...) {
        std::error_code ignored;
        fs::remove(partial, ignored);
        throw;
    }
}
