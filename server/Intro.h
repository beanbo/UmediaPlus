#pragma once
// WHERE AN EPISODE'S OPENING IS: the title sequence, the distributor's leader, the "previously on" —
// so the television can offer «Пропустить интро» exactly there (and, when the viewer wants, skip it on
// its own) instead of the old fixed rule (a button during the first 90 s that jumped 85 s ahead; on these
// shows the title sequence sits anywhere from 2 to 16 minutes in and lasts 5 s to 2 minutes).
//
// The finding is done by tools/detect_intro.py: every episode is reduced ONCE to a stream of perceptual
// frame hashes (a file per episode in streamDir), and what an episode shares with its SIBLINGS — other
// episodes of the same show that already have a stream — is its opening. This class is the
// bookkeeping, on the pattern of CreditsIndex: a manifest that survives restarts, a queue, ONE job at a
// time, an injected runner so tests never spawn a process, idempotent requests.
//
// What differs from the credits: an answer depends on who else is on this disk. The first episode of a
// show hashed has nobody to compare with and answers "none"; every stream that lands afterwards makes
// the earlier answers better, so an episode is looked at AGAIN whenever a new sibling stream appears,
// until it has been compared with kMaxSiblingsSeen of them (after which another opinion changes
// nothing). Hashing happens only from a LOCAL copy (a prepared H.264 copy, a raw look-ahead copy, a
// download): the whole file is read, and doing that off the CDN would double the traffic the look-ahead
// already spends on the same bytes.
#include <algorithm>
#include <atomic>
#include <cctype>
#include <chrono>
#include <cstdlib>
#include <deque>
#include <filesystem>
#include <fstream>
#include <functional>
#include <map>
#include <mutex>
#include <string>
#include <thread>
#include <utility>
#include <vector>

#include <nlohmann/json.hpp>

#include "AtomicFile.h"

namespace ump {

class IntroIndex {
public:
    static constexpr int kMaxSiblingsSeen = 3;   // compared with this many siblings = final
    static constexpr int kSiblingsPerRun = 6;    // how many siblings one run gets to look at
    static constexpr int kDetectorVersion = 2;   // matches tools/detect_intro.py DETECTOR_VERSION

    struct Entry {
        std::string key, id, status, error;      // status: queued | running | ready | none | error
        int s = 0, e = 0;
        nlohmann::json segments;                 // {intro?, leader?, recap?} as the detector reported them
        int siblings = 0;                        // sibling streams the LAST run compared with
        long long durationMs = 0;
        long long analysedAtMs = 0;
        int attempts = 0;
        int version = 0;                         // detector version of the answer
        bool hashed = false;                     // this episode's stream exists
    };
    struct Result {
        bool ok = false;                         // the detector ran to completion (found or not)
        nlohmann::json segments;                 // object; empty when nothing was found
        int siblings = 0;
        long long durationMs = 0;
        int version = kDetectorVersion;
        std::string error;                       // or the detector's reason when nothing was found
    };

    // One line of tools/detect_intro.py's stdout. True when it is an ANSWER (and `r` holds it):
    //   segments {"intro":{..},"leader":{..},"recap":{..},"siblings":n,"durationMs":..,"v":1}
    //   none {"reason":"..","siblings":n,"durationMs":..,"v":1}
    static bool parseDetectorLine(const std::string &line, Result &r) {
        const size_t sp = line.find(' ');
        if (sp == std::string::npos) return false;
        const std::string tag = line.substr(0, sp);
        if (tag != "segments" && tag != "none") return false;
        const nlohmann::json j = nlohmann::json::parse(line.substr(sp + 1), nullptr, false);
        if (!j.is_object()) return false;
        Result out;
        out.siblings = j.value("siblings", 0);
        out.durationMs = j.value("durationMs", 0LL);
        out.version = std::max(1, j.value("v", 1));
        out.segments = nlohmann::json::object();
        for (const char *k : {"intro", "leader", "recap"})
            if (j.contains(k) && j[k].is_object()) out.segments[k] = j[k];
        if (tag == "none" || out.segments.empty()) {
            out.segments = nlohmann::json::object();
            out.error = j.value("reason", std::string("nothing-shared"));
        }
        r = out;
        return true;
    }

