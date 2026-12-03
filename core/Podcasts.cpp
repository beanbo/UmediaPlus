#include "Podcasts.h"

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

// Decode the handful of HTML/XML entities that show up in podcast titles & descriptions. The numeric
// forms for the apostrophe are included because feeds love &#039;. Replacement is done in one pass per
// entity, advancing past the inserted text so a decoded value cannot be re-scanned (e.g. "&amp;lt;"
// decodes to "&lt;" and stops, it is NOT then turned into "<").
std::string decodeEntities(const std::string &s) {
    static const std::pair<const char *, const char *> ents[] = {
        {"&amp;", "&"}, {"&lt;", "<"}, {"&gt;", ">"}, {"&quot;", "\""},
        {"&#039;", "'"}, {"&#39;", "'"}, {"&apos;", "'"}, {"&nbsp;", " "}, {"&mdash;", "—"},
    };
    std::string out = s;
    for (const auto &[from, to] : ents) {
        size_t pos = 0;
        const std::string fromS = from;
        const std::string toS = to;
        while ((pos = out.find(fromS, pos)) != std::string::npos) {
            out.replace(pos, fromS.size(), toS);
            pos += toS.size();
        }
    }
    return out;
}

// Take the inner of a single <![CDATA[ … ]]> back to plain text. If there is no CDATA the trimmed
// input is returned unchanged.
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

// Human text: unwrap CDATA, decode entities, collapse whitespace. Used for titles & descriptions.
std::string cleanText(const std::string &raw) {
    return collapseWs(decodeEntities(unwrapCdata(raw)));
}

// Find the start offset of an opening tag "<tag" within [from, end), delimited so that "<title" does
// not also match a "<titlefoo" sibling — the char right after the name must be '>', '/' or whitespace.
// Returns std::string::npos when absent.
size_t findOpenTag(const std::string &xml, const std::string &tag, size_t from) {
    const std::string openLead = "<" + tag;
    size_t op = from;
    while (true) {
        op = xml.find(openLead, op);
        if (op == std::string::npos) return std::string::npos;
        char after = (op + openLead.size() < xml.size()) ? xml[op + openLead.size()] : '\0';
        if (after == '>' || after == '/' || std::isspace(static_cast<unsigned char>(after)))
            return op;
        op += openLead.size();
    }
}

// Extract the inner text of <tag>…</tag> starting the search at `from`, within a block. CDATA-aware:
// when the value is wrapped in <![CDATA[…]]> the payload is taken verbatim up to ]]>, so a </tag>
// substring or arbitrary HTML inside the CDATA cannot truncate it. Returns "" if absent/unterminated.
std::string extractTag(const std::string &block, const std::string &tag, size_t from = 0) {
    size_t op = findOpenTag(block, tag, from);
    if (op == std::string::npos) return {};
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

// Pull the value of attribute `attr` from an opening tag named `tag` (e.g. enclosure url=, itunes:image
// href=). Scans for the tag, then the attribute name, then a quoted value (single or double quotes).
// Returns "" when the tag or attribute is missing. Only the FIRST matching tag is consulted.
std::string extractAttr(const std::string &block, const std::string &tag, const std::string &attr,
                        size_t from = 0) {
    size_t op = findOpenTag(block, tag, from);
    if (op == std::string::npos) return {};
    size_t gt = block.find('>', op);
    if (gt == std::string::npos) return {};
    const std::string open = block.substr(op, gt - op);   // just the inside of the opening tag
    // Look for `attr` followed (allowing whitespace) by '=' then a quote.
    size_t ap = 0;
    while ((ap = open.find(attr, ap)) != std::string::npos) {
        // Ensure the match is a whole attribute name, not a suffix of another (e.g. "url" in "myurl").
        bool boundaryBefore = (ap == 0) || std::isspace(static_cast<unsigned char>(open[ap - 1]));
        size_t q = ap + attr.size();
        while (q < open.size() && std::isspace(static_cast<unsigned char>(open[q]))) ++q;
        if (boundaryBefore && q < open.size() && open[q] == '=') {
            ++q;
            while (q < open.size() && std::isspace(static_cast<unsigned char>(open[q]))) ++q;
            if (q < open.size() && (open[q] == '"' || open[q] == '\'')) {
                char quote = open[q];
                size_t vs = q + 1;
                size_t ve = open.find(quote, vs);
                if (ve == std::string::npos) return {};
                return decodeEntities(trim(open.substr(vs, ve - vs)));
            }
        }
        ap += attr.size();
    }
    return {};
}

// Parse an <itunes:duration> value into whole seconds. Accepts "HH:MM:SS", "MM:SS" or a plain integer
// count of seconds. Non-numeric pieces are ignored and yield 0 for that field, so garbage degrades to
// 0 rather than throwing. Fractional seconds (e.g. "65.5") keep the integer part.
int parseDuration(const std::string &raw) {
    std::string s = trim(raw);
    if (s.empty()) return 0;
    // Split on ':' into up to three numeric fields.
    int parts[3] = {0, 0, 0};
    int count = 0;
    long cur = 0;
    bool any = false;
    for (size_t i = 0; i <= s.size(); ++i) {
        char c = (i < s.size()) ? s[i] : ':';   // virtual trailing ':' flushes the last field
        if (c == ':') {
            if (count < 3) parts[count] = static_cast<int>(cur);
            ++count;
            cur = 0;
            any = false;
        } else if (c >= '0' && c <= '9') {
            cur = cur * 10 + (c - '0');
            any = true;
        } else if (c == '.') {
            // Stop accumulating this field at a decimal point; remaining fractional digits are dropped.
            // Skip ahead to the next ':' so the fractional part is ignored.
            while (i + 1 < s.size() && s[i + 1] != ':') ++i;
        }
        // Any other character (stray letters) is ignored — keeps the running value as-is.
    }
    (void)any;
    // `count` is the number of ':' separators encountered + 1 (the trailing virtual one) == fields.
    if (count <= 1) return parts[0];                          // plain seconds ("600")
    if (count == 2) return parts[0] * 60 + parts[1];          // MM:SS
    return parts[0] * 3600 + parts[1] * 60 + parts[2];        // HH:MM:SS (extra fields ignored)
}

} // namespace

