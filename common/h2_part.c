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
/* h2_part.c -- the particles of Hexen II */

#include "forget.h"
#include "h2_local.h"
#include "h2_client.h"
#include "d_local.h"
#include "r_local.h"
#include "savestate.h"

typedef struct h2_particle_s
{
	particle_t	draw;		/* what the renderers go by */
	struct h2_particle_s	*next;
	vec3_t		vel;
	vec3_t		min_org;
	vec3_t		max_org;
	float		ramp;
	float		die;
	byte		type;
	byte		flags;
	byte		count;
} h2_particle_t;

#define	SFL_FLUFFY		1	/* All largish flakes */
#define	SFL_MIXED		2	/* Mixed flakes */
#define	SFL_HALF_BRIGHT		4	/* All flakes start darker */
#define	SFL_NO_MELT		8	/* Flakes don't melt when his surface, just go away */
#define	SFL_IN_BOUNDS		16	/* Flakes cannot leave the bounds of their box */
#define	SFL_NO_TRANS		32	/* All flakes start non-translucent */

#define H2_PARTICLES 7000
#define H2_DROPS 2048		/* the copies that rain and flakes are drawn with */

extern particle_t *active_particles, **r_over_particles;

static h2_particle_t *h2_particles, *h2_active_particles, *h2_free_particles;
static particle_t *h2_drops;

/* Any number below @many, which is 0 for a box that has no size */
static int Some(int many)
{
	return Q_rand() % (many ? many : 1);
}

static h2_particle_t *AllocParticle (void)
{
	h2_particle_t	*p = h2_free_particles;

	if (!p)
		return NULL;
	h2_free_particles = p->next;
	p->next = h2_active_particles;
	h2_active_particles = p;
	return p;
}

static int h2_ramp1[8]  = { 416,   416+2, 416+4, 416+6,  416+8,  416+10, 416+12, 416+14 };
static int h2_ramp2[8]  = { 384+4, 384+6, 384+8, 384+10, 384+12, 384+13, 384+14, 384+15 };
static int h2_ramp3[8]  = { 0x6d, 0x6b, 6, 5, 4, 3 };
static int ramp4[16] = { 416, 416+1, 416+2, 416+3, 416+4, 416+5, 416+6, 416+7, 416+8, 416+9, 416+10, 416+11, 416+12, 416+13, 416+14, 416+15 };
static int ramp5[16] = { 400, 400+1, 400+2, 400+3, 400+4, 400+5, 400+6, 400+7, 400+8, 400+9, 400+10, 400+11, 400+12, 400+13, 400+14, 400+15 };
static int ramp6[16] = { 256, 256+1, 256+2, 256+3, 256+4, 256+5, 256+6, 256+7, 256+8, 256+9, 256+10, 256+11, 256+12, 256+13, 256+14, 256+15 };
static int ramp7[16] = { 384, 384+1, 384+2, 384+3, 384+4, 384+5, 384+6, 384+7, 384+8, 384+9, 384+10, 384+11, 384+12, 384+13, 384+14, 384+15 };
static int ramp8[16] = { 175, 174, 173, 172, 171, 170, 169, 168, 167, 166, 13, 14, 15, 16, 17, 18 };
/* int ramp9[16] ={272, 272+1, 272+2, 272+3, 272+4, 272+5, 272+6, 272+7, 272+8, 272+9, 272+10, 272+11, 272+12, 272+13, 272+14, 272+15 }; */
static int ramp9[16] = { 416, 416+1, 416+2, 416+3, 416+4, 416+5, 416+6, 416+7, 416+8, 416+9, 416+10, 416+11, 416+12, 416+13, 416+14, 416+15 };
/* MISSION PACK */
static int ramp10[16] ={ 432, 432+1, 432+2, 432+3, 432+4, 432+5, 432+6, 432+7, 432+8, 432+9, 432+10, 432+11, 432+12, 432+13, 432+14, 432+15 };
static int ramp11[8] = { 424, 424+1, 424+2, 424+3, 424+4, 424+5, 424+6, 424+7 };
static int ramp12[8] = { 136, 137, 138, 139, 140, 141, 142, 143 };


static	vec3_t	rider_origin;
static	int	tracercount;



void H2_R_RunParticleEffect2 (vec3_t org, vec3_t dmin, vec3_t dmax, int color, h2_ptype_t effect, int count);
void H2_R_RunParticleEffect3 (vec3_t org, vec3_t box, int color, h2_ptype_t effect, int count);
void H2_R_RunParticleEffect4 (vec3_t org, float radius, int color, h2_ptype_t effect, int count);


void H2_R_DarkFieldParticles (entity_t *ent)
{
	int		i, j, k;
	h2_particle_t	*p;
	float		vel;
	vec3_t		dir;
	vec3_t		org;

	org[0] = ent->origin[0];
	org[1] = ent->origin[1];
	org[2] = ent->origin[2];

	for (i = -16; i < 16; i += 8)
	{
		for (j = -16; j < 16; j += 8)
		{
			for (k = 0; k < 32; k += 8)
			{
				p = AllocParticle();
				if (!p)
					return;

				p->die = cl.time + 0.2 + (Q_rand() & 7) * 0.02;
				p->draw.color = 150 + (Q_rand() % 6);
				p->type = h2_pt_slowgrav;

				dir[0] = j * 8;
				dir[1] = i * 8;
				dir[2] = k * 8;

				p->draw.org[0] = org[0] + i + (Q_rand() & 3);
				p->draw.org[1] = org[1] + j + (Q_rand() & 3);
				p->draw.org[2] = org[2] + k + (Q_rand() & 3);

				VectorNormalize (dir);
				vel = 50 + (Q_rand() & 63);
				VectorScale (dir, vel, p->vel);
			}
		}
	}
}




/*
===============
R_ParseParticleEffect

Parse an effect out of the server message
===============
*/
void H2_R_ParseParticleEffect (void)
{
	vec3_t		org, dir;
	int		i, count, msgcount, color;

	for (i = 0; i < 3; i++)
		org[i] = H2_MSG_ReadCoord ();
	for (i = 0; i < 3; i++)
		dir[i] = H2_MSG_ReadChar () * (1.0/16);
	msgcount = H2_MSG_ReadByte ();
	color = H2_MSG_ReadByte ();

	if (msgcount == 255)
		count = 1024;
	else
		count = msgcount;

	H2_R_RunParticleEffect (org, dir, color, count);
}

