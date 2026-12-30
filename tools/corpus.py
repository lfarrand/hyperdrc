#!/usr/bin/env python3
# SPDX-License-Identifier: AGPL-3.0-or-later
# Copyright (C) 2026 Lee Farrand
"""Compare saved boards with KiCad and report weekly differences (plan items 116 and 125).

Use tools/corpus.json for open hardware or tools/kicad_qa.json for KiCad regression boards.
Both checkers read the same saved board through tools/bench.py. Report both sets in one issue.

  python3 tools/corpus.py fetch --cache corpus-cache
  python3 tools/corpus.py run --hyperdrc build/hyperdrc --cache corpus-cache --jobs 4 \\
      --out corpus-out --json corpus.json --markdown corpus.md
  python3 tools/corpus.py run --manifest tools/kicad_qa.json --hyperdrc build/hyperdrc --json qa.json
  python3 tools/corpus.py issue --summary corpus.json --qa-summary qa.json --repo lfarrand/hyperdrc
"""
import argparse
from collections import Counter
import concurrent.futures
import http.client
from datetime import datetime, timezone
import json
import os
import re
import subprocess
import sys
import tempfile
import time
import urllib.error
import urllib.parse
import urllib.request

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import bench  # noqa: E402
import kicad_version  # noqa: E402
import kicad_types  # noqa: E402

HERE = os.path.dirname(os.path.abspath(__file__))
DEFAULT_MANIFEST = os.path.join(HERE, "corpus.json")
QA_MANIFEST = os.path.join(HERE, "kicad_qa.json")
ISSUE_LABEL = "corpus-weekly"
ISSUE_MARKER = "<!-- hyperdrc corpus-weekly -->"

NAME_RE = re.compile(r"^[a-z0-9][a-z0-9_-]*$")
REPO_RE = re.compile(r"^https://github\.com/([A-Za-z0-9_.-]+/[A-Za-z0-9_.-]+)$")
SHA_RE = re.compile(r"^[0-9a-f]{40}$")
MIN_FORMAT = 20211014  # KiCad 6.0


def load_manifest(path=DEFAULT_MANIFEST):
    """Read and validate the corpus manifest. Returns the list of board dicts."""
    with open(path, encoding="utf-8") as f:
        data = json.load(f)
    if not isinstance(data, dict) or not isinstance(data.get("boards"), list) or not data["boards"]:
        raise ValueError("manifest needs a nonempty 'boards' list")
    qa = "kicad_version" in data
    if qa:
        if data["kicad_version"] != kicad_version.recorded():
            raise ValueError("QA boards must use the recorded KiCad release")
        types = kicad_types.load()["types"]
    seen_names, seen_targets, out = set(), set(), []
    for i, entry in enumerate(data["boards"], 1):
        if not isinstance(entry, dict):
            raise ValueError("board %d must be an object" % i)
        if qa:
            entry = dict(entry, repo=data.get("repo"), commit=data.get("commit"), license=data.get("license"))
            if not isinstance(entry.get("check"), str) or entry["check"] not in types:
                raise ValueError("board %d needs a known KiCad check" % i)
            for key in ("project", "rules", "require_finding"):
                if type(entry.get(key)) is not bool:
                    raise ValueError("board %d needs a boolean %s" % (i, key))
        for key in ("name", "repo", "commit", "path", "license") + (("why",) if qa else ()):
            if not isinstance(entry.get(key), str) or not entry[key].strip():
                raise ValueError("board %d missing non-empty string %r" % (i, key))
        name, repo, commit, relpath = entry["name"], entry["repo"], entry["commit"], entry["path"]
        if not NAME_RE.match(name):
            raise ValueError("invalid board name %r" % (name,))
        if name in seen_names:
            raise ValueError("duplicate board name %r" % (name,))
        if not REPO_RE.match(repo):
            raise ValueError("board %r needs a GitHub HTTPS repo URL: %r" % (name, repo))
        if not SHA_RE.fullmatch(commit):
            raise ValueError("board %r needs a 40-char lowercase commit SHA: %r" % (name, commit))
        if relpath.startswith("/") or "\\" in relpath or ".." in relpath.split("/") or not relpath.endswith(".kicad_pcb"):
            raise ValueError("board %r needs a relative .kicad_pcb path: %r" % (name, relpath))
        fmt = entry.get("format")
        if fmt is not None and (type(fmt) is not int or fmt < MIN_FORMAT):
            raise ValueError("board %r has invalid format %r" % (name, fmt))
        if "no_creepage" in entry and type(entry["no_creepage"]) is not bool:
            raise ValueError("board %r has non-bool no_creepage" % (name,))
        target = (repo.lower(), relpath)
        if target in seen_targets:
            raise ValueError("duplicate repo/path %r" % (target,))
        seen_names.add(name)
        seen_targets.add(target)
        out.append(dict(entry))
    return out


