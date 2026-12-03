#pragma once
#include <optional>
// Offline download manager: fetches a resolved stream to a local cache dir on the PC so it plays
// during an internet outage (the TV still reaches the PC over LAN). Server-only (uses httplib +
// threads); core stays clean. Plain HTTP only — umedia serves direct http files; an https source
// would need TLS the no-TLS client can't follow, so those aren't downloadable yet.
//
// TWO instances run in the gateway (main.cpp), same code, different contracts:
//   * `downloads` (/dl)  — the user's offline copies: no budget, kept until the user deletes them;
//   * `rawCache` (/cache) — the look-ahead cache of ORIGINAL files for the ExoPlayer client (see
//     CachePolicy.h): a byte budget (setBudget) evicts the oldest finished copies, one transfer at a
//     time (setMaxActive) and a rate cap (setRateLimit) so fetching the NEXT episode never starves the
//     stream of the one the television is playing from the same CDN over the same uplink.
// Separate directories on purpose: reconcile() deletes whatever its manifest does not reference, and
// /api/health counts download errors as "degraded" — a CDN hiccup in a speculative prefetch is neither
// the user's download failing nor a reason to page anyone.
#include <httplib.h>
#include <nlohmann/json.hpp>

#include "ports/IHttpClient.h"   // HttpHeaders

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <deque>
#include <filesystem>
#include <fstream>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <set>
#include <sstream>
#include <string>
#include <thread>
#include <vector>

namespace ump {

// The manager's state and logic. Owned through a shared_ptr by the DownloadManager below AND by every
// worker thread it spawns, so a worker that outlives the manager (see shutdown()) never touches freed
// memory. Use DownloadManager; this is its implementation.
class DownloadManagerCore : public std::enable_shared_from_this<DownloadManagerCore> {
public:
    struct Entry {
        std::string key, id;
        int s = 0, e = 0;
        std::string title, source, file, status;   // status: queued | downloading | done | error
        long long bytes = 0, total = 0;
        long long finishedAtMs = 0;                // when it last became done/error (eviction order)
        long long servedAtMs = 0;                  // when a player was last handed it (touch; eviction guard)
        // WHICH file the bytes on disk belong to, written down the moment a 200 names it: a partial may be
        // continued only from that same file. `src` identifies the URL minus its host (cdn5/cdn7 serve
        // the same tree) — a hash, not the path, because a /dl URL can carry an api_key and list() is
        // served to the LAN. etag/lastModified are the server's validators, sent back as If-Range so the
        // SERVER refuses to continue a file that changed under the same URL (it answers 200, whole file).
        std::string src, etag, lastModified;
        int failures = 0;                          // transfers ended in error since the last success (gaveUp)
        std::string lastError;                     // stage of the failure; never a source URL or headers
        int lastHttpStatus = 0;
        // Runtime-only (not serialized): what a queued/retrying worker needs to (re)start.
        std::string base, path;
        HttpHeaders headers;
        long long resumeFrom = 0;
    };

    // Called on the worker thread (no lock held) once a transfer has completed and its file is final:
    // (key, id, season, episode, absolute path of the file).
    using OnDone = std::function<void(const std::string &, const std::string &, int, int, const std::string &)>;

    explicit DownloadManagerCore(std::string dir) : dir_(std::move(dir)) {
        if (const char *m = std::getenv("UMP_DL_MAX_ACTIVE")) { try { maxActive_ = std::stoi(m); } catch (...) {} }
        if (maxActive_ < 0) maxActive_ = 0;
        if (const char *r = std::getenv("UMP_DL_RETRIES")) { try { maxRetries_ = std::stoi(r); } catch (...) {} }
        if (maxRetries_ < 0) maxRetries_ = 0;
        std::error_code ec;
        std::filesystem::create_directories(dir_, ec);
        load();
    }

    // Detached workers co-own this core. At a graceful shutdown (the gateway returning from main) they
    // are told to stop — cancelRequested() turns true for every key, and both the body receiver and the
    // rate-cap sleep notice within ~200 ms — and they leave the manifest as it is: a "downloading" entry
    // reloads as a resumable error, its partial stays on disk. The look-ahead cache has a transfer in
    // flight most of the time, so "the process is exiting anyway" was a use-after-free on every clean
    // stop — and the bounded wait that fixed it left one: a read blocked inside httplib (a CDN gone
    // quiet, up to the 120 s read timeout) outlived the wait and woke up in freed memory. So each
    // in-flight client is also stop()ped (its socket shut down: that ends the read on POSIX; Windows'
    // WSAPoll does not wake for it — measured, the read ran on until the peer closed), and a worker
    // still inside httplib when the wait ends keeps THIS object alive through its own shared_ptr, finds
    // stopping_ set when it returns, and leaves without a write. The wait itself stays bounded, so a
    // silent CDN cannot hold the gateway's exit (and the launcher's restart) for two minutes.
    void shutdown() {
        stopping_.store(true);
        // A start()/drainNext() inside its critical section has counted its worker by the time this
        // lock is ours; any later one sees stopping_ and spawns nothing.
        { std::lock_guard<std::mutex> lk(m_); }
        for (int i = 0; i < 100; ++i) {
            {
                std::lock_guard<std::mutex> lk(clientsMu_);
                for (httplib::Client *c : clients_) c->stop();   // again each round: see ClientReg
            }
            if (workers_.load() == 0) break;
            std::this_thread::sleep_for(std::chrono::milliseconds(20));
        }
    }

    std::string dir() const { return dir_; }

    // Instance tuning (call before the first start()). The user's /dl instance keeps the defaults:
    // UMP_DL_MAX_ACTIVE slots, no rate cap, no budget — nothing of the user's is ever evicted.
    void setMaxActive(int n) { std::lock_guard<std::mutex> lk(m_); maxActive_ = n < 0 ? 0 : n; }
    void setMaxRetries(int n) { std::lock_guard<std::mutex> lk(m_); maxRetries_ = n < 0 ? 0 : n; }
    // Every URL this instance fetches names IMMUTABLE bytes (the HDD downloader: a TorrServer stream is
    // addressed by the torrent's info-hash and file index, so the same URL is the same file forever).
    // A failed partial may then be continued on the URL alone — the validator rule in start() exists
    // for CDN files that can be replaced under the same name, and without it a torrent stall at 90 %
    // of a 20 GB file would throw the whole head away whenever the server sent no ETag.
    void setImmutableSources(bool on) { std::lock_guard<std::mutex> lk(m_); immutable_ = on; }
    void setRateLimit(long long bytesPerSec) { rateBps_.store(bytesPerSec > 0 ? bytesPerSec : 0); }
    void setBudget(long long bytes) { std::lock_guard<std::mutex> lk(m_); budget_ = bytes > 0 ? bytes : 0; }
    long long budget() const { std::lock_guard<std::mutex> lk(m_); return budget_; }
    long long rateLimit() const { return rateBps_.load(); }
    void setOnDone(OnDone cb) { std::lock_guard<std::mutex> lk(m_); onDone_ = std::move(cb); }

