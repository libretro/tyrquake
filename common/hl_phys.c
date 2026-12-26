/*
Copyright (C) 1996-1997 Id Software, Inc.
Copyright (C) 2026 The libretro team

This program is free software; you can redistribute it and/or
modify it under the terms of the GNU General Public License
as published by the Free Software Foundation; either version 2
of the License, or (at your option) any later version.

This program is distributed in the hope that it will be useful,
but WITHOUT ANY WARRANTY; without even the implied warranty of
MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.

See the GNU General Public License for more details.

You should have received a copy of the GNU General Public License
along with this program; if not, write to the Free Software
Foundation, Inc., 59 Temple Place - Suite 330, Boston, MA  02111-1307, USA.

*/
/* hl_phys.c -- how Half-Life's entities move: sv_phys.c and sv_move.c for
 * them, with what Half-Life adds (things that carry, turn and are pushed);
 * and the player, whom the game library moves by what it asks here */

#include <math.h>
#include <string.h>

#include "compat/strl.h"

#include "quakedef.h"
#include "console.h"
#define HL_API_FUNCS
#include "hl_local.h"
#include "hl_net.h"
#include "hl_x86.h"
#include "sys.h"
#include "world.h"

#define STOP_EPSILON 0.1f
#define CLIP_PLANES  5

static void
HL_CheckVelocity(hl_edict_t *e)
{
    const float most = hl_movevars.maxvelocity;
    int i;

    for (i = 0; i < 3; i++) {
	if (IS_NAN(EV1(e)->velocity[i]))
	    EV1(e)->velocity[i] = 0;
	if (IS_NAN(EV1(e)->origin[i]))
	    EV1(e)->origin[i] = 0;
	if (EV1(e)->velocity[i] > most)
	    EV1(e)->velocity[i] = most;
	else if (EV1(e)->velocity[i] < -most)
	    EV1(e)->velocity[i] = -most;
    }
}

/* False if it is gone afterwards */
static qboolean
HL_RunThinkAt(hl_edict_t *e, double now, float frametime)
{
    if (!(EV2(e)->flags & (HL_FL_KILLME | HL_FL_DORMANT))) {
	float t = EV2(e)->nextthink;
	if (t <= 0 || t > now + frametime)
	    return true;
	if (t < now)
	    t = (float)now;	/* (never back in time) */
	EV2(e)->nextthink = 0;
	hl_globals.time = t;
	hl_game.think(e);
	if (HL_GuestParked())
	    return false;
    }
    if (EV2(e)->flags & HL_FL_KILLME)
	HL_FreeEdict(e);
    return !e->isfree;
}

static qboolean
HL_RunThink(hl_edict_t *e)
{
    return HL_RunThinkAt(e, hls.time, hls.frametime);
}

static void
HL_SetTrace(const hl_move_t *tr)
{
    hl_globals.trace_allsolid = (float)tr->allsolid;
    hl_globals.trace_startsolid = (float)tr->startsolid;
    hl_globals.trace_fraction = tr->fraction;
    VectorCopy(tr->endpos, hl_globals.trace_endpos);
    VectorCopy(tr->normal, hl_globals.trace_plane_normal);
    hl_globals.trace_plane_dist = tr->dist;
    hl_globals.trace_ent = HL_Ref(tr->ent ? tr->ent : hl_edicts);
    hl_globals.trace_inopen = (float)tr->inopen;
    hl_globals.trace_inwater = (float)tr->inwater;
    hl_globals.trace_hitgroup = tr->hitgroup;
}

static void
HL_Impact(hl_edict_t *e, const hl_move_t *tr)
{
    hl_edict_t *o = tr->ent;

    if (!o || ((EV2(e)->flags | EV2(o)->flags) & HL_FL_KILLME))
	return;
    if (hl_game_new.should_collide && !hl_game_new.should_collide(e, o))
	return;
    hl_globals.time = (float)hls.time;
    if (EV2(e)->solid != SOLID_NOT) {
	HL_SetTrace(tr);
	hl_game.touch(e, o);
    }
    if (EV2(o)->solid != SOLID_NOT) {
	HL_SetTrace(tr);
	hl_game.touch(o, e);
    }
}

static int
HL_ClipVelocity(const vec3_t in, const vec3_t normal, vec3_t out, float overbounce)
{
    float backoff = DotProduct(in, normal) * overbounce;
    int i, blocked = 0;

    if (normal[2] > 0)
	blocked |= 1;		/* floor */
    if (!normal[2])
	blocked |= 2;		/* step */
    for (i = 0; i < 3; i++) {
	out[i] = in[i] - normal[i] * backoff;
	if (out[i] > -STOP_EPSILON && out[i] < STOP_EPSILON)
	    out[i] = 0;
    }
    return blocked;
}

static int
HL_MoveType(const hl_edict_t *e)
{
    if (EV2(e)->movetype == MOVETYPE_FLYMISSILE)
	return HL_TRACE_MISSILE;
    if (EV2(e)->solid == SOLID_TRIGGER || EV2(e)->solid == SOLID_NOT)
	return HL_TRACE_NOMONSTERS;
    return HL_TRACE_NORMAL;
}

/* A move that slides along what it meets.  1 floor, 2 wall, 4 stuck */
static int
HL_FlyMove(hl_edict_t *e, float time)
{
    vec3_t planes[CLIP_PLANES], original, primal, clipped, end;
    int bump, i, j, numplanes = 0, blocked = 0;
    float left = time;

    VectorCopy(EV1(e)->velocity, original);
    VectorCopy(EV1(e)->velocity, primal);
    for (bump = 0; bump < 4; bump++) {
	hl_move_t tr;

	if (!EV1(e)->velocity[0] && !EV1(e)->velocity[1] && !EV1(e)->velocity[2])
	    break;
	VectorMA(EV1(e)->origin, left, EV1(e)->velocity, end);
	tr = HL_Move(EV1(e)->origin, EV2(e)->mins, EV2(e)->maxs, end, HL_TRACE_NORMAL, e);
	if (tr.allsolid) {
	    VectorCopy(vec3_origin, EV1(e)->velocity);
	    return 4;
	}
	if (tr.fraction > 0) {
	    VectorCopy(tr.endpos, EV1(e)->origin);
	    VectorCopy(EV1(e)->velocity, original);
	    numplanes = 0;
	}
	if (tr.fraction == 1)
	    break;
	if (!tr.ent)
	    break;
	if (tr.normal[2] > 0.7f) {
	    blocked |= 1;
	    if (EV2(tr.ent)->solid == SOLID_BSP || EV2(tr.ent)->solid == SOLID_SLIDEBOX
		|| EV2(tr.ent)->movetype == HL_MOVE_PUSHSTEP
		|| (EV2(tr.ent)->flags & HL_FL_CLIENT)) {
		EV2(e)->flags |= HL_FL_ONGROUND;
		EV2(e)->groundentity = HL_Ref(tr.ent);
	    }
	}
	if (!tr.normal[2])
	    blocked |= 2;
	HL_Impact(e, &tr);
	if (e->isfree)
	    break;
	left -= left * tr.fraction;
	if (numplanes >= CLIP_PLANES) {
	    VectorCopy(vec3_origin, EV1(e)->velocity);
	    break;
	}
	VectorCopy(tr.normal, planes[numplanes]);
	numplanes++;

	if (numplanes == 1 && EV2(e)->movetype == MOVETYPE_WALK
	    && (!(EV2(e)->flags & HL_FL_ONGROUND) || EV2(e)->friction != 1)) {
	    HL_ClipVelocity(original, planes[0], clipped,
			    planes[0][2] > 0.7f ? 1
			    : 1 + hl_movevars.bounce * (1 - EV2(e)->friction));
	    VectorCopy(clipped, EV1(e)->velocity);
	    VectorCopy(clipped, original);
	} else {
	    for (i = 0; i < numplanes; i++) {
		HL_ClipVelocity(original, planes[i], clipped, 1);
		for (j = 0; j < numplanes; j++)
		    if (j != i && DotProduct(clipped, planes[j]) < 0)
			break;
		if (j == numplanes)
		    break;
	    }
	    if (i != numplanes)
		VectorCopy(clipped, EV1(e)->velocity);
	    else {
		vec3_t dir;
		float d;
		if (numplanes != 2)
		    break;
		CrossProduct(planes[0], planes[1], dir);
		d = DotProduct(dir, EV1(e)->velocity);
		VectorScale(dir, d, EV1(e)->velocity);
	    }
	    if (DotProduct(EV1(e)->velocity, primal) <= 0) {
		VectorCopy(vec3_origin, EV1(e)->velocity);
		break;
	    }
	}
    }
    return blocked;
}

static void
HL_AddGravity(hl_edict_t *e)
{
    float g = EV2(e)->gravity ? EV2(e)->gravity : 1;

    EV1(e)->velocity[2] -= g * hl_movevars.gravity * hls.frametime;
    EV1(e)->velocity[2] += EV1(e)->basevelocity[2] * hls.frametime;
    EV1(e)->basevelocity[2] = 0;
    HL_CheckVelocity(e);
}

