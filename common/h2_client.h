/*
Copyright (C) 1996-1997 Id Software, Inc.
Copyright (C) 1997-1998 Raven Software Corp.
Copyright (C) 2026 The libretro team

This program is free software; you can redistribute it and/or
modify it under the terms of the GNU General Public License
as published by the Free Software Foundation; either version 2
of the License, or (at your option) any later version.

See the GNU General Public License for more details.
*/
/* h2_client.h -- the client's half of Hexen II.  It sees the server's
 * edicts for itself and is only told what they don't show. */

#ifndef H2_CLIENT_H
#define H2_CLIENT_H

#include "client.h"

struct sizebuf_s;

/* what the player is */
#define h2_me (h2_svs.clients->edict->v)

typedef struct {
    struct EffectT Effects[MAX_EFFECTS];
    int weaponflags;		/* how the weapon in view is drawn */
    int weaponshade;
    int message_index;		/* of what an intermission says */
    int intermission_flags, intermission_next;
    char intermission_pic[24];
    float lasting_time;		/* until the next of them */
    float intermission_time;	/* it has been there */
    char midi_name[128];
    char plaque[1024];
    byte inv_order[MAX_INVENTORY];	/* what is carried, as it came */
    int inv_count, inv_selected, inv_first;
    float inv_seconds;		/* that it is still shown */
    float chain;		/* where the gem of the health is */
} h2_client_state_t;

extern h2_client_state_t h2_client;

#define INTERMISSION_NOT_CONNECTED (1 << 0)
#define INTERMISSION_NO_MENUS (1 << 1)
#define INTERMISSION_PRINT_DELAY (1 << 2)
#define INTERMISSION_PRINT_WHITE (1 << 3)
#define INTERMISSION_PRINT_TOP (1 << 4)
#define INTERMISSION_PRINT_TOPMOST (1 << 5)

/* h2_client.c */
void H2_CL_Init(void);
void H2_CL_NewLevel(void);
void H2_CL_Begin(void);
void H2_CL_Stop(void);
void H2_CL_Move(void);
void H2_CL_Read(void);

entity_t *H2_NewVisible(void);
model_t *H2_EffectModel(const char *name);
void H2_CL_SetupIntermission(int num);

/* h2_effect.c */
void H2_CL_ClearEffects(void);
void H2_CL_ParseEffect(void);
void H2_CL_EndEffect(void);
void H2_CL_UpdateEffects(void);
void H2_CL_InitTEnts(void);
void H2_CL_ClearTEnts(void);
void H2_CL_ParseTEnt(void);
void H2_CL_UpdateTEnts(void);

/* h2_part.c */
typedef enum
{
	rt_rocket_trail = 0,
	rt_smoke,
	rt_blood,
	rt_tracer,
	rt_slight_blood,
	rt_tracer2,
	rt_voor_trail,
	rt_fireball,
	rt_ice,
	rt_spit,
	rt_spell,
	rt_vorpal,
	rt_setstaff,
	rt_magicmissile,
	rt_boneshard,
	rt_scarab,
	rt_acidball,
	rt_bloodshot
} rt_type_t;


typedef enum
{
	h2_pt_static,
	h2_pt_grav,
	h2_pt_fastgrav,
	h2_pt_slowgrav,
	h2_pt_fire,
	h2_pt_explode,
	h2_pt_explode2,
	h2_pt_blob,
	h2_pt_blob2,
	h2_pt_rain,
	h2_pt_c_explode,
	h2_pt_c_explode2,
	h2_pt_spit,
	h2_pt_fireball,
	h2_pt_ice,
	h2_pt_spell,
	h2_pt_test,
	h2_pt_quake,
	h2_pt_rd,			/* rider's death */
	h2_pt_vorpal,
	h2_pt_setstaff,
	h2_pt_magicmissile,
	h2_pt_boneshard,
	h2_pt_scarab,
	h2_pt_acidball,
	h2_pt_darken,
	h2_pt_snow,
	h2_pt_gravwell,
	h2_pt_redfire
} h2_ptype_t;


void H2_R_InitParticles(void);
void H2_R_RunParticleEffect2(vec3_t org, vec3_t dmin, vec3_t dmax, int color, h2_ptype_t effect, int count);
void H2_SinCosrad(float angle, float *s, float *c);
void H2_SinCosdeg(float angle, float *s, float *c);
void H2_R_ClearParticles(void);
void H2_R_LinkParticles(void);
void H2_R_UpdateParticles(void);
void H2_R_DarkFieldParticles(entity_t *ent);
void H2_R_RocketTrail(vec3_t start, vec3_t end, int type);
void H2_R_ParseParticleEffect(void);
void H2_R_ParseParticleEffect2(void);
void H2_R_ParseParticleEffect3(void);
void H2_R_ParseParticleEffect4(void);
void H2_R_RunParticleEffect(vec3_t org, vec3_t dir, int color, int count);
void H2_R_ParticleExplosion(vec3_t org);
void H2_R_LavaSplash(vec3_t org);
void H2_R_TeleportSplash(vec3_t org);
void H2_R_SunStaffTrail(vec3_t source, vec3_t dest);
void H2_R_RunQuakeEffect(vec3_t org, float distance);
void H2_RiderParticle(int count, vec3_t origin);
void H2_GravityWellParticle(int count, vec3_t origin, int color);
void H2_R_RainEffect(vec3_t org, vec3_t e_size, int x_dir, int y_dir, int color, int count);
void H2_R_SnowEffect(vec3_t org1, vec3_t org2, int flags, vec3_t alldir, int count);
void H2_R_ColoredParticleExplosion(vec3_t org, int color, int radius, int counter);

/* h2_hud.c */
void H2_HudInit(void);
void H2_MenuInit(void);
void H2_HudCommands(void);
void H2_HudNewLevel(void);
void H2_CenterPrint(const char *text);
int H2_HudImpulse(void);	/* what the inventory asks of the game */

#endif /* H2_CLIENT_H */
