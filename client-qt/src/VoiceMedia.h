#pragma once
// Трой's player commands — «пауза», «продолжи», «дальше», «перемотай на минуту назад», «пропусти
// заставку», «закрой фильм» — and «отмена» / «хватит» / «замолчи»: done on the TV itself with no agent
// and no voice, only an animation on his card (Haiku::mediaCommand → Main.qml voiceMedia → the player).
// The owner, 17.10.2026: «иногда не стоит отвечать, а просто делать». Until then «Трой, пауза» went to
// Claude for 3–5 s and came back as a spoken «Готово, «Отчаянные домохозяйки» на паузе».
//
// Pure text → intent. What an intent means on screen (is anything playing, is there a next episode)
// is the player's business. A phrase counts only if EVERY word in it is known: the command's own words,
// what it acts on («фильм», «серию», «музыку»), an amount («на две минуты») and filler («пожалуйста»,
// «ка», «давай»). Anything else — «поставь на паузу и включи свет», «перемотай туда, где он вошёл»,
// «продолжи Теда Лассо» — goes to the agents as before.
//
// Left out on purpose: «не тебе», «это было не тебе», «отбой» — Трой Ear reads those on their way to the
// local agent as «that wake was false» (tools/troy_ear, its training); the TV must not swallow them.
#include <QString>

namespace VoiceMedia {

enum class Cmd {
    None,
    Pause,     // «пауза», «поставь на паузу», «останови музыку»
    Resume,    // «продолжи», «играй», «сними с паузы», «смотрим дальше»
    Onward,    // a bare «дальше»: playing — the next track or episode; paused — play on
    Next,      // «следующая серия», «следующий трек», «переключи», «пропусти песню»
    Prev,      // «предыдущая серия», «верни прошлую песню»
    Seek,      // «перемотай на минуту вперёд», «назад», «отмотай на 10 секунд»
    Restart,   // «сначала», «заново», «перемотай в начало»
    Skip,      // «пропусти заставку» / «рекап» / «титры», a bare «пропусти»
    Sponsor,   // «промотай рекламу» in a YouTube video
    Close,     // «закрой фильм», «выключи музыку», «выйди из плеера»
    Halt,      // «стоп», «хватит», «остановись»: his own voice if he was talking, else a pause
    Dismiss,   // «отмена», «замолчи», «ничего», «не надо», «не отвечай»: the card goes, nothing else happens
    UndoSeek,
    Again,     // a bare «ещё» / «ещё раз»: the last step once more
    // The second batch (17.10.2026, «делай все»):
    Subs,      // «включи субтитры», «убери субтитры», «русские субтитры», a bare «субтитры» (toggle)
    Dub,       // «переключи озвучку», «другая озвучка», «смени перевод»: the next audio track
    Speed,     // «скорость полтора», «нормальная скорость», «ускорь», «медленнее», «ещё быстрее»
    Sleep,     // «выключи через 30 минут», «пауза через час», «таймер сна на полчаса», «отмени таймер сна»
    Remain,    // «сколько осталось», «долго ещё?», «сколько до конца серии» — shown, not said
    Song,      // «что за песня», «кто поёт», «как называется трек», «шазам» — music track or Shazam in video
    Save,      // «запомни эту песню», «добавь в моё», «лайкни» — into «Моё»
    Lyrics,    // «покажи текст песни», «слова песни», «караоке», «убери текст» — synced lyrics in MusicPlayer
    AutoSkip,  // «выключи автоперемотку», «не перематывай заставки в этом сериале», «включи автопропуск заставок»
};

struct Intent {
    Cmd cmd = Cmd::None;
    // Seek: +1 forward, −1 back, 0 not said (the last seek's way, else forward). Subs: +1 on, −1 off,
    // 0 toggle. Speed: +1 a step faster, −1 slower (when rate is 0). Sleep: −1 = switch the timer off.
    int dir = 0;
    qint64 ms = 0;          // Seek: how far when the phrase says it, 0 = defaultSeekMs(dir); Sleep: in how long
    double rate = 0;        // Speed: the rate asked for (0.5 … 2, one of the player's steps), 0 = a step
    // Skip: "intro", "recap", "credits" or "" (whatever can be skipped now); Subs: "ru", "en" or "".
    QString target;
};

// Haiku's normalize() is applied here again, so raw text works too.
Intent parse(const QString &text);
// "pause", "resume", "onward", "next", "prev", "seek", "restart", "skip", "sponsor", "close", "halt", "dismiss",
// "again", "subs", "dub", "speed", "sleep", "remain", "song", "save"; "" for None. These are the verbs
// Main.qml's voiceMedia() takes.
QString name(Cmd cmd);

// The player's speed steps (PlayerScreen.speedSteps): 0.5, 0.75, 1, 1.25, 1.5, 2. The nearest one.
double snapRate(double rate);
// «1,5×», «0,75×», «2×» — as the card writes a speed.
QString rateLabel(double rate);

// The jump when no amount was said: +30 s / −15 s, the podcast convention MusicPlayerScreen's
// spoken-word step already follows: forward is skipping a dull bit, back is «what did he just say?».
qint64 defaultSeekMs(int dir);

// The amount as the card writes it inside the circular arrow: a big value over a small unit —
// {"30", "сек"}, {"2", "мин"}, {"1:30", "мин"}, {"1", "ч"}.
struct Label { QString value, unit; };
Label amountLabel(qint64 ms);

// The line next to the glyph when a command could not be done. done: what the player was asked
// ("next", "prev", "skip"); music: the music player rather than the video one. "" = no line needed.
QString failCaption(const QString &done, bool music);

} // namespace VoiceMedia
