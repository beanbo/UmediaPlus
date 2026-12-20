#!/usr/bin/env python3
"""Find where the END CREDITS of an episode begin, so the player can offer the next episode right then.

WHY THIS EXISTS
    The next-episode card used to appear a fixed 15 s before the end of the file. Credits on these rips
    run 30-90 s, so the card came up half a minute after the story had already ended — you sat through
    the credits, or reached for the remote and skipped by hand. The gateway now looks at the tail of the
    file ONCE and records the moment the picture cuts to the credits; the television asks for that
    moment when it starts the episode and shows the card exactly there.

HOW IT DECIDES (a pure picture heuristic — no chapters, no external database)
    Sample the last few minutes at 2 fps as small grayscale thumbnails and classify every sample:
      D  "credits-dark": ≥80 % of the pixels near black, ≤12 % midtones, low mean brightness. Black
         frames, white-text-on-black cards AND very dark footage all qualify; an ordinary night scene
         does NOT — real footage is full of midtones and gradients (measured: the darkest shot of a
         Supernatural finale reaches 81 % dark pixels but 15 % midtones; a credits card has 2-8 %).
      B  "black": mean brightness ≤ 2.5 with ≥98.5 % black pixels — a real black frame, not a dark shot.
      T  "text card": a D sample whose picture sits on BLACK (median pixel ≤ 4) and carries sharp
         strokes — the names. The strokes are counted at 3x the thumbnail (480x270), not on the
         thumbnail itself: see TEXT_SCALE for why.
    The credits are the run of D samples in the tail that carries the most text. It must be ≥12 s long
    with ≥4 s of text, and whatever follows it must be short (the distributor's logo, a bumper — not a
    30-second scene: that would make it a title card inside the story) — unless the run is a credits
    roll no title card could pass for (≥30 s long, ≥20 s of names), which may be followed by up to
    3 minutes of other content (a post-credits scene, a next-episode trailer); that content is reported
    as `trail=` so the player can decide not to jump over it. The credits START is the first B or T
    sample of the run, not its first D sample: a finale that fades out over a dark last shot would
    otherwise report the credits up to 12 s early (measured on two of 32 episodes). The moment is then
    refined by decoding a second or two around the coarse boundary at full rate, so the answer is
    frame-accurate. Static black bars (letterbox/pillarbox) are cropped out first, or every frame would
    look "dark".

WHAT IT CANNOT DO
    Credits rolled over live footage (many sitcoms), or over a still — nothing dark to find. It says
    `none` and the player keeps its old fixed 15-second rule for that episode.

MEASURED (this PC): prepared 656x368 / 720x400 H.264 copies take 1.5-2.5 s per episode for an 8-minute
tail (3.7 s before the swscale fix in gray_at), 1080p rips straight off the CDN 9-15 s. Every one of the
39 copies on disk detected, 34-43 s of credits, within ±1.5 s of its neighbours in the season.
«Бункер» (1080p Apple TV+ rips off the CDN) came back `none` on 22 of 27 episodes until version 2: its
credits are small grey type that the 160x90 thumbnail blurs to nothing, while lamps in the show's dark
sets passed for "text" (details at TEXT_SCALE). Version 2 on 7 of them: all found, 61-68 s before the
end, at the cut from the last shot to black (frames either side checked on two). Against version 1 on
everything it already answered — 39 local copies, «Бункер» s01e02, Похищенная s01e01/e04 — the same
millisecond, except three Сверхъестественное episodes whose first card FADES in from black: there
the start moved 1-2 frames (41-83 ms) earlier, still inside the fade.

Usage:
    python tools/detect_credits.py --src <file or http url> [--ua ..] [--referer ..]
                                   [--tail-sec 480] [--fps 2] [--dump <dir>] [--json] [--trace]
Prints ONE result line on stdout, either
    credits <startMs> <durationMs> <fromEndMs> conf=<0..1> text=<s> len=<s> hard=<0|1> trail=<s> v=<n>
    none <durationMs> reason=<why> v=<n>
plus `progress <sec>` lines while it works (the gateway's stall watchdog reads those). The gateway reads
the positional fields, `conf=` and the first token after the duration of a `none` line; new tokens only
ever go at the END of a line. `trail=` = seconds of non-dark content after the credits (logos, a
post-credits scene); `v=` = DETECTOR_VERSION, so answers of an older heuristic can be told apart.
Exit codes: 0 answered (either line), 2 bad arguments, 3 source unreadable.
"""
import argparse, json, os, struct, sys, time, zlib

