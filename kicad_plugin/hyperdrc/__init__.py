# SPDX-License-Identifier: AGPL-3.0-or-later
# Copyright (C) 2026 Lee Farrand
"""KiCad action plugin: check the open board with HyperDRC in one click."""
import sys


try:
    # KiCad imports pcbnew before it calls pcbnew.LoadPlugins(). An IPC
    # subprocess can also see pcbnew on its path. Registering there can
    # abort the process because it has no KiCad application.
    if sys.modules.get("pcbnew") is not None:
        import wx

        if wx.GetApp() is not None:
            from .action import HyperDrcAction

            HyperDrcAction().register()
except Exception as e:  # never break the PCB editor's plugin loading
    print("hyperdrc: plugin not loaded: %s" % e, file=sys.stderr)
