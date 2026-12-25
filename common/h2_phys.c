/*
Copyright (C) 1996-1997  Id Software, Inc.
Copyright (C) 1997-1998  Raven Software Corp.
Copyright (C) 2005-2026  O.Sezer <sezero@users.sourceforge.net> and others
Copyright (C) 2026 The libretro team

This program is free software; you can redistribute it and/or
modify it under the terms of the GNU General Public License
as published by the Free Software Foundation; either version 2
of the License, or (at your option) any later version.

See the GNU General Public License for more details.
*/
/* h2_phys.c -- what moves in Hexen II, and the player
 *
 * Out of Hammer of Thyrion (uHexen2), for this core.
 */

#include "h2_local.h"

/*

pushmove objects do not obey gravity, and do not interact with
each other or trigger fields, but block normal movement and push
normal objects when they move.

onground is set for toss objects when they come to a complete rest.
it is set for steping or walking objects

doors, plats, etc are SOLID_BSP, and MOVETYPE_PUSH
bonus items are SOLID_TRIGGER touch, and MOVETYPE_TOSS
corpses are SOLID_NOT and MOVETYPE_TOSS
crates are SOLID_BBOX and MOVETYPE_TOSS
walking monsters are SOLID_SLIDEBOX and MOVETYPE_STEP
flying/floating monsters are SOLID_SLIDEBOX and MOVETYPE_FLY

solid_edge items only clip against bsp models.

*/

cvar_t	h2_sv_maxvelocity		= { "sv_maxvelocity", "2000" };
cvar_t	h2_sv_nostep		= { "sv_nostep", "0" };
cvar_t	h2_sv_stopspeed		= { "sv_stopspeed", "100" };
cvar_t	h2_sv_friction		= { "sv_friction", "4" };
cvar_t	h2_sv_flypitch		= { "sv_flypitch", "20" };
cvar_t	h2_sv_walkpitch		= { "sv_walkpitch", "0" };

#define	H2_MOVE_EPSILON	0.01

static void H2_SV_Physics_Toss (h2_edict_t *ent);

/*
================
SV_CheckAllEnts
================
*/

/*
================
SV_CheckVelocity
================
*/
static void H2_SV_CheckVelocity (h2_edict_t *ent)
{
	int		i;
	float		w;

/* bound velocity */

	for (i = 0; i < 3; i++)
	{
		if (IS_NAN(ent->v.velocity[i]))
		{
			Con_DPrintf ("Got a NaN velocity on %s\n", H2_PR_GetString(ent->v.classname));
			ent->v.velocity[i] = 0;
		}
		if (IS_NAN(ent->v.origin[i]))
		{
			Con_DPrintf ("Got a NaN origin on %s\n", H2_PR_GetString(ent->v.classname));
			ent->v.origin[i] = 0;
		}
	}

	w = H2_Length(ent->v.velocity);
	if (w > h2_sv_maxvelocity.value)
	{	/* sv_maxvelocity fix by Maddes */
		VectorScale (ent->v.velocity, h2_sv_maxvelocity.value/w, ent->v.velocity);
	}
}

/*
=============
SV_RunThink

Runs thinking code if time.  There is some play in the exact time the think
function will be called, because it is called before any movement is done
in a frame.  Not used for pushmove objects, because they must be exact.
Returns false if the entity removed itself.
=============
*/
static qboolean H2_SV_RunThink (h2_edict_t *ent)
{
	float	thinktime;

	thinktime = ent->v.nextthink;
	if (thinktime <= 0 || thinktime > h2_sv.time + host_frametime)
		return true;

	if (thinktime < h2_sv.time)
		thinktime = h2_sv.time;	/* don't let things stay in the past. */
					/* it is possible to start that way */
					/* by a trigger with a local time. */
	ent->v.nextthink = 0;
	*h2_sv_globals.time = thinktime;
	*h2_sv_globals.self = H2_EDICT_TO_PROG(ent);
	*h2_sv_globals.other = H2_EDICT_TO_PROG(h2_sv.edicts);
	H2_PR_ExecuteProgram (ent->v.think);

	return !ent->free;
}

/*
==================
SV_Impact

Two entities have touched, so run their touch functions
==================
*/
static void H2_SV_Impact (h2_edict_t *e1, h2_edict_t *e2)
{
	int		old_self, old_other;

	old_self = *h2_sv_globals.self;
	old_other = *h2_sv_globals.other;

	*h2_sv_globals.time = h2_sv.time;
	if (e1->v.touch && e1->v.solid != H2_SOLID_NOT)
	{
		*h2_sv_globals.self = H2_EDICT_TO_PROG(e1);
		*h2_sv_globals.other = H2_EDICT_TO_PROG(e2);
		H2_PR_ExecuteProgram (e1->v.touch);
	}

	if (e2->v.touch && e2->v.solid != H2_SOLID_NOT)
	{
		*h2_sv_globals.self = H2_EDICT_TO_PROG(e2);
		*h2_sv_globals.other = H2_EDICT_TO_PROG(e1);
		H2_PR_ExecuteProgram (e2->v.touch);
	}

	*h2_sv_globals.self = old_self;
	*h2_sv_globals.other = old_other;
}

/*
==================
ClipVelocity

Slide off of the impacting object
returns the blocked flags (1 = floor, 2 = step / wall)
==================
*/
#define	H2_STOP_EPSILON	0.1

static int H2_ClipVelocity (vec3_t in, vec3_t normal, vec3_t out, float overbounce)
{
	float	backoff;
	float	change;
	int		i, blocked;

	blocked = 0;
	if (normal[2] > 0)
		blocked |= 1;	/* floor */
	if (!normal[2])
		blocked |= 2;	/* step */

	backoff = DotProduct (in, normal) * overbounce;

	for (i = 0; i < 3; i++)
	{
		change = normal[i]*backoff;
		out[i] = in[i] - change;
		if (out[i] > -H2_STOP_EPSILON && out[i] < H2_STOP_EPSILON)
			out[i] = 0;
	}

	return blocked;
}

/*
============
SV_FlyMove

The basic solid body movement clip that slides along multiple planes
Returns the clipflags if the velocity was modified (hit something solid)
1 = floor
2 = wall / step
4 = dead stop
If steptrace is not NULL, the trace of any vertical wall hit will be stored
============
*/
#define	H2_MAX_CLIP_PLANES	5
static int H2_SV_FlyMove (h2_edict_t *ent, float time, h2_trace_t *steptrace)
{
	int			bumpcount, numbumps;
	vec3_t		dir;
	float		d;
	int			numplanes;
	vec3_t		planes[H2_MAX_CLIP_PLANES];
	vec3_t		primal_velocity, original_velocity, new_velocity;
/* rjr	vec3_t		before_velocity; */
	int			i, j;
	h2_trace_t		trace;
	vec3_t		end;
	float		time_left;
	int			blocked;

	numbumps = 4;

	blocked = 0;
	VectorCopy (ent->v.velocity, original_velocity);
	VectorCopy (ent->v.velocity, primal_velocity);
	numplanes = 0;

	time_left = time;

	for (bumpcount = 0; bumpcount < numbumps; bumpcount++)
	{
		if (!ent->v.velocity[0] && !ent->v.velocity[1] && !ent->v.velocity[2])
			break;

		for (i = 0; i < 3; i++)
			end[i] = ent->v.origin[i] + time_left * ent->v.velocity[i];

		trace = H2_SV_Move (ent->v.origin, ent->v.mins, ent->v.maxs, end, false, ent);

		if (trace.allsolid)
		{	/* entity is trapped in another solid */
			VectorClear (ent->v.velocity);
			return 3;
		}

		if (trace.fraction > 0)
		{	/* actually covered some distance */
			VectorCopy (trace.endpos, ent->v.origin);
			VectorCopy (ent->v.velocity, original_velocity);
			numplanes = 0;
		}

		if (trace.fraction == 1)
			break;		/* moved the entire distance */

		if (!trace.ent)
			Host_Error ("%s: !trace.ent", __func__);

		if (trace.plane.normal[2] > 0.7)
		{
			blocked |= 1;		/* floor */
			if (trace.ent->v.solid == H2_SOLID_BSP)
			{
				ent->v.flags =	(int)ent->v.flags | H2_FL_ONGROUND;
				ent->v.groundentity = H2_EDICT_TO_PROG(trace.ent);
			}
		}
		if (!trace.plane.normal[2])
		{
			blocked |= 2;		/* step */
			if (steptrace)
				*steptrace = trace;	/* save for player extrafriction */
		}

/* rjr		VectorCopy (ent->v.velocity, before_velocity); */

/* run the impact function */

		H2_SV_Impact (ent, trace.ent);
		if (ent->free)
			break;		/* removed by the impact function */

/*rjr		if (!VectorCompare(ent->v.velocity, before_velocity))
		{
			break;
		}
*/

		time_left -= time_left * trace.fraction;

	/* cliped to another plane */
		if (numplanes >= H2_MAX_CLIP_PLANES)
		{	/* this shouldn't really happen */
			VectorClear (ent->v.velocity);
			return 3;
		}

		VectorCopy (trace.plane.normal, planes[numplanes]);
		numplanes++;

/* modify original_velocity so it parallels all of the clip planes */

		for (i = 0; i < numplanes; i++)
		{
			H2_ClipVelocity (original_velocity, planes[i], new_velocity, 1);
			for (j = 0; j < numplanes; j++)
			{
				if (j != i)
				{
					if (DotProduct (new_velocity, planes[j]) < 0)
						break;	/* not ok */
				}
			}

			if (j == numplanes)
				break;
		}

		if (i != numplanes)
		{	/* go along this plane */
			VectorCopy (new_velocity, ent->v.velocity);
		}
		else
		{	/* go along the crease */
			if (numplanes != 2)
			{
			/* Con_Printf ("clip velocity, numplanes == %i\n",numplanes); */
				VectorClear (ent->v.velocity);
				return 7;
			}
			CrossProduct (planes[0], planes[1], dir);
			d = DotProduct (dir, ent->v.velocity);
			VectorScale (dir, d, ent->v.velocity);
		}

/* if original velocity is against the original velocity, stop dead */
/* to avoid tiny occilations in sloping corners */

		if (DotProduct (ent->v.velocity, primal_velocity) <= 0)
		{
			VectorClear (ent->v.velocity);
			return blocked;
		}
	}

	return blocked;
}

