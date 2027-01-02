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
/* d_part.c: software driver module for drawing particles */

#include "gpu_walls.h"
#include "quakedef.h"
#include "halflife.h"
#include "d_local.h"


/*
==============
D_EndParticles
==============
*/
void D_EndParticles(void)
{
   /* not used by software driver */
}


/*
==============
D_StartParticles
==============
*/
void D_StartParticles(void)
{
   /* not used by software driver */
}


/* Which way it goes, for an upscaler (GPU_PIXEL_DRAW) */
static int D_ParticleWay(const particle_t *p, float zi, int u, int v, qboolean over)
{
   const float by   = -r_particle_step * zi;
   const float deep = DotProduct(p->vel, r_ppn);

   return GpuMotion_Way(
         (DotProduct(p->vel, r_pright) - (u - xcenter) * deep) * by,
         (-DotProduct(p->vel, r_pup) - (v - ycenter) * deep) * by, over ? zi : 0.0f);
}

/*
==============
D_DrawParticle
==============
*/
void D_DrawParticle(particle_t *pparticle)
{
   const byte color = view_map[(int)pparticle->color & 255];
   vec3_t local, transformed;
   float zi;
   byte *pdest;
   short *pz;
   int i, izi, pix, count, u, v;

   /* transform point */
   VectorSubtract(pparticle->org, r_origin, local);

   transformed[0] = DotProduct(local, r_pright);
   transformed[1] = DotProduct(local, r_pup);
   transformed[2] = DotProduct(local, r_ppn);

   if (transformed[2] < PARTICLE_Z_CLIP)
      return;

   /* project the point
    * FIXME: preadjust xcenter and ycenter */
   zi = 1.0 / transformed[2];
   u = (int)(xcenter + zi * transformed[0] + 0.5);
   v = (int)(ycenter - zi * transformed[1] + 0.5);

   if ((v > d_vrectbottom_particle) ||
         (u > d_vrectright_particle) || (v < d_vrecty) || (u < d_vrectx))
      return;

   izi = (int)(zi * 0x8000);

   pix = izi >> d_pix_shift;

   if (pix < d_pix_min)
      pix = d_pix_min;
   else if (pix > d_pix_max)
      pix = d_pix_max;

   if (gpu_walls.moves && gpu_walls.on
         && GpuPixels_Room(pix * (pix << d_y_aspect_shift), GPU_PIXEL_DRAW))
   {
      const int way = D_ParticleWay(pparticle, zi, u, v, false);

      for (count = 0; count < pix << d_y_aspect_shift; count++)
         for (i = 0; i < pix; i++)
            GpuPixels_Put(u + i, v + count, GPU_PIXEL_DRAW | color, izi, way);
      return;
   }
   if (gpu_walls.on)
      GpuPixels_Begin(u, v, u + pix, v + (pix << d_y_aspect_shift));
   pz = d_pzbuffer + (d_zwidth * v) + u;
   pdest = d_viewbuffer + d_scantable[v] + u;

   switch (pix)
   {
      case 1:
         count = 1 << d_y_aspect_shift;

         for (; count; count--, pz += d_zwidth, pdest += screenwidth)
         {
            if (pz[0] <= izi)
            {
               pz[0] = izi;
               pdest[0] = color;
            }
         }
         break;

      case 2:
         count = 2 << d_y_aspect_shift;

         for (; count; count--, pz += d_zwidth, pdest += screenwidth)
         {
            if (pz[0] <= izi)
            {
               pz[0] = izi;
               pdest[0] = color;
            }

            if (pz[1] <= izi)
            {
               pz[1] = izi;
               pdest[1] = color;
            }
         }
         break;

      case 3:
         count = 3 << d_y_aspect_shift;

         for (; count; count--, pz += d_zwidth, pdest += screenwidth)
         {
            if (pz[0] <= izi)
            {
               pz[0] = izi;
               pdest[0] = color;
            }

            if (pz[1] <= izi)
            {
               pz[1] = izi;
               pdest[1] = color;
            }

            if (pz[2] <= izi)
            {
               pz[2] = izi;
               pdest[2] = color;
            }
         }
         break;

      case 4:
         count = 4 << d_y_aspect_shift;

         for (; count; count--, pz += d_zwidth, pdest += screenwidth)
         {
            if (pz[0] <= izi)
            {
               pz[0] = izi;
               pdest[0] = color;
            }

            if (pz[1] <= izi)
            {
               pz[1] = izi;
               pdest[1] = color;
            }

            if (pz[2] <= izi)
            {
               pz[2] = izi;
               pdest[2] = color;
            }

            if (pz[3] <= izi)
            {
               pz[3] = izi;
               pdest[3] = color;
            }
         }
         break;

      default:
         count = pix << d_y_aspect_shift;

         for (; count; count--, pz += d_zwidth, pdest += screenwidth)
         {
            for (i = 0; i < pix; i++)
            {
               if (pz[i] <= izi)
               {
                  pz[i] = izi;
                  pdest[i] = color;
               }
            }
         }
         break;
   }
}

/* One of Hexen II's that light comes through */
void D_DrawParticleOver(const particle_t *p)
{
   const byte *row = r_tinttab + (((int)p->color & 255) << 8);
   vec3_t local;
   float zi, z;
   int u, v, x, y, pix, izi;

   VectorSubtract(p->org, r_origin, local);
   z = DotProduct(local, r_ppn);
   if (z < PARTICLE_Z_CLIP)
      return;
   zi = 1.0f / z;
   u = (int)(xcenter + zi * DotProduct(local, r_pright) + 0.5f);
   v = (int)(ycenter - zi * DotProduct(local, r_pup) + 0.5f);
   if (v > d_vrectbottom_particle || u > d_vrectright_particle
         || v < d_vrecty || u < d_vrectx)
      return;
   izi = (int)(zi * 0x8000);
   pix = izi >> d_pix_shift;
   pix = pix < d_pix_min ? d_pix_min : pix > d_pix_max ? d_pix_max : pix;
   if (gpu_walls.on)
   {
      const int high = pix << d_y_aspect_shift;

      /* (as pixels first where an upscaler is told: they know a way) */
      if (!gpu_walls.moves && GpuWalls_Particle(u, v, pix, high, (int)p->color, izi))
         return;
      if (GpuPixels_Room(pix * (pix << d_y_aspect_shift), GPU_PIXEL_TINT))
      {
         const int way = gpu_walls.moves && R_TINT_HIDES((int)p->color)
               ? D_ParticleWay(p, zi, u, v, true) : 0;

         for (y = 0; y < high; y++)
            for (x = 0; x < pix; x++)
               GpuPixels_Put(u + x, v + y, GPU_PIXEL_TINT | ((int)p->color & 255), izi, way);
         return;
      }
      if (gpu_walls.moves && GpuWalls_Particle(u, v, pix, high, (int)p->color, izi))
         return;
      GpuWalls_Give();
   }
   for (y = 0; y < pix << d_y_aspect_shift; y++)
   {
      const short *pz = d_pzbuffer + d_zwidth * (v + y) + u;
      byte *pdest     = d_viewbuffer + d_scantable[v + y] + u;
      for (x = 0; x < pix; x++)
         if (pz[x] <= izi)
            pdest[x] = row[pdest[x]];
   }
}
