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
/* d_sprite.c: software top-level rasterization driver module for drawing */
/* sprites */

#include <float.h>

#include "d_local.h"
#include "r_local.h"
#include "quakedef.h"
#include "halflife.h"
#include "render.h"
#include "hl_api.h"
#include "hl_client.h"
#include "gpu_walls.h"

static int sprite_height;
static int minindex, maxindex;
static int sprite_first;	/* its first line */
static int sprite_over;	/* the one that the GPU lays it over with */

/* A sprite laid over the picture: what its colours put in, and what is
 * left of those there, to 63 as palmap2 is asked. */
extern byte palmap2[64][64][64];
static byte sprite_adds[256][3], sprite_leaves[256][3];
static qboolean sprite_made;	/* they are D_SpriteOverTables' last */

static void D_SpriteOverTables(void)
{
   const byte *pal = view_palette;
   const int alpha = r_spritelook.alpha;
   const int left  = r_spritelook.mode == SPRITE_ADD ? 255 : 255 - alpha;
   static spritelook_t made;
   static byte of[768];
   int i, j;

   /* (the many faces of a beam have the same) */
   if (sprite_made && made.mode == r_spritelook.mode && made.alpha == alpha
         && !memcmp(made.color, r_spritelook.color, sizeof(made.color))
         && !memcmp(of, pal, sizeof(of)))
      return;
   memcpy(of, pal, sizeof(of));
   made  = r_spritelook;
   sprite_made = true;

   for (i = 0; i < 256; i++, pal += 3)
      for (j = 0; j < 3; j++)
      {
         sprite_adds[i][j]   = (pal[j] * r_spritelook.color[j] / 255) * alpha / 255 >> 2;
         sprite_leaves[i][j] = pal[j] * left / 255 >> 2;
      }
}

/* The same for the GPU: the sums are of quarters there */
static void D_SpriteMakeOver(gpu_over_t *over)
{
   int i;

   D_SpriteOverTables();
   for (i = 0; i < 256; i++)
   {
      const byte *a = sprite_adds[i], *b = sprite_leaves[i];

      over->adds[i]   = (unsigned)(a[0] << 2 | a[1] << 10 | a[2] << 18);
      over->leaves[i] = (unsigned)(b[0] << 2 | b[1] << 10 | b[2] << 18);
   }
}

/* One that covers does it in so many steps, each with sums of its own */
#define COVERS 16
static byte cover_step[256];
static byte cover_adds[COVERS][3], cover_leaves[COVERS][256][3];
static byte cover_look[7];	/* what they are of */
static int cover_overs[COVERS], cover_made;

static void D_CoverSteps(void)
{
   static int alpha = -1;
   int i;

   if (alpha == r_spritelook.alpha)
      return;
   alpha = r_spritelook.alpha;
   for (i = 0; i < 255; i++)
      cover_step[i] = (byte)((i * alpha / 254 * (COVERS - 1) + 127) / 255);
}

static void D_CoverTables(void)
{
   static byte of[768];
   const byte *pal = view_palette;
   byte now[7];
   int i, j, k;

   memcpy(now, r_spritelook.color, 3);
   memcpy(now + 3, r_spritelook.cover, 3);
   now[6] = (byte)r_spritelook.mode;
   if (memcmp(of, pal, sizeof(of)) || memcmp(cover_look, now, sizeof(now)))
   {
      for (k = 0; k < COVERS; k++)
      {
         const int much = k * 255 / (COVERS - 1);
         const int left = r_spritelook.mode == SPRITE_COVER_ADD ? 255 : 255 - much;

         for (j = 0; j < 3; j++)
            cover_adds[k][j] = (byte)((r_spritelook.cover[j] * r_spritelook.color[j] / 255)
                  * much / 255 >> 2);
         for (i = 0; i < 256; i++)
            for (j = 0; j < 3; j++)
               cover_leaves[k][i][j] = (byte)(pal[i * 3 + j] * left / 255 >> 2);
      }
      memcpy(of, pal, sizeof(of));
      memcpy(cover_look, now, sizeof(now));
   }
   D_CoverSteps();
}

static void D_CoverMakeOver(gpu_over_t *over)
{
   const byte *a = cover_adds[cover_made];
   int i;

   for (i = 0; i < 256; i++)
   {
      const byte *b = cover_leaves[cover_made][i];

      over->adds[i]   = (unsigned)(a[0] << 2 | a[1] << 10 | a[2] << 18);
      over->leaves[i] = (unsigned)(b[0] << 2 | b[1] << 10 | b[2] << 18);
   }
}

