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

/* How far off cs_warp.comp takes what a pixel shows, in a ripple's phase (and
 * one more: 0 is none), before the view is made a little smaller: where data
 * has the waves is as in hw_compute.c */
vec2 ripple(uint phase, vec2 v)
{
    uvec2 at = uvec2(max(v + 0.5, vec2(0.0))) & 127u;

    if (phase == 0u)
        return vec2(0.0);
    return vec2(float(data[511u + phase + at.y]), float(data[511u + phase + at.x]));
}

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
        /* A view that ripples shows here what is drawn there */
        uint  phases = data[pc.b.w + 3079u];
        uint  then = phases & 0xffffu, now = phases >> 16;
        vec2  size = vec2(pc.a.zw), corner = vec2(pc.a.xy), seen = here - corner;
        int   i;

        if (now != 0u) {
            here = corner + floor((seen + ripple(now, seen)) * size / (size + 6.0));
            p.xy = here;
        }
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
        if (phases != 0u) {
            /* From where that was drawn to where that was shown */
            vec2 was_at = here + way - corner;
            if (then != 0u) {
                was_at *= (size + 6.0) / size;
                if (now != 0u)          /* (what floor() took) */
                    was_at += seen + ripple(now, seen) - (here - corner) * (size + 6.0) / size;
                was_at -= ripple(then, was_at - ripple(then, seen));
            }
            way = was_at - seen;
        }
    }
    o_color = vec4(way, 0.0, 1.0);
}
