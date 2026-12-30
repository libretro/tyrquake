/*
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
/* hl_net.c -- Half-Life's game for more than one
 *
 * One console has the game: its library runs there, for all.  The others
 * have the same library and the same level, and fill the same table of
 * entities, but out of what they are sent; all that shows and sounds is
 * then the same as if the game were theirs (hl_client.c).  Each sends what
 * its player does, and moves him itself at once, with the library's own
 * rules, from where the game last had him.
 *
 * It goes over Quake's connections (net.h).  What may not be lost is sent
 * for sure and in order: the level, who is there, what the library has to say
 * to somebody.  The rest is sent once: a frame has every entity that can be
 * seen from where he stands, as what is different from how the level began,
 * so that one that is lost leaves nothing wrong behind it.
 */

#include <math.h>
#include <stdlib.h>
#include <string.h>

#include "forget.h"
#include "compat/strl.h"

#include "hl_local.h"
#include "bspfile.h"
#include "client.h"
#include "cmd.h"
#include "common.h"
#include "console.h"
#include "cvar.h"
#include "hl_hud.h"
#include "hl_net.h"
#include "hl_x86.h"
#include "keys.h"
#include "net.h"
#include "net_dgrm.h"
#include "savestate.h"
#include "screen.h"
#include "sound.h"
#include "standin.h"
#include "sys.h"
#include "zone.h"

/* (goes up with every change to what is sent) */
#define NET_PROTOCOL 2

/* From who has the game */
enum { HS_LEVEL = 1, HS_BYE, HS_BASES, HS_GO, HS_FRAME, HS_MESSAGE, HS_SOUND, HS_EVENT,
       HS_STYLE, HS_PARTICLES, HS_DECAL, HS_VIEW, HS_NAME, HS_STUFF, HS_INFO,
       HS_PHYSINFO, HS_ENDS, HS_WAIT, HS_OF };
/* To him.  (The second is Quake's clc_disconnect.) */
enum { HC_MOVE = 1, HC_BYE, HC_READY, HC_INFO, HC_COMMAND, HC_BASES };

#define NET_PAST     128	/* places of a player that are kept, and how much */
#define NET_APART    0.004	/* time is between two at the least */
#define NET_BACK     0.5	/* no shot is made further back than this */
#define NET_LAST     0xffff	/* after the last of a list */
#define NET_COMMANDS 64		/* of his own that may be on the way */
#define NET_AGAIN    4		/* a command is sent so many times */
#define NET_ROOM     1200	/* what a datagram may have in it */
#define NET_SILENCE  20		/* seconds without a word: he is gone */

hl_net_t hl_net = { 1, 1, false, false, { "" } };

static cvar_t net_model = { "model", "gordon", true };

/*
===============================================================================

WHAT AN ENTITY IS SENT AS

===============================================================================
*/
enum { F_INT, F_SHORT, F_BYTE, F_FLOAT, F_COORD, F_ANGLE, F_COLOUR, F_ENT, F_MODEL };

typedef struct { short run, ofs, kind; } net_field_t;

#define IN1(f, kind) { 1, (short)offsetof(hl_ent1_t, f), kind }
#define IN2(f, kind) { 2, (short)offsetof(hl_ent2_t, f), kind }
#define IN3(f, kind) { 3, (short)offsetof(hl_ent3_t, f), kind }
#define ALL3(in, f, kind) in(f[0], kind), in(f[1], kind), in(f[2], kind)
#define ALL4(in, f, kind) ALL3(in, f, kind), in(f[3], kind)

/* One that is seen.  (Three are looked for by their place.) */
#define NE_ORIGIN 0
#define NE_ANGLES 3
#define NE_EFFECTS 16
static const net_field_t net_fields[] = {
    ALL3(IN1, origin, F_COORD), ALL3(IN1, angles, F_ANGLE),
    IN2(modelindex, F_SHORT), IN2(sequence, F_SHORT), IN2(gaitsequence, F_SHORT),
    IN2(frame, F_FLOAT), IN2(animtime, F_FLOAT), IN2(framerate, F_FLOAT),
    IN2(controller[0], F_INT), IN2(blending[0], F_SHORT),
    IN2(skin, F_SHORT), IN2(body, F_INT), IN2(effects, F_SHORT), IN2(flags, F_INT),
    IN2(movetype, F_BYTE), IN2(solid, F_BYTE),
    ALL3(IN2, mins, F_COORD), ALL3(IN2, maxs, F_COORD), ALL3(IN2, size, F_COORD),
    ALL3(IN2, view_ofs, F_COORD),
    IN2(scale, F_FLOAT), IN2(rendermode, F_BYTE), IN2(renderamt, F_FLOAT),
    ALL3(IN2, rendercolor, F_COLOUR), IN2(renderfx, F_BYTE),
    IN2(aiment, F_ENT), IN2(owner, F_ENT), IN2(weaponmodel, F_MODEL),
    IN2(team, F_SHORT), IN2(health, F_FLOAT), IN3(playerclass, F_BYTE)
};
#define NE_FIELDS ((int)(sizeof(net_fields) / sizeof(net_fields[0])))
#define NE_SERIAL NE_FIELDS	/* one more: which one it is */
#define NE_COUNT  (NE_FIELDS + 1)

/* The one who is played there: what he moves by, and what he has */
static const net_field_t net_own[] = {
    ALL3(IN1, origin, F_FLOAT), ALL3(IN1, velocity, F_FLOAT),
    ALL3(IN1, movedir, F_FLOAT), ALL3(IN1, basevelocity, F_FLOAT),
    ALL3(IN1, punchangle, F_FLOAT), ALL3(IN1, angles, F_FLOAT),
    ALL3(IN2, view_ofs, F_FLOAT), ALL3(IN2, mins, F_COORD), ALL3(IN2, maxs, F_COORD),
    IN2(health, F_FLOAT), IN2(armorvalue, F_FLOAT), IN2(weapons, F_INT),
    IN2(effects, F_INT), IN2(flags, F_INT), IN2(gravity, F_FLOAT), IN2(friction, F_FLOAT),
    IN2(teleport_time, F_FLOAT), IN2(deadflag, F_BYTE), IN2(movetype, F_BYTE),
    IN2(solid, F_BYTE), IN2(waterlevel, F_BYTE), IN2(watertype, F_SHORT),
    IN2(viewmodel, F_MODEL), IN2(modelindex, F_SHORT), IN2(body, F_INT), IN2(team, F_SHORT),
    IN3(maxspeed, F_FLOAT), IN3(fov, F_FLOAT), IN3(in_duck, F_INT), IN3(step_time, F_INT),
    IN3(swim_time, F_INT), IN3(duck_time, F_INT), IN3(step_left, F_INT),
    IN3(fall_velocity, F_FLOAT), IN3(oldbuttons, F_INT),
    ALL4(IN3, iuser, F_INT), ALL4(IN3, fuser, F_FLOAT)
};
#define NO_COUNT ((int)(sizeof(net_own) / sizeof(net_own[0])))
#define NET_MOST 80		/* more than either has */

static hl_string_t net_strings[HL_MODELS];	/* their names in the library's memory */

static void *
Net_At(const hl_edict_t *e, const net_field_t *f)
{
    byte *run = f->run == 1 ? (byte *)EV1(e) : f->run == 2 ? (byte *)EV2(e) : (byte *)EV3(e);

    return run + f->ofs;
}

static int
Net_Round(float v)
{
    return (int)floorf(v + 0.5f);
}

/* As numbers of the size they are sent in */
static void
Net_Pack(const hl_edict_t *e, const net_field_t *f, int count, int *v)
{
    int i;

    for (i = 0; i < count; i++, f++) {
	const void *at = Net_At(e, f);
	float real;
	int whole;
	memcpy(&whole, at, 4);
	memcpy(&real, at, 4);
	if (IS_NAN(real) && f->kind != F_INT)
	    real = 0;
	switch (f->kind) {
	case F_SHORT: v[i] = (short)whole; break;
	case F_BYTE: v[i] = whole & 255; break;
	case F_COORD: v[i] = Net_Round(qclamp(real, -200000.0f, 200000.0f) * 32); break;
	case F_ANGLE: v[i] = Net_Round(anglemod(real) * (65536.0f / 360.0f)) & 65535; break;
	case F_COLOUR: v[i] = (int)qclamp(real, 0.0f, 255.0f); break;
	case F_ENT: v[i] = whole && HL_EdictAt((hl_ref_t)whole)
	    ? HL_NUM(HL_EdictAt((hl_ref_t)whole)) : 0; break;
	case F_MODEL: v[i] = whole ? HL_ModelIndex(HL_STRING(whole), false) : 0; break;
	default: v[i] = whole; break;
	}
    }
}

