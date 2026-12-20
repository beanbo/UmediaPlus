#include "Haiku.h"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <QCoreApplication>
#include <QDateTime>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QBuffer>
#include <QGuiApplication>
#include <QHttpMultiPart>
#include <QKeyEvent>
#include <QPainter>
#include <QQuickWindow>
#include <QHash>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QNetworkReply>
#include <QNetworkRequest>
#include <QPointer>
#include <QRegularExpression>
#include <QSettings>
#include <QStandardPaths>
#include <QThreadPool>
#include <QUrl>
#include <QVariantMap>
#include <QVector>
#include <QtEndian>
#include <memory>
#include "DebugRelay.h"
#include "GatewayAuth.h"
#include "VoiceKids.h"
#include "VoiceMedia.h"
#include "VoiceScene.h"
#include "config.h"   // UMP_VERSION_CODE, for HELLO

#if defined(Q_OS_ANDROID)
#include <QJniEnvironment>
#include <QJniObject>
#include <QPermissions>
#include <jni.h>
#endif

static QPointer<Haiku> s_haiku;

#if defined(Q_OS_ANDROID)
// A finished phrase from UmpListener's reading thread: copy it out and hop to the Qt thread.
extern "C" JNIEXPORT void JNICALL
Java_org_umediaplus_UmpListener_nativePhrase(JNIEnv *env, jclass, jbyteArray pcm, jint rate, jdouble peakDb,
                                             jint id, jboolean duringSpeech)
{
    if (!env || !pcm) return;
    const jsize n = env->GetArrayLength(pcm);
    QByteArray bytes(int(n), Qt::Uninitialized);
    env->GetByteArrayRegion(pcm, 0, n, reinterpret_cast<jbyte *>(bytes.data()));
    Haiku *h = s_haiku.data();
    if (!h) return;
    const bool during = duringSpeech;
    QMetaObject::invokeMethod(h, [h, bytes, rate, peakDb, id, during] {
        h->onPhrase(bytes, int(rate), double(peakDb), int(id), during);
    }, Qt::QueuedConnection);
}

// The first second or so of a phrase still being spoken: is it «Трой, …»?
extern "C" JNIEXPORT void JNICALL
Java_org_umediaplus_UmpListener_nativePeek(JNIEnv *env, jclass, jbyteArray pcm, jint rate, jint id, jboolean duringSpeech)
{
    if (!env || !pcm) return;
    const jsize n = env->GetArrayLength(pcm);
    QByteArray bytes(int(n), Qt::Uninitialized);
    env->GetByteArrayRegion(pcm, 0, n, reinterpret_cast<jbyte *>(bytes.data()));
    Haiku *h = s_haiku.data();
    if (!h) return;
    const bool during = duringSpeech;
    QMetaObject::invokeMethod(h, [h, bytes, rate, id, during] { h->onPeek(bytes, int(rate), int(id), during); },
                              Qt::QueuedConnection);
}

extern "C" JNIEXPORT void JNICALL
Java_org_umediaplus_UmpListener_nativeNote(JNIEnv *env, jclass, jstring line)
{
    if (!env || !line) return;
    const char *utf = env->GetStringUTFChars(line, nullptr);
    if (!utf) return;
    UmpDebug::note(QString::fromUtf8(utf));
    env->ReleaseStringUTFChars(line, utf);
}

extern "C" JNIEXPORT void JNICALL
Java_org_umediaplus_UmpListener_nativeSpeech(JNIEnv *, jclass, jboolean speaking, jint durationMs)
{
    Haiku *h = s_haiku.data();
    if (!h) return;
    const bool on = speaking;
    const int ms = int(durationMs);
    QMetaObject::invokeMethod(h, [h, on, ms] { h->onSpeech(on, ms); }, Qt::QueuedConnection);
}

extern "C" JNIEXPORT void JNICALL
Java_org_umediaplus_UmpListener_nativeLevel(JNIEnv *, jclass, jfloat level)
{
    Haiku *h = s_haiku.data();
    if (!h) return;
    const double l = double(level);
    QMetaObject::invokeMethod(h, [h, l] { h->onLevel(l); }, Qt::QueuedConnection);
}

extern "C" JNIEXPORT void JNICALL
Java_org_umediaplus_UmpScreen_nativeFrame(JNIEnv *env, jclass, jstring path, jstring error)
{
    Haiku *h = s_haiku.data();
    if (!h || !env) return;
    auto str = [env](jstring j) {
        if (!j) return QString();
        const char *u = env->GetStringUTFChars(j, nullptr);
        const QString s = u ? QString::fromUtf8(u) : QString();
        if (u) env->ReleaseStringUTFChars(j, u);
        return s;
    };
    const QString p = str(path), e = str(error);
    QMetaObject::invokeMethod(h, [h, p, e] { h->onVideoFrame(p, e); }, Qt::QueuedConnection);
}

// UmpScreen.captureScreen's answer, on UmpScreen's thread: the Bitmaps' own bytes (ARGB_8888 is RGBA in
// memory on Android, premultiplied), copied into QImages here — off the GUI thread — and handed over.
extern "C" JNIEXPORT void JNICALL
Java_org_umediaplus_UmpScreen_nativeShot(JNIEnv *env, jclass, jbyteArray ui, jint uiWidth, jint uiHeight,
                                         jstring uiError, jbyteArray video, jint videoWidth, jint videoHeight,
                                         jstring videoError)
{
    Haiku *h = s_haiku.data();
    if (!h || !env) return;
    auto str = [env](jstring j) {
        if (!j) return QString();
        const char *u = env->GetStringUTFChars(j, nullptr);
        const QString s = u ? QString::fromUtf8(u) : QString();
        if (u) env->ReleaseStringUTFChars(j, u);
        return s;
    };
    // The video plane is opaque: its alpha byte is ignored (as the JPEG it used to travel as did).
    auto image = [env](jbyteArray a, jint w, jint hgt, QImage::Format format) {
        if (!a || w <= 0 || hgt <= 0) return QImage();
        const jsize n = env->GetArrayLength(a);
        const qsizetype row = qsizetype(w) * 4;
        const qsizetype stride = qsizetype(n) / hgt;   // the Bitmap's row bytes
        if (stride < row) return QImage();
        QImage img(int(w), int(hgt), format);
        if (img.isNull()) return QImage();
        for (int y = 0; y < int(hgt); ++y)
            env->GetByteArrayRegion(a, jsize(y * stride), jsize(row), reinterpret_cast<jbyte *>(img.scanLine(y)));
        return img;
    };
    const QImage uiImg = image(ui, uiWidth, uiHeight, QImage::Format_RGBA8888_Premultiplied);
    const QImage videoImg = image(video, videoWidth, videoHeight, QImage::Format_RGBX8888);
    QString ue = str(uiError), ve = str(videoError);
    if (ui && uiImg.isNull() && ue.isEmpty())
        ue = QStringLiteral("unusable pixels %1x%2").arg(uiWidth).arg(uiHeight);
    if (video && videoImg.isNull() && ve.isEmpty())
        ve = QStringLiteral("unusable pixels %1x%2").arg(videoWidth).arg(videoHeight);
    QMetaObject::invokeMethod(h, [h, uiImg, ue, videoImg, ve] { h->onShot(uiImg, ue, videoImg, ve); },
                              Qt::QueuedConnection);
}

// Трой Ear (UmpVoiceLink's reader thread): one PC → TV message, its JSON copied out here.
extern "C" JNIEXPORT void JNICALL
Java_org_umediaplus_UmpVoiceLink_nativeEar(JNIEnv *env, jclass, jint type, jstring json)
{
    Haiku *h = s_haiku.data();
    if (!h || !env) return;
    QString s;
    if (json) {   // UTF-16 straight across: "modified UTF-8" would mangle anything outside the BMP
        const jsize n = env->GetStringLength(json);
        if (const jchar *c = env->GetStringChars(json, nullptr)) {
            s = QString(reinterpret_cast<const QChar *>(c), int(n));
            env->ReleaseStringChars(json, c);
        }
    }
    const int t = int(type);
    QMetaObject::invokeMethod(h, [h, t, s] { h->onEar(t, s); }, Qt::QueuedConnection);
}

// The remote's voice key (UmpKeys.java, on the Android main thread).
extern "C" JNIEXPORT void JNICALL
Java_org_umediaplus_UmpKeys_nativePtt(JNIEnv *, jclass, jint state, jint heldMs, jint keyCode)
{
    Haiku *h = s_haiku.data();
    if (!h) return;
    const int st = int(state), held = int(heldMs), code = int(keyCode);
    QMetaObject::invokeMethod(h, [h, st, held, code] { h->onPtt(st, held, code); }, Qt::QueuedConnection);
}

extern "C" JNIEXPORT void JNICALL
Java_org_umediaplus_UmpVoiceLink_nativeLink(JNIEnv *, jclass, jboolean up)
{
    Haiku *h = s_haiku.data();
    if (!h) return;
    const bool on = up;
    QMetaObject::invokeMethod(h, [h, on] { h->onLink(on); }, Qt::QueuedConnection);
}
#endif

namespace {

constexpr int kWindowMs = 10000;
// After the name alone: «Трой» … a pause to think … the command. 10 s proved too short.
constexpr int kWakeWindowMs = 15000;
// Without the wake word a phrase in the window counts only if it is short — an answer («в зале»,
// «да, пробуй»), not the room talking: on the first evening a 20-word conversation went to Claude.
// After a question of his, a phrase without the name counts as the answer only if it is this short
// («в зале», «да, пробуй»). Was 6 until 16.10.2026: «я тоже просто голодная как бы» got through.
constexpr int kWindowMaxWords = 4;
// After any answer of his the conversation may go on without the name (the owner, 23.10.2026: «после ответа
// ты должен секунд десять послушать»): 15 s from the END of his voice, plus the 700 ms the mic stays muted
// after it (UmpListener.say). Was 10 s until 04.11.2026: replies came after a pause to think and were lost
// (the owner: «продолжение диалога сделай более частым явлением даже если будут ложные срабатывания»).
// Without Ear (no voice check) a follow-up may be this long while no film plays.
constexpr int kFollowMs = 15000 + 700;
constexpr int kFollowMaxWords = 12;
// Listening after an answer over a video: the answer folds away after this, the spark and «слушаю» stay (APK 93).
constexpr int kFoldMs = 3000;
// What Claude is told about such a follow-up, and what it answers when the phrase was not for him.
// A reply on his topic is for him (01.11.2026: «прям как собака получается», «а собаке не надо объяснять»,
// «ничего не поняла» after his answers all got «не мне», the owner: «слушал слушал и забил»).
// (No brackets inside the note: Ear strips such prefixes with [^()]*.)
const char *const kNotMeAsk = "(Сказано без имени «Трой» сразу после твоего ответа. Если это продолжение разговора "
                              "с тобой — возражение, уточнение, сравнение, «не понял» или вопрос по теме, — ответь "
                              "по сути. Если это сказано не тебе — людям в комнате, по телефону, или это реплика "
                              "из фильма, — ответь ровно «не мне» и больше ничего.) ";
// Claude's «Не мне.» / «(не мне)» / «не мне»: the whole answer is those two words.
bool notForMe(const QString &speech)
{
    QString s = speech.toLower();
    s.remove(QRegularExpression(QStringLiteral("[^\\p{L}]")));
    return s == QStringLiteral("немне");
}
// How long a Claude conversation goes on after his last answer. HA keeps it as long only with
// chat_session_timeout: 30 in its configuration (its own default is 5 min; a question again after 16 min
// got the same answer word for word, 01.11.2026).
constexpr qint64 kConversationMs = 30 * 60 * 1000;
// What Claude is told while the TV is in kids mode (docs/27-kids-mode.md, stage 5): a pre-school child may be the
// one asking. Leaving the mode is the TV's own business (VoiceKids: a grown-up's voice Ear knows, or the PIN) —
// Claude has no way to it, and is told not to look for one. (No brackets inside: see kNotMeAsk.)
const char *const kKidsNote = "(На телевизоре детский режим: спрашивать может ребёнок-дошкольник. Отвечай коротко, "
                              "просто и по-доброму, без страшного и взрослого. Детский режим не выключай и взрослое "
                              "не включай: это делают только взрослые, по PIN или голосом, который узнаёт "
                              "телевизор.) ";

const char *const kHaUrl = "";
// A request Haiku::request never sent (no token): failed and finished from the start, nothing to read.
class RefusedReply : public QNetworkReply
{
public:
    RefusedReply(const QUrl &url, QObject *parent) : QNetworkReply(parent)
    {
        setUrl(url);
        setError(QNetworkReply::AuthenticationRequiredError, QStringLiteral("no Home Assistant token (haiku/token)"));
        setFinished(true);
        QNetworkReply::open(QIODevice::ReadOnly);
    }
    void abort() override {}

protected:
    qint64 readData(char *, qint64) override { return -1; }
};
// A connect on the LAN that has not happened in this long is a dead or firewalled host.
constexpr int kBreakerConnectMs = 1500;
constexpr qint64 kBreakerMs = 60 * 1000;
// A phrase that ended this shortly before the link went down may never get Ear's verdict: HA STT gets it.
// A silent loss is noticed 3-3.5 s after the last frame from the PC (UmpVoiceLink.DEAD_MS + a read timeout):
// 2 s dropped exactly the phrases that needed it.
constexpr qint64 kFallbackMs = 5000;
// Claude is told who speaks only when Ear is this sure of the voice (design §3: "identified").
constexpr double kSpeakerSure = 0.9;
// A tentative WAKE this sure lights the card fully at once (earWake; the firm one still does the rest).
constexpr double kStrongTentativeP = 0.98;   // = Ear's th.p_strong
// Something simply done (UmpGlyph): a glance at the glyph alone; a little longer with a line to read; the
// volume in between (often «ещё», «ещё»); a scene of the house a few seconds plus its line's reading time.
constexpr int kGlyphMs = 1900;
constexpr int kGlyphLineMs = 3200;
constexpr int kVolumeMs = 2200;
constexpr int kSceneMs = 3600;
// Flags shared with UmpTroy.update on Android.
constexpr int kTroyTentative = 1;
constexpr int kTroyLive = 2;
// «ещё» repeats a player step this recent; «стоп» this soon after his voice was cut off was for him.
constexpr qint64 kAgainMs = 2 * 60 * 1000;
constexpr qint64 kCutMs = 10000;
// Claude's pictures for an answer: the PC's frames are all done in 5–12 s; the fast poll stops at this at the latest.
constexpr int kArtMs = 30000;
// After «Трой» the card stays «Слушаю» while the microphone still hears him, up to this long from the name: a long
// phrase ends at its pause, not at the 15 s of the card (26.10.2026: «слушаешь максимум секунд десять-пятнадцать»).
constexpr qint64 kListenMaxMs = 90 * 1000;

bool micHearing()
{
#if defined(Q_OS_ANDROID)
    const bool h = QJniObject::callStaticMethod<jboolean>("org/umediaplus/UmpListener", "hearing", "()Z");
    QJniEnvironment().checkAndClearExceptions();
    return h;
#else
    return false;
#endif
}

// CONTRACT §7 message types.
enum EarMsg { EarCtx = 3, EarFeedback = 4, EarEnroll = 5, EarLiveControl = 7,
              EarHelloAck = 65, EarWake = 66, EarWakeCancel = 67, EarCommand = 68, EarEnrollState = 69,
              EarPong = 70, EarSay = 71, EarLiveState = 72, EarLiveVisual = 74 };

qint64 nowMs() { return QDateTime::currentMSecsSinceEpoch(); }

// Lower case, «ё» → «е», everything that is not a letter or a digit → one space.
QString normalize(const QString &s)
{
    QString t = s.toLower();
    t.replace(QChar(0x0451), QChar(0x0435));
    t.replace(QRegularExpression(QStringLiteral("[^\\p{L}\\p{N}]+")), QStringLiteral(" "));
    return t.simplified();
}

int levenshtein(const QString &a, const QString &b)
{
    QVector<int> prev(b.size() + 1), cur(b.size() + 1);
    for (int j = 0; j <= b.size(); ++j) prev[j] = j;
    for (int i = 1; i <= a.size(); ++i) {
        cur[0] = i;
        for (int j = 1; j <= b.size(); ++j)
            cur[j] = std::min({prev[j] + 1, cur[j - 1] + 1, prev[j - 1] + (a[i - 1] == b[j - 1] ? 0 : 1)});
        std::swap(prev, cur);
    }
    return prev[b.size()];
}

QByteArray wav(const QByteArray &pcm, int rate)
{
    QByteArray h(44, 0);
    auto put32 = [&](int at, quint32 v) { qToLittleEndian<quint32>(v, h.data() + at); };
    auto put16 = [&](int at, quint16 v) { qToLittleEndian<quint16>(v, h.data() + at); };
    memcpy(h.data(), "RIFF", 4);
    put32(4, quint32(36 + pcm.size()));
    memcpy(h.data() + 8, "WAVEfmt ", 8);
    put32(16, 16);
    put16(20, 1);                      // PCM
    put16(22, 1);                      // mono
    put32(24, quint32(rate));
    put32(28, quint32(rate * 2));
    put16(32, 2);
    put16(34, 16);
    memcpy(h.data() + 36, "data", 4);
    put32(40, quint32(pcm.size()));
    return h + pcm;
}

QJsonObject replyJson(QNetworkReply *r)
{
    return QJsonDocument::fromJson(r->readAll()).object();
}

// The same server, however it is written («http://h:8123» = «http://h:8123/»; the scheme's default port).
bool sameServer(const QString &a, const QString &b)
{
    const QUrl ua(a.trimmed()), ub(b.trimmed());
    if (!ua.isValid() || !ub.isValid() || ua.host().isEmpty() || ub.host().isEmpty())
        return a.trimmed().remove(QRegularExpression(QStringLiteral("/+$"))) == b.trimmed().remove(QRegularExpression(QStringLiteral("/+$")));
    const auto port = [](const QUrl &u) { return u.port(u.scheme().toLower() == QLatin1String("https") ? 443 : 80); };
    return ua.scheme().toLower() == ub.scheme().toLower() && ua.host().toLower() == ub.host().toLower() && port(ua) == port(ub);
}

// How a word sounds rather than how the recognizer spelled it: voiced consonants as their voiceless
// pairs (д→т, з→с …), о/я as а, е/э/ы/й as и, ю as у, soft and hard signs dropped, doubles collapsed.
// «трой», «трои», «дрой», «трое» are then all «траи»; «трон», «строй», «тройка» one step away.
QString phonetic(const QString &s)
{
    QString out;
    for (QChar c : s) {
        switch (c.unicode()) {
        case 0x0434: c = QChar(0x0442); break;            // д → т
        case 0x0431: c = QChar(0x043F); break;            // б → п
        case 0x0433: c = QChar(0x043A); break;            // г → к
        case 0x0437: c = QChar(0x0441); break;            // з → с
        case 0x0432: c = QChar(0x0444); break;            // в → ф
        case 0x0436: c = QChar(0x0448); break;            // ж → ш
        case 0x043E: case 0x044F: c = QChar(0x0430); break;                              // о, я → а
        case 0x0435: case 0x044D: case 0x044B: case 0x0439: c = QChar(0x0438); break;  // е, э, ы, й → и
        case 0x044E: c = QChar(0x0443); break;            // ю → у
        case 0x044C: case 0x044A: continue;               // ь, ъ
        default: break;
        }
        if (!out.isEmpty() && out.back() == c) continue;
        out += c;
    }
    return out;
}

// One sound off «трой» and common in everyday speech: these never wake him. The list grew from the
// first day of the phonetic match (16.10.2026: «дай», «двое», «рай», «край» … woke him in plain talk).
bool commonLookAlike(const QString &w)
{
    static const QStringList words = {
        QStringLiteral("твой"), QStringLiteral("твоя"), QStringLiteral("твои"), QStringLiteral("твою"), QStringLiteral("твое"),
        QStringLiteral("свой"), QStringLiteral("своя"), QStringLiteral("свои"), QStringLiteral("свою"), QStringLiteral("свое"),
        QStringLiteral("той"), QStringLiteral("тои"), QStringLiteral("три"), QStringLiteral("то"), QStringLiteral("так"),
        QStringLiteral("дай"), QStringLiteral("тай"), QStringLiteral("двое"), QStringLiteral("рай"), QStringLiteral("край"),
        QStringLiteral("краю"), QStringLiteral("крой"), QStringLiteral("крою"), QStringLiteral("рою"), QStringLiteral("рои"),
        QStringLiteral("трах"), QStringLiteral("трап"), QStringLiteral("дрожь"), QStringLiteral("шай"), QStringLiteral("шаи")};
    return words.contains(w);
}

// Temperatures as words for the voice: «плюс двенадцать», «минус три», «ноль».
QString tempWords(double v)
{
    static const char *ones[] = {"ноль", "один", "два", "три", "четыре", "пять", "шесть", "семь", "восемь", "девять",
                                 "десять", "одиннадцать", "двенадцать", "тринадцать", "четырнадцать", "пятнадцать",
                                 "шестнадцать", "семнадцать", "восемнадцать", "девятнадцать"};
    static const char *tens[] = {"", "", "двадцать", "тридцать", "сорок", "пятьдесят"};
    const int n = qRound(v), a = std::min(59, std::abs(n));
    QString w = a < 20 ? QString::fromUtf8(ones[a])
                       : QString::fromUtf8(tens[a / 10]) + (a % 10 ? QStringLiteral(" ") + QString::fromUtf8(ones[a % 10]) : QString());
    return n == 0 ? w : (n > 0 ? QStringLiteral("плюс ") : QStringLiteral("минус ")) + w;
}

QString conditionText(const QString &c)
{
    static const QHash<QString, QString> t = {
        {QStringLiteral("clear-night"), QStringLiteral("ясно")}, {QStringLiteral("sunny"), QStringLiteral("ясно")},
        {QStringLiteral("partlycloudy"), QStringLiteral("переменная облачность")}, {QStringLiteral("cloudy"), QStringLiteral("облачно")},
        {QStringLiteral("fog"), QStringLiteral("туман")}, {QStringLiteral("rainy"), QStringLiteral("дождь")},
        {QStringLiteral("pouring"), QStringLiteral("ливень")}, {QStringLiteral("lightning"), QStringLiteral("гроза")},
        {QStringLiteral("lightning-rainy"), QStringLiteral("гроза с дождём")}, {QStringLiteral("snowy"), QStringLiteral("снег")},
        {QStringLiteral("snowy-rainy"), QStringLiteral("мокрый снег")}, {QStringLiteral("hail"), QStringLiteral("град")},
        {QStringLiteral("windy"), QStringLiteral("ветрено")}, {QStringLiteral("windy-variant"), QStringLiteral("ветрено и облачно")},
        {QStringLiteral("exceptional"), QStringLiteral("необычная погода")}};
    return t.value(c, c);
}

QString conditionEmoji(const QString &c, bool night)
{
    if (c == QStringLiteral("sunny") || c == QStringLiteral("clear-night")) return night ? QStringLiteral("🌙") : QStringLiteral("☀️");
    if (c == QStringLiteral("partlycloudy")) return night ? QStringLiteral("☁️") : QStringLiteral("⛅");
    if (c == QStringLiteral("cloudy")) return QStringLiteral("☁️");
    if (c == QStringLiteral("fog")) return QStringLiteral("🌫️");
    if (c == QStringLiteral("rainy") || c == QStringLiteral("pouring")) return QStringLiteral("🌧️");
    if (c == QStringLiteral("lightning")) return QStringLiteral("🌩️");
    if (c == QStringLiteral("lightning-rainy")) return QStringLiteral("⛈️");
    if (c == QStringLiteral("snowy") || c == QStringLiteral("snowy-rainy") || c == QStringLiteral("hail")) return QStringLiteral("🌨️");
    if (c.startsWith(QStringLiteral("windy"))) return QStringLiteral("💨");
    return QStringLiteral("🌡️");
}

bool wet(const QString &c)
{
    return c == QStringLiteral("rainy") || c == QStringLiteral("pouring") || c == QStringLiteral("lightning-rainy")
        || c.startsWith(QStringLiteral("snowy")) || c == QStringLiteral("hail");
}

// ---- The weather screen (APK 83, the owner 28.10.2026: «погоду на неделю, на месяц … на весь экран по дням») ----

// «на неделю», «на месяц», «на выходные», «на десять дней», «послезавтра», «по дням», «открой погоду»: the screen
// (see Haiku::WxAsk). 0 — the card as before. Numbers as words or digits.
int forecastSpan(const QString &command, int *sel, int *selN)
{
    *sel = -1;
    *selN = 0;
    static const QHash<QString, int> nums = {
        {QStringLiteral("два"), 2}, {QStringLiteral("две"), 2}, {QStringLiteral("три"), 3}, {QStringLiteral("четыре"), 4},
        {QStringLiteral("пять"), 5}, {QStringLiteral("шесть"), 6}, {QStringLiteral("семь"), 7}, {QStringLiteral("восемь"), 8},
        {QStringLiteral("девять"), 9}, {QStringLiteral("десять"), 10}, {QStringLiteral("четырнадцать"), 14},
        {QStringLiteral("пятнадцать"), 15}, {QStringLiteral("двадцать"), 20}, {QStringLiteral("тридцать"), 30}};
    static const QStringList dayWords = {QStringLiteral("дней"), QStringLiteral("дня"), QStringLiteral("дни"),
                                         QStringLiteral("денька"), QStringLiteral("деньков")};
    int n = 0;
    bool week = false, month = false, days = false, sat = false, sun = false, weekend = false;
    bool after = false, byDays = false, open = false;
    for (const QString &w : normalize(command).split(QLatin1Char(' '), Qt::SkipEmptyParts)) {
        bool isNum = false;
        const int d = w.toInt(&isNum);
        if (isNum && d > 0) n = d;
        else if (nums.contains(w)) n = nums.value(w);
        if (w.startsWith(QStringLiteral("недел"))) week = true;
        else if (w.startsWith(QStringLiteral("месяц"))) month = true;
        else if (dayWords.contains(w)) days = true;
        else if (w.startsWith(QStringLiteral("выходн"))) weekend = true;
        else if (w.startsWith(QStringLiteral("суббот"))) sat = true;
        else if (w.startsWith(QStringLiteral("воскресен"))) sun = true;
        else if (w == QLatin1String("послезавтра")) after = true;
        else if (w == QLatin1String("дням")) byDays = true;
        else if (w == QLatin1String("открой")) open = true;
    }
    // Exactly the days asked for (APK 93; it was 7 / 14 / 30): 31.10.2026 «погода на десять дней» got the month on
    // screen and the month's trend in the voice four times running — «хотели на десять дней, а он сказал на месяц».
    if (month) return 30;
    if (week) return std::min(30, 7 * std::max(1, n));          // «на две недели» = 14
    if (days && n > 0) return std::min(30, n);
    const int dow = QDate::currentDate().dayOfWeek();             // 1 = Monday … 7 = Sunday
    if (weekend || sat || sun) {
        const int toSat = (6 - dow + 7) % 7, toSun = (7 - dow) % 7;
        if (sun && !sat && !weekend) { *sel = toSun; *selN = 1; }
        else if (sat && !sun && !weekend) { *sel = toSat; *selN = 1; }
        else if (dow == 7) { *sel = 0; *selN = 1; }               // Sunday: the weekend is today
        else { *sel = toSat; *selN = 2; }
        return 7;
    }
    if (after) { *sel = 2; *selN = 1; return 7; }
    if (byDays || open) return 7;
    return 0;
}

// A day the voice calls wet: a wet condition with something falling (drizzle of 0.2 mm is not «дождь»), or likely.
bool wetDay(const QVariantMap &d)
{
    const double pr = d.value(QStringLiteral("precip")).toDouble();
    return (wet(d.value(QStringLiteral("cond")).toString()) && (pr < 0 || pr >= 0.5))
        || d.value(QStringLiteral("prob")).toInt() >= 60;
}
bool snowDay(const QVariantMap &d)
{
    return d.value(QStringLiteral("cond")).toString().startsWith(QStringLiteral("snowy"))
        || (wet(d.value(QStringLiteral("cond")).toString()) && d.value(QStringLiteral("hi")).toInt() <= 1);
}

// «сегодня», «завтра», «в пятницу» (acc) / «пятница».
QString dayWord(const QVariantMap &d, int index, bool acc)
{
    static const char *nom[] = {"", "понедельник", "вторник", "среда", "четверг", "пятница", "суббота", "воскресенье"};
    static const char *in[] = {"", "в понедельник", "во вторник", "в среду", "в четверг", "в пятницу", "в субботу", "в воскресенье"};
    if (index == 0) return QStringLiteral("сегодня");
    if (index == 1) return QStringLiteral("завтра");
    const int w = QDate::fromString(d.value(QStringLiteral("date")).toString(), Qt::ISODate).dayOfWeek();
    if (w < 1 || w > 7) return QString();
    return QString::fromUtf8(acc ? in[w] : nom[w]);
}

QString capFirst(QString s)
{
    if (!s.isEmpty()) s[0] = s[0].toUpper();
    return s;
}

// «в пятницу и в субботу», «в среду, в четверг и в субботу».
QString joinDays(const QStringList &l)
{
    if (l.size() <= 1) return l.value(0);
    return QStringList(l.mid(0, l.size() - 1)).join(QStringLiteral(", ")) + QStringLiteral(" и ") + l.last();
}

// The voice's few sentences for the screen: the asked days (the weekend, «послезавтра»), or the week — its warmest
// and coldest day, a frost at night, the wet days — and for a longer view where it goes after the week.
QString forecastSpeech(const QVariantList &days, int span, int sel, int selN)
{
    if (days.isEmpty()) return QStringLiteral("Прогноза сейчас нет.");
    QStringList out;
    if (sel >= 0 && sel < days.size()) {
        for (int i = sel; i < std::min<int>(int(days.size()), sel + std::max(1, selN)); ++i) {
            const QVariantMap d = days.at(i).toMap();
            QString s = QStringLiteral("%1 днём %2, ночью %3, %4.")
                            .arg(capFirst(dayWord(d, i, i >= 2)), tempWords(d.value(QStringLiteral("hi")).toDouble()),
                                 tempWords(d.value(QStringLiteral("lo")).toDouble()), d.value(QStringLiteral("text")).toString());
            if (wetDay(d) && !wet(d.value(QStringLiteral("cond")).toString()))
                s += snowDay(d) ? QStringLiteral(" Возможен снег.") : QStringLiteral(" Возможен дождь.");
            out << s;
        }
        return out.join(QLatin1Char(' '));
    }
    const int wk = std::min<int>(7, int(days.size()));
    int iMax = 0, iMin = 0, iFrost = -1;
    for (int i = 0; i < wk; ++i) {
        const QVariantMap d = days.at(i).toMap();
        if (d.value(QStringLiteral("hi")).toInt() > days.at(iMax).toMap().value(QStringLiteral("hi")).toInt()) iMax = i;
        if (d.value(QStringLiteral("hi")).toInt() < days.at(iMin).toMap().value(QStringLiteral("hi")).toInt()) iMin = i;
        const int lo = d.value(QStringLiteral("lo")).toInt();
        if (lo <= 0 && (iFrost < 0 || lo < days.at(iFrost).toMap().value(QStringLiteral("lo")).toInt())) iFrost = i;
    }
    const QVariantMap dMax = days.at(iMax).toMap(), dMin = days.at(iMin).toMap();
    const int hiMax = dMax.value(QStringLiteral("hi")).toInt(), hiMin = dMin.value(QStringLiteral("hi")).toInt();
    if (hiMax - hiMin < 2)
        out << QStringLiteral("%1 днём около %2.").arg(wk >= 7 ? QStringLiteral("Всю неделю") : QStringLiteral("Все эти дни"),
                                                       tempWords(hiMax));
    else
        out << QStringLiteral("Теплее всего %1, %2; холоднее всего %3, %4.")
                   .arg(dayWord(dMax, iMax, true), tempWords(hiMax), dayWord(dMin, iMin, true), tempWords(hiMin));
    if (iFrost >= 0)
        out << QStringLiteral("Заморозки: ночью %1 %2.").arg(dayWord(days.at(iFrost).toMap(), iFrost, true),
                                                     tempWords(days.at(iFrost).toMap().value(QStringLiteral("lo")).toDouble()));
    QStringList wetNames;
    bool rain = false, snow = false;
    for (int i = 0; i < wk; ++i) {
        const QVariantMap d = days.at(i).toMap();
        if (!wetDay(d)) continue;
        wetNames << dayWord(d, i, true);
        (snowDay(d) ? snow : rain) = true;
    }
    if (wetNames.isEmpty()) out << QStringLiteral("Без осадков.");
    else if (wetNames.size() >= 5) out << QStringLiteral("Осадки почти каждый день.");
    else out << QStringLiteral("%1 %2.").arg(rain && snow ? QStringLiteral("Осадки") : snow ? QStringLiteral("Снег") : QStringLiteral("Дождь"),
                                             joinDays(wetNames));
    if (span > 7) {
        if (days.size() <= 7) {
            out << QStringLiteral("Дальше прогноза пока нет.");
        } else {
            double weekHi = 0, restHi = 0, restLo = 0;
            for (int i = 0; i < wk; ++i) weekHi += days.at(i).toMap().value(QStringLiteral("hi")).toDouble();
            weekHi /= wk;
            const int n = int(days.size()) - wk;
            for (int i = wk; i < int(days.size()); ++i) {
                restHi += days.at(i).toMap().value(QStringLiteral("hi")).toDouble();
                restLo += days.at(i).toMap().value(QStringLiteral("lo")).toDouble();
            }
            restHi /= n;
            restLo /= n;
            const QString trend = restHi < weekHi - 2 ? QStringLiteral("Потом холодает")
                                : restHi > weekHi + 2 ? QStringLiteral("Потом теплеет") : QStringLiteral("Потом примерно так же");
            out << QStringLiteral("%1: в среднем днём %2, ночью %3.").arg(trend, tempWords(restHi), tempWords(restLo));
            // the first snow after this week, when the week has none
            if (!snow)
                for (int i = wk; i < int(days.size()); ++i) {
                    const QVariantMap d = days.at(i).toMap();
                    if (!(wetDay(d) && snowDay(d))) continue;
                    const QDate at = QDate::fromString(d.value(QStringLiteral("date")).toString(), Qt::ISODate);
                    const QString part = at.day() <= 10 ? QStringLiteral("в начале") : at.day() <= 20 ? QStringLiteral("в середине")
                                                                                                       : QStringLiteral("в конце");
                    out << QStringLiteral("Первый снег — %1 %2.").arg(part, d.value(QStringLiteral("mon")).toString());
                    break;
                }
        }
    }
    return out.join(QLatin1Char(' '));
}

} // namespace

