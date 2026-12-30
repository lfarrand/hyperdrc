# SPDX-License-Identifier: AGPL-3.0-or-later
# Copyright (C) 2026 Lee Farrand
"""KiCad action plugin: check the open board with HyperDRC in one click."""
try:
    from . import action

    # The archive checks import this package outside the PCB editor.
    if hasattr(action, "HyperDrcAction"):
        action.HyperDrcAction().register()
except Exception as e:  # never break the PCB editor's plugin loading
    import sys

    print("hyperdrc: plugin not loaded: %s" % e, file=sys.stderr)
