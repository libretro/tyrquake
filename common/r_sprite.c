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
/* r_sprite.c */

#include "console.h"
#include "model.h"
#include "quakedef.h"
#include "hl_api.h"
#include "hl_client.h"
#include "hw_entity.h"
#include "r_local.h"
#include "rhi.h"
#include "gpu_walls.h"
#include "sys.h"

static int clip_current;
static vec5_t clip_verts[2][MAXWORKINGVERTS];
static int sprite_width, sprite_height;

spritedesc_t r_spritedesc;
spritelook_t r_spritelook = { 1.0f, 1.0f, 0.0f, SPRITE_SOLID, 255, { 255, 255, 255 } };

/* TODO/FIXME - turn into macro */
int
R_SpriteDataSize(int pixels)
{
    return pixels;
}

void R_SpriteDataStore(mspriteframe_t *frame, int framenum, byte *pixels)
{
   int size = frame->width * frame->height;
   memcpy(&frame->rdata[0], pixels, size);
}

/*
================
R_RotateSprite
================
*/
static void R_RotateSprite(float beamlength)
{
   vec3_t vec;

   if (beamlength == 0.0)
      return;

   VectorScale(r_spritedesc.vpn, -beamlength, vec);
   VectorAdd(r_entorigin, vec, r_entorigin);
   VectorSubtract(modelorg, vec, modelorg);
}


/*
=============
R_ClipSpriteFace

Clips the winding at clip_verts[clip_current] and changes clip_current
Throws out the back side
==============
*/
static int R_ClipSpriteFace(int nump, clipplane_t *pclipplane)
{
   int i, outcount;
   float dists[MAXWORKINGVERTS + 1];
   float frac;
   float *in, *instep, *outstep, *vert2;
   float clipdist = pclipplane->plane.dist;
   float *pclipnormal = pclipplane->plane.normal;

   /* calc dists */
   if (clip_current)
   {
      in = clip_verts[1][0];
      outstep = clip_verts[0][0];
      clip_current = 0;
   } else {
      in = clip_verts[0][0];
      outstep = clip_verts[1][0];
      clip_current = 1;
   }

   instep = in;
   for (i = 0; i < nump; i++, instep += sizeof(vec5_t) / sizeof(float))
      dists[i] = DotProduct(instep, pclipnormal) - clipdist;

   /* handle wraparound case */
   dists[nump] = dists[0];
   memcpy(instep, in, sizeof(vec5_t));


   /* clip the winding */
   instep = in;
   outcount = 0;

   for (i = 0; i < nump; i++, instep += sizeof(vec5_t) / sizeof(float))
   {
      if (dists[i] >= 0)
      {
         memcpy(outstep, instep, sizeof(vec5_t));
         outstep += sizeof(vec5_t) / sizeof(float);
         outcount++;
      }

      if (dists[i] == 0 || dists[i + 1] == 0)
         continue;

      if ((dists[i] > 0) == (dists[i + 1] > 0))
         continue;

      /* split it into a new vertex */
      frac = dists[i] / (dists[i] - dists[i + 1]);

      vert2 = instep + sizeof(vec5_t) / sizeof(float);

      outstep[0] = instep[0] + frac * (vert2[0] - instep[0]);
      outstep[1] = instep[1] + frac * (vert2[1] - instep[1]);
      outstep[2] = instep[2] + frac * (vert2[2] - instep[2]);
      outstep[3] = instep[3] + frac * (vert2[3] - instep[3]);
      outstep[4] = instep[4] + frac * (vert2[4] - instep[4]);

      outstep += sizeof(vec5_t) / sizeof(float);
      outcount++;
   }

   return outcount;
}


