/*
Copyright (C) 1996-1997 Id Software, Inc.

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
/* r_light.c */

#include "quakedef.h"
#include "r_local.h"

extern int coloredlights;

/*
==================
R_AnimateLight
==================
*/
void R_AnimateLight(void)
{
   int j, k;

   /* light animations
    * 'm' is normal light, 'a' is no light, 'z' is double bright */
   const int i = cl.time > 0 && cl.time < CL_TIME_MOST ? (int)(cl.time * 10) : 0;

   for (j = 0; j < MAX_LIGHTSTYLES; j++)
   {
      if (!cl_lightstyle[j].length)
      {
         d_lightstylevalue[j] = 256;
         continue;
      }
      k = i % cl_lightstyle[j].length;
      k = cl_lightstyle[j].map[k] - 'a';
      k = k * 22;
      d_lightstylevalue[j] = k;
   }
}


/*
=============================================================================

DYNAMIC LIGHTS

=============================================================================
*/

/*
=============
R_MarkLights
=============
*/
void R_MarkLights (dlight_t *light, int num, mnode_t *node)  /* qbism- adapted from MH tute - increased dlights */
{
   mplane_t   *splitplane;
   float      dist;
   msurface_t   *surf;
   int         i;

start:
   if (node->contents < 0)
      return;

   splitplane = node->plane;
   dist = DotProduct (light->origin, splitplane->normal) - splitplane->dist;

   if (dist > light->radius)
   {
      node = node->children[0];
      goto start;
   }

   if (dist < -light->radius)
   {
      node = node->children[1];
      goto start;
   }

   /* mark the surfaces */
   surf = cl.worldmodel->surfaces + node->firstsurface;

   for (i = 0; i < node->numsurfaces; i++, surf++)
   {
      if (surf->dlightframe != r_framecount)
      {
         memset (surf->dlightbits, 0, sizeof (surf->dlightbits));
         surf->dlightframe = r_framecount;
      }

      surf->dlightbits[num >> 5] |= 1 << (num & 31);
   }

   R_MarkLights (light, num, node->children[0]);
   R_MarkLights (light, num, node->children[1]);
}


/*
=============
R_PushDlights
=============
*/
void R_PushDlights(mnode_t *headnode) /* qbism- from MH tute - increased dlights */
{
    int i;
    dlight_t *l = cl_dlights;

    for (i = 0; i < MAX_DLIGHTS; i++, l++)
    {
       if (l->die <= 0 || (l->radius <= 0) || l->models)
          continue;

       R_MarkLights(l, i, headnode);
    }
}


/*
=============================================================================

LIGHT SAMPLING

=============================================================================
*/

/* Finds the surface under start, down to end, and where on its lightmap
 * that is, in sixteenths of a sample. */
static const msurface_t *R_LightTrace(const mnode_t *node, const vec3_t start,
                                      const vec3_t end, int *ds, int *dt)
{
   const msurface_t *surf;
   vec3_t from, mid;
   int i;

   VectorCopy(start, from);
   while (node->contents >= 0)
   {
      const mplane_t *plane = node->plane;
      float front, back, frac;
      int side;

      if (plane->type < 3)
      {
         front = from[plane->type] - plane->dist;
         back  = end[plane->type] - plane->dist;
      }
      else
      {
         front = DotProduct(from, plane->normal) - plane->dist;
         back  = DotProduct(end, plane->normal) - plane->dist;
      }
      side = front < 0;
      if ((back < 0) == side)
      {
         node = node->children[side];
         continue;
      }

      frac   = front / (front - back);
      mid[0] = from[0] + (end[0] - from[0]) * frac;
      mid[1] = from[1] + (end[1] - from[1]) * frac;
      mid[2] = from[2] + (end[2] - from[2]) * frac;

      /* the near side first */
      surf = R_LightTrace(node->children[side], from, mid, ds, dt);
      if (surf)
         return surf;

      /* then what lies on this plane */
      surf = cl.worldmodel->surfaces + node->firstsurface;
      for (i = 0; i < node->numsurfaces; i++, surf++)
      {
         const mtexinfo_t *tex = surf->texinfo;
         int s, t;

         if (surf->flags & SURF_DRAWTILED)
            continue;		/* no lightmaps */
         s = (int)(DotProduct(mid, tex->vecs[0]) + tex->vecs[0][3]);
         t = (int)(DotProduct(mid, tex->vecs[1]) + tex->vecs[1][3]);
         if (s < surf->texturemins[0] || t < surf->texturemins[1])
            continue;
         s -= surf->texturemins[0];
         t -= surf->texturemins[1];
         if (s > surf->extents[0] || t > surf->extents[1])
            continue;
         *ds = s;
         *dt = t;
         return surf;
      }

      /* and the far side */
      VectorCopy(mid, from);
      node = node->children[!side];
   }
   return NULL;
}

/* What is under a point does not change, and most things stand still:
 * the traces down are kept by where they started.  Emptied for a new
 * level (R_NewMap); it holds nothing a save state would miss. */
#define GROUND_SLOTS 512
static ground_t r_grounds[GROUND_SLOTS];

void R_ClearGrounds(void)
{
   memset(r_grounds, 0, sizeof(r_grounds));
}

