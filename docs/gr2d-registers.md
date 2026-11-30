# Tegra 2 (AR20) - GR2D register reference

The 2D engine has two classes: **0x51** (pixel/fill operations, called *g2d* below)
and **0x52** (the surface/scaling blitter, *surfd*). Everything Grate pushes for
2D goes through one of those two classes, selected with `setclass`.

This document is a register-level reference for what is known. It supersedes the
one-line entry for the 2D engine in [[MMIO Registers]] and complements
[[Command Stream]], which covers the CDMA encoding and the 3D program upload.

## 0. Status vocabulary

No vendor register database for GR2D is available: the repository has no
`tgr_2d.xml.h`, and the 2D register names below are **Grate's names** taken from
`src/libhost1x/host1x-gr2d.c`, which is the only place in the tree that programs
this engine. Each register is marked:

| Mark | Meaning |
|:--|:--|
| **R** | read off a working command stream (Grate's, validated by rendering) |
| **M** | measured on hardware: `tests/host1x/gr2d-probe.c` writes the register and reads the result back, one variable at a time; the run is recorded in `tests/host1x/gr2d-probe.log` |
| **I** | inferred: the value works, the field meaning is deduced from the code comment or from one experiment |
| **?** | address known (it is written), meaning unknown |

The per-register *address* is solid for every row marked R, M or I: the address
comes from the CDMA `mask`/`nonincr` operand, so an off-by-one in this table would
break the operation.

Measurements below were taken on a Toshiba AC100 (Tegra 20, kernel
`3.1.10-6-ac100`, `nvidia-tegra 16.3-0ubuntu2`) through a raw Host1x/GR2D
submission path, not through the library API. "Measured" always names the exact
register words used; anything not covered by such a line is inference.

## 1. Where the 2D engine sits

| Item | Value |
|:--|:--|
| Host1x class, fills/clears | `0x51` |
| Host1x class, surface blit | `0x52` |
| Syncpoint increment register | `0x000` in both classes |
| Command buffer | `HOST1X_BO_FLAG_COMMAND_BUFFER`, one job per operation |

Both classes use the same submission shape: program the registers, write the
syncpoint-increment word to `0x000`, submit, then wait for the fence. There is no
program sequencer and no instruction stream - every 2D operation is a fixed
register set that starts when the trigger register is written.

## 2. Class 0x51 - fill / clear / blit

| Addr | Name | Status | Contents |
|--:|:--|:--:|:--|
| `0x000` | `SYNCPT_INCR` | R | `0x000001 << 8 \| syncpt_id`: increment syncpoint `syncpt_id` by 1 when the operation completes. Same encoding as the 3D engine. |
| `0x009` | `TRIGGER` | I | Operation start: `0x3A` in this class - fill and blit alike. Writing it starts the operation. |
| `0x00c` | `CMDSEL` | I | Secondary selector, `0` in this class (fill and blit both). Written immediately after the trigger. |
| `0x01e` | `CONTROLSECOND` | ? | Zero in every operation Grate issues. |
| `0x01f` | `CONTROLMAIN` | M | Main operation control word, see 2.1 and 2.4. |
| `0x020` | `ROPFADE` | M | Raster operation (bits 7:0) and, in Grate's value, a fade field above it. Bit 0 of the low byte is the `src = 0, dst = 0` term of a 2-input truth table indexed `src << 1 \| dst`; see 2.4 for the codes measured. Bits 15:8 did **not** change the result in the tested copy/fill cases, so a fade coefficient there is unconfirmed. |
| `0x02b` | `DSTBA` | R | Destination base address (relocated; byte address in the BO). |
| `0x02e` | `DSTST` | M | Destination stride in bytes. A 32-pixel `RGBA8888` surface is measured to use 128. |
| `0x031` | `SRCBA` | R | Source base address (blit only). |
| `0x033` | `SRCST` | M | Source stride, **and the one the copy datapath actually uses**: with `0x033` left unwritten and only `0x034` written, row 1 of the copy repeated row 0 (`a0090701` instead of `a10d1701`). |
| `0x034` | `SRCST` | M | Written by Grate, but not the effective stride for the copy: see `0x033`. |
| `0x035` | `COLOR` | M | Fill colour, already packed in the destination pixel format, and truncated to the destination pixel width: 8 bpp stores `0x12345678` as `0x78`, 16 bpp as `0x5678`, 32 bpp unchanged. With a depth code that disagrees with the surface, the byte is replicated (32 bpp surface, code `0` -> `0x78` per byte). |
| `0x038` | `DSTSIZE` | M | `height << 16 \| width` of the destination rectangle, as *counts*: `7 << 16 \| 4` fills exactly 28 pixels, `0` in either field fills nothing, and the rectangle is inclusive of the origin (`7x4 @ 5,3` covers x 5..11, y 3..6). |
| `0x039` | `SRCPS` | M | Source origin: `y << 16 \| x`. Needed for a blit: the base address stays at the surface origin and the origin is taken from here (class 0x52 folds it into the base instead). |
| `0x03a` | `DSTPS` | M | Destination origin: `y << 16 \| x`; same convention as `0x039`. |
| `0x046` | `TILEMODE` | M | Tile layout selector, see 2.2. |

### 2.1 `CONTROLMAIN` (0x01f)

| Bits | Field | Status | Meaning |
|--:|:--|:--:|:--|
| 28 | `SB_HFLIP` | I | Source horizontal flip (surface blit path only; set for the RGB->RGB path) |
| 27 | `SB_VFLIP` | I | Source vertical flip (same) |
| 20 | `SRC_DEPTH_SAME` | I | `1` = source colour depth equals destination depth; `0` = mono source |
| 17:16 | `DST_BPP_CODE` | I | Destination colour depth: `bytes_per_pixel >> 1`, i.e. `0` = 8 bpp, `1` = 16 bpp, `2` = 32 bpp |
| 14 | `YFLIP` | I | Destination vertical flip |
| 10 | `YDIR` | I | Backwards copy in y (used when source and destination overlap and the destination starts lower) |
| 9 | `XDIR` | I | Backwards copy in x (same, for the horizontal axis) |
| 6 | `SRCSLD` | I | Source solid: fill the destination from the constant `0x035` instead of reading a source surface |
| 2 | `TURBOFILL` | I | Use the fast fill path |

The blit path sets `SRC_DEPTH_SAME` and `DST_BPP_CODE`, the fill path sets
`SRCSLD | TURBOFILL`; the directional bits only appear for overlapping
same-surface copies, where the driver also reverses the start coordinates.

### 2.2 `TILEMODE` (0x046)

| Bits | Field | Status | Meaning |
|--:|:--|:--:|:--|
| 20 | `DST_TILED` | I | `1` = destination surface is `PIX_BUF_LAYOUT_TILED_16x16` |
| 0 | `SRC_TILED` | I | `1` = source surface is tiled |

Tiling is 16x16 with 16-bit elements: tile `(tx, ty)` starts at
`ty * 16 * stride + tx * 256 * bytes_per_pixel`, and inside it the offset for
`(x, y)` is `(y % 16) * 16 * bytes_per_pixel + (x % 16) * bytes_per_pixel`.
Grate computes exactly that in `sb_offset()`, and a fill into a tiled surface
with `0x20 << 20` writes the same bytes a tiled 3D render target does.

### 2.3 Fixed-point formats used by the 2D engine

None of the 2D coefficient or scale fields are IEEE floats; all are sign/magnitude
or two's-complement fixed point, and Grate packs them itself:

| Format | Encoding | Used for |
|:--|:--|:--|
| 6.12 | `(int)(x * 4096 + 0.5) & 0x3FFFF` | scaling increments |
| 2.7 | sign bit 8, magnitude in bits 7:0 (`x * 128`) | CSC coefficients (`cvr`, `cub`, `cur`, `cvb`) |
| 1.7 | sign bit 8, magnitude in bits 7:0 (`x * 128`) | CSC coefficients (`cug`, `cvg`) |
| 0.8 | `(int)(x * 256 + 0.5) & 0xFF` | initial source offsets |

### 2.4 Measured: class 0x51 behaviour

`CONTROLMAIN` (0x01f), one bit at a time, on a `16x4` `RGBA8888` surface, base
word `0x00020044` (`SRCSLD | TURBOFILL | dst_bpp_code 2`), colour `0x01020304`:

| Bit | `CONTROLMAIN` | Result |
|--:|--:|:--|
| 0 | `0x00020045` | submit completes, **nothing is written** (all 64 px keep `0xdeadbeef`) |
| 1 | `0x00020046` | **wedges the channel** (syncpoint stops, submit never completes) |
| 3 | `0x0002004c` | exact fill, no observable change |
| 4 | `0x00020054` | all 64 px written as `0x00000000`, not the colour |
| 5 | `0x00020064` | all 64 px written as `0x21c31b85`, which is not the colour |
| 7, 8 | `0x000200c4`, `0x00020144` | exact fill |
| 9 | `0x00020244` | partial: 13 of 64 px, last pixel untouched |
| 10, 11, 14 | `0x00020444`, `0x00020844`, `0x00024044` | partial: 48 of 64 px (three of four rows) |
| 15 | `0x00028044` | **wedges the channel** |
| 12, 13, 16..28 | | exact fill, no observable change in this test |

Both wedging bits were reproduced after a reboot; the kernel reports
`cdma_timeout_handler: timeout: 18 (2d_0)` and syncpoint 18 never advances, and
no user-space reset is available in this kernel, so a wedged 2D channel needs a
reboot. The single-bit sweep is therefore kept out of the default probe run and
is driven with `GR2D_PROBE_BITS`.

Other measured points, all with exact register words in the log:

* **Write order matters.** Writing the colour and `TILEMODE` *before*
  `DSTSIZE`/`DSTPS` works; the engine latches and starts on the later words. A
  fill whose trigger word is written last also completes, so the trigger does not
  have to be the first word of the block.
* **`ROPFADE` codes.** Read back with a `(src bit, dst bit)` pattern, the low byte
  is a 2-input truth table indexed `src << 1 | dst`: `0x00` -> 0, `0x33` -> `~src`,
  `0x55` -> `~dst`, `0x66` -> `src ^ dst`, `0x99` -> `~(src ^ dst)`, `0xaa` -> dst,
  `0xcc` -> src, `0xff` -> 1 - i.e. the standard ROP3 codes. `0x0f` and `0xf0`
  produced bit-position-dependent results (`ffff0f00` and `0000f0ff` over the
  eight bit positions), so those two are not a pure function of `(src, dst)` in
  this test. A fill with `0x33` writes `~colour` and with `0xcc` the colour, so
  the fill path feeds the colour register to the ROP as its source operand.
  Fade values in bits 15:8 (`0x40cc`, `0x80cc`, `0xc0cc`, `0xffcc`) did not change
  a `0xff` source into `0x00` destination copy - no fade effect was observed.
* **Direction bits.** With the driver's form (origin moved by `w-1`/`h-1` *and*
  the bit set), `XDIR` gives an exact overlapping copy to the right, `XDIR|YDIR`
  an exact diagonal one. `YDIR` with the driver's shift is **not** correct: the
  destination rows received the rows at the destination position instead of the
  source rows (`src 2,2 -> dst 2,5` read back as source rows `5 6 7 8 9 10`),
  and shifting only the destination origin gives the same result. Overlapping
  copies to the left/up without a direction bit are exact, and so are the
  right/down ones in this test, so the no-bit path did not smear here - that is
  an observation, not a guarantee.
