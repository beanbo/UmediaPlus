#include "UmediaDirect.h"

#include "QtHttpClient.h"
#include "sources/UmediaAdapter.h"
#include "AviProbe.h"
#include "config.h"

#include "GatewayAuth.h"
#include "Tmdb.h"   // relay-aware TMDB image rewrite for direct-mode covers

#include <QCoreApplication>
#include <QDebug>
#include <QEventLoop>
#include <QFileInfo>
#include <QNetworkProxy>
#include <QNetworkReply>
#include <QNetworkRequest>
#include <QRegularExpression>
#include <QTimer>
#include <QUrl>
#include <QUrlQuery>

#include <optional>
#if defined(Q_OS_ANDROID)
#include <QJniObject>
#include <QtCore/qnativeinterface.h>
#endif

namespace {

// A umedia listing ref, built from a cat_id. The site has moved this path before
// (serials.php → search.php), which is why the gateway compares listings by cat_id ONLY
// (umediaCatKey/sameUmediaRef in server/main.cpp). We emit the serials.php form because that is
// what the live API answers today (verified 2026-08-14: season 7 of cat_id=6062, 23 episodes).
QString refFromCatId(const QString &catId)
{
    return QStringLiteral("http://umedia.click/modules/tv/serials.php?cat_id=") + catId;
}

// Episode label from the stream filename. The gateway's own /api/umedia/series shows exactly this
// string ("Сверхъестественное s07e08 LostFilm"), because it comes from the same umedia channel
// title that names the file. Deriving it here keeps direct mode from needing a SECOND tree walk
// just for display text — getOffers already returned every episode of the season with its number.
QString labelFromStreamRef(const QString &streamRef, int episode)
{
    const QString path = QUrl(streamRef).path();
    QString base = QUrl::fromPercentEncoding(QFileInfo(path).completeBaseName().toUtf8()).trimmed();
    if (base.isEmpty())
        return QStringLiteral("Серия %1").arg(episode);
    return base;
}

QVariantList audioToVariant(const std::vector<ump::AudioTrack> &tracks)
{
    QVariantList out;
    for (const auto &a : tracks) {
        QVariantMap m;
        const QString studio = QString::fromStdString(a.studio);
        m.insert(QStringLiteral("id"), QString::fromStdString(a.id));
        m.insert(QStringLiteral("lang"), QString::fromStdString(a.lang));
        m.insert(QStringLiteral("studio"), studio);
        m.insert(QStringLiteral("external"), a.external);
        // The legacy quartet the QML player actually reads (name/source/url/other) — same mapping
        // server/main.cpp::toJson uses, so a direct-mode reply is indistinguishable to PlayerScreen.
        m.insert(QStringLiteral("name"), studio);
        m.insert(QStringLiteral("source"), studio);
        m.insert(QStringLiteral("url"), a.audioUrl ? QString::fromStdString(*a.audioUrl) : QString());
        m.insert(QStringLiteral("other"), a.external);
        if (a.trackIndex)
            m.insert(QStringLiteral("trackIndex"), *a.trackIndex);
        out.push_back(m);
    }
    return out;
}

QString errorText(ump::SourceError e)
{
    switch (e) {
    case ump::SourceError::Network:     return QStringLiteral("umedia не отвечает");
    case ump::SourceError::NotFound:    return QStringLiteral("в этом сезоне нет такой серии");
    case ump::SourceError::Parse:       return QStringLiteral("umedia ответил непонятным форматом");
    case ump::SourceError::RateLimited: return QStringLiteral("umedia просит подождать");
    case ump::SourceError::Blocked:     return QStringLiteral("umedia отказал в доступе");
    case ump::SourceError::BrowserVerification: return QStringLiteral("Umedia просит подтвердить доступ в браузере");
    case ump::SourceError::Expired:     return QStringLiteral("ссылка устарела");
    case ump::SourceError::Unsupported: return QStringLiteral("источник не поддерживает это");
    }
    return QStringLiteral("не удалось получить поток");
}

// Transient vs terminal, mirroring doResolve's retryable flag so the player's error overlay reads
// the same in both modes ("попробуйте ещё раз" vs "этого здесь нет").
bool isRetryable(ump::SourceError e)
{
    return e == ump::SourceError::Network || e == ump::SourceError::RateLimited
           || e == ump::SourceError::Expired;
}

} // namespace

// ---- worker -------------------------------------------------------------------------------------

UmediaDirectWorker::~UmediaDirectWorker() = default;

