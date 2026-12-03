#pragma once
// PREPARED COPIES: the PC converts an episode once so the TELEVISION can decode it in hardware.
//
// The problem this solves, in one line: a subset of this provider's old .avi rips (XviD/MPEG-4 ASP with
// B-frames) makes the TV's MediaCodec drop about half the pictures, so the client falls back to software
// decoding — and software frames never reach the panel's video plane or its picture engine. Measured on
// the device, the same episode a minute apart: from the CDN `software decode, surface path` (gles2 vout),
// from a prepared copy `using video decoder module "mediacodec"` + `vout display module "android_display"`.
// Re-encoding to plain H.264 on the PC costs ~4 minutes per episode ONCE and every playback afterwards is
// a hardware playback, off the LAN, with a 4-second GOP instead of 10 (which also ends the backward-seek
// storm these rips are known for). The output is SMALLER than the source, so the network job gets easier.
//
// Deliberately a SEPARATE manager and directory from DownloadManager:
//   * downloads are the user's offline copies, kept until the user deletes them; prepared copies are a
//     cache the gateway may evict at will;
//   * DownloadManager::reconcile() deletes every file in ITS directory that no entry references, so a
//     second artifact living there would mean relaxing that invariant for everyone;
//   * the encode never stores the source at all — it reads the CDN and writes H.264 in one pass, so a
//     prepared episode costs one file on disk, not two.
#include <algorithm>
#include <atomic>
#include <cctype>
#include <chrono>
#include <deque>
#include <filesystem>
#include <fstream>
#include <functional>
#include <map>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#include <nlohmann/json.hpp>

#include "AtomicFile.h"

namespace ump {

class PrepareManager {
public:
    struct Entry {
        std::string key, id, title, file, status, error;
        int s = 0, e = 0;
        double percent = 0.0;      // 0..100 while running
        long long bytes = 0;       // size of the finished file
        long long finishedAtMs = 0;
        int attempts = 0;          // encodes started for this key; bounds retrying a hopeless source
    };

    // runner: performs the conversion and reports progress. Injected, so tests never spawn a process.
    //   (url, ua, referer, outPath, onProgress) -> true on success, with the finished file at outPath.
    using Runner = std::function<bool(const std::string &, const std::string &, const std::string &,
                                      const std::string &, const std::function<void(double)> &)>;

    PrepareManager(std::string dir, Runner runner, long long budgetBytes)
        : dir_(std::move(dir)), runner_(std::move(runner)), budget_(budgetBytes) {
        std::error_code ec;
        std::filesystem::create_directories(dir_, ec);
        load();
    }

    ~PrepareManager() {
        stopping_.store(true);
        // Workers are detached; give a running encode a moment to notice. The child process dies with the
        // gateway and a half-written encode is always a *.part, never a file anyone can be served.
        for (int i = 0; i < 50 && active_.load() > 0; ++i)
            std::this_thread::sleep_for(std::chrono::milliseconds(20));
    }

    std::string dir() const { return dir_; }

    // Called (off the lock, on the worker thread) each time an encode finishes and its file is ready:
    // (key, id, season, episode). The credits index hooks in here — a copy that has just landed on this
    // disk is the cheapest thing there is to analyse, and it is the episode the user is about to reach.
    using OnReady = std::function<void(const std::string &, const std::string &, int, int)>;
    void setOnReady(OnReady cb) {
        std::lock_guard<std::mutex> lk(m_);
        onReady_ = std::move(cb);
    }

    // Identity of one prepared copy: the EPISODE, not the page its link came from. Umedia serves the same
    // listing under two spellings — search.php?cat_id=N (what the search overlay carries) and
    // serials.php?cat_id=N (what the catalog stores) — so keying on the raw ref converted the same episode
    // twice and then matched neither copy at play time. Seen live: 900 MB encoded under one spelling while
    // the television asked for the other. Same rule sameUmediaRef() in main.cpp uses to compare listings.
    static std::string key(const std::string &id, int s, int e) {
        std::string base = id;
        if (const size_t p = id.find("cat_id="); p != std::string::npos) {
            std::string cat;
            for (size_t i = p + 7; i < id.size() && std::isdigit(static_cast<unsigned char>(id[i])); ++i)
                cat.push_back(id[i]);
            if (!cat.empty()) base = "umedia:" + cat;
        }
        return base + "|" + std::to_string(s) + "|" + std::to_string(e);
    }

    // Relative filename when a prepared copy is ready AND still on disk, else empty.
    std::string readyFile(const std::string &k) {
        std::lock_guard<std::mutex> lk(m_);
        auto it = entries_.find(k);
        if (it == entries_.end() || it->second.status != "ready" || it->second.file.empty())
            return {};
        std::error_code ec;
        if (!std::filesystem::exists(std::filesystem::path(dir_) / it->second.file, ec)) {
            // Deleted behind our back: forget it rather than handing the television a 404.
            entries_.erase(it);
            persistLocked();
            return {};
        }
        return it->second.file;
    }

    std::string statusOf(const std::string &k) {
        std::lock_guard<std::mutex> lk(m_);
        auto it = entries_.find(k);
        return it == entries_.end() ? std::string("none") : it->second.status;
    }

