#pragma once
// Kids mode's screen time (docs/27-kids-mode.md, stage 4): how long the kids profile watched today, the
// day's limit and the bedtime window. The gateway keeps the count, so restarting the TV or clearing the
// app resets nothing; the TV sends a tick every ~30 s while a film plays in kids mode.
//
// The owner's choice for one pre-school child (28.10.2026): 60 min on weekdays, 90 at the weekend
// (WHO: under-fives no more than an hour a day), bedtime 20:00–07:30. A grown-up can add minutes for
// today («+15 минут»): from the TV with the PIN, from Home Assistant or the phone without it.
//
// The kids settings screen (mockup 7, 2026-10-29) adds the row of episodes: after `inRow` episodes in a row the TV
// takes a break of `breakMin` minutes. The TV keeps that count itself (KidsMode); the gateway only holds the numbers.
//
// «Сам включается» (the plan's way in by schedule, 2026-10-29): `auto` — on which days kids mode turns itself on, in the
// window `autoFrom`–`autoTo`, when the TV is turned on (or the window opens while nobody uses it). The TV decides
// (KidsMode, on its own clock, PC off included); the gateway only holds the choice.
//
// «Что смотрели» (the grown-ups' report, 2026-10-29): a tick may name what plays — {id, name, poster, s, e}, as the TV
// shows it. The day keeps, per title, the seconds, that name and picture and the episodes; a finished day moves to the
// profile's `past` (the last 13), so GET /api/kids/report shows up to two weeks, day by day.
#include "AtomicFile.h"

#include <nlohmann/json.hpp>

#include <algorithm>
#include <cstdio>
#include <ctime>
#include <fstream>
#include <iostream>
#include <map>
#include <mutex>
#include <string>

namespace umpgw {

struct KidsLimits {
    int weekdayMin = 60;
    int weekendMin = 90;
    int bedFromMin = 20 * 60;        // minute of the day bedtime starts…
    int bedToMin = 7 * 60 + 30;      // …and ends; from > to = across midnight; from == to = no bedtime
    int inRow = 3;                   // episodes in a row before a break; 0 = no limit
    int breakMin = 10;               // the break's length
    int autoDays = 0;                // kids mode turns itself on: 0 never · 1 weekdays · 2 every day · 3 weekends…
    int autoFromMin = 15 * 60;       // …from this minute of the day…
    int autoToMin = 19 * 60;         // …to this one; from >= to = no window

