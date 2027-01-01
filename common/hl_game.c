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
/* hl_game.c -- plays Half-Life
 *
 * Its rules, monsters and weapons are in a library of the game's own
 * (dlls/hl.dll and its kin), which the player has with the game or builds
 * from Valve's SDK.  It is loaded as Half-Life's engine loads it and is no
 * part of this core: no line of it is here.  What it expects of an engine
 * was learnt from FTEQW's svhl_game.c; Xash3D was asked how the original
 * behaves where that has nothing.
 *
 * There is one player and no network in between: what the server has is
 * what the client sees (hl_client.c).
 */

#ifndef _GNU_SOURCE
#define _GNU_SOURCE		/* dladdr */
#endif

#include <math.h>
#include <stdarg.h>
#include <stddef.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#ifdef _WIN32
#include <windows.h>
#undef near
#undef far
#else
#include <dlfcn.h>
#endif

#include <compat/posix_string.h>
#include <file/file_path.h>
#include <streams/file_stream.h>

#include "forget.h"
#include "compat/strl.h"

#include "quakedef.h"
#include "snd_room.h"
#include "halflife.h"
#include "sound.h"
#include "client.h"
#include "cmd.h"
#include "common.h"
#include "console.h"
#include "hl_font.h"
#include "hl_hud.h"
#include "hl_net.h"
#include "net.h"
#include "hl_x86.h"
#include "host.h"
#include "keys.h"
#include "screen.h"
#include "sys.h"
#include "world.h"
#include "zone.h"

/* forward declarations */
int64_t rfread(void* buffer,
   size_t elem_size, size_t elem_count, RFILE* stream);
int64_t rfwrite(void const *buffer, size_t elem_size, size_t elem_count, RFILE *stream);
int rfclose(RFILE* stream);
int64_t rfseek(RFILE* stream, int64_t offset, int origin);
int64_t rftell(RFILE* stream);
char *rfgets(char *buffer, int maxCount, RFILE* stream);
RFILE* rfopen(const char *path, const char *mode);

hl_server_t hls;
hl_edict_t *hl_edicts;
hl_layout_t hl_layout;
static hl_ent3_t hl_thirds_mem[HL_EDICTS];
hl_ent3_t *hl_thirds = hl_thirds_mem;
hl_globals_t *hl_globals_at;
hl_gamefuncs_t hl_game;
hl_newfuncs_t hl_game_new;
hl_movevars_t *hl_movevars_at;
hl_engine_t hl_engine;
char *hl_physinfo, *hl_userinfo;
static int hl_num_usermsgs;
static char hl_usermsgs[HL_USERMSGS][32];

/* Strings live as long as a level; the game's own constants are named by
 * how far they are from here. */
#define HL_STRING_BYTES (2 * 1024 * 1024)
#define HL_STRING_HASH  1024
typedef struct hl_str_s { hl_ref_t next; char s[4]; } hl_str_t;
static char *hl_strings;
static int hl_strings_used;
static hl_ref_t hl_string_hash[HL_STRING_HASH];	/* from hl_strings on */

/*
===============================================================================

STRINGS, NUMBERS, VARIABLES

===============================================================================
*/
hl_string_t
HL_AllocString(const char *s)
{
    unsigned hash = 0;
    size_t len = strlen(s) + 1, bytes;
    const char *c;
    hl_str_t *n;
    char *o;

    for (c = s; *c; c++)
	hash = hash * 31u + (byte)*c;
    hash &= HL_STRING_HASH - 1;
    bytes = (offsetof(hl_str_t, s) + len + 7) & ~(size_t)7;
    if (hl_strings_used + (int)bytes > HL_STRING_BYTES) {
	Con_Printf("Half-Life: out of room for strings\n");
	return 0;
    }
    n = (hl_str_t *)(hl_strings + hl_strings_used);
    /* (a line's end is written as two letters) */
    for (c = s, o = n->s; *c; c++) {
	if (c[0] == '\\' && c[1] == 'n') {
	    *o++ = '\n';
	    c++;
	} else
	    *o++ = *c;
    }
    *o = 0;
    {
	hl_str_t *was;
	hl_ref_t at;
	for (at = hl_string_hash[hash]; at; at = was->next) {
	    was = (hl_str_t *)(hl_strings + at);
	    if (!strcmp(was->s, n->s))
		return (hl_string_t)(was->s - hl_strings);
	}
    }
    n->next = hl_string_hash[hash];
    hl_string_hash[hash] = (hl_ref_t)((char *)n - hl_strings);
    hl_strings_used += (int)bytes;
    return (hl_string_t)(n->s - hl_strings);
}

static void
HL_ClearStrings(void)
{
    memset(hl_string_hash, 0, sizeof(hl_string_hash));
    memset(hl_strings, 0, 16);
    hl_strings_used = 16;
    hl_globals.string_base = HL_Ref(hl_strings);
}

int
HL_RandomLong(int low, int high)
{
    unsigned range = (unsigned)(high - low) + 1u;
    unsigned r = ((unsigned)(Q_rand() & 0x7fff) << 15) | (unsigned)(Q_rand() & 0x7fff);

    return high <= low || !range ? low : low + (int)(r % range);
}

float
HL_RandomFloat(float low, float high)
{
    return low + (high - low) * (float)(Q_rand() & 0x7fff) * (1.0f / 32767.0f);
}

/* The game's variables, and those of the engine's it asks for */
static hl_ref_t hl_cvars;
static const char *const hl_engine_cvars[][2] = {
    { "sv_gravity", "800" }, { "sv_stopspeed", "100" },
    { "sv_maxspeed", "320" }, { "sv_accelerate", "10" },
    { "sv_airaccelerate", "10" }, { "sv_wateraccelerate", "10" },
    { "sv_friction", "4" }, { "edgefriction", "2" },
    { "sv_waterfriction", "1" }, { "sv_bounce", "1" },
    { "sv_stepsize", "18" }, { "sv_maxvelocity", "2000" },
    { "sv_zmax", "4096" }, { "sv_wateramp", "0" },
    { "sv_skyname", "desert" }, { "sv_rollangle", "0" },
    { "sv_rollspeed", "0" }, { "sv_skycolor_r", "0" },
    { "sv_skycolor_g", "0" }, { "sv_skycolor_b", "0" },
    { "sv_skyvec_x", "0" }, { "sv_skyvec_y", "0" },
    { "sv_skyvec_z", "0" }, { "sv_newunit", "0" },
    { "sv_spectatormaxspeed", "500" }, { "sv_cheats", "1" },
    { "sv_unlag", "1" },
    { "sv_aim", "1" }, { "sv_allow_autoaim", "1" },
    { "sv_clienttrace", "1" }, { "sv_clipmode", "0" },
    { "violence_hblood", "1" }, { "violence_ablood", "1" },
    { "violence_hgibs", "1" }, { "violence_agibs", "1" },
    { "skill", "1" }, { "deathmatch", "0" },
    { "coop", "0" }, { "teamplay", "0" },
    { "maxplayers", "1" }, { "developer", "0" },
    { "mp_footsteps", "1" }, { "hostname", "tyrquake" },
    { "pausable", "1" }, { "room_type", "0" },
    { "mapcyclefile", "mapcycle.txt" },
    { "servercfgfile", "" }, { "lservercfgfile", "" }
};

/* Where those last asked for are, by their names: many are asked for in every
 * frame.  None goes away but with all of them. */
static hl_ref_t hl_cvar_at[256];

static hl_cvar_t *
HL_FindCvar(const char *name)
{
    hl_ref_t at = hl_cvars, *known;
    unsigned hash = 0;
    int n;

    for (n = 0; name[n]; n++)
	hash = hash * 31 + (name[n] | 32);
    known = &hl_cvar_at[(hash ^ hash >> 8) & 255];
    if (*known) {
	hl_cvar_t *v = (hl_cvar_t *)HL_At(*known, sizeof(*v));
	if (!strcasecmp(HL_StringAt(v->name), name))
	    return v;
    }
    for (n = 0; at && n < 1000; n++) {
	hl_cvar_t *v = (hl_cvar_t *)HL_At(at, sizeof(*v));
	if (!strcasecmp(HL_StringAt(v->name), name)) {
	    *known = at;
	    return v;
	}
	at = v->next;
    }
    return NULL;
}

static void
HL_SetCvar(hl_cvar_t *v, const char *value)
{
    const size_t size = strlen(value) + 1;
    hl_ref_t s = HL_GuestAlloc((uint32_t)size);

    if (!s)
	return;
    memcpy(HL_At(s, size), value, size);
    /* (one of the game's own is not on the heap, and stays) */
    HL_GuestFree(v->string);
    v->string = s;
    v->value = Q_atof(value);
}

static void
HL_CvarRegister(hl_cvar_t *v)
{
    if (!v || HL_FindCvar(HL_StringAt(v->name)))
	return;
    HL_SetCvar(v, HL_StringAt(v->string));
    v->next = hl_cvars;
    hl_cvars = HL_Ref(v);
}

float
HL_CvarValue(const char *name)
{
    const hl_cvar_t *v = HL_FindCvar(name);

    return v ? v->value : Cvar_VariableValue(name);
}

static const char *
HL_CvarString(const char *name)
{
    const hl_cvar_t *v = HL_FindCvar(name);

    return v ? HL_StringAt(v->string) : Cvar_VariableString(name);
}

static void
HL_CvarSetString(const char *name, const char *value)
{
    hl_cvar_t *v = HL_FindCvar(name);

    if (v)
	HL_SetCvar(v, value);
}

static void
HL_CvarSetFloat(const char *name, float value)
{
    char s[32];

    snprintf(s, sizeof(s), "%g", value);
    HL_CvarSetString(name, s);
}

static void
HL_CvarDirectSet(hl_cvar_t *v, const char *value)
{
    if (v)
	HL_SetCvar(v, value ? value : "");
}

static void
HL_UpdateMovevars(void)
{
    hl_movevars.gravity = HL_CvarValue("sv_gravity");
    hl_movevars.stopspeed = HL_CvarValue("sv_stopspeed");
    hl_movevars.maxspeed = HL_CvarValue("sv_maxspeed");
    hl_movevars.spectatormaxspeed = 500;
    hl_movevars.accelerate = HL_CvarValue("sv_accelerate");
    hl_movevars.airaccelerate = HL_CvarValue("sv_airaccelerate");
    hl_movevars.wateraccelerate = HL_CvarValue("sv_wateraccelerate");
    hl_movevars.friction = HL_CvarValue("sv_friction");
    hl_movevars.edgefriction = HL_CvarValue("edgefriction");
    hl_movevars.waterfriction = HL_CvarValue("sv_waterfriction");
    hl_movevars.entgravity = 1;
    hl_movevars.bounce = HL_CvarValue("sv_bounce");
    hl_movevars.stepsize = HL_CvarValue("sv_stepsize");
    hl_movevars.maxvelocity = HL_CvarValue("sv_maxvelocity");
    hl_movevars.zmax = HL_CvarValue("sv_zmax");
    hl_movevars.footsteps = HL_CvarValue("mp_footsteps") != 0;
    hl_movevars.rollangle = HL_CvarValue("sv_rollangle");
    hl_movevars.rollspeed = HL_CvarValue("sv_rollspeed");
    strlcpy(hl_movevars.skyname, HL_CvarString("sv_skyname"), sizeof(hl_movevars.skyname));
}

/* \key\value\key\value */
const char *
HL_InfoValue(const char *info, const char *key)
{
    static char value[4][128];
    static int which;
    size_t len = strlen(key);

    which = (which + 1) & 3;
    value[which][0] = 0;
    while (info && *info == '\\') {
	const char *k = info + 1, *v, *end;
	v = strchr(k, '\\');
	if (!v)
	    break;
	end = strchr(v + 1, '\\');
	if (!end)
	    end = v + 1 + strlen(v + 1);
	if ((size_t)(v - k) == len && !strncmp(k, key, len)) {
	    size_t n = (size_t)(end - v - 1);
	    if (n >= sizeof(value[0]))
		n = sizeof(value[0]) - 1;
	    memcpy(value[which], v + 1, n);
	    value[which][n] = 0;
	    break;
	}
	info = end;
    }
    return value[which];
}

static void
HL_InfoRemove(char *info, const char *key)
{
    size_t len = strlen(key);
    char *at = info;

    while (*at == '\\') {
	char *v = strchr(at + 1, '\\'), *end;
	if (!v)
	    return;
	end = strchr(v + 1, '\\');
	if (!end)
	    end = v + 1 + strlen(v + 1);
	if ((size_t)(v - at - 1) == len && !strncmp(at + 1, key, len)) {
	    memmove(at, end, strlen(end) + 1);
	    return;
	}
	at = end;
    }
}

void
HL_InfoSet(char *info, const char *key, const char *value)
{
    HL_InfoRemove(info, key);
    if (!*value)
	return;
    if (strlen(info) + strlen(key) + strlen(value) + 3 > 256)
	return;
    strcat(info, "\\");
    strcat(info, key);
    strcat(info, "\\");
    strcat(info, value);
}

/*
===============================================================================

FILES

===============================================================================
*/
static byte *HL_KeptPaths(const char *name, int *length);

/* The paths of a level that came without them, as the library made them, are
 * kept beside the saved games: behind a mark and what the level's file comes
 * to, for they are of no use to another. */
#define HL_PATHSMARK 0x31544150	/* "PAT1" */

static qboolean
HL_PathsFile(const char *name, char *path, size_t size)
{
    char stem[MAX_QPATH];
    int i;

    strlcpy(stem, name, sizeof(stem));
    for (i = 0; stem[i]; i++)
	if (stem[i] == '\\')
	    stem[i] = '/';
    if (strcasecmp(COM_FileExtension(stem), "nod"))
	return false;
    COM_StripExtension(stem);
    return COM_JoinPath(path, size, com_savedir, '/',
			va("maps/graphs/%s.paths", path_basename(stem))) >= 0;
}

