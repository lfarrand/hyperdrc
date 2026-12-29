#!/usr/bin/env python3
# SPDX-License-Identifier: AGPL-3.0-or-later
# Copyright (C) 2026 Lee Farrand
"""Tests that the briefs for agents and the plan hold together: AGENTS.md, CLAUDE.md and
docs/PLAN.md exist, their links and the links in docs/CI.md work, the plan has items 1 to N with
none missing, and its table and its item headings agree on which items are done and when.
The plan's dependency graph has its own test, test_plan_graph.py.
Also tests AGENTS.md's rule for the files in this folder: ctest runs each one as a script, and
unittest.main() is the last thing in it.
Needs neither KiCad nor the hyperdrc binary."""
import ast
import datetime
import glob
import os
import re
import unittest

ROOT = os.path.dirname(os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
BRIEFS = ["AGENTS.md", "CLAUDE.md", "docs/PLAN.md", "docs/CI.md"]
ITEMS = 123

LINK = re.compile(r"\[[^\]\n]*\]\(([^)\s]+)\)")
FENCE = re.compile(r"^(```|~~~)")
ROW = re.compile(r"^\|\s*(\d+)\s*\|(.*)\|\s*$")
HEADING = re.compile(r"^#{2,6}\s+(\d+)\.\s+(.*?)\s*$")
DONE_HEADING = re.compile(r"\(done (\d{4}-\d{2}-\d{2})\)$")
DONE_STATUS = re.compile(r"^done (\d{4}-\d{2}-\d{2})$")
OPEN_STATUSES = ("not started", "in progress")


def strip_fences(text):
    """The text without fenced code blocks."""
    out, fenced = [], False
    for line in text.splitlines():
        if FENCE.match(line.strip()):
            fenced = not fenced
            continue
        if not fenced:
            out.append(line)
    return "\n".join(out)


def strip_code(text):
    """The text without fenced blocks and inline code, where a bracket is not a link."""
    return re.sub(r"`[^`\n]*`", "", strip_fences(text))


def local_links(text):
    """Targets of Markdown links that point into the repository, without their #anchors."""
    found = []
    for target in LINK.findall(strip_code(text)):
        if re.match(r"^[a-zA-Z][a-zA-Z0-9+.-]*:", target) or target.startswith("#"):
            continue
        found.append(target.split("#", 1)[0])
    return found


def table_status(text):
    """{item number: status} from the table whose header has '#' first and 'Status' last.
    A number that appears twice is an error."""
    status, in_table = {}, False
    for line in text.splitlines():
        cells = [c.strip() for c in line.strip().strip("|").split("|")]
        if line.lstrip().startswith("|") and cells and cells[0] == "#" and cells[-1] == "Status":
            in_table = True
            continue
        if not in_table:
            continue
        if not line.lstrip().startswith("|"):
            in_table = False
            continue
        m = ROW.match(line.strip())
        if not m:
            continue  # the |---| separator
        n = int(m.group(1))
        if n in status:
            raise ValueError("item %d is in the table twice" % n)
        status[n] = cells[-1]
    return status


def heading_done(text):
    """{item number: done date or None} from headings like '#### 7. Title (done 2026-11-20)'.
    Only headings inside the section '## 5. ...' count, so numbered section titles don't."""
    done, inside = {}, False
    for line in strip_fences(text).splitlines():
        if line.startswith("## "):
            inside = bool(re.match(r"^## 5\.\s", line))
            continue
        m = HEADING.match(line)
        if not inside or not m or not line.startswith("####"):
            continue
        n = int(m.group(1))
        if n in done:
            raise ValueError("item %d has two headings" % n)
        d = DONE_HEADING.search(m.group(2))
        done[n] = d.group(1) if d else None
    return done


def status_date(status):
    """The date of a 'done YYYY-MM-DD' status, None for an open one; anything else is an error."""
    m = DONE_STATUS.match(status)
    if m:
        datetime.date.fromisoformat(m.group(1))  # a real date
        return m.group(1)
    if status in OPEN_STATUSES:
        return None
    raise ValueError("unknown status %r (use 'not started', 'in progress' or 'done YYYY-MM-DD')" % status)


def ends_with_main(source):
    """True if the last statement is 'if __name__ == "__main__": unittest.main()'. In a script,
    unittest.main() does not see a test that comes after it, and nothing reports that."""
    body = ast.parse(source).body
    main = ast.parse('if __name__ == "__main__":\n    unittest.main()\n').body[0]
    return bool(body) and ast.dump(body[-1]) == ast.dump(main)


def read(rel):
    with open(os.path.join(ROOT, *rel.split("/")), encoding="utf-8") as f:
        return f.read()


class ParserTests(unittest.TestCase):
    def test_local_links(self):
        text = ("[a](docs/A.md) [b](https://x.org/y.md) [c](#top) [d](../B.md#sec) "
                "[e](mailto:x@y.z) `[f](no.md)`\n```\n[g](no2.md)\n```\n[h](C.md)\n")
        self.assertEqual(local_links(text), ["docs/A.md", "../B.md", "C.md"])

    def test_local_links_none(self):
        self.assertEqual(local_links("plain text, a [bracket] and (parens)"), [])
        self.assertEqual(local_links(""), [])

    def test_table_status(self):
        text = ("| # | Item | Status |\n|---:|---|---|\n| 1 | One | not started |\n"
                "| 2 | Two, with a \\| pipe | done 2026-11-20 |\n\nafter\n| 3 | not in the table | x |\n"
                "| Group | Items |\n|---|---|\n| A | 1, 2 |\n")
        self.assertEqual(table_status(text), {1: "not started", 2: "done 2026-11-20"})

    def test_table_status_needs_the_header(self):
        self.assertEqual(table_status("| 1 | One | done 2026-11-20 |\n"), {})
        self.assertEqual(table_status("| # | Item |\n|---|---|\n| 1 | One |\n"), {})

    def test_table_status_duplicate(self):
        with self.assertRaises(ValueError):
            table_status("| # | Item | Status |\n| 1 | a | not started |\n| 1 | b | not started |\n")

    def test_heading_done(self):
        text = ("## 4. The items\n#### 9. not an item section\n## 5. Item details\n### Group A\n"
                "#### 1. First\n#### 2. Second (done 2026-11-20)\n```\n#### 3. In code\n```\n"
                "#### 10. Tenth (done soon)\n## 6. Later\n#### 4. Outside\n")
        self.assertEqual(heading_done(text), {1: None, 2: "2026-11-20", 10: None})

    def test_heading_done_duplicate(self):
        with self.assertRaises(ValueError):
            heading_done("## 5. Items\n#### 1. a\n#### 1. b\n")

    def test_status_date(self):
        self.assertIsNone(status_date("not started"))
        self.assertIsNone(status_date("in progress"))
        self.assertEqual(status_date("done 2026-11-20"), "2026-11-20")
        for bad in ("done", "Done 2026-11-20", "done 2026-13-40", "done 2026-11-20 mostly", ""):
            with self.assertRaises(ValueError, msg=bad):
                status_date(bad)

    def test_ends_with_main(self):
        main = 'if __name__ == "__main__":\n    unittest.main()\n'
        self.assertTrue(ends_with_main("import unittest\n" + main + "# a comment is not code\n"))
        for bad in ("", "import unittest\n", "unittest.main()\n", main + "class LateTests: pass\n",
                    main.replace("unittest.main()", "pass")):
            self.assertFalse(ends_with_main(bad), bad)


class BriefTests(unittest.TestCase):
    def test_release_notes_explain_alternate_kicad_results(self):
        notes = " ".join(read("docs/RELEASE_NOTES_v0.2.0.md").split())
        self.assertIn("tools/parity_fuzz_ignore.json", notes)
        self.assertIn("kicad_varies", notes)
        self.assertIn("matches the original HyperDRC report", notes)

    def test_briefs_exist(self):
        for rel in BRIEFS + [".pre-commit-hooks.yaml"]:
            self.assertTrue(os.path.isfile(os.path.join(ROOT, *rel.split("/"))), rel)

    def test_claude_points_to_agents(self):
        self.assertIn("AGENTS.md", local_links(read("CLAUDE.md")))

    def test_agents_points_to_the_plan(self):
        self.assertIn("docs/PLAN.md", local_links(read("AGENTS.md")))

    def test_plan_points_to_agents(self):
        self.assertIn("../AGENTS.md", local_links(read("docs/PLAN.md")))

    def test_links_resolve(self):
        for rel in BRIEFS:
            base = os.path.dirname(os.path.join(ROOT, *rel.split("/")))
            links = local_links(read(rel))
            self.assertTrue(links, rel + " links to nothing")
            for target in links:
                path = os.path.normpath(os.path.join(base, *target.split("/")))
                self.assertTrue(os.path.exists(path), "%s links to %s, which does not exist" % (rel, target))

    def test_readme_names_the_briefs_as_text(self):
        # README.md ships inside the release zips, where these files are absent: name them,
        # don't link to them.
        readme = read("README.md")
        links = local_links(readme)
        for rel in BRIEFS + [".pre-commit-hooks.yaml"]:
            self.assertIn("`%s`" % rel, readme)
            self.assertNotIn(rel, links)


class TestFileTests(unittest.TestCase):
    def test_each_file_runs_completely_in_ctest(self):
        cmake = read("tests/CMakeLists.txt")
        files = sorted(map(os.path.basename, glob.glob(os.path.join(ROOT, "tests", "python", "test_*.py"))))
        self.assertIn("test_docs.py", files)
        for name in files:
            with self.subTest(file=name):
                self.assertTrue(ends_with_main(read("tests/python/" + name)), "unittest.main() is not the last thing")
                self.assertIn("/python/%s)" % name, cmake)


class PlanTests(unittest.TestCase):
    def setUp(self):
        self.plan = read("docs/PLAN.md")
        self.table = table_status(self.plan)
        self.sections = heading_done(self.plan)

    def test_item_numbers_complete(self):
        want = list(range(1, ITEMS + 1))
        self.assertEqual(sorted(self.table), want)
        self.assertEqual(sorted(self.sections), want)

    def test_table_and_sections_agree(self):
        for n in sorted(self.table):
            self.assertEqual(status_date(self.table[n]), self.sections[n],
                             "item %d: the table says %r, its heading says %r"
                             % (n, self.table[n], self.sections[n]))


def item_kinds_in_code(text, array):
    """{status: [names]} from one array of src/item_kinds.cpp."""
    body = re.search(r"constexpr FileItemKind %s\[\] = \{\n(.*?)\n\};" % array, text, re.S).group(1)
    out = {}
    for name, status in re.findall(r'\{"(\w+)", (\w+)\}', body):
        out.setdefault(status, []).append(name)
    return out


def item_kinds_in_docs(text):
    """{status: (board names, footprint names)} from the marked table of docs/ARCHITECTURE.md."""
    table = re.search(r"<!-- item-kinds:begin.*?-->(.*?)<!-- item-kinds:end -->", text, re.S).group(1)
    out = {}
    for line in table.splitlines():
        cells = [c.strip() for c in line.strip().strip("|").split("|")]
        if len(cells) == 3 and "`" in cells[1]:
            out[cells[0]] = tuple(re.findall(r"`(\w+)`", c) for c in cells[1:])
    return out


class ItemKindTests(unittest.TestCase):
    def test_architecture_lists_the_kinds_of_the_code(self):
        code = read("src/item_kinds.cpp")
        docs = item_kinds_in_docs(read("docs/ARCHITECTURE.md"))
        names = {"Read": "Read", "Noted": "Noted", "Not copper": "NotCopper"}
        self.assertEqual(sorted(docs), sorted(names))
        for column, array in enumerate(("kBoard", "kFootprint")):
            kinds = item_kinds_in_code(code, array)
            self.assertEqual(sorted(kinds), sorted(names.values()), array)
            for shown, status in names.items():
                self.assertEqual(sorted(docs[shown][column]), sorted(kinds[status]), "%s: %s" % (array, shown))


if __name__ == "__main__":
    unittest.main()
