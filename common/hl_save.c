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
/* hl_save.c -- saved games, and the way from one level of Half-Life to
 * the next and back
 *
 * The game library writes its entities into a buffer and makes them from
 * one again.  A level that is left is kept that way, for the way back; what
 * stood by the way out comes along: those entities are made a second time
 * in the new level, moved by where the same landmark is in both, and are
 * then gone from the old one.  A saved game is all the levels kept, with
 * the one that is played, and the game's notes that go for all of them.
 */

#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#include <compat/posix_string.h>
#include <file/file_path.h>
#include <streams/file_stream.h>

#include "forget.h"
#include "compat/strl.h"

#include "quakedef.h"
#include "cmd.h"
#include "common.h"
#include "console.h"
#include "hl_decal.h"
#include "hl_local.h"
#include "hl_net.h"
#include "host.h"
#include "savestate.h"
#include "screen.h"
#include "sound.h"

/* forward declarations */
int64_t rfread(void* buffer,
   size_t elem_size, size_t elem_count, RFILE* stream);
int64_t rfwrite(void const* buffer,
   size_t elem_size, size_t elem_count, RFILE* stream);
int rfclose(RFILE* stream);
char *rfgets(char *buffer, int maxCount, RFILE* stream);
RFILE* rfopen(const char *path, const char *mode);

#define SAVE_BUFFER (4 * 1024 * 1024)
#define SAVE_TOKENS 0xfff
#define SAVE_ID     (('V' << 24) | ('S' << 16) | ('L' << 8) | 'H')
#define SAVE_VERSION 2	/* 1: without what is on the walls */

typedef struct {
    int id, location, size, flags;
    char classname[64];
} hl_kept_t;

/* A level as it was left */
typedef struct hl_level_s {
    struct hl_level_s *next;
    char name[32];
    float time;
    int count;
    hl_kept_t *table;
    int size;
    char *data;
    int tokensize;
    char *tokens;		/* number (two bytes) and string, each */
    int connections;
    hl_connection_t levels[HL_CONNECTIONS];
    char styles[HL_STYLES][64];
    int marks;
    hl_place_t *places;		/* what is on its walls */
    int sum;			/* of all of it, for save states */
} hl_level_t;

static hl_level_t *hl_levels;
static char hl_lastsave[64];

static void
HL_FreeLevel(hl_level_t *l)
{
    if (!l)
	return;
    free(l->table);
    free(l->data);
    free(l->tokens);
    free(l->places);
    free(l);
}

void
HL_ForgetLevels(void)
{
    while (hl_levels) {
	hl_level_t *l = hl_levels;
	hl_levels = l->next;
	HL_FreeLevel(l);
    }
}

static int
HL_LevelSum(const hl_level_t *l)
{
    unsigned a = 5381;
    int i;

#define SUM(p, n) for (i = 0; i < (n); i++) a = a * 33 + (byte)(p)[i]
    SUM(l->name, 32);
    SUM((const char *)l->table, l->count * (int)sizeof(*l->table));
    SUM(l->data, l->size);
    SUM(l->tokens, l->tokensize);
    SUM((const char *)l->levels, (int)sizeof(l->levels));
    SUM((const char *)l->styles, (int)sizeof(l->styles));
    SUM((const char *)l->places, l->marks * (int)sizeof(*l->places));
#undef SUM
    a = (a & 0xffffffffu) ^ (unsigned)(l->count + l->size);
    return a ? (int)a : 1;
}

/* The levels that have been left, in a save state.  They only change with
 * the level: one that is the same stays as it is. */