    // (key, source, ua, referer, sibling keys) -> Result. `source` is a local path or empty (= find the
    // file yourself); the runner must not need it when the key's stream already exists.
    using Runner = std::function<Result(const std::string &, const std::string &, const std::string &,
                                        const std::string &, const std::vector<std::string> &)>;

    IntroIndex(std::string manifest, std::string streamDir, Runner runner)
        : manifest_(std::move(manifest)), streamDir_(std::move(streamDir)), runner_(std::move(runner)) {
        std::error_code ec;
        std::filesystem::create_directories(std::filesystem::path(manifest_).parent_path(), ec);
        std::filesystem::create_directories(streamDir_, ec);
        load();
    }

    ~IntroIndex() {
        stopping_.store(true);
        for (int i = 0; i < 50 && active_.load() > 0; ++i)
            std::this_thread::sleep_for(std::chrono::milliseconds(20));
    }

    static std::string seriesOf(const std::string &key) {
        const size_t p = key.find('|');
        return p == std::string::npos ? key : key.substr(0, p);
    }
    // Same rule as the detector's stream_path(): every byte that is not ASCII alphanumeric becomes '_'.
    static std::string sanitize(const std::string &s) {
        std::string out;
        for (unsigned char c : s) out += (c < 0x80 && std::isalnum(c)) ? static_cast<char>(c) : '_';
        return out;
    }
    std::string streamDir() const { return streamDir_; }
    std::string streamPath(const std::string &key) const {
        return (std::filesystem::path(streamDir_) / (sanitize(key) + ".json")).string();
    }
    bool hasStream(const std::string &key) const {
        std::error_code ec;
        return std::filesystem::exists(streamPath(key), ec);
    }

    std::string statusOf(const std::string &k) {
        std::lock_guard<std::mutex> lk(m_);
        auto it = entries_.find(k);
        return it == entries_.end() ? std::string("unknown") : it->second.status;
    }

    int attemptsOf(const std::string &k) {
        std::lock_guard<std::mutex> lk(m_);
        auto it = entries_.find(k);
        return it == entries_.end() ? 0 : it->second.attempts;
    }

    // Would request() queue a run for k right now?
    bool wantsAnalysis(const std::string &k) {
        std::lock_guard<std::mutex> lk(m_);
        auto it = entries_.find(k);
        return it == entries_.end() || wantsRunLocked(it->second);
    }

    // Siblings of `key` whose streams exist, nearest episodes first (same season by episode distance,
    // then by season distance), at most `max`.
    std::vector<std::string> siblingsFor(const std::string &key, int max = kSiblingsPerRun) {
        std::lock_guard<std::mutex> lk(m_);
        return siblingsLocked(key, max);
    }

    // Ask for a run. Idempotent: queued/running are left alone; ready/none are run again only while a
    // new sibling stream can still change the answer (see the header note); error is retried thrice.
    bool request(const std::string &k, const std::string &id, int s, int e,
                 const std::string &source, const std::string &ua, const std::string &referer) {
        if (k.empty()) return false;
        {
            std::lock_guard<std::mutex> lk(m_);
            if (stopping_.load()) return false;
            auto it = entries_.find(k);
            const bool had = it != entries_.end();
            if (had && !wantsRunLocked(it->second)) return false;
            Entry en = had ? it->second : Entry{};
            en.key = k; en.id = id; en.s = s; en.e = e;
            // A run that only re-compares (the stream exists) is not an attempt at hashing a source.
            if (!had || !en.hashed || en.status == "error") en.attempts = (had ? en.attempts : 0) + 1;
            en.status = "queued";
            entries_[k] = en;
            pending_.push_back(Job{k, source, ua, referer});
            persistLocked();
        }
        pump();
        return true;
    }

