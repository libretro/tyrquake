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
/* d_polyset.c: routines for drawing sets of polygons sharing the same */
/* texture (used for Alias models) */

#include <stdint.h>

#include "quakedef.h"
#include "r_local.h"
#include "d_local.h"
#include "gpu_walls.h"

/* TODO: put in span spilling to shrink list size */
/* !!! if this is changed, it must be changed in d_polysa.s too !!! */
#define DPS_MAXSPANS MAXHEIGHT+1
			/* 1 extra for spanpackage that marks end */

/* !!! if this is changed, it must be changed in asm_draw.h too !!! */
typedef struct {
    void *pdest;
    short *pz;
    int count;
    byte *ptex;
    int sfrac, tfrac, light, zi;
    float nx, ny, nz;       /* Phong: vertex normal at the start of this row */
} spanpackage_t;

typedef struct {
    int isflattop;
    int numleftedges;
    int *pleftedgevert0;
    int *pleftedgevert1;
    int *pleftedgevert2;
    int numrightedges;
    int *prightedgevert0;
    int *prightedgevert1;
    int *prightedgevert2;
} edgetable;

int r_p0[6], r_p1[6], r_p2[6];

/* Phong shading state. All of this is set up only when r_phongshading.value
 * is non-zero. When the cvar is off, none of these are touched and the
 * existing Gouraud (per-vertex) light interpolant via r_p0[4]/r_p1[4]/r_p2[4]
 * carries the rasterizer as before. */
static float r_n0[3], r_n1[3], r_n2[3];                      /* per-triangle vertex normals */
static float r_nxstepx, r_nxstepy;                           /* nx gradient (per pixel x, per row y) */
static float r_nystepx, r_nystepy;                           /* ny gradient */
static float r_nzstepx, r_nzstepy;                           /* nz gradient */
static float d_nx, d_nxbasestep, d_nxextrastep;              /* nx state along left edge */
static float d_ny, d_nybasestep, d_nyextrastep;              /* ny state */
static float d_nz, d_nzbasestep, d_nzextrastep;              /* nz state */

/* Light setup data shared with r_alias.c. r_plightvec holds the
 * model-space light direction set up in R_AliasSetupLighting; the
 * Phong inner loop computes per-pixel dot(N, L) using it.
 * r_phalfvec is the Blinn-Phong halfway vector L+V, also in model
 * space, used by the optional specular term. */
extern vec3_t r_plightvec;
extern vec3_t r_phalfvec;
extern int    r_ambientlight;
extern float  r_shadelight;

/* Specular LUT.  Indexed by clamp(dot(N, H), 0, 1) * 255 to give a
 * brightness contribution in light-units.  Built in
 * D_PolysetUpdateSpecularLUT() whenever the r_phongshading cvar
 * value indicates a different exponent has been requested.
 *
 * SPECULAR_PEAK is the maximum highlight contribution in light-units
 * (one colormap-row jump is 256, so SPECULAR_PEAK = 5120 = 20 rows
 * worth, which lifts the brightest specular pixel by ~20 colormap
 * rows -- visible but not saturating).  PHONG_SPECULAR_EXPONENT is
 * the power for the Blinn-Phong term; 16 is a reasonable middle
 * ground for Quake's matte-but-not-flat materials. */
#define SPECULAR_PEAK            5120
#define PHONG_SPECULAR_EXPONENT  16.0f

static int   specular_lut[256];
static float specular_lut_exponent = -1.0f;       /* sentinel: not built */

static void D_BuildSpecularLUT(float exponent)
{
    int i;
    for (i = 0; i < 256; i++) {
	float dot = (float)i / 255.0f;
	float spec = (float)pow(dot, exponent);
	specular_lut[i] = (int)(spec * SPECULAR_PEAK);
    }
    specular_lut_exponent = exponent;
}

/* Colored-lighting state, consumed by the RGB-output rasterizers
 * (D_PolysetDrawSpansRGB and D_PolysetDrawSpansPhongRGB).
 * d_polyset_tint is set per model by R_AliasTint: 256 is the light's own;
 * host_fullbrights is the count of self-illuminated palette entries
 * (set in host.c at startup). */
int           d_polyset_tint[3] = { 256, 256, 256 };
extern int    host_fullbrights;

/* 4x4 ordered (Bayer) dither matrix.  Values are pre-scaled additive
 * offsets in light-units, where one colormap-row jump is 256.  Adding
 * the table value to a Gouraud- or Phong-interpolated `light` before
 * the `& 0xFF00` row-select truncation breaks the visible 64-row
 * banding into a stippled threshold without changing the average
 * brightness.
 *
 * Construction: standard 4x4 Bayer matrix B = {0,8,2,10; 12,4,14,6;
 * 3,11,1,9; 15,7,13,5}, then offset = (B * 16) - 120, giving values
 * in the range [-120, +120] symmetrically around zero.  Used only
 * when r_lightdither.value is non-zero; the rasterizer pulls a
 * pointer to either dither_bayer4 (enabled) or dither_zero4
 * (disabled, all zero) once per call so the inner loop has a single
 * unconditional table lookup. */
static const int dither_bayer4[4][4] = {
    { -120,    8,  -88,   40 },
    {   72,  -56,  104,  -24 },
    {  -72,   56, -104,   24 },
    {  120,   -8,   88,  -40 }
};
/* What a light may be that the dither is yet to be added to: with it, it is in
 * the first of the 64 rows still, or in the last */
#define LIGHT_LEAST 120
#define LIGHT_MOST  (VID_GRADES * 256 - 1 - 120)

static const int dither_zero4[4][4] = {
    { 0, 0, 0, 0 }, { 0, 0, 0, 0 }, { 0, 0, 0, 0 }, { 0, 0, 0, 0 }
};


byte *d_pcolormap;

int d_xdenom;

static edgetable *pedgetable;
static edgetable edgetables[12] = {
    {0, 1, r_p0, r_p2, NULL, 2, r_p0, r_p1, r_p2},
    {0, 2, r_p1, r_p0, r_p2, 1, r_p1, r_p2, NULL},
    {1, 1, r_p0, r_p2, NULL, 1, r_p1, r_p2, NULL},
    {0, 1, r_p1, r_p0, NULL, 2, r_p1, r_p2, r_p0},
    {0, 2, r_p0, r_p2, r_p1, 1, r_p0, r_p1, NULL},
    {0, 1, r_p2, r_p1, NULL, 1, r_p2, r_p0, NULL},
    {0, 1, r_p2, r_p1, NULL, 2, r_p2, r_p0, r_p1},
    {0, 2, r_p2, r_p1, r_p0, 1, r_p2, r_p0, NULL},
    {0, 1, r_p1, r_p0, NULL, 1, r_p1, r_p2, NULL},
    {1, 1, r_p2, r_p1, NULL, 1, r_p0, r_p1, NULL},
    {1, 1, r_p1, r_p0, NULL, 1, r_p2, r_p0, NULL},
    {0, 1, r_p0, r_p2, NULL, 1, r_p0, r_p1, NULL},
};

/* FIXME: some of these can become statics */
int a_sstepxfrac, a_tstepxfrac, r_lstepx, a_ststepxwhole;
int r_sstepx, r_tstepx, r_lstepy, r_sstepy, r_tstepy;
int r_zistepx, r_zistepy;
int d_aspancount, d_countextrastep;

spanpackage_t *a_spans;
spanpackage_t *d_pedgespanpackage;
static int ystart;
byte *d_pdest, *d_ptex;
short *d_pz;
int d_sfrac, d_tfrac, d_light, d_zi;
int d_ptexextrastep, d_sfracextrastep;
int d_tfracextrastep, d_lightextrastep, d_pdestextrastep;
int d_lightbasestep, d_pdestbasestep, d_ptexbasestep;
int d_sfracbasestep, d_tfracbasestep;
int d_ziextrastep, d_zibasestep;
int d_pzextrastep, d_pzbasestep;

typedef struct {
    int quotient;
    int remainder;
} adivtab_t;

static adivtab_t adivtab[32 * 32] = {
#include "adivtab.h"
};

byte *skintable[MAX_LBM_HEIGHT];
static int skinwidth;
static byte *skinstart;

void D_PolysetDrawSpans8(spanpackage_t *pspanpackage);
void D_PolysetDrawSpansPhong8(spanpackage_t *pspanpackage);
static void D_PolysetDrawSpansHoles(spanpackage_t *pspanpackage);
void D_PolysetDrawSpansPhongRGB(spanpackage_t *pspanpackage);
void D_PolysetCalcGradients(int skinwidth);
void D_PolysetSetEdgeTable(void);
void D_RasterizeAliasPolySmooth(void);
void D_PolysetScanLeftEdge(int height);


#define TINT_ROW (32 * 256)	/* of the colormap: the colours as they are */
#define D_PolysetTinted() \
   ((d_polyset_tint[0] ^ 256) | (d_polyset_tint[1] ^ 256) | (d_polyset_tint[2] ^ 256))

/* How the model is drawn, as render.h has it; but for 0 it is drawn here */
int d_polyset_holes, d_polyset_over;
qboolean d_polyset_own;	/* the skin's bytes are its own: none shine */
const byte *d_polyset_colors;	/* then: red, green, blue and a fourth of each */

static void D_DrawSubdiv(void);
static qboolean D_PolysetLook(void);
static qboolean polyset_rows;
static void D_DrawNonSubdiv(void);
static qboolean D_PolysetFront(const finalvert_t *const at[3]);
static qboolean D_PolysetFine(void);
static void D_PolysetRecursiveTriangle(int *p1, int *p2, int *p3);

/*
================
D_PolysetDraw
================
*/
/* Module-static span scratch.  Previously a 76928-byte stack local in
 * D_PolysetDraw, large enough that the function prologue ran a stack
 * probe loop (subq $4096, %rsp + orq $0, (%rsp) + cmp + jne, 18
 * iterations) on every call before any actual work could begin.
 *
 * Sized exactly the same as the previous stack local
 * (CACHE_PAD_ARRAY(DPS_MAXSPANS + 1, spanpackage_t)) so the rasterizer
 * sees an identical scratch buffer.  Aligned to CACHE_SIZE directly so
 * a_spans can take the array base address without the runtime
 * (uintptr_t)align trick the stack version needed.
 *
 * Safe to make file-static because D_PolysetDraw is called only from
 * the rendering thread (libretro keeps GS/audio on separate threads
 * that never touch the SW polyset path) and never recurses -- the
 * rasterizer it dispatches to (D_DrawSubdiv / D_DrawNonSubdiv ->
 * D_PolysetRecursiveTriangle and friends) doesn't call back into
 * D_PolysetDraw. */
CACHE_ALIGN_DECL(static spanpackage_t
    d_polyset_spans[CACHE_PAD_ARRAY(DPS_MAXSPANS + 1, spanpackage_t)]);

/* The GPU has the world: what is drawn is handed over to it as pixels, and
 * what shines through as pixels that do something to what is there */
static void
D_PolysetPixels(void)
{
   const finalvert_t *fv = r_affinetridesc.pfinalverts;
   const mtriangle_t *tri = r_affinetridesc.ptriangles;
   int x0 = vid.width, y0 = vid.height, x1 = 0, y1 = 0;
   int i, j;

   if (d_polyset_holes >= ALIAS_MIX)
   {
      if (!GpuPixels_Room(0, GPU_PIXEL_BLEND))
         GpuWalls_Give();
      if (!gpu_walls.on)
         D_MixTables(NULL);
      return;
   }
   if (d_polyset_holes >= ALIAS_HOLEY)
   {
      if (!GpuPixels_Room(0, GPU_PIXEL_TINT) || !GpuPixels_Room(0, GPU_PIXEL_OVER))
         GpuWalls_Give();
      return;
   }
   for (i = 0; i < r_affinetridesc.numtriangles; i++)
      for (j = 0; j < 3; j++)
      {
         const int *v = fv[tri[i].vertindex[j]].v;

         x0 = qmin(x0, v[0]);
         y0 = qmin(y0, v[1]);
         x1 = qmax(x1, v[0] + 1);
         y1 = qmax(y1, v[1] + 1);
      }
   GpuPixels_Begin(x0, y0, x1, y1);
}

void
D_PolysetDraw(void)
{
   a_spans = d_polyset_spans;

   polyset_rows = D_PolysetLook();
   if (gpu_walls.on && !polyset_rows)
      D_PolysetPixels();
   if (r_affinetridesc.drawtype)
      D_DrawSubdiv();
   else
      D_DrawNonSubdiv();
}


/*
================
D_PolysetDrawFinalVerts

TODO/FIXME - Needs updates/specialization for Hexen 2
================
*/
void
D_PolysetDrawFinalVerts(finalvert_t *fv, int nverts)
{
   int i, z;
   int16_t *zbuf;

   if (gpu_walls.on)
      for (i = 0; i < nverts; i++)
         GpuPixels_Begin(fv[i].v[0], fv[i].v[1], fv[i].v[0] + 1, fv[i].v[1] + 1);
   for (i = 0; i < nverts; i++, fv++)
   {
      /* valid triangle coordinates for filling can include the bottom and
       * right clip edges, due to the fill rule; these shouldn't be drawn */
      if ((fv->v[0] < r_refdef.vrectright) &&
            (fv->v[1] < r_refdef.vrectbottom))
      {
         /* Baker - in very rare occassions, these may have 
          * negative values and can result in a memory access violation */
         if (fv->v[0] >=0 && fv->v[1] >=0)
         {
            z = fv->v[5] >> 16;
            zbuf = zspantable[fv->v[1]] + fv->v[0];
            if (z >= *zbuf)
            {
               int pix;

               *zbuf = z;
               pix = skintable[fv->v[3] >> 16][fv->v[2] >> 16];
               pix = ((byte *)acolormap)[pix + (fv->v[4] & 0xFF00)];
               d_viewbuffer[d_scantable[fv->v[1]] + fv->v[0]] = pix;
            }
         }
      }
   }
}


