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
/* h2_cmds.c -- what Hexen II's progs call
 *
 * Out of Hammer of Thyrion (uHexen2), for this core.
 */

#include "forget.h"
#include "h2_local.h"
#include "savestate.h"

#ifdef PLATFORM_WINDOWS
#endif
#ifdef PLATFORM_UNIX
#endif

#define SV_MAXCLIENTS	h2_svs.maxclients
#define SV_NETMSG(_c)	(_c)->message
#define SV_CHECKCLTIME	0.1
#define SV_CL_OK(_c)	(_c)->active || (_c)->spawned

#define	STRINGTEMP_LENGTH		1024
static	char	h2_pr_string_temp[STRINGTEMP_BUFFERS][STRINGTEMP_LENGTH];
static	byte	pr_string_tempindex = 0;

static char *PR_GetTempString (void)
{
	return h2_pr_string_temp[(STRINGTEMP_BUFFERS-1) & ++pr_string_tempindex];
}

#define	H2_RETURN_EDICT(e) (((int *)h2_pr_globals)[H2_OFS_RETURN] = H2_EDICT_TO_PROG(e))
#define	H2_RETURN_STRING(s) (((int *)h2_pr_globals)[H2_OFS_RETURN] = H2_PR_SetEngineString(s))

#define	H2_MSG_BROADCAST	0		/* unreliable to all */
#define	H2_MSG_ONE		1		/* reliable to one (msg_entity) */
#define	H2_MSG_ALL		2		/* reliable to all */
#define	H2_MSG_INIT	3		/* write to the init string */

static sizebuf_t *H2_WriteDest (void);

/*
===============================================================================

	BUILT-IN FUNCTIONS

===============================================================================
*/

static char *H2_PF_VarString (int	first)
{
	int		i;
	static char out[256];

	out[0] = 0;
	for (i = first; i < h2_pr_argc; i++)
	{
		if ( strlcat(out, H2_G_STRING((H2_OFS_PARM0+i*3)), sizeof(out)) >= sizeof(out) )
		{
			Con_Printf("%s: overflow (string truncated)\n", __func__);
			break;
		}
	}
	return out;
}

/*
=================
PF_error

This is a TERMINAL error, which will kill off the entire server.
Dumps self.

error(value)
=================
*/
static void H2_PF_error (void)
{
	char	*s;
	h2_edict_t	*ed;

	s = H2_PF_VarString(0);
	Con_Printf ("======SERVER ERROR in %s:\n%s\n",
			H2_PR_GetString(h2_pr_xfunction->s_name), s);
	ed = H2_PROG_TO_EDICT(*h2_sv_globals.self);
	H2_ED_Print (ed);

	Host_Error ("Program error");
}

/*
=================
PF_objerror

Dumps out self, then an error message.  The program is aborted and self is
removed, but the level can continue.

objerror(value)
=================
*/
static void H2_PF_objerror (void)
{
	char	*s;
	h2_edict_t	*ed;

	s = H2_PF_VarString(0);
	Con_Printf ("======OBJECT ERROR in %s:\n%s\n",
			H2_PR_GetString(h2_pr_xfunction->s_name), s);
	ed = H2_PROG_TO_EDICT(*h2_sv_globals.self);
	H2_ED_Print (ed);
	H2_ED_Free (ed);

	Host_Error ("Program error");
}

/*
==============
PF_makevectors

Writes new values for v_forward, v_up, and v_right based on angles
makevectors(vector)
==============
*/
static void H2_PF_makevectors (void)
{
	AngleVectors (H2_G_VECTOR(H2_OFS_PARM0), *h2_sv_globals.v_forward, *h2_sv_globals.v_right, *h2_sv_globals.v_up);
}

/*
=================
PF_setorigin

This is the only valid way to move an object without using the physics
of the world (setting velocity and waiting).  Directly changing origin
will not set internal links correctly, so clipping would be messed up.

This should be called when an object is spawned, and then only if it is
teleported.

setorigin (entity, origin)
=================
*/
static void H2_PF_setorigin (void)
{
	h2_edict_t	*e;
	float	*org;

	e = H2_G_EDICT(H2_OFS_PARM0);
	org = H2_G_VECTOR(H2_OFS_PARM1);
	VectorCopy (org, e->v.origin);
	H2_SV_LinkEdict (e, false);
}

static void H2_SetMinMaxSize (h2_edict_t *e, float *minvec, float *maxvec, qboolean rotate)
{
	float	*angles;
	vec3_t	rmin, rmax;
	float	bounds[2][3];
	float	xvector[2], yvector[2];
	float	a;
	vec3_t	base, transformed;
	int		i, j, k, l;

	for (i = 0; i < 3; i++)
	{
		if (minvec[i] > maxvec[i])
			H2_PR_RunError ("backwards mins/maxs");
	}

	rotate = false;		/* FIXME: implement rotation properly again */

	if (!rotate)
	{
		VectorCopy (minvec, rmin);
		VectorCopy (maxvec, rmax);
	}
	else
	{
	/* find min / max for rotations */
		angles = e->v.angles;

		a = angles[1]/180 * M_PI;

		xvector[0] = cos(a);
		xvector[1] = sin(a);
		yvector[0] = -sin(a);
		yvector[1] = cos(a);

		VectorCopy (minvec, bounds[0]);
		VectorCopy (maxvec, bounds[1]);

		rmin[0] = rmin[1] = rmin[2] = 9999999;	/* FIXME: change these two to FLT_MAX/-FLT_MAX */
		rmax[0] = rmax[1] = rmax[2] = -9999999;

		for (i = 0; i <= 1; i++)
		{
			base[0] = bounds[i][0];
			for (j = 0; j <= 1; j++)
			{
				base[1] = bounds[j][1];
				for (k = 0; k <= 1; k++)
				{
					base[2] = bounds[k][2];

				/* transform the point */
					transformed[0] = xvector[0]*base[0] + yvector[0]*base[1];
					transformed[1] = xvector[1]*base[0] + yvector[1]*base[1];
					transformed[2] = base[2];

					for (l = 0; l < 3; l++)
					{
						if (transformed[l] < rmin[l])
							rmin[l] = transformed[l];
						if (transformed[l] > rmax[l])
							rmax[l] = transformed[l];
					}
				}
			}
		}
	}

/* set derived values */
	VectorCopy (rmin, e->v.mins);
	VectorCopy (rmax, e->v.maxs);
	VectorSubtract (maxvec, minvec, e->v.size);

	H2_SV_LinkEdict (e, false);
}

/*
=================
PF_setsize

the size box is rotated by the current angle

setsize (entity, minvector, maxvector)
=================
*/
static void H2_PF_setsize (void)
{
	h2_edict_t	*e;
	float	*minvec, *maxvec;

	e = H2_G_EDICT(H2_OFS_PARM0);
	minvec = H2_G_VECTOR(H2_OFS_PARM1);
	maxvec = H2_G_VECTOR(H2_OFS_PARM2);
	H2_SetMinMaxSize (e, minvec, maxvec, false);
}

/*
=================
PF_setmodel

setmodel(entity, model)
=================
*/
static void H2_PF_setmodel (void)
{
	int		i;
	const char	*m, **check;
	model_t	*mod;
	h2_edict_t		*e;

	e = H2_G_EDICT(H2_OFS_PARM0);
	m = H2_G_STRING(H2_OFS_PARM1);

/* check to see if model was properly precached */
	for (i = 0, check = h2_sv.model_precache;
	     i < H2_MAX_MODELS && *check; i++, check++)
	{
		if (!strcmp(*check, m))
			break;
	}

	if (i >= H2_MAX_MODELS || !*check)
	{
		H2_PR_RunError ("no precache: %s", m);
	}
	else
	{
		e->v.model = H2_PR_SetEngineString(*check);
		e->v.modelindex = i; /* SV_ModelIndex (m); */

		mod = h2_sv.models[ (int)e->v.modelindex];	/* Mod_ForName (m, true); */

		if (mod)
			H2_SetMinMaxSize (e, mod->mins, mod->maxs, true);
		else
			H2_SetMinMaxSize (e, vec3_origin, vec3_origin, true);
	}
}

static void PF_setpuzzlemodel (void)
{
	int		i;
	const char	*m, **check;
	model_t	*mod;
	h2_edict_t		*e;

	e = H2_G_EDICT(H2_OFS_PARM0);
	m = H2_G_STRING(H2_OFS_PARM1);

	m = va ("models/puzzle/%s.mdl", m);
/* check to see if model was properly precached */
	for (i = 0, check = h2_sv.model_precache;
	     i < H2_MAX_MODELS && *check; i++, check++)
	{
		if (!strcmp(*check, m))
			break;
	}

	if (i >= H2_MAX_MODELS)
	{
		H2_PR_RunError ("%s: overflow", __func__);
	}
	else
	{
		if (!*check)
		{
			Con_Printf("NO PRECACHE FOR PUZZLE PIECE: %s\n", m);
			m = (const char *)H2_Strdup(m);
			h2_sv.model_precache[i] = m;
			e->v.model = H2_PR_SetEngineString(m);
			h2_sv.models[i] = Mod_ForName (m, true);
		}
		else
		{
			e->v.model = H2_PR_SetEngineString(*check);
		}

		e->v.modelindex = i;	/* SV_ModelIndex (m); */

		mod = h2_sv.models[ (int)e->v.modelindex];	/* Mod_ForName (m, true); */

		if (mod)
			H2_SetMinMaxSize (e, mod->mins, mod->maxs, true);
		else
			H2_SetMinMaxSize (e, vec3_origin, vec3_origin, true);
	}
}

/*
=================
PF_bprint

broadcast print to everyone on server

bprint(value)
=================
*/
static void H2_PF_bprint (void)
{
	char		*s;

	s = H2_PF_VarString(0);
	H2_SV_BroadcastPrintf ("%s", s);
}

