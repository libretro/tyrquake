/*
 * For an upscaler: how far each pixel of the view is from where what it
 * shows was a frame ago, in pixels (GpuMotion_End).  After the motions data
 * has where the rows, triangles and models of cs_models.comp are, and where in
 * frame it left which row each pixel is of; 0 where it did not.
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
        uint  m    = pc.b.w + ((view >> 8) & 127u) * 12u;
        vec2  here = vec2(at);
        vec4  p    = vec4(here, 1.0, z < 32768u ? float(z) / 32768.0 : 0.0);
        vec3  was;
        uint  keys = data[pc.b.w + 3075u];
        int   i;
        for (i = 0; i < 3; i++, m += 4u)
            was[i] = dot(uintBitsToFloat(uvec4(data[m], data[m + 1u],
                                               data[m + 2u], data[m + 3u])), p);
        if (was.z > 0.0001)
            way = was.xy / was.z - here;
        if (keys != 0u) {
            uint key = frame[keys + uint(at.y) * pc.b.x + uint(at.x)];
            if (key != 0u && (key >> 17) == z) {
                /* Of a model, whose triangle has a way of its own too */
                uint t = data[pc.b.w + 3073u]
                    + (data[data[pc.b.w + 3072u] + (key & 0x1ffffu) * 9u + 1u] >> 8) * 14u;
                uint of = data[data[pc.b.w + 3074u] + data[t + 7u] * 24u];
                if ((of >> 24) == ((view >> 8) & 127u))
                    way += uintBitsToFloat(uvec2(data[t + 8u], data[t + 9u]))
                         + uintBitsToFloat(uvec2(data[t + 10u], data[t + 11u])) * here.x
                         + uintBitsToFloat(uvec2(data[t + 12u], data[t + 13u])) * here.y;
            }
        }
    }
    o_color = vec4(way, 0.0, 1.0);
}
