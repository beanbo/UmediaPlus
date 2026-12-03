#include "DemoAdapter.h"

namespace ump {

namespace {
const char *kBigBuckBunny =
    "https://download.blender.org/peach/bigbuckbunny_movies/BigBuckBunny_320x180.mp4";
}

Result<std::vector<SearchResult>> DemoAdapter::search(const std::string &, const SearchHints &) {
    return std::vector<SearchResult>{};   // the demo source is not searchable
}

Result<std::vector<MediaOffer>>
DemoAdapter::getOffers(const std::string &canonicalId, std::optional<int> season, std::optional<int> episode) {
    MediaOffer o;
    o.id = "demo:offer";
    o.adapterId = "demo";
    o.canonicalId = canonicalId;
    o.season = season;
    o.episode = episode;
    o.quality = "auto";
    o.container = "mp4";
    o.streamRef = kBigBuckBunny;
    o.audio = {
        // The video's own (embedded) audio — scenario 1.
        {.id = "umedia", .lang = "ru", .studio = "Umedia", .external = false, .trackIndex = 0},
        // Dub from a different source — scenario 3 (separate audio URL the player adds as a slave).
        {.id = "lostfilm", .lang = "ru", .studio = "LostFilm", .external = true,
         .audioUrl = "https://www.soundhelix.com/examples/mp3/SoundHelix-Song-1.mp3"},
        {.id = "kubik", .lang = "ru", .studio = "Кубик в Кубе", .external = true,
         .audioUrl = "https://www.soundhelix.com/examples/mp3/SoundHelix-Song-2.mp3"},
    };
    return std::vector<MediaOffer>{o};
}

Result<ResolvedStream> DemoAdapter::resolveStream(const MediaOffer &offer) {
    ResolvedStream rs;
    rs.url = offer.streamRef.empty() ? kBigBuckBunny : offer.streamRef;
    rs.expiresAtMs = std::nullopt;   // public clip: never expires
    return rs;
}

} // namespace ump