def raw_url(repo, commit, relpath):
    """GitHub raw download URL for one file at a pinned commit."""
    m = REPO_RE.match(repo)
    if not m:
        raise ValueError("invalid GitHub repo URL: %r" % (repo,))
    return "https://raw.githubusercontent.com/%s/%s/%s" % (m.group(1), commit, urllib.parse.quote(relpath, safe="/"))


def download_file(url, dest, opener=urllib.request.urlopen, optional=False, timeout=60):
    """Download URL atomically to dest. When optional=True, HTTP 404 returns False."""
    req = urllib.request.Request(url, headers={"User-Agent": "hyperdrc-corpus"})
    try:
        with opener(req, timeout=timeout) as resp:
            data = resp.read()
    except urllib.error.HTTPError as e:
        e.close()
        if optional and e.code == 404:
            return False
        raise
    if not data:
        raise ValueError("empty download from %s" % url)
    os.makedirs(os.path.dirname(dest), exist_ok=True)
    fd, tmp = tempfile.mkstemp(prefix=".dl-", dir=os.path.dirname(dest))
    try:
        with os.fdopen(fd, "wb") as f:
            f.write(data)
        os.replace(tmp, dest)
    except Exception:
        if os.path.exists(tmp):
            os.remove(tmp)
        raise
    return True


def fetch_board(entry, cache_dir, opener=urllib.request.urlopen):
    """Ensure entry's .kicad_pcb (and sibling .kicad_pro/.kicad_dru when present) are cached.
    Returns the local path to the .kicad_pcb file."""
    folder = os.path.join(cache_dir, entry["name"], entry["commit"])
    filename = os.path.basename(entry["path"])
    pcb_dest = os.path.join(folder, filename)
    cached = os.path.isfile(pcb_dest) and os.path.getsize(pcb_dest) > 0
    stem_remote = os.path.splitext(entry["path"])[0]
    stem_local = os.path.splitext(pcb_dest)[0]
    # QA specifies the exact files. Check the cache too. The open boards can have either file.
    for key, ext in (("project", ".kicad_pro"), ("rules", ".kicad_dru")):
        dest = stem_local + ext
        required = entry.get(key)
        if required is False:
            if os.path.exists(dest):
                raise ValueError("unexpected cached file %s" % dest)
            continue
        if cached and (required is None or (os.path.isfile(dest) and os.path.getsize(dest))):
            continue
        download_file(raw_url(entry["repo"], entry["commit"], stem_remote + ext), dest,
                      opener=opener, optional=required is None)
    if cached:
        return pcb_dest
    download_file(raw_url(entry["repo"], entry["commit"], entry["path"]), pcb_dest, opener=opener)
    return pcb_dest


def qa_findings(report, result, check):
    """Count the saved KiCad findings. The limit applies before the split by scope."""
    counts = Counter(v["type"] for key in bench.KICAD_LISTS for v in report[key])
    outside = result["ledger"]["by_type"]
    compared = result["compare"]
    ignored = set()
    for item in report["ignored_checks"]:
        if not isinstance(item, dict) or not isinstance(item.get("key"), str):
            raise ValueError("invalid ignored check in the KiCad report")
        ignored.add(item["key"])
    findings = {}
    for kind in sorted(set(counts) | set(compared["by_type"]) | {check}):
        checked = kind in bench.TYPES and kind not in ignored
        other = sum(outside.get(kind, {}).values())
        findings[kind] = {
            "in_scope": counts[kind] - other if checked else None,
            "outside_scope": other,
            "lower_bound": kind in compared["capped_types"],
            "reported": counts[kind],
        }
    return findings


