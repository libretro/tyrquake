/*
Copyright (C) 2026 The libretro team

This program is free software; you can redistribute it and/or
modify it under the terms of the GNU General Public License
as published by the Free Software Foundation; either version 2
of the License, or (at your option) any later version.

See the GNU General Public License for more details.
*/
/* hl_local.h -- Half-Life's server: shared by its files
 *
 * hl_game.c   the game library, and what it calls
 * hl_world.c  who is where, and what is in the way
 * hl_phys.c   what moves, and the player
 * hl_save.c   saved games and changes of level
 * hl_client.c what of it is seen and heard
 */

#ifndef HL_LOCAL_H
#define HL_LOCAL_H

#include <stddef.h>

#include <retro_inline.h>

#include "quakedef.h"
#include "halflife.h"
#include "host.h"
#include "input.h"
#include "model.h"
#include "protocol.h"
#include "r_local.h"
#include "savestate.h"
#include "server.h"
#include "hl_api.h"
#include "hl_client.h"
#include "hl_studio.h"
#include "hl_server.h"

#define HL_EDICTS   1400
#define HL_MODELS   512
#define HL_SOUNDS   512
#define HL_EVENTS   256
#define HL_STYLES   64
#define HL_USERMSGS 256

typedef struct {
    qboolean active;		/* a level is being played */
    qboolean loading;		/* its entities are being made */
    qboolean paused;
    double time;
    int group_op;	/* 1: things of one group do not meet, 0: only those do */
    double seen_time;	/* when the game last looked for the player */
    const mleaf_t *seen_from;	/* and where he was then */
    float frametime;
    double player_time;	/* his own clock, in whole milliseconds */
    unsigned frames;
    char name[64], startspot[64];
    char mapfile[64];
    model_t *worldmodel;
    char models_name[HL_MODELS][MAX_QPATH];
    model_t *models[HL_MODELS];
    hl_ref_t given[HL_MODELS];	/* what the library has seen of them */
    char sounds_name[HL_SOUNDS][MAX_QPATH];
    char events_name[HL_EVENTS][MAX_QPATH];
    char styles[HL_STYLES][64];
    int num_edicts;

    /* asked for by the game, done between frames */
    char next_map[64], next_spot[64];
    qboolean next_landmark;
    char next_load[64];

    hl_edict_t *view;		/* seen through, when not the player */
} hl_server_t;

extern hl_server_t hls;
extern hl_edict_t *hl_edicts;
extern hl_globals_t *hl_globals_at;
#define hl_globals (*hl_globals_at)
extern hl_gamefuncs_t hl_game;
extern hl_engine_t hl_engine;
extern hl_newfuncs_t hl_game_new;
extern hl_movevars_t *hl_movevars_at;
#define hl_movevars (*hl_movevars_at)
extern char *hl_physinfo, *hl_userinfo;	/* 256 each */

#define HL_STRING(s)  HL_StringAt(hl_globals.string_base + (hl_ref_t)(s))
extern hl_layout_t hl_layout;
extern hl_ent3_t *hl_thirds;	/* where the library has none */

static INLINE hl_edict_t *
HL_Edict(int n)
{
    return (hl_edict_t *)(void *)((char *)hl_edicts + n * hl_layout.stride);
}

static INLINE int
HL_Num(const hl_edict_t *e)
{
    return (int)((const char *)e - (const char *)hl_edicts) / hl_layout.stride;
}

static INLINE short *
HL_Leafs(const hl_edict_t *e)
{
    return (short *)(void *)((char *)e + offsetof(hl_edict_t, leafnums));
}

/* The three runs of what an entity has */
static INLINE hl_ent1_t *
EV1(const hl_edict_t *e)
{
    return (hl_ent1_t *)(void *)((char *)e + hl_layout.first);
}

static INLINE hl_ent2_t *
EV2(const hl_edict_t *e)
{
    return (hl_ent2_t *)(void *)((char *)e + hl_layout.second);
}

static INLINE hl_ent3_t *
EV3(const hl_edict_t *e)
{
    return hl_layout.third ? (hl_ent3_t *)(void *)((char *)e + hl_layout.third)
	: &hl_thirds[HL_Num(e)];
}

#define HL_PLAYER     HL_Edict(1)
#define HL_NUM(e)     HL_Num(e)

