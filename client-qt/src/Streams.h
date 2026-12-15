#pragma once
#include <QObject>
#include <QString>
#include <QVariantMap>
#include <QHash>
#include <QSet>
#include <QElapsedTimer>
#include "sources/UmediaXml.h"
#include <QSettings>
#include <QUrl>
#include <QUrlQuery>
#include <QNetworkAccessManager>
#include <QNetworkProxy>
#include <QNetworkRequest>
#include <QNetworkReply>
#include <QEventLoop>
#include <QTimer>
#include <QJsonDocument>
#include <QJsonObject>
#include <QJsonArray>
#include <QtQml/qqmlregistration.h>
#include "GatewayAuth.h"
#include "UmediaDirect.h"
#include "EngineChoice.h"   // playerEngine(): the engine rule shared with the player
#include "VideoCaps.h"      // umpVideoCaps(): the hardware decoders, for a YouTube video's picture
#include "config.h"   // UMP_DEFAULT_SERVER_IP / UMP_DEFAULT_USE_GATEWAY

// Stream-resolution seam. When a PC-gateway is configured it resolves the real playable URL + CDN
// headers + embedded-audio info from /api/streams (which goes through the source-adapter registry —
// the Umedia adapter for real content, the demo clip as fallback). Without a gateway it returns the
// bundled demo clip so the app still runs. Late binding lives on the server: this asks for a fresh
// URL each time the player opens a (title, season, episode).
class Streams : public QObject
{
    Q_OBJECT
    QML_ELEMENT
    QML_SINGLETON
    Q_PROPERTY(bool deviceSeriesEnabled READ deviceSeriesEnabled CONSTANT)
public:
    bool deviceSeriesEnabled() const { return umpTvSeriesPlayback(); }
    explicit Streams(QObject *parent = nullptr) : QObject(parent)
    {
        // Direct-mode answers are re-emitted through THIS object's resolvedReady, so QML has one
        // signal to listen to whichever path served the request. Tokens are caller-supplied and
        // already unique per request, so there is nothing to disambiguate.
        connect(UmediaDirect::instance(), &UmediaDirect::resolvedReady, this,
                [this](const QString &token, const QVariantMap &result) {
                    if (token.startsWith(QStringLiteral("__now")))
                        return;   // private token of a blocking resolveNow — not a QML request
                    const auto plan = m_tvPlans.take(token);
                    QVariantMap out = plan.isEmpty() ? result : withTvPlan(result, plan);
                    if (m_directFailovers.remove(token)) {
                        if (out.value(QStringLiteral("browserVerification")).toBool()
                            && !umpSetting(QStringLiteral("kidsMode"), false).toBool()) {
                            out.insert(QStringLiteral("httpStatus"), 403);
                            out.insert(QStringLiteral("allowInAppCheck"), true);
                            out.insert(QStringLiteral("watchLocalCopy"), true);
                        }
                    }
                    emit resolvedReady(token, out);
                });
    }

