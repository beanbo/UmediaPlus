#pragma once
#include <QQuickItem>
// The app's own voice assistant — «Трой» by default — which needs no Alice and no Yandex servers.
// (The class is still called Haiku after the first wake word; «Хайку» proved hard to say and was
// renamed on the first evening. QSettings keys stay «haiku/*» so the stored token survives.)
//
// The TV's microphone array (org.umediaplus.UmpListener, CAMCORDER source) is cut into phrases; each
// phrase goes to Home Assistant's own speech-to-text (GigaAM, on the HA box). Only a phrase that
// starts with the wake word («Трой», setting haiku/wake) goes further — everything else is dropped on the spot, its text
// is neither kept nor logged. The command after the wake word goes to HA's local intent agent first
// (lights and the like, ~30 ms) and, when that does not understand it, to the Claude agent — the
// same split the «Claude» Assist pipeline makes with prefer_local_intents. The answer is shown on
// screen and spoken with HA's TTS. The wake word alone opens a 10-second window for the command,
// and so does an answer that asks something back.
//
// Home Assistant needs a long-lived token. It is never built into the package: the PC sends it once
// through the remote queue (POST /api/remote {action:"haiku", arg:{token:"…"}}) and it is kept in
// QSettings on the TV. The same action switches the assistant on and off and overrides any default
// below (url, stt, agent, localAgent, tts, voice, ttsLang, rise, wake, device, weather, city, and Трой
// Ear's ear = off|shadow|on, earHost, earPort, haUrl; hall — the screensaver's climate entity; art = off — no
// pictures for the answers); {status:true} logs the state.
// Listening runs only while the app is in the foreground (Android silences background capture) and
// only while «Слушать команды» is on (Settings, row 19). Off Android everything is inert.
//
// «Трой Ear» (APK 48, tools/troy_ear/CONTRACT.md §7, §9): with haiku {ear: "shadow"|"on"} every 100 ms
// of the microphone also streams to the PC (org.umediaplus.UmpVoiceLink, TCP earHost:earPort), which
// finds the name acoustically, tells voices apart and recognizes the command itself. "on": the PC's
// verdicts (onEar) decide and the phrases above go to HA STT only as the fallback when the link drops;
// "shadow": the old path decides and the PC's verdicts are only logged. Off by default, and with the
// link down everything is today's code. haiku/url may point at Ear's HA proxy (8193); a circuit
// breaker sends every request straight to haiku/haUrl for a minute when that proxy cannot be reached.
//
// Doing without saying (APK 49, the owner 17.10.2026: «иногда не стоит отвечать, а просто делать»):
// the player's commands («пауза», «дальше», «перемотай назад» — VoiceMedia.h) are done here through
// Main.qml with no agent and no voice; an agent's plain «Готово, …» is not spoken but shown as a little
// scene (VoiceScene.h — the vacuum driving off, bulbs going out, a snowflake…); «спасибо» gets a heart.
// The card then shows an animated glyph (UmpGlyph.java) instead of his spark.
//
// The second batch (APK 52, «делай все»): more of the player (subtitles, the dub, the speed, the sleep
// timer, «сколько осталось», «что за песня», «запомни эту песню»), «который час» and «привет» answered
// here, answers to questions shown as pictures (where the vacuum is, a room's temperature, «нужен ли
// зонт»), «Не расслышал» as a tilted spark, a plug for a lost link to the house — and the house telling
// things by itself through the remote action "troyglyph" (house()): the vacuum done or stuck, a leak, the
// airing over, the doorbell.
#include <QEvent>
#include <QObject>
#include <QJSValue>
#include <QHash>
#include <QPair>
#include <QStringList>
#include <functional>
#include <QString>
#include <QByteArray>
#include <QVariant>
#include <QTimer>
#include <QImage>
#include <QVariantMap>
#include <QNetworkAccessManager>
#include <QtQml/qqmlregistration.h>

class QNetworkReply;
class QJsonObject;
class QJsonArray;