/*
===============================================================================

PUSHING

===============================================================================
*/
static hl_move_t
HL_PushEntity(hl_edict_t *e, const vec3_t push)
{
    vec3_t end;
    hl_move_t tr;

    VectorAdd(EV1(e)->origin, push, end);
    tr = HL_Move(EV1(e)->origin, EV2(e)->mins, EV2(e)->maxs, end, HL_MoveType(e), e);
    if (tr.fraction)
	VectorCopy(tr.endpos, EV1(e)->origin);
    HL_LinkEdict(e, true);
    if (tr.ent)
	HL_Impact(e, &tr);
    return tr;
}

typedef struct {
    hl_edict_t *e;
    vec3_t origin, angles;
} hl_pushed_t;

static hl_pushed_t hl_pushed[HL_EDICTS];

static qboolean
HL_CanBePushed(const hl_edict_t *e)
{
    return !e->isfree && EV2(e)->movetype != MOVETYPE_PUSH
	&& EV2(e)->movetype != MOVETYPE_NONE && EV2(e)->movetype != HL_MOVE_FOLLOW
	&& EV2(e)->movetype != MOVETYPE_NOCLIP;
}

/* The pusher has moved, straight or about its middle, and takes along what
 * stands on it and what is in its way.  False if something would not go:
 * everything is where it was. */
static qboolean
HL_Carry(hl_edict_t *pusher, const vec3_t from, const vec3_t fromangles,
	 const vec3_t move, const vec3_t turn, float movetime)
{
    vec3_t f0, r0, u0, f1, r1, u1;
    int i, j, count = 0;
    const int solid = EV2(pusher)->solid;

    if (solid == SOLID_NOT)
	return true;
    if (turn) {
	AngleVectors(fromangles, f0, r0, u0);
	AngleVectors(EV1(pusher)->angles, f1, r1, u1);
    }
    for (i = 1; i < hls.num_edicts; i++) {
	hl_edict_t *e = (HL_Edict(i)), *block;
	vec3_t go;

	if (e == pusher || !HL_CanBePushed(e))
	    continue;
	if (!((EV2(e)->flags & HL_FL_ONGROUND) && HL_EdictAt(EV2(e)->groundentity) == pusher)) {
	    if (EV2(e)->absmin[0] >= EV2(pusher)->absmax[0]
		|| EV2(e)->absmin[1] >= EV2(pusher)->absmax[1]
		|| EV2(e)->absmin[2] >= EV2(pusher)->absmax[2]
		|| EV2(e)->absmax[0] <= EV2(pusher)->absmin[0]
		|| EV2(e)->absmax[1] <= EV2(pusher)->absmin[1]
		|| EV2(e)->absmax[2] <= EV2(pusher)->absmin[2])
		continue;
	    if (!HL_TestPosition(e))
		continue;
	}
	if (EV2(e)->movetype != MOVETYPE_WALK)
	    EV2(e)->flags &= ~HL_FL_ONGROUND;

	hl_pushed[count].e = e;
	VectorCopy(EV1(e)->origin, hl_pushed[count].origin);
	VectorCopy(EV1(e)->angles, hl_pushed[count].angles);
	count++;

	if (turn) {
	    /* its middle, as the pusher has it, taken round */
	    vec3_t at, local;
	    if (EV2(e)->movetype == HL_MOVE_PUSHSTEP)
		VectorAdd(EV2(e)->absmin, EV2(e)->absmax, at);
	    if (EV2(e)->movetype == HL_MOVE_PUSHSTEP)
		VectorScale(at, 0.5f, at);
	    else
		VectorCopy(EV1(e)->origin, at);
	    VectorSubtract(at, from, at);
	    local[0] = DotProduct(at, f0);
	    local[1] = DotProduct(at, r0);
	    local[2] = DotProduct(at, u0);
	    for (j = 0; j < 3; j++)
		go[j] = local[0] * f1[j] + local[1] * r1[j] + local[2] * u1[j] - at[j];
	} else
	    VectorCopy(move, go);

	EV2(pusher)->solid = SOLID_NOT;
	HL_PushEntity(e, go);
	EV2(pusher)->solid = solid;
	if (e->isfree)
	    continue;
	if (turn) {
	    if (EV2(e)->flags & HL_FL_CLIENT) {
		/* (the view goes round with it) */
		EV2(e)->fixangle = 2;
		EV1(e)->avelocity[1] += turn[1];
	    } else if (EV2(e)->movetype != HL_MOVE_PUSHSTEP)
		EV1(e)->angles[1] += turn[1];
	}
	block = HL_TestPosition(e);
	if (!block)
	    continue;

	if (EV2(e)->mins[0] == EV2(e)->maxs[0])
	    continue;
	if (EV2(e)->solid == SOLID_NOT || EV2(e)->solid == SOLID_TRIGGER) {
	    EV2(e)->mins[0] = EV2(e)->mins[1] = 0;	/* a corpse */
	    VectorCopy(EV2(e)->mins, EV2(e)->maxs);
	    continue;
	}
	VectorCopy(hl_pushed[count - 1].origin, EV1(e)->origin);
	HL_LinkEdict(e, true);
	VectorCopy(from, EV1(pusher)->origin);
	if (turn)
	    VectorCopy(fromangles, EV1(pusher)->angles);
	HL_LinkEdict(pusher, false);
	EV2(pusher)->ltime -= movetime;
	hl_game.blocked(pusher, e);
	for (j = 0; j < count; j++) {
	    if (hl_pushed[j].e->isfree)
		continue;
	    VectorCopy(hl_pushed[j].origin, EV1(hl_pushed[j].e)->origin);
	    VectorCopy(hl_pushed[j].angles, EV1(hl_pushed[j].e)->angles);
	    if (EV2(hl_pushed[j].e)->flags & HL_FL_CLIENT)
		EV1(hl_pushed[j].e)->avelocity[1] = 0;
	    HL_LinkEdict(hl_pushed[j].e, false);
	}
	return false;
    }
    return true;
}

static qboolean
HL_PushMove(hl_edict_t *pusher, float movetime)
{
    vec3_t move, from;

    if (VectorCompare(EV1(pusher)->velocity, vec3_origin)) {
	EV2(pusher)->ltime += movetime;
	return true;
    }
    VectorScale(EV1(pusher)->velocity, movetime, move);
    VectorCopy(EV1(pusher)->origin, from);
    VectorAdd(from, move, EV1(pusher)->origin);
    EV2(pusher)->ltime += movetime;
    HL_LinkEdict(pusher, false);
    return HL_Carry(pusher, from, NULL, move, NULL, movetime);
}

static qboolean
HL_PushTurn(hl_edict_t *pusher, float movetime)
{
    vec3_t turn, from;

    if (VectorCompare(EV1(pusher)->avelocity, vec3_origin)) {
	EV2(pusher)->ltime += movetime;
	return true;
    }
    VectorScale(EV1(pusher)->avelocity, movetime, turn);
    VectorCopy(EV1(pusher)->angles, from);
    VectorAdd(from, turn, EV1(pusher)->angles);
    EV2(pusher)->ltime += movetime;
    HL_LinkEdict(pusher, false);
    return HL_Carry(pusher, EV1(pusher)->origin, from, vec3_origin, turn, movetime);
}

static void
HL_Pusher(hl_edict_t *e)
{
    const float before = EV2(e)->ltime;
    const float think = EV2(e)->nextthink;
    float movetime = hls.frametime;

    if (think < before + movetime) {
	movetime = think - before;
	if (movetime < 0)
	    movetime = 0;
    }
    if (movetime) {
	if (!VectorCompare(EV1(e)->avelocity, vec3_origin)) {
	    if (!VectorCompare(EV1(e)->velocity, vec3_origin)) {
		if (HL_PushTurn(e, movetime)) {
		    float after = EV2(e)->ltime;
		    EV2(e)->ltime = before;
		    HL_PushMove(e, movetime);
		    if (EV2(e)->ltime < after)
			EV2(e)->ltime = after;
		}
	    } else
		HL_PushTurn(e, movetime);
	} else
	    HL_PushMove(e, movetime);
    }

    if (think > before && ((EV2(e)->flags & HL_FL_ALWAYSTHINK) || think <= EV2(e)->ltime)) {
	EV2(e)->nextthink = 0;
	hl_globals.time = (float)hls.time;
	hl_game.think(e);
    }
}

/*
===============================================================================

THE OTHERS

===============================================================================
*/
/* (the sky counts too) */
static qboolean
HL_IsWater(int contents)
{
    return contents <= CONTENTS_WATER && contents > -15;
}

static qboolean
HL_CheckWater(hl_edict_t *e)
{
    vec3_t p;
    int c;

    p[0] = (EV2(e)->absmin[0] + EV2(e)->absmax[0]) * 0.5f;
    p[1] = (EV2(e)->absmin[1] + EV2(e)->absmax[1]) * 0.5f;
    p[2] = EV2(e)->absmin[2] + 1;
    EV2(e)->watertype = CONTENTS_EMPTY;
    EV2(e)->waterlevel = 0;
    c = HL_TruePointContents(p);
    if (HL_IsWater(c)) {
	EV2(e)->watertype = c;
	EV2(e)->waterlevel = 1;
	if (EV2(e)->absmin[2] == EV2(e)->absmax[2]) {
	    EV2(e)->waterlevel = 3;
	} else {
	    p[2] = (EV2(e)->absmin[2] + EV2(e)->absmax[2]) * 0.5f;
	    c = HL_PointContents(p);
	    if (HL_IsWater(c)) {
		EV2(e)->waterlevel = 2;
		VectorAdd(p, EV2(e)->view_ofs, p);
		c = HL_PointContents(p);
		if (HL_IsWater(c))
		    EV2(e)->waterlevel = 3;
	    }
	}
    }
    return EV2(e)->waterlevel > 1;
}

