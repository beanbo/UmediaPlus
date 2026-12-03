#pragma once
// SHA-1 (FIPS 180-4), for the one place the gateway needs it: the SAPISIDHASH a signed-in YouTube Music
// request carries in its Authorization header (YtCookieAuth.h). The vendored cpp-httplib has SHA-1 only
// behind OpenSSL, which this build has none of (server/CMakeLists.txt), so here is the plain algorithm.
// Written for this project; public domain. Nothing on our side relies on SHA-1 being collision-proof —
// it is simply the hash music.youtube.com asks for.
#include <array>
#include <cstddef>
#include <cstdint>
#include <string>

namespace umpgw {

inline std::array<std::uint8_t, 20> sha1(const std::string &msg) {
    std::uint32_t h[5] = {0x67452301u, 0xEFCDAB89u, 0x98BADCFEu, 0x10325476u, 0xC3D2E1F0u};
    // Padding: 0x80, zeros up to 56 mod 64, then the bit length as a 64-bit big-endian number.
    std::string m = msg;
    const std::uint64_t bits = static_cast<std::uint64_t>(msg.size()) * 8u;
    m.push_back(static_cast<char>(0x80));
    while (m.size() % 64 != 56) m.push_back('\0');
    for (int i = 7; i >= 0; --i) m.push_back(static_cast<char>((bits >> (i * 8)) & 0xFFu));

    const auto rol = [](std::uint32_t x, int n) { return (x << n) | (x >> (32 - n)); };
    for (std::size_t off = 0; off < m.size(); off += 64) {
        std::uint32_t w[80];
        for (int i = 0; i < 16; ++i) {
            const auto byte = [&](int k) { return static_cast<std::uint32_t>(static_cast<unsigned char>(m[off + 4 * i + k])); };
            w[i] = (byte(0) << 24) | (byte(1) << 16) | (byte(2) << 8) | byte(3);
        }
        for (int i = 16; i < 80; ++i) w[i] = rol(w[i - 3] ^ w[i - 8] ^ w[i - 14] ^ w[i - 16], 1);
        std::uint32_t a = h[0], b = h[1], c = h[2], d = h[3], e = h[4];
        for (int i = 0; i < 80; ++i) {
            std::uint32_t f, k;
            if (i < 20)      { f = (b & c) | (~b & d);          k = 0x5A827999u; }
            else if (i < 40) { f = b ^ c ^ d;                   k = 0x6ED9EBA1u; }
            else if (i < 60) { f = (b & c) | (b & d) | (c & d); k = 0x8F1BBCDCu; }
            else             { f = b ^ c ^ d;                   k = 0xCA62C1D6u; }
            const std::uint32_t t = rol(a, 5) + f + e + k + w[i];
            e = d; d = c; c = rol(b, 30); b = a; a = t;
        }
        h[0] += a; h[1] += b; h[2] += c; h[3] += d; h[4] += e;
    }
    std::array<std::uint8_t, 20> out{};
    for (int i = 0; i < 5; ++i)
        for (int j = 0; j < 4; ++j) out[i * 4 + j] = static_cast<std::uint8_t>(h[i] >> (24 - 8 * j));
    return out;
}

// Lower-case hex, as the SAPISIDHASH wants it.
inline std::string sha1Hex(const std::string &msg) {
    static const char *kHex = "0123456789abcdef";
    std::string s;
    s.reserve(40);
    for (std::uint8_t b : sha1(msg)) { s.push_back(kHex[b >> 4]); s.push_back(kHex[b & 15]); }
    return s;
}

}  // namespace umpgw