class Haiku : public QObject
{
    Q_OBJECT
    QML_ELEMENT
    QML_SINGLETON
    Q_PROPERTY(bool enabled READ enabled WRITE setEnabled NOTIFY changed)
    Q_PROPERTY(bool filmMuted READ filmMuted WRITE setFilmMuted NOTIFY changed)
    Q_PROPERTY(bool micCheckActive READ micCheckActive NOTIFY micCheckChanged)
    Q_PROPERTY(bool micRecognized READ micRecognized NOTIFY micCheckChanged)
    Q_PROPERTY(QString micCheckStatus READ micCheckStatus NOTIFY micCheckChanged)
    Q_PROPERTY(bool listening READ listening NOTIFY changed)
    Q_PROPERTY(QString statusText READ statusText NOTIFY changed)
    // The wake word as a name, for the UI («Трой»).
    Q_PROPERTY(QString name READ name NOTIFY changed)
    // What the on-screen bubble shows; kind is "listen", "heard", "answer" or "error".
    Q_PROPERTY(QString bubble READ bubble NOTIFY bubbleChanged)
    Q_PROPERTY(QString bubbleKind READ bubbleKind NOTIFY bubbleChanged)
    // Трой's on-screen card (native: org.umediaplus.UmpTroy, fed from setPhase): phase is "" (hidden),
    // "listen" (waiting for the command), "think" (heard, the agents are working), "answer" (text
    // shown, voice not started yet), "speak" (the answer is playing), "done" (fading out), "error", or
    // "glyph" (something simply done: an animated glyph, no voice).
    // heard/answer are the two lines of text; level is the spoken answer's loudness 0..1 (Visualizer
    // on our own TTS playback), speechMs its length.
    Q_PROPERTY(QString phase READ phase NOTIFY phaseChanged)
    Q_PROPERTY(QString heard READ heard NOTIFY phaseChanged)
    Q_PROPERTY(QString answer READ answer NOTIFY phaseChanged)
    Q_PROPERTY(int speechMs READ speechMs NOTIFY phaseChanged)
    Q_PROPERTY(double level READ level NOTIFY levelChanged)
    // Трой Ear: the voices the PC knows (from HELLO_ACK) as «Зритель, Маша» or «нет», a status line for
    // Settings row 20, and whether a voice is being recorded right now.
    Q_PROPERTY(QString voices READ voices NOTIFY changed)
    Q_PROPERTY(QString earStatus READ earStatus NOTIFY changed)
    Q_PROPERTY(bool enrolling READ enrolling NOTIFY changed)
    // The screensaver's corner (APK 65, the owner 20.10.2026): the weather outside (haiku/weather) and the
    // living room from its air conditioner (haiku/hall, climate.*: current_temperature, current_humidity) —
    // {outT, outText, outCond (HA's condition), inT, inH}, numbers NaN-free (absent keys when unknown). refreshSaverInfo() asks HA again.
    Q_PROPERTY(QVariantMap saverInfo READ saverInfo NOTIFY saverInfoChanged)
    // Claude's pictures for an answer are being drawn on the PC (APK 75, askArt): the remote queue is polled fast
    // meanwhile, their shapes come in every 0.35 s.
    Q_PROPERTY(bool artActive READ artActive NOTIFY artActiveChanged)
public:
    explicit Haiku(QObject *parent = nullptr);
    ~Haiku() override;

    bool enabled() const;
    void setEnabled(bool on);
    bool filmMuted() const { return m_filmMuted; }
    void setFilmMuted(bool muted);
    bool micCheckActive() const { return m_checkActive; }
    bool micRecognized() const { return m_checkEar; }
    QString micCheckStatus() const;
    Q_INVOKABLE void startMicCheck();
    Q_INVOKABLE void stopMicCheck();
    Q_INVOKABLE void observeMicCard(QQuickItem *card);
    bool listening() const { return m_listening; }
    QString statusText() const;
    QString name() const;
    QString bubble() const { return m_bubble; }
    QString bubbleKind() const { return m_kind; }
    QString phase() const { return m_phase; }
    QString heard() const { return m_heard; }
    QString answer() const { return m_answer; }
    int speechMs() const { return m_speechMs; }
    double level() const { return m_level; }
    QString voices() const;
    QString earStatus() const;
    bool enrolling() const { return m_enrolling; }
    QVariantMap saverInfo() const { return m_saverInfo; }
    bool artActive() const { return m_artTimer.isActive(); }

