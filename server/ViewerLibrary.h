#pragma once

#include "AtomicFile.h"
#include <algorithm>
#include <atomic>
#include <cstdint>
#include <fstream>
#include <mutex>
#include <set>
#include <string>
#include <vector>
#include <nlohmann/json.hpp>

namespace umpgw {

// Keep the historical {profile: [ids]} members intact for previous gateways.
// The additional object holds card snapshots, shelf settings and delivery cursors.
class ViewerLibrary {
    using Json = nlohmann::json;
    static constexpr const char *metaKey = "\x1fviewer";
public:
    explicit ViewerLibrary(std::string path) : path_(std::move(path)) {
        std::ifstream in(path_, std::ios::binary);
        if (!in) return;
        auto value = Json::parse(in, nullptr, false);
        if (value.is_array()) data_[""] = std::move(value);
        else if (value.is_object()) data_ = std::move(value);
        else readable_ = false;
    }

    Json ids(const std::string &profile) const {
        std::lock_guard lock(mutex_);
        auto it = data_.find(profile);
        return it != data_.end() && it->is_array() ? *it : Json::array();
    }

    std::vector<std::string> watchlistIds(const std::string &profile) const {
        std::lock_guard lock(mutex_);
        std::vector<std::string> out;
        auto it = data_.find(profile);
        if (it != data_.end() && it->is_array())
            for (const auto &v : *it) if (v.is_string()) out.push_back(v.get<std::string>());
        return out;
    }

    std::set<std::string> dismissed(const std::string &profile) const {
        std::lock_guard lock(mutex_);
        std::set<std::string> out;
        auto m = data_.find(metaKey);
        if (m == data_.end() || !m->is_object()) return out;
        auto p = m->find(profile);
        if (p == m->end() || !p->is_object()) return out;
        auto d = p->find("dismissed");
        if (d != p->end() && d->is_object())
            for (const auto &[k, v] : d->items()) { (void)v; out.insert(k); }
        return out;
    }

    uint64_t revision() const { return revision_.load(std::memory_order_acquire); }

    bool eraseProfile(const std::string &profile) {
        std::lock_guard lock(mutex_);
        auto next = data_;
        next.erase(profile);
        if (next.contains(metaKey)) next[metaKey].erase(profile);
        return commit(std::move(next));
    }

    // Returns a status and the reply; no view is published until the whole batch
    // (including its delivered sequence number) has been written successfully.
    std::pair<int, Json> update(const std::string &profile, const std::string &device,
                                const Json &ops, bool legacy = false, long long cutoff = 0) {
        std::lock_guard lock(mutex_);
        if (!readable_) return {503, {{"error", "Список не читается"}}};
        if (profile == metaKey || !ops.is_array() || (!legacy && (device.empty() || device.size() > 80 || ops.size() > 250)))
            return {400, {{"error", "Неверный формат изменений"}}};
        if (ops.empty()) {
            const auto view = data_.value(metaKey, Json::object()).value(profile, Json::object());
            const auto ack = view.value("devices", Json::object()).value(device, 0LL);
            return {200, snapshot(data_.value(profile, Json::array()), view, ack)};
        }
        auto next = data_;
        auto &ids = next[profile];
        auto &view = next[metaKey][profile];
        if (!ids.is_array()) ids = Json::array();
        if (!view.is_object()) view = Json::object();
        long long ack = 0;
        if (!legacy && view.contains("devices")) ack = view["devices"].value(device, 0LL);
        for (const auto &op : ops) {
            if (!op.is_object()) return {400, {{"error", "Неверная запись списка"}}};
            const auto seq = legacy ? 0 : op.value("seq", 0LL);
            if (!legacy && seq <= ack) continue;  // replay of an already committed batch
            if (cutoff > 0 && !legacy && op.value("recordedMs", 0LL) <= cutoff) {
                ack = seq;
                continue;
            }
            const auto kind = op.value("kind", std::string());
            const auto id = op.value("id", std::string());
            if (id.empty() || id.size() > 4096) return {400, {{"error", "Неверная карточка"}}};
            if (kind == "watch" || kind == "card") {
                auto item = std::find(ids.begin(), ids.end(), id);
                if (kind == "card" && item == ids.end()) { ack = seq; continue; }
                if (kind == "watch" && !op.value("on", false)) {
                    if (item != ids.end()) ids.erase(item);
                    if (view.contains("cards")) view["cards"].erase(id);
                } else {
                    if (item == ids.end()) {
                        if (ids.size() >= 5000) return {409, {{"error", "Список заполнен"}}};
                        ids.push_back(id);
                    }
                    auto card = op.find("card");
                    if (card != op.end() && card->is_object() && !card->empty() && card->dump().size() <= 16384) {
                        auto &kept = view["cards"][id];
                        for (const char *k : {"title","origTitle","poster","year","type","imdbId"})
                            if (card->contains(k) && !(*card)[k].is_null()) kept[k] = (*card)[k];
                    }
                }
            } else if (kind == "hidden" || kind == "dismissed") {
                auto &flags = view[kind];
                if (!flags.is_object()) flags = Json::object();
                if (op.value("on", true)) flags[id] = std::max(flags.value(id, 0LL), op.value("at", 0LL));
                else flags.erase(id);
            } else if (kind == "shelves" && op.contains("order") && op["order"].is_array() && op["order"].size() <= 64) {
                view["shelves"] = op["order"];
            } else return {400, {{"error", "Неизвестное изменение списка"}}};
            ack = seq;
        }
        Json response = snapshot(ids, view, ack);
        if (!ops.empty()) {
            if (!legacy) view["devices"][device] = ack;
            if (!commit(std::move(next))) return {503, {{"error", "Не удалось записать список"}}};
        }
        return {200, std::move(response)};
    }

private:
    static Json snapshot(const Json &ids, const Json &view, long long ack) {
        Json response{{"ids", ids}, {"cards", view.value("cards", Json::object())},
                      {"hidden", view.value("hidden", Json::object())}, {"dismissed", view.value("dismissed", Json::object())},
                      {"shelves", view.value("shelves", Json::array())}, {"ack", ack}};
        std::reverse(response["ids"].begin(), response["ids"].end());  // Qt displays newest first
        return response;
    }
    bool commit(Json next) {
        if (!readable_) return false;
        if (next == data_) return true;
        if (!ump::writeFileAtomic(path_, next.dump())) return false;
        data_ = std::move(next);
        revision_.fetch_add(1, std::memory_order_acq_rel);
        return true;
    }
    const std::string path_;
    mutable std::mutex mutex_;
    Json data_ = Json::object();
    bool readable_ = true;
    std::atomic<uint64_t> revision_{0};
};
}
