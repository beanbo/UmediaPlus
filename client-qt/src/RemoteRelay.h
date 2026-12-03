#pragma once
#include "ClientIdentity.h"
// I1 — drains the gateway's phone-remote command queue into the running client. Feature #29 shipped the
// server side (POST /api/remote + GET /api/remote/poll + the /remote HTML pad) but nothing ever polled
// it, so phone commands piled up unexecuted. This QML singleton polls /api/remote/poll on a timer while a
// gateway is configured and emits command(action, arg) for each NEW command; Main.qml routes those to the
// live player. No-ops (timer simply doesn't fire requests) when the gateway is off.
#include <QObject>
#include <QString>
#include <QVariant>
#include <QVariantMap>
#include <QTimer>
#include <QSettings>
#include <QNetworkAccessManager>
#include <QNetworkReply>
#include <QJsonDocument>
#include <QJsonObject>
#include <QJsonArray>
#include <QUrl>
#include <QUrlQuery>
#include <QtQml/qqmlregistration.h>
#include "GatewayAuth.h"
#include "config.h"   // UMP_DEFAULT_SERVER_IP / UMP_DEFAULT_USE_GATEWAY

class RemoteRelay : public QObject
{
    Q_OBJECT
    QML_ELEMENT
    QML_SINGLETON
    Q_PROPERTY(bool running READ running NOTIFY runningChanged)
public:
    explicit RemoteRelay(QObject *parent = nullptr) : QObject(parent) {
        m_timer.setInterval(700);   // responsive enough for a remote, light on a LAN gateway
        QObject::connect(&m_timer, &QTimer::timeout, this, &RemoteRelay::poll);
    }

    // Long-poll (perf audit 03.11.2026, P7): the gateway holds a poll up to this long and answers the
    // moment a command is queued, so a command reaches the TV in a round trip instead of after up to
    // 0.7 s, and the TV asks ~30× less often. A gateway that long-polls says so ("wait" in the answer);
    // with an older one the timer above keeps polling every 0.7 s as before.
    static constexpr int kLongPollS = 20;

    bool running() const { return m_timer.isActive(); }

    // Start/stop polling. Idempotent. Main.qml starts it once at launch; it self-skips when no gateway.
    Q_INVOKABLE void start() {
        if (m_timer.isActive()) return;
        m_primed = false; m_since = 0; m_inFlight = false;
        m_longPoll = false; applyInterval();
        m_timer.start();
        emit runningChanged();
    }
    Q_INVOKABLE void stop() {
        if (!m_timer.isActive()) return;
        m_timer.stop();
        if (m_pollReply) m_pollReply->abort();   // a held long-poll would otherwise answer into a stopped relay
        emit runningChanged();
    }

    // Трой's pictures (Haiku::askArt, APK 75): the request goes into the same queue the PC's tools/troy_show
    // polls — POST /api/remote {action, arg}. Fire-and-forget; no-op when no gateway is configured.
    Q_INVOKABLE void enqueue(const QString &action, const QVariantMap &arg) {
        const QString base = gatewayBase();
        if (base.isEmpty()) return;
        QNetworkRequest req(QUrl(base + QStringLiteral("/api/remote")));
        req.setHeader(QNetworkRequest::ContentTypeHeader, "application/json");
        applyGatewayAuth(req);
        const QJsonObject body{{QStringLiteral("action"), action}, {QStringLiteral("arg"), QJsonObject::fromVariantMap(arg)}};
        QNetworkReply *r = m_nam.post(req, QJsonDocument(body).toJson(QJsonDocument::Compact));
        QObject::connect(r, &QNetworkReply::finished, r, &QNetworkReply::deleteLater);
    }
    // While the PC draws them its shapes come every 0.35 s: polled every 0.25 s then, or the drawing jerks at the
    // 0.7 s steps.
    // (With a long-polling gateway the shapes arrive as they are queued; this only matters for an older one.)
    Q_INVOKABLE void setFast(bool fast) { m_fast = fast; applyInterval(); }

