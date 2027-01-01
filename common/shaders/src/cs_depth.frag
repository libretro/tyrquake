/*
 * cs_final.frag for an upscaler, which wants the depth as well: 1/z, so
 * that what is nearer has more of it.
 *
 * SPDX-License-Identifier: GPL-2.0-or-later
 * Copyright (C) 2027 The libretro team
 */
#version 450
#include "cs_final.inc"

void main()
{
    ivec2 at = ivec2(gl_FragCoord.xy);
    uint  c  = layer_at(at), z = 0u;

    if (is_view(at)) {
        c = view_at(at) & 255u;
        z = view_at(at) >> 16;
    }
    uint rgb = data[c];
    o_color = vec4(float(rgb & 255u), float((rgb >> 8) & 255u),
                   float((rgb >> 16) & 255u), 255.0) / 255.0;
    /* (nothing that is drawn over the view has any) */
    gl_FragDepth = z < 32768u ? float(z) / 32768.0 : 0.0;
}
