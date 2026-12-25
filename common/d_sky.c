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
/* d_sky.c */

#include "quakedef.h"
#include "client.h"
#include "halflife.h"
#include "r_local.h"
#include "d_local.h"

#define SKY_SPAN_SHIFT	5
#define SKY_SPAN_MAX	(1 << SKY_SPAN_SHIFT)

static float   timespeed1, timespeed2; /* Manoel Kasimier - smooth sky */

byte *skyunderlay;
byte *skyoverlay;

/*
=================
D_Sky_uv_To_st
=================
*/
static void D_Sky_uv_To_st (int u, int v, fixed16_t *s, fixed16_t *t
               , fixed16_t *s2, fixed16_t *t2)
{
   vec3_t   end;

   /* ToChriS - begin */
   float wu = (u - xcenter) / xscale;
   float wv = (ycenter - v) / yscale;

   end[0] = vpn[0] + wu*vright[0] + wv*vup[0];
   end[1] = vpn[1] + wu*vright[1] + wv*vup[1];
   end[2] = vpn[2] + wu*vright[2] + wv*vup[2];
   /* ToChriS - end */
   end[2] *= 3;
   VectorNormalize (end);
   *s = (int)((timespeed1 + 6*(SKYSIZE/2-1)*end[0]) * 0x10000); /* Manoel Kasimier - smooth sky - edited */
   *t = (int)((timespeed1 + 6*(SKYSIZE/2-1)*end[1]) * 0x10000); /* Manoel Kasimier - smooth sky - edited */
   *s2 = (int)((timespeed2 + 6*(SKYSIZE/2-1)*end[0]) * 0x10000); /* Manoel Kasimier - smooth sky */
   *t2 = (int)((timespeed2 + 6*(SKYSIZE/2-1)*end[1]) * 0x10000); /* Manoel Kasimier - smooth sky */
}


static unsigned char D_DrawSkyPixelOpaque (unsigned char pixel1, unsigned char pixel2)
{
   return pixel2 ? pixel2 : pixel1;
}

/* Half-Life's: which of the box's pictures is in a direction, and where in
 * it, in 16.16 */
static int D_SkySide (const float *dir, fixed16_t *s, fixed16_t *t)
{
   const float x = fabsf(dir[0]), y = fabsf(dir[1]), z = fabsf(dir[2]);
   const int side = z >= x && z >= y ? (dir[2] > 0 ? 4 : 5)
      : x >= y ? (dir[0] > 0 ? 0 : 1) : (dir[1] > 0 ? 2 : 3);
   const hl_skyside_t *at = &hl_skysides[side];
   const float in = 0.5f / (fabsf(dir[at->in]) + 1e-20f);
   const float across = 0.5f + dir[at->right] * at->rightsign * in;
   const float down   = 0.5f - dir[at->up] * at->upsign * in;

   *s = (int)(across * hl_sky.width[side] * 65536.0f);
   *t = (int)(down * hl_sky.height[side] * 65536.0f);
   return side;
}

static void D_DrawSkyBox (espan_t *pspan)
{
   do
   {
      uint8_t *pdest = (uint8_t *)d_viewbuffer + screenwidth * pspan->v + pspan->u;
      const float wv = (ycenter - pspan->v) / yscale;
      int u = pspan->u, count = pspan->count, i;
      float dir[3], step[3];

      for (i = 0; i < 3; i++)
      {
         step[i] = vright[i] / xscale;
         dir[i]  = vpn[i] + (u - xcenter) * step[i] + wv * vup[i];
      }
      while (count > 0)
      {
         int n = count > 16 ? 16 : count;
         fixed16_t s, t, s2, t2;
         float ahead[3];
         const int side = D_SkySide(dir, &s, &t);
         const int w = hl_sky.width[side], h = hl_sky.height[side];
         const byte *data = hl_sky.data[side];

         for (i = 0; i < 3; i++)
            ahead[i] = dir[i] + n * step[i];
         if (D_SkySide(ahead, &s2, &t2) != side)
         {
            /* an edge of the box is in it: one at a time */
            n = 1;
            for (i = 0; i < 3; i++)
               ahead[i] = dir[i] + step[i];
            s2 = s;
            t2 = t;
         }
         s2 = (s2 - s) / n;
         t2 = (t2 - t) / n;
         count -= n;
         do
         {
            int x = s >> 16, y = t >> 16;
            x = x < 0 ? 0 : x >= w ? w - 1 : x;
            y = y < 0 ? 0 : y >= h ? h - 1 : y;
            *pdest++ = data[y * w + x];
            s += s2;
            t += t2;
         } while (--n);
         for (i = 0; i < 3; i++)
            dir[i] = ahead[i];
      }
   } while ((pspan = pspan->pnext) != NULL);
}

