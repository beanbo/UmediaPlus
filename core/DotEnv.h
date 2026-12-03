#pragma once
// Tiny, PURE .env parser (no Qt, no I/O) so it unit-tests cleanly. A .env file lets the user keep all
// the UMP_* configuration (keys, server URLs, dirs) in one place next to the gateway instead of a
// launcher script full of `set` lines. The SERVER reads the file and feeds the text here; the caller
// then sets each pair into the process environment ONLY when that var isn't already set (a real
// environment variable always wins over the file, so an explicit `set UMP_X=...` still overrides).
//
// Grammar (one entry per line):
//   KEY=VALUE                # comment
//   export KEY=VALUE         (a leading "export " is tolerated, shell-style)
//   # whole-line comment
//   blank lines ignored
// The value may be wrapped in matching single or double quotes (stripped); an UNQUOTED value has a
// trailing ` # comment` stripped and is then trimmed. Keys must be non-empty after trimming.
#include <cctype>
#include <string>
#include <utility>
#include <vector>

namespace ump {

inline std::string dotenvTrim(const std::string &s) {
    size_t b = 0, e = s.size();
    while (b < e && std::isspace(static_cast<unsigned char>(s[b]))) ++b;
    while (e > b && std::isspace(static_cast<unsigned char>(s[e - 1]))) --e;
    return s.substr(b, e - b);
}

inline std::vector<std::pair<std::string, std::string>> parseDotEnv(const std::string &text) {
    std::vector<std::pair<std::string, std::string>> out;
    size_t i = 0;
    while (i < text.size()) {
        size_t nl = text.find('\n', i);
        std::string line = text.substr(i, nl == std::string::npos ? std::string::npos : nl - i);
        i = (nl == std::string::npos) ? text.size() : nl + 1;
        if (!line.empty() && line.back() == '\r') line.pop_back();   // tolerate CRLF
        std::string t = dotenvTrim(line);
        if (t.empty() || t[0] == '#') continue;                     // blank / whole-line comment
        if (t.rfind("export ", 0) == 0) t = dotenvTrim(t.substr(7));// shell-style `export KEY=VAL`
        size_t eq = t.find('=');
        if (eq == std::string::npos) continue;                      // not a KEY=VALUE line
        std::string key = dotenvTrim(t.substr(0, eq));
        std::string val = dotenvTrim(t.substr(eq + 1));
        if (key.empty()) continue;
        if (val.size() >= 2 && (val.front() == '"' || val.front() == '\'') && val.back() == val.front()) {
            val = val.substr(1, val.size() - 2);                    // strip matching surrounding quotes (verbatim)
        } else if (size_t h = val.find(" #"); h != std::string::npos) {
            val = dotenvTrim(val.substr(0, h));                     // strip an inline ` # comment` on unquoted values
        }
        out.emplace_back(std::move(key), std::move(val));
    }
    return out;
}

} // namespace ump