Haiku::Haiku(QObject *parent) : QObject(parent)
{
    s_haiku = this;
    // Verification hook (desktop, no HA token): UMP_WEATHER_HA=<json {state, hourly, daily, lat, lon}> — Home
    // Assistant's answers saved beforehand — opens the weather screen from them and the gateway's month, silently.
    // UMP_WEATHER_SPAN=<days, 1–30> (7), UMP_WEATHER_SEL=<day from today>.
    if (const QString f = qEnvironmentVariable("UMP_WEATHER_HA"); !f.isEmpty())
        QTimer::singleShot(1500, this, [this, f] {
            QFile in(f);
            if (!in.open(QIODevice::ReadOnly)) { UmpDebug::note(QStringLiteral("HAIKU weather hook: cannot read ") + f); return; }
            const QJsonObject o = QJsonDocument::fromJson(in.readAll()).object();
            if (o.value(QStringLiteral("lat")).isDouble()) {
                m_homeLat = o.value(QStringLiteral("lat")).toDouble();
                m_homeLon = o.value(QStringLiteral("lon")).toDouble();
                m_homeKnown = true;
            }
            WxAsk ask;
            ask.span = qEnvironmentVariableIntValue("UMP_WEATHER_SPAN") > 0 ? qEnvironmentVariableIntValue("UMP_WEATHER_SPAN") : 7;
            bool ok = false;
            ask.sel = qEnvironmentVariable("UMP_WEATHER_SEL").toInt(&ok);
            if (!ok) ask.sel = -1;
            ask.selN = ask.sel >= 0 ? 1 : 0;
            ask.silent = true;
            ask.say = false;
            weatherLong(o.value(QStringLiteral("state")).toObject(), o.value(QStringLiteral("hourly")).toArray(),
                        o.value(QStringLiteral("daily")).toArray(), ask, -1, QDateTime::currentMSecsSinceEpoch());
        });
    m_bubbleTimer.setSingleShot(true);
    connect(&m_bubbleTimer, &QTimer::timeout, this, [this] {
        m_bubble.clear();
        m_kind.clear();
        emit bubbleChanged();
    });
    m_window.setSingleShot(true);
    m_window.setInterval(kWindowMs);
    // The window closing by itself is a dialog change Ear must hear about (CTX). Keep the window alive
    // while the user is still speaking into a «Слушаю» card (same kListenMaxMs cap as m_phaseTimer), so a
    // >15 s monologue after bare «Трой» or an answer is never dropped mid-sentence; when the window does close
    // for good, drop any window-only «Слушаю» card too so the UI never promises listening with a dead window.
    connect(&m_window, &QTimer::timeout, this, [this] {
        if (!m_windowQuick && m_phase == QLatin1String("listen") && m_wakeAt > 0
                && nowMs() - m_wakeAt < kListenMaxMs && micHearing()) {
            m_window.start(2000);
            m_windowUntil = nowMs() + 2000;
            markCtx();
            return;
        }
        m_windowUtt.clear();
        markCtx();
        if (m_phase == QLatin1String("listen") && m_wakeUtt.isEmpty() && !m_liveVoice) {
            if (!m_houseNext.isEmpty()) { const QVariantMap next = m_houseNext; m_houseNext.clear(); showHouse(next); return; }
            if (!m_sticky.isEmpty() && !m_stickyUp) { showHouse(m_sticky); return; }
            setPhase(QString());
            return;
        }
        const bool free = m_phase.isEmpty() || m_phase == QLatin1String("done");
        if (free && !m_houseNext.isEmpty()) { const QVariantMap next = m_houseNext; m_houseNext.clear(); showHouse(next); }
        else if (free && !m_sticky.isEmpty() && !m_stickyUp) showHouse(m_sticky);
    });
    m_pttWait.setSingleShot(true);
    // Ear sent nothing for the held key (too little heard, or it is gone): the card goes quietly.
    connect(&m_pttWait, &QTimer::timeout, this, [this] {
        if (m_wakeUtt == QLatin1String("ptt") && m_phase == QLatin1String("listen")) {
            UmpDebug::note(QStringLiteral("HAIKU ptt: no command from Ear — the card goes"));
            setPhase(QStringLiteral("cancel"), 900);
        }
    });
    m_ctxTimer.setSingleShot(true);
    m_ctxTimer.setInterval(0);       // several changes in one event-loop pass → one CTX
    connect(&m_ctxTimer, &QTimer::timeout, this, [this] { sendCtx(); });
    m_phaseTimer.setSingleShot(true);
    connect(&m_phaseTimer, &QTimer::timeout, this, [this] {
        // A tentative wake Ear neither confirmed nor took back goes as quietly as a cancelled one.
        if (m_wakeTentative && m_phase == QLatin1String("listen")) { m_wakeTentative = false; setPhase(QStringLiteral("cancel"), 900); return; }
        if (m_phase == QLatin1String("listen") && m_wakeAt > 0 && nowMs() - m_wakeAt < kListenMaxMs && micHearing()) {
            m_phaseTimer.start(2000);      // he is still talking: the verdict comes at his pause
            return;
        }
        // The card is done: the house's card that waited for it, or the sticky one (a leak) back again.
        if (!m_houseNext.isEmpty() && !m_window.isActive()) {
            const QVariantMap next = m_houseNext;
            m_houseNext.clear();
            showHouse(next);
            return;
        }
        if (!m_sticky.isEmpty() && !m_stickyUp && !m_window.isActive()) { showHouse(m_sticky); return; }
        setPhase(QString());
    });
    m_probe.setInterval(15000);
    connect(&m_probe, &QTimer::timeout, this, [this] { probeLink(); });
    m_artTimer.setSingleShot(true);
    connect(&m_artTimer, &QTimer::timeout, this, [this] { emit artActiveChanged(); });
    QCoreApplication::instance()->installEventFilter(this);
    if (auto *app = qobject_cast<QGuiApplication *>(QCoreApplication::instance()))
        connect(app, &QGuiApplication::applicationStateChanged, this, [this] { sync(); });
    QTimer::singleShot(1500, this, [this] { sync(); pushKeys(); });   // after the window is up
}

Haiku::~Haiku()
{
#if defined(Q_OS_ANDROID)
    QJniObject::callStaticMethod<void>("org/umediaplus/UmpVoiceLink", "stop", "()V");
    QJniObject::callStaticMethod<void>("org/umediaplus/UmpListener", "stop", "()V");
    QJniEnvironment().checkAndClearExceptions();
#endif
}

QStringList Haiku::wakeWords() const
{
    // «haiku/wake»: one word or several, comma-separated («трой,трои»). The first one is the name.
    QStringList out;
    for (const QString &part : setting("wake", QStringLiteral("трой")).split(QLatin1Char(',')))
        if (const QString n = normalize(part); !n.isEmpty()) out << n;
    if (out.isEmpty()) out << QStringLiteral("трой");
    return out;
}

QString Haiku::name() const
{
    const QString w = wakeWords().first();
    return w.left(1).toUpper() + w.mid(1);
}

QString Haiku::setting(const char *key, const QString &def) const
{
    const QString v = QSettings().value(QStringLiteral("haiku/") + QLatin1String(key)).toString();
    return v.isEmpty() ? def : v;
}

bool Haiku::enabled() const
{
    return QSettings().value(QStringLiteral("haiku/enabled"), false).toBool();
}

void Haiku::setFilmMuted(bool muted)
{
    if (m_filmMuted == muted) return;
    m_filmMuted = muted; sync(); emit changed();
}

QString Haiku::micCheckStatus() const
{
    return tr("Микрофон ТВ %1  ·  Ear %2  ·  карточка %3")
        .arg(m_checkMic ? "✓" : "—", m_checkEar ? "✓" : "—", m_checkCard ? "✓" : "—");
}
void Haiku::startMicCheck()
{
    const int generation = ++m_checkGeneration;
    m_checkActive = true; m_checkMic = m_checkEar = m_checkCard = false;
    m_permAsked = false;
    sync(); syncLink(); emit micCheckChanged();
    QTimer::singleShot(20000,this,[this,generation] { if (m_checkGeneration == generation) stopMicCheck(); });
}
void Haiku::stopMicCheck()
{
    if (!m_checkActive) return;
    m_checkActive = false; ++m_checkGeneration; sync(); syncLink(); emit micCheckChanged();
}
void Haiku::observeMicCard(QQuickItem *card)
{
    if (!m_checkActive || !m_checkEar || !card || !card->isVisible() || !card->window()) return;
    const auto generation=m_checkGeneration;
    auto *win=card->window();
    connect(win,&QQuickWindow::frameSwapped,this,[this,generation] {
        if (m_checkGeneration != generation || !m_checkActive) return;
        m_checkCard=true;
        UmpDebug::mark(QStringLiteral("mic-check card-presented"));
        stopMicCheck();
    },Qt::SingleShotConnection);
    win->requestUpdate();
}

void Haiku::setEnabled(bool on)
{
    if (on == enabled()) return;
    QSettings().setValue(QStringLiteral("haiku/enabled"), on);
    m_permAsked = false;
    UmpDebug::note(QStringLiteral("HAIKU %1").arg(on ? QStringLiteral("switched on") : QStringLiteral("switched off")));
    sync();
    emit changed();
}

QString Haiku::statusText() const
{
    if (m_filmMuted) return QStringLiteral("Микрофон выключен до конца просмотра");
    if (!enabled()) return QStringLiteral("Выключено");
    if (setting("token", QString()).isEmpty()) return QStringLiteral("Нужен токен Home Assistant — его присылают с ПК");
    if (m_listening) return QStringLiteral("Слушаю: «%1, …»").arg(name());
    if (!m_problem.isEmpty()) return m_problem;
    return QStringLiteral("Включится, когда приложение на экране");
}

void Haiku::configure(const QVariant &arg)
{
    const QVariantMap a = arg.toMap();
    QSettings s;
    // weather/city were read but could not be set; ear/earHost/earPort/haUrl are Трой Ear's (APK 48); hall is the
    // screensaver's living-room climate entity (APK 65); art = "off" stops the pictures for the answers (APK 75).
    static const char *keys[] = {"token", "url", "stt", "agent", "localAgent", "tts", "voice", "ttsLang", "rise", "wake",
                                 "device", "weather", "city", "ear", "earHost", "earPort", "haUrl", "wakeMatch", "hall", "art",
                                 "pttKeys"};
    QStringList set;
    for (const char *k : keys) {
        const QString key = QLatin1String(k);
        if (a.contains(key)) {
            s.setValue(QStringLiteral("haiku/") + key, a.value(key).toString());
            set << key;
        }
    }
    if (a.contains(QStringLiteral("enabled"))) {
        s.setValue(QStringLiteral("haiku/enabled"), a.value(QStringLiteral("enabled")).toBool());
        m_permAsked = false;
        set << QStringLiteral("enabled");
    }
    if (!set.isEmpty()) {
        // Never the values: the token must not end up in tv_debug.log.
        UmpDebug::note(QStringLiteral("HAIKU configured: %1").arg(set.join(QLatin1Char(','))));
        if (set.contains(QStringLiteral("wake")))
            UmpDebug::note(QStringLiteral("HAIKU wake words: %1").arg(wakeWords().join(QLatin1Char(','))));
        if (set.contains(QStringLiteral("wakeMatch")))
            UmpDebug::note(QStringLiteral("HAIKU wake match: %1").arg(setting("wakeMatch", QStringLiteral("strict"))));
        if (set.contains(QStringLiteral("rise")) && m_listening) {
#if defined(Q_OS_ANDROID)
            QJniObject::callStaticMethod<void>("org/umediaplus/UmpListener", "stop", "()V");
            QJniEnvironment().checkAndClearExceptions();
#endif
            m_listening = false;
        }
        if (set.contains(QStringLiteral("url")) || set.contains(QStringLiteral("haUrl"))) m_breakerUntil = 0;
        if (set.contains(QStringLiteral("pttKeys"))) pushKeys();
        sync();
        syncLink();   // ear / earHost / earPort / token: the link follows (sync() returns early when listening)
        if (set.contains(QStringLiteral("ear"))) {
            if (!earDecides()) fallbackPending(QStringLiteral("ear is no longer on"));
            markCtx();
        }
    }
    UmpDebug::note(QStringLiteral("HAIKU status: enabled=%1 token=%2 listening=%3 url=%4 agent=%5 tts=%6/%7 — %8")
                       .arg(enabled() ? QStringLiteral("on") : QStringLiteral("off"),
                            setting("token", QString()).isEmpty() ? QStringLiteral("none") : QStringLiteral("set"),
                            m_listening ? QStringLiteral("yes") : QStringLiteral("no"),
                            setting("url", haUrl()),
                            cloudAgent(),
                            setting("tts", QStringLiteral("tts.silero_tts_wyoming")),
                            setting("voice", QStringLiteral("eugene")), statusText()));
    UmpDebug::note(QStringLiteral("HAIKU ear status: ear=%1 at %2:%3 link=%4 pc-mode=%5 voices=%6 haUrl=%7%8")
                       .arg(earMode(), setting("earHost", QString()),
                            setting("earPort", QStringLiteral("8194")),
                            m_earUp ? QStringLiteral("up") : QStringLiteral("down"),
                            m_earServerMode.isEmpty() ? QStringLiteral("-") : m_earServerMode)
                       .arg(m_voices.size()).arg(haUrl())
                       .arg(nowMs() < m_breakerUntil ? QStringLiteral(" (breaker open: straight to HA)") : QString()));
    emit changed();
}

QString Haiku::earMode() const
{
    const QString m = setting("ear", QStringLiteral("off")).trimmed().toLower();
    return m == QLatin1String("on") || m == QLatin1String("shadow") ? m : QStringLiteral("off");
}

QString Haiku::voices() const
{
    return m_voices.isEmpty() ? QStringLiteral("нет") : m_voices.join(QStringLiteral(", "));
}

QString Haiku::earStatus() const
{
    if (earMode() == QLatin1String("off")) return QStringLiteral("Трой Ear на ПК выключен — включается с ПК");
    if (m_enrolling) return QStringLiteral("Идёт запись голоса · ОК — отменить");
    if (!m_earUp)
        return m_listening ? QStringLiteral("Нет связи с ПК (%1:%2)").arg(setting("earHost", QString()),
                                                                      setting("earPort", QStringLiteral("8194")))
                           : QStringLiteral("Связь с ПК — когда микрофон слушает");
    if (!m_earHealthy) return QStringLiteral("Связь с ПК есть, но Ear не готов — решает ТВ");
    return QStringLiteral("Связь с ПК есть (%1) · ОК — запомнить новый голос")
        .arg(earDecides() ? QStringLiteral("решает ПК") : QStringLiteral("ПК в тени"));
}

// The stream to Ear runs while the microphone does and ear is not "off"; it is restarted when its
// address or the token changes.
void Haiku::syncLink()
{
#if defined(Q_OS_ANDROID)
    const QString token = setting("token", QString());
    const QString host = setting("earHost", QString());
    const int port = setting("earPort", QStringLiteral("8194")).toInt();
    const bool want = m_listening && (m_checkActive || earMode() != QLatin1String("off")) && port > 0 && !host.isEmpty();
    const QString key = want ? host + QLatin1Char(':') + QString::number(port) + QLatin1Char(':') + token : QString();
    if (key == m_linkKey) return;
    m_linkKey = key;
    if (!want) {
        QJniObject::callStaticMethod<void>("org/umediaplus/UmpVoiceLink", "stop", "()V");
        QJniEnvironment().checkAndClearExceptions();
        UmpDebug::note(QStringLiteral("HAIKU ear: stream stopped"));
        return;
    }
    QJniObject::callStaticMethod<void>("org/umediaplus/UmpVoiceLink", "start", "(Ljava/lang/String;ILjava/lang/String;I)V",
                                       QJniObject::fromString(host).object<jstring>(), jint(port),
                                       QJniObject::fromString(token).object<jstring>(), jint(UMP_VERSION_CODE));
    QJniEnvironment().checkAndClearExceptions();
    UmpDebug::note(QStringLiteral("HAIKU ear: streaming the microphone to %1:%2 (ear=%3)").arg(host).arg(port).arg(earMode()));
#endif
}

void Haiku::sync()
{
#if defined(Q_OS_ANDROID)
    const bool active = QGuiApplication::applicationState() == Qt::ApplicationActive;
    const bool want = (enabled() || m_checkActive) && !m_filmMuted && active && !setting("token", QString()).isEmpty();
    if (!want) {
        if (m_listening) {
            QJniObject::callStaticMethod<void>("org/umediaplus/UmpListener", "stop", "()V");
            QJniEnvironment().checkAndClearExceptions();
            m_listening = false;
            UmpDebug::note(QStringLiteral("HAIKU paused (%1)").arg(active ? QStringLiteral("off") : QStringLiteral("app in background")));
            syncLink();
            emit changed();
        }
        return;
    }
    if (m_listening) return;
    QMicrophonePermission mic;
    if (qApp->checkPermission(mic) != Qt::PermissionStatus::Granted) {
        if (m_permAsked) {
            m_problem = QStringLiteral("Нет доступа к микрофону — разрешите его UmediaPlus");
            emit changed();
            return;
        }
        m_permAsked = true;
        qApp->requestPermission(mic, this, [this](const QPermission &p) {
            UmpDebug::note(QStringLiteral("HAIKU microphone permission %1")
                               .arg(p.status() == Qt::PermissionStatus::Granted ? QStringLiteral("granted") : QStringLiteral("DENIED")));
            sync();
        });
        return;
    }
    // 7 dB over the room's floor starts a phrase (was 10 until 1.13: a whispered «Трой» stayed under it).
    const double rise = setting("rise", QStringLiteral("7")).toDouble();
    const bool ok = QJniObject::callStaticMethod<jboolean>("org/umediaplus/UmpListener", "start", "(D)Z", jdouble(rise));
    QJniEnvironment().checkAndClearExceptions();
    m_listening = ok;
    m_problem = ok ? QString() : QStringLiteral("Микрофон не открылся — см. tv_debug.log");
    UmpDebug::note(ok ? QStringLiteral("HAIKU listening") : QStringLiteral("HAIKU could not open the microphone"));
    syncLink();
    emit changed();
#endif
}

// ---- HTTP to Home Assistant (directly, or through Трой Ear's proxy) -------------------------------

QString Haiku::haUrl() const
{
    return setting("haUrl", QLatin1String(kHaUrl)).trimmed().remove(QRegularExpression(QStringLiteral("/+$")));
}

// haiku/url may be Ear's proxy on the PC (proxy mode). While the breaker is open, HA itself: a dead
// Ear must never leave Трой deaf. HA's own address written differently is no proxy (no breaker games).
QString Haiku::haBase() const
{
    const QString ha = haUrl();
    const QString url = setting("url", ha).trimmed().remove(QRegularExpression(QStringLiteral("/+$")));
    return (sameServer(url, ha) || nowMs() < m_breakerUntil) ? ha : url;
}

void Haiku::tripBreaker(const QString &base, const QString &why)
{
    const qint64 now = nowMs();
    if (now < m_breakerUntil) return;          // one line per trip, not one per request
    m_breakerUntil = now + kBreakerMs;
    UmpDebug::note(QStringLiteral("HAIKU breaker: %1 unreachable (%2) — straight to %3 for 60 s").arg(base, why, haUrl()));
}

void Haiku::post(const QString &path, const QByteArray &body, const QByteArray &contentType, int timeoutMs,
                 Done done, const Headers &extra)
{
    request(true, path, body, contentType, timeoutMs, extra, true, std::move(done));
}

void Haiku::get(const QString &path, int timeoutMs, Done done, bool auth)
{
    request(false, path, QByteArray(), QByteArray(), timeoutMs, Headers(), auth, std::move(done));
}

// No token, no request: HA answers 401, and its ip_ban bans the sender after a few — the PC with Ear on it, or the
// TV. A test client on a clean UmediaPlus.ini (no haiku/token, kHaUrl by default) did exactly that on 29.10.2026.
bool Haiku::tokenMissing()
{
    if (!setting("token", QString()).trimmed().isEmpty()) return false;
    if (!m_noTokenNoted) {
        m_noTokenNoted = true;
        UmpDebug::note(QStringLiteral("HAIKU no Home Assistant token (haiku/token): nothing is sent to HA"));
        qInfo("HAIKU no Home Assistant token (haiku/token): nothing is sent to HA");   // the desktop log has no notes
    }
    return true;
}

