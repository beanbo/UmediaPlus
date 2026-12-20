#include "VoiceMedia.h"

#include <QHash>
#include <QRegularExpression>
#include <QSet>
#include <QStringList>
#include <algorithm>
#include <cmath>
#include <initializer_list>

namespace VoiceMedia {

namespace {

using Words = QSet<QString>;

Words words(const char *list)
{
    Words s;
    for (const QString &w : QString::fromUtf8(list).split(QLatin1Char(' '), Qt::SkipEmptyParts)) s.insert(w);
    return s;
}

Words join(Words a, const Words &b)
{
    a.unite(b);
    return a;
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

// Every word a player command may consist of, by its role. Spelled as the recognizers write them:
// GigaAM (Трой Ear) and HA's STT both give lower-case words; «ё» is «е» after normalize().
struct Vocab {
    Words filler = words("пожалуйста плиз please давай давайте ка ну а же уже сейчас щас тут там вот так ой эй "
                         "быстро быстренько срочно скорее мне нам его ее это этот эту эти можешь можно ты будь "
                         "добр добра");
    Words prep = words("на в во с со из к ко по до за от");
    Words music = words("музыку музыка музыки песню песня песни песенку песенки трек трека композицию композиция мелодию мелодия саундтрек");
    Words episodes = words("серию серия эпизод");
    Words objects = join(words("фильм фильма фильме кино сериал сериала серию серия серии эпизод эпизода видео видос "
                               "видосик ролик мультик мультфильм мультики передачу запись плеер плеера плеере "
                               "проигрыватель воспроизведение просмотр"), music);

    Words dismiss = words("отмена отмени отменить отменяю забудь забей ничего неважно замолчи помолчи молчи "
                          "заткнись умолкни тсс проехали замолкни молчать достаточно довольно");
    Words dismissExtra = words("не надо нужно важно все уже спасибо больше");   // «спасибо, не надо»
    Words halt = words("стоп stop хватит прекрати прекратить остановись остановитесь стой харэ баста перестань");
    // His own talk (APK 75): «хватит болтать», «не отвечай», «перестань говорить».
    Words talk = words("отвечай отвечать отвечаешь говори говорить говоришь болтай болтать болтаешь рассказывай "
                       "рассказывать разговаривай разговаривать");
    Words conj = words("и");
    Words pause = words("пауза паузу паузе паузой пауз останови остановить приостанови приостановить замри "
                        "тормозни притормози");
    Words pauseHelpers = words("поставь поставить ставь поставьте сделай сделать нажми нажать включи включить "
                               "ненадолго");
    Words unpause = words("сними снять снимай убери убрать отпусти отожми выключи выключить отключи");
    Words pauseNouns = words("пауза паузу паузы паузе пауз");
    // «должи»: «Трой, продолжи» came back from HA's STT as «тройка должи» (16.10.2026) — the name took
    // the «про».
    Words resume = words("продолжи продолжай продолжить продолжим продолжаем продолжайте должи должай возобнови "
                         "возобновить играй воспроизведи воспроизводи воспроизвести плей play поехали погнали");
    Words resumePair = words("смотрим смотри смотреть слушаем слушать слушай едем");   // only with «дальше»
    Words resumeExtra = words("дальше того места где остановились остановился остановилась мы");
    Words onward = words("дальше");
    Words next = words("следующая следующую следующий следующее следующей следующего следующие некст next "
                       "переключи переключай переключить");
    // «другую песню» is the next one; «другой фильм» is a choice for the agents.
    Words other = words("другую другой другая другое");
    Words nextHelpers = words("включи включай поставь поставить давай перейди переходи хочу еще");
    Words prev = words("предыдущая предыдущую предыдущий предыдущее предыдущей предыдущего прошлая прошлую прошлый "
                       "прошлое прошлой прошлого");
    Words prevHelpers = words("включи поставь поставить давай верни вернись перейди хочу назад обратно");
    Words seekFwd = words("промотай промотать промотаем мотни мотай прокрути прокрутить перескочи проскочи прыгни");
    Words seekAny = words("перемотай перемотать перемотаем перемотка перемотку перекрути");
    Words seekBack = words("отмотай отмотать отмотаем верни");
    Words dirFwd = words("вперед");
    Words dirBack = words("назад обратно");
    Words seekExtra = words("немного чуть чуток чуточку слегка капельку еще дальше");
    Words restart = words("сначала заново");
    Words restartFrom = words("с в к");
    Words restartStart = words("начала начало началу");
    Words restartHelpers = words("перемотай перемотать промотай отмотай верни вернись вернуться включи поставь давай "
                                 "начни начать посмотрим смотрим играй запусти самого");
    Words skip = words("пропусти пропустить пропускай скипни скип skip");
    Words skipIntro = words("заставку заставка заставки вступление интро intro опенинг начало");
    Words skipRecap = words("рекап пересказ ранее");
    Words skipCredits = words("титры титров");
    Words skipSponsor = words("рекламу рекламку интеграцию");
    Words sponsorPart = words("блок вставку");
    Words sponsorAdjective = words("рекламную рекламный спонсорскую спонсорский");
    Words youtube = words("ютуб ютубе youtube");
    Words close = words("закрой закрыть закройте выключи выключить выруби вырубай выйди выйти заверши завершить");
    Words again = words("еще раз");
    Words all = words("все уже");

    // ---- the second batch ----
    // «титры» alone are the credits (skipCredits), never the subtitles.
    Words subs = words("субтитры субтитров субтитрами субтитр субтитра субтитрах сабы сабов сабами");
    Words subsOn = words("включи включить включай покажи показать верни вернуть дай добавь нужны хочу с");
    Words subsOff = words("выключи выключить отключи отключить убери убрать скрой скрыть спрячь выруби без");
    Words subsRu = words("русские русских русском русский русски");
    Words subsEn = words("английские английских английском английский");
    Words dub = words("озвучку озвучка озвучки озвучкой озвучке перевод перевода переводом дорожку дорожка дорожки "
                      "аудиодорожку");
    Words dubVerbs = words("переключи переключить переключай смени сменить поменяй поменять другую другой другая "
                           "следующую следующая следующий включи давай поставь");
    // Speed (parsed before the amounts: its numbers are rates).
    Words speedNoun = words("скорость скорости скоростью");
    Words faster = words("ускорь ускорить ускоряй быстрее побыстрее");
    Words slower = words("замедли замедлить замедляй медленнее помедленнее");
    Words speedNormal = words("нормальная нормальную нормальной обычная обычную обычной стандартная стандартную "
                              "стандартной");
    Words speedRest = words("и в на раза раз поставь сделай включи верни установи давай воспроизведения "
                            "просмотра еще");
    Words sleepVerbs = words("выключи выключить выключись выруби вырубись закрой заверши останови пауза паузу поставь "
                             "усыпи засыпаю засну");
    Words sleepObjects = words("телевизор телик телек тв все");
    Words timer = words("таймер таймера таймером");
    Words sleepNoun = words("сна сон");
    Words timerOff = words("выключи выключить отключи отключить отмени отменить убери убрать сбрось сбросить не надо");
    Words after = words("через спустя");
    // Questions about what plays: every word one of these.
    Words remainKey = words("осталось остается долго закончится кончится конца");
    Words remainRest = words("сколько еще до конца конец когда минут времени там");
    Words songKey = words("песня песню песни трек трека композиция мелодия музыка саундтрек играет звучит поет исполняет "
                          "исполнитель");
    Words songAsk = words("что как кто чья чей какая какой называется название за");
    Words songDemo = words("этом этой");
    Words shazamWords = words("шазам шазамни зашазамь shazam");
    Words recognizeVerbs = words("узнай узнать определи определить распознай распознать найди найти");
    Words lyricsWord = words("текст текста тексты слова слов лирика лирику");
    Words karaokeWord = words("караоке");
    Words lyricsOn = words("включи включить включай покажи показать открой открыть верни вернуть дай добавь нужны хочу с");
    Words lyricsOff = words("выключи выключить отключи отключить убери убрать скрой скрыть спрячь закрой закрыть выруби без");
    Words saveVerbs = words("запомни сохрани добавь лайкни лайк отметь нравится понравилась");
    Words saveRest = words("эту эта это мне в мое мою избранное понравившиеся любимые поставь");
    // Per-series auto-skip toggle: «выключи автоперемотку», «отключи автопропуск заставок для этого сериала»,
    // «не перематывай заставки», «включи автоперемотку».
    Words autoSkipWord = words("автоперемотка автоперемотку автоперемотки автоперемоткой автопропуск автопропуска "
                               "автопропуски автопропуском автоскип");
    Words autoSkipAuto = words("автоматический автоматическую автоматическое автоматические автоматически авто");
    Words autoSkipAction = words("пропуск пропуска пропускать пропускай пропусти перемотка перемотку перемотки "
                                 "перематывать перематывай перемотай скип скипать");
    Words autoSkipIntro = words("заставка заставку заставки заставок заставкой заставками интро intro опенинг "
                                "опенинги вступление вступления");
    Words autoSkipOn = words("включи включить включай верни вернуть поставь поставить оставь оставить разреши "
                             "разрешить активируй");
    Words autoSkipOff = words("выключи выключить выключай отключи отключить отключай убери убрать отмени отменить "
                              "сбрось сбросить запрети запретить перестань хватит");
    Words autoSkipNeg = words("не без");
    Words autoSkipScope = words("для этого этой этом здесь тут данном данной данного текущего текущем "
                                "сериала сериале сериал шоу больше");
};

const Vocab &vocab()
{
    static const Vocab v;
    return v;
}

// GigaAM spells numbers out, Whisper may write digits: both.
int numberWord(const QString &w)
{
    static const QHash<QString, int> n = [] {
        static const struct { const char *w; int v; } table[] = {
            {"ноль", 0}, {"нуль", 0}, {"один", 1}, {"одна", 1}, {"одну", 1}, {"одно", 1}, {"два", 2}, {"две", 2},
            {"пару", 2}, {"пара", 2}, {"три", 3}, {"четыре", 4}, {"пять", 5}, {"шесть", 6}, {"семь", 7},
            {"восемь", 8}, {"девять", 9}, {"десять", 10}, {"одиннадцать", 11}, {"двенадцать", 12},
            {"тринадцать", 13}, {"четырнадцать", 14}, {"пятнадцать", 15}, {"шестнадцать", 16},
            {"семнадцать", 17}, {"восемнадцать", 18}, {"девятнадцать", 19}, {"двадцать", 20}, {"тридцать", 30},
            {"сорок", 40}, {"пятьдесят", 50}, {"шестьдесят", 60}, {"семьдесят", 70}, {"восемьдесят", 80},
            {"девяносто", 90}, {"сто", 100}, {"двести", 200}, {"триста", 300}};
        QHash<QString, int> h;
        for (const auto &e : table) h.insert(QString::fromUtf8(e.w), e.v);
        return h;
    }();
    bool digits = false;
    const int d = w.toInt(&digits);
    if (digits) return d >= 0 && d <= 100000 ? d : -1;
    return n.value(w, -1);
}

qint64 unitMs(const QString &w)
{
    static const Words sec = words("секунда секунду секунды секунд сек секундочку секундочки");
    static const Words min = words("минута минуту минуты минут мин минутку минуточку минутки");
    static const Words hour = words("час часа часов часик часок");
    if (sec.contains(w)) return 1000;
    if (min.contains(w)) return 60000;
    if (hour.contains(w)) return 3600000;
    return 0;
}

struct Amount { qint64 ms = 0; bool found = false; bool unit = false; };   // unit: a unit word was said

// Takes «на две минуты тридцать секунд», «30 секунд», «полчаса», «полторы минуты» out of the words and
// adds it up. A number no unit follows is seconds («на 30 вперёд»), a unit with no number is one of it
// («на минуту»); «несколько» is ten seconds or three of a bigger unit.
Amount takeAmount(QStringList &w)
{
    Amount a;
    double pending = -1;     // a number still waiting for its unit
    bool several = false;
    QStringList rest;
    auto flush = [&] {
        if (pending >= 0) { a.ms += qint64(std::llround(pending * 1000)); a.found = true; pending = -1; }
    };
    for (const QString &t : w) {
        if (t == QStringLiteral("полминуты")) { flush(); a.ms += 30000; a.found = a.unit = true; continue; }
        if (t == QStringLiteral("полчаса")) { flush(); a.ms += 1800000; a.found = a.unit = true; continue; }
        double v = -1;
        if (const int n = numberWord(t); n >= 0) v = n;
        else if (t == QStringLiteral("пол")) v = 0.5;
        else if (t == QStringLiteral("полторы") || t == QStringLiteral("полтора")) v = 1.5;
        if (v >= 0) {
            // «двадцать пять», «сто двадцать пять»: a smaller number right after a round bigger one adds up.
            const qint64 p = qint64(pending);
            const bool adds = pending >= 20 && v >= 1 && double(p) == pending
                              && ((p % 10 == 0 && v < 10) || (p % 100 == 0 && v < 100));
            if (adds) pending += v;
            else { flush(); pending = v; }
            continue;
        }
        if (t == QStringLiteral("несколько")) { flush(); several = true; continue; }
        if (const qint64 unit = unitMs(t); unit > 0) {
            const double k = pending >= 0 ? pending : several ? (unit == 1000 ? 10 : 3) : 1;
            a.ms += qint64(std::llround(k * double(unit)));
            a.found = a.unit = true;
            pending = -1;
            several = false;
            continue;
        }
        flush();
        if (several) { rest << QStringLiteral("несколько"); several = false; }   // no unit: not an amount
        rest << t;
    }
    flush();
    if (several) rest << QStringLiteral("несколько");
    w = rest;
    return a;
}

constexpr qint64 kMaxSeekMs = 3 * 3600 * 1000;   // script.umediaplus_peremotat's limit too
constexpr qint64 kMaxSleepMs = 10 * 3600 * 1000;

constexpr double kRates[] = {0.5, 0.75, 1.0, 1.25, 1.5, 2.0};

// «скорость полтора», «1,5» (normalize() leaves «1 5»), «один и двадцать пять», «ноль семьдесят пять»,
// «в два раза медленнее», «нормальная скорость», a bare «ускорь» / «медленнее». Before takeAmount():
// these numbers are rates, not seconds. Every word must belong to the phrase, as everywhere here.
Intent speed(const QStringList &w)
{
    const Vocab &v = vocab();
    bool noun = false, fast = false, slow = false, normal = false;
    QList<double> nums;
    for (int i = 0; i < w.size(); ++i) {
        const QString &t = w[i];
        if (v.speedNoun.contains(t)) noun = true;
        else if (v.faster.contains(t)) fast = true;
        else if (v.slower.contains(t)) slow = true;
        else if (v.speedNormal.contains(t)) normal = true;
        else if (t == QStringLiteral("полтора") || t == QStringLiteral("полторы")) nums << 1.5;
        else if (t == QStringLiteral("половина") || t == QStringLiteral("половину") || t == QStringLiteral("пол")) nums << 0.5;
        else if (t == QStringLiteral("двойная") || t == QStringLiteral("двойную") || t == QStringLiteral("двукратная")) nums << 2;
        else if (t == QStringLiteral("четверти") && !nums.isEmpty() && nums.back() == 3) nums.back() = 0.75;
        else if (const int n = numberWord(t); n >= 0 && !v.filler.contains(t)) {
            // «двадцать пять»: a round ten and a unit after it are one number.
            if (!nums.isEmpty() && nums.back() >= 20 && nums.back() < 100 && int(nums.back()) % 10 == 0 && n > 0 && n < 10)
                nums.back() += n;
            else
                nums << n;
        }
        else if (!v.speedRest.contains(t) && !v.filler.contains(t) && !v.objects.contains(t)) return {};
    }
    if (!noun && !fast && !slow && !normal) return {};
    Intent in;
    in.cmd = Cmd::Speed;
    double rate = 0;
    if (normal) rate = 1;
    else if (nums.size() == 1) rate = nums[0];
    else if (nums.size() == 2 && nums[0] <= 2 && nums[1] >= 1) {   // «1 5» → 1,5; «один двадцать пять» → 1,25
        double frac = nums[1];
        while (frac >= 1) frac /= 10;
        rate = nums[0] + frac;
    } else if (nums.size() > 2) return {};
    if (rate > 0 && slow && rate > 1) rate = 1 / rate;   // «в два раза медленнее»
    if (rate > 0) { in.rate = snapRate(rate); return in; }
    if (!fast && !slow) return {};   // «скорость» alone says nothing
    in.dir = fast ? 1 : -1;
    return in;
}

// The questions about what plays and «запомни»: no amounts in them («сколько минут осталось» has a unit
// that takeAmount() would take for a jump), so they are read off the words as said.
Intent question(const QStringList &w)
{
    const Vocab &v = vocab();
    auto has = [&w](const Words &s) {
        return std::any_of(w.cbegin(), w.cend(), [&s](const QString &t) { return s.contains(t); });
    };
    auto only = [&w](std::initializer_list<const Words *> sets) {
        return std::all_of(w.cbegin(), w.cend(), [&sets](const QString &t) {
            return std::any_of(sets.begin(), sets.end(), [&t](const Words *s) { return s->contains(t); });
        });
    };
    static const Words units = words("минут минуты минута секунд секунды времени");
    static const Words saveKey = words("мое мою избранное лайкни лайк нравится понравилась");
    Intent in;
    if (has(v.remainKey) && only({&v.remainKey, &v.remainRest, &units, &v.objects, &v.filler, &v.prep}))
        in.cmd = Cmd::Remain;
    else if ((has(v.songKey) && has(v.songAsk) && only({&v.songKey, &v.songAsk, &v.music, &v.filler, &v.prep}))
             || (has(v.music) && has(v.songAsk) && only({&v.songKey, &v.songAsk, &v.songDemo, &v.music, &v.objects, &v.filler, &v.prep}))
             || ((has(v.shazamWords) || (has(v.recognizeVerbs) && has(v.music)))
                 && only({&v.shazamWords, &v.recognizeVerbs, &v.songDemo, &v.music, &v.songKey, &v.objects, &v.filler, &v.prep})))
        in.cmd = Cmd::Song;
    else if (has(v.saveVerbs) && (has(v.music) || has(saveKey))
             && only({&v.saveVerbs, &v.saveRest, &v.music, &v.filler, &v.prep}))
        in.cmd = Cmd::Save;
    return in;
}

} // namespace

double snapRate(double rate)
{
    double best = 1.0;
    for (const double r : kRates)
        if (std::abs(r - rate) < std::abs(best - rate)) best = r;
    return best;
}

QString rateLabel(double rate)
{
    QString s = QString::number(rate, 'g', 3);
    s.replace(QLatin1Char('.'), QLatin1Char(','));
    return s + QStringLiteral("×");
}

QString name(Cmd cmd)
{
    switch (cmd) {
    case Cmd::Pause: return QStringLiteral("pause");
    case Cmd::Resume: return QStringLiteral("resume");
    case Cmd::Onward: return QStringLiteral("onward");
    case Cmd::Next: return QStringLiteral("next");
    case Cmd::Prev: return QStringLiteral("prev");
    case Cmd::Seek: return QStringLiteral("seek");
    case Cmd::Restart: return QStringLiteral("restart");
    case Cmd::Skip: return QStringLiteral("skip");
    case Cmd::Sponsor: return QStringLiteral("sponsor");
    case Cmd::Close: return QStringLiteral("close");
    case Cmd::Halt: return QStringLiteral("halt");
    case Cmd::Dismiss: return QStringLiteral("dismiss");
    case Cmd::Again: return QStringLiteral("again");
    case Cmd::UndoSeek: return QStringLiteral("undoSeek");
    case Cmd::Subs: return QStringLiteral("subs");
    case Cmd::Dub: return QStringLiteral("dub");
    case Cmd::Speed: return QStringLiteral("speed");
    case Cmd::Sleep: return QStringLiteral("sleep");
    case Cmd::Remain: return QStringLiteral("remain");
    case Cmd::Song: return QStringLiteral("song");
    case Cmd::Save: return QStringLiteral("save");
    case Cmd::Lyrics: return QStringLiteral("lyrics");
    case Cmd::AutoSkip: return QStringLiteral("autoSkip");
    case Cmd::None: break;
    }
    return QString();
}

Intent parse(const QString &text)
{
    QStringList w = normalize(text).split(QLatin1Char(' '), Qt::SkipEmptyParts);
    if (w.isEmpty() || w.size() > 10) return {};
    if (const Intent sp = speed(w); sp.cmd != Cmd::None) return sp;
    if (const Intent q = question(w); q.cmd != Cmd::None) return q;
    const Amount a = takeAmount(w);
    if (w.isEmpty()) return {};          // an amount alone is not a command
    const bool plain = !a.found;         // only a seek (and «пауза на минутку») may carry an amount
    const Vocab &v = vocab();
    auto has = [&w](const Words &s) {
        return std::any_of(w.cbegin(), w.cend(), [&s](const QString &t) { return s.contains(t); });
    };
    auto word = [&w](const char *x) { return w.contains(QString::fromUtf8(x)); };
    // Every word is one of these: the phrase is nothing but this command.
    auto only = [&w](std::initializer_list<const Words *> sets) {
        return std::all_of(w.cbegin(), w.cend(), [&sets](const QString &t) {
            return std::any_of(sets.begin(), sets.end(), [&t](const Words *s) { return s->contains(t); });
        });
    };
    Intent in;
    auto is = [&in](Cmd c) { in.cmd = c; return in; };
    if (plain && (w.join(QLatin1Char(' ')) == QStringLiteral("верни как было") ||
                  w.join(QLatin1Char(' ')) == QStringLiteral("отмени перемотку"))) return is(Cmd::UndoSeek);

    // Per-series auto-skip toggle: before Skip / Seek / Close so «выключи автоперемотку для этого сериала»
    // is never confused with Close («выключи сериал») or Skip («пропусти заставку»).
    {
        const bool hasAutoWord = has(v.autoSkipWord);
        const bool hasAutoPair = has(v.autoSkipAuto) && has(v.autoSkipAction);
        const bool hasSkipIntroToggle = has(v.autoSkipIntro) && has(v.autoSkipAction)
                                        && (has(v.autoSkipOff) || has(v.autoSkipOn) || has(v.autoSkipNeg));
        const bool autoSkipNegVerb = has(v.autoSkipNeg) && (has(v.autoSkipAction) || hasAutoWord);
        if (plain && (hasAutoWord || hasAutoPair || hasSkipIntroToggle)
            && (has(v.autoSkipOff) || has(v.autoSkipOn) || autoSkipNegVerb)
            && only({&v.autoSkipWord, &v.autoSkipAuto, &v.autoSkipAction, &v.autoSkipIntro,
                     &v.autoSkipOn, &v.autoSkipOff, &v.autoSkipNeg, &v.autoSkipScope,
                     &v.filler, &v.prep})) {
            in.dir = (has(v.autoSkipOff) || has(v.autoSkipNeg)) ? -1 : 1;
            return is(Cmd::AutoSkip);
        }
    }

    // About his own talk, never the film's: «не отвечай», «хватит болтать», «а всё, остановись, больше не отвечай»
    // (24.10.2026 20:45 that one went to Claude, who said «Хорошо, молчу.»). A talk verb alone («говори») is not.
    if (plain && has(v.talk) && (has(v.halt) || has(v.dismiss) || word("не"))
        && only({&v.talk, &v.halt, &v.dismiss, &v.dismissExtra, &v.conj, &v.filler}))
        return is(Cmd::Dismiss);
    if (plain && has(v.dismiss) && only({&v.dismiss, &v.dismissExtra, &v.filler})) return is(Cmd::Dismiss);
    if (plain && word("не") && (word("надо") || word("нужно") || word("важно")) && only({&v.dismissExtra, &v.filler}))
        return is(Cmd::Dismiss);
    if (plain && word("все") && only({&v.dismissExtra, &v.filler})) return is(Cmd::Dismiss);   // «всё», «всё, спасибо»
    if (plain && has(v.halt) && only({&v.halt, &v.all, &v.filler, &v.objects, &v.pauseHelpers, &v.prep}))
        return is(Cmd::Halt);
    // «сними с паузы», «убери паузу» — before «пауза» itself.
    if (plain && has(v.unpause) && has(v.pauseNouns) && only({&v.unpause, &v.pauseNouns, &v.prep, &v.objects, &v.filler}))
        return is(Cmd::Resume);
    if (plain && (has(v.restart) || (has(v.restartFrom) && has(v.restartStart))) && !has(v.skip)
        && only({&v.restart, &v.restartFrom, &v.restartStart, &v.restartHelpers, &v.objects, &v.filler, &v.prep}))
        return is(Cmd::Restart);
    if (plain && (has(v.skipSponsor) || (has(v.sponsorPart) && has(v.sponsorAdjective)))
        && (has(v.skip) || has(v.seekFwd) || has(v.seekAny))
        && only({&v.skipSponsor, &v.sponsorPart, &v.sponsorAdjective, &v.youtube,
                 &v.skip, &v.seekFwd, &v.seekAny, &v.filler, &v.prep}))
        return is(Cmd::Sponsor);
    if (has(v.skip)) {
        if (a.found) {                   // «пропусти пять минут»
            if (!only({&v.skip, &v.dirFwd, &v.objects, &v.filler, &v.prep})) return {};
            in.dir = 1;
            in.ms = std::min(a.ms, kMaxSeekMs);
            return is(Cmd::Seek);
        }
        if ((has(v.music) || has(v.episodes)) && only({&v.skip, &v.objects, &v.filler, &v.prep})) return is(Cmd::Next);
        if (!only({&v.skip, &v.skipIntro, &v.skipRecap, &v.skipCredits, &v.filler, &v.prep})) return {};
        in.target = has(v.skipIntro) ? QStringLiteral("intro") : has(v.skipRecap) ? QStringLiteral("recap")
                  : has(v.skipCredits) ? QStringLiteral("credits") : QString();
        return is(Cmd::Skip);
    }
    if (plain && has(v.prev) && only({&v.prev, &v.prevHelpers, &v.objects, &v.filler, &v.prep})) return is(Cmd::Prev);
    if (plain && (has(v.next) || (has(v.other) && has(v.music)))
        && only({&v.next, &v.other, &v.nextHelpers, &v.objects, &v.filler, &v.prep}))
        return is(Cmd::Next);
    if (plain && has(v.close) && has(v.objects) && only({&v.close, &v.objects, &v.filler, &v.prep})) return is(Cmd::Close);
    if (has(v.pause) && only({&v.pause, &v.pauseHelpers, &v.objects, &v.filler, &v.prep})) return is(Cmd::Pause);
    if (plain && (has(v.resume) || (word("дальше") && has(v.resumePair)))
        && only({&v.resume, &v.resumePair, &v.resumeExtra, &v.objects, &v.filler, &v.prep}))
        return is(Cmd::Resume);
    const bool verb = has(v.seekFwd) || has(v.seekAny) || has(v.seekBack);
    const bool fwd = has(v.dirFwd), back = has(v.dirBack);
    if ((verb || fwd || back || (a.found && word("еще")))
        && only({&v.seekFwd, &v.seekAny, &v.seekBack, &v.dirFwd, &v.dirBack, &v.seekExtra, &v.objects, &v.filler, &v.prep})) {
        if (fwd && back) return {};
        if (a.found && a.ms == 0) return is(Cmd::Restart);           // «перемотай на ноль»
        in.dir = fwd ? 1 : back ? -1 : has(v.seekBack) ? -1
               : (has(v.seekFwd) || (verb && word("дальше"))) ? 1 : 0;
        in.ms = a.found ? std::min(a.ms, kMaxSeekMs) : 0;
        return is(Cmd::Seek);
    }
    if (plain && word("дальше") && only({&v.onward, &v.filler, &v.objects})) return is(Cmd::Onward);
    if (plain && word("еще") && only({&v.again, &v.filler})) return is(Cmd::Again);

    // ---- the second batch ----
    if (plain && has(v.subs) && only({&v.subs, &v.subsOn, &v.subsOff, &v.subsRu, &v.subsEn, &v.objects, &v.filler, &v.prep})) {
        in.dir = has(v.subsOff) ? -1 : (has(v.subsOn) || has(v.subsRu) || has(v.subsEn)) ? 1 : 0;
        in.target = has(v.subsRu) ? QStringLiteral("ru") : has(v.subsEn) ? QStringLiteral("en") : QString();
        return is(Cmd::Subs);
    }
    if (plain && ((has(v.karaokeWord) && only({&v.karaokeWord, &v.lyricsOn, &v.lyricsOff, &v.music, &v.filler, &v.prep}))
                  || (has(v.lyricsWord) && (has(v.music) || has(v.lyricsOn) || has(v.lyricsOff))
                      && only({&v.lyricsWord, &v.music, &v.lyricsOn, &v.lyricsOff, &v.filler, &v.prep})))) {
        in.dir = has(v.lyricsOff) ? -1 : has(v.lyricsOn) ? 1 : 0;
        return is(Cmd::Lyrics);
    }
    // «другая озвучка» — but «озвучка» alone, or «какая озвучка?», is for the agents.
    if (plain && has(v.dub) && has(v.dubVerbs) && only({&v.dub, &v.dubVerbs, &v.objects, &v.filler, &v.prep}))
        return is(Cmd::Dub);
    const bool sleepTimer = has(v.timer) && has(v.sleepNoun);
    if (plain && sleepTimer && has(v.timerOff) && only({&v.timer, &v.sleepNoun, &v.timerOff, &v.filler, &v.prep})) {
        in.dir = -1;
        return is(Cmd::Sleep);
    }
    // «выключи через 30 минут», «пауза через час», «таймер сна на 40 минут». A bare number is minutes here.
    if (a.found && a.ms > 0 && (sleepTimer || (has(v.after) && has(v.sleepVerbs)))
        && only({&v.timer, &v.sleepNoun, &v.sleepVerbs, &v.after, &v.sleepObjects, &v.objects, &v.pauseHelpers,
                 &v.filler, &v.prep})) {
        const qint64 ms = a.unit ? a.ms : a.ms / 1000 * 60000;
        in.ms = std::clamp<qint64>(ms, 60000, kMaxSleepMs);
        return is(Cmd::Sleep);
    }
    return {};
}

qint64 defaultSeekMs(int dir)
{
    return dir < 0 ? 15000 : 30000;
}

Label amountLabel(qint64 ms)
{
    const qint64 s = std::max<qint64>(1, (std::max<qint64>(0, ms) + 500) / 1000);
    if (s < 60) return {QString::number(s), QStringLiteral("сек")};
    if (s < 3600) {
        if (s % 60 == 0) return {QString::number(s / 60), QStringLiteral("мин")};
        return {QStringLiteral("%1:%2").arg(s / 60).arg(s % 60, 2, 10, QLatin1Char('0')), QStringLiteral("мин")};
    }
    if (s % 3600 == 0) return {QString::number(s / 3600), QStringLiteral("ч")};
    return {QStringLiteral("%1:%2").arg(s / 3600).arg(s % 3600 / 60, 2, 10, QLatin1Char('0')), QStringLiteral("ч")};
}

QString failCaption(const QString &done, bool music)
{
    if (done == QLatin1String("next")) return music ? QStringLiteral("Это последний трек") : QStringLiteral("Следующей серии нет");
    if (done == QLatin1String("prev")) return music ? QStringLiteral("Это первый трек") : QStringLiteral("Предыдущей серии нет");
    if (done == QLatin1String("skip")) return QStringLiteral("Пропускать нечего");
    return QStringLiteral("Не получилось");
}

} // namespace VoiceMedia
