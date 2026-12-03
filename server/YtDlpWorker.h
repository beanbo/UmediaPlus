#pragma once
// A warm yt-dlp for the YouTube / YouTube Music resolves (perf audit P8, 03.11.2026).
//
// Every resolve used to start `python -m yt_dlp …` from scratch (YtDlp.h runYtDlp): the venv launcher and the
// interpreter, the `import yt_dlp`, the option parser, the first YoutubeDL object and the YouTube extractor —
// measured 03.11.2026 on this PC with the YouTube extractor and no network (its requests sent to a refused
// local proxy): 0.57 s more per run than in a warm worker; a local generic URL 852 ms vs 84 ms. On top of
// that runProcess's stall watchdog cost ~0.19 s per run (fixed in Subprocess.h the same day).
// tools/ytdlp_worker.py is one long-lived python (~53 MB idle) that pays it once and then
// runs yt-dlp command lines as jobs over stdin/stdout (JSON lines), each one exactly `yt_dlp.main(argv)` with
// stdout+stderr captured as the per-process run's pipe would hold them — the SAME argv (ytDlpCommand) in, the
// SAME text out to the SAME parser (parseYtDlpOutput), so the outcome classification (bot check, 429, removed,
// restricted…), YtDlpFastRunner and the resolver's guard (cache, cooldown, hourly cap) are untouched. It adds
// no YouTube request of its own: the warm-up only imports, and nothing is resolved ahead.
//
// The pool here never makes a resolve slower or less reliable than before:
//   * no free warm worker (none yet, being started, busy with another track) = the job runs as a process,
//     exactly as before, and a worker is started in the background for next time;
//   * a job that says nothing for the stall timeout is killed with its worker (and node children: job
//     object) and comes back Stalled, as a killed process did — no second run;
//   * a worker that dies mid-job or answers garbage is dropped and the job runs again as a process; three
//     such failures in a row switch the warm path off for 30 min (a crash loop must not cost CPU per play);
//   * the worker notices an upgraded yt-dlp (pip) or an edited script and hands the job back unrun: the
//     process path runs it with the new code and a fresh worker follows;
//   * a worker is retired after maxJobs jobs (memory, and whatever a long-lived extractor might keep).
// It inherits the gateway's environment, runs below normal priority like the per-process runs, and inherits
// ONLY its own three pipe ends (PROC_THREAD_ATTRIBUTE_HANDLE_LIST): a long-lived child that caught another
// thread's half-made curl/encoder pipe would keep that pipe open — and its reader blocked — for hours.
//
// ENV: UMP_YTDLP_WORKER=0 — off (a process per resolve, as before); UMP_YTDLP_WORKER_SCRIPT — the script
// (default tools/ytdlp_worker.py next to the working directory or the exe); UMP_YTDLP_WORKER_JOBS — jobs per
// worker (40); UMP_YTDLP_WORKERS — warm workers at most (1: parallel resolves are rare, the overflow just runs
// as a process). Not used for a standalone yt-dlp.exe (UMP_YTDLP): there is nothing to import.
#include "Subprocess.h"

#include <nlohmann/json.hpp>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdlib>
#include <deque>
#include <filesystem>
#include <functional>
#include <iostream>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <thread>
#include <vector>

