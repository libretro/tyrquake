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
/* hl_move.c -- the player's movement, for a game library that leaves it to
 * the engine
 *
 * From interface 140 on the library moves the player itself.  Opposing Force
 * and Blue Shift are from before, and get what the engine had: Quake's way
 * of walking, with ladders.  It works on the same structure, so
 * all around it is the same for both.
 */

#include <math.h>
#include <string.h>

#include "quakedef.h"
#define HL_API_FUNCS
#include "hl_local.h"

static hl_playermove_t *pm;
static const hl_pmfuncs_t *pf;
static vec3_t wish_forward, wish_right;
static hl_physent_t *ladder;


static hl_pmtrace_t
Trace(const vec3_t from, const vec3_t to)
{
    return pf->player_trace((float *)from, (float *)to, 0, -1);
}

static void
Clip(const vec3_t in, const vec3_t normal, vec3_t out, float overbounce)
{
    const float back = DotProduct(in, normal) * overbounce;
    int i;

    for (i = 0; i < 3; i++) {
	out[i] = in[i] - normal[i] * back;
	if (out[i] > -0.1f && out[i] < 0.1f)
	    out[i] = 0;
    }
}

static void
Touch(const hl_pmtrace_t *tr)
{
    int i;

    for (i = 0; i < pm->numtouch; i++)
	if (pm->touchindex[i].ent == tr->ent)
	    return;
    if (pm->numtouch >= HL_PHYSENTS)
	return;
    pm->touchindex[pm->numtouch] = *tr;
    VectorCopy(pm->velocity, pm->touchindex[pm->numtouch].deltavelocity);
    pm->numtouch++;
}

/* Along the velocity, sliding on what is in the way */
static void
Fly(void)
{
    vec3_t planes[5], first, was, end;
    float left = pm->frametime;
    int bump, count = 0, i, j;

    VectorCopy(pm->velocity, first);
    VectorCopy(pm->velocity, was);
    for (bump = 0; bump < 4; bump++) {
	hl_pmtrace_t tr;
	if (!pm->velocity[0] && !pm->velocity[1] && !pm->velocity[2])
	    break;
	VectorMA(pm->origin, left, pm->velocity, end);
	tr = Trace(pm->origin, end);
	if (tr.allsolid) {
	    VectorCopy(vec3_origin, pm->velocity);
	    return;
	}
	if (tr.fraction > 0) {
	    VectorCopy(tr.endpos, pm->origin);
	    VectorCopy(pm->velocity, was);
	    count = 0;
	}
	if (tr.fraction == 1)
	    break;
	Touch(&tr);
	left -= left * tr.fraction;
	if (count >= 5) {
	    VectorCopy(vec3_origin, pm->velocity);
	    break;
	}
	VectorCopy(tr.plane_normal, planes[count]);
	count++;
	/* in the air walls are bounced off a little */
	if (count == 1 && (pm->onground == -1 || pm->friction != 1)) {
	    float bounce = planes[0][2] > 0.7f ? 1 : 1 + hl_movevars.bounce * (1 - pm->friction);
	    Clip(was, planes[0], pm->velocity, bounce);
	    VectorCopy(pm->velocity, was);
	    continue;
	}
	for (i = 0; i < count; i++) {
	    Clip(was, planes[i], pm->velocity, 1);
	    for (j = 0; j < count; j++)
		if (j != i && DotProduct(pm->velocity, planes[j]) < 0)
		    break;
	    if (j == count)
		break;
	}
	if (i == count) {	/* along the crease */
	    vec3_t dir;
	    float d;
	    if (count != 2) {
		VectorCopy(vec3_origin, pm->velocity);
		break;
	    }
	    CrossProduct(planes[0], planes[1], dir);
	    d = DotProduct(dir, pm->velocity);
	    VectorScale(dir, d, pm->velocity);
	}
	if (DotProduct(pm->velocity, first) <= 0) {
	    VectorCopy(vec3_origin, pm->velocity);
	    break;
	}
    }
}

