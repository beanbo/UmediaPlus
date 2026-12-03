#pragma once
// WHERE THE CREDITS BEGIN: the gateway looks at the tail of an episode once and remembers the moment the
// picture cuts to the end credits, so the television can offer the next episode RIGHT THEN instead of a
// fixed 15 s before the end of the file (the credits on these rips run 35-45 s — the old card came up
// half a minute after the story was over, or the user was already reaching for the remote).
//
// The looking is done by tools/detect_credits.py (a picture heuristic: the run of black frames and
// white-on-black text cards that ends the file). This class is the bookkeeping around it, on the same
// pattern as PrepareManager: a manifest that survives restarts, a queue, ONE analysis at a time, an
// injected runner so tests never spawn a process, and idempotent requests so the player may ask on
// every play without piling work up.
//
// Two answers are served, and the client treats them differently:
//   * ANALYSED — this very file was looked at: {startMs, durationMs, fromEndMs}. The player uses
//     startMs when its own duration agrees with durationMs (same file), fromEndMs otherwise;
//   * ESTIMATED — this episode is not analysed (yet) but at least two others of the same show are, and
//     their credits sit at a consistent distance from the end (measured: ±1.5 s across a season of the
//     same rip group). {fromEndMs, estimated:true, samples}. Good enough for a card; nothing that
//     jumps on its own may rely on it.
//
// DETECTOR VERSIONS. Every answer line of the detector ends in `v=<n>` (absent = 1, the first release).
// v2 (2026-09-23) looks for text at 480x270 and requires it to sit on black: v1 missed small grey type
// (Apple TV+ cards on «Бункер») and took lamp-lit dark scenes for credits, so its "none" answers are
// not trustworthy. A "none" from a detector older than kFinalNoneVersion is therefore analysed AGAIN,
// exactly once (upgradeTried) — the next play re-queues it, and an installation still running an old
// script cannot turn that into a loop. v2 also reports `trail=<s>`: how much picture follows the end of
// the credits roll (a post-credits scene). It rides along as `trailingMs`, so the player can keep its
// card but refuse to jump on its own past a scene the viewer has not seen yet.
#include <algorithm>
#include <atomic>
#include <chrono>
#include <deque>
#include <filesystem>
#include <fstream>
#include <functional>
#include <cmath>
#include <map>
#include <mutex>
#include <sstream>
#include <string>
#include <thread>
#include <vector>

#include <nlohmann/json.hpp>

#include "AtomicFile.h"

namespace ump {

class CreditsIndex {
public:
    // A "none" from a detector older than this is re-analysed once (see the header note).
    static constexpr int kFinalNoneVersion = 2;

    struct Entry {
        std::string key, id, status, error;   // status: queued | running | ready | none | error
        int s = 0, e = 0;
        long long startMs = 0, durationMs = 0, fromEndMs = 0;
        double confidence = 0.0;
        long long analysedAtMs = 0;
        int attempts = 0;
        int version = 1;               // detector version of the answer (absent in the manifest = 1)
        long long trailingMs = 0;      // picture after the credits roll (ready only; 0 = none or not reported)
        bool upgradeTried = false;     // an old detector's "none" was already queued again once
    };
    struct Result {
        bool ok = false;        // the analyser ran to completion (found or not)
        bool found = false;
        long long startMs = 0, durationMs = 0;
        double confidence = 0.0;
        std::string error;
        int version = 1;        // `v=` of the answer line; a line without one came from detector v1
        long long trailingMs = 0;
    };

