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
Negative values in the `rC * rD` candidate and negative zero have not been
tested.

The MIN/MAX pseudo-code entries describe the tested form with the fourth
source set to `#1`. The first term is multiplied by `rB`, while the second
term is `rC`; both operations compare signed values, and result scaling
follows the selected result. Other fourth-source encodings are not established.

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

#### mul0..1

| Bits  | Meaning              |
|------:|:---------------------|
| 8..10 | destination register |
|  4..7 | source register 1    |
|  0..3 | source register 0    |

##### mul0..1 destination registers:

| Value | Meaning            |
|------:|:-------------------|
|     0 | ???                |
|     1 | barycentric weight |
|  2..3 | ???                |
|     4 | row register 0     |
|     5 | row register 1     |
|     6 | row register 2     |
|     7 | row register 3     |

##### mul0..1 source registers:

The SFU result is evaluated first and is available to use by MUL's via "SFU result" register.

|  Value | Meaning                 |
|-------:|:------------------------|
|   0..3 | row register 0..3       |
|   4..7 | ??? (global registers?) |
|   8..9 | ???                     |
|     10 | SFU result              |
|     11 | barycentric coef 0      |
|     12 | barycentric coef 1      |
|     13 | 1.0                     |
| 14..15 | ???                     |

#### Interpolation

The barycentric interpolation weights are the MUL's results written to the "barycentric weight" destination register. The weight w0 (related to the first triangle vertex - the "barycentric coef 0" source register) is hardwired to the result of the mul0, the second vertex w1 ("barycentric coef 1" source register) to the mul1. Again, only destination "barycentric weight" registers are hardwired, "barycentric coef" sources are not. The third vertex weight is derived from the w0 and w1 as "1.0 - w0 - w1". The SFU operation should be set to "rcp r4".

	barycentric weight = barycentric coef * 1.0 / w

#### Fragment w component

The w component is stored in the r4 and available to the first instruction of the scheduled MFU instructions sequence.

#### Fragment z component

The z component comes in some form via r3. The fetch operation of the r3 should be set to NOP with "saturation" being enabled for r3. After the r3 has been populated, the following expansion should be performed:

	gl_FragCoord.z = 1/1000 + max(0.0, r3.low) * 1/4000 + max(0.0, r3.high) * 1/4

There is also dependency on the linker: it should perform the "magic" write to the TRAM0.w with "VEC4 select = VEC4.z".

## TEX instruction word encoding

The TEX instruction takes the texture coordinates and LOD bias from the first row of the pixel packet (i.e. R0-R3 registers) and writes the sampled data to that first row as well. 

|   Bits | Meaning                               |
|-------:|:--------------------------------------|
| 13..31 | ???                                   |
|     12 | enable bias                           |
|     11 | ???                                   |
|     10 | enable                                |
|   6..9 | ???                                   |
|      5 | sampled data destination regs select  |
|      4 | texcoords / lod regs select           |
|   0..3 | sampler index                         |


#### Texture coordinates and LOD registers select:

The texture coordinate components (S, T, R) and level-of-detail bias are loaded from the row registers as fp20's.

|  Value | Meaning (S, T, R, LOD order) |
|-------:|:-----------------------------|
|      1 | R2, R3, R0, R1               |
|      0 | R0, R1, R2, R3               |

#### Sampled data destination registers select:

The sampled RGBA data is stored in the two registers as four fx10's.

|  Value | Meaning |
|-------:|:--------|
|      1 | R2-R3   |
|      0 | R0-R1   |

## DW instruction word encoding

Data write instruction controls write of values contained in the row registers R0-R1 / R2-R3 to the destination render target.

|   Bits | Meaning                 |
|-------:|:------------------------|
| 16..31 | ???                     |
|     15 | source registers select |
| 11..14 | ???                     |
|     10 | stencil write           |
|   6..9 | ???                     |
|   2..5 | render target index     |
|      1 | ???                     |
|      0 | enable                  |

#### Source registers select:

Seems have no effect when the depth or stencil write enabled.

|  Value | Meaning |
|-------:|:--------|
|      1 | R2-R3   |
|      0 | R0-R1   |

#### Render targets usage

Some of the render targets have an additional special purpose, like depth/stencil store. They are hardwired and their special purpose is active under certain conditions, like when depth/stencil test is enabled.

| Render target | Usage             |
|--------------:|:------------------|
|             0 | Depth buffer      |
|             1 | Color buffer      |
|             2 | Stencil buffer    |
|             3 | Coverage buffer ? |
|             4 | Spill buffer      |
|         5..12 | MRT n+1           |

## PSEQ instruction word encoding

PSEQ stands for Program Sequencer. It fetches raw data from a selected render target, converts that data into FX10 [FP20(?)] format and loads it into registers.

|   Bits | Meaning                 |
|-------:|:------------------------|
| 24..31 | ???                     |
|     23 | enable (?)              |
| 20..22 | ???                     |
| 16..19 | render target select    |
|  4..15 | ???                     |
|      3 | enable (?)              |
|      2 | ???                     |
|      1 | dest registers select   |
|      0 | ???                     |

Note: bit 3 and bit 23 seems to usually be set together. It's not known which one is the actual enable-bit.

#### Destination registers select:

| Value | Meaning   |
|------:|:----------|
|     1 | R2 - R3   |
|     0 | R0 - R1   |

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
