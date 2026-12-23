#pragma once
#include "replay_buffer.h"

// Writes a snapshot as a finished MP4. The file has a temporary name until it is complete, so a half-written clip
// never looks like a real one. Throws on failure.
void writeClip(const Snapshot& clip, const std::filesystem::path& path, const std::string& game);

// "D:\Clips\Roblox\Roblox 2026-12-13 21-04-33.mp4", made unique if that name is taken. `kind` goes after the game.
std::filesystem::path clipPath(const std::filesystem::path& root, const std::wstring& game, const wchar_t* kind = L"");
std::wstring safeName(std::wstring name);
std::filesystem::path fallbackClips();         // Videos\Clips, for when the chosen folder can't be used; empty if there is none

// Shared with long recordings.
AVStream* addStream(AVFormatContext* mux, int stream, const StreamFormat& format);
void stampPacket(AVPacket* packet, const Stored& stored, double start, AVRational timeBase, const AVStream* to);   // refers to the stored data
void settle(const std::filesystem::path& unfinished, const std::filesystem::path& path);    // onto the disk, then its final name