    // Resolve a stream for a canonical (id, season, episode). On success returns
    //   { videoUrl, container, source, userAgent, referer, audio:[...] }
    // On failure videoUrl is absent/empty and it instead carries the gateway's diagnosis:
    //   { httpStatus, retryable, errorMessage } — retryable=true means a transient condition
    //   (source rate-limited/blocked/network hiccup, doResolve's 503) as opposed to a terminal
    //   404/403 (title genuinely missing or geo/auth-blocked), so the player can tell "try again
    //   shortly" apart from "this isn't here" instead of showing the same message for both.
    // Blocking (short timeout), mirroring Catalog's gateway pull — called once when the player opens.
    // altLink/altTitle: always empty since 2026-10-23 — they carried a torrent release picked in the
    // player's «Источник» menu, and torrents are not a playback source any more (a gateway answers an
    // alt= with 410). Kept in the signature only because the QML call sites pass them positionally.
    // directRef (optional): the umedia listing ref for this title, as computed by
    // UmediaDirect.refFor(id, poster, ref) on the QML side — the caller is the one holding the
    // history entry that knows the poster. Empty = direct mode cannot serve this title.
    Q_INVOKABLE QVariantMap resolve(const QString &id, int season, int episode, const QString &src = QString(),
                                    const QString &altLink = QString(), const QString &altTitle = QString(),
                                    const QString &directRef = QString()) {
        QVariantMap out;
        const QString base = gatewayBase();
        // DIRECT MODE: skip the gateway entirely rather than spend the whole budget discovering it is
        // still gone. The breaker is already open (or the user pinned the mode in Settings).
        const bool direct = umpDirectActive();
        if (!base.isEmpty() && !direct) {
            // NOTE: deliberately NOT gated on the circuit breaker. This is the one call the user
            // actually asked for (pressing play), it already has its own error overlay + retry, and
            // skipping it made "Продолжить просмотр" fail instantly for 30 s after any unrelated
            // background 404 (e.g. asking for a season that doesn't exist).
            const QUrl url = streamUrl(id, season, episode, src, altLink, altTitle);

            QNetworkAccessManager nam;
            QNetworkRequest sreq(url); applyGatewayAuth(sreq);
            QNetworkReply *reply = nam.get(sreq);
            QEventLoop loop;
            QTimer timer;
            timer.setSingleShot(true);
            QObject::connect(&timer, &QTimer::timeout, &loop, &QEventLoop::quit);
            QObject::connect(reply, &QNetworkReply::finished, &loop, &QEventLoop::quit);
            // An alt (torrent) resolve does add + metadata wait server-side — give it longer than the
            // plain umedia walk before declaring the gateway dead.
            // umpPlaybackTimeoutMs, not umpBlockingTimeoutMs: on Android the generic 4 s cap cut
            // this call off mid-answer (resolve-done 3874/4595 ms ok=false) — see GatewayAuth.h.
            timer.start(umpPlaybackTimeoutMs(altLink.isEmpty() ? 15000 : 30000));
                                 // streams resolve may walk the live Umedia tree, and a
                                 // multi-season serial needs a 2nd season-node fetch — 8 s was too tight
            loop.exec();

            // Gateway "alive" = ANY HTTP status came back (a 404 for one missing title must not open
            // the breaker for the whole gateway); only no-response (timeout/refused) counts as down.
            umpGatewayReport(reply->isFinished()
                             && (reply->error() == QNetworkReply::NoError
                                 || reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt() > 0));
            // doResolve (server/main.cpp) distinguishes a transient failure (429/503/network — 503 +
            // retryable:true) from a terminal one (403 blocked, 404 not found) in the JSON body it
            // sends alongside the HTTP status, even on error; parseStreamReply carries that through
            // so the player can tell "try again shortly" apart from "this isn't here".
            out = parseStreamReply(reply);
            if (out.contains("tvSeries")) {
                reply->deleteLater();
                const auto plan = out.value("tvSeries").toMap();
                const auto listing = checkedTvListing(plan, season, episode);
                if (listing.isEmpty()) return {};
                return withTvPlan(UmediaDirect::instance()->resolveNow(listing,season,episode,30000),plan);
            }
            if (out.value("videoUrl").toString().isEmpty())
                reply->abort();
            reply->deleteLater();
        }
        // DIRECT FALLBACK. Entered when direct mode is on, or when the gateway did not ANSWER at all
        // (httpStatus 0 = timeout/refused). Deliberately NOT entered on a real gateway verdict: a 404
        // for a season that does not exist is an answer, and papering over it with a second walk
        // would hide gateway faults behind a slower path that gives the same result.
        if (out.value("videoUrl").toString().isEmpty()
            && (direct || base.isEmpty() || out.value("httpStatus").toInt() == 0)) {
            const QString ref = UmediaDirect::refFor(id, QString(), directRef);
            if (!ref.isEmpty()) {
                // Same budget as the gateway leg: a direct umedia walk was measured at 4.9 s on the TV
                // (22.09.2026), past the old 4 s cap — the episode failed although umedia answered.
                const QVariantMap d = UmediaDirect::instance()->resolveNow(ref, season, episode,
                                                                          umpPlaybackTimeoutMs(15000));
                // Keep the direct diagnosis only if it actually produced a stream, or if there was no
                // gateway verdict to report in the first place — otherwise the gateway's own error is
                // the more informative one to show.
                if (!d.value("videoUrl").toString().isEmpty() || out.isEmpty())
                    out = d;
            }
        }
        return out;
    }

