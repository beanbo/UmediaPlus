#pragma once
// «Попросить у взрослых» (docs/27-kids-mode.md, 2026-10-30). In kids mode the child asks Трой for a title outside the
// kids list — «Трой, включи Шрека», rated 6+ and waiting for a grown-up — and Трой says he will ask. A grown-up answers
// from the phone (Home Assistant's notification) or on the TV (the kids settings, «Просьбы»):
//   yes   — «Разрешить»: the title joins the kids list, as «Разрешить детям» does;
//   later — «Не сегодня»: nothing changes; asked again the same day, the TV says so without asking anyone;
//   no    — «Нельзя»: hidden from the child, as «Скрыть от детей»; asked again, the TV says so.
// A decision made anywhere else (the title page, «Что можно детям») answers the title's open asks too (settle). The TV
// learns the answer from its minute's status (GET /api/kids/time → asks) and shows it to the child once.
//
// kids_asks.json: {"asks": [{id, profile, title, name, poster, age, at, date, state, answeredAt, answeredDate, by}]},
// oldest first. state: open | yes | later | no. So that a child who found the trick cannot flood the phone: one open ask
// per title, at most kMaxOpen open at once and kMaxDay asks a day per profile. Asks go after kKeepMs — an answered one
// counting from its answer, an open one nobody answered from the asking.
#include "AtomicFile.h"

#include <nlohmann/json.hpp>

#include <algorithm>
#include <fstream>
#include <iostream>
#include <mutex>
#include <string>

namespace umpgw {

class KidsAsks {
public:
    static constexpr int kMaxOpen = 5;
    static constexpr int kMaxDay = 10;
    static constexpr size_t kMaxKept = 200;
    static constexpr long long kKeepMs = 7LL * 24 * 3600 * 1000;

    enum class Result { Asked, Already, Later, Full };
    static const char *resultName(Result r) {
        switch (r) {
            case Result::Asked:   return "asked";
            case Result::Already: return "already";
            case Result::Later:   return "later";
            case Result::Full:    return "full";
        }
        return "full";
    }
    enum class Answer { Done, NotFound, Closed };
    static bool decisionOk(const std::string &d) { return d == "yes" || d == "once" || d == "later" || d == "no"; }

    explicit KidsAsks(std::string path) : path_(std::move(path)) {
        if (path_.empty()) return;
        std::ifstream f(path_, std::ios::binary);
        if (!f) return;
        const nlohmann::json j = nlohmann::json::parse(f, nullptr, false);
        if (j.is_object() && j.contains("asks") && j["asks"].is_array()) asks_ = j["asks"];
        else std::cerr << "warning: " << path_ << " is unreadable — the children's asks start empty" << std::endl;
    }

    // The child asks for a title. what: {title (catalog id), name, poster, age} as the gateway's catalog has it; date:
    // the local day. *out: the new ask (Asked), the title's open one (Already), the one answered «Не сегодня» today (Later).
    Result ask(const std::string &profile, const nlohmann::json &what, const std::string &date, long long nowMs,
               nlohmann::json *out = nullptr) {
        std::lock_guard<std::mutex> lk(mu_);
        pruneLocked(nowMs);
        const std::string title = what.value("title", std::string());
        int open = 0, today = 0;
        for (const auto &a : asks_) {
            if (a.value("profile", std::string()) != profile) continue;
            const std::string st = a.value("state", std::string());
            if (a.value("title", std::string()) == title) {
                if (st == "open") { if (out) *out = a; return Result::Already; }
                if (st == "later" && a.value("answeredDate", std::string()) == date) { if (out) *out = a; return Result::Later; }
            }
            if (st == "open") ++open;
            if (a.value("date", std::string()) == date) ++today;
        }
        if (open >= kMaxOpen || today >= kMaxDay) return Result::Full;
        long long n = nowMs;
        for (const auto &a : asks_) n = std::max(n, idNumber(a) + 1);   // unique, and growing: Home Assistant's "newest"
        nlohmann::json a{{"id", "k" + std::to_string(n)}, {"profile", profile}, {"title", title},
                         {"name", what.value("name", std::string())}, {"poster", what.value("poster", std::string())},
                         {"age", what.contains("age") && what["age"].is_number_integer() ? what["age"].get<int>() : -1},
                         {"at", nowMs}, {"date", date}, {"state", "open"}};
        asks_.push_back(a);
        saveLocked();
        if (out) *out = a;
        return Result::Asked;
    }

    // The ask with this id, or null.
    nlohmann::json get(const std::string &id) const {
        std::lock_guard<std::mutex> lk(mu_);
        for (const auto &a : asks_) if (a.value("id", std::string()) == id) return a;
        return nullptr;
    }