static void
Net_Unpack(hl_edict_t *e, const net_field_t *f, int count, const int *v)
{
    int i;

    for (i = 0; i < count; i++, f++) {
	void *at = Net_At(e, f);
	float real = 0;
	int whole = v[i];
	switch (f->kind) {
	case F_SHORT:
	    if (Net_At(e, f) == (void *)EV2(e)->blending) {	/* (two bytes, and no more) */
		memcpy(at, &whole, 2);
		continue;
	    }
	    break;
	case F_COORD: real = whole * (1 / 32.0f); break;
	case F_ANGLE: real = whole * (360.0f / 65536.0f); break;
	case F_COLOUR: real = (float)whole; break;
	case F_ENT:
	    whole = whole > 0 && whole < HL_EDICTS ? (int)HL_Ref(HL_Edict(whole)) : 0;
	    break;
	case F_MODEL:
	    whole = whole > 0 && whole < HL_MODELS ? net_strings[whole] : 0;
	    break;
	default: break;
	}
	if (f->kind == F_COORD || f->kind == F_ANGLE || f->kind == F_COLOUR)
	    memcpy(at, &real, 4);
	else
	    memcpy(at, &whole, 4);
    }
}

/* So many bytes at most: a mask of which bytes of the mask there are, those,
 * and what is not as it was */
static void
Net_Write(sizebuf_t *to, const net_field_t *f, int count, const int *v, const int *was)
{
    byte mask[NET_MOST / 8];
    unsigned have = 0;
    int i;

    memset(mask, 0, sizeof(mask));
    for (i = 0; i < count; i++)
	if (v[i] != (was ? was[i] : 0)) {
	    mask[i >> 3] |= 1 << (i & 7);
	    have |= 1u << (i >> 3);
	}
    MSG_WriteShort(to, (int)have);
    for (i = 0; i < NET_MOST / 8; i++)
	if (have & (1u << i))
	    MSG_WriteByte(to, mask[i]);
    for (i = 0; i < count; i++) {
	const int kind = i < NE_FIELDS || f != net_fields ? f[i].kind : F_BYTE;
	if (!(mask[i >> 3] & (1 << (i & 7))))
	    continue;
	switch (kind) {
	case F_BYTE:
	case F_COLOUR:
	    MSG_WriteByte(to, v[i]);
	    break;
	case F_SHORT:
	case F_ANGLE:
	case F_ENT:
	case F_MODEL:
	    MSG_WriteShort(to, v[i]);
	    break;
	case F_COORD:
	    MSG_WriteShort(to, v[i]);
	    MSG_WriteByte(to, v[i] >> 16);
	    break;
	default:
	    MSG_WriteLong(to, v[i]);
	    break;
	}
    }
}

/* No place, time or speed is as far off as this, nor is it no number */
static float
Net_ReadFloat(void)
{
    const float number = MSG_ReadFloat();

    return number > -1e8f && number < 1e8f ? number : 0;
}

static void
Net_Read(const net_field_t *f, int count, int *v, const int *was)
{
    byte mask[NET_MOST / 8];
    unsigned have = (unsigned)MSG_ReadShort();
    int i;

    for (i = 0; i < NET_MOST / 8; i++)
	mask[i] = (byte)(have & (1u << i) ? MSG_ReadByte() : 0);
    for (i = 0; i < count; i++) {
	const int kind = i < NE_FIELDS || f != net_fields ? f[i].kind : F_BYTE;
	v[i] = was ? was[i] : 0;
	if (!(mask[i >> 3] & (1 << (i & 7))))
	    continue;
	switch (kind) {
	case F_BYTE:
	case F_COLOUR:
	    v[i] = MSG_ReadByte();
	    break;
	case F_SHORT:
	    v[i] = MSG_ReadShort();
	    break;
	case F_ANGLE:
	case F_ENT:
	case F_MODEL:
	    v[i] = MSG_ReadShort() & 65535;
	    break;
	case F_COORD:
	    v[i] = MSG_ReadShort() & 65535;
	    v[i] |= MSG_ReadChar() * 65536;
	    break;
	case F_FLOAT: {
	    const float number = Net_ReadFloat();
	    memcpy(&v[i], &number, 4);
	    break;
	}
	default:
	    v[i] = MSG_ReadLong();
	    break;
	}
    }
}

static void
Net_PackEntity(const hl_edict_t *e, int *v)
{
    Net_Pack(e, net_fields, NE_FIELDS, v);
    v[NE_SERIAL] = e->serial & 255;
}

/* What each entity was as the level began, NE_COUNT numbers each */
static int *net_bases;

static void
Net_WriteCommand(sizebuf_t *to, const hl_usercmd_t *c)
{
    int i;

    MSG_WriteByte(to, c->msec);
    for (i = 0; i < 3; i++)
	MSG_WriteAngle16(to, c->viewangles[i]);
    MSG_WriteShort(to, (int)c->forwardmove);
    MSG_WriteShort(to, (int)c->sidemove);
    MSG_WriteShort(to, (int)c->upmove);
    MSG_WriteShort(to, c->buttons);
    MSG_WriteByte(to, c->lightlevel);
    MSG_WriteByte(to, c->impulse);
}

static void
Net_ReadCommand(hl_usercmd_t *c)
{
    int i;

    memset(c, 0, sizeof(*c));
    c->msec = (byte)MSG_ReadByte();
    for (i = 0; i < 3; i++) {
	c->viewangles[i] = MSG_ReadAngle16();
	if (c->viewangles[i] > 180)
	    c->viewangles[i] -= 360;
    }
    c->forwardmove = MSG_ReadShort();
    c->sidemove = MSG_ReadShort();
    c->upmove = MSG_ReadShort();
    c->buttons = (unsigned short)MSG_ReadShort();
    c->lightlevel = (byte)MSG_ReadByte();
    c->impulse = (byte)MSG_ReadByte();
}

/* The same files on both sides, or it is another level */
static unsigned
Net_LevelSum(void)
{
    unsigned sum = 2166136261u;
    byte *level;
    int size, i;

    level = HL_LoadFile(hls.mapfile, &size);
    for (i = 0; level && i < size; i++)
	sum = (sum ^ level[i]) * 16777619u;
    free(level);
    return sum;
}

/*
===============================================================================

WHO HAS THE GAME

===============================================================================
*/
enum { AT_FREE, AT_LEVEL, AT_BASES, AT_READY, AT_PLAY };

/* Where a player was */
typedef struct {
    double time;
    vec3_t origin;
    qboolean fresh;		/* he had been put there, or was not there before */
} net_past_t;

typedef struct {
    net_past_t past[NET_PAST];
    unsigned numpast;
    qsocket_t *sock;
    int stage;			/* what he has been sent */
    int base;			/* the next entity whose beginning he is sent */
    unsigned done;		/* the last of his commands that was made */
    double clock;		/* his own time */
    unsigned frame;
    float silent;		/* how long nothing has come from him */
    byte turned;		/* how often the game has turned him round, */
    vec3_t turn;		/* and to where the last time */
    char physinfo[HL_INFOSIZE];	/* as he was last told */
    sizebuf_t sure, once;
    byte surebuf[NET_MAXMESSAGE - 1024];
    byte oncebuf[NET_ROOM + 256];
} net_player_t;

static net_player_t *net_players;	/* by their numbers, from 0 */
static byte *net_infos;		/* in the library's memory: two of each */
static hl_ref_t net_infos_at;
static unsigned net_levelsum;
static byte net_level;		/* counted, so that what is late is known */

static qboolean
Net_Hosting(void)
{
    return hl_net.maxplayers > 1 && !hl_net.joined && net_players;
}

char *
HL_NetInfo(int num)
{
    if (num <= 1 || !HL_IsPlayer(num) || !net_infos)
	return num == 1 || !net_infos ? hl_userinfo : hl_userinfo + 256;
    return (char *)net_infos + (num - 1) * 2 * HL_INFOSIZE;
}

char *
HL_NetPhysInfo(int num)
{
    return num <= 1 || !HL_IsPlayer(num) || !net_infos ? hl_physinfo
	: (char *)net_infos + ((num - 1) * 2 + 1) * HL_INFOSIZE;
}

/* What is kept here for each player and entity, made once */
static qboolean
Net_Room(void)
{
    int i;

    if (!net_bases)
	net_bases = (int *)calloc(HL_EDICTS, NE_COUNT * sizeof(int));
    if (!net_players) {
	net_players = (net_player_t *)calloc(HL_MAXPLAYERS, sizeof(*net_players));
	for (i = 0; i < HL_MAXPLAYERS && net_players; i++) {
	    net_player_t *p = &net_players[i];
	    p->sure.data = p->surebuf;
	    p->sure.maxsize = sizeof(p->surebuf);
	    p->once.data = p->oncebuf;
	    p->once.maxsize = sizeof(p->oncebuf);
	}
    }
    return net_players && net_bases;
}

