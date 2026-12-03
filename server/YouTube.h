#pragma once
// The gateway's YouTube tab (docs/25-youtube.md): /api/youtube/* over ump::YouTubeAdapter (InnerTube,
// client WEB), answers kept for a while and a request in flight shared, like /api/ytmusic/search.
//
//   GET /api/youtube/status                          {enabled, signedIn}
//   GET /api/youtube/continue                        «Продолжить просмотр»: {signedIn, items} — the history's unfinished videos, {watched: %}
//   GET /api/youtube/shelves                         the whole «YouTube» tab: {signedIn, rows: [{key, label, items, next}], failed}
//   GET /api/youtube/more?next=…                     the next page of any row
//   GET /api/youtube/search?q=…[&next=]              a page: videos, channels, playlists
//   GET /api/youtube/home[?next=]                    the account's home feed (signedIn:false and no sections without one)
//   GET /api/youtube/subs[?next=]                    the account's subscriptions feed (same)
//   GET /api/youtube/channel?id=UC…[&tab=videos|playlists][&next=]
//   GET /api/youtube/playlist?id=PL…[&next=]
//   GET /api/youtube/video?id=…                      details + related
//   GET /api/youtube/related?id=…                    {items}: the related videos alone
//   GET /api/youtube/comments?id=…[&next=…]          top-level comments and continuation
//
// A page is {title, subtitle, description, thumb, banner, channel, channelId, sections: [{title, items}],
// next, count}; an item {kind: video|channel|playlist, id, ref, title, channel, channelId, poster, meta,
// count, duration, length}. A video's ref is "ytv_<videoId>": the client plays it like the voice's clip,
// and /api/streams resolves it through yt-dlp then — nothing here ever starts yt-dlp, so browsing,
// however long, costs no resolve (the bot check of 16.10 came from resolves).
//
// A video's picture is handed out as plain-http JPEG (http://i.ytimg.com/vi/<id>/hqdefault.jpg): the TV loads
// it itself, without filling the gateway's never-expiring /api/img cache with every thumbnail seen. Avatars
// and banners stay https (their hosts refuse http).
#include "sources/YouTubeAdapter.h"

#include <httplib.h>
#include <nlohmann/json.hpp>

#include <algorithm>
#include <chrono>
#include <functional>
#include <future>
#include <map>
#include <set>
#include <vector>
#include <mutex>
#include <string>

