#pragma once
#include "WatchCompletion.h"
// WATCH-HISTORY SYNC: AN OLDER RECORD NEVER REPLACES A NEWER ONE (whats-missing #8).
//
// The gateway is the meeting point of every device's history, and it used to be a blind one: POST
// /api/progress stored whatever arrived, in arrival order. Arrival order is not watch order. The TV
// keeps watching when the PC is off (direct mode) and delivers those saves when the PC comes back; a
// device that was asleep re-sends what it had queued; two devices post the same episode. Any of these
// could put a position from YESTERDAY over one from an hour ago — and the next seed carried the
// rollback back to every device.
//
// PROTOCOL (the client half lives in client-qt/src/ProgressStore.cpp):
//   * Every record carries `updatedMs` — the wall clock (ms since epoch) of the moment THAT position was
//     recorded on the device that watched it. Clients send it on POST; aliases `updatedAtMs` /
//     `updatedAt` are read too. The gateway returns it on every GET /api/progress row it can date.
//   * A stamp counts only from a client that SPEAKS this protocol, which it says with `sentMs` (its
//     clock when it sent the POST) — a field no GET row ever carries. Every APK before this protocol
//     stores the rows it was seeded with whole and posts the stored row back on each save, so it ECHOES
//     the `updatedMs` a GET gave it: frozen at the seed for its whole session, and older than another
//     device's later save — which made the gateway drop every save of that session as "older" (the old
//     client ignores the verdict, so silently) and rank the episode being watched by its previous visit.
//   * POST with a stamp OLDER than the gateway's stored stamp for the same key is NOT applied. The
//     answer is still 200 {"ok":true,"applied":false,"updatedMs":<the gateway's>}: the client's copy
//     was delivered, it simply lost — a 4xx would make the client log it as a rejection, and the next
//     seed hands it the newer record anyway. Equal stamps apply (an idempotent re-send).
//   * POST without a trusted stamp — no stamp, or an old APK's echo without `sentMs` — is stamped with
//     the gateway's clock at arrival. Those clients post live ticks every 5 s while playing, so arrival
//     time IS watch time.
//   * No record is dated after its arrival: a claim in the gateway's future becomes the arrival time
//     (it used to be trusted up to 10 minutes ahead — a phone 8 minutes fast then outranked every other
//     device's save of that episode for 8 minutes, and a clock set to 2037 would make the record
//     impossible to overwrite, ever). A claim from before 2020 (a TV that booted without NTP) is not
//     trusted either. Since every stored stamp is at most its arrival time, a capped claim always
//     applies — no re-post loop. A device whose clock runs BEHIND is not corrected: that needs the
//     client to keep an offset to the gateway's clock (the lost-post path compares its own stamps with
//     the gateway's), and dating its saves by arrival would misorder its offline backlog instead.
//   * Records written before this existed have no stamp: a stamped POST always beats them (nothing
//     proves it older), and they sort after every dated record — every save since the upgrade is dated,
//     so an undated record is older than all of them.
//   * Riding along, outside the merge rule: POST may carry `imdbId` (a title-level fact, kept per id in
//     ProgressImdbIds below; ignored when absent or not a tconst), and a GET row may carry `creditsMs` —
//     where the credits of that episode's analysed file begin on the row's own timeline (Credits.h
//     creditsAt), for the client's "past the credits = watched" rule.
// Deliberately NOT position: seeking back and re-watching are legitimate, "further wins" would make a
// rewatch impossible to save. Deliberately NOT seq: it is a per-store counter; the gateway's and each
// device's are unrelated numbers.
//
// The key is ProgressStore's own (core/ProgressStore.cpp keyOf, mirrored below and pinned by a test),
// so a stamp always belongs to exactly one stored record. Stamps live in their own small file
// (server_progress_stamps.json) because the store's file format belongs to core/.
#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <map>
#include <mutex>
#include <set>
#include <string>
#include <vector>

#include <nlohmann/json.hpp>

#include "AtomicFile.h"
#include "domain.h"

