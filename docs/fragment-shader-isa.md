## Overview

The Tegra fragment shader ISA is not as straight forward as [[Vertex Shader ISA]].

The fragment shader is separated into five different instruction streams:
* PSEQ - fetching data from the memory and feeding it to the pipeline as registers data or instructions
* MFU - multi-function unit, varying interpolate and special functions
* TEX - texture lookups
* ALU - arithmetic logic unit
* DW - writing to the output surface / buffers

The different units seems to be synchronized by separate timing streams.

#### Instructions flow

| Sequence: |   1  |  2  |  2  |  2  |  3  |  4  |  4  |  4  |  5 |
|----------:|:----:|:---:|:---:|:---:|:---:|:---:|:---:|:---:|:--:|
|  Stage 1: | PSEQ |     |     |     |     |     |     |     |    |
|  Stage 2: |      | MFU | MFU | MFU |     |     |     |     |    |
|  Stage 3: |      |     |     |     | TEX |     |     |     |    |
|  Stage 4: |      |     |     |     |     | ALU | ALU | ALU |    |
|  Stage 5: |      |     |     |     |     |     |     |     | DW |

## Program sequencer

Controls recirculation of a pixel over the fragment-shader pipeline, allowing a program to execute in multiple passes. The conditions under which the driver uses this mechanism are unknown.

Patent: https://www.google.com/patents/US8411096<br>
Patent: https://www.google.com/patents/US8659601

## Instructions scheduling

Patent: https://www.google.com/patents/US8856499

A scheduling word selects the first instruction or packet in the corresponding
stream and the number to execute in the batch. MFU scheduling counts
instruction words; ALU scheduling counts four-slot packets. A count of zero is
a NOP, but the stage still occupies one clock cycle. A batch contains one PSEQ
word, one MFU schedule word, one TEX word, one ALU schedule word, one ALU
complement word and one DW word. It can issue up to three MFU words, one TEX
word, three ALU packets and one DW word. The address is an index into the corresponding stream (MFU words or ALU packets).

| Bits | Meaning                           |
|-----:|:----------------------------------|
| 2..7 | Address                           |
| 0..1 | Number of instructions to execute |

On AR20, the meanings of schedule-word bits 8..30 are unknown. These
positions are set to zero in the AR20 schedule words used here.

## Registers

Registers / embedded constants can either be treated as one FP20 register, or two FX10 values. Their encoding is like so:

### FP20

