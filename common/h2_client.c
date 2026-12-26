/*
Copyright (C) 1996-1997 Id Software, Inc.
Copyright (C) 1997-1998 Raven Software Corp.
Copyright (C) 2005-2012 O.Sezer <sezero@users.sourceforge.net>
Copyright (C) 2026 The libretro team

This program is free software; you can redistribute it and/or
modify it under the terms of the GNU General Public License
as published by the Free Software Foundation; either version 2
of the License, or (at your option) any later version.

See the GNU General Public License for more details.
*/
/* h2_client.c -- Hexen II for the one who plays it */

#include "forget.h"
#include "h2_local.h"
#include "h2_client.h"
#include "hl_api.h"
#include "hl_client.h"
#include "bgmusic.h"
#include "cmd.h"
#include "input.h"
#include "protocol.h"
#include "r_local.h"
#include "savestate.h"
#include "screen.h"
#include "sound.h"
#include "view.h"

h2_client_state_t h2_client;

/* What each entity was when it was last seen */
typedef struct {
    float freetime;		/* another came in its place since */
    int model;
} h2_seen_t;

static h2_seen_t h2_seen[H2_MAX_EDICTS];
static int h2_crouch;		/* bit 0 held, bit 1 pressed */
static float h2_roll;		/* the player's lean as he flies */

/* The models the effects are made of, which no level names: they are
 * there before one plays */
static const char *const h2_effectmodels[] = {
    "Bluexp3.spr", "axplsn_1.spr", "axplsn_2.spr", "axplsn_5.spr",
    "bg_expld.spr", "biggy.spr", "bluflash.spr", "boneshot.mdl",
    "boneshrd.mdl", "bonexpld.spr", "bspark.spr", "clshard1.mdl",
    "clshard2.mdl", "clshard3.mdl", "clshard4.mdl", "clthchk1.mdl",
    "clthchk2.mdl", "clthchk3.mdl", "fambeam.mdl", "fboom.spr",
    "fcircle.spr", "firewal1.spr", "firewal2.spr", "firewal3.spr",
    "firewal4.spr", "firewal5.spr", "fl_expld.spr", "flamestr.spr",
    "flesh1.mdl", "flesh2.mdl", "flesh3.mdl", "flrexpl2.spr",
    "gen_expl.spr", "ghost.spr", "grnsmk1.spr", "grysmk1.spr", "gryspt.spr",
    "gspark.spr", "hay1.mdl", "hay2.mdl", "hay3.mdl", "icehit.spr",
    "leafchk1.mdl", "leafchk2.mdl", "leafchk3.mdl", "medhit.spr",
    "metlchk1.mdl", "metlchk2.mdl", "metlchk3.mdl", "metlchk4.mdl",
    "mezzoref.spr", "mm_expld.spr", "muzzle1.spr", "pow.spr", "rcloud.spr",
    "redsmk1.spr", "redspt.spr", "rspark.spr", "schunk1.mdl", "schunk2.mdl",
    "schunk3.mdl", "schunk4.mdl", "sflesh1.mdl", "sflesh2.mdl",
    "sflesh3.mdl", "shard.mdl", "shard1.mdl", "shard2.mdl", "shard3.mdl",
    "shard4.mdl", "shard5.mdl", "sm_blue.spr", "sm_expld.spr",
    "sm_white.spr", "spark.spr", "splnter1.mdl", "splnter2.mdl",
    "splnter3.mdl", "splnter4.mdl", "stchain.mdl", "stclrbm.mdl",
    "stice.mdl", "stlghtng.mdl", "stltng2.mdl", "stmedgaz.mdl",
    "stsunsf1.mdl", "stsunsf2.mdl", "stsunsf3.mdl", "stsunsf4.mdl",
    "stsunsf5.mdl", "sucwp2p.mdl", "teleport.mdl", "telesmk1.spr",
    "telesmk2.spr", "tempmetr.mdl", "vorpshok.mdl", "whtsmk1.spr",
    "xbowexpl.spr", "xplod29.spr", "xplsn_1.spr", "xpspblue.spr",
    "yr_flsh.spr"
};

static void H2_CrouchDown_f(void) { h2_crouch = 3; }
static void H2_CrouchUp_f(void) { h2_crouch &= ~1; }

void
H2_CL_Init(void)
{
    Cmd_AddCommand("+crouch", H2_CrouchDown_f);
    Cmd_AddCommand("-crouch", H2_CrouchUp_f);
    H2_R_InitParticles();
    H2_HudCommands();
    H2_HudInit();
    H2_MenuInit();
}

model_t *
H2_EffectModel(const char *name)
{
    return Mod_ForName(name, false);
}

void
H2_SinCosrad(float angle, float *s, float *c)
{
    *s = sinf(angle);
    *c = cosf(angle);
}