/*
================
D_DrawSubdiv

TODO/FIXME - Needs updates/specialization for Hexen 2
================
*/
static void D_DrawSubdiv(void)
{
   int i;
   finalvert_t *pfv  = r_affinetridesc.pfinalverts;
   mtriangle_t *ptri = r_affinetridesc.ptriangles;
   int lnumtriangles = r_affinetridesc.numtriangles;

   for (i = 0; i < lnumtriangles; i++)
   {
      finalvert_t *index0 = pfv + ptri[i].vertindex[0];
      finalvert_t *index1 = pfv + ptri[i].vertindex[1];
      finalvert_t *index2 = pfv + ptri[i].vertindex[2];

      if (((index0->v[1] - index1->v[1]) *
               (index0->v[0] - index2->v[0]) -
               (index0->v[0] - index1->v[0]) *
               (index0->v[1] - index2->v[1])) >= 0)
         continue;

      d_pcolormap = &((byte *)acolormap)[index0->v[4] & 0xFF00];

      if (ptri[i].facesfront)
         D_PolysetRecursiveTriangle(index0->v, index1->v, index2->v);
      else
      {
         int s0 = index0->v[2];
         int s1 = index1->v[2];
         int s2 = index2->v[2];

         if (index0->flags & ALIAS_ONSEAM)
            index0->v[2] += r_affinetridesc.seamfixupX16;
         if (index1->flags & ALIAS_ONSEAM)
            index1->v[2] += r_affinetridesc.seamfixupX16;
         if (index2->flags & ALIAS_ONSEAM)
            index2->v[2] += r_affinetridesc.seamfixupX16;

         D_PolysetRecursiveTriangle(index0->v, index1->v, index2->v);

         index0->v[2] = s0;
         index1->v[2] = s1;
         index2->v[2] = s2;
      }
   }
}


polyset_bend_t d_polyset_bend;
static float polyset_way[6];

/* How far each vertex of a triangle came more than the model that it is of,
 * because that has another shape than in the last view.  In the view: across
 * and down in pixels times z, and z */
static void D_PolysetBends(const mtriangle_t *tri, float by[3][3])
{
   const polyset_bend_t *b = &d_polyset_bend;
   int i, k;

   for (i = 0; i < 3; i++)
   {
      const int v = tri->vertindex[i];
      float d[3];

      if (b->by)
      {
         VectorCopy(b->by[v], by[i]);
         continue;
      }
      for (k = 0; k < 3; k++)
         d[k] = b->was[0][v].v[k] - b->now[0][v].v[k]
            + b->was_blend * (b->was[1][v].v[k] - b->was[0][v].v[k])
            - b->now_blend * (b->now[1][v].v[k] - b->now[0][v].v[k]);
      for (k = 0; k < 3; k++)
         by[i][k] = DotProduct(b->to[k], d);
   }
}

/* The same of the triangle that is drawn, which is a part of another */
static void D_PolysetCutBends(const int *const p[3], float by[3][3])
{
   const mtriangle_t *cut = d_polyset_bend.cut;
   const auxvert_t *aux   = (const auxvert_t *)d_polyset_bend.cut_at;
   const float *a = aux[cut->vertindex[0]].fv;
   float of[3][3], e[3], f[3], at[3], ee, ef, ff, det;
   int i, k;

   D_PolysetBends(cut, of);
   VectorSubtract(aux[cut->vertindex[1]].fv, a, e);
   VectorSubtract(aux[cut->vertindex[2]].fv, a, f);
   ee  = DotProduct(e, e);
   ef  = DotProduct(e, f);
   ff  = DotProduct(f, f);
   det = ee * ff - ef * ef;
   det = det > 1e-9f ? 1.0f / det : 0.0f;
   for (i = 0; i < 3; i++)
   {
      const float z = ziscale / (p[i][5] > 1 ? (float)p[i][5] : 1.0f);
      float s, t;

      at[0] = (p[i][0] - aliasxcenter) / aliasxscale * z - a[0];
      at[1] = (p[i][1] - aliasycenter) / aliasyscale * z - a[1];
      at[2] = z - a[2];
      s = qclamp((ff * DotProduct(at, e) - ef * DotProduct(at, f)) * det, 0.0f, 1.0f);
      t = qclamp((ee * DotProduct(at, f) - ef * DotProduct(at, e)) * det, 0.0f, 1.0f);
      for (k = 0; k < 3; k++)
         by[i][k] = of[0][k] + s * (of[1][k] - of[0][k]) + t * (of[2][k] - of[0][k]);
   }
}

/* How many pixels back that is for each pixel of it: polyset_way */
static void D_PolysetBend(const mtriangle_t *tri)
{
   const int *const p[3] = { r_p0, r_p1, r_p2 };
   const float ax = (float)(r_p1[0] - r_p0[0]), ay = (float)(r_p1[1] - r_p0[1]);
   const float bx = (float)(r_p2[0] - r_p0[0]), by = (float)(r_p2[1] - r_p0[1]);
   const float area = ax * by - ay * bx;
   float of[3][3], way[3][2];
   int i, k;

   if (d_polyset_bend.of == r_affinetridesc.pfinalverts)
      D_PolysetBends(tri, of);
   else
      D_PolysetCutBends(p, of);
   for (i = 0; i < 3; i++)
   {
      float zi = (float)p[i][5] / ziscale;

      /* (as far from the eye as it was) */
      zi /= qmax(1.0f + zi * of[i][2], 0.2f);
      way[i][0] = (of[i][0] - (p[i][0] - xcenter) * of[i][2]) * zi;
      way[i][1] = (of[i][1] - (p[i][1] - ycenter) * of[i][2]) * zi;
   }
   for (k = 0; k < 2; k++)
   {
      const float a = way[1][k] - way[0][k], b = way[2][k] - way[0][k];
      float gx = 0.0f, gy = 0.0f;

      if (area > 16.0f || area < -16.0f)
      {
         gx = (a * by - b * ay) / area;
         gy = (b * ax - a * bx) / area;
         polyset_way[k] = way[0][k] - gx * r_p0[0] - gy * r_p0[1];
      }
      else        /* (of a few pixels) */
         polyset_way[k] = (way[0][k] + way[1][k] + way[2][k]) / 3.0f;
      polyset_way[2 + k] = gx;
      polyset_way[4 + k] = gy;
   }
}

/*
================
D_DrawNonSubdiv

TODO/FIXME - Needs updates/specialization for Hexen 2
================
*/
static INLINE void D_DrawTriangles(const qboolean bends)
{
   int i;

   finalvert_t *pfv = r_affinetridesc.pfinalverts;
   mtriangle_t *ptri = r_affinetridesc.ptriangles;
   int lnumtriangles = r_affinetridesc.numtriangles;
   for (i = 0; i < lnumtriangles; i++, ptri++)
   {
      finalvert_t *index0 = pfv + ptri->vertindex[0];
      finalvert_t *index1 = pfv + ptri->vertindex[1];
      finalvert_t *index2 = pfv + ptri->vertindex[2];

      d_xdenom = (index0->v[1] - index1->v[1]) *
         (index0->v[0] - index2->v[0]) -
         (index0->v[0] - index1->v[0]) * (index0->v[1] - index2->v[1]);

      if (d_xdenom >= 0) {
         continue;
      }

      r_p0[0] = index0->v[0];	/* u */
      r_p0[1] = index0->v[1];	/* v */
      r_p0[2] = index0->v[2];	/* s */
      r_p0[3] = index0->v[3];	/* t */
      r_p0[4] = index0->v[4];	/* light */
      r_p0[5] = index0->v[5];	/* iz */

      r_p1[0] = index1->v[0];
      r_p1[1] = index1->v[1];
      r_p1[2] = index1->v[2];
      r_p1[3] = index1->v[3];
      r_p1[4] = index1->v[4];
      r_p1[5] = index1->v[5];

      r_p2[0] = index2->v[0];
      r_p2[1] = index2->v[1];
      r_p2[2] = index2->v[2];
      r_p2[3] = index2->v[3];
      r_p2[4] = index2->v[4];
      r_p2[5] = index2->v[5];

      if (bends)
         D_PolysetBend(ptri);

      if (r_phongshading.value) {
         r_n0[0] = index0->n[0]; r_n0[1] = index0->n[1]; r_n0[2] = index0->n[2];
         r_n1[0] = index1->n[0]; r_n1[1] = index1->n[1]; r_n1[2] = index1->n[2];
         r_n2[0] = index2->n[0]; r_n2[1] = index2->n[1]; r_n2[2] = index2->n[2];
      }

      if (!ptri->facesfront) {
         if (index0->flags & ALIAS_ONSEAM)
            r_p0[2] += r_affinetridesc.seamfixupX16;
         if (index1->flags & ALIAS_ONSEAM)
            r_p1[2] += r_affinetridesc.seamfixupX16;
         if (index2->flags & ALIAS_ONSEAM)
            r_p2[2] += r_affinetridesc.seamfixupX16;
      }

      D_PolysetSetEdgeTable();
      D_RasterizeAliasPolySmooth();
   }
}

/* The same by where the corners really are (D_PolysetFine) */
static void D_DrawFineTriangles(const qboolean bends)
{
   const finalvert_t *pfv  = r_affinetridesc.pfinalverts;
   const mtriangle_t *ptri = r_affinetridesc.ptriangles;
   int *const p[3]   = { r_p0, r_p1, r_p2 };
   float *const n[3] = { r_n0, r_n1, r_n2 };
   int i, k;

   for (i = 0; i < r_affinetridesc.numtriangles; i++, ptri++)
   {
      const finalvert_t *at[3];

      for (k = 0; k < 3; k++)
         at[k] = pfv + ptri->vertindex[k];
      d_xdenom = (at[0]->v[1] - at[1]->v[1]) * (at[0]->v[0] - at[2]->v[0])
         - (at[0]->v[0] - at[1]->v[0]) * (at[0]->v[1] - at[2]->v[1]);
      if (polyset_rows ? !D_PolysetFront(at) : d_xdenom >= 0)
         continue;
      for (k = 0; k < 3; k++)
      {
         memcpy(p[k], at[k]->v, sizeof(at[k]->v));
         VectorCopy(at[k]->n, n[k]);
      }
      if (bends)
         D_PolysetBend(ptri);
      for (k = 0; k < 3 && !ptri->facesfront; k++)
         if (at[k]->flags & ALIAS_ONSEAM)
            p[k][2] += r_affinetridesc.seamfixupX16;
      if ((polyset_rows && D_PolysetFine()) || d_xdenom >= 0)
         continue;
      D_PolysetSetEdgeTable();
      D_RasterizeAliasPolySmooth();
   }
}

static void D_DrawNonSubdiv(void)
{
   /* (one that was cut at the edge of the view has vertices of its own) */
   if (d_polyset_bend.of && (d_polyset_bend.cut
            || d_polyset_bend.of == r_affinetridesc.pfinalverts))
   {
      if (polyset_rows)
         D_DrawFineTriangles(true);
      else
         D_DrawTriangles(true);
      memset(polyset_way, 0, sizeof(polyset_way));
   }
   else if (gpu_walls.moves && polyset_rows)
      D_DrawFineTriangles(false);
   else
      D_DrawTriangles(false);
}


/*
================
D_PolysetRecursiveTriangle

TODO/FIXME - Needs updates/specialization for Hexen 2
================
*/
static void D_PolysetRecursiveTriangle(int *lp1, int *lp2, int *lp3)
{
   int *temp;
   int newobj[6];
   int z;
   int16_t *zbuf;

   int d = lp2[0] - lp1[0];
   if (d < -1 || d > 1)
      goto split;
   d = lp2[1] - lp1[1];
   if (d < -1 || d > 1)
      goto split;

   d = lp3[0] - lp2[0];
   if (d < -1 || d > 1)
      goto split2;
   d = lp3[1] - lp2[1];
   if (d < -1 || d > 1)
      goto split2;

   d = lp1[0] - lp3[0];
   if (d < -1 || d > 1)
      goto split3;
   d = lp1[1] - lp3[1];
   if (d < -1 || d > 1) {
split3:
      temp = lp1;
      lp1 = lp3;
      lp3 = lp2;
      lp2 = temp;

      goto split;
   }

   return;			/* entire tri is filled */

split2:
   temp = lp1;
   lp1 = lp2;
   lp2 = lp3;
   lp3 = temp;

split:
   /* split this edge */
   newobj[0] = (lp1[0] + lp2[0]) >> 1;
   newobj[1] = (lp1[1] + lp2[1]) >> 1;
   newobj[2] = (lp1[2] + lp2[2]) >> 1;
   newobj[3] = (lp1[3] + lp2[3]) >> 1;
   newobj[5] = (lp1[5] + lp2[5]) >> 1;

   /* draw the point if splitting a leading edge */
   if (lp2[1] > lp1[1])
      goto nodraw;
   if ((lp2[1] == lp1[1]) && (lp2[0] < lp1[0]))
      goto nodraw;


   z = newobj[5] >> 16;
   zbuf = zspantable[newobj[1]] + newobj[0];
   if (z >= *zbuf) {
      int pix;

      *zbuf = z;
      pix = d_pcolormap[skintable[newobj[3] >> 16][newobj[2] >> 16]];
      d_viewbuffer[d_scantable[newobj[1]] + newobj[0]] = pix;
   }

nodraw:
   /* recursively continue */
   D_PolysetRecursiveTriangle(lp3, lp1, newobj);
   D_PolysetRecursiveTriangle(lp3, newobj, lp2);
}