    // How many encodes have been started for this key. A caller deciding whether to retry a failed one
    // needs it: a gateway restart mid-encode marks the entry "error" through no fault of the source.
    int attemptsOf(const std::string &k) {
        std::lock_guard<std::mutex> lk(m_);
        auto it = entries_.find(k);
        return it == entries_.end() ? 0 : it->second.attempts;
    }

    // Ask for a prepared copy. Idempotent: an entry already queued/running/ready is left alone, so the
    // auto-prefetch may fire on every play without piling work up.
    bool request(const std::string &k, const std::string &id, int s, int e, const std::string &title,
                 const std::string &url, const std::string &ua, const std::string &referer) {
        if (url.empty() || k.empty()) return false;
        {
            std::lock_guard<std::mutex> lk(m_);
            if (stopping_.load()) return false;
            auto it = entries_.find(k);
            if (it != entries_.end()) {
                const std::string &st = it->second.status;
                if (st == "queued" || st == "running") return false;
                if (st == "ready") {
                    std::error_code ec;
                    if (std::filesystem::exists(std::filesystem::path(dir_) / it->second.file, ec))
                        return false;                        // already have it
                }
            }
            Entry en;
            en.key = k; en.id = id; en.s = s; en.e = e; en.title = title;
            en.file = sanitize(k) + ".mp4";
            en.status = "queued";
            en.attempts = (it != entries_.end() ? it->second.attempts : 0) + 1;
            entries_[k] = en;
            pending_.push_back(Job{k, url, ua, referer});
            persistLocked();
        }
        pump();
        return true;
    }

    void remove(const std::string &k) {
        std::string file;
        {
            std::lock_guard<std::mutex> lk(m_);
            auto it = entries_.find(k);
            if (it == entries_.end()) return;
            if (it->second.status == "running") return;      // never yank a file out from under an encode
            file = it->second.file;
            entries_.erase(it);
            persistLocked();
        }
        if (!file.empty()) {
            std::error_code ec;
            std::filesystem::remove(std::filesystem::path(dir_) / file, ec);
        }
    }

    nlohmann::json list() {
        std::lock_guard<std::mutex> lk(m_);
        nlohmann::json arr = nlohmann::json::array();
        for (const auto &kv : entries_) arr.push_back(toJson(kv.second));
        return arr;
    }

    long long bytesOnDisk() {
        std::lock_guard<std::mutex> lk(m_);
        return bytesOnDiskLocked();
    }

    // Keep the cache under its byte budget. Evicts READY copies only, oldest-finished first, and never
    // `keep` (what is being served right now) — deleting a file httplib has memory-mapped for a live
    // response fails on Windows anyway, and would leave the manifest lying about what exists.
    nlohmann::json prune(const std::string &keep, bool dryRun) {
        std::lock_guard<std::mutex> lk(m_);
        nlohmann::json evicted = nlohmann::json::array();
        long long freed = 0;
        long long have = bytesOnDiskLocked();
        if (budget_ > 0 && have > budget_) {
            std::vector<Entry> cands;
            for (const auto &kv : entries_)
                if (kv.second.status == "ready" && kv.first != keep) cands.push_back(kv.second);
            std::sort(cands.begin(), cands.end(),
                      [](const Entry &a, const Entry &b) { return a.finishedAtMs < b.finishedAtMs; });
            for (const Entry &en : cands) {
                if (have <= budget_) break;
                if (!dryRun) {
                    // Forget the copy ONLY once its file is really gone. Windows refuses to delete a
                    // file httplib has mapped for a live response, and dropping the entry anyway left
                    // the bytes on disk with nothing referencing them: the budget under-counted by that
                    // much for ever, the episode fell back to the CDN next time it was opened, and the
                    // next encode spent four more minutes producing a file that already existed.
                    std::error_code ec;
                    const auto path = std::filesystem::path(dir_) / en.file;
                    std::filesystem::remove(path, ec);
                    if (std::filesystem::exists(path, ec)) continue;   // in use — leave it, retry later
                    entries_.erase(en.key);
                }
                evicted.push_back(en.key);
                freed += en.bytes;
                have -= en.bytes;
            }
            if (!dryRun && !evicted.empty()) persistLocked();
        }
        return nlohmann::json{{"evicted", evicted}, {"freedBytes", freed}, {"bytes", have},
                              {"budgetBytes", budget_}, {"dryRun", dryRun}};
    }

    // Free space on the volume the cache lives on; 0 when it cannot be determined.
    long long freeBytes() const {
        std::error_code ec;
        const auto si = std::filesystem::space(dir_, ec);
        return ec ? 0 : static_cast<long long>(si.available);
    }

private:
    struct Job { std::string key, url, ua, referer; };

    void pump() {
        Job job;
        {
            std::lock_guard<std::mutex> lk(m_);
            if (stopping_.load() || pending_.empty() || active_.load() >= 1)
                return;                                      // ONE encode at a time: it saturates the CPU
            job = pending_.front();
            pending_.pop_front();
            auto it = entries_.find(job.key);
            if (it == entries_.end()) return;
            it->second.status = "running";
            it->second.percent = 0.0;
            persistLocked();
            active_.fetch_add(1);
        }
        std::thread([this, job] { work(job); }).detach();
    }

