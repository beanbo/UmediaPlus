#include "GatewayAuth.h"
#ifdef UMP_BUILD_UI_CHECKS
#include "tests/release/ReleaseObserver.h"
#endif
#include <QGuiApplication>
#include <QInputDevice>
#include <QQmlApplicationEngine>
#include <QQmlComponent>
#include <QQmlContext>
#include <QQmlNetworkAccessManagerFactory>
#include <QNetworkAccessManager>
#include <QNetworkRequest>
#include <QNetworkReply>
#include <QNetworkDiskCache>
#include <QStandardPaths>
#include <QFontDatabase>
#include <QFont>
#include <QIcon>
#include <QByteArray>
#include <QSettings>
#include <QSurfaceFormat>
#include <QFile>
#include <QHash>
#include <QDir>
#include <QTimer>
#include <QQuickWindow>
#include <QQuickGraphicsConfiguration>
#include <QSslSocket>
#include <QOperatingSystemVersion>
#include <QSslCertificate>
#include <QSslConfiguration>
#include <QSaveFile>
#include <QFileInfo>
#include <QThreadPool>
#include <memory>
#ifdef Q_OS_ANDROID
#include <rhi/qrhi.h>   // QRhi::pipelineCacheData — UmpPipelineCache
#endif
#include <QQuickItem>
#include <QDateTime>
#include <thread>
#include <atomic>
#ifdef Q_OS_LINUX
#include <fcntl.h>
#include <time.h>
#include <unistd.h>   // sysconf(_SC_CLK_TCK), open/read, clock_gettime — umpProcessAgeMs
#include <pthread.h>   // pthread_getcpuclockid — UmpStartupMarks
#endif

#include "config.h"   // VLC_PLUGIN_DIR
#include "VideoEnhance.h"
#include "src/DebugRelay.h"
#include "src/Settings.h"   // Settings::hwDecodeEnabled() — the one hwDecode default
#include "src/Catalog.h"    // Catalog::preloadCache()
#ifdef Q_OS_ANDROID
#include <QTimer>
#include "src/VlcVideoItem.h"   // prewarmAndroidSurface() — see the call at the end of main()
#endif

// Root for the client's on-disk network cache. UMP_CACHE_DIR (launcher points it at the second disk)
// overrides; else the OS cache location. Shared by the QML image NAM below and the Tmdb JSON NAM.
QString umpClientCacheRoot() {
    QString d = qEnvironmentVariable("UMP_CACHE_DIR");
    if (d.isEmpty()) d = QStandardPaths::writableLocation(QStandardPaths::CacheLocation);
    return d;
}

