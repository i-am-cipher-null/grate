#!/usr/bin/env python3
"""Generate the s69 MFU row-write visibility probes and manifest.

Session 69 asks one question: after the MFU writes a row register in batch N,
can the ALU read the new value in a later batch, and at which separation is it
first visible?

Every probe shares one shape:

    batch N     MFU multiplier writes a known value to row rD
    batch N+d   ALU copies rD into a store row, marks a second row with 2.0,
                and the DW stage stores both rows

The readback word is the stored pixel. In the tested store layout r0 occupies
bytes 0..1 and r1 occupies bytes 2..3, so the marker appears in byte 3 and the
copied value in byte 1. Measured codes for values written by a plain ALU
constant are 0.0 -> 0x00, 1.0 -> 0xF7 and 2.0 -> 0xFF.

The probes avoid uniforms, embedded constants and every other immediates-backed
operand: in this board state `.constants` values did not reach the shader (every
value produced the same readout), so the only nonzero constants used here are
the instruction immediate `#1`, the `#0` addend and the multiplier's
barycentric sources. That keeps the producer's value independent of that
failure mode.
"""

import json
import os

HERE = os.path.dirname(os.path.abspath(__file__))
SHADERS = os.path.join(HERE, "shaders")

VS = "tests/grate/asm/vs_mov.txt"
LNK = "tests/grate/asm/linker_vs_tests.txt"

# Values are the measured result words for the probes as generated. They are
# pinned so the runner rejects a drifted probe instead of silently recording a
# different measurement.
VISIBLE = "0xFF00F700"       # value 1.0 in byte 1, marker 2.0 in byte 3
VISIBLE_HIGH = "0xFF00FF00"  # barycentric sentinel: top code in byte 1
BASELINE = "0xFF000000"      # unwritten row reads 0.0

PRODUCER = """EXEC
{mfu_words}
;
"""

CONSUMER = """EXEC
	ALU:
		ALU0:	MAD  {pa}.lh,  {read},  #1,  #0
		ALU1:	MAD  {pb}.lh,  #1,    #1,  #1
	DW:	store rt1, {pa}, {pb}
;
"""


def producer(write, source="#1", word=1, slot="mul0"):
    """One batch whose last MFU word writes `write` from `source` * #1."""
    lines = []
    for _ in range(word - 1):
        lines.append("\tMFU:\tNOP")
    lines.append("\tMFU:\t%s: %s, %s, #1" % (slot, write, source))
    return PRODUCER.format(mfu_words="\n".join(lines))


def alu_writer(write):
    """ALU-only producer used as a control for the cross-batch read path."""
    return ("EXEC\n\tALU:\n\t\tALU0:\tMAD  %s.lh,  #1,  #1,  #0\n;\n" % write)


def consumer(read):
    """Store pair that does not contain the row under test."""
    if read in ("r2", "r3"):
        pa, pb = "r0", "r1"
    else:
        pa, pb = "r2", "r3"
    return CONSUMER.format(pa=pa, pb=pb, read=read)


def probe(name, description, batches):
    return """/*
 * s69 probe: {name}
 *
 * {description}
 *
 * One ALU packet per batch, alu_buffer_size = 1, so the reader batch is its own
 * group and holds the session's single store.
 */
alu_buffer_size = 1
pseq_to_dw_exec_nb = 1

.asm
{batches}""".format(name=name, description=description, batches=batches)


def gap(batches):
    """Empty filler batches: every stage is a NOP, one batch each."""
    return "EXEC\n;\n" * batches


# name, description, batch text, expected
CASES = []

for row in ("r0", "r1", "r2", "r3"):
    for separation in (1, 2):
        CASES.append((
            "mfu-wr%s-rd%s-sep%d" % (row[1:], row[1:], separation),
            "MFU writes %s in batch 0; the ALU reads %s in batch %d.\n"
            " * Expect the sentinel 1.0 (0x%02X), not the 0.0 baseline."
            % (row, row, separation, 0xF7),
            producer(row) + gap(separation - 1) + consumer(row),
            VISIBLE,
        ))

for separation in (3, 4):
    CASES.append((
        "mfu-wr2-rd2-sep%d" % separation,
        "MFU writes r2 in batch 0; the ALU reads r2 in batch %d." % separation,
        producer("r2") + gap(separation - 1) + consumer("r2"),
        VISIBLE,
    ))

for row, source in (("r2", "bar0"), ("r0", "bar0"), ("r2", "bar1")):
    CASES.append((
        "mfu-wr%s-rd%s-sep1-%s" % (row[1:], row[1:], source),
        "Different producer value: MFU writes %s = %s * 1.0 in batch 0; the\n"
        " * ALU reads %s in batch 1. The barycentric source clips the store code\n"
        " * to the top value, so the readout must differ from the 1.0 sentinel." % (row, source, row),
        producer(row, source) + consumer(row),
        VISIBLE_HIGH,
    ))

