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
to be at least 4 bits to hold the value 4. The `type` field is measured across all
fifteen codes, `size` is a component count and `stride` a byte count whose
per-vertex effect is measured (sections 1.1, 1.2 and 1.4); only the exact bit
boundaries of `size` and `stride` rest on the working word rather than on a bit
sweep.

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
another component - a copy would have changed with set b. What a vertex
program reads is (0, 0, 0, 1).

**The fill is already there when the position export reads it.** The colour
varying only shows what reached the fragment stage, so `fill-position` repeats
the measurement with the attribute routed to `o0` instead: both instructions of
the vertex program are changed to read attribute 1 (the low byte of the second
instruction word is the attribute index, `0x0040010d` instead of `0x0040000d`),
and attribute 1 is given component count 2 while the two words after the
two supplied ones are `z` = 1.0 and `w` = 0.0. Three draws:

| component count | bytes at comps 3, 4 | drawn pixels | bbox |
|--:|:--|--:|:--|
| 2 | `z` = 1.0, `w` = 0.0 | 8192 | x 64..191, y 48..174 |
| 4 | `z` = 0.0, `w` = 1.0 | 8192 | x 64..191, y 48..174 |
| 4 | `z` = 1.0, `w` = 0.0 | 0 | - |

The third row is the control: with four components the same bad `w` is fetched
and the triangle disappears, which proves those bytes are exactly where
components 3 and 4 are read from. The first row draws the known-good triangle,
so with two components the missing `z` and `w` cannot have come from memory; the
vertex program got (0, 1) there. The fill is therefore available at, or before,
the vertex program's input, and it is not something the varying or interpolation
path introduces. It does not separate the fetch from a later VPE stage, and both
exports in this experiment read the same filled value, so the exact stage inside
the vertex front end is still unlocalised.

`size` 0 supplying nothing is the observation that rules out a count-minus-one
encoding: under that encoding 0 would have meant four components, and the
control data would have reached the output.

**It holds for every conversion family tested.** `fill-formats` repeats the
count-1 and count-3 measurements, with the count-4 control, for one
unnormalised integer format, two normalised byte formats, `fixed16` and
`float16`. The trailing words differ between set a and set b in every case, so a
fetched component would show up:

| format | code | size 1, set a | size 1, set b | size 3, set a | size 3, set b | comp 4 at size 4 |
|:--|--:|:--|:--|:--|:--|:--|
| `ubyte-norm` | `0x1` | `40 00 00 ff` | `40 00 00 ff` | `40 80 c0 ff` | `40 e0 a0 ff` | `20`, `60` |
| `sbyte-norm` | `0x3` | `41 00 00 ff` | `41 00 00 ff` | `41 81 c1 ff` | `41 a1 e1 ff` | `21`, `61` |
| `uint` | `0x8` | `ff 00 00 ff` | `ff 00 00 ff` | `ff 00 00 ff` | `ff ff ff ff` | `00`, `00` |
| `fixed16` | `0xc` | `40 00 00 ff` | `40 00 00 ff` | `40 7f bf ff` | `40 9f 7f ff` | `10`, `20` |
| `float16` | `0xe` | `40 00 00 ff` | `40 00 00 ff` | `40 7f bf ff` | `40 af 7f ff` | `20`, `40` |

The values are r, g, b, a of the readback word, which is little-endian with red in
the low byte. Every size-1 row is identical for both data sets, so components 2
to 4 do not follow memory; every size-3 row has the fourth component at `ff` for
both sets while the size-4 rows take it from memory. The `uint` row is the
unnormalised case: `1` passes through as 1.0 and `0` as 0, so set b puts `ff`
where components 2 and 3 would be fetched and the size-1 draw still reads
`(1, 0, 0, 1)`. The fill therefore survives conversion: the same (0, 0, 0, 1) is
supplied before the type conversion runs for all five families.

Established for codes 0, 1, 3, 8, 12, 13 and 14 (`float32`, `ubyte`, `ubyte-norm`,
`sbyte-norm`, `uint`, `fixed16`, `float16`), for `size` 0..4 and stride 16. The
other eight codes, `size` above 4 and other strides were not tested for the fill.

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

## 1.4 Attribute address calculation (measured)

The pointer, the stride and the vertex number combine as

```
address(attribute n, vertex v) = base[n] + offset + v * stride[n]
```

Every term is a byte quantity and every term is measured:

| Term | Where it comes from | Evidence |
|:--|:--|:--|
| `base[n]` | the address word of attribute `n`, at `0x100 + 2n` | the tests relocate `0x400` and the bytes at `0x400` are the ones fetched; the hardware adds nothing to the word (section 1) |
| `offset` | low bits of the same address word | section 1.5: +4, +8, +12, +16 and +20 move the fetch by that many bytes |
| `v` | the vertex the element fetch produced | the same section shows `DRAW_PARAMS.FIRST` does not add to it in this configuration |
| `stride[n]` | bits 8..31 of the attribute's mode word | the table below |

The stride is a **byte** count, not a word or component count: with a `vec4`
float32 element (16 bytes) programming 32, 64 and `0x100` moved the second vertex
to `base + 32`, `base + 64` and `base + 0x100`, not to four or sixteen times
those. It is **not clamped**: strides of 4, 8 and 12 - all smaller than the
element - fetch from inside the first record and return overlapping words. And a
stride of **zero is a broadcast**, not packed data: all three vertices read the
same bytes at the base address and the packed records after them are never
fetched.

The measurement writes records with red, green and blue vertex colours at
16-byte spacing from `0x400` and leaves the rest of the buffer at a sentinel word
whose every channel is 0.0625 (reads back `10`), so a fetch through the
programmed stride lands on something recognisable. The three sample points are
the vertices of the known-good triangle itself, read back through the tile walk
the `sample` test calibrates: the tile is sixteen 4x4 blocks running down the
tile first and then across, and only that order decodes the triangle without a
background pixel inside a scanline.