// QML Image loads from image.tmdb.org fail on this Qt/Schannel build with "HTTP/2 protocol error"
// (plain HTTP/1.1 to the same URL returns 200) — so force every QML request onto HTTP/1.1. PLUS a
// persistent on-disk cache: every TMDB cover/still (and gateway-proxied poster) is stored once and
// thereafter served from disk — persists across restarts, works offline, and dodges image.tmdb.org's
// 403 rate-limiting on repeat views. (The Tmdb singleton's JSON QNAM gets its own cache separately.)
class Http1Nam : public QNetworkAccessManager {
public:
    explicit Http1Nam(QObject *parent = nullptr) : QNetworkAccessManager(parent) {
        auto *cache = new QNetworkDiskCache(this);
        // "net2", not "net": every client that ran with pipelining on (see createRequest) may hold
        // covers stored under ANOTHER title's URL, for up to their 30-day max-age. A fresh directory
        // is the only way to be rid of them on every device at once; the old one is deleted in the
        // background (umpDropStaleImageCache) so startup does not wait on a multi-GB delete.
        cache->setCacheDirectory(umpClientCacheRoot() + QStringLiteral("/net2"));
        // The cap. Desktop: 4 GB — plenty for all TMDB artwork, and the launcher puts the cache on the second disk
        // (UMP_CACHE_DIR). The TV: 512 MB (perf audit P10) — there it is the app's cache dir on the internal flash,
        // shared with everything else installed, and thousands of covers more only make each of
        // QNetworkDiskCache::expire()'s walks over the directory longer. A lower cap keeps what is cached: same
        // directory, same format; the next insert past the cap (on the image loader's thread — QML builds a NAM
        // per thread through the factory below) removes the oldest files until the rest fit in 90% of it.
#ifdef Q_OS_ANDROID
        cache->setMaximumCacheSize(512LL * 1024 * 1024);
#else
        cache->setMaximumCacheSize(4LL * 1024 * 1024 * 1024);
#endif
        setCache(cache);
    }
protected:
    QNetworkReply *createRequest(Operation op, const QNetworkRequest &req, QIODevice *outgoing) override {
        QNetworkRequest r(req);
        const auto gateway = umpGatewayBase();
        if (!gateway.isEmpty() && req.url().toString().startsWith(gateway + "/")) {
            applyGatewayAuth(r);
            r.setAttribute(QNetworkRequest::RedirectPolicyAttribute,QNetworkRequest::SameOriginRedirectPolicy);
        }
        r.setAttribute(QNetworkRequest::Http2AllowedAttribute, false);
        r.setAttribute(QNetworkRequest::Http2CleartextAllowedAttribute, false);
        // No HTTP/1.1 pipelining. Qt's image loader (QQuickPixmapReader) turns it ON for every image
        // and cancels a superseded load with close() — which the search grid does all the time while
        // typing (a rebound card drops its old cover), and Home when the catalog refreshes. Against
        // the gateway's /api/img that combination hands a reply ANOTHER cover's response, whole: a
        // stress test (scratch piperepro, 2026-09-24) got 43 wrong covers in 262 replies with
        // pipelining + aborts, 0 in 272 without it, 0 with pipelining and no aborts. The wrong image
        // then sat in the disk cache below for its 30-day max-age — «Братья по оружию» showing
        // «Планета Земля» in search. Six plain keep-alive connections per host are plenty on a LAN.
        r.setAttribute(QNetworkRequest::HttpPipeliningAllowedAttribute, false);
        if (op == GetOperation)   // once fetched, prefer the disk copy (immutable art → never revalidate)
            r.setAttribute(QNetworkRequest::CacheLoadControlAttribute, QNetworkRequest::PreferCache);
        return QNetworkAccessManager::createRequest(op, r, outgoing);
    }
};
// The pre-"net2" image cache (see Http1Nam) is untrustworthy — some of its entries are another
// title's cover. Deleted on a detached thread a few seconds after startup: it can be gigabytes of
// small files, and nothing reads it any more. Interrupted by an exit, the next launch finishes it.
static void umpDropStaleImageCache()
{
    const QString stale = umpClientCacheRoot() + QStringLiteral("/net");
    if (!QDir(stale).exists())
        return;
    QTimer::singleShot(8000, [stale] {
        std::thread([stale] { QDir(stale).removeRecursively(); }).detach();
    });
}

class Http1NamFactory : public QQmlNetworkAccessManagerFactory {
public:
    QNetworkAccessManager *create(QObject *parent) override { return new Http1Nam(parent); }
};

// The verification hooks below (UMP_SCREEN, UMP_TITLE, UMP_EPISODE, …) are environment variables,
// which works on the desktop and is unreachable on Android: an activity started by `am start`
// inherits nothing, and Qt 6 dropped the "extraenvvars" intent extra. That gap is why every
// TV-only playback bug had to be reproduced by scripting D-pad navigation on the emulator — which
// drifts the moment the catalog or the continue row reorders, and cost more time than the bugs did.
// So the same names are also read once from a "KEY=VALUE" file (one per line) next to the app data,
// pushed with `adb push` + `run-as … cp`. The environment still wins when both are set, and on a
// normal install the file simply does not exist.
// Applied into the process environment, so EVERY existing knob works from the file — not just the
// QML context properties below, but also the ones read deeper in (UMP_VLC_LOG, UMP_CACHE_DIR…).
// A real environment variable always wins; on a normal install the file simply does not exist.
static void umpApplyLaunchEnvFile()
{
    QFile f(QStandardPaths::writableLocation(QStandardPaths::AppDataLocation)
            + QStringLiteral("/ump_launch.env"));
    if (!f.open(QIODevice::ReadOnly | QIODevice::Text))
        return;
    const QList<QByteArray> lines = f.readAll().split('\n');
    for (const QByteArray &line : lines) {
        const int eq = line.indexOf('=');
        if (eq <= 0 || line.startsWith('#'))
            continue;
        const QByteArray key = line.left(eq).trimmed();
        if (!qEnvironmentVariableIsSet(key.constData()))
            qputenv(key.constData(), line.mid(eq + 1).trimmed());
    }
}

static QString umpLaunchHook(const char *name) { return qEnvironmentVariable(name); }