static qboolean
InWater(void)
{
    vec3_t p;
    int c, whole = CONTENTS_EMPTY;

    pm->waterlevel = 0;
    pm->watertype = CONTENTS_EMPTY;
    p[0] = pm->origin[0];
    p[1] = pm->origin[1];
    p[2] = pm->origin[2] + pm->player_mins[pm->usehull][2] + 1;
    c = pf->point_contents(p, &whole);
    if (c <= CONTENTS_WATER && c != CONTENTS_SKY && c != HL_CONTENTS_LADDER) {
	pm->watertype = c;
	pm->waterlevel = 1;
	p[2] = pm->origin[2] + (pm->player_mins[pm->usehull][2]
				+ pm->player_maxs[pm->usehull][2]) * 0.5f;
	c = pf->point_contents(p, NULL);
	if (c <= CONTENTS_WATER && c != CONTENTS_SKY) {
	    pm->waterlevel = 2;
	    p[2] = pm->origin[2] + pm->view_ofs[2];
	    c = pf->point_contents(p, NULL);
	    if (c <= CONTENTS_WATER && c != CONTENTS_SKY)
		pm->waterlevel = 3;
	}
	/* a current: from east on round, then up and down */
	if (whole <= -9 && whole >= -14) {
	    static const float way[6][3] = {
		{1, 0, 0}, {0, 1, 0}, {-1, 0, 0}, {0, -1, 0}, {0, 0, 1}, {0, 0, -1}
	    };
	    VectorMA(pm->basevelocity, 50.0f * pm->waterlevel,
		     way[-9 - whole], pm->basevelocity);
	}
    }
    return pm->waterlevel > 1;
}

static void
Categorize(void)
{
    vec3_t down;
    hl_pmtrace_t tr;

    InWater();
    if (pm->velocity[2] > 180) {
	pm->onground = -1;
	return;
    }
    VectorCopy(pm->origin, down);
    down[2] -= 2;
    tr = Trace(pm->origin, down);
    pm->onground = tr.plane_normal[2] < 0.7f ? -1 : tr.ent;
    if (pm->onground == -1)
	return;
    pm->waterjumptime = 0;
    if (pm->waterlevel < 2 && !tr.startsolid && !tr.allsolid)
	VectorCopy(tr.endpos, pm->origin);
    if (tr.ent > 0)
	Touch(&tr);
}

static float
Gravity(void)
{
    return (pm->gravity ? pm->gravity : 1) * hl_movevars.gravity;
}

static void
Friction(void)
{
    const float speed = Length(pm->velocity);
    float drop = 0, now;

    if (pm->waterjumptime || speed < 0.1f)
	return;
    if (pm->onground != -1) {
	vec3_t start, stop;
	hl_pmtrace_t tr;
	float friction = hl_movevars.friction, control;
	/* (more at the edge of a drop) */
	start[0] = stop[0] = pm->origin[0] + pm->velocity[0] / speed * 16;
	start[1] = stop[1] = pm->origin[1] + pm->velocity[1] / speed * 16;
	start[2] = pm->origin[2] + pm->player_mins[pm->usehull][2];
	stop[2] = start[2] - 34;
	tr = Trace(start, stop);
	if (tr.fraction == 1)
	    friction *= hl_movevars.edgefriction;
	friction *= pm->friction;
	control = speed < hl_movevars.stopspeed ? hl_movevars.stopspeed : speed;
	drop = control * friction * pm->frametime;
    }
    now = speed - drop;
    if (now < 0)
	now = 0;
    VectorScale(pm->velocity, now / speed, pm->velocity);
}

static void
Accelerate(const vec3_t dir, float speed, float accel, float most)
{
    const float now = DotProduct(pm->velocity, dir);
    float add = (speed > most ? most : speed) - now, by;

    if (pm->dead || pm->waterjumptime || add <= 0)
	return;
    by = accel * pm->frametime * speed * pm->friction;
    if (by > add)
	by = add;
    VectorMA(pm->velocity, by, dir, pm->velocity);
}

/* What the keys ask for: a direction, and how fast */
static float
Wish(vec3_t dir, qboolean flat)
{
    float speed;
    int i;

    for (i = 0; i < 3; i++)
	dir[i] = wish_forward[i] * pm->cmd.forwardmove + wish_right[i] * pm->cmd.sidemove;
    if (flat)
	dir[2] = 0;
    speed = VectorNormalize(dir);
    return speed > pm->maxspeed ? pm->maxspeed : speed;
}

