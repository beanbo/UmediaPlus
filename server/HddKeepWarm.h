#pragma once
// Keeps the router's USB HDD (UMP_LOCAL_MEDIA_DIR) spinning while a TV is in use (03.11.2026).
//
// Measured on the TV at 21:02 that day (APK 90): the screensaver opened a piece from /local/.saver right
// after 45 minutes of an episode played from /cache (this PC's own disk) — the HDD had not been touched and
// had spun down: 5.4 s from the player's open to the first request answered, the first frame after 8.5 s.
// Over all logs 6 % of saver opens take more than 4 s, all with the same late first request; a warm disk
// answers in 6 ms. So while a TV is active and nothing has read the disk for a while (4 min), one touch: a
// few KB at a random offset of a random saver piece (or of a big media file when there are none) — a real
// read from the platter, not the router's cache or this PC's. The disk may still sleep when no TV is on.
//
// Gentle on the router's Samba, which hangs under heavy writes (memory note saver-hdd-library) — this is one
// 16 KB read every few minutes:
//   * never on a request thread: a scheduler thread decides, each touch runs on a thread of its own;
//   * at most one touch per interval, and never two at once: a touch that has not come back in readTimeoutMs
//     is counted as hung and waited out quietly — no other touch starts until it returns;
//   * no TV request for tvWindowMs (a TV app long-polls /api/remote/poll all the time it runs) = no touches.
// The decision is pure (due / tick with an injected clock and touch) and unit-tested (tests/test_hdd_keepwarm.cpp).
// ENV UMP_HDD_KEEPWARM_S: the interval in seconds, 0 = off (default 240). /api/health → "hddKeepWarm".
#include <nlohmann/json.hpp>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <memory>
#include <mutex>
#include <random>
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
#endif

namespace umpgw {

struct HddKeepWarmOptions {
    long long intervalMs = 240 * 1000LL;      // a touch when the disk was not read this long; 0 = off
    long long tvWindowMs = 10 * 60 * 1000LL;  // a TV counts as active this long after its last request
    long long readTimeoutMs = 15 * 1000LL;    // a touch not back by then is counted as hung (and waited out)
    long long tickMs = 5 * 1000LL;            // how often the scheduler thread looks
};

class HddKeepWarm {
public:
    using Clock = std::function<long long()>;              // steady milliseconds
    using Touch = std::function<bool(std::string &detail)>;   // one read on the disk; true = it read
    using Log = std::function<void(const std::string &)>;

    HddKeepWarm(HddKeepWarmOptions o, Touch touch, Clock clock = nullptr, Log log = nullptr)
        : s_(std::make_shared<State>()) {
        s_->o = o;
        s_->touch = std::move(touch);
        s_->clock = clock ? std::move(clock) : Clock([] {
            return std::chrono::duration_cast<std::chrono::milliseconds>(
                       std::chrono::steady_clock::now().time_since_epoch()).count();
        });
        s_->log = log ? std::move(log) : Log([](const std::string &) {});
        s_->lastDiskMs = s_->clock();   // nothing is known about the disk at start: the first touch waits an interval
    }
    ~HddKeepWarm() { stop(); }
    HddKeepWarm(const HddKeepWarm &) = delete;
    HddKeepWarm &operator=(const HddKeepWarm &) = delete;

    bool on() const { return s_->o.intervalMs > 0 && static_cast<bool>(s_->touch); }

    // A request from a TV (the gateway's pre-routing handler decides what counts).
    void noteTv() {
        std::lock_guard<std::mutex> lk(s_->mu);
        s_->lastTvMs = s_->clock();
        s_->tvSeen = true;
    }
    // Something read the disk (a /local request): no touch needed for another interval.
    void noteDiskRead() {
        std::lock_guard<std::mutex> lk(s_->mu);
        s_->lastDiskMs = std::max(s_->lastDiskMs, s_->clock());
    }

    // Is a touch due now? (Pure on the state; what tick() acts on.)
    bool due() const {
        std::lock_guard<std::mutex> lk(s_->mu);
        return dueLocked(*s_, s_->clock());
    }

    // One scheduler step: counts a touch that overstayed readTimeoutMs as hung, else starts a touch when one is due.
    // The touch runs on a thread of its own; tick() never waits for it.
    void tick() { tickState(s_); }

