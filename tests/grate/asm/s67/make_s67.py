#!/usr/bin/env python3
"""Compile matched vertex/fragment pairs and record the varying interface.

For every case the script writes the two sources under shaders/, runs NVIDIA's
blob compiler on each stage separately (the CLI has no link step), stores the
unmodified dumps under words/, and extracts the fields that describe where each
GLSL varying component is supposed to go:

  VS: attribute/varying locations from the stream's symbol table, the `varying
      #NN` output slot used by the store instructions, and the output MOVs
  FS: varying symbol records (datatype, location, unknown01), the chunk
      header words, the fetch instruction (TRAM row + component slot per ipl
      lane), the cube MFU word, and the TEX words
  both: full binary and executable-word hashes

The point is to see which of those fields changes when the GLSL component
order changes and which do not, i.e. what the linker has to consume.
"""
import argparse
import hashlib
import os
import re
import subprocess

PERMS = ["xyz", "xzy", "yxz", "yzx", "zxy", "zyx"]
SIGNS = ["+++", "++-", "+-+", "+--", "-++", "-+-", "--+", "---"]

VS_TMPL = """precision mediump float;
attribute vec4 a_pos;
{decls}
void main()
{{
{body}
    gl_Position = a_pos;
}}
"""

FS_TMPL = """precision mediump float;
{decls}
uniform samplerCube tex;
void main()
{{
    gl_FragColor = textureCube(tex, {expr});
}}
"""


def vec3_of(perm, signs):
    comps = []
    for dst, src in enumerate(perm):
        comps.append(("-" if signs[dst] == "-" else "") + "vdir." + src)
    return "vec3(%s)" % ", ".join(comps)


def cases():
    """(name, vs_decls, vs_body_lines, fs_decls, fs_expr, note)."""
    out = []
    out.append(("base", "varying vec3 vdir;",
                ["    vdir = vec3(a_pos.x, a_pos.y, 1.0);"],
                "varying vec3 vdir;", "vdir", "baseline"))
    # Fragment-side permutations of one vec3 varying.
    for perm in PERMS:
        out.append(("fs_perm_" + perm, "varying vec3 vdir;",
                    ["    vdir = vec3(a_pos.x, a_pos.y, 1.0);"],
                    "varying vec3 vdir;", vec3_of(perm, "+++"),
                    "fs swizzle %s" % perm))
    # Vertex-side swizzles: same FS, different VS store order.
    for perm in PERMS:
        expr = "vec3(%s)" % ", ".join("a_pos." + c for c in perm)
        out.append(("vs_perm_" + perm, "varying vec3 vdir;",
                    ["    vdir = %s;" % expr],
                    "varying vec3 vdir;", "vdir",
                    "vs store order %s" % perm))
    # Repeated components: does the metadata track a real component map?
    out.append(("fs_xxx", "varying vec3 vdir;",
                ["    vdir = vec3(a_pos.x, a_pos.y, 1.0);"],
                "varying vec3 vdir;", "vec3(vdir.x, vdir.x, vdir.x)",
                "all three from x"))
    out.append(("fs_xxy", "varying vec3 vdir;",
                ["    vdir = vec3(a_pos.x, a_pos.y, 1.0);"],
                "varying vec3 vdir;", "vec3(vdir.x, vdir.x, vdir.y)",
                "two from x, one from y"))
    out.append(("fs_zyy", "varying vec3 vdir;",
                ["    vdir = vec3(a_pos.x, a_pos.y, 1.0);"],
                "varying vec3 vdir;", "vec3(vdir.z, vdir.y, vdir.y)",
                "one from z, two from y"))
    out.append(("fs_zzz", "varying vec3 vdir;",
                ["    vdir = vec3(a_pos.x, a_pos.y, 1.0);"],
                "varying vec3 vdir;", "vec3(vdir.z, vdir.z, vdir.z)",
                "all three from z"))
    out.append(("fs_yyy", "varying vec3 vdir;",
                ["    vdir = vec3(a_pos.x, a_pos.y, 1.0);"],
                "varying vec3 vdir;", "vec3(vdir.y, vdir.y, vdir.y)",
                "all three from y"))
    # Signs: does the metadata move with sign changes?
    for signs in SIGNS:
        out.append(("fs_sign_" + signs, "varying vec3 vdir;",
                    ["    vdir = vec3(a_pos.x, a_pos.y, 1.0);"],
                    "varying vec3 vdir;", vec3_of("xyz", signs),
                    "fs signs %s" % signs))
    # vec4 varying, .xyz / .zyx / .wzy.
    for swz in ("xyz", "zyx", "wzy"):
        out.append(("fs_v4_" + swz, "varying vec4 vdir;",
                    ["    vdir = vec4(a_pos.xy, 1.0, 1.0);"],
                    "varying vec4 vdir;", "vec3(vdir.%s)" % swz,
                    "vec4 source %s" % swz))
    # vec2 varying plus a constant third component.
    out.append(("fs_v2", "varying vec2 vdir;",
                ["    vdir = a_pos.xy;"],
                "varying vec2 vdir;", "vec3(vdir, 1.0)",
                "vec2 varying"))
    # Two varyings, both declaration orders.
    out.append(("two_ab", "varying vec3 vdir;\nvarying vec2 vcol;",
                ["    vdir = vec3(a_pos.x, a_pos.y, 1.0);",
                 "    vcol = a_pos.zw;"],
                "varying vec3 vdir;\nvarying vec2 vcol;", "vdir",
                "vdir declared first"))
    out.append(("two_ba", "varying vec3 vdir;\nvarying vec2 vcol;",
                ["    vdir = vec3(a_pos.x, a_pos.y, 1.0);",
                 "    vcol = a_pos.zw;"],
                "varying vec2 vcol;\nvarying vec3 vdir;", "vdir",
                "vcol declared first"))
    out.append(("two_use_vcol", "varying vec3 vdir;\nvarying vec2 vcol;",
                ["    vdir = vec3(a_pos.x, a_pos.y, 1.0);",
                 "    vcol = a_pos.zw;"],
                "varying vec3 vdir;\nvarying vec2 vcol;",
                "vec3(vcol, vdir.z)",
                "second varying supplies two components"))
    return out


