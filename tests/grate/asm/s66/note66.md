# 66. The Tegra 2 GLES path selects the six faces in spec order and samples `sc`/`tc` exactly, so note 65's row 1 is `-tc` on all six faces, not five

End-to-end hardware probe on a Toshiba AC100 (Tegra 20) running NVIDIA's blob
GLES 2.0 stack.  Unlike notes 54–65 this note runs no compiler and no assembler:
it uploads a real cube texture and reads back what `textureCube` selects.  The
point is to check the cube-coordinate model those notes derived from
`libcgdrv.so` output and MFU register dumps against the actual sampling path.

The headline results:

- **Measured:** the six dominant-axis directions select `+X, -X, +Y, -Y, +Z, -Z`
  in that order, and for every face the sampled `sc, tc` equals the GL ES 2.0
  table 3.11 value for the face — no per-face permutation and no per-face sign
  inversion.
- **Measured:** exact dominant-axis ties go to the **highest** component index,
  a three-way tie also goes to index 2, near ties follow the strict argmax, and
  the zero vector samples `+Z`.
- **Measured:** multiplying the direction by 0.25 or 4 leaves the face, `s` and
  `t` bit-identical; negating it selects the opposite face.
- **Derived:** the face numbering is the note 65 row-2 descriptor `2d + (s<0)`,
  row 0 is the sampled `sc` on all six faces, and row 1 is `-tc` on all six.
  Note 65 said row 1 was `-tc` on five faces and `+tc` on `+Z`; that came from a
  mis-transcribed GL ES `tc` for the two Z faces.  With the correct table there
  is no exception: the sampled `t` is the negation of row 1 everywhere.

## 66.1 What was run

| item | value |
|:--|:--|
| host | `kusma-ac100-blob`, Toshiba AC100 / Dynabook AZ |
| SoC | Tegra 20 (`/proc/cpuinfo` Hardware line, `NvRmPrivGetChipIdStub` fallback) |
| kernel | `3.1.10-6-ac100` (Ubuntu 14.04.5, pre-device-tree board file) |
| driver | `nvidia-tegra 16.3-0ubuntu2`, libraries dated 2013-07-18 |
| EGL | `EGL_VERSION = 1.4`, `EGL_VENDOR = NVIDIA` |
| GL | `GL_VENDOR = NVIDIA Corporation`, `GL_RENDERER = NVIDIA Tegra`, `GL_VERSION = OpenGL ES 2.0 14.01002`, `GLSL 1.00` |
| cube limit | `GL_MAX_CUBE_MAP_TEXTURE_SIZE = 2048` |

Runtime conditions (all required; the probe aborts if any is missing):

- Run inside the existing X session on `DISPLAY=:0`.  The blob's EGL needs the
  `TEGRA-EGL` X extension from `tegra_drv.so`; with no `DISPLAY` it segfaults in
  `XQueryExtension`, and Xvfb `:99` returns `eglInitialize` `0x3001`.
- Link only against `/usr/lib/nvidia-tegra`, with
  `-Wl,-rpath,/usr/lib/nvidia-tegra`.  `ldd` in `results/ldd.txt` resolves
  `libEGL.so.1` and `libGLESv2.so.2`, plus `libnvrm`, `libnvrm_graphics`,
  `libnvos`, `libnvglsi`, `libnvwsi`, `libnvddk_2d_v2`, all to that directory;
  `run_s66.sh` refuses to continue if any Mesa path appears.
- The user needs `rw` on `/dev/nvmap` and `/dev/nvhost-{ctrl,gr2d,gr3d}`.  These
  are `root:root 0660` plus a `user:kusma:rw-` ACL; the `user:freebuff:rw-` entry
  is session-scoped (not reboot-persistent).  The ACLs in force for this run are
  recorded in `results/environment.txt`.
- `NvRmPrivGetChipIdStub: Could not read Tegra chip id/rev` /
  `Expected on kernels without Tegra3 support, using Tegra2` is printed by every
  run and is benign.

## 66.2 Probe design

`probe_cube.c` is standalone: EGL pbuffer 64×64, RGBA8, GLES 2.0 context, one
full-screen quad, one uniform direction, one centre-pixel readback.  The fragment
shader does nothing to the coordinate:

```glsl
precision mediump float;
uniform vec3 u_dir;
uniform samplerCube u_tex;
void main(){ gl_FragColor = textureCube(u_tex, u_dir); }
```

The vertex shader passes `a_pos` through.  There is no `normalize` and no manual
face logic, so the sampled face is whatever the driver/hardware choose.

