#pragma once
// DIRECT MODE (#fallback): talk to umedia.click from the TV itself when the gateway is unreachable.
//
// Why this can exist at all: core/domain.h states the intent outright — "Plain std C++ so core/ can
// be linked by the Qt client, the headless server, and unit tests alike". UmediaAdapter + UmediaXml
// pull in nothing but the standard library and the IHttpClient port, so the client links the SAME
// adapter the gateway runs. There is no second umedia parser to drift (the audit flagged the
// existing adapter↔server duplication as a live fragility — this deliberately does not add a third).
//
// What direct mode covers, and nothing more: the «Продолжить» row (local progress.json already
// carries title/poster/year/type/imdbId), the shelves of the catalog cached from the gateway's last
// projection (Catalog: only titles with a recoverable umedia listing stay playable), the episode list
// of a show, and playback with resume. RU episode names and stills come from the TMDB relay instead
// of the gateway's episode map (Tmdb.h). Everything else the GATEWAY computes is off — IMDb search,
// torrent sources, downloads, recommendations, profile and watchlist sync, remote control, OTA.
//
// THREADING: UmediaAdapter is synchronous, and a umedia walk is 1-3 s. All of it runs on a worker
// thread; the GUI thread only ever waits on a bounded nested loop (resolveNow) or gets a signal.
#include <QJSEngine>
#include <QNetworkAccessManager>
#include <QObject>
#include <QSet>
#include <QQmlEngine>
#include <QString>
#include <QStringList>
#include <QThread>
#include <QTimer>
#include <QVariantList>
#include <QVariantMap>
#include <QtQml/qqmlregistration.h>

#include <memory>
#include <type_traits>

// Included rather than forward-declared: moc's generated TU registers the metatype for this header's
// QObjects, which instantiates their destructors — and a unique_ptr member cannot be destroyed
// through an incomplete type. Both headers are tiny and Qt-free, so this costs nothing.
#include "QtHttpClient.h"
#include "sources/UmediaAdapter.h"

// ---- worker (lives on the private thread) -------------------------------------------------------
class UmediaDirectWorker : public QObject
{
    Q_OBJECT
public:
    UmediaDirectWorker() = default;
    ~UmediaDirectWorker() override;

public slots:
    // season's episodes as [{ n, title, dur, ga }] — see the .cpp for why the title comes from the
    // stream filename rather than a second tree walk.
    void doEpisodes(const QString &ref, int season, quint64 serial);
    void doResolve(const QString &ref, int season, int episode, const QString &token);

signals:
    void episodesDone(quint64 serial, const QString &ref, int season, const QVariantList &episodes,
                      int seasonCount, const QString &error);
    void resolveDone(const QString &token, const QVariantMap &result);

private:
    void ensureAdapter();   // built lazily ON this thread — QNetworkAccessManager is thread-affine

    std::unique_ptr<ump::QtHttpClient> m_http;
    std::unique_ptr<ump::UmediaAdapter> m_adapter;
};

// ---- QML-facing singleton (GUI thread) ----------------------------------------------------------
class UmediaDirect : public QObject
{
    Q_OBJECT
    QML_ELEMENT
    QML_SINGLETON
    // Whether the client is using umedia directly. The catalog uses this to filter playable titles.
    Q_PROPERTY(bool active READ active NOTIFY activeChanged)
    Q_PROPERTY(bool manualCheckAvailable READ manualCheckAvailable CONSTANT)
public:
    // NO default argument, on purpose: see create() below. instance() is the only caller.
    explicit UmediaDirect(QObject *parent);
    ~UmediaDirect() override;

    bool active() const { return m_active; }
    bool manualCheckAvailable() const;

    // The one instance, shared by QML and the C++ call sites (Streams.h, Catalog.cpp, ProgressStore).
    static UmediaDirect *instance();

