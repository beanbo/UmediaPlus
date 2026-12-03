#pragma once
#include "AtomicFile.h"
#include <fstream>
// YouTube watch history (docs/25 «История»): a video watched on the TV lands in the account's own YouTube
// history (NaruNaru's), with its resume point — as if it had been watched on youtube.com.
//
// Nothing on the TV changes for it. The player already tells the gateway what is playing every 5 s
// (POST /api/remote/state: {id, s, e, positionMs, durationMs, playing}; {} when it closes; the video
// screensaver never reports). This file reads those reports for "ytv_<videoId>" (a YouTube video, a voice clip,
// the clip radio) and does what the web player does:
//   * after 10 s of real playback — the playback ping: the video goes into the history (a video opened and
//     closed at once does not);
//   * then once a minute while it plays, and when it ends (closed, another video, the TV silent for 30 s) —
//     the watchtime ping with the position: the history's progress bar and «continue from here» elsewhere.
// The pings are GETs of the stats URLs from the video's player answer (YouTubeAdapter::playbackTracking), with
// one random playback id (cpn) per viewing — what yt-dlp's --mark-watched does. Never yt-dlp: no stream is
// resolved for this. UMP_YOUTUBE_HISTORY=0 turns it off; without an account it does nothing.
//
// YouTubeWatchTracker is the pure state machine (unit-tested); YouTubeWatchHistory runs it on its own thread.
#include "sources/YouTubeAdapter.h"

#include <nlohmann/json.hpp>

#include <algorithm>
#include <chrono>
#include <condition_variable>
#include <cstdio>
#include <deque>
#include <functional>
#include <iostream>
#include <map>
#include <mutex>
#include <random>
#include <string>
#include <thread>
#include <utility>
#include <vector>

namespace umpgw {

struct YtWatchAction {
    enum class Kind { Mark, Progress };   // Mark: into the history (+ the position so far); Progress: the position
    Kind kind = Kind::Mark;
    std::string videoId, cpn;
    double st = 0, et = 0;                // the stretch watched since the last report, seconds
};

class YouTubeWatchTracker {
public:
    static constexpr double kMarkAfterSec = 10;          // played (not just opened) before it counts
    static constexpr long long kProgressEveryMs = 60000;
    static constexpr long long kQuietMs = 30000;         // no report for this long: the viewing is over
    static constexpr double kMaxStepSec = 20;            // a bigger jump between two reports is a seek, not watching

    explicit YouTubeWatchTracker(std::function<std::string()> cpnGen = {}) : cpnGen_(std::move(cpnGen)) {
        if (!cpnGen_) cpnGen_ = [] { return randomCpn(); };
    }

    // One /api/remote/state report.
    std::vector<YtWatchAction> onState(const nlohmann::json &state, long long nowMs) {
        std::vector<YtWatchAction> out;
        const std::string vid = videoIdOf(state);
        if (vid.empty()) {                                // closed, or something else plays
            if (active_) finish(out);
            return out;
        }
        if (active_ && s_.vid != vid) finish(out);
        if (!active_) {
            s_ = Session{};
            s_.vid = vid;
            s_.cpn = cpnGen_();
            s_.lastReportMs = nowMs;
            active_ = true;
        }
        const double pos = (state.contains("positionMs") && state["positionMs"].is_number())
                               ? state["positionMs"].get<double>() / 1000.0 : -1;
        const bool playing = state.value("playing", false);
        if (pos >= 0) {
            if (playing && s_.lastPos >= 0) {
                const double d = pos - s_.lastPos;
                if (d > 0 && d <= kMaxStepSec) s_.played += d;
            }
            s_.lastPos = pos;
        }
        s_.lastMs = nowMs;
        if (!s_.marked && s_.played >= kMarkAfterSec) {
            s_.marked = true;
            // the stretch actually watched (a resumed video starts mid-way, not at 0)
            out.push_back({YtWatchAction::Kind::Mark, s_.vid, s_.cpn, std::max(0.0, s_.lastPos - s_.played), s_.lastPos});
            s_.reported = s_.lastPos;
            s_.lastReportMs = nowMs;
        } else if (s_.marked && playing && nowMs - s_.lastReportMs >= kProgressEveryMs) {
            out.push_back({YtWatchAction::Kind::Progress, s_.vid, s_.cpn, s_.reported, s_.lastPos});
            s_.reported = s_.lastPos;
            s_.lastReportMs = nowMs;
        }
        return out;
    }

    // Time passes with no report: a TV that went off mid-video ends its viewing too.
    std::vector<YtWatchAction> tick(long long nowMs) {
        std::vector<YtWatchAction> out;
        if (active_ && nowMs - s_.lastMs >= kQuietMs) finish(out);
        return out;
    }

