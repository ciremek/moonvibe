#pragma once

#include <condition_variable>
#include <mutex>
#include <thread>

// Pauses the Mac's cloud backup while alive, since its uploads compete with the
// stream for the connection. Backblaze for now: its bzcli tool (version 10 and
// later), else the older bztransmit.
//
// Only a pause made here gets resumed: a backup paused by hand stays paused. The
// pause is recorded in the settings until the backup resumes, so a stream that
// ended in a crash or a force quit is repaired at the next launch
// (recoverAfterCrash()).
//
// Nothing here may hold a stream up: the pause runs on a thread of its own, each
// command has a timeout, and failures are only logged.
class BackupPauser
{
public:
    explicit BackupPauser(bool enabled);
    ~BackupPauser();

    // True if a backup that can be paused is installed
    static bool isAvailable();

    // At launch: resumes a backup that a stream left paused. Doesn't block.
    static void recoverAfterCrash();

private:
    void run();

    std::thread m_Thread;
    std::mutex m_Mutex;
    std::condition_variable m_Cond;
    bool m_Stopping;
    bool m_Paused;
};