/*
=================
PF_sprint

single print to a specific client

sprint(clientent, value)
=================
*/
static void H2_PF_sprint (void)
{
	char		*s;
	h2_client_t	*client;
	int	entnum;

	entnum = H2_G_EDICTNUM(H2_OFS_PARM0);
	s = H2_PF_VarString(1);

	if (entnum < 1 || entnum > SV_MAXCLIENTS)
	{
		Con_Printf ("tried to sprint to a non-client\n");
		return;
	}
	client = &h2_svs.clients[entnum-1];
	H2_MSG_WriteChar (&SV_NETMSG(client),H2_svc_print);
	H2_MSG_WriteString (&SV_NETMSG(client), s);
}

/*
=================
PF_centerprint

single print to a specific client

centerprint(clientent, value)
=================
*/
static void H2_PF_centerprint (void)
{
	char		*s;
	h2_client_t	*client;
	int	entnum;

	entnum = H2_G_EDICTNUM(H2_OFS_PARM0);
	s = H2_PF_VarString(1);

	if (entnum < 1 || entnum > SV_MAXCLIENTS)
	{
		Con_Printf ("tried to sprint to a non-client\n");
		return;
	}

	client = &h2_svs.clients[entnum-1];

	H2_MSG_WriteChar (&SV_NETMSG(client),H2_svc_centerprint);
	H2_MSG_WriteString (&SV_NETMSG(client), s);
}

/*
=================
PF_normalize

vector normalize(vector)
=================
*/
static void H2_PF_normalize (void)
{
	float	*value1;
	vec3_t	newvalue;
	double	new_temp;

	value1 = H2_G_VECTOR(H2_OFS_PARM0);

	/* using double here so that 64 bit/sse2 builds' precision matches that
	 * of x87 floating point.  from QuakeSpasm, patch by Eric Wasylishen.  */
	new_temp = H2_Length(value1);

	if (new_temp == 0)
		newvalue[0] = newvalue[1] = newvalue[2] = 0;
	else
	{
		new_temp = 1 / new_temp;
		newvalue[0] = value1[0] * new_temp;
		newvalue[1] = value1[1] * new_temp;
		newvalue[2] = value1[2] * new_temp;
	}

	VectorCopy (newvalue, H2_G_VECTOR(H2_OFS_RETURN));
}

/*
=================
PF_vlen

scalar vlen(vector)
=================
*/
static void H2_PF_vlen (void)
{
	float	*value1;
	double	new_temp;

	value1 = H2_G_VECTOR(H2_OFS_PARM0);

	/* using double here so that 64 bit/sse2 builds' precision matches that
	 * of x87 floating point.  from QuakeSpasm, patch by Eric Wasylishen.  */
	new_temp = H2_Length(value1);

	H2_G_FLOAT(H2_OFS_RETURN) = new_temp;
}

/*
=================
PF_vhlen

scalar vhlen(vector)
=================
*/
static void PF_vhlen (void)
{
	float	*value1;
	double	new_temp;

	value1 = H2_G_VECTOR(H2_OFS_PARM0);

	/* using double here so that 64 bit/sse2 builds' precision matches that
	 * of x87 floating point.  from QuakeSpasm, patch by Eric Wasylishen.  */
	new_temp = (double)value1[0] * (double)value1[0] +
		   (double)value1[1] * (double)value1[1];
	new_temp = sqrt(new_temp);

	H2_G_FLOAT(H2_OFS_RETURN) = new_temp;
}

/*
=================
PF_vectoyaw

float vectoyaw(vector)
=================
*/
static void H2_PF_vectoyaw (void)
{
	float	*value1;
	float	yaw;

	value1 = H2_G_VECTOR(H2_OFS_PARM0);

	if (value1[1] == 0 && value1[0] == 0)
		yaw = 0;
	else
	{
		yaw = (int) (atan2(value1[1], value1[0]) * 180 / M_PI);
		if (yaw < 0)
			yaw += 360;
	}

	H2_G_FLOAT(H2_OFS_RETURN) = yaw;
}

/*
=================
PF_vectoangles

vector vectoangles(vector)
=================
*/
static void H2_PF_vectoangles (void)
{
	float	*value1;
	float	forward;
	float	yaw, pitch;

	value1 = H2_G_VECTOR(H2_OFS_PARM0);

	if (value1[1] == 0 && value1[0] == 0)
	{
		yaw = 0;
		if (value1[2] > 0)
			pitch = 90;
		else
			pitch = 270;
	}
	else
	{
		yaw = (int) (atan2(value1[1], value1[0]) * 180 / M_PI);
		if (yaw < 0)
			yaw += 360;

		forward = sqrt (value1[0]*value1[0] + value1[1]*value1[1]);
		pitch = (int) (atan2(value1[2], forward) * 180 / M_PI);
		if (pitch < 0)
			pitch += 360;
	}

	H2_G_FLOAT(H2_OFS_RETURN+0) = pitch;
	H2_G_FLOAT(H2_OFS_RETURN+1) = yaw;
	H2_G_FLOAT(H2_OFS_RETURN+2) = 0;
}

/*
=================
PF_Random

Returns a number from 0 <= num < 1

random()
=================
*/
static void H2_PF_random (void)
{
	float		num;

	num = Q_rand() * (1.0 / 0x7fffffff);

	H2_G_FLOAT(H2_OFS_RETURN) = num;
}

/*
=================
PF_particle

particle(origin, color, count)
=================
*/
static void H2_PF_particle (void)
{
	float		*org, *dir;
	float		color;
	float		count;

	org = H2_G_VECTOR(H2_OFS_PARM0);
	dir = H2_G_VECTOR(H2_OFS_PARM1);
	color = H2_G_FLOAT(H2_OFS_PARM2);
	count = H2_G_FLOAT(H2_OFS_PARM3);
	H2_SV_StartParticle (org, dir, color, count);
}

/*
=================
PF_particle2

particle(origin, dmin, dmax, color, effect, count)
=================
*/
static void PF_particle2 (void)
{
	float		*org, *dmin, *dmax;
	float		color;
	float		count;
	float		effect;

	org = H2_G_VECTOR(H2_OFS_PARM0);
	dmin = H2_G_VECTOR(H2_OFS_PARM1);
	dmax = H2_G_VECTOR(H2_OFS_PARM2);
	color = H2_G_FLOAT(H2_OFS_PARM3);
	effect = H2_G_FLOAT(H2_OFS_PARM4);
	count = H2_G_FLOAT(H2_OFS_PARM5);
	H2_SV_StartParticle2 (org, dmin, dmax, color, effect, count);
}

/*
=================
PF_particle3

particle(origin, box, color, effect, count)
=================
*/
static void PF_particle3 (void)
{
	float		*org, *box;
	float		color;
	float		count;
	float		effect;

	org = H2_G_VECTOR(H2_OFS_PARM0);
	box = H2_G_VECTOR(H2_OFS_PARM1);
	color = H2_G_FLOAT(H2_OFS_PARM2);
	effect = H2_G_FLOAT(H2_OFS_PARM3);
	count = H2_G_FLOAT(H2_OFS_PARM4);
	H2_SV_StartParticle3 (org, box, color, effect, count);
}

/*
=================
PF_particle4

particle(origin, radius, color, effect, count)
=================
*/
static void PF_particle4 (void)
{
	float		*org;
	float		radius;
	float		color;
	float		count;
	float		effect;

	org = H2_G_VECTOR(H2_OFS_PARM0);
	radius = H2_G_FLOAT(H2_OFS_PARM1);
	color = H2_G_FLOAT(H2_OFS_PARM2);
	effect = H2_G_FLOAT(H2_OFS_PARM3);
	count = H2_G_FLOAT(H2_OFS_PARM4);
	H2_SV_StartParticle4 (org, radius, color, effect, count);
}

/*
=================
PF_ambientsound

=================
*/
static void H2_PF_ambientsound (void)
{
	const char	*samp, **check;
	float		*pos;
	float		vol, attenuation;
	int		i, soundnum;
	const int SV_MAXSOUNDS = (h2_sv_protocol == PROTOCOL_RAVEN_111) ?
					 MAX_SOUNDS_OLD : H2_MAX_SOUNDS;

	pos = H2_G_VECTOR (H2_OFS_PARM0);
	samp = H2_G_STRING(H2_OFS_PARM1);
	vol = H2_G_FLOAT(H2_OFS_PARM2);
	attenuation = H2_G_FLOAT(H2_OFS_PARM3);

/* check to see if samp was properly precached */
	for (soundnum = 0, check = h2_sv.sound_precache;
	     soundnum < SV_MAXSOUNDS && *check; soundnum++, check++)
	{
		if (!strcmp(*check, samp))
			break;
	}

	if (soundnum == SV_MAXSOUNDS || !*check)
	{
		Con_Printf ("no precache: %s\n", samp);
		return;
	}

/* add an svc_spawnambient command to the level signon packet */
	H2_MSG_WriteByte (&h2_sv.signon,H2_svc_spawnstaticsound);
	for (i = 0; i < 3; i++)
		H2_MSG_WriteCoord(&h2_sv.signon, pos[i]);

	if (h2_sv_protocol == PROTOCOL_RAVEN_111)
		H2_MSG_WriteByte (&h2_sv.signon, soundnum);
	else
		H2_MSG_WriteShort(&h2_sv.signon, soundnum);

	H2_MSG_WriteByte (&h2_sv.signon, vol*255);
	H2_MSG_WriteByte (&h2_sv.signon, attenuation*64);
}

/*
=================
PF_StopSound
stop ent's sound on this chan
=================
*/
static void PF_StopSound(void)
{
	int		channel;
	h2_edict_t		*entity;

	entity = H2_G_EDICT(H2_OFS_PARM0);
	channel = H2_G_FLOAT(H2_OFS_PARM1);

	if (channel < 0 || channel > 7)
		Host_Error ("%s: channel = %i", __func__, channel);

	H2_SV_StopSound (entity, channel);
}

