/*
Copyright (C) 2026 The libretro team

This program is free software; you can redistribute it and/or
modify it under the terms of the GNU General Public License
as published by the Free Software Foundation; either version 2
of the License, or (at your option) any later version.

See the GNU General Public License for more details.
*/
/* h2_server.h -- Hexen II's game, for the rest of the core */

#ifndef H2_SERVER_H
#define H2_SERVER_H

#include "qtypes.h"

/* What a save state says of the level it was made in */
typedef struct {
    int progs_crc, entityfields, numglobals, num_edicts, names;
    int seed, skill, class_;
    char name[64];
} h2_state_level_t;

struct state_s;

/* What a model's flags say in Hexen II */
#define H2_MF_ROCKET (1 << 0)
#define H2_MF_GRENADE (1 << 1)
#define H2_MF_GIB (1 << 2)
#define H2_MF_ROTATE (1 << 3)
#define H2_MF_TRACER (1 << 4)
#define H2_MF_ZOMGIB (1 << 5)
#define H2_MF_TRACER2 (1 << 6)
#define H2_MF_TRACER3 (1 << 7)
#define H2_MF_FIREBALL (1 << 8)
#define H2_MF_ICE (1 << 9)
#define H2_MF_MIP_MAP (1 << 10)
#define H2_MF_SPIT (1 << 11)
#define H2_MF_TRANSPARENT (1 << 12)
#define H2_MF_SPELL (1 << 13)
#define H2_MF_HOLEY (1 << 14)
#define H2_MF_SPECIAL_TRANS (1 << 15)
#define H2_MF_FACE_VIEW (1 << 16)
#define H2_MF_VORP_MISSILE (1 << 17)
#define H2_MF_SET_STAFF (1 << 18)
#define H2_MF_MAGICMISSILE (1 << 19)
#define H2_MF_BONESHARD (1 << 20)
#define H2_MF_SCARAB (1 << 21)
#define H2_MF_ACIDBALL (1 << 22)
#define H2_MF_BLOODSHOT (1 << 23)
#define H2_MF_MIP_MAP_FAR (1 << 24)

#ifdef HAVE_HEXEN2

struct entity_s;
struct model_s;

/* The game directory is Hexen II's (its mission pack's) */
extern qboolean hexen2_game, hexen2_portals;

void H2_Init(void);
void H2_Shutdown(void);
qboolean H2_Active(void);	/* a level of it is played */
qboolean H2_StartMap(const char *map);
qboolean H2_StopGame(void);	/* false: there was none */
void H2_ChangeLevel(void);
void H2_Restart(void);
void H2_Frame(void);
void H2_ReadFromServer(void);
qboolean H2_ConsoleCommand(void);
qboolean H2_SaveGame(const char *name);
qboolean H2_LoadGame(const char *name);	/* false: not one of its */
void H2_DrawHud(void);
/* Save states */
void H2_StateLevel(h2_state_level_t *l);
qboolean H2_StateEnter(const h2_state_level_t *l);
void H2_State(struct state_s *st);
void H2_PartState(struct state_s *st);
const char *H2_ClassName(int class_);
/* The menus' large letters; H2_BigText in M_Print's places */
void H2_BigText(int x, int y, const char *s);
int H2_BigWidth(const char *s);
const char *H2_ClassModel(int class_);
const char *H2_PicName(int i);	/* of its pictures; NULL: no more */
const void *H2_OwnPic(int i);
/* A model of the mission pack's as one of Quake's, for free(); or NULL */
void *H2_ConvertModel(const void *data, int size, int *newsize);
void H2_FillSkin(byte *skin, int width, int height);

#else

#define hexen2_game (false)
#define hexen2_portals (false)
#define H2_Init() ((void)0)
#define H2_Shutdown() ((void)0)
#define H2_Active() (false)
#define H2_StartMap(map) (false)
#define H2_StopGame() (false)
#define H2_ChangeLevel() ((void)0)
#define H2_Restart() ((void)0)
#define H2_Frame() ((void)0)
#define H2_ReadFromServer() ((void)0)
#define H2_ConsoleCommand() (false)
#define H2_SaveGame(name) (false)
#define H2_LoadGame(name) (false)
#define H2_DrawHud() ((void)0)
#define H2_StateLevel(l) ((void)0)
#define H2_StateEnter(l) (false)
#define H2_State(st) ((void)0)
#define H2_PartState(st) ((void)0)
#define H2_BigText(x, y, s) ((void)0)
#define H2_BigWidth(s) (0)
#define H2_ClassModel(class_) ("")
#define H2_ConvertModel(data, size, newsize) (NULL)
#define H2_FillSkin(skin, width, height) ((void)0)

#endif

#endif /* H2_SERVER_H */
