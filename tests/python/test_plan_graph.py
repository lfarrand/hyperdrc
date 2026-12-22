#!/usr/bin/env python3
# SPDX-License-Identifier: AGPL-3.0-or-later
# Copyright (C) 2026 Lee Farrand
"""Tests for tools/plan_graph.py, and that the graph in docs/PLAN.md is the one its tables
give. Needs neither KiCad nor the hyperdrc binary."""
import io
import os
import sys
import tempfile
import unittest
from contextlib import redirect_stderr, redirect_stdout

ROOT = os.path.dirname(os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
sys.path.insert(0, os.path.join(ROOT, "tools"))
import plan_graph as pg  # noqa: E402

PLAN = """# A plan

| # | Item | Where | Touches | Depends on | Status |
|---:|---|---|---|---|---|
| 1 | First `thing` | agent | `a.cpp` | none | done 2026-11-18 |
| 2 | Second, with a \\| pipe | agent | `b.cpp` | 1 | in progress |
| 3 | Third | CI | `c.cpp` | 1 | not started |
| 4 | Fourth | agent | `d.cpp` | 2, 3 | not started |
| 5 | Fifth | agent | `e.cpp` | none (4 helps) | not started |

| Group | Items | Theme |
|---|---|---|
| A | 1, 2 | The start |
| B | 3 to 5 | The "rest" |

```
| # | Item | Where | Touches | Depends on | Status |
| 9 | In a code block | x | x | none | not started |
```

%s

old graph

%s

after
""" % (pg.BEGIN, pg.END)


def run(argv):
    out, err = io.StringIO(), io.StringIO()
    with redirect_stdout(out), redirect_stderr(err):
        code = pg.main(argv)
    return code, out.getvalue(), err.getvalue()


class ParserTests(unittest.TestCase):
    def test_cells(self):
        self.assertEqual(pg.cells("| a | b \\| c |  |"), ["a", "b | c", ""])
        self.assertEqual(pg.cells("a | b"), ["a", "b"])
        self.assertEqual(pg.cells("| a \\|"), ["a |"])

    def test_tables_skip_code_blocks_and_separators(self):
        found = pg.tables(PLAN)
        self.assertEqual(len(found), 2)
        self.assertEqual(found[0][0][0], "#")
        self.assertEqual(len(found[0][1]), 5)
        self.assertEqual(found[1][1], [["A", "1, 2", "The start"], ["B", "3 to 5", 'The "rest"']])

    def test_a_table_that_ends_the_text(self):
        self.assertEqual(pg.tables("| a |\n|---|\n| 1 |"), [(["a"], [["1"]])])

    def test_parse_deps(self):
        self.assertEqual(pg.parse_deps("none"), [])
        self.assertEqual(pg.parse_deps("4, 5, 6, 9"), [4, 5, 6, 9])
        self.assertEqual(pg.parse_deps("none (4 helps)"), [])
        self.assertEqual(pg.parse_deps("14 (the MPS part waits for 4)"), [14])

    def test_parse_items(self):
        self.assertEqual(pg.parse_items("1, 2, 3"), [1, 2, 3])
        self.assertEqual(pg.parse_items("21 to 28"), list(range(21, 29)))
        self.assertEqual(pg.parse_items("13"), [13])
        self.assertEqual(pg.parse_items("1, 4 to 6, "), [1, 4, 5, 6])
        with self.assertRaises(pg.PlanError):
            pg.parse_items("1 and 2")

    def test_read_items(self):
        items = pg.read_items(PLAN)
        self.assertEqual(sorted(items), [1, 2, 3, 4, 5])
        self.assertEqual(items[2], {"title": "Second, with a | pipe", "deps": [1], "status": "in progress"})
        self.assertEqual(items[5]["deps"], [])

    def test_read_items_errors(self):
        head = "| # | Item | Depends on | Status |\n|---|---|---|---|\n"
        with self.assertRaises(pg.PlanError):
            pg.read_items("no table here")
        with self.assertRaises(pg.PlanError):
            pg.read_items(head + "| 1 | a | none | not started |\n| 1 | b | none | not started |\n")
        with self.assertRaises(pg.PlanError):
            pg.read_items(head + "| x | a | none | not started |\n")
        with self.assertRaises(pg.PlanError):
            pg.read_items(head + "| 1 | a | none |\n")

    def test_read_groups(self):
        self.assertEqual(pg.read_groups(PLAN), [("A", [1, 2], "The start"), ("B", [3, 4, 5], 'The "rest"')])
        with self.assertRaises(pg.PlanError):
            pg.read_groups("| Group | Items |\n|---|---|\n| A | 1 |\n")


class GraphTests(unittest.TestCase):
    def setUp(self):
        self.items = pg.read_items(PLAN)
        self.groups = pg.read_groups(PLAN)

    def test_state(self):
        self.assertEqual([pg.state(n, self.items) for n in range(1, 6)],
                         ["done", "busy", "ready", "waiting", "ready"])

    def test_state_unknown_status(self):
        self.items[3]["status"] = "almost"
        with self.assertRaises(pg.PlanError):
            pg.state(3, self.items)

    def test_check_passes(self):
        pg.check(self.items, self.groups)

    def test_check_unknown_and_own_need(self):
        self.items[3]["deps"] = [7]
        with self.assertRaisesRegex(pg.PlanError, "item 3 depends on item 7"):
            pg.check(self.items, self.groups)
        self.items[3]["deps"] = [3]
        with self.assertRaisesRegex(pg.PlanError, "depends on itself"):
            pg.check(self.items, self.groups)

    def test_check_circle(self):
        self.items[1]["deps"] = [4]
        with self.assertRaisesRegex(pg.PlanError, "circle"):
            pg.check(self.items, self.groups)

    def test_check_groups(self):
        with self.assertRaisesRegex(pg.PlanError, "no group holds item\\(s\\) 5"):
            pg.check(self.items, [("A", [1, 2], "x"), ("B", [3, 4], "y")])
        with self.assertRaisesRegex(pg.PlanError, "item 2 is in groups A and B"):
            pg.check(self.items, [("A", [1, 2], "x"), ("B", [2, 3, 4, 5], "y")])
        with self.assertRaisesRegex(pg.PlanError, "group B holds item 6"):
            pg.check(self.items, [("A", [1, 2], "x"), ("B", [3, 4, 5, 6], "y")])

    def test_label(self):
        self.assertEqual(pg.label(1, "First `thing`"), "1 First thing")
        self.assertEqual(pg.label(2, 'A "quoted"  title #1'), "2 A 'quoted' title no. 1")
        long = pg.label(3, "word " * 30)
        self.assertTrue(long.endswith("..."))
        self.assertLessEqual(len(long), len("3 ") + pg.LABEL_WIDTH + 3)

    def test_mermaid(self):
        lines = pg.mermaid(self.items, self.groups)
        self.assertEqual(lines[0], "flowchart LR")
        self.assertIn('  subgraph gB ["B: The \'rest\'"]', lines)
        self.assertIn('    i1["1 First thing"]:::done', lines)
        self.assertIn('    i4["4 Fourth"]:::waiting', lines)
        self.assertEqual([x for x in lines if "-->" in x],
                         ["  i1 --> i2", "  i1 --> i3", "  i2 --> i4", "  i3 --> i4"])
        self.assertEqual(sum(1 for x in lines if x == "  end"), 2)

    def test_summary(self):
        self.assertEqual(pg.summary(self.items),
                         "5 items: 1 done, 1 in progress, 2 ready, 1 waiting. In progress: 2. Ready now: 3, 5.")
        for item in self.items.values():
            item["status"] = "done 2026-11-18"
        self.assertIn("In progress: none. Ready now: none.", pg.summary(self.items))

    def test_block_and_replace(self):
        new = pg.block(PLAN)
        self.assertTrue(new.startswith(pg.BEGIN) and new.endswith(pg.END))
        updated = pg.replace_block(PLAN, new)
        self.assertNotIn("old graph", updated)
        self.assertTrue(updated.endswith("\nafter\n"))
        self.assertEqual(pg.replace_block(updated, new), updated)
        with self.assertRaises(pg.PlanError):
            pg.replace_block("no markers", new)
        with self.assertRaises(pg.PlanError):
            pg.replace_block(pg.END + pg.BEGIN, new)


class MainTests(unittest.TestCase):
    def setUp(self):
        self.dir = tempfile.TemporaryDirectory()
        self.addCleanup(self.dir.cleanup)
        self.path = os.path.join(self.dir.name, "PLAN.md")
        with open(self.path, "w", encoding="utf-8", newline="\n") as f:
            f.write(PLAN)

    def read(self):
        with open(self.path, encoding="utf-8") as f:
            return f.read()

    def test_print(self):
        code, out, _ = run(["--plan", self.path])
        self.assertEqual(code, 0)
        self.assertIn("```mermaid", out)
        self.assertEqual(self.read(), PLAN)

    def test_check_then_write_then_check(self):
        code, _, err = run(["--plan", self.path, "--check"])
        self.assertEqual(code, 1)
        self.assertIn("not current", err)
        self.assertEqual(self.read(), PLAN)
        self.assertEqual(run(["--plan", self.path, "--write"])[0], 0)
        written = self.read()
        self.assertIn("flowchart LR", written)
        self.assertEqual(run(["--plan", self.path, "--check"])[0], 0)
        self.assertEqual(run(["--plan", self.path, "--write"])[0], 0)
        self.assertEqual(self.read(), written)

    def test_errors(self):
        code, _, err = run(["--plan", os.path.join(self.dir.name, "missing.md")])
        self.assertEqual(code, 1)
        self.assertIn("plan_graph:", err)
        with open(self.path, "w", encoding="utf-8") as f:
            f.write(PLAN.replace("| 2, 3 |", "| 2, 8 |"))
        code, _, err = run(["--plan", self.path, "--write"])
        self.assertEqual(code, 1)
        self.assertIn("item 4 depends on item 8", err)
        with open(self.path, "w", encoding="utf-8") as f:
            f.write(PLAN.replace(pg.BEGIN, ""))
        self.assertEqual(run(["--plan", self.path, "--check"])[0], 1)


class RepositoryPlanTests(unittest.TestCase):
    """docs/PLAN.md itself."""

    def setUp(self):
        with open(pg.PLAN, encoding="utf-8") as f:
            self.text = f.read()

    def test_the_graph_is_current(self):
        self.assertEqual(pg.replace_block(self.text, pg.block(self.text)), self.text,
                         "docs/PLAN.md: the graph is not the one its tables give; "
                         "run python3 tools/plan_graph.py --write")

    def test_each_item_is_in_the_graph_one_time(self):
        items = pg.read_items(self.text)
        graph = self.text[self.text.index(pg.BEGIN):self.text.index(pg.END)]
        for n in items:
            self.assertEqual(graph.count('i%d["' % n), 1, "item %d" % n)

    def test_github_can_draw_it(self):
        # GitHub's Mermaid stops at 50,000 characters and at 500 arrows.
        graph = self.text[self.text.index(pg.BEGIN):self.text.index(pg.END)]
        self.assertLess(len(graph), 50000)
        self.assertLess(graph.count("-->"), 500)


if __name__ == "__main__":
    unittest.main()
