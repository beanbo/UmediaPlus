#pragma once
// Run a child process and read its output line by line — WITHOUT going through a shell.
//
// The prepare step runs a Python encoder whose path, script and arguments all contain spaces (this
// project lives under "…\Smart Home\…"). Handing that to system()/popen() means handing it to cmd.exe,
// whose quote-stripping rules are their own subject: the documented "wrap the whole command in one more
// pair of quotes" trick behaves differently depending on how the string reaches cmd, and two build
// cycles were spent on a probe that failed for no reason other than that. CreateProcess takes the
// argument vector we actually mean, so the quoting has exactly one layer (the C runtime's) and no shell
// gets an opinion. It also lets the encoder run at BELOW_NORMAL priority, so a conversion never competes
// with whatever the person at this PC is doing.
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <functional>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#else
#include <cstdio>
#endif

namespace ump {

// What runProcess() returns for a child it had to kill for going silent. Distinct from any exit code the
// encoder itself uses (0/2/3/4), so the caller can say so in the manifest.
inline constexpr int kStalledExitCode = 258;   // WAIT_TIMEOUT

// Quote one argument the way the Windows C runtime parses it back (spaces, quotes, trailing backslashes).
inline std::string winQuoteArg(const std::string &a) {
    if (!a.empty() && a.find_first_of(" \t\"") == std::string::npos)
        return a;
    std::string out = "\"";
    size_t backslashes = 0;
    for (char c : a) {
        if (c == '\\') {
            ++backslashes;
            continue;
        }
        if (c == '"') {
            out.append(backslashes * 2 + 1, '\\');   // escape the run, then the quote itself
            out += '"';
        } else {
            out.append(backslashes, '\\');
            out += c;
        }
        backslashes = 0;
    }
    out.append(backslashes * 2, '\\');               // a trailing run must not escape the closing quote
    out += '"';
    return out;
}

// Runs exe with args, feeding every line of its stdout+stderr to onLine (may be null).
// Returns the child's exit code, or -1 when it could not be started.
// extraEnv entries are "KEY=VALUE", ADDED to the parent's environment for the child. The prepare step
// needs it: PyAV lives in the per-user site-packages, which a process started by the task scheduler
// does not resolve (no APPDATA in that environment, so Python computes no user site and `import av`
// fails — while the identical command works in a terminal).
// stallMs > 0 arms a watchdog: if the child prints NOTHING for that long it is terminated and the call
// returns its kill code. The prepare step needs it — the encoder reads from a CDN that is known to
// throttle this gateway's IP, and a socket that never answers leaves the child parked in recv() with no
// timeout of its own, this function parked in ReadFile, and the single encode slot held for ever, so
// every later episode only ever queues.
inline int runProcess(const std::string &exe, const std::vector<std::string> &args,
                      const std::function<void(const std::string &)> &onLine = {},
                      bool lowPriority = true,
                      const std::vector<std::string> &extraEnv = {},
                      long long stallMs = 0, bool utf8Args = false) {
#ifdef _WIN32
    SECURITY_ATTRIBUTES sa{};
    sa.nLength = sizeof(sa);
    sa.bInheritHandle = TRUE;
    HANDLE rd = nullptr, wr = nullptr;
    if (!CreatePipe(&rd, &wr, &sa, 0)) return -1;
    SetHandleInformation(rd, HANDLE_FLAG_INHERIT, 0);   // the child must not inherit the read end

    std::string cmdline = winQuoteArg(exe);
    for (const std::string &a : args) cmdline += " " + winQuoteArg(a);

    STARTUPINFOA si{};
    si.cb = sizeof(si);
    si.dwFlags = STARTF_USESTDHANDLES;
    si.hStdOutput = wr;
    si.hStdError = wr;
    // NUL, not GetStdHandle: the gateway runs as a background scheduled task with no console, so the
    // inherited stdin is an invalid handle — and with STARTF_USESTDHANDLES all three must be real or the
    // child starts in a broken state (this is why the interpreter probe kept "failing" on a machine
    // where the very same command worked in a terminal).
    HANDLE nul = CreateFileA("NUL", GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE, &sa,
                             OPEN_EXISTING, 0, nullptr);
    si.hStdInput = (nul == INVALID_HANDLE_VALUE) ? nullptr : nul;
    PROCESS_INFORMATION pi{};
    std::vector<char> mutableCmd(cmdline.begin(), cmdline.end());
    mutableCmd.push_back('\0');
    // Child environment = ours plus extraEnv, as the double-NUL block CreateProcess expects.
    // A later duplicate of the same name wins, so an extra overrides what we inherited.
    std::vector<char> envBlock;
    if (!extraEnv.empty()) {
        if (LPCH envs = GetEnvironmentStringsA()) {
            for (LPCH q = envs; *q; q += std::char_traits<char>::length(q) + 1) {
                const size_t n = std::char_traits<char>::length(q);
                envBlock.insert(envBlock.end(), q, q + n);
                envBlock.push_back('\0');
            }
            FreeEnvironmentStringsA(envs);
        }
        for (const std::string &kv : extraEnv) {
            envBlock.insert(envBlock.end(), kv.begin(), kv.end());
            envBlock.push_back('\0');
        }
        envBlock.push_back('\0');
    }
    // The child must not outlive us. Killed with the gateway (Stop-Process -Force is how this project's
    // launcher restarts it), a detached encoder keeps writing the very *.part the next gateway start
    // deletes and then re-creates — two writers, one filename. A job object with KILL_ON_JOB_CLOSE ends
    // it with our last handle, which includes the case where the gateway is terminated outright.
    HANDLE job = CreateJobObjectA(nullptr, nullptr);
    if (job) {
        JOBOBJECT_EXTENDED_LIMIT_INFORMATION li{};
        li.BasicLimitInformation.LimitFlags = JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE;
        SetInformationJobObject(job, JobObjectExtendedLimitInformation, &li, sizeof(li));
    }
    const DWORD flags = CREATE_NO_WINDOW | CREATE_SUSPENDED | (lowPriority ? BELOW_NORMAL_PRIORITY_CLASS : 0u);
    BOOL started = FALSE;
    if (utf8Args) {
        const int length = MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, cmdline.c_str(), -1, nullptr, 0);
        if (length > 0) {
            std::vector<wchar_t> wide(length);
            MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, cmdline.c_str(), -1, wide.data(), length);
            STARTUPINFOW startup{};
            startup.cb = sizeof(startup);
            startup.dwFlags = si.dwFlags;
            startup.hStdInput = si.hStdInput;
            startup.hStdOutput = si.hStdOutput;
            startup.hStdError = si.hStdError;
            started = CreateProcessW(nullptr, wide.data(), nullptr, nullptr, TRUE, flags,
                                     envBlock.empty() ? nullptr : envBlock.data(), nullptr, &startup, &pi);
        }
    } else {
        started = CreateProcessA(nullptr, mutableCmd.data(), nullptr, nullptr, TRUE, flags,
                                 envBlock.empty() ? nullptr : envBlock.data(), nullptr, &si, &pi);
    }
    if (!started) {
        CloseHandle(rd);
        CloseHandle(wr);
        if (nul != INVALID_HANDLE_VALUE) CloseHandle(nul);
        if (job) CloseHandle(job);
        return -1;
    }
    if (job) AssignProcessToJobObject(job, pi.hProcess);   // before it runs: nothing escapes the job
    ResumeThread(pi.hThread);
    CloseHandle(wr);                                    // only the child holds the write end now
    if (nul != INVALID_HANDLE_VALUE) CloseHandle(nul);

    std::atomic<long long> lastOut{0};
    std::atomic<bool> reading{true};
    std::thread watchdog;
    // The watchdog waits on a condition variable, not in sleep_for: the join below then returns the moment
    // the child is done. A plain 250 ms sleep made every watched run ~190 ms longer (measured 03.11.2026:
    // `python -c pass` 74 ms unwatched, 263 ms watched) — every yt-dlp resolve paid it.
    std::mutex wdMu;
    std::condition_variable wdCv;
    auto steadyMs = [] {
        return std::chrono::duration_cast<std::chrono::milliseconds>(
                   std::chrono::steady_clock::now().time_since_epoch()).count();
    };
    if (stallMs > 0) {
        lastOut.store(steadyMs());
        watchdog = std::thread([&, stallMs] {
            std::unique_lock<std::mutex> lk(wdMu);
            while (reading.load()) {
                wdCv.wait_for(lk, std::chrono::milliseconds(250));
                if (!reading.load()) return;
                if (steadyMs() - lastOut.load() > stallMs) {
                    TerminateProcess(pi.hProcess, kStalledExitCode);
                    return;                     // ReadFile returns as soon as the child's handle closes
                }
            }
        });
    }

    std::string pending;
    char buf[4096];
    DWORD got = 0;
    while (ReadFile(rd, buf, sizeof(buf), &got, nullptr) && got > 0) {
        lastOut.store(steadyMs());
        pending.append(buf, got);
        size_t nl;
        while ((nl = pending.find('\n')) != std::string::npos) {
            std::string line = pending.substr(0, nl);
            while (!line.empty() && (line.back() == '\r' || line.back() == '\n')) line.pop_back();
            if (onLine && !line.empty()) onLine(line);
            pending.erase(0, nl + 1);
        }
    }
    if (onLine && !pending.empty()) onLine(pending);
    {
        std::lock_guard<std::mutex> lk(wdMu);
        reading.store(false);
    }
    wdCv.notify_all();
    if (watchdog.joinable()) watchdog.join();
    CloseHandle(rd);
    WaitForSingleObject(pi.hProcess, INFINITE);
    DWORD code = 1;
    GetExitCodeProcess(pi.hProcess, &code);
    CloseHandle(pi.hProcess);
    CloseHandle(pi.hThread);
    if (job) CloseHandle(job);
    return static_cast<int>(code);
#else
    std::string cmd;
    for (const std::string &kv : extraEnv) cmd += kv + " ";
    cmd += exe;
    for (const std::string &a : args) cmd += " '" + a + "'";
    cmd += " 2>&1";
    FILE *pipe = popen(cmd.c_str(), "r");
    if (!pipe) return -1;
    char line[4096];
    while (std::fgets(line, sizeof(line), pipe)) {
        std::string l(line);
        while (!l.empty() && (l.back() == '\n' || l.back() == '\r')) l.pop_back();
        if (onLine && !l.empty()) onLine(l);
    }
    const int rc = pclose(pipe);
    return rc == -1 ? -1 : rc;
#endif
}

}  // namespace ump
