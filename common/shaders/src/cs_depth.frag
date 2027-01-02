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
    ivec2 v  = at - ivec2(pc.a.xy);
    uint  z  = is_view(at) ? view_at(at) >> 16 : 0u;
    uint  c  = v.x >= 0 && v.y >= 0 && v.x < int(pc.a.z) && v.y < int(pc.a.w)
             ? view_at(at) & 255u : 0u;

    o_color = vec4(picture(at, c), 1.0);
    /* (nothing that is drawn over the view has any) */
    gl_FragDepth = z < 32768u ? float(z) / 32768.0 : 0.0;
}