void
H2_SinCosdeg(float angle, float *s, float *c)
{
    H2_SinCosrad(angle * (float)(M_PI / 180.0), s, c);
}

/* ----------------------------------------------------------------------
 * A level begins
 * ------------------------------------------------------------------- */

void
H2_CL_NewLevel(void)
{
    char name[MAX_QPATH];
    int i, n;

    CL_ClearTEnts();
    memset(&cl, 0, sizeof(cl));
    memset(cl_efrags, 0, sizeof(cl_efrags));
    memset(cl_entities, 0, sizeof(cl_entities));
    memset(cl_static_entities, 0, sizeof(cl_static_entities));
    memset(cl_dlights, 0, sizeof(cl_dlights));
    memset(cl_lightstyle, 0, sizeof(cl_lightstyle));
    cl.free_efrags = cl_efrags;
    for (i = 0; i < MAX_EFRAGS - 1; i++)
	cl.free_efrags[i].entnext = &cl.free_efrags[i + 1];
    memset(h2_seen, 0, sizeof(h2_seen));
    memset(&h2_client, 0, sizeof(h2_client));
    h2_roll = 0;
    H2_CL_ClearEffects();
    H2_CL_ClearTEnts();
    H2_R_ClearParticles();
    S_StopAllSounds(true);

    cl.maxclients = 1;
    cl.players = (player_info_t *)Hunk_Alloc(sizeof(*cl.players));
    cl.protocol = PROTOCOL_VERSION_NQ;
    cl.viewentity = 1;
    cl.num_entities = H2_MAX_EDICTS;
    strlcpy(cl.mapname, h2_sv.name, sizeof(cl.mapname));
    strlcpy(cl.levelname, H2_SV_GetLevelname(), sizeof(cl.levelname));
    for (n = 1; n < H2_MAX_MODELS && h2_sv.models[n]; n++)
	cl.model_precache[n] = h2_sv.models[n];
    for (i = 0; i < H2_COUNT(h2_effectmodels) && n < MAX_MODELS - 1; i++) {
	int j;
	snprintf(name, sizeof(name), "models/%s", h2_effectmodels[i]);
	cl.model_precache[n] = H2_EffectModel(name);
	for (j = 1; j < n && cl.model_precache[j] != cl.model_precache[n]; j++)
	    ;
	if (cl.model_precache[n] && j == n)
	    n++;
	else
	    cl.model_precache[n] = NULL;
    }
    S_BeginPrecaching();
    for (i = 1; i < H2_MAX_SOUNDS && i < MAX_SOUNDS && h2_sv.sound_precache[i]; i++)
	cl.sound_precache[i] = S_PrecacheSound(h2_sv.sound_precache[i]);
    H2_CL_InitTEnts();
    S_EndPrecaching();
    cl.worldmodel = cl_entities[0].model = h2_sv.worldmodel;
    for (i = 0; i < 64; i++)
	cl_entities[i].colormap = vid.colormap;
    for (i = 0; i < H2_MAX_LIGHTSTYLES; i++) {
	strlcpy(cl_lightstyle[i].map, h2_sv.lightstyles[i] ? h2_sv.lightstyles[i] : "m",
		sizeof(cl_lightstyle[i].map));
	cl_lightstyle[i].length = strlen(cl_lightstyle[i].map);
    }
    H2_HudNewLevel();
}

static void H2_CL_Parse(sizebuf_t *from);

/* The level's music: a track, or the file with the name of its tune */
static void
H2_PlayMusic(void)
{
    char name[128];

    strlcpy(name, h2_client.midi_name, sizeof(name));
    COM_StripExtension(name);
    if (name[0] && !BGM_HasTrack((byte)cl.cdtrack) && BGM_HasFile(name)) {
	BGM_Prepare(name);
	BGM_Play(name);
    }
    else
	BGM_PlayCDtrack((byte)cl.cdtrack, true);
}

void
H2_CL_Begin(void)
{
    sizebuf_t effects;
    static byte room[NET_MAXMESSAGE];

    cl.time = cl.oldtime = h2_sv.time;
    cl.mtime[0] = cl.mtime[1] = h2_sv.time;
    VectorCopy(h2_me.angles, cl.viewangles);
    cl.viewangles[ROLL] = 0;
    if (h2_me.stats_restored)
	cl.viewangles[PITCH] = 0;
    cls.state = ca_active;
    cls.signon = SIGNONS;
    cls.demonum = -1;
    key_dest = key_game;
    vid.recalc_refdef = 1;
    R_NewMap();
    cl.cdtrack = cl.looptrack = h2_sv.cd_track;
    strlcpy(h2_client.midi_name, h2_sv.midi_name, sizeof(h2_client.midi_name));
    H2_PlayMusic();
    H2_CL_Parse(&h2_sv.signon);
    H2_Buffer(&effects, room, sizeof(room));
    H2_SV_UpdateEffects(&effects);
    H2_CL_Parse(&effects);
    SCR_EndLoadingPlaque();
}

