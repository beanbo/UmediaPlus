// The screens' measuring instrument (04.11.2026, the screens performance work), OFF unless asked for through
// the environment or ump_launch.env. Never on in use.
//
// UMP_KEY_LOG=1: «keydown K» in logcat (tag UmpProbe) the moment a key reaches the window, BEFORE any handler
// runs — the t=0 of «OK on a card → the player's first frame» (GuiProbe logs a key only once it was handled).
//
// UMP_GLYPH_SHEET=1|2: every icon of Theme.glyphs in a grid over the whole window, under a stage-like ×0.5 scale
// (so a 24 px icon covers 24 device pixels at dpr 2, as on the TV) — for screenshots of old vs new drawing.
// Sheet 1: sizes 17/20/24/28/36 in white and the accent; sheet 2: the dim text colour and strokes 1.4/3, on
// half-pixel positions too.
//
// UMP_GLYPH_BENCH=<count>[,<rounds>]: the TV's stall sampler caught Glyph.qml building its icon on the GUI thread (QQuickPath::componentComplete →
// QQuickSvgParser::parsePathDataFast, 948 ms of a YouTube answer). This creates <count> Glyphs at a time the way
// a screen does — names cycling over Theme.glyphs, a few sizes and colours, in the window (clipped to one pixel,
// so the scene graph builds their nodes as for any visible icon) — and logs, per round (tag UmpTele):
//   glyph-bench round R: N created in X ms (gui cpu Y ms, objects Z), next frame +W ms (gui cpu C ms), destroyed in V ms
// (C: the GUI thread's own work until that frame was on screen — Qt Quick polishes, i.e. builds shape geometry, there)
// Round 1 pays for everything new; the later ones show what a screen opened again pays.
#include <QCoreApplication>
#include <QElapsedTimer>
#include <QGuiApplication>
#include <QJSValue>
#include <QKeyEvent>
#include <QPointer>
#include <QQmlComponent>
#include <QQmlEngine>
#include <QQuickItem>
#include <QQuickWindow>
#include <QTimer>
#include <atomic>
#include <cstdio>
#include <ctime>
#include "DebugRelay.h"
#ifdef Q_OS_ANDROID
#include <android/log.h>
#endif

namespace {

qint64 benchThreadCpuUs()
{
#if defined(CLOCK_THREAD_CPUTIME_ID)
    timespec ts{};
    if (clock_gettime(CLOCK_THREAD_CPUTIME_ID, &ts) == 0)
        return qint64(ts.tv_sec) * 1000000 + ts.tv_nsec / 1000;
#endif
    return 0;
}

// The names of Theme.glyphs (a `var` property: a QJSValue in the variant), sorted.
QStringList glyphNames(QQmlEngine *engine)
{
    QObject *theme = engine->singletonInstance<QObject *>("App", "Theme");
    QVariant v = theme ? theme->property("glyphs") : QVariant();
    if (v.metaType() == QMetaType::fromType<QJSValue>())
        v = v.value<QJSValue>().toVariant();
    return v.toMap().keys();
}

int countObjects(QObject *o)
{
    int n = 1;
    for (QObject *c : o->children())
        n += countObjects(c);
    return n;
}

struct GlyphBench : QObject
{
    QQuickWindow *win = nullptr;
    QQmlEngine *engine = nullptr;
    QQmlComponent *comp = nullptr;
    QPointer<QQuickItem> box;
    QStringList names;
    int count = 200, rounds = 5, round = 0;
    QElapsedTimer clock;
    qint64 createdAt = -1;
    qint64 cpuCreated = 0;
    std::atomic<bool> armed{false}, synced{false};   // a frame whose sync began after the glyphs existed
    QString line;

    void start()
    {
        engine = qmlEngine(win);
        if (!engine) { UmpDebug::mark(QStringLiteral("glyph-bench: no engine")); return; }
        names = glyphNames(engine);
        if (names.isEmpty()) names << QStringLiteral("play");
        comp = new QQmlComponent(engine, this);
        comp->loadFromModule("App", "Glyph");
        if (!comp->isReady()) { UmpDebug::mark(QStringLiteral("glyph-bench: ") + comp->errorString()); return; }
        connect(win, &QQuickWindow::beforeSynchronizing, this, [this] { if (armed.exchange(false)) synced.store(true); },
                Qt::DirectConnection);
        connect(win, &QQuickWindow::frameSwapped, this, [this] {
            if (synced.exchange(false)) QMetaObject::invokeMethod(this, &GlyphBench::swapped, Qt::QueuedConnection);
        }, Qt::DirectConnection);
        QTimer::singleShot(0, this, &GlyphBench::runRound);
    }

    void runRound()
    {
        if (round >= rounds) { UmpDebug::mark(QStringLiteral("glyph-bench done")); return; }
        ++round;
        box = new QQuickItem(win->contentItem());
        box->setSize(QSizeF(1, 1));
        box->setClip(true);
        box->setZ(1e6);
        static const int sizes[] = {17, 20, 22, 24, 28};
        static const char *colors[] = {"#f4f6fb", "#ff7a18", "#99e9ecf3"};
        clock.start();
        const qint64 cpu0 = benchThreadCpuUs();
        for (int i = 0; i < count; ++i) {
            QObject *o = comp->beginCreate(engine->rootContext());
            o->setProperty("name", names.at(i % names.size()));
            o->setProperty("size", sizes[i % 5]);
            o->setProperty("color", QColor(QLatin1String(colors[(i / 5) % 3])));
            if (auto *item = qobject_cast<QQuickItem *>(o)) item->setParentItem(box);
            o->setParent(box);
            comp->completeCreate();
        }
        createdAt = clock.elapsed();
        cpuCreated = benchThreadCpuUs();
        const double cpu = double(cpuCreated - cpu0) / 1000.0;
        line = QStringLiteral("glyph-bench round %1: %2 created in %3 ms (gui cpu %4 ms, objects %5)")
                   .arg(round).arg(count).arg(createdAt).arg(cpu, 0, 'f', 1).arg(countObjects(box) - 1);
        armed.store(true);
        win->update();
    }