    // Legacy convenience used by existing bindings: just the URL.
    Q_INVOKABLE QString videoUrl(const QString &id, int season, int episode) {
        return resolve(id, season, episode).value("videoUrl").toString();
    }

    // ASYNC twin of resolve(), for switching source WHILE something is already playing. The blocking
    // one is fine when the player is opening (there is nothing on screen to freeze), but picking a
    // torrent release means the gateway adds it to TorrServer and waits for metadata — up to ten
    // seconds during which the whole UI used to sit still and then, often enough, answer "нет такой
    // серии". Here the request runs in the background: the current stream keeps playing, and the
    // caller swaps to the new URL only if one actually arrives. Emits resolvedReady(token, result)
    // with the same map resolve() returns, so both paths read identically on the QML side.
    Q_INVOKABLE void resolveAsync(const QString &id, int season, int episode, const QString &src,
                                  const QString &altLink, const QString &altTitle, const QString &token,
                                  const QString &directRef = QString(), bool refreshYouTube = false,
                                  const QString &viewSession = QString(), bool gatewayRequired = false, bool localOnly = false) {
        // In direct mode there is no gateway to ask, and an alt (torrent) release is a gateway-only
        // feature — the pill's «Источник» menu is disabled there, so this only ever carries the
        // default umedia source.
        if (umpDirectActive() || gatewayBase().isEmpty()) {
            if (localOnly) { emit resolvedReady(token, {}); return; }
            if (gatewayRequired) { emit resolvedReady(token,{{"httpStatus",503},{"retryable",true},{"errorMessage","Для этого запроса нужен домашний шлюз"}}); return; }
            const QString ref = UmediaDirect::refFor(id, QString(), directRef);
            UmediaDirect::instance()->resolveAsync(ref, season, episode, token);   // re-emitted above
            return;
        }
        const QString ytRefresh = refreshYouTube ? QStringLiteral("1") : QStringLiteral("0");
        QUrl url = streamUrl(id, season, episode, src, altLink, altTitle, ytRefresh, !gatewayRequired && !localOnly);
        if (localOnly && !url.isEmpty()) url.setPath(QStringLiteral("/api/streams/local"));
        if (!viewSession.isEmpty() && !url.isEmpty()) {
            QUrlQuery q(url); q.addQueryItem("viewSession",viewSession); url.setQuery(q);
        }
        if (url.isEmpty()) { emit resolvedReady(token, QVariantMap{}); return; }
        if (!m_nam) m_nam = new QNetworkAccessManager(this);
        QNetworkRequest sreq(url); applyGatewayAuth(sreq);
        QNetworkReply *reply = m_nam->get(sreq);
        // Cold YouTube extraction has a 30 s watchdog on the gateway. Allow time for that reply;
        // the 15 s budget for ordinary streams can discard a valid result from a slow extraction.
        const bool youtubeVideo = id.startsWith(QStringLiteral("ytv_"));
        const int timeoutMs = youtubeVideo ? 35000 : (altLink.isEmpty() ? 15000 : 30000);
        QTimer::singleShot(timeoutMs, reply,
                           [reply] { if (reply->isRunning()) reply->abort(); });
        // Only the default/umedia source has a direct twin: a torrent release or a library source the
        // user picked must not silently turn into the umedia stream.
        const bool umediaLeg = altLink.isEmpty()
                               && (src.isEmpty() || src.compare(QStringLiteral("umedia"), Qt::CaseInsensitive) == 0);
        const QString ref = umediaLeg && !localOnly ? UmediaDirect::refFor(id, QString(), directRef) : QString();
        connect(reply, &QNetworkReply::finished, this, [this, reply, token, ref, season, episode, gatewayRequired, localOnly] {
            reply->deleteLater();
            if (!localOnly)
                umpGatewayReport(reply->error() == QNetworkReply::NoError
                                 || reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt() > 0);
            const QVariantMap out = parseStreamReply(reply);
            if (!localOnly && out.contains("tvSeries")) {
                resolveTvSeries(out.value("tvSeries").toMap(), season, episode, token);
                return;
            }
            // The same direct fallback resolve() has, so this is a complete non-blocking stand-in for
            // it (the way to open the player without any nested wait — see umpPlaybackTimeoutMs):
            // the gateway did not ANSWER at all (httpStatus 0) and a umedia ref is known → ask umedia
            // ourselves; its answer arrives through the same resolvedReady(token, …).
            if (out.value("videoUrl").toString().isEmpty() && out.value("httpStatus").toInt() == 0
                && !ref.isEmpty() && !gatewayRequired) {
                UmediaDirect::instance()->resolveAsync(ref, season, episode, token);
                return;
            }
            emit resolvedReady(token, out);
        });
    }