/*
================
R_DrawSpriteFace

The four corners in clip_verts[0], from the picture's upper left on
================
*/
static void R_DrawSpriteFace(void)
{
   int i, nump;
   float scale, *pv;
   vec3_t transformed, local;
   emitpoint_t *pout;
   /* Per-sprite scratch. The original code did a per-call
    *   malloc(sizeof(emitpoint_t)*MAXWORKINGVERTS + 1)
    * which had a precedence bug (the +1 added a single byte, not an
    * extra element) and churned the heap for every visible sprite.
    * Use a static buffer; size is small (~420 bytes) and not on the
    * hot stack. */
   static emitpoint_t outverts[MAXWORKINGVERTS + 1];

   if (g_rhi_hw_raster)
   {
      hw_render_sprite((const float (*)[5])clip_verts[0], r_spritedesc.pspriteframe);
      return;
   }

   /* clip to the frustum in worldspace */
   nump = 4;
   clip_current = 0;

   for (i = 0; i < 4; i++) {
      nump = R_ClipSpriteFace(nump, &view_clipplanes[i]);
      if (nump < 3)
         return;
      if (nump >= MAXWORKINGVERTS)
      {
         Sys_Error("%s: too many points", __func__);
         return;
      }
   }

   /* One laid over the picture is not seen nearer than anything else is by
    * the renderers of a GPU: a glow the eye is in would fill the view */
   if (r_spritelook.mode != SPRITE_SOLID)
   {
      clipplane_t ahead;

      VectorCopy(vpn, ahead.plane.normal);
      ahead.plane.dist = DotProduct(r_origin, vpn) + HW_NEAR;
      nump = R_ClipSpriteFace(nump, &ahead);
      if (nump < 3)
         return;
   }

   /* transform vertices into viewspace and project */
   pv = &clip_verts[clip_current][0][0];
   r_spritedesc.nearzi = -999999;

   for (i = 0; i < nump; i++) {
      VectorSubtract(pv, r_origin, local);
      TransformVector(local, transformed);

      if (transformed[2] < NEAR_CLIP)
         transformed[2] = NEAR_CLIP;

      pout = &outverts[i];
      pout->zi = 1.0 / transformed[2];
      if (pout->zi > r_spritedesc.nearzi)
         r_spritedesc.nearzi = pout->zi;

      pout->s = pv[3];
      pout->t = pv[4];

      scale = xscale * pout->zi;
      pout->u = (xcenter + scale * transformed[0]);

      scale = yscale * pout->zi;
      pout->v = (ycenter - scale * transformed[1]);

      /* (close to the eye, what was clipped still comes out beside it) */
      pout->u = qmax(r_refdef.fvrectx_adj, qmin(pout->u, r_refdef.fvrectright_adj));
      pout->v = qmax(r_refdef.fvrecty_adj, qmin(pout->v, r_refdef.fvrectbottom_adj));

      pv += sizeof(vec5_t) / sizeof(*pv);
   }

   /* draw it */
   r_spritedesc.nump = nump;
   r_spritedesc.pverts = outverts;
   D_DrawSprite();
}

/*
================
R_SetupAndDrawSprite
================
*/
static void R_SetupAndDrawSprite(void)
{
   float scale;
   vec5_t *pverts;
   vec3_t left, up, right, down;
   float dot = DotProduct(r_spritedesc.vpn, modelorg);

   /* backface cull */
   if (dot >= 0)
      return;

   /* build the sprite poster in worldspace */
   scale = r_spritelook.scale;
   VectorScale(r_spritedesc.vright, r_spritedesc.pspriteframe->right * scale, right);
   VectorScale(r_spritedesc.vup, r_spritedesc.pspriteframe->up * scale, up);
   VectorScale(r_spritedesc.vright, r_spritedesc.pspriteframe->left * scale, left);
   VectorScale(r_spritedesc.vup, r_spritedesc.pspriteframe->down * scale, down);

   pverts = clip_verts[0];

   pverts[0][0] = r_entorigin[0] + up[0] + left[0];
   pverts[0][1] = r_entorigin[1] + up[1] + left[1];
   pverts[0][2] = r_entorigin[2] + up[2] + left[2];
   pverts[0][3] = 0;
   pverts[0][4] = 0;

   pverts[1][0] = r_entorigin[0] + up[0] + right[0];
   pverts[1][1] = r_entorigin[1] + up[1] + right[1];
   pverts[1][2] = r_entorigin[2] + up[2] + right[2];
   pverts[1][3] = sprite_width;
   pverts[1][4] = 0;

   pverts[2][0] = r_entorigin[0] + down[0] + right[0];
   pverts[2][1] = r_entorigin[1] + down[1] + right[1];
   pverts[2][2] = r_entorigin[2] + down[2] + right[2];
   pverts[2][3] = sprite_width;
   pverts[2][4] = sprite_height;

   pverts[3][0] = r_entorigin[0] + down[0] + left[0];
   pverts[3][1] = r_entorigin[1] + down[1] + left[1];
   pverts[3][2] = r_entorigin[2] + down[2] + left[2];
   pverts[3][3] = 0;
   pverts[3][4] = sprite_height;

   R_DrawSpriteFace();
}

