#!/usr/bin/env python3
# SPDX-License-Identifier: AGPL-3.0-or-later
# Copyright (C) 2026 Lee Farrand
"""Shrink a real KiCad board while preserving a HyperDRC parity difference or crash.

Usage:
  python3 tools/shrink_board.py --hyperdrc build/hyperdrc --out shrunk BOARD.kicad_pcb
  python3 tools/shrink_board.py --mode crash --hyperdrc build/hyperdrc --out shrunk BOARD.kicad_pcb

The shrinker removes top-level items, Edge.Cuts pieces, children inside remaining footprints,
custom rules in the sidecar .kicad_dru file, and unreferenced net declarations while the
difference or crash stays.

Privacy: a shrunk copy of a private board is still private. The tool prints a warning to
stderr for every board that is not listed in tools/corpus.json.
"""
import argparse
import json
import math
import os
import re
import shutil
import subprocess
import sys
import tempfile

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import bench  # noqa: E402
import parity_fuzz  # noqa: E402

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
DEFAULT_CORPUS = os.path.join(ROOT, "tools", "corpus.json")

# Structural top-level forms in a .kicad_pcb file that must stay intact.
BOARD_STRUCTURAL = frozenset({
    "version", "generator", "generator_version", "general", "paper",
    "title_block", "layers", "setup", "property", "embedded_fonts",
    "embedded_files", "net_class",
})

# Footprint children that define placement or attributes rather than removable items.
FOOTPRINT_STRUCTURAL = frozenset({
    "layer", "uuid", "tstamp", "at", "locked", "placed", "attr", "path",
    "sheetname", "sheetfile", "net_tie_pad_groups", "clearance",
    "solder_mask_margin", "solder_paste_margin", "solder_paste_ratio",
    "zone_connect", "thermal_width", "thermal_gap", "tedit", "descr",
    "tags", "embedded_fonts", "private_layers",
})

EDGE_CUTS_RE = re.compile(r'\(\s*layer\s+(?:"Edge\.Cuts"|Edge\.Cuts)\s*\)')
NET_DECL_RE = re.compile(r'^\(\s*net\s+(\d+)\s+"((?:\\.|[^"\\])*)"\s*\)$', re.S)
NET_REF_RE = re.compile(r'\(\s*net\s+(\d+)(?:\s+"(?:\\.|[^"\\])*")?\s*\)')
NET_NAME_REF_RE = re.compile(r'\(\s*(?:net|net_name)\s+"((?:\\.|[^"\\])*)"\s*\)')

PRIVACY_WARNING = (
    "WARNING: '%s' is not listed in tools/corpus.json.\n"
    "A shrunk copy of a private board is still private. Do not commit or share it.\n"
)


# ---------------------------------------------------------------------------------------------
# Lossless S-expression span parser


def _skip_ws(text, pos, allow_comments=False):
    n = len(text)
    while pos < n:
        ch = text[pos]
        if ch in " \t\r\n":
            pos += 1
        elif allow_comments and ch == "#":
            nl = text.find("\n", pos)
            pos = n if nl == -1 else nl + 1
        else:
            break
    return pos


def _read_quoted(text, pos):
    n = len(text)
    pos += 1  # skip opening '"'
    while pos < n:
        ch = text[pos]
        if ch == "\\":
            if pos + 1 >= n:
                raise ValueError("unterminated escape in quoted string")
            pos += 2
        elif ch == '"':
            return pos + 1
        else:
            pos += 1
    raise ValueError("unterminated quoted string")


def _read_atom(text, pos):
    n = len(text)
    if text[pos] == '"':
        return _read_quoted(text, pos)
    while pos < n and text[pos] not in ' \t\r\n()"':
        pos += 1
    return pos