void Haiku::request(bool isPost, const QString &path, const QByteArray &body, const QByteArray &contentType,
                    int timeoutMs, const Headers &extra, bool auth, Done done)
{
    if (auth && tokenMissing()) {
        // The caller gets its failure all the same, a moment later, as from the network.
        QNetworkReply *r = new RefusedReply(QUrl(haBase() + path), this);
        QTimer::singleShot(0, this, [r, done] { r->deleteLater(); done(r); });
        return;
    }
    const QString base = haBase();
    const bool viaProxy = !sameServer(base, haUrl());
    QNetworkRequest req(QUrl(base + path));
    if (auth) req.setRawHeader("Authorization", "Bearer " + setting("token", QString()).toUtf8());
    if (isPost) req.setHeader(QNetworkRequest::ContentTypeHeader, contentType);
    for (const auto &h : extra)
        if (!h.second.isEmpty()) req.setRawHeader(h.first, h.second);
    req.setTransferTimeout(timeoutMs);
    QNetworkReply *r = isPost ? m_nam.post(req, body) : m_nam.get(req);
    // Did the request reach the proxy at all? requestSent fires once it is on the wire (a reused
    // keep-alive connection: at once); the others are there in case a Qt version skips it.
    auto sent = std::make_shared<bool>(!viaProxy);
    if (viaProxy) {
        auto mark = [sent] { *sent = true; };
        connect(r, &QNetworkReply::requestSent, this, mark);
        connect(r, &QNetworkReply::metaDataChanged, this, mark);
        connect(r, &QNetworkReply::readyRead, this, mark);
        connect(r, &QNetworkReply::uploadProgress, this, [sent](qint64 n, qint64) { if (n > 0) *sent = true; });
        QTimer::singleShot(kBreakerConnectMs, r, [this, r, sent, base] {
            if (*sent || !r->isRunning()) return;
            tripBreaker(base, QStringLiteral("no connection in %1 ms").arg(kBreakerConnectMs));
            r->abort();                        // → finished below, not sent → the same request to HA
        });
    }
    connect(r, &QNetworkReply::finished, this,
            [this, r, sent, viaProxy, base, isPost, path, body, contentType, timeoutMs, extra, auth, done] {
        r->deleteLater();
        if (viaProxy && !*sent && r->error() != QNetworkReply::NoError) {
            tripBreaker(base, r->errorString());
            // Nothing reached the proxy, so nothing was done: the same request goes to HA itself.
            request(isPost, path, body, contentType, timeoutMs, extra, auth, done);
            return;
        }
        // The proxy took it and never answered (a wedged Ear — its usual way to fail): this one is lost (HA may
        // have run it), but the next ones go straight to HA instead of waiting their 6-45 s each. Not on an
        // HTTP error such as Ear's own 503 (its ban guard): that is an answer.
        if (viaProxy && *sent && (r->error() == QNetworkReply::OperationCanceledError
                                  || r->error() == QNetworkReply::TimeoutError))
            tripBreaker(base, QStringLiteral("no answer in %1 ms").arg(timeoutMs));
        done(r);
    });
}

// ---- phrases from the TV's own cutter -------------------------------------------------------------

void Haiku::onPhrase(const QByteArray &pcm, int rate, double peakDb, int id, bool duringSpeech)
{
    if (m_filmMuted) return;
    if (m_checkActive) {
        if (!m_checkMic && !pcm.isEmpty()) { m_checkMic = true; emit micCheckChanged(); }
        return; // the test phrase is recognized by Ear over its live audio link
    }
    if (!m_listening || pcm.isEmpty() || m_liveVoice || m_liveStopPending) return;
    if (earDecides()) {
        // Ear hears the stream itself and decides; this phrase is only kept for the case the link drops
        // before its verdict comes (onLink).
        const qint64 now = nowMs();
        m_pending = Pending{pcm, rate, peakDb, id, duringSpeech, now - qint64(pcm.size() / 2.0 / rate * 1000), now};
        m_lastFinal = std::max(m_lastFinal, id);
        return;
    }
    if (m_enrolling) return;               // a take for Ear's voice recording: never a command, no STT
    // ear=on with the link down: if Ear had confirmed the name inside this very phrase before the link
    // went, the phrase is addressed even when HA's text loses the name (the early-look rule).
    if (m_wakeAt > 0 && earMode() == QLatin1String("on")
        && m_wakeAt >= nowMs() - qint64(pcm.size() / 2.0 / rate * 1000) - 500)
        m_wakePhrase = id;
    sttPhrase(pcm, rate, peakDb, id, duringSpeech);
}

void Haiku::sttPhrase(const QByteArray &pcm, int rate, double peakDb, int id, bool duringSpeech)
{
    const double seconds = pcm.size() / 2.0 / rate;
    const int n = ++m_phrases;
    const QByteArray meta = QStringLiteral("format=wav; codec=pcm; sample_rate=%1; bit_rate=16; channel=1; language=ru")
                                .arg(rate).toUtf8();
    const qint64 t0 = QDateTime::currentMSecsSinceEpoch();
    // X-Speech-Content is what HA's STT needs (400 without it); X-Ear-Kind tells Ear's proxy a final from an
    // early look whatever its length (HA ignores it).
    post(QStringLiteral("/api/stt/") + setting("stt", QStringLiteral("stt.faster_whisper")),
         wav(pcm, rate), "audio/wav", 15000 + int(seconds * 500), [this, n, seconds, peakDb, t0, id, duringSpeech](QNetworkReply *r) {
        m_lastFinal = std::max(m_lastFinal, id);
        if (r->error() != QNetworkReply::NoError) {
            UmpDebug::note(QStringLiteral("HAIKU phrase %1: STT failed: %2").arg(n).arg(r->errorString()));
            if (r->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt() == 401)
                showBubble(QStringLiteral("Home Assistant не принял токен"), QStringLiteral("error"), 6000);
            return;
        }
        const QString text = replyJson(r).value(QStringLiteral("text")).toString();
        const qint64 sttMs = QDateTime::currentMSecsSinceEpoch() - t0;
        UmpDebug::mark(QStringLiteral("voice-stt %1 ms").arg(sttMs));
        UmpDebug::note(QStringLiteral("HAIKU phrase %1: %2 s, peak %3 dB, STT %4 ms%5")
                           .arg(n).arg(seconds, 0, 'f', 1).arg(peakDb, 0, 'f', 0)
                           .arg(QDateTime::currentMSecsSinceEpoch() - t0)
                           .arg(duringSpeech ? QStringLiteral(", over the answer") : QString()));
        handleText(text, seconds, id == m_wakePhrase, duringSpeech, sttMs);
    }, Headers{{"X-Speech-Content", meta}, {"X-Ear-Kind", "final"}});
}

// An early look at a phrase still being spoken: when its first second already has the wake word,
// Трой shows up at once (and stops talking, if he was) instead of after the phrase and its STT.
void Haiku::onPeek(const QByteArray &pcm, int rate, int id, bool duringSpeech)
{
    if (!m_listening || pcm.isEmpty()) return;
    // Someone is talking while the window is open: it must not close in the middle of the command.
    if (m_window.isActive() && m_window.remainingTime() < 10000)
        openWindow(10000, m_windowFromWake, m_windowQuick, m_windowAfter);
    if (earDecides() || m_enrolling) return;   // Ear has the name already, or the phrases are Ear's
    if (m_peekBusy || id == m_wakePhrase || id <= m_lastFinal) return;
    m_peekBusy = id;
    const double seconds = pcm.size() / 2.0 / rate;
    const QByteArray meta = QStringLiteral("format=wav; codec=pcm; sample_rate=%1; bit_rate=16; channel=1; language=ru")
                                .arg(rate).toUtf8();
    const qint64 t0 = QDateTime::currentMSecsSinceEpoch();
    post(QStringLiteral("/api/stt/") + setting("stt", QStringLiteral("stt.faster_whisper")),
         wav(pcm, rate), "audio/wav", 6000, [this, id, seconds, t0, duringSpeech](QNetworkReply *r) {
        if (m_peekBusy == id) m_peekBusy = 0;
        // Too late (the whole phrase is already in) or nothing in it: the full text decides.
        if (r->error() != QNetworkReply::NoError || id <= m_lastFinal || id == m_wakePhrase) return;
        const QString norm = normalize(replyJson(r).value(QStringLiteral("text")).toString());
        if (norm.isEmpty() || wakeIndex(norm.split(QLatin1Char(' '))) < 0) return;
        m_wakePhrase = id;
        const bool interrupt = duringSpeech || m_speaking;
        UmpDebug::note(QStringLiteral("HAIKU wake word heard early as «%1» (%2 s into the phrase, STT %3 ms)%4")
                           .arg(m_wakeHit).arg(seconds, 0, 'f', 1).arg(QDateTime::currentMSecsSinceEpoch() - t0)
                           .arg(interrupt ? QStringLiteral(", interrupting the answer") : QString()));
        if (dialogLive()) m_cutAt = nowMs();   // a «стоп» in this phrase ends the conversation (mediaCommand)
        if (interrupt) stopSpeaking();
        nameCame();                        // what is on its way is superseded — an agent's answer waits instead
        m_heard.clear();
        m_answer.clear();
        m_card.clear();
        m_cardData.clear();
        setPhase(QStringLiteral("listen"), 15000);
        emit commandHeard(QString());
    }, Headers{{"X-Speech-Content", meta}, {"X-Ear-Kind", "peek"}});
}

// Where the wake word ends among the first two words, or -1. «haiku/wakeMatch» = strict (the default since
// APK 62, 19.10.2026): only a word spelled exactly as a wake word («трой»), or two pieces that spell it («т рой»).
// With Ear deciding (ear=on) this text path is only the fallback when the link to the PC is down, and its
// tolerance woke Трой on «джой» in plain talk. «sound» is the old rule below:
// compared by sound (phonetic()) with
// one step of tolerance, so «трои», «дрой», «строй», «трон», «тройка» and a whispered half-word all
// count — false alarms on look-alikes are the price the owner chose over a deaf assistant — except
// the everyday words one sound off (commonLookAlike). A word split in two by the recognizer («т рой»)
// is caught by joining neighbours, but such a join must sound exactly like the name: with one step of
// tolerance «да и», «до и», «та и» woke him all day (16.10.2026). Three words in were too many too:
// «ну да и …» — the name comes first or second («Трой, …», «слушай, Трой, …»).
int Haiku::wakeIndex(const QStringList &w) const
{
    if (setting("wakeMatch", QStringLiteral("strict")).trimmed().toLower() != QLatin1String("sound")) {
        QStringList names = wakeWords();
        names << QStringLiteral("troy");
        for (int i = 0; i < std::min<int>(2, int(w.size())); ++i) {
            for (int span = 1; span <= 2 && i + span <= w.size(); ++span) {
                if (span == 2 && (w[i].size() > 3 && w[i + 1].size() > 3)) continue;   // only real splits
                if (names.contains(span == 1 ? w[i] : w[i] + w[i + 1])) {
                    m_wakeHit = span == 1 ? w[i] : w[i] + QLatin1Char(' ') + w[i + 1];
                    return i + span;
                }
            }
        }
        return -1;
    }
    QStringList keys;
    for (const QString &wake : wakeWords()) keys << phonetic(wake);
    keys << QStringLiteral("troy");
    keys.removeDuplicates();
    for (int i = 0; i < std::min<int>(2, int(w.size())); ++i) {
        for (int span = 1; span <= 2 && i + span <= w.size(); ++span) {
            if (span == 2 && (w[i].size() > 3 && w[i + 1].size() > 3)) continue;   // only real splits
            const QString word = span == 1 ? w[i] : w[i] + w[i + 1];
            if (commonLookAlike(word)) continue;
            const QString p = phonetic(word);
            if (p.size() < 3) continue;
            for (const QString &k : keys) {
                const bool hit = span == 2 ? p == k
                                           : levenshtein(p, k) <= 1 || (p.size() > k.size() && p.startsWith(k));
                if (hit) {
                    m_wakeHit = span == 1 ? w[i] : w[i] + QLatin1Char(' ') + w[i + 1];
                    return i + span;
                }
            }
        }
    }
    return -1;
}

void Haiku::stopSpeaking()
{
#if defined(Q_OS_ANDROID)
    QJniObject::callStaticMethod<void>("org/umediaplus/UmpListener", "stopSay", "()V");
    QJniEnvironment().checkAndClearExceptions();
#endif
    if (m_speaking) {
        UmpDebug::note(QStringLiteral("HAIKU interrupted"));
        m_cutAt = nowMs();
    }
    m_speaking = false;
    m_followGen = -1;                      // cut off: no follow-up window for that answer
    m_ttsText.clear();
    m_level = 0;
    emit levelChanged();
    markCtx();
}

// The owner, 24.10.2026: «Трой, молчи» и «Трой, стоп» должны моментально заканчивать диалог. Until then «стоп» ended
// only a voice cut off by it; said while he was still thinking, or in the window after his answer, it paused the film
// or went to Claude, who said «Хорошо, молчу.» The name alone, a quick step or a scene of something done is no
// conversation: «Трой… стоп» there still pauses the film.
bool Haiku::dialogLive() const
{
    if (m_speaking || m_phase == QLatin1String("think") || m_phase == QLatin1String("answer")
        || m_phase == QLatin1String("speak"))
        return true;
    return m_window.isActive() && !m_windowQuick && !m_windowFromWake && m_windowAfter != After::Done;
}

void Haiku::handleText(const QString &text, double, bool earlyWake, bool duringSpeech, qint64 sttMs)
{
    // Recording a voice: every phrase is a take for Ear — none may run as a command («Трой, включи свет
    // в зале…» is take 2). Nothing of it is logged.
    if (m_enrolling) return;
    const QString norm = normalize(text);
    const bool live = dialogLive();        // before the window below closes
    if (norm.isEmpty()) {
        if (earlyWake) {                   // the name was heard early and the whole phrase came back empty
            m_windowUtt.clear();
            openWindow(kWakeWindowMs, true, false);
            setPhase(QStringLiteral("listen"), kWakeWindowMs);
        }
        return;
    }
    QString command;
    bool follow = false;                   // a nameless follow-up after his answer or a scene (Cmd::followUp)
    const QStringList w = norm.split(QLatin1Char(' '));
    int after = wakeIndex(w);
    // How the phrase got in, for the log: by which word, or through which window. Only ever the one
    // word taken for the name — a misheard «Трой» is what tuning needs, not what was said around it.
    QString how = after >= 0 ? QStringLiteral("name «%1»").arg(m_wakeHit) : QString();
    // The early look heard the name and the full text lost it (STT is not deterministic): the
    // phrase is addressed all the same, all of it the command.
    if (after < 0 && earlyWake) { after = 0; how = QStringLiteral("name in the early look"); }
    // Said over his own voice, only «Трой, …» counts — unless the voice has ended by now and a question
    // of his is waiting for its answer.
    const bool overVoice = duringSpeech && (m_speaking || !m_window.isActive());
    if (overVoice && after < 0) {
        UmpDebug::note(QStringLiteral("HAIKU over the answer: %1 words, not addressed").arg(w.size()));
        return;
    }
    if (m_window.isActive() && !overVoice) {   // a bare wake word or a question before: this is the command
        // Right after «тише» / «громче» / «назад» only another such step continues without the name.
        if (m_windowQuick && after < 0) {
            if (!quickCommand(norm) && !mediaCommand(norm, 0, true))
                UmpDebug::note(QStringLiteral("HAIKU quick window: a %1-word phrase that is no volume or player step ignored").arg(w.size()));
            return;
        }
        // After his question or answer only a short phrase counts — the room talks too, and this path has no
        // voice to check (Ear is not deciding): up to kFollowMaxWords while no film plays, kWindowMaxWords over
        // one; after a scene of something done only a short phrase, and none over a film. After the name alone
        // anything goes: the owner is giving a command, however long.
        if (after < 0 && !m_windowFromWake) {
            const bool done = m_windowAfter == After::Done;
            const int limit = done || m_playerPlaying ? kWindowMaxWords : kFollowMaxWords;
            if ((done && m_playerPlaying) || w.size() > limit) {
                UmpDebug::note(QStringLiteral("HAIKU window: a %1-word phrase without the wake word ignored").arg(w.size()));
                return;                    // the window stays open for the actual answer
            }
        }
        if (how.isEmpty())
            how = m_windowFromWake ? QStringLiteral("window after the name")
                : m_windowAfter == After::Answer ? QStringLiteral("window after an answer")
                : m_windowAfter == After::Done ? QStringLiteral("window after a scene")
                                               : QStringLiteral("window after a question");
        follow = after < 0 && !m_windowFromWake && m_windowAfter != After::None;
        closeWindow();
        command = w.mid(std::max(0, after)).join(QLatin1Char(' '));   // «Трой, …» said again: drop the name
    } else {
        if (after < 0) {                   // not for us: dropped, its text goes nowhere
            // Only how close its first words came to the wake word, for tuning — never the words.
            int closest = 99;
            QString near;
            const QString key = phonetic(wakeWords().first());
            for (int i = 0; i < std::min<int>(3, int(w.size())); ++i)
                if (const int d = levenshtein(phonetic(w[i]), key); d < closest) { closest = d; near = w[i]; }
            // Two sounds off is almost always the name misheard: that one word is logged so it can be
            // added to haiku/wake. Nothing else of the phrase is.
            UmpDebug::note(QStringLiteral("HAIKU not addressed (%1 words, nearest to the wake word: %2 sounds off%3)")
                               .arg(w.size()).arg(closest)
                               .arg(closest == 2 ? QStringLiteral(", «%1»").arg(near) : QString()));
            return;
        }
        command = w.mid(after).join(QLatin1Char(' '));
    }
    if (duringSpeech || live) m_cutAt = nowMs();   // over his voice or into a conversation: a «стоп» in it is for him
    if (overVoice || m_speaking) stopSpeaking();
    Cmd who;
    who.followUp = follow;
    who.sttMs = sttMs;
    runCommand(command, how, who);
}

// The command is decided — by the text here (handleText) or by Ear (earCommand): do it. An empty one is
// the name alone: the window opens for the command.
void Haiku::runCommand(const QString &command, const QString &how, const Cmd &who)
{
    if (m_filmMuted) return;
    // «Трой · Зритель» on the card, while Ear is sure whose voice it is.
    m_speaker = (!who.spkName.isEmpty() && who.spkP >= kSpeakerSure) ? who.spkName : QString();
    m_windowUtt = who.utt;               // a window this opens belongs to this voice (CTX anchor)
    // «подскажи такой вопрос» is the name alone too: the question itself comes next (APK 93).
    const bool prelude = !command.isEmpty() && VoiceScene::prelude(command);
    if (command.isEmpty() || prelude) {
        openWindow(kWakeWindowMs, true, false);
        // An agent still thinking: its answer first, then the card listens for the command (releaseHeld, onSpeech).
        if (m_holdAnswer || m_phase == QLatin1String("think")) {
            UmpDebug::note(QStringLiteral("HAIKU wake word alone while the agent thinks — its answer first%1%2")
                               .arg(how.isEmpty() ? QString() : QStringLiteral(" (%1)").arg(how),
                                    prelude ? QStringLiteral(", prelude «%1»").arg(command) : QString()));
            releaseHeld(true);
            return;
        }
        UmpDebug::note(QStringLiteral("HAIKU wake word alone — waiting for the command%1%2")
                           .arg(how.isEmpty() ? QString() : QStringLiteral(" (%1)").arg(how),
                                prelude ? QStringLiteral(", prelude «%1»").arg(command) : QString()));
        showBubble(QStringLiteral("Слушаю…"), QStringLiteral("listen"), kWakeWindowMs);
        ++m_gen;
        dropHeld();
        endArt();
        m_heard.clear(); m_answer.clear(); m_card.clear(); m_cardData.clear();
        setPhase(QStringLiteral("listen"), kWakeWindowMs);
        emit commandHeard(QString());
        return;
    }
    dropHeld();                          // a new command: an answer still thinking is nobody's now
    // «новый разговор»: the only way to end Claude's conversation by hand since Back keeps it (APK 93).
    if (VoiceScene::freshStart(command)) {
        UmpDebug::note(QStringLiteral("HAIKU heard: %1 (%2) — a new conversation").arg(command, how));
        m_conv.clear();
        const int gen = ++m_gen;
        endArt();
        m_heard = command;
        m_card.clear();
        m_cardData.clear();
        emit commandHeard(command);
        feedback(gen, QStringLiteral("scene"), QStringLiteral("fresh"), true, false);
        finish(QStringLiteral("Хорошо, начнём сначала."), QStringLiteral("local"), nowMs(), gen);
        return;
    }
    UmpDebug::note(QStringLiteral("HAIKU heard: %1 (%2%3)").arg(command, how,
                                                                who.followUp ? QStringLiteral(", follow-up") : QString()));
    // A follow-up may have been said to the room: its words go up only with his answer, not before.
    if (!who.followUp) showBubble(QStringLiteral("«%1»").arg(command), QStringLiteral("heard"), 30000);
    const int gen = ++m_gen;
    endArt();
    m_cmds.insert(gen, who);
    m_routeAt.insert(gen,UmpDebug::actionClock());
    if (UmpDebug::state().enabled) {
        // Only Ear-generated session/counter codes can cross into diagnostics.
        static const QRegularExpression earId(QStringLiteral("^[0-9a-f]{6}-p?[0-9]{1,10}$"));
        QString mark = QStringLiteral("voice-turn turn=%1").arg(gen);
        if (earId.match(who.utt).hasMatch()) mark += QStringLiteral(" ear=%1").arg(who.utt);
        if (who.sttMs >= 0) mark += QStringLiteral(" sttMs=%1").arg(who.sttMs);
        UmpDebug::mark(mark);
    }
    if (m_cmds.size() > 32) {            // answers that never came (a newer command) leave entries behind
        QList<int> keys = m_cmds.keys();
        std::sort(keys.begin(), keys.end());
        for (int i = 0; i < keys.size() - 16; ++i) { m_cmds.remove(keys[i]); m_routeAt.remove(keys[i]); }
    }
    m_heard = who.followUp ? QString() : command;
    m_answer.clear();
    m_card.clear();
    m_cardData.clear();
    emit commandHeard(command);
    const qint64 now = QDateTime::currentMSecsSinceEpoch();
    if (quickCommand(command)) { feedback(gen, QStringLiteral("quick"), QString(), true, false); return; }
    m_lastQuick = 0;
    if (mediaCommand(command, gen, false, who.followUp)) return;
    if (kidsCommand(command, gen, who, earDecides())) return;
    if (localAnswer(command, gen)) return;
    // «спасибо», «молодец», «люблю тебя»: a heart — no agent, no voice.
    if (VoiceScene::thanks(command)) {
        UmpDebug::note(QStringLiteral("HAIKU thanks: a heart (silent)"));
        showGlyph(QJsonObject{{QStringLiteral("k"), QStringLiteral("heart")}}, QString(), 2600);
        feedback(gen, QStringLiteral("scene"), QStringLiteral("thanks"), true, false);
        return;
    }
    if (isWeather(command)) {
        setPhase(QStringLiteral("think"), 30000);
        weather(command, gen, now);
        return;
    }
    setPhase(QStringLiteral("think"), 60000);
    converse(command, false, now, gen);
}

// The name has come: whatever is still on its way is superseded by what comes now — except an agent's answer
// still thinking, which waits for the command after the name (runCommand: the name alone has it said).
void Haiku::nameCame()
{
    if (m_holdAnswer) return;
    if (m_phase == QLatin1String("think")) {
        m_holdAnswer = true;
        UmpDebug::note(QStringLiteral("HAIKU the name while the agent thinks: its answer waits for the command"));
        // No command and no «taken back» ever came (the link dropped): the answer is not kept hostage.
        const int g = m_gen;
        QTimer::singleShot(kWakeWindowMs + 5000, this, [this, g] {
            if (!m_holdAnswer || g != m_gen) return;
            UmpDebug::note(QStringLiteral("HAIKU no command after the name: the held answer goes on"));
            releaseHeld(false);
        });
        return;
    }
    ++m_gen;
}

void Haiku::releaseHeld(bool listenAfter)
{
    const bool held = m_holdAnswer;
    m_holdAnswer = false;
    m_wakeAfterAnswer = listenAfter;
    if (m_held) {
        const std::function<void()> present = std::move(m_held);
        m_held = nullptr;
        present();
        return;
    }
    if (held || listenAfter) setPhase(QStringLiteral("think"), 60000);   // still thinking: the answer comes on its own
}

void Haiku::dropHeld()
{
    if (m_held) UmpDebug::note(QStringLiteral("HAIKU held answer dropped: a new command"));
    m_holdAnswer = false;
    m_held = nullptr;
    m_wakeAfterAnswer = false;
}

void Haiku::openWindow(int ms, bool fromWake, bool quick, After after)
{
    m_window.start(ms);
    m_windowFromWake = fromWake;
    m_windowQuick = quick;
    m_windowAfter = after;
    m_windowUntil = nowMs() + ms;
    if (!quick) m_wakeAt = nowMs();
    markCtx();
}

void Haiku::closeWindow()
{
    m_window.stop();
    m_windowUntil = nowMs();
    markCtx();
}