static void
HL_WaterTransition(hl_edict_t *e)
{
    vec3_t p;
    int c;

    p[0] = (EV2(e)->absmin[0] + EV2(e)->absmax[0]) * 0.5f;
    p[1] = (EV2(e)->absmin[1] + EV2(e)->absmax[1]) * 0.5f;
    p[2] = EV2(e)->absmin[2] + 1;
    c = HL_PointContents(p);
    if (!EV2(e)->watertype) {	/* just spawned here */
	EV2(e)->watertype = c;
	EV2(e)->waterlevel = 1;
	return;
    }
    if (HL_IsWater(c)) {
	if (EV2(e)->watertype == CONTENTS_EMPTY) {
	    HL_ClientSound(HL_NUM(e), 0, "player/pl_wade1.wav", EV1(e)->origin, 1, 0.8f, 0, 100);
	    EV1(e)->velocity[2] *= 0.5f;
	}
	HL_CheckWater(e);
    } else {
	EV2(e)->watertype = CONTENTS_EMPTY;
	EV2(e)->waterlevel = 0;
    }
}

static void
HL_Toss(hl_edict_t *e)
{
    hl_move_t tr;
    vec3_t move;
    float backoff;

    HL_CheckWater(e);
    if (!HL_RunThink(e))
	return;
    if (EV1(e)->velocity[2] > 0 || !HL_EdictAt(EV2(e)->groundentity)
	|| (EV2(HL_EdictAt(EV2(e)->groundentity))->flags & (HL_FL_MONSTER | HL_FL_CLIENT)))
	EV2(e)->flags &= ~HL_FL_ONGROUND;
    if ((EV2(e)->flags & HL_FL_ONGROUND) && VectorCompare(EV1(e)->velocity, vec3_origin)) {
	VectorCopy(vec3_origin, EV1(e)->avelocity);
	if (VectorCompare(EV1(e)->basevelocity, vec3_origin))
	    return;		/* at rest */
    }
    HL_CheckVelocity(e);
    if (EV2(e)->movetype != MOVETYPE_FLY && EV2(e)->movetype != MOVETYPE_FLYMISSILE
	&& EV2(e)->movetype != HL_MOVE_BOUNCEMISSILE)
	HL_AddGravity(e);

    VectorMA(EV1(e)->angles, hls.frametime, EV1(e)->avelocity, EV1(e)->angles);
    VectorAdd(EV1(e)->velocity, EV1(e)->basevelocity, EV1(e)->velocity);
    HL_CheckVelocity(e);
    VectorScale(EV1(e)->velocity, hls.frametime, move);
    VectorSubtract(EV1(e)->velocity, EV1(e)->basevelocity, EV1(e)->velocity);
    tr = HL_PushEntity(e, move);
    HL_CheckVelocity(e);
    if (e->isfree)
	return;
    if (tr.allsolid) {
	VectorCopy(vec3_origin, EV1(e)->velocity);
	VectorCopy(vec3_origin, EV1(e)->avelocity);
	return;
    }
    if (tr.fraction == 1) {
	HL_WaterTransition(e);
	return;
    }
    backoff = EV2(e)->movetype == MOVETYPE_BOUNCE ? 2 - EV2(e)->friction
	: EV2(e)->movetype == HL_MOVE_BOUNCEMISSILE ? 2 : 1;
    VectorCopy(EV1(e)->velocity, move);
    HL_ClipVelocity(move, tr.normal, EV1(e)->velocity, backoff);

    if (tr.normal[2] > 0.7f) {
	float speed;
	VectorAdd(EV1(e)->velocity, EV1(e)->basevelocity, move);
	speed = DotProduct(move, move);
	if (EV1(e)->velocity[2] < hl_movevars.gravity * hls.frametime) {
	    EV2(e)->flags |= HL_FL_ONGROUND;	/* it rolls */
	    EV2(e)->groundentity = HL_Ref(tr.ent);
	    EV1(e)->velocity[2] = 0;
	}
	if (speed < 900 || (EV2(e)->movetype != MOVETYPE_BOUNCE
			    && EV2(e)->movetype != HL_MOVE_BOUNCEMISSILE)) {
	    EV2(e)->flags |= HL_FL_ONGROUND;
	    EV2(e)->groundentity = HL_Ref(tr.ent);
	    VectorCopy(vec3_origin, EV1(e)->velocity);
	    VectorCopy(vec3_origin, EV1(e)->avelocity);
	} else {
	    VectorScale(EV1(e)->velocity, (1 - tr.fraction) * hls.frametime * 0.9f, move);
	    VectorMA(move, (1 - tr.fraction) * hls.frametime * 0.9f,
		     EV1(e)->basevelocity, move);
	    HL_PushEntity(e, move);
	}
	if (e->isfree)
	    return;
    }
    HL_WaterTransition(e);
}

/* How much of a floating thing is under water */
static float
HL_Submerged(const hl_edict_t *e)
{
    vec3_t p;
    const float bottom = EV2(e)->absmin[2];
    float under, over, at;
    int i;

    /* halved five times, from the half that the surface is in */
    p[0] = (EV2(e)->absmin[0] + EV2(e)->absmax[0]) * 0.5f;
    p[1] = (EV2(e)->absmin[1] + EV2(e)->absmax[1]) * 0.5f;
    at = (bottom + EV2(e)->absmax[2]) * 0.5f;
    if (EV2(e)->waterlevel < 2) {
	under = bottom;
	over = at;
    } else {
	under = at;
	over = p[2] = EV2(e)->absmax[2];
	if (EV2(e)->waterlevel == 3 && HL_PointContents(p) == CONTENTS_WATER)
	    return EV2(e)->maxs[2] - EV2(e)->mins[2];
    }
    for (i = 0; i < 5; i++) {
	p[2] = (under + over) * 0.5f;
	if (HL_PointContents(p) == CONTENTS_WATER)
	    under = p[2];
	else
	    over = p[2];
    }
    return (under + over) * 0.5f - bottom;
}

static void
HL_Step(hl_edict_t *e)
{
    const qboolean onground = (EV2(e)->flags & HL_FL_ONGROUND) != 0;
    qboolean inwater;
    int i;

    HL_CheckVelocity(e);
    if (EV2(e)->waterlevel) {		/* it was in there, and is slower for it */
	EV2(e)->flags |= HL_FL_INWATER;
	VectorMA(EV1(e)->velocity, -0.8f * EV2(e)->waterlevel * hls.frametime,
		 EV1(e)->velocity, EV1(e)->velocity);
    } else
	EV2(e)->flags &= ~HL_FL_INWATER;
    inwater = HL_CheckWater(e);
    if ((EV2(e)->flags & HL_FL_FLOAT) && EV2(e)->waterlevel > 0) {
	float lift = HL_Submerged(e) * EV2(e)->skin * hls.frametime;
	HL_AddGravity(e);
	EV1(e)->velocity[2] += lift;
    }
    if (!onground && !(EV2(e)->flags & HL_FL_FLY)
	&& !((EV2(e)->flags & HL_FL_SWIM) && EV2(e)->waterlevel > 0) && !inwater)
	HL_AddGravity(e);

    if (!VectorCompare(EV1(e)->velocity, vec3_origin)
	|| !VectorCompare(EV1(e)->basevelocity, vec3_origin)) {
	EV2(e)->flags &= ~HL_FL_ONGROUND;
	/* friction for what slides on the floor; the dead hang over edges */
	if (onground && (EV2(e)->health > 0 || HL_CheckBottom(e))) {
	    float speed = sqrtf(EV1(e)->velocity[0] * EV1(e)->velocity[0]
				+ EV1(e)->velocity[1] * EV1(e)->velocity[1]);
	    if (speed) {
		float control = speed < hl_movevars.stopspeed ? hl_movevars.stopspeed : speed;
		float now = speed - hls.frametime * control
		    * hl_movevars.friction * EV2(e)->friction;
		EV2(e)->friction = 1;
		if (now < 0)
		    now = 0;
		now /= speed;
		EV1(e)->velocity[0] *= now;
		EV1(e)->velocity[1] *= now;
	    }
	}
	VectorAdd(EV1(e)->velocity, EV1(e)->basevelocity, EV1(e)->velocity);
	HL_CheckVelocity(e);
	HL_FlyMove(e, hls.frametime);
	if (e->isfree)
	    return;
	HL_CheckVelocity(e);
	VectorSubtract(EV1(e)->velocity, EV1(e)->basevelocity, EV1(e)->velocity);
	HL_CheckVelocity(e);
	for (i = 0; i < 4; i++) {
	    vec3_t p;
	    p[0] = EV1(e)->origin[0] + ((i & 1) ? EV2(e)->maxs[0] : EV2(e)->mins[0]);
	    p[1] = EV1(e)->origin[1] + ((i & 2) ? EV2(e)->maxs[1] : EV2(e)->mins[1]);
	    p[2] = EV1(e)->origin[2] + EV2(e)->mins[2] - 1;
	    if (HL_PointContents(p) == CONTENTS_SOLID) {
		EV2(e)->flags |= HL_FL_ONGROUND;	/* (and on what: no matter) */
		break;
	    }
	}
	HL_LinkEdict(e, true);
	if (e->isfree)
	    return;
    } else if (hl_globals.force_retouch != 0) {
	hl_move_t tr = HL_Move(EV1(e)->origin, EV2(e)->mins, EV2(e)->maxs, EV1(e)->origin,
			       HL_TRACE_NORMAL, e);
	if ((tr.fraction < 1 || tr.startsolid) && tr.ent)
	    HL_Impact(e, &tr);
	if (e->isfree)
	    return;
    }
    if (HL_RunThink(e))
	HL_WaterTransition(e);
}

