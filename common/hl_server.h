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

#ifdef HAVE_HALFLIFE

void HL_Init(void);
void HL_Shutdown(void);

/* Whether Half-Life's game is what is being played */
qboolean HL_Active(void);
/* Starts a level with the game library.  False: it is not a level of
 * Half-Life's, or there is no library, and Quake plays it. */
qboolean HL_StartMap(const char *map);
qboolean HL_StopGame(void);	/* false: there was none */
void HL_DrawHud(void);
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

#else

#define HL_Init() ((void)0)
#define HL_Shutdown() ((void)0)
#define HL_Active() (false)
#define HL_StartMap(map) (false)
#define HL_StopGame() (false)
#define HL_ViewFov() (0.0f)
#define HL_DrawHud() ((void)0)
#define HL_ModelShines(index) (false)
#define HL_Restart() ((void)0)
#define HL_Frame() ((void)0)
#define HL_ReadFromServer() ((void)0)
#define HL_ConsoleCommand() (false)
#define HL_SaveGame(name) (false)
#define HL_LoadGame(name) (false)

#endif

#endif /* HL_SERVER_H */
