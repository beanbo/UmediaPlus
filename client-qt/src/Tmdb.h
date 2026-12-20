#pragma once
#include <QObject>
#include <QHash>
#include <QList>
#include <QPair>
#include <QSet>
#include <QString>
#include <QStringList>
#include <QVariantMap>
#include <QNetworkRequest>
#include <QtQml/qqmlregistration.h>
#include <functional>

class QJsonArray;
class QNetworkAccessManager;

// Client-side TMDB enrichment (themoviedb.org): cover backfill, per-episode stills + RU episode
// names, the "new season" hero, person search.
//
// WHERE IT TALKS TO. Three sources, first one available wins:
//   1. the TMDB relay on the home VPS — env UMP_TMDB_RELAY, else the base baked in at configure time
//      (UMP_TMDB_RELAY_DEFAULT, config.h). API at <relay>/tmdb/3, images at <relay>/img/t/p. The relay
//      adds the TMDB key itself, so NO api_key ever leaves the device in this mode — which is what
//      finally switches this class on for the TV: the key only ever lived in the desktop launcher's
//      environment, so on the TV `enabled` was false and none of this ran (covers-map, 23.09.2026).
//      Plain HTTP on purpose: it works whether or not the TLS stack is there, and a direct-mode TV
//      whose OpenSSL is missing is precisely the device that needs it.
//   2. env UMP_TMDB_KEY + the official https API (the old desktop path; UMP_TMDB_BASE/UMP_TMDB_IMG
//      override either base explicitly).
//   3. nothing: enabled == false and every method is a no-op.
// UMP_TMDB_RELAY=off (or 0/none) switches the relay off for this run.
//
// Async + cached: QML calls fetchPoster / fetchSeasonStills and reacts to posterReady /
// seasonStillsReady. The GATEWAY is the first source for episode stills and names (it overlays them
// from its own episode map and proxies the images); callers use this only to fill what the gateway
// left empty, and in direct mode.
class Tmdb : public QObject
{
    Q_OBJECT
    QML_ELEMENT
    QML_SINGLETON
    Q_PROPERTY(bool enabled READ enabled NOTIFY accessChanged)
    Q_PROPERTY(bool viaRelay READ viaRelay CONSTANT)
public:
    explicit Tmdb(QObject *parent = nullptr);

    bool enabled() const;
    Q_INVOKABLE void refreshAccess() { emit accessChanged(); }
    bool viaRelay() const { return m_viaRelay; }

    // The relay base URL (no trailing slash), or "" when there is none. Static so the direct-mode
    // image rewrite (UmediaDirect::directPoster) can use it without an instance.
    static QString relayBase();
    // A TMDB image URL (image.tmdb.org or its imagetmdb.com mirror, http or https) moved onto a host the
    // device can actually fetch from: the relay's plain-HTTP image route when there is a relay, else
    // plain-HTTP image.tmdb.org (verified 200 without TLS). Any other URL comes back unchanged.
    Q_INVOKABLE static QString reachableImageUrl(const QString &url);
    // True for a URL served by the relay. Its path carries the relay's access token, so such a URL
    // must not be handed to anything outside this process (the TV launcher's Watch Next row keeps it
    // in the system's database): whoever reads it could use the relay — the user's TMDB key quota, an
    // open image proxy on the VPS.
    Q_INVOKABLE static bool isRelayUrl(const QString &url);
    // True for an episode label that carries no real name: empty, a bare «Серия 3»/«Эпизод 3»/
    // «Episode 3» (TMDB answers that when a translation is missing), or a umedia filename label such
    // as «Сверхъестественное s09e01 LostFilm». Such a label may be replaced by a real name; anything
    // else (a Jellyfin/Plex title, a name the gateway already overlaid) must be left alone.
    // Mirrors the gateway's rule for its own overlay, so both sides agree on what "no name" means.
    Q_INVOKABLE static bool isPlaceholderEpisodeName(const QString &name);
    // True for empty or placeholder catalog descriptions («Из чарта IMDb. Ориг.: ...»,
    // «США · драма, криминал») that should be replaced by a real spoiler-free TMDB synopsis.
    Q_INVOKABLE static bool isStubDescription(const QString &desc);
    // Shorten an over-long TMDB series premise to complete sentences (≤ ~340 chars) and clean spaces.
    static QString trimSpoilerFreeOverview(const QString &raw);
    // Rank spoiler-free YouTube trailers/teasers from a TMDB videos.results array
    // (prefers Russian official Season 1 / main trailer; rejects Season 2+, finale, and recap videos).
    // Returns up to maxCount maps { key, title, lang }, best first.
    static QVariantList pickSpoilerFreeTrailers(const QJsonArray &videos, int maxCount = 5);
    static QVariantMap pickSpoilerFreeTrailer(const QJsonArray &videos);