/*
================
R_DrawSprite
================
*/
/* Of one whose texels say how much they cover */
static void R_SpriteCovers(const msprite_t *sprite)
{
   if (!sprite->covers)
      return;
   r_spritelook.mode = r_spritelook.mode == SPRITE_ADD ? SPRITE_COVER_ADD : SPRITE_COVER;
   memcpy(r_spritelook.cover, sprite->cover, 3);
}

void R_DrawSprite(const entity_t *e)
{
   int i;
   vec3_t tvec;
   float dot, angle, sr, cr;
   msprite_t *psprite = (msprite_t*)e->model->cache.data;
   const hl_look_t *look = e->look;

   r_spritelook.scale = look && look->scale > 0 ? look->scale : 1.0f;
   r_spritelook.along = r_spritelook.scale;
   r_spritelook.shift = 0.0f;
   r_spritelook.mode  = SPRITE_SOLID;
   if (look && look->rendermode != HL_RENDER_NORMAL
         && look->rendermode != HL_RENDER_ALPHA)
   {
      r_spritelook.mode = look->rendermode >= HL_RENDER_GLOW ? SPRITE_ADD : SPRITE_MIX;
      r_spritelook.alpha = look->alpha;
      memcpy(r_spritelook.color, look->color, 3);
      if (!look->color[0] && !look->color[1] && !look->color[2])
         memset(r_spritelook.color, 255, 3);
   }

   if (psprite->covers && r_spritelook.mode == SPRITE_SOLID)
   {
      r_spritelook.alpha = look && look->rendermode ? look->alpha : 255;
      memset(r_spritelook.color, 255, 3);
      if (look && (look->color[0] || look->color[1] || look->color[2]))
         memcpy(r_spritelook.color, look->color, 3);
   }
   R_SpriteCovers(psprite);

   r_spritedesc.pspriteframe = Mod_GetSpriteFrame(e, psprite, cl.time + e->syncbase);

   sprite_width = r_spritedesc.pspriteframe->width;
   sprite_height = r_spritedesc.pspriteframe->height;

   /* TODO: make this caller-selectable */
   if (psprite->type == SPR_FACING_UPRIGHT) {
      /* generate the sprite's axes, with vup straight up in worldspace, and */
      /* r_spritedesc.vright perpendicular to modelorg. */
      /* This will not work if the view direction is very close to straight up or */
      /* down, because the cross product will be between two nearly parallel */
      /* vectors and starts to approach an undefined state, so we don't draw if */
      /* the two vectors are less than 1 degree apart */
      tvec[0] = -modelorg[0];
      tvec[1] = -modelorg[1];
      tvec[2] = -modelorg[2];
      VectorNormalize(tvec);
      dot = tvec[2];		/* same as DotProduct (tvec, r_spritedesc.vup) because */
      /*  r_spritedesc.vup is 0, 0, 1 */
      if ((dot > 0.999848) || (dot < -0.999848))	/* cos(1 degree) = 0.999848 */
         return;
      r_spritedesc.vup[0] = 0;
      r_spritedesc.vup[1] = 0;
      r_spritedesc.vup[2] = 1;
      r_spritedesc.vright[0] = tvec[1];
      /* CrossProduct(r_spritedesc.vup, -modelorg, */
      r_spritedesc.vright[1] = -tvec[0];
      /*              r_spritedesc.vright) */
      r_spritedesc.vright[2] = 0;
      VectorNormalize(r_spritedesc.vright);
      r_spritedesc.vpn[0] = -r_spritedesc.vright[1];
      r_spritedesc.vpn[1] = r_spritedesc.vright[0];
      r_spritedesc.vpn[2] = 0;
      /* CrossProduct (r_spritedesc.vright, r_spritedesc.vup, */
      /*  r_spritedesc.vpn) */
   } else if (psprite->type == SPR_VP_PARALLEL) {
      /* generate the sprite's axes, completely parallel to the viewplane. There */
      /* are no problem situations, because the sprite is always in the same */
      /* position relative to the viewer */
      for (i = 0; i < 3; i++) {
         r_spritedesc.vup[i] = vup[i];
         r_spritedesc.vright[i] = vright[i];
         r_spritedesc.vpn[i] = vpn[i];
      }
   } else if (psprite->type == SPR_VP_PARALLEL_UPRIGHT) {
      /* generate the sprite's axes, with vup straight up in worldspace, and */
      /* r_spritedesc.vright parallel to the viewplane. */
      /* This will not work if the view direction is very close to straight up or */
      /* down, because the cross product will be between two nearly parallel */
      /* vectors and starts to approach an undefined state, so we don't draw if */
      /* the two vectors are less than 1 degree apart */
      dot = vpn[2];		/* same as DotProduct (vpn, r_spritedesc.vup) because */
      /*  r_spritedesc.vup is 0, 0, 1 */
      if ((dot > 0.999848) || (dot < -0.999848))	/* cos(1 degree) = 0.999848 */
         return;
      r_spritedesc.vup[0] = 0;
      r_spritedesc.vup[1] = 0;
      r_spritedesc.vup[2] = 1;
      r_spritedesc.vright[0] = vpn[1];
      /* CrossProduct (r_spritedesc.vup, vpn, */
      r_spritedesc.vright[1] = -vpn[0];	/*  r_spritedesc.vright) */
      r_spritedesc.vright[2] = 0;
      VectorNormalize(r_spritedesc.vright);
      r_spritedesc.vpn[0] = -r_spritedesc.vright[1];
      r_spritedesc.vpn[1] = r_spritedesc.vright[0];
      r_spritedesc.vpn[2] = 0;
      /* CrossProduct (r_spritedesc.vright, r_spritedesc.vup, */
      /*  r_spritedesc.vpn) */
   } else if (psprite->type == SPR_ORIENTED) {
      /* generate the sprite's axes, according to the sprite's world orientation */
      AngleVectors(e->angles, r_spritedesc.vpn, r_spritedesc.vright,
            r_spritedesc.vup);
   } else if (psprite->type == SPR_VP_PARALLEL_ORIENTED) {
      /* generate the sprite's axes, parallel to the viewplane, but rotated in */
      /* that plane around the center according to the sprite entity's roll */
      /* angle. So vpn stays the same, but vright and vup rotate */
      angle = e->angles[ROLL] * (M_PI * 2 / 360);
      sr = sinf(angle);
      cr = cosf(angle);

      for (i = 0; i < 3; i++) {
         r_spritedesc.vpn[i] = vpn[i];
         r_spritedesc.vright[i] = vright[i] * cr + vup[i] * sr;
         r_spritedesc.vup[i] = vright[i] * -sr + vup[i] * cr;
      }
   } else {
      Sys_Error("%s: Bad sprite type %d", __func__, psprite->type);
      return;
   }

   VectorCopy(r_entorigin, r_spritedesc.origin);
   r_spritedesc.motion_id = e->motion_id;
   if (gpu_walls.moves)
   {
      GpuMotion_Entity(e->motion_id, r_spritedesc.vright, r_spritedesc.vup,
            r_spritedesc.vpn, r_entorigin, NULL);
      if (r_spritelook.mode != SPRITE_SOLID)
      {
         const float away = -DotProduct(modelorg, vpn);
         GpuMotion_Flat(away > 1.0f ? 1.0f / away : 1.0f);
      }
   }

   R_RotateSprite(psprite->beamlength);

   R_SetupAndDrawSprite();
   r_spritedesc.motion_id = 0;		/* (beams have none) */
   gpu_walls.motion       = 0;
}