    // #10: push the player's now-playing state to the gateway so the phone pad can show title + a live
    // progress bar + the play/pause glyph. Fire-and-forget; no-op when no gateway is configured.
    Q_INVOKABLE void beforeTransport(qint64 position) {
        if (m_dispatchingTransport) m_beforePosition = position;
    }
    Q_INVOKABLE void pushState(const QVariantMap &state) {
        const QString base = gatewayBase();
        if (base.isEmpty()) return;
        QNetworkRequest req(QUrl(base + QStringLiteral("/api/remote/state")));
        req.setHeader(QNetworkRequest::ContentTypeHeader, "application/json");
        applyGatewayAuth(req);
        UmpClient::identify(req);
        req.setRawHeader("X-UMP-Session-History","1");
        auto report = QJsonObject::fromVariantMap(state);
        if (m_observedSeq) req.setRawHeader("X-UMP-Observed-Seq", QByteArray::number(m_observedSeq));
        if (m_observedSeq && m_beforePosition >= 0)
            req.setRawHeader("X-UMP-Before-Position", QByteArray::number(m_beforePosition));
        QNetworkReply *r = m_nam.post(req, QJsonDocument(report).toJson(QJsonDocument::Compact));
        QObject::connect(r, &QNetworkReply::finished, r, &QNetworkReply::deleteLater);
    }

    // Voice music (Main.qml `music` action) — the native replacement for the removed WebView search.
    // One-shot GET /api/ytmusic/search; on reply emits musicResolved(result) with the pick for Main.qml
    // to open in the native player and to answer HA's troy_music with. `arg`: { req, query, kind } where
    // kind is "playlist" for the playlist command, else "". An empty query asks the gateway for the
    // YouTube Music home feed (the likes/«моя музыка» command — anonymous InnerTube has no signed-in
    // library). result keys: req, ok, ref, title, poster, kind, error. Async; no-op (ok:false) with no
    // gateway. Does not touch the circuit breaker — it's a user-initiated one-shot, not a background poll.
    Q_INVOKABLE void searchMusic(const QVariantMap &arg) {
        const QString req   = arg.value(QStringLiteral("req")).toString();
        const QString query = arg.value(QStringLiteral("query")).toString().trimmed();
        const QString kind  = arg.value(QStringLiteral("kind")).toString();
        auto fail = [this, req](const QString &err) {
            QVariantMap r; r.insert(QStringLiteral("req"), req); r.insert(QStringLiteral("ok"), false);
            r.insert(QStringLiteral("error"), err); emit musicResolved(r);
        };
        const QString base = gatewayBase();
        if (base.isEmpty()) { fail(QStringLiteral("Шлюз не настроен")); return; }
        QUrl url(base + QStringLiteral("/api/ytmusic/search"));
        QUrlQuery qq;
        if (!query.isEmpty()) qq.addQueryItem(QStringLiteral("q"), query);
        if (!kind.isEmpty())  qq.addQueryItem(QStringLiteral("kind"), kind);
        url.setQuery(qq);
        QNetworkRequest nreq(url);
        applyGatewayAuth(nreq);
        QNetworkReply *reply = m_nam.get(nreq);
        QObject::connect(reply, &QNetworkReply::finished, this, [this, reply, req, kind, fail] {
            reply->deleteLater();
            if (reply->error() != QNetworkReply::NoError) {
                fail(QStringLiteral("YouTube Music не ответил")); return;
            }
            const QJsonArray items = QJsonDocument::fromJson(reply->readAll()).object()
                                         .value(QStringLiteral("items")).toArray();
            // play/likes want a playable song; playlist wants a browsable album/playlist. Prefer the
            // matching kind, but fall back to the first hit so a query that only yielded a playlist
            // still plays something.
            QJsonObject pick;
            for (const QJsonValue &v : items) {
                const QJsonObject o = v.toObject();
                const QString k = o.value(QStringLiteral("kind")).toString();
                const bool want = (kind == QStringLiteral("playlist"))
                                      ? (k == QStringLiteral("playlist") || k == QStringLiteral("album"))
                                      : (k == QStringLiteral("song"));
                if (want) { pick = o; break; }
            }
            if (pick.isEmpty() && !items.isEmpty()) pick = items.first().toObject();
            const QString ref = pick.value(QStringLiteral("ref")).toString();
            if (ref.isEmpty()) { fail(QStringLiteral("Ничего не нашлось")); return; }
            QString title = pick.value(QStringLiteral("title")).toString();
            const QString artist = pick.value(QStringLiteral("artist")).toString();
            if (!artist.isEmpty() && !title.isEmpty()) title = artist + QStringLiteral(" — ") + title;
            QVariantMap r;
            r.insert(QStringLiteral("req"), req);
            r.insert(QStringLiteral("ok"), true);
            r.insert(QStringLiteral("ref"), ref);
            r.insert(QStringLiteral("title"), title);
            r.insert(QStringLiteral("poster"), pick.value(QStringLiteral("poster")).toString());
            r.insert(QStringLiteral("kind"), pick.value(QStringLiteral("kind")).toString());
            emit musicResolved(r);
        });
    }

