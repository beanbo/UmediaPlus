#pragma once
#include "AtomicFile.h"
#include <fstream>
#include <map>
#include <mutex>
#include <nlohmann/json.hpp>

namespace umpgw {
class WatchSessions {
    using Json = nlohmann::json;
public:
    explicit WatchSessions(std::string path) : path_(std::move(path)), journal_(path_ + ".journal") {
        std::ifstream in(path_, std::ios::binary);
        if (in) {
            auto doc = Json::parse(in,nullptr,false);
            if (!doc.is_object()) { readable_ = false; return; }
            rows_ = doc.value("sessions", Json::object());
            seq_ = doc.value("seq",0LL);
        }
        auto lines = journal_.readLines();
        for (const auto &line : lines) {
            const auto op = Json::parse(line,nullptr,false);
            if (!op.is_object() || op.value("n",0LL) <= seq_ || !op.contains("row")) continue;
            const auto &r = op["row"];
            rows_[r.at("session").get<std::string>()] = r;
            seq_ = op["n"];
        }
        journal_.noteExisting(lines.size());
    }

    int record(const Json &batch, const std::string &boundProfile, Json *tvStarts = nullptr, long long receivedMs = 0) {
        if (!batch.is_array() || batch.size() > 64) return 400;
        std::lock_guard lock(mutex_);
        if (!readable_) return 503;
        for (const auto &v : batch) {
            if (!v.is_object()) return 400;
            const auto session = v.value("session",std::string()), id = v.value("id",std::string());
            const auto profile = v.value("profile",std::string());
            const auto rev = v.value("rev",0LL), start = v.value("startMs",0LL), end = v.value("endMs",0LL);
            if (session.empty() || session.size()>80 || id.empty() || id.size()>4096 || rev<=0 ||
                start<=0 || end<start || (!boundProfile.empty() && profile!=boundProfile)) return 400;
            auto old = rows_.find(session);
            if (old != rows_.end()) {
                if (old->value("profile",std::string()) != profile || old->value("id",std::string()) != id) return 409;
                if (old->value("rev",0LL) >= rev) continue;
            }
            Json row;
            for (const char *k : {"session","rev","profile","id","title","imdbId","year","type","s","e","ep","startMs",
                                  "endMs","watchedMs","positionMs","durationMs","shared","watched"})
                if (v.contains(k)) row[k]=v[k];
            const bool alreadyNoted = old != rows_.end() && old->value("tvPlayback",false);
            const auto engine = v.value("tvPlaybackEngine",std::string());
            const auto series = v.value("tvSeriesId",std::string());
            const bool tvStart = tvStarts && !alreadyNoted && (engine == "exo" || engine == "vlc")
                              && !series.empty() && series.size() <= 18 && series.find_first_not_of("0123456789") == std::string::npos
                              && row.value("s",0) > 0 && row.value("e",0) > 0
                              && end >= receivedMs - 120000 && end <= receivedMs + 120000;
            if (alreadyNoted || tvStart) row["tvPlayback"] = true;
            if (row.dump().size()>16384) return 400;
            const auto op = Json{{"n",seq_+1},{"row",row}};
            if (!journal_.append(op.dump())) return 503;
            if (tvStart) tvStarts->push_back({{"id",id},{"profile",profile},{"s",row["s"]},{"e",row["e"]},
                                              {"engine",engine},{"series",series}});
            rows_[session]=std::move(row); ++seq_;
        }
        if (journal_.lines() >= 256) compact();
        return 200;
    }
    Json list(long long from, long long to, const std::string &profile) const {
        std::lock_guard lock(mutex_);
        Json out=Json::array();
        for (const auto &[id,r] : rows_.items())
            if ((profile.empty() || r.value("profile",std::string())==profile) &&
                r.value("endMs",0LL)>=from && r.value("startMs",0LL)<=to) out.push_back(r);
        return out;
    }
    long long revision() const {
        std::lock_guard lock(mutex_);
        return seq_;
    }
    bool eraseProfile(const std::string &profile) {
        std::lock_guard lock(mutex_);
        auto before=rows_;
        for (auto it=rows_.begin(); it!=rows_.end();) {
            if (it->value("profile",std::string())==profile) it=rows_.erase(it); else ++it;
        }
        if (before==rows_ || compact()) return true;
        rows_=std::move(before); return false;
    }
private:
    bool compact() {
        if (!readable_ || !ump::writeFileAtomic(path_, Json{{"seq",seq_},{"sessions",rows_}}.dump())) return false;
        journal_.clear(); return true;
    }
    std::string path_;
    ump::AppendJournal journal_;
    long long seq_=0;
    bool readable_=true;
    Json rows_=Json::object();
    mutable std::mutex mutex_;
};
}
