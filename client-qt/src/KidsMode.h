#pragma once
#include <QObject>
#include <QSettings>
#include <QString>
#include <QVariant>
#include <QtQml/qqmlregistration.h>

class QDateTime;
class QJsonArray;
class QJsonObject;
class QNetworkAccessManager;
class QTimer;

// Kids mode on the TV (docs/27-kids-mode.md). The mode IS the active profile: entering it remembers the
// grown-up's profileName and puts the kids profile's name in its place, so everything that is keyed
// on the profile — the watch history, the cached catalog, the gateway's filter (every request carries
// it, GatewayAuth.h) — follows without knowing about kids mode at all. Leaving it puts the grown-up's
// name back; the grown-up's history was never touched.
//
// Entering is free. Leaving takes the kids profile's PIN, checked by the GATEWAY (wrong PINs lock it
// there for a minute); when the PC does not answer, against the hash of the last PIN the gateway
// accepted, with the same three-strikes lock here. The mode survives a restart: it is QSettings.
//
// By voice (stage 5, VoiceKids.h): anyone may enter it — «Трой, включи детский режим / мультики»; leaving
// takes a voice Трой Ear is sure of whose profile the grown-ups listed with the PIN (voiceAdults, kept on the
// gateway's kids profile and here for when the PC is off).
//
// Stage 6: the YouTube channels and song playlists a grown-up allowed (the gateway's server/KidsMedia.h). The kids
// screen lists each channel's newest videos and the playlists; the grown-ups' channel and album pages carry
// «Детям» (with the PIN) to add or take them away.
//
// The settings screen (the plan's mockup 7, KidsSettingsScreen.qml, 2026-10-29): the kids profile's age, PIN and
// limits, read and changed with the PIN (loadSettings / saveSettings). The row of episodes is this TV's: after inRow
// episodes in a row comes a break of breakMin minutes, kept here — leaving the player or restarting the app does not
// end it — and a rest of breakMin minutes starts a new row.
//
// «Сам включается» (the plan's way in by schedule): on the profile's days (auto: weekdays / daily / weekends), between
// autoFrom and autoTo, the mode turns itself on — when the TV is turned on anew (the app comes back after 10+ minutes
// away, or starts after them), or when the window opens while nobody uses the TV (inUse, from Main.qml: no remote for
// the launcher's idle minutes, nothing playing). A grown-up who leaves the mode inside the window keeps the TV until it
// is turned off; one watching a film when the window opens is not interrupted. Only on the TV: the PC's app never.
//
// «Попросить у взрослых» (2026-10-30, the gateway's server/KidsAsk.h): «Трой, включи Шрека» for a title off the kids
// list — askable, names only — asks the grown-ups (Home Assistant's notification on the phone, «Просьбы» in the kids
// settings). The asks ride on the minute's status; an answer the child has not seen yet is `answer`, which the kids Home
// shows once (askShown).
//
// Settings keys: kidsMode, kidsId, kidsName, kidsHasPin, kidsPinHash, adultProfileName, kidsVoiceAdults, kidsMedia, kidsAskShownAt;
// the cached limits kidsWeekdayMin, kidsWeekendMin, kidsBedFrom, kidsBedTo, kidsInRowMax, kidsBreakMin, kidsAuto,
// kidsAutoFrom, kidsAutoTo; the row kidsRowCount, kidsRowKey, kidsRowAt, kidsBreakUntil; kidsSeenAt (the app was last
// in front, ms — exact when it left the front, within 5–6 minutes while it is there: autoMinute).
class KidsMode : public QObject
{
    Q_OBJECT
    QML_ELEMENT
    QML_SINGLETON
    Q_PROPERTY(bool active READ active NOTIFY activeChanged)
    // The gateway has a kids profile (refresh() found one, or setup() made it).
    Q_PROPERTY(bool configured READ configured NOTIFY profileChanged)
    Q_PROPERTY(QString kidsName READ kidsName NOTIFY profileChanged)
    // The grown-up's profile name — the one the mode was entered from, or the current one outside it.
    Q_PROPERTY(QString adultName READ adultName NOTIFY activeChanged)
    Q_PROPERTY(bool busy READ busy NOTIFY busyChanged)
    // Screen time (stage 4; the count is the gateway's, server/KidsTime.h). timeState, most urgent first:
    // "bed" (bedtime) · "over" (nothing left today) · "break" (after a row of episodes) · "warn" (5 min or less) ·
    // "ok"; "" outside kids mode.
    Q_PROPERTY(QString timeState READ timeState NOTIFY timeChanged)
    // Nothing starts now: bedtime, the day's time is up, or a break.
    Q_PROPERTY(bool blocked READ blocked NOTIFY timeChanged)
    Q_PROPERTY(int breakLeftSec READ breakLeftSec NOTIFY timeChanged)
    // «через 7 минут» / «через минуту»: when the break ends, as the screen and Трой say it.
    Q_PROPERTY(QString breakLeftText READ breakLeftText NOTIFY timeChanged)
    // The row of episodes (the profile's limits): inRow episodes, then a break of breakMin minutes; inRow 0 = no limit.
    Q_PROPERTY(int inRow READ inRow NOTIFY timeChanged)
    Q_PROPERTY(int breakMin READ breakMin NOTIFY timeChanged)
    // The episode playing is the last of the row: after it comes the break, not the next one.
    Q_PROPERTY(bool rowFull READ rowFull NOTIFY rowChanged)
    Q_PROPERTY(QVariantMap episodeRules READ episodeRules NOTIFY episodeRulesChanged)
    Q_PROPERTY(int leftSec READ leftSec NOTIFY timeChanged)
    Q_PROPERTY(int watchedSec READ watchedSec NOTIFY timeChanged)
    Q_PROPERTY(QString bedFrom READ bedFrom NOTIFY timeChanged)
    Q_PROPERTY(QString bedTo READ bedTo NOTIFY timeChanged)
    // The voices that may leave the mode by voice: [{id, name}] of Трой Ear's profiles.
    Q_PROPERTY(QVariantList voiceAdults READ voiceAdults NOTIFY profileChanged)
    // Stage 6. channels: [{id, title, thumb}] — with "items" (the newest videos, YouTube cards) and "error" once
    // loadMedia(true) answered; songs: [{ref, title, poster}] (YouTube Music playlists and albums).
    Q_PROPERTY(QVariantList channels READ channels NOTIFY mediaChanged)
    Q_PROPERTY(QVariantList songs READ songs NOTIFY mediaChanged)
    Q_PROPERTY(bool mediaLoading READ mediaLoading NOTIFY mediaChanged)
    // The remote's «Домой» in kids mode (stage 6, android/…/UmpGuard.java): "on" — the TV's accessibility service is
    // turned on and brings the child back; "off" — it is not (a grown-up turns it on once); "" — not Android.
    Q_PROPERTY(QString guardState READ guardState NOTIFY guardChanged)
    // Someone uses this TV right now (Main.qml): the remote within the launcher's idle minutes, or something playing.
    // The schedule's window opening then leaves the TV as it is.
    Q_PROPERTY(bool inUse READ inUse WRITE setInUse NOTIFY inUseChanged)
    // «Попросить у взрослых». asks: the child's asks as the gateway's status carries them, the newest first — open ones
    // and those answered within a day: [{id, title (catalog id), name, poster, age, at, state: open|yes|later|no,
    // answeredAt, by}]. askable: what the child may ask Трой for — titles that can play but are off the kids list,
    // [{id, title, orig, verdict: pending|hidden|deny}]. answer: the oldest answer the child has not been shown, {} none.
    Q_PROPERTY(QVariantList asks READ asks NOTIFY asksChanged)
    Q_PROPERTY(QVariantList askable READ askable NOTIFY asksChanged)
    Q_PROPERTY(QVariantMap answer READ answer NOTIFY asksChanged)
public:
    explicit KidsMode(QObject *parent = nullptr);

