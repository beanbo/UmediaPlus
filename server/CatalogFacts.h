#pragma once

#include "ProgressStore.h"
#include <charconv>
#include <fstream>
#include <limits>
#include <unordered_map>
#include <nlohmann/json.hpp>

namespace umpgw {
class CatalogFacts {
    using Json = nlohmann::json;
public:
    CatalogFacts() {
        std::vector<std::string> paths{"data/catalog_facts.json","../data/catalog_facts.json","../../data/catalog_facts.json"};
        if (const char *overridePath = std::getenv("UMP_CATALOG_FACTS")) paths = {overridePath};
        for (const auto &path : paths) {
            std::ifstream in(path, std::ios::binary);
            if (!in) continue;
            auto doc = Json::parse(in, nullptr, false);
            if (doc.is_object()) {
                auto m = doc.find("minutes");
                if (m != doc.end() && m->is_object())
                    for (const auto &[id,v] : m->items()) if (v.is_number_integer()) minutes_[id] = v.get<int>();
                series_ = doc.value("series", Json::object());
            }
            break;
        }
    }

    // These identities belong to the title. Source numbering is kept for pilots, specials
    // and split films, even when the owner later confirms a whole-show IMDb entry.
    void seriesIdentities(Json &titles, const Json &episodes) const {
        if (!titles.is_object()) return;
        for (auto &[id,t] : titles.items()) {
            if (!t.is_object() || t.value("type",std::string()) != "series") continue;
            if (t.value("imdbIdSource",std::string()) == "catalogFacts") {
                t.erase("imdbId");
                t.erase("imdbIdSource");
            }
            t.erase("identityCandidates");
            t.erase("identityReviewNote");
            t.erase("sourceEpisodeOrder");
            const auto *row = reviewFor(id,t);
            if (!row) continue;
            const auto expected = row->value("sourceEpisodeCount",0);
            bool sameEdit = !expected;
            if (expected && episodes.is_object()) {
                const auto tree = episodes.find(id);
                sameEdit = tree != episodes.end() && tree->is_object() && tree->size() == 1 &&
                           tree->contains("1") && (*tree)["1"].is_array() && int((*tree)["1"].size()) == expected;
            }
            if (sameEdit && row->value("sourceEpisodeOrder",false)) t["sourceEpisodeOrder"] = true;
            if (!t.value("imdbId",std::string()).empty()) continue; // registry pins and provider IDs win
            const auto tc = row->value("matched",std::string());
            if (!tc.empty() && sameEdit) {
                t["imdbId"] = tc;
                t["imdbIdSource"] = "catalogFacts";
            } else {
                t["identityCandidates"] = row->value("candidates",Json::array());
                if (row->contains("note"))
                    t["identityReviewNote"] = sameEdit ? row->at("note").get<std::string>() :
                        "Состав выпусков изменился. Перед привязкой проверьте сезон и длительность серий.";
            }
            if (sameEdit && row->contains("tmdbId") && !t.value("tmdbId",0))
                t["tmdbId"] = (*row)["tmdbId"];
        }
    }

