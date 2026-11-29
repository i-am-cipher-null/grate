#!/usr/bin/env python3
"""make_s68.py - write the s68 shader pairs and the direction test set.

Six vertex permutations x six fragment permutations of one `varying vec3`, all
with the identical declaration, plus the direct-uniform reference pair used for
Experiment A.  The swizzle string is the permutation itself: for permutation p,
the vertex writes `vdir[j] = a_dir[p[j]]` and the fragment reads
`coord[k] = vdir[p[k]]`, so a vertex permutation Pv and a fragment permutation
Pf compose to `Pc[k] = Pv[Pf[k]]`.  analyse_s68.py computes that composition and
checks it against an explicit simulation for all 36 pairs.

Writes, relative to this directory:

  shaders/vs_<perm>.vert     vertex shader for each permutation
  shaders/fs_<perm>.frag     fragment shader for each permutation
  shaders/direct.vert        reference vertex shader (a_pos only)
  shaders/direct.frag        reference fragment shader (uniform u_dir)
  shaders/manifest.tsv       role, perm, file, sha256
  directions.tsv             dir_id, base, perm, dx, dy, dz
"""

import hashlib
import os

HERE = os.path.dirname(os.path.abspath(__file__))
SHADERS = os.path.join(HERE, "shaders")

# name -> output-index-to-input-index array
PERMS = [
    ("xyz", (0, 1, 2)),
    ("xzy", (0, 2, 1)),
    ("yxz", (1, 0, 2)),
    ("yzx", (1, 2, 0)),
    ("zxy", (2, 0, 1)),
    ("zyx", (2, 1, 0)),
]

# Asymmetric directions, no zero component, no equal magnitudes, no axis
# boundary: one base per face direction, each permuted through all six orders.
BASES = [
    ("XD", 1.00, 0.31, -0.57),
    ("XN", -1.00, -0.31, 0.57),
    ("YD", 0.42, 1.00, -0.29),
    ("YN", -0.42, -1.00, 0.29),
    ("ZD", 0.23, -0.47, 1.00),
    ("ZN", -0.23, 0.47, -1.00),
]

VS = """attribute vec2 a_pos;
attribute vec3 a_dir;
varying vec3 vdir;
void main()
{
    gl_Position = vec4(a_pos, 0.0, 1.0);
    vdir = a_dir.%s;
}
"""

FS = """precision highp float;
varying vec3 vdir;
uniform samplerCube u_cube;
void main()
{
    gl_FragColor = textureCube(u_cube, vdir.%s);
}
"""

VS_DIRECT = """attribute vec2 a_pos;
void main()
{
    gl_Position = vec4(a_pos, 0.0, 1.0);
}
"""

FS_DIRECT = """precision highp float;
uniform vec3 u_dir;
uniform samplerCube u_cube;
void main()
{
    gl_FragColor = textureCube(u_cube, u_dir);
}
"""


def write(rel, text):
    path = os.path.join(HERE, rel)
    os.makedirs(os.path.dirname(path), exist_ok=True)
    with open(path, "w") as f:
        f.write(text)
    return hashlib.sha256(text.encode()).hexdigest()


def main():
    manifest = ["role\tperm\tfile\tsha256"]

    for perm, idx in PERMS:
        h = write("shaders/vs_%s.vert" % perm, VS % perm)
        manifest.append("vertex\t%s\tshaders/vs_%s.vert\t%s" % (perm, perm, h))
        h = write("shaders/fs_%s.frag" % perm, FS % perm)
        manifest.append("fragment\t%s\tshaders/fs_%s.frag\t%s" % (perm, perm, h))

    h = write("shaders/direct.vert", VS_DIRECT)
    manifest.append("vertex\tdirect\tshaders/direct.vert\t%s" % h)
    h = write("shaders/direct.frag", FS_DIRECT)
    manifest.append("fragment\tdirect\tshaders/direct.frag\t%s" % h)

    with open(os.path.join(HERE, "shaders", "manifest.tsv"), "w") as f:
        f.write("\n".join(manifest) + "\n")

    rows = ["dir_id\tbase\tperm\tdx\tdy\tdz"]
    for perm, idx in PERMS:
        # idx is output-index-to-input-index: permuted[j] = base[idx[j]]
        for name, bx, by, bz in BASES:
            v = [bx, by, bz]
            p = [v[idx[0]], v[idx[1]], v[idx[2]]]
            rows.append("%s_%s\t%s\t%s\t%.6f\t%.6f\t%.6f" %
                        (name, perm, name, perm, p[0], p[1], p[2]))

    with open(os.path.join(HERE, "directions.tsv"), "w") as f:
        f.write("\n".join(rows) + "\n")

    print("wrote %d shader variants + direct pair, %d directions" %
          (2 * len(PERMS), len(rows) - 1))


if __name__ == "__main__":
    main()
