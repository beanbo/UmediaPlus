#pragma once
// Inflate a gzip / zlib-wrapped HTTP body, for HttplibHttpClient.
//
// WHY (2026-09-23): the TMDB relay on the VPS caches upstream answers without varying on
// Accept-Encoding, so once ANY client that accepts gzip (the Qt client does, by default) has pulled a
// URL through it, everyone gets that URL gzip-compressed — including this gateway, which never asks
// for it. Measured on the first live run: /tv/125988/season/3 (Silo) and /tv/233256/season/1 (The
// Stolen Girl) came back `Content-Encoding: gzip` + `X-Ump-Cache: HIT` to a request with no
// Accept-Encoding at all, and both series stayed without names or frames while the uncached ones
// worked. cpp-httplib can only decode that when built with CPPHTTPLIB_ZLIB_SUPPORT — and turning that
// on would also make the gateway's own SERVER start compressing responses to the TV, a change nobody
// asked for. So the client leaves bodies alone (set_decompress(false)) and inflates them here.
//
// zlib ships with the MinGW toolchain this is built with (x86_64-w64-mingw32/{include,lib}); a build
// without it (UMP_NO_ZLIB) keeps the old behaviour: a compressed body cannot be read.
#include <string>

#if !defined(UMP_NO_ZLIB) && __has_include(<zlib.h>)
#include <zlib.h>
#define UMP_HAVE_ZLIB 1
#endif

namespace ump {

inline bool haveGunzip() {
#ifdef UMP_HAVE_ZLIB
    return true;
#else
    return false;
#endif
}

// gzip or zlib stream (auto-detected) -> `out`. False on a corrupt/truncated stream, on output past
// `maxOut` (a decompression bomb from a hostile upstream), or when built without zlib; `out` is then
// untouched.
inline bool gunzipBody(const std::string &in, std::string &out, size_t maxOut = size_t(64) << 20) {
#ifdef UMP_HAVE_ZLIB
    z_stream zs{};
    if (inflateInit2(&zs, 32 + MAX_WBITS) != Z_OK) return false;   // 32: accept a gzip OR a zlib header
    zs.next_in = reinterpret_cast<Bytef *>(const_cast<char *>(in.data()));
    zs.avail_in = static_cast<uInt>(in.size());
    std::string res;
    char buf[1 << 15];
    int rc = Z_OK;
    for (;;) {
        zs.next_out = reinterpret_cast<Bytef *>(buf);
        zs.avail_out = sizeof buf;
        rc = inflate(&zs, Z_NO_FLUSH);
        if (rc != Z_OK && rc != Z_STREAM_END) break;                 // corrupt, or truncated (Z_BUF_ERROR)
        res.append(buf, sizeof buf - zs.avail_out);
        if (res.size() > maxOut) { rc = Z_MEM_ERROR; break; }
        if (rc == Z_STREAM_END) break;
        if (zs.avail_in == 0 && zs.avail_out != 0) { rc = Z_BUF_ERROR; break; }   // input ended mid-stream
    }
    inflateEnd(&zs);
    if (rc != Z_STREAM_END) return false;
    out.swap(res);
    return true;
#else
    (void)in; (void)out; (void)maxOut;
    return false;
#endif
}

// `in` -> a gzip stream in `out`, for the few big answers the gateway compresses itself (/api/catalog:
// 1.3 MB of JSON -> ~0.3 MB). Not httplib's CPPHTTPLIB_ZLIB_SUPPORT: that would compress every text
// answer — subtitles, playlists, the debug sink — for players that never asked for it. False when built
// without zlib; `out` is then untouched and the caller sends the plain body.
inline bool gzipBody(const std::string &in, std::string &out, int level = 6) {
#ifdef UMP_HAVE_ZLIB
    z_stream zs{};
    if (deflateInit2(&zs, level, Z_DEFLATED, 16 + MAX_WBITS, 8, Z_DEFAULT_STRATEGY) != Z_OK) return false;   // 16: gzip header
    std::string res;
    res.resize(deflateBound(&zs, static_cast<uLong>(in.size())));
    zs.next_in = reinterpret_cast<Bytef *>(const_cast<char *>(in.data()));
    zs.avail_in = static_cast<uInt>(in.size());
    zs.next_out = reinterpret_cast<Bytef *>(res.data());
    zs.avail_out = static_cast<uInt>(res.size());
    const int rc = deflate(&zs, Z_FINISH);
    const size_t produced = res.size() - zs.avail_out;
    deflateEnd(&zs);
    if (rc != Z_STREAM_END) return false;
    res.resize(produced);
    out.swap(res);
    return true;
#else
    (void)in; (void)out; (void)level;
    return false;
#endif
}

} // namespace ump