/*
================
D_PolysetUpdateTables
================
*/
void D_PolysetUpdateTables(void)
{
   if (  r_affinetridesc.skinwidth != skinwidth ||
         r_affinetridesc.pskin     != skinstart)
   {
      byte *s;
      int i;
      skinwidth = r_affinetridesc.skinwidth;
      skinstart = (byte*)r_affinetridesc.pskin;
      s = skinstart;

      for (i = 0; i < MAX_LBM_HEIGHT; i++, s += skinwidth)
         skintable[i] = s;
   }
}

/*
===================
D_PolysetScanLeftEdge
====================
*/
void D_PolysetScanLeftEdge(int height)
{
   const qboolean normals = r_phongshading.value != 0.0f;
   const int wide = r_affinetridesc.skinwidth;
   spanpackage_t *row = d_pedgespanpackage;

   do
   {
      row->pdest = d_pdest;
      row->pz    = d_pz;
      row->count = d_aspancount;
      row->ptex  = d_ptex;

      row->sfrac = d_sfrac;
      row->tfrac = d_tfrac;

      /* FIXME: need to clamp l, s, t, at both ends? */
      row->light = d_light;
      row->zi    = d_zi;

      if (normals) {
         row->nx = d_nx;
         row->ny = d_ny;
         row->nz = d_nz;
      }

      row++;

      errorterm += erroradjustup;
      if (errorterm >= 0) {
         d_pdest += d_pdestextrastep;
         d_pz += d_pzextrastep;
         d_aspancount += d_countextrastep;
         d_ptex += d_ptexextrastep;
         d_sfrac += d_sfracextrastep;
         d_ptex += d_sfrac >> 16;

         d_sfrac &= 0xFFFF;
         d_tfrac += d_tfracextrastep;
         if (d_tfrac & 0x10000) {
            d_ptex += wide;
            d_tfrac &= 0xFFFF;
         }
         d_light += d_lightextrastep;
         d_zi = (int)((unsigned)d_zi + (unsigned)d_ziextrastep);	/* wraps */
         if (normals) {
            d_nx += d_nxextrastep;
            d_ny += d_nyextrastep;
            d_nz += d_nzextrastep;
         }
         errorterm -= erroradjustdown;
      } else {
         d_pdest += d_pdestbasestep;
         d_pz += d_pzbasestep;
         d_aspancount += ubasestep;
         d_ptex += d_ptexbasestep;
         d_sfrac += d_sfracbasestep;
         d_ptex += d_sfrac >> 16;
         d_sfrac &= 0xFFFF;
         d_tfrac += d_tfracbasestep;
         if (d_tfrac & 0x10000) {
            d_ptex += wide;
            d_tfrac &= 0xFFFF;
         }
         d_light += d_lightbasestep;
         d_zi = (int)((unsigned)d_zi + (unsigned)d_zibasestep);	/* wraps */
         if (normals) {
            d_nx += d_nxbasestep;
            d_ny += d_nybasestep;
            d_nz += d_nzbasestep;
         }
      }
   } while (--height);
   d_pedgespanpackage = row;
}

/*
===================
D_PolysetSetUpForLineScan
====================
*/
static void D_PolysetSetUpForLineScan(fixed8_t startvertu, fixed8_t startvertv,
			  fixed8_t endvertu, fixed8_t endvertv)
{
   int tm = endvertu - startvertu;
   int tn = endvertv - startvertv;

   errorterm = -1;

   if (((tm <= 16) && (tm >= -15)) && ((tn <= 16) && (tn >= -15)))
   {
      adivtab_t *ptemp = &adivtab[((tm + 15) << 5) + (tn + 15)];
      ubasestep = ptemp->quotient;
      erroradjustup = ptemp->remainder;
      erroradjustdown = tn;
   }
   else
   {
      double dm = (double)tm;
      double dn = (double)tn;

      FloorDivMod(dm, dn, &ubasestep, &erroradjustup);

      erroradjustdown = dn;
   }
}

/*
================
D_PolysetCalcGradients
================
*/
void D_PolysetCalcGradients(int swidth)
{
   static float
      xstepdenominv
      ,   ystepdenominv
      ,   t0
      ,   t1
      ,   p01_minus_p21
      ,   p11_minus_p21
      ,   p00_minus_p20
      ,   p10_minus_p20
      ;

   xstepdenominv = 1.0 / (float)d_xdenom;
   ystepdenominv = -xstepdenominv;

   /* mankrip - optimization */
   p00_minus_p20 = (r_p0[0] - r_p2[0]) * ystepdenominv;
   p01_minus_p21 = (r_p0[1] - r_p2[1]) * xstepdenominv;
   p10_minus_p20 = (r_p1[0] - r_p2[0]) * ystepdenominv;
   p11_minus_p21 = (r_p1[1] - r_p2[1]) * xstepdenominv;

   t0 = r_p0[2] - r_p2[2];
   t1 = r_p1[2] - r_p2[2];
   r_sstepx  = (int)      (t1 * p01_minus_p21 - t0 * p11_minus_p21);
   r_sstepy  = (int)      (t1 * p00_minus_p20 - t0 * p10_minus_p20);

   t0 = r_p0[3] - r_p2[3];
   t1 = r_p1[3] - r_p2[3];
   r_tstepx  = (int)      (t1 * p01_minus_p21 - t0 * p11_minus_p21);
   r_tstepy  = (int)      (t1 * p00_minus_p20 - t0 * p10_minus_p20);

   /* ceil () for light so positive steps are exaggerated, negative steps diminished, */
   /* pushing us away from underflow toward overflow. */
   /* Underflow is very visible, overflow is very unlikely, because of ambient lighting */
   t0 = r_p0[4] - r_p2[4];
   t1 = r_p1[4] - r_p2[4];
   r_lstepx  = (int) ceilf (t1 * p01_minus_p21 - t0 * p11_minus_p21);
   r_lstepy  = (int) ceilf (t1 * p00_minus_p20 - t0 * p10_minus_p20);

   t0 = r_p0[5] - r_p2[5];
   t1 = r_p1[5] - r_p2[5];
   r_zistepx = (int)      (t1 * p01_minus_p21 - t0 * p11_minus_p21);
   r_zistepy = (int)      (t1 * p00_minus_p20 - t0 * p10_minus_p20);

   if (r_phongshading.value) {
      /* normal gradients (Phong shading): 3 axes x 2 directions each.
       * These are float because normals are unit-length floats and we
       * want the per-pixel interpolated normal to be representable. */
      float ft0, ft1;
      ft0 = r_n0[0] - r_n2[0];
      ft1 = r_n1[0] - r_n2[0];
      r_nxstepx = ft1 * p01_minus_p21 - ft0 * p11_minus_p21;
      r_nxstepy = ft1 * p00_minus_p20 - ft0 * p10_minus_p20;

      ft0 = r_n0[1] - r_n2[1];
      ft1 = r_n1[1] - r_n2[1];
      r_nystepx = ft1 * p01_minus_p21 - ft0 * p11_minus_p21;
      r_nystepy = ft1 * p00_minus_p20 - ft0 * p10_minus_p20;

      ft0 = r_n0[2] - r_n2[2];
      ft1 = r_n1[2] - r_n2[2];
      r_nzstepx = ft1 * p01_minus_p21 - ft0 * p11_minus_p21;
      r_nzstepy = ft1 * p00_minus_p20 - ft0 * p10_minus_p20;
   }

   a_sstepxfrac = r_sstepx & 0xFFFF;
   a_tstepxfrac = r_tstepx & 0xFFFF;

   a_ststepxwhole = swidth * (r_tstepx >> 16) + (r_sstepx >> 16);
}


/*
================
D_PolysetDrawSpansPhong8

Phong-shaded variant of D_PolysetDrawSpans8.  Per-pixel:
  - interpolate the vertex normal (nx, ny, nz)
  - renormalize via 1/sqrt(|N|^2)
  - recompute dot(N, L) and turn it into a colormap row index using
    the same pre-scaled r_ambientlight / r_shadelight as the Gouraud
    per-vertex setup.

Cost vs Gouraud: ~6x rasterizer ops per alias-model pixel.  Acceptable
on x86-64 / ARM64; punishing on 32-bit ARM.  Default off behind cvar.
================
*/
void D_PolysetDrawSpansPhong8(spanpackage_t *pspanpackage)
{
   byte *lpdest;
   byte *lptex;
   int lsfrac, ltfrac;
   int lzi;
   int16_t *lpz;
   float lnx, lny, lnz;
   const float Lx = r_plightvec[0];
   const float Ly = r_plightvec[1];
   const float Lz = r_plightvec[2];
   const int   ambient = qmax(r_ambientlight, LIGHT_LEAST);
   const float shade   = r_shadelight;
   const int (*dtab)[4] = (r_lightdither.value != 0.0f) ? dither_bayer4 : dither_zero4;

   /* Specular setup.  When r_phongshading >= 2 the rasterizer adds a
    * Blinn-Phong specular term: the LUT is built lazily on demand
    * (and only rebuilt if the exponent changes), and the halfway
    * vector is hoisted to scalar locals for the inner loop.  When
    * specular is off, do_specular is 0 and the inner-loop branch is
    * skipped; the LUT and halfway vector aren't touched. */
   const int do_specular = (r_phongshading.value >= 2.0f) ? 1 : 0;
   const float Hx = r_phalfvec[0];
   const float Hy = r_phalfvec[1];
   const float Hz = r_phalfvec[2];
   /* (a pixel that is written might be any of these, for all the compiler
    * knows, and it would read them again for each) */
   const byte *const lights = (const byte *)acolormap;
   const int whole = a_ststepxwhole;
   const int sstep = a_sstepxfrac;
   const int tstep = a_tstepxfrac;
   const unsigned zstep = (unsigned)r_zistepx;
   const int wide  = r_affinetridesc.skinwidth;

   if (do_specular && specular_lut_exponent != PHONG_SPECULAR_EXPONENT)
      D_BuildSpecularLUT(PHONG_SPECULAR_EXPONENT);

   do
   {
      int lcount = d_aspancount - pspanpackage->count;

      errorterm += erroradjustup;
      if (errorterm >= 0)
      {
         d_aspancount += d_countextrastep;
         errorterm -= erroradjustdown;
      }
      else
         d_aspancount += ubasestep;

      if (lcount > 0)
      {
         const int span_offset = (int)((byte*)pspanpackage->pdest - (byte*)d_viewbuffer);
         const int span_y      = span_offset / screenwidth;
         int       span_x      = span_offset - span_y * screenwidth;
         const int *drow       = dtab[span_y & 3];

         lpdest = (byte*)pspanpackage->pdest;
         lptex  = pspanpackage->ptex;
         lpz    = pspanpackage->pz;
         lsfrac = pspanpackage->sfrac;
         ltfrac = pspanpackage->tfrac;
         lzi    = pspanpackage->zi;
         lnx    = pspanpackage->nx;
         lny    = pspanpackage->ny;
         lnz    = pspanpackage->nz;

         do
         {
            if ((lzi >> 16) >= *lpz) {
               float nlen2 = lnx*lnx + lny*lny + lnz*lnz;
               int   light = ambient;
               if (nlen2 > 0.0f) {
                  float inv = 1.0f / sqrtf(nlen2);
                  float dot = (lnx*Lx + lny*Ly + lnz*Lz) * inv;
                  if (dot < 0.0f) {
                     light += (int)(shade * dot);
                     if (light < LIGHT_LEAST) light = LIGHT_LEAST;
                  }
                  /* Specular: dot(N_normalized, H) reuses the same
                   * 1/|N| inverse computed for the Lambert step.
                   * Positive ndoth means N points toward the
                   * halfway vector -- closer to a perfect specular
                   * reflection toward the camera.  Lower `light`
                   * = brighter colormap row, so subtract. */
                  if (do_specular) {
                     float ndoth = (lnx*Hx + lny*Hy + lnz*Hz) * inv;
                     if (ndoth > 0.0f) {
                        int idx = (int)(ndoth * 255.0f);
                        if (idx > 255) idx = 255;
                        light -= specular_lut[idx];
                        if (light < LIGHT_LEAST) light = LIGHT_LEAST;
                     }
                  }
               }
               light += drow[span_x & 3];
               *lpdest = lights[*lptex + (light & 0xFF00)];
               *lpz = lzi >> 16;
            }
            lpdest++;
            span_x++;
            lzi = (int)((unsigned)lzi + zstep);
            lpz++;
            lnx += r_nxstepx;
            lny += r_nystepx;
            lnz += r_nzstepx;
            lptex += whole;
            lsfrac += sstep;
            lptex += lsfrac >> 16;
            lsfrac &= 0xFFFF;
            ltfrac += tstep;
            if (ltfrac & 0x10000) {
               lptex += wide;
               ltfrac &= 0xFFFF;
            }
         } while (--lcount);
      }

      pspanpackage++;
   } while (pspanpackage->count != -999999);
}


