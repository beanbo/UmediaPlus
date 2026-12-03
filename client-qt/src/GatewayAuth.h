#pragma once
// Attaches the optional gateway access token (I-wave #5) to an outgoing request. When UMP_TOKEN env or
// the persisted "gatewayToken" setting is set, every client→gateway call carries X-UMP-Token so a
// token-protected gateway accepts it; a no-op (no header) when no token is configured, so the default
// open-LAN setup is unchanged. Included by all four client→gateway call sites.
#include <QNetworkRequest>
#include <QNetworkReply>
#include <QSettings>
#include <QByteArray>
#include <QCoreApplication>
#include <QDateTime>
#include <QString>
#include <QThread>
#include <QUrl>
#include <QUrlQuery>
#include <QVariant>
#include "config.h"   // UMP_DEFAULT_SERVER_IP / UMP_DEFAULT_USE_GATEWAY (for umpGatewayBase)

// One setting, read through ONE QSettings for the whole process rather than a new object per call. These
// helpers run on every gateway request and once a second (UmediaDirect's tick), and building a QSettings is
// not free: it works out the paths of its fallback files and checks each of them on disk — on Android the
// store is an ini file on flash (perf audit P10). The shared object is never staler than a fresh one: QSettings
// objects for the same location in one process share one parsed copy, so whatever Settings, KidsMode or
// ProgressStore writes reads back here at once, synced or not (Qt's documented guarantee; the desktop's
// registry is read live anyway). One QSettings object is not thread-safe, though: the shared one is the GUI
// thread's — every caller today — and any other thread gets a private one, as before. Built on the first call,
// long after main() named the application and applied UMP_SETTINGS_DIR, which pick the file.
inline QVariant umpSetting(QAnyStringView key, const QVariant &defaultValue = QVariant())
{
    const QCoreApplication *app = QCoreApplication::instance();
    if (!app || QThread::currentThread() != app->thread())
        return QSettings().value(key, defaultValue);
    static QSettings shared;
    return shared.value(key, defaultValue);
}

inline bool umpTvSeriesPlayback()
{
#if defined(Q_OS_ANDROID)
    return true;
#elif defined(UMP_BUILD_UI_CHECKS)
    return qEnvironmentVariableIntValue("UMP_TEST_TV_RESOLVER") == 1;
#else
    return false;
#endif
}

inline void applyGatewayAuth(QNetworkRequest &req)
{
    QByteArray tok = qgetenv("UMP_TOKEN");
    if (tok.isEmpty())
        tok = umpSetting(QStringLiteral("gatewayToken")).toString().toUtf8();
    if (!tok.isEmpty())
        req.setRawHeader("X-UMP-Token", tok);
    // Who is watching, on EVERY call: the gateway shuts a kids profile out of everything but its list
    // (server/KidsList.h), and most routes never took a ?profile= of their own. Percent-encoded — an
    // HTTP header is ASCII and the names are Russian.
    const QString prof = umpSetting(QStringLiteral("profileName")).toString();
    if (!prof.isEmpty())
        req.setRawHeader("X-UMP-Profile", QUrl::toPercentEncoding(prof));
}

// ---- Gateway circuit breaker (shared by every BLOCKING client→gateway call) --------------------
// Those calls run nested QEventLoops on the GUI thread. With an unreachable gateway (PC off,
// firewall closed) each one burns its full timeout: seconds of frozen UI per screen change — and on
// Android the player's resolve wait exceeds the ~5 s input-dispatch ANR limit, which the system
// reports as a crash. After one observed failure the breaker opens for 30 s: blocking calls fail
// instantly (their callers already handle empty results), then the next call re-probes.
inline qint64 &umpGatewayRetryAtMs()
{
    static qint64 t = 0;
    return t;
}
inline int &umpGatewayFailStreak()
{
    static int n = 0;
    return n;
}
inline bool umpGatewayDown() { return QDateTime::currentMSecsSinceEpoch() < umpGatewayRetryAtMs(); }
// `ok` must mean "the gateway answered", not "the answer was 2xx" — a legitimate 404 (unknown
// season, absent download) is proof the gateway is alive. Three consecutive no-answers are needed
// to open the breaker, so one blip can't blind the app for half a minute.
inline void umpGatewayReport(bool ok)
{
    if (ok) {
        umpGatewayFailStreak() = 0;
        umpGatewayRetryAtMs() = 0;
        return;
    }
    if (++umpGatewayFailStreak() >= 3)
        umpGatewayRetryAtMs() = QDateTime::currentMSecsSinceEpoch() + 15000;
}
// True when the reply came back from the gateway at all (any HTTP status), false only for
// timeouts/refused connections.
inline bool umpReplyReachedGateway(QNetworkReply *reply)
{
    if (!reply || !reply->isFinished())
        return false;
    return reply->error() == QNetworkReply::NoError
           || reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt() > 0;
}
// Open the breaker outright, without waiting for the three-strike streak. The streak rule exists so
// one stray blip cannot blind the app for 15 s, which is right for INCIDENTAL background calls — but
// the direct-mode contract is "the gateway did not answer a deliberate probe within 5 s", and that
// is already a whole verdict on its own, not a blip.
inline void umpGatewayMarkDown(int forMs = 15000)
{
    umpGatewayFailStreak() = 3;
    umpGatewayRetryAtMs() = QDateTime::currentMSecsSinceEpoch() + forMs;
}

