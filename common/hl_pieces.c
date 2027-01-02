/*
Copyright (C) 2026 The libretro team

This program is free software; you can redistribute it and/or
modify it under the terms of the GNU General Public License
as published by the Free Software Foundation; either version 2
of the License, or (at your option) any later version.

See the GNU General Public License for more details.
*/
/* hl_pieces.c -- what lies about (hl_pieces.h) */

#ifdef HAVE_HALFLIFE

#include <math.h>
#include <string.h>

#include "forget.h"

#include "quakedef.h"
#include "client.h"
#include "hl_local.h"
#include "hl_net.h"
#include "hl_pieces.h"
#include "host.h"
#include "render.h"
#include "sound.h"

#define PIECES 192

enum { PIECE_FREE = 0, PIECE_FALLS, PIECE_LIES, PIECE_RISES };

typedef struct {
    int kind, model, body;
    int sound;			/* how it lands: hl_pieces.h */
    int mode, alpha;
    float die, scale;
    vec3_t org, vel, angles, spin;
} piece_t;

static piece_t pieces[PIECES];
static int piece_next;		/* the oldest, when there is no room */
static float piece_heard;	/* not before then again */
static hl_look_t piece_looks[PIECES];

static const struct { const char *name; int count; } piece_sounds[PIECE_SOUNDS] = {
    { NULL, 0 }, { "player/pl_shell%d.wav", 3 }, { "weapons/sshell%d.wav", 3 },
    { "debris/glass%d.wav", 3 }, { "debris/metal%d.wav", 3 },
    { "debris/flesh%d.wav", 3 }, { "debris/wood%d.wav", 3 },
    { "debris/concrete%d.wav", 3 }
};

/* Read before they are heard */
void
HL_PiecesNewMap(void)
{
    char name[40];
    int i, j;

    memset(pieces, 0, sizeof(pieces));
    piece_next = 0;
    piece_heard = 0;
    for (i = 1; i < PIECE_SOUNDS; i++)
	for (j = 1; j <= piece_sounds[i].count; j++) {
	    snprintf(name, sizeof(name), piece_sounds[i].name, j);
	    HL_ClientPrecacheSound(name);
	}
}

static qboolean
HL_IsPiece(int model)
{
    return model > 0 && model < HL_MODELS && hls.models[model]
	&& hls.models[model]->type != mod_brush;
}

static piece_t *
HL_NewPiece(int kind, int model, const vec3_t org, float life)
{
    piece_t *p;
    int i;

    for (i = 0; i < PIECES; i++)
	if (pieces[(piece_next + i) % PIECES].kind == PIECE_FREE)
	    break;
    p = &pieces[(piece_next + i) % PIECES];
    piece_next = (piece_next + i + 1) % PIECES;
    memset(p, 0, sizeof(*p));
    p->kind  = kind;
    p->model = model;
    p->die   = (float)hls.time + life;
    p->scale = 1;
    p->alpha = 255;
    VectorCopy(org, p->org);
    return p;
}

void
HL_Shell(int model, const vec3_t org, const vec3_t vel, float yaw, int sound, float life)
{
    piece_t *p;

    if (!HL_IsPiece(model))
	return;
    p = HL_NewPiece(PIECE_FALLS, model, org, life);
    VectorCopy(vel, p->vel);
    p->angles[YAW]  = yaw;
    p->spin[PITCH]  = HL_RandomFloat(-512, 511);
    p->spin[YAW]    = HL_RandomFloat(-256, 255);
    p->spin[ROLL]   = HL_RandomFloat(-256, 255);
    p->sound        = sound == 1 ? PIECE_SHELL : sound == 2 ? PIECE_SHOTSHELL : 0;
}

