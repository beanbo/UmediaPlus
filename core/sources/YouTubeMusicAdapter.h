#pragma once
// Source adapter for YouTube Music over YouTube's unofficial internal InnerTube API — the very
// endpoints music.youtube.com itself calls. Ported from Metrolist (MetrolistGroup/innertubex), whose
// WEB_REMIX client context this mirrors: POST {context,…} to music.youtube.com/youtubei/v1/{search,
// browse} with no API key and no ads. Albums & playlists project as "series" cards and their tracks as
// the episode list, exactly like the Subsonic / local-music projection (one season).
//
// SPLIT OF RESPONSIBILITIES (see docs/24-youtube-music.md):
//   * metadata (search, home, album, playlist, tracks) is parsed natively here — plain JSON over HTTP;
//   * the final playable audio URL is produced by an INJECTED resolver. Modern YouTube playback needs a
//     JS engine for signature/n-param, a PoToken/BotGuard attestation and increasingly SABR — a moving
//     target Metrolist itself says it "mirrors yt-dlp" on. So core/ stays process-free: the gateway
//     wires `resolver` to yt-dlp (core/sources never shells out; unit tests inject a stub resolver).
//
// Qt-free, depends only on IHttpClient (+ the resolver std::function), like every other adapter.
#include "../ports/IHttpClient.h"
#include "../ports/SourceAdapter.h"

#include <functional>
#include <map>
#include <mutex>
#include <string>
#include <vector>

namespace ump {

class YouTubeMusicAdapter : public ISourceAdapter {
public:
    // videoId -> fresh playable stream (audio URL + CDN headers + expiry). Injected so core/ never
    // spawns a process; nullptr means resolveStream() reports Unsupported (metadata still works).
    using StreamResolver = std::function<Result<ResolvedStream>(const std::string &videoId)>;

    explicit YouTubeMusicAdapter(IHttpClient &http, StreamResolver resolver = {}, bool enabled = true,
                                 std::string gl = "US", std::string hl = "en");

    std::string  id() const override { return "ytmusic"; }
    AdapterKind  kind() const override { return AdapterKind::Audio; }
    Capabilities capabilities() const override {
        return {.search = true, .byImdbId = false, .byTitleYear = false, .seasons = true, .dubs = false};
    }
    int  priority() const override { return 29; }       // audio; sits next to Subsonic (30)
    bool enabled() const override { return enabled_; }

    // Free-text search. Returns songs (playable, "ytm_song_<videoId>") plus albums/playlists
    // (browsable, "ytm_album_<browseId>" / "ytm_pl_<browseId>"), newest-relevant first.
    Result<std::vector<SearchResult>>
        search(const std::string &query, const SearchHints &hints) override;

    // search() asks InnerTube three times (songs, albums, playlists), and each is a full round trip —
    // ~0.7 s through the gateway's proxy, so 2.4 s one after another before the voice «включи …» could
    // even start resolving. On, the three go out at once; result order and errors stay the same. Needs a
    // thread-safe IHttpClient (the gateway's CurlHttpClient is: one curl process per request). Off by default.
    void setParallelSearch(bool on) { parallelSearch_ = on; }

    // Music VIDEOS for a free-text query («Трой, включи клип AC/DC», docs/24 «Клип»): the search's
    // «Videos» filter, one request. A hit is "ytv_<videoId>" (playable; rawTitle = the song, overview =
    // the artist, runtimeMin, posterUrl). Asked anonymously. Order: clip-length videos (kClipMinSec to
    // kClipMaxSec) before the rest; among them an official music video (MUSIC_VIDEO_TYPE_OMV) that carries
    // every word of the query first; otherwise YouTube's order. For «AC/DC» YouTube's own first hit is a
    // 1.5-hour «Greatest Hits» compilation, and the clip wanted is Thunderstruck, its second.
    Result<std::vector<SearchResult>> searchVideos(const std::string &query);
    static constexpr int kClipMinSec = 90;
    static constexpr int kClipMaxSec = 15 * 60;


