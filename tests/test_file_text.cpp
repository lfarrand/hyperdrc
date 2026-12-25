// SPDX-License-Identifier: AGPL-3.0-or-later
// Copyright (C) 2026 Lee Farrand
// The bytes of the board file, mapped or read, and changes to it meanwhile (src/file_text.cpp).
#include <catch2/catch_test_macros.hpp>
#include <catch2/matchers/catch_matchers_string.hpp>

#include <chrono>
#include <filesystem>
#include <fstream>
#include <stdexcept>
#include <string>
#include <string_view>
#include <system_error>

#ifndef _WIN32
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>
#endif

#include "file_text.hpp"
#include "fixtures.hpp"
#include "hd/board.hpp"

using namespace hd;
using Catch::Matchers::ContainsSubstring;
namespace fs = std::filesystem;

namespace {

constexpr std::size_t kBlock = FileText::kBlock;

std::string pattern(std::size_t size) {
    std::string text(size, '\0');
    for (std::size_t i = 0; i < size; ++i) text[i] = static_cast<char>(i * 7 + i / 251);
    return text;
}

// Puts the time of the last write an hour back, so that it tells of the next write.
void age(const fs::path& path) { fs::last_write_time(path, fs::last_write_time(path) - std::chrono::hours(1)); }

// Writes over the bytes at `at` and leaves the rest of the file as it is.
void overwrite(const fs::path& path, std::size_t at, std::string_view bytes) {
    std::fstream f(path, std::ios::binary | std::ios::in | std::ios::out);
    f.seekp(static_cast<std::streamoff>(at));
    f << bytes;
    f.close();
    REQUIRE(f);
}

}  // namespace

TEST_CASE("the text is the file's, mapped only where that is safe", "[file]") {
    // Sizes round a page's and a block's: the last page of a map is only partly the file's.
    for (std::size_t size : {std::size_t{1}, std::size_t{4095}, std::size_t{4096}, std::size_t{16384}, std::size_t{70001},
                             kBlock, 2 * kBlock + 1, 4 * kBlock, 4 * kBlock + 1}) {
        for (bool old : {false, true}) {
            const std::string text = pattern(size);
            const auto path = hd::test::write_tmp("file_text.bin", text);
            if (old) age(path);
            const FileText file(path), copied(path, FileText::Mode::Read);
            CHECK(file.used_map() == FileText::kMaps);
            CHECK_FALSE(copied.used_map());
            CHECK((file.view() == text));
            CHECK((copied.view() == text));
        }
    }
}

TEST_CASE("an empty file is read, and what can't be read is an error", "[file]") {
    const FileText empty(hd::test::write_tmp("file_text_empty", ""));
    CHECK_FALSE(empty.used_map());
    CHECK(empty.view().empty());
    CHECK_THROWS_WITH(FileText(hd::test::tmp_dir() / "file_text_none"), ContainsSubstring("cannot open"));
    CHECK_THROWS_AS(FileText(hd::test::tmp_dir()), std::runtime_error);  // a folder
    CHECK_THROWS_WITH(load_board(hd::test::write_tmp("file_text_empty.kicad_pcb", "")), ContainsSubstring("empty input"));
#ifndef _WIN32
    // A pipe without a writer: an error at once, not a wait.
    const auto pipe = hd::test::tmp_dir() / "file_text_pipe";
    fs::remove(pipe);
    REQUIRE(::mkfifo(pipe.c_str(), 0600) == 0);
    CHECK_THROWS_WITH(FileText(pipe), ContainsSubstring("cannot read"));
    fs::remove(pipe);
#endif
}