/* What moves under somebody moves him too: a belt, or a push */
static void
HL_CheckGround(hl_edict_t *e, float time)
{
    if (EV2(e)->flags & HL_FL_ONGROUND) {
	hl_edict_t *g = HL_EdictAt(EV2(e)->groundentity);
	if (g && (EV2(g)->flags & HL_FL_CONVEYOR)) {
	    if (EV2(e)->flags & HL_FL_BASEVELOCITY)
		VectorMA(EV1(e)->basevelocity, EV2(g)->speed, EV1(g)->movedir, EV1(e)->basevelocity);
	    else
		VectorScale(EV1(g)->movedir, EV2(g)->speed, EV1(e)->basevelocity);
	    EV2(e)->flags |= HL_FL_BASEVELOCITY;
	}
    }
    if (!(EV2(e)->flags & HL_FL_BASEVELOCITY)) {
	/* (it keeps what it had when it is let go) */
	VectorMA(EV1(e)->velocity, 1 + time * 0.5f, EV1(e)->basevelocity, EV1(e)->velocity);
	VectorCopy(vec3_origin, EV1(e)->basevelocity);
    }
    EV2(e)->flags &= ~HL_FL_BASEVELOCITY;
}

void
HL_Physics(void)
{
    int i;

    hl_globals.time = (float)hls.time;
    hl_game.start_frame();

    for (i = 0; i < hls.num_edicts; i++) {
	hl_edict_t *e = (HL_Edict(i));

	if (e->isfree)
	    continue;
	if (hl_globals.force_retouch)
	    HL_LinkEdict(e, true);
	if (e->isfree || HL_IsPlayer(i))
	    continue;		/* the players have moved already */
	HL_CheckGround(e, hls.frametime);

	switch (EV2(e)->movetype) {
	case MOVETYPE_PUSH:
	    HL_Pusher(e);
	    break;
	case MOVETYPE_NONE:
	    HL_RunThink(e);
	    break;
	case HL_MOVE_FOLLOW:
	    if (!HL_RunThink(e))
		break;
	    if (!HL_EdictAt(EV2(e)->aiment) || HL_EdictAt(EV2(e)->aiment)->isfree) {
		EV2(e)->movetype = MOVETYPE_NONE;
		break;
	    }
	    VectorAdd(EV1(HL_EdictAt(EV2(e)->aiment))->origin, EV1(e)->v_angle, EV1(e)->origin);
	    VectorCopy(EV1(HL_EdictAt(EV2(e)->aiment))->angles, EV1(e)->angles);
	    HL_LinkEdict(e, true);
	    break;
	case MOVETYPE_NOCLIP:
	    if (!HL_RunThink(e))
		break;
	    VectorMA(EV1(e)->angles, hls.frametime, EV1(e)->avelocity, EV1(e)->angles);
	    VectorMA(EV1(e)->origin, hls.frametime, EV1(e)->velocity, EV1(e)->origin);
	    HL_LinkEdict(e, false);
	    break;
	case MOVETYPE_STEP:
	case HL_MOVE_PUSHSTEP:
	    HL_Step(e);
	    break;
	case MOVETYPE_TOSS:
	case MOVETYPE_BOUNCE:
	case HL_MOVE_BOUNCEMISSILE:
	case MOVETYPE_FLY:
	case MOVETYPE_FLYMISSILE:
	    HL_Toss(e);
	    break;
	default:
	    HL_RunThink(e);
	    break;
	}
	if (HL_GuestParked())
	    return;		/* (the others wait for it) */
	if (!e->isfree && (EV2(e)->flags & HL_FL_KILLME))
	    HL_FreeEdict(e);
    }
    if (hl_globals.force_retouch)
	hl_globals.force_retouch--;
}

/*
===============================================================================

MONSTERS' STEPS

===============================================================================
*/
#define DI_NODIR -1

qboolean
HL_CheckBottom(hl_edict_t *e)
{
    vec3_t mins, maxs, start, stop;
    hl_move_t tr;
    float mid, bottom;
    int x, y;

    VectorAdd(EV1(e)->origin, EV2(e)->mins, mins);
    VectorAdd(EV1(e)->origin, EV2(e)->maxs, maxs);
    start[2] = mins[2] - 1;
    for (x = 0; x < 2; x++)
	for (y = 0; y < 2; y++) {
	    start[0] = x ? maxs[0] : mins[0];
	    start[1] = y ? maxs[1] : mins[1];
	    if (HL_PointContents(start) != CONTENTS_SOLID)
		goto realcheck;
	}
    return true;

  realcheck:
    start[2] = mins[2] + hl_movevars.stepsize;
    start[0] = stop[0] = (mins[0] + maxs[0]) * 0.5f;
    start[1] = stop[1] = (mins[1] + maxs[1]) * 0.5f;
    stop[2] = start[2] - 2 * hl_movevars.stepsize;
    tr = HL_Move(start, vec3_origin, vec3_origin, stop, HL_TRACE_NOMONSTERS, e);
    if (tr.fraction == 1)
	return false;
    mid = bottom = tr.endpos[2];
    for (x = 0; x < 2; x++)
	for (y = 0; y < 2; y++) {
	    start[0] = stop[0] = x ? maxs[0] : mins[0];
	    start[1] = stop[1] = y ? maxs[1] : mins[1];
	    tr = HL_Move(start, vec3_origin, vec3_origin, stop, HL_TRACE_NOMONSTERS, e);
	    if (tr.fraction != 1 && tr.endpos[2] > bottom)
		bottom = tr.endpos[2];
	    if (tr.fraction == 1 || mid - tr.endpos[2] > hl_movevars.stepsize)
		return false;
	}
    return true;
}

static qboolean
HL_MoveStep(hl_edict_t *e, const vec3_t move, qboolean relink)
{
    vec3_t from, to, end;
    hl_move_t tr;
    float dz;
    int i;

    VectorCopy(EV1(e)->origin, from);
    if (EV2(e)->flags & (HL_FL_SWIM | HL_FL_FLY)) {
	/* up or down to the enemy, and then without */
	for (i = 0; i < 2; i++) {
	    hl_edict_t *enemy = HL_EdictAt(EV2(e)->enemy);
	    VectorAdd(EV1(e)->origin, move, to);
	    if (i == 0 && enemy) {
		dz = EV1(e)->origin[2] - EV1(enemy)->origin[2];
		if (dz > 40)
		    to[2] -= 8;
		if (dz < 30)
		    to[2] += 8;
	    }
	    tr = HL_Move(EV1(e)->origin, EV2(e)->mins, EV2(e)->maxs, to, HL_TRACE_NORMAL, e);
	    if (tr.fraction == 1) {
		if ((EV2(e)->flags & HL_FL_SWIM)
		    && HL_PointContents(tr.endpos) == CONTENTS_EMPTY)
		    return false;
		VectorCopy(tr.endpos, EV1(e)->origin);
		if (relink)
		    HL_LinkEdict(e, true);
		return true;
	    }
	    if (!enemy)
		break;
	}
	return false;
    }

    VectorAdd(from, move, to);
    to[2] += hl_movevars.stepsize;
    VectorCopy(to, end);
    end[2] -= hl_movevars.stepsize * 2;
    tr = HL_Move(to, EV2(e)->mins, EV2(e)->maxs, end, HL_TRACE_NORMAL, e);
    if (tr.allsolid)
	return false;
    if (tr.startsolid) {
	to[2] -= hl_movevars.stepsize;
	tr = HL_Move(to, EV2(e)->mins, EV2(e)->maxs, end, HL_TRACE_NORMAL, e);
	if (tr.allsolid || tr.startsolid)
	    return false;
    }
    if (tr.fraction == 1) {
	if (!(EV2(e)->flags & HL_FL_PARTIALGROUND))
	    return false;	/* over an edge */
	VectorAdd(EV1(e)->origin, move, EV1(e)->origin);
	if (relink)
	    HL_LinkEdict(e, true);
	EV2(e)->flags &= ~HL_FL_ONGROUND;
	return true;
    }
    VectorCopy(tr.endpos, EV1(e)->origin);
    if (!HL_CheckBottom(e)) {
	if (EV2(e)->flags & HL_FL_PARTIALGROUND) {
	    if (relink)
		HL_LinkEdict(e, true);
	    return true;
	}
	VectorCopy(from, EV1(e)->origin);
	return false;
    }
    EV2(e)->flags &= ~HL_FL_PARTIALGROUND;
    EV2(e)->groundentity = HL_Ref(tr.ent);
    if (relink)
	HL_LinkEdict(e, true);
    return true;
}

/* mode 1: world only; 2: without touching anything on the way.  It has
 * moved after either, and who only wanted to know puts it back. */