/*
===============
R_ParseParticleEffect2

Parse an effect out of the server message
===============
*/
void H2_R_ParseParticleEffect2 (void)
{
	vec3_t		org, dmin, dmax;
	int		i, msgcount, color;
	h2_ptype_t		effect;

	for (i = 0; i < 3; i++)
		org[i] = H2_MSG_ReadCoord ();
	for (i = 0; i < 3; i++)
		dmin[i] = H2_MSG_ReadFloat ();
	for (i = 0; i < 3; i++)
		dmax[i] = H2_MSG_ReadFloat ();
	color = H2_MSG_ReadShort ();
	msgcount = H2_MSG_ReadByte ();
	effect = (h2_ptype_t) H2_MSG_ReadByte ();

	H2_R_RunParticleEffect2 (org, dmin, dmax, color, effect, msgcount);
}

/*
===============
R_ParseParticleEffect3

Parse an effect out of the server message
===============
*/
void H2_R_ParseParticleEffect3 (void)
{
	vec3_t		org, box;
	int		i, msgcount, color;
	h2_ptype_t		effect;

	for (i = 0; i < 3; i++)
		org[i] = H2_MSG_ReadCoord ();
	for (i = 0; i < 3; i++)
		box[i] = H2_MSG_ReadByte ();
	color = H2_MSG_ReadShort ();
	msgcount = H2_MSG_ReadByte ();
	effect = (h2_ptype_t) H2_MSG_ReadByte ();

	H2_R_RunParticleEffect3 (org, box, color, effect, msgcount);
}

/*
===============
R_ParseParticleEffect4

Parse an effect out of the server message
===============
*/
void H2_R_ParseParticleEffect4 (void)
{
	vec3_t		org;
	int		i, msgcount, color;
	h2_ptype_t		effect;
	float		radius;

	for (i = 0; i < 3; i++)
		org[i] = H2_MSG_ReadCoord ();
	radius = H2_MSG_ReadByte();
	color = H2_MSG_ReadShort ();
	msgcount = H2_MSG_ReadByte ();
	effect = (h2_ptype_t) H2_MSG_ReadByte ();

	H2_R_RunParticleEffect4 (org, radius, color, effect, msgcount);
}

/*
===============
R_ParticleExplosion

===============
*/
void H2_R_ParticleExplosion (vec3_t org)
{
	int		i, j;
	h2_particle_t	*p;

	for (i = 0; i < 1024; i++)
	{
		p = AllocParticle();
		if (!p)
			return;

		p->die = cl.time + 5;
		p->draw.color = h2_ramp1[0];
		p->ramp = Q_rand() & 3;
		if (i & 1)
		{
			p->type = h2_pt_explode;
			for (j = 0; j < 3; j++)
			{
				p->draw.org[j] = org[j] + ((Q_rand() & 31) - 16);
				p->vel[j] = (Q_rand() & 511) - 256;
			}
		}
		else
		{
			p->type = h2_pt_explode2;
			for (j = 0; j < 3; j++)
			{
				p->draw.org[j] = org[j] + ((Q_rand() & 31) - 16);
				p->vel[j] = (Q_rand() & 511) - 256;
			}
		}
	}
}

/*
===============
R_ParticleExplosion2
color mapped explosion
===============
*/
void H2_R_ParticleExplosion2 (vec3_t org, int colorStart, int colorLength)
{
	int		i, j;
	h2_particle_t	*p;
	int		colorMod = 0;

	for (i = 0; i < 512; i++)
	{
		p = AllocParticle();
		if (!p)
			return;

		p->die = cl.time + 0.3;
		p->draw.color = colorStart + colorMod % (colorLength ? colorLength : 1);
		colorMod++;

		p->type = h2_pt_blob;
		for (j = 0; j < 3; j++)
		{
			p->draw.org[j] = org[j] + ((Q_rand() & 31) - 16);
			p->vel[j] = (Q_rand() & 511) - 256;
		}
	}
}

/*
===============
R_BlobExplosion
tarbaby explosion
===============
*/
void H2_R_BlobExplosion (vec3_t org)
{
	int		i, j;
	h2_particle_t	*p;

	for (i = 0; i < 1024; i++)
	{
		p = AllocParticle();
		if (!p)
			return;

		p->die = cl.time + 1 + (Q_rand() & 8) * 0.05;

		if (i & 1)
		{
			p->type = h2_pt_blob;
			p->draw.color = 66 + (Q_rand() % 6);
			for (j = 0; j < 3; j++)
			{
				p->draw.org[j] = org[j] + ((Q_rand() & 31) - 16);
				p->vel[j] = (Q_rand() & 511) - 256;
			}
		}
		else
		{
			p->type = h2_pt_blob2;
			p->draw.color = 150 + (Q_rand() % 6);
			for (j = 0; j < 3; j++)
			{
				p->draw.org[j] = org[j] + ((Q_rand() & 31) - 16);
				p->vel[j] = (Q_rand() & 511) - 256;
			}
		}
	}
}

/*
===============
R_RunParticleEffect

===============
*/
void H2_R_RunParticleEffect (vec3_t org, vec3_t dir, int color, int count)
{
	int		i, j;
	h2_particle_t	*p;

	for (i = 0; i < count; i++)
	{
		p = AllocParticle();
		if (!p)
			return;

		if (count == 1024)
		{	/* rocket explosion */
			p->die = cl.time + 5;
			p->draw.color = h2_ramp1[0];
			p->ramp = Q_rand() & 3;
			if (i & 1)
			{
				p->type = h2_pt_explode;
				for (j = 0; j < 3; j++)
				{
					p->draw.org[j] = org[j] + ((Q_rand() & 31) - 16);
					p->vel[j] = (Q_rand() & 511) - 256;
				}
			}
			else
			{
				p->type = h2_pt_explode2;
				for (j = 0; j < 3; j++)
				{
					p->draw.org[j] = org[j] + ((Q_rand() & 31) - 16);
					p->vel[j] = (Q_rand() & 511) - 256;
				}
			}
		}
		else
		{
			p->die = cl.time + 0.1 * (Q_rand() % 5);
/* p->draw.color = (color & ~7) + (Q_rand() & 7); */
/* p->draw.color = 265 + (Q_rand() % 9); */
			p->draw.color = 256 + 16 + 12 + (Q_rand() & 3);
			p->type = h2_pt_slowgrav;
			for (j = 0; j < 3; j++)
			{
				p->draw.org[j] = org[j] + ((Q_rand() & 15) - 8);
				p->vel[j] = dir[j] * 15;/* + (Q_rand() % 300) - 150; */
			}
		}
	}
}