/* Before a level is started here: for how many.  False: no memory for them. */
qboolean
HL_NetOpen(void)
{
    const int count = qclamp(svs.maxclients, 1, HL_MAXPLAYERS);
    int i;

    if (count == hl_net.maxplayers && !hl_net.joined
	&& (count == 1 || (net_players && net_infos)))
	return true;
    (void)HL_NetStop();
    hl_net.maxplayers = 1;
    if (count == 1)
	return true;
    if (!net_infos_at)
	net_infos_at = HL_GuestAlloc(HL_MAXPLAYERS * 2 * HL_INFOSIZE);
    if (!Net_Room() || !net_infos_at)
	return false;
    net_infos = (byte *)HL_At(net_infos_at, HL_MAXPLAYERS * 2 * HL_INFOSIZE);
    memset(net_infos, 0, HL_MAXPLAYERS * 2 * HL_INFOSIZE);
    for (i = 0; i < HL_MAXPLAYERS; i++) {
	net_player_t *p = &net_players[i];
	memset(p, 0, offsetof(net_player_t, sure));
	SZ_Clear(&p->sure);
	SZ_Clear(&p->once);
    }
    hl_net.maxplayers = count;
    return true;
}

static void
Net_Drop(net_player_t *p, const char *why)
{
    const int num = (int)(p - net_players) + 1;
    hl_edict_t *e = HL_Edict(num);

    if (!p->sock)
	return;
    if (p->stage == AT_PLAY && hls.active && EV1(e)->data) {
	p->stage = AT_FREE;	/* (nothing more is said to him) */
	hl_game.client_disconnect(e);
	HL_FreeEdict(e);
    }
    if (why && !p->sock->disconnected) {
	SZ_Clear(&p->once);
	MSG_WriteByte(&p->once, HS_BYE);
	MSG_WriteString(&p->once, why);
	NET_SendUnreliableMessage(p->sock, &p->once);
    }
    NET_Close(p->sock);
    net_activeconnections--;
    p->sock = NULL;
    p->stage = AT_FREE;
    SZ_Clear(&p->sure);
    SZ_Clear(&p->once);
    hl_net.infos[num][0] = 0;
    HL_NetInfoChanged(num);
}

/* Room for so many more bytes that are sent for sure, or he is let go */
static qboolean
Net_Sure(net_player_t *p, int size)
{
    if (p->sure.cursize + size <= p->sure.maxsize)
	return true;
    Net_Drop(p, "The connection is too slow");
    return false;
}

/* What is sent once may come when the next level has begun */
static void
Net_Of(sizebuf_t *b)
{
    MSG_WriteByte(b, HS_OF);
    MSG_WriteByte(b, net_level);
}

/* And for those sent once: what there is goes out before */
static qboolean
Net_Once(net_player_t *p, int size)
{
    if (size > NET_ROOM)
	return false;
    if (p->once.cursize + size > NET_ROOM) {
	NET_SendUnreliableMessage(p->sock, &p->once);
	SZ_Clear(&p->once);
    }
    if (!p->once.cursize)
	Net_Of(&p->once);
    return true;
}

static sizebuf_t *
Net_For(net_player_t *p, qboolean sure, int size)
{
    if (!p->sock || p->stage != AT_PLAY)
	return NULL;
    if (sure)
	return Net_Sure(p, size) ? &p->sure : NULL;
    return Net_Once(p, size) ? &p->once : NULL;
}

/* What is true from then on, for all who know of the level */
static sizebuf_t *
Net_Tell(net_player_t *p, int size)
{
    return p->sock && p->stage >= AT_BASES && Net_Sure(p, size) ? &p->sure : NULL;
}

#define EACH_PLAYER(p) \
    for (p = net_players + 1; p && p < net_players + hl_net.maxplayers; p++)

void
HL_NetMessage(int dest, int type, const hl_edict_t *to, const byte *data, int size)
{
    /* 0 all, and one may be lost; 1 one; 2 all; 3 who comes later; 4 and 5
     * who can see and hear it; 6 and 7 the same for sure; 8 one, lost or not */
    const qboolean one = dest == 1 || dest == 8;
    const qboolean sure = dest == 1 || dest == 2 || dest == 3 || dest == 6 || dest == 7;
    net_player_t *p;

    if (!Net_Hosting() || dest == 9)
	return;
    EACH_PLAYER(p) {
	sizebuf_t *b;
	if (one && (!to || HL_NUM(to) != (int)(p - net_players) + 1))
	    continue;
	b = Net_For(p, sure || size + 4 > NET_ROOM, size + 4);
	if (!b)
	    continue;
	MSG_WriteByte(b, HS_MESSAGE);
	MSG_WriteByte(b, type);
	MSG_WriteShort(b, size);
	SZ_Write(b, data, size);
    }
}

void
HL_NetSound(int ent, int channel, const char *sample, const float *org,
	    float volume, float attenuation, int flags, int pitch)
{
    net_player_t *p;
    int i;

    if (!Net_Hosting() || !sample)
	return;
    EACH_PLAYER(p) {
	/* (one that is to end has to) */
	sizebuf_t *b = Net_For(p, (flags & 32) != 0, 20 + (int)strlen(sample));
	if (!b)
	    continue;
	MSG_WriteByte(b, HS_SOUND);
	MSG_WriteShort(b, ent);
	MSG_WriteByte(b, channel);
	MSG_WriteByte(b, (int)(qclamp(volume, 0.0f, 1.0f) * 255));
	MSG_WriteByte(b, (int)(qclamp(attenuation, 0.0f, 3.9f) * 64));
	MSG_WriteByte(b, flags);
	MSG_WriteByte(b, pitch);
	for (i = 0; i < 3; i++)
	    MSG_WriteShort(b, (int)(org[i] * 4));
	MSG_WriteString(b, sample);
    }
}

void
HL_NetEvent(int flags, int ent, int event, const float *org, const float *angles,
	    float f1, float f2, int i1, int i2, int b1, int b2)
{
    net_player_t *p;
    int i;

    if (!Net_Hosting())
	return;
    EACH_PLAYER(p) {
	sizebuf_t *b;
	if ((flags & 4) && ent != (int)(p - net_players) + 1)
	    continue;		/* (for who does it alone) */
	b = Net_For(p, (flags & 2) != 0, 48);
	if (!b)
	    continue;
	MSG_WriteByte(b, HS_EVENT);
	MSG_WriteShort(b, ent);
	MSG_WriteShort(b, event);
	MSG_WriteByte(b, flags);
	for (i = 0; i < 3; i++)
	    MSG_WriteFloat(b, org[i]);
	for (i = 0; i < 3; i++)
	    MSG_WriteAngle16(b, angles[i]);
	MSG_WriteFloat(b, f1);
	MSG_WriteFloat(b, f2);
	MSG_WriteShort(b, i1);
	MSG_WriteShort(b, i2);
	MSG_WriteByte(b, (b1 != 0) | (b2 != 0) << 1);
    }
}

void
HL_NetStyle(int style, const char *val)
{
    net_player_t *p;

    if (Net_Hosting())
	EACH_PLAYER(p) {
	    sizebuf_t *b = Net_Tell(p, 3 + (int)strlen(val));
	    if (!b)
		continue;
	    MSG_WriteByte(b, HS_STYLE);
	    MSG_WriteByte(b, style);
	    MSG_WriteString(b, val);
	}
}

void
HL_NetParticles(const float *org, const float *dir, int color, int count)
{
    net_player_t *p;
    int i;

    if (Net_Hosting())
	EACH_PLAYER(p) {
	    sizebuf_t *b = Net_For(p, false, 27);
	    if (!b)
		continue;
	    MSG_WriteByte(b, HS_PARTICLES);
	    for (i = 0; i < 3; i++)
		MSG_WriteFloat(b, org[i]);
	    for (i = 0; i < 3; i++)
		MSG_WriteFloat(b, dir[i]);
	    MSG_WriteByte(b, color);
	    MSG_WriteByte(b, qclamp(count, 0, 255));
	}
}

void
HL_NetDecal(const float *org, int decal, int ent)
{
    net_player_t *p;
    int i;

    if (Net_Hosting())
	EACH_PLAYER(p) {
	    sizebuf_t *b = Net_Tell(p, 17);
	    if (!b)
		continue;
	    MSG_WriteByte(b, HS_DECAL);
	    for (i = 0; i < 3; i++)
		MSG_WriteFloat(b, org[i]);
	    MSG_WriteShort(b, decal);
	    MSG_WriteShort(b, ent);
	}
}

static const char *
Net_Name(int kind, int index)
{
    return kind == 0 ? hls.models_name[index] : kind == 1 ? hls.sounds_name[index]
	: hls.events_name[index];
}

void
HL_NetName(int kind, int index)
{
    net_player_t *p;

    if (Net_Hosting())
	EACH_PLAYER(p) {
	    sizebuf_t *b = Net_Tell(p, 5 + MAX_QPATH);
	    if (!b)
		continue;
	    MSG_WriteByte(b, HS_NAME);
	    MSG_WriteByte(b, kind);
	    MSG_WriteShort(b, index);
	    MSG_WriteString(b, Net_Name(kind, index));
	}
}

void
HL_NetView(int num, int view)
{
    sizebuf_t *b;

    if (!Net_Hosting() || num < 2 || !HL_IsPlayer(num)
	|| !(b = Net_For(&net_players[num - 1], true, 3)))
	return;
    MSG_WriteByte(b, HS_VIEW);
    MSG_WriteShort(b, view == num ? 0 : view);
}

