# Schemas

`drc.v1.json` is the schema of the report that `kicad-cli pcb drc --format json` writes. It is
a copy, without changes, of `resources/schemas/drc.v1.json` in the source of KiCad 10.0.9:

- <https://gitlab.com/kicad/code/kicad/-/blob/10.0.9/resources/schemas/drc.v1.json>
- sha256 `a05848a2455524cae573194311e12775320fd56b445bfaf6ff25a25959ece740`

KiCad's packages do not contain this file, thus the tests need a copy. The file is part of KiCad:
Copyright The KiCad Developers, GNU General Public License version 3 or later. HyperDRC's program
does not contain it.

`tests/python/test_kicad_report.py` checks HyperDRC's `kicad-json` report against it. The test also
checks that the file is this copy and that the KiCad version is the one in
`tests/kicad/expect.json`. When you move to a new KiCad version, copy the file from the new tag
and change this page.