void
H2_CL_Stop(void)
{
    cl.intermission = 0;
    cls.state = ca_disconnected;
    cls.signon = 0;
    H2_R_ClearParticles();
}

/* ----------------------------------------------------------------------
 * What it is told
 * ------------------------------------------------------------------- */

static void
H2_ReadPlace(vec3_t at)
{
    at[0] = H2_MSG_ReadCoord();
    at[1] = H2_MSG_ReadCoord();
    at[2] = H2_MSG_ReadCoord();
}

static void
H2_ParseSound(void)
{
    const int fields = MSG_ReadByte();
    int volume = H2_DEFAULT_SOUND_PACKET_VOLUME, channel, num;
    float attenuation = H2_DEFAULT_SOUND_PACKET_ATTENUATION;
    vec3_t at;

    if (fields & H2_SND_VOLUME)
	volume = MSG_ReadByte();
    if (fields & H2_SND_ATTENUATION)
	attenuation = MSG_ReadByte() / 64.0f;
    channel = MSG_ReadShort();
    num = MSG_ReadByte();
    if (fields & SND_OVERFLOW)
	num += MAX_SOUNDS_OLD;
    H2_ReadPlace(at);
    if (num < MAX_SOUNDS && cl.sound_precache[num])
	S_StartSound((channel >> 3) & 8191, channel & 7, cl.sound_precache[num], at,
		     volume / 255.0f, attenuation);
}

static void H2_Over(entity_t *ent);

static void
H2_ParseStatic(void)
{
    const int num = cl.num_statics;
    entity_t *ent, spare;
    int i, model;

    memset(&spare, 0, sizeof(spare));
    ent = num < MAX_STATIC_ENTITIES ? &cl_static_entities[num] : &spare;
    model = MSG_ReadShort();
    ent->model = model > 0 && model < MAX_MODELS ? cl.model_precache[model] : NULL;
    ent->frame = MSG_ReadByte();
    ent->colorshade = MSG_ReadByte();
    ent->skinnum = MSG_ReadByte();
    ent->scale = MSG_ReadByte();
    ent->drawflags = MSG_ReadByte();
    ent->abslight = MSG_ReadByte();
    ent->colormap = vid.colormap;
    for (i = 0; i < 3; i++) {
	ent->origin[i] = H2_MSG_ReadCoord();
	ent->angles[i] = H2_MSG_ReadAngle();
    }
    if (ent == &spare || !ent->model)
	return;
    H2_Over(ent);
    cl.num_statics++;
    R_AddEfrags(ent);
}

static void
H2_ParseStaticSound(void)
{
    vec3_t at;
    int num, volume, attenuation;

    H2_ReadPlace(at);
    num = h2_sv_protocol == PROTOCOL_RAVEN_111 ? MSG_ReadByte() : MSG_ReadShort();
    volume = MSG_ReadByte();
    attenuation = MSG_ReadByte();
    if (num >= 0 && num < MAX_SOUNDS && cl.sound_precache[num])
	S_StaticSound(cl.sound_precache[num], at, (float)volume, (float)attenuation);
}

/* It turns to where it is told by and by */
static void
H2_ParseTurn(void)
{
    int i;

    for (i = 0; i < 3; i++) {
	float d = H2_MSG_ReadAngle() - cl.viewangles[i];
	d -= 360.0f * floorf((d + 180.0f) / 360.0f);
	cl.viewangles[i] += d / 8;
	cl.viewangles[i] -= 360.0f * floorf((cl.viewangles[i] + 180.0f) / 360.0f);
    }
}

static void
H2_ParseDamage(void)
{
    const int armor = MSG_ReadByte(), blood = MSG_ReadByte();
    vec3_t from;

    H2_ReadPlace(from);
    V_Damage(armor, blood, from);
}

