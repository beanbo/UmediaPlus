#pragma once
// The two places where the TELEVISION talks to the app rather than the other way round.
//
//   Voice  — the remote's microphone as an input method. Typing a series name by walking a D-pad
//            across an on-screen keyboard is the most laborious thing in the product; this replaces
//            it with one button. Backed by the system recognizer (org.umediaplus.UmpVoice), so no
//            microphone permission of our own and no recognition UI to build.
//   TvHome — the launcher's own "continue watching" row. The app already knows the episode and the
//            position; this hands that to the system so a series can be resumed from the home
//            screen, and receives the deep link back when one of those tiles is clicked.
//
// Both are no-ops off Android: `available` is false, publishing does nothing, and the QML that uses
// them keeps working unchanged on the desktop.
#include <QObject>
#include <QString>
#include <QVariantList>
#include <QtQml/qqmlregistration.h>

class Voice : public QObject
{
    Q_OBJECT
    QML_ELEMENT
    QML_SINGLETON
    // Whether this device can answer a speech request at all. TV boxes ship wildly different
    // assistant stacks and some have no recognizer; the search overlay hides the mic button when
    // this is false rather than offering a button that does nothing.
    Q_PROPERTY(bool available READ available CONSTANT)
    // True between start() and the answer coming back — the overlay shows a "слушаю" hint.
    Q_PROPERTY(bool listening READ listening NOTIFY listeningChanged)
public:
    explicit Voice(QObject *parent = nullptr);
    ~Voice() override;

    bool available() const;
    bool listening() const { return m_listening; }

    // Opens the system's own "speak now" panel. The answer arrives as recognized() or, when nothing
    // was heard or the user backed out, as cancelled().
    Q_INVOKABLE void start(const QString &prompt = QStringLiteral("Скажите название"));
    Q_INVOKABLE void readAnswer(const QString &text);

    // Called from the JNI callback (already on the Qt thread).
    void deliver(const QString &text);

signals:
    void recognized(const QString &text);
    void cancelled();
    void listeningChanged();

private:
    bool m_listening = false;
};

class TvHome : public QObject
{
    Q_OBJECT
    QML_ELEMENT
    QML_SINGLETON
public:
    explicit TvHome(QObject *parent = nullptr);
    ~TvHome() override;

    /**
     * Replace our tiles in the launcher's "continue watching" row.
     * items: [{ id, title, subtitle, poster, season, episode, positionMs, durationMs,
     *           lastWatchedMs, movie }] — the same shape the home screen's own «Продолжить» shelf
     * already holds, so the caller passes what it is already drawing.
     */
    Q_INVOKABLE void publishContinue(const QVariantList &items);

    /**
     * Hand over the deep link the app was STARTED with, if any. Separate from the signal path
     * because a cold start races the UI: the intent exists before QML can navigate anywhere, so the
     * app asks for it when it is ready instead of being told when it is not.
     */
    Q_INVOKABLE void deliverPendingLink();

    // Called from the JNI callback (already on the Qt thread).
    void openLink(const QString &id, int season, int episode);

    // The remote's keys service (UmpGuard / UmpKeys.java, 06.11.2026): turned on in the TV's accessibility settings?
    // Only then does «Домой» open our Home and the voice key reach us whatever the firmware does with it.
    Q_INVOKABLE bool keysServiceOn() const;
    // Those settings (Специальные возможности), where it is turned on. False: no such screen.
    Q_INVOKABLE bool openKeysSettings();

signals:
    // A launcher tile was clicked: open this title, at this episode when it has one (0 = none).
    void openTitle(const QString &id, int season, int episode);
    // The remote's «Домой» (UmpKeys): our own Home page, whatever is on screen.
    void homeKey();
};
