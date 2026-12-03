#pragma once
// Age ratings for catalog titles, from TMDB's per-country certifications through the relay.
//
// WHY (kids-mode plan, 2026-10-28): every one of the 384 titles in the live catalog had an EMPTY `age`
// — umedia publishes no rating and the IMDb datasets carry none — and an empty age reads as "allowed",
// so the parental cap and the kids profile's cap filtered nothing at all. The relay that already
// serves episode names (EpisodeMeta.h) also reaches TMDB's release_dates / content_ratings, which is
// where a rating can actually be had.
//
// WHICH RATING. The household is Russian: the RU certificate wins whenever TMDB has one. Without it,
// the STRICTEST of DE (FSK), US and GB, mapped onto the Russian scale 0/6/12/16/18 — a kids list must
// err towards "ask a grown-up", and FSK in particular is lenient (Zootopia: FSK 0, RU 6+). Other
// countries are ignored rather than guessed at.
//
// NETWORK DISCIPLINE — the same rules EpisodeMeta.h learned the hard way: only TMDB's own answer is
// cached as a fact ("no such title" / "nobody rated it", re-asked after 30 days); a transient failure
// is never written, backs that title off for 10 minutes, and three in a row pause the pass for two.
// One pass per published catalog, paced, so a full catalog (~400 titles, two calls each) takes a
// couple of minutes and never competes with the episode store for the relay's rate budget.
#include "AtomicFile.h"
#include "Tmdb.h"

#include <nlohmann/json.hpp>

#include <algorithm>
#include <atomic>
#include <cctype>
#include <chrono>
#include <condition_variable>
#include <fstream>
#include <functional>
#include <iostream>
#include <map>
#include <mutex>
#include <string>
#include <thread>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