    static std::string key(const std::string &id, int s, int e) {
        return id + "|" + std::to_string(s) + "|" + std::to_string(e);
    }

    // Relative filename if this key is fully downloaded AND the file is still there, else empty.
    // A "done" entry whose file vanished (deleted by hand, evicted by an older build) used to be handed
    // out anyway — the player got a 404 from /dl instead of the CDN. Forget it instead; start() will
    // fetch it again if asked.
    std::string doneFile(const std::string &k) {
        std::lock_guard<std::mutex> lk(m_);
        return doneFileLocked(k);
    }

    // doneFile() for a file about to be HANDED TO A PLAYER: the lookup and the serve guard (touch) under
    // one lock. /api/streams used to look the file up, build its answer, and only then touch() it — a
    // look-ahead transfer finishing in between could prune() exactly that file (the least recently used
    // copy: fetched by the sweeper days ago, never played), and the television got a 404 from /cache
    // instead of the CDN. prune() runs under the same lock and skips anything served in the last hours,
    // so once this returns a name, that file stays. Empty = not here (any more): use the network.
    std::string claim(const std::string &k) {
        std::lock_guard<std::mutex> lk(m_);
        std::string f = doneFileLocked(k);
        if (!f.empty()) touchLocked(k);
        return f;
    }

    // Transport failures can clear while the family is still watching. Back off from 30 minutes to
    // one day. Explicit HTTP refusals and older, unclassified failures keep the daily interval.
    static long long retryAtMs(const Entry &en) {
        if (en.status != "error" || en.lastError == "interrupted" || en.failures < kMaxFailures) return 0;
        long long pause = kGiveUpMs;
        if (en.lastError == "no_response_headers" || en.lastError == "incomplete_body") {
            const int exponent = std::min(en.failures - kMaxFailures, 6);
            pause = std::min(kGiveUpMs, (30LL * 60 * 1000) << exponent);
        }
        return en.finishedAtMs + pause;
    }

    bool gaveUp(const std::string &k) const {
        std::lock_guard<std::mutex> lk(m_);
        auto it = entries_.find(k);
        return it != entries_.end() && nowMs() < retryAtMs(it->second);
    }

    // queued | downloading | done | error, or "none" for a key it has never seen.
    std::string statusOf(const std::string &k) const {
        std::lock_guard<std::mutex> lk(m_);
        auto it = entries_.find(k);
        return it == entries_.end() ? std::string("none") : it->second.status;
    }

    void prioritizeQueued(const std::string &k) {
        std::lock_guard<std::mutex> lk(m_);
        const auto it = std::find(queue_.begin(), queue_.end(), k);
        if (it != queue_.end()) std::rotate(queue_.begin(), it, it + 1);
    }

    // Bytes this manager occupies: finished files plus the partials failed transfers keep for resuming.
    long long bytesOnDisk() const {
        std::lock_guard<std::mutex> lk(m_);
        return bytesOnDiskLocked();
    }

    // Free space on the volume the directory lives on; 0 when it cannot be determined.
    long long freeBytes() const {
        std::error_code ec;
        const auto si = std::filesystem::space(dir_, ec);
        return ec ? 0 : static_cast<long long>(si.available);
    }

    // Keep the directory under its byte budget (no-op without one). Evicts FINISHED copies and the
    // partials of FAILED ones, oldest first, never `keep` (what is being served right now) and never a
    // transfer that is queued or running. An entry is forgotten only once its file is really gone —
    // Windows refuses to delete a file httplib is serving, and dropping the entry anyway would leave
    // bytes nothing accounts for (the same lesson PrepareManager::prune learned).
    nlohmann::json prune(const std::string &keep, bool dryRun) {
        std::lock_guard<std::mutex> lk(m_);
        return pruneLocked(keep, dryRun);
    }

    // `k`'s file was just handed to a player: keep it out of eviction for a while and count it as
    // recently used. "Windows won't delete a file httplib is serving" is only a partial guard — a player
    // streams with Range requests, and between two of them (a seek, a paused TV) nothing holds the file
    // open, so a transfer finishing in the background could delete the episode being watched mid-way.
    // Persisted with the entry: a gateway restart in the middle of an episode must not lift the guard
    // (the television keeps playing from /cache across it). Rewritten at most once a minute per key.
    void touch(const std::string &k) {
        std::lock_guard<std::mutex> lk(m_);
        touchLocked(k);
    }

