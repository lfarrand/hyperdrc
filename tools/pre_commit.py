#!/usr/bin/env python3
# SPDX-License-Identifier: AGPL-3.0-or-later
# Copyright (C) 2026 Lee Farrand
"""Check each board that pre-commit supplies. Keep the first failure."""
import subprocess
import sys


def main(boards):
    status = 0
    for board in boards:
        print(board, flush=True)
        try:
            code = subprocess.run(["hyperdrc", "--input", board]).returncode
        except OSError as error:
            print("Cannot start hyperdrc: %s" % error, file=sys.stderr)
            return 1
        status = status or code
    return status


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