    // From a profile's "limits" object; anything missing or malformed keeps the default.
    static KidsLimits fromJson(const nlohmann::json &j) {
        KidsLimits l;
        if (!j.is_object()) return l;
        auto num = [&](const char *k, int &out, int lo, int hi) {
            if (j.contains(k) && j[k].is_number_integer()) out = std::clamp(j[k].get<int>(), lo, hi);
        };
        auto hhmm = [&](const char *k, int &out) {   // "20:00"
            if (!j.contains(k) || !j[k].is_string()) return;
            const std::string s = j[k].get<std::string>();
            int h = -1, m = -1;
            if (std::sscanf(s.c_str(), "%d:%d", &h, &m) == 2 && h >= 0 && h < 24 && m >= 0 && m < 60) out = h * 60 + m;
        };
        num("weekdayMin", l.weekdayMin, 0, 24 * 60);
        num("weekendMin", l.weekendMin, 0, 24 * 60);
        hhmm("bedFrom", l.bedFromMin);
        hhmm("bedTo", l.bedToMin);
        num("inRow", l.inRow, 0, 20);
        num("breakMin", l.breakMin, 1, 120);
        if (j.contains("auto") && j["auto"].is_string())
            if (const int d = autoOf(j["auto"].get<std::string>()); d >= 0) l.autoDays = d;
        hhmm("autoFrom", l.autoFromMin);
        hhmm("autoTo", l.autoToMin);
        return l;
    }
    // The profile's "limits" as kept: every field, in range.
    nlohmann::json toJson() const {
        return nlohmann::json{{"weekdayMin", weekdayMin}, {"weekendMin", weekendMin}, {"bedFrom", hhmm(bedFromMin)},
                              {"bedTo", hhmm(bedToMin)}, {"inRow", inRow}, {"breakMin", breakMin},
                              {"auto", autoName(autoDays)}, {"autoFrom", hhmm(autoFromMin)}, {"autoTo", hhmm(autoToMin)}};
    }
    // "off" · "weekdays" · "daily" · "weekends" ⇄ 0..3; autoOf gives -1 for anything else.
    static const char *autoName(int d) {
        static const char *const names[] = {"off", "weekdays", "daily", "weekends"};
        return names[std::clamp(d, 0, 3)];
    }
    static int autoOf(const std::string &s) {
        for (int d = 0; d < 4; ++d)
            if (s == autoName(d)) return d;
        return -1;
    }
    // A change on top of what a profile keeps: the fields `change` names replace those of `kept`, the rest stay.
    static nlohmann::json merged(const nlohmann::json &kept, const nlohmann::json &change) {
        nlohmann::json m = kept.is_object() ? kept : nlohmann::json::object();
        if (change.is_object())
            for (const auto &[k, v] : change.items()) m[k] = v;
        return fromJson(m).toJson();
    }
    static std::string hhmm(int min) {
        char b[8];
        std::snprintf(b, sizeof b, "%02d:%02d", min / 60, min % 60);
        return b;
    }
    // The day's minutes by its weekday (0 = Sunday).
    int minutesOn(int weekday) const { return weekday == 0 || weekday == 6 ? weekendMin : weekdayMin; }
};

// The gateway's local "now" for the counter: the date (the day's key), the weekday (0 = Sunday) and the
// minute of the day. `clock` overrides it for tests — "YYYY-MM-DD HH:MM" (UMP_KIDS_CLOCK).
struct KidsNow { std::string date; int weekday = 0; int minuteOfDay = 0; };
inline KidsNow kidsNow(const std::string &clock = std::string()) {
    std::tm tm{};
    int y = 0, mo = 0, d = 0, h = 0, mi = 0;
    if (!clock.empty() && std::sscanf(clock.c_str(), "%d-%d-%d %d:%d", &y, &mo, &d, &h, &mi) == 5) {
        tm.tm_year = y - 1900; tm.tm_mon = mo - 1; tm.tm_mday = d; tm.tm_hour = h; tm.tm_min = mi; tm.tm_isdst = -1;
        std::mktime(&tm);   // fills tm_wday
    } else {
        const std::time_t t = std::time(nullptr);
        static std::mutex m;   // std::localtime shares one buffer
        std::lock_guard<std::mutex> lk(m);
        tm = *std::localtime(&t);
    }
    char b[16];
    std::snprintf(b, sizeof b, "%04d-%02d-%02d", tm.tm_year + 1900, tm.tm_mon + 1, tm.tm_mday);
    return KidsNow{b, tm.tm_wday, tm.tm_hour * 60 + tm.tm_min};
}

inline bool kidsInBedtime(const KidsLimits &l, int minuteOfDay) {
    if (l.bedFromMin == l.bedToMin) return false;
    if (l.bedFromMin < l.bedToMin) return minuteOfDay >= l.bedFromMin && minuteOfDay < l.bedToMin;
    return minuteOfDay >= l.bedFromMin || minuteOfDay < l.bedToMin;   // across midnight
}

// The day's status. weekday: 0 = Sunday … 6 = Saturday. state, most urgent first:
// "bed" (bedtime) · "over" (nothing left) · "warn" (5 minutes or less) · "ok".
inline nlohmann::json kidsTimeStatus(const KidsLimits &l, long long watchedSec, int bonusMin, int weekday,
                                     int minuteOfDay, const std::string &date) {
    const bool weekend = weekday == 0 || weekday == 6;
    const long long limitSec = static_cast<long long>((weekend ? l.weekendMin : l.weekdayMin) + std::max(0, bonusMin)) * 60;
    const long long leftSec = std::max(0LL, limitSec - watchedSec);
    const bool bed = kidsInBedtime(l, minuteOfDay);
    const char *state = bed ? "bed" : leftSec <= 0 ? "over" : leftSec <= 300 ? "warn" : "ok";
    return nlohmann::json{{"date", date}, {"watchedSec", watchedSec}, {"limitSec", limitSec}, {"leftSec", leftSec},
                          {"bonusMin", bonusMin}, {"weekend", weekend}, {"bedtime", bed},
                          {"bedFrom", KidsLimits::hhmm(l.bedFromMin)}, {"bedTo", KidsLimits::hhmm(l.bedToMin)},
                          {"weekdayMin", l.weekdayMin}, {"weekendMin", l.weekendMin}, {"inRow", l.inRow},
                          {"breakMin", l.breakMin}, {"auto", KidsLimits::autoName(l.autoDays)},
                          {"autoFrom", KidsLimits::hhmm(l.autoFromMin)}, {"autoTo", KidsLimits::hhmm(l.autoToMin)},
                          {"state", state}};
}

// What a tick says plays, for «Что смотрели»: the TV's own id, name and picture of the title, and the episode. Strings of
// sane length only; the picture only as a URL (http, https or the gateway's own /api/…).
struct KidsWatch {
    std::string id, name, poster;
    int s = 0, e = 0;