namespace umpgw {

constexpr long long kStampFloorMs = 1577836800000LL;   // 2020-01-01T00:00:00Z

// ump::ProgressStore::keyOf — id:s:e[:dub][:p:profile].
inline std::string progressKey(const std::string &id, int s, int e, const std::string &dub,
                               const std::string &profile) {
    std::string k = id + ":" + std::to_string(s) + ":" + std::to_string(e);
    if (!dub.empty()) k += ":" + dub;
    if (!profile.empty()) k += ":p:" + profile;
    return k;
}

// Whether a POST body comes from a client that speaks the stamp protocol: `sentMs`, which GET never
// emits, so an old APK posting back a seeded row can never carry it.
inline bool speaksStamps(const nlohmann::json &body) {
    if (!body.is_object()) return false;
    auto it = body.find("sentMs");
    return it != body.end() && it->is_number();
}

// The stamp a client claims for this version, 0 when it sends none — or sends one without speaking
// the protocol (an old APK's echo of the gateway's own stamp, see above).
inline long long claimedStamp(const nlohmann::json &body) {
    if (!speaksStamps(body)) return 0;
    for (const char *k : {"updatedMs", "updatedAtMs", "updatedAt"}) {
        auto it = body.find(k);
        if (it == body.end() || !it->is_number()) continue;
        const double v = it->get<double>();
        if (v > 0) return static_cast<long long>(v);
    }
    return 0;
}

// The stamp the gateway records: the claim when it is plausible, else the arrival time. No record may
// be dated after its arrival (see the protocol above).
inline long long effectiveStamp(long long claimed, long long nowMs) {
    if (claimed < kStampFloorMs || claimed > nowMs) return nowMs;
    return claimed;
}

// THE merge rule. `stored` 0 = the gateway has no dated copy of this record.
inline bool acceptIncoming(long long stored, long long incoming) {
    return stored <= 0 || incoming >= stored;
}

class ProgressStamps {
public:
    explicit ProgressStamps(std::string path)
        : path_(std::move(path)), journal_(path_.empty() ? std::string() : path_ + ".journal") { load(); }
    // Folds the journal into the file: a clean stop leaves just the file.
    ~ProgressStamps() {
        std::lock_guard<std::mutex> lk(m_);
        if (journal_.lines() > 0) compactLocked();
    }
    ProgressStamps(const ProgressStamps &) = delete;
    ProgressStamps &operator=(const ProgressStamps &) = delete;

    long long get(const std::string &key) const {
        std::lock_guard<std::mutex> lk(m_);
        auto it = stamps_.find(key);
        return it == stamps_.end() ? 0 : it->second;
    }

    // False when the stamp could not be written: the POST still applied, but after a restart this
    // record would read as undated (and lose its protection) — worth one log line, never a failure.
    // One journal line per stamp (perf 03.11.2026: the whole file was rewritten on every POST /api/progress),
    // folded into the file now and then — see ProgressStore, which does the same for the records.
    bool set(const std::string &key, long long stamp) {
        std::lock_guard<std::mutex> lk(m_);
        stamps_[key] = stamp;
        const long long op = ++ops_;
        if (!journal_.append(nlohmann::json{{"k", key}, {"v", stamp}, {"n", op}}.dump())) return compactLocked();
        if (journal_.lines() >= kCompactEveryLines || std::chrono::steady_clock::now() - lastCompact_ >= kCompactEvery)
            compactLocked();
        return true;
    }

    // ProgressStore::eraseProfile's twin (profile deleted → its history is gone, so are its stamps;
    // a stale stamp would otherwise make a recreated profile's first saves "older" and drop them).
    int eraseProfile(const std::string &profile) {
        if (profile.empty()) return 0;
        const std::string tail = ":p:" + profile;
        std::lock_guard<std::mutex> lk(m_);
        const auto previous = stamps_;
        int n = 0;
        for (auto it = stamps_.begin(); it != stamps_.end();) {
            const std::string &k = it->first;
            if (k.size() >= tail.size() && k.compare(k.size() - tail.size(), tail.size(), tail) == 0) {
                it = stamps_.erase(it);
                ++n;
            } else {
                ++it;
            }
        }
        if (n > 0 && !compactLocked()) { stamps_ = previous; return -1; }
        return n;
    }