namespace umpgw {

struct YtDlpWorkerOptions {
    std::string pythonExe;                 // the interpreter (YtDlpConfig::pythonExe; run() may change it)
    std::string script;                    // tools/ytdlp_worker.py; empty = the warm path is off
    std::vector<std::string> extraEnv;     // KEY=VALUE added to the worker's environment (tests)
    int maxWorkers = 1;
    int maxJobs = 40;                      // a worker is retired after this many jobs
    long long helloTimeoutMs = 30000;      // python + import yt_dlp + warm-up
    int failuresToPause = 3;               // workers lost / not started in a row …
    long long pauseMs = 30 * 60 * 1000LL;  // … switch the warm path off for this long
    bool lowPriority = true;               // BELOW_NORMAL, like a per-process run
};

// One job's answer: what a per-process run's exit code and merged stdout+stderr would have been.
struct YtDlpWorkerReply {
    int rc = 0;
    std::string output;
    long long tookMs = 0;
    unsigned long pid = 0;
};

// ANSI (getenv, CreateProcessA — what a per-process run hands python) -> UTF-8 (the job line is JSON, and
// json::dump() throws on anything else). ASCII is returned as is.
inline std::string ytWorkerAnsiToUtf8(const std::string &s) {
    if (std::all_of(s.begin(), s.end(), [](char c) { return static_cast<unsigned char>(c) < 0x80; })) return s;
#ifdef _WIN32
    const int n = MultiByteToWideChar(CP_ACP, 0, s.data(), static_cast<int>(s.size()), nullptr, 0);
    if (n <= 0) return s;
    std::wstring w(static_cast<std::size_t>(n), L'\0');
    MultiByteToWideChar(CP_ACP, 0, s.data(), static_cast<int>(s.size()), w.data(), n);
    const int m = WideCharToMultiByte(CP_UTF8, 0, w.data(), n, nullptr, 0, nullptr, nullptr);
    if (m <= 0) return s;
    std::string out(static_cast<std::size_t>(m), '\0');
    WideCharToMultiByte(CP_UTF8, 0, w.data(), n, out.data(), m, nullptr, nullptr);
    return out;
#else
    return s;
#endif
}

#ifdef _WIN32

// One worker process. Not thread-safe by itself: the pool gives a worker one job at a time.
class YtDlpWorkerProcess {
public:
    enum class Status { Done, Stalled, Lost, Stale };
    struct Reply {
        Status status = Status::Lost;
        int rc = 0;
        std::string out;
        bool restart = false;
        std::string why;   // Lost: what went wrong
    };

    YtDlpWorkerProcess() = default;
    YtDlpWorkerProcess(const YtDlpWorkerProcess &) = delete;
    YtDlpWorkerProcess &operator=(const YtDlpWorkerProcess &) = delete;
    ~YtDlpWorkerProcess() { kill(); }