/*
============
SV_FlyExtras

============
*/
static const float hoverinc = 0.4;
static void SV_FlyExtras (h2_edict_t *ent, float time, h2_trace_t *steptrace)
{
	/* Jumping makes you loose this flag so reset it */
	ent->v.flags = (int) ent->v.flags | H2_FL_ONGROUND;

	if ((ent->v.velocity[2] <= 6) && (ent->v.velocity[2] >= -6))
	{
		ent->v.velocity[2] += ent->v.hoverz;

		if (ent->v.velocity[2] >= 6)
		{
			ent->v.hoverz = -hoverinc;
			ent->v.velocity[2] += ent->v.hoverz;
		}
		else if (ent->v.velocity[2] <= -6)
		{
			ent->v.hoverz = hoverinc;
			ent->v.velocity[2] += ent->v.hoverz;
		}
	}
	else	/* friction for upward or downward progress once key is released */
	{
		ent->v.velocity[2] -= h2_sv_player->v.velocity[2] * .1;
	}
}

/*
============
SV_AddGravity

============
*/
static void H2_SV_AddGravity (h2_edict_t *ent)
{
	float	ent_gravity;

	h2_eval_t	*val;

	val = H2_GetEdictFieldValue(ent, "gravity");
	if (val && val->_float)
		ent_gravity = val->_float;
	else
		ent_gravity = 1.0;

	ent->v.velocity[2] -= ent_gravity * sv_gravity.value * host_frametime;
}

/*
===============================================================================

PUSHMOVE

===============================================================================
*/

/*
============
SV_PushEntity

Does not change the entities velocity at all
============
*/
static h2_trace_t H2_SV_PushEntity (h2_edict_t *ent, vec3_t push)
{
	h2_trace_t	trace;
	vec3_t	start, end, impact;
	h2_edict_t *impact_e;

	VectorCopy (ent->v.origin, start);
	(void) start; /* variable set but not used */
	VectorAdd (ent->v.origin, push, end);

	if (ent->v.movetype == H2_MOVETYPE_FLYMISSILE  || ent->v.movetype == MOVETYPE_BOUNCEMISSILE)
		trace = H2_SV_Move (ent->v.origin, ent->v.mins, ent->v.maxs, end, H2_MOVE_MISSILE, ent);
	else if (ent->v.solid == H2_SOLID_TRIGGER || ent->v.solid == H2_SOLID_NOT)
/* only clip against bmodels */
		trace = H2_SV_Move (ent->v.origin, ent->v.mins, ent->v.maxs, end, H2_MOVE_NOMONSTERS, ent);
	else if (ent->v.movetype == MOVETYPE_SWIM)
		trace = H2_SV_Move (ent->v.origin, ent->v.mins, ent->v.maxs, end, H2_MOVE_WATER, ent);
	else
		trace = H2_SV_Move (ent->v.origin, ent->v.mins, ent->v.maxs, end, H2_MOVE_NORMAL, ent);

	if (ent->v.solid != SOLID_PHASE)
	{
		if (ent->v.movetype != H2_MOVETYPE_BOUNCE || (trace.allsolid == 0 && trace.startsolid == 0))
		{
			VectorCopy (trace.endpos, ent->v.origin);   /* Macro - watchout */
		}
		else
		{
			trace.fraction = 0;

			return trace;
		}
	}
	else	/* Entity is PHASED so bounce off walls and other entities, go through monsters and players */
	{
		if (trace.ent)
		{	/* Go through MONSTERS and PLAYERS, can't use FL_CLIENT cause rotating brushes do */
			if (((int) trace.ent->v.flags & H2_FL_MONSTER) || (trace.ent->v.movetype == H2_MOVETYPE_WALK))
			{
				VectorCopy (trace.endpos, impact);
				impact_e = trace.ent;

				trace = H2_SV_Move (ent->v.origin, ent->v.mins, ent->v.maxs, end, H2_MOVE_PHASE, ent);

				VectorCopy (impact, ent->v.origin);
				H2_SV_Impact (ent, impact_e);

				VectorCopy (trace.endpos, ent->v.origin);
			}
			else
			{
				VectorCopy (trace.endpos, ent->v.origin);
			}
		}
		else
		{
			VectorCopy (trace.endpos, ent->v.origin);
		}
	}

	H2_SV_LinkEdict (ent, true);

	if (trace.ent)
		H2_SV_Impact (ent, trace.ent);

	return trace;
}

/*
============
SV_PushMove

============
*/
static void H2_SV_PushMove (h2_edict_t *pusher, float movetime, qboolean update_time)
{
	int			i, e;
	h2_edict_t		*check, *block;
	vec3_t		mins, maxs, move;
	vec3_t		entorig, pushorig;
	int			num_moved;
	static h2_edict_t	*moved_edict[H2_MAX_EDICTS];
	static vec3_t		moved_from[H2_MAX_EDICTS];

	if (!pusher->v.velocity[0] && !pusher->v.velocity[1] && !pusher->v.velocity[2])
	{
		if (update_time)
			pusher->v.ltime += movetime;
		return;
	}

	for (i = 0; i < 3; i++)
	{
		move[i] = pusher->v.velocity[i] * movetime;
		mins[i] = pusher->v.absmin[i] + move[i];
		maxs[i] = pusher->v.absmax[i] + move[i];
	}

	VectorCopy (pusher->v.origin, pushorig);

	/* move the pusher to it's final position */
	VectorAdd (pusher->v.origin, move, pusher->v.origin);
	if (update_time)
		pusher->v.ltime += movetime;
	H2_SV_LinkEdict (pusher, false);

	/* see if any solid entities are inside the final position */
	num_moved = 0;
	check = H2_NEXT_EDICT(h2_sv.edicts);
	for (e = 1; e < h2_sv.num_edicts; e++, check = H2_NEXT_EDICT(check))
	{
		if (check->free)
			continue;
		if (check->v.movetype == H2_MOVETYPE_PUSH
				|| check->v.movetype == H2_MOVETYPE_NONE
				|| check->v.movetype == H2_MOVETYPE_NOCLIP)
			continue;

	/* if the entity is standing on the pusher, it will definately be moved */
		if ( ! ( ((int)check->v.flags & H2_FL_ONGROUND)
			&& H2_PROG_TO_EDICT(check->v.groundentity) == pusher) )
		{
			if ( check->v.absmin[0] >= maxs[0]
					|| check->v.absmin[1] >= maxs[1]
					|| check->v.absmin[2] >= maxs[2]
					|| check->v.absmax[0] <= mins[0]
					|| check->v.absmax[1] <= mins[1]
					|| check->v.absmax[2] <= mins[2] )
				continue;

		/* see if the ent's bbox is inside the pusher's final position */
			if (!H2_SV_TestEntityPosition (check))
				continue;
		}

		/* remove the onground flag for non-players */
		if (check->v.movetype != H2_MOVETYPE_WALK)
			check->v.flags = (int)check->v.flags & ~H2_FL_ONGROUND;

		VectorCopy (check->v.origin, entorig);
		VectorCopy (check->v.origin, moved_from[num_moved]);
		moved_edict[num_moved] = check;
		num_moved++;

		/* try moving the contacted entity */
		pusher->v.solid = H2_SOLID_NOT;
		H2_SV_PushEntity (check, move);
		pusher->v.solid = H2_SOLID_BSP;

		/* if it is still inside the pusher, block */
		block = H2_SV_TestEntityPosition (check);
		if (block)
		{	/* fail the move */
			if (check->v.mins[0] == check->v.maxs[0])
				continue;
			if (check->v.solid == H2_SOLID_NOT || check->v.solid == H2_SOLID_TRIGGER)
			{	/* corpse */
				check->v.mins[0] = check->v.mins[1] = 0;
				VectorCopy (check->v.mins, check->v.maxs);
				continue;
			}

			VectorCopy (entorig, check->v.origin);
			H2_SV_LinkEdict (check, true);

			VectorCopy (pushorig, pusher->v.origin);
			H2_SV_LinkEdict (pusher, false);
			if (update_time)
				pusher->v.ltime -= movetime;

			/* if the pusher has a "blocked" function, call it */
			/* otherwise, just stay in place until the obstacle is gone */
			if (pusher->v.blocked)
			{
				*h2_sv_globals.self = H2_EDICT_TO_PROG(pusher);
				*h2_sv_globals.other = H2_EDICT_TO_PROG(check);
				H2_PR_ExecuteProgram (pusher->v.blocked);
			}

			/* move back any entities we already moved */
			for (i = 0; i < num_moved; i++)
			{
				VectorCopy (moved_from[i], moved_edict[i]->v.origin);
				H2_SV_LinkEdict (moved_edict[i], false);
			}
			return;
		}
	}
}

