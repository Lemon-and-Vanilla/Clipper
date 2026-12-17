#include "process.h"

#include <tlhelp32.h>

#include <algorithm>

ProcessMap listProcesses() {
    ProcessMap out;
    winrt::file_handle snap{CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0)};
    if (!snap) return out;
    PROCESSENTRY32W e{};
    e.dwSize = sizeof e;
    for (BOOL ok = Process32FirstW(snap.get(), &e); ok; ok = Process32NextW(snap.get(), &e))
        out[e.th32ProcessID] = {e.th32ParentProcessID, e.szExeFile};
    return out;
}

DWORD rootProcess(DWORD pid, const ProcessMap& all) {
    for (int guard = 0; guard < 16; ++guard) {
        auto self = all.find(pid);
        if (self == all.end()) return pid;
        auto parent = all.find(self->second.parent);
        if (parent == all.end() || parent->first == pid ||
            _wcsicmp(parent->second.name.c_str(), self->second.name.c_str()) != 0) return pid;
        pid = parent->first;
    }
    return pid;
}

bool isAncestor(DWORD ancestor, DWORD pid, const ProcessMap& all) {
    for (int guard = 0; guard < 32; ++guard) {
        auto self = all.find(pid);
        if (self == all.end() || self->second.parent == 0 || self->second.parent == pid) return false;
        pid = self->second.parent;
        if (pid == ancestor) return true;
    }
    return false;
}

std::wstring processPath(DWORD pid) {
    winrt::handle process{OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid)};
    std::wstring path(1024, 0);
    DWORD length = DWORD(path.size());
    if (!process || !QueryFullProcessImageNameW(process.get(), 0, path.data(), &length)) return {};
    path.resize(length);
    return path;
}

std::map<DWORD, int> withoutOverlaps(std::map<DWORD, int> wanted, const std::set<DWORD>& playing, const ProcessMap& all) {
    const auto before = wanted;
    auto startedMoreImportant = [&](DWORD pid, int track) {
        return std::any_of(before.begin(), before.end(), [&](auto& other) { return other.second < track && isAncestor(pid, other.first, all); });
    };
    for (auto& [pid, track] : before) {
        if (!startedMoreImportant(pid, track)) continue;
        wanted.erase(pid);
        for (DWORD p : playing)
            if (p != pid && rootProcess(p, all) == pid && !startedMoreImportant(p, track)) wanted.emplace(p, track);
    }
    // Whatever is still inside another chosen program is already recorded with it.
    const auto chosen = wanted;
    for (auto& [pid, track] : chosen)
        if (std::any_of(chosen.begin(), chosen.end(), [&, p = pid](auto& other) { return isAncestor(other.first, p, all); })) wanted.erase(pid);
    return wanted;
}