void Haiku::converse(const QString &command, bool claude, qint64 startedMs, int gen)
{
    const Cmd who = m_cmds.value(gen);
    QString text = command;
    // Claude is told who is speaking — never the local agent, whose intent matching the prefix would
    // break. Only when Ear is sure of the voice; through the proxy (proxy mode) Ear adds it itself.
    // A follow-up without the name may have been said to the room: Claude, who knows the conversation, decides
    // (the owner, 24.10.2026: «подумать, к нему обращаются или нет»); «(не мне)» back = nothing at all.
    if (claude && m_kids) text = QString::fromUtf8(kKidsNote) + text;
    if (claude && who.followUp) text = QString::fromUtf8(kNotMeAsk) + text;
    if (claude && earDecides() && !who.spkName.isEmpty() && who.spkP >= kSpeakerSure)
        text = QStringLiteral("(Говорит %1.) ").arg(who.spkName) + text;
    QJsonObject body{{QStringLiteral("text"), text}, {QStringLiteral("language"), QStringLiteral("ru")}};
    // The HA device this TV is (the TV Station, area «Гостиная»): both agents then know which room
    // the speaker is in, so «выключи свет» needs no «в зале» (the local one answers in ~30 ms; with
    // the lights already off it reports no_valid_targets and the phrase goes on to Claude).
    if (const QString dev = setting("device", QString()); !dev.isEmpty())
        body.insert(QStringLiteral("device_id"), dev);
    // One Claude conversation for the whole room, whoever speaks: two people on one topic lost the thread
    // when it was cut per voice (the owners, 01.11.2026). The prefix still says who is speaking.
    const QString convKey;
    if (claude) {
        body.insert(QStringLiteral("agent_id"), cloudAgent());
        const auto conv = m_conv.value(convKey);
        if (!conv.first.isEmpty() && QDateTime::currentMSecsSinceEpoch() - conv.second < kConversationMs)
            body.insert(QStringLiteral("conversation_id"), conv.first);
    } else {
        body.insert(QStringLiteral("agent_id"), setting("localAgent", QStringLiteral("conversation.home_assistant")));
    }
    const QString route = claude ? QStringLiteral("claude") : QStringLiteral("local");
    const auto dispatch = UmpDebug::actionClock();
    if (m_routeAt.contains(gen)) UmpDebug::mark(QStringLiteral("voice-route %1 ms turn=%2").arg(dispatch-m_routeAt[gen]).arg(gen));
    post(QStringLiteral("/api/conversation/process"), QJsonDocument(body).toJson(QJsonDocument::Compact),
         "application/json", claude ? 45000 : 10000,
         [this, command, claude, startedMs, gen, convKey, route, dispatch, followUp = who.followUp](QNetworkReply *r) {
        UmpDebug::mark(QStringLiteral("voice-agent %1 ms turn=%2 route=%3").arg(UmpDebug::actionClock()-dispatch).arg(gen).arg(route));
        if (gen != m_gen) {                // «Трой, …» came again meanwhile: this answer is nobody's
            UmpDebug::note(QStringLiteral("HAIKU %1 answer dropped: a newer request came").arg(claude ? QStringLiteral("GPT") : QStringLiteral("local")));
            feedback(gen, route, QString(), r->error() == QNetworkReply::NoError, true);
            return;
        }
        if (r->error() != QNetworkReply::NoError) {
            UmpDebug::note(QStringLiteral("HAIKU %1 agent failed: %2").arg(claude ? QStringLiteral("GPT") : QStringLiteral("local"), r->errorString()));
            if (!claude) { converse(command, true, startedMs, gen); return; }
            feedback(gen, route, QString(), false, false);
            agentFailed(gen);
            return;
        }
        const QJsonObject o = replyJson(r);
        const QJsonObject resp = o.value(QStringLiteral("response")).toObject();
        const QString type = resp.value(QStringLiteral("response_type")).toString();
        const QString speech = resp.value(QStringLiteral("speech")).toObject().value(QStringLiteral("plain"))
                                   .toObject().value(QStringLiteral("speech")).toString();
        if (!claude && type == QStringLiteral("error")) {     // the local agent did not get it: Claude
            converse(command, true, startedMs, gen);
            return;
        }
        if (claude)
            m_conv.insert(convKey, qMakePair(o.value(QStringLiteral("conversation_id")).toString(),
                                             QDateTime::currentMSecsSinceEpoch()));
        // Shown and said now — or, with the name heard meanwhile, once the command after it is known (releaseHeld).
        const auto present = [this, o, resp, type, speech, command, claude, startedMs, gen, route, followUp] {
            if (gen != m_gen) return;              // a command after the name took its place
            // The name alone was said while this was thinking: once his voice is over, the card listens for it.
            const bool wakeAfter = std::exchange(m_wakeAfterAnswer, false);
            const auto wakeWindow = [this, wakeAfter] {
                if (wakeAfter && !m_window.isActive()) openWindow(kWakeWindowMs, true, false);
            };
            // Something simply done, shown and not said: the conversation may still go on, but only with a command
            // in the same voice (Ear's 'done' window) — «Готово» is no question, the room may be talking already.
            const auto doneWindow = [this, wakeWindow] {
                wakeWindow();
                if (!m_window.isActive()) openWindow(kFollowMs, false, false, After::Done);
            };
            if (!claude && type == QStringLiteral("action_done") && lightOnly(resp, command, speech, startedMs)) {
                feedback(gen, QStringLiteral("light"), type, true, false);
                doneWindow();
                return;
            }
            // «Не мне» is never worth saying aloud: not after a follow-up, and not in the window after a bare name either —
            // 30.10.2026 11:02 «второй» woke him as «трой», the next phrase in that window went to Claude, who knew from the
            // conversation it was not for him, and the TV said «Не мне» into the room (the owner: «тебя вообще не звали»).
            if (claude && notForMe(speech)) {
                UmpDebug::note(QStringLiteral("HAIKU %1: not for me (GPT, %2 ms) — nothing said")
                                   .arg(followUp ? QStringLiteral("follow-up") : QStringLiteral("answer"))
                                   .arg(nowMs() - startedMs));
                feedback(gen, route, QStringLiteral("not_for_me"), true, false);
                m_answer.clear();
                if (wakeAfter) {                   // the name is still waiting for its command
                    wakeWindow();
                    setPhase(QStringLiteral("listen"), m_window.remainingTime());
                } else {
                    setPhase(QStringLiteral("cancel"), 900);
                }
                return;
            }
            if (followUp)
                m_heard = command;             // it was for him: what he heard goes up with the answer
            feedback(gen, route, type, true, false);
            const QString who = claude ? QStringLiteral("GPT") : QStringLiteral("local");
            // The TV already did it (uiDone: Claude worked the player through Home Assistant's script): its glyph
            // is up, and a plain «Готово, «Отчаянные домохозяйки» на паузе» is not said.
            if (gen == m_uiGen && VoiceScene::plainConfirmation(speech)) {
                UmpDebug::note(QStringLiteral("HAIKU answer (%1, %2 ms, silent: the TV did it): %3")
                                   .arg(who).arg(nowMs() - startedMs).arg(speech.trimmed()));
                doneWindow();
                return;
            }
            // An answer to a question that is a picture — where the vacuum is, how warm the bedroom is — or his
            // «Не расслышал»: shown, not said. An answer all the same: the follow-up window (none of a voice to
            // outlast); «Не расслышал» has opened its own (except on a nameless follow-up, which fades quietly).
            if (pictureInstead(command, speech, who, startedMs, followUp)) {
                if (!(followUp && m_phase == QLatin1String("cancel"))) {
                    wakeWindow();
                    if (!m_window.isActive()) openWindow(kFollowMs, false, false, After::Answer);
                }
                return;
            }
            // Something simply done — the vacuum sent off, the lights, the heating: a scene, not a voice.
            // Do not open a follow-up window right after starting a film or music (it catches TV dialogue).
            QString sceneKind;
            if (sceneInstead(command, speech, who, startedMs, &sceneKind)) {
                if (sceneKind != QLatin1String("film") && sceneKind != QLatin1String("music")) doneWindow();
                return;
            }
            m_wakeAfterAnswer = wakeAfter;         // onSpeech: the card listens for the name's command after the voice
            finish(speech, who, startedMs, gen);
            // A question back («Какую комнату?»): the answer may come without the wake word. HA's own
            // continue_conversation only looks at the LAST character, and Claude often asks first and
            // lists the options after («Уборку в какой комнате начать? Например, …»), so any «?» counts.
            // The window has to outlast the spoken answer: ~70 ms a character, then the usual 10 s.
            if (o.value(QStringLiteral("continue_conversation")).toBool() || speech.contains(QLatin1Char('?')))
                openWindow(kWindowMs + int(speech.size()) * 70, false, false);
        };
        if (m_holdAnswer) {
            UmpDebug::note(QStringLiteral("HAIKU %1 answer held: the name came meanwhile").arg(claude ? QStringLiteral("GPT") : QStringLiteral("local")));
            m_held = present;
            return;
        }
        present();
    });
}

// Quick commands, done right here without an agent and without a voice: the TV's volume. The TV's own
// volume bar and the speaker glyph on his card are the answer. «ещё» repeats the last step for a few seconds.
bool Haiku::quickCommand(const QString &command)
{
    const QString n = normalize(command);
    if (n.split(QLatin1Char(' ')).size() > 5) return false;
    // «убавь свет», «прибавь яркость», «сделай теплее» are about other things.
    static const QRegularExpression other(QStringLiteral("свет|ярк|температур|кондиц|тепл|холод|вентил|бризер|пылесос"));
    if (n.contains(other)) return false;
    // Until 1.16 these had "\w" / "\d" in plain literals — the compiler made them a bare 'w' / 'd', so
    // «громкость 30», «убавь», «прибавь» never matched. \w also needs Unicode semantics to take «ь», «и»:
    // without UseUnicodePropertiesOption PCRE's \w is ASCII only.
    constexpr auto U = QRegularExpression::UseUnicodePropertiesOption;
    static const QRegularExpression levelRe(QStringLiteral("громкост\\w* (на )?(\\d{1,3})"), U);
    static const QRegularExpression muteRe(QStringLiteral("(выключи|отключи|убери) звук|без звука|заглуши"));
    static const QRegularExpression unmuteRe(QStringLiteral("(включи|верни) звук"));
    static const QRegularExpression quieterRe(QStringLiteral("(^| )(тише|потише|тихо|убав\\w*|уменьш\\w*|снизь|понизь)( |$)"), U);
    static const QRegularExpression louderRe(QStringLiteral("(^| )(громче|погромче|прибав\\w*|увелич\\w*|повысь)( |$)"), U);
    // The bare verbs say nothing about WHAT: «Трой, увеличь субтитры» is not the volume. They count only when
    // every other word is about the volume («убавь звук», «прибавь немного»); «тише» / «громче» always do.
    // (tools/troy_ear/haiku_port.py has the same list.)
    static const QRegularExpression pureQuieterRe(QStringLiteral("(^| )(тише|потише|тихо)( |$)"));
    static const QRegularExpression pureLouderRe(QStringLiteral("(^| )(громче|погромче)( |$)"));
    static const QRegularExpression genericRe(QStringLiteral("^(убав\\w*|уменьш\\w*|снизь|понизь|прибав\\w*|увелич\\w*|повысь)$"), U);
    static const QStringList volumeRest = {
        QStringLiteral("звук"), QStringLiteral("звука"), QStringLiteral("звуке"), QStringLiteral("громкость"),
        QStringLiteral("громкости"), QStringLiteral("немного"), QStringLiteral("немножко"), QStringLiteral("чуть"),
        QStringLiteral("еще"), QStringLiteral("сильно"), QStringLiteral("намного"), QStringLiteral("гораздо"),
        QStringLiteral("пожалуйста"), QStringLiteral("слегка"), QStringLiteral("капельку"), QStringLiteral("тв"),
        QStringLiteral("телевизор"), QStringLiteral("телевизора"), QStringLiteral("телевизоре"), QStringLiteral("на"),
        QStringLiteral("в"), QStringLiteral("мне"), QStringLiteral("его")};
    const auto genericOnly = [&n] {
        for (const QString &x : n.split(QLatin1Char(' ')))
            if (!volumeRest.contains(x) && !genericRe.match(x).hasMatch()) return false;
        return true;
    };
    int level = -1, mute = 0, dir = 0;
    if (const QRegularExpressionMatch m = levelRe.match(n); m.hasMatch()) level = m.captured(2).toInt();
    else if (n.contains(muteRe)) mute = 1;
    else if (n.contains(unmuteRe)) mute = -1;
    else if (n.contains(quieterRe) && (n.contains(pureQuieterRe) || genericOnly())) dir = -1;
    else if (n.contains(louderRe) && (n.contains(pureLouderRe) || genericOnly())) dir = 1;
    else if ((n == QStringLiteral("еще") || n == QStringLiteral("еще раз")) && m_lastQuick != 0) dir = m_lastQuick;
    else return false;
    const int steps = (n.contains(QStringLiteral("сильно")) || n.contains(QStringLiteral("намного"))
                       || n.contains(QStringLiteral("гораздо"))) ? 3 : 1;
    int pct = -1;
#if defined(Q_OS_ANDROID)
    QJniObject act = QNativeInterface::QAndroidApplication::context();
    if (act.isValid()) {
        if (level >= 0)
            pct = QJniObject::callStaticMethod<jint>("org/umediaplus/UmpSound", "set", "(Landroid/content/Context;I)I",
                                                      act.object(), jint(level));
        else if (mute)
            pct = QJniObject::callStaticMethod<jint>("org/umediaplus/UmpSound", "mute", "(Landroid/content/Context;Z)I",
                                                      act.object(), jboolean(mute > 0));
        else
            pct = QJniObject::callStaticMethod<jint>("org/umediaplus/UmpSound", "step", "(Landroid/content/Context;II)I",
                                                      act.object(), jint(dir), jint(steps));
    }
    QJniEnvironment().checkAndClearExceptions();
#endif
    m_lastQuick = dir;
    UmpDebug::note(QStringLiteral("HAIKU quick: %1 → %2 %")
                       .arg(level >= 0 ? QStringLiteral("volume %1").arg(level)
                            : mute > 0 ? QStringLiteral("mute") : mute < 0 ? QStringLiteral("unmute")
                            : dir > 0 ? QStringLiteral("louder x%1").arg(steps) : QStringLiteral("quieter x%1").arg(steps))
                       .arg(pct));
    // On his card: the speaker, its arcs and a ring up to the level (UmpGlyph); muted, a cross over it.
    QJsonObject glyph{{QStringLiteral("k"), mute > 0 ? QStringLiteral("mute") : QStringLiteral("vol")},
                      {QStringLiteral("ok"), mute > 0 || pct >= 0}};
    if (pct >= 0 && mute <= 0) glyph.insert(QStringLiteral("lvl"), pct);
    showGlyph(glyph, mute > 0 ? QString() : pct >= 0 ? QStringLiteral("Громкость %1 %").arg(pct)
                                                   : QStringLiteral("Громкость не меняется"), kVolumeMs);
    m_lastMedia.clear();                   // a bare «ещё» is about the volume now
    // «ещё» / «ещё тише» / «громче» without the name, for a little while.
    openWindow(kWindowMs, false, true);
    return true;
}

// «Трой, пауза» and the player's other commands (VoiceMedia.h): done by Main.qml's voiceMedia() and shown as a
// glyph, with no agent and no voice. Repeatable steps (a jump, the next or previous one) open the quick
// window, where «ещё» / «ещё назад» go on without the name. «отмена» / «замолчи» just take the card away;
// «стоп» / «хватит» do that too said into a conversation (dialogLive), pause the film otherwise and, with nothing
// playing, also just take the card away (APK 75; it went to the agents before).
bool Haiku::mediaCommand(const QString &command, int gen, bool window, bool followUp)
{
    using C = VoiceMedia::Cmd;
    VoiceMedia::Intent in = VoiceMedia::parse(command);
    if (in.cmd == C::None) return false;
    const qint64 now = nowMs();
    const bool recent = !m_lastMedia.isEmpty() && now - m_lastMediaAt < kAgainMs;
    if (in.cmd == C::Again) {
        if (!recent) return false;
        in.cmd = m_lastMedia == QLatin1String("seek") ? C::Seek : m_lastMedia == QLatin1String("next") ? C::Next
               : m_lastMedia == QLatin1String("speed") ? C::Speed : C::Prev;
        in.dir = m_lastMediaMs < 0 ? -1 : 1;
        in.ms = in.cmd == C::Seek ? std::abs(m_lastMediaMs) : 0;
    }
    if (window && in.cmd != C::Seek && in.cmd != C::Next && in.cmd != C::Prev && in.cmd != C::Speed) return false;
    // Only steps go on without the name: «быстрее», «ещё медленнее». An exact speed is a new command —
    // a stray «нормальная скорость» in the room right after «тише» must not change it (the Ear session's
    // port caught it, 17.10.2026).
    if (window && in.cmd == C::Speed && in.rate > 0) return false;
    const bool cut = now - m_cutAt < kCutMs;
    // His voice and an answer on its way are gone already (the name stopped him, runCommand's m_gen drops it): the
    // card goes and the window closes, with no agent and no voice.
    const auto dismiss = [&](const QString &why) {
        UmpDebug::note(QStringLiteral("HAIKU media: dismissed%1").arg(why));
        if (m_window.isActive()) closeWindow();
        m_answer.clear();
        m_card.clear();
        m_cardData.clear();
        setPhase(QStringLiteral("cancel"), 900);
        // A cancel within seconds of a wake is how Ear learns that wake was false (CONTRACT §7).
        if (gen > 0) feedback(gen, QStringLiteral("media"), QStringLiteral("dismiss"), true, true);
        return true;
    };
    if (in.cmd == C::Dismiss || (in.cmd == C::Halt && cut))
        return dismiss(cut ? QStringLiteral(" (a conversation was just cut off)") : QString());
    if (in.cmd == C::Seek) {
        if (in.dir == 0)                   // «перемотай», «ещё на десять секунд»: the way the last jump went
            in.dir = recent && m_lastMedia == QLatin1String("seek") && m_lastMediaMs < 0 ? -1 : 1;
        if (in.ms <= 0) in.ms = VoiceMedia::defaultSeekMs(in.dir);
    }
    // «стоп» with nothing to pause is no question for the agents either: Claude only answered «Что остановить?».
    const QString nothingPlays = QStringLiteral(" (nothing plays)");
    if (!m_mediaFn.isCallable()) return in.cmd == C::Halt ? dismiss(nothingPlays) : false;
    const qint64 ms = in.cmd == C::Seek ? in.dir * in.ms : in.cmd == C::Sleep ? in.ms : 0;
    const int commandGen = gen > 0 ? gen : m_gen;
    const qint64 actionAt=UmpDebug::actionClock();
    const QJSValue r = m_mediaFn.call({QJSValue(VoiceMedia::name(in.cmd)), QJSValue(double(ms)), QJSValue(in.target),
                                       QJSValue(in.dir), QJSValue(in.rate), QJSValue(commandGen), QJSValue(followUp)});
    if (r.isError()) {
        UmpDebug::note(QStringLiteral("HAIKU media: voiceMedia() failed: %1").arg(r.toString()));
        return in.cmd == C::Halt ? dismiss(nothingPlays) : false;
    }
    const QVariantMap res = r.toVariant().toMap();
    if (res.value("handled").toBool()) {
        if (m_routeAt.contains(commandGen))
            UmpDebug::mark(QStringLiteral("voice-route %1 ms turn=%2").arg(actionAt-m_routeAt[commandGen]).arg(commandGen));
        UmpDebug::mark(QStringLiteral("voice-action %1 ms turn=%2").arg(UmpDebug::actionClock()-actionAt).arg(commandGen));
    }
    if (!res.value(QStringLiteral("handled")).toBool())                 // no player: the agents, as before
        return in.cmd == C::Halt ? dismiss(nothingPlays) : false;
    if (in.cmd == C::Sponsor) {
        m_lastQuick = 0;
        m_lastMedia.clear();
        if (res.value(QStringLiteral("pending")).toBool())
            setPhase(QStringLiteral("think"), 5000);
        else
            sponsorSkipResult(commandGen, false, res.value(QStringLiteral("label")).toString());
        return true;
    }
    if (in.cmd == C::Song && res.value(QStringLiteral("pending")).toBool()) {
        m_lastQuick = 0;
        m_lastMedia.clear();
        setPhase(QStringLiteral("think"), 25000);
        return true;
    }
    const QString done = res.value(QStringLiteral("done")).toString();
    const bool ok = res.value(QStringLiteral("ok"), true).toBool();
    const qint64 doneMs = res.value(QStringLiteral("ms")).toLongLong();
    const bool seek = done == QLatin1String("seek");
    QJsonObject glyph;
    QString line;
    int hold = 0;
    const QString label = res.value(QStringLiteral("label")).toString();
    if (done == QLatin1String("subs")) {             // the CC badge flips; the track's name beside it
        const bool on = res.value(QStringLiteral("on")).toBool();
        glyph = {{QStringLiteral("k"), QStringLiteral("cc")}, {QStringLiteral("var"), on ? QStringLiteral("on") : QStringLiteral("off")},
                 {QStringLiteral("ok"), ok}};
        line = !ok ? QStringLiteral("В этом файле нет субтитров")
             : on ? (label.isEmpty() ? QStringLiteral("Субтитры включены") : QStringLiteral("Субтитры: ") + label)
                  : QStringLiteral("Субтитры выключены");
    } else if (done == QLatin1String("dub")) {
        glyph = {{QStringLiteral("k"), QStringLiteral("dub")}, {QStringLiteral("ok"), ok}};
        line = ok ? QStringLiteral("Озвучка: ") + label : QStringLiteral("Другой озвучки нет");
    } else if (done == QLatin1String("speed")) {
        const double x = res.value(QStringLiteral("x"), 1.0).toDouble(), from = res.value(QStringLiteral("from"), 1.0).toDouble();
        glyph = {{QStringLiteral("k"), QStringLiteral("speed")}, {QStringLiteral("x"), x}, {QStringLiteral("from"), from},
                 {QStringLiteral("ok"), ok}};
        line = ok ? QStringLiteral("Скорость ") + VoiceMedia::rateLabel(x)
                  : x >= 2 ? QStringLiteral("Быстрее нельзя: 2×") : QStringLiteral("Медленнее нельзя: 0,5×");
    } else if (done == QLatin1String("sleep")) {     // a moon in a ring that will run down
        const int min = res.value(QStringLiteral("min")).toInt();
        if (min > 0) {
            const VoiceMedia::Label l = VoiceMedia::amountLabel(qint64(min) * 60000);
            glyph = {{QStringLiteral("k"), QStringLiteral("sleep")}, {QStringLiteral("v"), l.value}, {QStringLiteral("u"), l.unit}};
            line = QStringLiteral("Пауза через %1 %2").arg(l.value, l.unit);
        } else {
            glyph = {{QStringLiteral("k"), QStringLiteral("sleep")}, {QStringLiteral("var"), QStringLiteral("off")}};
            line = QStringLiteral("Таймер сна выключен");
        }
    } else if (done == QLatin1String("remain")) {    // the ring of what has played, the minutes left in it
        const qint64 left = std::max<qint64>(0, doneMs);
        const qint64 mins = (left + 30000) / 60000;
        const QString v = left < 60000 ? QString::number((left + 500) / 1000) : QString::number(mins);
        const QString u = left < 60000 ? QStringLiteral("сек") : QStringLiteral("мин");
        glyph = {{QStringLiteral("k"), QStringLiteral("remain")}, {QStringLiteral("v"), v}, {QStringLiteral("u"), u},
                 {QStringLiteral("frac"), res.value(QStringLiteral("frac")).toDouble()}, {QStringLiteral("ok"), ok}};
        line = !ok ? QStringLiteral("Длительность неизвестна")
                   : QStringLiteral("Осталось %1 %2 · до %3").arg(v, u, QTime::currentTime().addMSecs(int(left)).toString(QStringLiteral("H:mm")));
        hold = 4200;
    } else if (done == QLatin1String("song")) {      // a record spinning with the song's own cover
        glyph = {{QStringLiteral("k"), QStringLiteral("vinyl")}, {QStringLiteral("img"), res.value(QStringLiteral("cover")).toString()}};
        const QString title = res.value(QStringLiteral("title")).toString(), artist = res.value(QStringLiteral("artist")).toString();
        line = artist.isEmpty() ? QStringLiteral("«%1»").arg(title) : QStringLiteral("%1 — «%2»").arg(artist, title);
        hold = 5200 + int(line.size()) * 40;
    } else if (done == QLatin1String("lyrics")) {    // synced lyrics toggled in MusicPlayerScreen
        const bool on = res.value(QStringLiteral("on")).toBool();
        glyph = {{QStringLiteral("k"), QStringLiteral("cc")}, {QStringLiteral("var"), on ? QStringLiteral("on") : QStringLiteral("off")},
                 {QStringLiteral("ok"), ok}};
        line = !ok ? (label.isEmpty() ? QStringLiteral("Текст недоступен") : label)
             : on ? QStringLiteral("Текст песни включён") : QStringLiteral("Текст песни скрыт");
    } else if (done == QLatin1String("autoSkip")) {  // per-series auto-skip toggle
        const bool on = res.value(QStringLiteral("on")).toBool();
        glyph = {{QStringLiteral("k"), QStringLiteral("skip")}, {QStringLiteral("ok"), ok}};
        if (!ok) {
            line = label.isEmpty() ? QStringLiteral("Это настройка для сериала") : label;
        } else if (!label.isEmpty()) {
            line = on ? QStringLiteral("Автоперемотка включена: «%1»").arg(label)
                      : QStringLiteral("Автоперемотка выключена: «%1»").arg(label);
        } else {
            line = on ? QStringLiteral("Автоперемотка включена для этого сериала")
                      : QStringLiteral("Автоперемотка выключена для этого сериала");
        }
    } else if (done == QLatin1String("save")) {      // a heart dropping into a bookmark
        glyph = {{QStringLiteral("k"), QStringLiteral("save")}, {QStringLiteral("ok"), ok}};
        const QString what = res.value(QStringLiteral("what")).toString();
        line = res.value(QStringLiteral("already")).toBool() ? QStringLiteral("Уже в «Моё»: ") + what
                                                             : QStringLiteral("В «Моё»: ") + what;
    } else {
        glyph = {{QStringLiteral("k"), seek ? (doneMs < 0 ? QStringLiteral("back") : QStringLiteral("fwd"))
                                    : done == QLatin1String("resume") ? QStringLiteral("play") : done},
                 {QStringLiteral("ok"), ok}};
        if (seek) {
            const VoiceMedia::Label l = VoiceMedia::amountLabel(std::abs(doneMs));
            glyph.insert(QStringLiteral("v"), l.value);
            glyph.insert(QStringLiteral("u"), l.unit);
        }
        line = ok ? QString() : VoiceMedia::failCaption(done, res.value(QStringLiteral("music")).toBool());
    }
    if (hold <= 0) hold = line.isEmpty() ? kGlyphMs : kGlyphLineMs + int(line.size()) * 30;
    showGlyph(glyph, line, hold);
    UmpDebug::note(QStringLiteral("HAIKU media: %1%2 (silent%3)").arg(done, seek ? QStringLiteral(" %1 ms").arg(doneMs) : QString(),
                                                                      ok ? QString() : QStringLiteral(", could not")));
    // A bare «ещё» repeats the step just done, never one before it: not the volume of «тише» (the quick
    // window's path never reset it — «тише» → «следующая серия» → «ещё» made it quieter again; caught by the
    // Ear session's port, 17.10.2026), and not a jump from before a «пауза». «ещё» after «быстрее» is faster
    // again (a step, not an exact speed).
    m_lastQuick = 0;
    const bool speedStep = done == QLatin1String("speed") && in.rate <= 0;
    if (ok && (seek || done == QLatin1String("next") || done == QLatin1String("prev") || speedStep)) {
        m_lastMedia = done;
        m_lastMediaMs = seek ? doneMs : speedStep ? in.dir : 0;
        m_lastMediaAt = now;
        openWindow(kWindowMs, false, true);
    } else {
        m_lastMedia.clear();
    }
    if (gen > 0) feedback(gen, QStringLiteral("media"), done, ok, false);
    return true;
}

void Haiku::sponsorSkipResult(int gen, bool ok, const QString &line)
{
    const bool current = isCurrentCommand(gen);
    if (current) {
        showGlyph({{QStringLiteral("k"), QStringLiteral("skip")}, {QStringLiteral("ok"), ok}},
                  line, kGlyphLineMs + int(line.size()) * 30);
        UmpDebug::note(QStringLiteral("HAIKU media: sponsor — %1").arg(line));
    }
    feedback(gen, QStringLiteral("media"), QStringLiteral("sponsor"), current && ok, !current);
}

void Haiku::songRecognizeResult(int gen, bool ok, const QString &title, const QString &artist,
                                const QString &cover, const QString &error)
{
    const bool current = isCurrentCommand(gen);
    if (current) {
        if (ok && !title.isEmpty()) {
            QJsonObject glyph{{QStringLiteral("k"), QStringLiteral("vinyl")}, {QStringLiteral("img"), cover}};
            const QString line = artist.isEmpty() ? QStringLiteral("«%1»").arg(title)
                                                  : QStringLiteral("%1 — «%2»").arg(artist, title);
            showGlyph(glyph, line, 5600 + int(line.size()) * 40);
            UmpDebug::note(QStringLiteral("HAIKU media: song recognize — %1").arg(line));
        } else {
            const QString line = error.isEmpty() ? QStringLiteral("Не удалось узнать песню") : error;
            showGlyph({{QStringLiteral("k"), QStringLiteral("vinyl")}, {QStringLiteral("ok"), false}},
                      line, kGlyphLineMs + int(line.size()) * 30);
            UmpDebug::note(QStringLiteral("HAIKU media: song recognize miss — %1").arg(line));
        }
    }
    feedback(gen, QStringLiteral("media"), QStringLiteral("song"), current && ok, !current);
}

// Kids mode by voice (VoiceKids.h, docs/27-kids-mode.md stage 5): Main.qml's voiceKids() does it — enters the mode
// for anyone, leaves it only for a grown-up's voice Ear is sure of (KidsMode::exitByVoice), opens a kids title.
// Shown as a lock that closes or opens, or the clapperboard; a refusal is also SAID — the one asking may be a
// child who cannot read the card.
bool Haiku::kidsCommand(const QString &command, int gen, const Cmd &who, bool ear)
{
    const VoiceKids::Intent in = VoiceKids::parse(command);
    if (in.cmd == VoiceKids::Cmd::None || !m_kidsFn.isCallable()) return false;
    // A title, or the kids' songs, outside kids mode: the agents', as before («включи музыку» above all).
    if ((in.cmd == VoiceKids::Cmd::Play || in.cmd == VoiceKids::Cmd::Songs) && !m_kids) return false;
    const QJSValue r = m_kidsFn.call({QJSValue(VoiceKids::name(in.cmd)), QJSValue(in.query), QJSValue(who.spkId),
                                      QJSValue(who.spkName), QJSValue(who.spkP), QJSValue(ear)});
    if (r.isError()) {
        UmpDebug::note(QStringLiteral("HAIKU kids: voiceKids() failed: %1").arg(r.toString()));
        return false;
    }
    const QVariantMap res = r.toVariant().toMap();
    if (!res.value(QStringLiteral("handled")).toBool()) return false;
    QJsonObject glyph{{QStringLiteral("k"), res.value(QStringLiteral("k"), QStringLiteral("lock")).toString()}};
    if (const QString var = res.value(QStringLiteral("var")).toString(); !var.isEmpty()) glyph.insert(QStringLiteral("var"), var);
    const QString line = res.value(QStringLiteral("line")).toString(), say = res.value(QStringLiteral("say")).toString();
    // Scores and codes only, never the words (handleText's rule).
    UmpDebug::note(QStringLiteral("HAIKU kids: %1 → %2/%3%4 (spk %5 p=%6, Ear %7)")
                       .arg(VoiceKids::name(in.cmd), glyph.value(QStringLiteral("k")).toString(), glyph.value(QStringLiteral("var")).toString(),
                            say.isEmpty() ? QStringLiteral(", silent") : QStringLiteral(", said"),
                            who.spkName.isEmpty() ? QStringLiteral("?") : who.spkName)
                       .arg(who.spkP, 0, 'f', 2).arg(ear ? QStringLiteral("deciding") : QStringLiteral("not deciding")));
    m_lastMedia.clear();
    m_lastQuick = 0;
    if (!say.isEmpty()) {
        // The glyph stays on the card while he speaks (UmpTroy shows a "glyph" card in any phase).
        m_card = QStringLiteral("glyph");
        m_cardData = QString::fromUtf8(QJsonDocument(glyph).toJson(QJsonDocument::Compact));
        finish(say, QStringLiteral("kids"), nowMs(), gen);
    } else {
        showGlyph(glyph, line, line.isEmpty() ? kGlyphMs : kSceneMs + int(line.size()) * 40);
    }
    if (gen > 0) feedback(gen, QStringLiteral("scene"), QStringLiteral("kids_") + VoiceKids::name(in.cmd),
                          res.value(QStringLiteral("ok"), true).toBool(), false);
    return true;
}