/*
============
SV_PushRotate
Pre-Mission Pack fix
============
*/

/*
============
SV_PushRotate
NEW
============
*/
static void SV_PushRotate (h2_edict_t *pusher, float movetime)
{
	int			i, e, t;
	h2_edict_t		*check, *block;
	vec3_t		move, a, amove, mins, maxs, move2, move3, testmove;
/* vec3_t		amove_norm; */
	vec3_t		entorig, pushorig, pushorigangles;
	int			num_moved;
	static h2_edict_t	*moved_edict[H2_MAX_EDICTS];
	static vec3_t		moved_from[H2_MAX_EDICTS];
	vec3_t		org, org2, check_center;
	vec3_t		forward, right, up;
	h2_edict_t		*ground;
/* edict_t		*master; */
	h2_edict_t		*slave;
	int			slaves_moved;
	qboolean	moveit;
/* float		turn_away, amove_mag; */

	for (i = 0; i < 3; i++)
	{
		amove[i] = pusher->v.avelocity[i] * movetime;
		move[i] = pusher->v.velocity[i] * movetime;
		mins[i] = pusher->v.absmin[i] + move[i];
		maxs[i] = pusher->v.absmax[i] + move[i];
	}

	H2_Negate (amove, a);
	AngleVectors (a, forward, right, up);

	VectorCopy (pusher->v.origin, pushorig);
	VectorCopy (pusher->v.angles, pushorigangles);

	/* move the pusher to it's final position */
	VectorAdd (pusher->v.origin, move, pusher->v.origin);
	VectorAdd (pusher->v.angles, amove, pusher->v.angles);

	pusher->v.ltime += movetime;
	H2_SV_LinkEdict (pusher, false);

	slaves_moved = 0;
/*	master = pusher;
	while (master->v.aiment)
	{
		slave = PROG_TO_EDICT(master->v.aiment);

	//	Con_DPrintf("%f %f %f   slave entity %i\n", slave->v.angles[0], slave->v.angles[1], slave->v.angles[2], NUM_FOR_EDICT(slave));

		slaves_moved++;
		VectorCopy (slave->v.angles, moved_from[H2_MAX_EDICTS - slaves_moved]);
		moved_edict[H2_MAX_EDICTS - slaves_moved] = slave;

		if (slave->v.movedir[PITCH])
			slave->v.angles[PITCH] = master->v.angles[PITCH];
		else
			slave->v.angles[PITCH] += slave->v.avelocity[PITCH] * movetime;

		if (slave->v.movedir[YAW])
			slave->v.angles[YAW] = master->v.angles[YAW];
		else
			slave->v.angles[YAW] += slave->v.avelocity[YAW] * movetime;

		if (slave->v.movedir[ROLL])
			slave->v.angles[ROLL] = master->v.angles[ROLL];
		else
			slave->v.angles[ROLL] += slave->v.avelocity[ROLL] * movetime;

		slave->v.ltime = master->v.ltime;
		SV_LinkEdict (slave, false);

		master = slave;
	}
*/

	/* see if any solid entities are inside the final position */
	num_moved = 0;
	check = H2_NEXT_EDICT(h2_sv.edicts);
	VectorClear(testmove);	/* avoid compiler warning:  testmove is */
				/* initialized with case 0 in the switch */
	for (e = 1; e < h2_sv.num_edicts; e++, check = H2_NEXT_EDICT(check))
	{
		if (check->free)
			continue;
		if (check->v.movetype == H2_MOVETYPE_PUSH
				|| check->v.movetype == H2_MOVETYPE_NONE
				|| check->v.movetype == MOVETYPE_FOLLOW
				|| check->v.movetype == H2_MOVETYPE_NOCLIP)
			continue;

		/* if the entity is standing on the pusher, it will definitely be moved */
		moveit = false;
		ground = H2_PROG_TO_EDICT(check->v.groundentity);
		if ((int)check->v.flags & H2_FL_ONGROUND)
		{
			if (ground == pusher)
			{
				moveit = true;
			}
			else
			{
				for (i = 0; i < slaves_moved; i++)
				{
					if (ground == moved_edict[H2_MAX_EDICTS - i - 1])
					{
						moveit = true;
						break;
					}
				}
			}
		}

		if (!moveit)
		{
			if ( check->v.absmin[0] >= maxs[0]
				|| check->v.absmin[1] >= maxs[1]
				|| check->v.absmin[2] >= maxs[2]
				|| check->v.absmax[0] <= mins[0]
				|| check->v.absmax[1] <= mins[1]
				|| check->v.absmax[2] <= mins[2] )
			{
				for (i = 0; i < slaves_moved; i++)
				{
					slave = moved_edict[H2_MAX_EDICTS - i - 1];
					if ( check->v.absmin[0] >= slave->v.absmax[0]
							|| check->v.absmin[1] >= slave->v.absmax[1]
							|| check->v.absmin[2] >= slave->v.absmax[2]
							|| check->v.absmax[0] <= slave->v.absmin[0]
							|| check->v.absmax[1] <= slave->v.absmin[1]
							|| check->v.absmax[2] <= slave->v.absmin[2] )
						continue;
				}
				if (i == slaves_moved)
					continue;
			}

		/* see if the ent's bbox is inside the pusher's final position */
			if (!H2_SV_TestEntityPosition (check))
				continue;
		}

		/* remove the onground flag for non-players */
		if (check->v.movetype != H2_MOVETYPE_WALK)
			check->v.flags = (int)check->v.flags & ~H2_FL_ONGROUND;

		VectorCopy (check->v.origin, entorig);
		VectorCopy (check->v.origin, moved_from[num_moved]);
		moved_edict[num_moved] = check;
		num_moved++;

		/* put check in first move spot */
		VectorAdd (check->v.origin, move, check->v.origin);
		/* Use center of model, like in QUAKE!!!! */
		/* Our origins are on the bottom!!! */
		for (i = 0; i < 3; i++)
			check_center[i] = (check->v.absmin[i] + check->v.absmax[i]) / 2;
		/* calculate destination position */
		VectorSubtract (check_center, pusher->v.origin, org);
		/* put check back */
		VectorSubtract (check->v.origin, move, check->v.origin);
		org2[0] = DotProduct (org, forward);
		org2[1] = -DotProduct (org, right);
		org2[2] = DotProduct (org, up);
		VectorSubtract (org2, org, move2);

	/* Con_DPrintf("%f %f %f (move2)\n", move2[0], move2[1], move2[2]); */

	/* VectorAdd (check->v.origin, move2, check->v.origin); */

		/* Add all moves together */
		VectorAdd(move,move2,move3);

		/* Find the angle of rotation as compared to vector from pusher */
		/* origin to check center */
	/* turn_away = DotProduct(org,a); */

		/* try moving the contacted entity */
		for (t = 0; t < 13; t++)
		{
			switch (t)
			{
			case 0:
			/* try x, y and z */
				VectorCopy(move3,testmove);
				break;
			case 1:
			/* Try xy only */
				VectorSubtract(check->v.origin,testmove,check->v.origin);
				testmove[0] = move3[0];
				testmove[1] = move3[1];
				testmove[2] = 0;
				break;
			case 2:
			/* Try z only */
				VectorSubtract(check->v.origin,testmove,check->v.origin);
				testmove[0] = 0;
				testmove[1] = 0;
				testmove[2] = move3[2];
				break;
			case 3:
			/* Try none */
				VectorSubtract(check->v.origin,testmove,check->v.origin);
				testmove[0] = 0;
				testmove[1] = 0;
				testmove[2] = 0;
				break;
			case 4:
			/* Try xy in opposite dir */
				testmove[0] = move3[0] * -1;
				testmove[1] = move3[1] * -1;
				testmove[2] = move3[2];
				break;
			case 5:
			/* Try z in opposite dir */
				VectorSubtract(check->v.origin,testmove,check->v.origin);
				testmove[0] = move3[0];
				testmove[1] = move3[1];
				testmove[2] = move3[2] * -1;
				break;
			case 6:
			/* Try xyz in opposite dir */
				VectorSubtract(check->v.origin,testmove,check->v.origin);
				testmove[0] = move3[0] * -1;
				testmove[1] = move3[1] * -1;
				testmove[2] = move3[2] * -1;
				break;
			case 7:
			/* Try move3 times 2 */
				VectorSubtract(check->v.origin,testmove,check->v.origin);
				VectorScale(move3,2,testmove);
				break;
			case 8:
			/* Try normalized org */
				VectorSubtract(check->v.origin,testmove,check->v.origin);

			/* VectorCopy(amove,amove_norm); */
			/* amove_mag = VectorNormalize(amove_norm); */
			/* //VectorNormalize(org); */
			/* VectorScale(org,amove_mag,org); */

			/* VectorNormalize(org); */
				VectorScale(org,movetime,org);/* movetime*20? */
				VectorCopy(org,testmove);
				break;
			case 9:
			/* Try normalized org z * 3 only */
				VectorSubtract(check->v.origin,testmove,check->v.origin);
				testmove[0] = 0;
				testmove[1] = 0;
				testmove[2] = org[2] * 3;/* was: +org[2]*(fabs(org[1])+fabs(org[2])); */
				break;
			case 10:
			/* Try normalized org xy * 2 only */
				VectorSubtract(check->v.origin,testmove,check->v.origin);
				testmove[0] = org[0] * 2;/* was: +org[0]*fabs(org[2]); */
				testmove[1] = org[1] * 2;/* was: +org[1]*fabs(org[2]); */
				testmove[2] = 0;
				break;
			case 11:
			/* Try xy in opposite org dir */
				VectorSubtract(check->v.origin,testmove,check->v.origin);
				testmove[0] = org[0] * -2;
				testmove[1] = org[1] * -2;
				testmove[2] = org[2];
				break;
			case 12:
			/* Try z in opposite dir */
				VectorSubtract(check->v.origin,testmove,check->v.origin);
				testmove[0] = org[0];
				testmove[1] = org[1];
				testmove[2] = org[2] * -3;
				break;
			}

			if (t != 3)
			{
			/* THIS IS VERY BAD BAD HACK... */
				pusher->v.solid = H2_SOLID_NOT;
				H2_SV_PushEntity (check, move3);
			/* @@TODO: do we ever want to do anybody's angles?  maybe just yaw??? */
			/* if (!((int)check->v.flags & (FL_CLIENT | FL_MONSTER))) */
			/* VectorAdd (check->v.angles, amove, check->v.angles); */
				check->v.angles[YAW] += amove[YAW];
				pusher->v.solid = H2_SOLID_BSP;
			}
			/* if it is still inside the pusher, block */
			block = H2_SV_TestEntityPosition (check);
			if (!block)
				break;
		}

	/* Con_DPrintf("t: %i\n",t); */

	/* if (turn_away > 0) */
	/* { */
			if (block)
			{	/* fail the move */
			/* Con_DPrintf("Check blocked\n"); */
				if (check->v.mins[0] == check->v.maxs[0])
					continue;
				if (check->v.solid == H2_SOLID_NOT || check->v.solid == H2_SOLID_TRIGGER)
				{	/* corpse */
					check->v.mins[0] = check->v.mins[1] = 0;
					VectorCopy (check->v.mins, check->v.maxs);
					continue;
				}

				VectorCopy (entorig, check->v.origin);
				H2_SV_LinkEdict (check, true);

				VectorCopy (pushorig, pusher->v.origin);
				VectorCopy (pushorigangles, pusher->v.angles);
				H2_SV_LinkEdict (pusher, false);
				pusher->v.ltime -= movetime;

				for (i = 0; i < slaves_moved; i++)
				{
					slave = moved_edict[H2_MAX_EDICTS - i - 1];
					VectorCopy (moved_from[H2_MAX_EDICTS - i - 1], slave->v.angles);
					H2_SV_LinkEdict (slave, false);
					slave->v.ltime -= movetime;
				}

				/* if the pusher has a "blocked" function, call it */
				/* otherwise, just stay in place until the obstacle is gone */
				if (pusher->v.blocked)
				{
					*h2_sv_globals.self = H2_EDICT_TO_PROG(pusher);
					*h2_sv_globals.other = H2_EDICT_TO_PROG(check);
					H2_PR_ExecuteProgram (pusher->v.blocked);
				}

				/* move back any entities we already moved */
				for (i = 0; i < num_moved; i++)
				{
					VectorCopy (moved_from[i], moved_edict[i]->v.origin);
				/* @@TODO:: see above */
				/* if (!((int)moved_edict[i]->v.flags & (FL_CLIENT | FL_MONSTER))) */
				/* VectorSubtract (moved_edict[i]->v.angles, amove, moved_edict[i]->v.angles); */
					moved_edict[i]->v.angles[YAW] -= amove[YAW];

					H2_SV_LinkEdict (moved_edict[i], false);
				}
				return;
			}
	/* } */
	/* else if (block)	// undo last move */
	/* VectorCopy (entorig, check->v.origin); */
	}

}