    Q_INVOKABLE void resolveTvSeries(const QVariantMap &plan, int season, int episode, const QString &token) {
        const auto ref = checkedTvListing(plan,season,episode);
        if (ref.isEmpty()) { emit resolvedReady(token,{}); return; }
        m_tvPlans.insert(token,plan);
        UmediaDirect::instance()->resolveAsync(ref,season,episode,token);
    }

    // Direct umedia.click resolution bypassing the gateway — used by PlayerScreen when the gateway
    // drops mid-playback while playing a gateway-hosted copy (cache / prepared / download / local).
    Q_INVOKABLE void resolveDirectAsync(const QString &ref, int season, int episode, const QString &token) {
        if (ref.isEmpty()) { emit resolvedReady(token, QVariantMap{}); return; }
        m_directFailovers.insert(token);
        UmediaDirect::instance()->resolveAsync(ref, season, episode, token);
    }

    // True when `url` is hosted on the configured gateway origin (regardless of whether direct mode
    // has already flipped active, so mid-playback failover still recognises a gateway cache URL).
    Q_INVOKABLE bool isGatewayUrl(const QString &url) const {
        const QString base = gatewayBase();
        if (base.isEmpty() || url.isEmpty()) return false;
        const QUrl u(url), g(base);
        if (!u.isValid() || !g.isValid()) return false;
        const auto portOf = [](const QUrl &x) {
            return x.port() > 0 ? x.port()
                                : (x.scheme().compare(QStringLiteral("https"), Qt::CaseInsensitive) == 0 ? 443 : 80);
        };
        return u.scheme().compare(g.scheme(), Qt::CaseInsensitive) == 0
               && u.host().compare(g.host(), Qt::CaseInsensitive) == 0
               && portOf(u) == portOf(g);
    }

    // Lightweight /api/health probe for an active gateway-hosted stream. Emits
    // gatewayHealthChecked(token, reachable, elapsedMs) so the player can tell a powered-off PC
    // (5 s timeout or confirmed refusal) apart from a brief process restart before switching source.
    Q_INVOKABLE void checkGatewayHealth(const QString &token, bool markDownOnFail = false) {
        const QString base = gatewayBase();
        if (base.isEmpty()) {
            QTimer::singleShot(0, this, [this, token] { emit gatewayHealthChecked(token, false, 0); });
            return;
        }
        if (!m_healthNam) {
            m_healthNam = new QNetworkAccessManager(this);
            m_healthNam->setProxy(QNetworkProxy(QNetworkProxy::NoProxy));
        }
        QNetworkRequest req{QUrl(base + QStringLiteral("/api/health"))};
        applyGatewayAuth(req);
        req.setTransferTimeout(5000);
        QElapsedTimer trip;
        trip.start();
        QNetworkReply *reply = m_healthNam->get(req);
        connect(reply, &QNetworkReply::finished, this, [this, reply, token, markDownOnFail, trip] {
            reply->deleteLater();
            const bool ok = umpReplyReachedGateway(reply);
            if (ok || markDownOnFail)
                UmediaDirect::instance()->reportGatewayStatus(ok, !ok && markDownOnFail);
            emit gatewayHealthChecked(token, ok, int(trip.elapsed()));
        });
    }

    Q_INVOKABLE void markGatewayDown() {
        UmediaDirect::instance()->reportGatewayStatus(false, true);
    }

