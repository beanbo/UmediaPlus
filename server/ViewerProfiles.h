#pragma once
#include "AtomicFile.h"
#include "KidsList.h"
#include "KidsTime.h"
#include <algorithm>
#include <cctype>
#include <filesystem>
#include <fstream>
#include <mutex>
#include <nlohmann/json.hpp>

namespace umpgw {
class ViewerProfiles {
    using Json = nlohmann::json;
public:
    explicit ViewerProfiles(const std::filesystem::path &root)
        : path_((root/"server_profiles.json").string()), epochsPath_((root/"server_profile_epochs.json").string()) {
        std::ifstream profiles(path_,std::ios::binary), epochs(epochsPath_,std::ios::binary);
        if (profiles) {
            auto d = Json::parse(profiles,nullptr,false);
            if (d.is_array()) entries=std::move(d); else readable_=false;
        }
        if (epochs) {
            auto d=Json::parse(epochs,nullptr,false);
            if (d.is_object()) epochs_=std::move(d); else readable_=false;
        }
    }
    static Json publicProfile(const Json &p) {
        Json o = p;
        o.erase("pinHash");
        o["hasPin"] = p.contains("pinHash") && p["pinHash"].is_string() && !p["pinHash"].get<std::string>().empty();
        return o;
    }
    Json list() const {
        std::lock_guard lock(mutex);
        auto result = Json::array();
        for (const auto &p : entries) result.push_back(publicProfile(p));
        return result;
    }
    struct Result { int status; Json body; int pinResult = 0; };

    template<class Verify, class Hash>
    Result upsert(const Json &b, Verify verify, Hash hash) {
        if (!b.is_object() || b.value("name", std::string()).empty())
            return {400, {{"error","body must contain a name"}}};
        std::lock_guard lock(mutex);
        std::string id = b.value("id",std::string());
        auto locate = [&](const std::string &key) {
            return std::find_if(entries.begin(), entries.end(), [&](const Json &p) {
                return p.is_object() && p.value("id",std::string()) == key;
            });
        };
        auto existing = id.empty() ? entries.end() : locate(id);
        if (id.empty()) {
            const auto base = slug(b.value("name",std::string()));
            id = base;
            for (int n = 2; locate(id) != entries.end(); ++n) id = base + "-" + std::to_string(n);
        }
        if (existing != entries.end()) {
            const int pin = verify(id, *existing, b.value("currentPin",std::string()));
            if (pin) return {0, Json(), pin};
            if (existing->value("removing",false)) return {409, {{"error","Удаление профиля продолжается"}}};
        }
        Json prof = existing == entries.end() ? Json::object() : *existing;
        prof["id"] = id;
        prof["name"] = b.value("name", std::string());
        if (b.contains("avatarColor")) prof["avatarColor"] = b.value("avatarColor", std::string());
        if (b.contains("isKids")) prof["isKids"] = b.value("isKids", false);
        if (b.contains("maxAge")) {
            if (!b["maxAge"].is_number_integer() || b["maxAge"].get<int>() < 0 || b["maxAge"].get<int>() > 21) {
                return {400, {{"error", "maxAge must be an age 0..21"}}};
            }
            prof["maxAge"] = b["maxAge"].get<int>();
        }
        // Kids screen time (KidsTime.h): {weekdayMin, weekendMin, bedFrom: "HH:MM", bedTo, inRow, breakMin}. A change
        // names only what changes — the rest of the kept limits stay — and is kept whole and in range.
        if (b.contains("limits") && b["limits"].is_object())
            prof["limits"] = umpgw::KidsLimits::merged(prof.value("limits", Json()), b["limits"]);
        // Kids mode by voice (stage 5): the Трой Ear voices that may leave it, [{id, name}] — behind the PIN like
        // the rest of a protected profile.
        if (b.contains("voiceAdults")) prof["voiceAdults"] = umpgw::kidsVoiceAdults(b["voiceAdults"]);
        if (b.contains("pin")) {   // empty pin clears protection; non-empty stores a salted hash
            const std::string pin = b.value("pin", std::string());
            if (pin.empty()) prof.erase("pinHash");
            else prof["pinHash"] = hash(id + ":" + pin);
        }
        if (existing == entries.end()) {
            entries.push_back(prof);
            if (!writeLocked()) {
                entries.erase(std::prev(entries.end()));
                return {503, {{"error","Не удалось записать профиль"}}};
            }
        } else {
            auto before = *existing;
            *existing = prof;
            if (!writeLocked()) {
                *existing = std::move(before);
                return {503, {{"error","Не удалось записать профиль"}}};
            }
        }
        return {200, publicProfile(prof)};
    }
    bool writeLocked() const { return readable_ && ump::writeFileAtomic(path_,entries.dump()); }
    long long cutoffLocked(const std::string &viewer) const { return epochs_.value(viewer,0LL); }
    bool retiredLocked(const std::string &viewer, long long stamp) const {
        const auto barrier = epochs_.value(viewer,0LL);
        if (!barrier) return false;
        if (stamp>0 && stamp<=barrier) return true;
        for (const auto &p : entries)
            if (p.value("id",std::string())==viewer || p.value("name",std::string())==viewer)
                return p.value("removing",false);
        return true;
    }
    template<class Purge>
    bool eraseLocked(const std::string &id, long long now, Purge purge) {
        auto it=std::find_if(entries.begin(),entries.end(),[&](const auto &p){return p.value("id",std::string())==id;});
        if (it==entries.end() || !readable_) return false;
        const auto name=it->value("name",std::string());
        const bool sharedName=std::any_of(entries.begin(),entries.end(),[&](const auto &p){
            return p.value("id",std::string())!=id && p.value("name",std::string())==name;
        });
        if (!it->value("removing",false)) {
            (*it)["removing"]=true;
            if (!writeLocked()) { it->erase("removing"); return false; }
        }
        auto epochs=epochs_;
        epochs[id]=now;
        if (!sharedName && !name.empty()) epochs[name]=now;
        if (!ump::writeFileAtomic(epochsPath_,epochs.dump())) return false;
        epochs_=std::move(epochs);
        if (!purge(id) || (!sharedName && !name.empty() && name!=id && !purge(name))) return false;
        const auto pending=*it;
        entries.erase(it);
        if (writeLocked()) return true;
        entries.push_back(pending);
        return false;
    }
    Json entries=Json::array();
    mutable std::mutex mutex;
private:
    static std::string slug(const std::string &name) {
        std::string s;
        for (unsigned char c : name) { if (std::isalnum(c)) s += static_cast<char>(std::tolower(c)); else if (!s.empty() && s.back() != '-') s += '-'; }
        while (!s.empty() && s.back() == '-') s.pop_back();
        return s.empty() ? std::string("profile") : s;
    }
    std::string path_,epochsPath_;
    Json epochs_=Json::object();
    bool readable_=true;
};
}