    // One line of tools/detect_credits.py's stdout. True when it is an ANSWER (and `r` holds it):
    //   credits <startMs> <durationMs> <fromEndMs> conf=.. text=.. len=.. hard=.. trail=<s> v=<n>
    //   none <durationMs> reason=<why> v=<n>
    // New tokens only ever go at the end of a line and are matched by name, so an older detector (no
    // trail=, no v=) and a newer one (more key=value tokens) both parse. `progress` lines and stderr
    // chatter are not answers (false, `r` untouched).
    static bool parseDetectorLine(const std::string &line, Result &r) {
        std::istringstream is(line);
        std::string tag;
        is >> tag;
        if (tag != "credits" && tag != "none") return false;
        Result out;
        auto keyed = [&out](const std::string &tok) {
            try {
                if (tok.rfind("conf=", 0) == 0) { out.confidence = std::stod(tok.substr(5)); return true; }
                if (tok.rfind("trail=", 0) == 0) {
                    const double sec = std::stod(tok.substr(6));
                    out.trailingMs = (std::isfinite(sec) && sec > 0) ? std::llround(sec * 1000.0) : 0;
                    return true;
                }
                if (tok.rfind("v=", 0) == 0) { out.version = std::max(1, std::stoi(tok.substr(2))); return true; }
            } catch (...) {
                return true;   // a malformed known token: ignore its value, it is still not a reason
            }
            return false;
        };
        if (tag == "credits") {
            long long st = 0, du = 0;
            if (!(is >> st >> du)) return false;
            out.found = true; out.startMs = st; out.durationMs = du;
        } else {
            long long du = 0;
            if (!(is >> du)) return false;
            out.found = false; out.durationMs = du;
        }
        for (std::string tok; is >> tok;) {
            if (keyed(tok)) continue;
            // `none`: the first free token is the reason ("reason=no-credits-run"), kept whole as before.
            if (tag == "none" && out.error.empty()) out.error = tok;
        }
        r = out;
        return true;
    }

    // Where the credits begin on a timeline `durationMs` long, from an ANALYSED answer, or -1. The
    // player's own rule (PlayerScreen.qml creditsAtFor), for callers that only have a stored duration
    // (a history row): the measured start when the durations agree within 2.5 s — the same file — else
    // the distance from the end; and never in the first half, where it would be a wrong file, not a cut.
    static long long creditsAt(long long startMs, long long analysedDurationMs, long long fromEndMs,
                               long long durationMs) {
        if (durationMs <= 0) return -1;
        long long at = -1;
        if (analysedDurationMs > 0 && startMs > 0 && std::llabs(analysedDurationMs - durationMs) <= 2500)
            at = startMs;
        else if (fromEndMs > 0)
            at = durationMs - fromEndMs;
        return (at > 0 && at * 2 >= durationMs) ? at : -1;
    }
    // (key, source, ua, referer) -> Result. `source` is a local path or a URL; empty means "find the
    // file yourself" (the production runner looks the key up in the prepared-copies cache).
    using Runner = std::function<Result(const std::string &, const std::string &, const std::string &,
                                        const std::string &)>;

    CreditsIndex(std::string manifest, Runner runner)
        : manifest_(std::move(manifest)), runner_(std::move(runner)) {
        std::error_code ec;
        std::filesystem::create_directories(std::filesystem::path(manifest_).parent_path(), ec);
        load();
    }

    ~CreditsIndex() {
        stopping_.store(true);
        for (int i = 0; i < 50 && active_.load() > 0; ++i)
            std::this_thread::sleep_for(std::chrono::milliseconds(20));
    }