    void remove(const std::string &k) {
        std::lock_guard<std::mutex> lk(m_);
        auto it = entries_.find(k);
        if (it == entries_.end() || it->second.status == "running") return;
        entries_.erase(it);
        persistLocked();
    }

    // What the player should know: the segments the detector found, or null. `exact` = the title
    // sequence was confirmed by two or more siblings (the only kind the player may skip on its own).
    nlohmann::json introFor(const std::string &k) {
        std::lock_guard<std::mutex> lk(m_);
        auto it = entries_.find(k);
        if (it == entries_.end() || it->second.status != "ready" || !it->second.segments.is_object()
            || it->second.segments.empty())
            return nullptr;
        nlohmann::json out = it->second.segments;
        out["siblings"] = it->second.siblings;
        out["durationMs"] = it->second.durationMs;
        out["exact"] = out.contains("intro") && out["intro"].value("siblings", 0) >= 2;
        return out;
    }

    // {status, intro?} — what /api/credits appends for the opening.
    nlohmann::json describe(const std::string &k) {
        nlohmann::json out{{"status", statusOf(k)}};
        if (nlohmann::json c = introFor(k); !c.is_null()) out["intro"] = std::move(c);
        return out;
    }

    nlohmann::json list() {
        std::lock_guard<std::mutex> lk(m_);
        nlohmann::json arr = nlohmann::json::array();
        for (const auto &kv : entries_) arr.push_back(toJson(kv.second));
        return arr;
    }

private:
    struct Job { std::string key, source, ua, referer; };

    static std::pair<int, int> episodeOf(const std::string &key) {
        // "<series>|<s>|<e>"
        const size_t p2 = key.rfind('|');
        if (p2 == std::string::npos) return {0, 0};
        const size_t p1 = key.rfind('|', p2 - 1);
        if (p1 == std::string::npos) return {0, 0};
        try { return {std::stoi(key.substr(p1 + 1, p2 - p1 - 1)), std::stoi(key.substr(p2 + 1))}; }
        catch (...) { return {0, 0}; }
    }

    std::vector<std::string> siblingsLocked(const std::string &key, int max) const {
        const std::string series = seriesOf(key);
        const auto me = episodeOf(key);
        std::vector<std::pair<long long, std::string>> cands;
        for (const auto &kv : entries_) {
            if (kv.first == key || !kv.second.hashed || seriesOf(kv.first) != series) continue;
            const auto o = episodeOf(kv.first);
            const long long dist = (o.first == me.first) ? std::llabs(o.second - me.second)
                                                         : 1000LL * std::llabs(o.first - me.first) + 100;
            cands.emplace_back(dist, kv.first);
        }
        std::sort(cands.begin(), cands.end());
        std::vector<std::string> out;
        for (const auto &c : cands) { if (static_cast<int>(out.size()) >= max) break; out.push_back(c.second); }
        return out;
    }

    bool wantsRunLocked(const Entry &en) const {
        const std::string &st = en.status;
        if (st == "queued" || st == "running") return false;
        if (st == "error") return en.attempts < 3;
        if (st == "ready" || st == "none") {
            if (!en.hashed) return en.attempts < 3;                      // never got hashed: try again
            const int avail = static_cast<int>(siblingsLocked(en.key, kSiblingsPerRun).size());
            if (en.version < kDetectorVersion && avail > 0) return true; // detector upgraded: cheap re-compare
            if (en.siblings >= kMaxSiblingsSeen) return false;           // another opinion changes nothing
            return avail > en.siblings;                                  // a new sibling stream appeared
        }
        return true;   // unknown status in a hand-edited manifest: look again
    }

    void pump() {
        Job job;
        {
            std::lock_guard<std::mutex> lk(m_);
            if (stopping_.load() || pending_.empty() || active_.load() >= 1) return;   // one at a time
            job = pending_.front();
            pending_.pop_front();
            auto it = entries_.find(job.key);
            if (it == entries_.end()) return;
            it->second.status = "running";
            persistLocked();
            active_.fetch_add(1);
        }
        std::thread([this, job] { work(job); }).detach();
    }

