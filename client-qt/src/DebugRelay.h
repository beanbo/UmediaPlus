#pragma once
// TV debug telemetry (the user's "дебаг-версия"): every Qt log line and explicit stage mark is
// mirrored into a ring buffer and POSTed to the gateway's /api/debug/log every 2 s, so crashes and
// stalls on the TV are diagnosable from the PC without adb. A small stage file survives process
// death: marks are appended + flushed as they happen, and the NEXT launch reports every line written
// after the previous launch's last "clean-exit" — i.e. exactly where a crashed run died. A POSIX
// signal handler appends "CRASH sig=N" for native faults (then re-raises so the system tombstone
// still happens), and a 250 ms heartbeat on the GUI thread logs any stall > ~1 s — the fingerprint
// behind "пульт не отвечает" / Android ANR kills. Enabled when the build sets UMP_DEBUG_TOOLS
// (config.h) or env UMP_DEBUG_RELAY=1; with both off everything here is dormant.
#include <QObject>
#include <QString>
#include <QStringList>
#include <QMutex>
#include <QMutexLocker>
#include <QTimer>
#include <QElapsedTimer>
#include <QDateTime>
#include <QFile>
#include <QDir>
#include <QUrl>
#include <QRegularExpression>
#include <QStandardPaths>
#include <QSettings>
#include <QSysInfo>
#include <QCoreApplication>
#include <QGuiApplication>
#include <QNetworkAccessManager>
#include <QNetworkRequest>
#include <QNetworkReply>
#include <QJsonDocument>
#include <QJsonObject>
#include <QJsonArray>
#include <QtQml/qqmlregistration.h>
#include <QQuickWindow>
#include <QQuickItem>
#include <QPointer>
#include <chrono>
#include <QWindow>
#include <memory>
#include <utility>
#include "GatewayAuth.h"
#include "StallSampler.h"
#include "config.h"
#ifndef Q_OS_WIN
#include <csignal>
#include <unistd.h>
#include <fcntl.h>
#endif
#ifdef Q_OS_ANDROID
#include <android/log.h>
#include <dirent.h>
#include <atomic>
#include <QMap>
#include <QThreadPool>
#include <QJniObject>
#include <QJniEnvironment>
#endif

namespace UmpDebug {

inline qint64 actionClock() {
    return std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now().time_since_epoch()).count();
}

struct State {
    QMutex mutex;
    QStringList ring;            // pending lines to ship to the gateway
    quint64 dropped = 0;
    QString lastStage;
    int stalls = 0;
    // Video vitals, written by VlcVideoItem, read by the on-screen HUD (plain ints, single writer).
    int decFps = 0;
    int renFps = 0;
    int copyMs = 0;              // per-frame plane copy (CPU)
    int upMs = 0;                // per-frame texture upload (GPU submit)
    int winFps = 0;              // QQuickWindow::frameSwapped rate — the whole scene's real fps
    int paintFps = 0;            // updatePaintNode call rate for the video item
    int fd = -1;                 // stage-file fd; POSIX write() is async-signal-safe
    bool enabled = false;
    // UMP_DEBUG_LOGCAT=1 (env or ump_launch.env): every note() also goes to logcat (tag "UmpTele").
    // The ring only reaches a gateway, and an emulator run must never be pointed at the live one —
    // without this the telemetry lines ("engine:", "decoder:", "plane fps", "ENG …") of a harness
    // run were simply lost. Qt's own log lines are not mirrored (they reach logcat already).
    bool logcat = false;
    QtMessageHandler prev = nullptr;
};
inline State &state() { static State s; return s; }

inline void rawStageWrite(const char *bytes, int n)
{
#ifndef Q_OS_WIN
    if (state().fd >= 0) { const auto r = ::write(state().fd, bytes, size_t(n)); (void)r; }
#else
    Q_UNUSED(bytes); Q_UNUSED(n);
#endif
}