    // «Трой, включи клип AC/DC» (Main.qml `music` cmd "clip", docs/24 «Клип»): one GET /api/ytmusic/clip —
    // the gateway already orders official clips first, so the pick is the first item. On reply emits
    // clipResolved(result) with req, ok, ref ("ytv_<videoId>"), title ("artist — song"), poster, error,
    // for Main.qml to open in the VIDEO player. Async; ok:false with no gateway or an old one (404).
    Q_INVOKABLE void searchClip(const QVariantMap &arg) {
        const QString req   = arg.value(QStringLiteral("req")).toString();
        const QString query = arg.value(QStringLiteral("query")).toString().trimmed();
        auto fail = [this, req](const QString &err) {
            QVariantMap r; r.insert(QStringLiteral("req"), req); r.insert(QStringLiteral("ok"), false);
            r.insert(QStringLiteral("error"), err); emit clipResolved(r);
        };
        const QString base = gatewayBase();
        if (base.isEmpty()) { fail(QStringLiteral("Шлюз не настроен")); return; }
        if (query.isEmpty()) { fail(QStringLiteral("Не понял, какой клип включить")); return; }
        QUrl url(base + QStringLiteral("/api/ytmusic/clip"));
        QUrlQuery qq;
        qq.addQueryItem(QStringLiteral("q"), query);
        url.setQuery(qq);
        QNetworkRequest nreq(url);
        applyGatewayAuth(nreq);
        QNetworkReply *reply = m_nam.get(nreq);
        QObject::connect(reply, &QNetworkReply::finished, this, [this, reply, req, fail] {
            reply->deleteLater();
            if (reply->error() != QNetworkReply::NoError) { fail(QStringLiteral("YouTube не ответил")); return; }
            const QJsonArray items = QJsonDocument::fromJson(reply->readAll()).object()
                                         .value(QStringLiteral("items")).toArray();
            const QJsonObject pick = items.isEmpty() ? QJsonObject() : items.first().toObject();
            const QString ref = pick.value(QStringLiteral("ref")).toString();
            if (ref.isEmpty()) { fail(QStringLiteral("Клип не нашёлся")); return; }
            QString title = pick.value(QStringLiteral("title")).toString();
            const QString artist = pick.value(QStringLiteral("artist")).toString();
            if (!artist.isEmpty() && !title.isEmpty()) title = artist + QStringLiteral(" — ") + title;
            QVariantMap r;
            r.insert(QStringLiteral("req"), req);
            r.insert(QStringLiteral("ok"), true);
            r.insert(QStringLiteral("ref"), ref);
            r.insert(QStringLiteral("title"), title);
            r.insert(QStringLiteral("poster"), pick.value(QStringLiteral("poster")).toString());
            emit clipResolved(r);
        });
    }

    // Clips as a radio (PlayerScreen, the owner 19.10.2026): the clip after `v` ("ytv_<id>") that is not in
    // `seen` (the chain so far) — GET /api/ytmusic/clip/next; warm: the gateway resolves it right away.
    // Emits clipNextResolved({v, ok, ref, title, artist, poster, error}); v ties the answer to its clip.
    Q_INVOKABLE void nextClip(const QVariantMap &arg) {
        const QString v = arg.value(QStringLiteral("v")).toString();
        auto fail = [this, v](const QString &err) {
            QVariantMap r; r.insert(QStringLiteral("v"), v); r.insert(QStringLiteral("ok"), false);
            r.insert(QStringLiteral("error"), err); emit clipNextResolved(r);
        };
        const QString base = gatewayBase();
        if (base.isEmpty() || v.isEmpty()) { fail(QStringLiteral("Шлюз не настроен")); return; }
        QUrl url(base + QStringLiteral("/api/ytmusic/clip/next"));
        QUrlQuery qq;
        qq.addQueryItem(QStringLiteral("v"), v);
        qq.addQueryItem(QStringLiteral("seen"), arg.value(QStringLiteral("seen")).toStringList().join(QLatin1Char(',')));
        if (arg.value(QStringLiteral("warm")).toBool()) qq.addQueryItem(QStringLiteral("warm"), QStringLiteral("1"));
        url.setQuery(qq);
        QNetworkRequest nreq(url);
        applyGatewayAuth(nreq);
        QNetworkReply *reply = m_nam.get(nreq);
        QObject::connect(reply, &QNetworkReply::finished, this, [this, reply, v, fail] {
            reply->deleteLater();
            const QJsonObject o = QJsonDocument::fromJson(reply->readAll()).object();
            const QString ref = o.value(QStringLiteral("ref")).toString();
            if (reply->error() != QNetworkReply::NoError || ref.isEmpty()) { fail(QStringLiteral("Похожих клипов нет")); return; }
            QVariantMap r;
            r.insert(QStringLiteral("v"), v);
            r.insert(QStringLiteral("ok"), true);
            r.insert(QStringLiteral("ref"), ref);
            r.insert(QStringLiteral("title"), o.value(QStringLiteral("title")).toString());
            r.insert(QStringLiteral("artist"), o.value(QStringLiteral("artist")).toString());
            r.insert(QStringLiteral("poster"), o.value(QStringLiteral("poster")).toString());
            emit clipNextResolved(r);
        });
    }

