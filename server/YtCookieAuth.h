#pragma once
// SIGNED-IN YOUTUBE MUSIC (docs/24, «Личная музыка»). The owner's YouTube cookies (UMP_YTMUSIC_COOKIES: a
// Netscape cookies.txt) make every InnerTube request the owner's own — liked songs, own playlists, the
// personal home feed. music.youtube.com takes a request as signed in when it carries
//   Cookie:          every youtube.com cookie, "name=value; …"
//   Authorization:   SAPISIDHASH <ts>_<sha1("<ts> <SAPISID> https://music.youtube.com")>   (Sha1.h)
//   X-Goog-AuthUser: <n>   which of the file's signed-in Google accounts (UMP_YT_AUTHUSER, default 0)
// with SAPISID taken from the cookie of that name (__Secure-3PAPISID when it is missing) and ts = the unix
// time in seconds, fresh for every request. Checked against the owner's account on 2026-10-17: HTTP 200,
// GFEEDBACK logged_in=1, the liked songs came back — through the Xray tunnel (a foreign exit IP) too.
//
// SECRETS. The cookie values ARE the account. They never reach a log line, an API answer, the remote
// queue or a command line: CurlHttpClient hands Cookie/Authorization to curl through a temp header file,
// and status() reports only counts, flags, cookie NAMES and the file's path.
//
// The file is read again whenever it changes (size or mtime). yt-dlp, given the same file (--cookies,
// UMP_YTDLP_COOKIES), writes its jar back after every run — that is how cookies YouTube rotates reach us.
// That write is not atomic, so a read that finds no SAPISID keeps the previous good set and is retried on
// the next request. A file that is gone means signed out.
//
// ONE FILE, SEVERAL ACCOUNTS (21.10.2026). A browser signed in to two Google accounts exports both in one
// cookies.txt: the same SAPISID, and X-Goog-AuthUser picks the account — 0 the first signed in, 1 the second…
// The owner's file held «Serj» (0, a spare account: no channel, no Premium) and his main «NaruNaru» (1: 149 subscriptions,
// the likes, «Смотреть позже»). UMP_YT_AUTHUSER chooses whose YouTube and YouTube Music the InnerTube requests
// are; yt-dlp is not told and resolves with the first account of the file.
#include "Sha1.h"
#include "ports/IHttpClient.h"

#include <chrono>
#include <cstdlib>
#include <ctime>
#include <filesystem>
#include <fstream>
#include <functional>
#include <mutex>
#include <set>
#include <sstream>
#include <string>
#include <utility>
#include <vector>