static void
H2_CL_Parse(sizebuf_t *from)
{
    const sizebuf_t was = net_message;
    vec3_t org, size;
    int i, cmd, x, y;

    net_message = *from;
    MSG_BeginReading();
    for (;;) {
	cmd = MSG_ReadByte();
	if (cmd == -1 || msg_badread)
	    break;
	switch (cmd) {
	case H2_svc_nop:
	    break;
	case H2_svc_time:
	    MSG_ReadFloat();
	    break;
	case H2_svc_print:
	    Con_Printf("%s", MSG_ReadString());
	    break;
	case H2_svc_centerprint:
	    H2_CenterPrint(MSG_ReadString());
	    break;
	case H2_svc_stufftext:
	    Cbuf_AddText("%s", MSG_ReadString());
	    break;
	case H2_svc_damage:
	    H2_ParseDamage();
	    break;
	case H2_svc_setangle:
	    for (i = 0; i < 3; i++)
		cl.viewangles[i] = H2_MSG_ReadAngle();
	    break;
	case svc_setangle_interpolate:
	    H2_ParseTurn();
	    break;
	case H2_svc_setview:
	    MSG_ReadShort();
	    break;
	case H2_svc_lightstyle:
	    i = MSG_ReadByte() & (H2_MAX_LIGHTSTYLES - 1);
	    strlcpy(cl_lightstyle[i].map, MSG_ReadString(), sizeof(cl_lightstyle[i].map));
	    cl_lightstyle[i].length = strlen(cl_lightstyle[i].map);
	    break;
	case H2_svc_sound:
	    H2_ParseSound();
	    break;
	case svc_sound_update_pos:
	    i = MSG_ReadShort();
	    H2_ReadPlace(org);
	    S_MoveSound((i >> 3) & 8191, i & 7, org);
	    break;
	case H2_svc_stopsound:
	    i = MSG_ReadShort();
	    S_StopSound((i >> 3) & 8191, i & 7);
	    break;
	case H2_svc_updatename:
	    MSG_ReadByte();
	    MSG_ReadString();
	    break;
	case H2_svc_updatefrags:
	    MSG_ReadByte();
	    MSG_ReadShort();
	    break;
	case H2_svc_updatecolors:
	case svc_updateclass:
	    MSG_ReadByte();
	    MSG_ReadByte();
	    break;
	case svc_update_kingofhill:
	    MSG_ReadShort();
	    break;
	case H2_svc_particle:
	    H2_R_ParseParticleEffect();
	    break;
	case svc_particle2:
	    H2_R_ParseParticleEffect2();
	    break;
	case svc_particle3:
	    H2_R_ParseParticleEffect3();
	    break;
	case svc_particle4:
	    H2_R_ParseParticleEffect4();
	    break;
	case H2_svc_spawnstatic:
	    H2_ParseStatic();
	    break;
	case svc_raineffect:
	    H2_ReadPlace(org);
	    H2_ReadPlace(size);
	    x = (int)H2_MSG_ReadAngle();
	    y = (int)H2_MSG_ReadAngle();
	    i = MSG_ReadShort();
	    H2_R_RainEffect(org, size, x, y, i, MSG_ReadShort());
	    break;
	case H2_svc_temp_entity:
	    H2_CL_ParseTEnt();
	    break;
	case H2_svc_setpause:
	    cl.paused = MSG_ReadByte();
	    break;
	case H2_svc_killedmonster:
	case H2_svc_foundsecret:
	    break;
	case H2_svc_updatestat:
	    MSG_ReadByte();
	    MSG_ReadLong();
	    break;
	case H2_svc_spawnstaticsound:
	    H2_ParseStaticSound();
	    break;
	case H2_svc_cdtrack:
	    cl.cdtrack = MSG_ReadByte();
	    cl.looptrack = MSG_ReadByte();
	    H2_PlayMusic();
	    break;
	case svc_midi_name:
	    strlcpy(h2_client.midi_name, MSG_ReadString(), sizeof(h2_client.midi_name));
	    H2_PlayMusic();
	    break;
	case svc_toggle_statbar:
	    break;
	case H2_svc_intermission:
	    H2_CL_SetupIntermission(MSG_ReadByte());
	    vid.recalc_refdef = 1;
	    break;
	case svc_set_view_flags:
	    h2_client.weaponflags |= MSG_ReadByte();
	    break;
	case svc_clear_view_flags:
	    h2_client.weaponflags &= ~MSG_ReadByte();
	    break;
	case svc_start_effect:
	    H2_CL_ParseEffect();
	    break;
	case svc_end_effect:
	    H2_CL_EndEffect();
	    break;
	case svc_plaque:
	    strlcpy(h2_client.plaque, H2_GetString(MSG_ReadShort() - 1),
		    sizeof(h2_client.plaque));
	    break;
	case svc_particle_explosion:
	    H2_ReadPlace(org);
	    i = MSG_ReadShort();
	    x = MSG_ReadShort();
	    H2_R_ColoredParticleExplosion(org, i, x, MSG_ReadShort());
	    break;
	case svc_set_view_tint:
	    h2_client.weaponshade = MSG_ReadByte();
	    break;
	default:
	    net_message = was;
	    Host_Error("Hexen II: the client was told %d", cmd);
	}
    }
    net_message = was;
    SZ_Clear(from);
}

/* ----------------------------------------------------------------------
 * What it sees
 * ------------------------------------------------------------------- */

entity_t *
H2_NewVisible(void)
{
    entity_t *ent;

    if (cl_numvisedicts >= MAX_VISEDICTS)
	return NULL;
    ent = &cl_visedicts[cl_numvisedicts++];
    memset(ent, 0, sizeof(*ent));
    ent->colormap = vid.colormap;
    return ent;
}

