# 67. The varying permutation is a per-chunk descriptor, the T negation sits after the row file, and TEX carries no face field

Three independent work packages on top of notes 54–66.  A compiles matched
vertex/fragment pairs with NVIDIA's blob compiler (L4T R16.5 `libcgdrv` through
`tools/cgc`); B traces the instruction sequence around the cube-coordinate MFU
word and reuses the row-file measurements of notes 55–57; C examines the TEX
descriptor.  No hardware probe was run in this session (blocked, 67.5); every
"measured" claim below is quoted from the earlier notes and is marked as such.

## 67.1 What is new

- **Compiler-derived:** a fragment shader's GLSL component order is not in its
  executable words at all.  All six permutations of `vdir` compile to one MFU/TEX
  code hash (`4346e761…`), while a per-chunk descriptor word in the module takes
  six different values (`0xedc, 0xdec, 0xecd, 0xdce, 0xced, 0xcde`).  The vertex
  shader's store order is a *second, independent* choice (`mov o7.xyz, v0.zxyz`
  etc.) and does not move either fragment field.
- **Compiler-derived:** the fragment fetch of a varying is three identical
  `ipl: var1 v0` lanes, i.e. TRAM row 0 of the varying space and components
  0,1,2 in order; the component identity is not in the lane.  Signs, by contrast,
  *do* change the code: a negated component either moves to lane 3 or adds a
  second fetch word with `var2` lanes (the note 65 `-+-`/`--+` cases).
- **ISA-derived + measured:** the T-coordinate negation cannot be in the MFU row
  write or in any instruction after it.  The cube word is followed immediately by
  TEX in the same batch (no ALU slot exists between them by construction), and
  note 57 measured the row file after the word: for a dominant Z, row 1 is
  unchanged `ry`, yet the hardware samples `t = -ry` (note 66).  The negation is
  therefore on the texture-coordinate side, not in the row file.
- **ISA-derived:** the TEX word has no face or target field.  In one compiled
  program containing both a 2D and a cube sample, the two TEX words differ only
  in the sampler index and the coordinate/destination register-select bits
  (`0x431` vs `0x400`).  If TEX selects a face it must be through the coordinate
  registers it already reads (row 2), not through an immediate.

## 67.2 WP A: the varying interface

### Method

`make_s67.py` writes 33 matched vertex/fragment pairs, compiles each stage
separately (`cgc --vertex` / `cgc -F`, both `-v -b`), and stores the unmodified
dumps.  `tools/cgc` has no link mode (`-h` lists only per-stage compilation), so
the linked program is not obtained here; the study compares what the two stages
declare and emit.  `results/varying_map.tsv` is the machine-readable table.

Per stage the script records: the binary and executable-word hashes, the symbol
records (name, datatype, `location`, `unknown01`), the `varying #NN` store slots,
the store instruction text, the MFU cube and fetch words, the ipl lanes decoded
at the 64-bit boundary (the note 65 print-offset correction), and the TEX words.
The per-chunk descriptor word is located structurally: it is the word immediately
before the chunk's `(binary_size, binary_offset)` pair.

### Result: GLSL component → where it is recorded

| GLSL source | vertex output | fragment declaration | fragment fetch | row entering `rcp r10` | recorded in |
|:--|:--|:--|:--|:--|:--|
| `a_pos` (attribute) | — | — | — | — | `a_pos`, location 0 |
| `gl_Position` | `o0` | — | — | — | `gl_Position`, location 0 |
| `vdir.x` | `o7.x` | `mediump vec3 vdir`, location 7, datatype `0x403` | `var1 v0` lane 0 | row 0 | chunk descriptor nibble 0 |
| `vdir.y` | `o7.y` | same | `var1 v0` lane 1 | row 1 | chunk descriptor nibble 1 |
| `vdir.z` | `o7.z` | same | `var1 v0` lane 2 | row 2 | chunk descriptor nibble 2 |
| `vdir.w` (vec4) | `o7.w` | datatype `0x402`/`0x403` per width | not fetched unless used | — | descriptor nibble 3 (`0xcde0` for `.wzy`) |