static uint32_t
HL_LevelSum(const char *paths)
{
    char stem[MAX_QPATH];
    uint32_t sum = 2166136261u;
    byte *level;
    int size, i;

    strlcpy(stem, path_basename(paths), sizeof(stem));
    COM_StripExtension(stem);
    level = HL_LoadFile(va("maps/%s.bsp", stem), &size);
    for (i = 0; level && i < size; i++)
	sum = (sum ^ level[i]) * 16777619u;
    free(level);
    return sum;
}

void
HL_KeepPaths(const char *name, const byte *data, int size)
{
    static char path[MAX_OSPATH], dir[MAX_OSPATH];
    uint32_t head[2];
    RFILE *f;

    if (!HL_PathsFile(name, path, sizeof(path)))
	return;
    fill_pathname_parent_dir(dir, path, sizeof(dir));
    if (!path_is_directory(dir) && !path_mkdir(dir))
	return;
    head[0] = HL_PATHSMARK;
    head[1] = HL_LevelSum(path);
    if (!(f = rfopen(path, "wb")))
	return;
    rfwrite(head, 1, sizeof(head), f);
    rfwrite(data, 1, (size_t)size, f);
    rfclose(f);
}

static byte *
HL_KeptPaths(const char *name, int *length)
{
    static char path[MAX_OSPATH];
    uint32_t head[2];
    byte *data = NULL;
    int64_t size;
    RFILE *f;

    if (!HL_PathsFile(name, path, sizeof(path)) || !path_is_valid(path)
	|| !(f = rfopen(path, "rb")))
	return NULL;
    rfseek(f, 0, SEEK_END);
    size = rftell(f) - (int64_t)sizeof(head);
    rfseek(f, 0, SEEK_SET);
    if (size > 0 && size < (16 << 20)
	&& rfread(head, 1, sizeof(head), f) == (int64_t)sizeof(head)
	&& head[0] == HL_PATHSMARK && head[1] == HL_LevelSum(path)
	&& (data = (byte *)malloc((size_t)size + 1))) {
	if (rfread(data, 1, (size_t)size, f) == size) {
	    data[size] = 0;
	    if (length)
		*length = (int)size;
	} else {
	    free(data);
	    data = NULL;
	}
    }
    rfclose(f);
    return data;
}

byte *
HL_LoadFile(const char *name, int *length)
{
    int64_t len;
    byte *data = NULL;
    RFILE *f;
    char path[MAX_QPATH * 2];
    int i;

    strlcpy(path, name, sizeof(path));
    for (i = 0; path[i]; i++)
	if (path[i] == '\\')
	    path[i] = '/';
    len = COM_FOpenFile(path, &f);
    if (length)
	*length = 0;
    if (!f)
	return HL_KeptPaths(path, length);
    data = (byte *)malloc((size_t)len + 1);
    if (data && rfread(data, 1, (size_t)len, f) == len) {
	data[len] = 0;
	if (length)
	    *length = (int)len;
    } else {
	free(data);
	data = NULL;
    }
    rfclose(f);
    return data;
}

/* The same into the library's memory */
static byte *
HL_GiveFile(const char *name, int *length)
{
    int len;
    byte *data = HL_LoadFile(name, &len), *there = NULL;
    const hl_ref_t at = data ? HL_GuestAlloc((uint32_t)len + 1) : 0;

    if (at) {
	there = (byte *)HL_At(at, (size_t)len + 1);
	memcpy(there, data, (size_t)len);
    }
    free(data);
    if (length)
	*length = at ? len : 0;
    return there;
}

static void
HL_TakeFile(void *buffer)
{
    HL_GuestFree(HL_Ref(buffer));
}

byte *
HL_LoadFilePm(const char *name, int usehunk, int *length)
{
    (void)usehunk;
    return HL_GiveFile(name, length);
}

void
HL_FreeFile(void *buffer)
{
    HL_TakeFile(buffer);
}

int
HL_FileSize(const char *name)
{
    RFILE *f;
    int len = COM_FOpenFile(name, &f);

    if (!f) {
	byte *kept = HL_KeptPaths(name, &len);
	free(kept);
	return kept ? len : -1;
    }
    rfclose(f);
    return len;
}

char *
HL_MemGets(byte *file, int size, int *pos, char *buf, int bufsize)
{
    int n = 0;

    if (!file || !buf || *pos >= size || bufsize < 2)
	return NULL;
    while (*pos < size && n < bufsize - 1) {
	char c = (char)file[(*pos)++];
	buf[n++] = c;
	if (c == '\n')
	    break;
    }
    buf[n] = 0;
    return buf;
}

static struct { char name[13], type; } hl_surfs[512];	/* sound/materials.txt */
static int hl_numsurfs = -1;			/* -1: not read yet */

/* The letter sound/materials.txt has for a texture: 'C', concrete, for all
 * it does not have */
char
HL_TextureType(const char *name)
{
    int i;

    if (hl_numsurfs < 0) {
	char *text = (char *)HL_LoadFile("sound/materials.txt", NULL), *line, *next;
	hl_numsurfs = 0;
	for (line = text; line && *line && hl_numsurfs < 512; line = next) {
	    char type[4], tex[32];
	    next = strchr(line, '\n');
	    if (next)
		*next++ = 0;
	    if (line[0] == '/' || sscanf(line, "%3s %31s", type, tex) != 2)
		continue;
	    hl_surfs[hl_numsurfs].type = (char)(type[0] >= 'a' ? type[0] - 32 : type[0]);
	    strlcpy(hl_surfs[hl_numsurfs].name, tex, sizeof(hl_surfs[0].name));
	    hl_numsurfs++;
	}
	free(text);
    }
    for (i = 0; i < hl_numsurfs; i++)
	if (!strncasecmp(hl_surfs[i].name, name, 12))
	    return hl_surfs[i].type;
    return 'C';
}

static int
HL_CompareFileTime(char *a, char *b, int *cmp)
{
    /* (what the game would make anew is as new as it needs to be) */
    *cmp = 0;
    return HL_FileSize(a) >= 0 && HL_FileSize(b) >= 0;
}

static void
HL_GameDir(char *out)
{
    const char *dir = COM_HalfLifeDir(0);

    strcpy(out, dir ? path_basename(dir) : "valve");
}

/*
===============================================================================

THE LIBRARY

===============================================================================
*/
/* "dlls/hl" out of what liblist.gam says the library is called */
static void
HL_LibraryStem(const char *dir, char *out, size_t size)
{
    char path[MAX_OSPATH], line[256];
    RFILE *f;

    strlcpy(out, "hl", size);
    if (COM_JoinPath(path, sizeof(path), dir, '/', "liblist.gam") < 0)
	return;
    f = rfopen(path, "rb");
    if (!f)
	return;
    while (rfgets(line, sizeof(line), f)) {
	const char *data = COM_Parse(line);
	if (!data || strcasecmp(com_token, "gamedll"))
	    continue;
	if (COM_Parse(data) && com_token[0]) {
	    char *s = com_token, *c;
	    for (c = com_token; *c; c++)
		if (*c == '/' || *c == '\\')
		    s = c + 1;
	    strlcpy(out, s, size);
	    c = strrchr(out, '.');
	    if (c)
		*c = 0;
	}
	break;
    }
    rfclose(f);
}

static qboolean
HL_LibraryPath(int n, char *path, size_t size)
{
    const char *dir = COM_HalfLifeDir(n);
    char stem[64];

    path[0] = 0;
    if (!dir)
	return false;
    HL_LibraryStem(dir, stem, sizeof(stem));
    snprintf(path, size, "%s/dlls/%s.dll", dir, stem);
    if (!path_is_valid(path))
	path[0] = 0;
    return true;
}

qboolean
HL_HasLibrary(void)
{
#ifndef MSB_FIRST
    char path[MAX_OSPATH];
    int n;

    for (n = 0; HL_LibraryPath(n, path, sizeof(path)); n++)
	if (path[0])
	    return true;
#endif
    return false;
}

/* The library as it is on the disc: for 32 bit Windows, on every machine */
static byte *
HL_ReadLibrary(int *size)
{
    char path[MAX_OSPATH];
    int n;

    for (n = 0; HL_LibraryPath(n, path, sizeof(path)); n++) {
	int64_t len;
	byte *data;
	RFILE *f;
	f = path[0] ? rfopen(path, "rb") : NULL;
	if (!f)
	    continue;
	rfseek(f, 0, SEEK_END);
	len = rftell(f);
	rfseek(f, 0, SEEK_SET);
	data = len > 0 && len < 64 * 1024 * 1024 ? (byte *)malloc((size_t)len) : NULL;
	if (data && rfread(data, 1, (size_t)len, f) == len) {
	    rfclose(f);
	    Con_Printf("Half-Life's game: %s\n", path);
	    *size = (int)len;
	    return data;
	}
	free(data);
	rfclose(f);
    }
    return NULL;
}

static void HL_FillEngine(void);
static void HL_ServerExecute(void);

/* The library is gone, or will be: nothing is to be asked of it. */
static void
HL_DropGame(void)
{
    HL_CloseGuest();
    HL_ClientDropFiles();
    HL_NetForget();
    HL_PhysicsShutdown();
    hl_edicts = NULL;
    hl_globals_at = NULL;
    hl_movevars_at = NULL;
    hl_strings = NULL;
    hl_physinfo = hl_userinfo = NULL;
    hl_cvars = 0;
    memset(hl_cvar_at, 0, sizeof(hl_cvar_at));
    hl_num_usermsgs = 0;
    memset(&hl_game, 0, sizeof(hl_game));
    memset(&hl_game_new, 0, sizeof(hl_game_new));
}

/* Loads the library and says hello.  Once: it stays till the core goes, or
 * till it goes wrong. */
static qboolean
HL_OpenGame(void)
{
    static const uint32_t extra = 1024 + 4096;	/* the infos, a set of all */
    byte *file;
    hl_ref_t at;
    int i, size;
    qboolean ok;

    if (hl_edicts)
	return true;
    file = HL_ReadLibrary(&size);
    if (!file) {
	if (COM_HalfLifeDir(0))
	    Con_Printf("There is no game library in\n%s/dlls:\n"
		       "the level is played with Quake's rules.\n", COM_HalfLifeDir(0));
	return false;
    }
#ifdef MSB_FIRST
    ok = false;		/* what both read would be the wrong way round */
#else
    ok = HL_OpenGuest(file, size) && HL_GuestLayout();
#endif
    free(file);
    at = ok ? HL_GuestAlloc((uint32_t)(HL_EDICTS * hl_layout.stride) + HL_STRING_BYTES
			    + sizeof(hl_globals_t) + sizeof(hl_movevars_t) + extra) : 0;
    if (!at) {
#ifdef MSB_FIRST
	Con_Printf("It does not run on this machine\n");
#else
	Con_Printf("That is no game library\n");
#endif
	HL_DropGame();
	return false;
    }
    hl_edicts = (hl_edict_t *)HL_At(at, 1);
    at += (uint32_t)(HL_EDICTS * hl_layout.stride);
    hl_globals_at = (hl_globals_t *)HL_At(at, 1);
    at += sizeof(hl_globals_t);
    hl_movevars_at = (hl_movevars_t *)HL_At(at, 1);
    at += sizeof(hl_movevars_t);
    hl_physinfo = (char *)HL_At(at, 1);
    hl_userinfo = hl_physinfo + 256;
    memset(hl_userinfo + 512, 255, 4096);
    at += extra;
    hl_strings = (char *)HL_At(at, 1);

    HL_ClearStrings();
    HL_FillEngine();
    for (i = 0; i < (int)(sizeof(hl_engine_cvars) / sizeof(hl_engine_cvars[0])); i++) {
	const size_t len = strlen(hl_engine_cvars[i][0]) + 1;
	hl_cvar_t *v = (hl_cvar_t *)HL_At(HL_GuestAlloc(sizeof(*v)), sizeof(*v));
	v->name = HL_GuestAlloc((uint32_t)len);
	memcpy(HL_At(v->name, len), hl_engine_cvars[i][0], len);
	v->string = HL_RefString(hl_engine_cvars[i][1]);
	HL_CvarRegister(v);
    }
    if (!HL_MeetGuest()) {
	Con_Printf("That is no game library\n");
	HL_DropGame();
	return false;
    }
    hl_globals.maxclients = 1;
    hl_globals.maxentities = HL_EDICTS;
    hl_game.init();
    if (hl_game.register_encoders)
	hl_game.register_encoders();
    HL_ServerExecute();
    return true;
}

qboolean
HL_OpenLibrary(void)
{
    return HL_OpenGame();
}

/*
===============================================================================

ENTITIES

===============================================================================
*/
static qboolean
HL_IsEdict(const hl_edict_t *e)
{
    /* (they lie as far apart as the library has them, not the compiler) */
    return e >= hl_edicts && e < HL_Edict(HL_EDICTS);
}

void
HL_ClearEdict(hl_edict_t *e)
{
    const int serial = e->serial;

    memset(e, 0, (size_t)hl_layout.stride);
    memset(&hl_thirds[HL_NUM(e)], 0, sizeof(*hl_thirds));
    e->serial = serial + 1;
    EV2(e)->edict = HL_Ref(e);
}