/*
=================
PF_UpdateSoundPos
sends cur pos to client to update this ent/chan pair
=================
*/
static void PF_UpdateSoundPos(void)
{
	int		channel;
	h2_edict_t		*entity;

	entity = H2_G_EDICT(H2_OFS_PARM0);
	channel = H2_G_FLOAT(H2_OFS_PARM1);

	if (channel < 0 || channel > 7)
		Host_Error ("%s: channel = %i", __func__, channel);

	H2_SV_UpdateSoundPos (entity, channel);
}

/*
=================
PF_sound

Each entity can have eight independant sound sources, like voice,
weapon, feet, etc.

Channel 0 is an auto-allocate channel, the others override anything
already running on that entity/channel pair.

An attenuation of 0 will play full volume everywhere in the level.
Larger attenuations will drop off.

=================
*/
static void H2_PF_sound (void)
{
	const char	*sample;
	int		channel;
	h2_edict_t		*entity;
	int		volume;
	float	attenuation;

	entity = H2_G_EDICT(H2_OFS_PARM0);
	channel = H2_G_FLOAT(H2_OFS_PARM1);
	sample = H2_G_STRING(H2_OFS_PARM2);
	volume = H2_G_FLOAT(H2_OFS_PARM3) * 255;
	attenuation = H2_G_FLOAT(H2_OFS_PARM4);

	H2_SV_StartSound (entity, channel, sample, volume, attenuation);
}

/*
=================
PF_break

break()
=================
*/
static void H2_PF_break (void)
{
	static qboolean done = false;

	if (!done)
	{
		done = true;

		Con_Printf ("break statement\n");
#if defined(PLATFORM_WINDOWS)
		DebugBreak();
#elif defined(PLATFORM_UNIX)
		kill(getpid(), SIGKILL);
#else
		*(int *)-4 = 0;	/* dump to debugger */
#endif
	}
/* PR_RunError ("break statement"); */
}

static void PR_SetTrace (h2_trace_t *trace)
{
	*h2_sv_globals.trace_allsolid = trace->allsolid;
	*h2_sv_globals.trace_startsolid = trace->startsolid;
	*h2_sv_globals.trace_fraction = trace->fraction;
	*h2_sv_globals.trace_inwater = trace->inwater;
	*h2_sv_globals.trace_inopen = trace->inopen;
	VectorCopy (trace->endpos, *h2_sv_globals.trace_endpos);
	VectorCopy (trace->plane.normal, *h2_sv_globals.trace_plane_normal);
	*h2_sv_globals.trace_plane_dist =  trace->plane.dist;
	if (trace->ent)
		*h2_sv_globals.trace_ent = H2_EDICT_TO_PROG(trace->ent);
	else
		*h2_sv_globals.trace_ent = H2_EDICT_TO_PROG(h2_sv.edicts);
}

/*
=================
PF_traceline

Used for use tracing and shot targeting
Traces are blocked by bbox and exact bsp entityes, and also slide box entities
if the tryents flag is set.

traceline (vector1, vector2, tryents)
=================
*/
static void H2_PF_traceline (void)
{
	float	*v1, *v2;
	h2_trace_t	trace;
	int	h2_nomonsters;
	h2_edict_t	*ent;
	float	save_hull;

	v1 = H2_G_VECTOR(H2_OFS_PARM0);
	v2 = H2_G_VECTOR(H2_OFS_PARM1);
	h2_nomonsters = H2_G_FLOAT(H2_OFS_PARM2);
	ent = H2_G_EDICT(H2_OFS_PARM3);

	save_hull = ent->v.hull;
	ent->v.hull = 0;
	trace = H2_SV_Move (v1, vec3_origin, vec3_origin, v2, h2_nomonsters, ent);
	ent->v.hull = save_hull;

	PR_SetTrace (&trace);
}

/*
=================
PF_tracearea

Used for use tracing and shot targeting
Traces are blocked by bbox and exact bsp entityes, and also slide box entities
if the tryents flag is set.

tracearea (vector1, vector2, mins, maxs, tryents)
=================
*/
static void PF_tracearea (void)
{
	float	*v1, *v2, *mins, *maxs;
	h2_trace_t	trace;
	int	h2_nomonsters;
	h2_edict_t	*ent;
	float	save_hull;

	v1 = H2_G_VECTOR(H2_OFS_PARM0);
	v2 = H2_G_VECTOR(H2_OFS_PARM1);
	mins = H2_G_VECTOR(H2_OFS_PARM2);
	maxs = H2_G_VECTOR(H2_OFS_PARM3);
	h2_nomonsters = H2_G_FLOAT(H2_OFS_PARM4);
	ent = H2_G_EDICT(H2_OFS_PARM5);

	save_hull = ent->v.hull;
	ent->v.hull = 0;
	trace = H2_SV_Move (v1, mins, maxs, v2, h2_nomonsters, ent);
	ent->v.hull = save_hull;

	PR_SetTrace (&trace);
}

const mleaf_t	*h2_checkleaf;	/* where he is who may be seen */

static int H2_PF_newcheckclient (int check)
{
	int		i;
	h2_edict_t	*ent;
	mleaf_t	*leaf;
	vec3_t	org;

/* cycle to the next one */

	if (check < 1)
		check = 1;
	if (check > SV_MAXCLIENTS)
		check = SV_MAXCLIENTS;

	if (check == SV_MAXCLIENTS)
		i = 1;
	else
		i = check + 1;

	for ( ;  ; i++)
	{
		if (i == SV_MAXCLIENTS+1)
			i = 1;

		ent = H2_EDICT_NUM(i);

		if (i == check)
			break;	/* didn't find anything else */

		if (ent->free)
			continue;
		if (ent->v.health <= 0)
			continue;
		if ((int)ent->v.flags & H2_FL_NOTARGET)
			continue;

	/* anything that is a client, or has a client as an enemy */
		break;
	}

/* get the PVS for the entity */
	VectorAdd (ent->v.origin, ent->v.view_ofs, org);
	leaf = Mod_PointInLeaf (h2_sv.worldmodel, org);
	h2_checkleaf = leaf;

	return i;
}

/*
=================
PF_checkclient

Returns a client (or object that has a client enemy) that would be a
valid target.

If there are more than one valid options, they are cycled each frame

If (self.origin + self.viewofs) is not in the PVS of the current target,
it is not returned at all.

name checkclient ()
=================
*/
#define	H2_MAX_CHECK	16
static int h2_c_invis, h2_c_notvis;
static void H2_PF_checkclient (void)
{
	h2_edict_t	*ent, *self;
	mleaf_t	*leaf;
	int		l;
	vec3_t	view;

/* find a new check if on a new frame */
	if (h2_sv.time - h2_sv.lastchecktime >= SV_CHECKCLTIME)
	{
		h2_sv.lastcheck = H2_PF_newcheckclient (h2_sv.lastcheck);
		h2_sv.lastchecktime = h2_sv.time;
	}

/* return check if it might be visible */
	ent = H2_EDICT_NUM(h2_sv.lastcheck);
	if (ent->free || ent->v.health <= 0)
	{
		H2_RETURN_EDICT(h2_sv.edicts);
		return;
	}

/* if current entity can't possibly see the check entity, return 0 */
	self = H2_PROG_TO_EDICT(*h2_sv_globals.self);
	VectorAdd (self->v.origin, self->v.view_ofs, view);
	leaf = Mod_PointInLeaf (h2_sv.worldmodel, view);
	l = (leaf - h2_sv.worldmodel->leafs) - 1;
	if (l < 0 || !h2_checkleaf || !Mod_TestLeafBit(Mod_LeafPVS(h2_sv.worldmodel, h2_checkleaf), l))
	{
		h2_c_notvis++;
		H2_RETURN_EDICT(h2_sv.edicts);
		return;
	}

/* might be able to see it */
	h2_c_invis++;
	H2_RETURN_EDICT(ent);
}

/*
=================
PF_stuffcmd

Sends text over to the client's execution buffer

stuffcmd (clientent, value)
=================
*/
static void H2_PF_stuffcmd (void)
{
	int		entnum;
	const char	*str;
	h2_client_t	*old;

	entnum = H2_G_EDICTNUM(H2_OFS_PARM0);
	if (entnum < 1 || entnum > SV_MAXCLIENTS)
		H2_PR_RunError ("Parm 0 not a client");
	str = H2_G_STRING(H2_OFS_PARM1);

	old = h2_host_client;
	h2_host_client = &h2_svs.clients[entnum-1];
	H2_ClientCommands ("%s", str);
	h2_host_client = old;
}

/*
=================
PF_localcmd

Sends text over to the client's execution buffer

localcmd (string)
=================
*/
static void H2_PF_localcmd (void)
{
	const char	*str;

	str = H2_G_STRING(H2_OFS_PARM0);
	Cbuf_AddText (str);
}

/*
=================
PF_cvar

float cvar (string)
=================
*/
static void H2_PF_cvar (void)
{
	const char	*str;

	str = H2_G_STRING(H2_OFS_PARM0);

	H2_G_FLOAT(H2_OFS_RETURN) = Cvar_VariableValue (str);
}

/*
=================
PF_cvar_set

float cvar (string)
=================
*/
static void H2_PF_cvar_set (void)
{
	const char	*var, *val;

	var = H2_G_STRING(H2_OFS_PARM0);
	val = H2_G_STRING(H2_OFS_PARM1);

	Cvar_Set (var, val);
}

