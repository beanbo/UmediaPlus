#include "Catalog.h"

#include "config.h"   // UMP_DEFAULT_SERVER_IP / UMP_DEFAULT_USE_GATEWAY

#include <QCryptographicHash>
#include <QDateTime>
#include <QDir>
#include <QElapsedTimer>
#include <QFile>
#include <QFileInfo>
#include <QGuiApplication>
#include <QSaveFile>
#include <QStandardPaths>
#include <QJsonDocument>
#include <QJsonObject>
#include <QJsonArray>
#include <QJsonParseError>
#include <QMutex>
#include <QMutexLocker>
#include <QPointer>
#include <QThreadPool>
#include <QSettings>
#include <QUrl>
#include <QUrlQuery>
#include <QNetworkAccessManager>
#include <QNetworkRequest>
#include "GatewayAuth.h"
#include "KidsMode.h"
#include "SearchCore.h"
#include "Tmdb.h"
#include "UmediaDirect.h"
#include "QtHttpClient.h"
#include "sources/UmediaAdapter.h"
#include "sources/UmediaXml.h"
#include <QNetworkReply>
#include <QEventLoop>
#include <QTimer>
#include <QDebug>
#include <QRegularExpression>
#include <QHash>
#include <QSet>
#include <QPair>
#include <algorithm>
#include <cstdlib>
#include <future>
#include <utility>

// The search normalizer lives in SearchCore now (SearchCore::normForSearch — unchanged), shared by
// the search index, SearchController and SearchHistory.

namespace {
QVariantList fillMissingEpisodeMetadata(QVariantList episodes, const QVariantList &previous)
{
    if (episodes.isEmpty() || previous.isEmpty()) return episodes;
    QHash<int, QVariantMap> byNumber;
    for (const auto &value : previous) {
        const auto row = value.toMap();
        if (row.contains("n")) byNumber.insert(row.value("n").toInt(), row);
    }
    for (auto &value : episodes) {
        auto row = value.toMap();
        if (!row.contains("n")) continue;
        const auto known = byNumber.constFind(row.value("n").toInt());
        if (known == byNumber.cend()) continue;
        const auto still = known->value("still").toString();
        if (!still.isEmpty() && row.value("still").toString().isEmpty()) row.insert("still", still);
        const auto name = known->value("title").toString();
        if (!Tmdb::isPlaceholderEpisodeName(name) && Tmdb::isPlaceholderEpisodeName(row.value("title").toString()))
            row.insert("title", name);
        value = row;
    }
    return episodes;
}
}

Catalog::Catalog(QObject *parent) : QObject(parent)
{
    // Direct mode changes what is playable (title() reports gateway-only titles unavailable), and the
    // gateway coming back is the moment to trade the cached projection for the live one.
    UmediaDirect *ud = UmediaDirect::instance();
    m_direct = ud->active();
    connect(ud, &UmediaDirect::activeChanged, this, [this, ud] {
        m_direct = ud->active();
        bumpRevision();
        if (m_direct && !KidsMode::activeNow()) refreshUnet();
        if (!m_direct && m_origin != QLatin1String("gateway"))
            requestReload();
    });

    // Coming back to the foreground re-checks a projection older than half an hour (refreshIfStale).
    // Not at the very instant: Android also reports "active" again after anything that merely
    // covered the window (the volume overlay, a system dialog), and a TV waking from standby may
    // still be rejoining the Wi-Fi. Two seconds of staying active absorbs both.
    m_settle = new QTimer(this);
    m_settle->setSingleShot(true);
    m_settle->setInterval(2000);
    connect(m_settle, &QTimer::timeout, this, &Catalog::refreshIfStale);
    if (auto *gapp = qobject_cast<QGuiApplication *>(QCoreApplication::instance()))
        connect(gapp, &QGuiApplication::applicationStateChanged, this, [this](Qt::ApplicationState st) {
            if (st == Qt::ApplicationActive)
                m_settle->start();
            else
                m_settle->stop();
        });

    // Thin-client path. With a gateway configured:
    //   - a cached projection from an earlier run is shown AT ONCE, and the live one is fetched in the
    //     background (it replaces the cache only if it differs). The blocking pull this replaces held
    //     the first frame for up to 2.5 s on every launch (whats-missing #16) — and when the PC was
    //     off, it then fell back to a ten-title demo from June (#9);
    //   - with no cache yet (first run), the one blocking pull remains: there is nothing better to
    //     show while waiting.
    // Without a gateway: the bundled copy, as before.
    if (!gatewayBase().isEmpty()) {
        if (loadCache()) {
            if (!umpGatewayDown())
                requestReload();
            return;
        }
        if (loadFromGateway())
            return;
    }
    // Kids mode: the bundled demo is not on the kids list (Game of Thrones, Arcane…). Nothing at all
    // until the gateway answers is the right answer for a child.
    if (KidsMode::activeNow()) {
        m_root = QVariantMap{{QStringLiteral("titles"), QVariantMap()}};
        m_origin = QStringLiteral("none");
        qInfo().noquote() << "Catalog: kids mode, no cached projection and no gateway — empty";
        return;
    }
    loadEmbedded();
    if (umpDirectActive()) refreshUnet();
}

// Coalesced: every change in one event-loop turn (a season merged, a title remembered, a resolve
// answered…) makes ONE revisionChanged, after it. Each bump re-evaluates every binding over the catalog
// — Home's shelves among them, ~2 s on the TV — and at startup up to a dozen season listings land in
// a burst (perf audit 03.11.2026, P1). The data itself is current at once; only the signal waits.
void Catalog::bumpRevision()
{
    m_episodeSearchReady = false;
    if (m_bumpPending)
        return;
    m_bumpPending = true;
    QTimer::singleShot(0, this, &Catalog::flushRevision);
}

void Catalog::flushRevision()
{
    if (!m_bumpPending)
        return;
    m_bumpPending = false;
    ++m_revision;
    QElapsedTimer t;
    t.start();
    emit revisionChanged();
    // What the bindings over the catalog cost this time (the visible screens' rebuild) — the number the
    // TV's log lacked for the bumps outside a catalog swap.
    if (const qint64 ms = t.elapsed(); ms >= 150)
        qInfo().noquote() << QStringLiteral("Catalog: revision %1 re-evaluated its views in %2 ms").arg(m_revision).arg(ms);
}

void Catalog::switchProfile()
{
    m_root = QVariantMap{{QStringLiteral("titles"), QVariantMap()}};
    m_bodySha1.clear();
    m_etag.clear();
    m_liveAtMs = 0;
    m_sessionIds.clear();
    m_mergedSeriesIds.clear();
    m_directSeasons.clear();
    m_searchIndex.reset();
    m_origin = QStringLiteral("none");
    if (!loadCache() && !KidsMode::activeNow() && gatewayBase().isEmpty())
        loadEmbedded();
    if (umpDirectActive() && !KidsMode::activeNow()) refreshUnet();
    bumpRevision();
    // Not reloadNow(): it waits for the player to close, and the previous viewer's shelves must not
    // wait. requestReload() is asynchronous, and one already in flight for the other profile is
    // discarded when it lands (see there) and asks again.
    requestReload();
}

// Kids mode takes only a catalog the gateway marked as the kids list (X-UMP-Kids, server/main.cpp). A
// gateway that does not know the kids profile — an older build, the profile deleted — answers with the
// whole catalog and no mark, and that must never reach a child's screen or the kids cache.
static bool kidsListOk(QNetworkReply *reply)
{
    if (!KidsMode::activeNow() || reply->hasRawHeader("X-UMP-Kids"))
        return true;
    qWarning().noquote() << "Catalog: kids mode, but the gateway did not filter for the kids profile — catalog refused";
    return false;
}

QUrl Catalog::catalogUrl() const
{
    const QString base = gatewayBase();
    if (base.isEmpty())
        return QUrl();
    QUrl curl(base + QStringLiteral("/api/catalog"));
    // Always send the active profile so the gateway scopes per-profile behaviour to THIS viewer: the
    // kids age-cap (#22) and "hide watched" (#41, which reads this profile's finished-movie progress).
    // #41: when enabled, the gateway drops finished movies server-side, keeping the dpad row model in sync.
    QUrlQuery q;
    if (umpSetting(QStringLiteral("hideWatched"), false).toBool()) q.addQueryItem(QStringLiteral("hideWatched"), QStringLiteral("1"));
    const QString prof = umpSetting(QStringLiteral("profileName")).toString();
    if (!prof.isEmpty()) q.addQueryItem(QStringLiteral("profile"), prof);
    // Without the YouTube Music track lists Home does not draw (76% of the document, perf audit P2): a
    // list's page and player ask /api/umedia/series for its tracks when it opens. An older gateway
    // ignores the flag and sends everything, as before.
    q.addQueryItem(QStringLiteral("lean"), QStringLiteral("1"));
    curl.setQuery(q);
    return curl;
}

bool Catalog::acceptGatewayBody(const QByteArray &body, bool verifiedKids)
{
    const QByteArray sha1 = QCryptographicHash::hash(body, QCryptographicHash::Sha1).toHex();
    if (!m_bodySha1.isEmpty() && sha1 == m_bodySha1) {
        m_liveAtMs = QDateTime::currentMSecsSinceEpoch();   // the gateway still serves exactly this
        return false;   // exactly what is on screen already (the usual case after a cached start)
    }
    QJsonParseError pe;
    const QJsonDocument doc = QJsonDocument::fromJson(body, &pe);
    if (pe.error != QJsonParseError::NoError || !doc.isObject())
        return false;
    // Validate BEFORE overwriting. `ok = !m_root.isEmpty()` accepted a well-formed but empty
    // projection — {"titles":{},"homeRows":[]} is a non-empty MAP — so a gateway answering while its
    // own rebuild was still running replaced a good catalog with nothing and then reported success.
    // Keep what we already have on a shapeless reply: stale titles beat no titles, and the next call
    // picks the real projection up.
    QVariantMap fresh = doc.object().toVariantMap();
    if (!doc.object().value(QStringLiteral("titles")).isObject() || (!verifiedKids && fresh.value(QStringLiteral("titles")).toMap().isEmpty()))
        return false;
    adoptRoot(std::move(fresh));
    m_bodySha1 = sha1;
    m_liveAtMs = QDateTime::currentMSecsSinceEpoch();
    writeCache(body, sha1);
    return true;
}

// What the pool thread hands back for one /api/catalog body (requestReload): the parse and the
// QVariant conversion — 356–442 ms of the TV's GUI thread per changed catalog before 03.11.2026.
struct Catalog::Parsed {
    QByteArray sha1;
    bool same = false;     // byte-identical to what is on screen
    bool usable = false;   // well-formed, with titles
    QVariantMap root;
    qint64 parseMs = 0;
};

