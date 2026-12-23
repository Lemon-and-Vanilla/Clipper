#include "settings.h"

#include <algorithm>
#include <fstream>
#include <sstream>

#include <shlobj.h>

namespace fs = std::filesystem;

bool listHas(const std::vector<std::wstring>& list, const std::wstring& name) {
    return std::any_of(list.begin(), list.end(), [&](auto& x) { return _wcsicmp(x.c_str(), name.c_str()) == 0; });
}

fs::path Settings::path() { return testPath.empty() ? dataFolder() / L"settings.ini" : testPath; }

static uint64_t sizeOfD() {
    ULARGE_INTEGER total{};
    return GetDriveTypeW(L"D:\\") == DRIVE_FIXED && GetDiskFreeSpaceExW(L"D:\\", nullptr, &total, nullptr) ? total.QuadPart : 0;
}

std::wstring defaultClips(uint64_t sizeOfD) {
    if (sizeOfD >= 100ull << 30) return L"D:\\Clips";
    wchar_t* videos = nullptr;
    std::wstring result = L"C:\\Clips";
    if (SUCCEEDED(SHGetKnownFolderPath(FOLDERID_Videos, 0, nullptr, &videos))) result = std::wstring(videos) + L"\\Clips";
    CoTaskMemFree(videos);
    return result;
}

static std::wstring join(const std::vector<std::wstring>& list) {
    std::wstring out;
    for (auto& x : list) out += (out.empty() ? L"" : L"|") + x;
    return out;
}

static std::vector<std::wstring> split(const std::wstring& text) {
    std::vector<std::wstring> out;
    std::wstringstream in(text);
    for (std::wstring part; std::getline(in, part, L'|');) if (!part.empty()) out.push_back(part);
    return out;
}

bool Settings::load() {
    std::map<std::string, std::wstring> v;
    std::ifstream in(path());
    std::error_code missing;
    if (!in && fs::exists(path(), missing)) return false;       // a missing file just means the defaults
    for (std::string line; std::getline(in, line);) {
        if (!line.empty() && line.back() == '\r') line.pop_back();
        const auto eq = line.find('=');
        if (line.empty() || line[0] == '#' || eq == std::string::npos) continue;
        v[line.substr(0, eq)] = wide(line.substr(eq + 1));
    }
    auto text = [&](const char* k, std::wstring& to) { if (v.count(k)) { to = v[k]; v.erase(k); } };
    auto flag = [&](const char* k, bool& to) { if (v.count(k)) { to = v[k] == L"1"; v.erase(k); } };
    auto list = [&](const char* k, std::vector<std::wstring>& to) { if (v.count(k)) { to = split(v[k]); v.erase(k); } };
    auto number = [&](const char* k, double& to, double lo, double hi) {
        if (!v.count(k)) return;
        wchar_t* end = nullptr;
        const double d = wcstod(v[k].c_str(), &end);
        if (end != v[k].c_str() && d == d) to = std::clamp(d, lo, hi);       // a typo keeps the default
        v.erase(k);
    };
    double seconds = clipSeconds;
    number("clip_seconds", seconds, 10, 120);
    clipSeconds = int(seconds);
    double limit = discordLimitMb;
    number("discord_limit_mb", limit, 1, 5000);
    discordLimitMb = int(limit);
    text("clips_folder", clipsFolder);
    text("hotkey", hotkey);
    text("mic", mic);
    text("mic_fallback", micFallback);
    flag("auto_start", autoStart);
    flag("sound", sound);
    flag("popup", popup);
    number("volume_game", volumeGame, 0, 4);
    number("volume_mic", volumeMic, 0, 4);
    number("volume_voice", volumeVoice, 0, 4);
    number("volume_other", volumeOther, 0, 4);
    list("voice_apps", voiceApps);
    list("ignore_apps", ignoreApps);
    list("always_games", alwaysGames);
    list("never_games", neverGames);
    flag("discord_ready", discordReady);
    text("send_hotkey", sendHotkey);
    text("record_hotkey", recordHotkey);
    others = std::move(v);
    if (clipsFolder.empty()) clipsFolder = defaultClips(sizeOfD());
    return true;
}

bool Settings::save() const {
    // Written to the side and swapped in, so a crash can't leave a half-written file. The library uses ".new", so this
    // program has a name of its own, and both can't write one file at once.
    const fs::path to = path(), temp = to.wstring() + L".tray";
    {
        std::ofstream out(temp, std::ios::trunc);
        out << "# Clip recorder settings. Lists are separated by |\n"
            << "clip_seconds=" << clipSeconds << "\nclips_folder=" << utf8(clipsFolder) << "\nhotkey=" << utf8(hotkey)
            << "\nmic=" << utf8(mic) << "\nmic_fallback=" << utf8(micFallback) << "\nauto_start=" << autoStart
            << "\nsound=" << sound << "\npopup=" << popup << "\ndiscord_limit_mb=" << discordLimitMb << "\nvolume_game=" << volumeGame << "\nvolume_mic=" << volumeMic
            << "\nvolume_voice=" << volumeVoice << "\nvolume_other=" << volumeOther << "\nvoice_apps=" << utf8(join(voiceApps))
            << "\nignore_apps=" << utf8(join(ignoreApps)) << "\nalways_games=" << utf8(join(alwaysGames))
            << "\nnever_games=" << utf8(join(neverGames))
            << "\ndiscord_ready=" << discordReady << "\nsend_hotkey=" << utf8(sendHotkey) << "\nrecord_hotkey=" << utf8(recordHotkey) << "\n";
        for (auto& [key, value] : others) out << key << "=" << utf8(value) << "\n";
        out.flush();
        if (!out) return false;
    }
    // The library may have the file open for a moment, which makes the swap fail. Try again shortly.
    for (int tries = 0; tries < 10; ++tries) {
        std::error_code failed;
        fs::rename(temp, to, failed);
        if (!failed) return true;
        Sleep(50);
    }
    logLine("couldn't save settings.ini");
    return false;
}