    static std::string videoIdOf(const nlohmann::json &state) {
        if (!state.is_object()) return {};
        const std::string id = state.value("id", std::string());
        if (id.rfind("ytv_", 0) != 0) return {};
        const std::string vid = id.substr(4);
        return ump::YouTubeAdapter::validVideoId(vid) ? vid : std::string();
    }
    // The web player's playback id: 16 of [A-Za-z0-9-_].
    static std::string randomCpn() {
        static const char *alpha = "abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789-_";
        static thread_local std::mt19937 rng{std::random_device{}()};
        std::string out;
        for (int i = 0; i < 16; ++i) out += alpha[rng() & 63];
        return out;
    }

private:
    struct Session {
        std::string vid, cpn;
        double played = 0, lastPos = -1, reported = 0;
        bool marked = false;
        long long lastMs = 0, lastReportMs = 0;
    };
    Session s_;
    bool active_ = false;
    std::function<std::string()> cpnGen_;

    void finish(std::vector<YtWatchAction> &out) {
        if (s_.marked && s_.lastPos > s_.reported + 1)
            out.push_back({YtWatchAction::Kind::Progress, s_.vid, s_.cpn, s_.reported, s_.lastPos});
        active_ = false;
    }
};

// The tracker on its own thread: the HTTP handler only queues the report; the pings go out from here.
class YouTubeWatchHistory {
public:
    YouTubeWatchHistory(ump::YouTubeAdapter &yt, bool enabled, std::string path={})
        : yt_(yt), enabled_(enabled), path_(std::move(path)) {
        if (!path_.empty()) {
            std::ifstream in(path_,std::ios::binary);
            if (in) {
                auto d=nlohmann::json::parse(in,nullptr,false);
                if (d.is_object()) ledger_=std::move(d);
            }
        }
        if (enabled_) thread_ = std::thread([this] { run(); });
    }
    ~YouTubeWatchHistory() {
        {
            std::lock_guard<std::mutex> lk(mu_);
            stop_ = true;
        }
        cv_.notify_all();
        if (thread_.joinable()) thread_.join();
    }
    YouTubeWatchHistory(const YouTubeWatchHistory &) = delete;
    YouTubeWatchHistory &operator=(const YouTubeWatchHistory &) = delete;

    bool enabled() const { return enabled_; }

    void onState(const nlohmann::json &state) {
        if (!enabled_) return;
        std::lock_guard lock(mu_);
        for (const auto &a : tracker_.onState(state,nowMs())) queueLocked(a,wallMs());
        cv_.notify_one();
    }

    bool recordSession(const nlohmann::json &r) {
        if (!enabled_ || !r.is_object() || r.value("watchedMs",0LL)<10000) return true;
        const auto id=r.value("id",std::string());
        if (!id.starts_with("ytv_") || !ump::YouTubeAdapter::validVideoId(id.substr(4))) return true;
        auto cpn=r.value("session",std::string());
        cpn.erase(std::remove(cpn.begin(),cpn.end(),'-'),cpn.end());
        if (cpn.size()<16) return true;
        cpn.resize(16);
        const auto end=r.value("endMs",0LL);
        const auto position=r.value("positionMs",0LL)/1000.0;
        std::lock_guard lock(mu_);
        auto &delivered=ledger_["delivered"];
        if (!delivered.is_object()) delivered=nlohmann::json::object();
        const auto vid=id.substr(4);
        const auto before=delivered.value(vid,nlohmann::json::object());
        if (before.value("at",0LL)>=end) return true;
        const bool mark=before.value("cpn",std::string())!=cpn;
        if (!mark && !r.value("closed",false) && end-before.value("at",0LL)<60000) return true;
        const auto start=mark?std::max(0.0,position-r.value("watchedMs",0LL)/1000.0):before.value("et",position);
        const bool ok=queueLocked({mark?YtWatchAction::Kind::Mark:YtWatchAction::Kind::Progress,vid,cpn,start,position},end);
        cv_.notify_one(); return ok;
    }

    // For /api/health: {enabled, marked, progress, failed}.
    nlohmann::json stats() const {
        std::lock_guard<std::mutex> lk(mu_);
        return {{"enabled", enabled_}, {"marked", marked_}, {"progress", progress_}, {"failed", failed_}};
    }

    // The watchtime/playback params of an action (what the web player sends; yt-dlp's --mark-watched set).
    static ump::YouTubeAdapter::QueryParams params(const YtWatchAction &a, bool playback) {
        char st[32], et[32];
        std::snprintf(st, sizeof st, "%.1f", a.st);
        std::snprintf(et, sizeof et, "%.1f", a.et);
        ump::YouTubeAdapter::QueryParams p = {{"ver", "2"}, {"cpn", a.cpn}, {"cmt", et}, {"el", "detailpage"}};
        if (!playback) {
            p.emplace_back("st", st);
            p.emplace_back("et", et);
            p.emplace_back("state", "playing");
        }
        return p;
    }

private:
    ump::YouTubeAdapter &yt_;
    const bool enabled_;
    mutable std::mutex mu_;
    std::condition_variable cv_;
    const std::string path_;
    nlohmann::json ledger_=nlohmann::json::object();
    struct Retry { int failures=0; long long after=0; };
    std::map<std::string,Retry> retries_;
    bool stop_ = false;
    std::thread thread_;
    long long marked_ = 0, progress_ = 0, failed_ = 0;
    YouTubeWatchTracker tracker_;
    std::map<std::string, ump::YouTubeAdapter::Tracking> tracking_;   // videoId -> its stats URLs (this viewing)