namespace umpgw {

// UMP_YT_AUTHUSER: the index of the signed-in Google account in the cookies file (0…9); anything else = "0".
inline std::string ytAuthUserFromEnv() {
    const char *e = std::getenv("UMP_YT_AUTHUSER");
    if (!e || !*e) return "0";
    const std::string v(e);
    return (v.size() == 1 && v[0] >= '0' && v[0] <= '9') ? v : std::string("0");
}

struct NetscapeCookie {
    std::string domain;               // as written, the leading '.' kept
    bool includeSubdomains = false;   // field 2 (TRUE/FALSE)
    std::string path = "/";
    bool secure = false;
    long long expires = 0;            // unix seconds; 0 = a session cookie
    std::string name, value;
    bool httpOnly = false;            // the line carried the "#HttpOnly_" prefix
};

// A Netscape cookies.txt (browser extensions, yt-dlp, curl -c): one cookie a line, seven TAB-separated
// fields "domain includeSubdomains path secure expires name value". '#' starts a comment — except
// "#HttpOnly_<domain>…", which is a cookie line marked HttpOnly. CRLF, a UTF-8 BOM and blank lines are
// fine; a line with fewer than seven fields is skipped (a TAB inside the value stays in the value).
inline std::vector<NetscapeCookie> parseNetscapeCookies(const std::string &text) {
    std::vector<NetscapeCookie> out;
    std::size_t pos = 0;
    if (text.compare(0, 3, "\xEF\xBB\xBF") == 0) pos = 3;
    while (pos < text.size()) {
        std::size_t eol = text.find('\n', pos);
        if (eol == std::string::npos) eol = text.size();
        std::string line = text.substr(pos, eol - pos);
        pos = eol + 1;
        while (!line.empty() && (line.back() == '\r' || line.back() == '\n')) line.pop_back();
        bool httpOnly = false;
        static const std::string kHttpOnly = "#HttpOnly_";
        if (line.compare(0, kHttpOnly.size(), kHttpOnly) == 0) { httpOnly = true; line.erase(0, kHttpOnly.size()); }
        else if (line.empty() || line[0] == '#') continue;
        std::vector<std::string> f;
        std::size_t start = 0;
        while (f.size() < 6) {
            const std::size_t tab = line.find('\t', start);
            if (tab == std::string::npos) break;
            f.push_back(line.substr(start, tab - start));
            start = tab + 1;
        }
        if (f.size() < 6) continue;
        f.push_back(line.substr(start));   // the value: the rest of the line
        NetscapeCookie c;
        c.domain = f[0];
        c.includeSubdomains = (f[1] == "TRUE" || f[1] == "true");
        c.path = f[2].empty() ? "/" : f[2];
        c.secure = (f[3] == "TRUE" || f[3] == "true");
        try { c.expires = f[4].empty() ? 0 : std::stoll(f[4]); } catch (...) { c.expires = 0; }
        c.name = f[5];
        c.value = f[6];
        c.httpOnly = httpOnly;
        if (c.domain.empty() || c.name.empty()) continue;
        out.push_back(std::move(c));
    }
    return out;
}

// Would a browser send cookie `c` with a request to https://<host><path> at `nowSec`?
inline bool cookieMatches(const NetscapeCookie &c, const std::string &host, const std::string &path, long long nowSec) {
    if (c.expires > 0 && c.expires <= nowSec) return false;
    const bool dot = !c.domain.empty() && c.domain[0] == '.';
    const std::string d = dot ? c.domain.substr(1) : c.domain;
    bool hostOk = (host == d);
    if (!hostOk && (dot || c.includeSubdomains) && host.size() > d.size() + 1)
        hostOk = host.compare(host.size() - d.size(), d.size(), d) == 0 && host[host.size() - d.size() - 1] == '.';
    if (!hostOk) return false;
    if (c.path.empty() || c.path == "/") return true;
    return path.compare(0, c.path.size(), c.path) == 0;
}

// "SAPISIDHASH <ts>_<sha1hex("<ts> <sapisid> <origin>")>"
inline std::string sapisidHash(const std::string &sapisid, long long ts, const std::string &origin) {
    const std::string t = std::to_string(ts);
    return "SAPISIDHASH " + t + "_" + sha1Hex(t + " " + sapisid + " " + origin);
}

class YtCookieAuth {
public:
    static constexpr const char *kHost = "music.youtube.com";
    static constexpr const char *kOrigin = "https://music.youtube.com";
    static constexpr const char *kPath = "/youtubei/v1/";
    using Clock = std::function<long long()>;   // unix seconds (tests pin it)

    explicit YtCookieAuth(std::string path, Clock clock = {}, std::string authUser = ytAuthUserFromEnv())
        : path_(std::move(path)), clock_(clock ? std::move(clock) : Clock([] { return static_cast<long long>(std::time(nullptr)); })),
          authUser_(std::move(authUser)) {}

    const std::string &path() const { return path_; }
    const std::string &authUser() const { return authUser_; }   // which account of the file (X-Goog-AuthUser)

    // The headers that make one InnerTube request the account's own; empty = not signed in right now
    // (no file, no SAPISID in it, or it has expired). Re-reads the file first when it has changed.
    ump::HttpHeaders headers() { return headersFor(kHost, kOrigin); }

    // The same account on another YouTube host — www.youtube.com for the YouTube tab (server/YouTube.h):
    // the cookies that host gets, and the SAPISIDHASH over its origin.
    ump::HttpHeaders headersFor(const std::string &host, const std::string &origin) {
        std::lock_guard<std::mutex> lk(mu_);
        refreshLocked();
        const long long now = clock_();
        std::string sapisid, cookie;
        std::set<std::string> seen;
        for (const auto &c : cookies_) {
            if (!cookieMatches(c, host, kPath, now) || !seen.insert(c.name).second) continue;   // first of a name wins
            if (!cookie.empty()) cookie += "; ";
            cookie += c.name + "=" + c.value;
        }
        for (const char *n : {"SAPISID", "__Secure-3PAPISID"}) {
            for (const auto &c : cookies_)
                if (c.name == n && cookieMatches(c, host, kPath, now) && !c.value.empty()) { sapisid = c.value; break; }
            if (!sapisid.empty()) break;
        }
        if (sapisid.empty() || cookie.empty()) return {};
        return {{"Cookie", cookie}, {"Authorization", sapisidHash(sapisid, now, origin)}, {"X-Goog-AuthUser", authUser_}};
    }