void
HL_NetStuff(int num, const char *text)
{
    sizebuf_t *b;

    if (!Net_Hosting() || num < 2 || !HL_IsPlayer(num)
	|| !(b = Net_For(&net_players[num - 1], true, 2 + (int)strlen(text))))
	return;
    MSG_WriteByte(b, HS_STUFF);
    MSG_WriteString(b, text);
}

static void
Net_WriteInfo(sizebuf_t *b, int num)
{
    MSG_WriteByte(b, HS_INFO);
    MSG_WriteByte(b, num);
    MSG_WriteString(b, hl_net.infos[num]);
}

void
HL_NetInfoChanged(int num)
{
    net_player_t *p;

    HL_ClientPlayerInfo(num);
    if (Net_Hosting())
	EACH_PLAYER(p) {
	    sizebuf_t *b = Net_Tell(p, 3 + HL_INFOSIZE);
	    if (b)
		Net_WriteInfo(b, num);
	}
}

void
HL_NetLevelEnds(void)
{
    net_player_t *p;

    if (Net_Hosting())
	EACH_PLAYER(p) {
	    if (!p->sock)
		continue;
	    /* (what was still to be said was of that level) */
	    SZ_Clear(&p->sure);
	    SZ_Clear(&p->once);
	    if (p->stage != AT_LEVEL)
		MSG_WriteByte(&p->sure, HS_ENDS);
	    p->stage = AT_LEVEL;
	}
}

void
HL_NetLevelBegins(void)
{
    int i;

    if (!Net_Hosting())
	return;
    net_level++;
    for (i = 0; i < hl_net.maxplayers; i++)
	net_players[i].numpast = 0;
    net_levelsum = Net_LevelSum();
    memset(net_bases, 0, HL_EDICTS * NE_COUNT * sizeof(int));
    for (i = hl_net.maxplayers + 1; i < hls.num_edicts; i++)
	if (!HL_Edict(i)->isfree)
	    Net_PackEntity(HL_Edict(i), net_bases + i * NE_COUNT);
}

static void
Net_SendLevel(net_player_t *p)
{
    sizebuf_t *b = &p->sure;
    int kind, i;
    int first = hls.worldmodel->numsubmodels + 1;

    MSG_WriteByte(b, HS_LEVEL);
    MSG_WriteLong(b, NET_PROTOCOL);
    MSG_WriteLong(b, HL_GuestSum());
    MSG_WriteString(b, hls.name);
    MSG_WriteLong(b, (int)net_levelsum);
    MSG_WriteByte(b, (int)(p - net_players) + 1);
    MSG_WriteByte(b, hl_net.maxplayers);
    MSG_WriteByte(b, net_level);
    MSG_WriteFloat(b, (float)hls.time);
    for (i = 0; i < (int)(sizeof(hl_movevars_t) / 4); i++) {
	int v;
	memcpy(&v, (const byte *)hl_movevars_at + i * 4, 4);
	MSG_WriteLong(b, v);
    }
    for (kind = 0; kind < 3; kind++) {
	const int count = kind == 0 ? HL_MODELS : kind == 1 ? HL_SOUNDS : HL_EVENTS;
	for (i = kind ? 1 : first; i < count && Net_Name(kind, i)[0]; i++) {
	    if (b->cursize + MAX_QPATH + 4 > b->maxsize) {
		Net_Drop(p, "The level has too many names");
		return;
	    }
	    MSG_WriteString(b, Net_Name(kind, i));
	}
	MSG_WriteByte(b, 0);
    }
    p->stage = AT_BASES;
    p->base = hl_net.maxplayers + 1;
    p->frame = 0;
    p->done = 0;
    p->physinfo[0] = 0;
    p->silent = 0;
    p->turned = 0;
}

/* Some more of how the entities were as the level began, and what else is
 * true of it by now */
static void
Net_SendBases(net_player_t *p)
{
    sizebuf_t *b = &p->sure;
    int i;

    MSG_WriteByte(b, HS_BASES);
    for (; p->base < HL_EDICTS && b->cursize < 8000; p->base++) {
	const int *v = net_bases + p->base * NE_COUNT;
	for (i = 0; i < NE_COUNT && !v[i]; i++);
	if (i == NE_COUNT)
	    continue;
	MSG_WriteShort(b, p->base);
	Net_Write(b, net_fields, NE_COUNT, v, NULL);
    }
    MSG_WriteShort(b, NET_LAST);
    if (p->base < HL_EDICTS)
	return;
    for (i = 0; i < HL_STYLES; i++)
	if (hls.styles[i][0]) {
	    MSG_WriteByte(b, HS_STYLE);
	    MSG_WriteByte(b, i);
	    MSG_WriteString(b, hls.styles[i]);
	}
    for (i = 1; i <= hl_net.maxplayers; i++)
	if (hl_net.infos[i][0])
	    Net_WriteInfo(b, i);
    for (i = 64; i < 256; i++) {
	const char *name = HL_UserMessageName(i);
	if (!name)
	    break;
	if (!Net_Sure(p, 40))
	    return;
	MSG_WriteByte(b, HS_NAME);
	MSG_WriteByte(b, 3);
	MSG_WriteShort(b, i);
	MSG_WriteString(b, name);
    }
    MSG_WriteByte(b, HS_GO);
    p->stage = AT_READY;
}

/* Somebody has come: he waits for the level like all */
static void
Net_Newcomers(void)
{
    qsocket_t *sock;

    while ((sock = NET_CheckNewConnections()) != NULL) {
	net_player_t *p, *room = NULL;
	EACH_PLAYER(p)
	    if (!p->sock && !room)
		room = p;
	if (!room) {
	    NET_Close(sock);
	    continue;
	}
	net_activeconnections++;
	SZ_Clear(&room->sure);
	SZ_Clear(&room->once);
	room->sock = sock;
	room->stage = AT_LEVEL;
    }
}

/*
 * Who has joined aims at where he sees the others, and that is where they
 * were some time ago.  For his shots they are put back there, as he had them
 * in his picture, and then where they were again.  (Not for his moves: he
 * might come to stand in somebody.)
 */
static void
Net_KeepPast(void)
{
    int i;

    for (i = 1; i <= hl_net.maxplayers; i++) {
	net_player_t *p = &net_players[i - 1];
	const net_past_t *last = &p->past[(p->numpast - 1) % NET_PAST];
	const hl_edict_t *e = HL_Edict(i);
	net_past_t *now;
	int k;

	if (e->isfree || EV2(e)->deadflag || EV2(e)->solid == SOLID_NOT) {
	    p->numpast = 0;
	    continue;
	}
	if (p->numpast && hls.time - last->time < NET_APART && hls.time >= last->time)
	    continue;
	now = &p->past[p->numpast % NET_PAST];
	now->time = hls.time;
	now->fresh = !p->numpast || hls.time < last->time;
	for (k = 0; k < 3; k++) {
	    now->origin[k] = EV1(e)->origin[k];
	    if (!now->fresh && fabsf(now->origin[k] - last->origin[k]) > 100)
		now->fresh = true;	/* (as Net_ReadFrame has it) */
	}
	p->numpast++;
    }
}

static qboolean
Net_WhereWas(const net_player_t *p, double time, vec3_t origin)
{
    const net_past_t *after = NULL, *at;
    unsigned i;
    int k;

    for (i = 1; i <= p->numpast && i <= NET_PAST; i++) {
	at = &p->past[(p->numpast - i) % NET_PAST];
	if (at->time <= time) {
	    const float part = after ? (float)((time - at->time) / (after->time - at->time)) : 0;
	    for (k = 0; k < 3; k++)
		origin[k] = at->origin[k]
		    + (after ? part * (after->origin[k] - at->origin[k]) : 0);
	    return true;
	}
	if (at->fresh)
	    return false;
	after = at;
    }
    return false;
}

static struct {
    int who;			/* whose shots, 0: nobody's from here */
    double time;		/* what he saw */
    byte moved[HL_MAXPLAYERS + 1];
    vec3_t from[HL_MAXPLAYERS + 1], to[HL_MAXPLAYERS + 1];
} net_back;

void
HL_NetPutBack(const hl_edict_t *shooter)
{
    int i;

    memset(net_back.moved, 0, sizeof(net_back.moved));
    if (!net_back.who || HL_NUM(shooter) != net_back.who || !HL_CvarValue("sv_unlag"))
	return;
    for (i = 1; i <= hl_net.maxplayers; i++) {
	hl_edict_t *e = HL_Edict(i);
	if (i == net_back.who || e->isfree || EV2(e)->deadflag
	    || !Net_WhereWas(&net_players[i - 1], net_back.time, net_back.to[i]))
	    continue;
	net_back.moved[i] = true;
	VectorCopy(EV1(e)->origin, net_back.from[i]);
	VectorCopy(net_back.to[i], EV1(e)->origin);
	HL_LinkEdict(e, false);
    }
}

