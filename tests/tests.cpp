// Automated checks for the parts that can be tested without a game: pacing, audio drift, the replay buffer and files.
#include "../src/agent/games.h"
#include "../src/common/process.h"
#include "../src/recorder/clip_writer.h"
#include "../src/recorder/pacer.h"
#include "../src/recorder/resampler.h"

#include <fstream>
#include <iterator>
#include <random>
#include <set>

static int g_failed = 0, g_passed = 0;
#define CHECK(cond, ...) do { if (cond) ++g_passed; else { ++g_failed; printf("FAILED %s:%d  %s  ", __FILE__, __LINE__, #cond); printf(__VA_ARGS__); printf("\n"); } } while (0)

// Plays a game at `fps` on a monitor with `hz` refresh through the pacer, the way the recorder drives it.
struct PaceResult { int repeats = 0, dropped = 0, delivered = 0; double worstOffset = 0, unevenness = 0; };
static PaceResult pace(double fps, double hz, int batch, double seconds = 30) {
    Pacer<int> pacer;
    PaceResult r;
    std::mt19937 rng(1);
    std::uniform_real_distribution<double> jitter(-1.5, 1.5);
    // Windows hands over the newest drawn frame at each monitor refresh, at most one per 12 ms.
    std::vector<double> arrivals;
    double lastShown = -1;
    for (double refresh = 5, drawn = 0, next = 5 + jitter(rng), n = 0; refresh < seconds * 1000 + 500; refresh += 1000 / hz) {
        while (next <= refresh) { drawn = next; ++n; next = 5 + n * 1000 / fps + jitter(rng); }
        if (drawn > (arrivals.empty() ? 0 : arrivals.back()) && (arrivals.empty() || refresh >= arrivals.back() + 11.9)) arrivals.push_back(refresh);
    }
    for (double a : arrivals) r.delivered += a >= 1000 && a < seconds * 1000;
    size_t arrived = 0;
    int id = 0, steps = int(seconds * 60);
    std::vector<double> moves;
    for (int k = batch - 1; k < steps; k += batch) {
        const double wake = k * 1000.0 / 60 + 40;
        while (arrived < arrivals.size() && arrivals[arrived] < wake) pacer.add(arrivals[arrived++], id++);
        for (int s = k - batch + 1; s <= k; ++s) {
            const double content = s * 1000.0 / 60;
            auto shown = pacer.pick(content, [&](int) { ++r.dropped; });
            if (s < 60) { if (shown) lastShown = shown->stamp; continue; }
            if (!shown) { ++r.repeats; continue; }
            r.worstOffset = std::max(r.worstOffset, std::abs(shown->stamp - content));
            if (lastShown >= 0) moves.push_back(shown->stamp - lastShown);
            lastShown = shown->stamp;
        }
    }
    for (double m : moves) r.unevenness = std::max(r.unevenness, std::abs(m - 1000.0 / 60));
    return r;
}

static void testPacer() {
    for (int batch : {1, 4, 6})
        for (double hz : {60.0, 144.0, 200.0}) {
            for (double fps : {59.0, 60.0, 61.0, 72.0, 90.0, 120.0, 144.0, 200.0, 400.0}) {
                auto r = pace(fps, hz, batch);
                const int needed = std::max(0, 1740 - r.delivered);             // repeats nobody could avoid
                CHECK(r.repeats <= needed + 1740 * 0.02, "fps %.0f hz %.0f batch %d: %d repeats, needed %d", fps, hz, batch, r.repeats, needed);
                CHECK(r.worstOffset < 30, "fps %.0f hz %.0f batch %d: picture off by %.1f ms", fps, hz, batch, r.worstOffset);
            }
            auto slow = pace(30, hz, batch);
            CHECK(std::abs(slow.repeats - 870) < 30, "30 fps game: %d repeats, expected about 870", slow.repeats);
        }
}

