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
/* The box of pictures that is the level's sky, which it has if sky.sides is
 * 6: to the east, west, north, south, up and down, each from its upper row
 * down, in Quake's colours and in its own.  In a direction whose largest
 * part is that of an axis, hl_skysides says how it lies on the picture. */
#define HL_SKY_SIDES 6
typedef struct {
    int sides;
    int width[HL_SKY_SIDES], height[HL_SKY_SIDES];
    byte *data[HL_SKY_SIDES], *rgb[HL_SKY_SIDES];
} hl_sky_t;
extern hl_sky_t hl_sky;
/* for each: the axis of what goes to the right, of what goes up, of what
 * goes in, and their signs */
typedef struct { signed char right, up, in, rightsign, upsign, insign; } hl_skyside_t;
extern const hl_skyside_t hl_skysides[HL_SKY_SIDES];

/* What is brought into Quake's palette is kept with its own as well, for the
 * renderers that are not bound to one: data is what it became, raw the
 * bytes it was, laid out the same, and rgba four bytes for each of 256
 * colours, of which the last is 0 for a hole.  Both stay where they are. */
void HL_KeepOwn(const byte *data, const byte *raw, const byte *rgba);
const byte *HL_Own(const byte *data, const byte **rgba);	/* or NULL */
/* 256 of those out of 256 of three, on the hunk; hole: which is one, or -1 */
byte *HL_OwnPalette(const byte *rgb, int hole);

/* Colours of red, green and blue in Quake's palette, away from those that
 * ignore light */
void HL_PaletteMap(byte *map, const byte *rgb, int colours);
/* Animations with a frame missing stand still. */
void HL_CheckAnimations(texture_t **textures, int count);

/* What a level asks of Half-Life's game that Quake's has another name or
 * another meaning for.  Before the entity is spawned. */
void HL_FixEntity(edict_t *ent);

#endif