    // Where the credits begin, asked WHILE the episode plays (PlayerScreen's creditsInfo). The stream
    // reply carries the answer when the gateway already has one; this is the poll for the rest — the
    // analysis of a freshly opened CDN episode finishes well under a minute into playback. Emits
    // creditsReady(token, {status, credits?}). Status "none" when there is no gateway to ask (direct
    // mode) or the gateway predates /api/credits, so the player stops polling and keeps its fixed
    // 15-second rule for the card.
    Q_INVOKABLE void requestCredits(const QString &id, int season, int episode, const QString &token) {
        const QString base = gatewayBase();
        if (umpDirectActive() || base.isEmpty()) {
            emit creditsReady(token, QVariantMap{{QStringLiteral("status"), QStringLiteral("none")}});
            return;
        }
        QUrl url(base + QStringLiteral("/api/credits"));
        QString q = QStringLiteral("id=%1&s=%2&e=%3")
                        .arg(QString::fromUtf8(QUrl::toPercentEncoding(id)),
                             QString::number(season), QString::number(episode));
        const QString prof = QSettings().value(QStringLiteral("profileName"), QString()).toString();
        if (!prof.isEmpty())
            q += QStringLiteral("&profile=%1").arg(QString::fromUtf8(QUrl::toPercentEncoding(prof)));
        url.setQuery(q, QUrl::StrictMode);
        if (!m_nam) m_nam = new QNetworkAccessManager(this);
        QNetworkRequest sreq(url); applyGatewayAuth(sreq);
        QNetworkReply *reply = m_nam->get(sreq);
        QTimer::singleShot(10000, reply, [reply] { if (reply->isRunning()) reply->abort(); });
        connect(reply, &QNetworkReply::finished, this, [this, reply, token] {
            reply->deleteLater();
            QVariantMap out;
            if (reply->error() == QNetworkReply::NoError) {
                const QJsonObject o = QJsonDocument::fromJson(reply->readAll()).object();
                out.insert(QStringLiteral("status"), o.value(QStringLiteral("status")).toString());
                if (o.value(QStringLiteral("credits")).isObject())
                    out.insert(QStringLiteral("credits"), o.value(QStringLiteral("credits")).toObject().toVariantMap());
                // The same reply carries the opening (Intro.h) under its own keys.
                out.insert(QStringLiteral("introStatus"), o.value(QStringLiteral("introStatus")).toString());
                if (o.value(QStringLiteral("intro")).isObject())
                    out.insert(QStringLiteral("intro"), o.value(QStringLiteral("intro")).toObject().toVariantMap());
            } else if (reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt() == 404) {
                out.insert(QStringLiteral("status"), QStringLiteral("none"));   // an older gateway: nothing will come
            }
            emit creditsReady(token, out);
        });
    }

signals:
    void resolvedReady(const QString &token, const QVariantMap &result);
    void creditsReady(const QString &token, const QVariantMap &result);
    void gatewayHealthChecked(const QString &token, bool reachable, int elapsedMs);

public:
    // External audio track (dub) for a dub id; "" means the video's own audio. Kept for the demo
    // scenario-3 path (Umedia uses embedded tracks selected via VlcVideoItem.setAudioTrack instead).
    Q_INVOKABLE QString audioUrl(const QString &dubId) const {
        if (dubId == QLatin1String("umedia"))   return QString();
        if (dubId == QLatin1String("lostfilm")) return QStringLiteral("https://www.soundhelix.com/examples/mp3/SoundHelix-Song-1.mp3");
        if (dubId == QLatin1String("kubik"))    return QStringLiteral("https://www.soundhelix.com/examples/mp3/SoundHelix-Song-2.mp3");
        return QString();
    }

private:
    QNetworkAccessManager *m_nam = nullptr;   // reused by the async calls
    QNetworkAccessManager *m_healthNam = nullptr;
    QHash<QString,QVariantMap> m_tvPlans;
    QSet<QString> m_directFailovers;

