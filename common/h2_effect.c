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
/* h2_effect.c -- the smoke, sparks, beams and rain of Hexen II */

#include "forget.h"
#include "h2_local.h"
#include "h2_client.h"
#include "savestate.h"
#include "sound.h"

#define MAX_EFFECT_ENTITIES		256
/* (a model that a game's files lack has none) */
#define H2_FRAMES(ent) ((ent)->model ? (ent)->model->numframes : 0)

/* EXTERNAL FUNCTION PROTOTYPES -------------------------------------------- */

/* PUBLIC FUNCTION PROTOTYPES ---------------------------------------------- */

/* PRIVATE FUNCTION PROTOTYPES --------------------------------------------- */

static int NewEffectEntity (void);
static void FreeEffectEntity (int idx);

/* EXTERNAL DATA DECLARATIONS ---------------------------------------------- */

/* PUBLIC DATA DEFINITIONS ------------------------------------------------- */

/* PRIVATE DATA DEFINITIONS ------------------------------------------------ */

static entity_t	EffectEntities[MAX_EFFECT_ENTITIES];
static qboolean	EntityUsed[MAX_EFFECT_ENTITIES];
static int	EffectEntityCount;

/* CODE -------------------------------------------------------------------- */

void H2_CL_ClearEffects (void)
{
	memset(h2_client.Effects, 0, sizeof(h2_client.Effects));
	memset(EntityUsed, 0, sizeof(EntityUsed));
	EffectEntityCount = 0;
}

/* The entities that an effect is shown by */
static int CL_EffectEntities (struct EffectT *e, int **list)
{
	switch (e->type)
	{
	case CE_WHITE_SMOKE:
	case CE_GREEN_SMOKE:
	case CE_GREY_SMOKE:
	case CE_RED_SMOKE:
	case CE_SLOW_WHITE_SMOKE:
	case CE_TELESMK1:
	case CE_TELESMK2:
	case CE_GHOST:
	case CE_REDCLOUD:
	case CE_ACID_MUZZFL:
	case CE_FLAMESTREAM:
	case CE_FLAMEWALL:
	case CE_FLAMEWALL2:
	case CE_ONFIRE:
	/* Just go through animation and then remove */
	case CE_SM_WHITE_FLASH:
	case CE_YELLOWRED_FLASH:
	case CE_BLUESPARK:
	case CE_YELLOWSPARK:
	case CE_SM_CIRCLE_EXP:
	case CE_BG_CIRCLE_EXP:
	case CE_SM_EXPLOSION:
	case CE_LG_EXPLOSION:
	case CE_FLOOR_EXPLOSION:
	case CE_FLOOR_EXPLOSION3:
	case CE_BLUE_EXPLOSION:
	case CE_REDSPARK:
	case CE_GREENSPARK:
	case CE_ICEHIT:
	case CE_MEDUSA_HIT:
	case CE_MEZZO_REFLECT:
	case CE_FLOOR_EXPLOSION2:
	case CE_XBOW_EXPLOSION:
	case CE_NEW_EXPLOSION:
	case CE_MAGIC_MISSILE_EXPLOSION:
	case CE_BONE_EXPLOSION:
	case CE_BLDRN_EXPL:
	case CE_BRN_BOUNCE:
	case CE_LSHOCK:
	case CE_ACID_HIT:
	case CE_ACID_SPLAT:
	case CE_ACID_EXPL:
	case CE_LBALL_EXPL:
	case CE_FBOOM:
	case CE_BOMB:
	case CE_FIREWALL_SMALL:
	case CE_FIREWALL_MEDIUM:
	case CE_FIREWALL_LARGE:
		*list = &e->ef.Smoke.entity_index;
		return 1;

	/* Go forward then backward through animation then remove */
	case CE_WHITE_FLASH:
	case CE_BLUE_FLASH:
	case CE_SM_BLUE_FLASH:
	case CE_RED_FLASH:
		*list = &e->ef.Flash.entity_index;
		return 1;

	case CE_TELEPORTERPUFFS:
		*list = e->ef.Teleporter.entity_index;
		return 8;

	case CE_TELEPORTERBODY:
		*list = e->ef.Teleporter.entity_index;
		return 1;

	case CE_BONESHARD:
	case CE_BONESHRAPNEL:
		*list = &e->ef.Missile.entity_index;
		return 1;

	case CE_CHUNK:
		*list = e->ef.Chunk.entity_index;
		return e->ef.Chunk.numChunks;

	default:
		return 0;
	}
}

static void CL_FreeEffect (int idx)
{
	int		i, *list = NULL;
	const int	n = CL_EffectEntities(&h2_client.Effects[idx], &list);

	for (i = 0 ; i < n ; i++)
		FreeEffectEntity(list[i]);
	memset(&h2_client.Effects[idx], 0, sizeof(struct EffectT));
}

/* CL_ParseEffect */

