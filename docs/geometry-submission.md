# Tegra 2 (AR20) - geometry submission (IDX)

**Status.** Reference. Addresses, bit positions and values are read off the
command streams Grate and the blob submit. Fields that have not been isolated are
marked `unknown`.

**Scope.** The `IDX` block at `0x100`..`0x126`: attribute buffers and formats, the
read/write masks, the index buffer and the draw words. The same registers with
per-field status markers are in [[GR3D Registers]] §2; the draw job itself is in
[[Command Stream]].

| Offset | Description |
|---:|:--|
| `0x100`..`0x1ff` | attribute buffer base addresses and format descriptions |
| `0x120` | input/output buffer bit masks |
| `0x121` | index buffer base address |
| `0x122` | drawing configuration |
| `0x123` | number of drawing elements |

## 1. Attribute buffers (`0x100`..`0x1ff`)

Two consecutive words describe each of the 16 input attribute buffers: the first
word is the memory address, the second the format description.

**First word**

| Bits | Meaning |
|-----:|:--|
| 0..31 | memory base address |

**Second word**

| Bits | Meaning |
|-----:|:--|
| 0..3 | attribute format (component type) |
| 4..7 | attribute size (component count) |
| 8..31 | attribute stride, in bytes |

The measured word `0x0000104d` is a `vec4` float32 attribute: format `0xd`, size
4, stride 16. An earlier revision of this table gave the size field as 4..6 and
the stride as 8..19; neither narrower bound is established, and the size field has
to be at least 4 bits to hold the value 4. The `type` field itself is measured across
all fifteen codes; the `size` and `stride` boundaries are not
(see section 1.1).

The address word is a byte address and the hardware adds nothing to it: the
relocation the driver writes is the whole address. Grate currently builds that
relocation with `attr->bo->offset` as the *offset* argument of
`HOST1X_PUSHBUF_RELOCATE()`, which already adds the BO's own offset, so a BO
that does not start at offset 0 would be addressed twice as far in. That is a
suspected driver bug and says nothing about the hardware address behaviour; the
probe passes 0 and 0x30 and the hardware takes them literally.

## 1.1 Attribute format conversion (measured)

All fifteen codes the header defines are present and all fifteen draw when
written to the type field; none was rejected and none blanked the triangle, so
"14 formats" in earlier notes counted 0..13. The measurement is
`tests/host1x/idx-probe.c`, recorded in `tests/host1x/idx-probe.log`:

* only the four type bits of `ATTRIB_MODE` vary; `size` stays 4 and `stride`
  stays 16, the position attribute and its data are the known-good ones, and the
  draw is `DRAW_PARAMS = 0xec000000`, `DRAW_PRIMITIVES = 0x00200000`;
* all three vertices carry identical bytes, so the interpolated colour is the
  converted attribute and interpolation cannot explain a difference;
* the render target is RGBA8888, so a channel of `0xff` means ">= 1.0" and
  `0x00` means "<= 0.0". The clamp is observed at the target; it is not
  localised to the fetch;
* component 4 was held at the format's encoding of 1.0 in every run, so only
  components 1..3 carry probe values.

Readback calibration through the whole path, with a float32 attribute and a
solid colour: `0.0 -> 0x00`, `0.125 -> 0x20`, `0.25 -> 0x40`,
`0.375 -> 0x60`, `0.5 -> 0x7f`, `0.625 -> 0x9f`, `0.75 -> 0xbf`,
`1.0 -> 0xff`. That is `round(v * 255)` to within about one LSB, which the
varying stage costs. Single 8-bit samples therefore carry a +-1 LSB
uncertainty; the rules below that matter come from sweeps over 8-bit inputs,
where the whole sweep rather than one sample decides the answer.