void Haiku::setKidsHandler(const QJSValue &fn)
{
    m_kidsFn = fn;
}

void Haiku::setKids(bool on)
{
    if (on == m_kids) return;
    m_kids = on;
    UmpDebug::note(QStringLiteral("HAIKU kids mode %1: GPT %2").arg(on ? QStringLiteral("on") : QStringLiteral("off"),
                       on ? QStringLiteral("is told a child may be asking") : QStringLiteral("as usual")));
}

void Haiku::showGlyph(const QJsonObject &glyph, const QString &line, int holdMs)
{
    m_card = QStringLiteral("glyph");
    m_cardData = QString::fromUtf8(QJsonDocument(glyph).toJson(QJsonDocument::Compact));
    m_answer = line;
    m_speechMs = 0;
    setPhase(QStringLiteral("glyph"), holdMs);
}

bool Haiku::sceneInstead(const QString &command, const QString &speech, const QString &who, qint64 startedMs,
                         QString *kindOut)
{
    const VoiceScene::Scene sc = VoiceScene::fromAnswer(command, speech);
    if (sc.kind.isEmpty()) return false;
    if (kindOut) *kindOut = sc.kind;
    UmpDebug::note(QStringLiteral("HAIKU answer (%1, %2 ms, silent scene %3%4): %5")
                       .arg(who).arg(nowMs() - startedMs)
                       .arg(sc.kind, sc.variant.isEmpty() ? QString() : QStringLiteral("/") + sc.variant)
                       .arg(speech.trimmed()));
    const int hold = kSceneMs + int(sc.line.size()) * 60;
    showBubble(sc.line.isEmpty() ? speech.trimmed() : sc.line, QStringLiteral("answer"), hold);
    if (sc.kind == QLatin1String("lights") && sc.count <= 1) {   // one room: the bulb, as for the local agent's lights
        m_answer = sc.line;
        m_card = QStringLiteral("light");
        m_cardData = sc.variant == QLatin1String("off") ? QStringLiteral("off") : QStringLiteral("on");
        m_speechMs = 0;
        setPhase(QStringLiteral("light"), hold);
        return true;
    }
    QJsonObject glyph{{QStringLiteral("k"), sc.kind}};
    if (!sc.variant.isEmpty()) glyph.insert(QStringLiteral("var"), sc.variant);
    if (sc.count > 0) glyph.insert(QStringLiteral("n"), sc.count);
    if (sc.temp > -100) glyph.insert(QStringLiteral("deg"), sc.temp);
    showGlyph(glyph, sc.line, hold);
    return true;
}

bool Haiku::pictureInstead(const QString &command, const QString &speech, const QString &who, qint64 startedMs,
                           bool followUp)
{
    const VoiceScene::Scene sc = VoiceScene::answerPicture(command, speech);
    if (sc.kind.isEmpty()) return false;
    UmpDebug::note(QStringLiteral("HAIKU answer (%1, %2 ms, silent picture %3): %4")
                       .arg(who).arg(nowMs() - startedMs).arg(sc.kind, speech.trimmed()));
    QJsonObject glyph{{QStringLiteral("k"), sc.kind}};
    if (sc.kind == QLatin1String("vacWhere")) glyph.insert(QStringLiteral("room"), sc.room);
    if (sc.kind == QLatin1String("thermo")) {
        glyph.insert(QStringLiteral("deg"), sc.temp);
        glyph.insert(QStringLiteral("v"), sc.variant);
    }
    if (sc.kind == QLatin1String("huh")) {
        // A nameless follow-up that GPT could not understand («Не расслышал») is usually room chatter or
        // TV dialogue — fade out instead of opening a fresh non-followup question window.
        if (followUp) {
            m_answer.clear();
            setPhase(QStringLiteral("cancel"), 900);
            return true;
        }
        // He did not catch it: the spark tilts its head under a «?» for as long as the repeat may come —
        // the same window his spoken «Что сделать?» would have opened (no voice to outlast here).
        const int window = kWindowMs + int(sc.line.size()) * 70;
        showBubble(sc.line, QStringLiteral("answer"), window);
        showGlyph(glyph, sc.line, window);
        openWindow(window, false, false);
        return true;
    }
    const int hold = kSceneMs + 1500 + int(sc.line.size()) * 60;
    showBubble(sc.line, QStringLiteral("answer"), hold);
    showGlyph(glyph, sc.line, hold);
    return true;
}

bool Haiku::localAnswer(const QString &command, int gen)
{
    if (VoiceScene::timeAsked(command)) {           // the hands spin round to the time
        const QTime t = QTime::currentTime();
        UmpDebug::note(QStringLiteral("HAIKU time: a clock (silent)"));
        showGlyph(QJsonObject{{QStringLiteral("k"), QStringLiteral("clock")}, {QStringLiteral("h"), t.hour()},
                              {QStringLiteral("m"), t.minute()}},
                  t.toString(QStringLiteral("H:mm")), kSceneMs);
        feedback(gen, QStringLiteral("scene"), QStringLiteral("clock"), true, false);
        return true;
    }
    if (VoiceScene::hello(command)) {               // the spark waves, then listens — no «Да, слушаю»
        UmpDebug::note(QStringLiteral("HAIKU hello: the spark waves and listens (silent)"));
        showGlyph(QJsonObject{{QStringLiteral("k"), QStringLiteral("wave")}}, QString(), 2600);
        openWindow(kWakeWindowMs, true, false);
        const int g = m_gen;
        QTimer::singleShot(1800, this, [this, g] {
            if (g != m_gen || !m_window.isActive() || m_phase != QLatin1String("glyph")) return;
            m_card.clear();                // the spark again (a "glyph" card would keep the wave up)
            m_cardData.clear();
            m_answer.clear();
            setPhase(QStringLiteral("listen"), m_window.remainingTime());
        });
        feedback(gen, QStringLiteral("scene"), QStringLiteral("hello"), true, false);
        return true;
    }
    return false;
}

// The house answered GET /api/: 200, or any 4xx (a refused token is still HA speaking). A 5xx is not it:
// Ear's proxy at haiku/url says 502 when HA behind it is down (the Ear session, 17.10.2026).
static bool houseAnswered(QNetworkReply *r)
{
    const int status = r->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt();
    return r->error() == QNetworkReply::NoError || (status > 0 && status < 500);
}

void Haiku::agentFailed(int gen)
{
    get(QStringLiteral("/api/"), 5000, [this, gen](QNetworkReply *r) {
        if (gen != m_gen) return;
        if (houseAnswered(r)) {                     // the house answers: the agent failed
            showBubble(QStringLiteral("Не получилось: Home Assistant не ответил"), QStringLiteral("error"), 6000);
            m_answer = QStringLiteral("Не получилось: Home Assistant не ответил");
            setPhase(QStringLiteral("error"), 6000);
            return;
        }
        UmpDebug::note(QStringLiteral("HAIKU no link to the house (%1): the plug is out").arg(r->errorString()));
        if (m_lostAt == 0) m_lostAt = nowMs();
        showBubble(QStringLiteral("Нет связи с домом"), QStringLiteral("error"), 5000);
        showGlyph(QJsonObject{{QStringLiteral("k"), QStringLiteral("plug")}, {QStringLiteral("var"), QStringLiteral("out")}},
                  QStringLiteral("Нет связи с домом"), 5000);
        m_probe.start();
    });
}

void Haiku::probeLink()
{
    if (m_lostAt == 0 || nowMs() - m_lostAt > 30 * 60 * 1000) { m_probe.stop(); m_lostAt = 0; return; }
    get(QStringLiteral("/api/"), 5000, [this](QNetworkReply *r) {
        if (!houseAnswered(r) || m_lostAt == 0) return;   // still none (a 502 from Ear's proxy included)
        m_probe.stop();
        const qint64 lost = m_lostAt;
        m_lostAt = 0;
        UmpDebug::note(QStringLiteral("HAIKU the house is back after %1 s").arg((nowMs() - lost) / 1000));
        // The plug goes back in only on a free card and soon after it went out: an hour later, out of
        // nowhere, it would only puzzle.
        const bool free = m_phase.isEmpty() || m_phase == QLatin1String("done")
                          || (m_phase == QLatin1String("glyph") && !m_stickyUp);
        if (free && nowMs() - lost < 10 * 60 * 1000)
            showGlyph(QJsonObject{{QStringLiteral("k"), QStringLiteral("plug")}, {QStringLiteral("var"), QStringLiteral("in")}},
                      QStringLiteral("Связь с домом есть"), 3000);
    });
}

void Haiku::house(const QVariant &arg)
{
    const QVariantMap a = arg.toMap();
    if (a.contains(QStringLiteral("clear"))) {      // {clear: key}: what it said is over (the floor is dry)
        const QString key = a.value(QStringLiteral("clear")).toString();
        if (!m_sticky.isEmpty() && m_sticky.value(QStringLiteral("key")).toString() == key) {
            UmpDebug::note(QStringLiteral("HAIKU house: «%1» is over").arg(key));
            m_sticky.clear();
            if (m_stickyUp) { m_stickyUp = false; setPhase(QStringLiteral("cancel"), 900); }
        }
        if (m_houseNext.value(QStringLiteral("key")).toString() == key) m_houseNext.clear();
        return;
    }
    const qint64 at = a.value(QStringLiteral("at")).toLongLong();
    const int ttl = a.value(QStringLiteral("ttl"), 120).toInt();
    if (at > 0 && nowMs() / 1000 - at > ttl) {      // the app was away (another app in front): old news
        UmpDebug::note(QStringLiteral("HAIKU house: «%1» dropped, %2 s old").arg(a.value(QStringLiteral("glyph")).toMap()
                           .value(QStringLiteral("k")).toString()).arg(nowMs() / 1000 - at));
        return;
    }
    if (a.value(QStringLiteral("sticky")).toBool()) m_sticky = a;
    // A conversation on the card goes on undisturbed; this goes up when it ends (m_phaseTimer).
    const bool busy = m_enrolling || m_phase == QLatin1String("listen") || m_phase == QLatin1String("think")
                      || m_phase == QLatin1String("answer") || m_phase == QLatin1String("speak") || m_window.isActive();
    if (busy) {
        UmpDebug::note(QStringLiteral("HAIKU house: «%1» waits for the conversation").arg(a.value(QStringLiteral("glyph")).toMap()
                           .value(QStringLiteral("k")).toString()));
        if (!a.value(QStringLiteral("sticky")).toBool()) m_houseNext = a;
        return;
    }
    showHouse(a);
}

void Haiku::showHouse(const QVariantMap &a)
{
    // Remote action "troysay" (Main.qml): no glyph — Трой says the line out loud, as an answer.
    if (const QString say = a.value(QStringLiteral("say")).toString(); !say.isEmpty()) {
        UmpDebug::note(QStringLiteral("HAIKU house says: %1").arg(say));
        m_heard.clear();
        m_card.clear();
        m_cardData.clear();
        finish(say, QStringLiteral("house"), nowMs(), ++m_gen);
        return;
    }
    const QJsonObject glyph = QJsonObject::fromVariantMap(a.value(QStringLiteral("glyph")).toMap());
    const QString line = a.value(QStringLiteral("line")).toString();
    const bool sticky = a.value(QStringLiteral("sticky")).toBool();
    // Sticky: hours — HA takes it back ({clear}) or a key does.
    const int hold = sticky ? 4 * 3600 * 1000 : a.value(QStringLiteral("hold"), kSceneMs + 1500 + int(line.size()) * 60).toInt();
    UmpDebug::note(QStringLiteral("HAIKU house: «%1»%2: %3").arg(glyph.value(QStringLiteral("k")).toString(),
                                                                 sticky ? QStringLiteral(" (sticky)") : QString(), line));
    m_heard.clear();
    showBubble(line, QStringLiteral("answer"), std::min(hold, 30000));
    showGlyph(glyph, line, hold);
    m_stickyUp = sticky;
}

bool Haiku::eventFilter(QObject *obj, QEvent *ev)
{
    // Back on the remote while he answers (the owner, 19.10.2026: «кнопка Назад должна сразу прерывать
    // озвучку»): the voice stops, an answer still on its way never plays (m_gen), the card goes. The key does
    // nothing else — the player or the page under the card stays; the next press is an ordinary Back.
    if (ev->type() == QEvent::KeyRelease && m_eatBackRelease) {
        const int k = static_cast<QKeyEvent *>(ev)->key();
        if (k == Qt::Key_Back || k == Qt::Key_Escape) { m_eatBackRelease = false; return true; }
    }
    if (ev->type() == QEvent::KeyPress) {
        const int k = static_cast<QKeyEvent *>(ev)->key();
        // The whole conversation, not only his voice (the owner again, 28.10.2026: «кнопка Назад по-прежнему не
        // прекращает диалог»): in the window after his answer or question, or after the name alone, the card says
        // «слушаю» and any phrase in the room still went to Claude as a follow-up — and Back fell through to the
        // page under the card. Now Back there ends it all: the window, a phrase already begun in it (earCommand
        // counts window phrases by when they began — m_windowUntil = 0 counts none), Claude's conversation.
        const bool dialog = m_liveVoice || m_speaking || m_phase == QLatin1String("think") || m_phase == QLatin1String("answer")
                            || m_phase == QLatin1String("speak") || m_phase == QLatin1String("listen") || m_window.isActive();
        if ((k == Qt::Key_Back || k == Qt::Key_Escape) && dialog && !m_enrolling) {
            if (m_liveVoice) {
                sendEar(EarLiveControl, {{QStringLiteral("op"), QStringLiteral("stop")}});
                m_liveVoice = false;
                m_liveStopPending = true;
            }
            UmpDebug::note(QStringLiteral("HAIKU hushed by Back (phase %1%2%3)").arg(m_phase,
                               m_speaking ? QStringLiteral(", speaking") : QString(),
                               m_window.isActive() ? QStringLiteral(", window open") : QString()));
            ++m_gen;
            dropHeld();
            stopSpeaking();
            if (m_window.isActive()) closeWindow();
            m_windowUntil = 0;
            if (!m_wakeUtt.isEmpty() && m_wakeUtt != QLatin1String("ptt")) m_hushedUtt = m_wakeUtt;
            m_wakeUtt.clear();
            m_wakeTentative = false;
            // Claude's conversation is kept (APK 93): Back was pressed after nearly every answer only to take the
            // card away (15 times in 31.10–04.11), and each time Claude forgot the talk — 04.11 09:35 «ну так что
            // ты ищешь инструкцию» 10 s after Back → «Не понял, к какому устройству». «новый разговор» ends it.
            m_answer.clear();
            m_card.clear();
            m_cardData.clear();
            setPhase(QStringLiteral("cancel"), 900);
            m_eatBackRelease = true;
            return true;
        }
    }
    if (ev->type() == QEvent::KeyPress && m_stickyUp) {
        UmpDebug::note(QStringLiteral("HAIKU house: the sticky card taken away by a key"));
        m_sticky.clear();
        m_stickyUp = false;
        setPhase(QStringLiteral("cancel"), 900);
        return true;                                 // the key only takes the card away
    }
    return QObject::eventFilter(obj, ev);
}

void Haiku::setMediaHandler(const QJSValue &fn)
{
    m_mediaFn = fn;
}

void Haiku::uiDone(const QString &kind, int ms, bool ok)
{
    if (m_phase != QLatin1String("think")) return;   // the phone remote or a key, not an agent at work
    m_uiGen = m_gen;
    UmpDebug::note(QStringLiteral("HAIKU media: %1 done from the remote queue while the agent works — its answer stays silent").arg(kind));
    QJsonObject glyph{{QStringLiteral("k"), kind}, {QStringLiteral("ok"), ok}};
    if (kind == QLatin1String("fwd") || kind == QLatin1String("back")) {
        const VoiceMedia::Label l = VoiceMedia::amountLabel(std::abs(ms));
        glyph.insert(QStringLiteral("v"), l.value);
        glyph.insert(QStringLiteral("u"), l.unit);
    }
    showGlyph(glyph, QString(), kGlyphMs);
}

// Lights switched on or off by the local agent: no voice — the owner asked for a bulb on screen
// instead. Only when everything it touched is a light and the command says which way («включи» /
// «выключи»); anything else (a scene, «переключи», a switch) is answered as before.
bool Haiku::lightOnly(const QJsonObject &resp, const QString &command, const QString &speech, qint64 startedMs)
{
    const QJsonArray done = resp.value(QStringLiteral("data")).toObject().value(QStringLiteral("success")).toArray();
    int lights = 0;
    for (const QJsonValue &v : done) {
        const QJsonObject t = v.toObject();
        if (t.value(QStringLiteral("type")).toString() != QStringLiteral("entity")) continue;
        if (!t.value(QStringLiteral("id")).toString().startsWith(QStringLiteral("light."))) return false;
        ++lights;
    }
    if (!lights) return false;
    const QString n = normalize(command);
    const bool off = n.contains(QStringLiteral("выключ")) || n.contains(QStringLiteral("отключ"))
                  || n.contains(QStringLiteral("погас")) || n.contains(QStringLiteral("туши"));
    const bool on = !off && (n.contains(QStringLiteral("включ")) || n.contains(QStringLiteral("зажг"))
                             || n.contains(QStringLiteral("зажеч")));
    if (!off && !on) return false;
    QString caption = speech.trimmed();
    caption.remove(QRegularExpression(QStringLiteral("^(готово|хорошо|сделано|окей|ок)[,.!]?\\s*"),
                                      QRegularExpression::CaseInsensitiveOption));
    if (caption.isEmpty()) caption = on ? QStringLiteral("Свет включён") : QStringLiteral("Свет выключен");
    caption[0] = caption[0].toUpper();
    UmpDebug::note(QStringLiteral("HAIKU answer (local, %1 ms, silent): light %2, %3 lamp(s)")
                       .arg(QDateTime::currentMSecsSinceEpoch() - startedMs)
                       .arg(on ? QStringLiteral("on") : QStringLiteral("off")).arg(lights));
    showBubble(caption, QStringLiteral("answer"), 3000);
    m_answer = caption;
    m_card = QStringLiteral("light");
    m_cardData = on ? QStringLiteral("on") : QStringLiteral("off");
    setPhase(QStringLiteral("light"), 2900);
    return true;
}

// Weather at home (HA's own forecast entity) — answered here: a card on screen and two short spoken
// sentences, faster than any agent. Only a phrase that is all about the weather (APK 74): every word is a
// weather word, whole, or one that goes with it (when, how much, «ли», «будет»). Until then a stem anywhere
// counted, and «как заморозить баклажан» (мороз), «погоди», «дождись», «унесённые ветром», «сколько градусов
// в морозилке», «я не говорила про погоду» got the forecast (the owner, 24.10.2026). Anything else — a room,
// another city, the weekend, a recipe — goes to the agents, who can answer it; this card cannot.
// (tools/troy_ear/haiku_port.py has the same lists.)
bool Haiku::isWeather(const QString &command) const
{
    static const QRegularExpression wx(QStringLiteral(
        "^(погод(а|ы|е|у|ой|ка|ку)|прогноз(а|у|ом|ы|е)?|улице|окном|снаружи"
        "|дожд(ь|я|ю|ем|и|ей|ик|ика|ливо|ливый|ливая|ливое)|снег(а|у|ом|е|опад|опада)?|снежно"
        "|зонт(а|у|ом|ик|ика)?|осадк(и|ов|ах)|ветер|ветерок|ветр(а|у|ом|е|ено|еный|еная|еное)"
        "|мороз(а|у|ом|ы|ов|но|ец)?|гроз(а|ы|у|ой|е))$"));
    static const QStringList rest = {
        QStringLiteral("какая"), QStringLiteral("какой"), QStringLiteral("какое"), QStringLiteral("какие"),
        QStringLiteral("каков"), QStringLiteral("какова"), QStringLiteral("как"), QStringLiteral("что"),
        QStringLiteral("сколько"), QStringLiteral("ли"), QStringLiteral("будет"), QStringLiteral("будут"),
        QStringLiteral("ожидается"), QStringLiteral("ожидаются"), QStringLiteral("обещают"), QStringLiteral("идет"),
        QStringLiteral("пойдет"), QStringLiteral("сейчас"), QStringLiteral("сегодня"), QStringLiteral("завтра"),
        QStringLiteral("утром"), QStringLiteral("днем"), QStringLiteral("вечером"), QStringLiteral("ночью"),
        QStringLiteral("там"), QStringLiteral("тут"), QStringLiteral("у"), QStringLiteral("нас"),
        QStringLiteral("на"), QStringLiteral("за"), QStringLiteral("в"), QStringLiteral("с"),
        QStringLiteral("по"), QStringLiteral("о"), QStringLiteral("про"), QStringLiteral("без"),
        QStringLiteral("минске"), QStringLiteral("а"), QStringLiteral("и"), QStringLiteral("ну"),
        QStringLiteral("так"), QStringLiteral("слушай"), QStringLiteral("скажи"), QStringLiteral("подскажи"),
        QStringLiteral("расскажи"), QStringLiteral("покажи"), QStringLiteral("пожалуйста"), QStringLiteral("мне"),
        QStringLiteral("нужен"), QStringLiteral("нужно"), QStringLiteral("надо"), QStringLiteral("можно"),
        QStringLiteral("брать"), QStringLiteral("взять"), QStringLiteral("одеться"), QStringLiteral("одеваться"),
        QStringLiteral("градусов"), QStringLiteral("градуса"), QStringLiteral("температура"), QStringLiteral("сильный"),
        QStringLiteral("холодно"), QStringLiteral("тепло"), QStringLiteral("жарко"), QStringLiteral("прохладно"),
        QStringLiteral("трой"),
        // APK 83: the days the weather screen shows (forecastSpan) — «прогноз на неделю», «погода на выходные»
        QStringLiteral("неделю"), QStringLiteral("неделя"), QStringLiteral("неделе"), QStringLiteral("недели"),
        QStringLiteral("недель"), QStringLiteral("недельку"), QStringLiteral("месяц"), QStringLiteral("месяца"),
        QStringLiteral("месяце"), QStringLiteral("выходные"), QStringLiteral("выходных"), QStringLiteral("выходными"),
        QStringLiteral("субботу"), QStringLiteral("суббота"), QStringLiteral("субботы"), QStringLiteral("воскресенье"),
        QStringLiteral("послезавтра"), QStringLiteral("дням"), QStringLiteral("дни"), QStringLiteral("дней"),
        QStringLiteral("дня"), QStringLiteral("денька"), QStringLiteral("ближайшие"), QStringLiteral("ближайшую"),
        QStringLiteral("ближайший"), QStringLiteral("ближайшее"), QStringLiteral("ближайшей"), QStringLiteral("следующую"),
        QStringLiteral("следующей"), QStringLiteral("следующие"), QStringLiteral("следующий"), QStringLiteral("эту"),
        QStringLiteral("этой"), QStringLiteral("эти"), QStringLiteral("всю"), QStringLiteral("весь"),
        QStringLiteral("целый"), QStringLiteral("целую"), QStringLiteral("вперед"), QStringLiteral("открой"),
        QStringLiteral("два"), QStringLiteral("две"), QStringLiteral("три"), QStringLiteral("четыре"),
        QStringLiteral("пять"), QStringLiteral("шесть"), QStringLiteral("семь"), QStringLiteral("десять"),
        QStringLiteral("четырнадцать"), QStringLiteral("пятнадцать"), QStringLiteral("тридцать")};
    static const QRegularExpression digits(QStringLiteral("^\\d{1,2}$"));
    bool weatherWord = false;
    for (const QString &w : normalize(command).split(QLatin1Char(' '), Qt::SkipEmptyParts)) {
        if (wx.match(w).hasMatch()) weatherWord = true;
        else if (!rest.contains(w) && !digits.match(w).hasMatch()) return false;
    }
    return weatherWord;
}

void Haiku::weather(const QString &command, int gen, qint64 startedMs)
{
    weather(command, gen, startedMs, WxAsk());
}

void Haiku::weather(const QString &command, int gen, qint64 startedMs, WxAsk ask)
{
    if (ask.span < 0) ask.span = forecastSpan(command, &ask.sel, &ask.selN);
    const QString entity = setting("weather", QStringLiteral("weather.forecast_home_assistant"));
    // a newer command came meanwhile (the remote action has none of its own: only a newer one of its kind drops it)
    auto stale = [this, gen, ask] { return ask.silent ? false : gen != m_gen; };
    get(QStringLiteral("/api/states/") + entity, 10000, [this, entity, command, gen, startedMs, ask, stale](QNetworkReply *st) {
        if (stale()) { feedback(gen, QStringLiteral("weather"), QString(), true, true); return; }
        if (st->error() != QNetworkReply::NoError) {
            if (ask.silent) {   // the screen still has the gateway's month
                UmpDebug::note(QStringLiteral("HAIKU weather screen: %1 unavailable (%2)").arg(entity, st->errorString()));
                weatherLong(QJsonObject(), QJsonArray(), QJsonArray(), ask, gen, startedMs);
                return;
            }
            UmpDebug::note(QStringLiteral("HAIKU weather: %1 unavailable (%2), asking the agents").arg(entity, st->errorString()));
            converse(command, false, startedMs, gen);
            return;
        }
        const QJsonObject state = replyJson(st);
        auto forecast = [this, entity](const char *type, Done done) {
            const QJsonObject body{{QStringLiteral("entity_id"), entity}, {QStringLiteral("type"), QLatin1String(type)}};
            post(QStringLiteral("/api/services/weather/get_forecasts?return_response"),
                 QJsonDocument(body).toJson(QJsonDocument::Compact), "application/json", 10000, std::move(done));
        };
        forecast("hourly", [this, forecast, entity, state, command, gen, startedMs, ask, stale](QNetworkReply *h) {
            if (stale()) { feedback(gen, QStringLiteral("weather"), QString(), true, true); return; }
            const QJsonArray hours = replyJson(h).value(QStringLiteral("service_response")).toObject().value(entity)
                                         .toObject().value(QStringLiteral("forecast")).toArray();
            forecast("daily", [this, entity, state, hours, command, gen, startedMs, ask, stale](QNetworkReply *d) {
                if (stale()) { feedback(gen, QStringLiteral("weather"), QString(), true, true); return; }
                const QJsonArray days = replyJson(d).value(QStringLiteral("service_response")).toObject().value(entity)
                                            .toObject().value(QStringLiteral("forecast")).toArray();
                if (ask.span > 0) weatherLong(state, hours, days, ask, gen, startedMs);
                else weatherShow(command, state, hours, days, gen, startedMs);
            });
        });
    });
}

void Haiku::forecast(const QVariant &arg)
{
    const QVariantMap a = arg.toMap();
    WxAsk ask;
    ask.span = std::clamp(a.value(QStringLiteral("days"), 7).toInt(), 1, 30);
    ask.sel = a.value(QStringLiteral("sel"), -1).toInt();
    ask.selN = ask.sel >= 0 ? 1 : 0;
    ask.silent = true;
    ask.say = a.value(QStringLiteral("say")).toBool();
    UmpDebug::note(QStringLiteral("HAIKU weather screen (remote): %1 days%2").arg(ask.span).arg(ask.say ? ", spoken" : ""));
    weather(QString(), -1, QDateTime::currentMSecsSinceEpoch(), ask);
}

