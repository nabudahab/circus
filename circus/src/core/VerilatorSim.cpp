// =============================================================================
// VerilatorSim.cpp - Builds a testbench with Verilator and runs it
// =============================================================================
// Two child processes run in sequence:
//   1. verilator --binary --trace --timing ... builds <workDir>/obj_dir/V<tb>
//   2. that binary runs with <workDir> as its working directory, so a
//      testbench `$dumpfile("wave.vcd")` writes into workDir.
// Both processes' stdout and stderr are captured into SimResult::outputLog.
// =============================================================================

#include "core/VerilatorSim.hpp"

#include <chrono>
#include <filesystem>
#include <map>
#include <system_error>

#ifdef _WIN32
#include <cstdio>
#else
#include <cerrno>
#include <csignal>
#include <cstring>
#include <poll.h>
#include <sys/types.h>
#include <sys/wait.h>
#include <unistd.h>
#endif

namespace fs = std::filesystem;

namespace circus {

namespace {

// Output and exit status of one finished child process.
struct ProcessResult {
    bool        started = false; // false if the program could not be launched
    int         exitCode = -1;
    std::string output;          // stdout and stderr interleaved
};

#ifdef _WIN32

// Quotes one argument for the Windows command line, escaping embedded quotes
// and the backslashes that precede them (the MSVC runtime parsing rules).
std::string quoteWindowsArg(const std::string& arg) {
    std::string quoted = "\"";
    std::size_t backslashes = 0;
    for (char c : arg) {
        if (c == '\\') {
            ++backslashes;
            continue;
        }
        if (c == '"') {
            quoted.append(backslashes * 2 + 1, '\\');
        } else {
            quoted.append(backslashes, '\\');
        }
        backslashes = 0;
        quoted.push_back(c);
    }
    quoted.append(backslashes * 2, '\\');
    quoted.push_back('"');
    return quoted;
}

// Rejects cmd.exe shell metacharacters, quotes, and NUL bytes that cannot be
// safely neutralized by MSVC double-quote escaping alone.
bool hasUnsafeCmdChars(const std::string& s) {
    return s.find_first_of("\"&|<>%^!\r\n") != std::string::npos ||
           s.find('\0') != std::string::npos;
}

// Runs `argv` in `workDir` through the shell and captures its output.
ProcessResult runProcess(const std::vector<std::string>& argv, const std::string& workDir,
                         int /*timeoutSeconds*/, const std::atomic<bool>* /*cancelRequested*/) {
    ProcessResult result;
    if (hasUnsafeCmdChars(workDir)) {
        result.output = "error: work directory contains unsafe shell characters\n";
        return result;
    }
    for (const std::string& arg : argv) {
        if (hasUnsafeCmdChars(arg)) {
            result.output = "error: argument contains unsafe shell characters: " + arg + "\n";
            return result;
        }
    }
    std::string command = "cd /d " + quoteWindowsArg(workDir) + " && ";
    for (const std::string& arg : argv) {
        command += quoteWindowsArg(arg) + " ";
    }
    command += "2>&1";

    // cmd.exe strips one pair of outer quotes from the whole command line.
    FILE* pipe = _popen(("\"" + command + "\"").c_str(), "r");
    if (pipe == nullptr) {
        result.output = "failed to launch " + argv.front() + "\n";
        return result;
    }
    result.started = true;
    char buffer[4096];
    std::size_t count = 0;
    while ((count = std::fread(buffer, 1, sizeof(buffer), pipe)) > 0) {
        result.output.append(buffer, count);
    }
    result.exitCode = _pclose(pipe);
    return result;
}

#else

// Runs `argv` with `workDir` as its working directory and captures stdout and
// stderr through one pipe. Builds the argv array BEFORE fork() so the child
// never allocates on the heap (avoiding malloc mutex deadlocks in multithreaded
// Qt apps). Enforces `timeoutSeconds` and `cancelRequested` via poll().
ProcessResult runProcess(const std::vector<std::string>& argv, const std::string& workDir,
                         int timeoutSeconds, const std::atomic<bool>* cancelRequested) {
    ProcessResult result;

    if (cancelRequested != nullptr && cancelRequested->load()) {
        result.exitCode = 124;
        result.output = "error: process cancelled by user\n";
        return result;
    }

    // Prepare execvp argument vector before fork() (async-signal-safe).
    std::vector<char*> args;
    args.reserve(argv.size() + 1);
    for (const std::string& arg : argv) {
        args.push_back(const_cast<char*>(arg.c_str()));
    }
    args.push_back(nullptr);

    int fds[2];
    if (pipe(fds) != 0) {
        result.output = std::string("pipe() failed: ") + std::strerror(errno) + "\n";
        return result;
    }

    const pid_t pid = fork();
    if (pid < 0) {
        result.output = std::string("fork() failed: ") + std::strerror(errno) + "\n";
        close(fds[0]);
        close(fds[1]);
        return result;
    }

    if (pid == 0) {
        // Put the child in its own process group so cancel/timeout can signal
        // the entire Verilator -> make -> g++ tree cleanly without orphans.
        ::setpgid(0, 0);
        // Child: send both output streams into the pipe, move into workDir and
        // replace this process with the program. Only async-signal-safe calls
        // are used here, and _exit avoids flushing the parent's stdio buffers.
        dup2(fds[1], STDOUT_FILENO);
        dup2(fds[1], STDERR_FILENO);
        close(fds[0]);
        close(fds[1]);
        if (chdir(workDir.c_str()) != 0) {
            const char msg[] = "cannot change into work directory\n";
            [[maybe_unused]] auto n = write(STDERR_FILENO, msg, sizeof(msg) - 1);
            _exit(127);
        }

        execvp(args[0], args.data());

        // execvp only returns on failure (e.g. program not on PATH).
        const char msg[] = "cannot execute program: ";
        [[maybe_unused]] auto n1 = write(STDERR_FILENO, msg, sizeof(msg) - 1);
        [[maybe_unused]] auto n2 = write(STDERR_FILENO, args[0], std::strlen(args[0]));
        [[maybe_unused]] auto n3 = write(STDERR_FILENO, "\n", 1);
        _exit(127);
    }

    // Parent: also call setpgid(pid, pid) to close the fork/setpgid race before
    // any kill(-pid, ...) signal, and close the write end so poll()/read() sees
    // EOF once the child exits.
    ::setpgid(pid, pid);
    close(fds[1]);
    result.started = true;

    const auto startTime = std::chrono::steady_clock::now();
    bool terminatedEarly = false;
    bool reaped = false;
    int status = 0;
    std::string earlyReason;

    auto terminateChild = [&]() {
        if (terminatedEarly) return;
        terminatedEarly = true;
        // Signal the entire process group (-pid) so Verilator's make/g++
        // grandchildren exit too.
        ::kill(-pid, SIGTERM);
        // Give the child up to 200ms to exit cleanly before SIGKILL.
        for (int i = 0; i < 10; ++i) {
            if (waitpid(pid, &status, WNOHANG) == pid) {
                reaped = true;
                return;
            }
            usleep(20000);
        }
        ::kill(-pid, SIGKILL);
    };

    char buffer[4096];
    for (;;) {
        if (cancelRequested != nullptr && cancelRequested->load()) {
            earlyReason = "cancelled by user";
            terminateChild();
            break;
        }
        if (timeoutSeconds > 0) {
            const auto elapsed = std::chrono::duration_cast<std::chrono::seconds>(
                std::chrono::steady_clock::now() - startTime).count();
            if (elapsed >= timeoutSeconds) {
                earlyReason = "timed out after " + std::to_string(timeoutSeconds) + "s";
                terminateChild();
                break;
            }
        }

        struct pollfd pfd{};
        pfd.fd = fds[0];
        pfd.events = POLLIN;
        const int pr = ::poll(&pfd, 1, 100);
        if (pr < 0) {
            if (errno == EINTR) continue;
            break;
        }
        if (pr == 0) {
            continue; // Poll tick: re-check cancel/timeout
        }
        const ssize_t count = read(fds[0], buffer, sizeof(buffer));
        if (count > 0) {
            result.output.append(buffer, static_cast<std::size_t>(count));
        } else if (count == 0 || errno != EINTR) {
            break; // EOF, or a real read error
        }
    }
    close(fds[0]);

    if (!reaped) {
        while (waitpid(pid, &status, 0) < 0) {
            if (errno != EINTR) {
                result.exitCode = -1;
                return result;
            }
        }
    }
    if (terminatedEarly) {
        result.exitCode = 124;
        result.output += "error: process " + earlyReason + "\n";
    } else if (WIFEXITED(status)) {
        result.exitCode = WEXITSTATUS(status);
    } else if (WIFSIGNALED(status)) {
        // Shell convention: 128 + signal number (e.g. 134 for SIGABRT).
        result.exitCode = 128 + WTERMSIG(status);
        result.output += "process killed by signal " + std::to_string(WTERMSIG(status)) + "\n";
    }
    return result;
}

#endif

// Snapshot of every .vcd file directly in `dir` with its modification time.
std::map<fs::path, fs::file_time_type> listVcdFiles(const fs::path& dir) {
    std::map<fs::path, fs::file_time_type> files;
    std::error_code ec;
    for (const auto& entry : fs::directory_iterator(dir, ec)) {
        std::error_code entryEc;
        if (entry.is_regular_file(entryEc) && entry.path().extension() == ".vcd") {
            files[entry.path()] = entry.last_write_time(entryEc);
        }
    }
    return files;
}

// Returns the newest .vcd written by this run: a file that is new or whose
// modification time changed since `before`. A stale VCD from an earlier run
// is never returned, because it would show values this run did not produce.
std::string findNewVcd(const fs::path& dir,
                       const std::map<fs::path, fs::file_time_type>& before) {
    std::string newest;
    fs::file_time_type newestTime{};
    for (const auto& [path, time] : listVcdFiles(dir)) {
        const auto old = before.find(path);
        if (old != before.end() && old->second == time) {
            continue;
        }
        if (newest.empty() || time > newestTime) {
            newest = path.string();
            newestTime = time;
        }
    }
    return newest;
}

std::string commandLine(const std::vector<std::string>& argv) {
    std::string line = "$";
    for (const std::string& arg : argv) {
        line += " " + arg;
    }
    return line + "\n";
}

} // namespace

SimResult runVerilatorSimulation(const SimOptions& options) {
    SimResult result;

    if (options.topTestbench.empty()) {
        result.outputLog = "error: no top testbench module given\n";
        return result;
    }
    if (options.sourceFiles.empty()) {
        result.outputLog = "error: no source files given\n";
        return result;
    }

    // Absolute paths keep every input valid after the children chdir into
    // workDir.
    std::error_code ec;
    const fs::path workDir = fs::absolute(options.workDir.empty() ? "." : options.workDir, ec);
    fs::create_directories(workDir, ec);
    if (ec) {
        result.outputLog = "error: cannot create work directory " + workDir.string() + ": " +
                           ec.message() + "\n";
        return result;
    }
    const fs::path objDir = workDir / "obj_dir";

    // ---- 1. Build ------------------------------------------------------------
    std::vector<std::string> build = {
        options.verilatorBinary, "--binary", "--trace", "--trace-structs", "--timing",
        "--timescale-override", "1ns/1ps", "-Wno-fatal",
        "--Mdir", objDir.string(), "--top-module", options.topTestbench,
    };
    for (const std::string& dir : options.includeDirs) {
        build.push_back("-I" + fs::absolute(dir, ec).string());
    }
    for (const std::string& file : options.sourceFiles) {
        build.push_back(fs::absolute(file, ec).string());
    }

    result.outputLog += commandLine(build);
    const ProcessResult built =
        runProcess(build, workDir.string(), options.timeoutSeconds, options.cancelRequested);
    result.outputLog += built.output;
    if (!built.started || built.exitCode != 0) {
        result.exitCode = built.exitCode;
        result.outputLog += "error: Verilator build failed (exit code " +
                            std::to_string(built.exitCode) + "); simulation not run\n";
        return result;
    }

    // ---- 2. Simulate ---------------------------------------------------------
    const fs::path binary = objDir / ("V" + options.topTestbench);
    const auto vcdsBefore = listVcdFiles(workDir);
    const std::vector<std::string> run = {binary.string()};

    result.outputLog += commandLine(run);
    const ProcessResult simulated =
        runProcess(run, workDir.string(), options.timeoutSeconds, options.cancelRequested);
    result.outputLog += simulated.output;
    result.exitCode = simulated.exitCode;

    // Look for the waveform even when the testbench failed (for example on
    // $fatal): the dump up to the failure is what the user needs to inspect.
    result.vcdPath = findNewVcd(workDir, vcdsBefore);
    if (result.vcdPath.empty()) {
        result.outputLog += "note: the simulation wrote no .vcd file in " + workDir.string() +
                            " (does the testbench call $dumpfile and $dumpvars?)\n";
    }
    if (simulated.exitCode != 0) {
        result.outputLog += "note: simulation exited with code " +
                            std::to_string(simulated.exitCode) + "\n";
    }

    result.ok = simulated.started && simulated.exitCode == 0 && !result.vcdPath.empty();
    return result;
}

} // namespace circus
