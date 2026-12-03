#pragma once
// Qt-independent domain model. Plain std C++ so core/ can be linked by the Qt
// client, the headless server, and unit tests alike (docs/05-architecture.md).
#include <string>
#include <optional>
#include <vector>
#include <cstdint>

namespace ump {

struct Title {
    std::string id;
    std::string title;
    std::string type;          // "movie" | "series"
    std::string runtime;
    int runtimeMin = 0;
    std::string mediaKind;
    std::string age;
    std::string desc;
    std::string source;        // default video source
    std::string dub;           // default dub
    std::vector<std::string> genres;
    int year = 0;
    int seasons = 0;
    double tmdb = 0.0;
    double imdb = 0.0;
    std::string g0;            // gradient colour 0 (poster placeholder)
    std::string g1;            // gradient colour 1
    int ga = 0;                // gradient angle
    std::string origTitle;     // original-language title, when it differs from the display title
                                // (IMDb-chart cards, .nfo-enriched local files, umedia cross-refs)
    // Search cache (#14): the normalized title + space-joined normalized genres, computed ONCE at load
    // so search() folds only the short query, not every title on every keystroke. Not serialized.
    std::string normTitle;
    std::string normGenres;
    std::string normOrigTitle; // normalized origTitle (#new-bug: lets English chart titles be found)
};

struct Episode {
    int n = 0;
    std::string title;
    std::string dur;
    bool watched = false;
    bool current = false;
    double progress = 0.0;
    int ga = 0;
};

struct Dub {
    std::string id;
    std::string name;
    std::string note;
    std::string source;
    bool other = false;        // audio from a different source than the video
};

struct ContinueItem {
    std::string id;
    int s = 0;
    int e = 0;
    std::string ep;
    double progress = 0.0;
    std::string left;
    std::string title;
    std::string g0, g1;
    int ga = 0;
};

struct HomeRow {
    std::string key;
    std::string title;
    std::vector<std::string> items;
};

struct PlaybackPreferences {
    std::string subtitle;
    int contentDelayMs = 0;
};

struct ProgressEntry {
    std::string id;
    int s = 0;
    int e = 0;
    std::string dub;           // dub id ("" = dub-less); part of the resume key
    std::string profile;       // viewer profile ("" = default/global); part of the resume key (I7)
    int64_t positionMs = 0;
    int64_t durationMs = 0;
    double progress = 0.0;
    int64_t seq = 0;
    int64_t updatedMs = 0;
    std::optional<PlaybackPreferences> preferences;
};

} // namespace ump
