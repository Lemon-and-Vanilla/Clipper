// The tray app. Always running, does almost nothing until a game starts: it watches which window is in front, starts
// and supervises the recorder, and handles the hotkey, sounds and popups.
#include "games.h"
#include "recorder_process.h"
#include "ui.h"
#include "../common/process.h"

#include <algorithm>
#include <atomic>
#include <cmath>
#include <deque>
#include <map>
#include <mutex>
#include <optional>
#include <sstream>

#include <shellapi.h>
#include <mmsystem.h>

namespace fs = std::filesystem;

namespace {

constexpr UINT WM_TRAY = WM_APP + 1, WM_RECORDER = WM_APP + 2, WM_FRONT = WM_APP + 3, WM_SHOWMENU = WM_APP + 4, WM_UPDATENOW = WM_APP + 5, WM_SAVEENDING = WM_APP + 6, WM_RECORD = WM_APP + 7;
constexpr int kHotkey = 1, kSendHotkey = 2, kRecordHotkey = 3, kTick = 1, kOfferEnds = 2, kClock = 3;
constexpr int kOfferMs = 10000;

struct Target {
    enum Kind { None, Game, Monitor, Window } kind = None;
    HWND window = nullptr;
    DWORD process = 0;
    int monitor = 0;
    std::wstring name, exe;
    bool same(const Target& o) const { return kind == o.kind && window == o.window && monitor == o.monitor; }
};

struct Event { int id; std::string line; bool ended; DWORD code; };

struct App {
    HINSTANCE instance = nullptr;
    HWND window = nullptr;
    UINT taskbarCreated = 0;
    Settings settings;
    fs::file_time_type settingsTime{};
    std::vector<InstalledGame> installed;
    double installedAt = 0;

    Target target, manual;
    std::unique_ptr<RecorderProcess> recorder;
    std::atomic<int> retiring{0};                      // old recorders still finishing a save
    // The last minute of a game that closed, still held by its recorder after another game has taken over.
    std::unique_ptr<RecorderProcess> ending;
    std::wstring endingName;
    double closedAt = 0;                               // when the game that is closing (or whose ending is held) closed
    int nextId = 1;
    bool ready = false, closing = false;               // closing: the game ended and its last minute is still held
    double startedAt = 0, lastStatus = 0, restartAt = 0, held = 0;
    int failures = 0;
    std::string lastError;
    bool onMonitorFallback = false, blocked = false, micMissing = false, micFallback = false, micSilent = false, savedElsewhere = false, soundStopped = false;
    bool noPicture = false;                            // the recorder runs, but nothing to see has arrived yet

    std::wstring offered;                              // the clip that the send hotkey would send
    std::deque<double> saves;                          // key presses waiting for an answer
    HWND rival = nullptr;                              // another game that came to the front
    double rivalSince = 0;
    std::wstring maybeGame, maybeName;                 // fullscreen app we aren't sure about
    double maybeSince = 0;
    std::vector<std::wstring> asked;                   // asked about once, so never again until the next start
    enum class Picking { None, Monitor, Window } picking = Picking::None;     // which list the menu has open
    bool hotkeyOk = false;
    Light shownLight = Light(-1);
    std::wstring shownTip, shownTitle;
    std::vector<uint8_t> goodSound, badSound, startSound, stopSound;

    // A long recording. It is wanted until the owner stops it or it can't go on, also while the recorder restarts.
    bool recordOn = false, recordHotkeyOk = false;
    double recordSince = 0;                            // when its first file was opened; 0 = not yet
    int recordId = 0;                                  // the recorder that was asked for it

    // New versions, from GitHub through library.exe. Off in a portable copy, which is updated by hand.
    bool updatesOn = false, checking = false, downloading = false, updateTold = false;
    std::atomic<int> jobs{0};                          // library.exe jobs running (sends, checks): an update waits for them
    double nextCheck = 0;
    std::wstring update, updateFile;                   // the newer version, and its downloaded setup