    // A Home Assistant event from the TV (POST /api/events/<type>): how the app answers requests the
    // PC/HA made through the remote queue — troy_screen, troy_launch, troy_music.
    Q_INVOKABLE void fireEvent(const QString &type, const QVariantMap &data);
    // «Трой, что на экране?»: the UI (Qt's own scene) plus — with withVideo — the film's current
    // frame underneath, as one JPEG uploaded to HA's media (local/troy/screen.jpg); then troy_screen
    // {req, ok, media_id, context, error}. HA's script hands the picture to Claude.
    // mode: "video" — Qt's scene over the film's frame (the player); "window" — the activity's own
    // window, i.e. the music page (a WebView above Qt); anything else — Qt's scene alone.
    // Nothing of it holds the GUI thread on the TV: the pictures are copied by PixelCopy on UmpScreen's
    // thread, composed and encoded on a pool thread (only the desktop still grabs Qt's window here).
    Q_INVOKABLE void captureScreen(const QString &req, const QString &context, const QString &mode);

    // Remote action "haiku": token / switches / overrides, see the header comment.
    Q_INVOKABLE void configure(const QVariant &arg);
    // Remote action "troydemo": the card's whole cycle without a voice — listening, thinking, then
    // `answer` spoken for real through HA's TTS — to look at the animation (with a "screen" capture).
    // {light: "on"|"off"} plays the bulb (no light is touched), {weather: true} the weather card,
    // {glyph: {k, var, n, deg, v, u, lvl, ok}, line} one glyph (nothing is touched), {scene: {command,
    // answer}} what that agent answer would become — a picture, a scene, or spoken; {local: "который час"}
    // what he answers by himself; {media: "скорость полтора"} a player command done for real (VoiceMedia
    // only, never the agents); {art: "<answer>", silent} Claude's pictures for that answer (silent: no voice).
    Q_INVOKABLE void demo(const QVariant &arg);
    // Main.qml's voiceMedia(cmd, ms, target) → {handled, ok, done, music, ms}: does a player command.
    // Unset (or handled: false — no player), the phrase goes to the agents as before.
    Q_INVOKABLE void setMediaHandler(const QJSValue &fn);
    Q_INVOKABLE bool isCurrentCommand(int gen) const { return gen == m_gen; }
    Q_INVOKABLE void sponsorSkipResult(int gen, bool ok, const QString &line);
    Q_INVOKABLE void songRecognizeResult(int gen, bool ok, const QString &title, const QString &artist,
                                         const QString &cover, const QString &error);
    // Main.qml's voiceKids(cmd, query, spkId, spkName, spkP, ear) → {handled, k, var, line, say}: kids mode by
    // voice (VoiceKids.h — «включи / выключи детский режим», «включи мультики», a kids title). handled: false —
    // the phrase goes on (to the agents) as before. say: spoken with the glyph on the card (a refusal: a child
    // cannot read).
    Q_INVOKABLE void setKidsHandler(const QJSValue &fn);
    // The TV is in kids mode (Main.qml): Claude is told a child may be listening (converse).
    Q_INVOKABLE void setKids(bool on);
    // The people Трой Ear knows (its HELLO_ACK: persons only, never Трой's own voice) — [{id, name}]. Kids mode's
    // set-up offers them as the voices that may leave it.
    Q_INVOKABLE QVariantList knownVoices() const { return m_voiceList; }
    // The TV just did a player command from the remote queue (Main.qml). While an agent works on a voice
    // command, that is Claude acting on it through Home Assistant (script.umediaplus_*): the glyph shows at
    // once and his spoken «Готово, … на паузе» is skipped. kind: pause|play|next|prev|fwd|back|close.
    Q_INVOKABLE void uiDone(const QString &kind, int ms, bool ok);
    // Remote action "troyglyph" (Home Assistant's automations): the house tells something by itself —
    // {glyph: {k, …}, line, hold (ms), sticky, key, at (unix s), ttl (s)}. Older than ttl (120 s by default):
    // dropped. While a conversation is on the card it waits for it to end. sticky: stays until any key on
    // the remote (the key does nothing else) or {clear: key}, and comes back after a conversation.
    // {say: text, at, ttl} (remote action "troysay"): no glyph, the line is spoken like an answer.
    Q_INVOKABLE void house(const QVariant &arg);
    // Remote action "troyenroll" {op: "start"|"cancel"} and Settings → «Голоса»: record a voice on the
    // PC (ENROLL over the link); without the link Трой says that it is needed.
    Q_INVOKABLE void enroll(const QVariant &arg);
    Q_INVOKABLE void enrollToggle();
    // Our own player is playing (Main.qml): CTX tells Ear, which wants more from an unknown voice then.
    Q_INVOKABLE void setPlayerPlaying(bool playing);
    // The video screensaver is playing, with its sound (Main.qml): for Ear it is our player playing — «злой» 22.10 and
    // «второй» 30.10 woke him over it at p 0.91-0.94. The TV's own windows still count it as no film.
    Q_INVOKABLE void setSaverPlaying(bool playing);
    // A video plays on screen — a film, a series, a clip, not the music player (Main.qml): no pictures over it.
    Q_INVOKABLE void setVideoPlaying(bool playing);
    Q_INVOKABLE void setLiveResultVisible(bool visible);
    // Remote action "art" (tools/troy_show/troy_art.py): shapes of the pictures for the answer, {req, n, frames:
    // [{i, from, vb, add, done}]} — to the card's panel when req is the answer's own.
    Q_INVOKABLE void art(const QVariant &arg);
    // The screensaver is up: read the weather and the living room's air conditioner (no token: nothing is sent).
    Q_INVOKABLE void refreshSaverInfo();
    Q_INVOKABLE void refreshDreameCare();
    // Remote action "weather" {days: 7|14|30, sel, say} (Claude / Home Assistant): the weather screen without a
    // voice command — the same data as «Трой, погода на неделю»; say: true speaks the summary too.
    Q_INVOKABLE void forecast(const QVariant &arg);

