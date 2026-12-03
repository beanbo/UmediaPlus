#include "ProgressStore.h"

#include "AtomicFile.h"

#include <nlohmann/json.hpp>

#include <algorithm>
#include <fstream>
#include <iostream>
#include <sstream>
#include <utility>

using nlohmann::json;

namespace ump {

namespace {
// When a store folds its journal into the file: after this many saves, or the first save this long after
// the last fold — the TV saves every 5 s while playing, so a fold every minute or so; the file on disk is
// then never more than a minute behind for anyone reading it, or for an older gateway rolled back to.
constexpr size_t kCompactEveryLines = 256;
constexpr auto kCompactEvery = std::chrono::seconds(60);
// The snapshot's note of the last seq it holds. Not an object, so a loader of any age skips it as no entry.
constexpr const char *kJournalSeqKey = "~journalSeq";

json entryJson(const ProgressEntry &entry) {
    json e;
    e["id"]         = entry.id;
    e["s"]          = entry.s;
    e["e"]          = entry.e;
    e["dub"]        = entry.dub;
    if (!entry.profile.empty()) e["profile"] = entry.profile;   // omit when default (smaller, back-compat)
    e["positionMs"] = entry.positionMs;
    e["durationMs"] = entry.durationMs;
    e["progress"]   = entry.progress;
    e["seq"]        = entry.seq;
    if (entry.updatedMs > 0) e["updatedMs"] = entry.updatedMs;
    if (entry.preferences) {
        e["prefsVersion"] = 1;
        e["subId"] = entry.preferences->subtitle;
        e["contentDelayMs"] = entry.preferences->contentDelayMs;
    }
    return e;
}

ProgressEntry entryFrom(const json &v) {
    ProgressEntry entry;
    entry.id         = v.value("id", std::string());
    entry.s          = v.value("s", 0);
    entry.e          = v.value("e", 0);
    entry.dub        = v.value("dub", std::string());
    entry.profile    = v.value("profile", std::string());
    entry.positionMs = v.value("positionMs", static_cast<int64_t>(0));
    entry.durationMs = v.value("durationMs", static_cast<int64_t>(0));
    entry.progress   = v.value("progress", 0.0);
    entry.seq        = v.value("seq", static_cast<int64_t>(0));
    entry.updatedMs = v.value("updatedMs", int64_t(0));
    if (v.value("prefsVersion", 0) == 1)
        entry.preferences = PlaybackPreferences{v.value("subId", std::string()), v.value("contentDelayMs", 0)};
    return entry;
}
} // namespace

ProgressStore::ProgressStore(std::string filePath)
    : m_path(std::move(filePath)),
      m_journal(std::make_unique<AppendJournal>(m_path.empty() ? std::string() : m_path + ".journal")) {
    load();
}

ProgressStore::~ProgressStore() {
    std::lock_guard<std::mutex> lk(m_mutex);
    if (m_journal->lines() > 0) compactLocked();
}

std::string ProgressStore::keyOf(const std::string &id, int s, int e, const std::string &dub,
                                 const std::string &profile) {
    std::string k = id + ":" + std::to_string(s) + ":" + std::to_string(e);
    if (!dub.empty())
        k += ":" + dub;
    // Profile appended with a "p:" tag so it can never collide with a dub segment; empty profile keeps
    // the historical key byte-identical (back-compat with existing saved progress).
    if (!profile.empty())
        k += ":p:" + profile;
    return k;
}

void ProgressStore::load() {
    m_data.clear();
    m_seq = 0;

    int64_t journalSeq = 0;   // the snapshot holds every save up to this seq
    // Read and closed before the replay below folds into this very file (Windows refuses the rename
    // while a reader holds it open). No file yet is no reason to skip the journal: a first run that died
    // before its first fold has only that.
    json root;
    {
        std::ifstream in(m_path, std::ios::binary);
        if (in) {
            std::ostringstream ss;
            ss << in.rdbuf();
            root = json::parse(ss.str(), nullptr, false);
        }
    }
    if (!root.is_discarded() && root.is_object()) {
        for (auto it = root.begin(); it != root.end(); ++it) {
            const json &v = it.value();
            if (!v.is_object())
                continue;
            ProgressEntry entry = entryFrom(v);
            if (entry.seq > m_seq)
                m_seq = entry.seq;
            m_data[keyOf(entry.id, entry.s, entry.e, entry.dub, entry.profile)] = std::move(entry);
        }
        if (auto js = root.find(kJournalSeqKey); js != root.end() && js->is_number_integer())
            journalSeq = js->get<int64_t>();
    }
    // New saves number on from there even when the newest entries were deleted since: a seq at or below
    // the snapshot's mark would read as "folded already" and be skipped by the next replay.
    m_seq = std::max(m_seq, journalSeq);
    replayJournal(journalSeq);
}

// The saves the last snapshot does not hold, in the order they were made; then folded into the file at
// once, so a store opens with an empty journal.
void ProgressStore::replayJournal(int64_t journalSeq) {
    const std::vector<std::string> lines = m_journal->readLines();
    if (lines.empty())
        return;
    for (const std::string &line : lines) {
        const json v = json::parse(line, nullptr, false);
        if (!v.is_object())
            continue;   // a line the process died writing
        ProgressEntry entry;
        try { entry = entryFrom(v); } catch (const std::exception &) { continue; }
        if (entry.seq <= journalSeq)
            continue;   // in the snapshot already (written before a deletion or rename that followed)
        if (entry.seq > m_seq)
            m_seq = entry.seq;
        m_data[keyOf(entry.id, entry.s, entry.e, entry.dub, entry.profile)] = std::move(entry);
    }
    m_journal->noteExisting(lines.size());
    compactLocked();
}

bool ProgressStore::save(const std::string &id, int season, int episode,
                         int64_t positionMs, int64_t durationMs, const std::string &dub,
                         const std::string &profile, int64_t updatedMs, std::optional<PlaybackPreferences> preferences) {
    if (durationMs <= 0) return false;

    std::lock_guard<std::mutex> lk(m_mutex);
    ProgressEntry entry;
    entry.id         = id;
    entry.s          = season;
    entry.e          = episode;
    entry.dub        = dub;
    entry.profile    = profile;
    entry.positionMs = positionMs;
    entry.durationMs = durationMs;
    entry.progress   = static_cast<double>(positionMs) / static_cast<double>(durationMs);
    entry.seq        = ++m_seq;

    const auto key = keyOf(id, season, episode, dub, profile);
    auto previous = m_data.extract(key);
    entry.updatedMs = updatedMs;
    entry.preferences = preferences ? std::move(preferences) : previous.empty() ? std::nullopt : previous.mapped().preferences;
    const auto line = entryJson(entry).dump();
    m_data.emplace(key, std::move(entry));
    if (!m_journal->append(line)) {
        if (compactLocked()) return true;
        m_data.erase(key);
        if (!previous.empty()) m_data.insert(std::move(previous));
        --m_seq;
        return false;
    }
    if (m_journal->lines() >= kCompactEveryLines || std::chrono::steady_clock::now() - m_lastCompact >= kCompactEvery)
        compactLocked();   // the journal already holds this save
    return true;
}

bool ProgressStore::compactLocked() {
    m_lastCompact = std::chrono::steady_clock::now();
    // Snapshot first; the journal is emptied only once the snapshot holding all of it is in place. A
    // failed write keeps the journal — nothing is lost, the next fold tries again.
    if (!persist()) return false;
    m_journal->clear();
    return true;
}

bool ProgressStore::persist() const {
    json root = json::object();
    for (const auto &[key, entry] : m_data)
        root[key] = entryJson(entry);
    root[kJournalSeqKey] = m_seq;

    // The whole watch history, rewritten on every save — and /api/progress ticks every 5 s while
    // something is playing. Truncating the live file meant a power cut or the launcher's own
    // `Stop-Process -Force` could leave a half-written JSON, which load() parses (allow_exceptions=
    // false) into an empty store: the history does not error, it just disappears. Callers hold
    // m_mutex, so the fixed .tmp inside cannot collide.
    if (!ump::writeFileAtomic(m_path, root.dump())) {
        std::cerr << "warning: could not write " << m_path
                  << " - watch progress is not being saved" << std::endl;
        return false;
    }
    return true;
}

std::optional<ProgressEntry> ProgressStore::get(const std::string &id, int season, int episode,
                                                const std::string &dub, const std::string &profile) const {
    std::lock_guard<std::mutex> lk(m_mutex);
    auto it = m_data.find(keyOf(id, season, episode, dub, profile));
    if (it == m_data.end())
        return std::nullopt;
    return it->second;
}

int ProgressStore::eraseProfile(const std::string &profile) {
    if (profile.empty()) return 0;   // never wipe the global/default bucket
    std::lock_guard<std::mutex> lk(m_mutex);
    const auto previous = m_data;
    int n = 0;
    for (auto it = m_data.begin(); it != m_data.end();) {
        if (it->second.profile == profile) { it = m_data.erase(it); ++n; }
        else ++it;
    }
    if (n > 0 && !compactLocked()) { m_data = previous; return -1; }
    return n;
}

int ProgressStore::renameProfile(const std::string &from, const std::string &to,
                                 const std::set<std::string> &keepTarget) {
    if (from.empty() || to.empty() || from == to) return 0;
    std::lock_guard<std::mutex> lk(m_mutex);
    std::vector<ProgressEntry> taken;
    for (auto it = m_data.begin(); it != m_data.end();) {
        if (it->second.profile == from) { taken.push_back(std::move(it->second)); it = m_data.erase(it); }
        else ++it;
    }
    int n = 0;
    for (auto &entry : taken) {
        const std::string k = keyOf(entry.id, entry.s, entry.e, entry.dub, to);
        if (keepTarget.count(k) && m_data.count(k)) continue;   // `to` holds the newer copy of this one
        entry.profile = to;
        m_data[k] = std::move(entry);
        ++n;
    }
    if (!taken.empty()) compactLocked();
    return n;
}

std::vector<ProgressEntry> ProgressStore::recent(int limit, const std::string &profile) const {
    std::lock_guard<std::mutex> lk(m_mutex);
    std::vector<ProgressEntry> out;
    out.reserve(m_data.size());
    for (const auto &[key, entry] : m_data)
        if (profile.empty() || entry.profile == profile)   // empty profile = global view (back-compat)
            out.push_back(entry);

    std::sort(out.begin(), out.end(),
              [](const ProgressEntry &a, const ProgressEntry &b) {
                  return a.seq > b.seq;
              });

    if (limit >= 0 && out.size() > static_cast<size_t>(limit))
        out.resize(static_cast<size_t>(limit));
    return out;
}

} // namespace ump