| stride | bytes fetched for v0, v1, v2 | readback v0 / v1 / v2 | what was fetched |
|--:|:--|:--|:--|
| 0 | `400`, `400`, `400` | `ff0000ff` three times | record 0 for every vertex |
| 4 | `400`, `404`, `408` | `ff0103fc` / `07f90403` / `fc04f903` | 4th, 8th byte of record 0 |
| 8 | `400`, `408`, `410` | `ff0003fc` / `ff00fc03` / `ff00fc03` | second vertex inside record 0 |
| 12 | `400`, `40c`, `418` | `fc0103fd` / `03f904fc` / `0304f907` | spans records 0 and 1 |
| 16 | `400`, `410`, `420` | `ff0301fc` / `ff04f903` / `fff90403` | records 0, 1, 2 |
| 20 | `400`, `414`, `428` | `fc0103ff` / `03f904ff` / `1313f9ff` | record 0, then two shifted reads |
| 32 | `400`, `420`, `440` | `fd0100fc` / `fcf90003` / `16131013` | record 0, record 2, sentinel |
| 64 | `400`, `440`, `480` | `fc0000fc` / `13101013` / `13101013` | sentinels for v1 and v2 |
| 256 | `400`, `500`, `600` | `fc0000fc` / `13101013` / `13101013` | sentinels for v1 and v2 |

The readback word is little-endian with red in the low byte, so `ff0000ff` is
full red and `13101013` is the sentinel. The observed values match the byte
addresses in the second column exactly, including the partial records at stride
4, 8 and 12, which is what makes this a measurement of `v * stride` rather than
of a coincidence between two layouts.

Only the colour attribute's stride was varied; the position attribute kept the
known-good stride 16 throughout, and the geometry did not change at any stride,
so the stride is per attribute (section 1.7). The draw is the indexed one the
library submits, so `v` is the vertex number the element fetch produced rather
than a draw-order counter.

## 1.5 Attribute pointer offsets and the first-vertex field (measured)

Adding a byte offset to an attribute's address word moves the fetch by exactly
that many bytes, for every vertex, and for any granularity down to one byte:

| pointer | readback v0 / v1 / v2 | what v0 fetched |
|--:|:--|:--|
| `400` | `ff624222` / `ffbf9f7f` / `fffcdcdb` | `r, g, b, a` of record 0 |
| `404` | `80ff6242` / `deffbf9f` / `fdfffcdc` | `g, b, a` of record 0, `r` of record 1 |
| `408` | `a080ff62` / `dfdeffbf` / `fdfdfffc` | `b, a` of record 0, `r, g` of record 1 |
| `40c` | `c0a080ff` / `fedfdeff` / `fefdfdff` | `a` of record 0, `r, g, b` of record 1 |
| `410` | `ffc0a080` / `fffedfde` / `fffefdfd` | record 1 |
| `414` | `ddffc0a0` / `fbfffedf` / `16fffefd` | `g, b, a` of record 1, `r` of record 2 |

The records here are float32 `(0.125, 0.25, 0.375, 1)`, `(0.5, 0.625, 0.75, 1)`
and `(0.875, 0.875, 1, 1)` at 16-byte spacing, so `ff624222` is `(22, 42, 62,
ff)` - `r`, `g`, `b`, `a` of the first record - and `80ff6242` is that record
shifted by one component. The pointer offset and the stride compose additively:
every vertex's fetch starts at `base + offset` and advances by the stride from
there.

**`DRAW_PARAMS` bits 0..23 do not move the attribute fetch.** Writing 1 and 2
into them (draw words `ec000000`, `ec000001`, `ec000002`) with the same pointer,
stride and data gives bit-identical readback for all three vertices:

| draw word | pointer | readback v0 / v1 / v2 |
|:--|--:|:--|
| `ec000000` | `400` | `ff624222` / `ffbf9f7f` / `fffcdcdb` |
| `ec000001` | `400` | `ff624222` / `ffbf9f7f` / `fffcdcdb` |
| `ec000002` | `400` | `ff624222` / `ffbf9f7f` / `fffcdcdb` |
| `ec000001` | `410` | `ffc0a080` / `fffedfde` / `fffefdfd` |
| `ec000000` | `420` | `fdfddddd` / `fcfcfbfb` / `16161616` |

So in this configuration the two adjustments do not compose, they do not overlap,
and only the pointer has an effect: the first-vertex field is not an attribute
address contribution here. This is scoped to the indexed draw the library
submits (`0xec000000`, index buffer at `0x121`); whether the field selects a
starting vertex in some other index mode is untested, and the field's documented
position in `DRAW_PARAMS` is not contradicted by this - the attribute fetch
simply does not use it. A driver cannot use it to advance attributes; it has to
advance the pointer, one stride per vertex.

## 1.6 Alignment (measured)

No tested format has an alignment requirement. The fetch is byte-granular: the
same address word with 1, 2 or 3 added returns the bytes starting there.

| format | pointer offsets | result |
|:--|:--|:--|
| `ubyte-norm` (`0x1`) | `400`, `401`, `402`, `403` | `ff312111`, `5aff3121`, `5a5aff31`, `5a5a5aff`: each byte shifted by one, with the sentinel byte `5a` filling in |
| `ushort-norm` (`0x5`) | `400`, `401`, `402` | `ffbf7f7f`, `5bffbf7f`, `5affbf7f`: odd offsets mix the two bytes of each component |
| `float32` (`0xd`) | `400`, `401`, `402`, `403`, `404` | `ff624222`, `ff000000`, `ff000000`, `ff0000ff`, `ffff6242` |

The float32 rows need the follow-up: a one-byte shift turns well-formed floats
into denormals (`0x003e0000` and friends), which convert to 0, so a shifted read
reads back `00` in three channels - exactly what `ff000000` shows. What rules out
address masking is that `401`, `402` and `403` all differ from the aligned
`400` (`ff624222`) and from each other (`403` ends `ff0000ff`, because the fourth
component of that shifted read happens to land on a 1.0). A masked fetch would
have returned the aligned record in all three cases.

