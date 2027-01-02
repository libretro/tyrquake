/*
 * For an upscaler: where the view shows something that light comes through
 * (bit 15 of its words), of which neither depth nor motion says all.
 *
 * SPDX-License-Identifier: GPL-2.0-or-later
 * Copyright (C) 2027 The libretro team
 */
#version 450
#include "cs_final.inc"

void main()
{
    ivec2 at = ivec2(gl_FragCoord.xy);

    o_color = vec4(is_view(at) && (view_at(at) & 0x8000u) != 0u ? 0.6 : 0.0);
}
