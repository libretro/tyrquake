#!/bin/sh
# The core with its Metal renderer and tools/headless.c for it on this
# machine, over the stand-in for Metal here (mtlsim.h):
#
#   sh tools/metal/build.sh <directory>
#
# The directory gets tyrquake_metal.so and headless_mtl.  tools/ci_render.sh
# runs them where CORE_METAL and HEADLESS_METAL name them.  The shaders run
# as this machine's code, made of the AIR the core carries
# (air_native.py): that takes llvm-dis and clang of an LLVM that still
# reads bitcode of LLVM 3.5, as 18 does (CLANG, LLVM_DIS to name them).
# x86-64 only.
set -e
[ $# -eq 1 ] || { sed -n '2,12p' "$0"; exit 2; }
mkdir -p "$1"
out=$(cd "$1" && pwd)
cd "$(dirname "$0")/../.."
CC=${CC:-cc}
CLANG=${CLANG:-clang}
SAN=${SANITIZE:+-fsanitize=$SANITIZE}
native=$out/native
rm -rf "$native"
mkdir -p "$native"
python3 tools/metal/air_native.py "$native" common/shaders/generated/air/*.h
for ll in "$native"/*.ll; do
    $CLANG -O2 -w -c -x ir "$ll" -o "${ll%.ll}.o"
done
$CC -O3 $SAN -D_GNU_SOURCE -DHAVE_METAL -isystem tools/metal -o "$out/headless_mtl" tools/headless.c \
    tools/metal/mtlsim.c "$native/air_native.c" "$native"/*.o \
    -Itools -Itools/metal -Ilibretro-common/include -Ideps/vulkan/include -rdynamic \
    -ldl -lvulkan -lEGL -lGL -lm
# out of the tree, whose objects are another build's
src=$out/src
rm -rf "$src"
mkdir -p "$src"
cp -R Makefile Makefile.common common libretro-common deps tools "$src"/
find "$src" -name '*.o' -delete
make -C "$src" -j"${JOBS:-2}" platform=unix RHI_HAVE_METAL=1 RHI_HAVE_VULKAN=0 RHI_HAVE_OPENGL=0 \
    METAL_HEADERS=tools/metal CC="$CC $SAN" > "$out/build.log" 2>&1 || { tail -20 "$out/build.log"; exit 1; }
mv "$src/tyrquake_libretro.so" "$out/tyrquake_metal.so"
rm -rf "$src" "$native"
