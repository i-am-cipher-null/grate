# Note 69: MFU row-write visibility in the next batch

Session 69. Experiment directory: `tests/grate/asm/s69/`.

## Question

The scheduling contract in `docs/fragment-shader-isa.md` states that a row
register written by the MFU can be consumed by the ALU in a later batch, but
labels the latency as inferred: the earlier observations only showed that
*intervening* MFU and TEX stages did not disturb a later ALU row read unless
they wrote the same register, which does not isolate when the write becomes
visible. This session measures that directly.

Scope is deliberately narrow: `alu_buffer_size = 1` (the only configuration the
current driver dispatches), one ALU packet per batch, one DW word per program,
placed in the reader batch. Same-batch MFU-to-ALU visibility is out of scope
because the compiler contract already forbids a same-batch row read-after-write.

## Setup

| Item | Value |
|:--|:--|
| Board | Toshiba AC100 / Dynabook AZ (`/proc/cpuinfo`: "Toshiba AC100 / Dynabook AZ") |
| SoC | Tegra 20 (`SoC ID: Tegra20` printed by the assembler each run) |
| Kernel | 3.1.10-6-ac100, `armv7l` |
| Host | `kusma-ac100-blob`, session on `DISPLAY=:0` |
| Graphics driver | `nvidia-tegra` 16.3-0ubuntu2 (blob driver image) |
| Execution path | `tools/assembler` submitting assembled programs to `/dev/nvhost-gr3d` (host1x), not GLES |
| GLES identity on this image | EGL 1.4, `EGL_VENDOR=NVIDIA`, `GL_VENDOR=NVIDIA Corporation`, `GL_RENDERER=NVIDIA Tegra`, `GL_VERSION=OpenGL ES 2.0 14.01002`, GLSL 1.00 (recorded by the s68 GLES probe; unused here) |
| Assembler | built from this checkout, `build/assembler-s69`, sha256 in `results/environment.txt` |

The probes do not go through GLES or through an emulator: each draw is issued by
the grate assembler as a raw fragment program to the Tegra host1x 3D engine and
the result is read back from target memory. An Xvfb server runs on `:99` on this
image for unrelated work; these probes used `:0` and `nvhost-gr3d`.

### Build note

The image's Meson is 0.41.2, which cannot parse this tree's build files
(`meson.options`, a `feature` option passed to `dependency(required:)`, backslash
continuations). Meson 0.44.1 still runs on the image's Python 3.4, so
`build_assembler.sh` builds from a scratch copy of the working tree with those
three constructs neutralised and copies the binary plus its libraries into
`build/`, which is generated and not tracked on this branch. The repository's
own build files are untouched; the rebuild is deterministic enough that the
assembler hash in `results/environment.txt` identifies what ran.

For the same reason the shared runner `tests/grate/asm_characterize.py` cannot
run here (it needs Python 3.6; the image has 3.4), so `s69_runner.py` reads the
same manifest schema and writes the same `results.tsv` columns: controls before
and after the sweep, a failed control prevents variants from running, per-run
stdout/stderr logs, and only one `result 0x........` line counts as a result.

### Probe shape

Every probe is a two- or three-batch program:

```
batch 0        MFU:  mul0/mul1 <dst>, <src>, #1        <- the producer
batch 1..k-1   EXEC ;                                  <- empty NOP batches (filler)
batch k        ALU:  <pa> = <read row> * 1 + 0
                     <pb> = #1 * #1 + #1               <- 2.0 marker
               DW:   store rt1, <pa>, <pb>
```

- One ALU packet per batch, `alu_buffer_size = 1`, `pseq_to_dw_exec_nb = 1`.
- The reader batch is the last batch and is its own group, so its single DW is
  the first (and only) store of that group and obeys the one-store-per-group
  rule.
- The store pair is the pair that does not contain the row under test:
  `r0,r1` when reading `r2`/`r3`, `r2,r3` when reading `r0`/`r1`.
- The consumer obtains the value only from the row register. Nothing is carried
  through `alu0..alu3`, and `recv`/`send` is not used.

### Readout and value codes

`result` is the stored pixel word. In the tested store layout the first row of
the pair occupies bytes 0..1 and the second row bytes 2..3, so the copied value
appears in byte 1 and the 2.0 marker in byte 3. Codes measured in this same
session: `0.0 -> 0x00` (every baseline and every wrong-destination control),
`1.0 -> 0xF7` (`alu-writer-*` and every `#1 * #1` sentinel), `2.0 -> 0xFF` (the
marker in byte 3 of every result). Values at or above the 2.0 code also read
`0xFF`, so the barycentric sentinel is only known to be at least that large.
This is why the "nothing was written" and "1.0 was written" cases are
distinguishable, and a written `0.0` is not.