// A household gateway normally uses port 8770. An explicit host:port is also
// accepted so an isolated server can exercise the ordinary client.
inline QString umpGatewayOrigin(const QString &address)
{
    if (address.isEmpty()) return {};
    QUrl url(QStringLiteral("http://") + address);
    if (!url.isValid() || url.host().isEmpty()) return {};
    if (url.port() < 0) url.setPort(8770);
    return url.toString(QUrl::RemovePath | QUrl::RemoveQuery | QUrl::RemoveFragment);
}

inline QString umpGatewayBase()
{
    const bool use = (qgetenv("UMP_GATEWAY") == "1")
                     || umpSetting(QStringLiteral("useGateway"), UMP_DEFAULT_USE_GATEWAY != 0).toBool();
    if (!use)
        return {};
    QString ip = qEnvironmentVariable("UMP_SERVER_IP");
    if (ip.isEmpty())
        ip = umpSetting(QStringLiteral("serverIp"), UMP_DEFAULT_SERVER_IP).toString();
    if (ip.isEmpty())
        return {};
    return umpGatewayOrigin(ip);
}

// Native players cannot attach a custom HTTP header to all range requests. This credential opens only media files.
inline QString umpPlaybackUrl(const QString &source)
{
    const QString base = umpGatewayBase();
    if (base.isEmpty() || !source.startsWith(base + "/")) return source;
    const auto ticket = umpSetting("mediaToken").toString();
    if (ticket.isEmpty()) return source;
    QUrl url(source);
    const QString path = url.path();
    if (!(path.startsWith("/conv/") || path.startsWith("/dl/") || path.startsWith("/cache/") ||
          path.startsWith("/local/") || path.startsWith("/music/"))) return source;
    QUrlQuery query(url); query.removeAllQueryItems("media_token"); query.addQueryItem("media_token",ticket);
    url.setQuery(query); return url.toString(QUrl::FullyEncoded);
}

// ---- Direct mode --------------------------------------------------------------------------------
// True when the client should bypass the gateway and talk to umedia.click itself. "auto" (default)
// follows the breaker; "on"/"off" pin the behaviour so a flaky network can't flap mid-evening.
// Read straight from QSettings rather than through the Settings singleton, exactly like the token
// above, so the non-Qml call sites (Streams.h, Catalog.cpp) need no extra dependency.
inline bool umpDirectActive()
{
    const QString m = umpSetting(QStringLiteral("directMode"), QStringLiteral("auto")).toString();
    if (m == QLatin1String("on"))
        return true;
    if (m == QLatin1String("off"))
        return false;
    return umpGatewayBase().isEmpty() || umpGatewayDown();
}

// Cap for a blocking call's wait: Android's ANR watchdog fires past ~5 s of undispatched input, so
// on TV no nested loop may wait longer; desktop keeps the generous budgets.
inline int umpBlockingTimeoutMs(int desktopMs)
{
#ifdef Q_OS_ANDROID
    return desktopMs > 4000 ? 4000 : desktopMs;
#else
    return desktopMs;
#endif
}

// Budget for the ONE blocking wait the viewer explicitly asked for: resolving the stream when the
// player opens (Streams::resolve, gateway leg and direct-mode leg alike).
//
// The 4 s cap above was too short for it. The gateway's /api/streams may walk the live umedia tree
// (a multi-season show needs a second season-node fetch) and look up the prepared copy first; the TV
// log shows the cut landing mid-answer — `resolve-done 3874ms ok=false src=?`, `4595ms ok=false`, and
// in direct mode `4923ms` — i.e. the episode failed to open although the answer was a second away
// (whats-missing #12). So this one call gets 10 s on Android.
//
// Why that does not bring the freezes back: the wait is a nested QEventLoop, which keeps dispatching
// input, timers and network replies while it waits — the Qt scene keeps rendering (threaded render
// loop) and the loading overlay stays live. What the 4 s cap guarded against was the ANR watchdog,
// whose trigger is input the app does not dispatch for ~5 s; a spinning nested loop dispatches it.
// The costs are (a) re-entrancy — a Back press during the wait is handled right away, as it already
// was within the 4 s — and (b) on a gateway that swallows packets (PC off, firewall DROP) the
// «недоступно / повторить» overlay appears after up to 10 s instead of 4 s. (b) is bounded: the
// breaker opens on that failure, direct mode takes over and the gateway leg is skipped from then on;
// a refused connection (PC on, gateway down) fails in milliseconds either way. The clean end state is
// the asynchronous twin, Streams::resolveAsync, which waits without any nested loop at all.
inline int umpPlaybackTimeoutMs(int desktopMs)
{
#ifdef Q_OS_ANDROID
    return desktopMs > 10000 ? 10000 : desktopMs;
#else
    return desktopMs;
#endif
}