/*
================
SV_Physics_Pusher

================
*/
static void H2_SV_Physics_Pusher (h2_edict_t *ent)
{
	float	thinktime;
	float	oldltime;
	float	movetime;

	oldltime = ent->v.ltime;

	thinktime = ent->v.nextthink;
	if (thinktime < ent->v.ltime + host_frametime)
	{
		movetime = thinktime - ent->v.ltime;
		if (movetime < 0)
			movetime = 0;
	}
	else
		movetime = host_frametime;

	if (movetime)
	{
		if (ent->v.avelocity[0] || ent->v.avelocity[1] || ent->v.avelocity[2])
		{
			/* SV_PushMove (ent, movetime, false); */
			SV_PushRotate (ent, movetime);
		}
		else
			H2_SV_PushMove (ent, movetime, true);	/* advances ent->v.ltime if not blocked */
	}

	if (thinktime > oldltime && thinktime <= ent->v.ltime)
	{
		ent->v.nextthink = 0;
		*h2_sv_globals.time = h2_sv.time;
		*h2_sv_globals.self = H2_EDICT_TO_PROG(ent);
		*h2_sv_globals.other = H2_EDICT_TO_PROG(h2_sv.edicts);
		H2_PR_ExecuteProgram (ent->v.think);
		if (ent->free)
			return;
	}
}

/*
===============================================================================

CLIENT MOVEMENT

===============================================================================
*/

/*
=============
SV_CheckStuck

This is a big hack to try and fix the rare case of getting stuck in the world
clipping hull.
=============
*/
static void H2_SV_CheckStuck (h2_edict_t *ent)
{
	int		i, j;
	int		z;
	vec3_t	org;

	if (!H2_SV_TestEntityPosition(ent))
	{
		VectorCopy (ent->v.origin, ent->v.oldorigin);
		return;
	}

	VectorCopy (ent->v.origin, org);
	VectorCopy (ent->v.oldorigin, ent->v.origin);
	if (!H2_SV_TestEntityPosition(ent))
	{
		Con_DPrintf ("moved back Unstuck.\n");
		H2_SV_LinkEdict (ent, true);
		return;
	}

	for (z = 0; z < 18; z++)
	{
		for (i = -1; i <= 1; i++)
		{
			for (j = -1; j <= 1; j++)
			{
				ent->v.origin[0] = org[0] + i;
				ent->v.origin[1] = org[1] + j;
				ent->v.origin[2] = org[2] + z;
				if (!H2_SV_TestEntityPosition(ent))
				{
					Con_DPrintf ("scooted Unstuck.\n");
					H2_SV_LinkEdict (ent, true);
					return;
				}
			}
		}
	}

	VectorCopy (org, ent->v.origin);
	if (ent->v.oldorigin!=ent->v.origin)
		Con_DPrintf ("player is stuck.\n");
}

/*
=============
SV_CheckWater
=============
*/
static qboolean H2_SV_CheckWater (h2_edict_t *ent)
{
	vec3_t	point;
	int		cont;

	point[0] = ent->v.origin[0];
	point[1] = ent->v.origin[1];
	point[2] = ent->v.origin[2] + ent->v.mins[2] + 1;

	ent->v.waterlevel = 0;
	ent->v.watertype = CONTENTS_EMPTY;
	cont = H2_SV_PointContents (point);
	if (cont <= CONTENTS_WATER)
	{
		ent->v.watertype = cont;
		ent->v.waterlevel = 1;
		point[2] = ent->v.origin[2] + (ent->v.mins[2] + ent->v.maxs[2])*0.5;
		cont = H2_SV_PointContents (point);
		if (cont <= CONTENTS_WATER)
		{
			ent->v.waterlevel = 2;
			point[2] = ent->v.origin[2] + ent->v.view_ofs[2];
			cont = H2_SV_PointContents (point);
			if (cont <= CONTENTS_WATER)
				ent->v.waterlevel = 3;
		}
	}

	return ent->v.waterlevel > 1;
}

