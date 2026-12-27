#!/usr/bin/env python3
# SPDX-License-Identifier: AGPL-3.0-or-later
# Copyright (C) 2026 Lee Farrand
"""KiCad toolbar action. A terminal can use the same IPC environment."""
from hyperdrc.ipc_action import run_ipc_action

if __name__ == "__main__":
    raise SystemExit(run_ipc_action(toolbar=True))