    // From the JNI callback, already on the Qt thread. id ties an early look (onPeek) to its phrase;
    // duringSpeech: our own answer was playing while it was said.
    void onPhrase(const QByteArray &pcm, int rate, double peakDb, int id, bool duringSpeech);
    void onPeek(const QByteArray &pcm, int rate, int id, bool duringSpeech);
    void onSpeech(bool speaking, int durationMs);
    void onLevel(double level);
    void onVideoFrame(const QString &path, const QString &error);
    // UmpScreen.captureScreen's answer (the screen shot's Qt UI and, for mode "video", the film's frame,
    // both copied by PixelCopy off this thread); an error string instead of an image when a copy failed.
    void onShot(const QImage &ui, const QString &uiError, const QImage &video, const QString &videoError);
    // From UmpVoiceLink (JNI), on the Qt thread: a PC → TV message (CONTRACT §7 types 65..71) and the
    // link going up or down.
    void onEar(int type, const QString &json);
    void onLink(bool up);
    // From UmpKeys (JNI), on the Qt thread: the remote's voice key — 1 down, 0 released after a hold, 2 a tap.
    void onPtt(int state, int heldMs, int keyCode);

protected:
    // A sticky card from the house (a leak): any key on the remote takes it away, and does nothing else.
    bool eventFilter(QObject *obj, QEvent *ev) override;

signals:
    void changed();
    void micCheckChanged();
    void bubbleChanged();
    void phaseChanged();
    void levelChanged();
    void saverInfoChanged();
    void dreameCareUpdated(const QStringList &lines);
    // A command was heard (the launcher counts it as activity: no screensaver over a conversation).
    void commandHeard(const QString &command);
    // Pictures wanted for this answer: Main.qml puts {req, text, at} into the remote queue as `artask` for the PC;
    // {req, cancel: true} — not any more (a newer command came while they were being drawn).
    void artAsk(const QVariantMap &arg);
    void artActiveChanged();
    // The weather screen (WeatherScreen.qml, APK 83): {city, view: "week"|"month", sel, now: {t, cond, text, hum,
    // wind}, days: [{date, wd, wdLong, dn, mon, label, cond, text, hi, lo, precip, prob, wind, trend, weekend}],
    // hours: [{date, h, t, cond, prob, night}], trendFrom, note}. Numbers unknown are -1.
    void weatherScreen(const QVariantMap &data);

private:
    using Done = std::function<void(QNetworkReply *)>;
    using Headers = QList<QPair<QByteArray, QByteArray>>;
    // Who gave a command and how it came: Ear's utterance id and speaker (empty for the old path).
    // followUp: said without the name in the window after his answer or a scene — Claude decides whether it
    // was for him at all («(не мне)»: nothing is said or shown).
    struct Cmd { QString utt, spkId, spkName; double spkP = 0; bool followUp = false; qint64 sttMs = -1; };
    // A phrase cut here while Ear decides: kept so that it can still go to HA STT if the link drops.
    struct Pending { QByteArray pcm; int rate = 0; double peakDb = 0; int id = 0; bool during = false;
                     qint64 startMs = 0, endMs = 0; };

