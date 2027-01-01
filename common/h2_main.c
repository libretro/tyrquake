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
/* h2_main.c -- what holds Hexen II's game: the line between its server and
 * its client, the levels it goes back to, and its saved games */

#include <ctype.h>
#include <stdarg.h>

#include "forget.h"
#include "h2_local.h"
#include "h2_client.h"
#include "h2_server.h"
#include "cmd.h"
#include "savestate.h"
#include "screen.h"

#include <streams/file_stream.h>

RFILE *rfopen(const char *path, const char *mode);
int rfclose(RFILE *stream);
int64_t rfread(void *buffer, size_t elem_size, size_t elem_count, RFILE *stream);
int64_t rfwrite(void const *buffer, size_t elem_size, size_t elem_count, RFILE *stream);
int64_t rfseek(RFILE *stream, int64_t offset, int origin);
int64_t rftell(RFILE *stream);

h2_server_t *h2_sv_p;
h2_server_static_t h2_svs;
h2_client_t *h2_host_client;

qboolean hexen2_game, hexen2_portals;

int h2_current_skill;
unsigned h2_info_mask, h2_info_mask2;
int h2_host_string_count;

cvar_t h2_cl_playerclass = { "_cl_playerclass", "0", true };
cvar_t h2_randomclass = { "randomclass", "0" };

static qboolean h2_ready;	/* the memory is there */
static double h2_old_time;	/* of the level that was left */

static const char h2_classes[H2_CLASSES][16] = {
    "Paladin", "Crusader", "Necromancer", "Assassin", "Demoness"
};

/* ----------------------------------------------------------------------
 * What the server says.  It is read where it was written.
 * ------------------------------------------------------------------- */

void
H2_Buffer(sizebuf_t *b, byte *data, int size)
{
    memset(b, 0, sizeof(*b));
    b->data = data;
    b->maxsize = size;
}

/* (the coordinates and angles are whole: nothing is saved on this line) */
void H2_MSG_WriteCoord(sizebuf_t *sb, float f) { MSG_WriteFloat(sb, f); }
float H2_MSG_ReadCoord(void) { return MSG_ReadFloat(); }

void
H2_MSG_WriteAngle(sizebuf_t *sb, float f)
{
    MSG_WriteShort(sb, (int)floorf(f * (65536.0f / 360.0f) + 0.5f) & 65535);
}

float
H2_MSG_ReadAngle(void)
{
    return (float)MSG_ReadShort() * (360.0f / 65536.0f);
}

/* ----------------------------------------------------------------------
 * Memory
 * ------------------------------------------------------------------- */

void *
H2_HunkAlloc(int size, const char *name)
{
    (void)name;
    return Hunk_Alloc(size);
}

char *
H2_Strdup(const char *s)
{
    const size_t size = strlen(s) + 1;
    char *p = (char *)Hunk_Alloc((int)size);

    memcpy(p, s, size);
    return p;
}

void
H2_ClearMemory(void)
{
    Host_ClearMemory();
    memset(h2_sv_p, 0, sizeof(*h2_sv_p));
    h2_checkleaf = NULL;
}

void
H2_Cvar(cvar_t *v)
{
    if (Cvar_FindVar(v->name))	/* (Quake's own; it goes by this one's value) */
	v->value = (float)atof(v->string);
    else
	Cvar_RegisterVariable(v);
}

/* ----------------------------------------------------------------------
 * Text that is kept
 * ------------------------------------------------------------------- */

typedef struct h2_level_s {
    struct h2_level_s *next;
    char name[MAX_QPATH];
    int size;			/* of its text */
    h2_file_t packed;
} h2_level_t;

static h2_level_t *h2_levels;	/* as they were left */
static h2_file_t h2_clients;	/* the player, as he left one */
static h2_file_t h2_text;	/* the one level that is written or read */
int h2_scanned;

static void
H2_FAppend(h2_file_t *f, const char *data, int size)
{
    if (f->size + size + 1 > f->room) {
	const int room = (f->size + size + 1) * 2 + 65536;
	char *more = (char *)realloc(f->data, room);
	if (!more)
	    Host_Error("Hexen II: no memory to keep a level in");
	f->data = more;
	f->room = room;
    }
    if (size)
	memcpy(f->data + f->size, data, size);
    f->size += size;
    f->data[f->size] = 0;
}

void
H2_FPrintf(h2_file_t *f, const char *fmt, ...)
{
    char line[2048];
    va_list args;
    int len;

    va_start(args, fmt);
    len = vsnprintf(line, sizeof(line), fmt, args);
    va_end(args);
    if (len > (int)sizeof(line) - 1)
	len = sizeof(line) - 1;
    if (len > 0)
	H2_FAppend(f, line, len);
}

static void
H2_FFree(h2_file_t *f)
{
    free(f->data);
    memset(f, 0, sizeof(*f));
}

/* A line, without its end */
qboolean
H2_FGets(h2_file_t *f, char *line, int size)
{
    int n = 0;

    if (f->at >= f->size)
	return false;
    while (f->at < f->size && f->data[f->at] != '\n') {
	if (n < size - 1 && f->data[f->at] != '\r')
	    line[n++] = f->data[f->at];
	f->at++;
    }
    f->at++;
    line[n] = 0;
    return true;
}

/* (sscanf takes the length of all that it is given, each time) */
const char *
H2_FPeek(h2_file_t *f)
{
    static char ahead[96];

    strlcpy(ahead, f->at < f->size ? f->data + f->at : "", sizeof(ahead));
    return ahead;
}

