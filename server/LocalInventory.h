#pragma once
#include "LocalMedia.h"
#include <filesystem>
#include <functional>
#include <map>
#include <string>
#include <vector>

namespace umpgw {
struct LocalInventory {
    std::vector<std::string> paths;
    std::map<std::string,long long> modified;
    std::map<std::string,std::string> revisions;
    std::string error;
};

// An unreadable subtree makes the result incomplete, even if some siblings could be read.
inline LocalInventory scanMediaFiles(const std::string &root, const std::function<void(size_t)> &progress = {}) {
    namespace fs = std::filesystem;
    LocalInventory result;
    if (root.empty()) return result;
    std::vector<fs::path> pending{fs::path(root)};
    auto failed = [&](const std::error_code &ec) {
        if (result.error.empty()) result.error = ec.message();
    };
    while (!pending.empty()) {
        auto folder = std::move(pending.back());
        pending.pop_back();
        std::error_code ec;
        for (fs::directory_iterator it(folder,ec), end; it != end; it.increment(ec)) {
            if (ec) { failed(ec); break; }
            const auto &entry = *it;
            auto path = entry.path();
            const auto filename = path.filename().string();
            std::error_code statusError;
            const auto link = entry.symlink_status(statusError);
            if (statusError) { failed(statusError); continue; }
            if (fs::is_symlink(link)) continue;
            if (fs::is_directory(link)) {
                if (!filename.empty() && filename.front() != '.') pending.push_back(path);
                continue;
            }
            if (!fs::is_regular_file(link) || !ump::isVideoExt(path.extension().string())) continue;
            const auto rel = ump::relUnderRoot(root,path.string());
            if (rel.empty()) continue;
            const auto length = entry.file_size(statusError);
            if (statusError) { failed(statusError); continue; }
            const auto stamp = entry.last_write_time(statusError);
            if (statusError) { failed(statusError); continue; }
            const auto ticks = static_cast<long long>(stamp.time_since_epoch().count());
            result.paths.push_back(rel);
            result.modified[rel] = ticks;
            result.revisions[rel] = std::to_string(length) + "_" + std::to_string(ticks);
            if (progress && result.paths.size()%64 == 0) progress(result.paths.size());
        }
        if (ec) failed(ec);
    }
    return result;
}
} // namespace umpgw