// How long this process had already been alive when the application object existed (03.11.2026, startup
// work): «first-ui-frame N ms after start» counts from QGuiApplication, and on the TV everything before it —
// the zygote fork, Qt's Java loader dlopen-ing every library listed for start-up (libvlc.so alone is 40 MB) —
// was invisible. /proc/self/stat's field 22 is the start in clock ticks since boot; −1 where there is no /proc.
static qint64 umpProcessAgeMs()
{
#ifdef Q_OS_LINUX
    // Plain read(): a /proc file reports size 0, and nothing here should depend on how a file class copes.
    const auto slurp = [](const char *path) {
        QByteArray out;
        const int fd = ::open(path, O_RDONLY);
        if (fd < 0)
            return out;
        char buf[1024];
        for (ssize_t n; (n = ::read(fd, buf, sizeof buf)) > 0;)
            out.append(buf, n);
        ::close(fd);
        return out;
    };
    const QByteArray s = slurp("/proc/self/stat");
    const int close = s.lastIndexOf(')');   // the command name may hold spaces; the fields follow it
    const QList<QByteArray> f = s.mid(close + 2).split(' ');
    if (close < 0 || f.size() < 20)
        return -1;
    const double startTicks = f.at(19).toDouble();   // field 22 = index 19 after «pid (comm)»
    // «Now» on the same clock: CLOCK_BOOTTIME (since boot, suspend included), as the kernel stamps the start.
    // Not /proc/uptime: an Android app may not read it (SELinux) — the first try of this came back empty.
    timespec ts{};
    if (clock_gettime(CLOCK_BOOTTIME, &ts) != 0)
        return -1;
    const double uptime = double(ts.tv_sec) + double(ts.tv_nsec) / 1e9;
    const long hz = sysconf(_SC_CLK_TCK);
    return hz > 0 && startTicks > 0 ? qint64((uptime - startTicks / double(hz)) * 1000.0) : -1;
#else
    return -1;
#endif
}

// CPU time this thread has used so far, in ms (−1 where unknown). The GUI thread's own work, without the time it
// spent waiting — for the window, the render thread, the disk: what a slower CPU (the TV's) multiplies (03.11.2026).
static qint64 umpThreadCpuMs()
{
#ifdef Q_OS_LINUX
    timespec ts{};
    if (clock_gettime(CLOCK_THREAD_CPUTIME_ID, &ts) == 0)
        return qint64(ts.tv_sec) * 1000 + ts.tv_nsec / 1000000;
#endif
    return -1;
}

// «first-key N ms after start»: the first key the window received — when the TV first answers the remote.
// Startup is not over at the first frame: until the GUI thread is free, a press waits in the queue. Logged
// once per process (a debug-tools build only, like every mark), then the filter removes itself.
class UmpFirstKey : public QObject {
public:
    explicit UmpFirstKey(qint64 forkMs) : m_forkMs(forkMs) {}
    bool eventFilter(QObject *o, QEvent *e) override {
        if (e->type() == QEvent::KeyPress && qobject_cast<QQuickWindow *>(o)) {
            const qint64 now = QDateTime::currentMSecsSinceEpoch();
            const QQuickItem *f = static_cast<QQuickWindow *>(o)->activeFocusItem();
            UmpDebug::mark(QStringLiteral("first-key %1 ms after start%2, focus %3, gui cpu %4 ms")
                               .arg(now - UmpDebug::processStartMs())
                               .arg(m_forkMs > 0 ? QStringLiteral(" (%1 ms since the fork)").arg(now - m_forkMs) : QString())
                               .arg(f ? QString::fromLatin1(f->metaObject()->className()) : QStringLiteral("none"))
                               .arg(umpThreadCpuMs()));
            qApp->removeEventFilter(this);
            deleteLater();
        }
        return false;
    }
private:
    qint64 m_forkMs;
};