    std::mutex eventLock;
    std::deque<Event> events;
} app;

std::wstring windowText(HWND w) {
    wchar_t t[256]{};
    GetWindowTextW(w, t, 256);                         // reads the title Windows keeps, without asking the program
    return t;
}

WindowInfo describe(HWND w, DWORD* process = nullptr) {
    DWORD pid = 0;
    GetWindowThreadProcessId(w, &pid);
    if (process) *process = pid;
    wchar_t name[256]{};
    GetClassNameW(w, name, 256);
    return {pid ? processPath(pid) : L"", windowText(w), name};
}

bool coversMonitor(HWND w) {
    RECT r{};
    MONITORINFO m{sizeof m};
    return GetWindowRect(w, &r) && GetMonitorInfoW(MonitorFromWindow(w, MONITOR_DEFAULTTONEAREST), &m) && r.left <= m.rcMonitor.left &&
           r.top <= m.rcMonitor.top && r.right >= m.rcMonitor.right && r.bottom >= m.rcMonitor.bottom;
}

std::vector<HMONITOR> monitors() {
    std::vector<HMONITOR> out;
    EnumDisplayMonitors(nullptr, nullptr, [](HMONITOR m, HDC, LPRECT, LPARAM p) -> BOOL { reinterpret_cast<std::vector<HMONITOR>*>(p)->push_back(m); return TRUE; }, LPARAM(&out));
    return out;
}

HMONITOR targetMonitor() {
    if (app.target.window && IsWindow(app.target.window)) return MonitorFromWindow(app.target.window, MONITOR_DEFAULTTOPRIMARY);
    const auto all = monitors();
    if (app.target.kind == Target::Monitor && app.target.monitor < int(all.size())) return all[app.target.monitor];
    return MonitorFromPoint({0, 0}, MONITOR_DEFAULTTOPRIMARY);
}

// ---------------------------------------------------------------- sounds and popups

// Two soft notes as an in-memory sound file. Rising = saved, falling = something is wrong.
std::vector<uint8_t> makeSound(double first, double second, double volume) {
    constexpr int rate = 48000, note = rate * 9 / 100, total = note * 3;
    std::vector<uint8_t> out(44 + total * 2);
    auto put = [&](size_t at, uint32_t v, int bytes) { for (int i = 0; i < bytes; ++i) out[at + i] = uint8_t(v >> (8 * i)); };
    memcpy(&out[0], "RIFF", 4); put(4, uint32_t(out.size() - 8), 4); memcpy(&out[8], "WAVEfmt ", 8);
    put(16, 16, 4); put(20, 1, 2); put(22, 1, 2); put(24, rate, 4); put(28, rate * 2, 4); put(32, 2, 2); put(34, 16, 2);
    memcpy(&out[36], "data", 4); put(40, total * 2, 4);
    for (int i = 0; i < total; ++i) {
        double v = 0;
        for (int n = 0; n < 2; ++n) {
            const int t = i - n * note;
            if (t < 0) continue;
            const double env = std::min(1.0, t / (rate * 0.004)) * std::exp(-t / (rate * 0.045));
            v += env * std::sin(2 * 3.14159265358979 * (n ? second : first) * t / rate);
        }
        put(44 + size_t(i) * 2, uint16_t(int16_t(v * volume * 32767)), 2);
    }
    return out;
}

void play(const std::vector<uint8_t>& sound) {
    if (app.settings.sound) PlaySoundW(reinterpret_cast<LPCWSTR>(sound.data()), nullptr, SND_MEMORY | SND_ASYNC | SND_NODEFAULT);
}

void openClips(const std::wstring& file = L"") {
    std::error_code e;
    if (!file.empty() && fs::exists(file, e)) { ShellExecuteW(nullptr, L"open", L"explorer.exe", (L"/select,\"" + file + L"\"").c_str(), nullptr, SW_SHOWNORMAL); return; }
    fs::create_directories(app.settings.clipsFolder, e);
    ShellExecuteW(nullptr, L"open", app.settings.clipsFolder.c_str(), nullptr, nullptr, SW_SHOWNORMAL);
}

void openLibrary(const std::wstring& arguments = L"") {
    wchar_t self[MAX_PATH]{};
    GetModuleFileNameW(nullptr, self, MAX_PATH);
    const auto exe = fs::path(self).parent_path() / L"library.exe";
    std::error_code e;
    if (fs::exists(exe, e)) ShellExecuteW(nullptr, L"open", exe.c_str(), arguments.c_str(), nullptr, SW_SHOWNORMAL);
    else openClips();
}

void notify(Light light, const std::wstring& title, const std::wstring& text, std::function<void()> click = {}, int ms = 0) {
    logLine("notice: %s / %s", utf8(title).c_str(), utf8(text).c_str());
    if (app.settings.popup || light != Light::Good) showNotice({light, title, text, ms}, targetMonitor(), std::move(click));
}

// ---------------------------------------------------------------- state

std::wstring hotkeyLabel() { return app.settings.hotkey; }

struct State { Light light; std::wstring word, detail, problem; };

std::wstring clock(double ms) {
    const int s = int(ms / 1000);
    wchar_t text[32];
    if (s >= 3600) swprintf_s(text, L"%d:%02d:%02d", s / 3600, s / 60 % 60, s % 60); else swprintf_s(text, L"%d:%02d", s / 60, s % 60);
    return text;
}

State state() {
    const auto seconds = std::to_wstring(app.settings.clipSeconds);
    if (app.recorder && app.ready) {
        const std::wstring detail = app.target.name + L" · last " + seconds + L" s";
        if (app.closing) return {Light::Idle, L"Game closed", app.target.name + L" · you can still save the ending", L""};
        if (nowMs() - app.lastStatus > 12000) return {Light::Bad, L"Not responding", app.target.name, L"The recorder stopped answering and is being restarted."};
        if (app.noPicture) return {Light::Bad, L"No picture", app.target.name, L"Nothing has been recorded yet, because its window isn't showing anything. Is it minimized? Recording starts as soon as it appears."};
        if (app.blocked) return {Light::Bad, L"Picture blocked", detail, L"This app doesn't allow its picture to be recorded. Try borderless or windowed mode in the game's settings."};
        std::wstring problem;
        if (!app.hotkeyOk) problem = hotkeyLabel() + L" is used by another app, so the save key does nothing. Pick a different hotkey in Settings.";
        else if (app.soundStopped) problem = L"The sound stopped being recorded. Clipper keeps trying to get it back; until then, clips have no sound.";
        else if (app.onMonitorFallback) problem = L"This game blocks window recording, so the whole monitor is recorded instead.";
        else if (app.micMissing) problem = L"No microphone is working. Check that one is plugged in, and that Windows lets desktop apps use it (Settings > Privacy & security > Microphone). Everything else is being recorded.";
        else if (app.micFallback) problem = L"Your chosen mic isn't available, so another one is used.";
        else if (app.micSilent) problem = L"Your microphone has been silent for a while. Check that it isn't muted.";
        else if (app.savedElsewhere) problem = L"Your clips folder couldn't be used. Clips are going to Videos\\Clips.";
        return {problem.empty() ? Light::Good : Light::Warning, L"Buffering", detail, problem};
    }
    if (app.target.kind != Target::None && app.failures > 0)
        return {Light::Bad, L"Not recording", app.target.name, L"Recording keeps failing: " + wide(app.lastError.empty() ? "unknown problem" : app.lastError) + L". Trying again."};
    if (app.target.kind != Target::None) return {Light::Idle, L"Starting", app.target.name, L""};
    if (!app.hotkeyOk) return {Light::Warning, L"Idle", L"Waiting for a game", hotkeyLabel() + L" is used by another app. Pick a different hotkey in Settings."};
    if (!app.settings.autoStart) return {Light::Idle, L"Idle", L"Automatic recording is off", L""};
    return {Light::Idle, L"Idle", L"Waiting for a game", L""};
}

void updateTray(bool add = false) {
    const State now = state();
    // The library reads this title to show the same status.
    const std::wstring title = std::to_wstring(int(now.light)) + L"\t" + now.word + L"\t" + now.detail + L"\t" + now.problem;
    if (title != app.shownTitle) { app.shownTitle = title; SetWindowTextW(app.window, title.c_str()); }
    // Not in the title above, whose words the library and Taskbar Widgets rely on.
    std::wstring tip = std::wstring(APP_NAME) + L": " + now.word + (app.recordOn ? L", and recording a video" : L"") + L"\n" + now.detail;
    if (tip.size() > 127) tip.resize(127);
    if (!add && now.light == app.shownLight && tip == app.shownTip) return;
    app.shownLight = now.light;
    app.shownTip = tip;
    NOTIFYICONDATAW n{};
    n.cbSize = sizeof n;
    n.hWnd = app.window;
    n.uID = 1;
    n.uFlags = NIF_ICON | NIF_MESSAGE | NIF_TIP | NIF_SHOWTIP;
    n.uCallbackMessage = WM_TRAY;
    n.hIcon = trayIcon(now.light);
    wcscpy_s(n.szTip, tip.c_str());
    if (!Shell_NotifyIconW(add ? NIM_ADD : NIM_MODIFY, &n) && !add) Shell_NotifyIconW(NIM_ADD, &n);
    n.uVersion = NOTIFYICON_VERSION_4;
    if (add) Shell_NotifyIconW(NIM_SETVERSION, &n);
    DestroyIcon(n.hIcon);
    refreshFlyout();
}

// ---------------------------------------------------------------- sending to Discord

bool parseHotkey(const std::wstring& text, UINT& modifiers, UINT& key);

// The hotkey is only taken from other apps for a few seconds after each clip.
void endOffer() {
    if (app.offered.empty()) return;
    app.offered.clear();
    KillTimer(app.window, kOfferEnds);
    UnregisterHotKey(app.window, kSendHotkey);
}

bool offer(const std::wstring& clip) {
    endOffer();
    UINT modifiers, key;
    if (!app.settings.discordReady || !parseHotkey(app.settings.sendHotkey, modifiers, key)) return false;
    if (!RegisterHotKey(app.window, kSendHotkey, modifiers, key)) { logLine("send hotkey is taken"); return false; }
    app.offered = clip;
    SetTimer(app.window, kOfferEnds, kOfferMs, nullptr);
    return true;
}

fs::path programFolder() {
    wchar_t self[MAX_PATH]{};
    GetModuleFileNameW(nullptr, self, MAX_PATH);
    return fs::path(self).parent_path();
}

// Runs library.exe for one job (sending a clip, looking for updates) and returns the line it prints.
// A job that hangs (no network, a stuck window) is ended after limitMs, or an update would wait for it for ever.
std::string runLibrary(const std::wstring& arguments, const std::string& failed, DWORD limitMs) {
    const std::string broken = failed + "\tThe library couldn't start.";
    const auto exe = programFolder() / L"library.exe";
    std::wstring command = L"\"" + exe.wstring() + L"\" " + arguments;
    SECURITY_ATTRIBUTES share{sizeof share, nullptr, TRUE};
    winrt::handle read, write;
    if (!CreatePipe(read.put(), write.put(), &share, 0)) return broken;
    SetHandleInformation(read.get(), HANDLE_FLAG_INHERIT, 0);
    // Pass on this one handle and nothing else.
    SIZE_T size = 0;
    InitializeProcThreadAttributeList(nullptr, 1, 0, &size);
    std::vector<uint8_t> room(size);
    STARTUPINFOEXW start{};
    start.StartupInfo.cb = sizeof start;
    start.StartupInfo.dwFlags = STARTF_USESTDHANDLES;
    start.StartupInfo.hStdOutput = write.get();
    start.lpAttributeList = reinterpret_cast<LPPROC_THREAD_ATTRIBUTE_LIST>(room.data());
    HANDLE only = write.get();
    if (!InitializeProcThreadAttributeList(start.lpAttributeList, 1, 0, &size) ||
        !UpdateProcThreadAttribute(start.lpAttributeList, 0, PROC_THREAD_ATTRIBUTE_HANDLE_LIST, &only, sizeof only, nullptr, nullptr)) return broken;
    PROCESS_INFORMATION p{};
    const BOOL ok = CreateProcessW(exe.c_str(), command.data(), nullptr, nullptr, TRUE, BELOW_NORMAL_PRIORITY_CLASS | EXTENDED_STARTUPINFO_PRESENT, nullptr, nullptr, &start.StartupInfo, &p);
    DeleteProcThreadAttributeList(start.lpAttributeList);
    if (!ok) return broken;
    CloseHandle(p.hThread);
    winrt::handle process{p.hProcess};
    write.close();
    // In a job, so that ending it also ends ffmpeg and whatever else it started: one of them could hold the pipe open for ever.
    winrt::handle job{CreateJobObjectW(nullptr, nullptr)};
    if (job) { JOBOBJECT_EXTENDED_LIMIT_INFORMATION limits{}; limits.BasicLimitInformation.LimitFlags = JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE;
               SetInformationJobObject(job.get(), JobObjectExtendedLimitInformation, &limits, sizeof limits); AssignProcessToJobObject(job.get(), process.get()); }
    std::thread watchdog([&] { if (WaitForSingleObject(process.get(), limitMs) == WAIT_TIMEOUT) { logLine("the library job %s took too long and was ended", utf8(arguments).c_str()); if (job) TerminateJobObject(job.get(), 1); else TerminateProcess(process.get(), 1); } });
    std::string said;
    char part[512];
    for (DWORD n = 0; ReadFile(read.get(), part, sizeof part, &n, nullptr) && n;) said.append(part, n);
    watchdog.join();
    while (!said.empty() && (said.back() == '\n' || said.back() == '\r')) said.pop_back();
    if (said.rfind("\xEF\xBB\xBF", 0) == 0) said.erase(0, 3);
    return said.empty() ? failed + "\tThe library stopped or took too long." : said;
}

// In the background; its line arrives like the recorder's.
void runLibraryLater(std::wstring arguments, std::string failed, DWORD limitMs) {
    ++app.jobs;
    std::thread([arguments = std::move(arguments), failed = std::move(failed), limitMs] {
        std::string result = runLibrary(arguments, failed, limitMs);
        --app.jobs;
        { std::lock_guard lock(app.eventLock); app.events.push_back({0, std::move(result), false, 0}); }
        PostMessageW(app.window, WM_RECORDER, 0, 0);
    }).detach();
}

// A game is open (even while its recorder restarts), or its last minute is still held: no update now.
bool playing() { return app.target.kind == Target::Game; }
// An update would throw away what is held, also of a monitor or window picked by hand.
bool recording() { return app.target.kind != Target::None; }

void startUpdate() {
    if (app.update.empty() || app.downloading) return;
    if (recording()) {                                 // also when it's downloaded and only waiting for this
        notify(Light::Idle, L"Update after recording", playing() ? L"Clipper won't update while a game is being recorded. Try again when you're done."
                                                                 : L"Clipper won't update while it's recording. Choose Games in its menu to stop, then update.");
        return;
    }
    if (!app.updateFile.empty()) return;               // tick() is about to install it
    app.downloading = true;
    notify(Light::Idle, L"Downloading Clipper " + app.update, L"It restarts by itself when it's ready.", {}, 2500);
    runLibraryLater(L"--download-update", "download-failed", 15 * 60000);
}

// The downloaded setup quits this copy, replaces this folder's programs and starts the new tray app.
// Called while nothing is recorded and nothing is being sent. If the setup never gets going, this copy just keeps running.
void installUpdate() {
    const std::wstring file = app.updateFile;
    app.updateFile.clear();
    std::wstring command = L"\"" + file + L"\" --update \"" + programFolder().wstring() + L"\"";
    STARTUPINFOW start{sizeof start};
    PROCESS_INFORMATION p{};
    if (!CreateProcessW(file.c_str(), command.data(), nullptr, nullptr, FALSE, 0, nullptr, nullptr, &start, &p)) {
        notify(Light::Bad, L"Update failed", L"The new version couldn't start. Clipper keeps running as it is.");
        return;
    }
    CloseHandle(p.hThread);
    CloseHandle(p.hProcess);
    logLine("updating to %s", utf8(app.update).c_str());
}

void sendOffered() {
    const std::wstring clip = app.offered;
    if (clip.empty()) return;
    endOffer();
    notify(Light::Idle, L"Sending to Discord", L"You can keep playing.", {}, 2500);
    runLibraryLater(L"--send \"" + clip + L"\"", "send-failed", 30 * 60000);
}

// ---------------------------------------------------------------- recorder

void retire(std::unique_ptr<RecorderProcess>& recorder) {
    if (!recorder) return;                             // it may be finishing a save, so don't wait for it here
    ++app.retiring;
    std::thread([old = recorder.release()] { delete old; --app.retiring; }).detach();
}

void stopRecorder() {
    retire(app.recorder);
    app.ready = app.closing = app.noPicture = false;
}

// A game closed and another opened inside the minute its recorder still holds. That recorder carries on by itself
// until its minute is up, and the menu offers to save what it holds.
void keepEnding() {
    if (!(app.closing && app.ready && app.recorder && app.target.kind == Target::Game)) return;    // otherwise a held ending stays as it is
    retire(app.ending);
    app.ending = std::move(app.recorder);
    app.endingName = app.target.name;
    logLine("keeping the ending of %s", utf8(app.endingName).c_str());
}

void saveEnding() {
    if (!app.ending || !app.ending->send("save")) { play(app.badSound); notify(Light::Bad, L"Clip not saved", L"That ending is no longer held."); return; }
    app.saves.push_back(nowMs());
    play(app.goodSound);
}

std::wstring quoted(std::wstring s) {
    std::replace(s.begin(), s.end(), L'"', L'\'');
    while (!s.empty() && s.back() == L'\\') s.pop_back();
    return L"\"" + s + L"\"";
}

// The owner's own end to it, or the end of what was being recorded. The file is announced when it's finished.
void endRecording() {
    app.recordOn = false;
    app.recordSince = 0;
    KillTimer(app.window, kClock);
}

void askToRecord() {
    app.recordId = app.recorder->id;
    if (!app.recorder->send("record start")) logLine("the recorder is gone; the recording starts with the next one");
}

void startRecorder() {
    stopRecorder();
    const Target& t = app.target;
    std::wstring args = L"--name " + quoted(t.name);
    if (t.kind == Target::Monitor) args += L" --monitor " + std::to_wstring(t.monitor);
    else args += L" --window " + std::to_wstring(reinterpret_cast<uintptr_t>(t.window)) + L" --process " + std::to_wstring(t.process);
    app.onMonitorFallback = app.blocked = app.micMissing = app.micFallback = app.micSilent = app.savedElsewhere = app.soundStopped = false;
    app.startedAt = app.lastStatus = nowMs();
    app.restartAt = 0;
    app.held = 0;
    logLine("starting recorder for %s", utf8(t.name).c_str());
    try {
        app.recorder = std::make_unique<RecorderProcess>(app.nextId++, args, [](int id, std::string line, bool ended, DWORD code) {
            { std::lock_guard lock(app.eventLock); app.events.push_back({id, std::move(line), ended, code}); }
            PostMessageW(app.window, WM_RECORDER, 0, 0);
        });
    } catch (const winrt::hresult_error& e) {
        app.lastError = utf8(e.message());
        app.failures++;
        app.restartAt = nowMs() + 30000;
        logLine("can't start the recorder: %s", app.lastError.c_str());
    }
}

void setTarget(Target t) {
    if (t.same(app.target) && !app.closing && (app.recorder || app.restartAt > 0)) return;
    // The same game in another window: the recording carries on in a new file. Anything else ends it.
    if (app.recordOn && !(t.kind == Target::Game && app.target.kind == Target::Game && t.process == app.target.process)) endRecording();
    if (t.kind == Target::Game) keepEnding();
    app.target = std::move(t);
    app.failures = 0;
    app.lastError.clear();
    if (app.target.kind == Target::None) stopRecorder();
    else startRecorder();
    updateTray();
}

void save() {
    logLine("hotkey");
    if (!app.recorder || !app.ready) {
        play(app.badSound);
        const State s = state();
        notify(app.target.kind == Target::None ? Light::Idle : Light::Bad, L"Nothing to save",
               app.target.kind == Target::None ? L"No game is being recorded. Click the tray icon to record a monitor or window." : s.problem.empty() ? L"Recording is still starting." : s.problem);
        return;
    }
    if (!app.recorder->send("save")) { play(app.badSound); notify(Light::Bad, L"Clip not saved", L"The recorder stopped. It is being restarted."); return; }
    app.saves.push_back(nowMs());
    play(app.goodSound);
}

void toggleRecording() {
    logLine("record key");
    if (app.recordOn) {
        play(app.stopSound);
        // With no file open (the recorder is restarting), what there was has been kept already.
        if (!app.recorder || !app.ready || app.recordId != app.recorder->id || !app.recorder->send("record stop"))
            notify(Light::Good, L"Recording stopped", L"What was recorded is in your library.", [] { openLibrary(L"--clips"); });
        endRecording();
        updateTray();
        return;
    }
    if (!app.recorder || !app.ready || app.closing || app.noPicture) {
        play(app.badSound);
        const State s = state();
        const bool none = app.target.kind == Target::None || app.closing;
        notify(none ? Light::Idle : Light::Bad, L"Nothing to record",
               none ? L"Open a game first, or click the tray icon and pick a monitor or window." : s.problem.empty() ? L"Clipper is still starting. Try again in a moment." : s.problem);
        return;
    }
    app.recordOn = true;
    app.recordSince = 0;
    askToRecord();                                     // its sound and popup come once the file is really there
}

// "12 min", or seconds for a short one.
std::wstring roughly(double seconds) {
    const int s = int(seconds), m = int(seconds / 60 + 0.5);
    if (s < 90) return std::to_wstring(s) + L" s";
    return m < 60 ? std::to_wstring(m) + L" min" : std::to_wstring(m / 60) + L" h " + std::to_wstring(m % 60) + L" min";
}

void handleRecording(const std::string& kind, const std::vector<std::string>& part, int id) {
    const bool mine = app.recordOn && id == app.recordId;
    if (kind == "recording") {
        if (!mine) return;
        const bool first = app.recordSince == 0, elsewhere = part.size() > 2;
        if (first) {
            app.recordSince = nowMs();
            SetTimer(app.window, kClock, 1000, nullptr);       // the time in the menu
            play(app.startSound);
        }
        const std::wstring how = app.recordHotkeyOk ? L"Press " + app.settings.recordHotkey + L" to stop." : L"Stop it in Clipper's menu.";
        notify(elsewhere ? Light::Warning : Light::Good, first ? L"Recording" : L"Still recording",
               elsewhere ? L"Your clips folder couldn't be used, so it goes to Videos\\Clips. " + how : first ? app.target.name + L" · " + how : L"It carries on in a new file. The part before is saved.");
    } else if (kind == "record-failed") {
        if (!mine) return;
        endRecording();
        play(app.badSound);
        notify(Light::Bad, L"Not recording", L"The recording can't go on: " + wide(part.size() > 1 ? part[1] : "unknown problem") + L".");
    } else if (part.size() > 3) {
        const std::wstring path = wide(part[1]);
        const std::string& why = part[3];
        if (why == "next" || (mine && (why == "quit" || why == "interrupted"))) return;      // it carries on; the next file says so
        const std::wstring what = roughly(atof(part[2].c_str())) + L" · " + fs::path(path).parent_path().filename().wstring();
        auto show = [path, elsewhere = part.size() > 4] { if (elsewhere) openClips(path); else openLibrary(L"--clips"); };
        if (mine && why != "stopped") endRecording();   // "stopped" is the one before, when a new one was started right after it
        if (why == "full" || why == "slow" || why.rfind("error", 0) == 0) {
            play(app.badSound);
            notify(Light::Bad, L"Recording stopped", (why == "full" ? L"The drive is almost full. " : why == "slow" ? L"The drive couldn't keep up. " : L"It couldn't be written: " + wide(why.substr(std::min<size_t>(6, why.size()))) + L". ") +
                   L"What was recorded is kept: " + what, show);
        } else {
            if (why == "closed") play(app.stopSound);
            notify(Light::Good, L"Recording saved", what + (why == "closed" ? L"\nIt stopped because the game or window closed." : L""), show, 4000);
        }
    }
}

void handle(const Event& e) {
    const bool current = app.recorder && app.recorder->id == e.id;
    std::vector<std::string> part;
    std::stringstream in(e.line);
    for (std::string p; std::getline(in, p, '\t');) part.push_back(p);
    const std::string kind = part.empty() ? "" : part[0];
    if (kind != "status" && !e.ended) logLine("recorder: %s", e.line.c_str());

    if (e.ended && app.ending && app.ending->id == e.id) { logLine("the held ending is gone"); retire(app.ending); }

    // Saves are reported even if a newer recorder has taken over since.
    if (kind == "saved" && part.size() >= 3) {
        if (!app.saves.empty()) app.saves.pop_front();
        const std::wstring path = wide(part[1]);
        const bool elsewhere = part.size() > 3;
        if (elsewhere) app.savedElsewhere = true;
        const bool canSend = offer(path);
        notify(elsewhere ? Light::Warning : Light::Good, L"Saved " + std::to_wstring(int(atof(part[2].c_str()))) + L" s",
               fs::path(path).parent_path().filename().wstring() + (elsewhere ? L" · in Videos\\Clips, because your clips folder couldn't be used" : L"") +
                   (canSend ? L"\nPress " + app.settings.sendHotkey + L" to send it to Discord" : L""), [path, elsewhere] { if (elsewhere) openClips(path); else openLibrary(L"--clips"); }, canSend ? 6000 : 0);   // the library only lists your clips folder
    } else if (kind == "sent") {
        notify(Light::Good, L"Sent to Discord", L"");
    } else if (kind == "send-failed") {
        play(app.badSound);
        notify(Light::Bad, L"Not sent to Discord", wide(part.size() > 1 ? part[1] : "unknown problem") + L" The clip is still saved.");
    } else if (kind == "update" && part.size() > 1) {
        app.checking = false;
        const std::wstring version = wide(part[1]);
        logLine("version %s is available", part[1].c_str());
        if (version != app.update) app.updateTold = false;        // tick() tells the owner once no game is on
        app.update = version;
    } else if (kind == "none" || kind == "check-failed") {
        app.checking = false;
        if (kind == "none" && app.updateFile.empty() && !app.downloading) app.update.clear();      // a release that was taken down
        if (kind == "check-failed") app.nextCheck = nowMs() + 3600 * 1000.0;     // offline at sign-in, say: try again in an hour
        if (kind == "check-failed") logLine("update check failed: %s", part.size() > 1 ? part[1].c_str() : "");
    } else if (kind == "downloaded" && part.size() > 1) {
        app.downloading = false;
        app.updateFile = wide(part[1]);                // installed by tick() once nothing is recorded
    } else if (kind == "download-failed") {
        app.downloading = false;
        notify(Light::Bad, L"Update not downloaded", wide(part.size() > 1 ? part[1] : "unknown problem") + L" Clipper keeps running as it is.");
    } else if (kind == "save-failed") {
        if (!app.saves.empty()) app.saves.pop_front();
        play(app.badSound);
        notify(Light::Bad, L"Clip not saved", wide(part.size() > 1 ? part[1] : "unknown problem"));
    } else if (kind == "recording" || kind == "recorded" || kind == "record-failed") handleRecording(kind, part, e.id);
    if (!current) return;

    if (e.ended) {
        const bool expected = app.closing && e.code == 0;
        logLine("recorder ended with code %lu", e.code);
        for (; !app.saves.empty(); app.saves.pop_front()) notify(Light::Bad, L"Clip not saved", L"The recorder stopped before it could finish.");
        stopRecorder();
        if (expected) { app.target = {}; app.failures = 0; }
        else if (app.target.kind != Target::None) {
            if (nowMs() - app.startedAt > 60000) app.failures = 0;
            if (++app.failures == 1 && app.startedAt > 0 && nowMs() - app.startedAt > 10000) notify(Light::Warning, L"Recording restarted", app.recordOn ? L"Something interrupted it. Your recording carries on in a new file; the part before is kept." : L"Something interrupted it. The last moments before this are lost.");
            if (app.failures == 4) notify(Light::Bad, L"Not recording", wide(app.lastError.empty() ? "Recording keeps failing." : app.lastError));
            app.restartAt = nowMs() + std::min(30000.0, 500 * std::pow(2, app.failures - 1));
        }
    } else if (kind == "ready") {
        app.ready = true;
        app.lastStatus = nowMs();
        if (app.recordOn) askToRecord();               // this recorder took over from one that stopped
    } else if (kind == "status") {
        app.lastStatus = nowMs();
        for (auto& p : part) if (p.rfind("seconds=", 0) == 0) app.held = atof(p.c_str() + 8);
        if (nowMs() - app.startedAt > 60000) app.failures = 0;
    } else if (kind == "error") app.lastError = part.size() > 1 ? part[1] : "";
    else if (kind == "target-closed") {
        app.closing = true;
        app.closedAt = nowMs();
        if (app.recordOn) endRecording();
        if (app.manual.kind == Target::Window) app.manual = {};
    } else if (kind == "fallback") {
        app.onMonitorFallback = true;
        notify(Light::Warning, L"Recording your monitor", L"This game blocks window recording, so the whole monitor is recorded while the game is in front.");
    } else if (kind == "black") {
        app.blocked = true;
        notify(Light::Bad, L"Picture blocked", L"Windows only shows this app as black. Try borderless or windowed mode.");
    } else if (kind == "picture" && part.size() > 1) {
        app.noPicture = part[1] == "none";
    } else if (kind == "sound" && part.size() > 1) {
        app.soundStopped = part[1] == "stopped";
        if (app.soundStopped) notify(Light::Warning, L"No sound in clips", L"The sound stopped being recorded. Clipper keeps trying to get it back.");
        else notify(Light::Good, L"Sound is back", L"New clips have sound again.");
    } else if (kind == "mic" && part.size() > 1) {
        app.micMissing = part[1] == "missing";
        app.micFallback = part[1] == "fallback";
        app.micSilent = part[1] == "silent";
    }
    updateTray();
}

// ---------------------------------------------------------------- watching for games

void look() {
    if (app.manual.kind != Target::None || !app.settings.autoStart) return;
    const HWND front = GetAncestor(GetForegroundWindow(), GA_ROOT);
    if (!front || front == app.window || !IsWindowVisible(front) || IsIconic(front)) return;
    if (app.target.kind == Target::Game && front == app.target.window && !app.closing) { app.rival = nullptr; return; }
    RECT client{};
    GetClientRect(front, &client);
    if (client.right < 640 || client.bottom < 360) return;            // splash screens and launchers
    DWORD pid = 0;
    const WindowInfo info = describe(front, &pid);
    if (pid == GetCurrentProcessId()) return;

    if (nowMs() - app.installedAt > 10 * 60000) { app.installed = findInstalledGames(); app.installedAt = nowMs(); logLine("%zu installed games found", app.installed.size()); }
    const Identity who = identify(info, app.installed, app.settings);
    if (who.verdict == Verdict::MaybeGame && coversMonitor(front)) {
        if (app.maybeGame != info.exe()) { app.maybeGame = info.exe(); app.maybeName = who.name; app.maybeSince = nowMs(); }
        else if (!listHas(app.asked, info.exe()) && nowMs() - app.maybeSince > 15000 && app.target.kind == Target::None) {
            app.asked.push_back(info.exe());
            notify(Light::Idle, L"Is " + who.name + L" a game?", L"It isn't being recorded. To record it, click the tray icon and choose “Record " + who.name + L"”.");
        }
    }
    if (who.verdict != Verdict::Game) return;

    Target found{Target::Game, front, pid, 0, who.name, info.exe()};
    const bool busy = app.target.kind == Target::Game && !app.closing && IsWindow(app.target.window);
    if (busy && pid != app.target.process) {
        if (app.recordOn) return;                      // a long recording stays with its game until it's stopped
        // A second game: switch once it has clearly taken over.
        if (app.rival != front) { app.rival = front; app.rivalSince = nowMs(); return; }
        if (nowMs() - app.rivalSince < 10000) return;
    } else if (busy) {
        // The same game opened another window. Follow it only if it's the bigger one.
        RECT old{};
        GetClientRect(app.target.window, &old);
        if (int64_t(client.right) * client.bottom <= int64_t(old.right) * old.bottom) return;
    }
    app.rival = nullptr;
    setTarget(std::move(found));
}

bool parseHotkey(const std::wstring& text, UINT& modifiers, UINT& key) {
    modifiers = MOD_NOREPEAT;
    key = 0;
    std::wstringstream in(text);
    for (std::wstring p; std::getline(in, p, L'+');) {
        p.erase(std::remove(p.begin(), p.end(), L' '), p.end());
        CharUpperBuffW(p.data(), DWORD(p.size()));
        if (p == L"ALT") modifiers |= MOD_ALT;
        else if (p == L"CTRL") modifiers |= MOD_CONTROL;
        else if (p == L"SHIFT") modifiers |= MOD_SHIFT;
        else if (p.size() == 1 && ((p[0] >= L'A' && p[0] <= L'Z') || (p[0] >= L'0' && p[0] <= L'9'))) key = p[0];
        else if (p.size() > 1 && p[0] == L'F') { const int n = _wtoi(p.c_str() + 1); if (n >= 1 && n <= 24) key = UINT(VK_F1 + n - 1); }
        else {
            static const std::pair<const wchar_t*, UINT> names[] = {{L"INSERT", VK_INSERT}, {L"DELETE", VK_DELETE}, {L"HOME", VK_HOME}, {L"END", VK_END}, {L"PAGEUP", VK_PRIOR},
                {L"PAGEDOWN", VK_NEXT}, {L"PAUSE", VK_PAUSE}, {L"SCROLLLOCK", VK_SCROLL}, {L"PRINTSCREEN", VK_SNAPSHOT}, {L"NUMMULTIPLY", VK_MULTIPLY}, {L"NUMPLUS", VK_ADD}, {L"NUMMINUS", VK_SUBTRACT}};
            for (auto& [name, code] : names) if (p == name) key = code;
            if (p.rfind(L"NUM", 0) == 0 && p.size() == 4 && p[3] >= L'0' && p[3] <= L'9') key = UINT(VK_NUMPAD0 + p[3] - L'0');
        }
    }
    return key != 0;
}

void takeRecordHotkey() {
    UnregisterHotKey(app.window, kRecordHotkey);
    UINT modifiers, key;
    app.recordHotkeyOk = parseHotkey(app.settings.recordHotkey, modifiers, key) && RegisterHotKey(app.window, kRecordHotkey, modifiers, key);
    logLine("record hotkey %s %s", utf8(app.settings.recordHotkey).c_str(), app.recordHotkeyOk ? "ready" : "is taken");
}

void loadSettings(bool first) {
    std::error_code e;
    const auto time = fs::last_write_time(Settings::path(), e);
    if (!first && (e || time == app.settingsTime)) return;
    const Settings old = app.settings;
    Settings next;
    if (!next.load() && !first) return;                                // locked for a moment: keep what we have and look again in 2 s
    app.settings = std::move(next);
    if (first && e) app.settings.save();
    app.settingsTime = fs::last_write_time(Settings::path(), e);
    if (first || old.hotkey != app.settings.hotkey) {
        UnregisterHotKey(app.window, kHotkey);
        UINT modifiers, key;
        app.hotkeyOk = parseHotkey(app.settings.hotkey, modifiers, key) && RegisterHotKey(app.window, kHotkey, modifiers, key);
        logLine("hotkey %s %s", utf8(app.settings.hotkey).c_str(), app.hotkeyOk ? "ready" : "is taken");
        if (!app.hotkeyOk) notify(Light::Warning, app.settings.hotkey + L" is taken", L"Another app already uses this hotkey. Pick a different one in Settings.");
    }
    if (first || old.recordHotkey != app.settings.recordHotkey) {
        takeRecordHotkey();
        if (!app.recordHotkeyOk) notify(Light::Warning, app.settings.recordHotkey + L" is taken", L"Another app already uses the key for recording. Pick a different one in Settings, or record from the menu.");
    }
    if (first) return;
    logLine("settings changed");
    // The recorder picks these up without restarting, so the replay it holds isn't lost.
    if (app.recorder && (old.clipSeconds != app.settings.clipSeconds || old.clipsFolder != app.settings.clipsFolder || old.mic != app.settings.mic ||
        old.micFallback != app.settings.micFallback || old.voiceApps != app.settings.voiceApps || old.ignoreApps != app.settings.ignoreApps || old.volumeGame != app.settings.volumeGame ||
        old.volumeMic != app.settings.volumeMic || old.volumeVoice != app.settings.volumeVoice || old.volumeOther != app.settings.volumeOther)) app.recorder->send("reload");
    if (old.clipsFolder != app.settings.clipsFolder) app.savedElsewhere = false;      // a new folder gets its own chance
    if (app.target.kind == Target::Game && listHas(app.settings.neverGames, app.target.exe)) setTarget({});
    updateTray();
}

void tick() {
    loadSettings(false);
    if (app.target.kind != Target::None && !app.closing && app.target.window && !IsWindow(app.target.window) && !app.recorder) {
        // The game closed while the recorder was down.
        if (app.manual.kind == Target::Window) app.manual = {};
        app.target = {};
        app.failures = 0;
        if (app.recordOn) { endRecording(); notify(Light::Good, L"Recording saved", L"It stopped because the game or window closed.", [] { openLibrary(L"--clips"); }); }
    }
    if (!app.recordHotkeyOk) {                         // the same for the recording key
        UINT modifiers, key;
        app.recordHotkeyOk = parseHotkey(app.settings.recordHotkey, modifiers, key) && RegisterHotKey(app.window, kRecordHotkey, modifiers, key);
    }
    if (!app.hotkeyOk) {                               // another app had it, maybe only for a moment at sign-in
        UINT modifiers, key;
        if (parseHotkey(app.settings.hotkey, modifiers, key) && RegisterHotKey(app.window, kHotkey, modifiers, key)) {
            app.hotkeyOk = true;
            logLine("hotkey %s ready after all", utf8(app.settings.hotkey).c_str());
        }
    }
    if (app.restartAt > 0 && nowMs() > app.restartAt && app.target.kind != Target::None) startRecorder();
    if (app.recorder) {
        app.recorder->send("status");
        if (nowMs() - app.lastStatus > 20000) { logLine("recorder isn't answering"); app.lastError = "the recorder froze"; app.lastStatus = nowMs(); app.recorder->kill(); }
    }
    if (app.updatesOn && !app.checking && nowMs() >= app.nextCheck) {
        app.checking = true;
        app.nextCheck = nowMs() + 24 * 3600 * 1000.0;
        runLibraryLater(L"--check-update", "check-failed", 2 * 60000);
    }
    if (!app.updateFile.empty() && !recording() && app.jobs == 0) installUpdate();
    if (!app.update.empty() && !app.updateTold && !playing() && app.updateFile.empty() && !app.downloading) {
        app.updateTold = true;                                         // a check that landed mid-game is announced after it, not never
        notify(Light::Idle, L"Clipper " + app.update + L" is ready", L"Click here or open the tray menu to update. It takes a few seconds.", [] { startUpdate(); });
    }
    if (app.ending && nowMs() - app.closedAt > 90000) retire(app.ending);      // its minute ended long ago and it didn't go
    if (!app.saves.empty() && nowMs() - app.saves.front() > 60000) { app.saves.pop_front(); notify(Light::Bad, L"Clip not saved", L"Saving took too long. Is the drive busy or disconnected?"); }
    look();
    updateTray();
}

// ---------------------------------------------------------------- menu

struct OpenWindow { HWND window; DWORD process; std::wstring title, exe; };

std::vector<OpenWindow> openWindows() {
    std::vector<OpenWindow> out;
    EnumWindows([](HWND w, LPARAM p) -> BOOL {
        auto& out = *reinterpret_cast<std::vector<OpenWindow>*>(p);
        RECT r{};
        if (out.size() >= 8 || !IsWindowVisible(w) || IsIconic(w) || GetWindow(w, GW_OWNER) || (GetWindowLongW(w, GWL_EXSTYLE) & WS_EX_TOOLWINDOW)) return TRUE;
        GetClientRect(w, &r);
        const auto title = windowText(w);
        if (title.empty() || title == L"Program Manager" || r.right < 320 || r.bottom < 200) return TRUE;
        BOOL cloaked = FALSE;
        static const auto getAttribute = reinterpret_cast<HRESULT(WINAPI*)(HWND, DWORD, PVOID, DWORD)>(GetProcAddress(LoadLibraryW(L"dwmapi.dll"), "DwmGetWindowAttribute"));
        if (getAttribute) getAttribute(w, 14 /* DWMWA_CLOAKED */, &cloaked, sizeof cloaked);
        DWORD pid = 0;
        GetWindowThreadProcessId(w, &pid);
        if (cloaked || pid == GetCurrentProcessId()) return TRUE;
        out.push_back({w, pid, title, describe(w).exe()});
        return TRUE;
    }, LPARAM(&out));
    return out;
}

std::wstring withoutExe(std::wstring n) { if (n.size() > 4 && _wcsicmp(n.c_str() + n.size() - 4, L".exe") == 0) n.resize(n.size() - 4); return n; }

bool g_previewRecording = false;                                       // --menu-preview: a long recording is running
bool g_previewEnding = false;                                          // --menu-preview: show the row for a held ending
std::optional<State> g_preview;                                        // --menu-preview: a made-up status

// Option A of the 2026-12 redesign: the status, one Save button, what to record as three side-by-side
// choices with its list opening in place, and the rest as icons along the bottom.
FlyoutContent menu() {
    const State s = g_preview ? *g_preview : state();
    FlyoutContent c{APP_NAME, s.light, s.word, s.detail, s.problem, {}};
    auto add = [&](Row r) { c.rows.push_back(std::move(r)); };
    auto row = [](Row::Kind kind, Icon icon, std::wstring text, std::wstring value, bool selected, std::function<void()> action, bool stays) {
        return Row{kind, icon, std::move(text), std::move(value), selected, true, std::move(action), stays};
    };
    using P = App::Picking;
    Row saveRow{Row::Primary, Icon::None, L"Save last " + std::to_wstring(app.settings.clipSeconds) + L" s", hotkeyLabel()};
    saveRow.enabled = g_preview || (app.recorder && app.ready);
    saveRow.action = save;
    add(saveRow);
    const bool on = g_preview ? g_previewRecording : app.recordOn;
    Row record{Row::Item, on ? Icon::Stop : Icon::Record, on ? L"Stop recording" : L"Start recording"};
    record.value = on ? (g_preview ? L"12:34" : app.recordSince > 0 ? clock(nowMs() - app.recordSince) : L"starting") : g_preview || app.recordHotkeyOk ? app.settings.recordHotkey : L"";
    record.enabled = on || g_preview || (app.recorder && app.ready && !app.closing);
    record.selected = false;
    record.action = toggleRecording;
    add(record);

    // What to record. The segment shows the list being picked from, else what is being recorded.
    // The monitors and windows to offer: made-up ones in a preview, so pictures never hold what's on this desktop.
    struct Screen { std::wstring name, size; };
    std::vector<Screen> screens;
    if (g_preview) screens = {{L"Main monitor", L"2560×1080"}, {L"Monitor 2", L"1920×1080"}};
    else {
        const auto all = monitors();
        for (size_t i = 0; i < all.size(); ++i) {
            MONITORINFO info{sizeof info};
            GetMonitorInfoW(all[i], &info);
            screens.push_back({all.size() == 1 ? L"Whole monitor" : info.dwFlags & MONITORINFOF_PRIMARY ? L"Main monitor" : L"Monitor " + std::to_wstring(i + 1),
                               std::to_wstring(info.rcMonitor.right - info.rcMonitor.left) + L"×" + std::to_wstring(info.rcMonitor.bottom - info.rcMonitor.top)});
        }
    }
    const P shown = app.picking != P::None ? app.picking
                  : app.manual.kind == Target::Monitor ? P::Monitor : app.manual.kind == Target::Window ? P::Window : P::None;
    add({Row::Overline, Icon::None, L"WHAT TO RECORD"});
    add(row(Row::Segment, Icon::Gamepad, L"Games", L"", shown == P::None, [] {
        app.picking = P::None;
        if (app.manual.kind != Target::None) { app.manual = {}; setTarget({}); }
        if (!app.settings.autoStart) app.settings.edit([](Settings& s) { s.autoStart = true; });
    }, true));
    add(row(Row::Segment, Icon::Monitor, L"Monitor", L"", shown == P::Monitor, [n = screens.size()] {
        app.picking = P::Monitor;
        if (n == 1) { app.picking = P::None; app.manual = {Target::Monitor, nullptr, 0, 0, L"Desktop", L""}; setTarget(app.manual); }
    }, true));
    add(row(Row::Segment, Icon::Window, L"Window", L"", shown == P::Window, [] { app.picking = P::Window; }, true));

    if (shown == P::None)
        add({Row::Hint, Icon::None, app.settings.autoStart ? L"Starts by itself when a game opens." : L"Pick Games to record games again."});
    if (shown == P::Monitor)
        for (int i = 0; i < int(screens.size()); ++i) {
            add(row(Row::Choice, Icon::None, screens[i].name, screens[i].size,
                    app.manual.kind == Target::Monitor && app.manual.monitor == i,
                    [i] { app.picking = P::None; app.manual = {Target::Monitor, nullptr, 0, i, L"Desktop", L""}; setTarget(app.manual); }, false));
        }
    if (shown == P::Window) {
        auto windows = g_preview ? std::vector<OpenWindow>{{nullptr, 0, L"Roblox", L"RobloxPlayerBeta.exe"}, {nullptr, 0, L"#general | Friends - Discord", L"Discord.exe"},
                                                           {nullptr, 0, L"Minecraft 1.21", L"javaw.exe"}, {nullptr, 0, L"Spotify Premium", L"Spotify.exe"}}
                                 : openWindows();
        // The window being recorded is always offered, even past the first eight.
        if (app.manual.kind == Target::Window && app.manual.window && IsWindow(app.manual.window) &&
            std::none_of(windows.begin(), windows.end(), [](const OpenWindow& w) { return w.window == app.manual.window; }))
            windows.insert(windows.begin(), {app.manual.window, app.manual.process, windowText(app.manual.window), app.manual.exe});
        if (windows.empty()) add({Row::Hint, Icon::None, L"No windows are open to record."});
        for (auto& w : windows)
            add(row(Row::Choice, Icon::None, w.title, L"", app.manual.kind == Target::Window && app.manual.window == w.window, [w] {
                app.picking = P::None;
                app.manual = {Target::Window, w.window, w.process, 0, withoutExe(w.exe), w.exe};
                setTarget(app.manual);
            }, false));
    }
    if (!app.maybeGame.empty() && !listHas(app.settings.alwaysGames, app.maybeGame)) {
        add({Row::Hint, Icon::None, L"Not sure this is a game:"});
        add(row(Row::Choice, Icon::Gamepad, L"Record " + app.maybeName, L"as a game", false, [exe = app.maybeGame] { app.settings.edit([&](Settings& s) { s.alwaysGames.push_back(exe); }); }, false));
    }

    if (app.ending || g_previewEnding) {
        add({Row::Overline, Icon::None, L"LAST GAME"});
        add(row(Row::Choice, Icon::None, L"Save the ending of " + (app.ending ? app.endingName : L"Roblox"), L"", false, saveEnding, false));
    }
    if (!app.update.empty()) {
        add({Row::Overline, Icon::None, L"NEW VERSION"});
        add(row(Row::Choice, Icon::None, app.downloading || !app.updateFile.empty() ? L"Updating…" : L"Update to " + app.update,
                recording() ? L"after recording" : L"", false, [] { startUpdate(); }, false));
    }
    add(row(Row::Tool, Icon::Film, L"Library", L"", false, [] { openLibrary(); }, false));
    add(row(Row::Tool, Icon::Folder, L"Folder", L"", false, [] { openClips(); }, false));
    add(row(Row::Tool, Icon::Settings, L"Settings", L"", false, [] { openLibrary(L"--settings"); }, false));
    add(row(Row::Tool, Icon::Power, L"Quit", L"", false, [] { DestroyWindow(app.window); }, false));
    return c;
}

// Draws the menu in a few states into PNGs, for checking its look without opening it on the desktop.
int menuPreview(std::wstring folder) {
    while (!folder.empty() && (folder.back() == L' ' || folder.back() == L'"')) folder.pop_back();
    while (!folder.empty() && (folder.front() == L' ' || folder.front() == L'"')) folder.erase(folder.begin());
    std::error_code e;
    if (folder.empty() || (std::filesystem::create_directories(folder, e), !std::filesystem::is_directory(folder, e))) return 1;
    app.settings.clipSeconds = 30;
    app.settings.hotkey = L"Alt+S";
    app.settings.autoStart = true;
    const State recording{Light::Good, L"Buffering", L"Roblox · last 30 s", L""};
    struct Shot { const wchar_t* name; State state; App::Picking picking; Target manual; std::wstring maybe; };
    const Shot shots[] = {
        {L"1-games", recording, App::Picking::None, {}, L""},
        {L"2-problem", {Light::Warning, L"Buffering", L"Roblox · last 30 s", L"Your microphone has been silent for a while. Check that it isn't muted."}, App::Picking::None, {}, L""},
        {L"3-monitors", recording, App::Picking::Monitor, {}, L""},
        {L"4-windows", recording, App::Picking::Window, {}, L""},
        {L"5-recording-monitor", {Light::Good, L"Buffering", L"Desktop · last 30 s", L""}, App::Picking::None, {Target::Monitor, nullptr, 0, 0, L"Desktop", L""}, L""},
        {L"6-idle-maybe-game", {Light::Idle, L"Idle", L"Waiting for a game", L""}, App::Picking::None, {}, L"Minecraft"},
        {L"7-failing", {Light::Bad, L"Not recording", L"Roblox", L"Recording keeps failing: the graphics driver stopped answering. Trying again."}, App::Picking::None, {}, L""},
        {L"8-update", {Light::Idle, L"Idle", L"Waiting for a game", L""}, App::Picking::None, {}, L""},
        {L"9-ending", recording, App::Picking::None, {}, L""},
        {L"10-recording-video", recording, App::Picking::None, {}, L""},
    };
    std::string report;
    for (auto& shot : shots) {
        g_preview = shot.state;
        app.picking = shot.picking;
        app.manual = shot.manual;
        app.maybeGame = shot.maybe.empty() ? L"" : shot.maybe + L".exe";
        app.maybeName = shot.maybe;
        app.update = wcscmp(shot.name, L"8-update") == 0 ? L"0.2.0" : L"";
        g_previewEnding = wcscmp(shot.name, L"9-ending") == 0;
        g_previewRecording = wcscmp(shot.name, L"10-recording-video") == 0;
        const auto content = menu();
        for (float scale : {1.f, 1.5f}) {
            const auto path = folder + L"\\" + shot.name + (scale > 1 ? L"@150.png" : L".png");
            const float height = flyoutPicture(content, path, scale);
            if (scale == 1) report += winrt::to_string(shot.name) + " " + std::to_string(int(height)) + "\n";
        }
    }
    FILE* out = _wfopen((folder + L"\\heights.txt").c_str(), L"w");
    if (out) { fputs(report.c_str(), out); fclose(out); }
    return 0;
}

void showMenu(POINT at) {
    app.picking = App::Picking::None;
    openFlyout(at, menu, app.target.kind != Target::Game);             // no animation while a game runs
}

LRESULT CALLBACK windowProc(HWND wnd, UINT m, WPARAM wp, LPARAM lp) {
    if (m == app.taskbarCreated && m) { updateTray(true); return 0; }  // Explorer restarted
    switch (m) {
        case WM_HOTKEY: if (wp == kSendHotkey) sendOffered(); else if (wp == kRecordHotkey) toggleRecording(); else save(); return 0;
        case WM_TIMER: if (wp == kOfferEnds) endOffer(); else if (wp == kClock) refreshFlyout(); else tick(); return 0;
        case WM_FRONT: look(); return 0;
        case WM_UPDATENOW: startUpdate(); return 0;
        case WM_SAVEENDING: saveEnding(); return 0;
        case WM_RECORD: toggleRecording(); return 0;
        case WM_TRAY:
            if (LOWORD(lp) == WM_LBUTTONUP || LOWORD(lp) == WM_CONTEXTMENU || LOWORD(lp) == NIN_KEYSELECT) showMenu({short(LOWORD(wp)), short(HIWORD(wp))});
            return 0;
        case WM_SHOWMENU: {
            NOTIFYICONIDENTIFIER id{sizeof id, wnd, 1, {}};
            RECT r{};
            if (FAILED(Shell_NotifyIconGetRect(&id, &r))) GetWindowRect(GetDesktopWindow(), &r);
            showMenu({r.right, r.bottom});
            return 0;
        }
        case WM_RECORDER: {
            std::deque<Event> now;
            { std::lock_guard lock(app.eventLock); now.swap(app.events); }
            for (auto& e : now) handle(e);
            return 0;
        }
        case WM_POWERBROADCAST:
            // A capture from before sleep can't be trusted.
            if (wp == PBT_APMRESUMEAUTOMATIC && app.recorder && !app.closing) { logLine("woke from sleep"); app.restartAt = nowMs() + 3000; stopRecorder(); }
            return TRUE;
        case WM_QUERYENDSESSION: return TRUE;
        case WM_ENDSESSION: if (wp) DestroyWindow(wnd); return 0;
        case WM_DESTROY: PostQuitMessage(0); return 0;
    }
    return DefWindowProcW(wnd, m, wp, lp);
}

}  // namespace