namespace umpgw {

using json = nlohmann::json;

// ---- pure mapping (unit-tested) -----------------------------------------------------------------

namespace agedetail {
inline std::string trimUpper(const std::string &s) {
    size_t b = 0, e = s.size();
    while (b < e && std::isspace(static_cast<unsigned char>(s[b]))) ++b;
    while (e > b && std::isspace(static_cast<unsigned char>(s[e - 1]))) --e;
    std::string out = s.substr(b, e - b);
    for (auto &c : out) c = static_cast<char>(std::toupper(static_cast<unsigned char>(c)));
    return out;
}
// "16+", "16", "12A"… -> the leading number, or -1 when the label does not start with a digit.
inline int leadingNumber(const std::string &s) {
    if (s.empty() || !std::isdigit(static_cast<unsigned char>(s[0]))) return -1;
    int n = 0;
    for (char c : s) { if (!std::isdigit(static_cast<unsigned char>(c))) break; n = n * 10 + (c - '0'); if (n > 99) break; }
    return n;
}
// A number on the Russian scale: 0, 6, 12, 16, 18 — anything in between rounds UP to the next step.
inline int ruStep(int n) {
    if (n < 0) return -1;
    for (int s : {0, 6, 12, 16, 18}) if (n <= s) return s;
    return 18;
}
inline int usAge(const std::string &c) {   // MPAA + the US TV Parental Guidelines
    static const std::map<std::string, int> m{
        {"G", 0}, {"PG", 6}, {"PG-13", 12}, {"R", 18}, {"NC-17", 18},
        {"TV-Y", 0}, {"TV-G", 0}, {"TV-Y7", 6}, {"TV-Y7-FV", 6}, {"TV-PG", 12}, {"TV-14", 16}, {"TV-MA", 18}};
    auto it = m.find(c);
    return it == m.end() ? -1 : it->second;
}
inline int gbAge(const std::string &c) {   // BBFC
    static const std::map<std::string, int> m{
        {"U", 0}, {"UC", 0}, {"PG", 6}, {"12", 12}, {"12A", 12}, {"15", 16}, {"18", 18}, {"R18", 18}};
    auto it = m.find(c);
    return it == m.end() ? -1 : it->second;
}
} // namespace agedetail

// One country's certificate on the Russian scale; -1 when it is not one this code reads.
inline int ageFromCert(const std::string &country, const std::string &cert) {
    const std::string cc = agedetail::trimUpper(country), c = agedetail::trimUpper(cert);
    if (c.empty()) return -1;
    if (cc == "RU" || cc == "DE") return agedetail::ruStep(agedetail::leadingNumber(c));   // "16+" / FSK "16"
    if (cc == "US") return agedetail::usAge(c);
    if (cc == "GB") return agedetail::gbAge(c);
    return -1;
}

struct AgePick {
    int age = -1;            // -1 = no usable rating
    std::string country, cert;
};

// RU when TMDB has it (the strictest RU entry, if a film has several); otherwise the strictest of DE,
// US and GB. Order of `byCountry` does not matter.
inline AgePick pickAge(const std::vector<std::pair<std::string, std::string>> &byCountry) {
    AgePick ru, other;
    for (const auto &[cc, cert] : byCountry) {
        const int a = ageFromCert(cc, cert);
        if (a < 0) continue;
        AgePick &slot = agedetail::trimUpper(cc) == "RU" ? ru : other;
        if (a > slot.age) slot = AgePick{a, agedetail::trimUpper(cc), cert};
    }
    return ru.age >= 0 ? ru : other;
}

// A catalog's own age label — "16+" from a source, an .nfo's <mpaa> ("PG-13", "Rated R", "US:PG",
// "TV-MA", "12A") — on the Russian scale; -1 for "" and anything unrecognised (UNRATED, not "0+").
inline int ageFromLabel(const std::string &label) {
    std::string c = agedetail::trimUpper(label);
    if (c.rfind("RATED ", 0) == 0) c = agedetail::trimUpper(c.substr(6));
    if (c.size() > 3 && c[2] == ':') c = agedetail::trimUpper(c.substr(3));   // "US:PG-13", "RU:16+"
    if (c.empty()) return -1;
    if (std::isdigit(static_cast<unsigned char>(c[0]))) return agedetail::ruStep(agedetail::leadingNumber(c));
    if (const int a = agedetail::usAge(c); a >= 0) return a;
    return agedetail::gbAge(c);
}

// ---- the store ------------------------------------------------------------------------------------

// tconst -> {age, country, cert, at} (age -1 + "none":true = TMDB has no such title / nobody rated it),
// persisted to age_ratings.json next to the other gateway caches. Catalog ids map to tconsts in memory
// (the catalog is re-read every pass), so a read by catalog id is one lookup.
class AgeRatingStore {
public:
    struct Options {
        std::string cachePath;                              // "" = memory only
        long long negativeTtlMs = 30LL * 24 * 3600 * 1000;  // "no such title" / "nobody rated it": ask again after
        long long backoffMs     = 10LL * 60 * 1000;         // a transient failure: leave that title alone this long
        long long pauseMs       = 2LL * 60 * 1000;          // three transients in a row: the relay is down
        int paceMs = 250;                                   // between titles (two relay calls each)
        int persistEvery = 25;                              // write the cache every N fetches during a pass
        std::function<long long()> now;                     // test hook; default = wall clock (epoch ms)
        bool log = true;
    };
    struct Want { std::string id, tc; bool tv = false; };

    AgeRatingStore(Options o, const ump::Tmdb *tmdb) : o_(std::move(o)), tmdb_(tmdb) {
        if (!o_.now)
            o_.now = [] {
                return static_cast<long long>(std::chrono::duration_cast<std::chrono::milliseconds>(
                    std::chrono::system_clock::now().time_since_epoch()).count());
            };
        if (!o_.cachePath.empty()) {
            std::ifstream f(o_.cachePath, std::ios::binary);
            if (f) {
                json j = json::parse(f, nullptr, false);
                if (j.is_object()) cache_ = std::move(j);
                else if (o_.log)
                    std::cerr << "warning: " << o_.cachePath << " is unreadable — age ratings will be re-fetched" << std::endl;
            }
        }
    }
    ~AgeRatingStore() { stop(); }
    AgeRatingStore(const AgeRatingStore &) = delete;
    AgeRatingStore &operator=(const AgeRatingStore &) = delete;

    bool canFetch() const { return tmdb_ && tmdb_->enabled(); }

