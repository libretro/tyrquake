#!/bin/sh
# ci_render.sh: every renderer that can run without a GPU, under the
# checks that have caught something before.
#
#   sh tools/ci_render.sh <core> <dir holding id1/pak0.pak>
#
# CORE_SMALLHEAP=<core built with -DHW_DOL -DHUNK_TEST_MB=8, GameCube's
# heap and what goes with it> has its sound compared with the core's and
# a new game started.
# CORE_BIGENDIAN=<core built for big-endian PowerPC Linux, as
#   make CC="powerpc-linux-gnu-gcc -DMSB_FIRST -D__ppc__ -DHW_DOL -DHUNK_TEST_MB=8">
# is run under qemu-ppc-static (BE_RUN to change that) and its picture
# and sound compared with the core's.
# CORE_CPUPOSES=<core built with
#   CC="cc -DHW_POSE_MAX_BYTES=0 -DHW_LIGHT_SETS=0 -DHW_INSTANCES=0",
# which blends every model on the CPU, writes out every particle there
# and puts moving lights into the lightmaps> has its picture compared
# with the core's.
# CORE_NOSOCK=<core built with HAVE_NETWORKING=0 CC="cc -DCORE_STATE_KB=300 -DCONSOLE_TO_LOG -DX86_JUMPS=2000000">
# runs the link cable and save states over that one as well.
# CORE_DEKO3D=<core> HEADLESS_DEKO3D=<headless_dk>, both from
# tools/deko3d/build.sh, run the Switch's renderer on a deko3d in software,
# which fails a run over what a console would not forgive.
# CORE_METAL=<core> HEADLESS_METAL=<headless_mtl>, both from
# tools/metal/build.sh, run the Metal renderer on a stand-in for Metal that
# holds it to Metal's rules and draws by running the shaders' AIR.
# CORE_D3D9=<core> HEADLESS_D3D9=<headless_d3d9>, both from
# tools/d3d9/build.sh, run the Windows core's Direct3D 9 renderer under
# Wine, on a device of shader model 3 and on one held to shader model 2.
# CORE_D3D11=<core> HEADLESS_D3D11=<headless_d3d11>, both from
# tools/d3d11/build.sh, run its Direct3D 11 renderer there likewise, and
# CORE_D3D12 HEADLESS_D3D12 its Direct3D 12 one, on vkd3d-proton.
#
# Needs a software Vulkan driver (lavapipe), the Vulkan validation layer
# and a software OpenGL driver (llvmpipe).  The sound checks and the link
# cable check need neither.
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

# A frontend that dies under Wine on its way has not passed.
. tools/wine_run.sh
if wine_run sh -c 'echo ended > "${HL_ENDED}"' && ! wine_run true 2> /dev/null; then
    echo "ok    a frontend that ends, and one that dies"
else
    echo "FAIL  a frontend that ends, and one that dies"
    fail=1
fi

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
# The compute renderer's picture is as large as the core option says, for an
# upscaler that takes such a one.
CS_UP="${VK} --opt tyrquake_compute_rendering=enabled --opt tyrquake_resolution=640x480"
run "vulkan compute, upscaler"          "" ${CS_UP} ${UP} --expect "vulkan compute"
run "vulkan compute, upscaler switched" "HL_UPSCALE_TOGGLE=7" \
    ${CS_UP} ${UP} --expect "vulkan compute"
run "vulkan compute, too small for the upscaler" "HL_UPSCALE_LEAST=700" \
    ${CS_UP} ${UP} --expect "vulkan compute"
# Who is suddenly elsewhere has no last view; who walks has.
W40=$(i=0; while [ $i -lt 40 ]; do printf 'wait\\n'; i=$((i+1)); done)
CFG_IS="${CFG}"
for how in disabled enabled; do
    for to in "2 setpos 480 -200 118 5 70 0" "1 +forward"; do
        CFG="map e1m1\n${W40}noclip\nsetpos 480 -352 88 5 70 0\n${W40}${to#* }\n"
        run "upscaler, compute ${how}, ${to#* }" "" ${VK} --upscale 320x240 --frames 140 \
            --opt tyrquake_resolution=320x240 --opt tyrquake_compute_rendering=${how}
        if ! grep -q "resets ${to%% *}\$" "${OUT}/log"; then
            echo "FAIL  views without a last one (${to%% *} expected)"
            grep "upscaler inputs" "${OUT}/log"
            fail=1
        fi
    done
done
CFG="${CFG_IS}"
# The upscaler switched on and off during play: targets handed to the
# frontend must outlive the change of size.
run "vulkan rasteriser, upscaler switched" "HL_UPSCALE_TOGGLE=7" \
    ${VK} ${UP} --expect "vulkan rasteriser"
# And a new size every frame, as by dynamic resolution or a window that
# is being dragged: nothing may be waited for to make room.
run "vulkan rasteriser, upscaler resized" "HL_UPSCALE_RESIZE=1" \
    ${VK} ${UP} --expect "vulkan rasteriser"
# The frontend's sync index standing still, as with threaded video.
run "vulkan rasteriser, sync index held" "HL_STUCK_SYNC=1" \
    ${VK} ${UP} --expect "vulkan rasteriser"
run "vulkan rasteriser, synchronization validation" "${SYNCVAL} HL_UPSCALE_TOGGLE=40" \
    ${VK} ${UP} --expect "vulkan rasteriser"
run "vulkan compute"                    "" --vulkan --validate \
    --opt tyrquake_compute_rendering=enabled --expect "vulkan compute"
# The world is filled by the GPU, and not by the CPU for it to be sent.
run "vulkan compute, 1920x1080"         "HL_MOST_PICTURES=60" --vulkan --validate \
    --opt tyrquake_resolution=1920x1080 --opt tyrquake_compute_rendering=enabled \
    --expect "vulkan compute"
# (nor for a model that it does draw)
SAVED="${CFG}"
CFG='r_shadows 1\nr_phongshading 1\nr_coloredlight 1\nplaydemo demo1\n'
run "vulkan compute, the CPU's models"  "HL_MOST_PICTURES=30" --vulkan --validate \
    --opt tyrquake_compute_rendering=enabled --expect "vulkan compute"
CFG="${SAVED}"
# A GPU that has fallen behind: the frame is skipped, never waited for.
# (Every Vulkan case also fails on any wait for the GPU inside retro_run.)
run "vulkan compute, GPU behind"        "HL_BUSY_FENCE=10" --vulkan --validate \
    --opt tyrquake_compute_rendering=enabled --expect "vulkan compute"
# Numbers from a server that index nothing: they are survived.
python3 tools/particle_demo.py "${DATA}/id1/pak0.pak" "${DATA}/id1/odd.dem" odd || fail=1
CFG='playdemo odd\n'
run "a server's odd numbers" "" --expect software
rm -f "${DATA}/id1/odd.dem"
CFG='playdemo demo1\n'
# Particles by the thousand at the same few pixels: whose colour shows must
# not depend on which thread of the GPU comes first (a software GPU of more
# threads than there are cores has them come in any order), and is the one
# the software renderer shows, but for the last bit of a float.
if python3 tools/particle_demo.py "${DATA}/id1/pak0.pak" "${DATA}/id1/piles.dem"; then
    CFG='r_drawentities 0\nr_drawviewmodel 0\nplaydemo piles\n'
    PILES=$(i=296; while [ $i -le 551 ]; do printf '%d,' $i; i=$((i+1)); done)
    PILES="--opt tyrquake_resolution=320x240 --frames 552 --near 4 --dump ${PILES%,}"
    run "particles, software"           "" ${PILES} --out "${OUT}/piles_sw" \
        --expect software
    for n in 1 8; do
        run "particles, vulkan compute, ${n} threads" "LP_NUM_THREADS=$n" \
            --vulkan --opt tyrquake_compute_rendering=enabled ${PILES} \
            --out "${OUT}/piles_$n" --expect "vulkan compute"
    done
    # (the console while the game starts, which every run films)
    rm -f "${OUT}"/piles_*_00000.ppm
    for pair in "piles_1 piles_8 0" "piles_sw piles_8 2"; do
        set -- ${pair}
        if python3 tools/frames_same.py "${OUT}/$1" "${OUT}/$2" "$3" > "${OUT}/log" 2>&1; then
            echo "ok    particles, $1 and $2 the same"
        else
            echo "FAIL  particles, $1 and $2 the same"
            tail -5 "${OUT}/log"
            fail=1
        fi
    done
    CFG='playdemo demo1\n'
    rm -f "${OUT}"/piles_* "${DATA}/id1/piles.dem"
else
    fail=1
fi
# Models on the hardware rasterisers: lit at every pixel with r_phongshading
# (fixed function OpenGL cannot), and in the colour of the light they are in.
light_check() {
    if python3 tools/model_light.py "$@" > "${OUT}/log" 2>&1; then
        echo "ok    ${what}"
    else
        echo "FAIL  ${what}"
        cat "${OUT}/log"
        fail=1
    fi
}
mkdir -p "${DATA}/id1/maps"
python3 tools/model_light.py lit "${DATA}/id1/pak0.pak" "${DATA}/id1/maps/e1m1.lit"
W10='wait\nwait\nwait\nwait\nwait\nwait\nwait\nwait\nwait\nwait\n'
DARK="${W10}${W10}${W10}impulse 9\\n${W10}impulse 6\\ncl_upspeed 3000\\ncl_backspeed 3000\\nsv_maxspeed 3000\\nnoclip\\n+back\\n+moveup\\n"
model_light() {
    name="$1"; id="$2"; shift 2
    SEEN="--opt tyrquake_resolution=640x480"
    if [ "${id}" != fixed ]; then
        for n in 0 2; do
            CFG="r_phongshading $n\\nplaydemo demo1\\n"
            run "Phong $n, ${name}" "" "$@" ${SEEN} --frames 440 --near 4 --dump 438 --out "${OUT}/ph$n${id}"
        done
        what="Phong shading, ${name}"
        light_check phong "${OUT}/ph0${id}_00438.ppm" "${OUT}/ph2${id}_00438.ppm" \
            "${OUT}/ph2vk_00438.ppm"
    fi
    for n in 0 1; do
        CFG="r_coloredlight $n\\nmap e1m1\\n"
        run "coloured light $n, ${name}" "" "$@" ${SEEN} --frames 141 --near 4 --dump 140 --out "${OUT}/co$n${id}"
    done
    what="coloured light on models, ${name}"
    light_check tint "${OUT}/co0${id}_00140.ppm" "${OUT}/co1${id}_00140.ppm"
}
model_light "vulkan rasteriser" vk    ${VK}
# Where there is no light the gun has a little of its own, which has no colour:
# in software it is the same with coloured light, and without
for n in 0 1; do
    CFG="scr_conspeed 9999\\nr_coloredlight $n\\nviewsize 100\\nmap e1m2\\n${DARK}"
    run "the gun in the dark, coloured light $n" "" --opt tyrquake_resolution=320x240 \
        --frames 91 --near 2 --dump 90 --out "${OUT}/dark$n" --expect software
done
# A monster about the eye is cut off before it, and does not hide the view
EYE="scr_conspeed 9999\\nviewsize 120\\nr_drawviewmodel 0\\nmap e1m1\\n${W10}${W10}${W10}god\\nnotarget\\nnoclip\\nsetpos 80 2020 -190 20 300 0\\n"
about_eye() {        # <name> <arguments...>
    what="$1"; shift
    CFG="${EYE}"
    run "a monster about the eye, ${what}" "" --opt tyrquake_resolution=320x240 --frames 61 \
        --near 2 --dump 60 --out "${OUT}/eye" --expect "${what%%,*}" "$@"
    [ "${what}" = software ] && cp "${OUT}/eye_00060.ppm" "${OUT}/eye.ppm"
    if python3 tools/frames_near.py "${OUT}/eye.ppm" "${OUT}/eye_00060.ppm" 5 48 110,40,70,70 > "${OUT}/log" 2>&1
    then echo "ok    it hides no more, ${what}"
    else echo "FAIL  it hides no more, ${what}"; cat "${OUT}/log"; fail=1; fi
}
# Water right before the eye is not cut off there
by_water() {         # <name> <arguments...>
    what="$1"; shift
    CFG="scr_conspeed 9999\\nviewsize 120\\nr_drawviewmodel 0\\nr_waterwarp 0\\nmap e1m4\\n${W10}${W10}${W10}god\\nnotarget\\nnoclip\\nsetpos 992 1600 829.5 -40 90 0\\n"
    run "water before the eye, ${what}" "" --opt tyrquake_resolution=320x240 --frames 61 \
        --near 2 --dump 60 --out "${OUT}/eye" --expect "${what%%,*}" "$@"
    [ "${what}" = software ] && cp "${OUT}/eye_00060.ppm" "${OUT}/eye.ppm"
    if python3 tools/frames_near.py "${OUT}/eye.ppm" "${OUT}/eye_00060.ppm" 5 10 100,40,200,90 > "${OUT}/log" 2>&1
    then echo "ok    it is all there, ${what}"
    else echo "FAIL  it is all there, ${what}"; cat "${OUT}/log"; fail=1; fi
}
# From outside the level the sky is only where its surfaces are
for how in "vulkan rasteriser:${VK}" "opengl, fixed:--gl --opt tyrquake_renderer=opengl --opt tyrquake_gl_mode=fixed"; do
    CFG="scr_conspeed 9999\\nviewsize 120\\nr_drawviewmodel 0\\nmap e1m1\\n${W10}${W10}${W10}god\\nnotarget\\nnoclip\\nsetpos 480 -1200 500 10 90 0\\n"
    run "outside the level, ${how%%:*}" "" ${how#*:} --opt tyrquake_resolution=320x240 --frames 61 \
        --near 2 --dump 60 --out "${OUT}/void${how%%[ ,]*}"
done
if python3 tools/frames_near.py "${OUT}/voidvulkan_00060.ppm" "${OUT}/voidopengl_00060.ppm" 5 24 20,40,280,120 > "${OUT}/log" 2>&1
then echo "ok    fixed function's sky is only where it is seen"
else echo "FAIL  fixed function's sky is only where it is seen"; cat "${OUT}/log"; fail=1; fi
by_water software            --opt tyrquake_renderer=software
by_water "vulkan rasteriser" ${VK}
by_water "opengl, core"      --glcore --opt tyrquake_renderer=opengl
by_water "opengl, fixed"     --gl --opt tyrquake_renderer=opengl --opt tyrquake_gl_mode=fixed
about_eye software            --opt tyrquake_renderer=software
about_eye "vulkan rasteriser" ${VK}
about_eye "opengl, core"      --glcore --opt tyrquake_renderer=opengl
about_eye "opengl, fixed"     --gl --opt tyrquake_renderer=opengl --opt tyrquake_gl_mode=fixed
what="the gun in the dark, alike"
if python3 - "${OUT}/dark0_00090.ppm" "${OUT}/dark1_00090.ppm" > "${OUT}/log" 2>&1 <<'EOF'
import sys
a, b = (sum(sum(d[(y * 320 + 150) * 3:(y * 320 + 172) * 3]) for y in range(150, 186)) / 2376.0
        for d in (open(p, "rb").read().split(b"\n", 3)[3] for p in sys.argv[1:]))
print("%.2f, and %.2f with coloured light" % (a, b))
sys.exit(not (a > 2 and abs(a - b) < a * 0.1))
EOF
then echo "ok    ${what}"; else echo "FAIL  ${what}"; cat "${OUT}/log"; fail=1; fi
# The same for deko3d, whose core and frontend are others.
on_deko3d() {
    [ -n "${CORE_DEKO3D:-}" ] || return 0
    CORE_IS="${CORE}"; HL_IS="${HL}"
    CORE="${CORE_DEKO3D}"; HL="${HEADLESS_DEKO3D}"
    "$@" --deko3d --opt tyrquake_renderer=deko3d --expect deko3d
    CORE="${CORE_IS}"; HL="${HL_IS}"
}
# And for Metal.
on_metal() {
    [ -n "${CORE_METAL:-}" ] || return 0
    CORE_IS="${CORE}"; HL_IS="${HL}"
    CORE="${CORE_METAL}"; HL="${HEADLESS_METAL}"
    "$@" --metal --opt tyrquake_renderer=metal --expect metal
    CORE="${CORE_IS}"; HL="${HL_IS}"
}
# And for Direct3D 9, once for each shader model.
on_d3d9() {
    [ -n "${CORE_D3D9:-}" ] || return 0
    for sm in ${D3D9_MODELS:-3 2}; do
        echo "      Direct3D 9, shader model ${sm}:"
        CORE_IS="${CORE}"; HL_IS="${HL}"
        CORE="${CORE_D3D9}"; HL="${HEADLESS_D3D9}"
        [ "${sm}" = 3 ] || export HL_D3D9_SM2=1
        "$@" --d3d9 --opt tyrquake_renderer=d3d9 --expect direct3d9
        unset HL_D3D9_SM2
        CORE="${CORE_IS}"; HL="${HL_IS}"
    done
}
# And for Direct3D 11 and 12, with either version of the frontend's interface.
on_dx() {           # <11|12> <core> <frontend> <what to run...>
    dx="$1"; dx_core="$2"; dx_hl="$3"; shift 3
    [ -n "${dx_core}" ] || return 0
    for v in ${DX_VERSIONS:-2}; do
        echo "      Direct3D ${dx}, interface version ${v}:"
        CORE_IS="${CORE}"; HL_IS="${HL}"
        CORE="${dx_core}"; HL="${dx_hl}"
        [ "${v}" = 2 ] || export HL_D3D${dx}_V1=1
        "$@" --d3d${dx} --opt tyrquake_renderer=d3d${dx} --expect direct3d${dx}
        unset HL_D3D11_V1 HL_D3D12_V1
        CORE="${CORE_IS}"; HL="${HL_IS}"
    done
}
on_d3d11() { on_dx 11 "${CORE_D3D11:-}" "${HEADLESS_D3D11:-}" "$@"; }
on_d3d12() { on_dx 12 "${CORE_D3D12:-}" "${HEADLESS_D3D12:-}" "$@"; }
on_deko3d model_light "deko3d"  dk
on_metal model_light "metal"    mtl
on_d3d9 model_light "d3d9"      d9
on_d3d11 model_light "d3d11"      d11
on_d3d12 model_light "d3d12"      d12
model_light "opengl core"       core  --glcore --opt tyrquake_renderer=opengl
model_light "opengl arb2"       arb2  --gl --opt tyrquake_renderer=opengl --opt tyrquake_gl_mode=arb2
model_light "opengl fixed"      fixed --gl --opt tyrquake_renderer=opengl --opt tyrquake_gl_mode=fixed
rm -f "${OUT}"/ph[02]* "${OUT}"/co[01]* "${DATA}/id1/maps/e1m1.lit"
CFG='playdemo demo1\n'

# What is in the menus does something on every renderer.  (Light Dither is
# for a palette's steps and the software renderer's alone; fixed function
# OpenGL has no contrast and lights models by the vertex.)
options() {
    name="$1"; skip="$2"; shift 2
    SEEN="--opt tyrquake_resolution=320x240 --frames 439 --near 4 --dump 438"
    CFG='playdemo demo1\n'
    run "options, ${name}" "" "$@" ${SEEN} --out "${OUT}/opt"
    while read -r least option; do
        case " ${skip} " in *" ${option%% *} "*) continue ;; esac
        CFG="${option}\\nplaydemo demo1\\n"
        rm -rf "${OUT}/save" "${OUT}"/set_*
        printf '%b' "${CFG}" > "${DATA}/id1/autoexec.cfg"
        "${HL}" "${CORE}" "${DATA}/id1/pak0.pak" --quiet --save "${OUT}/save" "$@" ${SEEN} \
            --every 100000 --out "${OUT}/set" > /dev/null 2>&1 < /dev/null
        if python3 tools/option_check.py "${OUT}/opt_00438.ppm" "${OUT}/set_00438.ppm" "${least}" \
               > "${OUT}/log" 2>&1; then
            echo "ok    ${option}, ${name}"
        else
            echo "FAIL  ${option}, ${name}"
            cat "${OUT}/log"
            fail=1
        fi
    done <<OPTIONS
2.0  viewsize 80
2.0  brightness 0.2
2.0  contrast 1.4
1.0  chase_active 1
0.01 crosshair 1
0.5  dither_filter 1
0.05 d_mipscale 0
0.02 r_lerpmodels 1
0.01 r_lerpmove 1
0.05 r_phongshading 2
0.02 r_shadows 1
0.02 r_polysubdiv 2
20.0 r_fullbright 1
OPTIONS
    rm -f "${OUT}"/opt_* "${OUT}"/set_*
    CFG='playdemo demo1\n'
}
options "software"          ""
options "vulkan compute"    "" --vulkan --opt tyrquake_compute_rendering=enabled
options "vulkan rasteriser" "" --vulkan --opt tyrquake_renderer=vulkan
on_deko3d options "deko3d"  ""
on_metal options "metal"    ""
on_d3d9 options "d3d9"      ""
on_d3d11 options "d3d11"      ""
on_d3d12 options "d3d12"      ""
# (and with the compute renderer, whose frames are skipped too where the
# GPU has fallen behind)
dx12_compute() {
    options "d3d12 compute" "" "$@" --opt tyrquake_compute_rendering=enabled \
        --expect "direct3d12 compute"
    run "d3d12 compute, GPU behind" "HL_BUSY_FENCE=10" "$@" \
        --opt tyrquake_compute_rendering=enabled --expect "direct3d12 compute"
}
on_d3d12 dx12_compute
options "opengl core"       "" --glcore --opt tyrquake_renderer=opengl
options "opengl arb2"       "" --gl --opt tyrquake_renderer=opengl --opt tyrquake_gl_mode=arb2
options "opengl fixed"      "brightness contrast r_phongshading" --gl --opt tyrquake_renderer=opengl --opt tyrquake_gl_mode=fixed

# The view from under water ripples on them, by a copy of the picture.
ripple() {
    name="$1"; envs="$2"; shift 2
    for n in 0 1; do
        CFG="r_waterwarp $n\\nmap e1m4\\n${WAIT}god\\nnoclip\\nnotarget\\nsetpos 580 1332 700 5 90 0\\n"
        run "under water, r_waterwarp $n, ${name}" "${envs}" "$@" \
            --opt tyrquake_resolution=320x240 --frames 141 --near 4 --dump 140 --out "${OUT}/water$n"
    done
    run "under water, large, ${name}" "${envs}" "$@" \
        --opt tyrquake_resolution=640x480 --frames 141 --near 4 --dump 140 --out "${OUT}/water2"
    if python3 tools/ripple_check.py "${OUT}/water0_00140.ppm" "${OUT}/water1_00140.ppm" \
            "${OUT}/water2_00140.ppm" > "${OUT}/log" 2>&1; then
        echo "ok    the view ripples, ${name}"
    else
        echo "FAIL  the view ripples, ${name}"
        cat "${OUT}/log"
        fail=1
    fi
    rm -f "${OUT}"/water[012]_*
    CFG='playdemo demo1\n'
}
WAIT=$(i=0; while [ $i -lt 40 ]; do printf 'wait\\n'; i=$((i+1)); done)
ripple "vulkan rasteriser" "${SYNCVAL}" ${VK}
on_deko3d ripple "deko3d" ""
on_metal ripple "metal" ""
on_d3d9 ripple "d3d9" ""
on_d3d11 ripple "d3d11" ""
on_d3d12 ripple "d3d12" ""
ripple "opengl core"  "" --glcore --opt tyrquake_renderer=opengl
ripple "opengl arb2"  "" --gl --opt tyrquake_renderer=opengl --opt tyrquake_gl_mode=arb2
ripple "opengl fixed" "" --gl --opt tyrquake_renderer=opengl --opt tyrquake_gl_mode=fixed

W50=$(i=0; while [ $i -lt 50 ]; do printf 'wait\\n'; i=$((i+1)); done)
# A box of shells, whose texture has a white strip that no face shows on
# the other side of where they end: with the filter on, none of it is seen.
box() {             # <name> <environment> <arguments...>
    name="$1"; envs="$2"; shift 2
    CFG="scr_conspeed 9999\\ndither_filter 1\\nr_drawviewmodel 0\\nmap e1m3\\n${W10}noclip\\nsetpos 1660 -500 -120 40 180 0\\n"
    run "a box's edges, ${name}" "${envs}" --opt tyrquake_resolution=960x540 --frames 40 \
        --near 2 --dump 35 --out "${OUT}/box" "$@"
    if python3 -c "
import sys
d = open(sys.argv[1], 'rb').read().split(b'\\n', 3)[3]
row = lambda y: [d[(y * 960 + x) * 3:(y * 960 + x) * 3 + 3] for x in range(300, 560)]
white = sum(p[2] > 45 for y in range(345, 360) for p in row(y))
box = sum(p[0] > 60 for y in range(300, 345) for p in row(y))
print('%d white ones, %d of the box' % (white, box))
sys.exit(white > 0 or box < 1000)
" "${OUT}/box_00035.ppm" > "${OUT}/log" 2>&1; then
        echo "ok    a box's edges are its own, ${name}"
    else
        echo "FAIL  a box's edges are its own, ${name}"
        cat "${OUT}/log"
        fail=1
    fi
    rm -f "${OUT}"/box_*
    CFG='playdemo demo1\n'
}
box "vulkan rasteriser" "" ${VK}
on_deko3d box "deko3d" ""
on_metal box "metal" ""
on_d3d9 box "d3d9" ""
on_d3d11 box "d3d11" ""
on_d3d12 box "d3d12" ""
box "opengl core"  "" --glcore --opt tyrquake_renderer=opengl
box "opengl fixed" "" --gl --opt tyrquake_renderer=opengl --opt tyrquake_gl_mode=fixed

