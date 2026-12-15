#pragma once
#include <QObject>
#include <QVariant>
#include <QVariantMap>
#include <QVariantList>
#include <QStringList>
#include <QSet>
#include <QUrl>
#include <QtQml/qqmlregistration.h>
#include <memory>

#include "SearchCore.h"

class QNetworkAccessManager;
class QJsonObject;
class QTimer;

// Catalog data layer. Currently backed by a bundled JSON catalog (ported from the
// prototype's data.jsx). Later this becomes the façade over source adapters +
// TMDB identity (see docs/05-architecture.md). Exposed to QML as a singleton.
class Catalog : public QObject
{
    Q_OBJECT
    QML_ELEMENT
    QML_SINGLETON
    // Debug HUD: whether the catalog on screen is the gateway's live projection (true) — as opposed to
    // the copy of it cached on this device, or the embedded demo.
    Q_PROPERTY(bool fromGateway READ fromGateway NOTIFY originChanged)
    // Where the catalog on screen came from: "gateway" (live), "cache" (the last live projection this
    // device received, kept on disk — what direct mode shows instead of the demo), "embedded" (the
    // bundled 10-title demo; only before this device has ever reached a gateway).
    Q_PROPERTY(QString origin READ origin NOTIFY originChanged)
    // Bumped whenever the in-memory titles map gains or changes an entry. title() is an INVOKABLE, so
    // a QML binding on it re-runs only when one of its other dependencies changes — a screen already
    // showing an id kept the empty map it read before that id was known, which is what left the title
    // page blank after the player handed it a show the catalog had never heard of. Bindings that must
    // survive that read this property alongside the call.
    Q_PROPERTY(int revision READ revision NOTIFY revisionChanged)
    // Main.qml binds this to the player Loader's `active` (full screen or PiP). While it is true, the
    // foreground re-check of a stale projection waits for the player to close (refreshIfStale).
    Q_PROPERTY(bool playerOnScreen READ playerOnScreen WRITE setPlayerOnScreen NOTIFY playerOnScreenChanged)
public:
    explicit Catalog(QObject *parent = nullptr);

    // Start reading the cached projection on a worker thread (03.11.2026, startup): main() calls this right
    // after the application object exists, so the read, the JSON parse and the conversion (~0.4 MB) overlap the
    // QML engine's start instead of following it on the GUI thread. The constructor takes the result (waiting
    // for it if it is not ready yet); a cache it cannot use is read again the normal way.
    static void preloadCache();

    bool fromGateway() const { return m_origin == QLatin1String("gateway"); }
    QString origin() const { return m_origin; }
    int  revision() const { return m_revision; }
    bool playerOnScreen() const { return m_playerOnScreen; }
    void setPlayerOnScreen(bool on);

    // Async twin of recommendations(): the blocking one froze the GUI for up to 3 s at startup and
    // on every return to Home. Fire this, render when recommendationsReady arrives.
    Q_INVOKABLE void requestRecommendations(const QString &profile = QString());

    // Ask the gateway to re-crawl umedia now. The crawl itself only runs weekly on its own (it is
    // the heaviest thing we do to that site), so this is how a user who wants the new arrivals
    // today gets them. Fire-and-poll: the POST just starts it, progress arrives via
    // catalogRebuildChanged(running, message) until the gateway reports it finished.
    Q_INVOKABLE void requestCatalogRebuild();
    Q_INVOKABLE void confirmIdentity(const QString &id, const QString &tconst);

    // "Is this film playable after all?" — for a card the catalog calls «нет источника». The gateway's
    // umedia film matcher looks it up (its memo, else one live umedia search: /api/title/resolve); when it
    // is there the in-memory card turns playable at once (available, source, umedia's cover when the card
    // has none). Answers through titleResolved(id, available); asynchronous, never blocks.
    Q_INVOKABLE void requestResolve(const QString &id, const QString &requestKey = {});
    Q_INVOKABLE QString movieIdFor(const QString &imdbId) const;

    // Pull the gateway's projection again NOW (asynchronous; a byte-identical answer changes nothing).
    // For an event that is known to have changed it — a «Желаемое» download landing on the HDD
    // (Wanted::libraryUpdated) — instead of waiting for the half-hour staleness check. Held while the
    // player is on screen and done when it closes.
    Q_INVOKABLE void reloadNow();
    // The active profile changed (KidsMode): drop everything on screen and in this session — not one
    // card of the previous viewer's projection may stay — then show this profile's cached projection
    // at once, if there is one, and fetch the live one.
    Q_INVOKABLE void switchProfile();