/*
===============
R_RunParticleEffect2

===============
*/
void H2_R_RunParticleEffect2 (vec3_t org, vec3_t dmin, vec3_t dmax, int color, h2_ptype_t effect, int count)
{
	int		i, j;
	h2_particle_t	*p;
	float		num;

	for (i = 0; i < count; i++)
	{
		p = AllocParticle();
		if (!p)
			return;

	/* p->die = cl.time + 0.1 * (Q_rand() % 5); */
		p->die = cl.time + 2;
		p->draw.color = color;
		p->type = effect;
		p->ramp = 0;
		for (j = 0; j < 3; j++)
		{
			num = (Q_rand() & 0x7fff) * (1.0f / 32767);
			p->draw.org[j] = org[j] + ((Q_rand() & 8) - 4); /* added randomness to org */
			p->vel[j] = dmin[j] + ((dmax[j] - dmin[j]) * num);
		}
	}
}

/*
===============
R_RunParticleEffect3

===============
*/
void H2_R_RunParticleEffect3 (vec3_t org, vec3_t box, int color, h2_ptype_t effect, int count)
{
	int		i, j;
	h2_particle_t	*p;
	float		num;

	for (i = 0; i < count; i++)
	{
		p = AllocParticle();
		if (!p)
			return;

	/* p->die = cl.time + 0.1 * (Q_rand() % 5); */
		p->die = cl.time + 2;
		p->draw.color = color;
		p->type = effect;
		p->ramp = 0;
		for (j = 0; j < 3; j++)
		{
			num = (Q_rand() & 0x7fff) * (1.0f / 32767);
			p->draw.org[j] = org[j] + ((Q_rand() & 15) - 8);
			p->vel[j] = (box[j] * num * 2) - box[j];
		}
	}
}

/*
===============
R_RunParticleEffect4

===============
*/
void H2_R_RunParticleEffect4 (vec3_t org, float radius, int color, h2_ptype_t effect, int count)
{
	int		i, j;
	h2_particle_t	*p;
	float		num;

	for (i = 0; i < count; i++)
	{
		p = AllocParticle();
		if (!p)
			return;

	/* p->die = cl.time + 0.1 * (Q_rand() % 5); */
		p->die = cl.time + 2;
		p->draw.color = color;
		p->type = effect;
		p->ramp = 0;
		for (j = 0; j < 3; j++)
		{
			num = (Q_rand() & 0x7fff) * (1.0f / 32767);
			p->draw.org[j] = org[j] + ((Q_rand() & 15) - 8);
			p->vel[j] = (radius * num * 2) - radius;
		}
	}
}

/*
===============
R_LavaSplash

===============
*/
void H2_R_LavaSplash (vec3_t org)
{
	int		i, j, k;
	h2_particle_t	*p;
	float		vel;
	vec3_t		dir;

	for (i = -16; i < 16; i++)
	{
		for (j = -16; j < 16; j++)
		{
			for (k = 0; k < 1; k++)
			{
				p = AllocParticle();
				if (!p)
					return;

				p->die = cl.time + 2 + (Q_rand() & 31) * 0.02;
				p->draw.color = 224 + (Q_rand() & 7);
				p->type = h2_pt_slowgrav;

				dir[0] = j*8 + (Q_rand() & 7);
				dir[1] = i*8 + (Q_rand() & 7);
				dir[2] = 256;

				p->draw.org[0] = org[0] + dir[0];
				p->draw.org[1] = org[1] + dir[1];
				p->draw.org[2] = org[2] + (Q_rand() & 63);

				VectorNormalize (dir);
				vel = 50 + (Q_rand() & 63);
				VectorScale (dir, vel, p->vel);
			}
		}
	}
}

/*
===============
R_TeleportSplash

===============
*/
void H2_R_TeleportSplash (vec3_t org)
{
	int		i, j, k;
	h2_particle_t	*p;
	float		vel;
	vec3_t		dir;

	for (i = -16; i < 16; i += 4)
	{
		for (j = -16; j < 16; j += 4)
		{
			for (k = -24; k < 32; k += 4)
			{
				p = AllocParticle();
				if (!p)
					return;

				p->die = cl.time + 0.2 + (Q_rand() & 7) * 0.02;
				p->draw.color = 7 + (Q_rand() & 7);
				p->type = h2_pt_slowgrav;

				dir[0] = j * 8;
				dir[1] = i * 8;
				dir[2] = k * 8;

				p->draw.org[0] = org[0] + i + (Q_rand() & 3);
				p->draw.org[1] = org[1] + j + (Q_rand() & 3);
				p->draw.org[2] = org[2] + k + (Q_rand() & 3);

				VectorNormalize (dir);
				vel = 50 + (Q_rand() & 63);
				VectorScale (dir, vel, p->vel);
			}
		}
	}
}

/*
===============
R_RunQuakeEffect

===============
*/
void H2_R_RunQuakeEffect (vec3_t org, float distance)
{
	int		i;
	h2_particle_t	*p;
	float		num, num2;

	for (i = 0; i < 100; i++)
	{
		p = AllocParticle();
		if (!p)
			return;

		p->die = cl.time + 0.3 * (Q_rand() % 5);
		p->draw.color = (Q_rand() & 3) + ((Q_rand() % 3) * 16) + (13 * 16) + 256 + 11;
		p->type = h2_pt_quake;
		p->ramp = 0;

		num = (Q_rand() & 0x7fff) * (1.0f / 32767);
		num2 = distance * num;
		num = (Q_rand() & 0x7fff) * (1.0f / 32767);
		H2_SinCosrad(num * 2 * M_PI, &p->draw.org[1], &p->draw.org[0]);
		p->draw.org[0] *= num2;
		p->draw.org[1] *= num2;
		p->draw.org[0] += org[0];
		p->draw.org[1] += org[1];
		num = (Q_rand() & 0x7fff) * (1.0f / 32767);
		p->draw.org[2] = org[2] + 15*num;
		p->draw.org[2] = org[2];

		num = (Q_rand() & 0x7fff) * (1.0f / 32767);
		p->vel[0] = (num * 40) - 20;
		num = (Q_rand() & 0x7fff) * (1.0f / 32767);
		p->vel[1] = (num * 40) - 20;
		num = (Q_rand() & 0x7fff) * (1.0f / 32767);
		p->vel[2] = 65*num + 80;
	}
}

/*
===============
R_SunStaffTrail

===============
*/
void H2_R_SunStaffTrail(vec3_t source, vec3_t dest)
{
	int		i;
	h2_particle_t	*p;
	vec3_t		vec, dist;
	float		length, size;

	VectorSubtract(dest, source, vec);
	length = VectorNormalize(vec);
	dist[0] = vec[0];
	dist[1] = vec[1];
	dist[2] = vec[2];

	size = 10;

	while (length > 0)
	{
		length -= size;

		if ((p = AllocParticle()) == NULL)
			return;

		p->die = cl.time + 2;

		p->ramp = Q_rand() & 3;
		p->draw.color = ramp6[(int)(p->ramp)];

		p->type = h2_pt_spit;

		for (i = 0; i < 3; i++)
		{
			p->draw.org[i] = source[i] + ((Q_rand() & 3) - 2);
		}

		p->vel[0] = (Q_rand() % 10) - 5;
		p->vel[1] = (Q_rand() % 10) - 5;
		p->vel[2] = (Q_rand() % 10);

		VectorAdd(source, dist, source);
	}
}