bool Catalog::loadFromGateway()
{
    const QUrl curl = catalogUrl();
    if (curl.isEmpty() || umpGatewayDown())
        return false;
    m_reloadSentMs = QDateTime::currentMSecsSinceEpoch();

    QNetworkAccessManager nam;
    QNetworkRequest req(curl);
    applyGatewayAuth(req);
    QNetworkReply *reply = nam.get(req);

    QEventLoop loop;
    QTimer timer;
    timer.setSingleShot(true);
    QObject::connect(&timer, &QTimer::timeout, &loop, &QEventLoop::quit);
    QObject::connect(reply, &QNetworkReply::finished, &loop, &QEventLoop::quit);
    timer.start(umpBlockingTimeoutMs(2500));   // short startup budget; fall back if gateway is slow/absent
    loop.exec();

    bool ok = false;
    const bool answered = reply->isFinished() && reply->error() == QNetworkReply::NoError;
    if (answered && kidsListOk(reply)) {
        m_etag = reply->rawHeader("ETag");   // before the accept: writeCache stores it with the body
        ok = acceptGatewayBody(reply->readAll(), KidsMode::activeNow() && reply->hasRawHeader("X-UMP-Kids"));
    }
    umpGatewayReport(answered);   // the gateway answering is what the breaker counts, not what it said
    if (ok) {
        setOrigin(QStringLiteral("gateway"));
        // Every reader here (title/homeRows/rowItems/byType/…) is a Q_INVOKABLE, i.e. a plain
        // function call: a QML binding over one is evaluated once and never re-runs by itself.
        // Without this bump the shelves kept whatever they were built from at startup, so
        // «Обновить каталог» looked like it did nothing until the app was restarted.
        bumpRevision();
        qInfo().noquote() << "Catalog: loaded from gateway" << req.url().toString();
    }
    else {
        qWarning().noquote() << "Catalog: gateway unavailable, using embedded";
        reply->abort();
    }
    reply->deleteLater();
    return ok;
}

void Catalog::requestReload()
{
    const QUrl curl = catalogUrl();
    if (curl.isEmpty() || m_reloading)
        return;
    m_reloading = true;
    m_reloadSentMs = QDateTime::currentMSecsSinceEpoch();
    if (!m_nam) m_nam = new QNetworkAccessManager(this);
    QNetworkRequest req(curl);
    applyGatewayAuth(req);
    req.setTransferTimeout(15000);   // nothing waits on it: the cached projection is already on screen
    // The tag of the projection on screen: an unchanged catalog comes back as a bodyless 304 (a gateway
    // from before 03.11.2026 ignores it and sends the body, which the sha1 check below then catches).
    if (!m_etag.isEmpty() && !m_bodySha1.isEmpty())
        req.setRawHeader("If-None-Match", m_etag);
    QNetworkReply *reply = m_nam->get(req);
    connect(reply, &QNetworkReply::finished, this, [this, reply, curl] {
        reply->deleteLater();
        umpGatewayReport(umpReplyReachedGateway(reply));
        // The profile changed while this was in flight (kids mode on or off): it is the other viewer's
        // projection. Never adopt it — ask again for the current one.
        if (curl != catalogUrl()) {
            m_reloading = false;
            qInfo().noquote() << "Catalog: a reload for another profile landed — discarded";
            requestReload();
            return;
        }
        if (reply->error() != QNetworkReply::NoError) {
            m_reloading = false;
            if (reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt() == 503
                && reply->hasRawHeader("Retry-After")) {
                QTimer::singleShot(1500, this, [this, curl] { if (catalogUrl() == curl) requestReload(); });
            }
            qWarning().noquote() << "Catalog: live reload failed, keeping the" << m_origin << "catalog";
            return;
        }
        if (!kidsListOk(reply)) {
            m_reloading = false;
            return;
        }
        if (reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt() == 304) {
            m_reloading = false;
            m_liveAtMs = QDateTime::currentMSecsSinceEpoch();
            setOrigin(QStringLiteral("gateway"));
            qInfo().noquote() << "Catalog: live projection confirmed (not modified)";
            return;
        }
        const QByteArray body = reply->readAll();
        const QByteArray etag = reply->rawHeader("ETag");
        const QByteArray onScreen = m_bodySha1;
        // Hash, parse and convert on a pool thread; only the adoption and the shelves stay on this one.
        // m_reloading stays set until finishReload, so no second pull overlaps this one.
        QPointer<Catalog> self(this);
        const bool verifiedKids = KidsMode::activeNow() && reply->hasRawHeader("X-UMP-Kids");
        QThreadPool::globalInstance()->start([self, body, onScreen, etag, curl, verifiedKids] {
            QElapsedTimer t;
            t.start();
            auto p = std::make_shared<Parsed>();
            p->sha1 = QCryptographicHash::hash(body, QCryptographicHash::Sha1).toHex();
            p->same = !onScreen.isEmpty() && p->sha1 == onScreen;
            if (!p->same) {
                QJsonParseError pe;
                const QJsonDocument doc = QJsonDocument::fromJson(body, &pe);
                if (pe.error == QJsonParseError::NoError && doc.isObject()) {
                    p->root = doc.object().toVariantMap();
                    // Same rule as acceptGatewayBody: a well-formed but empty projection (the gateway
                    // answering mid-rebuild) never replaces a good one.
                    p->usable = doc.object().value(QStringLiteral("titles")).isObject() &&
                                (verifiedKids || !p->root.value(QStringLiteral("titles")).toMap().isEmpty());
                }
            }
            p->parseMs = t.elapsed();
            QMetaObject::invokeMethod(QCoreApplication::instance(), [self, p, body, etag, curl] {
                if (self) self->finishReload(curl, body, etag, p);
            }, Qt::QueuedConnection);
        });
    });
}

void Catalog::finishReload(const QUrl &curl, const QByteArray &body, const QByteArray &etag,
                           const std::shared_ptr<Parsed> &p)
{
    m_reloading = false;
    if (curl != catalogUrl()) {   // the profile changed while it was being parsed
        qInfo().noquote() << "Catalog: a reload for another profile landed — discarded";
        requestReload();
        return;
    }
    if (p->same || p->usable) setOrigin(QStringLiteral("gateway"));
    const qint64 now = QDateTime::currentMSecsSinceEpoch();
    if (p->same) {
        m_liveAtMs = now;   // the gateway still serves exactly this
        if (!etag.isEmpty() && etag != m_etag) {
            m_etag = etag;
            writeCache(body, p->sha1);   // so the next start can ask with the tag
        }
        qInfo().noquote() << "Catalog: live projection confirmed";
        return;
    }
    if (!p->usable) {
        qWarning().noquote() << "Catalog: the live projection was empty or unreadable — keeping the" << m_origin << "one";
        return;
    }
    QElapsedTimer took;
    took.start();
    adoptRoot(std::move(p->root));
    m_bodySha1 = p->sha1;
    m_etag = etag;
    m_liveAtMs = now;
    writeCache(body, p->sha1);
    const qint64 adoptMs = took.restart();
    // Same reason as in loadFromGateway: every reader is an invokable, so without the bump the shelves
    // would keep the cached projection until the next restart. Flushed here, so the log can time it.
    bumpRevision();
    flushRevision();
    qInfo().noquote() << QStringLiteral("Catalog: live projection differs from the cached one — replaced "
                                        "(parse %1 ms off the GUI thread, adopt %2 ms, shelves %3 ms, %4 KB)")
                             .arg(p->parseMs).arg(adoptMs).arg(took.elapsed()).arg(body.size() / 1024);
}

// How long a confirmed projection counts as current. UMP_CATALOG_STALE_S overrides it, in seconds:
// a verification run cannot wait half an hour between changing its gateway and minimizing the app.
static qint64 catalogStaleMs()
{
    bool ok = false;
    const int s = qEnvironmentVariableIntValue("UMP_CATALOG_STALE_S", &ok);
    return (ok && s >= 0) ? qint64(s) * 1000 : qint64(30) * 60 * 1000;
}

void Catalog::refreshIfStale()
{
    if (umpDirectActive() && !KidsMode::activeNow()) {
        if (!m_playerOnScreen && QDateTime::currentMSecsSinceEpoch() - m_unetChecked > 1800000)
            refreshUnet();
        return;
    }
    // The gateway path only. Direct mode has its own way back to the live projection (the
    // activeChanged handler above reloads once the gateway answers again), and an open breaker means
    // there is nobody to ask — the next return to the foreground looks again.
    if (m_direct || umpGatewayDown() || m_reloading || catalogUrl().isEmpty())
        return;
    const qint64 now = QDateTime::currentMSecsSinceEpoch();
    if (m_liveAtMs > 0 && now - m_liveAtMs < catalogStaleMs())
        return;
    // Not under the player. A projection that changed is parsed, converted and adopted on this thread
    // (acceptGatewayBody), and the revision bump then rebuilds every shelf of the Home screen, which
    // stays instantiated beneath the player: a stall the player's controls and the libVLC texture
    // path would show. The pull itself is cheap, so it simply waits for the player to close.
    if (m_playerOnScreen) {
        if (!m_refreshAfterPlayer)
            qInfo().noquote() << "Catalog: back in the foreground with a stale projection — the re-check waits for the player to close";
        m_refreshAfterPlayer = true;
        return;
    }
    // One pull a minute at most, whoever sent the last one (the startup pull included). Android goes
    // inactive and back for every volume overlay, and a gateway that answers without a usable
    // projection (an error status, an empty one mid-rebuild) leaves it unconfirmed — each of those
    // flips would otherwise pull the whole projection again.
    if (now - m_reloadSentMs < 60 * 1000)
        return;
    if (m_liveAtMs > 0)
        qInfo().noquote() << QStringLiteral("Catalog: back in the foreground — the live projection was confirmed "
                                            "%1 min ago, re-checking").arg((now - m_liveAtMs) / 60000);
    else
        qInfo().noquote() << "Catalog: back in the foreground — the live projection was never confirmed in this run, re-checking";
    requestReload();
}

void Catalog::setPlayerOnScreen(bool on)
{
    if (m_playerOnScreen == on)
        return;
    m_playerOnScreen = on;
    emit playerOnScreenChanged();
    // The check refreshIfStale held for the player: after the same short wait, so the pull does not
    // land on the frame that lays out the screen the player returned to. In the background it is left
    // to the next return to the foreground, which checks anyway.
    if (!on && m_refreshAfterPlayer) {
        m_refreshAfterPlayer = false;
        if (QGuiApplication::applicationState() == Qt::ApplicationActive)
            m_settle->start();
    }
    if (!on && m_reloadAfterPlayer) {
        m_reloadAfterPlayer = false;
        QTimer::singleShot(2000, this, [this] { requestReload(); });
    }
}

QString Catalog::movieIdFor(const QString &imdbId) const
{
    // Preserve a local library's id, offers and progress if this is already a playable movie.
    if (imdbId.isEmpty() || KidsMode::activeNow()) return {};
    const QString canonical = QStringLiteral("imdb_") + imdbId;
    const auto playable = [](const QVariantMap &t) {
        return t.value("type") == QStringLiteral("movie") && t.value("available", true).toBool();
    };
    if (playable(title(canonical))) return canonical;
    const auto titles = titlesMap();
    const auto aliases = m_root.value("imdbIds").toMap();
    for (auto it = titles.cbegin(); it != titles.cend(); ++it) {
        QString tc = it.value().toMap().value("imdbId").toString();
        if (tc.isEmpty()) tc = aliases.value(it.key()).toString();
        if (tc == imdbId && playable(title(it.key())))
            return it.key();
    }
    return canonical;
}