    // Teach the in-memory catalog about a title it does not have, from metadata someone else already
    // holds. A show opened from «Продолжить просмотр» is keyed by its raw umedia ref, which is NOT a
    // catalog id — Catalog.title() returns nothing for it, so any screen driven by that map (the
    // title page) renders blank. The player knows the name, poster and year of what it is playing;
    // this lets it hand them over so the title page can be opened for such a show at all.
    // No-op when the id is already known — the real catalog entry always wins.
    Q_INVOKABLE void rememberTitle(const QVariantMap &title);

    // In direct mode a title the TV cannot reach on its own (no umedia listing to be recovered for it:
    // torrent-only, the PC's own library) comes back with available=false, so every screen treats it
    // like any other card without a source instead of offering a play button that can only fail.
    Q_INVOKABLE QVariantMap  title(const QString &id) const;
    // The tconst for a title id, from wherever it is known: the id itself (imdb_tt…), the catalog
    // entry, or a gateway series reply that named it for a bare umedia ref. "" when unknown.
    Q_INVOKABLE QString imdbIdFor(const QString &id) const;
    Q_INVOKABLE QVariantList homeRows() const;            // [{ key, title }]
    // The «Музыка» tab's own shelves from a signed-in gateway (docs/24 «Личная музыка»): [{ key, title,
    // items, tracks? }] — kept outside homeRows, which /api/catalog recomposes per viewer. Empty = none.
    Q_INVOKABLE QVariantList musicRows() const { return m_root.value(QStringLiteral("musicRows")).toList(); }
    Q_INVOKABLE QVariantList rowItems(const QString &key) const;
    Q_INVOKABLE QVariantList continueItems() const;       // merged with title art
    Q_INVOKABLE QVariantList byType(const QString &type) const;  // "movie" | "series"
    Q_INVOKABLE QVariantList episodes(const QString &id, int season) const;
    Q_INVOKABLE QList<int> knownSeasons(const QString &id) const;
    Q_INVOKABLE int episodeSeconds(const QString &id, int season, int episode, const QVariantMap &known = {}) const;
    Q_INVOKABLE QVariantList dubs() const;
    Q_INVOKABLE QStringList  sources() const;
    // Catalog titles matching `query`, ranked like the search overlay ranks them (SearchCore), as
    // title maps; "" = every catalog title in id order (TitleScreen's «Похожие» scores those).
    // Session entries — live search hits, TMDB credits registered for opening — are not part of the
    // catalog and never come back from here (B1). The search overlay itself does not call this: it
    // goes through the `Search` singleton (SearchController), which never converts to JS.
    Q_INVOKABLE QVariantList search(const QString &query) const;
    QVariantList matchingEpisodes(const QString &normalized) const;
    // Lazily resolve a umedia SERIES opened from search: the search result only carries a placeholder
    // (seasons=1, no episodes), so on open (and season switch) the detail screen calls this to pull the
    // real season count + that season's episodes from the gateway and merge them into the in-memory
    // catalog. Returns { seasons:int, episodes:[...] } on success; { notFound:true } when the gateway
    // confirms (HTTP 404) the requested season doesn't exist; otherwise an empty map (network error,
    // timeout, gateway off, or not applicable) — callers must not treat "empty" as "confirmed empty".
    // imdbId (when known) lets the gateway overlay offline RU episode names + still frames onto the
    // returned episodes — a raw cat_id ref carries no tconst, so older gateways cannot derive it
    // themselves. Empty = whatever imdbIdFor(id) knows. A reply naming the tconst ("imdbId") is kept.
    Q_INVOKABLE QVariantMap umediaSeries(const QString &id, int season, const QString &imdbId = QString());
    // Async twin of umediaSeries(): identical merge into the in-memory catalog, but no nested event
    // loop — safe to call while the player is running, and what the title page uses. Emits
    // seriesReady() when the answer landed (seasons = 0 on failure / not-applicable; notFound = the
    // gateway confirmed with a 404 that this season does not exist), so callers can re-ask
    // nextEpisode(). In direct mode it asks umedia itself; `poster` (optional) is the history entry's
    // cover, from which the umedia ref of a canonical id the catalog does not hold can be recovered.
    Q_INVOKABLE void requestSeries(const QString &id, int season, const QString &imdbId = QString(),
                                   const QString &poster = QString(), const QString &deviceListing = QString());
    // What plays after (id, season, episode), answered from the in-memory catalog alone — never
    // blocks, never fabricates an episode list. Returns {} when the title provably has nothing after
    // this episode (a movie, or the last episode of the last season); otherwise
    // { s, e, title, still, guessed }. `guessed` = derived WITHOUT a real listing for this season
    // (an out-of-catalog series the user never opened through the title page), i.e. "probably e+1" —
    // the caller can refine it by firing requestSeries() and asking again on seriesReady().
    Q_INVOKABLE QVariantMap nextEpisode(const QString &id, int season, int episode) const;
    // #9 person search: register a TMDB-credit card into the in-memory catalog so the detail screen
    // (Catalog.title(id)) isn't blank when opening a credit that has no umedia/local source.
    Q_INVOKABLE void registerTitle(const QVariantMap &t);
    // Offline download: ask the PC-gateway to cache this title/episode locally (plays during an
    // internet outage). download() fires the request; downloadStatus() reports the current state
    // ("none" | "downloading" | "done" | "error"). Both no-op/"none" when the gateway is off.
    // Live-TV channels (I14) from the gateway's /api/channels (Xtream live + an M3U playlist). Each is
    // {name, url, logo, group, source} with a directly-playable URL — NOT catalog titles. Empty when the
    // gateway is off or no IPTV source is configured. Blocking with a short timeout; call from a Loader.
    Q_INVOKABLE QVariantList channels();
    // History-driven "Потому что вы смотрели" rows from the gateway's /api/recommendations (same
    // {key,title,items:[ids]} shape as homeRows, so HomeScreen renders them with no extra code). Empty
    // when the gateway is off or there's no engaged history (cold-start Home stays unchanged).
    Q_INVOKABLE QVariantList recommendations(const QString &profile = QString());
    Q_INVOKABLE void    download(const QString &id, int s, int e, const QString &title);
    // Blocking (nested event loop, up to 4 s) — kept for callers that cannot wait for a signal.
    // Anything on screen uses requestDownloadStatus() instead.
    Q_INVOKABLE QString downloadStatus(const QString &id, int s, int e);
    // Async twin of downloadStatus(): the same /api/downloads read on the shared NAM, answered via
    // downloadStatusReady(id, s, e, status). With the gateway unset or down it answers "none" at once
    // — but on the next turn of the event loop, never from inside the call. Opening a title used
    // to freeze the page for this 300 ms after it appeared (B28).
    Q_INVOKABLE void    requestDownloadStatus(const QString &id, int s, int e);
    Q_INVOKABLE void    removeDownload(const QString &id, int s, int e);
    // Prefer the catalog's own featured id (the umedia projection sets it); fall back to the
    // prototype's "fallout", then to the first title so the hero is never empty.
    Q_INVOKABLE QString      featuredId() const {
        const QString f = m_root.value("featuredId").toString();
        if (!f.isEmpty()) return f;
        const QVariantMap titles = titlesMap();
        if (titles.contains(QStringLiteral("fallout"))) return QStringLiteral("fallout");
        return titles.isEmpty() ? QString() : titles.constBegin().key();
    }

signals:
    void recommendationsReady(const QVariantList &rows);
    // running = the crawl is still going; message = what to show the user right now.
    void catalogRebuildChanged(bool running, const QString &message);
    void identitySaved(const QString &id, bool ok, const QString &error);
    // A season listing was merged (or failed: seasons == 0) for this title. notFound: the gateway
    // confirmed (404) that the season does not exist — distinct from "could not ask". Handlers
    // written for the three-argument form keep working.
    void seriesReady(const QString &id, int season, int seasons, bool notFound);
    // Answer to requestDownloadStatus(): "none" | "downloading" | "done" | "error".
    void downloadStatusReady(const QString &id, int s, int e, const QString &status);
    // Answer to requestResolve(): available = the card plays now (it was patched in memory).
    void titleResolved(const QString &id, bool available);
    void movieSourceReady(const QString &requestKey, const QString &id, bool available);
    void revisionChanged();
    void originChanged();
    void playerOnScreenChanged();

public:
    // ---- for SearchController (C++ only, not invokable) -----------------------------------------
    // The /api/imdb/lookup URL for a query; empty when the gateway path is unusable (switched off,
    // unconfigured, or behind the breaker) — the search then stays local.
    QUrl lookupUrl(const QString &q) const;
    // A lookup reply → catalog-shaped hit maps, in the gateway's order. Every hit is also merged into
    // the titles map, tagged `_session: true` (so Title/Player can open it, while byType(), search()
    // and the search index skip it); a discovery hit (not playable) gets seasons = 0. `arraySize`
    // receives the reply's own length — 120 means the gateway stopped at its cap (SearchCore::kLiveCap).
    QVariantList mergeLookupHits(const QByteArray &body, int *arraySize = nullptr);
    // The immutable local search index over the catalog, rebuilt lazily — on the first call after
    // the revision (or direct mode) changed, never per keystroke. `rebuilt` (optional) reports
    // whether this call had to rebuild it (the search trace times that separately).
    std::shared_ptr<const SearchCore::Index> searchIndex(bool *rebuilt = nullptr) const;

private:
    QVariantMap nextInCatalog(const QString &id, int season, int episode) const;
    QString gatewayBase() const;   // "http://<ip>:8770" when the gateway is enabled, else ""
    // Shared by umediaSeries() and requestSeries(): the /api/umedia/series URL for this id (a raw
    // umedia ref or a YouTube Music card goes out as ref=, a canonical imdb_<tconst> as id=), and the
    // merge of the reply into m_root. mergeSeries returns the season count the gateway reported.
    QUrl seriesUrl(const QString &id, int season, const QString &imdbId) const;
    // fromDirect: the listing came from umedia itself (direct mode) — file-name labels, no stills or
    // runtimes — and must not outrank the projection's copy of that season (adoptRoot).
    int  mergeSeries(const QString &id, int season, const QJsonObject &reply, bool fromDirect = false);
    static bool gatewayResolvableSeries(const QString &id);   // a ref the gateway can browse
    QVariantMap titlesMap() const { return m_root.value("titles").toMap(); }
    void pollCatalogRebuild(int attempt);   // /api/health every 3 s while a crawl is running
    QUrl catalogUrl() const;  // /api/catalog for the current profile (+hideWatched); empty = no gateway
    bool loadFromGateway();   // pull /api/catalog from the PC-gateway (blocking; only with no cache yet)
    void requestReload();     // the same pull, asynchronous — replaces the catalog only when it changed
    // Back in the foreground (or the player closed after such a return): requestReload() when the
    // live projection was last confirmed more than half an hour ago. A TV app lives for days, and
    // without this a shelf the gateway added meanwhile stayed invisible until the app was restarted.
    void refreshIfStale();
    // Validate + adopt a /api/catalog body. False (and nothing changed) on a shapeless or empty
    // projection; also false when it is byte-identical to what is already on screen.
    bool acceptGatewayBody(const QByteArray &body, bool verifiedKids = false);
    void refreshUnet();
    bool m_loadingUnet = false;
    qint64 m_unetChecked = 0;
    void loadEmbedded();      // bundled qrc catalog (fallback)
    // The last live projection, kept on disk (UMP_CACHE_DIR or the platform cache dir): what the app
    // shows at once on the next start while the live one is fetched, and what direct mode shows
    // instead of the ten-title demo when the PC is off.
    QString cacheFile() const;
    bool loadCache();
    void writeCache(const QByteArray &body, const QByteArray &sha1);
    // Swap in a fresh projection without losing what this session merged on top of the old one
    // (search hits, titles handed over by the player, season listings already fetched).
    void adoptRoot(QVariantMap fresh);
    void setOrigin(const QString &o);
    // Direct mode: can the TV play this title without the gateway (is there a umedia listing to be
    // recovered for it)? When not, the title is reported unavailable.
    void applyDirectOverlay(const QString &id, QVariantMap &t) const;
    void bumpRevision();      // coalesced: one revisionChanged per event-loop turn (Catalog.cpp)
    void flushRevision();     // emits a pending bump now
    // requestReload's off-thread half: the parsed body, adopted here on the GUI thread.
    struct Parsed;
    void finishReload(const QUrl &curl, const QByteArray &body, const QByteArray &etag,
                      const std::shared_ptr<Parsed> &p);
    QVariantMap m_root;
    int  m_revision = 0;
    bool m_bumpPending = false;
    QByteArray m_etag;                        // the gateway's ETag for the projection on screen
    QString m_origin = QStringLiteral("embedded");
    QByteArray m_bodySha1;                    // hash of the projection on screen (cache or live) — a
                                              // reload that brings the same bytes changes nothing
    bool m_reloading = false;
    qint64 m_liveAtMs = 0;                    // when the gateway last confirmed the projection on
                                              // screen (adopted it, or sent the same bytes); 0 = never
    qint64 m_reloadSentMs = 0;                // when requestReload() last went out, whatever asked
    QTimer *m_settle = nullptr;               // the short wait between "active again" and the check
    bool m_playerOnScreen = false;
    bool m_refreshAfterPlayer = false;        // a stale check came while the player was up
    bool m_reloadAfterPlayer = false;         // a reloadNow() came while the player was up
    bool m_direct = false;                    // mirror of UmediaDirect::active (read on every title())
    QSet<QString> m_sessionIds;               // titles merged into m_root this session (search/player)
    QSet<QString> m_mergedSeriesIds;          // ids whose season listings were merged this session
    QSet<QString> m_directSeasons;            // "id|season" of those merged from umedia (direct mode)
    QNetworkAccessManager *m_nam = nullptr;   // reused by the async calls (recommendations)
    // searchIndex() cache: the index and the revision / direct-mode state it was built for.
    struct EpisodeSearchEntry {
        QString show, name, normalized, still;
        int season, episode, seconds;
    };
    void buildEpisodeSearchIndex() const;
    mutable QList<EpisodeSearchEntry> m_episodeSearch;
    mutable bool m_episodeSearchReady = false;
    mutable std::shared_ptr<const SearchCore::Index> m_searchIndex;
    mutable int  m_indexRevision = -1;
    mutable bool m_indexDirect = false;
};