    // For C++ readers that have no instance (Catalog's cache file, its embedded fallback; Watchlist's key, on every
    // call). Through GatewayAuth.h's shared QSettings, not a new one each time.
    static bool activeNow();
    static QVariantMap blocksForTitle(const QString &id);
    QVariantMap episodeRules() const { return m_s.value("kidsEpisodeBlocks").toMap(); }

    bool active() const { return m_s.value(QStringLiteral("kidsMode"), false).toBool(); }
    bool configured() const { return !m_s.value(QStringLiteral("kidsId")).toString().isEmpty(); }
    QString kidsName() const { return m_s.value(QStringLiteral("kidsName")).toString(); }
    QString adultName() const;
    bool busy() const { return m_busy; }

    // Ask the gateway for its kids profile (the first isKids one). Quiet: nothing changes on a failure.
    Q_INVOKABLE void refresh();
    // Create the kids profile («Дети», 0+) with this PIN, then enter the mode → setupDone(ok, error). voices:
    // [{id, name}] — who may leave it by voice (Haiku.knownVoices(): the people Ear knows right now).
    Q_INVOKABLE void setup(const QString &pin, const QVariantList &voices = QVariantList());
    Q_INVOKABLE void enter();
    // Leave with a PIN → exited() or exitRefused(reason, waitSec).
    Q_INVOKABLE void tryExit(const QString &pin);
    // Leave without a PIN: the phone or Home Assistant asked (a grown-up's device, RemoteRelay "kids").
    Q_INVOKABLE void exitTrusted();