inline QString publicLine(const QString &line)
{
    if (!line.contains(QStringLiteral("://"))) return line;
    static const QRegularExpression url(QStringLiteral("(?:https?|rtsp|rtmp|ftp)://[^\\s\\x22\\x27<>]+"),
                                        QRegularExpression::CaseInsensitiveOption);
    QString out;
    qsizetype start = 0;
    auto matches = url.globalMatch(line);
    while (matches.hasNext()) {
        const auto match = matches.next();
        out += QStringView(line).sliced(start, match.capturedStart() - start);
        const auto host = QUrl(match.captured()).host();
        out += host.isEmpty() ? QStringLiteral("[stream]") : host;
        start = match.capturedEnd();
    }
    return start ? out + QStringView(line).sliced(start).toString() : line;
}

// `mirror` = also to logcat when UMP_DEBUG_LOGCAT is on; false for Qt's own messages (see State).
inline void noteImpl(const QString &input, bool mirror)
{
    State &s = state();
    if (!s.enabled) return;
    const QString line = publicLine(input);
#ifdef Q_OS_ANDROID
    if (mirror && s.logcat)
        __android_log_write(ANDROID_LOG_INFO, "UmpTele", line.toUtf8().constData());
#else
    Q_UNUSED(mirror);
#endif
    const QString stamped = QDateTime::currentDateTime().toString(QStringLiteral("HH:mm:ss.zzz ")) + line;
    QMutexLocker lk(&s.mutex);
    if (s.ring.size() == 500) { s.ring.removeFirst(); ++s.dropped; }
    s.ring.append(stamped);
}

inline void restoreBatch(QStringList batch, quint64 dropped)
{
    auto &s = state();
    QMutexLocker lock(&s.mutex);
    batch.append(s.ring);
    s.dropped += dropped;
    if (batch.size() > 500) {
        s.dropped += batch.size() - 500;
        batch = batch.last(500);
    }
    s.ring.swap(batch);
}

inline void note(const QString &line) { noteImpl(line, true); }

inline void mark(const QString &input)
{
    State &s = state();
    if (!s.enabled) return;
    const QString stage = publicLine(input);
    { QMutexLocker lk(&s.mutex); s.lastStage = stage; }
    note(QStringLiteral("STAGE ") + stage);
    const QByteArray b = stage.toUtf8() + '\n';
    rawStageWrite(b.constData(), int(b.size()));
}

#ifndef Q_OS_WIN
inline void crashHandler(int sig)
{
    // Async-signal-safe by hand: no malloc, no Qt. Append the fault marker, then let the default
    // handler produce the normal system tombstone.
    char buf[32];
    int n = 0;
    for (const char *p = "CRASH sig="; *p; ++p) buf[n++] = *p;
    if (sig >= 10) buf[n++] = char('0' + (sig / 10) % 10);
    buf[n++] = char('0' + sig % 10);
    buf[n++] = '\n';
    rawStageWrite(buf, n);
    ::signal(sig, SIG_DFL);
    ::raise(sig);
}
#endif

inline void messageHandler(QtMsgType type, const QMessageLogContext &ctx, const QString &msg)
{
    static const char lv[] = {'D', 'W', 'C', 'F', 'I'};
    const int i = int(type) >= 0 && int(type) < 5 ? int(type) : 0;
    noteImpl(QString(QChar::fromLatin1(lv[i])) + QStringLiteral(" ") + msg, false);
    // Every TV start since ≥01.11 logs this ~10 s in, from some non-GUI thread, and nothing says
    // which code: log that thread's own stack once (03.11.2026, StallSampler).
    if (type == QtWarningMsg && msg.startsWith(QLatin1String("QObject: Cannot create children")))
        StallSampler::captureCurrentThread(QStringLiteral("QObject: Cannot create children"));
    if (state().prev) state().prev(type, ctx, publicLine(msg));
}

// Call right after QGuiApplication + app-name setup (AppDataLocation needs them): decides enablement,
// installs the log tee + crash handlers, and reports where the PREVIOUS run died (if it did).
// When this process started (as wall-clock ms): fixed by install(), which main() calls right after
// creating the application object — close enough to the start for «first-ui-frame».
inline qint64 processStartMs()
{
    static const qint64 t = QDateTime::currentMSecsSinceEpoch();
    return t;
}