namespace umpgw {

using YtJson = nlohmann::json;

inline std::string ytPicture(std::string u) {
    // A video's picture «hq720.jpg?sqp=…» is WebP whatever its name says, and the APK may have no WebP
    // decoder (the cards stayed blank on the desktop build). hqdefault.jpg is always a JPEG (480×360, the
    // 16:9 frame letterboxed inside — the cards crop it).
    for (const char *p : {"https://i.ytimg.com/vi/", "https://i.ytimg.com/vi_webp/", "https://i9.ytimg.com/vi/"}) {
        const std::string pre(p);
        if (u.rfind(pre, 0) != 0) continue;
        const std::size_t slash = u.find('/', pre.size());
        if (slash == std::string::npos) break;
        return "http://i.ytimg.com/vi/" + u.substr(pre.size(), slash - pre.size()) + "/hqdefault.jpg";
    }
    // Other video pictures (i1…i9.ytimg.com): plain http works there too. Avatars and banners
    // (yt3.googleusercontent.com, yt3.ggpht.com) answer http with 400 for many paths, so they stay https —
    // the APK has TLS (OpenSSL) and loads YouTube Music's covers from the same hosts.
    for (const char *h : {"https://i1.ytimg.com/", "https://i2.ytimg.com/", "https://i3.ytimg.com/", "https://i4.ytimg.com/"})
        if (u.rfind(h, 0) == 0) return "http://" + u.substr(8);
    return u;
}

inline std::string ytLength(int sec) {
    if (sec <= 0) return {};
    const int h = sec / 3600, m = (sec / 60) % 60, s = sec % 60;
    char buf[32];
    if (h > 0) std::snprintf(buf, sizeof buf, "%d:%02d:%02d", h, m, s);
    else std::snprintf(buf, sizeof buf, "%d:%02d", m, s);
    return buf;
}

inline YtJson ytItemJson(const ump::YtItem &i) {
    YtJson j = {{"kind", i.kindName()}, {"id", i.id}, {"ref", i.ref()}, {"title", i.title}};
    if (!i.channel.empty())   j["channel"] = i.channel;
    if (!i.channelId.empty()) j["channelId"] = i.channelId;
    if (!i.thumb.empty())     j["poster"] = ytPicture(i.thumb);
    if (!i.meta.empty())      j["meta"] = i.meta;
    if (!i.count.empty())     j["count"] = i.count;
    if (!i.playlistEntry.empty()) j["playlistEntry"] = i.playlistEntry;
    if (!i.channelThumb.empty()) j["channelThumb"] = ytPicture(i.channelThumb);
    if (i.durationSec > 0) { j["duration"] = i.durationSec; j["length"] = ytLength(i.durationSec); }
    if (i.watchedPct > 0)  j["watched"] = i.watchedPct;   // the account's red bar, percent
    return j;
}

inline YtJson ytPageJson(const ump::YtPage &p) {
    YtJson sections = YtJson::array();
    for (const auto &s : p.sections) {
        YtJson items = YtJson::array();
        for (const auto &i : s.items) items.push_back(ytItemJson(i));
        sections.push_back({{"title", s.title}, {"items", std::move(items)}});
    }
    YtJson j = {{"sections", std::move(sections)}, {"next", p.next}, {"count", p.itemCount()}};
    if (!p.title.empty())       j["title"] = p.title;
    if (!p.subtitle.empty())    j["subtitle"] = p.subtitle;
    if (!p.description.empty()) j["description"] = p.description;
    if (!p.thumb.empty())       j["thumb"] = ytPicture(p.thumb);
    if (!p.banner.empty())      j["banner"] = ytPicture(p.banner);
    if (!p.channel.empty())     j["channel"] = p.channel;
    if (!p.channelId.empty())   j["channelId"] = p.channelId;
    return j;
}

inline YtJson ytVideoJson(const ump::YtVideo &v) {
    YtJson related = YtJson::array();
    for (const auto &i : v.related) related.push_back(ytItemJson(i));
    return {{"id", v.id}, {"ref", "ytv_" + v.id}, {"title", v.title}, {"channel", v.channel}, {"channelId", v.channelId},
            {"channelThumb", ytPicture(v.channelThumb)}, {"subscribers", v.subscribers}, {"views", v.views},
            {"date", v.date}, {"description", v.description}, {"poster", ytPicture(v.thumb)},
            {"related", std::move(related)}, {"commentsToken", v.commentsToken}};
}

// Answers kept for `ttlMs` by key; a request in flight is shared by everyone asking the same. Failures
// are not kept. Bounded: past kMax entries the expired go first, then the oldest.
class YouTubeAnswers {
public:
    struct Answer { int status = 200; std::string error; YtJson body; };
    static constexpr std::size_t kMax = 400;

    Answer get(const std::string &key, long long ttlMs, const std::function<Answer()> &fetch) {
        std::promise<Answer> mine;
        std::shared_future<Answer> answer;
        bool doFetch = false;
        {
            std::lock_guard<std::mutex> lk(mu_);
            const long long now = nowMs();
            auto it = kept_.find(key);
            if (it != kept_.end() && now - it->second.atMs < std::min(ttlMs, it->second.ttlMs)) {
                answer = it->second.answer;
                ++hits_;
            } else {
                answer = mine.get_future().share();
                kept_[key] = Entry{now, ttlMs, answer};
                doFetch = true;
                ++misses_;
                prune(now);
            }
        }
        if (!doFetch) return answer.get();
        Answer a;
        try { a = fetch(); } catch (...) { a = {502, "youtube: request failed", YtJson()}; }
        mine.set_value(a);
        if (a.status != 200) { std::lock_guard<std::mutex> lk(mu_); kept_.erase(key); }
        return a;
    }
    YtJson stats() {
        std::lock_guard<std::mutex> lk(mu_);
        return {{"entries", kept_.size()}, {"hits", hits_}, {"misses", misses_}};
    }

private:
    struct Entry { long long atMs = 0; long long ttlMs = 0; std::shared_future<Answer> answer; };
    std::mutex mu_;
    std::map<std::string, Entry> kept_;
    long long hits_ = 0, misses_ = 0;