    // A grown-up's answer (decisionOk) to one ask; by: "tv" (the PIN) or "phone". The title's other open asks of that
    // profile get it too. *out: the ask as it is now (Closed: as it was answered before).
    Answer answer(const std::string &id, const std::string &decision, const std::string &by, const std::string &date,
                  long long nowMs, nlohmann::json *out = nullptr) {
        std::lock_guard<std::mutex> lk(mu_);
        const nlohmann::json *hit = nullptr;
        for (const auto &a : asks_) if (a.value("id", std::string()) == id) { hit = &a; break; }
        if (!hit) return Answer::NotFound;
        if (hit->value("state", std::string()) != "open") { if (out) *out = *hit; return Answer::Closed; }
        const std::string profile = hit->value("profile", std::string()), title = hit->value("title", std::string());
        closeLocked(&profile, title, decision, by, date, nowMs);
        for (const auto &a : asks_) if (a.value("id", std::string()) == id && out) *out = a;
        saveLocked();
        return Answer::Done;
    }

    // A decision about a title made elsewhere (the title page, «Что можно детям»): "yes" or "no" answers every open
    // ask for it. How many were open.
    int settle(const std::string &title, const std::string &decision, const std::string &by, const std::string &date,
               long long nowMs) {
        std::lock_guard<std::mutex> lk(mu_);
        const int n = closeLocked(nullptr, title, decision, by, date, nowMs);
        if (n > 0) saveLocked();
        return n;
    }

    // A profile's asks, the newest first: every open one, and those answered within `answeredWithinMs`; at most `max`.
    nlohmann::json list(const std::string &profile, long long nowMs, long long answeredWithinMs = kKeepMs,
                        size_t max = 20) const {
        std::lock_guard<std::mutex> lk(mu_);
        nlohmann::json out = nlohmann::json::array();
        for (auto it = asks_.rbegin(); it != asks_.rend() && out.size() < max; ++it) {
            if (it->value("profile", std::string()) != profile) continue;
            if (it->value("state", std::string()) != "open" && nowMs - it->value("answeredAt", 0LL) > answeredWithinMs) continue;
            nlohmann::json a = *it;
            a.erase("profile");
            out.push_back(std::move(a));
        }
        return out;
    }
    int openCount(const std::string &profile) const {
        std::lock_guard<std::mutex> lk(mu_);
        int n = 0;
        for (const auto &a : asks_)
            if (a.value("profile", std::string()) == profile && a.value("state", std::string()) == "open") ++n;
        return n;
    }
    // The id of the profile's newest ask, whatever its state — it changes only when the child asks again (Home
    // Assistant's notification triggers on it); "" when there is none.
    std::string newestId(const std::string &profile) const {
        std::lock_guard<std::mutex> lk(mu_);
        for (auto it = asks_.rbegin(); it != asks_.rend(); ++it)
            if (it->value("profile", std::string()) == profile) return it->value("id", std::string());
        return std::string();
    }

    bool eraseProfile(const std::string &profile) {
        std::lock_guard lock(mu_);
        const auto previous = asks_;
        for (auto it = asks_.begin(); it != asks_.end();) {
            if (it->value("profile",std::string()) == profile) it = asks_.erase(it); else ++it;
        }
        if (previous == asks_ || saveLocked()) return true;
        asks_ = previous; return false;
    }

private:
    static long long idNumber(const nlohmann::json &a) {
        const std::string id = a.value("id", std::string());
        if (id.size() < 2 || id[0] != 'k') return 0;
        try { return std::stoll(id.substr(1)); } catch (...) { return 0; }
    }
    // Answers the open asks for `title` (of `*profile`, or of everyone). Caller holds mu_.
    int closeLocked(const std::string *profile, const std::string &title, const std::string &decision,
                    const std::string &by, const std::string &date, long long nowMs) {
        int n = 0;
        for (auto &a : asks_) {
            if (a.value("state", std::string()) != "open" || a.value("title", std::string()) != title) continue;
            if (profile && a.value("profile", std::string()) != *profile) continue;
            a["state"] = decision;
            a["answeredAt"] = nowMs;
            a["answeredDate"] = date;
            a["by"] = by;
            ++n;
        }
        return n;
    }
    void pruneLocked(long long nowMs) {
        nlohmann::json kept = nlohmann::json::array();
        for (const auto &a : asks_) {
            if (!a.is_object()) continue;
            const long long from = a.value("state", std::string()) == "open" ? a.value("at", 0LL) : a.value("answeredAt", 0LL);
            if (nowMs - from <= kKeepMs) kept.push_back(a);
        }
        while (kept.size() > kMaxKept) kept.erase(kept.begin());
        asks_ = std::move(kept);
    }
    bool saveLocked() {
        if (path_.empty() || ump::writeFileAtomic(path_, nlohmann::json{{"asks", asks_}}.dump())) return true;
        std::cerr << "warning: could not persist kids requests" << std::endl;
        return false;
    }

    std::string path_;
    mutable std::mutex mu_;
    nlohmann::json asks_ = nlohmann::json::array();
};

} // namespace umpgw