/* They follow one another.  false: the GPU has no room for them */
static qboolean D_CoverOvers(void)
{
   byte key[8];

   memset(key, 0, sizeof(key));
   key[0] = (byte)(1 + r_spritelook.mode);
   memcpy(key + 2, r_spritelook.color, 3);
   memcpy(key + 5, r_spritelook.cover, 3);
   for (cover_made = 1; cover_made < COVERS; cover_made++)
   {
      key[1] = (byte)cover_made;
      cover_overs[cover_made] = GpuWalls_OverFor(key, D_CoverMakeOver);
      if (cover_overs[cover_made] < 0
            || cover_overs[cover_made] != cover_overs[1] + cover_made - 1)
         return false;
   }
   return true;
}

static INLINE byte D_CoverOver(int step, byte there)
{
   const byte *a = cover_adds[step], *b = cover_leaves[step][there];
   int red = a[0] + b[0], green = a[1] + b[1], blue = a[2] + b[2];

   return palmap2[red > 63 ? 63 : red][green > 63 ? 63 : green][blue > 63 ? 63 : blue];
}

static int D_SpriteOverFor(void)
{
   byte key[8];

   memset(key, 0, sizeof(key));
   key[0] = (byte)(1 + r_spritelook.mode);
   key[1] = (byte)r_spritelook.alpha;
   key[2] = r_spritelook.color[0];
   key[3] = r_spritelook.color[1];
   key[4] = r_spritelook.color[2];
   return GpuWalls_OverFor(key, D_SpriteMakeOver);
}

static void D_GlassLook(const struct hl_look_s *look)
{
   r_spritelook.mode  = look->rendermode == HL_RENDER_ADD ? SPRITE_ADD : SPRITE_MIX;
   r_spritelook.alpha = look->alpha;
   memset(r_spritelook.color, 255, sizeof(r_spritelook.color));
}

int D_GlassOver(const struct hl_look_s *look)
{
   D_GlassLook(look);
   return D_SpriteOverFor();
}

static INLINE byte D_SpriteOver(byte texel, byte there)
{
   const byte *a = sprite_adds[texel];
   const byte *b = sprite_leaves[there];
   int red = a[0] + b[0], green = a[1] + b[1], blue = a[2] + b[2];

   return palmap2[red > 63 ? 63 : red][green > 63 ? 63 : green][blue > 63 ? 63 : blue];
}

/* A model that is seen through: the over that the GPU lays it over with, or
 * else it is by D_MixOver.  What fades has few steps, for the tables. */
int D_MixStart(const struct hl_look_s *look)
{
   int over = 0;

   D_GlassLook(look);
   r_spritelook.mode  = look->rendermode == HL_RENDER_ADD ? SPRITE_ADD : SPRITE_MIX;
   r_spritelook.alpha = qclamp(look->alpha + 8, 0, 255) & ~15;
   if (gpu_walls.on && (over = D_SpriteOverFor()) < 0)
      GpuWalls_Give();
   if (!gpu_walls.on)
      D_SpriteOverTables();
   return over;
}

void D_MixTables(const gpu_over_t *over)
{
   static gpu_over_t of;
   int i, j;

   if (!over)
   {
      D_SpriteOverTables();
      return;
   }
   /* (each row of a model asks) */
   if (!sprite_made && !memcmp(&of, over, sizeof(of)))
      return;
   of          = *over;
   sprite_made = false;
   for (i = 0; i < 256; i++)
      for (j = 0; j < 3; j++)
      {
         sprite_adds[i][j]   = (byte)((over->adds[i] >> (j * 8) & 255) >> 2);
         sprite_leaves[i][j] = (byte)((over->leaves[i] >> (j * 8) & 255) >> 2);
      }
}

byte D_MixOver(byte texel, byte there)
{
   return D_SpriteOver(texel, there);
}

