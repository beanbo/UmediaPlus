#include "LocalNfo.h"

#include <algorithm>
#include <cctype>

namespace ump {
namespace {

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
    // SINGLE left-to-right pass: resolve exactly ONE entity per '&'. A multi-pass table replace would
    // double-decode "&amp;lt;" into "<" instead of the correct literal "&lt;".
    std::string out;
    out.reserve(s.size());
    for (size_t i = 0; i < s.size();) {
        if (s[i] == '&') {
            bool matched = false;
            for (const auto &[from, to] : ents) {
                const size_t n = std::char_traits<char>::length(from);
                if (s.compare(i, n, from) == 0) { out += to; i += n; matched = true; break; }
            }
            if (matched) continue;
        }
        out.push_back(s[i++]);
    }
    return out;
}

// Extract the inner text of the FIRST <tag …>…</tag> in `xml`. CDATA-aware: a value wrapped in
// <![CDATA[…]]> is taken verbatim up to ]]>. The open tag must be delimited (next char '>', '/',
// or whitespace) so "<title" does not also match "<titlesort". Returns "" when absent.
std::string extractTag(const std::string &xml, const std::string &tag, size_t from = 0) {
    const std::string openLead = "<" + tag;
    size_t op = from;
    while (true) {
        op = xml.find(openLead, op);
        if (op == std::string::npos) return {};
        char after = (op + openLead.size() < xml.size()) ? xml[op + openLead.size()] : '\0';
        if (after == '>' || after == '/' || std::isspace(static_cast<unsigned char>(after))) break;
        op += openLead.size();
    }
    size_t gt = xml.find('>', op);
    if (gt == std::string::npos) return {};
    if (gt > 0 && xml[gt - 1] == '/') return {};   // self-closing <tag/> — no inner text
    size_t contentStart = gt + 1;
    size_t p = contentStart;
    while (p < xml.size() && std::isspace(static_cast<unsigned char>(xml[p]))) ++p;
    const std::string cdataOpen = "<![CDATA[";
    if (xml.compare(p, cdataOpen.size(), cdataOpen) == 0) {
        size_t cs = p + cdataOpen.size();
        size_t ce = xml.find("]]>", cs);
        if (ce == std::string::npos) return {};
        return xml.substr(cs, ce - cs);            // CDATA payload verbatim
    }
    size_t cp = xml.find("</" + tag + ">", contentStart);
    if (cp == std::string::npos) return {};
    return xml.substr(contentStart, cp - contentStart);
}

std::string cleanText(const std::string &raw) {
    return collapseWs(decodeEntities(trim(raw)));
}

// Pull the value of attribute `name` out of an opening-tag fragment (e.g. `type="imdb" default="true"`).
std::string attrValue(const std::string &openTag, const std::string &name) {
    size_t p = 0;
    while ((p = openTag.find(name, p)) != std::string::npos) {
        // require the match to be a whole attribute name (preceded by space/'<', followed by '=' or ws)
        bool leftOk = (p == 0) || std::isspace(static_cast<unsigned char>(openTag[p - 1])) || openTag[p - 1] == '<';
        size_t q = p + name.size();
        while (q < openTag.size() && std::isspace(static_cast<unsigned char>(openTag[q]))) ++q;
        if (leftOk && q < openTag.size() && openTag[q] == '=') {
            ++q;
            while (q < openTag.size() && std::isspace(static_cast<unsigned char>(openTag[q]))) ++q;
            char quote = (q < openTag.size()) ? openTag[q] : '\0';
            if (quote == '"' || quote == '\'') {
                size_t end = openTag.find(quote, q + 1);
                if (end != std::string::npos) return openTag.substr(q + 1, end - (q + 1));
            }
        }
        p += name.size();
    }
    return {};
}

bool isTconst(const std::string &s) {
    return s.size() >= 3 && s[0] == 't' && s[1] == 't'
        && std::all_of(s.begin() + 2, s.end(), [](unsigned char c) { return std::isdigit(c); });
}

// Scan for the IMDb tconst across the variants Kodi/Jellyfin emit:
//   <uniqueid type="imdb">tt0111161</uniqueid>   (Kodi v17+)
//   <imdbid>tt0111161</imdbid>                   (older Kodi)
//   <id>tt0111161</id>                           (legacy / some scrapers)
//   any bare ttNNNNNNN token as a last resort
std::string findImdbId(const std::string &xml) {
    // Walk every <uniqueid>: prefer type="imdb". Accept a bare tt value ONLY from an UNTYPED uniqueid —
    // never adopt a value explicitly declared tmdb/tvdb/etc. as the imdb id (it'd beat a broken imdb one).
    std::string fallback;
    size_t pos = 0;
    const std::string lead = "<uniqueid";
    while ((pos = xml.find(lead, pos)) != std::string::npos) {
        size_t gt = xml.find('>', pos);
        if (gt == std::string::npos) break;
        std::string openTag = xml.substr(pos, gt - pos);
        std::string val = cleanText(extractTag(xml, "uniqueid", pos));
        std::string type = attrValue(openTag, "type");
        std::transform(type.begin(), type.end(), type.begin(),
                       [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
        if (type == "imdb" && isTconst(val)) return val;
        if (fallback.empty() && type.empty() && isTconst(val)) fallback = val;
        pos = gt + 1;
    }
    if (!fallback.empty()) return fallback;

    std::string v = cleanText(extractTag(xml, "imdbid"));
    if (isTconst(v)) return v;
    v = cleanText(extractTag(xml, "id"));
    if (isTconst(v)) return v;
    // NOTE: deliberately NO bare ttNNNNNNN document scan — it false-positived on ordinary prose
    // ("…Pratt2000000" → tt2000000), on commented-out / CDATA example ids, and on tt-shaped values
    // carried by non-imdb tags. A genuine IMDb id always lives in one of the structured tags above.
    return {};
}

// Detect whether `pos` falls inside a <fanart>…</fanart> block (those nest backdrop <thumb>s, which
// must not be mistaken for the poster).
bool insideFanart(const std::string &xml, size_t pos) {
    size_t open = xml.rfind("<fanart", pos);
    if (open == std::string::npos) return false;
    size_t close = xml.find("</fanart>", open);
    return close != std::string::npos && close > pos;
}

// The poster <thumb>, preferring aspect="poster", then the first <thumb> NOT nested under <fanart>,
// then any <thumb>. Kodi emits a leading <fanart><thumb>backdrop</thumb></fanart> plus multiple
// aspect-tagged <thumb>s, so first-in-document is often the wrong (backdrop) image.
std::string findPosterThumb(const std::string &xml) {
    size_t p = 0;
    while ((p = xml.find("<thumb", p)) != std::string::npos) {
        size_t gt = xml.find('>', p);
        if (gt == std::string::npos) break;
        std::string asp = attrValue(xml.substr(p, gt - p), "aspect");
        std::transform(asp.begin(), asp.end(), asp.begin(),
                       [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
        if (asp == "poster") { std::string v = cleanText(extractTag(xml, "thumb", p)); if (!v.empty()) return v; }
        p = gt + 1;
    }
    p = 0;
    while ((p = xml.find("<thumb", p)) != std::string::npos) {
        size_t gt = xml.find('>', p);
        if (!insideFanart(xml, p)) { std::string v = cleanText(extractTag(xml, "thumb", p)); if (!v.empty()) return v; }
        p = (gt == std::string::npos) ? p + 6 : gt + 1;
    }
    return cleanText(extractTag(xml, "thumb"));
}

// Strip <!-- … --> comments (CDATA-preserving) so a commented-out tag/id is never parsed as real.
std::string stripComments(const std::string &xml) {
    std::string out;
    out.reserve(xml.size());
    size_t i = 0;
    const std::string co = "<![CDATA[";
    while (i < xml.size()) {
        if (xml.compare(i, co.size(), co) == 0) {
            size_t end = xml.find("]]>", i + co.size());
            if (end == std::string::npos) { out.append(xml, i, std::string::npos); break; }
            end += 3;
            out.append(xml, i, end - i);
            i = end;
        } else if (xml.compare(i, 4, "<!--") == 0) {
            size_t end = xml.find("-->", i + 4);
            if (end == std::string::npos) break;       // unterminated comment: drop the rest
            i = end + 3;
        } else {
            out.push_back(xml[i++]);
        }
    }
    return out;
}

} // namespace

NfoMeta parseNfo(const std::string &raw) {
    NfoMeta m;
    if (raw.empty()) return m;
    const std::string xml = stripComments(raw);   // comment-free working copy (never parse commented tags)

    m.title = cleanText(extractTag(xml, "title"));
    m.originalTitle = cleanText(extractTag(xml, "originaltitle"));   // #43: the non-localized title

    // A 4-char YYYY in 1870..2100. Used both for a bare <year> (must be EXACTLY 4 digits — reject
    // "20999"/"1994abc") and for the leading YYYY of a <premiered>/<releasedate> "YYYY-MM-DD".
    auto yearIn = [](const std::string &s, bool exact) -> int {
        if (s.size() < 4 || (exact && s.size() != 4)) return 0;
        for (int i = 0; i < 4; ++i)
            if (!std::isdigit(static_cast<unsigned char>(s[i]))) return 0;
        int y = std::stoi(s.substr(0, 4));
        return (y >= 1870 && y <= 2100) ? y : 0;
    };
    m.year = yearIn(cleanText(extractTag(xml, "year")), /*exact=*/true);
    if (m.year == 0) {
        std::string prem = cleanText(extractTag(xml, "premiered"));
        if (prem.empty()) prem = cleanText(extractTag(xml, "releasedate"));
        m.year = yearIn(prem, /*exact=*/false);
    }

    m.plot = cleanText(extractTag(xml, "plot"));
    if (m.plot.empty()) m.plot = cleanText(extractTag(xml, "outline"));
    m.tagline = cleanText(extractTag(xml, "tagline"));   // #9: one-line hook

    // Every <genre>…</genre>, in document order, de-duplicated case-insensitively.
    size_t gp = 0;
    while (true) {
        size_t at = xml.find("<genre", gp);
        if (at == std::string::npos) break;
        std::string g = cleanText(extractTag(xml, "genre", at));
        size_t gt = xml.find('>', at);
        gp = (gt == std::string::npos) ? at + 6 : gt + 1;
        if (g.empty()) continue;
        // Kodi sometimes packs multiple genres in one tag separated by " / " or ",".
        for (char sep : std::string{'/', ',', '|'}) {
            std::string::size_type s;
            while ((s = g.find(sep)) != std::string::npos) g[s] = '\x01';
        }
        size_t start = 0;
        while (start <= g.size()) {
            size_t end = g.find('\x01', start);
            std::string piece = cleanText(g.substr(start, end == std::string::npos ? std::string::npos : end - start));
            if (!piece.empty()) {
                bool dup = std::any_of(m.genres.begin(), m.genres.end(), [&](const std::string &e) {
                    if (e.size() != piece.size()) return false;
                    for (size_t i = 0; i < e.size(); ++i)
                        if (std::tolower((unsigned char)e[i]) != std::tolower((unsigned char)piece[i])) return false;
                    return true;
                });
                if (!dup) m.genres.push_back(piece);
            }
            if (end == std::string::npos) break;
            start = end + 1;
        }
    }

    // Cast: each <actor> block carries a <name>. Walk them in document (billing) order, capped so a
    // pathological file can't blow up the row. The <name> is extracted RELATIVE to the actor's offset
    // so we never pull the next actor's name (extractTag finds the first <name> at/after `from`).
    size_t ap = 0;
    while (m.actors.size() < 30) {
        size_t at = xml.find("<actor", ap);
        if (at == std::string::npos) break;
        size_t gt = xml.find('>', at);
        ap = (gt == std::string::npos) ? at + 6 : gt + 1;
        std::string nm = cleanText(extractTag(xml, "name", at));
        if (!nm.empty()) m.actors.push_back(nm);
    }
    m.director = cleanText(extractTag(xml, "director"));   // #9: first credited director
    m.studio   = cleanText(extractTag(xml, "studio"));     // #9: first studio

    m.imdbId = findImdbId(xml);
    m.thumb = findPosterThumb(xml);   // poster-aspect / non-fanart thumb (not just the first one)
    m.mpaa = cleanText(extractTag(xml, "mpaa"));   // content rating, e.g. "18+", "R", "PG-13" (age gate)

    return m;
}

} // namespace ump