/* All over a box, each its own way */
void
HL_Break(int model, const vec3_t org, const vec3_t size, const vec3_t vel, float random,
	 int count, float life, int flags)
{
    int i, j, bodies;
    vec3_t at;

    if (!HL_IsPiece(model))
	return;
    bodies = HL_ModelFrames(model);
    if (!count)			/* one to every foot of what there is to see */
	count = (int)((size[0] * size[1] + size[1] * size[2] + size[2] * size[0]) / 432);
    count = qclamp(count, 1, 64);
    for (i = 0; i < count; i++) {
	piece_t *p;
	for (j = 0; j < 3; j++)
	    at[j] = org[j] + size[j] * HL_RandomFloat(-0.5f, 0.5f);
	p = HL_NewPiece(PIECE_FALLS, model, at, life + HL_RandomFloat(0, 1));
	p->body = bodies > 1 ? HL_RandomLong(0, bodies - 1) : 0;
	for (j = 0; j < 3; j++) {
	    p->vel[j]    = vel[j] + HL_RandomFloat(j == 2 ? 0 : -random, random);
	    p->angles[j] = HL_RandomFloat(-256, 255);
	    p->spin[j]   = HL_RandomFloat(-256, 255);
	}
	p->sound = flags & 1 ? PIECE_GLASS : flags & 2 ? PIECE_METAL : flags & 4 ? PIECE_FLESH
	    : flags & 8 ? PIECE_WOOD : flags & 64 ? PIECE_CONCRETE : 0;
	if (flags & (1 | 32)) {
	    p->mode  = HL_RENDER_TEXTURE;
	    p->alpha = 128;
	}
    }
}

/* From somewhere in a box, or on a line, up to where the water ends */
void
HL_Bubbles(const vec3_t from, const vec3_t to, float height, int model, int count,
	   float speed, qboolean line)
{
    int i, j, frames;

    if (!HL_IsPiece(model))
	return;
    frames = HL_ModelFrames(model);
    for (i = 0; i < qmin(count, 64); i++) {
	const float along = HL_RandomFloat(0, 1), rise = speed > 0
	    ? HL_RandomFloat(speed * 0.8f, speed * 1.2f) : HL_RandomFloat(80, 140);
	piece_t *p;
	vec3_t at;
	float life;
	for (j = 0; j < 3; j++)
	    at[j] = from[j] + (to[j] - from[j]) * (line ? along : HL_RandomFloat(0, 1));
	life = (from[2] + height - at[2]) / rise - 0.1f;
	if (life <= 0)
	    continue;
	p = HL_NewPiece(PIECE_RISES, model, at, qmin(life, 10.0f));
	p->vel[2]  = rise;
	p->spin[0] = HL_RandomFloat(-3, 3);	/* (when it goes to which side) */
	p->body    = frames > 1 ? HL_RandomLong(0, frames - 1) : 0;
	p->mode    = HL_RENDER_ALPHA;
	p->alpha   = 192;
	p->scale   = 1 / HL_RandomFloat(2, 5);
    }
}

static void
HL_Falls(piece_t *p, float dt)
{
    const hl_ref_t had = hl_globals.trace_ent;
    hl_move_t tr;
    vec3_t to;
    float into, speed;
    int i;

    p->vel[2] -= hl_movevars.gravity * dt;
    VectorMA(p->org, dt, p->vel, to);
    tr = HL_Move(p->org, vec3_origin, vec3_origin, to, HL_TRACE_NOMONSTERS, NULL);
    hl_globals.trace_ent = had;		/* (that is the game's) */
    if (tr.allsolid) {
	p->kind = PIECE_LIES;
	return;
    }
    VectorCopy(tr.endpos, p->org);
    VectorMA(p->angles, dt, p->spin, p->angles);
    if (tr.fraction == 1)
	return;

    speed = Length(p->vel);
    if (p->sound && speed > 60 && hls.time >= piece_heard) {
	char name[40];
	snprintf(name, sizeof(name), piece_sounds[p->sound].name,
		 HL_RandomLong(1, piece_sounds[p->sound].count));
	HL_ClientSound(0, 0, name, p->org, qmin(speed / 450, 1.0f), 1, 0, 100);
	piece_heard = (float)hls.time + 0.05f;
    }
    into = DotProduct(p->vel, tr.normal) * 1.5f;	/* half of it comes back */
    for (i = 0; i < 3; i++)
	p->vel[i] = (p->vel[i] - tr.normal[i] * into) * 0.7f;
    VectorMA(p->org, 0.1f, tr.normal, p->org);
    VectorScale(p->spin, 0.6f, p->spin);
    if (tr.normal[2] > 0.7f && Length(p->vel) < 40) {
	p->kind = PIECE_LIES;
	p->angles[PITCH] = p->angles[ROLL] = 0;
    }
}