static double
H2_FNumber(h2_file_t *f)
{
    char line[64];

    return H2_FGets(f, line, sizeof(line)) ? atof(line) : 0;
}

/* A level's text says the same few hundred things again and again, and the
 * save states carry the texts of all the levels: they are kept as so many
 * bytes, then so many of what went by up to 64K before, and so on. */
#define H2_HASH_BITS 14

static void
H2_PackNumber(h2_file_t *to, int n)
{
    char c;

    for (; n > 127; n >>= 7) {
	c = (char)(n & 127);
	H2_FAppend(to, &c, 1);
    }
    c = (char)(n | 128);	/* the last of it */
    H2_FAppend(to, &c, 1);
}

static void
H2_Pack(const h2_file_t *from, h2_file_t *to)
{
    static int last[1 << H2_HASH_BITS];
    const byte *s = (const byte *)from->data;
    int at = 0, done = 0, was, len;
    unsigned h;
    char back[2];

    memset(last, 0, sizeof(last));	/* (places, from 1) */
    to->size = to->at = 0;
    while (at + 6 <= from->size) {
	h = s[at] | s[at + 1] << 8 | s[at + 2] << 16 | (unsigned)s[at + 3] << 24;
	h ^= (s[at + 4] | s[at + 5] << 8) * 0x9e5u;
	h = (h * 2654435761u) >> (32 - H2_HASH_BITS);
	was = last[h] - 1;
	last[h] = at + 1;
	len = 0;
	if (was >= 0 && at - was < 65536)
	    while (at + len < from->size && s[was + len] == s[at + len])
		len++;
	if (len < 6) {
	    at++;
	    continue;
	}
	H2_PackNumber(to, at - done);
	H2_FAppend(to, from->data + done, at - done);
	H2_PackNumber(to, len);
	back[0] = (char)((at - was) & 255);
	back[1] = (char)((at - was) >> 8);
	H2_FAppend(to, back, 2);
	at += len;
	done = at;
    }
    H2_PackNumber(to, from->size - done);
    H2_FAppend(to, from->data + done, from->size - done);
}

static int
H2_UnpackNumber(const h2_file_t *from, int *at)
{
    int n = 0, shift = 0, c = 0;

    while (*at < from->size && shift < 28 && !(c & 128)) {
	c = (byte)from->data[(*at)++];
	n |= (c & 127) << shift;
	shift += 7;
    }
    return n;
}

static qboolean
H2_Unpack(const h2_file_t *from, int size, h2_file_t *to)
{
    int at = 0, n, back;

    to->size = to->at = 0;
    if (to->room <= size) {
	char *more = (char *)realloc(to->data, size + 1);
	if (!more)
	    return false;
	to->data = more;
	to->room = size + 1;
    }
    for (;;) {
	n = H2_UnpackNumber(from, &at);
	if (n > size - to->size || n > from->size - at)
	    return false;
	memcpy(to->data + to->size, from->data + at, n);
	to->size += n;
	at += n;
	if (at == from->size)
	    break;
	n = H2_UnpackNumber(from, &at);
	if (from->size - at < 2 || n > size - to->size)
	    return false;
	back = (byte)from->data[at] | (byte)from->data[at + 1] << 8;
	at += 2;
	if (!back || back > to->size)
	    return false;
	for (; n > 0; n--, to->size++)
	    to->data[to->size] = to->data[to->size - back];
    }
    to->data[to->size] = 0;
    return to->size == size;
}

static h2_level_t *
H2_KeptLevel(const char *name)
{
    h2_level_t *l;

    for (l = h2_levels; l; l = l->next)
	if (!strcasecmp(l->name, name))
	    return l;
    return NULL;
}

/* Keeps what was written */
static void
H2_KeepLevel(const char *name, const h2_file_t *text)
{
    h2_level_t *l = H2_KeptLevel(name);

    if (!l) {
	l = (h2_level_t *)calloc(1, sizeof(*l));
	if (!l)
	    Host_Error("Hexen II: no memory to keep a level in");
	strlcpy(l->name, name, sizeof(l->name));
	l->next = h2_levels;
	h2_levels = l;
    }
    l->size = text->size;
    H2_Pack(text, &l->packed);
}

static void
H2_ForgetLevels(void)
{
    while (h2_levels) {
	h2_level_t *l = h2_levels;
	h2_levels = l->next;
	H2_FFree(&l->packed);
	free(l);
    }
    H2_FFree(&h2_clients);
}

/* ----------------------------------------------------------------------
 * The lines of strings.txt
 * ------------------------------------------------------------------- */

static char *h2_strings;
static int *h2_string_at;

void
H2_LoadStrings(void)
{
    char *s;
    int count = 0;

    h2_host_string_count = 0;
    h2_strings = (char *)COM_LoadHunkFile("strings.txt");
    if (!h2_strings)
	Host_Error("Hexen II: there is no strings.txt");
    for (s = h2_strings; *s; s++)
	count += *s == '\n' || (*s == '\r' && s[1] != '\n');
    h2_string_at = (int *)Hunk_Alloc((count + 1) * sizeof(int));
    for (s = h2_strings; *s && h2_host_string_count < count;) {
	h2_string_at[h2_host_string_count++] = (int)(s - h2_strings);
	while (*s && *s != '\r' && *s != '\n')
	    s++;
	if (*s == '\r' && s[1] == '\n')
	    *s++ = 0;
	if (*s)
	    *s++ = 0;
    }
}

