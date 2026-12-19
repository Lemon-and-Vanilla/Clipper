#include "games.h"

#include <algorithm>
#include <fstream>
#include <sstream>

namespace fs = std::filesystem;

static std::wstring lower(std::wstring s) {
    CharLowerBuffW(s.data(), DWORD(s.size()));
    return s;
}

static std::string readAll(const fs::path& p) {
    std::ifstream in(p, std::ios::binary);
    std::stringstream s;
    s << in.rdbuf();
    return s.str();
}

// The quoted text after a "key" in Steam's or Epic's files, starting at `from`.
static std::wstring quotedValue(const std::string& text, const std::string& key, size_t* from = nullptr) {
    size_t at = text.find("\"" + key + "\"", from ? *from : 0);
    if (at == std::string::npos) { if (from) *from = at; return {}; }
    at = text.find('"', at + key.size() + 2);
    std::string out;
    if (at != std::string::npos)
        for (++at; at < text.size() && text[at] != '"'; ++at) {
            if (text[at] == '\\' && at + 1 < text.size()) ++at;
            out += text[at];
        }
    if (from) *from = at;
    return wide(out);
}

static std::wstring registryText(HKEY root, const wchar_t* key, const wchar_t* value) {
    wchar_t text[MAX_PATH]{};
    DWORD size = sizeof text;
    return RegGetValueW(root, key, value, RRF_RT_REG_SZ, nullptr, text, &size) == ERROR_SUCCESS ? text : L"";
}

std::vector<InstalledGame> findInstalledGames() {
    std::vector<InstalledGame> out;
    std::error_code e;
    std::wstring steam = registryText(HKEY_CURRENT_USER, L"Software\\Valve\\Steam", L"SteamPath");
    if (!steam.empty()) {
        const std::string libraries = readAll(fs::path(steam) / L"steamapps" / L"libraryfolders.vdf");
        for (size_t at = 0; at != std::string::npos;) {
            const std::wstring folder = quotedValue(libraries, "path", &at);
            if (folder.empty()) break;
            const fs::path apps = fs::path(folder) / L"steamapps";
            for (fs::directory_iterator it(apps, e), end; !e && it != end; it.increment(e)) {
                const auto file = it->path().filename().wstring();
                if (file.rfind(L"appmanifest_", 0) != 0) continue;
                const std::string text = readAll(it->path());
                const auto name = quotedValue(text, "name"), dir = quotedValue(text, "installdir");
                if (!name.empty() && !dir.empty()) out.push_back({(apps / L"common" / dir).wstring() + L"\\", name});
            }
            e.clear();
        }
    }
    wchar_t data[MAX_PATH]{};
    GetEnvironmentVariableW(L"ProgramData", data, MAX_PATH);
    for (fs::directory_iterator it(fs::path(data) / L"Epic\\EpicGamesLauncher\\Data\\Manifests", e), end; !e && it != end; it.increment(e)) {
        if (it->path().extension() != L".item") continue;
        const std::string text = readAll(it->path());
        auto name = quotedValue(text, "DisplayName"), dir = quotedValue(text, "InstallLocation");
        std::replace(dir.begin(), dir.end(), L'/', L'\\');
        if (!name.empty() && !dir.empty()) out.push_back({dir + (dir.back() == L'\\' ? L"" : L"\\"), name});
    }
    return out;
}

static bool contains(const std::wstring& text, const wchar_t* part) { return text.find(part) != std::wstring::npos; }