    // «Трой, покажи видео, как котики спят» (Main.qml `music` cmd "video"): any YouTube video, not a music
    // clip — one GET /api/youtube/search, the first video of the page (a live stream only when nothing else
    // came). Emits videoResolved({req, ok, ref "ytv_<id>", title, channel, poster, error}).
    Q_INVOKABLE void searchVideo(const QVariantMap &arg) {
        const QString req   = arg.value(QStringLiteral("req")).toString();
        const QString query = arg.value(QStringLiteral("query")).toString().trimmed();
        auto fail = [this, req](const QString &err) {
            QVariantMap r; r.insert(QStringLiteral("req"), req); r.insert(QStringLiteral("ok"), false);
            r.insert(QStringLiteral("error"), err); emit videoResolved(r);
        };
        const QString base = gatewayBase();
        if (base.isEmpty()) { fail(QStringLiteral("Шлюз не настроен")); return; }
        if (query.isEmpty()) { fail(QStringLiteral("Не понял, какое видео показать")); return; }
        QUrl url(base + QStringLiteral("/api/youtube/search"));
        QUrlQuery qq;
        qq.addQueryItem(QStringLiteral("q"), query);
        url.setQuery(qq);
        QNetworkRequest nreq(url);
        applyGatewayAuth(nreq);
        QNetworkReply *reply = m_nam.get(nreq);
        QObject::connect(reply, &QNetworkReply::finished, this, [this, reply, req, fail] {
            reply->deleteLater();
            if (reply->error() != QNetworkReply::NoError) { fail(QStringLiteral("YouTube не ответил")); return; }
            const QJsonArray sections = QJsonDocument::fromJson(reply->readAll()).object()
                                            .value(QStringLiteral("sections")).toArray();
            QJsonObject pick, live;
            for (const QJsonValue &s : sections) {
                for (const QJsonValue &v : s.toObject().value(QStringLiteral("items")).toArray()) {
                    const QJsonObject o = v.toObject();
                    if (o.value(QStringLiteral("kind")).toString() != QStringLiteral("video")
                        || o.value(QStringLiteral("ref")).toString().isEmpty()) continue;
                    if (o.value(QStringLiteral("duration")).toDouble() > 0) { pick = o; break; }
                    if (live.isEmpty()) live = o;
                }
                if (!pick.isEmpty()) break;
            }
            if (pick.isEmpty()) pick = live;
            if (pick.isEmpty()) { fail(QStringLiteral("Видео не нашлось")); return; }
            QVariantMap r;
            r.insert(QStringLiteral("req"), req);
            r.insert(QStringLiteral("ok"), true);
            r.insert(QStringLiteral("ref"), pick.value(QStringLiteral("ref")).toString());
            r.insert(QStringLiteral("title"), pick.value(QStringLiteral("title")).toString());
            r.insert(QStringLiteral("channel"), pick.value(QStringLiteral("channel")).toString());
            r.insert(QStringLiteral("poster"), pick.value(QStringLiteral("poster")).toString());
            emit videoResolved(r);
        });
    }

signals:
    void command(const QString &action, const QVariant &arg);
    void musicResolved(const QVariantMap &result);
    void clipResolved(const QVariantMap &result);
    void videoResolved(const QVariantMap &result);
    void clipNextResolved(const QVariantMap &result);
    void runningChanged();

private:
    void applyInterval() { m_timer.setInterval(m_longPoll ? 5000 : (m_fast ? 250 : 700)); }

