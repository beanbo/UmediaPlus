#pragma once
// The launcher side of the app (2026-10): other apps on the TV («Приложения» on Home, «Трой, открой
// YouTube») and the screensaver that comes up after a few idle minutes.
//
//   apps        — [{pkg, label, tile, banner, tv}] from org.umediaplus.UmpApps; refresh() re-reads.
//   launch(pkg) / launchByName(name) — the latter matches a spoken name against the labels.
//   idle        — no key, mouse, voice command, remote command or playback for saverMinutes (QSettings
//                 «launcher/saverMinutes», default 5). An application-wide event filter watches input;
//                 everything else pokes it through poke() — Main.qml does when a film or a song stops,
//                 so the clock runs from there. Main.qml decides when the saver may show
//                 (not over playback or music) and reports it via saverShown — while it shows, the
//                 first key only wakes the screen instead of also reaching the page underneath.
//                 On Android the launcher keeps the screen on for as long as the app is in front, so
//                 the TV's own screensaver never comes up over the app, ours included (ScreenAwake.h).
//                 No time limit: «launcher/saverHours» is gone (13.11.2026) — letting go after 3 h did
//                 not put the TV to sleep, it only let the Yandex screensaver open over ours.
//   touched     — signal: a real input event (not a poke). Ends the saver the remote forced (Main.qml).
//   probe()     — logs what the system's Yandex packages export (the TV light question).
#include <QObject>
#include <QVariantList>
#include <QTimer>
#include <QtQml/qqmlregistration.h>

class Launcher : public QObject
{
    Q_OBJECT
    QML_ELEMENT
    QML_SINGLETON
    Q_PROPERTY(QVariantList apps READ apps NOTIFY appsChanged)
    Q_PROPERTY(bool idle READ idle NOTIFY idleChanged)
    Q_PROPERTY(bool saverShown READ saverShown WRITE setSaverShown NOTIFY saverShownChanged)
    Q_PROPERTY(int saverMinutes READ saverMinutes NOTIFY idleChanged)
public:
    explicit Launcher(QObject *parent = nullptr);

    QVariantList apps() const { return m_apps; }
    bool idle() const { return m_idle; }
    bool saverShown() const { return m_saverShown; }
    void setSaverShown(bool on);
    int saverMinutes() const;

    Q_INVOKABLE void refresh();
    Q_INVOKABLE bool launch(const QString &pkg);
    // Best match for a spoken app name; {} when nothing is close enough. Keys: pkg, label.
    Q_INVOKABLE QVariantMap match(const QString &name) const;
    Q_INVOKABLE QStringList labels() const;
    Q_INVOKABLE void poke();          // activity that is not an input event (voice, remote)
    // Someone is around but needs no screen (a voice answer, a glyph, a reminder): a showing saver stays;
    // otherwise the same as poke(). The owner, 21.10.2026.
    Q_INVOKABLE void nudge();
    Q_INVOKABLE void showSaverNow();  // test hook: the remote's «screensaver» action
    Q_INVOKABLE void probe();

    bool eventFilter(QObject *obj, QEvent *ev) override;

signals:
    void appsChanged();
    void idleChanged();
    void saverShownChanged();
    // A key, a click or a touch — someone at the TV. Main.qml ends a saver opened on command with it
    // (that one ignores the pokes playback makes at every track change).
    void touched();
    // The key that woke a showing screensaver (it does nothing else) — sent before the poke that ends the saver.
    // OK opens «Продолжить смотреть» from the saver's corner (Main.qml, APK 65).
    void saverKey(int key);

private:
    void setIdle(bool on);

    QVariantList m_apps;
    bool m_listing = false;   // refresh() has a listing in flight on a pool thread
    QTimer m_idleTimer;
    bool m_idle = false;
    bool m_saverShown = false;
};
