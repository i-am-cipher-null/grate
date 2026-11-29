#!/bin/sh
# run_s68.sh - generate the s68 shader pairs, build the probe and run it on the
# Tegra 2 blob device.
#
# Run inside the X session that provides the TEGRA-EGL extension (DISPLAY=:0 on
# the AC100).  Links against /usr/lib/nvidia-tegra only and refuses to continue
# if the probe resolves to Mesa.
#
#   DISPLAY=:0 sh run_s68.sh
#
# Writes results/ next to this script: environment.txt, ldd.txt, hashes.txt,
# direct.log, matrix.log, direct.csv, matrix.csv, programs_*.csv,
# comparison.csv, analysis.txt, logs/ (per-stage compile and link logs).
set -eu

here=$(cd "$(dirname "$0")" && pwd)
out="$here/results"
NVLIB=/usr/lib/nvidia-tegra
: "${DISPLAY:=:0}"
export DISPLAY

mkdir -p "$out" "$out/logs"
LD_LIBRARY_PATH="$NVLIB${LD_LIBRARY_PATH:+:$LD_LIBRARY_PATH}"
export LD_LIBRARY_PATH

{
    echo "date    = $(date -u +%Y-%m-%dT%H:%M:%SZ)"
    echo "host    = $(uname -n)"
    echo "kernel  = $(uname -r)"
    echo "user    = $(id -un)"
    echo "display = $DISPLAY"
    grep -m1 -i hardware /proc/cpuinfo || true
    dpkg -l nvidia-tegra 2>/dev/null | tail -2 || true
    echo "--- device nodes ---"
    ls -l /dev/nvhost-* /dev/nvmap 2>/dev/null || true
    echo "--- user ACLs ---"
    for f in /dev/nvmap /dev/nvhost-ctrl /dev/nvhost-gr3d /dev/nvhost-gr2d; do
        printf '%s: ' "$f"
        getfacl -p "$f" 2>/dev/null | grep -E '^user:' | tr '\n' ' ' || true
        echo
    done
} > "$out/environment.txt" 2>&1

python3 "$here/make_s68.py" | tee "$out/shader_gen.log"

gcc -O1 -Wall -Wextra -o "$here/probe_perm" "$here/probe_perm.c" \
    -L"$NVLIB" -lEGL -lGLESv2 -Wl,-rpath,"$NVLIB" 2>&1 | tee "$out/build.log"

ldd "$here/probe_perm" > "$out/ldd.txt" 2>&1
if grep -qi mesa "$out/ldd.txt"; then
    echo "FATAL: probe resolves to Mesa:" >&2
    cat "$out/ldd.txt" >&2
    exit 1
fi
grep -E 'libEGL|libGLESv2' "$out/ldd.txt"

( cd "$here" && sha256sum probe_perm.c make_s68.py run_s68.sh analyse_s68.py \
      probe_perm shaders/*.vert shaders/*.frag shaders/manifest.tsv \
      directions.tsv ) > "$out/hashes.txt"

for mode in direct matrix; do
    if ! "$here/probe_perm" "$mode" "$here/shaders" "$here/directions.tsv" \
            "$out/$mode.csv" "$out/logs" > "$out/$mode.log" 2>&1; then
        echo "FATAL: mode $mode failed" >&2
        tail -30 "$out/$mode.log" >&2
        exit 1
    fi
    printf '%-7s %s\n' "$mode" "$(tail -1 "$out/$mode.log")"
done

if command -v python3 >/dev/null 2>&1; then
    python3 "$here/analyse_s68.py" > "$out/analysis.txt" 2>&1 || \
        echo "WARNING: analysis reported a failure, see $out/analysis.txt" >&2
    tail -1 "$out/analysis.txt"
else
    echo "python3 not found; skipping analysis" >&2
fi

echo "done: $out"