# The CDN is reachable ONLY directly from this machine; an http(s)_proxy in the environment (the user's
# VPN client sets one) makes libavformat fail with a bare "Immediate exit requested".
for _v in ("HTTP_PROXY", "HTTPS_PROXY", "http_proxy", "https_proxy", "ALL_PROXY", "all_proxy"):
    os.environ.pop(_v, None)

try:
    import av
    import numpy as np
except ImportError as ex:
    print(f"credits: missing dependency ({ex}); pip install av numpy", file=sys.stderr)
    sys.exit(3)

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from prepare_episode import open_input   # cp1251 metadata fallback — same rips, same problem

DETECTOR_VERSION = 2  # 1: text judged on the 160x90 thumbnail; 2: at 480x270, on a black floor

THUMB_W, THUMB_H = 160, 90
# The names are looked for at 3x the thumbnail. Why not on the thumbnail itself: «Бункер» (Apple TV+,
# 1080p) sets its credits in small grey type — at 160x90 a name is a smear 1 px tall, never a strong
# edge (measured: 0.000-0.001 edge share on every card of names in s02e02; text needs 0.004), so the
# real credits carried no "text" at all and 22 of 27 episodes came back `none`. Worse, the show's dark
# sets are lit by small lamps, and at 160x90 a lamp IS a sharp step: dark story scenes scored as text
# cards (s03e02, 3 minutes before the end), won as "the credits", and failed on the minutes of story
# after them (`trailing-content=127-186s`). At 480x270 the two separate cleanly — measured on 14 tails
# of four shows (7 «Бункер», 3 Сверхъестественное, 2 Отчаянные домохозяйки, 2 Похищенная): of 1912
# dark story samples one reaches 0.004 (0.0073, a lone shot of Сверхъестественное 7 minutes before the
# end — harmless, it is no run), all others ≤ 0.0037; the credits measure 0.008-0.027 (median per
# episode) and 84-100 % of their samples count as text; a black frame with the LostFilm watermark
# 0.002-0.003. The larger picture is only rendered for samples dark enough to matter.
TEXT_SCALE = 3
TEXT_W, TEXT_H = THUMB_W * TEXT_SCALE, THUMB_H * TEXT_SCALE

# Classification thresholds (see the module note for where the numbers come from).
DARK_PX = 24          # a pixel below this is "black"
MID_LO, MID_HI = 24, 128
D_DARK_MIN = 0.80     # share of black pixels for a credits-dark sample
D_MID_MAX = 0.12      # share of midtone pixels allowed in one
D_MEAN_MAX = 40.0
B_MEAN_MAX = 2.5      # a black frame: nothing but noise
B_DARK_MIN = 0.985
T_EDGE_MIN = 0.004    # share of strong edges at TEXT_SCALE that marks visible text
T_MEAN_MIN = 1.2
# Names are printed on BLACK: the median pixel is 0-3 on every credits sample of the 14 tails (the type
# covers well under half the picture), while «Бункер»'s dark sets sit at 7-11 (median per episode) — a
# second, independent reason for a lamp-lit scene not to count as text.
T_FLOOR_MAX = 4.0
EDGE_PX = 48
PRECHECK_DARK = 0.6   # fewer black pixels than this (uncropped thumb, bars included): no D after cropping
                      # either, so the TEXT_SCALE render is skipped — most of a tail is lit story