# The compute renderer's picture is the software renderer's: models, water
# and lava, the sky of the level a session starts with, a view from under
# water, Phong shading.  Two sums in single precision that round the other
# way are a few pixels.
same_as() {         # <name> <size, frames and which> <arguments...>
    what="$1"; seen="$2"; shift 2
    case "$*" in *--vulkan*) on=vulkan ;; *) on=direct3d12 ;; esac
    rm -f "${OUT}"/same_as_*
    run "${what}, ${on} compute" "" "$@" --opt tyrquake_compute_rendering=enabled \
        --expect "${on} compute" ${seen} --out "${OUT}/same_as"
    rm -f "${OUT}"/same_as_00000.ppm
    if python3 tools/frames_same.py "${OUT}/same_sw" "${OUT}/same_as" 12 \
           > "${OUT}/log" 2>&1; then
        echo "ok    ${what}, the same picture, ${on}"
    else
        echo "FAIL  ${what}, the same picture, ${on}"
        tail -5 "${OUT}/log"
        fail=1
    fi
}
same() {
    CFG="$2"
    SEEN="--opt tyrquake_resolution=${5:-320x240} --frames $3 --near 4 --dump $4"
    run "$1, software"       "" ${SEEN} --out "${OUT}/same_sw" --expect software
    rm -f "${OUT}"/same_sw_00000.ppm
    same_as "$1" "${SEEN}" --vulkan --validate
    on_d3d12 same_as "$1" "${SEEN}"
    rm -f "${OUT}"/same_*
    CFG='playdemo demo1\n'
}
same "demo1"       'playdemo demo1\n' 910 100,249,330,438,500,618,700,906
same "demo2"       'playdemo demo2\n' 910 100,231,330,402,528,708,906
same "demo3"       'playdemo demo3\n' 910 100,150,249,285,402,699,762,906
same "large"       'playdemo demo3\n' 440 249,330,438 1920x1080
same "dithered"    'dither_filter 1\nplaydemo demo3\n' 440 249,330,438 1280x960
same "models"      'r_shadows 1\nr_phongshading 1\nplaydemo demo1\n' 440 249,330,438 640x480
same "coloured"    'r_shadows 1\nr_coloredlight 1\nplaydemo demo1\n' 440 249,330,438 640x480
same "small view"  'viewsize 60\nplaydemo demo2\n' 710 330,528,708
same "sky"         'map start\n' 160 60,100,159
same "translucent" 'r_liquidblend 1\nr_lavaalpha 0.6\nplaydemo demo3\n' 300 150,285
same "Phong"       'r_phongshading 1\nplaydemo demo1\n' 450 200,438
same "shine"       'r_phongshading 2\nr_coloredlight 1\nplaydemo demo1\n' 450 200,249,438 640x480
same "large models" 'r_phongshading 2\nr_lightdither 1\nplaydemo demo3\n' 440 249,330,438 1920x1080
# A player who changes colours: what the GPU was given of him goes with them
same "a player's colours" "chase_active 1\nmap start\n${WAIT}color 4 4\n${WAIT}${WAIT}color 13 13\n" 200 60,75,90,105,120,150,199
same "under water" "r_waterwarp_scale 1\\nmap e1m4\\n${WAIT}god\\nnoclip\\nnotarget\\nsetpos 580 1332 700 5 90 0\\n" 160 100,130,159

run "vulkan rasteriser, GPU behind"     "HL_BUSY_FENCE=10" \
    ${VK} ${UP} --expect "vulkan rasteriser"
# Every frame of a demo; a GPU that has fallen behind; an index that stands
# still; and the picture Vulkan's rasteriser makes of three demos and a sky.
on_deko3d run "deko3d"                 "" --opt tyrquake_resolution=320x240
on_deko3d run "deko3d, GPU behind"     "HL_BUSY_FENCE=10" --opt tyrquake_resolution=320x240
on_deko3d run "deko3d, sync index held" "HL_STUCK_SYNC=1" --opt tyrquake_resolution=320x240
on_metal run "metal"                   "" --opt tyrquake_resolution=320x240
on_d3d9 run "d3d9"                     "" --opt tyrquake_resolution=320x240
DX_VERSIONS="2 1" on_d3d11 run "d3d11"                     "" --opt tyrquake_resolution=320x240
DX_VERSIONS="2 1" on_d3d12 run "d3d12"                     "" --opt tyrquake_resolution=320x240
on_metal run "metal, GPU behind"       "HL_BUSY_FENCE=10" --opt tyrquake_resolution=320x240
on_metal run "metal, sync index held"  "HL_STUCK_SYNC=1" --opt tyrquake_resolution=320x240
# A wall has its own texture, whatever was drawn from where it lies in memory
# before there was a level (the console's picture, here, or nothing)
CFG='playdemo demo1\n'
OWN="${VK} --opt tyrquake_resolution=320x240 --frames 250 --near 4"
run "vulkan, a level after nothing" "" ${OWN} --every 0 --dump 249 --out "${OUT}/own_a"
run "vulkan, a level after the console" "" ${OWN} --dump 0,249 --out "${OUT}/own_b"
if cmp -s "${OUT}/own_a_00249.ppm" "${OUT}/own_b_00249.ppm"; then
    echo "ok    vulkan, the walls are the same after both"
else
    echo "FAIL  vulkan, the walls are the same after both"
    fail=1
fi
as_vulkan() {
    CFG="$2"
    SEEN="--opt tyrquake_resolution=320x240 --frames $3 --near 4 --dump $4"
    run "$1, vulkan rasteriser" "" ${VK} ${SEEN} --out "${OUT}/dk_vk" --expect "vulkan rasteriser"
    on_deko3d run "$1, deko3d"  "" ${SEEN} --out "${OUT}/dk_dk"
    on_metal run "$1, metal"    "" ${SEEN} --out "${OUT}/dk_mtl"
    D3D9_MODELS=3 on_d3d9 run "$1, d3d9" "" ${SEEN} --out "${OUT}/dk_d93"
    D3D9_MODELS=2 on_d3d9 run "$1, d3d9" "" ${SEEN} --out "${OUT}/dk_d92"
    on_d3d11 run "$1, d3d11"    "" ${SEEN} --out "${OUT}/dk_d11"
    on_d3d12 run "$1, d3d12"    "" ${SEEN} --out "${OUT}/dk_d12"
    rm -f "${OUT}"/dk_*_00000.ppm
    for other in ${CORE_DEKO3D:+dk:deko3d} ${CORE_METAL:+mtl:Metal} \
                 ${CORE_D3D9:+d93:D3D9 d92:D3D9-SM2} \
                 ${CORE_D3D11:+d11:D3D11} ${CORE_D3D12:+d12:D3D12}; do
        for f in "${OUT}"/dk_vk_*.ppm; do
            n="${f#"${OUT}"/dk_vk_}"
            if python3 tools/frames_near.py "$f" "${OUT}/dk_${other%%:*}_$n" 0.2 > "${OUT}/log" 2>&1; then
                echo "ok    $1, ${other#*:}'s picture is Vulkan's, frame ${n%.ppm}"
            else
                echo "FAIL  $1, ${other#*:}'s picture is Vulkan's, frame ${n%.ppm}"
                tail -5 "${OUT}/log"
                fail=1
            fi
        done
    done
    rm -f "${OUT}"/dk_*
    CFG='playdemo demo1\n'
}
if [ -n "${CORE_DEKO3D:-}${CORE_METAL:-}${CORE_D3D9:-}${CORE_D3D11:-}${CORE_D3D12:-}" ]; then
    as_vulkan "demo1"       'playdemo demo1\n' 910 100,249,330,438,500,618,700,906
    as_vulkan "demo2"       'playdemo demo2\n' 910 100,231,330,402,528,708,906
    as_vulkan "demo3"       'playdemo demo3\n' 910 100,150,249,285,402,699,762,906
    as_vulkan "sky"         'map start\n' 160 60,100,159
    as_vulkan "translucent" 'r_liquidblend 1\nr_lavaalpha 0.6\nplaydemo demo3\n' 300 150,285
fi
# Fixed function has the sky on a dome, and it is the shaders'
CFG='map start\n+lookup\n'
run "opengl, fixed function" "" --gl --opt tyrquake_renderer=opengl --opt tyrquake_gl_mode=fixed \
    --opt tyrquake_resolution=320x240 --frames 160 --near 4 --dump 60,159 --out "${OUT}/dome_f"
run "vulkan rasteriser, the sky" "" ${VK} \
    --opt tyrquake_resolution=320x240 --frames 160 --near 4 --dump 60,159 --out "${OUT}/dome_v"
for n in 00060 00159; do
    if python3 tools/frames_near.py "${OUT}/dome_v_${n}.ppm" "${OUT}/dome_f_${n}.ppm" 0.2 > "${OUT}/log" 2>&1; then
        echo "ok    fixed function's sky is Vulkan's, frame ${n}"
    else
        echo "FAIL  fixed function's sky is Vulkan's, frame ${n}"
        tail -5 "${OUT}/log"
        fail=1
    fi
done
rm -f "${OUT}"/dome_*
CFG='playdemo demo1\n'
run "opengl, core profile"              "" --glcore --opt tyrquake_renderer=opengl \
    --expect opengl
run "opengl, compatibility profile"     "" --gl --opt tyrquake_renderer=opengl \
    --expect opengl

# Models blended, lit and flattened by the GPU against the same done on
# the CPU, in every kind of shader there is a driver for; the second of
# the frames has a grenade going off, whose light and particles are the
# GPU's too.
poses() {
    label="$1"; shift
    for c in "${CORE_CPUPOSES}" "${CORE}"; do
        rm -rf "${OUT}/save"
        printf 'r_shadows 1\nplaydemo demo1\n' > "${DATA}/id1/autoexec.cfg"
        out="${OUT}/poses_gpu"
        [ "${c}" = "${CORE}" ] || out="${OUT}/poses_cpu"
        "${HL}" "${c}" "${DATA}/id1/pak0.pak" --quiet --save "${OUT}/save" \
            --opt tyrquake_resolution=640x480 --frames 301 --near 4 --dump 220,300 \
            --out "${out}" "$@" > "${OUT}/log" 2>&1
    done
    for f in 00220 00300; do
        kind=shade
        [ ${f} = 00220 ] || kind=light
        if python3 tools/be_compare.py ${kind} "${OUT}/poses_cpu_${f}.ppm" \
               "${OUT}/poses_gpu_${f}.ppm" > "${OUT}/log" 2>&1; then
            echo "ok    models and lights on the GPU as on the CPU, ${label}, frame ${f}"
        else
            echo "FAIL  models and lights on the GPU as on the CPU, ${label}, frame ${f}"
            tail -n 3 "${OUT}/log"
            fail=1
        fi
    done
}
if [ -n "${CORE_CPUPOSES:-}" ]; then
    poses "vulkan"      ${VK}
    poses "opengl core" --glcore --opt tyrquake_renderer=opengl
    poses "opengl arb2" --gl --opt tyrquake_renderer=opengl --opt tyrquake_gl_mode=arb2
fi


# The motion vectors must say where a thing was: zombies knocked about and
# the sparks of a grenade, seen by a player who stands still.
MOVING="${UP} ${VK} --opt tyrquake_resolution=640x480 --frames 311 --near 12"
run "motion, the picture"               "" ${MOVING} --dump 304,305,309,310 --out "${OUT}/seen"
# (the test frontend copies the vectors out of an image that is not made
# for it, which the validation layer remarks on)
rm -rf "${OUT}/save"
printf 'playdemo demo1\n' > "${DATA}/id1/autoexec.cfg"
HL_SHOW_MOTION=8 HL_SHOW_MOTION_RAW=1 "${HL}" "${CORE}" "${DATA}/id1/pak0.pak" --quiet \
    --save "${OUT}/save" ${MOVING} --dump 305,310 --out "${OUT}/moved" > /dev/null 2>&1
for f in 305 310; do
    if python3 tools/motion_check.py "${OUT}/seen_00$((f-1)).ppm" "${OUT}/seen_00${f}.ppm" \
           "${OUT}/moved_00${f}.mv" > "${OUT}/log" 2>&1; then
        echo "ok    motion, where things were, frame ${f}"
    else
        echo "FAIL  motion, where things were, frame ${f}"
        cat "${OUT}/log"
        fail=1
    fi
done

# The compute renderer's are the rasteriser's, of a demo whose camera moves.
motion_same() {     # <what> <frames> <the rasteriser's> <the compute renderer's>
    for f in $2; do
        python3 tools/motion_same.py "$4_00${f}.mv" "$3_00${f}.mv" 640 > "${OUT}/log" 2>&1
        if [ $? -eq 0 ]; then
            echo "ok    motion, as the rasteriser has it, $1, frame ${f}"
        else
            echo "FAIL  motion, as the rasteriser has it, $1, frame ${f}"
            cat "${OUT}/log"
            fail=1
        fi
    done
}
for how in disabled enabled; do
    rm -rf "${OUT}/save"
    HL_SHOW_MOTION=8 HL_SHOW_MOTION_RAW=1 "${HL}" "${CORE}" "${DATA}/id1/pak0.pak" --quiet \
        --save "${OUT}/save" ${UP} ${VK} --opt tyrquake_resolution=640x480 \
        --opt tyrquake_compute_rendering=${how} --frames 401 --near 2 --dump 150,220,400 \
        --out "${OUT}/way_${how}" > /dev/null 2>&1
done
motion_same vulkan "150 220 400" "${OUT}/way_disabled" "${OUT}/way_enabled"
rm -f "${OUT}"/way_*
# And where the zombies' arms and the sparks were, which few pixels are of.
for raw in "" 1; do
    rm -rf "${OUT}/save"
    env ${raw:+HL_SHOW_MOTION=8 HL_SHOW_MOTION_RAW=1} "${HL}" "${CORE}" "${DATA}/id1/pak0.pak" \
        --quiet --save "${OUT}/save" ${MOVING} --opt tyrquake_compute_rendering=enabled \
        --dump 304,305,309,310 --out "${OUT}/arms${raw}" > /dev/null 2>&1
done
for f in 305 310; do
    if python3 tools/motion_check.py "${OUT}/arms_00$((f-1)).ppm" "${OUT}/arms_00${f}.ppm" \
           "${OUT}/arms1_00${f}.mv" 3000 > "${OUT}/log" 2>&1; then
        echo "ok    motion, where things were, compute, frame ${f}"
    else
        echo "FAIL  motion, where things were, compute, frame ${f}"
        cat "${OUT}/log"
        fail=1
    fi
done
rm -f "${OUT}"/arms*
# An upscaler makes more of the textures than the picture has pixels for, and
# asks for them to be as sharp as that.
CFG_IS="${CFG}"
CFG="scr_conspeed 9999\nr_fullbright 1\nr_drawviewmodel 0\nmap e1m1\n${W10}${W10}${W10}${W10}noclip\nnotarget\nsetpos 480 -200 118 5 70 0\n"
for how in disabled enabled; do
    for bias in 0 -2; do
        run "sharper textures, compute ${how}, bias ${bias}" "HL_UPSCALE_BIAS=${bias}" ${VK} \
            --upscale 320x240 --opt tyrquake_resolution=320x240 \
            --opt tyrquake_compute_rendering=${how} --frames 117 \
            --dump 100,101,102,103 --out "${OUT}/sharp${bias}"
    done
    if python3 - "${OUT}/sharp0" "${OUT}/sharp-2" > "${OUT}/log" 2>&1 <<'EOF'
import sys
def detail(name):
    d = 0
    for f in range(100, 104):
        p = open("%s_%05d.ppm" % (name, f), "rb").read()[-320 * 240 * 3:]
        d += sum(abs(p[i] - p[i + 3]) for i in range(0, 320 * 200 * 3, 3) if i % 960 < 950)
    return d
was, now = detail(sys.argv[1]), detail(sys.argv[2])
print("detail %d, and %d where it is asked for" % (was, now))
sys.exit(not now > was * 1.01)
EOF
    then
        echo "ok    sharper textures for the upscaler, compute ${how}"
    else
        echo "FAIL  sharper textures for the upscaler, compute ${how}"
        cat "${OUT}/log"
        fail=1
    fi
    rm -f "${OUT}"/sharp*
done
CFG="${CFG_IS}"

# The same of Direct3D 12, whose upscaler is another; and its sizes.
dx12_motion() {
    # (each level's textures go while a frame in flight still reads them)
    CFG="map e1m1\n${W10}${W10}map e1m2\n${W10}${W10}map e1m3\n${W10}${W10}map e1m1\n${W10}${W10}playdemo demo1\n"
    run "d3d12, level after level" "" "$@"
    CFG='playdemo demo1\n'
    run "d3d12, upscaler switched" "HL_UPSCALE_TOGGLE=7" ${UP} "$@"
    run "d3d12, upscaler resized" "HL_UPSCALE_RESIZE=1" ${UP} "$@"
    CFG='playdemo demo1\n'
    run "motion, d3d12" "HL_SHOW_MOTION_RAW=1" ${UP} --opt tyrquake_resolution=640x480 \
        --frames 311 --near 12 --dump 304,305,309,310 --out "${OUT}/dx" "$@"
    for f in 305 310; do
        python3 tools/motion_check.py "${OUT}/dx_00$((f-1)).ppm" "${OUT}/dx_00${f}.ppm" \
            "${OUT}/dx_00${f}.mv" > "${OUT}/log" 2>&1
        if [ $? -eq 0 ]; then
            echo "ok    motion, where things were, d3d12, frame ${f}"
        else
            echo "FAIL  motion, where things were, d3d12, frame ${f}"
            cat "${OUT}/log"
            fail=1
        fi
    done
    rm -f "${OUT}"/dx_*
    for how in disabled enabled; do
        rm -rf "${OUT}/save"
        want="direct3d12"
        [ ${how} = enabled ] && want="direct3d12 compute"
        run "motion, d3d12, compute ${how}" "HL_SHOW_MOTION_RAW=1" ${UP} "$@" \
            --opt tyrquake_resolution=640x480 --opt tyrquake_compute_rendering=${how} \
            --frames 401 --near 2 --dump 150,220,400 --out "${OUT}/way_${how}" --expect "${want}"
    done
    motion_same d3d12 "150 220 400" "${OUT}/way_disabled" "${OUT}/way_enabled"
    rm -f "${OUT}"/way_*
}
on_d3d12 dx12_motion

# A light that flickers (e1m1, style 10), filmed from one place by the
# software renderer and by the rasteriser: the lightmaps must be rebuilt
# on the same frames in both.
CFG="map e1m1\n${W10}${W10}${W10}${W10}${W10}${W10}god\nnoclip\nnotarget\nsetpos 480 256 118 90 0 0\n"
LIT=$(i=90; while [ $i -le 150 ]; do printf '%s,' $i; i=$((i+2)); done)
rm -f "${OUT}"/lit_sw_*.ppm "${OUT}"/lit_vk_*.ppm
run "flickering light, software"        "" --out "${OUT}/lit_sw" \
    --dump "${LIT%,}" --near 1 --frames 152 --expect software
run "flickering light, vulkan rasteriser" "" ${VK} --out "${OUT}/lit_vk" \
    --dump "${LIT%,}" --near 1 --frames 152 --expect "vulkan rasteriser"
if python3 tools/lit_compare.py "${OUT}/lit_sw" "${OUT}/lit_vk" > "${OUT}/log" 2>&1; then
    echo "ok    flickering light, the same frames lit in both"
else
    echo "FAIL  flickering light, the same frames lit in both"
    cat "${OUT}/log"
    fail=1
fi
CFG='playdemo demo1\n'

# A Half-Life level (BSP version 30): e1m1 made into one, textures with
# palettes of their own, half of them in a WAD3 archive, a door with holes
# in it (tools/halflife_level.py), drawn as the same level in Quake's own
# format is, by every renderer; and the core started with the level's file.
half_run() {        # <quake|hl> <content> <name> <commands> <arguments...>
    side="$1"; content="$2"; name="$3"; cmds="$4"; shift 4
    rm -rf "${OUT}/save"
    printf '%b' "${cmds}" > "${OUT}/half/${side}/id1/autoexec.cfg"
    "${HL}" "${CORE}" "${OUT}/half/${side}/${content}" --quiet --save "${OUT}/save" \
        --opt tyrquake_resolution=320x240 --out "${OUT}/half/${name}" "$@" \
        > "${OUT}/log" 2>&1
}
rm -rf "${OUT}/half"
python3 tools/halflife_level.py "${DATA}/id1/pak0.pak" "${OUT}/half" > "${OUT}/log" 2>&1
n=0
for at in "370 560 60 0 180 0" "300 1250 -120 -25 200 0" "950 530 -200 60 0 0"; do
    n=$((n+1))
    for light in 0 1; do
        # (coloured light has no picture of its own but where the door is)
        [ ${light}${n} -gt 11 ] && continue
        LOOK="r_coloredlight ${light}\nr_hl_light 0\nr_drawviewmodel 0\nmap hltest\n${W10}${W10}${W10}god\nnoclip\nsetpos ${at}\n"
        for how in "software" "vulkan rasteriser" "vulkan compute" "opengl"; do
            case "${how}" in
                software) args="--opt tyrquake_renderer=software" ;;
                "vulkan rasteriser") args="${VK}" ;;
                "vulkan compute") args="${VK} --opt tyrquake_compute_rendering=enabled" ;;
                opengl) args="--gl --opt tyrquake_renderer=opengl" ;;
            esac
            args="${args} --frames 71 --near 2 --dump 70"
            rm -f "${OUT}/half/a_"* "${OUT}/half/b_"*
            if half_run quake id1/pak0.pak a "${LOOK}" ${args} \
               && half_run hl valve/pak0.pak b "${LOOK}" ${args} --expect "${how}" \
               && python3 tools/frames_same.py "${OUT}/half/a" "${OUT}/half/b" > "${OUT}/log" 2>&1; then
                same=0
            else
                same=1
            fi
            # and the two that draw the same pixels do so through the holes
            case "${how}" in
                software) cp "${OUT}/half/b_00070.ppm" "${OUT}/half/sw_00070.ppm" ;;
                "vulkan compute")
                    [ ${same} = 0 ] && { python3 tools/frames_same.py "${OUT}/half/sw" \
                        "${OUT}/half/b" > "${OUT}/log" 2>&1 || same=1; } ;;
            esac
            if [ ${same} = 0 ]; then
                echo "ok    half-life level, view ${n}, light ${light}, ${how}"
            else
                echo "FAIL  half-life level, view ${n}, light ${light}, ${how}"
                tail -n 5 "${OUT}/log"
                fail=1
            fi
        done
    done
done
# What of an entity is in the very plane of a wall is behind it or before it as
# in software, here behind; and translucent water is over what lies on it.
in_plane() {         # <name> <arguments...>
    what="$1"; shift
    args="--frames 61 --near 2 --dump 60"
    same=1
    half_run quake id1/pak0.pak plane "r_drawviewmodel 0\nmap hltest\n${W10}${W10}${W10}god\nnoclip\nsetpos 480 -240 90 0 180 0\n" ${args} --expect "${what%%,*}" "$@" \
        && { [ "${what}" != software ] || cp "${OUT}/half/plane_00060.ppm" "${OUT}/half/plane.ppm"; } \
        && python3 tools/frames_near.py "${OUT}/half/plane.ppm" "${OUT}/half/plane_00060.ppm" 2 24 120,60,80,120 > "${OUT}/log" 2>&1 \
        && same=0
    if [ ${same} = 0 ] && [ "${what}" != software ]; then
        half_run quake id1/pak0.pak plane "r_drawviewmodel 0\nr_liquidblend 1\nr_wateralpha 0.5\nr_waterwarp 0\nmap hltest\n${W10}${W10}${W10}god\nnoclip\nsetpos 30 1210 -360 -40 0 0\n" ${args} --expect "${what%%,*}" "$@" \
            && python3 tools/told_check.py whole "${OUT}/half/plane_00060.ppm" > "${OUT}/log" 2>&1 || same=1
    fi
    if [ ${same} = 0 ]; then echo "ok    what is in the plane of a wall, ${what}"
    else echo "FAIL  what is in the plane of a wall, ${what}"; tail -n 5 "${OUT}/log"; fail=1; fi
}
in_plane software            --opt tyrquake_renderer=software
in_plane "vulkan rasteriser" ${VK}
in_plane "opengl, core"      --glcore --opt tyrquake_renderer=opengl
in_plane "opengl, fixed"     --gl --opt tyrquake_renderer=opengl --opt tyrquake_gl_mode=fixed
if half_run hl valve/maps/hltest.bsp walk "+forward\n" --frames 200 --dump 60,190 --state-check 20 \
   && ! cmp -s "${OUT}/half/walk_00060.ppm" "${OUT}/half/walk_00190.ppm" \
   && [ -s "${OUT}/half/walk_00190.ppm" ]; then
    echo "ok    half-life level, started from its file"
else
    echo "FAIL  half-life level, started from its file"
    tail -n 5 "${OUT}/log"
    fail=1
fi