* **Flips.** `YFLIP` (bit 14) with the destination origin moved to the last row
  is an exact vertical mirror; the bit alone writes a partial block (row 7 of the
  destination untouched). `SB_HFLIP`/`SB_VFLIP` (bits 28/27) had no effect on a
  class 0x51 copy: the sampled corners were identical to the unflipped copy.
* **Source depth.** With `SRC_DEPTH_SAME` set and an 8 bpp source into a 32 bpp
  destination, the copy moved *bytes*: four source bytes per destination word
  (`13121110 17161514 ...` from source bytes `0x10..`). With bit 20 clear (mono
  source) the first three destination pixels read `0x00000080` and the fourth kept
  its prefill, which is not enough to state the mono expansion rule.
* **Tiling.** All four linear/tiled source/destination combinations copy
  bit-exactly for class 0x51, and a tiled destination fill is exact including a
  sub-rectangle. `TILEMODE` bit 0 does **not** tile the destination; bit 20 does.

## 3. Class 0x52 - surface blit (scaling and colour conversion)

| Addr | Name | Status | Contents |
|--:|:--|:--:|:--|
| `0x000` | `SYNCPT_INCR` | R | as class 0x51 |
| `0x009` | `TRIGGER` | I | `0x38` for this class (surface blit) |
| `0x00c` | `CMDSEL` | I | `1` |
| `0x011` | `VDDA` | I | Vertical scale increment, 6.12. Clamped to `[1/4096, 64 - 1/4096]` by the driver |
| `0x012` | `VDDAINI` | M | Initial source y offset, 0.8. No effect observed at `hftype 7` (3.2) |
| `0x013` | `HDDA` | M | Horizontal scale increment, 6.12: the sampled source column is `floor(out * HDDA / 0x1000)`, clamped to the last column (3.2) |
| `0x014` | `HDDAINILS` | M | Initial source x offset, 0.8 (`ls` = limited/shifted). No effect observed at `hftype 7` (3.2) |
| `0x015` | `CSCFIRST` | M | CSC coefficients: `cvr` at 23:12 drives blue, `cub` at 11:0 drives red, both 2.7 with the sign at bit 8 (`0x180` = 3.0) |
| `0x016` | `CSCSECOND` | M | `cyx` at 31:24 (1.7) drives red and decays along x, `cur` at 23:12 adds a constant to green, `cug` at 11:0 (1.7) had no effect from a source-RGB input |
| `0x017` | `CSCTHIRD` | M | `cvb` at 23:16 and `cvg` at 15:0: neither changed the output for a source-RGB input |
| `0x01c` | `SBFORMAT` | M | `dst_format << 8 \| src_format`; `14` = BGRA8888, `15` = RGBA8888 in Grate's numbering. Both fields are 4 bits wide: `0x10`/`0x11` as source behaved exactly like `0x00`/`0x01`. `15 -> 15` is bit exact. |
| `0x01d` | `CONTROLSB` | M | `hftype` at 23:20, `vfen` at 18, `vftype` at 19:16 (see 3.1 and 3.3) |
| `0x01e` | `CONTROLSECOND` | ? | zero |
| `0x01f` | `CONTROLMAIN` | I | as class 0x51, plus the flip bits 28/27 |
| `0x02b` | `DSTBA` | R | destination base, already offset by `sb_offset(dst, dx, dy)` |
| `0x02e` | `DSTST` | R | destination stride |
| `0x031` | `SRCBA` | R | source base, offset by `sb_offset(src, sx, sy)` |
| `0x033` | `SRCST` | R | source stride |
| `0x037` | `SRCSIZE` | M | `height << 16 \| width`, but **the two fields count differently**: width is an exclusive count, height is inclusive. `31x15` covers columns 0..30 and rows 0..15; `10x6` covers 10 columns and 7 rows. Grate's `-1` on both therefore under-copies one column. |
| `0x038` | `DSTSIZE` | M | Same encoding and the same width/height asymmetry as `0x037`. |
| `0x046` | `TILEMODE` | I | as class 0x51 |
| `0x048` | `SRCBA_SB_SURFBASE` | I | duplicated source base for the surface-blit datapath |
| `0x049` | `DSTBA_SB_SURFBASE` | I | duplicated destination base for the surface-blit datapath |

