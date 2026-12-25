/*
Copyright (C) 2026 The libretro team

This program is free software; you can redistribute it and/or
modify it under the terms of the GNU General Public License
as published by the Free Software Foundation; either version 2
of the License, or (at your option) any later version.

See the GNU General Public License for more details.
*/
/* hl_client.h -- what is seen, heard and pressed in Half-Life's game */

#ifndef HL_CLIENT_H
#define HL_CLIENT_H

#include "hl_studio.h"
#include "qtypes.h"

struct entity_s;

/* What an entity of Half-Life's has that Quake's have not */
typedef struct hl_look_s {
    studiopose_t pose;
    studiopose_t was;		/* the one it is coming from, */
    float wasframe, left;	/* its frame, and how much of it is left */
    int rendermode;
    int alpha;			/* 0 to 255 */
    byte color[3];
    float scale;
} hl_look_t;

/* The game's own numbers and pictures, over the view */
void HL_DrawHud(void);

qboolean R_StudioAttachment(const struct entity_s *e, int num, vec3_t org);
void R_DrawStudioModel(struct entity_s *e);

#endif /* HL_CLIENT_H */