/*
=================
PF_findradius

Returns a chain of entities that have origins within a spherical area

findradius (origin, radius)
=================
*/
static void H2_PF_findradius (void)
{
	h2_edict_t	*ent, *chain;
	float	rad;
	float	*org;
	int		i;

	chain = (h2_edict_t *)h2_sv.edicts;

	org = H2_G_VECTOR(H2_OFS_PARM0);
	rad = H2_G_FLOAT(H2_OFS_PARM1);
	rad *= rad;

	ent = H2_NEXT_EDICT(h2_sv.edicts);
	for (i = 1; i < h2_sv.num_edicts; i++, ent = H2_NEXT_EDICT(ent))
	{
		float d, lensq;
		if (ent->free)
			continue;
		if (ent->v.solid == H2_SOLID_NOT)
			continue;

		d = org[0] - (ent->v.origin[0] + (ent->v.mins[0] + ent->v.maxs[0]) * 0.5);
		lensq = d * d;
		if (lensq > rad)
			continue;
		d = org[1] - (ent->v.origin[1] + (ent->v.mins[1] + ent->v.maxs[1]) * 0.5);
		lensq += d * d;
		if (lensq > rad)
			continue;
		d = org[2] - (ent->v.origin[2] + (ent->v.mins[2] + ent->v.maxs[2]) * 0.5);
		lensq += d * d;
		if (lensq > rad)
			continue;

		ent->v.chain = H2_EDICT_TO_PROG(chain);
		chain = ent;
	}

	H2_RETURN_EDICT(chain);
}

/*
=========
PF_dprint
=========
*/
static void H2_PF_dprint (void)
{
	Con_DPrintf ("%s",H2_PF_VarString(0));
}

static void PF_dprintf (void)
{
	char temp[256];
	float	v;

	v = H2_G_FLOAT(H2_OFS_PARM1);

	if (v == (int)v)
		sprintf (temp, "%d",(int)v);
	else
		sprintf (temp, "%5.1f",v);

	Con_DPrintf (H2_G_STRING(H2_OFS_PARM0),temp);
}

static void PF_dprintv (void)
{
	char temp[256];

	sprintf (temp, "'%5.1f %5.1f %5.1f'", H2_G_VECTOR(H2_OFS_PARM1)[0], H2_G_VECTOR(H2_OFS_PARM1)[1], H2_G_VECTOR(H2_OFS_PARM1)[2]);

	Con_DPrintf (H2_G_STRING(H2_OFS_PARM0),temp);
}

static void H2_PF_ftos (void)
{
	float	v;
	char	*s;

	v = H2_G_FLOAT(H2_OFS_PARM0);
	s = PR_GetTempString();
	if (v == (int)v)
		sprintf (s, "%d",(int)v);
	else
		sprintf (s, "%5.1f",v);
	H2_G_INT(H2_OFS_RETURN) = H2_PR_SetEngineString(s);
}

static void H2_PF_fabs (void)
{
	float	v;
	v = H2_G_FLOAT(H2_OFS_PARM0);
	H2_G_FLOAT(H2_OFS_RETURN) = fabs(v);
}

static void H2_PF_vtos (void)
{
	char	*s;

	s = PR_GetTempString();
	sprintf (s, "'%5.1f %5.1f %5.1f'", H2_G_VECTOR(H2_OFS_PARM0)[0], H2_G_VECTOR(H2_OFS_PARM0)[1], H2_G_VECTOR(H2_OFS_PARM0)[2]);
	H2_G_INT(H2_OFS_RETURN) = H2_PR_SetEngineString(s);
}

static void H2_PF_Spawn (void)
{
	h2_edict_t	*ed;

	ed = H2_ED_Alloc();

	H2_RETURN_EDICT(ed);
}

static void PF_SpawnTemp (void)
{
	h2_edict_t	*ed;

	ed = H2_ED_Alloc_Temp();

	H2_RETURN_EDICT(ed);
}

static void H2_PF_Remove (void)
{
	h2_edict_t	*ed;
	int i;

	ed = H2_G_EDICT(H2_OFS_PARM0);
	if (ed == h2_sv.edicts)
	{
		Con_DPrintf("Tried to remove the world at %s in %s!\n",
				H2_PR_GetString(h2_pr_xfunction->s_name), H2_PR_GetString(h2_pr_xfunction->s_file));
		return;
	}

	i = H2_NUM_FOR_EDICT(ed);
	if (i <= SV_MAXCLIENTS)
	{
		Con_DPrintf("Tried to remove a client at %s in %s!\n",
				H2_PR_GetString(h2_pr_xfunction->s_name), H2_PR_GetString(h2_pr_xfunction->s_file));
		return;
	}
	H2_ED_Free (ed);
}

/* entity (entity start, .string field, string match) find = #5; */
static void H2_PF_Find (void)
{
	int		e;
	int		f;
	const char	*s, *t;
	h2_edict_t	*ed;

	e = H2_G_EDICTNUM(H2_OFS_PARM0);
	f = H2_G_INT(H2_OFS_PARM1);
	s = H2_G_STRING(H2_OFS_PARM2);
	if (!s)
		H2_PR_RunError ("%s: bad search string", __func__);

	for (e++ ; e < h2_sv.num_edicts ; e++)
	{
		ed = H2_EDICT_NUM(e);
		if (ed->free)
			continue;
		t = H2_E_STRING(ed,f);
		if (!t)
			continue;
		if (!strcmp(t,s))
		{
			H2_RETURN_EDICT(ed);
			return;
		}
	}

	H2_RETURN_EDICT(h2_sv.edicts);
}

static void H2_PR_CheckEmptyString (const char *s)
{
	if (s[0] <= ' ')
		H2_PR_RunError ("Bad string");
}

static void H2_PF_precache_file (void)
{	/* precache_file is only used to copy files with qcc, it does nothing */
	H2_G_INT(H2_OFS_RETURN) = H2_G_INT(H2_OFS_PARM0);
}

static void H2_PF_precache_sound (void)
{
	const char	*s;
	int		i;
	const int SV_MAXSOUNDS = (h2_sv_protocol == PROTOCOL_RAVEN_111) ?
					 MAX_SOUNDS_OLD : H2_MAX_SOUNDS;

	if (h2_sv.state != H2_ss_loading && !h2_ignore_precache)
		H2_PR_RunError ("%s: Precache can only be done in spawn functions", __func__);

	s = H2_G_STRING(H2_OFS_PARM0);
	H2_G_INT(H2_OFS_RETURN) = H2_G_INT(H2_OFS_PARM0);
	H2_PR_CheckEmptyString (s);

	for (i = 0; i < SV_MAXSOUNDS; i++)
	{
		if (!h2_sv.sound_precache[i])
		{
			h2_sv.sound_precache[i] = s;
			return;
		}
		if (!strcmp(h2_sv.sound_precache[i], s))
			return;
	}
	H2_PR_RunError ("%s: overflow", __func__);
}

static void PF_precache_sound2 (void)
{
	if (!(int)registered.value)
		return;

	H2_PF_precache_sound();
}

static void PF_precache_sound3 (void)
{
	if (!(int)registered.value && !(int)0)
		return;

	H2_PF_precache_sound();
}

static void PF_precache_sound4 (void)
{/* mission pack only */
	if (!(int)registered.value)
		return;

	H2_PF_precache_sound();
}

static void H2_PF_precache_model (void)
{
	const char	*s;
	int		i;

	if (h2_sv.state != H2_ss_loading && !h2_ignore_precache)
		H2_PR_RunError ("%s: Precache can only be done in spawn functions", __func__);

	s = H2_G_STRING(H2_OFS_PARM0);
	H2_G_INT(H2_OFS_RETURN) = H2_G_INT(H2_OFS_PARM0);
	H2_PR_CheckEmptyString (s);

	for (i = 0; i < H2_MAX_MODELS; i++)
	{
		if (!h2_sv.model_precache[i])
		{
			h2_sv.model_precache[i] = s;
			h2_sv.models[i] = Mod_ForName (s, true);
			return;
		}
		if (!strcmp(h2_sv.model_precache[i], s))
			return;	/* duplicate precache */
	}
	H2_PR_RunError ("%s: overflow", __func__);
}

static void PF_precache_model2 (void)
{
	if (!(int)registered.value)
		return;

	H2_PF_precache_model();
}

static void PF_precache_model3 (void)
{
	if (!(int)registered.value && !(int)0)
		return;

	H2_PF_precache_model();
}

static void PF_precache_model4 (void)
{
	if (!(int)registered.value)
		return;
	H2_PF_precache_model();
}

static void PF_precache_puzzle_model (void)
{
	int		i;
	const char	*s, *temp;

	if (h2_sv.state != H2_ss_loading && !h2_ignore_precache)
		H2_PR_RunError ("%s: Precache can only be done in spawn functions", __func__);

	s = H2_G_STRING(H2_OFS_PARM0);
	H2_G_INT(H2_OFS_RETURN) = H2_G_INT(H2_OFS_PARM0);

	H2_PR_CheckEmptyString (s);
	temp = va ("models/puzzle/%s.mdl", s);

	for (i = 0; i < H2_MAX_MODELS; i++)
	{
		if (!h2_sv.model_precache[i])
		{
			s = (const char *)H2_Strdup(temp);
			h2_sv.model_precache[i] = s;
			h2_sv.models[i] = Mod_ForName (s, true);
			return;
		}
		if (!strcmp(h2_sv.model_precache[i], temp))
			return;
	}
	H2_PR_RunError ("%s: overflow", __func__);
}

static void PF_coredump (void)
{
	H2_ED_PrintEdicts ();
}

static void H2_PF_traceon (void)
{
	h2_pr_trace = true;
}

static void H2_PF_traceoff (void)
{
	h2_pr_trace = false;
}

static void H2_PF_eprint (void)
{
	H2_ED_PrintNum (H2_G_EDICTNUM(H2_OFS_PARM0));
}