# A game of Half-Life's: a small library of our own (tools/halflife_game.c,
# built for 32 bit Windows as theirs is) with a pack and two levels, from
# the directory it is installed in, from a disc that has it in the open and
# from one that has it in a setup program (tools/halflife_disc.py).  The
# library's sums must come out as this machine has them; its things are
# spawned, think, are touched, lead to the next level and come back with a
# saved game; and all three ways draw the same.
hl_run() {          # <core> <content> <name> <commands> <arguments...>
    core="$1"; content="$2"; name="$3"; cmds="$4"; shift 4
    [ -n "${KEEP_SAVE:-}" ] || rm -rf "${OUT}/save"
    mkdir -p "${OUT}/save/${GAME_DIR:-valve}"
    printf '%b' "${cmds}" > "${OUT}/save/${GAME_DIR:-valve}/autoexec.cfg"
    "${HL}" "${core}" "${OUT}/play/${content}" --quiet --save "${OUT}/save" \
        --opt "tyrquake_resolution=${SIZE:-320x240}" --out "${OUT}/play/${name}" "$@" \
        > "${OUT}/log" 2>&1
}
hl_ok() {           # <status> <what>
    if [ "$1" -eq 0 ]; then
        echo "ok    half-life game, $2"
    else
        echo "FAIL  half-life game, $2"
        grep -a TEST "${OUT}/log" | tail -n 30
        tail -n 5 "${OUT}/log"
        fail=1
    fi
}
rm -rf "${OUT}/play"
mkdir -p "${OUT}/play"
SUMS=$(sh tools/halflife_game.sh "${OUT}/play/hl.dll" 2> "${OUT}/log")
[ -n "${SUMS}" ] && python3 tools/halflife_disc.py "${OUT}/play/hl.dll" \
    "${OUT}/half" "${OUT}/play" > "${OUT}/log" 2>&1
hl_ok $? "the library and its discs are built"
SCENE="r_drawviewmodel 0\nmap hltest1\n"
for from in installed/valve/pak0.pak open.iso disc.iso; do
    name=$(echo "${from}" | cut -c1-4)
    hl_run "${CORE}" "${from}" "${name}" "${SCENE}" --frames 151 --near 2 --dump 80,150 \
        && ! cmp -s "${OUT}/play/${name}_00080.ppm" "${OUT}/play/${name}_00150.ppm" \
        && python3 tools/frames_same.py "${OUT}/play/inst" "${OUT}/play/${name}" > "${OUT}/log" 2>&1
    hl_ok $? "from ${from}"
done
# A file of the game's directory beside the disc goes before the disc's
mkdir -p "${OUT}/play/beside/valve"
cp "${OUT}/play/disc.iso" "${OUT}/play/beside/disc.iso"
printf 'game "x"\nstartmap "hltest2"\ngamedll "dlls/none.dll"\n' > "${OUT}/play/beside/valve/liblist.gam"
hl_run "${CORE}" beside/disc.iso over "${SCENE}" --frames 151 --near 2 --dump 80 \
    && ! cmp -s "${OUT}/play/inst_00080.ppm" "${OUT}/play/over_00080.ppm"
hl_ok $? "a file beside the disc goes before the disc's"
rm -rf "${OUT}/play/beside"
if [ -n "${CORE_NOSOCK:-}" ]; then
    W100=$(i=0; while [ $i -lt 100 ]; do printf 'wait\\n'; i=$((i+1)); done)
    hl_run "${CORE_NOSOCK}" disc.iso said \
        "developer 1\nmap hltest1\n${W100}save t1\n${W100}load t1\n" --frames 260
    status=$?
    [ "$(grep -c "TEST sums ${SUMS}" "${OUT}/log")" = 3 ] || status=1
    for line in "TEST curves 0" "TEST bodies 3" "TEST words one -2 3.250 4 5a" \
                'TEST spawn test_clock "hltest2" at 10 -20 30' \
                "TEST settled in 2, told 0" "TEST stands on 0" \
                "TEST rules 0$" "TEST later 0$" \
                "TEST thought 3 on hltest1" "TEST touched by the player" \
                "TEST player back with 77, moved 0 0 8" "TEST thought 3 on hltest2" \
                "TEST global 1" "TEST player back with 77, moved 0 0 0" "TEST clock back with"; do
        grep -q -- "${line}" "${OUT}/log" || { echo "missing: ${line}"; status=1; }
    done
    hl_ok ${status} "its sums, its levels, a saved game"
    # The names of files in capitals, with "//" and "\\", and one there is not
    grep -q "models/none.mdl is missing" "${OUT}/log" \
        && ! grep -i "test.mdl is missing\|load sound.*test.wav" "${OUT}/log"
    hl_ok $? "files by the names that levels have for them"
    # (with him the game looks for others by what they have back)
    [ "$(grep "TEST clock back\|TEST player back" "${OUT}/log" | tail -n 2 | cut -c1-10 | tr '\n' ' ')" = "TEST clock TEST playe " ]
    hl_ok $? "a player is brought back after everything else"
    # and that one in a core that has just been started
    cp "${OUT}/save/valve/t1.sav" "${OUT}/play/t1.sav" 2> /dev/null
    KEEP_SAVE=1
    hl_run "${CORE_NOSOCK}" open.iso said "developer 1\nload t1\n" --frames 60 \
        && grep -q "TEST player back with 77" "${OUT}/log" \
        && grep -q "TEST thought .* on hltest2" "${OUT}/log"
    hl_ok $? "a saved game in a new core"
    KEEP_SAVE=""
    # One who died asks for his last saved game all the time: once is enough
    # (and where he starts is a way to the next level)
    hl_run "${CORE_NOSOCK}" open.iso said \
        "developer 1\nmap hltest1\n${W10}${W10}${W10}${W10}test_reload\n${W100}" --frames 300 \
        && [ "$(grep -c "TEST spawn test_clock" "${OUT}/log")" -le 3 ]
    hl_ok $? "a level begins again once"
fi
# The ways through a level that came without them, which the library makes in
# one think of 8 million steps: over many frames, with nothing to be saved
# until then; kept for the next time; gone on with from a state that was taken
# in the middle, and that over another level; and all of it the same.
WAYS=$(python3 -c "
a, c, n, x, m = 1103515245, 12345, 8000000, 1, 1 << 32
while n:
    if n & 1: x = (a * x + c) % m
    a, c, n = a * a % m, c * (a + 1) % m, n >> 1
print('%08x' % x)")
WAYS_MADE="developer 1\nmap hltest1\n${W50}test_paths\n"
ways_kept() {       # the file's last word is what they come to
    [ "$(tail -c 4 "${OUT}/save/valve/maps/graphs/hltest1.paths" | od -An -tx4 | tr -d ' ')" = "${WAYS}" ]
}
if [ -n "${CORE_NOSOCK:-}" ]; then
    hl_run "${CORE_NOSOCK}" open.iso ways "${WAYS_MADE}${W10}save t4\n${W50}test_paths\n" --frames 160 \
        && grep -q "TEST paths made ${WAYS} " "${OUT}/log" \
        && grep -q "Can't save now" "${OUT}/log" \
        && grep -q "TEST paths kept 8 ${WAYS}" "${OUT}/log" && ways_kept
    hl_ok $? "a level's paths, made over many frames"
fi
hl_run "${CORE}" open.iso ways "${WAYS_MADE}" --frames 66 --save-state "65:${OUT}/play/ways.st" \
    && [ ! -e "${OUT}/save/valve/maps/graphs/hltest1.paths" ]
hl_ok $? "a state in the middle of a level's paths"
for map in hltest1 hltest2 hltest3; do
    hl_run "${CORE}" open.iso ways "map ${map}\n" --frames 100 \
        --load-state "30:${OUT}/play/ways.st" \
        && grep -q "state loaded: yes" "${OUT}/log" && ways_kept
    hl_ok $? "the paths gone on with over ${map}"
done
# A level asks for a saved game, and the end of the story leads to the menu
hl_run "${CORE}" open.iso auto "map hltest1\n${W10}test_autosave\n" --frames 40 \
    && [ -s "${OUT}/save/valve/autosave.sav" ]
hl_ok $? "a level's own saved game"
hl_run "${CORE}" open.iso auto "map hltest1\n${W10}test_lost\n" --frames 40 \
    && [ ! -e "${OUT}/save/valve/autosave.sav" ]
hl_ok $? "but none of a player who is lost"
# One made while a scene is seen through a camera goes on with it
HERE="r_drawviewmodel 0\nmap hltest2\n"
hl_run "${CORE}" open.iso look0 "${HERE}${W10}\n" --frames 100 --near 2 --dump 99 \
    && hl_run "${CORE}" open.iso look1 "${HERE}${W10}test_look\n" --frames 100 --near 2 --dump 99 \
    && hl_run "${CORE}" open.iso look2 "${HERE}${W10}test_look\n${W10}save t1\n${W10}load t1\n" \
        --frames 100 --near 2 --dump 99 \
    && [ -s "${OUT}/save/valve/t1.sav" ] \
    && ! python3 tools/frames_same.py "${OUT}/play/look0" "${OUT}/play/look1" 20000 > "${OUT}/log" 2>&1 \
    && python3 tools/frames_same.py "${OUT}/play/look1" "${OUT}/play/look2" 20000 > "${OUT}/log" 2>&1
hl_ok $? "a saved game in a scene"
hl_run "${CORE}" open.iso end0 "map hltest1\n${W10}test_end\n" --frames 80 --dump 79 \
    && hl_run "${CORE}" open.iso end1 "map hltest1\n${W10}disconnect\nmenu_main\n" --frames 80 --dump 79 \
    && hl_run "${CORE}" open.iso end2 "map hltest1\n${W10}disconnect\n" --frames 80 --dump 79 \
    && cmp "${OUT}/play/end0_00079.ppm" "${OUT}/play/end1_00079.ppm" >> "${OUT}/log" 2>&1 \
    && ! cmp -s "${OUT}/play/end0_00079.ppm" "${OUT}/play/end2_00079.ppm"
hl_ok $? "its end leads to the menu"
# Lights at the very eye, whose corners rounding puts beside the picture
status=0
for yaw in 0 20 160 250 340; do
    hl_run "${CORE}" open.iso glow \
        "map hltest2\n${W10}${W10}${W10}noclip\nsetpos 1280 2496 -216 0 ${yaw} 0\n${W10}test_glow\n" \
        --frames 90 || status=1
done
hl_ok ${status} "lights at the eye"
# A level whose colours are none of Quake's has a palette of its own where
# there is one for the picture: it is as on the GPU, which has them all.  And
# a variable of ours is heard while the game's library is asked for the rest.
SCENE="scr_conspeed 9999\nr_drawviewmodel 0\nmap hltest4\n"
hl_run "${CORE}" open.iso pale_gl "${SCENE}" --frames 151 --near 2 --dump 140 \
        --expect opengl --glcore --opt tyrquake_renderer=opengl
hl_ok $? "colours of its own, opengl"
for how in software "vulkan compute"; do
    if [ "${how}" = software ]; then set --; else set -- ${VK} --opt tyrquake_compute_rendering=enabled; fi
    hl_run "${CORE}" open.iso pale_sw "${SCENE}" --frames 151 --near 2 --dump 140 --expect "${how}" "$@"
    status=$?
    python3 -c "
import sys
a, b = (open(p, 'rb').read().split(b'\\n', 3)[3] for p in sys.argv[1:])
off = sum(abs(p - q) for p, q in zip(a, b)) / len(a)
print('%.2f off' % off)
sys.exit(not off < 5)
" "${OUT}/play/pale_gl_00140.ppm" "${OUT}/play/pale_sw_00140.ppm" >> "${OUT}/log" 2>&1 || status=1
    hl_ok ${status} "colours of its own, ${how}"
done
hl_run "${CORE}" open.iso heard "${SCENE}${W10}r_fullbright 1\n" --frames 151 --near 2 --dump 140 \
    --opt tyrquake_renderer=software \
    && ! cmp -s "${OUT}/play/pale_sw_00140.ppm" "${OUT}/play/heard_00140.ppm"
hl_ok $? "a variable of ours in the middle of a level"
# The model on its bones, with holes in its skin, and a grate that is seen
# through: the same in every renderer.
SCENE="r_drawviewmodel 0\nmap hltest2\n"
hl_run "${CORE}" open.iso sw "${SCENE}" --frames 151 --near 2 --dump 150 \
    --opt tyrquake_renderer=software
hl_ok $? "drawn by software"
W100=$(i=0; while [ $i -lt 100 ]; do printf 'wait\\n'; i=$((i+1)); done)
W60=$(i=0; while [ $i -lt 60 ]; do printf 'wait\\n'; i=$((i+1)); done)
hl_near() {
    what="$1"; shift
    hl_run "${CORE}" open.iso hw "${SCENE}" --frames 151 --near 2 --dump 150 \
        --expect "${what%%,*}" "$@" \
        && python3 tools/frames_near.py "${OUT}/play/sw_00150.ppm" "${OUT}/play/hw_00150.ppm" \
            1.5 > "${OUT}/log" 2>&1
    hl_ok $? "drawn by ${what}"
}
hl_near "vulkan rasteriser" ${VK}
hl_near "vulkan compute"    ${VK} --opt tyrquake_compute_rendering=enabled
hl_near "opengl, core"      --glcore --opt tyrquake_renderer=opengl
hl_near "opengl, arb2"      --gl --opt tyrquake_renderer=opengl --opt tyrquake_gl_mode=arb2
hl_near "opengl, fixed"     --gl --opt tyrquake_renderer=opengl --opt tyrquake_gl_mode=fixed
# A light that moves is no brighter than the texture either: the game's curve
# bends the sum of all light; and what is left on the wall is in it as well
LAMP="${SCENE}${W100}test_mark\ntest_lit 27\n"
hl_run "${CORE}" open.iso shone_sw "${LAMP}" --frames 111 --near 2 --dump 110 \
    --opt tyrquake_renderer=software
hl_ok $? "a light that moves"
hl_shone() {
    what="$1"; shift
    hl_run "${CORE}" open.iso shone "${LAMP}" --frames 111 --near 2 --dump 110 \
        --expect "${what%%,*}" "$@" \
        && python3 tools/frames_near.py "${OUT}/play/shone_sw_00110.ppm" \
            "${OUT}/play/shone_00110.ppm" 3 > "${OUT}/log" 2>&1
    hl_ok $? "a light that moves, ${what}"
}
hl_shone "vulkan rasteriser" ${VK}
hl_shone "opengl, core"      --glcore --opt tyrquake_renderer=opengl
hl_shone "opengl, fixed"     --gl --opt tyrquake_renderer=opengl --opt tyrquake_gl_mode=fixed
on_metal hl_shone "metal"
on_d3d9 hl_shone "d3d9"
on_d3d11 hl_shone "d3d11"
on_d3d12 hl_shone "d3d12"
# Two more that are to be as in software: what is left on a wall is before it
# from however near, and a light's colour is on the models too
hl_alike() {        # <name> <commands> <frame> <percent> <off> <box>
    title="$1"; told="$2"; at="$3"; most="$4"; off="$5"; box="$6"
    hl_run "${CORE}" open.iso alike_sw "${told}" --frames $((at + 1)) --near 2 --dump "${at}" \
        --opt tyrquake_renderer=software
    hl_ok $? "${title}"
    alike() {
        what="$1"; shift
        hl_run "${CORE}" open.iso alike "${told}" --frames $((at + 1)) --near 2 --dump "${at}" \
            --expect "${what%%,*}" "$@" \
            && python3 tools/frames_near.py "${OUT}/play/alike_sw_$(printf %05d "${at}").ppm" \
                "${OUT}/play/alike_$(printf %05d "${at}").ppm" "${most}" "${off}" "${box}" > "${OUT}/log" 2>&1
        hl_ok $? "${title}, ${what}"
    }
    alike "vulkan rasteriser" ${VK}
    alike "opengl, core"      --glcore --opt tyrquake_renderer=opengl
    alike "opengl, fixed"     --gl --opt tyrquake_renderer=opengl --opt tyrquake_gl_mode=fixed
    on_metal alike "metal"
    on_d3d9 alike "d3d9"
    on_d3d11 alike "d3d11"
    on_d3d12 alike "d3d12"
}
hl_alike "a mark from near" \
    "scr_conspeed 9999\n${SCENE}${W60}test_mark\nwait\nwait\nnoclip\nsetpos 485 -226 155 0 40 0\n" \
    80 3 48 0,0,320,240
hl_alike "a model about the eye" \
    "scr_conspeed 9999\\n${SCENE}${W60}noclip\\nsetpos 480 -230 80 0 45 0\\n" 80 5 48 120,12,200,38
hl_alike "a sign in the plane of a wall" \
    "scr_conspeed 9999\\n${SCENE}${W60}god\\nnoclip\\ntest_sign\\nsetpos 430 -200 120 30 200 0\\n" 90 4 24 81,130,25,60
hl_alike "a mark on a grating" \
    "scr_conspeed 9999\\n${SCENE}${W60}test_pane 0 4 *1\\n" 80 3 24 110,60,100,40
hl_alike "a coloured light on models" "scr_conspeed 9999\nr_coloredlight 1\n${SCENE}${W100}test_lit 28\n" \
    110 12 48 137,95,46,90
# A door that is turned is in the part of the level it reaches into, and not
# in that where it would be if it were not; and what is left on one that is
# seen through hides what is behind
for pane in "90 0" "0 2"; do
    if [ "${pane}" = "90 0" ]; then off=24; else off=48; fi     # (it is dark there)
    hl_run "${CORE}" open.iso pane_sw "${SCENE}${W100}test_pane ${pane}\n" --frames 131 --near 2 \
        --dump 130 --opt tyrquake_renderer=software
    hl_ok $? "a door, ${pane}"
    hl_pane() {
        what="$1"; shift
        hl_run "${CORE}" open.iso pane "${SCENE}${W100}test_pane ${pane}\n" --frames 131 --near 2 \
            --dump 130 --expect "${what%%,*}" "$@" \
            && python3 tools/frames_near.py "${OUT}/play/pane_sw_00130.ppm" \
                "${OUT}/play/pane_00130.ppm" 3 ${off} > "${OUT}/log" 2>&1
        hl_ok $? "a door, ${pane}, ${what}"
    }
    hl_pane "vulkan rasteriser" ${VK}
    hl_pane "vulkan compute"    ${VK} --opt tyrquake_compute_rendering=enabled
    hl_pane "opengl, core"      --glcore --opt tyrquake_renderer=opengl
    hl_pane "opengl, fixed"     --gl --opt tyrquake_renderer=opengl --opt tyrquake_gl_mode=fixed
    on_metal hl_pane "metal"
    on_d3d9 hl_pane "d3d9"
    on_d3d11 hl_pane "d3d11"
    on_d3d12 hl_pane "d3d12"
done
# The hardware renderers are not bound to Quake's colours; and the sky is a
# box of pictures.
hl_colours() {      # <renderer> <arguments...>
    what="$1"; shift
    hl_run "${CORE}" open.iso own "${SCENE}" --frames 151 --near 2 --dump 150 "$@" \
        && python3 tools/own_check.py "${OUT}/play/own_00150.ppm" > "${OUT}/log" 2>&1
    hl_ok $? "its own colours, ${what}"
}
hl_sky() {          # <renderer> <word for sky_check> <arguments...>
    what="$1"; word="$2"; shift 2
    hl_run "${CORE}" open.iso sky "r_drawviewmodel 0\nmap hltest3\n+lookup\n" --frames 141 \
        --near 2 --dump 140 "$@" \
        && python3 tools/sky_check.py "${OUT}/play/sky_00140.ppm" ${word} > "${OUT}/log" 2>&1
    hl_ok $? "its sky, ${what}"
}
hl_sky "software"             ""  --opt tyrquake_renderer=software
hl_sky "vulkan compute"       ""  ${VK} --opt tyrquake_compute_rendering=enabled
for how in "vulkan rasteriser:${VK}" \
           "opengl, core:--glcore --opt tyrquake_renderer=opengl" \
           "opengl, arb2:--gl --opt tyrquake_renderer=opengl --opt tyrquake_gl_mode=arb2" \
           "opengl, fixed:--gl --opt tyrquake_renderer=opengl --opt tyrquake_gl_mode=fixed"; do
    hl_colours "${how%%:*}" ${how#*:}
    hl_sky "${how%%:*}" own ${how#*:}
done
on_deko3d hl_colours "deko3d"
on_deko3d hl_sky "deko3d" own
on_metal hl_colours "metal"
on_d3d9 hl_colours "d3d9"
on_d3d11 hl_colours "d3d11"
on_d3d12 hl_colours "d3d12"
on_metal hl_sky "metal" own
on_d3d9 hl_sky "d3d9" own
on_d3d11 hl_sky "d3d11" own
on_d3d12 hl_sky "d3d12" own
# What he has and is told, in the game's own pictures and in both their
# sizes; and in letters where those are missing.
hl_hud() {          # <renderer> <size> <content> <word for hud_check> <arguments...>
    what="$1"; size="$2"; from="$3"; word="$4"; shift 4
    hl_run "${CORE}" "${from}" hud0 "${SCENE}${W100}" --frames 121 --near 2 --dump 120 \
        --opt tyrquake_resolution="${size}" --expect "${what%%,*}" "$@" \
        && hl_run "${CORE}" "${from}" hud1 "${SCENE}${W100}test_show\n" --frames 121 --near 2 \
            --dump 120 --opt tyrquake_resolution="${size}" "$@" \
        && python3 tools/hud_check.py "${OUT}/play/hud0_00120.ppm" "${OUT}/play/hud1_00120.ppm" \
            ${word} > "${OUT}/log" 2>&1
    hl_ok $? "its numbers, ${size} ${what}${word:+, without pictures}"
}
# Blue Shift's are blue, which goes by the name of its directory
mkdir -p "${OUT}/play/blue"
cp -R "${OUT}/play/installed/valve" "${OUT}/play/blue/valve"
cp -R "${OUT}/play/installed/valve" "${OUT}/play/blue/bshift"
hl_blue() {         # <renderer> <arguments...>
    what="$1"; shift
    GAME_DIR=bshift
    hl_run "${CORE}" blue/bshift/pak0.pak hud0 "${SCENE}${W100}" --frames 121 --near 2 --dump 120 "$@" \
        && hl_run "${CORE}" blue/bshift/pak0.pak hud1 "${SCENE}${W100}test_show\n" --frames 121 --near 2 \
            --dump 120 "$@" \
        && python3 tools/hud_check.py "${OUT}/play/hud0_00120.ppm" "${OUT}/play/hud1_00120.ppm" \
            blue > "${OUT}/log" 2>&1
    hl_ok $? "Blue Shift's numbers, ${what}"
    GAME_DIR=""
}
hl_blue "vulkan rasteriser" ${VK}
on_d3d9 hl_blue "d3d9"
on_d3d11 hl_blue "d3d11"
on_d3d12 hl_blue "d3d12"
# Among several the pad's R3 shows the score, and the letters can be read;
# with what R3 was in older settings too.
hl_score() {        # <renderer> <arguments...>
    what="$1"; shift
    for with in 0 1; do
        [ ${with} = 1 ] && set -- "$@" --hold 15:60:200
        hl_run "${CORE}" open.iso score${with} "bind JOY_R3 centerview\nr_drawviewmodel 0\nmaxplayers 2\nmap hltest1\n" \
            --frames 121 --near 2 --dump 120 --expect "${what%%,*}" "$@" || { hl_ok 1 "the score, ${what}"; return; }
    done
    [ "${what}" = software ] && cp "${OUT}/play/score1_00120.ppm" "${OUT}/play/score_00120.ppm"
    python3 tools/score_check.py "${OUT}/play/score0_00120.ppm" "${OUT}/play/score1_00120.ppm" \
        "${OUT}/play/score_00120.ppm" > "${OUT}/log" 2>&1
    hl_ok $? "the score, ${what}"
}
hl_score "software" --opt tyrquake_renderer=software
hl_score "vulkan rasteriser" ${VK}
hl_score "vulkan compute" ${VK} --opt tyrquake_compute_rendering=enabled
hl_score "opengl, core" --glcore --opt tyrquake_renderer=opengl
on_deko3d hl_score "deko3d"
on_metal hl_score "metal"
on_d3d9 hl_score "d3d9"
on_d3d11 hl_score "d3d11"
on_d3d12 hl_score "d3d12"
# What is written is in the game's own letters, and what is not the game's
# is Half-Life's too: Quake beside it changes nothing.
for dir in alone both; do
    mkdir -p "${OUT}/play/${dir}"
    cp -R "${OUT}/play/installed/valve" "${OUT}/play/${dir}/"
    cp "${OUT}/half/game/letters.wad" "${OUT}/play/${dir}/valve/gfx.wad"
done
cp -R "${DATA}/id1" "${OUT}/play/both/"
rm -f "${OUT}/play/both/id1/autoexec.cfg"
hl_page() {         # <renderer> <size> <arguments...>
    what="$1"; size="$2"; shift 2
    status=0
    for dir in alone both; do
        for page in main keys; do
            hl_run "${CORE}" ${dir}/valve/pak0.pak page_${dir}_${page} "menu_${page}\n" --frames 41 \
                --near 2 --dump 40 --opt tyrquake_resolution="${size}" --expect "${what%%,*}" "$@" \
                || status=1
        done
        python3 tools/font_check.py "${OUT}/play/page_${dir}_keys_00040.ppm" >> "${OUT}/log" 2>&1 || status=1
    done
    for page in main keys; do
        cmp "${OUT}/play/page_alone_${page}_00040.ppm" "${OUT}/play/page_both_${page}_00040.ppm" \
            >> "${OUT}/log" 2>&1 || status=1
    done
    hl_ok ${status} "its letters, ${size} ${what}"
}
for size in 320x240 640x480 1920x1080; do
    hl_page "software" ${size} --opt tyrquake_renderer=software
    hl_page "vulkan rasteriser" ${size} ${VK}
    hl_page "vulkan compute" ${size} ${VK} --opt tyrquake_compute_rendering=enabled
    hl_page "opengl, core" ${size} --glcore --opt tyrquake_renderer=opengl
    on_deko3d hl_page "deko3d" ${size}
    on_metal hl_page "metal" ${size}
done
rm -rf "${OUT}/play/alone" "${OUT}/play/both"
for size in 320x240 640x480; do
    hl_hud "software" ${size} open.iso "" --opt tyrquake_renderer=software
    hl_hud "vulkan rasteriser" ${size} open.iso "" ${VK}
    hl_hud "vulkan compute" ${size} open.iso "" ${VK} --opt tyrquake_compute_rendering=enabled
    hl_hud "opengl, core" ${size} open.iso "" --glcore --opt tyrquake_renderer=opengl
    on_deko3d hl_hud "deko3d" ${size} open.iso ""
    on_metal hl_hud "metal" ${size} open.iso ""
done
# A beam, and somebody who speaks: the upper half of him rises (his mouth)
hl_told() {         # <command> <what of it> <arguments...>
    told="$1"; what="$2"; shift 2
    hl_run "${CORE}" open.iso told0 "${SCENE}${W100}" --frames 131 --near 2 --dump 130 "$@" \
        && hl_run "${CORE}" open.iso told1 "${SCENE}${W100}${told}\n" --frames 131 --near 2 --dump 130 "$@" \
        && if [ "${told}" != test_say ]; then
            python3 tools/beam_check.py "${OUT}/play/told0_00130.ppm" "${OUT}/play/told1_00130.ppm" > "${OUT}/log" 2>&1
        else
            ! python3 tools/frames_near.py "${OUT}/play/told0_00130.ppm" "${OUT}/play/told1_00130.ppm" 0.2 > "${OUT}/log" 2>&1
        fi
    hl_ok $? "${what}"
}
for told in test_beam test_laser test_say; do
    hl_told ${told} "${told}, software" --opt tyrquake_renderer=software
    hl_told ${told} "${told}, vulkan rasteriser" ${VK}
    hl_told ${told} "${told}, vulkan compute" ${VK} --opt tyrquake_compute_rendering=enabled
    hl_told ${told} "${told}, opengl" --glcore --opt tyrquake_renderer=opengl
    on_deko3d hl_told ${told} "${told}, deko3d"
    on_metal hl_told ${told} "${told}, metal"
done
# What is heard: every tone of it for as long as it is to be, at its pitch
hl_heard() {        # <what> <frames> <commands> <tones, see tools/sound_is.py>
    what="$1"; frames="$2"; cmds="$3"; shift 3
    hl_run "${CORE}" open.iso heard \
        "volume 0.5\nbgmvolume 0\n${FIRST:-}map hltest2\n${W60}${cmds}" --frames "${frames}" \
        --near 0 --opt tyrquake_renderer=software --wav "${OUT}/heard.wav" ${STATES:-}
    status=$?
    grep -q "more than .* models\|mod_numknown" "${OUT}/log" && status=1
    [ ${status} -eq 0 ] && python3 tools/sound_is.py "${OUT}/heard.wav" "$@" > "${OUT}/log" 2>&1
    hl_ok $? "heard: ${what}"
}
SAY="test_snd 1 3 test.wav 100 80"
hl_heard "a sound" 400 "${SAY} 0 100\n" 220:4
hl_heard "one that goes twice as fast" 400 "${SAY} 0 200\n" 441:2
hl_heard "one made faster as it plays" 500 "${SAY} 0 100\n${W60}${SAY} 128 150\n" 220:1 331:2
hl_heard "one made less loud as it plays" 500 "${SAY} 0 100\n${W60}test_snd 1 3 test.wav 50 80 64 100\n" 220:4
LOOP="test_snd 1 3 loop.wav 100 80"
hl_heard "one that repeats, begun far away, goes with what makes it" 500 \
    "test_away 4000\nwait\nwait\n${LOOP} 0 100\n${W60}test_away 64\n${W60}test_away 4000\n${W60}test_away 64\n${W60}${LOOP} 32 100\n" \
    110:1 -:1 110:1
TICK="test_snd 1 3 tick.wav 100 80 0 100\n"
hl_heard "one that repeats, until another where one was before it" 500 \
    "${TICK}${W60}${LOOP} 0 100\n${W60}${TICK}" 551:1 110:1 551:1
hl_heard "two that the level makes" 500 \
    "test_snd 0 6 test.wav 100 80 0 100\n${W60}test_snd 0 6 tick.wav 100 80 0 100\n" 220:1 +:1 220:2
SAY="test_snd 1 2 !TALK"
hl_heard "a word that is higher and cut" 400 "${SAY}0 100 80 0 100\n" 441:1
hl_heard "a sentence that is lower and cut, and a word that is not lower" 500 "${SAY}1 100 80 0 100\n" 110:2 220:1
hl_heard "a word that is squeezed" 400 "${SAY}2 100 80 0 100\n" +:2
hl_heard "a shell that lands" 300 "test_shell\n" 551
STATES="--run-ahead 2 --state-check 7"
hl_heard "the same with states loaded all along" 500 "${SAY}1 100 80 0 100\n" 110:2 220:1
STATES=
FIRST=$(i=0; while [ $i -lt 600 ]; do printf 'play n%d\\n' $i; i=$((i+1)); done)
hl_heard "a sound after 600 others" 1100 "test_snd 1 3 test.wav 100 80 0 100\n" 220:4
FIRST="map hltest3\nwait\nwait\ntest_many 1\nmap hltest1\nwait\nwait\nmap hltest3\nwait\nwait\n"
hl_heard "a sound in levels with 900 models" 500 "test_snd 1 3 test.wav 100 80 0 100\n" 220:4
FIRST=
# How a room sounds: what is left when a sound has ended
hl_rings() {        # <what> <commands> <least> <most> [later], in dB (tools/rings_check.py)
    what="$1"; cmds="$2"; shift 2
    hl_run "${CORE}" open.iso heard "volume 0.5\nbgmvolume 0\n${cmds}" --frames 420 \
        --near 0 --opt tyrquake_renderer=software --wav "${OUT}/heard.wav" ${STATES:-} \
        && python3 tools/rings_check.py "${OUT}/heard.wav" "$@" > "${OUT}/log" 2>&1
    hl_ok $? "a room: ${what}"
}
TO="map hltest2\n${W60}"
TICK="test_snd 1 3 tick.wav 100 80 0 100\n"
hl_rings "none" "${TO}${TICK}" 999 999
hl_rings "a small one" "${TO}test_room 8\n${TICK}" 10 40 40
hl_rings "a large one" "${TO}test_room 10\n${TICK}" 4 20 12
hl_rings "left again" "${TO}test_room 10\nwait\nwait\ntest_room 0\n${TICK}" 999 999
hl_rings "in a saved game" "${TO}test_room 10\nwait\nsave a\ntest_room 0\n${W60}load a\nwait\n${TICK}" 4 20 12
hl_rings "none in a level begun anew" "${TO}test_room 10\nwait\nmap hltest2\n${W60}${TICK}" 999 999
STATES="--run-ahead 2 --state-check 7"
hl_rings "with states loaded all along" "${TO}test_room 10\n${TICK}" 4 20 12
STATES=
# Its music: a track of the disc's, by either name that has as a file, once or
# over and over, and that of a level itself
hl_music() {        # <what> <content> <frames> <commands> <tones>
    what="$1"; content="$2"; frames="$3"; cmds="$4"; shift 4
    hl_run "${CORE}" "${content}" music "volume 0\nbgmvolume 1\n${cmds}" --frames "${frames}" \
        --near 0 --opt tyrquake_renderer=software --wav "${OUT}/heard.wav" ${STATES:-} \
        && python3 tools/sound_is.py "${OUT}/heard.wav" "$@" > "${OUT}/log" 2>&1
    hl_ok $? "music: ${what}"
}
TO="map hltest2\n${W60}"
hl_music "a track, once" open.iso 400 "${TO}cd play   2\n" 689:3
hl_music "a track, in a directory" installed/valve/pak0.pak 400 "${TO}cd play 2\n" 689:3
hl_music "a track, over and over" open.iso 600 "${TO}cd loop 2\n" 689
hl_music "one after another, held and gone on with" open.iso 500 \
    "${TO}cd play 2\n${W60}cd play 3\n${W60}cd pause\n${W60}cd resume\n" 689:1 551:1 -:1 551:1
hl_music "a track, stopped" open.iso 300 "${TO}cd play 2\n${W60}cd stop\n" 689:1
hl_music "a level's own" open.iso 400 "map hltest3\n" 689:3
STATES="--run-ahead 2 --state-check 7"
hl_music "the same with states loaded all along" open.iso 400 "${TO}cd play 2\n" 689:3
STATES=
# A saved game has what is heard: loaded at once, and by a core just started
hl_heard "the rest of a sentence" 700 \
    "test_snd 1 2 !TALK1 100 80 0 100\n${W60}save a\nstopsound\n${W60}load a\n" 110:1 -:1 110:1 220:1
hl_heard "one that repeats, in a saved game" 500 \
    "${LOOP} 0 200\n${W60}save a\nstopsound\n${W60}load a\n${W60}${LOOP} 32 100\n" 220:1 -:1 220:1
hl_music "a track that ended, in a saved game from before" open.iso 900 \
    "${TO}cd play 2\n${W60}save a\n${W60}${W60}${W60}load a\n" 689:3 -:1 689:2
KEEP_SAVE=1
hl_music "that game, after a new start" open.iso 400 "load a\n" 689:2
KEEP_SAVE=
# and what is seen that the level does not know of, though the game says to him
# that he begins
for what in fade beam; do
    hl_run "${CORE}" open.iso seen "con_notifytime 0\nmap hltest2\n${W60}test_${what}\n${W60}save a\n" \
        --frames 200 --near 4 --dump 190 --opt tyrquake_renderer=software
    KEEP_SAVE=1
    hl_run "${CORE}" open.iso again "con_notifytime 0\nload a\n" --frames 100 --near 4 --dump 70 \
        --opt tyrquake_renderer=software \
        && python3 tools/frames_near.py "${OUT}/play/seen_00190.ppm" \
            "${OUT}/play/again_00070.ppm" 1 > "${OUT}/log" 2>&1
    hl_ok $? "a ${what} in a saved game"
    KEEP_SAVE=
done
# A fade is over the view and under the words, and is what the game asked for
for how in software vulkan compute; do
    case ${how} in
        software) set -- --opt tyrquake_renderer=software ;;
        vulkan)   set -- ${VK} ;;
        compute)  set -- ${VK} --opt tyrquake_compute_rendering=enabled ;;
    esac
    for what in fade dark; do
        hl_run "${CORE}" open.iso "${what}" "con_notifytime 0\nmap hltest2\n${W60}test_${what}\n" \
            --frames 120 --near 4 --dump 110 "$@" \
            && python3 - "${what}" "${OUT}/play/${what}_00110.ppm" > "${OUT}/log" 2>&1 <<'EOF'