hl_edict_t *
HL_AllocEdict(void)
{
    hl_edict_t *e;
    int i;

    for (i = hl_net.maxplayers + 1; i < hls.num_edicts; i++) {
	e = (HL_Edict(i));
	/* (one just gone is not taken again at once: who still knows it
	 * would take the new one for it) */
	if (e->isfree && (EV1(e)->freetime < 2 || hls.time - EV1(e)->freetime > 0.5)) {
	    HL_ClearEdict(e);
	    return e;
	}
    }
    if (i >= HL_EDICTS)
	Host_Error("Half-Life: no more than %d entities", HL_EDICTS);
    hls.num_edicts++;
    e = (HL_Edict(i));
    HL_ClearEdict(e);
    return e;
}

static void
HL_FreePrivate(hl_edict_t *e)
{
    if (!EV1(e)->data)
	return;
    if (hl_game_new.free_private)
	hl_game_new.free_private(e);
    HL_GuestFree(EV1(e)->data);
    EV1(e)->data = 0;
}

void
HL_FreeEdict(hl_edict_t *e)
{
    if (e->isfree)
	return;
    HL_UnlinkEdict(e);
    HL_FreePrivate(e);
    e->isfree = true;
    e->serial++;
    EV1(e)->freetime = (float)hls.time;
    EV2(e)->nextthink = -1;
    EV2(e)->model = 0;
    EV2(e)->modelindex = 0;
    EV2(e)->takedamage = 0;
    EV2(e)->solid = SOLID_NOT;
    EV2(e)->flags = 0;
    EV1(e)->classname = 0;
    EV2(e)->targetname = 0;
}

static void *
HL_AllocPrivate(hl_edict_t *e, int size)
{
    HL_FreePrivate(e);
    if (size > 0)
	EV1(e)->data = HL_GuestAlloc((uint32_t)size + 16);
    return HL_At(EV1(e)->data, 1);
}

/* An entity of a class: the library has a function by that name. */
hl_edict_t *
HL_NamedEdict(hl_edict_t *e, hl_string_t classname)
{
    hl_ref_t spawn;

    if (!e)
	e = HL_AllocEdict();
    EV1(e)->classname = classname;
    EV2(e)->edict = HL_Ref(e);
    spawn = HL_Symbol(HL_STRING(classname));
    if (!spawn) {
	Con_DPrintf("The game has no %s\n", HL_STRING(classname));
	EV2(e)->flags |= HL_FL_KILLME;
	return NULL;
    }
    HL_GuestSpawn(spawn, e);
    return e;
}

static hl_edict_t *
HL_CreateNamed(int classname)
{
    hl_edict_t *e = HL_AllocEdict();

    if (!HL_NamedEdict(e, classname)) {
	HL_FreeEdict(e);
	return NULL;
    }
    HL_HudWeapon(HL_STRING(classname));
    return e;
}

static hl_edict_t *
HL_EntOfOffset(int ofs)
{
    return (hl_edict_t *)((byte *)hl_edicts + ofs);
}

static int
HL_OffsetOfEnt(const hl_edict_t *e)
{
    return e ? (int)((const byte *)e - (const byte *)hl_edicts) : 0;
}

static int
HL_IndexOfEdict(const hl_edict_t *e)
{
    return e && HL_IsEdict(e) ? HL_NUM(e) : 0;
}

static hl_edict_t *
HL_EntOfIndex(int i)
{
    if (i < 0 || i >= HL_EDICTS)
	return NULL;
    if (i > 1 && (HL_Edict(i)->isfree || !EV1(HL_Edict(i))->data))
	return NULL;
    return i < hls.num_edicts ? (HL_Edict(i)) : NULL;
}

static hl_edict_t *
HL_EntOfIndexAll(int i)
{
    return i < 0 || i >= HL_EDICTS ? NULL : (HL_Edict(i));
}

static hl_edict_t *
HL_EntByVars(void *v)
{
    return v ? (hl_edict_t *)(void *)((char *)v - hl_layout.first
	- offsetof(hl_ent1_t, classname)) : NULL;
}

static void *
HL_VarsOfEnt(hl_edict_t *e)
{
    return e ? &EV1(e)->classname : NULL;
}

static void *
HL_PrivateData(hl_edict_t *e)
{
    return e ? HL_At(EV1(e)->data, 1) : NULL;
}

static hl_edict_t *
HL_FindByString(hl_edict_t *after, const char *field, const char *value)
{
#define FIELD(n) { #n, 0, offsetof(hl_ent2_t, n) }
    static const struct { const char *name; int first; size_t ofs; } fields[] = {
	{ "classname", 1, offsetof(hl_ent1_t, classname) },
	{ "globalname", 1, offsetof(hl_ent1_t, globalname) }, FIELD(model), FIELD(target),
	FIELD(targetname), FIELD(netname), FIELD(message), FIELD(noise),
	FIELD(noise1), FIELD(noise2), FIELD(noise3), FIELD(viewmodel),
	FIELD(weaponmodel)
    };
#undef FIELD
    size_t ofs = 0;
    int i;

    for (i = 0; i < (int)(sizeof(fields) / sizeof(fields[0])); i++)
	if (!strcmp(field, fields[i].name))
	    ofs = fields[i].ofs + (size_t)(fields[i].first ? hl_layout.first
					: hl_layout.second);
    if (!ofs || !value || !*value)
	return hl_edicts;
    for (i = after ? HL_NUM(after) + 1 : 0; i < hls.num_edicts; i++) {
	const hl_edict_t *e = (HL_Edict(i));
	hl_string_t s;
	if (e->isfree)
	    continue;
	s = *(const hl_string_t *)((const byte *)e + ofs);
	if (s && !strcmp(HL_STRING(s), value))
	    return (HL_Edict(i));
    }
    return hl_edicts;
}

static hl_edict_t *
HL_FindInSphere(hl_edict_t *after, const float *org, float rad)
{
    int i, j;

    for (i = after ? HL_NUM(after) + 1 : 1; i < hls.num_edicts; i++) {
	const hl_edict_t *e = (HL_Edict(i));
	float d = 0;
	if (e->isfree || !EV1(e)->classname)
	    continue;
	for (j = 0; j < 3; j++) {
	    float o = org[j] < EV2(e)->absmin[j] ? org[j] - EV2(e)->absmin[j]
		: org[j] > EV2(e)->absmax[j] ? org[j] - EV2(e)->absmax[j] : 0;
	    d += o * o;
	}
	if (d <= rad * rad)
	    return (HL_Edict(i));
    }
    return hl_edicts;
}

static const leafbits_t *
HL_PvsOf(const hl_edict_t *e)
{
    vec3_t eye;

    VectorAdd(EV1(e)->origin, EV2(e)->view_ofs, eye);
    return Mod_LeafPVS(hls.worldmodel, Mod_PointInLeaf(hls.worldmodel, eye));
}

static qboolean
HL_InPvs(const hl_edict_t *e, const leafbits_t *pvs)
{
    int i;

    if (e->num_leafs > hl_layout.leafs)
	return true;
    for (i = 0; i < e->num_leafs; i++)
	if (HL_Leafs(e)[i] >= 0 && Mod_TestLeafBit(pvs, HL_Leafs(e)[i]))
	    return true;
    return false;
}

static int hl_looked_from = 1;	/* one player after another, where there are more */

static hl_edict_t *
HL_FindClientInPvs(hl_edict_t *e)
{
    /* (where he was when he was last looked for: every tenth of a second) */
    hl_edict_t *p;
    vec3_t eye;
    int i;

    if (hl_net.maxplayers == 1)
	hl_looked_from = 1;
    else if (hls.time - hls.seen_time >= 0.1)
	for (i = 0; i < hl_net.maxplayers; i++) {
	    hl_looked_from = hl_looked_from % hl_net.maxplayers + 1;
	    if (!HL_Edict(hl_looked_from)->isfree && EV1(HL_Edict(hl_looked_from))->data)
		break;
	}
    p = HL_Edict(hl_looked_from);
    if (hls.time - hls.seen_time >= 0.1) {
	hls.seen_time = hls.time;
	hls.seen_from = NULL;
	if (!p->isfree && EV1(p)->data) {	/* (alive or not) */
	    VectorAdd(EV1(p)->origin, EV2(p)->view_ofs, eye);
	    hls.seen_from = Mod_PointInLeaf(hls.worldmodel, eye);
	}
    }
    if (!hls.seen_from || p->isfree || !EV1(p)->data)
	return hl_edicts;
    VectorAdd(EV1(e)->origin, EV2(e)->view_ofs, eye);
    return Mod_TestLeafBit(Mod_LeafPVS(hls.worldmodel, hls.seen_from),
			   (int)(Mod_PointInLeaf(hls.worldmodel, eye)
				 - hls.worldmodel->leafs) - 1)
	? p : hl_edicts;
}

static hl_edict_t *
HL_EntitiesInPvs(hl_edict_t *player)
{
    const leafbits_t *pvs = HL_PvsOf(player);
    hl_edict_t *chain = hl_edicts;
    int i;

    for (i = 1; i < hls.num_edicts; i++) {
	hl_edict_t *e = (HL_Edict(i)), *at = e;
	if (e->isfree)
	    continue;
	if (EV2(e)->movetype == HL_MOVE_FOLLOW && HL_EdictAt(EV2(e)->aiment))
	    at = HL_EdictAt(EV2(e)->aiment);
	if (HL_InPvs(at, pvs)) {
	    EV2(e)->chain = HL_Ref(chain);
	    chain = e;
	}
    }
    return chain;
}

/*
===============================================================================

MODELS AND PLACES

===============================================================================
*/
int
HL_ModelIndex(const char *name, qboolean precache)
{
    int i;

    if (!name || !*name)
	return 0;
    if (*name == '!')
	name++;
    for (i = 1; i < HL_MODELS && hls.models_name[i][0]; i++)
	if (!strcasecmp(hls.models_name[i], name))
	    return i;
    if (!precache)
	return 0;
    if (i == HL_MODELS)
	Host_Error("Half-Life: more than %d models", HL_MODELS);
    strlcpy(hls.models_name[i], name, sizeof(hls.models_name[i]));
    hls.models[i] = Mod_ForName(name, false);
    if (!hls.models[i])
	Con_DPrintf("%s is missing\n", name);
    if (hls.active)
	HL_NetName(0, i);
    return i;
}

static int HL_PrecacheModel(const char *name) { return HL_ModelIndex(name, true); }
static int HL_FindModel(const char *name) { return HL_ModelIndex(name, false); }

static int
HL_PrecacheSound(const char *name)
{
    int i;

    if (!name || !*name)
	return 0;
    if (*name == '!')
	return 0;		/* a sentence */
    for (i = 1; i < HL_SOUNDS && hls.sounds_name[i][0]; i++)
	if (!strcasecmp(hls.sounds_name[i], name))
	    return i;
    if (i == HL_SOUNDS) {
	Con_DPrintf("Half-Life: more than %d sounds\n", HL_SOUNDS);
	return 0;
    }
    strlcpy(hls.sounds_name[i], name, sizeof(hls.sounds_name[i]));
    HL_ClientPrecacheSound(name);
    if (hls.active)
	HL_NetName(1, i);
    return i;
}

static int
HL_PrecacheGeneric(const char *name)
{
    (void)name;
    return 1;
}

static unsigned short
HL_PrecacheEvent(int type, const char *name)
{
    int i;

    (void)type;
    for (i = 1; i < HL_EVENTS && hls.events_name[i][0]; i++)
	if (!strcasecmp(hls.events_name[i], name))
	    return (unsigned short)i;
    if (i == HL_EVENTS)
	return 0;
    strlcpy(hls.events_name[i], name, sizeof(hls.events_name[i]));
    if (hls.active)
	HL_NetName(2, i);
    return (unsigned short)i;
}

/* As who has the game says: 0 a model, 1 a sound, 2 an event */
void
HL_SetName(int kind, int i, const char *name)
{
    if (kind == 0) {
	strlcpy(hls.models_name[i], name, sizeof(hls.models_name[i]));
	hls.models[i] = Mod_ForName(name, false);
    } else if (kind == 1) {
	strlcpy(hls.sounds_name[i], name, sizeof(hls.sounds_name[i]));
	HL_ClientPrecacheSound(name);
    } else
	strlcpy(hls.events_name[i], name, sizeof(hls.events_name[i]));
}

static void
HL_SetSize(hl_edict_t *e, const float *mins, const float *maxs)
{
    VectorCopy(mins, EV2(e)->mins);
    VectorCopy(maxs, EV2(e)->maxs);
    VectorSubtract(maxs, mins, EV2(e)->size);
    HL_LinkEdict(e, false);
}

static void
HL_SetModel(hl_edict_t *e, const char *name)
{
    int i = HL_ModelIndex(name, hls.loading);

    EV2(e)->modelindex = i;
    EV2(e)->model = i ? HL_AllocString(hls.models_name[i]) : 0;
    if (i && hls.models[i] && hls.models[i]->type != mod_studio)
	HL_SetSize(e, hls.models[i]->mins, hls.models[i]->maxs);
    else
	HL_SetSize(e, vec3_origin, vec3_origin);
}

int
HL_ModelFrames(int i)
{
    const model_t *m = i > 0 && i < HL_MODELS ? hls.models[i] : NULL;

    /* (of a model: its bodies, not what it does) */
    return !m || m->type == mod_brush ? 1 : m->type == mod_studio ? Studio_Bodies(m)
	: m->numframes;
}

static void *
HL_ModelPtr(hl_edict_t *e)
{
    /* (a copy, made when it is first asked for) */
    const int n = e ? EV2(e)->modelindex : 0;
    const studio_t *st = n > 0 && n < HL_MODELS ? Studio_Data(hls.models[n]) : NULL;

    if (!st)
	return NULL;
    if (!hls.given[n]) {
	const size_t size = (size_t)st->hdr->length;
	hls.given[n] = HL_GuestAlloc((uint32_t)size);
	if (!hls.given[n])
	    Host_Error("Half-Life: no memory for models");
	memcpy(HL_At(hls.given[n], size), st->hdr, size);
    }
    return HL_At(hls.given[n], 1);
}