/*
===============
PF_walkmove

float(float yaw, float dist) walkmove
===============
*/
static void H2_PF_walkmove (void)
{
	h2_edict_t	*ent;
	float	yaw, dist;
	vec3_t	move;
	h2_dfunction_t	*oldf;
	int	oldself;
	qboolean set_trace;

	ent = H2_PROG_TO_EDICT(*h2_sv_globals.self);
	yaw = H2_G_FLOAT(H2_OFS_PARM0);
	dist = H2_G_FLOAT(H2_OFS_PARM1);
	set_trace = H2_G_FLOAT(H2_OFS_PARM2);

	if ( !( (int)ent->v.flags & (H2_FL_ONGROUND|H2_FL_FLY|H2_FL_SWIM) ) )
	{
		H2_G_FLOAT(H2_OFS_RETURN) = 0;
		return;
	}

	yaw = yaw * M_PI * 2 / 360;

	move[0] = cos(yaw) * dist;
	move[1] = sin(yaw) * dist;
	move[2] = 0;

/* save program state, because SV_movestep may call other progs */
	oldf = h2_pr_xfunction;
	oldself = *h2_sv_globals.self;

	H2_G_FLOAT(H2_OFS_RETURN) = H2_SV_movestep(ent, move, true, true, set_trace);

/* restore program state */
	h2_pr_xfunction = oldf;
	*h2_sv_globals.self = oldself;
}

/*
===============
PF_droptofloor

void() droptofloor
===============
*/
static void H2_PF_droptofloor (void)
{
	h2_edict_t		*ent;
	vec3_t		end;
	h2_trace_t		trace;

	ent = H2_PROG_TO_EDICT(*h2_sv_globals.self);

	VectorCopy (ent->v.origin, end);
	end[2] -= 256;

	trace = H2_SV_Move (ent->v.origin, ent->v.mins, ent->v.maxs, end, false, ent);

	if (trace.fraction == 1 || trace.allsolid)
		H2_G_FLOAT(H2_OFS_RETURN) = 0;
	else
	{
		VectorCopy (trace.endpos, ent->v.origin);
		H2_SV_LinkEdict (ent, false);
		ent->v.flags = (int)ent->v.flags | H2_FL_ONGROUND;
		ent->v.groundentity = H2_EDICT_TO_PROG(trace.ent);
		H2_G_FLOAT(H2_OFS_RETURN) = 1;
	}
}

/*
===============
PF_lightstyle

void(float style, string value) lightstyle
===============
*/
static void H2_PF_lightstyle (void)
{
	int		style;
	const char	*val;
	h2_client_t	*client;
	int	j;

	style = H2_G_FLOAT(H2_OFS_PARM0);
	val = H2_G_STRING(H2_OFS_PARM1);

/* bounds check to avoid clobbering sv struct */
	if (style < 0 || style >= H2_MAX_LIGHTSTYLES)
		Host_Error("%s: style = %d", __func__, style);

/* change the string in sv */
	h2_sv.lightstyles[style] = val;

/* send message to all clients on this server */
	if (h2_sv.state != H2_ss_active)
		return;

	for (j = 0, client = h2_svs.clients; j < SV_MAXCLIENTS; j++, client++)
	{
		if (SV_CL_OK(client))
		{
			H2_MSG_WriteChar (&SV_NETMSG(client), H2_svc_lightstyle);
			H2_MSG_WriteChar (&SV_NETMSG(client), style);
			H2_MSG_WriteString (&SV_NETMSG(client), val);
		}
	}
}

/* PF_lightstylevalue */

/* void lightstylevalue(float style); */

static void PF_lightstylevalue(void)
{
	const char *map;
	int style;

	style = H2_G_FLOAT(H2_OFS_PARM0);
	if (style < 0 || style >= H2_MAX_LIGHTSTYLES)
	{
		H2_G_FLOAT(H2_OFS_RETURN) = 0;
		return;
	}

	map = h2_sv.lightstyles[style];
	/* (as it is drawn; but one need not draw) */
	H2_G_FLOAT(H2_OFS_RETURN) = map && *map ? map[(int)(h2_sv.time * 10) % strlen(map)] - 'a' : 11;
}

/* PF_lightstylestatic */

/* void lightstylestatic(float style, float value); */

static const char *styleDefs[] =
{
	"a", "b", "c", "d", "e", "f", "g",
	"h", "i", "j", "k", "l", "m", "n",
	"o", "p", "q", "r", "s", "t", "u",
	"v", "w", "x", "y", "z"
};

static void PF_lightstylestatic(void)
{
	int	i, value, styleNumber;
	const char	*styleString;
	h2_client_t	*client;

	styleNumber = H2_G_FLOAT(H2_OFS_PARM0);
	value = H2_G_FLOAT(H2_OFS_PARM1);
	if (value < 0)
	{
		value = 0;
	}
	else if (value > 'z'-'a')
	{
		value = 'z'-'a';
	}
	styleString = styleDefs[value];

	/* Change the string in sv */
	h2_sv.lightstyles[styleNumber] = styleString;

	if (h2_sv.state != H2_ss_active)
		return;

	/* Send message to all clients on this server */
	for (i = 0, client = h2_svs.clients; i < SV_MAXCLIENTS; i++, client++)
	{
		if (SV_CL_OK(client))
		{
			H2_MSG_WriteChar(&SV_NETMSG(client), H2_svc_lightstyle);
			H2_MSG_WriteChar(&SV_NETMSG(client), styleNumber);
			H2_MSG_WriteString(&SV_NETMSG(client), styleString);
		}
	}
}

static void H2_PF_rint (void)
{
	float	f;

	f = H2_G_FLOAT(H2_OFS_PARM0);
	/* H2 version differs from H2W (and) Quake versions.
	 * Maybe a change done with mission pack?  (because
	 * H2W seem to have derived from H2 v1.11 code...) */
	H2_G_FLOAT(H2_OFS_RETURN) = (f > 0) ? (int)(f + 0.1) : (int)(f - 0.1);
}

static void H2_PF_floor (void)
{
	H2_G_FLOAT(H2_OFS_RETURN) = floor(H2_G_FLOAT(H2_OFS_PARM0));
}

static void H2_PF_ceil (void)
{
	H2_G_FLOAT(H2_OFS_RETURN) = ceil(H2_G_FLOAT(H2_OFS_PARM0));
}

/*
=============
PF_checkbottom
=============
*/
static void H2_PF_checkbottom (void)
{
	h2_edict_t	*ent;

	ent = H2_G_EDICT(H2_OFS_PARM0);

	H2_G_FLOAT(H2_OFS_RETURN) = H2_SV_CheckBottom (ent);
}

/*
=============
PF_pointcontents
=============
*/
static void H2_PF_pointcontents (void)
{
	float	*v;

	v = H2_G_VECTOR(H2_OFS_PARM0);

	H2_G_FLOAT(H2_OFS_RETURN) = H2_SV_PointContents (v);
}

/*
=============
PF_nextent

entity nextent(entity)
=============
*/
static void H2_PF_nextent (void)
{
	int		i;
	h2_edict_t	*ent;

	i = H2_G_EDICTNUM(H2_OFS_PARM0);
	while (1)
	{
		i++;
		if (i == h2_sv.num_edicts)
		{
			H2_RETURN_EDICT(h2_sv.edicts);
			return;
		}
		ent = H2_EDICT_NUM(i);
		if (!ent->free)
		{
			H2_RETURN_EDICT(ent);
			return;
		}
	}
}

/*
=============
PF_aim

Pick a vector for the player to shoot along
vector aim(entity, missilespeed)
=============
*/
cvar_t	h2_sv_aim = { "sv_aim", "0.93" };
static void H2_PF_aim (void)
{
	h2_edict_t	*ent, *check, *bestent;
	vec3_t	start, dir, end, bestdir,hold_org;
	int		i, j;
	h2_trace_t	tr;
	float	dist, bestdist;
	float	speed;
	float	*shot_org;
	float	save_hull;

	ent = H2_G_EDICT(H2_OFS_PARM0);
	shot_org = H2_G_VECTOR(H2_OFS_PARM1);
	speed = H2_G_FLOAT(H2_OFS_PARM2);
	(void) speed; /* variable set but not used */

/* VectorCopy (ent->v.origin, start); */
	VectorCopy (shot_org, start);
	start[2] += 20;

/* try sending a trace straight */
	VectorCopy (*h2_sv_globals.v_forward, dir);
	VectorMA (start, 2048, dir, end);

	save_hull = ent->v.hull;
	ent->v.hull = 0;
	tr = H2_SV_Move (start, vec3_origin, vec3_origin, end, false, ent);
	ent->v.hull = save_hull;

	if (tr.ent && tr.ent->v.takedamage == H2_DAMAGE_YES
		&& (!(int)teamplay.value || ent->v.team <= 0 || ent->v.team != tr.ent->v.team) )
	{
		VectorCopy (*h2_sv_globals.v_forward, H2_G_VECTOR(H2_OFS_RETURN));
		return;
	}

/* try all possible entities */
	VectorCopy (dir, bestdir);
	bestdist = h2_sv_aim.value;
	bestent = NULL;

	check = H2_NEXT_EDICT(h2_sv.edicts);
	for (i = 1; i < h2_sv.num_edicts; i++, check = H2_NEXT_EDICT(check) )
	{
		if (check->v.takedamage != H2_DAMAGE_YES)
			continue;
		if (check == ent)
			continue;
		if ((int)teamplay.value && ent->v.team > 0 && ent->v.team == check->v.team)
			continue;	/* don't aim at teammate */
		for (j = 0; j < 3; j++)
			end[j] = check->v.origin[j] + 0.5 * (check->v.mins[j] + check->v.maxs[j]);
		VectorSubtract (end, start, dir);
		VectorNormalize (dir);
		dist = DotProduct (dir, *h2_sv_globals.v_forward);
		if (dist < bestdist)
			continue;	/* to far to turn */
		save_hull = ent->v.hull;
		ent->v.hull = 0;
		tr = H2_SV_Move (start, vec3_origin, vec3_origin, end, false, ent);
		ent->v.hull = save_hull;
		if (tr.ent == check)
		{	/* can shoot at this one */
			bestdist = dist;
			bestent = check;
		}
	}

	if (bestent)
	{	/* Since all origins are at the base, move the point to the middle of the victim model */
		hold_org[0] =bestent->v.origin[0];
		hold_org[1] =bestent->v.origin[1];
		hold_org[2] =bestent->v.origin[2] + (0.5 * bestent->v.maxs[2]);

		VectorSubtract (hold_org,shot_org,dir);
		dist = DotProduct (dir, *h2_sv_globals.v_forward);
		VectorScale (*h2_sv_globals.v_forward, dist, end);
		end[2] = dir[2];
		VectorNormalize (end);
		VectorCopy (end, H2_G_VECTOR(H2_OFS_RETURN));
	}
	else
	{
		VectorCopy (bestdir, H2_G_VECTOR(H2_OFS_RETURN));
	}
}