inline void install()
{
    processStartMs();
    State &s = state();
    s.enabled = (UMP_DEBUG_TOOLS_DEFAULT != 0) || qgetenv("UMP_DEBUG_RELAY") == "1";
    if (!s.enabled) return;
    s.logcat = qgetenv("UMP_DEBUG_LOGCAT") == "1";
    const QString dir = QStandardPaths::writableLocation(QStandardPaths::AppDataLocation);
    QDir().mkpath(dir);
    const QString path = dir + QStringLiteral("/ump_stage.txt");
    QString prevTail;
    {
        QFile f(path);
        if (f.open(QIODevice::ReadOnly)) {
            const QStringList lines = QString::fromUtf8(f.readAll()).split(QLatin1Char('\n'), Qt::SkipEmptyParts);
            if (!lines.isEmpty() && lines.last() != QStringLiteral("clean-exit"))
                prevTail = lines.mid(qMax(0, int(lines.size()) - 6)).join(QStringLiteral(" | "));
        }
    }
#ifndef Q_OS_WIN
    s.fd = ::open(QFile::encodeName(path).constData(), O_CREAT | O_WRONLY | O_TRUNC | O_APPEND, 0644);
    for (int sig : {SIGSEGV, SIGABRT, SIGBUS, SIGILL, SIGFPE})
        ::signal(sig, crashHandler);
#endif
    s.prev = qInstallMessageHandler(messageHandler);
    if (!prevTail.isEmpty())
        note(QStringLiteral("!!! PREVIOUS RUN DIED — its last stages: ") + prevTail);
    mark(QStringLiteral("app-start ") + QSysInfo::prettyProductName()
         + QStringLiteral(" abi=") + QSysInfo::buildCpuArchitecture());
    StallSampler::install();   // here: main() calls install() on the GUI thread, the one it watches
}

} // namespace UmpDebug

