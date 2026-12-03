#pragma once
// PURE probe of the head of an .avi file (no I/O, no deps) — answers the one question the TV player
// has to settle BEFORE it picks a decoder: does this rip carry B-frames?
//
// Why it matters (2026-08-18, «Отчаянные домохозяйки» s7): umedia's old XviD/DivX rips come in two
// kinds. LostFilm-style I/P-only encodes («Сверхъестественное») play flawlessly through the TV's
// hardware MPEG-4 decoder on the video plane. Encodes WITH B-frames (VirtualDubMod XviD, packed-
// bitstream DivX) do not: the Amlogic decoder + libVLC's mediacodec timing hand the vout pictures it
// judges "too late" and it drops about half of them (telemetry: `plane fps 13–24, lost 45/4s,
// "picture is too late to be displayed (missing 250 ms)"` for a 23.976 fps file), while the software
// decoder plays the very same file smoothly. AVI has no per-frame timestamps and nothing in its
// headers records the GOP structure — the only place the answer exists is the coded frames: an
// MPEG-4 VOP start code (00 00 01 B6) followed by vop_coding_type == 2. A couple of GOPs from the
// start of the file are enough (XviD emits B-VOPs within the first few frames when they are on).
//
// Feed it the first ~512 KB–1 MB of the file; it parses RIFF hdrl (fps, size, fourcc) and walks the
// start of movi. Everything is best-effort: a truncated buffer just yields fewer scanned chunks.
#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <string>