// The gateway's month for the home (HA's /api/config has its place). Nothing — no gateway, no answer within 8 s —
// is an empty list: the screen then has HA's week alone.
void Haiku::weatherMonth(std::function<void(const QJsonObject &)> done)
{
    const QString base = umpGatewayBase();
    if (base.isEmpty()) { done(QJsonObject()); return; }
    auto ask = [this, base, done] {
        QNetworkRequest req(QUrl(QStringLiteral("%1/api/weather/month?lat=%2&lon=%3")
                                     .arg(base, QString::number(m_homeLat, 'f', 4), QString::number(m_homeLon, 'f', 4))));
        applyGatewayAuth(req);
        req.setTransferTimeout(8000);
        QNetworkReply *r = m_nam.get(req);
        connect(r, &QNetworkReply::finished, this, [r, done] {
            r->deleteLater();
            const auto response = QJsonDocument::fromJson(r->readAll()).object();
            done(response);
        });
    };
    if (m_homeKnown) { ask(); return; }
    get(QStringLiteral("/api/config"), 8000, [this, ask, done](QNetworkReply *r) {
        const QJsonObject c = replyJson(r);
        if (r->error() != QNetworkReply::NoError || !c.value(QStringLiteral("latitude")).isDouble()) { done(QJsonObject()); return; }
        m_homeLat = c.value(QStringLiteral("latitude")).toDouble();
        m_homeLon = c.value(QStringLiteral("longitude")).toDouble();
        m_homeKnown = true;
        ask();
    });
}

void Haiku::weatherLong(const QJsonObject &state, const QJsonArray &hours, const QJsonArray &days, WxAsk ask,
                        int gen, qint64 startedMs)
{
    weatherMonth([this, state, hours, days, ask, gen, startedMs](const QJsonObject &weatherReply) {
        const auto month = weatherReply.value("days").toArray();
        if (!ask.silent && gen != m_gen) { feedback(gen, QStringLiteral("weather"), QString(), true, true); return; }
        const QJsonObject attrs = state.value(QStringLiteral("attributes")).toObject();
        // HA's wind in its own unit → m/s
        const QString wu = attrs.value(QStringLiteral("wind_speed_unit")).toString();
        auto ms = [wu](const QJsonValue &v) -> double {
            if (!v.isDouble()) return -1;
            const double x = v.toDouble();
            if (wu == QLatin1String("m/s")) return x;
            if (wu == QLatin1String("mph")) return x * 0.44704;
            if (wu == QLatin1String("kn")) return x * 0.514444;
            return x / 3.6;                                             // km/h, HA's metric default
        };
        auto num = [](const QJsonValue &v) { return v.isDouble() ? v.toDouble() : -1.0; };
        static const char *wdShort[] = {"", "пн", "вт", "ср", "чт", "пт", "сб", "вс"};
        static const char *wdLong[] = {"", "Понедельник", "Вторник", "Среда", "Четверг", "Пятница", "Суббота", "Воскресенье"};
        static const char *months[] = {"", "января", "февраля", "марта", "апреля", "мая", "июня", "июля", "августа",
                                       "сентября", "октября", "ноября", "декабря"};
        const QDate today = QDate::currentDate();
        // date → day; HA's (met.no) first, the gateway's after HA's last day — and its rain chance where HA has none
        QMap<QDate, QVariantMap> byDate;
        auto day = [&](const QDate &at, const QString &cond, double hi, double lo, double precip, double prob, double wind,
                       bool trend) {
            QVariantMap d;
            const int i = int(today.daysTo(at));
            d[QStringLiteral("date")] = at.toString(Qt::ISODate);
            d[QStringLiteral("wd")] = QString::fromUtf8(wdShort[at.dayOfWeek()]);
            d[QStringLiteral("wdLong")] = QString::fromUtf8(wdLong[at.dayOfWeek()]);
            d[QStringLiteral("dn")] = at.day();
            d[QStringLiteral("mon")] = QString::fromUtf8(months[at.month()]);
            d[QStringLiteral("label")] = i == 0 ? QStringLiteral("Сегодня") : i == 1 ? QStringLiteral("Завтра") : QString();
            d[QStringLiteral("cond")] = cond;
            d[QStringLiteral("text")] = conditionText(cond);
            d[QStringLiteral("hi")] = qRound(hi);
            d[QStringLiteral("lo")] = qRound(lo);
            d[QStringLiteral("precip")] = precip < 0 ? -1.0 : std::round(precip * 10) / 10;
            d[QStringLiteral("prob")] = prob < 0 ? -1 : qRound(prob);
            d[QStringLiteral("wind")] = wind < 0 ? -1.0 : std::round(wind * 10) / 10;
            d[QStringLiteral("trend")] = trend;
            d[QStringLiteral("weekend")] = at.dayOfWeek() >= 6;
            return d;
        };
        QDate lastHa;
        for (const QJsonValue &v : days) {
            const QJsonObject o = v.toObject();
            const QDate at = QDateTime::fromString(o.value(QStringLiteral("datetime")).toString(), Qt::ISODate).toLocalTime().date();
            if (!at.isValid() || at < today || !o.value(QStringLiteral("temperature")).isDouble()) continue;
            byDate.insert(at, day(at, o.value(QStringLiteral("condition")).toString(), o.value(QStringLiteral("temperature")).toDouble(),
                                  num(o.value(QStringLiteral("templow"))), num(o.value(QStringLiteral("precipitation"))),
                                  num(o.value(QStringLiteral("precipitation_probability"))), ms(o.value(QStringLiteral("wind_speed"))), false));
            if (!lastHa.isValid() || at > lastHa) lastHa = at;
        }
        for (const QJsonValue &v : month) {
            const QJsonObject o = v.toObject();
            const QDate at = QDate::fromString(o.value(QStringLiteral("date")).toString(), Qt::ISODate);
            if (!at.isValid() || at < today) continue;
            if (byDate.contains(at)) {
                QVariantMap &d = byDate[at];
                if (d.value(QStringLiteral("prob")).toInt() < 0 && o.value(QStringLiteral("prob")).isDouble())
                    d[QStringLiteral("prob")] = o.value(QStringLiteral("prob")).toInt();
                continue;
            }
            if (lastHa.isValid() && at < lastHa) continue;
            byDate.insert(at, day(at, o.value(QStringLiteral("cond")).toString(), o.value(QStringLiteral("hi")).toDouble(),
                                  o.value(QStringLiteral("lo")).toDouble(), num(o.value(QStringLiteral("precip"))),
                                  num(o.value(QStringLiteral("prob"))), num(o.value(QStringLiteral("wind"))),
                                  o.value(QStringLiteral("trend")).toBool()));
        }
        // The days asked for: the voice tells exactly those; the screen shows them too, a week's view keeping the
        // month behind OK (the month's view is a calendar of any length).
        const int span = std::clamp(ask.span, 1, 30);
        const int shown = span > 7 ? span : 30;
        QVariantList list;
        int trendFrom = -1;
        for (auto it = byDate.cbegin(); it != byDate.cend() && list.size() < shown; ++it) {
            if (trendFrom < 0 && it->value(QStringLiteral("trend")).toBool()) trendFrom = int(list.size());
            list << *it;
        }
        QVariantList hourList;
        for (const QJsonValue &v : hours) {
            const QJsonObject o = v.toObject();
            const QDateTime at = QDateTime::fromString(o.value(QStringLiteral("datetime")).toString(), Qt::ISODate).toLocalTime();
            if (!at.isValid() || !o.value(QStringLiteral("temperature")).isDouble()) continue;
            const int h = at.time().hour();
            hourList << QVariantMap{{QStringLiteral("date"), at.date().toString(Qt::ISODate)},
                                    {QStringLiteral("h"), at.toString(QStringLiteral("HH:mm"))},
                                    {QStringLiteral("t"), qRound(o.value(QStringLiteral("temperature")).toDouble())},
                                    {QStringLiteral("cond"), o.value(QStringLiteral("condition")).toString()},
                                    {QStringLiteral("prob"), qRound(num(o.value(QStringLiteral("precipitation_probability"))))},
                                    {QStringLiteral("night"), h >= 21 || h < 6}};
        }
        QVariantMap now;
        const QString cond = state.value(QStringLiteral("state")).toString();
        if (attrs.value(QStringLiteral("temperature")).isDouble() && cond != QLatin1String("unavailable")) {
            now[QStringLiteral("t")] = qRound(attrs.value(QStringLiteral("temperature")).toDouble());
            now[QStringLiteral("cond")] = cond;
            now[QStringLiteral("text")] = capFirst(conditionText(cond));
            now[QStringLiteral("hum")] = attrs.value(QStringLiteral("humidity")).isDouble() ? qRound(attrs.value(QStringLiteral("humidity")).toDouble()) : -1;
            now[QStringLiteral("wind")] = std::round(ms(attrs.value(QStringLiteral("wind_speed"))) * 10) / 10;
        }
        QVariantMap data{{QStringLiteral("city"), setting("city", QStringLiteral("Минск"))},
                         {QStringLiteral("view"), span > 7 ? QStringLiteral("month") : QStringLiteral("week")},
                         {QStringLiteral("sel"), std::max(0, std::min<int>(ask.sel, int(list.size()) - 1))},
                         {QStringLiteral("now"), now}, {QStringLiteral("days"), list}, {QStringLiteral("hours"), hourList},
                         {QStringLiteral("trendFrom"), trendFrom},
                         {QStringLiteral("note"), month.isEmpty() ? QStringLiteral("Прогноз Home Assistant (met.no)")
                                                                  : QStringLiteral("Прогноз Home Assistant (met.no) и Open-Meteo")}};
        UmpDebug::note(QStringLiteral("HAIKU weather screen: %1 days (%2 from HA, trend from %3), view %4")
                           .arg(list.size()).arg(days.size()).arg(trendFrom).arg(data.value(QStringLiteral("view")).toString()));
        data["fetchedAt"] = weatherReply.value("fetchedAt").toInteger();
        data["monthUnavailable"] = month.isEmpty();
        if (list.isEmpty()) {
            data["error"] = weatherReply.value("error").toString(QStringLiteral("Прогноз пока недоступен"));
            emit weatherScreen(data);
            if (ask.silent) return;
            feedback(gen, QStringLiteral("weather"), QStringLiteral("screen"), false, false);
            finish(QStringLiteral("Прогноз сейчас недоступен."), QStringLiteral("weather"), startedMs, gen);
            return;
        }
        emit weatherScreen(data);
        const QString say = forecastSpeech(list.mid(0, span), span, ask.sel, ask.selN);
        if (ask.silent && !ask.say) {
            UmpDebug::note(QStringLiteral("HAIKU weather screen, not spoken: ") + say);
            qInfo().noquote() << "HAIKU weather screen, not spoken:" << say;   // the desktop hook has no relay
            return;
        }
        if (ask.silent) { house(QVariantMap{{QStringLiteral("say"), say}, {QStringLiteral("at"), QDateTime::currentSecsSinceEpoch()}}); return; }
        m_card.clear();
        m_cardData.clear();
        feedback(gen, QStringLiteral("weather"), QStringLiteral("screen"), true, false);
        finish(say, QStringLiteral("weather"), startedMs, gen);
    });
}

// The screensaver's corner: two plain state reads, no forecast call. Answers land in m_saverInfo one by one;
// a failed read keeps what was there (a short HA hiccup must not blank the corner).
QString Haiku::cloudAgent() const
{
    const QString preferred = QStringLiteral("conversation.openai_conversation");
    const auto selected = setting("agent", preferred);
    return selected.startsWith(QStringLiteral("conversation.openai")) ? selected : preferred;
}

void Haiku::refreshDreameCare()
{
    get(QStringLiteral("/api/states/sensor.dreame_saver_care"), 7000, [this](QNetworkReply *reply) {
        QStringList lines;
        if (reply->error() == QNetworkReply::NoError) {
            const auto state = replyJson(reply);
            const auto entries = state.value(QStringLiteral("attributes")).toObject().value(QStringLiteral("lines")).toArray();
            for (const auto &entry : entries)
                if (entry.isString()) lines.append(entry.toString());
        }
        emit dreameCareUpdated(lines);
    });
}

void Haiku::refreshSaverInfo()
{
    if (setting("token", QString()).isEmpty() || m_saverBusy > 0) return;
    const QString wx = setting("weather", QStringLiteral("weather.forecast_home_assistant"));
    const QString hall = setting("hall", QStringLiteral("climate.152832117067475_climate"));
    auto read = [this](const QString &entity, std::function<void(const QJsonObject &)> apply) {
        ++m_saverBusy;
        get(QStringLiteral("/api/states/") + entity, 8000, [this, apply](QNetworkReply *r) {
            --m_saverBusy;
            if (r->error() != QNetworkReply::NoError) return;
            apply(replyJson(r));
            emit saverInfoChanged();
        });
    };
    read(wx, [this](const QJsonObject &st) {
        const QJsonValue t = st.value(QStringLiteral("attributes")).toObject().value(QStringLiteral("temperature"));
        const QString cond = st.value(QStringLiteral("state")).toString();
        if (t.isDouble()) m_saverInfo.insert(QStringLiteral("outT"), t.toDouble());
        if (!cond.isEmpty() && cond != QLatin1String("unavailable") && cond != QLatin1String("unknown")) {
            m_saverInfo.insert(QStringLiteral("outText"), conditionText(cond));
            m_saverInfo.insert(QStringLiteral("outCond"), cond);   // the icon (SaverWeather)
        }
    });
    read(hall, [this](const QJsonObject &st) {
        const QJsonObject a = st.value(QStringLiteral("attributes")).toObject();
        const QJsonValue t = a.value(QStringLiteral("current_temperature")), h = a.value(QStringLiteral("current_humidity"));
        if (t.isDouble()) m_saverInfo.insert(QStringLiteral("inT"), t.toDouble()); else m_saverInfo.remove(QStringLiteral("inT"));
        if (h.isDouble()) m_saverInfo.insert(QStringLiteral("inH"), h.toDouble()); else m_saverInfo.remove(QStringLiteral("inH"));
    });
}

void Haiku::weatherShow(const QString &command, const QJsonObject &state, const QJsonArray &hours,
                        const QJsonArray &days, int gen, qint64 startedMs)
{
    const QJsonObject attrs = state.value(QStringLiteral("attributes")).toObject();
    const QString cond = state.value(QStringLiteral("state")).toString();
    const double temp = attrs.value(QStringLiteral("temperature")).toDouble();
    const QTime nowT = QTime::currentTime();
    auto night = [](int hour) { return hour >= 21 || hour < 6; };
    const bool tomorrow = normalize(command).contains(QStringLiteral("завтра"));

    // «Нужен ли зонт?», «будет дождь?»: an umbrella opening in the rain — or the sun — and a line; no voice.
    static const QRegularExpression umbrellaQ(QStringLiteral("зонт|дожд|осадк|ливен|ливн"));
    if (normalize(command).contains(umbrellaQ)) {
        const QJsonObject day = days.size() > (tomorrow ? 1 : 0) ? days.at(tomorrow ? 1 : 0).toObject() : QJsonObject();
        bool rain = false, snow = false;
        int wetAt = -1;
        if (tomorrow) {
            const QString c = day.value(QStringLiteral("condition")).toString();
            rain = wet(c) || day.value(QStringLiteral("precipitation_probability")).toDouble() >= 50;
            snow = c.startsWith(QStringLiteral("snowy"));
        } else {
            for (int i = 0; i < std::min<int>(12, int(hours.size())); ++i) {
                const QJsonObject h = hours.at(i).toObject();
                const QString hc = h.value(QStringLiteral("condition")).toString();
                if (wet(hc) || h.value(QStringLiteral("precipitation_probability")).toDouble() >= 60) {
                    rain = true;
                    snow = hc.startsWith(QStringLiteral("snowy"));
                    wetAt = QDateTime::fromString(h.value(QStringLiteral("datetime")).toString(), Qt::ISODate).toLocalTime().time().hour();
                    break;
                }
            }
        }
        const QString what = snow ? QStringLiteral("снег") : QStringLiteral("дождь");
        const QString when = tomorrow ? QStringLiteral("завтра")
                           : wetAt < 0 ? QString()
                           : wetAt >= 5 && wetAt < 12 ? QStringLiteral("утром") : wetAt >= 12 && wetAt < 17 ? QStringLiteral("днём")
                           : wetAt >= 17 && wetAt < 23 ? QStringLiteral("вечером") : QStringLiteral("ночью");
        const QString line = rain ? QStringLiteral("Возьми зонт: %1 %2").arg(when, what)
                                  : tomorrow ? QStringLiteral("Зонт не нужен: завтра без осадков")
                                             : QStringLiteral("Зонт не нужен: ближайшие 12 часов без осадков");
        UmpDebug::note(QStringLiteral("HAIKU weather: an umbrella (%1, spoken)").arg(rain ? what : QStringLiteral("dry")));
        m_card = QStringLiteral("glyph");
        m_cardData = QString::fromUtf8(QJsonDocument(
            QJsonObject{{QStringLiteral("k"), QStringLiteral("umbrella")}, {QStringLiteral("rain"), rain}})
            .toJson(QJsonDocument::Compact));
        finish(line, QStringLiteral("weather"), startedMs, gen);
        feedback(gen, QStringLiteral("weather"), QStringLiteral("umbrella"), true, false);
        return;
    }

    // The next 24 hours in 3-hour steps for the card.
    QJsonArray cells;
    for (int i = 0; i < hours.size() && cells.size() < 8; i += 3) {
        const QJsonObject h = hours.at(i).toObject();
        const QDateTime at = QDateTime::fromString(h.value(QStringLiteral("datetime")).toString(), Qt::ISODate).toLocalTime();
        cells.append(QJsonObject{{QStringLiteral("h"), at.toString(QStringLiteral("HH:mm"))},
                                 {QStringLiteral("t"), qRound(h.value(QStringLiteral("temperature")).toDouble())},
                                 {QStringLiteral("e"), conditionEmoji(h.value(QStringLiteral("condition")).toString(), night(at.time().hour()))}});
    }
    const QJsonObject today = days.size() > 0 ? days.at(0).toObject() : QJsonObject();
    const QJsonObject next = days.size() > 1 ? days.at(1).toObject() : QJsonObject();

    QJsonObject card{{QStringLiteral("city"), setting("city", QStringLiteral("Минск"))}, {QStringLiteral("hours"), cells}};
    QString say;
    if (tomorrow && !next.isEmpty()) {
        const QString c = next.value(QStringLiteral("condition")).toString();
        card.insert(QStringLiteral("t"), qRound(next.value(QStringLiteral("temperature")).toDouble()));
        card.insert(QStringLiteral("e"), conditionEmoji(c, false));
        card.insert(QStringLiteral("c"), QStringLiteral("Завтра: ") + conditionText(c));
        card.insert(QStringLiteral("hi"), qRound(next.value(QStringLiteral("temperature")).toDouble()));
        card.insert(QStringLiteral("lo"), qRound(next.value(QStringLiteral("templow")).toDouble()));
        card.insert(QStringLiteral("day"), QStringLiteral("завтра"));
        say = QStringLiteral("Завтра днём %1, ночью %2, %3.")
                  .arg(tempWords(next.value(QStringLiteral("temperature")).toDouble()),
                       tempWords(next.value(QStringLiteral("templow")).toDouble()), conditionText(c));
        if (next.value(QStringLiteral("precipitation_probability")).toDouble() >= 50 && !wet(c))
            say += QStringLiteral(" Возможны осадки.");
    } else {
        card.insert(QStringLiteral("t"), qRound(temp));
        card.insert(QStringLiteral("e"), conditionEmoji(cond, night(nowT.hour())));
        QString c = conditionText(cond);
        if (!c.isEmpty()) c[0] = c[0].toUpper();
        card.insert(QStringLiteral("c"), c);
        if (!today.isEmpty()) {
            card.insert(QStringLiteral("hi"), qRound(today.value(QStringLiteral("temperature")).toDouble()));
            card.insert(QStringLiteral("lo"), qRound(today.value(QStringLiteral("templow")).toDouble()));
        }
        // The next twelve hours: the high (day) or the low (evening and night), and the first rain.
        double hi = -100, lo = 100;
        int wetAt = -1;
        QString wetKind;
        for (int i = 0; i < std::min<int>(12, int(hours.size())); ++i) {
            const QJsonObject h = hours.at(i).toObject();
            const double t = h.value(QStringLiteral("temperature")).toDouble();
            hi = std::max(hi, t);
            lo = std::min(lo, t);
            const QString hc = h.value(QStringLiteral("condition")).toString();
            if (wetAt < 0 && (wet(hc) || h.value(QStringLiteral("precipitation_probability")).toDouble() >= 60)) {
                wetAt = QDateTime::fromString(h.value(QStringLiteral("datetime")).toString(), Qt::ISODate).toLocalTime().time().hour();
                wetKind = hc.startsWith(QStringLiteral("snowy")) ? QStringLiteral("снег") : QStringLiteral("дождь");
            }
        }
        say = QStringLiteral("Сейчас %1, %2.").arg(tempWords(temp), conditionText(cond));
        if (hi > -100) {
            if (nowT.hour() < 15) say += QStringLiteral(" Днём будет %1").arg(tempWords(hi));
            else say += QStringLiteral(" Ночью будет %1").arg(tempWords(lo));
        }
        if (wetAt >= 0) {
            const QString when = wetAt >= 5 && wetAt < 12 ? QStringLiteral("утром")
                               : wetAt >= 12 && wetAt < 17 ? QStringLiteral("днём")
                               : wetAt >= 17 && wetAt < 23 ? QStringLiteral("вечером") : QStringLiteral("ночью");
            say += QStringLiteral(", %1 %2.").arg(when, wetKind);
        } else {
            say += QStringLiteral(", без осадков.");
        }
    }
    m_card = QStringLiteral("weather");
    m_cardData = QString::fromUtf8(QJsonDocument(card).toJson(QJsonDocument::Compact));
    feedback(gen, QStringLiteral("weather"), QString(), true, false);
    finish(say, QStringLiteral("weather"), startedMs, gen);
}

void Haiku::finish(const QString &speech, const QString &who, qint64 startedMs, int gen)
{
    const QString said = speech.trimmed().isEmpty() ? QStringLiteral("Готово") : speech.trimmed();
    UmpDebug::note(QStringLiteral("HAIKU answer (%1, %2 ms): %3").arg(who)
                       .arg(QDateTime::currentMSecsSinceEpoch() - startedMs).arg(said));
    showBubble(said, QStringLiteral("answer"), 6000 + int(said.size()) * 60);
    m_answer = said;
    m_speechMs = 0;
    // Shown at once; turns into "speak" when the voice actually starts (onSpeech), or simply stays
    // on screen for its reading time if the voice never comes. A weather card stays a little longer.
    setPhase(QStringLiteral("answer"), 7000 + int(said.size()) * 70 + (m_card == QStringLiteral("weather") ? 6000 : 0));
    m_followGen = gen;                     // onSpeech(false) opens the follow-up window
    if (who == QLatin1String("GPT") || who == QLatin1String("demo art")) askArt(said);
    speak(said, gen);
}

// Claude's pictures for an answer (APK 75; tools/troy_show/troy_art.py, the owner 24.10.2026: «чтобы Клод на
// экране рисовал картинки, которые меняются по мере прочтения текста»). Only an answer of two sentences or more
// (and a dozen words: «Готово. Свет выключен.» is not worth a picture), and never over a video playing under the
// card. The PC draws 2–6 frames at once (Opus) and sends them shape by shape (remote action "art"); the card's
// panel shows the frame of the part being said. haiku {art: "off"} switches it off.
void Haiku::askArt(const QString &said)
{
    endArt();
    if (setting("art", QStringLiteral("on")) == QLatin1String("off")) return;
    static const QRegularExpression space(QStringLiteral("\\s+"));
    static const QRegularExpression sentenceEnd(QStringLiteral("[.!?…]+[»\"')]*(\\s|$)"));
    const int words = int(said.split(space, Qt::SkipEmptyParts).size());
    int sentences = 0;
    for (QRegularExpressionMatchIterator it = sentenceEnd.globalMatch(said); it.hasNext(); it.next()) ++sentences;
    if (sentences < 2 || words < 12) return;
    if (m_videoPlaying) {
        UmpDebug::note(QStringLiteral("HAIKU art: not over the video playing (%1 words)").arg(words));
        return;
    }
    m_artReq = QString::number(nowMs());
    m_artAt = nowMs();
    m_artFirst = false;
    m_artDone.clear();
    artUi(QJsonObject{{QStringLiteral("op"), QStringLiteral("begin")}, {QStringLiteral("req"), m_artReq}});
    emit artAsk(QVariantMap{{QStringLiteral("req"), m_artReq}, {QStringLiteral("text"), said},
                            {QStringLiteral("at"), m_artAt / 1000}});
    m_artTimer.start(kArtMs);
    emit artActiveChanged();
    UmpDebug::note(QStringLiteral("HAIKU art: asked %1 (%2 words, %3 sentences)").arg(m_artReq).arg(words).arg(sentences));
}

void Haiku::endArt()
{
    if (m_artReq.isEmpty()) return;
    // Still being drawn: the PC stops (it pays for every shape it draws).
    if (m_artTimer.isActive()) {
        emit artAsk(QVariantMap{{QStringLiteral("req"), m_artReq}, {QStringLiteral("cancel"), true}});
        m_artTimer.stop();
        emit artActiveChanged();
    }
    m_artReq.clear();
    artUi(QJsonObject{{QStringLiteral("op"), QStringLiteral("end")}});
}

void Haiku::artUi(const QJsonObject &o)
{
#if defined(Q_OS_ANDROID)
    QJniObject act = QNativeInterface::QAndroidApplication::context();
    if (act.isValid())
        QJniObject::callStaticMethod<void>(
            "org/umediaplus/UmpTroy", "art", "(Landroid/app/Activity;Ljava/lang/String;)V", act.object(),
            QJniObject::fromString(QString::fromUtf8(QJsonDocument(o).toJson(QJsonDocument::Compact))).object<jstring>());
    QJniEnvironment().checkAndClearExceptions();
#else
    Q_UNUSED(o);
#endif
}

void Haiku::art(const QVariant &arg)
{
    const QVariantMap a = arg.toMap();
    if (m_artReq.isEmpty() || a.value(QStringLiteral("req")).toString() != m_artReq) return;   // another answer's
    QJsonObject o = QJsonObject::fromVariantMap(a);
    o.insert(QStringLiteral("op"), QStringLiteral("frames"));
    artUi(o);
    bool shapes = false;
    for (const QVariant &v : a.value(QStringLiteral("frames")).toList()) {
        const QVariantMap f = v.toMap();
        if (!f.value(QStringLiteral("add")).toString().isEmpty()) shapes = true;
        const int i = f.value(QStringLiteral("i")).toInt();
        if (f.value(QStringLiteral("done")).toBool() && !m_artDone.contains(i)) m_artDone << i;
    }
    if (shapes && !m_artFirst) {
        m_artFirst = true;
        UmpDebug::note(QStringLiteral("HAIKU art: first shapes %1 ms after the answer").arg(nowMs() - m_artAt));
    }
    const int n = a.value(QStringLiteral("n")).toInt();
    if (n > 0 && m_artDone.size() >= n && m_artTimer.isActive()) {
        UmpDebug::note(QStringLiteral("HAIKU art: %1 frames drawn in %2 ms").arg(n).arg(nowMs() - m_artAt));
        m_artTimer.stop();
        emit artActiveChanged();
    }
}

void Haiku::setLiveResultVisible(bool visible)
{
    const bool becameVisible = visible && !m_resultVisible;
    m_resultVisible = visible;
    if (becameVisible) m_resultOpenedGen = m_gen;
    else if (!visible) m_resultOpenedGen = -1;
#if defined(Q_OS_ANDROID)
    QJniObject act = QNativeInterface::QAndroidApplication::context();
    if (act.isValid()) {
        if (m_liveVoice) {
            QJniObject::callStaticMethod<void>("org/umediaplus/TroyLiveScene", "showResult", "(Landroid/app/Activity;Z)V",
                                               act.object(), jboolean(visible));
        } else if (becameVisible && m_card != QLatin1String("enroll") && !m_phase.isEmpty()) {
            // A full-screen TV result just opened: dismiss the floating Troy card so it does not cover
            // the screen (TTS keeps playing if active).
            QJniObject::callStaticMethod<void>("org/umediaplus/UmpTroy", "hide", "(Landroid/app/Activity;)V",
                                               act.object());
        }
    }
    QJniEnvironment().checkAndClearExceptions();
#else
    Q_UNUSED(becameVisible);
#endif
}