    static QString checkedTvListing(const QVariantMap &plan, int s, int e) {
        if (s <= 0 || e <= 0 || plan.value("s").toInt() != s || plan.value("e").toInt() != e) return {};
        return QString::fromStdString(ump::umedia::seriesListingRef(plan.value("ref").toString().toStdString()));
    }
    static QVariantMap withTvPlan(QVariantMap result, const QVariantMap &plan) {
        result.insert("tvSeries", plan);
        result.insert("playbackResolver", "tv");
        if (result.value("browserVerification").toBool()) {
            result.insert("httpStatus",403);
            result.insert("allowInAppCheck",true);
            result.insert("watchLocalCopy",true);
        }
        if (!result.value("videoUrl").toString().isEmpty())
            for (const auto *key : {"intro","credits"})
                if (plan.contains(key)) result.insert(key,plan.value(key));
        return result;
    }

    // The one place that builds a /api/streams URL, shared by the blocking and async paths so they
    // can never drift apart. Empty URL = no gateway configured.
    QUrl streamUrl(const QString &id, int season, int episode, const QString &src,
                   const QString &altLink, const QString &altTitle, const QString &ytRefresh = QString(), bool allowTv = true) const {
        const QString base = gatewayBase();
        if (base.isEmpty())
            return {};
        QUrl url(base + QStringLiteral("/api/streams"));
        const QString enc = QString::fromUtf8(QUrl::toPercentEncoding(id));
        // Single-pass arg(a,b,c): a full-URL ref id percent-encodes to contain "%2F"/"%3A", and a
        // CHAINED .arg(season).arg(episode) would mistake that "%2"/"%3" for placeholders 2/3 and
        // corrupt the id — so the gateway can't resolve it ("umedia не вернул ссылку"). One pass is safe.
        QString q = QStringLiteral("id=%1&s=%2&e=%3")
                        .arg(enc, QString::number(season), QString::number(episode));
        if (!src.isEmpty())
            q += QStringLiteral("&src=%1").arg(QString::fromUtf8(QUrl::toPercentEncoding(src)));
        // Who is watching. The gateway's per-profile age cap can only be applied to a request that
        // says which profile it is for — /api/catalog has always sent this (Catalog.cpp), playback
        // never did, so a kids profile was filtered in the shelves and unfiltered at play time.
        {
            const QString prof = QSettings().value(QStringLiteral("profileName"), QString()).toString();
            if (!prof.isEmpty())
                q += QStringLiteral("&profile=%1").arg(QString::fromUtf8(QUrl::toPercentEncoding(prof)));
        }
        if (!altLink.isEmpty()) {
            q += QStringLiteral("&alt=%1").arg(QString::fromUtf8(QUrl::toPercentEncoding(altLink)));
            if (!altTitle.isEmpty())
                q += QStringLiteral("&altTitle=%1").arg(QString::fromUtf8(QUrl::toPercentEncoding(altTitle)));
        }
        // Which engine will play the answer. The gateway's crutches exist for libVLC's weaknesses
        // (the H.264 copy of a CDN .avi, the B-frame hint that routes XviD to software decoding);
        // an ExoPlayer client needs neither, and the gateway can only skip them if it is told.
        q += QStringLiteral("&player=%1").arg(QString::fromUtf8(QUrl::toPercentEncoding(playerEngine())));
        if (allowTv && umpTvSeriesPlayback() && !umpSetting(QStringLiteral("kidsMode"),false).toBool()
                && season > 0 && episode > 0 && altLink.isEmpty()
                && (src.isEmpty() || src == QStringLiteral("umedia")))
            q += QStringLiteral("&resolver=tv");
        // This player plays a separate sound track along with a picture-only file (ExoPlayer merges it,
        // libVLC adds it as a slave): a YouTube clip then comes in 1080p, not as the one 360p file with
        // sound an older client gets (docs/24 «Клип»). Every other answer ignores it.
        q += QStringLiteral("&av=1");
        // A first open and an explicit retry have different cache intent even when close together.
        if (id.startsWith(QStringLiteral("ytv_")) && !ytRefresh.isEmpty())
            q += QStringLiteral("&ytrefresh=") + ytRefresh;
        // …and which pictures its hardware decodes (VideoCaps.h): a YouTube video then comes in VP9/AV1 up
        // to 2160p when the TV takes it, H.264 1080p otherwise (docs/25 «4K»). Every other answer ignores it.
        q += QStringLiteral("&vcaps=") + umpVideoCaps();
        url.setQuery(q, QUrl::StrictMode);
        return url;
    }

public:
    // "http://<ip>:8770", or "" without a gateway / in direct mode — for QML that reads the gateway itself
    // (the screensaver's HDD library, Screensaver.qml). The same rule as every C++ caller, UMP_SERVER_IP included.
    Q_INVOKABLE QString gateway() const { return umpDirectActive() ? QString() : gatewayBase(); }