void
HL_LevelsState(state_t *st)
{
    hl_level_t *l = hl_levels, **at = &hl_levels;
    int count = 0, i, head[6];

    for (; !st->loading && l; l = l->next)
	count++;
    State_Range(st, &count, 0, 256);
    for (i = 0, l = hl_levels; i < count && !st->failed; i++) {
	if (!st->loading) {
	    if (!l->sum)
		l->sum = HL_LevelSum(l);
	    head[0] = l->sum;
	    head[1] = l->count;
	    head[2] = l->size;
	    head[3] = l->tokensize;
	    head[4] = l->connections;
	    head[5] = l->marks;
	}
	State_Words(st, head, 6);
	if (st->failed || head[1] < 0 || head[1] > HL_EDICTS || head[2] < 0
	    || head[2] > SAVE_BUFFER || head[3] < 0 || head[3] > 1024 * 1024
	    || head[4] < 0 || head[4] > HL_CONNECTIONS || head[5] < 0
	    || head[5] > HL_DECALS) {
	    st->failed = true;
	    break;
	}
	if (st->loading) {
	    l = *at;
	    if (l && l->sum == head[0] && l->count == head[1] && l->size == head[2]
		&& l->tokensize == head[3] && l->marks == head[5]) {
		/* (the bytes are over what they are already) */
	    } else {
		while (*at) {
		    hl_level_t *old = *at;
		    *at = old->next;
		    HL_FreeLevel(old);
		}
		l = (hl_level_t *)calloc(1, sizeof(*l));
		if (l) {
		    l->table = (hl_kept_t *)calloc((size_t)head[1] + 1, sizeof(*l->table));
		    l->data = (char *)calloc(1, (size_t)head[2] + 4);
		    l->tokens = (char *)calloc(1, (size_t)head[3] + 4);
		    l->places = (hl_place_t *)calloc((size_t)head[5] + 1, sizeof(*l->places));
		}
		if (!l || !l->table || !l->data || !l->tokens || !l->places) {
		    HL_FreeLevel(l);
		    st->failed = true;
		    break;
		}
		*at = l;
	    }
	    l->sum = head[0];
	    l->count = head[1];
	    l->size = head[2];
	    l->tokensize = head[3];
	    l->connections = head[4];
	    l->marks = head[5];
	}
	State_String(st, l->name, sizeof(l->name));
	State_Word(st, &l->time);
	State_Words(st, l->table, l->count * (int)(sizeof(*l->table) / 4));
	State_Bytes(st, l->data, l->size);
	State_Bytes(st, l->tokens, l->tokensize);
	State_Words(st, l->levels, (int)(sizeof(l->levels) / 4));
	State_Bytes(st, l->styles, (int)sizeof(l->styles));
	State_Words(st, l->places, l->marks * (int)(sizeof(*l->places) / 4));
	if (st->loading) {
	    int j;
	    for (j = 0; j < l->count; j++)
		l->table[j].classname[63] = 0;
	    for (j = 0; j < HL_STYLES; j++)
		l->styles[j][63] = 0;
	    for (j = 0; j < HL_CONNECTIONS; j++)
		l->levels[j].mapname[31] = l->levels[j].landmark[31] = 0;
	}
	at = &l->next;
	l = l->next;
    }
    while (st->loading && *at) {
	hl_level_t *old = *at;
	*at = old->next;
	HL_FreeLevel(old);
    }
    State_String(st, hl_lastsave, sizeof(hl_lastsave));
}

static hl_level_t *
HL_KeptLevel(const char *name)
{
    hl_level_t *l;

    for (l = hl_levels; l; l = l->next)
	if (!strcasecmp(l->name, name))
	    return l;
    return NULL;
}

static void
HL_KeepLevel(hl_level_t *l)
{
    hl_level_t **at;

    for (at = &hl_levels; *at; at = &(*at)->next)
	if (!strcasecmp((*at)->name, l->name)) {
	    hl_level_t *old = *at;
	    *at = old->next;
	    HL_FreeLevel(old);
	    break;
	}
    l->next = hl_levels;
    hl_levels = l;
}

/*
================
Writing
================
*/
static hl_savedata_t *
HL_BeginSave(int size, int tablecount)
{
    const uint32_t table = ((uint32_t)tablecount + 1) * sizeof(hl_entry_t);
    const uint32_t tokens = SAVE_TOKENS * sizeof(hl_ref_t);
    const hl_ref_t at = HL_GuestAlloc(sizeof(hl_savedata_t) + table + tokens
				      + (uint32_t)size + 16);
    hl_savedata_t *sd = (hl_savedata_t *)HL_At(at, sizeof(*sd));

    if (!sd)
	return NULL;
    sd->table = at + sizeof(*sd);
    sd->tokens = sd->table + table;
    sd->base = sd->tokens + tokens;
    sd->current = sd->base;
    sd->buffer_size = size;
    sd->token_count = SAVE_TOKENS;
    sd->table_count = tablecount;
    strlcpy(sd->mapname, hls.name, sizeof(sd->mapname));
    hl_globals.savedata = at;
    return sd;
}

static void
HL_EndSave(hl_savedata_t *sd)
{
    hl_globals.savedata = 0;
    HL_GuestFree(HL_Ref(sd));
}

/* What the library wrote, in memory of our own: it names things by
 * pointers that go with the level. */
static hl_entry_t *
HL_Table(const hl_savedata_t *sd)
{
    return (hl_entry_t *)HL_At(sd->table, ((size_t)sd->table_count + 1) * sizeof(hl_entry_t));
}

