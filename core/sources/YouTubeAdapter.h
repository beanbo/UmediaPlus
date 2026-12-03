#pragma once
// YouTube itself — any video, not only music — over the same unofficial internal InnerTube API the
// www.youtube.com site calls (client WEB), the way YouTubeMusicAdapter reads music.youtube.com (client
// WEB_REMIX). docs/25-youtube.md.
//
// Metadata only: search (videos, channels, playlists), the home feed and the subscriptions feed of the
// signed-in account, a channel's videos and playlists, a playlist's videos, a video's details and the
// videos YouTube puts next to it. Playing a video is NOT here: a video is the card "ytv_<videoId>", and
// /api/streams resolves it through YouTubeMusicAdapter::getOffers -> yt-dlp (server/YtDlp.h), with the
// same guard as the music (link cache, pause after a bot check, runs per hour). Nothing in this class
// starts yt-dlp, so browsing costs no resolve at all.
//
// Live streams, premieres, Shorts, ads and members-only videos are left out: none of them plays as an
// ordinary video in the TV's player (and live is out of scope).
//
// Qt-free, depends only on IHttpClient, like every other adapter.
#include "../ports/IHttpClient.h"

#include <functional>
#include <utility>
#include <string>
#include <vector>

namespace ump {

struct YtItem {
    enum class Kind { Video, Channel, Playlist };
    Kind kind = Kind::Video;
    std::string id;            // videoId / channel "UC…" / playlist "PL…"
    std::string title;
    std::string channel;       // who made it (a channel's own card: empty)
    std::string channelId;     // "UC…" when YouTube gave it
    std::string thumb;         // the largest picture offered
    std::string meta;          // «1,4 млн просмотров • 11 мес. назад» / «11,5 млн подписчиков»
    std::string count;         // a playlist's «229 видео»
    std::string channelThumb;  // the channel's avatar, when the card shows it (feeds, «Похожие», search)
    std::string playlistEntry; // occurrence ID or position, scoped to one playlist
    int durationSec = 0;       // videos only
    int watchedPct = 0;        // how far the account has watched it (the red bar on the picture), 0 = no bar

    // The card id the client plays or opens: "ytv_<id>" (a video: the existing player path), "ytc_<id>",
    // "ytp_<id>".
    std::string ref() const;
    const char *kindName() const;
};

struct YtSection {
    std::string title;         // empty = the page's main list
    std::vector<YtItem> items;
};

// A topic of the home feed — the chips over it («Музыка», «Видеоигры», «Новое для вас»…): its own feed is
// the continuation `token` (YouTubeAdapter::continuation).
struct YtChip {
    std::string title, token;
};

// One page of a list: search results, a feed, a channel, a playlist. `next` is the continuation token of
// the page after it (empty = the last one); asking the same call again with it gives that page.
struct YtPage {
    std::string title, subtitle, description, thumb, banner;
    std::string channel, channelId;     // a playlist's owner
    std::vector<YtSection> sections;
    std::vector<YtChip> chips;          // the home feed's topics (not the selected «Все»)
    std::string next;
    std::size_t itemCount() const;
};

struct YtVideo {
    std::string id, title, channel, channelId, channelThumb, subscribers, views, date, description, thumb;
    std::vector<YtItem> related;
    std::string commentsToken;
};

struct YtComment {
    std::string id;
    std::string author;
    std::string text;
    std::string published;
};

struct YtComments {
    std::vector<YtComment> items;
    std::string next;
};

class YouTubeAdapter {
public:
    explicit YouTubeAdapter(IHttpClient &http, bool enabled = true, std::string gl = "RU", std::string hl = "ru");

    bool enabled() const { return enabled_; }