    bool start(const YtDlpWorkerOptions &opt, std::string &why) {
        SECURITY_ATTRIBUTES sa{};
        sa.nLength = sizeof(sa);
        sa.bInheritHandle = FALSE;   // the child's ends become inheritable only around CreateProcess
        HANDLE inR = nullptr, inW = nullptr, outR = nullptr, outW = nullptr, errR = nullptr, errW = nullptr;
        auto closeAll = [&] {
            for (HANDLE h : {inR, inW, outR, outW, errR, errW})
                if (h) CloseHandle(h);
        };
        if (!CreatePipe(&inR, &inW, &sa, 0) || !CreatePipe(&outR, &outW, &sa, 0) || !CreatePipe(&errR, &errW, &sa, 0)) {
            why = "CreatePipe failed (" + std::to_string(GetLastError()) + ")";
            closeAll();
            return false;
        }
        for (HANDLE h : {inR, outW, errW}) SetHandleInformation(h, HANDLE_FLAG_INHERIT, HANDLE_FLAG_INHERIT);

        // Inherit exactly these three handles, nothing else this process has open (see the header note).
        SIZE_T attrSize = 0;
        InitializeProcThreadAttributeList(nullptr, 1, 0, &attrSize);
        std::vector<char> attrBuf(attrSize);
        auto *attrs = reinterpret_cast<LPPROC_THREAD_ATTRIBUTE_LIST>(attrBuf.data());
        HANDLE inherit[3] = {inR, outW, errW};
        if (!InitializeProcThreadAttributeList(attrs, 1, 0, &attrSize)
            || !UpdateProcThreadAttribute(attrs, 0, PROC_THREAD_ATTRIBUTE_HANDLE_LIST, inherit, sizeof(inherit),
                                          nullptr, nullptr)) {
            why = "handle list failed (" + std::to_string(GetLastError()) + ")";
            closeAll();
            return false;
        }
        STARTUPINFOEXA si{};
        si.StartupInfo.cb = sizeof(si);
        si.StartupInfo.dwFlags = STARTF_USESTDHANDLES;
        si.StartupInfo.hStdInput = inR;
        si.StartupInfo.hStdOutput = outW;
        si.StartupInfo.hStdError = errW;
        si.lpAttributeList = attrs;

        std::string cmdline = ump::winQuoteArg(opt.pythonExe) + " " + ump::winQuoteArg(opt.script);
        std::vector<char> mutableCmd(cmdline.begin(), cmdline.end());
        mutableCmd.push_back('\0');
        std::vector<char> envBlock;   // ours + extraEnv (a later duplicate wins), as runProcess builds it
        if (!opt.extraEnv.empty()) {
            if (LPCH envs = GetEnvironmentStringsA()) {
                for (LPCH q = envs; *q; q += std::char_traits<char>::length(q) + 1) {
                    const std::size_t n = std::char_traits<char>::length(q);
                    envBlock.insert(envBlock.end(), q, q + n);
                    envBlock.push_back('\0');
                }
                FreeEnvironmentStringsA(envs);
            }
            for (const std::string &kv : opt.extraEnv) {
                envBlock.insert(envBlock.end(), kv.begin(), kv.end());
                envBlock.push_back('\0');
            }
            envBlock.push_back('\0');
        }
        // Dies with the gateway, and takes its node children along when killed (TerminateJobObject).
        job_ = CreateJobObjectA(nullptr, nullptr);
        if (job_) {
            JOBOBJECT_EXTENDED_LIMIT_INFORMATION li{};
            li.BasicLimitInformation.LimitFlags = JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE;
            SetInformationJobObject(job_, JobObjectExtendedLimitInformation, &li, sizeof(li));
        }
        const DWORD flags = CREATE_NO_WINDOW | CREATE_SUSPENDED | EXTENDED_STARTUPINFO_PRESENT
                          | (opt.lowPriority ? BELOW_NORMAL_PRIORITY_CLASS : 0u);
        PROCESS_INFORMATION pi{};
        const BOOL ok = CreateProcessA(nullptr, mutableCmd.data(), nullptr, nullptr, TRUE, flags,
                                       envBlock.empty() ? nullptr : envBlock.data(), nullptr, &si.StartupInfo, &pi);
        const DWORD err = GetLastError();
        DeleteProcThreadAttributeList(attrs);
        CloseHandle(inR);
        CloseHandle(outW);
        CloseHandle(errW);
        inR = outW = errW = nullptr;
        if (!ok) {
            why = "could not start \"" + opt.pythonExe + "\" (" + std::to_string(err) + ")";
            closeAll();
            if (job_) { CloseHandle(job_); job_ = nullptr; }
            return false;
        }
        if (job_) AssignProcessToJobObject(job_, pi.hProcess);
        ResumeThread(pi.hThread);
        CloseHandle(pi.hThread);
        proc_ = pi.hProcess;
        pid_ = pi.dwProcessId;
        in_ = inW;

        // Readers own their handles and end on EOF; detached, so a kill never waits for them (a pipe end
        // that leaked into some other long-lived child would otherwise hold the kill up).
        std::shared_ptr<Shared> sh = sh_;
        std::thread([sh, outR] {
            std::string pending;
            std::vector<char> buf(64 * 1024);
            DWORD got = 0;
            while (ReadFile(outR, buf.data(), static_cast<DWORD>(buf.size()), &got, nullptr) && got > 0) {
                pending.append(buf.data(), got);
                std::size_t start = 0, nl;
                std::vector<std::string> ready;
                while ((nl = pending.find('\n', start)) != std::string::npos) {
                    ready.emplace_back(pending, start, nl - start);
                    start = nl + 1;
                }
                if (start) pending.erase(0, start);
                if (!ready.empty()) {
                    std::lock_guard<std::mutex> lk(sh->mu);
                    for (auto &l : ready) sh->lines.push_back(std::move(l));
                    sh->cv.notify_all();
                }
            }
            CloseHandle(outR);
            std::lock_guard<std::mutex> lk(sh->mu);
            sh->eof = true;
            sh->cv.notify_all();
        }).detach();
        std::thread([sh, errR] {
            std::vector<char> buf(8192);
            DWORD got = 0;
            while (ReadFile(errR, buf.data(), static_cast<DWORD>(buf.size()), &got, nullptr) && got > 0) {
                std::lock_guard<std::mutex> lk(sh->mu);
                sh->errTail.append(buf.data(), got);
                if (sh->errTail.size() > 4096) sh->errTail.erase(0, sh->errTail.size() - 4096);
            }
            CloseHandle(errR);
        }).detach();
        return true;
    }