#ifdef HAVE_HALFLIFE
/*
================
R_DrawBeams

Half-Life's: a strip of a sprite from one place to another that always
shows its breadth, straight or as crooked as lightning, laid over what is
there; or a ring of it
================
*/
#define BEAM_STEPS 64		/* a power of two */
#define BEAM_REPEAT 100.0f	/* units till the picture comes again */

static float beam_way[BEAM_STEPS + 1];

/* How far it strays at each step: between two the middle of both and half
 * as much again of chance as before.  Its ends are where they are. */
static void R_BeamWay(unsigned seed)
{
   int step, i;

   beam_way[0] = beam_way[BEAM_STEPS] = 0.0f;
   for (step = BEAM_STEPS / 2; step; step /= 2)
      for (i = step; i < BEAM_STEPS; i += step * 2)
      {
         seed = seed * 1103515245u + 12345u;
         beam_way[i] = (beam_way[i - step] + beam_way[i + step]) * 0.5f
            + ((int)(seed >> 16 & 0x7fff) - 0x4000) * (1.0f / 0x4000) * step * 0.5f;
      }
}

/* One piece: its corners, and where on the picture it begins and ends */
static void R_BeamPiece(const vec3_t a, const vec3_t aside, const vec3_t b,
      const vec3_t bside, float from, float to)
{
   vec5_t *v = clip_verts[0];
   vec3_t mid, along, side;
   float length, breadth;
   int i;

   for (i = 0; i < 3; i++)
   {
      v[0][i]  = a[i] - aside[i];
      v[1][i]  = a[i] + aside[i];
      v[2][i]  = b[i] + bside[i];
      v[3][i]  = b[i] - bside[i];
      mid[i]   = (a[i] + b[i]) * 0.5f;
      along[i] = b[i] - a[i];
      side[i]  = aside[i] + bside[i];
   }
   v[0][3] = v[3][3] = 0;
   v[1][3] = v[2][3] = sprite_width;
   v[0][4] = v[1][4] = from * sprite_height;
   v[2][4] = v[3][4] = to * sprite_height;

   length  = VectorNormalize(along);
   breadth = VectorNormalize(side);
   if (length < 0.01f || breadth < 0.001f || to <= from)
      return;
   VectorCopy(mid, r_entorigin);
   VectorSubtract(r_origin, mid, modelorg);
   VectorCopy(side, r_spritedesc.vright);
   VectorScale(along, -1, r_spritedesc.vup);
   CrossProduct(r_spritedesc.vup, side, r_spritedesc.vpn);
   if (DotProduct(r_spritedesc.vpn, modelorg) > -0.01f)
      return;                   /* (seen from its edge) */
   r_spritelook.scale = breadth / sprite_width;
   r_spritelook.along = length / ((to - from) * sprite_height);
   r_spritelook.shift = ((from + to) * 0.5f - 0.5f) * sprite_height;
   R_DrawSpriteFace();
}

