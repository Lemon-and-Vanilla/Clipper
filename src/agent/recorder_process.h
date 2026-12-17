// Starts the recorder program and talks to it through pipes.
#pragma once

#include "../common/base.h"

#include <functional>
#include <vector>
#include <thread>

class RecorderProcess {
public:
    // Called on a background thread: one call per line, then one with `ended` set.
    using Listener = std::function<void(int id, std::string line, bool ended, DWORD code)>;

    RecorderProcess(int id, const std::wstring& arguments, Listener listener);
    ~RecorderProcess();                       // asks it to finish pending saves and quit, and ends it if it won't
    bool send(const std::string& line);
    void kill();
    const int id;

private:
    winrt::handle process, job, input, output;
    std::thread reader;
};