    // Begin a download in a detached worker (returns immediately). No-op if already active/done.
    // Returns false if the URL isn't plain-http (e.g. an https node we can't fetch here).
    bool start(const std::string &k, const std::string &id, int s, int e, const std::string &title,
               const std::string &source, const std::string &url, const HttpHeaders &headers) {
        if (stopping_.load()) return false;
        std::string base, path;
        if (!splitUrl(url, base, path)) return false;
        if (base.rfind("http://", 0) != 0) return false;   // no TLS in this build (httplib needs OpenSSL 3.x)
        std::string file;
        long long resumeFrom = 0;
        bool spawn = false;
        {
            std::lock_guard<std::mutex> lk(m_);
            if (stopping_.load()) return false;   // shutdown() is waiting for workers: start none
            auto &en = entries_[k];
            if (en.status == "pausing") return false;
            if (en.status == "downloading" || en.status == "queued") return true;
            if (en.status == "done") {
                std::error_code ec;
                if (!en.file.empty() && std::filesystem::exists(std::filesystem::path(dir_) / en.file, ec))
                    return true;
                en.status.clear();   // its file is gone: fetch it again (fresh entry below)
            }
            // Resume a previously-failed download from the bytes already on disk instead of restarting
            // from zero (I6) — a 2GB download that dropped at 90% over a flaky LAN continues, not restarts.
            // But only a partial of the SAME file. The entry used to be continued from whatever URL this
            // call brought: if umedia replaced the episode's file in between (a re-upload, a new dub
            // offered first), `Range: bytes=<partial>-` appended the tail of the new file to the head of
            // the old one, the byte count came out right, and the splice was published as "done" — served
            // from /cache to both engines ahead of the CDN, broken mid-way, credits analysed on it, and
            // still named .avi when the new file was an .mkv. So: the same URL, and a validator the server
            // can check the rest against (If-Range, in run()) — or start over, fresh name and all.
            if ((en.status == "error" || en.status == "paused") && !en.file.empty()) {
                const auto old = std::filesystem::path(dir_) / en.file;
                std::error_code ec;
                const auto sz = std::filesystem::file_size(old, ec);
                const bool sameFile = !en.src.empty() && en.src == srcId(path)
                                   && (immutable_ || !en.etag.empty() || !en.lastModified.empty());
                if (!ec && static_cast<long long>(sz) > 0 && sameFile) { resumeFrom = static_cast<long long>(sz); file = en.file; }
                else if (!ec) std::filesystem::remove(old, ec);   // unusable bytes nothing would account for
            }
            if (resumeFrom == 0) {
                const int failures = en.failures;   // the retry bound survives starting over (gaveUp)
                en = Entry{};
                en.failures = failures;
                en.file = sanitize(k) + extOf(path); file = en.file;
            }
            en.key = k; en.id = id; en.s = s; en.e = e; en.title = title; en.source = source;
            en.base = base; en.path = path; en.headers = headers; en.resumeFrom = resumeFrom; en.bytes = resumeFrom;
            en.lastError.clear(); en.lastHttpStatus = 0;
            // Concurrency cap (#6): start immediately only if a slot is free; otherwise queue (FIFO) and a
            // finishing worker will pick it up. maxActive_==0 queues everything (used by the unit test).
            // The worker is counted HERE, under the lock, not by the thread itself: shutdown() must never
            // see zero workers between this spawn and the thread's first instruction.
            if (activeCount_ < maxActive_) { en.status = "downloading"; ++activeCount_; spawn = true; workers_.fetch_add(1); }
            else { en.status = "queued"; queue_.push_back(k); }
            persistLocked();
        }
        if (spawn)
            std::thread([self = shared_from_this(), k, base, path, headers, file, resumeFrom] {
                self->run(k, base, path, headers, file, resumeFrom);
            }).detach();
        return true;
    }

    // On-disk bytes of a resumable (failed) partial for key k, else 0. Used by /api/download/retry and tests.
    long long partialBytes(const std::string &k) const {
        std::lock_guard<std::mutex> lk(m_);
        auto it = entries_.find(k);
        if (it == entries_.end() || it->second.status != "error" || it->second.file.empty()) return 0;
        std::error_code ec;
        const auto sz = std::filesystem::file_size(std::filesystem::path(dir_) / it->second.file, ec);
        return ec ? 0 : static_cast<long long>(sz);
    }

    std::optional<nlohmann::json> tryList() {
        std::unique_lock lock(m_, std::try_to_lock);
        if (!lock.owns_lock()) return std::nullopt;
        return listLocked();
    }
    nlohmann::json list() {
        std::lock_guard<std::mutex> lk(m_);
        return listLocked();
    }
    nlohmann::json listLocked() const {
        nlohmann::json arr = nlohmann::json::array();
        for (auto &[k, en] : entries_) arr.push_back(toJson(en));
        return arr;
    }

    // Reconcile the manifest against the cache dir (#39): drop entries whose file vanished, and report
    // (and, unless dryRun, delete) stray files no entry references — including leftover manifest.json.tmp.
    nlohmann::json reconcile(bool dryRun) {
        std::lock_guard<std::mutex> lk(m_);
        int removedEntries = 0; long long freed = 0;
        nlohmann::json orphans = nlohmann::json::array();
        std::set<std::string> referenced;
        for (auto it = entries_.begin(); it != entries_.end();) {
            std::error_code ec;
            // A QUEUED entry has a filename but no file yet — run() creates it only when a worker slot
            // frees up (UMP_DL_MAX_ACTIVE). Judging it by "does the file exist" therefore deleted every
            // download still waiting in line, and drainNext() then dropped the orphaned keys silently:
            // queue five episodes with two slots, press «очистить», and three of them just never
            // happened. Only entries that have finished with the disk are the cleanup's business.
            const std::string &st = it->second.status;
            if (st == "queued" || st == "downloading" ||
                (st == "error" && it->second.lastError == "interrupted" && !it->second.file.empty() &&
                 nowMs() - it->second.finishedAtMs < kServeGuardMs)) {
                referenced.insert(it->second.file); ++it; continue;
            }
            const bool gone = it->second.file.empty() ||
                              !std::filesystem::exists(std::filesystem::path(dir_) / it->second.file, ec);
            if (gone) { ++removedEntries; if (!dryRun) { it = entries_.erase(it); continue; } }
            else referenced.insert(it->second.file);
            ++it;
        }
        std::error_code ec;
        for (auto &de : std::filesystem::directory_iterator(dir_, ec)) {
            std::error_code fec;
            if (!de.is_regular_file(fec)) continue;
            const std::string name = de.path().filename().string();
            if (name == "manifest.json" || name == "manifest.json.bak" || referenced.count(name)) continue;
            // The OTA payload lives in this same directory — tools/build-tv-apk.ps1 publishes the TV
            // package and its manifest here because /dl is the only mount the television can reach.
            // No download entry references them, so the sweep below counted them as strays: one
            // «очистить» would delete the update the TV asks for by name, leaving the device with no
            // way to update to a build that could tell it otherwise. Verified with a dry run, which
            // listed ump32-debug.apk (40 MB) and ump32.json as orphans.
            if (isPublishedPayload(name)) continue;
            freed += static_cast<long long>(de.file_size(fec));
            orphans.push_back(name);
            if (!dryRun) { std::error_code rc; std::filesystem::remove(de.path(), rc); }
        }
        if (!dryRun && removedEntries > 0) persistLocked();
        return nlohmann::json{{"removedEntries", removedEntries}, {"orphanFiles", orphans},
                              {"freedBytes", freed}, {"dryRun", dryRun}};
    }

