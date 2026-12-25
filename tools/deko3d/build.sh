#!/bin/sh
# The core and tools/headless.c for deko3d on this machine, over the deko3d
# in software here:
#
#   DEKO3D_INCLUDE=<where deko3d.h is> sh tools/deko3d/build.sh <directory>
#
# deko3d.h is deko3d's own header (github.com/devkitPro/deko3d, include/, or
# libnx's).  The directory gets tyrquake_deko3d.so, headless_dk and
# libdeko3d.so.  tools/ci_render.sh runs them where CORE_DEKO3D and
# HEADLESS_DEKO3D name them.  The mock began as parallel-gx1's
# Tools/deko3d.
set -e
[ $# -eq 1 ] && [ -f "$DEKO3D_INCLUDE/deko3d.h" ] || { sed -n '2,12p' "$0"; exit 2; }
mkdir -p "$1"
out=$(cd "$1" && pwd)
cd "$(dirname "$0")/../.."
CC=${CC:-cc}
SAN=${SANITIZE:+-fsanitize=$SANITIZE}
$CC -O3 $SAN -fPIC -shared -isystem "$DEKO3D_INCLUDE" -o "$out/libdeko3d.so" \
    tools/deko3d/mock_api.c tools/deko3d/mock_draw.c tools/deko3d/gm20b.c -lm
$CC -O2 $SAN -D_GNU_SOURCE -DHAVE_DEKO3D -isystem "$DEKO3D_INCLUDE" -o "$out/headless_dk" tools/headless.c \
    -Itools -Ilibretro-common/include -Ideps/vulkan/include -rdynamic \
    -L"$out" -Wl,-rpath,"$out" -ldeko3d -ldl -lvulkan -lEGL -lGL -lm
# out of the tree, whose objects are another build's
src=$out/src
rm -rf "$src"
mkdir -p "$src"
cp -R Makefile Makefile.common common libretro-common deps "$src"/
find "$src" -name '*.o' -delete
make -C "$src" -j"${JOBS:-2}" platform=unix RHI_HAVE_DEKO3D=1 RHI_HAVE_VULKAN=0 RHI_HAVE_OPENGL=0 \
    CC="$CC -isystem $DEKO3D_INCLUDE $SAN" > "$out/build.log" 2>&1 || { tail -20 "$out/build.log"; exit 1; }
mv "$src/tyrquake_libretro.so" "$out/tyrquake_deko3d.so"
rm -rf "$src"
