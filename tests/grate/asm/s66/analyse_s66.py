#!/usr/bin/env python3
"""analyse_s66.py - reduce the s66 probe CSVs to face / S,T mapping tables.

Reads results/{centers,orient,ties,scale}.csv written by probe_cube and prints:

  1. the six-direction centre samples,
  2. per-face least-squares fit of the sampled sc = 2s-1 and tc = 2t-1 against
     the input direction components,
  3. the comparison with the GL ES cube mapping and with the note 65 rows,
  4. exact and near tie resolution,
  5. scale-invariance checks.

Only the raw CSV values are used; nothing is assumed about the mapping.
"""

import csv
import os
import sys

HERE = os.path.dirname(os.path.abspath(__file__))
RES = os.path.join(HERE, "results")

FACES = ["+X", "-X", "+Y", "-Y", "+Z", "-Z"]

# GL ES 2.0 table 3.11 (identical to GL table 8.19) cube face equations, sc/tc.
SPEC = {
    "+X": ("-z", "-y"),
    "-X": ("+z", "-y"),
    "+Y": ("+x", "+z"),
    "-Y": ("+x", "-z"),
    "+Z": ("+x", "-y"),
    "-Z": ("-x", "-y"),
}

# Rows 0/1 predicted by note 65.5 for the compiler's special word, folding in
# the dominant component's sign: d=0 and d=2 leave row 1 as ry/M, d=1 writes
# -s*rz/M.  row 0 is sc on every face and is not repeated here.
NOTE65_ROW1 = {
    "+X": "+y",
    "-X": "+y",
    "+Y": "-z",
    "-Y": "+z",
    "+Z": "+y",
    "-Z": "+y",
}


def load(name):
    path = os.path.join(RES, name + ".csv")
    rows = []
    with open(path, newline="") as f:
        for row in csv.DictReader(f):
            for k in ("dx", "dy", "dz", "s_tex", "t_tex"):
                row[k] = float(row[k])
            for k in ("rep", "r", "g", "b", "a"):
                row[k] = int(row[k])
            rows.append(row)
    return rows


def solve(mat, vec):
    """Gaussian elimination with partial pivoting; mat is n x n."""
    n = len(vec)
    a = [row[:] + [vec[i]] for i, row in enumerate(mat)]
    for col in range(n):
        piv = max(range(col, n), key=lambda r: abs(a[r][col]))
        if abs(a[piv][col]) < 1e-12:
            return None
        a[col], a[piv] = a[piv], a[col]
        p = a[col][col]
        a[col] = [v / p for v in a[col]]
        for r in range(n):
            if r != col and a[r][col] != 0.0:
                f = a[r][col]
                a[r] = [x - f * y for x, y in zip(a[r], a[col])]
    return [a[i][n] for i in range(n)]


KEYS = ("dx", "dy", "dz")


def lstsq(rows, get, cols):
    """Fit y = sum(c_i * comp_i) + c0 over the given varying components.

    The dominant component is constant within one face, so it is collinear
    with the intercept and is excluded; its coefficient comes back as 0.
    """
    xs = [tuple(r[KEYS[i]] for i in cols) + (1.0,) for r in rows]
    ys = [get(r) for r in rows]
    n = len(cols) + 1
    ata = [[sum(x[i] * x[j] for x in xs) for j in range(n)] for i in range(n)]
    atb = [sum(x[i] * y for x, y in zip(xs, ys)) for i in range(n)]
    part = solve(ata, atb)
    if part is None:
        raise SystemExit("singular least-squares system")
    full = [0.0, 0.0, 0.0, part[-1]]
    for i, c in zip(cols, part[:-1]):
        full[i] = c
    return full


def residual(rows, get, coef):
    worst = 0.0
    total = 0.0
    for r in rows:
        pred = (coef[0] * r["dx"] + coef[1] * r["dy"] +
                coef[2] * r["dz"] + coef[3])
        e = abs(pred - get(r))
        worst = max(worst, e)
        total += e * e
    return worst, (total / len(rows)) ** 0.5


