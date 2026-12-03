#pragma once
// THE YOUTUBE MUSIC SHELF, REFRESHED ON ITS OWN. buildUmediaCatalog projects the YouTube Music home feed
// into the catalog — `ytm_*` album/playlist cards (a "series" whose tracks are the episodes) and the
// «YouTube Music» shelf the TV's «Музыка» tab is made of — but that build runs about once a week: the
// umedia crawl inside it rate-limits, so the catalog cache is kept for a week (UMP_CATALOG_MAX_AGE_H).
// The shelf thus showed a home feed up to a week old, and an InnerTube failure during that one build
// left the shelf, and the tab, empty for the week (docs/24).
//
// So the gateway refetches just this shelf (InnerTube only, never umedia) once a day, and sooner while
// the published catalog has none, and splices it into the snapshot it is serving. The splice lives here,
// pure, so it can be tested:
//   * every previous `ytm_*` title and episode tree goes, and the fresh cards come in;
//   * a fresh album whose track list came back empty (its one browse call failed, say) keeps the card it
//     had — the published title and tree — or is left out if it is new: a card that opens onto nothing
//     is worse than no card;
//   * the «YouTube Music» row gets the fresh order (inserted where the build puts it when the published
//     catalog has none); any other row loses the `ytm_*` ids that are gone and gains none — audio stays
//     out of the video shelves anyway (HomeFeed.h, isAudioSource);
//   * everything else — the other titles, rows and episode trees — is left exactly as it was.
// A fresh shelf with no usable card splices nothing: the caller keeps the published shelf.
//
// SIGNED IN (docs/24 «Личная музыка»), the gateway publishes the «Музыка» tab's own shelves next to that
// row: the catalog's "musicRows" ([{key, title, items, tracks?}] — the liked songs, the account's
// playlists, its radio, the personal home feed shelf by shelf). They live outside homeRows on purpose:
// /api/catalog recomposes homeRows per viewer (HomeFeed.h) and keeps only the library rows, and an older
// TV would put every one of them on «Главная». The splice treats them like the row: a card on any of them
// is a fresh card, the rows are replaced whole, and an anonymous shelf (no musicRows) takes them away.
#include <cctype>
#include <cstddef>
#include <set>
#include <string>
#include <utility>
#include <vector>

#include <nlohmann/json.hpp>