    static KidsWatch fromJson(const nlohmann::json &b) {
        KidsWatch w;
        if (!b.is_object()) return w;
        auto str = [&](const char *k, size_t max) {
            return b.contains(k) && b[k].is_string() ? cut(b[k].get<std::string>(), max) : std::string();
        };
        auto num = [&](const char *k) {
            return b.contains(k) && b[k].is_number_integer() ? std::clamp(b[k].get<int>(), 0, 9999) : 0;
        };
        w.id = str("id", 160);
        w.name = str("name", 200);
        w.poster = str("poster", 600);
        if (w.poster.rfind("http://", 0) != 0 && w.poster.rfind("https://", 0) != 0 && w.poster.rfind("/api/", 0) != 0)
            w.poster.clear();
        w.s = num("s");
        w.e = num("e");
        return w;
    }
    // "video" (a YouTube video) · "songs" (a song playlist) · "series" (an episode) · "film".
    std::string kind() const {
        if (id.rfind("ytv_", 0) == 0) return "video";
        if (id.rfind("ytm_", 0) == 0) return "songs";
        return s > 0 ? "series" : "film";
    }
    // At most `max` bytes, never half a UTF-8 character.
    static std::string cut(const std::string &s, size_t max) {
        if (s.size() <= max) return s;
        size_t n = max;
        while (n > 0 && (static_cast<unsigned char>(s[n]) & 0xC0) == 0x80) --n;
        return s.substr(0, n);
    }
};

// The date `back` days before `date` ("YYYY-MM-DD") and its weekday (0 = Sunday); empty for a malformed date.
inline std::string kidsDateBack(const std::string &date, int back, int *weekday = nullptr) {
    int y = 0, m = 0, d = 0;
    if (std::sscanf(date.c_str(), "%d-%d-%d", &y, &m, &d) != 3) return std::string();
    std::tm tm{};
    tm.tm_year = y - 1900; tm.tm_mon = m - 1; tm.tm_mday = d - back; tm.tm_hour = 12; tm.tm_isdst = -1;
    std::mktime(&tm);   // normalises the day and fills tm_wday
    if (weekday) *weekday = tm.tm_wday;
    char b[16];
    std::snprintf(b, sizeof b, "%04d-%02d-%02d", tm.tm_year + 1900, tm.tm_mon + 1, tm.tm_mday);
    return b;
}

// Per kids profile, per day: {profileId: {date, watchedSec, bonusMin, lastTickMs, limitMin, titles, past}} in
// kids_time.json. A new day starts from zero (the date is the gateway's local date); the day that ended goes to `past`.
// titles: {id: {sec, kind, name, poster, eps: [[s, e]…]}}; limitMin: the day's limit as it was (without the bonus).
class KidsTimeStore {
public:
    static constexpr size_t kMaxTitles = 40;   // a day's titles by name (the time counts anyway)
    static constexpr size_t kMaxEps = 60;      // a title's episodes in a day
    static constexpr size_t kPastDays = 13;    // with today: two weeks

    explicit KidsTimeStore(std::string path) : path_(std::move(path)) {
        std::ifstream f(path_, std::ios::binary);
        if (!f) return;
        nlohmann::json j = nlohmann::json::parse(f, nullptr, false);
        if (j.is_object()) days_ = std::move(j);
        else std::cerr << "warning: " << path_ << " is unreadable — kids screen time starts from zero today" << std::endl;
    }

    struct Day { long long watchedSec = 0; int bonusMin = 0; };

