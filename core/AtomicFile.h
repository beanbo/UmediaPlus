#pragma once
// Crash-safe write of a state file. Qt-independent, header-only, no nlohmann — core/ must stay
// linkable by the Qt client, the headless server and the unit tests alike (docs/05-architecture.md).
//
// WHY THIS EXISTS
// ---------------
// Every state file this project keeps — watch progress, profiles, watchlist, the manual IMDb-match
// overrides, the "first seen" epoch, the crawled series index — was written by opening the LIVE file
// with truncation and streaming into it. A crash, a power cut, or the `Stop-Process -Force` the
// launcher itself uses leaves a half-written file, and every reader here parses with
// `allow_exceptions = false`, so a truncated file does not raise: it silently becomes an empty
// object. The failure mode is therefore not "an error" but "your history/profiles/watchlist quietly
// vanished", which is exactly what makes it worth fixing centrally.
//
// The pattern is not new to the codebase — poster_memo (server/main.cpp) and the image cache already
// do it, precisely because a corrupt cover memo was judged worse than none. This lifts that proven
// sequence out so the other writers stop being one-off transcriptions of it.
//
// NOTE FOR THE Qt SIDE: client-qt does not link ump_core, and while this header would compile there,
// prefer QSaveFile — same semantics (temp + rename on commit), no <filesystem> dragged into the
// Android build. client-qt/src/ProgressStore.cpp uses it.
#include <chrono>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <thread>
#include <string>
#include <string_view>
#include <vector>

namespace ump {

// Writes `text` to `path` such that `path` is either fully updated or completely untouched.
//
// Returns false when the target was NOT updated — the caller can then warn, and whatever was on disk
// before is still there and still valid. A false return is never "half written".
//
// SCOPE OF THE GUARANTEE. This protects against the process dying — a crash, a kill, an exception
// between writes. It does NOT flush the OS page cache, so a power cut in the wrong millisecond can
// still lose the newest bytes; a full guarantee needs fsync/FlushFileBuffers on both the file and its
// directory, which costs a disk round-trip on every save (and watch progress saves every few
// seconds). The failure this project actually kept hitting is `Stop-Process -Force` from its own
// launcher, which this does cover.
//
// Concurrency: the temp file is a fixed "<path>.tmp", so two writers racing on the SAME path would
// collide. Every current caller is serialised (a mutex, or the single-flight `rebuilding` guard); a
// future unsynchronised writer needs a unique temp name instead.
inline bool writeFileAtomic(const std::string &path, std::string_view text)
{
    if (path.empty())
        return false;
    const std::string tmp = path + ".tmp";
    std::error_code ec;

    std::ofstream f(tmp, std::ios::binary | std::ios::trunc);
    if (!f) {
        std::filesystem::remove(tmp, ec);
        return false;
    }
    f.write(text.data(), static_cast<std::streamsize>(text.size()));
    // Close BEFORE testing good(). The buffer is only flushed on close, and ofstream's destructor
    // swallows a flush failure — so checking good() while still open reports success for a write
    // that never reached the disk (a full volume being the realistic case) and then renames the
    // truncated file over the real one. This is the whole reason the sequence is written out
    // longhand rather than leaning on RAII.
    f.close();
    if (!f.good()) {
        std::filesystem::remove(tmp, ec);
        return false;
    }

    // Same directory as the target, so this is a rename within one filesystem — atomic, and it
    // replaces an existing target rather than failing on it.
    //
    // …on POSIX. On Windows rename is MoveFileEx(MOVEFILE_REPLACE_EXISTING), and replacing a file that
    // someone else currently has OPEN fails with a sharing violation. That is not hypothetical here:
    // the gateway reads these same files from other threads (buildUmediaCatalog reads match_override
    // while a handler writes it), and the read is short. Retry briefly rather than report a failure
    // the caller can do nothing about — and if it still will not go through, leave the ORIGINAL in
    // place and say so, which is the whole contract of this function.
    for (int attempt = 0; attempt < 20; ++attempt) {
        ec.clear();
        std::filesystem::rename(tmp, path, ec);
        if (!ec)
            return true;
        std::this_thread::sleep_for(std::chrono::milliseconds(25));
    }
    std::filesystem::remove(tmp, ec);
    return false;
}

// An append-only journal next to a state file (perf 03.11.2026): a store that rewrote its whole file on
// every change — the watch history on every POST /api/progress, ~90 KB plus its stamps every 5 s while
// something plays — appends ONE line per change here instead, and rewrites the file (writeFileAtomic,
// with its rename retries) only now and then, when it compacts: snapshot first, then clear() the journal.
// A loader reads the snapshot, then replays the journal on top of it.
//
// Same guarantee as writeFileAtomic: an append is handed to the OS (fflush) before the caller answers, so
// it survives the process dying — a crash, `Stop-Process -Force` — and, like every write here, not a power
// cut (no fsync). A line cut short by the process dying mid-write has no newline: readLines() drops it,
// and a caller drops any line it cannot parse. The caller serialises access (one store mutex).
// Narrow paths, like the std::ofstream writers here. Opened on first use, kept open, shared for readers.
class AppendJournal {
public:
    explicit AppendJournal(std::string path) : path_(std::move(path)) {}
    ~AppendJournal() { close(); }
    AppendJournal(const AppendJournal &) = delete;
    AppendJournal &operator=(const AppendJournal &) = delete;

    const std::string &path() const { return path_; }

    // One line (no newline inside). False when it could not be written — the caller then falls back to a
    // full rewrite of its state file.
    bool append(std::string_view line) {
        if (path_.empty()) return false;
        if (!f_) f_ = std::fopen(path_.c_str(), "ab");
        if (!f_) return false;
        const bool ok = std::fwrite(line.data(), 1, line.size(), f_) == line.size()
                     && std::fputc('\n', f_) != EOF && std::fflush(f_) == 0;
        if (!ok) close();   // a half-written line has no newline; the next append starts a fresh line
        else ++lines_;
        return ok;
    }

    // Every complete line on disk, oldest first (a torn last line, without its newline, is left out).
    std::vector<std::string> readLines() const {
        std::vector<std::string> out;
        std::ifstream in(path_, std::ios::binary);
        if (!in) return out;
        std::string text((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
        size_t pos = 0;
        for (size_t nl = text.find('\n', pos); nl != std::string::npos; nl = text.find('\n', pos)) {
            if (nl > pos) out.emplace_back(text, pos, nl - pos);
            pos = nl + 1;
        }
        return out;
    }

    // Empty the journal — only after the snapshot that holds everything in it is safely written.
    bool clear() {
        close();
        std::FILE *t = std::fopen(path_.c_str(), "wb");
        if (!t) return false;
        const bool ok = std::fclose(t) == 0;
        if (ok) lines_ = 0;
        return ok;
    }

    // Lines appended since the last clear() (or since this object was made).
    size_t lines() const { return lines_; }
    void noteExisting(size_t n) { lines_ = n; }   // a loader that replayed n lines still in the file

private:
    void close() {
        if (f_) { std::fclose(f_); f_ = nullptr; }
    }
    std::string path_;
    std::FILE *f_ = nullptr;
    size_t lines_ = 0;
};

} // namespace ump