    void enrich(Json &catalog, const std::vector<ump::ProgressEntry> &recent) const {
        auto titles = catalog.find("titles");
        if (titles == catalog.end() || !titles->is_object()) return;
        static const Json empty = Json::object();
        const auto seasons = catalog.find("episodes");
        const auto &episodes = seasons != catalog.end() && seasons->is_object() ? *seasons : empty;
        seriesIdentities(*titles,episodes);
        std::unordered_map<std::string,int> measured;
        for (const auto &r : recent)
            if (!r.s && !r.e && r.durationMs >= 60000 && r.durationMs <= 86400000)
                measured.try_emplace(r.id, static_cast<int>((r.durationMs + 30000) / 60000));
        for (auto &[id,t] : titles->items()) {
            if (!t.is_object()) continue;
            const auto type = t.value("type",std::string()), src = t.value("source",std::string());
            if (src == "ytmusic" || src == "music" || src == "subsonic" || src == "podcast" || src == "abs") {
                t["mediaKind"] = type == "series" ? "musicCollection" : "audioTrack";
                if (src == "abs") t["mediaKind"] = "audiobook";
                if (src == "podcast") t["mediaKind"] = "podcast";
                continue;
            }
            t["mediaKind"] = type;
            const auto tc = t.value("imdbId",std::string());
            const auto actual = measured.find(id);
            const auto fromImdb = minutes_.find(tc);
            const auto tree = episodes.find(id);
            if (type == "series") {
                t.erase("episodeMinutes");
                if (t.value("runtimeSource",std::string()) == "episode") t.erase("runtimeSource");
                const int minutes = tree != episodes.end() ? firstEpisodeMinutes(*tree) : 0;
                if (minutes > 0) {
                    t["episodeMinutes"] = minutes;
                    t["runtimeSource"] = "episode";
                    continue;
                }
                // Provider editions can split a single IMDb work across several files.
                if (src == "umedia") continue;
            }
            const int listed = type == "movie" ? labelMinutes(t.value("runtime",std::string())) : 0;
            if (type == "movie" && actual != measured.end()) {
                t["runtimeMin"] = actual->second;
                t["runtime"] = std::to_string(actual->second) + " мин";
                t["runtimeSource"] = "playback";
            } else if (listed && t.value("runtimeSource",std::string()) != "IMDb") {
                t["runtimeMin"] = listed;
            } else if (fromImdb != minutes_.end()) {
                t[type == "series" ? "episodeMinutes" : "runtimeMin"] = fromImdb->second;
                if (type == "movie" && t.value("runtime",std::string()).empty()) {
                    t["runtime"] = std::to_string(fromImdb->second) + " мин";
                    t["runtimeSource"] = "IMDb";
                }
            }
        }
    }
private:
    const Json *reviewFor(const std::string &id, const Json &title) const {
        const auto matches = [&](const Json &r) {
            return r.value("title",std::string()) == title.value("title",std::string()) &&
                   r.value("year",0) == title.value("year",0) &&
                   r.value("original",std::string()) == title.value("origTitle",std::string()) &&
                   (!r.contains("source") || r["source"] == title.value("source",std::string()));
        };
        auto row = series_.find(id);
        if (row != series_.end() && matches(*row)) return &*row;
        if (title.value("source",std::string()) != "umedia") return nullptr;
        const Json *found = nullptr;
        for (const auto &candidate : series_) {
            if (!matches(candidate)) continue;
            if (found) return nullptr;
            found = &candidate;
        }
        return found;
    }

    static int firstEpisodeMinutes(const Json &tree) {
        if (!tree.is_object()) return 0;
        const Json *first = nullptr;
        int firstSeason = std::numeric_limits<int>::max(), firstNumber = firstSeason;
        for (const auto &[key,rows] : tree.items()) {
            int season = 0;
            const auto end = key.data()+key.size();
            const auto parsed = std::from_chars(key.data(),end,season);
            if (parsed.ec != std::errc{} || parsed.ptr != end || season <= 0 || season > firstSeason || !rows.is_array()) continue;
            for (const auto &ep : rows) {
                if (!ep.is_object()) continue;
                const int number = ep.value("n",0);
                if (number > 0 && (season < firstSeason || number < firstNumber)) {
                    firstSeason = season;
                    firstNumber = number;
                    first = &ep;
                }
            }
        }
        if (!first) return 0;
        const int seconds = first->value("durSec",0);
        if (seconds > 0 && seconds <= 86400) return (seconds+59)/60;
        return labelMinutes(first->value("dur",std::string()));
    }

    static int labelMinutes(const std::string &label) {
        if (!label.ends_with(" мин")) return 0;
        int minutes = 0;
        const auto end = label.data()+label.find(' ');
        const auto parsed = std::from_chars(label.data(),end,minutes);
        return parsed.ec == std::errc{} && parsed.ptr == end && minutes>0 && minutes<=1440 ? minutes : 0;
    }

    std::unordered_map<std::string,int> minutes_;
    Json series_ = Json::object();
};
}