def run(cgc, libs, args, src_path, out_path):
    env = dict(os.environ)
    env["LD_LIBRARY_PATH"] = libs + (
        ":" + env["LD_LIBRARY_PATH"] if env.get("LD_LIBRARY_PATH") else "")
    with open(out_path, "w") as f:
        p = subprocess.run([cgc] + args + [src_path], stdout=f,
                           stderr=subprocess.STDOUT, env=env)
    return p.returncode


def parse(text):
    d = {}
    words = []
    for m in re.finditer(r"^  0000[0-9a-f]{4}: ([0-9a-f]{8}) \|", text, re.M):
        words.append(int(m.group(1), 16))
    d["bin_words"] = words
    d["bin_sha"] = hashlib.sha256(
        b"".join(w.to_bytes(4, "little") for w in words)).hexdigest()
    d["bin_size"] = len(words) * 4

    code = []
    regs = {}
    for m in re.finditer(r"^GR3D: (MFU|TEX|ALU|DW)\[([0-9a-f]{3})\]: ([0-9a-f]{8})$",
                         text, re.M):
        regs.setdefault(m.group(1), []).append(int(m.group(3), 16))
        code.append(m.group(1) + m.group(2) + m.group(3))
    d["code_sha"] = hashlib.sha256("\n".join(code).encode()).hexdigest()
    d["mfu_words"] = regs.get("MFU", [])
    d["tex_words"] = regs.get("TEX", [])
    d["alu_words"] = regs.get("ALU", [])

    # Symbols: name, datatype, location, unknown01.
    d["symbols"] = []
    cur = None
    for line in text.splitlines():
        m = re.match(r"^    (\d+): (.+)$", line)
        if m:
            parts = m.group(2).split()
            if len(parts) < 2 or not parts[0].isalpha():
                continue
            cur = {"index": int(m.group(1)), "name": parts[-1],
                   "type": parts[-2], "precision": " ".join(parts[:-2])}
            d["symbols"].append(cur)
            continue
        if cur is None:
            continue
        m = re.match(r"^      (datatype|type|location|unknown01): 0x([0-9a-f]+)",
                     line)
        if m:
            cur[m.group(1)] = int(m.group(2), 16)
    d["varyings"] = [s for s in d["symbols"] if s["name"] not in
                     ("gl_FragColor", "gl_Position", "gl_FragData", "a_pos")
                     and not s["name"].startswith(("tex", "internal"))]
    named = [s for s in d["varyings"] if s["name"] == "vdir"]
    d["varying"] = named[0] if named else (d["varyings"][0]
                                           if d["varyings"] else None)
    d["sym_dump"] = ";".join(
        "%s/%s/d%x/l%x/u%x" % (s["name"], s.get("type", 0),
                               s.get("datatype", 0), s.get("location", 0),
                               s.get("unknown01", 0))
        for s in d["symbols"])

    # The varying chunk's component map sits two words before the chunk's
    # binary offset (and two before its size), i.e. right after the chunk
    # flags.  Locate the binary offset the dump prints for the chunk header.
    d["map_word"] = None
    msize = re.search(r"binary_size: (\d+)", text)
    moff = re.search(r"binary_offset: 0x([0-9a-f]+)", text)
    if msize and moff:
        size = int(msize.group(1))
        off = int(moff.group(1), 16)
        w = d["bin_words"]
        for i in range(len(w) - 2, 0, -1):
            if w[i] == size and w[i + 1] == off:
                d["map_word"] = w[i - 1]
                break

    # Cube MFU word: the one whose sfu op is rcp with register 10.
    d["cube_word"] = None
    d["fetch_word"] = None
    for i in range(0, len(d["mfu_words"]) - 1, 2):
        w0, w1 = d["mfu_words"][i], d["mfu_words"][i + 1]
        if ((w0 >> 22) & 0xf) == 1 and ((w0 >> 26) & 0x3f) == 10:
            d["cube_word"] = (w0, w1)
        elif w1:
            d["fetch_word"] = (w0, w1)

    # Fetch lanes at the corrected 64-bit boundary (note 65).
    if d["fetch_word"]:
        w1 = d["fetch_word"][1]
        d["fetch_lanes"] = [(w1 >> (7 * k)) & 0x7f for k in range(4)]
    else:
        d["fetch_lanes"] = []

    # Vertex output slot(s) used for the varying store.
    d["varying_slots"] = sorted({int(m.group(1)) for m in
                                 re.finditer(r"varying #(\d+)", text)})
    # Stream symbol table entries (name, location).
    d["stream_varyings"] = [(m.group(1), int(m.group(2), 16)) for m in
                            re.finditer(r"^    \d+: (\w+), location: (\w+)$",
                                        text, re.M)]
    d["vs_movs"] = ";".join(m.group(1).strip() for m in
                              re.finditer(r"^\s+(mov o\d[^\n]*)$", text, re.M))
    d["errors"] = int(re.search(r"(\d+) errors", text).group(1)) if \
        re.search(r"(\d+) errors", text) else -1
    d["nvrm"] = "****nvrm_init failed****" in text
    return d


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--cgc", default=os.path.expanduser("~/l4t/build/tools/cgc"))
    ap.add_argument("--libs", default=os.path.expanduser(
        "~/src/grate-exp/subprojects/Linux_for_Tegra"))
    ap.add_argument("--out", default=os.path.dirname(os.path.abspath(__file__)))
    args = ap.parse_args()

    shadir = os.path.join(args.out, "shaders")
    worddir = os.path.join(args.out, "words")
    resdir = os.path.join(args.out, "results")
    for d in (shadir, worddir, resdir):
        os.makedirs(d, exist_ok=True)

    rows = []
    for name, vdecl, vbody, fdecl, fexpr, note in cases():
        vs_src = VS_TMPL.format(decls=vdecl, body="\n".join(vbody))
        fs_src = FS_TMPL.format(decls=fdecl, expr=fexpr)
        for kind, src, flags in (("vs", vs_src, ["--vertex"]),
                                 ("fs", fs_src, ["-F"])):
            path = os.path.join(shadir, "%s.%s.glsl" % (name, kind))
            with open(path, "w") as f:
                f.write(src)
            out = os.path.join(worddir, "%s.%s.txt" % (name, kind))
            rc = run(args.cgc, args.libs, flags + ["-v", "-b"], path, out)
            if rc != 0:
                raise SystemExit("%s %s: cgc exit %d" % (name, kind, rc))
        vs = parse(open(os.path.join(worddir, name + ".vs.txt")).read())
        fs = parse(open(os.path.join(worddir, name + ".fs.txt")).read())
        var = fs["varying"] or {}
        rows.append({
            "case": name,
            "note": note,
            "fs_expr": fexpr,
            "vs_bin_sha": vs["bin_sha"],
            "fs_bin_sha": fs["bin_sha"],
            "vs_code_sha": vs["code_sha"],
            "fs_code_sha": fs["code_sha"],
            "vs_bin_words": vs["bin_size"] // 4,
            "fs_bin_words": fs["bin_size"] // 4,
            "vs_slots": " ".join(str(s) for s in vs["varying_slots"]),
            "vs_stream": ";".join("%s@%d" % (n, l)
                                  for n, l in vs["stream_varyings"]),
            "vs_movs": vs["vs_movs"],
            "fs_var_type": var.get("datatype", 0),
            "fs_var_unknown01": var.get("unknown01", 0),
            "fs_var_location": var.get("location", -1),
            "fs_map_word": "%08x" % fs["map_word"] if fs["map_word"]
                           is not None else "-",
            "fs_symbols": fs["sym_dump"],
            "fs_cube_word": "%08x %08x" % fs["cube_word"] if fs["cube_word"]
                            else "-",
            "fs_fetch_word": "%08x %08x" % fs["fetch_word"] if fs["fetch_word"]
                             else "-",
            "fs_fetch_lanes": " ".join("%02x" % v for v in fs["fetch_lanes"]),
            "fs_tex": " ".join("%08x" % w for w in fs["tex_words"] if w),
            "fs_alu": " ".join("%08x" % w for w in fs["alu_words"] if w),
            "fs_header": " ".join("%08x" % w for w in fs["bin_words"][:8]),
            "errors": vs["errors"] + fs["errors"],
        })

    fields = list(rows[0].keys())
    tsv = os.path.join(resdir, "varying_map.tsv")
    with open(tsv, "w") as f:
        f.write("\t".join(fields) + "\n")
        for r in rows:
            f.write("\t".join(str(r[k]) for k in fields) + "\n")
    print("wrote %s (%d cases)" % (tsv, len(rows)))
    for r in rows:
        print("%-16s %-28s slots=%-3s fs_var=%08x/%08x loc=%d cube=%s lanes=%s"
              % (r["case"], r["fs_expr"][:28], r["vs_slots"],
                 r["fs_var_type"], r["fs_var_unknown01"],
                 r["fs_var_location"], r["fs_cube_word"], r["fs_fetch_lanes"]))


if __name__ == "__main__":
    main()
