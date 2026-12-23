// The recorder. The tray app starts it when a game starts and ends it when the game closes.
//
// They talk through plain text lines. In:  save [seconds] | record start | record stop | reload | status | quit   (end of input also means quit)
// Out (tab separated):  ready w h | saved path seconds | save-failed why | fallback | black |
//                       mic ok|missing|fallback|silent | sound ok|stopped | target-closed | status ... | error why |
//                       recording path | recorded path seconds reason | record-failed why        (see recording.h)
#include "audio.h"
#include "clip_writer.h"
#include "recording.h"
#include "video.h"

#include <algorithm>
#include <cstdarg>
#include <cstring>
#include <condition_variable>
#include <deque>
#include <iostream>

#include <fcntl.h>
#include <io.h>

namespace fs = std::filesystem;

static std::mutex g_outLock;
static void say(const std::string& line) {
    std::lock_guard lock(g_outLock);
    std::cout << line << "\n" << std::flush;
    if (line.rfind("status", 0) != 0) logLine("> %s", line.c_str());
}

struct Arguments {
    Target target;
    DWORD process = 0;
    std::wstring name = L"Desktop";
    VideoOptions video;
    std::wstring folder;
    double seconds = 0;      // 0 = from settings
    bool noAudio = false;
};

static HMONITOR monitorByIndex(int index) {
    struct Search { int left; HMONITOR found; } s{index, nullptr};
    EnumDisplayMonitors(nullptr, nullptr, [](HMONITOR m, HDC, LPRECT, LPARAM p) -> BOOL {
        auto& s = *reinterpret_cast<Search*>(p);
        if (s.left-- == 0) { s.found = m; return FALSE; }
        return TRUE;
    }, LPARAM(&s));
    return s.found;
}

static Arguments parse(int argc, wchar_t** argv) {
    Arguments a;
    for (int i = 1; i < argc; ++i) {
        const std::wstring key = argv[i];
        auto value = [&]() -> std::wstring { if (i + 1 >= argc) throw std::runtime_error("missing value"); return argv[++i]; };
        if (key == L"--window") a.target.window = reinterpret_cast<HWND>(_wcstoui64(value().c_str(), nullptr, 10));
        else if (key == L"--monitor") a.target.monitor = monitorByIndex(_wtoi(value().c_str()));
        else if (key == L"--process") a.process = DWORD(_wtoi64(value().c_str()));
        else if (key == L"--name") a.name = value();
        else if (key == L"--folder") a.folder = value();
        else if (key == L"--seconds") a.seconds = _wtof(value().c_str());
        else if (key == L"--mbps") a.video.megabitsPerSecond = _wtof(value().c_str());
        else if (key == L"--batch") a.video.batch = std::clamp(_wtoi(value().c_str()), 1, 30);
        else if (key == L"--no-audio") a.noAudio = true;
        else throw std::runtime_error("unknown option " + utf8(key));
    }
    if (!a.target.window && !a.target.monitor) throw std::runtime_error("nothing to record");
    return a;
}

