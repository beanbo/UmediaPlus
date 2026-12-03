#pragma once
// Kodi/Jellyfin .nfo sidecar parser — PURE (no Qt, no nlohmann, no I/O) so it unit-tests cleanly.
// A .nfo is a small XML file (movie.nfo / tvshow.nfo / <basename>.nfo) carrying real metadata the
// filename can't: proper title, year, plot, genres, the IMDb id, and a poster path. The server reads
// the file and feeds the text here; whatever tags are present override the filename-derived fields.
#include <string>
#include <vector>

namespace ump {

struct NfoMeta {
    std::string title;                 // empty when absent
    std::string originalTitle;         // <originaltitle> — the non-localized title (#43), empty when absent
    int year = 0;                      // 0 when absent
    std::string plot;                  // overview / description
    std::string tagline;               // <tagline> — a one-line hook (#9), empty when absent
    std::vector<std::string> genres;
    std::vector<std::string> actors;   // <actor><name> cast names, in document order (#9)
    std::string director;              // first <director> (#9), empty when absent
    std::string studio;                // first <studio> (#9), empty when absent
    std::string imdbId;                // tconst, e.g. "tt0111161" (for an exact rating lookup)
    std::string thumb;                 // poster path or URL from <thumb>
    std::string mpaa;                  // content rating from <mpaa> (e.g. "18+", "R", "PG-13") — for the age gate
    bool any() const {
        return !title.empty() || !originalTitle.empty() || year > 0 || !plot.empty() || !tagline.empty()
            || !genres.empty() || !actors.empty() || !director.empty() || !studio.empty()
            || !imdbId.empty() || !thumb.empty() || !mpaa.empty();
    }
};

// Lenient parse of a Kodi/Jellyfin .nfo. Tolerates CDATA, attributes, and missing tags; returns
// whatever it finds. Pulls the IMDb id from <uniqueid type="imdb">, <imdbid>, or an <id>tt…</id>.
NfoMeta parseNfo(const std::string &xml);

} // namespace ump