static bonemat_t hl_bones[STUDIO_BONES];

static void
HL_BonePosition(const hl_edict_t *e, int bone, float *org, float *angles)
{
    const studiohdr_t *hdr = (const studiohdr_t *)HL_ModelPtr((hl_edict_t *)e);
    int i;
    float *pitch = &EV1((hl_edict_t *)e)->angles[PITCH];
    qboolean have;

    /* (asked for a bone, the engine has a model look the other way) */
    *pitch = -*pitch;
    have = hdr && bone >= 0 && bone < hdr->numbones && HL_EdictBones(e, hl_bones);
    *pitch = -*pitch;
    if (have) {
	if (org)
	    for (i = 0; i < 3; i++)
		org[i] = hl_bones[bone][i][3];
    } else if (org)
	VectorCopy(EV1(e)->origin, org);
    if (angles)
	VectorCopy(vec3_origin, angles);
}

static void
HL_AttachmentOf(const hl_edict_t *e, int num, float *org, float *angles)
{
    const studio_t *st = EV2(e)->modelindex > 0 && EV2(e)->modelindex < HL_MODELS
	? Studio_Data(hls.models[EV2(e)->modelindex]) : NULL;

    if (org) {
	VectorCopy(EV1(e)->origin, org);
	if (st && HL_EdictBones(e, hl_bones))
	    Studio_Attachment(st, hl_bones, num, org);
    }
    if (angles)
	VectorCopy(vec3_origin, angles);
}

static void
HL_SetOrigin(hl_edict_t *e, const float *org)
{
    VectorCopy(org, EV1(e)->origin);
    HL_LinkEdict(e, false);
}

void
HL_VecToAngles(const vec3_t v, vec3_t angles)
{
    float yaw, pitch;

    if (!v[0] && !v[1]) {
	yaw = 0;
	pitch = v[2] > 0 ? 90.0f : 270.0f;
    } else {
	yaw = atan2f(v[1], v[0]) * (float)(180.0 / M_PI);
	if (yaw < 0)
	    yaw += 360;
	pitch = atan2f(v[2], sqrtf(v[0] * v[0] + v[1] * v[1])) * (float)(180.0 / M_PI);
	if (pitch < 0)
	    pitch += 360;
    }
    angles[0] = pitch;
    angles[1] = yaw;
    angles[2] = 0;
}

static void
HL_EngineVecToAngles(const float *v, float *angles)
{
    vec3_t in;

    VectorCopy(v, in);
    HL_VecToAngles(in, angles);
}

static float
HL_VecToYaw(const float *v)
{
    int yaw;

    if (!v[0] && !v[1])
	return 0;
    yaw = (int)(atan2(v[1], v[0]) * 180 / M_PI);	/* (whole ones) */
    return (float)(yaw < 0 ? yaw + 360 : yaw);
}

static void
HL_AngleVectors(const float *angles, float *f, float *r, float *u)
{
    vec3_t a, vf, vr, vu;

    VectorCopy(angles, a);
    AngleVectors(a, vf, vr, vu);
    if (f)
	VectorCopy(vf, f);
    if (r)
	VectorCopy(vr, r);
    if (u)
	VectorCopy(vu, u);
}

static void
HL_MakeVectors(const float *angles)
{
    HL_AngleVectors(angles, hl_globals.v_forward, hl_globals.v_right, hl_globals.v_up);
}

static void
HL_ChangeYaw(hl_edict_t *e)
{
    HL_ChangeAngle(e, YAW, EV2(e)->ideal_yaw, EV2(e)->yaw_speed);
}

static void
HL_ChangePitch(hl_edict_t *e)
{
    HL_ChangeAngle(e, PITCH, EV2(e)->idealpitch, EV2(e)->pitch_speed);
}

static int
HL_DropToFloor(hl_edict_t *e)
{
    vec3_t end;
    hl_move_t tr;

    VectorCopy(EV1(e)->origin, end);
    end[2] -= 256;
    tr = HL_Move(EV1(e)->origin, EV2(e)->mins, EV2(e)->maxs, end,
		 HL_TRACE_NORMAL, e);
    if (tr.allsolid)
	return -1;
    if (tr.fraction == 1)
	return 0;
    VectorCopy(tr.endpos, EV1(e)->origin);
    HL_LinkEdict(e, false);
    EV2(e)->flags |= HL_FL_ONGROUND;
    EV2(e)->groundentity = HL_Ref(tr.ent);
    return 1;
}

static int
HL_EntityIllum(hl_edict_t *e)
{
    if (HL_IsPlayer(HL_NUM(e)))
	return EV2(e)->light_level;
    return cl.worldmodel ? R_LightPoint(EV1(e)->origin) : 0;
}

/*
===============================================================================

TRACES

===============================================================================
*/
static void
HL_GiveTrace(const hl_move_t *in, hl_trace_t *out)
{
    out->allsolid = in->allsolid;
    out->startsolid = in->startsolid;
    out->inopen = in->inopen;
    out->inwater = in->inwater;
    out->fraction = in->fraction;
    VectorCopy(in->endpos, out->endpos);
    out->plane_dist = in->dist;
    VectorCopy(in->normal, out->plane_normal);
    out->ent = HL_Ref(in->ent);	/* (nobody's, when it hits nothing) */
    out->hitgroup = in->hitgroup;
}

static int
HL_TraceKind(int nomonsters)
{
    int type = nomonsters & 0x1ff;

    if (hl_globals.trace_flags & 1)
	type |= HL_TRACE_BOXES;
    hl_globals.trace_flags = 0;
    return type;
}

static void
HL_TraceLine(const float *v1, const float *v2, int nomonsters, hl_edict_t *skip,
	     hl_trace_t *tr)
{
    hl_move_t m = HL_Move(v1, vec3_origin, vec3_origin, v2, HL_TraceKind(nomonsters), skip);

    if (!m.ent)
	m.ent = hl_edicts;
    HL_GiveTrace(&m, tr);
}

static void
HL_TraceHull(const float *v1, const float *v2, int nomonsters, int hull,
	     hl_edict_t *skip, hl_trace_t *tr)
{
    const hull_t *h = &hls.worldmodel->hulls[hull < 0 || hull > 3 ? 0 : hull];
    hl_move_t m = HL_Move(v1, h->clip_mins, h->clip_maxs, v2, HL_TraceKind(nomonsters), skip);

    HL_GiveTrace(&m, tr);
}

static int
HL_TraceMonsterHull(hl_edict_t *e, const float *v1, const float *v2, int nomonsters,
		    hl_edict_t *skip, hl_trace_t *tr)
{
    hl_move_t m = HL_Move(v1, EV2(e)->mins, EV2(e)->maxs, v2, HL_TraceKind(nomonsters), skip);

    if (tr)
	HL_GiveTrace(&m, tr);
    return m.allsolid || m.fraction != 1;
}

static void
HL_TraceModel(const float *v1, const float *v2, int hull, hl_edict_t *e, hl_trace_t *tr)
{
    const hull_t *h = &hls.worldmodel->hulls[hull < 0 || hull > 3 ? 0 : hull];
    const int solid = EV2(e)->solid, movetype = EV2(e)->movetype;
    const model_t *m = hls.models[EV2(e)->modelindex];
    hl_move_t mv;

    if (m && m->type == mod_brush) {
	EV2(e)->solid = SOLID_BSP;
	EV2(e)->movetype = MOVETYPE_PUSH;
    }
    mv = HL_ClipTo(e, v1, h->clip_mins, h->clip_maxs, v2, HL_TraceKind(0));
    EV2(e)->solid = solid;
    EV2(e)->movetype = movetype;
    HL_GiveTrace(&mv, tr);
}

static const char *
HL_EngineTraceTexture(hl_edict_t *e, const float *v1, const float *v2)
{
    if (!e)
	e = hl_edicts;
    return HL_TraceTexture(EV2(e)->modelindex > 0 && EV2(e)->modelindex < HL_MODELS
			   ? hls.models[EV2(e)->modelindex] : NULL,
			   EV1(e)->origin, EV1(e)->angles, v1, v2);
}

static void
HL_TraceSphere(const float *v1, const float *v2, int nomonsters, float radius,
	       hl_edict_t *skip, hl_trace_t *tr)
{
    vec3_t mins, maxs;
    hl_move_t m;
    int i;

    for (i = 0; i < 3; i++) {
	mins[i] = -radius;
	maxs[i] = radius;
    }
    m = HL_Move(v1, mins, maxs, v2, HL_TraceKind(nomonsters), skip);
    HL_GiveTrace(&m, tr);
}

/* Where a thrown thing would come to: thrown in steps, and put back */
static void
HL_TraceToss(hl_edict_t *e, hl_edict_t *skip, hl_trace_t *out)
{
    vec3_t org, vel, move, end;
    hl_move_t tr;
    int i;

    VectorCopy(EV1(e)->origin, org);
    VectorCopy(EV1(e)->velocity, vel);
    memset(&tr, 0, sizeof(tr));
    for (i = 0; i < 200; i++) {
	vel[2] -= (EV2(e)->gravity ? EV2(e)->gravity : 1) * hl_movevars.gravity * 0.05f;
	VectorScale(vel, 0.05f, move);
	VectorAdd(org, move, end);
	tr = HL_Move(org, EV2(e)->mins, EV2(e)->maxs, end, HL_TRACE_NORMAL, e);
	VectorCopy(tr.endpos, org);
	if (tr.ent && tr.ent != skip)
	    break;
    }
    HL_GiveTrace(&tr, out);
}

static void
HL_AimVector(hl_edict_t *e, float speed, float *out)
{
    (void)e; (void)speed;
    VectorCopy(hl_globals.v_forward, out);
}

static int
HL_EnginePointContents(const float *p)
{
    vec3_t at;

    VectorCopy(p, at);
    return HL_PointContents(at);
}

/*
===============================================================================

MESSAGES

===============================================================================
*/
static byte hl_msg[2048];
static int hl_msg_size, hl_msg_type, hl_msg_dest;
static const hl_edict_t *hl_msg_to;

static void
HL_MessageBegin(int dest, int type, const float *org, hl_edict_t *e)
{
    (void)org;
    hl_msg_to = e;
    hl_msg_size = 0;
    hl_msg_type = type;
    hl_msg_dest = dest;
}

static void
HL_MessageEnd(void)
{
    const qboolean one = hl_msg_dest == 1 || hl_msg_dest == 8;

    if (hl_msg_type)
	HL_NetMessage(hl_msg_dest, hl_msg_type, hl_msg_to, hl_msg, hl_msg_size);
    if (hl_msg_type && hl_msg_dest != 9 /* (for who only watches) */
	&& (!one || !hl_msg_to || hl_msg_to == HL_PLAYER || hl_net.maxplayers == 1))
	HL_ClientMessage(hl_msg_type, hl_msg, hl_msg_size);
    hl_msg_type = 0;
}

static void
HL_WriteByte(int v)
{
    if (hl_msg_size < (int)sizeof(hl_msg))
	hl_msg[hl_msg_size++] = (byte)v;
}

static void
HL_WriteShort(int v)
{
    HL_WriteByte(v);
    HL_WriteByte(v >> 8);
}

static void
HL_WriteLong(int v)
{
    HL_WriteShort(v);
    HL_WriteShort(v >> 16);
}

static void HL_WriteAngle(float v) { HL_WriteByte((int)(v * 256 / 360) & 255); }
static void HL_WriteCoord(float v) { HL_WriteShort((int)(v * 8)); }

static void
HL_WriteString(const char *s)
{
    for (; s && *s; s++)
	HL_WriteByte(*s);
    HL_WriteByte(0);
}

static int
HL_RegUserMsg(const char *name, int size)
{
    int i;

    for (i = 0; i < hl_num_usermsgs; i++)
	if (!strcmp(hl_usermsgs[i], name))
	    return 64 + i;
    if (hl_num_usermsgs == 192)
	return 0;
    strlcpy(hl_usermsgs[i], name, sizeof(hl_usermsgs[i]));
    HL_ClientUserMessage(64 + i, hl_usermsgs[i], size);
    hl_num_usermsgs++;
    return 64 + i;
}

const char *
HL_UserMessageName(int type)
{
    return type >= 64 && type < 64 + hl_num_usermsgs ? hl_usermsgs[type - 64] : NULL;
}

static void
HL_EmitSound(hl_edict_t *e, int channel, const char *sample, float volume,
	     float attenuation, int flags, int pitch)
{
    vec3_t org;
    int i;

    if (!e || !sample)
	return;
    for (i = 0; i < 3; i++)
	org[i] = EV1(e)->origin[i] + (EV2(e)->mins[i] + EV2(e)->maxs[i]) * 0.5f;
    HL_ClientSound(HL_NUM(e), channel, sample, org, volume, attenuation, flags, pitch);
    HL_NetSound(HL_NUM(e), channel, sample, org, volume, attenuation, flags, pitch);
}

static void
HL_EmitAmbient(hl_edict_t *e, const float *pos, const char *sample, float volume,
	       float attenuation, int flags, int pitch)
{
    /* (6: a channel that stays) */
    HL_ClientSound(HL_IndexOfEdict(e), 6, sample, pos, volume, attenuation, flags, pitch);
    HL_NetSound(HL_IndexOfEdict(e), 6, sample, pos, volume, attenuation, flags, pitch);
}

