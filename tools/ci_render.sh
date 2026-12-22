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
printf 'playdemo demo1\n' > "${DATA}/id1/autoexec.cfg"

# run <label> <env assignments or ""> <headless arguments...>
run() {
    label="$1"; envs="$2"; shift 2
    if env ${envs} "${HL}" "${CORE}" "${DATA}/id1/pak0.pak" --quiet \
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
run "opengl, core profile"              "" --glcore --opt tyrquake_renderer=opengl \
    --expect opengl
run "opengl, compatibility profile"     "" --gl --opt tyrquake_renderer=opengl \
    --expect opengl

exit ${fail}