/*
=============
D_DrawGlassSpans

One that is seen through, over all else that is drawn: the same with each
pixel laid over what is there, and no depth of its own.
=============
*/
void
D_DrawGlassSpans(espan_t *pspan, const struct hl_look_s *look)
{
   const uint8_t *pbase = (const uint8_t *)cacheblock;
   const unsigned izistep = (unsigned)(int)(d_zistepu * 0x8000 * 0x10000);

   D_GlassLook(look);
   D_SpriteOverTables();

   do
   {
      uint8_t *pdest = (uint8_t *)d_viewbuffer
         + screenwidth * pspan->v + pspan->u;
      int16_t *pz = d_pzbuffer + (d_zwidth * pspan->v) + pspan->u;
      int count   = pspan->count;
      float du    = (float)pspan->u;
      float dv    = (float)pspan->v;
      float sdivz = d_sdivzorigin + dv * d_sdivzstepv + du * d_sdivzstepu;
      float tdivz = d_tdivzorigin + dv * d_tdivzstepv + du * d_tdivzstepu;
      float zi    = d_ziorigin + dv * d_zistepv + du * d_zistepu;
      float z     = (float)0x10000 / zi;
      fixed16_t s = D_TexelAt(sdivz * z, sadjust);
      fixed16_t t = D_TexelAt(tdivz * z, tadjust);
      double dzi  = d_ziorigin + dv * d_zistepv + du * d_zistepu;
      unsigned izi = (unsigned)(int)(dzi * 0x8000 * 0x10000);

      s = s > bbextents ? bbextents : s < 0 ? 0 : s;
      t = t > bbextentt ? bbextentt : t < 0 ? 0 : t;

      do
      {
         fixed16_t snext, tnext, sstep = 0, tstep = 0;
         int spancount = count > 16 ? 16 : count;
         /* the next span's first pixel, or this one's last */
         int ahead     = count > 16 ? 16 : spancount - 1;

         count -= spancount;
         sdivz += d_sdivzstepu * ahead;
         tdivz += d_tdivzstepu * ahead;
         zi    += d_zistepu * ahead;
         z      = (float)0x10000 / zi;
         snext  = D_TexelAt(sdivz * z, sadjust);
         tnext  = D_TexelAt(tdivz * z, tadjust);
         snext  = snext > bbextents ? bbextents : snext < 16 ? 16 : snext;
         tnext  = tnext > bbextentt ? bbextentt : tnext < 16 ? 16 : tnext;
         if (ahead)
         {
            sstep = (snext - s) / ahead;
            tstep = (tnext - t) / ahead;
         }

         do
         {
            const int depth = (int)izi >> 16;
            if (depth >= *pz)
            {
               const uint8_t c = pbase[(s >> 16) + (t >> 16) * cachewidth];
               if (c != TRANSPARENT_COLOR)
               {
                  *pdest = D_SpriteOver(c, *pdest);
               }
            }
            pdest++;
            pz++;
            izi += izistep;
            s   += sstep;
            t   += tstep;
         } while (--spancount > 0);

         s = snext;
         t = tnext;
      } while (count > 0);
   } while ((pspan = pspan->pnext) != NULL);
}

/* A place on the picture, wherever off it a face's far side comes to lie: a
 * beam's texels may be far smaller than a pixel */
static INLINE fixed16_t D_SpriteAt(float at, fixed16_t adjust)
{
   return (at < -1000000000.0f ? -1000000000 : at > 1000000000.0f ? 1000000000
         : (int)at) + adjust;
}