Identity identify(const WindowInfo& window, const std::vector<InstalledGame>& installed, const Settings& settings) {
    const std::wstring exe = lower(window.exe()), path = lower(window.path), title = lower(window.title);
    if (exe.empty()) return {};
    auto plainName = [&] {                                  // "MyGame-Win64-Shipping.exe" -> "MyGame"
        std::wstring n = window.exe();
        if (const auto dot = n.rfind(L'.'); dot != std::wstring::npos) n.resize(dot);
        for (const wchar_t* tail : {L"-Win64-Shipping", L"-WinGDK-Shipping", L"_x64", L"-win64", L"64"})
            if (const size_t l = wcslen(tail); n.size() > l + 2 && _wcsicmp(n.c_str() + n.size() - l, tail) == 0) n.resize(n.size() - l);
        return n;
    };

    if (listHas(settings.neverGames, window.exe())) return {};
    const bool always = listHas(settings.alwaysGames, window.exe());

    // Names that a path can't tell us.
    struct Known { const wchar_t *exe, *name; };
    static const Known known[] = {
        {L"robloxplayerbeta.exe", L"Roblox"},       {L"fortniteclient-win64-shipping.exe", L"Fortnite"},
        {L"minecraft.windows.exe", L"Minecraft"},   {L"valorant-win64-shipping.exe", L"VALORANT"},
        {L"league of legends.exe", L"League of Legends"}, {L"r5apex.exe", L"Apex Legends"}, {L"r5apex_dx12.exe", L"Apex Legends"},
        {L"overwatch.exe", L"Overwatch"},           {L"rocketleague.exe", L"Rocket League"}, {L"gta5.exe", L"Grand Theft Auto V"},
        {L"cs2.exe", L"Counter-Strike 2"},          {L"phasmophobia.exe", L"Phasmophobia"}, {L"cod.exe", L"Call of Duty"},
        {L"genshinimpact.exe", L"Genshin Impact"},  {L"osu!.exe", L"osu!"},
    };
    for (auto& k : known) if (exe == k.exe) return {Verdict::Game, k.name};

    // Minecraft Java is just "Java" to Windows, so its window title decides.
    if (exe == L"javaw.exe" || exe == L"java.exe") {
        if (title.rfind(L"minecraft", 0) == 0 && !contains(title, L"launcher")) return {Verdict::Game, L"Minecraft"};
        if (window.className.rfind(L"GLFW", 0) == 0 || window.className.rfind(L"LWJGL", 0) == 0) return {Verdict::Game, L"Minecraft"};
        return always ? Identity{Verdict::Game, window.title.empty() ? L"Java" : window.title} : Identity{};
    }

    // Helper programs that sit in game folders but aren't the game.
    bool helper = false;
    for (const wchar_t* word : {L"crashhandler", L"crashreport", L"crashpad", L"crashsender", L"crash_", L"launcher", L"setup", L"redist", L"webhelper", L"anticheat", L"_be.exe", L"_eac.exe", L"bootstrapper", L"updater", L"cefprocess"})
        helper = helper || contains(exe, word);
    // Steam also sells tools. These are not games.
    for (const wchar_t* folder : {L"\\wallpaper_engine\\", L"\\steamworks shared\\", L"\\steamvr\\", L"\\soundpad\\", L"\\blender\\", L"\\aseprite\\", L"\\obs studio\\",
                                  L"\\lossless scaling\\", L"\\krita\\", L"\\borderless gaming\\", L"\\displayfusion\\", L"\\rpg maker", L"\\godot engine\\", L"\\sharex\\", L"\\desktopmate\\"})
        helper = helper || contains(path, folder);

    if (!helper || always) {
        const InstalledGame* best = nullptr;                // the longest match, in case one folder is inside another
        for (auto& g : installed)
            if (path.rfind(lower(g.folder), 0) == 0 && (!best || g.folder.size() > best->folder.size())) best = &g;
        if (best) return {Verdict::Game, best->name};
        // Other stores keep games in recognizable folders, one per game.
        for (const wchar_t* store : {L"\\steamapps\\common\\", L"\\xboxgames\\", L"\\riot games\\", L"\\ea games\\", L"\\gog games\\", L"\\gog galaxy\\games\\", L"\\ubisoft game launcher\\games\\", L"\\battle.net games\\"})
            if (const auto at = path.find(store); at != std::wstring::npos) {
                const size_t from = at + wcslen(store), to = window.path.find(L'\\', from);
                if (to != std::wstring::npos) return {Verdict::Game, window.path.substr(from, to - from)};
            }
    }
    if (always) return {Verdict::Game, plainName()};
    if (helper) return {};

    // Fullscreen programs we know aren't games. Anything else that fills the screen is worth asking about.
    for (const wchar_t* app : {L"explorer.exe", L"chrome.exe", L"msedge.exe", L"firefox.exe", L"opera.exe", L"brave.exe", L"vivaldi.exe", L"vlc.exe", L"mpv.exe", L"mpc-hc64.exe",
                               L"applicationframehost.exe", L"powerpnt.exe", L"discord.exe", L"spotify.exe", L"code.exe", L"devenv.exe", L"obs64.exe", L"lockapp.exe", L"logonui.exe",
                               L"shellexperiencehost.exe", L"startmenuexperiencehost.exe", L"searchhost.exe", L"textinputhost.exe", L"windowsterminal.exe", L"claude.exe", L"steam.exe",
                               L"steamwebhelper.exe", L"epicgameslauncher.exe", L"robloxstudiobeta.exe", L"blender.exe", L"photoshop.exe", L"mstsc.exe", L"wallpaper32.exe", L"wallpaper64.exe",
                               L"snippingtool.exe", L"screenclippinghost.exe", L"gamebar.exe", L"nvidia overlay.exe", L"parsecd.exe", L"moonlight.exe", L"medal.exe", L"taskmgr.exe"})
        if (exe == app) return {};
    if (path.rfind(L"c:\\windows\\", 0) == 0) return {};
    return {Verdict::MaybeGame, plainName()};
}