MIN_RUN_S = 12.0      # a credits run must be at least this long ...
MIN_TEXT_S = 4.0      # ... and carry at least this much text
MAX_TRAIL_S = 60.0    # non-dark content allowed AFTER the credits (logo, bumper) — more = not credits ...
# ... unless the run is an unmistakable credits roll (no title card inside a story is 30 s of names on
# black), which may be followed by a post-credits scene or a next-episode trailer of up to 3 minutes.
# Measured runs (length / seconds of names): «Бункер» 48-60 / 30-38, Отчаянные домохозяйки 39-40 /
# 27-31, Похищенная 84-86 / 72-75; Сверхъестественное (25-28 / 21-24) is short of it and does not need
# it (its trail is 6.5-8.5 s).
LONG_RUN_S = 30.0
LONG_TEXT_S = 20.0
MAX_TRAIL_LONG_S = 180.0
BLIP_S = 1.0          # a non-dark flicker inside a run shorter than this does not split it
HARD_CUT_MOTION = 8.0 # mean pixel change at the boundary sample that counts as a hard cut


def source_options(ua, referer):
    headers = ""
    if ua:
        headers += f"User-Agent: {ua}\r\n"
    if referer:
        headers += f"Referer: {referer}\r\n"
    opts = {"reconnect": "1", "reconnect_streamed": "1", "reconnect_delay_max": "5"}
    if headers:
        opts["headers"] = headers
    return opts


def container_duration(ic, vs):
    if ic.duration:
        return float(ic.duration / av.time_base)
    if vs.duration and vs.time_base:
        return float(vs.duration * vs.time_base)
    return 0.0


def write_png(path, arr):
    """Minimal PNG writer (gray or rgb uint8) — no Pillow in the gateway's Python."""
    arr = np.ascontiguousarray(arr)
    h, w = arr.shape[:2]
    color = 0 if arr.ndim == 2 else 2
    raw = b"".join(b"\x00" + arr[y].tobytes() for y in range(h))

    def chunk(tag, data):
        return struct.pack(">I", len(data)) + tag + data + struct.pack(">I", zlib.crc32(tag + data) & 0xffffffff)

    with open(path, "wb") as f:
        f.write(b"\x89PNG\r\n\x1a\n" + chunk(b"IHDR", struct.pack(">IIBBBBB", w, h, 8, color, 0, 0, 0))
                + chunk(b"IDAT", zlib.compress(raw, 6)) + chunk(b"IEND", b""))


_SCALERS = {}


def gray_at(fr, w, h):
    """The frame as a w x h gray array, through ONE swscale context per output size. frame.reformat()
    builds a fresh context on every call: 2.8 ms each, measured — 2.8 of the 3.7 s the whole analysis of
    a local copy used to take, and twice that once the text is also looked for at TEXT_SCALE. A kept
    reformatter costs ~0.1 ms and returns the identical pixels (checked on 200 frames)."""
    r = _SCALERS.get((w, h))
    if r is None:
        try:
            from av.video.reformatter import VideoReformatter
            r = VideoReformatter()
        except Exception:          # a PyAV without it: the slow path, same result
            r = False
        _SCALERS[(w, h)] = r
    if r is False:
        return fr.reformat(width=w, height=h, format="gray").to_ndarray()
    return r.reformat(fr, width=w, height=h, format="gray").to_ndarray()


def edge_map(fr):
    """Strong edges of the frame rendered at TEXT_SCALE, counted per thumbnail pixel: an (THUMB_H, THUMB_W)
    uint8 map of 0..2*TEXT_SCALE² — pooled onto the thumbnail grid so the letterbox crop, which is found
    on the thumbnails, applies to it unchanged."""
    g = gray_at(fr, TEXT_W, TEXT_H).astype(np.int16)
    e = np.zeros((TEXT_H, TEXT_W), np.uint8)
    e[:, :-1] += np.abs(np.diff(g, axis=1)) > EDGE_PX
    e[:-1, :] += np.abs(np.diff(g, axis=0)) > EDGE_PX
    return e.reshape(THUMB_H, TEXT_SCALE, THUMB_W, TEXT_SCALE).sum(axis=(1, 3), dtype=np.uint8)


def frame_features(fr):
    """(gray thumbnail, edge map). The edge map is only rendered when the thumbnail is dark enough that
    the sample could be credits (a bright one cannot be D however it is cropped); zeros otherwise."""
    thumb = gray_at(fr, THUMB_W, THUMB_H)
    if (thumb < DARK_PX).mean() >= PRECHECK_DARK:
        return thumb, edge_map(fr)
    return thumb, np.zeros((THUMB_H, THUMB_W), np.uint8)


