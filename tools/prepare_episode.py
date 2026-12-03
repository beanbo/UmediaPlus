#!/usr/bin/env python3
"""Convert one umedia episode into a file the TV can decode in HARDWARE, straight from the CDN.

WHY THIS EXISTS
    The old rips this provider carries for pre-2015 shows are XviD/MPEG-4 ASP in .avi. A subset of them
    (VirtualDubMod encodes with B-frames — «Отчаянные домохозяйки» and friends) makes the television's
    MediaCodec hand the vout pictures ~250 ms late and drop about half of them, so the client is forced to
    decode those in software. Software frames are CPU/GL buffers, and on this Amlogic panel only
    DECODER-produced buffers reach the video plane and its picture engine — measured, same episode one
    minute apart: from the CDN `software decode, surface path` (gles2), from this converter
    `using video decoder module "mediacodec"` + `vout display module "android_display"`.

    So the PC does the one thing the TV cannot: it re-encodes to plain H.264 once, and every playback
    afterwards is a hardware playback off the local network.

WHAT IT DOES NOT DO
    It does not touch the frame rate. 23.976 fps on a panel whose only mode is 1920x1080@60 is a 3:2
    cadence no file can fix; removing that needs motion-compensated interpolation to 60 fps, which measured
    0.36x realtime here (~2 h/episode) and is a separate, opt-in job.

MEASURED (real episode, 43 min, 656x368, this PC)
    x264 CRF 18 preset medium, 4 threads : 12x realtime  (~3.5 min), 357 MB out vs 420 MB in.
    The output is SMALLER than the source and its GOP is 4 s instead of 10 s, so seeking stops re-reading
    the file in 10-second steps (the documented backward-seek storm).

AUDIO IS STREAM-COPIED, ALWAYS. Watch history keys on the audio track's name; re-encoding or reordering
tracks is how you orphan someone's resume points.

Usage:
    python tools/prepare_episode.py --url <direct url> --out <file.mp4> [--ua ..] [--referer ..]
    python tools/prepare_episode.py --gateway http://127.0.0.1:8770 --id <ref> --s 7 --e 6 --out <file.mp4>
Exit codes: 0 ok, 2 bad arguments, 3 source unreadable, 4 encode failed.
"""
import argparse, json, os, sys, time, urllib.parse, urllib.request
from fractions import Fraction

# The CDN is reachable ONLY directly from this machine; an http(s)_proxy in the environment (the user's
# VPN client sets one) makes libavformat fail with a bare "Immediate exit requested".
for _v in ("HTTP_PROXY", "HTTPS_PROXY", "http_proxy", "https_proxy", "ALL_PROXY", "all_proxy"):
    os.environ.pop(_v, None)

try:
    import av
except ImportError:
    print("prepare: PyAV is not installed (pip install av)", file=sys.stderr)
    sys.exit(3)


def resolve_via_gateway(base, ref, s, e, timeout=120):
    u = f"{base.rstrip('/')}/api/streams?id={urllib.parse.quote(ref, safe='')}&s={s}&e={e}"
    request = urllib.request.Request(u)
    if os.environ.get("UMP_TOKEN"):
        request.add_header("X-UMP-Token", os.environ["UMP_TOKEN"])
    with urllib.request.urlopen(request, timeout=timeout) as r:
        info = json.loads(r.read().decode("utf-8"))
    return info.get("videoUrl", ""), info.get("userAgent", ""), info.get("referer", "")


def open_input(src, opts):
    """Open the source, surviving a container whose metadata is not UTF-8.

    Old Russian rips label their audio tracks in cp1251 ("Первый канал", "Sony TV"), and PyAV decodes
    container metadata as STRICT UTF-8 — one such byte and av.open raises before a single frame is read,
    which is how an episode failed to convert with `'utf-8' codec can't decode byte 0xcf`. Those titles
    are not decoration: watch history keys on the audio track's NAME, so they have to survive the copy.
    """
    ic = None
    try:
        ic = av.open(src, options=opts)
        _ = ic.metadata                      # force the decode here, not deep inside the muxing loop
        for st in ic.streams:
            _ = st.metadata
        return ic
    except UnicodeDecodeError:
        if ic is not None:
            ic.close()
    return av.open(src, options=opts, metadata_encoding="cp1251", metadata_errors="replace")


