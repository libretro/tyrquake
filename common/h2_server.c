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
/* h2_server.c -- Hexen II's server
 *
 * Out of Hammer of Thyrion (uHexen2), for this core.
 */

#include "forget.h"
#include "h2_local.h"
#include "savestate.h"


static char	h2_localmodels[H2_MAX_MODELS][8];	/* inline model names for precache */

static	cvar_t	sv_sound_distance	= { "sv_sound_distance", "800" };
						/* doesn't seem functional, but the hcode calls it */

static	cvar_t	sv_update_player	= { "sv_update_player", "1" };
static	cvar_t	sv_update_monsters	= { "sv_update_monsters", "1" };
static	cvar_t	sv_update_missiles	= { "sv_update_missiles", "1" };
static	cvar_t	sv_update_misc		= { "sv_update_misc", "1" };

cvar_t	h2_sv_ce_scale		= { "sv_ce_scale", "0" };
cvar_t	h2_sv_ce_max_size		= { "sv_ce_max_size", "0" };

extern	cvar_t	h2_sv_maxvelocity;
extern	cvar_t	sv_gravity;
extern	cvar_t	h2_sv_nostep;
extern	cvar_t	h2_sv_friction;
extern	cvar_t	h2_sv_edgefriction;
extern	cvar_t	h2_sv_stopspeed;
extern	cvar_t	h2_sv_maxspeed;
extern	cvar_t	h2_sv_accelerate;
extern	cvar_t	h2_sv_altnoclip;
extern	cvar_t	h2_sv_idealpitchscale;
extern	cvar_t	h2_sv_idealrollscale;
extern	cvar_t	h2_sv_aim;
extern	cvar_t	h2_sv_walkpitch;
extern	cvar_t	h2_sv_flypitch;

int		h2_sv_protocol = PROTOCOL_RAVEN_112;	/* protocol version to use */
int		h2_sv_kingofhill;		/* mission pack, king of the hill. */

extern float	scr_centertime_off;


/*
===============
SV_Init
===============
*/
void H2_SV_Init (void)
{
	int		i;

	H2_Cvar (&h2_sv_maxvelocity);
	H2_Cvar (&h2_sv_friction);
	H2_Cvar (&h2_sv_edgefriction);
	H2_Cvar (&h2_sv_stopspeed);
	H2_Cvar (&h2_sv_maxspeed);
	H2_Cvar (&h2_sv_accelerate);
	H2_Cvar (&h2_sv_altnoclip);
	H2_Cvar (&h2_sv_idealpitchscale);
	H2_Cvar (&h2_sv_idealrollscale);
	H2_Cvar (&h2_sv_aim);
	H2_Cvar (&h2_sv_nostep);
	H2_Cvar (&h2_sv_walkpitch);
	H2_Cvar (&h2_sv_flypitch);
	H2_Cvar (&sv_sound_distance);
	H2_Cvar (&sv_update_player);
	H2_Cvar (&sv_update_monsters);
	H2_Cvar (&sv_update_missiles);
	H2_Cvar (&sv_update_misc);
	H2_Cvar (&h2_sv_ce_scale);
	H2_Cvar (&h2_sv_ce_max_size);

	for (i = 0; i < H2_MAX_MODELS; i++)
		sprintf (h2_localmodels[i], "*%i", i);

	/* initialize King of Hill to world */
	h2_sv_kingofhill = 0;
}

/*
=============================================================================

EVENT MESSAGES

=============================================================================
*/

/*
==================
SV_StartParticle

Make sure the event gets sent to all clients
==================
*/
void H2_SV_StartParticle (vec3_t org, vec3_t dir, int color, int count)
{
	int		i, v;

	if (h2_sv.datagram.cursize > H2_MAX_DATAGRAM-16)
		return;
	H2_MSG_WriteByte (&h2_sv.datagram, H2_svc_particle);
	H2_MSG_WriteCoord (&h2_sv.datagram, org[0]);
	H2_MSG_WriteCoord (&h2_sv.datagram, org[1]);
	H2_MSG_WriteCoord (&h2_sv.datagram, org[2]);
	for (i = 0; i < 3; i++)
	{
		v = dir[i] * 16;
		if (v > 127)
			v = 127;
		else if (v < -128)
			v = -128;
		H2_MSG_WriteChar (&h2_sv.datagram, v);
	}
	H2_MSG_WriteByte (&h2_sv.datagram, count);
	H2_MSG_WriteByte (&h2_sv.datagram, color);
}

/*
==================
SV_StartParticle2

Make sure the event gets sent to all clients
==================
*/
void H2_SV_StartParticle2 (vec3_t org, vec3_t dmin, vec3_t dmax, int color, int effect, int count)
{
	if (h2_sv.datagram.cursize > H2_MAX_DATAGRAM-36)
		return;
	H2_MSG_WriteByte (&h2_sv.datagram, svc_particle2);
	H2_MSG_WriteCoord (&h2_sv.datagram, org[0]);
	H2_MSG_WriteCoord (&h2_sv.datagram, org[1]);
	H2_MSG_WriteCoord (&h2_sv.datagram, org[2]);
	H2_MSG_WriteFloat (&h2_sv.datagram, dmin[0]);
	H2_MSG_WriteFloat (&h2_sv.datagram, dmin[1]);
	H2_MSG_WriteFloat (&h2_sv.datagram, dmin[2]);
	H2_MSG_WriteFloat (&h2_sv.datagram, dmax[0]);
	H2_MSG_WriteFloat (&h2_sv.datagram, dmax[1]);
	H2_MSG_WriteFloat (&h2_sv.datagram, dmax[2]);

	H2_MSG_WriteShort (&h2_sv.datagram, color);
	H2_MSG_WriteByte (&h2_sv.datagram, count);
	H2_MSG_WriteByte (&h2_sv.datagram, effect);
}

/*
==================
SV_StartParticle3

Make sure the event gets sent to all clients
==================
*/
void H2_SV_StartParticle3 (vec3_t org, vec3_t box, int color, int effect, int count)
{
	if (h2_sv.datagram.cursize > H2_MAX_DATAGRAM-15)
		return;
	H2_MSG_WriteByte (&h2_sv.datagram, svc_particle3);
	H2_MSG_WriteCoord (&h2_sv.datagram, org[0]);
	H2_MSG_WriteCoord (&h2_sv.datagram, org[1]);
	H2_MSG_WriteCoord (&h2_sv.datagram, org[2]);
	H2_MSG_WriteByte (&h2_sv.datagram, box[0]);
	H2_MSG_WriteByte (&h2_sv.datagram, box[1]);
	H2_MSG_WriteByte (&h2_sv.datagram, box[2]);

	H2_MSG_WriteShort (&h2_sv.datagram, color);
	H2_MSG_WriteByte (&h2_sv.datagram, count);
	H2_MSG_WriteByte (&h2_sv.datagram, effect);
}

/*
==================
SV_StartParticle4

Make sure the event gets sent to all clients
==================
*/
void H2_SV_StartParticle4 (vec3_t org, float radius, int color, int effect, int count)
{
	if (h2_sv.datagram.cursize > H2_MAX_DATAGRAM-13)
		return;
	H2_MSG_WriteByte (&h2_sv.datagram, svc_particle4);
	H2_MSG_WriteCoord (&h2_sv.datagram, org[0]);
	H2_MSG_WriteCoord (&h2_sv.datagram, org[1]);
	H2_MSG_WriteCoord (&h2_sv.datagram, org[2]);
	H2_MSG_WriteByte (&h2_sv.datagram, radius);

	H2_MSG_WriteShort (&h2_sv.datagram, color);
	H2_MSG_WriteByte (&h2_sv.datagram, count);
	H2_MSG_WriteByte (&h2_sv.datagram, effect);
}

/*
==================
SV_StopSound
==================
*/
void H2_SV_StopSound (h2_edict_t *entity, int channel)
{
	int			ent;

	if (h2_sv.datagram.cursize > H2_MAX_DATAGRAM-4)
		return;

	ent = H2_NUM_FOR_EDICT(entity);
	channel = (ent<<3) | channel;

	H2_MSG_WriteByte (&h2_sv.datagram, H2_svc_stopsound);
	H2_MSG_WriteShort (&h2_sv.datagram, channel);
}

/*
==================
SV_UpdateSoundPos
==================
*/
void H2_SV_UpdateSoundPos (h2_edict_t *entity, int channel)
{
	int			ent;
	int			i;

	if (h2_sv.datagram.cursize > H2_MAX_DATAGRAM-4)
		return;

	ent = H2_NUM_FOR_EDICT(entity);
	channel = (ent<<3) | channel;

	H2_MSG_WriteByte (&h2_sv.datagram, svc_sound_update_pos);
	H2_MSG_WriteShort (&h2_sv.datagram, channel);
	for (i = 0; i < 3; i++)
		H2_MSG_WriteCoord (&h2_sv.datagram, entity->v.origin[i] + 0.5*(entity->v.mins[i]+entity->v.maxs[i]));
}