int
HL_WalkMove(hl_edict_t *e, float yaw, float dist, int mode)
{
    vec3_t move, from;
    int ok;

    if (!(EV2(e)->flags & (HL_FL_FLY | HL_FL_SWIM | HL_FL_ONGROUND)))
	return 0;
    yaw = yaw * (float)(M_PI * 2 / 360);
    move[0] = cosf(yaw) * dist;
    move[1] = sinf(yaw) * dist;
    move[2] = 0;
    if (!mode)
	return HL_MoveStep(e, move, true);
    VectorCopy(EV1(e)->origin, from);
    if (mode == 1) {
	/* (for how the way is found: nobody stands in it) */
	hl_move_t tr;
	vec3_t to, end;
	VectorAdd(from, move, to);
	to[2] += hl_movevars.stepsize;
	VectorCopy(to, end);
	end[2] -= hl_movevars.stepsize * 2;
	tr = HL_Move(to, EV2(e)->mins, EV2(e)->maxs, end, HL_TRACE_WORLDONLY, e);
	if (tr.allsolid)
	    return 0;
	if (tr.startsolid) {
	    to[2] -= hl_movevars.stepsize;
	    tr = HL_Move(to, EV2(e)->mins, EV2(e)->maxs, end, HL_TRACE_WORLDONLY, e);
	    if (tr.allsolid || tr.startsolid)
		return 0;
	}
	if (tr.fraction == 1)
	    return 0;
	VectorCopy(tr.endpos, EV1(e)->origin);
	ok = HL_CheckBottom(e);
	if (ok) {
	    EV2(e)->flags &= ~HL_FL_PARTIALGROUND;
	    EV2(e)->groundentity = HL_Ref(tr.ent ? tr.ent : hl_edicts);
	    HL_LinkEdict(e, true);
	} else
	    VectorCopy(from, EV1(e)->origin);
	return ok;
    }
    return HL_MoveStep(e, move, false);
}

void
HL_ChangeAngle(hl_edict_t *e, int axis, float ideal, float speed)
{
    float now = anglemod(EV1(e)->angles[axis]);
    float move;

    if (now == ideal)
	return;
    move = ideal - now;
    if (ideal > now) {
	if (move >= 180)
	    move -= 360;
    } else if (move <= -180)
	move += 360;
    if (move > speed)
	move = speed;
    else if (move < -speed)
	move = -speed;
    EV1(e)->angles[axis] = anglemod(now + move);
}

static qboolean
HL_StepDirection(hl_edict_t *e, float yaw, float dist)
{
    vec3_t move;
    float a = yaw * (float)(M_PI * 2 / 360);

    move[0] = cosf(a) * dist;
    move[1] = sinf(a) * dist;
    move[2] = 0;
    if (HL_MoveStep(e, move, false)) {
	HL_LinkEdict(e, true);
	return true;
    }
    HL_LinkEdict(e, true);
    return false;
}

static void
HL_ChaseDir(hl_edict_t *e, const vec3_t goal, float dist)
{
    float olddir, turnaround, dx, dy, d[3], tdir;

    olddir = anglemod((int)(EV2(e)->ideal_yaw / 45) * 45.0f);
    turnaround = anglemod(olddir - 180);
    dx = goal[0] - EV1(e)->origin[0];
    dy = goal[1] - EV1(e)->origin[1];
    d[1] = dx > 10 ? 0.0f : dx < -10 ? 180.0f : DI_NODIR;
    d[2] = dy < -10 ? 270.0f : dy > 10 ? 90.0f : DI_NODIR;

    if (d[1] != DI_NODIR && d[2] != DI_NODIR) {
	tdir = d[1] == 0 ? (d[2] == 90 ? 45.0f : 315.0f) : (d[2] == 90 ? 135.0f : 215.0f);
	if (tdir != turnaround && HL_StepDirection(e, tdir, dist))
	    return;
    }
    if ((Q_rand() & 1) || fabsf(dy) > fabsf(dx)) {
	tdir = d[1];
	d[1] = d[2];
	d[2] = tdir;
    }
    if (d[1] != DI_NODIR && d[1] != turnaround && HL_StepDirection(e, d[1], dist))
	return;
    if (d[2] != DI_NODIR && d[2] != turnaround && HL_StepDirection(e, d[2], dist))
	return;
    if (olddir != DI_NODIR && HL_StepDirection(e, olddir, dist))
	return;
    if (Q_rand() & 1) {
	for (tdir = 0; tdir <= 315; tdir += 45)
	    if (tdir != turnaround && HL_StepDirection(e, tdir, dist))
		return;
    } else {
	for (tdir = 315; tdir >= 0; tdir -= 45)
	    if (tdir != turnaround && HL_StepDirection(e, tdir, dist))
		return;
    }
    if (turnaround != DI_NODIR && HL_StepDirection(e, turnaround, dist))
	return;
    EV2(e)->ideal_yaw = olddir;
    if (!HL_CheckBottom(e))
	EV2(e)->flags |= HL_FL_PARTIALGROUND;
}

/* mode 0: the way it has turned to, or any that brings it nearer; 1: straight
 * there */
void
HL_MoveToOrigin(hl_edict_t *e, const float *goal, float dist, int mode)
{
    vec3_t dir;

    if (!(EV2(e)->flags & (HL_FL_FLY | HL_FL_SWIM | HL_FL_ONGROUND)))
	return;
    VectorSubtract(goal, EV1(e)->origin, dir);
    if (mode == 0) {
	if (!HL_StepDirection(e, EV2(e)->ideal_yaw, dist))
	    HL_ChaseDir(e, goal, dist);
	return;
    }
    if (!(EV2(e)->flags & (HL_FL_FLY | HL_FL_SWIM)))
	dir[2] = 0;
    VectorNormalize(dir);
    VectorScale(dir, dist, dir);
    HL_MoveStep(e, dir, true);
}

/*
===============================================================================

THE PLAYER

===============================================================================
*/
static hl_playermove_t *hl_pm_at;
#define hl_pm (*hl_pm_at)
static hl_pmfuncs_t hl_pm_funcs;

/* The model of one of the things in the way: they have its number */
static model_t *
HL_PmModel(hl_ref_t number)
{
    return number > 0 && number <= HL_MODELS ? hls.models[number - 1] : NULL;
}

static void
HL_PmTrace(const hl_move_t *in, int ent, hl_pmtrace_t *out)
{
    memset(out, 0, sizeof(*out));
    out->allsolid = in->allsolid;
    out->startsolid = in->startsolid;
    out->inopen = in->inopen;
    out->inwater = in->inwater;
    out->fraction = in->fraction;
    VectorCopy(in->endpos, out->endpos);
    VectorCopy(in->normal, out->plane_normal);
    out->plane_dist = in->dist;
    out->ent = ent;
    out->hitgroup = in->hitgroup;
}

static hl_pmtrace_t
HL_PmSweep(const float *start, const float *end, int flags, int usehull,
	   int skip, hl_ref_t ignore)
{
    hl_pmtrace_t best;
    hl_move_t nothing;
    const float *mins = usehull == 2 ? vec3_origin : hl_pm.player_mins[usehull & 3];
    const float *maxs = usehull == 2 ? vec3_origin : hl_pm.player_maxs[usehull & 3];
    vec3_t size, from, to;
    int i;

    VectorCopy(start, from);
    VectorCopy(end, to);
    VectorSubtract(maxs, mins, size);
    memset(&nothing, 0, sizeof(nothing));
    nothing.fraction = 1;
    VectorCopy(to, nothing.endpos);
    HL_PmTrace(&nothing, -1, &best);

    for (i = 0; i < hl_pm.numphysent; i++) {
	hl_physent_t *pe = &hl_pm.physents[i];
	hl_move_t tr;
	if (i > 0 && (flags & 8))
	    break;		/* the world only */
	if (i == skip || (ignore && HL_GuestIgnores(ignore, pe)))
	    continue;
	if (pe->solid == SOLID_NOT)
	    continue;		/* water */
	if ((flags & 4) && pe->rendermode)
	    continue;		/* no glass */
	if (HL_PmModel(pe->model)) {
	    const model_t *m = HL_PmModel(pe->model);
	    hull_t *hull = usehull == 2 ? (hull_t *)&m->hulls[0]
		: HL_HullForSize(m, size);
	    vec3_t ofs;
	    if (usehull == 2)
		VectorCopy(pe->origin, ofs);
	    else {
		VectorSubtract(hull->clip_mins, mins, ofs);
		VectorAdd(ofs, pe->origin, ofs);
	    }
	    HL_HullTrace(hull, ofs, pe->angles, from, to, &tr);
	} else {
	    vec3_t bmins, bmaxs;
	    if ((flags & 1) && pe->studiomodel)
		continue;
	    VectorSubtract(pe->mins, maxs, bmins);
	    VectorSubtract(pe->maxs, mins, bmaxs);
	    HL_HullTrace(HL_HullForBox(bmins, bmaxs), pe->origin, NULL, from, to, &tr);
	}
	if (tr.allsolid)
	    tr.startsolid = true;
	if (tr.startsolid)
	    tr.fraction = 0;
	if (tr.fraction < best.fraction)
	    HL_PmTrace(&tr, i, &best);
    }
    return best;
}

