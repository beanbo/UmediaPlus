#pragma once
#include "DiskSpace.h"

#include <chrono>
#include <filesystem>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <nlohmann/json.hpp>

namespace umpgw {

// Directory enumeration can block in the SMB driver. Only this worker probes it.
// A caller can still read the last observation while a new one is in flight.
class MediaDirectory {
public:
    explicit MediaDirectory(std::string path) : state_(std::make_shared<State>(std::move(path))) {}

    nlohmann::json status(bool retry = false) const {
        using namespace std::chrono;
        const auto s = state_;
        std::lock_guard lock(s->mutex);
        const auto now = steady_clock::now();
        const auto interval = retry ? seconds(1) : s->readable ? seconds(30) : seconds(5);
        if (!s->path.empty() && !s->checking && (!s->checked || now - s->finished >= interval)) {
            s->checking = true;
            s->started = now;
            try {
                std::thread([s] { probe(*s); }).detach();
            } catch (const std::system_error &) {
                s->checking = false;
                s->checked = true;
                s->readable = false;
                s->finished = now;
            }
        }
        const bool slow = s->checking && now - s->started >= seconds(3);
        const char *status = s->path.empty() ? "unconfigured" : slow ? "unavailable" :
                             !s->checked ? "checking" : s->readable ? "ready" : "unavailable";
        nlohmann::json out{{"configured", !s->path.empty()}, {"dir", s->path}, {"state", status},
                           {"checking", s->checking}, {"lastSuccessMs", s->lastSuccessMs}};
        if (s->freeBytes >= 0) { out["freeBytes"] = s->freeBytes; out["spaceStale"] = !s->readable || slow; }
        out["indexing"] = s->scanning;
        out["scanFiles"] = s->scanned;
        if (!s->scanError.empty()) out["scanError"] = s->scanError;
        return out;
    }

    void scanProgress(size_t n) {
        std::lock_guard lock(state_->mutex);
        state_->scanning = true;
        state_->scanned = n;
    }
    void scanEnded(size_t n,const std::string &error) {
        std::lock_guard lock(state_->mutex);
        state_->scanning = false;
        state_->scanned = n;
        state_->scanError = error;
    }

private:
    struct State {
        explicit State(std::string p) : path(std::move(p)) {}
        const std::string path;
        std::mutex mutex;
        bool scanning = false;
        size_t scanned = 0;
        std::string scanError;
        bool checking = false, checked = false, readable = false;
        std::chrono::steady_clock::time_point started, finished;
        long long lastSuccessMs = 0, freeBytes = -1;
    };

    static void probe(State &s) {
        namespace fs = std::filesystem;
        using namespace std::chrono;
        std::error_code ec;
        fs::directory_iterator first(fs::path(s.path), ec);
        const bool readable = !ec;  // an empty but readable library is healthy
        const auto freeBytes = readable ? mediaFreeBytes(s.path) : -1;
        std::lock_guard lock(s.mutex);
        s.checked = true;
        s.checking = false;
        s.readable = readable;
        if (freeBytes>=0) s.freeBytes = freeBytes;
        s.finished = steady_clock::now();
        if (readable) s.lastSuccessMs = duration_cast<milliseconds>(system_clock::now().time_since_epoch()).count();
    }

    std::shared_ptr<State> state_;
};

} // namespace umpgw