    QString setting(const char *key, const QString &def) const;
    QStringList wakeWords() const;
    void sync();
    void syncLink();
    QString earMode() const;                         // "off" | "shadow" | "on"
    // Ear decides only when both sides say so: the PC must have said "on" (HELLO_ACK, then every PONG) and be
    // healthy — a PC in shadow, still loading or failing sends no COMMANDs at all, and the TV must never go
    // deaf waiting for them. Anything unexpected (no mode yet, an unknown one) keeps the old path.
    bool earDecides() const { return m_earUp && earMode() == QLatin1String("on") && m_earServerMode == QLatin1String("on")
                                     && m_earHealthy; }
    // The phrase kept for Ear goes to HA STT after all (link down, or Ear stopped deciding) unless Ear gave a
    // verdict for it.
    void fallbackPending(const QString &why);
    void sttPhrase(const QByteArray &pcm, int rate, double peakDb, int id, bool duringSpeech);
    void handleText(const QString &text, double seconds, bool earlyWake, bool duringSpeech, qint64 sttMs);
    void runCommand(const QString &command, const QString &how, const Cmd &who);
    void nameCame();                     // the name: supersede what is on its way, or hold an agent's answer
    void releaseHeld(bool listenAfter);  // the held answer now (listenAfter: then the card listens)
    void dropHeld();                     // a new command: the held answer is nobody's
    // What the window follows when it is neither the name alone nor a quick step: his question (None), any
    // answer of his (Answer: the conversation may go on), a scene of something simply done (Done: only a
    // command-like phrase in the same voice goes on).
    enum class After { None, Answer, Done };
    void openWindow(int ms, bool fromWake, bool quick, After after = After::None);
    void closeWindow();
    void earWake(const QJsonObject &o);
    void earCommand(const QJsonObject &o);
    void earEnrollState(const QJsonObject &o);
    bool sendEar(int type, const QJsonObject &o);   // false: not connected, nothing sent
    void markCtx();
    void sendCtx();
    void feedback(int gen, const QString &route, const QString &responseType, bool ok, bool cancelled);
    QString cardName() const;
    QString cloudAgent() const;
    QString haUrl() const;
    QString haBase() const;                          // haiku/url, or haUrl while the breaker is open
    void tripBreaker(const QString &base, const QString &why);
    int wakeIndex(const QStringList &words) const;   // index after the wake word, -1 when absent
    void stopSpeaking();
    bool quickCommand(const QString &command);       // «тише», «громче», «выключи звук» — done here
    // «пауза», «перемотай назад», «отмена» (VoiceMedia): done here and silently; false — not one, or no
    // player to do it on. window: said without the name after a step that can be repeated (only such count).
    bool mediaCommand(const QString &command, int gen, bool window, bool followUp = false);
    // «включи / выключи детский режим», «включи мультики», «включи Блуи» in kids mode (VoiceKids): done here by
    // Main.qml's voiceKids(), never by an agent. ear: Ear decides who spoke (earDecides(), or a test's say-so).
    // False — not one of them, or Main.qml left it to the agents.
    bool kidsCommand(const QString &command, int gen, const Cmd &who, bool ear);
    // A conversation is going on — his voice, an answer on its way or on the card, the window after his answer or
    // question: «стоп» then ends it instead of pausing the film (APK 75).
    bool dialogLive() const;
    // The card for something simply done (UmpGlyph): the glyph, `line` beside it when there is one, no voice.
    void showGlyph(const QJsonObject &glyph, const QString &line, int holdMs);
    // An agent's plain confirmation of something done (VoiceScene): shown as a scene, not spoken. False —
    // speak it as before.
    bool sceneInstead(const QString &command, const QString &speech, const QString &who, qint64 startedMs,
                      QString *kindOut = nullptr);
    // An answer to a question shown as a picture (VoiceScene::answerPicture): where the vacuum is, a room's
    // temperature, «Не расслышал» (the window then stays open for the repeat). False — spoken as before.
    bool pictureInstead(const QString &command, const QString &speech, const QString &who, qint64 startedMs,
                        bool followUp = false);
    // «который час», «привет»: answered here, without an agent. False — not one of them.
    bool localAnswer(const QString &command, int gen);
    // The agent failed. Is the house there at all? A quick look decides: no — a plug pulled out of its socket
    // (and, once the link is back, pushed in again); yes — the agent's own failure, said as before.
    void agentFailed(int gen);
    void probeLink();
    // The house's card from house() — now, or after the conversation on the card.
    void showHouse(const QVariantMap &a);
    void converse(const QString &command, bool claude, qint64 startedMs, int gen);
    bool lightOnly(const QJsonObject &response, const QString &command, const QString &speech, qint64 startedMs);
    bool isWeather(const QString &command) const;
    // What a weather phrase asks for beyond the card: span 7/14/30 days opens the weather screen (0: the card), sel
    // the day to select (from today, -1 none), selN how many days from it the voice tells (the weekend: 2).
    // silent: the remote action "weather" — no command, no voice unless say.
    struct WxAsk { int span = -1; int sel = -1; int selN = 0; bool silent = false; bool say = true; };
    void weather(const QString &command, int gen, qint64 startedMs);   // what the command asks
    void weather(const QString &command, int gen, qint64 startedMs, WxAsk ask);
    void weatherShow(const QString &command, const QJsonObject &state, const QJsonArray &hours,
                     const QJsonArray &days, int gen, qint64 startedMs);
    // The weather screen: HA's days, then the gateway's month (/api/weather/month — Open-Meteo past HA's week).
    void weatherLong(const QJsonObject &state, const QJsonArray &hours, const QJsonArray &days, WxAsk ask,
                     int gen, qint64 startedMs);
    void weatherMonth(std::function<void(const QJsonObject &)> done);
    void finish(const QString &speech, const QString &who, qint64 startedMs, int gen);
    // Claude's pictures for an answer of two sentences or more (APK 75): asked of the PC through the queue.
    void askArt(const QString &said);
    void endArt();                                   // a newer command or the card gone: the pictures go too
    void artUi(const QJsonObject &o);                // to UmpTroy.art (the card's panel)
    void speak(const QString &text, int gen);
    void showBubble(const QString &text, const QString &kind, int ms);
    void setPhase(const QString &phase, int holdMs = 0, bool tentative = false);
    // m_shotUi over `video` (or the image at videoPath, loaded there), composed and JPEG-encoded on a
    // pool thread; sendShot() then uploads it from this thread.
    void uploadShot(const QImage &video, const QString &videoPath = QString());
    void sendShot(const QByteArray &jpg, const QString &req, const QString &context, bool hadVideo);
    // Every HA call. done(reply) runs on the Qt thread; the reply is deleted after it. A request the
    // proxy at haiku/url never even received (refused, or no connection within 1.5 s) is sent again to
    // haUrl — nothing was done the first time, so that is always safe. A proxy that took the request and
    // never answered it (transfer timeout) opens the breaker too, without a re-send.
    void post(const QString &path, const QByteArray &body, const QByteArray &contentType, int timeoutMs,
              Done done, const Headers &extra = Headers());
    void get(const QString &path, int timeoutMs, Done done, bool auth = true);
    void request(bool isPost, const QString &path, const QByteArray &body, const QByteArray &contentType,
                 int timeoutMs, const Headers &extra, bool auth, Done done);

