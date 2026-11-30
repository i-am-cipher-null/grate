## Vertex assembler

The vertex assembler program is defined by the five code sections:

#### .attributes section

Defines input vertex attributes that will be enabled in the input attributes mask.

Example:

	.attributes
		[0] = "position";
		[1] = "color";

Here attributes 0 and 1 will be enable in the input mask. 

#### .exports section

Defines output vertex registers that will be enabled in the output attributes mask.

Example:

	.exports
		[0] = "gl_Position";
		[7] = "vcolor";

Here export registers 0 and 7 will be enable in the output mask. 

#### .constants section

Defines 32bit float constants that will be populated into the constant/uniform vec4 vertex registers.

Example:

	.constants
		[0].y  = 1.5;
		[12].z = -100.0;

Here a float value 1.5 will be loaded to the "y" component of the constant register 0 and value -100.0 to the "z" of register 12.

#### .uniforms section

Defines locations of uniforms that will be exposed to a shader user.

Example:

	.uniforms
		[100] = "uniform_100";
		[135] = "uniform_135";

Here two constants locations 100 and 135 will be available for a lookup to a user of the shader program by names "uniform_100" and "uniform_135" respectively.

#### .asm section

Defines the actual vertex assembler. Instruction consists of the "EXEC" preamble, modifiers given in parens, one vector operation and one scalar operation, a termination semicolon.

Preamble:

There are two kinds of the instruction preamble: a regular "EXEC" and "EXEC_END". The latter will set the instructions "end of program" bit. 

Modifiers:
- p.xyzw - predicate swizzle, swizzles the condition register components when performing condition check
- cs - condition set
- eq - condition register state test: equal to 0
- lt - condition register state test: less than 0
- gt - condition register state test: greater than 0
- cc - condition check enable
- cwr - condition register write enable
- cr=n - selects condition register "n" to use, where "n" is either 0 or 1.
- export[n]=src - selects export register "n" and it's "src", where "src" is either "vector" or "scalar"

Operations:

A typical operation takes the following form:

	OPCODE rD.mask, -mod(rA.swizzle), -mod(rB.swizzle), -mod(rC.swizzle)

- OPCODE is one of scalar/vector opcodes.
- rD mask "xyzw" / "*" defines the write-enable mask.
- The source register modifier "mod" is optional, where "mod" is "abs" (absolute).
- The scalar NOPs or vector NOPv operations could be omitted for brevity.
- Source registers (rA, rB, rC) are: general purpose rN, where N is 0-31; constant c[N], where N is 0-255; attribute
a[N], where N is 0-31.
- Destination register rD is rN or address register A0, depending on the operation.
- Relative addressing could be applied to the constant, attribute and export registers, hence they are given in square brackets.
- Source register swizzle "xyzw", swizzles the respective components of the source register.

Example:

	.asm
	EXEC(export[A0.z + 3]=vector)
		MOVv r0.x**w, -abs(a[0].xyzw)
		NOPs
	;