Every one of these draws produced a full triangle (8192 pixels), so a misaligned
attribute address is accepted, not rejected and not rounded. The 16-bit and
32-bit results are scoped to the offsets listed; addresses that cross a 4 KiB
page or the end of a buffer were not tested.

## 1.7 Multiple attributes, interleaved and separate layouts (measured)

Each attribute has its own address, its own stride and its own format, and
nothing in the configuration ties them to a shared layout. The two-attribute job
was run twice with the same effective data - once interleaved in one buffer with
32-byte records (position at `+0`, colour at `+16`) and once with the position in
its own buffer at offset 0 and the colour at `0x400`:

| layout | position | colour | readback v0 / v1 / v2 | bbox |
|:--|:--|:--|:--|:--|
| interleaved | `400` stride 32 | `410` stride 32 | `ff624222` / `ffbf9f7f` / `fffcdcdb` | x 64..191, y 48..174 |
| separate | `000` stride 16 | `400` stride 16 | `ff624222` / `ffbf9f7f` / `fffcdcdb` | x 64..191, y 48..174 |
| interleaved | `400` stride 32, float32 | `410` stride 32, `ubyte-norm` | `3e010000` / `3f010000` / `3f5e0000` | x 64..191, y 48..174 |
| separate | `000` stride 16, float32 | `400` stride 16, `ubyte-norm` | `3e010000` / `3f010000` / `3f5e0000` | x 64..191, y 48..174 |

Interleaved and separate produce identical pixels, so the buffer split itself
changes nothing about the fetched values. Changing only the colour's format (to
`ubyte-norm`) while the position stays float32 leaves the geometry, the pixel
count and the bbox unchanged and changes only the colour values, which is what
per-attribute format means in practice. The two attributes can share a buffer
with different offsets and different strides (the interleaved rows use 32 for
both, but nothing in the hardware forces them to agree: the two address words and
two mode words are independent registers).

This is measured for two attributes. Nothing was done with three or more, with
overlapping attributes, or with an attribute whose stride crosses another's
records, so no statement is made about how many attributes can be interleaved at
once beyond the two the existing job uses.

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

## 3.1 Index fetch (measured, partially unresolved)

The index buffer is read through the byte address in `0x121`. One draw had to
reproduce the known-good triangle before anything else was read, and it did:
`drawn=8192`, bbox x 64..191 y 48..174, corner samples `f8`/`f9`, channel counts
r=2710 g=2730 b=2730. The tests use one partitioned allocation, so no index can
fetch unallocated data:

| Region | Offset | Size |
|:--|--:|--:|
| position records, 1026 x 16 bytes | `0x0000` | `0x4020` |
| colour records, 1026 x 16 bytes | `0x4100` | `0x4020` |
| index data | `0x8200` | `0x0100` |

**U8 and U16 both decode, and U8 is byte-based.** `DRAW_PARAMS 0xec000000`
(index mode 2) and `0xdc000000` (mode 1) with the same `[0,1,2]` triangle give
identical readback - 8192 pixels, same bbox, same corners. Mode 1 reads the
bytes `00 01 02` as three indices.

**An index selects the attribute record of that number.** With indices
`[0,1,2]`, corner samples name records 0, 1 and 2; exchanging the *colours* of
records 0 and 1 and re-drawing the same indices moves the corners with the data
(apex `f803` green, top-left `f903` red), so the corner samples are reading the
fetched records rather than anything the harness assumes. The index value is
therefore the `v` of the measured address formula
`base[n] + offset + v * stride[n]`.

**The index set matters; the index order did not change the result.** The cyclic
permutations `[2,0,1]` and `[1,2,0]` read back *bit-identically* to `[0,1,2]`,
where the corner colours should have rotated. This is measured, repeated in two
sessions, and not explained: the colour-swap control above rules out the
readback being insensitive to the fetched data, so the insensitivity is in the
fetch or the pipeline, not in the observation. What selects which record lands
on which vertex slot is therefore **not established**, and no vertex-order rule
is documented here. The next experiment is a *set* change rather than a
permutation - for example `[0,1,3]`, where record 3's position is different.

**Repeated indices.** `[0,0,0]` and `[2,0,2]` are degenerate and draw nothing;
an expected geometric result, not a failure. The shared-vertex sequence
`[0,1,2,2,3,4]` draws 13675 pixels over both triangles, and the shared corner
sample reads `fffff400`, the same record-2 blue as the first triangle, so one
index value selects one record in both primitives that use it.

**Index count.** With `[0,1,2,2,3,4]` at `0x82e0` the count field gives:

| `DRAW_PRIMITIVES` | elements | drawn |
|:--|--:|--:|
| `0x00100000` | 2 | 0 |
| `0x00200000` | 3 | 8192 |
| `0x00300000` | 4 | 8192 |
| `0x00400000` | 5 | 8192 |
| `0x00500000` | 6 | 13675 |

Two elements are an incomplete triangle and draw nothing; four and five add no
pixels over three, so trailing incomplete vertices are ignored; six draw the
second triangle as well. The count is in elements.

**The U16 index pointer is rounded down to a two-byte boundary.** Records 256,
512 and 768 repeat the positions of records 1, 2 and 3 with their own colours,
so `[0,1,2]`, `[256,512,768]` and `[1,2,3]` are three draws with distinct corner
signatures, each first run from an aligned pointer at zero offset: 8192 pixels
with bbox 64..191 x 48..174, and 8588 pixels twice with bbox 45..190 x 48..181
and different channel counts (r=3990 g=1118 b=3413 against r=0 g=6413 b=2133).
The bytes `00 00 01 00 02 00 03 00` written at `0x8240` read as `[0,1,2]` from
`0x8240`, `[256,512,768]` from `0x8241` and `[1,2,3]` from `0x8242`. With
`INDEX_PTR` at `0x8241` the readback was byte for byte the `[0,1,2]` control -
8192 pixels, bbox 64..191 x 48..174, the same corner samples and r=2710 g=2730
b=2730 - so the fetch began at `0x8240` and the low bit of the pointer is
ignored. Rounding up would have selected `[1,2,3]`, which was measured to look
different. U8 with the pointer at `0x8281`, one byte into `00 01 02`, drew the
baseline triangle unchanged, so U8 pointers are byte-exact and only U16 rounds.