static hl_level_t *
HL_TakeLevel(const hl_savedata_t *sd)
{
    hl_level_t *l = (hl_level_t *)calloc(1, sizeof(*l));
    char *t;
    const hl_ref_t *tokens = (const hl_ref_t *)HL_At(sd->tokens, SAVE_TOKENS * 4);
    const hl_entry_t *table = HL_Table(sd);
    int i;

    if (!l)
	return NULL;
    if (sd->size < 0 || sd->size > sd->buffer_size) {
	free(l);
	return NULL;
    }
    strlcpy(l->name, sd->mapname, sizeof(l->name));
    l->time = sd->time;
    l->count = sd->table_count;
    l->size = sd->size;
    for (i = 0; i < sd->token_count; i++)
	if (tokens[i])
	    l->tokensize += 3 + (int)strlen(HL_StringAt(tokens[i]));
    l->table = (hl_kept_t *)calloc((size_t)l->count + 1, sizeof(*l->table));
    l->data = (char *)malloc((size_t)l->size + 1);
    l->tokens = (char *)malloc((size_t)l->tokensize + 1);
    if (!l->table || !l->data || !l->tokens) {
	HL_FreeLevel(l);
	return NULL;
    }
    memcpy(l->data, HL_At(sd->base, (size_t)l->size), (size_t)l->size);
    t = l->tokens;
    for (i = 0; i < sd->token_count; i++)
	if (tokens[i]) {
	    const char *s = HL_StringAt(tokens[i]);
	    size_t len = strlen(s) + 1;
	    t[0] = (char)(i & 255);
	    t[1] = (char)(i >> 8);
	    memcpy(t + 2, s, len);
	    t += 2 + len;
	}
    for (i = 0; i < l->count; i++) {
	const hl_entry_t *in = &table[i];
	hl_kept_t *out = &l->table[i];
	out->id = in->id;
	out->location = in->location;
	out->size = in->size;
	out->flags = in->flags;
	if (in->classname)
	    strlcpy(out->classname, HL_STRING(in->classname), sizeof(out->classname));
    }
    l->connections = sd->connection_count;
    if (l->connections < 0 || l->connections > HL_CONNECTIONS)
	l->connections = 0;
    memcpy(l->levels, sd->levels, sizeof(l->levels));
    memcpy(l->styles, hls.styles, sizeof(l->styles));
    l->places = (hl_place_t *)calloc(HL_DECALS, sizeof(*l->places));
    if (l->places)
	l->marks = HL_KeepDecals(l->places);
    return l;
}

static hl_level_t *
HL_SaveLevel(void)
{
    hl_savedata_t *sd = HL_BeginSave(SAVE_BUFFER, hls.num_edicts);
    hl_entry_t *table;
    hl_level_t *l;
    int i;

    if (!sd)
	return NULL;
    table = HL_Table(sd);
    for (i = 0; i < sd->table_count; i++) {
	table[i].id = i;
	table[i].ent = HL_Ref((HL_Edict(i)));
    }
    /* which levels it leads to, and who stands by each way out */
    hl_game.parms_change_level();

    sd->time = (float)hls.time;
    for (i = 0; i < sd->table_count; i++) {
	hl_edict_t *e = (HL_Edict(i));
	sd->current_index = i;
	table[i].location = sd->size;
	table[i].size = 0;
	if (e->isfree || !EV1(e)->data)
	    continue;
	hl_game.save(e, sd);
	if (EV2(e)->flags & HL_FL_CLIENT)
	    table[i].flags |= HL_ENTRY_PLAYER;
    }
    hl_globals.time = (float)hls.time;
    l = HL_TakeLevel(sd);
    HL_EndSave(sd);
    return l;
}

/*
================
Reading
================
*/
static hl_savedata_t *
HL_GiveLevel(const hl_level_t *l)
{
    hl_savedata_t *sd = HL_BeginSave(l->size + l->tokensize + 16, l->count);
    char *t = l->tokens, *words;
    hl_entry_t *table;
    hl_ref_t *tokens;
    int i;

    if (!sd)
	return NULL;
    /* (its words go behind the data) */
    if (!sd->base)
	return NULL;
    table = HL_Table(sd);
    tokens = (hl_ref_t *)HL_At(sd->tokens, SAVE_TOKENS * 4);
    memcpy(HL_At(sd->base, (size_t)l->size), l->data, (size_t)l->size);
    words = (char *)HL_At(sd->base + (uint32_t)l->size + 8, (size_t)l->tokensize);
    memcpy(words, l->tokens, (size_t)l->tokensize);
    while (t + 3 <= l->tokens + l->tokensize) {
	const int n = (byte)t[0] | ((byte)t[1] << 8);
	if (n < SAVE_TOKENS)
	    tokens[n] = HL_Ref(words + (t + 2 - l->tokens));
	t += 3 + strlen(t + 2);
    }
    for (i = 0; i < l->count; i++) {
	const hl_kept_t *in = &l->table[i];
	hl_entry_t *out = &table[i];
	out->id = in->id;
	if (in->location < 0 || in->size < 0 || in->location > l->size
	    || in->size > l->size - in->location)
	    continue;
	out->location = in->location;
	out->size = in->size;
	out->flags = in->flags;
	out->classname = in->classname[0] ? HL_AllocString(in->classname) : 0;
    }
    sd->time = l->time;
    sd->use_landmark = true;
    sd->connection_count = l->connections;
    memcpy(sd->levels, l->levels, sizeof(sd->levels));
    strlcpy(sd->mapname, l->name, sizeof(sd->mapname));
    return sd;
}

