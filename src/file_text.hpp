// SPDX-License-Identifier: AGPL-3.0-or-later
// Copyright (C) 2026 Lee Farrand
#pragma once
// The parser uses an owned copy of a regular file. Check for concurrent edits
// during acquisition. These checks cannot guarantee an atomic snapshot.

#include <cstddef>
#include <filesystem>
#include <functional>
#include <memory>
#include <string_view>

namespace hd {

class FileText {
public:
    enum class Mode { Map, Read };
    // Called after each block of a read with the bytes read so far. For tests, which change the
    // file at that point.
    using OnBlock = std::function<void(std::size_t)>;
    static constexpr std::size_t kBlock = std::size_t{1} << 20;

    // Whether Mode::Map ever maps. Only on Windows: a file there can be opened so that others
    // can't write to it, and can't be cut short while it is mapped. On Linux and macOS nothing
    // stops another program from cutting a mapped file, and to touch a page past the new end
    // stops this program (SIGBUS), so every file is read.
#ifdef _WIN32
    static constexpr bool kMaps = true;
#else
    static constexpr bool kMaps = false;
#endif

    // Opens `path`. Mode::Map maps the file if that is safe, and else reads it as Mode::Read
    // does. Throws std::runtime_error when the file can't be opened or read, isn't a regular
    // file, or is changed while it is read.
    explicit FileText(const std::filesystem::path& path, Mode mode = Mode::Map, const OnBlock& on_block = {});
    FileText(const FileText&) = delete;
    FileText& operator=(const FileText&) = delete;

    std::string_view view() const { return {copy_.get(), size_}; }
    bool used_map() const { return used_map_; }

private:
    // What the system says about a file that changes when it is written to.
    struct Stamp {
        unsigned long long size = 0;
        long long written = 0;
        long nanos = 0;
        bool operator==(const Stamp&) const = default;
    };
    class File;  // an open file

    std::filesystem::path path_;
    struct Release {
        std::size_t mapped_bytes = 0;
        void operator()(char* p) const noexcept;
    };
    std::unique_ptr<char[], Release> copy_{nullptr, Release{}};
    bool used_map_ = false;
    std::size_t size_ = 0;

    void read(const OnBlock& on_block);
    bool map();
    [[noreturn]] void changed() const;
};

}  // namespace hd