def _read_list_end(text, pos, allow_comments=False):
    """Return the index just past the matching ')' for '(' at `pos`."""
    n = len(text)
    depth = 0
    while pos < n:
        pos = _skip_ws(text, pos, allow_comments)
        if pos >= n:
            break
        ch = text[pos]
        if ch == "(":
            depth += 1
            pos += 1
        elif ch == ")":
            depth -= 1
            pos += 1
            if depth == 0:
                return pos
        elif ch == '"':
            pos = _read_quoted(text, pos)
        else:
            pos = _read_atom(text, pos)
    raise ValueError("unterminated S-expression list")


def _list_head(raw, allow_comments=False):
    """Head token of a parenthesized list, or '' if empty."""
    pos = _skip_ws(raw, 1, allow_comments)
    if pos >= len(raw) or raw[pos] in "()":
        return ""
    end = _read_atom(raw, pos)
    token = raw[pos:end]
    if token.startswith('"') and token.endswith('"') and len(token) >= 2:
        return token[1:-1]
    return token


def parse_top_forms(text, allow_comments=False):
    """Parse top-level S-expression lists in `text`. Returns list of (head, raw_text)."""
    forms = []
    n = len(text)
    pos = _skip_ws(text, 0, allow_comments)
    while pos < n:
        if text[pos] != "(":
            raise ValueError("expected '(' at offset %d" % pos)
        end = _read_list_end(text, pos, allow_comments)
        raw = text[pos:end]
        forms.append((_list_head(raw, allow_comments), raw))
        pos = _skip_ws(text, end, allow_comments)
    return forms


def split_list(raw, allow_comments=False):
    """Split a single parenthesized list `(head atom... (child1) (child2) ...)` into
    (header_prefix, children) where each child is (head, child_raw). Header atoms before
    child lists stay in `header_prefix`."""
    pos = _skip_ws(raw, 0, allow_comments)
    if pos >= len(raw) or raw[pos] != "(":
        raise ValueError("expected '(' at start of list")
    end_all = _read_list_end(raw, pos, allow_comments)
    pos = _skip_ws(raw, pos + 1, allow_comments)
    if pos >= end_all - 1 or raw[pos] == "(":
        raise ValueError("list has no head token")
    header_parts = []
    children = []
    while pos < end_all - 1:
        ch = raw[pos]
        if ch == "(":
            cend = _read_list_end(raw, pos, allow_comments)
            craw = raw[pos:cend]
            children.append((_list_head(craw, allow_comments), craw))
            pos = _skip_ws(raw, cend, allow_comments)
        else:
            aend = _read_atom(raw, pos)
            header_parts.append(raw[pos:aend])
            pos = _skip_ws(raw, aend, allow_comments)
    return " ".join(header_parts), children


def join_list(header, children, indent="\t"):
    """Reassemble a parenthesized list from `header` and `(head, raw)` children."""
    if not children:
        return "(%s)\n" % header
    lines = ["(%s" % header]
    for _, raw in children:
        lines.append("%s%s" % (indent, raw))
    lines.append(")")
    return "\n".join(lines) + "\n"


def split_board(board_text):
    """Split a .kicad_pcb file into (header, structural, nets, edge_cuts, items).
    Each entry in structural/nets/edge_cuts/items is (head, raw)."""
    forms = parse_top_forms(board_text, allow_comments=False)
    if len(forms) != 1 or forms[0][0] != "kicad_pcb":
        raise ValueError("expected a single top-level (kicad_pcb ...) list")
    header, children = split_list(forms[0][1], allow_comments=False)
    structural, nets, edge_cuts, items = [], [], [], []
    for head, raw in children:
        if head in BOARD_STRUCTURAL:
            structural.append((head, raw))
        elif head == "net":
            nets.append((head, raw))
        elif head.startswith("gr_") and EDGE_CUTS_RE.search(raw):
            edge_cuts.append((head, raw))
        else:
            items.append((head, raw))
    return header, structural, nets, edge_cuts, items


def build_board(header, structural, nets, edge_cuts, items):
    """Assemble a .kicad_pcb file from its parts."""
    return join_list(header, structural + nets + edge_cuts + items, indent="\t")


