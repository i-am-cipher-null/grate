#!/usr/bin/env python3
"""Summarise the s67 compiler/linker study and the WP B/C traces.

Reads results/varying_map.tsv (make_s67.py) and results/tex_words.tsv
(trace_s67.sh); prints the mapping table, the fields that change between cases,
and the checks that back the note's conclusions.
"""
import csv
import os
import sys

HERE = os.path.dirname(os.path.abspath(__file__))
RES = os.path.join(HERE, "results")


def load(name):
    path = os.path.join(RES, name)
    with open(path, newline="") as f:
        return list(csv.DictReader(f, delimiter="\t"))


def main():
    rows = load("varying_map.tsv")
    ok = True

    perms = [r for r in rows if r["case"].startswith("fs_perm_")]
    print("== WP A: fragment permutations of one vec3 varying ==")
    print("%-16s %-34s %-10s %-14s %s" %
          ("case", "fragment expression", "map word", "code sha", "vs store"))
    for r in perms:
        print("%-16s %-34s %-10s %-14s %s" %
              (r["case"], r["fs_expr"], r["fs_map_word"],
               r["fs_code_sha"][:12], r["vs_movs"].split(";")[-1]))
    codes = {r["fs_code_sha"] for r in perms}
    maps = {r["fs_map_word"] for r in perms}
    print("\nexecutable-word hashes over the six permutations: %d distinct" % len(codes))
    print("chunk descriptor values over the six permutations:   %d distinct" % len(maps))
    if len(codes) != 1 or len(maps) != 6:
        ok = False

    print("\n== WP A: vertex store order is independent of the fragment order ==")
    vs = [r for r in rows if r["case"].startswith("vs_perm_")]
    print("vs_perm code hashes: %d distinct fragment hashes, %d distinct maps"
          % (len({r["fs_code_sha"] for r in vs}),
             len({r["fs_map_word"] for r in vs})))
    print("vs_perm store instructions:")
    for r in vs:
        print("  %-16s %-40s fsmap=%s" %
              (r["case"], r["vs_movs"].split(";")[-1], r["fs_map_word"]))
    if len({r["fs_code_sha"] for r in vs}) != 1 or \
            len({r["fs_map_word"] for r in vs}) != 1:
        ok = False

    print("\n== WP A: repeated components, vec4, vec2, two varyings ==")
    for r in rows:
        if r["case"].startswith(("fs_xxx", "fs_xxy", "fs_zyy", "fs_zzz",
                                 "fs_yyy", "fs_v4_", "fs_v2", "two_")):
            print("  %-16s %-32s map=%-10s vslots=%-6s code=%s" %
                  (r["case"], r["fs_expr"], r["fs_map_word"], r["vs_slots"],
                   r["fs_code_sha"][:12]))

    print("\n== WP A: sign masks ==")
    for r in rows:
        if r["case"].startswith("fs_sign_"):
            print("  %-16s %-34s map=%-10s lanes=%-12s code=%s" %
                  (r["case"], r["fs_expr"], r["fs_map_word"],
                   r["fs_fetch_lanes"], r["fs_code_sha"][:12]))

    print("\n== WP A: fields that never move ==")
    print("  geometry words: cube=%s  tex=%s" %
          ({r["fs_cube_word"] for r in rows},
           {r["fs_tex"] for r in rows}))
    print("  varying symbol location: %s  datatype: %s" %
          ({r["fs_var_location"] for r in rows},
           {r["fs_var_type"] for r in rows}))

    print("\n== WP B/C: cube-sampling instruction sequence ==")
    for name in ("seq_v_xyz_+++.txt", "seq_u_xyz_+++.txt"):
        path = os.path.join(RES, name)
        text = open(path).read()
        mfu = [ln for ln in text.splitlines() if ln.startswith("MFU :")]
        tex = [ln for ln in text.splitlines() if ln.startswith("TEX :")]
        alu = [ln for ln in text.splitlines() if ln.startswith("ALU :")]
        print("  %-18s MFU=%d TEX=%d ALU=%d" % (name, len(mfu), len(tex),
                                                len(alu)))
        idx = [i for i, ln in enumerate(text.splitlines())
               if "28689402" in ln]
        print("    cube-word line(s): %s" % idx)

    print("\n== WP C: TEX words across targets ==")
    tex = load("tex_words.tsv")
    for r in tex:
        print("  %-18s tex0=%-9s tex1=%-9s %s" %
              (r["shader"], r["tex0"], r["tex1"], r["note"]))
    print("  0x400 = bit 10 only (enable); 0x430/0x431 add bits 4,5"
          " (coordinate/destination register select) and sampler 1")

    print("\noverall: %s" % ("PASS" if ok else "FAIL"))
    return 0 if ok else 1


if __name__ == "__main__":
    sys.exit(main())
