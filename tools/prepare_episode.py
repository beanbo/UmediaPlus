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


def _run_recognize(argv):
    import asyncio
    import io
    import json
    import wave

    saved_proxy = os.environ.get("UMP_SHAZAM_PROXY", "").strip() or None
    for v in ("HTTP_PROXY", "HTTPS_PROXY", "http_proxy", "https_proxy", "ALL_PROXY", "all_proxy"):
        os.environ.pop(v, None)
    try:
        sys.stdout.reconfigure(encoding="utf-8", errors="replace")
    except Exception:
        pass

    def emit(obj):
        print(json.dumps(obj, ensure_ascii=False), flush=True)

    try:
        import numpy as np
    except ImportError as ex:
        emit({"ok": False, "error": f"missing numpy ({ex}) — run Enable-Preparation.cmd"})
        return 3
    try:
        from shazamio import Shazam
    except ImportError as ex:
        emit({"ok": False, "error": f"shazamio not installed ({ex}) — run Enable-Preparation.cmd"})
        return 3

    target_rate = 16000

    def pcm_to_wav_bytes(samples_i16):
        buf = io.BytesIO()
        with wave.open(buf, "wb") as wf:
            wf.setnchannels(1)
            wf.setsampwidth(2)
            wf.setframerate(target_rate)
            wf.writeframes(samples_i16.astype("<i2", copy=False).tobytes())
        return buf.getvalue()

    def extract_pcm(src, pos_ms, ua, referer, audio_track, window_sec):
        headers = ""
        if ua:
            headers += f"User-Agent: {ua}\r\n"
        if referer:
            headers += f"Referer: {referer}\r\n"
        opts = {
            "reconnect": "1",
            "reconnect_streamed": "1",
            "reconnect_delay_max": "3",
            "rw_timeout": "12000000",
        }
        if headers:
            opts["headers"] = headers
        ic = open_input(src, opts)
        try:
            audio_streams = list(ic.streams.audio)
            if not audio_streams:
                raise RuntimeError("В этом файле нет аудиодорожек")
            idx = audio_track if 0 <= audio_track < len(audio_streams) else 0
            stream = audio_streams[idx]
            start_sec = max(0.0, (pos_ms - 9500) / 1000.0) if pos_ms > 5000 else 0.0
            end_sec = start_sec + max(6.0, window_sec)
            if start_sec > 0.5:
                try:
                    ic.seek(int(start_sec * av.time_base), backward=True, any_frame=False)
                except Exception:
                    pass
            resampler = av.audio.resampler.AudioResampler(format="s16", layout="mono", rate=target_rate)
            flfr_resampler = av.audio.resampler.AudioResampler(format="s16", layout="stereo", rate=target_rate)
            mono_chunks, flfr_chunks = [], []
            collected, max_samples, is_surround = 0, int(window_sec * target_rate), False
            for packet in ic.demux(stream):
                if packet.dts is None and packet.pts is None:
                    continue
                for frame in packet.decode():
                    t = float(frame.pts * stream.time_base) if (frame.pts is not None and stream.time_base is not None) else None
                    if t is not None and t + (frame.samples / max(1, frame.sample_rate)) < start_sec - 0.2:
                        continue
                    if t is not None and t > end_sec + 1.0:
                        collected = max_samples
                        break
                    ch = frame.layout.nb_channels if frame.layout else 0
                    if ch >= 5:
                        is_surround = True
                        try:
                            arr = frame.to_ndarray()
                            if arr.ndim == 2:
                                pair = arr[:2, :] if arr.shape[0] == ch else arr[:, :2].T
                                pair_f = pair.astype(np.float32, copy=False)
                                if np.issubdtype(pair.dtype, np.integer):
                                    info = np.iinfo(pair.dtype)
                                    pair_f = pair_f / float(max(abs(info.min), info.max))
                                stereo_frame = av.AudioFrame.from_ndarray(
                                    np.ascontiguousarray(pair_f), format="fltp", layout="stereo"
                                )
                                stereo_frame.sample_rate = frame.sample_rate
                                for rf in flfr_resampler.resample(stereo_frame):
                                    flat = rf.to_ndarray().reshape(-1, 2).astype(np.int32)
                                    flfr_chunks.append(((flat[:, 0] + flat[:, 1]) // 2).astype(np.int16))
                        except Exception:
                            pass
                    for rf in resampler.resample(frame):
                        rarr = rf.to_ndarray().reshape(-1)
                        mono_chunks.append(rarr.astype(np.int16, copy=False))
                        collected += rarr.size
                    if collected >= max_samples:
                        break
                if collected >= max_samples:
                    break
            for rf in resampler.resample(None):
                rarr = rf.to_ndarray().reshape(-1)
                if rarr.size:
                    mono_chunks.append(rarr.astype(np.int16, copy=False))
            if not mono_chunks:
                raise RuntimeError("Не удалось извлечь аудиофрагмент")
            mono = np.concatenate(mono_chunks)[:max_samples]
            flfr = np.concatenate(flfr_chunks)[:max_samples] if (is_surround and flfr_chunks) else None
            return mono, flfr, len(audio_streams), idx
        finally:
            ic.close()

    def parse_shazam(raw):
        if not isinstance(raw, dict):
            return {"ok": True, "found": False}
        track = raw.get("track")
        if not isinstance(track, dict) or not track.get("title"):
            return {"ok": True, "found": False}
        title = str(track.get("title") or "").strip()
        artist = str(track.get("subtitle") or "").strip()
        images = track.get("images") or {}
        cover = str(images.get("coverarthq") or images.get("coverart") or images.get("background") or "").strip()
        genre = str((track.get("genres") or {}).get("primary") or "").strip()
        shazam_url = str(track.get("url") or "").strip()
        album, year = "", ""
        for sec in track.get("sections") or []:
            if not isinstance(sec, dict):
                continue
            for meta in sec.get("metadata") or []:
                if not isinstance(meta, dict):
                    continue
                k = str(meta.get("title") or "").strip().lower()
                v = str(meta.get("text") or "").strip()
                if not v:
                    continue
                if k in ("album", "альбом") and not album:
                    album = v
                elif k in ("released", "год выпуска", "релиз", "year") and not year:
                    year = v
        return {
            "ok": True, "found": True, "title": title, "artist": artist, "album": album,
            "year": year, "genre": genre, "cover": cover, "shazamUrl": shazam_url,
            "query": f"{artist} {title}".strip() if artist else title,
        }

    async def match_slices(shazam, mono, flfr, proxy):
        slice_len = 10 * target_rate
        candidates = []
        if mono.size >= 3 * target_rate:
            candidates.append(mono[:slice_len])
            if mono.size >= 11 * target_rate:
                candidates.append(mono[3 * target_rate : 13 * target_rate])
        if flfr is not None and flfr.size >= 3 * target_rate:
            candidates.append(flfr[:slice_len])
        last_err, any_ok = None, False
        for pcm in candidates:
            if float(np.max(np.abs(pcm))) < 120.0:
                continue
            try:
                raw = await shazam.recognize(pcm_to_wav_bytes(pcm), proxy=proxy)
                any_ok = True
                parsed = parse_shazam(raw)
                if parsed.get("found"):
                    return parsed
            except Exception as ex:
                last_err = ex
        if last_err is not None and not any_ok:
            return {"ok": False, "error": str(last_err)}
        return {"ok": True, "found": False}

    async def run_async(a):
        mono, flfr, stream_count, picked_idx = extract_pcm(
            a.src, a.pos_ms, a.ua, a.referer, a.audio_track, a.window_sec
        )
        shazam = Shazam(language="ru-RU", endpoint_country="RU")
        proxy = a.shazam_proxy or saved_proxy
        try:
            res = await match_slices(shazam, mono, flfr, proxy)
            if res.get("found"):
                return res
            if stream_count > 1:
                alt_idx = 1 if picked_idx == 0 else 0
                try:
                    alt_mono, alt_flfr, _, _ = extract_pcm(
                        a.src, a.pos_ms, a.ua, a.referer, alt_idx, min(a.window_sec, 11.0)
                    )
                    res2 = await match_slices(shazam, alt_mono, alt_flfr, proxy)
                    if res2.get("found"):
                        return res2
                except Exception:
                    pass
            return res
        finally:
            try:
                await shazam.close()
            except Exception:
                pass

    p = argparse.ArgumentParser(description="Recognize song playing at pos-ms in a media stream")
    p.add_argument("--src", required=True)
    p.add_argument("--pos-ms", type=int, default=0)
    p.add_argument("--ua", default="")
    p.add_argument("--referer", default="")
    p.add_argument("--audio-track", type=int, default=0)
    p.add_argument("--window-sec", type=float, default=14.0)
    p.add_argument("--shazam-proxy", default="")
    a = p.parse_args(argv)
    try:
        result = asyncio.run(run_async(a))
        emit(result)
        return 0 if result.get("ok") else 4
    except Exception as ex:
        emit({"ok": False, "error": str(ex)})
        return 3


if __name__ == "__main__":
    if len(sys.argv) > 1 and sys.argv[1] == "--recognize":
        sys.exit(_run_recognize(sys.argv[2:]))
    sys.exit(main())