static hl_pmtrace_t
PM_PlayerTrace(float *start, float *end, int flags, int ignore)
{
    return HL_PmSweep(start, end, flags, hl_pm.usehull, ignore, 0);
}

static hl_pmtrace_t
PM_PlayerTraceEx(float *start, float *end, int flags, hl_ref_t ignore)
{
    return HL_PmSweep(start, end, flags, hl_pm.usehull, -1, ignore);
}

static hl_pmtrace_t *
PM_TraceLine(float *start, float *end, int flags, int usehull, int ignore)
{
    static hl_pmtrace_t tr;

    (void)flags;
    tr = HL_PmSweep(start, end, 0, usehull, ignore, 0);
    return &tr;
}

static hl_pmtrace_t *
PM_TraceLineEx(float *start, float *end, int flags, int usehull,
	       hl_ref_t ignore)
{
    static hl_pmtrace_t tr;

    (void)flags;
    tr = HL_PmSweep(start, end, 0, usehull, -1, ignore);
    return &tr;
}

static int
HL_PmTest(float *pos, hl_pmtrace_t *out, hl_ref_t ignore)
{
    const float *mins = hl_pm.player_mins[hl_pm.usehull & 3];
    const float *maxs = hl_pm.player_maxs[hl_pm.usehull & 3];
    vec3_t size, at;
    int i;

    VectorCopy(pos, at);
    if (out)
	*out = HL_PmSweep(at, at, 0, hl_pm.usehull, -1, ignore);
    VectorSubtract(maxs, mins, size);
    for (i = 0; i < hl_pm.numphysent; i++) {
	hl_physent_t *pe = &hl_pm.physents[i];
	int c;
	if (pe->solid == SOLID_NOT || (ignore && HL_GuestIgnores(ignore, pe)))
	    continue;
	if (HL_PmModel(pe->model)) {
	    const model_t *m = HL_PmModel(pe->model);
	    hull_t *hull = hl_pm.usehull == 2 ? (hull_t *)&m->hulls[0]
		: HL_HullForSize(m, size);
	    vec3_t ofs;
	    if (hl_pm.usehull == 2)
		VectorCopy(pe->origin, ofs);
	    else {
		VectorSubtract(hull->clip_mins, mins, ofs);
		VectorAdd(ofs, pe->origin, ofs);
	    }
	    c = HL_InHull(hull, ofs, pe->angles, at);
	} else {
	    vec3_t bmins, bmaxs;
	    VectorSubtract(pe->mins, maxs, bmins);
	    VectorSubtract(pe->maxs, mins, bmaxs);
	    c = HL_InHull(HL_HullForBox(bmins, bmaxs), pe->origin, NULL, at);
	}
	if (c == CONTENTS_SOLID)
	    return i;
    }
    return -1;
}

static int
PM_TestPosition(float *pos, hl_pmtrace_t *tr)
{
    return HL_PmTest(pos, tr, 0);
}

static int
PM_TrueContents(float *p)
{
    vec3_t at;

    VectorCopy(p, at);
    return SV_HullPointContents(&hls.worldmodel->hulls[0],
				hls.worldmodel->hulls[0].firstclipnode, at);
}

static int
PM_PointContents(float *p, int *truecontents)
{
    vec3_t at;
    int i, c;

    if (!hl_pm.physents[0].model)
	return CONTENTS_SOLID;
    VectorCopy(p, at);
    c = PM_TrueContents(at);
    if (truecontents)
	*truecontents = c;
    if (c == CONTENTS_SOLID)
	return c;
    if (c <= CONTENTS_CURRENT_0 && c >= CONTENTS_CURRENT_DOWN)
	c = CONTENTS_WATER;
    for (i = 1; i < hl_pm.numphysent; i++) {
	hl_physent_t *pe = &hl_pm.physents[i];
	if (pe->solid != SOLID_NOT || !HL_PmModel(pe->model))
	    continue;
	if (HL_InHull(&HL_PmModel(pe->model)->hulls[0], pe->origin, pe->angles, at)
	    != CONTENTS_EMPTY)
	    return pe->skin;
    }
    return c;
}

static int
PM_HullPointContents(hull_t *hull, int num, float *p)
{
    return num < 0 || !hull ? num : SV_HullPointContents((hull_t *)hull, num, p);
}

static const char *
PM_InfoValue(const char *s, const char *key)
{
    return HL_InfoValue(s, key);
}

static void
PM_Particle(float *org, int color, float life, int zpos, int zvel)
{
    (void)org; (void)color; (void)life; (void)zpos; (void)zvel;
}

static void
PM_NPrintf(int idx, char *fmt, ...)
{
    (void)idx; (void)fmt;
}

static void
PM_Printf(const char *fmt, ...)
{
    va_list ap;
    char msg[512];

    va_start(ap, fmt);
    vsnprintf(msg, sizeof(msg), fmt, ap);
    va_end(ap);
    Con_DPrintf("%s", msg);
}

static double
PM_FloatTime(void)
{
    return hls.time;
}

static void
PM_StuckTouch(int ent, hl_pmtrace_t *tr)
{
    int i;

    for (i = 0; i < hl_pm.numtouch; i++)
	if (hl_pm.touchindex[i].ent == ent)
	    return;
    if (hl_pm.numtouch >= HL_PHYSENTS)
	return;
    VectorCopy(hl_pm.velocity, tr->deltavelocity);
    tr->ent = ent;
    hl_pm.touchindex[hl_pm.numtouch++] = *tr;
}

static int
PM_ModelType(int number)
{
    const model_t *mod = HL_PmModel((hl_ref_t)number);

    if (!mod)
	return 0;
    /* (Half-Life's numbers: brush, sprite, alias, studio) */
    return mod->type == mod_brush ? 0 : mod->type == mod_sprite ? 1
	: mod->type == mod_alias ? 2 : 3;
}

static void
PM_ModelBounds(int number, float *mins, float *maxs)
{
    const model_t *mod = HL_PmModel((hl_ref_t)number);

    if (!mod)
	mod = hls.worldmodel;
    VectorCopy(mod->mins, mins);
    VectorCopy(mod->maxs, maxs);
}

/* A hull is handed out as a few words the library may look into: the first
 * node of it is the third. */
#define PM_HULLS 4
static hull_t *pm_hulls[PM_HULLS];
static int pm_hull;

hull_t *
HL_HullOf(hl_ref_t given)
{
    const hl_ref_t *number = (const hl_ref_t *)HL_At(given, 16);

    return number && *number > 0 && *number <= PM_HULLS && pm_hulls[*number - 1]
	? pm_hulls[*number - 1] : &hls.worldmodel->hulls[0];
}

static hull_t *
HL_PmHull(hl_physent_t *pe, float *offset)
{
    model_t *m = HL_PmModel(pe->model);
    vec3_t size;
    hull_t *hull;
    const float *mins = hl_pm.player_mins[hl_pm.usehull & 3];

    VectorSubtract(hl_pm.player_maxs[hl_pm.usehull & 3], mins, size);
    if (!m)
	m = hls.worldmodel;
    hull = hl_pm.usehull == 2 ? &m->hulls[0] : HL_HullForSize(m, size);
    VectorSubtract(hull->clip_mins, mins, offset);
    VectorAdd(offset, pe->origin, offset);
    return hull;
}

static void *
PM_HullForBsp(hl_physent_t *pe, float *offset)
{
    hull_t *hull = HL_PmHull(pe, offset);
    const int n = pm_hull = (pm_hull + 1) % PM_HULLS;
    int *given = (int *)(void *)((char *)hl_pm_at - 256) + 4 * n;

    pm_hulls[n] = hull;
    given[0] = n + 1;
    given[1] = 0;
    given[2] = hull->firstclipnode;
    given[3] = hull->lastclipnode;
    return given;
}

/* A line against a ladder and such, whatever it is made of */
static float
PM_TraceModel(hl_physent_t *pe, float *start, float *end, int *out)
{
    struct {
	qboolean allsolid, startsolid, inopen, inwater;
	float fraction;
	vec3_t endpos, normal;
	float dist;
	hl_ref_t ent;
	int hitgroup;
    } tr;
    vec3_t ofs;
    hl_move_t mv;
    const int was = hl_pm.usehull;
    hull_t *hull;

    hl_pm.usehull = 2;
    hull = HL_PmHull(pe, ofs);
    hl_pm.usehull = was;
    HL_HullTrace(hull, pe->origin, pe->angles, start, end, &mv);
    memset(&tr, 0, sizeof(tr));
    tr.allsolid = mv.allsolid;
    tr.startsolid = mv.startsolid;
    tr.inopen = mv.inopen;
    tr.inwater = mv.inwater;
    tr.fraction = mv.fraction;
    VectorCopy(mv.endpos, tr.endpos);
    VectorCopy(mv.normal, tr.normal);
    tr.dist = mv.dist;
    memcpy(out, &tr, sizeof(tr));
    return tr.fraction;
}

static void
PM_PlaySound(int channel, const char *sample, float volume, float attenuation,
	     int flags, int pitch)
{
    const int num = hl_pm.player_index + 1;

    if (hl_net.predicting)	/* (it is heard from who has the game) */
	return;
    HL_ClientSound(num, channel, sample, hl_pm.origin, volume, attenuation, flags, pitch);
    HL_NetSound(num, channel, sample, hl_pm.origin, volume, attenuation, flags, pitch);
}

