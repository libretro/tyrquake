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

    o_color = vec4(shade(is_view(at) ? view_at(at) & 255u : layer_at(at)), 1.0);
}
