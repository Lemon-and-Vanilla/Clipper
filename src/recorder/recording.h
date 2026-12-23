// A long recording, started and stopped by the owner. It writes the packets the replay buffer already gets straight to
// the disk, so it needs no second encoder. The file is complete after every second: a crash loses the last moment only.
#pragma once

#include "replay_buffer.h"

#include <atomic>
#include <condition_variable>
#include <optional>
#include <thread>

class LongRecording {
public:
    // Says, tab separated:
    //   recording path [elsewhere]                  a file was opened
    //   recorded path seconds reason [elsewhere]    a file was finished: stopped | closed | full | slow | quit | interrupted | error why,
    //                                               or "next" when it carries on in a new file
    //   record-failed why                           there is no file
    LongRecording(ReplayBuffer& buffer, std::wstring name, std::function<void(const std::string&)> say)
        : buffer(buffer), name(std::move(name)), say(std::move(say)) {}
    ~LongRecording() { finish("interrupted", false); }

    void start(const std::filesystem::path& folder);
    void stop(const char* reason, bool live = true);       // live: wait for what is still in the encoders, up to this moment
    void finish(const char* reason, bool live);            // stop, and return when the file is done. No new one can start after it.

    std::atomic<bool> fellBehind{false};                   // the drive stopped answering; the writer itself may be stuck, so ask here

    static inline uint64_t keepFree = 10ull << 30;         // stops when the drive has less than this left. Tests change it.
    static inline size_t mostQueued = 512u << 20;          // a drive this far behind won't catch up

private:
    struct File;
    void run(std::filesystem::path folder);
    void take(Fed fed);
    void end(const char* reason, bool live);
    void reset();                                          // with `mutex` held
    std::unique_ptr<File> open(const std::filesystem::path& folder, std::shared_ptr<const Formats> formats, double start);
    void close(std::unique_ptr<File>& file, const std::string& reason);

    ReplayBuffer& buffer;
    std::wstring name;
    std::function<void(const std::string&)> say;

    std::mutex control;                                    // start, stop and finish, which come from different threads
    std::thread thread;
    bool over = false;
    bool lastElsewhere = false;
    std::string last;                                      // the file finished last, for when the end comes between two files

    std::mutex mutex;                                      // everything below
    std::condition_variable wake;
    std::deque<Fed> queue;
    size_t queued = 0;
    bool slow = false, running = false;
    std::optional<std::filesystem::path> again;            // started again while the one before is still being finished
    std::string ending;                                    // why it should end; empty while it runs
    double endAt = 0, giveUp = 0;
};

// Gives a recording cut off by a crash or power cut its normal name. Leaves one alone that is still being written.
void rescueRecording(const std::filesystem::path& unfinished);