/*
================
D_PolysetDrawSpansPhongRGB

Combined Phong shading + colored lighting.  Active when both
r_phongshading.value and coloredlights are true.

Same per-pixel Phong dot product as D_PolysetDrawSpansPhong8 (so
silhouettes get smooth lighting instead of Gouraud-banded), then
the resulting shade factor is applied to the texel-RGB times
tint from D_PolysetDrawSpansRGB (so the model
also gets the local BSP lightmap tint).

Cost: ~6x rasterizer arithmetic vs Gouraud (Phong path) plus the
small extra work of integer RGB modulation.  Default off behind
both cvars.
================
*/
void D_PolysetDrawSpansPhongRGB(spanpackage_t *pspanpackage)
{
   byte *lpdest;
   byte *lptex;
   int lsfrac, ltfrac;
   int lzi;
   int16_t *lpz;
   float lnx, lny, lnz;
   const float Lx = r_plightvec[0];
   const float Ly = r_plightvec[1];
   const float Lz = r_plightvec[2];
   const int   ambient = qmax(r_ambientlight, LIGHT_LEAST);
   const float shadelt = r_shadelight;
   byte ah;
   unsigned trans[3];
   unsigned char *pix24;
   const int (*dtab)[4] = (r_lightdither.value != 0.0f) ? dither_bayer4 : dither_zero4;
   /* See D_PolysetDrawSpansPhong8 for specular setup rationale. */
   const int do_specular = (r_phongshading.value >= 2.0f) ? 1 : 0;
   const float Hx = r_phalfvec[0];
   const float Hy = r_phalfvec[1];
   const float Hz = r_phalfvec[2];
   /* (a pixel that is written might be any of these, for all the compiler
    * knows, and it would read them again for each) */
   const byte *const lights = (const byte *)acolormap;
   const int whole = a_ststepxwhole;
   const int sstep = a_sstepxfrac;
   const int tstep = a_tstepxfrac;
   const unsigned zstep = (unsigned)r_zistepx;
   const int wide  = r_affinetridesc.skinwidth;
   const int tint0 = d_polyset_tint[0], tint1 = d_polyset_tint[1], tint2 = d_polyset_tint[2];

   if (do_specular && specular_lut_exponent != PHONG_SPECULAR_EXPONENT)
      D_BuildSpecularLUT(PHONG_SPECULAR_EXPONENT);

   do
   {
      int lcount = d_aspancount - pspanpackage->count;

      errorterm += erroradjustup;
      if (errorterm >= 0)
      {
         d_aspancount += d_countextrastep;
         errorterm -= erroradjustdown;
      }
      else
         d_aspancount += ubasestep;

      if (lcount > 0)
      {
         const int span_offset = (int)((byte*)pspanpackage->pdest - (byte*)d_viewbuffer);
         const int span_y      = span_offset / screenwidth;
         int       span_x      = span_offset - span_y * screenwidth;
         const int *drow       = dtab[span_y & 3];

         lpdest = (byte*)pspanpackage->pdest;
         lptex  = pspanpackage->ptex;
         lpz    = pspanpackage->pz;
         lsfrac = pspanpackage->sfrac;
         ltfrac = pspanpackage->tfrac;
         lzi    = pspanpackage->zi;
         lnx    = pspanpackage->nx;
         lny    = pspanpackage->ny;
         lnz    = pspanpackage->nz;

         do
         {
            if ((lzi >> 16) >= *lpz) {
               if (*lptex < host_fullbrights || d_polyset_own) {
                  /* Per-pixel Phong: renormalize the interpolated normal
                   * and recompute dot(N, L). */
                  float nlen2 = lnx*lnx + lny*lny + lnz*lnz;
                  int   light = ambient;
                  int   shade;
                  if (nlen2 > 0.0f) {
                     float inv = 1.0f / sqrtf(nlen2);
                     float dot = (lnx*Lx + lny*Ly + lnz*Lz) * inv;
                     if (dot < 0.0f) {
                        light += (int)(shadelt * dot);
                        if (light < LIGHT_LEAST) light = LIGHT_LEAST;
                     }
                     /* Specular contribution: same dot-product
                      * formulation as the grayscale Phong path,
                      * subtracting from `light` to brighten. */
                     if (do_specular) {
                        float ndoth = (lnx*Hx + lny*Hy + lnz*Hz) * inv;
                        if (ndoth > 0.0f) {
                           int idx = (int)(ndoth * 255.0f);
                           if (idx > 255) idx = 255;
                           light -= specular_lut[idx];
                           if (light < LIGHT_LEAST) light = LIGHT_LEAST;
                        }
                     }
                  }

                  light += drow[span_x & 3];

                  /* As in D_PolysetDrawSpansRGB */
                  shade = 64 - (light >> 8);

                  ah = lights[*lptex + TINT_ROW];
                  pix24 = (unsigned char *)&d_8to24table[ah];

                  trans[0] = (pix24[0] * tint0 * shade) >> 15;
                  trans[1] = (pix24[1] * tint1 * shade) >> 15;
                  trans[2] = (pix24[2] * tint2 * shade) >> 15;

                  if (trans[0] > 63) trans[0] = 63;
                  if (trans[1] > 63) trans[1] = 63;
                  if (trans[2] > 63) trans[2] = 63;

                  *lpdest = palmap2[trans[0]][trans[1]][trans[2]];
               }
               else {
                  /* Fullbright: skin pixel passes through unmodulated. */
                  *lpdest = *lptex;
               }
               *lpz = lzi >> 16;
            }
            lpdest++;
            span_x++;
            lzi = (int)((unsigned)lzi + zstep);
            lpz++;
            lnx += r_nxstepx;
            lny += r_nystepx;
            lnz += r_nzstepx;
            lptex += whole;
            lsfrac += sstep;
            lptex += lsfrac >> 16;
            lsfrac &= 0xFFFF;
            ltfrac += tstep;
            if (ltfrac & 0x10000) {
               lptex += wide;
               ltfrac &= 0xFFFF;
            }
         } while (--lcount);
      }

      pspanpackage++;
   } while (pspanpackage->count != -999999);
}


/* With no dither, which is how it is mostly drawn, neither a pixel's place
 * in the pattern nor the division that finds the row's is wanted */
static INLINE void D_PolysetDrawSpansPlain(spanpackage_t *span, const qboolean holes)
{
   const byte *const lights = (const byte *)acolormap;
   const int whole = a_ststepxwhole, wide = r_affinetridesc.skinwidth;
   const int sstep = a_sstepxfrac, tstep = a_tstepxfrac, lstep = r_lstepx;
   const unsigned zstep = (unsigned)r_zistepx;
   int left = d_aspancount, term = errorterm;

   for (; span->count != -999999; span++)
   {
      int n = left - span->count;

      term += erroradjustup;
      if (term >= 0)
      {
         left += d_countextrastep;
         term -= erroradjustdown;
      }
      else
         left += ubasestep;

      if (n > 0)
      {
         byte *dest      = (byte *)span->pdest;
         const byte *tex = span->ptex;
         int16_t *pz     = span->pz;
         int sfrac = span->sfrac, tfrac = span->tfrac, light = span->light;
         unsigned zi = (unsigned)span->zi;

         do
         {
            const int z = (int)zi >> 16;

            if (z >= *pz && !(holes && *tex == 255))
            {
               *dest = lights[*tex + (light & 0xFF00)];
               *pz   = (int16_t)z;
            }
            dest++;
            pz++;
            zi    += zstep;
            light += lstep;
            sfrac += sstep;
            tfrac += tstep;
            tex   += whole + (sfrac >> 16) + (tfrac & 0x10000 ? wide : 0);
            sfrac &= 0xFFFF;
            tfrac &= 0xFFFF;
         } while (--n);
      }
   }
   d_aspancount = left;
   errorterm    = term;
}

/*
================
D_PolysetDrawSpans8
================
*/
void D_PolysetDrawSpansRGB(spanpackage_t *pspanpackage);

void D_PolysetDrawSpans8(spanpackage_t *pspanpackage)
{
   byte *lpdest;
   byte *lptex;
   int lsfrac, ltfrac;
   int llight;
   int lzi;
   int16_t *lpz;

   /* Pull the dither table once per draw call.  When r_lightdither
    * is off, dtab points at the all-zero matrix and the per-pixel
    * lookup folds out to a no-op addition. */
   const int (*dtab)[4] = (r_lightdither.value != 0.0f) ? dither_bayer4 : dither_zero4;
   /* (a pixel that is written might be any of these, for all the compiler
    * knows, and it would read them again for each) */
   const byte *const lights = (const byte *)acolormap;
   const int whole = a_ststepxwhole;
   const int sstep = a_sstepxfrac;
   const int tstep = a_tstepxfrac;
   const unsigned zstep = (unsigned)r_zistepx;
   const int lstep = r_lstepx;
   const int wide  = r_affinetridesc.skinwidth;

   if (r_lightdither.value == 0.0f)
   {
      D_PolysetDrawSpansPlain(pspanpackage, false);
      return;
   }

   do
   {
      int lcount = d_aspancount - pspanpackage->count;

      errorterm += erroradjustup;
      if (errorterm >= 0)
      {
         d_aspancount += d_countextrastep;
         errorterm -= erroradjustdown;
      }
      else
         d_aspancount += ubasestep;

      if (lcount > 0)
      {
         /* Compute the span's screen-space (x, y) once, then walk
          * x along with lpdest in the inner loop.  The framebuffer
          * is a flat byte array of size screenwidth * screenheight,
          * so y = offset / screenwidth and the span's starting x
          * is the remainder. */
         const int span_offset = (int)((byte*)pspanpackage->pdest - (byte*)d_viewbuffer);
         const int span_y      = span_offset / screenwidth;
         int       span_x      = span_offset - span_y * screenwidth;
         const int *drow       = dtab[span_y & 3];

         lpdest = (byte*)pspanpackage->pdest;
         lptex = pspanpackage->ptex;
         lpz = pspanpackage->pz;
         lsfrac = pspanpackage->sfrac;
         ltfrac = pspanpackage->tfrac;
         llight = pspanpackage->light;
         lzi = pspanpackage->zi;

         do
         {
            if ((lzi >> 16) >= *lpz) {
               int dlight = llight + drow[span_x & 3];
               *lpdest = lights[*lptex + (dlight & 0xFF00)];
               *lpz = lzi >> 16;
            }
            lpdest++;
            span_x++;
            lzi = (int)((unsigned)lzi + zstep);
            lpz++;
            llight += lstep;
            lptex += whole;
            lsfrac += sstep;
            lptex += lsfrac >> 16;
            lsfrac &= 0xFFFF;
            ltfrac += tstep;
            if (ltfrac & 0x10000) {
               lptex += wide;
               ltfrac &= 0xFFFF;
            }
         } while (--lcount);
      }

      pspanpackage++;
   } while (pspanpackage->count != -999999);
}

/* Hexen II's: texel 0 is a hole, and others may shine through */
static void D_PolysetDrawSpansOver(spanpackage_t *pspanpackage)
{
   const int mode = d_polyset_holes;

   do
   {
      int lcount = d_aspancount - pspanpackage->count;

      errorterm += erroradjustup;
      if (errorterm >= 0)
      {
         d_aspancount += d_countextrastep;
         errorterm -= erroradjustdown;
      }
      else
         d_aspancount += ubasestep;

      if (lcount > 0)
      {
         byte *lpdest       = (byte*)pspanpackage->pdest;
         const byte *lptex  = pspanpackage->ptex;
         int16_t *lpz       = pspanpackage->pz;
         int lsfrac         = pspanpackage->sfrac;
         int ltfrac         = pspanpackage->tfrac;
         int llight         = pspanpackage->light;
         int lzi            = pspanpackage->zi;

         do
         {
            const unsigned tex = *lptex;
            if (tex && (gpu_walls.on || (lzi >> 16) >= *lpz))
            {
               const unsigned pix = ((const byte *)acolormap)[tex + (llight & 0xFF00)];
               if (gpu_walls.on)
               {
                  const int at = (int)(lpdest - (byte *)d_viewbuffer);
                  GpuPixels_Put(at % screenwidth, at / screenwidth,
                        mode == ALIAS_TINT ? GPU_PIXEL_TINT | GPU_PIXEL_DEPTH | tex
                        : mode == ALIAS_OVER || (mode == ALIAS_ODD && (tex & 1))
                        ? GPU_PIXEL_OVER | GPU_PIXEL_DEPTH | pix : GPU_PIXEL_DRAW | pix,
                        lzi >> 16, 0);
               }
               else if (mode == ALIAS_TINT)
                  *lpdest = r_tinttab[(tex << 8) + *lpdest];
               else if (mode == ALIAS_OVER || (mode == ALIAS_ODD && (tex & 1)))
                  *lpdest = r_overtab[(pix << 8) + *lpdest];
               else
                  *lpdest = (byte)pix;
               if (!gpu_walls.on)
                  *lpz = lzi >> 16;
            }
            lpdest++;
            lzi = (int)((unsigned)lzi + (unsigned)r_zistepx);
            lpz++;
            llight += r_lstepx;
            lptex += a_ststepxwhole;
            lsfrac += a_sstepxfrac;
            lptex += lsfrac >> 16;
            lsfrac &= 0xFFFF;
            ltfrac += a_tstepxfrac;
            if (ltfrac & 0x10000)
            {
               lptex += r_affinetridesc.skinwidth;
               ltfrac &= 0xFFFF;
            }
         } while (--lcount);
      }

      pspanpackage++;
   } while (pspanpackage->count != -999999);
}