### Probe design constraint: no uniforms or embedded constants

Before the matrix was pinned, a calibration run wrote `.constants` values into
rows and stored them. Every value (`0.0` through `8.0`) produced the same
readout (`0x7F003F00`), i.e. the constant/uniform path did not deliver the
requested values in this board state; the immediate-operand control
(`fs_alu_immediate_control.txt`, which uses only `#1`) was still correct. All
s69 probes therefore use only instruction immediates (`#1`, `#0`), the
multiplier's constant source `#1` and its `bar0`/`bar1` barycentric sources.
That keeps the producer's value independent of the uniform path, and the
constant word control runs before and after the sweep in the same session.

## Controls

| Control | Purpose | Expected | Observed | Runs |
|:--|:--|:--|:--|--:|
| `immediate-operand` (`fs_alu_immediate_control.txt`) | ALU and store path work at all | `0x000000FF` | `0x000000FF` | 2 |
| `varying-pipeline` (`fs_vs_tests.txt`) | established fetch/ALU/store path | `0xFF01FF00` | `0xFF01FF00` | 2 |
| `alu-writer-rd2-sep1` | ALU writes r2 in batch 0, ALU reads r2 in batch 1: the cross-batch read and readout work without the MFU | `0xFF00F700` | `0xFF00F700` | 5 |
| `alu-writer-rd3-sep1` | same for r3 | `0xFF00F700` | `0xFF00F700` | 3 |
| `baseline-noproducer-rd2` | unwritten r2 reads 0.0 (no stale value to confuse with a sentinel) | `0xFF000000` | `0xFF000000` | 5 |
| `baseline-noproducer-rd0` | same for r0 | `0xFF000000` | `0xFF000000` | 3 |
| `baseline-filler-only-rd2` | one NOP batch, then read r2: the batch structure alone cannot produce the sentinel | `0xFF000000` | `0xFF000000` | 3 |
| `wrongdest-wr3-rd2`, `wrongdest-wr0-rd1`, `wrongdest-wr1-rd0` | producer's destination is honoured: the row that was not written keeps 0.0 | `0xFF000000` | `0xFF000000` | 3 each |
| `mfu-wr2-rd2-sep1-bar0`, `-bar1`, `mfu-wr0-rd0-sep1-bar0` | a different producer value changes the observed byte (output tracks the current producer, not stale state) | `0xFF00FF00` | `0xFF00FF00` | 3 each |

The last control group is the "different sentinel" check: with `#1 * #1` the
value byte reads `0xF7`, with a barycentric source it reads the top code
`0xFF`, and with no producer at all it reads `0x00`.

## Test matrix and measured values

Value byte in brackets. "Producer" is the MFU word that performs the write.

| Case | Write | Read | Producer | Separation | Runs | Observed |
|:--|:--|:--|:--|--:|--:|:--|
| `mfu-wr0-rd0-sep1` | r0 = 1.0 | r0 | mul0, MFU word 1 of batch 0 | 1 | 3 | `0xFF00F700` [0xF7] |
| `mfu-wr0-rd0-sep2` | r0 = 1.0 | r0 | same | 2 | 3 | `0xFF00F700` [0xF7] |
| `mfu-wr1-rd1-sep1` | r1 = 1.0 | r1 | same | 1 | 3 | `0xFF00F700` [0xF7] |
| `mfu-wr1-rd1-sep2` | r1 = 1.0 | r1 | same | 2 | 3 | `0xFF00F700` [0xF7] |
| `mfu-wr2-rd2-sep1` | r2 = 1.0 | r2 | same | 1 | 5 | `0xFF00F700` [0xF7] |
| `mfu-wr2-rd2-sep2` | r2 = 1.0 | r2 | same | 2 | 3 | `0xFF00F700` [0xF7] |
| `mfu-wr2-rd2-sep3` | r2 = 1.0 | r2 | same | 3 | 3 | `0xFF00F700` [0xF7] |
| `mfu-wr2-rd2-sep4` | r2 = 1.0 | r2 | same | 4 | 3 | `0xFF00F700` [0xF7] |
| `mfu-wr3-rd3-sep1` | r3 = 1.0 | r3 | same | 1 | 3 | `0xFF00F700` [0xF7] |
| `mfu-wr3-rd3-sep2` | r3 = 1.0 | r3 | same | 2 | 3 | `0xFF00F700` [0xF7] |
| `mfu-wr2-rd2-sep1-mul1` | r2 = 1.0 | r2 | mul1, word 1 | 1 | 3 | `0xFF00F700` [0xF7] |
| `mfu-wr2-rd2-sep1-word2` | r2 = 1.0 | r2 | mul0, word 2 (after 1 NOP word) | 1 | 3 | `0xFF00F700` [0xF7] |
| `mfu-wr2-rd2-sep1-word3` | r2 = 1.0 | r2 | mul0, word 3 (after 2 NOP words) | 1 | 3 | `0xFF00F700` [0xF7] |