int WINAPI wWinMain(HINSTANCE instance, HINSTANCE, PWSTR arguments, int) {
    SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
    // Before the single-copy check: a preview must never reach the running copy (it would open its menu).
    if (const wchar_t* at = wcsstr(arguments, L"--menu-preview")) {    // draws the menu to files and ends; shows nothing
        winrt::init_apartment(winrt::apartment_type::single_threaded);
        uiStart(instance);
        const int done = menuPreview(at + 14);
        uiStop();
        return done;
    }
    wchar_t test[32]{};                                                // tests run a second copy next to the real one
    GetEnvironmentVariableW(L"CLIPPER_TEST_NAME", test, 32);
    const std::wstring className = std::wstring(L"ClipperAgent") + test;
    winrt::handle once{CreateMutexW(nullptr, TRUE, (className + L"Running").c_str())};
    const bool alreadyRunning = GetLastError() == ERROR_ALREADY_EXISTS, quit = wcsstr(arguments, L"--quit") != nullptr;
    if (wcsstr(arguments, L"--update-now")) {                          // same as clicking Update in the running copy's menu
        if (HWND other = FindWindowW(className.c_str(), nullptr)) PostMessageW(other, WM_UPDATENOW, 0, 0);
        return 0;
    }
    if (wcsstr(arguments, L"--save-ending")) {                         // same as clicking "Save the ending" in the running copy's menu
        if (HWND other = FindWindowW(className.c_str(), nullptr)) PostMessageW(other, WM_SAVEENDING, 0, 0);
        return 0;
    }
    if (wcsstr(arguments, L"--record")) {                              // same as clicking Start or Stop recording in the running copy's menu
        if (HWND other = FindWindowW(className.c_str(), nullptr)) PostMessageW(other, WM_RECORD, 0, 0);
        return 0;
    }
    if (alreadyRunning || quit) {                                      // already running: show its menu, or end it
        if (HWND other = FindWindowW(className.c_str(), nullptr)) {
            AllowSetForegroundWindow(ASFW_ANY);
            PostMessageW(other, quit ? WM_CLOSE : WM_SHOWMENU, 0, 0);
            if (quit) WaitForSingleObject(once.get(), 30000);          // released when it has really finished
        }
        return 0;
    }
    winrt::init_apartment(winrt::apartment_type::single_threaded);
    logOpen(L"agent.log");
    app.instance = instance;
    app.goodSound = makeSound(784, 1175, 0.12);
    app.badSound = makeSound(392, 294, 0.16);
    app.startSound = makeSound(587, 880, 0.12);
    app.stopSound = makeSound(880, 587, 0.12);
    uiStart(instance);

    WNDCLASSW c{};
    c.lpfnWndProc = windowProc;
    c.hInstance = instance;
    c.lpszClassName = className.c_str();
    RegisterClassW(&c);
    app.taskbarCreated = RegisterWindowMessageW(L"TaskbarCreated");
    app.window = CreateWindowExW(WS_EX_TOOLWINDOW, className.c_str(), APP_NAME, WS_POPUP, 0, 0, 0, 0, nullptr, nullptr, instance, nullptr);

    std::error_code noFile;
    const bool firstRun = !fs::exists(Settings::path(), noFile) && !noFile;
    loadSettings(true);
    const bool testUpdates = GetEnvironmentVariableW(L"CLIPPER_TEST_UPDATES", nullptr, 0) > 0;
    app.updatesOn = testUpdates || !fs::exists(programFolder() / L"portable");
    app.nextCheck = nowMs() + (testUpdates ? 3000 : 60000);       // not while Windows is still starting up
    app.installed = findInstalledGames();
    app.installedAt = nowMs();
    logLine("%zu installed games found", app.installed.size());
    updateTray(true);
    if (firstRun) notify(Light::Idle, L"Clipper is running", L"It records by itself when a game opens. " + (app.hotkeyOk ? L"Press " + hotkeyLabel() + L" to save the last " + std::to_wstring(app.settings.clipSeconds) + L" seconds."
        : hotkeyLabel() + L" is used by another app, so pick another save key in Settings.") + L"\nIts icon is by the clock, maybe behind the ^ arrow. Click here for settings.", [] { openLibrary(L"--settings"); }, 15000);
    if (const wchar_t* at = wcsstr(arguments, L"--monitor ")) { app.manual = {Target::Monitor, nullptr, 0, _wtoi(at + 10), L"Desktop", L""}; setTarget(app.manual); }
    SetTimer(app.window, kTick, 2000, nullptr);
    const HWINEVENTHOOK hook = SetWinEventHook(EVENT_SYSTEM_FOREGROUND, EVENT_SYSTEM_FOREGROUND, nullptr,
        [](HWINEVENTHOOK, DWORD, HWND, LONG, LONG, DWORD, DWORD) { PostMessageW(app.window, WM_FRONT, 0, 0); }, 0, 0, WINEVENT_OUTOFCONTEXT);

    MSG msg;
    while (GetMessageW(&msg, nullptr, 0, 0) > 0) { TranslateMessage(&msg); DispatchMessageW(&msg); }

    UnhookWinEvent(hook);
    UnregisterHotKey(nullptr, kHotkey);
    NOTIFYICONDATAW n{};
    n.cbSize = sizeof n;
    n.hWnd = app.window;
    n.uID = 1;
    Shell_NotifyIconW(NIM_DELETE, &n);
    stopRecorder();
    retire(app.ending);                                                // a held ending goes too, before the events it reports to are destroyed
    while (app.retiring > 0) Sleep(20);                                // a save may still be being written
    uiStop();
    logLine("bye");
    return 0;
}
