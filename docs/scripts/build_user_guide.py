#!/usr/bin/env python3
# SPDX-License-Identifier: AGPL-3.0-or-later
# Copyright (C) 2026 Lee Farrand
"""Build the illustrations and PDF from docs/USER_GUIDE.md with Python 3.8+ and Chrome.

    python3 docs/scripts/build_user_guide.py [--images-only | --pdf-only]

PDF-only uses the checked-in PNGs. Images also need a Release build in build/,
kicad-cli 10.0.9 and its demos. Set KICAD_DEMOS to the demos directory for a
nonstandard installation. Only the public Feather demo and a synthetic board
are used. Timings in the terminal and plugin captures vary between builds.
"""
import argparse
import base64
import html
import json
import os
from pathlib import Path
import re
import runpy
import shutil
import subprocess
import tempfile

ROOT = Path(__file__).resolve().parents[2]
DOCS = ROOT / "docs"
IMAGES = DOCS / "images"
GUIDE_MD = DOCS / "USER_GUIDE.md"
GUIDE_PDF = DOCS / "HyperDRC-User-Guide.pdf"
REPO = "https://github.com/lfarrand/hyperdrc"
FEATHER = "royalblue54L_feather/RoyalBlue54L-Feather.kicad_pcb"


def find_exe(*candidates):
    for candidate in candidates:
        if path := shutil.which(str(candidate)):
            return str(Path(path).absolute())
    raise RuntimeError(f"Cannot find {candidates[0]}. Check the build and PATH.")


def render(chrome, markup, output):
    """Render into a fresh profile and require a new file, even if Chrome exits 0."""
    with tempfile.TemporaryDirectory(prefix="hyperdrc-guide-") as tmp:
        source = Path(tmp) / "guide.html"
        source.write_text(markup, encoding="utf-8")
        target = Path(tmp) / output.name
        cmd = [chrome, "--headless", "--disable-gpu", f"--user-data-dir={tmp}/profile"]
        if output.suffix == ".png":
            # The system fonts and real CLI lines vary. Measure at the capture
            # width so a wrapped line cannot push the last row off the image.
            cmd += ["--hide-scrollbars", "--force-device-scale-factor=2"]
            dom = subprocess.check_output([*cmd, "--window-size=1024,800", "--dump-dom",
                                           source.as_uri()], text=True, stderr=subprocess.PIPE)
            height = re.search(r'data-height="(\d+)"', dom)
            if not height:
                raise RuntimeError(f"Could not measure {output.name}")
            cmd += [f"--window-size=1024,{height[1]}", f"--screenshot={target}"]
        else:
            cmd += ["--no-pdf-header-footer", f"--print-to-pdf={target}"]
        process = subprocess.run([*cmd, source.as_uri()], capture_output=True, text=True)
        if process.returncode or not target.is_file() or not target.stat().st_size:
            raise RuntimeError(f"Cannot render {output.name}\n{process.stderr}")
        shutil.copyfile(target, output)
    print(f"wrote {output.relative_to(ROOT)} ({output.stat().st_size:,} bytes)")


def feather_demo():
    for directory in (os.getenv("KICAD_DEMOS"), "/Applications/KiCad/demos", "/usr/share/kicad/demos"):
        if directory and (Path(directory) / FEATHER).is_file():
            return Path(directory) / FEATHER
    raise RuntimeError(f"Set KICAD_DEMOS to the KiCad 10.0.9 demos directory containing {FEATHER}")


def board_plot(kicad, board, tmp):
    version = subprocess.check_output([kicad, "version"], text=True).strip()
    if version != "10.0.9":
        raise RuntimeError(f"Expected KiCad 10.0.9, found {version}")
    svg = tmp / "feather.svg"
    subprocess.run([kicad, "pcb", "export", "svg", "--layers", "F.Cu,Edge.Cuts,F.SilkS,F.CrtYd",
                    "--page-size-mode", "2", "--exclude-drawing-sheet", "--mode-single",
                    "-o", svg, board], check=True, stdout=subprocess.DEVNULL, stderr=subprocess.PIPE)
    raw = svg.read_bytes()
    if b'viewBox="0.0000 0.0000 58.4200 22.8600"' not in raw:
        raise ValueError("Unexpected Feather plot bounds. Check the demo version and marker origin.")
    return "data:image/svg+xml;base64," + base64.b64encode(raw).decode("ascii")


# Two parallel tracks. At y = 5.40 mm the 0.25 mm strokes leave a 0.15 mm gap.
BOARD = """(kicad_pcb (version 20241229)
  (layers (0 "F.Cu" signal) (2 "B.Cu" signal))
  (net 1 "GND") (net 2 "+5V")
  (gr_rect (start 0 0) (end 30 20) (fill no) (layer "Edge.Cuts"))
  (segment (start 5 5) (end 25 5) (width 0.25) (layer "F.Cu") (net 1) (uuid "0f36b712-16e1-471f-ad2d-5264b432a678"))
  (segment (start 5 {y}) (end 25 {y}) (width 0.25) (layer "F.Cu") (net 2) (uuid "79ab12bd-e866-40e4-8456-c73ce9c87be2"))
  {zone}
)"""
ZONE = '(zone (net 1) (layer "B.Cu") (polygon (pts (xy 2 2) (xy 8 2) (xy 8 8) (xy 2 8))))'


