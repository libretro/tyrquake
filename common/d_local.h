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

#ifndef D_LOCAL_H
#define D_LOCAL_H

/* d_local.h:  private rasterization driver defs */

#include "bspfile.h"
#include "r_shared.h"

/**/
/* TODO: fine-tune this; it's based on providing some coverage even if there */
/* is a 2k-wide scan, with subdivision every 8, for 256 spans of 12 bytes each */
/**/
#define SCANBUFFERPAD		0x1000

#define R_SKY_SMASK	0x007F0000
#define R_SKY_TMASK	0x007F0000

#define DS_SPAN_LIST_END	-128

#define SURFCACHE_SIZE_AT_320X200	600*1024

typedef struct surfcache_s {
    struct surfcache_s *next;
    struct surfcache_s **owner;	/* NULL is an empty chunk of memory */
    int lightadj[MAXLIGHTMAPS];	/* checked for strobe flush */
    int dlight;
    int size;			/* including header */
    unsigned width;
    unsigned height;		/* DEBUG only needed for debug */
    float mipscale;
    struct texture_s *texture;	/* checked for animating textures */
    int scroll;			/* and this for a belt that goes by */
    unsigned built;		/* the view it was last drawn for */
    unsigned gpu_copy, gpu_frame;	/* gpu_walls.c's */
    byte data[4];		/* width*height elements */
} surfcache_t;

surfcache_t *D_SCAlloc(int width, int size);

/* !!! if this is changed, it must be changed in asm_draw.h too !!! */
typedef struct sspan_s {
    int u, v, count;
} sspan_t;

extern float scale_for_mip;

extern surfcache_t *sc_rover;
extern surfcache_t *d_initial_rover;

extern float d_sdivzstepu, d_tdivzstepu, d_zistepu;
extern float d_sdivzstepv, d_tdivzstepv, d_zistepv;
extern float d_sdivzorigin, d_tdivzorigin, d_ziorigin;

extern fixed16_t sadjust, tadjust;
extern fixed16_t bbextents, bbextentt;

/* A place on a texture.  (Where a surface goes by the eye it is off the end of
 * the range, and is held to the texture after this.) */
#define D_TexelAt(at, adjust) \
    ((fixed16_t)((unsigned)(int)(at) + (unsigned)(adjust)))

void D_DrawSpans8(espan_t *pspans);
void D_DrawShadowTriangle(const float v0[2], const float v1[2], const float v2[2], float zi0, float zi1, float zi2);
void D_DrawSpans16(espan_t *pspans);
extern void (*D_DrawSpans)(espan_t *pspan);

void D_DrawSpans16Qb(espan_t *pspans);
void D_DrawSpans16QbDither(espan_t *pspans);

void D_DrawZSpans(espan_t *pspans);
void D_DrawFenceSpans(espan_t *pspans);
struct hl_look_s;
extern int d_polyset_holes;
extern int d_polyset_over;	/* of ALIAS_MIX */

/* For an upscaler, a model that has another shape than in the last view: the
 * poses it is and was between, and what takes the way of a vertex, in their
 * units, to pixels times z, and to z.  @of: the vertices it is drawn from, or
 * NULL for one that has not. */
typedef struct polyset_bend_s {
    const void *of;
    const mtriangle_t *cut;	/* the one that what is drawn is a part of, */
    const void *cut_at;		/* and where in the view its vertices are,
				 * auxvert_t */
    const float (*by)[3];	/* each vertex' own way (GpuMotion_Bend), or: */
    const trivertx_t *now[2], *was[2];
    float now_blend, was_blend;
    float to[3][3];
} polyset_bend_t;
extern polyset_bend_t d_polyset_bend;
extern float ziscale;	/* (r_alias.c) */
extern float r_particle_step;	/* seconds that they last went (r_part.c) */
int  D_MixStart(const struct hl_look_s *look);
byte D_MixOver(byte texel, byte there);
extern qboolean d_polyset_own;
extern const byte *d_polyset_colors;
extern int d_polyset_tint[3];
/* The GPU's number for what it does (gpu_walls.h), or -1 */
int D_GlassOver(const struct hl_look_s *look);
void D_DrawGlassSpans(espan_t *pspans, const struct hl_look_s *look);
void Turbulent8(espan_t *pspan);
void D_SpriteDrawSpans(sspan_t * pspan);

/* Liquid (water/lava/slime/teleport) blend state.  The d_edge
 * dispatcher sets these before each call to Turbulent8 based on
 * the surface texture's liquid type and the user-controlled
 * r_*alpha and r_liquidblend cvars.  See d_scan.c for the
 * meaning of the values. */
extern int r_turb_alpha;
extern int r_turb_blendmode;
extern int r_turb_izi;
extern int r_turb_izistep;
extern int r_turb_ztest;

void D_DrawSkyScans8(espan_t *pspan);
void D_DrawSkyScans16(espan_t *pspan);

void R_ShowSubDiv(void);
extern void (*prealspandrawer) (void);
surfcache_t *D_CacheSurface(const entity_t *e, msurface_t *surface,
			    int miplevel);

extern short *d_pzbuffer;
extern unsigned int d_zrowbytes, d_zwidth;

extern int *d_pscantable;
extern int d_scantable[MAXHEIGHT];

extern int d_vrectx, d_vrecty, d_vrectright_particle, d_vrectbottom_particle;

extern int d_y_aspect_shift, d_pix_min, d_pix_max, d_pix_shift;

extern pixel_t *d_viewbuffer;

extern short *zspantable[MAXHEIGHT];

extern int d_minmip;
extern float d_scalemip[3];

#endif /* D_LOCAL_H */