namespace umpgw {

inline constexpr const char *kYtmRowKey = "ytmusic";
inline constexpr const char *kYtmRowTitle = "YouTube Music";

// Every YouTube Music card id: ytm_album_<browseId>, ytm_pl_<browseId>, ytm_song_<videoId>.
inline bool isYtmId(const std::string &id) { return id.rfind("ytm_", 0) == 0; }

// One shelf of the «Музыка» tab. `tracks`: the shelf is ONE list of songs (the liked songs, a shelf of
// quick picks) — the tab shows that card and then its tracks as cards of their own, each starting the list
// at that track.
struct YtmRow {
    std::string key, title;
    std::vector<std::string> items;
    bool tracks = false;
};

// The home feed as buildUmediaCatalog projects it: the cards by id, their episode trees, shelf order —
// and, signed in, the «Музыка» tab's shelves.
struct YtmShelf {
    nlohmann::json titles = nlohmann::json::object();
    nlohmann::json episodes = nlohmann::json::object();
    std::vector<std::string> order;      // the «YouTube Music» row of homeRows
    std::vector<YtmRow> musicRows;       // the catalog's "musicRows"; none = anonymous
};

struct YtmSplice {
    nlohmann::json catalog;   // the spliced catalog; null when nothing was spliced
    int cards = 0;            // on the new shelves (the row and the musicRows), each card once
    int added = 0;            // of them, not in the published catalog before
    int kept = 0;             // of them, carried over as published: their fresh track list was empty
    int dropped = 0;          // fresh cards left out: new, and no tracks
    int removed = 0;          // published ytm_* titles that are gone
    bool ok() const { return !catalog.is_null(); }
};

// YouTube's English shelf titles (the adapter asks with hl=en, which the cards' "Album • …" subtitles rely
// on) the way the Russian site names them. Anything else — a genre ("Phonk"), an artist's name, a seasonal
// shelf — is kept as YouTube wrote it.
inline std::string ytmShelfTitleRu(const std::string &en) {
    static const std::pair<const char *, const char *> kExact[] = {
        {"Quick picks", "Быстрый выбор"},
        {"Listen again", "Слушать снова"},
        {"Keep listening", "Продолжить прослушивание"},
        {"Mixed for you", "Миксы для вас"},
        {"Your daily discover", "Открытия дня"},
        {"Albums for you", "Альбомы для вас"},
        {"Recommended albums", "Рекомендуемые альбомы"},
        {"Recommended playlists", "Рекомендуемые плейлисты"},
        {"Featured playlists for you", "Подборки для вас"},
        {"From the community", "Плейлисты от слушателей"},
        {"From your library", "Из вашей медиатеки"},
        {"Forgotten favorites", "Забытые любимые"},
        {"New releases", "Новые релизы"},
        {"Trending songs for you", "Популярное для вас"},
        {"Trending", "В тренде"},
        {"Charts", "Чарты"},
        {"Today's hits", "Хиты сегодня"},
        {"Music videos for you", "Клипы для вас"},
        {"Recommended music videos", "Рекомендуемые клипы"},
        {"Covers and remixes", "Каверы и ремиксы"},
        {"Long listens", "Для долгого прослушивания"},
        {"Live performances", "Живые выступления"},
        {"Popular gaming playlists", "Музыка для игр"},
        {"The sound of autumn", "Звуки осени"},
        {"The sound of winter", "Звуки зимы"},
        {"The sound of spring", "Звуки весны"},
        {"The sound of summer", "Звуки лета"},
        {"Moods & moments", "Настроения"},
        {"Workout", "Для тренировки"},
        {"Relax", "Для отдыха"},
        {"Energize", "Заряд энергии"},
        {"Focus", "Для концентрации"},
        {"Sleep", "Для сна"},
    };
    for (const auto &[e, r] : kExact) if (en == e) return r;
    static const std::pair<const char *, const char *> kPrefix[] = {
        {"Similar to ", "Похоже на "},
        {"More from ", "Ещё от "},
        {"Because you listened to ", "Вы слушали "},
        {"Fans might also like", "Может понравиться"},
    };
    for (const auto &[e, r] : kPrefix) {
        const std::string p = e;
        if (en.size() >= p.size() && en.compare(0, p.size(), p) == 0) return r + en.substr(p.size());
    }
    return en;
}

// A shelf title as a row key / gateway list key: lower-case ASCII letters and digits, '_' between words
// ("Quick picks" -> "quick_picks"); "shelf" when nothing ASCII is left.
inline std::string ytmSlug(const std::string &s) {
    std::string out;
    for (unsigned char c : s) {
        if (std::isalnum(c) && c < 0x80) out.push_back(static_cast<char>(std::tolower(c)));
        else if (!out.empty() && out.back() != '_') out.push_back('_');
        if (out.size() >= 40) break;
    }
    while (!out.empty() && out.back() == '_') out.pop_back();
    return out.empty() ? std::string("shelf") : out;
}

namespace ytm_detail {

inline bool hasTracks(const nlohmann::json &tree) {
    if (!tree.is_object()) return false;
    for (const auto &[season, eps] : tree.items())
        if (eps.is_array() && !eps.empty()) return true;
    return false;
}

inline void eraseYtm(nlohmann::json &obj) {
    std::vector<std::string> ids;   // never erase from an object while iterating it
    for (const auto &[id, v] : obj.items()) if (isYtmId(id)) ids.push_back(id);
    for (const auto &id : ids) obj.erase(id);
}

}  // namespace ytm_detail

// `cat` = the published catalog ({titles, episodes, homeRows, featuredId, …}); `fresh` = the refetched
// shelf. The result's catalog is `cat` with its YouTube Music shelf replaced, or null (nothing usable).
inline YtmSplice spliceYtMusicShelf(const nlohmann::json &cat, const YtmShelf &fresh) {
    using nlohmann::json;
    using ytm_detail::hasTracks;
    YtmSplice res;
    if (!cat.is_object() || !cat.contains("titles") || !cat["titles"].is_object()) return res;
    const json &oldTitles = cat["titles"];
    const json noEpisodes = json::object();
    const json &oldEps = (cat.contains("episodes") && cat["episodes"].is_object()) ? cat["episodes"] : noEpisodes;

    // 1. The new cards: every one the fresh row and the fresh musicRows name, each once.
    json newTitles = json::object(), newEps = json::object();
    std::vector<std::string> named;
    {
        std::set<std::string> seen;
        for (const auto &id : fresh.order) if (isYtmId(id) && seen.insert(id).second) named.push_back(id);
        for (const auto &r : fresh.musicRows)
            for (const auto &id : r.items) if (isYtmId(id) && seen.insert(id).second) named.push_back(id);
    }
    std::set<std::string> onShelf;
    for (const auto &id : named) {
        const auto ft = fresh.titles.find(id);
        if (ft == fresh.titles.end() || !ft->is_object()) continue;
        const auto fe = fresh.episodes.find(id);
        const bool series = ft->value("type", std::string()) == "series";
        if (series && (fe == fresh.episodes.end() || !hasTracks(*fe))) {
            const auto ot = oldTitles.find(id);
            const auto oe = oldEps.find(id);
            if (ot == oldTitles.end() || oe == oldEps.end() || !hasTracks(*oe)) { ++res.dropped; continue; }
            newTitles[id] = *ot;
            newEps[id] = *oe;
            ++res.kept;
        } else {
            newTitles[id] = *ft;
            if (fe != fresh.episodes.end()) newEps[id] = *fe;
            if (!oldTitles.contains(id)) ++res.added;
        }
        onShelf.insert(id);
    }
    if (onShelf.empty()) return res;
    // A row's cards: the usable ones, in its own order, each once.
    const auto usable = [&](const std::vector<std::string> &ids) {
        std::vector<std::string> out;
        std::set<std::string> dup;
        for (const auto &id : ids) if (onShelf.count(id) && dup.insert(id).second) out.push_back(id);
        return out;
    };
    const std::vector<std::string> shelf = usable(fresh.order);

    // 2. Titles and episode trees: the published ytm_* out, the new shelf in, the rest untouched.
    json out = cat;
    json &titles = out["titles"];
    for (const auto &[id, t] : titles.items())
        if (isYtmId(id) && !onShelf.count(id)) ++res.removed;
    ytm_detail::eraseYtm(titles);
    if (!out.contains("episodes") || !out["episodes"].is_object()) out["episodes"] = json::object();
    json &eps = out["episodes"];
    ytm_detail::eraseYtm(eps);
    for (const auto &[id, t] : newTitles.items()) titles[id] = t;
    for (const auto &[id, e] : newEps.items()) eps[id] = e;

    // 3. Rows: the YouTube Music row gets the new shelf (and goes, when the new shelf left it nothing);
    // elsewhere only the ids that are gone go, and a row left empty by that goes with them (the build
    // never emits an empty row).
    json items = json::array();
    for (const auto &id : shelf) items.push_back(id);
    if (!out.contains("homeRows") || !out["homeRows"].is_array()) out["homeRows"] = json::array();
    json &rows = out["homeRows"];
    json rowsOut = json::array();
    bool haveRow = false;
    for (auto &r : rows) {
        if (r.is_object() && r.value("key", std::string()) == kYtmRowKey) {
            if (items.empty()) continue;
            r["items"] = items;
            haveRow = true;
        } else if (r.is_object() && r.contains("items") && r["items"].is_array()) {
            json left = json::array();
            for (const auto &x : r["items"])
                if (!x.is_string() || !isYtmId(x.get<std::string>()) || onShelf.count(x.get<std::string>())) left.push_back(x);
            if (left.empty() && !r["items"].empty()) continue;
            r["items"] = std::move(left);
        }
        rowsOut.push_back(std::move(r));
    }
    rows = std::move(rowsOut);
    if (!haveRow && !items.empty()) {
        // Where buildUmediaCatalog puts it: after the user's own libraries, before local music, podcasts,
        // DLNA and the discovery rows. Keep this list in step with the build's row order.
        static const std::set<std::string> kRowsBefore = {"myfiles", "recent_local", "jellyfin", "emby", "plex",
                                                          "xtream", "webdav", "audiobookshelf", "subsonic"};
        std::size_t at = 0;
        for (std::size_t i = 0; i < rows.size(); ++i)
            if (rows[i].is_object() && kRowsBefore.count(rows[i].value("key", std::string()))) at = i + 1;
        rows.insert(rows.begin() + static_cast<std::ptrdiff_t>(at),
                    json{{"key", kYtmRowKey}, {"title", kYtmRowTitle}, {"items", items}});
    }

    // 3b. The «Музыка» tab's shelves: replaced whole; an anonymous shelf (none) takes the old ones away.
    json music = json::array();
    for (const auto &r : fresh.musicRows) {
        const std::vector<std::string> ids = usable(r.items);
        if (ids.empty()) continue;
        json row = json{{"key", r.key}, {"title", r.title}, {"items", ids}};
        if (r.tracks) row["tracks"] = true;
        music.push_back(std::move(row));
    }
    if (music.empty()) out.erase("musicRows");
    else out["musicRows"] = std::move(music);

    // 4. The hero must still name a title: the best playable one, as the build picks it, else any.
    if (out.contains("featuredId") && out["featuredId"].is_string()) {
        const std::string f = out["featuredId"].get<std::string>();
        if (!f.empty() && !titles.contains(f)) {
            std::string pick;
            for (int pass = 0; pass < 2 && pick.empty(); ++pass)
                for (const auto &r : rows) {
                    if (!r.is_object() || (pass == 0 && r.value("key", std::string()) != "available")) continue;
                    if (r.contains("items") && r["items"].is_array() && !r["items"].empty() && r["items"][0].is_string()) {
                        pick = r["items"][0].get<std::string>();
                        break;
                    }
                }
            out["featuredId"] = pick;
        }
    }

    res.cards = static_cast<int>(onShelf.size());
    res.catalog = std::move(out);
    return res;
}

}  // namespace umpgw