void
HL_NetPutForth(void)
{
    int i;

    for (i = 1; i <= hl_net.maxplayers; i++) {
	hl_edict_t *e = HL_Edict(i);
	if (!net_back.moved[i])
	    continue;
	net_back.moved[i] = false;
	/* (unless the game has put him somewhere) */
	if (e->isfree || !VectorCompare(EV1(e)->origin, net_back.to[i]))
	    continue;
	VectorCopy(net_back.from[i], EV1(e)->origin);
	HL_LinkEdict(e, false);
    }
}

static void
Net_RunCommands(net_player_t *p)
{
    const unsigned last = (unsigned)MSG_ReadLong();
    const float seen = Net_ReadFloat();
    const int count = MSG_ReadByte();
    hl_edict_t *e = HL_Edict((int)(p - net_players) + 1);
    const double now = hls.player_time;
    int i;

    for (i = 0; i < count && !msg_badread; i++) {
	const unsigned which = last - (unsigned)(count - 1 - i);
	hl_usercmd_t cmd;
	Net_ReadCommand(&cmd);
	if (msg_badread || (int)(which - p->done) <= 0)
	    continue;
	p->done = which;
	/* (no more time than there is, whatever he says) */
	p->clock = qmax(p->clock, hls.time - 0.25);
	if (p->stage != AT_PLAY || p->clock + cmd.msec * 0.001 > hls.time + 0.1)
	    continue;
	hls.player_time = p->clock;
	net_back.who = (int)(p - net_players) + 1;
	/* (that is of the last, and the ones before were made earlier) */
	net_back.time = seen - (count - 1 - i) * cmd.msec * 0.001;
	net_back.time = qclamp(net_back.time, hls.time - NET_BACK, hls.time);
	HL_RunPlayer(e, &cmd);
	net_back.who = 0;
	p->clock = hls.player_time;
	if (HL_GuestParked())
	    break;
    }
    hls.player_time = now;
}

/* What has come from him, or that nothing has */
static void
Net_ReadPlayer(net_player_t *p)
{
    const int num = (int)(p - net_players) + 1;
    int got;

    p->silent += (float)host_frametime;
    while (p->sock && (got = NET_GetMessage(p->sock)) != 0) {
	if (got < 0) {
	    Net_Drop(p, NULL);
	    return;
	}
	p->silent = 0;
	MSG_BeginReading();
	while (p->sock && !msg_badread && msg_readcount < net_message.cursize) {
	    switch (MSG_ReadByte()) {
	    case HC_MOVE:
		if (MSG_ReadByte() != net_level)
		    msg_readcount = net_message.cursize;
		else
		    Net_RunCommands(p);
		break;
	    case HC_READY:
		if (MSG_ReadByte() == net_level && p->stage == AT_READY) {
		    p->stage = AT_PLAY;
		    p->clock = hls.time;
		    if (!HL_PutPlayer(num, p->sock->address))
			Net_Drop(p, "The game does not let you in");
		}
		break;
	    case HC_INFO:
		strlcpy(hl_net.infos[num], MSG_ReadString(), HL_INFOSIZE);
		HL_NetInfoChanged(num);
		if (p->stage == AT_PLAY)
		    HL_PlayerInfo(num);
		break;
	    case HC_COMMAND: {
		char line[256];
		strlcpy(line, MSG_ReadString(), sizeof(line));
		if (p->stage == AT_PLAY)
		    HL_PlayerCommand(num, line);
		break;
	    }
	    case HC_BYE:
	    default:
		Net_Drop(p, NULL);
		return;
	    }
	}
	if (msg_badread) {
	    Net_Drop(p, "That is no message of the game's");
	    return;
	}
    }
    if (p->sock && p->silent > NET_SILENCE * (p->stage == AT_PLAY ? 1 : 4))
	Net_Drop(p, "Nothing comes from you any more");
}

/* What he sees, from where he stands */
static void
Net_SendFrame(net_player_t *p)
{
    static sizebuf_t b;
    static byte room[NET_ROOM + 512];
    const int num = (int)(p - net_players) + 1;
    hl_edict_t *me = HL_Edict(num);
    const char *phys = HL_NetPhysInfo(num);
    const leafbits_t *pvs;
    int own[NO_COUNT], v[NE_COUNT];
    vec3_t eye;
    int i, j;

    if (strncmp(phys, p->physinfo, HL_INFOSIZE - 1) && Net_Sure(p, 1 + HL_INFOSIZE)) {
	strlcpy(p->physinfo, phys, sizeof(p->physinfo));
	MSG_WriteByte(&p->sure, HS_PHYSINFO);
	MSG_WriteString(&p->sure, p->physinfo);
    }
    if (!p->sock)
	return;
    if (EV2(me)->fixangle) {
	p->turned++;
	VectorCopy(EV1(me)->angles, p->turn);
	EV2(me)->fixangle = 0;
    }

    VectorAdd(EV1(me)->origin, EV2(me)->view_ofs, eye);
    pvs = Mod_LeafPVS(hls.worldmodel, Mod_PointInLeaf(hls.worldmodel, eye));
    b.data = room;
    b.maxsize = sizeof(room);
    p->frame++;
    Net_Pack(me, net_own, NO_COUNT, own);
    i = 1;
    do {
	/* (each is good by itself, for the entities it is about) */
	SZ_Clear(&b);
	Net_Of(&b);
	MSG_WriteByte(&b, HS_FRAME);
	MSG_WriteLong(&b, (int)p->frame);
	MSG_WriteFloat(&b, (float)hls.time);
	MSG_WriteLong(&b, (int)p->done);
	MSG_WriteByte(&b, i == 1);
	if (i == 1) {
	    MSG_WriteByte(&b, p->turned);
	    for (j = 0; j < 3; j++)
		MSG_WriteAngle16(&b, p->turn[j]);
	    Net_Write(&b, net_own, NO_COUNT, own, NULL);
	}
	MSG_WriteShort(&b, i);
	for (; i < hls.num_edicts && b.cursize < NET_ROOM - 200; i++) {
	    const hl_edict_t *e = HL_Edict(i);
	    if (e->isfree || i == num)
		continue;
	    if (!(EV2(e)->flags & HL_FL_CUSTOMENTITY)) {
		if (EV2(e)->modelindex <= 0 || (EV2(e)->effects & HL_EF_NODRAW))
		    continue;
		if (e->num_leafs <= hl_layout.leafs && EV2(e)->movetype != HL_MOVE_FOLLOW) {
		    for (j = 0; j < e->num_leafs; j++)
			if (HL_Leafs(e)[j] >= 0 && Mod_TestLeafBit(pvs, HL_Leafs(e)[j]))
			    break;
		    if (j == e->num_leafs)
			continue;
		}
	    } else if (EV2(e)->effects & HL_EF_NODRAW)
		continue;
	    Net_PackEntity(e, v);
	    MSG_WriteShort(&b, i);
	    Net_Write(&b, net_fields, NE_COUNT, v, net_bases + i * NE_COUNT);
	}
	MSG_WriteShort(&b, NET_LAST);
	MSG_WriteShort(&b, i < hls.num_edicts ? i : HL_EDICTS);
	if (NET_SendUnreliableMessage(p->sock, &b) < 0) {
	    Net_Drop(p, NULL);
	    return;
	}
    } while (i < hls.num_edicts);
}

/* The library is in the middle of a long think: nobody is let in or moved
 * until it is through, and they know that somebody is there */
void
HL_NetWaits(void)
{
    net_player_t *p;

    if (!Net_Hosting())
	return;
    Net_Newcomers();
    EACH_PLAYER(p) {
	if (!p->sock)
	    continue;
	p->silent = 0;
	SZ_Clear(&p->once);
	MSG_WriteByte(&p->once, HS_WAIT);
	NET_SendUnreliableMessage(p->sock, &p->once);
	SZ_Clear(&p->once);
    }
}

void
HL_NetFrameBegins(void)
{
    net_player_t *p;

    if (!Net_Hosting())
	return;
    Net_Newcomers();
    EACH_PLAYER(p)
	Net_ReadPlayer(p);
}

void
HL_NetFrameEnds(void)
{
    net_player_t *p;

    if (!Net_Hosting())
	return;
    Net_KeepPast();
    EACH_PLAYER(p) {
	if (!p->sock)
	    continue;
	if (p->stage == AT_PLAY)
	    Net_SendFrame(p);
	if (p->sock && p->once.cursize) {
	    NET_SendUnreliableMessage(p->sock, &p->once);
	    SZ_Clear(&p->once);
	}
	if (!p->sock || !NET_CanSendMessage(p->sock))
	    continue;
	if (p->stage == AT_LEVEL)
	    Net_SendLevel(p);
	else if (p->stage == AT_BASES)
	    Net_SendBases(p);
	if (!p->sock || !p->sure.cursize)
	    continue;
	if (NET_SendMessage(p->sock, &p->sure) < 0)
	    Net_Drop(p, NULL);
	SZ_Clear(&p->sure);
    }
}

