#include "LocalMedia.h"

#include <algorithm>
#include <cctype>
#include <map>
#include <set>

namespace ump {
namespace {

bool isDigit(char c) { return c >= '0' && c <= '9'; }

std::vector<std::string> splitSlash(const std::string &s) {
    std::vector<std::string> out;
    std::string cur;
    for (char c : s) {
        if (c == '/') { out.push_back(cur); cur.clear(); }
        else cur += c;
    }
    out.push_back(cur);
    return out;
}

std::string joinSlash(const std::vector<std::string> &seg, int from, int toExcl) {
    std::string out;
    for (int i = from; i < toExcl; ++i) {
        if (!out.empty()) out += '/';
        out += seg[i];
    }
    return out;
}

std::string stripExt(const std::string &filename) {
    const size_t dot = filename.find_last_of('.');
    return dot == std::string::npos ? filename : filename.substr(0, dot);
}

// Normalize a raw name (separators . _ -> spaces, collapse, trim trailing brackets/punct).
std::string tidyName(const std::string &raw) {
    std::string out;
    bool pendingSpace = false;
    for (char c : raw) {
        if (c == '.' || c == '_' || c == ' ' || c == '\t') { if (!out.empty()) pendingSpace = true; }
        else { if (pendingSpace) { out += ' '; pendingSpace = false; } out += c; }
    }
    while (!out.empty()) {
        const char b = out.back();
        if (b == '-' || b == ' ' || b == '(' || b == '[' || b == '{' || b == '.' || b == '_' || b == ',') out.pop_back();
        else break;
    }
    return out;
}

} // namespace

LocalName parseLocalName(const std::string &base) {
    int year = 0;
    size_t cut = base.size();
    for (size_t i = 0; i + 4 <= base.size(); ++i) {
        const bool four = isDigit(base[i]) && isDigit(base[i + 1]) && isDigit(base[i + 2]) && isDigit(base[i + 3]);
        if (!four) continue;
        const bool leftBound  = (i == 0) || !isDigit(base[i - 1]);
        const bool rightBound = (i + 4 == base.size()) || !isDigit(base[i + 4]);
        if (!leftBound || !rightBound) continue;
        int y = 0;
        try { y = std::stoi(base.substr(i, 4)); } catch (...) { continue; }
        // Keep scanning so the LAST year token wins (the release year normally trails an in-title year,
        // e.g. "Blade Runner 2049 (2017)", "2001 A Space Odyssey (1968)").
        if (y >= 1900 && y <= 2099) { year = y; cut = i; }
    }
    return { tidyName(base.substr(0, cut)), year };
}

bool isVideoExt(const std::string &ext) {
    std::string e = ext;
    if (!e.empty() && e.front() != '.') e = "." + e;
    for (char &c : e) c = static_cast<char>(std::tolower((unsigned char)c));
    for (const char *v : {".mp4", ".mkv", ".webm", ".avi", ".mov", ".m4v", ".ts", ".ogv", ".ogg", ".wmv", ".flv"})
        if (e == v) return true;
    return false;
}

std::string relUnderRoot(const std::string &root, const std::string &full) {
    auto isSep = [](char c) { return c == '\\' || c == '/'; };
    if (root.empty() || full.size() <= root.size() || full.compare(0, root.size(), root) != 0) return {};
    if (!isSep(root.back()) && !isSep(full[root.size()])) return {};   // "Media2/x" is not below "Media"
    size_t from = root.size();
    while (from < full.size() && isSep(full[from])) ++from;
    std::string rel = full.substr(from);
    std::replace(rel.begin(), rel.end(), '\\', '/');
    return rel;
}

EpisodeTag parseEpisodeTag(const std::string &filename) {
    const std::string &s = filename;
    // SxxExx / SxEy (the 'S'/'E' letters make it unambiguous).
    for (size_t i = 0; i + 1 < s.size(); ++i) {
        if ((s[i] == 's' || s[i] == 'S') && isDigit(s[i + 1])) {
            size_t j = i + 1;
            std::string sn; while (j < s.size() && isDigit(s[j]) && sn.size() < 3) sn += s[j++];
            if (j < s.size() && (s[j] == 'e' || s[j] == 'E') && j + 1 < s.size() && isDigit(s[j + 1])) {
                size_t k = j + 1;
                std::string en; while (k < s.size() && isDigit(s[k]) && en.size() < 4) en += s[k++];
                if (!sn.empty() && !en.empty()) {
                    EpisodeTag t; t.matched = true;
                    try { t.season = std::stoi(sn); t.episode = std::stoi(en); } catch (...) { return {}; }
                    return t;
                }
            }
        }
    }
    // NxNN — but a small season number only (so a "1920x1080" resolution tag isn't read as S1920E1080).
    for (size_t i = 0; i < s.size(); ++i) {
        if (!isDigit(s[i])) continue;
        if (i > 0 && isDigit(s[i - 1])) continue;   // left boundary
        size_t j = i;
        std::string a; while (j < s.size() && isDigit(s[j]) && a.size() < 2) a += s[j++];
        if (j < s.size() && isDigit(s[j])) continue;   // 'a' is longer than 2 digits -> not a season
        if (j < s.size() && (s[j] == 'x' || s[j] == 'X') && j + 1 < s.size() && isDigit(s[j + 1])) {
            size_t k = j + 1;
            std::string b; while (k < s.size() && isDigit(s[k]) && b.size() < 4) b += s[k++];
            if (!a.empty() && !b.empty()) {
                EpisodeTag t; t.matched = true;
                try { t.season = std::stoi(a); t.episode = std::stoi(b); } catch (...) { return {}; }
                return t;
            }
        }
    }
    return {};
}

int seasonFromFolder(const std::string &dirname) {
    const size_t b = dirname.find_first_not_of(" \t");
    const std::string t = (b == std::string::npos) ? std::string() : dirname.substr(b);
    std::string low;   // ASCII-lowered copy (Cyrillic bytes pass through unchanged)
    for (char c : t) low += static_cast<char>(std::tolower((unsigned char)c));
    auto readNum = [](const std::string &s, size_t off) -> int {
        size_t i = off;
        while (i < s.size() && (s[i] == ' ' || s[i] == '_' || s[i] == '.')) ++i;
        std::string num; while (i < s.size() && isDigit(s[i])) num += s[i++];
        if (num.empty()) return -1;
        try { return std::stoi(num); } catch (...) { return -1; }
    };
    if (low.rfind("season", 0) == 0) { int s = readNum(low, 6); if (s >= 0) return s; }
    if (low == "specials" || low == "extras") return 0;
    // Cyrillic "Сезон"/"сезон" — case differs at the byte level, so match the original string directly
    // ("сезон" is 10 UTF-8 bytes); read the season number that follows.
    if (t.rfind("\xD0\xA1\xD0\xB5\xD0\xB7\xD0\xBE\xD0\xBD", 0) == 0 ||
        t.rfind("\xD1\x81\xD0\xB5\xD0\xB7\xD0\xBE\xD0\xBD", 0) == 0) {
        int s = readNum(t, 10); if (s >= 0) return s;
    }
    if (t == "\xD0\xA1\xD0\xBF\xD0\xB5\xD1\x86\xD0\xB2\xD1\x8B\xD0\xBF\xD1\x83\xD1\x81\xD0\xBA\xD0\xB8") return 0;  // "Спецвыпуски"
    return -1;
}

LocalScan groupLocalMedia(std::vector<std::string> relpaths) {
    std::sort(relpaths.begin(), relpaths.end());
    LocalScan scan;

    struct Acc { LocalSeries s; std::map<int, int> seqPerSeason; bool init = false; };
    std::map<std::string, Acc> byKey;
    std::vector<std::string> order;

    for (const auto &rel : relpaths) {
        const std::vector<std::string> seg = splitSlash(rel);
        if (seg.empty() || seg.back().empty()) continue;
        const std::string filename = seg.back();
        const std::string base = stripExt(filename);
        const int dirCount = static_cast<int>(seg.size()) - 1;

        // Deepest "Season N" folder among the directory segments, if any.
        int seasonFolderIdx = -1, seasonNum = -1;
        for (int d = 0; d < dirCount; ++d) {
            const int sn = seasonFromFolder(seg[d]);
            if (sn >= 0) { seasonFolderIdx = d; seasonNum = sn; }
        }
        const EpisodeTag tag = parseEpisodeTag(base);
        const bool isSeries = tag.matched || seasonFolderIdx >= 0;

        if (!isSeries) {
            const LocalName n = parseLocalName(base);
            scan.movies.push_back({ rel, n.title.empty() ? base : n.title, n.year });
            continue;
        }

        std::string rawName, folder;
        int season;
        if (seasonFolderIdx >= 0) {
            season = tag.matched ? tag.season : seasonNum;
            if (seasonFolderIdx >= 1) { folder = joinSlash(seg, 0, seasonFolderIdx); rawName = seg[seasonFolderIdx - 1]; }
            else { folder = ""; rawName = tag.matched ? base : std::string("Сериал"); }
        } else {
            season = tag.season;
            if (dirCount >= 1) { folder = joinSlash(seg, 0, dirCount); rawName = seg[dirCount - 1]; }
            else { folder = ""; rawName = base; }
        }
        const LocalName pn = parseLocalName(rawName);
        std::string title = pn.title.empty() ? rawName : pn.title;
        const std::string key = folder.empty() ? ("::" + title) : folder;

        Acc &acc = byKey[key];
        if (!acc.init) {
            acc.init = true;
            acc.s.folder = folder;
            acc.s.title = title;
            acc.s.year = pn.year;
            order.push_back(key);
        }
        int episode = tag.matched ? tag.episode : ++acc.seqPerSeason[season];
        acc.s.episodes.push_back({ season, episode, rel });
    }

    auto bySeasonEp = [](const LocalEpisode &a, const LocalEpisode &b) {
        return a.season != b.season ? a.season < b.season : a.episode < b.episode;
    };
    for (const auto &key : order) {
        LocalSeries s = std::move(byKey[key].s);
        std::sort(s.episodes.begin(), s.episodes.end(), bySeasonEp);
        // Normalize for the client: the title page renders season tabs 1..N, and an episode is addressed
        // by (season, episode). So (1) remap the distinct seasons to a contiguous 1..N (handles gaps and a
        // "Specials"=0 folder), and (2) de-collide episode numbers within a season — two files with the
        // same tag (e.g. "S01E01 part A/B") would otherwise map to one address and shadow each other.
        std::map<int, int> seasonMap;
        for (const auto &ep : s.episodes) seasonMap.emplace(ep.season, 0);
        int sIdx = 0;
        for (auto &[orig, mapped] : seasonMap) mapped = ++sIdx;
        std::map<int, std::set<int>> usedEp;
        for (auto &ep : s.episodes) {
            ep.season = seasonMap[ep.season];
            int e = ep.episode > 0 ? ep.episode : 1;
            while (usedEp[ep.season].count(e)) ++e;
            ep.episode = e;
            usedEp[ep.season].insert(e);
        }
        std::sort(s.episodes.begin(), s.episodes.end(), bySeasonEp);
        scan.series.push_back(std::move(s));
    }
    return scan;
}

std::vector<SeasonGaps> missingEpisodes(const LocalSeries &series) {
    std::map<int, std::set<int>> bySeason;
    for (const auto &ep : series.episodes) bySeason[ep.season].insert(ep.episode);
    std::vector<SeasonGaps> out;
    for (const auto &[season, eps] : bySeason) {
        if (eps.empty()) continue;
        const int mx = *eps.rbegin();
        SeasonGaps g;
        g.season = season;
        for (int n = 1; n <= mx; ++n)
            if (!eps.count(n)) g.missing.push_back(n);
        if (!g.missing.empty()) out.push_back(std::move(g));
    }
    return out;
}

} // namespace ump