void Catalog::requestResolve(const QString &id, const QString &requestKey)
{
    const QString base = gatewayBase();
    if (base.isEmpty() || id.isEmpty() || umpGatewayDown()) {
        QTimer::singleShot(0, this, [this, id, requestKey] {
            emit titleResolved(id, false);
            if (!requestKey.isEmpty()) emit movieSourceReady(requestKey, id, false);
        });
        return;
    }
    // What to look for, for a film the gateway's catalog does not hold (a search hit): its own card wins
    // over these whenever it has one.
    const QVariantMap t = titlesMap().value(id).toMap();
    QByteArray q = "id=" + QUrl::toPercentEncoding(id);
    if (const QString v = t.value(QStringLiteral("title")).toString(); !v.isEmpty()) q += "&title=" + QUrl::toPercentEncoding(v);
    if (const QString v = t.value(QStringLiteral("origTitle")).toString(); !v.isEmpty()) q += "&orig=" + QUrl::toPercentEncoding(v);
    if (const int y = t.value(QStringLiteral("year")).toInt(); y > 0) q += "&year=" + QByteArray::number(y);
    if (const QString v = t.value(QStringLiteral("type")).toString(); !v.isEmpty()) q += "&type=" + QUrl::toPercentEncoding(v);
    if (!m_nam) m_nam = new QNetworkAccessManager(this);
    QNetworkRequest req(QUrl::fromEncoded((base + QStringLiteral("/api/title/resolve?")).toUtf8() + q));
    applyGatewayAuth(req);
    req.setTransferTimeout(35000);   // one live umedia search (Russian title, then the original) when the memo has nothing
    QNetworkReply *reply = m_nam->get(req);
    connect(reply, &QNetworkReply::finished, this, [this, reply, id, requestKey] {
        reply->deleteLater();
        umpGatewayReport(umpReplyReachedGateway(reply));
        const QVariantMap r = reply->error() == QNetworkReply::NoError
                                  ? QJsonDocument::fromJson(reply->readAll()).object().toVariantMap() : QVariantMap();
        const bool available = r.value(QStringLiteral("available")).toBool();
        if (available) {
            QVariantMap titles = m_root.value(QStringLiteral("titles")).toMap();
            QVariantMap t = titles.value(id).toMap();
            if (titles.contains(id) && !t.value(QStringLiteral("available")).toBool()) {
                t.insert(QStringLiteral("available"), true);
                if (const QString src = r.value(QStringLiteral("source")).toString(); !src.isEmpty()) {
                    t.insert(QStringLiteral("source"), src);
                    t.insert(QStringLiteral("dub"), src);
                }
                if (t.value(QStringLiteral("poster")).toString().isEmpty() && r.contains(QStringLiteral("poster")))
                    t.insert(QStringLiteral("poster"), r.value(QStringLiteral("poster")));
                titles.insert(id, t);
                m_root.insert(QStringLiteral("titles"), titles);
                bumpRevision();
                qInfo().noquote() << "Catalog:" << id << "plays from" << t.value(QStringLiteral("source")).toString() << "after all";
            }
        }
        emit titleResolved(id, available);
        if (!requestKey.isEmpty()) emit movieSourceReady(requestKey, id, available);
    });
}

void Catalog::reloadNow()
{
    if (umpDirectActive()) { refreshUnet(); return; }
    if (m_direct || umpGatewayDown() || catalogUrl().isEmpty())
        return;
    // Same rule as refreshIfStale: a projection that changed is adopted on this thread, so not while
    // the player is up — the pull follows the player closing instead.
    if (m_playerOnScreen) {
        m_reloadAfterPlayer = true;
        return;
    }
    requestReload();
}

QString Catalog::cacheFile() const
{
    QString d = qEnvironmentVariable("UMP_CACHE_DIR");
    if (d.isEmpty()) d = QStandardPaths::writableLocation(QStandardPaths::CacheLocation);
    // One file per side of kids mode, so switching shows the other side's projection at once instead
    // of overwriting the one the next switch back would want (loadCache checks the profile anyway).
    return d + (KidsMode::activeNow() ? QStringLiteral("/catalog_cache_kids.json") : QStringLiteral("/catalog_cache.json"));
}

// One read of the cache file, for the viewer named: the projection as the in-memory map, or ok = false. Thread-
// safe (no QSettings, no members): the start-up preload runs it on a worker thread.
struct CacheRead {
    bool ok = false;
    QVariantMap root;
    QByteArray sha1, etag;
    qint64 ms = 0;
};
static CacheRead readCacheFile(const QString &path, const QString &profile, bool hideWatched)
{
    QElapsedTimer t;
    t.start();
    CacheRead r;
    QFile f(path);
    if (!f.open(QIODevice::ReadOnly))
        return r;
    const QJsonObject w = QJsonDocument::fromJson(f.readAll()).object();
    // The cache is per viewer: the gateway scopes the projection to the profile (kids age cap) and to
    // «скрывать просмотренное». Another viewer's cached catalog must not be shown even for a second.
    if (w.value(QStringLiteral("v")).toInt() != 1
        || w.value(QStringLiteral("profile")).toString() != profile
        || w.value(QStringLiteral("hideWatched")).toBool() != hideWatched)
        return r;
    r.root = w.value(QStringLiteral("catalog")).toObject().toVariantMap();
    if (r.root.value(QStringLiteral("titles")).toMap().isEmpty() && !w.value(QStringLiteral("verifiedKids")).toBool())
        return CacheRead();
    r.sha1 = w.value(QStringLiteral("sha1")).toString().toLatin1();
    r.etag = w.value(QStringLiteral("etag")).toString().toLatin1();   // absent in a cache from before 03.11.2026
    r.ok = true;
    r.ms = t.elapsed();
    return r;
}

// The start-up preload (preloadCache): what it read, for which file and viewer. Taken once, by the first
// loadCache() that asks for exactly that.
namespace {
struct CachePreload {
    QString path, profile;
    bool hideWatched = false;
    std::future<CacheRead> result;
};
CachePreload &cachePreload() { static CachePreload p; return p; }
} // namespace

void Catalog::preloadCache()
{
    // The same decisions the constructor makes, on this (the GUI) thread: the settings object is not shared
    // with a worker. No gateway configured → the constructor never reads the cache.
    if (umpGatewayBase().isEmpty())
        return;
    CachePreload &p = cachePreload();
    QString d = qEnvironmentVariable("UMP_CACHE_DIR");
    if (d.isEmpty()) d = QStandardPaths::writableLocation(QStandardPaths::CacheLocation);
    p.path = d + (KidsMode::activeNow() ? QStringLiteral("/catalog_cache_kids.json") : QStringLiteral("/catalog_cache.json"));
    QSettings s;
    p.profile = s.value("profileName", QString()).toString();
    p.hideWatched = s.value("hideWatched", false).toBool();
    p.result = std::async(std::launch::async, readCacheFile, p.path, p.profile, p.hideWatched);
}

bool Catalog::loadCache()
{
    const QString path = cacheFile();
    QSettings s;
    const QString profile = s.value("profileName", QString()).toString();
    const bool hideWatched = s.value("hideWatched", false).toBool();
    CacheRead r;
    qint64 waitedMs = -1;
    CachePreload &p = cachePreload();
    if (p.result.valid() && p.path == path && p.profile == profile && p.hideWatched == hideWatched) {
        QElapsedTimer w;
        w.start();
        r = p.result.get();   // ready already, or nearly: it started before the QML engine
        waitedMs = w.elapsed();
    } else {
        if (p.result.valid()) p.result.wait();   // another viewer's by now (kids mode switched): not ours
        r = readCacheFile(path, profile, hideWatched);
    }
    if (!r.ok)
        return false;
    m_root = std::move(r.root);
    m_bodySha1 = r.sha1;
    m_etag = r.etag;
    m_origin = QStringLiteral("cache");
    qInfo().noquote() << "Catalog: loaded the cached projection" << path << "(" << titlesMap().size() << "titles,"
                      << (waitedMs >= 0 ? QStringLiteral("read in %1 ms off the GUI thread, waited %2 ms)").arg(r.ms).arg(waitedMs)
                                        : QStringLiteral("read in %1 ms)").arg(r.ms));
    return true;
}

void Catalog::writeCache(const QByteArray &body, const QByteArray &sha1)
{
    const QString path = cacheFile();
    QSettings s;
    // The gateway's own bytes, wrapped — not re-serialized: two small writes, no second encode of a
    // ~300 KB document, and the sha1 stays the hash of exactly what the gateway sent.
    QJsonObject meta{{QStringLiteral("v"), 1}, {QStringLiteral("verifiedKids"), KidsMode::activeNow()},
                     {QStringLiteral("profile"), s.value("profileName", QString()).toString()},
                     {QStringLiteral("hideWatched"), s.value("hideWatched", false).toBool()},
                     {QStringLiteral("sha1"), QString::fromLatin1(sha1)},
                     {QStringLiteral("savedAtMs"), static_cast<double>(QDateTime::currentMSecsSinceEpoch())}};
    if (!m_etag.isEmpty()) meta.insert(QStringLiteral("etag"), QString::fromLatin1(m_etag));
    QByteArray head = QJsonDocument(meta).toJson(QJsonDocument::Compact);
    head.chop(1);                                   // drop the closing brace…
    // The write itself on a pool thread: the TV's flash takes its time with a megabyte, and nothing
    // reads the file before the next start. One writer at a time, in the order of the calls.
    QThreadPool::globalInstance()->start([path, head, body] {
        static QMutex writing;
        QMutexLocker lk(&writing);
        QDir().mkpath(QFileInfo(path).absolutePath());
        QSaveFile f(path);
        if (!f.open(QIODevice::WriteOnly))
            return;
        f.write(head);
        f.write(",\"catalog\":");                   // …and append the projection as one more member
        f.write(body);
        f.write("}");
        if (!f.commit())
            qWarning().noquote() << "Catalog: could not write the cache" << path;
    });
}

void Catalog::adoptRoot(QVariantMap fresh)
{
    // A reload must not undo what this session learned on top of the previous projection: the
    // player's handed-over show, a search hit being browsed, a season listing already fetched. The
    // projection wins for everything it carries itself.
    if (!m_root.isEmpty()) {
        QVariantMap titles = fresh.value(QStringLiteral("titles")).toMap();
        const QVariantMap oldTitles = titlesMap();
        for (auto it = m_sessionIds.begin(); it != m_sessionIds.end();) {
            // The projection carries it now: a real catalog title from here on, no longer ours —
            // mergeLookupHits() may replace session entries, never a projection title.
            if (titles.contains(*it)) { it = m_sessionIds.erase(it); continue; }
            if (oldTitles.contains(*it)) titles.insert(*it, oldTitles.value(*it));
            ++it;
        }
        fresh.insert(QStringLiteral("titles"), titles);

        QVariantMap eps = fresh.value(QStringLiteral("episodes")).toMap();
        const QVariantMap oldEps = m_root.value(QStringLiteral("episodes")).toMap();
        for (const QString &id : std::as_const(m_mergedSeriesIds)) {
            QVariantMap byId = eps.value(id).toMap();
            const QVariantMap live = oldEps.value(id).toMap();   // fetched this session: fresher
            const auto priorTitle = oldTitles.value(id).toMap();
            const auto projectedTitle = titles.value(id).toMap();
            const auto priorImdb = priorTitle.value("imdbId").toString();
            const auto projectedImdb = projectedTitle.value("imdbId").toString();
            const bool canFill = !id.startsWith(QLatin1String("ytm_")) && !priorTitle.value("sourceEpisodeOrder").toBool()
                && !projectedTitle.value("sourceEpisodeOrder").toBool()
                && (priorImdb.isEmpty() || projectedImdb.isEmpty() || priorImdb == projectedImdb);
            for (auto it = live.constBegin(); it != live.constEnd(); ++it) {
                // ...unless umedia listed it for us in direct mode: file-name labels («Сериал s04e01
                // LostFilm»), no stills, no runtimes. The gateway's projection carries the overlaid
                // season, so when it has one it wins — otherwise the PC coming back left that season
                // bare until the app was restarted. Without a projection copy the direct one stays.
                const QString dk = id + QLatin1Char('|') + it.key();
                if (m_directSeasons.contains(dk) && byId.contains(it.key())) {
                    m_directSeasons.remove(dk);
                    continue;
                }
                if (canFill && byId.contains(it.key()))
                    byId.insert(it.key(), fillMissingEpisodeMetadata(it.value().toList(), byId.value(it.key()).toList()));
                else
                    byId.insert(it.key(), it.value());
            }
            if (!byId.isEmpty()) eps.insert(id, byId);
        }
        fresh.insert(QStringLiteral("episodes"), eps);

        for (const char *side : {"seasonCounts", "imdbIds"}) {
            QVariantMap m = fresh.value(QLatin1String(side)).toMap();
            const QVariantMap old = m_root.value(QLatin1String(side)).toMap();
            for (auto it = old.constBegin(); it != old.constEnd(); ++it)
                if (!m.contains(it.key())) m.insert(it.key(), it.value());
            if (!m.isEmpty()) fresh.insert(QLatin1String(side), m);
        }
    }
    m_root = std::move(fresh);
}

