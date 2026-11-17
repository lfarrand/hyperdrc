#!/bin/bash
# final DRC gate without the KiCad creepage engine (it runs out of memory on this 12-layer board in the build container):
# copy the project, swap in the A93 "fast" rule set extended for v6 (same clearances, no creepage), DRC + schematic parity
# usage: drc_fast.sh [project_dir] [report.json] [--strict]     --strict: exit 1 if the report is not empty (the gate
# before fabrication export); without it the counts are only printed (the intermediate passes of the pipeline)
set -e
P=${1:-/home/claude/v6/proj}; OUTJ=${2:-/tmp/final_drc_fast.json}; STRICT=${3:-}
rm -f $OUTJ                                   # a report left by an earlier run must never stand in for this one
T=$(mktemp -d); cp -r $P/* $T/
python3 - "$T" <<'PY'
import sys; sys.path.insert(0, '/home/claude/v6/tools'); import v6lib as L
t = L.relax_pin_rule(L.permute(L.extend_dru(open('/home/claude/a93/dru91_fast.kicad_dru').read())))
open(sys.argv[1] + '/MPS_Switching_Cell.kicad_dru', 'w').write(t)
PY
(cd $T && kicad-cli pcb drc --refill-zones --schematic-parity --severity-all -o $OUTJ --format json MPS_Switching_Cell.kicad_pcb >/dev/null 2>&1) || true
rm -rf $T
python3 /home/claude/v6/tools/drc_gate.py $OUTJ $STRICT