    static long long nowMs() {
        return std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now().time_since_epoch()).count();
    }
    void prune(long long now) {
        if (kept_.size() <= kMax) return;
        for (auto it = kept_.begin(); it != kept_.end();)
            it = (now - it->second.atMs >= it->second.ttlMs) ? kept_.erase(it) : std::next(it);
        while (kept_.size() > kMax) {
            auto oldest = kept_.begin();
            for (auto it = kept_.begin(); it != kept_.end(); ++it) if (it->second.atMs < oldest->second.atMs) oldest = it;
            kept_.erase(oldest);
        }
    }
};

inline int ytHttpStatus(ump::SourceError e) {
    switch (e) {
        case ump::SourceError::NotFound:    return 404;
        case ump::SourceError::RateLimited: return 429;
        case ump::SourceError::Unsupported: return 503;
        default:                            return 502;
    }
}
inline const char *ytErrorText(ump::SourceError e) {
    switch (e) {
        case ump::SourceError::NotFound:    return "YouTube: не найдено";
        case ump::SourceError::RateLimited: return "YouTube просит подождать";
        case ump::SourceError::Blocked:     return "YouTube не пустил";
        case ump::SourceError::Unsupported: return "YouTube выключен";
        default:                            return "YouTube не ответил";
    }
}

// How long each kind of answer is kept (ms).
struct YouTubeTtl {
    long long search = 10 * 60 * 1000LL;
    long long feed = 15 * 60 * 1000LL;       // home and subscriptions
    long long page = 30 * 60 * 1000LL;       // channel, playlist
    long long video = 30 * 60 * 1000LL;      // details + related
};

using YouTubeSend = std::function<void(httplib::Response &, const YtJson &, int)>;

// A channel's page as /api/youtube/channel keeps it, so the kids screen (docs/27, stage 6) and the grown-ups'
// channel page share one answer.
inline std::string ytChannelKey(const std::string &id, bool playlists, const std::string &next) {
    return std::string("channel\n") + (playlists ? "p\n" : "v\n") + id + "\n" + next;
}
inline YouTubeAnswers::Answer ytChannelAnswer(ump::YouTubeAdapter &yt, YouTubeAnswers &kept, const std::string &id,
                                              bool playlists, const std::string &next, long long ttlMs) {
    return kept.get(ytChannelKey(id, playlists, next), ttlMs, [&]() -> YouTubeAnswers::Answer {
        auto r = yt.channel(id, playlists ? ump::YouTubeAdapter::ChannelTab::Playlists : ump::YouTubeAdapter::ChannelTab::Videos, next);
        if (!r) return {ytHttpStatus(r.error()), ytErrorText(r.error()), YtJson()};
        return {200, std::string(), ytPageJson(*r)};
    });
}
// The newest videos of a channel — the first page of its «Видео» — as cards, at most `max`.
inline YtJson ytChannelVideos(const YtJson &page, std::size_t max) {
    YtJson out = YtJson::array();
    if (!page.is_object() || !page.contains("sections")) return out;
    for (const auto &sec : page["sections"])
        for (const auto &i : sec.value("items", YtJson::array()))
            if (out.size() < max && i.value("kind", std::string()) == "video") out.push_back(i);
    return out;
}

