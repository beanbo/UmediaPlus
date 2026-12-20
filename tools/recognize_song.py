#!/usr/bin/env python3
"""Recognize a song playing inside a video/audio stream at a given timestamp (Shazam).

Decodes a short digital audio snippet directly from the file or HTTP stream via PyAV
(no microphone room noise, no ffmpeg subprocess, no temp files), builds a 16 kHz mono WAV
in memory, and matches it with shazamio.

For movie/series rips with voiceover or 5.1 surround sound:
  1. Primary window: ~10 s ending right around pos_ms (catches what the viewer just heard).
  2. Shifted window: +3 s later (in case the song started right as they asked).
  3. Surround dialogue strip: if >= 5 channels, mixes Front-Left + Front-Right only (drops
     the Center dialogue channel) from the same already-decoded frames.
  4. Alternate track fallback: if still unmatched and the container has another audio track
     (e.g. original English alongside Russian voiceover), samples that track once.

Usage:
    python tools/recognize_song.py --src <path or url> --pos-ms <ms>
                                   [--ua ..] [--referer ..] [--audio-track 0]
Prints ONE UTF-8 JSON object to stdout:
    {"ok": true, "found": true, "title": "...", "artist": "...", "album": "...",
     "year": "...", "genre": "...", "cover": "...", "shazamUrl": "...", "query": "..."}
    {"ok": true, "found": false}
    {"ok": false, "error": "..."}
"""
import argparse
import asyncio
import io
import json
import os
import sys
import wave

# Clear proxy env vars before PyAV opens LAN/CDN HTTP streams (same rule as detect_credits.py).
_SAVED_SHAZAM_PROXY = os.environ.get("UMP_SHAZAM_PROXY", "").strip() or None
for _v in ("HTTP_PROXY", "HTTPS_PROXY", "http_proxy", "https_proxy", "ALL_PROXY", "all_proxy"):
    os.environ.pop(_v, None)

try:
    sys.stdout.reconfigure(encoding="utf-8", errors="replace")
except Exception:
    pass


def emit(obj):
    print(json.dumps(obj, ensure_ascii=False), flush=True)


try:
    import av
    import numpy as np
except ImportError as ex:
    emit({"ok": False, "error": f"missing PyAV/numpy ({ex})"})
    sys.exit(3)

try:
    from shazamio import Shazam
except ImportError as ex:
    emit({"ok": False, "error": f"shazamio not installed ({ex}) — run Enable-Preparation.cmd"})
    sys.exit(3)

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from prepare_episode import open_input  # noqa: E402


TARGET_RATE = 16000


def friendly_error(ex: Exception) -> str:
    """Turn raw PyAV/OS socket exceptions into a concise Russian message for the TV card."""
    raw = str(ex)
    low = raw.lower()
    if isinstance(ex, RuntimeError) and any("\u0400" <= ch <= "\u04ff" for ch in raw):
        return raw
    if "errno 138" in low or "-138" in low or "timed out" in low or "timeout" in low:
        return "Источник не отвечает — не удалось получить аудио"
    if "403" in low or "404" in low or "http" in low or isinstance(ex, av.FFmpegError):
        return "Не удалось прочитать аудиопоток"
    if isinstance(ex, OSError):
        return "Нет связи с источником аудио"
    return raw[:140] if raw else "Не удалось распознать трек"


def pcm_to_wav_bytes(samples_i16: np.ndarray, rate: int = TARGET_RATE) -> bytes:
    buf = io.BytesIO()
    with wave.open(buf, "wb") as wf:
        wf.setnchannels(1)
        wf.setsampwidth(2)
        wf.setframerate(rate)
        wf.writeframes(samples_i16.astype("<i2", copy=False).tobytes())
    return buf.getvalue()