/*
============
SV_WallFriction

============
*/
static void H2_SV_WallFriction (h2_edict_t *ent, h2_trace_t *trace)
{
	vec3_t		forward, right, up;
	float		d, i;
	vec3_t		into, side;

	AngleVectors (ent->v.v_angle, forward, right, up);
	d = DotProduct (trace->plane.normal, forward);

	d += 0.5;
	if (d >= 0)
		return;

/* cut the tangential velocity */
	i = DotProduct (trace->plane.normal, ent->v.velocity);
	VectorScale (trace->plane.normal, i, into);
	VectorSubtract (ent->v.velocity, into, side);

	ent->v.velocity[0] = side[0] * (1 + d);
	ent->v.velocity[1] = side[1] * (1 + d);
}

/*
=====================
SV_TryUnstick

Player has come to a dead stop, possibly due to the problem with limited
float precision at some angle joins in the BSP hull.

Try fixing by pushing one pixel in each direction.

This is a hack, but in the interest of good gameplay...
======================
*/
static int H2_SV_TryUnstick (h2_edict_t *ent, vec3_t oldvel)
{
	int		i;
	vec3_t	oldorg;
	vec3_t	dir;
	int		clip;
	h2_trace_t	steptrace;

	VectorCopy (ent->v.origin, oldorg);
	VectorClear (dir);

	for (i = 0; i < 8; i++)
	{
	/* try pushing a little in an axial direction */
		switch (i)
		{
		case 0:
			dir[0] = 2;
			dir[1] = 0;
			break;
		case 1:
			dir[0] = 0;
			dir[1] = 2;
			break;
		case 2:
			dir[0] = -2;
			dir[1] = 0;
			break;
		case 3:
			dir[0] = 0;
			dir[1] = -2;
			break;
		case 4:
			dir[0] = 2;
			dir[1] = 2;
			break;
		case 5:
			dir[0] = -2;
			dir[1] = 2;
			break;
		case 6:
			dir[0] = 2;
			dir[1] = -2;
			break;
		case 7:
			dir[0] = -2;
			dir[1] = -2;
			break;
		}

		H2_SV_PushEntity (ent, dir);

	/* retry the original move */
		ent->v.velocity[0] = oldvel[0];
		ent->v. velocity[1] = oldvel[1];
		ent->v. velocity[2] = 0;
		clip = H2_SV_FlyMove (ent, 0.1, &steptrace);

		if ( fabs(oldorg[1] - ent->v.origin[1]) > 4
			|| fabs(oldorg[0] - ent->v.origin[0]) > 4 )
		{
		/* Con_DPrintf ("unstuck!\n"); */
			return clip;
		}

	/* go back to the original pos and try again */
		VectorCopy (oldorg, ent->v.origin);
	}

	VectorClear (ent->v.velocity);
	return 7;		/* still not moving */
}

/*
=====================
SV_WalkMove

Only used by players
======================
*/
#define	H2_STEPSIZE	18
static void H2_SV_WalkMove (h2_edict_t *ent)
{
	vec3_t		upmove, downmove;
	vec3_t		oldorg, oldvel;
	vec3_t		nosteporg, nostepvel;
	int			clip;
	int			oldonground;
	h2_trace_t		steptrace, downtrace;

/* do a regular slide move unless it looks like you ran into a step */

	oldonground = (int)ent->v.flags & H2_FL_ONGROUND;
	ent->v.flags = (int)ent->v.flags & ~H2_FL_ONGROUND;

	VectorCopy (ent->v.origin, oldorg);
	VectorCopy (ent->v.velocity, oldvel);

	clip = H2_SV_FlyMove (ent, host_frametime, &steptrace);

	if ( !(clip & 2) )
		return;		/* move didn't block on a step */

	if (!oldonground && ent->v.waterlevel == 0)
		return;		/* don't stair up while jumping */

	if (ent->v.movetype != H2_MOVETYPE_WALK)
		return;		/* gibbed by a trigger */

	if ((int)h2_sv_nostep.value)
		return;

	if ( (int)h2_sv_player->v.flags & H2_FL_WATERJUMP )
		return;

	VectorCopy (ent->v.origin, nosteporg);
	VectorCopy (ent->v.velocity, nostepvel);

/* try moving up and forward to go up a step */

	VectorCopy (oldorg, ent->v.origin);	/* back to start pos */

	VectorClear (upmove);
	VectorClear (downmove);
	upmove[2] = H2_STEPSIZE;
	downmove[2] = -H2_STEPSIZE + oldvel[2]*host_frametime;

/* move up */
	H2_SV_PushEntity (ent, upmove);	/* FIXME: don't link? */

/* move forward */
	ent->v.velocity[0] = oldvel[0];
	ent->v. velocity[1] = oldvel[1];
	ent->v. velocity[2] = 0;
	clip = H2_SV_FlyMove (ent, host_frametime, &steptrace);

/* check for stuckness, possibly due to the limited precision of floats */
/* in the clipping hulls */
	if (clip)
	{
		if ( fabs(oldorg[1] - ent->v.origin[1]) < 0.03125
			&& fabs(oldorg[0] - ent->v.origin[0]) < 0.03125 )
		{	/* stepping up didn't make any progress */
			clip = H2_SV_TryUnstick (ent, oldvel);
		}
	}

/* extra friction based on view angle */
	if ( clip & 2 )
		H2_SV_WallFriction (ent, &steptrace);

/* move down */
	downtrace = H2_SV_PushEntity (ent, downmove);	/* FIXME: don't link? */

	if (downtrace.plane.normal[2] > 0.7)
	{
		if (ent->v.solid == H2_SOLID_BSP)
		{
			ent->v.flags =	(int)ent->v.flags | H2_FL_ONGROUND;
			ent->v.groundentity = H2_EDICT_TO_PROG(downtrace.ent);
		}
	}
	else
	{
/* if the push down didn't end up on good ground, use the move without */
/* the step up.  This happens near wall / slope combinations, and can */
/* cause the player to hop up higher on a slope too steep to climb */
		VectorCopy (nosteporg, ent->v.origin);
		VectorCopy (nostepvel, ent->v.velocity);
	}
}

/*
================
SV_Physics_Client

Player character actions
================
*/
static void H2_SV_Physics_Client (h2_edict_t *ent, int num)
{
	if ( ! h2_svs.clients[num-1].active )
		return;		/* unconnected slot */

/* call standard client pre-think */

	*h2_sv_globals.time = h2_sv.time;
	*h2_sv_globals.self = H2_EDICT_TO_PROG(ent);
	H2_PR_ExecuteProgram (*h2_sv_globals.PlayerPreThink);

/* do a move */

	H2_SV_CheckVelocity (ent);

/* decide which move function to call */

	switch ((int)ent->v.movetype)
	{
	case H2_MOVETYPE_NONE:
		if (!H2_SV_RunThink (ent))
			return;
		break;

	case H2_MOVETYPE_WALK:
		if (!H2_SV_RunThink (ent))
			return;
		if (!H2_SV_CheckWater (ent) && ! ((int)ent->v.flags & H2_FL_WATERJUMP) )
			H2_SV_AddGravity (ent);
		H2_SV_CheckStuck (ent);
		H2_SV_WalkMove (ent);

		break;

	case H2_MOVETYPE_TOSS:
	case H2_MOVETYPE_BOUNCE:
		H2_SV_Physics_Toss (ent);
		break;

	case H2_MOVETYPE_FLY:
	case MOVETYPE_SWIM:
		if (!H2_SV_RunThink (ent))
			return;
		H2_SV_CheckWater (ent);
		H2_SV_FlyMove (ent, host_frametime, NULL);
		SV_FlyExtras (ent, host_frametime, NULL);  /* Hover & friction */
		break;

	case H2_MOVETYPE_NOCLIP:
		if (!H2_SV_RunThink (ent))
			return;
		VectorMA (ent->v.origin, host_frametime, ent->v.velocity, ent->v.origin);
		break;

	default:
		Host_Error ("%s: bad movetype %i", __func__, (int)ent->v.movetype);
	}

/* call standard player post-think */

	H2_SV_LinkEdict (ent, true);

	*h2_sv_globals.time = h2_sv.time;
	*h2_sv_globals.self = H2_EDICT_TO_PROG(ent);
	H2_PR_ExecuteProgram (*h2_sv_globals.PlayerPostThink);
}

/*
=============
SV_Physics_None

Non moving objects can only think
=============
*/
static void H2_SV_Physics_None (h2_edict_t *ent)
{
/* regular thinking */
	H2_SV_RunThink (ent);
}

/*
=============
SV_Physics_Noclip

A moving object that doesn't obey physics
=============
*/
static void H2_SV_Physics_Noclip (h2_edict_t *ent)
{
/* regular thinking */
	if (!H2_SV_RunThink (ent))
		return;

	VectorMA (ent->v.angles, host_frametime, ent->v.avelocity, ent->v.angles);
	VectorMA (ent->v.origin, host_frametime, ent->v.velocity, ent->v.origin);

	H2_SV_LinkEdict (ent, false);
}

/*
==============================================================================

TOSS / BOUNCE

==============================================================================
*/

