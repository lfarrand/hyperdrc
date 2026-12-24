# SPDX-License-Identifier: AGPL-3.0-or-later
# Copyright (C) 2026 Lee Farrand
"""A KiCad DRC report for the command-line test doubles."""
import os


def kicad_report(board, **fields):
    return {"$schema": "https://schemas.kicad.org/drc.v1.json",
            "source": os.path.basename(board), "date": "2026-12-24T00:00:00",
            "kicad_version": "10.0.9", "coordinate_units": "mm",
            "included_severities": ["error", "warning", "exclusion"], "ignored_checks": [],
            "violations": [], "unconnected_items": [], "schematic_parity": [], **fields}