The varying symbol's `location` is 7 in every case (`vdir` declared first or
second, vec2/vec3/vec4); the vertex store slot is the matching `o7`, and
`gl_Position` takes `o0`.  Neither stage records a TRAM row *number*: the
fragment fetch names `v0`, the first row of the varying space, and the physical
assignment exists only in the linker.

### Result: what changes between the six fragment permutations

| case | fragment expression | executable hash | chunk descriptor | VS store |
|:--|:--|:--|:--|:--|
| `fs_perm_xyz` | `vec3(vdir.x, vdir.y, vdir.z)` | `4346e761…` | `0x0edc` | `mov o7.xy, v0.xyxx; mov o7.z, c0.xxxx` |
| `fs_perm_xzy` | `vec3(vdir.x, vdir.z, vdir.y)` | `4346e761…` | `0x0dec` | same |
| `fs_perm_yxz` | `vec3(vdir.y, vdir.x, vdir.z)` | `4346e761…` | `0x0ecd` | same |
| `fs_perm_yzx` | `vec3(vdir.y, vdir.z, vdir.x)` | `4346e761…` | `0x0dce` | same |
| `fs_perm_zxy` | `vec3(vdir.z, vdir.x, vdir.y)` | `4346e761…` | `0x0ced` | same |
| `fs_perm_zyx` | `vec3(vdir.z, vdir.y, vdir.x)` | `4346e761…` | `0x0cde` | same |

Six permutations: **one** executable hash, **six** descriptor values.  The cube
word (`28689402 00000000`), the fetch word (`104e51ba 00008102`), the TEX word
(`00000400`) and the varying symbol record (location 7, datatype `0x403`,
`unknown01 0xc94`) are byte-identical across all six.

The vertex store order is the other independent axis.  `vs_perm_zxy` emits
`mov o7.xyz, v0.zxyz` instead of `v0.xyzx`, and the fragment side of every
`vs_perm_*` pair is unchanged: one fragment hash, one descriptor (`0x0edc`).
So the two stages carry two unrelated orders, and only the linker sees both.

### Result: degenerate and wider layouts

| case | expression | descriptor | note |
|:--|:--|:--|:--|
| `fs_xxx` | `vec3(vdir.x, vdir.x, vdir.x)` | `0x0000000f` | one component, three rows |
| `fs_xxy` | `vec3(vdir.x, vdir.x, vdir.y)` | `0x000000ef` | two components |
| `fs_zyy` | `vec3(vdir.z, vdir.y, vdir.y)` | `0x00000cf0` | two components |
| `fs_yyy` | `vec3(vdir.y, vdir.y, vdir.y)` | `0x000000f0` | one component |
| `fs_zzz` | `vec3(vdir.z, vdir.z, vdir.z)` | `0x00000f00` | one component |
| `fs_v4_xyz` | `vec3(vdir.xyz)` | `0x00000edc` | vec4 varying |
| `fs_v4_zyx` | `vec3(vdir.zyx)` | `0x00000cde` | vec4 varying |
| `fs_v4_wzy` | `vec3(vdir.wzy)` | `0x0000cde0` | w reaches nibble 3 |
| `fs_v2` | `vec3(vdir, 1.0)` | `0x000000dc` | vec2 varying, third from a constant |
| `two_ab` | `vdir` | `0x00000edc` | two varyings, `vdir` first |
| `two_ba` | `vdir` | `0x00000edc` | two varyings, `vcol` first |
| `two_use_vcol` | `vec3(vcol, vdir.z)` | `0x0e000000` | two components from the second varying |

The descriptor tracks component *use*, not just the ctor: `xxx`, `yyy` and `zzz`
share one executable hash (`82fbf3b2…`, the three-row read of one row) and take
three different descriptors, and `two_use_vcol` moves the map completely even
though `vdir`'s declaration is unchanged.

### Result: signs