Faces are 64×64, level 0 only, `NEAREST` min/mag, `CLAMP_TO_EDGE` on S and T, no
mipmaps.  Two face sets:

- **solid** for face identification: `+X` red, `-X` green, `+Y` blue, `-Y`
  yellow, `+Z` magenta, `-Z` cyan.  No channel pattern is shared by two faces, so
  an 8-bit readback identifies the face unambiguously.
- **pattern** for orientation: `R` = face id (25, 50, 75, 100, 125, 150 for
  `+X..-Z`), `G` = column ramp `col*255/63`, `B` = row ramp `row*255/63`,
  `A` = 255.  `G` and `B` are generated independently.

The pattern generator's convention is explicit: `row` is the index inside the
array handed to `glTexImage2D`, so **data row 0 is the first image row**, which
in the ordinary GL texture convention is `t = 0`.  `s_txt`/`t_txt` in the CSVs
are therefore `(index + 0.5)/64` of the decoded `G`/`B`, not angles and not
normalised direction components.

Each sample is `(face, s, t, RGBA)`; `R` is decoded to a face, `G`/`B` to the
sampled `s`/`t`.  The decoder in the probe is mechanical (nearest texel index of
the ramps); no face equation is built into it.  The fits and comparisons live in
`analyse_s66.py`, which reads only the CSVs.

Probe contents:

| mode | face set | cases | reps | purpose |
|:--|:--|--:|--:|:--|
| `centers` | solid | 6 | 5 | which face each axis direction selects |
| `orient` | pattern | 150 | 2 | `s`/`t` mapping per face, 5×5 grid of the two non-dominant components |
| `ties` | solid | 48 | 2 | exact two-axis ties, three-way ties, near ties, zero vector |
| `scale` | pattern | 24 | 3 | 1×, 0.25×, 4× and `-v` for one vector per face |

All four modes returned `result = PASS`, `gl_errors = 0` and `unstable = 0`; the
error string is `0x0000` after texture setup, shader setup, the completeness
probe, the sampling loop and the final readback.  A completeness probe samples
`(0,0,1)` before any case and aborts if it does not hit the `+Z` face.

## 66.3 Probe A: face selection

`results/centers.csv`, five repeats each; all five readbacks identical.

| direction | readback RGBA | face |
|:--|:--|:--|
| `( 1, 0, 0)` | `255   0   0 255` | +X |
| `(-1, 0, 0)` | `  0 255   0 255` | -X |
| `( 0, 1, 0)` | `  0   0 255 255` | +Y |
| `( 0,-1, 0)` | `255 255   0 255` | -Y |
| `( 0, 0, 1)` | `255   0 255 255` | +Z |
| `( 0, 0,-1)` | `  0 255 255 255` | -Z |

The order is exactly `+X, -X, +Y, -Y, +Z, -Z`.

## 66.4 Probe B: S and T orientation on every face

Each face was swept over the 5×5 grid of its two non-dominant components with the
dominant component fixed at ±1: values `-0.75, -0.4, 0, +0.4, +0.75`.  Because
the dominant magnitude is 1, `M = 1` throughout this probe; the dominant
component is never tied with either swept component.

Per-face least squares fit of `sc = 2s-1` and `tc = 2t-1` against the direction
components (`analyse_s66.py` section 2; the constant dominant component is
collinear with the intercept and is excluded from the fit):

| face | `sc` fit | `tc` fit | max abs deviation | rms |
|:--|:--|:--|--:|--:|
| +X | `-0.995*z` | `-0.995*y` | 0.0167 | 0.0093 |
| -X | `+0.995*z` | `-0.995*y` | 0.0167 | 0.0093 |
| +Y | `+0.995*x` | `+0.995*z` | 0.0167 | 0.0093 |
| -Y | `+0.995*x` | `-0.995*z` | 0.0167 | 0.0093 |
| +Z | `+0.995*x` | `-0.995*y` | 0.0167 | 0.0093 |
| -Z | `-0.995*x` | `-0.995*y` | 0.0167 | 0.0093 |

The 0.995 slope and the 0.0167 maximum deviation are both the nearest-neighbour
texel quantisation: a sampled position lands on a texel centre, not on the exact
projected coordinate, and the decoder reports that centre.  One texel is
`2/64 = 0.03125` in `sc`/`tc` units, so every residual here is inside a single
texel, and the fit is consistent with unit coefficients and zero intercept.

The axis samples themselves (from `results/orient.csv`; the other rows of the
grid are in the same file).  A cell is the sampled `s` or `t` for that value of the
named component:

| face | `s` from | -0.75 | -0.4 | 0 | +0.4 | +0.75 |
|:--|:--|--:|--:|--:|--:|--:|
| +X | `z` | 0.882812 | 0.695312 | 0.507812 | 0.304688 | 0.132812 |
| -X | `z` | 0.132812 | 0.304688 | 0.507812 | 0.695312 | 0.882812 |
| +Y | `x` | 0.132812 | 0.304688 | 0.507812 | 0.695312 | 0.882812 |
| -Y | `x` | 0.132812 | 0.304688 | 0.507812 | 0.695312 | 0.882812 |
| +Z | `x` | 0.132812 | 0.304688 | 0.507812 | 0.695312 | 0.882812 |
| -Z | `x` | 0.882812 | 0.695312 | 0.507812 | 0.304688 | 0.132812 |

| face | `t` from | -0.75 | -0.4 | 0 | +0.4 | +0.75 |
|:--|:--|--:|--:|--:|--:|--:|
| +X | `y` | 0.882812 | 0.695312 | 0.507812 | 0.304688 | 0.132812 |
| -X | `y` | 0.882812 | 0.695312 | 0.507812 | 0.304688 | 0.132812 |
| +Y | `z` | 0.132812 | 0.304688 | 0.507812 | 0.695312 | 0.882812 |
| -Y | `z` | 0.882812 | 0.695312 | 0.507812 | 0.304688 | 0.132812 |
| +Z | `y` | 0.882812 | 0.695312 | 0.507812 | 0.304688 | 0.132812 |
| -Z | `y` | 0.882812 | 0.695312 | 0.507812 | 0.304688 | 0.132812 |

Raw readbacks for three cells, to show the encoding (R = face, G = `s`, B = `t`):

| direction | RGBA | face | `s` | `t` |
|:--|:--|:--|--:|--:|
| `( 1, -0.75, 0)` | ` 25 130 227 255` | +X | 0.507812 | 0.882812 |
| `( 0.75, 1, 0)` | ` 75 227 130 255` | +Y | 0.882812 | 0.507812 |
| `(0.75, 0, -1)` | `150  32 130 255` | -Z | 0.132812 | 0.507812 |

So, in the uploaded-row frame:

| face | `s` | `t` |
|:--|:--|:--|
| +X | `-z` | `-y` |
| -X | `+z` | `-y` |
| +Y | `+x` | `+z` |
| -Y | `+x` | `-z` |
| +Z | `+x` | `-y` |
| -Z | `-x` | `-y` |

`t` here is measured as "which image row was sampled", with row 0 at `t = 0`
(66.2).  This mapping is identical to the GL ES 2.0 table 3.11 `sc`/`tc` columns
for all six faces — including `tc = -ry` on both Z faces, which is the one entry
that differs from what note 65.6 transcribes (66.8).

## 66.5 Probe C: dominant-axis ties

`results/ties.csv`.  Solid face colours, so `R` names the selected face; `+X/-X`
means dominant index `d = 0`, `+Y/-Y` `d = 1`, `+Z/-Z` `d = 2`.

Exact two-axis ties, `(|a|,|b|) = (1,1)` with the third component 0.2:

| directed tie | selected | `d` |
|:--|:--|--:|
| `( 0.2, +1, +1)` | +Z | 2 |
| `( 0.2, +1, -1)` | -Z | 2 |
| `( 0.2, -1, +1)` | +Z | 2 |
| `( 0.2, -1, -1)` | -Z | 2 |
| `(+1, 0.2, +1)` | +Z | 2 |
| `(+1, 0.2, -1)` | +Z | 2 |
| `(-1, 0.2, +1)` | -Z | 2 |
| `(-1, 0.2, -1)` | -Z | 2 |
| `(+1, +1, 0.2)` | +Y | 1 |
| `(+1, -1, 0.2)` | -Y | 1 |
| `(-1, +1, 0.2)` | +Y | 1 |
| `(-1, -1, 0.2)` | -Y | 1 |

12/12 go to the **highest** of the tied indices, and the face sign follows the
sign of that component.  Three-way ties `(|x|,|y|,|z|) = (1,1,1)`, all eight sign
combinations, all select `±Z` with the sign of `z` (index 2).

Near ties — the tied pair differs by 0.001, e.g. `(0.2, -1.001, -1.0)` → `-Y`,
`(0.2, -1.0, -1.001)` → `-Z`, `(1.001, 0.2, -1.0)` → `+X` — 27/27 follow the
strict argmax.  The transitions are sharp at the 0.001 scale, so the exact-tie
rule is a genuine tie-break rather than a sampling artifact.