def split_footprint(fp_raw):
    """Split a `(footprint ...)` or `(module ...)` form into (header, fixed_children, removable_children)."""
    header, children = split_list(fp_raw, allow_comments=False)
    fixed, removable = [], []
    for head, raw in children:
        if head in FOOTPRINT_STRUCTURAL:
            fixed.append((head, raw))
        else:
            removable.append((head, raw))
    return header, fixed, removable


def build_footprint(header, fixed, removable):
    """Assemble a footprint form without trailing newline."""
    return join_list(header, fixed + removable, indent="\t\t").rstrip("\n")


def split_dru(dru_text):
    """Split a .kicad_dru file into (fixed_forms, rule_forms)."""
    forms = parse_top_forms(dru_text, allow_comments=True)
    fixed, rules = [], []
    for head, raw in forms:
        if head == "version":
            fixed.append((head, raw))
        else:
            rules.append((head, raw))
    return fixed, rules


def build_dru(fixed, rules):
    """Assemble a .kicad_dru file from its forms."""
    parts = [raw for _, raw in fixed] + [raw for _, raw in rules]
    return ("\n".join(parts) + "\n") if parts else ""


def unreferenced_net_indices(nets, remaining_items):
    """Indices into `nets` whose net ID/name is not referenced by `remaining_items`
    (never includes net 0)."""
    used_ids = {"0"}
    used_names = {""}
    for _, raw in remaining_items:
        used_ids.update(NET_REF_RE.findall(raw))
        used_names.update(NET_NAME_REF_RE.findall(raw))
    unused = []
    for i, (_, raw) in enumerate(nets):
        m = NET_DECL_RE.match(raw.strip())
        if not m:
            continue
        nid, nname = m.group(1), m.group(2)
        if nid == "0":
            continue
        if nid not in used_ids and nname not in used_names:
            unused.append(i)
    return unused


# ---------------------------------------------------------------------------------------------
# Privacy check against tools/corpus.json


_HEX40_RE = re.compile(r"^[0-9a-fA-F]{40}$")
_GITHUB_REPO_RE = re.compile(
    r"^(?:https?://github\.com/|ssh://git@github\.com/|git@github\.com:)([^/]+/[^/]+?)(?:\.git)?/?$"
)


def _norm_parts(path):
    norm = os.path.normcase(os.path.normpath(path)).replace("\\", "/")
    return [p for p in norm.split("/") if p and p != "."]


def _ends_with_parts(parts, tail):
    return bool(tail) and len(parts) >= len(tail) and parts[-len(tail):] == tail


def _repo_slug(url):
    if not isinstance(url, str):
        return None
    m = _GITHUB_REPO_RE.match(url.strip())
    return m.group(1).lower() if m else None


def _strip_tail_dir(path, count):
    cur = path
    for _ in range(count):
        parent = os.path.dirname(cur)
        if parent == cur:
            return None
        cur = parent
    return cur


def _git_cmd(repo_root, *args):
    return ["git", "--no-replace-objects", "-C", repo_root, *args]


def _matches_git_blob(repo_root, commit, git_rel, disk_path):
    """True only when `disk_path` is a regular file whose bytes match `<commit>:<git_rel>`
    (or, when `core.autocrlf=true`, hashes to `<commit>:<git_rel>` via Git's own CRLF and
    binary classification), ignoring any local Git replacement objects."""
    if os.path.islink(disk_path) or not os.path.isfile(disk_path):
        return False
    spec = "%s:%s" % (commit, git_rel)
    blob = subprocess.run(
        _git_cmd(repo_root, "cat-file", "blob", spec),
        capture_output=True, check=False,
    )
    if blob.returncode != 0:
        return False
    try:
        with open(disk_path, "rb") as f:
            raw = f.read()
    except OSError:
        return False
    if raw == blob.stdout:
        return True
    if raw.replace(b"\r\n", b"\n") != blob.stdout:
        return False
    crlf = subprocess.run(
        _git_cmd(repo_root, "config", "--get", "core.autocrlf"),
        capture_output=True, text=True, check=False,
    )
    if crlf.returncode != 0 or crlf.stdout.strip().lower() != "true":
        return False
    want = subprocess.run(
        _git_cmd(repo_root, "rev-parse", spec),
        capture_output=True, text=True, check=False,
    )
    got = subprocess.run(
        _git_cmd(repo_root, "hash-object", "--path", git_rel, "--", os.path.abspath(disk_path)),
        capture_output=True, text=True, check=False,
    )
    return want.returncode == 0 and got.returncode == 0 and want.stdout.strip() == got.stdout.strip()