static void
HL_BuildSoundMsg(hl_edict_t *e, int channel, const char *sample, float volume,
		 float attenuation, int flags, int pitch, int dest, int type,
		 const float *org, hl_edict_t *to)
{
    (void)dest; (void)type; (void)org; (void)to;
    HL_EmitSound(e, channel, sample, volume, attenuation, flags, pitch);
}

static void
HL_PlaybackEvent(int flags, const hl_edict_t *e, unsigned short event, float delay,
		 const float *org, const float *angles, float f1, float f2, int i1,
		 int i2, int b1, int b2)
{
    static const float zero[3];
    const float *o = org ? org : zero, *a = angles ? angles : zero;

    (void)delay;
    if (!event || event >= HL_EVENTS)
	return;
    if (e && !o[0] && !o[1] && !o[2])
	o = EV1(e)->origin;
    if (e && !a[0] && !a[1] && !a[2])
	a = HL_IsPlayer(HL_NUM(e)) ? EV1(e)->v_angle : EV1(e)->angles;
    if (!(flags & 4) || e == HL_PLAYER || hl_net.maxplayers == 1)
	HL_ClientEvent(flags, HL_IndexOfEdict(e), hls.events_name[event], o, a, f1, f2,
		       i1, i2, b1, b2);
    HL_NetEvent(flags, HL_IndexOfEdict(e), event, o, a, f1, f2, i1, i2, b1, b2);
}

static void
HL_LightStyle(int style, const char *val)
{
    if (style < 0 || style >= HL_STYLES)
	return;
    strlcpy(hls.styles[style], val, sizeof(hls.styles[style]));
    HL_ClientLightStyle(style, hls.styles[style]);
    HL_NetStyle(style, hls.styles[style]);
}

static void
HL_ParticleEffect(const float *org, const float *dir, float color, float count)
{
    vec3_t o, d;

    VectorCopy(org, o);
    VectorCopy(dir, d);
    R_RunParticleEffect(o, d, (int)color, (int)count);
    HL_NetParticles(org, dir, (int)color, (int)count);
}

static void
HL_Alert(int type, const char *fmt, ...)
{
    va_list ap;
    char msg[1024];

    if (!developer.value && type != 4)
	return;
    va_start(ap, fmt);
    vsnprintf(msg, sizeof(msg), fmt, ap);
    va_end(ap);
    Con_Printf("%s", msg);
}

static void
HL_Fprintf(hl_ref_t f, const char *fmt, ...)
{
    (void)f; (void)fmt;
}

static void
HL_ClientPrintf(hl_edict_t *e, int type, const char *msg)
{
    if (e && HL_IsPlayer(HL_NUM(e)) && e != HL_ME) {
	/* (his console's; 26: in the middle, 8: at the console) */
	HL_NetMessage(1, type == 1 ? 26 : 8, e, (const byte *)msg, (int)strlen(msg) + 1);
	return;
    }
    if (type == 1)
	SCR_CenterPrint(msg);
    else
	Con_Printf("%s", msg);
}

static void HL_ServerPrint(const char *msg) { Con_DPrintf("%s", msg); }

/*
===============================================================================

COMMANDS

===============================================================================
*/
static hl_edict_t *hl_command_ent;
static char hl_commands[2048];

static void
HL_ServerCommand(const char *cmd)
{
    strlcat(hl_commands, cmd, sizeof(hl_commands));
}

/* A file of settings: each line sets one of the game's variables */
static void
HL_ExecSettings(const char *name)
{
    int size;
    char *text = (char *)HL_LoadFile(name, &size), *line, *next;

    for (line = text; line && *line; line = next) {
	next = strchr(line, '\n');
	if (next)
	    *next++ = 0;
	Cmd_TokenizeString(line);
	if (Cmd_Argc() == 2) {
	    hl_cvar_t *v = HL_FindCvar(Cmd_Argv(0));
	    if (v)
		HL_SetCvar(v, Cmd_Argv(1));
	}
    }
    free(text);
}

/* What the game has said is to be done.  Settings are read there and then:
 * it goes on with them.  The rest waits its turn, when nothing of the
 * game's is on the way back. */
static void
HL_ServerExecute(void)
{
    char *line = hl_commands, *next;

    for (; *line; line = next) {
	next = strpbrk(line, "\n;");
	if (next)
	    *next++ = 0;
	else
	    next = line + strlen(line);
	while (*line == ' ')
	    line++;
	if (!strncmp(line, "exec ", 5)) {
	    char name[64], *c;
	    strlcpy(name, line + 5, sizeof(name));
	    for (c = name + strlen(name); c > name && c[-1] <= ' '; c--)
		c[-1] = 0;
	    if (HL_FileSize(name) >= 0)
		HL_ExecSettings(name);
	} else if (!strncmp(line, "reload", 6))
	    /* (death, and the end of a level's story) */
	    Cbuf_AddText("hl_reload\n");
	else if (!strncasecmp(line, "quit", 4)) {
	    /* (the core stays) */
	    const char *why = HL_GuestAskedForCD()
		? "The copy protection of this game's CD\ncannot run here, and the game ends itself"
		: "The game has ended itself";
	    Con_Printf("%s\n", why);
	    SCR_CenterPrint(why);
	    Cbuf_AddText("disconnect\n");
	} else if (*line)
	    Cbuf_AddText("%s\n", line);
    }
    hl_commands[0] = 0;
}

static void
HL_ClientCommand(hl_edict_t *e, const char *fmt, ...)
{
    va_list ap;
    char cmd[512];

    va_start(ap, fmt);
    vsnprintf(cmd, sizeof(cmd), fmt, ap);
    va_end(ap);
    if (e == HL_PLAYER)
	Cbuf_AddText("%s", cmd);
    else if (e)
	HL_NetStuff(HL_NUM(e), cmd);
}

/* Whether the last saved game is on its way back, for who fell where there is
 * no way out: one of now would only bring him back to that */
static qboolean
HL_IsLost(void)
{
    int i;

    for (i = 1; i < hls.num_edicts; i++) {
	const hl_edict_t *e = HL_Edict(i);

	if (!e->isfree && EV2(e)->nextthink > 0
	    && !strcmp(HL_STRING(EV1(e)->classname), "player_loadsaved"))
	    return true;
    }
    return false;
}

/* Those of the player's commands that are the engine's to do */
static qboolean
HL_EngineCommand(hl_edict_t *e, const char *name)
{
    hl_ent2_t *v = EV2(e);
    const char *what = NULL;
    qboolean on = false;
    int i;

    if (hl_net.maxplayers > 1 && strcasecmp(name, "kill") && strcasecmp(name, "autosave")
	&& !HL_CvarValue("sv_cheats"))
	return false;		/* (nobody is a god among others) */
    if (!strcasecmp(name, "god")) {
	what = "godmode";
	v->flags ^= HL_FL_GODMODE;
	on = (v->flags & HL_FL_GODMODE) != 0;
    } else if (!strcasecmp(name, "notarget")) {
	what = "notarget";
	v->flags ^= HL_FL_NOTARGET;
	on = (v->flags & HL_FL_NOTARGET) != 0;
    } else if (!strcasecmp(name, "noclip")) {
	what = "noclip";
	on = v->movetype != MOVETYPE_NOCLIP;
	v->movetype = on ? MOVETYPE_NOCLIP : MOVETYPE_WALK;
    } else if (!strcasecmp(name, "kill")) {
	if (v->health > 0)
	    hl_game.client_kill(e);
	return true;
    } else if (!strcasecmp(name, "autosave")) {
	/* (a level asks for one at its places for it; the last is what comes
	 * back once the player is dead) */
	if (v->health > 0 && (!cl.intermission || cl.intermission == 4)
	    && hl_net.maxplayers == 1
	    && !HL_IsLost())
	    (void)HL_SaveGame("autosave");
	return true;
    } else if (!strcasecmp(name, "pause")) {
	if (hl_net.maxplayers > 1)
	    return false;
	cl.paused = !cl.paused;
	return true;
    } else if (!strcasecmp(name, "setpos")) {
	if (Cmd_Argc() != 4 && Cmd_Argc() != 7) {
	    Con_Printf("setpos x y z [pitch yaw roll]\n");
	    return true;
	}
	for (i = 0; i < 3; i++)
	    EV1(e)->origin[i] = Q_atof(Cmd_Argv(i + 1));
	if (Cmd_Argc() == 7)
	    for (i = 0; i < 3; i++)
		EV1(e)->angles[i] = Q_atof(Cmd_Argv(i + 4));
	if (Cmd_Argc() == 7 && e == HL_PLAYER)
	    VectorCopy(EV1(e)->angles, cl.viewangles);
	else if (Cmd_Argc() == 7)
	    v->fixangle = 1;
	VectorCopy(vec3_origin, EV1(e)->velocity);
	HL_LinkEdict(e, false);
	return true;
    } else
	return false;
    if (e == HL_PLAYER)
	Con_Printf("%s %s\n", what, on ? "ON" : "OFF");
    return true;
}

/* Of somebody who has joined */
void
HL_PlayerCommand(int num, const char *line)
{
    Cmd_TokenizeString(line);
    if (!Cmd_Argc() || HL_GuestParked())
	return;
    hl_command_ent = HL_Edict(num);
    if (!HL_EngineCommand(hl_command_ent, Cmd_Argv(0)))
	hl_game.client_command(hl_command_ent);
}

/* A command that is none of Quake's: one of the game's variables, or
 * something the player tells the game */
qboolean
HL_ConsoleCommand(void)
{
    hl_cvar_t *v;

    if (!hl_edicts)
	return false;
    v = HL_FindCvar(Cmd_Argv(0));
    if (v) {
	if (Cmd_Argc() > 1)
	    HL_SetCvar(v, Cmd_Argv(1));
	else
	    Con_Printf("\"%s\" is \"%s\"\n", HL_StringAt(v->name),
		       HL_StringAt(v->string));
	return true;
    }
    if (hl_net.joined && hls.active && !Cvar_FindVar(Cmd_Argv(0))) {
	HL_NetCommand();
	return true;
    }
    if (!hls.active || hls.loading || !EV1(HL_PLAYER)->data)
	return false;
    if (Cvar_FindVar(Cmd_Argv(0)))
	return false;		/* (one of ours) */
    if (HL_GuestParked())
	return true;
    if (HL_EngineCommand(HL_PLAYER, Cmd_Argv(0)))
	return true;
    hl_command_ent = HL_PLAYER;
    hl_game.client_command(HL_PLAYER);
    return true;
}

static void
HL_ChangeLevelAsked(const char *map, const char *spot)
{
    if (hls.next_map[0])
	return;			/* (every frame somebody is in the way out) */
    strlcpy(hls.next_map, map, sizeof(hls.next_map));
    strlcpy(hls.next_spot, spot ? spot : "", sizeof(hls.next_spot));
    hls.next_landmark = spot && *spot;
}

static int
HL_MapValid(const char *name)
{
    char path[MAX_QPATH];

    snprintf(path, sizeof(path), "maps/%.50s.bsp", name);
    return HL_FileSize(path) > 0;
}