import sys
b = open(sys.argv[2], 'rb').read().split(b'\n', 3)[3]
p = [b[i:i + 3] for i in range(0, len(b), 3)]
if sys.argv[1] == 'fade':
    part = sum(r > 60 and r > 2 * max(g, b) for r, g, b in p) / len(p)
    print('red: %.3f' % part)
    sys.exit(part < 0.9)
black, words = (sum(f(max(c)) for c in p) for f in (lambda v: v < 9, lambda v: v > 90))
print('black %d, words %d of %d' % (black, words, len(p)))
sys.exit(black < len(p) * 0.9 or words < 100)
EOF
        hl_ok $? "$([ ${what} = fade ] && echo "a fade to red" || echo "words on a fade to black"), ${how}"
    done
done
# What flies about: smoke has no corners, what is broken is seen through, and
# all of it is gone in the end, also of a state that is loaded all along
hl_flies() {        # <what it is told> <when> <after> <least> <most> <what> <arguments...>
    told="$1"; at="$2"; after="$3"; least="$4"; most="$5"; what="$6"; shift 6
    for n in 0 1; do
        hl_run "${CORE}" open.iso "flies$n" \
            "scr_conspeed 9999\nr_drawviewmodel 0\nr_drawentities 1\nmap hltest2\n${W60}$([ $n = 0 ] || echo "${told}")\n" \
            --frames $((after + 1)) --near 3 --dump "${at},${after}" "$@" || break
    done && python3 tools/flies_check.py "${OUT}/play/flies" "${at}" "${after}" "${least}" "${most}" > "${OUT}/log" 2>&1
    hl_ok $? "${told}, ${what}"
}
for how in software compute vulkan opengl; do
    case ${how} in
        software) set -- --opt tyrquake_renderer=software --run-ahead 1 --state-check 7 ;;
        compute)  set -- ${VK} --opt tyrquake_compute_rendering=enabled ;;
        vulkan)   set -- ${VK} ;;
        opengl)   set -- --glcore --opt tyrquake_renderer=opengl ;;
    esac
    hl_flies test_smoke   75 240 0.5 0.85 "${how}" "$@"
    hl_flies test_shell   75 240 0.3 1 "${how}" "$@"
    hl_flies test_broken  75 300 0.3 1 "${how}" "$@"
    hl_flies test_bubbles 90 400 0.02 0.8 "${how}" "$@"
done
# Lights with their colours, of the level or of models alone; the view that
# shakes; where the crosshair is when the game helps to aim; a gun close by
hl_hint() {         # <what> <with> <when> <what> <arguments...>
    told="$1"; with="$2"; at="$3"; what="$4"; shift 4
    i=0
    for cmds in "${WITHOUT:-}" "${with}"; do
        hl_run "${CORE}" open.iso "hint$i" "r_coloredlight 1\nscr_conspeed 9999\nr_drawviewmodel ${GUN:-0}\nmap ${AT:-hltest2}\n${W60}${cmds}\n" \
            --frames 170 --near 1 --dump "${at}" "$@" || break
        i=$((i + 1))
    done
    [ $i = 2 ] && python3 tools/told_check.py "${told}" "${OUT}"/play/hint0_*"${at%%,*}".ppm \
        $(ls "${OUT}"/play/hint1_*.ppm) > "${OUT}/log" 2>&1
    hl_ok $? "told of: ${told}, ${what}"
    rm -f "${OUT}"/play/hint[01]_*
}
for how in software compute vulkan opengl; do
    case ${how} in
        software) set -- --opt tyrquake_renderer=software --run-ahead 1 --state-check 7 ;;
        compute)  set -- ${VK} --opt tyrquake_compute_rendering=enabled ;;
        vulkan)   set -- ${VK} ;;
        opengl)   set -- --glcore --opt tyrquake_renderer=opengl ;;
    esac
    hl_hint light  "test_lit 27" 75 "${how}" "$@"
    hl_hint models "test_lit 28" 75 "${how}" "$@"
    hl_hint quake  "test_quake 4" 80,81 "${how}" "$@"
    WITHOUT="test_show"
    hl_hint aim    "test_show\ntest_aim 10 10" 75 "${how}" "$@"
    WITHOUT=; GUN=1
    hl_hint gun    "test_gun" 75 "${how}" "$@"
    hl_hint flame  "test_gun\nwait\nwait\nwait\nwait\ntest_shoot" 63,75 "${how}" "$@"
    GUN=
    hl_hint holo   "test_holo" 75 "${how}" "$@"
    hl_hint swell  "test_swell" 75 "${how}" "$@"
    WITHOUT="test_pane 90 0 *9"
    hl_hint sign   "test_sign" 75 "${how}" "$@"
    hl_hint tank   "test_pane 0 0 *50" 75 "${how}" "$@"
    WITHOUT=
    hl_hint blood  "test_blood" 70 "${how}" "$@"
    hl_hint water  "noclip\nsetpos 600 1000 -358 0 90 0" 75 "${how}" "$@"
    hl_hint water  "noclip\ntest_water\nsetpos 430 -248 32 0 90 0" 75 "${how}, a thing" "$@"
    AT=hltest5
    hl_hint belt   "test_belt" 100,107,160 "${how}" "$@"
    AT=
    hl_flies test_streaks 75 200 0.02 0.9 "${how}" "$@"
done
# (an image has no tracks: they can lie with what is saved)
rm -rf "${OUT}/save"; mkdir -p "${OUT}/save/valve/media"
cp "${OUT}/play/installed/valve/media/Half-Life01.mp3" "${OUT}/save/valve/media/Half-Life12.mp3"
KEEP_SAVE=1
hl_music "a track beside the saved games" open.iso 400 "${TO}cd play 4\n" 689:3
KEEP_SAVE=
# The compute renderer draws all of that as the software renderer does, and
# the CPU next to none of the pictures: what lies over them, too
exact() {           # <run function, with a _ok> <directory> <files> <what> <arguments...>
    game="$1"; at="$2"; files="$3"; told="$4"; shift 4
    # (of all that is shown, or of the few that are looked at: the console
    # before the level is the CPU's)
    case "$*" in *--vulkan*) on=vulkan; most=0 ;; *) on=direct3d12; most=30 ;; esac
    HL_MOST_PICTURES=${most} "${game}" "$@" --opt tyrquake_compute_rendering=enabled \
            --expect "${on} compute" \
        && python3 tools/frames_same.py "${OUT}/${at}/${files}_sw" "${OUT}/${at}/${files}_cs" ${FEW:-12} \
            > "${OUT}/log" 2>&1
    "${game}_ok" $? "${told}, the software renderer's picture, ${on}"
}
hl_both() { hl_run "${CORE}" "$@"; }
hl_both_ok() { hl_ok "$@"; }
hl_exact() {        # <name> <commands>
    SEEN="${WHEN:---frames 131 --near 2 --dump 130}"
    rm -f "${OUT}"/play/exact_*
    hl_run "${CORE}" open.iso exact_sw "$2" ${SEEN} --opt tyrquake_renderer=software
    exact hl_both play exact "$1" open.iso exact_cs "$2" ${SEEN} ${VK}
    on_d3d12 exact hl_both play exact "$1" open.iso exact_cs "$2" ${SEEN}
}
hl_exact "a beam"                 "${SCENE}${W100}test_beam\n"
# (what an edge of a face has no other for is no row of it)
hl_exact "lightning"              "${SCENE}${W100}test_bolts\n"
hl_exact "a laser"                "${SCENE}${W100}test_laser\n"
hl_exact "smoke"                  "${SCENE}${W100}test_smoke\n"
# (so close that it is more than all of a big picture)
SIZE=1920x1080; WHEN="--frames 131 --near 1 --dump 106,110,114,118"
hl_exact "smoke at the eye"       "scr_conspeed 9999\n${SCENE}${W100}noclip\ntest_smoke\nwait\nwait\nsetpos 480 -274 64 0 90 0\n"
SIZE=; WHEN=
hl_exact "what is broken"         "${SCENE}${W100}test_broken\n"
hl_exact "a light of the level's"  "r_coloredlight 1\n${SCENE}${W100}test_lit 27\n"
hl_exact "a light of models"      "r_coloredlight 1\n${SCENE}${W100}test_lit 28\n"
hl_exact "models of light"        "${SCENE}${W100}test_holo\n"
hl_exact "blood"                  "${SCENE}${W100}test_blood\n"
hl_exact "under water"            "${SCENE}${W100}noclip\nsetpos 600 1000 -358 0 90 0\n"
# (a model's light is rounded up as it goes along: none is past the darkest)
hl_exact "in the dark"            "r_lightdither 1\n${SCENE}${W100}test_unlit\n"
# (nor is a texel off its skin, for all that the last pixel steps over it)
FEW=0; WHEN="--frames 235 --near 1 --dump 220,224,228,232"
hl_exact "models from afar"       "${SCENE}${W100}noclip\n+back\n"
FEW=; WHEN=
# (nothing is seen through what is nearer than one unit: the water's surface)
hl_exact "by the water's surface" "${SCENE}${W100}noclip\nsetpos 600 1000 -324 30 90 0\ntest_shell\n"
hl_exact "a belt"                 "scr_conspeed 9999\nr_drawviewmodel 0\nmap hltest5\n${W100}test_belt\n"
hl_exact "a gun close by"         "scr_conspeed 9999\nmap hltest2\n${W100}test_gun\n"
hl_exact "bubbles"                "${SCENE}${W100}test_bubbles\n"
hl_exact "what is told in colour" "${SCENE}${W100}test_show\n"
hl_exact "a door that is turned"  "${SCENE}${W100}test_pane 90 0\n"
hl_exact "a mark on glass"        "${SCENE}${W100}test_pane 0 2\n"
# What is seen through hides nothing that is behind it, nor cuts it
hl_exact "grates behind grates"   "${SCENE}${W100}test_panes\n"
hl_run "${CORE}" open.iso panes "${SCENE}${W100}test_panes\n" --frames 131 --near 2 --dump 130 ${VK} \
    && python3 tools/panes_check.py "${OUT}/play/exact_sw_00130.ppm" "${OUT}/play/panes_00130.ppm" > "${OUT}/log" 2>&1
hl_ok $? "grates behind grates, on the GPU as in software"
# What is left on a wall, as it is made, and after a saved game brought it back
hl_mark() {         # <what> <what is told after it> <arguments...>
    what="$1"; told="$2"; shift 2
    hl_run "${CORE}" open.iso mark0 "${SCENE}wait\n${told}" --frames 121 --near 2 --dump 120 "$@" \
        && hl_run "${CORE}" open.iso mark1 "${SCENE}test_mark\nwait\n${told}" --frames 121 --near 2 --dump 120 "$@" \
        && python3 tools/mark_check.py "${OUT}/play/mark0_00120.ppm" "${OUT}/play/mark1_00120.ppm" \
            > "${OUT}/log" 2>&1
    hl_ok $? "a mark on a wall, ${what}"
}
hl_mark "software"          "" --opt tyrquake_renderer=software
hl_mark "vulkan rasteriser" "" ${VK}
hl_mark "vulkan compute"    "" ${VK} --opt tyrquake_compute_rendering=enabled
hl_mark "opengl, core"      "" --glcore --opt tyrquake_renderer=opengl
hl_mark "opengl, arb2"      "" --gl --opt tyrquake_renderer=opengl --opt tyrquake_gl_mode=arb2
hl_mark "opengl, fixed"     "" --gl --opt tyrquake_renderer=opengl --opt tyrquake_gl_mode=fixed
on_deko3d hl_mark "deko3d" ""
on_metal hl_mark "metal" ""
on_d3d9 hl_mark "d3d9" ""
on_d3d11 hl_mark "d3d11" ""
on_d3d12 hl_mark "d3d12" ""
hl_mark "in a saved game"   "wait\nwait\nwait\nsave t2\nwait\nmap hltest1\nwait\nload t2\n" \
    --opt tyrquake_renderer=software