/*
=====================
D_SpriteDrawSpans
=====================
*/
void
D_SpriteDrawSpans(sspan_t * pspan)
{
   int count, spancount;
   unsigned izi;			/* (it may step past the end) */
   byte *pdest;
   fixed16_t s, t, snext, tnext;
   float sdivz, tdivz, zi, z, du, dv, spancountminus1;
   byte btemp;
   short *pz;

   fixed16_t sstep = 0;			/* keep compiler happy */
   fixed16_t tstep = 0;			/* ditto */

   byte *pbase = cacheblock;

   float sdivz8stepu = d_sdivzstepu * 8;
   float tdivz8stepu = d_tdivzstepu * 8;
   float zi8stepu = d_zistepu * 8;

   /* we count on FP exceptions being turned off to avoid range problems */
   const unsigned izistep = (unsigned)(int)(d_zistepu * 0x8000 * 0x10000);

   do {
      pdest = (byte *)d_viewbuffer + (screenwidth * pspan->v) + pspan->u;
      pz = d_pzbuffer + (d_zwidth * pspan->v) + pspan->u;

      count = pspan->count;

      if (count <= 0)
         goto NextSpan;

      /* calculate the initial s/z, t/z, 1/z, s, and t and clamp */
      du = (float)pspan->u;
      dv = (float)pspan->v;

      sdivz = d_sdivzorigin + dv * d_sdivzstepv + du * d_sdivzstepu;
      tdivz = d_tdivzorigin + dv * d_tdivzstepv + du * d_tdivzstepu;
      zi = d_ziorigin + dv * d_zistepv + du * d_zistepu;
      z = (float)0x10000 / zi;	/* prescale to 16.16 fixed-point */
      /* we count on FP exceptions being turned off to avoid range problems */
      izi = (unsigned)(int)(zi * 0x8000 * 0x10000);

      s = D_SpriteAt(sdivz * z, sadjust);
      if (s > bbextents)
         s = bbextents;
      else if (s < 0)
         s = 0;

      t = D_SpriteAt(tdivz * z, tadjust);
      if (t > bbextentt)
         t = bbextentt;
      else if (t < 0)
         t = 0;

      do {
         /* calculate s and t at the far end of the span */
         if (count >= 8)
            spancount = 8;
         else
            spancount = count;

         count -= spancount;

         if (count) {
            /* calculate s/z, t/z, zi->fixed s and t at far end of span, */
            /* calculate s and t steps across span by shifting */
            sdivz += sdivz8stepu;
            tdivz += tdivz8stepu;
            zi += zi8stepu;
            z = (float)0x10000 / zi;	/* prescale to 16.16 fixed-point */

            snext = D_SpriteAt(sdivz * z, sadjust);
            if (snext > bbextents)
               snext = bbextents;
            else if (snext < 8)
               snext = 8;	/* prevent round-off error on <0 steps from */
            /*  from causing overstepping & running off the */
            /*  edge of the texture */

            tnext = D_SpriteAt(tdivz * z, tadjust);
            if (tnext > bbextentt)
               tnext = bbextentt;
            else if (tnext < 8)
               tnext = 8;	/* guard against round-off error on <0 steps */

            sstep = (snext - s) >> 3;
            tstep = (tnext - t) >> 3;
         } else {
            /* calculate s/z, t/z, zi->fixed s and t at last pixel in span (so */
            /* can't step off polygon), clamp, calculate s and t steps across */
            /* span by division, biasing steps low so we don't run off the */
            /* texture */
            spancountminus1 = (float)(spancount - 1);
            sdivz += d_sdivzstepu * spancountminus1;
            tdivz += d_tdivzstepu * spancountminus1;
            zi += d_zistepu * spancountminus1;
            z = (float)0x10000 / zi;	/* prescale to 16.16 fixed-point */
            snext = D_SpriteAt(sdivz * z, sadjust);
            if (snext > bbextents)
               snext = bbextents;
            else if (snext < 8)
               snext = 8;	/* prevent round-off error on <0 steps from */
            /*  from causing overstepping & running off the */
            /*  edge of the texture */

            tnext = D_SpriteAt(tdivz * z, tadjust);
            if (tnext > bbextentt)
               tnext = bbextentt;
            else if (tnext < 8)
               tnext = 8;	/* guard against round-off error on <0 steps */

            if (spancount > 1) {
               sstep = (snext - s) / (spancount - 1);
               tstep = (tnext - t) / (spancount - 1);
            }
         }

         if (r_spritelook.mode >= SPRITE_COVER)
         {
            int u = (int)(pdest - (byte *)d_viewbuffer) - screenwidth * pspan->v;

            do {
               btemp = *(pbase + (s >> 16) + (t >> 16) * cachewidth);
               btemp = cover_step[btemp];
               if (btemp && gpu_walls.on)
                  GpuPixels_Put(u, pspan->v, GPU_PIXEL_BLEND, (int)izi >> 16,
                        cover_overs[btemp]);
               else if (btemp && *pz <= ((int)izi >> 16))
                  *pdest = D_CoverOver(btemp, *pdest);
               izi += izistep;
               u++;
               pdest++;
               pz++;
               s += sstep;
               t += tstep;
            } while (--spancount > 0);
         }
         else if (r_spritelook.mode != SPRITE_SOLID && gpu_walls.on)
         {
            int u = (int)(pdest - (byte *)d_viewbuffer) - screenwidth * pspan->v;

            do {
               btemp = *(pbase + (s >> 16) + (t >> 16) * cachewidth);
               if (btemp != 255)
                  GpuPixels_Put(u, pspan->v, GPU_PIXEL_BLEND | btemp, (int)izi >> 16, sprite_over);
               izi += izistep;
               u++;
               pdest++;
               pz++;
               s += sstep;
               t += tstep;
            } while (--spancount > 0);
         }
         else if (r_spritelook.mode != SPRITE_SOLID)
         {
            do {
               btemp = *(pbase + (s >> 16) + (t >> 16) * cachewidth);
               if (btemp != 255 && *pz <= ((int)izi >> 16))
                  *pdest = D_SpriteOver(btemp, *pdest);
               izi += izistep;
               pdest++;
               pz++;
               s += sstep;
               t += tstep;
            } while (--spancount > 0);
         }
         else
         {
            do {
               btemp = *(pbase + (s >> 16) + (t >> 16) * cachewidth);
               if (btemp != 255) {
                  if (*pz <= ((int)izi >> 16)) {
                     *pz = (short)((int)izi >> 16);
                     *pdest = btemp;
                  }
               }

               izi += izistep;
               pdest++;
               pz++;
               s += sstep;
               t += tstep;
            } while (--spancount > 0);
         }

         s = snext;
         t = tnext;

      } while (count > 0);

NextSpan:
      pspan++;

   } while (pspan->count != DS_SPAN_LIST_END);
}