static void
Walk(void)
{
    vec3_t dir, org, vel, down, up, dest;
    hl_pmtrace_t tr;
    float speed, spd, before, after;
    const int ground = pm->onground;

    wish_forward[2] = wish_right[2] = 0;
    VectorNormalize(wish_forward);
    VectorNormalize(wish_right);
    speed = Wish(dir, true);
    pm->velocity[2] = 0;
    Accelerate(dir, speed, hl_movevars.accelerate, speed);
    pm->velocity[2] = 0;
    VectorAdd(pm->velocity, pm->basevelocity, pm->velocity);
    spd = Length(pm->velocity);
    if (spd < 1) {
	VectorCopy(vec3_origin, pm->velocity);
	return;
    }
    VectorMA(pm->origin, pm->frametime, pm->velocity, dest);
    dest[2] = pm->origin[2];
    tr = Trace(pm->origin, dest);
    if (tr.fraction == 1) {
	VectorCopy(tr.endpos, pm->origin);
	return;
    }
    if (ground == -1 && pm->waterlevel == 0)
	return;
    if (pm->waterjumptime)
	return;
    /* along the ground, and over a step: the one that comes further */
    VectorCopy(pm->origin, org);
    VectorCopy(pm->velocity, vel);
    Fly();
    VectorCopy(pm->origin, down);
    VectorCopy(pm->velocity, dest);
    VectorCopy(org, pm->origin);
    VectorCopy(vel, pm->velocity);
    VectorCopy(pm->origin, up);
    up[2] += hl_movevars.stepsize;
    tr = Trace(pm->origin, up);
    if (!tr.startsolid && !tr.allsolid)
	VectorCopy(tr.endpos, pm->origin);
    Fly();
    VectorCopy(pm->origin, up);
    up[2] -= hl_movevars.stepsize;
    tr = Trace(pm->origin, up);
    if (tr.plane_normal[2] >= 0.7f) {
	if (!tr.startsolid && !tr.allsolid)
	    VectorCopy(tr.endpos, pm->origin);
	VectorCopy(pm->origin, up);
	before = (down[0] - org[0]) * (down[0] - org[0]) + (down[1] - org[1]) * (down[1] - org[1]);
	after = (up[0] - org[0]) * (up[0] - org[0]) + (up[1] - org[1]) * (up[1] - org[1]);
	if (after >= before) {
	    pm->velocity[2] = dest[2];
	    return;
	}
    }
    VectorCopy(down, pm->origin);
    VectorCopy(dest, pm->velocity);
}

static void
Air(void)
{
    vec3_t dir;
    float speed;

    wish_forward[2] = wish_right[2] = 0;
    VectorNormalize(wish_forward);
    VectorNormalize(wish_right);
    speed = Wish(dir, true);
    Accelerate(dir, speed, hl_movevars.airaccelerate, 30);
    VectorAdd(pm->velocity, pm->basevelocity, pm->velocity);
    Fly();
}

static void
Swim(void)
{
    vec3_t dir, start, dest;
    hl_pmtrace_t tr;
    float speed, now, next, add;
    int i;

    for (i = 0; i < 3; i++)
	dir[i] = wish_forward[i] * pm->cmd.forwardmove + wish_right[i] * pm->cmd.sidemove;
    if (!pm->cmd.forwardmove && !pm->cmd.sidemove && !pm->cmd.upmove)
	dir[2] -= 60;		/* one sinks */
    else
	dir[2] += pm->cmd.upmove;
    speed = VectorNormalize(dir);
    if (speed > pm->maxspeed)
	speed = pm->maxspeed;
    speed *= 0.8f;
    VectorAdd(pm->velocity, pm->basevelocity, pm->velocity);
    now = Length(pm->velocity);
    next = 0;
    if (now > 0) {
	next = now - pm->frametime * now * hl_movevars.friction * pm->friction;
	if (next < 0)
	    next = 0;
	VectorScale(pm->velocity, next / now, pm->velocity);
    }
    add = speed - next;
    if (speed >= 0.1f && add > 0) {
	float by = hl_movevars.wateraccelerate * speed * pm->frametime * pm->friction;
	if (by > add)
	    by = add;
	VectorMA(pm->velocity, by, dir, pm->velocity);
    }
    /* straight there, out onto a step, or along what is in the way */
    VectorMA(pm->origin, pm->frametime, pm->velocity, dest);
    VectorCopy(dest, start);
    start[2] += hl_movevars.stepsize + 1;
    tr = Trace(start, dest);
    if (!tr.startsolid && !tr.allsolid) {
	VectorCopy(tr.endpos, pm->origin);
	return;
    }
    Fly();
}