def examples(checker, kicad, tmp):
    """Use one board for all four formats and the plugin's own summary formatter."""
    summary = runpy.run_path(str(ROOT / "kicad_plugin/hyperdrc/action.py"))["summary"]
    board = tmp / "board.kicad_pcb"
    project = '{"board":{"design_settings":{"rule_severities":{"track_dangling":"ignore"}}}}'
    board.with_suffix(".kicad_pro").write_text(project, encoding="utf-8")

    def check(expected, *args):
        p = subprocess.run([checker, "--input", board.name, *args], cwd=tmp, text=True,
                           capture_output=True)
        if p.returncode != expected:
            raise RuntimeError(f"{args} returned {p.returncode}, expected {expected}\n{p.stderr}\n{p.stdout}")
        return p

    def report(name):
        return json.loads((tmp / name).read_text(encoding="utf-8"))

    def save(y, zone=""):
        # Capture line references in KiCad's file layout, as in the editor.
        board.write_text(BOARD.format(y=y, zone=zone), encoding="utf-8")
        subprocess.run([kicad, "pcb", "upgrade", "--force", board], check=True,
                       stdout=subprocess.DEVNULL, stderr=subprocess.PIPE)

    save("5.40")
    initial = check(2, "--report", "base.json")
    first = report("base.json")
    if initial.stdout.strip() not in GUIDE_MD.read_text(encoding="utf-8"):
        raise ValueError("Update the two-track transcript in section 3 before rendering")
    repeated = check(0, "--baseline", "base.json")
    for fmt in ("sarif", "kicad-json", "kicad-report"):
        check(2, "--format", fmt, "--report", fmt)
    save("5.60")
    check(0, "--report", "clean.json")
    partial = check(3, "--only", "clearance,shorting_items", "--report", "part.json")
    save("5.60", ZONE)
    verbose = check(3, "-v", "--report", "zone.json")
    dialogs = [summary(r) for r in (first, report("zone.json"), report("clean.json"))]
    return [
        ("kicad-plugin-gui", scene_plugin(dialogs)),
        ("cli-terminal-quickstart", scene_cli(initial, repeated, partial, report("part.json"), verbose)),
        ("report-formats-matrix", scene_reports(first, report("sarif"), report("kicad-json"),
                                                (tmp / "kicad-report").read_text(encoding="utf-8"))),
    ]


FIGURE_CSS = """
* { box-sizing:border-box; margin:0; padding:0 }
body { color:#132e46; background:#f0f5f8; padding:24px 28px;
       font:16px/1.36 -apple-system,BlinkMacSystemFont,"Segoe UI",Arial,sans-serif }
header { display:flex; align-items:center; justify-content:space-between;
         border-bottom:2px solid #c9d9e2; padding-bottom:12px; margin-bottom:17px }
h1 { font-size:25px; letter-spacing:-.6px; line-height:1.2 }
header span, .tag { color:#146a70; font-size:13px; font-weight:750;
                    text-transform:uppercase; letter-spacing:1px }
h2 { font-size:19px; line-height:1.25; margin-bottom:7px; letter-spacing:-.2px }
p { color:#334e63 }
p + p { margin-top:9px }
code { white-space:nowrap }
pre, code { font: .93em/1.32 Menlo,Consolas,"Liberation Mono",monospace; font-variant-ligatures:none }
pre { white-space:pre-wrap; overflow-wrap:anywhere; font-size:14px }
.grid { display:grid; grid-template-columns:repeat(2,minmax(0,1fr)); gap:14px }
.three { grid-template-columns:repeat(3,minmax(0,1fr)) }
.stack { display:flex; flex-direction:column; gap:14px }
article, .dark { padding:16px 18px; border-radius:10px }
article { background:white; border:1px solid #c7d7e1 }
.dark { background:#102a40; color:#f3f9ff }
.dark p { color:#d5e6f2 }
.dark h2 { color:#7de2d2 }
.tag { display:block; margin-bottom:6px }
.strip { margin-top:14px; padding:13px 17px; color:#144f50; background:#d9eeeb;
         border-radius:7px; border-left:5px solid #18807d }
"""


def scene(title, label, content, css=""):
    return f"""<!doctype html><html lang="en"><meta charset="utf-8">
<style>{FIGURE_CSS}{css}</style>
<body><header><h1>{title}</h1><span>{label}</span></header>{content}
<script>document.body.dataset.height = Math.ceil(document.body.getBoundingClientRect().height)</script>
</body></html>"""


def scene_overview():
    return scene("Check a board after an edit", "HyperDRC", """
    <div class="grid three">
      <article><span class="tag">PCB Editor</span><h2>Check unsaved edits</h2>
      <p>Refill zones, then choose <b>Tools &gt; External Plugins &gt; HyperDRC</b>.</p>
      <p>The dialog lists up to 40 active findings and flags incomplete checks.</p></article>
      <article><span class="tag">Terminal</span><h2>Keep a report</h2>
      <p>Save the board and run the checker with <code>--report drc.json</code>.</p>
      <p>Read <code>complete</code>, <code>counts</code> and <code>notes</code> before reviewing individual findings.</p></article>
      <article><span class="tag">Continuous integration</span><h2>Review a revision</h2>
      <p>Upload SARIF to code scanning and preserve the checker’s exit code.</p>
      <p>Compare saved boards with <code>tools/edit_diff.py</code> to see what changed.</p></article>
    </div>
    <div class="dark" style="margin-top:14px">
      <h2>How did the command finish?</h2>
      <div class="grid">
        <p><b>0</b> &nbsp; Complete with no counted violations.</p>
        <p><b>3</b> &nbsp; Incomplete with no counted violations. Read the notes.</p>
        <p><b>2</b> &nbsp; Violations found. Check completeness too.</p>
        <p><b>5</b> &nbsp; Violations found with <code>--exit-code-violations</code>.</p>
        <p><b>1</b> &nbsp; Input, output or processing error.</p>
        <p><b>64</b> &nbsp; Invalid arguments or protected report target.</p>
      </div>
    </div>
    <div class="strip">Only selected findings count. With a baseline, only new ones count. Run KiCad’s full DRC before release.</div>
    """, ".dark .grid { gap:8px } .dark p { margin:0; font-size:15px } .dark b { color:#fff }")