/* All changes need to be in SV_SendEffect(), SV_ParseEffect(), */
/* SV_SaveEffects(), SV_LoadEffects(), CL_ParseEffect() */
void H2_CL_ParseEffect (void)
{
	int		i, idx;
	qboolean	ImmediateFree;
	entity_t	*ent;
	int		dir;
	float		sinval, cosval;
	float		skinnum;
	float		final;

	ImmediateFree = false;

	idx = H2_MSG_ReadByte();
	if (h2_client.Effects[idx].type)
		CL_FreeEffect(idx);

	memset(&h2_client.Effects[idx], 0, sizeof(struct EffectT));

	h2_client.Effects[idx].type = H2_MSG_ReadByte();

	switch (h2_client.Effects[idx].type)
	{
	case CE_RAIN:
		h2_client.Effects[idx].ef.Rain.min_org[0] = H2_MSG_ReadCoord();
		h2_client.Effects[idx].ef.Rain.min_org[1] = H2_MSG_ReadCoord();
		h2_client.Effects[idx].ef.Rain.min_org[2] = H2_MSG_ReadCoord();
		h2_client.Effects[idx].ef.Rain.max_org[0] = H2_MSG_ReadCoord();
		h2_client.Effects[idx].ef.Rain.max_org[1] = H2_MSG_ReadCoord();
		h2_client.Effects[idx].ef.Rain.max_org[2] = H2_MSG_ReadCoord();
		h2_client.Effects[idx].ef.Rain.e_size[0] = H2_MSG_ReadCoord();
		h2_client.Effects[idx].ef.Rain.e_size[1] = H2_MSG_ReadCoord();
		h2_client.Effects[idx].ef.Rain.e_size[2] = H2_MSG_ReadCoord();
		h2_client.Effects[idx].ef.Rain.dir[0] = H2_MSG_ReadCoord();
		h2_client.Effects[idx].ef.Rain.dir[1] = H2_MSG_ReadCoord();
		h2_client.Effects[idx].ef.Rain.dir[2] = H2_MSG_ReadCoord();
		h2_client.Effects[idx].ef.Rain.color = H2_MSG_ReadShort();
		h2_client.Effects[idx].ef.Rain.count = H2_MSG_ReadShort();
		h2_client.Effects[idx].ef.Rain.wait = H2_MSG_ReadFloat();
		break;

	case CE_SNOW:
		h2_client.Effects[idx].ef.Rain.min_org[0] = H2_MSG_ReadCoord();
		h2_client.Effects[idx].ef.Rain.min_org[1] = H2_MSG_ReadCoord();
		h2_client.Effects[idx].ef.Rain.min_org[2] = H2_MSG_ReadCoord();
		h2_client.Effects[idx].ef.Rain.max_org[0] = H2_MSG_ReadCoord();
		h2_client.Effects[idx].ef.Rain.max_org[1] = H2_MSG_ReadCoord();
		h2_client.Effects[idx].ef.Rain.max_org[2] = H2_MSG_ReadCoord();
		h2_client.Effects[idx].ef.Rain.flags = H2_MSG_ReadByte();
		h2_client.Effects[idx].ef.Rain.dir[0] = H2_MSG_ReadCoord();
		h2_client.Effects[idx].ef.Rain.dir[1] = H2_MSG_ReadCoord();
		h2_client.Effects[idx].ef.Rain.dir[2] = H2_MSG_ReadCoord();
		h2_client.Effects[idx].ef.Rain.count = H2_MSG_ReadByte();
		/* cl.Effects[idx].ef.Rain.veer = MSG_ReadShort(); */
		break;

	case CE_FOUNTAIN:
		h2_client.Effects[idx].ef.Fountain.pos[0] = H2_MSG_ReadCoord ();
		h2_client.Effects[idx].ef.Fountain.pos[1] = H2_MSG_ReadCoord ();
		h2_client.Effects[idx].ef.Fountain.pos[2] = H2_MSG_ReadCoord ();
		h2_client.Effects[idx].ef.Fountain.angle[0] = H2_MSG_ReadAngle ();
		h2_client.Effects[idx].ef.Fountain.angle[1] = H2_MSG_ReadAngle ();
		h2_client.Effects[idx].ef.Fountain.angle[2] = H2_MSG_ReadAngle ();
		h2_client.Effects[idx].ef.Fountain.movedir[0] = H2_MSG_ReadCoord ();
		h2_client.Effects[idx].ef.Fountain.movedir[1] = H2_MSG_ReadCoord ();
		h2_client.Effects[idx].ef.Fountain.movedir[2] = H2_MSG_ReadCoord ();
		h2_client.Effects[idx].ef.Fountain.color = H2_MSG_ReadShort ();
		h2_client.Effects[idx].ef.Fountain.cnt = H2_MSG_ReadByte ();
		AngleVectors (h2_client.Effects[idx].ef.Fountain.angle,
				h2_client.Effects[idx].ef.Fountain.vforward,
				h2_client.Effects[idx].ef.Fountain.vright,
				h2_client.Effects[idx].ef.Fountain.vup);
		break;

	case CE_QUAKE:
		h2_client.Effects[idx].ef.Quake.origin[0] = H2_MSG_ReadCoord ();
		h2_client.Effects[idx].ef.Quake.origin[1] = H2_MSG_ReadCoord ();
		h2_client.Effects[idx].ef.Quake.origin[2] = H2_MSG_ReadCoord ();
		h2_client.Effects[idx].ef.Quake.radius = H2_MSG_ReadFloat ();
		break;

	case CE_WHITE_SMOKE:
	case CE_GREEN_SMOKE:
	case CE_GREY_SMOKE:
	case CE_RED_SMOKE:
	case CE_SLOW_WHITE_SMOKE:
	case CE_TELESMK1:
	case CE_TELESMK2:
	case CE_GHOST:
	case CE_REDCLOUD:
	case CE_ACID_MUZZFL:
	case CE_FLAMESTREAM:
	case CE_FLAMEWALL:
	case CE_FLAMEWALL2:
	case CE_ONFIRE:
		h2_client.Effects[idx].ef.Smoke.origin[0] = H2_MSG_ReadCoord ();
		h2_client.Effects[idx].ef.Smoke.origin[1] = H2_MSG_ReadCoord ();
		h2_client.Effects[idx].ef.Smoke.origin[2] = H2_MSG_ReadCoord ();

		h2_client.Effects[idx].ef.Smoke.velocity[0] = H2_MSG_ReadFloat ();
		h2_client.Effects[idx].ef.Smoke.velocity[1] = H2_MSG_ReadFloat ();
		h2_client.Effects[idx].ef.Smoke.velocity[2] = H2_MSG_ReadFloat ();

		h2_client.Effects[idx].ef.Smoke.framelength = H2_MSG_ReadFloat ();
		/* smoke frame is a mission pack thing only. */
		if (h2_sv_protocol > PROTOCOL_RAVEN_111)
			h2_client.Effects[idx].ef.Smoke.frame = H2_MSG_ReadFloat ();

		if ((h2_client.Effects[idx].ef.Smoke.entity_index = NewEffectEntity()) != -1)
		{
			ent = &EffectEntities[h2_client.Effects[idx].ef.Smoke.entity_index];
			VectorCopy(h2_client.Effects[idx].ef.Smoke.origin, ent->origin);

			if ((h2_client.Effects[idx].type == CE_WHITE_SMOKE) ||
					(h2_client.Effects[idx].type == CE_SLOW_WHITE_SMOKE))
				ent->model = H2_EffectModel ("models/whtsmk1.spr");
			else if (h2_client.Effects[idx].type == CE_GREEN_SMOKE)
				ent->model = H2_EffectModel ("models/grnsmk1.spr");
			else if (h2_client.Effects[idx].type == CE_GREY_SMOKE)
				ent->model = H2_EffectModel ("models/grysmk1.spr");
			else if (h2_client.Effects[idx].type == CE_RED_SMOKE)
				ent->model = H2_EffectModel ("models/redsmk1.spr");
			else if (h2_client.Effects[idx].type == CE_TELESMK1)
				ent->model = H2_EffectModel ("models/telesmk1.spr");
			else if (h2_client.Effects[idx].type == CE_TELESMK2)
				ent->model = H2_EffectModel ("models/telesmk2.spr");
			else if (h2_client.Effects[idx].type == CE_REDCLOUD)
				ent->model = H2_EffectModel ("models/rcloud.spr");
			else if (h2_client.Effects[idx].type == CE_FLAMESTREAM)
				ent->model = H2_EffectModel ("models/flamestr.spr");
			else if (h2_client.Effects[idx].type == CE_ACID_MUZZFL)
			{
				ent->model = H2_EffectModel ("models/muzzle1.spr");
				ent->drawflags = DRF_TRANSLUCENT | MLS_ABSLIGHT;
				ent->abslight = 51;
			}
			else if (h2_client.Effects[idx].type == CE_FLAMEWALL)
				ent->model = H2_EffectModel ("models/firewal1.spr");
			else if (h2_client.Effects[idx].type == CE_FLAMEWALL2)
				ent->model = H2_EffectModel ("models/firewal2.spr");
			else if (h2_client.Effects[idx].type == CE_ONFIRE)
			{
				float	rdm = Q_rand() & 3;

				if (rdm < 1)
					ent->model = H2_EffectModel ("models/firewal1.spr");
				else if (rdm < 2)
					ent->model = H2_EffectModel ("models/firewal2.spr");
				else
					ent->model = H2_EffectModel ("models/firewal3.spr");

				ent->drawflags = DRF_TRANSLUCENT;
				ent->abslight = 255;
				ent->frame = h2_client.Effects[idx].ef.Smoke.frame;
			}

			if (h2_client.Effects[idx].type != CE_REDCLOUD &&
					h2_client.Effects[idx].type != CE_ACID_MUZZFL &&
					h2_client.Effects[idx].type != CE_FLAMEWALL)
				ent->drawflags = DRF_TRANSLUCENT;

			if (h2_client.Effects[idx].type == CE_FLAMESTREAM)
			{
				ent->drawflags = DRF_TRANSLUCENT | MLS_ABSLIGHT;
				ent->abslight = 255;
				ent->frame = h2_client.Effects[idx].ef.Smoke.frame;
			}

			if (h2_client.Effects[idx].type == CE_GHOST)
			{
				ent->model = H2_EffectModel ("models/ghost.spr");
				ent->drawflags = DRF_TRANSLUCENT | MLS_ABSLIGHT;
				ent->abslight = 127;
			}
		}
		else
			ImmediateFree = true;
		break;

	case CE_SM_WHITE_FLASH:
	case CE_YELLOWRED_FLASH:
	case CE_BLUESPARK:
	case CE_YELLOWSPARK:
	case CE_SM_CIRCLE_EXP:
	case CE_BG_CIRCLE_EXP:
	case CE_SM_EXPLOSION:
	case CE_LG_EXPLOSION:
	case CE_FLOOR_EXPLOSION:
	case CE_FLOOR_EXPLOSION3:
	case CE_BLUE_EXPLOSION:
	case CE_REDSPARK:
	case CE_GREENSPARK:
	case CE_ICEHIT:
	case CE_MEDUSA_HIT:
	case CE_MEZZO_REFLECT:
	case CE_FLOOR_EXPLOSION2:
	case CE_XBOW_EXPLOSION:
	case CE_NEW_EXPLOSION:
	case CE_MAGIC_MISSILE_EXPLOSION:
	case CE_BONE_EXPLOSION:
	case CE_BLDRN_EXPL:
	case CE_BRN_BOUNCE:
	case CE_LSHOCK:
	case CE_ACID_HIT:
	case CE_ACID_SPLAT:
	case CE_ACID_EXPL:
	case CE_LBALL_EXPL:
	case CE_FBOOM:
	case CE_BOMB:
	case CE_FIREWALL_SMALL:
	case CE_FIREWALL_MEDIUM:
	case CE_FIREWALL_LARGE:
		h2_client.Effects[idx].ef.Smoke.origin[0] = H2_MSG_ReadCoord ();
		h2_client.Effects[idx].ef.Smoke.origin[1] = H2_MSG_ReadCoord ();
		h2_client.Effects[idx].ef.Smoke.origin[2] = H2_MSG_ReadCoord ();
		if ((h2_client.Effects[idx].ef.Smoke.entity_index = NewEffectEntity()) != -1)
		{
			ent = &EffectEntities[h2_client.Effects[idx].ef.Smoke.entity_index];
			VectorCopy(h2_client.Effects[idx].ef.Smoke.origin, ent->origin);

			if (h2_client.Effects[idx].type == CE_BLUESPARK)
				ent->model = H2_EffectModel ("models/bspark.spr");
			else if (h2_client.Effects[idx].type == CE_YELLOWSPARK)
				ent->model = H2_EffectModel ("models/spark.spr");
			else if (h2_client.Effects[idx].type == CE_SM_CIRCLE_EXP)
				ent->model = H2_EffectModel ("models/fcircle.spr");
			else if (h2_client.Effects[idx].type == CE_BG_CIRCLE_EXP)
				ent->model = H2_EffectModel ("models/xplod29.spr");
			else if (h2_client.Effects[idx].type == CE_SM_WHITE_FLASH)
				ent->model = H2_EffectModel ("models/sm_white.spr");
			else if (h2_client.Effects[idx].type == CE_YELLOWRED_FLASH)
			{
				ent->model = H2_EffectModel ("models/yr_flsh.spr");
				ent->drawflags = DRF_TRANSLUCENT;
			}
			else if (h2_client.Effects[idx].type == CE_SM_EXPLOSION)
				ent->model = H2_EffectModel ("models/sm_expld.spr");
			else if (h2_client.Effects[idx].type == CE_LG_EXPLOSION)
				ent->model = H2_EffectModel ("models/bg_expld.spr");
			else if (h2_client.Effects[idx].type == CE_FLOOR_EXPLOSION)
				ent->model = H2_EffectModel ("models/fl_expld.spr");
			else if (h2_client.Effects[idx].type == CE_FLOOR_EXPLOSION3)
				ent->model = H2_EffectModel ("models/biggy.spr");
			else if (h2_client.Effects[idx].type == CE_BLUE_EXPLOSION)
				ent->model = H2_EffectModel ("models/xpspblue.spr");
			else if (h2_client.Effects[idx].type == CE_REDSPARK)
				ent->model = H2_EffectModel ("models/rspark.spr");
			else if (h2_client.Effects[idx].type == CE_GREENSPARK)
				ent->model = H2_EffectModel ("models/gspark.spr");
			else if (h2_client.Effects[idx].type == CE_ICEHIT)
				ent->model = H2_EffectModel ("models/icehit.spr");
			else if (h2_client.Effects[idx].type == CE_MEDUSA_HIT)
				ent->model = H2_EffectModel ("models/medhit.spr");
			else if (h2_client.Effects[idx].type == CE_MEZZO_REFLECT)
				ent->model = H2_EffectModel ("models/mezzoref.spr");
			else if (h2_client.Effects[idx].type == CE_FLOOR_EXPLOSION2)
				ent->model = H2_EffectModel ("models/flrexpl2.spr");
			else if (h2_client.Effects[idx].type == CE_XBOW_EXPLOSION)
				ent->model = H2_EffectModel ("models/xbowexpl.spr");
			else if (h2_client.Effects[idx].type == CE_NEW_EXPLOSION)
				ent->model = H2_EffectModel ("models/gen_expl.spr");
			else if (h2_client.Effects[idx].type == CE_MAGIC_MISSILE_EXPLOSION)
				ent->model = H2_EffectModel ("models/mm_expld.spr");
			else if (h2_client.Effects[idx].type == CE_BONE_EXPLOSION)
				ent->model = H2_EffectModel ("models/bonexpld.spr");
			else if (h2_client.Effects[idx].type == CE_BLDRN_EXPL)
				ent->model = H2_EffectModel ("models/xplsn_1.spr");
			else if (h2_client.Effects[idx].type == CE_ACID_HIT)
				ent->model = H2_EffectModel ("models/axplsn_2.spr");
			else if (h2_client.Effects[idx].type == CE_ACID_SPLAT)
				ent->model = H2_EffectModel ("models/axplsn_1.spr");
			else if (h2_client.Effects[idx].type == CE_ACID_EXPL)
			{
				ent->model = H2_EffectModel ("models/axplsn_5.spr");
				ent->drawflags = MLS_ABSLIGHT;
				ent->abslight = 255;
			}
			else if (h2_client.Effects[idx].type == CE_FBOOM)
				ent->model = H2_EffectModel ("models/fboom.spr");
			else if (h2_client.Effects[idx].type == CE_BOMB)
				ent->model = H2_EffectModel ("models/pow.spr");
			else if (h2_client.Effects[idx].type == CE_LBALL_EXPL)
				ent->model = H2_EffectModel ("models/Bluexp3.spr");
			else if (h2_client.Effects[idx].type == CE_FIREWALL_SMALL)
				ent->model = H2_EffectModel ("models/firewal1.spr");
			else if (h2_client.Effects[idx].type == CE_FIREWALL_MEDIUM)
				ent->model = H2_EffectModel ("models/firewal5.spr");
			else if (h2_client.Effects[idx].type == CE_FIREWALL_LARGE)
				ent->model = H2_EffectModel ("models/firewal4.spr");
			else if (h2_client.Effects[idx].type == CE_BRN_BOUNCE)
				ent->model = H2_EffectModel ("models/spark.spr");
			else if (h2_client.Effects[idx].type == CE_LSHOCK)
			{
				ent->model = H2_EffectModel ("models/vorpshok.mdl");
				ent->drawflags = MLS_TORCH;
				ent->angles[2] = 90;
				ent->scale = 255;
			}
		}
		else
		{
			ImmediateFree = true;
		}
		break;

	case CE_WHITE_FLASH:
	case CE_BLUE_FLASH:
	case CE_SM_BLUE_FLASH:
	case CE_RED_FLASH:
		h2_client.Effects[idx].ef.Flash.origin[0] = H2_MSG_ReadCoord ();
		h2_client.Effects[idx].ef.Flash.origin[1] = H2_MSG_ReadCoord ();
		h2_client.Effects[idx].ef.Flash.origin[2] = H2_MSG_ReadCoord ();
		h2_client.Effects[idx].ef.Flash.reverse = 0;
		if ((h2_client.Effects[idx].ef.Flash.entity_index = NewEffectEntity()) != -1)
		{
			ent = &EffectEntities[h2_client.Effects[idx].ef.Flash.entity_index];
			VectorCopy(h2_client.Effects[idx].ef.Flash.origin, ent->origin);

			if (h2_client.Effects[idx].type == CE_WHITE_FLASH)
				ent->model = H2_EffectModel ("models/gryspt.spr");
			else if (h2_client.Effects[idx].type == CE_BLUE_FLASH)
				ent->model = H2_EffectModel ("models/bluflash.spr");
			else if (h2_client.Effects[idx].type == CE_SM_BLUE_FLASH)
				ent->model = H2_EffectModel ("models/sm_blue.spr");
			else if (h2_client.Effects[idx].type == CE_RED_FLASH)
				ent->model = H2_EffectModel ("models/redspt.spr");

			ent->drawflags = DRF_TRANSLUCENT;
		}
		else
		{
			ImmediateFree = true;
		}
		break;

	case CE_RIDER_DEATH:
		h2_client.Effects[idx].ef.RD.origin[0] = H2_MSG_ReadCoord ();
		h2_client.Effects[idx].ef.RD.origin[1] = H2_MSG_ReadCoord ();
		h2_client.Effects[idx].ef.RD.origin[2] = H2_MSG_ReadCoord ();
		break;

	case CE_GRAVITYWELL:
		h2_client.Effects[idx].ef.RD.origin[0] = H2_MSG_ReadCoord ();
		h2_client.Effects[idx].ef.RD.origin[1] = H2_MSG_ReadCoord ();
		h2_client.Effects[idx].ef.RD.origin[2] = H2_MSG_ReadCoord ();
		h2_client.Effects[idx].ef.RD.color = H2_MSG_ReadShort ();
		h2_client.Effects[idx].ef.RD.lifetime = H2_MSG_ReadFloat ();
		break;

	case CE_TELEPORTERPUFFS:
		h2_client.Effects[idx].ef.Teleporter.origin[0] = H2_MSG_ReadCoord ();
		h2_client.Effects[idx].ef.Teleporter.origin[1] = H2_MSG_ReadCoord ();
		h2_client.Effects[idx].ef.Teleporter.origin[2] = H2_MSG_ReadCoord ();

		h2_client.Effects[idx].ef.Teleporter.framelength = .05;
		dir = 0;
		for (i = 0 ; i < 8 ; ++i)
		{
			if ((h2_client.Effects[idx].ef.Teleporter.entity_index[i] = NewEffectEntity()) != -1)
			{
				ent = &EffectEntities[h2_client.Effects[idx].ef.Teleporter.entity_index[i]];
				VectorCopy(h2_client.Effects[idx].ef.Teleporter.origin, ent->origin);

				H2_SinCosdeg(dir, &sinval, &cosval);

				h2_client.Effects[idx].ef.Teleporter.velocity[i][0] = 10*cosval;
				h2_client.Effects[idx].ef.Teleporter.velocity[i][1] = 10*sinval;
				h2_client.Effects[idx].ef.Teleporter.velocity[i][2] = 0;
				dir += 45;

				ent->model = H2_EffectModel ("models/telesmk2.spr");
				ent->drawflags = DRF_TRANSLUCENT;
			}
			else
			{
				ImmediateFree = true;
				break;
			}
		}
		if (ImmediateFree) {
			for (i = 0 ; i < 8 ; ++i) {
				if (h2_client.Effects[idx].ef.Teleporter.entity_index[i] == -1)
					break;
				FreeEffectEntity(h2_client.Effects[idx].ef.Teleporter.entity_index[i]);
			}
			break;
		}
		break;

	case CE_TELEPORTERBODY:
		h2_client.Effects[idx].ef.Teleporter.origin[0] = H2_MSG_ReadCoord ();
		h2_client.Effects[idx].ef.Teleporter.origin[1] = H2_MSG_ReadCoord ();
		h2_client.Effects[idx].ef.Teleporter.origin[2] = H2_MSG_ReadCoord ();

		h2_client.Effects[idx].ef.Teleporter.velocity[0][0] = H2_MSG_ReadFloat ();
		h2_client.Effects[idx].ef.Teleporter.velocity[0][1] = H2_MSG_ReadFloat ();
		h2_client.Effects[idx].ef.Teleporter.velocity[0][2] = H2_MSG_ReadFloat ();

		skinnum = H2_MSG_ReadFloat ();

		h2_client.Effects[idx].ef.Teleporter.framelength = .05;
		dir = 0;
		if ((h2_client.Effects[idx].ef.Teleporter.entity_index[0] = NewEffectEntity()) != -1)
		{
			ent = &EffectEntities[h2_client.Effects[idx].ef.Teleporter.entity_index[0]];
			VectorCopy(h2_client.Effects[idx].ef.Teleporter.origin, ent->origin);

			ent->model = H2_EffectModel ("models/teleport.mdl");
			ent->drawflags = SCALE_TYPE_XYONLY | DRF_TRANSLUCENT;
			ent->scale = 100;
			ent->skinnum = skinnum;
		}
		else
		{
			ImmediateFree = true;
		}
		break;

	case CE_BONESHARD:
	case CE_BONESHRAPNEL:
		h2_client.Effects[idx].ef.Missile.origin[0] = H2_MSG_ReadCoord ();
		h2_client.Effects[idx].ef.Missile.origin[1] = H2_MSG_ReadCoord ();
		h2_client.Effects[idx].ef.Missile.origin[2] = H2_MSG_ReadCoord ();

		h2_client.Effects[idx].ef.Missile.velocity[0] = H2_MSG_ReadFloat ();
		h2_client.Effects[idx].ef.Missile.velocity[1] = H2_MSG_ReadFloat ();
		h2_client.Effects[idx].ef.Missile.velocity[2] = H2_MSG_ReadFloat ();

		h2_client.Effects[idx].ef.Missile.angle[0] = H2_MSG_ReadFloat ();
		h2_client.Effects[idx].ef.Missile.angle[1] = H2_MSG_ReadFloat ();
		h2_client.Effects[idx].ef.Missile.angle[2] = H2_MSG_ReadFloat ();

		h2_client.Effects[idx].ef.Missile.avelocity[0] = H2_MSG_ReadFloat ();
		h2_client.Effects[idx].ef.Missile.avelocity[1] = H2_MSG_ReadFloat ();
		h2_client.Effects[idx].ef.Missile.avelocity[2] = H2_MSG_ReadFloat ();

		if ((h2_client.Effects[idx].ef.Missile.entity_index = NewEffectEntity()) != -1)
		{
			ent = &EffectEntities[h2_client.Effects[idx].ef.Missile.entity_index];
			VectorCopy(h2_client.Effects[idx].ef.Missile.origin, ent->origin);
			if (h2_client.Effects[idx].type == CE_BONESHARD)
				ent->model = H2_EffectModel ("models/boneshot.mdl");
			else if (h2_client.Effects[idx].type == CE_BONESHRAPNEL)
				ent->model = H2_EffectModel ("models/boneshrd.mdl");
		}
		else
			ImmediateFree = true;
		break;

	case CE_CHUNK:
		h2_client.Effects[idx].ef.Chunk.origin[0] = H2_MSG_ReadCoord ();
		h2_client.Effects[idx].ef.Chunk.origin[1] = H2_MSG_ReadCoord ();
		h2_client.Effects[idx].ef.Chunk.origin[2] = H2_MSG_ReadCoord ();

		h2_client.Effects[idx].ef.Chunk.type = H2_MSG_ReadByte ();

		h2_client.Effects[idx].ef.Chunk.srcVel[0] = H2_MSG_ReadCoord ();
		h2_client.Effects[idx].ef.Chunk.srcVel[1] = H2_MSG_ReadCoord ();
		h2_client.Effects[idx].ef.Chunk.srcVel[2] = H2_MSG_ReadCoord ();

		h2_client.Effects[idx].ef.Chunk.numChunks = H2_MSG_ReadByte ();

		h2_client.Effects[idx].ef.Chunk.time_amount = 4.0;

		h2_client.Effects[idx].ef.Chunk.aveScale =
					30 + 100 * (h2_client.Effects[idx].ef.Chunk.numChunks / 40.0);

		if (h2_client.Effects[idx].ef.Chunk.numChunks > 16)
			h2_client.Effects[idx].ef.Chunk.numChunks = 16;

		for (i = 0 ; i < h2_client.Effects[idx].ef.Chunk.numChunks ; i++)
		{
			if ((h2_client.Effects[idx].ef.Chunk.entity_index[i] = NewEffectEntity()) != -1)
			{
				ent = &EffectEntities[h2_client.Effects[idx].ef.Chunk.entity_index[i]];
				VectorCopy(h2_client.Effects[idx].ef.Chunk.origin, ent->origin);

				VectorCopy(h2_client.Effects[idx].ef.Chunk.srcVel,
							h2_client.Effects[idx].ef.Chunk.velocity[i]);
				VectorScale(h2_client.Effects[idx].ef.Chunk.velocity[i],
							.80 + ((Q_rand() % 4) / 10.0),
							h2_client.Effects[idx].ef.Chunk.velocity[i]);
				/* temp modify them... */
				h2_client.Effects[idx].ef.Chunk.velocity[i][0] += (Q_rand() % 140) - 70;
				h2_client.Effects[idx].ef.Chunk.velocity[i][1] += (Q_rand() % 140) - 70;
				h2_client.Effects[idx].ef.Chunk.velocity[i][2] += (Q_rand() % 140) - 70;

				/* are these in degrees or radians? */
				ent->angles[0] = Q_rand() % 360;
				ent->angles[1] = Q_rand() % 360;
				ent->angles[2] = Q_rand() % 360;

				ent->scale = h2_client.Effects[idx].ef.Chunk.aveScale + (Q_rand() % 40);

				/* make this overcomplicated */
				final = (Q_rand() % 100) * .01;
				if ((h2_client.Effects[idx].ef.Chunk.type == THINGTYPE_GLASS) ||
					(h2_client.Effects[idx].ef.Chunk.type == THINGTYPE_REDGLASS) ||
					(h2_client.Effects[idx].ef.Chunk.type == THINGTYPE_CLEARGLASS) ||
					(h2_client.Effects[idx].ef.Chunk.type == THINGTYPE_WEBS))
				{
					if (final < 0.20)
						ent->model = H2_EffectModel ("models/shard1.mdl");
					else if (final < 0.40)
						ent->model = H2_EffectModel ("models/shard2.mdl");
					else if (final < 0.60)
						ent->model = H2_EffectModel ("models/shard3.mdl");
					else if (final < 0.80)
						ent->model = H2_EffectModel ("models/shard4.mdl");
					else
						ent->model = H2_EffectModel ("models/shard5.mdl");

					if (h2_client.Effects[idx].ef.Chunk.type == THINGTYPE_CLEARGLASS)
					{
						ent->skinnum = 1;
						ent->drawflags |= DRF_TRANSLUCENT;
					}
					else if (h2_client.Effects[idx].ef.Chunk.type == THINGTYPE_REDGLASS)
					{
						ent->skinnum = 2;
					}
					else if (h2_client.Effects[idx].ef.Chunk.type == THINGTYPE_WEBS)
					{
						ent->skinnum = 3;
						ent->drawflags |= DRF_TRANSLUCENT;
					}
				}
				else if (h2_client.Effects[idx].ef.Chunk.type == THINGTYPE_WOOD)
				{
					if (final < 0.25)
						ent->model = H2_EffectModel ("models/splnter1.mdl");
					else if (final < 0.50)
						ent->model = H2_EffectModel ("models/splnter2.mdl");
					else if (final < 0.75)
						ent->model = H2_EffectModel ("models/splnter3.mdl");
					else
						ent->model = H2_EffectModel ("models/splnter4.mdl");
				}
				else if (h2_client.Effects[idx].ef.Chunk.type == THINGTYPE_METAL)
				{
					if (final < 0.25)
						ent->model = H2_EffectModel ("models/metlchk1.mdl");
					else if (final < 0.50)
						ent->model = H2_EffectModel ("models/metlchk2.mdl");
					else if (final < 0.75)
						ent->model = H2_EffectModel ("models/metlchk3.mdl");
					else
						ent->model = H2_EffectModel ("models/metlchk4.mdl");
				}
				else if (h2_client.Effects[idx].ef.Chunk.type == THINGTYPE_FLESH)
				{
					if (final < 0.33)
						ent->model = H2_EffectModel ("models/flesh1.mdl");
					else if (final < 0.66)
						ent->model = H2_EffectModel ("models/flesh2.mdl");
					else
						ent->model = H2_EffectModel ("models/flesh3.mdl");
				}
				else if (h2_client.Effects[idx].ef.Chunk.type == THINGTYPE_BROWNSTONE)
				{
					if (final < 0.25)
						ent->model = H2_EffectModel ("models/schunk1.mdl");
					else if (final < 0.50)
						ent->model = H2_EffectModel ("models/schunk2.mdl");
					else if (final < 0.75)
						ent->model = H2_EffectModel ("models/schunk3.mdl");
					else
						ent->model = H2_EffectModel ("models/schunk4.mdl");
					ent->skinnum = 1;
				}
				else if ((h2_client.Effects[idx].ef.Chunk.type == THINGTYPE_CLAY) ||
						(h2_client.Effects[idx].ef.Chunk.type == THINGTYPE_BONE))
				{
					if (final < 0.25)
						ent->model = H2_EffectModel ("models/clshard1.mdl");
					else if (final < 0.50)
						ent->model = H2_EffectModel ("models/clshard2.mdl");
					else if (final < 0.75)
						ent->model = H2_EffectModel ("models/clshard3.mdl");
					else
						ent->model = H2_EffectModel ("models/clshard4.mdl");
					if (h2_client.Effects[idx].ef.Chunk.type == THINGTYPE_BONE)
					{
						ent->skinnum = 1;	/* bone skin is second */
					}
				}
				else if (h2_client.Effects[idx].ef.Chunk.type == THINGTYPE_LEAVES)
				{
					if (final < 0.33)
						ent->model = H2_EffectModel ("models/leafchk1.mdl");
					else if (final < 0.66)
						ent->model = H2_EffectModel ("models/leafchk2.mdl");
					else
						ent->model = H2_EffectModel ("models/leafchk3.mdl");
				}
				else if (h2_client.Effects[idx].ef.Chunk.type == THINGTYPE_HAY)
				{
					if (final < 0.33)
						ent->model = H2_EffectModel ("models/hay1.mdl");
					else if (final < 0.66)
						ent->model = H2_EffectModel ("models/hay2.mdl");
					else
						ent->model = H2_EffectModel ("models/hay3.mdl");
				}
				else if (h2_client.Effects[idx].ef.Chunk.type == THINGTYPE_CLOTH)
				{
					if (final < 0.33)
						ent->model = H2_EffectModel ("models/clthchk1.mdl");
					else if (final < 0.66)
						ent->model = H2_EffectModel ("models/clthchk2.mdl");
					else
						ent->model = H2_EffectModel ("models/clthchk3.mdl");
				}
				else if (h2_client.Effects[idx].ef.Chunk.type == THINGTYPE_WOOD_LEAF)
				{
					if (final < 0.14)
						ent->model = H2_EffectModel ("models/splnter1.mdl");
					else if (final < 0.28)
						ent->model = H2_EffectModel ("models/leafchk1.mdl");
					else if (final < 0.42)
						ent->model = H2_EffectModel ("models/splnter2.mdl");
					else if (final < 0.56)
						ent->model = H2_EffectModel ("models/leafchk2.mdl");
					else if (final < 0.70)
						ent->model = H2_EffectModel ("models/splnter3.mdl");
					else if (final < 0.84)
						ent->model = H2_EffectModel ("models/leafchk3.mdl");
					else
						ent->model = H2_EffectModel ("models/splnter4.mdl");
				}
				else if (h2_client.Effects[idx].ef.Chunk.type == THINGTYPE_WOOD_METAL)
				{
					if (final < 0.125)
						ent->model = H2_EffectModel ("models/splnter1.mdl");
					else if (final < 0.25)
						ent->model = H2_EffectModel ("models/metlchk1.mdl");
					else if (final < 0.375)
						ent->model = H2_EffectModel ("models/splnter2.mdl");
					else if (final < 0.50)
						ent->model = H2_EffectModel ("models/metlchk2.mdl");
					else if (final < 0.625)
						ent->model = H2_EffectModel ("models/splnter3.mdl");
					else if (final < 0.75)
						ent->model = H2_EffectModel ("models/metlchk3.mdl");
					else if (final < 0.875)
						ent->model = H2_EffectModel ("models/splnter4.mdl");
					else
						ent->model = H2_EffectModel ("models/metlchk4.mdl");
				}
				else if (h2_client.Effects[idx].ef.Chunk.type == THINGTYPE_WOOD_STONE)
				{
					if (final < 0.125)
						ent->model = H2_EffectModel ("models/splnter1.mdl");
					else if (final < 0.25)
						ent->model = H2_EffectModel ("models/schunk1.mdl");
					else if (final < 0.375)
						ent->model = H2_EffectModel ("models/splnter2.mdl");
					else if (final < 0.50)
						ent->model = H2_EffectModel ("models/schunk2.mdl");
					else if (final < 0.625)
						ent->model = H2_EffectModel ("models/splnter3.mdl");
					else if (final < 0.75)
						ent->model = H2_EffectModel ("models/schunk3.mdl");
					else if (final < 0.875)
						ent->model = H2_EffectModel ("models/splnter4.mdl");
					else
						ent->model = H2_EffectModel ("models/schunk4.mdl");
				}
				else if (h2_client.Effects[idx].ef.Chunk.type == THINGTYPE_METAL_STONE)
				{
					if (final < 0.125)
						ent->model = H2_EffectModel ("models/metlchk1.mdl");
					else if (final < 0.25)
						ent->model = H2_EffectModel ("models/schunk1.mdl");
					else if (final < 0.375)
						ent->model = H2_EffectModel ("models/metlchk2.mdl");
					else if (final < 0.50)
						ent->model = H2_EffectModel ("models/schunk2.mdl");
					else if (final < 0.625)
						ent->model = H2_EffectModel ("models/metlchk3.mdl");
					else if (final < 0.75)
						ent->model = H2_EffectModel ("models/schunk3.mdl");
					else if (final < 0.875)
						ent->model = H2_EffectModel ("models/metlchk4.mdl");
					else
						ent->model = H2_EffectModel ("models/schunk4.mdl");
				}
				else if (h2_client.Effects[idx].ef.Chunk.type == THINGTYPE_METAL_CLOTH)
				{
					if (final < 0.14)
						ent->model = H2_EffectModel ("models/metlchk1.mdl");
					else if (final < 0.28)
						ent->model = H2_EffectModel ("models/clthchk1.mdl");
					else if (final < 0.42)
						ent->model = H2_EffectModel ("models/metlchk2.mdl");
					else if (final < 0.56)
						ent->model = H2_EffectModel ("models/clthchk2.mdl");
					else if (final < 0.70)
						ent->model = H2_EffectModel ("models/metlchk3.mdl");
					else if (final < 0.84)
						ent->model = H2_EffectModel ("models/clthchk3.mdl");
					else
						ent->model = H2_EffectModel ("models/metlchk4.mdl");
				}
				else if (h2_client.Effects[idx].ef.Chunk.type == THINGTYPE_ICE)
				{
					ent->model = H2_EffectModel ("models/shard.mdl");
					ent->skinnum = 0;
					ent->frame = Q_rand() % 2;
					ent->drawflags |= DRF_TRANSLUCENT|MLS_ABSLIGHT;
					ent->abslight = 127;
				}
				else if (h2_client.Effects[idx].ef.Chunk.type == THINGTYPE_METEOR)
				{
					ent->model = H2_EffectModel ("models/tempmetr.mdl");
					ent->skinnum = 0;
				}
				else if (h2_client.Effects[idx].ef.Chunk.type == THINGTYPE_ACID)
				{	/* no spinning if possible... */
					ent->model = H2_EffectModel ("models/sucwp2p.mdl");
					ent->skinnum = 0;
				}
				else if (h2_client.Effects[idx].ef.Chunk.type == THINGTYPE_GREENFLESH)
				{	/* spider guts */
					if (final < 0.33)
						ent->model = H2_EffectModel ("models/sflesh1.mdl");
					else if (final < 0.66)
						ent->model = H2_EffectModel ("models/sflesh2.mdl");
					else
						ent->model = H2_EffectModel ("models/sflesh3.mdl");

					ent->skinnum = 0;
				}
				else/* if (cl.Effects[idx].ef.Chunk.type == THINGTYPE_GREYSTONE) */
				{
					if (final < 0.25)
						ent->model = H2_EffectModel ("models/schunk1.mdl");
					else if (final < 0.50)
						ent->model = H2_EffectModel ("models/schunk2.mdl");
					else if (final < 0.75)
						ent->model = H2_EffectModel ("models/schunk3.mdl");
					else
						ent->model = H2_EffectModel ("models/schunk4.mdl");
					ent->skinnum = 0;
				}
			}
			else
			{
				ImmediateFree = true;
				break;
			}
		}
		if (ImmediateFree) {
			for (i = 0 ; i < h2_client.Effects[idx].ef.Chunk.numChunks ; i++) {
				if (h2_client.Effects[idx].ef.Chunk.entity_index[i] == -1)
					break;
				FreeEffectEntity(h2_client.Effects[idx].ef.Chunk.entity_index[i]);
			}
			break;
		}

		for (i = 0 ; i < 3 ; i++)
		{
			h2_client.Effects[idx].ef.Chunk.avel[i][0] = (Q_rand() % 850) - 425;
			h2_client.Effects[idx].ef.Chunk.avel[i][1] = (Q_rand() % 850) - 425;
			h2_client.Effects[idx].ef.Chunk.avel[i][2] = (Q_rand() % 850) - 425;
		}

		break;

	default:
		Host_Error ("%s: bad type", __func__);
	}

	if (ImmediateFree)
	{
		h2_client.Effects[idx].type = CE_NONE;
	}
}

