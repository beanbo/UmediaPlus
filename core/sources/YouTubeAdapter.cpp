#include "YouTubeAdapter.h"

#include <nlohmann/json.hpp>

#include <algorithm>
#include <cctype>
#include <set>
#include <unordered_map>

namespace ump {
namespace {

using json = nlohmann::json;

// WEB client identity (what www.youtube.com sends). InnerTube keeps answering an older version for a
// long time; bump it when YouTube stops.
constexpr const char *kClientName    = "WEB";
constexpr const char *kClientVersion = "2.20261016.01.00";
constexpr const char *kClientId      = "1";
constexpr const char *kUserAgent =
    "Mozilla/5.0 (Windows NT 10.0; Win64; x64) AppleWebKit/537.36 (KHTML, like Gecko) Chrome/141.0.0.0 Safari/537.36";
constexpr const char *kApiBase = "https://www.youtube.com/youtubei/v1/";
constexpr const char *kOrigin  = "https://www.youtube.com";

// --- guarded JSON navigation (never throws) -----------------------------------------------------
const json *obj(const json *n, const char *k) {
    if (n && n->is_object()) { auto it = n->find(k); if (it != n->end()) return &*it; }
    return nullptr;
}
const json *idx(const json *n, std::size_t i) {
    if (n && n->is_array() && i < n->size()) return &(*n)[i];
    return nullptr;
}
std::string str(const json *n) { return (n && n->is_string()) ? n->get<std::string>() : std::string(); }

std::string trimmed(std::string s) {
    const auto ws = [](unsigned char c) { return std::isspace(c) != 0; };
    while (!s.empty() && ws(static_cast<unsigned char>(s.back()))) s.pop_back();
    std::size_t i = 0;
    while (i < s.size() && ws(static_cast<unsigned char>(s[i]))) ++i;
    return s.substr(i);
}

std::string rawText(const json *t);
// A text node: {runs:[{text}]} / {simpleText} / {content} (the view models), without the spaces around it.
std::string text(const json *t) { return trimmed(rawText(t)); }
std::string rawText(const json *t) {
    if (!t) return {};
    if (t->is_string()) return t->get<std::string>();
    if (!t->is_object()) return {};
    if (const json *r = obj(t, "runs"); r && r->is_array()) {
        std::string out;
        for (const auto &run : *r) out += str(obj(&run, "text"));
        return out;
    }
    if (const json *s = obj(t, "simpleText")) return str(s);
    return str(obj(t, "content"));
}

std::string https(std::string u) {
    if (u.rfind("//", 0) == 0) u = "https:" + u;
    return u;
}

// The largest picture of a {thumbnails:[…]} or {sources:[…]} list (YouTube lists them smallest first).
std::string lastUrl(const json *list) {
    std::string best;
    if (list && list->is_array())
        for (const auto &t : *list) if (std::string u = str(obj(&t, "url")); !u.empty()) best = u;
    return https(best);
}
// …and the first such list anywhere under `node`.
std::string firstPicture(const json *node) {
    if (!node) return {};
    if (node->is_object()) {
        for (const char *k : {"thumbnails", "sources"})
            if (const json *l = obj(node, k); l && l->is_array() && !l->empty())
                if (std::string u = lastUrl(l); !u.empty()) return u;
        for (auto it = node->begin(); it != node->end(); ++it)
            if (std::string u = firstPicture(&it.value()); !u.empty()) return u;
    } else if (node->is_array()) {
        for (const auto &v : *node) if (std::string u = firstPicture(&v); !u.empty()) return u;
    }
    return {};
}

bool isTimeTok(const std::string &s) {
    if (s.empty()) return false;
    int colons = 0;
    for (char c : s) { if (c == ':') ++colons; else if (!std::isdigit(static_cast<unsigned char>(c))) return false; }
    return colons >= 1 && s.front() != ':' && s.back() != ':';
}
int parseTime(const std::string &s) {
    if (!isTimeTok(s)) return 0;
    int total = 0, cur = 0;
    for (char c : s) { if (c == ':') { total = total * 60 + cur; cur = 0; } else cur = cur * 10 + (c - '0'); }
    return total * 60 + cur;
}
bool hasDigit(const std::string &s) {
    return std::any_of(s.begin(), s.end(), [](char c) { return std::isdigit(static_cast<unsigned char>(c)) != 0; });
}

// First object carrying `key` anywhere under `root` (DFS).
const json *findFirst(const json *root, const char *key) {
    if (!root) return nullptr;
    if (root->is_object()) {
        if (auto it = root->find(key); it != root->end()) return &it.value();
        for (auto it = root->begin(); it != root->end(); ++it) if (const json *r = findFirst(&it.value(), key)) return r;
    } else if (root->is_array()) {
        for (const auto &v : *root) if (const json *r = findFirst(&v, key)) return r;
    }
    return nullptr;
}
// Every value of `key` under `root`, in document order.
void collectAll(const json *root, const char *key, std::vector<const json *> &out) {
    if (!root) return;
    if (root->is_object()) {
        for (auto it = root->begin(); it != root->end(); ++it) {
            if (it.key() == key) out.push_back(&it.value());
            else collectAll(&it.value(), key, out);
        }
    } else if (root->is_array()) {
        for (const auto &v : *root) collectAll(&v, key, out);
    }
}

// The first channel id ("UC…" browseId) under `node`.
std::string channelIdUnder(const json *node) {
    std::vector<const json *> ends;
    collectAll(node, "browseEndpoint", ends);
    for (const json *e : ends)
        if (std::string id = str(obj(e, "browseId")); YouTubeAdapter::validChannelId(id)) return id;
    return {};
}

std::string joinNonEmpty(const std::vector<std::string> &parts, const char *sep = " \xE2\x80\xA2 ") {
    std::string out;
    for (const auto &p : parts) {
        if (p.empty()) continue;
        if (!out.empty()) out += sep;
        out += p;
    }
    return out;
}

// --- one item per renderer ---------------------------------------------------------------------------
// Live now, upcoming, members only — a badge or overlay of the classic renderers says so.
bool classicUnplayable(const json &r) {
    if (obj(&r, "upcomingEventData")) return true;
    std::vector<const json *> styles;
    collectAll(obj(&r, "badges"), "style", styles);
    collectAll(obj(&r, "thumbnailOverlays"), "style", styles);
    for (const json *s : styles) {
        const std::string v = str(s);
        if (v.find("LIVE") != std::string::npos || v.find("UPCOMING") != std::string::npos ||
            v.find("MEMBERS_ONLY") != std::string::npos)
            return true;
    }
    return false;
}

// The red bar on a picture: how far the account has watched the video, on any of its devices (the history, the
// home feed, «Смотреть позже»). `key` is percentDurationWatched of the classic renderers' overlay or startPercent
// of the lockup's thumbnailOverlayProgressBarViewModel.
int watchedPercent(const json *under, const char *key) {
    std::vector<const json *> found;
    collectAll(under, key, found);
    for (const json *p : found)
        if (p && p->is_number()) return std::clamp(static_cast<int>(p->get<double>()), 0, 100);
    return 0;
}

// videoRenderer (search), compactVideoRenderer (old related), gridVideoRenderer, playlistVideoRenderer.
bool classicVideo(const json &r, YtItem &it) {
    it.kind = YtItem::Kind::Video;
    it.id = str(obj(&r, "videoId"));
    if (!YouTubeAdapter::validVideoId(it.id) || classicUnplayable(r)) return false;
    if (const json *p = obj(&r, "isPlayable"); p && p->is_boolean() && !p->get<bool>()) return false;
    it.title = text(obj(&r, "title"));
    const json *owner = obj(&r, "ownerText");
    if (!owner) owner = obj(&r, "shortBylineText");
    if (!owner) owner = obj(&r, "longBylineText");
    it.channel = text(owner);
    it.channelId = channelIdUnder(owner);
    it.thumb = lastUrl(obj(obj(&r, "thumbnail"), "thumbnails"));
    it.channelThumb = firstPicture(obj(&r, "channelThumbnailSupportedRenderers"));
    if (it.channelThumb.empty()) it.channelThumb = firstPicture(obj(&r, "channelThumbnail"));
    it.durationSec = parseTime(text(obj(&r, "lengthText")));
    if (it.durationSec == 0)
        if (std::string ls = str(obj(&r, "lengthSeconds")); !ls.empty() && std::all_of(ls.begin(), ls.end(), ::isdigit))
            it.durationSec = std::stoi(ls);
    std::string views = text(obj(&r, "shortViewCountText"));
    if (views.empty()) views = text(obj(&r, "viewCountText"));
    it.meta = joinNonEmpty({views, text(obj(&r, "publishedTimeText"))});
    it.watchedPct = watchedPercent(obj(&r, "thumbnailOverlays"), "percentDurationWatched");
    // A live stream has no length; neither has anything else that will not play as a file.
    return !it.title.empty() && it.durationSec > 0;
}

bool channelItem(const json &r, YtItem &it) {
    it.kind = YtItem::Kind::Channel;
    it.id = str(obj(&r, "channelId"));
    if (!YouTubeAdapter::validChannelId(it.id)) return false;
    it.title = text(obj(&r, "title"));
    it.thumb = lastUrl(obj(obj(&r, "thumbnail"), "thumbnails"));
    // The handle comes as subscriberCountText and the subscribers as videoCountText since handles were
    // introduced; the grid card has them the old way round. Both are shown, whatever they say.
    it.meta = joinNonEmpty({text(obj(&r, "subscriberCountText")), text(obj(&r, "videoCountText"))});
    return !it.title.empty();
}

bool classicPlaylist(const json &r, YtItem &it) {
    it.kind = YtItem::Kind::Playlist;
    it.id = str(obj(&r, "playlistId"));
    if (!YouTubeAdapter::validPlaylistId(it.id)) return false;
    it.title = text(obj(&r, "title"));
    const json *by = obj(&r, "shortBylineText");
    if (!by) by = obj(&r, "longBylineText");
    it.channel = text(by);
    it.channelId = channelIdUnder(by);
    it.thumb = firstPicture(obj(&r, "thumbnails"));
    if (it.thumb.empty()) it.thumb = firstPicture(obj(&r, "thumbnail"));
    std::string n = text(obj(&r, "videoCountText"));
    if (n.empty()) if (std::string c = str(obj(&r, "videoCount")); !c.empty()) n = c + " видео";
    it.count = n;
    return !it.title.empty();
}

// The words a playlist card's byline links to its channel besides the channel's name.
bool isTypeWord(const std::string &s) {
    return s == "Плейлист" || s == "Playlist" || s == "Курс" || s == "Course" || s == "Подкаст" || s == "Podcast" ||
           s == "Микс" || s == "Mix";
}

// lockupViewModel — the 2025+ card of the home feed, channel pages, playlists and «Похожие».
bool lockupItem(const json &r, YtItem &it) {
    const std::string type = str(obj(&r, "contentType"));
    const std::string id = str(obj(&r, "contentId"));
    const json *md = obj(obj(&r, "metadata"), "lockupMetadataViewModel");
    it.title = text(obj(md, "title"));
    it.thumb = firstPicture(obj(&r, "contentImage"));
    // badges on the picture: the length («4:23»), a playlist's size («229 видео»), LIVE
    std::vector<const json *> badges;
    collectAll(obj(&r, "contentImage"), "thumbnailBadgeViewModel", badges);
    bool live = false;
    for (const json *b : badges) {
        const std::string style = str(obj(b, "badgeStyle")), t = str(obj(b, "text"));
        if (style.find("LIVE") != std::string::npos || style.find("UPCOMING") != std::string::npos) live = true;
        if (int d = parseTime(t); d > 0) it.durationSec = d;
        else if (hasDigit(t) && it.count.empty()) it.count = t;
    }
    // The text rows under the title: [channel] / [views, date] — or one row of parts on a channel's own page.
    std::vector<std::vector<std::pair<std::string, std::string>>> rows;   // (text, channel id of that part)
    if (const json *mr = obj(obj(obj(md, "metadata"), "contentMetadataViewModel"), "metadataRows"); mr && mr->is_array())
        for (const auto &row : *mr) {
            std::vector<std::pair<std::string, std::string>> parts;
            if (const json *ps = obj(&row, "metadataParts"); ps && ps->is_array())
                for (const auto &p : *ps) {
                    std::string t = text(obj(&p, "text"));
                    if (t.empty()) t = text(obj(obj(obj(&p, "avatarStack"), "avatarStackViewModel"), "text"));
                    if (!t.empty()) parts.emplace_back(t, channelIdUnder(&p));
                }
            if (!parts.empty()) rows.push_back(std::move(parts));
        }
    it.channelId = channelIdUnder(md);
    it.channelThumb = firstPicture(obj(md, "image"));      // decoratedAvatarViewModel

    if (type == "LOCKUP_CONTENT_TYPE_VIDEO") {
        it.kind = YtItem::Kind::Video;
        it.id = id;
        if (!YouTubeAdapter::validVideoId(id) || live || it.durationSec == 0) return false;   // live / upcoming / premiere
        it.watchedPct = watchedPercent(obj(&r, "contentImage"), "startPercent");
        if (rows.size() >= 2) {
            std::vector<std::string> ch, rest;
            for (const auto &p : rows.front()) ch.push_back(p.first);
            it.channel = joinNonEmpty(ch, ", ");
            for (std::size_t i = 1; i < rows.size(); ++i) for (const auto &p : rows[i]) rest.push_back(p.first);
            it.meta = joinNonEmpty(rest);
        } else if (rows.size() == 1) {
            std::vector<std::string> rest;
            for (const auto &p : rows.front()) rest.push_back(p.first);
            it.meta = joinNonEmpty(rest);
        }
        return !it.title.empty();
    }
    if (type == "LOCKUP_CONTENT_TYPE_PLAYLIST" || type == "LOCKUP_CONTENT_TYPE_COURSE" ||
        type == "LOCKUP_CONTENT_TYPE_PODCAST") {
        it.kind = YtItem::Kind::Playlist;
        it.id = id;
        if (!YouTubeAdapter::validPlaylistId(id)) return false;   // a mix ("RD…") has no page of its own
        it.durationSec = 0;
        // The owner is the first part that links a channel — but «Плейлист» / «Курс» link it too, and the
        // other rows are «Посмотреть весь плейлист» or the first videos' titles: the card shows the count.
        for (const auto &row : rows)
            for (const auto &p : row)
                if (!p.second.empty() && it.channel.empty() && !isTypeWord(p.first)) it.channel = p.first;
        return !it.title.empty();
    }
    return false;   // a game, a post, a mix…
}

// The continuation token under a continuation item or a chip. continuationItemViewModel nests one
// continuationCommand in another: the inner one has the token.
std::string tokenUnder(const json *node) {
    std::vector<const json *> cmds;
    collectAll(node, "continuationCommand", cmds);
    for (std::size_t i = 0; i < cmds.size(); ++i) {
        if (std::string t = str(obj(cmds[i], "token")); !t.empty()) return t;
        collectAll(cmds[i], "continuationCommand", cmds);
    }
    return {};
}

// Subtrees that never hold a playable card of their own (or hold the wrong kind).
bool skipKey(const std::string &k) {
    return k == "adSlotRenderer" || k == "reelShelfRenderer" || k == "shortsLockupViewModel" ||
           k == "reelItemRenderer" || k == "miniGameCardViewModel" || k == "header" || k == "promotedSparklesWebRenderer" ||
           k == "searchPyvRenderer" || k == "promotedVideoRenderer" || k == "inFeedAdLayoutRenderer" ||
           k == "backgroundPromoRenderer" || k == "messageRenderer" || k == "feedNudgeRenderer" ||
           k == "endScreenVideoRenderer" || k == "endScreenPlaylistRenderer" || k == "aboutChannelRenderer";
}

struct Collector {
    std::vector<YtItem> items;
    std::set<std::string> seen;
    std::string next;
    void add(YtItem &&it, bool playlist = false) {
        const auto key = playlist ? it.playlistEntry : std::string(it.kindName()) + ":" + it.id;
        if (!key.empty() && !seen.insert(key).second) return;
        items.push_back(std::move(it));
    }
    // DFS for cards, in document order. `shelves` (when given) takes richShelfRenderer apart as its own
    // sections instead of folding them into the main list.
    void walk(const json *n, std::vector<YtSection> *shelves) {
        if (!n) return;
        if (n->is_array()) { for (const auto &v : *n) walk(&v, shelves); return; }
        if (!n->is_object()) return;
        for (auto it = n->begin(); it != n->end(); ++it) {
            const std::string &k = it.key();
            const json &v = it.value();
            if (skipKey(k)) continue;
            YtItem item;
            if (k == "videoRenderer" || k == "compactVideoRenderer" || k == "gridVideoRenderer" || k == "playlistVideoRenderer") {
                if (!classicVideo(v, item)) continue;
                const bool playlist = k == "playlistVideoRenderer";
                if (playlist) {
                    const auto *watch = obj(obj(&v, "navigationEndpoint"), "watchEndpoint");
                    auto setId = str(obj(&v, "setVideoId"));
                    if (setId.empty()) setId = str(obj(watch, "playlistSetVideoId"));
                    std::string position = text(obj(&v, "index"));
                    if (position.empty()) {
                        const auto *idx = obj(watch, "index");
                        if (idx && idx->is_number_integer()) position = std::to_string(idx->get<int>() + 1);
                    }
                    if (!setId.empty()) item.playlistEntry = "set:" + setId;
                    else if (!position.empty()) item.playlistEntry = "position:" + position;
                }
                add(std::move(item), playlist);
            } else if (k == "channelRenderer" || k == "gridChannelRenderer") {
                if (channelItem(v, item)) add(std::move(item));
            } else if (k == "playlistRenderer" || k == "gridPlaylistRenderer" || k == "compactPlaylistRenderer") {
                if (classicPlaylist(v, item)) add(std::move(item));
            } else if (k == "lockupViewModel") {
                if (lockupItem(v, item)) add(std::move(item));
            } else if (k == "continuationItemRenderer" || k == "continuationItemViewModel") {
                if (std::string t = tokenUnder(&v); !t.empty()) next = t;
            } else if (k == "richShelfRenderer" && shelves) {
                Collector sub;
                sub.seen = seen;
                sub.walk(obj(&v, "contents"), nullptr);
                if (!sub.items.empty()) {
                    for (const auto &x : sub.items) seen.insert(std::string(x.kindName()) + ":" + x.id);
                    shelves->push_back(YtSection{text(obj(&v, "title")), std::move(sub.items)});
                }
            } else {
                walk(&v, shelves);
            }
        }
    }
};

// Where a page keeps its cards: the selected tab of a browse page, the search's primary list, the
// watch page's sidebar, or (a continuation) the appended items.
const json *itemsRoot(const json &doc) {
    if (const json *tabs = obj(obj(obj(&doc, "contents"), "twoColumnBrowseResultsRenderer"), "tabs"); tabs && tabs->is_array()) {
        const json *chosen = nullptr;
        for (const auto &t : *tabs) {
            const json *tr = obj(&t, "tabRenderer");
            if (!tr) tr = obj(&t, "expandableTabRenderer");
            if (!tr || !obj(tr, "content")) continue;
            if (!chosen) chosen = obj(tr, "content");
            if (const json *sel = obj(tr, "selected"); sel && sel->is_boolean() && sel->get<bool>()) { chosen = obj(tr, "content"); break; }
        }
        if (chosen) return chosen;
    }
    if (const json *p = obj(obj(obj(&doc, "contents"), "twoColumnSearchResultsRenderer"), "primaryContents")) return p;
    if (const json *s = obj(obj(obj(&doc, "contents"), "twoColumnWatchNextResults"), "secondaryResults")) return s;
    for (const char *k : {"onResponseReceivedActions", "onResponseReceivedEndpoints", "onResponseReceivedCommands"})
        if (const json *a = obj(&doc, k)) return a;
    return obj(&doc, "contents");
}

// The rows of a pageHeaderViewModel's metadata, as text («@tseries • 316 млн подписчиков • 27 тыс. видео»).
std::string headerRows(const json *phv, std::string *channel, std::string *channelId) {
    std::vector<std::string> parts;
    if (const json *mr = obj(obj(obj(phv, "metadata"), "contentMetadataViewModel"), "metadataRows"); mr && mr->is_array())
        for (const auto &row : *mr)
            if (const json *ps = obj(&row, "metadataParts"); ps && ps->is_array())
                for (const auto &p : *ps) {
                    if (const json *av = obj(obj(&p, "avatarStack"), "avatarStackViewModel")) {   // a playlist's owner
                        if (channel && channel->empty()) { *channel = text(obj(av, "text")); *channelId = channelIdUnder(av); }
                        continue;
                    }
                    if (std::string t = text(obj(&p, "text")); !t.empty()) parts.push_back(t);
                }
    return joinNonEmpty(parts);
}

} // namespace

// --- YtItem / YtPage -------------------------------------------------------------------------------------

std::string YtItem::ref() const {
    switch (kind) {
        case Kind::Video:    return "ytv_" + id;
        case Kind::Channel:  return "ytc_" + id;
        case Kind::Playlist: return "ytp_" + id;
    }
    return id;
}
const char *YtItem::kindName() const {
    switch (kind) {
        case Kind::Video:    return "video";
        case Kind::Channel:  return "channel";
        case Kind::Playlist: return "playlist";
    }
    return "video";
}
std::size_t YtPage::itemCount() const {
    std::size_t n = 0;
    for (const auto &s : sections) n += s.items.size();
    return n;
}

// --- ids ------------------------------------------------------------------------------------------------

namespace {
bool idChars(const std::string &s) {
    return std::all_of(s.begin(), s.end(), [](char c) {
        return std::isalnum(static_cast<unsigned char>(c)) != 0 || c == '_' || c == '-';
    });
}
} // namespace

bool YouTubeAdapter::validVideoId(const std::string &id) { return id.size() == 11 && idChars(id); }
bool YouTubeAdapter::validChannelId(const std::string &id) { return id.size() == 24 && id.rfind("UC", 0) == 0 && idChars(id); }
bool YouTubeAdapter::validPlaylistId(const std::string &id) {
    return id.size() >= 2 && id.size() <= 64 && idChars(id) && id.rfind("RD", 0) != 0;
}

const char *YouTubeAdapter::kChannelVideosParams    = "EgZ2aWRlb3PyBgQKAjoA";
const char *YouTubeAdapter::kChannelPlaylistsParams = "EglwbGF5bGlzdHPyBgQKAkIA";

// --- parsers ---------------------------------------------------------------------------------------------

YtPage YouTubeAdapter::parsePage(const std::string &body) {
    YtPage page;
    const json doc = json::parse(body, nullptr, false);
    if (doc.is_discarded() || !doc.is_object()) return page;

    Collector c;
    std::vector<YtSection> shelves;
    c.walk(itemsRoot(doc), &shelves);
    if (!c.items.empty()) page.sections.push_back(YtSection{std::string(), std::move(c.items)});
    for (auto &s : shelves) page.sections.push_back(std::move(s));
    page.next = c.next;

    // The home feed's topics: the chips over the grid, each with the token of its own feed.
    std::vector<const json *> chips;
    collectAll(&doc, "chipCloudChipRenderer", chips);
    collectAll(&doc, "chipViewModel", chips);
    for (const json *ch : chips) {
        if (const json *sel = obj(ch, "isSelected"); sel && sel->is_boolean() && sel->get<bool>()) continue;
        YtChip chip{text(obj(ch, "text")), tokenUnder(ch)};
        if (chip.title.empty()) chip.title = text(obj(ch, "title"));
        if (chip.title.empty() || chip.token.empty()) continue;
        if (std::none_of(page.chips.begin(), page.chips.end(), [&](const YtChip &c) { return c.title == chip.title; }))
            page.chips.push_back(std::move(chip));
    }

    // The page's own header: a channel (channelMetadataRenderer + pageHeaderViewModel) or a playlist
    // (playlistMetadataRenderer + pageHeaderViewModel; playlistHeaderRenderer on older answers).
    const json *phv = obj(obj(obj(obj(&doc, "header"), "pageHeaderRenderer"), "content"), "pageHeaderViewModel");
    if (const json *cm = obj(obj(&doc, "metadata"), "channelMetadataRenderer")) {
        page.title = str(obj(cm, "title"));
        page.description = str(obj(cm, "description"));
        page.thumb = lastUrl(obj(obj(cm, "avatar"), "thumbnails"));
        page.channelId = str(obj(cm, "externalId"));
        page.channel = page.title;
        page.subtitle = headerRows(phv, nullptr, nullptr);
        page.banner = firstPicture(obj(phv, "banner"));
    } else if (const json *pm = obj(obj(&doc, "metadata"), "playlistMetadataRenderer")) {
        page.title = str(obj(pm, "title"));
        page.description = str(obj(pm, "description"));
        page.subtitle = headerRows(phv, &page.channel, &page.channelId);
        page.thumb = firstPicture(obj(phv, "heroImage"));
        if (const json *ph = obj(obj(&doc, "header"), "playlistHeaderRenderer")) {
            if (page.channel.empty()) { page.channel = text(obj(ph, "ownerText")); page.channelId = channelIdUnder(obj(ph, "ownerText")); }
            if (page.subtitle.empty()) page.subtitle = joinNonEmpty({text(obj(ph, "numVideosText")), text(obj(ph, "viewCountText"))});
            if (page.thumb.empty()) page.thumb = firstPicture(obj(ph, "playlistHeaderBanner"));
        }
    }
    return page;
}

YtVideo YouTubeAdapter::parseVideo(const std::string &body, const std::string &videoId) {
    YtVideo v;
    v.id = videoId;
    v.thumb = "https://i.ytimg.com/vi/" + videoId + "/hqdefault.jpg";
    const json doc = json::parse(body, nullptr, false);
    if (doc.is_discarded() || !doc.is_object()) return v;
    const json *results = obj(obj(obj(obj(&doc, "contents"), "twoColumnWatchNextResults"), "results"), "results");
    const json *primary = findFirst(results, "videoPrimaryInfoRenderer");
    const json *secondary = findFirst(results, "videoSecondaryInfoRenderer");
    v.title = text(obj(primary, "title"));
    const json *vc = obj(obj(primary, "viewCount"), "videoViewCountRenderer");
    v.views = text(obj(vc, "viewCount"));
    if (v.views.empty()) v.views = text(obj(vc, "shortViewCount"));
    v.date = text(obj(primary, "dateText"));
    if (v.date.empty()) v.date = text(obj(primary, "relativeDateText"));
    const json *owner = obj(obj(secondary, "owner"), "videoOwnerRenderer");
    v.channel = text(obj(owner, "title"));
    v.channelId = channelIdUnder(owner);
    v.channelThumb = lastUrl(obj(obj(owner, "thumbnail"), "thumbnails"));
    v.subscribers = text(obj(owner, "subscriberCountText"));
    v.description = text(obj(secondary, "attributedDescription"));
    if (v.description.empty()) v.description = text(obj(secondary, "description"));

    Collector c;
    c.seen.insert("video:" + videoId);   // the video itself is not «similar»
    c.walk(obj(obj(obj(&doc, "contents"), "twoColumnWatchNextResults"), "secondaryResults"), nullptr);
    v.related = std::move(c.items);

    const auto commentToken = [](const json *section) {
        return tokenUnder(findFirst(section, "continuationItemRenderer"));
    };
    std::vector<const json *> panels;
    collectAll(obj(&doc, "engagementPanels"), "engagementPanelSectionListRenderer", panels);
    for (const json *panel : panels) {
        if (str(obj(panel, "panelIdentifier")) != "engagement-panel-comments-section") continue;
        v.commentsToken = commentToken(obj(panel, "content"));
        if (!v.commentsToken.empty()) break;
    }
    if (v.commentsToken.empty()) {
        std::vector<const json *> sections;
        collectAll(results, "itemSectionRenderer", sections);
        for (const json *section : sections) {
            if (str(obj(section, "sectionIdentifier")) != "comment-item-section") continue;
            v.commentsToken = commentToken(obj(section, "contents"));
            if (!v.commentsToken.empty()) break;
        }
    }
    return v;
}

YtComments YouTubeAdapter::parseComments(const std::string &body) {
    YtComments page;
    const json doc = json::parse(body, nullptr, false);
    if (!doc.is_object()) return page;

    // The watch-next response lists threads in display order, but stores their actual content in entities.
    const json *mutations = obj(obj(obj(&doc, "frameworkUpdates"), "entityBatchUpdate"), "mutations");
    std::unordered_map<std::string, const json *> entities;
    if (mutations && mutations->is_array()) {
        for (const auto &mutation : *mutations) {
            if (const json *entity = obj(obj(&mutation, "payload"), "commentEntityPayload")) {
                std::string key = str(obj(entity, "key"));
                if (key.empty()) key = str(obj(&mutation, "entityKey"));
                if (!key.empty()) entities.emplace(std::move(key), entity);
            }
        }
    }

    std::set<std::string> seen;
    const auto appendItems = [&](const json *items) {
        if (!items || !items->is_array()) return;
        for (const auto &item : *items) {
            if (const json *more = obj(&item, "continuationItemRenderer")) {
                page.next = tokenUnder(more);  // only the section's continuation, never a thread's replies
                continue;
            }
            const json *thread = obj(&item, "commentThreadRenderer");
            if (!thread) continue;
            const json *view = obj(thread, "commentViewModel");
            if (const json *wrapped = obj(view, "commentViewModel")) view = wrapped;
            YtComment comment;
            const auto entity = entities.find(str(obj(view, "commentKey")));
            if (entity != entities.end()) {
                const json *props = obj(entity->second, "properties");
                comment.id = str(obj(props, "commentId"));
                comment.author = text(obj(obj(entity->second, "author"), "displayName"));
                comment.text = text(obj(props, "content"));
                comment.published = text(obj(props, "publishedTime"));
            } else if (const json *legacy = obj(obj(thread, "comment"), "commentRenderer")) {
                comment.id = str(obj(legacy, "commentId"));
                comment.author = text(obj(legacy, "authorText"));
                comment.text = text(obj(legacy, "contentText"));
                comment.published = text(obj(legacy, "publishedTimeText"));
            }
            if (!comment.id.empty() && !comment.text.empty() && seen.insert(comment.id).second)
                page.items.push_back(std::move(comment));
        }
    };
    for (const char *key : {"reloadContinuationItemsCommand", "appendContinuationItemsAction"}) {
        std::vector<const json *> commands;
        collectAll(&doc, key, commands);
        for (const json *command : commands) {
            const std::string target = str(obj(command, "targetId"));
            if (target == "engagement-panel-comments-section" || target == "comments-section")
                appendItems(obj(command, "continuationItems"));
        }
    }
    if (page.items.empty())
        appendItems(obj(obj(obj(&doc, "continuationContents"), "itemSectionContinuation"), "contents"));
    return page;
}

// --- requests -------------------------------------------------------------------------------------------

YouTubeAdapter::YouTubeAdapter(IHttpClient &http, bool enabled, std::string gl, std::string hl)
    : http_(http), enabled_(enabled), gl_(std::move(gl)), hl_(std::move(hl)) {}

Result<std::string> YouTubeAdapter::post(const std::string &endpoint, const std::string &extraJson) {
    if (!enabled_) return SourceError::Unsupported;
    std::string body = "{\"context\":{\"client\":{\"clientName\":\"" + std::string(kClientName) +
                       "\",\"clientVersion\":\"" + kClientVersion + "\",\"gl\":\"" + gl_ +
                       "\",\"hl\":\"" + hl_ + "\"}}";
    if (!extraJson.empty()) { body += ","; body += extraJson; }
    body += "}";
    HttpHeaders headers = {
        {"Content-Type", "application/json"},
        {"User-Agent", kUserAgent},
        {"X-YouTube-Client-Name", kClientId},
        {"X-YouTube-Client-Version", kClientVersion},
        {"Origin", kOrigin},
        {"X-Origin", kOrigin},
        {"Referer", std::string(kOrigin) + "/"},
        {"Accept-Language", hl_ + "-" + gl_ + "," + hl_ + ";q=0.9"},
    };
    if (auth_)
        for (auto &[k, v] : auth_()) headers[k] = std::move(v);
    auto resp = http_.post(std::string(kApiBase) + endpoint + "?prettyPrint=false", body, "application/json", headers);
    if (!resp) return resp.error();
    if (resp->status == 401 || resp->status == 403) return SourceError::Blocked;
    if (resp->status == 404) return SourceError::NotFound;
    if (resp->status == 429 || resp->status == 503) return SourceError::RateLimited;
    if (resp->status < 200 || resp->status >= 300) return SourceError::Network;
    return resp->body;
}

Result<YtPage> YouTubeAdapter::browse(const std::string &browseId, const std::string &params, const std::string &next) {
    std::string extra;
    if (!next.empty()) {
        extra = "\"continuation\":" + json(next).dump();
    } else {
        extra = "\"browseId\":" + json(browseId).dump();
        if (!params.empty()) extra += ",\"params\":" + json(params).dump();
    }
    auto body = post("browse", extra);
    if (!body) return body.error();
    return parsePage(*body);
}

Result<YtPage> YouTubeAdapter::search(const std::string &query, const std::string &next) {
    if (query.empty() && next.empty()) return SourceError::NotFound;
    auto body = post("search", next.empty() ? "\"query\":" + json(query).dump()
                                            : "\"continuation\":" + json(next).dump());
    if (!body) return body.error();
    return parsePage(*body);
}

Result<YtPage> YouTubeAdapter::home(const std::string &next) {
    if (!signedIn()) return SourceError::Unsupported;   // anonymous: YouTube shows «start watching», no feed
    return browse("FEwhat_to_watch", {}, next);
}

Result<YtPage> YouTubeAdapter::subscriptions(const std::string &next) {
    if (!signedIn()) return SourceError::Unsupported;
    auto page = browse("FEsubscriptions", {}, next);
    // With no subscriptions YouTube answers with a grid of suggested channels: that is not the feed.
    if (page)
        for (auto &s : page->sections)
            s.items.erase(std::remove_if(s.items.begin(), s.items.end(),
                                         [](const YtItem &i) { return i.kind != YtItem::Kind::Video; }),
                          s.items.end());
    if (page)
        page->sections.erase(std::remove_if(page->sections.begin(), page->sections.end(),
                                            [](const YtSection &s) { return s.items.empty(); }),
                             page->sections.end());
    return page;
}

Result<YtPage> YouTubeAdapter::channel(const std::string &channelId, ChannelTab tab, const std::string &next) {
    if (next.empty() && !validChannelId(channelId)) return SourceError::NotFound;
    return browse(channelId, tab == ChannelTab::Playlists ? kChannelPlaylistsParams : kChannelVideosParams, next);
}

Result<YtPage> YouTubeAdapter::playlist(const std::string &playlistId, const std::string &next) {
    if (next.empty() && !validPlaylistId(playlistId)) return SourceError::NotFound;
    return browse("VL" + playlistId, {}, next);
}

Result<YtPage> YouTubeAdapter::continuation(const std::string &next) {
    if (next.empty()) return SourceError::NotFound;
    return browse({}, {}, next);
}

Result<YtPage> YouTubeAdapter::history(const std::string &next) {
    if (!signedIn()) return SourceError::Unsupported;
    return browse("FEhistory", {}, next);
}

Result<YtPage> YouTubeAdapter::libraryPlaylists() {
    if (!signedIn()) return SourceError::Unsupported;
    return browse("FEplaylist_aggregation", {}, {});
}

Result<YtPage> YouTubeAdapter::subscribedChannels() {
    if (!signedIn()) return SourceError::Unsupported;
    auto page = browse("FEchannels", {}, {});
    if (page)   // only channels: a page with none suggests videos instead
        for (auto &sec : page->sections)
            sec.items.erase(std::remove_if(sec.items.begin(), sec.items.end(),
                                           [](const YtItem &i) { return i.kind != YtItem::Kind::Channel; }),
                            sec.items.end());
    return page;
}

Result<YouTubeAdapter::Tracking> YouTubeAdapter::playbackTracking(const std::string &videoId) {
    if (!validVideoId(videoId)) return SourceError::NotFound;
    if (!signedIn()) return SourceError::Unsupported;
    auto body = post("player", "\"videoId\":" + json(videoId).dump() + ",\"contentCheckOk\":true,\"racyCheckOk\":true");
    if (!body) return body.error();
    const json doc = json::parse(*body, nullptr, false);
    const json *pt = obj(&doc, "playbackTracking");
    Tracking t;
    t.playbackUrl = str(obj(obj(pt, "videostatsPlaybackUrl"), "baseUrl"));
    t.watchtimeUrl = str(obj(obj(pt, "videostatsWatchtimeUrl"), "baseUrl"));
    const std::string len = str(obj(obj(&doc, "videoDetails"), "lengthSeconds"));
    if (!len.empty() && std::all_of(len.begin(), len.end(), ::isdigit) && len.size() < 9) t.lengthSec = std::stoi(len);
    if (t.playbackUrl.empty() || t.watchtimeUrl.empty()) return SourceError::NotFound;
    return t;
}

namespace {
std::string pctEncode(const std::string &v) {
    static const char *hex = "0123456789ABCDEF";
    std::string out;
    for (unsigned char c : v) {
        if (std::isalnum(c) || c == '-' || c == '_' || c == '.' || c == '~') out += static_cast<char>(c);
        else { out += '%'; out += hex[c >> 4]; out += hex[c & 15]; }
    }
    return out;
}
} // namespace

std::string YouTubeAdapter::withQuery(const std::string &url, const QueryParams &params) {
    const std::size_t q = url.find('?');
    const std::string base = q == std::string::npos ? url : url.substr(0, q);
    std::vector<std::string> parts;   // "key=value", as the URL had them (already encoded)
    if (q != std::string::npos) {
        std::string query = url.substr(q + 1);
        for (std::size_t from = 0; from <= query.size();) {
            const std::size_t amp = query.find('&', from);
            const std::string part = query.substr(from, amp == std::string::npos ? std::string::npos : amp - from);
            if (!part.empty()) parts.push_back(part);
            if (amp == std::string::npos) break;
            from = amp + 1;
        }
    }
    for (const auto &[k, v] : params) {
        parts.erase(std::remove_if(parts.begin(), parts.end(), [&](const std::string &p) {
                        return p.compare(0, k.size(), k) == 0 && (p.size() == k.size() || p[k.size()] == '=');
                    }), parts.end());
        parts.push_back(pctEncode(k) + "=" + pctEncode(v));
    }
    std::string out = base;
    for (std::size_t i = 0; i < parts.size(); ++i) out += (i ? "&" : "?") + parts[i];
    return out;
}

Result<int> YouTubeAdapter::statsPing(const std::string &url, const QueryParams &params) {
    if (!enabled_) return SourceError::Unsupported;
    if (url.rfind("https://s.youtube.com/", 0) != 0 && url.rfind("https://www.youtube.com/", 0) != 0) return SourceError::Unsupported;
    if (!signedIn()) return SourceError::Unsupported;
    HttpHeaders headers = {{"User-Agent", kUserAgent}, {"Origin", kOrigin}, {"Referer", std::string(kOrigin) + "/"}};
    for (auto &[k, v] : auth_()) headers[k] = std::move(v);
    auto resp = http_.get(withQuery(url, params), headers);
    if (!resp) return resp.error();
    if (resp->status < 200 || resp->status >= 300) return resp->status == 429 ? SourceError::RateLimited : SourceError::Network;
    return resp->status;
}

Result<YtVideo> YouTubeAdapter::video(const std::string &videoId) {
    if (!validVideoId(videoId)) return SourceError::NotFound;
    auto body = post("next", "\"videoId\":" + json(videoId).dump());
    if (!body) return body.error();
    YtVideo v = parseVideo(*body, videoId);
    if (v.title.empty() && v.related.empty()) return SourceError::NotFound;
    return v;
}

Result<YtComments> YouTubeAdapter::comments(const std::string &token) {
    auto body = post("next", "\"continuation\":" + json(token).dump());
    if (!body) return body.error();
    return parseComments(*body);
}

} // namespace ump