def scene_plugin(dialogs):
    css = """
    .grid { grid-template-columns: 31% minmax(0,1fr); gap:18px }
    .dark h2 { margin-top:18px }
    .dark h2:first-child { margin-top:0 }
    .dark p { font-size:15px }
    .label { font-size:15px; font-weight:700; margin-bottom:5px }
    article { padding:0; box-shadow:0 3px 8px #18384b12 }
    .title { background:#e2ebf1; font-weight:700; padding:5px 13px; font-size:14px; border-radius:9px 9px 0 0 }
    .message { display:flex; align-items:flex-start; gap:12px; padding:12px }
    .icon, .ok { color:white; background:#225fba; font-weight:700; text-align:center; flex-shrink:0 }
    .icon { width:24px; height:24px; border-radius:50% }
    .ok { border-radius:5px; font-size:14px; padding:4px 17px; margin-left:auto; align-self:flex-end }
    pre { font-size:14px; line-height:1.42; overflow-wrap:normal }
    """
    labels = ["The gap is 0.050 mm too small", "The tracks are fixed, but a zone needs filling",
              "The check finished with no active findings"]
    boxes = "".join(f"""
        <div><div class="label">{label}</div><article><div class="title">HyperDRC</div>
        <div class="message"><span class="icon">i</span><pre>{html.escape(message)}</pre>
        <span class="ok">OK</span></div></article></div>""" for label, message in zip(labels, dialogs))
    return scene("Run HyperDRC in the PCB Editor", "Illustrated dialogs · three runs", f"""
    <div class="grid">
      <div class="dark">
        <h2>1 &nbsp; Install</h2>
        <p>Choose <b>Tools &gt; External Plugins &gt; Open Plugin Directory</b>. Place the archive’s
        <code>hyperdrc</code> folder inside.</p>
        <h2>2 &nbsp; Refresh</h2>
        <p>Choose <b>Refresh Plugins</b> in the same menu. Look for <b>HyperDRC</b>.</p>
        <h2>3 &nbsp; Check</h2>
        <p>Refill zones with <b>B</b>. Choose <b>Tools &gt; External Plugins &gt; HyperDRC</b>
        or use its toolbar button.</p>
        <h2>4 &nbsp; Review</h2>
        <p>Read the first line before the count. Select <b>OK</b> to return to the board.
        Save and use the CLI to keep a report.</p>
      </div>
      <div class="stack">{boxes}</div>
    </div>""", css)


def scene_cli(initial, repeated, partial, report, verbose):
    def terminal(args, result, excerpt=False):
        stdout = result.stdout.rstrip()
        if excerpt:
            prefix, sep, _ = stdout.partition("not checked (not selected):")
            if not sep:
                raise ValueError(f"Unexpected --only output: {stdout}")
            stdout = prefix + sep + " …"
        return (f'<pre><b>$ hyperdrc --input board.kicad_pcb {args}</b>\n'
                f'{html.escape(result.stderr + stdout)}\n<b>$ echo $?</b>\n'
                f'<strong>{result.returncode}</strong></pre>')

    omitted = len(report["checks"]["not_checked"])
    selected = len(report["checks"]["checked"])
    return scene("Read the exit code after each run", "Captured CLI output · two tracks", f"""
      <div class="grid">
        <div class="dark"><h2>Unfilled zone · timings in ms</h2>
          {terminal('-v --report zone.json', verbose)}</div>
        <div class="stack">
          <div class="dark"><h2>Save the original error</h2>
            {terminal('--report base.json', initial)}</div>
          <div class="dark"><h2>Check the same board against itself</h2>
            {terminal('--baseline base.json', repeated)}</div>
          <div class="dark"><h2>Move the tracks apart and limit the checks</h2>
            {terminal('--only clearance,shorting_items --report part.json', partial, True)}
          </div>
          <p>Here <code>part.json</code> lists {selected} selected types and {omitted} omitted ones.
             The long list is abbreviated above. Run again without <code>--only</code> for a full check.</p>
        </div>
      </div>""", """
      pre { font-size:13px; line-height:1.25 }
      .stack { justify-content:space-between }
      .dark { padding:14px 16px }
      pre b { color:#a0d4ff }
      pre strong { color:#ffd894 }
      h2 { font-size:17px }
      """)


