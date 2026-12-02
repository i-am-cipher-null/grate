#!/bin/sh
# idx-probe.sh - build and run the GR3D vertex-front-end probes on the AC100.
#
# The image carries Meson 0.41.2, which cannot parse this tree's build files
# (meson.options is unread, `required : get_option('cgdrv')` is rejected and the
# xcb dependency block uses backslash continuations). Meson 0.44.1 still runs on
# the image's Python 3.4, so libhost1x is built from a scratch copy of the
# working tree with exactly those three constructs neutralised; the repository
# is not modified. The probe itself is then compiled against that library.
#
# The scratch tree is separate from the GR2D one so that rebuilding either
# probe does not disturb the other.
#
# Usage:
#   sh tests/host1x/idx-probe.sh build
#   sh tests/host1x/idx-probe.sh run [test ...]      (default: every test)
#   sh tests/host1x/idx-probe.sh run nonindexed      (non-indexed session)
#   sh tests/host1x/idx-probe.sh run primitive       (topology session)
#   sh tests/host1x/idx-probe.sh run provoking       (flat/provoking session)
#
# `run nonindexed` is the recorded non-indexed vertex-selection session: its
# gate runs first and stops the session if the non-indexed FIRST=0 draw does
# not reproduce the indexed REF0, and it writes tests/host1x/nonindexed-probe.log
# instead of idx-probe.log. `run primitive` is the recorded primitive-assembly
# session: prim-gate must reproduce the known-good indexed triangle or the
# session stops, and it writes tests/host1x/primitive-probe.log. `run
# provoking` is the recorded flat-shading and provoking-vertex session: its
# gate is pv-gate, the same known-good triangle, and it writes
# tests/host1x/provoking-vertex-probe.log. The earlier logs are never
# rewritten.
#
# `run` with no arguments is the recorded session: it writes
# tests/host1x/idx-probe.log and exits nonzero if a check failed. Each test
# runs in its own process under a timeout, so an engine hang shows up as one
# timed-out test instead of a lost run. The probe refuses to submit anything
# into a wedged channel (exit status 3), and the run stops there.
set -eu

here=$(cd "$(dirname "$0")" && pwd)
root=$(cd "$here/../.." && pwd)
# Kept under $HOME so a rebuild survives the engine-recovery reboots.
scratch=${IDX_BUILD_DIR:-$HOME/.cache/grate-idx-build}
mesonlib=${IDX_MESON_LIB:-$HOME/.cache/meson-0.44.1}
ninja=${NINJA:-/home/kusma/bin/ninja}
probe="$scratch/build/idx-probe"
log="$here/idx-probe.log"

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
    sys.exit("libhost1x/meson.build changed; update the idx-probe build workaround")
open(path, "w").write(text.replace(old, new))
PY

	PATH=$(dirname "$ninja"):$PATH PYTHONPATH="$mesonlib" python3 -c \
	    "from mesonbuild import mesonmain; import sys; \
	     raise SystemExit(mesonmain.run(sys.argv[1:], mainfile='$scratch/meson.build'))" \
	    "$scratch/build" "$scratch"

	PATH=$(dirname "$ninja"):$PATH "$ninja" -C "$scratch/build" src/libhost1x/libhost1x.so

	gcc -std=gnu99 -Wall -Wextra -Wno-unused-parameter \
	    -o "$probe" \
	    "$scratch/tests/host1x/idx-probe.c" \
	    -I"$scratch/include" -I"$scratch/src/libhost1x" \
	    -L"$scratch/build/src/libhost1x" -lhost1x \
	    -Wl,-rpath,"$scratch/build/src/libhost1x"

	echo "built $probe"
}

run()
{
	session=idx
	gate=
	if [ "${1:-}" = nonindexed ]; then
		session=nonindexed
		shift
	elif [ "${1:-}" = primitive ]; then
		session=primitive
		shift
	elif [ "${1:-}" = provoking ]; then
		session=provoking
		shift
	fi

	if [ ! -x "$probe" ]; then
		echo "missing $probe; run: sh $0 build" >&2
		exit 1
	fi

	if [ $# -eq 0 ]; then
		# The library's own job and the harness baseline come first:
		# they establish that this submission path still reproduces the
		# known-good picture before any format result is recorded.
		if [ "$session" = nonindexed ]; then
			log="$here/nonindexed-probe.log"
			gate=nonindexed-base
			set -- nonindexed-refs nonindexed-base \
			       nonindexed-first nonindexed-offset \
			       nonindexed-combo nonindexed-ptrs \
			       nonindexed-count nonindexed-idxptr
		elif [ "$session" = primitive ]; then
			log="$here/primitive-probe.log"
			gate=prim-gate
			set -- prim-gate prim-refs prim-points \
			       prim-lines prim-linestrip prim-lineloop \
			       prim-tris prim-tristrip prim-trifan \
			       prim-order
		elif [ "$session" = provoking ]; then
			log="$here/provoking-vertex-probe.log"
			gate=pv-gate
			set -- pv-gate pv-flat-tri pv-flat-line \
			       pv-flat-stripfan pv-lines pv-loop \
			       pv-openlines pv-tris pv-trisrev pv-strip \
			       pv-fan pv-repeat pv-mode
		else
			log="$here/idx-probe.log"
			set -- stock baseline calibration \
			       comp-f32 comp-u8n \
			       ubyte ubyte-norm ubyte-norm-sweep \
			       sbyte sbyte-norm sbyte-norm-sweep \
			       ushort ushort-norm sshort sshort-norm \
			       sshort-norm-transitions ushort-norm-transitions \
			       uint uint-norm sint sint-norm \
			       fixed16 float32 float16 \
			       sample fill-position fill-formats \
			       stride offset first align interleave
		fi
	recorded=1
	else
		recorded=0
	fi

	if [ "$recorded" = 1 ]; then
		: > "$log"
		exec >> "$log" 2>&1
	fi

	status=0
	echo "# idx-probe on $(uname -n), kernel $(uname -r), $(date -u +%Y-%m-%dT%H:%M:%SZ)"
	grep -m1 -i hardware /proc/cpuinfo || true
	dpkg -l nvidia-tegra 2>/dev/null | tail -1 || true

	for test in "$@"; do
		echo "=== $test"
		rc=0
		timeout 300 "$probe" "$test" || rc=$?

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
			if [ -n "$gate" ] && [ "$test" = "$gate" ]; then
				echo "FAIL $test: gate failed, stopping the session"
				break
			fi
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