/*
=================
D_DrawSkyScans8
=================
*/
void D_DrawSkyScans8 (espan_t *pspan)
{
   fixed16_t      s, t;
   fixed16_t sstep = 0;   /* keep compiler happy */
   fixed16_t tstep = 0;   /* ditto */

   if (cl.worldmodel && cl.worldmodel->halflife && hl_sky.sides)
   {
      D_DrawSkyBox(pspan);
      return;
   }
   timespeed1=skytime*skyspeed;
   timespeed2=timespeed1*2.0;

   do
   {
      fixed16_t      snext, tnext, s2, t2;
      uint8_t *pdest = (uint8_t*)((byte *)d_viewbuffer +
            (screenwidth * pspan->v) + pspan->u);
      int count      = pspan->count;

      /* calculate the initial s & t */
      int u = pspan->u;
      int v = pspan->v;

      D_Sky_uv_To_st (u, v, &s, &t, &s2, &t2); /* Manoel Kasimier - smooth sky - edited */

      do
      {
         int sstep2 = 0;
         int tstep2 = 0;
         fixed16_t snext2 = 0;
         fixed16_t tnext2 = 0;
         int spancount    = count;

         if (count >= SKY_SPAN_MAX)
            spancount = SKY_SPAN_MAX;

         count -= spancount;

         if (count)
         {
            u += spancount;

            /* calculate s and t at far end of span, */
            /* calculate s and t steps across span by shifting */
            D_Sky_uv_To_st (u, v, &snext, &tnext, &snext2, &tnext2); /* Manoel Kasimier - smooth sky - edited */

            sstep = (snext - s) >> SKY_SPAN_SHIFT;
            tstep = (tnext - t) >> SKY_SPAN_SHIFT;

            sstep2 = (snext2 - s2) >> SKY_SPAN_SHIFT; /* Manoel Kasimier - smooth sky */
            tstep2 = (tnext2 - t2) >> SKY_SPAN_SHIFT; /* Manoel Kasimier - smooth sky */

         }
         else
         {
            /* calculate s and t at last pixel in span, */
            /* calculate s and t steps across span by division */
            int spancountminus1 = (float)(spancount - 1);

            if (spancountminus1 > 0)
            {
               u += spancountminus1;
               D_Sky_uv_To_st (u, v, &snext, &tnext, &snext2, &tnext2); /* Manoel Kasimier - smooth sky - edited */

               sstep = (snext - s) / spancountminus1;
               tstep = (tnext - t) / spancountminus1;
               sstep2 = (snext2 - s2) / spancountminus1; /* Manoel Kasimier - smooth sky */
               tstep2 = (tnext2 - t2) / spancountminus1; /* Manoel Kasimier - smooth sky */
            }
         }

         do
         {
            /* Manoel Kasimier - smooth sky - begin */
            *pdest++ = D_DrawSkyPixelOpaque(skyunderlay[((t  & R_SKY_TMASK) >> 8) + ((s  & R_SKY_SMASK) >> 16)],
                  skyoverlay [((t2 & R_SKY_TMASK) >> 8) + ((s2 & R_SKY_SMASK) >> 16)]);
            /* Manoel Kasimier - smooth sky - end */
            s += sstep;
            t += tstep;
            s2 += sstep2; /* Manoel Kasimier - smooth sky */
            t2 += tstep2; /* Manoel Kasimier - smooth sky */
         } while (--spancount > 0);

         s = snext;
         t = tnext;
         s2 = snext2; /* Manoel Kasimier - smooth sky */
         t2 = tnext2; /* Manoel Kasimier - smooth sky */

      } while (count > 0);
   } while ((pspan = pspan->pnext) != NULL);
}
