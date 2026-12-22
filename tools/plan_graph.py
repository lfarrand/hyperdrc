#!/usr/bin/env python3
# SPDX-License-Identifier: AGPL-3.0-or-later
# Copyright (C) 2026 Lee Farrand
"""Makes the dependency graph in docs/PLAN.md from the plan's own tables.

  python3 tools/plan_graph.py            # print the graph block
  python3 tools/plan_graph.py --write    # put it into docs/PLAN.md
  python3 tools/plan_graph.py --check    # exit 1 if docs/PLAN.md does not hold this graph

The plan has one table of items (number, item, where, touches, depends on, status) and one
table of groups (group, items, theme). The graph is a Mermaid flowchart: one box for each
item, one frame for each group, one arrow for each "depends on". The colour of a box is the
state of its item:

  done      the status is "done YYYY-MM-DD"
  busy      the status is "in progress"
  ready     not started, and each item it depends on is done
  waiting   not started, and an item it depends on is not done

Nothing in the graph is written by hand: change the tables, then run this with --write.
tests/python/test_plan_graph.py fails when the plan and its graph disagree. Needs neither
KiCad nor the hyperdrc binary."""
import argparse
import os
import re
import sys

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
PLAN = os.path.join(ROOT, "docs", "PLAN.md")
BEGIN = "<!-- plan-graph:begin (made by tools/plan_graph.py --write; do not edit) -->"
END = "<!-- plan-graph:end -->"
LABEL_WIDTH = 46
STATES = ("done", "busy", "ready", "waiting")
STATE_WORDS = {"done": "done", "busy": "in progress", "ready": "ready", "waiting": "waiting"}
STYLES = {
    "done": "fill:#d3efdd,stroke:#18794a,color:#10301f",
    "busy": "fill:#fbe7b5,stroke:#9a6200,color:#3a2700",
    "ready": "fill:#d6e4ff,stroke:#2459c9,color:#0f2350",
    "waiting": "fill:#eceff2,stroke:#8a94a0,color:#2b333d",
}


class PlanError(ValueError):
    """The plan's tables do not make a graph."""


def cells(line):
    """The cells of one Markdown table row. An escaped pipe stays in its cell."""
    body = line.strip()
    if body.startswith("|"):
        body = body[1:]
    if body.endswith("|") and not body.endswith("\\|"):
        body = body[:-1]
    return [c.replace("\\|", "|").strip() for c in re.split(r"(?<!\\)\|", body)]


def tables(text):
    """Each table of the text as (header cells, list of row cells), outside code fences."""
    found, header, rows, fenced = [], None, [], False
    for line in text.splitlines() + [""]:
        if line.strip().startswith(("```", "~~~")):
            fenced = not fenced
        if not fenced and line.lstrip().startswith("|"):
            row = cells(line)
            if header is None:
                header = row
            elif not all(re.fullmatch(r":?-+:?", c) for c in row):
                rows.append(row)
            continue
        if header is not None:
            found.append((header, rows))
        header, rows = None, []
    return found


def parse_deps(cell):
    """The item numbers in a "Depends on" cell. Text in parentheses is a remark, not a need."""
    return [int(n) for n in re.findall(r"\d+", re.sub(r"\([^)]*\)", "", cell))]


def parse_items(cell):
    """The item numbers in a group's "Items" cell: "1, 2, 3", "21 to 28" or "13"."""
    out = []
    for part in cell.split(","):
        m = re.fullmatch(r"\s*(\d+)\s+to\s+(\d+)\s*", part)
        if m:
            out.extend(range(int(m.group(1)), int(m.group(2)) + 1))
        elif part.strip():
            if not part.strip().isdigit():
                raise PlanError("cannot read the items %r of a group" % cell)
            out.append(int(part))
    return out


def read_items(text):
    """{number: {title, deps, status}} from the table whose header is '#' ... 'Status'."""
    for header, rows in tables(text):
        if header and header[0] == "#" and header[-1] == "Status" and "Depends on" in header:
            title, deps = header.index("Item"), header.index("Depends on")
            items = {}
            for row in rows:
                if len(row) != len(header) or not row[0].isdigit():
                    raise PlanError("cannot read the item row %r" % (row,))
                n = int(row[0])
                if n in items:
                    raise PlanError("item %d is in the table twice" % n)
                items[n] = {"title": row[title], "deps": parse_deps(row[deps]), "status": row[-1]}
            return items
    raise PlanError("the plan has no item table")


def read_groups(text):
    """[(letter, [item numbers], theme)] from the table whose header is Group, Items, Theme."""
    for header, rows in tables(text):
        if header == ["Group", "Items", "Theme"]:
            return [(row[0], parse_items(row[1]), row[2]) for row in rows]
    raise PlanError("the plan has no group table")