**Index byte order is little-endian.** Records 256 and 512 repeat the positions
of records 1 and 2, so `[0,1,2]` and `[0,256,512]` describe the same triangle
with different corner colours: the first reads r=2710 g=2730 b=2730 with red,
green and blue corners, the second r=8192 g=0 b=0 with corner samples
`ff0302ff`, `fff902ff` and `ff047dff`. The payload `00 00 00 01 00 02`, which is
`[0,256,512]` little-endian and `[0,1,2]` big-endian, read back exactly as the
`[0,256,512]` control - r=8192 g=0 b=0 with the same three corner samples - so
the sequence decoded little-endian. Both candidates were drawn and are visibly
different, so this no longer rests on the absence of a triangle.

**`DRAW_PRIMITIVES` bits 0..19 add a base vertex to every decoded index; they do
not move the index stream.** The pointer stayed at `0x8200` holding
`00 00 02 00 04 00 01 00 03 00` (`[0,2,4,1,3]`) while only the draw word
changed, with three elements drawn:

| mode | word | observed | matching zero-offset control |
|:--|:--|:--|:--|
| U16 | `0x00200000` | 5830 px, x 45..127 y 16..180, r=1426 | `[0,2,4]` |
| U16 | `0x00200001` | 5830 px, x 128..210 y 43..207, r=2918 | `[1,3,5]`, i.e. `[0,2,4]+1` |
| U16 | `0x00200002` | 13048 px, x 45..235 y 16..181, r=2705 | `[2,4,6]`, i.e. `[0,2,4]+2` |
| U8 | `0x00200000` | 5830 px, x 45..127 y 16..180, r=1426 | `[0,2,4]` |
| U8 | `0x00200001` | 5830 px, x 128..210 y 43..207, r=2918 | `[1,3,5]` |
| U8 | `0x00200002` | 13048 px, x 45..235 y 16..181, r=2705 | `[2,4,6]` |

Every observed readback matched its direct control in pixel count, bounding box,
corner samples and channel counts. None matched the byte-offset candidate for
+1 (`[512,1024,256]`: 5830 px but bbox x 45..127), the element-offset candidate
for +1 (`[2,4,1]`: 7988 px, bbox x 45..210) or the unchanged sequence. The same
behaviour in U8 and U16 is what an index transformation gives and not what a
stream offset gives, since the byte distance of one element changes with the
format. Every record used was inside the initialised 1026-record table.

What the three experiments do not settle: why cyclic index permutations read
back identically (§ above), pointer rounding at addresses other than `0x8241`,
and offset values above 2. The pointer rounding was measured on one odd address
and the offset on two values, and both are documented only for what was run.

| pointer | word | observed |
|:--|:--|:--|
| `0x82a0` | `0x00200001` | nothing drawn |
| `0x82c0` | `0x00200002` | 2080 pixels, bbox x 128..191 y 48..174, apex `7f7f7f` |

Record 257 was placed on record 258's position so the byte candidates are
collinear: for offset 1 the byte reading yields `[494,513,769]` (nothing) and the
element reading `[513,769,1025]` (a full triangle), and 0 pixels is consistent
with the byte reading. For offset 2 the byte reading yields `[257,258,259]`
(nothing, by the same collinearity) and the element reading `[258,259,260]` (a
full 8192-pixel triangle); the observed 2080 pixels with record 260's grey at
the apex matches neither - the apex colour says record 260 was used, the pixel
count and right-half bbox say the geometry was not that triangle.

The offset itself is the base vertex, counted in records: the attribute fetch
reads vertex number `v = decoded_index + OFFSET`, which is what the offset table
above shows in both index formats (`[0,2,4]` read back as `[1,3,5]` at offset 1
and `[2,4,6]` at offset 2), and it is the same rule the non-indexed path uses
with `v = i + OFFSET` (§3.2). What is not explained is the record selection at
the two odd pointers above: at `0x82a0` nothing drew, and at `0x82c0` 2080
pixels drew with record 260's grey at the apex, so at those addresses the record
the fetch started from is not the one the base-vertex rule predicts. Both rows
reproduce exactly, so they are properties of the path and not readback noise;
they are recorded as observations, and the
base-vertex rule is stated for the aligned index pointer used everywhere else.

## 3.2 Non-indexed vertex selection (measured)

`DRAW_PARAMS.INDEX_MODE` = 0 selects the non-indexed path: `0xcc000000`
instead of the indexed `0xec000000`, with the attribute format, stride, address
words, shader and render target unchanged. `DRAW_PRIMITIVES` keeps both of its
meanings from §3.1 - element count in bits 20..31, stored minus one, and the base
vertex in bits 0..19. The index-pointer register block is still programmed, but
the buffer it names is not read (below).

The indexed gate was reproduced twice before anything here was varied: `[0,1,2]`
through `0x8200` with `0xec000000` and `0x00200000` gave 8192 pixels, bbox
x 64..191 y 48..174, corner samples `f8`/`f9`/`f9` and r=2710 g=2730 b=2730. The
first non-indexed draw (`0xcc000000`, `0x00200000`, same records) reproduced
that control exactly: same pixel count, bounding box, corner samples and channel
counts, and the same whole-surface FNV-1a hash `5eaef4479bdb63c3`; a `memcmp` of
the saved readback also matched. Every result below is compared against a direct
indexed control drawn in the same process from the same records, so the
comparison is between two submissions of the same job, not between sessions.

### Reference signatures

Records 0..2 are the known-good triangle. Records 3..6 add the positions
`(0.78,-0.70)`, `(0.92,0.55)`, `(0.72,0.90)` and `(0.35,0.20)`, and records
256..258 repeat the positions of 0..2 with different colours; all ten records
carry distinct saturated colours. The indexed controls, all drawn before the
non-indexed cases that refer to them:

| control | indices | drawn | bbox | r / g / b |
|:--|:--|--:|:--|:--|
| REF0 | `[0,1,2]` | 8192 | x 64..191 y 48..174 | 2710 / 2730 / 2730 |
| REF1 | `[1,2,3]` | 1638 | x 67..227 y 22..47 | 0 / 1222 / 406 |
| REF2 | `[2,3,4]` | 3097 | x 192..245 y 23..181 | 0 / 1535 / 1543 |
| REF3 | `[3,4,5]` | 2449 | x 220..245 y 29..226 | 811 / 811 / 811 |
| REF4 | `[4,5,6]` | 2208 | x 173..245 y 138..226 | 1026 / 290 / 877 |
| REF256 | `[256,257,258]` | 8192 | x 64..191 y 48..174 | 0 / 0 / 8192 |

The six signatures are mutually distinct, each drew visibly, and a signature
counts as matched only when pixel count, bounding box and the whole-surface hash
all agree.

### `DRAW_PARAMS.FIRST` is ignored

FIRST varies in bits 0..23 while the index mode, primitive type, count, draw
offset and attribute pointers stay fixed:

| FIRST | word | drawn | bbox | r / g / b | matched |
|--:|:--|--:|:--|:--|:--|
| 0 | `0xcc000000` | 8192 | x 64..191 y 48..174 | 2710 / 2730 / 2730 | REF0 |
| 1 | `0xcc000001` | 8192 | x 64..191 y 48..174 | 2710 / 2730 / 2730 | REF0 |
| 2 | `0xcc000002` | 8192 | x 64..191 y 48..174 | 2710 / 2730 / 2730 | REF0 |
| 3 | `0xcc000003` | 8192 | x 64..191 y 48..174 | 2710 / 2730 / 2730 | REF0 |
| 256 | `0xcc000100` | 8192 | x 64..191 y 48..174 | 2710 / 2730 / 2730 | REF0 |

Every value read back with the REF0 hash `5eaef4479bdb63c3`. REF1, REF2 and
REF3 were ruled out by pixel count and hash; REF256, which repeats REF0's
geometry with different colours, was ruled out by its hash (`ec2c40389133f447`,
8192 pixels all blue). So neither the positions nor the colours moved when FIRST
changed: both attributes still came from records 0, 1 and 2. FIRST does not add to the generated vertex number, and it does not
select a position record independently of its colour record. This matches the
indexed result that FIRST does not affect attribute fetching, but it is measured
here for non-indexed draws and not derived from that.

### `DRAW_PRIMITIVES.OFFSET` does add to the vertex number

FIRST is held at 0 and only bits 0..19 of `DRAW_PRIMITIVES` change:

| OFFSET | word | drawn | bbox | r / g / b | matched |
|--:|:--|--:|:--|:--|:--|
| 0 | `0x00200000` | 8192 | x 64..191 y 48..174 | 2710 / 2730 / 2730 | REF0 |
| 1 | `0x00200001` | 1638 | x 67..227 y 22..47 | 0 / 1222 / 406 | REF1 |
| 2 | `0x00200002` | 3097 | x 192..245 y 23..181 | 0 / 1535 / 1543 | REF2 |

Each result reproduced its control exactly, hashes included
(`8c7091b362a45ae1` for offset 1, `be0f3c0f0492cc0d` for offset 2), so both the
position and the colour record shift with the offset. In non-indexed mode the
field therefore does what it does to a decoded index in §3.1: it adds a base
vertex.

### FIRST and OFFSET do not combine

| test | FIRST | OFFSET | assignment candidate | observed | matched |
|:--|--:|--:|:--|:--|:--|
| COMBO11 | 1 | 1 | `[2,3,4]` (REF2) | 1638 px, x 67..227 y 22..47 | REF1 `[1,2,3]` |
| COMBO21 | 2 | 1 | `[3,4,5]` (REF3) | 1638 px, x 67..227 y 22..47 | REF1 `[1,2,3]` |
| COMBO12 | 1 | 2 | `[3,4,5]` (REF3) | 3097 px, x 192..245 y 23..181 | REF2 `[2,3,4]` |

The additive candidate sequences were not reproduced. COMBO21, with FIRST 2 and
OFFSET 1, drew the same surface as COMBO11 and as REF1; COMBO12, with FIRST 1 and
OFFSET 2, drew REF2. The offset alone accounts for the generated vertex numbers,
and FIRST contributes nothing on top of it.

### Attribute pointer offsets stay independent

The attribute address is `base[n] + offset[n] + v * stride[n]` (§1.4), and the
per-attribute byte offsets are independent of the generated vertex number:

| test | FIRST | position | colour | observed | matched |
|:--|--:|--:|--:|:--|:--|
| PTR_BASE | 0 | +0 | +0 | 8192 px, x 64..191 y 48..174 | REF0 |
| PTR_FIRST | 1 | +0 | +0 | 8192 px, x 64..191 y 48..174 | REF0 |
| PTR_SHIFT | 0 | +16 | +16 | 1638 px, x 67..227 y 22..47 | REF1 |
| PTR_COMBINED | 1 | +16 | +16 | 1638 px, x 67..227 y 22..47 | REF1 |
| PTR_ASYM | 1 | +0 | +16 | 8192 px, x 64..191 y 48..174 | REF0 with colours from 1,2,3 |

PTR_FIRST and PTR_SHIFT are different surfaces, so FIRST did not act like a
one-record pointer shift. PTR_COMBINED equals PTR_SHIFT, so adding FIRST to a
shifted pointer changed nothing. PTR_ASYM kept the REF0 geometry (positions from
records 0, 1, 2) while reading colours from records 1, 2, 3: 8192 pixels, the
same bbox, samples `ff03fd05`/`fff90704`/`ff04fcf9`, r=0 g=6144 b=2048, hash
`fdd6039b6f1fca43`, byte-identical to the indexed control drawn with indices
`[0,1,2]` and the colour pointer moved +16 - and different from REF0. The
position and colour pointers therefore move independently, and FIRST moves
neither.