    QVariantList voiceAdults() const;
    // A new list of the voices that may leave by voice, with the kids PIN → voicesDone(ok, reason, waitSec).
    Q_INVOKABLE void setVoiceAdults(const QString &pin, const QVariantList &voices);
    // «Трой, выключи детский режим» (Haiku → Main.qml voiceKids): leaves the mode only when VoiceKids::mayExit
    // lets this voice — ear: Ear decides on this TV right now. "" = left; else why not: "noear", "unknown",
    // "notlisted", "inactive" (not in kids mode).
    Q_INVOKABLE QString exitByVoice(const QString &spkId, const QString &spkName, double p, bool ear);
    // What Трой says out loud for that refusal (VoiceKids::refusal).
    Q_INVOKABLE QString voiceRefusal(const QString &code, const QString &spkName) const;
    // How well a kids title answers «включи <query>» (VoiceKids::titleScore), 0 = not at all.
    Q_INVOKABLE int titleScore(const QString &query, const QString &title) const;

    QVariantList channels() const { return m_channels; }
    QVariantList songs() const { return m_songs; }
    bool mediaLoading() const { return m_mediaLoading; }
    // Ask the gateway for the lists; videos: the kids screen, each channel with its newest videos. Quiet on a
    // failure: what was there stays.
    Q_INVOKABLE void loadMedia(bool videos);
    Q_INVOKABLE bool channelAllowed(const QString &id) const;
    Q_INVOKABLE bool songAllowed(const QString &ref) const;
    // Allow a channel ({id, title, thumb}, kind "channel") or a playlist ({ref, title, poster}, kind "song") for the
    // child, or take it away, with the kids PIN → mediaDone(ok, reason, waitSec).
    Q_INVOKABLE void setMedia(const QString &kind, bool on, const QVariantMap &item, const QString &pin);

    // «Что можно детям» (the plan's mockup 8, KidsCurateScreen.qml): the grown-ups' list of what the child sees.
    // The PIN once, on the way in → pinVerified(ok, reason, waitSec); nothing changes with it.
    Q_INVOKABLE void verifyPin(const QString &pin);
    // GET /api/kids?all=1: every title with its verdict for the child → listLoaded(items, cap, error).
    Q_INVOKABLE void loadList();
    // One title's verdict for the child (the grown-ups' title page, GET /api/kids/verdict) → verdictLoaded(id, verdict);
    // "" when the gateway does not know the title or does not answer.
    Q_INVOKABLE void loadVerdict(const QString &id);
    // A grown-up's decision about one title: "allow" | "deny" | "clear" (back to the rule), with the PIN →
    // decided(id, ok, verdict, reason, waitSec).
    Q_INVOKABLE void decide(const QString &id, const QString &decision, const QString &pin);

    QString guardState() const { return m_guard; }
    // Ask Android again (the grown-up may have just come back from the settings).
    Q_INVOKABLE void refreshGuard();
    // The TV's accessibility settings, where the guard is turned on. False: there is no such screen here.
    Q_INVOKABLE bool openGuardSettings();

