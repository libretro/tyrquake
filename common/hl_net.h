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
/* hl_net.h -- Half-Life's game for more than one */

#ifndef HL_NET_H
#define HL_NET_H

#include "hl_local.h"

#define HL_MAXPLAYERS 16
#define HL_INFOSIZE   256

typedef struct {
    int maxplayers;		/* 1: he is alone */
    int me;			/* the entity that is played here */
    qboolean joined;		/* the game is another console's */
    qboolean predicting;	/* a move is made that was made already */
    char infos[HL_MAXPLAYERS + 1][HL_INFOSIZE];	/* what each says of himself */
} hl_net_t;
extern hl_net_t hl_net;

#define HL_ME HL_Edict(hl_net.me)

static INLINE qboolean
HL_IsPlayer(int num)
{
    return num >= 1 && num <= hl_net.maxplayers;
}

/* Both */
void HL_NetInit(void);
void HL_NetShutdown(void);
qboolean HL_NetStop(void);	/* true: there is a line to be let go of */

/* Who has the game: a level is about to be over; it has begun; a frame's
 * beginning, with what came in; and its end, with what goes out */
qboolean HL_NetOpen(void);
void HL_NetLevelEnds(void);
void HL_NetLevelBegins(void);
void HL_NetFrameBegins(void);
void HL_NetFrameEnds(void);
/* around what a player shoots: the others where he saw them */
void HL_NetPutBack(const hl_edict_t *shooter);
void HL_NetPutForth(void);
void HL_NetWaits(void);		/* a frame without either */
char *HL_NetInfo(int num);	/* what the library sees of the infos */
char *HL_NetPhysInfo(int num);
void HL_NetInfoChanged(int num);
/* What everybody is told */
void HL_NetMessage(int dest, int type, const hl_edict_t *to, const byte *data, int size);
void HL_NetSound(int ent, int channel, const char *sample, const float *org,
		 float volume, float attenuation, int flags, int pitch);
void HL_NetEvent(int flags, int ent, int event, const float *org, const float *angles,
		 float f1, float f2, int i1, int i2, int b1, int b2);
void HL_NetStyle(int style, const char *val);
void HL_NetParticles(const float *org, const float *dir, int color, int count);
void HL_NetDecal(const float *org, int decal, int ent);
void HL_NetName(int kind, int index);	/* 0: a model, 1: a sound, 2: an event */
void HL_NetView(int num, int view);
void HL_NetStuff(int num, const char *text);

void HL_NetForget(void);	/* the library is gone */

/* For a save state: who plays, and what is known of the others */
struct state_s;
void HL_NetWhoState(struct state_s *st, hl_net_t *who);
void HL_NetGameState(struct state_s *st);

/* Who has joined (see also hl_server.h) */
void HL_NetReport(void);
void HL_NetCommand(void);	/* what was typed is for the game */

#endif /* HL_NET_H */
