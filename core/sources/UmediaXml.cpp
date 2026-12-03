#include "UmediaXml.h"

#include <algorithm>
#include <cctype>
#include <optional>
#include <string_view>

namespace ump::umedia {
namespace {

const std::string kBase = "http://umedia.click/";

std::string trim(const std::string &s) {
    size_t b = 0, e = s.size();
    while (b < e && std::isspace(static_cast<unsigned char>(s[b]))) ++b;
    while (e > b && std::isspace(static_cast<unsigned char>(s[e - 1]))) --e;
    return s.substr(b, e - b);
}

std::string collapseWs(const std::string &s) {
    std::string out;
    out.reserve(s.size());
    bool inWs = false;
    for (char c : s) {
        if (std::isspace(static_cast<unsigned char>(c))) {
            if (!inWs && !out.empty()) out.push_back(' ');
            inWs = true;
        } else {
            out.push_back(c);
            inWs = false;
        }
    }
    return trim(out);
}

std::string decodeEntities(const std::string &s) {
    static const std::pair<const char *, const char *> ents[] = {
        {"&amp;", "&"}, {"&lt;", "<"}, {"&gt;", ">"}, {"&quot;", "\""},
        {"&#039;", "'"}, {"&#39;", "'"}, {"&apos;", "'"}, {"&nbsp;", " "}, {"&mdash;", "—"},
    };
    std::string out = s;
    for (const auto &[from, to] : ents) {
        size_t pos = 0;
        while ((pos = out.find(from, pos)) != std::string::npos) {
            out.replace(pos, std::string(from).size(), to);
            pos += std::string(to).size();
        }
    }
    return out;
}

// Drop the inner of every <![CDATA[ … ]]> back to plain text, then strip remaining tags.
std::string unwrapCdata(const std::string &s) {
    std::string t = trim(s);
    const std::string open = "<![CDATA[";
    const std::string close = "]]>";
    size_t o = t.find(open);
    if (o != std::string::npos) {
        size_t c = t.find(close, o + open.size());
        if (c != std::string::npos)
            return t.substr(o + open.size(), c - (o + open.size()));
    }
    return t;
}

// Extract the inner text of <tag>…</tag> within a single channel block. Returns "" if absent.
// CDATA-aware: when the value is wrapped in <![CDATA[…]]> the payload is taken verbatim up to ]]>,
// so a </tag> substring or arbitrary HTML inside the CDATA cannot truncate it. The open tag must be
// delimited (next char '>' or whitespace) so "<title" does not also match a "<title_x" sibling.
std::string extractTag(const std::string &block, const std::string &tag) {
    const std::string openLead = "<" + tag;
    size_t op = 0;
    while (true) {
        op = block.find(openLead, op);
        if (op == std::string::npos) return {};
        char after = (op + openLead.size() < block.size()) ? block[op + openLead.size()] : '\0';
        if (after == '>' || std::isspace(static_cast<unsigned char>(after))) break;
        op += openLead.size();
    }
    size_t gt = block.find('>', op);
    if (gt == std::string::npos) return {};
    size_t contentStart = gt + 1;
    size_t p = contentStart;
    while (p < block.size() && std::isspace(static_cast<unsigned char>(block[p]))) ++p;
    const std::string cdataOpen = "<![CDATA[";
    if (block.compare(p, cdataOpen.size(), cdataOpen) == 0) {
        size_t cs = p + cdataOpen.size();
        size_t ce = block.find("]]>", cs);
        if (ce == std::string::npos) return {};
        return block.substr(cs, ce - cs);   // CDATA payload verbatim
    }
    size_t cp = block.find("</" + tag + ">", contentStart);
    if (cp == std::string::npos) return {};
    return block.substr(contentStart, cp - contentStart);
}

// Produce a comment-free copy of the document while preserving CDATA verbatim (so HTML that
// happens to contain "<!--" inside a CDATA description is not mistaken for a structural comment).
std::string stripComments(const std::string &xml) {
    std::string out;
    out.reserve(xml.size());
    size_t i = 0;
    const std::string cdataOpen = "<![CDATA[";
    while (i < xml.size()) {
        if (xml.compare(i, cdataOpen.size(), cdataOpen) == 0) {
            size_t end = xml.find("]]>", i + cdataOpen.size());
            if (end == std::string::npos) { out.append(xml, i, std::string::npos); break; }
            end += 3;
            out.append(xml, i, end - i);
            i = end;
        } else if (xml.compare(i, 4, "<!--") == 0) {
            size_t end = xml.find("-->", i + 4);
            if (end == std::string::npos) break;       // unterminated comment: drop the rest
            i = end + 3;
        } else {
            out.push_back(xml[i]);
            ++i;
        }
    }
    return out;
}

} // namespace

std::string stripHtml(const std::string &s) {
    std::string noTags;
    noTags.reserve(s.size());
    bool inTag = false;
    for (char c : s) {
        if (c == '<') inTag = true;
        else if (c == '>') inTag = false;
        else if (!inTag) noTags.push_back(c);
    }
    return collapseWs(decodeEntities(noTags));
}

std::vector<Channel> parseChannels(const std::string &xml) {
    std::vector<Channel> out;
    const std::string clean = stripComments(xml);
    size_t pos = 0;
    while (true) {
        size_t cs = clean.find("<channel", pos);
        if (cs == std::string::npos) break;
        size_t open = clean.find('>', cs);
        if (open == std::string::npos) break;
        size_t ce = clean.find("</channel>", open);
        if (ce == std::string::npos) break;
        const std::string block = clean.substr(cs, ce - cs);
        pos = ce + 10;

        Channel ch;
        ch.title = stripHtml(unwrapCdata(extractTag(block, "title")));
        ch.logo = trim(unwrapCdata(extractTag(block, "logo")));
        ch.description = unwrapCdata(extractTag(block, "description"));
        ch.playlistUrl = trim(unwrapCdata(extractTag(block, "playlist_url")));
        ch.streamUrl = trim(unwrapCdata(extractTag(block, "stream_url")));
        ch.hasSearch = !trim(unwrapCdata(extractTag(block, "search_on"))).empty();

        if (!ch.title.empty())
            out.push_back(std::move(ch));
    }
    return out;
}

// The description extractors below are hand-written scanners, each the exact equivalent of the
// std::regex it replaced (03.11.2026, perf). Those were compiled anew on every call — ten per channel,
// with libstdc++'s backtracking matcher walking the ~2.5 KB description from every start position — and
// they were the bulk of a umedia listing's parse: a 24-episode season ~20 ms, the crawl's 15 MB listing
// seconds, and on the TV in direct mode a slow armv7 core. The old patterns are kept next to each scanner
// and in tests/test_umedia.cpp, which checks scanner against regex on the fixtures and on generated
// HTML, so a scanner never answers differently from the pattern it stands for.
namespace {
constexpr size_t npos = std::string::npos;

char lowerAscii(char c) { return (c >= 'A' && c <= 'Z') ? static_cast<char>(c - 'A' + 'a') : c; }
// std::regex's \s and \d in the "C" locale.
bool isRxSpace(char c) { return c == ' ' || c == '\t' || c == '\n' || c == '\v' || c == '\f' || c == '\r'; }
bool isRxDigit(char c) { return c >= '0' && c <= '9'; }

// Does `needle` (ASCII, lower case) sit at `at`, case-insensitively (std::regex::icase)?
bool hasAtCI(const std::string &s, size_t at, std::string_view needle) {
    if (at > s.size() || s.size() - at < needle.size()) return false;
    for (size_t k = 0; k < needle.size(); ++k)
        if (lowerAscii(s[at + k]) != needle[k]) return false;
    return true;
}
size_t findCI(const std::string &s, std::string_view needle, size_t from) {
    if (needle.empty() || s.size() < needle.size()) return npos;
    const char a = needle[0], b = (a >= 'a' && a <= 'z') ? static_cast<char>(a - 'a' + 'A') : a;
    for (size_t i = from; i + needle.size() <= s.size(); ++i)
        if ((s[i] == a || s[i] == b) && hasAtCI(s, i, needle)) return i;
    return npos;
}
size_t skipRxSpace(const std::string &s, size_t i) {
    while (i < s.size() && isRxSpace(s[i])) ++i;
    return i;
}

// What matchStr did with the capture of the first match: entities decoded, whitespace collapsed,
// and an empty result is no result.
std::optional<std::string> cleaned(const std::string &capture) {
    std::string v = collapseWs(decodeEntities(capture));
    if (v.empty()) return std::nullopt;
    return v;
}

// id="<name>"[^>]*>([^<]+)<   (icase; `idAttr` = `id="<name>"` in lower case)
std::optional<std::string> spanText(const std::string &html, std::string_view idAttr) {
    for (size_t p = findCI(html, idAttr, 0); p != npos; p = findCI(html, idAttr, p + 1)) {
        const size_t gt = html.find('>', p + idAttr.size());
        if (gt == npos) continue;
        const size_t lt = html.find('<', gt + 1);
        if (lt == npos || lt == gt + 1) continue;
        return cleaned(html.substr(gt + 1, lt - gt - 1));
    }
    return std::nullopt;
}

// id="<name>"[^>]*>\s*(\d{4})  when `exactDigits` is 4, id="<name>"[^>]*>\s*(\d+)  when it is 0 —
// then std::stoi of the capture, as matchInt did (an out-of-range number is no number).
std::optional<int> spanNumber(const std::string &html, std::string_view idAttr, size_t exactDigits) {
    for (size_t p = findCI(html, idAttr, 0); p != npos; p = findCI(html, idAttr, p + 1)) {
        const size_t gt = html.find('>', p + idAttr.size());
        if (gt == npos) continue;
        const size_t d = skipRxSpace(html, gt + 1);
        size_t e = d;
        while (e < html.size() && isRxDigit(html[e]) && (exactDigits == 0 || e - d < exactDigits)) ++e;
        if (e == d || (exactDigits && e - d != exactDigits)) continue;
        try { return std::stoi(html.substr(d, e - d)); } catch (...) { return std::nullopt; }
    }
    return std::nullopt;
}

// <br\s*/?>\s*<font[^>]*>([^<]+)</font>   (icase)
std::optional<std::string> brFontText(const std::string &html) {
    for (size_t p = findCI(html, "<br", 0); p != npos; p = findCI(html, "<br", p + 1)) {
        size_t i = skipRxSpace(html, p + 3);
        if (i < html.size() && html[i] == '/') ++i;
        if (i >= html.size() || html[i] != '>') continue;
        i = skipRxSpace(html, i + 1);
        if (!hasAtCI(html, i, "<font")) continue;
        const size_t gt = html.find('>', i + 5);
        if (gt == npos) continue;
        const size_t lt = html.find('<', gt + 1);
        if (lt == npos || lt == gt + 1 || !hasAtCI(html, lt, "</font>")) continue;
        return cleaned(html.substr(gt + 1, lt - gt - 1));
    }
    return std::nullopt;
}

// At `at`: \s*=\s*["']([^"']+)["'] — the capture's bounds, or false.
bool quotedValueAt(const std::string &html, size_t at, size_t &cs, size_t &ce) {
    size_t i = skipRxSpace(html, at);
    if (i >= html.size() || html[i] != '=') return false;
    i = skipRxSpace(html, i + 1);
    if (i >= html.size() || (html[i] != '"' && html[i] != '\'')) return false;
    cs = i + 1;
    ce = html.find_first_of("\"'", cs);
    return ce != npos && ce > cs;
}

// <img[^>]+src\s*=\s*["']([^"']+)["']   (icase). The greedy [^>]+ makes it the LAST "src" before the
// tag's first '>' that is followed by a quoted value (so `<img src="a" data-src="b">` answers b).
std::optional<std::string> imgSrc(const std::string &html) {
    for (size_t p = findCI(html, "<img", 0); p != npos; p = findCI(html, "<img", p + 1)) {
        const size_t from = p + 4;   // [^>]+ starts here and takes at least one character
        size_t end = html.find('>', from);
        if (end == npos) end = html.size();
        if (end < from + 1 + 3) continue;
        for (size_t k = end - 3; k >= from + 1; --k) {   // "src" at k, its last char before the '>'
            size_t cs, ce;
            if (hasAtCI(html, k, "src") && quotedValueAt(html, k + 3, cs, ce)) return cleaned(html.substr(cs, ce - cs));
        }
    }
    return std::nullopt;
}

// data-src\s*=\s*["']([^"']+)["']   (icase)
std::optional<std::string> dataSrc(const std::string &html) {
    for (size_t p = findCI(html, "data-src", 0); p != npos; p = findCI(html, "data-src", p + 1)) {
        size_t cs, ce;
        if (quotedValueAt(html, p + 8, cs, ce)) return cleaned(html.substr(cs, ce - cs));
    }
    return std::nullopt;
}

// (https?://[^\s"'<>]+?\.(?:jpg|jpeg|png|webp))   (icase): the shortest run up to an image extension.
std::optional<std::string> bareImageUrl(const std::string &html) {
    auto allowed = [](char c) { return !isRxSpace(c) && c != '"' && c != '\'' && c != '<' && c != '>'; };
    for (size_t p = findCI(html, "http", 0); p != npos; p = findCI(html, "http", p + 1)) {
        size_t j;
        if (hasAtCI(html, p + 4, "s://")) j = p + 8;
        else if (hasAtCI(html, p + 4, "://")) j = p + 7;
        else continue;
        for (size_t m = j + 1; m <= html.size() && allowed(html[m - 1]); ++m) {
            if (m >= html.size() || html[m] != '.') continue;
            size_t ext = 0;
            for (std::string_view x : {"jpg", "jpeg", "png", "webp"})
                if (hasAtCI(html, m + 1, x)) { ext = x.size(); break; }
            if (ext) return cleaned(html.substr(p, m + 1 + ext - p));
        }
    }
    return std::nullopt;
}
} // namespace

Meta extractMeta(const std::string &descriptionHtml) {
    Meta m;
    m.title      = spanText(descriptionHtml, R"(id="filmtitle")");        // id="filmTitle"[^>]*>([^<]+)<
    m.country    = spanText(descriptionHtml, R"(id="filmcountry")");      // id="filmCountry"[^>]*>([^<]+)<
    m.year       = spanNumber(descriptionHtml, R"(id="filmyear")", 4);    // id="filmYear"[^>]*>\s*(\d{4})
    m.runtimeMin = spanNumber(descriptionHtml, R"(id="filmtimemin")", 0); // id="filmTimeMin"[^>]*>\s*(\d+)
    m.genresCsv  = spanText(descriptionHtml, R"(id="filmgenre")");        // id="filmGenre"[^>]*>([^<]+)<
    m.director   = spanText(descriptionHtml, R"(id="filmdirector")");     // id="filmDirector"[^>]*>([^<]+)<
    // Original-language title sits in a nested <font> right after the title span, e.g.
    //   …</span> <font size="2"><br/><font size="2">Intouchables</font></font>
    m.origTitle  = brFontText(descriptionHtml);                           // <br\s*/?>\s*<font[^>]*>([^<]+)</font>
    if (m.origTitle && m.title && *m.origTitle == *m.title)
        m.origTitle.reset();   // some nodes repeat the same title — not a useful "original"
    return m;
}

std::string firstImageUrl(const std::string &html) {
    if (html.empty()) return {};
    auto try1 = imgSrc(html);         // <img[^>]+src\s*=\s*["']([^"']+)["']
    if (try1 && try1->rfind("http", 0) == 0) return *try1;
    auto data = dataSrc(html);        // data-src\s*=\s*["']([^"']+)["']
    if (data && data->rfind("http", 0) == 0) return *data;
    auto bare = bareImageUrl(html);   // (https?://[^\s"'<>]+?\.(?:jpg|jpeg|png|webp))
    if (bare) return *bare;
    return {};
}

bool isCompleteDocument(const std::string &xml) {
    // Trim trailing whitespace only: a truncated transfer never adds trailing padding, so scanning
    // from the real end (rather than tolerating garbage after </items>) keeps this strict enough to
    // catch a cutoff without being thrown off by e.g. a trailing newline some servers append.
    size_t end = xml.size();
    while (end > 0 && std::isspace(static_cast<unsigned char>(xml[end - 1]))) --end;
    const std::string close = "</items>";
    if (end < close.size()) return false;
    return xml.compare(end - close.size(), close.size(), close) == 0;
}

bool isBrowserVerificationPage(const std::string &body) {
    std::string head = trim(body.substr(0, 8192));
    if (head.starts_with("\xEF\xBB\xBF")) head = trim(head.substr(3));
    std::transform(head.begin(), head.end(), head.begin(), [](unsigned char c) { return std::tolower(c); });
    if (!head.starts_with("<!doctype html") && !head.starts_with("<html")) return false;
    const auto title = collapseWs(extractTag(head, "title"));
    return title == "browser verification" || title == "Проверка браузера" || title == "проверка браузера";
}

std::string normalizeUrl(const std::string &url, bool forceHttp) {
    std::string u = trim(url);
    if (u.empty()) return u;
    // Drop the v1 "#.XML" sentinel suffix.
    if (size_t h = u.find("#.XML"); h != std::string::npos)
        u = trim(u.substr(0, h));
    // Relative refs are rooted at the Umedia base.
    if (u.rfind("http", 0) != 0)
        u = kBase + u;
    // The no-TLS cpp-httplib client cannot do https; this host answers plain HTTP with 200.
    if (forceHttp && u.rfind("https://umedia.click", 0) == 0)
        u = "http://" + u.substr(std::string("https://").size());
    return u;
}

std::string seriesListingRef(const std::string &ref) {
    std::string url = trim(ref);
    if (url.ends_with("#.XML")) url.resize(url.size() - 5);
    std::string_view path(url);
    bool official = false;
    for (const std::string_view base : {"https://umedia.click/", "http://umedia.click/",
                                        "https://umedia.click:443/", "http://umedia.click:80/"}) {
        if (path.starts_with(base)) { path.remove_prefix(base.size()); official = true; break; }
    }
    if (!official) return {};
    for (const std::string_view listing : {"modules/tv/serials.php?cat_id=", "modules/tv/search.php?cat_id="}) {
        if (!path.starts_with(listing)) continue;
        const auto id = path.substr(listing.size());
        if (!id.empty() && id.size() <= 18 && id.find_first_not_of("0123456789") == std::string_view::npos)
            return "https://umedia.click/" + std::string(path);
    }
    return {};
}

} // namespace ump::umedia