def check_one(entry, hyperdrc, cli, cache_dir, out_dir, runner=subprocess.run, opener=urllib.request.urlopen):
    """Fetch and compare one corpus board against KiCad. Returns a result dict."""
    row = {
        "name": entry["name"],
        "repo": entry["repo"],
        "commit": entry["commit"],
        "path": entry["path"],
        "license": entry["license"],
    }
    if "check" in entry:
        row["check"] = entry["check"]
    if "format" in entry:
        row["format"] = entry["format"]
    try:
        pcb = fetch_board(entry, cache_dir, opener=opener)
    except (OSError, http.client.HTTPException, ValueError) as e:
        row.update(status="error", error="fetch: %s" % e)
        return row
    board_out = os.path.join(out_dir, entry["name"])
    os.makedirs(board_out, exist_ok=True)
    try:
        res = bench.bench_board(pcb, hyperdrc, board_out, cli=cli, runner=runner,
                                no_creepage=bool(entry.get("no_creepage", False)))
        prefix = os.path.join(board_out, os.path.splitext(os.path.basename(pcb))[0])
        ours = bench.read_report(prefix + ".hyperdrc.json")
        if "check" in entry:
            report = bench.read_report(prefix + ".kicad.json", kicad_board=pcb)
            row["findings"] = qa_findings(report, res, entry["check"])
    except (OSError, RuntimeError, ValueError) as e:
        row.update(status="error", error=str(e))
        return row
    cmp = res["compare"]
    row.update(
        hyperdrc_s=round(res["hyperdrc_s"], 3),
        kicad_s=round(res["kicad_s"], 3),
        complete=ours.get("complete") is True,
        notes=ours.get("notes", []),
        compare=cmp,
    )
    if cmp["missed"] or cmp["extra"] or cmp["severity_diff"]:
        row["status"] = "mismatch"
    elif not row["complete"]:
        row["status"] = "incomplete"
    elif entry.get("require_finding") and not row["findings"][entry["check"]]["in_scope"]:
        row["status"] = "no evidence"
    else:
        row["status"] = "ok"
    return row


def run_corpus(entries, hyperdrc, cli, cache_dir, out_dir, jobs=1, runner=subprocess.run,
               opener=urllib.request.urlopen, clock=time.monotonic):
    """Run all selected corpus entries (optionally in parallel). Returns the summary dict."""
    if not entries:
        raise ValueError("no boards selected")
    os.makedirs(out_dir, exist_ok=True)
    started = datetime.now(timezone.utc).date().isoformat()
    t0 = clock()
    with concurrent.futures.ThreadPoolExecutor(max_workers=max(1, jobs)) as pool:
        rows = list(pool.map(
            lambda e: check_one(e, hyperdrc, cli, cache_dir, out_dir, runner=runner, opener=opener),
            entries,
        ))
    counts = {}
    for r in rows:
        counts[r["status"]] = counts.get(r["status"], 0) + 1
    qa = "check" in entries[0]
    # Item 116 compares only the checks in scope. QA requires a complete run.
    accepted = {"ok"} if qa else {"ok", "incomplete"}
    failures = [r for r in rows if r["status"] not in accepted]
    return {
        "set": "KiCad QA" if qa else "Open hardware",
        "date": started,
        "kicad_version": kicad_version.recorded(),
        "boards_total": len(rows),
        "seconds": round(clock() - t0, 1),
        "counts": counts,
        "rows": rows,
        "failures": failures,
    }


