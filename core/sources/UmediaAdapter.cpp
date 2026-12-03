#include "UmediaAdapter.h"

#include <array>
#include <cctype>
#include <cstdio>
#include <unordered_map>

namespace ump {
namespace {

// Umedia's search now requires searchType=fileTitle (the bare ?search= form hangs / 503s).
const std::string kSearchBase = "http://umedia.click/modules/tv/search.php?searchType=fileTitle&search=";
const std::string kRootUrl    = "http://umedia.click/tv.xml";

// Percent-encode a UTF-8 query for the search.php endpoint.
std::string urlEncode(const std::string &s) {
    static const char *hex = "0123456789ABCDEF";
    std::string out;
    out.reserve(s.size() * 3);
    for (unsigned char c : s) {
        if (std::isalnum(c) || c == '-' || c == '_' || c == '.' || c == '~') {
            out.push_back(static_cast<char>(c));
        } else {
            out.push_back('%');
            out.push_back(hex[c >> 4]);
            out.push_back(hex[c & 0x0F]);
        }
    }
    return out;
}

// Percent-decode a stream URL so tag matching (detectDubs) sees the real UTF-8 bytes rather than
// their %XX form. Tolerant: a stray '%' without two hex digits is kept verbatim.
int hexVal(char c) {
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    return -1;
}

std::string urlDecode(const std::string &s) {
    std::string out;
    out.reserve(s.size());
    for (size_t i = 0; i < s.size(); ++i) {
        if (s[i] == '%' && i + 2 < s.size()) {
            int hi = hexVal(s[i + 1]), lo = hexVal(s[i + 2]);
            if (hi >= 0 && lo >= 0) { out += static_cast<char>((hi << 4) | lo); i += 2; continue; }
        }
        out += s[i];
    }
    return out;
}

bool endsWithCi(const std::string &s, const std::string &suffix) {
    if (s.size() < suffix.size()) return false;
    for (size_t i = 0; i < suffix.size(); ++i)
        if (std::tolower((unsigned char)s[s.size() - suffix.size() + i]) != std::tolower((unsigned char)suffix[i]))
            return false;
    return true;
}

// Does a ref point straight at a playable media file (vs a browsable XML node)?
bool isMediaUrl(const std::string &url) {
    std::string u = url;
    if (size_t q = u.find('?'); q != std::string::npos) u = u.substr(0, q);
    static const std::array<const char *, 7> exts = {".mkv", ".mp4", ".m3u8", ".avi", ".ts", ".webm", ".mov"};
    for (const char *e : exts)
        if (endsWithCi(u, e)) return true;
    return false;
}

// Episode number embedded in a "sNNeMM" tag anywhere in the title -> {MM, true} ({-1, false} if no
// such tag). Some umedia series (whose own display title starts with digits, e.g. "1899",
// "11/22/63") format episodes as "<ShowTitle> s01e07" instead of a leading "07. ..." prefix; the
// show's own leading digits would otherwise be mistaken for the episode number (see leadingNumber
// below), so this tag is checked first whenever present. Returns (value, found) rather than
// overloading 0 as "no tag" — a genuine "s01e00" pilot/prologue must parse as found-with-value-0,
// or a real episode 0 silently falls through to leadingNumber's leading-digit misread of the show's
// own title (e.g. "100 шагов" s01e00 misread as episode 100 — see leadingNumber's comment).
std::pair<int, bool> sxxexxNumber(const std::string &title) {
    for (size_t i = 0; i + 1 < title.size(); ++i) {
        if ((title[i] == 's' || title[i] == 'S') && std::isdigit((unsigned char)title[i + 1])) {
            size_t j = i + 1;
            while (j < title.size() && std::isdigit((unsigned char)title[j])) ++j;
            if (j >= title.size() || (title[j] != 'e' && title[j] != 'E')) continue;
            size_t k = j + 1;
            std::string digits;
            while (k < title.size() && std::isdigit((unsigned char)title[k])) digits.push_back(title[k++]);
            if (digits.empty()) continue;
            try { return {std::stoi(digits), true}; } catch (...) { continue; }
        }
    }
    return {-1, false};
}

// Plain leading-digit scan, ignoring any sxxexxNumber tag -> {value, true} if the title starts with
// digits, else {0, false}. Split out from leadingNumber so looksLikeConstantMisread (below) can
// sample only the ambiguous untagged titles without losing the found/not-found distinction that a
// bare 0 return value would erase (a real "0. Pilot" prefix vs. no digits at all).
std::pair<int, bool> leadingDigitScan(const std::string &title) {
    size_t i = 0;
    while (i < title.size() && std::isspace((unsigned char)title[i])) ++i;
    std::string digits;
    while (i < title.size() && std::isdigit((unsigned char)title[i])) digits.push_back(title[i++]);
    if (digits.empty()) return {0, false};
    try { return {std::stoi(digits), true}; } catch (...) { return {0, false}; }
}

// Leading episode number in titles like "03. Объявлен в розыск" -> 3 (0 if none). A digit-leading
// show title (e.g. "1899 s01e01") would otherwise be misread as episode 1899 for every episode, so
// callers should prefer sxxexxNumber and only fall back to this when it finds nothing — including
// when sxxexxNumber found a genuine tagged "e00" (episode 0), which must win over the leading-digit
// fallback despite its numeric value being 0.
int leadingNumber(const std::string &title) {
    if (const auto [tagged, found] = sxxexxNumber(title); found) return tagged;
    return leadingDigitScan(title).first;
}

// True when the plain digit-scan (leadingDigitScan, NOT an unambiguous sxxexxNumber tag) parses the
// SAME constant value from (almost) every playable episode's raw title: the signature of
// leadingNumber()'s naive digit-scan misreading a digit-leading SHOW title (e.g. "1812. Фильм 1. ...",
// "2017 Предсказания. 1 серия ...") as a per-episode number rather than an actual prefix. Mirrors
// server/main.cpp's looksLikeConstantMisread (same signal, same >=3-samples/>=80%-majority
// thresholds), so pickEpisode's number match is exactly as robust as the server's display-numbering
// passes over the same umedia data — without this, a request for the misread constant itself (an
// absurd but possible episode number, e.g. "episode 1812") would match the FIRST channel in the list
// via the equality check below, rather than correctly falling through to a positional NotFound.
bool looksLikeConstantMisread(const std::vector<const umedia::Channel *> &eps) {
    std::vector<int> scanned;
    scanned.reserve(eps.size());
    for (const auto *ch : eps) {
        if (sxxexxNumber(ch->title).second) continue;   // exact tag, never a naive misread
        if (const auto [v, found] = leadingDigitScan(ch->title); found) scanned.push_back(v);
    }
    if (scanned.size() < 3) return false;
    std::unordered_map<int, int> counts;
    for (int v : scanned) ++counts[v];
    int bestCount = 0;
    for (const auto &[v, c] : counts) if (c > bestCount) bestCount = c;
    return bestCount * 5 >= static_cast<int>(scanned.size()) * 4;   // >= 80%
}

// Case/whitespace-folded title, for an exact-content comparison that ignores only cosmetic noise.
std::string foldedTitle(const std::string &title) {
    std::string out;
    out.reserve(title.size());
    for (unsigned char c : title) if (!std::isspace(c)) out += static_cast<char>(std::tolower(c));
    return out;
}

// True when `eps` is not a genuine multi-episode listing but the SAME piece of content offered as
// several quality/release variants side by side (umedia does this for at least some films, e.g.
// "Начало"/Inception cat_id=251: an HD 1080p .mkv and a separate HDRip .avi, both titled exactly
// "Начало", no leading-number or sxxexx tag on either). The tell is the conjunction of two signals —
// neither alone is safe: identical titles alone would misjudge a real season whose episodes are all
// blank/untitled placeholders sharing the parent's name; "nobody has a parsed number" alone would
// misjudge a real numberless flat list (rare, but pickEpisode's positional fallback exists for
// exactly that case). Together — every playable child shares the exact same raw title AND not one of
// them carries any parseable episode number (leading digit or sNNeMM tag) — the shape can only be
// umedia listing one title's alternate encodes, never a real episode-by-episode listing (a genuine
// series needs SOME way, even if only position, to distinguish episode 1 from episode 2, and a
// dubbed/subbed re-release keeps the same on-file title precisely because it's the same content).
// Requires >= 2 candidates (the caller only reaches here for playable.size() > 1 anyway).
bool looksLikeQualityVariants(const std::vector<const umedia::Channel *> &eps) {
    if (eps.size() < 2) return false;
    const std::string first = foldedTitle(eps.front()->title);
    if (first.empty()) return false;   // no title at all isn't a safe signal either way
    for (const auto *ch : eps) {
        if (foldedTitle(ch->title) != first) return false;
        if (sxxexxNumber(ch->title).second) return false;          // an explicit sNNeMM tag anywhere -> real episodes
        if (leadingDigitScan(ch->title).second) return false;      // an explicit leading number anywhere -> real episodes
    }
    return true;
}

// Quality label rank parsed from a stream ref/URL — higher is better. Mirrors server/main.cpp's
// qualityOf() (same tag set, same 1080p-preferred/4K-last ordering used for the movie catalog's own
// quality-variant dedup) so a umedia title exposed as quality variants picks its canonical stream by
// the same preference the catalog already uses elsewhere, rather than an accident of umedia's node
// order (see looksLikeQualityVariants' caller: the old positional fallback preferred whichever
// variant happened to sort first, e.g. picking 1080p over HDRip and 720p over 4K).
int qualityRank(const std::string &ref) {
    if (ref.find("2160p") != std::string::npos || ref.find("UHD") != std::string::npos) return 1;
    if (ref.find("1080p") != std::string::npos) return 4;
    if (ref.find("720p") != std::string::npos)  return 3;
    if (ref.find("480p") != std::string::npos)  return 2;
    return 3;   // unlabeled (e.g. a plain "HDRip" tag): same default rank as 720p, mirroring qualityOf()
}

// Season-descent counterpart of looksLikeQualityVariants: that check is all-or-nothing (the WHOLE
// list must share one title with no numbers anywhere), which is the right shape for a flat top-level
// listing that turns out to be one movie's alternate encodes, but is unsafe applied whole-sale to a
// real season — a season can legitimately mix genuinely-distinct numbered episodes with a handful of
// quality-duplicated ones (e.g. one episode re-uploaded in a second encode sitting next to its
// sibling in umedia's node order), and requiring the ENTIRE season to match would almost never fire
// for that realistic interleaved shape, giving false confidence of protection. This instead collapses
// only RUNS of adjacent entries that share a folded title and, individually, carry no parseable
// episode number (no sxxexx tag, no leading digit) — the same per-entry safety signals
// looksLikeQualityVariants uses, just scoped to a contiguous run instead of the whole list. Adjacency
// matters: umedia's actual failure mode (see looksLikeQualityVariants' cat_id=251/Inception example)
// is dumping N sibling nodes for the SAME upload's alternate encodes next to each other, because
// they come from one crawl of one episode; a non-adjacent global groupby would additionally risk
// collapsing two unrelated episodes that happen to reuse a generic numberless placeholder title
// (e.g. two different "Серия" placeholders far apart in a long-running list) even though they are
// not siblings of the same upload. A run of length 1 is left untouched (a lone numberless entry
// matching nothing around it isn't evidence of duplication, mirroring looksLikeQualityVariants' own
// `eps.size() < 2` guard); a run of length >= 2 collapses to its single qualityRank()-best member.
std::vector<const umedia::Channel *> collapseQualityVariantRuns(const std::vector<const umedia::Channel *> &eps) {
    // Whether `ch` is eligible to join/extend a quality-variant run: no sxxexx tag and no leading
    // digit anywhere in its title (identical per-entry gate to looksLikeQualityVariants above).
    auto isRunEligible = [](const umedia::Channel *ch) {
        return !sxxexxNumber(ch->title).second && !leadingDigitScan(ch->title).second;
    };
    auto bestOf = [](const std::vector<const umedia::Channel *> &run) {
        const umedia::Channel *best = run.front();
        int bestRank = qualityRank(best->streamUrl);
        for (const auto *ch : run) {
            const int r = qualityRank(ch->streamUrl);
            if (r > bestRank) { bestRank = r; best = ch; }
        }
        return best;
    };

    std::vector<const umedia::Channel *> out;
    std::vector<const umedia::Channel *> run;
    std::string runTitle;
    for (const auto *ch : eps) {
        const bool eligible = isRunEligible(ch);
        const std::string folded = eligible ? foldedTitle(ch->title) : std::string();
        if (!run.empty() && eligible && !folded.empty() && folded == runTitle) {
            run.push_back(ch);   // extend the current run
            continue;
        }
        // Breaking entry (or first iteration): flush whatever run was pending.
        if (run.size() >= 2) out.push_back(bestOf(run));
        else if (run.size() == 1) out.push_back(run.front());
        run.clear();
        if (eligible && !folded.empty()) {
            run.push_back(ch);
            runTitle = folded;
        } else {
            out.push_back(ch);   // not run-eligible: passes through untouched, starts no run
        }
    }
    if (run.size() >= 2) out.push_back(bestOf(run));
    else if (run.size() == 1) out.push_back(run.front());
    return out;
}

// Season number out of a season NODE's title -> N (0 if none found). Unlike episode titles, real
// umedia season nodes are always word-prefixed — "Сезон 01", "Season 01" — never a bare
// leading digit, so leadingNumber() (which only scans from the front) returns 0 for every one of them
// and getOffers's season-matching loop silently fell through to trusting umedia's own node ORDER as
// the season number. That is unsafe: umedia's season listing can have gaps (e.g. The Simpsons,
// cat_id=1428, has no "Season 32" node — Season 31 at position 31 is directly followed by Season 33 at
// position 32), so positional indexing quietly serves season 33's content while labeling it season 32.
// Take the LAST run of digits in the title instead of the first, which matches both the real
// word-prefixed form and the synthetic digit-leading fixtures ("1 сезон") already covered by tests.
int seasonLabelNumber(const std::string &title) {
    if (const auto [tagged, found] = sxxexxNumber(title); found) return tagged;
    size_t i = title.size();
    while (i > 0 && !std::isdigit((unsigned char)title[i - 1])) --i;
    size_t end = i;
    while (i > 0 && std::isdigit((unsigned char)title[i - 1])) --i;
    if (i == end) return 0;   // no digits anywhere in the title
    try { return std::stoi(title.substr(i, end - i)); } catch (...) { return 0; }
}

// Best-effort dub label from a title/filename tag (Umedia bakes the studio into the name).
// Embedded in the mkv (scenario 1), so trackIndex stays at the default 0; this only labels the UI.
// streamUrl arrives percent-encoded (umedia serves raw file URLs with %XX-escaped UTF-8, e.g.
// "...FD%5B%D0%9B%D0%B8%D1%86%D0%B5%D0%BD%D0%B7%D0%B8%D1%8F%5D..." for "...FD[Лицензия]..."), so the
// Cyrillic tags below (ОРТ, Дубляж, Лицензия) would never match the raw string — only the
// percent-decoded form contains their literal bytes. The ASCII tags survive percent-encoding
// unchanged either way.
std::vector<AudioTrack> detectDubs(const std::string &title, const std::string &streamUrl) {
    struct Tag { const char *needle; const char *id; const char *studio; };
    static const std::array<Tag, 10> tags = {{
        {"LostFilm", "lostfilm", "LostFilm"}, {"Кубик в Кубе", "kubik", "Кубик в Кубе"},
        {"HDrezka", "hdrezka", "HDrezka"}, {"NewStudio", "newstudio", "NewStudio"},
        {"BaibaKo", "baibako", "BaibaKo"}, {"Jaskier", "jaskier", "Jaskier"},
        {"Amedia", "amedia", "Amedia"}, {"ОРТ", "ort", "ОРТ"},
        {"Дубляж", "dub", "Дубляж"}, {"Лицензия", "license", "Лицензия"},
    }};
    const std::string hay = title + " " + urlDecode(streamUrl);
    for (const auto &t : tags) {
        if (hay.find(t.needle) != std::string::npos)
            return {AudioTrack{.id = t.id, .lang = "ru", .studio = t.studio, .external = false, .trackIndex = 0}};
    }
    return {};
}

std::string containerOf(const std::string &url) {
    std::string u = url;
    if (size_t q = u.find('?'); q != std::string::npos) u = u.substr(0, q);
    if (endsWithCi(u, ".m3u8")) return "hls";
    if (endsWithCi(u, ".mp4")) return "mp4";
    if (endsWithCi(u, ".mkv")) return "mkv";
    return "file";
}

} // namespace

HttpHeaders UmediaAdapter::cdnHeaders() const {
    if (!nativeAgent_.empty()) return {{"User-Agent", nativeAgent_}, {"Referer", "https://umedia.click/"}};
    // Online-cinema CDNs commonly gate on UA/Referer (docs/13). libVLC maps these to
    // :http-user-agent / :http-referrer on the client side.
    return {
        {"User-Agent", "Mozilla/5.0 (Windows NT 10.0; Win64; x64) AppleWebKit/537.36 "
                       "(KHTML, like Gecko) Chrome/124.0 Safari/537.36"},
        {"Referer", "http://umedia.click/"},
    };
}

Result<std::vector<umedia::Channel>> UmediaAdapter::fetchChannels(const std::string &ref) {
    std::string url = umedia::normalizeUrl(ref.empty() ? kRootUrl : ref, nativeAgent_.empty());
    if (!nativeAgent_.empty() && url.starts_with("http://umedia.click/"))
        url.replace(0, 4, "https");
    auto resp = http_.get(url, cdnHeaders());
    if (!resp) return resp.error();
    if (resp->status >= 200 && resp->status < 300 && umedia::isCompleteDocument(resp->body))
        return umedia::parseChannels(resp->body);
    if ((resp->status == 200 || resp->status == 403 || resp->status == 503)
        && umedia::isBrowserVerificationPage(resp->body))
        return SourceError::BrowserVerification;
    if (resp->status == 404) return SourceError::NotFound;
    if (resp->status == 429 || resp->status == 503) return SourceError::RateLimited;
    if (resp->status == 403) return SourceError::Blocked;
    if (resp->status < 200 || resp->status >= 300) return SourceError::Network;
    // A 2xx status only means the HTTP transaction completed (httplib itself already turns a
    // mid-transfer drop into a non-2xx/failed Result — see HttplibHttpClient::wrap). It does not
    // guarantee the *document* is whole: a proxy or CDN can hand back a self-consistent but
    // truncated body (correct framing, incomplete content), or the upstream script can die partway
    // through writing it. parseChannels' linear <channel> scan can't distinguish that from a
    // genuinely short category, so check the document's own closing tag first. Parse (not Network):
    // the transport succeeded, the payload just isn't trustworthy — callers/retry logic should treat
    // this like any other malformed response, not a connectivity issue.
    return SourceError::Parse;
}

SearchResult UmediaAdapter::toResult(const umedia::Channel &ch) const {
    SearchResult r;
    r.rawTitle = ch.title;
    r.isPlayable = ch.isPlayable();
    r.isBrowsable = ch.isBrowsable() && !ch.hasSearch;   // search categories aren't real titles
    r.sourceRef = ch.isPlayable() ? umedia::normalizeUrl(ch.streamUrl, true)
                                  : umedia::normalizeUrl(ch.playlistUrl, true);
    // Poster: prefer the logo, fall back to the first image in the description. Keep https for the
    // client's Qt image loader (TLS-capable); only our own XML fetches are downgraded to http.
    std::string poster = !ch.logo.empty() ? ch.logo : umedia::firstImageUrl(ch.description);
    if (!poster.empty()) r.posterUrl = umedia::normalizeUrl(poster, /*forceHttp=*/false);

    const umedia::Meta m = umedia::extractMeta(ch.description);
    if (m.year)       r.year = m.year;
    if (m.origTitle)  r.origTitle = m.origTitle;
    if (m.country)    r.country = m.country;
    if (m.genresCsv)  r.genresCsv = m.genresCsv;
    if (m.runtimeMin) r.runtimeMin = m.runtimeMin;
    return r;
}

Result<std::vector<SearchResult>> UmediaAdapter::browse(const std::string &ref) {
    auto channels = fetchChannels(ref);
    if (!channels) return channels.error();
    std::vector<SearchResult> out;
    out.reserve(channels->size());
    for (const auto &ch : *channels)
        out.push_back(toResult(ch));
    return out;
}

Result<std::vector<SearchResult>> UmediaAdapter::search(const std::string &query, const SearchHints &) {
    if (query.empty()) return std::vector<SearchResult>{};
    const std::string url = kSearchBase + urlEncode(query);
    auto channels = fetchChannels(url);
    if (!channels) return channels.error();
    std::vector<SearchResult> out;
    for (const auto &ch : *channels) {
        // Drop the leading "search again" helper node some categories prepend.
        if (ch.hasSearch && ch.isBrowsable() && !ch.isPlayable()) continue;
        out.push_back(toResult(ch));
    }
    return out;
}

Result<std::vector<MediaOffer>> UmediaAdapter::getOffers(const std::string &canonicalId,
                                                         std::optional<int> season,
                                                         std::optional<int> episode) {
    int count = 0;
    return seasonOffers(canonicalId, season, episode, count);
}

Result<std::vector<MediaOffer>> UmediaAdapter::seasonOffers(const std::string &canonicalId,
    std::optional<int> season, std::optional<int> episode, int &seasonCount) {
    seasonCount = 1;
    auto makeOffer = [&](const std::string &streamRef, const std::string &title,
                         std::optional<int> s, std::optional<int> e) {
        MediaOffer o;
        o.adapterId = id();
        o.canonicalId = canonicalId;
        o.season = s;
        o.episode = e;
        o.quality = "auto";
        o.container = containerOf(streamRef);
        o.streamRef = umedia::normalizeUrl(streamRef, /*forceHttp=*/false);   // play URL (http already)
        o.sourceRef = canonicalId;
        o.headers = cdnHeaders();
        o.audio = detectDubs(title, streamRef);
        char buf[64];
        std::snprintf(buf, sizeof buf, "umedia:%d:%d", s.value_or(0), e.value_or(0));
        o.id = std::string("umedia:") + buf;
        return o;
    };

    // Direct media ref (a movie, or an already-pinned episode stream): one offer, no fetch.
    if (isMediaUrl(canonicalId))
        return std::vector<MediaOffer>{makeOffer(canonicalId, "", season, episode)};

    auto channels = fetchChannels(canonicalId);
    if (!channels) return channels.error();

    std::vector<const umedia::Channel *> playable, browsable;
    for (const auto &ch : *channels) {
        if (ch.isPlayable()) playable.push_back(&ch);
        else if (ch.isBrowsable() && !ch.hasSearch) {
            browsable.push_back(&ch);
            const int number = seasonLabelNumber(ch.title);
            if (number > seasonCount && number <= 200) seasonCount = number;
        }
    }

    // Pick the requested episode out of a list of playable children: prefer a match on the leading
    // number in the title ("03. …" -> 3), else fall back to the 1-based positional index.
    // `*episode >= 1` used to gate this whole branch, which silently misrouted a genuine "s01e00"
    // pilot request (episode == 0, e.g. "100 шагов", cat_id=18587) into the "no episode" branch
    // below — returning eps.front() regardless of which episode was actually asked for, instead of
    // matching episode 0 by its sxxexxNumber-tagged title. `episode.has_value()` is the right guard:
    // a caller that reaches pickEpisode always means a real per-episode request (the (0,0)-means-
    // "movie" idiom is resolved by the caller BEFORE pickEpisode is invoked — see below).
    auto pickEpisode = [&](const std::vector<const umedia::Channel *> &eps)
        -> Result<std::vector<MediaOffer>> {
        // A digit-leading show title (e.g. "1812", "2017: Предсказания") can make leadingNumber()
        // read the SAME constant off every episode's title; matching on it would then let a request
        // for that constant (however unrealistic) hit the first channel in the list rather than
        // falling through to a positional NotFound. Detect that up front and skip the number match
        // entirely, relying on position only — see looksLikeConstantMisread's comment.
        const bool constantMisread = looksLikeConstantMisread(eps);
        if (episode) {
            if (!constantMisread) {
                for (const auto *ch : eps)
                    if (leadingNumber(ch->title) == *episode)
                        return std::vector<MediaOffer>{makeOffer(ch->streamUrl, ch->title, season, episode)};
            }
            // Positional fallback is a 1-based index; an unmatched episode <= 0 (never a genuine
            // 1-based position) can't be resolved positionally, so it's a clean NotFound rather than
            // an eps[-1] underflow.
            if (*episode >= 1 && static_cast<size_t>(*episode) <= eps.size()) {
                const auto *ch = eps[*episode - 1];
                return std::vector<MediaOffer>{makeOffer(ch->streamUrl, ch->title, season, episode)};
            }
            return SourceError::NotFound;
        }
        // No specific episode: all of them (a flat serial), or the first (a movie). Under a constant
        // misread, label offers by position instead of the collided leadingNumber() value — same
        // reasoning as the display-numbering call sites in server/main.cpp.
        std::vector<MediaOffer> offers;
        int pos = 0;
        for (const auto *ch : eps) {
            ++pos;
            const int num = constantMisread ? pos : leadingNumber(ch->title);
            offers.push_back(makeOffer(ch->streamUrl, ch->title, season, std::optional<int>(num)));
        }
        return offers;
    };

    // Multi-season serial: no direct episodes here, but season sub-nodes — descend one level.
    if (playable.empty() && !browsable.empty() && season && *season >= 1) {
        // Match the season node by its parsed season number (seasonLabelNumber handles both the real
        // word-prefixed "Сезон 01"/"Season 01" umedia form and digit-leading synthetic titles); only
        // fall back to positional indexing when nothing actually parsed a number, and even then never
        // clamp an out-of-range season to the last node (that would return a wrong stream).
        const umedia::Channel *seasonNode = nullptr;
        for (const auto *c : browsable)
            if (seasonLabelNumber(c->title) == *season) { seasonNode = c; break; }
        if (!seasonNode) {
            if (static_cast<size_t>(*season) <= browsable.size()) seasonNode = browsable[*season - 1];
            else return SourceError::NotFound;
        }
        auto seasonChannels = fetchChannels(seasonNode->playlistUrl);
        if (!seasonChannels) return seasonChannels.error();
        std::vector<const umedia::Channel *> eps;
        for (const auto &ch : *seasonChannels)
            if (ch.isPlayable()) eps.push_back(&ch);
        if (eps.empty()) return SourceError::NotFound;
        // Collapse any adjacent quality-variant duplicate runs before pickEpisode sees the list, so
        // its number match and positional fallback operate on real distinct episodes rather than raw
        // quality-duplicated siblings (see collapseQualityVariantRuns' comment).
        eps = collapseQualityVariantRuns(eps);
        return pickEpisode(eps);
    }

    if (playable.empty()) return SourceError::NotFound;

    // Flat episode list (or a movie node). A movie has exactly one playable candidate, so an
    // absent/non-positive episode (every movie caller uses the (season=0, episode=0) idiom — see
    // e.g. UmediaAdapter tests, JellyfinAdapter/XtreamAdapter/TorrserverAdapter callers) is safe to
    // shortcut straight to it without involving pickEpisode's per-episode number matching. But with
    // MORE than one playable candidate there is no such thing as a movie call — every request here is
    // a real per-episode lookup, and *episode == 0 can be a genuine s01e00 pilot tag (see
    // pickEpisode/sxxexxNumber), so it must go through pickEpisode's number match rather than being
    // reinterpreted as "no episode requested" and silently handed the wrong (first) file.
    if (playable.size() == 1 && (!episode || *episode < 1))
        return std::vector<MediaOffer>{makeOffer(playable.front()->streamUrl, playable.front()->title, season, episode)};
    // Same-movie-in-several-releases case (see looksLikeQualityVariants): umedia can list a single
    // film's alternate quality/format encodes as multiple sibling playable nodes with the identical
    // title and no episode tag on any of them (e.g. "Начало"/Inception cat_id=251 — a 1080p .mkv and
    // an HDRip .avi). Left to pickEpisode, that shape used to be treated exactly like a real 2-episode
    // "season" — episode==0 happened to land on eps.front() only because leadingNumber() collapses
    // "no digits" to 0 (matching an *episode==0 request by coincidence of umedia's node order), and
    // any *episode>=1 request fabricated a fake positional "episode" out of what is really just a
    // worse-quality copy of episode 1. Treat it like the single-candidate movie case above instead:
    // pick the best-ranked variant (qualityRank, same preference order as the movie catalog's own
    // qualityOf() dedup in server/main.cpp) as the one and only offer, ignoring the requested episode.
    if (playable.size() > 1 && looksLikeQualityVariants(playable)) {
        const umedia::Channel *best = playable.front();
        int bestRank = qualityRank(best->streamUrl);
        for (const auto *ch : playable) {
            const int r = qualityRank(ch->streamUrl);
            if (r > bestRank) { bestRank = r; best = ch; }
        }
        return std::vector<MediaOffer>{makeOffer(best->streamUrl, best->title, season, episode)};
    }
    if (!episode) episode = 1;   // multi-item list, no number given: default to the first episode
    return pickEpisode(playable);
}

Result<ResolvedStream> UmediaAdapter::resolveStream(const MediaOffer &offer) {
    // Umedia streams are direct files on cdnN.umedia.click — no token to mint, so resolution is the
    // identity plus CDN headers. Late binding still matters: the offer holds the node ref, so if the
    // direct URL is missing we re-walk the tree to re-derive it (handles a moved/rotated node).
    if (!offer.streamRef.empty()) {
        ResolvedStream rs;
        rs.url = offer.streamRef;
        rs.headers = offer.headers.empty() ? cdnHeaders() : offer.headers;
        rs.expiresAtMs = std::nullopt;   // direct file: no known expiry
        return rs;
    }
    if (offer.sourceRef) {
        auto offers = getOffers(*offer.sourceRef, offer.season, offer.episode);
        if (!offers) return offers.error();
        if (offers->empty() || offers->front().streamRef.empty()) return SourceError::Expired;
        ResolvedStream rs;
        rs.url = offers->front().streamRef;
        rs.headers = offers->front().headers;
        return rs;
    }
    return SourceError::NotFound;
}

} // namespace ump