def scene_map(uri, report):
    # The unrotated page-size-mode 2 plot starts at the top left of Edge.Cuts.
    # Measure in its own mm viewBox so letterboxing never changes a location.
    pins = [
        ("clearance", [124.68, 103.98], "J3 pads A5 and B7", ("J3 pad A5", "J3 pad B7"), -1.7, -3.2),
        ("clearance", [127.91, 105.26625], "GND track and U3 pad 2", ("track GND", "U3 pad 2"), 2, 3.2),
        ("annular_width", [143.23, 94.82], "J2 pad 1 (+BATT)", ("J2 pad 1 +BATT",), -3, 2.8),
        ("courtyards_overlap", [172.237509, 95.924113], "H2 and J2 on F.CrtYd", ("footprint H2", "footprint J2"), -2.8, 3),
        ("copper_edge_clearance", [160.16, 116.41], "J1 pad 12 and edge", ("J1 pad 12", "edge ("), -2.4, -4.7),
    ]
    markers, legend = [], []
    for i, (kind, pos, label, items, dx, dy) in enumerate(pins, 1):
        v = next((v for v in report["violations"] if v["type"] == kind and v["pos"] == pos
                  and all(item in v["description"] for item in items)), None)
        if not v or v["severity"] != "error":
            raise ValueError(f"Check the Feather demo and report for {kind} at {pos}")
        x, y = v["pos"]
        markers.append(f"""<g transform="translate({x - 119.10:.6f} {y - 93.55:.6f})">
          <path d="M0 0 L{dx} {dy}" stroke="#082039" stroke-width=".34"/>
          <path d="M0 0 L{dx} {dy}" stroke="white" stroke-width=".15"/>
          <circle r=".32" fill="#00afca" stroke="white" stroke-width=".12"/>
          <circle cx="{dx}" cy="{dy}" r="1.03" fill="#064875" stroke="white" stroke-width=".14"/>
          <text x="{dx}" y="{dy + .4}" font-size="1.18" font-weight="800" text-anchor="middle" fill="white">{i}</text>
        </g>""")
        measure = (f'{v["actual"]:.3f} &lt; {v["required"]:.3f} mm' if kind != "courtyards_overlap"
                   else "Front courtyards overlap")
        legend.append(f"""<article><h2><b>{i}</b> {label}</h2><code>{kind}</code>
            <p>({x:.3f}, {y:.3f})</p><p>{measure}</p></article>""")
    return scene("Find five errors on RoyalBlue54L Feather", "KiCad 10.0.9 demo · x, y in mm", f"""
      <svg viewBox="-1 -1 60.42 24.86" width="100%" height="362">
        <image width="58.42" height="22.86" href="{uri}"/>{''.join(markers)}
      </svg>
      <div class="grid">{''.join(legend)}</div>""", """
      svg { display:block; background:#11263b; border-radius:8px; margin:0 0 12px }
      .grid { grid-template-columns:repeat(5,1fr); gap:8px }
      article { padding:12px 9px }
      h2 { font-size:14px; min-height:36px; margin:0 }
      b { background:#064875; color:white; display:inline-block; text-align:center;
          width:19px; line-height:19px; border-radius:50% }
      code { font-weight:700; color:#146a70; font-size:12px }
      p, p+p { font-size:14px; margin-top:2px; font-variant-numeric:tabular-nums }
      """)


def scene_creepage():
    return scene("Which surface does the path follow?", "Creepage · section 5a", """
    <div class="grid">
      <article><h2>Physical model · default</h2>
      <p>Cross-section through one board edge</p>
      <svg viewBox="0 0 450 175" width="100%">
        <rect x="22" y="55" width="340" height="66" fill="#d4ece5" stroke="#146a70" />
        <text x="192" y="93" text-anchor="middle" fill="#185755">Board material</text>
        <rect x="45" y="44" width="52" height="11" fill="#b43637"/>
        <rect x="158" y="44" width="62" height="11" fill="#c08020"/>
        <rect x="176" y="121" width="52" height="11" fill="#2458ab"/>
        <path d="M97 55 H158 M220 55 H362 V121 H228" fill="none" stroke="#0a6957" stroke-width="4"/>
        <path d="M158 55 H220" stroke="#0a6957" stroke-dasharray="5 4" stroke-width="3"/>
        <g fill="#132e46" font-size="15" text-anchor="middle">
          <text x="71" y="33">A · F.Cu</text><text x="189" y="33">Other copper</text>
          <text x="202" y="154">B · B.Cu</text><text x="401" y="84">Board</text>
          <text x="401" y="102">edge</text>
        </g>
      </svg>
      <p>Count the gaps and the wall height. Crossing other copper adds zero distance. Inner layers are checked separately.</p>
      </article>
      <article><h2><code>--creepage-kicad</code></h2>
      <p>Top view of one copper layer</p>
      <svg viewBox="0 0 450 175" width="100%">
        <rect x="22" y="15" width="406" height="145" fill="#e1edf8" stroke="#527c9c"/>
        <rect x="49" y="61" width="60" height="42" rx="4" fill="#b43637"/>
        <rect x="340" y="61" width="60" height="42" rx="4" fill="#2458ab"/>
        <path d="M225 34 V118" stroke="#667b8b" stroke-width="14" stroke-linecap="round"/>
        <path d="M225 34 V118" stroke="#132e46" stroke-width="1.5"/>
        <path d="M109 82 H340" stroke="#b43637" stroke-width="2.5" stroke-dasharray="6 4"/>
        <path d="M215 72 L235 92 M215 92 L235 72" stroke="#a0132c" stroke-width="5"/>
        <g text-anchor="middle" fill="white" font-weight="700">
          <text x="79" y="88">A</text><text x="370" y="88">B</text>
        </g>
        <text x="161" y="70" font-size="15" text-anchor="middle" fill="#8a1832">Blocked</text>
        <text x="225" y="146" font-size="15" text-anchor="middle" fill="#132e46">Track on another net</text>
      </svg>
      <p>Check each layer separately. The direct path from A to B cannot cross the other track’s centre line.</p>
      </article>
    </div>
    <div class="strip"><b>Physical groove width X</b> &nbsp; A path can cross a slot narrower than X. Count the crossing.
    At X or wider, go around. For a V below 80°, a link up to X across the tip counts toward the path.</div>
    """)