    // ProgressStore::renameProfile's twin: a stamp follows its record to `to`, except where `to` kept
    // its own copy (`keepTarget`) — that copy keeps its own stamp. Returns the stamps moved.
    int renameProfile(const std::string &from, const std::string &to, const std::set<std::string> &keepTarget) {
        if (from.empty() || to.empty() || from == to) return 0;
        const std::string tail = ":p:" + from;
        std::lock_guard<std::mutex> lk(m_);
        std::vector<std::pair<std::string, long long>> taken;
        for (auto it = stamps_.begin(); it != stamps_.end();) {
            const std::string &k = it->first;
            if (k.size() >= tail.size() && k.compare(k.size() - tail.size(), tail.size(), tail) == 0) {
                taken.emplace_back(k.substr(0, k.size() - tail.size()) + ":p:" + to, it->second);
                it = stamps_.erase(it);
            } else {
                ++it;
            }
        }
        int n = 0;
        for (const auto &[k, v] : taken) {
            if (keepTarget.count(k)) continue;
            stamps_[k] = v;
            ++n;
        }
        if (!taken.empty()) compactLocked();
        return n;
    }

    // Drop stamps whose record no longer exists (startup housekeeping).
    int retainOnly(const std::set<std::string> &keys) {
        std::lock_guard<std::mutex> lk(m_);
        int n = 0;
        for (auto it = stamps_.begin(); it != stamps_.end();) {
            if (!keys.count(it->first)) { it = stamps_.erase(it); ++n; }
            else ++it;
        }
        if (n > 0) compactLocked();
        return n;
    }

    size_t size() const {
        std::lock_guard<std::mutex> lk(m_);
        return stamps_.size();
    }

private:
    static constexpr size_t kCompactEveryLines = 256;
    static constexpr std::chrono::seconds kCompactEvery{60};
    // The file's note of the last journal op it holds (ProgressStore's "~journalSeq" twin). A gateway from
    // before the journal reads it as one more stamp of a record that does not exist; its startup
    // housekeeping (retainOnly) drops it.
    static constexpr const char *kJournalSeqKey = "~journalSeq";

    void load() {
        long long journalSeq = 0;
        {
            std::ifstream f(path_, std::ios::binary);
            if (f) {
                nlohmann::json j = nlohmann::json::parse(f, nullptr, false);
                if (j.is_object())
                    for (auto it = j.begin(); it != j.end(); ++it) {
                        if (it.key() == kJournalSeqKey) {
                            if (it.value().is_number_integer()) journalSeq = it.value().get<long long>();
                            continue;
                        }
                        if (it.value().is_number() && it.value().get<double>() > 0)
                            stamps_[it.key()] = static_cast<long long>(it.value().get<double>());
                    }
            }
        }
        ops_ = journalSeq;
        // The stamps set since that file was written, in order (a line the process died writing is skipped).
        const std::vector<std::string> lines = journal_.readLines();
        for (const std::string &line : lines) {
            const nlohmann::json j = nlohmann::json::parse(line, nullptr, false);
            if (!j.is_object() || !j.contains("k") || !j["k"].is_string() || !j.contains("v") || !j["v"].is_number()
                || !j.contains("n") || !j["n"].is_number_integer())
                continue;
            const long long n = j["n"].get<long long>();
            if (n <= journalSeq) continue;   // folded into the file already
            ops_ = std::max(ops_, n);
            const double v = j["v"].get<double>();
            if (v > 0) stamps_[j["k"].get<std::string>()] = static_cast<long long>(v);
        }
        if (!lines.empty()) {
            journal_.noteExisting(lines.size());
            compactLocked();
        }
    }
    // The whole file, then the journal emptied — only once the file holding all of it is in place.
    bool compactLocked() {
        lastCompact_ = std::chrono::steady_clock::now();
        if (!persistLocked()) return false;
        journal_.clear();
        return true;
    }
    bool persistLocked() const {
        nlohmann::json j = nlohmann::json::object();
        for (const auto &[k, v] : stamps_) j[k] = v;
        j[kJournalSeqKey] = ops_;
        return ump::writeFileAtomic(path_, j.dump());
    }

    std::string path_;
    mutable std::mutex m_;
    std::map<std::string, long long> stamps_;
    ump::AppendJournal journal_;
    long long ops_ = 0;   // stamps set so far (the journal's line numbers)
    std::chrono::steady_clock::time_point lastCompact_ = std::chrono::steady_clock::now();
};

// The IMDb tconst a client sent with its saves (POST /api/progress "imdbId"), per history id. A fact about
// the TITLE, not about one version of a position, so it sits outside the newest-wins rule: the latest
// valid claim for an id is kept. GET /api/progress uses it only where the gateway's own resolver cannot
// name the title (a search-opened umedia ref whose crawl record is thin) — the resolver's answer is the
// same for every device, a client's is only as good as the title page it came from. Written only when a
// value changes (clients send it with every 5-second tick). Callers validate the tconst.
class ProgressImdbIds {
public:
    explicit ProgressImdbIds(std::string path) : path_(std::move(path)) {
        std::ifstream f(path_, std::ios::binary);
        if (!f) return;
        nlohmann::json j = nlohmann::json::parse(f, nullptr, false);
        if (!j.is_object()) return;
        for (auto it = j.begin(); it != j.end(); ++it)
            if (it.value().is_string() && !it.value().get<std::string>().empty())
                ids_[it.key()] = it.value().get<std::string>();
    }

