// Settings are a plain text file (settings.ini) that can be read and fixed by hand.
#pragma once

#include "base.h"

#include <map>
#include <vector>

struct Settings {
    int clipSeconds = 30;                       // 10 to 120
    std::wstring clipsFolder;                   // default: see defaultClips()
    std::wstring hotkey = L"Alt+F8";
    std::wstring mic;                           // device name; empty = Windows default
    std::wstring micFallback;                   // used if the first one disappears (Sonar closing, for example)
    bool autoStart = true, sound = true, popup = true;
    int discordLimitMb = 20;                    // 20 free, 50 Nitro Basic, 1000 Nitro (used by the library)
    double volumeGame = 1, volumeMic = 1, volumeVoice = 1, volumeOther = 1;   // balance of the full mix only
    std::vector<std::wstring> voiceApps{L"Discord.exe", L"DiscordPTB.exe", L"DiscordCanary.exe", L"TeamSpeak.exe",
                                        L"ts3client_win64.exe", L"Mumble.exe"};
    // Audio mixers that replay other apps' sound or the mic. Recording them would double it.
    std::vector<std::wstring> ignoreApps{L"SteelSeriesSonar.exe", L"audiodg.exe", L"VoicemodDesktop.exe", L"Voicemod.exe",
                                         L"NVIDIA Broadcast.exe", L"voicemeeter.exe", L"voicemeeterpro.exe", L"voicemeeter8x64.exe"};
    std::vector<std::wstring> alwaysGames, neverGames;
    bool discordReady = false;                  // a Discord channel is set up (its link is in discord.key, which only the library reads)
    std::wstring sendHotkey = L"Alt+D";         // sends the clip that was just saved
    std::wstring recordHotkey = L"Alt+F7";      // starts and stops a long recording
    std::map<std::string, std::wstring> others;  // settings only the library knows, kept as they are

    bool load();                                // false: the file is there but can't be read now (locked); nothing was changed
    bool save() const;
    // Changes one thing in the file as it is now, not as this copy last saw it, so a setting the library saved
    // a moment ago isn't written over. The change is also applied here, so it shows at once.
    template <class Change> void edit(Change change) { Settings fresh; if (!fresh.load()) fresh = *this; change(fresh); fresh.save(); change(*this); }
    static std::filesystem::path path();
    static inline std::filesystem::path testPath;   // tests point this at a file of their own
};

// D:\Clips if D: is a fixed drive of 100 GB or more, otherwise Videos\Clips: a small D: is usually a recovery partition.
// ClipsFolder in src/library/Store.cs has the same rule.
std::wstring defaultClips(uint64_t sizeOfD);

bool listHas(const std::vector<std::wstring>& list, const std::wstring& name);   // ignores upper/lower case