    // Poster backfill for a title whose source gave no poster. Emits
    // posterReady(key, url) once (url "" when TMDB has nothing). `key` is the
    // caller's own routing token (echoed back in the signal). A key already asked for answers only
    // when there is a cover to hand out: an in-flight or known-empty key emits nothing, so a second
    // caller for the same card waits for the real answer instead of a synchronous "" (L11).
    // Asked at low network priority — it is backfill, and must not hold up a person search.
    Q_INVOKABLE void fetchPoster(const QString &key, const QString &title, int year,
                                 const QString &imdbId, bool isTv);

    // Per-episode preview stills AND Russian episode names for one season. Emits
    // seasonStillsReady(titleId, imdbId, season, { "<n>": "<stillUrl>" }, { "<n>": "<name>" }).
    // Placeholder names («Эпизод 3») are left out of the names map.
    Q_INVOKABLE void fetchSeasonStills(const QString &titleId, const QString &title, int year,
                                       const QString &imdbId, int season);

    // Latest-season info for the Home "new season" hero (#3). Emits latestSeasonReady(key, info) with
    // info = { seasonNumber:int, airDate:"YYYY-MM-DD", isRecent:bool (aired within ~31 days),
    //          landscapeUrl:string (16:9 backdrop; "" if none — caller then keeps the poster) }.
    Q_INVOKABLE void fetchLatestSeason(const QString &key, const QString &title, int year, const QString &imdbId);

    // A franchise comes from the actual movie's collection, not a title prefix.
    // Resolve IMDb ids lazily, only for the part a viewer chose to play.
    Q_INVOKABLE void fetchMovieCollection(const QString &key, const QString &title, int year, const QString &imdbId);
    Q_INVOKABLE void fetchMovieIdentity(const QString &key, int movieId);

    // Spoiler-free series synopsis + ranked YouTube trailers for TitleScreen.
    // Emits seriesInfoReady(key, { overview, trailerKey, trailerTitle, trailerLang, trailers }).
    Q_INVOKABLE void fetchSeriesInfo(const QString &key, const QString &title, int year, const QString &imdbId);

    // Person (actor/director) search + their filmography (#9), client-side. searchPerson emits
    // personsReady(key, [{id,name,role,profile,popularity}]); fetchPersonCredits emits
    // personCreditsReady(key, [Poster-shaped credit maps], ok). The persons cache is keyed by
    // key.trimmed().toLower(), so «Брат» and «брат » share one answer; the signal echoes the
    // caller's key as given. Both are asked at high network priority (the user is waiting on them)
    // and both answer from the cache on the next turn of the event loop, never from inside the call.
    Q_INVOKABLE void searchPerson(const QString &key, const QString &query);
    Q_INVOKABLE void fetchPersonCredits(const QString &key, int personId);

signals:
    void accessChanged();
    void movieCollectionReady(const QString &key, const QVariantMap &collection);
    void movieIdentityReady(const QString &key, int movieId, const QString &imdbId);
    void posterReady(const QString &key, const QString &url);
    // `imdbId` echoes the tconst the stills were resolved for, so the consumer can reject a late
    // cross-title delivery (two shows sharing placeholder episode numbers must never swap stills).
    // `names` is the fifth argument so handlers written for the four-argument form keep working.
    void seasonStillsReady(const QString &titleId, const QString &imdbId, int season,
                           const QVariantMap &stills, const QVariantMap &names);
    void latestSeasonReady(const QString &key, const QVariantMap &info);
    void seriesInfoReady(const QString &key, const QVariantMap &info);
    void personsReady(const QString &key, const QVariantList &persons);
    // ok = false: the request never got through (network, timeout, rate limit) — `credits` is empty
    // because we could not ask, not because the person has none. Handlers written for the
    // two-argument form keep working.
    void personCreditsReady(const QString &key, const QVariantList &credits, bool ok);

private:
    void loadMovieCollection(const QString &key, int movieId, const QString &expectedImdb);
    QHash<int, QVariantMap> m_movieCollections; // empty only after a confirmed non-member
    QHash<int, QString> m_movieImdb;
    QHash<QString, int> m_movieIds;