    // What /api/health shows: never a value — counts, flags, the file's path and the SAPISID cookie's NAME.
    struct Status {
        std::string path;
        bool fileFound = false;
        bool signedIn = false;          // a SAPISID that has not expired
        std::string sapisidFrom;        // "SAPISID" / "__Secure-3PAPISID"
        int cookies = 0;                // sent to music.youtube.com
        long long loadedAtMs = 0;       // wall clock of the last good read
        long long reads = 0;            // good reads so far (the first + one per change of the file)
        std::string error;              // why the last read was not taken, if it was not
    };
    Status status() {
        std::lock_guard<std::mutex> lk(mu_);
        refreshLocked();
        Status s;
        s.path = path_;
        std::error_code ec;
        s.fileFound = std::filesystem::is_regular_file(path_, ec);
        const long long now = clock_();
        for (const auto &c : cookies_) if (cookieMatches(c, kHost, kPath, now)) ++s.cookies;
        for (const char *n : {"SAPISID", "__Secure-3PAPISID"}) {
            bool found = false;
            for (const auto &c : cookies_)
                if (c.name == n && cookieMatches(c, kHost, kPath, now) && !c.value.empty()) { found = true; break; }
            if (found) { s.signedIn = true; s.sapisidFrom = n; break; }
        }
        s.loadedAtMs = loadedAtMs_;
        s.reads = reads_;
        s.error = error_;
        return s;
    }

private:
    std::string path_;
    Clock clock_;
    std::string authUser_;
    std::mutex mu_;
    std::vector<NetscapeCookie> cookies_;   // the last good read
    bool haveSig_ = false;
    std::uintmax_t sigSize_ = 0;
    long long sigTime_ = 0;
    long long loadedAtMs_ = 0, reads_ = 0;
    std::string error_;

    static bool hasSapisid(const std::vector<NetscapeCookie> &cs) {
        for (const auto &c : cs)
            if ((c.name == "SAPISID" || c.name == "__Secure-3PAPISID") && !c.value.empty()) return true;
        return false;
    }

    void refreshLocked() {
        std::error_code ec;
        if (path_.empty()) return;
        if (!std::filesystem::is_regular_file(path_, ec)) {
            if (!cookies_.empty() || haveSig_) error_ = "the cookies file is gone - signed out";
            else error_ = "no cookies file";
            cookies_.clear();
            haveSig_ = false;
            return;
        }
        const std::uintmax_t size = std::filesystem::file_size(path_, ec);
        if (ec) { error_ = "cannot read the cookies file's size"; return; }
        const auto wt = std::filesystem::last_write_time(path_, ec);
        if (ec) { error_ = "cannot read the cookies file's time"; return; }
        const long long t = static_cast<long long>(wt.time_since_epoch().count());
        if (haveSig_ && size == sigSize_ && t == sigTime_) return;   // unchanged
        std::ifstream f(path_, std::ios::binary);
        if (!f) { error_ = "cannot open the cookies file"; return; }
        std::ostringstream ss;
        ss << f.rdbuf();
        std::vector<NetscapeCookie> parsed = parseNetscapeCookies(ss.str());
        if (!hasSapisid(parsed)) {
            // Half-written by yt-dlp, or not a youtube.com export at all: keep what we had and look again on
            // the next request (the signature is left alone for exactly that).
            error_ = cookies_.empty() ? "no SAPISID cookie in the file - not a signed-in youtube.com export?"
                                      : "the re-read had no SAPISID (being rewritten?) - kept the previous cookies";
            return;
        }
        cookies_ = std::move(parsed);
        haveSig_ = true;
        sigSize_ = size;
        sigTime_ = t;
        loadedAtMs_ = std::chrono::duration_cast<std::chrono::milliseconds>(
                          std::chrono::system_clock::now().time_since_epoch()).count();
        ++reads_;
        error_.clear();
    }
};

}  // namespace umpgw