/* Half-Life's that are seen through; nothing is hidden by them */
static void D_PolysetDrawSpansMix(spanpackage_t *span)
{
   const int hole = d_polyset_holes == ALIAS_MIX_HOLES ? 255 : -1;
   const int (*dtab)[4] = (r_lightdither.value != 0.0f) ? dither_bayer4 : dither_zero4;

   for (; span->count != -999999; span++)
   {
      int lcount = d_aspancount - span->count;
      const int at      = (int)((byte *)span->pdest - (byte *)d_viewbuffer);
      const int y       = at / screenwidth;
      int x             = at - y * screenwidth;
      byte *lpdest      = (byte *)span->pdest;
      const byte *lptex = span->ptex;
      const int16_t *lpz = span->pz;
      int lsfrac = span->sfrac, ltfrac = span->tfrac, llight = span->light;
      int lzi = span->zi;

      errorterm += erroradjustup;
      if (errorterm >= 0)
      {
         d_aspancount += d_countextrastep;
         errorterm -= erroradjustdown;
      }
      else
         d_aspancount += ubasestep;

      for (; lcount > 0; lcount--, x++, lpdest++, lpz++)
      {
         if (*lptex != hole && (gpu_walls.on || (lzi >> 16) >= *lpz))
         {
            const byte pix = ((const byte *)acolormap)[*lptex
               + ((llight + dtab[y & 3][x & 3]) & 0xFF00)];

            if (gpu_walls.on)
               GpuPixels_Put(x, y, GPU_PIXEL_BLEND | pix, lzi >> 16, d_polyset_over);
            else
               *lpdest = D_MixOver(pix, *lpdest);
         }
         lzi     = (int)((unsigned)lzi + (unsigned)r_zistepx);
         llight += r_lstepx;
         lptex  += a_ststepxwhole;
         lsfrac += a_sstepxfrac;
         lptex  += lsfrac >> 16;
         lsfrac &= 0xFFFF;
         ltfrac += a_tstepxfrac;
         if (ltfrac & 0x10000)
         {
            lptex  += r_affinetridesc.skinwidth;
            ltfrac &= 0xFFFF;
         }
      }
   }
}

/* The same for a skin with holes */
static void D_PolysetDrawSpansHoles(spanpackage_t *pspanpackage)
{
   byte *lpdest;
   byte *lptex;
   int lsfrac, ltfrac;
   int llight;
   int lzi;
   int16_t *lpz;

   const int (*dtab)[4] = (r_lightdither.value != 0.0f) ? dither_bayer4 : dither_zero4;
   /* (a pixel that is written might be any of these, for all the compiler
    * knows, and it would read them again for each) */
   const byte *const lights = (const byte *)acolormap;
   const int whole = a_ststepxwhole;
   const int sstep = a_sstepxfrac;
   const int tstep = a_tstepxfrac;
   const unsigned zstep = (unsigned)r_zistepx;
   const int lstep = r_lstepx;
   const int wide  = r_affinetridesc.skinwidth;

   if (r_lightdither.value == 0.0f)
   {
      D_PolysetDrawSpansPlain(pspanpackage, true);
      return;
   }

   do
   {
      int lcount = d_aspancount - pspanpackage->count;

      errorterm += erroradjustup;
      if (errorterm >= 0)
      {
         d_aspancount += d_countextrastep;
         errorterm -= erroradjustdown;
      }
      else
         d_aspancount += ubasestep;

      if (lcount > 0)
      {
         /* Compute the span's screen-space (x, y) once, then walk
          * x along with lpdest in the inner loop.  The framebuffer
          * is a flat byte array of size screenwidth * screenheight,
          * so y = offset / screenwidth and the span's starting x
          * is the remainder. */
         const int span_offset = (int)((byte*)pspanpackage->pdest - (byte*)d_viewbuffer);
         const int span_y      = span_offset / screenwidth;
         int       span_x      = span_offset - span_y * screenwidth;
         const int *drow       = dtab[span_y & 3];

         lpdest = (byte*)pspanpackage->pdest;
         lptex = pspanpackage->ptex;
         lpz = pspanpackage->pz;
         lsfrac = pspanpackage->sfrac;
         ltfrac = pspanpackage->tfrac;
         llight = pspanpackage->light;
         lzi = pspanpackage->zi;

         do
         {
            if ((lzi >> 16) >= *lpz && *lptex != 255) {
               int dlight = llight + drow[span_x & 3];
               *lpdest = lights[*lptex + (dlight & 0xFF00)];
               *lpz = lzi >> 16;
            }
            lpdest++;
            span_x++;
            lzi = (int)((unsigned)lzi + zstep);
            lpz++;
            llight += lstep;
            lptex += whole;
            lsfrac += sstep;
            lptex += lsfrac >> 16;
            lsfrac &= 0xFFFF;
            ltfrac += tstep;
            if (ltfrac & 0x10000) {
               lptex += wide;
               ltfrac &= 0xFFFF;
            }
         } while (--lcount);
      }

      pspanpackage++;
   } while (pspanpackage->count != -999999);
}

/* leilei - quickly hacked colored lighting on models */
void D_PolysetDrawSpansRGB(spanpackage_t *pspanpackage)
{
   byte *lpdest;
   byte *lptex;
   byte ah;
   unsigned trans[3];
   const byte *pix24;	/* leilei - colored lighting */
   int lsfrac, ltfrac;
   int llight;
   int lzi;
   short *lpz;
   const int (*dtab)[4] = (r_lightdither.value != 0.0f) ? dither_bayer4 : dither_zero4;
   /* (a pixel that is written might be any of these, for all the compiler
    * knows, and it would read them again for each) */
   const byte *const lights = (const byte *)acolormap;
   const int whole = a_ststepxwhole;
   const int sstep = a_sstepxfrac;
   const int tstep = a_tstepxfrac;
   const unsigned zstep = (unsigned)r_zistepx;
   const int lstep = r_lstepx;
   const int wide  = r_affinetridesc.skinwidth;
   const byte *const colors = d_polyset_own ? d_polyset_colors : (const byte *)d_8to24table;
   const int hole  = d_polyset_holes == ALIAS_HOLES ? 255 : 256;	/* (that no texel is) */
   const int tint0 = d_polyset_tint[0], tint1 = d_polyset_tint[1], tint2 = d_polyset_tint[2];

   do
   {
      int lcount = d_aspancount - pspanpackage->count;

      errorterm += erroradjustup;
      if (errorterm >= 0)
      {
         d_aspancount += d_countextrastep;
         errorterm -= erroradjustdown;
      }
      else
         d_aspancount += ubasestep;

      if (lcount > 0)
      {
         const int span_offset = (int)((byte*)pspanpackage->pdest - (byte*)d_viewbuffer);
         const int span_y      = span_offset / screenwidth;
         int       span_x      = span_offset - span_y * screenwidth;
         const int *drow       = dtab[span_y & 3];

         lpdest = (byte*)pspanpackage->pdest;
         lptex = pspanpackage->ptex;
         lpz = pspanpackage->pz;
         lsfrac = pspanpackage->sfrac;
         ltfrac = pspanpackage->tfrac;
         llight = pspanpackage->light;
         lzi = pspanpackage->zi;

         do
         {
            if ((lzi >> 16) >= *lpz && *lptex != hole) {
				/* leilei - gross simple hack. it goes like this */
				/* lpdest = the skin...... */
				/* 	TIMES */
				/* Colored lighting color */
				/*      AND THEN */
				/* colormap is blended on it */
		if (*lptex < host_fullbrights || d_polyset_own)
		{
			int shade;
			int dlight = llight + drow[span_x & 3];

			/* The texel, by the row that leaves colours as they are:
			 * it is a player's own that way. */
			ah = d_polyset_own ? *lptex : lights[*lptex + TINT_ROW];
			pix24 = &colors[ah * 4];

			/* A row of the colormap is (64 - row) / 32 of the texel.
			 * palmap2 wants 0..63 per channel. */
			shade = 64 - (dlight >> 8);
			trans[0] = (pix24[0] * tint0 * shade) >> 15;
			trans[1] = (pix24[1] * tint1 * shade) >> 15;
			trans[2] = (pix24[2] * tint2 * shade) >> 15;

			if (trans[0] > 63) trans[0] = 63;
			if (trans[1] > 63) trans[1] = 63;
			if (trans[2] > 63) trans[2] = 63;

			*lpdest = palmap2[trans[0]][trans[1]][trans[2]];
		}
		else
		{
			/* Fullbright: skin pixel passes through unmodulated. */
			*lpdest = *lptex;
		}
               *lpz = lzi >> 16;
            }
            lpdest++;
            span_x++;
            lzi = (int)((unsigned)lzi + zstep);
            lpz++;
            llight += lstep;
            lptex += whole;
            lsfrac += sstep;
            lptex += lsfrac >> 16;
            lsfrac &= 0xFFFF;
            ltfrac += tstep;
            if (ltfrac & 0x10000) {
               lptex += wide;
               ltfrac &= 0xFFFF;
            }
         } while (--lcount);
      }

      pspanpackage++;
   } while (pspanpackage->count != -999999);
}

/* Whether the GPU fills the triangles that are drawn now */
static qboolean polyset_rows;

/* What it has to know of the model; false: it cannot fill them */
static qboolean D_PolysetLook(void)
{
   static gpu_look_t look;
   gpu_model_t *m = &look.m;
   int i;

   if (!gpu_walls.on || r_affinetridesc.drawtype
         || r_affinetridesc.skinwidth <= 0 || r_affinetridesc.skinheight <= 0)
      return false;
   memset(m, 0, sizeof(*m));
   look.skin     = (const byte *)r_affinetridesc.pskin;
   look.colormap = (const byte *)acolormap;
   look.colors   = d_polyset_own ? d_polyset_colors : NULL;
   m->width      = (unsigned)r_affinetridesc.skinwidth;
   m->size       = m->width * (unsigned)r_affinetridesc.skinheight - 1;
   if (d_polyset_holes >= ALIAS_HOLEY)
   {
      static const unsigned how[] = { 0, GPU_MODEL_VEIL | GPU_MODEL_ODD, GPU_MODEL_VEIL,
         GPU_MODEL_VEIL | GPU_MODEL_TINT, GPU_MODEL_MIX, GPU_MODEL_MIX | GPU_MODEL_HOLES };

      look.colors = NULL;
      m->flags    = how[d_polyset_holes - ALIAS_HOLEY];
      if (d_polyset_holes < ALIAS_MIX)
         m->flags |= GPU_MODEL_HOLES | GPU_MODEL_FIRST;
      else
      {
         m->over = (unsigned)d_polyset_over;
         if (r_lightdither.value != 0.0f)
            m->flags |= GPU_MODEL_DITHER;
      }
      m->flags |= gpu_walls.motion;
      return GpuRows_Model(&look);
   }
   if (r_lightdither.value != 0.0f)
      m->flags |= GPU_MODEL_DITHER;
   if (d_polyset_holes == ALIAS_HOLES)
      m->flags |= GPU_MODEL_HOLES;
   if (D_PolysetTinted())
   {
      m->flags |= GPU_MODEL_RGB | (d_polyset_own ? GPU_MODEL_OWN : 0);
      m->fullbrights = (unsigned)host_fullbrights;
      for (i = 0; i < 3; i++)
         m->color[i] = (unsigned)d_polyset_tint[i];
   }
   if (d_polyset_holes == ALIAS_SOLID && r_phongshading.value)
   {
      m->flags  |= GPU_MODEL_PHONG;
      m->ambient = qmax(r_ambientlight, LIGHT_LEAST);
      m->shade   = r_shadelight;
      VectorCopy(r_plightvec, m->light);
      if (r_phongshading.value >= 2.0f)
      {
         if (specular_lut_exponent != PHONG_SPECULAR_EXPONENT)
            D_BuildSpecularLUT(PHONG_SPECULAR_EXPONENT);
         m->flags |= GPU_MODEL_SHINE;
         VectorCopy(r_phalfvec, m->half);
         look.specular = specular_lut;
      }
   }
   m->flags |= gpu_walls.motion;
   return GpuRows_Model(&look);
}

/* The rows that D_PolysetDrawSpans* would draw, from @v down */
static void D_PolysetHandRows(const spanpackage_t *span, int v)
{
   for (; span->count != -999999; span++, v++)
   {
      int count = d_aspancount - span->count;
      int u     = (int)((byte *)span->pdest - (byte *)d_viewbuffer) - v * screenwidth;
      int texel = (int)(span->ptex - (byte *)r_affinetridesc.pskin);
      int sfrac = span->sfrac, tfrac = span->tfrac, light = span->light;
      unsigned zi = (unsigned)span->zi;
      float normal[3];

      errorterm += erroradjustup;
      if (errorterm >= 0)
      {
         d_aspancount += d_countextrastep;
         errorterm -= erroradjustdown;
      }
      else
         d_aspancount += ubasestep;

      normal[0] = span->nx;
      normal[1] = span->ny;
      normal[2] = span->nz;
      while (count > 0)
      {
         const int n = count > GPU_ROW_PIECE ? GPU_ROW_PIECE : count;
         gpu_row_t *row = GpuRows_Next(u, v, n);
         int i;

         row->texel = texel;
         row->frac  = (unsigned)sfrac | (unsigned)tfrac << 16;
         row->light = light;
         row->zi    = (int)zi;
         VectorCopy(normal, row->normal);
         count -= n;
         if (!count)
            break;
         u     += n;
         zi    += (unsigned)n * (unsigned)r_zistepx;
         light += n * r_lstepx;
         sfrac += n * a_sstepxfrac;
         tfrac += n * a_tstepxfrac;
         texel += n * a_ststepxwhole + (sfrac >> 16)
            + (tfrac >> 16) * r_affinetridesc.skinwidth;
         sfrac &= 0xFFFF;
         tfrac &= 0xFFFF;
         if (r_phongshading.value)
            for (i = 0; i < n; i++)
            {
               normal[0] += r_nxstepx;
               normal[1] += r_nystepx;
               normal[2] += r_nzstepx;
            }
      }
   }
}

