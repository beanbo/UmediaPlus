#include "M3uPlaylist.h"

#include <sstream>

namespace ump {
namespace {

// Trim ASCII whitespace + a trailing CR (CRLF line endings) from both ends.
std::string trim(const std::string &s) {
    size_t a = 0, b = s.size();
    auto ws = [](char c) { return c == ' ' || c == '\t' || c == '\r' || c == '\n'; };
    while (a < b && ws(s[a])) ++a;
    while (b > a && ws(s[b - 1])) --b;
    return s.substr(a, b - a);
}

// Value of a quoted attribute (key="value") within an EXTINF line; "" if absent.
std::string attr(const std::string &line, const std::string &key) {
    const std::string needle = key + "=\"";
    auto p = line.find(needle);
    if (p == std::string::npos) return {};
    p += needle.size();
    auto q = line.find('"', p);
    if (q == std::string::npos) return {};
    return line.substr(p, q - p);
}

} // namespace

std::vector<M3uEntry> parseM3u(const std::string &text) {
    std::vector<M3uEntry> out;
    std::istringstream in(text);
    std::string raw;
    bool havePending = false;
    M3uEntry pending;
    while (std::getline(in, raw)) {
        const std::string line = trim(raw);
        if (line.empty()) continue;
        if (line.rfind("#EXTINF", 0) == 0) {
            pending = M3uEntry{};
            pending.logo  = attr(line, "tvg-logo");
            pending.group = attr(line, "group-title");
            pending.id    = attr(line, "tvg-id");
            // Display name is the text after the LAST comma on the EXTINF line.
            if (auto c = line.rfind(','); c != std::string::npos) pending.name = trim(line.substr(c + 1));
            havePending = true;
            continue;
        }
        if (line[0] == '#') continue;   // other directives (#EXTM3U, #EXTVLCOPT, …) — ignore
        // A bare URL line: completes the pending EXTINF (or stands alone with a URL-derived name).
        M3uEntry e = havePending ? pending : M3uEntry{};
        e.url = line;
        if (e.name.empty()) e.name = line;   // no EXTINF name → fall back to the URL
        out.push_back(std::move(e));
        havePending = false;
    }
    return out;
}

} // namespace ump