void UmediaDirectWorker::ensureAdapter()
{
    if (m_adapter)
        return;
    // Both are created HERE, on the worker thread: QNetworkAccessManager is thread-affine and would
    // silently refuse to deliver replies if it were built on the GUI thread and used from this one.
    m_http = std::make_unique<ump::QtHttpClient>();
    if (umpTvSeriesPlayback())
        m_adapter = std::make_unique<ump::UmediaAdapter>(*m_http, "UmediaPlus/" UMP_VERSION_NAME " (Android TV)");
    else
        m_adapter = std::make_unique<ump::UmediaAdapter>(*m_http);
}

void UmediaDirectWorker::doEpisodes(const QString &ref, int season, quint64 serial)
{
    ensureAdapter();
    // episode = nullopt asks the adapter for EVERY episode of the season, each offer already
    // carrying its resolved number. That one call reproduces the whole gateway-side descent
    // (multi-season node pick, leading-number match, constant-misread guard, positional fallback)
    // without a line of it living here.
    int seasonCount = 1;
    auto offers = m_adapter->seasonOffers(ref.toStdString(), season, std::nullopt, seasonCount);
    if (!offers) {
        emit episodesDone(serial, ref, season, {}, 0, errorText(offers.error()));
        return;
    }
    QVariantList out;
    for (const auto &o : *offers) {
        const int n = o.episode.value_or(0);
        if (!o.episode.has_value() || n < 0)
            continue;   // a movie-shaped node has no episode numbering — not an episode list
        QVariantMap e;
        e.insert(QStringLiteral("n"), n);
        e.insert(QStringLiteral("title"), labelFromStreamRef(QString::fromStdString(o.streamRef), n));
        e.insert(QStringLiteral("dur"), QString());     // runtime is gateway-side metadata
        e.insert(QStringLiteral("ga"), (n * 16) % 360); // same cheap gradient spread the gateway uses
        e.insert(QStringLiteral("watched"), false);     // filled in by TitleScreen from local history
        e.insert(QStringLiteral("current"), false);
        e.insert(QStringLiteral("progress"), 0.0);
        out.push_back(e);
    }
    emit episodesDone(serial, ref, season, out, seasonCount, QString());
}

void UmediaDirectWorker::doResolve(const QString &ref, int season, int episode, const QString &token)
{
    ensureAdapter();
    QVariantMap out;
    auto offers = m_adapter->getOffers(ref.toStdString(), season, episode);
    if (!offers || offers->empty()) {
        const ump::SourceError err = offers ? ump::SourceError::NotFound : offers.error();
        out.insert(QStringLiteral("httpStatus"), 0);
        out.insert(QStringLiteral("retryable"), isRetryable(err));
        out.insert(QStringLiteral("errorMessage"), errorText(err));
        if (err == ump::SourceError::BrowserVerification) out.insert(QStringLiteral("browserVerification"), true);
        emit resolveDone(token, out);
        return;
    }
    const ump::MediaOffer &offer = offers->front();
    auto stream = m_adapter->resolveStream(offer);
    if (!stream) {
        out.insert(QStringLiteral("httpStatus"), 0);
        out.insert(QStringLiteral("retryable"), isRetryable(stream.error()));
        out.insert(QStringLiteral("errorMessage"), errorText(stream.error()));
        emit resolveDone(token, out);
        return;
    }
    // Same key set parseStreamReply produces, so PlayerScreen cannot tell the two paths apart.
    out.insert(QStringLiteral("videoUrl"), QString::fromStdString(stream->url));
    out.insert(QStringLiteral("container"), QString::fromStdString(offer.container));
    // "umedia" — identical to the gateway's adapter id. The resume key embeds the dub, which the
    // player derives from this, so a direct-mode session must not invent a different label or every
    // episode would restart from zero when the gateway comes back.
    out.insert(QStringLiteral("source"), QStringLiteral("umedia"));
    if (umpTvSeriesPlayback()) {
        out.insert(QStringLiteral("playbackResolver"),QStringLiteral("tv"));
        const auto listing = QString::fromStdString(ump::umedia::seriesListingRef(ref.toStdString()));
        out.insert(QStringLiteral("tvSeriesId"), QUrlQuery(QUrl(listing)).queryItemValue(QStringLiteral("cat_id")));
    }
    const auto &h = stream->headers;
    if (umpTvSeriesPlayback() && offer.container == "avi") {
        const auto head = m_http->mediaHead(stream->url,h);
        if (head && (head->status == 200 || head->status == 206)) {
            const auto v = ump::probeAviHead(head->body);
            if (v.isAvi) out.insert("video", QVariantMap{{"container","avi"},{"fourcc",QString::fromStdString(v.fourcc)},
                {"width",v.width},{"height",v.height},{"fps",v.fps},{"bframes",v.bframes()},{"packed",v.packedHint}});
        }
    }
    if (const auto it = h.find("User-Agent"); it != h.end())
        out.insert(QStringLiteral("userAgent"), QString::fromStdString(it->second));
    if (const auto it = h.find("Referer"); it != h.end())
        out.insert(QStringLiteral("referer"), QString::fromStdString(it->second));
    out.insert(QStringLiteral("audio"), audioToVariant(offer.audio));
    out.insert(QStringLiteral("subtitles"), QVariantList{});
    emit resolveDone(token, out);
}