void Catalog::setOrigin(const QString &o)
{
    if (m_origin == o)
        return;
    m_origin = o;
    emit originChanged();
}

// Keep provider results on this TV. Each shelf survives a temporary failure of its own listing.
void Catalog::refreshUnet()
{
    if (m_loadingUnet || KidsMode::activeNow() || !umpDirectActive()) return;
    const QString file = QFileInfo(cacheFile()).absolutePath() + "/unet-catalog-v1.json";
    if (m_origin == "embedded" || m_origin == "none") {
        QFile cached(file);
        if (cached.open(QIODevice::ReadOnly)) {
            const auto root = QJsonDocument::fromJson(cached.readAll()).object().toVariantMap();
            if (!root.value("titles").toMap().isEmpty()) {
                adoptRoot(root);
                setOrigin("unet");
                bumpRevision();
            }
        }
        if (m_origin != "unet") setOrigin("unet-loading");
    }
    m_loadingUnet = true;
    const QPointer<Catalog> self(this);
    QThreadPool::globalInstance()->start([self, file] {
        ump::QtHttpClient http;
        ump::UmediaAdapter provider(http, "UmediaPlus/" UMP_VERSION_NAME " (Android TV)");
        QVariantMap titles;
        QVariantList rows;
        QFile previous(file);
        if (previous.open(QIODevice::ReadOnly)) {
            const auto cache = QJsonDocument::fromJson(previous.readAll()).object().toVariantMap();
            titles = cache.value("titles").toMap();
            rows = cache.value("homeRows").toList();
        }
        struct Shelf { const char *key, *name, *path; bool series; };
        const Shelf shelves[] = {
            {"unet-films", "Лучшие фильмы Unet", "films.php?filmCollection=250best", false},
            {"unet-series", "Зарубежные сериалы", "serials.php?searchCat=norussian&genre=drama", true},
            {"unet-ru", "Русскоязычные сериалы", "serials.php?searchCat=russian&genre=drama", true}
        };
        bool changed = false;
        for (const auto &shelf : shelves) {
            const auto found = provider.browse(std::string("https://umedia.click/modules/tv/") + shelf.path);
            if (!found) continue;
            QVariantList items;
            QSet<QString> seen;
            for (const auto &item : *found) {
                if (shelf.series ? !item.isBrowsable : !item.isPlayable) continue;
                const QString ref = QString::fromStdString(item.sourceRef);
                if (UmediaDirect::refFor({}, {}, ref).isEmpty()) continue;
                const QString name = QString::fromStdString(item.rawTitle);
                const int year = item.year.value_or(0);
                const auto hash = QCryptographicHash::hash((name + "|" + QString::number(year)).toUtf8(),
                                                           QCryptographicHash::Sha256).toHex().left(24);
                const QString id = shelf.series ? ref : "unet-film-" + QString::fromLatin1(hash);
                if (seen.contains(id)) continue;
                seen.insert(id);
                const auto str = [](const std::optional<std::string> &v) { return QString::fromStdString(v.value_or("")); };
                QVariantMap title{{"id",id},{"ref",ref},{"title",name},{"type",shelf.series ? "series" : "movie"},
                    {"available",true},{"source","umedia"},{"dub","umedia"},{"year",year},{"seasons",shelf.series ? 1 : 0},
                    {"imdbId",str(item.imdbId)},{"origTitle",str(item.origTitle)},{"country",str(item.country)},
                    {"poster",str(item.posterUrl)},{"overview",str(item.overview)},{"desc",str(item.overview)},
                    {"genres",str(item.genresCsv).split(", ",Qt::SkipEmptyParts)},{"g0","#273a5c"},{"g1","#243042"},{"ga",45}};
                if (shelf.series) title.insert("umediaSeriesRef", ref);
                titles.insert(id, title);
                items.append(id);
                if (items.size() >= 250) break;
            }
            if (items.isEmpty()) continue;
            QVariantMap row{{"key",shelf.key},{"title",QString::fromUtf8(shelf.name)},{"items",items}};
            bool replaced = false;
            for (auto &old : rows) if (old.toMap().value("key") == shelf.key) { old = row; replaced = true; break; }
            if (!replaced) rows.append(row);
            changed = true;
        }
        QVariantMap visible;
        for (const auto &row : rows)
            for (const auto &id : row.toMap().value("items").toList())
                visible.insert(id.toString(), titles.value(id.toString()));
        QVariantMap root{{"titles",visible},{"homeRows",rows},{"sources",QStringList{"Umedia"}},
                         {"dubs",QVariantList{QVariantMap{{"id","umedia"},{"name","Umedia"}}}}};
        if (!self) return;
        QMetaObject::invokeMethod(self, [self, root, changed, file] {
            if (!self) return;
            self->m_loadingUnet = false;
            if (KidsMode::activeNow() || !umpDirectActive()) return;
            if (changed) {
                self->adoptRoot(root);
                QDir().mkpath(QFileInfo(file).absolutePath());
                QSaveFile cache(file);
                if (cache.open(QIODevice::WriteOnly)) {
                    const QByteArray body = QJsonDocument::fromVariant(root).toJson(QJsonDocument::Compact);
                    if (cache.write(body) == body.size()) cache.commit();
                }
                self->setOrigin("unet");
                self->m_unetChecked = QDateTime::currentMSecsSinceEpoch();
                qInfo() << "Unet catalog:" << root.value("titles").toMap().size() << "titles";
                self->bumpRevision();
            } else if (self->m_origin == "unet-loading" || self->m_origin == "unet-error") {
                self->setOrigin("unet-error");
                QTimer::singleShot(60000, self, [self] { if (self && self->m_origin == "unet-error") self->refreshUnet(); });
            }
        }, Qt::QueuedConnection);
    });
}

void Catalog::loadEmbedded()
{
    QFile f(":/assets/catalog.json");
    if (f.open(QIODevice::ReadOnly)) {
        m_root = QJsonDocument::fromJson(f.readAll()).object().toVariantMap();
        m_origin = QStringLiteral("embedded");
        qInfo().noquote() << "Catalog: loaded embedded";
    }
}

void Catalog::applyDirectOverlay(const QString &id, QVariantMap &t) const
{
    if (!t.value(QStringLiteral("available"), true).toBool())
        return;
    // The same recovery the player uses to play a title in direct mode (UmediaDirect::refFor): the id
    // itself when it is a umedia ref, else the cat_id in its umedia cover. No ref = nothing the TV can
    // fetch on its own — a torrent-only card, the PC's own library.
    if (UmediaDirect::refFor(id, t.value("poster").toString(), t.value("ref").toString()).isEmpty())
        t.insert(QStringLiteral("available"), false);
}

QVariantMap Catalog::title(const QString &id) const
{
    QVariantMap t = titlesMap().value(id).toMap();
    if (m_direct && !t.isEmpty())
        applyDirectOverlay(id, t);
    return t;
}

QString Catalog::imdbIdFor(const QString &id) const
{
    if (id.startsWith(QStringLiteral("imdb_tt")))
        return id.mid(5);
    const QString fromTitle = titlesMap().value(id).toMap().value(QStringLiteral("imdbId")).toString();
    if (!fromTitle.isEmpty())
        return fromTitle;
    return m_root.value(QStringLiteral("imdbIds")).toMap().value(id).toString();
}

QVariantList Catalog::homeRows() const
{
    return m_root.value("homeRows").toList();
}

QVariantList Catalog::rowItems(const QString &key) const
{
    QVariantList out;
    const QVariantList rows = m_root.value("homeRows").toList();
    for (const QVariant &r : rows) {
        const QVariantMap row = r.toMap();
        if (row.value("key").toString() != key)
            continue;
        const QVariantList ids = row.value("items").toList();
        for (const QVariant &idv : ids)
            out.append(title(idv.toString()));
        break;
    }
    return out;
}

QVariantList Catalog::continueItems() const
{
    QVariantList out;
    const QVariantList items = m_root.value("continue").toList();
    for (const QVariant &it : items) {
        QVariantMap e = it.toMap();
        const QVariantMap t = title(e.value("id").toString());
        // merge a few title fields the card needs (art + display title)
        e.insert("title", t.value("title"));
        e.insert("g0", t.value("g0"));
        e.insert("g1", t.value("g1"));
        e.insert("ga", t.value("ga"));
        e.insert("poster", t.value("poster"));
        e.insert("imdbId", t.value("imdbId"));   // #2: lets the card fetch the episode still (TMDB by tconst)
        e.insert("year", t.value("year"));       // both: so a cover backfill for an entry with no tconst
        e.insert("type", t.value("type"));       // searches the right medium+year instead of guessing
        out.append(e);
    }
    return out;
}

QVariantList Catalog::byType(const QString &type) const
{
    QVariantList out;
    const QVariantMap titles = titlesMap();
    for (auto it = titles.constBegin(); it != titles.constEnd(); ++it) {
        QVariantMap t = it.value().toMap();
        if (t.value("type").toString() != type)
            continue;
        // Search hits and registered credits are merged into the titles map only so Title/Player can
        // open them; they are not catalog titles. Listing them here put every playable series any
        // search returned this session at the head of «Все сериалы» and the genre rows (B1).
        if (t.value("_session").toBool())
            continue;
        if (m_direct)
            applyDirectOverlay(it.key(), t);   // direct mode: only what the TV can play by itself
        // IMDb-discovery titles with no playable source live only in their IMDb chart row, not in
        // the curated Фильмы/Сериалы tabs (they'd otherwise flood the tab with unplayable cards).
        if (!t.value("available", true).toBool())
            continue;
        out.append(t);
    }
    return out;
}

static int sourceEpisodeSeconds(const QVariantMap &ep)
{
    const int seconds = ep.value("durSec").toInt();
    if (seconds > 0) return seconds;
    const auto text = ep.value("dur").toString().trimmed();
    if (!text.endsWith(QStringLiteral(" мин"))) return 0;
    bool ok = false;
    const int minutes = text.first(text.size()-4).toInt(&ok);
    return ok && minutes > 0 && minutes <= 1440 ? minutes*60 : 0;
}