void H2_CL_EndEffect (void)
{
	int		idx;

	idx = H2_MSG_ReadByte();

	CL_FreeEffect(idx);
}

static void CL_LinkEntity (entity_t *ent)
{
	if (cl_numvisedicts < MAX_VISEDICTS)
	{
		cl_visedicts[cl_numvisedicts] = *ent;
		cl_visedicts[cl_numvisedicts++].motion_id = MOTION_OWN + (int)(ent - EffectEntities);
	}
}

void H2_CL_UpdateEffects (void)
{
	int		i;
	int		idx, cur_frame;
	vec3_t		mymin, mymax;
	float		frametime;
/* edict_t		test; */
/* trace_t		trace; */
	vec3_t		org, org2, alldir, snow_org;
	int		x_dir, y_dir;
	entity_t	*ent;
	float		distance, smoketime;

	if (cls.state < ca_connected)
		return;

	frametime = cl.time - cl.oldtime;
	if (!frametime)
		return;
/* Con_Printf("Here at %f\n",cl.time); */

	for (idx = 0 ; idx < MAX_EFFECTS ; idx++)
	{
		if (!h2_client.Effects[idx].type)
			continue;

		switch (h2_client.Effects[idx].type)
		{
		case CE_RAIN:
			org[0] = h2_client.Effects[idx].ef.Rain.min_org[0];
			org[1] = h2_client.Effects[idx].ef.Rain.min_org[1];
			org[2] = h2_client.Effects[idx].ef.Rain.max_org[2];

			org2[0] = h2_client.Effects[idx].ef.Rain.e_size[0];
			org2[1] = h2_client.Effects[idx].ef.Rain.e_size[1];
			org2[2] = h2_client.Effects[idx].ef.Rain.e_size[2];

			x_dir = h2_client.Effects[idx].ef.Rain.dir[0];
			y_dir = h2_client.Effects[idx].ef.Rain.dir[1];

			h2_client.Effects[idx].ef.Rain.next_time += frametime;
			if (h2_client.Effects[idx].ef.Rain.next_time >= h2_client.Effects[idx].ef.Rain.wait)
			{
				H2_R_RainEffect(org, org2, x_dir, y_dir, h2_client.Effects[idx].ef.Rain.color,
								h2_client.Effects[idx].ef.Rain.count);
				h2_client.Effects[idx].ef.Rain.next_time = 0;
			}
			break;

		case CE_SNOW:
			VectorCopy(h2_client.Effects[idx].ef.Rain.min_org, org);
			VectorCopy(h2_client.Effects[idx].ef.Rain.max_org, org2);
			VectorCopy(h2_client.Effects[idx].ef.Rain.dir, alldir);

			VectorAdd(org, org2, snow_org);

			snow_org[0] *= 0.5;
			snow_org[1] *= 0.5;
			snow_org[2] *= 0.5;

			snow_org[2] = r_origin[2];

			VectorSubtract(snow_org, r_origin, snow_org);

			distance = VectorNormalize(snow_org);

			h2_client.Effects[idx].ef.Rain.next_time += frametime;
			/* jfm:  fixme, check distance to player first */
			if (h2_client.Effects[idx].ef.Rain.next_time >= 0.10 && distance < 1024)
			{
				H2_R_SnowEffect(org, org2, h2_client.Effects[idx].ef.Rain.flags, alldir,
								h2_client.Effects[idx].ef.Rain.count);

				h2_client.Effects[idx].ef.Rain.next_time = 0;
			}
			break;

		case CE_FOUNTAIN:
			mymin[0] = (-3 * h2_client.Effects[idx].ef.Fountain.vright[0] * h2_client.Effects[idx].ef.Fountain.movedir[0]) +
				   (-3 * h2_client.Effects[idx].ef.Fountain.vforward[0] * h2_client.Effects[idx].ef.Fountain.movedir[1]) +
				   (2 * h2_client.Effects[idx].ef.Fountain.vup[0] * h2_client.Effects[idx].ef.Fountain.movedir[2]);
			mymin[1] = (-3 * h2_client.Effects[idx].ef.Fountain.vright[1] * h2_client.Effects[idx].ef.Fountain.movedir[0]) +
				   (-3 * h2_client.Effects[idx].ef.Fountain.vforward[1] * h2_client.Effects[idx].ef.Fountain.movedir[1]) +
				   (2 * h2_client.Effects[idx].ef.Fountain.vup[1] * h2_client.Effects[idx].ef.Fountain.movedir[2]);
			mymin[2] = (-3 * h2_client.Effects[idx].ef.Fountain.vright[2] * h2_client.Effects[idx].ef.Fountain.movedir[0]) +
				   (-3 * h2_client.Effects[idx].ef.Fountain.vforward[2] * h2_client.Effects[idx].ef.Fountain.movedir[1]) +
				   (2 * h2_client.Effects[idx].ef.Fountain.vup[2] * h2_client.Effects[idx].ef.Fountain.movedir[2]);
			mymin[0] *= 15;
			mymin[1] *= 15;
			mymin[2] *= 15;

			mymax[0] = (3 * h2_client.Effects[idx].ef.Fountain.vright[0] * h2_client.Effects[idx].ef.Fountain.movedir[0]) +
				   (3 * h2_client.Effects[idx].ef.Fountain.vforward[0] * h2_client.Effects[idx].ef.Fountain.movedir[1]) +
				   (10 * h2_client.Effects[idx].ef.Fountain.vup[0] * h2_client.Effects[idx].ef.Fountain.movedir[2]);
			mymax[1] = (3 * h2_client.Effects[idx].ef.Fountain.vright[1] * h2_client.Effects[idx].ef.Fountain.movedir[0]) +
				   (3 * h2_client.Effects[idx].ef.Fountain.vforward[1] * h2_client.Effects[idx].ef.Fountain.movedir[1]) +
				   (10 * h2_client.Effects[idx].ef.Fountain.vup[1] * h2_client.Effects[idx].ef.Fountain.movedir[2]);
			mymax[2] = (3 * h2_client.Effects[idx].ef.Fountain.vright[2] * h2_client.Effects[idx].ef.Fountain.movedir[0]) +
				   (3 * h2_client.Effects[idx].ef.Fountain.vforward[2] * h2_client.Effects[idx].ef.Fountain.movedir[1]) +
				   (10 * h2_client.Effects[idx].ef.Fountain.vup[2] * h2_client.Effects[idx].ef.Fountain.movedir[2]);
			mymax[0] *= 15;
			mymax[1] *= 15;
			mymax[2] *= 15;

			H2_R_RunParticleEffect2 (h2_client.Effects[idx].ef.Fountain.pos, mymin, mymax,
						h2_client.Effects[idx].ef.Fountain.color, h2_pt_fastgrav,
						h2_client.Effects[idx].ef.Fountain.cnt);

			/*
			memset(&test, 0, sizeof(test));
			trace = SV_Move (cl.Effects[idx].ef.Fountain.pos, mymin, mymax, mymin, false, &test);
			Con_Printf("Fraction is %f\n", trace.fraction);
			*/
			break;

		case CE_QUAKE:
			H2_R_RunQuakeEffect (h2_client.Effects[idx].ef.Quake.origin,
						h2_client.Effects[idx].ef.Quake.radius);
			break;

		case CE_WHITE_SMOKE:
		case CE_GREEN_SMOKE:
		case CE_GREY_SMOKE:
		case CE_RED_SMOKE:
		case CE_SLOW_WHITE_SMOKE:
		case CE_TELESMK1:
		case CE_TELESMK2:
		case CE_GHOST:
		case CE_REDCLOUD:
		case CE_FLAMESTREAM:
		case CE_ACID_MUZZFL:
		case CE_FLAMEWALL:
		case CE_FLAMEWALL2:
		case CE_ONFIRE:
			h2_client.Effects[idx].ef.Smoke.time_amount += frametime;
			ent = &EffectEntities[h2_client.Effects[idx].ef.Smoke.entity_index];

			smoketime = h2_client.Effects[idx].ef.Smoke.framelength;
			if (!smoketime)
				smoketime = HX_FRAME_TIME;

			ent->origin[0] += (frametime/smoketime) * h2_client.Effects[idx].ef.Smoke.velocity[0];
			ent->origin[1] += (frametime/smoketime) * h2_client.Effects[idx].ef.Smoke.velocity[1];
			ent->origin[2] += (frametime/smoketime) * h2_client.Effects[idx].ef.Smoke.velocity[2];

			while (h2_client.Effects[idx].ef.Smoke.time_amount >= smoketime)
			{
				ent->frame++;
				h2_client.Effects[idx].ef.Smoke.time_amount -= smoketime;
			}

			if (ent->frame >= H2_FRAMES(ent))
			{
				CL_FreeEffect(idx);
			}
			else
			{
				CL_LinkEntity(ent);
			}

			break;

		/* Just go through animation and then remove */
		case CE_SM_WHITE_FLASH:
		case CE_YELLOWRED_FLASH:
		case CE_BLUESPARK:
		case CE_YELLOWSPARK:
		case CE_SM_CIRCLE_EXP:
		case CE_BG_CIRCLE_EXP:
		case CE_SM_EXPLOSION:
		case CE_LG_EXPLOSION:
		case CE_FLOOR_EXPLOSION:
		case CE_FLOOR_EXPLOSION3:
		case CE_BLUE_EXPLOSION:
		case CE_REDSPARK:
		case CE_GREENSPARK:
		case CE_ICEHIT:
		case CE_MEDUSA_HIT:
		case CE_MEZZO_REFLECT:
		case CE_FLOOR_EXPLOSION2:
		case CE_XBOW_EXPLOSION:
		case CE_NEW_EXPLOSION:
		case CE_MAGIC_MISSILE_EXPLOSION:
		case CE_BONE_EXPLOSION:
		case CE_BLDRN_EXPL:
		case CE_BRN_BOUNCE:
		case CE_ACID_HIT:
		case CE_ACID_SPLAT:
		case CE_ACID_EXPL:
		case CE_LBALL_EXPL:
		case CE_FBOOM:
		case CE_BOMB:
		case CE_FIREWALL_SMALL:
		case CE_FIREWALL_MEDIUM:
		case CE_FIREWALL_LARGE:
			h2_client.Effects[idx].ef.Smoke.time_amount += frametime;
			ent = &EffectEntities[h2_client.Effects[idx].ef.Smoke.entity_index];

			if (h2_client.Effects[idx].type != CE_BG_CIRCLE_EXP)
			{
				while (h2_client.Effects[idx].ef.Smoke.time_amount >= HX_FRAME_TIME)
				{
					ent->frame++;
					h2_client.Effects[idx].ef.Smoke.time_amount -= HX_FRAME_TIME;
				}
			}
			else
			{
				while (h2_client.Effects[idx].ef.Smoke.time_amount >= HX_FRAME_TIME * 2)
				{
					ent->frame++;
					h2_client.Effects[idx].ef.Smoke.time_amount -= HX_FRAME_TIME * 2;
				}
			}
			if (ent->frame >= H2_FRAMES(ent))
			{
				CL_FreeEffect(idx);
			}
			else
			{
				CL_LinkEntity(ent);
			}
			break;

		case CE_LSHOCK:
			ent = &EffectEntities[h2_client.Effects[idx].ef.Smoke.entity_index];
			if (ent->skinnum == 0)
				ent->skinnum = 1;
			else if (ent->skinnum == 1)
				ent->skinnum = 0;
			ent->scale -= 10;
			if (ent->scale <= 10)
			{
				CL_FreeEffect(idx);
			}
			else
			{
				CL_LinkEntity(ent);
			}
			break;

		/* Go forward then backward through animation then remove */
		case CE_WHITE_FLASH:
		case CE_BLUE_FLASH:
		case CE_SM_BLUE_FLASH:
		case CE_RED_FLASH:
			h2_client.Effects[idx].ef.Flash.time_amount += frametime;
			ent = &EffectEntities[h2_client.Effects[idx].ef.Flash.entity_index];

			while (h2_client.Effects[idx].ef.Flash.time_amount >= HX_FRAME_TIME)
			{
				if (!h2_client.Effects[idx].ef.Flash.reverse)
				{
					if (ent->frame >= H2_FRAMES(ent)-1)
					{
					/* Ran through forward animation */
						h2_client.Effects[idx].ef.Flash.reverse = 1;
						ent->frame--;
					}
					else
						ent->frame++;
				}
				else
				{
					ent->frame--;
				}

				h2_client.Effects[idx].ef.Flash.time_amount -= HX_FRAME_TIME;
			}

			if ((ent->frame <= 0) && (h2_client.Effects[idx].ef.Flash.reverse))
			{
				CL_FreeEffect(idx);
			}
			else
			{
				CL_LinkEntity(ent);
			}
			break;

		case CE_RIDER_DEATH: {
			float sinval, cosval;
			h2_client.Effects[idx].ef.RD.time_amount += frametime;
			if (h2_client.Effects[idx].ef.RD.time_amount >= 1)
			{
				h2_client.Effects[idx].ef.RD.stage++;
				h2_client.Effects[idx].ef.RD.time_amount -= 1;
			}

			VectorCopy(h2_client.Effects[idx].ef.RD.origin, org);
			H2_SinCosrad(h2_client.Effects[idx].ef.RD.time_amount * 2 * M_PI, &sinval, &cosval);
			org[0] += sinval * 30;
			org[1] += cosval * 30;

			if (h2_client.Effects[idx].ef.RD.stage <= 6)
			{
			/* RiderParticle(cl.Effects[idx].ef.RD.stage + 1, cl.Effects[idx].ef.RD.origin); */
				H2_RiderParticle(h2_client.Effects[idx].ef.RD.stage + 1, org);
			}
			else
			{
				/* To set the rider's origin point for the particles */
				H2_RiderParticle(0, org);
				if (h2_client.Effects[idx].ef.RD.stage == 7)
				{
					cl.cshifts[CSHIFT_BONUS].destcolor[0] = 255;
					cl.cshifts[CSHIFT_BONUS].destcolor[1] = 255;
					cl.cshifts[CSHIFT_BONUS].destcolor[2] = 255;
					cl.cshifts[CSHIFT_BONUS].percent = 256;
				}
				else if (h2_client.Effects[idx].ef.RD.stage > 13)
				{
				/* cl.Effects[idx].ef.RD.stage = 0; */
					CL_FreeEffect(idx);
				}
			} }
			break;

		case CE_GRAVITYWELL: {
			float sinval, cosval;
			h2_client.Effects[idx].ef.RD.time_amount += frametime*2;
			if (h2_client.Effects[idx].ef.RD.time_amount >= 1)
				h2_client.Effects[idx].ef.RD.time_amount -= 1;

			VectorCopy(h2_client.Effects[idx].ef.RD.origin, org);
			H2_SinCosrad(h2_client.Effects[idx].ef.RD.time_amount * 2 * M_PI, &sinval, &cosval);
			org[0] += sinval * 30;
			org[1] += cosval * 30;

			if (h2_client.Effects[idx].ef.RD.lifetime < cl.time)
			{
				CL_FreeEffect(idx);
			}
			else
			{
				H2_GravityWellParticle(Q_rand() % 8, org, h2_client.Effects[idx].ef.RD.color);
			} }
			break;

		case CE_TELEPORTERPUFFS:
			h2_client.Effects[idx].ef.Teleporter.time_amount += frametime;
			smoketime = h2_client.Effects[idx].ef.Teleporter.framelength;

			ent = &EffectEntities[h2_client.Effects[idx].ef.Teleporter.entity_index[0]];
			while (h2_client.Effects[idx].ef.Teleporter.time_amount >= HX_FRAME_TIME)
			{
				ent->frame++;
				h2_client.Effects[idx].ef.Teleporter.time_amount -= HX_FRAME_TIME;
			}
			cur_frame = ent->frame;

			if (cur_frame >= H2_FRAMES(ent))
			{
				CL_FreeEffect(idx);
				break;
			}

			for (i = 0 ; i < 8 ; ++i)
			{
				ent = &EffectEntities[h2_client.Effects[idx].ef.Teleporter.entity_index[i]];

				ent->origin[0] += (frametime/smoketime) * h2_client.Effects[idx].ef.Teleporter.velocity[i][0];
				ent->origin[1] += (frametime/smoketime) * h2_client.Effects[idx].ef.Teleporter.velocity[i][1];
				ent->origin[2] += (frametime/smoketime) * h2_client.Effects[idx].ef.Teleporter.velocity[i][2];
				ent->frame = cur_frame;

				CL_LinkEntity(ent);
			}
			break;

		case CE_TELEPORTERBODY:
			h2_client.Effects[idx].ef.Teleporter.time_amount += frametime;
			smoketime = h2_client.Effects[idx].ef.Teleporter.framelength;

			ent = &EffectEntities[h2_client.Effects[idx].ef.Teleporter.entity_index[0]];
			while (h2_client.Effects[idx].ef.Teleporter.time_amount >= HX_FRAME_TIME)
			{
				ent->scale -= 15;
				h2_client.Effects[idx].ef.Teleporter.time_amount -= HX_FRAME_TIME;
			}

			ent = &EffectEntities[h2_client.Effects[idx].ef.Teleporter.entity_index[0]];
			ent->angles[1] += 45;

			if (ent->scale <= 10)
			{
				CL_FreeEffect(idx);
			}
			else
			{
				CL_LinkEntity(ent);
			}
			break;

		case CE_BONESHARD:
		case CE_BONESHRAPNEL:
			h2_client.Effects[idx].ef.Missile.time_amount += frametime;
			ent = &EffectEntities[h2_client.Effects[idx].ef.Missile.entity_index];

		/* ent->angles[0] = cl.Effects[idx].ef.Missile.angle[0]; */
		/* ent->angles[1] = cl.Effects[idx].ef.Missile.angle[1]; */
		/* ent->angles[2] = cl.Effects[idx].ef.Missile.angle[2]; */

			ent->angles[0] += frametime * h2_client.Effects[idx].ef.Missile.avelocity[0];
			ent->angles[1] += frametime * h2_client.Effects[idx].ef.Missile.avelocity[1];
			ent->angles[2] += frametime * h2_client.Effects[idx].ef.Missile.avelocity[2];

			ent->origin[0] += frametime * h2_client.Effects[idx].ef.Missile.velocity[0];
			ent->origin[1] += frametime * h2_client.Effects[idx].ef.Missile.velocity[1];
			ent->origin[2] += frametime * h2_client.Effects[idx].ef.Missile.velocity[2];

			CL_LinkEntity(ent);
			break;

		case CE_CHUNK:
			h2_client.Effects[idx].ef.Chunk.time_amount -= frametime;
			if (h2_client.Effects[idx].ef.Chunk.time_amount < 0)
			{
				CL_FreeEffect(idx);
			}
			else
			{
				for (i = 0 ; i < h2_client.Effects[idx].ef.Chunk.numChunks ; i++)
				{
					vec3_t		oldorg;
					mleaf_t		*l;
					int		moving = 1;

					ent = &EffectEntities[h2_client.Effects[idx].ef.Chunk.entity_index[i]];

					VectorCopy(ent->origin, oldorg);

					ent->origin[0] += frametime * h2_client.Effects[idx].ef.Chunk.velocity[i][0];
					ent->origin[1] += frametime * h2_client.Effects[idx].ef.Chunk.velocity[i][1];
					ent->origin[2] += frametime * h2_client.Effects[idx].ef.Chunk.velocity[i][2];

					l = Mod_PointInLeaf (cl.worldmodel, ent->origin);
					if (l->contents != CONTENTS_EMPTY) /* || in_solid == true */
					{	/* bouncing prolly won't work... */
						VectorCopy(oldorg, ent->origin);

						h2_client.Effects[idx].ef.Chunk.velocity[i][0] = 0;
						h2_client.Effects[idx].ef.Chunk.velocity[i][1] = 0;
						h2_client.Effects[idx].ef.Chunk.velocity[i][2] = 0;

						moving = 0;
					}
					else
					{
						ent->angles[0] += frametime * h2_client.Effects[idx].ef.Chunk.avel[i%3][0];
						ent->angles[1] += frametime * h2_client.Effects[idx].ef.Chunk.avel[i%3][1];
						ent->angles[2] += frametime * h2_client.Effects[idx].ef.Chunk.avel[i%3][2];
					}

					if (h2_client.Effects[idx].ef.Chunk.time_amount < frametime * 3)
					{	/* chunk leaves in 3 frames */
						ent->scale *= .7;
					}

					CL_LinkEntity(ent);

					h2_client.Effects[idx].ef.Chunk.velocity[i][2] -= frametime * 500; /* apply gravity */

					switch (h2_client.Effects[idx].ef.Chunk.type)
					{
					case THINGTYPE_GREYSTONE:
						break;
					case THINGTYPE_WOOD:
						break;
					case THINGTYPE_METAL:
						break;
					case THINGTYPE_FLESH:
						if (moving)
							H2_R_RocketTrail (oldorg, ent->origin, 17);
						break;
					case THINGTYPE_FIRE:
						break;
					case THINGTYPE_CLAY:
					case THINGTYPE_BONE:
						break;
					case THINGTYPE_LEAVES:
						break;
					case THINGTYPE_HAY:
						break;
					case THINGTYPE_BROWNSTONE:
						break;
					case THINGTYPE_CLOTH:
						break;
					case THINGTYPE_WOOD_LEAF:
						break;
					case THINGTYPE_WOOD_METAL:
						break;
					case THINGTYPE_WOOD_STONE:
						break;
					case THINGTYPE_METAL_STONE:
						break;
					case THINGTYPE_METAL_CLOTH:
						break;
					case THINGTYPE_WEBS:
						break;
					case THINGTYPE_GLASS:
						break;
					case THINGTYPE_ICE:
						if (moving)
							H2_R_RocketTrail (oldorg, ent->origin, rt_ice);
						break;
					case THINGTYPE_CLEARGLASS:
						break;
					case THINGTYPE_REDGLASS:
						break;
					case THINGTYPE_ACID:
						if (moving)
							H2_R_RocketTrail (oldorg, ent->origin, rt_acidball);
						break;
					case THINGTYPE_METEOR:
						H2_R_RocketTrail (oldorg, ent->origin, 1);
						break;
					case THINGTYPE_GREENFLESH:
						if (moving)
							H2_R_RocketTrail (oldorg, ent->origin, rt_acidball);
						break;
					}
				}
			}
			break;
		}
	}
}