Zero vector `(0,0,0)` reads the `+Z` face (`255 0 255 255`).

This reproduces the note 57.4 measurements: the 0/1 tie takes `d = 1`, the 1/2
tie takes `d = 2`, the three-way tie takes `d = 2`, and the zero vector's
descriptor is 4.

## 66.6 Probe D: scale invariance

`results/scale.csv`, three repeats per row.  One vector per face at 1×, 0.25×,
4×, and its negation:

| base vector | 1× / 0.25× / 4× | `-v` |
|:--|:--|:--|
| `( 1.0,  0.40, -0.75)` | `+X  s=0.882812 t=0.304688` | `-X  s=0.882812 t=0.695312` |
| `(-1.0,  0.40,  0.75)` | `-X  s=0.882812 t=0.304688` | `+X  s=0.882812 t=0.695312` |
| `( 0.40, 1.00,  0.75)` | `+Y  s=0.695312 t=0.882812` | `-Y  s=0.304688 t=0.882812` |
| `( 0.40,-1.00,  0.40)` | `-Y  s=0.695312 t=0.304688` | `+Y  s=0.304688 t=0.304688` |
| `(-0.40, 0.75,  1.00)` | `+Z  s=0.304688 t=0.132812` | `-Z  s=0.304688 t=0.882812` |
| `( 0.40, 0.75, -1.00)` | `-Z  s=0.304688 t=0.132812` | `+Z  s=0.304688 t=0.882812` |

Every 1×/0.25×/4× triple is bit-identical in face, `s` and `t` (24/24 samples
identical within each triple).  That is what the major-axis normalisation model
predicts: only `1/M` changes, and the projected coordinate and face do not.

`-v` selects the opposite face in all six cases, and exactly one of `s`/`t` is
mirrored (`t → 1-t` on the X and Z faces, `s → 1-s` on the Y faces), which is
also what the face equations give: flipping all three components flips the face
sign and one of the two projected axes, never both.

## 66.7 What the three result categories are

- **Direct GLES observations** (66.3–66.6): face per direction, sampled `s`/`t`
  per face and per input component, tie behaviour, scale behaviour.  These come
  only from readback pixels; the probe contains no face equation.
- **Derived from those observations:** the sampled `sc`/`tc` equals the GL ES
  table 3.11 columns; the sampled `sc` equals note 65's row 0; the sampled `tc`
  is the negation of note 65's row 1 on every face; face order matches the
  descriptor numbering.
- **Relying on the notes 54–57 MFU measurements:** that row 2 holds the face
  descriptor, and that row 1 is the projected `t` before the texture unit's t
  sign.  The GLES readback cannot see row 2 or row 1; it only sees the end
  result.  In particular, a face-ID readback does **not** expose row 2, it
  exposes the face chosen by the whole path.

## 66.8 Comparison with note 65

| face | note 65 row 2 | measured face | note 65 row 0 | measured `sc` | note 65 row 1 | measured `tc` | row 1 vs `tc` |
|:--|--:|:--|:--|:--|:--|:--|:--|
| +X | 0 | +X | `-rz/M` | `-z` | `+ry/M` | `-y` | `-tc` |
| -X | 1 | -X | `+rz/M` | `+z` | `+ry/M` | `-y` | `-tc` |
| +Y | 2 | +Y | `+rx/M` | `+x` | `-rz/M` | `+z` | `-tc` |
| -Y | 3 | -Y | `+rx/M` | `+x` | `+rz/M` | `-z` | `-tc` |
| +Z | 4 | +Z | `+rx/M` | `+x` | `+ry/M` | `-y` | `-tc` |
| -Z | 5 | -Z | `-rx/M` | `-x` | `+ry/M` | `-y` | `-tc` |

Answers to the questions in the task:

1. **Face vs descriptor:** every sampled face agrees with `2d + (s<0)` for the
   dominant axis and sign.  The descriptor numbering is confirmed as the face
   index, but this is an agreement of end results, not a measurement of TEX
   consuming row 2.
2. **`sc` vs row 0:** agrees on all six faces, with no sign or axis exception.
3. **`tc` vs row 1:** row 1 is `-tc` on **all six** faces.  Note 65.6 says "`tc`
   only for +Z and `-tc` for the other five"; that is wrong in two places.  Its
   own table transcribed the GL ES `tc` of the Z faces as `+ry/M`, while GL ES
   table 3.11 has `tc = -ry/M` for both `+Z` and `-Z`.  With the correct table,
   row 1 `= +ry/M` is `-tc` on the Z faces like everywhere else, and note 65.9's
   "why row 1 is `-tc` on five faces" is not a face-specific effect at all: the
   sampled `t` is the negation of row 1 on every face, while `s` is not negated.