CASES.append((
    "mfu-wr2-rd2-sep1-mul1",
    "Same as mfu-wr2-rd2-sep1 but the write is issued by the mul1 slot.",
    producer("r2", slot="mul1") + consumer("r2"),
    VISIBLE,
))

for word in (2, 3):
    CASES.append((
        "mfu-wr2-rd2-sep1-word%d" % word,
        "Same as mfu-wr2-rd2-sep1 but the write is the %d%s MFU word of the\n"
        " * producer batch, after %d NOP MFU word(s)."
        % (word, {2: "nd", 3: "rd"}[word], word - 1),
        producer("r2", word=word) + consumer("r2"),
        VISIBLE,
    ))

for write, read in (("r3", "r2"), ("r0", "r1"), ("r1", "r0")):
    CASES.append((
        "wrongdest-wr%s-rd%s" % (write[1:], read[1:]),
        "Control: the MFU writes %s in batch 0 but the ALU reads %s in batch 1.\n"
        " * A correct destination mapping leaves %s at 0.0." % (write, read, read),
        producer(write) + consumer(read),
        BASELINE,
    ))

CASES.append((
    "baseline-noproducer-rd2",
    "Control: no producer batch at all; the ALU reads unwritten r2 in batch 0.",
    consumer("r2"),
    BASELINE,
))

CASES.append((
    "baseline-noproducer-rd0",
    "Control: no producer batch at all; the ALU reads unwritten r0 in batch 0.",
    consumer("r0"),
    BASELINE,
))

CASES.append((
    "baseline-filler-only-rd2",
    "Control: one NOP batch, then the ALU reads unwritten r2, so the batch\n"
    " * structure alone cannot produce the sentinel.",
    gap(1) + consumer("r2"),
    BASELINE,
))

CASES.append((
    "alu-writer-rd2-sep1",
    "Control: the ALU writes r2 in batch 0 and the ALU reads r2 in batch 1,\n"
    " * which exercises the cross-batch row read and the readout without the MFU.",
    alu_writer("r2") + consumer("r2"),
    VISIBLE,
))

CASES.append((
    "alu-writer-rd3-sep1",
    "Control: the ALU writes r3 in batch 0 and the ALU reads r3 in batch 1.",
    alu_writer("r3") + consumer("r3"),
    VISIBLE,
))

CONTROLS = [
    {
        "name": "immediate-operand",
        "fs": "tests/grate/asm/fs_alu_immediate_control.txt",
        "expected": "0x000000FF",
    },
    {
        "name": "varying-pipeline",
        "fs": "tests/grate/asm/fs_vs_tests.txt",
        "expected": "0xFF01FF00",
    },
    {
        "name": "alu-writer-rd2-sep1",
        "fs": "tests/grate/asm/s69/shaders/alu-writer-rd2-sep1.in",
        "expected": VISIBLE,
    },
    {
        "name": "baseline-noproducer-rd2",
        "fs": "tests/grate/asm/s69/shaders/baseline-noproducer-rd2.in",
        "expected": BASELINE,
    },
]


def main():
    if not os.path.isdir(SHADERS):
        os.makedirs(SHADERS)
    for stale in os.listdir(SHADERS):
        if stale.endswith(".in"):
            os.remove(os.path.join(SHADERS, stale))
    variants = []
    for name, description, batches, expected in CASES:
        path = os.path.join(SHADERS, name + ".in")
        with open(path, "w") as stream:
            stream.write(probe(name, description, batches))
        variant = {
            "name": name,
            "fs": "tests/grate/asm/s69/shaders/%s.in" % name,
            "expected": expected,
        }
        if name == "mfu-wr2-rd2-sep1":
            variant["repeat"] = 5
        variants.append(variant)

    manifest = {
        "name": "s69-mfu-row-visibility",
        "repeat": 3,
        "timeout": 20,
        "program": {
            "vs": VS,
            "fs": "tests/grate/asm/s69/shaders/baseline-noproducer-rd2.in",
            "lnk": LNK,
        },
        "controls": CONTROLS,
        "variants": variants,
    }
    with open(os.path.join(HERE, "s69.manifest.json"), "w") as stream:
        json.dump(manifest, stream, indent=2)
        stream.write("\n")
    print("wrote %d probes to %s" % (len(variants), SHADERS))
    print("wrote %s" % os.path.join(HERE, "s69.manifest.json"))


if __name__ == "__main__":
    main()