static void
HL_GoTo(hl_savedata_t *sd, int i)
{
    sd->current_index = i;
    sd->size = HL_Table(sd)[i].location;
    sd->current = sd->base + (hl_ref_t)sd->size;
}

static void
HL_SweepKilled(void)
{
    int i;

    for (i = 2; i < hls.num_edicts; i++)
	if (!HL_Edict(i)->isfree && (EV2(HL_Edict(i))->flags & HL_FL_KILLME))
	    HL_FreeEdict((HL_Edict(i)));
}

/* Everything of a level that was left, where it was */
static qboolean
HL_RestoreLevel(const hl_level_t *l, qboolean player)
{
    hl_savedata_t *sd = HL_GiveLevel(l);
    int i, n;

    if (!sd)
	return false;
    hls.time = l->time;
    hl_globals.time = l->time;
    for (i = 0; i < HL_STYLES; i++)
	if (l->styles[i][0]) {
	    strlcpy(hls.styles[i], l->styles[i], sizeof(hls.styles[i]));
	    HL_ClientLightStyle(i, hls.styles[i]);
	}

    /* all of them first: they refer to each other */
    for (i = 0; i < sd->table_count; i++) {
	hl_entry_t *t = &HL_Table(sd)[i];
	hl_edict_t *e = NULL;
	if (!t->classname || !t->size || (t->flags & HL_ENTRY_REMOVED))
	    continue;
	if (t->id == 0)
	    e = hl_edicts;
	else if (t->id == 1) {
	    if (!player)
		continue;
	    e = HL_PLAYER;
	} else if (t->id > 1 && t->id < HL_EDICTS) {
	    /* (the places are kept: who was made first moves first) */
	    while (hls.num_edicts <= t->id) {
		HL_ClearEdict((HL_Edict(hls.num_edicts)));
		HL_Edict(hls.num_edicts)->isfree = true;
		hls.num_edicts++;
	    }
	    e = (HL_Edict(t->id));
	    e->isfree = false;
	}
	if (!e)
	    continue;
	t->ent = HL_Ref(HL_NamedEdict(e, t->classname));
	if (!t->ent && t->id > 1)
	    HL_FreeEdict(e);
    }
    /* The player as the last of them: with him the game looks for the doors
     * on its monsters' paths, by their models. */
    for (n = 0; n < sd->table_count * 2; n++) {
	hl_entry_t *t = &HL_Table(sd)[i = n % sd->table_count];
	if (!t->ent || (t->id == 1) != (n >= sd->table_count))
	    continue;
	HL_GoTo(sd, i);
	if (hl_game.restore(HL_EdictAt(t->ent), sd, 0) < 0) {
	    EV2(HL_EdictAt(t->ent))->flags |= HL_FL_KILLME;
	    t->ent = 0;
	}
    }
    HL_EndSave(sd);
    HL_SweepKilled();
    HL_PutDecals(l->places, l->marks);
    for (i = 1; i < hls.num_edicts; i++)
	if (!HL_Edict(i)->isfree)
	    HL_LinkEdict((HL_Edict(i)), false);
    return true;
}

static void
HL_LandmarkOf(const hl_connection_t *levels, int count, const char *name, vec3_t org)
{
    int i;

    VectorCopy(vec3_origin, org);
    for (i = 0; i < count; i++)
	if (!strcmp(levels[i].landmark, name)) {
	    VectorCopy(levels[i].origin, org);
	    return;
	}
}

static qboolean
HL_InSolid(hl_edict_t *e)
{
    vec3_t middle;

    /* (what is tied to somebody is where he is) */
    if (EV2(e)->movetype == HL_MOVE_FOLLOW && HL_EdictAt(EV2(e)->aiment))
	return false;
    VectorAdd(EV2(e)->absmin, EV2(e)->absmax, middle);
    VectorScale(middle, 0.5f, middle);
    return HL_PointContents(middle) == CONTENTS_SOLID;
}