def fmt_coef(c):
    parts = []
    for v, name in zip(c[:3], ("x", "y", "z")):
        if abs(v) < 0.02:
            continue
        parts.append(("%+.3f*%s" % (v, name)))
    if abs(c[3]) > 0.02:
        parts.append("%+.3f" % c[3])
    return " ".join(parts) if parts else "0"


def sc(r):
    return 2.0 * r["s_tex"] - 1.0


def tc(r):
    return 2.0 * r["t_tex"] - 1.0


def main():
    ok = True
    centers = load("centers")
    orient = load("orient")
    ties = load("ties")
    scale = load("scale")

    print("== 1. six-direction centre samples ==")
    print("%-6s %-22s %-18s %-6s %s" %
          ("dir", "input", "rgba", "face", "reps"))
    for r in centers[::5]:
        group = [x for x in centers if x["case"] == r["case"]]
        uniq = len({(x["r"], x["g"], x["b"], x["a"]) for x in group})
        reps = "%d/%d identical" % (len(group), len(group)) if uniq == 1 \
            else "UNSTABLE (%d distinct)" % uniq
        print("%-6s (%5.2f,%5.2f,%5.2f)  %3d %3d %3d %3d  %-6s %s" %
              (r["case"], r["dx"], r["dy"], r["dz"], r["r"], r["g"], r["b"],
               r["a"], r["face"], reps))
        if r["face"] != r["case"]:
            print("  MISMATCH: %s sampled %s" % (r["case"], r["face"]))
            ok = False

    print()
    print("== 2. per-face S/T mapping (fit of sc=2s-1, tc=2t-1) ==")
    print("%-4s %-26s %-26s %7s %7s" %
          ("face", "sc fit", "tc fit", "max|d|", "rms"))
    fits = {}
    for f in FACES:
        rows = [r for r in orient if r["face"] == f]
        cols = [i for i in range(3) if len({r[KEYS[i]] for r in rows}) > 1]
        d = {}
        for name, get in (("sc", sc), ("tc", tc)):
            c = lstsq(rows, get, cols)
            worst, rms = residual(rows, get, c)
            d[name] = (c, worst, rms)
            print("%-4s %-26s %-26s %7.4f %7.4f" %
                  (f if name == "sc" else "", fmt_coef(c) if name == "sc" else "",
                   fmt_coef(c) if name == "tc" else "", worst, rms))
        fits[f] = d

    print()
    print("== 3. comparison with GL ES and with note 65 ==")
    print("%-4s %-22s %-12s %-10s %-12s %-10s" %
          ("face", "measured sc/tc", "ES sc/tc", "sc match",
           "note65 row0/1", "sign"))
    n_es = 0
    n_row1_neg = 0
    for f in FACES:
        cs = fits[f]["sc"][0]
        ct = fits[f]["tc"][0]
        comp = "xyz"
        # dominant component of each fit
        i_s = max(range(3), key=lambda i: abs(cs[i]))
        i_t = max(range(3), key=lambda i: abs(ct[i]))
        sc_name = "%s%s" % ("+-"[cs[i_s] < 0], comp[i_s])
        tc_name = "%s%s" % ("+-"[ct[i_t] < 0], comp[i_t])
        meas = "%s/%s" % (sc_name, tc_name)
        es = "%s/%s" % SPEC[f]
        es_ok = "yes" if meas == es else "NO"
        if es_ok == "NO":
            ok = False
        row1 = NOTE65_ROW1[f]
        row1_rel = "-tc" if row1 == flip(tc_name) else \
            ("+tc" if row1 == tc_name else "??")
        if row1_rel == "??":
            ok = False
        print("%-4s %-22s %-12s %-10s %-12s %-10s" %
              (f, meas, es, es_ok, "%s / %s" % (sc_name, row1), row1_rel))
        if measure_coef_ok(cs) is False or measure_coef_ok(ct) is False:
            ok = False
        n_es += es_ok == "yes"
        n_row1_neg += row1_rel == "-tc"
    print("measured mapping equals GL ES table 3.11 on %d/6 faces" % n_es)
    print("note65 row1 is the negation of the measured tc on %d/6 faces"
          % n_row1_neg)
    if n_es != 6 or n_row1_neg != 6:
        ok = False

    print()
    print("== 4. tie resolution ==")
    tie_rows = [r for r in ties if r["rep"] == 0]
    by_case = {}
    for r in tie_rows:
        by_case[r["case"]] = r["face"]
    exact2 = {k: v for k, v in by_case.items() if k.startswith("tie2")}
    exact3 = {k: v for k, v in by_case.items() if k.startswith("tie3")}
    near = {k: v for k, v in by_case.items() if k.startswith("near")}
    zero = by_case.get("zero")

    def dom(face):
        return FACES.index(face) // 2

    print("exact two-axis ties (|a|=|b|=1, small=0.2):")
    bad = 0
    for k in sorted(exact2):
        # small index and signs are encoded in the case name
        small = int(k.split("small=")[1].split()[0])
        f = exact2[k]
        predicted = max(i for i in range(3) if i != small)
        if dom(f) != predicted:
            bad += 1
        print("  %-26s -> %-3s dominant index %d (predicted highest non-small %d) %s"
              % (k, f, dom(f), predicted, "ok" if dom(f) == predicted else "MISMATCH"))
    print("  %d/%d follow 'highest index wins'" % (len(exact2) - bad, len(exact2)))
    if bad:
        ok = False
    print("exact three-axis ties (|x|=|y|=|z|=1):")
    for k in sorted(exact3):
        print("  %-26s -> %-3s dominant index %d" % (k, exact3[k], dom(exact3[k])))
    three_ok = all(dom(exact3[k]) == 2 for k in exact3)
    print("  all to index 2 (+Z/-Z by sign of z): %s" % ("yes" if three_ok else "NO"))
    if not three_ok:
        ok = False
    print("near ties (one tied component 0.001 larger):")
    badnear = 0
    for k in sorted(near):
        f = near[k]
        # components are in the CSV; recompute the argmax the hardware saw
        row = next(r for r in tie_rows if r["case"] == k)
        comps = (abs(row["dx"]), abs(row["dy"]), abs(row["dz"]))
        predicted = max(range(3), key=lambda i: comps[i])
        if dom(f) != predicted:
            badnear += 1
            print("  %-26s -> %-3s dominant %d, argmax %d MISMATCH"
                  % (k, f, dom(f), predicted))
    print("  %d/%d near ties follow the strict argmax" % (len(near) - badnear,
                                                          len(near)))
    if badnear:
        ok = False
    print("  zero vector -> %s (note 65 predicts +Z)" % zero)
    if zero != "+Z":
        ok = False

    print()
    print("== 5. scale invariance ==")
    for base in FACES:
        rows = [r for r in scale if r["case"].startswith(base + " scale=")]
        plus = [r for r in rows if not r["case"].endswith("scale=-1")]
        identity = {(r["face"], r["s_tex"], r["t_tex"]) for r in plus}
        neg = next(r for r in rows if r["case"].endswith("scale=-1"))
        print("%-3s 1x/0.25x/4x -> %s   -v -> %-3s s=%.4f t=%.4f"
              % (base,
                 "identical (%s s=%.4f t=%.4f)" % (rows[0]["face"],
                                                   plus[0]["s_tex"],
                                                   plus[0]["t_tex"])
                 if len(identity) == 1 else
                 "DIFFERS: %s" % sorted(identity),
                 neg["face"], neg["s_tex"], neg["t_tex"]))
        if len(identity) != 1:
            ok = False
        if neg["face"] != opposite(base):
            ok = False

    print()
    print("overall: %s" % ("PASS" if ok else "FAIL"))
    return 0 if ok else 1


def flip(name):
    return ("-" if name[0] == "+" else "+") + name[1]


def opposite(face):
    return flip(face)


def measure_coef_ok(c):
    """A fitted coefficient vector must be a unit axis direction."""
    big = max(range(3), key=lambda i: abs(c[i]))
    if abs(abs(c[big]) - 1.0) > 0.03:
        return False
    others = [abs(c[i]) for i in range(3) if i != big]
    return all(v < 0.03 for v in others) and abs(c[3]) < 0.04


if __name__ == "__main__":
    sys.exit(main())