/*
==================
SV_StartSound

Each entity can have eight independant sound sources, like voice,
weapon, feet, etc.

Channel 0 is an auto-allocate channel, the others override anything
already running on that entity/channel pair.

An attenuation of 0 will play full volume everywhere in the level.
Larger attenuations will drop off.  (max 4 attenuation)
==================
*/
void H2_SV_StartSound (h2_edict_t *entity, int channel, const char *sample, int volume, float attenuation)
{
	int			sound_num, ent;
	int			i, field_mask;

	if (strcasecmp(sample,"misc/null.wav") == 0)
	{
		H2_SV_StopSound(entity,channel);
		return;
	}

	if (volume < 0 || volume > 255)
		Host_Error ("%s: volume = %i", __func__, volume);

	if (attenuation < 0 || attenuation > 4)
		Host_Error ("%s: attenuation = %f", __func__, attenuation);

	if (channel < 0 || channel > 7)
		Host_Error ("%s: channel = %i", __func__, channel);

	if (h2_sv.datagram.cursize > H2_MAX_DATAGRAM-16)
		return;

/* find precache number for sound */
	for (sound_num = 1; sound_num < H2_MAX_SOUNDS && h2_sv.sound_precache[sound_num]; sound_num++)
	{
		if (!strcmp(sample, h2_sv.sound_precache[sound_num]))
			break;
	}

	if (sound_num == H2_MAX_SOUNDS || !h2_sv.sound_precache[sound_num])
	{
		Con_Printf ("%s: %s not precached\n", __func__, sample);
		return;
	}

	ent = H2_NUM_FOR_EDICT(entity);

	channel = (ent<<3) | channel;

	field_mask = 0;
	if (volume != H2_DEFAULT_SOUND_PACKET_VOLUME)
		field_mask |= H2_SND_VOLUME;
	if (attenuation != H2_DEFAULT_SOUND_PACKET_ATTENUATION)
		field_mask |= H2_SND_ATTENUATION;
	if (sound_num >= MAX_SOUNDS_OLD)
	{
		if (h2_sv_protocol == PROTOCOL_RAVEN_111)
		{
			Con_DPrintf("%s: protocol 18 violation: %s sound_num == %i >= %i\n",
					__func__, sample, sound_num, MAX_SOUNDS_OLD);
			return;
		}
		field_mask |= SND_OVERFLOW;
		sound_num -= MAX_SOUNDS_OLD;
	}

/* directed messages go only to the entity the are targeted on */
	H2_MSG_WriteByte (&h2_sv.datagram, H2_svc_sound);
	H2_MSG_WriteByte (&h2_sv.datagram, field_mask);
	if (field_mask & H2_SND_VOLUME)
		H2_MSG_WriteByte (&h2_sv.datagram, volume);
	if (field_mask & H2_SND_ATTENUATION)
		H2_MSG_WriteByte (&h2_sv.datagram, attenuation*64);
	H2_MSG_WriteShort (&h2_sv.datagram, channel);
	H2_MSG_WriteByte (&h2_sv.datagram, sound_num);
	for (i = 0; i < 3; i++)
		H2_MSG_WriteCoord (&h2_sv.datagram, entity->v.origin[i] + 0.5*(entity->v.mins[i]+entity->v.maxs[i]));
}

/*
==============================================================================

CLIENT SPAWNING

==============================================================================
*/


/*
=====================
The player comes to the level
=====================
*/
void H2_SV_ConnectClient (qboolean keep)
{
	h2_client_t	*client = h2_svs.clients;
	float		spawn_parms[H2_NUM_SPAWN_PARMS];

	memcpy (spawn_parms, client->spawn_parms, sizeof(spawn_parms));
	memset (client, 0, sizeof(*client));
	if (keep)
		memcpy (client->spawn_parms, spawn_parms, sizeof(spawn_parms));
	client->active = true;
	client->edict = H2_EDICT_NUM(1);
	strlcpy (client->name, cl_name.string, sizeof(client->name));
	H2_Buffer (&client->message, client->msgbuf, sizeof(client->msgbuf));
	client->message.allowoverflow = true;
	H2_Buffer (&client->datagram, client->datagram_buf, sizeof(client->datagram_buf));
}


/*
===============================================================================

FRAME UPDATES

===============================================================================
*/

/*
==================
SV_ClearDatagram

==================
*/
void H2_SV_ClearDatagram (void)
{
	SZ_Clear (&h2_sv.datagram);
}




#define CLIENT_FRAME_INIT	255
#define CLIENT_FRAME_RESET	254


/*
=============
SV_CleanupEnts

=============
*/
void H2_SV_CleanupEnts (void)
{
	int		e;
	h2_edict_t	*ent;

	ent = H2_NEXT_EDICT(h2_sv.edicts);
	for (e = 1; e < h2_sv.num_edicts; e++, ent = H2_NEXT_EDICT(ent))
	{
		ent->v.effects = (int)ent->v.effects & ~EF_MUZZLEFLASH;
	}
}





/*
=======================
What the client is told beside what it sees in the edicts
=======================
*/
void H2_SV_SendClientMessages (void)
{
	h2_edict_t	*ent = h2_svs.clients->edict;
	sizebuf_t	*msg = &h2_svs.clients->message;
	const h2_edict_t	*other;
	int		i;

	h2_host_client = h2_svs.clients;
	if (!h2_host_client->active || !h2_host_client->spawned)
		return;
	if (msg->overflowed)
	{
		Con_DPrintf ("Hexen II: more was said than fits\n");
		SZ_Clear (msg);
		msg->overflowed = false;
	}
	if (ent->v.dmg_take || ent->v.dmg_save)
	{
		other = H2_PROG_TO_EDICT(ent->v.dmg_inflictor);
		H2_MSG_WriteByte (msg, H2_svc_damage);
		H2_MSG_WriteByte (msg, (int)ent->v.dmg_save);
		H2_MSG_WriteByte (msg, (int)ent->v.dmg_take);
		for (i = 0; i < 3; i++)
			H2_MSG_WriteCoord (msg, other->v.origin[i] + 0.5f * (other->v.mins[i] + other->v.maxs[i]));
		ent->v.dmg_take = 0;
		ent->v.dmg_save = 0;
	}
	H2_SV_SetIdealPitch ();
	if (ent->v.fixangle)
	{
		H2_MSG_WriteByte (msg, H2_svc_setangle);
		for (i = 0; i < 3; i++)
			H2_MSG_WriteAngle (msg, ent->v.angles[i]);
		ent->v.fixangle = 0;
	}
}

/*
==============================================================================

SERVER SPAWNING

==============================================================================
*/

/*
================
SV_ModelIndex

================
*/
int H2_SV_ModelIndex (const char *name)
{
	int		i;

	if (!name || !name[0])
		return 0;

	for (i = 0; i < H2_MAX_MODELS && h2_sv.model_precache[i]; i++)
	{
		if (!strcmp(h2_sv.model_precache[i], name))
			return i;
	}

	if (i == H2_MAX_MODELS || !h2_sv.model_precache[i])
	{
		Con_Printf("%s: model %s not precached\n", __func__, name);
		return 0;
	}

	return i;
}



/*
================
SV_GetLevelname

Return the full levelname
================
*/
const char *H2_SV_GetLevelname (void)
{
	int idx = (int)h2_sv.edicts->v.message;
	if (idx > 0 && idx <= h2_host_string_count)
		return H2_GetString(idx - 1);

/*	return "";*/
/* Use netname on map if there is one, so they don't have to edit strings.txt */
	return H2_PR_GetString(h2_sv.edicts->v.netname);
}


/*
================
SV_SpawnServer

This is called at the start of each level
================
*/
void H2_SV_SpawnServer (const char *server, const char *startspot)
{
	static char	dummy[8] = { 0,0,0,0,0,0,0,0 };
	h2_edict_t		*ent;
	int			i;
	const unsigned		seed = Q_RandState();

	/* let's not have any servers with no name */
	if (hostname.string[0] == 0)
		Cvar_Set ("hostname", "UNNAMED");
	scr_centertime_off = 0;

	Con_DPrintf ("%s: %s\n", __func__, server);
	Audio_Rest();
	if (h2_svs.changelevel_issued)
	{
		H2_SaveGamestate(true);
	}

	SZ_Clear (&h2_svs.clients->message);

/* if this is GL version, we need to tell D_FlushCaches() whether to flush
   OGL textures depending on mapname change. */

/* make cvars consistant */

	if ((int)coop.value)
		Cvar_Set ("deathmatch", "0");

	h2_current_skill = (int)skill.value;
	if (h2_current_skill < 0)
		h2_current_skill = 0;
	if (h2_current_skill > 4)
		h2_current_skill = 4;

	Cvar_SetValue ("skill", h2_current_skill);

/* set up the new server */

	/* memset (&sv, 0, sizeof(sv)); */
	H2_ClearMemory ();
	h2_sv.seed = seed;

	strlcpy (h2_sv.name, server, sizeof(h2_sv.name));
	if (startspot)
		strlcpy(h2_sv.startspot, startspot, sizeof(h2_sv.startspot));

/* load progs to get entity field count */
	H2_PR_LoadProgs ();
	H2_LoadStrings();

/* allocate server memory */
	/* Host_ClearMemory() called above already cleared the whole sv structure */
	h2_sv.edicts = (h2_edict_t *) H2_HunkAlloc (H2_MAX_EDICTS*h2_pr_edict_size, "edicts");

	H2_Buffer (&h2_sv.datagram, h2_sv.datagram_buf, sizeof(h2_sv.datagram_buf));
	H2_Buffer (&h2_sv.reliable_datagram, h2_sv.reliable_datagram_buf, sizeof(h2_sv.reliable_datagram_buf));
	H2_Buffer (&h2_sv.signon, h2_sv.signon_buf, sizeof(h2_sv.signon_buf));

/* leave slots at start for clients only */
	h2_sv.num_edicts = h2_svs.maxclients + 1 + (int)h2_max_temp_edicts.value;
	for (i = 0; i < h2_svs.maxclients; i++)
	{
		ent = H2_EDICT_NUM(i+1);
		h2_svs.clients[i].edict = ent;
	}

	for (i = 0; i < (int)h2_max_temp_edicts.value; i++)
	{
		ent = H2_EDICT_NUM(i + h2_svs.maxclients + 1);
		H2_ED_ClearEdict(ent);

		ent->free = true;
		ent->freetime = -999;
	}

	h2_sv.state = H2_ss_loading;
	h2_sv.paused = false;

	h2_sv.time = 1.0;

	strlcpy (h2_sv.name, server, sizeof(h2_sv.name));
	snprintf (h2_sv.modelname, sizeof(h2_sv.modelname), "maps/%s.bsp", server);

	h2_sv.worldmodel = Mod_ForName (h2_sv.modelname, false);
	if (!h2_sv.worldmodel)
	{
		Con_Printf ("Couldn't spawn server %s\n", h2_sv.modelname);
		h2_sv.active = false;
		return;
	}
	h2_sv.models[1] = h2_sv.worldmodel;

/* clear world interaction links */

	H2_SV_ClearWorld ();

	h2_sv.sound_precache[0] = dummy;
	h2_sv.model_precache[0] = dummy;
	h2_sv.model_precache[1] = h2_sv.modelname;
	for (i = 1; i < h2_sv.worldmodel->numsubmodels; i++)
	{
		h2_sv.model_precache[1+i] = h2_localmodels[i];
		h2_sv.models[i+1] = Mod_ForName (h2_localmodels[i], false);
	}

/* load the rest of the entities */

	ent = H2_EDICT_NUM(0);
	memset (&ent->v, 0, h2_progs->entityfields * 4);
	ent->free = false;
	ent->v.model = H2_PR_SetEngineString(h2_sv.worldmodel->name);
	ent->v.modelindex = 1;		/* world model */
	ent->v.solid = H2_SOLID_BSP;
	ent->v.movetype = H2_MOVETYPE_PUSH;

	if ((int)coop.value)
		*h2_sv_globals.coop = coop.value;
	else
		*h2_sv_globals.deathmatch = deathmatch.value;
	if (h2_sv_globals.randomclass)
		*h2_sv_globals.randomclass = h2_randomclass.value;
	*h2_sv_globals.mapname = H2_PR_SetEngineString(h2_sv.name);
	*h2_sv_globals.startspot = H2_PR_SetEngineString(h2_sv.startspot);
	/* serverflags are for cross level information (sigils) */
	*h2_sv_globals.serverflags = h2_svs.serverflags;

	/* (what uHexen2's people put right in a level lies beside it) */
	{
		char	entities[MAX_QPATH + 16];
		const char	*text;
		snprintf (entities, sizeof(entities), "maps/%s.ent", h2_sv.name);
		text = COM_FileExists(entities) ? (const char *)COM_LoadHunkFile(entities) : NULL;
		H2_ED_LoadFromFile (text ? text : h2_sv.worldmodel->entities);
	}

	h2_sv.active = true;

/* all setup is completed, any further precache statements are errors */
	h2_sv.state = H2_ss_active;

/* run two frames to allow everything to settle */
	host_frametime = 0.1;
	H2_SV_Physics ();
	H2_SV_Physics ();



	h2_svs.changelevel_issued = false;		/* now safe to issue another */

	Con_DPrintf ("Server spawned.\n");

}