    void poll() {
        if (m_inFlight) return;                 // don't stack requests if the gateway is slow
        const QString base = gatewayBase();
        if (base.isEmpty()) return;             // no gateway configured -> nothing to poll
        m_inFlight = true;
        QUrl url(base + QStringLiteral("/api/remote/poll"));
        // The first poll only syncs the cursor (below): no point holding it.
        url.setQuery(m_primed ? QStringLiteral("since=%1&wait=%2").arg(m_since).arg(kLongPollS)
                              : QStringLiteral("since=%1").arg(m_since), QUrl::StrictMode);
        QNetworkRequest preq(url); applyGatewayAuth(preq); UmpClient::identify(preq);
        preq.setTransferTimeout((kLongPollS + 10) * 1000);   // a held poll is not a dead gateway
        QNetworkReply *reply = m_nam.get(preq);
        m_pollReply = reply;
        QObject::connect(reply, &QNetworkReply::finished, this, [this, reply] {
            m_inFlight = false;
            if (m_pollReply == reply) m_pollReply = nullptr;
            reply->deleteLater();
            if (reply->error() != QNetworkReply::NoError) {
                // Back to the plain timer until a gateway answers again (it may have restarted as an older build).
                if (m_longPoll) { m_longPoll = false; applyInterval(); }
                return;
            }
            const QJsonObject o = QJsonDocument::fromJson(reply->readAll()).object();
            const bool longPoll = o.contains(QStringLiteral("wait"));
            if (longPoll != m_longPoll) { m_longPoll = longPoll; applyInterval(); }
            // The next poll right away: the gateway holds it until there is something to say. The timer
            // stays on (every 5 s) as a net in case a chained poll is ever lost.
            if (m_longPoll && m_timer.isActive()) QTimer::singleShot(0, this, &RemoteRelay::poll);
            const long long seq = static_cast<long long>(o.value(QStringLiteral("seq")).toDouble());
            // First successful poll just syncs the cursor — don't replay the backlog that accumulated
            // before this client was listening.
            if (!m_primed) { m_since = seq; m_primed = true; return; }
            // The gateway's sequence went BACKWARDS: it restarted (the queue is in memory) and an older
            // build counted from 0 again. Our cursor is then above every seq it will hand out, and every
            // new command would be skipped until the counter caught up — 2026-10-17 the TV ignored all of
            // HA's commands for 2.5 h that way. Re-sync like a fresh start; whatever queued meanwhile is
            // stale. (The gateway now seeds its counter from the wall clock, so this is the fallback.)
            if (seq < m_since) { m_since = seq; return; }
            for (const QJsonValue &v : o.value(QStringLiteral("commands")).toArray()) {
                const QJsonObject c = v.toObject();
                const long long s = static_cast<long long>(c.value(QStringLiteral("seq")).toDouble());
                if (s <= m_since) continue;
                m_since = s;
                const QString action = c.value(QStringLiteral("action")).toString();
                m_dispatchingTransport = action == "playTitle" || action == "playpause" || action == "pause"
                                      || action == "resume" || action == "stop" || action == "seek";
                if (m_dispatchingTransport) {
                    m_observedSeq = s;
                    m_beforePosition = -1;
                }
                emit command(action, c.value(QStringLiteral("arg")).toVariant());
                m_dispatchingTransport = false;
            }
            if (seq > m_since) m_since = seq;
        });
    }

    // Same gateway base as Streams.h: "http://<ip>:8770" when the gateway is enabled, else "".
    // Read through GatewayAuth.h's one QSettings: a new QSettings per poll re-read the ini on Android.
    QString gatewayBase() const { return umpGatewayBase(); }

    QNetworkAccessManager m_nam;
    QTimer m_timer;
    long long m_since = 0;
    long long m_observedSeq = 0;
    qint64 m_beforePosition = -1;
    bool m_dispatchingTransport = false;
    bool m_primed = false;
    bool m_inFlight = false;
    bool m_longPoll = false;              // the gateway holds polls (answers carry "wait")
    bool m_fast = false;
    QNetworkReply *m_pollReply = nullptr;
};