void Haiku::setVideoPlaying(bool playing)
{
    m_videoPlaying = playing;
}

void Haiku::speak(const QString &text, int gen)
{
    const QJsonObject body{
        {QStringLiteral("engine_id"), setting("tts", QStringLiteral("tts.silero_tts_wyoming"))},
        {QStringLiteral("message"), text},
        {QStringLiteral("language"), setting("ttsLang", QStringLiteral("ru-RU"))},
        {QStringLiteral("options"), QJsonObject{{QStringLiteral("voice"), setting("voice", QStringLiteral("eugene"))}}}};
    m_ttsText = text;                      // CTX: Ear knows what his own voice is saying (echo)
    m_voiceAskedAt = nowMs();
    markCtx();
    // The voice never comes: CTX must not keep claiming that this text is about to be heard. The answer is on
    // the card all the same: its follow-up window opens now.
    auto noVoice = [this, text, gen] {
        if (m_ttsText == text && !m_speaking) { m_ttsText.clear(); markCtx(); }
        if (m_followGen == gen && gen == m_gen && !m_speaking) {
            m_followGen = -1;
            if (!m_window.isActive()) openWindow(kFollowMs, false, false, After::Answer);
        }
    };
    post(QStringLiteral("/api/tts_get_url"), QJsonDocument(body).toJson(QJsonDocument::Compact),
         "application/json", 15000, [this, gen, noVoice](QNetworkReply *r) {
        const QString path = replyJson(r).value(QStringLiteral("path")).toString();
        if (r->error() != QNetworkReply::NoError || path.isEmpty()) {
            UmpDebug::note(QStringLiteral("HAIKU TTS failed: %1").arg(r->errorString()));
            noVoice();
            return;
        }
        // Fetch the audio here and play a file. HA streams it (chunked, no length, Connection:
        // close) from a one-shot URL — Android's MediaPlayer refused that outright (error 1/MIN_INT on
        // the TV), and a retry would find the URL gone. The relative path goes to the LAN address:
        // the absolute URL HA builds may be its public one. No token: tts_proxy URLs carry their own.
        get(path, 20000, [this, gen, noVoice](QNetworkReply *a) {
            if (gen != m_gen) { noVoice(); return; }   // interrupted while the voice was on its way: it never plays
            const QByteArray audio = a->readAll();
            if (a->error() != QNetworkReply::NoError || audio.isEmpty()) {
                UmpDebug::note(QStringLiteral("HAIKU TTS audio failed: %1").arg(a->errorString()));
                noVoice();
                return;
            }
            // Two files in turn: a new answer must not overwrite the one MediaPlayer may still hold.
            const QString file = QStandardPaths::writableLocation(QStandardPaths::CacheLocation)
                                 + QStringLiteral("/haiku-%1.mp3").arg(++m_says % 2);
            QDir().mkpath(QFileInfo(file).absolutePath());
            QFile f(file);
            if (!f.open(QIODevice::WriteOnly) || f.write(audio) != audio.size()) {
                UmpDebug::note(QStringLiteral("HAIKU TTS: cannot write %1").arg(file));
                return;
            }
            f.close();
#if defined(Q_OS_ANDROID)
            QJniObject::callStaticMethod<void>("org/umediaplus/UmpListener", "say", "(Ljava/lang/String;)V",
                                               QJniObject::fromString(file).object<jstring>());
            QJniEnvironment().checkAndClearExceptions();
#endif
        }, false);
    });
}

void Haiku::showBubble(const QString &text, const QString &kind, int ms)
{
    if (m_routeAt.contains(m_gen) && (kind=="answer" || kind=="done"))
        UmpDebug::mark(QStringLiteral("voice-card-submit %1 ms turn=%2").arg(UmpDebug::actionClock()-m_routeAt[m_gen]).arg(m_gen));
    m_bubble = text;
    m_kind = kind;
    m_bubbleTimer.start(ms);
    emit bubbleChanged();
}

void Haiku::demo(const QVariant &arg)
{
    const QVariantMap a = arg.toMap();
    UmpDebug::note(QStringLiteral("HAIKU demo"));
    const int gen = ++m_gen;
    if (a.contains(QStringLiteral("glyph"))) {        // one glyph: nothing is touched
        const QString line = a.value(QStringLiteral("line")).toString();
        showGlyph(QJsonObject::fromVariantMap(a.value(QStringLiteral("glyph")).toMap()), line,
                  a.value(QStringLiteral("hold"), line.isEmpty() ? kGlyphMs : kSceneMs).toInt());
        return;
    }
    if (a.contains(QStringLiteral("scene"))) {        // what this agent answer would become: a scene, or spoken
        const QVariantMap sc = a.value(QStringLiteral("scene")).toMap();
        const QString command = sc.value(QStringLiteral("command")).toString(), answer = sc.value(QStringLiteral("answer")).toString();
        m_heard = command;
        if (!pictureInstead(command, answer, QStringLiteral("demo"), nowMs())
            && !sceneInstead(command, answer, QStringLiteral("demo"), nowMs()))
            finish(answer, QStringLiteral("demo"), nowMs(), gen);
        return;
    }
    if (a.contains(QStringLiteral("local"))) {        // «который час», «привет»: what he answers by himself
        m_heard = a.value(QStringLiteral("local")).toString();
        if (!localAnswer(m_heard, gen)) finish(QStringLiteral("Это не местная команда"), QStringLiteral("demo"), nowMs(), gen);
        return;
    }
    // A player command as if said («скорость полтора», «что за песня»): done for real on the open player.
    // Only VoiceMedia's — never the agents, so the remote queue cannot work the house through this.
    if (a.contains(QStringLiteral("media"))) {
        m_heard = a.value(QStringLiteral("media")).toString();
        if (!mediaCommand(m_heard, 0, false)) {
            m_answer = QStringLiteral("Не команда плеера, или плеер закрыт");
            m_card.clear();
            m_cardData.clear();
            setPhase(QStringLiteral("error"), 3000);
        }
        return;
    }
    // Kids mode by voice as if Ear had heard it (stage 5 checks without a TV): {kids: "<phrase>", spk: {id, name, p},
    // ear: true}. A made-up speaker is exactly what a child must not be able to send, so only where the
    // UMP_VOICE_TEST variable is set — never on the TV, where nothing sets it.
    if (a.contains(QStringLiteral("kids"))) {
        if (!qEnvironmentVariableIsSet("UMP_VOICE_TEST")) {
            UmpDebug::note(QStringLiteral("HAIKU demo: kids refused (UMP_VOICE_TEST not set)"));
            return;
        }
        const QVariantMap s = a.value(QStringLiteral("spk")).toMap();
        Cmd who;
        who.spkId = s.value(QStringLiteral("id")).toString();
        who.spkName = s.value(QStringLiteral("name")).toString();
        who.spkP = s.value(QStringLiteral("p")).toDouble();
        m_heard = a.value(QStringLiteral("kids")).toString();
        if (!kidsCommand(m_heard, gen, who, a.value(QStringLiteral("ear")).toBool()))
            UmpDebug::note(QStringLiteral("HAIKU demo: kids — not a kids command, or left to the agents"));
        return;
    }
    // Claude's pictures for an answer (APK 75): the card as for his answer, and the PC draws for it.
    // {art: "<answer>", heard, silent}: silent — no voice, the words go at a speaking pace all the same.
    if (a.contains(QStringLiteral("art"))) {
        QString answer = a.value(QStringLiteral("art")).toString().trimmed();
        if (answer.isEmpty())
            answer = QStringLiteral("Баклажан нарежьте кружками или кубиками, посолите на 20 минут, промойте и обсушите, "
                                    "затем запеките или бланшируйте 2–3 минуты и остудите. Разложите кусочки в один слой, "
                                    "заморозьте, потом пересыпьте в пакет: так он хранится до полугода.");
        m_heard = a.value(QStringLiteral("heard")).toString();
        m_card.clear();
        m_cardData.clear();
        if (!a.value(QStringLiteral("silent")).toBool()) {
            finish(answer, QStringLiteral("demo art"), nowMs(), gen);
            return;
        }
        UmpDebug::note(QStringLiteral("HAIKU answer (demo art, silent): %1").arg(answer));
        m_answer = answer;
        m_speechMs = 0;
        setPhase(QStringLiteral("answer"), 20000);
        askArt(answer);
        const int ms = int(answer.split(QRegularExpression(QStringLiteral("\\s+")), Qt::SkipEmptyParts).size()) * 400;
        QTimer::singleShot(900, this, [this, gen, ms] {
            if (gen != m_gen) return;
            m_speechMs = ms;
            setPhase(QStringLiteral("speak"), ms + 4000);
            QTimer::singleShot(ms, this, [this, gen] { if (gen == m_gen) setPhase(QStringLiteral("done"), 3500); });
        });
        return;
    }
    if (a.contains(QStringLiteral("light"))) {        // the bulb only: no light is touched
        const bool on = a.value(QStringLiteral("light")).toString() != QStringLiteral("off");
        m_heard = on ? QStringLiteral("включи свет") : QStringLiteral("выключи свет");
        m_answer = on ? QStringLiteral("Свет в гостиной включён") : QStringLiteral("Свет в гостиной выключен");
        m_card = QStringLiteral("light");
        m_cardData = on ? QStringLiteral("on") : QStringLiteral("off");
        setPhase(QStringLiteral("light"), 2900);
        return;
    }
    if (a.value(QStringLiteral("weather")).toBool()) {
        m_heard = a.value(QStringLiteral("heard")).toString().isEmpty() ? QStringLiteral("какая погода")
                                                                          : a.value(QStringLiteral("heard")).toString();
        m_answer.clear();
        m_card.clear();
        m_cardData.clear();
        setPhase(QStringLiteral("think"), 30000);
        weather(m_heard, gen, QDateTime::currentMSecsSinceEpoch());
        return;
    }
    const QString heard = a.value(QStringLiteral("heard")).toString();
    const QString answer = a.value(QStringLiteral("answer")).toString();
    m_heard.clear();
    m_answer.clear();
    m_card.clear();
    m_cardData.clear();
    setPhase(QStringLiteral("listen"), 20000);
    QTimer::singleShot(2200, this, [this, heard, gen] {
        if (gen != m_gen) return;
        m_heard = heard.isEmpty() ? QStringLiteral("что сейчас идёт по телевизору?") : heard;
        m_answer.clear();
        setPhase(QStringLiteral("think"), 20000);
    });
    QTimer::singleShot(5200, this, [this, answer, gen] {
        if (gen != m_gen) return;
        finish(answer.isEmpty() ? QStringLiteral("Сейчас идёт «Тед Лассо», первый сезон, первая серия. "
                                                 "Тед только прилетел в Лондон и знакомится с командой.")
                                : answer,
               QStringLiteral("demo"), QDateTime::currentMSecsSinceEpoch(), gen);
    });
}

// ---- overlay phases -----------------------------------------------------------------------------

// The card's name label: «Трой», or «Трой · Зритель» while Ear is sure whose voice it is.
QString Haiku::cardName() const
{
    return m_speaker.isEmpty() ? name() : name() + QStringLiteral(" · ") + m_speaker;
}

void Haiku::setPhase(const QString &phase, int holdMs, bool tentative)
{
    if (holdMs > 0) m_phaseTimer.start(holdMs);
    else m_phaseTimer.stop();
    m_stickyUp = false;                    // showHouse() sets it again for its own card
    if (phase != QLatin1String("listen")) m_folded = false;
    if (phase.isEmpty()) {
        endArt();
        m_level = 0;
        emit levelChanged();
        m_card.clear();
        m_cardData.clear();
        m_speaker.clear();
        m_wakeUtt.clear();
        if (m_enrolling) {                 // the card timed out with no word from Ear: the recording is over
            m_enrolling = false;
            emit changed();
        }
    }
    m_phase = phase;
    emit phaseChanged();
    markCtx();
#if defined(Q_OS_ANDROID)
    const bool waitingForPtt = m_wakeUtt == QLatin1String("ptt") && !m_window.isActive();
    QJniObject::callStaticMethod<void>("org/umediaplus/UmpKeys", "setTroySubmitEnabled", "(Z)V",
                                       jboolean(phase == QLatin1String("listen") && !m_liveVoice
                                                && !m_enrolling && !waitingForPtt
                                                && (m_window.isActive() || !m_wakeUtt.isEmpty())));
    // The on-screen card is native (UmpTroy.java): it has to be seen over the music page too, which
    // covers Qt's whole scene. The loudness it follows it reads from UmpListener by itself.
    // Folded over a video (onSpeech): no words on it, only the spark and «слушаю».
    const QString heard = m_folded ? QString() : m_heard, answer = m_folded ? QString() : m_answer;
    QJniObject act = QNativeInterface::QAndroidApplication::context();
    const bool result = phase == "answer" || phase == "speak" || phase == "done" || phase == "glyph" ||
                        phase == "light" || phase == "error";
    const qint64 started = result && UmpDebug::state().enabled ? m_routeAt.value(m_gen) : 0;
    if (act.isValid()) {
        const bool suppressForResult = !m_liveVoice && m_resultVisible && m_resultOpenedGen == m_gen
            && m_card != QLatin1String("enroll")
            && (phase == QLatin1String("answer") || phase == QLatin1String("speak")
                || phase == QLatin1String("done") || phase == QLatin1String("glyph")
                || phase == QLatin1String("listen"));
        if (suppressForResult) {
            QJniObject::callStaticMethod<void>("org/umediaplus/UmpTroy", "hide", "(Landroid/app/Activity;)V",
                                               act.object());
        } else {
            QJniObject::callStaticMethod<void>(
                "org/umediaplus/UmpTroy", "update",
                "(Landroid/app/Activity;Ljava/lang/String;Ljava/lang/String;Ljava/lang/String;Ljava/lang/String;ILjava/lang/String;Ljava/lang/String;IIJ)V",
                act.object(), QJniObject::fromString(cardName()).object<jstring>(),
                QJniObject::fromString(phase).object<jstring>(), QJniObject::fromString(heard).object<jstring>(),
                QJniObject::fromString(answer).object<jstring>(), jint(m_speechMs),
                QJniObject::fromString(m_card).object<jstring>(), QJniObject::fromString(m_cardData).object<jstring>(),
                jint((tentative ? kTroyTentative : 0) | (m_liveVoice ? kTroyLive : 0)), jint(started ? m_gen : 0),
                jlong(started ? UmpDebug::actionClock() - started : 0));
        }
    }
    QJniEnvironment().checkAndClearExceptions();
#else
    Q_UNUSED(tentative);
#endif
}

void Haiku::onSpeech(bool speaking, int durationMs)
{
    m_speaking = speaking;
    if (!speaking) m_ttsText.clear();
    markCtx();
    // Recording a voice: the enrollment card stays up while he reads the prompt out.
    if (m_card == QStringLiteral("enroll")) {
        if (speaking) m_speechMs = durationMs;
        else { m_level = 0; emit levelChanged(); }
        return;
    }
    if (speaking) {
        m_speechMs = durationMs;
        // From the text to his voice: tts_get_url, the whole MP3 (HA synthesises all of it first), MediaPlayer
        // (perf push 03.11.2026: the part of an answer's wait after Claude, measured on the TV itself)
        if (m_voiceAskedAt > 0) {
            UmpDebug::note(QStringLiteral("HAIKU voice: %1 ms after the text, %2 ms long")
                               .arg(nowMs() - m_voiceAskedAt).arg(durationMs));
            m_voiceAskedAt = 0;
        }
        setPhase(QStringLiteral("speak"), durationMs + (m_card == QStringLiteral("weather") ? 9000 : 15000));
        return;
    }
    m_level = 0;
    emit levelChanged();
    // His voice is over: the conversation stays open for kFollowMs from now — a question's window is
    // stretched to that if his voice outlasted its estimate, any other answer opens the follow-up window.
    // The name came while he was thinking (runCommand): now the card listens for that one's command.
    if (std::exchange(m_wakeAfterAnswer, false)) {
        openWindow(kWakeWindowMs, true, false);
    } else if (m_window.isActive() && !m_windowQuick && !m_windowFromWake) {
        if (m_window.remainingTime() < kFollowMs) openWindow(kFollowMs, false, false, m_windowAfter);
    } else if (!m_window.isActive() && m_followGen == m_gen) {
        openWindow(kFollowMs, false, false, After::Answer);
    }
    m_followGen = -1;
    // A question back keeps the conversation open: show that we are listening for the answer. The answer stays
    // on the card under «слушаю» (UmpTroy); over a video it folds away after kFoldMs — the spark and «слушаю»
    // are enough there, and the picture is free again.
    if (m_window.isActive()) {
        setPhase(QStringLiteral("listen"), m_window.remainingTime());
        if (m_videoPlaying && !m_answer.isEmpty()) {
            const int g = m_gen;
            QTimer::singleShot(kFoldMs, this, [this, g] {
                if (g != m_gen || m_phase != QLatin1String("listen") || !m_window.isActive() || !m_videoPlaying) return;
                m_folded = true;
                setPhase(QStringLiteral("listen"), m_window.remainingTime());
            });
        }
        return;
    }
    // The weather card stays a few seconds after the voice: there is more on it than was said.
    setPhase(QStringLiteral("done"), m_card == QStringLiteral("weather") ? 6000 : 3500);
}

void Haiku::onLevel(double level)
{
    if (m_checkActive && !m_checkMic && level > 0.06) { m_checkMic=true; emit micCheckChanged(); }
    m_level = level;
    emit levelChanged();
}

// ---- events and screen capture ------------------------------------------------------------------

void Haiku::fireEvent(const QString &type, const QVariantMap &data)
{
    if (setting("token", QString()).isEmpty()) {
        UmpDebug::note(QStringLiteral("HAIKU event %1 not sent: no token").arg(type));
        return;
    }
    post(QStringLiteral("/api/events/") + type,
         QJsonDocument(QJsonObject::fromVariantMap(data)).toJson(QJsonDocument::Compact), "application/json", 10000,
         [type](QNetworkReply *r) {
        if (r->error() != QNetworkReply::NoError)
            UmpDebug::note(QStringLiteral("HAIKU event %1 failed: %2").arg(type, r->errorString()));
    });
}

// Qt's window: the desktop grabs it, the TV only asks it the size the UI is shot at.
static QQuickWindow *shotWindow()
{
    for (QWindow *win : QGuiApplication::topLevelWindows())
        if (auto *w = qobject_cast<QQuickWindow *>(win)) return w;
    return nullptr;
}

void Haiku::captureScreen(const QString &req, const QString &context, const QString &mode)
{
    m_shotReq = req;
    m_shotContext = context;
    const bool withVideo = mode == QStringLiteral("video");
    const bool withWindow = mode == QStringLiteral("window");
    const QString modeName = mode.isEmpty() ? QStringLiteral("ui") : mode;
    QQuickWindow *w = shotWindow();
#if defined(Q_OS_ANDROID)
    m_shotUi = QImage();
    // The music page covers Qt's scene entirely: there the window capture alone is the picture.
    if (withWindow) {
        UmpDebug::note(QStringLiteral("HAIKU screen %1: ui 0x0, mode %2").arg(req, modeName));
        const QString path = QStandardPaths::writableLocation(QStandardPaths::CacheLocation) + QStringLiteral("/window.jpg");
        QDir().mkpath(QFileInfo(path).absolutePath());
        QJniObject act = QNativeInterface::QAndroidApplication::context();
        QJniObject::callStaticMethod<void>("org/umediaplus/UmpScreen", "captureWindow",
                                           "(Landroid/app/Activity;Ljava/lang/String;)V",
                                           act.object(), QJniObject::fromString(path).object<jstring>());
        QJniEnvironment().checkAndClearExceptions();
        return;   // continues in onVideoFrame
    }
    // Qt's scene is NOT read back through Qt on the TV: QQuickWindow::grabWindow() holds this thread
    // until the render thread has rendered and read back the whole 1080p window, and with the 4K
    // screensaver on the GPU that took 5.1 and 4.3 s (tv_debug.log 31.10 20:55 and 20:56, UI STALL right
    // on «HAIKU screen … mode video»; Ear's link to the PC dropped in the first). UmpScreen copies Qt's
    // own SurfaceView with PixelCopy instead — the way the film's frame is copied — at most 1280 wide,
    // together with that frame, on its own thread; the answer comes back through onShot().
    QSize uiSize;   // what the UI comes back as: the line has always said what the UI is shot at
    if (w) {
        const int pw = qRound(w->width() * w->devicePixelRatio());
        const int ph = qRound(w->height() * w->devicePixelRatio());
        if (pw > 0 && ph > 0) {
            const int sw = std::min(1280, pw);
            uiSize = QSize(sw, std::max(1, int(std::lround(double(sw) * ph / pw))));
        }
    }
    UmpDebug::note(QStringLiteral("HAIKU screen %1: ui %2x%3, mode %4")
                       .arg(req).arg(uiSize.width()).arg(uiSize.height()).arg(modeName));
    QJniObject act = QNativeInterface::QAndroidApplication::context();
    QJniObject::callStaticMethod<void>("org/umediaplus/UmpScreen", "captureScreen", "(Landroid/app/Activity;Z)V",
                                       act.object(), jboolean(withVideo));
    if (!QJniEnvironment().checkAndClearExceptions())
        return;   // continues in onShot
    UmpDebug::note(QStringLiteral("HAIKU screen: UmpScreen.captureScreen threw - grabbing through Qt"));
    m_shotUi = w ? w->grabWindow() : QImage();
    uploadShot(QImage());
#else
    Q_UNUSED(withVideo);
    // The music page covers Qt's scene entirely: there the window capture alone is the picture.
    m_shotUi = (w && !withWindow) ? w->grabWindow() : QImage();
    UmpDebug::note(QStringLiteral("HAIKU screen %1: ui %2x%3, mode %4")
                       .arg(req).arg(m_shotUi.width()).arg(m_shotUi.height()).arg(modeName));
    uploadShot(QImage());
#endif
}

void Haiku::onVideoFrame(const QString &path, const QString &error)
{
    if (!error.isEmpty()) UmpDebug::note(QStringLiteral("HAIKU screen: no video frame (%1)").arg(error));
    uploadShot(QImage(), path);   // the JPEG is loaded on the pool thread, not here
}

void Haiku::onShot(const QImage &ui, const QString &uiError, const QImage &video, const QString &videoError)
{
    m_shotUi = ui;
    if (!uiError.isEmpty()) {
        // The system could not copy Qt's surface (none found, PixelCopy refused): Qt's own read-back
        // after all. It is the stall this path exists to avoid, but a picture without the interface
        // would not answer «что на экране?».
        UmpDebug::note(QStringLiteral("HAIKU screen: ui copy failed (%1) - grabbing through Qt").arg(uiError));
        QQuickWindow *w = shotWindow();
        m_shotUi = w ? w->grabWindow() : QImage();
    }
    if (!videoError.isEmpty()) UmpDebug::note(QStringLiteral("HAIKU screen: no video frame (%1)").arg(videoError));
    uploadShot(video);
}

void Haiku::uploadShot(const QImage &video, const QString &videoPath)
{
    const QString req = m_shotReq;
    const QString context = m_shotContext;
    const QImage ui = m_shotUi;
    m_shotUi = QImage();
    if (tokenMissing()) return;        // no HA to put it in (the troy_screen event could not reach HA either)
    // Loading, scaling the layers together and the JPEG at 85 are a few hundred ms of CPU on the TV: a
    // pool thread does them. Only the upload comes back (m_nam lives on this thread), and only to a
    // Haiku that still exists — asked on this thread, where it would have been destroyed.
    QPointer<Haiku> self(this);
    QThreadPool::globalInstance()->start([self, ui, video, videoPath, req, context] {
        QImage v = video;
        if (v.isNull() && !videoPath.isEmpty()) v.load(videoPath);
        QSize size(1280, 720);
        if (!ui.isNull() && ui.width() > 0)
            size = QSize(1280, std::max(1, ui.height() * 1280 / ui.width()));
        QImage out(size, QImage::Format_RGB32);
        out.fill(Qt::black);
        {
            QPainter p(&out);
            p.setRenderHint(QPainter::SmoothPixmapTransform);
            // The film lies under the UI exactly as on the TV: the window is transparent over the video plane.
            if (!v.isNull()) p.drawImage(QRect(QPoint(0, 0), size), v);
            if (!ui.isNull())
                p.drawImage(QRect(QPoint(0, 0), size), ui.convertToFormat(QImage::Format_ARGB32_Premultiplied));
        }
        QByteArray jpg;
        {
            QBuffer b(&jpg);
            b.open(QIODevice::WriteOnly);
            out.save(&b, "JPEG", 85);
        }
        const bool hadVideo = !v.isNull();
        if (QCoreApplication *app = QCoreApplication::instance())
            QMetaObject::invokeMethod(app, [self, jpg, req, context, hadVideo] {
                if (Haiku *h = self.data())
                    h->sendShot(jpg, req, context, hadVideo);
            }, Qt::QueuedConnection);
    });
}

void Haiku::sendShot(const QByteArray &jpg, const QString &req, const QString &context, bool hadVideo)
{
    if (tokenMissing()) return;        // cleared while the picture was being made: still no 401 for HA's ip_ban
    auto *multi = new QHttpMultiPart(QHttpMultiPart::FormDataType);
    QHttpPart id;
    id.setHeader(QNetworkRequest::ContentDispositionHeader, QStringLiteral("form-data; name=\"media_content_id\""));
    id.setBody("media-source://media_source/local/troy");
    QHttpPart file;
    file.setHeader(QNetworkRequest::ContentDispositionHeader,
                   QStringLiteral("form-data; name=\"file\"; filename=\"screen.jpg\""));
    file.setHeader(QNetworkRequest::ContentTypeHeader, QStringLiteral("image/jpeg"));
    file.setBody(jpg);
    multi->append(id);
    multi->append(file);
    // Through the breaker like every HA call, but never re-sent: the multipart body is consumed.
    QNetworkRequest r(QUrl(haBase() + QStringLiteral("/api/media_source/local_source/upload")));
    r.setRawHeader("Authorization", "Bearer " + setting("token", QString()).toUtf8());
    r.setTransferTimeout(20000);
    QNetworkReply *reply = m_nam.post(r, multi);
    multi->setParent(reply);
    const qsizetype bytes = jpg.size();
    connect(reply, &QNetworkReply::finished, this, [this, reply, req, context, hadVideo, bytes] {
        reply->deleteLater();
        QVariantMap ev{{QStringLiteral("req"), req}, {QStringLiteral("context"), context},
                       {QStringLiteral("video"), hadVideo}};
        if (reply->error() != QNetworkReply::NoError) {
            UmpDebug::note(QStringLiteral("HAIKU screen upload failed: %1").arg(reply->errorString()));
            ev.insert(QStringLiteral("ok"), false);
            ev.insert(QStringLiteral("error"), reply->errorString());
        } else {
            const QString mid = replyJson(reply).value(QStringLiteral("media_content_id")).toString();
            UmpDebug::note(QStringLiteral("HAIKU screen %1 uploaded (%2 KB, video %3)").arg(req).arg(bytes / 1024)
                               .arg(hadVideo ? QStringLiteral("yes") : QStringLiteral("no")));
            ev.insert(QStringLiteral("ok"), true);
            ev.insert(QStringLiteral("media_id"), mid);
        }
        fireEvent(QStringLiteral("troy_screen"), ev);
    });
}

// ---- Трой Ear: the stream to the PC (UmpVoiceLink) ---------------------------------------------------

namespace {

struct Spk { QString id, name; double p = 0; };

// WAKE carries speaker:{id,name,p}|null; COMMAND's speaker is read the same way (a bare string with
// speaker_p is accepted too).
Spk speakerOf(const QJsonObject &o)
{
    Spk s;
    const QJsonValue v = o.value(QStringLiteral("speaker"));
    if (v.isObject()) {
        const QJsonObject so = v.toObject();
        s.id = so.value(QStringLiteral("id")).toVariant().toString();
        s.name = so.value(QStringLiteral("name")).toString();
        s.p = so.value(QStringLiteral("p")).toDouble();
    } else if (v.isString()) {
        s.id = s.name = v.toString();
        s.p = o.value(QStringLiteral("speaker_p")).toDouble();
    }
    return s;
}

QString spkText(const Spk &s)
{
    return s.name.isEmpty() ? QStringLiteral("?") : QStringLiteral("%1(%2)").arg(s.name).arg(s.p, 0, 'f', 2);
}

QString compact(const QJsonObject &o)
{
    return QString::fromUtf8(QJsonDocument(o).toJson(QJsonDocument::Compact));
}

} // namespace

