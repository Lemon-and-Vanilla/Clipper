// Shared by every program: Windows setup, one clock, text conversion, logging, FFmpeg error checks.
#pragma once

#include <windows.h>
#include <unknwn.h>
#include <winrt/base.h>

#include <cstdint>
#include <cstdio>
#include <filesystem>
#include <stdexcept>
#include <string>

#define APP_NAME L"Clipper"   // working title; see "Still to decide" in DESIGN.md

using winrt::check_hresult;
using winrt::com_ptr;

// Milliseconds on the one clock that video, audio and hotkeys all share (QueryPerformanceCounter).
inline double nowMs() {
    static const double freq = [] { LARGE_INTEGER f; QueryPerformanceFrequency(&f); return double(f.QuadPart); }();
    LARGE_INTEGER n;
    QueryPerformanceCounter(&n);
    return double(n.QuadPart) * 1000.0 / freq;
}

inline std::string utf8(std::wstring_view w) { return winrt::to_string(w); }
inline std::wstring wide(std::string_view s) { return std::wstring(winrt::to_hstring(s)); }

std::filesystem::path dataFolder();            // settings and logs
void logOpen(const wchar_t* fileName);          // also keeps the previous run's log as *.old
void logLine(const char* format, ...);