/* Up out of the water, onto what is before one */
static void
CheckWaterJump(void)
{
    vec3_t start, end, flat;
    hl_pmtrace_t tr;
    const int hull = pm->usehull;

    if (pm->waterjumptime || pm->velocity[2] < -180)
	return;
    flat[0] = pm->velocity[0];
    flat[1] = pm->velocity[1];
    flat[2] = 0;
    if (VectorNormalize(flat) && DotProduct(flat, wish_forward) < 0)
	return;
    flat[0] = wish_forward[0];
    flat[1] = wish_forward[1];
    flat[2] = 0;
    VectorNormalize(flat);
    VectorCopy(pm->origin, start);
    start[2] += 8;
    VectorMA(start, 24, flat, end);
    pm->usehull = 2;
    tr = Trace(start, end);
    if (tr.fraction < 1 && fabsf(tr.plane_normal[2]) < 0.1f) {
	start[2] += pm->player_maxs[hull][2] - 8;
	VectorMA(start, 24, flat, end);
	VectorScale(tr.plane_normal, -50, pm->movedir);
	tr = Trace(start, end);
	if (tr.fraction == 1) {
	    pm->waterjumptime = 2000;
	    pm->velocity[2] = 225;
	    pm->oldbuttons |= HL_IN_JUMP;
	    pm->flags |= HL_FL_WATERJUMP;
	}
    }
    pm->usehull = hull;
}

/*
================
Steps
================
*/
static void
StepSound(int kind, float volume)
{
    static const char *const names[][4] = {
	{"player/pl_step1.wav", "player/pl_step2.wav", "player/pl_step3.wav", "player/pl_step4.wav"},
	{"player/pl_metal1.wav", "player/pl_metal2.wav", "player/pl_metal3.wav", "player/pl_metal4.wav"},
	{"player/pl_dirt1.wav", "player/pl_dirt2.wav", "player/pl_dirt3.wav", "player/pl_dirt4.wav"},
	{"player/pl_duct1.wav", "player/pl_duct2.wav", "player/pl_duct3.wav", "player/pl_duct4.wav"},
	{"player/pl_grate1.wav", "player/pl_grate2.wav", "player/pl_grate3.wav", "player/pl_grate4.wav"},
	{"player/pl_tile1.wav", "player/pl_tile2.wav", "player/pl_tile3.wav", "player/pl_tile4.wav"},
	{"player/pl_slosh1.wav", "player/pl_slosh2.wav", "player/pl_slosh3.wav", "player/pl_slosh4.wav"},
	{"player/pl_wade1.wav", "player/pl_wade2.wav", "player/pl_wade3.wav", "player/pl_wade4.wav"},
	{"player/pl_ladder1.wav", "player/pl_ladder2.wav", "player/pl_ladder3.wav", "player/pl_ladder4.wav"}
    };

    pm->step_left = !pm->step_left;
    pf->play_sound(4, names[kind][pf->random_long(0, 1) + (pm->step_left ? 2 : 0)],
		   volume, 0.8f, 0, 100);
}

/* What the ground is made of: a letter for each texture, as the game has
 * them in sound/materials.txt */
static int
GroundKind(void)
{
    vec3_t start, end;
    const char *name;
    char type;

    VectorCopy(pm->origin, start);
    VectorCopy(pm->origin, end);
    end[2] -= 64;
    name = pf->trace_texture(pm->onground, start, end);
    if (!name)
	return 0;
    if (*name == '-' || *name == '+')
	name += 2;
    if (*name == '{' || *name == '!' || *name == '~' || *name == ' ')
	name++;
    type = HL_TextureType(name);
    return type == 'M' ? 1 : type == 'D' ? 2 : type == 'V' ? 3 : type == 'G' ? 4
	: type == 'T' ? 5 : type == 'S' ? 6 : 0;
}