def _matches_git_checkout(repo_root, repo_url, commit, relpath, board_path):
    """True only when `repo_root` is a git checkout of `repo_url` at the pinned 40-hex
    `commit`, and `board_path` plus its `.kicad_pro`/`.kicad_dru` sidecars match their
    committed blobs at `commit` (no symlinks, replacements, or local edits)."""
    want_slug = _repo_slug(repo_url)
    if (not want_slug or not repo_root or not isinstance(commit, str) or not _HEX40_RE.match(commit)
            or not os.path.exists(os.path.join(repo_root, ".git"))):
        return False
    git_rel = "/".join(p for p in os.path.normpath(relpath).replace("\\", "/").split("/") if p and p != ".")
    if not git_rel:
        return False
    try:
        top = subprocess.run(
            _git_cmd(repo_root, "rev-parse", "--show-toplevel"),
            capture_output=True, text=True, check=False,
        )
        if top.returncode != 0 or os.path.realpath(top.stdout.strip()) != os.path.realpath(repo_root):
            return False
        remotes = subprocess.run(
            _git_cmd(repo_root, "config", "--get-regexp", r"^remote\..*\.url$"),
            capture_output=True, text=True, check=False,
        )
        if remotes.returncode != 0:
            return False
        urls = [line.split(None, 1)[1] for line in remotes.stdout.splitlines() if len(line.split(None, 1)) == 2]
        if not any(_repo_slug(u) == want_slug for u in urls):
            return False
        head = subprocess.run(
            _git_cmd(repo_root, "rev-parse", "HEAD"),
            capture_output=True, text=True, check=False,
        )
        if head.returncode != 0 or head.stdout.strip().lower() != commit.lower():
            return False
        if not _matches_git_blob(repo_root, commit, git_rel, board_path):
            return False
        disk_stem, _ = os.path.splitext(board_path)
        git_stem, _ = os.path.splitext(git_rel)
        for ext in (".kicad_pro", ".kicad_dru"):
            sidecar = disk_stem + ext
            if os.path.lexists(sidecar):
                if not _matches_git_blob(repo_root, commit, git_stem + ext, sidecar):
                    return False
            else:
                tracked = subprocess.run(
                    _git_cmd(repo_root, "cat-file", "-e", "%s:%s" % (commit, git_stem + ext)),
                    capture_output=True, check=False,
                )
                if tracked.returncode == 0:
                    return False
        return True
    except OSError:
        return False


def is_in_corpus(board_path, corpus_path=DEFAULT_CORPUS):
    """True only when `corpus_path` exists, parses, and explicitly lists `board_path`
    with concrete verification (exact local path or verified git checkout whose board and
    sidecars match the pinned commit; symlinks and unverified cache paths always warn)."""
    if not corpus_path or not os.path.isfile(corpus_path) or os.path.islink(board_path):
        return False
    try:
        with open(corpus_path, encoding="utf-8") as f:
            data = json.load(f)
    except (OSError, ValueError):
        return False
    entries = data.get("boards", []) if isinstance(data, dict) else data
    if not isinstance(entries, list):
        return False
    real_board = os.path.realpath(board_path)
    norm_board = os.path.normpath(os.path.abspath(board_path))
    if (os.path.realpath(os.path.dirname(norm_board)) != os.path.realpath(os.path.dirname(real_board))
            or os.path.basename(norm_board) != os.path.basename(real_board)):
        return False
    board_parts = _norm_parts(real_board)
    corpus_dir = os.path.dirname(os.path.realpath(corpus_path))
    for entry in entries:
        candidates = []
        if isinstance(entry, str):
            candidates.append(entry)
        elif isinstance(entry, dict):
            commit = entry.get("commit")
            relpath = entry.get("path")
            repo = entry.get("repo")
            if isinstance(repo, str) and repo and isinstance(relpath, str) and relpath and not os.path.isabs(relpath):
                rel_tail = _norm_parts(relpath)
                if rel_tail and _ends_with_parts(board_parts, rel_tail):
                    repo_root = _strip_tail_dir(real_board, len(rel_tail))
                    if _matches_git_checkout(repo_root, repo, commit, relpath, norm_board):
                        return True
                continue
            for key in ("path", "board", "file"):
                val = entry.get(key)
                if isinstance(val, str) and val:
                    candidates.append(val)
        for cand in candidates:
            for base in (ROOT, corpus_dir):
                full = cand if os.path.isabs(cand) else os.path.join(base, cand)
                if os.path.realpath(full) == real_board or os.path.normpath(os.path.abspath(full)) == norm_board:
                    return True
    return False