/* HEADER FILES ------------------------------------------------------------ */

/* MACROS ------------------------------------------------------------------ */

/* TYPES ------------------------------------------------------------------- */

#define MAX_EFFECT_ENTITIES		256

/* EXTERNAL FUNCTION PROTOTYPES -------------------------------------------- */

/* PUBLIC FUNCTION PROTOTYPES ---------------------------------------------- */

/* PRIVATE FUNCTION PROTOTYPES --------------------------------------------- */

/* EXTERNAL DATA DECLARATIONS ---------------------------------------------- */

extern cvar_t	h2_sv_ce_scale;
extern cvar_t	h2_sv_ce_max_size;

/* PUBLIC DATA DEFINITIONS ------------------------------------------------- */

/* PRIVATE DATA DEFINITIONS ------------------------------------------------ */

/* CODE -------------------------------------------------------------------- */

static void SV_ClearEffects (void)
{
	memset(h2_sv.Effects, 0, sizeof(h2_sv.Effects));
}

/* All changes need to be in SV_SendEffect(), SV_ParseEffect(), */
/* SV_SaveEffects(), SV_LoadEffects(), CL_ParseEffect() */
static void SV_SendEffect (sizebuf_t *sb, int idx)
{
	qboolean	DoTest;
	vec3_t		TestO1, Diff;
	float		Size, TestDistance;
	int		i, count;

	if (sb == &h2_sv.reliable_datagram && h2_sv_ce_scale.value > 0)
		DoTest = true;
	else
		DoTest = false;

	VectorClear(TestO1);
	TestDistance = 0;

	switch (h2_sv.Effects[idx].type)
	{
	case CE_RAIN:
	case CE_SNOW:
		DoTest = false;
		break;

	case CE_FOUNTAIN:
		DoTest = false;
		break;

	case CE_QUAKE:
		VectorCopy(h2_sv.Effects[idx].ef.Quake.origin, TestO1);
		TestDistance = 700;
		break;

	case CE_WHITE_SMOKE:
	case CE_GREEN_SMOKE:
	case CE_GREY_SMOKE:
	case CE_RED_SMOKE:
	case CE_SLOW_WHITE_SMOKE:
	case CE_TELESMK1:
	case CE_TELESMK2:
	case CE_GHOST:
	case CE_REDCLOUD:
	case CE_FLAMESTREAM:
	case CE_ACID_MUZZFL:
	case CE_FLAMEWALL:
	case CE_FLAMEWALL2:
	case CE_ONFIRE:
		VectorCopy(h2_sv.Effects[idx].ef.Smoke.origin, TestO1);
		TestDistance = 250;
		break;

	case CE_SM_WHITE_FLASH:
	case CE_YELLOWRED_FLASH:
	case CE_BLUESPARK:
	case CE_YELLOWSPARK:
	case CE_SM_CIRCLE_EXP:
	case CE_BG_CIRCLE_EXP:
	case CE_SM_EXPLOSION:
	case CE_LG_EXPLOSION:
	case CE_FLOOR_EXPLOSION:
	case CE_BLUE_EXPLOSION:
	case CE_REDSPARK:
	case CE_GREENSPARK:
	case CE_ICEHIT:
	case CE_MEDUSA_HIT:
	case CE_MEZZO_REFLECT:
	case CE_FLOOR_EXPLOSION2:
	case CE_XBOW_EXPLOSION:
	case CE_NEW_EXPLOSION:
	case CE_MAGIC_MISSILE_EXPLOSION:
	case CE_BONE_EXPLOSION:
	case CE_BLDRN_EXPL:
	case CE_ACID_HIT:
	case CE_LBALL_EXPL:
	case CE_FIREWALL_SMALL:
	case CE_FIREWALL_MEDIUM:
	case CE_FIREWALL_LARGE:
	case CE_ACID_SPLAT:
	case CE_ACID_EXPL:
	case CE_FBOOM:
	case CE_BRN_BOUNCE:
	case CE_LSHOCK:
	case CE_BOMB:
	case CE_FLOOR_EXPLOSION3:
		VectorCopy(h2_sv.Effects[idx].ef.Smoke.origin, TestO1);
		TestDistance = 250;
		break;

	case CE_WHITE_FLASH:
	case CE_BLUE_FLASH:
	case CE_SM_BLUE_FLASH:
	case CE_RED_FLASH:
		VectorCopy(h2_sv.Effects[idx].ef.Smoke.origin, TestO1);
		TestDistance = 250;
		break;

	case CE_RIDER_DEATH:
		DoTest = false;
		break;

	case CE_GRAVITYWELL:
		DoTest = false;
		break;

	case CE_TELEPORTERPUFFS:
		VectorCopy(h2_sv.Effects[idx].ef.Teleporter.origin, TestO1);
		TestDistance = 350;
		break;

	case CE_TELEPORTERBODY:
		VectorCopy(h2_sv.Effects[idx].ef.Teleporter.origin, TestO1);
		TestDistance = 350;
		break;

	case CE_BONESHARD:
	case CE_BONESHRAPNEL:
		VectorCopy(h2_sv.Effects[idx].ef.Missile.origin, TestO1);
		TestDistance = 600;
		break;

	case CE_CHUNK:
		VectorCopy(h2_sv.Effects[idx].ef.Chunk.origin, TestO1);
		TestDistance = 600;
		break;

	default:
		H2_PR_RunError ("%s: bad type", __func__);
		break;
	}

	if (!DoTest)
		count = 1;
	else
	{
		count = h2_svs.maxclients;
		TestDistance = (float)TestDistance * h2_sv_ce_scale.value;
		TestDistance *= TestDistance;
	}

	for (i = 0 ; i < count ; i++)
	{
		if (DoTest)
		{
			if (h2_svs.clients[i].active)
			{
				sb = &h2_svs.clients[i].datagram;
				VectorSubtract(h2_svs.clients[i].edict->v.origin, TestO1, Diff);
				Size = (Diff[0]*Diff[0]) + (Diff[1]*Diff[1]) + (Diff[2]*Diff[2]);

				if (Size > TestDistance)
					continue;

				if (h2_sv_ce_max_size.value > 0 && sb->cursize > h2_sv_ce_max_size.value)
					continue;
			}
			else
				continue;
		}

		H2_MSG_WriteByte (sb, svc_start_effect);
		H2_MSG_WriteByte (sb, idx);
		H2_MSG_WriteByte (sb, h2_sv.Effects[idx].type);

		switch (h2_sv.Effects[idx].type)
		{
		case CE_RAIN:
			H2_MSG_WriteCoord(sb, h2_sv.Effects[idx].ef.Rain.min_org[0]);
			H2_MSG_WriteCoord(sb, h2_sv.Effects[idx].ef.Rain.min_org[1]);
			H2_MSG_WriteCoord(sb, h2_sv.Effects[idx].ef.Rain.min_org[2]);
			H2_MSG_WriteCoord(sb, h2_sv.Effects[idx].ef.Rain.max_org[0]);
			H2_MSG_WriteCoord(sb, h2_sv.Effects[idx].ef.Rain.max_org[1]);
			H2_MSG_WriteCoord(sb, h2_sv.Effects[idx].ef.Rain.max_org[2]);
			H2_MSG_WriteCoord(sb, h2_sv.Effects[idx].ef.Rain.e_size[0]);
			H2_MSG_WriteCoord(sb, h2_sv.Effects[idx].ef.Rain.e_size[1]);
			H2_MSG_WriteCoord(sb, h2_sv.Effects[idx].ef.Rain.e_size[2]);
			H2_MSG_WriteCoord(sb, h2_sv.Effects[idx].ef.Rain.dir[0]);
			H2_MSG_WriteCoord(sb, h2_sv.Effects[idx].ef.Rain.dir[1]);
			H2_MSG_WriteCoord(sb, h2_sv.Effects[idx].ef.Rain.dir[2]);
			H2_MSG_WriteShort(sb, h2_sv.Effects[idx].ef.Rain.color);
			H2_MSG_WriteShort(sb, h2_sv.Effects[idx].ef.Rain.count);
			H2_MSG_WriteFloat(sb, h2_sv.Effects[idx].ef.Rain.wait);
			break;

		case CE_SNOW:
			H2_MSG_WriteCoord(sb, h2_sv.Effects[idx].ef.Rain.min_org[0]);
			H2_MSG_WriteCoord(sb, h2_sv.Effects[idx].ef.Rain.min_org[1]);
			H2_MSG_WriteCoord(sb, h2_sv.Effects[idx].ef.Rain.min_org[2]);
			H2_MSG_WriteCoord(sb, h2_sv.Effects[idx].ef.Rain.max_org[0]);
			H2_MSG_WriteCoord(sb, h2_sv.Effects[idx].ef.Rain.max_org[1]);
			H2_MSG_WriteCoord(sb, h2_sv.Effects[idx].ef.Rain.max_org[2]);
			H2_MSG_WriteByte(sb, h2_sv.Effects[idx].ef.Rain.flags);
			H2_MSG_WriteCoord(sb, h2_sv.Effects[idx].ef.Rain.dir[0]);
			H2_MSG_WriteCoord(sb, h2_sv.Effects[idx].ef.Rain.dir[1]);
			H2_MSG_WriteCoord(sb, h2_sv.Effects[idx].ef.Rain.dir[2]);
			H2_MSG_WriteByte(sb, h2_sv.Effects[idx].ef.Rain.count);
			/* MSG_WriteShort(sb, sv.Effects[idx].ef.Rain.veer); */
			break;

		case CE_FOUNTAIN:
			H2_MSG_WriteCoord(sb, h2_sv.Effects[idx].ef.Fountain.pos[0]);
			H2_MSG_WriteCoord(sb, h2_sv.Effects[idx].ef.Fountain.pos[1]);
			H2_MSG_WriteCoord(sb, h2_sv.Effects[idx].ef.Fountain.pos[2]);
			H2_MSG_WriteAngle(sb, h2_sv.Effects[idx].ef.Fountain.angle[0]);
			H2_MSG_WriteAngle(sb, h2_sv.Effects[idx].ef.Fountain.angle[1]);
			H2_MSG_WriteAngle(sb, h2_sv.Effects[idx].ef.Fountain.angle[2]);
			H2_MSG_WriteCoord(sb, h2_sv.Effects[idx].ef.Fountain.movedir[0]);
			H2_MSG_WriteCoord(sb, h2_sv.Effects[idx].ef.Fountain.movedir[1]);
			H2_MSG_WriteCoord(sb, h2_sv.Effects[idx].ef.Fountain.movedir[2]);
			H2_MSG_WriteShort(sb, h2_sv.Effects[idx].ef.Fountain.color);
			H2_MSG_WriteByte(sb, h2_sv.Effects[idx].ef.Fountain.cnt);
			break;

		case CE_QUAKE:
			H2_MSG_WriteCoord(sb, h2_sv.Effects[idx].ef.Quake.origin[0]);
			H2_MSG_WriteCoord(sb, h2_sv.Effects[idx].ef.Quake.origin[1]);
			H2_MSG_WriteCoord(sb, h2_sv.Effects[idx].ef.Quake.origin[2]);
			H2_MSG_WriteFloat(sb, h2_sv.Effects[idx].ef.Quake.radius);
			break;

		case CE_WHITE_SMOKE:
		case CE_GREEN_SMOKE:
		case CE_GREY_SMOKE:
		case CE_RED_SMOKE:
		case CE_SLOW_WHITE_SMOKE:
		case CE_TELESMK1:
		case CE_TELESMK2:
		case CE_GHOST:
		case CE_REDCLOUD:
		case CE_FLAMESTREAM:
		case CE_ACID_MUZZFL:
		case CE_FLAMEWALL:
		case CE_FLAMEWALL2:
		case CE_ONFIRE:
			H2_MSG_WriteCoord(sb, h2_sv.Effects[idx].ef.Smoke.origin[0]);
			H2_MSG_WriteCoord(sb, h2_sv.Effects[idx].ef.Smoke.origin[1]);
			H2_MSG_WriteCoord(sb, h2_sv.Effects[idx].ef.Smoke.origin[2]);
			H2_MSG_WriteFloat(sb, h2_sv.Effects[idx].ef.Smoke.velocity[0]);
			H2_MSG_WriteFloat(sb, h2_sv.Effects[idx].ef.Smoke.velocity[1]);
			H2_MSG_WriteFloat(sb, h2_sv.Effects[idx].ef.Smoke.velocity[2]);
			H2_MSG_WriteFloat(sb, h2_sv.Effects[idx].ef.Smoke.framelength);
			/* smoke frame is a mission pack thing only. */
			if (h2_sv_protocol > PROTOCOL_RAVEN_111)
				H2_MSG_WriteFloat(sb, h2_sv.Effects[idx].ef.Smoke.frame);
			break;

		case CE_SM_WHITE_FLASH:
		case CE_YELLOWRED_FLASH:
		case CE_BLUESPARK:
		case CE_YELLOWSPARK:
		case CE_SM_CIRCLE_EXP:
		case CE_BG_CIRCLE_EXP:
		case CE_SM_EXPLOSION:
		case CE_LG_EXPLOSION:
		case CE_FLOOR_EXPLOSION:
		case CE_FLOOR_EXPLOSION3:
		case CE_BLUE_EXPLOSION:
		case CE_REDSPARK:
		case CE_GREENSPARK:
		case CE_ICEHIT:
		case CE_MEDUSA_HIT:
		case CE_MEZZO_REFLECT:
		case CE_FLOOR_EXPLOSION2:
		case CE_XBOW_EXPLOSION:
		case CE_NEW_EXPLOSION:
		case CE_MAGIC_MISSILE_EXPLOSION:
		case CE_BONE_EXPLOSION:
		case CE_BLDRN_EXPL:
		case CE_ACID_HIT:
		case CE_ACID_SPLAT:
		case CE_ACID_EXPL:
		case CE_LBALL_EXPL:
		case CE_FIREWALL_SMALL:
		case CE_FIREWALL_MEDIUM:
		case CE_FIREWALL_LARGE:
		case CE_FBOOM:
		case CE_BOMB:
		case CE_BRN_BOUNCE:
		case CE_LSHOCK:
			H2_MSG_WriteCoord(sb, h2_sv.Effects[idx].ef.Smoke.origin[0]);
			H2_MSG_WriteCoord(sb, h2_sv.Effects[idx].ef.Smoke.origin[1]);
			H2_MSG_WriteCoord(sb, h2_sv.Effects[idx].ef.Smoke.origin[2]);
			break;

		case CE_WHITE_FLASH:
		case CE_BLUE_FLASH:
		case CE_SM_BLUE_FLASH:
		case CE_RED_FLASH:
			H2_MSG_WriteCoord(sb, h2_sv.Effects[idx].ef.Smoke.origin[0]);
			H2_MSG_WriteCoord(sb, h2_sv.Effects[idx].ef.Smoke.origin[1]);
			H2_MSG_WriteCoord(sb, h2_sv.Effects[idx].ef.Smoke.origin[2]);
			break;

		case CE_RIDER_DEATH:
			H2_MSG_WriteCoord(sb, h2_sv.Effects[idx].ef.RD.origin[0]);
			H2_MSG_WriteCoord(sb, h2_sv.Effects[idx].ef.RD.origin[1]);
			H2_MSG_WriteCoord(sb, h2_sv.Effects[idx].ef.RD.origin[2]);
			break;

		case CE_TELEPORTERPUFFS:
			H2_MSG_WriteCoord(sb, h2_sv.Effects[idx].ef.Teleporter.origin[0]);
			H2_MSG_WriteCoord(sb, h2_sv.Effects[idx].ef.Teleporter.origin[1]);
			H2_MSG_WriteCoord(sb, h2_sv.Effects[idx].ef.Teleporter.origin[2]);
			break;

		case CE_TELEPORTERBODY:
			H2_MSG_WriteCoord(sb, h2_sv.Effects[idx].ef.Teleporter.origin[0]);
			H2_MSG_WriteCoord(sb, h2_sv.Effects[idx].ef.Teleporter.origin[1]);
			H2_MSG_WriteCoord(sb, h2_sv.Effects[idx].ef.Teleporter.origin[2]);
			H2_MSG_WriteFloat(sb, h2_sv.Effects[idx].ef.Teleporter.velocity[0][0]);
			H2_MSG_WriteFloat(sb, h2_sv.Effects[idx].ef.Teleporter.velocity[0][1]);
			H2_MSG_WriteFloat(sb, h2_sv.Effects[idx].ef.Teleporter.velocity[0][2]);
			H2_MSG_WriteFloat(sb, h2_sv.Effects[idx].ef.Teleporter.skinnum);
			break;

		case CE_BONESHARD:
		case CE_BONESHRAPNEL:
			H2_MSG_WriteCoord(sb, h2_sv.Effects[idx].ef.Missile.origin[0]);
			H2_MSG_WriteCoord(sb, h2_sv.Effects[idx].ef.Missile.origin[1]);
			H2_MSG_WriteCoord(sb, h2_sv.Effects[idx].ef.Missile.origin[2]);
			H2_MSG_WriteFloat(sb, h2_sv.Effects[idx].ef.Missile.velocity[0]);
			H2_MSG_WriteFloat(sb, h2_sv.Effects[idx].ef.Missile.velocity[1]);
			H2_MSG_WriteFloat(sb, h2_sv.Effects[idx].ef.Missile.velocity[2]);
			H2_MSG_WriteFloat(sb, h2_sv.Effects[idx].ef.Missile.angle[0]);
			H2_MSG_WriteFloat(sb, h2_sv.Effects[idx].ef.Missile.angle[1]);
			H2_MSG_WriteFloat(sb, h2_sv.Effects[idx].ef.Missile.angle[2]);
			H2_MSG_WriteFloat(sb, h2_sv.Effects[idx].ef.Missile.avelocity[0]);
			H2_MSG_WriteFloat(sb, h2_sv.Effects[idx].ef.Missile.avelocity[1]);
			H2_MSG_WriteFloat(sb, h2_sv.Effects[idx].ef.Missile.avelocity[2]);
			break;

		case CE_GRAVITYWELL:
			H2_MSG_WriteCoord(sb, h2_sv.Effects[idx].ef.RD.origin[0]);
			H2_MSG_WriteCoord(sb, h2_sv.Effects[idx].ef.RD.origin[1]);
			H2_MSG_WriteCoord(sb, h2_sv.Effects[idx].ef.RD.origin[2]);
			H2_MSG_WriteShort(sb, h2_sv.Effects[idx].ef.RD.color);
			H2_MSG_WriteFloat(sb, h2_sv.Effects[idx].ef.RD.lifetime);
			break;

		case CE_CHUNK:
			H2_MSG_WriteCoord(sb, h2_sv.Effects[idx].ef.Chunk.origin[0]);
			H2_MSG_WriteCoord(sb, h2_sv.Effects[idx].ef.Chunk.origin[1]);
			H2_MSG_WriteCoord(sb, h2_sv.Effects[idx].ef.Chunk.origin[2]);
			H2_MSG_WriteByte (sb, h2_sv.Effects[idx].ef.Chunk.type);
			H2_MSG_WriteCoord(sb, h2_sv.Effects[idx].ef.Chunk.srcVel[0]);
			H2_MSG_WriteCoord(sb, h2_sv.Effects[idx].ef.Chunk.srcVel[1]);
			H2_MSG_WriteCoord(sb, h2_sv.Effects[idx].ef.Chunk.srcVel[2]);
			H2_MSG_WriteByte (sb, h2_sv.Effects[idx].ef.Chunk.numChunks);
		/* Con_Printf ("Adding %d chunks on server...\n", sv.Effects[idx].Chunk.numChunks); */
			break;

		default:
			H2_PR_RunError ("%s: bad type", __func__);
			break;
		}
	}
}