Two differences from class 0x51 are worth noting, both from comparing the two
push sequences:

* the surface blitter takes the *starting position* through the base addresses
  (`sb_offset()` folds `sx`/`sy` and `dx`/`dy` into them, with `yflip` adding
  `pitch * dst_height`) and through the 0.8 initial offsets, so it has no `SRCPS`
  or `DSTPS` register; class 0x51 writes those instead;
* class 0x51 writes both `0x033` and `0x034`, and `0x033` is the one its copy
  datapath uses (2), so the two classes agree on the effective source stride
  register; the extra `0x034` write in 0x51 has no observed effect.

### 3.1 Scale-factor classes (`CONTROLSB`)

`hftype`/`vftype` select a filtering mode, and `hfen`/`vfen` gate the filtering
entirely. Grate picks them from the inverse scale factor alone:

| inverse scale | `hftype` | `vftype` |
|:--|--:|--:|
| not filtered (`hfen`/`vfen` = 0) | 7 | 0, with `vfen` forced to 0 |
| 1.0 | 7 | 0, with `vfen` cleared |
| < 1.0 (magnification) | 0 | 0 |
| 1.0 .. 1.3 | 1 | 1 |
| 1.3 .. 2.0 | 3 | 2 |
| >= 2.0 (minification) | 6 | 3 |