def prepare(src, dst, ua="", referer="", crf="18", preset="medium", threads="4", progress=None):
    headers = ""
    if ua:
        headers += f"User-Agent: {ua}\r\n"
    if referer:
        headers += f"Referer: {referer}\r\n"
    opts = {"reconnect": "1", "reconnect_streamed": "1", "reconnect_delay_max": "5"}
    if headers:
        opts["headers"] = headers

    ic = open_input(src, opts)
    ivs = ic.streams.video[0]
    ivs.thread_type = "AUTO"
    ias = list(ic.streams.audio)

    part = dst + ".part"
    # +faststart: the index goes at the FRONT, so a player opening this over HTTP does not have to
    # Range-seek to the end of a 350 MB file before it can show the first frame.
    # format= is explicit because the temp name ends in .part, which libav cannot map to a muxer.
    oc = av.open(part, "w", format="mp4", options={"movflags": "+faststart"})
    rate = ivs.average_rate or Fraction(24000, 1001)
    ovs = oc.add_stream("libx264", rate=rate)
    ovs.width, ovs.height = ivs.codec_context.width, ivs.codec_context.height
    ovs.pix_fmt = "yuv420p"
    ovs.time_base = ivs.time_base
    ovs.options = {
        "crf": crf, "preset": preset, "threads": threads,
        # Closed ~4 s GOP. The sources run up to 240 frames between keyframes, which is what makes one
        # press of «назад» walk the file backwards for seconds looking for one.
        "g": str(int(round(float(rate) * 4))), "keyint_min": str(int(round(float(rate)))),
        "profile": "high", "level": "4.0",
        "x264-params": "ref=3:bframes=2:scenecut=40",
    }
    # Stream-copy every audio track, in order, with its own identity (see the module note).
    oas = [oc.add_stream_from_template(a) for a in ias]
    amap = {a.index: o for a, o in zip(ias, oas)}

    # THE SOURCE TIMELINE HAS HOLES, AND THEY MUST BE FILLED, NOT SKIPPED.
    # These rips are full of NOT-CODED VOPs — 7-byte packets `00 00 01 B6 ..` with vop_coded=0, which is
    # MPEG-4 for "show the previous frame again". libavcodec returns NO picture for them. The first
    # version of this script stamped every decoded frame with a running counter, so each marker silently
    # cost one frame: Supernatural s07e21 carries 1078 of them, and its converted video therefore ended
    # 45 SECONDS before its own audio, with the desync growing all the way through the episode. Nothing
    # downstream could notice — the file plays and seeks perfectly, it just runs away from the sound.
    # The fix is the same one `ffmpeg -vf fps=..` applies: hand the decoded frames, WITH their own
    # timestamps, to libavfilter's fps filter, which re-times them onto a constant grid and repeats a
    # picture wherever the source left a hole. Doing it by hand is not an option: re-encoding one frame
    # object twice means mutating a frame x264 still holds a reference to, which corrupts its timestamp
    # bookkeeping and eventually hands the muxer a packet with no pts at all (measured).
    graph = av.filter.Graph()
    fsrc = graph.add_buffer(template=ivs)
    ffps = graph.add("fps", f"fps={rate.numerator}/{rate.denominator}:round=near")
    fsink = graph.add("buffersink")
    fsrc.link_to(ffps)
    ffps.link_to(fsink)
    graph.configure()

    total = float(ic.duration / av.time_base) if ic.duration else 0.0
    t0, nv, last = time.time(), 0, 0.0

    def drain():
        nonlocal nv
        while True:
            try:
                frame = fsink.pull()
            except (av.BlockingIOError, av.EOFError):
                return
            for p in ovs.encode(frame):
                oc.mux(p)
            nv += 1

    try:
        for packet in ic.demux([ivs] + ias):
            if packet.stream.type == "audio":
                if packet.dts is None:      # end-of-stream marker, nothing to copy
                    continue
                packet.stream = amap[packet.stream.index]
                oc.mux(packet)
                continue
            # A dts-less VIDEO packet is the decoder flush — the old loop skipped it and lost the frames
            # still in flight (~16 per copy, threading depth). Decode it like any other.
            for frame in packet.decode():
                fsrc.push(frame)
                drain()
            if progress and total > 0 and packet.pts is not None:
                pos = float(packet.pts * packet.time_base)
                if pos - last >= 5.0:
                    last = pos
                    progress(pos / total, time.time() - t0)
        fsrc.push(None)                     # flush the filter, then the encoder
        drain()
        for p in ovs.encode():
            oc.mux(p)
    finally:
        oc.close()
        ic.close()

    # Last line of defence: a copy whose video is shorter than its source drifts out of sync and looks
    # perfectly healthy doing it. Never publish one — the CDN stream is a better copy than a broken cache.
    want = int(ivs.frames or 0)
    if want and abs(nv - want) > 2:
        os.remove(part)
        raise RuntimeError(f"timeline mismatch: wrote {nv} frames, source declares {want} "
                           f"({(nv - want) / float(rate):+.1f} s of drift)")
    os.replace(part, dst)          # only a COMPLETE file ever appears under the real name
    return nv, want, time.time() - t0


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--url"); ap.add_argument("--ua", default=""); ap.add_argument("--referer", default="")
    ap.add_argument("--gateway"); ap.add_argument("--id"); ap.add_argument("--s", type=int); ap.add_argument("--e", type=int)
    ap.add_argument("--out", required=True)
    ap.add_argument("--crf", default="18"); ap.add_argument("--preset", default="medium")
    ap.add_argument("--threads", default="4")
    a = ap.parse_args()

    url, ua, referer = a.url, a.ua, a.referer
    if not url:
        if not (a.gateway and a.id and a.s is not None and a.e is not None):
            print("prepare: need --url, or --gateway --id --s --e", file=sys.stderr)
            return 2
        try:
            url, ua, referer = resolve_via_gateway(a.gateway, a.id, a.s, a.e)
        except Exception as ex:
            print(f"prepare: gateway resolve failed: {ex}", file=sys.stderr)
            return 3
        if not url:
            print("prepare: gateway returned no stream url", file=sys.stderr)
            return 3

    os.makedirs(os.path.dirname(os.path.abspath(a.out)) or ".", exist_ok=True)

    def report(frac, elapsed):
        # One line per 5 s of content, flushed: the gateway reads these to show progress.
        print(f"progress {frac*100:.1f} {elapsed:.0f}", flush=True)

    try:
        n, want, dt = prepare(url, a.out, ua, referer, a.crf, a.preset, a.threads, report)
    except Exception as ex:
        print(f"prepare: encode failed: {ex}", file=sys.stderr)
        try:
            os.remove(a.out + ".part")
        except OSError:
            pass
        return 4
    size = os.path.getsize(a.out)
    print(f"done frames={n}/{want} seconds={dt:.0f} bytes={size}", flush=True)
    return 0


if __name__ == "__main__":
    sys.exit(main())