void
HL_ShowPieces(void)
{
    const float now = (float)hls.time, dt = (float)host_frametime;
    int i;

    for (i = 0; i < PIECES; i++) {
	piece_t *p = &pieces[i];
	hl_look_t *look = &piece_looks[i];
	const float left = p->die - now;
	entity_t ent;

	if (p->kind == PIECE_FREE)
	    continue;
	if (left <= 0) {
	    p->kind = PIECE_FREE;
	    continue;
	}
	memset(&ent, 0, sizeof(ent));
	if (p->kind == PIECE_FALLS)
	    HL_Falls(p, dt);
	VectorCopy(p->org, ent.origin);
	VectorCopy(p->angles, ent.angles);
	if (p->kind == PIECE_RISES) {
	    p->org[2] += p->vel[2] * dt;
	    VectorCopy(p->org, ent.origin);
	    ent.origin[0] += sinf(now * 5 + p->spin[0]) * 2;
	    ent.origin[1] += cosf(now * 4 + p->spin[0]) * 2;
	    ent.frame = p->body;
	}
	memset(look, 0, sizeof(*look));
	look->scale = p->scale;
	look->rendermode = p->mode;
	look->alpha = p->alpha;
	memset(look->color, 255, 3);
	look->pose.body = p->body;
	if (left < 0.5f) {	/* it goes out */
	    if (!p->mode)
		look->rendermode = HL_RENDER_TEXTURE;
	    look->alpha = (int)(p->alpha * left * 2);
	}
	ent.model = hls.models[p->model];
	ent.colormap = vid.colormap;
	ent.look = look;
	/* (the next in its place is another) */
	ent.motion_id = MOTION_OWN + i + PIECES * ((int)(p->die * 64) & 1023);
	if (cl_numvisedicts < MAX_VISEDICTS)
	    cl_visedicts[cl_numvisedicts++] = ent;
    }
}

static qboolean
HL_PieceIsSane(const piece_t *p)
{
    int i;

    for (i = 0; i < 3; i++)
	if (!(p->org[i] > -1e6f && p->org[i] < 1e6f && p->vel[i] > -1e6f && p->vel[i] < 1e6f
	      && p->angles[i] > -1e6f && p->angles[i] < 1e6f
	      && p->spin[i] > -1e6f && p->spin[i] < 1e6f))
	    return false;
    return p->kind >= PIECE_FALLS && p->kind <= PIECE_RISES && HL_IsPiece(p->model)
	&& p->scale > 0 && p->scale <= 16 && p->die < hls.time + 60;
}

void
HL_PiecesState(state_t *st)
{
    int i;

    State_Block(st, pieces, (int)(sizeof(pieces) / 4));
    State_Word(st, &piece_next);
    State_Word(st, &piece_heard);
    if (!st->loading)
	return;
    piece_next = qclamp(piece_next, 0, PIECES - 1);
    for (i = 0; i < PIECES; i++) {
	piece_t *p = &pieces[i];
	if (!HL_PieceIsSane(p)) {
	    p->kind = PIECE_FREE;
	    continue;
	}
	p->sound = qclamp(p->sound, 0, PIECE_SOUNDS - 1);
	p->alpha = qclamp(p->alpha, 0, 255);
	p->mode  = qclamp(p->mode, HL_RENDER_NORMAL, HL_RENDER_ADD);
	p->body  = qclamp(p->body, 0, qmax(HL_ModelFrames(p->model) - 1, 0));
    }
}

/* (forget.h) */
void HL_PiecesForget(void)
{
   FORGET(pieces);
   FORGET(piece_next);
   FORGET(piece_heard);
   FORGET(piece_looks);
}

#endif /* HAVE_HALFLIFE */