/*
===============================================================================

THE REST

===============================================================================
*/
static void HL_NoEnt(hl_edict_t *e) { (void)e; }
static void HL_MakeStatic(hl_edict_t *e) { HL_FreeEdict(e); }
static int HL_IsOnFloor(hl_edict_t *e) { return HL_CheckBottom(e); }
static int HL_DecalIndex(const char *name) { return HL_ClientDecalIndex(name); }
static const char *HL_StringFromIndex(int s) { return HL_STRING(s); }
static int HL_EngineAllocString(const char *s) { return HL_AllocString(s ? s : ""); }
static void HL_Automove(const hl_edict_t *e, float t) { (void)e; (void)t; }
static const char *HL_CmdArgv(int i) { return Cmd_Argv(i); }
static float HL_Time(void) { return (float)hls.time; }
static void
HL_CrosshairAngle(const hl_edict_t *e, float p, float y)
{
    HL_MessageBegin(1, 47, NULL, (hl_edict_t *)e);
    HL_WriteByte((int)qclamp((p > 180 ? p - 360 : p) * 5, -127.0f, 127.0f));
    HL_WriteByte((int)qclamp((y > 180 ? y - 360 : y) * 5, -127.0f, 127.0f));
    HL_MessageEnd();
}
static void HL_FadeVolume(const hl_edict_t *e, int p, int o, int h, int i)
{ (void)e; (void)p; (void)o; (void)h; (void)i; }
static void HL_ClientMaxspeed(const hl_edict_t *e, float s) { EV3(((hl_edict_t *)e))->maxspeed = s; }
static hl_edict_t *HL_FakeClient(const char *name) { (void)name; return NULL; }
static void HL_RunPlayerMove(hl_edict_t *e, const float *a, float f, float s, float u,
			     unsigned short b, byte i, byte m)
{ (void)e; (void)a; (void)f; (void)s; (void)u; (void)b; (void)i; (void)m; }
static char *HL_InfoBuffer(hl_edict_t *e) { return HL_NetInfo(e ? HL_NUM(e) : 0); }
static char *HL_EngineInfoValue(char *i, const char *k) { return (char *)HL_InfoValue(i, k); }
static void
HL_SetClientKey(int num, char *info, const char *k, const char *v)
{
    if (!strcmp(HL_InfoValue(info, k), v))
	return;
    HL_InfoSet(info, k, v);
    if (HL_IsPlayer(num) && info == HL_NetInfo(num)) {
	strlcpy(hl_net.infos[num], info, HL_INFOSIZE);
	HL_NetInfoChanged(num);
    }
}
static int HL_UserId(hl_edict_t *e) { return e && HL_IsPlayer(HL_NUM(e)) ? HL_NUM(e) : -1; }
static int HL_Never(void) { return 0; }
static unsigned HL_WonId(hl_edict_t *e) { (void)e; return 0; }
static const char *HL_PhysicsKey(const hl_edict_t *e, const char *k)
{ return HL_InfoValue(HL_NetPhysInfo(e ? HL_NUM(e) : 0), k); }
static void HL_SetPhysicsKey(const hl_edict_t *e, const char *k, const char *v)
{ HL_InfoSet(HL_NetPhysInfo(e ? HL_NUM(e) : 0), k, v); }
static const char *HL_PhysicsInfo(const hl_edict_t *e)
{ return HL_NetPhysInfo(e ? HL_NUM(e) : 0); }
static byte *HL_FatSet(const float *org) { (void)org; return (byte *)hl_userinfo + 512; }
static int HL_CheckVisibility(const hl_edict_t *e, byte *set)
{ (void)set; return HL_InPvs(e, HL_PvsOf(HL_PLAYER)); }
static void HL_DeltaName(void *f, const char *n) { (void)f; (void)n; }
static void HL_DeltaEncoder(const char *n, hl_ref_t e)
{ (void)n; (void)e; }
static int HL_CurrentPlayer(void) { return 0; }
static int HL_CanSkip(const hl_edict_t *e) { (void)e; return 0; }
static int HL_DeltaFind(void *f, const char *n) { (void)f; (void)n; return -1; }
static void HL_DeltaIndex(void *f, int i) { (void)f; (void)i; }
static void HL_GroupMask(int m, int o) { (void)m; hls.group_op = o; }
static int HL_InstancedBaseline(int c, void *b) { (void)c; (void)b; return 0; }
static void HL_ForceUnmodified(int t, const float *a, const float *b, const char *n)
{ (void)t; (void)a; (void)b; (void)n; }
static void HL_PlayerStats(const hl_edict_t *e, int *p, int *l) { (void)e; *p = *l = 0; }
static void HL_AddServerCommand(const char *n, hl_ref_t f) { (void)n; (void)f; }
static qboolean HL_VoiceGet(int r, int s) { (void)r; (void)s; return false; }
static qboolean HL_VoiceSet(int r, int s, qboolean l) { (void)r; (void)s; (void)l; return false; }
static const char *HL_AuthId(hl_edict_t *e) { (void)e; return "STEAM_ID_LOOPBACK"; }
static void *HL_SequenceGet(const char *f, const char *e) { (void)f; (void)e; return NULL; }
static void *HL_SequenceSentence(const char *g, int m, int *p) { (void)g; (void)m; (void)p; return NULL; }
static int HL_LabelLength(const char *l) { (void)l; return 0; }
static void HL_TutorInt(int i) { (void)i; }
static int HL_TutorTimes(int i) { (void)i; return 0; }
static void HL_TutorBuffer(int *b, int l) { (void)b; (void)l; }
static void HL_Nothing(void) { }
static void HL_QueryCvar(const hl_edict_t *e, const char *n) { (void)e; (void)n; }
static void HL_QueryCvar2(const hl_edict_t *e, const char *n, int i) { (void)e; (void)n; (void)i; }
static int HL_CheckParm(char *p, hl_ref_t *n) { (void)p; if (n) *n = 0; return 0; }
static int HL_NumEntities(void) { return hls.num_edicts; }
static void HL_StaticDecal(const float *o, int d, int e, int m)
{ (void)m; HL_ClientDecal(o, d, e, true); HL_NetDecal(o, d, e); }
static void HL_EndSection(const char *n) { (void)n; Cbuf_AddText("disconnect\nmenu_main\n"); }

static void
HL_SetView(const hl_edict_t *client, const hl_edict_t *view)
{
    if (client && client != HL_PLAYER && hl_net.maxplayers > 1)
	HL_NetView(HL_NUM(client), view ? HL_NUM(view) : 0);
    else
	hls.view = view == HL_PLAYER ? NULL : (hl_edict_t *)view;
}

static hl_ref_t
HL_FunctionFromName(const char *name)
{
    return HL_Symbol(name);
}

static const char *
HL_NameForFunction(hl_ref_t f)
{
    return HL_SymbolName(f);
}

static unsigned hl_crc_table[256];

static void
HL_CrcInit(unsigned *crc)
{
    unsigned i, j;

    if (!hl_crc_table[1])
	for (i = 0; i < 256; i++) {
	    unsigned c = i;
	    for (j = 0; j < 8; j++)
		c = (c & 1) ? 0xedb88320u ^ (c >> 1) : c >> 1;
	    hl_crc_table[i] = c;
	}
    *crc = 0xffffffffu;
}

static void
HL_CrcByte(unsigned *crc, unsigned char ch)
{
    *crc = hl_crc_table[(*crc ^ ch) & 255] ^ (*crc >> 8);
}

static void
HL_CrcBuffer(unsigned *crc, void *p, int len)
{
    const byte *b = (const byte *)p;

    while (len-- > 0)
	HL_CrcByte(crc, *b++);
}

static unsigned HL_CrcFinal(unsigned crc) { return ~crc; }

static void
HL_FillEngine(void)
{
    hl_engine_t *f = &hl_engine;

    memset(f, 0, sizeof(*f));
    f->precache_model = HL_PrecacheModel;
    f->precache_sound = HL_PrecacheSound;
    f->set_model = HL_SetModel;
    f->model_index = HL_FindModel;
    f->model_frames = HL_ModelFrames;
    f->set_size = HL_SetSize;
    f->change_level = HL_ChangeLevelAsked;
    f->get_spawn_parms = HL_NoEnt;
    f->save_spawn_parms = HL_NoEnt;
    f->vec_to_yaw = HL_VecToYaw;
    f->vec_to_angles = HL_EngineVecToAngles;
    f->move_to_origin = HL_MoveToOrigin;
    f->change_yaw = HL_ChangeYaw;
    f->change_pitch = HL_ChangePitch;
    f->find_by_string = HL_FindByString;
    f->entity_illum = HL_EntityIllum;
    f->find_in_sphere = HL_FindInSphere;
    f->find_client_in_pvs = HL_FindClientInPvs;
    f->entities_in_pvs = HL_EntitiesInPvs;
    f->make_vectors = HL_MakeVectors;
    f->angle_vectors = HL_AngleVectors;
    f->create_entity = HL_AllocEdict;
    f->remove_entity = HL_FreeEdict;
    f->create_named_entity = HL_CreateNamed;
    f->make_static = HL_MakeStatic;
    f->is_on_floor = HL_IsOnFloor;
    f->drop_to_floor = HL_DropToFloor;
    f->walk_move = HL_WalkMove;
    f->set_origin = HL_SetOrigin;
    f->emit_sound = HL_EmitSound;
    f->emit_ambient = HL_EmitAmbient;
    f->trace_line = HL_TraceLine;
    f->trace_toss = HL_TraceToss;
    f->trace_monster_hull = HL_TraceMonsterHull;
    f->trace_hull = HL_TraceHull;
    f->trace_model = HL_TraceModel;
    f->trace_texture = HL_EngineTraceTexture;
    f->trace_sphere = HL_TraceSphere;
    f->aim_vector = HL_AimVector;
    f->server_command = HL_ServerCommand;
    f->server_execute = HL_ServerExecute;
    f->client_command = HL_ClientCommand;
    f->particle_effect = HL_ParticleEffect;
    f->light_style = HL_LightStyle;
    f->decal_index = HL_DecalIndex;
    f->point_contents = HL_EnginePointContents;
    f->message_begin = HL_MessageBegin;
    f->message_end = HL_MessageEnd;
    f->write_byte = HL_WriteByte;
    f->write_char = HL_WriteByte;
    f->write_short = HL_WriteShort;
    f->write_long = HL_WriteLong;
    f->write_angle = HL_WriteAngle;
    f->write_coord = HL_WriteCoord;
    f->write_string = HL_WriteString;
    f->write_entity = HL_WriteShort;
    f->cvar_register = HL_CvarRegister;
    f->cvar_get_float = HL_CvarValue;
    f->cvar_get_string = HL_CvarString;
    f->cvar_set_float = HL_CvarSetFloat;
    f->cvar_set_string = HL_CvarSetString;
    f->alert_message = HL_Alert;
    f->engine_fprintf = HL_Fprintf;
    f->alloc_private = HL_AllocPrivate;
    f->private_data = HL_PrivateData;
    f->free_private = HL_FreePrivate;
    f->string_from_index = HL_StringFromIndex;
    f->alloc_string = HL_EngineAllocString;
    f->vars_of_ent = HL_VarsOfEnt;
    f->ent_of_offset = HL_EntOfOffset;
    f->offset_of_ent = HL_OffsetOfEnt;
    f->index_of_edict = HL_IndexOfEdict;
    f->ent_of_index = HL_EntOfIndex;
    f->ent_by_vars = HL_EntByVars;
    f->model_ptr = HL_ModelPtr;
    f->reg_user_msg = HL_RegUserMsg;
    f->animation_automove = HL_Automove;
    f->bone_position = HL_BonePosition;
    f->function_from_name = HL_FunctionFromName;
    f->name_for_function = HL_NameForFunction;
    f->client_printf = HL_ClientPrintf;
    f->server_print = HL_ServerPrint;
    f->cmd_args = Cmd_Args;
    f->cmd_argv = HL_CmdArgv;
    f->cmd_argc = Cmd_Argc;
    f->attachment = HL_AttachmentOf;
    f->crc_init = HL_CrcInit;
    f->crc_buffer = HL_CrcBuffer;
    f->crc_byte = HL_CrcByte;
    f->crc_final = HL_CrcFinal;
    f->random_long = HL_RandomLong;
    f->random_float = HL_RandomFloat;
    f->set_view = HL_SetView;
    f->game_time = HL_Time;
    f->crosshair_angle = HL_CrosshairAngle;
    f->load_file = HL_GiveFile;
    f->free_file = HL_TakeFile;
    f->end_section = HL_EndSection;
    f->compare_file_time = HL_CompareFileTime;
    f->game_dir = HL_GameDir;
    f->cvar_register_engine = HL_CvarRegister;
    f->fade_client_volume = HL_FadeVolume;
    f->client_maxspeed = HL_ClientMaxspeed;
    f->create_fake_client = HL_FakeClient;
    f->run_player_move = HL_RunPlayerMove;
    f->number_of_entities = HL_NumEntities;
    f->info_buffer = HL_InfoBuffer;
    f->info_value = HL_EngineInfoValue;
    f->set_key_value = HL_InfoSet;
    f->set_client_key_value = HL_SetClientKey;
    f->is_map_valid = HL_MapValid;
    f->static_decal = HL_StaticDecal;
    f->precache_generic = HL_PrecacheGeneric;
    f->player_userid = HL_UserId;
    f->build_sound_msg = HL_BuildSoundMsg;
    f->is_dedicated = HL_Never;
    f->cvar_pointer = HL_FindCvar;
    f->player_wonid = HL_WonId;
    f->info_remove = HL_InfoRemove;
    f->physics_key = HL_PhysicsKey;
    f->set_physics_key = HL_SetPhysicsKey;
    f->physics_info = HL_PhysicsInfo;
    f->precache_event = HL_PrecacheEvent;
    f->playback_event = HL_PlaybackEvent;
    f->set_fat_pvs = HL_FatSet;
    f->set_fat_pas = HL_FatSet;
    f->check_visibility = HL_CheckVisibility;
    f->delta_set = HL_DeltaName;
    f->delta_unset = HL_DeltaName;
    f->delta_encoder = HL_DeltaEncoder;
    f->current_player = HL_CurrentPlayer;
    f->can_skip_player = HL_CanSkip;
    f->delta_find = HL_DeltaFind;
    f->delta_set_index = HL_DeltaIndex;
    f->delta_unset_index = HL_DeltaIndex;
    f->group_mask = HL_GroupMask;
    f->instanced_baseline = HL_InstancedBaseline;
    f->cvar_direct_set = HL_CvarDirectSet;
    f->force_unmodified = HL_ForceUnmodified;
    f->player_stats = HL_PlayerStats;
    f->add_server_command = HL_AddServerCommand;
    f->voice_get = HL_VoiceGet;
    f->voice_set = HL_VoiceSet;
    f->player_authid = HL_AuthId;
    f->sequence_get = HL_SequenceGet;
    f->sequence_sentence = HL_SequenceSentence;
    f->file_size = HL_FileSize;
    f->wave_length = HL_ClientWaveLength;
    f->is_career = HL_Never;
    f->localized_length = HL_LabelLength;
    f->tutor_shown = HL_TutorInt;
    f->tutor_times = HL_TutorTimes;
    f->tutor_process = HL_TutorBuffer;
    f->tutor_construct = HL_TutorBuffer;
    f->tutor_reset = HL_Nothing;
    f->query_cvar = HL_QueryCvar;
    f->query_cvar2 = HL_QueryCvar2;
    f->check_parm = HL_CheckParm;
    f->ent_of_index_all = HL_EntOfIndexAll;
}

/*
===============================================================================

LEVELS

===============================================================================
*/
static void
HL_KeyValue(hl_edict_t *e, const char *classname, const char *key, const char *value)
{
    hl_keyvalue_t kv;

    kv.classname = HL_RefString(classname);
    kv.key = HL_RefString(key);
    kv.value = HL_RefString(value);
    kv.handled = 0;
    hl_game.key_value(e, (hl_keyvalue_t *)HL_At(HL_RefCopy(&kv, sizeof(kv)), sizeof(kv)));
}