static void
H2_Light(const vec3_t at, float up, float radius, float seconds, int key)
{
    dlight_t *dl = CL_AllocDlight(key);

    VectorCopy(at, dl->origin);
    dl->origin[2] += up;
    dl->radius = radius;
    dl->die = seconds;
}

/* The trails that models leave */
static void
H2_Trail(entity_t *ent, vec3_t old, int num)
{
    const int flags = ent->model->flags;

    if (flags & H2_MF_GIB)
	H2_R_RocketTrail(old, ent->origin, rt_blood);
    else if (flags & H2_MF_ZOMGIB)
	H2_R_RocketTrail(old, ent->origin, rt_slight_blood);
    else if (flags & H2_MF_BLOODSHOT)
	H2_R_RocketTrail(old, ent->origin, rt_bloodshot);
    else if (flags & H2_MF_TRACER)
	H2_R_RocketTrail(old, ent->origin, rt_tracer);
    else if (flags & H2_MF_TRACER2)
	H2_R_RocketTrail(old, ent->origin, rt_tracer2);
    else if (flags & H2_MF_ROCKET)
	H2_R_RocketTrail(old, ent->origin, rt_rocket_trail);
    else if (flags & H2_MF_FIREBALL) {
	H2_R_RocketTrail(old, ent->origin, rt_fireball);
	H2_Light(ent->origin, 0, 120.0f - Q_rand() % 20, 0.01f, num);
    } else if (flags & H2_MF_ACIDBALL) {
	H2_R_RocketTrail(old, ent->origin, rt_acidball);
	H2_Light(ent->origin, 0, 120.0f - Q_rand() % 20, 0.01f, num);
    } else if (flags & H2_MF_ICE)
	H2_R_RocketTrail(old, ent->origin, rt_ice);
    else if (flags & H2_MF_SPIT)
	H2_R_RocketTrail(old, ent->origin, rt_spit);
    else if (flags & H2_MF_SPELL)
	H2_R_RocketTrail(old, ent->origin, rt_spell);
    else if (flags & H2_MF_GRENADE)
	H2_R_RocketTrail(old, ent->origin, rt_smoke);
    else if (flags & H2_MF_TRACER3)
	H2_R_RocketTrail(old, ent->origin, rt_voor_trail);
    else if (flags & H2_MF_VORP_MISSILE)
	H2_R_RocketTrail(old, ent->origin, rt_vorpal);
    else if (flags & H2_MF_SET_STAFF)
	H2_R_RocketTrail(old, ent->origin, rt_setstaff);
    else if (flags & H2_MF_MAGICMISSILE) {
	if (!(Q_rand() & 3))
	    H2_R_RocketTrail(old, ent->origin, rt_magicmissile);
    } else if (flags & H2_MF_BONESHARD)
	H2_R_RocketTrail(old, ent->origin, rt_boneshard);
    else if (flags & H2_MF_SCARAB)
	H2_R_RocketTrail(old, ent->origin, rt_scarab);
}

/* The frame it is in, and the one it came from */
static void
H2_Pose(entity_t *ent, int frame, qboolean fresh)
{
    ent->currentframetime += (float)host_frametime;
    if (fresh) {
	ent->previousframe = ent->currentframe = (short)frame;
	ent->previousframetime = ent->currentframetime = 0;
    } else if (ent->currentframe != frame) {
	ent->previousframe = ent->currentframe;
	ent->currentframe = (short)frame;
	ent->previousframetime = ent->currentframetime;
	ent->currentframetime = 0;
    }
    ent->frame = frame;
}

/* A monster walks in steps, some ten or twenty a second: from where it was
 * to where it is, for r_lerpmove.  All else moves each frame. */
static void
H2_Step(entity_t *ent, const h2_edict_t *e, qboolean fresh)
{
    vec3_t way;

    ent->currentorigintime += (float)host_frametime;
    ent->currentanglestime += (float)host_frametime;
    VectorSubtract(e->v.origin, ent->currentorigin, way);
    if (fresh || e->v.movetype != H2_MOVETYPE_STEP || DotProduct(way, way) > 64 * 64) {
	VectorCopy(e->v.origin, ent->currentorigin);
	VectorCopy(e->v.angles, ent->currentangles);
	ent->previousorigintime = ent->currentorigintime = 0;
	ent->previousanglestime = ent->currentanglestime = 0;
	return;
    }
    if (!VectorCompare((float *)e->v.origin, ent->currentorigin)) {
	VectorCopy(ent->currentorigin, ent->previousorigin);
	VectorCopy(e->v.origin, ent->currentorigin);
	ent->previousorigintime = qmin(ent->currentorigintime, LERP_LONGEST);
	ent->currentorigintime = 0;
    }
    if (!VectorCompare((float *)e->v.angles, ent->currentangles)) {
	VectorCopy(ent->currentangles, ent->previousangles);
	VectorCopy(e->v.angles, ent->currentangles);
	ent->previousanglestime = qmin(ent->currentanglestime, LERP_LONGEST);
	ent->currentanglestime = 0;
    }
}

