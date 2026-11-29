# 68. The complete GLES varying path composes the vertex and fragment permutations exactly, for all 36 pairs

End-to-end GLES 2.0 probe on the NVIDIA blob runtime of a Toshiba AC100 (Tegra
20).  Note 67 compiled matched vertex/fragment pairs with `cgc` and could only
see the per-stage output; this note closes the loop on the hardware and asks
whether the *linked* pipeline samples the cube direction that the two GLSL
swizzles compose to.

Headline results:

- **Measured:** all 36 vertex/fragment permutation pairs sample the direction
  predicted by `Pc[k] = Pv[Pf[k]]`.  Every one of the 216 (pair, base direction)
  comparisons is **bit-identical** to the direct-uniform reference: same RGBA,
  same face, same `s`, same `t`.  216/216 PASS, no 1-texel cases, no mismatches.
- **Measured:** the composition is genuinely two-sided, not one stage winning:
  `zyx+xyz` behaves as `zyx` while `xyz+zyx` also behaves as `zyx`, but
  `zyx+yzx` gives `yxz` and `yzx+zyx` gives `xzy` — the two orders differ, as
  the composition predicts.
- **Measured:** the direct reference reproduces the s66 / GL ES table 3.11
  mapping on all six base directions at texel precision (0 mismatches).
- **Measured:** no instability.  Two repetitions of every sample are identical
  (216/216 stable, 36/36 direct directions stable) and `glGetError` stays 0.
- **Unresolved:** which physical TRAM row or component slot any of this lands
  in.  GLES reports the sampled texel, not the fetch.  Nothing here shows
  whether the s67 chunk descriptor is what the runtime uses (68.5).

## 68.1 What was run

| item | value |
|:--|:--|
| host | `kusma-ac100-blob`, Toshiba AC100 / Dynabook AZ, `uname -n` as recorded |
| SoC | Tegra 20 (`Hardware : Toshiba AC100 / Dynabook AZ`) |
| kernel | `3.1.10-6-ac100` |
| driver | `nvidia-tegra 16.3-0ubuntu2` (2013-07-18 libraries) |
| EGL | `EGL_VERSION = 1.4`, `EGL_VENDOR = NVIDIA` |
| GL | `GL_VENDOR = NVIDIA Corporation`, `GL_RENDERER = NVIDIA Tegra`, `GL_VERSION = OpenGL ES 2.0 14.01002`, `GLSL 1.00` |
| cube limit | `GL_MAX_CUBE_MAP_TEXTURE_SIZE = 2048` |
| surface | EGL pbuffer 64x64 RGBA8, one full-screen `GL_TRIANGLE_STRIP` |
| display | `DISPLAY=:0` (the live X session with `tegra_drv.so`); no Xvfb |

Runtime conditions, same as s66: the probe links only against
`/usr/lib/nvidia-tegra` with `-Wl,-rpath,/usr/lib/nvidia-tegra`, `results/ldd.txt`
resolves `libEGL.so.1` and `libGLESv2.so.2` there, and `run_s68.sh` aborts if any
Mesa path appears.  The user ACLs in force (`/dev/nvmap`, `/dev/nvhost-ctrl`,
`/dev/nvhost-gr3d`, `/dev/nvhost-gr2d` all show `user:freebuff:rw-`) are in
`results/environment.txt`.  Each run prints
`NvRmPrivGetChipIdStub: Could not read Tegra chip id/rev` /
`Expected on kernels without Tegra3 support, using Tegra2`; this is the known
benign warning from s66 and was present in every run here.

Identification lines from `results/direct.log` and `results/matrix.log` are the
table above; both logs also print `EGL_VERSION`/`EGL_VENDOR` and the GL strings
before any measurement.

## 68.2 Probe design

`make_s68.py` writes 6 vertex and 6 fragment variants plus the reference pair;
`probe_perm.c` compiles the 12 shaders once, links all 36 combinations, and
samples them.  The shaders are exactly the task's structure:

```glsl
/* vertex, permutation <Pv> */          /* fragment, permutation <Pf> */
attribute vec2 a_pos;                    precision highp float;
attribute vec3 a_dir;                    varying vec3 vdir;
varying vec3 vdir;                       uniform samplerCube u_cube;
void main() {                            void main() {
    gl_Position = vec4(a_pos, 0.0, 1.0);     gl_FragColor =
    vdir = a_dir.<Pv>;                           textureCube(u_cube, vdir.<Pf>);
}                                        }
```

