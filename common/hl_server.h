/*
Copyright (C) 2026 The libretro team

This program is free software; you can redistribute it and/or
modify it under the terms of the GNU General Public License
as published by the Free Software Foundation; either version 2
of the License, or (at your option) any later version.

See the GNU General Public License for more details.
*/
/* hl_server.h -- Half-Life's game, for the rest of the core */

#ifndef HL_SERVER_H
#define HL_SERVER_H

#include "qtypes.h"
#include "savestate.h"
#include "wad.h"

#ifdef HAVE_HALFLIFE

#define HL_STATE_SIZES 4	/* a save state is so many times as long */

void HL_Init(void);
void HL_Shutdown(void);
/* Whether a game library is there to be played */
qboolean HL_HasLibrary(void);
qboolean HL_Playable(void);	/* the same, once it is known */

/* Whether Half-Life's game is what is being played */
qboolean HL_Active(void);
qboolean HL_Alone(void);	/* nobody else is or can come in */
/* A game of Half-Life's has been called, and what comes is for it */
qboolean HL_Joining(void);
void HL_NetClientFrame(void);
const char *HL_LevelName(void);
/* Starts a level with the game library.  False: it is not a level of
 * Half-Life's, or there is no library, and Quake plays it. */
qboolean HL_StartMap(const char *map);
qboolean HL_StopGame(void);	/* false: there was none */
void HL_DrawHud(void);
/* The pictures that needs: light (see Draw_Part), or colours */
void HL_HudPics(void (*each)(const qpic_t *pic, qboolean light));
/* Whether something that has this model shines through */
qboolean HL_ModelShines(int index);
float HL_ViewFov(void);		/* 0: as the player has it */
void HL_Restart(void);
void HL_Frame(void);		/* the server's frame */
void HL_ReadFromServer(void);	/* the client's */
/* A command of the console that is none of Quake's */
qboolean HL_ConsoleCommand(void);
qboolean HL_SaveGame(const char *name);
qboolean HL_LoadGame(const char *name);	/* false: not one of Half-Life's */
/* Save states: the level, which is started if it is another, then the rest.
 * What the levels left behind hold is long and seldom changes: apart. */
qboolean HL_EnterState(state_t *st, int version);
void HL_GameState(state_t *st, int version);
void HL_LevelsState(state_t *st);
void HL_ClientMoreState(state_t *st, int version);
void HL_ParkState(state_t *st);
/* Those of a game among several (hl_net.c): whether it has one; what is known
 * while one joins; and whose connection is which */
struct qsocket_s;
qboolean HL_NetCanSave(void);
qboolean HL_NetJoined(void);
void HL_NetMineState(state_t *st);
void HL_NetLineState(state_t *st, struct qsocket_s **socks, int n);
void HL_NetCut(const struct qsocket_s *sock);
void HL_GuestForget(void);
void HL_AbandonGame(void);	/* its library is not to be asked any more */

#else

#define HL_STATE_SIZES 1

#define HL_Init() ((void)0)
#define HL_Shutdown() ((void)0)
#define HL_HasLibrary() (false)
#define HL_Playable() (false)
#define HL_Active() (false)
#define HL_Alone() (true)
#define HL_Joining() (false)
#define HL_NetClientFrame() ((void)0)
#define HL_LevelName() ("")
#define HL_StartMap(map) (false)
#define HL_StopGame() (false)
#define HL_ViewFov() (0.0f)
#define HL_DrawHud() ((void)0)
#define HL_HudPics(each) ((void)(each))
#define HL_ModelShines(index) (false)
#define HL_Restart() ((void)0)
#define HL_Frame() ((void)0)
#define HL_ReadFromServer() ((void)0)
#define HL_ConsoleCommand() (false)
#define HL_SaveGame(name) (false)
#define HL_LoadGame(name) (false)
#define HL_EnterState(st, version) (false)
#define HL_GameState(st, version) ((void)0)
#define HL_LevelsState(st) ((void)0)
#define HL_ClientMoreState(st, version) ((void)0)
#define HL_ParkState(st) ((void)0)
#define HL_NetCanSave() (true)
#define HL_NetJoined() (false)
#define HL_NetMineState(st) ((void)0)
#define HL_NetLineState(st, socks, n) ((void)0)
#define HL_NetCut(sock) ((void)0)
#define HL_GuestForget() ((void)0)
#define HL_AbandonGame() ((void)0)

#endif

#endif /* HL_SERVER_H */