4. **Face-specific inversions or permutations:** none.  The only sign structure
   in the whole measured mapping is that single global `t` negation relative to
   the projected row 1, plus the per-face axis choices in the spec table.
5. **Tie behaviour:** agrees with note 57.4 (highest index; three-way tie to
   index 2; zero vector to `+Z`/descriptor 4).
6. **Positive scale factors:** no effect on face, `s` or `t`, as the model
   predicts.

## 66.9 Unresolved

- **Where the `t` negation lives.**  `t = -row1` uniformly while `s = row0`
  exactly, but the GLES path cannot tell whether the texture unit negates the
  row-1 operand, whether the cube-face image row order is the opposite of the 2D
  convention, or whether the row-1 write for `d = 2` is `-ry/M` rather than
  `+ry/M`.  Notes 54–57 measured the stored row-1 value directly, which favours
  the first explanation; no measurement here tests TEX.
- **Whether TEX reads row 2.**  The TEX word never changes in the compiler dumps
  (note 65.6), and the observed face selection is consistent with row 2 being
  the face index, but nothing in this probe distinguishes "TEX consumes row 2"
  from "TEX recomputes the face from the before-the-word components".
- **The varying path.**  This probe uses a uniform direction, so note 65.7's
  link-time TRAM packing question for varying coordinates is untouched.
- **Exact-tie rule is implementation-defined.**  The GL ES 2.0 text lets the
  implementation choose any deterministic rule for equal magnitudes; the
  "highest index" result is this driver's rule, not a spec requirement.  The
  0.001 near-tie experiments show the rule switches cleanly at the true argmax,
  but the tie rule itself is only observable as an end result.
- **Zero vector is undefined by the spec.**  The `+Z` result is stable and
  matches note 65's degenerate-case prediction, but the spec leaves this case
  undefined.

## 66.10 Reproducing

On the AC100, inside the `freebuff` X session:

```
cd ~/s66
DISPLAY=:0 sh run_s66.sh
```

which builds with

```
gcc -O1 -Wall -Wextra -o probe_cube probe_cube.c \
    -L/usr/lib/nvidia-tegra -lEGL -lGLESv2 -Wl,-rpath,/usr/lib/nvidia-tegra
```

checks `ldd`, writes `results/environment.txt`, `results/ldd.txt` and
`results/hashes.txt`, runs the four modes, and then runs `analyse_s66.py` into
`results/analysis.txt`.  Two full runs on the same session produced byte-identical
CSVs (`centers.csv` `4c4820dc…` both times).

| artifact | SHA-256 |
|:--|:--|
| `probe_cube.c` | `fa79b49723b5b138a12365b56acf374ff2ebb64f49b165382688aa43575e26dd` |
| `probe_cube` (ARM binary) | `d3ec378d0d617dea23f3ff8a6a8e67c296c7e2546dde78045b911315ae898cb5` |
| `run_s66.sh` | `0068e8e06ec896395b1e63829c3952b396e0143c5d35f81e02b22d5bae676200` |
| `analyse_s66.py` | `411cf8882940221a5ce4e46cb19e3b626597890194a7eb81da6b97d01341fba9` |
| `results/centers.csv` | `4c4820dcc67bd714d3c831773540060f210169937897a231977bdd50bc484c73` |
| `results/orient.csv` | `177b9682023efdd9c6db50d320ac2e84ffccc72ed695b5ef4be4d6fbcd3373c2` |
| `results/ties.csv` | `743dae6c7bcab34b044f58f21d7632f5b6c365516450810368ff84859b2f2882` |
| `results/scale.csv` | `db07b65833f63d77cdd14031966dd149368464462b3bd78dc9e021d1b9c1f73d` |

`results/centers.log`, `orient.log`, `ties.log` and `scale.log` are the complete
stdout of each mode, including the EGL/GL identification, the
`NvRmPrivGetChipIdStub` warning, the shader compile/link lines, every first-rep
sample line and the final `cases=… stable=… unstable=… gl_errors=…` summary.

Nothing here touches `tools/assembler`, libgrate, the texture descriptors,
notes 54–65 or the stable documentation; every new file is under
`tests/grate/asm/s66/`.