static const char *
PM_TraceTexture(int ground, float *start, float *end)
{
    hl_physent_t *pe;

    if (ground < 0 || ground >= hl_pm.numphysent)
	return NULL;
    pe = &hl_pm.physents[ground];
    return HL_PmModel(pe->model) ? HL_TraceTexture(HL_PmModel(pe->model), pe->origin, pe->angles, start, end)
	: NULL;
}

static void *
PM_TraceSurface(int ground, float *start, float *end)
{
    (void)ground; (void)start; (void)end;
    return NULL;
}

static void
PM_PlaybackEvent(int flags, int client, unsigned short event, float delay,
		 float *org, float *angles, float f1, float f2, int i1, int i2,
		 int b1, int b2)
{
    (void)client; (void)delay;
    if (!event || event >= HL_EVENTS || hl_net.predicting)
	return;
    HL_ClientEvent(flags, hl_pm.player_index + 1, hls.events_name[event], org, angles, f1,
		   f2, i1, i2, b1, b2);
    HL_NetEvent(flags, hl_pm.player_index + 1, event, org, angles, f1, f2, i1, i2, b1, b2);
}

/* The library is gone, and what lay in its memory */
void
HL_PhysicsState(state_t *st)
{
    hl_ref_t at = hl_pm_at ? HL_Ref(hl_pm_at) : 0;

    State_Words(st, &at, 1);
    if (st->loading) {
	hl_pm_at = NULL;
	if (at >= 0x10100 && at < x86_size - sizeof(hl_playermove_t))
	    hl_pm_at = (hl_playermove_t *)HL_At(at, sizeof(hl_playermove_t));
	else
	    st->failed = true;
    }
}

void
HL_PhysicsShutdown(void)
{
    hl_pm_at = NULL;
}

void
HL_PhysicsInit(void)
{
    hl_pmfuncs_t f;
    int i;

    if (!hl_pm_at) {
	/* (in front of it: the hulls it is told of) */
	const hl_ref_t at = HL_GuestAlloc(256 + sizeof(hl_playermove_t));
	if (!at)
	    Host_Error("Half-Life: out of memory");
	hl_pm_at = (hl_playermove_t *)HL_At(at + 256, sizeof(hl_playermove_t));
    }
    memset(&hl_pm, 0, sizeof(hl_pm));
    hl_pm.movevars = HL_Ref(&hl_movevars);
    hl_pm.server = true;
    /* (the original says that it has given one and has not: what is there is
     * to be right before it is asked) */
    for (i = 0; i < 4; i++) {
	static const float half[4][2] = { {16, 36}, {16, 18}, {0, 0}, {32, 32} };
	int j;
	for (j = 0; j < 3; j++) {
	    hl_pm.player_maxs[i][j] = half[i][j == 2];
	    hl_pm.player_mins[i][j] = -hl_pm.player_maxs[i][j];
	}
	if (hl_game.hull_bounds)
	    hl_game.hull_bounds(i, hl_pm.player_mins[i], hl_pm.player_maxs[i]);
    }
    f.info_value = PM_InfoValue;
    f.particle = PM_Particle;
    f.test_position = PM_TestPosition;
    f.con_nprintf = PM_NPrintf;
    f.con_dprintf = PM_Printf;
    f.con_printf = PM_Printf;
    f.float_time = PM_FloatTime;
    f.stuck_touch = PM_StuckTouch;
    f.point_contents = PM_PointContents;
    f.true_point_contents = PM_TrueContents;
    f.hull_point_contents = PM_HullPointContents;
    f.player_trace = PM_PlayerTrace;
    f.trace_line = PM_TraceLine;
    f.random_long = HL_RandomLong;
    f.random_float = HL_RandomFloat;
    f.model_type = PM_ModelType;
    f.model_bounds = PM_ModelBounds;
    f.hull_for_bsp = PM_HullForBsp;
    f.trace_model = PM_TraceModel;
    f.file_size = HL_FileSize;
    f.load_file = HL_LoadFilePm;
    f.free_file = HL_FreeFile;
    f.mem_fgets = HL_MemGets;
    f.play_sound = PM_PlaySound;
    f.trace_texture = PM_TraceTexture;
    f.playback_event = PM_PlaybackEvent;
    f.player_trace_ex = PM_PlayerTraceEx;
    f.test_position_ex = HL_PmTest;
    f.trace_line_ex = PM_TraceLineEx;
    f.trace_surface = PM_TraceSurface;
    hl_pm_funcs = f;
    HL_GivePmFuncs(&hl_pm, &f);
    if (hl_game.pm_init)
	hl_game.pm_init(&hl_pm);
}

static void
HL_PhysEnt(hl_physent_t *pe, const hl_edict_t *e)
{
    model_t *m = EV2(e)->modelindex > 0 && EV2(e)->modelindex < HL_MODELS
	? hls.models[EV2(e)->modelindex] : NULL;

    memset(pe, 0, sizeof(*pe));
    VectorCopy(EV1(e)->origin, pe->origin);
    VectorCopy(EV1(e)->angles, pe->angles);
    VectorCopy(EV2(e)->mins, pe->mins);
    VectorCopy(EV2(e)->maxs, pe->maxs);
    pe->info = HL_NUM(e);
    /* A crate is its box to him, whatever it is made of: there may be nothing
     * of its shape left at his size. */
    if (EV2(e)->solid == SOLID_BSP || EV2(e)->solid == SOLID_NOT) {
	if (m && m->type == mod_brush)
	    pe->model = (hl_ref_t)EV2(e)->modelindex + 1;
    } else if (EV2(e)->solid == SOLID_BBOX && m && m->type == mod_studio
	       && Studio_Data(m) && (Studio_Data(m)->hdr->flags & STUDIO_HITBOXES))
	pe->studiomodel = (hl_ref_t)EV2(e)->modelindex + 1;
    if (m)
	strlcpy(pe->name, m->name, sizeof(pe->name));
    pe->solid = EV2(e)->solid;
    pe->skin = EV2(e)->skin;
    pe->rendermode = EV2(e)->rendermode;
    pe->frame = EV2(e)->frame;
    pe->sequence = EV2(e)->sequence;
    memcpy(pe->controller, EV2(e)->controller, 4);
    memcpy(pe->blending, EV2(e)->blending, 2);
    pe->movetype = EV2(e)->movetype;
    pe->takedamage = (int)EV2(e)->takedamage;
    pe->team = EV2(e)->team;
    pe->classnumber = EV3(e)->playerclass;
    memcpy(pe->iuser, EV3(e)->iuser, sizeof(pe->iuser));
    memcpy(pe->fuser, EV3(e)->fuser, sizeof(pe->fuser));
    memcpy(pe->vuser, EV3(e)->vuser, sizeof(pe->vuser));
}

static void
HL_PmEntities(const hl_edict_t *player, const vec3_t mins, const vec3_t maxs)
{
    int i;

    hl_pm.numphysent = hl_pm.nummoveent = hl_pm.numvisent = 0;
    HL_PhysEnt(&hl_pm.physents[0], hl_edicts);
    hl_pm.numphysent = 1;
    for (i = 1; i < hls.num_edicts; i++) {
	const hl_edict_t *e = (HL_Edict(i));
	const model_t *m;
	if (e->isfree || e == player || HL_EdictAt(EV2(e)->owner) == player)
	    continue;
	if (EV2(e)->solid != SOLID_BSP && EV2(e)->solid != SOLID_BBOX
	    && EV2(e)->solid != SOLID_SLIDEBOX && EV2(e)->solid != SOLID_NOT)
	    continue;
	if (EV2(e)->absmin[0] > maxs[0] || EV2(e)->absmin[1] > maxs[1]
	    || EV2(e)->absmin[2] > maxs[2] || EV2(e)->absmax[0] < mins[0]
	    || EV2(e)->absmax[1] < mins[1] || EV2(e)->absmax[2] < mins[2])
	    continue;
	m = EV2(e)->modelindex > 0 && EV2(e)->modelindex < HL_MODELS
	    ? hls.models[EV2(e)->modelindex] : NULL;
	if (EV2(e)->solid == SOLID_NOT) {
	    if (EV2(e)->skin >= -1 || !m || m->type != mod_brush)
		continue;
	    if (EV2(e)->skin == HL_CONTENTS_LADDER) {
		if (hl_pm.nummoveent < HL_MOVEENTS)
		    HL_PhysEnt(&hl_pm.moveents[hl_pm.nummoveent++], e);
		continue;
	    }
	}
	if ((EV2(e)->flags & HL_FL_MONSTERCLIP) && EV2(e)->solid == SOLID_BSP)
	    continue;
	if (VectorCompare(EV2(e)->size, vec3_origin))
	    continue;
	/* (what lies there flat is in nobody's way) */
	if (EV2(e)->mins[2] == 0 && EV2(e)->maxs[2] == 1)
	    continue;
	if (hl_pm.numphysent < HL_PHYSENTS)
	    HL_PhysEnt(&hl_pm.physents[hl_pm.numphysent++], e);
    }
}

/* By the library's rules, or by ours where it has none (hl_move.c).  It is
 * also done by who has joined a game, ahead of it (hl_net.c). */
