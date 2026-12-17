#pragma once
#include "base.h"

#include <map>
#include <set>

struct ProcessInfo { DWORD parent = 0; std::wstring name; };
using ProcessMap = std::map<DWORD, ProcessInfo>;

ProcessMap listProcesses();
// The topmost ancestor with the same program name, so Discord's helpers all map to Discord.
DWORD rootProcess(DWORD pid, const ProcessMap& all);

// Recording a program also records everything it started, so overlapping choices would put a sound in the clip twice.
// `wanted` maps a program to its track, and lower track numbers win. `playing` is every process with sound open.
// A program that started a more important one (a browser that launched a game) is replaced by just its own sound processes.
std::map<DWORD, int> withoutOverlaps(std::map<DWORD, int> wanted, const std::set<DWORD>& playing, const ProcessMap& all);
bool isAncestor(DWORD ancestor, DWORD pid, const ProcessMap& all);
std::wstring processPath(DWORD pid);          // asks only for PROCESS_QUERY_LIMITED_INFORMATION