| mask | lanes at the corrected boundary | descriptor | executable hash |
|:--|:--|:--|:--|
| `+++` | `02 02 02 00` | `0x0edc` | `4346e761…` |
| `++-` | `02 02 00 02` | `0x0fdc` | `3f23d001…` |
| `+-+` | `02 00 02 02` | `0x0efc` | `09a2ea41…` |
| `+--` | `02 02 00 02` | `0x0fdc` | `23f92cee…` |
| `-++` | `00 02 02 02` | `0x0edf` | `5d0bdacc…` |
| `-+-` | `00 0a 00 00` | (offset moved) | `c3118999…` |
| `--+` | `00 00 0a 00` | (offset moved) | `bded3d33…` |
| `---` | `02 02 00 02` | `0x0fdc` | `d3a6bc10…` |

Lane `0x02` is `op = var1`, row 0, no saturate; lane `0x0a` is `op = var2`, row
0.  A negated component is fetched into lane 3 (the fourth ipl lane) and negated
by an ALU `mad` into its row, exactly as note 65.7 describes; `-+-` and `--+`
take a component from a *second* TRAM row, which costs a second fetch word
(340-byte binary against 316) and is why the descriptor's position in the module
shifts for those two cases.  `++-` and `+--` share a descriptor even though their
code differs, so the descriptor is not a sign map.

### Interpretation and the remaining ambiguity

- **Compiler-derived:** for a pure permutation the fragment compiler emits the
  canonical three-lane read of varying row 0 and stores the requested component
  order in a per-chunk descriptor of the module.
- **Hypothesis:** the descriptor is what the linker (or the fetch's row
  assignment) uses to place the varying's components in TRAM; the executable
  words alone cannot encode the order, so something outside them must.
- **Unresolved:** the physical TRAM row and component slots the linker assigns.
  `cgc` has no link mode and the blob exposes no linked-program dump, so the
  pipeline after per-stage compilation is not observable here.
- **Unresolved:** the exact bit meaning of the descriptor.  "Low nibble = first
  ctor component, value = `0xc + component`" fits `xyz, xzy, yxz, zyx`, but
  `yzx` and `zxy` come out exchanged (`0x0dce` and `0x0ced`), and the
  single-component cases use `0xf` markers.  The empirical facts (one code hash,
  six values, degeneracies for repeated components, stability under declaration
  order) are recorded in `results/varying_map.tsv`; the bit-level grammar is not
  claimed.

## 67.3 WP B: where the T negation is

### Instruction sequence

`results/seq_v_xyz_+++.txt` and `results/seq_u_xyz_+++.txt` are the full batch
listings for the uniform and varying cube shaders.  In both, the cube word is in
the batch that also holds the TEX:

```
PSEQ:002  nop
MFU :002  cube word (28689402 00000000)
TEX :002  00000400  tex s0
DW  :002  store rt1, r0, r1
```

There is no ALU packet, no MFU word and no DW between the cube word and TEX.  The
varying shader has the same shape: batch 1 carries the interpolation word
(`104e51ba 00008102`, `rcp r4`), batch 2 the cube word and the TEX, with **zero**
ALU words in the whole program (`MFU=2 TEX=2 ALU=0` in the trace summary).

The ISA documentation states the same as a rule: the stage order inside a batch
is fixed (PSEQ, MFU, TEX, ALU, DW) and `ALU -> TEX` within one batch is
impossible (`docs_snap/fragment-shader-isa.md` §"What the scheduler cannot do").

### What the row file holds

Notes 55.5, 56.7 and 57.4 measured the row file after the special word:

| dominant | row 1 after the word | measured in |
|:--|:--|:--|
| `d = 0` | `ry/M`, unchanged | 56.7, 57.3 |
| `d = 1` | `-s·rz/M` | 56.7, 57.3 |
| `d = 2` | `ry/M`, unchanged | 57.1 (twelve cells) |

