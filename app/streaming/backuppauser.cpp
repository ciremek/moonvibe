#include "backuppauser.h"

#include <QSettings>
#include <QtGlobal>

#include "SDL_compat.h"

#ifdef Q_OS_DARWIN
#include <fcntl.h>
#include <signal.h>
#include <spawn.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>

extern char** environ;

#define BZCLI_PATH "/Applications/Backblaze.app/Contents/MacOS/bzcli"
#define BZTRANSMIT_PATH "/Library/Backblaze.bzpkg/bztransmit"
// Exists while Backblaze is paused, whoever paused it
#define BZ_PAUSE_INFO_PATH "/Library/Backblaze.bzpkg/bzdata/pauseinfo.xml"

#define SER_PAUSEDBYMOONVIBE "backblazepausedbymoonvibe"

// Backblaze ends any pause after 2 hours, bzcli's included: renewed for longer streams
#define PAUSE_RENEWAL_INTERVAL std::chrono::minutes(60)
// The commands answer in about 10 ms
#define COMMAND_TIMEOUT_MS 5000

// The pause or resume command, or nullptr without Backblaze
static const char* const* backblazeCommand(bool pause)
{
    static const char* const bzcliPause[] = { BZCLI_PATH, "action", "--pause-backup", nullptr };
    static const char* const bzcliResume[] = { BZCLI_PATH, "action", "--backup-now", nullptr };
    static const char* const bztransmitPause[] = { BZTRANSMIT_PATH, "-pausebackup", nullptr };
    static const char* const bztransmitResume[] = { BZTRANSMIT_PATH, "-completesync", nullptr };

    if (access(BZCLI_PATH, X_OK) == 0) {
        return pause ? bzcliPause : bzcliResume;
    }
    if (access(BZTRANSMIT_PATH, X_OK) == 0) {
        return pause ? bztransmitPause : bztransmitResume;
    }
    return nullptr;
}

// Runs a command with its output discarded. False if it fails, or if it outlasts the
// timeout, in which case it's killed.
static bool runCommand(const char* const argv[])
{
    if (argv == nullptr) {
        return false;
    }

    posix_spawn_file_actions_t actions;
    posix_spawn_file_actions_init(&actions);
    posix_spawn_file_actions_addopen(&actions, STDIN_FILENO, "/dev/null", O_RDONLY, 0);
    posix_spawn_file_actions_addopen(&actions, STDOUT_FILENO, "/dev/null", O_WRONLY, 0);
    posix_spawn_file_actions_addopen(&actions, STDERR_FILENO, "/dev/null", O_WRONLY, 0);

    pid_t pid;
    int err = posix_spawn(&pid, argv[0], &actions, nullptr, const_cast<char* const*>(argv), environ);
    posix_spawn_file_actions_destroy(&actions);
    if (err != 0) {
        return false;
    }

    for (int waitedMs = 0;; waitedMs += 20) {
        int status;
        pid_t done = waitpid(pid, &status, WNOHANG);
        if (done == pid) {
            return WIFEXITED(status) && WEXITSTATUS(status) == 0;
        }
        if (done < 0) {
            return false;
        }
        if (waitedMs >= COMMAND_TIMEOUT_MS) {
            kill(pid, SIGKILL);
            waitpid(pid, &status, 0);
            return false;
        }
        usleep(20 * 1000);
    }
}

static bool isBackupPaused()
{
    struct stat info;
    return stat(BZ_PAUSE_INFO_PATH, &info) == 0;
}

// QSettings objects can be used from any thread, one per thread
static void setPausedByMoonvibe(bool paused)
{
    QSettings settings;
    if (paused) {
        settings.setValue(SER_PAUSEDBYMOONVIBE, true);
    }
    else {
        settings.remove(SER_PAUSEDBYMOONVIBE);
    }
    settings.sync();
}

static void resumeBackup()
{
    if (runCommand(backblazeCommand(false))) {
        setPausedByMoonvibe(false);
        SDL_LogInfo(SDL_LOG_CATEGORY_APPLICATION, "Backblaze backup resumed");
    }
    else {
        // The flag stays: the next launch tries again
        SDL_LogWarn(SDL_LOG_CATEGORY_APPLICATION, "Backblaze backup couldn't be resumed");
    }
}
#endif

BackupPauser::BackupPauser(bool enabled)
    : m_Stopping(false),
      m_Paused(false)
{
#ifdef Q_OS_DARWIN
    if (enabled && isAvailable()) {
        m_Thread = std::thread(&BackupPauser::run, this);
    }
#else
    Q_UNUSED(enabled);
#endif
}

BackupPauser::~BackupPauser()
{
    if (!m_Thread.joinable()) {
        return;
    }

    {
        std::lock_guard<std::mutex> lock(m_Mutex);
        m_Stopping = true;
    }
    m_Cond.notify_all();
    m_Thread.join();

#ifdef Q_OS_DARWIN
    if (m_Paused) {
        resumeBackup();
    }
#endif
}

void BackupPauser::run()
{
#ifdef Q_OS_DARWIN
    // Paused by hand: not ours to resume
    if (isBackupPaused()) {
        SDL_LogInfo(SDL_LOG_CATEGORY_APPLICATION, "Backblaze backup already paused: left as it is");
        return;
    }

    std::unique_lock<std::mutex> lock(m_Mutex);
    if (m_Stopping) {
        return;
    }

    // Recorded first, so a crash right after the pause still gets it resumed
    setPausedByMoonvibe(true);
    if (!runCommand(backblazeCommand(true))) {
        setPausedByMoonvibe(false);
        SDL_LogWarn(SDL_LOG_CATEGORY_APPLICATION, "Backblaze backup couldn't be paused");
        return;
    }
    m_Paused = true;
    SDL_LogInfo(SDL_LOG_CATEGORY_APPLICATION, "Backblaze backup paused for streaming");

    while (!m_Cond.wait_for(lock, PAUSE_RENEWAL_INTERVAL, [this] { return m_Stopping; })) {
        if (!runCommand(backblazeCommand(true))) {
            SDL_LogWarn(SDL_LOG_CATEGORY_APPLICATION, "Backblaze pause couldn't be renewed");
        }
    }
#endif
}

bool BackupPauser::isAvailable()
{
#ifdef Q_OS_DARWIN
    return backblazeCommand(true) != nullptr;
#else
    return false;
#endif
}

void BackupPauser::recoverAfterCrash()
{
#ifdef Q_OS_DARWIN
    if (!QSettings().value(SER_PAUSEDBYMOONVIBE, false).toBool()) {
        return;
    }

    std::thread([] {
        SDL_LogInfo(SDL_LOG_CATEGORY_APPLICATION, "Resuming the Backblaze backup a stream left paused");
        resumeBackup();
    }).detach();
#endif
}