/*
=============
SV_CheckWaterTransition

=============
*/
static void H2_SV_CheckWaterTransition (h2_edict_t *ent)
{
	int		cont;
	cont = H2_SV_PointContents (ent->v.origin);
	if (!ent->v.watertype)
	{	/* just spawned here */
		ent->v.watertype = cont;
		ent->v.waterlevel = 1;
		return;
	}

	if (cont <= CONTENTS_WATER)
	{
		if (ent->v.watertype == CONTENTS_EMPTY)
		{	/* just crossed into water */
			H2_SV_StartSound (ent, 0, "misc/hith2o.wav", 255, 1);
		}
		ent->v.watertype = cont;
		ent->v.waterlevel = 1;
	}
	else
	{
		if (ent->v.watertype != CONTENTS_EMPTY)
		{	/* just crossed into water */
			H2_SV_StartSound (ent, 0, "misc/hith2o.wav", 255, 1);
		}
		ent->v.watertype = CONTENTS_EMPTY;
		ent->v.waterlevel = cont;
	}
}

/*
=============
SV_Physics_Toss

Toss, bounce, and fly movement.  When onground, do nothing.
=============
*/
static void H2_SV_Physics_Toss (h2_edict_t *ent)
{
	h2_trace_t	trace;
	vec3_t	move;
	float	backoff;
	/* regular thinking */
	if (!H2_SV_RunThink (ent))
		return;

/* if onground, return without moving */
	if ( ((int)ent->v.flags & H2_FL_ONGROUND) )
		return;

	H2_SV_CheckVelocity (ent);

/* add gravity */
	if (ent->v.movetype != H2_MOVETYPE_FLY
			&& ent->v.movetype != MOVETYPE_BOUNCEMISSILE
			&& ent->v.movetype != H2_MOVETYPE_FLYMISSILE
			&& ent->v.movetype != MOVETYPE_SWIM)
		H2_SV_AddGravity (ent);

/* move angles */
	VectorMA (ent->v.angles, host_frametime, ent->v.avelocity, ent->v.angles);

/* move origin */
	VectorScale (ent->v.velocity, host_frametime, move);
/* VectorCopy(vec_origin,move); */
	trace = H2_SV_PushEntity (ent, move);
	if (trace.fraction == 1)
		return;
	if (ent->free)
		return;

	if (ent->v.movetype == H2_MOVETYPE_BOUNCE)
		backoff = 1.5;
/* #ifdef QUAKE2 */
	else if (ent->v.movetype == MOVETYPE_BOUNCEMISSILE)
	{	/* Solid phased missiles don't bounce on monsters or players */
		if ( (ent->v.solid == SOLID_PHASE) && (((int)trace.ent->v.flags & H2_FL_MONSTER) || ((int)trace.ent->v.movetype == H2_MOVETYPE_WALK)) )
		{
			return;
		}
		backoff = 2.0;
	}
/* #endif */
	else
		backoff = 1;

	H2_ClipVelocity (ent->v.velocity, trace.plane.normal, ent->v.velocity, backoff);

/* stop if on ground */
	if ((trace.plane.normal[2] > 0.7) && (ent->v.movetype != MOVETYPE_BOUNCEMISSILE))
	{
/* #ifdef QUAKE2 */
		if (ent->v.velocity[2] < 60 || ent->v.movetype != H2_MOVETYPE_BOUNCE)
/* #else */
/* if (ent->v.velocity[2] < 60 || ent->v.movetype != MOVETYPE_BOUNCE) */
/* #endif */
		{
			ent->v.flags = (int)ent->v.flags | H2_FL_ONGROUND;
			ent->v.groundentity = H2_EDICT_TO_PROG(trace.ent);
			VectorClear (ent->v.velocity);
			VectorClear (ent->v.avelocity);
		}
	}

/* check for in water */
	H2_SV_CheckWaterTransition (ent);
}

/*
===============================================================================

STEPPING MOVEMENT

===============================================================================
*/

/*
=============
SV_Physics_Step

Monsters freefall when they don't have a ground entity, otherwise
all movement is done with discrete steps.

This is also used for objects that have become still on the ground, but
will fall if the floor is pulled out from under them.
=============
*/
static void H2_SV_Physics_Step (h2_edict_t *ent)
{
	qboolean	hitsound;

/* freefall if not onground */
	if ( ! ((int)ent->v.flags & (H2_FL_ONGROUND | H2_FL_FLY | H2_FL_SWIM) ) )
	{
		if (ent->v.velocity[2] < sv_gravity.value*-0.1)
			hitsound = true;
		else
			hitsound = false;

		H2_SV_AddGravity (ent);
		H2_SV_CheckVelocity (ent);
		H2_SV_FlyMove (ent, host_frametime, NULL);
		H2_SV_LinkEdict (ent, true);

	/* if ( (int)ent->v.flags & FL_ONGROUND )	// just hit ground */
		if (((int)ent->v.flags & H2_FL_ONGROUND) && !((int)ent->v.flags & H2_FL_MONSTER))
		{
			if (hitsound)
				H2_SV_StartSound (ent, 0, "fx/thngland.wav", 255, 1);
		}
	}

/* regular thinking */
	H2_SV_RunThink (ent);

	H2_SV_CheckWaterTransition (ent);
}

/*
================
SV_Physics

================
*/
void H2_SV_Physics (void)
{
	int		i, c, originMoved;
	h2_edict_t	*ent, *ent2;
	vec3_t	oldOrigin, oldAngle;

/* let the progs know that a new frame has started */
	*h2_sv_globals.self = H2_EDICT_TO_PROG(h2_sv.edicts);
	*h2_sv_globals.other = H2_EDICT_TO_PROG(h2_sv.edicts);
	*h2_sv_globals.time = h2_sv.time;
	H2_PR_ExecuteProgram (*h2_sv_globals.StartFrame);

	/* SV_CheckAllEnts (); */

/* treat each object in turn */

	ent = h2_sv.edicts;
	VectorClear(oldOrigin);	/* avoid compiler warning */
	VectorClear(oldAngle);	/* avoid compiler warning */
	for (i = 0; i < h2_sv.num_edicts; i++, ent = H2_NEXT_EDICT(ent))
	{
		if (ent->free)
			continue;

		ent2 = H2_PROG_TO_EDICT(ent->v.movechain);
		if (ent2 != h2_sv.edicts)
		{
			VectorCopy(ent->v.origin,oldOrigin);
			VectorCopy(ent->v.angles,oldAngle);
		}

		if (*h2_sv_globals.force_retouch)
		{
			H2_SV_LinkEdict (ent, true);	/* force retouch even for stationary */
		}

		if (i > 0 && i <= h2_svs.maxclients)
			H2_SV_Physics_Client (ent, i);
		else if (ent->v.movetype == H2_MOVETYPE_PUSH)
			H2_SV_Physics_Pusher (ent);
		else if (ent->v.movetype == H2_MOVETYPE_NONE)
			H2_SV_Physics_None (ent);
		else if (ent->v.movetype == H2_MOVETYPE_NOCLIP)
			H2_SV_Physics_Noclip (ent);
		else if ((ent->v.movetype == H2_MOVETYPE_STEP) ||
				(ent->v.movetype == MOVETYPE_PUSHPULL))
			H2_SV_Physics_Step (ent);
		else if (ent->v.movetype == H2_MOVETYPE_TOSS
				|| ent->v.movetype == H2_MOVETYPE_BOUNCE
/* #ifdef QUAKE2 */
				|| ent->v.movetype == MOVETYPE_BOUNCEMISSILE
/* #endif */
				|| ent->v.movetype == H2_MOVETYPE_FLY
				|| ent->v.movetype == H2_MOVETYPE_FLYMISSILE
				|| ent->v.movetype == MOVETYPE_SWIM)
			H2_SV_Physics_Toss (ent);
		else
			Host_Error ("%s: bad movetype %i", __func__, (int)ent->v.movetype);

		if (ent2 != h2_sv.edicts)
		{
			originMoved = !VectorCompare(ent->v.origin,oldOrigin);
			if (originMoved || !VectorCompare(ent->v.angles,oldAngle))
			{
				VectorSubtract(ent->v.origin,oldOrigin,oldOrigin);
				VectorSubtract(ent->v.angles,oldAngle,oldAngle);

				for (c = 0; c < 10; c++)
				{	/* chain a max of 10 objects */
					if (ent2->free)
						break;

					VectorAdd(oldOrigin,ent2->v.origin,ent2->v.origin);
					if ((int)ent2->v.flags & FL_MOVECHAIN_ANGLE)
					{
						VectorAdd(oldAngle,ent2->v.angles,ent2->v.angles);
					}

					if (originMoved && ent2->v.chainmoved)
					{	/* callback function */
						*h2_sv_globals.self = H2_EDICT_TO_PROG(ent2);
						*h2_sv_globals.other = H2_EDICT_TO_PROG(ent);
						H2_PR_ExecuteProgram(ent2->v.chainmoved);
					}

					ent2 = H2_PROG_TO_EDICT(ent2->v.movechain);
					if (ent2 == h2_sv.edicts)
						break;
				}
			}
		}
	}

	if (*h2_sv_globals.force_retouch)
		(*h2_sv_globals.force_retouch)--;

	h2_sv.time += host_frametime;
}