static void
Steps(void)
{
    const float speed = Length(pm->velocity);
    const qboolean slow = (pm->flags & HL_FL_DUCKING) != 0 || ladder;
    float volume;
    int kind;

    if (pm->step_time > 0 || (pm->flags & HL_FL_FROZEN))
	return;
    if (!(speed > (slow ? 60 : 120) && (ladder || pm->onground != -1)))
	return;
    if (ladder)
	kind = 8, volume = 0.35f, pm->step_time = 350;
    else if (pm->waterlevel >= 2)
	kind = 7, volume = 0.65f, pm->step_time = 600;
    else if (pm->waterlevel == 1)
	kind = 6, volume = speed < 220 ? 0.2f : 0.5f, pm->step_time = speed < 220 ? 400 : 300;
    else {
	kind = GroundKind();
	volume = speed < 220 ? 0.2f : 0.5f;
	pm->step_time = speed < 220 ? 400 : 300;
    }
    if (slow) {
	pm->step_time += 100;
	volume *= 0.35f;
    }
    StepSound(kind, volume);
}

/*
================
Jumping
================
*/
static void
Jump(void)
{
    if (pm->dead) {
	pm->oldbuttons |= HL_IN_JUMP;
	return;
    }
    if (pm->waterjumptime) {
	pm->waterjumptime -= pm->cmd.msec;
	if (pm->waterjumptime < 0)
	    pm->waterjumptime = 0;
	return;
    }
    if (pm->waterlevel >= 2) {
	pm->onground = -1;
	pm->velocity[2] = pm->watertype == CONTENTS_WATER ? 100
	    : pm->watertype == CONTENTS_SLIME ? 80 : 50;
	if (pm->swim_time <= 0) {
	    pm->swim_time = 1000;
	    StepSound(7, 1);
	}
	return;
    }
    if (pm->onground == -1 || (pm->oldbuttons & HL_IN_JUMP))
	return;
    pm->onground = -1;
    StepSound(GroundKind(), 1);
    pm->velocity[2] = 268.3281573f;	/* 45 units high */
    pm->velocity[2] -= Gravity() * pm->frametime * 0.5f;
    pm->oldbuttons |= HL_IN_JUMP;
}

/*
================
Ladders
================
*/
static hl_physent_t *
FindLadder(void)
{
    int i;

    for (i = 0; i < pm->nummoveent; i++) {
	hl_physent_t *pe = &pm->moveents[i];
	vec3_t offset, at;
	hull_t *hull;
	if (pe->skin != HL_CONTENTS_LADDER)
	    continue;
	hull = HL_HullOf(HL_Ref(pf->hull_for_bsp(pe, offset)));
	VectorSubtract(pm->origin, offset, at);
	if (pf->hull_point_contents(hull, hull->firstclipnode, at) != CONTENTS_EMPTY)
	    return pe;
    }
    return NULL;
}