    // The worker's first line. False + why: it said it cannot (no yt_dlp), it died, or it took too long (killed).
    bool waitHello(long long timeoutMs, std::string &version, std::string &why) {
        const auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(timeoutMs);
        std::unique_lock<std::mutex> lk(sh_->mu);
        for (;;) {
            while (!sh_->lines.empty()) {
                const std::string line = std::move(sh_->lines.front());
                sh_->lines.pop_front();
                const nlohmann::json j = nlohmann::json::parse(line, nullptr, false);
                if (!j.is_object() || !j.contains("ump_ytdlp") || !j.contains("hello")) { ++sh_->noise; continue; }
                if (j["hello"].is_boolean() && j["hello"].get<bool>()) {
                    version = j.value("version", std::string());
                    return true;
                }
                why = "worker: " + j.value("error", std::string("refused to start"));
                lk.unlock();
                kill();
                return false;
            }
            if (sh_->eof) {
                why = "worker exited before it was ready" + tailLocked();
                lk.unlock();
                kill();
                return false;
            }
            if (sh_->cv.wait_until(lk, deadline) == std::cv_status::timeout && sh_->lines.empty() && !sh_->eof) {
                why = "worker not ready after " + std::to_string(timeoutMs / 1000) + " s" + tailLocked();
                lk.unlock();
                kill();
                return false;
            }
        }
    }

    // One yt-dlp command line (argv without "-m yt_dlp"). Stalled: no answer within timeoutMs, the worker is
    // killed. Lost: it died or answered something that is not this job's answer.
    Reply job(const std::vector<std::string> &argv, long long timeoutMs) {
        Reply rep;
        if (!in_) {
            rep.why = "worker not running";
            return rep;
        }
        const long long id = ++nextId_;
        nlohmann::json args = nlohmann::json::array();
        for (const std::string &a : argv) args.push_back(ytWorkerAnsiToUtf8(a));
        const std::string line = nlohmann::json{{"id", id}, {"argv", args}}.dump() + "\n";
        DWORD wrote = 0;
        if (!WriteFile(in_, line.data(), static_cast<DWORD>(line.size()), &wrote, nullptr) || wrote != line.size()) {
            std::lock_guard<std::mutex> lk(sh_->mu);
            rep.why = "could not write the job (" + std::to_string(GetLastError()) + ")" + tailLocked();
            return rep;
        }
        const auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(timeoutMs);
        std::unique_lock<std::mutex> lk(sh_->mu);
        for (;;) {
            while (!sh_->lines.empty()) {
                const std::string l = std::move(sh_->lines.front());
                sh_->lines.pop_front();
                nlohmann::json j = nlohmann::json::parse(l, nullptr, false);
                if (!j.is_object() || !j.contains("ump_ytdlp")) { ++sh_->noise; continue; }   // not ours: stray print
                if (!j.contains("id") || !j["id"].is_number_integer() || j["id"].get<long long>() != id) {
                    rep.why = "protocol: " + (j.contains("error") && j["error"].is_string()
                                                  ? j["error"].get<std::string>()
                                                  : "an answer for another job");
                    return rep;
                }
                if (j.value("stale", false)) {
                    rep.status = Status::Stale;
                    return rep;
                }
                if (!j.contains("rc") || !j["rc"].is_number_integer() || !j.contains("out") || !j["out"].is_string()) {
                    rep.why = "protocol: answer without rc/out";
                    return rep;
                }
                rep.status = Status::Done;
                rep.rc = j["rc"].get<int>();
                rep.out = j["out"].get<std::string>();
                rep.restart = j.value("restart", false);
                return rep;
            }
            if (sh_->eof) {
                rep.why = "worker died mid-job" + tailLocked();
                return rep;
            }
            if (sh_->cv.wait_until(lk, deadline) == std::cv_status::timeout && sh_->lines.empty() && !sh_->eof) {
                lk.unlock();
                kill();
                rep.status = Status::Stalled;
                return rep;
            }
        }
    }