    // The engine this client will open the answer with — EngineChoice::effective(), the very rule the
    // player's own choice (VlcVideoItem::chooseEngine) runs, so the gateway is never told one engine
    // while the other plays (including "vlc" from an APK that has no ExoPlayer in it).
    static QString playerEngine() { return EngineChoice::effective(); }

private:

    // …and the one place that reads the answer, success or failure. See the notes on resolve() for
    // why the error branch carries the gateway's own diagnosis instead of just an empty URL.
    static QVariantMap parseStreamReply(QNetworkReply *reply) {
        QVariantMap out;
        if (reply->isFinished() && reply->error() == QNetworkReply::NoError) {
            const QJsonObject o = QJsonDocument::fromJson(reply->readAll()).object();
            if (o.value("tvSeries").isObject()) {
                out.insert("tvSeries", o.value("tvSeries").toObject().toVariantMap());
                return out;
            }
            out.insert("videoUrl", umpPlaybackUrl(o.value("videoUrl").toString()));
            // A YouTube clip's sound, apart from its picture-only videoUrl (asked with &av=1); "" otherwise.
            out.insert("audioUrl", umpPlaybackUrl(o.value("audioUrl").toString()));
            out.insert("previewUrl",umpPlaybackUrl(o.value("previewUrl").toString()));
            if (o.value("fileInfo").isObject()) out.insert("fileInfo",o.value("fileInfo").toObject().toVariantMap());
            out.insert("container", o.value("container").toString());
            out.insert("source", o.value("source").toString());
            if (!o.value("directRef").toString().isEmpty())
                out.insert("directRef", o.value("directRef").toString());
            const QJsonObject h = o.value("headers").toObject();
            out.insert("userAgent", h.value("User-Agent").toString());
            out.insert("referer", h.value("Referer").toString());
            out.insert("audio", o.value("audio").toArray().toVariantList());
            out.insert("subtitles", o.value("subtitles").toArray().toVariantList());
            // The gateway's probe of a legacy .avi ({fourcc,width,height,fps,bframes,packed}); the
            // player picks its decoder by it. Absent for anything else / older gateways.
            out.insert("video", o.value("video").toObject().toVariantMap());
            // Where the credits begin, when the gateway already knows ({startMs, durationMs, fromEndMs}
            // for this file, or {fromEndMs, estimated:true} from the show's other episodes). Absent
            // otherwise — the player then polls requestCredits() while the episode plays.
            if (o.value("credits").isObject())
                out.insert("credits", o.value("credits").toObject().toVariantMap());
            // The opening ({intro:{startMs,endMs,siblings}, leader:{endMs}, recap:{startMs,endMs},
            // exact}) when the gateway has compared this episode with its siblings; absent otherwise.
            if (o.value("intro").isObject())
                out.insert("intro", o.value("intro").toObject().toVariantMap());
        } else {
            const int httpStatus = reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt();
            const QJsonObject o = QJsonDocument::fromJson(reply->readAll()).object();
            out.insert("httpStatus", httpStatus);
            // httpStatus 0 = the request never completed AT ALL (gateway restarting, network blip,
            // timeout) — there is no server verdict to trust, so it must read as TRANSIENT.
            out.insert("retryable", o.value("retryable").toBool(httpStatus == 503 || httpStatus == 0));
            out.insert("errorMessage", o.value("error").toString());
            if (o.value("code").toString() == QStringLiteral("umedia_browser_verification")) {
                out.insert("browserVerification", true);
                out.insert("watchLocalCopy", o.value("watchLocalCopy").toBool());
                out.insert("allowInAppCheck", o.value("allowInAppCheck").toBool());
            }
        }
        return out;
    }

    // "http://<ip>:8770" when the gateway is enabled, else "".
    QString gatewayBase() const { return umpGatewayBase(); }
};