/*
===============================================================================

WHO HAS JOINED

===============================================================================
*/
typedef struct {
    int v[NE_COUNT];
    float org[2][3], ang[2][3];	/* in the last frame, and the one before */
    unsigned frame;		/* that it was last in, 0: it is not there */
} net_seen_t;

static net_seen_t *net_seen;
typedef struct {
    qboolean ready;		/* he is in the game */
    unsigned frame;		/* the last that has come */
    double times[2];		/* its time, and that of the one before */
    double shown;		/* when the others were where they are seen */
    int own[NO_COUNT];		/* him, as the game had him in it */
    unsigned done;		/* and which of his commands it knew of */
    unsigned count;		/* those he has made */
    hl_usercmd_t cmds[NET_COMMANDS];
    vec3_t went[NET_COMMANDS];	/* where each brought him, by what was known here */
    int asked, missed;		/* how often the game agreed, and how often not */
    int turned;			/* how often he has been turned round */
    float carry;
    char told[HL_INFOSIZE];
    sizebuf_t sure;
    byte surebuf[4096];
} net_mine_t;
static net_mine_t net_mine;
static float net_silent;	/* how long nothing has come */

void
HL_NetCommand(void)
{
    if (!net_mine.ready || net_mine.sure.cursize > (int)sizeof(net_mine.surebuf) - 300)
	return;
    MSG_WriteByte(&net_mine.sure, HC_COMMAND);
    MSG_WriteStringf(&net_mine.sure, "%.60s %.180s", Cmd_Argv(0),
		     Cmd_Argc() > 1 ? Cmd_Args() : "");
}

static void
Net_ReadLevel(void)
{
    static byte copy[NET_MAXMESSAGE];
    char name[64];
    unsigned sum;
    int i, kind, me, count, movevars[sizeof(hl_movevars_t) / 4];
    float time;

    if (MSG_ReadLong() != NET_PROTOCOL)
	Host_Error("That game is of another version of the core");
    if (!HL_OpenLibrary())
	Host_Error("There is no game library to join with");
    if (MSG_ReadLong() != HL_GuestSum())
	Host_Error("That game has another library than this one");
    strlcpy(name, MSG_ReadString(), sizeof(name));
    sum = (unsigned)MSG_ReadLong();
    me = MSG_ReadByte();
    count = MSG_ReadByte();
    net_level = (byte)MSG_ReadByte();
    time = fabsf(Net_ReadFloat());
    if (msg_badread || me < 2 || count > HL_MAXPLAYERS || me > count)
	Host_Error("That is no message of the game's");
    for (i = 0; i < (int)(sizeof(hl_movevars_t) / 4); i++)
	movevars[i] = MSG_ReadLong();

    /* (the level is loaded over the message's memory) */
    memcpy(copy, net_message.data, (size_t)net_message.cursize);
    if (!net_seen)
	net_seen = (net_seen_t *)calloc(HL_EDICTS, sizeof(*net_seen));
    if (!net_bases)
	net_bases = (int *)calloc(HL_EDICTS, NE_COUNT * sizeof(int));
    if (!net_seen || !net_bases)
	Host_Error("No memory for a game with others");
    memset(net_seen, 0, HL_EDICTS * sizeof(*net_seen));
    memset(net_bases, 0, HL_EDICTS * NE_COUNT * sizeof(int));
    memset(net_strings, 0, sizeof(net_strings));
    memset(&net_mine, 0, offsetof(net_mine_t, sure));
    memset(hl_net.infos, 0, sizeof(hl_net.infos));
    hl_net.joined = true;
    HL_ClientAnew();
    hl_net.maxplayers = count;
    hl_net.me = me;

    SCR_BeginLoadingPlaque();
    if (!HL_LoadWorld(name, NULL))
	Host_Error("There is no level %s here", name);
    if (Net_LevelSum() != sum)
	Host_Error("The level %s is another one there", name);
    hls.time = net_mine.times[0] = net_mine.times[1] = time;
    memcpy(net_message.data, copy, sizeof(copy));
    for (kind = 0; kind < 3; kind++) {
	const int most = kind == 0 ? HL_MODELS : kind == 1 ? HL_SOUNDS : HL_EVENTS;
	for (i = kind ? 1 : hls.worldmodel->numsubmodels + 1; ; i++) {
	    const char *s = MSG_ReadString();
	    if (!*s || msg_badread)
		break;
	    if (i < most)
		HL_SetName(kind, i, s);
	}
    }
    memcpy(hl_movevars_at, movevars, sizeof(hl_movevars_t));
    for (i = 1; i < HL_MODELS; i++)
	if (hls.models_name[i][0] && hls.models_name[i][0] != '*')
	    net_strings[i] = HL_AllocString(hls.models_name[i]);
    HL_Edict(me)->isfree = false;
    EV2(HL_Edict(me))->view_ofs[2] = 28;
    EV2(HL_Edict(me))->health = 100;
    hls.active = true;
    hls.loading = false;
    HL_ClientBegin();
}

/* It is not to be seen any more */
static void
Net_Gone(int num)
{
    hl_edict_t *e = HL_Edict(num);

    net_seen[num].frame = 0;
    if (e->isfree)
	return;
    HL_UnlinkEdict(e);
    e->isfree = true;
    EV2(e)->modelindex = 0;
    EV2(e)->solid = SOLID_NOT;
}

static void
Net_ReadFrame(void)
{
    const unsigned frame = (unsigned)MSG_ReadLong();
    const float time = fabsf(Net_ReadFloat());
    const unsigned done = (unsigned)MSG_ReadLong();
    const qboolean first = MSG_ReadByte() != 0;
    const qboolean old = (int)(frame - net_mine.frame) < 0;
    int own[NO_COUNT], v[NE_COUNT];
    int turned = 0, at, i, num;
    vec3_t turn = { 0, 0, 0 };

    if (first) {
	turned = MSG_ReadByte();
	for (i = 0; i < 3; i++)
	    turn[i] = MSG_ReadAngle16();
	Net_Read(net_own, NO_COUNT, own, NULL);
    }
    if (!old && frame != net_mine.frame) {
	net_mine.frame = frame;
	net_mine.times[1] = net_mine.times[0];
	net_mine.times[0] = time;
	if (net_mine.times[0] - net_mine.times[1] > 0.1)
	    net_mine.times[1] = net_mine.times[0] - 0.1;
    }
    if (first && !old && !msg_badread) {
	if (done != net_mine.done && net_mine.count - done < NET_COMMANDS && done) {
	    const float *here = net_mine.went[done % NET_COMMANDS];
	    float far_ = 0;
	    for (i = 0; i < 3; i++) {
		float at_;
		memcpy(&at_, &own[i], 4);
		far_ = qmax(far_, fabsf(at_ - here[i]));
	    }
	    net_mine.asked++;
	    net_mine.missed += far_ > 0.1f;
	}
	net_mine.done = done;
	memcpy(net_mine.own, own, sizeof(own));
	if (turned != net_mine.turned) {
	    net_mine.turned = turned;
	    VectorCopy(turn, cl.viewangles);
	    if (cl.viewangles[PITCH] > 180)
		cl.viewangles[PITCH] -= 360;
	    cl.viewangles[ROLL] = 0;
	}
    }
    at = MSG_ReadShort();
    for (;;) {
	net_seen_t *s;
	int k;
	num = MSG_ReadShort() & 65535;
	if (msg_badread || num == NET_LAST || num >= HL_EDICTS || num < at)
	    break;
	Net_Read(net_fields, NE_COUNT, v, net_bases + num * NE_COUNT);
	if (old || msg_badread)
	    continue;
	for (; at < num; at++)
	    if (at != hl_net.me && at > 0)
		Net_Gone(at);
	at = num + 1;
	s = &net_seen[num];
	k = !s->frame || s->v[NE_SERIAL] != v[NE_SERIAL] || frame - s->frame > 1
	    || (v[NE_EFFECTS] & HL_EF_NOINTERP);
	memcpy(s->v, v, sizeof(v));
	for (i = 0; i < 3; i++) {
	    s->org[1][i] = s->org[0][i];
	    s->ang[1][i] = s->ang[0][i];
	    s->org[0][i] = v[NE_ORIGIN + i] * (1 / 32.0f);
	    s->ang[0][i] = v[NE_ANGLES + i] * (360.0f / 65536.0f);
	    if (fabsf(s->org[0][i] - s->org[1][i]) > 100)
		k = true;	/* (it has been put there) */
	}
	if (k) {
	    memcpy(s->org[1], s->org[0], sizeof(s->org[0]));
	    memcpy(s->ang[1], s->ang[0], sizeof(s->ang[0]));
	}
	s->frame = frame;
	hls.num_edicts = qmax(hls.num_edicts, num + 1);
    }
    num = MSG_ReadShort();
    if (old || msg_badread)
	return;
    for (; at < num && at < hls.num_edicts; at++)
	if (at != hl_net.me && at > 0)
	    Net_Gone(at);
}

