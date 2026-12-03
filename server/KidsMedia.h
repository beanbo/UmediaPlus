#pragma once
// Kids mode, stage 6 (docs/27-kids-mode.md): the YouTube channels and the song playlists a grown-up allowed.
//
// The rest of the kids list is titles of the catalog (KidsList.h). YouTube and YouTube Music have no catalog
// to filter, and YouTube's own picks — recommendations, «Похожие», a song's radio — are exactly what a
// pre-school child must not wander into. So the child gets only what a grown-up named, with the PIN:
//   * channels: the newest videos of each, nothing else of YouTube (no search, no comments, no «Похожие»);
//   * songs: YouTube Music playlists and albums, whole («ytm_pl_…», «ytm_album_…»), never a radio or a mix
//     («RD…»: YouTube fills those itself, and they change under you).
//
// A video plays for the kids profile only if it is of an allowed channel. The gateway knows that for the
// videos it listed on the kids screen (noteVideos); a video it never listed (a restart since, a guessed id)
// is looked up — its channel, from YouTube — before it plays (server/main.cpp, blockedFor). Removing a
// channel takes its videos away at once.
//
// Kept in kids_media.json: {"channels": [{id, title, thumb, addedMs}], "songs": [{ref, title, poster, addedMs}]}.
#include "AtomicFile.h"

#include <nlohmann/json.hpp>

#include <cctype>
#include <deque>
#include <fstream>
#include <iostream>
#include <map>
#include <mutex>
#include <string>
#include <vector>

namespace umpgw {

class KidsMedia {
public:
    static constexpr std::size_t kMaxChannels = 24;
    static constexpr std::size_t kMaxSongs = 24;
    static constexpr std::size_t kMaxVideos = 5000;   // the videos listed on the kids screen, remembered

    // A YouTube channel id: "UC" + 22 of [A-Za-z0-9_-].
    static bool validChannelId(const std::string &id) {
        if (id.size() != 24 || id.compare(0, 2, "UC") != 0) return false;
        for (std::size_t i = 2; i < id.size(); ++i) if (!idChar(id[i])) return false;
        return true;
    }
    // A video id: 11 of [A-Za-z0-9_-].
    static bool validVideoId(const std::string &id) {
        if (id.size() != 11) return false;
        for (char c : id) if (!idChar(c)) return false;
        return true;
    }
    // A song collection: "ytm_pl_<playlist>" or "ytm_album_<browse id>", never a radio or a mix (RD…).
    static bool validSongRef(const std::string &ref) {
        std::string rest;
        if (ref.rfind("ytm_pl_", 0) == 0) rest = ref.substr(7);
        else if (ref.rfind("ytm_album_", 0) == 0) rest = ref.substr(10);
        else return false;
        if (rest.size() < 2 || rest.size() > 80 || rest.rfind("RD", 0) == 0) return false;
        for (char c : rest) if (!idChar(c)) return false;
        return true;
    }

    explicit KidsMedia(std::string path) : path_(std::move(path)) {
        if (path_.empty()) return;
        std::ifstream f(path_, std::ios::binary);
        if (!f) return;
        const nlohmann::json j = nlohmann::json::parse(f, nullptr, false);
        if (!j.is_object()) {
            std::cerr << "warning: " << path_ << " is unreadable — the kids' channels and songs start empty" << std::endl;
            return;
        }
        if (j.contains("channels") && j["channels"].is_array())
            for (const auto &c : j["channels"]) {
                nlohmann::json e = cleanChannel(c);
                if (!e.is_null() && channels_.size() < kMaxChannels && !hasIn(channels_, "id", e["id"])) {
                    e["addedMs"] = c.value("addedMs", 0LL);
                    channels_.push_back(std::move(e));
                }
            }
        if (j.contains("songs") && j["songs"].is_array())
            for (const auto &s : j["songs"]) {
                nlohmann::json e = cleanSong(s);
                if (!e.is_null() && songs_.size() < kMaxSongs && !hasIn(songs_, "ref", e["ref"])) {
                    e["addedMs"] = s.value("addedMs", 0LL);
                    songs_.push_back(std::move(e));
                }
            }
    }

    // {channels: [{id, title, thumb, addedMs}], songs: [{ref, title, poster, addedMs}]}, in the order added.
    nlohmann::json list() const {
        std::lock_guard<std::mutex> lk(mu_);
        return {{"channels", channels_}, {"songs", songs_}};
    }
    std::vector<nlohmann::json> channels() const { std::lock_guard<std::mutex> lk(mu_); return channels_; }
    bool hasChannel(const std::string &id) const { std::lock_guard<std::mutex> lk(mu_); return hasIn(channels_, "id", id); }
    bool hasSong(const std::string &ref) const { std::lock_guard<std::mutex> lk(mu_); return hasIn(songs_, "ref", ref); }

