"""Format known fragment instruction words as structured assembly syntax.

This module is shared by the fragment-probe manifest generators. Encodings
with any unrepresented fields remain hexadecimal so bit probes retain their
exact input.
"""

import re


def _word(value):
    if isinstance(value, bool):
        return None
    if isinstance(value, int):
        return value
    if isinstance(value, str):
        match = re.fullmatch(r"0[xX]([0-9a-fA-F]+)", value.strip())
        if match:
            return int(match.group(1), 16)
    return None


def pseq_instruction(value, *, preserve_raw=False):
    """Format an ordinary render-target fetch, preserving other PSEQ words."""
    word = _word(value)
    if word is None:
        return value

    if not preserve_raw:
        for target in range(16):
            for pair in range(2):
                encoded = 0x00800008 | (target << 16) | (pair << 1)
                if word == encoded:
                    first = pair * 2
                    return f"fetch rt{target}, r{first}, r{first + 1}"

    if isinstance(value, str):
        return value
    return f"0x{word:08X}"


def tex_instruction(value):
    """Format the structured TEX subset; leave unsupported encodings raw."""
    word = _word(value)
    if word is None:
        return value

    # Sampler, coordinate and destination selectors, enable, bias and LOD.
    known_mask = 0x343F
    lod_mode = word & 0x3000
    if word & ~known_mask or not (word & 0x0400) or lod_mode == 0x3000:
        if isinstance(value, str):
            return value
        return f"0x{word:08X}"

    sampler = word & 0xF
    source_select = (word >> 4) & 1
    destination_select = (word >> 5) & 1
    destination = ("r0", "r1") if destination_select == 0 else ("r2", "r3")
    sources = (("r0", "r1", "r2", "r3") if source_select == 0
               else ("r2", "r3", "r0", "r1"))

    if lod_mode == 0:
        opcode = "tex"
        operands = sources[:3]
    elif lod_mode == 0x1000:
        opcode = "txb"
        operands = sources
    else:
        opcode = "txl"
        operands = sources

    return (f"{opcode} {destination[0]}, {destination[1]}, tex{sampler}, "
            + ", ".join(operands))


def dw_instruction(value):
    """Format the one ordinary DW encoding currently represented structurally."""
    word = _word(value)
    if word == 0x00028005:
        return "store rt1, r2, r3"
    if word is None or isinstance(value, str):
        return value
    return f"0x{word:08X}"