    // Delete a finished download, or CANCEL an in-flight one (the worker aborts mid-stream, deletes the
    // partial file, and removes the entry). Safe to call regardless of state.
    void pause(const std::string &k) {
        {
            std::lock_guard lock(m_);
            auto it = entries_.find(k);
            if (it == entries_.end() || it->second.status == "done") return;
            if (it->second.status == "downloading" || it->second.status == "pausing") {
                m_pausing.insert(k);
                it->second.status = "pausing";
            } else it->second.status = "paused";
            persistLocked();
        }
        std::lock_guard lock(clientsMu_);
        if (auto c = byKey_.find(k); c != byKey_.end()) c->second->stop();
    }
    void remove(const std::string &k) {
        {
            std::lock_guard lock(m_);
            auto it=entries_.find(k);
            if (it==entries_.end()) return;
            if (it->second.status!="downloading" && it->second.status!="pausing") {
                std::error_code ec;
                std::filesystem::remove(std::filesystem::path(dir_)/it->second.file,ec);
                entries_.erase(it);
                persistLocked();
                return;
            }
            m_cancelled.insert(k);
        }
        std::lock_guard lock(clientsMu_);
        if (auto c=byKey_.find(k);c!=byKey_.end()) c->second->stop();
    }

private:
    bool cancelRequested(const std::string &k) {
        if (stopping_.load()) return true;
        std::lock_guard<std::mutex> lk(m_);
        return m_cancelled.count(k) > 0 || m_pausing.count(k) > 0;
    }

    // The httplib client of a transfer in flight, registered for shutdown()'s stop() — the only way to
    // end a read blocked inside httplib from another thread (where the platform honours it). Checked
    // against stopping_ under the lock shutdown() stops clients under, so a client either gets stopped
    // or never starts a request; stop() is repeated there because a call made just before the request
    // went in flight only disconnects an idle socket.
    struct ClientReg {
        DownloadManagerCore &dm;
        httplib::Client &cli;
        bool ok = false;
        const std::string &key;
        ClientReg(DownloadManagerCore &d, httplib::Client &c, const std::string &k) : dm(d), cli(c), key(k) {
            std::lock_guard<std::mutex> lk(dm.clientsMu_);
            if (dm.stopping_.load()) return;
            dm.clients_.insert(&cli);
            dm.byKey_[key] = &cli;
            ok = true;
        }
        ~ClientReg() {
            if (!ok) return;
            std::lock_guard<std::mutex> lk(dm.clientsMu_);
            dm.clients_.erase(&cli);
            dm.byKey_.erase(key);
        }
    };