void H2_RiderParticle (int count, vec3_t origin)
{
	int		i;
	h2_particle_t	*p;
	float	radius, angle;

	VectorCopy(origin, rider_origin);

	for (i = 0; i < count; i++)
	{
		p = AllocParticle();
		if (!p)
			return;

		p->die = cl.time + 4;
		p->draw.color = 256 + 16 + 15;
		p->type = h2_pt_rd;
		p->ramp = 0;

		angle = (Q_rand() % 360) / (2 * M_PI);
		radius = 300 + (Q_rand() & 255);
		H2_SinCosrad(angle, &p->draw.org[0], &p->draw.org[1]);
		p->draw.org[0] *= radius;
		p->draw.org[1] *= radius;
		p->draw.org[0] += origin[0];
		p->draw.org[1] += origin[1];
		p->draw.org[2]  = origin[2];
		p->draw.org[2] += (Q_rand() & 255) - 30;

		p->vel[0] = (Q_rand() & 255) - 127;
		p->vel[1] = (Q_rand() & 255) - 127;
		p->vel[2] = (Q_rand() & 255) - 127;
	}
}

void H2_GravityWellParticle (int count, vec3_t origin, int color)
{
	int		i;
	h2_particle_t	*p;
	float	radius,angle;

	VectorCopy(origin, rider_origin);

	for (i = 0; i < count; i++)
	{
		p = AllocParticle();
		if (!p)
			return;

		p->die = cl.time + 4;
		p->draw.color = color + (Q_rand() & 15);
		p->type = h2_pt_gravwell;
		p->ramp = 0;

		angle = (Q_rand() % 360) / (2 * M_PI);
		radius = 300 + (Q_rand() & 255);
		H2_SinCosrad(angle, &p->draw.org[0], &p->draw.org[1]);
		p->draw.org[0] *= radius;
		p->draw.org[1] *= radius;
		p->draw.org[0] += origin[0];
		p->draw.org[1] += origin[1];
		p->draw.org[2]  = origin[2];
		p->draw.org[2] += (Q_rand() & 255) - 30;

		p->vel[0] = (Q_rand() & 255) - 127;
		p->vel[1] = (Q_rand() & 255) - 127;
		p->vel[2] = (Q_rand() & 255) - 127;
	}
}