The swizzle string is the permutation itself, so `vdir[j] = a_dir[Pv[j]]` and
`coord[k] = vdir[Pf[k]]`.  `vdir` is declared `varying vec3` identically in both
stages of every pair, `a_dir` is a live vertex attribute (not a constant), and
the same direction is uploaded for all four vertices, so the varying is driven
by the attribute path while remaining constant across the rendered pixels.

The reference pair replaces `a_dir`/`vdir` with `uniform vec3 u_dir` and samples
`textureCube(u_cube, u_dir)`.

Texture: the s66 pattern cube unchanged — 64x64 faces, level 0, `NEAREST`,
`CLAMP_TO_EDGE`, `R` = face id (25/50/75/100/125/150 for `+X..-Z`), `G` = column
ramp, `B` = row ramp, data row 0 = `t = 0`.  The probe copies s66's `ramp`,
`decode_index` and `texel_centre` verbatim; `s_tex`/`t_tex` in the CSVs are
texel centres, not angles.  A completeness probe samples `(0,0,1)` through the
reference program before any case and aborts unless it hits `+Z`
(`px=125 130 130 255 face=+Z`).

Directions (`directions.tsv`, 36 rows = 6 base vectors x 6 permutations).  The
base vectors are asymmetric in both magnitude and sign, and each has three
distinct component magnitudes, so no permutation can produce a tie and every
permuted vector is distinguishable:

| base | vector |
|:--|:--|
| `XD` | `(1.00, 0.31, -0.57)` |
| `XN` | `(-1.00, -0.31, 0.57)` |
| `YD` | `(0.42, 1.00, -0.29)` |
| `YN` | `(-0.42, -1.00, 0.29)` |
| `ZD` | `(0.23, -0.47, 1.00)` |
| `ZN` | `(-0.23, 0.47, -1.00)` |

Every pair samples all six base vectors (the same `a_dir` value for all four
vertices); the direct reference samples all 36 permuted vectors.  Two
repetitions per sample.

Per-program checks (`results/programs_matrix.csv`): 6/6 vertex compiles OK, 6/6
fragment compiles OK, 36/36 links OK, `a_pos` and `a_dir` active in all 36
programs (`a_dir=-1` only for the reference program, which has no attribute),
`u_cube` present and set to unit 0, `gl_errors=0` in every row.  Compile and
link logs are in `results/logs/` (51 files: 6 `vs_*`, 6 `fs_*`, `vs_direct`,
`fs_direct`, 36 `link_*`, `link_direct_direct`).

## 68.3 Experiment A: direct-coordinate reference

All 36 direction samples (`results/direct.csv`); two reps each, identical.