    void kill() {
        if (job_) {
            TerminateJobObject(job_, ump::kStalledExitCode);
            CloseHandle(job_);
            job_ = nullptr;
        } else if (proc_) {
            TerminateProcess(proc_, ump::kStalledExitCode);
        }
        if (proc_) { CloseHandle(proc_); proc_ = nullptr; }
        if (in_) { CloseHandle(in_); in_ = nullptr; }
    }

    unsigned long pid() const { return pid_; }
    long long noise() const {
        std::lock_guard<std::mutex> lk(sh_->mu);
        return sh_->noise;
    }

private:
    struct Shared {
        std::mutex mu;
        std::condition_variable cv;
        std::deque<std::string> lines;
        bool eof = false;
        std::string errTail;
        long long noise = 0;
    };

    // The last stderr line, " | <line>" (for the log; the caller holds sh_->mu).
    std::string tailLocked() const {
        std::string t = sh_->errTail;
        while (!t.empty() && (t.back() == '\n' || t.back() == '\r' || t.back() == ' ')) t.pop_back();
        const std::size_t nl = t.find_last_of('\n');
        if (nl != std::string::npos) t.erase(0, nl + 1);
        if (t.size() > 300) t = t.substr(t.size() - 300);
        return t.empty() ? std::string() : " | " + t;
    }

    std::shared_ptr<Shared> sh_ = std::make_shared<Shared>();
    HANDLE proc_ = nullptr, job_ = nullptr, in_ = nullptr;
    DWORD pid_ = 0;
    long long nextId_ = 0;
};

#endif  // _WIN32

class YtDlpWorkerPool {
public:
    using Log = std::function<void(const std::string &)>;

    explicit YtDlpWorkerPool(YtDlpWorkerOptions opt, Log log = nullptr) : d_(std::make_shared<Impl>()) {
        d_->opt = std::move(opt);
        d_->opt.maxWorkers = std::max(1, d_->opt.maxWorkers);
        d_->opt.maxJobs = std::max(1, d_->opt.maxJobs);
        d_->log = log ? std::move(log) : [](const std::string &s) { std::cout << s << std::endl; };
    }
    YtDlpWorkerPool(const YtDlpWorkerPool &) = delete;
    YtDlpWorkerPool &operator=(const YtDlpWorkerPool &) = delete;

    ~YtDlpWorkerPool() {
        std::vector<std::shared_ptr<Slot>> slots;
        {
            std::lock_guard<std::mutex> lk(d_->mu);
            d_->closing = true;
            slots.swap(d_->slots);
            d_->cv.notify_all();
        }
#ifdef _WIN32
        for (auto &s : slots)
            if (s->proc && s->state != Slot::Busy) s->proc->kill();   // a busy one is killed by its job's end
#endif
    }

    bool enabled() const {
        std::lock_guard<std::mutex> lk(d_->mu);
        return !d_->opt.script.empty();
    }