// Writes clips one after another on its own thread, so saving never holds up recording.
class Saver {
public:
    Saver(ReplayBuffer& buffer, fs::path folder, std::wstring name)
        : buffer(buffer), folder(std::move(folder)), name(std::move(name)), thread([this] { run(); }) {}
    ~Saver() {                          // finishes clips that were already asked for
        { std::lock_guard lock(mutex); closing = true; }
        wake.notify_all();
        thread.join();
    }
    void request(double pressed, double seconds) {
        { std::lock_guard lock(mutex); jobs.push_back({pressed, seconds}); }
        wake.notify_all();
    }
    std::atomic<bool> live{true};       // false once the game has closed
    void setFolder(fs::path to) { std::lock_guard lock(mutex); folder = std::move(to); }

private:
    struct Job { double pressed, seconds; };
    void run() {
        SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_BELOW_NORMAL);
        while (true) {
            Job job;
            {
                std::unique_lock lock(mutex);
                wake.wait(lock, [&] { return closing || !jobs.empty(); });
                if (jobs.empty()) return;
                job = jobs.front();
                jobs.pop_front();
            }
            try { save(job); }
            catch (const winrt::hresult_error& e) { say("save-failed\t" + utf8(e.message())); }
            catch (const std::exception& e) { say(std::string("save-failed\t") + e.what()); }
        }
    }
    void save(Job job) {
        // The newest half second is still on its way through the encoders. Wait for it, so the clip ends at the key press.
        const double giveUp = job.pressed + 2000;
        while (live && nowMs() < giveUp && (buffer.newestTime(kVideo) < job.pressed || buffer.newestTime(kMix) < job.pressed)) Sleep(20);
        const double end = live ? job.pressed : std::min(job.pressed, buffer.newestTime(kVideo) + 17);
        Snapshot clip = buffer.snapshot(end - job.seconds * 1000, end);
        if (clip.empty()) throw std::runtime_error("nothing has been recorded yet");
        fs::path dest;
        { std::lock_guard lock(mutex); dest = folder; }

        try { store(clip, dest, ""); }
        catch (const std::exception& e) {
            // The drive may be full, unplugged or read-only. Losing the clip is worse than saving it somewhere else.
            logLine("can't save to %ls: %s", dest.c_str(), e.what());
            const fs::path other = fallbackClips();
            if (other == dest || other.empty()) throw;
            store(clip, other, "\telsewhere");
        }
    }
    void store(const Snapshot& clip, const fs::path& to, const std::string& note) {
        uint64_t size = 0;
        for (auto& stream : clip.packets) for (auto& p : stream) size += uint64_t(p.packet->size);
        std::error_code problem;
        fs::create_directories(to, problem);
        const auto space = fs::space(to, problem);
        if (problem) throw std::runtime_error("can't use the folder " + utf8(to.wstring()));
        if (space.available < size + (200ull << 20)) throw std::runtime_error("the drive is full");

        const double began = nowMs();
        const auto path = clipPath(to, name);
        writeClip(clip, path, utf8(name));
        logLine("wrote %.1f MB in %.0f ms", size / 1048576.0, nowMs() - began);
        char seconds[32];
        snprintf(seconds, sizeof seconds, "%.1f", (clip.end - clip.start) / 1000);
        say("saved\t" + utf8(path.wstring()) + "\t" + seconds + note);
    }

    ReplayBuffer& buffer;
    fs::path folder;
    std::wstring name;
    std::mutex mutex;
    std::condition_variable wake;
    std::deque<Job> jobs;
    bool closing = false;
    std::thread thread;
};

// Leftovers from a crash or power cut in the middle of a save. Only our own unfinished files match.
// A long recording is worth keeping as far as it got.
static void removeUnfinished(const fs::path& folder) {
    std::error_code e;
    for (fs::directory_iterator games(folder, e), none; !e && games != none; games.increment(e)) {
        if (!games->is_directory(e)) continue;
        for (fs::directory_iterator files(games->path(), e), end; !e && files != end; files.increment(e)) {
            const auto name = files->path().wstring();
            if (name.ends_with(L".mp4.recording")) rescueRecording(files->path());
            if (name.ends_with(L".mp4.partial") && fs::file_time_type::clock::now() - files->last_write_time(e) > std::chrono::minutes(10)) {
                logLine("removing unfinished %ls", name.c_str());
                fs::remove(files->path(), e);
            }
        }
    }
}

static bool coversMonitor(HWND window) {
    RECT r{};
    MONITORINFO m{sizeof m};
    if (!GetWindowRect(window, &r) || !GetMonitorInfoW(MonitorFromWindow(window, MONITOR_DEFAULTTONEAREST), &m)) return false;
    return r.left <= m.rcMonitor.left && r.top <= m.rcMonitor.top && r.right >= m.rcMonitor.right && r.bottom >= m.rcMonitor.bottom;
}

