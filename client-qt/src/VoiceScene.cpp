#include "VoiceScene.h"

#include <QRegularExpression>
#include <QSet>
#include <QStringList>
#include <algorithm>

namespace VoiceScene {

namespace {

// = Haiku.cpp's normalize(): lower case, «ё» → «е», anything but letters and digits → one space.
QString normalize(const QString &s)
{
    QString t = s.toLower();
    t.replace(QChar(0x0451), QChar(0x0435));
    static const QRegularExpression other(QStringLiteral("[^\\p{L}\\p{N}]+"));
    t.replace(other, QStringLiteral(" "));
    return t.simplified();
}

QRegularExpression re(const char *pattern)
{
    return QRegularExpression(QString::fromUtf8(pattern), QRegularExpression::UseUnicodePropertiesOption);
}

bool has(const QString &text, const QRegularExpression &r) { return r.match(text).hasMatch(); }

QString stripQuotes(const QString &s)
{
    QString t = s;
    static const QRegularExpression guillemets(QStringLiteral("«[^»]*»"));
    static const QRegularExpression dquotes(QStringLiteral("\"[^\"]*\""));
    t.replace(guillemets, QStringLiteral(" "));
    t.replace(dquotes, QStringLiteral(" "));
    return t;
}

// The agent says it DID something: «Готово, …», or a verb of a thing done or being done right now.
// Not an offer («могу включить музыку») and not a state («свет горит в офисе»).
bool done(const QString &a)
{
    static const QRegularExpression r = re(
        "^(готово|сделано|хорошо|есть|принято|окей|ок)( |$)"
        "|(^| )(включ|выключ)(ил|ила|или|ен|ена|ено|ены|аю)( |$)"
        "|(^| )(постав)(ил|ила|лен|лена|лено|лю)( |$)|(^| )(установ)(ил|ила|лен|лена|лено)( |$)"
        "|(^| )запуст(ил|ила|или)( |$)|(^| )запущен\\w*|(^| )переключ(ил|ила|ен|ена|ено)( |$)"
        "|(^| )перев(ел|ела|еден|едена|едено)( |$)|(^| )отправ(ил|ила|лен|лена)( |$)"
        "|(^| )(поехал|поехала|едет|начал|начала|начинаю|приступил|приступила)( |$)"
        "|(^| )(убав|прибав|сниз|повыс)(ил|ила)( |$)|(^| )(играет|играют|идут|идет|заиграла|заиграл)( |$)"
        "|(^| )(погасил|погасила|погас|погасло|погасли|зажгла|зажег|зажгли)( |$)"
        "|(^| )на паузе( |$)|(^| )продолжа(ю|ет|ем)( |$)|(^| )продолжено( |$)"
        "|(^| )возобнов(ил|ила|или|лен|лена|лено|ляю)( |$)");
    return has(a, r);
}

// Rooms as Claude names them; «зал» and «гостиная» are one room.
int rooms(const QString &a)
{
    static const char *const stems[] = {"(зал|гостин)", "кухн", "спальн", "(офис|кабинет)", "коридор", "прихож",
                                        "ванн", "кладов", "балкон", "детск"};
    int n = 0;
    for (const char *s : stems)
        if (has(a, re((QStringLiteral("(^| )") + QString::fromUtf8(s)).toUtf8().constData()))) ++n;
    return n;
}

} // namespace

bool plainConfirmation(const QString &answer)
{
    const QString s = answer.trimmed();
    if (s.isEmpty() || s.size() > 140 || s.contains(QLatin1Char('?')) || s.contains(QChar(0xFF1F))) return false;
    static const QRegularExpression fail = re(
        "^нет( |$)|(^| )не (получил\\w*|удал\\w*|смог\\w*|могу|вышл\\w*|включ\\w*|отвеча\\w*|игра\\w*|нашл\\w*|наш[её]л\\w*"
        "|понял\\w*|вижу|знаю|доступ\\w*|работа\\w*|подтверд\\w*)|недоступ|ошибк|к сожалению|увы|невозможн|нельзя"
        "|нет связи|не удалось|не получится");
    return !has(normalize(s), fail);
}

QString line(const QString &answer)
{
    QString s = answer.trimmed();
    static const QRegularExpression lead(QStringLiteral("^(готово|хорошо|сделано|окей|ок|есть|принято)[,.!:]?\\s+"),
                                         QRegularExpression::CaseInsensitiveOption | QRegularExpression::UseUnicodePropertiesOption);
    s.remove(lead);
    if (s.endsWith(QLatin1Char('.')) && !s.endsWith(QStringLiteral("..."))) s.chop(1);
    for (int i = 0; i < s.size(); ++i) {          // the first letter, also after an opening «
        if (s[i].isLetter()) { s[i] = s[i].toUpper(); break; }
        if (s[i] != QChar(0x00AB) && s[i] != QLatin1Char('"')) break;
    }
    return s;
}

bool thanks(const QString &command)
{
    static const QSet<QString> keys = [] {
        QSet<QString> k;
        for (const QString &w : QString::fromUtf8("спасибо спасибочки спс благодарю молодец молодчина умница умничка "
                                                  "красавчик красава люблю обожаю лучший лучшая")
                                     .split(QLatin1Char(' '), Qt::SkipEmptyParts))
            k.insert(w);
        return k;
    }();
    static const QSet<QString> extra = [] {
        QSet<QString> k;
        for (const QString &w : QString::fromUtf8("большое огромное тебе тебя ты вам очень ну вот так же и а мой моя "
                                                  "дорогой родной друг самый самая")
                                     .split(QLatin1Char(' '), Qt::SkipEmptyParts))
            k.insert(w);
        return k;
    }();
    const QStringList w = normalize(command).split(QLatin1Char(' '), Qt::SkipEmptyParts);
    if (w.isEmpty() || w.size() > 6) return false;
    bool key = false;
    for (const QString &t : w) {
        if (keys.contains(t)) key = true;
        else if (!extra.contains(t)) return false;
    }
    return key;
}

namespace {

QSet<QString> wordSet(const char *list)
{
    QSet<QString> k;
    for (const QString &w : QString::fromUtf8(list).split(QLatin1Char(' '), Qt::SkipEmptyParts)) k.insert(w);
    return k;
}

// Every word of the command is one of `allowed`, and at least one is one of `keys`.
bool onlyWith(const QString &command, const QSet<QString> &keys, const QSet<QString> &allowed, int maxWords = 6)
{
    const QStringList w = normalize(command).split(QLatin1Char(' '), Qt::SkipEmptyParts);
    if (w.isEmpty() || w.size() > maxWords) return false;
    bool key = false;
    for (const QString &t : w) {
        if (keys.contains(t)) key = true;
        else if (!allowed.contains(t)) return false;
    }
    return key;
}

} // namespace

bool timeAsked(const QString &command)
{
    // «который час», «сколько времени», «сколько сейчас время», «скажи время». Not «сколько времени
    // осталось» (the player's) nor «сколько времени займёт уборка» (the agents').
    const QString c = normalize(command);
    static const QRegularExpression ask = re("^((а |ну |скажи |подскажи )?(который (сейчас )?час|сколько (сейчас )?(времени|время))"
                                             "( сейчас)?( пожалуйста)?|(скажи |подскажи )?время( пожалуйста)?)$");
    return has(c, ask);
}

bool hello(const QString &command)
{
    static const QSet<QString> keys = wordSet("привет приветик приветствую здравствуй здравствуйте хай салют ау алло "
                                              "тут здесь слышишь слушаешь");
    static const QSet<QString> rest = wordSet("ты вы меня мне эй ну а еще добрый доброго день вечер");
    // «добрый вечер» / «добрый день» are greetings too (не «доброе утро»: that one is the morning scene).
    const QString c = normalize(command);
    if (c == QStringLiteral("добрый вечер") || c == QStringLiteral("добрый день")) return true;
    return onlyWith(command, keys, rest, 4);
}

bool prelude(const QString &command)
{
    // Every word from these two lists, at least one from the first: «а подскажи пожалуйста такой вопрос» is,
    // «подскажи как заморозить баклажан» is not. «расскажи» stays Claude's: «расскажи» after his answer is «more».
    static const QSet<QString> keys = wordSet("вопрос вопросик слушай послушай смотри подскажи скажи спросить");
    static const QSet<QString> rest = wordSet("а ну вот у меня мне есть такой такое один можно хочу задать давай "
                                              "пожалуйста ка ты тебе к");
    return onlyWith(command, keys, rest, 6);
}

bool freshStart(const QString &command)
{
    static const QRegularExpression fresh = re("^((давай |начни |начнем |начинаем )?(новый|другой) разговор"
                                               "|забудь (все|это|разговор|наш разговор|о чем (мы )?говорили|контекст)"
                                               "|(давай )?(начнем|начни|начинаем) (сначала|заново|с начала|с чистого листа)"
                                               "|давай (сначала|заново|с чистого листа))( пожалуйста)?$");
    return has(normalize(command), fresh);
}

Scene answerPicture(const QString &command, const QString &answer)
{
    Scene s;
    const QString aFull = normalize(answer), c = normalize(command);
    // Confirmations of saving notes, tasks, clarifications or memory must always be spoken —
    // never turned into a silent home/player glyph by quoted commands or words inside the note.
    static const QRegularExpression metaCmd = re(
        "^(?:(?:а|ну|давай|пожалуйста|я бы хотел|хочу|можно|можешь) )*"
        "(?:запиш\\w*|помет\\w*|отмет\\w*|допиш\\w*|уточн\\w*|запомн\\w*|напомн\\w*"
        "|добав\\w* (?:в |уточнен\\w*|заметк\\w*|пункт\\w*|задач\\w*)"
        "|созда\\w* задан\\w*|задач\\w* для|задан\\w* для)");
    static const QRegularExpression metaAns = re(
        "^(?:(?:готово|хорошо|сделано|окей|ок|есть|принято) )*"
        "(?:записал\\w*|пометил\\w*|отметил\\w*|дописал\\w*|запомнил\\w*|уточнил\\w*"
        "|сохранил\\w* в (?:спис\\w*|памят\\w*|заметк\\w*))"
        "|^(?:(?:готово|хорошо|сделано|окей|ок|есть|принято) )*"
        "(?:добавил\\w*|сохранил\\w*|обновил\\w*|внес\\w*|создал\\w*) "
        "(?:в |уточнен\\w*|задач\\w*|задан\\w*|пункт\\w*|заметк\\w*|факт\\w*|запис\\w*|напоминан\\w*)"
        "|(^| )(?:в памят\\w*)( |$)");
    if (has(c, metaCmd) || has(aFull, metaAns)) return Scene{};

    const QString a = normalize(stripQuotes(answer));
    const QString text = answer.trimmed();
    if (text.isEmpty() || text.size() > 160) return s;

    // Claude did not catch it: «Не расслышал. Что сделать?», «Не расслышал, повторите, пожалуйста…». A
    // longer «Не понял, …» is a question about the matter and is spoken.
    static const QRegularExpression huh = re("^((извини\\w* )?не (расслышал|разобрал)\\w*|повтори\\w*)");
    static const QRegularExpression huhShort = re("^(извини\\w* )?не понял\\w*");
    if (has(a, huh) || (text.size() <= 60 && has(a, huhShort))) {
        s.kind = QStringLiteral("huh");
        s.line = text;
        return s;
    }
    // Only plain answers from here: no failure, no question back.
    if (!plainConfirmation(text)) return s;

    // «Где пылесос?» → «Пылесос на базе в спальне», «Робот сейчас убирает кухню».
    static const QRegularExpression whereVac = re("(^| )где (сейчас )?(мой )?(пылесос|робот)");
    if (has(c, whereVac) && has(a, re("пылесос|робот|(^| )он( |$)|на базе|на станции|убира|заряжа"))) {
        static const struct { const char *stem; const char *room; } rooms[] = {
            {"спальн", "спальня"}, {"кладов", "кладовая"}, {"(офис|кабинет)", "офис"}, {"коридор", "коридор"},
            {"(зал|гостин)", "зал"}, {"кухн", "кухня"}, {"прихож", "прихожая"}};
        QStringList found;
        for (const auto &r : rooms)
            if (has(a, re((QStringLiteral("(^| )") + QString::fromUtf8(r.stem)).toUtf8().constData())))
                found << QString::fromUtf8(r.room);
        // On the base and no room named: the base is in the bedroom (docs/claude/vacuum.md).
        if (found.isEmpty() && has(a, re("на базе|на станции|на зарядк|заряжает|в доке"))) found << QStringLiteral("спальня");
        if (found.size() != 1) return Scene{};
        s.kind = QStringLiteral("vacWhere");
        s.room = found.first();
        s.line = line(text);
        return s;
    }

    // «Сколько градусов в спальне?» → «В спальне 22,5 градуса». One number only: «в спальне 22, в зале
    // 23» is a list to hear. Restricted to indoor/household places so external city/country weather
    // questions are spoken aloud.
    static const QRegularExpression askTemp = re("(сколько|какая) (сейчас )?(градус|температур)|(^| )(тепло|холодно|жарко) ли|температура в");
    static const QRegularExpression outside = re("на улиц|за окн|снаружи|погод");
    static const QRegularExpression homeTemp = re(
        "(^| )(в спальн|в зал|в гостин|в кухн|на кухн|в офис|в кабинет|в коридор|в прихож|в ванн|в кладов|в детск"
        "|на балкон|в балкон|в лоджи|на лоджи|в комнат|в доме|дома|в квартир|в холодильн|в морозилк|в духовк|в бойлер"
        "|кондиц|бризер|тут|здесь)");
    if (has(c, askTemp) && !has(c, outside) && (has(c, homeTemp) || has(a, homeTemp))) {
        // On the raw text: «22,5 градуса», «22.45°C», «22 °», «минус 18 градусов», «-18 °C» (the Ear session's
        // port, 17.10.2026: the minus and the second decimal were lost). A sign right after a digit is a
        // range («21-22 градуса»), not a minus.
        static const QRegularExpression deg(QStringLiteral(
            "(?:(?<!\\p{L})(минус)\\s+|(?<!\\d)([-−–])\\s*)?(?<![\\d,.])(\\d{1,2})(?:[,.](\\d{1,2}))?\\s*(?:°|градус)"),
            QRegularExpression::CaseInsensitiveOption | QRegularExpression::UseUnicodePropertiesOption);
        QRegularExpressionMatchIterator it = deg.globalMatch(text);
        int n = 0;
        while (it.hasNext()) {
            const QRegularExpressionMatch m = it.next();
            if (++n > 1) break;
            const bool minus = !m.captured(1).isEmpty() || !m.captured(2).isEmpty();
            const QString frac = m.captured(4);
            double v = m.captured(3).toInt() + (frac.isEmpty() ? 0.0 : frac.toInt() / (frac.size() == 1 ? 10.0 : 100.0));
            if (minus) v = -v;
            s.temp = qRound(v);
            s.variant = (minus ? QStringLiteral("−") : QString()) + m.captured(3)
                        + (frac.isEmpty() ? QString() : QStringLiteral(",") + frac);
        }
        if (n != 1) return Scene{};
        s.kind = QStringLiteral("thermo");
        s.line = line(text);
        return s;
    }
    return s;
}

Scene fromAnswer(const QString &command, const QString &answer)
{
    Scene s;
    if (!plainConfirmation(answer)) return s;
    const QString aFull = normalize(answer), c = normalize(command);
    // Confirmations of saving notes, tasks, clarifications or memory must always be spoken —
    // never turned into a silent home/player glyph by quoted commands or words inside the note.
    static const QRegularExpression metaCmd = re(
        "^(?:(?:а|ну|давай|пожалуйста|я бы хотел|хочу|можно|можешь) )*"
        "(?:запиш\\w*|помет\\w*|отмет\\w*|допиш\\w*|уточн\\w*|запомн\\w*|напомн\\w*"
        "|добав\\w* (?:в |уточнен\\w*|заметк\\w*|пункт\\w*|задач\\w*)"
        "|созда\\w* задан\\w*|задач\\w* для|задан\\w* для)");
    static const QRegularExpression metaAns = re(
        "^(?:(?:готово|хорошо|сделано|окей|ок|есть|принято) )*"
        "(?:записал\\w*|пометил\\w*|отметил\\w*|дописал\\w*|запомнил\\w*|уточнил\\w*"
        "|сохранил\\w* в (?:спис\\w*|памят\\w*|заметк\\w*))"
        "|^(?:(?:готово|хорошо|сделано|окей|ок|есть|принято) )*"
        "(?:добавил\\w*|сохранил\\w*|обновил\\w*|внес\\w*|создал\\w*) "
        "(?:в |уточнен\\w*|задач\\w*|задан\\w*|пункт\\w*|заметк\\w*|факт\\w*|запис\\w*|напоминан\\w*)"
        "|(^| )(?:в памят\\w*)( |$)");
    if (has(c, metaCmd) || has(aFull, metaAns)) return Scene{};

    const QString a = normalize(stripQuotes(answer));
    const QString both = c + QLatin1String(" | ") + a;
    s.line = line(answer);
    auto is = [&s](const char *kind, const char *variant = "") {
        s.kind = QString::fromUtf8(kind);
        s.variant = QString::fromUtf8(variant);
        return s;
    };

    // Greetings: no action needed — «Спокойной ночи!» is the whole answer.
    static const QRegularExpression night = re("спокойной ночи|доброй ночи|(иду|пора|пошел|пошла|ложусь) спать|я спать");
    if (has(c, night)) return is("night");
    static const QRegularExpression morning = re("доброе утро|с добрым утром|доброго утра");
    if (has(c, morning)) return is("morning");

    // A question gets its answer spoken even when it reads like a report: «где сейчас горит свет» →
    // «… а на кухне включена подсветка» is information, not a light switched.
    static const QRegularExpression question = re(
        "^(где|какой|какая|какое|какие|каков|сколько|что|чем|кто|когда|почему|зачем|как|расскажи|скажи|проверь|узнай)( |$)"
        "|(^| )ли( |$)");
    if (has(c, question)) return Scene{};
    if (!done(a)) return Scene{};
    const bool hasTitle = answer.contains(QChar(0x00AB));   // «…»

    // The player, when the TV did not report it itself (Haiku::uiDone): Claude's «… на паузе».
    static const QRegularExpression paused = re("(^| )на паузе( |$)|(^| )постав(ил|ила|или|лен|лена|лено|лю) на паузу");
    if (has(a, paused)) return is("pause");
    static const QRegularExpression resumed = re(
        "снова (идут|идет|играет)|(^| )продолжа(ю|ет|ем)( |$)|(^| )продолжено( |$)"
        "|(^| )возобнов(ил|ила|или|лен|лена|лено|ляю)( |$)|(^| )сня(л|ла|ли|т|та|то) с паузы");
    if (has(a, resumed)) return is("play");

    static const QRegularExpression musicWords = re("музык|песн|трек|подборк|плейлист|альбом|исполнител|радио");
    static const QRegularExpression playing = re("(^| )(играет|играют|заиграла|заиграл)( |$)");
    if ((has(c, musicWords) || has(a, playing)) && has(a, musicWords)) return is("music");

    static const QRegularExpression film = re("(^| )(запущен\\w*|включил\\w*|включаю|включен\\w*|идут|идет|запустил\\w*)( |$)");
    static const QRegularExpression screen = re("телевизор|сезон|сери[яиюей]|фильм|сериал|umediaplus|просмотр");
    if (hasTitle && has(a, film) && has(a, screen)) return is("film");

    static const QRegularExpression vacuum = re("пылесос|уборк|убира|(^| )робот");
    static const QRegularExpression cleanCmd = re("(^| )(убер|убир|уборк|пылесос|пропылесос)");
    if (has(a, vacuum) || (has(c, cleanCmd) && has(a, re("убер|убир|уборк")))) {
        static const QRegularExpression dock = re("на базу|на станцию|(^| )домой|возвращ|вернул|останов|прекратил|закончил|(^| )док");
        return is("vacuum", has(both, dock) ? "dock" : "go");
    }

    static const QRegularExpression leave = re("(^| )ухожу|я ушел|я ушла|(^| )уходим|до вечера");
    if (has(c, leave)) return is("leave");
    static const QRegularExpression guests = re("(^| )гост");
    if (has(c, guests) || has(a, re("режим гостей|гостев"))) return is("guests");

    static const QRegularExpression off = re("выключ|отключ|останов|летн\\w* режим|(^| )выкл( |$)");
    static const QRegularExpression air = re("провет|бризер|приток|вентиляц");
    if (has(a, air) || has(c, air)) return is("air", has(a, off) ? "off" : "on");

    static const QRegularExpression climateA = re("кондиционер|отоплен|обогрев|температур|градус|охлажд|климат");
    static const QRegularExpression climateC = re("кондиц|кондей|отоплен|обогрев|температур|градус|теплее|холоднее|прохладн|(^| )жарко|(^| )холодно");
    if (has(a, climateA) || has(c, climateC)) {
        static const QRegularExpression degrees = re("(^| )(\\d{1,2})( \\d+)? градус");
        if (const QRegularExpressionMatch m = degrees.match(a); m.hasMatch()) s.temp = m.captured(2).toInt();
        else if (const QRegularExpressionMatch m2 = degrees.match(c); m2.hasMatch()) s.temp = m2.captured(2).toInt();
        static const QRegularExpression heat = re("обогрев|тепл|нагрев|отоплен\\w* (в )?зимн|зимн\\w* режим");
        static const QRegularExpression cool = re("охлажд|холод|прохлад");
        const char *variant = has(a, off) ? "off" : has(both, heat) ? "heat" : has(both, cool) ? "cool" : "on";
        return is("climate", variant);
    }

    static const QRegularExpression light = re("(^| )свет(а|ом|у)?( |$)|ламп|подсветк|люстр|освещени");
    if (has(a, light)) {
        static const QRegularExpression everywhere = re("весь свет|везде|во всех|все освещение|все комнаты|всю квартиру");
        s.count = has(a, everywhere) ? 4 : std::clamp(rooms(a), 1, 4);
        return is("lights", has(a, re("выключ|погас")) ? "off" : "on");
    }
    return Scene{};
}

} // namespace VoiceScene