int Catalog::episodeSeconds(const QString &id, int season, int episode, const QVariantMap &known) const
{
    if (!known.isEmpty()) {
        const int seconds = sourceEpisodeSeconds(known);
        if (seconds > 0) return seconds;
    } else {
        const auto seasons = m_root.value("episodes").toMap().value(id).toMap();
        for (const auto &value : seasons.value(QString::number(season)).toList()) {
            const auto ep = value.toMap();
            if (ep.value("n").toInt() != episode) continue;
            const int seconds = sourceEpisodeSeconds(ep);
            if (seconds > 0) return seconds;
            break;
        }
    }
    return titlesMap().value(id).toMap().value("episodeMinutes").toInt()*60;
}

QList<int> Catalog::knownSeasons(const QString &id) const
{
    const auto seasons = m_root.value("episodes").toMap().value(id).toMap();
    QList<int> result;
    for (auto it = seasons.cbegin(); it != seasons.cend(); ++it) {
        bool ok = false;
        const int number = it.key().toInt(&ok);
        if (ok && number > 0) result.append(number);
    }
    std::sort(result.begin(), result.end());
    return result;
}

QVariantList Catalog::episodes(const QString &id, int season) const
{
    const QVariantMap epRoot = m_root.value("episodes").toMap();
    if (epRoot.contains(id)) {
        const QVariantMap seasons = epRoot.value(id).toMap();
        const QString key = QString::number(season);
        if (seasons.contains(key))
            return seasons.value(key).toList();
    }

    // Discovery cards — an IMDb-only search hit ("imdb:tt…") or a TMDB credit ("tmdb_…") that no
    // source can play — have no episodes to list: the gateway cannot browse those ids, and the eight
    // «Серия N» placeholders below turned into rows that tried to play and failed (B16). This is
    // where those placeholders came from: mergeLookupHits used to give every browsable hit
    // seasons = 1, so season 1 passed the range check below. Discovery hits get seasons = 0 now,
    // and this guard also covers such an id the titles map no longer holds (a restart).
    if (id.startsWith(QStringLiteral("imdb:")) || id.startsWith(QStringLiteral("tmdb_"))) {
        const QVariantMap kt = titlesMap().value(id).toMap();
        if (kt.isEmpty() || !kt.value("available", true).toBool())
            return {};
    }

    // A KNOWN title with no explicit episode list for this season must NOT fall through to the
    // generic placeholder below: a movie has no seasons at all, and a real series' out-of-range
    // season has no episodes either (mirrors core/Catalog.cpp's own Catalog::episodes() fix — same
    // bug class, this is that function's local client-side twin used by the offline/pre-live-refresh
    // fallback path). Only a genuinely-UNKNOWN id (not present in titlesMap() at all) gets the
    // placeholder.
    const QVariantMap titles = titlesMap();
    if (titles.contains(id)) {
        const QVariantMap kt = titles.value(id).toMap();
        const QString type = kt.value("type").toString();
        const int seasonsCount = kt.value("seasons").toInt();
        if (type != QStringLiteral("series") || season < 1 || season > seasonsCount)
            return {};
    }

    // No explicit episode list for this series (e.g. a live umedia series without per-episode
    // metadata). Generate NEUTRAL numbered placeholders — no fabricated watched/current/progress,
    // so a never-watched series never shows a phantom "currently watching" state. Real watch state
    // is overlaid by the client from ProgressStore.
    QVariantList out;
    for (int i = 0; i < 8; ++i) {
        QVariantMap ep;
        ep.insert("n", i + 1);
        ep.insert("title", QStringLiteral("Серия %1").arg(i + 1));
        ep.insert("dur", QStringLiteral("~45 мин"));
        ep.insert("ga", 100 + i * 16);
        out.append(ep);
    }
    return out;
}

QVariantList Catalog::dubs() const
{
    return m_root.value("dubs").toList();
}

QStringList Catalog::sources() const
{
    QStringList out;
    const QVariantList s = m_root.value("sources").toList();
    for (const QVariant &v : s)
        out << v.toString();
    return out;
}

QUrl Catalog::lookupUrl(const QString &q) const
{
    // /api/imdb/lookup = instant fuzzy search over the FULL IMDb series catalogue (~59k, RU +
    // original titles, typo/ё/ъ-tolerant), ranked by popularity. Hits that also exist on umedia
    // come back directly playable; the rest are discovery cards (poster backfilled from TMDB by
    // the tconst, IMDb rating shown). Lets the user find ANY series, not just the umedia subset.
    // Empty when the gateway is switched off / unconfigured / behind the breaker → callers fall
    // back to the local search().
    // Kids mode: always empty. A child searches the kids catalog on the TV, never the whole IMDb — the
    // gateway answers a kids profile with nothing anyway, but an older gateway would not.
    if (KidsMode::activeNow())
        return QUrl();
    const QString base = gatewayBase();
    if (base.isEmpty() || umpGatewayDown())
        return QUrl();
    QUrl url(base + QStringLiteral("/api/imdb/lookup"));
    url.setQuery(QStringLiteral("q=%1").arg(QString::fromUtf8(QUrl::toPercentEncoding(q))), QUrl::StrictMode);
    return url;
}

QVariantList Catalog::mergeLookupHits(const QByteArray &body, int *arraySize)
{
    QVariantList out;
    if (arraySize) *arraySize = 0;
    const QJsonDocument doc = QJsonDocument::fromJson(body);
    if (!doc.isArray())
        return out;
    const QJsonArray arr = doc.array();
    if (arraySize) *arraySize = int(arr.size());
    QVariantMap titles = m_root.value("titles").toMap();
    bool merged = false;
    static const char *pal[][2] = {
        {"#2a3470", "#0c0e1a"}, {"#5a2a4d", "#1a0e16"}, {"#264d4d", "#0c1a1a"}, {"#4d3a26", "#1a130c"},
        {"#3a264d", "#130c1a"}, {"#264d3a", "#0c1a13"}, {"#4d2630", "#1a0c10"}, {"#26404d", "#0c151a"}};
    for (const QJsonValue &v : arr) {
        const QJsonObject o = v.toObject();
        const QString ref = o.value("ref").toString();
        const QString title = o.value("title").toString();
        if (ref.isEmpty() || title.isEmpty()) continue;
        const bool playable = o.value("playable").toBool();
        const bool browsable = o.value("browsable").toBool();
        if (!playable && !browsable) continue;
        QVariantMap t;
        t.insert("id", ref);
        t.insert("title", title);
        t.insert("type", browsable ? QStringLiteral("series") : QStringLiteral("movie"));
        t.insert("source", "umedia");
        t.insert("dub", "umedia");
        t.insert("year", o.value("year").toInt());
        // A playable series gets a one-season placeholder the title page replaces with the real
        // listing (requestSeries); a discovery hit has no listing anywhere, so it has no seasons —
        // with 1 here, episodes() invented eight «Серия N» for it (B16).
        t.insert("seasons", (browsable && playable) ? 1 : 0);
        t.insert("tmdb", 0.0);
        // IMDb-index hits carry the real rating + tconst: the rating drives the star badge,
        // the tconst (imdbId) lets the client backfill a TMDB poster + episode stills. A hit
        // that isn't on umedia is a discovery card (available=false → dimmed, no play button).
        t.insert("imdb", o.value("rating").toDouble());
        t.insert("imdbId", o.value("imdbId").toString());
        t.insert("available", playable);
        if (o.contains("origTitle")) t.insert("origTitle", o.value("origTitle").toString());
        t.insert("age", "16+");
        t.insert("runtime", "");
        t.insert("desc", o.value("country").toString());
        if (o.contains("genres")) {
            QStringList gtrim;
            for (const QString &g : o.value("genres").toString().split(',', Qt::SkipEmptyParts))
                gtrim << g.trimmed();
            t.insert("genres", gtrim);
        }
        if (o.contains("poster")) t.insert("poster", o.value("poster").toString());
        quint32 h = 2166136261u;
        for (QChar c : title) { h ^= c.unicode(); h *= 16777619u; }
        const int pi = h % 8;
        t.insert("g0", pal[pi][0]);
        t.insert("g1", pal[pi][1]);
        t.insert("ga", int((h >> 3) % 360));
        // Not a catalog title — merged only so Title/Player can open it. byType(), search() and the
        // search index skip `_session` entries: a hit merged here used to surface in Home's tabs,
        // «Похожие» and every later local search for the rest of the session (B1).
        t.insert("_session", true);
        // Never shadow a real catalog entry that happens to share the id: tagging THAT one would hide
        // it from Home and from search. The hit is still listed; opening it opens the catalog card.
        // Anything this session put there itself IS replaced: an earlier hit, a registered credit,
        // and the bare stub rememberTitle() makes from a history entry (title/poster/year only — no
        // rating, genres or seasons; tagged too, and in m_sessionIds, which adoptRoot keeps free of
        // ids the projection carries).
        const QVariantMap have = titles.value(ref).toMap();
        if (have.isEmpty() || have.value("_session").toBool() || m_sessionIds.contains(ref)) {
            // A season count the title page already learned (mergeSeries) beats the hit's one-season
            // placeholder: re-searching an opened show must not shrink its season tabs to one.
            if (have.value("seasons").toInt() > t.value("seasons").toInt())
                t.insert("seasons", have.value("seasons"));
            titles.insert(ref, t);
            m_sessionIds.insert(ref);   // survives a catalog reload (adoptRoot)
            merged = true;
        }
        out.append(t);
    }
    if (merged)
        m_root.insert("titles", titles);   // merge so Title/Player resolve search hits
    return out;
}

bool Catalog::gatewayResolvableSeries(const QString &id)
{
    // The gateway can browse two id forms: a literal umedia playlist ref (carries cat_id=) and a
    // canonical imdb_<tconst> card it maps through offers -> idToRef. Anything else (a bundled
    // catalog id, a Jellyfin/Plex item) has no umedia listing to fetch — asking would just be a
    // guaranteed 404/502. Mirrors TitleScreen's own guard before _resolveUmedia().
    // Plus a YouTube Music album or playlist: the gateway lists its tracks from InnerTube (the music
    // player asks for one the catalog does not hold — a voice-search hit, a «Продолжить» card).
    return id.contains(QStringLiteral("cat_id=")) || id.startsWith(QStringLiteral("imdb_"))
        || id.startsWith(QStringLiteral("ytm_album_")) || id.startsWith(QStringLiteral("ytm_pl_"));
}

QUrl Catalog::seriesUrl(const QString &id, int season, const QString &imdbId) const
{
    const QString base = gatewayBase();
    if (base.isEmpty())
        return QUrl();
    QUrl url(base + QStringLiteral("/api/umedia/series"));
    // A literal cat_id-bearing id (umedia search result) is a real playlist_url — send it as `ref=`
    // like before. A canonical imdb_<tconst> merged-identity id has no such ref; send it as `id=` so
    // the gateway resolves it through the same offers->idToRef chain doResolve() uses for playback,
    // fetching the REAL season/episode data instead of the generic placeholder. The two forms are
    // mutually exclusive (a real cat_id ref never starts with "imdb_"), so a single startsWith check
    // picks the right param name. Single-pass arg(a,b): the percent-encoded ref contains "%2F" etc.,
    // and a chained .arg(season) would mistake that "%2" for placeholder 2 and corrupt the slash. One
    // pass replaces both safely.
    const QString param = id.startsWith(QStringLiteral("imdb_")) ? QStringLiteral("id") : QStringLiteral("ref");
    QString q = QStringLiteral("%1=%2&season=%3")
                    .arg(param, QString::fromUtf8(QUrl::toPercentEncoding(id)), QString::number(season));
    if (!imdbId.isEmpty())   // lets the gateway attach offline RU episode names + stills (episode_map)
        q += QStringLiteral("&imdbId=%1").arg(QString::fromUtf8(QUrl::toPercentEncoding(imdbId)));
    url.setQuery(q, QUrl::StrictMode);
    return url;
}

