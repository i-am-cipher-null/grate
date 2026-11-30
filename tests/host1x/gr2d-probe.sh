#!/bin/sh
# gr2d-probe.sh - build and run the GR2D register probes on the AC100.
#
# The image carries Meson 0.41.2, which cannot parse this tree's build files
# (meson.options is unread, `required : get_option('cgdrv')` is rejected and the
# xcb dependency block uses backslash continuations). Meson 0.44.1 still runs on
# the image's Python 3.4, so libhost1x is built from a scratch copy of the
# working tree with exactly those three constructs neutralised; the repository
# is not modified. The probe itself is then compiled against that library.
#
# Usage:
#   sh tests/host1x/gr2d-probe.sh build
#   sh tests/host1x/gr2d-probe.sh run [test ...]      (default: every test)
#
# `run` with no arguments is the recorded session: it writes
# tests/host1x/gr2d-probe.log and exits nonzero if a check failed. Each test
# runs in its own process under a timeout, so an engine hang shows up as one
# timed-out test instead of a lost run.
set -eu

here=$(cd "$(dirname "$0")" && pwd)
root=$(cd "$here/../.." && pwd)
# Kept under $HOME so a rebuild survives the engine-recovery reboots.
scratch=${GR2D_BUILD_DIR:-$HOME/.cache/grate-gr2d-build}
mesonlib=${GR2D_MESON_LIB:-$HOME/.cache/meson-0.44.1}
ninja=${NINJA:-/home/kusma/bin/ninja}
probe="$scratch/build/gr2d-probe"
log="$here/gr2d-probe.log"

build()
{
	if [ ! -f "$mesonlib/mesonbuild/mesonmain.py" ]; then
		echo "installing Meson 0.44.1 into $mesonlib" >&2
		pip3 install --target="$mesonlib" "meson==0.44.1" >/dev/null
	fi

	rm -rf "$scratch"
	mkdir -p "$scratch"
	( cd "$root" && tar -c --exclude=./.git --exclude=./build . ) | tar -x -C "$scratch"

	sed -i "s/required : get_option('cgdrv')/required : false/" "$scratch/meson.build"

	python3 - "$scratch/meson.build" <<'PY'
import sys
path = sys.argv[1]
lines = open(path).read().splitlines(True)
lines[1:1] = ["add_project_arguments(['-std=gnu99'], language : 'c')\n",
              "add_project_arguments(['-std=gnu++11'], language : 'cpp')\n"]
open(path, "w").writelines(lines)
PY

	python3 - "$scratch/src/libhost1x/meson.build" <<'PY'
import sys
path = sys.argv[1]
text = open(path).read()
old = ("if x11.found() and \\\n"
       "   dependency('xcb', required : false).found() and \\\n"
       "   dependency('xcb-image', required : false).found() and \\\n"
       "   dependency('xcb-dri2', required : false).found() and \\\n"
       "   dependency('xcb-icccm', required : false).found()\n")
new = ("if x11.found() and dependency('xcb', required : false).found() and "
       "dependency('xcb-image', required : false).found() and "
       "dependency('xcb-dri2', required : false).found() and "
       "dependency('xcb-icccm', required : false).found()\n")
if old not in text:
    sys.exit("libhost1x/meson.build changed; update the gr2d-probe build workaround")
open(path, "w").write(text.replace(old, new))
PY

	PATH=$(dirname "$ninja"):$PATH PYTHONPATH="$mesonlib" python3 -c \
	    "from mesonbuild import mesonmain; import sys; \
	     raise SystemExit(mesonmain.run(sys.argv[1:], mainfile='$scratch/meson.build'))" \
	    "$scratch/build" "$scratch"

	PATH=$(dirname "$ninja"):$PATH "$ninja" -C "$scratch/build" src/libhost1x/libhost1x.so

	gcc -std=gnu99 -Wall -Wextra -Wno-unused-parameter \
	    -o "$probe" \
	    "$scratch/tests/host1x/gr2d-probe.c" \
	    -I"$scratch/include" -I"$scratch/src/libhost1x" \
	    -L"$scratch/build/src/libhost1x" -lhost1x \
	    -Wl,-rpath,"$scratch/build/src/libhost1x"

	echo "built $probe"
}

run()
{
	if [ ! -x "$probe" ]; then
		echo "missing $probe; run: sh $0 build" >&2
		exit 1
	fi

	if [ $# -eq 0 ]; then
		# Safe, well-understood tests first; the register sweeps that can
		# wedge the engine come last so one hang costs the least.
		# fill-controlmain is deliberately not in the default run: its
		# single-bit sweep wedges the channel on bits 1 and 15 (measured),
		# so it stays an explicit, bisected test.
		set -- control control-rect raw geom fill-basic fill-bpp ropfade \
		       copy-basic copy-overlap copy-flip copy-srcdepth \
		       tilemap tile sb-copy sb-extent sb-scale sb-init sb-filter \
		       sb-csc sb-tiled sb-format
		recorded=1
	else
		recorded=0
	fi

	if [ "$recorded" = 1 ]; then
		: > "$log"
		exec >> "$log" 2>&1
	fi

	status=0
	echo "# gr2d-probe on $(uname -n), kernel $(uname -r), $(date -u +%Y-%m-%dT%H:%M:%SZ)"
	grep -m1 -i hardware /proc/cpuinfo || true
	dpkg -l nvidia-tegra 2>/dev/null | tail -1 || true

	for test in "$@"; do
		echo "=== $test"
		rc=0
		timeout 180 "$probe" "$test" || rc=$?

		case $rc in
		0)
			;;
		3)
			# The probe's own health check failed: the channel is
			# stuck, so every further submit would only queue up
			# behind it. Stop here and keep the log.
			echo "FAIL $test: engine wedged, stopping the run"
			status=1
			break
			;;
		*)
			echo "FAIL $test: probe exited $rc"
			status=1
			;;
		esac
	done

	echo "=== done"
	if [ "$recorded" = 1 ]; then
		# stdout already is the log at this point; point at it instead.
		echo "recorded in $log" >&2
	fi

	exit $status
}

case "${1:-}" in
build)
	build
	;;
run)
	shift
	run "$@"
	;;
"")
	build
	run
	;;
*)
	echo "usage: sh $0 [build|run [test ...]]" >&2
	exit 2
	;;
esac
