#include "VoiceKids.h"

#include <QRegularExpression>
#include <QSet>
#include <QVector>
#include <algorithm>

namespace VoiceKids {

namespace {

using Words = QSet<QString>;

Words words(const char *list)
{
    Words s;
    for (const QString &w : QString::fromUtf8(list).split(QLatin1Char(' '), Qt::SkipEmptyParts)) s.insert(w);
    return s;
}

// = Haiku.cpp's normalize(): lower case, «ё» → «е», anything but letters and digits → one space.
QString normalize(const QString &s)
{
    QString t = s.toLower();
    t.replace(QChar(0x0451), QChar(0x0435));
    static const QRegularExpression other(QStringLiteral("[^\\p{L}\\p{N}]+"));
    t.replace(other, QStringLiteral(" "));
    return t.simplified();
}

// Spelled as the recognizers write them (GigaAM in Ear, HA's STT): lower-case words, «ё» already «е».
struct Vocab {
    Words filler = words("пожалуйста плиз давай давайте ка ну а же уже сейчас щас тут там вот так ой эй быстро "
                         "быстренько скорее мне нам можешь можно ты будь добр добра телевизор телевизоре тв");
    Words prep = words("в во из на для с со");
    Words kidsAdj = words("детский детского детском детскому детским детская детскую детские детских детскими");
    Words kidsNoun = words("детей детишек малышей ребенка ребенку малыша ребят");   // «режим для детей»
    Words mode = words("режим режима режиме режимом");
    Words adultAdj = words("взрослый взрослого взрослом взрослому взрослым обычный обычного обычном обычному "
                           "обычным нормальный нормального нормальном");
    Words on = words("включи включить включай включаем включим вруби врубить врубай запусти запустить поставь "
                     "поставить ставь сделай сделать перейди перейти переходи переключи переключить переключись "
                     "переключиться активируй активировать верни вернуть вернись открой открыть зайди зайти войди "
                     "войти");
    // Leaving: out of the kids mode, or into the grown-ups' one («выйди в обычный режим»).
    Words exit = words("выйди выйти выходи выходим выход");
    // Switching off: the kids mode only — «выключи взрослый режим» means nothing clear enough to act on.
    Words off = words("выключи выключить выключай выключаем отключи отключить отключай выруби вырубить вырубай "
                      "убери убрать сними снять закончи закончить заверши завершить отмени отменить останови "
                      "остановить прекрати прекратить хватит");
    Words cartoon = words("мультики мультик мультика мультиков мультфильм мультфильмы мультфильма мультфильмов "
                          "мульты мультяшки мультяшку мультяшек мультсериал мультсериалы мультсериалов");
    Words want = words("включи включить включай вруби поставь поставить покажи показать запусти запустить хочу "
                       "хочется хотим смотреть посмотреть посмотрим смотрим глянуть глянем слушать послушать "
                       "послушаем слушаем");
    Words some = words("какой какие какую какой-нибудь нибудь то немного немножко еще");
    // Songs in general: «включи песенки», «включи музыку» (kids mode only — Haiku).
    Words songs = words("песенки песенку песенка песенок песни песню песня песен песенками музыку музыка музыки "
                        "музычку");
    // What Play's title may be called before it: «поставь мультик …», «включи серию …», «включи песенку про …».
    Words kind = words("мультик мультика мультфильм мультфильма мультсериал мультсериала сериал сериала фильм "
                       "фильма кино серию серии про песенку песню песенки песни видео видик видосик ролик канал");
    // «включи свет» in kids mode is the lamp, not a title.
    Words house = words("свет света светильник лампу лампа лампы лампочку люстру торшер ночник гирлянду кондиционер "
                        "кондей обогреватель отопление пылесос бризер бризеры вентилятор музыку музыка песню "
                        "песенку песни радио звук громкость погоду будильник таймер субтитры озвучку паузу");
};

const Vocab &vocab()
{
    static const Vocab v;
    return v;
}

int commonPrefix(const QString &a, const QString &b)
{
    const int n = int(std::min(a.size(), b.size()));
    int i = 0;
    while (i < n && a[i] == b[i]) ++i;
    return i;
}

// One word said for one word of a title: the same word, or the same stem with a different case ending
// (≤ 2 letters on each side: «пеппу» / «пеппа», «кота» / «кот», «медведя» / «медведь»).
bool wordFits(const QString &said, const QString &title)
{
    if (said == title) return true;
    const int cp = commonPrefix(said, title);
    return cp >= 3 && said.size() - cp <= 2 && title.size() - cp <= 2;
}

// For matching only: ь/ъ dropped, as SearchCore::normForSearch does — the recognizers drop them now and then.
QStringList titleWords(const QString &s)
{
    QString t = normalize(s);
    t.remove(QChar(0x044C));   // ь
    t.remove(QChar(0x044A));   // ъ
    return t.split(QLatin1Char(' '), Qt::SkipEmptyParts);
}

} // namespace

QString name(Cmd cmd)
{
    switch (cmd) {
    case Cmd::On: return QStringLiteral("on");
    case Cmd::Off: return QStringLiteral("off");
    case Cmd::Cartoons: return QStringLiteral("cartoons");
    case Cmd::Play: return QStringLiteral("play");
    case Cmd::Songs: return QStringLiteral("songs");
    case Cmd::None: break;
    }
    return QString();
}

Intent parse(const QString &text)
{
    const Vocab &v = vocab();
    const QStringList w = normalize(text).split(QLatin1Char(' '), Qt::SkipEmptyParts);
    if (w.isEmpty() || w.size() > 8) return {};
    const auto any = [&w](const Words &set) {
        return std::any_of(w.begin(), w.end(), [&set](const QString &x) { return set.contains(x); });
    };

    // The mode: «детский» (or «для детей») and «режим», and nothing but verbs and filler around them.
    const bool known = std::all_of(w.begin(), w.end(), [&v](const QString &x) {
        return v.filler.contains(x) || v.prep.contains(x) || v.kidsAdj.contains(x) || v.kidsNoun.contains(x)
            || v.mode.contains(x) || v.adultAdj.contains(x) || v.on.contains(x) || v.exit.contains(x)
            || v.off.contains(x);
    });
    if (known && any(v.mode)) {
        const bool kids = any(v.kidsAdj) || (w.contains(QStringLiteral("для")) && any(v.kidsNoun));
        const bool adult = any(v.adultAdj);
        if (kids && !adult) return {any(v.off) || any(v.exit) ? Cmd::Off : Cmd::On, {}};
        if (adult && !kids && !any(v.off)) return {Cmd::Off, {}};
        return {};
    }

    // «включи мультики»: cartoons in general — no title, nothing else.
    const bool cartoonsOnly = std::all_of(w.begin(), w.end(), [&v](const QString &x) {
        return v.cartoon.contains(x) || v.want.contains(x) || v.filler.contains(x) || v.some.contains(x)
            || v.kidsAdj.contains(x) || v.kidsNoun.contains(x) || x == QStringLiteral("для");
    });
    if (cartoonsOnly && any(v.cartoon)) return {Cmd::Cartoons, {}};

    // «включи песенки»: the kids' songs in general.
    const bool songsOnly = std::all_of(w.begin(), w.end(), [&v](const QString &x) {
        return v.songs.contains(x) || v.want.contains(x) || v.filler.contains(x) || v.some.contains(x)
            || v.kidsAdj.contains(x) || v.kidsNoun.contains(x) || x == QStringLiteral("для");
    });
    if (songsOnly && any(v.songs)) return {Cmd::Songs, {}};

    // «включи блуи», «хочу посмотреть щенячий патруль», «поставь мультик про кота леопольда». Never the mode
    // itself said with more words around it («включи детский режим через час»: the agents').
    if (any(v.mode)) return {};
    int i = 0;
    while (i < w.size() && v.filler.contains(w[i])) ++i;
    if (i >= w.size() || !v.want.contains(w[i])) return {};
    while (i < w.size() && (v.want.contains(w[i]) || v.filler.contains(w[i]))) ++i;
    while (i < w.size() && (v.kind.contains(w[i]) || v.cartoon.contains(w[i]))) ++i;
    QStringList rest = w.mid(i);
    while (!rest.isEmpty() && v.filler.contains(rest.last())) rest.removeLast();   // «… пожалуйста»
    if (rest.isEmpty() || v.house.contains(rest.first()) || v.prep.contains(rest.first())) return {};
    return {Cmd::Play, rest.join(QLatin1Char(' '))};
}

Exit mayExit(const Voice &v, const QStringList &adultIds)
{
    if (!v.ear) return Exit::NoEar;
    if (v.id.isEmpty() || v.p < kSure) return Exit::Unknown;
    if (!adultIds.contains(v.id)) return Exit::NotListed;
    return Exit::Allowed;
}

QString exitCode(Exit e)
{
    switch (e) {
    case Exit::Allowed: return QString();
    case Exit::NoEar: return QStringLiteral("noear");
    case Exit::Unknown: return QStringLiteral("unknown");
    case Exit::NotListed: return QStringLiteral("notlisted");
    }
    return QStringLiteral("unknown");
}

QString refusal(Exit why, const QString &name)
{
    switch (why) {
    case Exit::Allowed: return QString();
    case Exit::NoEar:
        return QStringLiteral("Сейчас я не узнаю голоса. Выключить детский режим можно по PIN.");
    case Exit::NotListed:
        if (!name.isEmpty())
            return QStringLiteral("%1, вашему голосу не разрешено выключать детский режим. Можно по PIN.").arg(name);
        break;
    case Exit::Unknown: break;
    }
    return QStringLiteral("Выключить может только взрослый. Позови маму или папу!");
}

int titleScore(const QString &query, const QString &title)
{
    const QStringList q = titleWords(query), t = titleWords(title);
    if (q.isEmpty() || t.isEmpty() || q.size() > t.size()) return 0;
    QVector<bool> used(t.size(), false);
    QVector<int> at;
    for (const QString &said : q) {
        int hit = -1;
        for (int j = 0; j < t.size() && hit < 0; ++j)
            if (!used[j] && wordFits(said, t[j])) hit = j;
        if (hit < 0) return 0;
        used[hit] = true;
        at << hit;
    }
    if (q.size() == t.size()) return 3;
    std::sort(at.begin(), at.end());
    bool start = true;
    for (int k = 0; k < at.size(); ++k) start = start && at[k] == k;
    if (start) return 2;
    if (q.size() == 1 && t[at[0]].size() >= 5) {
        bool longest = true;
        for (int j = 0; j < t.size(); ++j)
            if (j != at[0] && t[j].size() >= t[at[0]].size()) longest = false;
        if (longest) return 1;
    }
    return 0;
}

} // namespace VoiceKids
