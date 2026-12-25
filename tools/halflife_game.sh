#!/bin/sh
# halflife_game.sh <hl.dll> [core's source]: the tests' game library, and on
# the standard output what its sums must come to.  With HOLE=n the n-th of
# its functions is missing.
set -e
src=${2:-$(dirname "$0")/..}
tmp=$(mktemp -d)
trap 'rm -rf "$tmp"' EXIT
CC32=${CC32:-i686-w64-mingw32-gcc}
flags="-std=gnu99 -DINLINE=inline -ffreestanding -fno-builtin-memcpy -fno-stack-protector -fno-asynchronous-unwind-tables -mno-stack-arg-probe -ffp-contract=off -fno-math-errno"
"$CC32" $flags -O2 -march=pentium2 -mfpmath=387 -ffloat-store -DKERNEL=KernelOld -c "$src/tools/halflife_kernel.c" -o "$tmp/1.o"
"$CC32" $flags -O2 -march=pentium4 -mfpmath=sse -DKERNEL=KernelNew -c "$src/tools/halflife_kernel.c" -o "$tmp/2.o"
"$CC32" $flags -Os -march=i386 -mfpmath=387 -ffloat-store -DKERNEL=KernelSmall -c "$src/tools/halflife_kernel.c" -o "$tmp/3.o"
"$CC32" $flags ${HOLE:+-DHOLE=$HOLE} -O2 -march=pentium2 -w -I"$src/common" -I"$src/libretro-common/include" -c "$src/tools/halflife_game.c" -o "$tmp/4.o"
"$CC32" -shared -nostdlib -Wl,--entry=_DllMain@12 -Wl,--kill-at -s "$tmp"/?.o -lgcc -lkernel32 -o "$1"
"${CC:-cc}" -O1 -ffp-contract=off -DKERNEL_MAIN "$src/tools/halflife_kernel.c" -o "$tmp/kernel" -lm
"$tmp/kernel"