static void
Climb(void)
{
    vec3_t middle, floor_at, forward, right, wish;
    hl_pmtrace_t tr;
    qboolean on_floor;
    float ahead = 0, aside = 0, speed = 200;
    int i;

    for (i = 0; i < 3; i++)
	middle[i] = (ladder->mins[i] + ladder->maxs[i]) * 0.5f + ladder->origin[i];
    pm->movetype = MOVETYPE_FLY;
    VectorCopy(pm->origin, floor_at);
    floor_at[2] += pm->player_mins[pm->usehull][2] - 1;
    on_floor = pf->point_contents(floor_at, NULL) == CONTENTS_SOLID;
    pm->gravity = 0;
    memset(&tr, 0, sizeof(tr));
    pf->trace_model(ladder, pm->origin, middle, (int *)(void *)&tr);
    if (tr.fraction == 1)
	return;
    VectorCopy(wish_forward, forward);
    VectorCopy(wish_right, right);
    if (speed > pm->maxspeed)
	speed = pm->maxspeed;
    if (pm->flags & HL_FL_DUCKING)
	speed *= 0.333f;
    if (pm->cmd.buttons & HL_IN_BACK) ahead -= speed;
    if (pm->cmd.buttons & HL_IN_FORWARD) ahead += speed;
    if (pm->cmd.buttons & HL_IN_MOVELEFT) aside -= speed;
    if (pm->cmd.buttons & HL_IN_MOVERIGHT) aside += speed;
    if (pm->cmd.buttons & HL_IN_JUMP) {
	pm->movetype = MOVETYPE_WALK;
	VectorScale(tr.plane_normal, 270, pm->velocity);
	return;
    }
    if (!ahead && !aside) {
	VectorCopy(vec3_origin, pm->velocity);
	return;
    }
    {
	/* what goes into the ladder goes up it, or down */
	vec3_t up = {0, 0, 1}, across, along, rest;
	float into;
	for (i = 0; i < 3; i++)
	    wish[i] = forward[i] * ahead + right[i] * aside;
	CrossProduct(up, tr.plane_normal, across);
	VectorNormalize(across);
	into = DotProduct(wish, tr.plane_normal);
	VectorScale(tr.plane_normal, into, rest);
	VectorSubtract(wish, rest, rest);
	CrossProduct(tr.plane_normal, across, along);
	VectorMA(rest, -into, along, pm->velocity);
	if (on_floor && into > 0)
	    VectorMA(pm->velocity, 200, tr.plane_normal, pm->velocity);
    }
}

/*
================
One command
================
*/
static void
DropPunch(void)
{
    float len = VectorNormalize(pm->punchangle);

    len -= (10 + len * 0.5f) * pm->frametime;
    if (len < 0)
	len = 0;
    VectorScale(pm->punchangle, len, pm->punchangle);
}

static float
Less(float v)
{
    v -= pm->cmd.msec;
    return v < 0 ? 0 : v;
}

