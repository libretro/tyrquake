#!/bin/sh
# ci_render.sh: every renderer that can run without a GPU, under the
# checks that have caught something before.
#
#   sh tools/ci_render.sh <core> <dir holding id1/pak0.pak>
#
# Needs a software Vulkan driver (lavapipe), the Vulkan validation layer
# and a software OpenGL driver (llvmpipe).  The Direct3D devices are
# compiled by the Windows build and not run here.
set -u
CORE="$1"
DATA="$2"
OUT="${TMPDIR:-/tmp}/tyrquake_ci"
HL="${OUT}/headless"
FRAMES="${FRAMES:-300}"
fail=0

mkdir -p "${OUT}"
${CC:-cc} -O1 -o "${HL}" tools/headless.c -Ilibretro-common/include \
    -Ideps/vulkan/include -ldl -lvulkan -lEGL -lGL -lm || exit 1
# What the game is told to do; a run may set its own.
CFG='playdemo demo1\n'

# run <label> <env assignments or ""> <headless arguments...>
# (each run with a save directory of its own: a config.cfg left by
# another run would bring its volume and its options along)
run() {
    label="$1"; envs="$2"; shift 2
    rm -rf "${OUT}/save"
    printf '%b' "${CFG}" > "${DATA}/id1/autoexec.cfg"
    if env ${envs} "${HL}" "${CORE}" "${DATA}/id1/pak0.pak" --quiet \
           --save "${OUT}/save" \
           --out "${OUT}/frame" --every 100000 --frames "${FRAMES}" "$@" \
           > "${OUT}/log" 2>&1; then
        echo "ok    ${label}"
    else
        echo "FAIL  ${label} (exit $?)"
        tail -n 12 "${OUT}/log"
        fail=1
    fi
}

VK="--vulkan --validate --opt tyrquake_renderer=vulkan"
UP="--upscale 640x480"
SYNCVAL="VK_VALIDATION_VALIDATE_SYNC=true VK_LAYER_ENABLES=VK_VALIDATION_FEATURE_ENABLE_SYNCHRONIZATION_VALIDATION_EXT"

run "software"                          "" --expect software
run "vulkan rasteriser"                 "" ${VK} --expect "vulkan rasteriser"
# The test frontend reads the upscaler's inputs as RetroArch does, at the
# video callback: a structure that lived on the core's stack is gone.
run "vulkan rasteriser, upscaler"       "" ${VK} ${UP} --expect "vulkan rasteriser"
# The upscaler switched on and off during play: targets handed to the
# frontend must outlive the change of size.
run "vulkan rasteriser, upscaler switched" "HL_UPSCALE_TOGGLE=7" \
    ${VK} ${UP} --expect "vulkan rasteriser"
# The frontend's sync index standing still, as with threaded video.
run "vulkan rasteriser, sync index held" "HL_STUCK_SYNC=1" \
    ${VK} ${UP} --expect "vulkan rasteriser"
run "vulkan rasteriser, synchronization validation" "${SYNCVAL} HL_UPSCALE_TOGGLE=40" \
    ${VK} ${UP} --expect "vulkan rasteriser"
run "vulkan compute"                    "" --vulkan --validate \
    --opt tyrquake_compute_rendering=enabled --expect "vulkan compute"
# A GPU that has fallen behind: the frame is skipped, never waited for.
# (Every Vulkan case also fails on any wait for the GPU inside retro_run.)
run "vulkan compute, GPU behind"        "HL_BUSY_FENCE=10" --vulkan --validate \
    --opt tyrquake_compute_rendering=enabled --expect "vulkan compute"
run "vulkan rasteriser, GPU behind"     "HL_BUSY_FENCE=10" \
    ${VK} ${UP} --expect "vulkan rasteriser"
run "opengl, core profile"              "" --glcore --opt tyrquake_renderer=opengl \
    --expect opengl
run "opengl, compatibility profile"     "" --gl --opt tyrquake_renderer=opengl \
    --expect opengl


# Sound.  A battle's worth of effects must come out audible and under
# full scale, through both callbacks; and the mixer's vector loops must
# agree with its plain one.
run "sound, 16 bit"                     "" --frames 1800 --expect-audio
run "sound, float"                      "" --frames 1800 --float-audio --expect-audio

# Clicks.  Turned down so that nothing reaches the limiter, a demo's
# effects must start, end and replace one another without a step from
# one sample to the next.
CFG='volume 0.2\nplaydemo demo3\n'
run "sound, no steps in the effects"    "" --frames 1500 --float-audio --expect-smooth
CFG='playdemo demo1\n'

kernel_test() {
    label="$1"; shift
    if "$@" > "${OUT}/log" 2>&1; then
        echo "ok    ${label}"
    else
        echo "FAIL  ${label}"
        tail -n 12 "${OUT}/log"
        fail=1
    fi
}
${CC:-cc} -O2 -o "${OUT}/snd_kernel_test" tools/snd_kernel_test.c -Icommon -lm \
    && kernel_test "mixer loops, vector" "${OUT}/snd_kernel_test"
${CC:-cc} -O2 -DSND_KERNEL_NO_SIMD -o "${OUT}/snd_kernel_plain" \
    tools/snd_kernel_test.c -Icommon -lm \
    && kernel_test "mixer loops, plain" "${OUT}/snd_kernel_plain"
# The same for music that is started, paused, resumed, turned down,
# stopped and started again: a test tone, made here.
WAITS=$(i=0; while [ $i -lt 37 ]; do printf 'wait\\n'; i=$((i+1)); done)
mkdir -p "${DATA}/id1/music"
if "${OUT}/snd_kernel_test" tone "${DATA}/id1/music/citone.wav"; then
    CFG="volume 0\\nbgmvolume 1\\nmap e1m1\\n${WAITS}music_loop 1\\nmusic citone\\n${WAITS}music_pause\\n${WAITS}music_resume\\n${WAITS}bgmvolume 0.3\\n${WAITS}music_stop\\n${WAITS}music citone\\n${WAITS}bgmvolume 0\\n"
    run "sound, no steps in the music"  "" --frames 360 --float-audio --expect-smooth
    CFG='playdemo demo1\n'
fi

# NEON, where a cross compiler and an emulator are at hand.
if command -v aarch64-linux-gnu-gcc > /dev/null 2>&1 \
   && command -v qemu-aarch64-static > /dev/null 2>&1; then
    aarch64-linux-gnu-gcc -O2 -static -o "${OUT}/snd_kernel_a64" \
        tools/snd_kernel_test.c -Icommon -lm \
        && kernel_test "mixer loops, AArch64 NEON" qemu-aarch64-static "${OUT}/snd_kernel_a64"
fi
if command -v arm-linux-gnueabihf-gcc > /dev/null 2>&1 \
   && command -v qemu-arm-static > /dev/null 2>&1; then
    arm-linux-gnueabihf-gcc -O2 -static -mfpu=neon -o "${OUT}/snd_kernel_a32" \
        tools/snd_kernel_test.c -Icommon -lm \
        && kernel_test "mixer loops, ARMv7 NEON" qemu-arm-static "${OUT}/snd_kernel_a32"
fi

# No clock on the wall anywhere in the core's own sources.
if grep -n -E '\b(time|clock|gettimeofday|clock_gettime|GetTickCount|timeGetTime|QueryPerformanceCounter|get_time_usec|get_perf_counter)\(' \
        common/*.c common/*.h > "${OUT}/log" 2>&1; then
    echo "FAIL  no wall clock in the core"
    cat "${OUT}/log"
    fail=1
else
    echo "ok    no wall clock in the core"
fi

exit ${fail}