A value outside `[1/4096, 64 - 1/4096)` clamps the increment and clears the
corresponding enable, so the engine copies in that axis instead of scaling.

The vertical path also adjusts the heights it programs: without filtering it
subtracts 1 from source and destination height, with filtering 2, and clamps at
0 - the increment applies to the span *between* the first and last output rows.

The colour-conversion matrix is programmed to the identity (`cvr = cub = cyx = 1`,
everything else 0) for RGB->RGB, which is why a surface blit between two
`RGBA8888` surfaces is bit exact.

### 3.2 Measured: geometry, scaling, tiling and colour conversion

All of the following used `SBFORMAT = 0x0f0f`, `CONTROLMAIN = 0x18020000`
(`SB_HFLIP | SB_VFLIP | dst_bpp_code 2`) and `CONTROLSB = 0x00700000`
(`hftype 7`) unless stated otherwise.

* **1:1 copy is bit exact.** A `32x16` `RGBA8888` source and destination copy
  matched in all 496 pixels the engine wrote, including with the 2.7 identity
  matrix. This also confirms the size-word behaviour: `SRCSIZE = DSTSIZE = 31x15`
  wrote columns 0..30 and rows 0..15.
* **Scaling is a floor of the running position.** Reading the source pixel index
  back out of a ramp source, with `HDDA` in 6.12 and the destination starting at
  the surface origin: `HDDA = 0x1000` -> `0 1 2 ... 15`; `0x0800` (2x) ->
  `0 0 1 1 2 2 3 3`; `0x2000` (2x down) -> `0 2 4 6 8 10 12 14`; `0x0aab` (1.5x) ->
  `0 0 1 2 2 3 4 4 5 6 6 7`; `0x1800` (1.5x down) -> `0 1 3 4 6 7 9 10`;
  `0x14cd` (1.3x) -> `0 1 2 3 5 6 7 7 7 7`. That is
  `src = floor(out * HDDA / 0x1000)`, clamped to the last source column: at 2x
  down the final output repeats source 14 instead of running to 15, and the 1.3x
  case pins at 7.
