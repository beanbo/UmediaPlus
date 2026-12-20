#!/usr/bin/env python3
"""Find the OPENING of an episode — the title sequence, the distributor's leader, the recap — by comparing
it with other episodes of the same show.

WHY THIS EXISTS
    «Пропустить интро» used to be a fixed rule: a button during the first 90 s that jumps 85 s ahead.
    On these shows the title sequence sits anywhere from 2 to 16 minutes in (after a cold open of any
    length) and lasts anywhere from 5 s («Сверхъестественное», a title card) to 113 s («Бункер»), so
    the button was mostly wrong, and nothing could be skipped automatically.

HOW IT DECIDES (no chapters, no database: the show's own episodes)
    Every episode is reduced ONCE to a stream of perceptual hashes — one 64-bit dHash of a 9x8 gray
    thumbnail every 1/4 s, for the whole file — kept next to the gateway's other state. Anything that
    is the same footage in two episodes then shows up as a diagonal run of matching hashes between
    their streams. A flat picture (black, a fade) is NEUTRAL: it never counts as a match (every black
    frame equals every other) but does not break a run either — title sequences are full of them
    («Бункер»'s dark CG opening fell apart into 10-20 s pieces until this). Three kinds of run are told
    apart by WHERE they sit:
      leader  — the same seconds at the very start of both episodes (a distributor's bumper: LostFilm's
                runs 15 s on «Сверхъестественное»);
      intro   — the longest run shared with the show's other episodes, anywhere in the first 25 min,
                long enough not to be a reused establishing shot (≥3 s; ≥10 s when it sits in the
                first 90 s, where two episodes' recaps of the same earlier episode share clips);
      recap   — runs in this episode's first minutes that match the BODY of an EARLIER episode
                ("previously on" is literally footage of it). Earlier only: a later episode's recap
                contains THIS episode's story, and the match would run the wrong way.
    Several siblings vote: an intro reported by two or more of them at the same place in this episode
    is EXACT and may be skipped on its own; one sibling's word only earns the button.

MEASURED (this PC): hashing a prepared 656x368 copy 8-10 s per episode (reference frames only), a 1080p
mkv off the cache 45 s; matching against three siblings 7-13 s. Found: the LostFilm leader on every
«Сверхъестественное» episode, its title card (5 s) at 129, 183, 230 and 326 s of four episodes (3 of 3
siblings each), «Отчаянные домохозяйки»'s 7 s title at 158-196 s (3 of 3), «Бункер»'s title sequence
at 365, 484 and 932 s.

Usage:
    python tools/detect_intro.py --key <episode key> --store <dir> [--src <file or url> --ua .. --referer ..]
                                 [--siblings key1,key2,..] [--json] [--dump <dir>] [--trace]
The hash stream of <key> is read from <store>/<sanitized key>.json and built from --src when absent or
stale (no --src and no stream: exit 3). Siblings are other keys whose streams exist in the store;
missing ones are skipped. Prints ONE answer line:
    segments {"intro":{"startMs","endMs","siblings"},"leader":{"endMs","siblings"},
              "recap":{"startMs","endMs"},"siblings":<n>,"durationMs":..,"v":1}
    none {"reason":"..","siblings":<n>,"durationMs":..,"v":1}
plus `progress <sec>` lines while hashing (the gateway's stall watchdog reads those).
Exit codes: 0 answered, 2 bad arguments, 3 source unreadable.
"""
import argparse, json, os, re, sys, time

for _v in ("HTTP_PROXY", "HTTPS_PROXY", "http_proxy", "https_proxy", "ALL_PROXY", "all_proxy"):
    os.environ.pop(_v, None)

try:
    import av
    import numpy as np
except ImportError as ex:
    print(f"intro: missing dependency ({ex}); pip install av numpy", file=sys.stderr)
    sys.exit(3)

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from prepare_episode import open_input          # cp1251 metadata fallback — same rips, same problem
from detect_credits import gray_at, write_png, source_options, container_duration

DETECTOR_VERSION = 2
STREAM_VERSION = 3       # format of the stored hash stream; bump = every stream is rebuilt
FPS = 4.0                # samples per second of content
PRE_W, PRE_H = 32, 18    # the picture is first kept at this size, so static black bars can be found ...
HASH_W, HASH_H = 9, 8    # ... and cropped away before the dHash: 9x8 gray -> 8x8 horizontal gradient bits.
                         # With the bars left in, a flat title card on a letterboxed 1080p rip had a std of
                         # 64 (the bars' edges) and a hash made of compression noise: «Бункер»'s closing
                         # "SILO" card never matched between episodes and was cut off the title sequence.