const char *
H2_GetString(int i)
{
    return i < 0 || i >= h2_host_string_count ? "" : h2_strings + h2_string_at[i];
}

/* ----------------------------------------------------------------------
 * A level, as text
 * ------------------------------------------------------------------- */

int
H2_SaveGamestate(qboolean clients)
{
    h2_file_t *f;
    int i;

    if (clients) {
	f = &h2_clients;
    } else
	f = &h2_text;
    f->size = f->at = 0;

    if (!clients) {
	H2_FPrintf(f, "%f\n%f\n", skill.value, h2_sv.time);
	for (i = 0; i < H2_MAX_LIGHTSTYLES; i++)
	    H2_FPrintf(f, "%s\n", h2_sv.lightstyles[i] ? h2_sv.lightstyles[i] : "m");
	H2_SV_SaveEffects(f);
	H2_FPrintf(f, "-1\n");
	H2_ED_WriteGlobals(f);
    }
    for (i = 1; i < (clients ? 2 : h2_sv.num_edicts); i++) {
	h2_edict_t *ent = H2_EDICT_NUM(i);
	if ((int)ent->v.flags & FL_ARCHIVE_OVERRIDE)
	    continue;
	if (clients && !h2_svs.clients->active)
	    continue;
	H2_FPrintf(f, "%i\n", i);
	H2_ED_Write(f, ent);
    }
    if (!clients)
	H2_KeepLevel(h2_sv.name, f);
    return 0;
}

enum { H2_COMEBACK, H2_PLAYER_ONLY, H2_LOADGAME, H2_RESPAWN };

static void H2_RestoreClients(int mode);

/* The things of a text into the level that runs */
static qboolean
H2_LoadEdicts(h2_file_t *f)
{
    qboolean fine = true;
    char line[32], *text, *end;
    const char *start;
    char was;

    while (H2_FGets(f, line, sizeof(line))) {
	const int num = atoi(line);
	h2_edict_t *ent;

	if (!line[0])
	    continue;
	text = f->data + f->at;
	end = strchr(text, '}');
	if (!end || num < -1 || num >= H2_MAX_EDICTS)
	    return false;
	end++;
	was = *end;
	*end = 0;
	f->at = (int)(end - f->data);
	start = COM_Parse(text);
	if (!start || strcmp(com_token, "{"))
	    return false;
	if (num == -1) {
	    H2_ED_ParseGlobals(start);
	    *h2_sv_globals.startspot = H2_PR_SetEngineString(h2_sv.startspot);
	} else {
	    ent = H2_EDICT_NUM(num);
	    ent->free = false;	/* (it says when it is) */
	    H2_ED_ParseEdict(start, ent);
	    ent->v.stats_restored = true;
	    if (!ent->free) {
		if (num >= h2_sv.num_edicts)
		    h2_sv.num_edicts = num + 1;	/* it came as the game went */
		H2_SV_LinkEdict(ent, false);
		if (ent->v.modelindex && ent->v.model)
		    ent->v.modelindex = H2_SV_ModelIndex(H2_PR_GetString(ent->v.model));
	    }
	}
	*end = was;
	if (was == '\n')
	    f->at++;
    }
    return fine;
}

static qboolean
H2_LoadGamestate(const char *level, const char *startspot, int mode)
{
    char line[128];
    h2_level_t *l = H2_KeptLevel(level);
    h2_file_t *f;
    double played;
    int i;

    if (!l)
	return false;
    f = &h2_text;
    if (!H2_Unpack(&l->packed, l->size, f))
	Host_Error("Hexen II: what was kept of %s is damaged", level);
    Cvar_SetValue("skill", (float)H2_FNumber(f));
    played = H2_FNumber(f);

    H2_SV_SpawnServer(level, startspot);
    if (!h2_sv.active)
	return false;
    for (i = 0; i < H2_MAX_LIGHTSTYLES; i++) {
	if (!H2_FGets(f, line, sizeof(line)))
	    break;
	h2_sv.lightstyles[i] = H2_Strdup(line);
    }
    H2_SV_LoadEffects(f);
    if (!H2_LoadEdicts(f))
	Host_Error("Hexen II: what was kept of %s is damaged", level);

    h2_sv.time = played;
    if (mode == H2_COMEBACK)
	h2_sv.paused = true;
    if (mode != H2_LOADGAME) {
	*h2_sv_globals.serverflags = h2_svs.serverflags;
	H2_RestoreClients(mode);
    }
    return true;
}

static void
H2_RestoreClients(int mode)
{
    const double since = mode == H2_RESPAWN ? 0 : h2_sv.time - h2_old_time;
    h2_edict_t *ent;
    int i;

    h2_host_client = h2_svs.clients;
    if (!h2_clients.size || !h2_sv.active)
	return;
    h2_clients.at = 0;
    if (!H2_LoadEdicts(&h2_clients))
	Host_Error("Hexen II: what was kept of the player is damaged");
    if (h2_host_client->active) {
	ent = h2_host_client->edict;
	ent->v.team = (float)((h2_host_client->colors & 15) + 1);
	ent->v.netname = H2_PR_SetEngineString(h2_host_client->name);
	ent->v.playerclass = h2_host_client->playerclass;
	for (i = 0; i < H2_NUM_SPAWN_PARMS; i++)
	    h2_sv_globals.parm[i] = h2_host_client->spawn_parms[i];
	*h2_sv_globals.time = (float)h2_sv.time;
	*h2_sv_globals.self = H2_EDICT_TO_PROG(ent);
	H2_G_FLOAT(H2_OFS_PARM0) = (float)since;
	H2_PR_ExecuteProgram(*h2_sv_globals.ClientReEnter);
    }
    H2_SaveGamestate(true);
}

