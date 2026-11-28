#!/bin/sh
# run_s66.sh - build and run the s66 cube-map probe on the Tegra 2 blob device.
#
# Run inside the X session that provides the TEGRA-EGL extension (DISPLAY=:0 on
# the AC100).  Links against /usr/lib/nvidia-tegra only and refuses to continue
# if the probe resolves to Mesa.
#
#   DISPLAY=:0 sh run_s66.sh
#
# Results are written to results/ next to this script.

set -eu

here=$(cd "$(dirname "$0")" && pwd)
out="$here/results"
NVLIB=/usr/lib/nvidia-tegra

mkdir -p "$out"
LD_LIBRARY_PATH="$NVLIB${LD_LIBRARY_PATH:+:$LD_LIBRARY_PATH}"
export LD_LIBRARY_PATH

{
    echo "date    = $(date -u +%Y-%m-%dT%H:%M:%SZ)"
    echo "host    = $(uname -n)"
    echo "kernel  = $(uname -r)"
    echo "user    = $(id -un)"
    echo "display = ${DISPLAY:-unset}"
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

gcc -O1 -Wall -Wextra -o "$here/probe_cube" "$here/probe_cube.c" \
    -L"$NVLIB" -lEGL -lGLESv2 -Wl,-rpath,"$NVLIB"

ldd "$here/probe_cube" > "$out/ldd.txt" 2>&1
if grep -qi mesa "$out/ldd.txt"; then
    echo "FATAL: probe resolves to Mesa:" >&2
    cat "$out/ldd.txt" >&2
    exit 1
fi
grep -E 'libEGL|libGLESv2' "$out/ldd.txt"

( cd "$here" && sha256sum probe_cube.c probe_cube run_s66.sh analyse_s66.py ) \
    > "$out/hashes.txt"

for mode in centers orient ties scale; do
    if ! "$here/probe_cube" "$mode" "$out/$mode.csv" > "$out/$mode.log" 2>&1; then
        echo "FATAL: mode $mode failed" >&2
        tail -20 "$out/$mode.log" >&2
        exit 1
    fi
    printf '%-8s %s\n' "$mode" "$(tail -1 "$out/$mode.log")"
done

if command -v python3 >/dev/null 2>&1; then
    python3 "$here/analyse_s66.py" > "$out/analysis.txt" 2>&1 || \
        echo "WARNING: analysis reported a mismatch, see $out/analysis.txt" >&2
    tail -1 "$out/analysis.txt"
else
    echo "python3 not found; skipping analysis" >&2
fi

echo "done: $out"