h2_edict_t	*h2_sv_player = NULL;

extern	cvar_t	h2_sv_friction;
cvar_t	h2_sv_edgefriction = { "edgefriction", "2" };
cvar_t	h2_sv_altnoclip = { "sv_altnoclip", "1" };
extern	cvar_t	h2_sv_stopspeed;

static	vec3_t		forward, right, up;

/* world */
static	float		*angles;
static	float		*origin;
static	float		*velocity;

static	qboolean	onground;

static	h2_usercmd_t	cmd;

cvar_t	h2_sv_idealpitchscale = { "sv_idealpitchscale", "0.8" };
cvar_t	h2_sv_idealrollscale = { "sv_idealrollscale", "0.8" };

extern	cvar_t	h2_cl_rollspeed;
extern	cvar_t	h2_cl_rollangle;

/*
===============
SV_SetIdealPitch
===============
*/
#define	H2_MAX_FORWARD	6
void H2_SV_SetIdealPitch (void)
{
	float	angleval, sinval, cosval;
	h2_trace_t	tr;
	vec3_t	upper, lower;
	float	z[H2_MAX_FORWARD];
	int		i, j;
	int		step, dir, steps;
	float	save_hull;

	if (!((int)h2_sv_player->v.flags & H2_FL_ONGROUND))
		return;

	if (h2_sv_player->v.movetype == H2_MOVETYPE_FLY)
		return;

	angleval = h2_sv_player->v.angles[YAW] * M_PI*2 / 360;
	sinval = sin(angleval);
	cosval = cos(angleval);

	save_hull = h2_sv_player->v.hull;
	h2_sv_player->v.hull = 0;

	for (i = 0; i < H2_MAX_FORWARD; i++)
	{
		upper[0] = h2_sv_player->v.origin[0] + cosval*(i+3)*12;
		upper[1] = h2_sv_player->v.origin[1] + sinval*(i+3)*12;
		upper[2] = h2_sv_player->v.origin[2] + h2_sv_player->v.view_ofs[2];

		lower[0] = upper[0];
		lower[1] = upper[1];
		lower[2] = upper[2] - 160;

		tr = H2_SV_Move (upper, vec3_origin, vec3_origin, lower, 1, h2_sv_player);
		if ((tr.allsolid) || /* looking at a wall, leave ideal the way is was */
			(tr.fraction == 1))/* near a dropoff */
		{
			h2_sv_player->v.hull = save_hull;
			return;
		}
		z[i] = upper[2] + tr.fraction*(lower[2]-upper[2]);
	}

	h2_sv_player->v.hull = save_hull;	/* restore */

	dir = 0;
	steps = 0;
	for (j = 1; j < i; j++)
	{
		step = z[j] - z[j-1];
		if (step > -ON_EPSILON && step < ON_EPSILON)
			continue;

		if (dir && ( step-dir > ON_EPSILON || step-dir < -ON_EPSILON ) )
			return;		/* mixed changes */

		steps++;
		dir = step;
	}

	if (!dir)
	{
		h2_sv_player->v.idealpitch = 0;
		return;
	}

	if (steps < 2)
		return;

	h2_sv_player->v.idealpitch = -dir * h2_sv_idealpitchscale.value;
}

/*
==================
SV_UserFriction

==================
*/
static void H2_SV_UserFriction (void)
{
	float	*vel;
	float	speed, newspeed, control;
	vec3_t	start, stop;
	float	friction;
	h2_trace_t	trace;
	float	save_hull;

	vel = velocity;

	speed = sqrt(vel[0]*vel[0] +vel[1]*vel[1]);
	if (!speed)
		return;

	/* if the leading edge is over a dropoff, increase friction */
	start[0] = stop[0] = origin[0] + vel[0]/speed*16;
	start[1] = stop[1] = origin[1] + vel[1]/speed*16;
	start[2] = origin[2] + h2_sv_player->v.mins[2];
	stop[2] = start[2] - 34;

	save_hull = h2_sv_player->v.hull;
	h2_sv_player->v.hull = 0;
	trace = H2_SV_Move (start, vec3_origin, vec3_origin, stop, true, h2_sv_player);
	h2_sv_player->v.hull = save_hull;

/* Hexen II v1.11 progs doesn't initialize the friction properly (always 0). */
/* In fact, applying a patch to the progs can easily solve this issue, but */
/* in that case several unpatched mods would be left broken. Note: Compared */
/* to the AoT solution, the USE_AOT_FRICTION 0  option makes pure hexen2 to */
/* feel slightly more slippery. */
#if USE_AOT_FRICTION
	if (h2_progs->crc != PROGS_V112_CRC)
		friction = 6;
	else
	{
		if (trace.fraction == 1.0)
			friction = h2_sv_friction.value*h2_sv_edgefriction.value*h2_sv_player->v.friction;
		else
			friction = h2_sv_friction.value*h2_sv_player->v.friction;
	}
#else	/* not using AoT friction */
	if (h2_progs->crc != PROGS_V112_CRC)
		h2_sv_player->v.friction = 1.0f;

	if (trace.fraction == 1.0)
		friction = h2_sv_friction.value*h2_sv_edgefriction.value*h2_sv_player->v.friction;
	else
		friction = h2_sv_friction.value*h2_sv_player->v.friction;
#endif

/* These lines were found as commented out in Raven's H2MP source. Probably */
/* it was their pre-mission pack solution.  See above for the current stuff */
/* and for the explanation. */
/* if (sv_player->v.friction != 1)	//reset their friction to 1, only a trigger touching can change it again */
/* sv_player->v.friction = 1; */

	/* apply friction */
	control = speed < h2_sv_stopspeed.value ? h2_sv_stopspeed.value : speed;
	newspeed = speed - host_frametime*control*friction;

	if (newspeed < 0)
		newspeed = 0;
	newspeed /= speed;

	vel[0] = vel[0] * newspeed;
	vel[1] = vel[1] * newspeed;
	vel[2] = vel[2] * newspeed;
}

/*
==============
SV_Accelerate
==============
*/

/* cvar_t	sv_maxspeed = { "sv_maxspeed", "320" }; */
cvar_t	h2_sv_maxspeed = { "sv_maxspeed", "640" };
cvar_t	h2_sv_accelerate = { "sv_accelerate", "10" };

/* Old values before the id 1.07 update
cvar_t	sv_maxspeed = { "sv_maxspeed", "640" };
cvar_t	sv_accelerate = { "sv_accelerate", "100" };
*/

static void H2_SV_Accelerate (float wishspeed, const vec3_t wishdir)
{
	int			i;
	float		addspeed, accelspeed, currentspeed;

	currentspeed = DotProduct (velocity, wishdir);
	addspeed = wishspeed - currentspeed;
	if (addspeed <= 0)
		return;
	accelspeed = h2_sv_accelerate.value*host_frametime*wishspeed;
	if (accelspeed > addspeed)
		accelspeed = addspeed;

	for (i = 0; i < 3; i++)
		velocity[i] += accelspeed*wishdir[i];
}

static void H2_SV_AirAccelerate (float wishspeed, vec3_t wishveloc)
{
	int			i;
	float		addspeed, wishspd, accelspeed, currentspeed;

	wishspd = VectorNormalize (wishveloc);
	if (wishspd > 30)
		wishspd = 30;
	currentspeed = DotProduct (velocity, wishveloc);
	addspeed = wishspd - currentspeed;
	if (addspeed <= 0)
		return;
/* accelspeed = sv_accelerate.value * host_frametime; */
	accelspeed = h2_sv_accelerate.value*wishspeed * host_frametime;
	if (accelspeed > addspeed)
		accelspeed = addspeed;

	for (i = 0; i < 3; i++)
		velocity[i] += accelspeed*wishveloc[i];
}

static void H2_DropPunchAngle (void)
{
	float	len;

	len = VectorNormalize (h2_sv_player->v.punchangle);

	len -= 10*host_frametime;
	if (len < 0)
		len = 0;
	VectorScale (h2_sv_player->v.punchangle, len, h2_sv_player->v.punchangle);
}