/* What light comes through of brushes and sprites (models have it their own
 * way): a third is theirs.  A sprite may be of another size too. */
static void
H2_Over(entity_t *ent)
{
    static hl_look_t looks[256];
    const qboolean over = (ent->drawflags & DRF_TRANSLUCENT) != 0;
    hl_look_t *look = &looks[ent->model->type == mod_sprite ? ent->scale : 0];

    ent->look = NULL;
    if (ent->model->type != mod_brush && ent->model->type != mod_sprite)
	return;
    if (!over && look == looks)
	return;
    look->scale = (look - looks) * 0.01f;
    if (over) {
	static hl_look_t shine[256];
	look = &shine[look - looks];
	look->scale = (look - shine) * 0.01f;
	look->rendermode = HL_RENDER_TEXTURE;
	look->alpha = 87;
	memset(look->color, 255, 3);
    }
    ent->look = look;
}

/* What of an edict every one that is drawn has */
void
H2_EntityLook(entity_t *ent, const h2_edict_t *e)
{
    ent->skinnum = (int)e->v.skin;
    ent->effects = (int)e->v.effects;
    ent->colormap = vid.colormap;
    ent->colorshade = (byte)(int)e->v.colormap;
    ent->scale = (byte)(int)(e->v.scale * 100.0f);
    ent->drawflags = (byte)(int)e->v.drawflags;
    ent->abslight = (byte)(int)(e->v.abslight * 255.0f);
    H2_Over(ent);
}

static void
H2_ShowEntity(int num, const h2_edict_t *e, model_t *m)
{
    entity_t *ent = &cl_entities[num];
    const qboolean fresh = h2_seen[num].model != (int)e->v.modelindex
	|| h2_seen[num].freetime != e->freetime;
    const int effects = (int)e->v.effects;
    vec3_t old;

    h2_seen[num].model = (int)e->v.modelindex;
    h2_seen[num].freetime = e->freetime;
    ent->model = m;
    ent->motion_id = num;
    H2_EntityLook(ent, e);
    if (fresh)
	VectorCopy(e->v.origin, old);
    else
	VectorCopy(ent->origin, old);
    VectorCopy(e->v.origin, ent->origin);
    VectorCopy(e->v.angles, ent->angles);
    if (fresh)
	ent->syncbase = m->synctype == ST_RAND ? (float)(Q_rand() & 0x7fff) / 0x7fff : 0;
    H2_Pose(ent, (int)e->v.frame, fresh);
    H2_Step(ent, e, fresh);

    if (effects & H2_EF_DARKFIELD)
	H2_R_DarkFieldParticles(ent);
    if (effects & EF_MUZZLEFLASH) {
	vec3_t f, r, u, at;
	AngleVectors(ent->angles, f, r, u);
	VectorMA(ent->origin, 18, f, at);
	H2_Light(at, 16, 200.0f + (Q_rand() & 31), 0.1f, num);
    }
    if (effects & EF_BRIGHTLIGHT)
	H2_Light(ent->origin, 16, 400.0f + (Q_rand() & 31), 0.001f, num);
    if (effects & EF_DIMLIGHT)
	H2_Light(ent->origin, 0, 200.0f + (Q_rand() & 31), 0.001f, num);
    if (effects & H2_EF_LIGHT)
	H2_Light(ent->origin, 0, 200, 0.001f, num);
    H2_Trail(ent, old, num);
    if (num == cl.viewentity || (effects & H2_EF_NODRAW))
	return;
    if (cl_numvisedicts < MAX_VISEDICTS)
	cl_visedicts[cl_numvisedicts++] = *ent;
}