// ---- facade -------------------------------------------------------------------------------------

namespace {
UmediaDirect *g_instance = nullptr;
}

#if defined(Q_OS_ANDROID)
extern "C" JNIEXPORT void JNICALL
Java_org_umediaplus_UmpActivity_nativeUmediaCheckClosed(JNIEnv *, jclass, jstring request, jstring choice)
{
    auto *app = QCoreApplication::instance();
    if (!app || QCoreApplication::closingDown() || !request || !choice) return;
    const QString tag = QJniObject(request).toString();
    const QString action = QJniObject(choice).toString();
    QMetaObject::invokeMethod(app, [tag, action] {
        if (g_instance) emit g_instance->manualCheckClosed(tag, action);
    }, Qt::QueuedConnection);
}
#endif

bool UmediaDirect::manualCheckAvailable() const
{
#if defined(Q_OS_ANDROID)
    return true;
#else
    return false;
#endif
}

bool UmediaDirect::showManualCheck(const QString &request)
{
#if defined(Q_OS_ANDROID)
    const auto ctx = QNativeInterface::QAndroidApplication::context();
    return ctx.isValid() && QJniObject::callStaticMethod<jboolean>("org/umediaplus/UmpActivity", "showUmediaCheck",
        "(Landroid/content/Context;Ljava/lang/String;)Z", ctx.object(), QJniObject::fromString(request).object());
#else
    Q_UNUSED(request)
    return false;
#endif
}

void UmediaDirect::cancelManualCheck(const QString &request)
{
#if defined(Q_OS_ANDROID)
    const auto ctx = QNativeInterface::QAndroidApplication::context();
    if (ctx.isValid()) QJniObject::callStaticMethod<void>("org/umediaplus/UmpActivity", "cancelUmediaCheck",
        "(Landroid/content/Context;Ljava/lang/String;)V", ctx.object(), QJniObject::fromString(request).object());
#else
    Q_UNUSED(request)
#endif
}

UmediaDirect *UmediaDirect::instance()
{
    if (!g_instance)
        g_instance = new UmediaDirect(qApp);
    return g_instance;
}

UmediaDirect::UmediaDirect(QObject *parent) : QObject(parent)
{
    if (!g_instance)
        g_instance = this;
    m_worker = new UmediaDirectWorker;
    m_worker->moveToThread(&m_thread);
    connect(&m_thread, &QThread::finished, m_worker, &QObject::deleteLater);

    connect(m_worker, &UmediaDirectWorker::episodesDone, this,
            [this](quint64 serial, const QString &ref, int season, const QVariantList &eps,
                   int seasonCount, const QString &error) {
                Q_UNUSED(serial)
                // Every answer is delivered, labelled with its (ref, season): each asker filters for
                // its own. This used to drop every answer but the newest request's — meant for D-pad
                // season switching, it also swallowed the listings Home asks for several shows at
                // once, so in direct mode only the last show's «Далее» card ever resolved and the
                // others kept a guessed episode forever (seen 23.09.2026: «Бункер» offered a season-3
                // episode 11 that does not exist). The title page ignores a season it is not showing.
                m_pendingEpisodes.remove(ref + QLatin1Char('|') + QString::number(season));
                if (error.isEmpty())
                    emit episodesReady(ref, season, eps, seasonCount);
                else
                    emit episodesFailed(ref, season, error);
            });
    connect(m_worker, &UmediaDirectWorker::resolveDone, this, &UmediaDirect::resolvedReady);

    m_thread.setObjectName(QStringLiteral("umedia-direct"));
    m_thread.start();

    // The breaker is plain global state mutated deep inside every gateway call, with no signal to
    // hang a binding on. Rather than thread a notification through a dozen call sites, sample it —
    // once a second is far below the 15 s the breaker stays open, and costs nothing.
    m_tick = new QTimer(this);
    m_tick->setInterval(1000);
    connect(m_tick, &QTimer::timeout, this, [this] {
        refreshActive();
        // Re-probe periodically while degraded so a gateway that comes back is noticed without a
        // restart. Only while ACTIVE: in normal operation the ordinary traffic is the health check.
        // Every 15 s: since direct mode no longer lapses with the breaker (refreshActive), this probe
        // is the way back, and 15 s keeps the recovery as quick as the old lapse was.
        if (m_active && !m_probing && (++m_sinceProbe % 15) == 0)
            probe();
    });
    m_tick->start();
    refreshActive();
    probe();
}