/*
==============
PF_changeyaw

This was a major timewaster in progs, so it was converted to C
==============
*/
void H2_PF_changeyaw (void)
{
	h2_edict_t		*ent;
	float		ideal, current, move, speed;

	ent = H2_PROG_TO_EDICT(*h2_sv_globals.self);
	current = anglemod( ent->v.angles[1] );
	ideal = ent->v.ideal_yaw;
	speed = ent->v.yaw_speed;

	if (current == ideal)
	{
		H2_G_FLOAT(H2_OFS_RETURN) = 0;
		return;
	}
	move = ideal - current;

	if (ideal > current)
	{
		if (move >= 180)
			move = move - 360;
	}
	else
	{
		if (move <= -180)
			move = move + 360;
	}

	H2_G_FLOAT(H2_OFS_RETURN) = move;

	if (move > 0)
	{
		if (move > speed)
			move = speed;
	}
	else
	{
		if (move < -speed)
			move = -speed;
	}

	ent->v.angles[1] = anglemod (current + move);
}

/*
===============================================================================

MESSAGE WRITING

===============================================================================
*/

static sizebuf_t *H2_WriteDest (void)
{
	int		entnum;
	int		dest;
	h2_edict_t	*ent;

	dest = H2_G_FLOAT(H2_OFS_PARM0);
	switch (dest)
	{
	case H2_MSG_BROADCAST:
		return &h2_sv.datagram;

	case H2_MSG_ONE:
		ent = H2_PROG_TO_EDICT(*h2_sv_globals.msg_entity);
		entnum = H2_NUM_FOR_EDICT(ent);
		if (entnum < 1 || entnum > SV_MAXCLIENTS)
			H2_PR_RunError ("%s: not a client", __func__);
		return &SV_NETMSG(h2_svs.clients + (entnum - 1));

	case H2_MSG_ALL:
		return &h2_sv.reliable_datagram;

	case H2_MSG_INIT:
		return &h2_sv.signon;

	default:
		H2_PR_RunError ("%s: bad destination", __func__);
		break;
	}

	return NULL;
}

static void H2_PF_WriteByte (void)
{
	H2_MSG_WriteByte (H2_WriteDest(), H2_G_FLOAT(H2_OFS_PARM1));
}

static void H2_PF_WriteChar (void)
{
	H2_MSG_WriteChar (H2_WriteDest(), H2_G_FLOAT(H2_OFS_PARM1));
}

static void H2_PF_WriteShort (void)
{
	H2_MSG_WriteShort (H2_WriteDest(), H2_G_FLOAT(H2_OFS_PARM1));
}

static void H2_PF_WriteLong (void)
{
	H2_MSG_WriteLong (H2_WriteDest(), H2_G_FLOAT(H2_OFS_PARM1));
}

static void H2_PF_WriteAngle (void)
{
	H2_MSG_WriteAngle (H2_WriteDest(), H2_G_FLOAT(H2_OFS_PARM1));
}

static void H2_PF_WriteCoord (void)
{
	H2_MSG_WriteCoord (H2_WriteDest(), H2_G_FLOAT(H2_OFS_PARM1));
}

static void H2_PF_WriteString (void)
{
	H2_MSG_WriteString (H2_WriteDest(), H2_G_STRING(H2_OFS_PARM1));
}

static void H2_PF_WriteEntity (void)
{
	H2_MSG_WriteShort (H2_WriteDest(), H2_G_EDICTNUM(H2_OFS_PARM1));
}

static void H2_PF_makestatic (void)
{
	h2_edict_t	*ent;
	int		i;

	ent = H2_G_EDICT(H2_OFS_PARM0);

	H2_MSG_WriteByte (&h2_sv.signon,H2_svc_spawnstatic);

	H2_MSG_WriteShort(&h2_sv.signon, H2_SV_ModelIndex(H2_PR_GetString(ent->v.model)));

	H2_MSG_WriteByte (&h2_sv.signon, ent->v.frame);
	H2_MSG_WriteByte (&h2_sv.signon, ent->v.colormap);
	H2_MSG_WriteByte (&h2_sv.signon, ent->v.skin);
	H2_MSG_WriteByte (&h2_sv.signon, (int)(ent->v.scale*100.0)&255);
	H2_MSG_WriteByte (&h2_sv.signon, ent->v.drawflags);
	H2_MSG_WriteByte (&h2_sv.signon, (int)(ent->v.abslight*255.0)&255);

	for (i = 0; i < 3; i++)
	{
		H2_MSG_WriteCoord(&h2_sv.signon, ent->v.origin[i]);
		H2_MSG_WriteAngle(&h2_sv.signon, ent->v.angles[i]);
	}

/* throw the entity away now */
	H2_ED_Free (ent);
}

/*
==============
PF_setspawnparms
==============
*/
static void H2_PF_setspawnparms (void)
{
	h2_edict_t	*ent;
	int		i;
	h2_client_t	*client;

	ent = H2_G_EDICT(H2_OFS_PARM0);
	i = H2_NUM_FOR_EDICT(ent);
	if (i < 1 || i > SV_MAXCLIENTS)
		H2_PR_RunError ("Entity is not a client");

	/* copy spawn parms out of the client_t */
	client = h2_svs.clients + (i-1);

	for (i = 0; i < H2_NUM_SPAWN_PARMS; i++)
		h2_sv_globals.parm[i] = client->spawn_parms[i];
}

/*
==============
PF_changelevel
==============
*/
static void H2_PF_changelevel (void)
{
	const char	*s1, *s2;

	if (h2_svs.changelevel_issued)
		return;
	h2_svs.changelevel_issued = true;

	s1 = H2_G_STRING(H2_OFS_PARM0);
	s2 = H2_G_STRING(H2_OFS_PARM1);

	if ((int)*h2_sv_globals.serverflags & (SFL_NEW_UNIT | SFL_NEW_EPISODE))
		Cbuf_AddText (va("changelevel %s %s\n",s1, s2));
	else
		Cbuf_AddText (va("changelevel2 %s %s\n",s1, s2));
}

static void PF_sqrt (void)
{
	H2_G_FLOAT(H2_OFS_RETURN) = sqrt(H2_G_FLOAT(H2_OFS_PARM0));
}

static void H2_PF_Fixme (void)
{
	H2_PR_RunError ("unimplemented builtin");
}

static void PF_plaque_draw (void)
{
	int idx = (int) H2_G_FLOAT(H2_OFS_PARM1);

	/* 0 means "clear the plaquemessage", hence
	 * the check for idx < 0 and NOT for idx < 1 */
	if (idx < 0 || idx > h2_host_string_count)
	{
		H2_PR_RunError ("%s: unexpected index %d (host_string_count: %d)",
					__func__, idx, h2_host_string_count);
	}

	H2_MSG_WriteByte (H2_WriteDest(), svc_plaque);
	H2_MSG_WriteShort (H2_WriteDest(), idx);
}

static void PF_rain_go (void)
{
	float	*min_org, *max_org, *e_size;
	float	*dir;
	vec3_t	org;
	int	color, count, x_dir, y_dir;

	min_org = H2_G_VECTOR (H2_OFS_PARM0);
	max_org = H2_G_VECTOR (H2_OFS_PARM1);
	e_size  = H2_G_VECTOR (H2_OFS_PARM2);
	dir	= H2_G_VECTOR (H2_OFS_PARM3);
	color	= H2_G_FLOAT (H2_OFS_PARM4);
	count	= H2_G_FLOAT (H2_OFS_PARM5);

	org[0] = min_org[0];
	org[1] = min_org[1];
	org[2] = max_org[2];

	x_dir = dir[0];
	y_dir = dir[1];

	H2_MSG_WriteByte (&h2_sv.datagram, svc_raineffect);
	H2_MSG_WriteCoord (&h2_sv.datagram, org[0]);
	H2_MSG_WriteCoord (&h2_sv.datagram, org[1]);
	H2_MSG_WriteCoord (&h2_sv.datagram, org[2]);
	H2_MSG_WriteCoord (&h2_sv.datagram, e_size[0]);
	H2_MSG_WriteCoord (&h2_sv.datagram, e_size[1]);
	H2_MSG_WriteCoord (&h2_sv.datagram, e_size[2]);
	H2_MSG_WriteAngle (&h2_sv.datagram, x_dir);
	H2_MSG_WriteAngle (&h2_sv.datagram, y_dir);
	H2_MSG_WriteShort (&h2_sv.datagram, color);
	H2_MSG_WriteShort (&h2_sv.datagram, count);
}

static void PF_particleexplosion (void)
{
	float *org;
	int color, radius, counter;

	org = H2_G_VECTOR(H2_OFS_PARM0);
	color = H2_G_FLOAT(H2_OFS_PARM1);
	radius = H2_G_FLOAT(H2_OFS_PARM2);
	counter = H2_G_FLOAT(H2_OFS_PARM3);

	H2_MSG_WriteByte(&h2_sv.datagram, svc_particle_explosion);
	H2_MSG_WriteCoord(&h2_sv.datagram, org[0]);
	H2_MSG_WriteCoord(&h2_sv.datagram, org[1]);
	H2_MSG_WriteCoord(&h2_sv.datagram, org[2]);
	H2_MSG_WriteShort(&h2_sv.datagram, color);
	H2_MSG_WriteShort(&h2_sv.datagram, radius);
	H2_MSG_WriteShort(&h2_sv.datagram, counter);
}