/* The player himself, and the eyes that he sees with */
static void
H2_PlayerState(void)
{
    entity_t *ent = &cl_entities[1];
    int i;

    cl.viewentity = 1;
    VectorCopy(h2_me.origin, ent->origin);
    VectorCopy(h2_me.angles, ent->angles);
    ent->colormap = vid.colormap;
    VectorCopy(h2_me.velocity, cl.velocity);
    cl.viewheight = h2_me.view_ofs[2];
    cl.idealpitch = h2_me.idealpitch;
    cl.onground = ((int)h2_me.flags & H2_FL_ONGROUND) != 0;
    cl.inwater = h2_me.waterlevel >= 2;
    for (i = 0; i < 3; i++)
	cl.punchangle[i] = h2_me.punchangle[i];
    cl.stats[STAT_HEALTH] = (int)h2_me.health;
    cl.stats[STAT_MONSTERS] = (int)*h2_sv_globals.killed_monsters;
    cl.stats[STAT_SECRETS] = (int)*h2_sv_globals.found_secrets;
    cl.stats[STAT_TOTALMONSTERS] = (int)*h2_sv_globals.total_monsters;
    cl.stats[STAT_TOTALSECRETS] = (int)*h2_sv_globals.total_secrets;
    cl.paused = h2_sv.paused;

    if (h2_me.cameramode) {
	h2_edict_t *e = H2_PROG_TO_EDICT((int)h2_me.cameramode);
	cl.viewentity = H2_NUM_FOR_EDICT(e);
	cl.viewheight = 0;
	VectorCopy(e->v.angles, cl.viewangles);
    }

    /* the weapon */
    i = cl.viewentity == 1 && h2_me.weaponmodel
	? H2_SV_ModelIndex(H2_PR_GetString(h2_me.weaponmodel)) : 0;
    cl.stats[STAT_WEAPON] = cl.stats[STAT_HEALTH] > 0 ? i : 0;
    cl.stats[STAT_WEAPONFRAME] = (int)h2_me.weaponframe;
    cl.viewent.scale = 0;
    cl.viewent.drawflags = (byte)h2_client.weaponflags;
    cl.viewent.colorshade = (byte)h2_client.weaponshade;
    cl.viewent.abslight = 0;
    cl.viewent.skinnum = 0;
}

static void
H2_Relink(void)
{
    const leafbits_t *pvs;
    const entity_t *view;
    vec3_t eye;
    int i, j;

    H2_PlayerState();
    cl_numvisedicts = 0;
    if (cl.viewentity != 1) {
	const h2_edict_t *e = H2_EDICT_NUM(cl.viewentity);
	VectorCopy(e->v.origin, cl_entities[cl.viewentity].origin);
	VectorCopy(e->v.angles, cl_entities[cl.viewentity].angles);
    }
    view = &cl_entities[cl.viewentity];
    VectorCopy(view->origin, eye);
    eye[2] += cl.viewheight;
    pvs = Mod_FatPVS(cl.worldmodel, eye);
    for (i = 1; i < h2_sv.num_edicts; i++) {
	const h2_edict_t *e = H2_EDICT_NUM(i);
	const int m = (int)e->v.modelindex;

	if (e->free || m <= 0 || m >= H2_MAX_MODELS || !h2_sv.models[m]
	    || (int)e->v.effects == H2_EF_NODRAW) {
	    h2_seen[i].model = 0;
	    continue;
	}
	for (j = 0; j < e->num_leafs; j++)
	    if (Mod_TestLeafBit(pvs, e->leafnums[j]))
		break;
	if (i > 1 && j == e->num_leafs)
	    continue;
	H2_ShowEntity(i, e, h2_sv.models[m]);
    }
}

/* Those that light comes through are drawn after all others */
static void
H2_Sort(void)
{
    static entity_t over[256];
    int i, n, count = 0;

    for (i = n = 0; i < cl_numvisedicts; i++) {
	const entity_t *e = &cl_visedicts[i];
	if (!e->model)
	    continue;
	if (count < H2_COUNT(over) && (e->look ? e->look->rendermode != HL_RENDER_NORMAL
				       : R_AliasMode(e) > ALIAS_HOLEY))
	    over[count++] = *e;
	else if (n++ != i)
	    cl_visedicts[n - 1] = *e;
    }
    memcpy(&cl_visedicts[n], over, count * sizeof(over[0]));
    cl_numvisedicts = n + count;
}

void
H2_CL_Read(void)
{
    int n;

    if (!h2_sv.active)
	return;
    cls.signon = SIGNONS;
    cls.state = ca_active;
    cl.oldtime = cl.time;
    cl.time = h2_sv.time;
    cl.mtime[1] = cl.mtime[0];
    cl.mtime[0] = h2_sv.time;

    H2_CL_Parse(&h2_svs.clients->message);
    H2_CL_Parse(&h2_sv.reliable_datagram);
    H2_CL_Parse(&h2_sv.datagram);
    H2_CL_Parse(&h2_svs.clients->datagram);

    H2_Relink();
    n = cl_numvisedicts;
    H2_CL_UpdateTEnts();
    H2_CL_UpdateEffects();
    for (; n < cl_numvisedicts; n++)
	if (cl_visedicts[n].model)
	    H2_Over(&cl_visedicts[n]);
    H2_Sort();
    H2_R_UpdateParticles();
    H2_R_LinkParticles();
}

/* ----------------------------------------------------------------------
 * What it does
 * ------------------------------------------------------------------- */