| direction | vector | RGBA | face | `s` | `t` |
|:--|:--|:--|:--|--:|--:|
| `XD_xyz` | (1.000000, 0.310000, -0.570000) | `25 202 89 255` | +X | 0.789062 | 0.351562 |
| `XD_xzy` | (1.000000, -0.570000, 0.310000) | `25 89 202 255` | +X | 0.351562 | 0.789062 |
| `XD_yxz` | (0.310000, 1.000000, -0.570000) | `75 166 53 255` | +Y | 0.648438 | 0.210938 |
| `XD_yzx` | (0.310000, -0.570000, 1.000000) | `125 166 202 255` | +Z | 0.648438 | 0.789062 |
| `XD_zxy` | (-0.570000, 1.000000, 0.310000) | `75 53 166 255` | +Y | 0.210938 | 0.648438 |
| `XD_zyx` | (-0.570000, 0.310000, 1.000000) | `125 53 89 255` | +Z | 0.210938 | 0.351562 |
| `XN_xyz` | (-1.000000, -0.310000, 0.570000) | `50 202 166 255` | -X | 0.789062 | 0.648438 |
| `XN_xzy` | (-1.000000, 0.570000, -0.310000) | `50 89 53 255` | -X | 0.351562 | 0.210938 |
| `XN_yxz` | (-0.310000, -1.000000, 0.570000) | `100 89 53 255` | -Y | 0.351562 | 0.210938 |
| `XN_yzx` | (-0.310000, 0.570000, -1.000000) | `150 166 53 255` | -Z | 0.648438 | 0.210938 |
| `XN_zxy` | (0.570000, -1.000000, -0.310000) | `100 202 166 255` | -Y | 0.789062 | 0.648438 |
| `XN_zyx` | (0.570000, -0.310000, -1.000000) | `150 53 166 255` | -Z | 0.210938 | 0.648438 |
| `YD_xyz` | (0.420000, 1.000000, -0.290000) | `75 182 89 255` | +Y | 0.710938 | 0.351562 |
| `YD_xzy` | (0.420000, -0.290000, 1.000000) | `125 182 166 255` | +Z | 0.710938 | 0.648438 |
| `YD_yxz` | (1.000000, 0.420000, -0.290000) | `25 166 73 255` | +X | 0.648438 | 0.289062 |
| `YD_yzx` | (1.000000, -0.290000, 0.420000) | `25 73 166 255` | +X | 0.289062 | 0.648438 |
| `YD_zxy` | (-0.290000, 0.420000, 1.000000) | `125 89 73 255` | +Z | 0.351562 | 0.289062 |
| `YD_zyx` | (-0.290000, 1.000000, 0.420000) | `75 89 182 255` | +Y | 0.351562 | 0.710938 |
| `YN_xyz` | (-0.420000, -1.000000, 0.290000) | `100 73 89 255` | -Y | 0.289062 | 0.351562 |
| `YN_xzy` | (-0.420000, 0.290000, -1.000000) | `150 182 89 255` | -Z | 0.710938 | 0.351562 |
| `YN_yxz` | (-1.000000, -0.420000, 0.290000) | `50 166 182 255` | -X | 0.648438 | 0.710938 |
| `YN_yzx` | (-1.000000, 0.290000, -0.420000) | `50 73 89 255` | -X | 0.289062 | 0.351562 |
| `YN_zxy` | (0.290000, -0.420000, -1.000000) | `150 89 182 255` | -Z | 0.351562 | 0.710938 |
| `YN_zyx` | (0.290000, -1.000000, -0.420000) | `100 166 182 255` | -Y | 0.648438 | 0.710938 |
| `ZD_xyz` | (0.230000, -0.470000, 1.000000) | `125 158 190 255` | +Z | 0.617188 | 0.742188 |
| `ZD_xzy` | (0.230000, 1.000000, -0.470000) | `75 158 65 255` | +Y | 0.617188 | 0.257812 |
| `ZD_yxz` | (-0.470000, 0.230000, 1.000000) | `125 65 97 255` | +Z | 0.257812 | 0.382812 |
| `ZD_yzx` | (-0.470000, 1.000000, 0.230000) | `75 65 158 255` | +Y | 0.257812 | 0.617188 |
| `ZD_zxy` | (1.000000, 0.230000, -0.470000) | `25 190 97 255` | +X | 0.742188 | 0.382812 |
| `ZD_zyx` | (1.000000, -0.470000, 0.230000) | `25 97 190 255` | +X | 0.382812 | 0.742188 |
| `ZN_xyz` | (-0.230000, 0.470000, -1.000000) | `150 158 65 255` | -Z | 0.617188 | 0.257812 |
| `ZN_xzy` | (-0.230000, -1.000000, 0.470000) | `100 97 65 255` | -Y | 0.382812 | 0.257812 |
| `ZN_yxz` | (0.470000, -0.230000, -1.000000) | `150 65 158 255` | -Z | 0.257812 | 0.617188 |
| `ZN_yzx` | (0.470000, -1.000000, -0.230000) | `100 190 158 255` | -Y | 0.742188 | 0.617188 |
| `ZN_zxy` | (-1.000000, -0.230000, 0.470000) | `50 190 158 255` | -X | 0.742188 | 0.617188 |
| `ZN_zyx` | (-1.000000, 0.470000, -0.230000) | `50 97 65 255` | -X | 0.382812 | 0.257812 |

**Measured:** the direct reference agrees with the GL ES table 3.11 / s66 mapping
on all six unpermuted base directions, face and both coordinates, at nearest
texel precision.  `analyse_s68.py` carries the spec equations, predicts the texel
centre each base direction should hit, and prints
`spec consistency (unpermuted base directions): 6/6 agree` (it fails the run
otherwise).  The reference is therefore a valid stand-in for "what direction D
looks like", and by extension the 36 rows above are the ground truth for the
matrix comparison.

## 68.4 Experiments B and C: the 6 x 6 matrix

`analyse_s68.py` first checks the composition convention itself: for all 36
pairs it compares `Pc[k] = Pv[Pf[k]]` against a literal three-element swizzle
simulation on the sentinel `(1,10,100)`, plus seven named identities.  36/36 and
7/7 agree (`results/analysis.txt`), so a transposed index convention would fail
before any CSV is read.

