#pragma once
// Finding a chart FILM on umedia. The catalog lists ~230 IMDb chart films, and the build asks umedia's live
// search about only UMP_IMDB_RESOLVE of them (10: every query is a request to the provider's slow
// search.php). Every other one stayed «нет источника» even when umedia had it — «Игра в имитацию» (umedia
// cat_id=1829) was one; on 2026-10-23 the TV called it unplayable while the owner watched it on umedia
// through ForkPlayer. Two pieces live here:
//   * umediaMatchKey / pickUmediaMovie — when a search hit IS the card's film (unit-tested). A title (Russian
//     or original, either part of umedia's «1+1 / Неприкасаемые») equal to the card's once case, ё/е, ъ/ь,
//     punctuation and spacing are folded away, with a compatible year; or one title containing the other
//     plus a year match. The build's old rule took the first hit of the right year whatever its title, and
//     its exact-title test tripped over «Звёздные войны. Эпизод 6» vs «Звездные войны: Эпизод 6 –».
//   * UmediaMovieMemo — what was learned, persisted (umedia_movie_map.json): a hit is applied at every build
//     with no request at all, a miss is not asked about again for a fortnight. main.cpp's matcher walks the
//     catalog's unresolved films a few seconds apart; /api/title/resolve asks about one title at once.
#include <nlohmann/json.hpp>

#include "AtomicFile.h"
#include "ports/SourceAdapter.h"

#include <chrono>
#include <cstdlib>
#include <fstream>
#include <iostream>
#include <mutex>
#include <optional>
#include <string>
#include <vector>

namespace umpgw {

// Comparison key of a title: ASCII and Cyrillic case folded, ё→е, ъ/ь dropped, and nothing kept but letters
// and digits — spaces, punctuation and the typographic dashes/quotes umedia's names carry all go.
inline std::string umediaMatchKey(const std::string &s) {
    std::string out;
    out.reserve(s.size());
    for (size_t i = 0; i < s.size();) {
        const unsigned char c = static_cast<unsigned char>(s[i]);
        if (c < 0x80) {
            if (c >= 'A' && c <= 'Z') out.push_back(static_cast<char>(c + 32));
            else if ((c >= 'a' && c <= 'z') || (c >= '0' && c <= '9')) out.push_back(static_cast<char>(c));
            ++i;
            continue;
        }
        const size_t len = (c & 0xE0) == 0xC0 ? 2 : (c & 0xF0) == 0xE0 ? 3 : (c & 0xF8) == 0xF0 ? 4 : 1;
        if (len == 2 && i + 1 < s.size()) {
            const unsigned char d = static_cast<unsigned char>(s[i + 1]);
            int cp = ((c & 0x1F) << 6) | (d & 0x3F);
            if (cp >= 0x0400 && cp <= 0x04FF) {   // Cyrillic
                if (cp >= 0x0400 && cp <= 0x040F) cp += 0x50;
                else if (cp >= 0x0410 && cp <= 0x042F) cp += 0x20;
                if (cp == 0x0451) cp = 0x0435;                           // ё -> е
                if (cp != 0x044A && cp != 0x044C) {                      // ъ, ь dropped
                    out.push_back(static_cast<char>(0xC0 | (cp >> 6)));
                    out.push_back(static_cast<char>(0x80 | (cp & 0x3F)));
                }
            } else if (cp >= 0x00C0 && cp != 0x00D7 && cp != 0x00F7) {   // accented Latin letters stay
                out.append(s, i, 2);
            }   // Latin-1 punctuation (« » · NBSP …) dropped
        }       // 3/4-byte sequences: dashes, quotes, ellipses — dropped
        i += len;
    }
    return out;
}

struct UmediaMovieWant {
    std::string title;   // the card's (Russian) title
    std::string orig;    // its original title ("" when unknown or the same)
    int year = 0;        // 0 = unknown
};

// The result to take for `want`, or -1 when none is confidently the same film.
inline int pickUmediaMovie(const std::vector<ump::SearchResult> &results, const UmediaMovieWant &want) {
    const std::string kt = umediaMatchKey(want.title), ko = umediaMatchKey(want.orig);
    auto eq = [](const std::string &a, const std::string &b) { return !a.empty() && a == b; };
    // One title the beginning of the other — IMDb's «Доктор Стрейнджлав, или Как я научился не волноваться…»
    // is umedia's «Доктор Стрейнджлав». Only for a shorter title long enough to mean something (16 bytes:
    // 8 Cyrillic or 16 Latin letters), so «Начало» never lands in «Начало конца».
    auto within = [](const std::string &a, const std::string &b) {
        const std::string &s = a.size() <= b.size() ? a : b, &l = a.size() <= b.size() ? b : a;
        return s.size() >= 16 && l.compare(0, s.size(), s) == 0;
    };
    int best = -1, bestScore = 0;
    for (size_t i = 0; i < results.size(); ++i) {
        const ump::SearchResult &r = results[i];
        if (!r.isPlayable && !r.isBrowsable) continue;   // «Ничего не найдено» and other non-nodes
        // umedia names a film "1+1 / Неприкасаемые": the whole name and each half are all candidates.
        std::vector<std::string> keys{ umediaMatchKey(r.rawTitle) };
        for (size_t from = 0;;) {
            const size_t slash = r.rawTitle.find('/', from);
            keys.push_back(umediaMatchKey(r.rawTitle.substr(from, slash == std::string::npos ? std::string::npos : slash - from)));
            if (slash == std::string::npos) break;
            from = slash + 1;
        }
        if (r.origTitle) keys.push_back(umediaMatchKey(*r.origTitle));
        const bool yearsKnown = r.year && want.year > 0;
        if (yearsKnown && std::abs(*r.year - want.year) > 1) continue;   // a remake, an older namesake
        bool exact = false, overlap = false;
        for (const auto &k : keys) {
            exact = exact || eq(k, kt) || eq(k, ko);
            overlap = overlap || within(k, kt) || within(k, ko);
        }
        int score = 0;
        if (exact) score = yearsKnown ? 4 : 3;   // the title, the year agreeing (or not known on one side)
        else if (overlap && yearsKnown) score = 2;
        if (score > bestScore) { bestScore = score; best = static_cast<int>(i); }
    }
    return best;
}

// What the umedia film search taught us, per IMDb id. Thread-safe; written atomically on every change.
class UmediaMovieMemo {
public:
    struct Hit {
        std::string ref;       // the umedia node (search.php?cat_id=N) or a direct file
        std::string title;     // umedia's name for it
        std::string poster;    // umedia's cover (unproxied)
        int year = 0;
        bool browsable = true;
    };

