/*
 * The picture: the software renderer's own 2D picture, and where it has
 * nothing the view.
 *
 * SPDX-License-Identifier: GPL-2.0-or-later
 * Copyright (C) 2026 The libretro team
 */
#version 450

layout(set = 0, binding = 0, std430) readonly buffer Frame { uint frame[]; };
layout(set = 0, binding = 1, std430) readonly buffer Data { uint data[]; };
layout(set = 0, binding = 2, std430) readonly buffer Texels { uint texels[]; };

/* a: the view's x, y, width and height; no width: there is no view
 * b: the picture's width, where in texels it is (in bytes), where in frame
 *    the view is */
layout(push_constant) uniform PC { uvec4 a; uvec4 b; } pc;

layout(location = 0) out vec4 o_color;

void main()
{
    ivec2 at = ivec2(gl_FragCoord.xy);
    uint  i  = uint(at.y) * pc.b.x + uint(at.x);
    uint  t  = pc.b.y + i;
    uint  c  = (texels[t >> 2] >> ((t & 3u) * 8u)) & 255u;

    if (c == 255u) {
        ivec2 in_view = at - ivec2(pc.a.xy);
        if (in_view.x >= 0 && in_view.y >= 0
            && in_view.x < int(pc.a.z) && in_view.y < int(pc.a.w))
            c = frame[pc.b.z + i] & 255u;
    }
    uint rgb = data[c];
    o_color = vec4(float(rgb & 255u), float((rgb >> 8) & 255u),
                   float((rgb >> 16) & 255u), 255.0) / 255.0;
}