static void testResampler() {
    for (double ppm : {0.0, 100.0, -300.0}) {
        DriftResampler r;
        std::mt19937 rng(2);
        std::uniform_real_distribution<double> jitter(-24, 24);              // +-0.5 ms timestamp noise
        const double rate = 48000 * (1 + ppm / 1e6), minutes = 10;
        int64_t expectedNext = -1, gaps = 0, n = 0;
        double worst = 0;
        std::vector<float> block(480 * 2);
        for (int b = 0; b < int(minutes * 6000); ++b) {
            for (int i = 0; i < 480; ++i, ++n) {                             // a slow 1 Hz wave, so its value reveals timing
                const float v = float(0.5 * std::sin(2 * 3.14159265358979 * (double(n) / rate)));
                block[i * 2] = block[i * 2 + 1] = v;
            }
            const double truePos = double(n - 480) / rate * 48000;
            r.feed(block.data(), 480, truePos + jitter(rng), [&](int64_t pos, const float* s, size_t count) {
                if (expectedNext >= 0 && pos != expectedNext) ++gaps;
                expectedNext = pos + int64_t(count);
                if (b < 1000) return;
                // Compare with the same wave on the shared clock: the difference is timing error.
                for (size_t i = 0; i < count; i += 97) {
                    const double ideal = 0.5 * std::sin(2 * 3.14159265358979 * (double(pos + int64_t(i)) / 48000));
                    worst = std::max(worst, std::abs(s[i * 2] - ideal));
                }
            });
        }
        CHECK(gaps == 0, "%lld gaps at %.0f ppm", gaps, ppm);
        CHECK(r.resyncs == 1, "%d resyncs at %.0f ppm", r.resyncs, ppm);
        CHECK(std::abs(r.error) < 96, "timing error %.0f samples at %.0f ppm", r.error, ppm);
        const double ms = worst / (0.5 * 2 * 3.14159265358979) * 1000;
        CHECK(ms < 2.5, "audio up to %.2f ms off at %.0f ppm", ms, ppm);
    }
    DriftResampler jump;                                                     // a one-second hiccup must re-sync, not stretch
    std::vector<float> block(960);
    int64_t last = 0;
    auto sink = [&](int64_t pos, const float*, size_t c) { last = pos + int64_t(c); };
    for (int b = 0; b < 100; ++b) jump.feed(block.data(), 480, b * 480.0, sink);
    jump.feed(block.data(), 480, 100 * 480 + 48000, sink);
    CHECK(jump.resyncs == 2, "%d resyncs", jump.resyncs);
    CHECK(std::abs(double(last) - (101 * 480 + 48000)) < 5, "ended at %lld", last);
}

static Packet fakePacket(int size, bool key) {
    Packet p(av_packet_alloc());
    av_new_packet(p.get(), size);
    memset(p->data, 0, size_t(size));
    if (key) p->flags |= AV_PKT_FLAG_KEY;
    return p;
}

// Devices that get the time wrong must not lose their sound.
static void testPacketTimes() {
    const double wrap = 184467440.73709551616;
    for (double now : {60000.0, wrap - 5, wrap + 10, wrap * 1.014, wrap * 3.5}) {         // from just started to a week on
        const double start = now - 25;
        CHECK(std::abs(packetStart(uint64_t(start * 10000), false, now, 10) - start) < 0.01, "healthy device at %.0f", now);
        const double wrapped = std::fmod(start, wrap);
        CHECK(std::abs(packetStart(uint64_t(wrapped * 10000), false, now, 10) - start) < 0.01, "overflowed device at %.0f", now);
    }
    CHECK(packetStart(0, false, 5000, 10) == 4990, "no stamp");
    CHECK(packetStart(123, true, 5000, 10) == 4990, "stamp marked as wrong");
    CHECK(packetStart(uint64_t(9e6 * 10000), false, 5000, 10) == 4990, "stamp far in the future");
}

static void testBuffer() {
    ReplayBuffer buffer(30000, 500 << 20);
    CHECK(buffer.snapshot(0, 1000).empty(), "empty buffer");
    const double t0 = 5000;
    for (int i = 0; i < 60 * 120; ++i) {
        buffer.push(kVideo, t0 + i * 1000.0 / 60, fakePacket(1000, i % 60 == 0));
        if (i % 2 == 0) buffer.push(kMix, t0 + i * 1000.0 / 60, fakePacket(100, true));
        if (i == 60 * 50) {
            const double now = t0 + i * 1000.0 / 60;
            auto clip = buffer.snapshot(now - 30000, now);
            CHECK(clip.start <= now - 30000 && clip.start > now - 31001, "start %.0f, now %.0f", clip.start, now);
            CHECK(clip.packets[kVideo].front().packet->flags & AV_PKT_FLAG_KEY, "must start on a keyframe");
            CHECK(clip.packets[kMix].front().time >= clip.start - 0.01, "audio before video");
        }
    }
    CHECK(buffer.seconds() >= 30 && buffer.seconds() < 31.1, "holds %.2f s", buffer.seconds());
    const double now = t0 + 60 * 120 * 1000.0 / 60;
    auto held = buffer.snapshot(now - 30000, now);
    const size_t count = held.packets[kVideo].size();
    held.packets[kVideo].front().packet->data[0] = 0x5A;                      // a mark that only a still-valid packet keeps
    for (int i = 0; i < 60 * 60; ++i) buffer.push(kVideo, now + i * 1000.0 / 60, fakePacket(1000, i % 60 == 0));
    CHECK(held.packets[kVideo].size() == count && held.packets[kVideo].front().packet->data[0] == 0x5A, "snapshot must outlive eviction");
    buffer.setKeep(10000);
    CHECK(buffer.seconds() < 11.1, "after shortening: %.2f s", buffer.seconds());

    ReplayBuffer capped(120000, 1 << 20);                                     // the memory cap wins over the length
    for (int i = 0; i < 60 * 60; ++i) capped.push(kVideo, i * 1000.0 / 60, fakePacket(10000, i % 60 == 0));
    CHECK(capped.size() < (2 << 20), "%zu bytes", capped.size());

    ReplayBuffer oneKey(120000, 1 << 20);                                     // an encoder that sends a single keyframe can't grow it without end
    for (int i = 0; i < 60 * 60; ++i) oneKey.push(kVideo, i * 1000.0 / 60, fakePacket(10000, i == 0));
    CHECK(oneKey.size() < (2 << 20), "one keyframe: %zu bytes", oneKey.size());
}