    void work(Job job) {
        std::vector<std::string> sibs;
        {
            std::lock_guard<std::mutex> lk(m_);
            sibs = siblingsLocked(job.key, kSiblingsPerRun);
        }
        Result r;
        try {
            r = runner_(job.key, job.source, job.ua, job.referer, sibs);
        } catch (...) {
            r.ok = false; r.error = "detector threw";
        }
        const bool nowHashed = hasStream(job.key);
        std::vector<std::string> wake;   // siblings that may learn something from this stream
        {
            std::lock_guard<std::mutex> lk(m_);
            auto it = entries_.find(job.key);
            if (it != entries_.end()) {
                Entry &en = it->second;
                en.hashed = nowHashed;
                if (r.ok) {
                    en.status = r.segments.is_object() && !r.segments.empty() ? "ready" : "none";
                    en.segments = r.segments.is_object() ? r.segments : nlohmann::json::object();
                    en.siblings = r.siblings;
                    en.durationMs = r.durationMs > 0 ? r.durationMs : en.durationMs;
                    en.version = std::max(1, r.version);
                    en.analysedAtMs = nowMs();
                    en.error = en.status == "none" ? r.error : std::string();
                } else {
                    en.status = "error";
                    en.error = r.error.empty() ? "analysis failed" : r.error;
                }
            }
            if (nowHashed) {
                const std::string series = seriesOf(job.key);
                for (const auto &kv : entries_)
                    if (kv.first != job.key && seriesOf(kv.first) == series && wantsRunLocked(kv.second))
                        wake.push_back(kv.first);
            }
            persistLocked();
        }
        active_.fetch_sub(1);
        // A new stream on the disk: the show's other episodes get to compare with it (a re-compare is
        // cheap — no decoding — and happens at most kMaxSiblingsSeen times per episode).
        for (const std::string &k : wake) {
            Entry en;
            { std::lock_guard<std::mutex> lk(m_); en = entries_[k]; }
            request(k, en.id, en.s, en.e, "", "", "");
        }
        pump();
    }

    static long long nowMs() {
        return std::chrono::duration_cast<std::chrono::milliseconds>(
                   std::chrono::system_clock::now().time_since_epoch()).count();
    }

    static nlohmann::json toJson(const Entry &en) {
        return nlohmann::json{{"key", en.key}, {"id", en.id}, {"s", en.s}, {"e", en.e},
                              {"status", en.status}, {"segments", en.segments.is_object() ? en.segments : nlohmann::json::object()},
                              {"siblings", en.siblings}, {"durationMs", en.durationMs},
                              {"analysedAtMs", en.analysedAtMs}, {"error", en.error}, {"attempts", en.attempts},
                              {"version", en.version}, {"hashed", en.hashed}};
    }

    void persistLocked() {
        nlohmann::json arr = nlohmann::json::array();
        for (const auto &kv : entries_) arr.push_back(toJson(kv.second));
        ump::writeFileAtomic(manifest_, arr.dump());
    }

    void load() {
        std::ifstream f(manifest_, std::ios::binary);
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
            en.status = j.value("status", std::string());
            en.segments = j.contains("segments") && j["segments"].is_object() ? j["segments"] : nlohmann::json::object();
            en.siblings = j.value("siblings", 0);
            en.durationMs = j.value("durationMs", 0LL);
            en.analysedAtMs = j.value("analysedAtMs", 0LL);
            en.error = j.value("error", std::string());
            en.attempts = j.value("attempts", 0);
            en.version = j.value("version", 0);
            en.hashed = hasStream(en.key);           // the disk is the truth, not the manifest
            if (en.status == "running" || en.status == "queued") {
                en.status = "error";
                en.error = "interrupted by a gateway restart";
            }
            entries_[en.key] = en;
        }
    }

    std::string manifest_, streamDir_;
    Runner runner_;
    mutable std::mutex m_;
    std::map<std::string, Entry> entries_;
    std::deque<Job> pending_;
    std::atomic<int> active_{0};
    std::atomic<bool> stopping_{false};
};

} // namespace ump
