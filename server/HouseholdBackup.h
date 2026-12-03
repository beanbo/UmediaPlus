#pragma once
#include <filesystem>
#include <fstream>
#include <shared_mutex>
#include <httplib.h>
#include <nlohmann/json.hpp>

namespace umpgw {
class HouseholdBackup {
public:
    httplib::Server::Handler writing(httplib::Server::Handler handler) {
        return [this,handler=std::move(handler)](const auto &req,auto &res) {
            std::shared_lock lock(gate_);
            handler(req,res);
        };
    }

    nlohmann::json snapshot(const std::filesystem::path &root) {
        std::unique_lock lock(gate_);
        nlohmann::json files = nlohmann::json::object();
        for (const char *name : {"server_profiles.json","server_profile_epochs.json","server_watchlist.json","server_wanted.json",
                 "server_progress.json","server_progress.json.journal","server_progress_stamps.json","server_progress_stamps.json.journal",
                 "server_progress_imdb.json","server_progress_finished.json","server_watch_sessions.json","server_watch_sessions.json.journal",
                 "kids_list.json","kids_media.json","kids_time.json","kids_asks.json","kids_playback.json","match_override.json"}) {
            const auto path = root/name;
            if (!std::filesystem::exists(path)) continue;
            std::ifstream in(path,std::ios::binary);
            if (!in) throw std::runtime_error("Не удалось открыть файл семейных данных");
            std::string bytes(std::istreambuf_iterator<char>(in), {});
            if (in.bad()) throw std::runtime_error("Не удалось прочитать файл семейных данных");
            files[name]=std::move(bytes);
        }
        return {{"format",1},{"files",std::move(files)}};
    }
private:
    std::shared_mutex gate_;
};
}
