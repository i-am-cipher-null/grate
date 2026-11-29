#!/usr/bin/env python3
"""Summarise the s69 characterization results.

Reads results/results.tsv (written by tests/grate/asm_characterize.py) and
prints one row per case with the expected word, the observed words, the number
of runs and the status. Exits nonzero if any run failed, so the report cannot
claim a measurement that the hardware did not produce.
"""

import csv
import os
import sys


def load(path):
    rows = []
    with open(path) as stream:
        for row in csv.DictReader(stream, delimiter="\t"):
            rows.append(row)
    return rows


def main(argv):
    path = argv[1] if len(argv) > 1 else os.path.join(
        os.path.dirname(os.path.abspath(__file__)), "results", "results.tsv")
    rows = load(path)

    order = []
    cases = {}
    for row in rows:
        name = row["name"]
        if name not in cases:
            cases[name] = []
            order.append(name)
        cases[name].append(row)

    print("s69 MFU row-write visibility")
    print("results: %s" % path)
    print()
    print("%-30s %-12s %-28s %4s  %s"
          % ("case", "expected", "observed", "runs", "status"))
    failures = 0
    for name in order:
        runs = cases[name]
        expected = ",".join(sorted({r["expected"] for r in runs if r["expected"]}))
        observed = ",".join(sorted({r["result"] or "<none>" for r in runs}))
        bad = [r for r in runs if r["status"] != "pass"]
        failures += len(bad)
        print("%-30s %-12s %-28s %4d  %s"
              % (name, expected or "-", observed, len(runs),
                 "pass" if not bad else "FAIL(%d)" % len(bad)))

    print()
    results = set()
    for row in rows:
        if row["result"]:
            results.add(row["result"])
    print("distinct result words: %d %s"
          % (len(results), " ".join(sorted(results))))
    print("runs: %d, failed: %d" % (len(rows), failures))
    print("overall: %s" % ("PASS" if not failures else "FAIL"))
    return 0 if not failures else 1


if __name__ == "__main__":
    sys.exit(main(sys.argv))
