#pragma once
// What Трой shows INSTEAD of speaking when an agent simply did what it was asked: a little scene on his
// card — the robot vacuum driving off, bulbs going out, a snowflake, a clapperboard — with the agent's
// own words as a line beside it, and no voice. The owner, 17.10.2026: «навали ещё прикольных анимаций в
// зависимости от сценария (как пример — уборка)». Player commands are VoiceMedia's (done on the TV
// itself); this is for what Home Assistant and Claude do.
//
// Only a PLAIN confirmation becomes a scene: short, no question in it, no failure. «Уборку в какой
// комнате начать?», «Пылесос не смог убрать прихожую…», the house report, an answer about the weather —
// all spoken as before. The scene is read off the answer (Claude's «Готово, пылесос поехал убирать
// кухню»), the command helping where the answer is not enough («включи музыку» → «Готово, играет …»).
//
// Pure text in, a scene out; Haiku turns it into the card (kind "glyph", UmpGlyph.java).
#include <QString>

namespace VoiceScene {

struct Scene {
    // "" (none), "vacuum", "lights", "climate", "air", "leave", "guests", "music", "film", "night",
    // "morning"; "pause" / "play" — Claude worked the player and the TV did not report it (Haiku::uiDone).
    // ("heart" is thanks()'s, shown without asking an agent.) From answerPicture(): "vacWhere", "thermo",
    // "huh".
    QString kind;
    // vacuum: "go" | "dock"; lights: "on" | "off"; climate: "on" | "off" | "cool" | "heat"; air: "on" | "off";
    // thermo: the temperature as said («22,5»)
    QString variant;
    int count = 0;          // lights: how many rooms (1..4); 1 is drawn as the big bulb
    int temp = -1000;       // climate: the temperature set, when the answer names it; thermo: the one asked
    QString room;           // vacWhere: «спальня», «кладовая», «офис», «коридор», «зал», «кухня», «прихожая»
    QString line;           // the answer without «Готово, », for the card; "" for none
};

// «спасибо», «молодец», «люблю тебя» — a heart on the card, with no agent and no voice at all.
bool thanks(const QString &command);

// «который час», «сколько времени» — a clock on the card, no agent, no voice.
bool timeAsked(const QString &command);

// «привет», «ау», «ты тут?», «ты меня слышишь» — the spark waves and listens: no «Да, слушаю».
bool hello(const QString &command);

// «подскажи такой вопрос», «у меня вопрос», «слушай» — only the run-up to a question: the same as the name
// alone, the card listens for the question itself. Claude could only say «Слушаю.» to it, 2–3 s later (the
// owner, 03.11.2026: «ты просто жёстко тупил»).
bool prelude(const QString &command);

// «новый разговор», «забудь всё», «начнём сначала» — Claude's conversation starts afresh. Nothing else ends
// it but 30 minutes of silence: since APK 93 Back only hushes him.
bool freshStart(const QString &command);

// The second batch: an answer to a QUESTION shown as a picture instead of spoken («Справки картинкой,
// а не голосом»): «где пылесос» → the flat's plan with its room ("vacWhere"); «сколько градусов в
// спальне» → a thermometer ("thermo"); and Claude's «Не расслышал…» → the spark tilting its head under
// a «?» ("huh"), the window left open for the repeat. kind "" — spoken as before.
Scene answerPicture(const QString &command, const QString &answer);

// The scene for an agent's answer to `command`, or kind "" — then the answer is spoken as before.
Scene fromAnswer(const QString &command, const QString &answer);

// Short, no «?», no failure («не получилось», «недоступна», «к сожалению»…): a confirmation, nothing to
// listen to. Also what keeps Claude's «Готово, … на паузе» silent after the TV already paused.
bool plainConfirmation(const QString &answer);

// «Готово, пылесос поехал убирать кухню.» → «Пылесос поехал убирать кухню».
QString line(const QString &answer);

} // namespace VoiceScene