The FP20 format is similar to [IEEE 754 FP32](https://en.wikipedia.org/wiki/Single-precision_floating-point_format) and [IEEE 754 FP16](https://en.wikipedia.org/wiki/Half-precision_floating-point_format), but with both range and precision somewhere in the middle of the two.

|   Bits | Meaning     |
|-------:|:------------|
|     19 | Sign        |
| 13..18 | Exponent    |
|  0..12 | Significand |

This means that there's a 14 bit significand, with 13 bits explicitly stored. A 6 bit exponent gives an exponent bias of 31, with a minimum exponent value of -31, and a maximum exponent value of 32.

For the tested AR20 arithmetic path, exponent code `0x3f` is finite rather than an
IEEE infinity/NaN encoding. FP20 arithmetic writeback truncates rather than
rounding to nearest. Over-range row values saturate near the upper end of the
format (about `2^33` in the tested chains); they do not wrap. The exact
saturation significand at the upper limit is unknown. These are execution
properties, separate from the FP20 field layout.

### FX10

FX10 is a signed 10-bit two's-complement fixed-point value with eight fractional bits (a scale of 1/256), giving a representable range of -2.0 through 511/256 (approximately 1.9961).

## ALU instruction word encoding

ALU instructions execute in packets of up to four scalar slots (the fourth
slot can be traded for embedded constants). A row or global register read
within a packet sees the value held before that packet. A row/global
read-after-write within one batch is not a dependable way to pass a value to
another packet; the slot-result forwarding path described under Result
accumulation is separate from the row/global register file and provides the
tested packet-to-packet path.

|   Bits | Meaning                  |
|-------:|:-------------------------|
| 62..63 | opcode                   |
|     61 | send                     |
|     60 | recv                     |
|     59 | addition disable         |
| 57..58 | scale result             |
|     56 | saturate result          |
| 54..55 | condition code           |
| 47..53 | destination register     |
|     46 | write high subregister   |
|     45 | write low subregister    |
| 32..44 | operand rA               |
| 19..31 | operand rB               |
|  6..18 | operand rC               |
|   0..5 | operand rD               |

#### ALU buffer and pixel packet:

Patent: https://www.google.com/patents/US7710427

#### ALU embedded constants:

Patent: https://www.google.com/patents/US8775777

Unlike a regular ALU instruction, the ALU3 instruction words, constituting immediate constants, shouldn't be swapped. Constant is either one fp20 or two fx10.

|   Bits | Meaning              |
|-------:|:---------------------|
| 44..63 | Immediate constant 2 |
| 24..43 | Immediate constant 1 |
|  4..23 | Immediate constant 0 |

#### Opcodes:

| opcode | Mnemonic | Meaning            | pseudo-code                    |
|-------:|:--------:|:-------------------|:-------------------------------|
|      0 |   MAD    | Multiply-Add       | rA * rB + rC * rD              |
|      1 |   MIN    | Minimum            | min(rA * rB, rC)               |
|      2 |   MAX    | Maximum            | max(rA * rB, rC)               |
|      3 |   CSEL   | Conditional select | (rA * rB < 0) ? rB : (rC * rD) |

CSEL tests the sign of `rA * rB`. It returns the unmultiplied `rB` when that
product is negative and returns `rC * rD` otherwise. A zero product takes the
latter branch.

The fourth source `rD` is a **one-bit choice between the rB and rC source
registers**, not a free register field: the six bits are enable, register
select, absolute value, fx10 and sub-register bits, and there is no negate.
Disabled (either `#1` or no fourth operand) it reads the constant 1.0, so the
candidate is `rC` itself. Enabled, the candidate is the product of `rC` and the
**unmodified value of the named register** - operand modifiers belong to the
operand, not to the register the selector names.

Measured on the `alu_control` set (51 variants, three repeats, all pinned):
0.75^2 = 0.5625 for `rD = rC`, 0.625^2 = 0.390625, 0.0625^2 = 0.00390625 and
(-0.75)^2 = 0.5625 from a register holding a negative; the same rC and rB
values submitted with `rB` and with `rC` return 0.375 and 0.25, and 2.0^2 and
2.0*1.5 survive as 4.0 and 3.0 when scaled into the readback's range. The true
branch ignores `rD` entirely: two rows that differ only in the selector return
the same 0.5. Negative values in the `rC * rD` candidate and negative zero that
*stay negative* are still untested - the readback stores no sign, so they read
0. A set with three repeats also measured two arrangements whose branch did not
match the sign rule above; those are recorded in
`tests/grate/asm_characterize.experiments.md` and are the reason the rule is
stated as measured for positive products only.

The six rD bits were then probed one at a time on a register holding
`r4.l = 0.5` and `r4.h = 0.75` as fx10 halves, with a positive product keeping
the false branch selected (68-variant set, three repeats, pinned):

|   Bit | Meaning | Status |
|------:|:--|:--|
|     5 | selector | measured: the same operands submitted as `rB` and `rC` differ (0.375 against 0.25) |
|     4 | sub-register | measured with bit 0: `.h` reads the high fx10 half (0.75), `.l` the low one (0.5) |
|     3 | fixed10 minus one | measured inert: `rB - 1` and `rB.l - 1` return the unmodified product |
|     2 | enable | measured: off is `rC * 1`, on is `rC * rD` |
|     1 | absolute value | measured: a positive register passes through, a negative one flips sign |
|     0 | fixed10 | measured only together with bit 4 (see above) |

The absolute bit acting on a positive value rules out it being a negate, and
the field has no negate or scale bit to test. rD reads the selected **register**:
`-rC` or `abs(rC)` on the third operand leaves the product at `rC * rD` with the
register's own sign, which is how `rC = -0.75` with `-rC` still multiplies by
-0.75.

The MIN/MAX pseudo-code entries describe the tested form with the fourth
source set to `#1`. The first term is multiplied by `rB`, while the second
term is `rC`; both operations compare signed values, and result scaling
follows the selected result. Only CSEL's fourth source has been measured (above);
MIN/MAX were tested with `#1` only.

#### Scale result:

| Value |  Meaning |
|------:|:---------|
|   0   | No scale |
|   1   |    x2    |
|   2   |    x4    |
|   3   |    / 2   |

#### Result saturation

ALU bit 56 (`sat`) clamps the result to the inclusive range 0.0..1.0.
The result path is:

`operation -> result scale -> saturation -> condition code -> write`

Saturation is applied after result scaling and before condition-code
evaluation. A value of 2.0 becomes 1.0, -0.5 becomes 0.0, and an in-range
value is unchanged. Saturation is defined for MAD, MUL and MAX in FP20
(`.lh`) and FX10 (`.l*`) destinations, and for MIN in an FP20 destination.
Its behavior with accumulation or a condition-register destination is unknown.

#### Condition code:

The conditional operation is applied to the ALU's result, so the final result is either 0.0 (false) or 1.0 (true).

| Value | Meaning                  |
|------:|:-------------------------|
|     0 | no comparison            |
|     1 | zero                     |
|     2 | greater than zero        |
|     3 | greater or equal to zero |

A non-zero condition code replaces the arithmetic result with a Boolean 0.0
or 1.0 result. No additional condition-enable bit is required.

#### Condition registers:

Condition-register destinations are selected from registers 64..71. Each
condition register has low and high FX10 sub-registers holding Boolean values
0.0 or 1.0. A write stores a Boolean derived from the ALU result; a condition modifier
first replaces that result with the condition's Boolean value. The low and high sub-registers were independently addressable in the tested
cases. The high sub-register is selected with the write-high bit.

A read in the same ALU packet as the write returned the old value (zero in the
test), while a read in the next packet observed the updated value. Thus the
tested condition-register write is not forwarded to another scalar slot in
the same packet. Other condition-register source-selector combinations are not fully mapped.

#### Kill register:

Non-zero value written to the KILL register discards the fragment, zero keeps it alive and doesn't resurrect the killed fragment. Destination register write mask (low/high halves) is ignored.

#### Position registers:

The returned fragment position X register value is accumulated by 8192.0, fragment position Y value is negative and accumulated by 8192.0 plus the render target height - 1.

    pos.x = 8192 + frag.x
    pos.y = 8192 + (target_height - 1) - frag.y

#### Operands (rA, rB, rC):

|  Bits | Meaning               |
|------:|:----------------------|
| 12..6 | register selector     |
|     5 | sub-register selector |
|     4 | fixed10 minus one     |
|     3 | fixed10               |
|     2 | absolute value        |
|     1 | negate                |
|     0 | scale by two          |

#### Operand rD:

|   Bits | Meaning                      |
|-------:|:-----------------------------|
|      5 | rD selector (0 = rB, 1 = rC) |
|      4 | sub-register selector        |
|      3 | fixed10 minus one            |
|      2 | enable rD (scale rC by rD)   |
|      1 | absolute value               |
|      0 | fixed10                      |

#### Registers:

Patents:
* https://www.google.com/patents/US7659909
* https://www.google.com/patents/US8599208

|  Value | Meaning                 |
|-------:|:------------------------|
|  0..15 | row registers           |
| 16..23 | global registers        |
| 24..27 | ALU result registers    |
| 28..30 | embedded constants      |
|     31 | lowp vec2(0, 1)         |
| 32..63 | uniform registers       |
| 64..71 | condition registers     |
|     72 | fragment x-position     |
|     73 | fragment y-position     |
|     74 | primitive coverage      |
|     75 | polygon face            |
|     76 | kill (discard) fragment |

The row-register range 0..15 is four groups of four components:
`r(4 * group + component)`. The fixed MFU multiplier interface is
`r0..r3`; TEX also uses these four registers, with bit 4 selecting the
coordinate order and bit 5 selecting the destination pair. DW selects its
source pair independently with bit 15. The ALU can address all sixteen row
registers.

ALU and MFU multiplier row writes are readable by later batches in the tested
`alu_buffer_size = 1` arrangements. MFU fetch (`ipl`) row visibility and
visibility with larger buffer groups are not established.

#### Result accumulation:

Patent: https://www.google.com/patents/US8521800

##### ALU result registers (`alu0`..`alu3`)

Registers `alu0`..`alu3` expose the results produced by ALU slots 0..3.
The selected register is determined by the **writer's slot number**: slot N
writes the value read through `aluN`; the ordinary destination register number
24..27 does not select the register.

ALU packets are buffered in groups controlled by `alu_buffer_size`. With one
ALU packet in a group, any other slot in that packet can read `aluN`; a slot
reading its own latch receives zero. With multiple packets, a read in packet
k receives slot N's result from packet `(k - 1) mod M`, where M is the number
of packets in the group. This predecessor rule is established for the tested packet-group
configurations; other distributions are not established.

The format must match: an FX10 low-half write is read through `aluN.l`,
and an FP20 write (both halves) through bare `aluN`. The behavior of a
high-half-only write has not been established.

The ALU result registers are forwarding paths, not general-purpose storage. A value
that must survive a group must be written to a row or global register. A
limited carry from one group to the next occurs with
`alu_buffer_size = 1`: the previous group's final packet slot-0 result can
be read by slot 0 of the next group. Carry behavior for `alu_buffer_size`
values 2, 3 and 4 is unknown. The relationship between ALU forwarding groups
and DW groups when a batch contains multiple ALU packets is unknown.

##### Packet-local `recv`/`send` accumulation (bits 60 and 61)

The `recv` bit replaces operand rC with the accumulation value. The
`send` bit sends a slot's raw result to another slot's accumulator.

|       | recv         | send         |
|:------|:-------------|:-------------|
| ALU0: | ALU0 += ALU3 | ???          |
| ALU1: | ALU1 += ALU0 | ALU0 += ALU1 |
| ALU2: | ALU2 += ALU1 | ALU0 += ALU2 |
| ALU3: | ALU3 += ALU2 | ALU2 += ALU3 |

With `recv` set on slot j, that slot adds the preceding slot's raw result;
slot 0 receives from slot 3. The preceding slot does not need `send` set.
With `send` set, the raw result is delivered to the destination shown above.
Incoming values are added to the destination slot's accumulator even when
that slot does not have `recv` set. Multiple sends to one accumulator add
together; positive overflow saturated at 1.0 in the tested case. These
accumulation paths operate within one packet. Delivery to another packet is
unknown.

The destination of slot 0's `send` is unknown. The routing behavior for
untested combinations, negative-value accumulation and saturation outside
the tested positive overflow case is also unknown.

Multiple ordinary writes to the same destination in one packet combine by
bitwise OR of their encodings when the formats match, for both FX10 and FP20.
Mixed FP20/FX10 writes are not understood. This write-collision behavior is
separate from `recv`/`send` accumulation.

#### Addition disable

When bit "addition disable" is set, the Multiply-Add operation turns into two multiplies. The fx10 result of each multiply goes to the low/high subregisters of the destination register.

| write high subregister | write low subregister | destination low | destination high |
|:----------------------:|:---------------------:|:---------------:|:----------------:|
|            1           |           0           |      rC\*rD     |       rA\*rB     |
|            0           |           1           |      rA\*rB     |       rC\*rD     |

For ordinary ALU destinations, the write mask also determines the stored
format: writing both halves (`.lh`) stores an FP20 value, while writing only
the low or high half (`.l*` or `.*h`) stores an FX10 value in that half.
A later unqualified FP20 read uses the high half, so a low-half-only FX10
write is not a suitable producer for such a read.

## MFU instruction word encoding

The MFU unit can fetch and interpolate 4 component vectors per instruction and/or evaluate scalar special functions. Based on [this design](http://pctuning.tyden.cz/ilustrace3/soucek/g80/paper-164.pdf).

|   Bits | Meaning  |
|-------:|:---------|
| 58..63 | register |
| 54..57 | opcode   |
| 43..53 | mul1     |
| 32..42 | mul0     |
| 28..31 | ???      |
| 21..27 | var3     |
| 14..20 | var2     |
|  7..13 | var1     |
|   0..6 | var0     |

| opcode | Mnemonic | Meaning                      | pseudo-code         |
|-------:|:--------:|:-----------------------------|:--------------------|
|      0 |    NOP   | No operation                 |                     |
|      1 |    RCP   | Reciprocal                   | rD = 1.0 / rA       | 
|      2 |    RSQ   | Reciprocal square root       | rD = 1.0 / sqrt(rA) |
|      3 |    LG2   | Logarithm base 2             | rD = log2(rA)       |
|      4 |    EX2   | Exponent base 2, second step | rD = pow(2.0, rA)   |
|      5 |   SQRT   | Square root                  | rD = sqrt(rA)       |
|      6 |    SIN   | Sine, second step            | rD = sin(rA)        |
|      7 |    COS   | Cosine, second step          | rD = cos(rA)        |
|      8 |    FRC   | Fractional value             | rD = rA - floor(rA) |
|      9 |  PREEX2  | Exponent base 2, first step  | rD = pow(2.0, rA)   |
|     10 |  PRESIN  | Sine, first step             | rD = sin(rA)        |
|     11 |  PRECOS  | Cosine, first step           | rD = cos(rA)        |

The `register` field is the single SFU register selector; `rA` and `rD` in the pseudo-code denote the input and result, not separate encoded selectors.

**PREEX2/EX2, PRESIN/SIN and PRECOS/COS are paired operations.** The PRE
operation prepares an internal intermediate for the corresponding second-step
operation; it is not an ordinary result to store as the function value. The
pseudo-code entries describe the combined PRE/second-step operation. Both
operations must name the same SFU operand register. A write to that register
between the two operations invalidates the pending pair, even if it restores
the same value; this was observed for writes through both the multiplier and
ALU. The effect of writes to other registers on the pending pair is unknown.

The pair remained valid across multiple MFU words and batch boundaries in
the tested sequences; its maximum lifetime is unknown. The second-step
operation does not consume the intermediate: repeating the same main
operation reuses it. A second PRE on the same register does not simply replace
the pending intermediate and instead corrupts the result. Two pairs on
different registers were successfully interleaved.

The tested EX2, SIN and COS second-step operations did not produce their
normal functions without the corresponding PRE. Intervening SFU operations
can affect a pending pair, but their interactions are not fully characterized.

##### SFU numeric behavior

The SFU result path is not clamped to the colour range 0..1: for example,
`rcp(0.5)` and `sqrt(4)` produce 2.0 in the tested path. The later output
conversion/store can clamp independently. The tested SFU operations produced
results within FP20 precision for the inputs examined; PRE-based EX2, SIN and
COS also perform the expected range preparation, including trigonometric
range reduction.

At the following inputs:

| Operation |            Input | Result                        |
|:----------|-----------------:|:------------------------------|
| RCP       |                0 | largest positive finite value |
| RSQ       | 0 or -4 (tested) | largest positive finite value |
| SQRT      |   negative value | 0                             |
| LG2       |                0 | minimum finite FP20 value     |
| FRC       |            -0.25 | 0.75                          |

The tested `EX2` path returns zero at -31 and below. These range and edge
observations describe the tested AR20 datapath; they do not imply IEEE
exception values or define every untested input encoding. 

#### var0..3:

The varying id corresponds to the TRAM component: var0 is TRAM.x, var1 is TRAM.y, var2 is TRAM.z, var3 is TRAM.w.

| Bits | Meaning                  |
|-----:|:-------------------------|
| 3..6 | TRAM index to fetch from |
| 1..2 | opcode                   |
|    0 | saturate                 |

| opcode | Mnemonic | Meaning                        |
|-------:|:--------:|:-------------------------------|
|      0 |   NOP    | No operation                   |
|      1 |   VAR1   | Interpolate one float20 value  |
|      2 |   VAR2   | Interpolate two fixed10 values |

##### LINK export and TRAM mapping

The four component positions in a LINK export map independently to the four
TRAM destinations named by the LINK swizzle. The
k-th exported component is written to the TRAM component named by the k-th
swizzle letter. Repeated destination letters overwrite that component, with
the later export component winning in the tested cases. `exportM` selects the
M-th enabled export, not the vertex register number: when exports 0 and 7 were
enabled, `export1` selected the value exported from register 7. The `tN`
prefix in the fragment fetch selects TRAM row N.

A LINK column set to NOP does not update its destination component.
At the fetch stage, an `ipl` operand of NOP leaves its row register unchanged,
whereas `sat(NOP)` writes zero. Applying saturate to a fetch clamped a value of
1.5 to 1.0 in the FP20 row register; the ordinary FX10 byte readback alone
cannot distinguish the clamped and unclamped values above 1.0.

The tested `(dis)` modifier disabled interpolation for its component and
exposed a vertex value instead. The selected vertex was not identified by the
single-sample test. Format conversion also remains partly unresolved: tested
FX10 low-format fetches produced a value in the low half and zero in the high
half, while high-format fetches duplicated the value into both halves. Reading
an FX10-low component as FP20, or an FP20 component through the tested FX10
fetch, returned zero. These observations are specific to the tested formats
and encodings and do not establish a general conversion rule.

#### mul0..1

| Bits  | Meaning              |
|------:|:---------------------|
| 8..10 | destination register |
|  4..7 | source register 1    |
|  0..3 | source register 0    |

##### Destination registers

| Value   | Meaning              |
|--------:|:---------------------|
|       0 | ???                  |
|    1..3 | interpolation weight |
|       4 | row register 0       |
|       5 | row register 1       |
|       6 | row register 2       |
|       7 | row register 3       |

Destinations 4..7 write row registers 0..3. Destinations 1..3 select
interpolation-weight state; their exact internal distinction is unknown.
In the standard interpolation path, `mul0` supplies the first vertex weight and `mul1`
the second; the third is `1 - w0 - w1`. If both multipliers write the same
row in one MFU word, the `mul0` value is retained.

An MFU multiplier row write is visible to an ALU read in the immediately
following batch (N+1), for all four row destinations and both multiplier
units. This was also observed when the producer was MFU word 1, 2 or 3.
The result applies to `alu_buffer_size = 1`. Same-batch visibility and
visibility of rows written by an MFU fetch (`ipl`) are unknown.

##### SFU operand and multiplier source selectors

The six-bit field in bits 58..63 is the **SFU operand selector**. In
`sfu: OPCODE rN`, `rN` names this selector and not necessarily an
ordinary row register. The meaning of bits 4 and 5 in the RCP decode is
unknown.

| RCP selector (low nibble) | Meaning                                                  |
|--------------------------:|:---------------------------------------------------------|
|                      0..3 | row operand 0..3; reciprocal is written back to that row |
|                         4 | perspective-denominator operand                          |
|                      5..7 | row-indexed normalization-family operands                |
|                     8..15 | major-axis normalization family                          |

For the tested single-step `RSQ`, `SQRT`, `LG2` and `FRC` opcodes,
the low three bits select the SFU operand/result row. Bit 3 still triggers
the row writes and multiplier-source routing described below. The paired
`PREEX2/EX2`, `PRESIN/SIN` and `PRECOS/COS` operations have not been
characterized for these bit-3 effects.

The multiplier source fields are separate four-bit selectors:

| Value   | Meaning                                                       |
|--------:|:--------------------------------------------------------------|
|    0..3 | row register 0..3                                             |
|       4 | separate multiplier input; its source has not been identified |
|    5..6 | ???                                                           |
|    7..8 | ???                                                           |
|       9 | fetch-associated value                                        |
|      10 | SFU result (`sfu`)                                            |
|      11 | barycentric coefficient 0                                     |
|      12 | barycentric coefficient 1                                     |
|      13 | constant 1.0 (`#1`)                                           |
|  14..15 | ???                                                           |

Multiplier source selector 10 (`sfu`) directly selects the SFU result. It
is separate from the six-bit SFU operand selector, even though both fields
use the numeric value 10 for different purposes. Selectors 11 and 12 are
the first and second vertex barycentric coefficients in triangle order.

##### RCP normalization selectors

For RCP selectors 8..15, the SFU computes

$$
M = \max(|r0|, |r1|, |r2|), \qquad \mathrm{SFU} = \frac{1}{M}.
$$

The reciprocal is positive and uses the maximum component magnitude.
Selectors 8..15 share this calculation. Selectors 5..7 use row registers
1..3 respectively and apply a sign-preserving normalized-significand
operation. For an ALU-seeded value v, the observed operation uses
`m = abs(v) / 2^floor(log2(abs(v)))` and an exponent of 32 when
`abs(v) < 2`, or 16 when `abs(v) >= 2`. The interpolator-fed path has an
additional W-dependent contribution whose source is unknown; it is not
explained by the ALU-visible row value alone.

##### Multiplier source routing and row writes

When SFU operand bit 3 is set (selectors 8..15 in the tested family), the
major magnitude M is injected into multiplier source slot r2. The SFU result
is also injected into source slot `selector & 7` when that slot is r0..r3.
If both injections target r2 (selector 10), the SFU result takes precedence.
Other multiplier row-source slots see the row values after the SFU row
writes.

For the tested single-step opcodes RCP, RSQ, SQRT, LG2 and FRC, bit 3 also
writes a face descriptor to row 2:

$$
2d + (s < 0), \quad
d = \arg\max_i |r_i|, \quad s = r_d.
$$

Ties select the highest component index. If d is 0 or 1, row d receives
`-sign(s)` times the pre-word row-2 value. If d is 2, row 0 receives
`sign(s)` times its pre-word value. Rows not mentioned retain their
values. The zero vector produces descriptor 4. The paired PRE/second-step
operations have not been tested for these side effects.

##### Cube-coordinate preparation

The sequence

```
sfu:  rcp r10
mul0: r0, r2, r0
mul1: r1, r2, r1
```

uses the major-axis normalization above. Here `r10` is SFU operand
selector 10. With input direction (x, y, z), the generated rows are:

| Dominant component | Descriptor / face | Row 0 | Row 1 |
|:-------------------|:------------------|:-----:|:-----:|
| +X                 | 0 / +X            | -z/M  | +y/M  |
| -X                 | 1 / -X            | +z/M  | +y/M  |
| +Y                 | 2 / +Y            | +x/M  | -z/M  |
| -Y                 | 3 / -Y            | +x/M  | +z/M  |
| +Z                 | 4 / +Z            | +x/M  | +y/M  |
| -Z                 | 5 / -Z            | -x/M  | +y/M  |

The six descriptors correspond to the cube faces +X, -X, +Y, -Y, +Z
and -Z. Row 0 agrees with the cube S coordinate; row 1 is the negative
of the cube T coordinate on all six faces. The sign conversion between
row 1 and sampled T occurs on the texture-sampling side; its internal
location is unknown. The descriptor agrees with the selected face, but
whether TEX reads row 2 directly or receives equivalent sideband state is
unknown. Ties select the highest-index component, near-ties use the
strict maximum, and the zero vector selects +Z.

##### Multiplier inputs and interpolation weights

In either multiplier source field, selectors 0..3 select row registers
0..3 as FP20. Write FP20 values to these rows before using them as
multiplier inputs; an FX10-only write is not a valid FP20 seed. `mul0` and `mul1` can produce
independent results in one MFU word.

Interpolation fetches use barycentric-weight state established by earlier
multiplier operations. A fetch uses weights written earlier in the same
batch or in a preceding batch; later writes do not affect an earlier fetch.
The maximum lifetime of this state is unknown. An unwritten weight is not a
defined zero.

#### Interpolation

Let `lambda_i` be the screen-space barycentric weight of vertex i and
`W_i` its clip-space W. The first and second barycentric selectors provide
values proportional to `lambda_i / W_i`. Define the perspective denominator

$$
D = \sum_i \frac{\lambda_i}{W_i}.
$$

The reciprocal of SFU operand selector 4 supplies the common normalization
factor. Multiplying the first and second barycentric values by this factor
gives the perspective-correct weights
`(lambda_i / W_i) / D`; the third weight is `1 - w0 - w1`.
Varying interpolation uses the weighted sum of the vertex values.

For the FP20 interpolation path, IPL operand slot k fetches varying
component k into row k. If an IPL fetch and `sfu: rcp r10` occur in the same
MFU word, the SFU uses the row values from before that word's fetch; the
newly fetched values are visible to subsequent MFU words.

Fragment fetch selects a TRAM row and component. The assignment of vertex
exports to TRAM locations is handled by the LINK program; the physical
TRAM allocation and the proprietary per-chunk varying descriptor are not
fully understood. See [Shader Linking](shader-linking.md).

#### SFU selector 4 and the perspective denominator

The token `r4` in `sfu: rcp r4` is SFU operand selector 4, not ALU row
register 4. It supplies a per-fragment quantity proportional to

$$
Q_4 = 2^{16} D, \qquad D = \sum_i \frac{\lambda_i}{W_i}.
$$

Thus `sfu: rcp r4` returns approximately `1 / (2^16 * D)`. With
constant clip W, D reduces to `1 / W`; with unequal vertex W it follows
the per-fragment perspective denominator. The exact internal precision is
not established.

The MFU multiplier source selector 4 is a different input and does not
select Q4. The three uses of the spelling r4 (SFU operand, multiplier
source and ALU row register) must not be confused.

#### Fragment z component

The fragment shader obtains clip-space z and w from the ordinary LINK copy
of the vertex position export and fetches those lanes through IPL. The
fragment depth is consistent with

$$
window\_z = (clip\_z / clip\_w) * viewport\_scale + viewport\_bias.
$$

The viewport scale and bias are render state supplied by the driver. The
LINK `(z)` modifier is not the source of fragment z in the tested path;
the ordinary position export is used. The raw readback has limited precision,
and varying clip-w behavior has not been fully characterized.

## TEX instruction word encoding

TEX reads S, T, R and LOD as FP20 values from the first row of the pixel
packet, using the register group selected by bit 4. Coordinates must be
present in those row registers before the TEX stage; ALU-produced coordinates
are read from a preceding batch. The producer must write FP20 to both halves
of the row (`.lh`); an FX10 low-half-only write is not a valid TEX coordinate. TEX writes the sampled RGBA result as FX10
halves to the register pair selected by bit 5. The sample is available to the
ALU and DW stages of the same batch in the tested `alu_buffer_size = 1`
configuration.

|   Bits | Meaning                              |
|-------:|:-------------------------------------|
|     13 | explicit LOD                         |
| 14..31 | ???                                  |
|     12 | LOD bias                             |
|     11 | ???                                  |
|     10 | fetch enable                         |
|   6..9 | ???                                  |
|      5 | destination pair select              |
|      4 | coordinate/LOD register group select |
|   0..3 | sampler index                        |

### Sampler and enable

Clearing bit 10 suppresses the fetch and leaves the destination registers
unchanged. A control with bit 10 set overwrites the same registers, confirming
that the disabled case is not a fetch that writes zero.

### Coordinate and destination registers

The coordinate components S, T, R and the LOD value are read as FP20 from the
row registers:

|  Value | Meaning (S, T, R, LOD order) |
|-------:|:-----------------------------|
|      1 | R2, R3, R0, R1               |
|      0 | R0, R1, R2, R3               |

Bit 5 selects the destination pair:

|  Value | Meaning |
|-------:|:--------|
|      1 | R2-R3   |
|      0 | R0-R1   |

The RGBA channel order was confirmed through both destination pairs,
r0-r1 and r2-r3. The four components retain RGBA order in the tested
readback paths.

Wrapping and filtering modes are configured in sampler state, separately
from the TEX instruction word. They are not encoded by the fields documented
here.

### Cube-map sampling

The Tegra 2 cube-sampling path selects faces in the order +X, -X, +Y,
-Y, +Z and -Z. The MFU preparation described above produces row 0 as the
cube S coordinate and row 1 as the negative of the cube T coordinate.
The sign conversion occurs in the texture-sampling path, but its internal
location is unknown.

The row-2 descriptor agrees with the selected face, but direct consumption
of row 2 by TEX has not been established. The tested cube mapping uses the
GLES 2.0 face-coordinate convention on all six faces.

### LOD selection

Bit 12 selects LOD bias. When bit 12 is clear, bit 13 selects explicit LOD.
With both bits clear, the LOD register is ignored and the texture unit uses a
derivative-based estimate. When both bits are set, bias takes precedence in
the tested hardware.

The derivative-based path is handled by the fixed-function texture/sampler
hardware. The exact derivative reduction, mip-level thresholds, and filtering
policy are outside the scope of this instruction-word reference.

## DW instruction word encoding

Data write instruction controls write of values contained in the row registers R0-R1 / R2-R3 to the destination render target.

|   Bits | Meaning                 |
|-------:|:------------------------|
| 18..31 | ???                     |
| 16..17 | render-target class     |
|     15 | source registers select |
| 11..14 | ???                     |
|     10 | stencil write           |
|   6..9 | ???                     |
|   2..5 | render target index     |
|   0..1 | write mode              |

The low two bits select the operation: 0 is a no-op, 1 is an ordinary
render-target write, 2 is a single-register spill write (`r0`), and 3 is a
multi-register spill write. They are a mode field, not a simple enable bit.
Bits 16..17 are a render-target class, separate from the target index. In the
tested AR20 paths, class 1 is used for depth and class 2 for ordinary target
stores. Class 0 also worked in some contexts; the remaining class meanings
are unknown.

#### Source registers select:

The effect of source-register selection during depth or stencil writes is
unknown.

|  Value | Meaning |
|-------:|:--------|
|      1 | R2-R3   |
|      0 | R0-R1   |

#### Render targets usage

Some of the render targets have an additional special purpose, like depth/stencil store. They are hardwired and their special purpose is active under certain conditions, like when depth/stencil test is enabled.

#### DW execution and batching

The ALU/DW buffer groups `alu_buffer_size` consecutive batches. When a group
contains exactly one DW and it is in the group's first batch, the store
completes at the end of the group and sees row-register writes made by later
batches in that group. This behavior was tested with group sizes 2, 3 and 4;
other sizes and arrangements are not established.

The count field in the fragment start word at `0x520` counts execution
slots: `number_of_batches * alu_buffer_size`. A count that is not a multiple
of the group size hangs the draw. The driver currently writes the batch count,
so its dispatch path uses `alu_buffer_size = 1`.

| Render target | Usage                    |
|--------------:|:-------------------------|
|             0 | Depth buffer             |
|             1 | Color buffer             |
|             2 | Stencil buffer           |
|             3 | Auxiliary shader surface |
|             4 | Register-spill surface   |
|         5..12 | MRT 1 + i                |

RT3 is an auxiliary shader-accessible surface, not a fixed-function coverage
target.

## PSEQ instruction word encoding

PSEQ (Program Sequencer) fetches a selected render target into one of the
two row-register pairs. The observed fetch encoding is
`0x00800008 | (N << 16) | (pair << 1)`, where N is the render-target index
and pair is 0 for r0/r1 or 1 for r2/r3. For example, `0x00820008` selects
RT2 and r0/r1.

|   Bits | Meaning                 |
|-------:|:------------------------|
| 25..31 | ???                     |
|     24 | partial-write path      |
|     23 | fetch enable            |
| 20..22 | ???                     |
| 16..19 | render-target index     |
|  4..15 | ???                     |
|      3 | fetch enable            |
|      2 | ???                     |
|      1 | dest registers select   |
|      0 | ???                     |

Both bits 3 and 23 must be set for the ordinary fetch. Clearing either one
suppressed the fetch and left the destination registers at their previous
values.

#### Destination registers select:

| Value | Meaning   |
|------:|:----------|
|     1 | R2 - R3   |
|     0 | R0 - R1   |

Bits 16..19 select the render target. Fetches from bound RT1, RT3, RT4 and RT5 surfaces return the source values.
Results for unbound target indexes are undefined.

### Render-target formats

For RT5, RGBA8888 preserves all four components in R, G, B, A order. The
narrower formats convert as follows:

| Format   | Result             |
|:---------|:-------------------|
| RGBA8888 | RGBA               |
| A8       | (0, 0, 0, A)       |
| L8       | (L, L, L, 1.0)     |
| RGB565   | RGB 5/6/5, A = 1.0 |

The round-trip establishes these mappings for the tested formats and RT5
configuration, not for every target class or surface layout.

### Partial-write path

With bit 23 set, bit 24 selects a different observed path: the normal fetch
does not occur, but the fourth component of the low destination word is
cleared. This is a partial write, not ordinary fetch suppression. The role of
the other fields in this form is unknown.

### Addressing limits

PSEQ fetch addressing follows the fetching fragment's window position, not
an address left by a preceding DW store. A source map shifted by 16 columns
is read back with the same shift.

The identity mapping also holds for the tiled framebuffer, linear and tiled
RT3, and a linear allocation with 16 texels of row-pitch padding. A tiled RT3
allocation 16 texels wider than the target retains the same mapping. Other
tile layouts and padding amounts are not characterized.

Within one submission, a PSEQ fetch reads the most recent preceding write to
the source surface. In the fetching draw, a store before the fetch is visible;
a store after the fetch does not change the value already fetched. This
ordering does not establish synchronization across separate submissions.

The address-generation mechanism is unknown; the available results do not
distinguish position registers from the fragment's own target coordinate.
PSEQ visibility to MFU or ALU in the same batch, cross-submission visibility,
source/destination aliasing, and other read/write orderings are unknown.

## More patents

These seems to be for Tegra:
- [US8314803: "Buffering deserialized pixel data in a graphics processor unit pipeline"](https://patents.google.com/patent/US8314803)
- [US9183607: "Scoreboard cache coherence in a graphics pipeline"](https://patents.google.com/patent/US9183607)
- [US7808512: "Bounding region accumulation for graphics rendering"](https://patents.google.com/patent/US7808512)
- [US8441497: "Interpolation of vertex attributes in a graphics processor"](https://patents.google.com/patent/US8441497)

These seems to be for GoForce (based on filing dates):
- [US7969446: "Method for operating low power programmable processor"](https://patents.google.com/patent/US7969446)
- [US8749576: "Method and system for implementing multiple high precision and low precision interpolators for a graphics pipeline"](https://patents.google.com/patent/US8749576)
- [EP1759380: "Low power programmable processor"](https://patents.google.com/patent/EP1759380)
- [US7298375: "Arithmetic logic units in series in a graphics pipeline"](https://patents.google.com/patent/US7298375)
- [US7724263: "System and method for a universal data write unit in a 3-D graphics pipeline including generic cache memories"](https://patents.google.com/patent/US7724263)
- [EP1665165: "Pixel processing system and method"](https://patents.google.com/patent/EP1665165)
- [US8711155: "Early kill removal graphics processing system and method"](https://patents.google.com/patent/US8711155)
- [US7199799: "Interleaving of pixels for low power programmable processor"](https://patents.google.com/patent/US7199799)