void UmediaDirect::refreshActive()
{
    // STICKY while nothing has answered. The breaker's 15 s window is a back-off for background
    // calls, not evidence that the gateway came back — yet "auto" reads it straight, so direct mode
    // used to lapse 15 s after the last failure with the PC still off. The off edge then fired its
    // reactions (ProgressStore::sync, Catalog::requestReload, Home/Title re-asking listings), the first
    // of them to fail re-tripped the breaker, and the banner, every shelf and every cover flipped
    // every ~20 s for as long as the PC stayed off (osc.log, 23.09.2026). So while direct mode is on
    // and the streak is still standing, keep pushing the window ahead — every tick, so there is no
    // gap for a background timer to slip a doomed request through. The only way out is a real answer:
    // umpGatewayReport(true) (the periodic probe below, or any reply) zeroes the streak and the
    // retry time, and the next read drops `active`. Keeping the breaker itself armed (rather than a
    // private flag here) keeps every other umpDirectActive()/umpGatewayDown() reader — Catalog,
    // Streams, ProgressStore — in agreement with `active`. Only in "auto": a pinned "on"/"off" wins
    // in umpDirectActive() anyway and must not be overridden by this.
    if (m_active && umpGatewayFailStreak() >= 3
        && umpSetting(QStringLiteral("directMode"), QStringLiteral("auto")).toString()
               == QLatin1String("auto"))   // the shared QSettings (GatewayAuth.h): this runs every second
        umpGatewayMarkDown();
    const bool now = umpDirectActive();
    if (now == m_active)
        return;
    m_active = now;
    m_sinceProbe = 0;   // a fresh re-probe period from the moment direct mode starts
    // Announce the transition. Whether the app was in direct mode is the first thing worth knowing
    // when someone reports "серия не грузилась", and it is otherwise invisible in the log — that
    // exact question cost a diagnosis pass on 2026-08-14.
    qInfo().noquote() << (now ? "UmediaDirect: gateway unreachable — DIRECT mode ON (umedia only)"
                              : "UmediaDirect: gateway reachable — direct mode off");
    emit activeChanged();
}

void UmediaDirect::probe()
{
    const QString base = umpGatewayBase();
    if (base.isEmpty()) {
        // No gateway configured at all — that is not "degraded", it is how the app was set up.
        // Direct mode still answers, because umpDirectActive() only reads the breaker/override.
        refreshActive();
        return;
    }
    if (m_probing)
        return;
    m_probing = true;
    if (!m_probeNam) {
        m_probeNam = new QNetworkAccessManager(this);
        m_probeNam->setProxy(QNetworkProxy(QNetworkProxy::NoProxy));   // LAN address; never proxy it
    }
    QNetworkRequest req{QUrl(base + QStringLiteral("/api/health"))};
    applyGatewayAuth(req);
    // THE 5 SECONDS of the contract. A gateway that has not answered a deliberate health check in
    // this long is treated as gone — one verdict, not the three-strike streak that governs whether
    // background calls keep retrying.
    req.setTransferTimeout(5000);
    QNetworkReply *reply = m_probeNam->get(req);
    connect(reply, &QNetworkReply::finished, this, [this, reply] {
        reply->deleteLater();
        m_probing = false;
        if (umpReplyReachedGateway(reply))
            umpGatewayReport(true);          // answered (any status) → close the breaker at once
        else
            umpGatewayMarkDown();
        refreshActive();
    });
}

void UmediaDirect::reportGatewayStatus(bool reachable, bool immediateDown)
{
    if (reachable) {
        umpGatewayReport(true);
        refreshActive();
    } else if (immediateDown) {
        umpGatewayMarkDown();
        refreshActive();
    }
}

UmediaDirect::~UmediaDirect()
{
    if (g_instance == this)
        g_instance = nullptr;
    m_thread.quit();
    // A resolve in flight holds the worker for up to the transport timeout; wait long enough that
    // shutdown does not race the thread into destruction, but never indefinitely.
    m_thread.wait(25000);
}

