#pragma once
#include "AtomicFile.h"
#include <atomic>
#include <fstream>
#include <mutex>
#include <nlohmann/json.hpp>

namespace umpgw {
class KidsPlayback {
    using Json = nlohmann::json;
public:
    explicit KidsPlayback(std::string path) : path_(std::move(path)) {
        std::ifstream in(path_,std::ios::binary);
        if (in) {
            auto d=Json::parse(in,nullptr,false);
            if (d.is_object()) rules_=std::move(d); else readable_=false;
        }
    }
    std::uint64_t revision() const { return revision_.load(); }
    Json rules(const std::string &profile) const {
        std::lock_guard lock(mutex_);
        const auto it=rules_.find(profile);
        return it==rules_.end() ? Json::object() : *it;
    }
    bool eraseProfile(const std::string &profile) {
        std::lock_guard lock(mutex_);
        auto next=rules_; next.erase(profile); return commit(std::move(next));
    }
    static std::string episode(int s,int e) { return std::to_string(s)+":"+std::to_string(e); }
    bool setEpisode(const std::string &pid,const std::string &id,int s,int e,bool blocked) {
        std::lock_guard lock(mutex_);
        auto next=rules_;
        auto &list=next[pid]["blocked"][id];
        if (!list.is_object()) list=Json::object();
        if (blocked) list[episode(s,e)]=true; else list.erase(episode(s,e));
        return commit(std::move(next));
    }
    bool allowedEpisode(const std::string &pid,const std::string &id,int s,int e) const {
        std::lock_guard lock(mutex_);
        if (!readable_) return false;
        const auto *flags=under(pid,"blocked",id);
        return !flags || !flags->value(episode(s,e),false);
    }
    bool grant(const std::string &pid,const std::string &id,const std::string &ask) {
        std::lock_guard lock(mutex_);
        const auto *old=under(pid,"once",id);
        if (old && old->value("ask",std::string())==ask) return true;
        auto next=rules_;
        next[pid]["once"][id]={{"ask",ask},{"phase","available"}};
        return commit(std::move(next));
    }
    bool visible(const std::string &pid,const std::string &id,const std::string &session={}) const {
        std::lock_guard lock(mutex_);
        const auto *grant=under(pid,"once",id);
        if (!readable_ || !grant) return false;
        const auto phase=grant->value("phase",std::string());
        return phase=="available" || phase=="reserved" ||
               (phase=="playing" && !session.empty() && grant->value("session",std::string())==session);
    }
    bool reserve(const std::string &pid,const std::string &id,int s,int e,const std::string &session,
                 bool checkOnly=false) {
        if (session.empty() || session.size()>80) return false;
        std::lock_guard lock(mutex_);
        const auto *old=under(pid,"once",id);
        if (!old || !readable_) return false;
        const auto phase=old->value("phase",std::string());
        if (phase!="available")
            return (phase=="reserved" || phase=="playing") && old->value("session",std::string())==session &&
                   old->value("episode",std::string())==episode(s,e);
        if (checkOnly) return true;  // no file to play yet; leave the grant available
        auto next=rules_;
        auto &g=next[pid]["once"][id];
        g["phase"]="reserved"; g["session"]=session; g["episode"]=episode(s,e);
        return commit(std::move(next));
    }
    bool event(const std::string &pid,const std::string &id,const std::string &session,const std::string &action) {
        std::lock_guard lock(mutex_);
        const auto *old=under(pid,"once",id);
        if (!old || old->value("session",std::string())!=session || session.empty()) return true;
        auto next=rules_;
        auto &g=next[pid]["once"][id];
        const auto phase=g.value("phase",std::string());
        if (action=="started" && phase=="reserved") g["phase"]="playing";
        else if (action=="closed" && (phase=="reserved" || phase=="playing")) {
            g["phase"]=phase=="playing" ? "used" : "available";
            g.erase("session"); g.erase("episode");
        }
        return commit(std::move(next));
    }
    bool finishGrant(const std::string &pid,const std::string &id,int s,int e,const std::string &date,
                     const std::string &session) {
        std::lock_guard lock(mutex_);
        auto next=rules_;
        next[pid]["finish"]={{"id",id},{"s",s},{"e",e},{"date",date},{"session",session}};
        return commit(std::move(next));
    }
private:
    const Json *under(const std::string &pid,const std::string &group,const std::string &id) const {
        auto p=rules_.find(pid); if(p==rules_.end()) return nullptr;
        auto g=p->find(group); if(g==p->end()) return nullptr;
        auto value=g->find(id); return value==g->end() ? nullptr : &*value;
    }
    bool commit(Json next) {
        if (!readable_) return false;
        if (next==rules_) return true;
        if (!ump::writeFileAtomic(path_,next.dump())) return false;
        rules_=std::move(next); ++revision_; return true;
    }
    std::string path_;
    mutable std::mutex mutex_;
    Json rules_=Json::object();
    bool readable_=true;
    std::atomic<std::uint64_t> revision_{0};
};
}