    // What getOffers hands the resolver for a "ytv_" card: "clip:<videoId>" — the picture with its
    // sound; a song's offer hands over the bare videoId (its audio). The gateway's resolver tells them
    // apart by this prefix (server/YtDlp.h); each is its own cached link.
    static std::string clipStreamRef(const std::string &videoId) { return "clip:" + videoId; }

    // Resolve an offer for a card id (optionally a specific episode == track position, 1-based). A
    // "ytv_<videoId>" music video is a film: any season/episode, its offer's streamRef is clipStreamRef.
    Result<std::vector<MediaOffer>>
        getOffers(const std::string &canonicalId, std::optional<int> season, std::optional<int> episode) override;

    // Late binding: hand the offer's videoId to the injected resolver (yt-dlp in the gateway).
    Result<ResolvedStream> resolveStream(const MediaOffer &offer) override;

    // ---- catalog-projection helpers (mirror SubsonicAdapter) -------------------------------------
    struct Track {
        int number = 0;                 // 1-based position in the card
        std::string videoId;
        std::string title;
        std::string artist;
        int durationSec = 0;            // 0 = unknown
        std::string thumb;
    };

    // A clip's radio («клипы как радио», the owner 19.10.2026: after a clip the next similar CLIP, no stop):
    // the `next` queue of "RDAMVM<videoId>" asked with isAudioOnly false — then YouTube fills it with music
    // VIDEOS (for Thunderstruck: Highway to Hell, Kiss, Guns N' Roses…, every one OMV). Only clips are kept:
    // official videos (MUSIC_VIDEO_TYPE_OMV) of clip length first, in the queue's order, then fan uploads
    // that call themselves a clip («(клип)», «Official Video») — Russian classics often exist only so.
    // «Official Audio», lyric videos and visualizers (a still picture) are left out, and so is the seed.
    // Asked anonymously, kept an hour like tracks(). Track: videoId, title, artist, durationSec, thumb.
    Result<std::vector<Track>> clipRadio(const std::string &videoId);

    // Album/playlist cards from the YouTube Music home feed (FEmusic_home) — a populated row without
    // any sign-in. Deduplicated; capped at `limit` (<=0 = default).
    Result<std::vector<SearchResult>> homeTitles(int limit = 60);

    // Tracks of a card: ytm_album_<browseId> / ytm_pl_<browseId> walk the browse response;
    // ytm_song_<videoId> yields that single track. A fetched list is reused for tracksTtlMs.
    Result<std::vector<Track>> tracks(const std::string &cardRef);

    // How long a fetched album/playlist track list is reused (1 h by default; 0 = always browse).
    // getOffers runs on every play and prefetch of a track, and it used to browse the whole album
    // again each time — a YouTube request per track even when the stream link itself was cached.
    void setTracksTtlMs(long long ms) { tracksTtlMs_ = ms; }

    // ---- the signed-in account (docs/24 «Личная музыка») ----------------------------------------------
    // Headers that make one request the account's own — Cookie, the SAPISIDHASH Authorization and
    // X-Goog-AuthUser — or an empty map while no account is configured or its cookies cannot be read.
    // The gateway wires it to the owner's cookie file (server/YtCookieAuth.h); core never sees that file,
    // and nothing here logs or returns a header. Without a hook every request is anonymous, as before.
    using AuthHeaders = std::function<HttpHeaders()>;
    void setAuth(AuthHeaders auth) { auth_ = std::move(auth); }
    bool signedIn() const { return auth_ && !auth_().empty(); }