    Day day(const std::string &profile, const std::string &date) const {
        std::lock_guard<std::mutex> lk(mu_);
        return dayLocked(profile, date);
    }
    // A tick of watching: `sec` the TV says passed since its previous tick. Counted at most 35 s, and at
    // most the wall-clock time since the previous tick (+2 s slack) — two clients or a replayed tick
    // cannot count the same minute twice.
    // `what` (may be empty) is what played since the previous tick; `limitMin` the day's limit, kept for the report.
    Day tick(const std::string &profile, const std::string &date, int sec, long long nowMs,
             const KidsWatch &what = KidsWatch(), int limitMin = -1) {
        std::lock_guard<std::mutex> lk(mu_);
        nlohmann::json &e = entryLocked(profile, date);
        long long add = std::clamp(sec, 0, 35);
        const long long last = e.value("lastTickMs", 0LL);
        if (last > 0 && nowMs > last) add = std::min(add, (nowMs - last) / 1000 + 2);
        else if (last > 0) add = 0;   // a clock that went back: count nothing rather than twice
        if (add > 0) cover(e, nowMs / 1000 - add, nowMs / 1000);   // older clients keep their existing tick/slack semantics
        e["watchedSec"] = e.value("watchedSec", 0LL) + add;
        e["lastTickMs"] = nowMs;
        if (limitMin >= 0) e["limitMin"] = limitMin;
        if (add > 0 && !what.id.empty()) noteLocked(e, what, add);
        saveLocked();
        return dayLocked(profile, date);
    }
    // A device sends its durable outbox in sequence order. Counts and its cursor
    // are committed in the same file. Intersecting intervals from two TVs count once.
    bool deliver(const std::string &profile, const std::string &today, const KidsLimits &limits,
                 const std::string &device, const nlohmann::json &batch, long long &ack, long long cutoffMs = 0) {
        if (device.empty() || device.size() > 80 || !batch.is_array() || batch.size() > 128) return false;
        std::lock_guard lock(mu_);
        const auto prior = days_.find(profile);
        const auto before = prior == days_.end() ? nlohmann::json() : *prior;
        auto &current = entryLocked(profile, today);
        auto &delivery = current["delivery"];
        if (!delivery.is_object()) delivery = nlohmann::json::object();
        ack = delivery.value(device, 0LL);
        const long long initial = ack;
        const std::string oldest = kidsDateBack(today, int(kPastDays));
        for (const auto &row : batch) {
            if (!row.is_object()) continue;
            const auto seq = row.value("seq", 0LL);
            if (seq <= ack) continue;
            auto date = row.value("date", std::string());
            const auto start = row.value("startSec", 0LL), end = row.value("endSec", 0LL);
            if (date.size() != 10 || date > today || start <= 0 || end <= start || end - start > 35) {
                if (before.is_null()) days_.erase(profile); else days_[profile] = before;
                return false;
            }
            if (date >= oldest && (!cutoffMs || start > cutoffMs / 1000)) {
                auto *day = &current;
                if (date != today) {
                    auto &past = current["past"];
                    auto found = std::find_if(past.begin(), past.end(), [&](const auto &d) { return d.value("date", std::string()) == date; });
                    if (found == past.end()) {
                        past.push_back({{"date",date},{"watchedSec",0},{"bonusMin",0}});
                        day = &past.back();
                    } else day = &*found;
                }
                const auto added = cover(*day, start, end);
                (*day)["watchedSec"] = day->value("watchedSec", 0LL) + added;
                int weekday = 0;
                kidsDateBack(date, 0, &weekday);
                if (!day->contains("limitMin")) (*day)["limitMin"] = limits.minutesOn(weekday);
                const auto what = KidsWatch::fromJson(row);
                if (added && !what.id.empty()) noteLocked(*day, what, added);
            }
            ack = seq;
        }
        if (initial == ack) return true;
        delivery[device] = ack;
        if (saveLocked()) return true;
        if (before.is_null()) days_.erase(profile); else days_[profile] = before;
        return false;
    }

    long long breakUntil(const std::string &profile) const {
        std::lock_guard lock(mu_);
        const auto it = days_.find(profile);
        return it == days_.end() ? 0LL : it->value("breakUntilMs",0LL);
    }
    bool setBreak(const std::string &profile, const std::string &today, long long until, bool end,
                  long long started, long long now) {
        std::lock_guard lock(mu_);
        auto &day = entryLocked(profile,today);
        const auto previous = day.value("breakUntilMs",0LL);
        const auto previousEnd = day.value("breakEndedMs",0LL);
        if (!end && started > 0 && started <= previousEnd) return true;
        if (end) day["breakEndedMs"] = now;
        day["breakUntilMs"] = end ? 0LL : std::max(previous,until);
        if (saveLocked()) return true;
        day["breakUntilMs"] = previous;
        day["breakEndedMs"] = previousEnd;
        return false;
    }