    QString timeState() const { return active() ? m_timeState : QString(); }
    bool blocked() const;
    int breakLeftSec() const { return active() ? m_breakLeftSec : 0; }
    QString breakLeftText() const;
    int inRow() const { return m_s.value(QStringLiteral("kidsInRowMax"), 3).toInt(); }
    int breakMin() const { return qMax(1, m_s.value(QStringLiteral("kidsBreakMin"), 10).toInt()); }
    bool rowFull() const;
    // An episode of a series starts in kids mode (PlayerScreen; key: id|season|episode). False: the row is full — the
    // caller shows the break and calls startBreak(). The same episode again (resumed, re-opened) is not counted twice.
    Q_INVOKABLE bool episodeAllowed(const QString &id, int season, int episode) const;
    Q_INVOKABLE QString beginViewing(const QString &id, int season, int episode);
    Q_INVOKABLE void viewingEvent(const QString &session, const QString &event);
    Q_INVOKABLE void setEpisodeRule(const QString &id,int season,int episode,const QString &action,const QString &pin,const QString &session = QString());
    Q_INVOKABLE bool mayFinish(const QString &id,int season,int episode,const QString &session) const;
    Q_INVOKABLE bool noteEpisode(const QString &key);
    Q_INVOKABLE void startBreak();
    // A grown-up ended the break early (the PIN, PinPad "nobreak").
    Q_INVOKABLE void endBreak(const QString &pin);

    // The settings screen (mockup 7): the kids profile as the gateway keeps it and today's count →
    // settingsLoaded({maxAge, hasPin, weekdayMin, weekendMin, bedFrom, bedTo, inRow, breakMin, watchedSec, limitSec,
    // bonusMin, …}, error).
    Q_INVOKABLE void loadSettings();
    // A change with the kids PIN: {maxAge}, {limits: {only the fields that change}}, {pin: the new PIN} →
    // settingsSaved(ok, change, reason, waitSec). Dropped while busy (the screen sends the change again).
    Q_INVOKABLE void saveSettings(const QString &pin, const QVariantMap &change);
    int leftSec() const { return m_leftSec; }
    int watchedSec() const { return m_watchedSec; }
    QString bedFrom() const { return m_s.value(QStringLiteral("kidsBedFrom"), QStringLiteral("20:00")).toString(); }
    QString bedTo() const { return m_s.value(QStringLiteral("kidsBedTo"), QStringLiteral("07:30")).toString(); }
    // A film is playing in kids mode (Main.qml): tick the gateway every 30 s while it does.
    Q_INVOKABLE void setWatching(bool on);
    // What the player has open — {id, name, poster, s, e} (Main.qml), {} without it: each tick names it, for the
    // grown-ups' «Что смотрели». A change while watching ticks first, so the time so far goes to what played.
    Q_INVOKABLE void setWatchingWhat(const QVariantMap &what);
    // «Что смотрели» (GET /api/kids/report): the last `days` days, the latest first →
    // reportLoaded([{date, weekday, watchedSec, limitSec, bonusMin, titles: [{id, name, kind, poster, sec, eps}]}], error).
    Q_INVOKABLE void loadReport(int days);
    // Minutes more for today with the kids PIN → extendDone(ok, reason, waitSec).
    Q_INVOKABLE void extend(const QString &pin, int minutes);
    Q_INVOKABLE void refreshTime();

    bool inUse() const { return m_inUse; }
    void setInUse(bool on);