    void swapped()
    {
        if (!box || createdAt < 0) return;
        const qint64 frame = clock.elapsed() - createdAt;
        const double frameCpu = double(benchThreadCpuUs() - cpuCreated) / 1000.0;   // polish (+ whatever ran)
        createdAt = -1;
        QElapsedTimer d;
        d.start();
        delete box;
        UmpDebug::mark(line + QStringLiteral(", next frame +%1 ms (gui cpu %3 ms), destroyed in %2 ms")
                                  .arg(frame).arg(d.elapsed()).arg(frameCpu, 0, 'f', 1));
        QTimer::singleShot(700, this, &GlyphBench::runRound);
    }
};

struct KeyLog : QObject
{
    bool eventFilter(QObject *, QEvent *e) override
    {
        if (e->type() == QEvent::KeyPress && !static_cast<QKeyEvent *>(e)->isAutoRepeat()) {
            const QByteArray line = "keydown " + QByteArray::number(static_cast<QKeyEvent *>(e)->key(), 16);
#ifdef Q_OS_ANDROID
            __android_log_write(ANDROID_LOG_INFO, "UmpProbe", line.constData());
#else
            std::fprintf(stderr, "UmpProbe: %s\n", line.constData());
#endif
        }
        return false;
    }
};

void showSheet(QQuickWindow *w, int sheet)
{
    QQmlEngine *engine = qmlEngine(w);
    if (!engine)
        return;
    QStringList names;
    for (const QString &n : glyphNames(engine))
        names << QStringLiteral("\"%1\"").arg(n);
    const QByteArray qml = QByteArray(R"(
import QtQuick
import App
Rectangle {
    id: sheet
    property var names: [)") + names.join(',').toUtf8() + QByteArray(R"(]
    property int page: )") + QByteArray::number(sheet) + QByteArray(R"(
    width: 1920; height: 1080; scale: parent ? Math.min(parent.width / 1920, parent.height / 1080) : 1; transformOrigin: Item.TopLeft
    color: "#0c0e15"
    readonly property var sizes: page === 1 ? [17, 20, 24, 28, 36] : [20, 24, 28]
    readonly property var colors: page === 1 ? ["#f4f6fb", "#ff7a18"] : [Qt.rgba(0.914, 0.925, 0.953, 0.50), "#f4f6fb", "#f4f6fb"]
    readonly property var strokes: page === 1 ? [2, 2] : [2, 1.4, 3]
    Column {
        x: 8; y: 8; spacing: 2
        Repeater {
            model: sheet.colors.length * sheet.sizes.length
            delegate: Flow {
                id: band
                required property int index
                readonly property int ci: Math.floor(index / sheet.sizes.length)
                readonly property int sz: sheet.sizes[index % sheet.sizes.length]
                width: 1900; spacing: 4
                Repeater {
                    model: sheet.names
                    delegate: Item {
                        required property string modelData
                        required property int index
                        width: band.sz + 10; height: band.sz + 8
                        Glyph { name: parent.modelData; size: band.sz; color: sheet.colors[band.ci]; stroke: sheet.strokes[band.ci]
                                x: sheet.page === 2 && parent.index % 2 ? 5.5 : 5; y: 4 }
                    }
                }
            }
        }
    }
}
)");
    QQmlComponent c(engine);
    c.setData(qml, QUrl(QStringLiteral("qrc:/screenprobe/sheet.qml")));
    QObject *o = c.create();
    if (!o) { UmpDebug::mark(QStringLiteral("glyph-sheet: ") + c.errorString()); return; }
    auto *item = qobject_cast<QQuickItem *>(o);
    item->setParentItem(w->contentItem());
    item->setZ(1e6);
    UmpDebug::mark(QStringLiteral("glyph-sheet %1 shown (%2 names)").arg(sheet).arg(names.size()));
}

void probeAttach(int triesLeft)
{
    // Read here, not at startup: ump_launch.env is applied by main() after the app object.
    const bool keys = qgetenv("UMP_KEY_LOG") == "1";
    const QList<QByteArray> arg = qgetenv("UMP_GLYPH_BENCH").split(',');
    const int count = arg.value(0).toInt();
    const int sheet = qgetenv("UMP_GLYPH_SHEET").toInt();
    if (!keys && count <= 0 && sheet <= 0)
        return;
    for (QWindow *w : QGuiApplication::topLevelWindows())
        if (auto *qw = qobject_cast<QQuickWindow *>(w)) {
            if (keys)
                qw->installEventFilter(new KeyLog);
            if (count > 0) {
                auto *b = new GlyphBench;
                b->setParent(qw);
                b->win = qw;
                b->count = count;
                b->rounds = qMax(1, arg.value(1).toInt());
                QTimer::singleShot(8000, b, [b] { b->start(); });   // after start-up has settled
            }
            if (sheet > 0)
                QTimer::singleShot(6000, qw, [qw, sheet] { showSheet(qw, sheet); });
            return;
        }
    if (triesLeft > 0)
        QTimer::singleShot(1000, qApp, [triesLeft] { probeAttach(triesLeft - 1); });
}

void probeStartup()
{
    QTimer::singleShot(0, qApp, [] { probeAttach(30); });
}

} // namespace

Q_COREAPP_STARTUP_FUNCTION(probeStartup)
