#pragma once
#include "replay_buffer.h"

// Writes a snapshot as a finished MP4. The file has a temporary name until it is complete, so a half-written clip
// never looks like a real one. Throws on failure.
void writeClip(const Snapshot& clip, const std::filesystem::path& path, const std::string& game);

// "D:\Clips\Roblox\Roblox 2026-12-13 21-04-33.mp4", made unique if that name is taken.
std::filesystem::path clipPath(const std::filesystem::path& root, const std::wstring& game);
std::wstring safeName(std::wstring name);