    QVariantList asks() const { return m_asks; }
    QVariantList askable() const { return m_askable; }
    QVariantMap answer() const;
    // GET /api/kids/askable (in kids mode). A failure empties it: an ask the PC cannot take goes to the agents.
    Q_INVOKABLE void loadAskable();
    // The child asked Трой for a title of `askable` (Main.qml voiceKids) → POST /api/kids/ask → askDone(state, ask):
    // "asked", "already", "later", "full", "allowed", "denied"; "failed" — the PC did not take it.
    Q_INVOKABLE void ask(const QString &titleId);
    // The newest ask for that title: "open", "later" (answered «Не сегодня» today), "yes", "no"; "" — none.
    Q_INVOKABLE QString askState(const QString &titleId) const;
    // A grown-up's answer on the TV (the kids settings): "yes" | "later" | "no", with the kids PIN →
    // answerDone(ok, ask, reason, waitSec).
    Q_INVOKABLE void answerAsk(const QString &askId, const QString &decision, const QString &pin);
    // The kids Home showed the child this answer: not again.
    Q_INVOKABLE void askShown(const QString &askId);

signals:
    void activeChanged();
    void profileChanged();
    void busyChanged();
    void setupDone(bool ok, const QString &error);
    void exited();
    void exitRefused(const QString &reason, int waitSec);
    void timeChanged();
    void extendDone(bool ok, const QString &reason, int waitSec);
    void voicesDone(bool ok, const QString &reason, int waitSec);
    void mediaChanged();
    void mediaDone(bool ok, const QString &reason, int waitSec);
    void guardChanged();
    void episodeRuleDone(bool ok, const QString &reason);
    void breakEnded(bool ok, const QString &reason, int waitSec);
    void pinVerified(bool ok, const QString &reason, int waitSec);
    void listLoaded(const QVariantList &items, int cap, const QString &error);
    void decided(const QString &id, bool ok, const QString &verdict, const QString &reason, int waitSec);
    void verdictLoaded(const QString &id, const QString &verdict);
    void rowChanged();
    void episodeRulesChanged();
    void settingsLoaded(const QVariantMap &settings, const QString &error);
    void settingsSaved(bool ok, const QVariantMap &change, const QString &reason, int waitSec);
    // The schedule turned the mode on; when: «по будням 15:00–19:00» (the kids Home says so to the grown-ups).
    void autoEntered(const QString &when);
    void inUseChanged();
    void reportLoaded(const QVariantList &days, const QString &error);
    void asksChanged();
    void askDone(const QString &state, const QVariantMap &ask);
    void answerDone(bool ok, const QVariantMap &ask, const QString &reason, int waitSec);

private:
    void storeVoices(const QJsonArray &voices);
    // The gateway's lists (an answer of /api/kids/media): kept, with the videos when it carried them.
    void applyMedia(const QByteArray &body, bool videos);
    // Tell the guard whether kids mode is on (Android; nothing elsewhere).
    void tellGuard();
    void setBusy(bool b);
    void leave();
    QString pinHash(const QString &pin) const;
    // The same three-strikes lock the gateway keeps, for the PIN checked here (PC off).
    int localWaitSec() const;
    void localFail();
    // Screen time: the gateway's answer (tick / status / extend) and this device's own count, which keeps
    // the limit when the PC is off. The state is recomputed here, on this clock, between answers.
    void tick();
    void applyStatus(const QByteArray &body);
    void flushIntervals();
    void flushViewingEvents();
    bool m_sendingViewing = false;
    void sendBreak(const QString &pin = QString());
    bool m_sendingBreak = false;
    bool m_sendingIntervals = false;
    void recompute();
    void reportMode();
    void rollDay();                 // a new local date: today's own count starts from zero
    void takeLimits(const QJsonObject &o);   // the profile's limits, as a status or a profile carries them
    void takeAsks(const QJsonObject &status);
    void rollRow();                 // a rest as long as a break: a new row
    void clearRow();
    // «Сам включается»: the schedule applies on this device; now is in its window; how it reads.
    bool autoHere() const;
    bool inAutoWindow(const QDateTime &now) const;
    QString autoText() const;
    void autoWake(qint64 awayMs);   // the app is in front again after awayMs away (or started)
    void autoMinute();              // the minute's check: the window opening (and a fresh kidsSeenAt now and then)
    void stampSeen(qint64 now, bool sync);   // kidsSeenAt = now (m_seenStampAt too); sync: on disk at once
    void autoTry(const char *why);

    mutable QSettings m_s;
    QNetworkAccessManager *m_nam = nullptr;
    bool m_busy = false;
    int m_localFails = 0;
    qint64 m_localLockedUntil = 0;
    QTimer *m_tick = nullptr;       // 30 s while watching
    QTimer *m_status = nullptr;     // 60 s: the gateway's status + this TV's mode for Home Assistant
    QTimer *m_breakTick = nullptr;  // 5 s while a break lasts: its countdown, and its end
    qint64 m_lastTickMs = 0;
    int m_gwWatchedSec = 0;         // the gateway's count, as of its last answer
    QString m_timeState = QStringLiteral("ok");
    int m_leftSec = 0;
    int m_watchedSec = 0;
    int m_breakLeftSec = 0;
    QVariantList m_channels, m_songs;
    bool m_mediaLoading = false;
    bool m_mediaVideosPending = false;   // a loadMedia(true) came while a lighter one was on its way
    QString m_guard;
    bool m_inUse = false;
    bool m_autoInside = false;      // now was in the schedule's window at the last look
    qint64 m_awaySince = 0;         // the app left the front (ms); 0 = it is in front
    qint64 m_wokeAt = 0;            // the TV was last turned on anew (ms)
    qint64 m_seenStampAt = 0;       // kidsSeenAt as last written (ms): autoMinute writes it again only every 5 min
    QVariantMap m_what;             // what the player has open, for the ticks
    QVariantList m_asks, m_askable;
    QString m_asksDate;             // the gateway's day the asks are of («Не сегодня» holds for it)
    qint64 m_askableAt = 0;         // askable was last asked for (ms)
};