/* ----------------------------------------------------------------------
 * What the player asks for
 * ------------------------------------------------------------------- */

static void
H2_Class(int class_)
{
    h2_client_t *client = h2_host_client;
    h2_edict_t *ent = client->edict;

    if (class_ < 1 || class_ > H2_CLASSES)
	return;
    if (h2_sv.loadgame || client->playerclass) {
	if (ent->v.playerclass)
	    class_ = (int)ent->v.playerclass;
	else if (client->playerclass)
	    class_ = (int)client->playerclass;
    }
    client->playerclass = (float)class_;
    ent->v.playerclass = (float)class_;
    *h2_sv_globals.self = H2_EDICT_TO_PROG(ent);
    H2_PR_ExecuteProgram(*h2_sv_globals.ClassChangeWeapon);
}

/* The player into the level */
static void
H2_Spawn(void)
{
    h2_client_t *client = h2_host_client;
    h2_edict_t *ent = client->edict;
    int i;

    h2_sv.paused = false;
    if (h2_sv.loadgame || ent->v.stats_restored)
	return;
    memset(&ent->v, 0, h2_progs->entityfields * 4);
    ent->v.team = 1;
    ent->v.netname = H2_PR_SetEngineString(client->name);
    ent->v.playerclass = client->playerclass;
    for (i = 0; i < H2_NUM_SPAWN_PARMS; i++)
	h2_sv_globals.parm[i] = client->spawn_parms[i];
    *h2_sv_globals.time = (float)h2_sv.time;
    *h2_sv_globals.self = H2_EDICT_TO_PROG(ent);
    H2_PR_ExecuteProgram(*h2_sv_globals.ClientConnect);
    H2_PR_ExecuteProgram(*h2_sv_globals.PutClientInServer);
}

static void
H2_Give(const char *what, int value)
{
    if (what[0] >= '2' && what[0] <= '9')
	h2_sv_player->v.items = (float)((int)h2_sv_player->v.items
					| (1 << (what[0] - '2')));
    else if (what[0] == 'h')
	h2_sv_player->v.health = (float)value;
}

static void
H2_SetPos(void)
{
    int i;

    if (Cmd_Argc() != 4 && Cmd_Argc() != 7) {
	Con_Printf("setpos x y z [pitch yaw roll]\n");
	return;
    }
    for (i = 0; i < 3; i++)
	h2_sv_player->v.origin[i] = Q_atof(Cmd_Argv(i + 1));
    VectorCopy(vec3_origin, h2_sv_player->v.velocity);
    if (Cmd_Argc() == 7) {
	for (i = 0; i < 3; i++)
	    h2_sv_player->v.angles[i] = Q_atof(Cmd_Argv(i + 4));
	h2_sv_player->v.fixangle = 1;
    }
    H2_SV_LinkEdict(h2_sv_player, false);
}

/* The commands that go to the server */
static const char h2_asks[][12] = {
    "playerclass", "kill", "pause", "god", "notarget", "noclip", "give",
    "setpos"
};

static qboolean
H2_IsAsk(const char *cmd)
{
    int i;

    for (i = 0; i < H2_COUNT(h2_asks); i++)
	if (!strcasecmp(cmd, h2_asks[i]))
	    return true;
    return false;
}

static void
H2_Ask(const char *cmd)
{
    h2_host_client = h2_svs.clients;
    h2_sv_player = h2_host_client->edict;
    if (!strcasecmp(cmd, "playerclass"))
	Cvar_SetValue("_cl_playerclass", (float)qclamp(atoi(Cmd_Argv(1)), 1, H2_CLASSES));
    else if (!strcasecmp(cmd, "pause")) {
	h2_sv.paused = !h2_sv.paused;
	cl.paused = h2_sv.paused;
    } else if (!strcasecmp(cmd, "kill")) {
	if (h2_sv_player->v.health <= 0 && h2_sv_player->v.deadflag != H2_DEAD_NO)
	    return;
	*h2_sv_globals.time = (float)h2_sv.time;
	*h2_sv_globals.self = H2_EDICT_TO_PROG(h2_sv_player);
	H2_PR_ExecuteProgram(*h2_sv_globals.ClientKill);
    } else if (!strcasecmp(cmd, "god")) {
	h2_sv_player->v.flags = (float)((int)h2_sv_player->v.flags ^ H2_FL_GODMODE);
	Con_Printf("godmode %s\n", (int)h2_sv_player->v.flags & H2_FL_GODMODE ? "ON" : "OFF");
    } else if (!strcasecmp(cmd, "notarget")) {
	h2_sv_player->v.flags = (float)((int)h2_sv_player->v.flags ^ H2_FL_NOTARGET);
	Con_Printf("notarget %s\n", (int)h2_sv_player->v.flags & H2_FL_NOTARGET ? "ON" : "OFF");
    } else if (!strcasecmp(cmd, "noclip")) {
	const qboolean on = h2_sv_player->v.movetype != H2_MOVETYPE_NOCLIP;
	h2_sv_player->v.movetype = (float)(on ? H2_MOVETYPE_NOCLIP : H2_MOVETYPE_WALK);
	Con_Printf("noclip %s\n", on ? "ON" : "OFF");
    } else if (!strcasecmp(cmd, "give"))
	H2_Give(Cmd_Argv(1), atoi(Cmd_Argv(2)));
    else if (!strcasecmp(cmd, "setpos"))
	H2_SetPos();
}

