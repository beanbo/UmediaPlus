#pragma once
#include <filesystem>
#include <string>
#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#endif

namespace umpgw {
// Free bytes on the volume `dir` lives on, -1 when that cannot be told. Not std::filesystem::space: MinGW's
// fails on every UNC path (ERROR_PATH_NOT_FOUND, measured 2026-10-24 on \\fileserver\…\Media) — and the
// HDD is a network share. GetDiskFreeSpaceExW wants a trailing backslash on a UNC directory.
inline long long mediaFreeBytes(const std::string &dir) {
#ifdef _WIN32
    std::wstring w = std::filesystem::path(dir).wstring();
    if (w.empty()) return -1;
    if (w.back() != L'\\' && w.back() != L'/') w += L'\\';
    ULARGE_INTEGER avail{};
    if (GetDiskFreeSpaceExW(w.c_str(), &avail, nullptr, nullptr)) return static_cast<long long>(avail.QuadPart);
    return -1;
#else
    std::error_code ec;
    const auto sp = std::filesystem::space(dir, ec);
    return ec ? -1 : static_cast<long long>(sp.available);
#endif
}

} // namespace umpgw