#ifdef Q_OS_ANDROID
// Qt Quick's shader pipeline cache, kept by the app itself (03.11.2026, startup). Qt collects the compiled GL
// programs and writes them out only when the window's graphics context is destroyed — at a clean exit, which an
// Android TV app practically never has: it is killed. So every cold start compiled every shader of the first
// frames again (on the emulator «rendering=236 ms» of a 292 ms first frame, qt.scenegraph.time.renderer; the
// qtpipelinecache-* directory stayed empty). Here the cache is loaded from our own file when the scene graph
// starts, and written 10 s and 2 min after start (the first screens' shaders, then those of the pages opened
// next) — from the render thread, which owns the QRhi, with the file write itself on a pool thread. A cache from
// another driver or Qt version is rejected by QRhi itself. Logs «pipeline cache: …» once per load and save.
class UmpPipelineCache : public QObject {
public:
    explicit UmpPipelineCache(const QString &path) : m_path(path) {}
    bool eventFilter(QObject *o, QEvent *e) override {
        auto *w = qobject_cast<QQuickWindow *>(o);
        if (!w || m_window)
            return false;
        // The first event the window gets (PlatformSurface, Show) comes before its first expose, i.e. before the
        // render thread creates the QRhi, which is when the configuration is read.
        m_window = w;
        QQuickGraphicsConfiguration cfg = w->graphicsConfiguration();
        cfg.setPipelineCacheLoadFile(m_path);    // read at QRhi creation, if it exists
        cfg.setPipelineCacheSaveFile(m_path);    // also makes the QRhi keep what it compiles (and Qt saves at exit)
        w->setGraphicsConfiguration(cfg);
        const qint64 have = QFileInfo(m_path).size();
        UmpDebug::note(have > 0 ? QStringLiteral("pipeline cache: loading %1 KB").arg(have / 1024)
                                : QStringLiteral("pipeline cache: none yet"));
        connect(w, &QQuickWindow::afterFrameEnd, w, [this, w] {
            if (!m_saveNow.exchange(false) || !w->rhi())
                return;
            const QByteArray data = w->rhi()->pipelineCacheData();   // render thread: the QRhi's own
            if (data.size() == m_saved.load())
                return;
            m_saved = data.size();
            const QString path = m_path;
            QThreadPool::globalInstance()->start([path, data] {
                QSaveFile f(path);
                if (f.open(QIODevice::WriteOnly) && f.write(data) == data.size() && f.commit())
                    UmpDebug::note(QStringLiteral("pipeline cache: saved %1 KB").arg(data.size() / 1024));
            });
        }, Qt::DirectConnection);
        for (int ms : {10000, 120000})
            QTimer::singleShot(ms, w, [this, w] { m_saveNow = true; w->update(); });
        qApp->removeEventFilter(this);
        return false;
    }
private:
    QString m_path;
    QQuickWindow *m_window = nullptr;
    std::atomic<bool> m_saveNow{false};
    std::atomic<qint64> m_saved{-1};
};
#endif

// «home-frame N ms after start»: the first frame swapped after Home's first screen was built (HomeScreen calls it at
// «home-ready») — Home actually on the screen, the end of a cold start as the viewer sees it (03.11.2026).
class UmpStartupMarks : public QObject {
    Q_OBJECT
public:
    Q_INVOKABLE void markNextFrame(const QString &what) {
        if (!UmpDebug::state().enabled || m_done.contains(what))
            return;
        m_done << what;
        for (QWindow *tw : QGuiApplication::topLevelWindows())
            if (auto *w = qobject_cast<QQuickWindow *>(tw)) {
                auto conn = std::make_shared<QMetaObject::Connection>();
                *conn = connect(w, &QQuickWindow::frameSwapped, w, [conn, what] {
                    QObject::disconnect(*conn);   // render thread; disconnect is thread-safe
                    UmpDebug::mark(QStringLiteral("%1 %2 ms after start").arg(what)
                                       .arg(QDateTime::currentMSecsSinceEpoch() - UmpDebug::processStartMs()));
                }, Qt::DirectConnection);
                w->update();
                return;
            }
    }
    // «what: on screen N ms later, gui cpu M ms»: from now to the next frame swapped, and how much of that the GUI
    // thread spent working (the rest it waited — for the render thread, mostly). Home calls it when it is shown
    // again after the player or the video screensaver: the cost of coming back, as the TV's log can show it.
    Q_INVOKABLE void timeNextFrame(const QString &what) {
        if (!UmpDebug::state().enabled)
            return;
        for (QWindow *tw : QGuiApplication::topLevelWindows())
            if (auto *w = qobject_cast<QQuickWindow *>(tw)) {
                const qint64 t0 = QDateTime::currentMSecsSinceEpoch();
                const qint64 c0 = guiCpuMs();
                auto conn = std::make_shared<QMetaObject::Connection>();
                *conn = connect(w, &QQuickWindow::frameSwapped, w, [this, conn, what, t0, c0] {
                    QObject::disconnect(*conn);
                    const qint64 c1 = guiCpuMs();
                    UmpDebug::note(QStringLiteral("%1: on screen %2 ms later, gui cpu %3 ms").arg(what)
                                       .arg(QDateTime::currentMSecsSinceEpoch() - t0).arg(c0 >= 0 && c1 >= 0 ? c1 - c0 : -1));
                }, Qt::DirectConnection);
                w->update();
                return;
            }
    }
private:
    // The GUI thread's CPU clock, readable from the render thread too (frameSwapped comes from there).
    qint64 guiCpuMs() const {
#ifdef Q_OS_LINUX
        timespec ts{};
        if (m_hasClock && clock_gettime(m_clock, &ts) == 0)
            return qint64(ts.tv_sec) * 1000 + ts.tv_nsec / 1000000;
#endif
        return -1;
    }
#ifdef Q_OS_LINUX
    clockid_t m_clock{};
    bool m_hasClock = pthread_getcpuclockid(pthread_self(), &m_clock) == 0;   // constructed on the GUI thread
#endif
    QStringList m_done;
};