// QML face of the relay: ships the ring to the gateway, runs the stall heartbeat, and feeds the
// on-screen debug HUD (Main.qml). Instantiated lazily by QML; dormant when debug tools are off.
class DebugRelay : public QObject
{
    Q_OBJECT
    QML_ELEMENT
    QML_SINGLETON
    Q_PROPERTY(bool enabled READ enabled CONSTANT)
    Q_PROPERTY(QString lastStage READ lastStage NOTIFY tick)
    Q_PROPERTY(int stallCount READ stallCount NOTIFY tick)
    Q_PROPERTY(bool gatewayDown READ gatewayDown NOTIFY tick)
    Q_PROPERTY(QString videoVitals READ videoVitals NOTIFY tick)
public:
    explicit DebugRelay(QObject *parent = nullptr) : QObject(parent)
    {
        if (!enabled()) return;
        m_ship.setInterval(2000);
        connect(&m_ship, &QTimer::timeout, this, &DebugRelay::ship);
        m_ship.start();
        // GUI-thread stall detector: a 100 ms heartbeat arriving late means the main thread was blocked
        // that long — logged with the stage it happened after. 100 ms with a 400 ms threshold since
        // 03.11.2026 (perf audit P0): the old 1 s beat with a 1.8 s threshold never saw a block under
        // ~0.8 s, while a remote already feels 150–200 ms. The beat itself emits nothing; the HUD's
        // tick() stays at once a second (at 4 Hz it re-evaluated the HUD bindings for nothing).
        // "UI STALL N ms" = the gap between two beats, so the block itself was N-100…N ms.
        m_beat.setTimerType(Qt::PreciseTimer);
        m_beat.setInterval(100);
        m_last.start();
        m_hud.start();
        connect(&m_beat, &QTimer::timeout, this, [this] {
            const qint64 el = m_last.restart();
            // Only time spent in the FOREGROUND counts. Backgrounded, or with the TV's screen off, the
            // process is throttled or frozen and the first beat after it measured the whole absence:
            // 90 "stalls" over a minute in tv_debug.log, the longest 73 651 592 ms (20 h), and "UI
            // STALL 35308588 ms" right next to "app foregrounded - resumed" (whats-missing #14). The
            // state is asked at the beat itself too: after a resume this timer can fire before the
            // state-change event that would have reset the clock has been delivered.
            const bool active = !qobject_cast<QGuiApplication *>(QCoreApplication::instance())
                                || QGuiApplication::applicationState() == Qt::ApplicationActive;
            // The threshold is UMP_STALL_MS when set (discovery runs on the emulator), else 400.
            const bool stall = el > StallSampler::stallThresholdMs() && active && !m_wasAway;
            if (stall) {
                UmpDebug::state().stalls++;
                UmpDebug::note(QStringLiteral("UI STALL %1 ms (after stage: %2)").arg(el).arg(lastStage()));
            }
            // The sampler's watcher thread times the GUI thread by this beat, and logs the stacks it
            // took during a stall only when the beat that ends it says it was one (03.11.2026).
            StallSampler::beat(stall ? el : 0, active);
            m_wasAway = !active;
            if (m_hud.elapsed() >= 1000) {
                m_hud.restart();
                emit tick();
            }
        });
        m_beat.start();
        // Leaving or coming back re-bases the stall clock, so an absence is never measured as a stall.
        if (auto *gapp = qobject_cast<QGuiApplication *>(QCoreApplication::instance()))
            connect(gapp, &QGuiApplication::applicationStateChanged, this, [this](Qt::ApplicationState st) {
                m_last.restart();
                StallSampler::beat(0, st == Qt::ApplicationActive);   // the sampler re-bases and pauses too
                if (st != Qt::ApplicationActive)
                    m_wasAway = true;
            });
        // «first-ui-frame N ms»: the first frame the window actually showed, from process start (the
        // window may not exist yet when QML first touches this singleton, so it is looked for).
        watchFirstFrame();
        if (qApp)
            connect(qApp, &QCoreApplication::aboutToQuit, this, [] { UmpDebug::mark(QStringLiteral("clean-exit")); });
#ifdef Q_OS_ANDROID
        // Memory, once a minute (UmpMem.java): with it a leak is a rising line and not a guess (03.11.2026:
        // the log had no memory numbers at all). The first sample a minute in, every tenth a full one.
        m_up.start();
        m_mem.setInterval(60 * 1000);
        connect(&m_mem, &QTimer::timeout, this, &DebugRelay::sampleMemory);
        m_mem.start();
        // How the previous processes ended: a kill by the system leaves no CRASH mark in the stage file.
        QTimer::singleShot(8000, this, [] {
            QThreadPool::globalInstance()->start([] {
                const QJniObject ctx = QNativeInterface::QAndroidApplication::context();
                const QString s = QJniObject::callStaticObjectMethod(
                    "org/umediaplus/UmpMem", "exitReasons", "(Landroid/content/Context;)Ljava/lang/String;",
                    ctx.object()).toString();
                QJniEnvironment().checkAndClearExceptions();
                for (const QString &l : s.split(QLatin1Char('\n'), Qt::SkipEmptyParts))
                    UmpDebug::note(l);
            });
        });
#endif
    }

    bool enabled() const { return UmpDebug::state().enabled; }
    QString lastStage() const { QMutexLocker lk(&UmpDebug::state().mutex); return UmpDebug::state().lastStage; }
    int stallCount() const { return UmpDebug::state().stalls; }
    bool gatewayDown() const { return umpGatewayDown(); }
    QString videoVitals() const
    {
        const UmpDebug::State &s = UmpDebug::state();
        if (!s.decFps && !s.renFps)
            return QString();
        return QStringLiteral("dec %1 / ren %2 / win %3 / paint %4 fps  copy %5ms up %6ms")
            .arg(s.decFps).arg(s.renFps).arg(s.winFps).arg(s.paintFps).arg(s.copyMs).arg(s.upMs);
    }