    std::string get(const std::string &id) const {
        std::lock_guard<std::mutex> lk(m_);
        auto it = ids_.find(id);
        return it == ids_.end() ? std::string() : it->second;
    }

    // True when the stored value changed.
    bool note(const std::string &id, const std::string &tconst) {
        if (id.empty() || tconst.empty()) return false;
        std::lock_guard<std::mutex> lk(m_);
        auto it = ids_.find(id);
        if (it != ids_.end() && it->second == tconst) return false;
        ids_[id] = tconst;
        persistLocked();
        return true;
    }

    // Drop ids no longer in the history (startup housekeeping, like ProgressStamps::retainOnly).
    int retainOnly(const std::set<std::string> &ids) {
        std::lock_guard<std::mutex> lk(m_);
        int n = 0;
        for (auto it = ids_.begin(); it != ids_.end();) {
            if (!ids.count(it->first)) { it = ids_.erase(it); ++n; }
            else ++it;
        }
        if (n > 0) persistLocked();
        return n;
    }

    size_t size() const {
        std::lock_guard<std::mutex> lk(m_);
        return ids_.size();
    }

private:
    bool persistLocked() const {
        nlohmann::json j = nlohmann::json::object();
        for (const auto &[k, v] : ids_) j[k] = v;
        return ump::writeFileAtomic(path_, j.dump());
    }

    std::string path_;
    mutable std::mutex m_;
    std::map<std::string, std::string> ids_;
};

// When each episode / film was last WATCHED TO THE END, per viewer (08.11.2026). The store keeps one position
// per record, so watching a finished film again from the start overwrote "finished" with "11 minutes in": «Форд
// против Феррари», seen whole on 04.11 (8866290 of 9155446), then opened again and closed, read as "only just
// started" to Трой. A finish here is never undone by a later position. Key: profile \x01 id \x01 s \x01 e (no dub:
// a film is finished whatever soundtrack it was watched with). File server_progress_finished.json:
// { key: lastFinishedMs }. Rare writes (once per finish), so the whole file is rewritten each time.
class ProgressFinished {
public:
    explicit ProgressFinished(std::string path) : path_(std::move(path)) {
        std::ifstream f(path_, std::ios::binary);
        if (!f) return;
        nlohmann::json j = nlohmann::json::parse(f, nullptr, false);
        if (!j.is_object()) return;
        for (auto it = j.begin(); it != j.end(); ++it)
            if (it.value().is_number() && it.value().get<double>() > 0)
                at_[it.key()] = static_cast<long long>(it.value().get<double>());
    }

    static std::string key(const std::string &profile, const std::string &id, int s, int e) {
        return profile + '\x01' + id + '\x01' + std::to_string(s) + '\x01' + std::to_string(e);
    }

    // ProgressStore::watchedAt's twin (client-qt/src/ProgressStore.cpp) — keep the two the same: at least half
    // behind you AND what is left within max(3 min, 5 %), or past a known credits start.
    static bool watchedAt(long long positionMs, long long durationMs, long long creditsMs = -1) {
        return ump::watchedAt(positionMs, durationMs, creditsMs);
    }

    long long get(const std::string &profile, const std::string &id, int s, int e) const {
        std::lock_guard<std::mutex> lk(m_);
        auto it = at_.find(key(profile, id, s, e));
        return it == at_.end() ? 0 : it->second;
    }

    // True when the stored value changed (a newer finish, or the first one).
    bool note(const std::string &profile, const std::string &id, int s, int e, long long atMs, bool *durable = nullptr) {
        if (durable) *durable = true;
        if (id.empty() || atMs <= 0) return false;
        std::lock_guard<std::mutex> lk(m_);
        long long &v = at_[key(profile, id, s, e)];
        if (v >= atMs) return false;
        const auto previous = v;
        v = atMs;
        if (persistLocked()) return true;
        if (previous) v = previous;
        else at_.erase(key(profile, id, s, e));
        if (durable) *durable = false;
        return false;
    }