    // haiku/token is empty: nothing that needs it goes to HA (noted once).
    bool tokenMissing();

    QNetworkAccessManager m_nam;
    QTimer m_bubbleTimer;
    QTimer m_window;                 // after a bare wake word or a question: the next phrase is the command
    QTimer m_pttWait;                // the voice key was released: Ear's COMMAND by "ptt" is due
    bool m_pttHeld = false;          // the remote's voice key is down (onPtt)
    void pushKeys();                 // haiku/pttKeys → UmpKeys.setPttKeys
    QString m_bubble, m_kind;
    QString m_phase, m_heard, m_answer;
    QString m_card, m_cardData;      // the card's special look: "light" (on/off), "weather" (JSON)
    QTimer m_phaseTimer;
    int m_speechMs = 0;
    int m_gen = 0;                   // the current request; answers to older ones are dropped
    int m_peekBusy = 0;              // phrase id of the early look in flight
    int m_wakePhrase = 0;            // phrase whose early look heard the wake word
    int m_lastFinal = 0;             // last phrase whose full text came back
    bool m_speaking = false;         // our answer is playing
    bool m_windowFromWake = false;   // the window was opened by the name alone (or a quick command):
                                     // any phrase is the command, however long
    int m_lastQuick = 0;             // the last «тише»/«громче» (-1/+1), repeated by a bare «ещё»
    bool m_windowQuick = false;      // the window after a volume or player step: only such phrases count
    After m_windowAfter = After::None;
    int m_followGen = -1;            // the request whose spoken answer opens the window when the voice ends
    QJSValue m_mediaFn;              // Main.qml's voiceMedia()
    QJSValue m_kidsFn;               // Main.qml's voiceKids()
    bool m_kids = false;             // the TV is in kids mode (setKids)
    QVariantList m_voiceList;        // Ear's persons [{id, name}] (HELLO_ACK)
    QString m_lastMedia;             // the last player step «ещё» repeats: "seek", "next", "prev", "speed"
    qint64 m_lastMediaMs = 0, m_lastMediaAt = 0;
    int m_uiGen = -1;                // the request whose action the TV did itself: its answer is not spoken
    qint64 m_cutAt = 0;              // when the owner last cut his voice off («стоп» then means him)
    bool m_eatBackRelease = false;   // Back cut him off (eventFilter): its release must not go back, either
    // The house's cards (house()): one waiting for the conversation on the card to end, and a sticky one
    // (a leak) that stays until a key — m_stickyUp while it is the card on screen.
    QVariantMap m_houseNext, m_sticky;
    bool m_stickyUp = false;
    QTimer m_probe;                  // after a lost link: is the house back?
    qint64 m_lostAt = 0;             // when the plug went out (0: it did not)
    mutable QString m_wakeHit;       // the word(s) wakeIndex took for the name, for the log
    double m_level = 0;
    bool m_spokeThisAnswer = false;
    QString m_shotReq, m_shotContext;
    QImage m_shotUi;
    QHash<int,qint64> m_routeAt;
    bool m_filmMuted = false;
    bool m_checkActive = false, m_checkMic = false, m_checkEar = false, m_checkCard = false;
    int m_checkGeneration = 0;
    QString m_problem;               // why it is not listening although switched on
    // Claude's conversation (one for the room, key ""), kept for kConversationMs. Back no longer drops it
    // (APK 93): only «новый разговор» (VoiceScene::freshStart) or 30 minutes of silence.
    QHash<QString, QPair<QString, qint64>> m_conv;
    // The name came while an agent was still thinking (APK 93; 03.11.2026 17:38 Yana's «пять лет это ещё всё» was
    // dropped when Sergey called «Трой»). Its answer is held (m_held) until the command after the name is known:
    // the name alone (or a prelude) has it said and the card listen after it (m_wakeAfterAnswer, onSpeech); a
    // command, «стоп» or Back drop it; a wake taken back lets it through as before.
    bool m_holdAnswer = false;
    std::function<void()> m_held;
    bool m_wakeAfterAnswer = false;
    // The answer stays on the card while it listens for a follow-up (APK 93); over a film it folds to the spark
    // and «слушаю» after kFoldMs — m_folded, until the next phase that is not the window's listening.
    bool m_folded = false;
    bool m_listening = false;
    bool m_permAsked = false;
    int m_phrases = 0;
    int m_says = 0;
    qint64 m_voiceAskedAt = 0;          // speak() asked HA for the voice: its wait shows in the log (onSpeech)