def scene_rules():
    return scene("Where does a clearance limit come from?", "Rules · sections 4 and 4a", """
      <div class="grid three">
        <article><span class="tag">Project · .kicad_pro</span>
        <h2>Start with board setup</h2>
        <p>Check the board minimum. If several classes set clearance for the same net,
        use the highest priority. Break ties alphabetically.</p></article>
        <article><span class="tag">Custom · .kicad_dru</span>
        <h2>Check matching rules</h2>
        <p>Read the conditions in file order. A later matching minimum can replace an
        earlier one. Each assertion runs independently.</p></article>
        <article><span class="tag">Local · .kicad_pcb</span>
        <h2>Inspect the items</h2>
        <p>A pad or footprint override takes precedence over custom clearance rules.
        The board minimum still applies. A zone can raise the gap.</p></article>
      </div>
      <div class="grid" style="margin-top:14px">
        <article style="border-top:5px solid #148278">
          <h2>Confirmed exclusion</h2>
          <p>Most project exclusions need the same type, marker position to 1 nm and item IDs in KiCad’s order.</p>
          <p>Default JSON retains <code>"excluded": true</code>. Select
          <code>--severity-exclusions</code> or <code>--severity-all</code> to count it.</p>
        </article>
        <article style="border-top:5px solid #ca7a19">
          <h2>Unconfirmed exclusion</h2>
          <p>If HyperDRC cannot confirm a matching marker, the finding keeps its severity.
          Look for <code>"exclusion_unconfirmed": true</code>.</p>
          <p>Selecting exclusions without that severity makes the check incomplete.</p>
        </article>
      </div>
      """)


def scene_reports(native, sarif, kicad, text):
    # Extract actual fields instead of embedding mock JSON or a dated report.
    run = sarif["runs"][0]
    result = run["results"][0]
    rows = [
        ("json", "Default · full report",
         [("hyperdrc_version", native["hyperdrc_version"]), ("complete", native["complete"]),
          ("counts", native["counts"])],
         "Use for baselines, stage timings and edit comparisons."),
        ("sarif", "GitHub code scanning",
         [("version", sarif["version"]), ("executionSuccessful", run["invocations"][0]["executionSuccessful"]),
          ("ruleId", result["ruleId"]), ("level", result["level"])],
         "Supports a baseline. Check the invocation for completeness."),
        ("kicad-json", "KiCad JSON",
         [("kicad_version", kicad["kicad_version"]), ("coordinate_units", kicad["coordinate_units"]),
          ("type", kicad["violations"][0]["type"]), ("severity", kicad["violations"][0]["severity"])],
         "Read the exit code and stderr for incomplete checks."),
        ("kicad-report", "KiCad text", None,
         "Both KiCad formats reject --baseline and --timing."),
    ]
    cards = []
    for fmt, title, fields, hint in rows:
        snippet = ("\n".join(f"{key} = {json.dumps(value)}" for key, value in fields)
                   if fields else text[text.index("[clearance]"):].split("\n    @")[0])
        cards.append(f"""<article><span class="tag">{title}</span>
        <h2><code>--format {fmt}</code></h2><pre>{html.escape(snippet)}</pre><p>{hint}</p></article>""")
    return scene("One clearance error in four reports", "Selected values and text excerpt",
                 '<div class="grid">' + "".join(cards) + "</div>", """
      article { padding:11px 15px }
      pre { background:#102a40; color:#e4f5ff; padding:9px 12px; border-radius:6px; min-height:86px;
            font-size:13px; margin-bottom:8px }
      p { font-size:14px } h2 { font-size:17px } .tag { margin-bottom:2px; font-size:12px }
      """)


def scene_ci():
    return scene("Check the board and review the edit", "Continuous integration", """
    <div class="grid">
      <article><h2>Suggested checks</h2>
        <span class="tag">Each push · HyperDRC</span>
        <p>Check the saved board with creepage rules. Upload SARIF to GitHub code scanning.
        Preserve the checker’s exit code even if the upload succeeds.</p>
        <span class="tag">Each push · KiCad</span>
        <p>On a temporary copy, remove only creepage constraints. Keep all other rules.
        Run KiCad’s DRC to cover silkscreen and solder mask.</p>
        <span class="tag">Nightly and before release · KiCad</span>
        <p>Run a full DRC on the original project with all rules, including creepage.</p>
      </article>
      <article><h2>Compare two saved revisions</h2>
        <pre class="dark">python3 tools/edit_diff.py before/board.kicad_pcb after/board.kicad_pcb <code>--out review</code></pre>
        <p>Read <code>review/diff.json</code> alongside <code>before.json</code> and <code>after.json</code>.</p>
        <p><b>added / disappeared</b> &nbsp; Indices in the new or old report. Check whether a deleted item explains a removal.</p>
        <p><b>changed / unchanged</b> &nbsp; Matched pairs. Check for warnings that became errors.</p>
        <p><b>unpaired / errors</b> &nbsp; Investigate an incomplete or ambiguous comparison.</p>
      </article>
    </div>
    <div class="strip"><b>Keep the DRC job.</b> A successful comparison means the reports are comparable. Both can still contain errors.</div>
    """, ".tag { margin-top:15px } pre { margin:12px 0 } article p { font-size:15px }")


