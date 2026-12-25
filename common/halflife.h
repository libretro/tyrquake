/*
Copyright (C) 2026 The libretro team

This program is free software; you can redistribute it and/or
modify it under the terms of the GNU General Public License
as published by the Free Software Foundation; either version 2
of the License, or (at your option) any later version.

See the GNU General Public License for more details.
*/
/* halflife.h -- Half-Life's levels in Quake (see halflife.c) */

#ifndef HALFLIFE_H
#define HALFLIFE_H

#include "bspfile.h"
#include "model.h"
#include "progs.h"

/* The archives a level's "wad" key names, for the length of its load. */
void HL_OpenWads(const char *entities);
void HL_CloseWads(void);

/* A texture of a level, on the hunk and in Quake's palette, or NULL.  mt is
 * in the file's byte order and has avail bytes from its header on. */
texture_t *HL_LoadTexture(const miptex_t *mt, int avail);
/* Colours of red, green and blue in Quake's palette, away from those that
 * ignore light */
void HL_PaletteMap(byte *map, const byte *rgb, int colours);
/* Animations with a frame missing stand still. */
void HL_CheckAnimations(texture_t **textures, int count);

/* What a level asks of Half-Life's game that Quake's has another name or
 * another meaning for.  Before the entity is spawned. */
void HL_FixEntity(edict_t *ent);

#endif