/* What stood by the way out of a level next door comes in.  The player only
 * from the one he left. */
static void
HL_BringFrom(hl_level_t *l, const hl_savedata_t *here, const char *landmark,
	     qboolean player)
{
    hl_savedata_t *sd;
    unsigned mask = player ? HL_ENTRY_PLAYER : 0;
    vec3_t there;
    int i;

    for (i = 0; i < l->connections; i++)
	if (!strcasecmp(l->levels[i].mapname, hls.name))
	    mask |= 1u << i;
    if (!mask || !(sd = HL_GiveLevel(l)))
	return;
    sd->time = (float)hls.time;
    HL_LandmarkOf(here->levels, here->connection_count, landmark, sd->landmark_offset);
    HL_LandmarkOf(l->levels, l->connections, landmark, there);
    VectorSubtract(sd->landmark_offset, there, sd->landmark_offset);
    strlcpy(sd->landmark, landmark, sizeof(sd->landmark));

    for (i = 0; i < sd->table_count; i++) {
	hl_entry_t *t = &HL_Table(sd)[i];
	if (!t->classname || !t->size || !t->id || !((unsigned)t->flags & mask)
	    || (t->flags & HL_ENTRY_REMOVED))
	    continue;
	if (t->id == 1) {
	    HL_PLAYER->isfree = false;
	    t->ent = HL_Ref(HL_NamedEdict(HL_PLAYER, t->classname));
	} else {
	    hl_edict_t *e = HL_AllocEdict();
	    t->ent = HL_Ref(HL_NamedEdict(e, t->classname));
	    if (!t->ent)
		HL_FreeEdict(e);
	}
    }
    for (i = 0; i < sd->table_count; i++) {
	hl_entry_t *t = &HL_Table(sd)[i];
	hl_edict_t *e = HL_EdictAt(t->ent);
	if (!e || e->isfree)
	    continue;
	HL_GoTo(sd, i);
	if (t->flags & HL_ENTRY_GLOBAL) {
	    /* it is here too: it goes on as it was there */
	    if (hl_game.restore(e, sd, 1) <= 0)
		EV2(e)->flags |= HL_FL_KILLME;
	    if (t->id > 1)
		EV2(e)->flags |= HL_FL_KILLME;
	} else if (hl_game.restore(e, sd, 0) < 0)
	    EV2(e)->flags |= HL_FL_KILLME;
	else {
	    HL_LinkEdict(e, false);
	    if (t->id > 1 && HL_InSolid(e))
		EV2(e)->flags |= HL_FL_KILLME;	/* that is not here */
	    else {
		l->table[i].flags = HL_ENTRY_REMOVED;
		l->sum = 0;
	    }
	}
	HL_SweepKilled();
    }
    HL_EndSave(sd);
}

qboolean
HL_ChangeLevel(const char *map, const char *spot, qboolean landmark)
{
    char from[64], to[64], mark[64];
    hl_level_t *kept;
    static hl_savedata_t here;
    hl_savedata_t *there;
    int i, j;
    qboolean back = false;

    strlcpy(from, hls.name, sizeof(from));
    strlcpy(to, map, sizeof(to));
    strlcpy(mark, spot, sizeof(mark));
    SCR_BeginLoadingPlaque();
    if (!landmark)
	return HL_StartMap(to);

    hl_globals.msg_entity = 1;	/* (it is asked whether this is going on) */
    kept = HL_SaveLevel();
    if (!kept)
	Host_Error("Half-Life: no memory to leave %s", from);
    HL_KeepLevel(kept);

    if (!HL_LoadWorld(to, mark))
	Host_Error("Half-Life: no way from %s to %s", from, to);
    kept = HL_KeptLevel(to);
    if (kept)
	back = HL_RestoreLevel(kept, false);
    if (!back)
	HL_SpawnEntities(hls.worldmodel->entities);

    there = HL_BeginSave(0, 0);
    if (!there)
	Host_Error("Half-Life: no memory to enter %s", to);
    there->table = 0;		/* (only where one can go from here) */
    hl_game.parms_change_level();
    here = *there;
    HL_EndSave(there);
    here.connection_count = here.connection_count < 0 ? 0
	: here.connection_count > HL_CONNECTIONS ? HL_CONNECTIONS : here.connection_count;
    for (i = 0; i < here.connection_count; i++) {
	hl_level_t *l = HL_KeptLevel(here.levels[i].mapname);
	for (j = 0; j < i; j++)
	    if (!strcasecmp(here.levels[j].mapname, here.levels[i].mapname))
		break;
	if (j < i || !l)
	    continue;
	HL_BringFrom(l, &here, mark, !strcasecmp(l->name, from));
    }
    if (!EV1(HL_PLAYER)->data) {
	/* no way back leads here, and the player comes all the same */
	kept = HL_KeptLevel(from);
	if (kept)
	    HL_BringFrom(kept, &here, mark, true);
    }
    if (HL_CvarValue("sv_newunit"))
	HL_ForgetLevels();	/* no way back from here */
    hl_globals.msg_entity = 0;
    HL_ActivateLevel(false);
    if (!EV1(HL_PLAYER)->data)
	(void)HL_PutPlayer(1, "loopback");
    HL_ClientBegin();
    return true;
}