static int run(const Arguments& args) {
    Settings settings;
    settings.load();
    std::atomic<double> seconds = args.seconds > 0 ? args.seconds : settings.clipSeconds;
    const fs::path folder = args.folder.empty() ? settings.clipsFolder : args.folder;
    std::thread([folder] { removeUnfinished(folder); if (const auto other = fallbackClips(); !other.empty()) removeUnfinished(other); }).detach();          // a sleeping or network drive must not hold up recording

    const double clockStart = nowMs();
    ReplayBuffer buffer((seconds.load() + 1) * 1000, size_t(1) << 30);          // never more than 1 GB, whatever the settings say
    VideoRecorder video(args.target, args.video, buffer, clockStart);
    video.start();
    std::unique_ptr<AudioRecorder> audio;
    if (!args.noAudio) {
        audio = std::make_unique<AudioRecorder>(settings, args.process, buffer, clockStart);
        audio->start();
    }
    Saver saver(buffer, folder, args.name);
    LongRecording recording(buffer, args.name, say);
    std::mutex folderLock;                                                 // the clips folder can change while running
    fs::path recordTo = folder;
    say("ready\t" + std::to_string(video.stats.width) + "\t" + std::to_string(video.stats.height));

    std::atomic<bool> quit{false};
    std::thread input([&] {
        for (std::string line; std::getline(std::cin, line);) {
            while (!line.empty() && line.back() == '\r') line.pop_back();
            if (line.rfind("save", 0) == 0) {
                const double asked = line.size() > 5 ? atof(line.c_str() + 5) : 0;
                saver.request(nowMs(), asked > 0 ? std::min(asked, seconds.load()) : seconds.load());
            } else if (line == "record start") {
                fs::path to;
                { std::lock_guard lock(folderLock); to = recordTo; }
                recording.start(to);
            } else if (line == "record stop") {
                recording.stop("stopped");
            } else if (line == "reload") {
                // Settings changed. Use them now rather than restarting, which would throw away the replay.
                Settings now;
                bool read = now.load();
                for (int tries = 0; !read && tries < 20; ++tries) { Sleep(50); read = now.load(); }       // the library has it open for a moment
                if (!read) { logLine("settings can't be read, keeping the old ones"); continue; }
                if (args.seconds <= 0 && now.clipSeconds != seconds) { seconds = now.clipSeconds; buffer.setKeep((now.clipSeconds + 1) * 1000); }
                if (args.folder.empty() && now.clipsFolder != settings.clipsFolder) { std::thread([to = fs::path(now.clipsFolder)] { removeUnfinished(to); }).detach(); saver.setFolder(now.clipsFolder); { std::lock_guard lock(folderLock); recordTo = now.clipsFolder; } settings.clipsFolder = now.clipsFolder; }
                if (audio) audio->update(now);
                logLine("settings reloaded");
            } else if (line == "status") {
                char text[300];
                snprintf(text, sizeof text, "status\tseconds=%.1f\tmb=%.1f\tshown=%lld\trepeated=%lld\tbrightness=%.0f\tapps=%d\tresyncs=%d\tglitches=%d\tgame=%.4f\tmic=%.4f\tvoice=%.4f\tother=%.4f",
                         buffer.seconds(), buffer.size() / 1048576.0, video.stats.shown.load(), video.stats.repeated.load(), video.stats.brightness.load(),
                         audio ? audio->stats.apps.load() : 0, audio ? audio->stats.resyncs.load() : 0, audio ? audio->stats.glitches.load() : 0,
                         audio ? audio->stats.peak[kGame].exchange(0) : 0, audio ? audio->stats.peak[kMic].exchange(0) : 0,
                         audio ? audio->stats.peak[kVoice].exchange(0) : 0, audio ? audio->stats.peak[kOther].exchange(0) : 0);
                say(text);
            } else if (line == "quit") break;
        }
        quit = true;
    });
    input.detach();                                                        // blocked in a read; ends with the process

    double blackSince = 0, closedAt = 0, lastNote = nowMs();
    std::string toldMic = "ok";
    bool toldBlack = false, toldNoPicture = false, toldNoSound = false;
    int code = 0;
    while (!quit) {
        Sleep(100);
        const double now = nowMs();
        if (recording.fellBehind.exchange(false)) say("record-failed\tthe drive stopped answering");
        if (closedAt == 0 && video.stats.targetGone) {
            // The game closed, maybe by crashing right after something great. Keep the buffer for a minute so the
            // hotkey still works.
            closedAt = now;
            video.stop();
            if (audio) audio->stop();
            saver.live = false;
            recording.finish(video.failed ? "interrupted" : "closed", false);
            if (video.failed) { say("error\t" + video.failure); code = 3; break; }
            say("target-closed");
        }
        if (closedAt > 0) { if (now - closedAt > 60000) break; continue; }

        // Nothing has been seen at all, for example because the window is minimized. Say so, so the tray isn't green.
        const bool noPicture = video.stats.shown == 0 && now - clockStart > 5000;
        if (noPicture != toldNoPicture) { say(noPicture ? "picture\tnone" : "picture\tok"); toldNoPicture = noPicture; }

        // The encoder stopped producing anything: end now, and the tray app starts a fresh recorder.
        if (buffer.newestTime(kVideo) > 0 && now - buffer.newestTime(kVideo) > 8000) {
            say("error\tvideo stalled"); code = 4;
            // Leaving waits for the video thread, which is the one that may be stuck in the driver. The tray app only
            // restarts a recorder that has ended, and this one would keep answering "status", so end it regardless.
            std::thread([] { Sleep(10000); TerminateProcess(GetCurrentProcess(), 4); }).detach();
            break;
        }

        if (audio) {
            const double failed = audio->stats.soundFailedAt;
            const bool noSound = failed > 0 && now - failed < 5000;        // it tries again every second, so this means it has been fine for a while
            if (noSound != toldNoSound) { say(noSound ? "sound\tstopped" : "sound\tok"); toldNoSound = noSound; }
        }

        if (audio && now - clockStart > 5000) {
            // Noise gates send pure silence whenever nobody talks, so a quiet mic only looks wrong after a long time.
            const std::string mic = !audio->stats.micWorking ? "missing" : audio->stats.micFellBack ? "fallback"
                                    : now - audio->stats.micLastSound > 600000 ? "silent" : "ok";
            if (mic != toldMic) { say("mic\t" + mic); toldMic = mic; }
        }

        // Some games can't be captured as a window and come out black. Tell that apart from a dark loading screen by
        // looking at what the monitor really shows, then record the monitor instead.
        const double light = video.stats.brightness;
        const bool black = light >= 0 && light < 17.5;
        if (!black || !args.target.window || GetForegroundWindow() != args.target.window) blackSince = 0;
        else if (blackSince == 0) blackSince = now;
        else if (now - blackSince > 6000 && !toldBlack) {
            blackSince = now;
            if (!video.stats.usingMonitor && coversMonitor(args.target.window)) {
                const double real = monitorBrightness(args.target.window);
                logLine("window is black (%.1f), monitor shows %.1f", light, real);
                if (real > 22) { video.switchToMonitor(); say("fallback"); }
            } else if (video.stats.usingMonitor) { say("black"); toldBlack = true; }
        }
        if (now - lastNote > 60000) {
            lastNote = now;
            logLine("holding %.1f s, %.1f MB, %lld shown, %lld repeated, light %.0f, apps %d, resyncs %d, glitches %d", buffer.seconds(), buffer.size() / 1048576.0,
                    video.stats.shown.load(), video.stats.repeated.load(), light, audio ? audio->stats.apps.load() : 0,
                    audio ? audio->stats.resyncs.load() : 0, audio ? audio->stats.glitches.load() : 0);
        }
    }
    recording.finish(code ? "interrupted" : "quit", code == 0);
    return code;
}