/* One entity of the level's list, from after its opening brace */
static const char *
HL_ParseEntity(const char *data, hl_edict_t *e)
{
    static struct { char key[64]; char value[1024]; } pairs[64];
    int i, count = 0;
    const char *classname = NULL;

    for (;;) {
	size_t n;
	data = COM_Parse(data);
	if (!data)
	    Host_Error("%s: the entities end in the middle", hls.name);
	if (com_token[0] == '}')
	    break;
	if (count == 64)
	    count--;
	strlcpy(pairs[count].key, com_token, sizeof(pairs[0].key));
	n = strlen(pairs[count].key);
	while (n && pairs[count].key[n - 1] == ' ')
	    pairs[count].key[--n] = 0;
	data = COM_Parse(data);
	if (!data || com_token[0] == '}')
	    Host_Error("%s: a key without a value", hls.name);
	strlcpy(pairs[count].value, com_token, sizeof(pairs[0].value));
	if (!strcmp(pairs[count].key, "classname"))
	    classname = pairs[count].value;
	if (pairs[count].value[0] && strcmp(pairs[count].key, "wad"))
	    count++;
	else if (classname == pairs[count].value)
	    classname = NULL;
    }
    if (!classname || !HL_NamedEdict(e, HL_AllocString(classname)))
	return data;

    for (i = 0; i < count; i++) {
	char *key = pairs[i].key;
	if (!strcmp(key, "angle")) {	/* one number, as Quake's editor writes */
	    float a = Q_atof(pairs[i].value);
	    strcpy(key, "angles");
	    if (a >= 0)
		snprintf(pairs[i].value, sizeof(pairs[0].value), "%g %g %g",
			 EV1(e)->angles[0], a, EV1(e)->angles[2]);
	    else
		strcpy(pairs[i].value, a == -1 ? "-90 0 0" : "90 0 0");
	}
	HL_KeyValue(e, classname, key, pairs[i].value);
    }
    return data;
}

void
HL_SpawnEntities(const char *entities)
{
    const char *data = entities;
    qboolean first = true;

    for (;;) {
	hl_edict_t *e;
	data = COM_Parse(data);
	if (!data)
	    break;
	if (com_token[0] != '{')
	    Host_Error("%s: %s where an entity should begin", hls.name, com_token);
	e = first ? hl_edicts : HL_AllocEdict();
	data = HL_ParseEntity(data, e);
	if (first) {
	    if (!EV1(e)->data)
		Host_Error("The game library makes no world");
	    hl_game.spawn(e);
	    first = false;
	    continue;
	}
	if (!EV1(e)->data || (EV2(e)->flags & HL_FL_KILLME)) {
	    HL_FreeEdict(e);
	    continue;
	}
	if (hl_game.spawn(e) < 0 || (EV2(e)->flags & HL_FL_KILLME))
	    HL_FreeEdict(e);
    }
}

/* The world and nobody in it but the player's place */
qboolean
HL_LoadWorld(const char *map, const char *spot)
{
    int i;

    Audio_Rest();
    HL_EndLevel();
    Host_ClearMemory();
    memset(&hls, 0, sizeof(hls));
    strlcpy(hls.name, map, sizeof(hls.name));
    strlcpy(hls.startspot, spot ? spot : "", sizeof(hls.startspot));
    snprintf(hls.mapfile, sizeof(hls.mapfile), "maps/%.50s.bsp", map);
    HL_ClearStrings();

    hl_owncolours = true;
    hls.worldmodel = Mod_ForName(hls.mapfile, false);
    if (!hls.worldmodel || !hls.worldmodel->halflife) {
	Con_Printf("There is no level %s of Half-Life's\n", map);
	return false;
    }
    strlcpy(hls.models_name[1], hls.mapfile, sizeof(hls.models_name[1]));
    hls.models[1] = hls.worldmodel;
    for (i = 1; i < hls.worldmodel->numsubmodels && i + 1 < HL_MODELS; i++) {
	snprintf(hls.models_name[i + 1], sizeof(hls.models_name[0]), "*%i", i);
	hls.models[i + 1] = Mod_ForName(hls.models_name[i + 1], false);
    }
    HL_ClientNewMap();

    memset(hl_edicts, 0, (size_t)HL_EDICTS * hl_layout.stride);
    memset(hl_thirds, 0, HL_EDICTS * sizeof(*hl_thirds));
    for (i = 0; i < HL_EDICTS; i++) {
	EV2(HL_Edict(i))->edict = HL_Ref((HL_Edict(i)));
	HL_Edict(i)->isfree = i > 1;
    }
    hls.num_edicts = hl_net.maxplayers + 1;
    hls.time = 1.0;
    hls.seen_time = 0;
    hls.seen_from = NULL;
    hls.frametime = 0.1f;
    hls.loading = true;

    memset(&hl_globals.v_forward, 0, sizeof(vec3_t) * 3);
    hl_globals.time = (float)hls.time;
    hl_globals.frametime = 0;
    hl_globals.force_retouch = 0;
    hl_globals.mapname = HL_AllocString(hls.name);
    hl_globals.startspot = HL_AllocString(hls.startspot);
    hl_globals.maxclients = hl_net.maxplayers;
    hl_globals.deathmatch = hl_net.maxplayers > 1;
    hl_globals.coop = hl_globals.teamplay = 0;
    hl_globals.found_secrets = 0;
    hl_globals.trace_ent = HL_Ref(hl_edicts);
    hl_globals.trace_flags = 0;
    hl_globals.savedata = 0;
    HL_CvarSetFloat("skill", qclamp((float)((int)skill.value + 1), 1.0f, 3.0f));
    HL_CvarSetFloat("sv_newunit", 0);
    HL_CvarSetFloat("developer", developer.value);
    HL_CvarSetFloat("maxplayers", (float)hl_net.maxplayers);
    HL_CvarSetFloat("deathmatch", hl_globals.deathmatch);
    HL_CvarSetFloat("sv_cheats", hl_net.maxplayers == 1);
    HL_UpdateMovevars();

    EV2(HL_Edict(0))->model = HL_AllocString(hls.mapfile);
    EV2(HL_Edict(0))->modelindex = 1;
    EV2(HL_Edict(0))->solid = SOLID_BSP;
    EV2(HL_Edict(0))->movetype = MOVETYPE_PUSH;
    HL_ClearLinks();
    HL_PhysicsInit();
    return true;
}

/*
 * The game has its entities: they are told.  Those of a level that is started
 * settle, with the clock standing and none of it told to them, for as long as
 * a server with players to come does it; for one player it is only a moment,
 * as what a level begins with (a fade, its titles) is for him to see.  Those
 * that are walked in on or loaded go on.
 */
void
HL_ActivateLevel(qboolean settle)
{
    const qboolean alone = hl_net.maxplayers <= 1;
    int i;

    hl_game.activate(hl_edicts, hls.num_edicts, hl_net.maxplayers);
    hls.active = true;
    HL_UpdateMovevars();
    hls.frametime = !settle ? 0.001f : alone ? 0.1f : 0.8f;
    for (i = !settle ? 1 : alone ? 2 : 16; i; i--)
	HL_Physics();
    hls.loading = false;
}

/* What he says of himself, before the library */
void
HL_PlayerInfo(int num)
{
    hl_edict_t *e = HL_Edict(num);
    char *info = HL_NetInfo(num);

    strlcpy(info, hl_net.infos[num], HL_INFOSIZE);
    if (hl_game.client_info_changed)
	hl_game.client_info_changed(e, info);
    EV2(e)->netname = HL_AllocString(HL_InfoValue(info, "name"));
}

/* The one who is at this console, as he would say it over the net */
void
HL_LocalInfo(char *info)
{
    info[0] = 0;
    HL_InfoSet(info, "name", cl_name.string[0] ? cl_name.string : "Freeman");
    HL_InfoSet(info, "model", hl_net.maxplayers > 1 ? Cvar_VariableString("model") : "gordon");
    HL_InfoSet(info, "topcolor", "0");
    HL_InfoSet(info, "bottomcolor", "0");
    HL_InfoSet(info, "cl_lw", "0");
    HL_InfoSet(info, "cl_lc", "0");
}

qboolean
HL_PutPlayer(int num, const char *address)
{
    hl_edict_t *e = HL_Edict(num);
    char reason[128] = "", *info = HL_NetInfo(num), *phys = HL_NetPhysInfo(num);
    qboolean in;

    if (num == 1)
	HL_LocalInfo(hl_net.infos[1]);
    else if (!e->isfree)
	HL_FreeEdict(e);
    if (num > 1)
	HL_ClearEdict(e);
    strlcpy(info, hl_net.infos[num], HL_INFOSIZE);
    if (num > 1)
	phys[0] = 0;
    HL_InfoSet(phys, "slj", "0");
    HL_InfoSet(phys, "hl", "1");
    EV2(e)->netname = HL_AllocString(HL_InfoValue(info, "name"));
    e->isfree = false;
    hls.loading = true;		/* (it brings models of its own) */
    hl_globals.time = (float)hls.time;
    in = hl_game.client_connect(e, HL_InfoValue(info, "name"), address, reason);
    if (in || num == 1) {
	hl_game.client_put_in_server(e);
	if (hl_game.client_info_changed)
	    hl_game.client_info_changed(e, info);
    }
    hls.loading = false;
    HL_NetInfoChanged(num);
    return in || num == 1;
}

/* What the game holds is given back: its library stays for the next. */
void
HL_EndLevel(void)
{
    int i;

    if (!hl_edicts || !hls.num_edicts)
	return;
    hls.active = false;
    HL_GuestForget();
    if (hl_game.deactivate)
	hl_game.deactivate();
    for (i = 0; i < hls.num_edicts; i++) {
	HL_FreePrivate((HL_Edict(i)));
	HL_Edict(i)->isfree = true;
    }
    for (i = 0; i < HL_MODELS; i++)
	HL_GuestFree(hls.given[i]);
    hls.num_edicts = 0;
}

static qboolean
HL_IsHalfLifeMap(const char *map)
{
    char path[MAX_QPATH];
    RFILE *f;
    int version = 0;

    snprintf(path, sizeof(path), "maps/%s.bsp", map);
    COM_FOpenFile(path, &f);
    if (!f)
	return false;
    if (rfread(&version, 1, 4, f) != 4)
	version = 0;
    rfclose(f);
    return LittleLong(version) == BSPVERSION_HL;
}

static qboolean hl_playable;

qboolean
HL_Playable(void)
{
    return hl_playable;
}

qboolean
HL_Active(void)
{
    return hls.active;
}

qboolean
HL_Alone(void)
{
    return hl_net.maxplayers == 1 && !hl_net.joined;
}

qboolean
HL_Joining(void)
{
    return hl_playable && !sv.active && !cls.demoplayback && cls.state >= ca_connected
	&& cls.netcon && !hls.active;
}

const char *
HL_LevelName(void)
{
    return hls.name;
}

/* For a saved game: the library, and the level it was made in */
qboolean
HL_OpenForLoad(const char *map)
{
    return HL_IsHalfLifeMap(map) && HL_OpenGame();
}

static cvar_t hl_cheats = { "sv_cheats", "0" };

#define HL_LIMITS 4
static float hl_limits[HL_LIMITS];	/* as they were last given on */

/* What the menu has for a game among many, by the library's names for it */
static void
HL_GameLimits(qboolean begins)
{

    if (hl_net.maxplayers == 1)
	return;
    if (begins || hl_limits[0] != fraglimit.value)
	HL_CvarSetFloat("mp_fraglimit", hl_limits[0] = fraglimit.value);
    if (begins || hl_limits[1] != timelimit.value)
	HL_CvarSetFloat("mp_timelimit", hl_limits[1] = timelimit.value);
    if (begins || hl_limits[2] != teamplay.value)
	HL_CvarSetFloat("mp_teamplay", (hl_limits[2] = teamplay.value) != 0);
    if (begins || hl_limits[3] != hl_cheats.value)
	HL_CvarSetFloat("sv_cheats", hl_limits[3] = hl_cheats.value);
}

qboolean
HL_StartMap(const char *map)
{
    if (!HL_OpenForLoad(map))
	return false;
    HL_ClientAnew();
    HL_ForgetLevels();
    if (!HL_NetOpen())
	Host_Error("Half-Life: no memory for %d players", svs.maxclients);
    HL_NetLevelEnds();
    if (hl_game.reset_global)
	hl_game.reset_global();
    if (hl_game.parms_new_level)
	hl_game.parms_new_level();
    if (!HL_LoadWorld(map, NULL))
	return true;
    HL_GameLimits(true);	/* (the library reads some as it makes them) */
    HL_SpawnEntities(hls.worldmodel->entities);
    /* (a camera may take hold of the player as the level begins: he is not
     * there while it settles.  It is begun as if walked in on.) */
    HL_ActivateLevel(HL_FindByString(NULL, "classname", "trigger_camera") == hl_edicts);
    HL_NetLevelBegins();
    (void)HL_PutPlayer(1, "loopback");
    HL_ClientBegin();
    return true;
}

qboolean
HL_StopGame(void)
{
    if (!hls.num_edicts) {
	(void)HL_NetStop();
	return false;
    }
    if (HL_GuestBusy())
	HL_DropGame();		/* (it is being stopped in the middle) */
    Room_Set(0);
    HL_EndLevel();
    memset(&hls, 0, sizeof(hls));
    HL_ForgetLevels();
    /* (the line to a game that was joined is for who called to end) */
    return !HL_NetStop();
}

void
HL_AbandonGame(void)
{
    Room_Set(0);
    (void)HL_NetStop();
    HL_DropGame();
    memset(&hls, 0, sizeof(hls));
    HL_ForgetLevels();
}

void
HL_Shutdown(void)
{
    HL_FontShutdown();
    (void)HL_StopGame();
    HL_NetShutdown();
    if (hl_edicts && hl_game_new.shutdown)
	hl_game_new.shutdown();
    HL_DropGame();
}