    // Run one yt-dlp argv (without "-m yt_dlp") in a warm worker of `python`. nullopt: no warm worker free
    // right now, the warm path is off or paused, or the worker lost the job — run it as a process (a worker
    // is being started for next time, when allowed). A stalled job comes back as rc kStalledExitCode with no
    // output, as runProcess reports a child it killed.
    std::optional<YtDlpWorkerReply> run(const std::string &python, const std::vector<std::string> &argv,
                                        long long timeoutMs) {
#ifdef _WIN32
        if (timeoutMs <= 0) timeoutMs = 120000;
        const std::shared_ptr<Impl> d = d_;   // outlives the pool object should it go away mid-job
        std::shared_ptr<Slot> slot;
        {
            std::lock_guard<std::mutex> lk(d->mu);
            if (d->closing || d->opt.script.empty() || python.empty()) return std::nullopt;
            adoptPythonLocked(*d, python);
            for (auto &s : d->slots)
                if (s->state == Slot::Idle) { slot = s; break; }
            if (!slot) {
                ++d->processRuns;
                spawnLocked(d);
                return std::nullopt;
            }
            slot->state = Slot::Busy;
        }
        const auto t0 = std::chrono::steady_clock::now();
        const YtDlpWorkerProcess::Reply rep = slot->proc->job(argv, timeoutMs);
        const long long took = std::chrono::duration_cast<std::chrono::milliseconds>(
                                   std::chrono::steady_clock::now() - t0).count();
        std::lock_guard<std::mutex> lk(d->mu);
        ++slot->jobs;
        const unsigned long pid = slot->proc->pid();
        if (d->closing) {   // the pool went away while this job ran
            slot->proc->kill();
            if (rep.status != YtDlpWorkerProcess::Status::Done) return std::nullopt;
            return YtDlpWorkerReply{rep.rc, rep.out, took, pid};
        }
        switch (rep.status) {
            case YtDlpWorkerProcess::Status::Done: {
                ++d->jobs;
                d->failuresInARow = 0;
                if (rep.restart || slot->jobs >= d->opt.maxJobs || slot->python != d->opt.pythonExe) {
                    retireLocked(*d, slot, rep.restart ? "after a job python could not finish cleanly"
                                                       : "after " + std::to_string(slot->jobs) + " jobs");
                    spawnLocked(d);   // the next track finds a warm one again
                } else {
                    slot->state = Slot::Idle;
                    d->cv.notify_all();
                }
                return YtDlpWorkerReply{rep.rc, rep.out, took, pid};
            }
            case YtDlpWorkerProcess::Status::Stalled:
                ++d->stalls;
                retireLocked(*d, slot, "stalled (no answer in " + std::to_string(timeoutMs / 1000) + " s) - killed");
                return YtDlpWorkerReply{ump::kStalledExitCode, std::string(), took, pid};
            case YtDlpWorkerProcess::Status::Stale:
                ++d->processRuns;
                retireLocked(*d, slot, "yt-dlp or the worker script changed on disk - restarting it");
                spawnLocked(d);
                return std::nullopt;
            case YtDlpWorkerProcess::Status::Lost:
                ++d->lost;
                ++d->processRuns;
                failureLocked(*d, rep.why);
                retireLocked(*d, slot, "lost the job (" + rep.why + ") - the job runs as a process");
                return std::nullopt;
        }
        return std::nullopt;
#else
        (void)python; (void)argv; (void)timeoutMs;
        return std::nullopt;
#endif
    }

    // Start a worker now, in the background (no job, no network): the first resolve then finds it warm.
    void prestart(const std::string &python) {
#ifdef _WIN32
        std::lock_guard<std::mutex> lk(d_->mu);
        if (d_->closing || d_->opt.script.empty() || python.empty()) return;
        adoptPythonLocked(*d_, python);
        spawnLocked(d_);
#else
        (void)python;
#endif
    }

    // Wait until a worker is idle (tests, the bench). False on timeout or when none is starting.
    bool waitReady(long long timeoutMs) {
        std::unique_lock<std::mutex> lk(d_->mu);
        return d_->cv.wait_for(lk, std::chrono::milliseconds(timeoutMs), [&] {
            bool starting = false;
            for (auto &s : d_->slots) {
                if (s->state == Slot::Idle) return true;
                if (s->state == Slot::Starting) starting = true;
            }
            return !starting;
        }) && std::any_of(d_->slots.begin(), d_->slots.end(), [](const auto &s) { return s->state == Slot::Idle; });
    }