static void
Net_ReadServer(void)
{
    static byte data[2048];
    int op, i, n;

    MSG_BeginReading();
    while (msg_readcount < net_message.cursize) {
	op = MSG_ReadByte();
	/* (before the level there is nothing it could be about) */
	if (msg_badread || (!hl_net.joined && op != HS_LEVEL && op != HS_BYE && op != HS_ENDS
		    && op != HS_WAIT))
	    return;
	switch (op) {
	case HS_LEVEL:
	    Net_ReadLevel();
	    break;
	case HS_OF:
	    if (MSG_ReadByte() != net_level)
		return;
	    break;
	case HS_BYE: {
	    static char why[80];
	    strlcpy(why, MSG_ReadString(), sizeof(why));
	    Con_Printf("%s\n", why);
	    Cbuf_InsertText("disconnect\nmenu_main\n");
	    net_mine.ready = false;
	    return;
	}
	case HS_ENDS:
	    net_mine.ready = false;
	    SCR_BeginLoadingPlaque();
	    S_StopAllSounds(true);
	    break;
	case HS_WAIT:
	    SCR_CenterPrint("The game's console makes the paths\nfor its monsters, this once.");
	    break;
	case HS_BASES:
	    while ((n = MSG_ReadShort() & 65535) < HL_EDICTS && !msg_badread)
		Net_Read(net_fields, NE_COUNT, net_bases + n * NE_COUNT, NULL);
	    break;
	case HS_GO:
	    net_mine.told[0] = 0;	/* (who he is goes before) */
	    net_mine.ready = true;
	    break;
	case HS_FRAME:
	    Net_ReadFrame();
	    break;
	case HS_MESSAGE:
	    i = MSG_ReadByte();
	    n = MSG_ReadShort();
	    if (n < 0 || n > (int)sizeof(data) || msg_readcount + n > net_message.cursize)
		Host_Error("That is no message of the game's");
	    memcpy(data, net_message.data + msg_readcount, (size_t)n);
	    msg_readcount += n;
	    HL_ClientMessage(i, data, n);
	    break;
	case HS_SOUND: {
	    const int ent = MSG_ReadShort(), channel = MSG_ReadByte();
	    const float volume = MSG_ReadByte() / 255.0f, fade = MSG_ReadByte() / 64.0f;
	    const int flags = MSG_ReadByte(), pitch = MSG_ReadByte();
	    vec3_t org;
	    for (i = 0; i < 3; i++)
		org[i] = MSG_ReadShort() * 0.25f;
	    HL_ClientSound(ent, channel, MSG_ReadString(), org, volume, fade, flags, pitch);
	    break;
	}
	case HS_EVENT: {
	    const int ent = MSG_ReadShort(), event = MSG_ReadShort(), flags = MSG_ReadByte();
	    vec3_t org, angles;
	    float f1, f2;
	    int i1, i2, b;
	    for (i = 0; i < 3; i++)
		org[i] = Net_ReadFloat();
	    for (i = 0; i < 3; i++)
		angles[i] = MSG_ReadAngle16();
	    f1 = Net_ReadFloat();
	    f2 = Net_ReadFloat();
	    i1 = MSG_ReadShort();
	    i2 = MSG_ReadShort();
	    b = MSG_ReadByte();
	    if (event > 0 && event < HL_EVENTS && !msg_badread)
		HL_ClientEvent(flags, ent, hls.events_name[event], org, angles, f1, f2, i1, i2,
			       b & 1, b >> 1);
	    break;
	}
	case HS_STYLE:
	    i = MSG_ReadByte();
	    HL_ClientLightStyle(i, MSG_ReadString());
	    break;
	case HS_PARTICLES: {
	    vec3_t org, dir;
	    for (i = 0; i < 3; i++)
		org[i] = Net_ReadFloat();
	    for (i = 0; i < 3; i++)
		dir[i] = Net_ReadFloat();
	    i = MSG_ReadByte();
	    R_RunParticleEffect(org, dir, i, MSG_ReadByte());
	    break;
	}
	case HS_DECAL: {
	    vec3_t org;
	    for (i = 0; i < 3; i++)
		org[i] = Net_ReadFloat();
	    i = MSG_ReadShort();
	    n = MSG_ReadShort();
	    if (n >= 0 && n < HL_EDICTS)
		HL_ClientDecal(org, i, n, true);
	    break;
	}
	case HS_VIEW:
	    n = MSG_ReadShort();
	    hls.view = n > 0 && n < HL_EDICTS ? HL_Edict(n) : NULL;
	    break;
	case HS_NAME: {
	    const int kind = MSG_ReadByte();
	    const char *s;
	    i = MSG_ReadShort();
	    s = MSG_ReadString();
	    if (kind == 3)
		HL_ClientUserMessage(i, s, 0);
	    else if (i > 0 && i < (kind == 0 ? HL_MODELS : kind == 1 ? HL_SOUNDS : HL_EVENTS)) {
		HL_SetName(kind, i, s);
		if (kind == 0) {
		    net_strings[i] = HL_AllocString(hls.models_name[i]);
		    cl.model_precache[i] = hls.models[i];
		}
	    }
	    break;
	}
	case HS_STUFF:
	    Cbuf_AddText("%s", MSG_ReadString());
	    break;
	case HS_INFO:
	    n = MSG_ReadByte();
	    if (HL_IsPlayer(n)) {
		strlcpy(hl_net.infos[n], MSG_ReadString(), HL_INFOSIZE);
		HL_ClientPlayerInfo(n);
	    } else
		MSG_ReadString();
	    break;
	case HS_PHYSINFO:
	    strlcpy(hl_physinfo, MSG_ReadString(), HL_INFOSIZE);
	    break;
	default:
	    Host_Error("That is no message of the game's");
	    return;
	}
    }
}

static float
Net_Turn(float from, float to, float part)
{
    float way = to - from;

    if (way > 180)
	way -= 360;
    else if (way < -180)
	way += 360;
    return anglemod(from + part * way);
}

/* Between the last two frames there have been, as Quake has it */
static void
Net_ShowFrame(void)
{
    const double way = net_mine.times[0] - net_mine.times[1];
    float part = 1;
    int i, k;

    if (way > 0) {
	part = (float)((hls.time - net_mine.times[1]) / way);
	if (part < 0) {
	    if (part < -0.01f)
		hls.time = net_mine.times[1];
	    part = 0;
	} else if (part > 1) {
	    if (part > 1.01f)
		hls.time = net_mine.times[0];
	    part = 1;
	}
    } else
	hls.time = net_mine.times[0];

    net_mine.shown = hls.time;
    for (i = 1; i < hls.num_edicts; i++) {
	net_seen_t *s = &net_seen[i];
	hl_edict_t *e = HL_Edict(i);
	if (!s->frame || i == hl_net.me)
	    continue;
	e->isfree = false;
	Net_Unpack(e, net_fields, NE_FIELDS, s->v);
	e->serial = s->v[NE_SERIAL];
	for (k = 0; k < 3; k++) {
	    EV1(e)->origin[k] = s->org[1][k] + part * (s->org[0][k] - s->org[1][k]);
	    EV1(e)->angles[k] = Net_Turn(s->ang[1][k], s->ang[0][k], part);
	}
	HL_LinkEdict(e, false);
    }
}

/* Him where the game last had him, and what he has done since */
static void
Net_Predict(void)
{
    hl_edict_t *e = HL_ME;
    unsigned i = net_mine.done + 1;

    Net_Unpack(e, net_own, NO_COUNT, net_mine.own);
    if (net_mine.count - net_mine.done > NET_COMMANDS)
	i = net_mine.count - NET_COMMANDS + 1;
    hl_net.predicting = true;
    for (; (int)(net_mine.count - i) >= 0; i++) {
	const hl_usercmd_t *c = &net_mine.cmds[i % NET_COMMANDS];
	VectorCopy(c->viewangles, EV1(e)->v_angle);
	HL_MovePlayer(e, c);
	VectorCopy(EV1(e)->origin, net_mine.went[i % NET_COMMANDS]);
    }
    hl_net.predicting = false;
    HL_LinkEdict(e, false);
}

static void
Net_SendMove(void)
{
    static byte room[256];
    char info[HL_INFOSIZE];
    sizebuf_t b;
    hl_usercmd_t cmd;
    const float ms = (float)(host_frametime * 1000.0) + net_mine.carry;
    int i, n;

    HL_LocalInfo(info);
    if (strcmp(info, net_mine.told)) {
	const qboolean first = !net_mine.told[0];
	strlcpy(net_mine.told, info, sizeof(net_mine.told));
	MSG_WriteByte(&net_mine.sure, HC_INFO);
	MSG_WriteString(&net_mine.sure, info);
	if (first) {
	    MSG_WriteByte(&net_mine.sure, HC_READY);
	    MSG_WriteByte(&net_mine.sure, net_level);
	}
    }

    HL_ClientMove(&cmd, (int)ms);
    net_mine.carry = ms - (int)ms;
    if (!net_mine.frame)
	return;			/* (he is not there yet) */
    net_mine.cmds[++net_mine.count % NET_COMMANDS] = cmd;
    n = (int)qmin(net_mine.count, (unsigned)NET_AGAIN);
    memset(&b, 0, sizeof(b));
    b.data = room;
    b.maxsize = sizeof(room);
    MSG_WriteByte(&b, HC_MOVE);
    MSG_WriteByte(&b, net_level);
    MSG_WriteLong(&b, (int)net_mine.count);
    MSG_WriteFloat(&b, (float)net_mine.shown);
    MSG_WriteByte(&b, n);
    for (i = n - 1; i >= 0; i--)
	Net_WriteCommand(&b, &net_mine.cmds[(net_mine.count - (unsigned)i) % NET_COMMANDS]);
    if (NET_SendUnreliableMessage(cls.netcon, &b) < 0)
	Host_Error("The connection to the game is lost");
}

