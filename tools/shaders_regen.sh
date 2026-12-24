#!/bin/sh
#
# shaders_regen.sh -- regenerate the shader bytecode headers under
# common/shaders/generated/ from the GLSL under common/shaders/src/.
#
# OFFLINE tooling.  The tyrquake build never runs it: the build sees
# only the generated headers, which are committed with the source.
#
# The hardware rasteriser's shaders (hw_*) are compiled by rslc, the
# shader compiler in RetroArch's libretro-common, straight from GLSL to
# SPIR-V (Vulkan), Direct3D bytecode (Direct3D 11) and DXIL
# (Direct3D 12): no glslang, no SPIRV-Cross, no HLSL.  Point RSLC_DIR at
# a RetroArch checkout's libretro-common:
#
#   RSLC_DIR=~/RetroArch/libretro-common sh tools/shaders_regen.sh
#
# The Direct3D 9 shaders are vs_3_0 / ps_3_0 bytecode compiled from
# common/shaders/src/hw_d3d9.hlsl by tools/fxc9 (a small D3DCompile
# front end, run natively on Windows or under wine); set FXC9 to it.
#
# The compute renderer's shaders are still compiled by glslang, as rslc
# has no r8ui images yet; that part runs only when glslang is installed.

set -eu

cd "$(dirname "$0")/.."

HAVE_GLSLANG=0
if command -v glslang >/dev/null 2>&1; then
    HAVE_GLSLANG=1
fi

OPT=""
if command -v spirv-opt >/dev/null 2>&1; then
    OPT="spirv-opt"
fi

regen_shader() {
    # $1 = stage (vert | frag)
    # $2 = base name (e.g. fullscreen_quad)
    # $3 = symbol suffix (e.g. vs / fs)
    stage="$1"
    base="$2"
    suffix="$3"
    src="common/shaders/src/${base}.${stage}"
    spv="common/shaders/generated/spv/${base}_${suffix}.spv"
    hdr="common/shaders/generated/spv/${base}_${suffix}.h"
    sym="spv_${base}_${suffix}"

    mkdir -p "common/shaders/generated/spv"

    echo "regen: ${src} -> ${hdr}"

    case "${stage}" in
        vert) glslang_stage="vert" ;;
        frag) glslang_stage="frag" ;;
        comp) glslang_stage="comp" ;;
        *)
            echo "error: unknown shader stage '${stage}'" >&2
            exit 1
            ;;
    esac

    glslang -V -S "${glslang_stage}" "${src}" -o "${spv}"

    if [ -n "${OPT}" ]; then
        ${OPT} -O "${spv}" -o "${spv}.opt"
        mv "${spv}.opt" "${spv}"
    fi

    python3 tools/spv2h.py "${spv}" "${hdr}" "${sym}"

    # The .spv binary is an intermediate; we commit the .h
    # only.  Remove the binary so a `git status` after running
    # this script is clean (modulo the .h files).
    rm -f "${spv}"
}

# ============================================================
# Compute renderer and overlay shaders (glslang).
# ============================================================

if [ "${HAVE_GLSLANG}" = 1 ]; then
regen_shader vert fullscreen_quad  vs
regen_shader frag gradient         fs
regen_shader frag textured         fs
regen_shader frag textured_palette fs
regen_shader comp textured_palette cs
regen_shader vert overlay_quad     vs
regen_shader frag overlay_quad     fs
regen_shader comp particles        cs
regen_shader comp warpscreen       cs
regen_shader comp sprite           cs
regen_shader comp alias            cs
regen_shader comp sky              cs
regen_shader comp turb             cs
regen_shader comp zwiden           cs
else
    echo "glslang not found: compute renderer shaders left as they are"
fi

# ============================================================
# Hardware rasteriser shaders (rslc).
# ============================================================

rslc_shader() {
    # $1 = stage (vert | frag), $2 = base name, $3 = suffix (vs | fs)
    src="common/shaders/src/$2.$1"
    for dst in spirv dxbc dxil; do
        case "${dst}" in
            spirv) dir=spv;  pfx=spv ;;
            *)     dir=${dst}; pfx=${dst} ;;
        esac
        mkdir -p "common/shaders/generated/${dir}"
        echo "rslc: ${src} -> generated/${dir}/$2_$3.h"
        "${RSLC_GEN}" "${dst}" "$1" "${src}" \
            "common/shaders/generated/${dir}/$2_$3.h" "${pfx}_$2_$3"
    done
}

if [ -n "${RSLC_DIR:-}" ]; then
    RSLC_GEN="${TMPDIR:-/tmp}/tyrquake_rslc_gen"
    ${CC:-cc} -O1 -o "${RSLC_GEN}" tools/rslc_gen.c \
        "${RSLC_DIR}/gfx/shaders/rslc_front.c" \
        "${RSLC_DIR}/gfx/shaders/rslc_ir.c" \
        "${RSLC_DIR}/gfx/shaders/rslc_emit.c" \
        "${RSLC_DIR}/gfx/shaders/rslc_dxbc.c" \
        "${RSLC_DIR}/gfx/shaders/rslc_dxil.c" \
        -DRSLC_EXTENDED -I"${RSLC_DIR}/include" -I"${RSLC_DIR}/gfx/shaders" -lm
    rslc_shader vert hw        vs
    rslc_shader vert hw_model  vs
    rslc_shader vert hw_particle vs
    rslc_shader vert hw_mv     vs
    rslc_shader vert hw_motion vs
    rslc_shader vert hw_motion_model vs
    rslc_shader vert hw_motion_particle vs
    rslc_shader frag hw_lit    fs
    rslc_shader frag hw_world  fs
    rslc_shader frag hw_light  fs
    rslc_shader frag hw_phong  fs
    rslc_shader frag hw_turb   fs
    rslc_shader frag hw_sky    fs
    rslc_shader frag hw_flat   fs
    rslc_shader frag hw_mv     fs
    rslc_shader frag hw_motion fs
    rm -f "${RSLC_GEN}"
else
    echo "RSLC_DIR not set: hardware rasteriser shaders left as they are"
fi

echo "done."