/* A piece where the picture may come to its end and begin again */
static void R_BeamPieces(const vec3_t a, const vec3_t aside, const vec3_t b,
      const vec3_t bside, float from, float to)
{
   vec3_t cut, cutside;
   const float whole = floorf(from);
   float at;
   int i;

   from -= whole;
   to   -= whole;
   if (to <= 1.0f || to - from > 1.0f)
   {
      R_BeamPiece(a, aside, b, bside, from, to > 1.0f ? 1.0f : to);
      return;
   }
   at = (1.0f - from) / (to - from);
   for (i = 0; i < 3; i++)
   {
      cut[i]     = a[i] + (b[i] - a[i]) * at;
      cutside[i] = aside[i] + (bside[i] - aside[i]) * at;
   }
   R_BeamPiece(a, aside, cut, cutside, from, 1.0f);
   R_BeamPiece(cut, cutside, b, bside, 0.0f, to - 1.0f);
}

static void R_BeamSide(const vec3_t at, const vec3_t along, float width, vec3_t side)
{
   vec3_t to;

   VectorSubtract(at, r_origin, to);
   CrossProduct(along, to, side);
   VectorNormalize(side);
   VectorScale(side, width, side);
}

static void R_BeamBrightness(const hl_beam_t *b, float along)
{
   float bright = b->bright;

   if (b->flags & HL_BEAM_SHADEIN)
      bright *= (b->flags & HL_BEAM_SHADEOUT)
         ? 1.0f - fabsf(along * 2.0f - 1.0f) : along;
   else if (b->flags & HL_BEAM_SHADEOUT)
      bright *= 1.0f - along;
   r_spritelook.alpha = (int)(bright * 255.0f);
}