With the GL ES `tc` column corrected in note 66 (`tc = -ry/M` on **both** Z
faces), those three rows are `-tc` for every face: `+X/-X` give `-(-ry) = +ry`,
`+Y` gives `-(+rz)`, `-Y` gives `-(-rz)`, `+Z/-Z` give `-(+ry)`.  The sampled `t`
that note 66 measured is `+tc`.  So `t = -row1` uniformly, and the row file never
holds the sampled sign for `d = 2` (it holds `+ry` while the sample is `-ry`).

### Conclusion

- **ISA-derived:** the negation is not a compiler instruction after the special
  word (there is none) and not an ALU negation (ALU runs after TEX in the batch).
- **ISA-derived + measured:** it is not in the MFU row write either, because the
  measured row-1 value for a dominant Z is `+ry` while the hardware samples
  `-ry`.  The earliest point at which the negated coordinate is observable is
  therefore the TEX coordinate input (or the cube-face image t-axis convention
  inside the texture unit), not the row file.
- **Unresolved:** which of those two it is.  Distinguishing "TEX negates the
  row-1 operand" from "the cube-face image row order is the opposite of the 2D
  convention" needs a measurement of the linked TEX operand path, which the
  available interfaces do not expose (67.5).

## 67.4 WP C: does TEX read row 2?

### The TEX descriptor

`docs_snap/fragment-shader-isa.md` §7 gives the field table: bits 0–3 sampler
index, bit 4 coordinate/LOD register select, bit 5 destination register select,
bit 10 enable, bit 12 bias, bit 13 explicit LOD; bits 6–9, 11 and 14–31 are inert
in the measured sweeps.  There is **no** face, target or cube field.

The compiler dumps agree.  `results/tex_words.tsv`:

| program | TEX word(s) | meaning |
|:--|:--|:--|
| `cube_uniform`, `cube_varying`, `cube_scale` | `00000400` | cube sample, sampler 0, default register set |
| `twod_varying` | `00000430` | 2D sample, sampler 0, bits 4+5 set |
| `mixed_cube_2d` | `00000431` and `00000400` | one 2D and one cube sample in **one** program |

`0x400` is bit 10 alone.  `0x430`/`0x431` add bits 4 and 5 and (for `431`) sampler
1.  Nothing in the cube TEX word distinguishes +X from -X or from 2D sampling;
the sampler's bound texture state and the coordinate registers do that.

### Where the face could come from

- Row 2 is an ordinary row-file location: note 57 showed the descriptor
  `2d + (s < 0)` is written there by the operand-field bit-3 behaviour of the
  special word, together with the `M`/`1/M` injection, and the TEX coordinate
  select (bit 4 = 0) takes S,T,R from `R0,R1,R2`.
- With `R2` in the coordinate set, a cube lookup already has the descriptor in
  the third coordinate slot without any sideband.  That is the simplest reading
  and it is consistent with every observation in notes 65 and 66.
- **Hypothesis, not demonstrated:** TEX consumes row 2 as the face selector.

Note 65 already recorded that the TEX word never changes across cube variants,
so an immediate face field is excluded; the open question is only whether the
value TEX uses is the row-2 register or a result the MFU produces privately.

### Why a controlled test cannot be run yet

The experiment that would settle it needs a linked shader that (1) samples a cube
texture and (2) whose row 2 can be changed between the special word and TEX:

1. **No cube binding in the test driver.**  The grate test path binds only
   `RGBA8888`, `dxt1`, `etc1` and `d16` linear 2D surfaces
   (`docs_snap/fragment-shader-isa.md` §7); a cube descriptor has no binding
   path, and adding one is out of scope.
2. **No free slot between MFU and TEX.**  In one batch the order is MFU → TEX →
   ALU → DW, so an ALU write to row 2 always lands after TEX; a later batch is
   too late.  The only in-batch writer before TEX is another MFU word, which
   could write row 2 through its operand-field bit-3 behaviour, but that still
   does not give an arbitrary descriptor value and still needs a bound cube.