void
H2_SV_BroadcastPrintf(const char *fmt, ...)
{
    char text[1024];
    va_list args;

    va_start(args, fmt);
    vsnprintf(text, sizeof(text), fmt, args);
    va_end(args);
    Con_Printf("%s", text);
}

void
H2_ClientCommands(const char *fmt, ...)
{
    char text[1024];
    va_list args;

    va_start(args, fmt);
    vsnprintf(text, sizeof(text), fmt, args);
    va_end(args);
    H2_MSG_WriteByte(&h2_host_client->message, H2_svc_stufftext);
    H2_MSG_WriteString(&h2_host_client->message, text);
}

/* ----------------------------------------------------------------------
 * The game
 * ------------------------------------------------------------------- */

qboolean
H2_Portals(void)
{
    return hexen2_portals;
}

qboolean
H2_Active(void)
{
    return h2_ready && h2_sv.active;
}

const char *
H2_ClassName(int class_)
{
    return h2_classes[qclamp(class_, 1, H2_CLASSES) - 1];
}

const char *
H2_ClassModel(int class_)
{
    static const char models[H2_CLASSES][24] = {
	"models/paladin.mdl", "models/crusader.mdl", "models/necro.mdl",
	"models/assassin.mdl", "models/succubus.mdl"
    };
    return models[qclamp(class_, 1, H2_CLASSES) - 1];
}

void
H2_SV_DropClient(qboolean crash)
{
    Con_DPrintf("Hexen II: the player's line went (%d)\n", crash);
    Host_Error("Hexen II: the game lost its player");
}

/* The player comes to the level that was made */
static void
H2_Connect(qboolean keep)
{
    H2_CL_NewLevel();
    if (!keep || !h2_svs.clients->active)
	H2_SV_ConnectClient(keep);
    h2_host_client = h2_svs.clients;
    h2_sv_player = h2_host_client->edict;
    H2_Class((int)h2_cl_playerclass.value);
    H2_Spawn();
    h2_host_client->spawned = true;
    H2_CL_Begin();
}

qboolean
H2_StartMap(const char *map)
{
    if (!h2_ready)
	return false;
    H2_ForgetLevels();
    h2_info_mask = h2_info_mask2 = 0;
    h2_svs.serverflags = 0;
    h2_svs.changelevel_issued = false;
    memset(h2_svs.clients, 0, sizeof(*h2_svs.clients));
    if (h2_cl_playerclass.value < 1)	/* (the menu asks; a command line may not) */
	Cvar_SetValue("_cl_playerclass", 1);
    H2_SV_SpawnServer(map, NULL);
    if (h2_sv.active)
	H2_Connect(false);
    return true;
}

qboolean
H2_StopGame(void)
{
    if (!h2_ready || !h2_sv.active)
	return false;
    h2_sv.active = false;
    H2_CL_Stop();
    return true;
}

static void
H2_ChangeLevel2(void)
{
    char level[MAX_QPATH], spot[MAX_QPATH];
    const char *startspot = Cmd_Argc() > 2 ? spot : NULL;

    if (Cmd_Argc() < 2)
	return;
    strlcpy(level, Cmd_Argv(1), sizeof(level));
    strlcpy(spot, Cmd_Argv(2), sizeof(spot));
    if (!COM_FileExists(va("maps/%s.bsp", level))) {
	Con_Printf("Hexen II: there is no level %s\n", level);
	h2_svs.changelevel_issued = false;
	return;
    }
    h2_svs.changelevel_issued = true;	/* (the console asks too) */
    SCR_BeginLoadingPlaque();
    h2_svs.serverflags = (int)*h2_sv_globals.serverflags;
    h2_old_time = h2_sv.time;
    H2_SaveGamestate(false);
    if (!H2_LoadGamestate(level, startspot, H2_COMEBACK)) {
	H2_SV_SpawnServer(level, startspot);
	if (!h2_sv.active)
	    Host_Error("Hexen II: cannot run %s", level);
	H2_RestoreClients(H2_COMEBACK);
    }
    H2_Connect(true);
}

void
H2_ChangeLevel(void)
{
    char level[MAX_QPATH];

    strlcpy(level, Cmd_Argv(1), sizeof(level));
    if (!COM_FileExists(va("maps/%s.bsp", level))) {
	Con_Printf("Hexen II: there is no level %s\n", level);
	return;
    }
    SCR_BeginLoadingPlaque();
    h2_svs.serverflags = (int)*h2_sv_globals.serverflags;
    H2_SV_SpawnServer(level, NULL);
    if (!h2_sv.active)
	Host_Error("Hexen II: cannot run %s", level);
    H2_Connect(true);
}

void
H2_Restart(void)
{
    const qboolean restore = !strcasecmp(Cmd_Argv(1), "restore");
    char level[MAX_QPATH], spot[MAX_QPATH];

    strlcpy(level, h2_sv.name, sizeof(level));
    strlcpy(spot, h2_sv.startspot, sizeof(spot));
    SCR_BeginLoadingPlaque();
    if (!restore || !H2_LoadGamestate(level, spot, H2_RESPAWN)) {
	H2_SV_SpawnServer(level, spot);
	if (!h2_sv.active)
	    Host_Error("Hexen II: cannot run %s", level);
	if (restore)
	    H2_RestoreClients(H2_COMEBACK);
    }
    H2_Connect(true);
}