    // Every finish, for GET /api/progress/finished: {profile, id, s, e, finishedMs}, `profile` empty = all.
    nlohmann::json list(const std::string &profile) const {
        std::lock_guard<std::mutex> lk(m_);
        nlohmann::json out = nlohmann::json::array();
        for (const auto &[k, v] : at_) {
            const size_t a = k.find('\x01'), b = k.find('\x01', a + 1), c = k.rfind('\x01');
            if (a == std::string::npos || b == std::string::npos || c <= b) continue;
            const std::string p = k.substr(0, a);
            if (!profile.empty() && p != profile) continue;
            int s = 0, e = 0;
            try { s = std::stoi(k.substr(b + 1, c - b - 1)); e = std::stoi(k.substr(c + 1)); } catch (...) { continue; }
            out.push_back({{"profile", p}, {"id", k.substr(a + 1, b - a - 1)}, {"s", s}, {"e", e}, {"finishedMs", v}});
        }
        return out;
    }

    bool eraseProfile(const std::string &profile) {
        std::lock_guard lock(m_);
        const auto previous = at_;
        const auto prefix = profile + '\x01';
        std::erase_if(at_, [&](const auto &row) { return row.first.starts_with(prefix); });
        if (previous == at_ || persistLocked()) return true;
        at_ = previous;
        return false;
    }

    // /api/progress/rename's twin: every finish of `from` becomes `to`'s (the later one wins where both have it).
    int renameProfile(const std::string &from, const std::string &to) {
        std::lock_guard<std::mutex> lk(m_);
        const std::string pre = from + '\x01';
        int n = 0;
        for (auto it = at_.begin(); it != at_.end();) {
            if (it->first.compare(0, pre.size(), pre) != 0) { ++it; continue; }
            long long &dst = at_[to + '\x01' + it->first.substr(pre.size())];
            dst = std::max(dst, it->second);
            it = at_.erase(it);
            ++n;
        }
        if (n > 0) persistLocked();
        return n;
    }

    size_t size() const {
        std::lock_guard<std::mutex> lk(m_);
        return at_.size();
    }
    uint64_t revision() const { return revision_.load(std::memory_order_acquire); }

private:
    bool persistLocked() const {
        nlohmann::json j = nlohmann::json::object();
        for (const auto &[k, v] : at_) j[k] = v;
        const bool ok = ump::writeFileAtomic(path_, j.dump());
        if (ok) revision_.fetch_add(1, std::memory_order_acq_rel);
        return ok;
    }

    std::string path_;
    mutable std::mutex m_;
    std::map<std::string, long long> at_;
    mutable std::atomic<uint64_t> revision_{0};
};

// Order for GET /api/progress: the most recently WATCHED first. Dated records by their stamp, newest
// first; undated ones (written before stamps existed, so older than every dated one) after them, in the
// store's own seq order. Arrival order (the store's seq) is what this replaces: a direct-mode session
// delivered a day late would otherwise jump to the top of «Продолжить».
inline void sortByRecency(std::vector<ump::ProgressEntry> &rows, const ProgressStamps &stamps) {
    std::vector<std::pair<long long, size_t>> keyed;
    keyed.reserve(rows.size());
    for (size_t i = 0; i < rows.size(); ++i) {
        const auto &r = rows[i];
        keyed.emplace_back(r.updatedMs > 0 ? r.updatedMs : stamps.get(progressKey(r.id, r.s, r.e, r.dub, r.profile)), i);
    }
    std::vector<size_t> order(rows.size());
    for (size_t i = 0; i < order.size(); ++i) order[i] = i;
    std::stable_sort(order.begin(), order.end(), [&](size_t a, size_t b) {
        const long long sa = keyed[a].first, sb = keyed[b].first;
        if ((sa > 0) != (sb > 0)) return sa > 0;            // dated before undated
        if (sa > 0 && sa != sb) return sa > sb;             // newer stamp first
        return rows[a].seq > rows[b].seq;                   // tie / both undated: the store's order
    });
    std::vector<ump::ProgressEntry> out;
    out.reserve(rows.size());
    for (size_t i : order) out.push_back(std::move(rows[i]));
    rows = std::move(out);
}

}  // namespace umpgw