/*
================
Files
================
*/
static qboolean
HL_SavePath(const char *name, char *path, size_t size)
{
    if (strstr(name, "..") || strchr(name, '/') || strchr(name, '\\'))
	return false;
    if (COM_JoinPath(path, size, com_savedir, '/', name) < 0)
	return false;
    COM_DefaultExtension(path, size, ".sav");
    return true;
}

static void HL_WriteInt(RFILE *f, int v) { v = LittleLong(v); rfwrite(&v, 1, 4, f); }

static int
HL_ReadInt(RFILE *f)
{
    int v = 0;

    if (rfread(&v, 1, 4, f) != 4)
	return -1;
    return LittleLong(v);
}

static void
HL_WriteLevel(RFILE *f, const hl_level_t *l)
{
    int i;

    rfwrite(l->name, 1, sizeof(l->name), f);
    rfwrite(&l->time, 1, 4, f);
    HL_WriteInt(f, l->count);
    HL_WriteInt(f, l->size);
    HL_WriteInt(f, l->tokensize);
    HL_WriteInt(f, l->connections);
    rfwrite(l->table, sizeof(*l->table), (size_t)l->count, f);
    rfwrite(l->data, 1, (size_t)l->size, f);
    rfwrite(l->tokens, 1, (size_t)l->tokensize, f);
    for (i = 0; i < l->connections; i++) {
	rfwrite(l->levels[i].mapname, 1, 32, f);
	rfwrite(l->levels[i].landmark, 1, 32, f);
	rfwrite(l->levels[i].origin, 1, sizeof(vec3_t), f);
    }
    rfwrite(l->styles, 1, sizeof(l->styles), f);
    HL_WriteInt(f, l->marks);
    rfwrite(l->places, sizeof(*l->places), (size_t)l->marks, f);
}

static hl_level_t *
HL_ReadLevel(RFILE *f, int version)
{
    hl_level_t *l = (hl_level_t *)calloc(1, sizeof(*l));
    qboolean ok;
    int i;

    if (!l)
	return NULL;
    ok = rfread(l->name, 1, sizeof(l->name), f) == (int64_t)sizeof(l->name);
    ok = ok && rfread(&l->time, 1, 4, f) == 4;
    l->count = HL_ReadInt(f);
    l->size = HL_ReadInt(f);
    l->tokensize = HL_ReadInt(f);
    l->connections = HL_ReadInt(f);
    if (!ok || l->count < 0 || l->count > HL_EDICTS || l->size < 0
	|| l->size > SAVE_BUFFER || l->tokensize < 0 || l->tokensize > 1024 * 1024
	|| l->connections < 0 || l->connections > HL_CONNECTIONS) {
	free(l);
	return NULL;
    }
    l->name[31] = 0;
    l->table = (hl_kept_t *)calloc((size_t)l->count + 1, sizeof(*l->table));
    l->data = (char *)calloc(1, (size_t)l->size + 1);
    l->tokens = (char *)calloc(1, (size_t)l->tokensize + 1);
    if (!l->table || !l->data || !l->tokens) {
	HL_FreeLevel(l);
	return NULL;
    }
    ok = rfread(l->table, sizeof(*l->table), (size_t)l->count, f) == l->count;
    ok = ok && rfread(l->data, 1, (size_t)l->size, f) == l->size;
    ok = ok && rfread(l->tokens, 1, (size_t)l->tokensize, f) == l->tokensize;
    for (i = 0; i < l->count; i++)
	l->table[i].classname[63] = 0;
    for (i = 0; i < l->connections; i++) {
	ok = ok && rfread(l->levels[i].mapname, 1, 32, f) == 32;
	ok = ok && rfread(l->levels[i].landmark, 1, 32, f) == 32;
	ok = ok && rfread(l->levels[i].origin, 1, sizeof(vec3_t), f)
	    == (int64_t)sizeof(vec3_t);
	l->levels[i].mapname[31] = l->levels[i].landmark[31] = 0;
    }
    ok = ok && rfread(l->styles, 1, sizeof(l->styles), f) == (int64_t)sizeof(l->styles);
    for (i = 0; i < HL_STYLES; i++)
	l->styles[i][63] = 0;
    if (version > 1) {
	l->marks = HL_ReadInt(f);
	if (l->marks < 0 || l->marks > HL_DECALS)
	    l->marks = 0, ok = false;
    }
    l->places = (hl_place_t *)calloc((size_t)l->marks + 1, sizeof(*l->places));
    ok = ok && l->places
	&& rfread(l->places, sizeof(*l->places), (size_t)l->marks, f) == l->marks;
    if (!ok) {
	HL_FreeLevel(l);
	return NULL;
    }
    return l;
}