void
H2_Frame(void)
{
    *h2_sv_globals.frametime = (float)host_frametime;
    H2_SV_ClearDatagram();
    H2_CL_Move();
    H2_SV_RunClients();
    if (!h2_sv.paused && key_dest == key_game)
	H2_SV_Physics();
    H2_SV_SendClientMessages();
}

void
H2_ReadFromServer(void)
{
    H2_CL_Read();
    H2_SV_CleanupEnts();
}

qboolean
H2_ConsoleCommand(void)
{
    const char *cmd = Cmd_Argv(0);

    if (!h2_ready)
	return false;
    if (!h2_sv.active) {
	if (strcasecmp(cmd, "playerclass") || Cmd_Argc() < 2)
	    return false;
	/* the next game's */
	Cvar_SetValue("_cl_playerclass", (float)qclamp(atoi(Cmd_Argv(1)), 1, H2_CLASSES));
	return true;
    }
    if (!strcasecmp(cmd, "changelevel2")) {
	H2_ChangeLevel2();
	return true;
    }
    if (!strcasecmp(cmd, "playerclass") && Cmd_Argc() < 2) {
	Con_Printf("\"playerclass\" is %d (\"%s\")\n", (int)h2_cl_playerclass.value,
		   H2_ClassName((int)h2_cl_playerclass.value));
	return true;
    }
    if (H2_IsAsk(cmd)) {
	H2_Ask(cmd);
	return true;
    }
    return false;
}

/* ----------------------------------------------------------------------
 * Saved games: the levels that are kept, one after another
 * ------------------------------------------------------------------- */

#define H2_SAVE_LINE "Hexen II 1"

static qboolean
H2_SavePath(const char *name, char *path, size_t size)
{
    if (strstr(name, "..") || strchr(name, '/') || strchr(name, '\\'))
	return false;
    if (COM_JoinPath(path, size, com_savedir, '/', name) < 0)
	return false;
    COM_DefaultExtension(path, size, ".sav");
    return true;
}

static void
H2_WriteGame(h2_file_t *f)
{
    const h2_level_t *l;
    int i;

    H2_FPrintf(f, "%s\n%f\n%d\n%u\n%u\n%d\n", h2_sv.name, skill.value,
	       (int)*h2_sv_globals.serverflags, h2_info_mask, h2_info_mask2,
	       (int)h2_svs.clients->playerclass);
    H2_FPrintf(f, "%s\n%f\n", h2_sv.startspot, h2_old_time);
    for (i = 0; i < H2_NUM_SPAWN_PARMS; i++)
	H2_FPrintf(f, "%f\n", h2_svs.clients->spawn_parms[i]);
    H2_FPrintf(f, "%d\n", h2_clients.size);
    if (h2_clients.size)
	H2_FAppend(f, h2_clients.data, h2_clients.size);
    for (l = h2_levels; l; l = l->next) {
	if (!H2_Unpack(&l->packed, l->size, &h2_text))
	    Host_Error("Hexen II: what was kept of %s is damaged", l->name);
	H2_FPrintf(f, "%s\n%d\n", l->name, l->size);
	H2_FAppend(f, h2_text.data, l->size);
    }
}

qboolean
H2_SaveGame(const char *name)
{
    char path[MAX_OSPATH], comment[40];
    h2_file_t text;
    RFILE *f;
    int i;

    if (!H2_Active())
	return false;
    if (h2_svs.clients->edict->v.health <= 0 || cl.intermission
	|| !h2_svs.clients->spawned) {
	Con_Printf("Can't save now\n");
	return true;
    }
    if (!H2_SavePath(name, path, sizeof(path))) {
	Con_Printf("That is no name for a saved game\n");
	return true;
    }
    /* (in the lines Quake's menu reads of its own) */
    snprintf(comment, sizeof(comment), "%-21.21s %3d:%02d", H2_SV_GetLevelname(),
	     (int)h2_sv.time / 60, (int)h2_sv.time % 60);
    for (i = 0; comment[i]; i++)
	if (comment[i] == ' ' || comment[i] == '\n' || comment[i] == '\r')
	    comment[i] = '_';

    memset(&text, 0, sizeof(text));
    H2_SaveGamestate(false);
    H2_FPrintf(&text, "5\n%s\n%s\n", comment, H2_SAVE_LINE);
    H2_WriteGame(&text);
    f = rfopen(path, "wb");
    if (!f || rfwrite(text.data, 1, text.size, f) != text.size)
	Con_Printf("ERROR: couldn't write %s\n", path);
    else
	Con_Printf("Game saved.\n");
    if (f)
	rfclose(f);
    H2_FFree(&text);
    return true;
}

/* So many bytes that follow */
static qboolean
H2_ReadPart(h2_file_t *from, h2_file_t *to)
{
    const int size = (int)H2_FNumber(from);

    if (size < 0 || size > from->size - from->at)
	return false;
    to->size = to->at = 0;
    if (size)
	H2_FAppend(to, from->data + from->at, size);
    from->at += size;
    return true;
}