def warn_if_private(board_path, corpus_path=DEFAULT_CORPUS, err=None):
    """Print the privacy warning to `err` (default sys.stderr) if the board is not in corpus.json.
    Returns True if the warning was printed."""
    if is_in_corpus(board_path, corpus_path):
        return False
    stream = sys.stderr if err is None else err
    stream.write(PRIVACY_WARNING % board_path)
    return True


# ---------------------------------------------------------------------------------------------
# Delta debugging (ddmin) with optional evaluation cap


class BudgetExceeded(Exception):
    """Raised internally when --max-checks is reached."""


def ddmin(seq, test):
    """Delta-debugging minimization: remove chunks (halves, quarters, down to singles) while
    `test(candidate)` stays true."""
    seq = list(seq)
    if not seq:
        return seq
    n = 2
    while seq:
        chunk = max(1, math.ceil(len(seq) / n))
        reduced = False
        for i in range(0, len(seq), chunk):
            cand = seq[:i] + seq[i + chunk:]
            if test(cand):
                seq = cand
                n = max(2, n - 1)
                reduced = True
                break
        if not reduced:
            if chunk == 1:
                break
            n = min(len(seq), n * 2)
    return seq


# ---------------------------------------------------------------------------------------------
# Candidate evaluation (parity mode and crash mode)


def check_crash(board_path, hyperdrc, exit_code=None, stderr_match=None, creepage_kicad=False,
                runner=subprocess.run):
    """Run hyperdrc on `board_path` and report whether it reproduces the crash/failure."""
    folder = os.path.dirname(board_path)
    hrep = os.path.join(folder, "hyperdrc.json")
    bench.fresh(hrep)
    cmd = [hyperdrc, "--input", board_path, "--report", hrep, "-q", "--all-track-errors", "--threads", "1"]
    if creepage_kicad:
        cmd.append("--creepage-kicad")
    p = runner(cmd, capture_output=True, text=True)
    stderr = p.stderr or ""
    if exit_code is not None:
        matched_code = p.returncode == exit_code
    else:
        matched_code = p.returncode not in (0, 2, 3)
    matched_err = True if not stderr_match else (stderr_match in stderr)
    return {
        "reproduces": bool(matched_code and matched_err),
        "exit_code": p.returncode,
        "stderr": stderr[-1000:],
    }


MISMATCH_SIDES = frozenset({"missed", "extra", "severity"})


def _filter_signature(sig, finding_types):
    pairs = {tuple(s) for s in sig if len(s) >= 2 and s[0] in MISMATCH_SIDES}
    if not finding_types:
        return pairs
    want_types = set(finding_types)
    return {s for s in pairs if s[1] in want_types}