    // The account's library as cards; each needs signedIn() (else Unsupported, and no request is made).
    //   kLikedRef   — the liked songs (FEmusic_liked_videos, the library's «Songs»; its first row is a
    //                 «Shuffle all» control, which is not a track): a playlist card, tracks() lists it;
    //   kHistoryRef — what the account played lately (FEmusic_history), newest first, a song once;
    //   libraryPlaylists() — the account's playlists (FEmusic_liked_playlists, minus «New playlist»).
    //   mixedForYou() — the account's mixes (FEmusic_mixed_for_you: My Mix 1…, Energy Mix, Supermix…),
    //                 the page behind the feed's «Mixed for you» shelf, which the feed itself shows only some days.
    static const char *kLikedRef;
    static const char *kHistoryRef;
    Result<std::vector<SearchResult>> libraryPlaylists(int limit = 0);
    Result<std::vector<SearchResult>> mixedForYou(int limit = 0);

    // A song's radio — YouTube Music's automix: the song, then ~50 like it — as a playlist card. tracks()
    // reads an "RD…" list from the `next` endpoint (the site's own play queue), not from a browse page.
    static std::string radioRef(const std::string &videoId) { return "ytm_pl_RDAMVM" + videoId; }

    // A track list the gateway assembled itself (a shelf of songs out of the home feed): a playlist card
    // that YouTube cannot list again, so only its published copy (see setTrackPin) knows its tracks.
    static std::string gatewayListRef(const std::string &key) { return "ytm_pl_UMP_" + key; }

    // The home feed shelf by shelf, as the site shows it: FEmusic_home plus up to maxPages continuation
    // pages. Each shelf = its title ("Quick picks", "Mixed for you", an artist's name…), its albums and
    // playlists as cards, its songs and music videos as tracks (numbered 1… in the shelf's order). Signed
    // in, this is the account's personal feed.
    struct HomeSection {
        std::string title;
        std::vector<SearchResult> cards;
        std::vector<Track> songs;
    };
    Result<std::vector<HomeSection>> homeSections(int maxPages = 4);

    // Playback follows the list the user SEES. A list can change between the moment its card was published
    // and the moment one of its tracks is played (a mix, a radio, the liked songs), and a gateway-made list
    // cannot be fetched again at all. The pin answers (card, track number) -> videoId from the published
    // catalog; getOffers asks it before it lists the card again. Empty answer = not pinned.
    using TrackPin = std::function<std::string(const std::string &cardRef, int number)>;
    void setTrackPin(TrackPin pin) { pin_ = std::move(pin); }

    // Raw InnerTube calls (also used by tests and the gateway's /api/ytmusic/* endpoints).
    Result<std::string> rawSearch(const std::string &query, const std::string &params);
    Result<std::string> rawBrowse(const std::string &browseId);

    // Filtered-search params from Metrolist (YouTube.kt SearchFilter).
    static const char *kFilterSong;
    static const char *kFilterAlbum;
    static const char *kFilterPlaylist;
    static const char *kFilterArtist;
    static const char *kFilterVideo;

private:
    IHttpClient   &http_;
    StreamResolver resolver_;
    bool           enabled_;
    std::string    gl_, hl_;
    AuthHeaders    auth_;
    TrackPin       pin_;
    bool           parallelSearch_ = false;

    struct CachedTracks { long long atMs = 0; std::vector<Track> tracks; };
    std::mutex tracksMu_;
    std::map<std::string, CachedTracks> tracksCache_;   // browseId -> list (steady-clock ms)
    long long tracksTtlMs_ = 60 * 60 * 1000LL;

    // The cards of a signed-in grid page (own playlists, mixes): albums and playlists, controls left out.
    Result<std::vector<SearchResult>> gridCards(const std::string &browseId, int limit);

    // POST {context + extra} to youtubei/v1/<endpoint>?prettyPrint=false (an endpoint may carry its own
    // query, e.g. a continuation); returns the 2xx body or a mapped SourceError (401/403 Blocked,
    // 404 NotFound, 429/503 RateLimited, else Network). Signed in, the auth hook's headers go along —
    // unless `anonymous` (searchVideos: the account's personalised «Videos» ranks the clip asked for lower).
    Result<std::string> post(const std::string &endpoint, const std::string &extraJson, bool anonymous = false);
};

} // namespace ump