namespace ump {

struct AviProbe {
    bool        isAvi = false;      // RIFF....AVI  signature present
    std::string fourcc;             // video stream compression (e.g. "XVID", "DX50", "H264")
    int         width = 0, height = 0;
    double      fps = 0.0;          // from strh dwRate/dwScale (fallback: avih dwMicroSecPerFrame)
    int         videoChunks = 0;    // coded video chunks inspected
    int         iFrames = 0, pFrames = 0, bFrames = 0;   // VOP types seen (MPEG-4 part 2 only)
    int         emptyChunks = 0;    // ≤ 8-byte video chunks: N-VOP placeholders of a packed bitstream
    bool        packedHint = false; // DivX user data ending in 'p' (packed bitstream) — informational
    bool        bframes() const { return bFrames > 0; }
    bool        mpeg4() const { return iFrames + pFrames + bFrames > 0; }
};

namespace detail {
inline uint32_t aviU32(const std::string &b, size_t o) {
    if (o + 4 > b.size()) return 0;
    return uint32_t(uint8_t(b[o])) | uint32_t(uint8_t(b[o + 1])) << 8
         | uint32_t(uint8_t(b[o + 2])) << 16 | uint32_t(uint8_t(b[o + 3])) << 24;
}
inline int32_t aviI32(const std::string &b, size_t o) { return int32_t(aviU32(b, o)); }
inline std::string aviTag(const std::string &b, size_t o) { return o + 4 <= b.size() ? b.substr(o, 4) : std::string(); }
inline std::string aviTrimTag(std::string s) {
    while (!s.empty() && (s.back() == '\0' || s.back() == ' ')) s.pop_back();
    return s;
}

// Scan one coded video chunk for MPEG-4 start codes.
inline void aviScanVop(const std::string &d, AviProbe &p) {
    size_t i = 0;
    while (i + 4 <= d.size()) {
        if (!(d[i] == 0 && d[i + 1] == 0 && d[i + 2] == 1)) { ++i; continue; }
        const uint8_t sc = uint8_t(d[i + 3]);
        if (sc == 0xB6 && i + 4 < d.size()) {                       // VOP: type in the top 2 bits
            switch (uint8_t(d[i + 4]) >> 6) {
                case 0: ++p.iFrames; break;
                case 1: ++p.pFrames; break;
                case 2: ++p.bFrames; break;
                default: break;                                      // 3 = S-VOP (GMC), ignore
            }
        } else if (sc == 0xB2) {                                     // user data: "DivX503b1393p"
            size_t j = i + 4;
            while (j < d.size() && !(j + 2 < d.size() && d[j] == 0 && d[j + 1] == 0 && d[j + 2] == 1)) ++j;
            const std::string ud = d.substr(i + 4, j - (i + 4));
            if (ud.rfind("DivX", 0) == 0 && !ud.empty() && ud.back() == 'p') p.packedHint = true;
        }
        i += 4;
    }
}

// Walk a RIFF chunk list [off, end): hdrl/strl/INFO recurse; movi is inspected chunk by chunk.
inline void aviWalk(const std::string &b, size_t off, size_t end, AviProbe &p, int depth, std::string &curStreamType,
                    int maxVideoChunks) {
    while (off + 8 <= end && off + 8 <= b.size()) {
        const std::string fcc = aviTag(b, off);
        const uint32_t size = aviU32(b, off + 4);
        const size_t data = off + 8;
        if (fcc == "LIST") {
            const std::string ltype = aviTag(b, data);
            const size_t lend = size >= 4 ? std::min(end, data + size) : end;
            if (ltype == "hdrl" || ltype == "strl" || ltype == "INFO") {
                aviWalk(b, data + 4, lend, p, depth + 1, curStreamType, maxVideoChunks);
            } else if (ltype == "movi") {
                // Video chunks: "##dc"/"##db"; "LIST rec " sub-lists group interleaved chunks.
                size_t o = data + 4;
                while (o + 8 <= b.size() && p.videoChunks < maxVideoChunks) {
                    const std::string t = aviTag(b, o);
                    const uint32_t sz = aviU32(b, o + 4);
                    if (t == "LIST") { o += 12; continue; }
                    if (t.size() == 4 && (t.compare(2, 2, "dc") == 0 || t.compare(2, 2, "db") == 0)) {
                        ++p.videoChunks;
                        if (sz <= 8) ++p.emptyChunks;
                        if (o + 8 + sz <= b.size()) aviScanVop(b.substr(o + 8, sz), p);
                        else { aviScanVop(b.substr(o + 8), p); break; }   // truncated last chunk
                    }
                    o += 8 + sz + (sz & 1);
                }
                return;   // nothing useful after movi in the head of the file
            }
        } else if (fcc == "avih") {
            const uint32_t us = aviU32(b, data);
            if (us > 0 && p.fps <= 0.0) p.fps = 1e6 / double(us);
        } else if (fcc == "strh") {
            curStreamType = aviTag(b, data);
            if (curStreamType == "vids") {
                const uint32_t scale = aviU32(b, data + 20), rate = aviU32(b, data + 24);
                if (scale > 0 && rate > 0) p.fps = double(rate) / double(scale);
                if (p.fourcc.empty()) p.fourcc = aviTrimTag(aviTag(b, data + 4));   // fccHandler
            }
        } else if (fcc == "strf") {
            if (curStreamType == "vids" && size >= 20) {          // BITMAPINFOHEADER
                if (p.width == 0)  p.width  = aviI32(b, data + 4);
                if (p.height == 0) p.height = aviI32(b, data + 8);
                const std::string comp = aviTrimTag(aviTag(b, data + 16));   // biCompression
                if (!comp.empty()) p.fourcc = comp;
            }
        }
        off = data + size + (size & 1);
    }
}
} // namespace detail

// `head` = the first bytes of the file. maxVideoChunks bounds the movi scan (150 ≈ 6 s at 24 fps —
// several GOPs; B-frames, if used, have long since shown up).
inline AviProbe probeAviHead(const std::string &head, int maxVideoChunks = 150) {
    AviProbe p;
    if (head.size() < 12 || head.compare(0, 4, "RIFF") != 0 || head.compare(8, 4, "AVI ") != 0)
        return p;
    p.isAvi = true;
    std::string curStream;
    detail::aviWalk(head, 12, head.size(), p, 0, curStream, maxVideoChunks);
    if (p.height < 0) p.height = -p.height;   // top-down DIB convention
    return p;
}

} // namespace ump