def _check_out_dir(board_path, out_dir):
    board_dir = os.path.realpath(os.path.dirname(os.path.abspath(board_path)))
    out_real = os.path.realpath(os.path.abspath(out_dir))
    if out_real == board_dir:
        raise ValueError("output directory must not be the input board's directory: %s" % out_dir)
    stem, _ = os.path.splitext(board_path)
    name = os.path.basename(stem)
    for ext in (".kicad_pro", ".kicad_dru"):
        stale = os.path.join(out_dir, name + ext)
        if not os.path.isfile(stem + ext) and os.path.lexists(stale):
            raise ValueError(
                "output directory contains conflicting sidecar %s (remove it or use a clean --out directory)" % stale
            )


def _write_case(folder, name, board_text, pro_text, dru_text):
    os.makedirs(folder, exist_ok=True)
    pcb = os.path.join(folder, name + ".kicad_pcb")
    with open(pcb, "w", encoding="utf-8", newline="\n") as f:
        f.write(board_text)
    if pro_text is not None:
        with open(os.path.join(folder, name + ".kicad_pro"), "w", encoding="utf-8", newline="\n") as f:
            f.write(pro_text)
    if dru_text is not None:
        with open(os.path.join(folder, name + ".kicad_dru"), "w", encoding="utf-8", newline="\n") as f:
            f.write(dru_text)
    return pcb


def count_footprint_children(items):
    """Total removable children across all footprints in `items`."""
    total = 0
    for head, raw in items:
        if head in ("footprint", "module"):
            _, _, rem = split_footprint(raw)
            total += len(rem)
    return total


def shrink_board(board_path, out_dir, predicate, max_checks=0, corpus_path=DEFAULT_CORPUS, err=None):
    """Shrink `board_path` (plus sidecar .kicad_pro and .kicad_dru) using `predicate(pcb_path) -> bool`.
    Writes the minimized board and `shrink.json` to `out_dir`. Returns the summary dict."""
    if not os.path.isfile(board_path):
        raise FileNotFoundError("board file not found: %s" % board_path)
    _check_out_dir(board_path, out_dir)

    private_warning = warn_if_private(board_path, corpus_path=corpus_path, err=err)

    stem, _ = os.path.splitext(board_path)
    name = os.path.basename(stem)
    with open(board_path, encoding="utf-8") as f:
        board_text = f.read()
    pro_text = None
    if os.path.isfile(stem + ".kicad_pro"):
        with open(stem + ".kicad_pro", encoding="utf-8") as f:
            pro_text = f.read()
    dru_text = None
    if os.path.isfile(stem + ".kicad_dru"):
        with open(stem + ".kicad_dru", encoding="utf-8") as f:
            dru_text = f.read()

    header, structural, nets, edge_cuts, items = split_board(board_text)
    dru_fixed, dru_rules = split_dru(dru_text) if dru_text is not None else ([], [])

    orig_stats = {
        "items": len(items),
        "edge_cuts": len(edge_cuts),
        "footprint_children": count_footprint_children(items),
        "rules": len(dru_rules),
        "nets": len(nets),
    }

    checks = [0]
    tmp = tempfile.mkdtemp(prefix="hd-shrink-")
    try:
        def evaluate(cur_nets, cur_edges, cur_items, cur_rules):
            if max_checks > 0 and checks[0] >= max_checks:
                raise BudgetExceeded()
            checks[0] += 1
            d = os.path.join(tmp, "c%d" % checks[0])
            b_txt = build_board(header, structural, cur_nets, cur_edges, cur_items)
            d_txt = build_dru(dru_fixed, cur_rules) if dru_text is not None else None
            try:
                pcb = _write_case(d, name, b_txt, pro_text, d_txt)
                return bool(predicate(pcb))
            finally:
                shutil.rmtree(d, ignore_errors=True)

        if not evaluate(nets, edge_cuts, items, dru_rules):
            raise RuntimeError("original board does not reproduce the target difference or crash")

        budget_hit = False
        try:
            # Stage 1a: shrink non-outline top-level items while keeping Edge.Cuts intact.
            items = ddmin(items, lambda c: evaluate(nets, edge_cuts, c, dru_rules))

            # Stage 1b: try shrinking Edge.Cuts pieces too.
            if edge_cuts:
                edge_cuts = ddmin(edge_cuts, lambda c: evaluate(nets, c, items, dru_rules))

            # Stage 2: shrink children inside each remaining footprint.
            for idx in range(len(items)):
                head, raw = items[idx]
                if head not in ("footprint", "module"):
                    continue
                fp_hdr, fp_fixed, fp_rem = split_footprint(raw)
                if not fp_rem:
                    continue

                def test_fp(cand_rem, i=idx, h=head, fh=fp_hdr, ff=fp_fixed):
                    updated = list(items)
                    updated[i] = (h, build_footprint(fh, ff, cand_rem))
                    return evaluate(nets, edge_cuts, updated, dru_rules)

                fp_rem = ddmin(fp_rem, test_fp)
                items[idx] = (head, build_footprint(fp_hdr, fp_fixed, fp_rem))

            # Stage 3: shrink .kicad_dru custom rules.
            if dru_rules:
                dru_rules = ddmin(dru_rules, lambda c: evaluate(nets, edge_cuts, items, c))

            # Stage 4: drop unused net declarations if the predicate still holds.
            unused = set(unreferenced_net_indices(nets, edge_cuts + items))
            if unused:
                pruned = [net for i, net in enumerate(nets) if i not in unused]
                if evaluate(pruned, edge_cuts, items, dru_rules):
                    nets = pruned

            # Stage 5: final top-level pass in case rule or footprint reductions freed items.
            if len(items) > 1:
                items = ddmin(items, lambda c: evaluate(nets, edge_cuts, c, dru_rules))
        except BudgetExceeded:
            budget_hit = True

        final_board = build_board(header, structural, nets, edge_cuts, items)
        final_dru = build_dru(dru_fixed, dru_rules) if dru_text is not None else None
        out_pcb = _write_case(out_dir, name, final_board, pro_text, final_dru)

        summary = {
            "board": board_path,
            "output_board": out_pcb,
            "private_warning": private_warning,
            "budget_hit": budget_hit,
            "checks": checks[0],
            "original": orig_stats,
            "shrunk": {
                "items": len(items),
                "edge_cuts": len(edge_cuts),
                "footprint_children": count_footprint_children(items),
                "rules": len(dru_rules),
                "nets": len(nets),
            },
        }
        with open(os.path.join(out_dir, "shrink.json"), "w", encoding="utf-8", newline="\n") as f:
            json.dump(summary, f, indent=2, sort_keys=True)
            f.write("\n")
        return summary
    finally:
        shutil.rmtree(tmp, ignore_errors=True)


