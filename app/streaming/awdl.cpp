#include "awdl.h"

#include <QtGlobal>

#include "SDL_compat.h"

#ifdef Q_OS_DARWIN
#include <CoreGraphics/CoreGraphics.h>
#include <deque>
#include <fcntl.h>
#include <ifaddrs.h>
#include <pwd.h>
#include <net/if.h>
#include <spawn.h>
#include <string.h>
#include <sys/wait.h>
#include <unistd.h>

#include <QProcess>
#include <QRegularExpression>
#include <QStringList>

extern char** environ;

#define AWDL_INTERFACE "awdl0"
#define IFCONFIG_PATH "/sbin/ifconfig"
#define SUDO_PATH "/usr/bin/sudo"
// Shared with the standalone AWDL Toggle app, so either one can install it
#define SUDOERS_PATH "/etc/sudoers.d/awdl"

// Vendor ('aapl') of the virtual displays macOS creates for the Vision Pro's Mac
// Virtual Display, Sidecar and AirPlay, which all stream over AWDL. Real displays,
// the built-in one included, report Apple's EDID vendor (0x610) instead.
#define WIRELESS_DISPLAY_VENDOR 0x6161706c

// macOS bringing AWDL back this many times within the window means a feature in
// use needs it: AirDrop's background browsing does so a few times an hour at most
#define AWDL_RETURNS_BEFORE_GIVING_UP 3
#define AWDL_RETURNS_WINDOW std::chrono::seconds(30)

static int runCommand(const char* const argv[])
{
    pid_t pid;
    posix_spawn_file_actions_t actions;
    posix_spawn_file_actions_init(&actions);
    posix_spawn_file_actions_addopen(&actions, STDIN_FILENO, "/dev/null", O_RDONLY, 0);
    posix_spawn_file_actions_addopen(&actions, STDOUT_FILENO, "/dev/null", O_WRONLY, 0);
    posix_spawn_file_actions_addopen(&actions, STDERR_FILENO, "/dev/null", O_WRONLY, 0);

    int err = posix_spawn(&pid, argv[0], &actions, nullptr, const_cast<char* const*>(argv), environ);
    posix_spawn_file_actions_destroy(&actions);
    if (err != 0) {
        return -1;
    }

    int status;
    if (waitpid(pid, &status, 0) < 0 || !WIFEXITED(status)) {
        return -1;
    }

    return WEXITSTATUS(status);
}
#endif

AwdlBlocker::AwdlBlocker(bool enabled)
    : m_Stopping(false),
      m_WasUp(false),
      m_KillCount(0)
{
#ifdef Q_OS_DARWIN
    if (!enabled) {
        return;
    }

    // Taking AWDL down would cut the display off
    if (isWirelessDisplayConnected()) {
        SDL_LogInfo(SDL_LOG_CATEGORY_APPLICATION,
                    "AWDL left on: a wireless display (Vision Pro, Sidecar, AirPlay) uses it");
        return;
    }

    if (!isControlReady()) {
        SDL_LogWarn(SDL_LOG_CATEGORY_APPLICATION,
                    "AWDL control is not set up; leaving AWDL untouched");
        return;
    }

    m_WasUp = isInterfaceUp();
    if (m_WasUp) {
        setInterfaceUp(false);
    }

    SDL_LogInfo(SDL_LOG_CATEGORY_APPLICATION, "AWDL disabled for streaming");
    m_Watchdog = std::thread(&AwdlBlocker::watchdogLoop, this);
#else
    Q_UNUSED(enabled);
#endif
}

AwdlBlocker::~AwdlBlocker()
{
    if (!m_Watchdog.joinable()) {
        return;
    }

    {
        std::lock_guard<std::mutex> lock(m_Mutex);
        m_Stopping = true;
    }
    m_Cond.notify_all();
    m_Watchdog.join();

    // Only hand AWDL back if it was up before the stream started
    if (m_WasUp) {
        setInterfaceUp(true);
    }

    SDL_LogInfo(SDL_LOG_CATEGORY_APPLICATION,
                "AWDL restored (watchdog took it down %d times during the stream)",
                m_KillCount.load());
}

void AwdlBlocker::watchdogLoop()
{
#ifdef Q_OS_DARWIN
    std::deque<std::chrono::steady_clock::time_point> returns;
    std::unique_lock<std::mutex> lock(m_Mutex);
    while (!m_Cond.wait_for(lock, std::chrono::seconds(1), [this] { return m_Stopping; })) {
        if (!isInterfaceUp()) {
            continue;
        }

        // Something needs AWDL now: stop fighting macOS for the rest of the stream.
        // A Vision Pro connecting shows up as returns before its display exists.
        auto now = std::chrono::steady_clock::now();
        while (!returns.empty() && now - returns.front() > AWDL_RETURNS_WINDOW) {
            returns.pop_front();
        }
        if (isWirelessDisplayConnected()) {
            SDL_LogInfo(SDL_LOG_CATEGORY_APPLICATION,
                        "AWDL left on from now: a wireless display (Vision Pro, Sidecar, AirPlay) uses it");
            return;
        }
        if (returns.size() >= AWDL_RETURNS_BEFORE_GIVING_UP) {
            SDL_LogInfo(SDL_LOG_CATEGORY_APPLICATION,
                        "AWDL left on from now: macOS keeps bringing it back for a feature in use");
            return;
        }

        if (setInterfaceUp(false)) {
            m_KillCount++;
            returns.push_back(now);
        }
    }
#endif
}