| Code | Name | Measured conversion | Evidence |
|--:|:--|:--|:--|
| 0 | `ubyte` | `float(x)`, unnormalised | `0x01` and every larger value read back `0xff`; the value is not divided by 255 |
| 1 | `ubyte-norm` | `x / 255` | exact identity over `00,01,02,04,10,40,7e,7f,80,81,bf,c0,fe,ff` |
| 2 | `sbyte` | `float((int8) x)`, unnormalised | `0x80`..`0xff` read back `0x00`; `0x10`, `0x40`, `0x7f` read back `0xff` |
| 3 | `sbyte-norm` | `(2x + 1) / 255` | sweep `00..08,10,20,3e..41,7c..7f,80..84,fe,ff`: `00 -> 01`, `01 -> 03`, `02 -> 05`, `3f -> 7f`, `40 -> 81`, `7f -> ff`, `80..ff -> 00`. Not `max(x / 127, -1)`: `0x00` is not zero |
| 4 | `ushort` | `float(x)` | `0x0001` reads back `0xff` |
| 5 | `ushort-norm` | `x / 65535` | `0x8000 -> 0x7f`, `0x4000 -> 0x40`, `0x1000 -> 0x10` |
| 6 | `sshort` | `float((int16) x)` | `0x8000`, `0xffff` -> `0x00`; `0x4000` -> `0xff` |
| 7 | `sshort-norm` | `(2x + 1) / 65535` | `0x4000 -> 0x7f`, `0x1000 -> 0x20`, `0xffff -> 0x00`; transition sweep in section 1.3 |
| 8 | `uint` | `float(x)` | `0x00000001` reads back `0xff` |
| 9 | `uint-norm` | `x / 0xffffffff` | `0x80000000 -> 0x7f`, `0x00010000 -> 0x00` |
| 10 | `sint` | `float((int32) x)` | `0x80000000` and `0xffffffff` -> `0x00` |
| 11 | `sint-norm` | `x / 0x7fffffff` | `0x7fffffff -> 0xff`, `0x80000000 -> 0x00` |
| 12 | `fixed16` | `(int32) x / 65536`, signed 16.16 | `0x00008000 -> 0x7f` (0.5), `0x00010000 -> 0xff` (1.0), `0xffff8000 -> 0x00` (-0.5), `0x7fff0000 -> 0xff`, `0x80000000 -> 0x00` |
| 13 | `float32` | as stored | `0.25 -> 0x40`, `0.5 -> 0x7f`, `0.75 -> 0xbf`, `-0.5 -> 0x00`, `1.5 -> 0xff`, `0.1 -> 0x1a`, `0.2 -> 0x33`, `0.3 -> 0x4d` |
| 14 | `float16` | IEEE half, widened | `0x3800 -> 0x7f` (0.5), `0x3c00 -> 0xff` (1.0), `0xb800 -> 0x00` (-0.5), `0x3400 -> 0x40` (0.25), `0x3801 -> 0x7f` |

Two rules summarise the normalised integer formats, and both differ from the
GL mapping. Unsigned is `x / (2^n - 1)`; signed is `(2x + 1) / (2^n - 1)`, a
half-LSB offset that makes `0x00` convert to `1/255` rather than to zero while
the most negative pattern still converts to exactly `-1.0`.

What this does **not** establish: the conversion when `size` is 1..3, any
stride other than 16, Inf/NaN handling, and whether `type` is exactly four
bits - only 0..14 were written, and those are all the values an
`ATTRIB_MODE` with `size` = 4 can reach.

## 1.2 Component counts and missing components (measured)

`ATTRIB_MODE` bits 4..7 are a **count**, and that is now measured rather than
inferred from one working word: writing 0, 1, 2, 3 and 4 with every other bit
of `0x0000104d` unchanged supplies 0, 1, 2, 3 and 4 components. The experiment
is `comp-f32` and `comp-u8n` in `tests/host1x/idx-probe.c`:

* the same 16 attribute bytes are used for every count; the two data sets
  differ only in the words that sit after the supplied components;
* all three vertices carry identical bytes, so interpolation cannot explain a
  difference;
* `size` 4 with both sets is the control: there the trailing words do reach the
  output (`a` = `0x20` with set a, `0x60` with set b), which proves the sentinel
  words sit exactly where the next components would be fetched from;
* an attribute whose fourth component is 0 with full red in the first reads
  back `000000ff`, so nothing in this path blends with alpha and the RGB
  channels are the converted attribute rather than a blend with the clear
  colour.

| `size` | supplied | r, g, b, a (set a) | r, g, b, a (set b) | missing components |
|--:|:--|:--|:--|:--|
| 0 | none | `00 00 00 ff` | `00 00 00 ff` | all four are (0, 0, 0, 1) |
| 1 | comp 1 | `40 00 00 ff` | `40 00 00 ff` | comps 2..4 are (0, 0, 1) |
| 2 | comps 1, 2 | `40 7f 00 ff` | `40 df 00 ff` | comps 3, 4 are (0, 1) |
| 3 | comps 1..3 | `40 7f bf ff` | `40 df 9f ff` | comp 4 is 1.0 |
| 4 | comps 1..4 | `40 7f bf 20` | `40 df 9f 60` | none |

The float32 set a is `0.25, 0.5, 0.75, 0.125` and set b is
`0.25, 0.875, 0.625, 0.375`; ubyte-norm set a is `40 80 c0 20` and set b is
`40 e0 a0 60`, whose conversion is an exact identity, so both tables coincide.

**The fill value for an unsupplied component is (0, 0, 0, 1)**: components the
attribute does not supply read as zero, except the fourth, which reads as 1.0.
Two properties make this a fill rather than a fetch: the result is identical
for both data sets at every count below 4, so it does not follow the memory
after the supplied components, and it is identical for float32 and for
ubyte-norm, so it is not a per-format artefact. It is also not a copy of
another component - a copy would have changed with set b. Whether the fill is
applied at the fetch or later in the vertex pipeline is not localised by this
experiment; what a vertex program reads is (0, 0, 0, 1).

