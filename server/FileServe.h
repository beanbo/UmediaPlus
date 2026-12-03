#pragma once
// File bodies read with ReadFile instead of streamed out of httplib's mmap (perf 03.11.2026, metric G6).
//
// httplib serves a mounted file (and set_file_content) by mapping it and handing send() slices of the view.
// Every 4 KiB page of each slice is then faulted in by the send itself — one soft fault per page from the
// cache, or a page-sized round trip to the router's SMB share — and the view is mapped anew for every
// request. Reading each slice with one ReadFile into a buffer (sequential-scan hint, so the cache manager
// reads ahead) and sending that costs a single copy per slice: measured on a 1 GiB file, the gateway's CPU per
// MB and the throughput to a native client both improved (gateway notes, G6).
//
// The post-routing handler swaps the provider only when it can open the very file httplib opened (same
// size); anything else keeps httplib's provider, so the answer never changes — only how its bytes are read.
#include <httplib.h>

#include <cstdint>
#include <memory>
#include <string>
#include <vector>

#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#endif

#ifdef UMP_MEDIA_IO_FIXTURE
#include "../tests/integration/storage_read_fixture.h"
#endif

namespace umpgw {

// One open file, read at absolute offsets (the provider may be asked for any range, several per response).
class SliceReader {
public:
    static constexpr size_t kSlice = size_t(1) << 20;   // what one provider call sends (see main.cpp)

#ifdef _WIN32
    // nullptr when the file cannot be opened or its size is not `expectSize` (then httplib's own provider stays).
    static std::shared_ptr<SliceReader> open(const std::string &utf8Path, uint64_t expectSize) {
        const int wn = MultiByteToWideChar(CP_UTF8, 0, utf8Path.c_str(), static_cast<int>(utf8Path.size()), nullptr, 0);
        if (wn <= 0) return nullptr;
        std::wstring w(static_cast<size_t>(wn), L'\0');
        MultiByteToWideChar(CP_UTF8, 0, utf8Path.c_str(), static_cast<int>(utf8Path.size()), w.data(), wn);
        // The sharing httplib's mmap opens with: a file being written next to it (a raw-cache copy in
        // progress) or replaced must not be locked out by a player reading it.
        HANDLE h = CreateFileW(w.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr,
                               OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL | FILE_FLAG_SEQUENTIAL_SCAN, nullptr);
        if (h == INVALID_HANDLE_VALUE) return nullptr;
        LARGE_INTEGER sz{};
        if (!GetFileSizeEx(h, &sz) || static_cast<uint64_t>(sz.QuadPart) != expectSize) { CloseHandle(h); return nullptr; }
        auto r = std::shared_ptr<SliceReader>(new SliceReader(h));
#ifdef UMP_MEDIA_IO_FIXTURE
        if (std::filesystem::path(utf8Path).filename() == "fixture.mp4")
            if (const char *dir = std::getenv("UMP_FIXTURE_MEDIA_CONTROL")) r->fixture_ = dir;
#endif
        return r;
    }
    ~SliceReader() { if (h_ != INVALID_HANDLE_VALUE) CloseHandle(h_); }

    // Up to one slice of [offset, offset+length) into the sink. False ends the response (read error, EOF).
    bool send(size_t offset, size_t length, httplib::DataSink &sink) {
#ifdef UMP_MEDIA_IO_FIXTURE
        if (!ump_test::beforeMediaRead(fixture_,offset)) return false;
#endif
        const size_t want = length < kSlice ? length : kSlice;
        if (buf_.size() < want) buf_.resize(want);
        OVERLAPPED ov{};
        ov.Offset = static_cast<DWORD>(static_cast<uint64_t>(offset) & 0xFFFFFFFFu);
        ov.OffsetHigh = static_cast<DWORD>(static_cast<uint64_t>(offset) >> 32);
        DWORD got = 0;
        if (!ReadFile(h_, buf_.data(), static_cast<DWORD>(want), &got, &ov) || got == 0) return false;
        return sink.write(buf_.data(), got);
    }

private:
    explicit SliceReader(HANDLE h) : h_(h) {}
#ifdef UMP_MEDIA_IO_FIXTURE
    std::filesystem::path fixture_;
#endif
    HANDLE h_ = INVALID_HANDLE_VALUE;
    std::vector<char> buf_;
#else
    static std::shared_ptr<SliceReader> open(const std::string &, uint64_t) { return nullptr; }
    bool send(size_t, size_t, httplib::DataSink &) { return false; }
#endif
};

// A whole (small) file mapped read-only — /api/img's memo of the covers served last (perf 03.11.2026, G8).
// The pages are the file cache's, shared and evictable, so remembering a cover no longer means a private
// copy of it on the heap (the memo was ~4 MB of the gateway's private bytes). Opened sharing read and
// delete, and the handle closed at once (the mapping keeps the file): the image cache can still delete the
// file, and nobody can truncate it under the view (Windows refuses that while a section exists).
class MappedFile {
public:
    MappedFile(const MappedFile &) = delete;
    MappedFile &operator=(const MappedFile &) = delete;
    const char *data() const { return data_; }
    size_t size() const { return size_; }

#ifdef _WIN32
    // nullptr when the file cannot be mapped, is empty, or its size is not `expectSize`. `path` as
    // std::ifstream reads it (the ANSI code page), like every other open of the image cache.
    static std::shared_ptr<const MappedFile> open(const std::string &path, uint64_t expectSize) {
        HANDLE f = CreateFileA(path.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_DELETE, nullptr, OPEN_EXISTING,
                               FILE_ATTRIBUTE_NORMAL, nullptr);
        if (f == INVALID_HANDLE_VALUE) return nullptr;
        LARGE_INTEGER sz{};
        HANDLE m = nullptr;
        if (GetFileSizeEx(f, &sz) && sz.QuadPart > 0 && static_cast<uint64_t>(sz.QuadPart) == expectSize)
            m = CreateFileMappingA(f, nullptr, PAGE_READONLY, 0, 0, nullptr);
        CloseHandle(f);
        if (!m) return nullptr;
        const void *v = MapViewOfFile(m, FILE_MAP_READ, 0, 0, 0);
        if (!v) { CloseHandle(m); return nullptr; }
        std::shared_ptr<MappedFile> out(new MappedFile());
        out->map_ = m;
        out->data_ = static_cast<const char *>(v);
        out->size_ = static_cast<size_t>(sz.QuadPart);
        return out;
    }
    ~MappedFile() {
        if (data_) UnmapViewOfFile(data_);
        if (map_) CloseHandle(map_);
    }

private:
    MappedFile() = default;
    HANDLE map_ = nullptr;
#else
    static std::shared_ptr<const MappedFile> open(const std::string &, uint64_t) { return nullptr; }   // no memo

private:
    MappedFile() = default;
#endif
    const char *data_ = nullptr;
    size_t size_ = 0;
};

}  // namespace umpgw