/*
===============
R_RocketTrail

===============
*/
void H2_R_RocketTrail (vec3_t start, vec3_t end, int type)
{
	vec3_t	vec, dist;
	float	len, size, lifetime;
	int			j;
	h2_particle_t	*p;

	VectorSubtract (end, start, vec);
	len = VectorNormalize (vec);
	dist[0] = vec[0];
	dist[1] = vec[1];
	dist[2] = vec[2];
	size = 1;
	lifetime = 2;
	switch (type)
	{
		case 9:
		/* Spit */
			break;

		case 8:
		/* Ice */
			size *= 5 * 3;
			dist[0] *= 5 * 3;
			dist[1] *= 5 * 3;
			dist[2] *= 5 * 3;
			break;

		case rt_acidball:
		/* Ice */
			size = 5;
			lifetime = .8;
			break;

		default:
			size = 3;
			dist[0] *= 3;
			dist[1] *= 3;
			dist[2] *= 3;
			break;
	}

	while (len > 0)
	{
		len -= size;

		p = AllocParticle();
		if (!p)
			return;

		VectorClear (p->vel);
		p->die = cl.time + lifetime;

		switch (type)
		{
			case rt_rocket_trail:
			/* rocket trail */
				p->ramp = Q_rand() & 3;
				p->draw.color = h2_ramp3[(int)p->ramp];
				p->type = h2_pt_fire;
				for (j = 0; j < 3; j++)
					p->draw.org[j] = start[j] + ((Q_rand() % 6) - 3);
				break;

			case rt_smoke:
			/* smoke smoke */
				p->ramp = (Q_rand() & 3) + 2;
				p->draw.color = h2_ramp3[(int)p->ramp];
				p->type = h2_pt_fire;
				for (j = 0; j < 3; j++)
					p->draw.org[j] = start[j] + ((Q_rand() % 6) - 3);
				break;

			case rt_blood:
			/* blood */
				p->type = h2_pt_slowgrav;
				p->draw.color = 134 + (Q_rand() & 7);
				for (j = 0; j < 3; j++)
					p->draw.org[j] = start[j] + ((Q_rand() % 6) - 3);
				break;

			case rt_tracer:;
			case rt_tracer2:;
			/* tracer */
				p->die = cl.time + 0.5;
				p->type = h2_pt_static;
				if (type == 3)
					p->draw.color = 130 + (Q_rand() & 6);	/* 243 + (Q_rand() & 3); */
				else
					p->draw.color = 230 + ((tracercount & 4) << 1);

				tracercount++;

				VectorCopy (start, p->draw.org);
				if (tracercount & 1)
				{
					p->vel[0] = 30 * vec[1];
					p->vel[1] = 30 * -vec[0];
				}
				else
				{
					p->vel[0] = 30 * -vec[1];
					p->vel[1] = 30 * vec[0];
				}
				break;

			case rt_slight_blood:
			/* slight blood */
				p->type = h2_pt_slowgrav;
				p->draw.color = 134 + (Q_rand() & 7);
				for (j = 0; j < 3; j++)
					p->draw.org[j] = start[j] + ((Q_rand() % 6) - 3);
				len -= size;
				break;

			case rt_bloodshot:
			/* bloodshot trail */
				p->type = h2_pt_darken;
				p->draw.color = 136 + (Q_rand() & 5);
				for (j = 0; j < 3; j++)
					p->draw.org[j] = start[j] + ((Q_rand() & 3) - 2);
				len -= size;
				break;

			case rt_voor_trail:
			/* voor trail */
				p->draw.color = 9*16 + 8 + (Q_rand() & 3);
				p->type = h2_pt_static;
				p->die = cl.time + 0.3;
				for (j = 0; j < 3; j++)
					p->draw.org[j] = start[j] + ((Q_rand() & 15) - 8);
				break;

			case rt_fireball:
			/* Fireball */
				p->ramp = Q_rand() & 3;
				p->draw.color = ramp4[(int)(p->ramp)];
				p->type = h2_pt_fireball;
				for (j = 0; j < 3; j++)
					p->draw.org[j] = start[j] + ((Q_rand() & 3) - 2);
				p->draw.org[2] += 2;	/* compensate for model */
				p->vel[0] = (Q_rand() % 200) - 100;
				p->vel[1] = (Q_rand() % 200) - 100;
				p->vel[2] = (Q_rand() % 200) - 100;
				break;

			case rt_acidball:
			/* Acid ball */
				p->ramp = Q_rand() & 3;
				p->draw.color = ramp10[(int)(p->ramp)];
				p->type = h2_pt_acidball;
				p->die = cl.time + 0.5;
				for (j = 0; j < 3; j++)
					p->draw.org[j] = start[j] + ((Q_rand() & 3) - 2);
				p->draw.org[2] += 2;	/* compensate for model */
				p->vel[0] = (Q_rand() % 40) - 20;
				p->vel[1] = (Q_rand() % 40) - 20;
				p->vel[2] = (Q_rand() % 40) - 20;
				break;

			case rt_ice:
			/* Ice */
				p->ramp = Q_rand() & 3;
				p->draw.color = ramp5[(int)(p->ramp)];
				p->type = h2_pt_ice;
				for (j = 0; j < 3; j++)
					p->draw.org[j] = start[j] + ((Q_rand() & 3) - 2);
				p->draw.org[2] += 2;	/* compensate for model */
				p->vel[0] = (Q_rand() % 16) - 8;
				p->vel[1] = (Q_rand() % 16) - 8;
				p->vel[2] = (Q_rand() % 20) - 40;
				break;

			case rt_spit:
			/* Spit */
				p->ramp = Q_rand() & 3;
				p->draw.color = ramp6[(int)(p->ramp)];
				p->type = h2_pt_spit;
				for (j = 0; j < 3; j++)
					p->draw.org[j] = start[j] + ((Q_rand() & 3) - 2);
				p->draw.org[2] += 2;	/* compensate for model */
				p->vel[0] = (Q_rand() % 10) - 5;
				p->vel[1] = (Q_rand() % 10) - 5;
				p->vel[2] = (Q_rand() % 10);
				break;

			case rt_spell:
			/* Spell */
				p->ramp = Q_rand() & 3;
				p->draw.color = ramp6[(int)(p->ramp)];
				p->type = h2_pt_spell;
				for (j = 0; j < 3; j++)
					p->draw.org[j] = start[j] + ((Q_rand() & 3) - 2);
				p->vel[0] = (Q_rand() % 10) - 5;
				p->vel[1] = (Q_rand() % 10) - 5;
				p->vel[2] = (Q_rand() % 10);
				p->vel[0] = vec[0] * -10;
				p->vel[1] = vec[1] * -10;
				p->vel[2] = vec[2] * -10;
				break;

			case rt_vorpal:
			/* vorpal missile */
				p->type = h2_pt_vorpal;
				p->draw.color = 44 + (Q_rand() & 3) + 256;
				for (j = 0; j < 2; j++)
					p->draw.org[j] = start[j] + ((Q_rand() % 48) - 24);

				p->draw.org[2] = start[2] + ((Q_rand() & 15) - 8);

				break;

			case rt_setstaff:
			/* set staff */
				p->type = h2_pt_setstaff;
				p->draw.color = ramp9[0];
				p->ramp = Q_rand() & 3;

				for (j = 0; j < 2; j++)
					p->draw.org[j] = start[j] + ((Q_rand() % 6) - 3);

				p->draw.org[2] = start[2] + ((Q_rand() % 10) - 5);

				p->vel[0] = (Q_rand() & 7) - 4;
				p->vel[1] = (Q_rand() & 7) - 4;
				break;

			case rt_magicmissile:
			/* magic missile */
				p->type = h2_pt_magicmissile;
				p->draw.color = 148 + (Q_rand() & 11);
				p->ramp = Q_rand() & 3;
				for (j = 0; j < 2; j++)
					p->draw.org[j] = start[j] + ((Q_rand() % 48) - 24);

				p->draw.org[2] = start[2] + ((Q_rand() % 48) - 24);

				p->vel[2] = -((Q_rand() & 15) + 8);
				break;

			case rt_boneshard:
			/* bone shard */
				p->type = h2_pt_boneshard;
				p->draw.color = 368 + (Q_rand() & 16);
				for (j = 0; j < 2; j++)
					p->draw.org[j] = start[j] + ((Q_rand() % 48) - 24);

				p->draw.org[2] = start[2] + ((Q_rand() % 48) - 24);

				p->vel[2] = -((Q_rand() & 15) + 8);
				break;

			case rt_scarab:
			/* scarab staff */
				p->type = h2_pt_scarab;
				p->draw.color = 250 + (Q_rand() & 3);
				for (j = 0; j < 3; j++)
					p->draw.org[j] = start[j] + (Q_rand() & 7);

				p->vel[2] = -(Q_rand() & 7);
				break;
		}

		VectorAdd (start, dist, start);
	}
}

/*
===============
R_RainEffect

===============
*/
void H2_R_RainEffect (vec3_t org, vec3_t e_size, int x_dir, int y_dir, int color, int count)
{
	int		i, holdint;
	h2_particle_t	*p;
	float		z_time;

	for (i = 0; i < count; i++)
	{
		p = AllocParticle();
		if (!p)
			return;

		p->vel[0] = x_dir;	/* X and Y motion */
		p->vel[1] = y_dir;
		p->vel[2] = -(Q_rand() % 956);
		if (p->vel[2] > -256)
		{
			p->vel[2] += -256;
		}

		z_time = -(e_size[2]/p->vel[2]);
		p->die = cl.time + z_time;
		p->draw.color = color;
		p->ramp = Q_rand() & 3;
		/* p->veer = veer; */

		p->type = h2_pt_rain;

		holdint = e_size[0];
		p->draw.org[0] = org[0] + Some(holdint);
		holdint = e_size[1];
		p->draw.org[1] = org[1] + Some(holdint);
		p->draw.org[2] = org[2];
	}
}