void Haiku::onLink(bool up)
{
    if (up == m_earUp) return;
    m_earUp = up;
    if (up) {
        UmpDebug::note(QStringLiteral("HAIKU ear: link up (ear=%1)").arg(earMode()));
        m_lastCtx.clear();                 // the PC starts from nothing: the whole state again
        sendCtx();
        emit changed();
        return;
    }
    UmpDebug::note(QStringLiteral("HAIKU ear: link down — %1").arg(earMode() == QLatin1String("on")
                       ? QStringLiteral("HA STT decides again") : QStringLiteral("nothing changes (shadow)")));
    const bool decided = m_earServerMode == QLatin1String("on") && m_earHealthy && earMode() == QLatin1String("on");
    m_earServerMode.clear();
    m_earHealthy = true;
    m_liveStopPending = false;
    if (m_liveVoice) {
        m_liveVoice = false;
        m_heard.clear();
        m_answer.clear();
        setPhase(QString());
    }
    if (m_enrolling || m_card == QStringLiteral("enroll")) {
        m_enrolling = false;
        m_enrollMine = false;
        m_card.clear();
        m_cardData.clear();
        m_heard.clear();
        finish(QStringLiteral("Связь с ПК пропала — запись голоса прервана"), QStringLiteral("ear"), nowMs(), ++m_gen);
    }
    if (decided) fallbackPending(QStringLiteral("the link went down"));
    m_pending = Pending();
    emit changed();
}

// A phrase cut here that Ear may never have judged: it ended a moment ago and Ear gave no verdict for an
// utterance that began inside it. It goes to HA STT like any phrase of the old path.
void Haiku::fallbackPending(const QString &why)
{
    const Pending p = m_pending;
    m_pending = Pending();
    if (!m_listening || p.endMs <= 0 || nowMs() - p.endMs >= kFallbackMs || m_verdictStart >= p.startMs - 300) return;
    if (m_wakeAt >= p.startMs) m_wakePhrase = p.id;   // Ear had confirmed the name in it
    UmpDebug::note(QStringLiteral("HAIKU ear: %1 — the last phrase (%2 s) goes to HA STT instead")
                       .arg(why).arg(p.pcm.size() / 2.0 / p.rate, 0, 'f', 1));
    sttPhrase(p.pcm, p.rate, p.peakDb, p.id, p.during);
}

void Haiku::onEar(int type, const QString &json)
{
    const QJsonObject o = QJsonDocument::fromJson(json.toUtf8()).object();
    switch (type) {
    case EarHelloAck: {
        const bool was = earDecides();
        m_earServerMode = o.value(QStringLiteral("mode")).toString();
        m_earHealthy = o.value(QStringLiteral("healthy")).toBool(true);
        m_earDevice = o.value(QStringLiteral("device")).toString();
        m_voices.clear();
        m_voiceList.clear();
        for (const QJsonValue &v : o.value(QStringLiteral("profiles")).toArray()) {
            const QString n = v.toObject().value(QStringLiteral("name")).toString();
            const QString id = v.toObject().value(QStringLiteral("id")).toVariant().toString();
            if (n.isEmpty()) continue;
            m_voices << n;
            if (!id.isEmpty()) m_voiceList << QVariantMap{{QStringLiteral("id"), id}, {QStringLiteral("name"), n}};
        }
        UmpDebug::note(QStringLiteral("HAIKU ear: PC session %1, mode %2 on %3, %4 voice(s)")
                           .arg(o.value(QStringLiteral("session")).toVariant().toString(), m_earServerMode, m_earDevice)
                           .arg(m_voices.size()));
        if (was && !earDecides()) fallbackPending(QStringLiteral("the PC stopped deciding"));
        emit changed();
        break;
    }
    case EarPong: {
        // UmpVoiceLink passes a PONG on only when its health or mode changed: an Ear whose models are gone (or
        // that keeps failing) says so here, and the old path takes over within a second (APK review #3).
        const bool was = earDecides();
        if (o.contains(QStringLiteral("mode"))) m_earServerMode = o.value(QStringLiteral("mode")).toString();
        m_earHealthy = o.value(QStringLiteral("healthy")).toBool(true);
        UmpDebug::note(QStringLiteral("HAIKU ear: PC now %1%2").arg(m_earServerMode.isEmpty() ? QStringLiteral("-") : m_earServerMode,
                           m_earHealthy ? QString() : QStringLiteral(", not healthy (its verdicts would not come)")));
        if (was && !earDecides()) fallbackPending(QStringLiteral("the PC stopped deciding"));
        emit changed();
        break;
    }
    case EarWake: earWake(o); break;
    case EarWakeCancel: {
        const QString utt = o.value(QStringLiteral("utt")).toVariant().toString();
        UmpDebug::note(QStringLiteral("HAIKU ear: wake taken back (%1)%2").arg(o.value(QStringLiteral("why")).toString(),
                           earDecides() ? QString() : QStringLiteral(" (shadow)")));
        if (!earDecides()) break;
        {
            const qint64 started = qint64(o.value(QStringLiteral("started_ms")).toDouble());
            m_verdictStart = std::max(m_verdictStart, started > 0 ? started : nowMs());
        }
        // Hidden without a word — but only the card of that very wake, with nothing said since.
        if (utt == m_wakeUtt && m_gen == m_wakeGen && m_phase == QLatin1String("listen")) {
            m_wakeUtt.clear();
            m_wakeTentative = false;
            // An agent's answer held for this name: it goes on as if the name had never come.
            if (m_holdAnswer) { releaseHeld(false); break; }
            setPhase(QStringLiteral("cancel"), 900);
        }
        break;
    }
    case EarCommand: earCommand(o); break;
    case EarEnrollState: earEnrollState(o); break;
    case EarLiveVisual: {
#if defined(Q_OS_ANDROID)
        if (m_liveVoice && !m_liveStopPending) {
            const auto act = QNativeInterface::QAndroidApplication::context();
            if (act.isValid()) QJniObject::callStaticMethod<void>("org/umediaplus/TroyLiveScene", "event",
                "(Landroid/app/Activity;Ljava/lang/String;)V", act.object(), QJniObject::fromString(json).object<jstring>());
            QJniEnvironment().checkAndClearExceptions();
        }
#endif
        break;
    }
    case EarLiveState: {
        const QString state = o.value(QStringLiteral("state")).toString();
        if (state == QLatin1String("connecting")) m_liveStopPending = false;
        if (state == QLatin1String("active") && m_liveStopPending) break;
        if (state == QLatin1String("connecting") || state == QLatin1String("active")) {
            if (!m_liveVoice) {
                m_liveVoice = true;
                ++m_gen;
                dropHeld();
                stopSpeaking();
                closeWindow();
                m_pending = Pending();
                m_heard.clear();
                m_answer.clear();
                m_card.clear();
                m_cardData.clear();
            }
            setPhase(state == QLatin1String("active") ? QStringLiteral("listen")
                                                      : QStringLiteral("think"), 0);
        } else {
            m_liveStopPending = false;
            if (m_liveVoice) {
                m_liveVoice = false;
                m_heard.clear();
                m_answer.clear();
                setPhase(QString());
            }
        }
        UmpDebug::note(QStringLiteral("HAIKU Live scene: %1").arg(state));
        break;
    }
    case EarSay: {
        const QString text = o.value(QStringLiteral("text")).toString().trimmed();
        if (text.isEmpty()) break;
        dropHeld();
        if (m_enrolling || m_card == QStringLiteral("enroll")) speak(text, ++m_gen);   // under the enroll card
        else finish(text, QStringLiteral("ear"), nowMs(), ++m_gen);
        break;
    }
    default:
        UmpDebug::note(QStringLiteral("HAIKU ear: unknown message type %1").arg(type));
    }
}

void Haiku::earWake(const QJsonObject &o)
{
    const Spk s = speakerOf(o);
    const bool tentative = o.value(QStringLiteral("tentative")).toBool();
    const QString utt = o.value(QStringLiteral("utt")).toVariant().toString();
    // Scores and reason codes only — never words (the rule of handleText's "not addressed" line).
    UmpDebug::note(QStringLiteral("HAIKU ear: wake%1 p=%2 spk=%3 why=%4%5")
                       .arg(tentative ? QStringLiteral("?") : QString())
                       .arg(o.value(QStringLiteral("p")).toDouble(), 0, 'f', 2).arg(spkText(s))
                       .arg(o.value(QStringLiteral("why")).toString(),
                            earDecides() ? QString() : QStringLiteral(" (shadow)")));
    if (!earDecides() || m_enrolling) return;
    if (m_pttHeld) return;                 // the voice key is down: its own card is up, the PTT command follows
    if (!utt.isEmpty() && utt == m_hushedUtt) {
        UmpDebug::note(QStringLiteral("HAIKU ear: wake for hushed utterance %1 ignored").arg(utt));
        return;
    }
    if (!utt.isEmpty() && utt != m_hushedUtt) m_hushedUtt.clear();
    const QString who = s.p >= kSpeakerSure ? s.name : QString();
    if (tentative) {
        // Only a hint: the card comes up dim; nothing is interrupted, nothing in flight is dropped. Not
        // over an answer or a listening window already on screen — except this very wake's own dim card, which
        // Ear lights up with a second, surer tentative (why …,strong; 03.11.2026).
        const bool again = utt == m_wakeUtt && m_wakeTentative && m_phase == QLatin1String("listen");
        if (!again && !(m_phase.isEmpty() || m_phase == QLatin1String("done") || m_phase == QLatin1String("cancel")))
            return;
        m_wakeUtt = utt;
        m_wakeGen = m_gen;
        m_wakeTentative = true;
        m_speaker = who;
        m_heard.clear(); m_answer.clear(); m_card.clear(); m_cardData.clear();
        // A sure name comes up at full strength at once, ~0.4 s before its boundary is confirmed (tv_debug 31.10-
        // 03.11.2026: of 20 tentative wakes at p >= 0.98, 19 became firm, 1 was taken back; Ear's synthetic mentions
        // and look-alikes: 3 of 111). Still only the card: the barge-in and the new generation wait for the firm WAKE
        // (perf push 03.11.2026, «Слушаю» sooner).
        setPhase(QStringLiteral("listen"), 4000, o.value(QStringLiteral("p")).toDouble() < kStrongTentativeP);
        return;
    }
    // The name, its boundary confirmed: the card at once, and his own voice stops (barge-in).
    if (dialogLive()) m_cutAt = nowMs();   // a «стоп» in this phrase ends the conversation (mediaCommand)
    if (m_speaking) stopSpeaking();
    nameCame();                            // what is on its way is superseded — an agent's answer waits instead
    m_wakeUtt = utt;
    m_wakeGen = m_gen;
    m_wakeTentative = false;
    m_wakeAt = nowMs();
    m_speaker = who;
    m_heard.clear(); m_answer.clear(); m_card.clear(); m_cardData.clear();
    setPhase(QStringLiteral("listen"), kWakeWindowMs);
    emit commandHeard(QString());
}

void Haiku::earCommand(const QJsonObject &o)
{
    if (m_filmMuted) return;
    const Spk s = speakerOf(o);
    const QString text = o.value(QStringLiteral("text")).toString().trimmed();
    if (m_checkActive) {
        if (!m_checkEar && text.contains(QStringLiteral("проверка микрофона"),Qt::CaseInsensitive)) {
            m_checkEar = true;
            UmpDebug::mark(QStringLiteral("mic-check ear-recognized"));
            emit micCheckChanged();
        }
        return;
    }
    const QString by = o.value(QStringLiteral("by")).toString();
    const QString utt = o.value(QStringLiteral("utt")).toVariant().toString();
    const bool handled = o.value(QStringLiteral("handled")).toBool();
    const double p = o.value(QStringLiteral("p")).toDouble();
    const QString how = QStringLiteral("ear by=%1 p=%2 spk=%3").arg(by).arg(p, 0, 'f', 2).arg(spkText(s));
    if (!earDecides()) {
        // Shadow: the old path decides. The PC's verdict is logged — its numbers, not its words.
        const int words = text.isEmpty() ? 0 : int(text.split(QLatin1Char(' '), Qt::SkipEmptyParts).size());
        UmpDebug::note(QStringLiteral("HAIKU ear (shadow): command %1, %2 word(s)%3")
                           .arg(how).arg(words).arg(handled ? QStringLiteral(", handled by the PC") : QString()));
        return;
    }
    if (!utt.isEmpty() && utt == m_hushedUtt) {
        UmpDebug::note(QStringLiteral("HAIKU ear: command for hushed utterance %1 ignored (%2)").arg(utt, how));
        return;
    }
    if (!utt.isEmpty()) m_hushedUtt.clear();
    const bool wasWake = !utt.isEmpty() && utt == m_wakeUtt;
    if (wasWake) { m_wakeUtt.clear(); m_wakeTentative = false; }
    if (by == QLatin1String("ptt")) {
        // What was said with the voice key held (onPtt): a command by itself. Nothing heard: say so and go.
        m_pttWait.stop();
        if (text.isEmpty() && !handled) {
            if (m_wakeUtt != QLatin1String("ptt")) return;   // a tap's window is open: the phrase comes on its own
            UmpDebug::note(QStringLiteral("HAIKU ear: ptt — nothing heard (%1)").arg(how));
            showBubble(QStringLiteral("Не расслышал"), QStringLiteral("error"), 2500);
            setPhase(QStringLiteral("cancel"), 1500);
            return;
        }
    } else if (m_pttHeld) {
        UmpDebug::note(QStringLiteral("HAIKU ear: a command while the voice key is down ignored (%1)").arg(how));
        return;
    }
    {
        // the verdict belongs to the utterance that began at started_ms (TV clock): a late COMMAND for an older
        // one must not cancel the fallback of the phrase kept now
        const qint64 started = qint64(o.value(QStringLiteral("started_ms")).toDouble());
        m_verdictStart = std::max(m_verdictStart, started > 0 ? started : nowMs());
        if (started <= 0 || started >= m_pending.startMs - 300) m_pending = Pending();
    }
    Cmd who{utt, s.id, s.name, s.p};
    if (handled) {
        // The PC did it itself (a profile command, the start of a recording): show and say its answer.
        UmpDebug::note(QStringLiteral("HAIKU ear: handled by the PC (%1)").arg(how));
        const QString say = o.value(QStringLiteral("say")).toString().trimmed();
        m_speaker = s.p >= kSpeakerSure ? s.name : QString();
        dropHeld();
        const int gen = ++m_gen;
        if (say.isEmpty()) {
            if (m_phase == QLatin1String("listen") && wasWake) setPhase(QStringLiteral("cancel"), 900);
            return;
        }
        if (m_speaking) stopSpeaking();
        m_heard = text;
        m_card.clear();
        m_cardData.clear();
        emit commandHeard(text);
        finish(say, QStringLiteral("ear"), nowMs(), gen);
        return;
    }
    if (m_enrolling) {
        UmpDebug::note(QStringLiteral("HAIKU ear: a command during the voice recording ignored (%1)").arg(how));
        return;
    }
    if (by == QLatin1String("window")) {
        // A window command counts if the phrase BEGAN while the window was open.
        const qint64 started = qint64(o.value(QStringLiteral("started_ms")).toDouble());
        if (!m_window.isActive() && (started <= 0 || started > m_windowUntil + 300)) {
            UmpDebug::note(QStringLiteral("HAIKU ear: a window command after the window closed ignored (%1)").arg(how));
            return;
        }
        // Right after «тише» / «громче» / «назад» only another such step continues without the name.
        if (m_windowQuick) {
            if (!quickCommand(text) && !mediaCommand(text, 0, true))
                UmpDebug::note(QStringLiteral("HAIKU quick window: a %1-word phrase that is no volume or player step ignored")
                                   .arg(text.split(QLatin1Char(' '), Qt::SkipEmptyParts).size()));
            return;
        }
        who.followUp = !m_windowFromWake && m_windowAfter != After::None;
    }
    // Into a conversation going on (a window counts from where the phrase began): a «стоп» in it is for him.
    if (dialogLive() || (by == QLatin1String("window") && !m_windowFromWake && m_windowAfter != After::Done))
        m_cutAt = nowMs();
    if (m_speaking) stopSpeaking();
    if (m_window.isActive()) closeWindow();
    runCommand(text, how, who);
}

// The remote's voice key (UmpKeys.java, the owner 06.11.2026: «Пока кнопка нажата слушаем — потом сразу по отжатию
// отправляем запрос»). While it is held every frame going to Ear carries the PTT flag and Ear takes what is said as a
// command to him — no name — cut the moment the key is released (COMMAND by "ptt", earCommand). The card says «Слушаю»
// from the press; his own voice stops and a conversation going on is cut, as the name does it. A tap is the name
// alone: the window opens and the next phrase is the command. Without Ear deciding (shadow, the link down) the press
// opens that window too, and the TV's own path hears the phrase.
void Haiku::onPtt(int state, int heldMs, int keyCode)
{
    UmpDebug::note(QStringLiteral("HAIKU ptt: key %1 %2%3").arg(keyCode)
                       .arg(state == 1 ? QStringLiteral("down") : state == 2 ? QStringLiteral("tap") : QStringLiteral("up"))
                       .arg(state == 1 ? QString() : QStringLiteral(" after %1 ms").arg(heldMs)));
    if (state != 1) m_pttHeld = false;
    if (!m_listening) {
        if (state == 1) showBubble(QStringLiteral("%1 не слушает: «Слушать команды» в Настройках").arg(name()),
                                   QStringLiteral("error"), 5000);
        return;
    }
    if (m_enrolling) return;
    if (state == 1) {
        m_pttHeld = true;
        m_pttWait.stop();
        if (!earDecides()) {
            runCommand(QString(), QStringLiteral("ptt, no Ear"), Cmd{});
            return;
        }
        if (dialogLive()) m_cutAt = nowMs();   // a «стоп» said now ends the conversation (mediaCommand)
        if (m_speaking) stopSpeaking();
        nameCame();
        if (m_window.isActive()) closeWindow();
        m_wakeUtt = QStringLiteral("ptt");
        m_wakeGen = m_gen;
        m_wakeTentative = false;
        m_wakeAt = nowMs();
        m_speaker.clear();
        m_heard.clear(); m_answer.clear(); m_card.clear(); m_cardData.clear();
        setPhase(QStringLiteral("listen"), 35000);   // as long as the key is held (Ear cuts a hold at 30 s)
        emit commandHeard(QString());
        return;
    }
    if (!earDecides()) return;                       // the window opened at the press hears the phrase
    if (state == 2) {
        m_pttWait.stop();
        runCommand(QString(), QStringLiteral("ptt tap"), Cmd{});
        return;
    }
    // Released after speaking: Ear's COMMAND follows (its 0.3 s tail and the final pass). The card waits for it.
    setPhase(QStringLiteral("listen"), 9000);
    m_pttWait.start(8000);
}

void Haiku::pushKeys()
{
#if defined(Q_OS_ANDROID)
    QJniObject::callStaticMethod<void>("org/umediaplus/UmpKeys", "setPttKeys", "(Ljava/lang/String;)V",
                                       QJniObject::fromString(setting("pttKeys", QString())).object<jstring>());
    QJniEnvironment().checkAndClearExceptions();
#endif
}

void Haiku::earEnrollState(const QJsonObject &o)
{
    const QString state = o.value(QStringLiteral("state")).toString();
    const int step = o.value(QStringLiteral("step")).toInt(), total = o.value(QStringLiteral("total")).toInt();
    UmpDebug::note(QStringLiteral("HAIKU ear: enroll %1 %2/%3").arg(state).arg(step).arg(total));
    // While the old path decides, only a recording the TV asked for counts: one misheard «запомни мой голос»
    // in the PC's shadow would otherwise silence every phrase here for half a minute (APK review #6).
    if (!earDecides() && !m_enrollMine && !m_enrolling) {
        UmpDebug::note(QStringLiteral("HAIKU ear: a recording the TV did not ask for ignored (shadow)"));
        return;
    }
    const bool over = state == QLatin1String("done") || state == QLatin1String("aborted");
    if (over) m_enrollMine = false;
    if (m_enrolling != !over) { m_enrolling = !over; emit changed(); }
    const QString say = o.value(QStringLiteral("say")).toString().trimmed();
    if (state == QLatin1String("aborted")) {
        m_card.clear();
        m_cardData.clear();
        setPhase(QStringLiteral("cancel"), 900);
        if (!say.isEmpty()) speak(say, ++m_gen);
        return;
    }
    if (state == QLatin1String("done")) {
        const QString n = o.value(QStringLiteral("name")).toString();
        if (!n.isEmpty() && !m_voices.contains(n)) { m_voices << n; emit changed(); }
    }
    if (m_window.isActive()) closeWindow();
    m_heard.clear();
    m_answer.clear();
    m_speaker.clear();
    m_card = QStringLiteral("enroll");
    m_cardData = compact(QJsonObject{{QStringLiteral("state"), state}, {QStringLiteral("step"), step},
                                     {QStringLiteral("total"), total},
                                     {QStringLiteral("prompt"), o.value(QStringLiteral("prompt")).toString()},
                                     {QStringLiteral("hint"), o.value(QStringLiteral("hint")).toString()},
                                     {QStringLiteral("name"), o.value(QStringLiteral("name")).toString()}});
    // Ear gives up after 30 s without a phrase and says so; the card outlasts that.
    setPhase(QStringLiteral("enroll"), over ? 6000 : 45000);
    if (!say.isEmpty()) speak(say, ++m_gen);
}

bool Haiku::sendEar(int type, const QJsonObject &o)
{
#if defined(Q_OS_ANDROID)
    const jboolean ok = QJniObject::callStaticMethod<jboolean>("org/umediaplus/UmpVoiceLink", "send", "(ILjava/lang/String;)Z",
                                                               jint(type), QJniObject::fromString(compact(o)).object<jstring>());
    QJniEnvironment().checkAndClearExceptions();
    return ok;
#else
    Q_UNUSED(type); Q_UNUSED(o);
    return false;
#endif
}

void Haiku::markCtx()
{
    if (m_earUp && !m_ctxTimer.isActive()) m_ctxTimer.start();
}

// The dialog as Haiku knows it, for Ear: the window (which voice opened it and until when), the card's
// phase, his own voice and our player. Sent only when something changed.
void Haiku::sendCtx()
{
    if (!m_earUp) return;
    const bool open = m_window.isActive();
    const QString kind = !open ? QStringLiteral("none") : m_windowQuick ? QStringLiteral("quick")
                       : m_windowFromWake ? QStringLiteral("wake")
                       : m_windowAfter == After::Answer ? QStringLiteral("answer")
                       : m_windowAfter == After::Done ? QStringLiteral("done") : QStringLiteral("question");
    int volume = -1;
#if defined(Q_OS_ANDROID)
    QJniObject act = QNativeInterface::QAndroidApplication::context();
    if (act.isValid())
        volume = QJniObject::callStaticMethod<jint>("org/umediaplus/UmpVoiceLink", "musicVolume",
                                                    "(Landroid/content/Context;)I", act.object());
    QJniObject::callStaticMethod<void>("org/umediaplus/UmpVoiceLink", "state", "(ZZ)V", jboolean(open),
                                       jboolean(m_playerPlaying || m_saverPlaying));
    QJniEnvironment().checkAndClearExceptions();
#endif
    QJsonObject ctx{
        {QStringLiteral("window"), QJsonObject{{QStringLiteral("open"), open}, {QStringLiteral("kind"), kind},
                                               {QStringLiteral("until_ms"), open ? double(m_windowUntil) : 0.0},
                                               {QStringLiteral("anchor_utt"), open ? m_windowUtt : QString()}}},
        {QStringLiteral("phase"), m_phase},
        {QStringLiteral("speaking"), m_speaking},
        {QStringLiteral("tts_text"), m_ttsText},
        {QStringLiteral("ha_device_id"), setting("device", QString())},
        {QStringLiteral("player"), QJsonObject{{QStringLiteral("playing"), m_playerPlaying || m_saverPlaying},
                                                   {QStringLiteral("volume"), volume}}},
        {QStringLiteral("enrolling"), m_enrolling},
        // the TV's own ear setting: in shadow Ear must not start a recording from speech (APK review #6)
        {QStringLiteral("ear"), earMode()}};
    const QString key = compact(ctx);
    if (key == m_lastCtx) return;
    ctx.insert(QStringLiteral("seq"), m_ctxSeq + 1);
    // remembered only once it is out: a CTX lost on a link that is not up yet goes again with the next change
    if (!sendEar(EarCtx, ctx)) return;
    ++m_ctxSeq;
    m_lastCtx = key;
}

// How a command ended, for Ear's learning: which route took it and what HA said. Commands of the old
// path go too (utt "", src "tv") — in shadow mode those are the ones that decide.
void Haiku::feedback(int gen, const QString &route, const QString &responseType, bool ok, bool cancelled)
{
    if (!m_cmds.contains(gen)) return;     // not a heard command (troydemo)
    const Cmd c = m_cmds.take(gen);
    if (!m_earUp) return;
    sendEar(EarFeedback, QJsonObject{{QStringLiteral("utt"), c.utt}, {QStringLiteral("route"), route},
                                     {QStringLiteral("response_type"), responseType}, {QStringLiteral("ok"), ok},
                                     {QStringLiteral("cancelled"), cancelled},
                                     {QStringLiteral("src"), c.utt.isEmpty() ? QStringLiteral("tv") : QStringLiteral("ear")}});
}

void Haiku::enroll(const QVariant &arg)
{
    const QString op = arg.toMap().value(QStringLiteral("op"), QStringLiteral("start")).toString();
    if (op == QLatin1String("cancel")) {
        if (!m_enrolling && m_card != QStringLiteral("enroll")) return;
        UmpDebug::note(QStringLiteral("HAIKU enroll: cancelled on the TV"));
        sendEar(EarEnroll, QJsonObject{{QStringLiteral("op"), QStringLiteral("cancel")}});
        m_enrolling = false;
        m_enrollMine = false;
        m_card.clear();
        m_cardData.clear();
        setPhase(QStringLiteral("cancel"), 900);
        emit changed();
        return;
    }
    if (!m_earUp) {
        UmpDebug::note(QStringLiteral("HAIKU enroll: no link to the PC (ear=%1)").arg(earMode()));
        m_heard.clear();
        m_card.clear();
        m_cardData.clear();
        finish(QStringLiteral("Нужна связь с ПК"), QStringLiteral("enroll"), nowMs(), ++m_gen);
        return;
    }
    UmpDebug::note(QStringLiteral("HAIKU enroll: asked the PC to record a voice"));
    if (m_speaking) stopSpeaking();
    m_enrollMine = true;
    sendEar(EarEnroll, QJsonObject{{QStringLiteral("op"), QStringLiteral("start")}});
    ++m_gen;
    m_heard.clear();
    m_answer.clear();
    m_speaker.clear();
    m_card = QStringLiteral("enroll");
    m_cardData = compact(QJsonObject{{QStringLiteral("state"), QStringLiteral("starting")},
                                     {QStringLiteral("step"), 0}, {QStringLiteral("total"), 5}});
    setPhase(QStringLiteral("enroll"), 8000);   // Ear answers with its first step at once
}

void Haiku::enrollToggle()
{
    enroll(QVariantMap{{QStringLiteral("op"), (m_enrolling || m_card == QStringLiteral("enroll"))
                                                  ? QStringLiteral("cancel") : QStringLiteral("start")}});
}

void Haiku::setPlayerPlaying(bool playing)
{
    if (playing == m_playerPlaying) return;
    m_playerPlaying = playing;
    markCtx();
}

void Haiku::setSaverPlaying(bool playing)
{
    if (playing == m_saverPlaying) return;
    m_saverPlaying = playing;
    markCtx();
}
