#pragma once
#include <algorithm>
#include <map>
#include <string>
#include <nlohmann/json.hpp>

namespace umpgw {
// All calls are made under the gateway's remote-queue mutex.
class RemoteDevices {
    using Json = nlohmann::json;
    struct Device { std::string platform, build, builtAt, version, viewer; long long seen = 0, at = 0; Json state = Json::object(); };
    struct Result { std::string device, action; Json arg, before, deviceStates; long long created = 0, confirmed = 0; };
    std::map<std::string,Device> devices_;
    std::map<long long,Result> results_;
public:
    void seen(const std::string &id, const std::string &platform, const std::string &build,
              const std::string &at, const std::string &version, const std::string &viewer, long long now) {
        if (id.empty() || id.size() > 80 || (platform != "tv" && platform != "pc")) return;
        if (!devices_.count(id) && devices_.size() >= 32) {
            auto oldest = std::min_element(devices_.begin(),devices_.end(),[](const auto &a,const auto &b) { return a.second.seen < b.second.seen; });
            devices_.erase(oldest);
        }
        auto &d = devices_[id];
        d.platform = platform; d.build = build.substr(0,32); d.builtAt = at.substr(0,30);
        d.version = version.substr(0,40); d.viewer = viewer.substr(0,128); d.seen = now;
    }

    std::string resolve(const std::string &target, long long now) const {
        if (target.empty()) return {};
        std::string newest;
        long long last = now - 90000;
        for (const auto &[id,d] : devices_) {
            if (id == target) return id;
            if (d.platform == target && d.seen >= last) { last = d.seen; newest = id; }
        }
        return newest;
    }
    Json builds(long long now) const {
        Json out = Json::array();
        for (const auto &[id,d] : devices_)
            out.push_back({{"device",id},{"platform",d.platform},{"build",d.build},{"builtAt",d.builtAt},
                           {"version",d.version},{"lastSeenMs",d.seen},{"online",now - d.seen < 90000}});
        return out;
    }
    std::string profile(const std::string &id) const {
        auto it=devices_.find(id);
        return it==devices_.end() ? std::string() : it->second.viewer;
    }
    Json state(const std::string &id, long long now) const {
        auto it = devices_.find(id);
        return it != devices_.end() && now - it->second.at < 30000 ? it->second.state : Json::object();
    }
    void sent(long long seq, std::string target, std::string action, Json arg, long long now) {
        const auto before = state(target, now);
        Json devices = Json::object();
        if (target.empty())
            for (const auto &[id, d] : devices_) if (now - d.at < 30000) devices[id] = d.state;
        results_[seq] = {std::move(target),std::move(action),std::move(arg),before,std::move(devices),now,0};
        while (results_.size() > 128) results_.erase(results_.begin());
    }
    void observed(const std::string &id, const Json &s, long long now, long long seq, long long beforePosition = -1) {
        auto d = devices_.find(id);
        if (d == devices_.end()) return;
        d->second.state = s; d->second.at = now; d->second.seen = now;
        auto found = results_.find(seq);
        if (found == results_.end()) return;
        auto &r = found->second;
        if (r.confirmed || now - r.created > 45000 || (!r.device.empty() && r.device != id)) return;
        const auto title = s.value("id",std::string());
        const Json initial = r.device.empty() ? r.deviceStates.value(id, Json::object()) : r.before;
        const auto before = initial.value("id",std::string());
        bool matches = false;
        if ((r.action == "playTitle" || r.action == "resume") && r.arg.is_object() && r.arg.contains("id")) {
            matches = !title.empty() && title == r.arg.value("id",std::string()) && s.value("playing",false)
                && (!r.arg.contains("s") || r.arg["s"] == s.value("s",0))
                && (!r.arg.contains("e") || r.arg["e"] == s.value("e",0));
        }
        else if (r.action == "pause" || r.action == "resume")
            matches = !title.empty() && (before.empty() || title == before) && s.value("playing",false) == (r.action == "resume");
        else if (r.action == "playpause" && !before.empty() && title == before)
            matches = s.value("playing",false) != initial.value("playing",false);
        else if (r.action == "stop") matches = title.empty();
        else if (r.action == "seek" && !before.empty() && title == before && r.arg.is_number())
        {
            const auto duration = std::max(0LL,s.value("durationMs",0LL));
            const auto start = beforePosition >= 0 ? beforePosition : initial.value("positionMs",0LL);
            const auto target = std::clamp(start + r.arg.get<long long>(),0LL,duration);
            matches = duration > 0 && std::abs(s.value("positionMs",0LL) - target) <= 2000;
        }
        if (matches) { r.confirmed = now; r.device = id; }
    }
    Json result(long long seq, long long now) const {
        const auto it = results_.find(seq);
        if (it == results_.end()) return Json();
        const auto &r = it->second;
        return {{"seq",seq},{"device",r.device},{"action",r.action},{"confirmed",r.confirmed > 0},
                {"status",r.confirmed ? "applied" : now - r.created > 45000 ? "expired" : "pending"}};
    }
};
}