    void run(std::string k, std::string base, std::string path, HttpHeaders headers, std::string file,
             long long resumeFrom) {
        // workers_ was counted by whoever spawned this thread (start/drainNext, under m_). The thread's
        // own shared_ptr keeps `this` alive past it, so a late return from httplib is safe.
        struct Leave { std::atomic<int> &n; ~Leave() { n.fetch_sub(1); } } leave{workers_};
        const std::string outPath = (std::filesystem::path(dir_) / file).string();
        long long got = resumeFrom;   // persists across retry attempts (we resume from bytes-on-disk)
        long long retryCheckpoint = resumeFrom;

        // Transient-failure retry (#7): re-issue a Range request from `got` with exponential backoff,
        // honoring Retry-After on 429/503. NotFound/Blocked are permanent → no retry.
        for (int attempt = 0;;) {
            if (cancelRequested(k)) break;
            // Resume from `got`: append when we already have bytes, else truncate a fresh file.
            std::ofstream of(outPath, got > 0 ? (std::ios::binary | std::ios::app)
                                              : (std::ios::binary | std::ios::trunc));
            if (!of) { if (!fail(k, "file_open", 0)) break; drainNext(); return; }

            httplib::Client cli(base);
            cli.set_follow_location(true);
            cli.set_connection_timeout(10, 0);
            cli.set_read_timeout(120, 0);
            const ClientReg reg(*this, cli, k);   // declared after cli: unregistered before it is destroyed
            if (!reg.ok || cancelRequested(k)) break;                // shutting down
            httplib::Headers h;
            for (const auto &[hk, hv] : headers) h.emplace(hk, hv);
            if (got > 0) {
                h.emplace("Range", "bytes=" + std::to_string(got) + "-");
                // "Continue only if it is still the file you gave me the head of": a server whose file
                // changed answers 200 with the whole new one (rewritten from 0 below), never its tail.
                // Measured on cdn5.umedia.click (Apache): matching ETag → 206, mismatched → 200.
                if (const std::string ir = ifRangeOf(k); !ir.empty()) h.emplace("If-Range", ir);
            }
            long long attemptStart = got;
            int retryAfter = 0;   // seconds, from a 429/503 Retry-After header
            // Rate cap (setRateLimit, the look-ahead cache): the bytes of THIS attempt may not arrive
            // faster than the cap allows. Sleeping in the receiver stops us reading the socket, and TCP
            // flow control slows the sender — no request-level trickery needed.
            const long long rate = rateBps_.load();
            const auto attemptT0 = std::chrono::steady_clock::now();
            const long long knownTotal = totalOf(k);   // from an earlier attempt / the manifest
            // The status the server answered. Kept here because refusing a non-2xx body in the response
            // handler makes httplib return NO response object at all (Error::Canceled) — judging by
            // `res` alone turned every 404 into a "network error" worth three retries, and hid a 416.
            int status = 0;
            bool otherFile = false;   // a 206 that is not the continuation of the bytes on disk

            auto res = cli.Get(
                path.c_str(), h,
                [&](const httplib::Response &resp) {
                    if (cancelRequested(k)) return false;   // no manifest write from a stopped transfer
                    status = resp.status;
                    if ((resp.status == 429 || resp.status == 503))
                        if (auto it = resp.headers.find("Retry-After"); it != resp.headers.end())
                            try { retryAfter = std::stoi(it->second); } catch (...) {}
                    if (resp.status == 200) {
                        // The WHOLE file as the server has it now — also the answer to a resume whose
                        // If-Range no longer matched. Asked to resume but sent from 0: rewrite, or the
                        // appended bytes would follow the old head and corrupt the file. Then write down
                        // which file this is, before its first byte lands.
                        if (got > 0) { of.close(); of.open(outPath, std::ios::binary | std::ios::trunc); got = 0; attemptStart = 0; progress(k, 0); }
                        remember(k, srcId(path), contentLength(resp), resp.get_header_value("ETag"),
                                 resp.get_header_value("Last-Modified"));
                        return true;
                    }
                    if (resp.status == 206) {
                        // Only the tail of OUR file may be appended: it must start where our bytes end,
                        // and belong to a file of the size we were told. The size used to be assumed
                        // (attemptStart + Content-Length), so a server ignoring If-Range could hand over
                        // another file's tail and have it counted as ours.
                        long long from = -1, size = -1;
                        if (!parseContentRange(resp.get_header_value("Content-Range"), from, size) ||
                            from != attemptStart || (knownTotal > 0 && size > 0 && size != knownTotal)) {
                            otherFile = true;
                            return false;
                        }
                        if (size > 0) setTotal(k, size);
                        else if (const long long cl = contentLength(resp); cl >= 0) setTotal(k, attemptStart + cl);
                        return true;
                    }
                    return false;   // only a body that IS the file is written
                },
                [&](const char *data, size_t len) {
                    if (cancelRequested(k)) return false;
                    of.write(data, static_cast<std::streamsize>(len));
                    got += static_cast<long long>(len);
                    progress(k, got);
                    if (rate > 0) {
                        const double due = static_cast<double>(got - attemptStart) / static_cast<double>(rate);
                        const double spent = std::chrono::duration<double>(std::chrono::steady_clock::now() - attemptT0).count();
                        for (long long ms = static_cast<long long>((due - spent) * 1000.0); ms > 0 && !cancelRequested(k); ms -= 200)
                            std::this_thread::sleep_for(std::chrono::milliseconds(std::min<long long>(ms, 200)));
                    }
                    return static_cast<bool>(of);
                });
            of.close();
            const bool writeFailed = of.fail();
            // Count what is really ON DISK, not what arrived: a failed write (a full disk) still added
            // its bytes to `got`, and the retry then asked for the rest from the wrong offset — a hole
            // in the file, every later byte shifted, and the count still reached the total, so the
            // corrupt episode was published as "done".
            {
                std::error_code ec;
                const auto sz = std::filesystem::file_size(outPath, ec);
                got = ec ? 0 : static_cast<long long>(sz);
                progress(k, got);
            }

            if (cancelRequested(k)) break;
            if (writeFailed) {
                if (!fail(k, "file_write", status)) break;
                drainNext();
                return;
            }
            // The server sent the tail of a DIFFERENT file (one ignoring If-Range, a changed size): the
            // head on disk is worthless against it. Start over from byte 0 straight away — nothing failed,
            // so no back-off and no attempt spent; without a Range it cannot happen again in a row.
            if (otherFile && attemptStart > 0) {
                forgetPartial(k, outPath);
                got = 0;
                continue;
            }
            // A body that ended SHORT of its Content-Length is not a finished file. httplib normally
            // reports a cut connection as an error, but "done" is what the television gets served, and a
            // truncated episode that ends twenty minutes early is the one failure nobody would notice
            // until the player hit it — so check the count, and resume instead.
            const long long want = totalOf(k);
            const bool complete = want <= 0 || got >= want;
            // 416 on a resume from exactly the known size: every byte had already arrived before the
            // previous run died between the last write and finish(). That is a finished file, not an
            // error to retry for ever. (With If-Range sent, a 416 also says the file is still the same:
            // a changed one would have come back as a 200.) Equality, not >=: bytes past the size are
            // not a head of that file.
            const bool alreadyWhole = status == 416 && knownTotal > 0 && attemptStart == knownTotal;
            if ((res && (res->status == 200 || res->status == 206) && got > 0 && complete) || alreadyWhole) {
                if (!finish(k, got)) break;
                notifyDone(k, outPath);
                if (budget() > 0) prune(k, /*dryRun=*/false);
                drainNext();
                return;
            }
            // Any other 416 on a resume: the bytes on disk are no head of the file the server has now (it
            // is shorter than they are, or its size was never learnt) — and the umedia CDN sends no
            // Content-Range on a 416 to say more. Start over; fail() would make it permanent, and the
            // sweeper would re-resolve and re-request it every half hour for ever.
            if (status == 416 && attemptStart > 0) {
                forgetPartial(k, outPath);
                got = 0;
                continue;
            }

            // Permanent failure (404/401/403/etc. that isn't a backoff code) → don't waste retries.
            // Transient: no answer at all (status 0), a back-off/5xx code, or a 2xx body that was cut
            // (httplib reports a mid-body drop without a response object) or came up short.
            const int st = res ? res->status : status;
            const bool transient = st == 0 || st == 429 || st >= 500
                                 || ((st == 200 || st == 206) && (!res || got > attemptStart || !complete));
            // Count consecutive stalls. A long validated file can make substantial progress between
            // drops. Repeatedly serving the same initial bytes must not renew this allowance.
            if (transient && want > got && got - retryCheckpoint >= 16LL * 1024 * 1024 &&
                !ifRangeOf(k).empty()) {
                retryCheckpoint = got;
                attempt = 0;
            }
            if (!transient || attempt >= maxRetries_) {
                std::string reason = "http_status";
                if (st == 0) reason = "no_response_headers";
                else if (st == 200 || st == 206) reason = "incomplete_body";
                if (!fail(k, reason, st)) break;   // preserve a resumable partial
                drainNext();
                return;
            }
            // Back off (capped 30s), preferring the server's Retry-After, then try again from `got`.
            int backoff = retryAfter > 0 ? retryAfter : (1 << attempt);
            if (backoff > 30) backoff = 30;
            for (int slept = 0; slept < backoff && !cancelRequested(k); ++slept)
                std::this_thread::sleep_for(std::chrono::seconds(1));
            ++attempt;
        }

        if (stopping_.load()) return;   // shutting down, not cancelled: keep the partial and the entry
        // Cancelled mid-flight: drop the partial file + the entry, then free the slot.
        {
            std::lock_guard<std::mutex> lk(m_);
            const bool paused = m_pausing.erase(k) && !m_cancelled.count(k);
            if (paused) {
                if (auto it = entries_.find(k); it != entries_.end()) it->second.status = "paused";
            } else {
                std::error_code ec; std::filesystem::remove(outPath, ec);
                entries_.erase(k);
            }
            m_cancelled.erase(k);
            persistLocked();
        }
        drainNext();
    }

    // A worker finished/failed/cancelled — free its slot and start the oldest still-queued download (#6).
    void drainNext() {
        std::string nk, base, path, file; HttpHeaders headers; long long resumeFrom = 0; bool go = false;
        {
            std::lock_guard<std::mutex> lk(m_);
            if (activeCount_ > 0) --activeCount_;
            while (!stopping_.load() && !queue_.empty()) {
                nk = queue_.front(); queue_.pop_front();
                auto it = entries_.find(nk);
                if (it == entries_.end() || it->second.status != "queued") continue;   // removed/cancelled
                it->second.status = "downloading";
                base = it->second.base; path = it->second.path; headers = it->second.headers;
                file = it->second.file; resumeFrom = it->second.resumeFrom;
                ++activeCount_; go = true;
                workers_.fetch_add(1);   // counted before the spawn, under the lock (see start())
                persistLocked();
                break;
            }
        }
        if (go)
            std::thread([self = shared_from_this(), nk, base, path, headers, file, resumeFrom] {
                self->run(nk, base, path, headers, file, resumeFrom);
            }).detach();
    }