    // Трой Ear
    qint64 m_breakerUntil = 0;       // haiku/url is skipped for haUrl until then
    bool m_noTokenNoted = false;     // «no HA token» is said once per run
    QString m_linkKey;               // host:port:token the link was started with ("" = stopped)
    bool m_earUp = false;
    bool m_liveVoice = false;
    bool m_liveStopPending = false;
    bool m_resultVisible = false;
    int m_resultOpenedGen = -1;
    QString m_earServerMode, m_earDevice;   // from HELLO_ACK, kept current by PONG
    bool m_earHealthy = true;        // the PC's own word (PONG healthy): its models are up and its finals work
    QStringList m_voices;            // names of the enrolled profiles
    bool m_enrolling = false;
    bool m_enrollMine = false;       // the TV asked for this recording (troyenroll / Settings): accepted in shadow too
    QHash<int, Cmd> m_cmds;          // m_gen → who gave that command (FEEDBACK, Claude prefix, conversation)
    QString m_speaker;               // the name shown on the card («Трой · Зритель»), while it is up
    QString m_wakeUtt;               // Ear's utterance whose WAKE the card is showing
    QString m_hushedUtt;             // Ear's wake utterance hushed by Back: ignore its late WAKE/COMMAND
    int m_wakeGen = -1;              // m_gen when that card went up (a WAKE_CANCEL after a command is late)
    bool m_wakeTentative = false;
    qint64 m_wakeAt = 0;             // when the last confirmed WAKE came
    qint64 m_verdictStart = 0;       // TV-clock start of the newest utterance Ear gave a COMMAND / WAKE_CANCEL for
    Pending m_pending;
    QString m_windowUtt;             // Ear's utterance that opened the window (CTX anchor)
    qint64 m_windowUntil = 0;
    bool m_playerPlaying = false;
    bool m_saverPlaying = false;     // the video screensaver (setSaverPlaying): Ear's player flag only
    bool m_videoPlaying = false;     // a video on screen, not paused (setVideoPlaying): no pictures over it
    // The pictures being drawn for the answer on the card (askArt): its req, when asked, the frames done.
    QString m_artReq;
    qint64 m_artAt = 0;
    bool m_artFirst = false;
    QList<int> m_artDone;
    QTimer m_artTimer;               // running while the PC draws: artActive
    QString m_ttsText;               // what he is saying (CTX: Ear ignores its echo)
    QTimer m_ctxTimer;
    QString m_lastCtx;
    QVariantMap m_saverInfo;         // refreshSaverInfo()
    double m_homeLat = 0, m_homeLon = 0;   // HA's /api/config, for the gateway's month (weatherMonth)
    bool m_homeKnown = false;
    int m_saverBusy = 0;             // its requests in flight
    int m_ctxSeq = 0;
};