static void D_PolysetFill(spanpackage_t *spans)
{
   if (d_polyset_holes >= ALIAS_MIX)
      D_PolysetDrawSpansMix(spans);
   else if (d_polyset_holes >= ALIAS_HOLEY)
      D_PolysetDrawSpansOver(spans);
   else if (d_polyset_holes)
   {
      if (D_PolysetTinted())
         D_PolysetDrawSpansRGB(spans);
      else if (d_polyset_holes == ALIAS_HOLES)
         D_PolysetDrawSpansHoles(spans);
      else
         D_PolysetDrawSpans8(spans);
   }
   else if (r_phongshading.value && D_PolysetTinted())
      D_PolysetDrawSpansPhongRGB(spans);
   else if (r_phongshading.value)
      D_PolysetDrawSpansPhong8(spans);
   else if (D_PolysetTinted())
      D_PolysetDrawSpansRGB(spans);
   else
      D_PolysetDrawSpans8(spans);
}

/* An edge's pixels may be as much as one outside the triangle, and the texels
 * that they step to off the skin; and the light, whose steps are rounded up,
 * comes past the last of its table's rows.  They have the skin's first or last
 * texel then, and the last row, as cs_models.comp has it.  No loop is to look
 * for that by the pixel: only the triangles by a rim are looked at, and only
 * the rows of theirs that do go off it are filled in pieces. */
static qboolean polyset_rim;
static int polyset_dim, polyset_bright;	/* what the light may be */

static qboolean D_PolysetByRim(void)
{
   const int wide  = r_affinetridesc.skinwidth;
   const int spare = (abs(r_tstepx >> 16) + 2) + (abs(r_sstepx >> 16) + 2) / wide;
   const int low   = qmin(qmin(r_p0[3], r_p1[3]), r_p2[3]) >> 16;
   const int high  = qmax(qmax(r_p0[3], r_p1[3]), r_p2[3]) >> 16;
   const int left  = qmin(qmin(r_p0[0], r_p1[0]), r_p2[0]);
   const int right = qmax(qmax(r_p0[0], r_p1[0]), r_p2[0]);
   const int above = qmin(qmin(r_p0[1], r_p1[1]), r_p2[1]);
   const int below = qmax(qmax(r_p0[1], r_p1[1]), r_p2[1]);
   const int more  = abs(r_lstepx) + right - left + 2 * (below - above) + 2;

   polyset_bright = r_lightdither.value != 0.0f ? LIGHT_LEAST : 0;
   polyset_dim    = r_lightdither.value != 0.0f ? LIGHT_MOST : VID_GRADES * 256 - 1;
   return low - spare < 1 || high + spare > r_affinetridesc.skinheight - 2
      || qmin(qmin(r_p0[4], r_p1[4]), r_p2[4]) - more < polyset_bright
      || qmax(qmax(r_p0[4], r_p1[4]), r_p2[4]) + more > polyset_dim;
}

static qboolean D_PolysetGoesOff(const spanpackage_t *span, const byte *skin, int size)
{
   int left = d_aspancount, term = errorterm;

   for (; span->count != -999999; span++)
   {
      const int n = left - span->count - 1;

      term += erroradjustup;
      if (term >= 0)
      {
         left += d_countextrastep;
         term -= erroradjustdown;
      }
      else
         left += ubasestep;
      if (n >= 0)
      {
         const int at = (int)(span->ptex - skin);
         const int s  = n * (r_sstepx >> 16) + ((span->sfrac + n * a_sstepxfrac) >> 16);
         const int t  = (n * (r_tstepx >> 16) + ((span->tfrac + n * a_tstepxfrac) >> 16))
            * r_affinetridesc.skinwidth;
         const int l  = span->light + n * r_lstepx;

         if (at + qmin(s, 0) + qmin(t, 0) < 0 || at + qmax(s, 0) + qmax(t, 0) > size
               || qmin(span->light, l) < polyset_bright || qmax(span->light, l) > polyset_dim)
            return true;
      }
   }
   return false;
}

enum { POLYSET_PIECES = 64 };
static spanpackage_t polyset_pieces[POLYSET_PIECES + 1];

/* Each has its own length; of those whose light is held it is the same */
static void D_PolysetFillPieces(int num, qboolean held, void (*fill)(spanpackage_t *spans))
{
   const int step = r_lstepx;

   if (!num)
      return;
   polyset_pieces[num].count = -999999;
   d_aspancount = 0;
   errorterm    = -1;
   if (held)
      r_lstepx = 0;
   fill(polyset_pieces);
   r_lstepx = step;
}

static void D_PolysetFillHeld(const spanpackage_t *span, const byte *skin, int size,
      void (*fill)(spanpackage_t *spans))
{
   const int up = erroradjustup, base = ubasestep;
   int left = d_aspancount, term = errorterm, num = 0;
   qboolean allheld = false;

   erroradjustup = ubasestep = 0;
   for (; span->count != -999999; span++)
   {
      spanpackage_t now = *span;
      int at = (int)(span->ptex - skin), light = span->light;
      int n = left - span->count, was = 0;
      qboolean begin = true;

      term += up;
      if (term >= 0)
      {
         left += d_countextrastep;
         term -= erroradjustdown;
      }
      else
         left += base;

      for (; n > 0; n--)
      {
         const qboolean off = at < 0 || at > size;

         now.light = qclamp(light, LIGHT_LEAST, LIGHT_MOST);
         if (begin || off || (now.light != light) != allheld || (allheld && now.light != was))
         {
            if (num == POLYSET_PIECES || (now.light != light) != allheld)
            {
               D_PolysetFillPieces(num, allheld, fill);
               num = 0;
            }
            allheld   = now.light != light;
            now.ptex  = (byte *)skin + (at < 0 ? 0 : at > size ? size : at);
            now.count = 0;
            polyset_pieces[num++] = now;
         }
         polyset_pieces[num - 1].count--;
         begin = off;
         was   = now.light;

         now.pdest  = (byte *)now.pdest + 1;
         now.pz++;
         now.zi     = (int)((unsigned)now.zi + (unsigned)r_zistepx);
         light     += r_lstepx;
         now.sfrac += a_sstepxfrac;
         now.tfrac += a_tstepxfrac;
         at += a_ststepxwhole + (now.sfrac >> 16)
            + (now.tfrac >> 16) * r_affinetridesc.skinwidth;
         now.sfrac &= 0xFFFF;
         now.tfrac &= 0xFFFF;
         if (r_phongshading.value)
         {
            now.nx += r_nxstepx;
            now.ny += r_nystepx;
            now.nz += r_nzstepx;
         }
      }
   }
   D_PolysetFillPieces(num, allheld, fill);
   d_aspancount  = left;
   errorterm     = term;
   erroradjustup = up;
   ubasestep     = base;
}

static void D_PolysetDrawSpans(spanpackage_t *spans, int v)
{
   const byte *skin = (const byte *)r_affinetridesc.pskin;
   const int size   = r_affinetridesc.skinwidth * r_affinetridesc.skinheight - 1;

   if (polyset_rows)
      D_PolysetHandRows(spans, v);
   else if (polyset_rim && D_PolysetGoesOff(spans, skin, size))
      D_PolysetFillHeld(spans, skin, size, D_PolysetFill);
   else
      D_PolysetFill(spans);
}

/* A triangle's steps are handed over, where there is room for all of it */
static void D_PolysetHandTriangle(void)
{
   const int *a = r_p0, *b = r_p1, *c = r_p2;
   const int high = qmax(qmax(a[1], b[1]), c[1]) - qmin(qmin(a[1], b[1]), c[1]);
   const int wide = qmax(qmax(a[0], b[0]), c[0]) - qmin(qmin(a[0], b[0]), c[0]);
   gpu_tri_t t;

   t.zi_step        = r_zistepx;
   t.light_step     = r_lstepx;
   t.texel_step     = a_ststepxwhole;
   t.frac_step      = (unsigned)a_sstepxfrac | (unsigned)a_tstepxfrac << 16;
   t.normal_step[0] = r_nxstepx;
   t.normal_step[1] = r_nystepx;
   t.normal_step[2] = r_nzstepx;
   t.model          = 0;
   memcpy(t.way, polyset_way, sizeof(t.way));
   if (GpuRows_Tri((high + 1) * (wide / GPU_ROW_PIECE + 2), &t))
      return;
   polyset_rows = false;
   D_PolysetPixels();
}

/* An upscaler has the view moved by a part of a pixel in each frame, and what
 * goes by whole pixels alone shakes.  For that one the triangles are filled
 * from where their corners really are: a pixel is theirs whose middle they
 * have, and has what the plane through the corners says there. */
static double fine_x[3], fine_y[3];

static qboolean D_PolysetFront(const finalvert_t *const at[3])
{
   int i;

   for (i = 0; i < 3; i++)
   {
      fine_x[i] = at[i]->v[0] + FINE_X(at[i]->fine);
      fine_y[i] = at[i]->v[1] + FINE_Y(at[i]->fine);
   }
   return (fine_y[0] - fine_y[1]) * (fine_x[0] - fine_x[2])
      - (fine_x[0] - fine_x[1]) * (fine_y[0] - fine_y[2]) < 0.0;
}

static int D_FineInt(double v)
{
   return v < -2147483000.0 ? -2147483000 : v > 2147483000.0 ? 2147483000 : (int)v;
}

/* False: there is no room for it */
static qboolean D_PolysetFine(void)
{
   const int *const p[3]   = { r_p0, r_p1, r_p2 };
   const float *const n[3] = { r_n0, r_n1, r_n2 };
   const double ax = fine_x[1] - fine_x[0], ay = fine_y[1] - fine_y[0];
   const double bx = fine_x[2] - fine_x[0], by = fine_y[2] - fine_y[0];
   const double over = 1.0 / (ax * by - ay * bx);
   const int wide  = r_affinetridesc.skinwidth;
   const int phong = r_phongshading.value != 0.0f;
   const int first = qmax((int)ceil(qmin(qmin(fine_y[0], fine_y[1]), fine_y[2])),
         r_refdef.aliasvrect.y);
   const int last  = qmin((int)ceil(qmax(qmax(fine_y[0], fine_y[1]), fine_y[2])),
         r_refdef.aliasvrectbottom);
   const double left  = qmin(qmin(fine_x[0], fine_x[1]), fine_x[2]);
   const double right = qmax(qmax(fine_x[0], fine_x[1]), fine_x[2]);
   double by_x[7], by_y[7];      /* s, t, light, 1/z and the normal */
   double most[2];
   int step[4], i, y;
   gpu_tri_t t;

   if (first >= last || ceil(left) >= ceil(right))
      return true;
   most[0] = wide * 65536.0 - 1.0;
   most[1] = r_affinetridesc.skinheight * 65536.0 - 1.0;
   for (i = 0; i < 4 + 3 * phong; i++)
   {
      const double a = i < 4 ? (double)p[1][2 + i] - p[0][2 + i] : n[1][i - 4] - n[0][i - 4];
      const double b = i < 4 ? (double)p[2][2 + i] - p[0][2 + i] : n[2][i - 4] - n[0][i - 4];

      by_x[i] = (a * by - b * ay) * over;
      by_y[i] = (b * ax - a * bx) * over;
      if (i < 4)
         step[i] = D_FineInt(by_x[i]);
   }
   memset(&t, 0, sizeof(t));
   t.zi_step    = step[3];
   t.light_step = step[2];
   t.texel_step = wide * (step[1] >> 16) + (step[0] >> 16);
   t.frac_step  = (unsigned)(step[0] & 0xFFFF) | (unsigned)(step[1] & 0xFFFF) << 16;
   for (i = 0; i < 3 && phong; i++)
      t.normal_step[i] = (float)by_x[4 + i];
   memcpy(t.way, polyset_way, sizeof(t.way));
   if (!GpuRows_Tri((last - first) * ((int)(right - left) / GPU_ROW_PIECE + 2), &t))
   {
      polyset_rows = false;
      D_PolysetPixels();
      return false;
   }

   for (y = first; y < last; y++)
   {
      double from = 1e9, to = -1e9;
      int u, end;

      for (i = 0; i < 3; i++)
      {
         /* (the same for both of the triangles that an edge is of) */
         const int j    = (i + 1) % 3;
         const int high = fine_y[i] < fine_y[j] ? i : j, low = i + j - high;
         double x;

         if (fine_y[high] > y || fine_y[low] <= y)
            continue;
         x    = fine_x[high] + (y - fine_y[high]) * (fine_x[low] - fine_x[high])
              / (fine_y[low] - fine_y[high]);
         from = qmin(from, x);
         to   = qmax(to, x);
      }
      if (from > to)
         continue;
      u   = qmax((int)ceil(from), r_refdef.aliasvrect.x);
      end = qmin((int)ceil(to), r_refdef.aliasvrectright);
      for (; u < end; u += GPU_ROW_PIECE)
      {
         const int count = qmin(end - u, GPU_ROW_PIECE);
         gpu_row_t *row  = GpuRows_Next(u, y, count);
         const double dx = u - fine_x[0], dy = y - fine_y[0];
         int at[2];

         for (i = 0; i < 2; i++)
         {
            /* (never off the skin, by what the steps leave out neither) */
            const double by_last = (double)step[i] * (count - 1);
            double v = p[0][2 + i] + by_x[i] * dx + by_y[i] * dy;

            v     = qmin(v, most[i] - qmax(by_last, 0.0));
            v     = qmax(v, -qmin(by_last, 0.0));
            at[i] = (int)qclamp(v, 0.0, most[i]);
         }
         row->texel = (at[1] >> 16) * wide + (at[0] >> 16);
         row->frac  = (unsigned)(at[0] & 0xFFFF) | (unsigned)(at[1] & 0xFFFF) << 16;
         row->light = D_FineInt(p[0][4] + by_x[2] * dx + by_y[2] * dy + 0.5);
         row->zi    = D_FineInt(p[0][5] + by_x[3] * dx + by_y[3] * dy);
         for (i = 0; i < 3; i++)
            row->normal[i] = phong ? (float)(n[0][i] + by_x[4 + i] * dx + by_y[4 + i] * dy) : 0.0f;
      }
   }
   return true;
}