mkdir -p "${OUT}/play/beside/valve/sprites"
cp "${OUT}/play/open.iso" "${OUT}/play/beside/open.iso"
echo 0 > "${OUT}/play/beside/valve/sprites/hud.txt"
hl_hud "software" 320x240 beside/open.iso plain --opt tyrquake_renderer=software
rm -rf "${OUT}/play/beside"
# Damaged: the disc's own lists, its setup program's, the library's head
# and its code, the model and a saved game.  None of it ends the core.
hl_damaged() {      # <name> <count> <file> <as> <commands> [first last]
    what="$1"; count="$2"; file="$3"; as="$4"; cmds="$5"; shift 5
    rm -rf "${OUT}/damaged"
    bad=""
    python3 tools/damaged_copies.py "${file}" "${count}" "${OUT}/damaged" "${as}" "$@" \
        > "${OUT}/log" 2>&1 || bad="(none made)"
    bad="${bad}$(find "${OUT}/damaged" -mindepth 1 -maxdepth 1 -type d | sort \
        | PLAY="${cmds}" HL="${HL}" CORE="${CORE}" FROM="${OUT}/play" xargs -P "$(nproc)" -I '{}' sh -c '
            mkdir -p "$1/save/valve"
            printf "%b" "${PLAY}" > "$1/save/valve/autoexec.cfg"
            game="$1/disc.iso"
            if [ ! -f "${game}" ]; then
                game="$1/valve/pak0.pak"
                mkdir -p "$1/valve/dlls"
                for f in pak0.pak liblist.gam dlls/hl.dll; do
                    [ -e "$1/valve/$f" ] || ln -s "${FROM}/installed/valve/$f" "$1/valve/$f"
                done
            fi
            timeout 150 "${HL}" "${CORE}" "${game}" --quiet \
                --save "$1/save" --frames 60 > "$1/log" 2>&1
            [ $? -le 1 ] || printf " %s" "${1##*/}"' sh '{}')"
    [ -z "${bad}" ]
    hl_ok $? "damaged ${what} is survived${bad:+:}${bad}"
}
AT=$(python3 -c "
import sys
print(open(sys.argv[1], 'rb').read().find(b'MZ'))" "${OUT}/play/disc.iso")
hl_damaged "disc"          40 "${OUT}/play/disc.iso" disc.iso 'map hltest1\n' 32768 53248
hl_damaged "setup program" 40 "${OUT}/play/disc.iso" disc.iso 'map hltest1\n' "${AT}" $((AT + 4000))
hl_damaged "library"       60 "${OUT}/play/hl.dll" valve/dlls/hl.dll 'map hltest1\n'
# A library that has not all of what a game is: the level's beginning, a
# lift's way, the player's frame
rm -rf "${OUT}/hole"
mkdir -p "${OUT}/hole/valve/dlls"
cp "${OUT}/play/installed/valve/pak0.pak" "${OUT}/play/installed/valve/liblist.gam" "${OUT}/hole/valve/"
status=0
for hole in 0 5 23; do
    HOLE=${hole} sh tools/halflife_game.sh "${OUT}/hole/valve/dlls/hl.dll" > "${OUT}/log" 2>&1 \
        && mkdir -p "${OUT}/hole/save${hole}/valve" \
        && echo 'map hltest1' > "${OUT}/hole/save${hole}/valve/autoexec.cfg" \
        && "${HL}" "${CORE}" "${OUT}/hole/valve/pak0.pak" --quiet --save "${OUT}/hole/save${hole}" \
            --frames 60 > "${OUT}/log" 2>&1 || status=1
done
hl_ok ${status} "a library with a part missing is refused"
rm -rf "${OUT}/hole"
[ -f "${OUT}/play/t1.sav" ] \
    && hl_damaged "saved game" 40 "${OUT}/play/t1.sav" save/valve/t1.sav 'load t1\n'
rm -rf "${OUT}/damaged"

# Sound.  A battle's worth of effects must come out audible and under
# full scale, through both callbacks; and the mixer's vector loops must
# agree with its plain one.
run "sound, 16 bit"                     "" --frames 1800 --expect-audio
run "sound, float"                      "" --frames 1800 --float-audio --expect-audio
# A peak among the frames the mixer keeps back for its limiter to see
# ahead has to be seen while the way down to it can still be made: this
# demo has them, and no sample of it may reach full scale.
CFG='playdemo demo3\n'
run "sound, peaks in the frames kept back" "" --frames 1800 --expect-audio
CFG='playdemo demo1\n'
# Static sounds of one kind are mixed as one voice, the first of them,
# and that one may itself be out of range: what the others add to it
# must not be left to add up from frame to frame.  Where this map
# starts the only sound is a torch far off, and it has to stay far off.
CFG='volume 0.7\nbgmvolume 0\nmap e1m3\n'
run "sound, a far torch stays far"      "" --frames 240 --float-audio --expect-quiet-audio -45
CFG='playdemo demo1\n'

# Clicks.  Turned down so that nothing reaches the limiter, a demo's
# effects must start, end and replace one another without a step from
# one sample to the next.
CFG='volume 0.2\nplaydemo demo3\n'
run "sound, no steps in the effects"    "" --frames 1500 --float-audio --expect-smooth
CFG='playdemo demo1\n'

# A core built for a small heap keeps its sounds as their files have
# them; what it plays is what the others play, but for the lines being
# straight between those (sndk_window).  And a new game starts in
# it with 2 MB of GameCube's 8 to spare: the server's edicts fit, the
# tables of names are small (MAX_QPATH), and the level's sounds are heard.
if [ -n "${CORE_SMALLHEAP:-}" ]; then
    for map in e1m1 e1m3; do
        rm -rf "${OUT}/save"
        printf '%b' "map ${map}\n" > "${DATA}/id1/autoexec.cfg"
        if env TYRQUAKE_HUNK_KB=6144 "${HL}" "${CORE_SMALLHEAP}" \
               "${DATA}/id1/pak0.pak" --quiet \
               --save "${OUT}/save" --frames 400 --expect-audio \
               > "${OUT}/log" 2>&1 \
           && ! grep -q "failed on\|out of memory\|not enough" "${OUT}/log"; then
            echo "ok    small heap, a new game on ${map} in 6 MB"
        else
            echo "FAIL  small heap, a new game on ${map} in 6 MB"
            tail -n 12 "${OUT}/log"
            fail=1
        fi
    done
    # With less than the level needs (the test build takes its heap's
    # size from TYRQUAKE_HUNK_KB) the game in progress ends and the core
    # runs on; with less than the game needs it is refused, not crashed.
    rm -rf "${OUT}/save"
    printf '%b' 'map e1m1\n' > "${DATA}/id1/autoexec.cfg"
    if env TYRQUAKE_HUNK_KB=5500 "${HL}" "${CORE_SMALLHEAP}" "${DATA}/id1/pak0.pak" \
           --quiet --save "${OUT}/save" --frames 300 > "${OUT}/log" 2>&1 \
       && grep -q "Hunk_Alloc: failed on" "${OUT}/log"; then
        echo "ok    small heap, a level that does not fit ends the game only"
    else
        echo "FAIL  small heap, a level that does not fit ends the game only"
        tail -n 12 "${OUT}/log"
        fail=1
    fi
    rm -rf "${OUT}/save"
    env TYRQUAKE_HUNK_KB=4096 "${HL}" "${CORE_SMALLHEAP}" "${DATA}/id1/pak0.pak" \
        --quiet --save "${OUT}/save" --frames 30 > "${OUT}/log" 2>&1
    if [ $? -eq 1 ] && grep -q "load_game failed" "${OUT}/log"; then
        echo "ok    small heap, a game that does not fit is refused"
    else
        echo "FAIL  small heap, a game that does not fit is refused"
        tail -n 12 "${OUT}/log"
        fail=1
    fi
    for mode in "" "--float-audio"; do
        rm -f "${OUT}/a.wav" "${OUT}/b.wav"
        run "sound, small heap ${mode:-16 bit}, the reference" "" --frames 900 ${mode} \
            --expect-audio --wav "${OUT}/a.wav"
        rm -rf "${OUT}/save"
        if env "${HL}" "${CORE_SMALLHEAP}" "${DATA}/id1/pak0.pak" --quiet \
               --save "${OUT}/save" --frames 900 ${mode} --wav "${OUT}/b.wav" \
               > "${OUT}/log" 2>&1 && python3 tools/sound_near.py "${OUT}/a.wav" "${OUT}/b.wav"; then
            echo "ok    sound, small heap ${mode:-16 bit}, the same sounds"
        else
            echo "FAIL  sound, small heap ${mode:-16 bit}, the same sounds"
            fail=1
        fi
    done
fi

# The consoles that have the smallest heaps are big-endian, and nothing
# above runs a byte of the core that way round.  This does: the whole
# core for PowerPC, the software renderer and the small heap's sound.
if [ -n "${CORE_BIGENDIAN:-}" ]; then
    BE_CC="${BE_CC:-powerpc-linux-gnu-gcc}"
    BE_RUN="${BE_RUN:-qemu-ppc-static -L /usr/powerpc-linux-gnu}"
    be_ok=1
    # (the frontend's GPU calls are never made here and are left unresolved)
    ${BE_CC} -O1 -o "${OUT}/headless_be" tools/headless.c \
        -Ilibretro-common/include -Ideps/vulkan/include -ldl -lm \
        -Wl,--unresolved-symbols=ignore-all > "${OUT}/log" 2>&1 || be_ok=0
    be_case() {
        label="$1"; shift
        if [ ${be_ok} = 1 ] && "$@" >> "${OUT}/log" 2>&1; then
            echo "ok    big-endian, ${label}"
        else
            echo "FAIL  big-endian, ${label}"
            tail -n 12 "${OUT}/log"
            fail=1
        fi
    }
    be_play() {
        who="$1"; shift
        rm -rf "${OUT}/save" "${OUT}/${who}.wav"
        rm -f "${OUT}/${who}"_*.ppm
        if [ "${who}" = be ]; then
            ${BE_RUN} "${OUT}/headless_be" "${CORE_BIGENDIAN}" "${DATA}/id1/pak0.pak" \
                --quiet --save "${OUT}/save" --out "${OUT}/be" --every 100 \
                --wav "${OUT}/be.wav" "$@"
        else
            "${HL}" "${CORE_LE:-${CORE}}" "${DATA}/id1/pak0.pak" \
                --quiet --save "${OUT}/save" --out "${OUT}/le" --every 100 \
                --wav "${OUT}/le.wav" "$@"
        fi
    }
    printf '%b' 'playdemo demo1\n' > "${DATA}/id1/autoexec.cfg"
    be_case "the demo plays" be_play be --frames 300 --expect software --expect-audio
    be_play le --frames 300 > /dev/null 2>&1
    be_case "the picture is the core's" \
        python3 tools/be_compare.py frame "${OUT}/be_00100.ppm" "${OUT}/le_00100.ppm"
    # (it is built for a small heap, and sounds as one does)
    CORE_LE="${CORE_SMALLHEAP:-${CORE}}"
    be_play le --frames 300 > /dev/null 2>&1
    CORE_LE=
    be_case "the sound is the core's" \
        python3 tools/be_compare.py wav "${OUT}/be.wav" "${OUT}/le.wav"
    printf '%b' 'map e1m1\n' > "${DATA}/id1/autoexec.cfg"
    be_case "a new game" be_play be --frames 400 --expect-audio
    be_play le --frames 400 > /dev/null 2>&1
    be_case "a new game's picture is the core's" \
        python3 tools/be_compare.py frame "${OUT}/be_00300.ppm" "${OUT}/le_00300.ppm"
    for t in snd_kernel_test zone_test; do
        if [ ${t} = zone_test ]; then
            src="tools/zone_test.c common/zone.c -DNQ_HACK -DINLINE=inline"
        else
            src="tools/snd_kernel_test.c"
        fi
        be_case "${t}" sh -c "${BE_CC} -O2 -static -o '${OUT}/${t}_be' ${src} \
            -Icommon -Ilibretro-common/include -lm \
            && ${BE_RUN} '${OUT}/${t}_be'"
    done
fi

# A file that is not a pack, or half of one, is refused: the core says so
# and the load fails, where it used to take the header's numbers as they
# were and crash.
mkdir -p "${OUT}/badpak/id1"
for kind in "no pack at all" "half a pack"; do
    if [ "${kind}" = "no pack at all" ]; then
        printf 'NOPE, and a good deal more than a header of it' > "${OUT}/badpak/id1/pak0.pak"
    else
        head -c 3000000 "${DATA}/id1/pak0.pak" > "${OUT}/badpak/id1/pak0.pak"
    fi
    rm -rf "${OUT}/save"
    "${HL}" "${CORE}" "${OUT}/badpak/id1/pak0.pak" --quiet --save "${OUT}/save" \
        --frames 30 > "${OUT}/log" 2>&1
    if [ $? -eq 1 ] && grep -q "load_game failed" "${OUT}/log"; then
        echo "ok    ${kind} is refused"
    else
        echo "FAIL  ${kind} is refused"
        tail -n 12 "${OUT}/log"
        fail=1
    fi
done
rm -rf "${OUT}/badpak"

# The game's own files, damaged (tools/damaged_files.py): a level, a
# model, a sprite, the game's program, the pictures' archive and a demo
# (which is what a server sends), some forty ways each.  What a loader finds wrong ends that load, or the
# game, or the start; none of it ends the core.  (Each loader's checks
# were there, and each was gone on past: Sys_Error returns.)
for name in maps/e1m1.bsp progs/player.mdl progs/s_explod.spr progs.dat gfx.wad demo1.dem \
            maps/hltest.bsp test.wad; do
    rm -rf "${OUT}/damaged"
    bad=""
    count=40
    [ "${name}" = demo1.dem ] && count=160
    play='map e1m1'
    pack="${DATA}/id1/pak0.pak"
    base=""
    case "${name}" in
        demo1.dem) play='playdemo demo1' ;;
        maps/hltest.bsp|test.wad)
            play='map hltest'; pack="${OUT}/half/level.pak"
            base="1234 ${DATA}/id1/pak0.pak" ;;
    esac
    python3 tools/damaged_files.py "${pack}" "${name}" "${count}" \
        "${OUT}/damaged" ${base} > "${OUT}/log" 2>&1 || bad="(none made)"
    # (as many at once as there are processors)
    bad="${bad}$(find "${OUT}/damaged" -mindepth 1 -maxdepth 1 -type d | sort \
        | PLAY="${play}" HL="${HL}" CORE="${CORE}" xargs -P "$(nproc)" -I '{}' sh -c '
            printf "%s\n" "${PLAY}" > "$1/id1/autoexec.cfg"
            timeout 60 "${HL}" "${CORE}" "$1/id1/pak0.pak" --quiet \
                --save "$1/save" --frames 60 > "$1/log" 2>&1
            [ $? -le 1 ] || printf " %s" "${1##*/}"' sh '{}')"
    if [ -z "${bad}" ]; then
        echo "ok    damaged ${name} is survived"
    else
        echo "FAIL  damaged ${name} is survived:${bad}"
        fail=1
    fi
done
rm -rf "${OUT}/damaged"

# Save states.  Run-ahead saves, runs on and loads after every frame, and
# what is seen and heard has to be what a plain run shows: through a
# fight, and through level changes, a saved game, demos and the console.
same_hashes() {
    python3 - "$@" <<'EOF'
import sys
first = int(sys.argv[3]) if len(sys.argv) > 3 else 0
a = dict(l.split() for l in open(sys.argv[1]))
b = dict(l.split() for l in open(sys.argv[2]))
seen = [k for k in b if int(k) >= first]
bad = [k for k in seen if a.get(k) != b[k]]
print("%d frames, %d differ: %s" % (len(seen), len(bad), bad[:8]))
sys.exit(1 if bad or len(seen) < 30 else 0)
EOF
}
same_sound() {
    python3 -c "
import sys
a, b = (open(p, 'rb').read()[44:] for p in sys.argv[1:])
sys.exit(0 if len(b) > 100000 and a[:len(b)] == b else 'the sound differs')
" "$1" "$2"
}
state_run() {
    out="$1"; shift
    rm -rf "${OUT}/save"
    printf '%b' "${CFG}" > "${DATA}/id1/autoexec.cfg"
    "${HL}" "${CORE}" "${DATA}/id1/pak0.pak" --quiet --save "${OUT}/save" \
        --hashes "${OUT}/${out}.hash" --wav "${OUT}/${out}.wav" "$@"
}
state_ok() {
    if [ "$1" -eq 0 ]; then
        echo "ok    save states, $2"
    else
        echo "FAIL  save states, $2"
        tail -n 12 "${OUT}/log"
        fail=1
    fi
}
FIGHT="r_persistgibs 1\nskill 3\nmap e1m3\ngod\nimpulse 9\n${W50}impulse 7\n+attack\n+left\n"
LEVELS="map e1m1\n${W50}changelevel e1m2\n${W50}save st1\n${W50}map e1m3\n${W50}load st1\n${W50}playdemo demo2\n${W50}menu_options\n${W50}disconnect\n${W50}"
for what in fight levels vulkan opengl; do
    ahead=2; frames=300; more="--hold 4:100:300 --hold 0:150:160"; CFG="${FIGHT}"
    case ${what} in
        levels) CFG="${LEVELS}"; frames=420; ahead=1; more="" ;;
        vulkan) more="${VK}"; frames=150 ;;
        opengl) more="--glcore --opt tyrquake_renderer=opengl"; frames=150 ;;
    esac
    { state_run plain --frames $((frames + ahead)) ${more} \
      && state_run ahead --frames ${frames} --run-ahead ${ahead} --state-check 7 ${more} \
      && same_hashes "${OUT}/plain.hash" "${OUT}/ahead.hash" \
      && same_sound "${OUT}/plain.wav" "${OUT}/ahead.wav"; } > "${OUT}/log" 2>&1
    state_ok $? "run-ahead, ${what}"
done
# A frame that a busy GPU has skipped is missed by nobody: those after it,
# and the sound, are what they would have been.
CFG='playdemo demo2\n'
for what in rasteriser compute; do
    more="${VK}"
    [ ${what} = compute ] && more="--vulkan --opt tyrquake_compute_rendering=enabled"
    { state_run plain --frames 400 ${more} \
      && (export HL_BUSY_FENCE=7; state_run behind --frames 400 ${more} --expect "vulkan ${what}") \
      && same_hashes "${OUT}/plain.hash" "${OUT}/behind.hash" 3 \
      && same_sound "${OUT}/plain.wav" "${OUT}/behind.wav"; } > "${OUT}/log" 2>&1
    state_ok $? "vulkan ${what}, frames skipped"
done
# (CORE_NOSOCK is built with room for so little that the level's state has
# to be packed)
if [ -n "${CORE_NOSOCK:-}" ]; then
    CFG="${FIGHT}"
    keep="${CORE}"; CORE="${CORE_NOSOCK}"
    { state_run plain --frames 202 && state_run ahead --frames 200 --run-ahead 2 \
      && same_hashes "${OUT}/plain.hash" "${OUT}/ahead.hash"; } > "${OUT}/log" 2>&1
    state_ok $? "run-ahead, in little room"
    CORE="${keep}"
fi
# A state loaded by a core that has only just started, or is playing
# something else: the game goes on from it as it did.
for from in fight demo; do
    CFG="${FIGHT}"; [ ${from} = demo ] && CFG='playdemo demo1\n'
    state_run plain --frames 260 --save-state "200:${OUT}/state_${from}" > "${OUT}/log" 2>&1
    for into in 'disconnect' 'map e1m1' 'playdemo demo3'; do
        CFG="${into}\n"
        { state_run other --frames 118 --load-state "60:${OUT}/state_${from}" \
          && same_hashes "${OUT}/plain.hash" "${OUT}/other.hash" 201; } > "${OUT}/log" 2>&1
        state_ok $? "${from}, loaded over: ${into}"
    done
done
# Damaged ones are refused, or loaded and survived.
for from in fight demo; do
    rm -f "${OUT}/dmg_"*
    CFG='map e1m3\n'
    { python3 tools/damaged_states.py "${OUT}/state_${from}" 200 "${OUT}/dmg_" \
      && state_run dmg --frames 1250 --load-each "30:${OUT}/dmg_:200:6"; } > "${OUT}/log" 2>&1
    state_ok $? "damaged, ${from}"
done
rm -f "${OUT}/dmg_"*
# From one machine to another: a state of the other byte order's core is
# loaded by this one, and the other way round.
if [ -n "${CORE_BIGENDIAN:-}" ]; then
    CFG='map e1m1\n'
    state_run plain --frames 260 --save-state "200:${OUT}/state_le" \
        --dump 250 --out "${OUT}/st_le" > "${OUT}/log" 2>&1
    st_be() {
        rm -rf "${OUT}/save"
        ${BE_RUN} "${OUT}/headless_be" "${CORE_BIGENDIAN}" "${DATA}/id1/pak0.pak" \
            --quiet --save "${OUT}/save" "$@"
    }
    printf '%b' 'map e1m2\n' > "${DATA}/id1/autoexec.cfg"
    { st_be --frames 80 --load-state "20:${OUT}/state_le" --save-state "40:${OUT}/state_be" \
          --dump 250 --out "${OUT}/st_be" \
      && python3 tools/be_compare.py frame "${OUT}/st_be_00250.ppm" "${OUT}/st_le_00250.ppm"; } \
        > "${OUT}/log" 2>&1
    state_ok $? "little-endian into big-endian"
    CFG='map e1m2\n'
    { state_run other --frames 80 --load-state "20:${OUT}/state_be" \
          --dump 250 --out "${OUT}/st_back" \
      && python3 tools/be_compare.py frame "${OUT}/st_back_00250.ppm" "${OUT}/st_le_00250.ppm"; } \
        > "${OUT}/log" 2>&1
    state_ok $? "big-endian into little-endian"
fi
# Somebody plays, and it is the same to him with run-ahead: hurt, among what
# flies and leaves a trail; and with the flame of his own gun
for level in "e1m1 5" "e1m4 5" "e1m8 8"; do
    python3 tools/random_play.py ${level} "${DATA}/id1"
    CFG='exec rp0.cfg\n'
    { state_run played --frames 952 \
      && state_run ahead --frames 950 --run-ahead 1 \
      && same_hashes "${OUT}/played.hash" "${OUT}/ahead.hash" 20 \
      && same_sound "${OUT}/played.wav" "${OUT}/ahead.wav"; } > "${OUT}/log" 2>&1
    state_ok $? "run-ahead, played at random, ${level}"
    rm -f "${DATA}"/id1/rp[0-9]*.cfg