def build_images(chrome):
    checker = find_exe(ROOT / "build/hyperdrc", ROOT / "build/hyperdrc.exe",
                       ROOT / "build/Release/hyperdrc.exe", ROOT / "build/Release/hyperdrc")
    kicad = find_exe("kicad-cli", "/Applications/KiCad/KiCad.app/Contents/MacOS/kicad-cli")
    board = feather_demo()
    IMAGES.mkdir(exist_ok=True)
    with tempfile.TemporaryDirectory(prefix="hyperdrc-examples-") as work:
        tmp = Path(work)
        plot = board_plot(kicad, board, tmp)
        p = subprocess.run([checker, "--input", board, "--report", "-"], text=True, capture_output=True)
        if p.returncode != 2:
            raise RuntimeError(f"Expected findings on the Feather demo, got {p.returncode}\n{p.stderr}")
        figures = examples(checker, kicad, tmp) + [
            ("hyperdrc-workflow-overview", scene_overview()),
            ("board-drc-visual-map", scene_map(plot, json.loads(p.stdout))),
            ("creepage-models-comparison", scene_creepage()),
            ("rules-and-exclusions-flow", scene_rules()),
            ("ci-sarif-and-edit-diff", scene_ci()),
        ]
        for name, markup in figures:
            render(chrome, markup, IMAGES / f"{name}.png")


def slugify(text):
    plain = re.sub(r"`([^`]*)`", r"\1", text)
    plain = re.sub(r"\[([^\]]+)\]\([^)]+\)", r"\1", plain)
    plain = plain.lower().strip()
    plain = re.sub(r"[^a-z0-9\s-]", "", plain)
    plain = re.sub(r"\s+", "-", plain)
    return plain


def inline_md(text, base_dir):
    # Protect code spans before interpreting Markdown punctuation.
    placeholders = []

    def stash(html_frag):
        key = f"\x00PH{len(placeholders)}\x00"
        placeholders.append(html_frag)
        return key

    # Inline code
    def repl_code(m):
        value = m.group(1)
        # Keep short options and commands intact, including their leading dashes.
        cls = ' class="option"' if "--" in value and len(value) <= 40 else ""
        return stash(f"<code{cls}>{html.escape(value)}</code>")

    text = re.sub(r"`([^`\n]+)`", repl_code, text)

    # Images ![alt](src)
    def repl_img(m):
        alt, src = m.group(1), m.group(2)
        b64 = base64.b64encode((base_dir / src).read_bytes()).decode("ascii")
        src = f"data:image/png;base64,{b64}"
        return stash(
            f'<figure class="doc-fig"><img src="{src}" alt="{html.escape(alt)}">'
            f"<figcaption>{html.escape(alt)}</figcaption></figure>"
        )

    text = re.sub(r"!\[([^\]]*)\]\(([^)\s]+)\)", repl_img, text)

    # Links [label](href)
    def repl_link(m):
        label, href = m.group(1), m.group(2)
        if not href.startswith(("#", "https://")):
            path, anchor, fragment = href.partition("#")
            target = (base_dir / path).resolve().relative_to(ROOT)
            href = f"{REPO}/blob/main/{target.as_posix()}{anchor}{fragment}"
        return stash(f'<a href="{html.escape(href)}">{html.escape(label)}</a>')

    text = re.sub(r"\[([^\]]+)\]\(([^)\s]+)\)", repl_link, text)

    text = html.escape(text)
    text = re.sub(r"\*\*([^*]+)\*\*", r"<strong>\1</strong>", text)
    text = re.sub(r"\*([^*\n]+)\*", r"<em>\1</em>", text)

    for i, frag in reversed(list(enumerate(placeholders))):
        text = text.replace(f"\x00PH{i}\x00", frag)
    return text