int Catalog::mergeSeries(const QString &id, int season, const QJsonObject &reply, bool fromDirect)
{
    const int seasons = reply.value("seasons").toInt();
    const QString knownImdb = imdbIdFor(id);
    const QString im = reply.value("imdbId").toString();
    const bool canFill = !id.startsWith(QLatin1String("ytm_")) && !reply.value("sourceEpisodeOrder").toBool()
        && !titlesMap().value(id).toMap().value("sourceEpisodeOrder").toBool()
        && (im.isEmpty() || knownImdb.isEmpty() || im == knownImdb);
    QVariantList eps;
    for (const QJsonValue &v : reply.value("episodes").toArray())
        eps.append(v.toObject().toVariantMap());
    // Only a real change bumps the revision (perf audit 03.11.2026, P1): Home asks for up to a dozen
    // listings at every start and the title page for its season at every open, and most answers are
    // exactly what the projection already carries — each bump rebuilt every shelf on the TV for nothing.
    bool changed = false;
    // The gateway names the tconst it matched a bare umedia ref to ("imdbId", when it knows one).
    // Keep it: the title page, the continue row and direct mode's TMDB lookups all identify the show
    // by it, and a cat_id ref carries none of its own. Never overwrite a tconst already known.
    if (!im.isEmpty()) {
        QVariantMap titles = m_root.value("titles").toMap();
        QVariantMap t = titles.value(id).toMap();
        if (!t.isEmpty() && t.value("imdbId").toString().isEmpty()) {
            t.insert("imdbId", im);
            titles.insert(id, t);
            m_root.insert("titles", titles);
            changed = true;
        }
        QVariantMap ids = m_root.value("imdbIds").toMap();
        if (ids.value(id).toString().isEmpty()) {
            ids.insert(id, im);
            m_root.insert("imdbIds", ids);
            changed = true;
        }
    }
    m_mergedSeriesIds.insert(id);
    // Merge into the in-memory catalog so Catalog.episodes(id, season), nextEpisode() and the
    // title's season count return the real data instead of the generic placeholder.
    if (seasons > 0) {
        QVariantMap titles = m_root.value("titles").toMap();
        QVariantMap t = titles.value(id).toMap();
        if (!t.isEmpty() && t.value("seasons").toInt() != seasons) {
            t.insert("seasons", seasons);
            titles.insert(id, t);
            m_root.insert("titles", titles);
            changed = true;
        }
        // Also recorded outside `titles`, because the id may not BE a catalog title at all (a umedia
        // ref opened from «Продолжить просмотр»). nextEpisode() needs the season count to tell "this
        // season just ended, roll into the next one" apart from "the show is over", and a bare stub
        // in `titles` would make every other titles-driven check think it found a real title.
        QVariantMap counts = m_root.value("seasonCounts").toMap();
        if (counts.value(id).toInt() != seasons) {
            counts.insert(id, seasons);
            m_root.insert("seasonCounts", counts);
            changed = true;
        }
    }
    if (!eps.isEmpty()) {
        QVariantMap epRoot = m_root.value("episodes").toMap();
        QVariantMap byId = epRoot.value(id).toMap();
        const QString sk = QString::number(season);
        const auto previous = byId.value(sk).toList();
        if (canFill) eps = fillMissingEpisodeMetadata(std::move(eps), previous);
        if (previous != eps) {
            byId.insert(sk, eps);
            epRoot.insert(id, byId);
            m_root.insert("episodes", epRoot);
            changed = true;
        }
        // Whose listing this season now is — a gateway answer supersedes a direct one (adoptRoot).
        const QString dk = id + QLatin1Char('|') + sk;
        if (fromDirect)
            m_directSeasons.insert(dk);
        else
            m_directSeasons.remove(dk);
    }
    if (changed)
        bumpRevision();
    return seasons;
}

void Catalog::rememberTitle(const QVariantMap &title)
{
    const QString id = title.value(QStringLiteral("id")).toString();
    if (id.isEmpty())
        return;
    QVariantMap titles = m_root.value(QStringLiteral("titles")).toMap();
    if (titles.contains(id))
        return;                     // a real catalog entry is always better than a hand-made stub
    QVariantMap t = title;
    t.remove(QStringLiteral("id"));
    if (!t.contains(QStringLiteral("type")))      t.insert(QStringLiteral("type"), QStringLiteral("series"));
    if (!t.contains(QStringLiteral("available"))) t.insert(QStringLiteral("available"), true);
    // Tagged like a search hit: a stub only lets Title/Player open the id. Untagged, every YouTube
    // video played this session (type "movie") turned up in «Все фильмы» and the genre rows (07.11.2026).
    t.insert(QStringLiteral("_session"), true);
    titles.insert(id, t);
    m_root.insert(QStringLiteral("titles"), titles);
    m_sessionIds.insert(id);
    bumpRevision();   // screens already bound to this id must notice it stopped being unknown
}

void Catalog::confirmIdentity(const QString &id, const QString &tconst)
{
    const auto base = gatewayBase();
    if (base.isEmpty() || KidsMode::activeNow()) { emit identitySaved(id,false,tr("Нужна связь с ПК")); return; }
    if (!m_nam) m_nam = new QNetworkAccessManager(this);
    QNetworkRequest req(QUrl(base + QStringLiteral("/api/library/match")));
    applyGatewayAuth(req); req.setTransferTimeout(8000);
    req.setHeader(QNetworkRequest::ContentTypeHeader,QStringLiteral("application/json"));
    auto *r = m_nam->post(req,QJsonDocument(QJsonObject{{"id",id},{"tconst",tconst}}).toJson(QJsonDocument::Compact));
    connect(r,&QNetworkReply::finished,this,[this,r,id,tconst] {
        r->deleteLater();
        const auto reply = QJsonDocument::fromJson(r->readAll()).object();
        if (r->error() != QNetworkReply::NoError || !reply.value("ok").toBool()) {
            emit identitySaved(id,false,reply.value("error").toString(tr("ПК не подтвердил привязку"))); return;
        }
        auto titles = titlesMap();
        if (titles.contains(id)) {
            auto t=titles.value(id).toMap();
            t["imdbId"]=tconst; t.remove("identityCandidates");
            titles[id]=t; m_root["titles"]=titles; bumpRevision();
        }
        emit identitySaved(id,true,QString());
        requestCatalogRebuild();
    });
}

void Catalog::requestCatalogRebuild()
{
    const QString base = gatewayBase();
    if (base.isEmpty()) {
        QTimer::singleShot(0, this, [this] { emit catalogRebuildChanged(false, tr("шлюз выключен")); });
        return;
    }
    if (!m_nam) m_nam = new QNetworkAccessManager(this);
    QNetworkRequest req(QUrl(base + QStringLiteral("/api/catalog/rebuild")));
    applyGatewayAuth(req);
    req.setHeader(QNetworkRequest::ContentTypeHeader, QStringLiteral("application/json"));
    QNetworkReply *reply = m_nam->post(req, QByteArray("{}"));
    connect(reply, &QNetworkReply::finished, this, [this, reply] {
        reply->deleteLater();
        umpGatewayReport(umpReplyReachedGateway(reply));
        const int http = reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt();
        // 409 = one is already running (a warm start can still be finishing its own) — that is not
        // an error for the user, the poll below reports it the same way as a rebuild we started.
        if (reply->error() != QNetworkReply::NoError && http != 409) {
            emit catalogRebuildChanged(false, tr("не удалось запустить"));
            return;
        }
        emit catalogRebuildChanged(true, tr("обновляю каталог… это займёт несколько минут"));
        pollCatalogRebuild(0);
    });
}

// One /api/health read every 3 s until the gateway says the crawl stopped. Bounded so a gateway that
// disappears mid-rebuild does not leave this polling forever — but generously: a full umedia sweep
// was MEASURED at over seven minutes, so a ten-minute cap would have reported failure on a healthy
// rebuild. Twenty minutes, and even then the wording says it is still going, not that it broke.
void Catalog::pollCatalogRebuild(int attempt)
{
    if (attempt > 400) {
        emit catalogRebuildChanged(false, tr("всё ещё идёт · можно закрыть настройки"));
        return;
    }
    const QString base = gatewayBase();
    if (base.isEmpty()) { emit catalogRebuildChanged(false, tr("шлюз выключен")); return; }
    QTimer::singleShot(3000, this, [this, attempt, base] {
        if (!m_nam) m_nam = new QNetworkAccessManager(this);
        QNetworkRequest req(QUrl(base + QStringLiteral("/api/health")));
        applyGatewayAuth(req);
        QNetworkReply *reply = m_nam->get(req);
        connect(reply, &QNetworkReply::finished, this, [this, reply, attempt] {
            reply->deleteLater();
            if (reply->error() != QNetworkReply::NoError) { pollCatalogRebuild(attempt + 1); return; }
            const QJsonObject o = QJsonDocument::fromJson(reply->readAll()).object();
            const QJsonObject rb = o.value(QStringLiteral("rebuild")).toObject();
            if (rb.value(QStringLiteral("running")).toBool()) {
                pollCatalogRebuild(attempt + 1);
                return;
            }
            const QString outcome = rb.value(QStringLiteral("outcome")).toString();
            const int titles = o.value(QStringLiteral("catalog")).toObject()
                                .value(QStringLiteral("titles")).toInt();
            if (outcome.startsWith(QStringLiteral("ok")))
                emit catalogRebuildChanged(false, tr("готово · %1 тайтлов").arg(titles));
            else
                emit catalogRebuildChanged(false, outcome.isEmpty() ? tr("готово") : outcome);
            // Pull the fresh projection straight away, so the shelves show the new titles as soon as
            // the user leaves Settings. The reload bumps `revision` when the projection changed,
            // which is what actually redraws them — before that bump existed this landed in memory
            // and the shelves kept rendering the startup snapshot until the app was restarted.
            // Asynchronous: nothing on screen needs to wait for it.
            requestReload();
        });
    });
}