done
# For an upscaler: the gun goes with the view that turns, and what of it moves
# when it fires does so where nothing else moves.
hl_moves() {        # <how> <commands> <frames>
    for h in disabled enabled; do
        SIZE=640x480 HL_SHOW_MOTION=8 HL_SHOW_MOTION_RAW=1 hl_run "${CORE}" open.iso \
            "moves_${h}" "scr_conspeed 9999\nmap hltest2\n${W50}${W10}test_gun\nwait\nwait\n$2" \
            --frames 90 --near 1 --dump "$3" ${UP} ${VK} --opt tyrquake_compute_rendering=${h}
    done
    bad=""
    for n in $(echo "$3" | tr , ' '); do
        m="${OUT}/play/moves"
        if [ "$1" = turns ]; then
            python3 tools/motion_same.py "${m}_enabled_000${n}.mv" "${m}_disabled_000${n}.mv" \
                640 3 all > "${OUT}/log" 2>&1 || bad="${bad} ${n}"
        else
            python3 - "${m}_enabled_000${n}.mv" "${m}_disabled_000${n}.mv" \
                > "${OUT}/log" 2>&1 <<'EOF' || bad="${bad} ${n}"
import struct, sys
found = []
for name in sys.argv[1:]:
    d = struct.unpack("<%df" % (640 * 400 * 2), open(name, "rb").read()[:640 * 400 * 8])
    found.append(sum(abs(d[i]) + abs(d[i + 1]) > 0.5 for i in range(0, len(d), 2)))
print("pixels that moved:", found)
sys.exit(not (min(found) > 1000 and max(found) < 1.5 * min(found)))
EOF
        fi
    done
    [ -z "${bad}" ]
    hl_ok $? "motion, a gun that $1${bad:+:}${bad}"
    rm -f "${OUT}"/play/moves_*
}
hl_moves turns "+left\nwait\nwait\nwait\ntest_shoot\n" 66,70,80
hl_moves fires "wait\nwait\ntest_shoot\n" 67,70
# What only the client knows of is followed as well: a shell that falls, the
# pieces of a pane, bubbles and smoke, which are sprites.
hl_thrown() {       # <what> <arguments...>
    with="$1"; shift
    while read -r told at least part; do
        for h in disabled enabled; do
            want="${with}"
            [ "${with}" = vulkan ] && want="vulkan rasteriser"
            [ ${h} = enabled ] && want="${with} compute"
            SIZE=640x480 hl_run "${CORE}" open.iso thrown \
                "scr_conspeed 9999\nr_drawviewmodel 0\nmap hltest2\n${W60}${told}\n" \
                --frames $((at + 1)) --near 60 --dump "$((at - 1)),${at}" ${UP} "$@" \
                --opt tyrquake_compute_rendering=${h} --expect "${want}" < /dev/null
            hl_ok $? "${told} for the upscaler, ${want}"
            SIZE=640x480 HL_SHOW_MOTION=8 HL_SHOW_MOTION_RAW=1 hl_run "${CORE}" open.iso way \
                "scr_conspeed 9999\nr_drawviewmodel 0\nmap hltest2\n${W60}${told}\n" \
                --frames $((at + 1)) --near 60 --dump "${at}" ${UP} "$@" \
                --opt tyrquake_compute_rendering=${h} < /dev/null
            f=$(printf %05d "${at}")
            python3 tools/motion_check.py "${OUT}/play/thrown_$(printf %05d $((at - 1))).ppm" \
                "${OUT}/play/thrown_${f}.ppm" "${OUT}/play/way_${f}.mv" "${least}" "${part}" \
                > "${OUT}/log" 2>&1
            hl_ok $? "${told}, where it was, ${want}"
            rm -f "${OUT}"/play/thrown_* "${OUT}"/play/way_*
        done
    done <<THROWN
test_shell   75 10000 0.5
test_broken  75 12000 0.85
test_bubbles 75 3900 0.75
test_smoke   75 5500 0.75
THROWN
}
hl_thrown vulkan ${VK}
on_d3d12 hl_thrown direct3d12
# The sky is as far off wherever one walks: for an upscaler it stands still.
sky_still() {       # <what> <from how many pixels on> <name of a .mv>
    python3 - "$3" "$2" > "${OUT}/log" 2>&1 <<'EOF'
import array, sys
v = array.array("f", open(sys.argv[1], "rb").read())[:640 * 360 * 2]
still = sum(abs(v[i]) < 0.03 and abs(v[i + 1]) < 0.03 for i in range(0, len(v), 2))
print("%d pixels stand still, and the furthest goes %.1f" % (still, max(max(v), -min(v))))
sys.exit(still < int(sys.argv[2]))
EOF
    hl_ok $? "the sky stands still, $1"
}
up_sky() {          # <what> <arguments...>
    with="$1"; shift
    for h in disabled enabled; do
        SIZE=640x480 HL_SHOW_MOTION=8 HL_SHOW_MOTION_RAW=1 hl_run "${CORE}" open.iso sky \
            "scr_conspeed 9999\nr_drawviewmodel 0\nmap hltest3\n+lookup\n${W10}${W10}${W10}${W10}-lookup\n+forward\n" \
            --frames 71 --near 2 --dump 70 ${UP} "$@" --opt tyrquake_compute_rendering=${h}
        sky_still "a box, ${with}, compute ${h}" 230000 "${OUT}/play/sky_00070.mv"
        rm -rf "${OUT}/save"
        printf '%b' "scr_conspeed 9999\nr_drawviewmodel 0\nmap e1m2\n+lookup\n${W10}${W10}${W10}${W10}-lookup\n+moveright\n" \
            > "${DATA}/id1/autoexec.cfg"
        HL_SHOW_MOTION=8 HL_SHOW_MOTION_RAW=1 "${HL}" "${CORE}" "${DATA}/id1/pak0.pak" --quiet \
            --save "${OUT}/save" --out "${OUT}/play/sky" --frames 67 --near 2 --dump 66 ${UP} "$@" \
            --opt tyrquake_resolution=640x480 --opt tyrquake_compute_rendering=${h} \
            > /dev/null 2>&1 < /dev/null
        sky_still "two layers, ${with}, compute ${h}" 5000 "${OUT}/play/sky_00066.mv"
        rm -f "${OUT}"/play/sky_*
    done
}
up_sky vulkan ${VK}
on_d3d12 up_sky direct3d12
# The compute renderer's view ripples under water for an upscaler as well, by
# whole pixels: those that take a step have gone by it, and all stand still
# in a frame without one.
up_ripple() {       # <what> <arguments...>
    with="$1"; shift
    printf '%b' "scr_conspeed 9999\nr_drawviewmodel 0\nmap e1m4\n${W10}${W10}god\nnoclip\nnotarget\nsetpos 580 1332 700 5 90 0\n" \
        > "${DATA}/id1/autoexec.cfg"
    HL_SHOW_MOTION=8 HL_SHOW_MOTION_RAW=1 "${HL}" "${CORE}" "${DATA}/id1/pak0.pak" --quiet \
        --save "${OUT}/save" --out "${OUT}/play/rip" --frames 72 --near 8 \
        --dump 66,67,68,69,70,71 ${UP} "$@" --opt tyrquake_resolution=640x480 \
        --opt tyrquake_compute_rendering=enabled > /dev/null 2>&1 < /dev/null
    python3 - "${OUT}"/play/rip_*.mv > "${OUT}/log" 2>&1 <<'EOF'
import array, sys
steps, most = [], 0
for name in sys.argv[1:]:
    v = array.array("f", open(name, "rb").read())
    steps.append(sum(abs(v[i]) > 0.5 or abs(v[i + 1]) > 0.5 for i in range(0, len(v), 2)))
    most = max(most, max(v), -min(v))
print("pixels that take a step:", steps, "the furthest goes %.2f" % most)
sys.exit(len(steps) != 6 or min(steps) > 0 or max(steps) < 20000 or most > 2.5)
EOF
    hl_ok $? "under water the picture has gone as it ripples, ${with}"
    rm -f "${OUT}"/play/rip_*
    # and a model bends there as it does on land: an axe
    printf '%b' "scr_conspeed 9999\nr_lerpmodels 1\nmap e1m4\n${W10}${W10}god\nnoclip\nnotarget\nsetpos 580 1332 700 5 90 0\nimpulse 1\n${W10}${W10}+attack\n" \
        > "${DATA}/id1/autoexec.cfg"
    HL_SHOW_MOTION=8 HL_SHOW_MOTION_RAW=1 "${HL}" "${CORE}" "${DATA}/id1/pak0.pak" --quiet \
        --save "${OUT}/save" --out "${OUT}/play/axe" --frames 78 --near 20 \
        --dump $(seq -s, 60 77) ${UP} "$@" --opt tyrquake_resolution=640x480 \
        --opt tyrquake_compute_rendering=enabled > /dev/null 2>&1 < /dev/null
    python3 - "${OUT}"/play/axe_*.mv > "${OUT}/log" 2>&1 <<'EOF'
import array, sys
most = []
for name in sys.argv[1:]:
    v = array.array("f", open(name, "rb").read())
    most.append(sum(abs(v[i]) > 1.5 or abs(v[i + 1]) > 1.5 for i in range(0, len(v), 2)))
print("pixels that swing:", most)
sys.exit(len(most) != 18 or max(most) < 25000)
EOF
    hl_ok $? "an axe swings under water, ${with}"
    rm -f "${OUT}"/play/axe_*
}
up_ripple vulkan ${VK}
on_d3d12 up_ripple direct3d12
# And where light comes through what is seen, of which depth and motion do not
# say all: smoke, glass and lightning, before the level's own.
hl_through() {      # <what> <arguments...>
    with="$1"; shift
    while read -r told least; do
        for h in disabled enabled; do
            SIZE=640x480 HL_SHOW_MASK=1 hl_run "${CORE}" open.iso "through_${h}" \
                "scr_conspeed 9999\nr_drawviewmodel 0\nmap hltest2\n${W60}${told}\n" \
                --frames 76 --near 60 --dump 75 ${UP} "$@" \
                --opt tyrquake_compute_rendering=${h} < /dev/null
        done
        python3 tools/mask_check.py "${OUT}/play/through_disabled_00075.mask" \
            "${OUT}/play/through_enabled_00075.mask" "${least}" > "${OUT}/log" 2>&1
        hl_ok $? "${told}, seen through, ${with}"
        rm -f "${OUT}"/play/through_*
    done <<THROUGH
test_smoke  54000
test_broken 70000
test_bolts  120000
THROUGH
}
# What stands still does so for an upscaler, the status bar as well.
up_still() {        # <what> <arguments...>
    with="$1"; shift
    for h in disabled enabled; do
        CFG='scr_conspeed 9999\ncl_bob 0\nmap e1m1\n'
        want="${with}"
        [ "${with}" = vulkan ] && want="vulkan rasteriser"
        [ ${h} = enabled ] && want="${with} compute"
        run "a still picture, ${want}" "HL_SHOW_JITTER=1" "$@" ${UP} \
            --opt tyrquake_resolution=640x480 --opt tyrquake_compute_rendering=${h} \
            --frames 77 --near 20 --dump 60,61,62,63,64,65,66,67,68,69,70,71,72,73,74,75 \
            --out "${OUT}/still" --expect "${want}"
        mv "${OUT}/log" "${OUT}/still.log"
        rm -rf "${OUT}/save"
        HL_SHOW_MOTION=8 HL_SHOW_MOTION_RAW=1 "${HL}" "${CORE}" "${DATA}/id1/pak0.pak" --quiet \
            --save "${OUT}/save" "$@" ${UP} --opt tyrquake_resolution=640x480 \
            --opt tyrquake_compute_rendering=${h} --frames 65 --near 20 --dump 60,64 \
            --out "${OUT}/way" > /dev/null 2>&1 < /dev/null
        mv "${OUT}/way_00060.mv" "${OUT}/still_00060.mv"
        mv "${OUT}/way_00064.mv" "${OUT}/still_00064.mv"
        if python3 tools/still_check.py "${OUT}/still.log" "${OUT}/still" 60 75 \
               > "${OUT}/log" 2>&1; then
            echo "ok    it stands still for the upscaler, ${want}"
        else
            echo "FAIL  it stands still for the upscaler, ${want}"
            cat "${OUT}/log"
            fail=1
        fi
        rm -f "${OUT}"/still* "${OUT}"/way_*
    done
    CFG='playdemo demo1\n'
}
up_still vulkan ${VK}
on_d3d12 up_still direct3d12
hl_through vulkan ${VK}
on_d3d12 hl_through direct3d12
HLSHOOT="scr_conspeed 9999\nmap hltest2\n${W50}test_gun\nwait\nwait\nwait\nwait\ntest_shoot\n${W50}+left\n${W10}test_shoot\n"
{ hl_run "${CORE}" open.iso st "${HLSHOOT}" --frames 202 --hashes "${OUT}/played.hash" \
  && hl_run "${CORE}" open.iso st "${HLSHOOT}" --frames 200 --hashes "${OUT}/ahead.hash" --run-ahead 1 \
  && same_hashes "${OUT}/played.hash" "${OUT}/ahead.hash" 20; } > "${OUT}/log2" 2>&1
status=$?; mv "${OUT}/log2" "${OUT}/log"
state_ok ${status} "half-life, run-ahead, a gun's flame"
# Half-Life's game: its library's memory is in the state, the levels left
# behind are, and the way from one to the next is gone twice.
HLSCENE="map hltest1\n+left\n${W100}${W100}test_show\ntest_mark\n"
{ hl_run "${CORE}" open.iso st "${HLSCENE}" --frames 262 --hashes "${OUT}/plain.hash" \
      --save-state "220:${OUT}/state_hl" \
  && hl_run "${CORE}" open.iso st "${HLSCENE}" --frames 260 --hashes "${OUT}/ahead.hash" \
      --run-ahead 2 --state-check 7 \
  && same_hashes "${OUT}/plain.hash" "${OUT}/ahead.hash"; } > "${OUT}/log2" 2>&1
status=$?; mv "${OUT}/log2" "${OUT}/log"
state_ok ${status} "half-life, run-ahead"
# (what stands on the screen there is drawn by the CPU, into memory that the
# GPU copies from: not while it does)
hl_run "${CORE}" open.iso st "map hltest1\n+left\n${W50}test_show\n+attack\n${W50}impulse 101\n${W50}say hello\n" \
    --frames 262 --run-ahead 2 --vulkan --opt tyrquake_renderer=vulkan \
    --opt tyrquake_compute_rendering=enabled --expect "vulkan compute"
state_ok $? "half-life, run-ahead, vulkan compute"
for into in 'disconnect' 'map hltest1'; do
    { hl_run "${CORE}" open.iso st "${into}\n" --frames 90 --hashes "${OUT}/other.hash" \
          --load-state "50:${OUT}/state_hl" \
      && same_hashes "${OUT}/plain.hash" "${OUT}/other.hash" 221; } > "${OUT}/log2" 2>&1
    status=$?; mv "${OUT}/log2" "${OUT}/log"
    state_ok ${status} "half-life, loaded over: ${into}"
done
# (the game hears what he says after that, where another level was)
HLSAYS="map hltest2\n${W100}test_show\n${W50}+left\n"
{ hl_run "${CORE}" open.iso st "${HLSAYS}" --frames 200 --hashes "${OUT}/plain.hash" \
      --save-state "90:${OUT}/state_says" \
  && hl_run "${CORE}" open.iso st "map hltest4\n" --frames 150 --hashes "${OUT}/other.hash" \
      --load-state "50:${OUT}/state_says" \
  && same_hashes "${OUT}/plain.hash" "${OUT}/other.hash" 91; } > "${OUT}/log2" 2>&1
status=$?; mv "${OUT}/log2" "${OUT}/log"
state_ok ${status} "half-life, told something after it is loaded"
rm -f "${OUT}/dmg_"*
{ python3 tools/damaged_states.py "${OUT}/state_hl" 100 "${OUT}/dmg_" \
  && hl_run "${CORE}" open.iso st "map hltest1\n" --frames 650 \
      --load-each "30:${OUT}/dmg_:100:6"; } > "${OUT}/log2" 2>&1
status=$?; mv "${OUT}/log2" "${OUT}/log"
state_ok ${status} "half-life, damaged"
rm -f "${OUT}/dmg_"*
rm -rf "${OUT}/lan"
for i in 0 1 2; do      # (for the link cable, below)
    mkdir -p "${OUT}/lan/${i}"
    cp -r "${OUT}/play/installed/valve" "${OUT}/lan/${i}/valve"
    mkdir -p "${OUT}/lan/${i}/valve/valve"