    // Resolve a (title|imdbId) to a TMDB tv id, then invoke cb(id, ok) (id 0 = not found). Cached on
    // ok only. `ok` is false when the lookup itself failed, so a caller can tell "TMDB has no such
    // show" (don't retry) from "we couldn't ask" (do retry) — see getJson.
    void resolveTvId(const QString &title, int year, const QString &imdbId,
                     std::function<void(int id, bool ok)> cb);
    // One title-search attempt per query in `queries`, in order, until one yields a confident match.
    void searchTvId(const QStringList &queries, int idx, const QStringList &names, int year,
                    std::function<void(int id, bool ok)> cb);
    // One-shot GET -> cb(body, ok). `ok` separates "TMDB answered, and the answer is empty/negative"
    // from "the request never got through" (timeout, DNS/VPN drop, 403 rate-limit). Callers MUST NOT
    // cache a !ok result: every cache here is permanent for the session, so remembering a transient
    // failure blanks that title's art until the app restarts. On !ok, leave the cache untouched so a
    // later re-bind retries.
    void getJson(const QString &url, std::function<void(const QJsonObject &, bool ok)> cb,
                 QNetworkRequest::Priority priority = QNetworkRequest::NormalPriority);
    // m_api + path + query, with api_key added ONLY when talking to the official API with our own key.
    // The relay supplies its key itself; a key sent to it would be used instead of its own.
    QString apiUrl(const QString &path, const QList<QPair<QString, QString>> &params = {}) const;

    QNetworkAccessManager *m_nam;
    QString m_key;
    bool m_sendKey = false;     // api_key goes on the wire (official API or an explicit mirror)
    bool m_viaRelay = false;    // m_api is the relay: keyless, and enabled() even without a key
    // API + image bases (no trailing slash): relay-derived, or UMP_TMDB_BASE / UMP_TMDB_IMG, or the
    // official hosts.
    QString m_api;
    QString m_img;
    QHash<QString, QString> m_posterCache;        // poster key -> url
    QHash<QString, int> m_idCache;                // "imdb:tt…" | "q:title|year" -> tv id
    QHash<QString, QVariantMap> m_stillsCache;    // "imdbId|titleId|season" -> { stills, names }
    // While a TMDB request for a cacheKey is in flight, every additional caller (Component.onCompleted
    // + onTidChanged, or A->B->A re-entry) is QUEUED here instead of being silently dropped — on
    // completion the result is echoed to ALL queued callers, so a new series' S1 stills never get eaten.
    struct StillsReq { QString titleId; QString imdbId; int season; };
    QHash<QString, QList<StillsReq>> m_stillsWaiters;
    QHash<QString, QVariantMap>  m_latestSeasonCache;   // #3: key -> latest-season info
    QHash<QString, QVariantMap>  m_seriesInfoCache;     // identity -> { overview, trailerKey, trailerTitle, trailerLang }
    QHash<QString, QStringList>  m_seriesInfoWaiters;   // identity -> queued caller keys
    QHash<QString, QVariantList> m_personsCache;        // #9: query -> persons
    QHash<int, QVariantList>     m_creditsCache;        // #9: personId -> credits
};