/* One that covers, by the overs of its steps (D_CoverOvers) */
void D_CoverRow(const sspan_t *row, const gpu_over_t *overs, unsigned look)
{
   const spritelook_t was = r_spritelook;
   int i, j, k;

   for (k = 1; k < COVERS; k++)
      for (j = 0; j < 3; j++)
      {
         cover_adds[k][j] = (byte)((overs[k - 1].adds[0] >> (j * 8) & 255) >> 2);
         for (i = 0; i < 256; i++)
            cover_leaves[k][i][j] = (byte)((overs[k - 1].leaves[i] >> (j * 8) & 255) >> 2);
      }
   cover_look[6] = 0;		/* (they are to be made again) */
   r_spritelook.mode  = SPRITE_COVER;
   r_spritelook.alpha = (int)(look & 255);
   D_CoverSteps();
   D_SpriteDrawSpans((sspan_t *)row);
   r_spritelook = was;
}

void D_SpriteRow(const sspan_t *row, unsigned flags, unsigned look)
{
   const spritelook_t was = r_spritelook;

   r_spritelook.mode = !(flags & GPU_WALL_GLASS) ? SPRITE_SOLID
      : (flags & GPU_WALL_ADDS) ? SPRITE_ADD : SPRITE_MIX;
   r_spritelook.alpha    = (int)(look & 255);
   r_spritelook.color[0] = (byte)(look >> 8);
   r_spritelook.color[1] = (byte)(look >> 16);
   r_spritelook.color[2] = (byte)(look >> 24);
   if (r_spritelook.mode != SPRITE_SOLID)
      D_SpriteOverTables();
   D_SpriteDrawSpans((sspan_t *)row);
   r_spritelook = was;
}

/* Each edge goes to the lines that it crosses, and one that only the other
 * crosses is empty: of a face that is seen from its side the two may come out
 * a line longer or shorter, or turn back for one. */
/*
=====================
D_SpriteScanLeftEdge
=====================
*/
static void
D_SpriteScanLeftEdge(sspan_t * pspan)
{
   int lmaxindex;
   float vtop;
   int i = minindex;

   if (i == 0)
      i = r_spritedesc.nump;

   lmaxindex = maxindex;
   if (lmaxindex == 0)
      lmaxindex = r_spritedesc.nump;

   vtop = ceilf(r_spritedesc.pverts[i].v);

   do
   {
      emitpoint_t *pvert = &r_spritedesc.pverts[i];
      emitpoint_t *pnext = pvert - 1;
      float vbottom = ceilf(pnext->v);

      if (vtop < vbottom)
      {
         int v;
         float du = pnext->u - pvert->u;
         float dv = pnext->v - pvert->v;
         float slope = du / dv;
         fixed16_t u_step = (int)(slope * 0x10000);
         /* adjust u to ceil the integer portion */
         fixed16_t u = (int)((pvert->u + (slope * (vtop - pvert->v))) * 0x10000) +
            (0x10000 - 1);
         int itop = (int)vtop;
         int ibottom = (int)vbottom;

         for (v = itop; v < ibottom; v++)
         {
            pspan[v - sprite_first].u = u >> 16;
            u += u_step;
         }
      }

      vtop = vbottom;

      i--;
      if (i == 0)
         i = r_spritedesc.nump;

   } while (i != lmaxindex);
}