void H2_SV_UpdateEffects (sizebuf_t *sb)
{
	int		idx;

	for (idx = 0 ; idx < MAX_EFFECTS ; idx++)
	{
		if (h2_sv.Effects[idx].type)
			SV_SendEffect(sb, idx);
	}
}

/* All changes need to be in SV_SendEffect(), SV_ParseEffect(), */
/* SV_SaveEffects(), SV_LoadEffects(), CL_ParseEffect() */
void H2_SV_ParseEffect (sizebuf_t *sb)
{
	int		idx;
	byte		effect;

	effect = H2_G_FLOAT(H2_OFS_PARM0);

	for (idx = 0 ; idx < MAX_EFFECTS ; idx++)
	{
		if (!h2_sv.Effects[idx].type ||
				(h2_sv.Effects[idx].expire_time && h2_sv.Effects[idx].expire_time <= h2_sv.time))
			break;
	}

	if (idx >= MAX_EFFECTS)
	{
		H2_PR_RunError ("MAX_EFFECTS reached");
		return;
	}

/* Con_Printf("Effect #%d\n", idx); */

	memset(&h2_sv.Effects[idx], 0, sizeof(struct EffectT));

	h2_sv.Effects[idx].type = effect;
	H2_G_FLOAT(H2_OFS_RETURN) = idx;

	switch (effect)
	{
	case CE_RAIN:
		VectorCopy(H2_G_VECTOR(H2_OFS_PARM1), h2_sv.Effects[idx].ef.Rain.min_org);
		VectorCopy(H2_G_VECTOR(H2_OFS_PARM2), h2_sv.Effects[idx].ef.Rain.max_org);
		VectorCopy(H2_G_VECTOR(H2_OFS_PARM3), h2_sv.Effects[idx].ef.Rain.e_size);
		VectorCopy(H2_G_VECTOR(H2_OFS_PARM4), h2_sv.Effects[idx].ef.Rain.dir);
		h2_sv.Effects[idx].ef.Rain.color = H2_G_FLOAT(H2_OFS_PARM5);
		h2_sv.Effects[idx].ef.Rain.count = H2_G_FLOAT(H2_OFS_PARM6);
		h2_sv.Effects[idx].ef.Rain.wait = H2_G_FLOAT(H2_OFS_PARM7);

		h2_sv.Effects[idx].ef.Rain.next_time = 0;
		break;

	case CE_SNOW:
		VectorCopy(H2_G_VECTOR(H2_OFS_PARM1), h2_sv.Effects[idx].ef.Rain.min_org);
		VectorCopy(H2_G_VECTOR(H2_OFS_PARM2), h2_sv.Effects[idx].ef.Rain.max_org);
		h2_sv.Effects[idx].ef.Rain.flags = H2_G_FLOAT(H2_OFS_PARM3);
		VectorCopy(H2_G_VECTOR(H2_OFS_PARM4), h2_sv.Effects[idx].ef.Rain.dir);
		h2_sv.Effects[idx].ef.Rain.count = H2_G_FLOAT(H2_OFS_PARM5);
		/* sv.Effects[idx].Rain.veer = G_FLOAT(OFS_PARM6); */
		/* sv.Effects[idx].Rain.wait = 0.10; */
		h2_sv.Effects[idx].ef.Rain.next_time = 0;
		break;

	case CE_FOUNTAIN:
		VectorCopy(H2_G_VECTOR(H2_OFS_PARM1), h2_sv.Effects[idx].ef.Fountain.pos);
		VectorCopy(H2_G_VECTOR(H2_OFS_PARM2), h2_sv.Effects[idx].ef.Fountain.angle);
		VectorCopy(H2_G_VECTOR(H2_OFS_PARM3), h2_sv.Effects[idx].ef.Fountain.movedir);
		h2_sv.Effects[idx].ef.Fountain.color = H2_G_FLOAT(H2_OFS_PARM4);
		h2_sv.Effects[idx].ef.Fountain.cnt = H2_G_FLOAT(H2_OFS_PARM5);
		break;

	case CE_QUAKE:
		VectorCopy(H2_G_VECTOR(H2_OFS_PARM1), h2_sv.Effects[idx].ef.Quake.origin);
		h2_sv.Effects[idx].ef.Quake.radius = H2_G_FLOAT(H2_OFS_PARM2);
		break;

	case CE_WHITE_SMOKE:
	case CE_GREEN_SMOKE:
	case CE_GREY_SMOKE:
	case CE_RED_SMOKE:
	case CE_SLOW_WHITE_SMOKE:
	case CE_TELESMK1:
	case CE_TELESMK2:
	case CE_GHOST:
	case CE_REDCLOUD:
		VectorCopy(H2_G_VECTOR(H2_OFS_PARM1), h2_sv.Effects[idx].ef.Smoke.origin);
		VectorCopy(H2_G_VECTOR(H2_OFS_PARM2), h2_sv.Effects[idx].ef.Smoke.velocity);
		h2_sv.Effects[idx].ef.Smoke.framelength = H2_G_FLOAT(H2_OFS_PARM3);
		h2_sv.Effects[idx].ef.Smoke.frame = 0;
		h2_sv.Effects[idx].expire_time = h2_sv.time + 1;
		break;

	case CE_ACID_MUZZFL:
	case CE_FLAMESTREAM:
	case CE_FLAMEWALL:
	case CE_FLAMEWALL2:
	case CE_ONFIRE:
	/* mission pack */
		VectorCopy(H2_G_VECTOR(H2_OFS_PARM1), h2_sv.Effects[idx].ef.Smoke.origin);
		VectorCopy(H2_G_VECTOR(H2_OFS_PARM2), h2_sv.Effects[idx].ef.Smoke.velocity);
		h2_sv.Effects[idx].ef.Smoke.framelength = 0.05;
		h2_sv.Effects[idx].ef.Smoke.frame = H2_G_FLOAT(H2_OFS_PARM3);
		h2_sv.Effects[idx].expire_time = h2_sv.time + 1;
		break;

	case CE_SM_WHITE_FLASH:
	case CE_YELLOWRED_FLASH:
	case CE_BLUESPARK:
	case CE_YELLOWSPARK:
	case CE_SM_CIRCLE_EXP:
	case CE_BG_CIRCLE_EXP:
	case CE_SM_EXPLOSION:
	case CE_LG_EXPLOSION:
	case CE_FLOOR_EXPLOSION:
	case CE_FLOOR_EXPLOSION3:
	case CE_BLUE_EXPLOSION:
	case CE_REDSPARK:
	case CE_GREENSPARK:
	case CE_ICEHIT:
	case CE_MEDUSA_HIT:
	case CE_MEZZO_REFLECT:
	case CE_FLOOR_EXPLOSION2:
	case CE_XBOW_EXPLOSION:
	case CE_NEW_EXPLOSION:
	case CE_MAGIC_MISSILE_EXPLOSION:
	case CE_BONE_EXPLOSION:
	case CE_BLDRN_EXPL:
	case CE_ACID_HIT:
	case CE_ACID_SPLAT:
	case CE_ACID_EXPL:
	case CE_LBALL_EXPL:
	case CE_FIREWALL_SMALL:
	case CE_FIREWALL_MEDIUM:
	case CE_FIREWALL_LARGE:
	case CE_FBOOM:
	case CE_BOMB:
	case CE_BRN_BOUNCE:
	case CE_LSHOCK:
		VectorCopy(H2_G_VECTOR(H2_OFS_PARM1), h2_sv.Effects[idx].ef.Smoke.origin);
		h2_sv.Effects[idx].expire_time = h2_sv.time + 1;
		break;

	case CE_WHITE_FLASH:
	case CE_BLUE_FLASH:
	case CE_SM_BLUE_FLASH:
	case CE_RED_FLASH:
		VectorCopy(H2_G_VECTOR(H2_OFS_PARM1), h2_sv.Effects[idx].ef.Flash.origin);
		h2_sv.Effects[idx].expire_time = h2_sv.time + 1;
		break;

	case CE_RIDER_DEATH:
		VectorCopy(H2_G_VECTOR(H2_OFS_PARM1), h2_sv.Effects[idx].ef.RD.origin);
		break;

	case CE_GRAVITYWELL:
		VectorCopy(H2_G_VECTOR(H2_OFS_PARM1), h2_sv.Effects[idx].ef.RD.origin);
		h2_sv.Effects[idx].ef.RD.color = H2_G_FLOAT(H2_OFS_PARM2);
		h2_sv.Effects[idx].ef.RD.lifetime = H2_G_FLOAT(H2_OFS_PARM3);
		break;

	case CE_TELEPORTERPUFFS:
		VectorCopy(H2_G_VECTOR(H2_OFS_PARM1), h2_sv.Effects[idx].ef.Teleporter.origin);
		h2_sv.Effects[idx].expire_time = h2_sv.time + 1;
		break;

	case CE_TELEPORTERBODY:
		VectorCopy(H2_G_VECTOR(H2_OFS_PARM1), h2_sv.Effects[idx].ef.Teleporter.origin);
		VectorCopy(H2_G_VECTOR(H2_OFS_PARM2), h2_sv.Effects[idx].ef.Teleporter.velocity[0]);
		h2_sv.Effects[idx].ef.Teleporter.skinnum = H2_G_FLOAT(H2_OFS_PARM3);
		h2_sv.Effects[idx].expire_time = h2_sv.time + 1;
		break;

	case CE_BONESHARD:
	case CE_BONESHRAPNEL:
		VectorCopy(H2_G_VECTOR(H2_OFS_PARM1), h2_sv.Effects[idx].ef.Missile.origin);
		VectorCopy(H2_G_VECTOR(H2_OFS_PARM2), h2_sv.Effects[idx].ef.Missile.velocity);
		VectorCopy(H2_G_VECTOR(H2_OFS_PARM3), h2_sv.Effects[idx].ef.Missile.angle);
		VectorCopy(H2_G_VECTOR(H2_OFS_PARM2), h2_sv.Effects[idx].ef.Missile.avelocity);
		h2_sv.Effects[idx].expire_time = h2_sv.time + 10;
		break;

	case CE_CHUNK:
		VectorCopy(H2_G_VECTOR(H2_OFS_PARM1), h2_sv.Effects[idx].ef.Chunk.origin);
		h2_sv.Effects[idx].ef.Chunk.type = H2_G_FLOAT(H2_OFS_PARM2);
		VectorCopy(H2_G_VECTOR(H2_OFS_PARM3), h2_sv.Effects[idx].ef.Chunk.srcVel);
		h2_sv.Effects[idx].ef.Chunk.numChunks = H2_G_FLOAT(H2_OFS_PARM4);
		h2_sv.Effects[idx].expire_time = h2_sv.time + 3;
		break;

	default:
		H2_PR_RunError ("%s: bad type", __func__);
	}

	SV_SendEffect(sb, idx);
}

