#pragma once
// A faster yt-dlp run for a song's audio when signed in (docs/24 «Музыка по голосу быстрее»).
//
// With cookies yt-dlp 2026.08 asks its signed-in clients one after another — web_creator (plus that
// client's config page), tv_downgraded, web_music (plus its config page) — and the Premium opus the
// player gets (itag 774) comes from tv_downgraded. Measured 19.10.2026, `yt-dlp -v`: 3.8 s a track, of
// which ~1.3 s are the other two clients and their config pages. Asking tv_downgraded alone and skipping
// the client configs: 2.8 s, the same itag 774 (web_music is still asked: yt-dlp always adds it for a
// music.youtube.com link once signed in). The watch page itself must stay — without it the request has
// no Data Sync ID and tv_downgraded answers UNPLAYABLE.
//
// A single client must not become a single point of failure when YouTube changes it, so:
//   * the fast answer counts only if it is an audio-only link (mime=audio/…): when tv_downgraded gives
//     nothing, yt-dlp quietly settles for a muxed 360p video (itag 18) — a degraded fast path;
//   * a degraded or failed fast run is followed at once by one ordinary run (yt-dlp's own client set),
//     and if that one works, the fast set is left alone for kFastOffMs;
//   * YouTube's own "no" (bot check, 429), a removed video and a stalled child are answered as they are:
//     asking again right then would only add a request when YouTube is already unhappy.
// Only with cookies and no UMP_YTDLP_EXTRACTOR_ARGS (that one is an explicit choice and is used as is);
// "clip:" keys (music videos) always take the ordinary run.
#include "YtDlp.h"

#include <atomic>
#include <chrono>
#include <iostream>
#include <string>

namespace umpgw {

inline constexpr const char *kYtDlpFastArgs = "youtube:player_client=tv_downgraded;player_skip=configs";

// Did a run come back with an audio-only link? (Pure; unit-tested.)
inline bool ytDlpAudioOnly(const YtDlpRun &r) {
    return r.outcome == YtDlpOutcome::Ok && r.stream.url.find("mime=audio") != std::string::npos;   // mime=audio%2Fwebm
}

// Is a failed fast run worth an ordinary run right away? (Pure; unit-tested.)
inline bool ytDlpFastRetryable(YtDlpOutcome o) {
    switch (o) {
        case YtDlpOutcome::Failed:
        case YtDlpOutcome::NoStream:
        case YtDlpOutcome::Restricted:   // a gate one client hits and another does not
            return true;
        default:                         // Ok (judged by ytDlpAudioOnly), bot check, 429, removed, stalled…
            return false;
    }
}

class YtDlpFastRunner {
public:
    using Run = std::function<YtDlpRun(const YtDlpConfig &, const std::string &key)>;
    static constexpr long long kFastOffMs = 6 * 3600 * 1000LL;

    explicit YtDlpFastRunner(Run run = [](const YtDlpConfig &c, const std::string &k) { return runYtDlp(c, k); })
        : run_(std::move(run)) {}

    // Whether the fast set applies to this configuration at all.
    static bool applies(const YtDlpConfig &cfg) { return !cfg.cookiesFile.empty() && cfg.extractorArgs.empty(); }

    YtDlpRun operator()(const YtDlpConfig &cfg, const std::string &key) {
        if (!applies(cfg) || isClipKey(key) || nowMs() < fastOffUntilMs_.load()) return run_(cfg, key);
        YtDlpConfig fast = cfg;
        fast.extractorArgs = kYtDlpFastArgs;
        YtDlpRun r = run_(fast, key);
        if (ytDlpAudioOnly(r)) return r;
        if (r.outcome != YtDlpOutcome::Ok && !ytDlpFastRetryable(r.outcome)) return r;
        const std::string why = r.outcome == YtDlpOutcome::Ok ? std::string("no audio-only link")
                                                              : ytDlpOutcomeName(r.outcome) + (" | " + r.message);
        YtDlpRun normal = run_(cfg, key);
        if (normal.outcome == YtDlpOutcome::Ok) {
            fastOffUntilMs_.store(nowMs() + kFastOffMs);
            ++fallbacks_;
            std::cout << "ytdlp: " << key << ": the fast client set (" << kYtDlpFastArgs << ") gave " << why
                      << "; the ordinary run worked - ordinary runs only for the next "
                      << kFastOffMs / 3600000 << " h" << std::endl;
            return normal;
        }
        // Neither worked: the client set is not the problem. Hand back the fast run's link if it had one.
        return r.outcome == YtDlpOutcome::Ok ? r : normal;
    }

    long long fallbacks() const { return fallbacks_.load(); }
    long long fastOffUntilMs() const { return fastOffUntilMs_.load(); }

private:
    static long long nowMs() {
        return std::chrono::duration_cast<std::chrono::milliseconds>(
                   std::chrono::system_clock::now().time_since_epoch()).count();
    }
    Run run_;
    std::atomic<long long> fastOffUntilMs_{0};
    std::atomic<long long> fallbacks_{0};
};

} // namespace umpgw