Composed permutation and outcome for every pair.  `Pc` is the expected effective
permutation; the mark means all six base directions matched the direct reference
sample of `Pc(base)` exactly.

| Pv \ Pf | `xyz` | `xzy` | `yxz` | `yzx` | `zxy` | `zyx` |
|:--|:--|:--|:--|:--|:--|:--|
| `xyz` | xyz ✓ | xzy ✓ | yxz ✓ | yzx ✓ | zxy ✓ | zyx ✓ |
| `xzy` | xzy ✓ | xyz ✓ | zxy ✓ | zyx ✓ | yxz ✓ | yzx ✓ |
| `yxz` | yxz ✓ | yzx ✓ | xyz ✓ | xzy ✓ | zyx ✓ | zxy ✓ |
| `yzx` | yzx ✓ | yxz ✓ | zyx ✓ | zxy ✓ | xyz ✓ | xzy ✓ |
| `zxy` | zxy ✓ | zyx ✓ | xzy ✓ | xyz ✓ | yzx ✓ | yxz ✓ |
| `zyx` | zyx ✓ | zxy ✓ | yzx ✓ | yxz ✓ | xzy ✓ | xyz ✓ |

Comparison counts (`results/comparison.csv`, 216 rows):

| classification | count |
|:--|--:|
| PASS (RGBA, face, `s`, `t` all identical to the reference) | 216 |
| PASS-1TEXEL (allowed quantisation difference) | 0 |
| FACE MISMATCH | 0 |
| COORDINATE MISMATCH | 0 |
| INCONCLUSIVE | 0 |
| rep-stable (2/2 identical) | 216 |

**Measured:** the four corner cases that separate the stages:

| pair | `Pc` | input `XD` | effective | observed | reference |
|:--|:--|:--|:--|:--|:--|
| `xyz+xyz` | xyz | `(1, 0.31, -0.57)` | `(1, 0.31, -0.57)` | +X `25 202 89 255`, s 0.789062 t 0.351562 | `XD_xyz`, identical |
| `xyz+zyx` | zyx | `(1, 0.31, -0.57)` | `(-0.57, 0.31, 1)` | +Z `125 53 89 255`, s 0.210938 t 0.351562 | `XD_zyx`, identical |
| `zyx+yzx` | yxz | `(1, 0.31, -0.57)` | `(0.31, 1, -0.57)` | +Y `75 166 53 255`, s 0.648438 t 0.210938 | `XD_yxz`, identical |
| `yzx+zyx` | xzy | `(1, 0.31, -0.57)` | `(1, -0.57, 0.31)` | +X `25 89 202 255`, s 0.351562 t 0.789062 | `XD_xzy`, identical |
| `zyx+zyx` | xyz | `(0.23, -0.47, 1)` | `(0.23, -0.47, 1)` | +Z `125 158 190 255`, s 0.617188 t 0.742188 | `ZD_xyz`, identical |

`zyx+yzx` and `yzx+zyx` differ from each other and both match their own composed
direction, so both stages contribute and the observable order is
fragment-last, i.e. `Pc = Pv ∘ Pf`, exactly as written.  The identity cases
(`xyz+*` and `*+xyz`) show the other stage passing through unchanged.

**Measured:** the varying path is transparent for these 36 programs.  There is
no observed case of a face or coordinate differing from the direct sample of the
composed direction, no unstable sample, no GL error, and no inconclusive sample.

## 68.5 Experiment D: correlation with the s67 descriptors