/*
===============
R_SnowEffect

MG
===============
*/
void H2_R_SnowEffect (vec3_t org1, vec3_t org2, int flags, vec3_t alldir, int count)
{
	int		i, j, holdint;
	h2_particle_t	*p;
	mleaf_t		*l;

	count *= true;
	for (i = 0; i < count; i++)
	{
		p = AllocParticle();
		if (!p)
			return;

		p->vel[0] = alldir[0];	/* X and Y motion */
		p->vel[1] = alldir[1];
		p->vel[2] = alldir[2] * ((Q_rand() & 15) + 7)/10;

		p->flags = flags;

		if (flags & SFL_FLUFFY || (flags & SFL_MIXED && (Q_rand() & 3)))
			p->count = (Q_rand() & 3) + 2;	/* From 2 to 5 extra */
		else
			p->count = 1;	/* Only one particle */

		if (flags & SFL_HALF_BRIGHT)	/* Start darker */
			p->draw.color = 26 + (Q_rand() % 5);
		else
			p->draw.color = 18 + (Q_rand() % 12);

		if (!(flags & SFL_NO_TRANS))	/* Start translucent */
			p->draw.color += 256;

		p->die = cl.time + 7;
		p->ramp = Q_rand() & 3;
		/* p->veer = veer; */
		p->type = h2_pt_snow;

		holdint = org2[0] - org1[0];
		p->draw.org[0] = org1[0] + Some(holdint);
		holdint = org2[1] - org1[1];
		p->draw.org[1] = org1[1] + Some(holdint);
		p->draw.org[2] = org2[2];

		j = 50;
		l = Mod_PointInLeaf (cl.worldmodel, p->draw.org);
	/* while (SV_PointContents(p->draw.org) != CONTENTS_EMPTY && j < 50) */
		while (l->contents != CONTENTS_EMPTY && j)
		{	/* Make sure it doesn't start in a solid */
			holdint = org2[0] - org1[0];
			p->draw.org[0] = org1[0] + Some(holdint);
			holdint = org2[1] - org1[1];
			p->draw.org[1] = org1[1] + Some(holdint);
			j--;	/* No infinite loops */
			l = Mod_PointInLeaf (cl.worldmodel, p->draw.org);
		}
		if (l->contents != CONTENTS_EMPTY)
			Sys_Error ("Snow entity top plane is not in an empty area (sorry!)");

		VectorCopy(org1, p->min_org);
		VectorCopy(org2, p->max_org);
	}
}

/*
===============
R_ColoredParticleExplosion

===============
*/
void H2_R_ColoredParticleExplosion (vec3_t org, int color, int radius, int counter)
{
	int		i, j;
	h2_particle_t	*p;

	for (i = 0; i < counter; i++)
	{
		p = AllocParticle();
		if (!p)
			return;

		p->die = cl.time + 3;
		p->draw.color = color;
		p->ramp = Q_rand() & 3;

		if (i & 1)
		{
			p->type = h2_pt_c_explode;
			for (j = 0; j < 3; j++)
			{
				p->draw.org[j] = org[j] + (Some(radius * 2) - radius);
				p->vel[j] = (Q_rand() & 511) - 256;
			}
		}
		else
		{
			p->type = h2_pt_c_explode2;
			for (j = 0; j < 3; j++)
			{
				p->draw.org[j] = org[j] + (Some(radius * 2) - radius);
				p->vel[j] = (Q_rand() & 511) - 256;
			}
		}
	}
}

/*
===============
R_DrawParticles
===============
*/
extern	cvar_t	sv_gravity;