/* NewEffectEntity */

static int NewEffectEntity (void)
{
	entity_t	*ent;
	int		counter;

	if (cl_numvisedicts == MAX_VISEDICTS)
		return -1;

	if (EffectEntityCount == MAX_EFFECT_ENTITIES)
		return -1;

	for (counter = 0 ; counter < MAX_EFFECT_ENTITIES ; counter++)
	{
		if (!EntityUsed[counter])
			break;
	}

	EntityUsed[counter] = true;
	EffectEntityCount++;
	ent = &EffectEntities[counter];
	memset(ent, 0, sizeof(*ent));
	ent->colormap = vid.colormap;

	return counter;
}

static void FreeEffectEntity (int idx)
{
	if (idx < 0 || !EntityUsed[idx])	/* (there was none left for it) */
		return;
	EntityUsed[idx] = false;
	EffectEntityCount--;
}

#define MAX_STREAMS			32
#define MAX_STREAM_ENTITIES		128
#define STREAM_ATTACHED			16
#define STREAM_TRANSLUCENT		32

#define	H2_TE_SPIKE			0
#define	H2_TE_SUPERSPIKE			1
#define	H2_TE_GUNSHOT			2
#define	H2_TE_EXPLOSION			3
/* #define	TE_TAREXPLOSION			4 */
#define	H2_TE_LIGHTNING1			5
#define	H2_TE_LIGHTNING2			6
#define	H2_TE_WIZSPIKE			7
#define	H2_TE_KNIGHTSPIKE			8
#define	H2_TE_LIGHTNING3			9
#define	H2_TE_LAVASPLASH			10
#define	H2_TE_TELEPORT			11
/* #define TE_EXPLOSION2			12 */
#define TE_STREAM_CHAIN			25
#define TE_STREAM_SUNSTAFF1		26
#define TE_STREAM_SUNSTAFF2		27
#define TE_STREAM_LIGHTNING		28
#define TE_STREAM_COLORBEAM		29
#define TE_STREAM_ICECHUNKS		30
#define TE_STREAM_GAZE			31
#define TE_STREAM_FAMINE		32
#define TE_STREAM_LIGHTNING_SMALL	24