static void testNames() {
    CHECK(safeName(L"Tom Clancy's: R6 / Siege?") == L"Tom Clancy's  R6   Siege", "%ls", safeName(L"Tom Clancy's: R6 / Siege?").c_str());
    CHECK(safeName(L"...") == L"Clip", "dots only");
    CHECK(safeName(L"CON") == L"CON_", "reserved name");
    CHECK(safeName(L"") == L"Clip", "empty");
    CHECK(safeName(L"..\\..\\Windows") .find(L'\\') == std::wstring::npos, "path escape");
}

static void testGames() {
    Settings s;
    const std::vector<InstalledGame> installed{{L"D:\\SteamLibrary\\steamapps\\common\\Phasmophobia\\", L"Phasmophobia"},
                                               {L"D:\\SteamLibrary\\steamapps\\common\\wallpaper_engine\\", L"Wallpaper Engine"},
                                               {L"D:\\SteamLibrary\\steamapps\\common\\GarrysMod\\", L"Garry's Mod"}};
    auto is = [&](const wchar_t* path, const wchar_t* title, const wchar_t* cls, Verdict v, const wchar_t* name) {
        const auto r = identify({path, title, cls}, installed, s);
        CHECK(r.verdict == v && (v != Verdict::Game || r.name == name), "%ls -> %d %ls", path, int(r.verdict), r.name.c_str());
    };
    using enum Verdict;
    is(L"C:\\Program Files\\Java\\bin\\javaw.exe", L"Minecraft* 26.4 - Multiplayer", L"SDL_app", Game, L"Minecraft");
    is(L"C:\\Program Files\\Java\\bin\\javaw.exe", L"IntelliJ", L"SunAwtFrame", NotGame, L"");
    is(L"C:\\x\\javaw.exe", L"Minecraft Launcher", L"SunAwtFrame", NotGame, L"");
    is(L"C:\\Users\\a\\AppData\\Local\\Roblox\\Versions\\version-1\\RobloxPlayerBeta.exe", L"Roblox", L"", Game, L"Roblox");
    is(L"C:\\Users\\a\\AppData\\Local\\Roblox\\Versions\\version-1\\RobloxStudioBeta.exe", L"Roblox Studio", L"", NotGame, L"");
    is(L"d:\\steamlibrary\\steamapps\\common\\GarrysMod\\bin\\win64\\gmod.exe", L"Garry's Mod", L"Valve001", Game, L"Garry's Mod");
    is(L"D:\\SteamLibrary\\steamapps\\common\\wallpaper_engine\\wallpaper64.exe", L"", L"", NotGame, L"");
    is(L"D:\\SteamLibrary\\steamapps\\common\\Phasmophobia\\UnityCrashHandler64.exe", L"", L"", NotGame, L"");
    is(L"E:\\SteamLibrary\\steamapps\\common\\New Game\\game.exe", L"", L"", Game, L"New Game");
    is(L"E:\\SteamLibrary\\steamapps\\common\\Crashlands\\Crashlands.exe", L"", L"", Game, L"Crashlands");       // "crash" in a game's own name
    is(L"E:\\SteamLibrary\\steamapps\\common\\New Game\\crashpad_handler.exe", L"", L"", NotGame, L"");
    is(L"E:\\SteamLibrary\\steamapps\\common\\New Game\\CrashReportClient.exe", L"", L"", NotGame, L"");
    is(L"C:\\XboxGames\\Halo Infinite\\Content\\HaloInfinite.exe", L"", L"", Game, L"Halo Infinite");
    is(L"C:\\Program Files\\Epic Games\\Fortnite\\FortniteGame\\Binaries\\Win64\\FortniteClient-Win64-Shipping.exe", L"", L"", Game, L"Fortnite");
    is(L"C:\\Program Files\\Google\\Chrome\\chrome.exe", L"YouTube", L"", NotGame, L"");
    is(L"C:\\Windows\\explorer.exe", L"", L"", NotGame, L"");
    is(L"C:\\Indie\\MyGame-Win64-Shipping.exe", L"", L"", MaybeGame, L"");
    s.alwaysGames = {L"mygame-win64-shipping.exe"};
    s.neverGames = {L"gmod.exe"};
    is(L"C:\\Indie\\MyGame-Win64-Shipping.exe", L"", L"", Game, L"MyGame");
    is(L"d:\\steamlibrary\\steamapps\\common\\GarrysMod\\bin\\win64\\gmod.exe", L"", L"", NotGame, L"");
}