QString UmediaDirect::refFor(const QString &id, const QString &poster, const QString &ref)
{
    for (const QString &candidate : {ref, id}) {
        const QUrl url(candidate);
        if ((url.scheme() == "https" || url.scheme() == "http") && url.userInfo().isEmpty()
            && url.port() < 0 && (url.host() == "umedia.click" || url.host().endsWith(".umedia.click")))
            return candidate;
    }
    // 3. Canonical id (imdb_tt…): recover cat_id from the gateway-proxied poster URL, whose `u`
    //    parameter is the original ".../images/catalog/<catId>_img.jpg".
    const QString direct = directPoster(poster);
    static const QRegularExpression re(QStringLiteral("/catalog/(\\d+)_"));
    const auto m = re.match(direct);
    if (m.hasMatch())
        return refFromCatId(m.captured(1));
    return QString();
}

QString UmediaDirect::directPoster(const QString &url)
{
    if (url.isEmpty())
        return url;
    QString out = url;
    if (url.contains(QStringLiteral("/api/img"))) {
        const QUrlQuery q(QUrl(url).query());
        const QString inner = q.queryItemValue(QStringLiteral("u"), QUrl::FullyDecoded);
        if (!inner.isEmpty())
            out = inner;
    }
    return Tmdb::reachableImageUrl(out);
}

void UmediaDirect::requestEpisodes(const QString &ref, int season)
{
    if (ref.isEmpty()) {
        emit episodesFailed(ref, season, QStringLiteral("нет ссылки на umedia для этого тайтла"));
        return;
    }
    // One walk per (ref, season) at a time: a second ask while the first is queued or running gets the
    // same answer (the worker is one thread — duplicates would only delay everything behind them).
    const QString key = ref + QLatin1Char('|') + QString::number(season);
    if (m_pendingEpisodes.contains(key))
        return;
    m_pendingEpisodes.insert(key);
    QMetaObject::invokeMethod(m_worker, "doEpisodes", Qt::QueuedConnection, Q_ARG(QString, ref),
                              Q_ARG(int, season), Q_ARG(quint64, ++m_serial));
}

void UmediaDirect::resolveAsync(const QString &ref, int season, int episode, const QString &token)
{
    if (ref.isEmpty()) {
        QVariantMap out;
        out.insert(QStringLiteral("httpStatus"), 0);
        out.insert(QStringLiteral("retryable"), false);
        out.insert(QStringLiteral("errorMessage"), QStringLiteral("нет ссылки на umedia для этого тайтла"));
        QTimer::singleShot(0, this, [this, token, out] { emit resolvedReady(token, out); });
        return;
    }
    QMetaObject::invokeMethod(m_worker, "doResolve", Qt::QueuedConnection, Q_ARG(QString, ref),
                              Q_ARG(int, season), Q_ARG(int, episode), Q_ARG(QString, token));
}

QVariantMap UmediaDirect::resolveNow(const QString &ref, int season, int episode, int budgetMs)
{
    QVariantMap out;
    if (ref.isEmpty()) {
        out.insert(QStringLiteral("httpStatus"), 0);
        out.insert(QStringLiteral("retryable"), false);
        out.insert(QStringLiteral("errorMessage"), QStringLiteral("нет ссылки на umedia для этого тайтла"));
        return out;
    }
    // A private token so a concurrent resolveAsync (the player's «Источник» menu) cannot satisfy
    // this wait with its own answer.
    const QString token = QStringLiteral("__now%1").arg(++m_serial);
    QEventLoop loop;
    QTimer guard;
    guard.setSingleShot(true);
    bool got = false;
    auto conn = connect(m_worker, &UmediaDirectWorker::resolveDone, this,
                        [&](const QString &t, const QVariantMap &r) {
                            if (t != token)
                                return;
                            out = r;
                            got = true;
                            loop.quit();
                        });
    connect(&guard, &QTimer::timeout, &loop, &QEventLoop::quit);
    QMetaObject::invokeMethod(m_worker, "doResolve", Qt::QueuedConnection, Q_ARG(QString, ref),
                              Q_ARG(int, season), Q_ARG(int, episode), Q_ARG(QString, token));
    guard.start(budgetMs);
    loop.exec();
    disconnect(conn);
    if (!got) {
        // The walk is still running on the worker; it will finish and its signal will be ignored.
        // Report a transient failure so the player offers a retry rather than "this isn't here".
        out.clear();
        out.insert(QStringLiteral("httpStatus"), 0);
        out.insert(QStringLiteral("retryable"), true);
        out.insert(QStringLiteral("errorMessage"), QStringLiteral("umedia отвечает слишком долго"));
    }
    return out;
}