/* hl_guest.c: the library, and the memory it shares with us.  A "ref" is
 * a pointer as it has them. */
qboolean HL_OpenGuest(const byte *file, int size);
void HL_CloseGuest(void);
qboolean HL_GuestLayout(void);
qboolean HL_MeetGuest(void);
qboolean HL_GuestBusy(void);	/* it is being run, or was stopped in it */
/* A think of the library's that was left in the middle, being long */
qboolean HL_GuestParked(void);
/* It wanted a program of its own run, which is who looks for its CD */
qboolean HL_GuestAskedForCD(void);
void HL_GuestGoOn(void);	/* some more of it */
void HL_GuestForget(void);
void HL_KeepPaths(const char *name, const byte *data, int size);
hl_ref_t HL_GuestAlloc(uint32_t size);
void HL_GuestState(state_t *st, const hl_ref_t *models, const uint32_t *sizes, int count);
int HL_GuestSum(void);		/* which library it is */
void HL_GuestFree(hl_ref_t at);
void *HL_At(hl_ref_t ref, size_t size);
const char *HL_StringAt(hl_ref_t ref);
hl_edict_t *HL_EdictAt(hl_ref_t ref);
hl_ref_t HL_Ref(const void *p);
hl_ref_t HL_RefCopy(const void *p, size_t size);
hl_ref_t HL_RefString(const char *s);
hl_ref_t HL_Symbol(const char *name);
const char *HL_SymbolName(hl_ref_t function);
int HL_GuestIgnores(hl_ref_t function, const hl_physent_t *pe);
void HL_GuestSpawn(hl_ref_t function, hl_edict_t *e);
hull_t *HL_HullOf(hl_ref_t given);	/* hl_phys.c: what hull_for_bsp gave */
#ifdef HL_API_FUNCS
void HL_GivePmFuncs(hl_playermove_t *pm, const hl_pmfuncs_t *f);
void HL_OwnMove(hl_playermove_t *move, const hl_pmfuncs_t *funcs);	/* hl_move.c */
#endif

/* hl_game.c */
hl_string_t HL_AllocString(const char *s);
hl_edict_t *HL_AllocEdict(void);
void HL_FreeEdict(hl_edict_t *e);
void HL_ClearEdict(hl_edict_t *e);
hl_edict_t *HL_NamedEdict(hl_edict_t *e, hl_string_t classname);
int HL_ModelIndex(const char *name, qboolean precache);
int HL_ModelFrames(int i);
float HL_CvarValue(const char *name);
void HL_BeginLevel(const char *map, const char *spot);
void HL_EndLevel(void);
qboolean HL_LoadWorld(const char *map, const char *spot);
void HL_SpawnEntities(const char *entities);
void HL_ActivateLevel(qboolean settle);
qboolean HL_PutPlayer(int num, const char *address);	/* false: he is not let in */
void HL_LocalInfo(char *info);
void HL_PlayerInfo(int num);	/* what he says of himself has changed */
void HL_PlayerCommand(int num, const char *line);
qboolean HL_OpenLibrary(void);
void HL_SetName(int kind, int index, const char *name);	/* see HL_NetName */
const char *HL_UserMessageName(int type);	/* NULL: there are no more */
void HL_InfoSet(char *info, const char *key, const char *value);
void HL_VecToAngles(const vec3_t v, vec3_t angles);
void HL_ServerCommandText(const char *text);
const char *HL_InfoValue(const char *info, const char *key);
int HL_RandomLong(int low, int high);
float HL_RandomFloat(float low, float high);
int HL_FileSize(const char *name);
char HL_TextureType(const char *name);
byte *HL_LoadFile(const char *name, int *length);	/* to be freed */
byte *HL_LoadFilePm(const char *name, int usehunk, int *length);
void HL_FreeFile(void *buffer);
char *HL_MemGets(byte *file, int size, int *pos, char *buf, int bufsize);

/* hl_world.c */
int SV_HullPointContents(hull_t *hull, int num, vec3_t p);
typedef struct {
    qboolean allsolid, startsolid, inopen, inwater;
    float fraction;
    vec3_t endpos, normal;
    float dist;
    hl_edict_t *ent;
    int hitgroup;
} hl_move_t;