/* TYPES ------------------------------------------------------------------- */

typedef struct
{
	int	type;
	int	entity;
	int	tag;
	int	flags;
	int	skin;
	struct model_s *models[4];
	vec3_t	source;
	vec3_t	dest;
	vec3_t	offset;
	float	endTime;
	float	lastTrailTime;
} stream_t;

/* EXTERNAL FUNCTION PROTOTYPES -------------------------------------------- */

/* PUBLIC FUNCTION PROTOTYPES ---------------------------------------------- */

/* PRIVATE FUNCTION PROTOTYPES --------------------------------------------- */

static void ParseStream(int type);
static stream_t *NewStream(int ent, int tag);
static entity_t *NewStreamEntity(void);

/* EXTERNAL DATA DECLARATIONS ---------------------------------------------- */

/* PUBLIC DATA DEFINITIONS ------------------------------------------------- */

/* PRIVATE DATA DEFINITIONS ------------------------------------------------ */

static stream_t cl_Streams[MAX_STREAMS];
static int StreamEntityCount;
/* static sfx_t *cl_sfx_wizhit; */
/* static sfx_t *cl_sfx_knighthit; */
static sfx_t *h2_cl_sfx_tink1;
static sfx_t *h2_cl_sfx_ric1;
static sfx_t *h2_cl_sfx_ric2;
static sfx_t *h2_cl_sfx_ric3;
static sfx_t *h2_cl_sfx_r_exp3;