int wmain(int argc, wchar_t** argv) {
    SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
    SetErrorMode(SEM_FAILCRITICALERRORS | SEM_NOGPFAULTERRORBOX);          // never show a crash box over a game
    winrt::init_apartment(winrt::apartment_type::multi_threaded);
    av_log_set_level(AV_LOG_ERROR);
    // FFmpeg says why an encoder won't start (old driver, too many encoder sessions). Keep that in the log.
    av_log_set_callback([](void*, int level, const char* format, va_list args) {
        if (level > AV_LOG_ERROR) return;
        char text[512];
        vsnprintf(text, sizeof text, format, args);
        for (size_t n = strlen(text); n > 0 && (text[n - 1] == '\n' || text[n - 1] == '\r'); text[--n] = 0) {}
        if (text[0]) logLine("ffmpeg: %s", text);
    });
    // Two helpers for the settings window, which run next to a recording without touching its log.
    if (argc > 1 && std::wstring(argv[1]) == L"--list-mics") {
        for (auto& m : listMicrophones()) std::cout << utf8(m.name) << "\t" << m.isDefault << "\n";
        return 0;
    }
    if (argc > 1 && std::wstring(argv[1]) == L"--meter") {
        try { meterMicrophone(argc > 2 ? argv[2] : L"", [](float peak) { std::cout << int(peak * 10000) << "\n" << std::flush; return bool(std::cout); }); }
        catch (const winrt::hresult_error&) { return 1; }
        return 0;
    }
    logOpen(L"recorder.log");
    int code = 1;
    try { code = run(parse(argc, argv)); }
    catch (const winrt::hresult_error& e) { say("error\t" + utf8(e.message())); }
    catch (const std::exception& e) { say(std::string("error\t") + e.what()); }
    logLine("ending with code %d", code);
    std::cout << std::flush;
    ExitProcess(UINT(code));                                               // the input thread may still be blocked
}
