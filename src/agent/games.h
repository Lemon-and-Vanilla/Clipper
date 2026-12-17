// Works out whether a window belongs to a game, and what to call it.
#pragma once

#include "../common/settings.h"

struct InstalledGame { std::wstring folder, name; };       // folder ends with a backslash

struct WindowInfo {
    std::wstring path, title, className;                   // path = full path of the program
    std::wstring exe() const { const auto at = path.find_last_of(L'\\'); return at == std::wstring::npos ? path : path.substr(at + 1); }
};

enum class Verdict { NotGame, Game, MaybeGame };
struct Identity { Verdict verdict = Verdict::NotGame; std::wstring name; };

std::vector<InstalledGame> findInstalledGames();           // reads Steam's and Epic's own lists
Identity identify(const WindowInfo& window, const std::vector<InstalledGame>& installed, const Settings& settings);