/* CODE -------------------------------------------------------------------- */

/* CL_InitTEnts */

void H2_CL_InitTEnts(void)
{
	h2_cl_sfx_tink1 = S_PrecacheSound ("weapons/tink1.wav");
	h2_cl_sfx_ric1 = S_PrecacheSound ("weapons/ric1.wav");
	h2_cl_sfx_ric2 = S_PrecacheSound ("weapons/ric2.wav");
	h2_cl_sfx_ric3 = S_PrecacheSound ("weapons/ric3.wav");
	h2_cl_sfx_r_exp3 = S_PrecacheSound ("weapons/r_exp3.wav");
}

/* CL_ClearTEnts */

void H2_CL_ClearTEnts(void)
{
	memset(cl_Streams, 0, sizeof(cl_Streams));
}

/* CL_ParseTEnt */

void H2_CL_ParseTEnt(void)
{
	int type;
	vec3_t pos;
	dlight_t *dl;
	int rnd;
/* int colorStart, colorLength; */

	type = H2_MSG_ReadByte();
	switch (type)
	{
	case H2_TE_WIZSPIKE:	/* spike hitting wall */
		pos[0] = H2_MSG_ReadCoord ();
		pos[1] = H2_MSG_ReadCoord ();
		pos[2] = H2_MSG_ReadCoord ();
		H2_R_RunParticleEffect (pos, vec3_origin, 20, 30);
/* S_StartSound (-1, 0, cl_sfx_wizhit, pos, 1, 1); */
		break;

	case H2_TE_KNIGHTSPIKE:	/* spike hitting wall */
		pos[0] = H2_MSG_ReadCoord ();
		pos[1] = H2_MSG_ReadCoord ();
		pos[2] = H2_MSG_ReadCoord ();
		H2_R_RunParticleEffect (pos, vec3_origin, 226, 20);
/* S_StartSound (-1, 0, cl_sfx_knighthit, pos, 1, 1); */
		break;

	case H2_TE_SPIKE:		/* spike hitting wall */
		pos[0] = H2_MSG_ReadCoord ();
		pos[1] = H2_MSG_ReadCoord ();
		pos[2] = H2_MSG_ReadCoord ();
		H2_R_RunParticleEffect (pos, vec3_origin, 0, 10);
		if (Q_rand() % 5)
			S_StartSound (-1, 0, h2_cl_sfx_tink1, pos, 1, 1);
		else
		{
			rnd = Q_rand() & 3;
			if (rnd == 1)
				S_StartSound (-1, 0, h2_cl_sfx_ric1, pos, 1, 1);
			else if (rnd == 2)
				S_StartSound (-1, 0, h2_cl_sfx_ric2, pos, 1, 1);
			else
				S_StartSound (-1, 0, h2_cl_sfx_ric3, pos, 1, 1);
		}
		break;

	case H2_TE_SUPERSPIKE:	/* super spike hitting wall */
		pos[0] = H2_MSG_ReadCoord ();
		pos[1] = H2_MSG_ReadCoord ();
		pos[2] = H2_MSG_ReadCoord ();
		H2_R_RunParticleEffect (pos, vec3_origin, 0, 20);

		if (Q_rand() % 5)
			S_StartSound (-1, 0, h2_cl_sfx_tink1, pos, 1, 1);
		else
		{
			rnd = Q_rand() & 3;
			if (rnd == 1)
				S_StartSound (-1, 0, h2_cl_sfx_ric1, pos, 1, 1);
			else if (rnd == 2)
				S_StartSound (-1, 0, h2_cl_sfx_ric2, pos, 1, 1);
			else
				S_StartSound (-1, 0, h2_cl_sfx_ric3, pos, 1, 1);
		}
		break;

	case H2_TE_GUNSHOT:	/* bullet hitting wall */
		pos[0] = H2_MSG_ReadCoord ();
		pos[1] = H2_MSG_ReadCoord ();
		pos[2] = H2_MSG_ReadCoord ();
		H2_R_RunParticleEffect (pos, vec3_origin, 0, 20);
		break;

	case H2_TE_EXPLOSION:	/* rocket explosion */
		pos[0] = H2_MSG_ReadCoord ();
		pos[1] = H2_MSG_ReadCoord ();
		pos[2] = H2_MSG_ReadCoord ();
		H2_R_ParticleExplosion (pos);
	/* break;	// why was this here??? */
		dl = CL_AllocDlight (0);
		VectorCopy (pos, dl->origin);
		dl->radius = 350;
		dl->die = 0.5;
		dl->decay = 300;
		S_StartSound (-1, 0, h2_cl_sfx_r_exp3, pos, 1, 1);
		break;

	case H2_TE_LIGHTNING1:
	case H2_TE_LIGHTNING2:
	case H2_TE_LIGHTNING3:
		H2_MSG_ReadShort();
		H2_MSG_ReadCoord();
		H2_MSG_ReadCoord();
		H2_MSG_ReadCoord();
		H2_MSG_ReadCoord();
		H2_MSG_ReadCoord();
		H2_MSG_ReadCoord();
		break;

	case TE_STREAM_CHAIN:
	case TE_STREAM_SUNSTAFF1:
	case TE_STREAM_SUNSTAFF2:
	case TE_STREAM_LIGHTNING:
	case TE_STREAM_LIGHTNING_SMALL:
	case TE_STREAM_COLORBEAM:
	case TE_STREAM_ICECHUNKS:
	case TE_STREAM_GAZE:
	case TE_STREAM_FAMINE:
		ParseStream(type);
		break;

	case H2_TE_LAVASPLASH:
		pos[0] = H2_MSG_ReadCoord ();
		pos[1] = H2_MSG_ReadCoord ();
		pos[2] = H2_MSG_ReadCoord ();
		H2_R_LavaSplash (pos);
		break;

	case H2_TE_TELEPORT:
		pos[0] = H2_MSG_ReadCoord ();
		pos[1] = H2_MSG_ReadCoord ();
		pos[2] = H2_MSG_ReadCoord ();
		H2_R_TeleportSplash (pos);
		break;
	default:
		Sys_Error ("%s: bad type", __func__);
	}
}