def state(n, items):
    """The state of item n: done, busy, ready or waiting."""
    status = items[n]["status"]
    if status.startswith("done "):
        return "done"
    if status == "in progress":
        return "busy"
    if status != "not started":
        raise PlanError("item %d has the unknown status %r" % (n, status))
    return "ready" if all(state(d, items) == "done" for d in items[n]["deps"]) else "waiting"


def check(items, groups):
    """Raises PlanError if a need names no item, the needs make a circle, or the groups do not
    hold each item exactly one time."""
    for n, item in sorted(items.items()):
        for d in item["deps"]:
            if d not in items:
                raise PlanError("item %d depends on item %d, which is not in the table" % (n, d))
            if d == n:
                raise PlanError("item %d depends on itself" % n)
    colour = {}

    def visit(n, path):
        if colour.get(n) == 2:
            return
        if colour.get(n) == 1:
            raise PlanError("the needs make a circle: %s" % " -> ".join(str(x) for x in path + [n]))
        colour[n] = 1
        for d in items[n]["deps"]:
            visit(d, path + [n])
        colour[n] = 2

    for n in sorted(items):
        visit(n, [])
    seen = {}
    for letter, numbers, _ in groups:
        for n in numbers:
            if n not in items:
                raise PlanError("group %s holds item %d, which is not in the table" % (letter, n))
            if n in seen:
                raise PlanError("item %d is in groups %s and %s" % (n, seen[n], letter))
            seen[n] = letter
    missing = sorted(set(items) - set(seen))
    if missing:
        raise PlanError("no group holds item(s) %s" % ", ".join(str(n) for n in missing))


def label(n, title):
    """A short box label: the number and the title, without characters Mermaid reads."""
    plain = re.sub(r"\s+", " ", title.replace("`", "").replace('"', "'").replace("#", "no. ")).strip()
    if len(plain) > LABEL_WIDTH:
        plain = plain[:LABEL_WIDTH].rsplit(" ", 1)[0].rstrip(",;:") + "..."
    return "%d %s" % (n, plain)


def mermaid(items, groups):
    """The Mermaid text of the graph, as a list of lines."""
    lines = ["flowchart LR"]
    for name in STATES:
        lines.append("  classDef %s %s" % (name, STYLES[name]))
    for letter, numbers, theme in groups:
        lines.append('  subgraph g%s ["%s: %s"]' % (letter, letter, theme.replace('"', "'")))
        for n in numbers:
            lines.append('    i%d["%s"]:::%s' % (n, label(n, items[n]["title"]), state(n, items)))
        lines.append("  end")
    for n in sorted(items):
        for d in sorted(set(items[n]["deps"])):
            lines.append("  i%d --> i%d" % (d, n))
    return lines


def summary(items):
    """One paragraph: how many items are in each state, and which are ready now."""
    by = {name: [n for n in sorted(items) if state(n, items) == name] for name in STATES}
    counts = ", ".join("%d %s" % (len(by[name]), STATE_WORDS[name]) for name in STATES)
    ready = ", ".join(str(n) for n in by["ready"]) or "none"
    busy = ", ".join(str(n) for n in by["busy"]) or "none"
    return "%d items: %s. In progress: %s. Ready now: %s." % (len(items), counts, busy, ready)


def block(text):
    """The full graph block for the plan text, markers included."""
    items, groups = read_items(text), read_groups(text)
    check(items, groups)
    return "\n".join([BEGIN, "", summary(items), "", "```mermaid"] + mermaid(items, groups) + ["```", "", END])


def replace_block(text, new):
    """The plan text with its graph block replaced by new."""
    a, b = text.find(BEGIN), text.find(END)
    if a < 0 or b < a:
        raise PlanError("the plan has no graph block (%s ... %s)" % (BEGIN, END))
    return text[:a] + new + text[b + len(END):]


def main(argv=None):
    ap = argparse.ArgumentParser(description="Make the dependency graph of docs/PLAN.md from its tables.")
    ap.add_argument("--plan", default=PLAN, help="the plan file (default: docs/PLAN.md)")
    mode = ap.add_mutually_exclusive_group()
    mode.add_argument("--write", action="store_true", help="put the graph into the plan file")
    mode.add_argument("--check", action="store_true", help="exit 1 if the plan file does not hold this graph")
    args = ap.parse_args(argv)
    try:
        with open(args.plan, encoding="utf-8") as f:
            text = f.read()
        new = block(text)
        if not (args.write or args.check):
            print(new)
            return 0
        updated = replace_block(text, new)
    except (OSError, PlanError) as e:
        print("plan_graph: %s" % e, file=sys.stderr)
        return 1
    if updated == text:
        return 0
    if args.check:
        print("plan_graph: the graph in %s is not current; run tools/plan_graph.py --write" % args.plan,
              file=sys.stderr)
        return 1
    with open(args.plan, "w", encoding="utf-8", newline="\n") as f:
        f.write(updated)
    return 0


if __name__ == "__main__":
    sys.exit(main())