static qboolean
H2_ReadGame(h2_file_t *f)
{
    char map[MAX_QPATH], name[MAX_QPATH], spot[MAX_QPATH];
    float parms[H2_NUM_SPAWN_PARMS];
    int i, class_, flags;

    if (!H2_FGets(f, map, sizeof(map)))
	return false;
    Cvar_SetValue("skill", (float)H2_FNumber(f));
    flags = (int)H2_FNumber(f);
    h2_info_mask = (unsigned)H2_FNumber(f);
    h2_info_mask2 = (unsigned)H2_FNumber(f);
    class_ = (int)H2_FNumber(f);	/* (qclamp looks at it more than once) */
    class_ = qclamp(class_, 1, H2_CLASSES);
    H2_FGets(f, spot, sizeof(spot));
    h2_old_time = H2_FNumber(f);
    for (i = 0; i < H2_NUM_SPAWN_PARMS; i++)
	parms[i] = (float)H2_FNumber(f);

    H2_ForgetLevels();
    if (!H2_ReadPart(f, &h2_clients))
	return false;
    while (H2_FGets(f, name, sizeof(name))) {
	if (!H2_ReadPart(f, &h2_text))
	    return false;
	H2_KeepLevel(name, &h2_text);
    }

    Cvar_SetValue("_cl_playerclass", (float)class_);
    h2_svs.serverflags = flags;
    h2_svs.changelevel_issued = false;
    memset(h2_svs.clients, 0, sizeof(*h2_svs.clients));
    if (!H2_LoadGamestate(map, spot, H2_LOADGAME))
	return false;
    memcpy(h2_svs.clients->spawn_parms, parms, sizeof(parms));
    if (h2_sv_globals.cl_playerclass)
	*h2_sv_globals.cl_playerclass = (float)class_;
    h2_sv.paused = true;	/* until he is there */
    h2_sv.loadgame = true;
    H2_Connect(true);
    return true;
}

qboolean
H2_LoadGame(const char *name)
{
    char path[MAX_OSPATH], line[64];
    h2_file_t text;
    int64_t size;
    RFILE *f;

    if (!h2_ready || !H2_SavePath(name, path, sizeof(path))
	|| !(f = rfopen(path, "rb")))
	return false;
    memset(&text, 0, sizeof(text));
    rfseek(f, 0, SEEK_END);
    size = rftell(f);
    rfseek(f, 0, SEEK_SET);
    if (size > 0 && size < 64 * 1024 * 1024)
	text.data = (char *)malloc((size_t)size + 1);
    if (text.data) {
	text.size = (int)rfread(text.data, 1, (size_t)size, f);
	if (text.size < 0)
	    text.size = 0;
	text.room = (int)size + 1;
	text.data[text.size] = 0;
    }
    rfclose(f);
    if (!H2_FGets(&text, line, sizeof(line)) || !H2_FGets(&text, line, sizeof(line))
	|| !H2_FGets(&text, line, sizeof(line)) || strcmp(line, H2_SAVE_LINE)) {
	H2_FFree(&text);
	return false;
    }
    SCR_BeginLoadingPlaque();
    if (!H2_ReadGame(&text)) {
	Con_Printf("%s is damaged\n", name);
	H2_StopGame();
	SCR_EndLoadingPlaque();
    }
    H2_FFree(&text);
    return true;
}

/* ------------------------------------------------------------------- */

void
H2_Init(void)
{
    if (!hexen2_game)
	return;
    h2_sv_p = (h2_server_t *)Hunk_Alloc(sizeof(*h2_sv_p));
    h2_svs.maxclients = h2_svs.maxclientslimit = 1;
    h2_svs.clients = (h2_client_t *)Hunk_Alloc(sizeof(*h2_svs.clients));
    r_tinttab = (const byte *)COM_LoadHunkFile("gfx/tinttab.lmp");
    r_overtab = (const byte *)COM_LoadHunkFile("gfx/tinttab2.lmp");
    if (!r_tinttab || !r_overtab)
	r_tinttab = NULL;
    H2_Cvar(&h2_cl_playerclass);
    H2_Cvar(&h2_randomclass);
    H2_PR_Init();
    H2_SV_Init();
    H2_CL_Init();
    h2_ready = true;
}

void
H2_Shutdown(void)
{
    H2_ForgetLevels();
    H2_FFree(&h2_text);
    r_tinttab = r_overtab = NULL;
    h2_ready = false;
}

/* ----------------------------------------------------------------------
 * Save states
 * ------------------------------------------------------------------- */

static void
H2_FileState(state_t *st, h2_file_t *f)
{
    int size = f->size;

    State_Range(st, &size, 0, 16 * 1024 * 1024);
    if (st->loading && size + 1 > f->room) {
	char *more = (size_t)size > st->size - st->at ? NULL
		   : (char *)realloc(f->data, size + 1);
	if (!more) {
	    st->failed = true;
	    return;
	}
	f->data = more;
	f->room = size + 1;
    }
    if (size)
	State_Bytes(st, f->data, size);
    if (!st->loading)
	return;
    f->size = size;
    f->at = 0;
    if (f->data)
	f->data[size] = 0;
}

/* The levels that were left, as they are packed */
static void
H2_LevelsState(state_t *st)
{
    h2_level_t *l, **at = &h2_levels;
    int i, count = 0;

    for (l = h2_levels; l; l = l->next)
	count++;
    State_Range(st, &count, 0, 256);
    for (i = 0; i < count && !st->failed; i++) {
	if (!*at)
	    *at = (h2_level_t *)calloc(1, sizeof(**at));
	l = *at;
	if (!l) {
	    st->failed = true;
	    return;
	}
	State_String(st, l->name, sizeof(l->name));
	State_Range(st, &l->size, 0, 16 * 1024 * 1024);
	H2_FileState(st, &l->packed);
	at = &l->next;
    }
    while (st->loading && *at) {
	l = *at;
	*at = l->next;
	H2_FFree(&l->packed);
	free(l);
    }
    H2_FileState(st, &h2_clients);
}