/* ParseStream */

static void ParseStream(int type)
{
	int	ent, tag, flags, skin;
	vec3_t	source, dest;
	float	duration;
	stream_t	*stream;
	model_t	*models[4];

	ent = H2_MSG_ReadShort();
	flags = H2_MSG_ReadByte();
	tag = flags&15;
	duration = (float)H2_MSG_ReadByte()*0.05;
	skin = 0;
	if (type == TE_STREAM_COLORBEAM)
		skin = H2_MSG_ReadByte();
	source[0] = H2_MSG_ReadCoord();
	source[1] = H2_MSG_ReadCoord();
	source[2] = H2_MSG_ReadCoord();
	dest[0] = H2_MSG_ReadCoord();
	dest[1] = H2_MSG_ReadCoord();
	dest[2] = H2_MSG_ReadCoord();

	models[1] = models[2] = models[3] = NULL;
	switch (type)
	{
	case TE_STREAM_CHAIN:
		models[0] = H2_EffectModel ("models/stchain.mdl");
		break;
	case TE_STREAM_SUNSTAFF1:
		models[0] = H2_EffectModel ("models/stsunsf1.mdl");
		models[1] = H2_EffectModel ("models/stsunsf2.mdl");
		models[2] = H2_EffectModel ("models/stsunsf3.mdl");
		models[3] = H2_EffectModel ("models/stsunsf4.mdl");
		break;
	case TE_STREAM_SUNSTAFF2:
		models[0] = H2_EffectModel ("models/stsunsf5.mdl");
		models[2] = H2_EffectModel ("models/stsunsf3.mdl");
		models[3] = H2_EffectModel ("models/stsunsf4.mdl");
		break;
	case TE_STREAM_LIGHTNING:
		models[0] = H2_EffectModel ("models/stlghtng.mdl");
/* duration *= 2; */
		break;
	case TE_STREAM_LIGHTNING_SMALL:
		models[0] = H2_EffectModel ("models/stltng2.mdl");
/* duration *= 2; */
		break;
	case TE_STREAM_FAMINE:
		models[0] = H2_EffectModel ("models/fambeam.mdl");
		break;
	case TE_STREAM_COLORBEAM:
		models[0] = H2_EffectModel ("models/stclrbm.mdl");
		break;
	case TE_STREAM_ICECHUNKS:
		models[0] = H2_EffectModel ("models/stice.mdl");
		break;
	case TE_STREAM_GAZE:
		models[0] = H2_EffectModel ("models/stmedgaz.mdl");
		break;
	default:
		models[0] = NULL;
		break;
	}
	if (models[0] == NULL)
		Sys_Error("%s: bad type", __func__);

	if ((stream = NewStream(ent, tag)) == NULL)
	{
		Con_Printf("stream list overflow\n");
		return;
	}
	stream->type = type;
	stream->tag = tag;
	stream->flags = flags;
	stream->entity = ent;
	stream->skin = skin;
	stream->models[0] = models[0];
	stream->models[1] = models[1];
	stream->models[2] = models[2];
	stream->models[3] = models[3];
	stream->endTime = cl.time+duration;
	stream->lastTrailTime = 0;
	VectorCopy(source, stream->source);
	VectorCopy(dest, stream->dest);
	if (flags & STREAM_ATTACHED)
	{
		VectorSubtract(source, cl_entities[ent].origin, stream->offset);
	}
}

