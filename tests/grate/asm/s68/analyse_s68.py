#!/usr/bin/env python3
"""analyse_s68.py - reduce the s68 probe CSVs and check the permutation algebra.

Reads results/direct.csv, results/matrix.csv, directions.tsv and (for the
Experiment D correlation) ../s67/results/varying_map.tsv.  Writes
results/comparison.csv and prints the report used by note68.md.

The composition under test: the vertex permutation Pv writes
`vdir[j] = a_dir[Pv[j]]` and the fragment permutation Pf reads
`coord[k] = vdir[Pf[k]]`, so `coord[k] = a_dir[Pv[Pf[k]]]` and the expected
effective permutation is `Pc[k] = Pv[Pf[k]]`.  The self-test checks that
identity against an explicit three-element simulation for all 36 pairs before
any CSV is read; a wrong index convention fails there rather than silently
producing a plausible-looking table.
"""

import csv
import os
import sys

HERE = os.path.dirname(os.path.abspath(__file__))
RES = os.path.join(HERE, "results")
S67 = os.path.join(HERE, "..", "s67", "results", "varying_map.tsv")

PERMS = [
    ("xyz", (0, 1, 2)),
    ("xzy", (0, 2, 1)),
    ("yxz", (1, 0, 2)),
    ("yzx", (1, 2, 0)),
    ("zxy", (2, 0, 1)),
    ("zyx", (2, 1, 0)),
]
PERM = dict(PERMS)
NAME = {v: k for k, v in PERMS}
TEXEL = 1.0 / 64.0
SENTINEL = (1.0, 10.0, 100.0)

# GL ES 2.0 table 3.11 / GL table 8.19 cube-face equations, in the uploaded-row
# frame used by the s66 pattern (data row 0 is t = 0).
SPEC = {
    "+X": ("-z", "-y"),
    "-X": ("+z", "-y"),
    "+Y": ("+x", "+z"),
    "-Y": ("+x", "-z"),
    "+Z": ("+x", "-y"),
    "-Z": ("-x", "-y"),
}


def spec_texel(face, d):
    """Predicted texel-centre (s, t) for direction d on the named face."""
    m = max(abs(v) for v in d)
    out = []
    for expr in SPEC[face]:
        sc = d["xyz".index(expr[1])] / m
        if expr[0] == "-":
            sc = -sc
        centre = (sc + 1.0) * 0.5 * 64.0 - 0.5
        out.append((round(centre) + 0.5) / 64.0)
    return out


def compose(pv, pf):
    """Effective permutation for vertex Pv followed by fragment Pf."""
    return tuple(pv[pf[k]] for k in range(3))


def simulate(pv, pf, v=SENTINEL):
    """Literal three-element simulation of the two swizzles."""
    vdir = [v[pv[j]] for j in range(3)]
    return tuple(vdir[pf[k]] for k in range(3))


def selftest():
    fails = []
    for pvn, pv in PERMS:
        for pfn, pf in PERMS:
            got = simulate(pv, pf)
            want = tuple(SENTINEL[i] for i in compose(pv, pf))
            if got != want:
                fails.append((pvn, pfn, got, want))
    # Named identities that would catch a transposed composition.
    ident = PERM["xyz"]
    checks = [
        ("xyz+zyx = zyx", compose(ident, PERM["zyx"]), PERM["zyx"]),
        ("zyx+xyz = zyx", compose(PERM["zyx"], ident), PERM["zyx"]),
        ("zyx+zyx = xyz", compose(PERM["zyx"], PERM["zyx"]), ident),
        ("zxy+yzx = xyz", compose(PERM["zxy"], PERM["yzx"]), ident),
        ("yzx+zxy = xyz", compose(PERM["yzx"], PERM["zxy"]), ident),
        ("xzy+xzy = xyz", compose(PERM["xzy"], PERM["xzy"]), ident),
        ("zxy+zyx = yxz", compose(PERM["zxy"], PERM["zyx"]), PERM["yxz"]),
    ]
    for label, got, want in checks:
        if got != want:
            fails.append((label, got, want))
    # Every ordered pair must round-trip through its name.
    for pvn, pv in PERMS:
        for pfn, pf in PERMS:
            pc = compose(pv, pf)
            if PERM[NAME[pc]] != pc:
                fails.append(("roundtrip %s+%s" % (pvn, pfn), pc, None))
    return fails


def load(name):
    path = os.path.join(RES, name)
    with open(path, newline="") as f:
        return list(csv.DictReader(f))


def load_dirs():
    path = os.path.join(HERE, "directions.tsv")
    out = {}
    with open(path, newline="") as f:
        for row in csv.DictReader(f, delimiter="\t"):
            key = (row["base"], row["perm"])
            out[key] = {
                "dir_id": row["dir_id"],
                "base": row["base"],
                "perm": row["perm"],
                "x": float(row["dx"]),
                "y": float(row["dy"]),
                "z": float(row["dz"]),
            }
    return out