void
HL_Restart(void)
{
    char map[64];

    if (hl_net.joined)
	return;

    strlcpy(map, hls.name, sizeof(map));
    (void)HL_StartMap(map);
}

/* The last saved game, or the level from its start */
static void
HL_Reload_f(void)
{
    /* (one of many that waited: it has begun again already) */
    if (!hls.active || hl_net.maxplayers > 1 || hls.frames < 2)
	return;
    if (hls.next_load[0] || HL_LastSave(hls.next_load, sizeof(hls.next_load)))
	return;
    HL_Restart();
}

/* Where one is, for reports and for tests */
static void
HL_Where_f(void)
{
    int i, count = 0;

    if (!hls.active)
	return;
    for (i = 0; i < hls.num_edicts; i++)
	count += !HL_Edict(i)->isfree;
    Con_Printf("WHERE %s %g %g %g ents %d health %g ground %d eyes %g %g feet %g\n", hls.name,
	       EV1(HL_ME)->origin[0], EV1(HL_ME)->origin[1],
	       EV1(HL_ME)->origin[2], count, EV2(HL_ME)->health,
	       (EV2(HL_ME)->flags & HL_FL_ONGROUND) != 0,
	       EV2(HL_ME)->view_ofs[2], cl.viewheight, EV2(HL_ME)->mins[2]);
    for (i = 1; i <= hl_net.maxplayers && hl_net.maxplayers > 1; i++)
	if (!HL_Edict(i)->isfree)
	    Con_Printf("PLAYER %d %.2f %.2f %.2f health %g\n", i, EV1(HL_Edict(i))->origin[0],
		       EV1(HL_Edict(i))->origin[1], EV1(HL_Edict(i))->origin[2],
		       EV2(HL_Edict(i))->health);
    HL_NetReport();
    if (HL_EdictAt(EV2(HL_ME)->groundentity)) {
	const hl_edict_t *g = HL_EdictAt(EV2(HL_ME)->groundentity);
	Con_Printf("ON %s %g %g %g turned %g\n", HL_STRING(EV1(g)->classname),
		   EV1(g)->origin[0], EV1(g)->origin[1], EV1(g)->origin[2],
		   EV1(g)->angles[1]);
    }
}

void
HL_Init(void)
{
    hl_playable = HL_HasLibrary();
    HL_NetInit();
    if (hl_playable)
	Room_Init();
    Cvar_RegisterVariable(&hl_cheats);
    Cmd_AddCommand("hl_where", HL_Where_f);
    Cmd_AddCommand("hl_reload", HL_Reload_f);
    HL_ClientInit();
}

static float hl_carry;		/* what of the player's time is not a millisecond yet */

/*
================
HL_GameState

A save state: the library's memory, and what the server has beside it.
What it was made from comes from the same files: the level by its name, the
library by its sum.
================
*/
typedef struct { char map[64]; int library, entities; } hl_statehead_t;

/* Whether the level a state was made in is what is played, or can be */
qboolean
HL_EnterState(state_t *st, int version)
{
    hl_statehead_t h;
    static hl_net_t who;	/* (too much for the stack) */

    memset(&h, 0, sizeof(h));
    if (!st->loading) {
	strlcpy(h.map, hls.name, sizeof(h.map));
	h.library = HL_GuestSum();
	h.entities = HL_EDICTS;
    }
    State_String(st, h.map, sizeof(h.map));
    State_Word(st, &h.library);
    State_Word(st, &h.entities);
    memset(&who, 0, offsetof(hl_net_t, infos));
    who.maxplayers = who.me = 1;
    if (!st->loading)
	memcpy(&who, &hl_net, offsetof(hl_net_t, infos));
    if (version >= 10)		/* (there were none for several) */
	HL_NetWhoState(st, &who);
    if (!st->loading)
	return true;
    if (st->failed || h.entities != HL_EDICTS)
	return false;
    if (!hls.active || strcmp(hls.name, h.map) || who.maxplayers != hl_net.maxplayers
	|| who.me != hl_net.me || who.joined != hl_net.joined) {
	NET_CutLink();
	(void)HL_NetStop();
	memcpy(&hl_net, &who, offsetof(hl_net_t, infos));
	if (!HL_OpenForLoad(h.map) || HL_GuestSum() != h.library)
	    return false;
	HL_ForgetLevels();
	if (!HL_LoadWorld(h.map, NULL))
	    return false;
	hls.active = true;
	hls.loading = false;	/* (or it would hear no command) */
	HL_ClientBegin();
    }
    return HL_GuestSum() == h.library;
}

static void
HL_ServerState(state_t *st)
{
    hl_ref_t view = hls.view ? HL_Ref(hls.view) : 0;
    int leaf = hls.seen_from ? (int)(hls.seen_from - hls.worldmodel->leafs) : -1;

    State_Word(st, &hls.paused);
    State_Double(st, &hls.time);
    State_Word(st, &hls.group_op);
    State_Double(st, &hls.seen_time);
    State_Range(st, &leaf, -1, hls.worldmodel->numleafs);
    State_Word(st, &hls.frametime);
    State_Double(st, &hls.player_time);
    State_Words(st, &hls.frames, 1);
    State_Word(st, &hl_carry);
    State_String(st, hls.startspot, sizeof(hls.startspot));
    State_Bytes(st, hls.styles, (int)sizeof(hls.styles));
    State_Range(st, &hls.num_edicts, 2, HL_EDICTS);
    State_String(st, hls.next_map, sizeof(hls.next_map));
    State_String(st, hls.next_spot, sizeof(hls.next_spot));
    State_Word(st, &hls.next_landmark);
    State_String(st, hls.next_load, sizeof(hls.next_load));
    State_Words(st, &view, 1);
    State_Words(st, &hl_cvars, 1);
    if (st->loading)
	memset(hl_cvar_at, 0, sizeof(hl_cvar_at));
    State_String(st, hl_commands, sizeof(hl_commands));
    State_Range(st, &hl_strings_used, 0, HL_STRING_BYTES);
    State_Block(st, hl_string_hash, HL_STRING_HASH);
    if (st->loading) {
	int i;
	hls.seen_from = leaf < 0 ? NULL : hls.worldmodel->leafs + leaf;
	hls.view = view ? HL_EdictAt(view) : NULL;
	for (i = 0; i < HL_STYLES; i++)
	    hls.styles[i][63] = 0;
	for (i = 0; i < HL_STRING_HASH; i++)
	    if (hl_string_hash[i] >= HL_STRING_BYTES)
		st->failed = true;
    }
    if (!hl_layout.third)
	State_Block(st, hl_thirds, HL_EDICTS * (int)(sizeof(*hl_thirds) / 4));
}

/* The names of what it has loaded, and where the library has a copy */
static void
HL_NamesState(state_t *st)
{
    static hl_ref_t given[HL_MODELS];
    static uint32_t sizes[HL_MODELS];
    static qboolean fresh[HL_MODELS];
    char name[MAX_QPATH];
    int i, count = 0;

    for (i = 1; i < HL_MODELS && !st->loading; i++)
	if (hls.models_name[i][0])
	    count = i + 1;
    State_Range(st, &count, 2, HL_MODELS);
    memset(given, 0, sizeof(given));
    memset(sizes, 0, sizeof(sizes));
    for (i = 1; i < count && !st->failed; i++) {
	strlcpy(name, hls.models_name[i], sizeof(name));
	given[i] = hls.given[i];
	State_String(st, name, sizeof(name));
	State_Words(st, &given[i], 1);
	fresh[i] = given[i] != hls.given[i] || strcmp(name, hls.models_name[i]);
	if (st->loading && strcmp(name, hls.models_name[i])) {
	    strlcpy(hls.models_name[i], name, sizeof(hls.models_name[i]));
	    /* (one that is not there was not there in the level either) */
	    hls.models[i] = name[0] ? Mod_ForName(name, false) : NULL;
	}
	cl.model_precache[i] = hls.models[i];
	if (given[i]) {
	    const studio_t *s = Studio_Data(hls.models[i]);
	    if (!s || given[i] < 0x10000 || (uint32_t)s->hdr->length > x86_size
		|| given[i] > x86_size - (uint32_t)s->hdr->length) {
		st->failed = true;
		return;
	    }
	    sizes[i] = (uint32_t)s->hdr->length;
	}
    }
    if (st->loading && !st->failed) {
	for (i = count; i < HL_MODELS; i++) {
	    hls.models_name[i][0] = 0;
	    hls.models[i] = cl.model_precache[i] = NULL;
	}
	memcpy(hls.given, given, sizeof(given));
    }
    count = 0;
    for (i = 0; i < HL_SOUNDS && !st->loading; i++)
	if (hls.sounds_name[i][0])
	    count = i + 1;
    State_Range(st, &count, 0, HL_SOUNDS);
    for (i = 0; i < HL_SOUNDS && !st->failed; i++) {
	if (i < count)
	    State_String(st, hls.sounds_name[i], sizeof(hls.sounds_name[i]));
	else if (st->loading)
	    hls.sounds_name[i][0] = 0;
    }
    count = 0;
    for (i = 0; i < HL_EVENTS && !st->loading; i++)
	if (hls.events_name[i][0])
	    count = i + 1;
    State_Range(st, &count, 0, HL_EVENTS);
    for (i = 0; i < HL_EVENTS && !st->failed; i++) {
	if (i < count)
	    State_String(st, hls.events_name[i], sizeof(hls.events_name[i]));
	else if (st->loading)
	    hls.events_name[i][0] = 0;
    }
    State_Range(st, &hl_num_usermsgs, 0, 192);
    for (i = 0; i < hl_num_usermsgs && !st->failed; i++)
	State_String(st, hl_usermsgs[i], sizeof(hl_usermsgs[i]));
    if (st->failed)
	return;

    HL_GuestState(st, given, sizes, HL_MODELS);
    for (i = 1; i < HL_MODELS && st->loading && !st->failed; i++)
	if (given[i] && fresh[i])
	    memcpy(HL_At(given[i], sizes[i]), Studio_Data(hls.models[i])->hdr, sizes[i]);
}

void
HL_GameState(state_t *st, int version)
{
    HL_NamesState(st);
    if (!st->failed)
	HL_ServerState(st);
    HL_WorldState(st);
    HL_PhysicsState(st);
    HL_ClientState(st);
    if (version < 10)
	return;
    State_Range(st, &hl_looked_from, 1, HL_MAXPLAYERS);
    State_Words(st, hl_limits, HL_LIMITS);
    HL_NetGameState(st);
}

/*
================
HL_Frame

A frame of the server.  What has it load another level is done here, with
nothing of the game's on the way back.
================
*/
void
HL_Frame(void)
{
    hl_usercmd_t cmd;
    float ms;
    int i;

    if (hl_net.joined) {
	HL_NetClientFrame();
	return;
    }
    if (hls.next_load[0]) {
	char name[64];
	strlcpy(name, hls.next_load, sizeof(name));
	hls.next_load[0] = 0;
	if (!HL_LoadGame(name))
	    HL_Restart();
	return;
    }
    if (hls.next_map[0]) {
	char map[64], spot[64];
	const qboolean landmark = hls.next_landmark;
	strlcpy(map, hls.next_map, sizeof(map));
	strlcpy(spot, hls.next_spot, sizeof(spot));
	hls.next_map[0] = 0;
	if (hl_net.maxplayers > 1) {
	    /* (nothing is carried over; and a level that is not here is this
	     * one once more, or it would be asked for again and again) */
	    if (!HL_MapValid(map))
		strlcpy(map, hls.name, sizeof(map));
	    (void)HL_StartMap(map);
	}
	else
	    HL_ChangeLevel(map, spot, landmark);
	return;
    }
    if (HL_GuestParked()) {
	/* (no time goes by for the level) */
	SCR_CenterPrint("This level came without paths\nfor its monsters.\n\n"
			"They are being made, this once.");
	HL_NetWaits();
	HL_GuestGoOn();
	if (!HL_GuestParked())
	    SCR_CenterPrint("");
	return;
    }
    if (hl_net.maxplayers == 1 && (hls.paused || key_dest != key_game))
	return;

    HL_UpdateMovevars();
    HL_GameLimits(false);
    hls.frametime = (float)host_frametime;
    hls.frames++;

    for (i = 1; i < hls.num_edicts; i++)	/* (for the frame that is over) */
	EV2(HL_Edict(i))->effects &= ~(EF_MUZZLEFLASH | HL_EF_NOINTERP);

    HL_NetFrameBegins();
    if (HL_GuestParked())
	return;

    /* (the player's time is in whole milliseconds) */
    ms = (float)(host_frametime * 1000.0) + hl_carry;
    HL_ClientMove(&cmd, (int)ms);
    hl_carry = ms - (int)ms;
    hls.player_time = hls.time + host_frametime - cmd.msec * 0.001;
    if (cmd.msec)
	HL_RunPlayer(HL_PLAYER, &cmd);
    if (HL_GuestParked())
	return;
    hl_globals.frametime = hls.frametime;
    HL_Physics();
    hls.time += host_frametime;
    HL_NetFrameEnds();
    HL_ServerExecute();
}

/* (forget.h) */
void HL_GameForget(void)
{
   FORGET(hls);
   FORGET(hl_strings_used);
   FORGET(hl_string_hash);
   FORGET(hl_usermsgs);
   FORGET(hl_msg_size);
   FORGET(hl_msg_type);
   FORGET(hl_msg_dest);
   FORGET(hl_msg_to);
   FORGET(hl_command_ent);
   FORGET(hl_commands);
   FORGET(hl_playable);
   FORGET(hl_carry);
   FORGET(hl_limits);
   hl_looked_from = 1;
   hl_numsurfs    = -1;
}