### The count is the number of sequential vertices

| count | `DRAW_PRIMITIVES` | drawn | bbox | matched |
|--:|:--|--:|:--|:--|
| 1 | `0x00000000` | 0 | - | empty |
| 2 | `0x00100000` | 0 | - | empty |
| 3 | `0x00200000` | 8192 | x 64..191 y 48..174 | REF0 |
| 4 | `0x00300000` | 8192 | x 64..191 y 48..174 | REF0 |
| 5 | `0x00400000` | 8192 | x 64..191 y 48..174 | REF0 |
| 6 | `0x00500000` | 10641 | x 64..245 y 29..226 | REF6 |

Counts 1 and 2 submitted successfully and left the surface at the background
value - an incomplete triangle, not a submission failure (the channel health
check and the submit both succeeded). Counts 4 and 5 add no pixels over 3, so the
trailing incomplete vertices are dropped. Count 6 drew both triangles: 10641
pixels, r=3521 g=3541 b=3541, hash `bf595836ae445074`, identical to the indexed
control with six elements `[0,1,2,3,4,5]`. The count is therefore in vertices,
stored minus one, exactly as in indexed mode.

### `INDEX_PTR` is ignored in this mode

With `0xcc000000`, FIRST 0, offset 0 and count 3, the same draw ran with the
index pointer on a `[0,1,2]` buffer (`0x8200`) and on a `[5,4,3]` buffer
(`0x8260`):

| buffer | pointer | drawn | bbox | r / g / b | matched |
|:--|:--|--:|:--|:--|:--|
| `[0,1,2]` | `0x8200` | 8192 | x 64..191 y 48..174 | 2710 / 2730 / 2730 | REF0 |
| `[5,4,3]` | `0x8260` | 8192 | x 64..191 y 48..174 | 2710 / 2730 / 2730 | REF0, memcmp equal |

The two surfaces are identical byte for byte, and the `[5,4,3]` buffer did not
produce its indexed control (REF543: 2449 pixels, x 220..245 y 29..226,
r=811 g=811 b=810). The index buffer contents and the pointer have no effect on
non-indexed vertex selection.

### The resulting rule

For a non-indexed draw with `INDEX_MODE` = 0, the vertex number used by the
attribute fetch is

```
v = DRAW_PRIMITIVES.OFFSET + i
```

where `i` counts vertices from zero within the submitted draw. `FIRST` does not
enter it, and the attribute address is still
`base[n] + offset[n] + v * stride[n]`. This is measured at offsets 0, 1 and 2
with counts 1..6, combined with FIRST values 0, 1, 2, 3 and 256; the closed form
is inferred from those points.

Not settled: what FIRST controls at all. No value tested in either index mode
has changed a fetched attribute, so the field is **unknown** rather than described
as unused. Also untested: offsets and counts beyond the values above, offsets
large enough to run past the initialised record table, and any primitive type
other than the triangle list used throughout.

## 4. Drawing configuration (`0x122`)

How the VPE interprets the input vertices: primitive type and whether an index
buffer is used.

| Bits | Meaning |
|-----:|:--|
| 24..26 | primitive type |
| 27 | flat-shade last |
| 28..29 | index buffer type |

### 4.1 Primitive assembly (measured)

The type field was varied with everything else held at the known-good indexed
configuration of §3.1: `DRAW_PARAMS` = `0xe8000000 | type << 24`,
`DRAW_PRIMITIVES` = `0x00200000` for three elements (`OFFSET` 0, count in bits
20..31 stored minus one), U16 indices at `0x8380`, the tiled RGBA8888 target and
the same shaders, VPE, linker, QRast and PSEQ setup. `PROVOKING_VERTEX` (bit 27)
was not touched and is not investigated here. Each case is one submission in its
own process, preceded by the §3.1 gate and by twelve controls drawn through the
same path; a case counts as identified only when the whole-surface FNV-1a hash
matches a control drawn from the same records in the same process.

The session is `tests/host1x/primitive-probe.log`, produced by
`sh tests/host1x/idx-probe.sh run primitive`. For every case it carries the
`DRAW_PARAMS` word, the full `DRAW_PRIMITIVES` word, the pushbuffer words, the
exact index sequence and its raw bytes, the record table, the samples, the
pixel count, bounding box, checksum and verdict. Two consecutive runs of the
session are identical apart from the date line.

| type | assembly measured | evidence |
|--:|:--|:--|
| 0 points | one point per submitted vertex | 14 single-vertex draws and counts 1..7 |
| 1 lines | consecutive pairs `(0,1),(2,3),…` | `[16,17,18]` reads back as `[16,17]` |
| 2 line-enc-2 | consecutive pairs, then one segment from the last vertex to the vertex at **index 0** | `[16]` ≡ `[16,0]`, `[16,17]` ≡ `[16,17,17,0]`, `[16,17,18]` ≡ `[16,17,17,18,18,0]`, `[16,17,18,19]` ≡ `[…,19,0]`, whole surface each time |
| 3 line-enc-3 | open polyline `(0,1),(1,2),…`, nothing appended | `[16,17,18]` ≡ `[16,17]+[17,18]`, `[16,17,18,19]` ≡ its three segments, `[16,17,18,19,16]` ≡ its four |
| 4 triangles | groups of three | `[24,25]` draws nothing, `[24,25,26]` is TRI-L, `[24,25,26,27]` and `[…,28]` are TRI-L again |
| 5 tri-enc-5 | strip `(0,1,2),(2,1,3),(2,3,4),…` | four vertices = Q-STRIP6 exactly; five = `[32,33,34,34,33,35,34,35,36]` exactly |
| 6 tri-enc-6 | fan around **index 0**, `(0,0,1),(0,1,2),(0,2,3),…` | two, three, four and five vertices and the degenerate case are each whole-surface equal to the triangle list that puts index 0 first in every triangle |