    // For /api/health (ytdlp.worker).
    nlohmann::json describe() const {
        std::lock_guard<std::mutex> lk(d_->mu);
        const long long now = nowMs();
        nlohmann::json ws = nlohmann::json::array();
        for (const auto &s : d_->slots)
            ws.push_back({{"state", s->state == Slot::Idle ? "idle" : s->state == Slot::Busy ? "busy" : "starting"},
                          {"pid", s->pid}, {"jobs", s->jobs}, {"version", s->version}, {"startedAtMs", s->startedAtMs}});
        return {{"enabled", !d_->opt.script.empty()},
                {"script", d_->opt.script},
                {"workers", ws},
                {"jobs", d_->jobs},                   // answered by a warm worker
                {"processRuns", d_->processRuns},     // ran as a process instead (none free / lost / stale)
                {"starts", d_->starts},
                {"stalls", d_->stalls},
                {"lost", d_->lost},
                {"pausedUntilMs", d_->pausedUntilMs > now ? nlohmann::json(d_->pausedUntilMs) : nlohmann::json(nullptr)},
                {"lastError", d_->lastError.empty() ? nlohmann::json(nullptr)
                                                    : nlohmann::json{{"atMs", d_->lastErrorAtMs}, {"message", d_->lastError}}}};
    }

private:
    struct Slot {
        enum State { Starting, Idle, Busy } state = Starting;
#ifdef _WIN32
        std::shared_ptr<YtDlpWorkerProcess> proc;
#endif
        std::string python, version;
        unsigned long pid = 0;
        int jobs = 0;
        long long startedAtMs = 0;
    };
    struct Impl {
        YtDlpWorkerOptions opt;
        Log log;
        mutable std::mutex mu;
        std::condition_variable cv;
        std::vector<std::shared_ptr<Slot>> slots;
        bool closing = false;
        int failuresInARow = 0;
        long long pausedUntilMs = 0;
        long long jobs = 0, processRuns = 0, starts = 0, stalls = 0, lost = 0;
        std::string lastError;
        long long lastErrorAtMs = 0;
    };

    static long long nowMs() {
        return std::chrono::duration_cast<std::chrono::milliseconds>(
                   std::chrono::system_clock::now().time_since_epoch()).count();
    }

#ifdef _WIN32
    // A different interpreter now (the gateway probes it once; tests may switch): idle workers of the old one go.
    static void adoptPythonLocked(Impl &d, const std::string &python) {
        if (d.opt.pythonExe == python) return;
        d.opt.pythonExe = python;
        for (auto it = d.slots.begin(); it != d.slots.end();) {
            if ((*it)->state == Slot::Busy) { ++it; continue; }   // retired when its job ends
            if ((*it)->proc) (*it)->proc->kill();
            it = d.slots.erase(it);
        }
    }

    static void retireLocked(Impl &d, const std::shared_ptr<Slot> &slot, const std::string &why) {
        if (slot->proc) slot->proc->kill();
        d.slots.erase(std::remove(d.slots.begin(), d.slots.end(), slot), d.slots.end());
        d.log("ytdlp worker: pid " + std::to_string(slot->pid) + " retired " + why);
        d.cv.notify_all();
    }

    static void failureLocked(Impl &d, const std::string &why) {
        d.lastError = why;
        d.lastErrorAtMs = nowMs();
        if (++d.failuresInARow >= d.opt.failuresToPause) {
            d.failuresInARow = 0;
            d.pausedUntilMs = nowMs() + d.opt.pauseMs;
            d.log("ytdlp worker: " + std::to_string(d.opt.failuresToPause) + " failures in a row (last: " + why
                  + ") - a process per resolve for the next " + std::to_string(d.opt.pauseMs / 60000) + " min");
        }
    }

    // Start one more worker in the background, if the pool has room and is not paused.
    static void spawnLocked(const std::shared_ptr<Impl> &d) {
        if (d->closing || d->opt.script.empty() || d->opt.pythonExe.empty() || nowMs() < d->pausedUntilMs) return;
        if (static_cast<int>(d->slots.size()) >= d->opt.maxWorkers) return;
        auto slot = std::make_shared<Slot>();
        slot->python = d->opt.pythonExe;
        slot->startedAtMs = nowMs();
        d->slots.push_back(slot);
        ++d->starts;
        const YtDlpWorkerOptions opt = d->opt;
        std::thread([d, slot, opt] {
            auto proc = std::make_shared<YtDlpWorkerProcess>();
            std::string why, version;
            const auto t0 = std::chrono::steady_clock::now();
            const bool ok = proc->start(opt, why) && proc->waitHello(opt.helloTimeoutMs, version, why);
            const long long ms = std::chrono::duration_cast<std::chrono::milliseconds>(
                                     std::chrono::steady_clock::now() - t0).count();
            std::lock_guard<std::mutex> lk(d->mu);
            const bool wanted = std::find(d->slots.begin(), d->slots.end(), slot) != d->slots.end();
            if (ok && wanted && !d->closing && slot->python == d->opt.pythonExe) {
                slot->proc = proc;
                slot->pid = proc->pid();
                slot->version = version;
                slot->state = Slot::Idle;
                d->log("ytdlp worker: pid " + std::to_string(slot->pid) + " ready in " + std::to_string(ms)
                       + " ms (yt-dlp " + version + ", " + opt.script + ")");
            } else {
                proc->kill();
                d->slots.erase(std::remove(d->slots.begin(), d->slots.end(), slot), d->slots.end());
                if (!ok) {
                    d->log("ytdlp worker: could not start (" + why + ") - resolves run as processes");
                    failureLocked(*d, why);
                }
            }
            d->cv.notify_all();
        }).detach();
    }
#endif