void
HL_OwnMove(hl_playermove_t *move, const hl_pmfuncs_t *funcs)
{
    float speed, most;
    int i;

    pm = move;
    pf = funcs;
    ladder = NULL;
    pm->numtouch = 0;
    if (!pm->friction)
	pm->friction = 1;

    most = pm->clientmaxspeed > 0 && pm->clientmaxspeed < pm->maxspeed
	? pm->clientmaxspeed : pm->maxspeed;
    pm->maxspeed = most;
    speed = (float)sqrt(pm->cmd.forwardmove * pm->cmd.forwardmove
			+ pm->cmd.sidemove * pm->cmd.sidemove
			+ pm->cmd.upmove * pm->cmd.upmove);
    if (speed > most) {
	pm->cmd.forwardmove *= most / speed;
	pm->cmd.sidemove *= most / speed;
	pm->cmd.upmove *= most / speed;
    }
    if ((pm->flags & (HL_FL_FROZEN | HL_FL_ONTRAIN)) || pm->dead)
	pm->cmd.forwardmove = pm->cmd.sidemove = pm->cmd.upmove = 0;
    DropPunch();
    if (pm->dead)
	pm->view_ofs[2] = -8;
    else
	VectorAdd(pm->cmd.viewangles, pm->punchangle, pm->angles);

    pm->step_time = (int)Less((float)pm->step_time);
    pm->swim_time = Less(pm->swim_time);

    AngleVectors(pm->angles, wish_forward, wish_right, pm->up);
    VectorCopy(wish_forward, pm->forward);
    VectorCopy(wish_right, pm->right);
    if (pm->movetype == MOVETYPE_NOCLIP || pm->movetype == MOVETYPE_NONE) {
	if (pm->movetype == MOVETYPE_NOCLIP) {
	    for (i = 0; i < 3; i++)
		pm->velocity[i] = wish_forward[i] * pm->cmd.forwardmove
		    + wish_right[i] * pm->cmd.sidemove;
	    pm->velocity[2] += pm->cmd.upmove;
	    VectorMA(pm->origin, pm->frametime, pm->velocity, pm->origin);
	    VectorCopy(vec3_origin, pm->velocity);
	}
	return;
    }

    Categorize();
    pm->oldwaterlevel = pm->waterlevel;
    if (pm->onground == -1)
	pm->fall_velocity = -pm->velocity[2];
    if (!pm->dead && !(pm->flags & HL_FL_ONTRAIN))
	ladder = FindLadder();
    Steps();
    /* (ducking is the library's: he is slower for it) */
    if ((pm->flags & HL_FL_DUCKING) && !pm->dead) {
	pm->cmd.forwardmove *= 0.333f;
	pm->cmd.sidemove *= 0.333f;
	pm->cmd.upmove *= 0.333f;
    }
    if (!pm->dead && !(pm->flags & HL_FL_ONTRAIN)) {
	if (ladder)
	    Climb();
	else if (pm->movetype != MOVETYPE_WALK) {
	    pm->movetype = MOVETYPE_WALK;
	    if (!pm->gravity)
		pm->gravity = 1;
	}
    }

    if (pm->movetype == MOVETYPE_FLY) {
	InWater();
	if (pm->cmd.buttons & HL_IN_JUMP) {
	    if (!ladder)
		Jump();
	} else
	    pm->oldbuttons &= ~HL_IN_JUMP;
	VectorAdd(pm->velocity, pm->basevelocity, pm->velocity);
	Fly();
	VectorSubtract(pm->velocity, pm->basevelocity, pm->velocity);
	return;
    }
    if (pm->movetype == MOVETYPE_TOSS || pm->movetype == MOVETYPE_BOUNCE) {
	pm->velocity[2] -= Gravity() * pm->frametime;	/* (he is dead) */
	Fly();
	Categorize();
	if (pm->onground != -1)
	    Friction();
	return;
    }

    if (!InWater() && !pm->waterjumptime) {
	pm->velocity[2] -= Gravity() * pm->frametime * 0.5f;
	pm->velocity[2] += pm->basevelocity[2] * pm->frametime;
	pm->basevelocity[2] = 0;
    }
    if (pm->waterjumptime) {
	pm->waterjumptime = Less(pm->waterjumptime);
	if (!pm->waterjumptime || !pm->waterlevel) {
	    pm->waterjumptime = 0;
	    pm->flags &= ~HL_FL_WATERJUMP;
	}
	pm->velocity[0] = pm->movedir[0];
	pm->velocity[1] = pm->movedir[1];
	Fly();
	InWater();
	return;
    }
    if (pm->waterlevel >= 2) {
	if (pm->waterlevel == 2)
	    CheckWaterJump();
	if (pm->velocity[2] < 0 && pm->waterjumptime)
	    pm->waterjumptime = 0;
	if (pm->cmd.buttons & HL_IN_JUMP)
	    Jump();
	else
	    pm->oldbuttons &= ~HL_IN_JUMP;
	Swim();
	VectorSubtract(pm->velocity, pm->basevelocity, pm->velocity);
	Categorize();
    } else {
	if (pm->cmd.buttons & HL_IN_JUMP) {
	    if (!ladder)
		Jump();
	} else
	    pm->oldbuttons &= ~HL_IN_JUMP;
	if (pm->onground != -1) {
	    pm->velocity[2] = 0;
	    Friction();
	    Walk();
	} else
	    Air();
	Categorize();
	VectorSubtract(pm->velocity, pm->basevelocity, pm->velocity);
	if (!InWater())
	    pm->velocity[2] -= Gravity() * pm->frametime * 0.5f;
	if (pm->onground != -1) {
	    pm->velocity[2] = 0;
	    if (pm->fall_velocity >= 350 && !pm->dead && pm->waterlevel == 0) {
		/* he comes down hard: it is heard, and seen */
		if (pm->fall_velocity > 580)
		    pf->play_sound(0, "player/pl_fallpain3.wav", 1, 0.8f, 0, 100);
		else
		    StepSound(GroundKind(), 0.85f);
		pm->punchangle[2] = pm->fall_velocity * 0.013f;
		if (pm->punchangle[0] > 8)
		    pm->punchangle[0] = 8;
	    }
	    pm->fall_velocity = 0;
	}
    }
    if (!pm->oldwaterlevel != !pm->waterlevel)
	StepSound(7, 1);
    for (i = 0; i < 3; i++)
	pm->velocity[i] = qclamp(pm->velocity[i], -hl_movevars.maxvelocity,
				 hl_movevars.maxvelocity);
}