All 82 runs in the session passed, and a complete second run of the session
reproduced the same status and result word for every one of the 82 runs.

## Interpretation

1. **Is the MFU-produced row value visible to the ALU in batch N+1?** Yes. All
   four row destinations (`r0`..`r3`) read back the producer's value in the
   immediately following batch, with the reader in its own group and its DW in
   the reader batch. Nothing about the result depends on the producer being the
   last MFU word: the write is already visible one batch later.
2. **Earliest separation.** N+1. No later separation was needed; N+2, N+3 and
   N+4 were measured anyway and are identical, so there is no visible
   "arrival later than the next batch" effect to schedule around.
3. **Dependence on destination or producer position.** None observed. `r0`,
   `r1`, `r2` and `r3` behave identically, as do the `mul0` and `mul1`
   multiplier slots and MFU word 1, 2 and 3 of the producer batch (1, 2 and 3
   MFU words in the batch). The destination mapping itself is confirmed by the
   wrong-destination controls, which stay at the 0.0 baseline.
4. **Minimum safe scheduling constraint supported here.** A value written to a
   row register by an MFU multiplier in batch N can be read by the ALU in any
   batch after N, starting with N+1, with no filler batch, barrier or extra
   separation: "consumer batch > producer batch" is sufficient for this path.
   The same-batch restriction in the compiler contract is not weakened by this
   result; the measurements say nothing about a read in the producer's own
   batch.
5. **What remains unresolved.**
   - Same-batch MFU-to-ALU visibility, which is deliberately out of scope here
     and remains unmeasured.
   - Row writes issued by the MFU *fetch* (`ipl`) rather than by a multiplier.
     This session's producer is always `mul0`/`mul1`; fetch row writes are a
     different path and were not tested.
   - Interaction with a batch that both produces and stores, and with more than
     one store per program; each probe has a single DW in the reader batch, as
     the group rules require.
   - Multi-batch groups (`alu_buffer_size > 1`), which the current driver cannot
     dispatch.
   - The exact store transfer function beyond the three codes used here; values
     at or above the 2.0 code all read `0xFF`, so the barycentric sentinel's
     magnitude is not established by these runs.
   - Whether the producer's write is visible to a consumer in the next batch
     when the producer batch also writes the same row through the ALU. Only the
     MFU writer was tested.

## Measured versus inferred

Measured on the AC100: every result word in this note, the fact that the write
is visible at N+1 for `r0`..`r3`, the independence from the multiplier slot and
from the MFU word index, the 0.0 baseline for unwritten rows and
non-destinations, and the readout codes `0.0 -> 0x00`, `1.0 -> 0xF7`,
`2.0 -> 0xFF`. Also observed: the `.constants`/uniform path delivered no
requested values in this board state while the `#1` immediate control stayed
correct.

Inferred, not established here: that the same rule holds for MFU fetch writes,
for groups with more than one batch, and for a consumer inside the producer's
batch. Those are stated as open questions above rather than as results.

## Reproduce

```
sh tests/grate/asm/s69/build_assembler.sh
sh tests/grate/asm/s69/run_s69.sh
```

The second command regenerates `shaders/` and `s69.manifest.json` from
`make_s69.py`, runs all 82 draws through `s69_runner.py`, and writes
`results/analysis.txt`. Nonzero exit means at least one run did not produce its
expected word.

## Files

- `make_s69.py` - probe table and manifest generator (24 probes).
- `s69_runner.py` - Python 3.4 compatible manifest runner.
- `analyse_s69.py` - result table and pass/fail summary.
- `build_assembler.sh` - assembler build workaround for this image.
- `run_s69.sh` - build/run entry point.
- `s69.manifest.json`, `shaders/*.in` - the generated probes.
- `results/` - `results.tsv`, `metadata.json`, `environment.txt`, `run.log`,
  `analysis.txt` and per-run `logs/`.

## Documentation implication (not applied here)

The contract's row "MFU multiplier or fetch -> ALU row read ... latency inside
one batch `[inferred]`" can be narrowed: the multiplier-to-ALU batch-boundary
case is now measured to be visible at N+1 for all four rows, while the
same-batch latency and the fetch producer remain unmeasured. No documentation
was changed in this session.