int
H2_StateNames(void)
{
    unsigned sum = 5381;
    const char *s;
    int i;

    for (i = 1; i < H2_MAX_MODELS && h2_sv.model_precache[i]; i++)
	for (s = h2_sv.model_precache[i]; *s; s++)
	    sum = sum * 33 + (byte)*s;
    for (i = 1; i < H2_MAX_SOUNDS && h2_sv.sound_precache[i]; i++)
	for (s = h2_sv.sound_precache[i]; *s; s++)
	    sum = sum * 33 + (byte)*s;
    return (int)sum;
}

void
H2_StateLevel(h2_state_level_t *l)
{
    memset(l, 0, sizeof(*l));
    l->progs_crc = h2_pr_crc;
    l->entityfields = h2_progs->entityfields;
    l->numglobals = h2_progs->numglobals;
    l->num_edicts = h2_sv.num_edicts;
    l->names = H2_StateNames();
    l->seed = (int)h2_sv.seed;
    l->skill = h2_current_skill;
    l->class_ = (int)h2_svs.clients->playerclass;
    strlcpy(l->name, h2_sv.name, sizeof(l->name));
}

/* The level of a state, begun as it was: what changed since is to follow */
qboolean
H2_StateEnter(const h2_state_level_t *l)
{
    h2_state_level_t now;

    if (!h2_ready)
	return false;
    if (H2_Active()) {
	H2_StateLevel(&now);
	if (now.progs_crc == l->progs_crc && now.names == l->names
	    && now.seed == l->seed && now.skill == l->skill
	    && !strcmp(now.name, l->name))
	    return true;
    }
    H2_StopGame();
    h2_svs.serverflags = 0;
    h2_svs.changelevel_issued = false;
    memset(h2_svs.clients, 0, sizeof(*h2_svs.clients));
    Cvar_SetValue("skill", (float)l->skill);
    Cvar_SetValue("_cl_playerclass", (float)l->class_);
    Q_SetRandState((unsigned)l->seed);
    H2_SV_SpawnServer(l->name, NULL);
    if (!h2_sv.active)
	return false;
    H2_StateLevel(&now);
    if (now.progs_crc != l->progs_crc || now.entityfields != l->entityfields
	|| now.numglobals != l->numglobals || now.names != l->names) {
	Con_Printf("This state is from another version of the game\n");
	return false;
    }
    H2_Connect(false);
    return true;
}

void
H2_State(state_t *st)
{
    h2_client_t *client = h2_svs.clients;
    char line[128];
    int i, number;

    H2_LevelsState(st);
    State_Word(st, &h2_info_mask);
    State_Word(st, &h2_info_mask2);
    State_Double(st, &h2_old_time);
    State_Word(st, &h2_svs.serverflags);
    State_Word(st, &h2_svs.changelevel_issued);

    State_Word(st, &h2_sv.paused);
    State_Word(st, &h2_sv.loadgame);
    State_Double(st, &h2_sv.time);
    State_Range(st, &h2_sv.lastcheck, 0, 1);
    State_Double(st, &h2_sv.lastchecktime);
    State_String(st, h2_sv.midi_name, sizeof(h2_sv.midi_name));
    number = h2_sv.cd_track;
    State_Range(st, &number, 0, 255);
    h2_sv.cd_track = (byte)number;
    State_String(st, h2_sv.startspot, sizeof(h2_sv.startspot));
    for (i = 0; i < H2_MAX_LIGHTSTYLES; i++) {
	const char *style = h2_sv.lightstyles[i];
	memset(line, 0, sizeof(line));
	if (style)
	    strlcpy(line, style, sizeof(line));
	State_String(st, line, sizeof(line));
	if (st->loading && strncmp(style ? style : "", line, sizeof(line) - 1))
	    h2_sv.lightstyles[i] = H2_Strdup(line);
    }
    State_Block(st, h2_sv.Effects, sizeof(h2_sv.Effects) / 4);
    State_Sizebuf(st, &h2_sv.datagram);
    State_Sizebuf(st, &h2_sv.reliable_datagram);

    State_Word(st, &client->active);
    State_Word(st, &client->spawned);
    State_Words(st, client->cmd.viewangles, 3);
    State_Word(st, &client->cmd.forwardmove);
    State_Word(st, &client->cmd.sidemove);
    State_Word(st, &client->cmd.upmove);
    number = client->cmd.lightlevel;
    State_Word(st, &number);
    client->cmd.lightlevel = (byte)number;
    State_Words(st, client->wishdir, 3);
    State_Sizebuf(st, &client->message);
    State_Sizebuf(st, &client->datagram);
    State_String(st, client->name, sizeof(client->name));
    State_Word(st, &client->colors);
    State_Word(st, &client->playerclass);
    State_Words(st, client->spawn_parms, H2_NUM_SPAWN_PARMS);
    State_Word(st, &client->info_mask);
    State_Word(st, &client->info_mask2);

    H2_PF_State(st);
    H2_PR_State(st);
    H2_ED_State(st);
    H2_WorldState(st);
    H2_CL_State(st);
}

/* (forget.h) */
void H2_MainForget(void)
{
   FORGET(h2_sv_p);
   FORGET(h2_svs);
   FORGET(h2_host_client);
   FORGET(hexen2_game);
   FORGET(hexen2_portals);
   FORGET(h2_current_skill);
   FORGET(h2_info_mask);
   FORGET(h2_info_mask2);
   FORGET(h2_host_string_count);
   FORGET(h2_ready);
   FORGET(h2_old_time);
   FORGET(h2_scanned);
   FORGET(h2_strings);
   FORGET(h2_string_at);
}