    // The scheduler thread (the gateway's; tests call tick()).
    void start() {
        if (!on() || thread_.joinable()) return;
        thread_ = std::thread([s = s_] {
            std::unique_lock<std::mutex> lk(s->runMu);
            while (!s->stopping) {
                s->runCv.wait_for(lk, std::chrono::milliseconds(std::max(100LL, s->o.tickMs)), [&] { return s->stopping; });
                if (s->stopping) break;
                lk.unlock();
                tickState(s);
                lk.lock();
            }
        });
    }
    void stop() {
        {
            std::lock_guard<std::mutex> lk(s_->runMu);
            s_->stopping = true;
        }
        s_->runCv.notify_all();
        if (thread_.joinable()) thread_.join();
        // A touch still out holds the state (shared) and ends on its own; nothing waits for it.
    }

    // Waits until no touch is out (tests).
    bool waitIdle(long long ms) const {
        const auto until = std::chrono::steady_clock::now() + std::chrono::milliseconds(ms);
        std::unique_lock<std::mutex> lk(s_->mu);
        return s_->idleCv.wait_until(lk, until, [&] { return !s_->pending; });
    }

    nlohmann::json describe() const {
        std::lock_guard<std::mutex> lk(s_->mu);
        const long long now = s_->clock();
        auto ago = [&](long long t) { return t > 0 ? nlohmann::json((now - t) / 1000) : nlohmann::json(nullptr); };
        return {{"on", s_->o.intervalMs > 0},
                {"intervalS", s_->o.intervalMs / 1000},
                {"tvActive", s_->tvSeen && now - s_->lastTvMs <= s_->o.tvWindowMs},
                {"touches", s_->touches},
                {"ok", s_->ok},
                {"failed", s_->failed},
                {"hung", s_->hung},
                {"pending", s_->pending},
                {"lastTouchAgoS", ago(s_->lastTouchMs)},
                {"lastTouchMs", s_->lastTookMs},
                {"lastDiskReadAgoS", ago(s_->lastDiskMs)},
                {"last", s_->lastDetail}};
    }

private:
    struct State {
        HddKeepWarmOptions o;
        Touch touch;
        Clock clock;
        Log log;
        mutable std::mutex mu;
        std::condition_variable idleCv;
        long long lastTvMs = 0, lastDiskMs = 0, lastTryMs = 0, lastTouchMs = 0, startedMs = 0, lastTookMs = 0;
        bool tvSeen = false, pending = false, hungCounted = false;
        long long touches = 0, ok = 0, failed = 0, hung = 0;
        std::string lastDetail;
        std::mutex runMu;
        std::condition_variable runCv;
        bool stopping = false;
    };

    static bool dueLocked(const State &s, long long now) {
        if (s.o.intervalMs <= 0 || !s.touch || s.pending) return false;
        if (!s.tvSeen || now - s.lastTvMs > s.o.tvWindowMs) return false;   // no TV: the disk may sleep
        return now - std::max(s.lastDiskMs, s.lastTryMs) >= s.o.intervalMs;   // read (or tried) lately: not yet
    }

    static void tickState(const std::shared_ptr<State> &s) {
        std::unique_lock<std::mutex> lk(s->mu);
        const long long now = s->clock();
        if (s->pending) {
            if (!s->hungCounted && now - s->startedMs >= s->o.readTimeoutMs) {
                s->hungCounted = true;
                ++s->hung;
                s->log("hdd keep-warm: a touch has not come back in " + std::to_string(s->o.readTimeoutMs / 1000)
                       + " s - the share may hang; no new touch until it returns");
            }
            return;
        }
        if (!dueLocked(*s, now)) return;
        s->pending = true;
        s->hungCounted = false;
        s->startedMs = s->lastTryMs = now;
        ++s->touches;
        lk.unlock();
        std::thread([s] {
            std::string detail;
            bool ok = false;
            try { ok = s->touch(detail); } catch (...) { ok = false; detail = "threw"; }
            std::lock_guard<std::mutex> g(s->mu);
            const long long end = s->clock();
            s->lastTookMs = end - s->startedMs;
            s->lastTouchMs = end;
            s->lastDetail = detail;
            if (ok) {
                ++s->ok;
                s->lastDiskMs = std::max(s->lastDiskMs, end);
            } else {
                ++s->failed;
            }
            if (s->hungCounted)
                s->log("hdd keep-warm: the hung touch came back after " + std::to_string(s->lastTookMs / 1000) + " s ("
                       + (ok ? "read" : "failed") + ")");
            s->pending = false;
            s->idleCv.notify_all();
        }).detach();
    }