static void R_DrawBeamLine(const hl_beam_t *b)
{
   vec3_t way, along, last, now, lastside, side;
   float length, stray, scroll;
   int steps, i, j;

   VectorSubtract(b->to, b->from, way);
   VectorCopy(way, along);
   length = VectorNormalize(along);
   if (length < 0.1f)
      return;
   steps = 1 + (int)(length / BEAM_REPEAT);
   stray = 0.0f;
   if (b->noise > 0.0f)
   {
      steps = (int)(length * (b->noise >= 0.5f ? 0.25f : 0.075f)) + 3;
      if (steps > length / (b->width * 1.414f) + 1.0f)
         steps = (int)(length / (b->width * 1.414f)) + 1;
      stray = b->noise * length * 0.02f;
      if (b->flags & HL_BEAM_SINE)
      {
         steps = 16;
         stray = b->noise * 10.0f;
      }
      else
         R_BeamWay(b->seed);
   }
   steps  = steps < 1 ? 1 : steps > BEAM_STEPS ? BEAM_STEPS : steps;
   scroll = b->time * b->scroll;
   scroll -= floorf(scroll);

   for (i = 0; i <= steps; i++)
   {
      const float part = (float)i / (float)steps;

      VectorMA(b->from, part, way, now);
      if (stray > 0.0f)
      {
         const float turn = part * (float)M_PI * 3.0f + b->time;
         const float far_ = (b->flags & HL_BEAM_SINE)
            ? stray * sinf(part * (float)M_PI * 1.6f * steps * 0.1f + b->time)
            : stray * beam_way[(int)(part * BEAM_STEPS)];
         for (j = 0; j < 3; j++)
            now[j] += far_ * (vup[j] * sinf(turn) + vright[j] * cosf(turn));
      }
      if (i)
      {
         VectorSubtract(now, last, along);
         VectorNormalize(along);
      }
      R_BeamSide(now, along, b->width, side);
      if (i)
      {
         if (i == 1)
            R_BeamSide(last, along, b->width, lastside);
         R_BeamBrightness(b, part - 0.5f / steps);
         R_BeamPieces(last, lastside, now, side,
               scroll + (part - 1.0f / steps) * length / BEAM_REPEAT,
               scroll + part * length / BEAM_REPEAT);
      }
      VectorCopy(now, last);
      VectorCopy(side, lastside);
   }
}

/* Around from, so far away: upright, flat, or a line */
static void R_DrawBeamRing(const hl_beam_t *b)
{
   enum { STEPS = 32 };
   vec3_t last, now, lastside, side, along;
   int i;

   if (b->radius < 1.0f)
      return;
   R_BeamBrightness(b, 0.5f);
   for (i = 0; i <= STEPS; i++)
   {
      const float turn = (float)i * (float)M_PI * 2.0f / STEPS;
      const float c = cosf(turn), s = sinf(turn);
      const float out = b->shape == HL_BEAM_DISK ? b->radius * 0.5f : b->radius;

      now[0] = b->from[0] + c * out;
      now[1] = b->from[1] + s * out;
      now[2] = b->from[2];
      along[0] = -s;
      along[1] = c;
      along[2] = 0.0f;
      if (b->shape == HL_BEAM_CYLINDER)
      {
         side[0] = side[1] = 0.0f;
         side[2] = b->width;
      }
      else if (b->shape == HL_BEAM_DISK)
      {
         side[0] = c * out;
         side[1] = s * out;
         side[2] = 0.0f;
      }
      else
         R_BeamSide(now, along, b->width, side);
      if (i)
      {
         vec3_t mid, turned, eye;
         const float from = (float)(i - 1) / 4.0f, to = (float)i / 4.0f;

         /* (its face is to be towards us, whichever that is) */
         VectorAdd(last, now, mid);
         VectorScale(mid, 0.5f, mid);
         VectorSubtract(mid, r_origin, eye);
         CrossProduct(side, along, turned);
         if (DotProduct(turned, eye) < 0.0f)
         {
            VectorScale(lastside, -1.0f, lastside);
            VectorScale(side, -1.0f, turned);
            R_BeamPieces(last, lastside, now, turned, from, to);
         }
         else
            R_BeamPieces(last, lastside, now, side, from, to);
      }
      VectorCopy(now, last);
      VectorCopy(side, lastside);
   }
}

void R_DrawBeams(void)
{
   static entity_t ent;
   const hl_beam_t *b;
   int count = HL_Beams(&b);

   for (; count > 0; count--, b++)
   {
      ent.model = b->sprite;
      ent.frame = b->frame;
      r_spritedesc.pspriteframe = Mod_GetSpriteFrame(&ent,
            (msprite_t *)b->sprite->cache.data, b->time);
      sprite_width  = r_spritedesc.pspriteframe->width;
      sprite_height = r_spritedesc.pspriteframe->height;
      r_spritelook.mode = (b->flags & HL_BEAM_SOLID) ? SPRITE_MIX : SPRITE_ADD;
      memcpy(r_spritelook.color, b->color, 3);
      R_SpriteCovers((const msprite_t *)b->sprite->cache.data);
      if (b->shape == HL_BEAM_LINE)
         R_DrawBeamLine(b);
      else
         R_DrawBeamRing(b);
   }
}
#endif