def make_parity_predicate(board_path, hyperdrc, kicad_cli, finding_types=None, refill=False,
                          runner=subprocess.run):
    """Build a predicate for parity mode from the original board's mismatch signature."""
    stem, _ = os.path.splitext(board_path)
    name = os.path.basename(stem)
    tmp = tempfile.mkdtemp(prefix="hd-shrink-init-")
    try:
        for ext in (".kicad_pcb", ".kicad_pro", ".kicad_dru"):
            if os.path.isfile(stem + ext):
                shutil.copyfile(stem + ext, os.path.join(tmp, name + ext))
        init_pcb = os.path.join(tmp, name + ".kicad_pcb")
        res = parity_fuzz.check_board(init_pcb, hyperdrc, kicad_cli, refill, runner=runner)
    finally:
        shutil.rmtree(tmp, ignore_errors=True)

    if res.get("status") == "error":
        raise RuntimeError("checker failed on original board: %s" % res.get("error", res.get("signature")))

    want = _filter_signature(res.get("signature", []), finding_types)
    if not want:
        raise RuntimeError("no matching parity difference on original board (status=%s, signature=%s)"
                           % (res.get("status"), res.get("signature")))

    def predicate(candidate_pcb):
        r = parity_fuzz.check_board(candidate_pcb, hyperdrc, kicad_cli, refill, runner=runner)
        if r.get("status") == "error":
            return False
        return bool(want & _filter_signature(r.get("signature", []), finding_types))

    return predicate, sorted(list(s) for s in want)