static void PF_movestep (void)
{
	vec3_t v;
	h2_edict_t	*ent;
	h2_dfunction_t	*oldf;
	int	oldself;
	qboolean set_trace;

	ent = H2_PROG_TO_EDICT(*h2_sv_globals.self);

	v[0] = H2_G_FLOAT(H2_OFS_PARM0);
	v[1] = H2_G_FLOAT(H2_OFS_PARM1);
	v[2] = H2_G_FLOAT(H2_OFS_PARM2);
	set_trace = H2_G_FLOAT(H2_OFS_PARM3);

/* save program state, because SV_movestep may call other progs */
	oldf = h2_pr_xfunction;
	oldself = *h2_sv_globals.self;

	H2_G_INT(H2_OFS_RETURN) = H2_SV_movestep (ent, v, false, true, set_trace);

/* restore program state */
	h2_pr_xfunction = oldf;
	*h2_sv_globals.self = oldself;
}

static void PF_Cos (void)
{
	float angle;

	angle = H2_G_FLOAT(H2_OFS_PARM0);

	angle = angle * M_PI * 2 / 360;

	H2_G_FLOAT(H2_OFS_RETURN) = cos(angle);
}

static void PF_Sin (void)
{
	float angle;

	angle = H2_G_FLOAT(H2_OFS_PARM0);

	angle = angle * M_PI * 2 / 360;

	H2_G_FLOAT(H2_OFS_RETURN) = sin(angle);
}

static void PF_AdvanceFrame (void)
{
	h2_edict_t *ent;
	float start, end, result;

	ent = H2_PROG_TO_EDICT(*h2_sv_globals.self);
	start = H2_G_FLOAT(H2_OFS_PARM0);
	end = H2_G_FLOAT(H2_OFS_PARM1);

	/* H2 and H2W versions differ from each other: Maybe
	 * a change done with mission pack? (Because the H2W
	 * code seem to have derived from H2 v1.11 code...) */
	if (ent->v.frame < start || ent->v.frame > end)
	{ /* Didn't start in the range */
		ent->v.frame = start;
		result = 0;
	}
	else if (ent->v.frame == end)
	{  /* Wrapping */
		ent->v.frame = start;
		result = 1;
	}
	else
	{  /* Regular Advance */
		ent->v.frame++;
		if (ent->v.frame == end)
			result = 2;
		else
			result = 0;
	}

	H2_G_FLOAT(H2_OFS_RETURN) = result;
}

static void PF_RewindFrame (void)
{
	h2_edict_t *ent;
	float start, end, result;

	ent = H2_PROG_TO_EDICT(*h2_sv_globals.self);
	start = H2_G_FLOAT(H2_OFS_PARM0);
	end = H2_G_FLOAT(H2_OFS_PARM1);

	if (ent->v.frame > start || ent->v.frame < end)
	{ /* Didn't start in the range */
		ent->v.frame = start;
		result = 0;
	}
	else if (ent->v.frame == end)
	{  /* Wrapping */
		ent->v.frame = start;
		result = 1;
	}
	else
	{  /* Regular Advance */
		ent->v.frame--;
		if (ent->v.frame == end)
			result = 2;
		else
			result = 0;
	}

	H2_G_FLOAT(H2_OFS_RETURN) = result;
}

#define WF_NORMAL_ADVANCE	0
#define WF_CYCLE_STARTED	1
#define WF_CYCLE_WRAPPED	2
#define WF_LAST_FRAME		3

static void PF_advanceweaponframe (void)
{
	h2_edict_t *ent;
	float startframe, endframe;
	float state;

	ent = H2_PROG_TO_EDICT(*h2_sv_globals.self);
	startframe = H2_G_FLOAT(H2_OFS_PARM0);
	endframe = H2_G_FLOAT(H2_OFS_PARM1);

	if ( (endframe > startframe && (ent->v.weaponframe > endframe || ent->v.weaponframe < startframe)) ||
		(endframe < startframe && (ent->v.weaponframe < endframe || ent->v.weaponframe > startframe)) )
	{
		ent->v.weaponframe=startframe;
		state = WF_CYCLE_STARTED;
	}
	else if (ent->v.weaponframe==endframe)
	{
		ent->v.weaponframe=startframe;
		state = WF_CYCLE_WRAPPED;
	}
	else
	{
		if (startframe > endframe)
			ent->v.weaponframe = ent->v.weaponframe - 1;
		else if (startframe < endframe)
			ent->v.weaponframe = ent->v.weaponframe + 1;

		if (ent->v.weaponframe==endframe)
			state = WF_LAST_FRAME;
		else
			state = WF_NORMAL_ADVANCE;
	}

	H2_G_FLOAT(H2_OFS_RETURN) = state;
}

static void PF_setclass (void)
{
	float		newclass;
	int			entnum;
	h2_edict_t	*e;
	h2_client_t	*client, *old;

	entnum = H2_G_EDICTNUM(H2_OFS_PARM0);
	e = H2_G_EDICT(H2_OFS_PARM0);
	newclass = H2_G_FLOAT(H2_OFS_PARM1);

	if (entnum < 1 || entnum > SV_MAXCLIENTS)
	{
		Con_Printf ("tried to change class of a non-client\n");
		return;
	}

	client = &h2_svs.clients[entnum-1];

	old = h2_host_client;
	h2_host_client = client;
	H2_ClientCommands ("playerclass %i\n", (int)newclass);
	h2_host_client = old;

	/* These will get set again after the message has filtered its way */
	/* but it wouldn't take affect right away */
	e->v.playerclass = newclass;
	client->playerclass = newclass;
}

static void PF_starteffect (void)
{
	H2_SV_ParseEffect(&h2_sv.reliable_datagram);
}

static void PF_endeffect (void)
{
	int idx;

	idx = H2_G_FLOAT(H2_OFS_PARM0);
	idx = H2_G_FLOAT(H2_OFS_PARM1);

	if (!h2_sv.Effects[idx].type)
		return;

	h2_sv.Effects[idx].type = 0;
	H2_MSG_WriteByte (&h2_sv.reliable_datagram, svc_end_effect);
	H2_MSG_WriteByte (&h2_sv.reliable_datagram, idx);
}

static void PF_concatv(void)
{
	float *in,*range;
	vec3_t result;

	in = H2_G_VECTOR(H2_OFS_PARM0);
	range = H2_G_VECTOR(H2_OFS_PARM1);

	VectorCopy (in, result);
	if (result[0] < -range[0])
		result[0] = -range[0];
	if (result[0] > range[0])
		result[0] = range[0];
	if (result[1] < -range[1])
		result[1] = -range[1];
	if (result[1] > range[1])
		result[1] = range[1];
	if (result[2] < -range[2])
		result[2] = -range[2];
	if (result[2] > range[2])
		result[2] = range[2];

	VectorCopy (result, H2_G_VECTOR(H2_OFS_RETURN));
}

static void PF_GetString(void)
{
	int idx = (int) H2_G_FLOAT(H2_OFS_PARM0);

	if (idx < 1 || idx > h2_host_string_count)
	{
		H2_PR_RunError ("%s: unexpected index %d (host_string_count: %d)",
					__func__, idx, h2_host_string_count);
	}

	H2_G_INT(H2_OFS_RETURN) = H2_PR_SetEngineString(H2_GetString(idx - 1));
}

static void PF_v_factor(void)
/* returns (v_right * factor_x) + (v_forward * factor_y) + (v_up * factor_z) */
{
	float *range;
	vec3_t result;

	range = H2_G_VECTOR(H2_OFS_PARM0);

	result[0] = ((*h2_sv_globals.v_right)[0] * range[0]) +
		    ((*h2_sv_globals.v_forward)[0] * range[1]) +
		    ((*h2_sv_globals.v_up)[0] * range[2]);

	result[1] = ((*h2_sv_globals.v_right)[1] * range[0]) +
		    ((*h2_sv_globals.v_forward)[1] * range[1]) +
		    ((*h2_sv_globals.v_up)[1] * range[2]);

	result[2] = ((*h2_sv_globals.v_right)[2] * range[0]) +
		    ((*h2_sv_globals.v_forward)[2] * range[1]) +
		    ((*h2_sv_globals.v_up)[2] * range[2]);

	VectorCopy (result, H2_G_VECTOR(H2_OFS_RETURN));
}

static void PF_v_factorrange(void)
/* returns (v_right * factor_x) + (v_forward * factor_y) + (v_up * factor_z) */
{
	float num, *minv, *maxv;
	vec3_t result, r2;

	minv = H2_G_VECTOR(H2_OFS_PARM0);
	maxv = H2_G_VECTOR(H2_OFS_PARM1);

	num = Q_rand() * (1.0 / 0x7fffffff);
	result[0] = ((maxv[0] - minv[0]) * num) + minv[0];
	num = Q_rand() * (1.0 / 0x7fffffff);
	result[1] = ((maxv[1] - minv[1]) * num) + minv[1];
	num = Q_rand() * (1.0 / 0x7fffffff);
	result[2] = ((maxv[2] - minv[2]) * num) + minv[2];

	r2[0] = ((*h2_sv_globals.v_right)[0] * result[0]) +
		((*h2_sv_globals.v_forward)[0] * result[1]) +
		((*h2_sv_globals.v_up)[0] * result[2]);

	r2[1] = ((*h2_sv_globals.v_right)[1] * result[0]) +
		((*h2_sv_globals.v_forward)[1] * result[1]) +
		((*h2_sv_globals.v_up)[1] * result[2]);

	r2[2] = ((*h2_sv_globals.v_right)[2] * result[0]) +
		((*h2_sv_globals.v_forward)[2] * result[1]) +
		((*h2_sv_globals.v_up)[2] * result[2]);

	VectorCopy (r2, H2_G_VECTOR(H2_OFS_RETURN));
}

