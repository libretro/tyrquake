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
/* d_edge.c */

#include "d_local.h"
#include "quakedef.h"
#include "r_local.h"
#include "hl_client.h"
#include "hl_decal.h"
#include "rhi.h"
#include "gpu_walls.h"

#include "client.h"

static int miplevel;
static vec3_t transformed_modelorg;

float scale_for_mip;
int ubasestep, errorterm, erroradjustup, erroradjustdown;

/*
=============
D_MipLevelForScale
=============
*/
#define SHARP_TEXELS (1u << 20)	/* sent in a frame */
static int D_MipLevelForScale(float scale)
{
   int lmiplevel;

   /* (an upscaler makes more of a texture than there are pixels here; not
    * where a frame has enough that is new already) */
   if (gpu_walls.moves && gpu_walls.texels_used < SHARP_TEXELS)
      scale /= gpu_walls.sharp;
   if (scale >= d_scalemip[0])
      lmiplevel = 0;
   else if (scale >= d_scalemip[1])
      lmiplevel = 1;
   else if (scale >= d_scalemip[2])
      lmiplevel = 2;
   else
      lmiplevel = 3;

   if (lmiplevel < d_minmip)
      lmiplevel = d_minmip;

   return lmiplevel;
}


/*
==============
D_DrawSolidSurface
==============
*/

/* FIXME: clean this up */

static void D_DrawSolidSurface(surf_t *surf, int color)
{
   espan_t *span;
   /* Shift in unsigned to avoid UB when color has bit 7 set
    * ((color << 24) is 0x80000000 which doesn't fit in int32_t). */
   unsigned int upix = (unsigned int)(color & 0xff);
   int pix = (int)((upix << 24) | (upix << 16) | (upix << 8) | upix);

   for (span = surf->spans; span; span = span->pnext)
   {
      byte *pdest = (byte *)d_viewbuffer + screenwidth * span->v;
      int u = span->u;
      int u2 = span->u + span->count - 1;
      ((byte *)pdest)[u] = pix;

      if (u2 - u < 8)
      {
         for (u++; u <= u2; u++)
            ((byte *)pdest)[u] = pix;
      }
      else
      {
         for (u++; u & 3; u++)
            ((byte *)pdest)[u] = pix;

         u2 -= 4;
         for (; u <= u2; u += 4)
            *(int *)((byte *)pdest + u) = pix;
         u2 += 4;
         for (; u <= u2; u++)
            ((byte *)pdest)[u] = pix;
      }
   }
}


/*
==============
D_CalcGradients
==============
*/
static void D_CalcGradients(msurface_t *pface)
{
   vec3_t p_temp1;
   vec3_t p_saxis, p_taxis;
   float t;
   float mipscale = 1.0 / (float)(1 << miplevel);

   TransformVector(pface->texinfo->vecs[0], p_saxis);
   TransformVector(pface->texinfo->vecs[1], p_taxis);

   t = xscaleinv * mipscale;
   d_sdivzstepu = p_saxis[0] * t;
   d_tdivzstepu = p_taxis[0] * t;

   t = yscaleinv * mipscale;
   d_sdivzstepv = -p_saxis[1] * t;
   d_tdivzstepv = -p_taxis[1] * t;

   d_sdivzorigin = p_saxis[2] * mipscale - xcenter * d_sdivzstepu -
      ycenter * d_sdivzstepv;
   d_tdivzorigin = p_taxis[2] * mipscale - xcenter * d_tdivzstepu -
      ycenter * d_tdivzstepv;

   VectorScale(transformed_modelorg, mipscale, p_temp1);

   t = 0x10000 * mipscale;
   sadjust = ((fixed16_t)(DotProduct(p_temp1, p_saxis) * 0x10000 + 0.5)) -
      ((pface->texturemins[0] * 0x10000) >> miplevel)
      + pface->texinfo->vecs[0][3] * t;
   tadjust = ((fixed16_t)(DotProduct(p_temp1, p_taxis) * 0x10000 + 0.5)) -
      ((pface->texturemins[1] * 0x10000) >> miplevel)
      + pface->texinfo->vecs[1][3] * t;

   /* -1 (-epsilon) so we never wander off the edge of the texture */
   bbextents = ((pface->extents[0] << 16) >> miplevel) - 1;
   bbextentt = ((pface->extents[1] << 16) >> miplevel) - 1;
}


