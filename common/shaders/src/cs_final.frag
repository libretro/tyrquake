/*
 * The picture: the software renderer's own 2D picture, and where it has
 * nothing the view.
 *
 * SPDX-License-Identifier: GPL-2.0-or-later
 * Copyright (C) 2026 The libretro team
 */
#version 450
#include "cs_final.inc"

void main()
{
    ivec2 at = ivec2(gl_FragCoord.xy);
    uint  c  = is_view(at) ? view_at(at) & 255u : layer_at(at);
    uint rgb = data[c];
    o_color = vec4(float(rgb & 255u), float((rgb >> 8) & 255u),
                   float((rgb >> 16) & 255u), 255.0) / 255.0;
}
