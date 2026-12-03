#pragma once
// Pure search logic for the search overlay: text normalization, the immutable local index with its
// ranking, the browse sample, the local+live merge and the live-answer cache with prefix narrowing.
// No QML, no network, no Catalog: Catalog feeds it plain title maps, SearchController drives it, and
// tests/search_core links THIS file (plus SearchModel) and nothing else. Keep it that way — every rule
// here is unit-tested there, which is the only reason it can change without a TV in hand.
#include <QHash>
#include <QList>
#include <QString>
#include <QStringList>
#include <QVariantMap>
#include <functional>
#include <memory>

namespace SearchCore {

// The client's search normalizer (was file-local in Catalog.cpp; behaviour unchanged): Unicode
// lowercase, ё→е, ъ/ь dropped (users omit them: "сверхестественное"), "&"→"and", every run of
// non-letter/non-digit → one space, trimmed, and ONE leading English article (the/a/an) dropped.
QString normForSearch(const QString &s);

// Mirror of the gateway's umpgw::lookupNorm (server/EpisodeMeta.h) — the normalizer /api/imdb/lookup
// matches with. Only ASCII and Cyrillic are folded (any other character is kept as is, exactly like
// the server keeps those bytes), no article drop. Narrowing a cached live answer must use THIS, not
// normForSearch, or it would disagree with what the gateway itself would have answered.
QString lookupNorm(const QString &s);

// Unicode code points (a surrogate pair counts once): the live-search minimum is in letters, and one
// Cyrillic letter is one QChar but two UTF-8 bytes — the gateway's byte count got that wrong (L9).
int codePoints(const QString &s);

// A TorrServer card is titled by its raw release name: «Окно во двор / Rear Window (Альфред Хичкок)
// [1954 г., триллер, детектив, DVDRip]». Its clean title is the text before " / ", "[", "(" or " - ";
// `orig` (optional) receives the part after the first " / ", cut the same way ("Rear Window").
QString cleanTorrentTitle(const QString &raw, QString *orig = nullptr);

// The normalized genre plus its RU↔EN aliases ("Drama" → {"drama", "драма"}), so the «Драма» chip
// finds the IMDb-tagged titles and «Crime» finds the umedia-tagged ones.
QStringList genreForms(const QString &genre);
// True when the normalized query IS a genre name (either language). Such a query is a genre filter
// over the local catalog, not a title search: the IMDb lookup would only add series with the word in
// their title («драма» inside «мелодрама»), so it never goes live.
bool isGenreQuery(const QString &nq);

// One search result: everything the results grid displays, the keys it is matched and deduplicated
// by, and the whole title map for opening it.
struct Item {
    // Displayed (SearchModel roles).
    QString id;
    QString title;
    int     year = 0;
    QString genre;          // first genre, or ""
    QString poster;
    double  imdb = 0.0;
    bool    available = true;
    QString type;
    QString source;
    QString g0, g1;
    QString posterKey;      // imdbId, else id#title|year — Poster.qml's _pkey formula
    // Identity and matching.
    QString     origTitle;
    QString     imdbId;
    QStringList genres;     // as the source spells them (reuse check on rebuild)
    QString     nTitle;     // normForSearch(title) — of the CLEAN title for a torrent release name
    QString     nOrig;      // normForSearch(origTitle), or of the torrent's derived original title
    QStringList nGenres;    // genreForms() of every genre, deduplicated
    QString     lookupHay;  // live hits only: lookupNorm(title) [+ ' ' + lookupNorm(origTitle)]
    QVariantMap full;       // the title map itself (implicitly shared) — SearchModel::get()

    // Equal on everything the grid shows: a row whose display did not change emits nothing.
    bool sameDisplay(const Item &o) const;
};

QString posterKeyFor(const QString &id, const QString &title, int year, const QString &imdbId);
// A catalog / live-hit / TMDB-credit map → Item, with nTitle/nOrig/nGenres/posterKey computed.
Item itemFromMap(const QString &id, const QVariantMap &t);
// Adds lookupHay (live hits only — the local index never needs it).
void prepareLive(Item &it);

// Local match rank of one title for a normalized query, -1 = no match:
//   0 exact title or origTitle; 1 prefix of either; 2 substring of either, or every query token in
//   one of them; 3 a digit query that prefixes the year, or a genre (alias) match.
int rankOf(const Item &e, const QString &nq, const QStringList &tokens, bool digits);
// Every item that matches, stably sorted by rank, then imdb descending, then year descending.
QList<Item> rankItems(const QList<Item> &items, const QString &nq);
void filterLiveYear(QList<Item> &items, const QString &normalized);

// Immutable local index over the catalog's titles. Rebuilt by Catalog per revision (lazily, on the
// next search), never per keystroke: everything the matcher compares is precomputed here.
class Index
{
public:
    // The direct-mode overlay (Catalog::applyDirectOverlay), applied once per title per build.
    using Overlay = std::function<void(const QString &id, QVariantMap &t)>;
    // `titles` is the catalog titles map; entries tagged `_session: true` (live search hits, TMDB
    // credits registered for opening) are skipped — they are not part of the catalog (B1).
    // `homeIds` = the Home rows' ids in screen order; the browse sample is the first `browseSize`
    // available ones, topped up by rating. `prev` lets an unchanged title keep its normalized
    // strings, so the rebuild after a season merge costs string compares, not normalization.
    static std::shared_ptr<const Index> build(const QVariantMap &titles, const QStringList &homeIds,
                                              const Overlay &overlay = {}, const Index *prev = nullptr,
                                              int browseSize = 18);