void Catalog::requestSeries(const QString &id, int season, const QString &imdbIdIn, const QString &poster,
                            const QString &deviceListing)
{
    // The caller's tconst, else whatever this session already knows for the id — so a card that
    // carries none of its own still gets the gateway's episode overlay.
    const QString imdbId = imdbIdIn.isEmpty() ? imdbIdFor(id) : imdbIdIn;
    // DIRECT MODE: ask umedia for the season ourselves. The reply is folded in through the SAME
    // mergeSeries() the gateway path uses, so TitleScreen cannot tell where the episodes came from.
    // What direct mode cannot supply is the season COUNT — getOffers answers about ONE season, and
    // counting the others would mean a second round trip plus a copy of the gateway's season-node
    // classification. seasons=0 means "unknown" here, and TitleScreen already falls back to the
    // count it knows from the catalog (seasonCount, TitleScreen.qml:87).
    if ((umpDirectActive() || !deviceListing.isEmpty()) && season >= 1 && !id.isEmpty()) {
        QString cover = titlesMap().value(id).toMap().value(QStringLiteral("poster")).toString();
        if (cover.isEmpty()) cover = poster;   // a canonical id the catalog does not hold: the history's cover
        const QString ref = deviceListing.isEmpty() ? UmediaDirect::refFor(id, cover)
                          : QString::fromStdString(ump::umedia::seriesListingRef(deviceListing.toStdString()));
        if (!deviceListing.isEmpty() && ref.isEmpty()) { emit seriesReady(id,season,0,false); return; }
        if (!ref.isEmpty()) {
            UmediaDirect *ud = UmediaDirect::instance();
            // One-shot: a fresh connection per request, disconnected as soon as THIS season answers,
            // so a screen that asks repeatedly does not accumulate handlers.
            auto *guard = new QObject(this);
            const auto finish = [this, guard, id, season](int seasons) {
                guard->deleteLater();
                emit seriesReady(id, season, seasons, false);
            };
            // Match on the ref as well as the season: UmediaDirect delivers every answer (several
            // shows' listings can be in flight at once — Home asks for each rolled-over card), and
            // season 9 of one show must never be merged into another show that also asked for 9.
            connect(ud, &UmediaDirect::episodesReady, guard,
                    [this, finish, id, season, ref](const QString &r, int s, const QVariantList &eps, int seasonCount) {
                        if (s != season || r != ref)
                            return;
                        QJsonArray arr;
                        for (const QVariant &v : eps)
                            arr.append(QJsonObject::fromVariantMap(v.toMap()));
                        finish(mergeSeries(id, season, QJsonObject{{QStringLiteral("episodes"), arr},
                                                                   {QStringLiteral("seasons"), seasonCount}},
                                           /*fromDirect=*/true));
                    });
            connect(ud, &UmediaDirect::episodesFailed, guard,
                    [finish, season, ref](const QString &r, int s, const QString &) {
                        if (s == season && r == ref)
                            finish(0);
                    });
            ud->requestEpisodes(ref, season);
            return;
        }
        // No recoverable umedia ref → answer empty rather than fall through to a gateway that the
        // breaker has already declared gone.
        QTimer::singleShot(0, this, [this, id, season] { emit seriesReady(id, season, 0, false); });
        return;
    }
    const QUrl url = (id.isEmpty() || season < 1 || !gatewayResolvableSeries(id)) ? QUrl()
                                                                                 : seriesUrl(id, season, imdbId);
    if (!url.isValid() || url.isEmpty() || umpGatewayDown()) {
        // Answer anyway so a caller waiting on this signal stops waiting (and doesn't re-ask) — but
        // NEVER synchronously: this path fires while the gateway is down, i.e. from inside the very
        // binding that asked (HomeScreen's `continueList: buildContinue()`), and a handler that then
        // reassigns that property re-enters its own evaluation.
        QTimer::singleShot(0, this, [this, id, season] { emit seriesReady(id, season, 0, false); });
        return;
    }
    if (!m_nam) m_nam = new QNetworkAccessManager(this);
    QNetworkRequest areq(url); applyGatewayAuth(areq);
    // A cold browse of the series tree (seasons + a season's episodes) is slow — the same budget the
    // blocking twin allows, but nothing waits on it.
    areq.setTransferTimeout(12000);
    QNetworkReply *reply = m_nam->get(areq);
    connect(reply, &QNetworkReply::finished, this, [this, reply, id, season] {
        reply->deleteLater();
        umpGatewayReport(umpReplyReachedGateway(reply));
        int seasons = 0;
        if (reply->error() == QNetworkReply::NoError)
            seasons = mergeSeries(id, season, QJsonDocument::fromJson(reply->readAll()).object());
        // The gateway 404s a season that is confirmed out of range (a stale season count let a tab
        // render past the real one) — an answer, unlike a timeout; the title page says so.
        const bool notFound = reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt() == 404;
        emit seriesReady(id, season, seasons, notFound);
    });
}

QVariantMap Catalog::nextEpisode(const QString &id, int season, int episode) const
{
    auto next = nextInCatalog(id,season,episode);
    if (!KidsMode::activeNow() || next.isEmpty())
        return next;
    const auto blocked = KidsMode::blocksForTitle(id);
    while (!next.isEmpty()) {
        const int s = next.value("s").toInt();
        const int e = next.value("e").toInt();
        if (!blocked.value(QString::number(s) + ":" + QString::number(e)).toBool())
            break;
        // Beyond an unconfirmed episode, wait for the real season listing.
        if (next.value("guessed").toBool() || s < season || (s == season && e <= episode))
            return {};
        season = s;
        episode = e;
        next = nextInCatalog(id,s,e);
    }
    return next;
}

QVariantMap Catalog::nextInCatalog(const QString &id, int season, int episode) const
{
    if (id.isEmpty() || episode <= 0)
        return {};
    const int s = season > 0 ? season : 1;
    const QVariantMap t = title(id);
    // A known MOVIE has no "next episode" — and neither has a known series' bogus season.
    if (!t.isEmpty() && t.value("type").toString() != QStringLiteral("series"))
        return {};

    const QVariantMap byId = m_root.value("episodes").toMap().value(id).toMap();
    const QString curKey = QString::number(s), nextKey = QString::number(s + 1);
    const bool haveCur = byId.contains(curKey);

    auto pick = [](const QVariantList &eps, int n) {
        for (const QVariant &v : eps) {
            const QVariantMap ep = v.toMap();
            if (ep.value("n").toInt() == n)
                return ep;
        }
        return QVariantMap();
    };
    auto answer = [](int ns, int ne, const QVariantMap &ep, bool guessed) {
        QVariantMap out;
        out.insert("s", ns);
        out.insert("e", ne);
        out.insert("title", ep.value("title").toString());
        out.insert("still", ep.value("still").toString());
        out.insert("overview", ep.value("overview",ep.value("desc")).toString());
        if (guessed) out.insert("guessed", true);
        return out;
    };

    // 1) the next episode of the season we're in, when its real listing is known
    if (haveCur) {
        const QVariantMap ep = pick(byId.value(curKey).toList(), episode + 1);
        if (!ep.isEmpty())
            return answer(s, episode + 1, ep, false);
    }
    // 2) season boundary — ONLY with this season's real listing in hand. Without it we do not know
    //    that the season ended here, and rolling into s+1 would skip whatever is left of s (which is
    //    exactly what happened when the user had browsed season s+1 in the title page but the
    //    listing for s itself had failed to resolve).
    if (haveCur) {
        if (byId.contains(nextKey)) {
            const QVariantMap ep = pick(byId.value(nextKey).toList(), 1);
            if (!ep.isEmpty())
                return answer(s + 1, 1, ep, false);
        }
        const int seasons = std::max(t.value("seasons").toInt(),
                                     m_root.value("seasonCounts").toMap().value(id).toInt());
        if (seasons > s)
            return answer(s + 1, 1, QVariantMap(), true);   // exists, listing not fetched yet
        return {};                                          // real listing, nothing after it: finished
    }
    // 3) nothing real known about this series (an out-of-catalog umedia ref opened straight from
    //    «Продолжить просмотр»). Best effort: the next episode of the same season. Flagged as a
    //    guess so the caller can pull the listing and re-ask.
    return answer(s, episode + 1, QVariantMap(), true);
}

QVariantMap Catalog::umediaSeries(const QString &id, int season, const QString &imdbIdIn)
{
    QVariantMap out;
    if (id.isEmpty())
        return out;
    const QString imdbId = imdbIdIn.isEmpty() ? imdbIdFor(id) : imdbIdIn;
    const QUrl url = seriesUrl(id, season, imdbId);
    if (!url.isValid() || url.isEmpty() || umpGatewayDown())
        return out;

    QNetworkAccessManager nam;
    QNetworkRequest areq(url); applyGatewayAuth(areq);
    QNetworkReply *reply = nam.get(areq);
    QEventLoop loop;
    QTimer timer; timer.setSingleShot(true);
    QObject::connect(&timer, &QTimer::timeout, &loop, &QEventLoop::quit);
    QObject::connect(reply, &QNetworkReply::finished, &loop, &QEventLoop::quit);
    timer.start(umpBlockingTimeoutMs(12000));   // a cold browse of the series tree (seasons + a season's episodes) is slow
    loop.exec();

    umpGatewayReport(umpReplyReachedGateway(reply));
    if (reply->isFinished() && reply->error() == QNetworkReply::NoError) {
        const QJsonObject o = QJsonDocument::fromJson(reply->readAll()).object();
        QVariantList eps;
        for (const QJsonValue &v : o.value("episodes").toArray())
            eps.append(v.toObject().toVariantMap());
        out.insert("seasons", mergeSeries(id, season, o));
        out.insert("episodes", eps);
    } else {
        // The gateway (server/main.cpp) 404s /api/umedia/series when the requested season is
        // confirmed out of range (e.g. a stale cached title.seasons let a season tab render past
        // the real count). Surface that as an explicit notFound=true so TitleScreen.qml can show a
        // graceful "no episodes" state instead of falling through to Catalog::episodes()'s generic
        // 8-episode placeholder fabrication. Any OTHER failure (timeout, network error, 502, etc.)
        // leaves `out` empty with no notFound key — same as before this fix — so a title that's
        // still genuinely resolving is never mistaken for a confirmed-empty season (iter 19).
        const int httpStatus = reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt();
        if (httpStatus == 404)
            out.insert("notFound", true);
    }
    reply->deleteLater();
    return out;
}

void Catalog::registerTitle(const QVariantMap &t)
{
    const QString id = t.value("id").toString();
    if (id.isEmpty()) return;
    QVariantMap titles = m_root.value("titles").toMap();
    const QVariantMap have = titles.value(id).toMap();
    if (!have.isEmpty() && !have.value("_session").toBool())
        return;                        // a real catalog entry is always better than a credit card
    // Tagged like a live search hit: a TMDB credit is opened from the filmography, it is not a
    // catalog title, and Home's tabs, «Похожие» and local search must not start listing it (B1).
    QVariantMap m = t;
    m.insert(QStringLiteral("_session"), true);
    titles.insert(id, m);
    m_root.insert("titles", titles);   // so Catalog.title(id) resolves it (detail screen isn't blank)
    m_sessionIds.insert(id);
    bumpRevision();
}

QVariantList Catalog::search(const QString &query) const
{
    // Same matching and ranking as the search overlay (SearchCore: exact > prefix > substring /
    // all tokens > year / genre, over the title AND the original title, rating then year as the
    // tie-break), over the same index — so nothing here normalizes the catalog per call any more.
    const std::shared_ptr<const SearchCore::Index> idx = searchIndex();
    const QString nq = SearchCore::normForSearch(query);
    const QList<SearchCore::Item> items = nq.isEmpty() ? idx->entries() : idx->match(nq);
    QVariantList out;
    out.reserve(items.size());
    for (const SearchCore::Item &it : items)
        out.append(it.full);
    return out;
}

void Catalog::buildEpisodeSearchIndex() const
{
    m_episodeSearch.clear();
    const auto shows = m_root.value("episodes").toMap();
    const auto titles = titlesMap();
    for (auto show = shows.cbegin(); show != shows.cend(); ++show) {
        const auto title = titles.value(show.key()).toMap();
        if (title.value("mediaKind", title.value("type")) != QStringLiteral("series") || show.key().startsWith("ytm_"))
            continue;
        const auto seasons = show.value().toMap();
        for (auto season = seasons.cbegin(); season != seasons.cend(); ++season) {
            for (const auto &value : season.value().toList()) {
                const auto ep = value.toMap();
                const QString name = ep.value("title").toString();
                const int number = ep.value("n").toInt();
                if (name.isEmpty() || number <= 0)
                    continue;
                m_episodeSearch.append({show.key(), name, SearchCore::normForSearch(name),
                                        ep.value("still").toString(), season.key().toInt(), number,
                                        sourceEpisodeSeconds(ep)});
            }
        }
    }
    m_episodeSearchReady = true;
}