// ---- the «YouTube» tab in one answer (docs/25 «Вкладка») ------------------------------------------------
// «Продолжить просмотр»: a video counts as left unfinished between these percents of its length (under 3 % it was
// only opened, over 92 % only the credits are left), and a clip of under two minutes is not something to resume.
inline constexpr int kYtContinueFrom = 3, kYtContinueTo = 92, kYtContinueMinSec = 120;
inline YtJson ytContinueItems(const ump::YtPage &history) {
    YtJson list = YtJson::array();
    std::set<std::string> had;
    for (const auto &sec : history.sections)
        for (const auto &i : sec.items)
            if (i.kind == ump::YtItem::Kind::Video && i.watchedPct >= kYtContinueFrom && i.watchedPct <= kYtContinueTo &&
                i.durationSec >= kYtContinueMinSec && list.size() < 12 && had.insert(i.id).second)
                list.push_back(ytItemJson(i));
    return list;
}

// The account's shelves, asked of YouTube at once: «Новое в подписках», «Рекомендации», the channels,
// «Вы смотрели», «Смотреть позже», «Понравившиеся», the playlists, then the home feed's topics («Музыка»,
// «Видеоигры», «Новое для вас»…, up to maxTopics) and its own titled shelves. A topic leaves out what an
// earlier feed row (the recommendations, another topic) already shows — they overlap a lot. Rows {key, label, items, next}
// in that order; a row with nothing in it is left out, a row whose request failed too (its key goes to
// "failed"). `next` pages on through /api/youtube/more. Without subscriptions the channels row is the
// channels the account watches — its history, «Смотреть позже» and likes, most watched first.
inline YtJson ytShelves(ump::YouTubeAdapter &yt, int maxTopics = 8) {
    if (!yt.signedIn()) return {{"signedIn", false}, {"rows", YtJson::array()}};
    using PageR = ump::Result<ump::YtPage>;
    auto ask = [](auto fn) { return std::async(std::launch::async, fn); };
    auto fSubs = ask([&] { return yt.subscriptions(); });
    auto fHome = ask([&] { return yt.home(); });
    auto fChannels = ask([&] { return yt.subscribedChannels(); });
    auto fHistory = ask([&] { return yt.history(); });
    auto fLater = ask([&] { return yt.playlist(ump::YouTubeAdapter::kLaterId); });
    auto fLiked = ask([&] { return yt.playlist(ump::YouTubeAdapter::kLikedId); });
    auto fPlaylists = ask([&] { return yt.libraryPlaylists(); });

    PageR home = fHome.get();
    // The topics' own feeds, while the rest is still on its way. Live streams have no place here.
    std::vector<std::pair<std::string, std::future<PageR>>> topics;
    if (home)
        for (const auto &chip : home->chips) {
            if (static_cast<int>(topics.size()) >= maxTopics) break;
            if (chip.title == "Сейчас в эфире" || chip.title == "Трансляции" || chip.title == "Live") continue;
            const std::string token = chip.token;
            topics.emplace_back(chip.title, ask([&yt, token] { return yt.continuation(token); }));
        }

    YtJson rows = YtJson::array(), failed = YtJson::array();
    auto items = [](const ump::YtPage &p, bool videosOnly) {
        YtJson out = YtJson::array();
        for (const auto &sec : p.sections)
            for (const auto &i : sec.items)
                if (!videosOnly || i.kind == ump::YtItem::Kind::Video) out.push_back(ytItemJson(i));
        return out;
    };
    auto add = [&](const std::string &key, const std::string &label, YtJson list, const std::string &next) {
        if (!list.empty()) rows.push_back({{"key", key}, {"label", label}, {"items", std::move(list)}, {"next", next}});
    };
    auto page = [&](const char *key, const char *label, const PageR &r, bool videosOnly) {
        if (!r) { if (r.error() != ump::SourceError::NotFound) failed.push_back(key); return; }
        add(key, label, items(*r, videosOnly), r->next);
    };

    PageR subs = fSubs.get(), channels = fChannels.get(), history = fHistory.get(), later = fLater.get(),
          liked = fLiked.get(), playlists = fPlaylists.get();
    // «Продолжить просмотр» (the owner, 10.11.2026: «не показывается ролик, который только что смотрел, например на
    // телефоне… в обычном YouTube и даже в SmartTube это работает»): what the account left unfinished on any device,
    // newest first — the history's videos with the red bar between kContinueFrom and kContinueTo percent. The TV's
    // own plays are in that history too (YouTubeHistory.h). The client opens one at watched % of its length.
    if (history) add("continue", "Продолжить просмотр", ytContinueItems(*history), std::string());
    page("subs", "Новое в подписках", subs, true);
    std::set<std::string> fed;   // the videos the feed rows show so far
    if (home) {
        if (!home->sections.empty() && home->sections.front().title.empty()) {
            YtJson list = YtJson::array();
            for (const auto &i : home->sections.front().items) { fed.insert(i.id); list.push_back(ytItemJson(i)); }
            add("home", "Рекомендации", std::move(list), home->next);
        }
    } else {
        failed.push_back("home");
    }
    // The channels: the subscribed ones, or else the ones the account watches.
    YtJson chans = channels ? items(*channels, false) : YtJson::array();
    if (chans.empty()) {
        struct Seen { std::string name, thumb; int n = 0; std::size_t first = 0; };
        std::map<std::string, Seen> seen;
        std::size_t order = 0;
        for (const PageR *r : {&history, &later, &liked})
            if (*r)
                for (const auto &sec : (*r)->sections)
                    for (const auto &i : sec.items) {
                        if (i.kind != ump::YtItem::Kind::Video || !ump::YouTubeAdapter::validChannelId(i.channelId)) continue;
                        Seen &s = seen[i.channelId];
                        if (s.n++ == 0) { s.name = i.channel; s.first = order++; }
                        if (s.thumb.empty()) s.thumb = i.channelThumb;
                    }
        std::vector<std::pair<std::string, Seen>> list(seen.begin(), seen.end());
        std::stable_sort(list.begin(), list.end(), [](const auto &a, const auto &b) {
            return a.second.n != b.second.n ? a.second.n > b.second.n : a.second.first < b.second.first;
        });
        for (const auto &[id, s] : list) {
            if (chans.size() >= 24 || s.name.empty()) continue;
            ump::YtItem c;
            c.kind = ump::YtItem::Kind::Channel;
            c.id = id;
            c.title = s.name;
            c.thumb = s.thumb;
            chans.push_back(ytItemJson(c));
        }
        add("channels", "Ваши каналы", std::move(chans), std::string());
    } else {
        add("channels", "Подписки", std::move(chans), channels->next);
    }
    page("history", "Вы смотрели", history, true);
    page("later", "Смотреть позже", later, false);
    page("liked", "Понравившиеся", liked, false);
    if (playlists) {   // «Понравившиеся» and «Смотреть позже» are rows of their own already
        YtJson list = YtJson::array();
        for (const auto &sec : playlists->sections)
            for (const auto &i : sec.items)
                if (i.kind == ump::YtItem::Kind::Playlist && i.id != ump::YouTubeAdapter::kLikedId &&
                    i.id != ump::YouTubeAdapter::kLaterId)
                    list.push_back(ytItemJson(i));
        add("playlists", "Плейлисты", std::move(list), std::string());
    } else if (playlists.error() != ump::SourceError::NotFound) {
        failed.push_back("playlists");
    }
    int t = 0;
    for (auto &[title, f] : topics) {
        PageR r = f.get();
        const std::string key = "topic:" + std::to_string(t++);
        if (!r) { failed.push_back(key); continue; }
        YtJson list = YtJson::array();
        for (const auto &sec : r->sections)
            for (const auto &i : sec.items)
                if (i.kind == ump::YtItem::Kind::Video && fed.insert(i.id).second) list.push_back(ytItemJson(i));
        add(key, title, std::move(list), r->next);
    }
    if (home)
        for (std::size_t i = 1; i < home->sections.size(); ++i) {
            YtJson list = YtJson::array();
            for (const auto &it : home->sections[i].items) list.push_back(ytItemJson(it));
            add("home:" + std::to_string(i), home->sections[i].title, std::move(list), std::string());
        }
    return {{"signedIn", true}, {"rows", std::move(rows)}, {"failed", std::move(failed)}};
}

