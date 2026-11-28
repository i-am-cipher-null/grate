#!/bin/sh
# Collect the WP B/C evidence from the committed compiler dumps.
#
#   results/seq_u_xyz_+++.txt     batch listing around the cube word, uniform
#   results/seq_v_xyz_+++.txt     batch listing around the cube word, varying
#   results/tex_words.tsv         cube vs 2D TEX words from the s64 dumps
#
# Reads only tests/grate/asm/s64/words and s65/words; writes only results/.
set -eu

HERE=$(cd "$(dirname "$0")" && pwd)
ASM=$(cd "$HERE/.." && pwd)
OUT=$HERE/results
mkdir -p "$OUT"

for f in u_xyz_+++ v_xyz_+++; do
    sed -n '/^PSEQ:001/,$p' "$ASM/s65/words/$f.cgc.txt" \
        > "$OUT/seq_$f.txt"
done

{
    printf 'shader\ttex0\ttex1\tnote\n'
    for f in cube_uniform cube_varying cube_two_samplers twod_varying \
             mixed_cube_2d cube_scale; do
        [ -f "$ASM/s64/words/$f.cgc.txt" ] || continue
        t0=$(sed -n 's/^GR3D: TEX\[000\]: //p' "$ASM/s64/words/$f.cgc.txt")
        t1=$(sed -n 's/^GR3D: TEX\[001\]: //p' "$ASM/s64/words/$f.cgc.txt")
        printf '%s\t%s\t%s\t%s\n' "$f" "${t0:--}" "${t1:--}" \
            "$(case $f in mixed_cube_2d) echo '2D and cube in one program';; twod_varying) echo '2D only';; *) echo 'cube';; esac)"
    done
} > "$OUT/tex_words.tsv"

cat "$OUT/tex_words.tsv"