/*
=====================
D_SpriteScanRightEdge
=====================
*/
static void
D_SpriteScanRightEdge(sspan_t * pspan)
{
   float vtop;
   int          i = minindex;
   float    vvert = r_spritedesc.pverts[i].v;

   if (vvert < r_refdef.fvrecty_adj)
      vvert = r_refdef.fvrecty_adj;
   if (vvert > r_refdef.fvrectbottom_adj)
      vvert = r_refdef.fvrectbottom_adj;

   vtop = ceilf(vvert);

   do
   {
      float vbottom;
      emitpoint_t *pvert = &r_spritedesc.pverts[i];
      emitpoint_t *pnext = pvert + 1;
      float vnext = pnext->v;

      if (vnext < r_refdef.fvrecty_adj)
         vnext = r_refdef.fvrecty_adj;
      if (vnext > r_refdef.fvrectbottom_adj)
         vnext = r_refdef.fvrectbottom_adj;

      vbottom = ceilf(vnext);

      if (vtop < vbottom)
      {
         fixed16_t u, u_step;
         int v;
         int itop, ibottom;
         float du, dv, unext, slope;
         float uvert = pvert->u;

         if (uvert < r_refdef.fvrectx_adj)
            uvert = r_refdef.fvrectx_adj;
         if (uvert > r_refdef.fvrectright_adj)
            uvert = r_refdef.fvrectright_adj;

         unext = pnext->u;
         if (unext < r_refdef.fvrectx_adj)
            unext = r_refdef.fvrectx_adj;
         if (unext > r_refdef.fvrectright_adj)
            unext = r_refdef.fvrectright_adj;

         du = unext - uvert;
         dv = vnext - vvert;
         slope = du / dv;
         u_step = (int)(slope * 0x10000);
         /* adjust u to ceil the integer portion */
         u = (int)((uvert + (slope * (vtop - vvert))) * 0x10000) +
            (0x10000 - 1);
         itop = (int)vtop;
         ibottom = (int)vbottom;

         for (v = itop; v < ibottom; v++)
         {
            sspan_t *line = &pspan[v - sprite_first];

            /* (one below nothing might be DS_SPAN_LIST_END) */
            line->count = qmax((u >> 16) - line->u, 0);
            u += u_step;
         }
      }

      vtop = vbottom;
      vvert = vnext;

      i++;
      if (i == r_spritedesc.nump)
         i = 0;

   } while (i != maxindex);
}


/*
=====================
D_SpriteCalculateGradients
=====================
*/
static void
D_SpriteCalculateGradients(void)
{
   vec3_t p_normal, p_saxis, p_taxis, p_temp1;
   float distinv;

   TransformVector(r_spritedesc.vpn, p_normal);
   TransformVector(r_spritedesc.vright, p_saxis);
   TransformVector(r_spritedesc.vup, p_taxis);
   if (r_spritelook.scale != 1.0f || r_spritelook.along != 1.0f)
   {
      VectorScale(p_saxis, 1.0f / r_spritelook.scale, p_saxis);
      VectorScale(p_taxis, 1.0f / r_spritelook.along, p_taxis);
   }
   VectorInverse(p_taxis);

   distinv = 1.0 / (-DotProduct(modelorg, r_spritedesc.vpn));

   d_sdivzstepu = p_saxis[0] * xscaleinv;
   d_tdivzstepu = p_taxis[0] * xscaleinv;

   d_sdivzstepv = -p_saxis[1] * yscaleinv;
   d_tdivzstepv = -p_taxis[1] * yscaleinv;

   d_zistepu = p_normal[0] * xscaleinv * distinv;
   d_zistepv = -p_normal[1] * yscaleinv * distinv;

   d_sdivzorigin = p_saxis[2] - xcenter * d_sdivzstepu -
      ycenter * d_sdivzstepv;
   d_tdivzorigin = p_taxis[2] - xcenter * d_tdivzstepu -
      ycenter * d_tdivzstepv;
   d_ziorigin = p_normal[2] * distinv - xcenter * d_zistepu -
      ycenter * d_zistepv;

   TransformVector(modelorg, p_temp1);

   sadjust = D_SpriteAt(DotProduct(p_temp1, p_saxis) * 0x10000 + 0.5f, 0) -
      (-(cachewidth >> 1) * 0x10000);
   tadjust = D_SpriteAt(DotProduct(p_temp1, p_taxis) * 0x10000 + 0.5f, 0) -
      (-(sprite_height >> 1) * 0x10000) + (fixed16_t)(r_spritelook.shift * 0x10000);

   /* -1 (-epsilon) so we never wander off the edge of the texture */
   bbextents = (cachewidth << 16) - 1;
   bbextentt = (sprite_height << 16) - 1;
}