QVariantList Catalog::matchingEpisodes(const QString &query) const
{
    QVariantList hits;
    if (query.isEmpty())
        return hits;
    if (!m_episodeSearchReady)
        buildEpisodeSearchIndex();
    const auto titles = titlesMap();
    for (const auto &ep : m_episodeSearch) {
        if (!ep.normalized.contains(query))
            continue;
        auto card = titles.value(ep.show).toMap();
        card["id"] = QStringLiteral("episode:%1:%2:%3").arg(ep.show).arg(ep.season).arg(ep.episode);
        card["episodeParent"] = ep.show;
        card["s"] = ep.season;
        card["e"] = ep.episode;
        card["title"] = tr("%1 · %2 · S%3E%4").arg(ep.name, card.value("title").toString()).arg(ep.season).arg(ep.episode);
        if (!ep.still.isEmpty())
            card["poster"] = ep.still;
        card["runtimeMin"] = ep.seconds > 0 ? (ep.seconds + 59) / 60 : card.value("episodeMinutes").toInt();
        hits.append(card);
        if (hits.size() == 80)
            break;
    }
    return hits;
}

std::shared_ptr<const SearchCore::Index> Catalog::searchIndex(bool *rebuilt) const
{
    if (rebuilt) *rebuilt = false;
    if (m_searchIndex && m_indexRevision == m_revision && m_indexDirect == m_direct)
        return m_searchIndex;
    // Every change to what search can find bumps the revision (a reload, a merged season, a direct
    // mode switch — the constructor bumps on that one too); live hits do not, and the index skips
    // them anyway. So "same revision" means "same index", and the rebuild waits for the next search.
    QStringList homeIds;
    for (const QVariant &r : m_root.value(QStringLiteral("homeRows")).toList())
        for (const QVariant &id : r.toMap().value(QStringLiteral("items")).toList())
            homeIds << id.toString();
    SearchCore::Index::Overlay overlay;
    if (m_direct)   // once per title per build, not per keystroke
        overlay = [this](const QString &id, QVariantMap &t) { applyDirectOverlay(id, t); };
    m_searchIndex = SearchCore::Index::build(titlesMap(), homeIds, overlay, m_searchIndex.get());
    m_indexRevision = m_revision;
    m_indexDirect = m_direct;
    if (rebuilt) *rebuilt = true;
    return m_searchIndex;
}

QString Catalog::gatewayBase() const
{
    return umpGatewayBase();   // the shared rule (GatewayAuth.h), read through its one QSettings
}

void Catalog::requestRecommendations(const QString &profile)
{
    const QString base = gatewayBase();
    if (base.isEmpty()) { emit recommendationsReady({}); return; }
    QUrl url(base + QStringLiteral("/api/recommendations"));
    if (!profile.isEmpty())
        url.setQuery(QStringLiteral("profile=%1").arg(QString::fromUtf8(QUrl::toPercentEncoding(profile))), QUrl::StrictMode);
    if (!m_nam) m_nam = new QNetworkAccessManager(this);
    QNetworkRequest areq(url); applyGatewayAuth(areq);
    QNetworkReply *reply = m_nam->get(areq);
    connect(reply, &QNetworkReply::finished, this, [this, reply] {
        reply->deleteLater();
        umpGatewayReport(umpReplyReachedGateway(reply));
        QVariantList out;
        if (reply->error() == QNetworkReply::NoError) {
            const QJsonDocument doc = QJsonDocument::fromJson(reply->readAll());
            if (doc.isArray())
                for (const QJsonValue &v : doc.array()) out.append(v.toObject().toVariantMap());
        }
        emit recommendationsReady(out);
    });
}

QVariantList Catalog::recommendations(const QString &profile)
{
    const QString base = gatewayBase();
    if (base.isEmpty() || umpGatewayDown()) return {};
    QUrl url(base + QStringLiteral("/api/recommendations"));
    if (!profile.isEmpty())
        url.setQuery(QStringLiteral("profile=%1").arg(QString::fromUtf8(QUrl::toPercentEncoding(profile))), QUrl::StrictMode);
    QNetworkAccessManager nam;
    QNetworkRequest areq(url); applyGatewayAuth(areq);
    QNetworkReply *reply = nam.get(areq);
    QEventLoop loop; QTimer timer; timer.setSingleShot(true);
    QObject::connect(&timer, &QTimer::timeout, &loop, &QEventLoop::quit);
    QObject::connect(reply, &QNetworkReply::finished, &loop, &QEventLoop::quit);
    timer.start(umpBlockingTimeoutMs(3000));
    loop.exec();
    umpGatewayReport(umpReplyReachedGateway(reply));
    QVariantList out;
    if (reply->isFinished() && reply->error() == QNetworkReply::NoError) {
        const QJsonDocument doc = QJsonDocument::fromJson(reply->readAll());
        if (doc.isArray())
            for (const QJsonValue &v : doc.array()) out.append(v.toObject().toVariantMap());
    } else {
        reply->abort();
    }
    reply->deleteLater();
    return out;
}

QVariantList Catalog::channels()
{
    const QString base = gatewayBase();
    if (base.isEmpty() || umpGatewayDown()) return {};
    QNetworkAccessManager nam;
    QNetworkRequest creq{QUrl(base + QStringLiteral("/api/channels"))}; applyGatewayAuth(creq);
    QNetworkReply *reply = nam.get(creq);
    QEventLoop loop; QTimer timer; timer.setSingleShot(true);
    QObject::connect(&timer, &QTimer::timeout, &loop, &QEventLoop::quit);
    QObject::connect(reply, &QNetworkReply::finished, &loop, &QEventLoop::quit);
    timer.start(umpBlockingTimeoutMs(6000));   // get_live_streams + an M3U fetch (server-side cached ~5 min)
    loop.exec();
    umpGatewayReport(umpReplyReachedGateway(reply));
    QVariantList out;
    if (reply->isFinished() && reply->error() == QNetworkReply::NoError) {
        const QJsonObject o = QJsonDocument::fromJson(reply->readAll()).object();
        for (const QJsonValue &v : o.value(QStringLiteral("channels")).toArray())
            out.append(v.toObject().toVariantMap());
    } else {
        reply->abort();
    }
    reply->deleteLater();
    return out;
}

void Catalog::download(const QString &id, int s, int e, const QString &title)
{
    const QString base = gatewayBase();
    if (base.isEmpty() || umpGatewayDown()) return;
    const QJsonObject body{{"id", id}, {"s", s}, {"e", e}, {"title", title}};
    QNetworkAccessManager nam;
    QNetworkRequest req(QUrl(base + QStringLiteral("/api/download")));
    req.setHeader(QNetworkRequest::ContentTypeHeader, "application/json");
    applyGatewayAuth(req);
    QNetworkReply *reply = nam.post(req, QJsonDocument(body).toJson(QJsonDocument::Compact));
    QEventLoop loop; QTimer timer; timer.setSingleShot(true);
    QObject::connect(&timer, &QTimer::timeout, &loop, &QEventLoop::quit);
    QObject::connect(reply, &QNetworkReply::finished, &loop, &QEventLoop::quit);
    timer.start(umpBlockingTimeoutMs(6000));   // the server starts the download in a worker and returns immediately
    loop.exec();
    umpGatewayReport(umpReplyReachedGateway(reply));
    reply->deleteLater();
}

// The status of one "<id>|<s>|<e>" entry in a /api/downloads reply ("none" when it is not listed).
static QString downloadStatusFrom(const QByteArray &body, const QString &id, int s, int e)
{
    const QJsonDocument doc = QJsonDocument::fromJson(body);
    if (!doc.isArray())
        return QStringLiteral("none");
    const QString key = id + "|" + QString::number(s) + "|" + QString::number(e);
    for (const QJsonValue &v : doc.array()) {
        const QJsonObject o = v.toObject();
        if (o.value("key").toString() == key) return o.value("status").toString();
    }
    return QStringLiteral("none");
}

void Catalog::requestDownloadStatus(const QString &id, int s, int e)
{
    const QString base = gatewayBase();
    if (base.isEmpty() || umpGatewayDown()) {
        QTimer::singleShot(0, this, [this, id, s, e] { emit downloadStatusReady(id, s, e, QStringLiteral("none")); });
        return;
    }
    if (!m_nam) m_nam = new QNetworkAccessManager(this);
    QNetworkRequest dreq{QUrl(base + QStringLiteral("/api/downloads"))};
    applyGatewayAuth(dreq);
    dreq.setTransferTimeout(4000);   // the blocking twin's budget; nothing waits on it now
    QNetworkReply *reply = m_nam->get(dreq);
    connect(reply, &QNetworkReply::finished, this, [this, reply, id, s, e] {
        reply->deleteLater();
        umpGatewayReport(umpReplyReachedGateway(reply));
        const QString status = reply->error() == QNetworkReply::NoError
                                   ? downloadStatusFrom(reply->readAll(), id, s, e)
                                   : QStringLiteral("none");
        emit downloadStatusReady(id, s, e, status);
    });
}

QString Catalog::downloadStatus(const QString &id, int s, int e)
{
    const QString base = gatewayBase();
    if (base.isEmpty() || umpGatewayDown()) return QStringLiteral("none");
    QNetworkAccessManager nam;
    QNetworkRequest dreq{QUrl(base + QStringLiteral("/api/downloads"))}; applyGatewayAuth(dreq);
    QNetworkReply *reply = nam.get(dreq);
    QEventLoop loop; QTimer timer; timer.setSingleShot(true);
    QObject::connect(&timer, &QTimer::timeout, &loop, &QEventLoop::quit);
    QObject::connect(reply, &QNetworkReply::finished, &loop, &QEventLoop::quit);
    timer.start(umpBlockingTimeoutMs(4000));
    loop.exec();
    umpGatewayReport(umpReplyReachedGateway(reply));
    QString status = QStringLiteral("none");
    if (reply->isFinished() && reply->error() == QNetworkReply::NoError)
        status = downloadStatusFrom(reply->readAll(), id, s, e);
    reply->deleteLater();
    return status;
}

void Catalog::removeDownload(const QString &id, int s, int e)
{
    const QString base = gatewayBase();
    if (base.isEmpty() || umpGatewayDown()) return;
    const QJsonObject body{{"id", id}, {"s", s}, {"e", e}};
    QNetworkAccessManager nam;
    QNetworkRequest req(QUrl(base + QStringLiteral("/api/download/delete")));
    req.setHeader(QNetworkRequest::ContentTypeHeader, "application/json");
    applyGatewayAuth(req);
    QNetworkReply *reply = nam.post(req, QJsonDocument(body).toJson(QJsonDocument::Compact));
    QEventLoop loop; QTimer timer; timer.setSingleShot(true);
    QObject::connect(&timer, &QTimer::timeout, &loop, &QEventLoop::quit);
    QObject::connect(reply, &QNetworkReply::finished, &loop, &QEventLoop::quit);
    timer.start(umpBlockingTimeoutMs(6000));
    loop.exec();
    umpGatewayReport(umpReplyReachedGateway(reply));
    reply->deleteLater();
}