def md_to_html(md_text, base_dir):
    lines = md_text.splitlines()
    out = []
    toc = []
    i = 0
    n = len(lines)

    while i < n:
        line = lines[i]
        stripped = line.strip()

        if not stripped or stripped.endswith(f"({GUIDE_PDF.name})"):
            i += 1
            continue

        # Fenced code block
        if stripped.startswith("```"):
            lang = stripped[3:].strip()
            code_lines = []
            i += 1
            while i < n and not lines[i].strip().startswith("```"):
                code_lines.append(lines[i])
                i += 1
            if i == n:
                raise ValueError(f"Unclosed code block starting with {stripped}")
            i += 1
            cls = f' class="lang-{html.escape(lang)}"' if lang else ""
            out.append(f"<pre><code{cls}>{html.escape(chr(10).join(code_lines))}</code></pre>")
            continue

        # Headings
        hm = re.match(r"^(#{1,4})\s+(.*)$", line)
        if hm:
            lvl = len(hm.group(1))
            title = hm.group(2).strip()
            sid = slugify(title)
            if lvl == 1:
                i += 1
                continue  # Rendered on cover page
            if lvl == 2 and title.lower() == "contents":
                # Skip duplicate inline GitHub TOC in the PDF (cover has TOC)
                i += 1
                while i < n and not lines[i].startswith("## "):
                    i += 1
                continue
            if lvl == 2 or (lvl == 3 and f"(#{sid})" in md_text):
                toc.append((sid, title, lvl))
            out.append(f'<h{lvl} id="{sid}">{inline_md(title, base_dir)}</h{lvl}>')
            i += 1
            continue

        # Markdown table
        if stripped.startswith("|") and i + 1 < n and re.match(r"^\|\s*:?-{2,}", lines[i + 1].strip()):
            def split_row(raw_line):
                body_row = raw_line.strip()
                if body_row.startswith("|"):
                    body_row = body_row[1:]
                if body_row.endswith("|") and not body_row.endswith("\\|"):
                    body_row = body_row[:-1]
                return [c.replace("\\|", "|").strip() for c in re.split(r"(?<!\\)\|", body_row)]
            header = split_row(stripped)
            i += 2
            rows = []
            while i < n and lines[i].strip().startswith("|"):
                rows.append(split_row(lines[i]))
                i += 1
            ths = "".join(f"<th>{inline_md(c, base_dir)}</th>" for c in header)
            trs = []
            for r in rows:
                if len(r) != len(header):
                    raise ValueError(f"Malformed table row: {r}")
                tds = "".join(f"<td>{inline_md(c, base_dir)}</td>" for c in r)
                trs.append(f"<tr>{tds}</tr>")
            out.append(f"<table><thead><tr>{ths}</tr></thead><tbody>{''.join(trs)}</tbody></table>")
            continue

        # Lists in the guide use a hanging indent. Preserve nested bullets.
        if re.match(r"^([-*]|\d+\.)\s+", line):
            tag = "ul" if line[0] in "-*" else "ol"
            marker = r"^[-*]\s+" if tag == "ul" else r"^\d+\.\s+"
            out.append(f"<{tag}>")
            while i < n and re.match(marker, lines[i]):
                item = [re.sub(marker, "", lines[i])]
                i += 1
                while i < n and lines[i].startswith("  "):
                    item.append(lines[i][2:])
                    i += 1
                content, _ = md_to_html("\n".join(item), base_dir)
                out.append(f"<li>{content}</li>")
            out.append(f"</{tag}>")
            continue

        # Standalone image paragraph
        if re.match(r"^!\[([^\]]*)\]\(([^)\s]+)\)$", stripped):
            out.append(inline_md(stripped, base_dir))
            i += 1
            continue

        # Regular paragraph
        p_lines = []
        while i < n and lines[i].strip() and not lines[i].strip().startswith(("```", "#", "|", ">")) and not re.match(r"^(\s*[-*]|\d+\.)\s+", lines[i]):
            p_lines.append(lines[i].strip())
            i += 1
        if not p_lines:
            raise ValueError(f"Unsupported Markdown at {line!r}")
        out.append(f"<p>{inline_md(' '.join(p_lines), base_dir)}</p>")

    return "\n".join(out), toc