#define HL_TRACE_NORMAL     0
#define HL_TRACE_NOMONSTERS 1
#define HL_TRACE_MISSILE    2
#define HL_TRACE_WORLDONLY  3
#define HL_TRACE_NOGLASS    0x100
#define HL_TRACE_BOXES      0x200	/* a model's box, not its parts */

void HL_ClearLinks(void);
void HL_WorldState(state_t *st);
void HL_LinkEdict(hl_edict_t *e, qboolean touch);
void HL_UnlinkEdict(hl_edict_t *e);
void HL_FindLeafs(hl_edict_t *e);
int HL_PointContents(const vec3_t p);
int HL_TruePointContents(const vec3_t p);
hl_move_t HL_Move(const vec3_t start, const vec3_t mins, const vec3_t maxs,
		  const vec3_t end, int type, hl_edict_t *skip);
hl_move_t HL_ClipTo(hl_edict_t *e, const vec3_t start, const vec3_t mins,
		    const vec3_t maxs, const vec3_t end, int type);
/* A line or a box through a hull that may be turned.  In: where to and from;
 * out: a fraction less than the one there is, if it is hit before. */
hull_t *HL_HullForSize(const model_t *m, const vec3_t size);
void HL_HullTrace(hull_t *hull, const vec3_t offset, const vec3_t angles,
		  const vec3_t start, const vec3_t end, hl_move_t *tr);
hull_t *HL_HullForBox(const vec3_t mins, const vec3_t maxs);
int HL_InHull(hull_t *hull, const vec3_t offset, const vec3_t angles, const vec3_t p);
const char *HL_TraceTexture(const model_t *m, const vec3_t origin,
			    const vec3_t angles, const vec3_t start, const vec3_t end);
hl_edict_t *HL_TestPosition(hl_edict_t *e);
void HL_EdictPose(const hl_edict_t *e, studiopose_t *pose);
qboolean HL_EdictBones(const hl_edict_t *e, bonemat_t *bones);

/* hl_phys.c */
void HL_Physics(void);
void HL_PhysicsInit(void);
void HL_PhysicsShutdown(void);
void HL_PhysicsState(state_t *st);
void HL_RunPlayer(hl_edict_t *e, const hl_usercmd_t *cmd);
void HL_MovePlayer(hl_edict_t *e, const hl_usercmd_t *cmd);
qboolean HL_CheckBottom(hl_edict_t *e);
int HL_WalkMove(hl_edict_t *e, float yaw, float dist, int mode);
void HL_MoveToOrigin(hl_edict_t *e, const float *goal, float dist, int mode);
void HL_ChangeAngle(hl_edict_t *e, int axis, float ideal, float speed);

/* hl_save.c */
qboolean HL_OpenForLoad(const char *map);
void HL_LevelsState(state_t *st);
/* Another game than before: what goes with him from level to level, as how the
 * place sounds that he is in (snd_room.h), does not */
void HL_ClientAnew(void);
void HL_ClientMoreState(state_t *st, int version);
void HL_HeardState(state_t *st, int version);
void HL_SeenState(state_t *st);
void HL_ParkState(state_t *st);
void HL_ForgetLevels(void);
qboolean HL_LastSave(char *name, size_t size);
qboolean HL_ChangeLevel(const char *map, const char *spot, qboolean landmark);

/* hl_client.c */
void HL_ClientInit(void);
void HL_ClientState(state_t *st);
void HL_ClientDropFiles(void);
void HL_ClientNewMap(void);
void HL_ClientBegin(void);
void HL_ClientMove(hl_usercmd_t *cmd, int msec);
void HL_ClientMessage(int type, const byte *data, int size);
void HL_ClientUserMessage(int type, const char *name, int size);
void HL_ClientPrecacheSound(const char *name);
void HL_ClientSound(int ent, int channel, const char *sample, const float *org,
		    float volume, float attenuation, int flags, int pitch);
unsigned HL_ClientWaveLength(const char *name);
void HL_ClientEvent(int flags, int ent, const char *name, const float *org,
		    const float *angles, float f1, float f2, int i1, int i2,
		    int b1, int b2);
void HL_ClientLightStyle(int style, const char *val);
void HL_ClientPlayerInfo(int num);

/* hl_decal.c */
int HL_ClientDecalIndex(const char *name);	/* -1: there is none */
void HL_ClientDecal(const float *org, int decal, int ent, qboolean lasting);

#endif /* HL_LOCAL_H */
