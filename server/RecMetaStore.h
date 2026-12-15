#pragma once
// Persistent, paced background cache of TMDB recommendation features (server/RecMetaStore.h).
//
// Follows AgeRatings.h's exact network discipline:
//   * Uses the existing UMP_TMDB_RELAY (or configured Tmdb client); silent no-op without one.
//   * Fetches /find/{tconst} + /{movie|tv}/{id}?append_to_response=credits,keywords,recommendations,similar
//     for watched seeds, catalog titles, and top playable series_index titles, paced so it never
//     competes with on-demand episode metadata or cover fetches.
//   * Only definitive TMDB answers are persisted (rec_meta.json next to age_ratings.json); transient
//     failures back off per title (10 min), and three in a row pause the pass for 2 min.
//   * Readers take an immutable shared_ptr<const RecFeatureSnapshot> with O(1) lookup by tconst and
//     by (tv, tmdbId) — zero lock contention and zero network on request threads.
#include "AtomicFile.h"
#include "Tmdb.h"

#include <nlohmann/json.hpp>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <fstream>
#include <functional>
#include <iostream>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

namespace umpgw {

// TMDB uses separate integer ID spaces for movies and TV series (e.g. movie 100 != tv 100).
// Folding (tv, id) into a signed 64-bit key prevents cross-type graph collisions.
inline int64_t tmdbMediaKey(bool tv, int tmdbId) {
    if (tmdbId <= 0) return 0;
    return tv ? -static_cast<int64_t>(tmdbId) : static_cast<int64_t>(tmdbId);
}

struct RecFeatureEntry {
    int tmdbId = 0;
    bool tv = false;
    int collectionId = 0;
    std::string lang;
    std::vector<std::string> genres;
    std::vector<int> keywords;
    std::vector<int> directors;
    std::vector<int> cast;
    std::vector<int> recommendations;   // rank-ordered TMDB ids (same `tv` namespace)
    std::vector<int> similar;           // rank-ordered TMDB ids (same `tv` namespace)

    int64_t mediaKey() const { return tmdbMediaKey(tv, tmdbId); }
    bool valid() const { return tmdbId > 0; }
};

struct RecFeatureSnapshot {
    std::unordered_map<std::string, RecFeatureEntry> byTconst;
    std::unordered_map<int64_t, std::string> keyToTconst;

    const RecFeatureEntry *find(const std::string &tc) const {
        auto it = byTconst.find(tc);
        return it == byTconst.end() ? nullptr : &it->second;
    }
    std::string tconstOf(bool tv, int tmdbId) const {
        auto it = keyToTconst.find(tmdbMediaKey(tv, tmdbId));
        return it == keyToTconst.end() ? std::string() : it->second;
    }
    bool empty() const { return byTconst.empty(); }
};

namespace recmeta_detail {

inline RecFeatureEntry fromJson(const nlohmann::json &j) {
    RecFeatureEntry e;
    if (!j.is_object() || j.value("none", false)) return e;
    e.tmdbId = j.value("tmdb", 0);
    if (e.tmdbId <= 0) return e;
    e.tv = j.value("tv", false);
    e.collectionId = j.value("col", 0);
    e.lang = j.value("lang", std::string());
    if (j.contains("g") && j["g"].is_array())
        for (const auto &x : j["g"]) if (x.is_string()) e.genres.push_back(x.get<std::string>());
    auto readInts = [&](const char *k, std::vector<int> &dst) {
        if (!j.contains(k) || !j[k].is_array()) return;
        for (const auto &x : j[k]) if (x.is_number_integer()) dst.push_back(x.get<int>());
    };
    readInts("kw", e.keywords);
    readInts("dir", e.directors);
    readInts("cast", e.cast);
    readInts("rec", e.recommendations);
    readInts("sim", e.similar);
    return e;
}

inline nlohmann::json toJson(const RecFeatureEntry &e, long long atMs) {
    if (!e.valid()) return nlohmann::json{{"at", atMs}, {"none", true}};
    nlohmann::json j{{"at", atMs}, {"tmdb", e.tmdbId}, {"tv", e.tv}};
    if (e.collectionId > 0) j["col"] = e.collectionId;
    if (!e.lang.empty()) j["lang"] = e.lang;
    if (!e.genres.empty()) j["g"] = e.genres;
    if (!e.keywords.empty()) j["kw"] = e.keywords;
    if (!e.directors.empty()) j["dir"] = e.directors;
    if (!e.cast.empty()) j["cast"] = e.cast;
    if (!e.recommendations.empty()) j["rec"] = e.recommendations;
    if (!e.similar.empty()) j["sim"] = e.similar;
    return j;
}

inline RecFeatureEntry fromTmdb(const ump::Tmdb::RecFeatures &r) {
    RecFeatureEntry e;
    e.tmdbId = r.tmdbId;
    e.tv = r.tv;
    e.collectionId = r.collectionId;
    e.lang = r.originalLanguage;
    e.genres = r.genres;
    e.keywords = r.keywords;
    e.directors = r.directors;
    e.cast = r.cast;
    e.recommendations = r.recommendations;
    e.similar = r.similar;
    return e;
}

}  // namespace recmeta_detail

class RecMetaStore {
public:
    struct Options {
        std::string cachePath;                              // "" = memory only
        long long positiveTtlMs = 30LL * 24 * 3600 * 1000;  // refresh recommendations monthly
        long long negativeTtlMs = 30LL * 24 * 3600 * 1000;  // "not on TMDB": retry after 30 days
        long long backoffMs     = 10LL * 60 * 1000;         // transient failure per title
        long long pauseMs       = 2LL * 60 * 1000;          // 3 transients in a row: pause
        int paceMs = 250;                                   // between titles (2 relay calls each)
        int persistEvery = 20;                              // write cache every N fetches
        std::function<long long()> now;                     // test hook
        bool log = true;
    };
    struct Want {
        std::string tc;
        bool tv = false;
    };