def summary_markdown(summary, run_url=None):
    """Render the corpus summary as Markdown."""
    lines = [
        "## %s" % summary["set"],
        "",
        "KiCad %s compared %d boards in %s s." % (
            summary["kicad_version"], summary["boards_total"], summary["seconds"]),
        "",
        "| Outcome | Boards |",
        "|---|---:|",
    ]
    for status in sorted(summary["counts"]):
        lines.append("| %s | %d |" % (status, summary["counts"][status]))
    lines += [
        "",
        "| Board | Status | Both | Missed | Extra | Sev diff | Complete | hyperdrc (s) | KiCad (s) |",
        "|---|---|---:|---:|---:|---:|---|---:|---:|",
    ]
    for r in summary["rows"]:
        c = r.get("compare") or {}
        lines.append("| %s | %s | %s | %s | %s | %s | %s | %s | %s |" % (
            r["name"],
            r["status"],
            c.get("both", "-"),
            c.get("missed", "-"),
            c.get("extra", "-"),
            c.get("severity_diff", "-"),
            "yes" if r.get("complete") else ("no" if "complete" in r else "-"),
            r.get("hyperdrc_s", "-"),
            r.get("kicad_s", "-"),
        ))
    if summary["set"] == "KiCad QA":
        lines += [
            "",
            "KiCad findings by type. The ≥ sign marks a lower bound.",
            "A check with zero findings gives no positive evidence.",
            "",
            "| Board | Intended check | In scope | Outside scope | Total at KiCad limit |",
            "|---|---|---|---|---|",
        ]
        for row in summary["rows"]:
            if "findings" not in row:
                continue
            inside, outside, limits = [], [], []
            for kind, counts in row["findings"].items():
                label = "`%s` " % kind
                bound = "≥" if counts["lower_bound"] else ""
                if bound:
                    limits.append(label + bound + str(counts["reported"]))
                n = counts["in_scope"]
                if n is not None:
                    inside.append(label + bound + str(n))
                elif kind == row["check"]:
                    inside.append(label + "unchecked")
                if counts["outside_scope"]:
                    outside.append(label + bound + str(counts["outside_scope"]))
            lines.append("| %s | `%s` | %s | %s | %s |" % (
                row["name"], row["check"], ", ".join(inside), ", ".join(outside) or "—",
                ", ".join(limits) or "—"))
    if summary["failures"]:
        lines += ["", "### Failures", ""]
        for f in summary["failures"]:
            if f["status"] == "error":
                lines.append("- **%s**: error — %s" % (f["name"], f.get("error", "")))
            elif f["status"] != "mismatch":
                lines.append("- **%s** (%s) — %s" % (f["name"], f["check"], f["status"]))
            else:
                c = f["compare"]
                lines.append("- **%s**: missed=%d, extra=%d, severity_diff=%d (%s @ `%s`)" % (
                    f["name"], c["missed"], c["extra"], c["severity_diff"], f["repo"], f["commit"][:12]))
    if run_url:
        lines += ["", "Run: %s" % run_url]
    return "\n".join(lines)


def github_api(token, base="https://api.github.com", opener=urllib.request.urlopen):
    """Return a function (method, path, body) -> decoded JSON for the GitHub REST API."""
    def call(method, path, body=None):
        data = json.dumps(body).encode("utf-8") if body is not None else None
        req = urllib.request.Request(base + path, data=data, method=method, headers={
            "Authorization": "Bearer " + token,
            "Accept": "application/vnd.github+json",
            "X-GitHub-Api-Version": "2022-11-28",
            "User-Agent": "hyperdrc-corpus-weekly",
        })
        with opener(req) as resp:
            text = resp.read().decode("utf-8")
        return json.loads(text) if text else None
    return call


def find_issue(repo, api):
    """Return the lowest open corpus-weekly issue number, or None."""
    for query in ("state=open&labels=%s&per_page=100" % ISSUE_LABEL, "state=open&per_page=100"):
        issues = [i for i in api("GET", "/repos/%s/issues?%s" % (repo, query)) or [] if "pull_request" not in i]
        if "labels=" not in query:
            issues = [i for i in issues if ISSUE_MARKER in (i.get("body") or "")]
        if issues:
            return min(i["number"] for i in issues)
    return None


def report_issue(summary, qa, repo, api, run_url=None):
    """Publish one result for both sets. A clean run leaves the issue for review."""
    failures = len(summary["failures"]) + len(qa["failures"])
    if not failures:
        return "none", None
    body = "\n\n".join((ISSUE_MARKER, summary_markdown(summary), summary_markdown(qa, run_url)))
    title = "Weekly KiCad comparison failed on %d board(s)" % failures
    n = find_issue(repo, api)
    if n is not None:
        api("PATCH", "/repos/%s/issues/%d" % (repo, n), {"title": title, "body": body})
        action = "updated"
    else:
        made = api("POST", "/repos/%s/issues" % repo, {"title": title, "body": body, "labels": [ISSUE_LABEL]})
        n, action = made["number"], "opened"
    comment = "Weekly run (%s): %d failure(s) out of %d boards." % (
        summary["date"], failures, summary["boards_total"] + qa["boards_total"])
    if run_url:
        comment += "\n\nRun: %s" % run_url
    api("POST", "/repos/%s/issues/%d/comments" % (repo, n), {"body": comment})
    return action, n