/* The light on what he holds.  (Not the renderer's: it need not run.) */
static int
H2_GunLight(void)
{
    vec3_t eye, d;
    float light;
    int i;

    VectorCopy(cl_entities[1].origin, eye);
    eye[2] += cl.viewheight;
    R_AnimateLight();
    light = (float)R_LightPoint(eye);
    if (light < 24)
	light = 24;
    for (i = 0; i < MAX_DLIGHTS; i++)
	if (cl_dlights[i].die > 0 && cl_dlights[i].radius > 0) {
	    VectorSubtract(eye, cl_dlights[i].origin, d);
	    if (cl_dlights[i].radius > Length(d))
		light += cl_dlights[i].radius - Length(d);
	}
    return light > 128 ? 128 : (int)light;
}

void
H2_CL_Move(void)
{
    h2_client_t *client = h2_svs.clients;
    h2_usercmd_t *to = &client->cmd;
    float faster;
    usercmd_t cmd;
    int impulse;

    memset(to, 0, sizeof(*to));
    if (!client->spawned)
	return;
    memset(&cmd, 0, sizeof(cmd));
    CL_BaseMove(&cmd);
    IN_Move(&cmd);
    cl.cmd = cmd;
    cl.viewangles[PITCH] = qclamp(cl.viewangles[PITCH], -70.0f, 80.0f);

    /* (he leans as he turns in the air) */
    if (h2_me.movetype == H2_MOVETYPE_FLY) {
	const float lean = cmd.sidemove < 0 ? -10.0f : cmd.sidemove > 0 ? 10.0f : 0;
	h2_roll += qclamp(lean - h2_roll, -60.0f * (float)host_frametime,
			  60.0f * (float)host_frametime);
    } else
	h2_roll = 0;
    cl.viewangles[ROLL] = h2_roll;

    if (h2_me.cameramode)
	memset(&cmd, 0, sizeof(cmd));
    else
	VectorCopy(cl.viewangles, client->edict->v.v_angle);
    /* he walks at 200 and sidles at 225, and runs at twice that but where he
     * is fast already; the core's keys and stick say how much of it */
    faster = h2_me.hasted > 0 ? h2_me.hasted : 1.0f;
    if (h2_me.hasted <= 1 && (cl_forwardspeed.value > 200) != ((in_speed.state & 1) != 0))
	faster *= 2.0f;
    if (in_speed.state & 1)
	faster /= cl_movespeedkey.value > 0 ? cl_movespeedkey.value : 1.0f;
    to->forwardmove = cmd.forwardmove * faster * 200 / qmax(cl_forwardspeed.value, 1.0f);
    to->sidemove = cmd.sidemove * faster * 225 / qmax(cl_sidespeed.value, 1.0f);
    to->upmove = cmd.upmove * faster;
    client->edict->v.button0 = (in_attack.state & 3) != 0;
    client->edict->v.button2 = (in_jump.state & 3) != 0;
    in_attack.state &= ~2;
    in_jump.state &= ~2;
    client->edict->v.flags2 = (float)(h2_crouch
				      ? (int)client->edict->v.flags2 | FL2_CROUCHED
				      : (int)client->edict->v.flags2 & ~FL2_CROUCHED);
    h2_crouch &= 1;
    impulse = H2_HudImpulse();
    if (!impulse) {
	impulse = in_impulse;
	in_impulse = 0;
    }
    if (impulse)
	client->edict->v.impulse = (float)impulse;
    client->edict->v.light_level = (float)H2_GunLight();
}

/* ----------------------------------------------------------------------
 * Save states
 * ------------------------------------------------------------------- */

void
H2_CL_State(state_t *st)
{
    h2_client_state_t *c = &h2_client;

    State_Word(st, &c->weaponflags);
    State_Word(st, &c->weaponshade);
    State_Word(st, &c->message_index);
    State_Word(st, &c->intermission_flags);
    State_Word(st, &c->intermission_next);
    State_String(st, c->intermission_pic, sizeof(c->intermission_pic));
    State_Word(st, &c->lasting_time);
    State_Word(st, &c->intermission_time);
    State_String(st, c->midi_name, sizeof(c->midi_name));
    State_String(st, c->plaque, sizeof(c->plaque));
    State_Bytes(st, c->inv_order, sizeof(c->inv_order));
    State_Range(st, &c->inv_count, 0, MAX_INVENTORY);
    State_Range(st, &c->inv_selected, -1, MAX_INVENTORY - 1);
    State_Range(st, &c->inv_first, -1, MAX_INVENTORY - 1);
    State_Word(st, &c->inv_seconds);
    State_Word(st, &c->chain);
    State_Word(st, &h2_crouch);
    State_Word(st, &h2_roll);
    State_Words(st, h2_seen, sizeof(h2_seen) / 4);
    H2_HudState(st);
    H2_EffectState(st);
}

/* (forget.h) */
void H2_ClientForget(void)
{
   FORGET(h2_client);
   FORGET(h2_seen);
   FORGET(h2_crouch);
   FORGET(h2_roll);
}