bool AwdlBlocker::isWirelessDisplayConnected()
{
#ifdef Q_OS_DARWIN
    CGDirectDisplayID displays[16];
    uint32_t count = 0;
    if (CGGetOnlineDisplayList(16, displays, &count) != kCGErrorSuccess) {
        return false;
    }
    for (uint32_t i = 0; i < count; i++) {
        if (CGDisplayVendorNumber(displays[i]) == WIRELESS_DISPLAY_VENDOR) {
            return true;
        }
    }
    return false;
#else
    return false;
#endif
}

bool AwdlBlocker::isInterfaceUp()
{
#ifdef Q_OS_DARWIN
    struct ifaddrs* head;
    if (getifaddrs(&head) != 0) {
        return false;
    }

    bool up = false;
    for (struct ifaddrs* entry = head; entry != nullptr; entry = entry->ifa_next) {
        if (strcmp(entry->ifa_name, AWDL_INTERFACE) == 0) {
            up = (entry->ifa_flags & IFF_UP) != 0;
            break;
        }
    }

    freeifaddrs(head);
    return up;
#else
    return false;
#endif
}

bool AwdlBlocker::setInterfaceUp(bool up)
{
#ifdef Q_OS_DARWIN
    const char* const argv[] = { SUDO_PATH, "-n", IFCONFIG_PATH, AWDL_INTERFACE, up ? "up" : "down", nullptr };
    return runCommand(argv) == 0;
#else
    Q_UNUSED(up);
    return false;
#endif
}

bool AwdlBlocker::isControlReady()
{
#ifdef Q_OS_DARWIN
    // sudo -l only says a command is permitted, not that it runs without a password,
    // so re-apply the current state (a no-op) non-interactively instead.
    const char* const argv[] = { SUDO_PATH, "-n", "-k", IFCONFIG_PATH, AWDL_INTERFACE,
                                 isInterfaceUp() ? "up" : "down", nullptr };
    return runCommand(argv) == 0;
#else
    return false;
#endif
}

#ifdef Q_OS_DARWIN
// Arguments for osascript that install the sudoers rule through the standard macOS
// admin prompt, or an empty list if the rule can't be built safely for this user.
static QStringList sudoersInstallArguments()
{
    struct passwd* pw = getpwuid(getuid());
    if (pw == nullptr) {
        return {};
    }

    // The name goes into a sudoers rule and a quoted shell string: macOS short names
    // only use these characters, so anything else is refused rather than escaped
    QString user = QString::fromLocal8Bit(pw->pw_name);
    static const QRegularExpression safeName("^[A-Za-z0-9._-]+$");
    if (!safeName.match(user).hasMatch()) {
        SDL_LogWarn(SDL_LOG_CATEGORY_APPLICATION, "Refusing to build an AWDL sudoers rule for this user name");
        return {};
    }

    QString rule = user + " ALL=(root) NOPASSWD: " IFCONFIG_PATH " " AWDL_INTERFACE " up, "
                   IFCONFIG_PATH " " AWDL_INTERFACE " down";

    // Runs as root. mktemp creates the file exclusively, owned by root and private
    // (umask 077), so no other process can swap its content between the visudo
    // check and the install, as it could with a predictable path in /tmp.
    QString script = "umask 077; "
                     "t=$(/usr/bin/mktemp /private/tmp/moonvibe.sudoers.XXXXXX) || exit 1; "
                     "printf '%s\\n' '" + rule + "' > \"$t\" && "
                     "/usr/sbin/visudo -cf \"$t\" && "
                     "/usr/bin/install -m 0440 -o root -g wheel \"$t\" " SUDOERS_PATH "; "
                     "rc=$?; /bin/rm -f \"$t\"; exit $rc";

    QString escaped = script;
    escaped.replace("\\", "\\\\").replace("\"", "\\\"");
    return { "-e", "do shell script \"" + escaped + "\" with administrator privileges" };
}
#endif

bool AwdlBlocker::installSudoersRule()
{
#ifdef Q_OS_DARWIN
    QStringList arguments = sudoersInstallArguments();
    if (arguments.isEmpty()) {
        return false;
    }

    QProcess::execute("/usr/bin/osascript", arguments);
    return isControlReady();
#else
    return false;
#endif
}

void AwdlBlocker::installSudoersRuleAsync(QObject* context, std::function<void(bool)> done)
{
#ifdef Q_OS_DARWIN
    QStringList arguments = sudoersInstallArguments();
    if (arguments.isEmpty()) {
        done(false);
        return;
    }

    // The admin prompt can stay up for a while: don't block the UI meanwhile
    auto process = new QProcess(context);
    QObject::connect(process, &QProcess::finished, context, [process, done] {
        process->deleteLater();
        done(isControlReady());
    });
    QObject::connect(process, &QProcess::errorOccurred, context, [process, done](QProcess::ProcessError error) {
        if (error == QProcess::FailedToStart) {
            process->deleteLater();
            done(false);
        }
    });
    process->start("/usr/bin/osascript", arguments);
#else
    Q_UNUSED(context);
    done(false);
#endif
}