/* All changes need to be in SV_SendEffect(), SV_ParseEffect(), */
/* SV_SaveEffects(), SV_LoadEffects(), CL_ParseEffect() */
void H2_SV_SaveEffects (h2_file_t *FH)
{
	int	idx, count;
	unsigned int	u;

	for (idx = count = 0 ; idx < MAX_EFFECTS ; idx++)
	{
		if (h2_sv.Effects[idx].type)
			count++;
	}

	H2_FPrintf(FH, "Effects: %d\n", count);

	for (idx = count = 0 ; idx < MAX_EFFECTS ; idx++)
	{
		if (!h2_sv.Effects[idx].type)
			continue;

		H2_FPrintf(FH, "Effect: %d %d %f: ", idx, h2_sv.Effects[idx].type, h2_sv.Effects[idx].expire_time);

		switch (h2_sv.Effects[idx].type)
		{
		case CE_RAIN:
			H2_FPrintf(FH, "%f ", h2_sv.Effects[idx].ef.Rain.min_org[0]);
			H2_FPrintf(FH, "%f ", h2_sv.Effects[idx].ef.Rain.min_org[1]);
			H2_FPrintf(FH, "%f ", h2_sv.Effects[idx].ef.Rain.min_org[2]);
			H2_FPrintf(FH, "%f ", h2_sv.Effects[idx].ef.Rain.max_org[0]);
			H2_FPrintf(FH, "%f ", h2_sv.Effects[idx].ef.Rain.max_org[1]);
			H2_FPrintf(FH, "%f ", h2_sv.Effects[idx].ef.Rain.max_org[2]);
			H2_FPrintf(FH, "%f ", h2_sv.Effects[idx].ef.Rain.e_size[0]);
			H2_FPrintf(FH, "%f ", h2_sv.Effects[idx].ef.Rain.e_size[1]);
			H2_FPrintf(FH, "%f ", h2_sv.Effects[idx].ef.Rain.e_size[2]);
			H2_FPrintf(FH, "%f ", h2_sv.Effects[idx].ef.Rain.dir[0]);
			H2_FPrintf(FH, "%f ", h2_sv.Effects[idx].ef.Rain.dir[1]);
			H2_FPrintf(FH, "%f ", h2_sv.Effects[idx].ef.Rain.dir[2]);
			H2_FPrintf(FH, "%d ", h2_sv.Effects[idx].ef.Rain.color);
			H2_FPrintf(FH, "%d ", h2_sv.Effects[idx].ef.Rain.count);
			H2_FPrintf(FH, "%f\n", h2_sv.Effects[idx].ef.Rain.wait);
			break;

		case CE_SNOW:
			H2_FPrintf(FH, "%f ", h2_sv.Effects[idx].ef.Rain.min_org[0]);
			H2_FPrintf(FH, "%f ", h2_sv.Effects[idx].ef.Rain.min_org[1]);
			H2_FPrintf(FH, "%f ", h2_sv.Effects[idx].ef.Rain.min_org[2]);
			H2_FPrintf(FH, "%f ", h2_sv.Effects[idx].ef.Rain.max_org[0]);
			H2_FPrintf(FH, "%f ", h2_sv.Effects[idx].ef.Rain.max_org[1]);
			H2_FPrintf(FH, "%f ", h2_sv.Effects[idx].ef.Rain.max_org[2]);
			H2_FPrintf(FH, "%d ", h2_sv.Effects[idx].ef.Rain.flags);
			H2_FPrintf(FH, "%f ", h2_sv.Effects[idx].ef.Rain.dir[0]);
			H2_FPrintf(FH, "%f ", h2_sv.Effects[idx].ef.Rain.dir[1]);
			H2_FPrintf(FH, "%f ", h2_sv.Effects[idx].ef.Rain.dir[2]);
			H2_FPrintf(FH, "%d ", h2_sv.Effects[idx].ef.Rain.count);
			/* H2_FPrintf(FH, "%d ", sv.Effects[idx].ef.Rain.veer); */
			/*
			O.S:	a linefeed is missing here. not adding
				it so as not to break existing saves.
				also see in: SV_LoadEffects().
			*/
			break;

		case CE_FOUNTAIN:
			H2_FPrintf(FH, "%f ", h2_sv.Effects[idx].ef.Fountain.pos[0]);
			H2_FPrintf(FH, "%f ", h2_sv.Effects[idx].ef.Fountain.pos[1]);
			H2_FPrintf(FH, "%f ", h2_sv.Effects[idx].ef.Fountain.pos[2]);
			H2_FPrintf(FH, "%f ", h2_sv.Effects[idx].ef.Fountain.angle[0]);
			H2_FPrintf(FH, "%f ", h2_sv.Effects[idx].ef.Fountain.angle[1]);
			H2_FPrintf(FH, "%f ", h2_sv.Effects[idx].ef.Fountain.angle[2]);
			H2_FPrintf(FH, "%f ", h2_sv.Effects[idx].ef.Fountain.movedir[0]);
			H2_FPrintf(FH, "%f ", h2_sv.Effects[idx].ef.Fountain.movedir[1]);
			H2_FPrintf(FH, "%f ", h2_sv.Effects[idx].ef.Fountain.movedir[2]);
			H2_FPrintf(FH, "%d ", h2_sv.Effects[idx].ef.Fountain.color);
			H2_FPrintf(FH, "%d\n", h2_sv.Effects[idx].ef.Fountain.cnt);
			break;

		case CE_QUAKE:
			H2_FPrintf(FH, "%f ", h2_sv.Effects[idx].ef.Quake.origin[0]);
			H2_FPrintf(FH, "%f ", h2_sv.Effects[idx].ef.Quake.origin[1]);
			H2_FPrintf(FH, "%f ", h2_sv.Effects[idx].ef.Quake.origin[2]);
			H2_FPrintf(FH, "%f\n", h2_sv.Effects[idx].ef.Quake.radius);
			break;

		case CE_WHITE_SMOKE:
		case CE_GREEN_SMOKE:
		case CE_GREY_SMOKE:
		case CE_RED_SMOKE:
		case CE_SLOW_WHITE_SMOKE:
		case CE_TELESMK1:
		case CE_TELESMK2:
		case CE_GHOST:
		case CE_REDCLOUD:
		case CE_ACID_MUZZFL:
		case CE_FLAMESTREAM:
		case CE_FLAMEWALL:
		case CE_FLAMEWALL2:
		case CE_ONFIRE:
			H2_FPrintf(FH, "%f ", h2_sv.Effects[idx].ef.Smoke.origin[0]);
			H2_FPrintf(FH, "%f ", h2_sv.Effects[idx].ef.Smoke.origin[1]);
			H2_FPrintf(FH, "%f ", h2_sv.Effects[idx].ef.Smoke.origin[2]);
			H2_FPrintf(FH, "%f ", h2_sv.Effects[idx].ef.Smoke.velocity[0]);
			H2_FPrintf(FH, "%f ", h2_sv.Effects[idx].ef.Smoke.velocity[1]);
			H2_FPrintf(FH, "%f ", h2_sv.Effects[idx].ef.Smoke.velocity[2]);
			/* smoke frame is a mission pack thing only. */
			if (h2_sv_protocol > PROTOCOL_RAVEN_111)
			{
				H2_FPrintf(FH, "%f ", h2_sv.Effects[idx].ef.Smoke.framelength);
				H2_FPrintf(FH, "%f\n", h2_sv.Effects[idx].ef.Smoke.frame);
			}
			else
			{	/* save it in 1.11 style */
				H2_FPrintf(FH, "%f\n", h2_sv.Effects[idx].ef.Smoke.framelength);
			}
			break;

		case CE_SM_WHITE_FLASH:
		case CE_YELLOWRED_FLASH:
		case CE_BLUESPARK:
		case CE_YELLOWSPARK:
		case CE_SM_CIRCLE_EXP:
		case CE_BG_CIRCLE_EXP:
		case CE_SM_EXPLOSION:
		case CE_LG_EXPLOSION:
		case CE_FLOOR_EXPLOSION:
		case CE_FLOOR_EXPLOSION3:
		case CE_BLUE_EXPLOSION:
		case CE_REDSPARK:
		case CE_GREENSPARK:
		case CE_ICEHIT:
		case CE_MEDUSA_HIT:
		case CE_MEZZO_REFLECT:
		case CE_FLOOR_EXPLOSION2:
		case CE_XBOW_EXPLOSION:
		case CE_NEW_EXPLOSION:
		case CE_MAGIC_MISSILE_EXPLOSION:
		case CE_BONE_EXPLOSION:
		case CE_BLDRN_EXPL:
		case CE_BRN_BOUNCE:
		case CE_LSHOCK:
		case CE_ACID_HIT:
		case CE_ACID_SPLAT:
		case CE_ACID_EXPL:
		case CE_LBALL_EXPL:
		case CE_FIREWALL_SMALL:
		case CE_FIREWALL_MEDIUM:
		case CE_FIREWALL_LARGE:
		case CE_FBOOM:
		case CE_BOMB:
			H2_FPrintf(FH, "%f ", h2_sv.Effects[idx].ef.Smoke.origin[0]);
			H2_FPrintf(FH, "%f ", h2_sv.Effects[idx].ef.Smoke.origin[1]);
			H2_FPrintf(FH, "%f\n", h2_sv.Effects[idx].ef.Smoke.origin[2]);
			break;

		case CE_WHITE_FLASH:
		case CE_BLUE_FLASH:
		case CE_SM_BLUE_FLASH:
		case CE_RED_FLASH:
			H2_FPrintf(FH, "%f ", h2_sv.Effects[idx].ef.Flash.origin[0]);
			H2_FPrintf(FH, "%f ", h2_sv.Effects[idx].ef.Flash.origin[1]);
			H2_FPrintf(FH, "%f\n", h2_sv.Effects[idx].ef.Flash.origin[2]);
			break;

		case CE_RIDER_DEATH:
			H2_FPrintf(FH, "%f ", h2_sv.Effects[idx].ef.RD.origin[0]);
			H2_FPrintf(FH, "%f ", h2_sv.Effects[idx].ef.RD.origin[1]);
			H2_FPrintf(FH, "%f\n", h2_sv.Effects[idx].ef.RD.origin[2]);
			break;

		case CE_GRAVITYWELL:
			H2_FPrintf(FH, "%f ", h2_sv.Effects[idx].ef.RD.origin[0]);
			H2_FPrintf(FH, "%f ", h2_sv.Effects[idx].ef.RD.origin[1]);
			H2_FPrintf(FH, "%f", h2_sv.Effects[idx].ef.RD.origin[2]);
			H2_FPrintf(FH, "%d", h2_sv.Effects[idx].ef.RD.color);
			H2_FPrintf(FH, "%f\n", h2_sv.Effects[idx].ef.RD.lifetime);
			break;

		case CE_TELEPORTERPUFFS:
			H2_FPrintf(FH, "%f ", h2_sv.Effects[idx].ef.Teleporter.origin[0]);
			H2_FPrintf(FH, "%f ", h2_sv.Effects[idx].ef.Teleporter.origin[1]);
			H2_FPrintf(FH, "%f\n", h2_sv.Effects[idx].ef.Teleporter.origin[2]);
			break;

		case CE_TELEPORTERBODY:
			H2_FPrintf(FH, "%f ", h2_sv.Effects[idx].ef.Teleporter.origin[0]);
			H2_FPrintf(FH, "%f ", h2_sv.Effects[idx].ef.Teleporter.origin[1]);
			H2_FPrintf(FH, "%f\n", h2_sv.Effects[idx].ef.Teleporter.origin[2]);
			break;

		case CE_BONESHARD:
		case CE_BONESHRAPNEL:
			H2_FPrintf(FH, "%f ", h2_sv.Effects[idx].ef.Missile.origin[0]);
			H2_FPrintf(FH, "%f ", h2_sv.Effects[idx].ef.Missile.origin[1]);
			H2_FPrintf(FH, "%f ", h2_sv.Effects[idx].ef.Missile.origin[2]);
			H2_FPrintf(FH, "%f ", h2_sv.Effects[idx].ef.Missile.velocity[0]);
			H2_FPrintf(FH, "%f ", h2_sv.Effects[idx].ef.Missile.velocity[1]);
			H2_FPrintf(FH, "%f ", h2_sv.Effects[idx].ef.Missile.velocity[2]);
			H2_FPrintf(FH, "%f ", h2_sv.Effects[idx].ef.Missile.angle[0]);
			H2_FPrintf(FH, "%f ", h2_sv.Effects[idx].ef.Missile.angle[1]);
			H2_FPrintf(FH, "%f ", h2_sv.Effects[idx].ef.Missile.angle[2]);
			H2_FPrintf(FH, "%f ", h2_sv.Effects[idx].ef.Missile.avelocity[0]);
			H2_FPrintf(FH, "%f ", h2_sv.Effects[idx].ef.Missile.avelocity[1]);
			H2_FPrintf(FH, "%f ", h2_sv.Effects[idx].ef.Missile.avelocity[2]);
			/*
			O.S:	a linefeed is missing here. not adding
				it so as not to break existing saves.
				also see in: SV_LoadEffects().
			*/
			break;

		case CE_CHUNK:
			H2_FPrintf(FH, "%f ", h2_sv.Effects[idx].ef.Chunk.origin[0]);
			H2_FPrintf(FH, "%f ", h2_sv.Effects[idx].ef.Chunk.origin[1]);
			H2_FPrintf(FH, "%f ", h2_sv.Effects[idx].ef.Chunk.origin[2]);
			u = h2_sv.Effects[idx].ef.Chunk.type;
			H2_FPrintf(FH, "%u ", u);
			H2_FPrintf(FH, "%f ", h2_sv.Effects[idx].ef.Chunk.srcVel[0]);
			H2_FPrintf(FH, "%f ", h2_sv.Effects[idx].ef.Chunk.srcVel[1]);
			H2_FPrintf(FH, "%f ", h2_sv.Effects[idx].ef.Chunk.srcVel[2]);
			u = h2_sv.Effects[idx].ef.Chunk.numChunks;
			H2_FPrintf(FH, "%u ", u);
			/*
			O.S:	a linefeed is missing here. not adding
				it so as not to break existing saves.
				also see in: SV_LoadEffects().
			*/
			break;

		default:
			Host_Error ("%s: bad type", __func__);
			break;
		}
	}
}

