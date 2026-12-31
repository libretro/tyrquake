/*
Copyright (C) 2026 The libretro team

This program is free software; you can redistribute it and/or
modify it under the terms of the GNU General Public License
as published by the Free Software Foundation; either version 2
of the License, or (at your option) any later version.

See the GNU General Public License for more details.
*/
/* hl_decal.h -- what is left on the walls of Half-Life: blood, holes, soot,
 * signs
 *
 * One lies along its surface's texture, so the software renderer paints it
 * into the surface's cached picture, and the others draw the part of the
 * surface it covers once more. */

#ifndef HL_DECAL_H
#define HL_DECAL_H

#include "model.h"

/* One of decals.wad's: how much of its one colour, a byte for each texel */
typedef struct {
    int w, h;
    byte color[3];
    byte nearest;		/* the palette's for it */
    const byte *data;
} hl_mark_t;

/* As it is kept, all of it in words of four bytes */
typedef struct {
    int mark, surf, lasting;	/* lasting: a sign, that is never taken away */
    float s, t;			/* its middle, in texels of the surface */
} hl_place_t;

typedef struct hl_decal_s {
    const struct hl_decal_s *next;	/* on the same surface, over this */
    const hl_mark_t *mark;
    hl_place_t at;
    float ds, dt;		/* texels of the surface to one of its own */
} hl_decal_t;

#define HL_DECALS 1024

#ifdef HAVE_HALFLIFE

void HL_DecalsNewMap(void);
/* The first of those on a surface */
const hl_decal_t *HL_SurfDecals(const msurface_t *surf);
/* All there are, for the world's: the n-th, or NULL.  Each surface's come
 * by its first one. */
const hl_decal_t *HL_FirstDecal(int n, msurface_t **surf);
void HL_EachMark(void (*each)(const hl_mark_t *mark));
/* Into the surface's picture that r_drawsurf has just been given */
void HL_PaintDecals(void);
/* Those on a surface that is seen through, by themselves: they are not.  As
 * large as the surface's picture is at its largest, and 255 beside them */
struct surfcache_s *HL_DecalSheet(msurface_t *surf);

/* For a saved game: how many of HL_DECALS, and back */
int HL_KeepDecals(hl_place_t *out);
void HL_PutDecals(const hl_place_t *in, int count);

#else

#define HL_DecalsNewMap() ((void)0)
#define HL_SurfDecals(surf) (NULL)
#define HL_DecalSheet(surf) (NULL)
#define HL_FirstDecal(n, surf) (NULL)
#define HL_EachMark(each) ((void)(each))
#define HL_PaintDecals() ((void)0)

#endif

#endif /* HL_DECAL_H */
