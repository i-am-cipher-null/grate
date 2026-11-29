# Fragment ISA compiler coverage review

This is an implementation-oriented review of the current fragment ISA
documentation. It is a scope and dependency map, not a request to re-prove
every statement in the existing reference.

## Confidence model

The project inherits more than a decade of reverse engineering and working
implementations, including Mesa and the accelerated X.Org driver. The existing
upstream/project documentation and those implementations are the baseline for
established behavior. This review does not downgrade an inherited statement
merely because this repository does not contain a fresh probe for it.

Use the following precedence when reading or updating the documentation:

1. **Existing upstream documentation and working implementations** are the
   established baseline. Preserve their descriptions and caveats unless there
   is a concrete reason to revise them.
2. **Direct hardware experiments in this repository** have the highest
   confidence for the specific behavior they measure. When they contradict an
   older statement, update that statement and retain the scope of the
   measurement.
3. **Compiler-output and instruction-stream analysis** can establish encodings,
   emitted sequences and metadata. It does not by itself prove execution
   semantics or a physical implementation.
4. **Inferences and hypotheses** are useful for guiding a compiler, but should
   be labelled when their distinction from measured behavior affects code
   generation.
5. **Unknown fields and obscure combinations** do not need to be exhaustively
   investigated before implementing a useful compiler subset.

The [fragment shader ISA](fragment-shader-isa.md) is the primary reference.
Related layers are described in [vertex shader ISA](vertex-shader-isa.md),
[shader linking](shader-linking.md) and [assembler syntax](assembler-syntax.md).

## Compiler-facing coverage

The table assesses whether the existing documentation is a reasonable basis
for a first compiler implementation. It does not assign a proof obligation to
every inherited field.

| Area | Documentation position | Compiler implication | Remaining work that matters |
|:--|:--|:--|:--|
| Register file and data formats | Substantially documented in the existing ISA/reference material. FP20, FX10, uniform, row, condition and special registers are described. | Enough to design an initial register allocator and value representation, subject to the documented row and precision restrictions. | Resolve format conversions or arithmetic corner cases only when the chosen lowering depends on them. |
| ALU encoding and common operations | Instruction layout, MAD/MUL/MIN/MAX/CSEL, scaling, saturation, conditions, packet-local accumulation and the `alu0..alu3` slot-result forwarding model are described. The forwarding rule is group-scoped and qualified by the tested packet layouts. | Sufficient starting point for common scalar/vector arithmetic, provided the scheduler models packet groups, latch formats and group boundaries. | Unusual `send` routes, mixed-format same-destination writes, and untested group layouts remain qualified; investigate them only if generated code needs them. |
| MFU arithmetic and multipliers | SFU opcodes and PRE pairs, numeric range/edge behavior, multiplier sources and destinations, perspective weights, interpolation fetches and special bit-3 row effects are described. | Common reciprocal, reciprocal-square-root, multiply, trigonometric, exponent and interpolation sequences have a documented lowering model. PRE operand liveness is a scheduling constraint. | Selector 5–7 fetch-path contribution and some intervening-operation interactions remain specialized gaps. They need not block a backend that does not depend on those cases. |
| Cube-coordinate preparation | The special major-axis operation, face order and cube S/T mapping are described in the fragment ISA reference. | Cube direction preparation can be treated as a known compiler-relevant operation, including face order, projection rows and tie rule. | Direct TEX consumption of row 2 and the physical location of the T sign conversion remain unresolved. Neither should be presented as a proven mux-level mechanism. |
| TEX instruction | Sampler index, coordinate/destination register groups and LOD controls are described; 2D addressing/format behavior has measured coverage. Cube sampling is now documented as an end-to-end path. | Sufficient for a common sampling backend when paired with correct driver texture state. | Unknown upper word bits, exact derivative/LOD policy and unusual texture layouts matter only if the compiler/runtime intends to use them. |
| DW output | Ordinary render-target stores, source pair selection and tested render-target classes are described. | A basic fragment output path is available. | Stencil, spill and uncommon render-target paths can remain outside a first compiler subset unless required by the runtime. |
| PSEQ and program container | Target-fetch semantics and addressing limits are described in the ISA reference. Recirculation conditions and some chunking details remain unknown. | A simple compiler may initially target one chunk and use the established driver upload path. | Multi-chunk generation, state preservation and per-chunk uniform upload matter when supporting larger shaders; this is partly a driver/container task, not an instruction-decoding gap. |
| Scheduling and execution | Issue limits are described under Instructions scheduling. ALU packet forwarding, row-register visibility, stage ordering and DW group behavior are described in their respective ISA sections. High schedule bits remain unexplained or are emitted as zero on AR20. | A future scheduler can represent dependencies by packet, batch and group scope, using row/global registers for values that must persist beyond forwarding paths. | The ALU/DW group relationship for multi-packet batches, row visibility at `alu_buffer_size` greater than one, and PSEQ visibility within a batch remain open. |
| Vertex/fragment linking and TRAM | Covered separately in shader-linking documentation. Export swizzles and component ordering are described; the proprietary varying descriptor and physical TRAM allocation remain unknown. | A compiler pipeline must generate compatible vertex exports, link entries and fragment fetches. | Do not confuse the unresolved proprietary per-chunk varying descriptor or physical blob TRAM layout with fragment instruction semantics. Reuse the established LINK model where possible. |
| Assembler/disassembler | The assembler and disassembler do not yet cover every raw encoding field. | Useful for experiments and prototypes, but not yet a fully lossless compiler backend interface. | Full ALU packet emission and explicit schedule representation are tooling limitations if the assembler is used as the backend. A separate encoder can avoid making them ISA blockers. |
| Uniforms and texture state | Uniform slot mapping, constant upload and texture descriptors are driver/container responsibilities described across the shader and driver documentation. | Code generation alone is insufficient; the runtime must upload the correct constants and bind matching resources. | Integrate with the existing driver model. Do not misclassify external resource state as TEX instruction fields. |