done
# A saved game of a level with a space in its name ("the Slipgate
# Complex") loads: the state says what is being played after it.
CFG="map e1m1\n${W50}save st1\n${W50}map e1m2\n${W50}load st1\n"
{ state_run saved --frames 200 --save-state "199:${OUT}/state_sav" \
  && python3 -c "
import sys
name = open(sys.argv[1], 'rb').read()[80:144].split(b'\0')[0]
sys.exit(0 if name == b'e1m1' else 'playing %r' % name)
" "${OUT}/state_sav"; } > "${OUT}/log" 2>&1
state_ok $? "after a saved game was loaded"
rm -f "${OUT}"/state_* "${OUT}"/st_*.ppm "${OUT}"/*.hash
CFG='playdemo demo1\n'

# Quake from its own CD, where it is packed in a setup program for DOS
# (tools/quake_disc.py): the same game as the packs in a directory, with the
# disc's music; and one that is damaged does no more than not to be played
q_ok() {            # <status> <what>
    if [ "$1" -eq 0 ]; then
        echo "ok    quake's disc, $2"
    else
        echo "FAIL  quake's disc, $2"
        tail -n 8 "${OUT}/log"
        fail=1
    fi
}
q_run() {           # <content> <name> <arguments...>
    content="$1"; name="$2"; shift 2
    rm -rf "${OUT}/save"
    mkdir -p "${OUT}/save/id1"
    printf 'volume 0\nbgmvolume 1\n' > "${OUT}/save/id1/autoexec.cfg"
    timeout 100 "${HL}" "${CORE}" "${content}" --quiet --save "${OUT}/save" \
        --hashes "${OUT}/q/${name}.hash" "$@" > "${OUT}/log" 2>&1
}
rm -rf "${OUT}/q"
AT=$(python3 tools/quake_disc.py "${DATA}/id1/pak0.pak" "${OUT}/q" 2> "${OUT}/log")
q_ok $? "it is made"
{ q_run "${OUT}/q/id1/pak0.pak" files --frames 100 \
  && q_run "${OUT}/q/disc.cue" disc --frames 100 --wav "${OUT}/q/disc.wav" \
  && same_hashes "${OUT}/q/files.hash" "${OUT}/q/disc.hash"; } >> "${OUT}/log" 2>&1
q_ok $? "it plays as the files do"
python3 -c "
import sys, wave
w = wave.open(sys.argv[1])
d = w.readframes(w.getnframes())
sys.exit('no music' if max(d) == 0 else 0)
" "${OUT}/q/disc.wav" > "${OUT}/log" 2>&1
q_ok $? "its music plays"
# (recorded with its treble raised, as a sheet says or what is beside it)
sed 's/AUDIO$/&\n    FLAGS DCP PRE/' "${OUT}/q/disc.cue" > "${OUT}/q/flags.cue"
cp "${OUT}/q/disc.cue" "${OUT}/q/toc.cue"
printf 'CD_ROM\nTRACK MODE1\nNO PRE_EMPHASIS\nTRACK AUDIO\nPRE_EMPHASIS\n' > "${OUT}/q/toc.toc"
for sheet in flags toc; do
    q_run "${OUT}/q/${sheet}.cue" "${sheet}" --frames 100 --wav "${OUT}/q/${sheet}.wav" \
        && python3 -c "
import struct, sys, wave
def treble(path):
    w = wave.open(path)
    d = struct.unpack('<%dh' % (w.getnframes() * 2), w.readframes(w.getnframes()))[::2]
    return sum(abs(a - b) for a, b in zip(d, d[1:]))
part = treble(sys.argv[2]) / treble(sys.argv[1])
print('%.3f of the treble' % part)
sys.exit(not 0.5 < part < 0.95)
" "${OUT}/q/disc.wav" "${OUT}/q/${sheet}.wav" > "${OUT}/log" 2>&1
    q_ok $? "its treble is lowered, ${sheet}"
done
bad=""
for i in $(seq 40); do
    python3 -c "
import random, sys
bin, at, n, out = sys.argv[1], int(sys.argv[2]), int(sys.argv[3]), sys.argv[4]
r, d = random.Random(n), bytearray(open(bin, 'rb').read())
for _ in range(1 + n % 4):
    d[at + r.randrange((2000, len(d) - at)[n & 1])] = r.randrange(256)
if n % 5 == 0:
    d = d[:at + r.randrange(len(d) - at)]
open(out + '/bad.bin', 'wb').write(d)
open(out + '/bad.cue', 'w').write(open(bin[:-3] + 'cue').read().replace('disc.bin', 'bad.bin'))
" "${OUT}/q/disc.bin" "${AT}" "${i}" "${OUT}/q" > "${OUT}/log" 2>&1
    q_run "${OUT}/q/bad.cue" bad --frames 20
    [ $? -le 1 ] || bad="${bad} ${i}"
done
[ -z "${bad}" ]
q_ok $? "damaged ones are survived${bad:+:}${bad}"
rm -rf "${OUT}/q"

# A game of Hexen II's: a very small one, made here out of the test data
# (tools/hexen2_game.py).  Its things are drawn alike by every renderer; it
# goes to another level and back, is saved and loaded, starts from a disc,
# and its save states are as exact as Quake's.
h2_run() {          # <content> <name> <commands> <arguments...>
    content="$1"; name="$2"; cmds="$3"; shift 3
    [ -n "${KEEP_SAVE:-}" ] || rm -rf "${OUT}/save"
    mkdir -p "${OUT}/save/data1"
    printf '%b' "${cmds}" > "${OUT}/save/data1/autoexec.cfg"
    "${HL}" "${CORE}" "${OUT}/h2/${content}" --quiet --save "${OUT}/save" \
        --opt tyrquake_resolution=320x240 --out "${OUT}/h2/${name}" \
        --hashes "${OUT}/h2/${name}.hash" "$@" > "${OUT}/log" 2>&1
}
h2_ok() {           # <status> <what>
    if [ "$1" -eq 0 ]; then
        echo "ok    hexen ii game, $2"
    else
        echo "FAIL  hexen ii game, $2"
        tail -n 8 "${OUT}/log"
        fail=1
    fi
}
rm -rf "${OUT}/h2"
python3 tools/hexen2_game.py "${DATA}/id1/pak0.pak" "${OUT}/h2" > "${OUT}/log" 2>&1
h2_ok $? "its files are made"
H2="data1/pak0.pak"
H2LOOK="scr_conspeed 9999\nmap test1\n${W10}${W10}impulse 5\n${W10}impulse 6\n"
h2_run "${H2}" sw "${H2LOOK}" --frames 61 --near 2 --dump 60 --expect software
h2_ok $? "software"
h2_near() {         # <expected> <percent> <arguments...>
    how="$1"; part="$2"; shift 2
    h2_run "${H2}" hw "${H2LOOK}" --frames 61 --near 2 --dump 60 --expect "${how%%,*}" "$@" \
        && python3 tools/frames_near.py "${OUT}/h2/sw_00060.ppm" "${OUT}/h2/hw_00060.ppm" \
            "${part}" > "${OUT}/log" 2>&1 \
        && python3 - "${OUT}/h2/sw_00060.ppm" "${OUT}/h2/hw_00060.ppm" > "${OUT}/log" 2>&1 <<'EOF'
import sys
# the one that is seen through has as much light on it
a, b = (sum(sum(d[(y * 320 + 100) * 3:(y * 320 + 134) * 3]) for y in range(105, 135)) / 3060.0
        for d in (open(p, "rb").read().split(b"\n", 3)[3] for p in sys.argv[1:]))
print("what is seen through: %.1f, and %.1f here" % (a, b))
sys.exit(b < a * 0.92)
EOF
    h2_ok $? "${how}"
}
# (its large thing is lit past what the texture has, which these round off)
h2_near "vulkan rasteriser" 8 ${VK}
h2_near "vulkan compute"    1 ${VK} --opt tyrquake_compute_rendering=enabled
h2_near "opengl"            8 --glcore --opt tyrquake_renderer=opengl
h2_near "opengl, fixed"     8 --gl --opt tyrquake_renderer=opengl --opt tyrquake_gl_mode=fixed
on_metal h2_near "metal" 8
on_d3d9 h2_near "d3d9" 8
on_d3d11 h2_near "d3d11" 8
on_d3d12 h2_near "d3d12" 8
# An upscaler is told how its particles fly, and that what is over the view
# stays where it is while the eye turns.
h2_told() {         # <name> <commands> <arguments...>
    name="$1"; cmds="$2"; shift 2
    rm -rf "${OUT}/save"
    mkdir -p "${OUT}/save/data1"
    printf '%b' "scr_conspeed 9999\nmap test1\n${W10}${W10}${cmds}\n" \
        > "${OUT}/save/data1/autoexec.cfg"
    "${HL}" "${CORE}" "${OUT}/h2/${H2}" --quiet --save "${OUT}/save" ${UP} \
        --opt tyrquake_resolution=640x480 --opt tyrquake_compute_rendering=${how} \
        --out "${OUT}/h2/${name}" "$@" > "${OUT}/log" 2>&1
}
h2_moves() {        # <what> <arguments...>
    with="$1"; shift
    for how in disabled enabled; do
        want="${with}"
        [ "${with}" = vulkan ] && want="vulkan rasteriser"
        [ ${how} = enabled ] && want="${with} compute"
        export HL_SHOW_JITTER=1
        h2_told fly "impulse 5" "$@" --frames 69 --near 69 \
            --dump 60,61,62,63,64,65,66,67,68 --expect "${want}"
        h2_ok $? "particles for the upscaler, ${with}, compute ${how}"
        unset HL_SHOW_JITTER
        cp "${OUT}/log" "${OUT}/h2/fly_log"
        # (what the validation layer says to these: see "motion, the picture")
        export HL_SHOW_MOTION=8 HL_SHOW_MOTION_RAW=1
        h2_told way "impulse 5" "$@" --frames 69 --near 69 --dump 61,62,63,64,65,66,67,68
        h2_told "bar_${how}" "+left" "$@" --frames 72 --near 2 --dump 50,70
        unset HL_SHOW_MOTION HL_SHOW_MOTION_RAW
        was="" now="" way=""
        for f in 61 62 63 64 65 66 67 68; do
            was="${was:+${was},}${OUT}/h2/fly_000$((f-1)).ppm"
            now="${now:+${now},}${OUT}/h2/fly_000${f}.ppm"
            way="${way:+${way},}${OUT}/h2/way_000${f}.mv"
        done
        # (few, and two pixels large: all of these frames together)
        python3 tools/motion_check.py "${was}" "${now}" "${way}" 30 0.75 \
            "${OUT}/h2/fly_log" > "${OUT}/log" 2>&1
        h2_ok $? "particles, where they were, ${with}, compute ${how}"
        rm -f "${OUT}"/h2/fly_* "${OUT}"/h2/way_*
    done
    for f in 50 70; do
        python3 tools/motion_same.py "${OUT}/h2/bar_disabled_000${f}.mv" \
            "${OUT}/h2/bar_enabled_000${f}.mv" 640 0.5 all > "${OUT}/log" 2>&1
        h2_ok $? "the status bar stays, ${with}, frame ${f}"
    done
    rm -f "${OUT}"/h2/bar_*
}
h2_moves vulkan ${VK}
on_d3d12 h2_moves direct3d12
# What the program leaves to the level is seen through as it says there, and
# one that goes round the eyes shows its outside alone
H2STILL="scr_conspeed 9999\nr_drawviewmodel 0\nmap test3\n"
h2_run "${H2}" none "${H2STILL}r_drawentities 0\n" --frames 41 --near 2 --dump 40
h2_still() {        # <expected> <arguments...>
    how="$1"; shift
    h2_run "${H2}" still "${H2STILL}" --frames 41 --near 2 --dump 40 --expect "${how%%,*}" "$@" \
        && python3 - "${OUT}/h2/none_00040.ppm" "${OUT}/h2/still_00040.ppm" > "${OUT}/log" 2>&1 <<'EOF'
import sys
a, b = (open(p, "rb").read().split(b"\n", 3)[3] for p in sys.argv[1:])
at = [120 * 320 * 3 // 2 + 160 * 3 + dy * 960 + dx * 3 for dy in range(-20, 21) for dx in range(-20, 21)]
def fit(at):
    p, q = [a[i + 1] for i in at], [b[i + 1] for i in at]
    mp, mq = sum(p) / len(p), sum(q) / len(q)
    return (sum((x - mp) * (y - mq) for x, y in zip(p, q)) / max(sum((x - mp) ** 2 for x in p), 1), mp, mq)
through, before, now = fit(at)
edge = [y * 960 + x * 3 for y in range(20, 150, 3) for x in (4, 8, 12, 308, 312, 316)]
beside = sum(abs(a[i + 1] - b[i + 1]) for i in edge) / len(edge)
print("%.2f of what is behind it is seen, %.1f to %.1f; %.1f beside it" % (through, before, now, beside))
sys.exit(not (0.5 < through < 0.8 and now > before + 5 and beside < 8))
EOF
    h2_ok $? "what is left to the level, ${how}"
}
h2_still software
h2_still "vulkan rasteriser" ${VK}
h2_still "vulkan compute"    ${VK} --opt tyrquake_compute_rendering=enabled
h2_still "opengl"            --glcore --opt tyrquake_renderer=opengl
h2_still "opengl, fixed"     --gl --opt tyrquake_renderer=opengl --opt tyrquake_gl_mode=fixed
on_metal h2_still "metal"
on_d3d9 h2_still "d3d9"
on_d3d11 h2_still "d3d11"
on_d3d12 h2_still "d3d12"
# Water of its own that is seen through: the floor is there under a third of
# it (once: a level has both sides of it), and the rest stays as it was
H2WATER="scr_conspeed 9999\nr_drawviewmodel 0\nmap test4\nwait\nwait\nnoclip\n+lookdown\n${W10}wait\nwait\n-lookdown\n"
h2_water() {        # <expected> <arguments...>
    how="$1"; shift
    h2_run "${H2}" solid "r_transwater 0\n${H2WATER}" --frames 51 --near 2 --dump 45 --expect "${how%%,*}" "$@" \
        && h2_run "${H2}" water "r_transwater 1\n${H2WATER}" --frames 51 --near 2 --dump 45 --expect "${how%%,*}" "$@" \
        && python3 - "${OUT}/h2/solid_00045.ppm" "${OUT}/h2/water_00045.ppm" > "${OUT}/log" 2>&1 <<'EOF'
import sys
a, b = (open(p, "rb").read().split(b"\n", 3)[3] for p in sys.argv[1:])
def green(d, rows):
    return sum(d[i + 1] - d[i + 2] for y in rows for i in range(y * 960 + 300, y * 960 + 660, 3)) / 120.0 / len(rows)
solid, through = green(a, range(130, 170)), green(b, range(130, 170))
beside = sum(abs(x - y) for x, y in zip(a[20 * 960:110 * 960], b[20 * 960:110 * 960])) / (90 * 960)
floor = sum(b[130 * 960:170 * 960]) / (40 * 960)
print("green %.1f to %.1f, %.1f in all; %.2f beside it" % (solid, through, floor, beside))
sys.exit(not (0.35 * solid < through < 0.63 * solid and floor > 12 and beside < 0.5))
EOF
    h2_ok $? "water that is seen through, ${how}"
    # (its waves are where the software renderer has them; but there are none
    # without a shader)
    case "${how}" in
        software) cp "${OUT}/h2/solid_00045.ppm" "${OUT}/h2/waves.ppm" ;;
        *fixed)   ;;
        *)  python3 tools/frames_near.py "${OUT}/h2/waves.ppm" "${OUT}/h2/solid_00045.ppm" \
                12 16 60,125,180,43 > "${OUT}/log" 2>&1
            h2_ok $? "the waves of water, ${how}" ;;
    esac
}
h2_water software
h2_water "vulkan rasteriser" ${VK}
h2_water "vulkan compute"    ${VK} --opt tyrquake_compute_rendering=enabled
h2_water "opengl"            --glcore --opt tyrquake_renderer=opengl
h2_water "opengl, fixed"     --gl --opt tyrquake_renderer=opengl --opt tyrquake_gl_mode=fixed
on_metal h2_water "metal"
h2_run_ok() { h2_ok "$@"; }
h2_exact() {        # <what> <commands> <frame>
    SEEN="--frames $(($3+1)) --near 2 --dump $3"
    rm -f "${OUT}"/h2/exact_*
    h2_run "${H2}" exact_sw "$2" ${SEEN} --opt tyrquake_renderer=software
    exact h2_run h2 exact "$1" "${H2}" exact_cs "$2" ${SEEN} ${VK}
    on_d3d12 exact h2_run h2 exact "$1" "${H2}" exact_cs "$2" ${SEEN}
}
h2_exact "its things"      "${H2LOOK}" 60
# (nor is one of them brighter than the first of the light's rows)
h2_exact "its things, shining" "r_lightdither 1\nr_phongshading 2\n${H2LOOK}" 60
# What light comes through, one before another and each over itself
h2_exact "seen through"     "scr_conspeed 9999\nr_drawviewmodel 0\nmap test5\n" 40
h2_exact "what is left to the level" "${H2STILL}" 40
h2_exact "water of its own" "r_transwater 1\n${H2WATER}" 45
on_d3d9 h2_water "d3d9"
on_d3d11 h2_water "d3d11"
on_d3d12 h2_water "d3d12"
H2TRIP="map test1\n${W10}invright\ninvright\ninvuse\n${W10}save a\n${W10}changelevel2 test2 there\n${W10}${W10}save b\n${W10}changelevel2 test1 here\n${W10}${W10}save c\n${W10}load b\n${W10}${W10}save d\n"
{ h2_run "${H2}" trip "${H2TRIP}" --frames 220 \
  && python3 - "${OUT}/save/data1" <<'EOF'
import re, sys
def read(name):
    head, text = {}, open("%s/%s.sav" % (sys.argv[1], name), encoding="latin1").read()
    head["map"] = text.split("\n")[3]
    kept = re.findall(r"\n(test\d)\n\d+\n(.*?)(?=\ntest\d\n\d+\n|\Z)", text, re.S)
    now = next(t for n, t in kept if n == head["map"])
    me = re.search(r"\n1\n\{\n(.*?)\n\}", now, re.S)[1]
    head.update(re.findall(r'"(\w+)" "(.*?)"', me))
    head["levels"] = len(kept)
    head["things"] = now.count('"thing_think"')
    return head
a, b, c, d = (read(n) for n in "abcd")
for s in (a, b, c, d):
    print({k: s.get(k) for k in ("map", "levels", "things", "health", "cnt_torch", "origin")})
f = lambda s, k: float(s.get(k, 0))
ok = (a["map"] == c["map"] == "test1" and b["map"] == d["map"] == "test2"
      and b["levels"] == c["levels"] == d["levels"] == 2
      and all(s["things"] == 4 for s in (a, b, c, d))
      and [f(s, "health") for s in (a, b, c, d)] == [100, 99, 98, 99]
      and [f(s, "cnt_torch") for s in (a, b, c, d)] == [2] * 4)
sys.exit(not ok)
EOF
} >> "${OUT}/log" 2>&1
h2_ok $? "to another level and back, saved and loaded"
H2PLAY="${H2TRIP}impulse 5\n${W10}impulse 6\n+attack\n+left\n${W10}impulse 8\n"
{ h2_run "${H2}" plain "${H2PLAY}" --frames 302 --save-state "250:${OUT}/h2/state" \
  && h2_run "${H2}" ahead "${H2PLAY}" --frames 300 --run-ahead 2 --state-check 7 \
  && same_hashes "${OUT}/h2/plain.hash" "${OUT}/h2/ahead.hash" >> "${OUT}/log" 2>&1; }
h2_ok $? "run-ahead"
for into in 'disconnect' 'map test1'; do
    { h2_run "${H2}" other "${into}\n" --frames 100 --load-state "60:${OUT}/h2/state" \
      && python3 - "${OUT}/h2/plain.hash" "${OUT}/h2/other.hash" >> "${OUT}/log" 2>&1 <<'EOF'
import sys
a, b = ([l.split()[1] for l in open(p)] for p in sys.argv[1:])
at = a.index(b[-1]) if b[-1] in a else -1
print("the last picture is number %d of the first run" % at)
sys.exit(at < 0 or a[at - 30:at] != b[-31:-1])
EOF
    }
    h2_ok $? "a state, loaded over: ${into}"
done
h2_run disc.iso disc "${H2LOOK}" --frames 61 --near 2 --dump 60 \
    && cmp -s "${OUT}/h2/sw_00060.ppm" "${OUT}/h2/disc_00060.ppm"
h2_ok $? "from a disc"
h2_run "${H2}" class "playerclass 3\nmap test1\n" --frames 30 \
    && grep -q '_cl_playerclass "3' "${OUT}/save/data1/config.cfg"
h2_ok $? "a class is chosen before the game"
# as a .cue sheet has it, in one file, in many, and with sectors of two sizes:
# the picture, and the level's music, which is the third track
for sheet in one many mixed; do
    h2_run ${sheet}.cue ${sheet} "volume 0\nmap test1\nbgmvolume 1\n" --frames 200 \
        --wav "${OUT}/h2/${sheet}.wav" \
        && h2_run ${sheet}.cue ${sheet} "${H2LOOK}" --frames 61 --near 2 --dump 60 \
        && cmp -s "${OUT}/h2/sw_00060.ppm" "${OUT}/h2/${sheet}_00060.ppm" \
        && python3 - "${OUT}/h2/${sheet}.wav" > "${OUT}/log" 2>&1 <<'EOF'
import struct, sys
data = open(sys.argv[1], "rb").read()[44 + 44100 * 4:44 + 44100 * 8]
left = struct.unpack("<%dh" % (len(data) // 2), data)[::2]
ups = sum(a < 0 <= b for a, b in zip(left, left[1:]))
print("%d Hz, up to %d" % (ups, max(left)))
sys.exit(not (1045 <= ups <= 1055 and max(left) > 2000))
EOF
    h2_ok $? "from a .cue sheet and its music, ${sheet}"
done
# The level's MIDI tune where there are no tracks (tools/midi_test.py): with
# the core's instruments, with a SoundFont in the system directory, and from
# a directory whose files are named with capitals, as the game's disc has
# them; and damaged tunes and fonts
MUSIC="volume 0\nbgmvolume 1\nmap test1\n"
mkdir -p "${OUT}/h2/font"
python3 tools/midi_test.py font "${OUT}/h2/font/Sine.SF2"
midi_heard() {      # <content> <name> <system directory> <what is asked>
    h2_run "$1" "$2" "${MUSIC}" --frames 480 --near 0 --sys "$3" --wav "${OUT}/h2/$2.wav" \
        && python3 tools/midi_test.py heard "${OUT}/h2/$2.wav" ${4:-} > "${OUT}/log" 2>&1
}
midi_heard "${H2}" midi "${OUT}/h2/none"
h2_ok $? "its MIDI music"
midi_heard "${H2}" font "${OUT}/h2/font" pure
h2_ok $? "its MIDI music, with a SoundFont"
midi_heard caps/data1/pak0.pak caps "${OUT}/h2/none"
h2_ok $? "from files with capitals in their names"
# The mission pack is nothing without the game, and says so
mkdir -p "${OUT}/h2/lone/portals"
cp "${OUT}/h2/caps/data1/"* "${OUT}/h2/lone/portals/"
mv "${OUT}/h2/lone/portals/pak0.pak" "${OUT}/h2/lone/portals/pak3.pak"
python3 - "${OUT}/h2/lone/portals/pak3.pak" <<'EOF'
import sys
d = open(sys.argv[1], "rb").read()
open(sys.argv[1], "wb").write(d.replace(b"gfx.wad\0", b"gfx.no_\0"))
EOF
h2_run lone/portals/pak3.pak lone "" --frames 5
grep -q "needs Hexen II's disc" "${OUT}/log"
h2_ok $? "the mission pack alone says what is missing"
python3 tools/midi_test.py damaged "${OUT}/h2/data1/midi" 40
cmds="${MUSIC}"
i=0
while [ $i -lt 40 ]; do
    cmds="${cmds}music bad${i}\n${W10}"
    i=$((i + 1))
done
h2_run "${H2}" bad "${cmds}" --frames 440 --near 0 --sys "${OUT}/h2/none"
status=$?
i=0
while [ $status -eq 0 ] && [ $i -lt 40 ]; do
    h2_run "${H2}" bad "${MUSIC}" --frames 30 --near 0 --sys "${OUT}/h2/data1/midi/bad${i}"
    status=$?
    i=$((i + 3))
done
h2_ok $status "damaged MIDI tunes and SoundFonts"
rm -rf "${OUT}/h2/data1/midi" "${OUT}/h2/caps" "${OUT}/h2/lone"
rm -rf "${OUT}/damaged"
mkdir -p "${OUT}/damaged"
python3 - "${OUT}" <<'EOF'
import random, sys
out = sys.argv[1]
rnd = random.Random(3)
for i in range(60):
    d = bytearray(open(out + "/h2/%s.cue" % ("one", "many")[i & 1], "rb").read())
    if i % 5 == 0:
        d = d[:rnd.randrange(len(d))]
    for _ in range(rnd.choice((1, 3, 12))):
        if d:
            d[rnd.randrange(len(d))] = rnd.choice(b"0123456789:\" /\n\0\xffA")
    open(out + "/h2/bad%02d.cue" % i, "wb").write(d)
EOF
bad=""
for i in $(seq -w 0 59); do
    timeout 60 "${HL}" "${CORE}" "${OUT}/h2/bad${i}.cue" --quiet --save "${OUT}/save" \
        --frames 20 > "${OUT}/log" 2>&1
    [ $? -le 1 ] || bad="${bad} ${i}"
done
[ -z "${bad}" ]
h2_ok $? "damaged .cue sheets are survived${bad:+:}${bad}"
rm -f "${OUT}/dmg_"*
{ python3 tools/damaged_states.py "${OUT}/h2/state" 100 "${OUT}/dmg_" \
  && h2_run "${H2}" dmg "map test1\n" --frames 650 --load-each "30:${OUT}/dmg_:100:6"; } \
    > /dev/null 2>&1
h2_ok $? "damaged states"
rm -f "${OUT}/dmg_"*
if [ -f "${OUT}/save/data1/b.sav" ] || h2_run "${H2}" trip "${H2TRIP}" --frames 220; then
    cp "${OUT}/save/data1/b.sav" "${OUT}/h2/b.sav"
fi
h2_damaged() {      # <what> <file in the pack, or a saved game> <count> <commands>
    bad=""
    python3 - "$@" "${OUT}/h2" "${OUT}/damaged" > "${OUT}/log" 2>&1 <<'EOF' || bad="(none made)"
import os, random, shutil, struct, sys
sys.path.insert(0, "tools")
sys.dont_write_bytecode = True
import hexen2_game
what, name, count, cmds, src, out = sys.argv[1:]
shutil.rmtree(out, ignore_errors=True)
pack = src + "/data1/pak0.pak"
saved = name.endswith(".sav")
data = open(src + "/" + name, "rb").read() if saved else hexen2_game.read_pack(pack)[name]
rnd = random.Random(7)
for i in range(int(count)):
    d = bytearray(data)
    if i % 6 == 0:
        d = d[:rnd.randrange(len(d))]
    for _ in range(rnd.choice((1, 4, 30))):
        at = rnd.randrange(min(len(d), 400) if i % 3 == 1 else len(d)) if d else 0
        if i % 2:
            d[at:at + 1] = bytes([rnd.randrange(256)])
        else:
            d[at & ~3:(at & ~3) + 4] = struct.pack("<i", rnd.choice((-1, 0, 0x7fffffff, -0x80000000, 65536)))
    to = "%s/%03d" % (out, i)
    os.makedirs(to + "/data1"); os.makedirs(to + "/save/data1")
    os.symlink(os.path.abspath(pack), to + "/data1/pak0.pak")
    if saved:
        open(to + "/save/data1/b.sav", "wb").write(d)
    else:
        open(to + "/data1/pak1.pak", "wb").write(hexen2_game.write_pack({name: bytes(d)}))
    open(to + "/save/data1/autoexec.cfg", "w").write(cmds.encode().decode("unicode_escape"))
EOF
    bad="${bad}$(find "${OUT}/damaged" -mindepth 1 -maxdepth 1 -type d | sort \
        | HL="${HL}" CORE="${CORE}" xargs -P "$(nproc)" -I '{}' sh -c '
            timeout 60 "${HL}" "${CORE}" "$1/data1/pak0.pak" --quiet \
                --save "$1/save" --frames 60 > "$1/log" 2>&1
            [ $? -le 1 ] || printf " %s" "${1##*/}"' sh '{}')"
    [ -z "${bad}" ]
    h2_ok $? "damaged $1 is survived${bad:+:}${bad}"
}
H2DMG="map test1\nwait\nwait\nimpulse 5\nwait\n${W10}impulse 7\n"
h2_damaged "game program" progs.dat 80 "${H2DMG}"
h2_damaged "level"        maps/test1.bsp 40 "${H2DMG}"
h2_damaged "model"        models/test.mdl 40 "${H2DMG}"
h2_damaged "saved game"   b.sav 60 "load b\n"
rm -rf "${OUT}/damaged"

# One game behind another in a core that stays loaded, as one does that is
# linked into its frontend: each is played alone and behind each of the
# others (and behind packs that are none), and is the same in every frame
# and sample.  Those before it have settings of their own, play among
# several and are put away in the middle of it.
mkdir -p "${OUT}/turns/data1"
printf 'none' > "${OUT}/turns/data1/pak0.pak"
if ! python3 tools/mission_packs.py "${DATA}/id1/pak0.pak" "${OUT}/turns/packs" > "${OUT}/log" 2>&1; then
    echo "FAIL  the mission packs' stand-ins are made"
    cat "${OUT}/log"
    fail=1
fi
turn_file() {
    case "$1" in
        quake) echo "${DATA}/id1/pak0.pak" ;;
        halflife) echo "${OUT}/play/installed/valve/pak0.pak" ;;
        halflife-disc) echo "${OUT}/play/disc.iso" ;;
        hexen2) echo "${OUT}/h2/data1/pak0.pak" ;;
        hipnotic|rogue) echo "${OUT}/turns/packs/$1/pak0.pak" ;;
        roguelikes) echo "${OUT}/turns/roguelikes/id1/pak0.pak" ;;
        none) echo "${OUT}/turns/data1/pak0.pak" ;;
    esac
}
turn_run() {        # <name> <game> <arguments...>
    name="$1"; game="$2"; shift 2
    rm -rf "${OUT}/turns/save" "${OUT}/turns/save_before"
    for dir in id1 valve data1 hipnotic rogue; do
        mkdir -p "${OUT}/turns/save/${dir}" "${OUT}/turns/save_before/${dir}"
    done
    printf 'map start\n' > "${OUT}/turns/save/id1/autoexec.cfg"
    for dir in hipnotic rogue; do   # (with all that is in the status bar)
        printf "map start\n${W10}give 6\ngive 6a\ngive 7\ngive 9\ngive 0\ngive n 90\n" > "${OUT}/turns/save/${dir}/autoexec.cfg"
        cp "${OUT}/turns/save/${dir}/autoexec.cfg" "${OUT}/turns/save_before/${dir}/"
    done
    printf 'map hltest1\n' > "${OUT}/turns/save/valve/autoexec.cfg"
    printf 'map test1\n' > "${OUT}/turns/save/data1/autoexec.cfg"
    ODD="${W10}+left\n+attack\n+mlook\nimpulse 9\nchase_active 1\nv_idlescale 5\nr_fullbright 1\nscr_viewsize 60\nfov 120\ngamma 0.5\nsv_gravity 100\nbgmvolume 0.2\n${W10}menu_options\n"
    printf "maxplayers 4\nlisten 1\ndeathmatch 1\nmap start\n${ODD}" > "${OUT}/turns/save_before/id1/autoexec.cfg"
    printf "map hltest1\n${ODD}" > "${OUT}/turns/save_before/valve/autoexec.cfg"
    printf "map test1\n${ODD}" > "${OUT}/turns/save_before/data1/autoexec.cfg"
    "${HL}" "${CORE}" "$(turn_file "${game}")" --quiet --save "${OUT}/turns/save" \
        --opt tyrquake_resolution=320x240 --out "${OUT}/turns/${name}" --frames 80 \
        --hashes "${OUT}/turns/${name}.hash" ${sound:+--wav "${OUT}/turns/${name}.wav"} "$@" \
        > "${OUT}/log" 2>&1
}
turns() {           # <how> <arguments...>
    how="$1"; shift
    case "${HL}" in     # (those for Windows listen to nothing)
        *_d3d*) sound="" ;;
        *) sound=1 ;;
    esac
    for game in ${TURN_GAMES}; do
        bad=""
        turn_run alone "${game}" "$@" || { bad=" alone"; cp "${OUT}/log" "${OUT}/turns/log"; }
        for turns in "quake:60" "halflife:60" "halflife-disc:60" "hexen2:60" \
                     "hipnotic:60 rogue:60" "none:0 quake:0 hexen2:1 halflife:2 quake:3" \
                     "other quake:30 hexen2:30"; do
            before=""; opt=tyrquake_resolution=640x480
            # (those on another renderer)
            case "${turns}" in "other "*) turns="${turns#* }"; opt="tyrquake_renderer=${OTHER}" ;; esac
            for t in ${turns}; do
                before="${before} --before ${t#*:}:$(turn_file "${t%:*}")"
            done
            turn_run behind "${game}" "$@" ${before} --before-opt "${opt}" \
                && cmp "${OUT}/turns/alone.hash" "${OUT}/turns/behind.hash" >> "${OUT}/log" 2>&1 \
                && { [ -z "${sound}" ] \
                    || cmp "${OUT}/turns/alone.wav" "${OUT}/turns/behind.wav" >> "${OUT}/log" 2>&1; } \
                || { bad="${bad} behind(${turns})"; cp "${OUT}/log" "${OUT}/turns/log"; }
        done
        if [ -z "${bad}" ]; then
            echo "ok    one game behind another, ${game}, ${how}"
        else
            echo "FAIL  one game behind another, ${game}, ${how}:${bad}"
            tail -n 8 "${OUT}/turns/log"
            fail=1
        fi
    done
}
TURN_GAMES="quake halflife hexen2 hipnotic rogue"
OTHER=vulkan
turns "software" --vulkan --opt tyrquake_renderer=software --expect software
OTHER=software
# Quake itself in a directory below one whose name has a mission pack's in it
mkdir -p "${OUT}/turns/roguelikes"
cp -r "${OUT}/turns/packs/id1" "${OUT}/turns/roguelikes/id1"
if turn_run below roguelikes --opt tyrquake_renderer=software --expect software; then
    echo "ok    Quake below a directory called roguelikes"
else
    echo "FAIL  Quake below a directory called roguelikes"
    tail -n 5 "${OUT}/log"
    fail=1
fi
TURN_GAMES="quake halflife hexen2"
turns "software, float sound" --opt tyrquake_renderer=software --expect software --float-audio
turns "vulkan rasteriser" ${VK} --expect "vulkan rasteriser"
turns "vulkan compute" ${VK} --opt tyrquake_compute_rendering=enabled --expect "vulkan compute"
turns "opengl" --gl --opt tyrquake_renderer=opengl --expect opengl
on_deko3d turns "deko3d"
on_metal turns "metal"
on_d3d9 turns "d3d9"
on_d3d11 turns "d3d11"
on_d3d12 turns "d3d12"
# The frontend's Restart begins a new game for one, whichever game it is.
restart() {         # <name> <content> <game directory> <a level> <the first level>
    status=0
    for how in "map $4" "map $5"; do
        rm -rf "${OUT}/save"; mkdir -p "${OUT}/save/$3"
        printf 'scr_conspeed 9999\nr_drawviewmodel 0\n%s\n' "${how}" > "${OUT}/save/$3/autoexec.cfg"
        again="--frames 161 --dump 160 --out ${OUT}/again"
        [ "${how}" = "map $4" ] || again="--frames 121 --dump 120 --out ${OUT}/first"
        [ "${how}" != "map $4" ] || again="${again} --reset 40"
        "${HL}" "${CORE}" "$2" --quiet --save "${OUT}/save" --opt tyrquake_renderer=software \
            --opt tyrquake_resolution=320x240 --near 1 ${again} > "${OUT}/log" 2>&1 || status=1
    done
    python3 tools/frames_near.py "${OUT}/again_00160.ppm" "${OUT}/first_00120.ppm" 5 \
        >> "${OUT}/log" 2>&1 || status=1
    rm -f "${OUT}/again_00160.ppm" "${OUT}/first_00120.ppm"
    if [ ${status} = 0 ]; then echo "ok    restarted, $1"
    else echo "FAIL  restarted, $1"; tail -n 5 "${OUT}/log"; fail=1; fi
}
: > "${DATA}/id1/autoexec.cfg"
restart quake       "${DATA}/id1/pak0.pak"        id1   e1m3    start
restart "hexen ii"  "${OUT}/h2/data1/pak0.pak"    data1 test2   demo1
restart "half-life" "${OUT}/play/open.iso"          valve hltest2 hltest1

rm -rf "${OUT}/turns" "${OUT}/play" "${OUT}/h2"

# The heap and the cache with too little of them (see the test).
if ${CC:-cc} -O1 -o "${OUT}/zone_test" tools/zone_test.c common/zone.c \
       -Icommon -Ilibretro-common/include -DNQ_HACK -DINLINE=inline \
       > "${OUT}/log" 2>&1 && "${OUT}/zone_test" >> "${OUT}/log" 2>&1; then
    echo "ok    heap and cache, out of memory"
else
    echo "FAIL  heap and cache, out of memory"
    tail -n 12 "${OUT}/log"
    fail=1
fi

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
# What writes the vertices of models and particles.
HWK="tools/hw_kernel_test.c -Icommon -Ilibretro-common/include -DNQ_HACK -DINLINE=inline -lm"
${CC:-cc} -O2 -o "${OUT}/hw_kernel_test" ${HWK} \
    && kernel_test "entity vertices, vector" "${OUT}/hw_kernel_test"
${CC:-cc} -O2 -DHW_KERNEL_NO_SIMD -o "${OUT}/hw_kernel_plain" ${HWK} \
    && kernel_test "entity vertices, plain" "${OUT}/hw_kernel_plain"
# The same for music that is started, paused, resumed, turned down,
# stopped and started again: a test tone, made here.
WAITS=$(i=0; while [ $i -lt 37 ]; do printf 'wait\\n'; i=$((i+1)); done)
mkdir -p "${DATA}/id1/music"
if "${OUT}/snd_kernel_test" tone "${DATA}/id1/music/citone.wav"; then
    CFG="volume 0\\nbgmvolume 1\\nmap e1m1\\n${WAITS}music_loop 1\\nmusic citone\\n${WAITS}music_pause\\n${WAITS}music_resume\\n${WAITS}bgmvolume 0.3\\n${WAITS}music_stop\\n${WAITS}music citone\\n${WAITS}bgmvolume 0\\n"
    run "sound, no steps in the music"  "" --frames 360 --float-audio --expect-smooth
    # Tracks that go before the one before them is over, at any place of it
    CFG="volume 0\\nbgmvolume 1\\nmap e1m1\\n${WAITS}music_loop 1\\n$(i=0; while [ $i -lt 40 ]; do
        printf 'music citone\\nwait\\n'; i=$((i+1)); done)"
    run "sound, one track right after another" "" --frames 200 --expect-smooth \
        --wav "${OUT}/after.wav"
    python3 -c "
