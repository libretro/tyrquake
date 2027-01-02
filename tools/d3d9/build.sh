#!/bin/sh
# The Windows core and a frontend for its Direct3D 9 renderer, to run here
# under Wine:
#
#   sh tools/d3d9/build.sh <directory>
#
# The directory gets tyrquake_d3d9.dll, headless_d3d9.exe and headless_d3d9,
# a script that starts it with a Wine of its own there.
# tools/ci_render.sh runs them where CORE_D3D9 and HEADLESS_D3D9 name them,
# and does so twice, on the device Wine has and on one of shader model 2
# (headless_d3d9.c).  Needs mingw-w64 and Wine, and an X server when it is
# run: Mesa's llvmpipe draws.
set -e
[ $# -eq 1 ] || { sed -n '2,14p' "$0"; exit 2; }
mkdir -p "$1"
out=$(cd "$1" && pwd)
cd "$(dirname "$0")/../.."
cp tools/wine_run.sh "$out/"
MINGW=${MINGW:-x86_64-w64-mingw32-gcc}
$MINGW -std=c89 -pedantic -Wno-long-long -Wall -W -Werror -O1 -static-libgcc -Ilibretro-common/include \
    -o "$out/headless_d3d9.exe" tools/d3d9/headless_d3d9.c -ld3d9
# (Ubuntu's Wine 9 aborts at the start of any program where TMPDIR is set)
cat > "$out/headless_d3d9" <<EOF
#!/bin/sh
unset TMPDIR
export WINEPREFIX="$out/wine" WINEDEBUG=-all WINEDLLOVERRIDES="mscoree,mshtml="
. "$out/wine_run.sh"
wine_run ${WINE:-wine} "$out/headless_d3d9.exe" "\$@"
EOF
chmod +x "$out/headless_d3d9"
# out of the tree, whose objects are another build's
src=$out/src
rm -rf "$src"
mkdir -p "$src"
cp -R Makefile Makefile.common common libretro-common deps "$src"/
find "$src" -name '*.o' -delete
make -C "$src" -j"${JOBS:-2}" platform=win CC="$MINGW" > "$out/build.log" 2>&1 \
    || { tail -20 "$out/build.log"; exit 1; }
mv "$src/tyrquake_libretro.dll" "$out/tyrquake_d3d9.dll"
rm -rf "$src"