void
HL_MovePlayer(hl_edict_t *e, const hl_usercmd_t *cmd)
{
    vec3_t mins, maxs;
    int i;

    hl_pm.player_index = HL_NUM(e) - 1;
    hl_pm.multiplayer = hl_net.maxplayers > 1;
    hl_pm.time = (float)(hls.player_time * 1000.0);
    hl_pm.frametime = (float)(cmd->msec * 0.001);
    VectorCopy(EV1(e)->origin, hl_pm.origin);
    VectorCopy(EV1(e)->v_angle, hl_pm.angles);
    VectorCopy(EV1(e)->v_angle, hl_pm.oldangles);
    VectorCopy(EV1(e)->velocity, hl_pm.velocity);
    VectorCopy(EV1(e)->movedir, hl_pm.movedir);
    VectorCopy(EV1(e)->basevelocity, hl_pm.basevelocity);
    VectorCopy(EV2(e)->view_ofs, hl_pm.view_ofs);
    VectorCopy(EV1(e)->punchangle, hl_pm.punchangle);
    hl_pm.duck_time = (float)EV3(e)->duck_time;
    hl_pm.in_duck = EV3(e)->in_duck;
    hl_pm.step_time = EV3(e)->step_time;
    hl_pm.step_left = EV3(e)->step_left;
    hl_pm.fall_velocity = EV3(e)->fall_velocity;
    hl_pm.swim_time = (float)EV3(e)->swim_time;
    hl_pm.effects = EV2(e)->effects;
    hl_pm.flags = EV2(e)->flags;
    hl_pm.usehull = (EV2(e)->flags & HL_FL_DUCKING) ? 1 : 0;
    hl_pm.gravity = EV2(e)->gravity;
    hl_pm.friction = EV2(e)->friction;
    hl_pm.oldbuttons = EV3(e)->oldbuttons;
    hl_pm.waterjumptime = EV2(e)->teleport_time;
    hl_pm.dead = EV2(e)->health <= 0;
    hl_pm.deadflag = EV2(e)->deadflag;
    hl_pm.spectator = false;
    hl_pm.movetype = EV2(e)->movetype;
    /* (what he stands on is kept: one who is stuck still stands) */
    hl_pm.waterlevel = EV2(e)->waterlevel;
    hl_pm.watertype = EV2(e)->watertype;
    hl_pm.maxspeed = hl_movevars.maxspeed;
    hl_pm.clientmaxspeed = EV3(e)->maxspeed;
    memcpy(hl_pm.iuser, EV3(e)->iuser, sizeof(hl_pm.iuser));
    memcpy(hl_pm.fuser, EV3(e)->fuser, sizeof(hl_pm.fuser));
    memcpy(hl_pm.vuser, EV3(e)->vuser, sizeof(hl_pm.vuser));
    hl_pm.cmd = *cmd;
    hl_pm.numtouch = 0;
    hl_pm.runfuncs = true;
    memcpy(hl_pm.physinfo, hl_net.joined ? hl_physinfo : HL_NetPhysInfo(HL_NUM(e)),
	   sizeof(hl_pm.physinfo));
    for (i = 0; i < 3; i++) {
	mins[i] = EV1(e)->origin[i] - 256;
	maxs[i] = EV1(e)->origin[i] + 256;
    }
    HL_PmEntities(e, mins, maxs);

    if (hl_game.pm_move)
	hl_game.pm_move(&hl_pm, true);
    else
	HL_OwnMove(&hl_pm, &hl_pm_funcs);

    EV2(e)->teleport_time = hl_pm.waterjumptime;
    VectorCopy(hl_pm.angles, EV1(e)->v_angle);
    VectorCopy(hl_pm.punchangle, EV1(e)->punchangle);
    VectorCopy(hl_pm.origin, EV1(e)->origin);
    VectorCopy(hl_pm.velocity, EV1(e)->velocity);
    VectorCopy(hl_pm.movedir, EV1(e)->movedir);
    VectorCopy(hl_pm.basevelocity, EV1(e)->basevelocity);
    VectorCopy(hl_pm.view_ofs, EV2(e)->view_ofs);
    EV3(e)->duck_time = (int)hl_pm.duck_time;
    EV3(e)->in_duck = hl_pm.in_duck;
    EV3(e)->step_time = hl_pm.step_time;
    EV3(e)->step_left = hl_pm.step_left;
    EV3(e)->fall_velocity = hl_pm.fall_velocity;
    EV3(e)->swim_time = (int)hl_pm.swim_time;
    EV2(e)->effects = hl_pm.effects;
    EV2(e)->flags = hl_pm.flags;
    EV2(e)->friction = hl_pm.friction;
    EV3(e)->oldbuttons = hl_pm.cmd.buttons;
    EV2(e)->deadflag = hl_pm.deadflag;
    EV2(e)->movetype = hl_pm.movetype;
    EV2(e)->waterlevel = hl_pm.waterlevel;
    EV2(e)->watertype = hl_pm.watertype;
    EV3(e)->maxspeed = hl_pm.clientmaxspeed;
    memcpy(EV3(e)->iuser, hl_pm.iuser, sizeof(hl_pm.iuser));
    memcpy(EV3(e)->fuser, hl_pm.fuser, sizeof(hl_pm.fuser));
    memcpy(EV3(e)->vuser, hl_pm.vuser, sizeof(hl_pm.vuser));
    if (hl_pm.onground >= 0 && hl_pm.onground < hl_pm.numphysent) {
	EV2(e)->flags |= HL_FL_ONGROUND;
	EV2(e)->groundentity = HL_Ref((HL_Edict(hl_pm.physents[hl_pm.onground].info)));
    } else
	EV2(e)->flags &= ~HL_FL_ONGROUND;

    /* he is seen turned as he looks, tilted a third of it */
    if (!EV2(e)->fixangle) {
	EV1(e)->angles[PITCH] = -EV1(e)->v_angle[PITCH] / 3;
	EV1(e)->angles[YAW] = EV1(e)->v_angle[YAW];
	EV1(e)->angles[ROLL] = 0;
    }
    VectorCopy(hl_pm.player_mins[hl_pm.usehull & 3], EV2(e)->mins);
    VectorCopy(hl_pm.player_maxs[hl_pm.usehull & 3], EV2(e)->maxs);
    VectorSubtract(EV2(e)->maxs, EV2(e)->mins, EV2(e)->size);
    if (!hl_net.predicting)
	HL_LinkEdict(e, true);
}

void
HL_RunPlayer(hl_edict_t *e, const hl_usercmd_t *cmd)
{
    vec3_t velocity;
    int i;

    if (e->isfree)
	return;
    if (cmd->msec > 50) {	/* in two halves */
	hl_usercmd_t half = *cmd;
	half.msec = cmd->msec / 2;
	HL_RunPlayer(e, &half);
	half.impulse = 0;
	HL_RunPlayer(e, &half);
	return;
    }

    if (hl_game.cmd_start)
	hl_game.cmd_start(e, cmd, (unsigned)Q_rand());
    HL_CheckGround(e, (float)(cmd->msec * 0.001));
    if (!EV2(e)->fixangle)
	VectorCopy(cmd->viewangles, EV1(e)->v_angle);
    VectorCopy(vec3_origin, EV1(e)->clbasevelocity);
    EV2(e)->button = cmd->buttons;
    EV2(e)->light_level = cmd->lightlevel;
    if (cmd->impulse)
	EV2(e)->impulse = cmd->impulse;

    hl_globals.time = (float)hls.player_time;
    hl_globals.frametime = (float)(cmd->msec * 0.001);
    hl_game.player_prethink(e);
    if (e->isfree || !HL_RunThinkAt(e, hls.player_time, (float)(cmd->msec * 0.001)))
	return;
    if (!VectorCompare(EV1(e)->basevelocity, vec3_origin))
	VectorCopy(EV1(e)->basevelocity, EV1(e)->clbasevelocity);

    HL_MovePlayer(e, cmd);

    VectorCopy(EV1(e)->velocity, velocity);
    for (i = 0; i < hl_pm.numtouch; i++) {
	const hl_pmtrace_t *t = &hl_pm.touchindex[i];
	hl_move_t tr;
	hl_edict_t *other;
	if (t->ent < 0 || t->ent >= hl_pm.numphysent)
	    continue;
	memset(&tr, 0, sizeof(tr));
	tr.allsolid = t->allsolid;
	tr.startsolid = t->startsolid;
	tr.fraction = t->fraction;
	VectorCopy(t->endpos, tr.endpos);
	VectorCopy(t->plane_normal, tr.normal);
	tr.dist = t->plane_dist;
	tr.ent = (HL_Edict(hl_pm.physents[t->ent].info));
	if (tr.ent == e)
	    continue;
	VectorCopy(t->deltavelocity, EV1(e)->velocity);
	other = tr.ent;
	tr.ent = e;	/* (what he ran into is told first) */
	HL_Impact(other, &tr);
    }
    VectorCopy(velocity, EV1(e)->velocity);

    hl_globals.time = (float)hls.player_time;
    hl_globals.frametime = (float)(cmd->msec * 0.001);
    HL_NetPutBack(e);		/* (his weapon is fired in it) */
    hl_game.player_postthink(e);
    HL_NetPutForth();
    if (hl_game.cmd_end)
	hl_game.cmd_end(e);
    if (EV2(e)->flags & HL_FL_KILLME)
	EV2(e)->flags &= ~HL_FL_KILLME;
    hls.player_time += cmd->msec * 0.001;
}
