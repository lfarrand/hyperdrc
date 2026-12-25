#!/usr/bin/env python3
# SPDX-License-Identifier: AGPL-3.0-or-later
# Copyright (C) 2026 Lee Farrand
"""Tests for tools/platform_reports.py and for the jobs of ci.yml that use it. hyperdrc is
replaced by a fake, except in EndToEndTests (HD_BIN). Needs no KiCad."""
import argparse
import hashlib
import io
import json
import os
import re
import shutil
import struct
import subprocess
import sys
import tempfile
import threading
import unittest
from contextlib import redirect_stderr, redirect_stdout
from unittest import mock

ROOT = os.path.dirname(os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
sys.path.insert(0, os.path.join(ROOT, "tools"))
import platform_reports as pr  # noqa: E402

PLATFORMS = ["linux-x86-64", "windows-x86-64", "macos-arm64"]


def report(seconds="0.0012", threads="1", body='"violations": []', eol="\n"):
    return eol.join(["{", '  "hyperdrc_version": "0.1.0",', '  "seconds": %s,' % seconds, '  "threads": %s,' % threads,
                     "  " + body, "}", ""]).encode("utf-8")


def elf(machine):
    return b"\x7fELF\x02\x01\x01" + b"\0" * 9 + struct.pack("<HH", 2, machine)


def pe(machine, signature=b"PE\0\0"):
    return b"MZ" + b"\0" * 58 + struct.pack("<I", 0x80) + b"\0" * 64 + signature + struct.pack("<H", machine)


def macho(cpu):
    return b"\xcf\xfa\xed\xfe" + struct.pack("<I", cpu)


HEADERS = {"linux-x86-64": elf(62), "linux-arm64": elf(183), "windows-x86-64": pe(0x8664), "windows-arm64": pe(0xAA64),
           "macos-x86-64": macho(0x01000007), "macos-arm64": macho(0x0100000C)}


class FakeHyperdrc:
    """Writes a report with the board's name in it. `change(board, mode, threads)` can return
    (exit code, report)."""

    def __init__(self, change=lambda board, mode, threads: None):
        self.change, self.calls, self.lock = change, [], threading.Lock()

    def __call__(self, cmd, cwd, **kwargs):
        self_board = cmd[cmd.index("--input") + 1]
        assert os.path.isfile(os.path.join(cwd, self_board)), "the input is a file name in the board's folder"
        assert os.path.isabs(cmd[0]) and kwargs["timeout"] == pr.TIMEOUT
        threads = int(cmd[cmd.index("--threads") + 1])
        mode = "kicad" if "--creepage-kicad" in cmd else "default"
        with self.lock:
            self.calls.append((self_board, mode, threads))
        rc, data = self.change(self_board, mode, threads) or (
            2, report("0.%d" % len(self.calls), str(threads), '"source": "%s"' % self_board))
        if data is not None:
            with open(cmd[cmd.index("--report") + 1], "wb") as f:
                f.write(data)
        return subprocess.CompletedProcess(cmd, rc, "", "it failed")


class Tmp(unittest.TestCase):
    def setUp(self):
        self.tmp = tempfile.mkdtemp()
        self.addCleanup(shutil.rmtree, self.tmp)
        self.fixtures = os.path.join(self.tmp, "fixtures")
        for name in ("b.kicad_pcb", "a.kicad_pcb", "a.kicad_pro", "a.kicad_dru", "make_boards.py"):
            self.write("fixtures/" + name, name.encode())
        self.binary = self.program("macos-arm64")

    def path(self, name):
        return os.path.join(self.tmp, *name.split("/"))

    def write(self, name, data):
        os.makedirs(os.path.dirname(self.path(name)), exist_ok=True)
        with open(self.path(name), "wb") as f:
            f.write(data)
        return self.path(name)

    def read(self, name):
        with open(self.path(name), "rb") as f:
            return f.read()

    def program(self, platform):
        return self.write("bin/" + platform, HEADERS[platform])

    def main(self, *argv, runner=None):
        out, err = io.StringIO(), io.StringIO()
        with redirect_stdout(out), redirect_stderr(err):
            rc = pr.main(list(argv), runner or FakeHyperdrc())
        return rc, out.getvalue(), err.getvalue()


class RunFieldTests(unittest.TestCase):
    def test_only_the_run_fields_go(self):
        want = b'{\n  "hyperdrc_version": "0.1.0",\n  "violations": []\n}\n'
        for seconds, threads in (("0.0012", "1"), ("3.1e-05", "8"), ("1E+02", "16")):
            self.assertEqual(pr.without_run_fields(report(seconds, threads)), want)

    def test_the_other_bytes_stay(self):
        # Number formats, order and line ends are not changed, so a difference in them is found.
        a = pr.without_run_fields(report(body='"x": 1.500000'))
        self.assertNotEqual(a, pr.without_run_fields(report(body='"x": 1.5')))
        crlf = pr.without_run_fields(report(eol="\r\n"))
        self.assertEqual(crlf.count(b"\r\n"), 4)
        self.assertNotEqual(crlf, pr.without_run_fields(report()))

    def test_the_text_of_a_field_can_look_like_a_run_field(self):
        body = r'"notes": ["\n  \"seconds\": 1,\n"]'
        self.assertIn(rb'\"seconds\": 1', pr.without_run_fields(report(body=body)))

    def test_a_report_in_a_new_form_is_an_error(self):
        two = report().replace(b'  "threads": 1,\n', b'  "threads": 1,\n  "threads": 1,\n')
        for bad, why in ((report().replace(b"seconds", b"time"), "0 lines with the field 'seconds'"),
                         (two, "2 lines with the field 'threads'"),
                         (report()[:-3], "is not JSON"),
                         (report(body='"x": "\xff"').replace("\xff".encode(), b"\xff"), "is not JSON"),
                         (report(body='"timing": {"total": 1}'), "still has the field 'timing'"),
                         (report(body='"y": 1, "seconds": 2'), "still has the field 'seconds'")):
            with self.assertRaisesRegex(pr.ReportError, why):
                pr.without_run_fields(bad)


class PlatformTests(Tmp):
    def test_known_programs(self):
        for name in HEADERS:
            self.assertEqual(pr.binary_platform(self.program(name)), name)

    def test_other_files(self):
        for data in (b"", b"#!/bin/sh\n", b"\x7fELF", b"\x7fELF\x02\x02" + b"\0" * 20, elf(8), b"MZ", pe(0x14C),
                     pe(0x8664, b"NE\0\0"), macho(12), b"\xcf\xfa\xed\xfe"):
            with self.assertRaisesRegex(pr.ReportError, "is not a program for a known platform", msg=data):
                pr.binary_platform(self.write("bin/x", data))


class WriteTests(Tmp):
    def bundle(self, name="out", runner=None, seeds=(3, 5), jobs=2):
        return pr.write(self.binary, self.path(name), self.fixtures, seeds, jobs, runner or FakeHyperdrc())

    def test_the_bundle(self):
        fake = FakeHyperdrc()
        self.assertEqual(self.bundle(runner=fake), 8)
        files = pr.files_in(self.path("out"))
        self.assertEqual(files, set(pr.expected_files(self.fixtures, [3, 5])) | {"platform.json"})
        self.assertEqual(files, {"index.json", "platform.json"} | {
            "reports/%s.%s.json" % (b, m) for b in ("fixtures/a", "fixtures/b", "generated/fuzz3", "generated/fuzz5")
            for m in ("default", "kicad")})
        self.assertEqual(json.loads(self.read("out/platform.json")), {"platform": "macos-arm64"})
        self.assertEqual(sorted(fake.calls), sorted((b + ".kicad_pcb", m, t) for b in ("a", "b", "fuzz3", "fuzz5")
                                                    for m in ("default", "kicad") for t in (1, 8)))
        self.assertNotIn(b"seconds", self.read("out/reports/fixtures/a.kicad.json"))

    def test_the_index(self):
        self.bundle(runner=FakeHyperdrc(lambda b, m, t: (3, report()) if (b, m) == ("b.kicad_pcb", "kicad") else None))
        index = json.loads(self.read("out/index.json"))
        self.assertEqual(sorted(index), ["fixtures/a", "fixtures/b", "generated/fuzz3", "generated/fuzz5"])
        self.assertEqual(index["fixtures/b"]["exit"], {"default": 2, "kicad": 3})
        self.assertEqual(sorted(index["fixtures/a"]["inputs"]), ["a.kicad_dru", "a.kicad_pcb", "a.kicad_pro"])
        self.assertEqual(index["fixtures/b"]["inputs"], {"b.kicad_pcb": hashlib.sha256(b"b.kicad_pcb").hexdigest()})
        self.assertIn("fuzz3.kicad_pro", index["generated/fuzz3"]["inputs"])

    def test_two_runs_give_the_same_bundle(self):
        self.bundle("one", jobs=1)
        self.bundle("two", jobs=4)
        for f in pr.files_in(self.path("one")):
            self.assertEqual(self.read("one/" + f), self.read("two/" + f), f)

    def test_a_report_that_depends_on_the_threads(self):
        def change(board, mode, threads):
            if (board, mode, threads) == ("fuzz5.kicad_pcb", "kicad", 8):
                return 2, report(body='"source": "fuzz5.kicad_pcc"')
        with self.assertRaisesRegex(pr.ReportError, r"(?s)^generated/fuzz5, mode kicad: not the same with 1 and 8 threads.*-  .*pcb.*\+  .*pcc"):
            self.bundle(runner=FakeHyperdrc(change))
        self.assertNotIn("index.json", pr.files_in(self.path("out")))

    def test_an_exit_code_that_depends_on_the_threads(self):
        with self.assertRaisesRegex(pr.ReportError, r"exit 2 and 3"):
            self.bundle(runner=FakeHyperdrc(lambda b, m, t: (2 if t == 1 else 3, report())))

    def test_hyperdrc_fails(self):
        for rc in (1, 64, -11):
            with self.assertRaisesRegex(pr.ReportError, "^fixtures/a, mode default: hyperdrc exit %d: it failed" % rc):
                self.bundle(runner=FakeHyperdrc(lambda b, m, t, rc=rc: (rc, None)))
        with self.assertRaisesRegex(pr.ReportError, "No such file|cannot find"):       # exit 0, and no report
            self.bundle(runner=FakeHyperdrc(lambda b, m, t: (0, None)))

    def test_hyperdrc_does_not_stop(self):
        def slow(cmd, **_):
            raise subprocess.TimeoutExpired(cmd, 600)
        with self.assertRaisesRegex(pr.ReportError, "timed out after 600 seconds"):
            self.bundle(runner=slow)

    def test_an_old_bundle_is_not_mixed_in(self):
        self.write("out/reports/fixtures/old.kicad.json", b"{}")
        with self.assertRaisesRegex(pr.ReportError, "is not empty"):
            self.bundle()

    def test_no_boards(self):
        os.makedirs(self.path("empty"))
        with self.assertRaisesRegex(pr.ReportError, "no boards in"):
            pr.write(self.binary, self.path("out"), self.path("empty"), [1], 1, FakeHyperdrc())

    def test_the_command(self):
        rc, out, err = self.main("write", "--hyperdrc", self.binary, "--out", self.path("out"), "--fixtures", self.fixtures, "--seeds", "0:2")
        self.assertEqual((rc, err), (0, ""))
        self.assertIn("8 reports of macos-arm64 in ", out)
        rc, out, err = self.main("write", "--hyperdrc", self.binary, "--out", self.path("out"), "--fixtures", self.fixtures, "--seeds", "0:2")
        self.assertEqual((rc, out), (1, ""))
        self.assertIn("platform_reports: %s is not empty" % self.path("out"), err)
        for seeds in ("0:0", "1,1", "x", ""):
            self.assertEqual(self.main("write", "--hyperdrc", self.binary, "--out", self.path("o"), "--seeds", seeds)[0], 1, seeds)
        self.assertEqual(self.main("write", "--hyperdrc", self.path("none"), "--out", self.path("o"), "--fixtures", self.fixtures)[0], 1)
        with self.assertRaises(SystemExit):
            self.main("write", "--hyperdrc", self.binary, "--out", self.path("o"), "--jobs", "0")

    def test_the_default_boards_are_those_of_the_plan(self):
        files = pr.expected_files(pr.FIXTURES, pr.seed_list(pr.SEEDS))
        self.assertEqual(sum(f.startswith("reports/generated/") for f in files), 400)
        self.assertIn("reports/fixtures/pad_rules.kicad.json", files)
        self.assertIn("reports/generated/fuzz199.default.json", files)


class CompareTests(Tmp):
    def setUp(self):
        super().setUp()
        self.names = PLATFORMS
        for name in self.names:
            self.assertEqual(self.main("write", "--hyperdrc", self.program(name), "--out", self.path(name), "--fixtures", self.fixtures,
                                       "--seeds", "1")[0], 0)

    def compare(self, names=None, seeds="1"):
        return self.main("compare", *["%s=%s" % (n, self.path(n)) for n in names or self.names], "--fixtures", self.fixtures, "--seeds", seeds)

    def test_the_same(self):
        self.assertEqual(self.compare(), (0, "The 7 files are the same on linux-x86-64, windows-x86-64, macos-arm64.\n", ""))

    def test_one_byte_in_each_file_of_each_platform(self):
        for name in self.names:
            for file in pr.expected_files(self.fixtures, [1]):
                good = self.read("%s/%s" % (name, file))
                bad = bytearray(good)
                bad[len(bad) // 2] ^= 1
                self.write("%s/%s" % (name, file), bytes(bad))
                rc, out, err = self.compare()
                self.assertEqual(rc, 1, (name, file))
                self.assertIn("%s: linux-x86-64 and %s are different" % (file, name if name != self.names[0] else self.names[1]), out)
                self.assertIn("first different byte: %d, " % (len(bad) // 2), out)
                self.assertIn("%d different files" % (2 if name == self.names[0] else 1), err)
                self.write("%s/%s" % (name, file), good)
        self.assertEqual(self.compare()[0], 0)

    def test_the_first_different_lines_are_shown(self):
        file = "reports/fixtures/a.kicad.json"
        good = self.read("linux-x86-64/" + file)
        self.write("windows-x86-64/" + file, good.replace(b"a.kicad_pcb", b"a.kicad_pcB"))
        rc, out, _ = self.compare()
        self.assertEqual(rc, 1)
        self.assertEqual(out, '%s: linux-x86-64 and windows-x86-64 are different\n'
                              '  first different byte: %d, on line 3 (%d and %d bytes)\n  --- linux-x86-64\n  +++ windows-x86-64\n'
                              '  -  "source": "a.kicad_pcb"\n  +  "source": "a.kicad_pcB"\n'
                         % (file, good.index(b'b"'), len(good), len(good)))

    def test_line_ends(self):
        file = "windows-x86-64/reports/generated/fuzz1.default.json"
        self.write(file, self.read(file).replace(b"\n", b"\r\n"))
        rc, out, _ = self.compare()
        self.assertEqual(rc, 1)
        self.assertIn("\n  -{\n", out)
        self.assertIn("\n  +{\\r\n", out)

    def test_a_missing_file(self):
        os.remove(self.path("macos-arm64/reports/generated/fuzz1.kicad.json"))
        rc, out, err = self.compare()
        self.assertEqual((rc, out), (1, "macos-arm64: reports/generated/fuzz1.kicad.json is missing\n"))
        self.assertIn("1 problems with the bundles, 0 different files", err)

    def test_a_file_that_is_missing_on_all_platforms(self):
        for name in self.names:
            os.remove(self.path(name + "/reports/fixtures/b.default.json"))
        rc, out, _ = self.compare()
        self.assertEqual((rc, out.count("reports/fixtures/b.default.json is missing")), (1, 3))
        self.assertEqual(self.compare(seeds="1,2")[0], 1)          # no bundle has seed 2

    def test_a_file_that_is_not_expected(self):
        self.write("linux-x86-64/reports/fixtures/c.kicad.json", b"{}\n")
        self.assertEqual(self.compare()[:2], (1, "linux-x86-64: reports/fixtures/c.kicad.json is not expected\n"))

    def test_a_missing_bundle(self):
        for gone in self.names:
            shutil.move(self.path(gone), self.path("away"))
            rc, out, _ = self.compare()
            self.assertEqual(rc, 1)
            self.assertEqual(out, "%s: there is no bundle at %s\n" % (gone, self.path(gone)))
            os.makedirs(self.path(gone))                            # an empty one is not a pass
            rc, out, _ = self.compare()
            self.assertEqual((rc, out.count(" is missing\n")), (1, 7))
            self.assertIn("%s: cannot read platform.json" % gone, out)
            os.rmdir(self.path(gone))
            shutil.move(self.path("away"), self.path(gone))

    def test_a_bundle_of_the_wrong_platform(self):
        self.write("windows-x86-64/platform.json", self.read("linux-x86-64/platform.json"))
        self.assertEqual(self.compare()[:2], (1, "windows-x86-64: the bundle is from hyperdrc for linux-x86-64\n"))
        for bad in (b"[]", b"{}", b"no JSON"):
            self.write("windows-x86-64/platform.json", bad)
            rc, out, _ = self.compare()
            self.assertEqual(rc, 1)
            self.assertIn("windows-x86-64: cannot read platform.json", out)

    def test_long_output_is_cut(self):
        for file in pr.expected_files(self.fixtures, [1]):
            self.write("macos-arm64/" + file, b"x" * 5000 + b"\n")
        with mock.patch.object(pr, "MAX_FILES", 2):
            rc, out, err = self.compare()
        self.assertEqual(rc, 1)
        self.assertIn("... and 5 more\n", out)
        self.assertLess(len(out), 3000)
        self.assertIn("7 different files", err)

    def test_same_platform_build_variants(self):
        self.assertEqual(
            self.main("write", "--hyperdrc", self.program("linux-x86-64"), "--out", self.path("linux-lto"),
                      "--fixtures", self.fixtures, "--seeds", "1")[0], 0)
        rc, out, err = self.main(
            "compare",
            "linux-x86-64:release=" + self.path("linux-x86-64"),
            "linux-x86-64:lto=" + self.path("linux-lto"),
            "--fixtures", self.fixtures, "--seeds", "1",
        )
        self.assertEqual((rc, out, err), (0, "The 7 files are the same on linux-x86-64:release, linux-x86-64:lto.\n", ""))
        # Mismatched platform still fails when a :label is used.
        rc, out, _ = self.main(
            "compare",
            "linux-x86-64:release=" + self.path("linux-x86-64"),
            "linux-x86-64:lto=" + self.path("macos-arm64"),
            "--fixtures", self.fixtures, "--seeds", "1",
        )
        self.assertEqual((rc, out), (1, "linux-x86-64:lto: the bundle is from hyperdrc for macos-arm64\n"))

    def test_the_command_needs_different_platforms(self):
        one = "linux-x86-64=" + self.path("linux-x86-64")
        for args in ([], [one], [one, one], [one, "macos-arm64"], [one, "=x"], [one, "macos-arm64="],
                     [one, ":lto=" + self.path("linux-x86-64")], [one, "linux-x86-64:=" + self.path("linux-x86-64")]):
            with self.assertRaises(SystemExit, msg=args), redirect_stderr(io.StringIO()):
                pr.main(["compare"] + args)
        self.assertEqual(self.main("compare", one, "macos-arm64=" + self.path("macos-arm64"), "--fixtures", self.path("none"))[0], 1)
        for bad in ("x", ":lto=dir", "linux-x86-64:=dir"):
            with self.assertRaises(argparse.ArgumentTypeError, msg=bad):
                pr.named_bundle(bad)


class DifferenceTests(unittest.TestCase):
    def test_one_text_is_the_start_of_the_other(self):
        self.assertEqual(pr.first_difference(b"a\n", b"a\nb\n", "x", "y"),
                         ["  first different byte: 2, on line 2 (2 and 4 bytes)", "  --- x", "  +++ y", "  +b"])
        self.assertEqual(pr.first_difference(b"a", b"a\n", "x", "y")[1:], ["  --- x", "  +++ y", "  -a", "  +a\\n"])

    def test_a_difference_far_into_a_line(self):
        a, b = (b"p" * 1000 + x + b"q" * 100 + b"\n" + x for x in (b"1", b"2"))      # the next line is different too
        lines = pr.first_difference(a, b, "x", "y")
        self.assertEqual(lines[1:3], ["  --- x", "  +++ y"])
        self.assertEqual(lines[3:], ["  -" + "p" * 40 + "1" + "q" * 39, "  +" + "p" * 40 + "2" + "q" * 39])

    def test_many_lines(self):
        a = b"".join(b"a%d\n" % i for i in range(9999))
        self.assertEqual(len(pr.first_difference(a, a.replace(b"a", b"b"), "x", "y")), 3 + 2 * pr.MAX_LINES)

    def test_text_that_a_console_cannot_show(self):
        out = "\n".join(pr.first_difference("é\t".encode(), b"\xff\t", "x", "y"))
        self.assertTrue(out.isascii())
        self.assertIn("-\\xe9\\t", out)


class WorkflowTests(unittest.TestCase):
    """The jobs in ci.yml: each platform writes its bundle, and one job compares all of them."""

    def setUp(self):
        with open(os.path.join(ROOT, ".github", "workflows", "ci.yml"), encoding="utf-8") as f:
            ci = f.read()
        self.build = ci.split("  build-test:\n", 1)[1].split("\n  platform-reports:\n", 1)[0]
        self.compare = re.split(r"\n  (?=[a-z-]+:\n)", ci.split("\n  platform-reports:\n", 1)[1], maxsplit=1)[0]

    def test_each_platform_of_the_plan_writes_a_bundle(self):
        self.assertEqual(sorted(re.findall(r"^ +platform: (\S+)$", self.build, re.M)), sorted(PLATFORMS))
        self.assertEqual(self.build.count("tools/platform_reports.py write"), 1)
        self.assertIn("name: platform-reports-${{ matrix.platform }}\n", self.build)
        self.assertIn("if-no-files-found: error", self.build)

    def test_the_comparison_names_all_bundles(self):
        self.assertEqual(sorted(re.findall(r"(\S+)=bundles/platform-reports-(\S+)", self.compare)), sorted((p, p) for p in PLATFORMS))
        self.assertIn("needs: build-test\n", self.compare)

    def test_the_comparison_cannot_be_skipped_or_ignored(self):
        # When a build job fails, a job that needs it is skipped unless its `if:` says otherwise.
        self.assertIn("if: ${{ !cancelled() }}\n", self.compare)
        for text in (self.build, self.compare):
            self.assertNotIn("continue-on-error", text)
            self.assertNotIn("|| true", text)

    def test_all_boards_are_used(self):
        for text in (self.build, self.compare):
            self.assertNotIn("--seeds", text)       # the default: 200 seeds
            self.assertNotIn("--fixtures", text)
        self.assertEqual(pr.SEEDS, "0:200")

    def test_one_version_of_python_makes_the_boards(self):
        self.assertEqual(len(re.findall(r'^ +python-version: "3\.\d+"$', self.build, re.M)), 1)

    def test_lto_reports_job_compares_release_and_lto(self):
        with open(os.path.join(ROOT, ".github", "workflows", "ci.yml"), encoding="utf-8") as f:
            ci = f.read()
        self.assertIn("\n  lto-reports:\n", ci)
        lto = re.split(r"\n  (?=[a-z-]+:\n)", ci.split("\n  lto-reports:\n", 1)[1], maxsplit=1)[0]
        self.assertIn("-DHD_LTO=ON", lto)
        self.assertIn("tools/platform_reports.py compare", lto)
        self.assertIn("linux-x86-64:release=", lto)
        self.assertIn("linux-x86-64:lto=", lto)
        self.assertNotIn("continue-on-error", lto)
        self.assertNotIn("|| true", lto)


@unittest.skipUnless(os.environ.get("HD_BIN"), "HD_BIN not set")
class EndToEndTests(Tmp):
    def test_real_reports(self):
        # A few fixture boards with creepage, arcs, zones and pads, and a few generated boards.
        os.makedirs(self.path("real"))
        for name in ("arc_centres", "area_rules", "creep_round_walls", "pad_rules"):
            for ext in pr.INPUTS:
                source = os.path.join(pr.FIXTURES, name + ext)
                if os.path.exists(source):
                    shutil.copy(source, self.path("real"))
        binary = os.environ["HD_BIN"]
        for out in ("one", "two"):
            self.assertEqual(pr.write(binary, self.path(out), self.path("real"), [0, 1, 2], 2), 14)
        platform = pr.binary_platform(binary)
        problems, different = pr.compare([(platform, self.path("one")), (platform, self.path("two"))],
                                         pr.expected_files(self.path("real"), [0, 1, 2]))
        self.assertEqual((problems, different), ([], []))
        text = self.read("one/reports/fixtures/pad_rules.kicad.json")
        self.assertNotIn(self.tmp.encode(), text)
        self.assertEqual(json.loads(text)["source"], "pad_rules.kicad_pcb")
        self.assertNotIn(b"\r", text)
        self.assertTrue(json.loads(text)["violations"])


if __name__ == "__main__":
    unittest.main()