def sample_tail(ic, vs, start_s, fps, progress=None):
    """Decode from start_s to the end, keeping one gray thumbnail (+ its edge map) every 1/fps seconds."""
    ic.seek(int(start_s * av.time_base), backward=True, any_frame=False)
    step = 1.0 / fps
    next_t = start_s
    times, thumbs, edges = [], [], []
    n = 0
    for fr in ic.decode(vs):
        if fr.pts is None:
            continue
        t = float(fr.pts * vs.time_base)
        if t < next_t:
            continue
        next_t += step
        times.append(t)
        g, e = frame_features(fr)
        thumbs.append(g)
        edges.append(e)
        n += 1
        if progress and n % 120 == 0:
            progress(t)
    if not thumbs:
        empty = np.zeros((0, THUMB_H, THUMB_W), np.uint8)
        return np.zeros(0, np.float64), empty, empty.copy()
    return np.array(times, dtype=np.float64), np.stack(thumbs), np.stack(edges)


def apply_crop(a, crop):
    top, bottom, left, right = crop
    h, w = a.shape[-2:]
    return a[..., top:h - bottom, left:w - right]


def crop_bars(thumbs):
    """Drop static black borders. Returns (thumbs, (top, bottom, left, right))."""
    if thumbs.shape[0] < 4:
        return thumbs, (0, 0, 0, 0)
    bright = np.percentile(thumbs, 90, axis=0)          # a bar is black in (nearly) every frame
    rows = bright.mean(axis=1)
    cols = bright.mean(axis=0)
    h, w = thumbs.shape[1:]

    def leading(v, limit):
        k = 0
        while k < limit and v[k] < 10:
            k += 1
        return k

    top = leading(rows, h // 3)
    bottom = leading(rows[::-1], h // 3)
    left = leading(cols, w // 3)
    right = leading(cols[::-1], w // 3)
    if top + bottom + left + right == 0:
        return thumbs, (0, 0, 0, 0)
    return thumbs[:, top:h - bottom, left:w - right], (top, bottom, left, right)


def stats(g, e):
    """Per-sample (mean, dark, mid, edge, floor) for an (n, h, w) int16 thumbnail array and its (n, h, w)
    edge maps. `edge` = share of strong edges at TEXT_SCALE, `floor` = the median pixel."""
    n, h, w = g.shape
    npx = float(h * w)
    dark = (g < DARK_PX).sum(axis=(1, 2)) / npx
    mid = ((g >= MID_LO) & (g < MID_HI)).sum(axis=(1, 2)) / npx
    mean = g.mean(axis=(1, 2))
    floor = np.median(g.reshape(n, -1), axis=1) if n else np.zeros(0)
    edge = e.sum(axis=(1, 2), dtype=np.int64) / (2.0 * TEXT_SCALE * TEXT_SCALE * npx)
    return mean, dark, mid, edge, floor


def classes(mean, dark, mid, edge, floor):
    D = (dark >= D_DARK_MIN) & (mid <= D_MID_MAX) & (mean <= D_MEAN_MAX)
    B = (mean <= B_MEAN_MAX) & (dark >= B_DARK_MIN)
    T = D & (edge >= T_EDGE_MIN) & (floor <= T_FLOOR_MAX) & (mean >= T_MEAN_MIN)
    return D, B, T


def classify(thumbs, edges):
    g = thumbs.astype(np.int16)
    mean, dark, mid, edge, floor = stats(g, edges)
    motion = np.zeros(g.shape[0])
    if g.shape[0] > 1:
        motion[1:] = np.abs(g[1:] - g[:-1]).mean(axis=(1, 2))
    D, B, T = classes(mean, dark, mid, edge, floor)
    return D, B, T, mean, dark, mid, edge, floor, motion


def is_credits_frame(gray, edges):
    """Frame-level test used by the refinement pass: a black frame or a text card."""
    mean, dark, mid, edge, floor = stats(gray.astype(np.int16)[None], edges[None])
    D, B, T = classes(mean, dark, mid, edge, floor)
    return bool(B[0] or T[0])


def runs_of(mask):
    """[(start, end)] index ranges (inclusive) of consecutive True."""
    out, start = [], None
    for i, v in enumerate(mask):
        if v and start is None:
            start = i
        elif not v and start is not None:
            out.append((start, i - 1)); start = None
    if start is not None:
        out.append((start, len(mask) - 1))
    return out


def close_blips(D, blip):
    """Fill non-D holes of at most `blip` samples that sit between D samples."""
    D = D.copy()
    for s, e in runs_of(~D):
        if s > 0 and e < len(D) - 1 and (e - s + 1) <= blip:
            D[s:e + 1] = True
    return D


def analyse(times, D, B, T, motion, fps):
    """Pick the credits run. Returns (start_index, info) or (None, reason)."""
    if len(times) < int(MIN_RUN_S * fps):
        return None, "tail-too-short"
    Dc = close_blips(D, int(round(BLIP_S * fps)))
    runs = runs_of(Dc)
    best, best_text = None, 0.0
    for s, e in runs:
        length = (e - s + 1) / fps
        text = T[s:e + 1].sum() / fps
        if length >= MIN_RUN_S and text >= MIN_TEXT_S and text > best_text:
            best, best_text = (s, e), text
    if best is None:
        return None, "no-credits-run"
    s, e = best
    trailing = (~Dc[e + 1:]).sum() / fps
    if trailing > MAX_TRAIL_S:
        roll = (e - s + 1) / fps >= LONG_RUN_S and best_text >= LONG_TEXT_S
        if not roll or trailing > MAX_TRAIL_LONG_S:
            return None, f"trailing-content={trailing:.0f}s"
    # The credits begin at the first BLACK frame or TEXT card of the run — dark footage that leads into
    # them (a fade-out, a night shot) is still the story.
    while s <= e and not (B[s] or T[s]):
        s += 1
    if s > e:
        return None, "no-black-or-text"
    if s == 0:
        return None, "tail-all-dark"
    hard = bool(motion[s] >= HARD_CUT_MOTION)
    length = (e - s + 1) / fps
    conf = 0.5 + 0.3 * min(1.0, best_text / 10.0) + (0.2 if hard else 0.0)
    if trailing > MAX_TRAIL_S:
        conf -= 0.2          # the story may go on after these credits: nothing should jump on this blindly
    return s, {"text": float(best_text), "len": length, "hard": hard, "conf": conf, "trailing": float(trailing),
               "end": e}


def refine(ic, vs, t_prev, t_coarse, crop, dump=None):
    """Decode [t_prev-0.3, t_coarse+0.6] at full rate; return the pts of the first frame of the final credits run."""
    try:
        vs.codec_context.skip_frame = "DEFAULT"
    except Exception:
        pass
    lo, hi = max(0.0, t_prev - 0.3), t_coarse + 0.6
    ic.seek(int(lo * av.time_base), backward=True, any_frame=False)
    frames = []            # (t, credits?)
    last_story = None      # native rgb of the last non-credits frame (for --dump)
    first_credits = None
    for fr in ic.decode(vs):
        if fr.pts is None:
            continue
        t = float(fr.pts * vs.time_base)
        if t < lo:
            continue
        if t > hi:
            break
        g, em = frame_features(fr)
        c = is_credits_frame(apply_crop(g, crop), apply_crop(em, crop))
        frames.append((t, c))
        if dump is not None:
            if not c:
                last_story = (t, fr.to_ndarray(format="rgb24")); first_credits = None
            elif first_credits is None:
                first_credits = (t, fr.to_ndarray(format="rgb24"))
    if not frames or not any(not c for _, c in frames):
        return t_coarse, frames
    idx = len(frames)                      # first frame of the trailing credits run
    while idx > 0 and frames[idx - 1][1]:
        idx -= 1
    if idx >= len(frames):
        return t_coarse, frames
    if dump is not None:
        os.makedirs(dump, exist_ok=True)
        if last_story is not None:
            write_png(os.path.join(dump, f"before_{last_story[0]:.3f}.png"), last_story[1])
        if first_credits is not None:
            write_png(os.path.join(dump, f"after_{first_credits[0]:.3f}.png"), first_credits[1])
    return frames[idx][0], frames


def detect(src, ua="", referer="", tail_sec=480.0, fps=2.0, dump=None, progress=None, trace=None):
    opts = source_options(ua, referer)
    ic = open_input(src, opts)
    try:
        vs = ic.streams.video[0]
        vs.thread_type = "AUTO"
        duration = container_duration(ic, vs)
        if duration <= 0:
            return {"found": False, "durationMs": 0, "reason": "no-duration"}
        start = max(0.0, duration - tail_sec)
        # Reference frames only: B-frames are half of these rips and add nothing at 2 samples/s.
        try:
            vs.codec_context.skip_frame = "NONREF"
        except Exception:
            pass
        times, thumbs, edges = sample_tail(ic, vs, start, fps, progress)
        if thumbs.shape[0] == 0:
            return {"found": False, "durationMs": int(duration * 1000), "reason": "no-frames"}
        thumbs, crop = crop_bars(thumbs)
        edges = apply_crop(edges, crop)
        D, B, T, mean, dark, mid, edge, floor, motion = classify(thumbs, edges)
        if trace:
            trace("       t  toEnd   mean  dark   mid   edge floor motion DBT")
            for i in range(len(times)):
                trace(f"{times[i]:8.1f} {duration - times[i]:6.1f} {mean[i]:6.1f} {dark[i]:5.2f} {mid[i]:5.2f} "
                      f"{edge[i]:6.4f} {floor[i]:5.0f} {motion[i]:6.1f} "
                      f"{'D' if D[i] else '.'}{'B' if B[i] else '.'}{'T' if T[i] else '.'}")
        idx, info = analyse(times, D, B, T, motion, fps)
        if idx is None:
            return {"found": False, "durationMs": int(duration * 1000), "reason": info, "crop": crop}
        t_prev = times[idx - 1]
        t_start, _ = refine(ic, vs, t_prev, times[idx], crop, dump)
        end_t = min(duration, times[info["end"]] + 1.0 / fps)
        return {"found": True, "startMs": int(round(t_start * 1000)), "durationMs": int(round(duration * 1000)),
                "fromEndMs": int(round((duration - t_start) * 1000)), "confidence": round(info["conf"], 2),
                "textSec": round(info["text"], 1), "lenSec": round(info["len"], 1), "hardCut": info["hard"],
                "trailingSec": round(info["trailing"], 1), "creditsEndMs": int(round(end_t * 1000)), "crop": crop}
    finally:
        ic.close()


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--src", required=True); ap.add_argument("--ua", default=""); ap.add_argument("--referer", default="")
    ap.add_argument("--tail-sec", type=float, default=480.0); ap.add_argument("--fps", type=float, default=2.0)
    ap.add_argument("--dump", default=None, help="write the frames on both sides of the cut as PNG here")
    ap.add_argument("--json", action="store_true"); ap.add_argument("--trace", action="store_true")
    a = ap.parse_args()
    if a.tail_sec <= 0 or a.fps <= 0:
        print("credits: --tail-sec and --fps must be positive", file=sys.stderr)
        return 2
    t0 = time.time()

    def report(t):
        print(f"progress {t:.0f}", flush=True)

    try:
        r = detect(a.src, a.ua, a.referer, a.tail_sec, a.fps, a.dump, report,
                   (lambda line: print(line, file=sys.stderr)) if a.trace else None)
    except Exception as ex:
        print(f"credits: source unreadable: {ex}", file=sys.stderr)
        return 3
    r["seconds"] = round(time.time() - t0, 1)
    r["version"] = DETECTOR_VERSION
    if r["found"]:
        print(f"credits {r['startMs']} {r['durationMs']} {r['fromEndMs']} conf={r['confidence']} "
              f"text={r['textSec']} len={r['lenSec']} hard={1 if r['hardCut'] else 0} "
              f"trail={r['trailingSec']} v={DETECTOR_VERSION}", flush=True)
    else:
        print(f"none {r['durationMs']} reason={r['reason']} v={DETECTOR_VERSION}", flush=True)
    if a.json:
        print(json.dumps(r), flush=True)
    return 0


if __name__ == "__main__":
    sys.exit(main())