#define D_SurfMoves(e) do { \
	if (gpu_walls.moves) \
	    GpuMotion_Entity((e)->motion_id, entity_rotation[0], \
		entity_rotation[1], entity_rotation[2], (e)->origin, NULL); } while (0)

/*
==============
D_DrawSurfaces
==============
*/
surfcache_t *pcurrentcache;
void D_DrawSurfaces(void)
{
   surf_t *s;
   msurface_t *pface;
   vec3_t world_transformed_modelorg;
   vec3_t local_modelorg;
   const entity_t *e = &r_worldentity;

   GpuMotion_Level();
   TransformVector(modelorg, transformed_modelorg);
   VectorCopy(transformed_modelorg, world_transformed_modelorg);

   for (s = &surfaces[1]; s < surface_p; s++)
   {
      if (!s->spans)
         continue;

      r_drawnpolycount++;

      d_zistepu = s->d_zistepu;
      d_zistepv = s->d_zistepv;
      d_ziorigin = s->d_ziorigin;

      if (s->flags & SURF_DRAWSKY)
      {
         if (!GpuWalls_Sky(s->spans))
         {
            GpuWalls_Wanted();
            D_DrawSkyScans8(s->spans);
            D_DrawZSpans(s->spans);
         }
      }
      else if (s->flags & SURF_DRAWBACKGROUND)
      {
         /* In pass 2 (translucent liquid pass), the "background"
          * surface owns every screen pixel that isn't covered by a
          * liquid surface -- but those pixels already hold pass 1's
          * world rendering, which we want to keep visible behind
          * the stippled liquid.  Drawing the background here would
          * paint solid r_clearcolor over the whole opaque world. */
         if (r_renderpass >= 2)
            continue;

         /* Set up a gradient for the background surface that places it
          * effectively at infinity distance from the viewpoint */
         d_zistepu = 0;
         d_zistepv = 0;
         d_ziorigin = -0.9;

         if (!GpuWalls_Plain(s->spans, (int)r_clearcolor.value & 0xFF))
         {
            D_DrawSolidSurface(s, (int)r_clearcolor.value & 0xFF);
            D_DrawZSpans(s->spans);
         }
      }
      else if (s->flags & SURF_DRAWTURB)
      {
         float alpha;
         qboolean liquids_translucent;
         pface = (msurface_t*)s->data;
         miplevel = 0;
         cacheblock = (pixel_t *)
            ((byte *)pface->texinfo->texture +
             pface->texinfo->texture->offsets[0]);
         cachewidth = 64;

         /* Pick the per-liquid-type alpha (water/lava/slime/tele)
          * from the surface texture name, then translate the user's
          * 0..1 cvar value into the 0..255 threshold the rasterizer
          * expects.  Also publish the active blend mode for the
          * rasterizer to consult.
          *
          * Two snap-to-safe clamps tied to the 4x4 Bayer matrix
          * actually used in D_DrawTurbulent8Span (max threshold
          * 240, min 0):
          *   - alpha >= 0.95 -> opaque path.  The Bayer matrix's
          *     max threshold is 240, so any cvar value above
          *     240/255 = 0.941 produces zero stipple holes -- the
          *     stipple branch ends up writing every pixel,
          *     visually identical to opaque rendering AND with
          *     extra per-pixel z-test cost.  Snapping anything
          *     >= 0.95 (the next 0.05 step above 0.941) to the
          *     vanilla fast path eliminates a dead zone where the
          *     slider appears to do nothing.
          *   - alpha <= 0.05 -> opaque too.  At zero alpha the
          *     liquid surface is invisible, exposing the
          *     non-rendering of stipple-hole framebuffer pixels.
          *     Below the smallest useful stipple threshold we
          *     just render normal opaque liquid; the user can
          *     set r_liquidblend = 0 to disable across the board.
          *
          * Always reset r_turb_alpha/r_turb_blendmode/r_turb_ztest
          * to vanilla defaults BEFORE deciding on stipple values.
          * These are file-scope state in d_scan.c and would
          * otherwise carry stale stipple values across frames -- in
          * particular if the user toggles Liquid Blend off after
          * having had it on, or if any liquid alpha cvar was set
          * from a config at startup but blend is currently off.
          * Without this reset, D_DrawTurbulent8Span would keep
          * taking the stipple path with no z-write, causing
          * ghosting/corruption of liquid surfaces in Off mode. */
         r_turb_alpha     = 255;
         r_turb_blendmode = 0;
         r_turb_ztest     = 0;

         liquids_translucent = R_LiquidsAreTransparent();
         if (liquids_translucent) {
            alpha = R_LiquidAlphaForTexture(pface->texinfo->texture);
            if (alpha < 0.0f) alpha = 0.0f;
            if (alpha > 1.0f) alpha = 1.0f;
            if (alpha >= 0.95f || alpha <= 0.05f) {
               /* Out of the useful stipple range -- this particular
                * liquid type is at full opacity even though OTHER
                * liquid types are translucent (so two-pass mode is
                * active globally, gated by R_LiquidsAreTransparent).
                *
                * In pass 2 this surface still needs the per-pixel
                * z-test, otherwise it smears over walls/floors
                * drawn in pass 1: pass 2's edge list contains
                * liquid surfaces only, no opaque occluders, so
                * without z-test there's nothing to stop a liquid
                * pixel from winning every screen position the
                * surface covers.  This is what causes "sticky
                * teleporter through walls" ghosting -- a
                * teleporter at r_telealpha=1.0 in a map where
                * r_wateralpha<1.0 paints itself through walls.
                *
                * In pass 1 (or single-pass mode), take the
                * vanilla non-ztest fast path. */
               r_turb_alpha     = 255;
               r_turb_blendmode = 0;
               r_turb_ztest     = (r_renderpass == 2) ? 1 : 0;
               liquids_translucent = false; /* take vanilla z-write below */
            } else {
               r_turb_alpha     = (int)(alpha * 255.0f + 0.5f);
               r_turb_blendmode = R_IsOwnWater(pface->texinfo->texture) ? 2
                  : (int)r_liquidblend.value == 2 ? 0 : (int)r_liquidblend.value;
               /* Pass-2 z-test: the edge list contains only liquid
                * surfaces in pass 2, so without per-pixel z-test
                * liquid would smear over foreground walls/floors
                * drawn into the z-buffer in pass 1. */
               r_turb_ztest = 1;
            }
         }
         if (r_renderpass == 4)
         {
            /* (water of Half-Life's: how much is seen through it, it
             * says itself) */
            r_turb_alpha        = s->entity->look->alpha;
            r_turb_blendmode    = 1;
            r_turb_ztest        = 1;
            liquids_translucent = true;
         }

         if (s->insubmodel)
         {
            /* FIXME: we don't want to do all this for every polygon!
             * TODO: store once at start of frame
             */
            e = s->entity;	/* FIXME: make this passed in to // R_RotateBmodel () */
            VectorSubtract(r_origin, e->origin, local_modelorg);
            TransformVector(local_modelorg, transformed_modelorg);

            R_RotateBmodel(e);	/* FIXME: don't mess with the frustum, make entity passed in */
            D_SurfMoves(e);
         }

         D_CalcGradients(pface);
         {
            const int alpha = r_turb_blendmode == 1 ? r_turb_alpha : 255;
            const int phase = (int)(cl.time * TURB_SPEED) & (TURB_CYCLE - 1);

            if (r_turb_blendmode == 2 && r_overtab
                  ? !GpuWalls_OwnTurb(s->spans, phase)
                  : !GpuWalls_Turb(s->spans, phase, alpha, r_turb_ztest != 0))
            {
               GpuWalls_Wanted();
               Turbulent8(s->spans);
               /* Z-write semantics:
                *   - Single-pass mode (pass 0): write z so alias models
                *     behind opaque liquid are occluded normally.
                *   - Pass 1 of two-pass: SURF_DRAWTURB is filtered out
                *     before reaching here, so this case can't happen.
                *   - Pass 2 of two-pass: NEVER write z.  Pass 1 already
                *     wrote the opaque world's z-buffer; we want to
                *     preserve those depths so alias models drawn between
                *     passes (R_DrawEntitiesOnList runs after pass 1's
                *     R_EdgeDrawing) z-test correctly against opaque
                *     world.  Writing liquid z over wall z would corrupt
                *     the buffer at pixels where liquid lost the z-test
                *     (D_DrawZSpans writes every pixel in the span
                *     regardless of compare result). */
               if (!liquids_translucent && r_renderpass != 2)
                  D_DrawZSpans(s->spans);
            }
         }

         if (s->insubmodel)
         {
            /* restore the old drawing state
             *
             * FIXME: we don't want to do this every time!
             * TODO: speed up
             */
            e = &r_worldentity;
            GpuMotion_Level();
            VectorCopy(world_transformed_modelorg,
                  transformed_modelorg);
            VectorCopy(base_vpn, vpn);
            VectorCopy(base_vup, vup);
            VectorCopy(base_vright, vright);
            VectorCopy(base_modelorg, modelorg);
            R_TransformFrustum();
         }
      }
      else
      {
         if (s->insubmodel)
         {
            /* FIXME: we don't want to do all this for every polygon! */
            /* TODO: store once at start of frame */
            e = s->entity;	/* FIXME: make this passed in to */
            /* R_RotateBmodel () */
            VectorSubtract(r_origin, e->origin, local_modelorg);
            TransformVector(local_modelorg, transformed_modelorg);

            R_RotateBmodel(e);	/* FIXME: don't mess with the frustum, */
            /* make entity passed in */
            D_SurfMoves(e);
         }

         pface = (msurface_t*)s->data;
         miplevel = D_MipLevelForScale(s->nearzi * scale_for_mip
               * pface->texinfo->mipadjust);

         /* FIXME: make this passed in to D_CacheSurface */
         pcurrentcache = D_CacheSurface(e, pface, miplevel);

         cacheblock = (pixel_t *)pcurrentcache->data;
         cachewidth = pcurrentcache->width;

         D_CalcGradients(pface);
         if (r_renderpass == 4)
         {
            if (!GpuWalls_Glass(s->spans, pcurrentcache, e->look))
               D_DrawGlassSpans(s->spans, e->look);
            if (HL_SurfDecals(pface))
            {
               /* (and what is on it hides what is behind) */
               pcurrentcache = HL_DecalSheet(pface);
               cacheblock    = (pixel_t *)pcurrentcache->data;
               cachewidth    = pcurrentcache->width;
               miplevel      = 0;
               D_CalcGradients(pface);
               if (!GpuWalls_Fence(s->spans, pcurrentcache))
                  D_DrawFenceSpans(s->spans);
            }
         }
         else if (s->flags & SURF_DRAWFENCE)
         {
            if (!GpuWalls_Fence(s->spans, pcurrentcache))
               D_DrawFenceSpans(s->spans);
         }
         else if (!GpuWalls_Surface(s->spans, pcurrentcache,
                  D_DrawSpans == D_DrawSpans16QbDither
                  && pcurrentcache->mipscale >= 1.0f))
         {
            D_DrawSpans(s->spans);
            D_DrawZSpans(s->spans);
         }

         if (s->insubmodel)
         {
            /* restore the old drawing state */
            /* FIXME: we don't want to do this every time! */
            /* TODO: speed up */
            e = &r_worldentity;
            GpuMotion_Level();
            VectorCopy(world_transformed_modelorg,
                  transformed_modelorg);
            VectorCopy(base_vpn, vpn);
            VectorCopy(base_vup, vup);
            VectorCopy(base_vright, vright);
            VectorCopy(base_modelorg, modelorg);
            R_TransformFrustum();
         }
      }
   }
}