`analyse_s68.py` reads the fragment symbol table from
`../s67/results/varying_map.tsv` (note 67's compiler study) and joins it to the
observed columns:

| Pf | s67 chunk descriptor | s67 fragment expression | executable hash | observed |
|:--|:--|:--|:--|:--|
| `xyz` | `0x00000edc` | `vec3(vdir.x, vdir.y, vdir.z)` | one shared hash | PASS 6/6 |
| `xzy` | `0x00000dec` | `vec3(vdir.x, vdir.z, vdir.y)` | same | PASS 6/6 |
| `yxz` | `0x00000ecd` | `vec3(vdir.y, vdir.x, vdir.z)` | same | PASS 6/6 |
| `yzx` | `0x00000dce` | `vec3(vdir.y, vdir.z, vdir.x)` | same | PASS 6/6 |
| `zxy` | `0x00000ced` | `vec3(vdir.z, vdir.x, vdir.y)` | same | PASS 6/6 |
| `zyx` | `0x00000cde` | `vec3(vdir.z, vdir.y, vdir.x)` | same | PASS 6/6 |

The analysis confirms the two s67 invariants still hold in the table it reads:
six distinct descriptor values and one distinct fragment executable hash across
the six permutations.  The vertex order column, which s67 recorded as a separate
choice (`mov o7.xyz, v0.zxyz` etc.), is the `Pv` axis of the matrix and is
independent of the `Pf` column.

- **Measured:** the observable behaviour of every fragment permutation is the
  one its s67 source expression requests, whichever vertex order feeds it.
- **Not claimed:** that the GLES runtime consumes the recovered `cgc`
  descriptor, or that the descriptor has the same value or meaning in the linked
  program.  The blob lowers GLSL itself; the s67 values come from a different
  compiler interface (`cgc`) and a different build path.  The correlation shows
  the two evidence sources agree about *what the permutation is*, not that they
  share a representation.

## 68.6 Limits: what these numbers do and do not show

- **No TRAM row or component allocation is observable here.**  Every sample is
  a texture readback.  The matrix establishes the effective component mapping
  through the whole pipeline; it cannot say which TRAM row held `vdir.z` or
  which component slot the fetch filled.  Nothing below draws a row assignment.
- **The varying is constant across the primitive.**  The same `a_dir` is
  supplied to all four vertices so interpolation is trivially constant.  This
  tests the varying *path* and the swizzle composition, not interpolation
  accuracy or per-pixel derivative behaviour.
- **One driver build, one device.**  All results are from `nvidia-tegra
  16.3-0ubuntu2` on the AC100.  A different blob or a different lowering could
  in principle fold the varying differently; nothing here samples that.
- **Precision.**  The task's shaders use `precision highp float`; s66's
  fragment shader used `mediump` (uniform path only).  The direct reference and
  the matrix both use `highp`, so the comparison between them is
  precision-consistent, but the s66 cross-check is at texel precision only.
- **Only sampled directions.**  Six base vectors x six orders covers all
  component arrangements, not the whole sphere; any *systematic* per-pixel
  effect (e.g. an interpolator quirk at non-uniform values) would need a
  different probe and is out of scope.

## 68.7 Reproducing

```
cd tests/grate/asm/s68
DISPLAY=:0 sh run_s68.sh      # generates shaders, builds, runs both modes,
                              # writes results/ and runs the analysis
```

Individual steps: `python3 make_s68.py`, then
`DISPLAY=:0 ./probe_perm direct shaders directions.tsv results/direct.csv
results/logs` and the same with `matrix`, then `python3 analyse_s68.py`.
`probe_perm` refuses to run on a non-NVIDIA `GL_VENDOR` and `run_s68.sh` refuses
to continue if `ldd` shows Mesa.

| artifact | SHA-256 |
|:--|:--|
| `probe_perm.c` | `dbe7fb33635b22b687d79a18b767441536dd04c4ada774c511dff280bc5b99db` |
| `make_s68.py` | `49c13eb882314270b5518acfaf58aa387d2cb4bf3b29d25736a45709239e66e9` |
| `run_s68.sh` | `6a69ddd1c5860751258de5549ea578a01edeb3fe5b1c60a0ae1aa1181584650d` |
| `analyse_s68.py` | `a022a72243217a0e77e6001c56909873b8cad8a89f2292ca189d87e6fa677746` |
| `probe_perm` (built binary) | `ae708f8a49d4102cef96ee3194107cc0d3337d6a722b270cd6e9668efdec5b2c` |
| `directions.tsv` | `52bbf7e7b7764dafffe21a022141160498272608bdd61bd2fb7fd89a628c461e` |
| `shaders/manifest.tsv` | `4c05f2a7b5a45b7aea2ce0903ebce866bb94ea522f8c740f5fb1d259cb9c8d05` |
| `shaders/vs_xyz.vert` | `a54b1e37bd4e93a70b68778301ea6b3065e1810f2cf0cec5eccab742087cddbe` |
| `shaders/fs_xyz.frag` | `a18f9f726bdbb6c997d2d447bdb666d786da5e1a72ebdbfb33bf37d0757916d4` |

Per-permutation shader hashes are in `shaders/manifest.tsv` and
`results/hashes.txt`; each linked program is identified by its
`(vs_perm, fs_perm)` pair in `results/programs_matrix.csv`, with source hashes
recoverable from those two files, and its link log under `results/logs/`.

Nothing here modifies libgrate, `tools/assembler`, the texture descriptors,
notes 54–67 or `docs_snap`; every new file is under `tests/grate/asm/s68/`.
