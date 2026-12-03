#pragma once
// Kids mode by voice (docs/27-kids-mode.md, stage 5): «Трой, включи детский режим», «Трой, выключи детский
// режим», «Трой, включи мультики» — and, in kids mode, «Трой, включи Блуи» from the kids list. Done on the TV
// itself (Haiku::kidsCommand → Main.qml voiceKids → KidsMode), never by an agent: leaving the mode is the one
// thing a child must not get by asking nicely, and Claude cannot tell who asks.
//
// Pure text → intent, and the rule for whose voice may leave the mode; what they mean on screen is
// Main.qml's. Like VoiceMedia, a phrase counts only if EVERY word in it is known: «расскажи про детский
// режим» or «включи детский режим через час» go to the agents as before. Play is the exception — its title
// is free text, and Main.qml takes it only when a title of the kids catalog answers it (titleScore).
// Stage 6: «Трой, включи песенки» — the song playlists a grown-up allowed; Play also finds those playlists and
// the allowed YouTube channels by name. Both only in kids mode (Haiku): outside it «включи музыку» is the
// agents' as it always was.
#include <QString>
#include <QStringList>

namespace VoiceKids {

enum class Cmd {
    None,
    On,        // «включи детский режим», «детский режим», «перейди в режим для детей»
    Off,       // «выключи детский режим», «выйди из детского режима», «включи взрослый режим»
    Cartoons,  // «включи мультики», «хочу мультик», «давай посмотрим мультфильмы»: kids mode and its Home
    Play,      // «включи блуи», «поставь мультик щенячий патруль»: a title — looked up in the kids list only
    Songs,     // «включи песенки», «хочу песенку», «включи музыку»: the kids' song playlists (kids mode only)
};

struct Intent {
    Cmd cmd = Cmd::None;
    QString query;   // Play: the title as said, normalized («щенячий патруль»)
};

// Haiku's normalize() is applied here again, so raw text works too.
Intent parse(const QString &text);
// "on", "off", "cartoons", "play", "songs"; "" for None. The verbs Main.qml's voiceKids() takes.
QString name(Cmd cmd);

// Whose voice may leave the mode. Ear (tools/troy_ear/CONTRACT.md §7) names the speaker of each command with
// a probability. Only a voice Ear is sure of (p ≥ kSure — the 0.9 at which Haiku's card says «Трой · Зритель»)
// whose Ear profile the grown-ups listed with the PIN (voiceAdults) counts. With Ear not deciding (no link,
// shadow, the HA STT path) nobody's does: the PIN is there for that.
constexpr double kSure = 0.9;
enum class Exit { Allowed, NoEar, Unknown, NotListed };
struct Voice { QString id, name; double p = 0; bool ear = false; };
Exit mayExit(const Voice &v, const QStringList &adultIds);
// "", "noear", "unknown", "notlisted" — as KidsMode::exitByVoice reports it.
QString exitCode(Exit e);
// What Трой says when he does not leave the mode (out loud: a child cannot read the card). name: the voice Ear
// recognised (NotListed).
QString refusal(Exit why, const QString &name);

// How well a title answers «включи <query>», 0 = not at all. Every word said must be a word of the title (a
// case ending may differ: «свинку пеппу» → «Свинка Пеппа»), each a different one:
//   3 — every word of the title was said;
//   2 — the words said are the title's beginning («история игрушек» → «История игрушек 2»);
//   1 — one word said, the title's longest (≥ 5 letters): «тоторо» → «Мой сосед Тоторо».
// So «свет» opens nothing called «Светлячок», and «включи свет» in kids mode still reaches the lamp.
int titleScore(const QString &query, const QString &title);

} // namespace VoiceKids