    // The show a key belongs to: everything before the first '|' ("umedia:6062|8|10" -> "umedia:6062").
    static std::string seriesOf(const std::string &key) {
        const size_t p = key.find('|');
        return p == std::string::npos ? key : key.substr(0, p);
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

    // Would request() queue an analysis for k right now? (/api/credits asks before it spends a resolve
    // on finding the source.) Nothing known yet, a failure with retries left, or an old detector's
    // "none" that was not re-examined yet.
    bool wantsAnalysis(const std::string &k) {
        std::lock_guard<std::mutex> lk(m_);
        auto it = entries_.find(k);
        return it == entries_.end() || wantsAnalysisLocked(it->second);
    }

    // Ask for an analysis. Idempotent: queued/running/ready are left alone, and so is "none" — unless it
    // came from a detector older than kFinalNoneVersion, which is re-analysed once; "error" is retried up
    // to three times (a gateway restart mid-analysis marks the entry failed through no fault of the file).
    bool request(const std::string &k, const std::string &id, int s, int e,
                 const std::string &source, const std::string &ua, const std::string &referer) {
        if (k.empty()) return false;
        {
            std::lock_guard<std::mutex> lk(m_);
            if (stopping_.load()) return false;
            auto it = entries_.find(k);
            const bool had = it != entries_.end();
            if (had && !wantsAnalysisLocked(it->second)) return false;
            // An upgrade re-look is a fresh analysis by a different detector: it gets its own three tries.
            const bool upgrade = had && it->second.status == "none";
            Entry en;
            en.key = k; en.id = id; en.s = s; en.e = e;
            en.status = "queued";
            en.attempts = upgrade ? 1 : (had ? it->second.attempts : 0) + 1;
            en.upgradeTried = upgrade || (had && it->second.upgradeTried);
            entries_[k] = en;
            pending_.push_back(Job{k, source, ua, referer});
            persistLocked();
        }
        pump();
        return true;
    }

    // Forget an answer so it can be analysed again (a re-encoded copy, a changed source).
    void remove(const std::string &k) {
        std::lock_guard<std::mutex> lk(m_);
        auto it = entries_.find(k);
        if (it == entries_.end() || it->second.status == "running") return;
        entries_.erase(it);
        persistLocked();
    }

    // What the player should know about this episode, or null when there is nothing useful yet.
    // Analysed answer first; otherwise the show's estimate (see the header note).
    nlohmann::json creditsFor(const std::string &k) {
        std::lock_guard<std::mutex> lk(m_);
        auto it = entries_.find(k);
        if (it != entries_.end() && it->second.status == "ready") {
            const Entry &en = it->second;
            // trailingMs: picture after the credits roll (a post-credits scene). The player keeps its
            // card but does not auto-advance past more than ~30 s of it. 0 from a v1 answer (not measured;
            // v1 refused anything over 60 s).
            return nlohmann::json{{"startMs", en.startMs}, {"durationMs", en.durationMs},
                                  {"fromEndMs", en.fromEndMs}, {"confidence", en.confidence},
                                  {"trailingMs", en.trailingMs}, {"estimated", false}};
        }
        return estimateLocked(seriesOf(k));
    }

    // creditsAt() for this episode's ANALYSED answer on a timeline `durationMs` long; -1 when the episode
    // is not analysed (an estimate does not count: this feeds "watched" judgements, not a card).
    long long creditsAtFor(const std::string &k, long long durationMs) {
        std::lock_guard<std::mutex> lk(m_);
        auto it = entries_.find(k);
        if (it == entries_.end() || it->second.status != "ready") return -1;
        const Entry &en = it->second;
        return creditsAt(en.startMs, en.durationMs, en.fromEndMs, durationMs);
    }

    // {status, credits?} — the /api/credits body.
    nlohmann::json describe(const std::string &k) {
        nlohmann::json out{{"status", statusOf(k)}};
        if (nlohmann::json c = creditsFor(k); !c.is_null()) out["credits"] = std::move(c);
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

    static bool wantsAnalysisLocked(const Entry &en) {
        const std::string &st = en.status;
        if (st == "queued" || st == "running" || st == "ready") return false;
        if (st == "none") return en.version < kFinalNoneVersion && !en.upgradeTried;
        if (st == "error") return en.attempts < 3;
        return true;   // unknown status in a hand-edited manifest: look again
    }

    // Median distance-from-end over the show's analysed episodes, when at least two agree within 8 s of
    // it. One episode proves nothing (a special, a finale with a long tag); disagreement means the rip
    // group changed mid-season and the number would be a coin toss.
    nlohmann::json estimateLocked(const std::string &series) const {
        std::vector<long long> v;
        for (const auto &kv : entries_)
            if (kv.second.status == "ready" && seriesOf(kv.first) == series) v.push_back(kv.second.fromEndMs);
        if (v.size() < 2) return nullptr;
        std::sort(v.begin(), v.end());
        const long long med = v[v.size() / 2];
        std::vector<long long> close;
        for (long long x : v) if (std::llabs(x - med) <= 8000) close.push_back(x);
        if (close.size() < 2 || close.size() * 2 < v.size()) return nullptr;
        return nlohmann::json{{"fromEndMs", close[close.size() / 2]}, {"estimated", true},
                              {"samples", static_cast<int>(close.size())}};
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
        Result r;
        try {
            r = runner_(job.key, job.source, job.ua, job.referer);
        } catch (...) {
            r.ok = false; r.error = "analyser threw";
        }
        {
            std::lock_guard<std::mutex> lk(m_);
            auto it = entries_.find(job.key);
            if (it != entries_.end()) {
                Entry &en = it->second;
                if (r.ok && r.found && r.durationMs > 0 && r.startMs > 0 && r.startMs < r.durationMs) {
                    en.status = "ready";
                    en.startMs = r.startMs; en.durationMs = r.durationMs;
                    en.fromEndMs = r.durationMs - r.startMs;
                    en.confidence = r.confidence;
                    en.version = std::max(1, r.version);
                    en.trailingMs = std::max(0LL, r.trailingMs);
                    en.analysedAtMs = nowMs();
                    en.error.clear();
                } else if (r.ok) {
                    en.status = "none";            // looked, found no credits — final (for this detector version)
                    en.durationMs = r.durationMs;
                    en.version = std::max(1, r.version);
                    en.trailingMs = 0;
                    en.analysedAtMs = nowMs();
                    en.error = r.error;
                } else {
                    en.status = "error";
                    en.error = r.error.empty() ? "analysis failed" : r.error;
                }
            }
            persistLocked();
        }
        active_.fetch_sub(1);
        pump();
    }

    static long long nowMs() {
        return std::chrono::duration_cast<std::chrono::milliseconds>(
                   std::chrono::system_clock::now().time_since_epoch()).count();
    }

    static nlohmann::json toJson(const Entry &en) {
        return nlohmann::json{{"key", en.key}, {"id", en.id}, {"s", en.s}, {"e", en.e},
                              {"status", en.status}, {"startMs", en.startMs}, {"durationMs", en.durationMs},
                              {"fromEndMs", en.fromEndMs}, {"confidence", en.confidence},
                              {"analysedAtMs", en.analysedAtMs}, {"error", en.error}, {"attempts", en.attempts},
                              {"version", en.version}, {"trailingMs", en.trailingMs},
                              {"upgradeTried", en.upgradeTried}};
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
            en.startMs = j.value("startMs", 0LL); en.durationMs = j.value("durationMs", 0LL);
            en.fromEndMs = j.value("fromEndMs", 0LL);
            en.confidence = j.value("confidence", 0.0);
            en.analysedAtMs = j.value("analysedAtMs", 0LL);
            en.error = j.value("error", std::string());
            en.attempts = j.value("attempts", 0);
            // Manifests written before detector versions existed carry none of these: version 1.
            en.version = std::max(1, j.value("version", 1));
            en.trailingMs = std::max(0LL, j.value("trailingMs", 0LL));
            en.upgradeTried = j.value("upgradeTried", false);
            // Nothing survives a restart mid-analysis: the child died with the gateway.
            if (en.status == "running" || en.status == "queued") {
                en.status = "error";
                en.error = "interrupted by a gateway restart";
            }
            entries_[en.key] = en;
        }
    }

    std::string manifest_;
    Runner runner_;
    mutable std::mutex m_;
    std::map<std::string, Entry> entries_;
    std::deque<Job> pending_;
    std::atomic<int> active_{0};
    std::atomic<bool> stopping_{false};
};

} // namespace ump