def extract_pcm(src: str, pos_ms: int, ua: str, referer: str, audio_track: int, window_sec: float):
    """Decode up to `window_sec` of audio starting near `pos_ms - 9.5s`.

    Returns (mono_16k_i16, surround_flfr_16k_i16_or_None, audio_stream_count, picked_index).
    """
    headers = ""
    if ua:
        headers += f"User-Agent: {ua}\r\n"
    if referer:
        headers += f"Referer: {referer}\r\n"
    opts = {
        "reconnect": "1",
        "reconnect_streamed": "1",
        "reconnect_delay_max": "3",
        "rw_timeout": "12000000",  # 12 s in microseconds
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

        resampler = av.audio.resampler.AudioResampler(format="s16", layout="mono", rate=TARGET_RATE)
        flfr_resampler = av.audio.resampler.AudioResampler(format="s16", layout="stereo", rate=TARGET_RATE)

        mono_chunks = []
        flfr_chunks = []
        collected = 0
        max_samples = int(window_sec * TARGET_RATE)
        is_surround = False

        for packet in ic.demux(stream):
            if packet.dts is None and packet.pts is None:
                continue
            for frame in packet.decode():
                t = None
                if frame.pts is not None and stream.time_base is not None:
                    t = float(frame.pts * stream.time_base)
                if t is not None and t + (frame.samples / max(1, frame.sample_rate)) < start_sec - 0.2:
                    continue
                if t is not None and t > end_sec + 1.0:
                    collected = max_samples
                    break

                ch = frame.layout.nb_channels if frame.layout else 0
                if ch >= 5:
                    is_surround = True
                    try:
                        # Planar/packed float or int -> take FL (0) and FR (1), skip FC (2) dialogue!
                        arr = frame.to_ndarray()
                        if arr.ndim == 2:
                            if arr.shape[0] == ch:
                                pair = arr[:2, :]
                            else:
                                pair = arr[:, :2].T
                            pair_f = pair.astype(np.float32, copy=False)
                            if np.issubdtype(pair.dtype, np.integer):
                                info = np.iinfo(pair.dtype)
                                pair_f = pair_f / float(max(abs(info.min), info.max))
                            stereo_frame = av.AudioFrame.from_ndarray(
                                np.ascontiguousarray(pair_f), format="fltp", layout="stereo"
                            )
                            stereo_frame.sample_rate = frame.sample_rate
                            for rf in flfr_resampler.resample(stereo_frame):
                                rarr = rf.to_ndarray()
                                # packed s16 stereo: shape (1, samples*2) -> reshape (-1, 2) -> average L/R
                                flat = rarr.reshape(-1, 2).astype(np.int32)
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


def parse_shazam_response(raw: dict) -> dict:
    if not isinstance(raw, dict):
        return {"ok": True, "found": False}
    track = raw.get("track")
    if not isinstance(track, dict) or not track.get("title"):
        return {"ok": True, "found": False}

    title = str(track.get("title") or "").strip()
    artist = str(track.get("subtitle") or "").strip()
    images = track.get("images") or {}
    cover = str(images.get("coverarthq") or images.get("coverart") or images.get("background") or "").strip()
    genres = track.get("genres") or {}
    genre = str(genres.get("primary") or "").strip()
    shazam_url = str(track.get("url") or "").strip()

    album = ""
    year = ""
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

    query = f"{artist} {title}".strip() if artist else title
    return {
        "ok": True,
        "found": True,
        "title": title,
        "artist": artist,
        "album": album,
        "year": year,
        "genre": genre,
        "cover": cover,
        "shazamUrl": shazam_url,
        "query": query,
    }


async def match_slices(shazam: Shazam, mono: np.ndarray, flfr, proxy: str | None) -> dict:
    slice_len = 10 * TARGET_RATE
    candidates = []
    if mono.size >= 3 * TARGET_RATE:
        candidates.append(mono[:slice_len])
        if mono.size >= 11 * TARGET_RATE:
            candidates.append(mono[3 * TARGET_RATE : 13 * TARGET_RATE])
    if flfr is not None and flfr.size >= 3 * TARGET_RATE:
        candidates.append(flfr[:slice_len])

    last_err = None
    any_ok = False
    for pcm in candidates:
        # Skip near-silent slices
        if float(np.max(np.abs(pcm))) < 120.0:
            continue
        wav_bytes = pcm_to_wav_bytes(pcm)
        try:
            raw = await shazam.recognize(wav_bytes, proxy=proxy)
            any_ok = True
            parsed = parse_shazam_response(raw)
            if parsed.get("found"):
                return parsed
        except Exception as ex:
            last_err = ex

    if last_err is not None and not any_ok:
        return {"ok": False, "error": str(last_err)}
    return {"ok": True, "found": False}


async def run(args):
    mono, flfr, stream_count, picked_idx = extract_pcm(
        args.src, args.pos_ms, args.ua, args.referer, args.audio_track, args.window_sec
    )
    shazam = Shazam(language="ru-RU", endpoint_country="RU")
    proxy = args.shazam_proxy or _SAVED_SHAZAM_PROXY
    try:
        res = await match_slices(shazam, mono, flfr, proxy)
        if res.get("found"):
            return res

        # Fallback: if multi-track rip (e.g. Russian voiceover + original English track), try one other track.
        if stream_count > 1:
            alt_idx = 1 if picked_idx == 0 else 0
            try:
                alt_mono, alt_flfr, _, _ = extract_pcm(
                    args.src, args.pos_ms, args.ua, args.referer, alt_idx, min(args.window_sec, 11.0)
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


def main():
    p = argparse.ArgumentParser(description="Recognize song playing at pos-ms in a media stream")
    p.add_argument("--src", required=True, help="Local path or HTTP(S) media URL")
    p.add_argument("--pos-ms", type=int, default=0, help="Current playback position in milliseconds")
    p.add_argument("--ua", default="", help="HTTP User-Agent")
    p.add_argument("--referer", default="", help="HTTP Referer")
    p.add_argument("--audio-track", type=int, default=0, help="0-based audio stream index")
    p.add_argument("--window-sec", type=float, default=14.0, help="Decode window in seconds")
    p.add_argument("--shazam-proxy", default="", help="Optional HTTP proxy for Shazam API")
    args = p.parse_args()

    try:
        result = asyncio.run(run(args))
        emit(result)
        sys.exit(0 if result.get("ok") else 4)
    except Exception as ex:
        print(f"recognize_song error: {type(ex).__name__}: {ex}", file=sys.stderr)
        emit({"ok": False, "error": friendly_error(ex)})
        sys.exit(3)


if __name__ == "__main__":
    main()