    std::shared_ptr<State> s_;
    std::thread thread_;
};

// The real touch: 16 KB at a random 64 KB-aligned offset of a random file — a saver piece under <dir>/.saver
// when there are any, else a big (>= 64 MB) file within three levels of <dir> — read past every cache on the
// way (FILE_FLAG_NO_BUFFERING: not from this PC's cache; a random offset in ~100 GB: not from the router's).
// The candidate list is listed again every 30 min and after a failed read. Runs on the touch thread only.
class HddTouchReader {
public:
    explicit HddTouchReader(std::string dir) : dir_(std::move(dir)), rng_(std::random_device{}()) {}

    bool operator()(std::string &detail) {
        const auto now = std::chrono::steady_clock::now();
        if (files_.empty() || now - listedAt_ > std::chrono::minutes(30)) {
            list();
            listedAt_ = now;
        }
        if (files_.empty()) { detail = "no file to read"; return false; }
        const auto &f = files_[std::uniform_int_distribution<size_t>(0, files_.size() - 1)(rng_)];
        const uint64_t kRead = 16 * 1024, kAlign = 64 * 1024;
        const uint64_t slots = f.second > kRead + kAlign ? (f.second - kRead) / kAlign : 0;
        const uint64_t offset = slots ? std::uniform_int_distribution<uint64_t>(0, slots - 1)(rng_) * kAlign : 0;
        const bool ok = readAt(f.first, offset, kRead);
        const auto name = f.first.filename().u8string();   // UTF-8 for /api/health
        detail = (ok ? "read " : "could not read ") + std::string(reinterpret_cast<const char *>(name.data()), name.size()) + " @"
               + std::to_string(offset >> 20) + " MB";
        if (!ok) files_.clear();   // listed again next time
        return ok;
    }

private:
    void list() {
        files_.clear();
        std::error_code ec;
        const std::filesystem::path root(dir_);
        for (std::filesystem::directory_iterator it(root / ".saver", ec), end; !ec && it != end; it.increment(ec)) {
            std::error_code e2;
            if (it->is_regular_file(e2)) {
                const uint64_t sz = it->file_size(e2);
                if (!e2 && sz >= (1u << 20)) files_.emplace_back(it->path(), sz);
            }
        }
        if (!files_.empty()) return;
        ec.clear();
        int seen = 0;
        for (std::filesystem::recursive_directory_iterator it(root, std::filesystem::directory_options::skip_permission_denied, ec), end;
             !ec && it != end && seen < 2000; it.increment(ec), ++seen) {
            if (it.depth() >= 3) it.disable_recursion_pending();
            std::error_code e2;
            if (it->is_regular_file(e2)) {
                const uint64_t sz = it->file_size(e2);
                if (!e2 && sz >= (64ull << 20)) files_.emplace_back(it->path(), sz);
            }
        }
    }

    // Unbuffered first; a share that refuses unbuffered I/O gets an ordinary read of the same random spot
    // (still not in this PC's cache: nothing reads there otherwise).
    static bool readAt(const std::filesystem::path &p, uint64_t offset, uint64_t n) {
        return readAtWith(p, offset, n, true) || readAtWith(p, offset, n, false);
    }
    static bool readAtWith(const std::filesystem::path &p, uint64_t offset, uint64_t n, bool unbuffered) {
#ifdef _WIN32
        HANDLE h = CreateFileW(p.wstring().c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                               nullptr, OPEN_EXISTING, (unbuffered ? FILE_FLAG_NO_BUFFERING : 0) | FILE_FLAG_RANDOM_ACCESS, nullptr);
        if (h == INVALID_HANDLE_VALUE) return false;
        void *buf = VirtualAlloc(nullptr, static_cast<SIZE_T>(n), MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE);   // page-aligned
        bool ok = false;
        if (buf) {
            LARGE_INTEGER at;
            at.QuadPart = static_cast<LONGLONG>(offset);
            DWORD got = 0;
            ok = SetFilePointerEx(h, at, nullptr, FILE_BEGIN) && ReadFile(h, buf, static_cast<DWORD>(n), &got, nullptr) && got > 0;
            VirtualFree(buf, 0, MEM_RELEASE);
        }
        CloseHandle(h);
        return ok;
#else
        (void)p; (void)offset; (void)n; (void)unbuffered;
        return false;
#endif
    }

    std::string dir_;
    std::vector<std::pair<std::filesystem::path, uint64_t>> files_;
    std::chrono::steady_clock::time_point listedAt_{};
    std::mt19937_64 rng_;
};

}  // namespace umpgw