    void setTotal(const std::string &k, long long t) {
        std::lock_guard<std::mutex> lk(m_);
        if (auto it = entries_.find(k); it != entries_.end()) it->second.total = t;
    }
    // A 200: the whole file, and which one it is. Persisted AT ONCE — a partial is resumable only with
    // these, and the likeliest end of a partial is the gateway being restarted, after which what was
    // only in memory never existed (setTotal() alone never persisted; a graceful stop skips persist).
    void remember(const std::string &k, const std::string &src, long long total, std::string etag,
                  const std::string &lastModified) {
        // A weak ETag is no If-Range validator (RFC 9110 13.1.5): a server must answer it with the whole
        // file, so every resume would restart from zero. Last-Modified, when there is one, does the job.
        if (etag.rfind("W/", 0) == 0) etag.clear();
        std::lock_guard<std::mutex> lk(m_);
        auto it = entries_.find(k);
        if (it == entries_.end()) return;
        it->second.src = src;
        it->second.total = total > 0 ? total : 0;
        it->second.etag = std::move(etag);
        it->second.lastModified = lastModified;
        persistLocked();
    }
    // The bytes on disk are no head of the file the server has now: drop them, and everything believed
    // about that file, so the next request is a plain GET that records the new one.
    void forgetPartial(const std::string &k, const std::string &outPath) {
        { std::ofstream trunc(outPath, std::ios::binary | std::ios::trunc); }
        std::lock_guard<std::mutex> lk(m_);
        if (auto it = entries_.find(k); it != entries_.end()) {
            it->second.bytes = 0;
            it->second.total = 0;
            it->second.etag.clear();
            it->second.lastModified.clear();
        }
        persistLocked();
    }
    // The If-Range value for resuming k: its strong ETag, else its Last-Modified date, else nothing.
    std::string ifRangeOf(const std::string &k) const {
        std::lock_guard<std::mutex> lk(m_);
        auto it = entries_.find(k);
        if (it == entries_.end()) return {};
        return !it->second.etag.empty() ? it->second.etag : it->second.lastModified;
    }
    long long totalOf(const std::string &k) const {
        std::lock_guard<std::mutex> lk(m_);
        auto it = entries_.find(k);
        return it == entries_.end() ? 0 : it->second.total;
    }
    void progress(const std::string &k, long long got) {
        std::lock_guard<std::mutex> lk(m_);
        if (auto it = entries_.find(k); it != entries_.end()) it->second.bytes = got;
    }
    bool fail(const std::string &k, const std::string &reason, int httpStatus) {
        std::lock_guard<std::mutex> lk(m_);
        if (m_cancelled.count(k) || m_pausing.count(k)) return false;
        if (auto it = entries_.find(k); it != entries_.end()) {
            it->second.status = "error";
            it->second.lastError = reason;
            it->second.lastHttpStatus = httpStatus;
            it->second.finishedAtMs = nowMs();
            ++it->second.failures;
        }
        persistLocked();
        return true;
    }
    bool finish(const std::string &k, long long got) {
        std::lock_guard<std::mutex> lk(m_);
        if (m_cancelled.count(k) || m_pausing.count(k)) return false;
        if (auto it = entries_.find(k); it != entries_.end()) {
            it->second.status = "done";
            it->second.bytes = got;
            if (it->second.total <= 0) it->second.total = got;
            it->second.finishedAtMs = nowMs();
            it->second.failures = 0;
        }
        persistLocked();
        return true;
    }
    void notifyDone(const std::string &k, const std::string &absPath) {
        OnDone cb;
        std::string id; int s = 0, e = 0;
        {
            std::lock_guard<std::mutex> lk(m_);
            auto it = entries_.find(k);
            if (it == entries_.end() || !onDone_) return;
            cb = onDone_; id = it->second.id; s = it->second.s; e = it->second.e;
        }
        try { cb(k, id, s, e, absPath); } catch (...) {}
    }

    long long bytesOnDiskLocked() const {
        long long total = 0;
        for (const auto &[k, en] : entries_) {
            if (en.status == "done") { total += en.bytes; continue; }
            if (en.status != "error" || en.file.empty()) continue;
            std::error_code ec;
            const auto sz = std::filesystem::file_size(std::filesystem::path(dir_) / en.file, ec);
            if (!ec) total += static_cast<long long>(sz);
        }
        return total;
    }

    nlohmann::json pruneLocked(const std::string &keep, bool dryRun) {
        nlohmann::json evicted = nlohmann::json::array();
        long long freed = 0;
        long long have = bytesOnDiskLocked();
        if (budget_ > 0 && have > budget_) {
            const long long now = nowMs();
            auto lastUse = [&](const Entry *en) { return std::max(en->finishedAtMs, en->servedAtMs); };
            std::vector<const Entry *> cands;
            for (const auto &[k, en] : entries_) {
                if (!(en.status == "done" || en.status == "error") || k == keep) continue;
                if (en.servedAtMs > 0 && now - en.servedAtMs < kServeGuardMs) continue;
                if (en.status == "error" && en.lastError == "interrupted" && en.finishedAtMs > 0 &&
                    now - en.finishedAtMs < kServeGuardMs) continue;
                cands.push_back(&en);
            }
            std::sort(cands.begin(), cands.end(),
                      [&](const Entry *a, const Entry *b) { return lastUse(a) < lastUse(b); });
            std::vector<std::string> gone;
            for (const Entry *en : cands) {
                if (have <= budget_) break;
                const auto path = std::filesystem::path(dir_) / en->file;
                std::error_code ec;
                long long size = en->status == "done" ? en->bytes : 0;
                if (en->status != "done") {
                    const auto sz = std::filesystem::file_size(path, ec);
                    size = ec ? 0 : static_cast<long long>(sz);
                }
                if (!dryRun && !en->file.empty()) {
                    std::filesystem::remove(path, ec);
                    if (std::filesystem::exists(path, ec)) continue;   // in use — leave it, retry later
                }
                gone.push_back(en->key);
                evicted.push_back(en->key);
                freed += size;
                have -= size;
            }
            if (!dryRun) {
                for (const auto &k : gone) entries_.erase(k);
                if (!gone.empty()) persistLocked();
            }
        }
        return nlohmann::json{{"evicted", evicted}, {"freedBytes", freed}, {"bytes", have},
                              {"budgetBytes", budget_}, {"dryRun", dryRun}};
    }

    static long long nowMs() {
        return std::chrono::duration_cast<std::chrono::milliseconds>(
                   std::chrono::system_clock::now().time_since_epoch()).count();
    }

