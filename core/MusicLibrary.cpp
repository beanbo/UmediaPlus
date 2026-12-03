#include "MusicLibrary.h"

#include <algorithm>
#include <cctype>
#include <map>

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

// Normalize a raw name (separators . _ -> spaces, collapse, trim trailing brackets/punct). Same rule
// as LocalMedia::tidyName so display names read consistently across video and music.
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

// Parse a trailing (YYYY) / 1900-2099 token off an album-folder name, returning {tidied title, year}.
// Mirrors parseLocalName so "Greatest Hits (1998)" / "Album.2003" -> the album title + the year.
struct FolderName { std::string title; int year = 0; };
FolderName parseFolderName(const std::string &base) {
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
        // Keep scanning so the LAST year token wins (a year in the album name normally trails one that
        // is part of the title), exactly like parseLocalName.
        if (y >= 1900 && y <= 2099) { year = y; cut = i; }
    }
    return { tidyName(base.substr(0, cut)), year };
}

} // namespace

bool isAudioExt(const std::string &ext) {
    std::string e = ext;
    if (!e.empty() && e.front() != '.') e = "." + e;
    for (char &c : e) c = static_cast<char>(std::tolower((unsigned char)c));
    for (const char *v : {".mp3", ".flac", ".m4a", ".ogg", ".opus", ".wav", ".aac", ".wma"})
        if (e == v) return true;
    return false;
}

TrackName parseTrackName(const std::string &base) {
    TrackName out;
    auto isSep = [](char c) { return c == ' ' || c == '-' || c == '.' || c == '_' || c == '\t'; };
    size_t i = 0;
    // Optional vinyl-side letter ("A1", "B03") — ONLY the real sides A–D, and only when digits follow.
    // (A bare letter+digit band name like "U2" has U∉A–D, so it's left intact, not parsed as a side.)
    if (i < base.size()) {
        const char c = static_cast<char>(std::tolower((unsigned char)base[i]));
        if (c >= 'a' && c <= 'd' && i + 1 < base.size() && isDigit(base[i + 1])) ++i;
    }
    // Leading run of digits.
    std::string num;
    while (i < base.size() && isDigit(base[i])) num += base[i++];
    // It's a track number ONLY when followed by a separator or end-of-name — otherwise the digits are
    // part of the title ("2Pac", "3Oh3"), which must not be stripped.
    const bool sep = (i >= base.size()) || isSep(base[i]);
    if (num.empty() || !sep) {
        out.title = tidyName(base);   // no usable track-number prefix → the whole name is the title
        return out;
    }
    try { out.trackNo = std::stoi(num); } catch (...) { out.trackNo = 0; }
    while (i < base.size() && isSep(base[i])) ++i;
    out.title = tidyName(base.substr(i));
    if (out.title.empty()) out.title = tidyName(base);   // name was only a number -> keep the number text
    return out;
}

std::vector<MusicAlbum> groupMusic(std::vector<std::string> relpaths) {
    std::sort(relpaths.begin(), relpaths.end());

    struct Acc { MusicAlbum a; bool init = false; };
    std::map<std::string, Acc> byFolder;
    std::vector<std::string> order;

    for (const auto &rel : relpaths) {
        const std::vector<std::string> seg = splitSlash(rel);
        if (seg.empty() || seg.back().empty()) continue;
        const std::string filename = seg.back();
        const std::string base = stripExt(filename);

        const size_t dot = filename.find_last_of('.');
        const std::string ext = dot == std::string::npos ? std::string() : filename.substr(dot);
        if (!isAudioExt(ext)) continue;

        const int dirCount = static_cast<int>(seg.size()) - 1;
        const std::string folder = dirCount >= 1 ? joinSlash(seg, 0, dirCount) : std::string();

        Acc &acc = byFolder[folder];
        if (!acc.init) {
            acc.init = true;
            acc.a.folder = folder;
            if (folder.empty()) {
                acc.a.album = "\xD0\x9C\xD1\x83\xD0\xB7\xD1\x8B\xD0\xBA\xD0\xB0";   // "Музыка" — root bucket
            } else {
                const FolderName fn = parseFolderName(seg[dirCount - 1]);
                acc.a.album = fn.title.empty() ? seg[dirCount - 1] : fn.title;
                acc.a.year = fn.year;
            }
            order.push_back(folder);
        }

        const TrackName tn = parseTrackName(base);
        MusicTrack t;
        t.relpath = rel;
        t.title = tn.title.empty() ? base : tn.title;
        t.trackNo = tn.trackNo;
        acc.a.tracks.push_back(std::move(t));
    }

    // Sort each album's tracks: numbered tracks first (by trackNo), then the unnumbered ones by title.
    // Stable on (trackNo, title) so equal keys keep their path-sorted arrival order.
    auto byTrack = [](const MusicTrack &x, const MusicTrack &y) {
        const bool xNum = x.trackNo > 0, yNum = y.trackNo > 0;
        if (xNum != yNum) return xNum;                       // numbered before unnumbered
        if (xNum && x.trackNo != y.trackNo) return x.trackNo < y.trackNo;
        return x.title < y.title;
    };

    std::vector<MusicAlbum> out;
    for (const auto &folder : order) {
        MusicAlbum a = std::move(byFolder[folder].a);
        std::stable_sort(a.tracks.begin(), a.tracks.end(), byTrack);   // comment promises stable ordering
        out.push_back(std::move(a));
    }
    return out;
}

} // namespace ump