    // What the published catalog holds right now; called at the start of every pass. Set before start().
    void setSource(std::function<std::vector<Want>()> f) { source_ = std::move(f); }

    // Start the background pass (no-op without a relay). wake() = a new catalog was published.
    void start() {
        if (!canFetch() || !source_ || worker_.joinable()) return;
        worker_ = std::thread([this] { loop(); });
    }
    void wake() {
        { std::lock_guard<std::mutex> lk(mu_); woken_ = true; }
        cv_.notify_all();
    }
    // Stop the pass (the fetch in flight finishes first) and write what we have. Must run before
    // whatever the source callback reads is destroyed.
    void stop() {
        { std::lock_guard<std::mutex> lk(mu_); stopped_ = true; }
        cv_.notify_all();
        if (worker_.joinable()) worker_.join();
        flush();
    }

    // ---- reads (never touch the network) ----

    int ageOfTc(const std::string &tc) const {
        std::lock_guard<std::mutex> lk(mu_);
        return ageOfTcLocked(tc);
    }
    int ageOfId(const std::string &id) const {
        std::lock_guard<std::mutex> lk(mu_);
        auto it = idTc_.find(id);
        return it == idTc_.end() ? -1 : ageOfTcLocked(it->second);
    }
    // {age, country, cert} for a catalog id, or null when nothing is known.
    json ratingOfId(const std::string &id) const {
        std::lock_guard<std::mutex> lk(mu_);
        auto it = idTc_.find(id);
        if (it == idTc_.end()) return nullptr;
        auto c = cache_.find(it->second);
        if (c == cache_.end() || !c->is_object() || c->value("age", -1) < 0) return nullptr;
        return json{{"age", c->value("age", -1)}, {"country", c->value("country", std::string())},
                    {"cert", c->value("cert", std::string())}};
    }
    // Bumped whenever what ageOfId() answers may have changed (a title mapped, a rating stored): the key of
    // the composed /api/catalog answers the gateway remembers (perf 03.11.2026).
    uint64_t revision() const { return revision_.load(std::memory_order_acquire); }
    json stats() const {
        std::lock_guard<std::mutex> lk(mu_);
        int rated = 0, none = 0;
        for (const auto &[k, v] : cache_.items()) { (void)k; (v.is_object() && v.value("age", -1) >= 0) ? ++rated : ++none; }
        return json{{"relay", canFetch()}, {"rated", rated}, {"unrated", none}, {"titles", idTc_.size()},
                    {"fetches", fetches_}, {"failures", failures_}, {"paused", pausedUntil_ > o_.now()},
                    {"lastPassAt", lastPassAt_}};
    }

    // One pass over the source: map ids, fetch what is missing. The worker's body; tests call it
    // directly. Returns how many titles were fetched successfully (a definitive "none" counts).
    int fillOnce() {
        if (!source_) return 0;
        const std::vector<Want> wants = source_();
        {
            std::lock_guard<std::mutex> lk(mu_);
            bool mapped = false;
            for (const auto &w : wants)
                if (!w.id.empty() && !w.tc.empty()) {
                    auto &tc = idTc_[w.id];
                    if (tc != w.tc) { tc = w.tc; mapped = true; }
                }
            if (mapped) revision_.fetch_add(1, std::memory_order_acq_rel);
        }
        int got = 0, sincePersist = 0;
        std::unordered_set<std::string> done;
        for (const auto &w : wants) {
            if (w.tc.empty() || !done.insert(w.tc).second) continue;
            {
                std::lock_guard<std::mutex> lk(mu_);
                if (stopped_ || pausedUntil_ > o_.now()) break;
                if (!needsLocked(w.tc)) continue;
            }
            if (!canFetch()) break;
            const auto r = tmdb_->certifications(w.tc, w.tv);
            {
                std::lock_guard<std::mutex> lk(mu_);
                ++fetches_;
                if (r) {
                    const AgePick p = pickAge(r->byCountry);
                    json e{{"at", o_.now()}, {"age", p.age}};
                    if (p.age >= 0) { e["country"] = p.country; e["cert"] = p.cert; }
                    else e["none"] = true;   // TMDB has no such title, or nobody rated it
                    cache_[w.tc] = std::move(e);
                    revision_.fetch_add(1, std::memory_order_acq_rel);
                    dirty_ = true;
                    consecutiveTransient_ = 0;
                    ++got;
                } else {
                    ++failures_;
                    backoff_[w.tc] = o_.now() + o_.backoffMs;
                    if (++consecutiveTransient_ >= 3) {
                        pausedUntil_ = o_.now() + o_.pauseMs;
                        consecutiveTransient_ = 0;
                        if (o_.log) std::cerr << "warning: age ratings: the TMDB relay failed 3 times in a row — pausing" << std::endl;
                    }
                }
            }
            if (++sincePersist >= o_.persistEvery) { flush(); sincePersist = 0; }
            std::unique_lock<std::mutex> lk(mu_);
            if (cv_.wait_for(lk, std::chrono::milliseconds(std::max(0, o_.paceMs)), [&] { return stopped_; })) break;
        }
        flush();
        { std::lock_guard<std::mutex> lk(mu_); lastPassAt_ = o_.now(); }
        return got;
    }

