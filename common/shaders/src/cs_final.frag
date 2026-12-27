/*
 * The picture: the software renderer's own 2D picture, and where it has
 * nothing the view, which ripples under water as D_WarpScreen has it.
 *
 * SPDX-License-Identifier: GPL-2.0-or-later
 * Copyright (C) 2026 The libretro team
 */
#version 450

layout(set = 0, binding = 0, std430) readonly buffer Frame { uint frame[]; };
layout(set = 0, binding = 1, std430) readonly buffer Data { uint data[]; };
layout(set = 0, binding = 2, std430) readonly buffer Texels { uint texels[]; };

/* a: the view's x, y, width and height; no width: there is no view
 * b: the picture's width, where in texels it is (in bytes), where in data
 *    the waves are, and the ripple's phase or ~0.  After the 256 waves come
 *    1208 rows and then the columns that D_WarpLine has (hw_compute.c) */
layout(push_constant) uniform PC { uvec4 a; uvec4 b; } pc;

layout(location = 0) out vec4 o_color;

void main()
{
    ivec2 at = ivec2(gl_FragCoord.xy);
    uint  i  = uint(at.y) * pc.b.x + uint(at.x);
    uint  t  = pc.b.y + i;
    uint  c  = (texels[t >> 2] >> ((t & 3u) * 8u)) & 255u;

    if (c == 255u) {
        ivec2 size = ivec2(pc.a.zw), in_view = at - ivec2(pc.a.xy);
        if (in_view.x >= 0 && in_view.y >= 0 && in_view.x < size.x && in_view.y < size.y) {
            if (pc.b.w != 0xffffffffu) {
                ivec2 by = ivec2(
                    int(data[pc.b.z + pc.b.w + (uint(in_view.y) & 127u)]),
                    int(data[pc.b.z + pc.b.w + (uint(in_view.x) & 127u)]));
                in_view = ivec2(
                    int(data[pc.b.z + 1464u + uint(in_view.x + by.x)]),
                    int(data[pc.b.z + 256u + uint(in_view.y + by.y)]));
                i = uint(in_view.y + int(pc.a.y)) * pc.b.x + uint(in_view.x + int(pc.a.x));
            }
            c = frame[i] & 255u;
        }
    }
    uint rgb = data[c];
    o_color = vec4(float(rgb & 255u), float((rgb >> 8) & 255u),
                   float((rgb >> 16) & 255u), 255.0) / 255.0;
}