    // QML singletons are created lazily, and so are Catalog, ProgressStore and Streams — which ask for
    // instance() from their own constructors. Without this hook whichever came second would build a
    // second UmediaDirect with its own worker and probe timer. QML and playback would then observe
    // mode changes on different ticks.
    // Qt only calls create() when the type is NOT default-constructible — it checks for a default
    // constructor first (qqmlprivate.h, singletonConstructionMode) and would otherwise `new` a second
    // object behind this hook's back, which is exactly what happened while the constructor still had
    // `parent = nullptr` (every transition logged twice). The static_assert below the class holds it.
    static UmediaDirect *create(QQmlEngine *, QJSEngine *)
    {
        UmediaDirect *p = instance();
        QJSEngine::setObjectOwnership(p, QJSEngine::CppOwnership);   // owned by qApp, not the engine
        return p;
    }

    // Ask the gateway whether it is there, with the 5 s budget the fallback contract specifies. No
    // answer in time = direct mode, immediately (umpGatewayMarkDown), without waiting for three
    // separate calls to fail. Runs on its own — nothing blocks on it. Called at startup, whenever
    // the direct mode setting changes, and every 15 s while direct mode is active so a gateway
    // that comes back is picked up without a restart (the only way out of "auto" direct mode: it
    // does not lapse with the breaker — UmediaDirect::refreshActive).
    Q_INVOKABLE void probe();
    void reportGatewayStatus(bool reachable, bool immediateDown = false);

    // The umedia listing ref for a history entry, or "" when it cannot be recovered.
    //
    // History carries TWO id shapes: the umedia ref itself
    // ("http://umedia.click/modules/tv/serials.php?cat_id=6062") and a canonical catalog id
    // ("imdb_tt0417299"). Only the gateway holds the canonical→ref map, so for canonical ids we fall
    // back to the poster URL, which the gateway wrote as
    // "…/api/img?u=https%3A%2F%2Fumedia.click%2Fimages%2Fcatalog%2F11869_img.jpg" — the cat_id is
    // right there. New entries get a real "ref" field written at play time (ProgressStore::save), so
    // this poster archaeology only ever serves history recorded before that existed.
    Q_INVOKABLE static QString refFor(const QString &id, const QString &poster = QString(),
                                      const QString &ref = QString());

    // "…/api/img?u=<encoded>" -> "<decoded>", so a gateway-proxied poster still loads with the
    // gateway down — and then moved onto a plain-HTTP host the device can reach without TLS:
    // umedia.click https→http, TMDB images (image.tmdb.org / imagetmdb.com) → the TMDB relay's image
    // route. Any other URL is returned as is.
    Q_INVOKABLE static QString directPoster(const QString &url);

    // Blocking, hard-capped — for the one call the user explicitly asked for (pressing play). The
    // network happens on the worker thread, so a wedged socket cannot hold the GUI past budgetMs.
    // Returns the SAME map shape as Streams::resolve: { videoUrl, container, source, userAgent,
    // referer, audio } on success, { errorMessage, retryable } on failure.
    QVariantMap resolveNow(const QString &ref, int season, int episode, int budgetMs);

    Q_INVOKABLE void requestEpisodes(const QString &ref, int season);
    Q_INVOKABLE void resolveAsync(const QString &ref, int season, int episode, const QString &token);
    Q_INVOKABLE bool showManualCheck(const QString &request);
    Q_INVOKABLE void cancelManualCheck(const QString &request);

signals:
    void episodesReady(const QString &ref, int season, const QVariantList &episodes, int seasonCount);
    void episodesFailed(const QString &ref, int season, const QString &error);
    void resolvedReady(const QString &token, const QVariantMap &result);
    void manualCheckClosed(const QString &request, const QString &choice);
    void activeChanged();

private:
    void refreshActive();

    QThread m_thread;
    UmediaDirectWorker *m_worker = nullptr;
    quint64 m_serial = 0;                 // request counter (resolveNow's private tokens)
    QSet<QString> m_pendingEpisodes;      // "ref|season" walks queued or running (deduplicated)
    bool m_active = false;
    QNetworkAccessManager *m_probeNam = nullptr;
    bool m_probing = false;               // one probe at a time
    QTimer *m_tick = nullptr;
    int m_sinceProbe = 0;
};

// Outside the class: inside its body the type is still incomplete, and the trait would be ill-formed.
static_assert(!std::is_default_constructible_v<UmediaDirect>,
              "Qt prefers a default constructor over create(): QML would build a second UmediaDirect");