def build_pdf(chrome):
    md_text = GUIDE_MD.read_text(encoding="utf-8")
    body_html, toc = md_to_html(md_text, DOCS)
    toc_items = "".join(f'<li class="level{level}"><a href="#{sid}">{html.escape(title)}</a></li>'
                        for sid, title, level in toc)

    pdf_html = f"""<!doctype html>
<html lang="en"><head><meta charset="utf-8"><title>HyperDRC User Guide</title><style>
@page {{
  size: A4;
  margin: 16mm 15mm;
  @top-left {{ content: "HyperDRC User Guide"; font-family: -apple-system, sans-serif; font-size: 8.5pt; color: #536983; }}
  @top-right {{ content: "KiCad 10.0.9"; font-family: -apple-system, sans-serif; font-size: 8.5pt; color: #536983; }}
  @bottom-center {{ content: "Page " counter(page) " of " counter(pages); font-family: -apple-system, sans-serif; font-size: 8.5pt; color: #536983; }}
}}
@page :first {{
  @top-left {{ content: none; }}
  @top-right {{ content: none; }}
  @bottom-center {{ content: none; }}
}}
* {{ box-sizing: border-box; }}
body {{
  font-family: -apple-system, BlinkMacSystemFont, "Segoe UI", Roboto, Helvetica, Arial, sans-serif;
  font-size: 9.8pt; line-height: 1.45; color: #1e293b; margin: 0;
}}
.cover {{
  page-break-after: always;
  display: flex; flex-direction: column; justify-content: space-between;
  min-height: 258mm; padding: 11mm 5mm 5mm;
  border-top: 8px solid #086a70;
}}
.cover-badge {{
  display: inline-block; background: #d9eeeb; color: #086a70; font-weight: 700;
  font-size: 9pt; letter-spacing: 0.08em; text-transform: uppercase;
  padding: 5px 12px; border-radius: 999px; margin-bottom: 14px;
}}
.cover h1 {{ font-size: 34pt; font-weight: 800; color: #102a40; margin: 0 0 10px; letter-spacing: -0.03em; }}
.cover-sub {{ font-size: 12.5pt; color: #475569; max-width: 155mm; line-height: 1.5; }}
.traces {{ position:absolute; width:31%; right:0; bottom:6%; }}
.toc-box {{
  position:relative;
  background: #f8fafc; border: 1px solid #cbd5e1; border-radius: 8px;
  padding: 14px 18px; margin-top: 18px;
}}
.toc-box h2 {{ font-size: 11pt; text-transform: uppercase; letter-spacing: 0.06em; color: #086a70; margin: 0 0 8px; border: none; }}
.toc-list {{ margin: 0; padding-left: 0; list-style: none; font-size: 10pt; line-height: 1.45; }}
.toc-list li {{ break-inside: avoid; margin: 0 0 2px; }}
.toc-list .level2 a {{ color:#102a40; font-weight:650; }}
.toc-list .level3 {{ padding-left: 18px; font-size: 9pt; }}
.toc-list a {{ text-decoration: none; }}
.cover-foot {{
  border-top: 1px solid #cbd5e1; padding-top: 10px; font-size: 8.5pt; color: #536983;
  display: flex; justify-content: space-between;
}}
h2 {{
  font-size: 14.5pt; font-weight: 800; color: #102a40; margin: 20px 0 8px;
  padding-bottom: 4px; border-bottom: 2px solid #e2e8f0; break-after: avoid;
}}
h3 {{ font-size: 11.5pt; font-weight: 700; color: #086a70; margin: 14px 0 6px; break-after: avoid; }}
h4 {{ font-size: 10.5pt; font-weight: 700; color: #086a70; margin: 10px 0 4px; break-after: avoid; }}
p {{ margin: 0 0 8px; orphans: 2; widows: 2; }}
li p {{ margin: 0; }}
li ul {{ margin: 4px 0; }}
p:has(+ pre), p:has(+ table) {{ break-after: avoid; }}
ul, ol {{ margin: 0 0 10px; padding-left: 18px; }}
li {{ margin-bottom: 3.5px; }}
code {{
  font-family: "SFMono-Regular", Menlo, Monaco, Consolas, monospace;
  font-variant-ligatures: none;
  font-size: 8.3pt; overflow-wrap: anywhere; background: #f1f5f9; color: #102a40; padding: 1px 4px; border-radius: 3px;
}}
pre {{
  background: #102a40; color: #e2e8f0; border-radius: 6px; padding: 9px 12px;
  white-space: pre-wrap; overflow-wrap: anywhere;
  font-size: 8pt; line-height: 1.42; margin: 8px 0 10px; break-inside: avoid;
}}
code.option {{ white-space: nowrap; }}
pre code {{ background: none; color: inherit; padding: 0; font-size: inherit; }}
pre code.lang-text {{ font-size: 7.6pt; }}
table {{
  width: 100%; border-collapse: collapse; margin: 8px 0 12px; font-size: 8.5pt;
  line-height: 1.35; break-inside: avoid;
}}
thead {{ display:table-header-group; }}
tr {{ break-inside: avoid; }}
td code {{ font-size: 8pt; overflow-wrap: normal; }}
td:first-child {{ min-width: 24mm; max-width: 79mm; }}
td:first-child code {{ white-space: nowrap; }}
td:first-child:has(code) {{ padding-right: 10px; }}
main h2[id^="2-"], main h2[id^="3-"], #read-the-result {{ break-before:page; }}
main h2[id^="2-"] + p + ol, #find-the-checker-and-troubleshoot-installation + p + table + ul li {{ break-inside:avoid; }}
th, td {{ border: 1px solid #cbd5e1; padding: 5px 7px; text-align: left; vertical-align: top; }}
th {{ background: #f1f5f9; font-weight: 700; color: #102a40; }}
.doc-fig {{
  margin: 10px 0 14px;
  border-radius: 8px; text-align: center; break-inside: avoid;
}}
.doc-fig img {{ max-width: 100%; height: auto; display: block; margin: 0 auto; border-radius: 4px; }}
.doc-fig figcaption {{ font-size: 8.3pt; color: #475569; margin-top: 6px; font-style: italic; }}
a {{ color: #086a70; text-decoration: underline; text-underline-offset: 2px; }}
* {{ print-color-adjust: exact; }}
</style></head><body>
<div class="cover">
  <div>
    <span class="cover-badge">PCB design rule checking · KiCad 10.0.9</span>
    <h1>HyperDRC User Guide</h1>
    <p class="cover-sub">Check a board from the PCB Editor or the command line.
    Read the results, compare revisions and set up checks in CI.</p>
    <div class="toc-box">
      <svg class="traces" aria-hidden="true" viewBox="0 0 140 340" fill="none" stroke-width="2.5" stroke="#97c9c7">
        <path d="M140 12 H117 L66 63 V110 L45 131 H18 M140 30 H120 L80 70 V156 L54 182 V226 L18 262
                 M140 48 H126 L95 79 V166 L68 193 V235 L36 267 V314 M140 110 H122 V206 L99 229 V281 L140 322"/>
        <g fill="#f8fafc"><circle cx="18" cy="131" r="6"/><circle cx="18" cy="262" r="6"/>
        <circle cx="36" cy="314" r="6"/><circle cx="122" cy="110" r="6"/></g>
      </svg>
      <h2>Contents</h2>
      <ul class="toc-list">{toc_items}</ul>
    </div>
  </div>
  <div class="cover-foot">
    <span>HyperDRC · AGPL-3.0-or-later · Copyright (C) 2026 Lee Farrand</span>
    <a href="{REPO}">github.com/lfarrand/hyperdrc</a>
  </div>
</div>
<main>
{body_html}
</main>
</body></html>"""
    render(chrome, pdf_html, GUIDE_PDF)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    mode = parser.add_mutually_exclusive_group()
    mode.add_argument("--images-only", action="store_true")
    mode.add_argument("--pdf-only", action="store_true")
    args = parser.parse_args()
    chrome = find_exe("google-chrome", "chromium", "chromium-browser",
                      "/Applications/Google Chrome.app/Contents/MacOS/Google Chrome")
    if not args.pdf_only:
        build_images(chrome)
    if not args.images_only:
        build_pdf(chrome)


if __name__ == "__main__":
    main()
