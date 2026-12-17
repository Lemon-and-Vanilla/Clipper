#include "base.h"

#include <fcntl.h>
#include <io.h>
#include <cstdarg>
#include <mutex>

#include <shlobj.h>

static FILE* g_log = nullptr;
static std::mutex g_logLock;

std::filesystem::path dataFolder() {
    // A "portable" file next to the program keeps everything in that folder. Used for development builds.
    static const std::filesystem::path folder = [] {
        wchar_t exe[MAX_PATH]{};
        GetModuleFileNameW(nullptr, exe, MAX_PATH);
        auto here = std::filesystem::path(exe).parent_path();
        if (std::filesystem::exists(here / L"portable")) return here;
        wchar_t* local = nullptr;
        std::filesystem::path result = here;
        if (SUCCEEDED(SHGetKnownFolderPath(FOLDERID_LocalAppData, 0, nullptr, &local))) result = std::filesystem::path(local) / APP_NAME;
        CoTaskMemFree(local);
        std::error_code ignored;
        std::filesystem::create_directories(result, ignored);
        return result;
    }();
    return folder;
}

void logOpen(const wchar_t* fileName) {
    const auto path = dataFolder() / fileName;
    auto old = path;
    old += L".old";
    std::error_code ignored;
    std::filesystem::rename(path, old, ignored);
    // Sharing "delete" lets the next recorder move this file aside while this one is still finishing.
    const HANDLE file = CreateFileW(path.c_str(), GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_DELETE, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (file == INVALID_HANDLE_VALUE) return;
    const int number = _open_osfhandle(intptr_t(file), _O_TEXT);
    if (number >= 0) g_log = _fdopen(number, "w");
}

void logLine(const char* format, ...) {
    std::lock_guard lock(g_logLock);
    if (!g_log) return;
    SYSTEMTIME t;
    GetLocalTime(&t);
    fprintf(g_log, "%02d:%02d:%02d.%03d  ", t.wHour, t.wMinute, t.wSecond, t.wMilliseconds);
    va_list args;
    va_start(args, format);
    vfprintf(g_log, format, args);
    va_end(args);
    fputc('\n', g_log);
    fflush(g_log);
}