def select_entries(entries, names):
    """Filter manifest entries by comma-separated names when given."""
    if not names:
        return entries
    wanted = [s.strip() for s in names.split(",") if s.strip()]
    if not wanted:
        raise ValueError("--boards needs at least one board name")
    if len(set(wanted)) != len(wanted):
        raise ValueError("duplicate board name in --boards")
    by_name = {e["name"]: e for e in entries}
    missing = [w for w in wanted if w not in by_name]
    if missing:
        raise ValueError("unknown board name(s): %s" % ", ".join(missing))
    return [by_name[w] for w in wanted]


def main(argv=None, runner=subprocess.run, opener=urllib.request.urlopen, api=None):
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    sub = ap.add_subparsers(dest="cmd", required=True)

    f = sub.add_parser("fetch", help="download corpus boards into a cache directory")
    f.add_argument("--manifest", default=DEFAULT_MANIFEST)
    f.add_argument("--cache", required=True)
    f.add_argument("--boards", default="", help="comma-separated board names (default: all)")

    r = sub.add_parser("run", help="fetch (if needed) and compare corpus boards against KiCad")
    r.add_argument("--manifest", default=DEFAULT_MANIFEST)
    r.add_argument("--hyperdrc", required=True)
    r.add_argument("--cache", default="corpus-cache")
    r.add_argument("--boards", default="", help="comma-separated board names (default: all)")
    r.add_argument("--jobs", type=int, default=1)
    r.add_argument("--out", default="corpus-out")
    r.add_argument("--json", help="write summary JSON here")
    r.add_argument("--markdown", help="write summary Markdown here")
    r.add_argument("--no-version-check", action="store_true")

    i = sub.add_parser("issue", help="report both complete board sets in the corpus-weekly issue")
    i.add_argument("--summary", required=True, help="open hardware results")
    i.add_argument("--qa-summary", required=True, help="KiCad QA results")
    i.add_argument("--repo", required=True)
    i.add_argument("--run-url")

    a = ap.parse_args(argv)
    if a.cmd in ("fetch", "run"):
        try:
            entries = select_entries(load_manifest(a.manifest), a.boards)
        except ValueError as exc:
            print("corpus: %s" % exc, file=sys.stderr)
            return 2
    if a.cmd == "fetch":
        for entry in entries:
            path = fetch_board(entry, a.cache, opener=opener)
            print("%s -> %s" % (entry["name"], path))
        return 0
    if a.cmd == "issue":
        with open(a.summary, encoding="utf-8") as fp:
            summary = json.load(fp)
        with open(a.qa_summary, encoding="utf-8") as fp:
            qa = json.load(fp)
        for result, manifest in ((summary, DEFAULT_MANIFEST), (qa, QA_MANIFEST)):
            if sorted(r["name"] for r in result["rows"]) != sorted(e["name"] for e in load_manifest(manifest)):
                print("corpus: incomplete result for %s" % manifest, file=sys.stderr)
                return 2
        if api is None:
            token = os.environ.get("GITHUB_TOKEN")
            if not token:
                print("GITHUB_TOKEN is not set", file=sys.stderr)
                return 1
            api = github_api(token, opener=opener)
        action, number = report_issue(summary, qa, a.repo, api, a.run_url)
        print("issue: %s%s" % (action, " #%d" % number if number else ""))
        return 0

    cli = bench.find_kicad_cli()
    if not cli:
        print("corpus: kicad-cli not found (put it on PATH or set KICAD_CLI)", file=sys.stderr)
        return 2
    if not a.no_version_check:
        ok, msg = kicad_version.compare(kicad_version.recorded(), kicad_version.installed_text(cli, runner))
        if not ok:
            print("corpus: %s" % msg, file=sys.stderr)
            return 2
    summary = run_corpus(entries, a.hyperdrc, cli, a.cache, a.out, jobs=a.jobs, runner=runner, opener=opener)
    md = summary_markdown(summary)
    print(md)
    if a.json:
        with open(a.json, "w", encoding="utf-8", newline="\n") as fp:
            json.dump(summary, fp, indent=2, sort_keys=True)
            fp.write("\n")
    if a.markdown:
        with open(a.markdown, "w", encoding="utf-8", newline="\n") as fp:
            fp.write(md + "\n")
    return 1 if summary["failures"] else 0


if __name__ == "__main__":
    sys.exit(main())