    enum class Change { Added, Removed, Unchanged, Full, Bad };
    static const char *changeName(Change c) {
        switch (c) {
            case Change::Added:     return "added";
            case Change::Removed:   return "removed";
            case Change::Unchanged: return "unchanged";
            case Change::Full:      return "full";
            case Change::Bad:       return "bad";
        }
        return "bad";
    }
    // item: {id, title, thumb} — on: allow it, else take it away. `saved` is false when the file could not
    // be written (the change holds until a restart).
    Change setChannel(const nlohmann::json &item, bool on, long long nowMs, bool *saved = nullptr) {
        return setIn(channels_, kMaxChannels, "id", on ? cleanChannel(item) : keyOnly(item, "id", validChannelId), on, nowMs, saved);
    }
    // item: {ref, title, poster}.
    Change setSong(const nlohmann::json &item, bool on, long long nowMs, bool *saved = nullptr) {
        return setIn(songs_, kMaxSongs, "ref", on ? cleanSong(item) : keyOnly(item, "ref", validSongRef), on, nowMs, saved);
    }

    // The videos the kids screen listed for a channel. Remembered (the newest kMaxVideos), but they play only
    // while their channel is still allowed.
    void noteVideos(const std::string &channelId, const std::vector<std::string> &videoIds) {
        std::lock_guard<std::mutex> lk(mu_);
        for (const auto &v : videoIds) {
            if (!validVideoId(v)) continue;
            auto [it, fresh] = videos_.insert_or_assign(v, channelId);
            (void)it;
            if (fresh) order_.push_back(v);
        }
        while (order_.size() > kMaxVideos) { videos_.erase(order_.front()); order_.pop_front(); }
    }
    // "yes": listed, of an allowed channel · "no": listed, its channel taken away · "unknown": never listed.
    enum class VideoKnown { Yes, No, Unknown };
    VideoKnown video(const std::string &videoId) const {
        std::lock_guard<std::mutex> lk(mu_);
        auto it = videos_.find(videoId);
        if (it == videos_.end()) return VideoKnown::Unknown;
        return hasIn(channels_, "id", it->second) ? VideoKnown::Yes : VideoKnown::No;
    }

private:
    std::string path_;
    mutable std::mutex mu_;
    std::vector<nlohmann::json> channels_, songs_;
    std::map<std::string, std::string> videos_;   // videoId → channelId
    std::deque<std::string> order_;

    static bool idChar(char c) { return std::isalnum(static_cast<unsigned char>(c)) || c == '_' || c == '-'; }
    // A display string: trimmed to 200 bytes on a UTF-8 boundary.
    static std::string text(const nlohmann::json &j, const char *k) {
        if (!j.is_object() || !j.contains(k) || !j[k].is_string()) return {};
        std::string s = j[k].get<std::string>();
        if (s.size() > 200) {
            std::size_t n = 200;
            while (n > 0 && (static_cast<unsigned char>(s[n]) & 0xC0) == 0x80) --n;
            s.resize(n);
        }
        return s;
    }
    static std::string picture(const nlohmann::json &j, const char *k) {
        std::string u = text(j, k);
        return (u.rfind("http://", 0) == 0 || u.rfind("https://", 0) == 0) ? u : std::string();
    }
    static nlohmann::json cleanChannel(const nlohmann::json &c) {
        const std::string id = text(c, "id");
        if (!validChannelId(id)) return nullptr;
        return {{"id", id}, {"title", text(c, "title")}, {"thumb", picture(c, "thumb")}};
    }
    static nlohmann::json cleanSong(const nlohmann::json &s) {
        const std::string ref = text(s, "ref");
        if (!validSongRef(ref)) return nullptr;
        return {{"ref", ref}, {"title", text(s, "title")}, {"poster", picture(s, "poster")}};
    }
    static nlohmann::json keyOnly(const nlohmann::json &item, const char *key, bool (*valid)(const std::string &)) {
        const std::string v = text(item, key);
        if (!valid(v)) return nullptr;
        return {{key, v}};
    }
    static bool hasIn(const std::vector<nlohmann::json> &list, const char *key, const nlohmann::json &v) {
        for (const auto &e : list) if (e[key] == v) return true;
        return false;
    }
    Change setIn(std::vector<nlohmann::json> &list, std::size_t max, const char *key, nlohmann::json item, bool on,
                 long long nowMs, bool *saved) {
        if (saved) *saved = true;
        if (item.is_null()) return Change::Bad;
        std::lock_guard<std::mutex> lk(mu_);
        auto it = list.begin();
        while (it != list.end() && (*it)[key] != item[key]) ++it;
        Change c;
        if (on) {
            if (it != list.end()) {   // already there: a new title or picture is taken, the place kept
                const nlohmann::json was = *it;
                for (const auto &[k, v] : item.items())
                    if (!(v.is_string() && v.get<std::string>().empty())) (*it)[k] = v;
                if (*it == was) return Change::Unchanged;
                c = Change::Unchanged;
            } else {
                if (list.size() >= max) return Change::Full;
                if (item["title"] == "") item["title"] = item[key];   // nothing better to show than the id
                item["addedMs"] = nowMs;
                list.push_back(std::move(item));
                c = Change::Added;
            }
        } else {
            if (it == list.end()) return Change::Unchanged;
            list.erase(it);
            c = Change::Removed;
        }
        const bool ok = saveLocked();
        if (saved) *saved = ok;
        return c;
    }
    bool saveLocked() const {
        if (path_.empty()) return true;
        if (ump::writeFileAtomic(path_, nlohmann::json{{"channels", channels_}, {"songs", songs_}}.dump())) return true;
        std::cerr << "warning: could not write " << path_ << " — the kids' channels and songs hold until a restart" << std::endl;
        return false;
    }
};

} // namespace umpgw