int main(int argc, char *argv[])
{
    qputenv("VLC_PLUGIN_PATH", QByteArray(VLC_PLUGIN_DIR));
#ifdef Q_OS_ANDROID
    // The forced single-threaded ("basic") loop shipped in the first TV build is a prime suspect for
    // the reported multi-second input lag (renders and input share one thread; a slow 4K frame delays
    // every key press). Default back to Qt's threaded loop; UMP_FORCE_BASIC=1 re-enables the fallback
    // if the resume-white-screen ever returns (its main cause — the tray zombie — is fixed anyway).
    if (qEnvironmentVariableIsEmpty("QSG_RENDER_LOOP") && qgetenv("UMP_FORCE_BASIC") == "1")
        qputenv("QSG_RENDER_LOOP", "basic");
#endif

    QGuiApplication app(argc, argv);

#ifdef Q_OS_ANDROID
    // Android 6's trust store predates the root used by Umedia's Let's Encrypt chain.
    if (QOperatingSystemVersion::current() < QOperatingSystemVersion::AndroidNougat_MR1) {
        auto tls = QSslConfiguration::defaultConfiguration();
        tls.addCaCertificates(QSslCertificate::fromPath(QStringLiteral(":/assets/isrg-root-x1.pem")));
        QSslConfiguration::setDefaultConfiguration(tls);
    }
#endif

    app.setApplicationName("UmediaPlus");
    app.setOrganizationName("UmediaPlus");
    // UMP_SETTINGS_DIR: a verification run keeps its QSettings in an INI file there instead of the
    // registry the real desktop client uses — a run that turns on kids mode or renames the profile must
    // not leave the owner's client that way. Before anything constructs a QSettings.
    if (const QString sd = qEnvironmentVariable("UMP_SETTINGS_DIR"); !sd.isEmpty()) {
        QSettings::setDefaultFormat(QSettings::IniFormat);
        QSettings::setPath(QSettings::IniFormat, QSettings::UserScope, sd);
    }
#ifdef Q_OS_ANDROID
    // Video-plane mode: the player puts video on the TV's own layer BELOW our window, so the Qt
    // surface must be able to show through. An alpha channel makes Qt create a translucent surface
    // (QAndroidPlatformWindow passes isOpaque=false), and WindowStaysOnTopHint raises it to a media
    // overlay above the video. Only when the user enabled hardware video — a translucent window is
    // not free, and the software path draws video itself. (On by default on Android now — the plane
    // is the production path and the only output of the Media3 engine; see Settings::hwDecode.)
    if (Settings::hwDecodeEnabled()) {
        QSurfaceFormat fmt = QSurfaceFormat::defaultFormat();
        fmt.setAlphaBufferSize(8);
        QSurfaceFormat::setDefaultFormat(fmt);
    }
    // The Android plugin registers no keyboard device, so Qt made the default one lazily on the first key —
    // in the Android thread that delivers keys (QWindowSystemInterface::handleKeyEvent), with qApp as the
    // parent: «QObject: Cannot create children for a parent that is in a different thread» and a device
    // object living in the wrong thread (the stall sampler named it, 04.11.2026). Made here, in this thread.
    (void)QInputDevice::primaryKeyboard();
#endif
    umpApplyLaunchEnvFile();   // before anything reads the environment (see the helper)
    UmpDebug::install();   // debug builds: log tee + crash breadcrumbs + prev-run-death report
    if (UmpDebug::state().enabled) {
        const qint64 age = umpProcessAgeMs();
        if (age >= 0)
            UmpDebug::mark(QStringLiteral("startup: the process was %1 ms old at app-start").arg(age));
#ifdef Q_OS_LINUX
        else
            UmpDebug::note(QStringLiteral("startup: the process age is unknown (/proc unreadable)"));
#endif
        app.installEventFilter(new UmpFirstKey(age >= 0 ? UmpDebug::processStartMs() - age : 0));
    }
    // The cached catalog is read and parsed on a worker thread while the QML engine starts (see Catalog.h).
    Catalog::preloadCache();
    app.setWindowIcon(QIcon(":/assets/appicon.png"));   // taskbar / window / Alt-Tab icon
    // Close-to-tray: Main.qml hides the window on close instead of quitting; keep the
    // app (and its tray icon) alive when the only window is hidden. "Выход" in the
    // tray menu calls Qt.quit() to exit for real. Android has no tray: a window-less
    // live process makes the NEXT activity launch attach to a dead Qt (white screen),
    // so there the default quit-on-close stays.
#ifndef Q_OS_ANDROID
    app.setQuitOnLastWindowClosed(false);
#endif

    // Manrope — the single brand typeface (BUILD_SPEC §3).
    // By its known family name, not applicationFontFamilies() (03.11.2026, startup): that call makes Qt read every
    // system font file there and then, on this thread (on Android: /system/fonts, ~180 families on the emulator) —
    // the first text laid out needs that list anyway, so it is now built on a pool thread while the QML engine
    // starts, and the GUI thread only waits for whatever of it is left when it lays out its first text.
    const int fid = QFontDatabase::addApplicationFont(":/assets/fonts/Manrope.ttf");
    if (fid != -1)
        app.setFont(QFont(QStringLiteral("Manrope")));
    QThreadPool::globalInstance()->start([] { QFontDatabase::families(); });
#if QT_CONFIG(ssl)
    // The TLS backend, loaded on a pool thread too (03.11.2026): the first https request (the screensaver's
    // photo of the day, a TMDB cover, YouTube) used to load the TLS plugin and initialize OpenSSL inside
    // QNetworkAccessManager::createRequest on the GUI thread — a 229 ms stall on the emulator
    // (QTlsBackend::availableBackendNames ← QSslConfiguration::defaultConfiguration ← createRequest).
    // The system CA certificates as well: on Android the backend reads them through Java's KeyStore, file by
    // file, at the first handshake — 187 ms of the GUI thread at the screensaver's first photo (emulator, the
    // stall sampler: FileInputStream ← PushbackInputStream). Asked for here, they are loaded and cached now.
    QThreadPool::globalInstance()->start([] {
        QSslSocket::supportsSsl();
        (void)QSslConfiguration::defaultConfiguration().caCertificates();
    });
#endif

    QQmlApplicationEngine engine;
    engine.setNetworkAccessManagerFactory(new Http1NamFactory);   // force HTTP/1.1 for QML image loads
    umpDropStaleImageCache();
    // If set, the root grabs itself to this PNG once (headless verification).
    engine.rootContext()->setContextProperty("testViewport", umpLaunchHook("UMP_TEST_VIEWPORT"));
    engine.rootContext()->setContextProperty("grabPath", umpLaunchHook("UMP_GRAB_PATH"));
    // Optional initial screen/title for verification (UMP_SCREEN, UMP_TITLE).
    engine.rootContext()->setContextProperty("initScreen", umpLaunchHook("UMP_SCREEN"));
    engine.rootContext()->setContextProperty("initTitle", umpLaunchHook("UMP_TITLE"));
    // Optional initial season for a series opened via UMP_SCREEN=title/UMP_TITLE=<id> (verification
    // hook: lets a screenshot script land directly on a specific season tab — e.g. one past the last
    // real one, to reach TitleScreen's confirmed-404 "Для этого сезона нет серий" empty state —
    // without scripting click navigation through the season tabs first).
    engine.rootContext()->setContextProperty("initSeason", umpLaunchHook("UMP_SEASON"));
    // Optional "<season>:<episode>" for UMP_SCREEN=player (verification hook): opens the player on a
    // real EPISODE instead of the whole title, which is the only state where the episode-specific
    // chrome — «След. серия», the end-of-episode card — exists at all.
    engine.rootContext()->setContextProperty("initEpisode", umpLaunchHook("UMP_EPISODE"));
    // Verification hook: open the player's extras ("Параметры воспроизведения") panel on launch (screenshots).
    engine.rootContext()->setContextProperty("initPlayerExtras", umpLaunchHook("UMP_PLAYER_EXTRAS"));
    // Verification hooks: open the on-screen keyboard / the player stats overlay on launch (screenshots).
    engine.rootContext()->setContextProperty("initSearchKb", umpLaunchHook("UMP_SEARCH_KB"));
    engine.rootContext()->setContextProperty("initPlayerStats", umpLaunchHook("UMP_PLAYER_STATS"));
    engine.rootContext()->setContextProperty("initSearch", umpLaunchHook("UMP_SEARCH"));
    // Verification hook: with UMP_SEARCH=1, type this query into the box on launch (exercises the
    // idle-timed live search + the results grid for a screenshot).
    engine.rootContext()->setContextProperty("initSearchQuery", umpLaunchHook("UMP_SEARCH_Q"));
    // Verification hooks for the search overlay's REAL paths (UMP_SEARCH=1 above opens it at startup,
    // which never exercised how a user gets there — the "keyboard is not open" bug lived exactly there):
    //   UMP_SEARCH_OPEN_MS=<ms>   start on Home and open search through the normal open path after <ms>;
    //   UMP_SEARCH_TYPE=<text>    then type it one character at a time through the on-screen keyboard
    //                             path (the ring moves to each key), every UMP_SEARCH_TYPE_MS ms
    //                             (default 1200 — about the TV remote's pace);
    //   UMP_SEARCH_TRACE=1        timing lines: the overlay's search-open / search-key, and the
    //                             Search singleton's search-local / search-live / search-reply.
    // Pair them with UMP_SEARCH_HISTORY_READONLY=1 (read by SearchHistory itself) so a scripted run
    // does not rewrite the user's «Недавнее».
    engine.rootContext()->setContextProperty("initSearchOpenMs", umpLaunchHook("UMP_SEARCH_OPEN_MS"));
    engine.rootContext()->setContextProperty("initSearchType", umpLaunchHook("UMP_SEARCH_TYPE"));
    {
        bool ok = false;
        const int typeMs = umpLaunchHook("UMP_SEARCH_TYPE_MS").toInt(&ok);
        engine.rootContext()->setContextProperty("initSearchTypeMs", ok && typeMs > 0 ? typeMs : 1200);
    }
    engine.rootContext()->setContextProperty("initSearchTrace", umpLaunchHook("UMP_SEARCH_TRACE"));
    engine.rootContext()->setContextProperty("initNudge", umpLaunchHook("UMP_NUDGE"));
    engine.rootContext()->setContextProperty("initSeekMs", umpLaunchHook("UMP_SEEK_MS"));
    engine.rootContext()->setContextProperty("grabDelay", umpLaunchHook("UMP_GRAB_DELAY"));
    // Optional initial Home focus row (UMP_HOME_ROW) — scrolls Home to that shelf for screenshots.
    engine.rootContext()->setContextProperty("initHomeRow", umpLaunchHook("UMP_HOME_ROW"));
    // Optional initial Home tab (UMP_HOME_SECTION=music|movies|series|my|apps) — opens Home on that tab.
    engine.rootContext()->setContextProperty("initHomeSection", umpLaunchHook("UMP_HOME_SECTION"));
    // Verification hook: UMP_HOME_HOLD=1 opens the long-OK menu on the card UMP_HOME_ROW put the ring on (HoldMenu).
    engine.rootContext()->setContextProperty("initHomeHold", umpLaunchHook("UMP_HOME_HOLD"));
    // Test hook: play a raw URL straight away, bypassing the gateway resolve, WITHOUT touching the
    // watch history (no progress saves, no now-playing push to the gateway — the entry is marked
    // noSave in Main.qml). Engine work needs exactly this: open one CDN file on the emulator or the TV
    // (via ump_launch.env) in either engine, and let playback run as long as the test wants, where
    // UMP_SCREEN=player would have to be killed within seconds to keep a real episode's position safe.
    //   UMP_PLAY_URL=<url>            the stream (http/https, as the CDN serves it)
    //   UMP_PLAY_UA=<user agent>      optional CDN headers (umedia gates on them; copy from /api/streams)
    //   UMP_PLAY_REF=<referer>
    //   UMP_PLAY_START_MS=<ms>        optional exact start position
    //   UMP_PLAY_HINTS=<json>         optional /api/streams "video" object, e.g.
    //                                 {"container":"avi","fourcc":"XVID","width":720,"height":400,"fps":23.976,"bframes":false}
    //   UMP_PLAY_SCRIPT=<steps>       optional scripted remote, "T:action;T:action…" with T in ms after
    //                                 the first known duration — e.g. "8000:seek+10000;12000:pause;
    //                                 15000:key=play;20000:delay=300;30000:rate=1.5;40000:back".
    //                                 Actions: see PlayerScreen.runScriptAction(); each one is logged
    //                                 as "STAGE SCRIPT …" so telemetry and screenshots line up.
    //   UMP_PLAY_REOPEN_MS=<ms>       after a scripted "back", open the same URL again that much later
    //   UMP_PLAY_SCRIPT2=<steps>      …and run this script there (the surface-reuse path)
    // Pair with UMP_ENGINE=exo|vlc (below) to pin the engine for the run.
    engine.rootContext()->setContextProperty("initPlayUrl", umpLaunchHook("UMP_PLAY_URL"));
    engine.rootContext()->setContextProperty("initPlayScript", umpLaunchHook("UMP_PLAY_SCRIPT"));
    engine.rootContext()->setContextProperty("initPlayScript2", umpLaunchHook("UMP_PLAY_SCRIPT2"));
    engine.rootContext()->setContextProperty("initPlayReopenMs", umpLaunchHook("UMP_PLAY_REOPEN_MS"));
    engine.rootContext()->setContextProperty("initPlayUa", umpLaunchHook("UMP_PLAY_UA"));
    engine.rootContext()->setContextProperty("initPlayRef", umpLaunchHook("UMP_PLAY_REF"));
    engine.rootContext()->setContextProperty("initPlayStartMs", umpLaunchHook("UMP_PLAY_START_MS"));
    engine.rootContext()->setContextProperty("initPlayHints", umpLaunchHook("UMP_PLAY_HINTS"));
    // UMP_ENGINE=exo|vlc|auto (env or ump_launch.env) overrides Settings.playerEngine for the whole
    // run; read by EngineChoice.h (the player's choice and the `&player=` Streams tells the gateway). Not a
    // context property: C++ reads it from the environment at every play().
    // NVIDIA RTX video-enhancement capability (Windows + libVLC4 + NVIDIA GPU).
    // QML greys out the Settings toggle when unsupported (e.g. Android TV).
    const VideoEnhance::Caps vcaps = VideoEnhance::detect();
    engine.rootContext()->setContextProperty("platformVsr", vcaps.supported);
    engine.rootContext()->setContextProperty("platformGpuName", vcaps.adapterName);
    // QML needs to know whether video lives on the TV's own layer: in that mode the player screen
    // must NOT paint an opaque background over it, and the window is translucent.
#ifdef Q_OS_ANDROID
    engine.rootContext()->setContextProperty("platformVideoPlane", Settings::hwDecodeEnabled());
#else
    engine.rootContext()->setContextProperty("platformVideoPlane", false);
#endif
#ifdef Q_OS_ANDROID
    app.installEventFilter(new UmpPipelineCache(QStandardPaths::writableLocation(QStandardPaths::CacheLocation)
                                                + QStringLiteral("/ump_pipeline_cache.bin")));
#endif
    UmpStartupMarks startupMarks;
    engine.rootContext()->setContextProperty("umpStartup", &startupMarks);
    const qint64 qmlStartMs = QDateTime::currentMSecsSinceEpoch();
    const qint64 qmlStartCpu = umpThreadCpuMs();
    qint64 qmlTypesMs = 0;
    {
        // The types first, on their own (the engine's type loader keeps them; the load below finds them
        // ready): the compilation units of Main.qml and of every type it names, and the modules it imports.
        // Only so the log can tell that cost from building the objects.
        QQmlComponent types(&engine);
        types.loadFromModule("App", "Main");
        qmlTypesMs = QDateTime::currentMSecsSinceEpoch() - qmlStartMs;
    }
#ifdef UMP_BUILD_UI_CHECKS
    ReleaseObserver releaseObserver;
    if (qEnvironmentVariableIntValue("UMP_RELEASE_UI") == 1) {
        engine.rootContext()->setContextProperty("releaseObserver",&releaseObserver);
        engine.loadFromModule("App","ReleaseCheck");
    }
    else
#endif
    engine.loadFromModule("App", "Main");
    if (engine.rootObjects().isEmpty())
        return -1;
    // Startup telemetry (03.11.2026): what building the whole QML tree cost, between app-start and first-ui-frame.
    UmpDebug::mark(QStringLiteral("qml-loaded in %1 ms (types %2 ms, gui cpu %4 ms), %3 ms after start")
                       .arg(QDateTime::currentMSecsSinceEpoch() - qmlStartMs).arg(qmlTypesMs)
                       .arg(QDateTime::currentMSecsSinceEpoch() - UmpDebug::processStartMs())
                       .arg(qmlStartCpu >= 0 ? umpThreadCpuMs() - qmlStartCpu : -1));

#ifdef Q_OS_ANDROID
    // Build the TV video layer once the first screen is up, so its Surface exists well before the
    // user opens anything. Deferred: creating it inline would just add to the startup work whose
    // stalls are the very reason the layer used to be missed (see prewarmAndroidSurface).
    // 600 ms, not 2500: the point is to have the Surface BEFORE the user can press play, and on a
    // cold start they reach «Продолжить» in about a second. The 2.5 s version regularly lost that
    // race — the timer itself fires late when startup stalls the GUI thread (measured: prewarm at
    // +9 s), and playback then fell back to the texture output for the whole episode. Building the
    // view is cheap; it is the app's own startup that is slow, and delaying only made it collide.
    QTimer::singleShot(600, &app, [] { VlcVideoItem::prewarmAndroidSurface(); });
#endif

#ifdef UMP_BUILD_UI_CHECKS
    releaseObserver.observeScene(qobject_cast<QQuickWindow*>(engine.rootObjects().first()));
#endif
    return app.exec();
}

#include "main.moc"   // UmpStartupMarks (Q_OBJECT in this file)