    // "" → the browse sample; otherwise rankItems() over the catalog.
    QList<Item> match(const QString &nq) const;
    const QList<Item> &entries() const { return m_entries; }   // map (id) order
    const QList<Item> &browse() const { return m_browse; }
    const Item *find(const QString &id) const;
    int size() const { return int(m_entries.size()); }

private:
    QList<Item> m_entries;
    QList<Item> m_browse;
    QHash<QString, int> m_byId;
};

// Local matches first — playable right here, the user's own library on top — then every live hit
// that is not the same title again (same imdbId, or same normalized title with the year within ±1,
// a missing year matching any). When the two ARE the same title, the playable one takes the slot.
QList<Item> merge(const QList<Item> &local, const QList<Item> &live);

// ---- live answers --------------------------------------------------------------------------------
// The gateway stops at 120 hits; an answer that long may be truncated, so filtering it for a longer
// query is only a preview. A shorter one is complete, and filtering it IS the gateway's answer —
// unless the filter drops a playable hit (see narrowIsAuthoritative).
constexpr int kLiveCap = 120;

// The gateway's own predicate (server/main.cpp normMatches): the whole query is a substring of the
// hit's lookupHay, or every token of it is.
bool liveMatches(const Item &hit, const QString &nq, const QStringList &tokens);
// The hits of a cached answer for a prefix of `nq` that the gateway would return for `nq` itself,
// in the same order. Exact for an uncapped answer (see kLiveCap) that keeps its playable hits.
QList<Item> narrow(const QList<Item> &hits, const QString &nq);
// Whether `narrowed` (= narrow(hits, …) of an UNCAPPED answer) is exactly what the gateway would
// answer for the longer query. The lookup is not a pure filter: it hands each umedia ref to the
// FIRST matching IMDb entry only, skips later entries with the same ref, and appends the provider's
// own crawl entry only for a ref nobody claimed. When the longer query drops the claimant, the ref
// goes to an entry the prefix answer never held — «нин» lists cat_id=10270 as «LEGO Ниндзяго», and
// «ниндзяго мастера кружитцу» gets it as the umedia entry «Ниндзяго: Мастера Кружитцу», which no
// filter of the «нин» answer can produce. A filter that keeps every playable (ref-holding) hit
// keeps every claimant, so nothing can be handed over; one that drops a playable hit is a preview.
bool narrowIsAuthoritative(const QList<Item> &hits, const QList<Item> &narrowed);

struct LiveAnswer {
    QList<Item> hits;
    bool   capped = false;
    qint64 atMs = 0;        // when it arrived (TTL)
};

// Small LRU of live answers keyed by normalized query.
class LiveCache
{
public:
    explicit LiveCache(int capacity = 64, qint64 ttlMs = 15 * 60 * 1000)
        : m_capacity(capacity), m_ttlMs(ttlMs) {}
    // The answer for exactly nq (refreshes its LRU slot), or nullptr (absent or expired).
    const LiveAnswer *exact(const QString &nq, qint64 nowMs);
    // The longest cached STRICT prefix of nq, preferring an uncapped answer over a longer capped one
    // (the uncapped one narrows authoritatively). key empty = none.
    struct Prefix { QString key; const LiveAnswer *answer = nullptr; };
    Prefix bestPrefix(const QString &nq, qint64 nowMs) const;
    void put(const QString &nq, LiveAnswer a);
    int  size() const { return int(m_map.size()); }
    void clear() { m_map.clear(); m_order.clear(); }

private:
    int m_capacity;
    qint64 m_ttlMs;
    QHash<QString, LiveAnswer> m_map;
    QStringList m_order;    // least recently used first
};

} // namespace SearchCore