* **The 0.8 initial offsets did not move the first sample.** `VDDAINI` (0x012)
  and `HDDAINILS` (0x014) set to `0x40`, `0x80` and `0xc0` with `HDDA = 0x1000`,
  and `0x40` again at `HDDA = 0x0800`, all produced the same first sample as the
  zero value. Scoped negative: this was measured with `hftype 7`; whether the
  initial offset applies when a filter is enabled is untested.
* **Tiled surfaces, surface origin.** `lin->lin`, `tiled->lin`, `lin->tiled` and
  `tiled->tiled` are all bit exact for a `16x8` blit from the surface origin,
  using `TILEMODE` bit 0 for the source and bit 20 for the destination.
* **Tiled surfaces, sub-rectangle origin.** `8x4` from `src 5,3` to `dst 7,2`
  with a tiled *source* read the wrong pixel (`a04d0789`, which is pattern pixel
  `17,0`, instead of `a3213729`), and with a tiled *destination* the destination
  pixel was not written at all. Origin 0 works, so the tiled addressing used by
  the 0x52 path for a non-zero origin is still unknown.
* **Colour conversion.** With `cvr = cub = cyx = 0x180` (3.0 in 1.7 fixed point)
  and everything else zero, an `aa000302` source read back as `aa000336`: red and
  blue tripled with a `+6` offset, green untouched. Per coefficient
  (`0x015`/`0x016`/`0x017`), starting from 0 for all others: `cvr` at 23:12 of
  `0x015` drives **blue**, `cub` at 11:0 of `0x015` drives **red**, `cur` at 23:12
  of `0x016` adds a constant to **green**, and `cyx` at 31:24 of `0x016` drives
  **red** and decays along x (the source row ramp in green was unaffected).
  `cvg`, `cvb` and `cug` produced `0x000000` output from this source. The identity
  matrix is therefore `cvr = cub = cyx = 0x80` (1.0), not `0x180` - programming
  `0x180` is what Grate's YUV defaults do, and it scales red and blue by three.

