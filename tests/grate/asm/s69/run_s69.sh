#!/bin/sh
# run_s69.sh - run the s69 MFU row-write visibility probes on the AC100.
#
# Run from the repository root inside the X session that owns the Tegra
# display, with an assembler built from this checkout:
#
#   sh tests/grate/asm/s69/build_assembler.sh   # once, or when sources change
#   sh tests/grate/asm/s69/run_s69.sh
#
# The probes talk to /dev/nvhost-gr3d through the assembler, the same path as
# the other asm_characterize sessions; they do not use GLES. Every draw is
# checked against the expected word recorded in the manifest. The shared
# runner needs Python 3.6+, which this image does not have, so s69_runner.py
# reads the same manifest schema and writes the same results.tsv columns.
#
# Writes results/ next to this script: results.tsv, metadata.json, logs/,
# run.log, analysis.txt and environment.txt.
set -eu

here=$(cd "$(dirname "$0")" && pwd)
root=$(cd "$here/../../../.." && pwd)
assembler=${GRATE_ASSEMBLER:-$root/build/assembler-s69}
libdir=${S69_LIBDIR:-$root/build/asm-s69-libs}
: "${DISPLAY:=:0}"
export DISPLAY
LD_LIBRARY_PATH="$libdir${LD_LIBRARY_PATH:+:$LD_LIBRARY_PATH}"
export LD_LIBRARY_PATH

if [ ! -x "$assembler" ]; then
    echo "missing assembler: $assembler" >&2
    echo "build it with: sh $here/build_assembler.sh" >&2
    exit 1
fi

python3 "$here/make_s69.py"

results="$here/results"
rm -rf "$results"
mkdir -p "$results"

status=0
log="$here/run.log"
python3 "$here/s69_runner.py" "$here/s69.manifest.json" \
    --assembler "$assembler" --output "$results" > "$log" 2>&1 \
    || status=$?
mv "$log" "$results/run.log"

{
    echo "date    = $(date -u +%Y-%m-%dT%H:%M:%SZ)"
    echo "host    = $(uname -n)"
    echo "kernel  = $(uname -r)"
    echo "user    = $(id -un)"
    echo "display = $DISPLAY"
    grep -m1 -i hardware /proc/cpuinfo || true
    dpkg -l nvidia-tegra 2>/dev/null | tail -1 || true
    echo "assembler = $assembler"
    sha256sum "$assembler"
    echo "--- device nodes used ---"
    ls -l /dev/nvhost-gr3d /dev/nvmap 2>/dev/null || true
    echo "--- GLES identity on this device (recorded by the s68 GLES probe;"
    echo "    these probes use nvhost-gr3d directly and do not go through GLES) ---"
    echo "EGL_VERSION  = 1.4"
    echo "EGL_VENDOR   = NVIDIA"
    echo "GL_VENDOR    = NVIDIA Corporation"
    echo "GL_RENDERER  = NVIDIA Tegra"
    echo "GL_VERSION   = OpenGL ES 2.0 14.01002"
    echo "GLSL_VERSION = OpenGL ES GLSL 1.00"
} > "$results/environment.txt" 2>&1

python3 "$here/analyse_s69.py" "$results/results.tsv" > "$results/analysis.txt" \
    || status=$?
cat "$results/analysis.txt"
exit $status