/* The end of a saved game is what was heard and what was seen, as a save
 * state has it.  Games from before the one or the other have none, and it is
 * not missed by who does not know it. */
#define PART_SIZE (512 * 1024)
enum { PART_HEARD, PART_SEEN, PART_COUNT };
#define PART_VERSION 5		/* what they are written as: of STATE_VERSION */
typedef struct {
    state_t st;			/* no data: not there */
    int version;
} hl_part_t;

static void
HL_PartState(int which, state_t *st, int version)
{
    if (which == PART_HEARD)
	HL_HeardState(st, version);
    else
	HL_SeenState(st);
}

static void
HL_WriteParts(RFILE *f)
{
    state_t st;
    int i;

    for (i = 0; i < PART_COUNT; i++) {
	memset(&st, 0, sizeof(st));
	st.packed = true;
	st.size = PART_SIZE;
	st.data = (byte *)malloc(st.size);
	if (st.data)
	    HL_PartState(i, &st, PART_VERSION);
	if (!st.data || st.failed)
	    st.at = 0;
	HL_WriteInt(f, PART_VERSION);
	HL_WriteInt(f, (int)st.at);
	rfwrite(st.data, 1, st.at, f);
	free(st.data);
    }
}

/* Read before the file is closed, used once all of it stands again */
static void
HL_ReadParts(RFILE *f, hl_part_t *parts)
{
    int i;

    for (i = 0; i < PART_COUNT; i++) {
	state_t *st = &parts[i].st;
	const int version = HL_ReadInt(f), size = HL_ReadInt(f);

	if (version < 5 || version > PART_VERSION || size < 0 || size > PART_SIZE)
	    return;
	if (!size)
	    continue;
	parts[i].version = version;
	st->loading = st->packed = true;
	st->size = (size_t)size;
	st->data = (byte *)malloc(st->size);
	if (!st->data || rfread(st->data, 1, st->size, f) != size) {
	    free(st->data);
	    st->data = NULL;
	    return;
	}
    }
}

static void
HL_FreeParts(hl_part_t *parts)
{
    int i;

    for (i = 0; i < PART_COUNT; i++)
	free(parts[i].st.data);
}

qboolean
HL_SaveGame(const char *name)
{
    char path[MAX_OSPATH], comment[40];
    hl_level_t *l, *now, *notes = NULL;
    hl_savedata_t *sd;
    RFILE *f;
    int count = 0, i;

    if (!hls.active)
	return false;
    if (hl_net.maxplayers > 1) {
	Con_Printf("A game with others is not saved\n");
	return true;
    }
    /* (4: he looks through a camera, which is no end) */
    if (EV2(HL_PLAYER)->health <= 0 || (cl.intermission && cl.intermission != 4)
	|| HL_GuestParked()) {
	Con_Printf("Can't save now\n");
	return true;
    }
    if (!HL_SavePath(name, path, sizeof(path))) {
	Con_Printf("That is no name for a saved game\n");
	return true;
    }
    /* (in the same line Quake's menu reads of its own) */
    snprintf(comment, sizeof(comment), "%-21.21s %3d:%02d", hls.name,
	     (int)hls.time / 60, (int)hls.time % 60);
    for (i = 0; comment[i]; i++)
	if (comment[i] == ' ')
	    comment[i] = '_';

    now = HL_SaveLevel();
    if (now)
	HL_KeepLevel(now);
    sd = HL_BeginSave(65536 * 4, 0);
    if (sd) {
	sd->time = (float)hls.time;
	hl_game.save_global(sd);
	notes = HL_TakeLevel(sd);
	HL_EndSave(sd);
    }
    f = now && notes ? rfopen(path, "wb") : NULL;
    if (!f) {
	Con_Printf("ERROR: couldn't write %s\n", path);
	HL_FreeLevel(notes);
	return true;
    }
    {
	char head[64];
	snprintf(head, sizeof(head), "%i\n%s\n", 5, comment);
	rfwrite(head, 1, strlen(head), f);
    }
    HL_WriteInt(f, SAVE_ID);
    HL_WriteInt(f, SAVE_VERSION);
    rfwrite(hls.name, 1, sizeof(hls.name), f);
    HL_WriteInt(f, (int)HL_CvarValue("skill"));
    for (l = hl_levels; l; l = l->next)
	count++;
    HL_WriteInt(f, count);
    HL_WriteLevel(f, notes);
    for (l = hl_levels; l; l = l->next)
	HL_WriteLevel(f, l);
    HL_WriteInt(f, hls.view && !hls.view->isfree ? HL_NUM(hls.view) : 0);
    HL_WriteParts(f);
    rfclose(f);
    HL_FreeLevel(notes);
    strlcpy(hl_lastsave, name, sizeof(hl_lastsave));
    Con_Printf("Game saved.\n");
    return true;
}