    static nlohmann::json toJson(const Entry &en) {
        return nlohmann::json{
            {"key", en.key}, {"id", en.id}, {"s", en.s}, {"e", en.e}, {"title", en.title},
            {"source", en.source}, {"file", en.file}, {"status", en.status},
            {"bytes", en.bytes}, {"total", en.total}, {"finishedAtMs", en.finishedAtMs},
            {"servedAtMs", en.servedAtMs},
            {"src", en.src}, {"etag", en.etag}, {"lastModified", en.lastModified}, {"failures", en.failures},
            {"lastError", en.lastError}, {"lastHttpStatus", en.lastHttpStatus}, {"retryAtMs", retryAtMs(en)},
            {"progress", en.total > 0 ? static_cast<double>(en.bytes) / static_cast<double>(en.total) : 0.0}};
    }

    void persist() { std::lock_guard<std::mutex> lk(m_); persistLocked(); }
    void persistLocked() {
        // Atomic write + one-deep backup (#13): write a temp file, rotate the prior good manifest to
        // .bak, then rename temp into place. A crash mid-write can never truncate the live manifest, and
        // load() can fall back to .bak — losing the whole download history to a torn write was the risk.
        nlohmann::json arr = nlohmann::json::array();
        for (auto &[k, en] : entries_) arr.push_back(toJson(en));
        const std::string path = (std::filesystem::path(dir_) / "manifest.json").string();
        const std::string tmp = path + ".tmp";
        {
            std::ofstream f(tmp, std::ios::binary);
            if (!f) return;
            f << arr.dump();
            // Close and check before the rotation below touches .bak. `if (!f)` only proves the file
            // opened; a write truncated by a full disk would otherwise be promoted to the live
            // manifest AND evict the last good copy from .bak, taking both recovery paths at once.
            f.close();
            if (!f.good()) {
                std::error_code rm;
                std::filesystem::remove(tmp, rm);
                return;
            }
        }
        std::error_code ec;
        std::filesystem::rename(path, path + ".bak", ec);   // rotate prior good (no-op on first write)
        std::filesystem::rename(tmp, path, ec);
        if (ec) std::filesystem::remove(tmp, ec);           // rename failed → don't leave the temp behind
    }
    void load() {
        auto readArr = [](const std::string &p) -> nlohmann::json {
            std::ifstream f(p, std::ios::binary);
            if (!f) return nlohmann::json();
            nlohmann::json a = nlohmann::json::parse(f, nullptr, false);
            return (a.is_discarded() || !a.is_array()) ? nlohmann::json() : a;
        };
        const std::string path = (std::filesystem::path(dir_) / "manifest.json").string();
        nlohmann::json arr = readArr(path);
        if (!arr.is_array()) arr = readArr(path + ".bak");   // primary missing/corrupt → recover from backup
        if (!arr.is_array()) return;
        for (const auto &j : arr) {
            if (!j.is_object()) continue;
            Entry en;
            en.key = j.value("key", std::string());
            en.id = j.value("id", std::string());
            en.s = j.value("s", 0); en.e = j.value("e", 0);
            en.title = j.value("title", std::string());
            en.source = j.value("source", std::string());
            en.file = j.value("file", std::string());
            en.status = j.value("status", std::string());
            en.bytes = j.value("bytes", 0LL); en.total = j.value("total", 0LL);
            en.finishedAtMs = j.value("finishedAtMs", 0LL);
            en.servedAtMs = j.value("servedAtMs", 0LL);
            en.src = j.value("src", std::string());
            en.etag = j.value("etag", std::string());
            en.lastModified = j.value("lastModified", std::string());
            en.failures = j.value("failures", 0);
            en.lastError = j.value("lastError", std::string());
            en.lastHttpStatus = j.value("lastHttpStatus", 0);
            if (en.key.empty()) continue;
            // A "downloading" entry from a previous run never finished — treat as error on reload.
            // So is a "queued" one: the queue is runtime-only (it holds the URL and headers, which are
            // never written down — they are late-bound and expire), so after a restart nothing would
            // ever drain it, while start() kept answering "already queued" for that key. The download
            // silently never happened; as "error" it is resumable by the next start()/retry.
            if (en.status == "pausing") en.status = "paused";
            if (en.status == "downloading" || en.status == "queued") {
                en.status = "error";
                en.lastError = "interrupted";
                en.lastHttpStatus = 0;
                std::error_code ec;
                const auto onDisk = std::filesystem::file_size(std::filesystem::path(dir_) / en.file, ec);
                en.bytes = ec ? 0 : static_cast<long long>(onDisk);
                // A zero-byte job can restart and a validated partial can resume. Old, unvalidated
                // bytes cannot be appended safely; keep their original eviction priority.
                if (en.bytes == 0 || (!en.src.empty() && (!en.etag.empty() || !en.lastModified.empty())))
                    en.finishedAtMs = nowMs();
            }
            entries_[en.key] = en;
        }
    }

    std::string doneFileLocked(const std::string &k) {
        auto it = entries_.find(k);
        if (it == entries_.end() || it->second.status != "done" || it->second.file.empty()) return {};
        std::error_code ec;
        if (!std::filesystem::exists(std::filesystem::path(dir_) / it->second.file, ec)) {
            entries_.erase(it);
            persistLocked();
            return {};
        }
        return it->second.file;
    }
    void touchLocked(const std::string &k) {
        auto it = entries_.find(k);
        if (it == entries_.end()) return;
        const long long now = nowMs();
        const bool write = now - it->second.servedAtMs >= 60 * 1000;
        it->second.servedAtMs = now;
        if (write) persistLocked();
    }

    // Identity of a source URL's path (Entry::src). FNV-1a 64: stable across builds and platforms,
    // unlike std::hash, because it is compared with what an earlier gateway persisted.
    static std::string srcId(const std::string &path) {
        unsigned long long h = 1469598103934665603ULL;
        for (unsigned char c : path) { h ^= c; h *= 1099511628211ULL; }
        char buf[17];
        std::snprintf(buf, sizeof buf, "%016llx", h);
        return buf;
    }
    static long long contentLength(const httplib::Response &resp) {
        auto it = resp.headers.find("Content-Length");
        if (it == resp.headers.end()) return -1;
        try { return std::stoll(it->second); } catch (...) { return -1; }
    }
    // "bytes 629145600-1073741823/1073741824" -> from, size ("/*" = size unknown: -1).
    static bool parseContentRange(const std::string &v, long long &from, long long &size) {
        if (v.rfind("bytes ", 0) != 0) return false;
        const auto dash = v.find('-', 6), slash = v.find('/', 6);
        if (dash == std::string::npos || slash == std::string::npos || dash > slash) return false;
        try {
            from = std::stoll(v.substr(6, dash - 6));
            const std::string t = v.substr(slash + 1);
            size = t == "*" ? -1 : std::stoll(t);
        } catch (...) {
            return false;
        }
        return from >= 0;
    }

