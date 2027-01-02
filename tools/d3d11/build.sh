#!/bin/sh
# The Windows core and frontends for its Direct3D 11 and 12 renderers, to
# run here under Wine:
#
#   [VKD3D_PROTON=<dir>] sh tools/d3d11/build.sh <directory> [<core.dll>]
#
# The directory gets headless_d3d11 and headless_d3d12, scripts that start
# the .exe of the same name with a Wine of its own there, and the core as
# tyrquake_d3d11.dll, built or a copy of the one given (tools/d3d9/build.sh
# makes the same).  Direct3D 12 is vkd3d-proton's, which has to be there:
# VKD3D_PROTON has its d3d12.dll and d3d12core.dll of 64 bits, and without
# it there is only 11.  tools/ci_render.sh runs them where CORE_D3D11 and
# HEADLESS_D3D11, CORE_D3D12 and HEADLESS_D3D12 name them.  Needs mingw-w64
# and Wine, and an X server when it is run: Mesa's lavapipe draws.
set -e
[ $# -eq 1 ] || [ $# -eq 2 ] || { sed -n '2,15p' "$0"; exit 2; }
mkdir -p "$1"
out=$(cd "$1" && pwd)
core=${2:+$(cd "$(dirname "$2")" && pwd)/$(basename "$2")}
cd "$(dirname "$0")/../.."
cp tools/wine_run.sh "$out/"
MINGW=${MINGW:-x86_64-w64-mingw32-gcc}
frontend() {       # <11|12> <what else Wine is told>
    $MINGW -std=c89 -pedantic -Wno-long-long -Wall -W -Werror -O1 -static-libgcc \
        -Ilibretro-common/include -o "$out/headless_d3d$1.exe" "tools/d3d11/headless_d3d$1.c" -ld3d$1
    # (Ubuntu's Wine 9 aborts at the start of any program where TMPDIR is set)
    cat > "$out/headless_d3d$1" <<EOF
#!/bin/sh
unset TMPDIR
export WINEPREFIX="$out/wine" WINEDEBUG=-all $2
. "$out/wine_run.sh"
wine_run ${WINE:-wine} "$out/headless_d3d$1.exe" "\$@"
EOF
    chmod +x "$out/headless_d3d$1"
}
# (Wine's Direct3D 11 over OpenGL has room for 16 outputs of a vertex shader,
# and not for the 32 there may be; over Vulkan it has)
frontend 11 'WINE_D3D_CONFIG="renderer=vulkan" WINEDLLOVERRIDES="mscoree,mshtml="'
if [ -n "${VKD3D_PROTON:-}" ]; then
    cp "$VKD3D_PROTON/d3d12.dll" "$VKD3D_PROTON/d3d12core.dll" "$out/"
    frontend 12 'VKD3D_DEBUG=err VKD3D_SHADER_CACHE_PATH=0 WINEDLLOVERRIDES="d3d12,d3d12core=n;mscoree,mshtml="'
fi
if [ -n "$core" ]; then
    cp "$core" "$out/tyrquake_d3d11.dll"
    exit 0
fi
# out of the tree, whose objects are another build's
src=$out/src
rm -rf "$src"
mkdir -p "$src"
cp -R Makefile Makefile.common common libretro-common deps "$src"/
find "$src" -name '*.o' -delete
make -C "$src" -j"${JOBS:-2}" platform=win CC="$MINGW" > "$out/build.log" 2>&1 \
    || { tail -20 "$out/build.log"; exit 1; }
mv "$src/tyrquake_libretro.dll" "$out/tyrquake_d3d11.dll"
rm -rf "$src"