### 3.3 Measured: `hftype`

`hftype` (bits 23:20 of `0x01d`) with a 2x magnification of an 8-pixel ramp whose
red channel is `x * 8 + 1`, read back as red per destination pixel:

| `hftype` | `CONTROLSB` | red for destination x = 0..7 |
|--:|--:|:--|
| 0 | `0x00000000` | `01 04 09 0d 11 15 19 1d` |
| 1 | `0x00100000` | `01 05 08 0d 11 15 19 1d` |
| 2 | `0x00200000` | `03 05 09 0d 11 15 19 1d` |
| 3 | `0x00300000` | `04 07 0a 0d 11 15 19 1d` |
| 4 | `0x00400000` | `06 08 0b 0e 11 15 19 1d` |
| 5 | `0x00500000` | `07 07 0d 0d 15 15 1d 1d` |
| 6 | `0x00600000` | `09 09 0e 0e 15 15 1d 1d` |
| 7 | `0x00700000` | `01 01 09 09 11 11 19 19` |

`7` is point sampling (each source pixel duplicated), which is why a 1:1 copy
with `hftype 7` is bit exact. `0` to `6` are two-tap blends: they produce values
that are not in the source ramp, and `5`/`6` produce exact duplicate pairs where
the others do not. The tap weights are not resolved yet.

## 4. Trigger values

| Class | Trigger | Cmdsel | `CONTROLMAIN` | Operation |
|:--|:--|:--|:--|:--|
| 0x51 | `0x3A` | 0 | `SRCSLD \| TURBOFILL` | fill / clear from the constant colour |
| 0x51 | `0x3A` | 0 | `SRC_DEPTH_SAME \| DST_BPP_CODE` (+ flip/direction bits) | copy between two surfaces of equal bytes-per-pixel |
| 0x52 | `0x38` | 1 | (see 3.1) | scaled/colour-converted surface blit |

Within class 0x51 the trigger does **not** select the operation: fill and blit
share `0x3A`/`0` and are told apart by `CONTROLMAIN`. Across the two classes the
trigger value does differ, but the class has to be written with `setclass`
anyway, so the trigger alone never identifies an operation.

## 5. Gaps

* **The rest of both register blocks.** Everything above `0x049` is unmapped, and
  so is the range `0x001..0x008`, `0x00d..0x010`, `0x018..0x01b`, `0x021..0x02a`.
  Grate never touches them. Whether the 2D engine has a second output surface, a
  separate mask/alpha input, or a dither/AA control in that space is unknown.
* **A fade coefficient.** The ROP half of `ROPFADE` is now measured (2.4), but no
  value in bits 15:8 changed the output of a `0xff` source into a `0x00`
  destination. Either the fade input lives elsewhere, needs an enable bit, or is
  not a straight blend of source and destination.
* **ROP codes `0x0f`/`0xf0`.** These two produced bit-position-dependent results
  and therefore are not a pure function of `(src, dst)`. A three-input truth
  table (with pattern or mask) would explain that; untested.