Here scalar operation is NOP, vector operation is MOV: the content of "x" and "w" components of an attribute register a0 (absolute'd and negated) will be written to the respective components of the destination register r0, as well as to the export register, which is addressed relatively to the address register A0.z by +3. 

## Fragment assembler

The fragment assembler is defined by the fragment program parameters, the uniform constants and the instructions.

#### Parameters

Fragment program parameters must precede the .constants and .asm sections:

- `alu_buffer_size = N`, where N is 1..4, sets the number of execution
  batches in an ALU/DW buffer group. It does not set the number of ALU
  packets in a batch.
- `pseq_to_dw_exec_nb = N`, where N is 0..?, is the fragment-program
  metadata value used by the runtime to control PSEQ-to-DW execution.

#### Constants

The .constants code section defines the fragment program constants. The postfix of the constant register index defines the format of the float value and it's sub-location within the register value:
- ".l" and ".h" the float is converted to fx10 and stored in low/high halves of the constant register respectively
- no postfix - float is converted to fp20

A 32bit raw hex value could be used as well.

Example:

	.constants
		[0]   = 0.1;
		[1].l = 0.2;
		[1].h = -0.3;
		[2]   = 0x12345678;

Here: 0.1 is stored in the uniform register 0 as fp20, 0.2 is stored in the low halve uniform register 1 as fx10, -0.3 is stored in the high halve uniform register 1 as fx10, a raw hex value 0x12345678 is written to the uniform register 2.

#### Uniforms

The .uniforms code section defines the fragment program uniforms locations that will be exposed to a shader user. Syntax is akin to the .constants section, a uniform location name is given instead of a constant value.

Example:

	.uniforms
		[0]   = "uniform_0_fp20";
		[1].l = "uniform_1_fx10_low";
		[3].h = "uniform_3_fx10_high;

Here 3 uniforms will be available for a lookup to a shader user:
- fp20 typed "uniform_0_fp20" of constant 0
- fx10 typed "uniform_1_fx10_low" of constant 1 low halve
- fx10 typed "uniform_3_fx10_high" of constant 3 high halve

#### Instructions

The .asm section defines a sequence of execution batches. Each batch starts
with `EXEC` and ends with a semicolon. A batch contains one PSEQ entry, up to
three MFU instruction words, one TEX entry, up to three ALU packets, and one
DW entry. The optional `ALU_COMPLEMENT` word is associated with that batch.

Fragment instruction takes the following form:

	EXEC
		PSEQ:	OPCODE operands
		MFU:	OPCODE operands
		TEX:	OPCODE operands
		ALU:
			ALU0:	OPCODE operands
			ALU1:	OPCODE operands
			ALU2:	OPCODE operands
			ALU3:	OPCODE operands
		ALU_COMPLEMENT: HEX
		DW:	OPCODE operands
	;

For brevity, "OPCODE operands" could be replaced with a "NOP", so the sub-instruction will be set to the respective No-Operation opcode.

Example:

	EXEC
		PSEQ:	NOP
		MFU:	NOP
		TEX:	NOP
		ALU:
			ALU0:	NOP
			ALU1:	NOP
			ALU2:	NOP
			ALU3:	NOP
		DW:	NOP
	;

Here all sub-instructions are NOP's.

A batch can schedule at most three MFU words and three ALU packets. An MFU
entry is one 64-bit word. An ALU entry is one four-slot packet, with slots
written as `ALU0:` through `ALU3:`. The ALU3 slot can instead carry embedded
immediate values. Repeating `MFU:` or `ALU:` appends another word or packet
to that batch. The assembler generates the MFU and ALU schedule streams; the
source syntax does not expose schedule addresses.

The assembler accepts at most 64 execution batches, 64 MFU words and 64 ALU
packets in total. These are assembler limits, not a statement of the
hardware's maximum executable program size.

Example:

	EXEC
		PSEQ:	OPCODE operands

		MFU:	OPCODE operands
		MFU:	OPCODE operands
		MFU:	OPCODE operands

		TEX:	OPCODE operands

		ALU:
			ALU0:	OPCODE operands
			ALU1:	OPCODE operands
			ALU2:	OPCODE operands
			ALU3:	OPCODE operands
		ALU:
			ALU0:	OPCODE operands
			ALU1:	OPCODE operands
			ALU2:	OPCODE operands
			ALU3:	OPCODE operands
		ALU_COMPLEMENT: HEX

		DW:	OPCODE operands
	;

Here three MFU sub-instructions and two ALU sub-instructions will be executed consecutively.

To skip the MFU and/or ALU stages, i.e. to not schedule them during an exec batch, they (sub-instructions) should omitted from the instruction.

Example:

	EXEC
		PSEQ:	OPCODE operands
		TEX:	OPCODE operands
		DW:	OPCODE operands
	;

Here no MFU and no ALU sub-instructions will be scheduled-executed.

For brevity, PSEQ/TEX/DW sub-instructions and ALU_COMPLEMENT could be omitted from the instruction exec batch, they will be NOP's effectively.

Example:

	EXEC
		MFU:	OPCODE operands
	;

Here PSEQ/TEX/DW are NOP's, one MFU sub-instruction is scheduled and ALU stage is skipped.

Any stage entry can be supplied as raw hexadecimal when the structured
syntax does not expose the required fields. PSEQ, TEX and DW entries are one
32-bit word. MFU and ALU entries are 64-bit words written as two 32-bit
values, high word first and low word second. `ALU_COMPLEMENT` takes one
32-bit word per batch.

Example:

	EXEC
		MFU:	0x00000000, 0x12345678
		ALU:
			ALU0:	0x00000000, 0x12345678
		ALU_COMPLEMENT: 0x00000000
		TEX:	0x00000000
		DW:	0x00000000
	;

Raw words are passed through without symbolic field validation. For MFU,
PSEQ, TEX, DW and ALU slots, the disassembler emits raw word(s) when a
structured form would lose fields it does not represent. ALU slot raw words
are the high and low halves of the 64-bit slot instruction. The ALU
complement is emitted as a raw 32-bit value when nonzero.

#### PSEQ sub-instruction

The assembler accepts `NOP`, a raw 32-bit word, or the common ordinary
render-target fetch form:

	PSEQ:	fetch rtN, rA, rB

- `N` is the render-target index, 0..15.
- `rA,rB` must be either `r0,r1` or `r2,r3`.

The fetch word is `0x00800008 | (N << 16) | (pair << 1)`, where pair is 0
for r0/r1 and 1 for r2/r3. Other PSEQ modes remain available as raw words.
The disassembler prints this common form symbolically and preserves other
encodings as raw hexadecimal.

Example:

	EXEC
		PSEQ:	fetch rt2, r0, r1
	;

#### MFU sub-instruction

The MFU sub-instruction consists of four sub-operations: special function, 2 multipliers and a fetch-interpolate. It takes the following form:

	EXEC
		MFU:	sfu: rcp r4
			mul0: dst0, src0, src1
			mul1: dst0, src0, src1
			ipl: var0, var1, var2, var3
	;

The special function is evaluated first, multipliers second and varyings fetch and interpolate the last.

The special function:

	sfu: OPCODE operand

- `OPCODE` is one of the MFU special-function operations.
- `rN` is the six-bit SFU operand selector, not always an ordinary row
  register. Selectors 0..3 address row registers r0..r3. RCP selectors 4..7
  select the perspective-denominator and row-indexed normalization paths;
  selectors 8..15 select the major-axis normalization family. For example,
  `sfu: rcp r4` selects the perspective denominator and `sfu: rcp r10`
  selects the major-axis normalization operation. See the fragment shader
  ISA reference for the selector behavior.

Multipliers:

	mul0: dst0, srcA, srcB
	mul1: dst1, srcC, srcD

Multipliers are evaluated simultaneously: dst0 = srcA * srcB, dst1 = srcC * srcD.

- destination registers:
	- `bar` - barycentric weight
	- `rN` - current row register, N is 0..3
	- `dstN` - raw three-bit destination selector, N is 0..7

- source registers:
	- `bar0`, `bar1` - barycentric coefficients 0 and 1
	- `sfu` - result of the SFU operation (multiplier source selector 10)
	- `rN` - current row register, N is 0..3
	- `srcN` - raw four-bit source selector, N is 0..15
	- `#1` - constant 1.0

The multiplier source selector is independent of the six-bit SFU operand
selector. For example, multiplier source `sfu` is selector 10; it does not
refer to SFU operand selector r10.

The fetch and interpolate:

	ipl: mod(tN.fmt), mod(tN.fmt), mod(tN.fmt), mod(tN.fmt)

- tN.fmt - TRAM row N will be read in as one fp20 or two fx10 (fmt), or could be a NOP to skip the read of a row component. The first tN.fmt operand is the TRAM's row "x" component and so on.
- An optional `sat(tN.fmt)` modifier saturates the fetched value. The
  assembler also accepts `sat(NOP)`; plain `NOP` leaves the destination row
  unchanged, while `sat(NOP)` writes zero.

Example:

	EXEC
		MFU:	sfu: rcp r4
			mul0: bar, sfu, bar0
			mul1: bar, sfu, bar1
			ipl: t2.fx10, t7.fp20, NOP, sat(t5.fp20)
	;

Here the SFU performs 1.0 / w, multipliers program barycentric weights using SFU result and barycentric cefficients, IPL performs a read from TRAM, interpolates the read components and stores the result into the "pixel packet" r0, r1, r2, r3 row registers.
- tram2.x read as two fx10 and stored into the r0 of the "pixel packet" row
- tram7.y read as fp20 and stored into the r1 of the "pixel packet" row
- the r2 of the "pixel packet" row is untouched
- tram5.w read as fp20, clamped to 0..1 and stored into the r3 of the "pixel packet" row

Example:

	EXEC
		MFU:	sfu: RCP r1
	;

Here a reciprocal operation is applied to the register r1, r1 = 1.0 / r1. Multipliers and interpolation are NOP's.

#### TEX sub-instruction

The structured syntax supports implicit-LOD sampling, LOD-bias sampling and
explicit-LOD sampling:

	EXEC
		TEX:	tex rg, ba, texID, s, t, r
		TEX:	txb rg, ba, texID, s, t, r, lod_bias
		TEX:	txl rg, ba, texID, s, t, r, lod
	;

The destination pair must be either r0/r1 or r2/r3. Coordinates are read as
FP20 from one of two register groups: r0, r1, r2, r3 or r2, r3, r0, r1.
The sampled RGBA result is written as FX10 halves to the selected destination
pair.

- `tex` leaves both LOD-control bits clear and uses derivative-based LOD.
  No LOD source operand is supplied.
- `txb` sets the LOD-bias bit and reads the fourth value in the selected
  register group as the bias.
- `txl` sets the explicit-LOD bit and reads the fourth value as the LOD.

When both LOD-control bits are set, bias takes precedence. The structured
syntax represents bias and explicit LOD separately; use a raw 32-bit TEX
word to encode both bits or other unexposed fields. The disassembler emits
raw hexadecimal if unknown TEX fields would otherwise be lost. Sampler
wrapping, filtering and mip state are configured separately from this word.

Examples:

	EXEC
		TEX:	tex r2, r3, tex14, r0, r1, r2
	;

	EXEC
		TEX:	txb r0, r1, tex3, r0, r1, r2, r3
	;

	EXEC
		TEX:	txl r0, r1, tex3, r0, r1, r2, r3
	;

#### ALU sub-instruction

The ALU sub-instruction consists of four ALU instructions, one per ALU, and an ALU_COMPLEMENT hex value (one per exec batch).

ALU instruction takes the following form:

	OPCODE rDst.mask, -mod(rA)*2-1, -mod(rB)*2-1, -mod(rC)*2-1, -mod(rD)*2-1 (modifier)

- OPCODE is one of the ALU operations: MAD, MUL, MIN, MAX or CSEL. The MUL operations is effectively a MAD with an "addition disable" bit set.
- rDst is the destination register; it's mask is 'lh', 'l\*', '\*h' or '\*\*', where 'l' - enabled write to the low halve, 'h' - to the high and '*' disables the write to the respective halve. The write-mask defines the destination format for the MAD/CSEL instructions: both halves - fp20, one halve - fx10 low/high.
- rA, rB, rC and rD are the source registers. The format is defined by a register postfix:
	- ".l" - fx10 low halve of the source register is read
	- ".h" - fx10 high halve of the source register is read
	- no postfix - the source register is read as fp20
- optional operand rX modifier, X is for A-B-C-D:
	- absolute modifier, abs(rX)
	- multiply by 2, rX * 2 (not applicable to rD)
	- decrement by 1.0, rX - 1; only affects the fx10 typed rX
	- negate modifier, -rX (not applicable to rD)
- optional instruction modifiers are given in parens after the operands:
	- `this` - sets the packet-local `recv` bit; this slot adds the preceding
  slot's raw result to its accumulator.
	- `other` - sets the packet-local `send` bit; this slot sends its raw
  result to the destination slot's accumulator.
	- eq - rDst result "equal to 0" ? 1.0 : 0.0.
	- gt - rDst result "greater than 0" ? 1.0 : 0.0.
	- ge - rDst result "greater or equal to 0" ? 1.0 : 0.0.
	- x2 - rDst result multiplied by 2.
	- x4 - rDst result multiplied by 4.
	- /2 - rDst result divided by 2.
	- sat - rDst result is clamped to 0..1.

These modifiers select packet-local accumulation. They are distinct from
the group-scoped `alu0..alu3` result-forwarding path.

ALU registers:
- `rN` - ALU buffer row register, N is 0..15 (four registers per row)
- `gN` - general-purpose register, N is 0..7
- `aluN` - ALU result register, N is 0..3; a result-forwarding path rather
  than general-purpose storage
- `immN` - ALU3 immediate constant, N is 0..2
- `lp` - low-precision register; use `lp` as a destination and `#0` or
  `#1` as a source
- `uN` - uniform source register, N is 0..31; uniform destinations are
  restricted to u0..u7
- `crN` - condition register, N is 0..15
- `posx` - fragment position X plus 8192.0
- `posy` - 8192.0 plus target height minus one minus fragment position Y
- `pface` - polygon face direction
- `rB` / `rC` - only valid as rD; copies ALU source register rB or rC
- `kill` - discard the fragment

Example:

	EXEC
		ALU:
			ALU0:	MUL  u3.lh,  r3,         posx,       r1.l - 1,   rB        (x2)(this)
			ALU1:	CSEL cr6,    r2,         u5.h,       #0,         #1
			ALU2:	MIN  r2.*h,  r1,         #1,         r2 * 2,     abs(rC)
			ALU3:	MAD  r2.l*,  r0,         #1,         alu2,       #1
	;

The ALU3 could be traded for the immediate constants, it takes the following form:

	imm0 = float, imm1 = float, imm2 = float

If immN is postfix'ed with ".l" / ".h", the fx10 representation of a float
value will be loaded into the respective half of the immediate constant.
Without a postfix, the FP20 representation is loaded. Decimal literals may
use exponent notation. A hexadecimal literal can specify the raw immediate
bits: 20 bits for FP20, or 10 bits for an FX10 half. The disassembler uses
sufficient decimal precision for finite values and hexadecimal for FP20
exponent-code `0x3f` patterns to preserve their encoded bits. 

Example:

	EXEC
		ALU:
			ALU0:	MAD  cr0,    imm0.h,     #1,         imm1,       rB   (gt)
			ALU1:	MAD  lp,     -posx,      #1,         #0,         #1   
			ALU2:	NOP 
			ALU3:	imm0.h = -0.187500, imm1 = 8192.000000
	;

#### DW sub-instruction

The structured syntax supports ordinary render-target writes and stencil
writes:

	EXEC
		DW:	store rtX, rA, rB
		DW:	store stencil
	;

For an ordinary store, `rA,rB` must be either r0/r1 or r2/r3. The selected
pair supplies four FX10 components in RGBA order. The structured store
encodes write mode 1 and render-target class 2. The stencil form selects
RT2 and sets the stencil-write bit.

The ISA also defines write mode 0 (no-op), mode 2 (single-register spill)
and mode 3 (multi-register spill), as well as other render-target classes.
These forms are not exposed as structured DW operations; use
`DW: 0x........` to encode them. The disassembler emits raw hexadecimal
for modes, classes or fields it cannot represent without loss.

Example:

	EXEC
		DW:	store rt1, r2, r3
	;

## Linker assembler

The linker assembler defines which vertex export registers will be copied to the TRAM, hence the (from)export register-(to)TRAM row locations, to what format the exported vertex register components will be converted during the copying to the TRAM and how the TRAM row component will be interpolated during the rasterization stage of graphics pipeline.

There is only one LINK instruction, which takes the following form:

	LINK fmt (mod), fmt (mod), fmt (mod), fmt (mod), tramN.swizzle, exportM (z)

- fmt - destination TRAM component format:
	- fp20 - 20-bit float
	- fx10.l - 10-bit fixed-point value in the low half of the TRAM component
	- fx10.h - 10-bit fixed-point value in the high half of the TRAM component
	- NOP - leave the TRAM component unaffected
- mod - component modifiers, given in parentheses; modifiers can be combined:
	- `cw` - component is constant across rasterization width
	- `cl` - component is constant across rasterization length
	- `dis` - disable interpolation for the component
- `tramN.swizzle` - TRAM row N, where N is 0..15; the four swizzle letters
  select the destination component for each source export component
- `exportM` - M-th enabled vertex export, not necessarily vertex register M
- `(z)` - select the special VEC4.x = VEC4.z LINK mode. This is not the
  ordinary path for fragment depth. The ordinary position export supplies
  clip-space z and w; fetch those components through IPL to obtain
  `gl_FragCoord.z`. See [Shader Linking](shader-linking.md).

The linker assembler accepts the `cw`, `cl` and `dis` modifiers shown
above. It has no raw-word form for other LINK fields.

Example:

	LINK fp20, NOP, fp20 (dis), fx10.h, tram0.ywzx, export1

Here `export1` refers to the second enabled vertex export. Its VEC4
components are copied to the TRAM row 0 as follows:
- export1.x => converted to fp20 => copied to the tram0.y
- export1.y => skipped => the content of tram0.w is not altered
- export1.z => converted to fp20 => copied to the tram0.z and interpolation parameter "interpolation disable" is set for the the tram0.z
- export1.w => converted to fx10 => copied to the high halve of the tram0.x