/* One of them drawn here after all */
void D_PolysetRow(const gpu_row_t *row, const gpu_tri_t *tri, const gpu_look_t *look)
{
   static spanpackage_t span[2];
   const gpu_model_t *m = &look->m;
   const int own = d_polyset_own, width = r_affinetridesc.skinwidth;
   const int holes = d_polyset_holes;
   const byte *const colors = d_polyset_colors;
   const int zi = r_zistepx, light = r_lstepx, whole = a_ststepxwhole;
   const int s = a_sstepxfrac, t = a_tstepxfrac, count = d_aspancount;
   const int extra = d_countextrastep, base = ubasestep;
   const int term = errorterm, up = erroradjustup, down = erroradjustdown;
   const int ambient = r_ambientlight;
   const float shade = r_shadelight;
   const int at = (int)(row->at >> 16) * screenwidth + (int)(row->at & 0xffff);
   void *const lights = acolormap;
   int color[3];
   vec3_t vec, half, n;
   void (*fill)(spanpackage_t *spans);
   int i;

   VectorCopy(d_polyset_tint, color);
   VectorCopy(r_plightvec, vec);
   VectorCopy(r_phalfvec, half);
   n[0] = r_nxstepx;
   n[1] = r_nystepx;
   n[2] = r_nzstepx;

   d_polyset_own             = (m->flags & GPU_MODEL_OWN) != 0;
   r_affinetridesc.skinwidth = (int)m->width;
   acolormap      = (void *)look->colormap;
   r_zistepx      = tri->zi_step;
   r_lstepx       = tri->light_step;
   a_ststepxwhole = tri->texel_step;
   a_sstepxfrac   = (int)(tri->frac_step & 0xffff);
   a_tstepxfrac   = (int)(tri->frac_step >> 16);
   r_nxstepx      = tri->normal_step[0];
   r_nystepx      = tri->normal_step[1];
   r_nzstepx      = tri->normal_step[2];
   r_ambientlight = m->ambient;
   r_shadelight   = m->shade;
   for (i = 0; i < 3; i++)
      d_polyset_tint[i] = (int)m->color[i];
   VectorCopy(m->light, r_plightvec);
   VectorCopy(m->half, r_phalfvec);

   span[0].pdest = (byte *)d_viewbuffer + at;
   span[0].pz    = d_pzbuffer + at;
   span[0].count = 0;
   span[0].ptex  = (byte *)look->skin + row->texel;
   span[0].sfrac = (int)(row->frac & 0xffff);
   span[0].tfrac = (int)(row->frac >> 16);
   span[0].light = row->light;
   span[0].zi    = row->zi;
   span[0].nx    = row->normal[0];
   span[0].ny    = row->normal[1];
   span[0].nz    = row->normal[2];
   span[1].count = -999999;
   d_aspancount  = (int)(row->length & 255);
   errorterm     = -1;
   erroradjustup = ubasestep = 0;

   d_polyset_colors = look->colors;
   d_polyset_holes = (m->flags & GPU_MODEL_HOLES) ? ALIAS_HOLES : ALIAS_SOLID;
   if (m->flags & GPU_MODEL_MIX)
   {
      D_MixTables(&gpu_walls.over[m->over]);
      d_polyset_holes = d_polyset_holes == ALIAS_HOLES ? ALIAS_MIX_HOLES : ALIAS_MIX;
      fill = D_PolysetDrawSpansMix;
   }
   else if (m->flags & GPU_MODEL_FIRST)
   {
      d_polyset_holes = !(m->flags & GPU_MODEL_VEIL) ? ALIAS_HOLEY
         : (m->flags & GPU_MODEL_ODD) ? ALIAS_ODD
         : (m->flags & GPU_MODEL_TINT) ? ALIAS_TINT : ALIAS_OVER;
      fill = D_PolysetDrawSpansOver;
   }
   else if ((m->flags & GPU_MODEL_HOLES) && !(m->flags & GPU_MODEL_RGB))
      fill = D_PolysetDrawSpansHoles;
   else if ((m->flags & GPU_MODEL_PHONG) && (m->flags & GPU_MODEL_RGB))
      fill = D_PolysetDrawSpansPhongRGB;
   else if (m->flags & GPU_MODEL_PHONG)
      fill = D_PolysetDrawSpansPhong8;
   else if (m->flags & GPU_MODEL_RGB)
      fill = D_PolysetDrawSpansRGB;
   else
      fill = D_PolysetDrawSpans8;
   D_PolysetFillHeld(span, look->skin, (int)m->size, fill);

   d_polyset_own             = own;
   d_polyset_holes           = holes;
   d_polyset_colors          = colors;
   r_affinetridesc.skinwidth = width;
   acolormap      = lights;
   r_zistepx      = zi;
   r_lstepx       = light;
   a_ststepxwhole = whole;
   a_sstepxfrac   = s;
   a_tstepxfrac   = t;
   r_nxstepx      = n[0];
   r_nystepx      = n[1];
   r_nzstepx      = n[2];
   r_ambientlight = ambient;
   r_shadelight   = shade;
   VectorCopy(color, d_polyset_tint);
   VectorCopy(vec, r_plightvec);
   VectorCopy(half, r_phalfvec);
   d_aspancount     = count;
   d_countextrastep = extra;
   ubasestep        = base;
   errorterm        = term;
   erroradjustup    = up;
   erroradjustdown  = down;
}

/*
================
D_RasterizeAliasPolySmooth
================
*/


void D_RasterizeAliasPolySmooth(void)
{
   int working_lstepx, originalcount;

   int *plefttop = pedgetable->pleftedgevert0;
   int *prighttop = pedgetable->prightedgevert0;

   int *pleftbottom = pedgetable->pleftedgevert1;
   int *prightbottom = pedgetable->prightedgevert1;

   const int firstrow = plefttop[1];
   int initialleftheight = pleftbottom[1] - plefttop[1];
   int initialrightheight = prightbottom[1] - prighttop[1];

   /**/
   /* set the s, t, and light gradients, which are consistent across the triangle */
   /* because being a triangle, things are affine */
      D_PolysetCalcGradients(r_affinetridesc.skinwidth);
   if (polyset_rows)
      D_PolysetHandTriangle();
   polyset_rim = !polyset_rows && D_PolysetByRim();

   /**/
   /* rasterize the polygon */
   /**/

   /**/
   /* scan out the top (and possibly only) part of the left edge */
   /**/
   D_PolysetSetUpForLineScan(plefttop[0], plefttop[1],
         pleftbottom[0], pleftbottom[1]);

   d_pedgespanpackage = a_spans;

   ystart = plefttop[1];
   d_aspancount = plefttop[0] - prighttop[0];

   d_ptex = (byte *)r_affinetridesc.pskin + (plefttop[2] >> 16) +
      (plefttop[3] >> 16) * r_affinetridesc.skinwidth;
   d_sfrac = plefttop[2] & 0xFFFF;
   d_tfrac = plefttop[3] & 0xFFFF;
   d_pzbasestep = d_zwidth + ubasestep;
   d_pzextrastep = d_pzbasestep + 1;
   d_light = plefttop[4];
   d_zi = plefttop[5];

   d_pdestbasestep = screenwidth + ubasestep;
   d_pdestextrastep = d_pdestbasestep + 1;
   d_pdest = (byte *)d_viewbuffer + ystart * screenwidth + plefttop[0];
   d_pz = d_pzbuffer + ystart * d_zwidth + plefttop[0];

   /* TODO: can reuse partial expressions here */

   /*
    * for negative steps in x along left edge, bias toward overflow rather
    * than underflow (sort of turning the floor () we did in the gradient
    * calcs into ceil (), but plus a little bit)
    */
   if (ubasestep < 0)
      working_lstepx = r_lstepx - 1;
   else
      working_lstepx = r_lstepx;

   d_countextrastep = ubasestep + 1;
   d_ptexbasestep = ((r_sstepy + r_sstepx * ubasestep) >> 16) +
      ((r_tstepy + r_tstepx * ubasestep) >> 16) * r_affinetridesc.skinwidth;
   d_sfracbasestep = (r_sstepy + r_sstepx * ubasestep) & 0xFFFF;
   d_tfracbasestep = (r_tstepy + r_tstepx * ubasestep) & 0xFFFF;
   d_lightbasestep = r_lstepy + working_lstepx * ubasestep;
   d_zibasestep = (int)((unsigned)r_zistepy + (unsigned)r_zistepx * (unsigned)ubasestep);

   d_ptexextrastep = ((r_sstepy + r_sstepx * d_countextrastep) >> 16) +
      ((r_tstepy + r_tstepx * d_countextrastep) >> 16) *
      r_affinetridesc.skinwidth;
   d_sfracextrastep = (r_sstepy + r_sstepx * d_countextrastep) & 0xFFFF;
   d_tfracextrastep = (r_tstepy + r_tstepx * d_countextrastep) & 0xFFFF;
   d_lightextrastep = d_lightbasestep + working_lstepx;
   d_ziextrastep = (int)((unsigned)d_zibasestep + (unsigned)r_zistepx);

   if (r_phongshading.value) {
      /* Seed the normal interpolant at the start of the left edge.
       * plefttop is one of r_p0/p1/p2 depending on edgetable; the
       * companion normal is whichever of r_n0/n1/n2 matches the same
       * vertex.  Pick by pointer identity. No integer-rounding bias
       * (unlike the integer light's working_lstepx). */
      const float *seed_n = (plefttop == r_p0) ? r_n0
                          : (plefttop == r_p1) ? r_n1 : r_n2;
      d_nx = seed_n[0];
      d_ny = seed_n[1];
      d_nz = seed_n[2];

      d_nxbasestep = r_nxstepy + r_nxstepx * ubasestep;
      d_nybasestep = r_nystepy + r_nystepx * ubasestep;
      d_nzbasestep = r_nzstepy + r_nzstepx * ubasestep;

      d_nxextrastep = d_nxbasestep + r_nxstepx;
      d_nyextrastep = d_nybasestep + r_nystepx;
      d_nzextrastep = d_nzbasestep + r_nzstepx;
   }

   D_PolysetScanLeftEdge(initialleftheight);

   /**/
   /* scan out the bottom part of the left edge, if it exists */
   /**/
   if (pedgetable->numleftedges == 2) {
      int height;

      plefttop = pleftbottom;
      pleftbottom = pedgetable->pleftedgevert2;

      D_PolysetSetUpForLineScan(plefttop[0], plefttop[1],
            pleftbottom[0], pleftbottom[1]);

      height = pleftbottom[1] - plefttop[1];

      /* TODO: make this a function; modularize this function in general */

      ystart = plefttop[1];
      d_aspancount = plefttop[0] - prighttop[0];
      d_ptex = (byte *)r_affinetridesc.pskin + (plefttop[2] >> 16) +
         (plefttop[3] >> 16) * r_affinetridesc.skinwidth;
      d_sfrac = 0;
      d_tfrac = 0;
      d_light = plefttop[4];
      d_zi = plefttop[5];

      d_pdestbasestep = screenwidth + ubasestep;
      d_pdestextrastep = d_pdestbasestep + 1;
      d_pdest = (byte *)d_viewbuffer + ystart * screenwidth + plefttop[0];
      d_pzbasestep = d_zwidth + ubasestep;
      d_pzextrastep = d_pzbasestep + 1;
      d_pz = d_pzbuffer + ystart * d_zwidth + plefttop[0];

      if (ubasestep < 0)
         working_lstepx = r_lstepx - 1;
      else
         working_lstepx = r_lstepx;

      d_countextrastep = ubasestep + 1;
      d_ptexbasestep = ((r_sstepy + r_sstepx * ubasestep) >> 16) +
         ((r_tstepy + r_tstepx * ubasestep) >> 16) *
         r_affinetridesc.skinwidth;
      d_sfracbasestep = (r_sstepy + r_sstepx * ubasestep) & 0xFFFF;
      d_tfracbasestep = (r_tstepy + r_tstepx * ubasestep) & 0xFFFF;
      d_lightbasestep = r_lstepy + working_lstepx * ubasestep;
      d_zibasestep = (int)((unsigned)r_zistepy + (unsigned)r_zistepx * (unsigned)ubasestep);

      d_ptexextrastep = ((r_sstepy + r_sstepx * d_countextrastep) >> 16) +
         ((r_tstepy + r_tstepx * d_countextrastep) >> 16) *
         r_affinetridesc.skinwidth;
      d_sfracextrastep = (r_sstepy + r_sstepx * d_countextrastep) & 0xFFFF;
      d_tfracextrastep = (r_tstepy + r_tstepx * d_countextrastep) & 0xFFFF;
      d_lightextrastep = d_lightbasestep + working_lstepx;
      d_ziextrastep = (int)((unsigned)d_zibasestep + (unsigned)r_zistepx);

      if (r_phongshading.value) {
         /* Reseed the normal at the apex of the bottom-edge segment.
          * Same pointer-identity trick as the top edge. */
         const float *seed_n = (plefttop == r_p0) ? r_n0
                             : (plefttop == r_p1) ? r_n1 : r_n2;
         d_nx = seed_n[0];
         d_ny = seed_n[1];
         d_nz = seed_n[2];

         d_nxbasestep = r_nxstepy + r_nxstepx * ubasestep;
         d_nybasestep = r_nystepy + r_nystepx * ubasestep;
         d_nzbasestep = r_nzstepy + r_nzstepx * ubasestep;

         d_nxextrastep = d_nxbasestep + r_nxstepx;
         d_nyextrastep = d_nybasestep + r_nystepx;
         d_nzextrastep = d_nzbasestep + r_nzstepx;
      }

      D_PolysetScanLeftEdge(height);
   }
   /* scan out the top (and possibly only) part of the right edge, updating the */
   /* count field */
   d_pedgespanpackage = a_spans;

   D_PolysetSetUpForLineScan(prighttop[0], prighttop[1],
         prightbottom[0], prightbottom[1]);
   d_aspancount = 0;
   d_countextrastep = ubasestep + 1;
   originalcount = a_spans[initialrightheight].count;
   a_spans[initialrightheight].count = -999999;	/* mark end of the spanpackages */

   D_PolysetDrawSpans(a_spans, firstrow);

   /* scan out the bottom part of the right edge, if it exists */
   if (pedgetable->numrightedges == 2) {
      int height;
      spanpackage_t *pstart;

      pstart = a_spans + initialrightheight;
      pstart->count = originalcount;

      d_aspancount = prightbottom[0] - prighttop[0];

      prighttop = prightbottom;
      prightbottom = pedgetable->prightedgevert2;

      height = prightbottom[1] - prighttop[1];

      D_PolysetSetUpForLineScan(prighttop[0], prighttop[1],
            prightbottom[0], prightbottom[1]);

      d_countextrastep = ubasestep + 1;
      a_spans[initialrightheight + height].count = -999999;
      /* mark end of the spanpackages */

      D_PolysetDrawSpans(pstart, firstrow + initialrightheight);
   }
}


