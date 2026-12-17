#include "recorder_process.h"

RecorderProcess::RecorderProcess(int id, const std::wstring& arguments, Listener listener) : id(id) {
    SECURITY_ATTRIBUTES inherit{sizeof inherit, nullptr, TRUE};
    winrt::handle childIn, childOut;
    winrt::check_bool(CreatePipe(childIn.put(), input.put(), &inherit, 0));
    winrt::check_bool(CreatePipe(output.put(), childOut.put(), &inherit, 0));
    SetHandleInformation(input.get(), HANDLE_FLAG_INHERIT, 0);
    SetHandleInformation(output.get(), HANDLE_FLAG_INHERIT, 0);

    wchar_t self[MAX_PATH]{};
    GetModuleFileNameW(nullptr, self, MAX_PATH);
    const auto exe = std::filesystem::path(self).parent_path() / L"recorder.exe";
    std::wstring command = L"\"" + exe.wstring() + L"\" " + arguments;

    // Only these two handles are passed on, nothing else the tray app has open.
    HANDLE pass[] = {childIn.get(), childOut.get()};
    SIZE_T size = 0;
    InitializeProcThreadAttributeList(nullptr, 1, 0, &size);
    std::vector<char> memory(size);
    auto* list = reinterpret_cast<LPPROC_THREAD_ATTRIBUTE_LIST>(memory.data());
    winrt::check_bool(InitializeProcThreadAttributeList(list, 1, 0, &size));
    winrt::check_bool(UpdateProcThreadAttribute(list, 0, PROC_THREAD_ATTRIBUTE_HANDLE_LIST, pass, sizeof pass, nullptr, nullptr));
    STARTUPINFOEXW start{};
    start.StartupInfo.cb = sizeof start;
    start.StartupInfo.dwFlags = STARTF_USESTDHANDLES;
    start.StartupInfo.hStdInput = childIn.get();
    start.StartupInfo.hStdOutput = childOut.get();
    start.lpAttributeList = list;
    PROCESS_INFORMATION info{};
    const BOOL started = CreateProcessW(exe.c_str(), command.data(), nullptr, nullptr, TRUE,
                                        CREATE_NO_WINDOW | CREATE_SUSPENDED | EXTENDED_STARTUPINFO_PRESENT, nullptr, nullptr, &start.StartupInfo, &info);
    DeleteProcThreadAttributeList(list);
    winrt::check_bool(started);
    process.attach(info.hProcess);
    winrt::handle mainThread{info.hThread};

    // If the tray app dies, Windows ends the recorder too, so one can never be left running unseen.
    job.attach(CreateJobObjectW(nullptr, nullptr));
    JOBOBJECT_EXTENDED_LIMIT_INFORMATION limit{};
    limit.BasicLimitInformation.LimitFlags = JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE;
    SetInformationJobObject(job.get(), JobObjectExtendedLimitInformation, &limit, sizeof limit);
    AssignProcessToJobObject(job.get(), process.get());
    ResumeThread(mainThread.get());

    reader = std::thread([this, listener = std::move(listener)] {
        std::string text;
        char chunk[4096];
        DWORD got = 0;
        while (ReadFile(output.get(), chunk, sizeof chunk, &got, nullptr) && got) {
            text.append(chunk, got);
            for (size_t end; (end = text.find('\n')) != std::string::npos; text.erase(0, end + 1)) {
                std::string line = text.substr(0, end);
                while (!line.empty() && line.back() == '\r') line.pop_back();
                listener(this->id, std::move(line), false, 0);
            }
        }
        DWORD code = 0;
        WaitForSingleObject(process.get(), 5000);
        GetExitCodeProcess(process.get(), &code);
        listener(this->id, {}, true, code);
    });
}

RecorderProcess::~RecorderProcess() {
    send("quit");
    input.close();
    if (WaitForSingleObject(process.get(), 15000) != WAIT_OBJECT_0) kill();
    if (reader.joinable()) reader.join();
}

bool RecorderProcess::send(const std::string& line) {
    const std::string text = line + "\n";
    DWORD wrote = 0;
    return input && WriteFile(input.get(), text.data(), DWORD(text.size()), &wrote, nullptr) && wrote == text.size();
}

void RecorderProcess::kill() { TerminateProcess(process.get(), 99); }
