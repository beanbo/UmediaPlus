#pragma once
#include "domain.h"
#include <string>
#include <vector>
#include <chrono>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <set>

namespace ump {

class AppendJournal;   // AtomicFile.h

// Watch-progress persistence keyed on canonicalId:season:episode[:dub] (never on
// URL — docs/05/11). dub is part of the key so switching dub keeps an independent
// resume point; an empty dub is the dub-less key (backward compatible).
class ProgressStore {
public:
    explicit ProgressStore(std::string filePath);
    ~ProgressStore();   // folds the journal into the file (a clean stop leaves just the file)
    ProgressStore(const ProgressStore &) = delete;
    ProgressStore &operator=(const ProgressStore &) = delete;

    bool save(const std::string &id, int season, int episode,
              int64_t positionMs, int64_t durationMs, const std::string &dub = "",
              const std::string &profile = "", int64_t updatedMs = 0,
              std::optional<PlaybackPreferences> preferences = {});
    std::optional<ProgressEntry> get(const std::string &id, int season, int episode,
                                     const std::string &dub = "", const std::string &profile = "") const;
    // most-recent first. A non-empty `profile` returns only that profile's entries; empty returns all
    // (back-compat: the global view). An empty profile in save/get == today's profile-less key.
    std::vector<ProgressEntry> recent(int limit = 12, const std::string &profile = "") const;
    // Drop all entries for a profile (cascade when a profile is deleted). Returns the count removed.
    int eraseProfile(const std::string &profile);
    // Move every entry of profile `from` to `to` (a viewer renamed). Where `to` already has the same
    // episode, its copy stays when its key is in `keepTarget`, else `from`'s replaces it. Returns the
    // number of entries moved.
    int renameProfile(const std::string &from, const std::string &to, const std::set<std::string> &keepTarget);
    bool empty() const { std::lock_guard<std::mutex> lk(m_mutex); return m_data.empty(); }

private:
    static std::string keyOf(const std::string &id, int s, int e, const std::string &dub = "",
                             const std::string &profile = "");
    void load();
    void replayJournal(int64_t journalSeq);
    bool persist() const;   // caller must hold m_mutex
    // The whole file rewritten (snapshot), then the journal emptied. Caller holds m_mutex.
    bool compactLocked();

    std::string m_path;
    std::map<std::string, ProgressEntry> m_data;
    int64_t m_seq = 0;
    // Saves since the last snapshot, one line each (perf 03.11.2026): a save used to rewrite the whole
    // ~90 KB file. The snapshot records the last seq it holds ("~journalSeq"), so a journal line that
    // made it into a snapshot is never replayed over a later deletion or rename.
    std::unique_ptr<AppendJournal> m_journal;
    std::chrono::steady_clock::time_point m_lastCompact = std::chrono::steady_clock::now();
    // The PC-gateway serves /api/progress GET (recent) and POST (save) on httplib's thread pool —
    // those touch m_data/m_seq concurrently, so every public accessor locks this.
    mutable std::mutex m_mutex;
};

} // namespace ump