    std::shared_ptr<Impl> d_;
};

// Where tools/ytdlp_worker.py is: UMP_YTDLP_WORKER_SCRIPT, else tools/ under the working directory (the
// gateway's is the project root) or up to two levels above it, else the same next to the exe
// (build-core/server/ump_server.exe -> ../../tools). "" = not found.
inline std::string ytDlpWorkerScript() {
    if (const char *p = std::getenv("UMP_YTDLP_WORKER_SCRIPT"); p && *p) return p;
    std::vector<std::filesystem::path> cands = {"tools/ytdlp_worker.py", "../tools/ytdlp_worker.py",
                                                "../../tools/ytdlp_worker.py"};
#ifdef _WIN32
    char buf[MAX_PATH * 2];
    const DWORD n = GetModuleFileNameA(nullptr, buf, static_cast<DWORD>(sizeof(buf)));
    if (n > 0 && n < sizeof(buf)) {
        const std::filesystem::path dir = std::filesystem::path(std::string(buf, n)).parent_path();
        for (const char *rel : {"tools", "../tools", "../../tools"}) cands.push_back(dir / rel / "ytdlp_worker.py");
    }
#endif
    for (const auto &c : cands) {
        std::error_code ec;
        if (std::filesystem::is_regular_file(c, ec))
            return std::filesystem::absolute(c, ec).lexically_normal().string();
    }
    return {};
}

// The gateway's options, from the environment (see the header note).
inline YtDlpWorkerOptions ytDlpWorkerOptionsFromEnv() {
    YtDlpWorkerOptions o;
    auto envInt = [](const char *k, int d, int lo, int hi) {
        if (const char *v = std::getenv(k); v && *v) { try { return std::clamp(std::stoi(v), lo, hi); } catch (...) {} }
        return d;
    };
    const char *off = std::getenv("UMP_YTDLP_WORKER");
    if (!(off && std::string(off) == "0")) o.script = ytDlpWorkerScript();
    o.maxJobs = envInt("UMP_YTDLP_WORKER_JOBS", 40, 1, 1000);
    o.maxWorkers = envInt("UMP_YTDLP_WORKERS", 1, 1, 4);
    return o;
}

// The gateway's pool (runYtDlp uses it; created on the first resolve, or by ytDlpWorkerPrestart). Never
// destroyed: request threads may still be inside run() while statics are torn down at exit, and the workers
// die with the gateway anyway (their job objects close with it).
inline YtDlpWorkerPool &ytDlpWorkers() {
    static YtDlpWorkerPool *pool = new YtDlpWorkerPool([] {
        YtDlpWorkerOptions o = ytDlpWorkerOptionsFromEnv();
        const char *off = std::getenv("UMP_YTDLP_WORKER");
        std::cout << "ytdlp worker: "
                  << (!o.script.empty() ? "warm yt-dlp from " + o.script + " (UMP_YTDLP_WORKER=0 turns it off)"
                      : (off && std::string(off) == "0") ? std::string("off (UMP_YTDLP_WORKER=0) - a process per resolve")
                                                         : std::string("no tools/ytdlp_worker.py - a process per resolve"))
                  << std::endl;
        return o;
    }());
    return *pool;
}

// Optional, for main.cpp once the yt-dlp interpreter is known: warm a worker at startup so even the first
// track skips the python start. No network.
inline void ytDlpWorkerPrestart(const std::string &pythonExe) {
    if (!pythonExe.empty()) ytDlpWorkers().prestart(pythonExe);
}

}  // namespace umpgw