ground_t *R_Ground(const vec3_t p)
{
   unsigned bits[3], h;
   ground_t *g;

   memcpy(bits, p, sizeof(bits));
   h = (bits[0] * 73856093u) ^ (bits[1] * 19349663u) ^ (bits[2] * 83492791u);
   g = &r_grounds[(h ^ (h >> 15)) % GROUND_SLOTS];
   if (memcmp(g->origin, p, sizeof(g->origin)))
   {
      VectorCopy(p, g->origin);
      g->known = 0;
   }
   return g;
}

static int R_LightSample(const msurface_t *surf, int ds, int dt)
{
   const byte *lightmap = surf->samples;
   const int smax = (surf->extents[0] >> 4) + 1;
   const int size = smax * ((surf->extents[1] >> 4) + 1);
   unsigned r = 0;
   int maps;

   if (!lightmap)
      return 0;
   lightmap += (dt >> 4) * smax + (ds >> 4);
   for (maps = 0; maps < MAXLIGHTMAPS && surf->styles[maps] != 255; maps++)
   {
      r += *lightmap * (unsigned)d_lightstylevalue[surf->styles[maps]];
      lightmap += size;
   }
   return (int)(r >> 8);
}

/* LordHavoc: .lit support begin */
static void R_LightSampleRGB(const msurface_t *surf, int ds, int dt, vec3_t color)
{
	/* LordHavoc: enhanced to interpolate lighting */
	const byte *lightmap;
	int maps, line3, dsfrac = ds & 15, dtfrac = dt & 15, r00 = 0, g00 = 0, b00 = 0, r01 = 0, g01 = 0, b01 = 0, r10 = 0, g10 = 0, b10 = 0, r11 = 0, g11 = 0, b11 = 0;
	float scale;
	if (!surf->samples)
		return;
	line3 = ((surf->extents[0]>>4)+1)*3;

	lightmap = surf->samples + ((dt>>4) * ((surf->extents[0]>>4)+1) + (ds>>4))*3; /* LordHavoc: *3 for color */

	for (maps = 0;maps < MAXLIGHTMAPS && surf->styles[maps] != 255;maps++)
	{
		scale = (float) d_lightstylevalue[surf->styles[maps]] * 1.0 / 256.0;
		r00 += (float) lightmap[      0] * scale;g00 += (float) lightmap[      1] * scale;b00 += (float) lightmap[2] * scale;
		r01 += (float) lightmap[      3] * scale;g01 += (float) lightmap[      4] * scale;b01 += (float) lightmap[5] * scale;
		r10 += (float) lightmap[line3+0] * scale;g10 += (float) lightmap[line3+1] * scale;b10 += (float) lightmap[line3+2] * scale;
		r11 += (float) lightmap[line3+3] * scale;g11 += (float) lightmap[line3+4] * scale;b11 += (float) lightmap[line3+5] * scale;
		lightmap += ((surf->extents[0]>>4)+1) * ((surf->extents[1]>>4)+1)*3; /* LordHavoc: *3 for colored lighting */
	}

	color[0] = (float) ((int) ((((((((r11-r10) * dsfrac) >> 4) + r10)-((((r01-r00) * dsfrac) >> 4) + r00)) * dtfrac) >> 4) + ((((r01-r00) * dsfrac) >> 4) + r00)));
	color[1] = (float) ((int) ((((((((g11-g10) * dsfrac) >> 4) + g10)-((((g01-g00) * dsfrac) >> 4) + g00)) * dtfrac) >> 4) + ((((g01-g00) * dsfrac) >> 4) + g00)));
	color[2] = (float) ((int) ((((((((b11-b10) * dsfrac) >> 4) + b10)-((((b01-b00) * dsfrac) >> 4) + b00)) * dtfrac) >> 4) + ((((b01-b00) * dsfrac) >> 4) + b00)));
}
/* LordHavoc: .lit support end */

/*
 * FIXME - check what the callers do, but I don't think this will check the
 * light value of a bmodel below the point. Models could easily be standing on
 * a func_plat or similar...
 */

vec3_t lightcolor; /* for colored lighting */
extern int coloredlights;

/* Light that is not the ground's: it has no colour of its own, and takes
 * from that of the ground */
void R_LightColorAdd(float light)
{
   lightcolor[0] += light;
   lightcolor[1] += light;
   lightcolor[2] += light;
}

int R_LightPoint(vec3_t p)
{
   ground_t *g;
   int r = 0;

   if (!cl.worldmodel->lightdata)
   {
      lightcolor[0] = lightcolor[1] = lightcolor[2] = 255;
      return 255;
   }

   g = R_Ground(p);
   if (!(g->known & GROUND_LIGHT))
   {
      vec3_t end;
      end[0]   = p[0];
      end[1]   = p[1];
      end[2]   = p[2] - (8192 + 2);
      g->surf  = R_LightTrace(cl.worldmodel->nodes, p, end, &g->ds, &g->dt);
      g->known |= GROUND_LIGHT;
   }

   if (coloredlights)
   {
      lightcolor[0] = lightcolor[1] = lightcolor[2] = 0;
      if (g->surf)
         R_LightSampleRGB(g->surf, g->ds, g->dt, lightcolor);
      return ((lightcolor[0] + lightcolor[1] + lightcolor[2]) * (1.0f / 3.0f));
   }

   if (g->surf)
      r = R_LightSample(g->surf, g->ds, g->dt);
   if (r < r_refdef.ambientlight)
      r = r_refdef.ambientlight;
   return r;
}