TEST_CASE("a file that changes while it is read is an error", "[file]") {
    const std::string text = pattern(4 * kBlock + 1);
    struct Change {
        const char* name;
        void (*make)(const fs::path&);
        bool needs_mtime = false;
    };
    const Change changes[] = {
        {"cut to nothing", [](const fs::path& p) { fs::resize_file(p, 0); }},
        {"cut where the read is", [](const fs::path& p) { fs::resize_file(p, kBlock); }},
        {"cut further on", [](const fs::path& p) { fs::resize_file(p, 2 * kBlock + 100); }},
        {"made longer", [](const fs::path& p) { std::ofstream(p, std::ios::binary | std::ios::app) << ' '; }},
        {"written over where it was read", [](const fs::path& p) { overwrite(p, 10, "changed"); }},
        {"written over where it is not read yet", [](const fs::path& p) { overwrite(p, 2 * kBlock, "changed"); }, true},
    };
    std::string after_ahead = text;
    after_ahead.replace(2 * kBlock, 7, "changed");
    // Exercise old and recent timestamps. A same-size overwrite ahead of the read cursor within
    // one filesystem timestamp tick (such as Windows NTFS) leaves both passes with the post-write
    // bytes and the same timestamp: it either throws if the clock ticked, or returns the whole
    // post-write file.
    for (bool old : {true, false}) {
        for (const Change& change : changes) {
            INFO(change.name << (old ? ", an old file" : ", a new file"));
            const auto path = hd::test::write_tmp("file_text_changed", text);
            if (old) age(path);
            auto on_block = [&](std::size_t n) {
                if (n == kBlock) change.make(path);
            };
            if (old || !change.needs_mtime) {
                CHECK_THROWS_WITH(FileText(path, FileText::Mode::Read, on_block), ContainsSubstring("changed while it was read"));
            } else {
                try {
                    const FileText file(path, FileText::Mode::Read, on_block);
                    CHECK((file.view() == after_ahead));
                } catch (const std::runtime_error& e) {
                    CHECK_THAT(e.what(), ContainsSubstring("changed while it was read"));
                }
            }
        }
    }
}

TEST_CASE("a restored modification time does not hide an overwrite", "[file]") {
    const std::string text = pattern(3 * kBlock);
    const auto path = hd::test::write_tmp("file_text_same_time", text);
    age(path);
    const auto written = fs::last_write_time(path);
    auto change_at = [&](std::size_t when) {
        return [&path, written, when](std::size_t n) {
            if (n != when) return;
            overwrite(path, 10, "changed");
            fs::last_write_time(path, written);
        };
    };
    CHECK_THROWS_WITH(FileText(path, FileText::Mode::Read, change_at(2 * kBlock)), ContainsSubstring("changed while it was read"));

    // After the part was read for the second time: the copy is still the whole of the old file.
    overwrite(path, 0, text);
    fs::last_write_time(path, written);
    const FileText file(path, FileText::Mode::Read, change_at(4 * kBlock));
    CHECK((file.view() == text));
}

TEST_CASE("nothing that happens to the file after it is opened changes the text", "[file]") {
    const std::string text = pattern(2 * kBlock);
    const auto path = hd::test::write_tmp("file_text_after", text);
    const FileText copied(path, FileText::Mode::Read);
    {
        const FileText file(path);
        fs::resize_file(path, 100);
        overwrite(path, 0, "changed");
        CHECK((file.view() == text));
    }
    fs::resize_file(path, 0);
    CHECK((copied.view() == text));
}

TEST_CASE("a file that another program has open for writing is read, not mapped", "[file]") {
    const auto path = hd::test::write_tmp("file_text_writer", "(kicad_pcb)");
    std::ofstream writer(path, std::ios::binary | std::ios::app);
    REQUIRE(writer);
    const FileText file(path);
    CHECK_FALSE(file.used_map());
    CHECK(file.view() == "(kicad_pcb)");
}

#ifndef _WIN32
TEST_CASE("a file cut short after it is opened doesn't stop the process", "[file]") {
    // In a process of its own, as the fault this guards against (SIGBUS, from a page of a map
    // that the file no longer has) can't be caught.
    const auto path = hd::test::write_tmp("file_text_cut", std::string(4 * kBlock, 'a'));
    const pid_t child = ::fork();
    REQUIRE(child >= 0);
    if (child == 0) {
        std::size_t seen = 0;
        try {
            const FileText file(path);
            if (::truncate(path.c_str(), 0) != 0) ::_exit(2);
            for (char c : file.view()) seen += c == 'a';
        } catch (...) {
            ::_exit(3);
        }
        ::_exit(seen == 4 * kBlock ? 0 : 1);
    }
    int status = 0;
    REQUIRE(::waitpid(child, &status, 0) == child);
    CHECK_FALSE(WIFSIGNALED(status));
    REQUIRE(WIFEXITED(status));
    CHECK(WEXITSTATUS(status) == 0);
}
#endif

TEST_CASE("a board file can be replaced or removed after it is loaded", "[file]") {
    const auto path = hd::test::write_tmp("file_text_board.kicad_pcb", hd::test::Pcb().segment(0, 0, 1, 0, 0.2, "F.Cu", "GND").str());
    const Board b = load_board(path);
    CHECK(b.tracks.size() == 1);
    std::error_code ec;
    CHECK(fs::remove(path, ec));  // Windows refuses this while a map is held
    CHECK_FALSE(ec);
    CHECK(b.nets.size() >= 2);  // the board keeps nothing of the text
}