    static long long nowMs() {
        return std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now().time_since_epoch()).count();
    }
    static std::string clock(double sec) {
        const int s = static_cast<int>(sec);
        char buf[32];
        std::snprintf(buf, sizeof buf, "%d:%02d", s / 60, s % 60);
        return buf;
    }

    static long long wallMs() {
        return std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::system_clock::now().time_since_epoch()).count();
    }
    bool saveLocked() { return path_.empty() || ump::writeFileAtomic(path_,ledger_.dump()); }
    bool queueLocked(const YtWatchAction &a, long long at) {
        auto &pending=ledger_["pending"];
        if (!pending.is_object()) pending=nlohmann::json::object();
        const auto previous=pending.value(a.videoId,nlohmann::json::object());
        if (previous.value("at",0LL)>at) return true;
        const bool same=previous.value("cpn",std::string())==a.cpn;
        const bool mark=a.kind==YtWatchAction::Kind::Mark || (same && previous.value("mark",false));
        pending[a.videoId]={{"cpn",a.cpn},{"st",same?previous.value("st",a.st):a.st},{"et",a.et},{"at",at},{"mark",mark}};
        if (saveLocked()) return true;
        if (previous.empty()) pending.erase(a.videoId); else pending[a.videoId]=previous;
        return false;
    }
    void run() {
        std::unique_lock lock(mu_);
        while (!stop_) {
            for (const auto &a : tracker_.tick(nowMs())) queueLocked(a,wallMs());
            auto &pending=ledger_["pending"];
            if (!pending.is_object()) pending=nlohmann::json::object();
            std::string id;
            for (const auto &[v,row] : pending.items()) {
                if (retries_[v].after<=nowMs()) { id=v; break; }
            }
            if (id.empty()) { cv_.wait_for(lock,std::chrono::seconds(5)); continue; }
            const auto sent=pending.at(id);
            YtWatchAction a{sent.value("mark",false)?YtWatchAction::Kind::Mark:YtWatchAction::Kind::Progress,
                            id,sent.value("cpn",std::string()),sent.value("st",0.0),sent.value("et",0.0)};
            lock.unlock();
            bool ok=false;
            try { ok=perform(a); } catch (const std::exception &) { count(failed_); }
            lock.lock();
            if (ok) {
                auto &delivered=ledger_["delivered"];
                if (!delivered.is_object()) delivered=nlohmann::json::object();
                delivered[id]={{"at",sent.value("at",0LL)},{"et",a.et},{"cpn",a.cpn}};
                if (pending.value(id,nlohmann::json())==sent) pending.erase(id);
                else if (pending.contains(id) && pending[id].value("cpn",std::string())==a.cpn) pending[id]["mark"]=false;
                retries_.erase(id); saveLocked();
            } else {
                tracking_.erase(id);
                auto &retry=retries_[id];
                retry.failures=std::min(6,retry.failures+1);
                retry.after=nowMs()+std::min(300000LL,5000LL << (retry.failures-1));
            }
        }
    }

    bool perform(const YtWatchAction &a) {
        auto it = tracking_.find(a.videoId);
        if (it == tracking_.end()) {
            auto t = yt_.playbackTracking(a.videoId);
            if (!t) {
                count(failed_);
                std::cout << "youtube history: " << a.videoId << " - no stats URLs (" << static_cast<int>(t.error()) << ")" << std::endl;
                return false;
            }
            if (tracking_.size() > 16) tracking_.clear();
            it = tracking_.emplace(a.videoId, *t).first;
        }
        bool ok = true;
        if (a.kind == YtWatchAction::Kind::Mark) ok = static_cast<bool>(yt_.statsPing(it->second.playbackUrl, params(a, true)));
        ok = ok && static_cast<bool>(yt_.statsPing(it->second.watchtimeUrl, params(a, false)));
        if (!ok) { count(failed_); std::cout << "youtube history: " << a.videoId << " - ping failed" << std::endl; return false; }
        if (a.kind == YtWatchAction::Kind::Mark) {
            count(marked_);
            std::cout << "youtube history: " << a.videoId << " is in the account's history (at " << clock(a.et) << ")" << std::endl;
        } else {
            count(progress_);
            std::cout << "youtube history: " << a.videoId << " watched to " << clock(a.et) << std::endl;
        }
        return true;
    }
    void count(long long &n) { std::lock_guard<std::mutex> lk(mu_); ++n; }
};

} // namespace umpgw