Podcast parsePodcastFeed(const std::string &xml) {
    Podcast pod;
    if (xml.empty()) return pod;

    // Scope to the channel block when present so item-level <title>s never leak into the channel title.
    size_t chOpen = findOpenTag(xml, "channel", 0);
    std::string channel = xml;          // fall back to the whole document if <channel> is absent
    if (chOpen != std::string::npos) {
        size_t chClose = xml.find("</channel>", chOpen);
        channel = xml.substr(chOpen, (chClose == std::string::npos) ? std::string::npos
                                                                     : (chClose - chOpen));
    }

    // Channel metadata is taken from the prefix BEFORE the first <item> so an episode's own <title> or
    // <description> can't be mistaken for the channel's.
    size_t firstItem = findOpenTag(channel, "item", 0);
    const std::string head =
        (firstItem == std::string::npos) ? channel : channel.substr(0, firstItem);

    pod.title       = cleanText(extractTag(head, "title"));
    pod.description = cleanText(extractTag(head, "description"));

    // Image: prefer <itunes:image href="...">, else the nested <image><url>...</url></image>.
    std::string img = extractAttr(head, "itunes:image", "href");
    if (img.empty()) img = trim(decodeEntities(unwrapCdata(extractTag(head, "url"))));
    pod.imageUrl = img;

    // Walk every <item>…</item> within the channel.
    size_t pos = (firstItem == std::string::npos) ? std::string::npos : firstItem;
    while (pos != std::string::npos) {
        size_t itemOpen = findOpenTag(channel, "item", pos);
        if (itemOpen == std::string::npos) break;
        size_t itemClose = channel.find("</item>", itemOpen);
        // Tolerate a missing closing tag at EOF: take the rest of the channel as the last item.
        const std::string block =
            (itemClose == std::string::npos) ? channel.substr(itemOpen)
                                             : channel.substr(itemOpen, itemClose - itemOpen);
        pos = (itemClose == std::string::npos) ? std::string::npos : itemClose + 7;

        PodcastEpisode ep;
        ep.title       = cleanText(extractTag(block, "title"));
        ep.audioUrl    = extractAttr(block, "enclosure", "url");
        ep.date        = cleanText(extractTag(block, "pubDate"));
        ep.durationSec = parseDuration(unwrapCdata(extractTag(block, "itunes:duration")));

        // Keep an item only if it carries something usable (a title or a media URL); a totally empty
        // <item/> is dropped rather than appearing as a blank row.
        if (!ep.title.empty() || !ep.audioUrl.empty())
            pod.episodes.push_back(std::move(ep));
    }
    return pod;
}

} // namespace ump
