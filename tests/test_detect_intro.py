"""Unit tests for tools/detect_intro.py v2 fixes (synthetic streams, fast, no video files)."""
import os
import sys
import numpy as np

sys.path.insert(0, os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", "tools"))
import detect_intro as di


def make_stream(dur_s, seed=1):
    rng = np.random.default_rng(seed)
    n = int(round(dur_s * di.FPS))
    times = np.arange(n, dtype=np.float64) / di.FPS
    hashes = rng.integers(0, (1 << 64) - 1, size=n, dtype=np.uint64, endpoint=True)
    tex = np.ones(n, dtype=bool)
    return {"durationMs": int(round(dur_s * 1000)), "times": times, "hashes": hashes, "tex": tex}


def inject(stream, start_s, hashes, tex=None):
    i0 = di.idx_at(stream["times"], start_s)
    L = len(hashes)
    stream["hashes"][i0:i0 + L] = hashes
    if tex is not None:
        stream["tex"][i0:i0 + L] = tex
    else:
        stream["tex"][i0:i0 + L] = True


def test_merge_intro_never_chains_disjoint_intervals():
    # Exact reproduction of Zavety S1E8 bug: 3 disjoint intervals within 2 s of each other.
    votes = [
        (0, 969.3, 973.3, 4.0, 200.0, 204.0, False, 4.0, 0.2),
        (1, 973.8, 982.8, 9.0, 500.0, 509.0, False, 4.0, 0.2),
        (2, 983.8, 987.3, 3.5, 800.0, 803.5, False, 4.0, 0.2),
    ]
    res = di.merge_intro(votes)
    assert res is not None
    s, e, members, _ = res
    assert members == 1, f"Disjoint intervals must never chain into members={members}"
    assert abs(s - 973.8) < 0.1 and abs(e - 982.8) < 0.1


def test_short_episode_excludes_ending_credits():
    # 22-minute episode (1320s): shared 30s ending credits at 1280..1310s must NOT be detected as intro.
    rng = np.random.default_rng(42)
    credits = rng.integers(0, (1 << 64) - 1, size=int(30 * di.FPS), dtype=np.uint64, endpoint=True)
    a, b, c = make_stream(1320, 10), make_stream(1320, 11), make_stream(1320, 12)
    for st in (a, b, c):
        inject(st, 1280.0, credits)
    r = di.analyse_pair(a, b, earlier=False)
    assert r["intros"] == [], f"End credits at 1280s leaked into intro candidates: {r['intros']}"


def test_static_shot_hamming_guard():
    # Two episodes share a 6s static shot at Hamming distance 9 (unrelated gradients) vs a real 9.5s static title card at d=1.
    base_hash = np.uint64(0x123456789ABCDEF0)
    mask9 = np.uint64(0x1FF)      # 9 bits flipped
    mask1 = np.uint64(0x1)        # 1 bit flipped

    # Unrelated static shot at d=9 -> rejected
    x1, b1 = make_stream(2400, 20), make_stream(2400, 21)
    inject(x1, 300.0, np.full(int(6 * di.FPS), base_hash, dtype=np.uint64))
    inject(b1, 450.0, np.full(int(6 * di.FPS), base_hash ^ mask9, dtype=np.uint64))
    r1 = di.analyse_pair(x1, b1, earlier=False)
    assert r1["intros"] == [], f"Borderline static shot (d=9) should be rejected, got {r1['intros']}"

    # Real static title card at d=1 -> accepted
    x2, b2 = make_stream(2400, 22), make_stream(2400, 23)
    inject(x2, 95.0, np.full(int(9.5 * di.FPS), base_hash, dtype=np.uint64))
    inject(b2, 102.0, np.full(int(9.5 * di.FPS), base_hash ^ mask1, dtype=np.uint64))
    r2 = di.analyse_pair(x2, b2, earlier=False)
    assert len(r2["intros"]) == 1
    assert abs(r2["intros"][0][0] - 95.0) < 0.5


def test_early_short_requires_three_siblings_and_beats_lone_recap():
    # Real 9.5s intro at 89.5s (< EARLY_S=90, < MIN_INTRO_EARLY_S=10) shared across 4 siblings
    # while sibling 0 ALSO shares a longer 11s recap clip at 30s = sibling body 400s.
    rng = np.random.default_rng(77)
    card = np.full(int(9.5 * di.FPS), np.uint64(0x0F0F0F0F0F0F0F0F), dtype=np.uint64)
    recap_clip = rng.integers(0, (1 << 64) - 1, size=int(11 * di.FPS), dtype=np.uint64, endpoint=True)

    x = make_stream(2400, 30)
    inject(x, 89.5, card)
    inject(x, 30.0, recap_clip)

    sibs = [make_stream(2400, 31 + i) for i in range(4)]
    for i, s in enumerate(sibs):
        inject(s, 95.0 + i * 3.0, card)
    inject(sibs[0], 400.0, recap_clip)

    # With only 2 siblings, early-short should NOT pass alone if there's nothing else (recap clip only has 1)
    votes_2 = []
    for idx in range(1, 3):
        r = di.analyse_pair(x, sibs[idx], earlier=False)
        for c in r["intros"]:
            votes_2.append((idx,) + c)
    assert di.merge_intro(votes_2) is None, "Early-short (<10s, <90s) must require >=3 siblings"

    # With 4 siblings (including sib 0 with the 11s recap clip), real intro at 89.5s wins 4-to-1!
    votes_4 = []
    for idx, s in enumerate(sibs):
        r = di.analyse_pair(x, s, earlier=(idx == 0))
        for c in r["intros"]:
            votes_4.append((idx,) + c)
    merged = di.merge_intro(votes_4)
    assert merged is not None
    s_ms, e_ms, members, _ = merged
    assert members == 4
    assert abs(s_ms - 89.5) < 0.5 and abs(e_ms - 99.0) < 0.5


def test_one_sided_flat_does_not_extend_tail_into_episode():
    # Episode B goes flat/black for 7s right after a 10s intro, while X goes straight into textured video.
    rng = np.random.default_rng(99)
    intro_h = rng.integers(0, (1 << 64) - 1, size=int(10 * di.FPS), dtype=np.uint64, endpoint=True)
    x = make_stream(2400, 40)
    b = make_stream(2400, 41)
    inject(x, 100.0, intro_h)
    inject(b, 50.0, intro_h)
    # B goes flat for 7s after 60.0s; X remains textured after 110.0s
    b_flat0 = di.idx_at(b["times"], 60.0)
    b["tex"][b_flat0:b_flat0 + int(7 * di.FPS)] = False
    r = di.analyse_pair(x, b, earlier=False)
    assert len(r["intros"]) == 1
    s, e = r["intros"][0][0], r["intros"][0][1]
    assert abs(s - 100.0) < 0.5
    assert e <= 110.5, f"One-sided flat tail stretched intro past 110s to {e:.2f}s"


if __name__ == "__main__":
    tests = [
        test_merge_intro_never_chains_disjoint_intervals,
        test_short_episode_excludes_ending_credits,
        test_static_shot_hamming_guard,
        test_early_short_requires_three_siblings_and_beats_lone_recap,
        test_one_sided_flat_does_not_extend_tail_into_episode,
    ]
    for fn in tests:
        fn()
        print(f"PASS {fn.__name__}")
    print(f"All {len(tests)} tests passed.")
