# SPDX-License-Identifier: AGPL-3.0-or-later
# Copyright (C) 2026 Lee Farrand
"""Writes a small one-sheet KiCad schematic (.kicad_sch), for boards that are compared with their
schematic: tests/kicad/make_boards.py and tools/parity_fuzz.py use it.

A symbol is a dict: "reference" and "pins" ([(number, net)]), and as wanted "value",
"footprint", "fields" ({name: text}), "filters" (footprint filters, one string with spaces),
"dnp", "in_bom" and "on_board". Each symbol has a library symbol of its own. A pin's net is the
global label at its end: a name, None for a pin with nothing on it, or NO_CONNECT for a
no-connect flag. The uuids come from the caller, so the same symbols always give the same text.
"""

NO_CONNECT = object()
GRID = 2.54                 # mm between pins
COLUMN, ROWS = 25.4, 180.0  # mm between columns of symbols, and the height of one
EFFECTS = "(effects (font (size 1.27 1.27)))"


def quote(text):
    """text as a string of KiCad's S-expression files."""
    return '"%s"' % text.replace("\\", "\\\\").replace('"', '\\"').replace("\n", "\\n")


def yes_no(value):
    return "yes" if value else "no"


def properties(symbol, x, y):
    fields = {"Reference": symbol["reference"], "Value": symbol.get("value", ""),
              "Footprint": symbol.get("footprint", ""), "Datasheet": "", "Description": ""}
    fields.update(symbol.get("fields") or {})
    return ["\t\t(property %s %s (at %g %g 0) %s)" % (quote(k), quote(v), x, y, EFFECTS) for k, v in fields.items()]


def library_symbol(name, symbol):
    flags = "(exclude_from_sim no) (in_bom yes) (on_board yes)"
    out = ["\t\t(symbol %s %s" % (quote("parity:" + name), flags)]
    texts = {"Reference": "U", "Value": name, "Footprint": "", "Datasheet": "", "Description": ""}
    if symbol.get("filters"):
        texts["ki_fp_filters"] = symbol["filters"]
    out += ["\t\t\t(property %s %s (at 0 0 0) %s)" % (quote(k), quote(v), EFFECTS) for k, v in texts.items()]
    out.append("\t\t\t(symbol %s" % quote(name + "_1_1"))
    for i, (number, _) in enumerate(symbol["pins"]):
        out.append("\t\t\t\t(pin passive line (at 0 %g 0) (length 2.54) (name \"~\" %s) (number %s %s))" % (
            -GRID * i, EFFECTS, quote(number), EFFECTS))
    return out + ["\t\t\t)", "\t\t)"]


def schematic(project, symbols, new_uuid):
    """The text of <project>.kicad_sch. new_uuid() gives the next uuid."""
    root = new_uuid()
    library, placed = [], []
    x, y = COLUMN, COLUMN
    for n, s in enumerate(symbols, 1):
        name = "S%d" % n
        library += library_symbol(name, s)
        if y + GRID * len(s["pins"]) > ROWS:
            x, y = x + COLUMN, COLUMN
        placed.append("\t(symbol (lib_id %s) (at %g %g 0) (unit 1) (exclude_from_sim no) (in_bom %s) (on_board %s) (dnp %s)"
                      " (uuid \"%s\")" % (quote("parity:" + name), x, y, yes_no(s.get("in_bom", True)),
                                         yes_no(s.get("on_board", True)), yes_no(s.get("dnp", False)), new_uuid()))
        placed += properties(s, x, y)
        placed += ["\t\t(pin %s (uuid \"%s\"))" % (quote(number), new_uuid()) for number, _ in s["pins"]]
        placed.append("\t\t(instances (project %s (path \"/%s\" (reference %s) (unit 1))))" % (
            quote(project), root, quote(s["reference"])))
        placed.append("\t)")
        for i, (_, net) in enumerate(s["pins"]):
            at = "%g %g" % (x, y + GRID * i)
            if net is NO_CONNECT:
                placed.append('\t(no_connect (at %s) (uuid "%s"))' % (at, new_uuid()))
            elif net:
                placed.append('\t(global_label %s (shape input) (at %s 180) %s (uuid "%s"))' % (
                    quote(net), at, EFFECTS, new_uuid()))
        y += GRID * (len(s["pins"]) + 2)
    return "\n".join(['(kicad_sch', '\t(version 20250114)', '\t(generator "hyperdrc")', '\t(generator_version "9.0")',
                      '\t(uuid "%s")' % root, '\t(paper "A2")', '\t(lib_symbols'] + library + ['\t)'] + placed +
                     ['\t(sheet_instances (path "/" (page "1")))', '\t(embedded_fonts no)', ')', ''])
