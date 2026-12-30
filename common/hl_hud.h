/*
Copyright (C) 2026 The libretro team

This program is free software; you can redistribute it and/or
modify it under the terms of the GNU General Public License
as published by the Free Software Foundation; either version 2
of the License, or (at your option) any later version.

See the GNU General Public License for more details.
*/
/* hl_hud.h -- what the player of Half-Life has, and how it is shown */

#ifndef HL_HUD_H
#define HL_HUD_H

#include "hl_local.h"

#define HL_WEAPONS  32
#define HL_AMMOS    32
#define HL_HARMS    9		/* kinds of harm that have a picture */
#define HL_GOTTEN   10		/* things picked up, shown down the side */
#define HL_MESSAGES 8		/* texts on the screen at once */
#define HL_TOLD     512		/* a text that is in no file */

/* As the game's messages tell */
typedef struct {
    char name[32];
    int slot, pos, ammo1, ammo2, max1, max2, clip, flags;
} hl_weapon_t;

typedef struct {
    int used, effect;
    int title;			/* where in titles.txt, or -1: in told */
    float start, in, out, hold, fx;
    float x, y;
    byte color[4], color2[4];
    char told[HL_TOLD];
} hl_message_t;

typedef struct { int kind, which, count; float until; } hl_gotten_t;
enum { HL_GOT_NOTHING, HL_GOT_AMMO, HL_GOT_WEAPON, HL_GOT_ITEM };

typedef struct {
    int health, battery, weapon, clip, flashlight, flashbat, hidden, fov;
    int aimed;			/* the weapon has found what to hit */
    int train, geiger;
    int choice, choosing;	/* a weapon; choosing: fire takes it */
    float menu;			/* the weapons are shown until then */
    float clicked;
    float lit[3];		/* health, suit, ammunition: just changed */
    float harm[HL_HARMS];	/* shown until then */
    float pain[4];		/* from the front, right, back and left */
    float shake, shaketime, shakeamp;
    float title;		/* the game's name, since then */
    struct { float start, end, hold; int flags; byte color[4]; } fade;
    hl_gotten_t got[HL_GOTTEN];
    hl_message_t messages[HL_MESSAGES];
} hl_hud_t;

extern hl_hud_t hl_hud;
extern hl_weapon_t hl_weapons[HL_WEAPONS];
extern int hl_ammo[HL_AMMOS];

/* hl_client.c */
void HL_CrossPlace(float *x, float *y);
typedef struct { const byte *p, *end; } hl_read_t;
int HL_ReadByte(hl_read_t *r);
int HL_ReadShort(hl_read_t *r);
void HL_ReadCoords(hl_read_t *r, vec3_t v);
const char *HL_ReadString(hl_read_t *r);

/* hl_hud.c */
void HL_HudInit(void);
void HL_HudWeapon(const char *name);	/* the game may have it */
void HL_HudNewMap(void);
void HL_HudState(state_t *st);
void HL_HudLoaded(void);		/* of a saved game */
void HL_HudFrame(void);
qboolean HL_HudMessage(const char *name, hl_read_t *r);	/* false: another's */
void HL_HudText(hl_read_t *r);	/* one with its place and colour */
const char *HL_Title(const char *name);
/* The next weapon of a slot (-1: of all), forward or back, is chosen */
void HL_HudChoose(int slot, int dir);
/* Whether fire is to choose, and not to be told to the game */
qboolean HL_HudFire(qboolean fire);

#endif /* HL_HUD_H */
