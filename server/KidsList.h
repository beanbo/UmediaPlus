#pragma once
// Kids mode on the gateway: what a kids profile may see, and the wrong-PIN limiter.
//
// THE RULE (kids-mode plan, 2026-10-28; one pre-school child). A kids profile sees ONLY:
//   * titles a grown-up explicitly allowed («Разрешить детям»), and
//   * titles the automatic rule lets through: a children's genre (animation / family / kids) AND an
//     age rating at or below the profile's cap (0+ for a pre-schooler).
// Everything else is invisible and unplayable — fail-closed, the opposite of the adult cap, where an
// unrated title passes. "Animation" alone proves nothing (Rick and Morty, Attack on Titan and Death
// Note are all animation), and an unrated title is not "0+". What the rule cannot settle goes to a
// grown-up as PENDING: a children's genre with no rating, or rated one step above the cap (6+ for a
// 0+ child — Zootopia, Inside Out). An explicit «Скрыть от детей» beats the rule.
//
// Decisions are keyed by IMDb tconst when the title has one (stable across catalog rebuilds and
// sources), by catalog id otherwise. One list for the household: there is one child.
#include "AtomicFile.h"

#include <nlohmann/json.hpp>

#include <atomic>
#include <cctype>
#include <fstream>
#include <iostream>
#include <map>
#include <mutex>
#include <string>