**Encodings 2 and 6 read a vertex that was never submitted.** Both assemble
around index 0, and it is the literal index, not the first index of the draw:
`[16]` through encoding 2 draws a segment from record 16 to record 0 (141
pixels, whole surface equal to the explicit line `[16,0]`), and encoding 6 with
two vertices draws the triangle `(0,32,33)` (14458 pixels, equal to that
triangle drawn as a list). The value does not come from the index buffer beyond
the submitted count: pre-loading the slot with `[24,25,26]` and then submitting
the single index 16 reproduced the same surface and hash
(`7abcde42eda6cb35`). `OFFSET` was 0 in every case here, so whether the base
vertex applies to that implicit index is untested; record 0 in these runs is the
record-table default fill at `(0, 0.5)`, which is where the segment ends, at
pixel 127,175.

`grate`'s `<tgr_3d.xml.h>` names encoding 2 `LINE_LOOP` and 3 `LINE_STRIP`. The
measurement agrees with the second name and not with the first: encoding 3 is the
open polyline, while encoding 2 closes not onto the first submitted vertex but
onto the vertex at index 0. The probe therefore logs them as `line-enc-2` and
`line-enc-3` rather than by header name.

#### Counts

| type | 1 | 2 | 3 | 4 | 5 | 6 | 7 |
|--:|--:|--:|--:|--:|--:|--:|--:|
| 0 points | 1 px | 1 px | 1 px | 2 px | 2 px | – | 2 px |
| 1 lines | 0 | 64 | 64 | 128 | 128 | – | – |
| 2 line-enc-2 | 141 | 205 | 204 | 268 | 468 | – | – |
| 3 line-enc-3 | 0 | 64 | 140 | 204 | 328 | – | – |
| 4 triangles | 0 | 0 | 3168 | 3168 | 3168 | 6336 | 6336 |
| 5 tri-enc-5 | 0 | 0 | 15708 | 23614 | 23614 | – | – |
| 6 tri-enc-6 | 0 | 14458 | 22261 | 23613 | 25926 | – | – |

Counts are the number of elements, stored minus one, on every type. An
incomplete group never draws a partial primitive: one or two vertices draw
nothing as a triangle, an odd trailing vertex draws no half line, and the
seventh vertex of a triangle list adds nothing. The point counts in the table are
the pixels that actually rasterised, which is fewer than the number of vertices
submitted (below). The five-vertex strip draws the same number of pixels as the
four-vertex one but not the same surface: its third triangle `(34,35,36)` lies
inside the second and rewrites part of it, which is why the surface matches the
explicit three-triangle list and not Q-STRIP6.

#### Degenerate input

A primitive whose vertices coincide rasterises no pixels and does not disturb the
others in the same draw: `[16,16,18,19]` draws exactly the `[18,19]` surface,
`[24,24,26,27,28,29]` exactly TRI-R, `[32,33,34,34]` exactly Q-ABC, and
`[32,33,33,35]` draws nothing in both the strip and the fan encoding. A collinear
triangle draws nothing: `[20,21,22]`, three points on the line `y = x`, gives 0
pixels, and appended after a valid triangle it leaves that triangle's surface
unchanged. Degenerate submissions are not failures: every one of them completed,
passed the health check and read back the expected surface.

#### Points

Each rasterised point is a single pixel at the vertex's own position, in the
vertex's own colour:

| record | position (clip) | pixel | word |
|--:|:--|:--|:--|
| 16 | -0.75, -0.60 | 31,35 | `ff0000ff` |
| 19 | 0.25, 0.00 | 159,111 | `ff00ffff` |
| 20 | -0.50, -0.50 | 63,47 | `ff7f7fff` |
| 26 | -0.50, 0.10 | 63,124 | `ff007fff` |
| 32 | -0.80, -0.60 | 25,35 | `ff00bfff` |
| 35 | -0.80, 0.60 | 25,188 | `ff7f00ff` |

Six of fourteen single-vertex draws rasterised; the other eight drew nothing, and
the misses follow the position rather than the record: records 23 and 30 were
added on records 17's and 34's positions with different colours and missed in the
same way. With the point-size configuration left at the baseline, the point
footprint is therefore not known to cover a pixel at every subpixel phase, so
this session cannot count vertices by counting points; what it does establish is
that each rasterised point is drawn from the vertex's own record, repeated
indices add no coverage (`[16,16,18,18]` = `[16]`, and the counts 4, 5 and 7 over
the same four vertices all give the same two pixels), and no group structure
appears at any count. Point-size registers were not varied, so the phase rule
behind the eight misses stays **unknown**.

#### Ordering, winding and shared vertices

Culling was left unconfigured, as in every earlier measurement here, so
orientation is not observable through coverage: `[24,26,25]` reproduces TRI-L
byte for byte, and reversing a strip or fan to `[35,34,33,32]` keeps the pixel
count and leaves a surface that differs only in the last bit of interpolated
colour channels, which is rounding rather than geometry. Reversing a line,
`[17,16]` against `[16,17]`, is byte-identical, `memcmp` included. Colour is
smooth-shaded from the vertex records, so no per-primitive colour exists that
could reveal the provoking vertex; flat shading and `PROVOKING_VERTEX` were not
changed and are not covered by this section.

A four-vertex strip reproduces Q-STRIP6 exactly (`7d47cfc04d424d0b`), the same two
triangles drawn as an independent list from the same records: a shared index
carries identical attributes into both primitives and leaves no seam. The samples
across the shared edge, at clip `0.5,-0.3` and `0.7,-0.1`, read `ff86bf35` and
`ffaa9628`, a continuous part of the same gradient.

Not settled: what `DRAW_PARAMS.FIRST` does (§3.1, §3.2), the point rasterisation
phase above, whether the base vertex shifts encoding 2's and 6's implicit index
0, the header's naming of encoding 2, and everything behind the masks, primitive
restart, flat shading and provoking vertex, which this session did not vary.

