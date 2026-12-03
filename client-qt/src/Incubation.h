#pragma once
// Incubation.drive(loader) — a hand on the engine's incubation (04.11.2026, the screens performance work).
//
// An asynchronous Loader is built by the engine's incubation controller, which Qt Quick drives from the window
// (QQuickWindowIncubationController): a third of a frame per frame while something animates, otherwise a 10 ms
// slice every 20 ms. Right for building a page in the background behind what is on screen; too slow for the
// player screen the viewer is waiting for, which would take twice its own time to appear. drive() builds it in
// 8 ms slices back to back — one per pass of the event loop (a zero timer; a QML Timer would tick only with the
// animation clock) — until that Loader is no longer loading: about as fast as building it at once, with the remote,
// the timers and the render thread's frames served between slices instead of after the whole build (the TV's stall
// sampler: 0.5–0.8 s at a film's open). Other pending background builds ahead of it are finished on the way.
#include <QObject>
#include <QPointer>
#include <QQmlEngine>
#include <QQmlIncubationController>
#include <QTimer>
#include <QtQml/qqmlregistration.h>

class Incubation : public QObject
{
    Q_OBJECT
    QML_ELEMENT
    QML_SINGLETON
public:
    explicit Incubation(QObject *parent = nullptr) : QObject(parent)
    {
        m_timer.setInterval(0);
        connect(&m_timer, &QTimer::timeout, this, &Incubation::step);
    }

    // Until `loader` (a Loader) is done loading.
    Q_INVOKABLE void drive(QObject *loader)
    {
        m_loader = loader;
        if (m_loader)
            m_timer.start();
    }

private:
    static constexpr int kSliceMs = 8;
    static constexpr int kLoading = 2;   // Loader.Loading
    void step()
    {
        QQmlEngine *engine = qmlEngine(this);
        QQmlIncubationController *c = engine ? engine->incubationController() : nullptr;
        if (!m_loader || !c || m_loader->property("status").toInt() != kLoading || c->incubatingObjectCount() == 0) {
            m_timer.stop();
            return;
        }
        c->incubateFor(kSliceMs);
    }

    QTimer m_timer;
    QPointer<QObject> m_loader;
};