    bool eraseProfile(const std::string &profile) {
        std::lock_guard lock(mu_);
        if (!days_.contains(profile)) return true;
        const auto saved = days_[profile];
        days_.erase(profile);
        if (saveLocked()) return true;
        days_[profile] = saved;
        return false;
    }

    Day extend(const std::string &profile, const std::string &date, int minutes, int limitMin = -1) {
        std::lock_guard<std::mutex> lk(mu_);
        nlohmann::json &e = entryLocked(profile, date);
        e["bonusMin"] = std::clamp(e.value("bonusMin", 0) + minutes, 0, 24 * 60);
        if (limitMin >= 0) e["limitMin"] = limitMin;
        saveLocked();
        return dayLocked(profile, date);
    }
    // Every day kept for the profile, the latest first: {date, watchedSec, bonusMin, limitMin?, titles?}.
    nlohmann::json history(const std::string &profile) const {
        std::lock_guard<std::mutex> lk(mu_);
        nlohmann::json out = nlohmann::json::array();
        auto it = days_.find(profile);
        if (it == days_.end() || !it->is_object()) return out;
        if (!it->value("date", std::string()).empty()) out.push_back(summary(*it));
        if (it->contains("past") && (*it)["past"].is_array())
            for (const auto &d : (*it)["past"])
                if (d.is_object()) out.push_back(d);
        return out;
    }

private:
    Day dayLocked(const std::string &profile, const std::string &date) const {
        Day d;
        auto it = days_.find(profile);
        if (it == days_.end() || !it->is_object() || it->value("date", std::string()) != date) return d;
        d.watchedSec = it->value("watchedSec", 0LL);
        d.bonusMin = it->value("bonusMin", 0);
        return d;
    }
    nlohmann::json &entryLocked(const std::string &profile, const std::string &date) {
        nlohmann::json &e = days_[profile];
        if (e.is_object() && e.value("date", std::string()) == date) return e;
        nlohmann::json past = e.is_object() && e.contains("past") && e["past"].is_array() ? e["past"] : nlohmann::json::array();
        const std::string ended = e.is_object() ? e.value("date", std::string()) : std::string();
        if (!ended.empty()) {
            // The day that ended joins the past: one per date, the latest first, the last kPastDays.
            nlohmann::json kept = nlohmann::json::array({summary(e)});
            for (const auto &d : past)
                if (d.is_object() && d.value("date", std::string()) != ended && d.value("date", std::string()) != date)
                    kept.push_back(d);
            std::sort(kept.begin(), kept.end(), [](const nlohmann::json &a, const nlohmann::json &b) {
                return a.value("date", std::string()) > b.value("date", std::string());
            });
            if (kept.size() > kPastDays) kept.erase(kept.begin() + kPastDays, kept.end());
            past = std::move(kept);
        }
        const auto delivery = e.is_object() ? e.value("delivery", nlohmann::json::object()) : nlohmann::json::object();
        const auto breakUntil = e.is_object() ? e.value("breakUntilMs", 0LL) : 0LL;
        const auto breakEnded = e.is_object() ? e.value("breakEndedMs", 0LL) : 0LL;
        e = nlohmann::json{{"date", date}, {"delivery", delivery}, {"breakUntilMs",breakUntil}, {"breakEndedMs",breakEnded}, {"watchedSec", 0}, {"bonusMin", 0}, {"lastTickMs", 0}, {"past", std::move(past)}};
        return e;
    }
    // A day as the past keeps it.
    static nlohmann::json summary(const nlohmann::json &e) {
        nlohmann::json d{{"date", e.value("date", std::string())}, {"watchedSec", e.value("watchedSec", 0LL)},
                         {"bonusMin", e.value("bonusMin", 0)}};
        if (e.contains("limitMin")) d["limitMin"] = e["limitMin"];
        if (e.contains("ranges")) d["ranges"] = e["ranges"];
        if (e.contains("titles") && e["titles"].is_object()) d["titles"] = e["titles"];
        return d;
    }
    static long long cover(nlohmann::json &day, long long start, long long end) {
        auto &ranges = day["ranges"];
        if (!ranges.is_array()) ranges = nlohmann::json::array();
        long long added = end - start;
        long long left = start, right = end;
        nlohmann::json kept = nlohmann::json::array();
        for (const auto &r : ranges) {
            const long long a = r[0], b = r[1];
            if (b < start || a > end) { kept.push_back(r); continue; }
            added -= std::max(0LL, std::min(b,end) - std::max(a,start));
            left = std::min(left,a); right = std::max(right,b);
        }
        kept.push_back({left,right});
        ranges = std::move(kept);
        return added;
    }

