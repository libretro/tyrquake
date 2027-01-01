/*
 * For an upscaler: how far each pixel of the view is from where what it
 * shows was a frame ago, in pixels (GpuMotion_End).
 *
 * SPDX-License-Identifier: GPL-2.0-or-later
 * Copyright (C) 2027 The libretro team
 */
#version 450
#include "cs_final.inc"

void main()
{
    ivec2 at   = ivec2(gl_FragCoord.xy);
    vec2  way  = vec2(0.0);

    /* What is over the view stays where it is */
    if (is_view(at)) {
        uint  view = view_at(at);
        uint  z    = view >> 16;
        uint  m    = pc.b.w + ((view >> 8) & 255u) * 12u;
        vec2  here = vec2(at);
        vec4  p    = vec4(here, 1.0, z < 32768u ? float(z) / 32768.0 : 0.0);
        vec3  was;
        int   i;
        for (i = 0; i < 3; i++, m += 4u)
            was[i] = dot(uintBitsToFloat(uvec4(data[m], data[m + 1u],
                                               data[m + 2u], data[m + 3u])), p);
        if (was.z > 0.0001)
            way = was.xy / was.z - here;
    }
    o_color = vec4(way, 0.0, 1.0);
}