import struct, sys, wave
w = wave.open(sys.argv[1])
d = struct.unpack('<%dh' % (w.getnframes() * 2), w.readframes(w.getnframes()))[::2]
step = max(abs(a - b) for a, b in zip(d, d[1:]))
sys.exit('a step of %d' % step if step > 2000 else 0)      # (the tone's are 1170)
" "${OUT}/after.wav" > "${OUT}/log" 2>&1
    if [ $? -eq 0 ]; then
        echo "ok    sound, no step from one track to another"
    else
        echo "FAIL  sound, no step from one track to another"
        cat "${OUT}/log"
        fail=1
    fi
    # What there is of the sound before a level is loaded ends in silence,
    # which is what a frontend that runs out of it then goes on with
    CFG="volume 0\\nbgmvolume 1\\nmap e1m1\\n${WAITS}music_loop 1\\nmusic citone\\n${WAITS}map e1m1\\n"
    run "sound, silence before a level is loaded" "" --frames 140 --expect-smooth \
        --wav "${OUT}/rest.wav"
    python3 -c "
import struct, sys, wave
w = wave.open(sys.argv[1])
d = struct.unpack('<%dh' % (w.getnframes() * 2), w.readframes(w.getnframes()))[::2]
on = next(i for i, v in enumerate(d) if abs(v) > 4000)
off = len(d) - next(i for i, v in enumerate(d[::-1]) if abs(v) > 4000)
for i in range(on + 2000, off + 1000): # down to it, and quicker than a step dies
    if abs(d[i]) < 3 and abs(d[i + 1]) < 3 and max(map(abs, d[i - 60:i])) < 2500 \\
            and max(map(abs, d[i - 400:i - 200])) > 4000:
        sys.exit(0)
sys.exit('it is cut off')
" "${OUT}/rest.wav" > "${OUT}/log" 2>&1
    if [ $? -eq 0 ]; then
        echo "ok    sound, faded before a level is loaded"
    else
        echo "FAIL  sound, faded before a level is loaded"
        cat "${OUT}/log"
        fail=1
    fi
    # A frontend that takes no audio for a frame or two now and then:
    # the core offers it again, and all of it gets across unbroken.
    run "sound, kept for a frontend that takes none" "HL_AUDIO_LUMPY=1" \
        --frames 360 --float-audio --expect-smooth
    run "sound, kept for a frontend that takes none, 16 bit" "HL_AUDIO_LUMPY=1" \
        --frames 360 --expect-smooth
    CFG='playdemo demo1\n'
fi

# NEON, where a cross compiler and an emulator are at hand.
if command -v aarch64-linux-gnu-gcc > /dev/null 2>&1 \
   && command -v qemu-aarch64-static > /dev/null 2>&1; then
    aarch64-linux-gnu-gcc -O2 -static -o "${OUT}/snd_kernel_a64" \
        tools/snd_kernel_test.c -Icommon -lm \
        && kernel_test "mixer loops, AArch64 NEON" qemu-aarch64-static "${OUT}/snd_kernel_a64"
    aarch64-linux-gnu-gcc -O2 -static -o "${OUT}/hw_kernel_a64" ${HWK} \
        && kernel_test "entity vertices, AArch64 NEON" qemu-aarch64-static "${OUT}/hw_kernel_a64"
fi
if command -v arm-linux-gnueabihf-gcc > /dev/null 2>&1 \
   && command -v qemu-arm-static > /dev/null 2>&1; then
    arm-linux-gnueabihf-gcc -O2 -static -mfpu=neon -o "${OUT}/snd_kernel_a32" \
        tools/snd_kernel_test.c -Icommon -lm \
        && kernel_test "mixer loops, ARMv7 NEON" qemu-arm-static "${OUT}/snd_kernel_a32"
    arm-linux-gnueabihf-gcc -O2 -static -mfpu=neon -o "${OUT}/hw_kernel_a32" ${HWK} \
        && kernel_test "entity vertices, ARMv7 NEON" qemu-arm-static "${OUT}/hw_kernel_a32"
fi

# "connect" to a host nobody answers at must come back within the frame:
# it once stood waiting for a search that only later frames could end.
if command -v timeout > /dev/null 2>&1; then
    printf '%b' 'wait;wait;wait\nconnect 127.0.0.1\n' > "${DATA}/id1/autoexec.cfg"
    rm -rf "${OUT}/save"
    if timeout 120 "${HL}" "${CORE}" "${DATA}/id1/pak0.pak" --quiet \
           --save "${OUT}/save" --out "${OUT}/frame" --every 100000 \
           --frames 120 > "${OUT}/log" 2>&1; then
        echo "ok    connect returns"
    else
        echo "FAIL  connect returns (exit $?)"
        tail -n 12 "${OUT}/log"
        fail=1
    fi
fi

# Two consoles on a link cable: one hosts a deathmatch, the other joins
# it, and both must be playing it at the end.  The bus is RetroArch's own
# (libretro-common/link/link_bus.c).  Between consoles of one frame rate
# no advance may wait for the peer after the first; consoles of different
# frame rates must play each other all the same.
link_case() {
    label="$1"; shift
    if "${OUT}/linktest" "${LINK_CORE}" "${LINK_HOST:-${OUT}/link/host/id1/pak0.pak}" \
           "${LINK_JOIN:-${OUT}/link/join/id1/pak0.pak}" ${LINK_MORE:-} --frames 400 --expect-game "$@" \
           > "${OUT}/log" 2>&1; then
        echo "ok    ${label}"
    else
        echo "FAIL  ${label} (exit $?)"
        tail -n 12 "${OUT}/log"
        fail=1
    fi
}
if ${CC:-cc} -O1 -o "${OUT}/linktest" tools/linktest.c \
       libretro-common/link/link_bus.c -Ilibretro-common/include -ldl; then
    PAK="$(cd "${DATA}/id1" && pwd)/pak0.pak"
    W10='alias w10 "wait;wait;wait;wait;wait;wait;wait;wait;wait;wait"\n'
    rm -rf "${OUT}/link"
    mkdir -p "${OUT}/link/host/id1" "${OUT}/link/join/id1"
    ln -s "${PAK}" "${OUT}/link/host/id1/pak0.pak"
    ln -s "${PAK}" "${OUT}/link/join/id1/pak0.pak"
    printf '%b' "${W10}name host\ndeathmatch 1\nmaxplayers 2\nmap e1m1\n" \
        > "${OUT}/link/host/id1/autoexec.cfg"
    printf '%b' "${W10}name join\nw10;w10;w10;w10;w10;w10\nconnect link\n" \
        > "${OUT}/link/join/id1/autoexec.cfg"
    LINK_CORE="${CORE}"
    link_case "link cable, host and join"
    link_case "link cable, 60 against 120 frames a second" --rate 1:120
    link_case "link cable, 50 against 72 frames a second" --rate 0:50 --rate 1:72
    # The cable pulled in the middle of a game and put back: the game is
    # over, nothing stands still, and nothing carries on by itself; and
    # the console that joined can join again.
    link_case "link cable, pulled and put back" --unplug 300 --replug 380 \
        --frames 600 --expect-quiet
    W360=$(i=0; while [ $i -lt 36 ]; do printf 'w10;'; i=$((i+1)); done)
    printf '%b' "${W10}name join\nw10;w10;w10;w10;w10;w10\nconnect link\n${W360%;}\nconnect link\n" \
        > "${OUT}/link/join/id1/autoexec.cfg"
    link_case "link cable, joined again after the cable is back" --unplug 300 \
        --replug 380 --frames 640
    printf '%b' "${W10}name join\nw10;w10;w10;w10;w10;w10\nconnect link\n" \
        > "${OUT}/link/join/id1/autoexec.cfg"
    # Joined from the menu, with the pad alone, long before there is a game:
    # it is waited for.
    W100=$(i=0; while [ $i -lt 10 ]; do printf 'w10;'; i=$((i+1)); done)
    printf '%b' "${W10}name host\ndeathmatch 1\nmaxplayers 2\n${W100}\n${W100}\n${W100}\n${W100}\n${W100}\n${W100}\n${W100}\n${W100}\n${W100}\nmap e1m1\n" \
        > "${OUT}/link/host/id1/autoexec.cfg"
    printf 'name join\nmenu_multiplayer\n' > "${OUT}/link/join/id1/autoexec.cfg"
    link_case "link cable, waited for in the menu" --frames 1200 \
        --pad 1:30:8 --pad 1:80:8
    printf '%b' "${W10}name join\nw10;w10;w10;w10;w10;w10\nconnect link\n" \
        > "${OUT}/link/join/id1/autoexec.cfg"
    # Three consoles on the cable, two of them joining the first; and the
    # first one's end of the cable pulled, which ends the game for all.
    mkdir -p "${OUT}/link/third/id1"
    ln -s "${PAK}" "${OUT}/link/third/id1/pak0.pak"
    printf '%b' "${W10}name host\ndeathmatch 1\nmaxplayers 4\nmap e1m1\n" \
        > "${OUT}/link/host/id1/autoexec.cfg"
    printf '%b' "${W10}name third\nw10;w10;w10;w10;w10;w10;w10;w10;w10\nconnect link\n" \
        > "${OUT}/link/third/id1/autoexec.cfg"
    LINK_MORE="${OUT}/link/third/id1/pak0.pak"
    link_case "link cable, three consoles" --frames 500
    link_case "link cable, three consoles, the host's end pulled" --unplug 350 \
        --replug 420 --frames 600 --expect-quiet
    # A frontend's session of consoles: their states and the cable's, taken
    # and put back together.  Frames run ahead are what comes, but where a
    # player does something else than before (every 20th frame here), and
    # what is heard is what is heard without; gone back to, a state brings
    # everything again as it was.
    link_ahead() {      # <label> <frames ahead> <arguments...>
        said="$1"; n="$2"; shift 2
        rm -f "${OUT}/link_plain" "${OUT}/link_ahead"
        link_case "${said}, plain" --moves --hashes "${OUT}/link_plain" "$@"
        link_case "${said}, run ${n} ahead" --moves --ahead "$n" \
            --hashes "${OUT}/link_ahead" "$@"
        if python3 - "${OUT}/link_plain" "${OUT}/link_ahead" "$n" > "${OUT}/log" 2>&1 <<'EOF'
import sys
def read(name):
    return {(l[0], l[1], int(l[4])): l[2] for l in map(str.split, open(name))}
plain, ahead, n = read(sys.argv[1]), read(sys.argv[2]), int(sys.argv[3])
seen = [k for k in ahead if k in plain
        and not (k[1] == "sees" and k[2] >= 120 and k[2] % 20 < n)]
bad = sorted(k for k in seen if plain[k] != ahead[k])
print("%d of %d are others:" % (len(bad), len(seen)), bad[:8])
sys.exit(bool(bad) or len(seen) < 1000)
EOF
        then
            echo "ok    ${said}, seen and heard as without"
        else
            echo "FAIL  ${said}, seen and heard as without"
            cat "${OUT}/log"
            fail=1
        fi
        link_case "${said}, gone back and played again" --moves --again 30 "$@"
    }
    link_ahead "link cable, three consoles" 2 --frames 500
    link_case "link cable, three consoles run ahead, the host's end pulled" \
        --unplug 350 --replug 420 --frames 600 --expect-quiet --ahead 2
    LINK_MORE=""
    link_ahead "link cable, 60 against 120 frames a second" 1 --rate 1:120 --frames 400
    W150="w10;w10;w10;w10;w10;w10;w10;w10;w10;w10\nw10;w10;w10;w10;w10\n"
    printf '%b' "${W10}name host\ncoop 1\nmaxplayers 2\nmap e1m1\n${W150}changelevel e1m2\n" \
        > "${OUT}/link/host/id1/autoexec.cfg"
    link_ahead "link cable, a cooperative game to another level" 3 --frames 400
    link_slot_same() {      # <label>: 150 frames after it was saved
        if awk '$2 != "sees" { next }
                NR == FNR { was[$1, $5] = $3; next }
                $5 > 100 { n++; if (was[$1, $5 + 150] != $3) bad++ }
                END { print n + 0, "pictures,", bad + 0, "others"; exit bad > 0 || n < 100 }' \
               "${OUT}/link_plain" "${OUT}/link_ahead" > "${OUT}/log"; then
            echo "ok    $1, the slot's game goes on as it did"
        else
            echo "FAIL  $1, the slot's game goes on as it did"; cat "${OUT}/log"; fail=1
        fi
    }
    # A session's slot: into another run, on another level than its own
    printf '%b' "${W10}name host\ndeathmatch 1\nmaxplayers 2\nmap e1m1\n" \
        > "${OUT}/link/host/id1/autoexec.cfg"
    link_case "link cable, a slot saved" --frames 320 --save "250:${OUT}/link_slot" \
        --hashes "${OUT}/link_plain"
    printf '%b' "${W10}name host\ndeathmatch 1\nmaxplayers 2\nmap e1m2\n" \
        > "${OUT}/link/host/id1/autoexec.cfg"
    link_case "link cable, a slot loaded in another run and level" --frames 170 \
        --load "100:${OUT}/link_slot" --hashes "${OUT}/link_ahead"
    link_slot_same "link cable"
    for from in 0 1; do
        rm -f "${OUT}/dmg_"*
        CFG='map e1m3\n'
        { python3 tools/damaged_states.py "${OUT}/link_slot.${from}" 100 "${OUT}/dmg_" \
          && state_run dmg --frames 650 --load-each "30:${OUT}/dmg_:100:6"; } > "${OUT}/log" 2>&1
        state_ok $? "damaged, console ${from} of a session"
    done
    rm -f "${OUT}/dmg_"* "${OUT}/link_slot"*
    # Looked for from the menu, found, and joined, with the pad alone
    printf '%b' "${W10}hostname lantest\ndeathmatch 1\nmaxplayers 2\nmap e1m1\n" \
        > "${OUT}/link/host/id1/autoexec.cfg"
    printf 'name join\nmenu_multiplayer\n' > "${OUT}/link/join/id1/autoexec.cfg"
    for how in "--ahead 0" "--ahead 2" "--again 30"; do
        link_case "link cable, a game found in the menu, ${how}" --frames 440 ${how} \
            --pad 1:30:8 --pad 1:50:5 --pad 1:80:8 --pad 1:95:4 --pad 1:110:8 --pad 1:260:8
    done
    printf '%b' "${W10}name host\ndeathmatch 1\nmaxplayers 2\nmap e1m1\n" \
        > "${OUT}/link/host/id1/autoexec.cfg"
    printf '%b' "${W10}name join\nw10;w10;w10;w10;w10;w10\nconnect link\n" \
        > "${OUT}/link/join/id1/autoexec.cfg"
    # The same over a core built for a platform without sockets
    # (make HAVE_NETWORKING=0), where the cable is the only way out.
    if [ -n "${CORE_NOSOCK:-}" ]; then
        LINK_CORE="${CORE_NOSOCK}"
        link_case "link cable, core built without sockets"
        link_ahead "link cable, core built without sockets" 1 --frames 400
    fi
    # Half-Life among several: two join a third over the cable and go with
    # it to another level.  Each is a player of his own there, his moves are
    # foreseen as the game has them made, and what the game says to one is
    # said at his console and at no other.
    lan() {             # <console> <commands>
        printf '%b' "${W10}alias w50 \"w10;w10;w10;w10;w10\"\ndeveloper 1\n$2" \
            > "${OUT}/lan/$1/valve/valve/autoexec.cfg"
    }
    lan_run() {         # <core> <consoles> <arguments...>
        lan_core="$1"; lan_files=""; i=0
        while [ $i -lt "$2" ]; do
            lan_files="${lan_files} ${OUT}/lan/${i}/valve/pak0.pak"; i=$((i+1))
        done
        shift 2
        "${OUT}/linktest" "${lan_core}" ${lan_files} --verbose "$@" > "${OUT}/log" 2>&1
    }
    # And a session of those run ahead, gone back and put into another run.
    # (Each has seen the levels before: what the tests' game has no sound
    # for is said the first time, and that is not said again.)
    LINK_CORE="${CORE}"
    LINK_HOST="${OUT}/lan/0/valve/pak0.pak"; LINK_JOIN="${OUT}/lan/1/valve/pak0.pak"
    LAN_SEEN="map hltest3\nw10\nmap hltest2\nw10\ndisconnect\n"
    lan2() { lan "$1" "developer 0\n$2"; }
    lan2 0 "${LAN_SEEN}maxplayers 2\nlisten 1\nmap hltest2\nw50\nw50\nw50\nchangelevel hltest3\n"
    lan2 1 "${LAN_SEEN}w10\nconnect link\n"
    link_ahead "half-life on the link cable, to another level" 1 --frames 400
    lan2 0 "${LAN_SEEN}maxplayers 3\nlisten 1\nmap hltest2\n"
    lan2 2 "${LAN_SEEN}w10\nw10\nw10\nconnect link\n"
    LINK_MORE="${OUT}/lan/2/valve/pak0.pak"
    link_ahead "half-life on the link cable, three consoles" 3 --frames 400
    LINK_MORE=""
    link_case "half-life on the link cable, a slot saved" --frames 320 \
        --save "250:${OUT}/link_slot" --hashes "${OUT}/link_plain"
    lan2 0 "map hltest1\n"
    lan2 1 "\n"
    link_case "half-life on the link cable, a slot loaded in another run" --frames 170 \
        --load "100:${OUT}/link_slot" --hashes "${OUT}/link_ahead"
    link_slot_same "half-life on the link cable"
    for from in 0 1; do
        rm -f "${OUT}/dmg_"*
        { python3 tools/damaged_states.py "${OUT}/link_slot.${from}" 100 "${OUT}/dmg_" \
          && "${HL}" "${CORE}" "${LINK_HOST}" --quiet --save "${OUT}/lan/0/valve" \
              --frames 650 --load-each "30:${OUT}/dmg_:100:6"; } > "${OUT}/log" 2>&1
        state_ok $? "half-life, damaged, console ${from} of a session"
    done
    rm -f "${OUT}/dmg_"* "${OUT}/link_slot"*
    LINK_HOST=""; LINK_JOIN=""
    LAN_JOIN="w50\nconnect link\nw50\n+forward\nw50\n-forward\nhl_where\ntest_tell\nw50\nw50\nw50\n+forward\nw10\n-forward\nw10\nhl_where\n"
    if [ -n "${CORE_NOSOCK:-}" ]; then
        lan 0 "name a\nmaxplayers 3\nlisten 1\nmap hltest2\nw50\nw50\nw50\nw50\nchangelevel hltest3\n"
        lan 1 "name b\n${LAN_JOIN}"
        lan 2 "name c\n${LAN_JOIN}"
        lan_run "${CORE_NOSOCK}" 3 --frames 420
        status=$?
        for i in 1 2; do
            [ "$(grep -a -c "^${i}: PLAYER $((i+1)) " "${OUT}/log")" = 2 ] || status=1
            [ "$(grep -a -c "^${i}: FORESEEN [0-9]* moves, 0 of them" "${OUT}/log")" = 2 ] || status=1
            [ "$(grep -a -c "^${i}: TEST told him" "${OUT}/log")" = 1 ] || status=1
            grep -a -q "^${i}: WHERE hltest2 513 -352 " "${OUT}/log" || status=1
            grep -a -q "^${i}: WHERE hltest3" "${OUT}/log" || status=1
        done
        grep -a -q "^0: TEST told him" "${OUT}/log" && status=1
        hl_ok ${status} "three on the link cable, and to another level"
        # A slow line that loses datagrams: he still shoots at what he sees,
        # which is where the other was a while ago.
        lan 0 "maxplayers 2\nlisten 1\nmap hltest2\nw50\nw50\nw50\nw50\nw50\ntest_seen\n+forward\n"
        lan 1 "w50\nconnect link\nw50\nw50\nw50\nw50\nw10\nw10\nw10\n+attack\nhl_where\nw10\n-attack\nw10\n+attack\nhl_where\n"
        for line in "--lag 0" "--lag 6" "--lag 12 --loss 10"; do
            lan_run "${CORE_NOSOCK}" 2 --frames 360 ${line} \
                && grep -a "^1: PLAYER 1 \|TEST shot by 2" "${OUT}/log" | awk '
                    /PLAYER/ { seen = $4 }
                    /shot/ { off = $NF - seen; n++; if (off > 0.1 || off < -0.1) bad = 1 }
                    END { exit bad || n != 2 }'
            hl_ok $? "shots go where the shooter saw the other, ${line}"
        done
        # What the menu sets for a game is what the library reads.
        lan 0 "teamplay 1\nfraglimit 7\nsv_cheats 1\nmaxplayers 2\nmap hltest2\nmp_teamplay\nmp_fraglimit\nsv_cheats\n"
        lan 1 ""
        lan_run "${CORE_NOSOCK}" 2 --frames 60 \
            && grep -a -q '^0: "mp_teamplay" is "1"' "${OUT}/log" \
            && grep -a -q '^0: "mp_fraglimit" is "7"' "${OUT}/log" \
            && grep -a -q '^0: "sv_cheats" is "1"' "${OUT}/log"
        hl_ok $? "team play and the limits reach the library"
        # The search for games finds one on the cable.
        lan 0 "hostname lantest\nmaxplayers 2\nlisten 1\nmap hltest2\n"
        lan 1 "w50\nslist\n"
        lan_run "${CORE_NOSOCK}" 2 --frames 240 \
            && grep -a -q "^1: lantest  *hltest2  *1/ 2" "${OUT}/log"
        hl_ok $? "found on the link cable"
        lan 0 "maxplayers 3\nlisten 1\nmap hltest2\nw50\nw50\nw50\nw50\nchangelevel hltest3\n"
        lan 1 "${LAN_JOIN}"
        # Datagrams damaged on the way: a console may leave over it, and
        # may not crash.
        status=0
        for seed in 1 2 3 4 5 6; do
            lan_run "${CORE_NOSOCK}" 3 --frames 420 --damage ${seed} || { status=1; break; }
        done
        hl_ok ${status} "three on the link cable, with damaged datagrams"
    fi
    # Over the network, at an address with its port: it has joined when it
    # sees what the host sees.
    lan 0 "developer 0\nport 27963\nr_drawviewmodel 0\nmaxplayers 2\nlisten 1\nmap hltest1\n"
    lan 1 "developer 0\nr_drawviewmodel 0\nw50\nconnect 127.0.0.1:27963\n"
    lan_run "${CORE}" 2 --frames 420 --dump "${OUT}/lan/seen" \
        && mv "${OUT}/lan/seen0.ppm" "${OUT}/lan/a_1.ppm" \
        && mv "${OUT}/lan/seen1.ppm" "${OUT}/lan/b_1.ppm" \
        && python3 tools/frames_same.py "${OUT}/lan/a" "${OUT}/lan/b" >> "${OUT}/log" 2>&1
    hl_ok $? "joined over the network"
    rm -rf "${OUT}/lan"
else
    echo "FAIL  link cable (the test does not build)"
    fail=1
fi

# The device goes away every so often, as when a frontend goes to full screen,
# and the core is given another: nothing of that is seen.
lose_it() {         # <name> <arguments...>
    what="$1"; shift
    status=0
    for lost in 0 37; do
        rm -rf "${OUT}/save"; mkdir -p "${OUT}/save"
        "${HL}" "${CORE}" "${DATA}/id1/pak0.pak" --quiet --save "${OUT}/save" \
            --opt tyrquake_resolution=320x240 --frames 150 --lose ${lost} \
            --hashes "${OUT}/lost${lost}.hash" "$@" > "${OUT}/log" 2>&1 || status=1
    done
    [ -s "${OUT}/lost0.hash" ] && cmp "${OUT}/lost0.hash" "${OUT}/lost37.hash" >> "${OUT}/log" 2>&1 || status=1
    rm -f "${OUT}"/lost*.hash
    if [ ${status} = 0 ]; then echo "ok    another device during play, ${what}"
    else echo "FAIL  another device during play, ${what}"; tail -n 5 "${OUT}/log"; fail=1; fi
}
printf 'playdemo demo1\n' > "${DATA}/id1/autoexec.cfg"
lose_it "vulkan rasteriser" ${VK}
lose_it "vulkan compute"    ${VK} --opt tyrquake_compute_rendering=enabled
lose_it "opengl, core"      --glcore --opt tyrquake_renderer=opengl
lose_it "opengl, arb2"      --gl --opt tyrquake_renderer=opengl --opt tyrquake_gl_mode=arb2
lose_it "opengl, fixed"     --gl --opt tyrquake_renderer=opengl --opt tyrquake_gl_mode=fixed
on_d3d9  lose_it "d3d9"
on_d3d11 lose_it "d3d11"
on_d3d12 lose_it "d3d12"
lose_dx12_compute() {
    lose_it "d3d12 compute" "$@" --opt tyrquake_compute_rendering=enabled \
        --expect "direct3d12 compute"
}
on_d3d12 lose_dx12_compute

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