    RecMetaStore(Options o, const ump::Tmdb *tmdb) : o_(std::move(o)), tmdb_(tmdb) {
        if (!o_.now)
            o_.now = [] {
                return static_cast<long long>(std::chrono::duration_cast<std::chrono::milliseconds>(
                    std::chrono::system_clock::now().time_since_epoch()).count());
            };
        if (!o_.cachePath.empty()) {
            std::ifstream f(o_.cachePath, std::ios::binary);
            if (f) {
                nlohmann::json j = nlohmann::json::parse(f, nullptr, false);
                if (j.is_object()) cache_ = std::move(j);
                else if (o_.log)
                    std::cerr << "warning: " << o_.cachePath << " is unreadable — rec metadata will be re-fetched" << std::endl;
            }
        }
        rebuildSnapshotLocked();
    }
    ~RecMetaStore() { stop(); }
    RecMetaStore(const RecMetaStore &) = delete;
    RecMetaStore &operator=(const RecMetaStore &) = delete;

    bool canFetch() const { return tmdb_ && tmdb_->enabled(); }
    void setSource(std::function<std::vector<Want>()> f) { source_ = std::move(f); }

    void start() {
        if (!canFetch() || !source_ || worker_.joinable()) return;
        worker_ = std::thread([this] { loop(); });
    }
    void wake() {
        { std::lock_guard<std::mutex> lk(mu_); woken_ = true; }
        cv_.notify_all();
    }
    void stop() {
        { std::lock_guard<std::mutex> lk(mu_); stopped_ = true; }
        cv_.notify_all();
        if (worker_.joinable()) worker_.join();
        flush();
    }

    // ---- reads (lock-minimal, never touch the network) ----
    std::shared_ptr<const RecFeatureSnapshot> snapshot() const {
        std::lock_guard<std::mutex> lk(mu_);
        return snap_;
    }
    uint64_t revision() const { return revision_.load(std::memory_order_acquire); }

    nlohmann::json stats() const {
        std::lock_guard<std::mutex> lk(mu_);
        int enriched = 0, missing = 0;
        for (const auto &[k, v] : cache_.items()) {
            (void)k;
            if (v.is_object() && v.value("tmdb", 0) > 0) ++enriched;
            else ++missing;
        }
        return nlohmann::json{
            {"relay", canFetch()}, {"enriched", enriched}, {"missing", missing},
            {"fetches", fetches_}, {"failures", failures_},
            {"paused", pausedUntil_ > o_.now()}, {"lastPassAt", lastPassAt_}
        };
    }