### 4.2 Flat shading and the provoking vertex (measured)

The colour link instruction at `0x300` was swapped for the two documented flat
configurations, with everything else left at §3.1 and §4.1. The session is
`tests/host1x/provoking-vertex-probe.log` (`sh tests/host1x/idx-probe.sh run
provoking`); every case logs both linker words, the `DRAW_PARAMS` word, the
index bytes, the histogram of the whole surface and the record behind every
sampled colour. Two consecutive runs are identical apart from the date line.

| configuration | `0x300` | `0x301` | effect measured |
|:--|--:|--:|:--|
| smooth | `00000008` | `0000fecd` | interpolated; the known-good words |
| constant across length | `22220008` | `0000fecd` | flattens lines and polyline segments, **no effect on triangles** |
| triangle interpolation disable | `00000008` | `000ffecd` | one colour per generated triangle |

**The constant-across-length words do nothing to a triangle.** [40,41,42] under
the smooth words and under `22220008` reads back byte for byte identical - 3168
px, hash `41a66b36f3eeb925`, 64 distinct colours - while the same first word
flattens the line [16,17] to a single colour in the line gate of the same
session. The flag is live; the triangle path ignores it. The triangle families
below therefore use the disable words and the line families the constant words,
and each family's configuration is gated by a validated single-primitive draw
before any bit-27 comparison is interpreted.

**Bit 27 selects between the earliest and the latest submitted vertex of each
primitive.** Each cell is the record whose colour covers the whole primitive: a
flat line is one colour over all of its 64 pixels, a flat triangle one colour
over all 3168, and the strip and fan show exactly one colour per generated
triangle.

| submitted | assembled | bit 27 = 1 (latest) | bit 27 = 0 (earliest) |
|:--|:--|:--|:--|
| `[16,17,18,19]` lines | (16,17), (18,19) | 17, 19 | 16, 18 |
| `[17,16,19,18]` lines | (17,16), (19,18) | 16, 18 | 17, 19 |
| `[16,17,18,19]` type 3 | (16,17), (17,18), (18,19) | 17, 18, 19 | 16, 17, 18 |
| `[19,18,17,16]` type 3 | (19,18), (18,17), (17,16) | 18, 17, 16 | 19, 18, 17 |
| `[16,17,18,19]` type 2 | the above plus (19, 0) | 17, 18, 19, **0** | 16, 17, 18, 19 |
| `[19,18,17,16]` type 2 | (19,18), (18,17), (17,16), (16, 0) | 18, 17, 16, **0** | 19, 18, 17, 16 |
| `[40,41,42,43,44,45]` | (40,41,42), (43,44,45) | 42, 45 | 40, 43 |
| `[40,42,41]`, `[43,45,44]` | (40,42,41), (43,45,44) | 41, 44 | 40, 43 |
| `[46,47,48,49]` type 5 | (46,47,48), (48,47,49) | 48, 49 | 46, 47 |
| `[49,48,47,46]` type 5 | (49,48,47), (47,48,46) | 47, 46 | 49, 48 |
| `[46,47,48,49]` type 6 | {0,46,47}, {0,47,48}, {0,48,49} | 47, 48, 49 | 46, 47, 48 |
| `[49,48,47,46]` type 6 | {0,49,48}, {0,48,47}, {0,47,46} | 48, 47, 46 | 49, 48, 47 |

**It is submitted position, not winding and not record identity.** The strip's
second triangle is the case that separates the two: {48,47,49} comes from index
3, 2 and 4 of the stream, and bit 27 = 0 selects 47, the earliest submitted of
the three, not 48, which is the first vertex of the assembled winding (48,47,49).
Reversing a triangle's last two vertices moves the selection with the position:
[40,42,41] gives 41 with bit 27 set and 40 with it clear, where [40,41,42] gives
42 and 40. Reversing a line pair swaps its two endpoints the same way, and the
four-segment polyline selects independently per segment.

**The implicit index-0 anchor.** The type-2 closing segment is (last submitted
vertex, 0), as §4.1 measured, and it behaves like any other segment: with bit 27
set the closing segment carries record 0's colour, with it clear the colour of
the last submitted vertex. Record 0 is screened white in those cases so that it
cannot be confused with record 16, which is red. In the fan the anchor is in
every triangle's vertex set but is never selected - neither bit-27 setting
produces its colour - so the anchor is neither the earliest nor the latest
vertex of a fan triangle and the two submitted vertices carry first and last
between them.

**Repeated indices.** [16,17,17,19] lines give (16,17) and (17,19), selecting
17 then 19 or 16 then 17; the same sequence through type 3 draws the same two
segments and the repeated one contributes nothing. [40,40,42,43,44,45] leaves
the first triangle degenerate and the second selects 45 with bit 27 set and 43
with it clear, 3168 px, one colour. [46,47,47,49] is 0 px on both settings as a
strip, because both generated triangles are zero-area, and as a fan it keeps
(46,0,47) and (47,0,49), selecting 47 then 49 or 46 then 47. Degenerate
primitives never disturb the selection of the primitives beside them.

**Bit 27 is independent of the interpolation mode.** With the smooth words
[40,41,42] reads back interpolated at both bit-27 settings - 64 distinct
colours, the same surface - and with the constant words it also stays
interpolated at both. Only the disable words make the value a single vertex, and
only then does bit 27 change it, 42 against 40. The change is therefore
associated with bit 27 rather than with the linker configuration.

Not settled here: provoking selection for points, and everything behind the
masks, depth and stencil, culling, primitive restart and the SU/TRAM
interpolation sweep. Nothing here says anything about API semantics - the
frames show which vertex's *colour* reached the fragment shader under the two
bit-27 settings, and the internal vertex order of a strip's second triangle is
inferred from that selection, not read directly.

## 5. Element count (`0x123`)

| Bits | Meaning |
|-----:|:--|
| 20..31 | number of elements, minus 1 |
| 0..19 | base vertex, added to every generated vertex number (sections 3.1 and 3.2) |