* **The meaning of `CONTROLMAIN` bits 0, 4, 5, 9, 10, 11 and 14 in a fill.** Bit 0
  suppresses the write, bit 4 forces zeros, bit 5 writes a fixed pattern-like
  value, and 9/10/11/14 write partial rectangles, but the fields those bits
  belong to are not identified. Bits 1 and 15 wedge the channel and are not
  worth probing further without a reset path.
* **Backwards copy in y.** `YDIR` with the driver's origin shift does not produce
  the expected row mapping (2.4), so either the field needs a different origin
  convention or the driver's overlap handling is wrong in that direction.
* **Tiled sub-rectangle addressing in class 0x52.** Origin-0 tiled blits are
  exact, non-zero origins are not.
* **Mono source expansion** (`SRC_DEPTH_SAME` clear). Three destination pixels of
  `0x00000080` from 8 bpp source bytes `0x10..` do not fit any obvious rule yet.
* **Filter tap weights for `hftype` 0..6**, and whether `VDDAINI`/`HDDAINILS`
  matter once a filter is enabled (3.2, 3.3).
* **`CONTROLSECOND` (`0x01e`).** Written as 0 in both paths; on the 3D side the
  same "second" word carries the depth test and is not zero, so a 2D equivalent
  may exist and default off.
* **CRTC/scanline synchronisation.** Whether the engine can sync a 2D operation
  to a display scanline (the `0x52` block has no obvious register for it) is not
  established.
* **The `SBFORMAT` numbering.** `14`/`15` are the only two values Grate exercises,
  and it uses them for BGRA8888/RGBA8888. Whether the field shares the 3D
  `PIXEL_FORMAT_*` table (`0x0d` = RGBA8888 there, not `0x0f`) is untested.

## 6. Where the numbers come from

`src/libhost1x/host1x-gr2d.c` holds three operations - `host1x_gr2d_clear_rect()`
(fill), `host1x_gr2d_blit()` (class 0x51 blit) and
`host1x_gr2d_surface_blit()` (class 0x52) - and every address above appears there
as the operand of a CDMA `mask`/`nonincr` instruction. The 3D engine's register
blocks are in [[GR3D Registers]]; the general MMIO layout is in
[[MMIO Registers]].

Rows marked **M** come from `tests/host1x/gr2d-probe.c`, which builds the push
buffer by hand (so any register, any word and any write order can be varied) and
reads every result back out of the mmapped surface. `tests/host1x/gr2d-probe.sh`
builds it and records a full run in `tests/host1x/gr2d-probe.log`; every measured
line in that log names the exact register words it used. The probe refuses to
submit when a health check shows the 2D channel is stuck, and the register sweeps
that can wedge it are excluded from the default run.

### 6.1 Where the remaining addresses would have to come from

The blob is the obvious second source, and it does not give them up statically.
`subprojects/Linux_for_Tegra/libnvddk_2d_v2.so` builds its command stream through
the `NvRmStream*` API - `NvRmStreamPushSetClass` is imported - and contains **no
2D register literals at all**: not one `#0x3a` or `#0xcc` immediate in the
disassembly, and no matching word in `.rodata`. The `libnvddk_2d.so` and
`libnvrm_graphics.so` images are the same, and `libnvrm_graphics.so` exports only
the CDMA helpers (`NvRmStreamInit`, `NvRmStreamEnd`, `NvRmStreamPushIncr`,
`NvRmStreamPushSetClass`, `NvRmStreamPushWaitLast`) - there is no register table
to recover from that library either. So the register values are computed or
taken from a structure that is filled at run time, not tabled in the image.

Two routes remain, both external to this tree:

* capture a real 2D stream - the 2D DDK needs a working downstream `nvrm` stack,
  which this device does not have (the assembler logs `****nvrm_init failed****`
  because the AR20 kernel runs the upstream driver), so this needs a stock L4T
  image or a `record-replay` style shim in front of the channel;
* disassemble the 2D HAL in `libnvrm_graphics.so`, where the class/opcode
  plumbing lives, and reconstruct the register table from the call sites.

Until one of those happens, sections 2 and 3 are the complete set of 2D
registers with evidence behind them.