    bool flush() {
        if (o_.cachePath.empty()) return true;
        std::lock_guard<std::mutex> plk(persistMu_);
        std::string text;
        {
            std::lock_guard<std::mutex> lk(mu_);
            if (!dirty_) return true;
            text = cache_.dump();
            dirty_ = false;
        }
        if (!ump::writeFileAtomic(o_.cachePath, text)) {
            std::lock_guard<std::mutex> lk(mu_);
            dirty_ = true;
            if (o_.log) std::cerr << "warning: could not write " << o_.cachePath << " — age ratings will be re-fetched after a restart" << std::endl;
            return false;
        }
        return true;
    }

private:
    int ageOfTcLocked(const std::string &tc) const {
        auto c = cache_.find(tc);
        return (c == cache_.end() || !c->is_object()) ? -1 : c->value("age", -1);
    }
    bool needsLocked(const std::string &tc) const {
        if (auto b = backoff_.find(tc); b != backoff_.end() && b->second > o_.now()) return false;
        auto c = cache_.find(tc);
        if (c == cache_.end() || !c->is_object()) return true;
        if (c->value("age", -1) >= 0) return false;                       // a rating does not expire
        return o_.now() - c->value("at", 0LL) >= o_.negativeTtlMs;       // "none": ask again after the TTL
    }
    void loop() {
        bool retry = true;   // the first pass runs at once: the catalog is usually published before start()
        for (;;) {
            long fails = 0;
            {
                std::unique_lock<std::mutex> lk(mu_);
                if (!retry) cv_.wait(lk, [&] { return stopped_ || woken_; });
                else cv_.wait_for(lk, std::chrono::milliseconds(retryWaitMs()), [&] { return stopped_ || woken_; });
                if (stopped_) return;
                woken_ = false;
                fails = failures_;
            }
            const int got = fillOnce();
            {
                std::lock_guard<std::mutex> lk(mu_);
                if (stopped_) return;
                retry = failures_ > fails;   // something failed: look again later even without a new catalog
            }
            if (o_.log && (got > 0 || retry))
                std::cout << "Age ratings: catalog pass - " << got << " fetched" << (retry ? ", some failed (will retry)" : "") << std::endl;
        }
    }
    long long retryWaitMs() const {   // caller holds mu_
        if (lastPassAt_ == 0) return 0;
        return std::max(o_.backoffMs, pausedUntil_ - o_.now());
    }

    Options o_;
    const ump::Tmdb *tmdb_ = nullptr;
    std::function<std::vector<Want>()> source_;
    mutable std::mutex mu_;
    std::mutex persistMu_;
    std::condition_variable cv_;
    std::thread worker_;
    json cache_ = json::object();
    std::unordered_map<std::string, std::string> idTc_;
    std::unordered_map<std::string, long long> backoff_;
    std::atomic<uint64_t> revision_{0};
    bool stopped_ = false, woken_ = false, dirty_ = false;
    int consecutiveTransient_ = 0;
    long long pausedUntil_ = 0, lastPassAt_ = 0;
    long fetches_ = 0, failures_ = 0;
};

} // namespace umpgw