    explicit UmediaMovieMemo(std::string path) : path_(std::move(path)) {
        std::ifstream f(path_, std::ios::binary);
        if (!f) return;
        nlohmann::json j = nlohmann::json::parse(f, nullptr, false);
        if (j.is_object() && j.contains("films") && j["films"].is_object()) films_ = j["films"];
    }

    std::optional<Hit> hit(const std::string &tconst) const {
        std::lock_guard<std::mutex> lk(m_);
        const auto it = films_.find(tconst);
        if (it == films_.end() || !it->is_object() || !it->contains("ref") || !(*it)["ref"].is_string()) return std::nullopt;
        Hit h;
        h.ref = (*it)["ref"].get<std::string>();
        h.title = it->value("title", std::string());
        h.poster = it->value("poster", std::string());
        h.year = it->value("year", 0);
        h.browsable = it->value("browsable", true);
        if (h.ref.empty()) return std::nullopt;
        return h;
    }
    // Asked recently and umedia had nothing confidently matching: leave it alone until `ttlMs` passes.
    bool recentMiss(const std::string &tconst, long long ttlMs) const {
        std::lock_guard<std::mutex> lk(m_);
        const auto it = films_.find(tconst);
        if (it == films_.end() || !it->is_object() || !it->value("miss", false)) return false;
        return nowMs() - it->value("atMs", 0LL) < ttlMs;
    }
    void putHit(const std::string &tconst, const Hit &h) {
        std::lock_guard<std::mutex> lk(m_);
        films_[tconst] = nlohmann::json{{"ref", h.ref}, {"title", h.title}, {"poster", h.poster}, {"year", h.year},
                                        {"browsable", h.browsable}, {"atMs", nowMs()}};
        persistLocked();
    }
    void putMiss(const std::string &tconst) {
        std::lock_guard<std::mutex> lk(m_);
        films_[tconst] = nlohmann::json{{"miss", true}, {"atMs", nowMs()}};
        persistLocked();
    }
    size_t hitCount() const {
        std::lock_guard<std::mutex> lk(m_);
        size_t n = 0;
        for (const auto &v : films_) if (v.is_object() && v.contains("ref")) ++n;
        return n;
    }

    static long long nowMs() {
        return std::chrono::duration_cast<std::chrono::milliseconds>(
                   std::chrono::system_clock::now().time_since_epoch()).count();
    }

private:
    void persistLocked() {
        const nlohmann::json doc = {{"version", 1}, {"films", films_}};
        if (!ump::writeFileAtomic(path_, doc.dump()))
            std::cerr << "warning: could not write " << path_ << std::endl;
    }

    std::string path_;
    mutable std::mutex m_;
    nlohmann::json films_ = nlohmann::json::object();
};

} // namespace umpgw
