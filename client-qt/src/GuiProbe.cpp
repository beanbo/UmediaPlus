// GUI-thread probe (03.11.2026, the player / screensaver / title-page performance work): a measuring
// instrument for the emulator harness, OFF unless UMP_GUI_PROBE=1 (env or ump_launch.env). Never on in use:
// a 4 ms timer on the GUI thread is itself a small cost.
//
// Why not the stall watchdog (DebugRelay): its 100 ms beat with a 400 ms threshold answers "was there a
// stall", not "how much of this second did the GUI thread spend" — and a 650 ms stall on the TV is 60-120 ms
// on the x86 emulator, under any watchdog threshold. Nor a late beat alone: while anything animates, the
// threaded render loop keeps the GUI thread WAITING for the render thread's sync up to a frame (16 ms) at a
// time — blocked, but not working. So three numbers, as logcat lines (tag UmpProbe):
//   gap N               the GUI thread could not run its timers for N ms (blocked: work or waiting), ending now
//   cpu G R F           every 100 ms: cumulative CPU ms of the GUI thread (G) and the render thread (R),
//                       and frames swapped so far (F)
//   key K frame N       key K (Qt::Key, hex) to the first frame swapped after the key had been handled
// The harness sums them between two STAGE marks of the same logcat.
#include <QCoreApplication>
#include <QElapsedTimer>
#include <QGuiApplication>
#include <QKeyEvent>
#include <QQuickWindow>
#include <QTimer>
#include <atomic>
#include <cstdio>
#include <ctime>
#ifdef Q_OS_ANDROID
#include <android/log.h>
#endif

namespace {

void probeLog(const QByteArray &line)
{
#ifdef Q_OS_ANDROID
    __android_log_write(ANDROID_LOG_INFO, "UmpProbe", line.constData());
#else
    std::fprintf(stderr, "UmpProbe: %s\n", line.constData());
#endif
}

// CPU time of the calling thread, in microseconds (0 where the clock is not available).
qint64 threadCpuUs()
{
#if defined(CLOCK_THREAD_CPUTIME_ID)
    timespec ts{};
    if (clock_gettime(CLOCK_THREAD_CPUTIME_ID, &ts) == 0)
        return qint64(ts.tv_sec) * 1000000 + ts.tv_nsec / 1000;
#endif
    return 0;
}

class GuiProbe : public QObject
{
public:
    static constexpr int kBeatMs = 4;

    explicit GuiProbe(QQuickWindow *w) : QObject(w), m_win(w)
    {
        m_clock.start();
        m_last = m_clock.elapsed();
        m_beat.setTimerType(Qt::PreciseTimer);
        m_beat.setInterval(kBeatMs);
        connect(&m_beat, &QTimer::timeout, this, [this] {
            const qint64 now = m_clock.elapsed();
            const qint64 gap = now - m_last;
            m_last = now;
            if (gap >= kBeatMs + 2)
                probeLog(QByteArray("gap ") + QByteArray::number(gap));
            if (now - m_lastCpu >= 100) {
                m_lastCpu = now;
                probeLog(QByteArray("cpu ") + QByteArray::number(double(threadCpuUs()) / 1000.0, 'f', 1) + ' '
                         + QByteArray::number(double(m_renderCpuUs.load()) / 1000.0, 'f', 1) + ' '
                         + QByteArray::number(m_frames.load()));
            }
        });
        m_beat.start();
        w->installEventFilter(this);
        // Render thread (threaded loop): the first sync that starts after the key was handled carries
        // its result; the swap after that sync is when it reached the screen.
        connect(w, &QQuickWindow::beforeSynchronizing, this, [this] {
            if (m_keyAt.load() >= 0)
                m_syncAfterKey.store(true);
        }, Qt::DirectConnection);
        connect(w, &QQuickWindow::frameSwapped, this, [this] {
            m_frames.fetch_add(1);
            m_renderCpuUs.store(threadCpuUs());   // the render thread's own clock, read on it
            if (!m_syncAfterKey.exchange(false))
                return;
            const qint64 at = m_keyAt.exchange(-1);
            if (at >= 0)
                probeLog(QByteArray("key ") + QByteArray::number(m_keyCode.load(), 16) + " frame "
                         + QByteArray::number(m_clock.elapsed() - at));
        }, Qt::DirectConnection);
        probeLog("probe on (beat 4 ms)");
    }

    bool eventFilter(QObject *o, QEvent *e) override
    {
        if (o == m_win && e->type() == QEvent::KeyPress && !static_cast<QKeyEvent *>(e)->isAutoRepeat()) {
            m_syncAfterKey.store(false);
            const int k = static_cast<QKeyEvent *>(e)->key();
            m_keyCode.store(k);
            m_keyAt.store(m_clock.elapsed());
            // The key's own handlers (QML Keys, the bindings they move): GUI CPU until the event loop is
            // back — a queued call runs only after this event has been delivered.
            const qint64 cpu0 = threadCpuUs();
            QMetaObject::invokeMethod(this, [k, cpu0] {
                probeLog(QByteArray("key ") + QByteArray::number(k, 16) + " handled gui "
                         + QByteArray::number(double(threadCpuUs() - cpu0) / 1000.0, 'f', 2));
            }, Qt::QueuedConnection);
        }
        return false;
    }

private:
    QQuickWindow *m_win;
    QTimer m_beat;
    QElapsedTimer m_clock;   // elapsed() is a monotonic clock read: fine from the render thread too
    qint64 m_last = 0;
    qint64 m_lastCpu = 0;
    std::atomic<qint64> m_keyAt{-1};
    std::atomic<int> m_keyCode{0};
    std::atomic<bool> m_syncAfterKey{false};
    std::atomic<qint64> m_renderCpuUs{0};
    std::atomic<qint64> m_frames{0};
};

// The window does not exist yet when the application object is built: look for it once a second.
void umpGuiProbeAttach(int triesLeft)
{
    if (qgetenv("UMP_GUI_PROBE") != "1")
        return;   // read here, not at startup: ump_launch.env is applied by main() after the app object
    for (QWindow *w : QGuiApplication::topLevelWindows())
        if (auto *qw = qobject_cast<QQuickWindow *>(w)) {
            new GuiProbe(qw);
            return;
        }
    if (triesLeft > 0)
        QTimer::singleShot(1000, qApp, [triesLeft] { umpGuiProbeAttach(triesLeft - 1); });
}

void umpGuiProbeStartup()
{
    QTimer::singleShot(0, qApp, [] { umpGuiProbeAttach(30); });
}

} // namespace

Q_COREAPP_STARTUP_FUNCTION(umpGuiProbeStartup)