    // The owner's account: headers that make a request the account's own (Cookie + SAPISIDHASH for the
    // www.youtube.com origin + X-Goog-AuthUser), empty while there is none. The gateway wires it to the
    // same cookie file as YouTube Music (server/YtCookieAuth.h); nothing here logs or returns a header.
    using AuthHeaders = std::function<HttpHeaders()>;
    void setAuth(AuthHeaders auth) { auth_ = std::move(auth); }
    bool signedIn() const { return auth_ && !auth_().empty(); }

    enum class ChannelTab { Videos, Playlists };

    // Each takes the `next` token of the page before it ("" = the first page).
    Result<YtPage> search(const std::string &query, const std::string &next = {});
    Result<YtPage> home(const std::string &next = {});            // needs signedIn(): anonymous feed is empty
    Result<YtPage> subscriptions(const std::string &next = {});   // needs signedIn()
    Result<YtPage> channel(const std::string &channelId, ChannelTab tab, const std::string &next = {});
    Result<YtPage> playlist(const std::string &playlistId, const std::string &next = {});
    // The next page of any browse list, or a home topic's feed (YtChip::token).
    Result<YtPage> continuation(const std::string &next);

    // The account's library (each needs signedIn(): Unsupported, and no request, without it).
    //   history()            — what the account watched (FEhistory), newest first;
    //   libraryPlaylists()   — its playlists (FEplaylist_aggregation), «Понравившиеся» and «Смотреть позже» among them;
    //   subscribedChannels() — the channels it is subscribed to (FEchannels); none = an empty page.
    // The liked videos and «Смотреть позже» are the playlists kLikedId / kLaterId (playlist()).
    Result<YtPage> history(const std::string &next = {});
    Result<YtPage> libraryPlaylists();
    Result<YtPage> subscribedChannels();
    static constexpr const char *kLikedId = "LL";
    static constexpr const char *kLaterId = "WL";
    Result<YtVideo> video(const std::string &videoId);           // details + related («Похожие»)
    Result<YtComments> comments(const std::string &token);

    // Watch history (docs/25 «История»): what the web player reports, so a video watched on the TV lands in the
    // account's YouTube history with its resume point. The video's player answer carries two stats URLs; a GET of
    // the playback one with a playback id (cpn) puts the video in the history, of the watchtime one with
    // cmt/st/et (seconds) records how far it was watched. Both need signedIn() (Unsupported without).
    struct Tracking {
        std::string playbackUrl, watchtimeUrl;
        int lengthSec = 0;
    };
    Result<Tracking> playbackTracking(const std::string &videoId);
    using QueryParams = std::vector<std::pair<std::string, std::string>>;
    // GET a stats URL (only https://s.youtube.com/… or www.youtube.com/…) with these params added or replaced, as
    // the account. Returns the HTTP status (2xx = recorded).
    Result<int> statsPing(const std::string &url, const QueryParams &params);
    // `url` with `params` set in its query: an existing key is replaced, a new one appended (values %-encoded).
    static std::string withQuery(const std::string &url, const QueryParams &params);

    // The parsers, for tests: an InnerTube answer (first page or continuation) -> page / video.
    static YtPage parsePage(const std::string &body);
    static YtVideo parseVideo(const std::string &body, const std::string &videoId);
    static YtComments parseComments(const std::string &body);

    static bool validVideoId(const std::string &id);      // 11 of [A-Za-z0-9_-]
    static bool validChannelId(const std::string &id);    // "UC" + 22
    static bool validPlaylistId(const std::string &id);   // PL/OL/UU/FL/LL… [A-Za-z0-9_-]{2,64}, never a mix ("RD…")

    // Tab params of a channel page (what the site sends for /videos and /playlists).
    static const char *kChannelVideosParams;
    static const char *kChannelPlaylistsParams;

private:
    IHttpClient &http_;
    bool enabled_;
    std::string gl_, hl_;
    AuthHeaders auth_;

    Result<std::string> post(const std::string &endpoint, const std::string &extraJson);
    Result<YtPage> browse(const std::string &browseId, const std::string &params, const std::string &next);
};

} // namespace ump