static void testDefaultClips() {
    CHECK(defaultClips(1000ull << 30) == L"D:\\Clips", "a big D: drive gets the clips");
    CHECK(defaultClips(0).ends_with(L"\\Clips") && !defaultClips(0).starts_with(L"D:\\Clips"), "no D: drive: Videos");
    CHECK(defaultClips(20ull << 30) == defaultClips(0), "a small D: (a recovery partition) isn't used");
}

static void testSettingsEdit() {
    // The tray app holds an old copy while the library saves a new hotkey; the tray app's own change must not undo it.
    const auto file = std::filesystem::temp_directory_path() / L"clipper-settings-test.ini";
    Settings::testPath = file;
    std::filesystem::remove(file);
    Settings tray;
    tray.hotkey = L"Alt+F8";
    tray.save();
    Settings library;
    library.load();
    library.hotkey = L"Ctrl+Shift+K";
    library.save();
    tray.edit([](Settings& s) { s.alwaysGames.push_back(L"mygame.exe"); });
    Settings now;
    now.load();
    CHECK(now.hotkey == L"Ctrl+Shift+K", "the library's hotkey was lost: %ls", now.hotkey.c_str());
    CHECK(now.alwaysGames.size() == 1 && now.alwaysGames[0] == L"mygame.exe", "the tray app's own change was lost");
    CHECK(tray.alwaysGames.size() == 1, "the tray app doesn't show its own change");
    {   // A folder with accents and kanji, and a key this version doesn't know, both survive another program's save.
        Settings a; a.load(); a.clipsFolder = L"D:\\Clips \u00C9toile \u65E5\u672C";
        a.save();
        { std::ofstream add(file, std::ios::app | std::ios::binary); add << "from_a_newer_version=keep me\n"; }
        Settings b; b.load(); b.hotkey = L"Alt+F9"; b.save();
        Settings c; c.load();
        CHECK(c.clipsFolder == L"D:\\Clips \u00C9toile \u65E5\u672C", "the folder name was damaged: %ls", c.clipsFolder.c_str());
        std::ifstream in(file, std::ios::binary); std::string text((std::istreambuf_iterator<char>(in)), {});
        CHECK(text.find("from_a_newer_version=keep me") != std::string::npos, "an unknown key was dropped");
    }
    std::filesystem::remove(file);
    Settings::testPath.clear();
}

static void testOverlaps() {
    using Tracks = std::map<DWORD, int>;
    // explorer 1 -> opera 10 -> opera sound 11, opera page 12, Roblox 20 -> crash handler 21; Discord 30 -> Discord sound 31; Steam 40 -> game 41
    const ProcessMap all{{1, {0, L"explorer.exe"}}, {10, {1, L"opera.exe"}}, {11, {10, L"opera.exe"}}, {12, {10, L"opera.exe"}}, {20, {10, L"RobloxPlayerBeta.exe"}},
                         {21, {20, L"RobloxCrashHandler.exe"}}, {30, {1, L"Discord.exe"}}, {31, {30, L"Discord.exe"}}, {40, {1, L"steam.exe"}}, {41, {40, L"game.exe"}}};
    auto is = [&](const char* what, Tracks wanted, std::set<DWORD> playing, Tracks expected) { CHECK(withoutOverlaps(wanted, playing, all) == expected, "%s", what); };
    is("nothing overlaps", {{20, kGame}, {30, kVoice}}, {20, 31}, {{20, kGame}, {30, kVoice}});
    is("browser that launched the game keeps its own sound", {{20, kGame}, {10, kOther}, {30, kVoice}}, {20, 11, 31}, {{20, kGame}, {11, kOther}, {30, kVoice}});
    is("launcher with no sound process of its own", {{41, kGame}, {40, kOther}}, {41, 40}, {{41, kGame}});
    is("helper inside the game", {{20, kGame}, {21, kOther}}, {20, 21}, {{20, kGame}});
    is("no game: whole browser, once", {{10, kOther}, {20, kOther}}, {11, 20}, {{10, kOther}});
    is("voice app started by a browser", {{31, kVoice}, {30, kOther}}, {31}, {{31, kVoice}});
}

int main() {
    testPacer();
    testResampler();
    testPacketTimes();
    testBuffer();
    testNames();
    testGames();
    testSettingsEdit();
    testDefaultClips();
    testOverlaps();
    printf("%d passed, %d failed\n", g_passed, g_failed);
    return g_failed ? 1 : 0;
}
