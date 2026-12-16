// =============================================================================
// IdeLauncher.cpp - Cross-platform IDE detection and detached process launcher
// =============================================================================

#include "core/IdeLauncher.hpp"

#include <algorithm>
#include <cctype>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <set>
#include <string>
#include <vector>

#ifdef _WIN32
  #ifndef WIN32_LEAN_AND_MEAN
    #define WIN32_LEAN_AND_MEAN
  #endif
  #include <windows.h>
#else
  #include <cerrno>
  #include <cstring>
  #include <fcntl.h>
  #include <sys/wait.h>
  #include <unistd.h>
#endif

namespace circus {

namespace {

// Splits an environment variable (such as PATH) on the platform separator.
std::vector<std::string> splitPathList(const std::string& raw, char delimiter) {
    std::vector<std::string> parts;
    size_t start = 0;
    while (start <= raw.size()) {
        size_t end = raw.find(delimiter, start);
        if (end == std::string::npos) {
            parts.push_back(raw.substr(start));
            break;
        }
        parts.push_back(raw.substr(start, end - start));
        start = end + 1;
    }
    return parts;
}

// Returns true if `path` exists as a regular file and is executable by the user.
bool isExecutableFile(const std::filesystem::path& path) {
    namespace fs = std::filesystem;
    std::error_code ec;
    if (!fs::is_regular_file(path, ec)) {
        return false;
    }
#ifdef _WIN32
    return true;
#else
    return ::access(path.c_str(), X_OK) == 0;
#endif
}

// Searches the PATH environment variable for `binaryName` and returns its full
// resolved path if found, or an empty string otherwise.
std::string findExecutableInPath(const std::string& binaryName) {
    namespace fs = std::filesystem;

    const char* pathEnv = std::getenv("PATH");
    if (!pathEnv || *pathEnv == '\0') {
        return "";
    }

#ifdef _WIN32
    constexpr char kPathSep = ';';
    // Check common Windows executable extensions (honoring PATHEXT if set).
    std::vector<std::string> extensions;
    const char* pathExtEnv = std::getenv("PATHEXT");
    if (pathExtEnv && *pathExtEnv != '\0') {
        extensions = splitPathList(pathExtEnv, ';');
    } else {
        extensions = {".exe", ".cmd", ".bat", ".com"};
    }
    extensions.insert(extensions.begin(), "");
#else
    constexpr char kPathSep = ':';
    const std::vector<std::string> extensions = {""};
#endif

    const auto dirs = splitPathList(pathEnv, kPathSep);
    for (const auto& dir : dirs) {
        if (dir.empty()) {
            continue;
        }
        for (const auto& ext : extensions) {
            fs::path candidate = fs::path(dir) / (binaryName + ext);
            if (isExecutableFile(candidate)) {
                return candidate.string();
            }
        }
    }
    return "";
}

// Returns the platform's default opener executable name for the "system" entry.
std::string systemDefaultExecutable() {
#ifdef _WIN32
    return "cmd";
#elif defined(__APPLE__)
    return "open";
#else
    return "xdg-open";
#endif
}

#ifdef __linux__
// The display a process draws on, given the two variables that name it:
// DISPLAY (X11) when set, else WAYLAND_DISPLAY.
std::string displayFromVariables(const std::string& x11, const std::string& wayland) {
    return displayWithoutScreen(!x11.empty() ? x11 : wayland);
}

// The same, read from the text of /proc/<pid>/environ: NAME=value entries,
// each ended by a NUL character.
std::string displayFromEnvironment(const std::string& environment) {
    std::string x11;
    std::string wayland;
    size_t start = 0;
    while (start < environment.size()) {
        size_t end = environment.find('\0', start);
        if (end == std::string::npos) {
            end = environment.size();
        }
        const std::string entry = environment.substr(start, end - start);
        if (entry.rfind("DISPLAY=", 0) == 0) {
            x11 = entry.substr(8);
        } else if (entry.rfind("WAYLAND_DISPLAY=", 0) == 0) {
            wayland = entry.substr(16);
        }
        start = end + 1;
    }
    return displayFromVariables(x11, wayland);
}

// Reads a whole (small) file; "" when it cannot be read. /proc files of other
// users' processes are unreadable, which conveniently skips them.
std::string readWholeFile(const std::filesystem::path& path) {
    std::ifstream in(path, std::ios::binary);
    return std::string(std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>());
}

// The displays used by every running process named `processName`, sorted.
std::set<std::string> displaysOfProcessesNamed(const std::string& processName) {
    namespace fs = std::filesystem;
    std::set<std::string> displays;
    std::error_code ec;
    for (fs::directory_iterator it("/proc", ec), end; !ec && it != end; it.increment(ec)) {
        // Each running process has a directory /proc/<pid>.
        const std::string pid = it->path().filename().string();
        if (pid.empty() || !std::all_of(pid.begin(), pid.end(), [](unsigned char c) { return std::isdigit(c); })) {
            continue;
        }
        // /proc/<pid>/comm holds the program name and a newline.
        std::string name = readWholeFile(it->path() / "comm");
        if (!name.empty() && name.back() == '\n') {
            name.pop_back();
        }
        if (name != processName) {
            continue;
        }
        // Chromium-based editors blank the environment of most of their
        // processes; the helper processes they start keep it, and one
        // readable process is enough.
        const std::string display = displayFromEnvironment(readWholeFile(it->path() / "environ"));
        if (!display.empty()) {
            displays.insert(display);
        }
    }
    return displays;
}
#endif

#ifdef _WIN32
// Quotes a single argv element according to Windows CommandLineToArgvW rules so
// spaces and quotes cannot inject unintended arguments.
std::string quoteWindowsArg(const std::string& arg) {
    if (!arg.empty() && arg.find_first_of(" \t\n\v\"") == std::string::npos) {
        return arg;
    }
    std::string out = "\"";
    size_t backslashes = 0;
    for (char c : arg) {
        if (c == '\\') {
            ++backslashes;
        } else if (c == '"') {
            out.append(backslashes * 2 + 1, '\\');
            out.push_back('"');
            backslashes = 0;
        } else {
            if (backslashes > 0) {
                out.append(backslashes, '\\');
                backslashes = 0;
            }
            out.push_back(c);
        }
    }
    if (backslashes > 0) {
        out.append(backslashes * 2, '\\');
    }
    out.push_back('"');
    return out;
}
#endif

} // namespace

// -----------------------------------------------------------------------------
// Public IDE detection and launching API
// -----------------------------------------------------------------------------

std::vector<IdeInfo> detectInstalledIdes() {
    struct Candidate {
        const char* id;
        const char* displayName;
        const char* binary;      // Command on PATH that opens a file
        const char* processName; // The editor's own program once it runs
    };

    static constexpr Candidate kCandidates[] = {
        {"vscode", "VS Code",      "code",   "code"},
        {"zed",    "Zed",          "zed",    "zed-editor"},
        {"cursor", "Cursor",       "cursor", "cursor"},
        {"subl",   "Sublime Text", "subl",   "sublime_text"},
    };

    std::vector<IdeInfo> ides;
    for (const auto& c : kCandidates) {
        const std::string found = findExecutableInPath(c.binary);
        if (!found.empty()) {
            IdeInfo info;
            info.id          = c.id;
            info.displayName = c.displayName;
            info.executable  = found;
            info.available   = true;
            info.processName = c.processName;
            ides.push_back(std::move(info));
        }
    }

    // Always append a platform fallback so the user can open files even if none
    // of the dedicated code editors are on PATH.
    IdeInfo systemDefault;
    systemDefault.id          = "system";
    systemDefault.displayName = "System Default";
    systemDefault.executable  = systemDefaultExecutable();
    systemDefault.available   = true;
    ides.push_back(std::move(systemDefault));

    return ides;
}

std::vector<std::string> buildIdeCommand(const IdeInfo& ide,
                                         const std::string& filePath,
                                         int line) {
    const int safeLine = std::max(1, line);
    const std::string fileWithLine = filePath + ":" + std::to_string(safeLine);

    if (ide.id == "vscode" || ide.id == "cursor") {
        const std::string exe = !ide.executable.empty()
            ? ide.executable
            : (ide.id == "vscode" ? "code" : "cursor");
        return {exe, "--goto", fileWithLine};
    }

    if (ide.id == "zed") {
        const std::string exe = !ide.executable.empty() ? ide.executable : "zed";
        return {exe, fileWithLine};
    }

    if (ide.id == "subl") {
        const std::string exe = !ide.executable.empty() ? ide.executable : "subl";
        return {exe, fileWithLine};
    }

    // System Default opener (ignores line number, which OS openers don't accept).
#ifdef _WIN32
    return {"cmd", "/c", "start", "", filePath};
#elif defined(__APPLE__)
    return {"open", filePath};
#else
    return {"xdg-open", filePath};
#endif
}

std::string displayWithoutScreen(const std::string& display) {
    // An X11 display is "[host]:number[.screen]". Windows on any screen of
    // one display belong to the same session, so the screen is dropped.
    const size_t colon = display.rfind(':');
    if (colon == std::string::npos) {
        return display;
    }
    const size_t dot = display.find('.', colon);
    return dot == std::string::npos ? display : display.substr(0, dot);
}

std::string otherDisplayOfRunningEditor(const IdeInfo& ide) {
#ifdef __linux__
    if (ide.processName.empty()) {
        return "";
    }
    // The display Circus itself is on.
    const char* x11 = std::getenv("DISPLAY");
    const char* wayland = std::getenv("WAYLAND_DISPLAY");
    const std::string ownDisplay = displayFromVariables(x11 ? x11 : "", wayland ? wayland : "");
    if (ownDisplay.empty()) {
        return "";
    }
    const std::set<std::string> editorDisplays = displaysOfProcessesNamed(ide.processName);
    if (editorDisplays.empty() || editorDisplays.count(ownDisplay) > 0) {
        return ""; // Not running, or it has a presence on this display.
    }
    return *editorDisplays.begin();
#else
    (void)ide;
    return "";
#endif
}

bool openFileInIde(const IdeInfo& ide,
                   const std::string& filePath,
                   int line,
                   std::string* errorOut) {
    if (filePath.empty()) {
        if (errorOut) {
            *errorOut = "Cannot open IDE: file path is empty";
        }
        return false;
    }

    const std::vector<std::string> args = buildIdeCommand(ide, filePath, line);
    if (args.empty()) {
        if (errorOut) {
            *errorOut = "Cannot open IDE: empty command";
        }
        return false;
    }

#ifdef _WIN32
    std::string cmdLine;
    for (size_t i = 0; i < args.size(); ++i) {
        if (i > 0) cmdLine.push_back(' ');
        cmdLine += quoteWindowsArg(args[i]);
    }

    STARTUPINFOA si{};
    si.cb = sizeof(si);
    PROCESS_INFORMATION pi{};

    std::vector<char> mutableCmd(cmdLine.begin(), cmdLine.end());
    mutableCmd.push_back('\0');

    const BOOL ok = ::CreateProcessA(
        nullptr,
        mutableCmd.data(),
        nullptr,
        nullptr,
        FALSE,
        DETACHED_PROCESS | CREATE_NEW_PROCESS_GROUP,
        nullptr,
        nullptr,
        &si,
        &pi);

    if (!ok) {
        if (errorOut) {
            *errorOut = "Failed to launch '" + args[0] + "' (Windows error " +
                        std::to_string(::GetLastError()) + ")";
        }
        return false;
    }

    ::CloseHandle(pi.hThread);
    ::CloseHandle(pi.hProcess);
    if (errorOut) {
        errorOut->clear();
    }
    return true;
#else
    // Build a null-terminated argv vector before forking (allocating after fork
    // is not async-signal-safe in multithreaded Qt applications).
    std::vector<char*> argv;
    argv.reserve(args.size() + 1);
    for (const auto& a : args) {
        argv.push_back(const_cast<char*>(a.c_str()));
    }
    argv.push_back(nullptr);

    // Close-on-exec pipe lets the parent detect execvp failure cleanly:
    //   - On execvp success, the write end auto-closes and parent reads 0 bytes.
    //   - On execvp failure, grandchild writes its errno before exiting.
    int errPipe[2] = {-1, -1};
    if (::pipe(errPipe) != 0) {
        if (errorOut) {
            *errorOut = std::string("Failed to create pipe: ") + std::strerror(errno);
        }
        return false;
    }
    ::fcntl(errPipe[0], F_SETFD, FD_CLOEXEC);
    ::fcntl(errPipe[1], F_SETFD, FD_CLOEXEC);

    const pid_t firstChild = ::fork();
    if (firstChild < 0) {
        const int savedErrno = errno;
        ::close(errPipe[0]);
        ::close(errPipe[1]);
        if (errorOut) {
            *errorOut = std::string("Failed to fork IDE process: ") + std::strerror(savedErrno);
        }
        return false;
    }

    if (firstChild == 0) {
        // Middle process: detach from Circus's session, spawn grandchild, and
        // exit immediately so Circus never accumulates zombie child processes.
        ::close(errPipe[0]);
        ::setsid();

        const pid_t grandChild = ::fork();
        if (grandChild < 0) {
            int errCode = errno;
            const ssize_t ignored = ::write(errPipe[1], &errCode, sizeof(errCode));
            (void)ignored;
            ::_exit(127);
        }
        if (grandChild > 0) {
            ::_exit(0);
        }

        // Grandchild: detach standard streams from Circus's terminal, then exec.
        const int devNull = ::open("/dev/null", O_RDWR);
        if (devNull >= 0) {
            ::dup2(devNull, STDIN_FILENO);
            ::dup2(devNull, STDOUT_FILENO);
            ::dup2(devNull, STDERR_FILENO);
            if (devNull > STDERR_FILENO) {
                ::close(devNull);
            }
        }

        ::execvp(argv[0], argv.data());

        // Only reached when execvp fails; report errno back to parent.
        int errCode = errno;
        const ssize_t ignored = ::write(errPipe[1], &errCode, sizeof(errCode));
        (void)ignored;
        ::close(errPipe[1]);
        ::_exit(127);
    }

    // Parent: close write end, reap middle process immediately, and check pipe.
    ::close(errPipe[1]);

    int childStatus = 0;
    while (::waitpid(firstChild, &childStatus, 0) < 0 && errno == EINTR) {
    }

    int execErrno = 0;
    const ssize_t bytesRead = ::read(errPipe[0], &execErrno, sizeof(execErrno));
    ::close(errPipe[0]);

    if (bytesRead > 0) {
        if (errorOut) {
            *errorOut = "Failed to launch '" + args[0] + "': " + std::strerror(execErrno);
        }
        return false;
    }

    if (errorOut) {
        errorOut->clear();
    }
    return true;
#endif
}

} // namespace circus
