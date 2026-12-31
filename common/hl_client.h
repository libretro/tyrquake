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
    float wide;			/* above 1: so much wider than it is */
} hl_look_t;

/* What a model has of another: legs that go another way than the body, or a
 * place in somebody's hand.  NULL: neither. */
typedef struct {
    int gait;			/* the sequence of the legs, 0: the body's */
    float gaitframe;		/* in frames of it */
    const struct entity_s *on;	/* whose bones it takes where it has the same */
} hl_dress_t;
#ifdef HAVE_HALFLIFE
const hl_dress_t *HL_Dress(const hl_look_t *look);
#else
#define HL_Dress(look) ((const hl_dress_t *)NULL)
#endif

/* A beam as it is drawn now */
enum { HL_BEAM_LINE, HL_BEAM_CYLINDER, HL_BEAM_DISK, HL_BEAM_TORUS };
#define HL_BEAM_SINE     0x10
#define HL_BEAM_SOLID    0x20
#define HL_BEAM_SHADEIN  0x40
#define HL_BEAM_SHADEOUT 0x80
typedef struct {
    struct model_s *sprite;
    int shape, frame, flags;
    vec3_t from, to;
    float radius;		/* of a ring around from */
    float width;		/* to each side */
    float noise;		/* how crooked, by its length */
    float bright;		/* 0 to 1 */
    float time, scroll;		/* how often its picture goes by in a second */
    byte color[3];
    unsigned seed;
} hl_beam_t;
int HL_Beams(const hl_beam_t **list);
void R_DrawBeams(void);

/* The game's own numbers and pictures, over the view */
void HL_DrawHud(void);

qboolean R_StudioAttachment(const struct entity_s *e, int num, vec3_t org);
void R_DrawStudioModel(struct entity_s *e);
extern float r_studiotint[3];	/* the colour of its light */

#endif /* HL_CLIENT_H */