def classify(d, m):
    """Compare one direct sample with one varying-path sample."""
    if d["face"] == "?" or m["face"] == "?":
        return "INCONCLUSIVE", 0.0, 0.0
    ds = float(m["s_tex"]) - float(d["s_tex"])
    dt = float(m["t_tex"]) - float(d["t_tex"])
    if d["face"] != m["face"]:
        return "FACE MISMATCH", ds, dt
    if ds == 0.0 and dt == 0.0:
        return "PASS", ds, dt
    if abs(ds) <= TEXEL * 1.01 and abs(dt) <= TEXEL * 1.01:
        return "PASS-1TEXEL", ds, dt
    return "COORDINATE MISMATCH", ds, dt


def load_s67():
    if not os.path.exists(S67):
        return None
    with open(S67, newline="") as f:
        rows = list(csv.DictReader(f, delimiter="\t"))
    out = {}
    for r in rows:
        case = r["case"]
        if not case.startswith("fs_perm_"):
            continue
        out[case.split("_")[-1]] = {
            "map": r["fs_map_word"],
            "code": r["fs_code_sha"],
            "expr": r["fs_expr"],
        }
    return out


def main():
    ok = True
    fails = selftest()
    print("== permutation algebra self-test ==")
    print("compose(Pv,Pf)[k] = Pv[Pf[k]]; %d pairs + 7 named identities "
          "checked against a literal swizzle simulation" % (len(PERMS) ** 2))
    if fails:
        ok = False
        print("FAILED %d checks:" % len(fails))
        for f in fails[:12]:
            print("  %s got=%s want=%s" % f)
    else:
        print("  36/36 pair compositions and all named identities agree")

    dirs = load_dirs()
    direct_rows = load("direct.csv")
    matrix_rows = load("matrix.csv")

    direct = {}
    for r in direct_rows:
        if r["rep"] != "0":
            continue
        direct[r["dir_id"]] = r

    rep_stable = {}
    for r in direct_rows:
        k = r["dir_id"]
        sig = (r["face"], r["s_tex"], r["t_tex"])
        rep_stable.setdefault(k, set()).add(sig)
    unstable_direct = [k for k, v in rep_stable.items() if len(v) != 1]

    print("\n== Experiment A: direct-coordinate reference ==")
    print("%-12s %-18s %-22s %-4s %-8s %-8s" %
          ("dir_id", "direction", "rgba", "face", "s", "t"))
    for key in sorted(dirs):
        d = dirs[key]
        r = direct.get(d["dir_id"])
        if not r:
            print("  MISSING direct sample for %s" % d["dir_id"])
            ok = False
            continue
        print("%-12s (% .2f,% .2f,% .2f) %-22s %-4s %-8s %-8s" %
              (d["dir_id"], d["x"], d["y"], d["z"],
               " ".join([r["r"], r["g"], r["b"], r["a"]]), r["face"],
               r["s_tex"], r["t_tex"]))
    print("direct reference: %d directions, %d unstable" %
          (len(direct), len(unstable_direct)))
    if unstable_direct:
        ok = False

    # The reference must reproduce the GL ES / s66 face equations at texel
    # precision, otherwise the matrix comparison has no ground truth.
    nspec = nspecbad = 0
    for key in sorted(dirs):
        d = dirs[key]
        if d["perm"] != "xyz":
            continue
        r = direct.get(d["dir_id"])
        if not r or r["face"] not in SPEC:
            continue
        ps, pt = spec_texel(r["face"], (d["x"], d["y"], d["z"]))
        nspec += 1
        if abs(ps - float(r["s_tex"])) > 1e-6 or \
                abs(pt - float(r["t_tex"])) > 1e-6:
            nspecbad += 1
            print("  SPEC MISMATCH %s: predicted s=%.6f t=%.6f, measured "
                  "s=%s t=%s" % (d["dir_id"], ps, pt, r["s_tex"],
                                  r["t_tex"]))
    print("spec consistency (unpermuted base directions): %d/%d agree" %
          (nspec - nspecbad, nspec))
    if nspecbad or nspec != 6:
        ok = False

    print("\n== Experiment B/C: 6x6 matrix against the composed direction ==")
    print("%-4s %-4s %-4s %s" % ("Pv", "Pf", "Pc", "base -> face/s/t per base "
                                 "(D=direction id, unchanged here)"))
    comparisons = []
    matrix = {}
    for r in matrix_rows:
        matrix.setdefault((r["vs_perm"], r["fs_perm"], r["dir_id"]), {})
        matrix[(r["vs_perm"], r["fs_perm"], r["dir_id"])][r["rep"]] = r

    for pvn, pv in PERMS:
        for pfn, pf in PERMS:
            pc = compose(pv, pf)
            pcn = NAME[pc]
            line = []
            for base in ("XD", "XN", "YD", "YN", "ZD", "ZN"):
                key = (pvn, pfn, base + "_xyz")
                reps = matrix.get(key)
                if not reps or "0" not in reps:
                    line.append("%s:MISSING" % base)
                    ok = False
                    continue
                m = reps["0"]
                expect = dirs[(base, pcn)]
                d = direct.get(expect["dir_id"])
                if not d:
                    line.append("%s:NO-REF" % base)
                    ok = False
                    continue
                status, ds, dt = classify(d, m)
                if status != "PASS":
                    ok = False
                line.append("%s:%s" % (base, status))
                comparisons.append({
                    "vs_perm": pvn, "fs_perm": pfn,
                    "composed_perm": pcn, "base": base,
                    "dir_id": m["dir_id"],
                    "input": "%g,%g,%g" % (float(m["dx"]), float(m["dy"]),
                                           float(m["dz"])),
                    "effective": "%g,%g,%g" % (expect["x"], expect["y"],
                                               expect["z"]),
                    "eff_dir_id": expect["dir_id"],
                    "direct_rgba": "%s/%s/%s/%s" % (d["r"], d["g"], d["b"],
                                                    d["a"]),
                    "direct_face": d["face"], "direct_s": d["s_tex"],
                    "direct_t": d["t_tex"],
                    "matrix_rgba": "%s/%s/%s/%s" % (m["r"], m["g"], m["b"],
                                                    m["a"]),
                    "matrix_face": m["face"], "matrix_s": m["s_tex"],
                    "matrix_t": m["t_tex"],
                    "ds_texel": "%.6f" % ds, "dt_texel": "%.6f" % dt,
                    "status": status,
                    "rep_stable": "1" if (len(reps) == 2 and
                                          reps["0"]["face"] == reps["1"]["face"]
                                          and reps["0"]["s_tex"] == reps["1"]["s_tex"]
                                          and reps["0"]["t_tex"] == reps["1"]["t_tex"])
                                          else "0",
                })
            print("%-4s %-4s %-4s %s" % (pvn, pfn, pcn, "  ".join(line)))

    nstab = sum(1 for c in comparisons if c["rep_stable"] == "1")
    print("matrix rows=%d rep-stable=%d/%d" %
          (len(comparisons), nstab, len(comparisons)))
    if nstab != len(comparisons):
        ok = False

    statuses = {}
    for c in comparisons:
        statuses[c["status"]] = statuses.get(c["status"], 0) + 1
    print("status counts: %s" % ", ".join("%s=%d" % kv
                                          for kv in sorted(statuses.items())))

    bad = [c for c in comparisons if c["status"] != "PASS"]
    if bad:
        print("\n== non-PASS rows ==")
        for c in bad[:40]:
            print("  %s+%s %s expect=%s(%s) direct=%s/%s/%s vary=%s/%s/%s "
                  "ds=%s dt=%s -> %s" %
                  (c["vs_perm"], c["fs_perm"], c["base"], c["eff_dir_id"],
                   c["effective"], c["direct_face"], c["direct_s"],
                   c["direct_t"], c["matrix_face"], c["matrix_s"],
                   c["matrix_t"], c["ds_texel"], c["dt_texel"],
                   c["status"]))

    print("\n== Experiment D: correlation with the s67 chunk descriptors ==")
    s67 = load_s67()
    if s67 is None:
        print("  s67 results not found at %s; correlation skipped" % S67)
    else:
        print("%-4s %-14s %-34s %s" % ("Pf", "s67 map", "s67 fragment expr",
                                       "observed (all bases)"))
        for pfn, _ in PERMS:
            e = s67.get(pfn, {})
            obs = sorted({c["status"] for c in comparisons
                          if c["fs_perm"] == pfn})
            print("%-4s %-14s %-34s %s" % (pfn, e.get("map", "?"),
                                           e.get("expr", "?"), ",".join(obs)))
        maps = {s67[p]["map"] for p, _ in PERMS if p in s67}
        codes = {s67[p]["code"] for p, _ in PERMS if p in s67}
        print("  distinct s67 descriptor values: %d %s" % (len(maps),
                                                           sorted(maps)))
        print("  distinct s67 executable hashes: %d" % len(codes))
        if len(maps) != 6 or len(codes) != 1:
            print("  NOTE: s67 table does not show six descriptors / one hash")
            ok = False

    out = os.path.join(RES, "comparison.csv")
    cols = ["vs_perm", "fs_perm", "composed_perm", "base", "dir_id", "input",
            "effective", "eff_dir_id", "direct_rgba", "direct_face",
            "direct_s", "direct_t", "matrix_rgba", "matrix_face",
            "matrix_s", "matrix_t", "ds_texel", "dt_texel", "status",
            "rep_stable"]
    with open(out, "w", newline="") as f:
        w = csv.DictWriter(f, fieldnames=cols)
        w.writeheader()
        for c in comparisons:
            w.writerow(c)
    print("\nwrote %s (%d rows)" % (out, len(comparisons)))

    print("\noverall: %s" % ("PASS" if ok else "FAIL"))
    return 0 if ok else 1


if __name__ == "__main__":
    sys.exit(main())