/* How well his moves were foreseen, for reports and for tests */
void
HL_NetReport(void)
{
    if (hl_net.joined)
	Con_Printf("FORESEEN %d moves, %d of them not so\n", net_mine.asked, net_mine.missed);
}

static void
Net_MineRoom(void)
{
    net_mine.sure.data = net_mine.surebuf;
    net_mine.sure.maxsize = sizeof(net_mine.surebuf);
}

/* In the place of a frame of the game */
void
HL_NetClientFrame(void)
{
    int got;

    Net_MineRoom();
    hls.frametime = (float)host_frametime;
    if (hls.active)
	hls.time += host_frametime;
    while ((got = NET_GetMessage(cls.netcon)) != 0) {
	if (got < 0)
	    Host_Error("The connection to the game is lost");
	net_silent = 0;
	Net_ReadServer();
    }
    net_silent += (float)host_frametime;
    if (net_silent > NET_SILENCE)
	Host_Error("Nothing comes from the game any more");
    if (net_mine.ready)
	Net_SendMove();
    if (net_mine.sure.cursize && NET_CanSendMessage(cls.netcon)) {
	if (NET_SendMessage(cls.netcon, &net_mine.sure) < 0)
	    Host_Error("The connection to the game is lost");
	SZ_Clear(&net_mine.sure);
    }
    if (hls.active && net_mine.frame) {
	Net_ShowFrame();
	Net_Predict();
    }
}

/*
===============================================================================

BOTH

===============================================================================
*/
/*
 * Save states.  Over the link cable the frontend saves and loads all who
 * play together (savestate.c); each has here what he knows of the others.
 */
qboolean
HL_NetCanSave(void)
{
    net_player_t *p;

    if (HL_Alone())
	return true;
    if (hl_net.joined)
	return Datagram_IsLink(cls.netcon);
    if (!Net_Hosting())
	return false;
    EACH_PLAYER(p)
	if (p->sock && !Datagram_IsLink(p->sock))
	    return false;
    return true;
}

qboolean
HL_NetJoined(void)
{
    return hl_net.joined;
}

/* Who plays, and where: it is asked for before the level is */
void
HL_NetWhoState(state_t *st, hl_net_t *who)
{
    State_Range(st, &who->maxplayers, 1, HL_MAXPLAYERS);
    State_Range(st, &who->me, 1, who->maxplayers);
    State_Range(st, &who->joined, 0, 1);
}

/* A game that is joined; the level may still be to come */
void
HL_NetMineState(state_t *st)
{
    Net_MineRoom();
    State_Block(st, &net_mine, (int)(offsetof(net_mine_t, sure) / 4));
    State_Sizebuf(st, &net_mine.sure);
    State_Word(st, &net_silent);
    if (!st->loading)
	return;
    net_mine.told[HL_INFOSIZE - 1] = 0;
    if (!(fabs(net_mine.times[0]) < 1e9 && fabs(net_mine.times[1]) < 1e9
	  && fabs(net_mine.shown) < 1e9 && fabsf(net_mine.carry) < 1000
	  && fabsf(net_silent) < 1e9f))
	st->failed = true;
}

static void
Net_PlayerState(state_t *st, net_player_t *p)
{
    int turned = p->turned, count, i;

    State_Range(st, &p->stage, AT_FREE, AT_PLAY);
    State_Range(st, &p->base, 0, HL_EDICTS);
    State_Word(st, &p->done);
    State_Double(st, &p->clock);
    State_Word(st, &p->frame);
    State_Word(st, &p->silent);
    State_Range(st, &turned, 0, 255);
    p->turned = (byte)turned;
    State_Words(st, p->turn, 3);
    State_String(st, p->physinfo, sizeof(p->physinfo));
    State_Sizebuf(st, &p->sure);
    State_Sizebuf(st, &p->once);
    /* (the places that count: those from the last one back) */
    State_Word(st, &p->numpast);
    count = (int)qmin(p->numpast, (unsigned)NET_PAST);
    for (i = 1; i <= count && !st->failed; i++) {
	net_past_t *at = &p->past[(p->numpast - (unsigned)i) % NET_PAST];
	State_Double(st, &at->time);
	State_Words(st, at->origin, 3);
	State_Word(st, &at->fresh);
    }
}

void
HL_NetGameState(state_t *st)
{
    int i, level = net_level;

    if (hl_net.maxplayers == 1 && !hl_net.joined)
	return;
    State_Range(st, &level, 0, 255);
    net_level = (byte)level;
    State_Word(st, &net_levelsum);
    if (st->loading && !Net_Room())
	st->failed = true;
    if (hl_net.joined && !net_seen
	&& !(net_seen = (net_seen_t *)calloc(HL_EDICTS, sizeof(*net_seen))))
	st->failed = true;
    if (st->failed)
	return;
    State_Block(st, net_bases, HL_EDICTS * NE_COUNT);
    for (i = 1; i <= hl_net.maxplayers; i++) {
	char info[HL_INFOSIZE];
	strlcpy(info, hl_net.infos[i], sizeof(info));
	State_String(st, info, sizeof(info));
	if (st->loading) {
	    strlcpy(hl_net.infos[i], info, sizeof(info));
	    HL_ClientPlayerInfo(i);
	}
    }
    if (hl_net.joined) {
	State_Block(st, net_strings, HL_MODELS);
	State_Block(st, net_seen, HL_EDICTS * (int)(sizeof(*net_seen) / 4));
	HL_NetMineState(st);
	return;
    }
    State_Words(st, &net_infos_at, 1);
    if (st->loading) {
	if (net_infos_at < 0x10000
	    || net_infos_at > x86_size - HL_MAXPLAYERS * 2 * HL_INFOSIZE) {
	    HL_NetForget();
	    st->failed = true;
	    return;
	}
	net_infos = (byte *)HL_At(net_infos_at, HL_MAXPLAYERS * 2 * HL_INFOSIZE);
    }
    for (i = 0; i < hl_net.maxplayers; i++)
	Net_PlayerState(st, &net_players[i]);
}

/* Their connections, by their numbers among those there are (NET_State) */
void
HL_NetLineState(state_t *st, qsocket_t **socks, int n)
{
    net_player_t *p;
    int i, line;

    if (!Net_Hosting())
	return;
    EACH_PLAYER(p) {
	line = -1;
	for (i = 0; i < n && !st->loading; i++)
	    if (p->sock == socks[i])
		line = i;
	State_Range(st, &line, -1, n - 1);
	if (st->loading)
	    p->sock = line < 0 ? NULL : socks[line];
    }
}

/* The connection is let go of, without a word to him */
void
HL_NetCut(const qsocket_t *sock)
{
    int i;

    for (i = 0; i < HL_MAXPLAYERS && net_players; i++)
	if (net_players[i].sock == sock)
	    net_players[i].sock = NULL;
}

/* What is in the library's memory went with it */
void
HL_NetForget(void)
{
    net_infos = NULL;
    net_infos_at = 0;
}

qboolean
HL_NetStop(void)
{
    const qboolean joined = hl_net.joined;
    net_player_t *p;

    if (Net_Hosting())
	EACH_PLAYER(p)
	    Net_Drop(p, "The game is over");
    memset(net_mine.told, 0, sizeof(net_mine.told));
    net_mine.ready = false;
    net_mine.frame = 0;
    net_silent = 0;
    if (net_mine.sure.data)
	SZ_Clear(&net_mine.sure);
    memset(hl_net.infos, 0, sizeof(hl_net.infos));
    hl_net.joined = false;
    hl_net.maxplayers = 1;
    hl_net.me = 1;
    return joined;
}

void
HL_NetInit(void)
{
    Cvar_RegisterVariable(&net_model);
}

void
HL_NetShutdown(void)
{
    (void)HL_NetStop();
    free(net_players);
    free(net_bases);
    free(net_seen);
    net_players = NULL;
    net_bases = NULL;
    net_seen = NULL;
    HL_NetForget();
}

/* (forget.h) */
void HL_NetGameForget(void)
{
   FORGET(net_strings);
   FORGET(net_levelsum);
   FORGET(net_level);
   FORGET(net_mine);
   FORGET(net_silent);
}
