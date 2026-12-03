#pragma once
// A short-lived cache in front of umedia's XML (perf audit 03.11.2026, P5).
//
// Opening a series and starting an episode asked umedia for the same listings over and over: the title
// page browses the series and its season (/api/umedia/series), a few seconds later /api/streams'
// getOffers browses both again for the episode, and prepareNext once more for e+1 and e+2. Each answer
// took 0.37–0.5 s at night (0.5–2.5 s in the day), a repeat was no faster, and every one was another
// request umedia could hold against us (it bans an exit that asks too much — gateway-resilience notes).
// The listings change a few times a day at most; the stream URLs in them are plain CDN paths, the same
// ones the catalog keeps for days.
//
// So a GET of a complete document is kept for `ttl` (10 min), identical requests in flight share one
// fetch, and when umedia fails, a copy up to `staleIfError` old (1 h) answers instead of an error. Only
// a 200 with a whole <items> document is kept. A malformed 200 can use a recent copy of that listing
// without refreshing its age. POST and other verbs pass straight through.
#include "ports/IHttpClient.h"
#include "sources/UmediaXml.h"

#include <chrono>
#include <future>
#include <list>
#include <map>
#include <mutex>
#include <string>
#include <utility>

namespace umpgw {

class UmediaHttpCache : public ump::IHttpClient {
public:
    using Clock = std::chrono::steady_clock;

    explicit UmediaHttpCache(ump::IHttpClient &inner, std::chrono::milliseconds ttl = std::chrono::minutes(10),
                             std::chrono::milliseconds staleIfError = std::chrono::minutes(60),
                             size_t maxBytes = size_t(48) << 20)
        : inner_(inner), ttl_(ttl), stale_(staleIfError), maxBytes_(maxBytes) {}

    ump::Result<ump::HttpResponse> get(const std::string &url, const ump::HttpHeaders &headers = {}) override {
        std::shared_future<ump::Result<ump::HttpResponse>> wait;
        std::promise<ump::Result<ump::HttpResponse>> mine;
        {
            std::lock_guard<std::mutex> lk(mu_);
            const auto now = Clock::now();
            purgeLocked(now);
            if (auto it = index_.find(url); it != index_.end() && now - it->second->at < ttl_) {
                lru_.splice(lru_.begin(), lru_, it->second);
                ++hits_;
                return it->second->resp;
            }
            if (auto f = inflight_.find(url); f != inflight_.end()) {
                wait = f->second;
                ++joined_;
            } else {
                inflight_.emplace(url, mine.get_future().share());
            }
        }
        if (wait.valid()) return wait.get();

        ump::Result<ump::HttpResponse> r = ump::SourceError::Network;
        try { r = inner_.get(url, headers); } catch (...) {}
        {
            std::lock_guard<std::mutex> lk(mu_);
            inflight_.erase(url);
            if (r && r->status == 200 && ump::umedia::isCompleteDocument(r->body)) {
                put(url, *r);
            } else if (auto it = index_.find(url); it != index_.end() && Clock::now() - it->second->at < stale_
                       && (!r || r->status == 200 || r->status == 429 || r->status >= 500)) {
                // This 200 had no complete listing (e.g. an HTML page). Keep the last good XML for this URL.
                r = it->second->resp;
                ++staleServed_;
            }
        }
        mine.set_value(r);
        return r;
    }

    ump::Result<ump::HttpResponse> post(const std::string &url, const std::string &body,
                                       const std::string &contentType = "application/json",
                                       const ump::HttpHeaders &headers = {}) override {
        return inner_.post(url, body, contentType, headers);
    }
    ump::Result<ump::HttpResponse> request(const std::string &method, const std::string &url,
                                          const ump::HttpHeaders &headers = {}, const std::string &body = {},
                                          const std::string &contentType = "application/xml") override {
        if (method == "GET") return get(url, headers);
        return inner_.request(method, url, headers, body, contentType);
    }

    struct Stats { size_t entries = 0, bytes = 0; long long hits = 0, joined = 0, staleServed = 0; };
    Stats stats() const {
        std::lock_guard<std::mutex> lk(mu_);
        purgeLocked(Clock::now());
        return {index_.size(), bytes_, hits_, joined_, staleServed_};
    }

private:
    struct Entry { std::string url; ump::HttpResponse resp; Clock::time_point at; };

    // A copy older than the stale-if-error window can answer nothing any more — not as fresh, not instead
    // of an error — yet it stayed in memory until the byte budget pushed it out: a catalog rebuild's
    // category listings (up to 48 MB) sat there for good (perf 03.11.2026, G8). Dropped on every get, put
    // and stats() (/api/health, which the PC agent polls) — a few hundred entries at most.
    void purgeLocked(Clock::time_point now) const {
        for (auto it = lru_.begin(); it != lru_.end();) {
            if (now - it->at >= stale_) {
                bytes_ -= it->resp.body.size();
                index_.erase(it->url);
                it = lru_.erase(it);
            } else {
                ++it;
            }
        }
    }

    void put(const std::string &url, const ump::HttpResponse &resp) {   // under mu_
        if (auto it = index_.find(url); it != index_.end()) {
            bytes_ -= it->second->resp.body.size();
            lru_.erase(it->second);
            index_.erase(it);
        }
        if (resp.body.size() > maxBytes_ / 4) return;   // a giant listing (the crawl's root) is not worth the room
        lru_.push_front(Entry{url, resp, Clock::now()});
        index_[url] = lru_.begin();
        bytes_ += resp.body.size();
        while (bytes_ > maxBytes_ && !lru_.empty()) {
            bytes_ -= lru_.back().resp.body.size();
            index_.erase(lru_.back().url);
            lru_.pop_back();
        }
    }

    ump::IHttpClient &inner_;
    const std::chrono::milliseconds ttl_, stale_;
    const size_t maxBytes_;
    mutable std::mutex mu_;
    mutable std::list<Entry> lru_;   // mutable: purgeLocked() also runs from stats()
    mutable std::map<std::string, std::list<Entry>::iterator> index_;
    std::map<std::string, std::shared_future<ump::Result<ump::HttpResponse>>> inflight_;
    mutable size_t bytes_ = 0;
    long long hits_ = 0, joined_ = 0, staleServed_ = 0;
};

} // namespace umpgw