/*
===================
SV_FlightMove

this is just the same as SV_WaterMove but
with a few changes to make it flight
===================
*/
static void SV_FlightMove (void)
{
	int		i;
	vec3_t	wishvel;
	float	speed, newspeed, wishspeed, addspeed, accelspeed;


/* user intentions */

	AngleVectors (h2_sv_player->v.v_angle, forward, right, up);

	for (i = 0; i < 3; i++)
		wishvel[i] = forward[i]*cmd.forwardmove + right[i]*cmd.sidemove + up[i]* cmd.upmove;

	wishspeed = H2_Length(wishvel);
	if (wishspeed > h2_sv_maxspeed.value)
	{
		VectorScale (wishvel, h2_sv_maxspeed.value/wishspeed, wishvel);
		wishspeed = h2_sv_maxspeed.value;
	}

/* water friction */

	speed = H2_Length (velocity);
	if (speed)
	{
		newspeed = speed - host_frametime * speed * h2_sv_friction.value;
		if (newspeed < 0)
			newspeed = 0;
		VectorScale (velocity, newspeed/speed, velocity);
	}
	else
		newspeed = 0;

/* water acceleration */

	if (!wishspeed)
		return;

	addspeed = wishspeed - newspeed;
	if (addspeed <= 0)
		return;

	VectorNormalize (wishvel);
	accelspeed = h2_sv_accelerate.value * wishspeed * host_frametime;
	if (accelspeed > addspeed)
		accelspeed = addspeed;

	for (i = 0; i < 3; i++)
		velocity[i] += accelspeed * wishvel[i];
}

/*
===================
SV_WaterMove

===================
*/
static void H2_SV_WaterMove (void)
{
	int		i;
	vec3_t	wishvel;
	float	speed, newspeed, wishspeed, addspeed, accelspeed;

/* user intentions */

	AngleVectors (h2_sv_player->v.v_angle, forward, right, up);

	for (i = 0; i < 3; i++)
		wishvel[i] = forward[i]*cmd.forwardmove + right[i]*cmd.sidemove;

	if (!cmd.forwardmove && !cmd.sidemove && !cmd.upmove)
		wishvel[2] -= 60;	/* drift towards bottom */
	else
		wishvel[2] += cmd.upmove;

	wishspeed = H2_Length(wishvel);
	if (wishspeed > h2_sv_maxspeed.value)
	{
		VectorScale (wishvel, h2_sv_maxspeed.value/wishspeed, wishvel);
		wishspeed = h2_sv_maxspeed.value;
	}

	if (h2_sv_player->v.playerclass == CLASS_DEMON)	/* Paladin Special Ability #1 - unrestricted movement in water */
		wishspeed *= 0.5;
	else if (h2_sv_player->v.playerclass != CLASS_PALADIN) /* Paladin Special Ability #1 - unrestricted movement in water */
		wishspeed *= 0.7;
	else if (h2_sv_player->v.level == 1)
		wishspeed *= 0.75;
	else if (h2_sv_player->v.level == 2)
		wishspeed *= 0.80;
	else if ((h2_sv_player->v.level == 3) || (h2_sv_player->v.level == 4))
		wishspeed *= 0.85;
	else if ((h2_sv_player->v.level == 5) || (h2_sv_player->v.level == 6))
		wishspeed *= 0.90;
	else if ((h2_sv_player->v.level == 7) || (h2_sv_player->v.level == 8))
		wishspeed *= 0.95;

/* water friction */

	speed = H2_Length (velocity);
	if (speed)
	{
		newspeed = speed - host_frametime * speed * h2_sv_friction.value;
		if (newspeed < 0)
			newspeed = 0;
		VectorScale (velocity, newspeed/speed, velocity);
	}
	else
		newspeed = 0;

/* water acceleration */

	if (!wishspeed)
		return;

	addspeed = wishspeed - newspeed;
	if (addspeed <= 0)
		return;

	VectorNormalize (wishvel);
	accelspeed = h2_sv_accelerate.value * wishspeed * host_frametime;
	if (accelspeed > addspeed)
		accelspeed = addspeed;

	for (i = 0; i < 3; i++)
		velocity[i] += accelspeed * wishvel[i];
}

static void H2_SV_WaterJump (void)
{
	if (h2_sv.time > h2_sv_player->v.teleport_time
		|| !h2_sv_player->v.waterlevel)
	{
		h2_sv_player->v.flags = (int)h2_sv_player->v.flags & ~H2_FL_WATERJUMP;
		h2_sv_player->v.teleport_time = 0;
	}
	h2_sv_player->v.velocity[0] = h2_sv_player->v.movedir[0];
	h2_sv_player->v.velocity[1] = h2_sv_player->v.movedir[1];
}

/*
===================
SV_NoclipMove
alternate q2-style noclip from Fitzquake
old noclip still handled in SV_AirMove()
===================
*/
static void SV_NoclipMove (void)
{
	AngleVectors (h2_sv_player->v.v_angle, forward, right, up);

	velocity[0] = forward[0]*cmd.forwardmove + right[0]*cmd.sidemove;
	velocity[1] = forward[1]*cmd.forwardmove + right[1]*cmd.sidemove;
	velocity[2] = forward[2]*cmd.forwardmove + right[2]*cmd.sidemove;
	velocity[2] += cmd.upmove*2; /* doubled to match running speed */

	if (H2_Length (velocity) > h2_sv_maxspeed.value)
	{
		VectorNormalize (velocity);
		VectorScale (velocity, h2_sv_maxspeed.value, velocity);
	}
}

/*
===================
SV_AirMove

===================
*/
static void H2_SV_AirMove (void)
{
	int			i;
	vec3_t		wishvel, wishdir;
	float		wishspeed;
	float		fmove, smove;

	AngleVectors (h2_sv_player->v.angles, forward, right, up);

	fmove = cmd.forwardmove;
	smove = cmd.sidemove;

	/* hack to not let you back into teleporter */
	if (h2_sv.time < h2_sv_player->v.teleport_time && fmove < 0)
		fmove = 0;

	for (i = 0; i < 3; i++)
		wishvel[i] = forward[i]*fmove + right[i]*smove;

	if ( (int)h2_sv_player->v.movetype != H2_MOVETYPE_WALK)
		wishvel[2] = cmd.upmove;
	else
		wishvel[2] = 0;

	VectorCopy (wishvel, wishdir);
	wishspeed = VectorNormalize(wishdir);
	if (wishspeed > h2_sv_maxspeed.value)
	{
		VectorScale (wishvel, h2_sv_maxspeed.value/wishspeed, wishvel);
		wishspeed = h2_sv_maxspeed.value;
	}

	if ( h2_sv_player->v.movetype == H2_MOVETYPE_NOCLIP)
	{	/* noclip */
		VectorCopy (wishvel, velocity);
	}
	else if (onground)
	{
		H2_SV_UserFriction ();
		H2_SV_Accelerate (wishspeed, wishdir);
	}
	else
	{	/* not on ground, so little effect on velocity */
		H2_SV_AirAccelerate (wishspeed, wishvel);
	}
}

/*
===============
V_CalcRoll
===============
*/

/*
===================
SV_ClientThink

the move fields specify an intended velocity in pix/sec
the angle fields specify an exact angular motion in degrees
===================
*/
void H2_SV_ClientThink (void)
{
	vec3_t		v_angle;

	if (h2_sv_player->v.movetype == H2_MOVETYPE_NONE)
		return;

	onground = (int)h2_sv_player->v.flags & H2_FL_ONGROUND;

	origin = h2_sv_player->v.origin;
	velocity = h2_sv_player->v.velocity;

	H2_DropPunchAngle ();

/* if dead, behave differently */

	if (h2_sv_player->v.health <= 0)
		return;

/* angles */
/* show 1/3 the pitch angle and all the roll angle */
	cmd = h2_host_client->cmd;
	angles = h2_sv_player->v.angles;

	VectorAdd (h2_sv_player->v.v_angle, h2_sv_player->v.punchangle, v_angle);
	angles[ROLL] = V_CalcRoll(h2_sv_player->v.angles, h2_sv_player->v.velocity) * 4;
	if (!h2_sv_player->v.fixangle)
	{
		angles[PITCH] = -v_angle[PITCH]/3;
		angles[YAW] = v_angle[YAW];
	}

	if ( (int)h2_sv_player->v.flags & H2_FL_WATERJUMP )
	{
		H2_SV_WaterJump ();
		return;
	}

/* walk */

	if (h2_sv_player->v.movetype == H2_MOVETYPE_NOCLIP && (int)h2_sv_altnoclip.value)
	{
		SV_NoclipMove ();	/* alternate quake2-style noclip */
		return;
	}
	if ( (h2_sv_player->v.waterlevel >= 2)
		&& (h2_sv_player->v.movetype != H2_MOVETYPE_NOCLIP) )
	{
		H2_SV_WaterMove ();
		return;
	}
	else if (h2_sv_player->v.movetype == H2_MOVETYPE_FLY)
	{
		SV_FlightMove ();
		return;
	}

	H2_SV_AirMove ();
}



/*
==================
SV_RunClients
==================
*/
void H2_SV_RunClients (void)
{
	int				i;

	for (i = 0, h2_host_client = h2_svs.clients; i < h2_svs.maxclients; i++, h2_host_client++)
	{
		if (!h2_host_client->active)
			continue;

		h2_sv_player = h2_host_client->edict;


		if (!h2_host_client->spawned)
		{
		/* clear client movement until a new packet is received */
			memset (&h2_host_client->cmd, 0, sizeof(h2_host_client->cmd));
			continue;
		}

		/* always pause in single player if in console or menus */
		if (!h2_sv.paused && (h2_svs.maxclients > 1 || key_dest == key_game))
			H2_SV_ClientThink ();
	}
}