    Q_INVOKABLE qint64 clockMs() const { return UmpDebug::actionClock(); }
    Q_INVOKABLE void backToFocus(QQuickItem *home, qint64 started) {
        if (!enabled() || !home || started <= 0) return;
        auto *probe = new QTimer(this);
        probe->setInterval(16);
        connect(probe,&QTimer::timeout,this,[probe,home=QPointer<QQuickItem>(home),started] {
            if (!home || UmpDebug::actionClock()-started > 8000 || !home->isVisible()) { probe->deleteLater(); return; }
            auto *window=home->window();
            if (!window || !home->hasActiveFocus()) return;
            QList<QQuickItem *> todo{home};
            while (!todo.isEmpty()) {
                auto *item=todo.takeLast();
                if (!item->isVisible() || item->opacity()<=0) continue;
                if ((item->property("focused").toBool() || item->property("foc").toBool()) &&
                    item->mapRectToScene(item->boundingRect()).intersects(QRectF(0,0,window->width(),window->height()))) {
                    probe->stop();
                    connect(window,&QQuickWindow::frameSwapped,probe,[probe,started] {
                        UmpDebug::mark(QStringLiteral("back-focus %1 ms").arg(UmpDebug::actionClock()-started));
                        probe->deleteLater();
                    },Qt::SingleShotConnection);
                    window->requestUpdate();
                    return;
                }
                todo.append(item->childItems());
            }
        });
        probe->start();
    }
    Q_INVOKABLE void mark(const QString &s) { UmpDebug::mark(s); }
    Q_INVOKABLE void log(const QString &s) { UmpDebug::note(s); }

signals:
    void tick();

private:
#ifdef Q_OS_ANDROID
    // «MEM up 125 min rss 412 (peak 530) vsz 1830 thr 96 fd 210 · pss 380 java 41/256 native 120 · sys avail 910 of
    // 2900 low 0 (at 216) [· java … gfx … total …]», sizes in MB. /proc here, the Android numbers from UmpMem on a
    // pool thread (Debug.getPss and the full summary read the process's maps: never on the GUI thread).
    void sampleMemory()
    {
        static std::atomic<bool> busy{false};   // one sample in flight (the pool thread clears it)
        if (busy.exchange(true)) return;
        const bool full = (m_memN++ % 10) == 0;
        const qint64 upMin = m_up.elapsed() / 60000;
        QThreadPool::globalInstance()->start([full, upMin] {
            QString proc;
            QFile f(QStringLiteral("/proc/self/status"));
            if (f.open(QIODevice::ReadOnly)) {
                QMap<QString, qint64> v;
                for (const QByteArray &line : f.readAll().split('\n')) {
                    const int c = line.indexOf(':');
                    if (c > 0) v.insert(QString::fromLatin1(line.left(c)), line.mid(c + 1).trimmed().split(' ').value(0).toLongLong());
                }
                proc = QStringLiteral("rss %1 (peak %2) vsz %3 thr %4")
                           .arg(v.value(QStringLiteral("VmRSS")) / 1024).arg(v.value(QStringLiteral("VmHWM")) / 1024)
                           .arg(v.value(QStringLiteral("VmSize")) / 1024).arg(v.value(QStringLiteral("Threads")));
            }
            int fds = 0;
            if (DIR *d = ::opendir("/proc/self/fd")) {
                while (const dirent *e = ::readdir(d))
                    if (e->d_name[0] != '.') ++fds;
                ::closedir(d);
            }
            const QJniObject ctx = QNativeInterface::QAndroidApplication::context();
            const QString android = QJniObject::callStaticObjectMethod(
                "org/umediaplus/UmpMem", "sample", "(Landroid/content/Context;Z)Ljava/lang/String;",
                ctx.object(), jboolean(full)).toString();
            QJniEnvironment().checkAndClearExceptions();
            UmpDebug::note(QStringLiteral("MEM up %1 min %2 fd %3 · %4").arg(upMin).arg(proc).arg(fds).arg(android));
            busy = false;
        });
    }

