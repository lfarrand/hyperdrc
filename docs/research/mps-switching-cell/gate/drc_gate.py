"""Summary of a kicad-cli DRC report, and a gate on it.

usage: drc_gate.py report.json [--strict] [--ignore TYPE]...
Prints the violation counts by (severity, type), the unconnected items and the schematic-parity problems.
With --strict the exit code is 1 when anything is left (after --ignore), so a script under `set -e` stops before it
exports fabrication data from a board that failed DRC.  Without it the exit code is always 0 (a diagnostic pass)."""
import sys, json, collections


def counts(report, ignore=()):
    v = [x for x in report.get('violations', []) if x.get('type') not in ignore]
    return (collections.Counter((x.get('severity'), x.get('type')) for x in v),
            len(report.get('unconnected_items', [])), len(report.get('schematic_parity', [])))


def main(argv):
    args = argv[1:]; ignore = []
    while '--ignore' in args:
        i = args.index('--ignore')
        if i + 1 >= len(args):
            print('drc_gate: --ignore needs a violation type', file=sys.stderr); return 2
        ignore.append(args[i + 1]); del args[i:i + 2]
    strict = '--strict' in args
    paths = [a for a in args if not a.startswith('--')]
    if len(paths) != 1:
        print(__doc__, file=sys.stderr); return 2
    try:
        report = json.load(open(paths[0]))
    except (OSError, ValueError) as e:                      # no report = the check did not run: never a pass
        print('drc_gate: cannot read %s: %s' % (paths[0], e), file=sys.stderr); return 2
    v, unconnected, parity = counts(report, ignore)
    print(dict(v), 'unconnected', unconnected, 'parity', parity)
    if strict and (v or unconnected or parity):
        print('DRC GATE: FAILED - %d violation(s), %d unconnected, %d parity problem(s): nothing is exported'
              % (sum(v.values()), unconnected, parity), file=sys.stderr)
        return 1
    return 0


if __name__ == '__main__':
    sys.exit(main(sys.argv))