void H2_R_UpdateParticles (void)
{
	h2_particle_t	*p, *kill;
	float		grav, grav2, percent;
	int		i;
	float		time2, time3, time4;
	float		time1;
	float		dvel;
	float		frametime;
	float		vel0, vel1, vel2;
	float		colindex;
	vec3_t		diff;
/* vec3_t		save_org; */
/* float		speed; */
/* qboolean	in_solid; */

	if (cls.state < ca_connected)
		return;

	frametime = cl.time - cl.oldtime;
/* Con_Printf("%10.5f\n", frametime); */
	time4 = frametime * 20;
	time3 = frametime * 15;
	time2 = frametime * 10;
	time1 = frametime * 5;
	grav = frametime * sv_gravity.value * 0.05;
	grav2 = frametime * sv_gravity.value * 0.025;
	dvel = 4 * frametime;
	percent = (frametime / HX_FRAME_TIME);

	for ( ;; )
	{
		kill = h2_active_particles;
		if (kill && kill->die < cl.time)
		{
			h2_active_particles = kill->next;
			kill->next = h2_free_particles;
			h2_free_particles = kill;
			continue;
		}
		break;
	}

	r_particle_step = 1.0f;		/* (draw.vel is for the whole frame) */
	for (p = h2_active_particles ; p ; p = p->next)
	{
		for ( ;; )
		{
			kill = p->next;
			if (kill && kill->die < cl.time)
			{
				p->next = kill->next;
				kill->next = h2_free_particles;
				h2_free_particles = kill;
				continue;
			}
			break;
		}

		VectorCopy (p->draw.org, p->draw.vel);	/* (where it was) */
		if (p->type == h2_pt_rain)
		{
			vel0 = p->vel[0]*.001;
			vel1 = p->vel[1]*.001;
			vel2 = p->vel[2]*.001;
			for (i = 0; i < 4; i++)
			{
				p->draw.org[0] += vel0;
				p->draw.org[1] += vel1;
				p->draw.org[2] += vel2;
			}
			p->draw.org[0] += p->vel[0] * (frametime - .004);
			p->draw.org[1] += p->vel[1] * (frametime - .004);
			p->draw.org[2] += p->vel[2] * (frametime - .004);
		}
		else if (p->type == h2_pt_snow)
		{
			if (p->vel[0] == 0 && p->vel[1] == 0 && p->vel[2] == 0)
			{
			/* Stopped moving */
				if (p->draw.color == 256 + 31)	/* Most translucent white */
				{
				/* Go away */
					p->die = -1;
				}
				else
				{
				/* Count fifty and fade in translucency */
				/* once each time */
					p->ramp += 1;
					if (p->ramp >= 7)
					{
						p->draw.color += 1;	/* Get more translucent */
						p->ramp = 0;
					}
				}
			}
			else
			{
			/* FIXME: If flake going fast enough, can go through, */
			/* do a check in increments ot 10, max? */
			/* if not in_bounds Get length of diff, add in */
			/* increments of 4 & check solid */
				mleaf_t		*l;

				if (true)
				{
				    if (Q_rand() & 31)
				    {
				/* Add flurry movement */
					float			snow_speed;
					vec3_t			save_vel;
					snow_speed = p->vel[0] * p->vel[0] +
							p->vel[1] * p->vel[1] +
							p->vel[2] * p->vel[2];
					snow_speed = sqrtf(snow_speed);

					VectorCopy(p->vel, save_vel);

					save_vel[0] += ( ((Q_rand() & 0x7fff) * (2.0f / 32767)) - 1 ) * 30;
					save_vel[1] += ( ((Q_rand() & 0x7fff) * (2.0f / 32767)) - 1 ) * 30;
					if ((Q_rand() & 7) || p->vel[2] > 10)
						save_vel[2] += ( ((Q_rand() & 0x7fff) * (2.0f / 32767)) - 1 ) * 30;

					VectorNormalize(save_vel);
					VectorScale(save_vel, snow_speed, p->vel);	/* retain speed but use new dir */
				    }
				}

				/*
				VectorScale(p->vel, frametime, diff);
				speed = VectorNormalize(diff);
				in_solid = false;
				if (!(p->flags & SFL_IN_BOUNDS))
				{
				// Not cut off by bounds
					if (speed >= 8)
					{
					// Moving more than 8 pixels this turn
						for (i = 4; i < speed; i += 4)
						{
						// Check for solid in increments of 4
							VectorScale(diff, i, save_org);
							VectorAdd(p->draw.org, save_org, save_org);
						//	if (SV_PointContents(save_org) != CONTENTS_EMPTY)
								l = Mod_PointInLeaf (cl.worldmodel, save_org);
							if (l->contents != CONTENTS_EMPTY)
							{
								in_solid = true;
								VectorCopy(save_org, p->draw.org);
								break;
							}
						}
					}
				}

				if (!in_solid)
				*/
				{
					VectorScale(p->vel, frametime, diff);
					VectorAdd(p->draw.org, diff, p->draw.org);
				}

				if (p->flags & SFL_IN_BOUNDS)
				{
				/* Always stay inside the boundry! */
					if ( p->draw.org[0] < p->min_org[0]	||
						p->draw.org[0] > p->max_org[0] ||
						p->draw.org[1] < p->min_org[1] ||
						p->draw.org[1] > p->max_org[1] ||
						p->draw.org[2] < p->min_org[2] ||
						p->draw.org[2] > p->max_org[2] )
					{
						p->die = -1;
					}
				}
				else
				{
					/* if hit solid, go to last position, */
					/* no velocity, fade out. */
					l = Mod_PointInLeaf (cl.worldmodel, p->draw.org);
					if (l->contents != CONTENTS_EMPTY) /* || in_solid == true */
					{
						if (p->flags & SFL_NO_MELT)
						{
						/* Don't melt, just die */
							p->die = -1;
						}
						else
						{
						/* still have small prob of snow melting on emitter */
							VectorScale(diff, 0.2, p->vel);
							i = 6;
							while (l->contents != CONTENTS_EMPTY)
							{
								p->draw.org[0] -= p->vel[0];
								p->draw.org[1] -= p->vel[1];
								p->draw.org[2] -= p->vel[2];
								i--; /* no infinite loops */
								if (!i)
								{
									p->die = -1;	/* should never happen now! */
									break;
								}
								l = Mod_PointInLeaf (cl.worldmodel, p->draw.org);
							}
							p->vel[0] = p->vel[1] = p->vel[2] = 0;
							p->ramp = 0;
						}
					}
				}
			}
		}
		else
		{
			p->draw.org[0] += p->vel[0] * frametime;
			p->draw.org[1] += p->vel[1] * frametime;
			p->draw.org[2] += p->vel[2] * frametime;
		}

		switch (p->type)
		{
		case h2_pt_static:
			break;

		case h2_pt_fire:
			p->ramp += time1;
			if ((int)p->ramp >= 6)
				p->die = -1;
			else
				p->draw.color = h2_ramp3[(int)p->ramp];
			p->vel[2] += grav;
			break;

		case h2_pt_explode:
			p->ramp += time2;
			if ((int)p->ramp >= 8)
				p->die = -1;
			else
				p->draw.color = h2_ramp1[(int)p->ramp];
			for (i = 0; i < 3; i++)
				p->vel[i] += p->vel[i]*dvel;
			p->vel[2] -= grav;
			break;

		case h2_pt_explode2:
			p->ramp += time3;
			if ((int)p->ramp >= 8)
				p->die = -1;
			else
				p->draw.color = h2_ramp2[(int)p->ramp];
			for (i = 0; i < 3; i++)
				p->vel[i] -= p->vel[i] * frametime;
			p->vel[2] -= grav;
			break;

		case h2_pt_c_explode:
			p->ramp += time2;
			if ((int)p->ramp >= 8)
				p->die = -1;
			else if (time2)
				p->draw.color--;
			for (i = 0; i < 3; i++)
				p->vel[i] += p->vel[i]*dvel;
			p->vel[2] -= grav;
			break;

		case h2_pt_c_explode2:
			p->ramp += time3;
			if ((int)p->ramp >= 8)
				p->die = -1;
			else if (time3)
				p->draw.color -= 2;
			for (i = 0; i < 3; i++)
				p->vel[i] -= p->vel[i] * frametime;
			p->vel[2] -= grav;
			break;

		case h2_pt_grav:
		case h2_pt_slowgrav:
			p->vel[2] -= grav;
			break;

		case h2_pt_fastgrav:
			p->vel[2] -= grav * 4;
			break;

		case h2_pt_rain:
			break;

		case h2_pt_snow:
			break;

		case h2_pt_fireball:
			p->ramp += time3;
			if ((int)p->ramp >= 16)
				p->die = -1;
			else
				p->draw.color = ramp4[(int)p->ramp];
			break;

		case h2_pt_acidball:
			p->ramp += time4 * 1.4;
			if ((int)p->ramp >= 23)
				p->die = -1;
			else if ((int)p->ramp >= 15)
				p->draw.color = ramp11[(int)p->ramp - 15];
			else
				p->draw.color = ramp10[(int)p->ramp];
			p->vel[2] -= grav;
			break;

		case h2_pt_spit:
			p->ramp += time3;
			if ((int)p->ramp >= 16)
				p->die = -1;
			else
				p->draw.color = ramp6[(int)p->ramp];
		/* p->vel[2] += grav * 2; */
			break;

		case h2_pt_ice:
			p->ramp += time4;
			if ((int)p->ramp >= 16)
				p->die = -1;
			else
				p->draw.color = ramp5[(int)p->ramp];
			p->vel[2] -= grav;
			break;

		case h2_pt_spell:
			p->ramp += time2;
			if ((int)p->ramp >= 16)
				p->die = -1;
			else
				p->draw.color = ramp7[(int)p->ramp];
		/* p->vel[2] += grav * 2; */
			break;

		case h2_pt_test:
			p->vel[2] += 1.3;
			p->ramp += time3;
			if ((int)p->ramp >= 13 || ((int)p->ramp > 10 && (int)p->vel[2] < 20) )
				p->die = -1;
			else
				p->draw.color = ramp8[(int)p->ramp];
			break;

		case h2_pt_quake:
			p->vel[0] *= 1.05;
			p->vel[1] *= 1.05;
			p->vel[2] -= grav * 4;
			break;

		case h2_pt_rd:
			if (!frametime)
				break;

			p->ramp += percent;
			if ((int)p->ramp > 50)
			{
				p->ramp = 50;
				p->die = -1;
			}
			p->draw.color = 256 + 16 + 16 - (p->ramp / (50/16));

			VectorSubtract(rider_origin, p->draw.org, diff);

			/*
			p->draw.org[0] += diff[0] * p->ramp / 80;
			p->draw.org[1] += diff[1] * p->ramp / 80;
			p->draw.org[2] += diff[2] * p->ramp / 80;
			*/
			vel0 = 1 / (51 - p->ramp);
			p->draw.org[0] += diff[0] * vel0;
			p->draw.org[1] += diff[1] * vel0;
			p->draw.org[2] += diff[2] * vel0;

			break;

		case h2_pt_gravwell:
			if (!frametime)
				break;

			p->ramp += percent;
			if ((int)p->ramp > 35)
			{
				p->ramp = 35;
				p->die = -1;
			}

			VectorSubtract(rider_origin, p->draw.org, diff);
			/*
			p->draw.org[0] += diff[0] * p->ramp / 80;
			p->draw.org[1] += diff[1] * p->ramp / 80;
			p->draw.org[2] += diff[2] * p->ramp / 80;
			*/

			vel0 = 1 / (36 - p->ramp);
			p->draw.org[0] += diff[0] * vel0;
			p->draw.org[1] += diff[1] * vel0;
			p->draw.org[2] += diff[2] * vel0;

			break;

		case h2_pt_vorpal:
			--p->draw.color;
			if ((int)p->draw.color <= 37 + 256)
				p->die = -1;
			break;

		case h2_pt_setstaff:
			p->ramp += time1;
			if ((int)p->ramp >= 16)
				p->die = -1;
			else
				p->draw.color = ramp9[(int)p->ramp];

			p->vel[0] *= 1.08 * percent;
			p->vel[1] *= 1.08 * percent;
			p->vel[2] -= grav2;
			break;

		case h2_pt_redfire:
			p->ramp += frametime * 3;
			if ((int)p->ramp >= 8)
				p->die = -1;
			else
				p->draw.color = ramp12[(int)p->ramp] + 256;

			p->vel[0] *= .9;
			p->vel[1] *= .9;
			p->vel[2] += grav/2;
			break;

		case h2_pt_magicmissile:
			--p->draw.color;
			if ((int)p->draw.color < 149)
				p->draw.color = 149;
			p->ramp += time1;
			if ((int)p->ramp > 16)
				p->die = -1;
			break;

		case h2_pt_boneshard:
			--p->draw.color;
			if ((int)p->draw.color < 368)
				p->die = -1;
			break;

		case h2_pt_scarab:
			--p->draw.color;
			if ((int)p->draw.color < 250)
				p->die = -1;
			break;

		case h2_pt_darken:
			p->vel[2] -= grav;	/* Also gravity */
			--p->draw.color;
			colindex = 0;
			while (colindex < 224)
			{
				if (colindex == 192 || colindex == 200)
					colindex += 8;
				else
					colindex += 16;
				if (p->draw.color == colindex)
					p->die = -1;
			}
		    break;
		}
		/* How far that was, for an upscaler: not all of it is p->vel's */
		VectorSubtract (p->draw.org, p->draw.vel, p->draw.vel);
	}
}

