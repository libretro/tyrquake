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
# Direct3D 9's are shader model 3 and shader model 2 bytecode, both in one
# header (generated/d3d9): tools/gen_d3d9.py makes them of the same GLSL with
# glslang, spirv-cross and fxc of the Windows SDK.  Set FXC to fxc, or to a
# script that starts it under Wine; not set, it leaves the headers as they
# are:
#
#   FXC=~/bin/fxc sh tools/shaders_regen.sh
#
# deko3d's are DKSH, the machine code of the Switch's GPU (generated/dksh)
# and of the Switch 2's (generated/dksh2), from the same GLSL, by uam
# (github.com/devkitPro/uam) and uam2 (github.com/ouncebrew/uam2).  Set UAM
# and UAM2 to them; one that is not set leaves its headers as they are:
#
#   UAM=/opt/devkitpro/tools/bin/uam UAM2=/opt/devkitpro/tools/bin/uam2 \
#      sh tools/shaders_regen.sh
#
# Metal's are AIR, the Apple Intermediate Representation, in the .metallib
# container (generated/air): tools/gen_air.py makes it of the SPIR-V that
# glslang and spirv-opt make of the same GLSL, with the opt of LLVM 3.5,
# which LLVM35_OPT names (gen_air.py says how that is built).  Not set, it
# leaves the headers as they are:
#
#   LLVM35_OPT=~/llvm35/build/bin/opt sh tools/shaders_regen.sh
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
regen_shader comp walls            cs
regen_shader comp pixels           cs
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

# ============================================================
# Hardware rasteriser shaders for deko3d (uam, uam2).
# ============================================================

dksh_shader() {
    # $1 = compiler, $2 = directory, $3 = stage, $4 = base name, $5 = suffix
    glsl="${DKSH_TMP}/$4.glsl"
    out="${DKSH_TMP}/$4.dksh"
    hdr="common/shaders/generated/$2/$4_$5.h"
    echo "$(basename "$1"): common/shaders/src/$4.$3 -> generated/$2/$4_$5.h"
    # Neither compiler includes files, and bindings are the stage's own
    # there, with no sets.
    awk -v dir=common/shaders/src '
        /^#include/ { split($0, q, "\""); f = dir "/" q[2]
                      while ((getline line < f) > 0) print line
                      close(f); next }
        { print }' "common/shaders/src/$4.$3" \
        | sed 's/set = [0-9]*, *//' > "${glsl}"
    "$1" -s "$3" -o "${out}" "${glsl}" > "${DKSH_TMP}/log" 2>&1 \
        || { cat "${DKSH_TMP}/log"; exit 1; }
    # A warning is a construct the GPU only approximates.
    if [ -s "${DKSH_TMP}/log" ]; then
        cat "${DKSH_TMP}/log"
        exit 1
    fi
    {
        echo "/* Generated from common/shaders/src/$4.$3 by tools/shaders_regen.sh; do not edit. */"
        echo "static const unsigned int dksh_$4_$5[] = {"
        od -An -v -tx1 "${out}" | awk '
            { for (i = 1; i <= NF; i += 4) {
                  line = line "0x" $(i + 3) $(i + 2) $(i + 1) $i ","
                  if (++n % 8 == 0) { print "    " line; line = "" } } }
            END { if (line) print "    " line }'
        echo "};"
    } > "${hdr}"
}

dksh_set() {
    # $1 = compiler, $2 = directory
    if [ -z "$1" ]; then
        echo "no compiler for generated/$2: its headers left as they are"
        return
    fi
    DKSH_TMP=$(mktemp -d)
    mkdir -p "common/shaders/generated/$2"
    for v in hw hw_model hw_particle; do
        dksh_shader "$1" "$2" vert $v vs
    done
    for f in hw_lit hw_world hw_light hw_phong hw_turb hw_sky hw_flat; do
        dksh_shader "$1" "$2" frag $f fs
    done
    rm -rf "${DKSH_TMP}"
}

dksh_set "${UAM:-}" dksh
dksh_set "${UAM2:-}" dksh2

# ============================================================
# Hardware rasteriser shaders for Metal (glslang, spirv-opt, gen_air.py).
# ============================================================

air_shader() {
    # $1 = stage, $2 = base name, $3 = suffix
    glsl="${AIR_TMP}/$2.$1"
    echo "gen_air: common/shaders/src/$2.$1 -> generated/air/$2_$3.h"
    # (glslang includes nothing without an extension the sources do not ask for)
    awk -v dir=common/shaders/src '
        /^#include/ { split($0, q, "\""); f = dir "/" q[2]
                      while ((getline line < f) > 0) print line
                      close(f); next }
        { print }' "common/shaders/src/$2.$1" > "${glsl}"
    glslang -V --target-env vulkan1.0 -S "$1" -o "${AIR_TMP}/$2.spv" "${glsl}" \
        > "${AIR_TMP}/log" 2>&1 || { cat "${AIR_TMP}/log"; exit 1; }
    # one function, which is what gen_air.py reads
    spirv-opt --inline-entry-points-exhaustive --eliminate-dead-functions \
        "${AIR_TMP}/$2.spv" -o "${AIR_TMP}/$2.air.spv"
    OPT="${LLVM35_OPT}" python3 tools/gen_air.py "$2_$3" "${glsl}" \
        "${AIR_TMP}/$2.air.spv" "common/shaders/generated/air/$2_$3.h"
}

if [ -n "${LLVM35_OPT:-}" ] && [ "${HAVE_GLSLANG}" = 1 ] && [ -n "${OPT}" ]; then
    AIR_TMP=$(mktemp -d)
    mkdir -p common/shaders/generated/air
    for v in hw hw_model hw_particle; do
        air_shader vert $v vs
    done
    for f in hw_lit hw_world hw_light hw_phong hw_turb hw_sky hw_flat; do
        air_shader frag $f fs
    done
    rm -rf "${AIR_TMP}"
else
    echo "LLVM35_OPT not set, or no glslang or spirv-opt: generated/air left as it is"
fi

# ============================================================
# Hardware rasteriser shaders for Direct3D 9 (glslang, spirv-cross, fxc).
# ============================================================

d3d9_shader() {
    # $1 = stage, $2 = base name, $3 = suffix, $4 = 3 for that model alone
    echo "gen_d3d9: common/shaders/src/$2.$1 -> generated/d3d9/$2_$3.h"
    python3 tools/gen_d3d9.py "$2_$3" "common/shaders/src/$2.$1" \
        "common/shaders/generated/d3d9/$2_$3.h" ${4:-}
}

if [ -n "${FXC:-}" ]; then
    mkdir -p common/shaders/generated/d3d9
    d3d9_shader vert hw vs
    d3d9_shader vert hw_model vs
    d3d9_shader vert hw_particle vs 3    # instances are shader model 3's
    for f in hw_lit hw_world hw_light hw_phong hw_turb hw_sky hw_flat; do
        d3d9_shader frag $f fs
    done
else
    echo "FXC not set: generated/d3d9 left as it is"
fi

echo "done."