def main(argv=None, runner=subprocess.run, out=None, err=None):
    ap = argparse.ArgumentParser(description="Shrink a real KiCad board while preserving a parity difference or crash.")
    ap.add_argument("board", help="Input .kicad_pcb file")
    ap.add_argument("--hyperdrc", required=True, help="Path to the hyperdrc binary")
    ap.add_argument("--out", required=True, help="Output directory for the shrunk board and shrink.json")
    ap.add_argument("--mode", choices=("parity", "crash"), default="parity",
                    help="Preserve a parity mismatch against KiCad (default) or a hyperdrc crash/error")
    ap.add_argument("--finding-type", action="append", default=[],
                    help="Parity mode: preserve only mismatches of this finding type (repeatable)")
    ap.add_argument("--refill-zones", action="store_true",
                    help="Parity mode: refill zones with KiCad before checking each candidate")
    ap.add_argument("--exit-code", type=int, default=None,
                    help="Crash mode: require this exact exit code (default: any code outside 0, 2, 3)")
    ap.add_argument("--stderr-match", default=None,
                    help="Crash mode: require this substring in hyperdrc stderr")
    ap.add_argument("--creepage-kicad", action="store_true",
                    help="Crash mode: pass --creepage-kicad to hyperdrc")
    ap.add_argument("--corpus", default=DEFAULT_CORPUS,
                    help="Path to tools/corpus.json for privacy check")
    ap.add_argument("--max-checks", type=int, default=0,
                    help="Stop shrinking after N checks (0 = unlimited)")
    args = ap.parse_args(argv)

    stdout = sys.stdout if out is None else out
    stderr = sys.stderr if err is None else err

    if args.max_checks < 0:
        stderr.write("shrink_board: --max-checks must be >= 0\n")
        return 2

    if not os.path.isfile(args.board):
        stderr.write("shrink_board: board file not found: %s\n" % args.board)
        return 1

    try:
        _check_out_dir(args.board, args.out)
        meta = {}
        if args.mode == "parity":
            cli = bench.find_kicad_cli()
            if not cli:
                stderr.write("shrink_board: kicad-cli not found (put it on PATH or set KICAD_CLI)\n")
                return 2
            predicate, sig = make_parity_predicate(
                args.board, args.hyperdrc, cli,
                finding_types=args.finding_type or None,
                refill=args.refill_zones,
                runner=runner,
            )
            meta["target_signature"] = sig
        else:
            def predicate(candidate_pcb):
                return check_crash(
                    candidate_pcb, args.hyperdrc,
                    exit_code=args.exit_code,
                    stderr_match=args.stderr_match,
                    creepage_kicad=args.creepage_kicad,
                    runner=runner,
                )["reproduces"]
            if args.exit_code is not None:
                meta["exit_code"] = args.exit_code
            if args.stderr_match:
                meta["stderr_match"] = args.stderr_match

        summary = shrink_board(
            args.board, args.out, predicate,
            max_checks=args.max_checks,
            corpus_path=args.corpus,
            err=stderr,
        )
        summary["mode"] = args.mode
        summary.update(meta)
        with open(os.path.join(args.out, "shrink.json"), "w", encoding="utf-8", newline="\n") as f:
            json.dump(summary, f, indent=2, sort_keys=True)
            f.write("\n")
    except (OSError, RuntimeError, ValueError) as e:
        stderr.write("shrink_board: %s\n" % e)
        return 1

    orig, shr = summary["original"], summary["shrunk"]
    stdout.write(
        "Shrunk %s (%s): items %d -> %d, edge_cuts %d -> %d, footprint_children %d -> %d, rules %d -> %d (%d checks)\n"
        % (
            summary["output_board"], args.mode,
            orig["items"], shr["items"],
            orig["edge_cuts"], shr["edge_cuts"],
            orig["footprint_children"], shr["footprint_children"],
            orig["rules"], shr["rules"],
            summary["checks"],
        )
    )
    return 0


if __name__ == "__main__":
    sys.exit(main())