`size` 0 supplying nothing is the observation that rules out a count-minus-one
encoding: under that encoding 0 would have meant four components, and the
control data would have reached the output.

Established for codes 0 and 13 only (`float32`, `ubyte-norm`), for `size` 0..4
and stride 16. Values of `size` above 4 and other formats are untested.

## 1.3 `sshort-norm` transition points (measured)

The `sshort-norm` conversion is `(2x + 1) / 65535` (section 1.1). The 8-bit
readback cannot show that value directly, but it does show the input codes at
which the output byte changes, which is the sharpest statement this path
supports. `sshort-norm-transitions` and its control
`ushort-norm-transitions` in `tests/host1x/idx-probe.c` find each transition by
bisection over the nonnegative half and then re-read both sides of it.

| output byte | `sshort-norm` input | `ushort-norm` input (control) |
|--:|:--|:--|
| `0x01` | `0x0040` (64) | `0x0080` (128) |
| `0x20` | `0x0fc0` (4032) | `0x1f80` (8064) |
| `0x40` | `0x1fc0` (8128) | `0x3f80` (16256) |
| `0x60` | `0x2fbf` (12223) | `0x5f7f` (24447) |
| `0x7f` | `0x3f3f` (16191) | `0x7e7f` (32383) |
| `0x80` | `0x403f` (16447) | `0x807e` (32894) |
| `0xa0` | `0x503f` (20543) | `0xa07e` (41086) |
| `0xc0` | `0x603f` (24639) | `0xc07e` (49278) |
| `0xe0` | `0x703e` (28734) | `0xe07d` (57469) |
| `0xff` | `0x7fbe` (32702) | `0xff7d` (65405) |

**The control is what ties the table to the fetch.** `ushort-norm` converts as
`y / 65535`, so the same converted value sits at `y = 2x + 1` for a signed input
`x`. That is where the measured unsigned transitions land: `2 * 12223 + 1 =
24447`, `2 * 16191 + 1 = 32383`, `2 * 16447 = 32894`, `2 * 20543 + 1 = 41087`
(measured 41086), `2 * 32702 + 1 = 65405`. Two different formats therefore
produce the same output byte at the same converted value, which is the evidence
that the conversion rule above is the fetch's business rather than the
readback's.

**The staircase, and what it is not.** Each output level spans 128 input codes,
as 32768 codes over 256 levels requires, and the first level is half as wide
because the ramp starts at zero. The one exception is the step across
`0x7f -> 0x80`, which spans 256 (16191 to 16447), so that level is twice as
wide. The phase is otherwise not constant either: the transitions below `0x80`
sit at `128k - 64` and those at or above `0x80` at `128k + 63`, so a single
affine `(2x + 1) / 65535` with one rounding step would predict 8160 for `0x40`
and 16384 for `0x80`, not 8128 and 16447. Since the unsigned control shows the *same* phase at twice the input, it
is not part of the signed conversion. Which later stage produces it is not
localised here; the calibration in section 1.1 already established about one LSB
of uncertainty for a single 8-bit sample, and this data narrows the transfer
function at the 10 sampled points without attributing the shape to a particular
rounding stage.

Every one of the twenty transitions was re-read on both sides after the bisection
and reproduced, so the positions are stable within a run.

Representative negatives all read back `0x00`: `0x8000` (-32768), `0x8001`
(-32767), `0xc000` (-16384), `0xff00` (-256), `0xfffe` (-2) and `0xffff` (-1).
The coarse scan across the positive half is in the log; `0x4000` (16384) reads
back `0x7f`, the code below the one level that sits at 0.5.

## 2. Input/output masks (`0x120`)

The masks select which attribute buffers are loaded from DRAM into the VPE and
which output buffers the vertex shader may write - the engine skips the
corresponding fetches and stores.

| Bits | Meaning |
|-----:|:--|
| 0..15 | output buffer write-enable mask |
| 16..31 | input buffer read-enable mask |

## 3. Index buffer (`0x121`)

| Bits | Meaning |
|-----:|:--|
| 0..31 | memory base address of the index buffer |

## 4. Drawing configuration (`0x122`)

How the VPE interprets the input vertices: primitive type and whether an index
buffer is used.

| Bits | Meaning |
|-----:|:--|
| 24..26 | primitive type |
| 27 | flat-shade last |
| 28..29 | index buffer type |

## 5. Element count (`0x123`)

| Bits | Meaning |
|-----:|:--|
| 20..31 | number of elements, minus 1 |
