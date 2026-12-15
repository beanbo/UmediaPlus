#pragma once
// How /api/catalog goes over the wire (perf audit 03.11.2026, P2): the pieces of the handler in
// main.cpp that are pure, so they are unit-tested here (tests/test_catalog_wire.cpp).
//
// Measured before: 1 297 913 bytes per answer, 50 ms on the PC per request (~60% of it the old
// placeholder loop, which shifted the 1.3 MB tail once per each of its 3 674 replacements), and the TV
// pulling, hashing and — whenever anything changed — parsing all of it on its GUI thread (356–442 ms).
// Now: one pass for the placeholder; an ETag the TV sends back so an unchanged catalog is a bodyless
// 304; gzip (24% of the size) for anyone who asks; and `lean`, which leaves the YouTube Music track
// lists (76% of the document) to /api/umedia/series, asked when a list is opened.
#include <nlohmann/json.hpp>

#include <cctype>
#include <cstdint>
#include <list>
#include <memory>
#include <mutex>
#include <set>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "Gunzip.h"

namespace umpgw {

// Every `from` in `s` replaced by `to`, in one pass over a fresh string.
inline std::string replaceAllOnce(const std::string &s, std::string_view from, std::string_view to) {
    if (from.empty()) return s;
    std::string out;
    out.reserve(s.size() + (to.size() > from.size() ? s.size() / 8 : 0));
    size_t pos = 0;
    for (size_t p = s.find(from); p != std::string::npos; p = s.find(from, pos)) {
        out.append(s, pos, p - pos);
        out.append(to);
        pos = p + from.size();
    }
    out.append(s, pos, std::string::npos);
    return out;
}

// A strong validator for a body: FNV-1a 64, quoted as RFC 9110 wants it. A hash, not a revision
// counter, on purpose — the document is composed per viewer, per day and per filter, and the hash is
// right about all of them without anyone having to remember to bump something.
inline std::string bodyEtag(const std::string &body) {
    uint64_t h = 1469598103934665603ULL;
    for (unsigned char c : body) { h ^= c; h *= 1099511628211ULL; }
    static const char *hex = "0123456789abcdef";
    std::string tag = "\"c";
    for (int i = 60; i >= 0; i -= 4) tag += hex[(h >> i) & 0xF];
    tag += '"';
    return tag;
}

// Does an If-None-Match header name this tag? A list, "*", and the weak form W/"…" all count (a proxy
// may weaken a tag; for a GET the comparison is weak anyway).
inline bool etagMatches(const std::string &ifNoneMatch, const std::string &tag) {
    if (ifNoneMatch.empty() || tag.empty()) return false;
    size_t i = 0;
    while (i < ifNoneMatch.size()) {
        while (i < ifNoneMatch.size() && (ifNoneMatch[i] == ' ' || ifNoneMatch[i] == ',' || ifNoneMatch[i] == '\t')) ++i;
        if (i >= ifNoneMatch.size()) break;
        size_t end = ifNoneMatch.find(',', i);
        if (end == std::string::npos) end = ifNoneMatch.size();
        std::string one = ifNoneMatch.substr(i, end - i);
        while (!one.empty() && (one.back() == ' ' || one.back() == '\t')) one.pop_back();
        if (one == "*") return true;
        if (one.rfind("W/", 0) == 0) one.erase(0, 2);
        if (one == tag) return true;
        i = end + 1;
    }
    return false;
}

// Does Accept-Encoding allow gzip? "gzip;q=0" is a refusal.
inline bool acceptsGzip(const std::string &acceptEncoding) {
    size_t i = 0;
    while (i < acceptEncoding.size()) {
        size_t end = acceptEncoding.find(',', i);
        if (end == std::string::npos) end = acceptEncoding.size();
        std::string tok = acceptEncoding.substr(i, end - i);
        i = end + 1;
        std::string name, q;
        const size_t semi = tok.find(';');
        name = tok.substr(0, semi);
        if (semi != std::string::npos) q = tok.substr(semi + 1);
        auto trim = [](std::string &s) {
            while (!s.empty() && (s.front() == ' ' || s.front() == '\t')) s.erase(0, 1);
            while (!s.empty() && (s.back() == ' ' || s.back() == '\t')) s.pop_back();
        };
        trim(name); trim(q);
        for (auto &c : name) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
        if (name != "gzip" && name != "x-gzip" && name != "*") continue;
        if (q.rfind("q=", 0) == 0) {
            try { if (std::stod(q.substr(2)) <= 0.0) { if (name == "*") continue; return false; } } catch (...) {}
        }
        return true;
    }
    return false;
}

// The YouTube Music track lists a lean catalog still carries: the ones the TV draws without opening the
// list — the liked songs (the YouTube tab's «Понравившаяся музыка» row) and each «Музыка» shelf that is
// one list of songs (`tracks: true`: the tab shows that list's tracks as cards of their own). Every
// other `ytm_*` list is listed by /api/umedia/series when its page or player opens — both already ask
// for it when the catalog has none (MusicAlbumScreen/MusicPlayerScreen askTracks).
inline constexpr const char *kYtmLikedList = "ytm_pl_FEmusic_liked_videos";

inline std::set<std::string> ytmListsDrawnOnHome(const nlohmann::json &doc) {
    std::set<std::string> keep{kYtmLikedList};
    if (doc.is_object() && doc.contains("musicRows") && doc["musicRows"].is_array())
        for (const auto &row : doc["musicRows"])
            if (row.is_object() && row.value("tracks", false) && row.contains("items") && row["items"].is_array()
                && !row["items"].empty() && row["items"][0].is_string())
                keep.insert(row["items"][0].get<std::string>());
    return keep;
}

// Drops the episode trees of the `ytm_*` lists Home does not draw. Returns how many were dropped.
inline int dropYtmTrackLists(nlohmann::json &doc) {
    if (!doc.is_object() || !doc.contains("episodes") || !doc["episodes"].is_object()) return 0;
    const auto keep = ytmListsDrawnOnHome(doc);
    auto &eps = doc["episodes"];
    std::vector<std::string> gone;
    for (const auto &[k, v] : eps.items())
        if (k.rfind("ytm_", 0) == 0 && !keep.count(k)) gone.push_back(k);
    // Erased in place: every other tree stays exactly where it is (moving the kept ones into a new object
    // left them null in the original whenever nothing was dropped — a kids profile, YT Music off).
    for (const auto &k : gone) eps.erase(k);
    return static_cast<int>(gone.size());
}

// The episode trees dropYtmTrackLists would drop, without touching the document.
inline std::set<std::string> ytmTrackListsToDrop(const nlohmann::json &doc) {
    std::set<std::string> gone;
    if (!doc.is_object()) return gone;
    const auto eps = doc.find("episodes");
    if (eps == doc.end() || !eps->is_object()) return gone;
    const auto keep = ytmListsDrawnOnHome(doc);
    for (const auto &[k, v] : eps->items())
        if (k.rfind("ytm_", 0) == 0 && !keep.count(k)) gone.insert(k);
    return gone;
}

namespace catalog_detail {
// `v` serialized onto the end of `out`, exactly as v.dump() would write it.
inline void appendDump(std::string &out, const nlohmann::json &v) {
    nlohmann::detail::serializer<nlohmann::json> s(nlohmann::detail::output_adapter<char, std::string>(out), ' ');
    s.dump(v, /*pretty_print=*/false, /*ensure_ascii=*/false, 0);
}
inline void appendKey(std::string &out, const std::string &k) {
    appendDump(out, nlohmann::json(k));
    out += ':';
}
}  // namespace catalog_detail

// The unfiltered catalog answer written straight from the snapshot's tree (perf 03.11.2026, G8): the same
// text as copying the tree, stamping the ages, putting the day's shelves in as "homeRows", dropping the
// lean episode trees and dumping the copy — without the copy, ~6 MB of small blocks per composition that
// the process heap kept after they were freed. `ageOf(id, title)` = the age to stamp ("N+") on that title,
// < 0 = leave it as it is; `homeRows` = the composed shelves; `dropEpisodes` = the episode trees left out.
template <class AgeOf>
std::string dumpCatalogView(const nlohmann::json &doc, const nlohmann::json &homeRows,
                            const std::set<std::string> &dropEpisodes, AgeOf &&ageOf,
                            const nlohmann::json &extraTitles = nlohmann::json()) {
    using catalog_detail::appendDump;
    using catalog_detail::appendKey;
    std::string out;
    if (!doc.is_object()) { appendDump(out, doc); return out; }
    out.reserve(1 << 20);
    out += '{';
    bool first = true, rowsDone = false;
    auto comma = [&] { if (!first) out += ','; first = false; };
    auto putRows = [&] { comma(); appendKey(out, "homeRows"); appendDump(out, homeRows); rowsDone = true; };
    static const std::string kRows = "homeRows";
    for (auto it = doc.begin(); it != doc.end(); ++it) {
        const std::string &k = it.key();
        if (!rowsDone && kRows < k) putRows();   // the key the copy got, in its sorted place
        if (k == kRows) { if (!rowsDone) putRows(); continue; }
        comma();
        appendKey(out, k);
        const nlohmann::json &v = it.value();
        if (k == "titles" && v.is_object()) {
            out += '{';
            bool f = true;
            for (auto t = v.begin(); t != v.end(); ++t) {
                if (!f) out += ',';
                f = false;
                appendKey(out, t.key());
                const int age = ageOf(t.key(), t.value());
                if (age >= 0) {
                    nlohmann::json stamped = t.value();
                    stamped["age"] = std::to_string(age) + "+";
                    appendDump(out, stamped);
                } else {
                    appendDump(out, t.value());
                }
            }
            if (extraTitles.is_object()) {
                for (auto t = extraTitles.begin(); t != extraTitles.end(); ++t) {
                    if (v.contains(t.key())) continue;   // never overwrite a snapshot title
                    if (!f) out += ',';
                    f = false;
                    appendKey(out, t.key());
                    const int age = ageOf(t.key(), t.value());
                    if (age >= 0) {
                        nlohmann::json stamped = t.value();
                        stamped["age"] = std::to_string(age) + "+";
                        appendDump(out, stamped);
                    } else {
                        appendDump(out, t.value());
                    }
                }
            }
            out += '}';
        } else if (k == "episodes" && v.is_object() && !dropEpisodes.empty()) {
            out += '{';
            bool f = true;
            for (auto e = v.begin(); e != v.end(); ++e) {
                if (dropEpisodes.count(e.key())) continue;
                if (!f) out += ',';
                f = false;
                appendKey(out, e.key());
                appendDump(out, e.value());
            }
            out += '}';
        } else {
            appendDump(out, v);
        }
    }
    if (!rowsDone) putRows();
    out += '}';
    return out;
}

// The gzip of the last few distinct bodies, by ETag: the document repeats (every TV, every return to
// the foreground), and compressing 1.3 MB costs more than composing it.
class GzipMemo {
public:
    explicit GzipMemo(size_t keep = 4) : keep_(keep) {}
    // The compressed body for `tag`, compressing `body` on a miss. False when gzip is unavailable.
    bool get(const std::string &tag, const std::string &body, std::string &out) {
        {
            std::lock_guard<std::mutex> lk(mu_);
            for (auto it = items_.begin(); it != items_.end(); ++it)
                if (it->first == tag) {
                    items_.splice(items_.begin(), items_, it);
                    out = items_.front().second;
                    return true;
                }
        }
        std::string gz;
        if (!ump::gzipBody(body, gz)) return false;   // outside the lock: two misses may both compress
        std::lock_guard<std::mutex> lk(mu_);
        items_.emplace_front(tag, gz);
        while (items_.size() > keep_) items_.pop_back();
        out = std::move(gz);
        return true;
    }

private:
    std::mutex mu_;
    std::list<std::pair<std::string, std::string>> items_;
    size_t keep_;
};

} // namespace umpgw