    void work(Job job) {
        std::string file;
        {
            std::lock_guard<std::mutex> lk(m_);
            auto it = entries_.find(job.key);
            if (it == entries_.end()) { active_.fetch_sub(1); pump(); return; }
            file = it->second.file;
        }
        const std::string out = (std::filesystem::path(dir_) / file).string();
        bool ok = false;
        try {
            ok = runner_(job.url, job.ua, job.referer, out, [this, key = job.key](double pct) {
                std::lock_guard<std::mutex> lk(m_);
                auto it = entries_.find(key);
                if (it != entries_.end()) it->second.percent = pct;
            });
        } catch (...) {
            ok = false;
        }
        bool becameReady = false;
        std::string readyId;
        int readyS = 0, readyE = 0;
        {
            std::lock_guard<std::mutex> lk(m_);
            auto it = entries_.find(job.key);
            if (it != entries_.end()) {
                std::error_code ec;
                const auto sz = std::filesystem::file_size(std::filesystem::path(dir_) / file, ec);
                if (ok && !ec && sz > 0) {
                    it->second.status = "ready";
                    it->second.bytes = static_cast<long long>(sz);
                    it->second.percent = 100.0;
                    it->second.finishedAtMs = nowMs();
                    it->second.error.clear();
                    becameReady = true;
                    readyId = it->second.id; readyS = it->second.s; readyE = it->second.e;
                } else {
                    it->second.status = "error";
                    if (it->second.error.empty()) it->second.error = "convert failed";
                }
                std::error_code rc;
                std::filesystem::remove(std::filesystem::path(dir_) / (file + ".part"), rc);
            }
            persistLocked();
        }
        active_.fetch_sub(1);
        if (becameReady) {
            OnReady cb;
            { std::lock_guard<std::mutex> lk(m_); cb = onReady_; }
            if (cb) { try { cb(job.key, readyId, readyS, readyE); } catch (...) {} }
        }
        prune(job.key, /*dryRun=*/false);
        pump();                                              // next in line
    }

    long long bytesOnDiskLocked() const {
        long long total = 0;
        for (const auto &kv : entries_)
            if (kv.second.status == "ready") total += kv.second.bytes;
        return total;
    }

    static long long nowMs() {
        return std::chrono::duration_cast<std::chrono::milliseconds>(
                   std::chrono::system_clock::now().time_since_epoch()).count();
    }

    static nlohmann::json toJson(const Entry &en) {
        return nlohmann::json{{"key", en.key}, {"id", en.id}, {"s", en.s}, {"e", en.e},
                              {"title", en.title}, {"file", en.file}, {"status", en.status},
                              {"percent", en.percent}, {"bytes", en.bytes},
                              {"finishedAtMs", en.finishedAtMs}, {"error", en.error},
                              {"attempts", en.attempts}};
    }

    void persistLocked() {
        nlohmann::json arr = nlohmann::json::array();
        for (const auto &kv : entries_) arr.push_back(toJson(kv.second));
        ump::writeFileAtomic((std::filesystem::path(dir_) / "manifest.json").string(), arr.dump());
    }

    void load() {
        std::ifstream f((std::filesystem::path(dir_) / "manifest.json").string(), std::ios::binary);
        if (!f) return;
        nlohmann::json arr = nlohmann::json::parse(f, nullptr, false);
        if (!arr.is_array()) return;
        for (const auto &j : arr) {
            if (!j.is_object()) continue;
            Entry en;
            en.key = j.value("key", std::string());
            if (en.key.empty()) continue;
            en.id = j.value("id", std::string());
            en.s = j.value("s", 0); en.e = j.value("e", 0);
            en.title = j.value("title", std::string());
            en.file = j.value("file", std::string());
            en.status = j.value("status", std::string());
            en.percent = j.value("percent", 0.0);
            en.bytes = j.value("bytes", 0LL);
            en.finishedAtMs = j.value("finishedAtMs", 0LL);
            en.error = j.value("error", std::string());
            en.attempts = j.value("attempts", 0);
            // Nothing survives a restart mid-encode: the child died with the gateway and left a *.part.
            // Same rule DownloadManager applies to a "downloading" entry it finds on load.
            if (en.status == "running" || en.status == "queued") {
                en.status = "error";
                en.error = "interrupted by a gateway restart";
                std::error_code ec;
                std::filesystem::remove(std::filesystem::path(dir_) / (en.file + ".part"), ec);
            }
            entries_[en.key] = en;
        }
    }

    static std::string sanitize(const std::string &s) {
        std::string out;
        for (unsigned char c : s) out += std::isalnum(c) ? static_cast<char>(c) : '_';
        return out;
    }

    std::string dir_;
    Runner runner_;
    OnReady onReady_;
    long long budget_ = 0;
    mutable std::mutex m_;
    std::map<std::string, Entry> entries_;
    std::deque<Job> pending_;
    std::atomic<int> active_{0};
    std::atomic<bool> stopping_{false};
};

} // namespace ump