static void PF_matchAngleToSlope(void)
{
	h2_edict_t	*actor;
	vec3_t v_forward, old_forward, old_right, new_angles2 = { 0, 0, 0 };
	float pitch, mod, dot;

	/* OFS_PARM0 is used by PF_vectoangles below */
	actor = H2_G_EDICT(H2_OFS_PARM1);

	AngleVectors(actor->v.angles, old_forward, old_right, *h2_sv_globals.v_up);

	H2_PF_vectoangles();

	pitch = H2_G_FLOAT(H2_OFS_RETURN) - 90;

	new_angles2[1] = H2_G_FLOAT(H2_OFS_RETURN+1);

	AngleVectors(new_angles2, v_forward, *h2_sv_globals.v_right, *h2_sv_globals.v_up);

	mod = DotProduct(v_forward, old_right);

	if (mod < 0)
		mod = 1;
	else
		mod = -1;

	dot = DotProduct(v_forward, old_forward);

	actor->v.angles[0] = dot * pitch;
	actor->v.angles[2] = (1-fabs(dot)) * pitch * mod;
}

static void PF_updateInfoPlaque (void)
{
/* update the objectives in the mission pack :
 * see trigger_objective() and objective_use()  */
	unsigned int check;
	unsigned int idx, mode;
	unsigned int *use;

	idx = H2_G_FLOAT(H2_OFS_PARM0);
	mode = H2_G_FLOAT(H2_OFS_PARM1);

	/* index to infolist.txt must be >= 0 && < 64 */
	if (idx < 32)
	{
		use = &h2_info_mask;
		check = 1U << idx;
	}
	else if (idx < 64)
	{
		use = &h2_info_mask2;
		idx -= 32U;
		check = 1U << idx;
	}
	else
	{
		H2_PR_RunError ("%s: bad objective index %u", __func__, idx);
		return;
	}

	if ( ((mode & 1 /* FORCE_ON */) &&  (*use & check)) ||
	     ((mode & 2 /* FORCE_OFF */) && !(*use & check)) )
		;
	else
	{
		*use ^= check;
	}
}

static void PF_doWhiteFlash(void)
{
	/* buddha.hc::buddha_die() */
	H2_MSG_WriteByte (&h2_sv.reliable_datagram, H2_svc_stufftext);
	H2_MSG_WriteString (&h2_sv.reliable_datagram, "wf\n");
}

static h2_builtin_t h2_pr_builtin[] =
{
	H2_PF_Fixme,

	H2_PF_makevectors,		/* void(entity e) makevectors		= #1 */
	H2_PF_setorigin,		/* void(entity e, vector o) setorigin	= #2 */
	H2_PF_setmodel,		/* void(entity e, string m) setmodel	= #3 */
	H2_PF_setsize,		/* void(entity e, vector min, vector max) setsize	= #4 */
	PF_lightstylestatic,	/* 5 */

	H2_PF_break,		/* void() break				= #6 */
	H2_PF_random,		/* float() random			= #7 */
	H2_PF_sound,		/* void(entity e, float chan, string samp) sound	= #8 */
	H2_PF_normalize,		/* vector(vector v) normalize		= #9 */
	H2_PF_error,		/* void(string e) error			= #10 */
	H2_PF_objerror,		/* void(string e) objerror		= #11 */
	H2_PF_vlen,		/* float(vector v) vlen			= #12 */
	H2_PF_vectoyaw,		/* float(vector v) vectoyaw		= #13 */
	H2_PF_Spawn,		/* entity() spawn			= #14 */
	H2_PF_Remove,		/* void(entity e) remove		= #15 */
	H2_PF_traceline,		/* float(vector v1, vector v2, float tryents) traceline	= #16 */
	H2_PF_checkclient,		/* entity() clientlist			= #17 */
	H2_PF_Find,		/* entity(entity start, .string fld, string match) find	= #18 */
	H2_PF_precache_sound,	/* void(string s) precache_sound	= #19 */
	H2_PF_precache_model,	/* void(string s) precache_model	= #20 */
	H2_PF_stuffcmd,		/* void(entity client, string s)stuffcmd	= #21 */
	H2_PF_findradius,		/* entity(vector org, float rad) findradius	= #22 */
	H2_PF_bprint,		/* void(string s) bprint		= #23 */
	H2_PF_sprint,		/* void(entity client, string s) sprint	= #24 */
	H2_PF_dprint,		/* void(string s) dprint		= #25 */
	H2_PF_ftos,		/* void(string s) ftos			= #26 */
	H2_PF_vtos,		/* void(string s) vtos			= #27 */
	PF_coredump,		/* PF_coredump	= #28 */
	H2_PF_traceon,		/* PF_traceon	= #29 */
	H2_PF_traceoff,		/* PF_traceoff	= #30 */
	H2_PF_eprint,		/* void(entity e) debug print an entire entity	= #31 */
	H2_PF_walkmove,		/* float(float yaw, float dist) walkmove	= #32 */
	PF_tracearea,		/* float(vector v1, vector v2, vector mins, vector maxs, */
				/* float tryents) traceline	= #33 */
	H2_PF_droptofloor,		/* PF_droptofloor = #34 */
	H2_PF_lightstyle,		/* 35 */
	H2_PF_rint,		/* 36 */
	H2_PF_floor,		/* 37 */
	H2_PF_ceil,		/* 38 */
	H2_PF_Fixme,
	H2_PF_checkbottom,		/* 40 */
	H2_PF_pointcontents,	/* 41 */
	PF_particle2,
	H2_PF_fabs,		/* 43 */
	H2_PF_aim,			/* 44 */
	H2_PF_cvar,		/* 45 */
	H2_PF_localcmd,		/* 46 */
	H2_PF_nextent,		/* 47 */
	H2_PF_particle,		/* 48 */
	H2_PF_changeyaw,		/* 49 */
	PF_vhlen,		/* float(vector v) vhlen		= #50 */
	H2_PF_vectoangles,		/* 51 */

	H2_PF_WriteByte,		/* 52 */
	H2_PF_WriteChar,		/* 53 */
	H2_PF_WriteShort,		/* 54 */
	H2_PF_WriteLong,		/* 55 */
	H2_PF_WriteCoord,		/* 56 */
	H2_PF_WriteAngle,		/* 57 */
	H2_PF_WriteString,		/* 58 */
	H2_PF_WriteEntity,		/* 59 */

/* PF_FindPath,		// 60 */
	PF_dprintf,		/* void(string s1, string s2) dprint	= #60 */
	PF_Cos,			/* 61 */
	PF_Sin,			/* 62 */
	PF_AdvanceFrame,	/* 63 */
	PF_dprintv,		/* void(string s1, string s2) dprint	= #64 */
	PF_RewindFrame,		/* 65 */
	PF_setclass,

	H2_SV_MoveToGoal,
	H2_PF_precache_file,
	H2_PF_makestatic,

	H2_PF_changelevel,

	PF_lightstylevalue,	/* 71 */

	H2_PF_cvar_set,
	H2_PF_centerprint,

	H2_PF_ambientsound,

	PF_precache_model2,
	PF_precache_sound2,	/* precache_sound2 is different only for qcc */
	H2_PF_precache_file,

	H2_PF_setspawnparms,
	PF_plaque_draw,
	PF_rain_go,		/* 80 */
	PF_particleexplosion,	/* 81 */
	PF_movestep,
	PF_advanceweaponframe,
	PF_sqrt,

	PF_particle3,		/* 85 */
	PF_particle4,		/* 86 */
	PF_setpuzzlemodel,	/* 87 */

	PF_starteffect,		/* 88 */
	PF_endeffect,		/* 89 */

	PF_precache_puzzle_model,	/* 90 */
	PF_concatv,		/* 91 */
	PF_GetString,		/* 92 */
	PF_SpawnTemp,		/* 93 */
	PF_v_factor,		/* 94 */
	PF_v_factorrange,	/* 95 */

	PF_precache_sound3,	/* 96 */
	PF_precache_model3,	/* 97 */
	H2_PF_precache_file,	/* 98 */
	PF_matchAngleToSlope,	/* 99 */
	PF_updateInfoPlaque,	/* 100 */

	PF_precache_sound4,	/* 101 */
	PF_precache_model4,	/* 102 */
	H2_PF_precache_file,	/* 103 */

	PF_doWhiteFlash,	/* 104 */
	PF_UpdateSoundPos,	/* 105 */
	PF_StopSound,		/* 106 */

	H2_PF_Fixme,
	H2_PF_Fixme,
	H2_PF_Fixme,
	H2_PF_Fixme,
	H2_PF_Fixme,
	H2_PF_Fixme,
	H2_PF_Fixme,

};

const h2_builtin_t *h2_pr_builtins = h2_pr_builtin;
const int h2_pr_numbuiltins = H2_COUNT(h2_pr_builtin);

/* ----------------------------------------------------------------------
 * Save states
 * ------------------------------------------------------------------- */

int
H2_TempStringIndex(const char *s)
{
    if (s < h2_pr_string_temp[0]
	|| s >= h2_pr_string_temp[0] + sizeof(h2_pr_string_temp))
	return -1;
    return (int)((s - h2_pr_string_temp[0]) / STRINGTEMP_LENGTH);
}

const char *
H2_TempString(int i)
{
    return h2_pr_string_temp[i];
}

void
H2_PF_State(state_t *st)
{
    int i, len, index = pr_string_tempindex;
    int leaf = h2_checkleaf ? (int)(h2_checkleaf - h2_sv.worldmodel->leafs) : -1;

    State_Range(st, &index, 0, 255);
    pr_string_tempindex = (byte)index;
    State_Range(st, &leaf, -1, h2_sv.worldmodel->numleafs);
    h2_checkleaf = leaf < 0 ? NULL : &h2_sv.worldmodel->leafs[leaf];
    for (i = 0; i < STRINGTEMP_BUFFERS; i++) {
	len = (int)strlen(h2_pr_string_temp[i]);
	State_Range(st, &len, 0, STRINGTEMP_LENGTH - 1);
	if (len)
	    State_Bytes(st, h2_pr_string_temp[i], len);
	h2_pr_string_temp[i][len] = 0;
    }
}

/* (forget.h) */
void H2_BuiltinForget(void)
{
   FORGET(h2_checkleaf);
}