/*
=====================
D_DrawSprite
=====================
*/
void
D_DrawSprite(void)
{
   int i, nump;
   float ymin, ymax;
   emitpoint_t *pverts;
   /* Static buffer reused across all sprite draws. The previous code
    * called malloc(sizeof(sspan_t)*MAXHEIGHT+1) per sprite per frame,
    * which also had a precedence bug — the +1 was outside the
    * multiplication and only added one byte instead of one element. */
   static sspan_t spans[MAXHEIGHT + 1];

   /* find the top and bottom vertices, and make sure there's at least one scan to */
   /* draw */
   ymin = FLT_MAX;
   ymax = -FLT_MAX;
   pverts = r_spritedesc.pverts;

   for (i = 0; i < r_spritedesc.nump; i++) {
      if (pverts->v < ymin) {
         ymin = pverts->v;
         minindex = i;
      }

      if (pverts->v > ymax) {
         ymax = pverts->v;
         maxindex = i;
      }

      pverts++;
   }

   ymin = ceilf(ymin);
   ymax = ceilf(ymax);

   if (ymin >= ymax)
      return;			/* doesn't cross any scans at all */

   cachewidth = r_spritedesc.pspriteframe->width;
   sprite_height = r_spritedesc.pspriteframe->height;
   cacheblock = (byte *)&r_spritedesc.pspriteframe->rdata[0];

   /* copy the first vertex to the last vertex, so we don't have to deal with */
   /* wrapping */
   nump = r_spritedesc.nump;
   pverts = r_spritedesc.pverts;
   pverts[nump] = pverts[0];

   D_SpriteCalculateGradients();
   sprite_first = (int)ymin;
   for (i = sprite_first; i < (int)ymax; i++)
   {
      spans[i - sprite_first].u     = MAXWIDTH;
      spans[i - sprite_first].v     = i;
      spans[i - sprite_first].count = 0;
   }
   spans[i - sprite_first].count = DS_SPAN_LIST_END;
   D_SpriteScanLeftEdge(spans);
   D_SpriteScanRightEdge(spans);
   sprite_over = 0;
   if (r_spritelook.mode >= SPRITE_COVER)
   {
      D_CoverTables();
      if (gpu_walls.on)
         sprite_over = D_CoverOvers() ? cover_overs[1] : -1;
      if (GpuWalls_Sprite(spans, sprite_height, sprite_over))
         return;
   }
   else
   {
      if (gpu_walls.on && r_spritelook.mode != SPRITE_SOLID)
         sprite_over = D_SpriteOverFor();
      if (GpuWalls_Sprite(spans, sprite_height, sprite_over))
         return;
      if (r_spritelook.mode != SPRITE_SOLID)
         D_SpriteOverTables();
   }
   if (gpu_walls.on && r_spritelook.mode == SPRITE_SOLID)
      for (i = 0; i < nump; i++)
         GpuPixels_Begin((int)qmin(pverts[i].u, pverts[0].u) - 1,
               (int)ymin - 1, (int)qmax(pverts[i].u, pverts[0].u) + 2,
               (int)ymax + 2);
   else if (gpu_walls.on)
   {
      int count = 0;

      for (i = 0; spans[i].count != DS_SPAN_LIST_END; i++)
         count += spans[i].count > 0 ? spans[i].count : 0;
      if (sprite_over < 0 || !GpuPixels_Room(count, GPU_PIXEL_BLEND))
      {
         GpuWalls_Give();
         /* (the sprites before it had others) */
         if (r_spritelook.mode >= SPRITE_COVER)
            D_CoverTables();
         else
            D_SpriteOverTables();
      }
   }
   D_SpriteDrawSpans(spans);
   GpuPixels_End();
}
