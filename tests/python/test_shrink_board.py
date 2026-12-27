#!/usr/bin/env python3
# SPDX-License-Identifier: AGPL-3.0-or-later
# Copyright (C) 2026 Lee Farrand
"""Tests for tools/shrink_board.py. Set HD_BIN to include the real hyperdrc tests."""
import io
import json
import os
import subprocess
import sys
import tempfile
import unittest
from unittest import mock

from fake_drc import kicad_report

ROOT = os.path.dirname(os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
sys.path.insert(0, os.path.join(ROOT, "tools"))
import bench  # noqa: E402
import shrink_board as sb  # noqa: E402

HD_BIN = os.environ.get("HD_BIN")


def make_board_text(items, nets=None, edge_cuts=None):
    nets = nets if nets is not None else ['(net 0 "")', '(net 1 "N1")', '(net 2 "N2")', '(net 3 "UNUSED")']
    edge_cuts = edge_cuts if edge_cuts is not None else [
        '(gr_rect (start 0 0) (end 80 60) (stroke (width 0.05) (type default)) (fill no) (layer "Edge.Cuts") '
        '(uuid "00000000-0000-4000-8000-000000000001"))'
    ]
    lines = [
        "(kicad_pcb",
        "\t(version 20241229)",
        '\t(generator "test")',
        '\t(layers (0 "F.Cu" signal) (2 "B.Cu" signal) (25 "Edge.Cuts" user))',
        "\t(setup (pad_to_mask_clearance 0))",
    ]
    for block in (nets, edge_cuts, items):
        for entry in block:
            lines.append("\t" + entry)
    lines.append(")")
    return "\n".join(lines) + "\n"


def seg(idx, x0, y0, x1, y1, net=1, width=0.2):
    uid = "10000000-0000-4000-8000-%012d" % idx
    return '(segment (start %g %g) (end %g %g) (width %g) (layer "F.Cu") (net %d) (uuid "%s"))' % (
        x0, y0, x1, y1, width, net, uid
    )


def footprint(idx, x, y, pads, extra=()):
    uid = "20000000-0000-4000-8000-%012d" % idx
    lines = [
        '(footprint "L:U%d" (layer "F.Cu") (uuid "%s") (at %g %g)' % (idx, uid, x, y),
        '\t\t(property "Reference" "U%d" (at 0 -2 0) (layer "F.SilkS") (uuid "30000000-0000-4000-8000-%012d"))' % (idx, idx),
    ]
    for e in extra:
        lines.append("\t\t" + e)
    for p in pads:
        lines.append("\t\t" + p)
    lines.append("\t)")
    return "\n".join(lines)


class SexprSpanTests(unittest.TestCase):
    def test_quoted_parens_escapes_and_comments(self):
        dru = (
            "# leading comment\n"
            "(version 1)\n"
            '(rule "a(b)\\"c\\\\" (condition "A.NetName == \'x)y\'") (constraint clearance (min 0.2mm)))\n'
            "# trailing comment without newline"
        )
        fixed, rules = sb.split_dru(dru)
        self.assertEqual([h for h, _ in fixed], ["version"])
        self.assertEqual([h for h, _ in rules], ["rule"])
        self.assertIn('a(b)\\"c\\\\', rules[0][1])
        rebuilt = sb.build_dru(fixed, rules)
        self.assertIn("(version 1)", rebuilt)
        self.assertIn("(rule ", rebuilt)
        self.assertEqual(sb.build_dru([], []), "")

    def test_split_and_join_edge_cases(self):
        self.assertEqual(sb.parse_top_forms("()"), [("", "()")])
        self.assertEqual(sb.parse_top_forms('("quoted_head" a)'), [("quoted_head", '("quoted_head" a)')])
        hdr, children = sb.split_list('(footprint "lib:R" (at 0 0) (pad "1" smd rect))')
        self.assertEqual(hdr, 'footprint "lib:R"')
        self.assertEqual([h for h, _ in children], ["at", "pad"])
        self.assertEqual(sb.join_list("empty", []), "(empty)\n")

    def test_malformed_sexpr_errors(self):
        for bad in (
            '(a "unterminated)',
            '(a "bad_escape\\',
            "(a (b)",
            "(a (b)   ",
            "trailing",
        ):
            with self.assertRaises(ValueError, msg=bad):
                sb.parse_top_forms(bad)
        for bad_list in ("not_a_list", "((nested))", "()"):
            with self.assertRaises(ValueError, msg=bad_list):
                sb.split_list(bad_list)
        with self.assertRaises(ValueError):
            sb.split_board("(other (version 1))")
        with self.assertRaises(ValueError):
            sb.split_board("(kicad_pcb) (kicad_pcb)")

    def test_unreferenced_nets(self):
        nets = [
            ("net", '(net 0 "")'),
            ("net", '(net 1 "A")'),
            ("net", '(net 2 "B")'),
            ("net", '(net 3 "C")'),
            ("net", '(net 4 "D")'),
            ("net", "(net bad)"),
        ]
        items = [
            ("segment", '(segment (net 1))'),
            ("zone", '(zone (net_name "B"))'),
            ("pad", '(pad "1" (net "C"))'),
        ]
        self.assertEqual(sb.unreferenced_net_indices(nets, items), [4])


class PrivacyWarningTests(unittest.TestCase):
    def test_missing_or_invalid_corpus_warns(self):
        with tempfile.TemporaryDirectory() as d:
            board = os.path.join(d, "secret.kicad_pcb")
            with open(board, "w", encoding="utf-8") as f:
                f.write("(kicad_pcb)\n")
            err = io.StringIO()
            self.assertTrue(sb.warn_if_private(board, corpus_path=os.path.join(d, "missing.json"), err=err))
            self.assertIn("WARNING:", err.getvalue())
            self.assertIn("private", err.getvalue())

            bad_json = os.path.join(d, "bad.json")
            with open(bad_json, "w", encoding="utf-8") as f:
                f.write("{not json")
            self.assertFalse(sb.is_in_corpus(board, corpus_path=bad_json))

            not_list = os.path.join(d, "obj.json")
            with open(not_list, "w", encoding="utf-8") as f:
                json.dump({"boards": "nope"}, f)
            self.assertFalse(sb.is_in_corpus(board, corpus_path=not_list))

    def test_listed_board_does_not_warn_and_unlisted_warns(self):
        with tempfile.TemporaryDirectory() as d:
            pub = os.path.join(d, "open.kicad_pcb")
            pub2 = os.path.join(d, "open2.kicad_pcb")
            priv = os.path.join(d, "private.kicad_pcb")
            for p in (pub, pub2, priv):
                with open(p, "w", encoding="utf-8") as f:
                    f.write("(kicad_pcb)\n")

            corpus_dict = os.path.join(d, "corpus.json")
            with open(corpus_dict, "w", encoding="utf-8") as f:
                json.dump({"boards": ["open.kicad_pcb", {"path": pub2}, {"board": ""}, 42]}, f)
            err = io.StringIO()
            self.assertFalse(sb.warn_if_private(pub, corpus_path=corpus_dict, err=err))
            self.assertEqual(err.getvalue(), "")
            self.assertTrue(sb.is_in_corpus(pub2, corpus_path=corpus_dict))
            self.assertTrue(sb.warn_if_private(priv, corpus_path=corpus_dict, err=err))
            self.assertIn("private.kicad_pcb", err.getvalue())

            corpus_list = os.path.join(d, "corpus_list.json")
            with open(corpus_list, "w", encoding="utf-8") as f:
                json.dump([{"file": "open.kicad_pcb"}], f)
            self.assertTrue(sb.is_in_corpus(pub, corpus_path=corpus_list))

    def test_item116_corpus_manifest_and_cache_layout(self):
        with tempfile.TemporaryDirectory() as d:
            commit = "6166455ade2685559d2472e8ec8e178f5279bd14"
            manifest = os.path.join(d, "corpus.json")
            with open(manifest, "w", encoding="utf-8") as f:
                json.dump({
                    "boards": [{
                        "name": "hackrf-one",
                        "repo": "https://github.com/greatscottgadgets/hackrf",
                        "commit": commit,
                        "path": "hardware/hackrf-one/hackrf-one.kicad_pcb",
                        "license": "GPL-2.0",
                        "format": 20211014,
                    }]
                }, f)

            # Unverified cache path without cryptographic provenance still warns (cannot verify
            # board or local sidecar bytes against the pinned commit).
            cached = os.path.join(d, "corpus-cache", "hackrf-one", commit, "hackrf-one.kicad_pcb")
            os.makedirs(os.path.dirname(cached))
            with open(cached, "w", encoding="utf-8", newline="\n") as f:
                f.write("(kicad_pcb)\n")
            with open(os.path.splitext(cached)[0] + ".kicad_pro", "w", encoding="utf-8", newline="\n") as f:
                f.write('{"text_variables": {"Note": "local"}}\n')
            self.assertFalse(sb.is_in_corpus(cached, corpus_path=manifest))

            # Upstream clone layout: only suppressed when backed by a real git checkout of the
            # listed repo at the listed commit (arbitrary matching path suffixes still warn).
            plain_suffix = os.path.join(d, "unrelated", "hardware", "hackrf-one", "hackrf-one.kicad_pcb")
            os.makedirs(os.path.dirname(plain_suffix))
            with open(plain_suffix, "w", encoding="utf-8", newline="\n") as f:
                f.write("(kicad_pcb)\n")
            self.assertFalse(sb.is_in_corpus(plain_suffix, corpus_path=manifest))

            # A real git checkout with a matching remote and matching HEAD commit suppresses warning.
            clone_root = os.path.join(d, "upstream")
            cloned = os.path.join(clone_root, "hardware", "hackrf-one", "hackrf-one.kicad_pcb")
            os.makedirs(os.path.dirname(cloned))
            with open(cloned, "w", encoding="utf-8", newline="\n") as f:
                f.write("(kicad_pcb)\n")
            subprocess.run(["git", "init", "-q", clone_root], check=True)
            subprocess.run(["git", "-C", clone_root, "remote", "add", "origin",
                            "https://github.com/greatscottgadgets/hackrf.git"], check=True)
            subprocess.run(["git", "-C", clone_root, "config", "user.email", "t@example.com"], check=True)
            subprocess.run(["git", "-C", clone_root, "config", "user.name", "Test"], check=True)
            subprocess.run(["git", "-C", clone_root, "add", "."], check=True)
            subprocess.run(["git", "-C", clone_root, "-c", "commit.gpgsign=false",
                            "commit", "-q", "-m", "init"], check=True)
            real_head = subprocess.check_output(["git", "-C", clone_root, "rev-parse", "HEAD"], text=True).strip()
            # Wrong commit SHA still warns.
            self.assertFalse(sb.is_in_corpus(cloned, corpus_path=manifest))
            # Update manifest to real_head -> concrete repo + commit match suppresses warning.
            with open(manifest, "w", encoding="utf-8") as f:
                json.dump({
                    "boards": [{
                        "name": "hackrf-one",
                        "repo": "https://github.com/greatscottgadgets/hackrf",
                        "commit": real_head,
                        "path": "hardware/hackrf-one/hackrf-one.kicad_pcb",
                        "license": "GPL-2.0",
                        "format": 20211014,
                    }]
                }, f)
            self.assertTrue(sb.is_in_corpus(cloned, corpus_path=manifest))
            # Symlink pointing to the clean checkout board (with a local sidecar) still warns.
            if hasattr(os, "symlink"):
                alias_dir = os.path.join(d, "alias_work")
                os.makedirs(alias_dir)
                alias_pcb = os.path.join(alias_dir, "copy.kicad_pcb")
                try:
                    os.symlink(cloned, alias_pcb)
                except OSError:
                    alias_pcb = None
                if alias_pcb:
                    with open(os.path.join(alias_dir, "copy.kicad_pro"), "w", encoding="utf-8", newline="\n") as f:
                        f.write('{"text_variables": {"Note": "local"}}\n')
                    self.assertFalse(sb.is_in_corpus(alias_pcb, corpus_path=manifest))
            # Simulated Windows core.autocrlf=true checkout with CRLF on disk still matches its LF blob,
            # while binary blobs and modified content still require exact bytes.
            with mock.patch.dict(os.environ, {}, clear=False):
                os.environ.pop("GIT_CONFIG_PARAMETERS", None)
                subprocess.run(["git", "-C", clone_root, "config", "core.autocrlf", "true"], check=True)
                with open(cloned, "wb") as f:
                    f.write(b"(kicad_pcb)\r\n")
                self.assertTrue(sb.is_in_corpus(cloned, corpus_path=manifest))
                subprocess.run(["git", "-C", clone_root, "config", "core.autocrlf", "false"], check=True)
                self.assertFalse(sb.is_in_corpus(cloned, corpus_path=manifest))
            with open(cloned, "wb") as f:
                f.write(b"(kicad_pcb)\n")
            self.assertTrue(sb.is_in_corpus(cloned, corpus_path=manifest))
            # Locally modified board in the matching checkout still warns.
            with open(cloned, "w", encoding="utf-8") as f:
                f.write('(kicad_pcb (net 1 "local change"))\n')
            self.assertFalse(sb.is_in_corpus(cloned, corpus_path=manifest))
            # Restore clean content and verify warning is suppressed again.
            with open(cloned, "w", encoding="utf-8", newline="\n") as f:
                f.write("(kicad_pcb)\n")
            self.assertTrue(sb.is_in_corpus(cloned, corpus_path=manifest))
            # assume-unchanged does not defeat byte-level blob comparison.
            subprocess.run(["git", "-C", clone_root, "update-index", "--assume-unchanged",
                            "hardware/hackrf-one/hackrf-one.kicad_pcb"], check=True)
            with open(cloned, "w", encoding="utf-8", newline="\n") as f:
                f.write('(kicad_pcb (net 1 "assume-unchanged edit"))\n')
            self.assertFalse(sb.is_in_corpus(cloned, corpus_path=manifest))
            subprocess.run(["git", "-C", clone_root, "update-index", "--no-assume-unchanged",
                            "hardware/hackrf-one/hackrf-one.kicad_pcb"], check=True)
            with open(cloned, "w", encoding="utf-8", newline="\n") as f:
                f.write("(kicad_pcb)\n")
            self.assertTrue(sb.is_in_corpus(cloned, corpus_path=manifest))
            # Untracked local .kicad_pro or .kicad_dru sidecars trigger the privacy warning.
            stem = os.path.splitext(cloned)[0]
            for ext, body in ((".kicad_pro", '{"text_variables":{"NOTE":"local"}}\n'),
                              (".kicad_dru", "(version 1)\n")):
                sidecar = stem + ext
                with open(sidecar, "w", encoding="utf-8", newline="\n") as f:
                    f.write(body)
                self.assertFalse(sb.is_in_corpus(cloned, corpus_path=manifest), msg=ext)
                os.remove(sidecar)
            self.assertTrue(sb.is_in_corpus(cloned, corpus_path=manifest))
            # Committed sidecars stay clean until modified locally.
            pro_path = stem + ".kicad_pro"
            dru_path = stem + ".kicad_dru"
            with open(pro_path, "w", encoding="utf-8", newline="\n") as f:
                f.write("{}\n")
            with open(dru_path, "w", encoding="utf-8", newline="\n") as f:
                f.write("(version 1)\n")
            subprocess.run(["git", "-C", clone_root, "add", "."], check=True)
            subprocess.run(["git", "-C", clone_root, "-c", "commit.gpgsign=false",
                            "commit", "-q", "-m", "add sidecars"], check=True)
            sidecar_head = subprocess.check_output(["git", "-C", clone_root, "rev-parse", "HEAD"], text=True).strip()
            with open(manifest, "w", encoding="utf-8") as f:
                json.dump({
                    "boards": [{
                        "name": "hackrf-one",
                        "repo": "https://github.com/greatscottgadgets/hackrf",
                        "commit": sidecar_head,
                        "path": "hardware/hackrf-one/hackrf-one.kicad_pcb",
                    }]
                }, f)
            self.assertTrue(sb.is_in_corpus(cloned, corpus_path=manifest))
            with open(pro_path, "w", encoding="utf-8", newline="\n") as f:
                f.write('{"modified": true}\n')
            self.assertFalse(sb.is_in_corpus(cloned, corpus_path=manifest))
            with open(pro_path, "w", encoding="utf-8", newline="\n") as f:
                f.write("{}\n")
            with open(dru_path, "w", encoding="utf-8", newline="\n") as f:
                f.write("(version 1)\n(rule local (constraint clearance (min 0.2mm)))\n")
            self.assertFalse(sb.is_in_corpus(cloned, corpus_path=manifest))
            with open(dru_path, "w", encoding="utf-8", newline="\n") as f:
                f.write("(version 1)\n")
            # Under core.autocrlf=true, CRLF edits on files Git classifies as binary (via
            # .gitattributes binary or Git's binary heuristic) must still trigger the warning.
            with mock.patch.dict(os.environ, {}, clear=False):
                os.environ.pop("GIT_CONFIG_PARAMETERS", None)
                subprocess.run(["git", "-C", clone_root, "config", "core.autocrlf", "true"], check=True)
                gitattr = os.path.join(clone_root, ".gitattributes")
                for idx, (attr, blob) in enumerate((("*.kicad_pro binary\n", b"{\n}\n"),
                                                    ("", b"\x01\x02\x03\x04\n"))):
                    with open(gitattr, "w", encoding="utf-8", newline="\n") as f:
                        f.write(attr)
                    with open(pro_path, "wb") as f:
                        f.write(blob)
                    subprocess.run(["git", "-C", clone_root, "add", ".gitattributes",
                                    "hardware/hackrf-one/hackrf-one.kicad_pro"], check=True)
                    subprocess.run(["git", "-C", clone_root, "-c", "commit.gpgsign=false",
                                    "commit", "-q", "-m", "binary pro %d" % idx], check=True)
                    bin_head = subprocess.check_output(["git", "-C", clone_root, "rev-parse", "HEAD"], text=True).strip()
                    with open(manifest, "w", encoding="utf-8") as f:
                        json.dump({
                            "boards": [{
                                "name": "hackrf-one",
                                "repo": "https://github.com/greatscottgadgets/hackrf",
                                "commit": bin_head,
                                "path": "hardware/hackrf-one/hackrf-one.kicad_pcb",
                            }]
                        }, f)
                    self.assertTrue(sb.is_in_corpus(cloned, corpus_path=manifest), msg=idx)
                    with open(pro_path, "wb") as f:
                        f.write(blob.replace(b"\n", b"\r\n"))
                    self.assertFalse(sb.is_in_corpus(cloned, corpus_path=manifest), msg=idx)
                    with open(pro_path, "wb") as f:
                        f.write(blob)
                    self.assertTrue(sb.is_in_corpus(cloned, corpus_path=manifest), msg=idx)
                    sidecar_head = bin_head
                # Under core.autocrlf=true with .gitattributes ident, local $Id: ... $ text must
                # still trigger the privacy warning even though git hash-object normalizes it back to $Id$.
                with open(gitattr, "w", encoding="utf-8", newline="\n") as f:
                    f.write("*.kicad_pro ident\n")
                with open(pro_path, "wb") as f:
                    f.write(b'{"note":"$Id$"}\n')
                subprocess.run(["git", "-C", clone_root, "add", ".gitattributes",
                                "hardware/hackrf-one/hackrf-one.kicad_pro"], check=True)
                subprocess.run(["git", "-C", clone_root, "-c", "commit.gpgsign=false",
                                "commit", "-q", "-m", "ident pro"], check=True)
                ident_head = subprocess.check_output(["git", "-C", clone_root, "rev-parse", "HEAD"], text=True).strip()
                with open(manifest, "w", encoding="utf-8") as f:
                    json.dump({
                        "boards": [{
                            "name": "hackrf-one",
                            "repo": "https://github.com/greatscottgadgets/hackrf",
                            "commit": ident_head,
                            "path": "hardware/hackrf-one/hackrf-one.kicad_pcb",
                        }]
                    }, f)
                self.assertTrue(sb.is_in_corpus(cloned, corpus_path=manifest))
                with open(pro_path, "wb") as f:
                    f.write(b'{"note":"$Id: LOCAL NOTE $"}\r\n')
                self.assertFalse(sb._matches_git_blob(
                    clone_root, ident_head, "hardware/hackrf-one/hackrf-one.kicad_pro", pro_path))
                self.assertFalse(sb.is_in_corpus(cloned, corpus_path=manifest))
                with open(pro_path, "wb") as f:
                    f.write(b'{"note":"$Id$"}\n')
                # Git replacement objects (refs/replace/*) must not spoof a pinned commit or blob.
                with open(pro_path, "wb") as f:
                    f.write(b'{"note":"replacement"}\n')
                subprocess.run(["git", "-C", clone_root, "add",
                                "hardware/hackrf-one/hackrf-one.kicad_pro"], check=True)
                subprocess.run(["git", "-C", clone_root, "-c", "commit.gpgsign=false",
                                "commit", "-q", "-m", "replacement target"], check=True)
                repl_head = subprocess.check_output(["git", "-C", clone_root, "rev-parse", "HEAD"], text=True).strip()
                subprocess.run(["git", "-C", clone_root, "checkout", "-q", ident_head], check=True)
                subprocess.run(["git", "-C", clone_root, "replace", ident_head, repl_head], check=True)
                with open(pro_path, "wb") as f:
                    f.write(b'{"note":"replacement"}\n')
                self.assertFalse(sb._matches_git_blob(
                    clone_root, ident_head, "hardware/hackrf-one/hackrf-one.kicad_pro", pro_path))
                self.assertFalse(sb.is_in_corpus(cloned, corpus_path=manifest))
                subprocess.run(["git", "-C", clone_root, "replace", "-d", ident_head], check=True)
                with open(pro_path, "wb") as f:
                    f.write(b'{"note":"$Id$"}\n')
                sidecar_head = ident_head
                subprocess.run(["git", "-C", clone_root, "config", "core.autocrlf", "false"], check=True)
            real_head = sidecar_head
            # Untracked board inside the matching checkout still warns.
            untracked = os.path.join(clone_root, "hardware", "hackrf-one", "untracked.kicad_pcb")
            with open(untracked, "w", encoding="utf-8") as f:
                f.write("(kicad_pcb)\n")
            with open(manifest, "w", encoding="utf-8") as f:
                json.dump({
                    "boards": [{
                        "name": "hackrf-one",
                        "repo": "https://github.com/greatscottgadgets/hackrf",
                        "commit": real_head,
                        "path": "hardware/hackrf-one/untracked.kicad_pcb",
                    }]
                }, f)
            self.assertFalse(sb.is_in_corpus(untracked, corpus_path=manifest))
            # Missing, empty, or malformed commit in manifest still warns.
            for bad_commit in (None, "", "wrong", "z" * 40):
                with open(manifest, "w", encoding="utf-8") as f:
                    json.dump({
                        "boards": [{
                            "name": "hackrf-one",
                            "repo": "https://github.com/greatscottgadgets/hackrf",
                            "commit": bad_commit,
                            "path": "hardware/hackrf-one/hackrf-one.kicad_pcb",
                        }]
                    }, f)
                self.assertFalse(sb.is_in_corpus(cloned, corpus_path=manifest), msg=repr(bad_commit))
            # Restore matching commit manifest and verify wrong remote URL still warns.
            with open(manifest, "w", encoding="utf-8") as f:
                json.dump({
                    "boards": [{
                        "name": "hackrf-one",
                        "repo": "https://github.com/greatscottgadgets/hackrf",
                        "commit": real_head,
                        "path": "hardware/hackrf-one/hackrf-one.kicad_pcb",
                        "license": "GPL-2.0",
                        "format": 20211014,
                    }]
                }, f)
            subprocess.run(["git", "-C", clone_root, "remote", "set-url", "origin",
                            "https://github.com/other/private-board.git"], check=True)
            self.assertFalse(sb.is_in_corpus(cloned, corpus_path=manifest))
            # Restore original manifest for remaining checks.
            with open(manifest, "w", encoding="utf-8") as f:
                json.dump({
                    "boards": [{
                        "name": "hackrf-one",
                        "repo": "https://github.com/greatscottgadgets/hackrf",
                        "commit": commit,
                        "path": "hardware/hackrf-one/hackrf-one.kicad_pcb",
                        "license": "GPL-2.0",
                        "format": 20211014,
                    }]
                }, f)

            # Unrelated directory matching a short two-component suffix in tools/corpus.json warns.
            bms_fake = os.path.join(d, "unrelated", "kicad", "bms-c1.kicad_pcb")
            os.makedirs(os.path.dirname(bms_fake))
            with open(bms_fake, "w", encoding="utf-8") as f:
                f.write("(kicad_pcb)\n")
            self.assertFalse(sb.is_in_corpus(bms_fake))

            # Private board with only the same basename or wrong commit still warns.
            priv_base = os.path.join(d, "private", "hackrf-one.kicad_pcb")
            os.makedirs(os.path.dirname(priv_base))
            with open(priv_base, "w", encoding="utf-8") as f:
                f.write("(kicad_pcb)\n")
            self.assertFalse(sb.is_in_corpus(priv_base, corpus_path=manifest))

            priv_sha = os.path.join(d, "corpus-cache", "hackrf-one", "0" * 40, "hackrf-one.kicad_pcb")
            os.makedirs(os.path.dirname(priv_sha))
            with open(priv_sha, "w", encoding="utf-8") as f:
                f.write("(kicad_pcb)\n")
            self.assertFalse(sb.is_in_corpus(priv_sha, corpus_path=manifest))


class ShrinkBoardTests(unittest.TestCase):
    def test_ddmin_empty(self):
        self.assertEqual(sb.ddmin([], lambda c: True), [])

    def test_shrinks_items_footprints_rules_and_nets_to_three_or_fewer(self):
        with tempfile.TemporaryDirectory() as d:
            # 24 clutter tracks + 1 multi-pad footprint (10 pads + silk + model) + 1 empty footprint
            # + 2 target tracks + 1 target pad inside footprint + 8 rules.
            items = [seg(i, 10 + i, 5, 10 + i, 8, net=1) for i in range(1, 25)]
            pads = [
                '(pad "%d" smd rect (at %g 0) (size 1 1) (layers "F.Cu") (net 1 "N1") '
                '(uuid "40000000-0000-4000-8000-%012d"))' % (k, k * 2.0, k)
                for k in range(1, 11)
            ]
            extra = [
                '(fp_line (start -1 -1) (end 1 -1) (layer "F.SilkS"))',
                '(model "pkg.step" (offset (xyz 0 0 0)))',
            ]
            items.append(footprint(1, 20, 20, pads, extra=extra))
            items.append('(footprint "L:EMPTY" (layer "F.Cu") (at 40 40))')
            items.append(seg(99, 20, 20, 25, 20, net=2))
            board_path = os.path.join(d, "big.kicad_pcb")
            with open(board_path, "w", encoding="utf-8") as f:
                f.write(make_board_text(items))
            with open(os.path.join(d, "big.kicad_pro"), "w", encoding="utf-8") as f:
                f.write("{}\n")
            dru_lines = ["(version 1)"] + [
                '(rule r%d (constraint clearance (min 0.%dmm)))' % (k, k) for k in range(1, 9)
            ]
            with open(os.path.join(d, "big.kicad_dru"), "w", encoding="utf-8") as f:
                f.write("\n".join(dru_lines) + "\n")

            # Deliberate difference requires: pad 7 in footprint U1, track 99, and rule r5.
            def predicate(pcb_path):
                with open(pcb_path, encoding="utf-8") as f:
                    text = f.read()
                dru_p = os.path.splitext(pcb_path)[0] + ".kicad_dru"
                with open(dru_p, encoding="utf-8") as f:
                    dtext = f.read()
                return (
                    "40000000-0000-4000-8000-000000000007" in text
                    and "10000000-0000-4000-8000-000000000099" in text
                    and "(rule r5 " in dtext
                )

            out_dir = os.path.join(d, "out")
            err = io.StringIO()
            summary = sb.shrink_board(board_path, out_dir, predicate, corpus_path=os.path.join(d, "none.json"), err=err)
            self.assertTrue(summary["private_warning"])
            self.assertIn("WARNING:", err.getvalue())
            self.assertFalse(summary["budget_hit"])
            self.assertLessEqual(summary["shrunk"]["items"] + summary["shrunk"]["edge_cuts"], 3)
            self.assertEqual(summary["shrunk"]["items"], 2)
            self.assertEqual(summary["shrunk"]["edge_cuts"], 0)
            self.assertEqual(summary["shrunk"]["footprint_children"], 1)
            self.assertEqual(summary["shrunk"]["rules"], 1)
            # Net 3 ("UNUSED") pruned; nets 0, 1, 2 remain.
            self.assertEqual(summary["shrunk"]["nets"], 3)
            self.assertTrue(predicate(summary["output_board"]))
            self.assertTrue(os.path.isfile(os.path.join(out_dir, "big.kicad_pro")))
            self.assertTrue(os.path.isfile(os.path.join(out_dir, "shrink.json")))

    def test_keeps_edge_cuts_when_needed_and_honors_budget(self):
        with tempfile.TemporaryDirectory() as d:
            items = [seg(i, i, 5, i, 8, net=1) for i in range(1, 15)]
            board_path = os.path.join(d, "edge.kicad_pcb")
            with open(board_path, "w", encoding="utf-8") as f:
                f.write(make_board_text(items))

            def need_edge(pcb_path):
                with open(pcb_path, encoding="utf-8") as f:
                    t = f.read()
                return "00000000-0000-4000-8000-000000000001" in t and "000000000003" in t and "L:EMPTY" in t

            items.append('(footprint "L:EMPTY" (layer "F.Cu") (at 40 40))')
            with open(board_path, "w", encoding="utf-8") as f:
                f.write(make_board_text(items))

            out1 = os.path.join(d, "out1")
            s1 = sb.shrink_board(board_path, out1, need_edge, err=io.StringIO())
            self.assertEqual(s1["shrunk"]["edge_cuts"], 1)
            self.assertEqual(s1["shrunk"]["items"], 2)

            out2 = os.path.join(d, "out2")
            s2 = sb.shrink_board(board_path, out2, need_edge, max_checks=3, err=io.StringIO())
            self.assertTrue(s2["budget_hit"])
            self.assertEqual(s2["checks"], 3)

    def test_missing_or_non_reproducing_errors(self):
        with tempfile.TemporaryDirectory() as d:
            with self.assertRaises(FileNotFoundError):
                sb.shrink_board(os.path.join(d, "nope.kicad_pcb"), os.path.join(d, "o"), lambda p: True)
            board = os.path.join(d, "ok.kicad_pcb")
            with open(board, "w", encoding="utf-8") as f:
                f.write(make_board_text([seg(1, 0, 0, 5, 0)]))
            with self.assertRaises(RuntimeError):
                sb.shrink_board(board, os.path.join(d, "o"), lambda p: False, err=io.StringIO())
            with self.assertRaises(ValueError):
                sb.shrink_board(board, d, lambda p: True, err=io.StringIO())

    def test_refuses_stale_conflicting_sidecars_in_reused_out_dir(self):
        with tempfile.TemporaryDirectory() as d:
            board = os.path.join(d, "no_project_defaults.kicad_pcb")
            with open(board, "w", encoding="utf-8") as f:
                f.write(make_board_text([seg(1, 0, 0, 5, 0)]))
            out_dir = os.path.join(d, "reused")
            os.makedirs(out_dir)
            for ext in (".kicad_pro", ".kicad_dru"):
                stale = os.path.join(out_dir, "no_project_defaults" + ext)
                with open(stale, "w", encoding="utf-8") as f:
                    f.write("{}\n")
                err = io.StringIO()
                rc = sb.main(
                    ["--mode", "crash", "--exit-code", "2", "--hyperdrc", "/fake/hd",
                     "--out", out_dir, "--corpus", os.path.join(d, "none.json"), board],
                    runner=lambda cmd, **kw: subprocess.CompletedProcess(cmd, 2, "", ""),
                    out=io.StringIO(), err=err,
                )
                self.assertEqual(rc, 1)
                self.assertIn("conflicting sidecar", err.getvalue())
                # Stale file was not deleted and no shrunk board was written over it.
                self.assertTrue(os.path.isfile(stale))
                os.remove(stale)


class CliAndModesTests(unittest.TestCase):
    def test_cli_crash_mode_and_errors(self):
        with tempfile.TemporaryDirectory() as d:
            items = [seg(i, i * 2, 0, i * 2, 5, net=1) for i in range(1, 13)]
            board = os.path.join(d, "crash.kicad_pcb")
            with open(board, "w", encoding="utf-8") as f:
                f.write(make_board_text(items))
            out_dir = os.path.join(d, "out")

            def fake_runner(cmd, **kwargs):
                pcb = cmd[cmd.index("--input") + 1]
                with open(pcb, encoding="utf-8") as f:
                    text = f.read()
                if "000000000005" in text:
                    return subprocess.CompletedProcess(cmd, -11, "", "boom: segfault")
                return subprocess.CompletedProcess(cmd, 0, "", "")

            out, err = io.StringIO(), io.StringIO()
            rc = sb.main(
                ["--mode", "crash", "--hyperdrc", "/fake/hd", "--out", out_dir,
                 "--exit-code", "-11", "--stderr-match", "boom", "--creepage-kicad",
                 "--corpus", os.path.join(d, "no-corpus.json"), board],
                runner=fake_runner, out=out, err=err,
            )
            self.assertEqual(rc, 0)
            self.assertIn("WARNING:", err.getvalue())
            self.assertIn("items 12 -> 1", out.getvalue())
            with open(os.path.join(out_dir, "shrink.json"), encoding="utf-8") as f:
                summary = json.load(f)
            self.assertEqual(summary["mode"], "crash")
            self.assertEqual(summary["exit_code"], -11)
            self.assertEqual(summary["stderr_match"], "boom")

            # Default crash check (returncode not in 0, 2, 3) when no --exit-code is given.
            res = sb.check_crash(board, "/fake/hd", runner=fake_runner)
            self.assertTrue(res["reproduces"])

            # Non-reproducing crash returns 1.
            err2 = io.StringIO()
            rc2 = sb.main(
                ["--mode", "crash", "--hyperdrc", "/fake/hd", "--out", os.path.join(d, "o2"),
                 "--stderr-match", "different", board],
                runner=fake_runner, out=io.StringIO(), err=err2,
            )
            self.assertEqual(rc2, 1)
            self.assertIn("does not reproduce", err2.getvalue())

            # Negative --max-checks and missing board file.
            self.assertEqual(
                sb.main(["--hyperdrc", "/fake/hd", "--out", out_dir, "--max-checks", "-1", board],
                        out=io.StringIO(), err=io.StringIO()),
                2,
            )
            self.assertEqual(
                sb.main(["--hyperdrc", "/fake/hd", "--out", out_dir, os.path.join(d, "missing.kicad_pcb")],
                        out=io.StringIO(), err=io.StringIO()),
                1,
            )
            # --out resolving to the input board's own directory is rejected before overwriting.
            err_same = io.StringIO()
            self.assertEqual(
                sb.main(["--mode", "crash", "--hyperdrc", "/fake/hd", "--out", d, board],
                        runner=fake_runner, out=io.StringIO(), err=err_same),
                1,
            )
            self.assertIn("input board's directory", err_same.getvalue())

    def test_cli_parity_mode_with_fake_checkers(self):
        with tempfile.TemporaryDirectory() as d:
            items = [seg(i, i * 2, 0, i * 2, 5, net=1) for i in range(1, 13)]
            board = os.path.join(d, "par.kicad_pcb")
            with open(board, "w", encoding="utf-8") as f:
                f.write(make_board_text(items))
            with open(os.path.join(d, "par.kicad_pro"), "w", encoding="utf-8") as f:
                f.write("{}\n")
            out_dir = os.path.join(d, "out")

            target_a = "10000000-0000-4000-8000-000000000004"
            target_b = "10000000-0000-4000-8000-000000000009"

            def fake_runner(cmd, **kwargs):
                if "kicad-cli" in cmd[0]:
                    rep = cmd[cmd.index("--output") + 1]
                    pcb = cmd[-1]
                    with open(pcb, encoding="utf-8") as f:
                        text = f.read()
                    viols = []
                    if target_a in text and target_b in text:
                        viols.append({
                            "type": "clearance",
                            "severity": "error",
                            "description": "Clearance violation",
                            "items": [{"uuid": target_a}, {"uuid": target_b}],
                        })
                    with open(rep, "w", encoding="utf-8") as f:
                        json.dump(kicad_report(pcb, violations=viols), f)
                    return subprocess.CompletedProcess(cmd, 0, "", "")
                # Fake hyperdrc misses the clearance finding.
                rep = cmd[cmd.index("--report") + 1]
                with open(rep, "w", encoding="utf-8") as f:
                    json.dump({"complete": True, "stats": {}, "violations": []}, f)
                return subprocess.CompletedProcess(cmd, 0, "", "")

            out, err = io.StringIO(), io.StringIO()
            with mock.patch.object(bench, "find_kicad_cli", return_value="/fake/kicad-cli"):
                rc = sb.main(
                    ["--mode", "parity", "--hyperdrc", "/fake/hd", "--out", out_dir,
                     "--corpus", os.path.join(d, "no.json"), board],
                    runner=fake_runner, out=out, err=err,
                )
            self.assertEqual(rc, 0)
            self.assertIn("items 12 -> 2", out.getvalue())
            with open(os.path.join(out_dir, "shrink.json"), encoding="utf-8") as f:
                summary = json.load(f)
            self.assertEqual(summary["target_signature"], [["missed", "clearance"]])
            self.assertEqual(summary["shrunk"]["items"], 2)

            # With explicit --finding-type matching the mismatch.
            with mock.patch.object(bench, "find_kicad_cli", return_value="/fake/kicad-cli"):
                rc_ft = sb.main(
                    ["--mode", "parity", "--hyperdrc", "/fake/hd", "--out", os.path.join(d, "o_ft"),
                     "--finding-type", "clearance", "--corpus", os.path.join(d, "no.json"), board],
                    runner=fake_runner, out=io.StringIO(), err=io.StringIO(),
                )
            self.assertEqual(rc_ft, 0)

            # Filter for a finding type that does not differ -> fails cleanly with exit 1.
            err_nomatch = io.StringIO()
            with mock.patch.object(bench, "find_kicad_cli", return_value="/fake/kicad-cli"):
                rc_nm = sb.main(
                    ["--mode", "parity", "--hyperdrc", "/fake/hd", "--out", os.path.join(d, "o_nm"),
                     "--finding-type", "track_width", board],
                    runner=fake_runner, out=io.StringIO(), err=err_nomatch,
                )
            self.assertEqual(rc_nm, 1)
            self.assertIn("no matching parity difference", err_nomatch.getvalue())

            # Missing kicad-cli returns non-zero cleanly without TypeError.
            err_nocli = io.StringIO()
            with mock.patch.object(bench, "find_kicad_cli", return_value=None):
                rc_nc = sb.main(
                    ["--mode", "parity", "--hyperdrc", "/fake/hd", "--out", os.path.join(d, "o_nc"), board],
                    runner=fake_runner, out=io.StringIO(), err=err_nocli,
                )
            self.assertEqual(rc_nc, 2)
            self.assertIn("kicad-cli not found", err_nocli.getvalue())

    def test_parity_mode_ignores_incomplete_and_error_signatures(self):
        with tempfile.TemporaryDirectory() as d:
            curve = '(gr_curve (pts (xy 1 1) (xy 2 2) (xy 3 2) (xy 4 1)) (layer "F.Cu") (uuid "50000000-0000-4000-8000-000000000001"))'
            items = [curve] + [seg(i, i * 2, 0, i * 2, 5, net=1) for i in range(1, 9)]
            board = os.path.join(d, "inc.kicad_pcb")
            with open(board, "w", encoding="utf-8") as f:
                f.write(make_board_text(items))
            target_a = "10000000-0000-4000-8000-000000000003"
            target_b = "10000000-0000-4000-8000-000000000007"

            def fake_runner(cmd, **kwargs):
                if "kicad-cli" in cmd[0]:
                    rep = cmd[cmd.index("--output") + 1]
                    pcb = cmd[-1]
                    with open(pcb, encoding="utf-8") as f:
                        text = f.read()
                    viols = []
                    if target_a in text and target_b in text:
                        viols.append({
                            "type": "clearance",
                            "severity": "error",
                            "description": "Clearance violation",
                            "items": [{"uuid": target_a}, {"uuid": target_b}],
                        })
                    with open(rep, "w", encoding="utf-8") as f:
                        json.dump(kicad_report(pcb, violations=viols), f)
                    return subprocess.CompletedProcess(cmd, 0, "", "")
                rep = cmd[cmd.index("--report") + 1]
                pcb = cmd[cmd.index("--input") + 1]
                with open(pcb, encoding="utf-8") as f:
                    text = f.read()
                # Unread gr_curve makes hyperdrc report incomplete=True (exit 3); also simulate
                # a candidate error when target_b is kept without target_a.
                if target_b in text and target_a not in text:
                    return subprocess.CompletedProcess(cmd, 1, "", "simulated error")
                has_curve = "gr_curve" in text
                with open(rep, "w", encoding="utf-8") as f:
                    json.dump({"complete": not has_curve, "stats": {}, "violations": []}, f)
                return subprocess.CompletedProcess(cmd, 3 if has_curve else 0, "", "")

            out_dir = os.path.join(d, "out")
            with mock.patch.object(bench, "find_kicad_cli", return_value="/fake/kicad-cli"):
                rc = sb.main(
                    ["--mode", "parity", "--hyperdrc", "/fake/hd", "--out", out_dir,
                     "--corpus", os.path.join(d, "no.json"), board],
                    runner=fake_runner, out=io.StringIO(), err=io.StringIO(),
                )
            self.assertEqual(rc, 0)
            with open(os.path.join(out_dir, "shrink.json"), encoding="utf-8") as f:
                summary = json.load(f)
            # Only the real mismatch is kept; gr_curve (["incomplete", "hyperdrc"]) is dropped.
            self.assertEqual(summary["target_signature"], [["missed", "clearance"]])
            self.assertEqual(summary["shrunk"]["items"], 2)
            with open(summary["output_board"], encoding="utf-8") as f:
                shrunk_text = f.read()
            self.assertNotIn("gr_curve", shrunk_text)
            self.assertIn(target_a, shrunk_text)
            self.assertIn(target_b, shrunk_text)

            # Original board that fails with status="error" raises a clear error.
            def err_runner(cmd, **kwargs):
                return subprocess.CompletedProcess(cmd, 1, "", "tool crashed")

            err_out = io.StringIO()
            with mock.patch.object(bench, "find_kicad_cli", return_value="/fake/kicad-cli"):
                rc_err = sb.main(
                    ["--mode", "parity", "--hyperdrc", "/fake/hd", "--out", os.path.join(d, "o_err"), board],
                    runner=err_runner, out=io.StringIO(), err=err_out,
                )
            self.assertEqual(rc_err, 1)
            self.assertIn("checker failed on original board", err_out.getvalue())

    @unittest.skipUnless(HD_BIN and os.path.isfile(HD_BIN), "needs HD_BIN")
    def test_real_hyperdrc_shrink_to_two_items(self):
        with tempfile.TemporaryDirectory() as d:
            # 20 clean tracks + 1 multi-pad footprint + 2 tracks with a real clearance violation (exit 2).
            items = [seg(i, 5 + i * 2, 10, 5 + i * 2, 15, net=1) for i in range(1, 21)]
            pads = [
                '(pad "%d" smd rect (at %g 0) (size 0.5 0.5) (layers "F.Cu") (net 1 "N1") '
                '(uuid "40000000-0000-4000-8000-%012d"))' % (k, k * 2.0, k)
                for k in range(1, 9)
            ]
            items.append(footprint(1, 10, 40, pads))
            # Two tracks 0.3 mm apart center-to-center (width 0.2 -> 0.1 mm gap < 0.2 mm default clearance).
            items.append(seg(90, 5, 50, 15, 50, net=1, width=0.2))
            items.append(seg(91, 5, 50.3, 15, 50.3, net=2, width=0.2))
            board = os.path.join(d, "real.kicad_pcb")
            with open(board, "w", encoding="utf-8") as f:
                f.write(make_board_text(items))
            # Disable dangling/unconnected checks so the 2-track clearance violation is the sole exit-2 trigger
            # even on builds with Group C (track_dangling) enabled.
            with open(os.path.join(d, "real.kicad_pro"), "w", encoding="utf-8") as f:
                json.dump({
                    "board": {
                        "design_settings": {
                            "rule_severities": {
                                "invalid_outline": "ignore",
                                "track_dangling": "ignore",
                                "via_dangling": "ignore",
                                "unconnected_items": "ignore",
                            }
                        }
                    }
                }, f)
            out_dir = os.path.join(d, "out")
            out, err = io.StringIO(), io.StringIO()
            rc = sb.main(
                ["--mode", "crash", "--exit-code", "2", "--hyperdrc", HD_BIN,
                 "--out", out_dir, "--corpus", os.path.join(d, "missing.json"), board],
                out=out, err=err,
            )
            self.assertEqual(rc, 0, err.getvalue())
            self.assertIn("WARNING:", err.getvalue())
            with open(os.path.join(out_dir, "shrink.json"), encoding="utf-8") as f:
                summary = json.load(f)
            self.assertLessEqual(summary["shrunk"]["items"] + summary["shrunk"]["edge_cuts"], 3)
            self.assertEqual(summary["shrunk"]["items"], 2)
            self.assertEqual(summary["shrunk"]["edge_cuts"], 0)
            self.assertEqual(summary["shrunk"]["footprint_children"], 0)


if __name__ == "__main__":
    unittest.main()