namespace umpgw {

enum class KidsVerdict { Allow, Auto, Pending, Deny, Hidden };

inline const char *kidsVerdictName(KidsVerdict v) {
    switch (v) {
        case KidsVerdict::Allow:   return "allow";
        case KidsVerdict::Auto:    return "auto";
        case KidsVerdict::Pending: return "pending";
        case KidsVerdict::Deny:    return "deny";
        case KidsVerdict::Hidden:  return "hidden";
    }
    return "hidden";
}
inline bool kidsVisible(KidsVerdict v) { return v == KidsVerdict::Allow || v == KidsVerdict::Auto; }

// The next step of the Russian scale above a cap: what a grown-up is asked about rather than shown.
inline int kidsNextStep(int cap) {
    for (int s : {6, 12, 16, 18}) if (s > cap) return s;
    return 18;
}

// Is this a genre made for children? The catalog mixes IMDb's English genres and umedia's Russian ones.
inline bool kidsGenre(const nlohmann::json &genres) {
    if (!genres.is_array()) return false;
    for (const auto &g : genres) {
        if (!g.is_string()) continue;
        std::string s = g.get<std::string>();
        std::string low;
        for (unsigned char c : s) low += static_cast<char>(std::tolower(c));   // ASCII only; Cyrillic compared as-is
        if (low == "animation" || low == "family" || low == "kids" || low == "children") return true;
        for (const char *ru : {"мультфильм", "Мультфильм", "мультсериал", "Мультсериал", "семейный", "Семейный",
                               "детский", "Детский", "детское", "Детское", "детям", "Детям"})
            if (s == ru) return true;
    }
    return false;
}

// age: on the Russian scale, -1 = unrated. decision: +1 allowed, -1 hidden by a grown-up, 0 = none.
inline KidsVerdict kidsVerdict(int age, bool genre, int decision, int cap) {
    if (decision > 0) return KidsVerdict::Allow;
    if (decision < 0) return KidsVerdict::Deny;
    if (!genre) return KidsVerdict::Hidden;
    if (age < 0) return KidsVerdict::Pending;
    if (age <= cap) return KidsVerdict::Auto;
    if (age <= kidsNextStep(cap)) return KidsVerdict::Pending;
    return KidsVerdict::Hidden;
}

// The gateway routes a kids profile may call — the ones its screens use. Everything else under /api/
// answers 403 for a kids profile: YouTube, music, the provider's own search, downloads, «Желаемое»,
// recommendations, and every route added later until someone lists it here on purpose.
inline bool kidsRouteOpen(const std::string &path) {
    for (const char *p : {"/api/catalog", "/api/streams", "/api/streams/local", "/api/umedia/series", "/api/imdb/lookup",
                          "/api/title/resolve", "/api/credits", "/api/intro", "/api/progress", "/api/progress/sessions", "/api/img",
                          "/api/health", "/api/config", "/api/episode-meta", "/api/debug/log",
                          "/api/weather/month", "/api/parental", "/api/lyrics"})
        if (path == p) return true;
    for (const char *p : {"/api/remote", "/api/profiles", "/api/kids"})
        if (path.rfind(p, 0) == 0) return true;
    return false;
}

// The X-UMP-Profile header carries the TV's profile name percent-encoded (an HTTP header is ASCII and
// the names are Russian). Malformed escapes are kept as they are.
inline std::string kidsPercentDecode(const std::string &s) {
    auto hex = [](char c) -> int {
        if (c >= '0' && c <= '9') return c - '0';
        if (c >= 'a' && c <= 'f') return c - 'a' + 10;
        if (c >= 'A' && c <= 'F') return c - 'A' + 10;
        return -1;
    };
    std::string out;
    out.reserve(s.size());
    for (size_t i = 0; i < s.size(); ++i) {
        if (s[i] == '%' && i + 2 < s.size() && hex(s[i + 1]) >= 0 && hex(s[i + 2]) >= 0) {
            out += static_cast<char>(hex(s[i + 1]) * 16 + hex(s[i + 2]));
            i += 2;
        } else {
            out += s[i];
        }
    }
    return out;
}

// Stage 5: the voices that may leave kids mode by voice — Трой Ear profiles [{id, name}] the grown-ups listed
// with the PIN (the kids profile's "voiceAdults"). The TV decides with it (client-qt/src/VoiceKids.h: Ear
// sure of the voice, its profile listed); the gateway only keeps it behind the PIN. At most 8 entries, ids
// and names non-empty strings of ≤ 64 bytes, no repeated id; anything else is dropped.
inline nlohmann::json kidsVoiceAdults(const nlohmann::json &in) {
    nlohmann::json out = nlohmann::json::array();
    if (!in.is_array()) return out;
    for (const auto &v : in) {
        if (out.size() >= 8) break;
        if (!v.is_object() || !v.contains("id") || !v["id"].is_string()) continue;
        const std::string id = v["id"].get<std::string>();
        const std::string name = v.contains("name") && v["name"].is_string() ? v["name"].get<std::string>() : id;
        if (id.empty() || id.size() > 64 || name.empty() || name.size() > 64) continue;
        bool seen = false;
        for (const auto &o : out) seen = seen || o["id"] == id;
        if (!seen) out.push_back({{"id", id}, {"name", name}});
    }
    return out;
}

// The grown-ups' decisions, persisted as {"decisions": {key: "allow" | "deny"}}.
class KidsList {
public:
    explicit KidsList(std::string path) : path_(std::move(path)) {
        std::ifstream f(path_, std::ios::binary);
        if (!f) return;
        const nlohmann::json j = nlohmann::json::parse(f, nullptr, false);
        if (!j.is_object()) {
            std::cerr << "warning: " << path_ << " is unreadable — kids decisions start empty" << std::endl;
            return;
        }
        if (j.contains("decisions") && j["decisions"].is_object())
            for (const auto &[k, v] : j["decisions"].items())
                if (v.is_string()) decisions_[k] = v.get<std::string>() == "allow" ? 1 : -1;
    }
    // +1 allowed, -1 hidden, 0 = no decision.
    int decision(const std::string &key) const {
        if (key.empty()) return 0;
        std::lock_guard<std::mutex> lk(mu_);
        auto it = decisions_.find(key);
        return it == decisions_.end() ? 0 : it->second;
    }
    // d: +1 / -1 / 0 (clear). False when the file could not be written (the memory keeps the change).
    bool set(const std::string &key, int d) {
        if (key.empty()) return false;
        std::lock_guard<std::mutex> lk(mu_);
        if (d == 0) decisions_.erase(key); else decisions_[key] = d > 0 ? 1 : -1;
        revision_.fetch_add(1, std::memory_order_acq_rel);
        if (path_.empty()) return true;
        nlohmann::json out{{"decisions", nlohmann::json::object()}};
        for (const auto &[k, v] : decisions_) out["decisions"][k] = v > 0 ? "allow" : "deny";
        if (ump::writeFileAtomic(path_, out.dump())) return true;
        std::cerr << "warning: could not write " << path_ << " — the kids decision holds until a restart" << std::endl;
        return false;
    }
    size_t size() const { std::lock_guard<std::mutex> lk(mu_); return decisions_.size(); }
    // Bumped on every set(): part of the key of the remembered /api/catalog answers (perf 03.11.2026).
    uint64_t revision() const { return revision_.load(std::memory_order_acquire); }

private:
    std::string path_;
    mutable std::mutex mu_;
    std::map<std::string, int> decisions_;
    std::atomic<uint64_t> revision_{0};
};

// Wrong-PIN limiter: maxFails wrong PINs in a row lock that PIN for lockMs. A 4-digit PIN behind only
// the gateway's general limit (60 requests per 10 s) fell to a script in half an hour; this makes it
// three tries a minute, about two days of trying.
class PinGuard {
public:
    explicit PinGuard(int maxFails = 3, long long lockMs = 60 * 1000) : maxFails_(maxFails), lockMs_(lockMs) {}
    // Seconds `who` must still wait before another try; 0 = may try now.
    int waitSec(const std::string &who, long long now) const {
        std::lock_guard<std::mutex> lk(mu_);
        auto it = st_.find(who);
        if (it == st_.end() || it->second.lockedUntil <= now) return 0;
        return static_cast<int>((it->second.lockedUntil - now + 999) / 1000);
    }
    // A wrong PIN. True when this one locked `who`.
    bool fail(const std::string &who, long long now) {
        std::lock_guard<std::mutex> lk(mu_);
        auto &s = st_[who];
        if (++s.fails < maxFails_) return false;
        s.fails = 0;
        s.lockedUntil = now + lockMs_;
        return true;
    }
    void ok(const std::string &who) { std::lock_guard<std::mutex> lk(mu_); st_.erase(who); }

private:
    struct State { int fails = 0; long long lockedUntil = 0; };
    int maxFails_;
    long long lockMs_;
    mutable std::mutex mu_;
    std::map<std::string, State> st_;
};

} // namespace umpgw