    // Direct write for unit tests.
    void put(const std::string &tc, const RecFeatureEntry &e) {
        if (tc.empty()) return;
        std::lock_guard<std::mutex> lk(mu_);
        cache_[tc] = recmeta_detail::toJson(e, o_.now());
        rebuildSnapshotLocked();
        revision_.fetch_add(1, std::memory_order_acq_rel);
        dirty_ = true;
    }

    int fillOnce() {
        if (!source_) return 0;
        const std::vector<Want> wants = source_();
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
            const auto r = tmdb_->recFeatures(w.tc, w.tv);
            {
                std::lock_guard<std::mutex> lk(mu_);
                ++fetches_;
                if (r) {
                    const RecFeatureEntry e = recmeta_detail::fromTmdb(*r);
                    cache_[w.tc] = recmeta_detail::toJson(e, o_.now());
                    dirty_ = true;
                    consecutiveTransient_ = 0;
                    ++got;
                    // Rebuild snapshot incrementally every batch (or immediately when small) so live
                    // recommendations pick up new TMDB signals as soon as they arrive.
                    if (got <= 20 || got % 10 == 0) {
                        rebuildSnapshotLocked();
                        revision_.fetch_add(1, std::memory_order_acq_rel);
                    }
                } else {
                    ++failures_;
                    backoff_[w.tc] = o_.now() + o_.backoffMs;
                    if (++consecutiveTransient_ >= 3) {
                        pausedUntil_ = o_.now() + o_.pauseMs;
                        consecutiveTransient_ = 0;
                        if (o_.log)
                            std::cerr << "warning: rec meta: the TMDB relay failed 3 times in a row — pausing" << std::endl;
                    }
                }
            }
            if (++sincePersist >= o_.persistEvery) { flush(); sincePersist = 0; }
            std::unique_lock<std::mutex> lk(mu_);
            if (cv_.wait_for(lk, std::chrono::milliseconds(std::max(0, o_.paceMs)), [&] { return stopped_; })) break;
        }
        if (got > 0) {
            std::lock_guard<std::mutex> lk(mu_);
            rebuildSnapshotLocked();
            revision_.fetch_add(1, std::memory_order_acq_rel);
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
            if (o_.log)
                std::cerr << "warning: could not write " << o_.cachePath << " — rec metadata will be re-fetched after restart" << std::endl;
            return false;
        }
        return true;
    }

private:
    bool needsLocked(const std::string &tc) const {
        if (auto b = backoff_.find(tc); b != backoff_.end() && b->second > o_.now()) return false;
        auto c = cache_.find(tc);
        if (c == cache_.end() || !c->is_object()) return true;
        const long long age = o_.now() - c->value("at", 0LL);
        if (c->value("tmdb", 0) > 0) return age >= o_.positiveTtlMs;
        return age >= o_.negativeTtlMs;
    }
    void rebuildSnapshotLocked() {
        auto next = std::make_shared<RecFeatureSnapshot>();
        for (const auto &[tc, j] : cache_.items()) {
            RecFeatureEntry e = recmeta_detail::fromJson(j);
            if (!e.valid()) continue;
            next->keyToTconst.emplace(e.mediaKey(), tc);
            next->byTconst.emplace(tc, std::move(e));
        }
        snap_ = std::move(next);
    }
    void loop() {
        bool retry = true;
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
                retry = failures_ > fails;
            }
            if (o_.log && (got > 0 || retry))
                std::cout << "Rec meta: TMDB pass - " << got << " fetched" << (retry ? ", some failed (will retry)" : "") << std::endl;
        }
    }
    long long retryWaitMs() const {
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
    nlohmann::json cache_ = nlohmann::json::object();
    std::shared_ptr<const RecFeatureSnapshot> snap_ = std::make_shared<RecFeatureSnapshot>();
    std::unordered_map<std::string, long long> backoff_;
    std::atomic<uint64_t> revision_{0};
    bool stopped_ = false, woken_ = false, dirty_ = false;
    int consecutiveTransient_ = 0;
    long long pausedUntil_ = 0, lastPassAt_ = 0;
    long fetches_ = 0, failures_ = 0;
};

}  // namespace umpgw