TEXTURE_MIN = 2.5        # std of the 9x8 gray below this = flat picture: neutral, never a match

MAX_DIST = 10            # Hamming distance (of 64) that still counts as the same frame
GAP_SAMPLES = 2          # textured mismatches this short inside a run do not break it (0.5 s)
NEUTRAL_HOLE_S = 30.0    # flat picture this long INSIDE a run does not break it: both episodes showing
                         # nothing at the same offsets is the same slow fade («Бункер»'s title fades
                         # through black for 10+ s and split in two at 8)
NEUTRAL_TAIL_S = 8.0     # ... and a run reaches over this much MUTUALLY flat picture at its end (a card, black)
MIN_DENSITY = 0.6        # share of matches among the run's non-neutral samples
MIN_MATCH_SHARE = 0.25   # ... and matches must make up this much of the run's length
INTRO_WINDOW_S = 1500.0  # the title sequence lives in the first 25 min (measured: up to 15.5 min)
INTRO_WINDOW_FRAC = 0.50 # ... and never in the second half of an episode (keeps 22-min shows' end credits out)
MIN_INTRO_S = 3.0
MIN_INTRO_EARLY_S = 10.0 # short runs in the first EARLY_S can be shared recap clips: accept only with >=3 siblings
EARLY_S = 90.0
EARLY_CONSENSUS_SIBLINGS = 3
STATIC_BOX_MIN = 0.45    # bounding-box match density above this = static/near-static shot (not moving video) ...
STATIC_MAX_MEAN_DIST = 5.5  # ... which needs tight Hamming distance so unrelated static gradients at d=9..10 never match
MAX_INTRO_CANDS = 5      # keep top N non-overlapping intro candidates per sibling so one recap clip never hides the intro
LEADER_MAX_START_S = 2.0 # a run starting here in BOTH episodes is the distributor's leader
LEADER_CHAIN_GAP_S = 3.0 # ... chained over holes this long (a black beat inside the bumper)
LEADER_MAX_S = 25.0
MIN_LEADER_S = 3.0
RECAP_WINDOW_S = 240.0   # "previously on" sits in the first minutes ...
RECAP_MAX_START_S = 75.0 # ... and begins within this of the leader's end
MIN_RECAP_RUN_S = 1.5    # a recap clip (the reused establishing shots of a suburb measure 0.75-1.25 s)
MIN_RECAP_TOTAL_S = 3.0  # distinct matched footage a recap must add up to («Бункер» s3e8 recaps s3e7 in 3.5 s)
RECAP_MAX_GAP_S = 20.0   # clips of one recap are at most this far apart (the ones in between come from
                         # episodes not on this disk); a later lone clip is a coincidence, not the recap
RECAP_PIECE_MIN_S = 2.5  # a piece that EXTENDS the recap must carry this much matched footage (distinct
                         # clips, or one of RECAP_PIECE_CLIP_S): with five siblings on disk, «Отчаянные
                         # домохозяйки» s7e9 collected lone 1.25-2 s look-alikes of its suburb at 55, 77,
                         # 110 and 145 s, and they chained the recap on to 146 s where it ends at 46
RECAP_PIECE_CLIP_S = 2.5
RECAP_LEADER_JOIN_S = 75.0  # a recap whose first KNOWN clip sits this close to the leader starts right after
                            # it: the clips before it come from episodes not on this disk (a recap never
                            # follows a cold open; «Бункер» s3e9's first clip of s3e7 sits 66 s in)
RECAP_SPAN_MAX_S = 180.0


def sanitize(key):
    """Same rule as the gateway's manifests: every byte that is not ASCII alphanumeric becomes '_'."""
    return "".join(chr(b) if chr(b).isascii() and chr(b).isalnum() else "_" for b in key.encode("utf-8"))


def stream_path(store, key):
    return os.path.join(store, sanitize(key) + ".json")


def episode_of(key):
    """(season, episode) from "<series>|<s>|<e>", or None."""
    m = re.match(r"^.*\|(\d+)\|(\d+)$", key)
    return (int(m.group(1)), int(m.group(2))) if m else None


# ---- hashing -------------------------------------------------------------------------------------

_POP = np.array([bin(i).count("1") for i in range(256)], dtype=np.uint8)
_WEIGHTS = (1 << np.arange(64, dtype=np.uint64)).astype(np.uint64)