    static bool splitUrl(const std::string &url, std::string &base, std::string &path) {
        const auto schemeEnd = url.find("://");
        if (schemeEnd == std::string::npos) return false;
        const auto authEnd = url.find_first_of("/?#", schemeEnd + 3);
        base = (authEnd == std::string::npos) ? url : url.substr(0, authEnd);
        path = (authEnd == std::string::npos) ? "/" : url.substr(authEnd);
        if (path.empty() || path.front() != '/') path = "/" + path;
        return true;
    }
    static std::string extOf(const std::string &path) {
        auto q = path.find_first_of("?#");
        std::string p = q == std::string::npos ? path : path.substr(0, q);
        auto dot = p.find_last_of('.');
        auto slash = p.find_last_of('/');
        if (dot != std::string::npos && (slash == std::string::npos || dot > slash) && p.size() - dot <= 5)
            return p.substr(dot);
        return ".mp4";
    }
    // Files this directory serves that are NOT downloads: the OTA package + its manifest (see the
    // note in reconcile). Matched by shape, not by a hardcoded name, so a second ABI (ump64.apk) or a
    // renamed channel keeps working: "ump" + digits/letters, ending in .apk or .json.
    static bool isPublishedPayload(const std::string &name) {
        if (name.rfind("ump", 0) != 0) return false;
        const auto dot = name.find_last_of('.');
        if (dot == std::string::npos) return false;
        const std::string ext = name.substr(dot);
        return ext == ".apk" || ext == ".json";
    }
    static std::string sanitize(const std::string &s) {
        std::string out;
        for (unsigned char c : s) out += std::isalnum(c) ? static_cast<char>(c) : '_';
        return out;
    }

    std::string dir_;
    mutable std::mutex m_;
    std::map<std::string, Entry> entries_;
    std::set<std::string> m_cancelled;   // keys whose in-flight download the worker should abort
    int activeCount_ = 0;                // workers currently downloading (guarded by m_)
    int maxActive_ = 2;                  // UMP_DL_MAX_ACTIVE: cap concurrent downloads (#6)
    int maxRetries_ = 3;                 // UMP_DL_RETRIES: transient-failure retries per download (#7)
    bool immutable_ = false;             // setImmutableSources: resume a partial on the URL alone
    std::deque<std::string> queue_;      // FIFO of queued keys waiting for a free slot (#6)
    long long budget_ = 0;               // bytes; 0 = never evict (the user's downloads)
    std::atomic<long long> rateBps_{0};  // bytes/s per transfer; 0 = unlimited
    OnDone onDone_;
    std::atomic<bool> stopping_{false};  // set by shutdown(): every worker winds down, nothing new starts
    std::atomic<int> workers_{0};        // run() threads spawned and not yet left (shutdown() waits for them)
    std::map<std::string, httplib::Client *> byKey_;
    std::set<std::string> m_pausing;
    std::mutex clientsMu_;               // guards clients_ only (never taken with m_ held, nor m_ with it)
    std::set<httplib::Client *> clients_;   // clients of requests in flight, for shutdown()'s stop()
    static constexpr long long kServeGuardMs = 6LL * 3600 * 1000;   // longer than any episode + pause
    static constexpr int kMaxFailures = 3;                          // gaveUp: failed transfers in a row…
    static constexpr long long kGiveUpMs = 24LL * 3600 * 1000;      // …then at most one more try a day
};

// Offline download manager (see the top of this file). A handle on a shared core: its destructor stops
// the transfers and returns within ~2 s; a worker still blocked inside httplib keeps the core alive
// until it returns and then leaves without touching anything else.
class DownloadManager {
public:
    using Entry = DownloadManagerCore::Entry;
    using OnDone = DownloadManagerCore::OnDone;

    explicit DownloadManager(std::string dir) : core_(std::make_shared<DownloadManagerCore>(std::move(dir))) {}
    ~DownloadManager() { core_->shutdown(); }
    DownloadManager(const DownloadManager &) = delete;
    DownloadManager &operator=(const DownloadManager &) = delete;

    static std::string key(const std::string &id, int s, int e) { return DownloadManagerCore::key(id, s, e); }

    std::string dir() const { return core_->dir(); }
    void setMaxActive(int n) { core_->setMaxActive(n); }
    void setMaxRetries(int n) { core_->setMaxRetries(n); }
    void setImmutableSources(bool on) { core_->setImmutableSources(on); }
    void setRateLimit(long long bytesPerSec) { core_->setRateLimit(bytesPerSec); }
    void setBudget(long long bytes) { core_->setBudget(bytes); }
    long long budget() const { return core_->budget(); }
    long long rateLimit() const { return core_->rateLimit(); }
    void setOnDone(OnDone cb) { core_->setOnDone(std::move(cb)); }
    std::string doneFile(const std::string &k) { return core_->doneFile(k); }
    std::string claim(const std::string &k) { return core_->claim(k); }
    bool gaveUp(const std::string &k) const { return core_->gaveUp(k); }
    void prioritizeQueued(const std::string &k) { core_->prioritizeQueued(k); }
    std::string statusOf(const std::string &k) const { return core_->statusOf(k); }
    long long bytesOnDisk() const { return core_->bytesOnDisk(); }
    long long freeBytes() const { return core_->freeBytes(); }
    nlohmann::json prune(const std::string &keep, bool dryRun) { return core_->prune(keep, dryRun); }
    void touch(const std::string &k) { core_->touch(k); }
    bool start(const std::string &k, const std::string &id, int s, int e, const std::string &title,
               const std::string &source, const std::string &url, const HttpHeaders &headers) {
        return core_->start(k, id, s, e, title, source, url, headers);
    }
    long long partialBytes(const std::string &k) const { return core_->partialBytes(k); }
    nlohmann::json list() { return core_->list(); }
    std::optional<nlohmann::json> tryList() { return core_->tryList(); }
    void pause(const std::string &key) { core_->pause(key); }
    nlohmann::json reconcile(bool dryRun) { return core_->reconcile(dryRun); }
    void remove(const std::string &k) { core_->remove(k); }

private:
    std::shared_ptr<DownloadManagerCore> core_;
};

} // namespace ump
