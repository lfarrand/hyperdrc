// SPDX-License-Identifier: AGPL-3.0-or-later
// Copyright (C) 2026 Lee Farrand
#include "file_text.hpp"

#include <algorithm>
#include <cstring>
#include <limits>
#include <stdexcept>
#include <string>
#include <utility>

#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#else
#include <fcntl.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <unistd.h>

#include <cerrno>
#endif

namespace hd {

#ifdef _WIN32

class FileText::File {
public:
    // With `alone`, opening fails while another program has the file open for writing, and none
    // can open it so until this is closed. Rename and delete are shared either way.
    File(const std::filesystem::path& path, bool alone)
        : handle(CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_DELETE | (alone ? 0 : FILE_SHARE_WRITE), nullptr,
                             OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL | FILE_FLAG_SEQUENTIAL_SCAN, nullptr)) {}
    ~File() {
        if (is_open()) CloseHandle(handle);
    }
    File(const File&) = delete;
    File& operator=(const File&) = delete;

    const HANDLE handle;
    bool is_open() const { return handle != INVALID_HANDLE_VALUE; }

    // False when it isn't a regular file.
    bool stamp(Stamp& out) const {
        LARGE_INTEGER size;
        FILETIME t;
        if (GetFileType(handle) != FILE_TYPE_DISK || !GetFileSizeEx(handle, &size) || !GetFileTime(handle, nullptr, nullptr, &t)) return false;
        out = {static_cast<unsigned long long>(size.QuadPart),
               static_cast<long long>(static_cast<unsigned long long>(t.dwHighDateTime) << 32 | t.dwLowDateTime)};
        return true;
    }

    // The number of bytes read at `at` (0 at the end), or -1.
    long long read_at(char* to, std::size_t n, std::size_t at) const {
        OVERLAPPED where{};
        where.Offset = static_cast<DWORD>(at & 0xffffffffu);
        where.OffsetHigh = static_cast<DWORD>(static_cast<unsigned long long>(at) >> 32);
        DWORD got = 0;
        if (ReadFile(handle, to, static_cast<DWORD>(n), &got, &where)) return got;
        return GetLastError() == ERROR_HANDLE_EOF ? 0 : -1;
    }

    bool is_remote() const {
        FILE_REMOTE_PROTOCOL_INFO info;
        return GetFileInformationByHandleEx(handle, FileRemoteProtocolInfo, &info, sizeof info) != 0;
    }
};

// Not a file on another machine: a lost connection would stop this program at the next page.
bool FileText::map() {
    File file(path_, true);
    Stamp before, after;
    if (!file.is_open() || !file.stamp(before) || file.is_remote()) return false;
    if (before.size == 0 || before.size > std::numeric_limits<std::size_t>::max()) return false;
    const auto size = static_cast<std::size_t>(before.size);
    // On either mapping failure, release this buffer before the read fallback.
    auto bytes = std::make_unique_for_overwrite<char[]>(size);
    const HANDLE mapping = CreateFileMappingW(file.handle, nullptr, PAGE_READONLY, 0, 0, nullptr);
    if (!mapping) return false;
    const void* view = MapViewOfFile(mapping, FILE_MAP_READ, 0, 0, size);
    CloseHandle(mapping);
    if (!view) return false;
    std::memcpy(bytes.get(), view, size);
    UnmapViewOfFile(view);
    if (!file.stamp(after) || after != before) changed();
    copy_.reset(bytes.release());
    size_ = size;
    used_map_ = true;
    return true;
}

#else

class FileText::File {
public:
    // O_NONBLOCK: don't wait for the writer of a pipe, which is then refused.
    File(const std::filesystem::path& path, bool) : fd(::open(path.c_str(), O_RDONLY | O_CLOEXEC | O_NONBLOCK)) {}
    ~File() {
        if (is_open()) ::close(fd);
    }
    File(const File&) = delete;
    File& operator=(const File&) = delete;

    const int fd;
    bool is_open() const { return fd >= 0; }

    // False when it isn't a regular file.
    bool stamp(Stamp& out) const {
        struct stat s;
        if (fstat(fd, &s) != 0 || !S_ISREG(s.st_mode)) return false;
#ifdef __APPLE__
        const timespec t = s.st_mtimespec;
#else
        const timespec t = s.st_mtim;
#endif
        out = {static_cast<unsigned long long>(s.st_size), static_cast<long long>(t.tv_sec), t.tv_nsec};
        return true;
    }

    // The number of bytes read at `at` (0 at the end), or -1.
    long long read_at(char* to, std::size_t n, std::size_t at) const {
        for (;;) {
            const ssize_t got = ::pread(fd, to, n, static_cast<off_t>(at));
            if (got >= 0 || errno != EINTR) return got;
        }
    }
};

bool FileText::map() { return false; }

#endif

FileText::FileText(const std::filesystem::path& path, Mode mode, const OnBlock& on_block) : path_(path) {
    if (mode == Mode::Read || !map()) read(on_block);
}

void FileText::changed() const { throw std::runtime_error(path_.string() + " changed while it was read; run the check again"); }

void FileText::Release::operator()(char* p) const noexcept {
#ifdef MAP_ANONYMOUS
    if (mapped_bytes) {
        munmap(p, mapped_bytes);
        return;
    }
#endif
    delete[] p;
}

void FileText::read(const OnBlock& on_block) {
    const File file(path_, false);
    if (!file.is_open()) throw std::runtime_error("cannot open " + path_.string());
    const std::string cannot_read = "cannot read " + path_.string();
    Stamp before, after;
    if (!file.stamp(before) || before.size > std::numeric_limits<std::size_t>::max()) throw std::runtime_error(cannot_read);
    const std::size_t size = static_cast<std::size_t>(before.size);
    std::size_t blocks = 0;  // bytes, over both reads
    // Reads the whole file, each block to where `to(at)` says, and gives it to `done`.
    auto pass = [&](auto to, auto done) {
        for (std::size_t at = 0; at < size;) {
            char* const p = to(at);
            const long long got = file.read_at(p, std::min(kBlock, size - at), at);
            if (got < 0) throw std::runtime_error(cannot_read);
            if (got == 0) changed();  // it is shorter now
            done(p, static_cast<std::size_t>(got), at);
            at += static_cast<std::size_t>(got);
            if (on_block) on_block(blocks += static_cast<std::size_t>(got));
        }
    };
#ifdef MAP_ANONYMOUS
    // Return large input buffers to the OS before building the polygon indexes.
    // These are private anonymous pages. Neither pass maps the input file.
    if (size >= 4 * kBlock) {
        void* p = mmap(nullptr, size, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
        if (p == nullptr) {
            // A mapping at address zero cannot be held by a unique_ptr.
            munmap(p, size);
        } else if (p != MAP_FAILED) {
            copy_.get_deleter().mapped_bytes = size;
            copy_.reset(static_cast<char*>(p));
        }
    }
#endif
    if (!copy_) copy_.reset(new char[size]);
    pass([&](std::size_t at) { return copy_.get() + at; }, [](const char*, std::size_t, std::size_t) {});
    {
        // A writer can restore the previous timestamp. Compare bytes on the same open file.
        const auto again = std::make_unique_for_overwrite<char[]>(std::min(kBlock, size));
        pass([&](std::size_t) { return again.get(); },
             [&](const char* p, std::size_t n, std::size_t at) {
                 if (std::memcmp(p, copy_.get() + at, n) != 0) changed();
             });
    }
    if (!file.stamp(after) || after != before) changed();
    size_ = size;
}

}  // namespace hd