/* All changes need to be in SV_SendEffect(), SV_ParseEffect(), */
/* SV_SaveEffects(), SV_LoadEffects(), CL_ParseEffect() */
void H2_SV_LoadEffects (h2_file_t *FH)
{
	int		idx, Total, count;
	int		err;
	unsigned int	u;

	Total = idx = -1;
	err = 0;
	/* Since the map is freshly loaded, clear out any effects as a result of
	   the loading */
	SV_ClearEffects();

	if (H2_FScan1(FH, "Effects: %d\n", &Total) != 1) {
	fail:
		Host_Error ("Error while loading effects.");
	}
	if (Total < 0 || Total > MAX_EFFECTS) {
		Host_Error ("%s: bad numeffects", __func__);
	}

	for (count = 0 ; count < Total ; idx = -1, count++)
	{
		if (H2_FScan1(FH, "Effect: %d ", &idx) != 1)
			goto fail;
		if (idx < 0 || idx >= MAX_EFFECTS) {
			Host_Error ("%s: bad index", __func__);
		}
		err += H2_FScan2(FH, "%d %f: ", &h2_sv.Effects[idx].type, &h2_sv.Effects[idx].expire_time) != 2;

		switch (h2_sv.Effects[idx].type)
		{
		case CE_RAIN:
			err += H2_FScan1(FH, "%f ", &h2_sv.Effects[idx].ef.Rain.min_org[0]) != 1;
			err += H2_FScan1(FH, "%f ", &h2_sv.Effects[idx].ef.Rain.min_org[1]) != 1;
			err += H2_FScan1(FH, "%f ", &h2_sv.Effects[idx].ef.Rain.min_org[2]) != 1;
			err += H2_FScan1(FH, "%f ", &h2_sv.Effects[idx].ef.Rain.max_org[0]) != 1;
			err += H2_FScan1(FH, "%f ", &h2_sv.Effects[idx].ef.Rain.max_org[1]) != 1;
			err += H2_FScan1(FH, "%f ", &h2_sv.Effects[idx].ef.Rain.max_org[2]) != 1;
			err += H2_FScan1(FH, "%f ", &h2_sv.Effects[idx].ef.Rain.e_size[0]) != 1;
			err += H2_FScan1(FH, "%f ", &h2_sv.Effects[idx].ef.Rain.e_size[1]) != 1;
			err += H2_FScan1(FH, "%f ", &h2_sv.Effects[idx].ef.Rain.e_size[2]) != 1;
			err += H2_FScan1(FH, "%f ", &h2_sv.Effects[idx].ef.Rain.dir[0]) != 1;
			err += H2_FScan1(FH, "%f ", &h2_sv.Effects[idx].ef.Rain.dir[1]) != 1;
			err += H2_FScan1(FH, "%f ", &h2_sv.Effects[idx].ef.Rain.dir[2]) != 1;
			err += H2_FScan1(FH, "%d ", &h2_sv.Effects[idx].ef.Rain.color) != 1;
			err += H2_FScan1(FH, "%d ", &h2_sv.Effects[idx].ef.Rain.count) != 1;
			err += H2_FScan1(FH, "%f\n", &h2_sv.Effects[idx].ef.Rain.wait) != 1;
			if (err) goto fail;
			break;

		case CE_SNOW:
			err += H2_FScan1(FH, "%f ", &h2_sv.Effects[idx].ef.Rain.min_org[0]) != 1;
			err += H2_FScan1(FH, "%f ", &h2_sv.Effects[idx].ef.Rain.min_org[1]) != 1;
			err += H2_FScan1(FH, "%f ", &h2_sv.Effects[idx].ef.Rain.min_org[2]) != 1;
			err += H2_FScan1(FH, "%f ", &h2_sv.Effects[idx].ef.Rain.max_org[0]) != 1;
			err += H2_FScan1(FH, "%f ", &h2_sv.Effects[idx].ef.Rain.max_org[1]) != 1;
			err += H2_FScan1(FH, "%f ", &h2_sv.Effects[idx].ef.Rain.max_org[2]) != 1;
			err += H2_FScan1(FH, "%d ", &h2_sv.Effects[idx].ef.Rain.flags) != 1;
			err += H2_FScan1(FH, "%f ", &h2_sv.Effects[idx].ef.Rain.dir[0]) != 1;
			err += H2_FScan1(FH, "%f ", &h2_sv.Effects[idx].ef.Rain.dir[1]) != 1;
			err += H2_FScan1(FH, "%f ", &h2_sv.Effects[idx].ef.Rain.dir[2]) != 1;
			err += H2_FScan1(FH, "%d ", &h2_sv.Effects[idx].ef.Rain.count) != 1;
			/* err += H2_FScan1(FH, "%d ", &sv.Effects[idx].ef.Rain.veer) != 1; */
			/* O.S: A linefeed is missing here. Not adding it so as not
			 * to break existing saves. Also see in: SV_SaveEffects(). */
			if (err) goto fail;
			break;

		case CE_FOUNTAIN:
			err += H2_FScan1(FH, "%f ", &h2_sv.Effects[idx].ef.Fountain.pos[0]) != 1;
			err += H2_FScan1(FH, "%f ", &h2_sv.Effects[idx].ef.Fountain.pos[1]) != 1;
			err += H2_FScan1(FH, "%f ", &h2_sv.Effects[idx].ef.Fountain.pos[2]) != 1;
			err += H2_FScan1(FH, "%f ", &h2_sv.Effects[idx].ef.Fountain.angle[0]) != 1;
			err += H2_FScan1(FH, "%f ", &h2_sv.Effects[idx].ef.Fountain.angle[1]) != 1;
			err += H2_FScan1(FH, "%f ", &h2_sv.Effects[idx].ef.Fountain.angle[2]) != 1;
			err += H2_FScan1(FH, "%f ", &h2_sv.Effects[idx].ef.Fountain.movedir[0]) != 1;
			err += H2_FScan1(FH, "%f ", &h2_sv.Effects[idx].ef.Fountain.movedir[1]) != 1;
			err += H2_FScan1(FH, "%f ", &h2_sv.Effects[idx].ef.Fountain.movedir[2]) != 1;
			err += H2_FScan1(FH, "%d ", &h2_sv.Effects[idx].ef.Fountain.color) != 1;
			err += H2_FScan1(FH, "%d\n", &h2_sv.Effects[idx].ef.Fountain.cnt) != 1;
			if (err) goto fail;
			break;

		case CE_QUAKE:
			err += H2_FScan1(FH, "%f ", &h2_sv.Effects[idx].ef.Quake.origin[0]) != 1;
			err += H2_FScan1(FH, "%f ", &h2_sv.Effects[idx].ef.Quake.origin[1]) != 1;
			err += H2_FScan1(FH, "%f ", &h2_sv.Effects[idx].ef.Quake.origin[2]) != 1;
			err += H2_FScan1(FH, "%f\n", &h2_sv.Effects[idx].ef.Quake.radius) != 1;
			if (err) goto fail;
			break;

		case CE_WHITE_SMOKE:
		case CE_GREEN_SMOKE:
		case CE_GREY_SMOKE:
		case CE_RED_SMOKE:
		case CE_SLOW_WHITE_SMOKE:
		case CE_TELESMK1:
		case CE_TELESMK2:
		case CE_GHOST:
		case CE_REDCLOUD:
		case CE_ACID_MUZZFL:
		case CE_FLAMESTREAM:
		case CE_FLAMEWALL:
		case CE_FLAMEWALL2:
		case CE_ONFIRE:
			err += H2_FScan1(FH, "%f ", &h2_sv.Effects[idx].ef.Smoke.origin[0]) != 1;
			err += H2_FScan1(FH, "%f ", &h2_sv.Effects[idx].ef.Smoke.origin[1]) != 1;
			err += H2_FScan1(FH, "%f ", &h2_sv.Effects[idx].ef.Smoke.origin[2]) != 1;
			err += H2_FScan1(FH, "%f ", &h2_sv.Effects[idx].ef.Smoke.velocity[0]) != 1;
			err += H2_FScan1(FH, "%f ", &h2_sv.Effects[idx].ef.Smoke.velocity[1]) != 1;
			err += H2_FScan1(FH, "%f ", &h2_sv.Effects[idx].ef.Smoke.velocity[2]) != 1;
			/* smoke frame is a mission pack thing only: read carefully... */
			/* err += H2_FScan1(FH, "%f ", &sv.Effects[idx].ef.Smoke.framelength) != 1; */
			/* err += H2_FScan1(FH, "%f\n", &sv.Effects[idx].ef.Smoke.frame) != 1; */
			err += H2_FScan1(FH, "%f", &h2_sv.Effects[idx].ef.Smoke.framelength) != 1;
			err += H2_FScan1(FH, "%f ", &h2_sv.Effects[idx].ef.Smoke.frame) != 1;
			if (err) goto fail;
			break;

		case CE_SM_WHITE_FLASH:
		case CE_YELLOWRED_FLASH:
		case CE_BLUESPARK:
		case CE_YELLOWSPARK:
		case CE_SM_CIRCLE_EXP:
		case CE_BG_CIRCLE_EXP:
		case CE_SM_EXPLOSION:
		case CE_LG_EXPLOSION:
		case CE_FLOOR_EXPLOSION:
		case CE_FLOOR_EXPLOSION3:
		case CE_BLUE_EXPLOSION:
		case CE_REDSPARK:
		case CE_GREENSPARK:
		case CE_ICEHIT:
		case CE_MEDUSA_HIT:
		case CE_MEZZO_REFLECT:
		case CE_FLOOR_EXPLOSION2:
		case CE_XBOW_EXPLOSION:
		case CE_NEW_EXPLOSION:
		case CE_MAGIC_MISSILE_EXPLOSION:
		case CE_BONE_EXPLOSION:
		case CE_BLDRN_EXPL:
		case CE_BRN_BOUNCE:
		case CE_LSHOCK:
		case CE_ACID_HIT:
		case CE_ACID_SPLAT:
		case CE_ACID_EXPL:
		case CE_LBALL_EXPL:
		case CE_FBOOM:
		case CE_FIREWALL_SMALL:
		case CE_FIREWALL_MEDIUM:
		case CE_FIREWALL_LARGE:
		case CE_BOMB:
			err += H2_FScan1(FH, "%f ", &h2_sv.Effects[idx].ef.Smoke.origin[0]) != 1;
			err += H2_FScan1(FH, "%f ", &h2_sv.Effects[idx].ef.Smoke.origin[1]) != 1;
			err += H2_FScan1(FH, "%f\n", &h2_sv.Effects[idx].ef.Smoke.origin[2]) != 1;
			if (err) goto fail;
			break;

		case CE_WHITE_FLASH:
		case CE_BLUE_FLASH:
		case CE_SM_BLUE_FLASH:
		case CE_RED_FLASH:
			err += H2_FScan1(FH, "%f ", &h2_sv.Effects[idx].ef.Flash.origin[0]) != 1;
			err += H2_FScan1(FH, "%f ", &h2_sv.Effects[idx].ef.Flash.origin[1]) != 1;
			err += H2_FScan1(FH, "%f\n", &h2_sv.Effects[idx].ef.Flash.origin[2]) != 1;
			if (err) goto fail;
			break;

		case CE_RIDER_DEATH:
			err += H2_FScan1(FH, "%f ", &h2_sv.Effects[idx].ef.RD.origin[0]) != 1;
			err += H2_FScan1(FH, "%f ", &h2_sv.Effects[idx].ef.RD.origin[1]) != 1;
			err += H2_FScan1(FH, "%f\n", &h2_sv.Effects[idx].ef.RD.origin[2]) != 1;
			if (err) goto fail;
			break;

		case CE_GRAVITYWELL:
			err += H2_FScan1(FH, "%f ", &h2_sv.Effects[idx].ef.RD.origin[0]) != 1;
			err += H2_FScan1(FH, "%f ", &h2_sv.Effects[idx].ef.RD.origin[1]) != 1;
			err += H2_FScan1(FH, "%f", &h2_sv.Effects[idx].ef.RD.origin[2]) != 1;
			err += H2_FScan1(FH, "%d", &h2_sv.Effects[idx].ef.RD.color) != 1;
			err += H2_FScan1(FH, "%f\n", &h2_sv.Effects[idx].ef.RD.lifetime) != 1;
			if (err) goto fail;
			break;

		case CE_TELEPORTERPUFFS:
			err += H2_FScan1(FH, "%f ", &h2_sv.Effects[idx].ef.Teleporter.origin[0]) != 1;
			err += H2_FScan1(FH, "%f ", &h2_sv.Effects[idx].ef.Teleporter.origin[1]) != 1;
			err += H2_FScan1(FH, "%f\n", &h2_sv.Effects[idx].ef.Teleporter.origin[2]) != 1;
			if (err) goto fail;
			break;

		case CE_TELEPORTERBODY:
			err += H2_FScan1(FH, "%f ", &h2_sv.Effects[idx].ef.Teleporter.origin[0]) != 1;
			err += H2_FScan1(FH, "%f ", &h2_sv.Effects[idx].ef.Teleporter.origin[1]) != 1;
			err += H2_FScan1(FH, "%f\n", &h2_sv.Effects[idx].ef.Teleporter.origin[2]) != 1;
			if (err) goto fail;
			break;

		case CE_BONESHARD:
		case CE_BONESHRAPNEL:
			err += H2_FScan1(FH, "%f ", &h2_sv.Effects[idx].ef.Missile.origin[0]) != 1;
			err += H2_FScan1(FH, "%f ", &h2_sv.Effects[idx].ef.Missile.origin[1]) != 1;
			err += H2_FScan1(FH, "%f ", &h2_sv.Effects[idx].ef.Missile.origin[2]) != 1;
			err += H2_FScan1(FH, "%f ", &h2_sv.Effects[idx].ef.Missile.velocity[0]) != 1;
			err += H2_FScan1(FH, "%f ", &h2_sv.Effects[idx].ef.Missile.velocity[1]) != 1;
			err += H2_FScan1(FH, "%f ", &h2_sv.Effects[idx].ef.Missile.velocity[2]) != 1;
			err += H2_FScan1(FH, "%f ", &h2_sv.Effects[idx].ef.Missile.angle[0]) != 1;
			err += H2_FScan1(FH, "%f ", &h2_sv.Effects[idx].ef.Missile.angle[1]) != 1;
			err += H2_FScan1(FH, "%f ", &h2_sv.Effects[idx].ef.Missile.angle[2]) != 1;
			err += H2_FScan1(FH, "%f ", &h2_sv.Effects[idx].ef.Missile.avelocity[0]) != 1;
			err += H2_FScan1(FH, "%f ", &h2_sv.Effects[idx].ef.Missile.avelocity[1]) != 1;
			err += H2_FScan1(FH, "%f ", &h2_sv.Effects[idx].ef.Missile.avelocity[2]) != 1;
			/* O.S: A linefeed is missing here. Not adding it so as not
			 * to break existing saves. Also see in: SV_SaveEffects(). */
			if (err) goto fail;
			break;

		case CE_CHUNK:
			err += H2_FScan1(FH, "%f ", &h2_sv.Effects[idx].ef.Chunk.origin[0]) != 1;
			err += H2_FScan1(FH, "%f ", &h2_sv.Effects[idx].ef.Chunk.origin[1]) != 1;
			err += H2_FScan1(FH, "%f ", &h2_sv.Effects[idx].ef.Chunk.origin[2]) != 1;
			err += H2_FScan1(FH, "%u ", &u) != 1;
			h2_sv.Effects[idx].ef.Chunk.type = u & 0xff;
			err += H2_FScan1(FH, "%f ", &h2_sv.Effects[idx].ef.Chunk.srcVel[0]) != 1;
			err += H2_FScan1(FH, "%f ", &h2_sv.Effects[idx].ef.Chunk.srcVel[1]) != 1;
			err += H2_FScan1(FH, "%f ", &h2_sv.Effects[idx].ef.Chunk.srcVel[2]) != 1;
			err += H2_FScan1(FH, "%u ", &u) != 1;
			h2_sv.Effects[idx].ef.Chunk.numChunks = u & 0xff;
			/* O.S: A linefeed is missing here. Not adding it so as not
			 * to break existing saves. Also see in: SV_SaveEffects(). */
			if (err) goto fail;
			break;

		default:
			Host_Error ("%s: bad type", __func__);
			break;
		}
	}
}

/* (forget.h) */
void H2_ServerForget(void)
{
   FORGET(h2_localmodels);
   FORGET(h2_sv_kingofhill);
}