/*
================
D_PolysetSetEdgeTable
================
*/
void D_PolysetSetEdgeTable(void)
{
   int edgetableindex = 0;		/* assume the vertices are already in */
   /*  top to bottom order */

   /* determine which edges are right & left, and the order in which */
   /* to rasterize them */
   if (r_p0[1] >= r_p1[1]) {
      if (r_p0[1] == r_p1[1]) {
         if (r_p0[1] < r_p2[1])
            pedgetable = &edgetables[2];
         else
            pedgetable = &edgetables[5];

         return;
      } else {
         edgetableindex = 1;
      }
   }

   if (r_p0[1] == r_p2[1]) {
      if (edgetableindex)
         pedgetable = &edgetables[8];
      else
         pedgetable = &edgetables[9];

      return;
   } else if (r_p1[1] == r_p2[1]) {
      if (edgetableindex)
         pedgetable = &edgetables[10];
      else
         pedgetable = &edgetables[11];

      return;
   }

   if (r_p0[1] > r_p2[1])
      edgetableindex += 2;

   if (r_p1[1] > r_p2[1])
      edgetableindex += 4;

   pedgetable = &edgetables[edgetableindex];
}


/*
================
D_DrawShadowTriangle

Soft-fill rasterizer for projected alias-model shadows, used by
R_AliasDrawShadow.  Takes three screen-space vertices (x, y) plus
a per-vertex inverse-depth `zi`, and darkens each covered pixel
through the colormap (z-test, no z-write).

The shape is essentially the model's silhouette mashed flat onto
a floor plane, projected along a fixed light direction so the
shadow extends across the floor in world space rather than
collapsing to a line at the entity's feet when viewed edge-on.

Darkening: instead of solid black (palette 0), each shadow pixel
is read back and looked up through the colormap at a high
darkness row.  This produces a darkened version of whatever
texture was already on the floor underneath, so the shadow reads
as "this part of the floor is in shade" rather than as a black
silhouette pasted on top.  The cost is one extra byte read and
one extra colormap lookup per pixel vs. solid fill -- still
well within the budget of the per-entity rasterizer pass.

Z values are interpolated per-scanline and per-pixel across the
span, which is needed because a single shadow triangle can span
both nearby walls and far floor (a corpse near a doorway, etc.):
a per-triangle constant z would let shadow pixels bleed onto
walls that are physically in front of the floor area.  Linear
interpolation in screen space is not perspective-correct, but
the depth ranges within a single triangle are narrow enough that
the error is well below the z-buffer's quantization step.

Not writing z avoids polluting the depth buffer for geometry
drawn later in the frame.

The rasterizer is integer-screen-coord only and clips
conservatively to [0..screenwidth-1] x [0..vid.height-1].  Caller
is responsible for back-face culling and near-plane rejection.
================
*/
void
D_DrawShadowTriangle(const float v0[2], const float v1[2], const float v2[2],
                     float zi0, float zi1, float zi2)
{
    const float *p0 = v0, *p1 = v1, *p2 = v2, *tmp;
    float z0 = zi0, z1 = zi1, z2 = zi2, ztmp;
    float yspan02, yspan01, yspan12;
    float dx_long, dz_long;
    float dx_short_top, dz_short_top;
    float dx_short_bot, dz_short_bot;
    int   y, y_top, y_mid, y_bot;
    int   y_clamp_top, y_clamp_bot;

    /* Defensive: reject NaN, Inf, or absurd inputs.  Bad floats
     * here (e.g. from a degenerate projection where t blew up
     * because L_z went to zero, or from triangles fed garbage
     * coordinates due to vertex-index corruption upstream) would
     * cause undefined behaviour on the float->int casts below
     * and produce out-of-bounds y_top/y_mid/y_bot values that
     * survive the vid.height clamp.  The chosen bound (1.0e6)
     * is far past any legitimate screen coordinate or 1/depth.
     * NaN fails both the < and > tests so it's also caught. */
    if (!(v0[0] > -1.0e6f && v0[0] < 1.0e6f) ||
        !(v0[1] > -1.0e6f && v0[1] < 1.0e6f) ||
        !(v1[0] > -1.0e6f && v1[0] < 1.0e6f) ||
        !(v1[1] > -1.0e6f && v1[1] < 1.0e6f) ||
        !(v2[0] > -1.0e6f && v2[0] < 1.0e6f) ||
        !(v2[1] > -1.0e6f && v2[1] < 1.0e6f) ||
        !(zi0   > -1.0e6f && zi0   < 1.0e6f) ||
        !(zi1   > -1.0e6f && zi1   < 1.0e6f) ||
        !(zi2   > -1.0e6f && zi2   < 1.0e6f))
        return;

    /* Defensive: validate the vid pointers we'll dereference per
     * pixel.  vid.colormap is hunk-allocated (host_colormap, set
     * once at Host_Init) and so should be stable across map
     * transitions, but heap reallocations on a content reload
     * can leave it pointing at freed memory.  d_viewbuffer is
     * reseated by D_SetupFrame from vid.buffer, which is the
     * malloc'd framebuffer; if the rasterizer ever runs with a
     * stale pointer (e.g. one frame that slipped through during
     * the VID_Shutdown -> VID_Init window of a reload), the
     * inner-loop write to prow[x] / read from cmap[prow[x]]
     * lands in unmapped memory and crashes.
     *
     * Hunk_PointerInHunk checks colormap; for d_viewbuffer the
     * test is just non-NULL since malloc'd framebuffers don't
     * fall in the hunk. */
    if (!Hunk_PointerInHunk(vid.colormap))
        return;
    if (!d_viewbuffer)
        return;

    /* Sort verts top-to-bottom by Y, dragging per-vertex z values
     * along with the position pointers. */
    if (p0[1] > p1[1]) { tmp = p0; p0 = p1; p1 = tmp; ztmp = z0; z0 = z1; z1 = ztmp; }
    if (p1[1] > p2[1]) { tmp = p1; p1 = p2; p2 = tmp; ztmp = z1; z1 = z2; z2 = ztmp; }
    if (p0[1] > p1[1]) { tmp = p0; p0 = p1; p1 = tmp; ztmp = z0; z0 = z1; z1 = ztmp; }

    y_top = (int)p0[1];
    y_mid = (int)p1[1];
    y_bot = (int)p2[1];

    /* Clip Y to the 3D viewport (r_refdef.vrect), not the full
     * framebuffer.  The shadow rasterizer used to clamp to
     * [0, vid.height) and [0, screenwidth), which lets a long
     * shadow that projects past the bottom of the viewport keep
     * darkening pixels in the status-bar strip vid.buffer holds
     * below it -- visible as a moving silhouette over the static
     * HUD backdrop.  r_refdef.vrectbottom is exclusive (== vrect.y
     * + vrect.height, from r_main.c::R_ViewChanged), so the last
     * valid row is vrectbottom - 1; same for vrectright on the X
     * axis below. */
    if (y_bot < r_refdef.vrect.y || y_top >= r_refdef.vrectbottom)
        return;

    y_clamp_top = y_top;
    y_clamp_bot = y_bot;
    if (y_clamp_top < r_refdef.vrect.y)
        y_clamp_top = r_refdef.vrect.y;
    if (y_clamp_bot >= r_refdef.vrectbottom)
        y_clamp_bot = r_refdef.vrectbottom - 1;
    if (y_clamp_top > y_clamp_bot)   return;

    yspan02 = p2[1] - p0[1];
    if (yspan02 < 1.0f) return;
    dx_long = (p2[0] - p0[0]) / yspan02;
    dz_long = (z2     - z0   ) / yspan02;

    yspan01 = p1[1] - p0[1];
    yspan12 = p2[1] - p1[1];
    if (yspan01 >= 1.0f) {
	dx_short_top = (p1[0] - p0[0]) / yspan01;
	dz_short_top = (z1    - z0   ) / yspan01;
    } else {
	dx_short_top = 0.0f;
	dz_short_top = 0.0f;
    }
    if (yspan12 >= 1.0f) {
	dx_short_bot = (p2[0] - p1[0]) / yspan12;
	dz_short_bot = (z2    - z1   ) / yspan12;
    } else {
	dx_short_bot = 0.0f;
	dz_short_bot = 0.0f;
    }

    for (y = y_clamp_top; y <= y_clamp_bot; y++) {
	float fy = (float)y;
	float x_a, x_b, z_a, z_b;
	float z_left, dz_dx;
	int   xl, xr, x;
	int16_t *zrow;
	byte    *prow;

	/* Long edge X / Z at this scanline. */
	x_a = p0[0] + (fy - p0[1]) * dx_long;
	z_a = z0    + (fy - p0[1]) * dz_long;

	/* Short edge: top half uses (p0->p1), bottom half uses (p1->p2). */
	if (y < y_mid) {
	    x_b = p0[0] + (fy - p0[1]) * dx_short_top;
	    z_b = z0    + (fy - p0[1]) * dz_short_top;
	} else {
	    x_b = p1[0] + (fy - p1[1]) * dx_short_bot;
	    z_b = z1    + (fy - p1[1]) * dz_short_bot;
	}

	/* Order so xl <= xr; pick z_left and the dz/dx step. */
	if (x_a <= x_b) {
	    xl = (int)x_a; xr = (int)x_b;
	    z_left = z_a;
	    dz_dx  = (x_b - x_a > 1.0f) ? (z_b - z_a) / (x_b - x_a) : 0.0f;
	} else {
	    xl = (int)x_b; xr = (int)x_a;
	    z_left = z_b;
	    dz_dx  = (x_a - x_b > 1.0f) ? (z_a - z_b) / (x_a - x_b) : 0.0f;
	}

	if (xl < r_refdef.vrect.x) {
	    z_left += dz_dx * (float)(r_refdef.vrect.x - xl);
	    xl = r_refdef.vrect.x;
	}
	if (xr >= r_refdef.vrectright) xr = r_refdef.vrectright - 1;
	if (xl > xr)           continue;
	if (gpu_walls.on && GpuPixels_Shade(xl, y, xr - xl + 1, z_left, dz_dx))
	    continue;
	zrow = zspantable[y];
	prow = (byte *)d_viewbuffer + d_scantable[y];

	{
	    /* Colormap row 52 (of 64) for shadow darkness.  Floor
	     * texture darkened to ~20% brightness -- reads as deep
	     * shadow but the texture pattern is faintly visible,
	     * keeping the shadow from looking like a black hole.
	     * One row = 256 entries (one per palette index). */
	    const byte *cmap = (const byte *)vid.colormap + 52 * 256;
	    float z_pix = z_left;
	    for (x = xl; x <= xr; x++) {
		int16_t z_int = (int16_t)(z_pix * (float)0x8000);
		if (z_int >= zrow[x]) {
		    prow[x] = cmap[prow[x]];
		}
		z_pix += dz_dx;
	    }
	}
    }
}