qboolean
HL_LastSave(char *name, size_t size)
{
    char path[MAX_OSPATH];

    if (hl_lastsave[0])
	strlcpy(name, hl_lastsave, size);
    else {
	strlcpy(name, "quick", size);
	if (!HL_SavePath("quick", path, sizeof(path)) || !path_is_valid(path)) {
	    name[0] = 0;
	    return false;
	}
    }
    return true;
}

qboolean
HL_LoadGame(const char *name)
{
    char path[MAX_OSPATH], line[128], map[64];
    hl_level_t *notes, *l;
    hl_savedata_t *sd;
    RFILE *f;
    int count, i, skill_now, version, view;
    hl_part_t parts[PART_COUNT];

    memset(parts, 0, sizeof(parts));
    if (!HL_SavePath(name, path, sizeof(path)) || !(f = rfopen(path, "rb")))
	return false;
    if (!rfgets(line, sizeof(line), f) || !rfgets(line, sizeof(line), f)
	|| HL_ReadInt(f) != SAVE_ID) {
	rfclose(f);
	return false;		/* (one of Quake's) */
    }
    version = HL_ReadInt(f);
    if (version < 1 || version > SAVE_VERSION || rfread(map, 1, sizeof(map), f) != 64) {
	rfclose(f);
	Con_Printf("%s is of another version\n", name);
	return true;
    }
    map[63] = 0;
    skill_now = HL_ReadInt(f);
    count = HL_ReadInt(f);
    notes = HL_ReadLevel(f, version);
    if (!notes || count < 1 || count > 256 || !HL_OpenForLoad(map)) {
	rfclose(f);
	HL_FreeLevel(notes);
	Con_Printf("%s can't be loaded\n", name);
	return true;
    }
    SCR_BeginLoadingPlaque();
    HL_ForgetLevels();
    for (i = 0; i < count; i++) {
	l = HL_ReadLevel(f, version);
	if (!l)
	    break;
	HL_KeepLevel(l);
    }
    view = i < count ? 0 : HL_ReadInt(f);	/* (an older one has none) */
    if (i == count)
	HL_ReadParts(f, parts);
    rfclose(f);
    l = HL_KeptLevel(map);
    if (i < count || !l) {
	HL_FreeLevel(notes);
	HL_ForgetLevels();
	HL_FreeParts(parts);
	Con_Printf("%s is damaged\n", name);
	return true;
    }

    (void)HL_NetStop();		/* (he is alone in it) */
    HL_ClientRoom(0);
    Cvar_SetValue("skill", (float)(skill_now - 1));
    if (hl_game.reset_global)
	hl_game.reset_global();
    if (!HL_LoadWorld(map, "")) {
	HL_FreeParts(parts);
	HL_FreeLevel(notes);
	return true;
    }
    sd = HL_GiveLevel(notes);
    if (sd) {
	hl_game.restore_global(sd);
	HL_EndSave(sd);
    }
    HL_FreeLevel(notes);
    HL_PLAYER->isfree = false;
    if (!HL_RestoreLevel(l, true)) {
	HL_FreeParts(parts);
	Host_Error("Half-Life: no memory to load %s", name);
    }
    if (view > 1 && view < hls.num_edicts && !HL_Edict(view)->isfree)
	hls.view = HL_Edict(view);
    HL_ActivateLevel(false);
    HL_ClientBegin();
    for (i = 0; i < PART_COUNT; i++) {
	if (!parts[i].st.data)
	    continue;
	HL_PartState(i, &parts[i].st, parts[i].version);
	if (parts[i].st.failed && i == PART_HEARD)
	    S_StopAllSounds(true);
    }
    HL_FreeParts(parts);
    strlcpy(hl_lastsave, name, sizeof(hl_lastsave));
    return true;
}

/* (forget.h) */
void HL_SaveForget(void)
{
   FORGET(hl_lastsave);
}