void H2_R_InitParticles (void)
{
	h2_particles = (h2_particle_t *) Hunk_Alloc (H2_PARTICLES * sizeof(h2_particle_t));
	h2_drops = (particle_t *) Hunk_Alloc (H2_DROPS * sizeof(particle_t));
	H2_R_ClearParticles ();
}

void H2_R_ClearParticles (void)
{
	int	i;

	h2_active_particles = NULL;
	r_over_particles = NULL;
	h2_free_particles = h2_particles;
	for (i = 0; i < H2_PARTICLES - 1; i++)
		h2_particles[i].next = &h2_particles[i + 1];
	h2_particles[H2_PARTICLES - 1].next = NULL;
	active_particles = NULL;
}

/* The list the renderers draw */
void H2_R_LinkParticles (void)
{
	static const signed char	flake[4][2] = {{1, 0}, {0, 1}, {-1, 0}, {0, -1}};
	h2_particle_t	*p;
	particle_t	*d, **to;
	/* those that light comes through go last */
	particle_t	*over = NULL, *solid = NULL, *last = NULL;
	int		i, drops = 0;

	for (p = h2_active_particles; p; p = p->next)
	{
		to = p->draw.color >= 256 ? &over : &solid;
		if (to == &solid && !solid)
			last = &p->draw;
		p->draw.next = *to;
		*to = &p->draw;
		if (p->type != h2_pt_rain && p->type != h2_pt_snow)
			continue;
		for (i = 0; i < (p->type == h2_pt_rain ? 4 : p->count - 1) && drops < H2_DROPS; i++)
		{
			d = &h2_drops[drops++];
			*d = p->draw;
			if (p->type == h2_pt_rain)
				VectorMA (p->draw.org, 0.001f * (i + 1), p->vel, d->org);
			else
			{
				VectorMA (p->draw.org, flake[i & 3][0], vright, d->org);
				VectorMA (d->org, flake[i & 3][1], vup, d->org);
			}
			d->next = *to;
			*to = d;
		}
	}
	if (last)
		last->next = over;
	active_particles = solid ? solid : over;
	r_over_particles = !over ? NULL : last ? &last->next : &active_particles;
}

/* ----------------------------------------------------------------------
 * Save states
 * ------------------------------------------------------------------- */

#define PART_WORDS 16

void
H2_PartState(state_t *st)
{
    h2_particle_t *p, **link = &h2_active_particles;
    int i, bits, count = 0;

    State_Words(st, rider_origin, 3);
    State_Word(st, &tracercount);
    if (st->loading)
	H2_R_ClearParticles();
    else {
	const int room = st->failed ? 0
	    : (int)((st->size - st->at) / (PART_WORDS * 4)) - 1;
	for (p = h2_active_particles; p && count < room; p = p->next)
	    count++;
    }
    State_Range(st, &count, 0, H2_PARTICLES);
    for (i = 0, p = h2_active_particles; i < count && !st->failed; i++) {
	if (st->loading) {
	    p = h2_free_particles;
	    h2_free_particles = p->next;
	    p->next = NULL;
	    *link = p;
	    link = &p->next;
	}
	bits = p->type | p->flags << 8 | p->count << 16;
	State_Words(st, p->draw.org, 3);
	State_Word(st, &p->draw.color);
	State_Words(st, p->vel, 3);
	State_Words(st, p->min_org, 3);
	State_Words(st, p->max_org, 3);
	State_Word(st, &p->ramp);
	State_Word(st, &p->die);
	State_Word(st, &bits);
	p->type  = (byte)bits;
	p->flags = (byte)(bits >> 8);
	p->count = (byte)(bits >> 16);
	p = p->next;
    }
}

/* (forget.h) */
void H2_PartForget(void)
{
   FORGET(h2_active_particles);
   FORGET(h2_free_particles);
   FORGET(h2_particles);
   FORGET(h2_drops);
}