    static void noteLocked(nlohmann::json &e, const KidsWatch &w, long long add) {
        nlohmann::json &ts = e["titles"];
        if (!ts.is_object()) ts = nlohmann::json::object();
        if (!ts.contains(w.id) && ts.size() >= kMaxTitles) return;
        nlohmann::json &t = ts[w.id];
        if (!t.is_object()) t = nlohmann::json::object();
        t["sec"] = t.value("sec", 0LL) + add;
        t["kind"] = w.kind();
        if (!w.name.empty()) t["name"] = w.name;
        if (!w.poster.empty()) t["poster"] = w.poster;
        if (w.kind() == "series") {
            nlohmann::json &eps = t["eps"];
            if (!eps.is_array()) eps = nlohmann::json::array();
            const nlohmann::json ep = nlohmann::json::array({w.s, w.e});
            if (eps.size() < kMaxEps && std::find(eps.begin(), eps.end(), ep) == eps.end()) eps.push_back(ep);
        }
    }
    bool saveLocked() {
        if (path_.empty() || ump::writeFileAtomic(path_, days_.dump())) return true;
        std::cerr << "warning: could not persist kids screen time" << std::endl;
        return false;
    }

    std::string path_;
    mutable std::mutex mu_;
    nlohmann::json days_ = nlohmann::json::object();
};

// «Что смотрели»: the `days` days up to `today`, the latest first, each with what was watched, the longest first —
// {date, weekday, watchedSec, limitSec, bonusMin, titles: [{id, name, kind, poster, sec, eps: [[s, e]…]}]}. A day keeps
// the limit it had; a day without one (nothing watched, or kept before the report) gets today's limits for its weekday.
inline nlohmann::json kidsReport(const KidsLimits &l, const nlohmann::json &history, const std::string &today, int days) {
    std::map<std::string, const nlohmann::json *> byDate;
    for (const auto &d : history)
        if (d.is_object()) byDate.emplace(d.value("date", std::string()), &d);   // the first (latest kept) wins
    nlohmann::json out = nlohmann::json::array();
    for (int back = 0; back < days; ++back) {
        int wd = 0;
        const std::string date = kidsDateBack(today, back, &wd);
        if (date.empty()) break;
        nlohmann::json titles = nlohmann::json::array();
        long long watched = 0;
        int bonus = 0, limitMin = l.minutesOn(wd);
        if (auto it = byDate.find(date); it != byDate.end()) {
            const nlohmann::json &d = *it->second;
            watched = d.value("watchedSec", 0LL);
            bonus = std::max(0, d.value("bonusMin", 0));
            if (d.contains("limitMin") && d["limitMin"].is_number_integer()) limitMin = d["limitMin"].get<int>();
            if (d.contains("titles") && d["titles"].is_object())
                for (const auto &[id, t] : d["titles"].items()) {
                    if (!t.is_object()) continue;
                    nlohmann::json eps = t.contains("eps") && t["eps"].is_array() ? t["eps"] : nlohmann::json::array();
                    std::sort(eps.begin(), eps.end());
                    titles.push_back(nlohmann::json{{"id", id}, {"name", t.value("name", std::string())},
                                                    {"kind", t.value("kind", std::string("film"))},
                                                    {"poster", t.value("poster", std::string())},
                                                    {"sec", t.value("sec", 0LL)}, {"eps", std::move(eps)}});
                }
            std::sort(titles.begin(), titles.end(), [](const nlohmann::json &a, const nlohmann::json &b) {
                const long long sa = a.value("sec", 0LL), sb = b.value("sec", 0LL);
                return sa != sb ? sa > sb : a.value("name", std::string()) < b.value("name", std::string());
            });
        }
        long long detailed = 0;
        for (const auto &t : titles) detailed += t.value("sec", 0LL);
        if (watched > detailed)
            titles.push_back({{"id", ""}, {"name", "Другие просмотры"}, {"kind", "other"}, {"poster", ""},
                              {"sec", watched - detailed}, {"eps", nlohmann::json::array()}});
        out.push_back(nlohmann::json{{"date", date}, {"weekday", wd}, {"watchedSec", watched},
                                     {"limitSec", static_cast<long long>(limitMin + bonus) * 60}, {"bonusMin", bonus},
                                     {"titles", std::move(titles)}});
    }
    return out;
}

} // namespace umpgw
