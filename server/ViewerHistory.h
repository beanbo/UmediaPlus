#pragma once
#include "ProgressSync.h"
#include "WatchSessions.h"
#include <filesystem>

namespace umpgw {
class ViewerHistory {
public:
    explicit ViewerHistory(const std::filesystem::path &root)
        : positions((root/"server_progress.json").string()), stamps((root/"server_progress_stamps.json").string()),
          imdb((root/"server_progress_imdb.json").string()), finished((root/"server_progress_finished.json").string()),
          sessions((root/"server_watch_sessions.json").string()) {}

    struct Save {
        std::string id, dub, profile;
        int season=0, episode=0;
        long long position=0, duration=0, stamp=0, credits=-1;
        std::optional<ump::PlaybackPreferences> preferences;
    };
    std::pair<int,nlohmann::json> record(const Save &r) {
        std::lock_guard lock(mutex);
        const auto key = progressKey(r.id,r.season,r.episode,r.dub,r.profile);
        const auto before = positions.get(r.id,r.season,r.episode,r.dub,r.profile);
        const long long current = before && before->updatedMs > 0 ? before->updatedMs : stamps.get(key);
        if (!acceptIncoming(current,r.stamp))
            return {200,{{"ok",true},{"applied",false},{"reason","the gateway holds a newer copy"},{"updatedMs",current}}};
        if (r.duration<=0)
            return {200,{{"ok",true},{"applied",false},{"reason","durationMs must be positive"}}};
        if (!positions.save(r.id,r.season,r.episode,r.position,r.duration,r.dub,r.profile,r.stamp,r.preferences) ||
            !stamps.set(key,r.stamp))
            return {503,{{"error","Не удалось записать позицию просмотра"}}};
        if (ump::watchedAt(r.position,r.duration,r.credits)) {
            bool durable=false;
            finished.note(r.profile,r.id,r.season,r.episode,r.stamp,&durable);
            if (!durable) return {503,{{"error","Не удалось сохранить отметку просмотра"}}};
        }
        return {200,{{"ok",true},{"applied",true},{"updatedMs",r.stamp}}};
    }

    bool eraseProfile(const std::string &key, int &removed) {
        std::lock_guard lock(mutex);
        const int n = positions.eraseProfile(key);
        if (n<0 || stamps.eraseProfile(key)<0 || !finished.eraseProfile(key) || !sessions.eraseProfile(key)) return false;
        removed+=n;
        return true;
    }

    ump::ProgressStore positions;
    ProgressStamps stamps;
    ProgressImdbIds imdb;
    ProgressFinished finished;
    WatchSessions sessions;
    std::mutex mutex;
};
}