/* NewStream */

static stream_t *NewStream(int ent, int tag)
{
	stream_t	*stream;
	int	i;

	/* Search for a stream with matching entity and tag */
	for (i = 0, stream = cl_Streams; i < MAX_STREAMS; i++, stream++)
	{
		if (stream->entity == ent && stream->tag == tag)
			return stream;
	}
	/* Search for a free stream */
	for (i = 0, stream = cl_Streams; i < MAX_STREAMS; i++, stream++)
	{
		if (!stream->models[0] || stream->endTime < cl.time)
			return stream;
	}
	return NULL;
}

/* CL_UpdateTEnts */

void H2_CL_UpdateTEnts(void)
{
	int	i, j, offset;
	stream_t	*stream;
	vec3_t		dist, org;
	float		d;
	entity_t	*ent;
	float	yaw, pitch, forward;

	/* Update streams */
	StreamEntityCount = 0;
	for (i = 0, stream = cl_Streams; i < MAX_STREAMS; i++, stream++)
	{
		if (!stream->models[0])/* || stream->endTime < cl.time) */
		{ /* Inactive */
			continue;
		}
		if (stream->endTime < cl.time)
		{ /* Inactive */
			if (stream->type != TE_STREAM_LIGHTNING && stream->type != TE_STREAM_LIGHTNING_SMALL)
				continue;
			else if (stream->endTime + 0.25 < cl.time)
				continue;
		}

		if (stream->flags & STREAM_ATTACHED && stream->endTime >= cl.time)
		{ /* Attach the start position to owner */
			VectorAdd(cl_entities[stream->entity].origin, stream->offset, stream->source);
		}

		VectorSubtract(stream->dest, stream->source, dist);
		if (dist[1] == 0 && dist[0] == 0)
		{
			yaw = 0;
			if (dist[2] > 0)
				pitch = 90;
			else	pitch = 270;
		}
		else
		{
			yaw = (int)(atan2(dist[1], dist[0])*180/M_PI);
			if (yaw < 0)
				yaw += 360;
			forward = sqrtf(dist[0]*dist[0]+dist[1]*dist[1]);
			pitch = (int)(atan2(dist[2], forward)*180/M_PI);
			if (pitch < 0)
				pitch += 360;
		}

		VectorCopy(stream->source, org);
		d = VectorNormalize(dist);

		if (stream->type == TE_STREAM_ICECHUNKS)
		{
			offset = (int)(cl.time*40)%30;
			for (j = 0; j < 3; j++)
				org[j] += dist[j]*offset;
		}

		while (d > 0)
		{
			ent = NewStreamEntity();
			if (!ent)
				return;

			VectorCopy(org, ent->origin);
			ent->model = stream->models[0];
			ent->angles[0] = pitch;
			ent->angles[1] = yaw;

			switch (stream->type)
			{
			case TE_STREAM_CHAIN:
				ent->angles[2] = 0;
				ent->drawflags = MLS_ABSLIGHT;
				ent->abslight = 128;
				break;
			case TE_STREAM_SUNSTAFF1:
				ent->angles[2] = (int)(cl.time*10)%360;
				ent->drawflags = MLS_ABSLIGHT;
				ent->abslight = 128;
				/* ent->frame = (int)(cl.time*20)%20; */

				ent = NewStreamEntity();
				if (!ent)
					return;
				VectorCopy(org, ent->origin);
				ent->model = stream->models[1];
				ent->angles[0] = pitch;
				ent->angles[1] = yaw;
				ent->angles[2] = (int)(cl.time*50)%360;
				ent->drawflags = MLS_ABSLIGHT|DRF_TRANSLUCENT;
				ent->abslight = 128;
				break;
			case TE_STREAM_SUNSTAFF2:
				ent->angles[2] = (int)(cl.time*10)%360;
				ent->drawflags = MLS_ABSLIGHT;
				ent->abslight = 128;
				ent->frame = (int)(cl.time*10)%8;
				break;
			case TE_STREAM_LIGHTNING:
				if (stream->endTime < cl.time)
				{/* fixme: keep last non-translucent frame and angle */
					ent->drawflags = MLS_ABSLIGHT|DRF_TRANSLUCENT;
					ent->abslight = 128 + (stream->endTime - cl.time)*192;
				}
				else
				{
					ent->angles[2] = Q_rand() % 360;
					ent->drawflags = MLS_ABSLIGHT;
					ent->abslight = 128;
					ent->frame = Q_rand() % 6;
				}
				break;
			case TE_STREAM_LIGHTNING_SMALL:
				if (stream->endTime < cl.time)
				{
					ent->drawflags = MLS_ABSLIGHT|DRF_TRANSLUCENT;
					ent->abslight = 128 + (stream->endTime - cl.time)*192;
				}
				else
				{
					ent->angles[2] = Q_rand() % 360;
					ent->frame = Q_rand() % 6;
					ent->drawflags = MLS_ABSLIGHT;
					ent->abslight = 128;
				}
				break;
			case TE_STREAM_FAMINE:
				ent->angles[2] = Q_rand() % 360;
				ent->drawflags = MLS_ABSLIGHT;
				ent->abslight = 128;
				ent->frame = 0;
				break;
			case TE_STREAM_COLORBEAM:
				ent->angles[2] = 0;
				ent->drawflags = MLS_ABSLIGHT;
				ent->abslight = 128;
				ent->skinnum = stream->skin;
				break;
			case TE_STREAM_GAZE:
				ent->angles[2] = 0;
				ent->drawflags = MLS_ABSLIGHT;
				ent->abslight = 128;
				ent->frame = (int)(cl.time*40)%36;
				break;
			case TE_STREAM_ICECHUNKS:
				ent->angles[2] = Q_rand() % 360;
				ent->drawflags = MLS_ABSLIGHT;
				ent->abslight = 128;
				ent->frame = Q_rand() % 5;
				break;

			default:
				ent->angles[2] = 0;
			}

			for (j = 0; j < 3; j++)
				org[j] += dist[j]*30;

			d -= 30;
		}

		if (stream->type == TE_STREAM_SUNSTAFF1 || stream->type == TE_STREAM_SUNSTAFF2)
		{
			if (stream->lastTrailTime+0.2 < cl.time)
			{
				stream->lastTrailTime = cl.time;
				H2_R_SunStaffTrail(stream->source, stream->dest);
			}

			ent = NewStreamEntity();
			if (ent == NULL)
				return;

			VectorCopy(stream->dest, ent->origin);
			ent->model = stream->models[2];
			ent->drawflags = MLS_ABSLIGHT;
			ent->abslight = 128;
			ent->scale = 80 + (Q_rand() & 15);
			/* ent->frame = (int)(cl.time*20)%20; */

			ent = NewStreamEntity();
			if (ent == NULL)
				return;

			VectorCopy(stream->dest, ent->origin);
			ent->model = stream->models[3];
			ent->drawflags = MLS_ABSLIGHT|DRF_TRANSLUCENT;
			ent->abslight = 128;
			ent->scale = 150 + (Q_rand() & 15);
		}
	}
}

/* NewStreamEntity */

static entity_t *NewStreamEntity(void)
{
	entity_t	*ent = StreamEntityCount < MAX_STREAM_ENTITIES ? H2_NewVisible () : NULL;

	if (ent)
		StreamEntityCount++;
	return ent;
}

/* The client's part of what a saved state holds */

/* ----------------------------------------------------------------------
 * Save states
 * ------------------------------------------------------------------- */

void
H2_EffectState(state_t *st)
{
    stream_t *s;
    int i, k;

    State_Block(st, h2_client.Effects, sizeof(h2_client.Effects) / 4);
    State_Range(st, &EffectEntityCount, 0, MAX_EFFECT_ENTITIES);
    for (i = 0; i < MAX_EFFECT_ENTITIES && !st->failed; i++) {
	State_Range(st, &EntityUsed[i], 0, 1);
	if (EntityUsed[i])
	    CL_EntityState(st, &EffectEntities[i]);
	else if (st->loading)
	    memset(&EffectEntities[i], 0, sizeof(EffectEntities[i]));
    }
    for (i = 0, s = cl_Streams; i < MAX_STREAMS && !st->failed; i++, s++) {
	State_Word(st, &s->type);
	State_Word(st, &s->entity);
	State_Word(st, &s->tag);
	State_Word(st, &s->flags);
	State_Word(st, &s->skin);
	for (k = 0; k < 4; k++)
	    State_Model(st, &s->models[k]);
	State_Words(st, s->source, 3);
	State_Words(st, s->dest, 3);
	State_Words(st, s->offset, 3);
	State_Word(st, &s->endTime);
	State_Word(st, &s->lastTrailTime);
    }
    /* (they are put to use as numbers of places) */
    for (i = 0; i < MAX_EFFECTS && st->loading; i++) {
	int *list = NULL, n = CL_EffectEntities(&h2_client.Effects[i], &list);
	if (n < 0 || n > 16)
	    st->failed = true;
	for (k = 0; k < n && !st->failed; k++)
	    if (list[k] < -1 || list[k] >= MAX_EFFECT_ENTITIES)
		st->failed = true;
    }
    if (st->failed && st->loading)
	H2_CL_ClearEffects();
}

/* (forget.h) */
void H2_EffectForget(void)
{
   FORGET(EffectEntities);
   FORGET(EntityUsed);
   FORGET(EffectEntityCount);
   FORGET(cl_Streams);
   FORGET(StreamEntityCount);
}