## Scheduler-facing contract

The [fragment shader ISA](fragment-shader-isa.md#instructions-scheduling)
describes per-batch issue limits and the scheduling and data-visibility
behavior of the ALU, MFU, TEX and DW stages:

- **Units.** A batch is one entry in each per-batch stream; it carries one PSEQ
  word, at most three MFU words, one TEX word, up to three ALU packets and one
  DW word. A group is `alu_buffer_size` consecutive batches and is driver state,
  not shader state.
- **Dependency scopes.** Within an ALU packet, cross-slot forwarding uses
  `aluN` (N is the producing slot). Across ALU packets in a group, the
  forwarding path follows `(k - 1) mod M`. Packet-local `recv`/`send`
  accumulation is separate; condition-register writes become visible to a
  later packet. Values that must survive the relevant forwarding window must
  be written to row or global registers.
- **MFU multiplier row visibility.** A row written by `mul0` or `mul1` is
  readable by the ALU in the immediately following batch (N+1), at
  `alu_buffer_size = 1`. This applies to all four destination rows and to the
  tested multiplier slots and word positions. Same-batch visibility and
  visibility of MFU fetch (`ipl`) row writes remain unknown.
- **Latches are not storage.** The `alu0..alu3` registers are forwarding paths,
  not general-purpose storage. Values that must survive the forwarding window
  must be written to a row or global register. Latch writes must match the
  consumer's read format (`.lh` for FP20, `.l*` for FX10); high-half-only latch
  writes are not characterized.
- **Store rules.** A visible store is established when a group contains exactly
  one DW in its first batch. The store completes at the group boundary and sees
  row-register writes made by later batches in that group. The `0x520` start-word
  count is `number_of_batches * alu_buffer_size`; a count that is not a multiple
  of the group size hangs the draw. The current driver writes the batch count.
- **Starting point.** Use `alu_buffer_size = 1`, one ALU packet per batch,
  one DW per batch, and straight-line code. This matches the current driver's
  dispatch path and avoids relying on unresolved multi-packet and multi-batch
  interactions.

## What is sufficiently settled for a first backend

A first backend can reasonably target a deliberately bounded subset using the
existing descriptions:

- FP20 arithmetic through the established ALU operations and operand forms.
- FX10 only where the chosen lowering and register allocation explicitly
  account for its paired-half representation.
- Common uniforms and varying interpolation through the documented linker and
  MFU paths.
- Common reciprocal and reciprocal-square-root operations.
- 2D and cube sampling using the documented TEX fields and separately managed
  texture state.
- Ordinary colour output through the established DW path, one store per group.
- `alu_buffer_size = 1` with one ALU packet per batch, matching the current
  driver's dispatch path and avoiding unresolved multi-packet and multi-batch
  interactions.
- One program chunk initially, if the driver integration does not yet support
  chunk splitting.

This is a proposed initial implementation boundary, not a claim that other
instructions are unknown or unsupported by the hardware.

## Genuine implementation dependencies

The following work affects whether a compiler can emit correct programs:

1. **Define the supported shader subset.** List the IR operations, precisions,
   texture operations, interpolation modes and output forms the first backend
   will accept. Unsupported operations should be lowered or rejected
   deliberately.
2. **Implement instruction and packet emission.** Preserve all encoded fields,
   construct complete ALU packets, and generate the MFU/ALU/TEX schedules in
   the documented units. Respect the per-batch issue limits, the one-store-per-
   group rule and its first-batch placement, and the `0x520` slot count from
   the scheduling contract.
3. **Implement register allocation and lowering.** The current-row restrictions
   for MFU multipliers, TEX and DW make copies and scheduling part of code
   generation, not cosmetic assembly choices. The allocator/scheduler must
   also model the group-scoped `aluN` forwarding latches, the separate
   packet-local `recv`/`send` accumulator, PRE operand liveness, and which
   values must be committed to ordinary row/global registers before a group
   boundary. The reference contract states which of these paths satisfies which
   dependency, so the allocator needs a scope for each value (packet, batch,
   group) rather than an instruction-level liveness set alone.
   Keep the MFU producer paths distinct: next-batch visibility is established
   for multiplier row writes only. Same-batch multiplier visibility and ALU
   consumption of `ipl` fetch writes remain unknown.
4. **Integrate linking and driver state.** Generate compatible vertex exports
   and LINK/TRAM assignments; upload uniforms and bind textures according to
   the established runtime interface.
5. **Validate representative generated programs.** Use existing hardware and
   driver implementations as the reference. Add a new experiment only when an
   actual compiler output depends on a semantic distinction not already covered
   by the inherited documentation or an existing experiment.

The assembler's raw ALU packet and schedule limitations should be fixed
if the assembler is intended to serve as the compiler's emission layer. They
are not, by themselves, evidence that the hardware ISA is unknown.

## Questions that are not current blockers

These are deliberately left open rather than turned into an open-ended
research programme:

- What delivers an earlier packet's row write inside the same batch - a bypass
  with a dropped writeback, or a plain stale read. The contract forbids the
  arrangement either way; only the explanation is missing.
- Whether an MFU multiplier row write is visible to an ALU consumer in the
  producer's own batch. Visibility in the immediately following batch is
  established; same-batch visibility is unknown.
- Whether an MFU fetch (`ipl`) row write is visible to an ALU consumer in
  N+1. This is a separate producer path and remains unknown.
- Whether rows are visible across batches at `alu_buffer_size` greater than
  one. The initial configuration does not depend on this unresolved behavior.
- The order of a PSEQ fetch relative to the same batch's MFU and ALU stages.
  A backend that does not fetch render targets never needs it.
- Re-execution of a shared schedule range (program recirculation), and the
  group's packet count M for groups that combine several packets per batch with
  several batches.
- Whether TEX consumes the row-2 face descriptor directly or receives an
  equivalent internal sideband result.
- The exact hardware location of the cube T-coordinate sign conversion.
- The physical TRAM component slots chosen by the proprietary blob linker.
- The exact bit grammar of the proprietary per-chunk varying descriptor.
- Undocumented TEX/DW/PSEQ fields and MFU selector combinations.
- Specialized interpolation behavior not used by the selected compiler subset.

These gaps need attention when a supported shader feature depends on the
corresponding behavior.

## Review outcome

The main fragment instruction families are documented well enough to begin a
bounded compiler backend. The next substantial engineering step is to define
the supported subset and implement lowering, register allocation, packet
emission and scheduling against the existing specification. Further hardware
experiments should be driven by a concrete compiler ambiguity, not by a desire
to make every entry in the ISA reference equally experimentally proven.