    // onTrimMemory / onLowMemory events UmpActivity queued since the last batch.
    static void drainTrim()
    {
        const QString s = QJniObject::callStaticObjectMethod("org/umediaplus/UmpMem", "drain",
                                                             "()Ljava/lang/String;").toString();
        QJniEnvironment().checkAndClearExceptions();
        for (const QString &l : s.split(QLatin1Char('\n'), Qt::SkipEmptyParts))
            UmpDebug::note(l);
    }
#endif

    void ship()
    {
#ifdef Q_OS_ANDROID
        drainTrim();
#endif
        if (m_shipping || umpGatewayDown()) return;
        QSettings st;
        const bool use = (qgetenv("UMP_GATEWAY") == "1") || st.value("useGateway", UMP_DEFAULT_USE_GATEWAY != 0).toBool();
        QString ip = qEnvironmentVariable("UMP_SERVER_IP");
        if (ip.isEmpty()) ip = st.value("serverIp", UMP_DEFAULT_SERVER_IP).toString();
        if (!use || ip.isEmpty()) return;
        auto &state = UmpDebug::state();
        QStringList batch;
        quint64 dropped;
        {
            QMutexLocker lock(&state.mutex);
            if (state.ring.isEmpty()) return;
            batch.swap(state.ring);
            dropped = std::exchange(state.dropped, 0);
        }
        m_shipping = true;
        QNetworkRequest req(QUrl(umpGatewayOrigin(ip) + QStringLiteral("/api/debug/log")));
        req.setHeader(QNetworkRequest::ContentTypeHeader, "application/json");
        applyGatewayAuth(req);
        req.setTransferTimeout(8000);
        QJsonArray lines = QJsonArray::fromStringList(batch);
        if (dropped) lines.prepend(QStringLiteral("Dropped %1 older telemetry lines").arg(dropped));
        const QJsonObject body{{QStringLiteral("device"), QSysInfo::machineHostName()}, {QStringLiteral("lines"), lines}};
        QNetworkReply *r = m_nam.post(req, QJsonDocument(body).toJson(QJsonDocument::Compact));
        connect(r, &QNetworkReply::finished, this, [this, r, batch = std::move(batch), dropped]() mutable {
            r->deleteLater();
            m_shipping = false;
            if (r->error() == QNetworkReply::NoError) return;
            UmpDebug::restoreBatch(std::move(batch), dropped);
        });
    }

    bool m_shipping = false;
    QTimer m_ship, m_beat;
    QElapsedTimer m_last, m_hud;

    void watchFirstFrame()
    {
        auto *find = new QTimer(this);
        find->setInterval(100);
        connect(find, &QTimer::timeout, this, [this, find, tries = 0]() mutable {
            for (QWindow *w : QGuiApplication::topLevelWindows())
                if (auto *qw = qobject_cast<QQuickWindow *>(w)) {
                    find->stop();
                    find->deleteLater();
                    auto conn = std::make_shared<QMetaObject::Connection>();
                    *conn = connect(qw, &QQuickWindow::frameSwapped, this, [conn] {
                        QObject::disconnect(*conn);
                        // frameSwapped comes from the render thread: the mark is thread-safe (mutex + fd).
                        UmpDebug::mark(QStringLiteral("first-ui-frame %1 ms after start")
                                           .arg(QDateTime::currentMSecsSinceEpoch() - UmpDebug::processStartMs()));
                        StallSampler::setRenderThread();   // …which the stall sampler wants to know (03.11.2026)
                    }, Qt::DirectConnection);
                    return;
                }
            if (++tries > 600) { find->stop(); find->deleteLater(); }   // a minute with no window: give up
        });
        find->start();
    }
    bool m_wasAway = false;   // the previous beat saw the app not active: this beat's gap is not a stall
#ifdef Q_OS_ANDROID
    QTimer m_mem;
    QElapsedTimer m_up;
    int m_memN = 0;
#endif
    QNetworkAccessManager m_nam;
};