def bars_of(thumbs):
    """Static black borders of an (n, PRE_H, PRE_W) stack: (top, bottom, left, right) rows/cols to drop."""
    if thumbs.shape[0] < 8:
        return 0, 0, 0, 0
    bright = np.percentile(thumbs, 90, axis=0)          # a bar is black in (nearly) every frame
    rows, cols = bright.mean(axis=1), bright.mean(axis=0)

    def leading(v, limit):
        k = 0
        while k < limit and v[k] < 10:
            k += 1
        return k

    return (leading(rows, PRE_H // 4), leading(rows[::-1], PRE_H // 4),
            leading(cols, PRE_W // 4), leading(cols[::-1], PRE_W // 4))


def area_resize(a, w, h):
    """(n, H, W) uint8 -> (n, h, w) float64 by box averaging (an integral image, so any H, W will do)."""
    n, H, W = a.shape
    I = np.zeros((n, H + 1, W + 1), np.float64)
    I[:, 1:, 1:] = a.astype(np.float64).cumsum(axis=1).cumsum(axis=2)
    ys = [int(round(v)) for v in np.linspace(0, H, h + 1)]
    xs = [int(round(v)) for v in np.linspace(0, W, w + 1)]
    out = np.empty((n, h, w))
    for j in range(h):
        y0, y1 = ys[j], max(ys[j] + 1, ys[j + 1])
        for i in range(w):
            x0, x1 = xs[i], max(xs[i] + 1, xs[i + 1])
            out[:, j, i] = (I[:, y1, x1] - I[:, y0, x1] - I[:, y1, x0] + I[:, y0, x0]) / float((y1 - y0) * (x1 - x0))
    return out


def hashes_of(thumbs):
    """(hashes[uint64], std[uint8]) of an (n, PRE_H, PRE_W) stack, bars cropped."""
    top, bottom, left, right = bars_of(thumbs)
    g = area_resize(thumbs[:, top:PRE_H - bottom, left:PRE_W - right], HASH_W, HASH_H)
    bits = (g[:, :, 1:] > g[:, :, :-1]).reshape(g.shape[0], -1).astype(np.uint64)
    hashes = (bits * _WEIGHTS[None, :]).sum(axis=1).astype(np.uint64)
    stds = np.clip(np.round(g.std(axis=(1, 2)) * 4), 0, 255).astype(np.uint8)   # quarter-levels
    return hashes, stds, (top, bottom, left, right)


def hash_source(src, ua="", referer="", progress=None):
    """Decode the whole file; return (duration_s, times[s], hashes[uint64], std[uint8], crop)."""
    ic = open_input(src, source_options(ua, referer))
    try:
        vs = ic.streams.video[0]
        vs.thread_type = "AUTO"
        try:
            vs.codec_context.skip_frame = "NONREF"      # B-frames add nothing at 4 samples/s
        except Exception:
            pass
        duration = container_duration(ic, vs)
        step = 1.0 / FPS
        next_t = 0.0
        times, thumbs = [], []
        n = 0
        for fr in ic.decode(vs):
            if fr.pts is None:
                continue
            t = float(fr.pts * vs.time_base)
            if t < next_t:
                continue
            next_t += step
            thumbs.append(gray_at(fr, PRE_W, PRE_H))
            times.append(t)
            n += 1
            if progress and n % 480 == 0:
                progress(t)
        if duration <= 0 and times:
            duration = times[-1] + step
        if not thumbs:
            return duration, np.zeros(0, np.float64), np.zeros(0, np.uint64), np.zeros(0, np.uint8), (0, 0, 0, 0)
        hashes, stds, crop = hashes_of(np.stack(thumbs))
        return duration, np.array(times, np.float64), hashes, stds, crop
    finally:
        ic.close()


def save_stream(path, duration, times, hashes, stds, crop=(0, 0, 0, 0)):
    os.makedirs(os.path.dirname(path) or ".", exist_ok=True)
    doc = {"v": STREAM_VERSION, "fps": FPS, "durationMs": int(round(duration * 1000)), "n": int(len(times)),
           "crop": list(int(c) for c in crop),
           "timesMs": [int(round(t * 1000)) for t in times],
           "hashes": "".join(f"{int(h):016x}" for h in hashes),
           "std": "".join(f"{int(s):02x}" for s in stds)}
    tmp = path + ".part"
    with open(tmp, "w", encoding="utf-8") as f:
        json.dump(doc, f, separators=(",", ":"))
    os.replace(tmp, path)


def load_stream(path):
    with open(path, "r", encoding="utf-8") as f:
        doc = json.load(f)
    if doc.get("v") != STREAM_VERSION or doc.get("fps") != FPS:
        return None
    n = int(doc["n"])
    hx, sx = doc["hashes"], doc["std"]
    hashes = np.array([int(hx[i * 16:(i + 1) * 16], 16) for i in range(n)], np.uint64)
    std = np.array([int(sx[i * 2:(i + 1) * 2], 16) for i in range(n)], np.float64) / 4.0
    times = np.array(doc["timesMs"], np.float64) / 1000.0
    return {"durationMs": int(doc["durationMs"]), "times": times, "hashes": hashes, "tex": std >= TEXTURE_MIN}


# ---- matching ------------------------------------------------------------------------------------

def intro_window_s(duration_ms):
    """Upper time limit (s) for searching an episode's title sequence."""
    dur_s = float(duration_ms or 0) / 1000.0
    if dur_s <= 0:
        return INTRO_WINDOW_S
    return min(INTRO_WINDOW_S, dur_s * INTRO_WINDOW_FRAC)


def match_matrices(A, B, lo_a=0, hi_a=None, lo_b=0, hi_b=None):
    """(match, neutral, both_flat): boolean (n, m) for A[lo_a:hi_a] vs B[lo_b:hi_b].
    match = same picture (both textured, distance <= MAX_DIST);
    neutral = at least one side is flat (bridges slight fade-level skew inside a run);
    both_flat = both sides are flat (the only frames a run's head/tail may extend into, so one
    episode's black fade never stretches another episode's bright post-intro scene)."""
    ha, hb = A["hashes"][lo_a:hi_a], B["hashes"][lo_b:hi_b]
    ta, tb = A["tex"][lo_a:hi_a], B["tex"][lo_b:hi_b]
    n, m = len(ha), len(hb)
    M = np.zeros((n, m), bool)
    chunk = max(1, 4_000_000 // max(1, m))
    for i0 in range(0, n, chunk):
        x = np.bitwise_xor(ha[i0:i0 + chunk, None], hb[None, :])
        d = _POP[x.view(np.uint8).reshape(x.shape[0], m, 8)].sum(axis=2, dtype=np.uint8)
        M[i0:i0 + chunk] = d <= MAX_DIST
    N = ~(ta[:, None] & tb[None, :])
    BF = (~ta[:, None]) & (~tb[None, :])
    M &= ~N
    return M, N, BF


def run_mean_dist(A, B, a0, a1, b0, b1):
    """Mean Hamming distance across mutually textured diagonal samples of a candidate run."""
    L = min(a1 - a0 + 1, b1 - b0 + 1)
    if L <= 0:
        return 64.0
    ha, hb = A["hashes"][a0:a0 + L], B["hashes"][b0:b0 + L]
    both = A["tex"][a0:a0 + L] & B["tex"][b0:b0 + L]
    if not both.any():
        return 64.0
    x = np.bitwise_xor(ha[both], hb[both])
    d = _POP[x.view(np.uint8).reshape(-1, 8)].sum(axis=1)
    return float(d.mean())


def runs_on_diagonal(match, neutral, min_len, gap=GAP_SAMPLES, neutral_max=int(NEUTRAL_HOLE_S * FPS),
                     tail_max=int(NEUTRAL_TAIL_S * FPS), both_flat=None):
    """[(start, end_inclusive, matches)] on one diagonal: holes of <=gap textured mismatches, or of flat
    picture up to neutral_max long, are bridged; a run starts on a match and reaches over up to tail_max
    mutually-flat samples past its last one."""
    idx = np.flatnonzero(match)
    if idx.size < 2 or idx.size * 4 < min_len:
        return []
    bad = ~(match | neutral)
    bad_cum = np.concatenate(([0], np.cumsum(bad)))
    hole_len = np.diff(idx) - 1
    bad_in = bad_cum[idx[1:]] - bad_cum[idx[:-1] + 1]
    cuts = np.flatnonzero((bad_in > gap) | (hole_len > neutral_max)) + 1
    tail_ok = neutral if both_flat is None else both_flat
    out = []
    n = len(match)
    for grp in np.split(idx, cuts):
        s, e = int(grp[0]), int(grp[-1])
        length = e - s + 1
        if length < min_len:
            continue
        matches = grp.size
        nonneutral = length - int(neutral[s:e + 1].sum())
        if matches / max(1, nonneutral) < MIN_DENSITY or matches < MIN_MATCH_SHARE * length:
            continue
        # The same footage goes on while BOTH pictures are flat: a title card on a plain ground, the
        # black the sequence fades into. Never extend into textured footage on one side just because
        # the other episode faded to black early («Заветы» e1 stretched e2..e7 by +7 s until this).
        ext = 0
        while e + 1 < n and tail_ok[e + 1] and ext < tail_max:
            e += 1; ext += 1
        ext = 0
        while s - 1 >= 0 and tail_ok[s - 1] and ext < int(FPS):
            s -= 1; ext += 1
        out.append((s, e, matches))
    return out


def common_runs(M, N, min_len_samples, lo_a=0, hi_a=None, lo_b=0, hi_b=None, offsets=None, BF=None):
    """Diagonal match runs between A[lo_a:hi_a] and B[lo_b:hi_b] as (a0, a1, b0, b1, matches), longest
    first. `offsets` restricts the diagonals (b - a) considered."""
    n, m = M.shape
    hi_a = n if hi_a is None else min(n, hi_a)
    hi_b = m if hi_b is None else min(m, hi_b)
    if hi_a <= lo_a or hi_b <= lo_b:
        return []
    sub, subn = M[lo_a:hi_a, lo_b:hi_b], N[lo_a:hi_a, lo_b:hi_b]
    subb = BF[lo_a:hi_a, lo_b:hi_b] if BF is not None else None
    sn, sm = sub.shape
    if offsets is None:
        # Exact pre-filter: runs_on_diagonal requires idx.size >= max(2, ceil(min_len/4)).
        rs, cs = np.nonzero(sub)
        if rs.size == 0:
            return []
        counts = np.bincount(cs - rs + (sn - 1), minlength=sn + sm - 1)
        need = max(2, (min_len_samples + 3) // 4)
        rng = [int(i) - (sn - 1) for i in np.flatnonzero(counts >= need)]
    else:
        rng = [o for o in offsets if -(sn - 1) <= o < sm]
    found = []
    for off in rng:
        diag, dneu = np.diagonal(sub, offset=off), np.diagonal(subn, offset=off)
        dbf = np.diagonal(subb, offset=off) if subb is not None else None
        for (s, e, matches) in runs_on_diagonal(diag, dneu, min_len_samples, both_flat=dbf):
            a0, b0 = (s, s + off) if off >= 0 else (s - off, s)
            L = e - s
            found.append((a0 + lo_a, a0 + L + lo_a, b0 + lo_b, b0 + L + lo_b, matches))
    found.sort(key=lambda r: -(r[1] - r[0]))
    return found


def suppress(found):
    """Drop runs whose A range overlaps a longer one already kept."""
    kept = []
    for f in found:
        if any(not (f[1] < k[0] or f[0] > k[1]) for k in kept):
            continue
        kept.append(f)
    return kept


def idx_at(times, sec):
    return int(np.searchsorted(times, sec))


def analyse_pair(X, B, earlier, trace=None):
    """What this episode (X) shares with one sibling (B): leader end, intro candidates
    [(s, e, len, bs, be, early_short, mean_d, box), ...], and raw recap clips [(s, e, bs, be), ...]."""
    tx, tb = X["times"], B["times"]
    lim_x = intro_window_s(X.get("durationMs", 0))
    lim_b = intro_window_s(B.get("durationMs", 0))
    hi_x = idx_at(tx, lim_x)
    hi_b = idx_at(tb, lim_b)
    M, N, BF = match_matrices(X, B, 0, hi_x, 0, hi_b)
    out = {"leader": None, "intro": None, "intros": [], "recap": []}

    # Leader: runs on the zero diagonal (±2 samples) starting at the very beginning, chained over short
    # holes (a black beat inside the bumper), capped at LEADER_MAX_S.
    head = common_runs(M, N, int(MIN_LEADER_S * FPS), 0, idx_at(tx, 60.0), 0, idx_at(tb, 60.0),
                       offsets=range(-2, 3), BF=BF)
    chain = [r for r in head if tx[r[0]] <= LEADER_MAX_START_S and tb[r[2]] <= LEADER_MAX_START_S]
    if chain:
        end = max(r[1] for r in chain)
        changed = True
        while changed:
            changed = False
            for r in sorted(head, key=lambda r: r[0]):
                if r[0] > end and tx[r[0]] - tx[end] <= LEADER_CHAIN_GAP_S and tx[r[1]] <= LEADER_MAX_S and r[1] > end:
                    end = r[1]; changed = True
        out["leader"] = float(tx[end] + 1.0 / FPS)
    leader_end = out["leader"] or 0.0

    # Intro: top non-overlapping runs within the duration-capped opening window of both episodes.
    # Static/near-static shots (box >= STATIC_BOX_MIN) must match tightly (mean_d <= STATIC_MAX_MEAN_DIST)
    # so unrelated still scenes at Hamming d=9..10 never masquerade as a title card, while real static
    # title cards («Заветы», mean_d ~1.4) pass effortlessly. Short early runs (<10 s starting <90 s) are
    # kept as tagged candidates and accepted only when EARLY_CONSENSUS_SIBLINGS distinct siblings agree.
    cands = suppress(common_runs(M, N, int(MIN_INTRO_S * FPS), 0, hi_x, 0, hi_b, BF=BF))
    for (a0, a1, b0, b1, matches) in cands:
        s, e = float(tx[a0]), float(tx[a1] + 1.0 / FPS)
        bs, be = float(tb[b0]), float(tb[b1] + 1.0 / FPS)
        if s < leader_end + 0.5 and bs < leader_end + 0.5:
            continue                                        # the leader again
        length = e - s
        sub = M[a0:a1 + 1, b0:b1 + 1]
        box = float(sub.mean()) if sub.size else 0.0
        mean_d = run_mean_dist(X, B, a0, a1, b0, b1)
        if box >= STATIC_BOX_MIN and mean_d > STATIC_MAX_MEAN_DIST:
            continue
        early_short = (s < EARLY_S or bs < EARLY_S) and length < MIN_INTRO_EARLY_S
        cand = (s, e, length, bs, be, early_short, mean_d, box)
        out["intros"].append(cand)
        if trace:
            tag = " [early-short]" if early_short else ""
            trace(f"  intro cand {s:.2f}-{e:.2f} ({length:.1f}s, {matches}m, d={mean_d:.1f}, box={box:.2f}){tag} = sibling {bs:.2f}-{be:.2f}")
        if len(out["intros"]) >= MAX_INTRO_CANDS:
            break
    if out["intros"]:
        out["intro"] = out["intros"][0][:5]

    # Recap: this episode's first minutes against the BODY of an EARLIER sibling. Computed on the narrow
    # [leader_end..RECAP_WINDOW_S] x B[20s:] slice instead of the whole N x M matrix; clips that hit the
    # consensus intro are filtered in detect() once merge_intro() picks the winning intro.
    if earlier:
        x_lo = idx_at(tx, leader_end + 0.25) if leader_end else 0
        x_hi = idx_at(tx, RECAP_WINDOW_S)
        b_lo = idx_at(tb, 20.0)
        if x_hi > x_lo and len(tb) > b_lo:
            Mr, Nr, BFr = match_matrices(X, B, x_lo, x_hi, b_lo, None)
            for (a0, a1, b0, b1, matches) in suppress(common_runs(Mr, Nr, int(MIN_RECAP_RUN_S * FPS), BF=BFr)):
                s, e = float(tx[x_lo + a0]), float(tx[x_lo + a1] + 1.0 / FPS)
                bs, be = float(tb[b_lo + b0]), float(tb[b_lo + b1] + 1.0 / FPS)
                out["recap"].append((s, e, bs, be))
        if trace and out["recap"]:
            trace(f"  recap clips: {len(out['recap'])} runs, {min(r[0] for r in out['recap']):.2f}-{max(r[1] for r in out['recap']):.2f}")
    return out


def merge_intro(votes):
    """votes: [(sib_idx, s, e, length, bs, be, early_short, mean_d, box)] (or legacy [(s, e, length)]).
    Never chains disjoint intervals: finds the consensus core covered by the most distinct siblings,
    requiring genuine overlap with the core. Returns (s, e, members, sib_b_spans) for v2 votes or
    (s, e, members) for legacy 3-tuple votes."""
    if not votes:
        return None
    legacy = len(votes[0]) == 3
    norm = [(i, v[0], v[1], v[2], 0.0, 0.0, False, 0.0, 0.0) for i, v in enumerate(votes)] if legacy else votes
    pts = sorted(set(v[1] for v in norm) | set((v[1] + v[2]) * 0.5 for v in norm))
    best = None
    for t in pts:
        by_sib = {}
        for v in norm:
            sib_i, s, e, length = v[0], v[1], v[2], v[3]
            if s <= t <= e:
                prev = by_sib.get(sib_i)
                if prev is None or length > prev[3]:
                    by_sib[sib_i] = v
        if not by_sib:
            continue
        members_list = list(by_sib.values())
        starts = sorted(v[1] for v in members_list)
        ends = sorted(v[2] for v in members_list)
        core_s = starts[-1] if len(members_list) <= 2 else starts[len(members_list) // 2]
        core_e = ends[0] if len(members_list) <= 2 else ends[len(members_list) // 2]
        valid = []
        for v in members_list:
            ov = min(v[2], core_e) - max(v[1], core_s)
            need = min(2.0, 0.5 * v[3])
            if ov >= need:
                valid.append(v)
        if not valid:
            continue
        n = len(valid)
        if all(v[6] for v in valid) and n < EARLY_CONSENSUS_SIBLINGS:
            continue
        span_s = min(v[1] for v in valid)
        span_e = max(v[2] for v in valid)
        med_len = float(np.median([v[3] for v in valid]))
        mean_dist = float(np.mean([v[7] for v in valid]))
        score = (n, round(med_len, 1), -round(mean_dist, 1), span_e - span_s)
        if best is None or score > best[0]:
            sib_b = {v[0]: (v[4], v[5]) for v in valid}
            best = (score, span_s, span_e, n, sib_b)
    if best is None:
        return None
    if legacy:
        return best[1], best[2], best[3]
    return best[1], best[2], best[3], best[4]


def merge_recap(spans, leader_end, intro_start=None):
    """Union of recap clips from every earlier sibling -> one span, if there is enough of it."""
    spans = sorted(s for s in spans if s[1] > leader_end and (intro_start is None or s[1] <= intro_start + 0.25))
    if not spans:
        return None
    groups = []                                  # clips within 3 s of each other are one piece of footage
    for s, e in spans:
        if groups and s <= groups[-1]["e"] + 3.0:
            groups[-1]["e"] = max(groups[-1]["e"], e)
            groups[-1]["matched"] += e - s
            groups[-1]["longest"] = max(groups[-1]["longest"], e - s)
        else:
            groups.append({"s": s, "e": e, "matched": e - s, "longest": e - s})
    def substantial(g):                          # more than a look-alike shot
        return g["matched"] >= RECAP_PIECE_MIN_S or g["longest"] >= RECAP_PIECE_CLIP_S

    groups = [g for g in groups if substantial(g)]
    if not groups:
        return None
    chain = [groups[0]]                          # ... and pieces up to RECAP_MAX_GAP_S apart are one recap
    for g in groups[1:]:
        if g["s"] - chain[-1]["e"] > RECAP_MAX_GAP_S:
            break
        chain.append(g)
    chain = [[g["s"], g["e"]] for g in chain]
    total = sum(e - s for s, e in chain)
    span_s, span_e = max(chain[0][0], leader_end), chain[-1][1]
    if span_s - leader_end <= RECAP_LEADER_JOIN_S:
        span_s = leader_end                      # the "previously on" card follows the leader at once
    if total < MIN_RECAP_TOTAL_S or span_e - span_s > RECAP_SPAN_MAX_S or span_s > leader_end + RECAP_MAX_START_S:
        return None
    return span_s, span_e


def dump_frames(src, ua, referer, marks, out_dir):
    """Save the frame at each (label, seconds) as PNG, for eyeballing a boundary."""
    os.makedirs(out_dir, exist_ok=True)
    ic = open_input(src, source_options(ua, referer))
    try:
        vs = ic.streams.video[0]
        for label, sec in marks:
            ic.seek(int(max(0.0, sec) * av.time_base), backward=True, any_frame=False)
            for fr in ic.decode(vs):
                if fr.pts is None:
                    continue
                if float(fr.pts * vs.time_base) >= sec:
                    write_png(os.path.join(out_dir, f"{label}_{sec:.2f}.png"), fr.to_ndarray(format="rgb24"))
                    break
    finally:
        ic.close()


def detect(key, store, src="", ua="", referer="", siblings=(), progress=None, trace=None, dump=None):
    path = stream_path(store, key)
    X = load_stream(path) if os.path.exists(path) else None
    if X is None:
        if not src:
            raise FileNotFoundError(f"no hash stream for {key} and no --src to build it from")
        duration, times, hashes, stds, crop = hash_source(src, ua, referer, progress)
        if len(times) == 0:
            raise RuntimeError("no frames decoded")
        save_stream(path, duration, times, hashes, stds, crop)
        X = load_stream(path)
    me = episode_of(key)
    sibs = []
    for sk in siblings:
        sp = stream_path(store, sk)
        if sk == key or not os.path.exists(sp):
            continue
        try:
            S = load_stream(sp)
        except Exception:
            S = None
        if S is None:
            continue
        other = episode_of(sk)
        earlier = bool(me and other and other < me)
        sibs.append((sk, S, earlier))
    result = {"siblings": len(sibs), "v": DETECTOR_VERSION, "durationMs": X["durationMs"]}
    if not sibs:
        result["reason"] = "no-siblings"
        return result
    leaders, votes, raw_recaps = [], [], []
    for idx, (sk, S, earlier) in enumerate(sibs):
        if trace:
            trace(f"vs {sk}{' (earlier)' if earlier else ''}:")
        r = analyse_pair(X, S, earlier, trace)
        if r["leader"]:
            leaders.append(r["leader"])
        for cand in r["intros"]:
            votes.append((idx,) + cand)
        for clip in r["recap"]:
            raw_recaps.append((idx,) + clip)
    leader_end = sorted(leaders)[len(leaders) // 2] if leaders else 0.0
    if leader_end:
        result["leader"] = {"endMs": int(round(leader_end * 1000)), "siblings": len(leaders)}
    intro = merge_intro(votes)
    intro_start = None
    sib_b_intro = {}
    if intro:
        s, e, members, sib_b_intro = intro
        intro_start = s
        result["intro"] = {"startMs": int(round(s * 1000)), "endMs": int(round(e * 1000)), "siblings": members}
    recaps = []
    for sib_i, rs, re_, bs, be in raw_recaps:
        bi = sib_b_intro.get(sib_i)
        if bi and not (be < bi[0] or bs > bi[1]):
            continue                                        # sibling's title sequence, not a story clip
        if intro_start is not None and re_ > intro_start + 0.25:
            continue                                        # runs into this episode's title sequence
        recaps.append((rs, re_))
    recap = merge_recap(recaps, leader_end, intro_start)
    if recap:
        result["recap"] = {"startMs": int(round(recap[0] * 1000)), "endMs": int(round(recap[1] * 1000))}
    if not any(k in result for k in ("intro", "leader", "recap")):
        result["reason"] = "nothing-shared"
    if dump and src:
        marks = []
        if "intro" in result:
            s, e = result["intro"]["startMs"] / 1000.0, result["intro"]["endMs"] / 1000.0
            marks += [("before_intro", s - 0.5), ("intro_start", s), ("intro_end", e - 0.3), ("after_intro", e + 0.3)]
        if "recap" in result:
            marks += [("recap_start", result["recap"]["startMs"] / 1000.0), ("recap_end", result["recap"]["endMs"] / 1000.0 - 0.3),
                      ("after_recap", result["recap"]["endMs"] / 1000.0 + 0.3)]
        if "leader" in result:
            marks += [("leader_end", result["leader"]["endMs"] / 1000.0 - 0.3), ("after_leader", result["leader"]["endMs"] / 1000.0 + 0.3)]
        dump_frames(src, ua, referer, marks, dump)
    return result


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--key", required=True); ap.add_argument("--store", required=True)
    ap.add_argument("--src", default=""); ap.add_argument("--ua", default=""); ap.add_argument("--referer", default="")
    ap.add_argument("--siblings", default="")
    ap.add_argument("--json", action="store_true"); ap.add_argument("--trace", action="store_true")
    ap.add_argument("--dump", default=None)
    a = ap.parse_args()
    siblings = [s for s in a.siblings.split(",") if s]
    t0 = time.time()

    def report(t):
        print(f"progress {t:.0f}", flush=True)

    try:
        r = detect(a.key, a.store, a.src, a.ua, a.referer, siblings, report,
                   (lambda line: print(line, file=sys.stderr)) if a.trace else None, a.dump)
    except Exception as ex:
        print(f"intro: source unreadable: {ex}", file=sys.stderr)
        return 3
    r["seconds"] = round(time.time() - t0, 1)
    if any(k in r for k in ("intro", "leader", "recap")):
        print("segments " + json.dumps(r, separators=(",", ":")), flush=True)
    else:
        print("none " + json.dumps(r, separators=(",", ":")), flush=True)
    return 0


if __name__ == "__main__":
    sys.exit(main())