inline void registerYouTubeRoutes(httplib::Server &server, ump::YouTubeAdapter &yt, YouTubeAnswers &kept,
                                  YouTubeSend send, YouTubeTtl ttl = {}) {
    using Answer = YouTubeAnswers::Answer;
    auto param = [](const httplib::Request &req, const char *k) {
        return req.has_param(k) ? req.get_param_value(k) : std::string();
    };
    auto reply = [send](httplib::Response &res, const Answer &a) {
        if (a.status != 200) send(res, YtJson{{"error", a.error}}, a.status);
        else send(res, a.body, 200);
    };
    auto pageAnswer = [](const ump::Result<ump::YtPage> &r) -> Answer {
        if (!r) return {ytHttpStatus(r.error()), ytErrorText(r.error()), YtJson()};
        return {200, std::string(), ytPageJson(*r)};
    };
    auto off = [&yt, send](httplib::Response &res) {
        if (yt.enabled()) return false;
        send(res, YtJson{{"error", "YouTube выключен"}}, 503);
        return true;
    };

    server.Get("/api/youtube/status", [&yt, &kept, send](const httplib::Request &, httplib::Response &res) {
        send(res, YtJson{{"enabled", yt.enabled()}, {"signedIn", yt.enabled() && yt.signedIn()}, {"cache", kept.stats()}}, 200);
    });

    server.Get("/api/youtube/search", [=, &yt, &kept](const httplib::Request &req, httplib::Response &res) {
        if (off(res)) return;
        const std::string q = param(req, "q"), next = param(req, "next");
        if (q.empty() && next.empty()) { send(res, YtJson{{"error", "missing query param: q"}}, 400); return; }
        reply(res, kept.get("search\n" + q + "\n" + next, ttl.search, [&] { return pageAnswer(yt.search(q, next)); }));
    });

    // The feeds of the account. Without one: 200, signedIn false and nothing in it — the tab says so.
    auto feed = [=, &yt, &kept](const char *name, auto call) {
        return [=, &yt, &kept](const httplib::Request &req, httplib::Response &res) {
            if (off(res)) return;
            if (!yt.signedIn()) { send(res, YtJson{{"signedIn", false}, {"sections", YtJson::array()}, {"next", ""}, {"count", 0}}, 200); return; }
            const std::string next = param(req, "next");
            Answer a = kept.get(std::string(name) + "\n" + next, ttl.feed, [&] { return pageAnswer(call(yt, next)); });
            if (a.status == 200) a.body["signedIn"] = true;
            reply(res, a);
        };
    };
    server.Get("/api/youtube/home", feed("home", [](ump::YouTubeAdapter &y, const std::string &n) { return y.home(n); }));
    server.Get("/api/youtube/subs", feed("subs", [](ump::YouTubeAdapter &y, const std::string &n) { return y.subscriptions(n); }));

    server.Get("/api/youtube/channel", [=, &yt, &kept](const httplib::Request &req, httplib::Response &res) {
        if (off(res)) return;
        const std::string id = param(req, "id"), next = param(req, "next");
        const bool playlists = param(req, "tab") == "playlists";
        if (next.empty() && !ump::YouTubeAdapter::validChannelId(id)) { send(res, YtJson{{"error", "bad channel id"}}, 400); return; }
        reply(res, ytChannelAnswer(yt, kept, id, playlists, next, ttl.page));
    });

    // «Продолжить просмотр» alone, a minute old at most: one request (the history), asked each time the tab is
    // shown — the shelves are kept for a quarter of an hour, and a video left on the phone a minute ago must be here.
    server.Get("/api/youtube/continue", [=, &yt, &kept](const httplib::Request &, httplib::Response &res) {
        if (off(res)) return;
        reply(res, kept.get("continue", std::min(ttl.feed, 60 * 1000LL), [&]() -> Answer {
            if (!yt.signedIn()) return {200, std::string(), YtJson{{"signedIn", false}, {"items", YtJson::array()}}};
            auto h = yt.history();
            if (!h) return {502, "YouTube не ответил", YtJson()};
            return {200, std::string(), YtJson{{"signedIn", true}, {"items", ytContinueItems(*h)}}};
        }));
    });

    // The whole tab at once (ytShelves), kept like the feeds. Nothing at all came back: an error.
    server.Get("/api/youtube/shelves", [=, &yt, &kept](const httplib::Request &, httplib::Response &res) {
        if (off(res)) return;
        reply(res, kept.get("shelves", ttl.feed, [&]() -> Answer {
            YtJson j = ytShelves(yt);
            if (j.value("signedIn", false) && j["rows"].empty() && !j["failed"].empty())
                return {502, "YouTube не ответил", YtJson()};
            return {200, std::string(), std::move(j)};
        }));
    });

    // The next page of any row (a feed, a topic, «Вы смотрели», a playlist): its `next` token.
    server.Get("/api/youtube/more", [=, &yt, &kept](const httplib::Request &req, httplib::Response &res) {
        if (off(res)) return;
        const std::string next = param(req, "next");
        if (next.empty()) { send(res, YtJson{{"error", "missing query param: next"}}, 400); return; }
        reply(res, kept.get("more\n" + next, ttl.page, [&] { return pageAnswer(yt.continuation(next)); }));
    });

    server.Get("/api/youtube/playlist", [=, &yt, &kept](const httplib::Request &req, httplib::Response &res) {
        if (off(res)) return;
        const std::string id = param(req, "id"), next = param(req, "next");
        if (next.empty() && !ump::YouTubeAdapter::validPlaylistId(id)) { send(res, YtJson{{"error", "bad playlist id"}}, 400); return; }
        reply(res, kept.get("playlist\n" + id + "\n" + next, ttl.page, [&] { return pageAnswer(yt.playlist(id, next)); }));
    });

    auto videoAnswer = [=, &yt, &kept](const std::string &id) {
        return kept.get("video\n" + id, ttl.video, [&]() -> Answer {
            auto v = yt.video(id);
            if (!v) return {ytHttpStatus(v.error()), ytErrorText(v.error()), YtJson()};
            return {200, std::string(), ytVideoJson(*v)};
        });
    };
    server.Get("/api/youtube/video", [=, &yt](const httplib::Request &req, httplib::Response &res) {
        if (off(res)) return;
        const std::string id = param(req, "id");
        if (!ump::YouTubeAdapter::validVideoId(id)) { send(res, YtJson{{"error", "bad video id"}}, 400); return; }
        Answer a = videoAnswer(id);
        if (a.status == 200) a.body.erase("commentsToken");
        reply(res, a);
    });
    server.Get("/api/youtube/related", [=, &yt](const httplib::Request &req, httplib::Response &res) {
        if (off(res)) return;
        const std::string id = param(req, "id");
        if (!ump::YouTubeAdapter::validVideoId(id)) { send(res, YtJson{{"error", "bad video id"}}, 400); return; }
        Answer a = videoAnswer(id);
        if (a.status == 200) a.body = YtJson{{"items", a.body.value("related", YtJson::array())}};
        reply(res, a);
    });
    server.Get("/api/youtube/comments", [=, &yt, &kept](const httplib::Request &req, httplib::Response &res) {
        if (off(res)) return;
        const std::string id = param(req, "id"), next = param(req, "next");
        if (!ump::YouTubeAdapter::validVideoId(id) || next.size() > 4096) {
            send(res, YtJson{{"error", "bad comments query"}}, 400);
            return;
        }
        reply(res, kept.get("comments\n" + id + "\n" + next, ttl.search, [&]() -> Answer {
            std::string token = next;
            if (token.empty()) {
                Answer video = videoAnswer(id);
                if (video.status != 200) return video;
                token = video.body.value("commentsToken", std::string());
            }
            YtJson items = YtJson::array();
            if (token.empty()) return {200, {}, {{"items", std::move(items)}, {"next", ""}}};
            auto page = yt.comments(token);
            if (!page) return {ytHttpStatus(page.error()), ytErrorText(page.error()), YtJson()};
            for (const auto &comment : page->items)
                items.push_back({{"id", comment.id}, {"author", comment.author},
                                 {"text", comment.text}, {"published", comment.published}});
            return {200, {}, {{"items", std::move(items)}, {"next", page->next}}};
        }));
    });
}

} // namespace umpgw