3. **The blob cannot run a custom shader.**  The only cube-capable runtime on
   this hardware is the vendor GLES driver (note 66), which accepts GLSL and
   emits its own lowering; it offers no way to modify a row between the special
   word and TEX.

So the dependency can be *narrowed* (no immediate field, descriptor in a row,
TEX reads rows 0–3 for coordinates) but not *isolated* with these interfaces.
That is a limit of the harness and the driver, not a statement about the bit.

## 67.5 Negative results and limits

- **No hardware probe this session.**  The AC100 test driver is not loaded
  (`lsmod` shows no grate module, `/dev/grate` does not exist) and `sudo`
  requires a password, so the note 57/58 harness cannot be run; no new row-file
  measurement is presented.  The rows quoted in 67.3 are notes 55–57's.
- **`cgc` cannot link.**  `-h` lists only `-F/--fragment` and `-V/--vertex`
  (and the short `-V` is not even accepted by the parser; `--vertex` is).  There
  is no option to consume two stages or to emit a linked program, and no blob
  entry point for one was found, so "what the linker does with the descriptor"
  is not directly observable here.
- **Descriptor offset shifts.**  For `-+-` and `--+` the module grows by one
  24-byte symbol/fetch record, so the positional locator used for
  `results/varying_map.tsv` does not find the descriptor for those two cases
  (`00d00001` / `0e000001` are not descriptor values).  Their code hashes and
  lane words are still valid; their descriptor values are reported as not
  located rather than guessed.
- **Repeated experiments.**  The note 65 uniform matrix and the note 66 six-face
  GLES probe were not repeated; both are cited, not re-run.

## 67.6 Reproducing

On the AC100 with the L4T compiler tree:

```
cd ~/src/grate-exp
python3 tests/grate/asm/s67/make_s67.py     # 33 pairs -> shaders/, words/, results/
sh      tests/grate/asm/s67/trace_s67.sh    # WP B/C traces from s64/s65 dumps
python3 tests/grate/asm/s67/analyse_s67.py  # summary (prints "overall: PASS")
```

`make_s67.py` defaults to `~/l4t/build/tools/cgc` and
`subprojects/Linux_for_Tegra` for `LD_LIBRARY_PATH`; every run prints
`****nvrm_init failed****` and still compiles (the compiler does not need the
vendor kernel).  `words/` holds the complete unmodified dumps (both stages per
case), `results/varying_map.tsv` the extracted fields.

| artifact | SHA-256 |
|:--|:--|
| `make_s67.py` | `7898bde7b3ceab8cbd17b2fe8e3b1d32cb5460d8624dcb888e02deb6d7fb43b5` |
| `trace_s67.sh` | `a0f1f01a67aaf493de2dc4314b46c82aaf1ce5d4ded493ffce43bcd525e58300` |
| `analyse_s67.py` | `1dea6382affc0ba6c4c1bc8aad0d86a11d364988c27f5f47028cd04851644b0e` |
| `results/varying_map.tsv` | `a065f68380ceb9b7024abd914997f785794f8f1863c9a01d5929ddda6666f6ad` |
| `results/tex_words.tsv` | `949b6348be2c4d000e486b66156b3a53bd52751e1f049c43ce8bc3a365409eb4` |
| `results/seq_v_xyz_+++.txt` | `393348d796f15a3680fbc50f65a2fb6c793387208a6a315f08cb5b98d322dad0` |
| `results/seq_u_xyz_+++.txt` | `89e37a2e9d917a1e400ac15b6a6a923167975e7ac68876c94405d57a4b8b5424` |

The 33 FS binaries' full hashes are in `results/varying_map.tsv`; the six
permutations share `4346e761d76e3243879d266c7cdf85d4d7fa608ff7ecd1c2680541ff0e51fa19`
(the s65 `v_xyz_+++` baseline), which ties this study to note 65.

Nothing here modifies libgrate, `tools/assembler`, the texture descriptors,
notes 54–66, `docs/fragment-isa-cleanup` or `docs_snap`; every new file is under
`tests/grate/asm/s67/`.
