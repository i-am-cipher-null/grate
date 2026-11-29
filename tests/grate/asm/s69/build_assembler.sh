#!/bin/sh
# build_assembler.sh - build tools/assembler for the s69 probes.
#
# The AC100 image carries Meson 0.41.2, which predates this tree's build files:
# it does not read meson.options, rejects a feature option passed to
# dependency(required:) and rejects backslash line continuations. Meson 0.44.1
# still runs on the image's Python 3.4, so the assembler is built from a scratch
# copy of the working tree with those three constructs neutralised. The copy is
# taken from the current checkout, so the binary matches the tested sources; the
# repository itself is not modified.
#
# Usage: sh build_assembler.sh
# Result: build/assembler-s69 plus its two libraries (both git-ignored), the
# paths run_s69.sh expects.
set -eu

here=$(cd "$(dirname "$0")" && pwd)
root=$(cd "$here/../../../.." && pwd)
scratch=${S69_BUILD_DIR:-/tmp/grate-s69-build}
mesonlib=${S69_MESON_LIB:-/tmp/meson-0.44.1}
ninja=${NINJA:-/home/kusma/bin/ninja}

if [ ! -f "$mesonlib/mesonbuild/mesonmain.py" ]; then
    echo "installing Meson 0.44.1 into $mesonlib" >&2
    pip3 install --target="$mesonlib" "meson==0.44.1" >/dev/null
fi

rm -rf "$scratch"
mkdir -p "$scratch"
( cd "$root" && tar -c --exclude=./.git --exclude=./build . ) | tar -x -C "$scratch"

sed -i "s/required : get_option(.cgdrv.)/required : false/" "$scratch/meson.build"
python3 - "$scratch/meson.build" <<'PYEOF'
import sys
path = sys.argv[1]
lines = open(path).read().splitlines(True)
lines[1:1] = ["add_project_arguments(['-std=gnu99'], language : 'c')\n",
              "add_project_arguments(['-std=gnu++11'], language : 'cpp')\n"]
open(path, "w").writelines(lines)
PYEOF
python3 - "$scratch/src/libhost1x/meson.build" <<'EOF'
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
    sys.exit("libhost1x/meson.build changed; update the s69 build workaround")
open(path, "w").write(text.replace(old, new))
EOF

PATH=$(dirname "$ninja"):$PATH PYTHONPATH="$mesonlib" python3 -c \
    "from mesonbuild import mesonmain; import sys; \
     raise SystemExit(mesonmain.run(sys.argv[1:], mainfile='$scratch/meson.build'))" \
    "$scratch/build" "$scratch"
PATH=$(dirname "$ninja"):$PATH "$ninja" -C "$scratch/build" tools/assembler

# The build-tree binary carries a $ORIGIN-relative rpath, so the two libraries
# it needs are copied next to it and run_s69.sh points LD_LIBRARY_PATH there.
mkdir -p "$root/build/asm-s69-libs"
cp "$scratch/build/src/libgrate/libgrate.so" "$root/build/asm-s69-libs/"
cp "$scratch/build/src/libhost1x/libhost1x.so" "$root/build/asm-s69-libs/"
cp "$scratch"/build/src/libcgc/*.so "$root/build/asm-s69-libs/" 2>/dev/null || true
cp "$scratch/build/tools/assembler" "$root/build/assembler-s69"
echo "built $root/build/assembler-s69 (libraries in $root/build/asm-s69-libs)"
