/*
Copyright (C) 1996-1997 Id Software, Inc.
Copyright (C) 2026 The libretro team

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
/* r_studio.c -- draws Half-Life's models, by the triangle: in software with
 * the rasteriser of Quake's models, or into a hardware renderer's list */

#include <math.h>
#include <string.h>

#include "quakedef.h"
#include "halflife.h"
#include "d_local.h"
#include "gpu_walls.h"
#include "hl_api.h"
#include "hl_client.h"
#include "hl_studio.h"
#include "hw_entity.h"
#include "hw_render.h"
#include "r_local.h"
#include "rhi.h"

/* one row of the colormap's light in 8.8, as the models' is */
#define LIGHT_ROW 256

extern float aliasxscale, aliasyscale, aliasxcenter, aliasycenter;
extern affinetridesc_t r_affinetridesc;
extern void *acolormap;
extern float ziscale;

float r_studiotint[3];
static finalvert_t studio_final[STUDIO_CORNERS];
static auxvert_t studio_aux[STUDIO_CORNERS];
static mtriangle_t studio_tris[STUDIO_INDICES / 3];
static bonemat_t studio_bones[STUDIO_BONES];

/* The bones of what is drawn, for who asks where one is */
static void
R_StudioPose(const entity_t *e, const studio_t *st, bonemat_t *bones)
{
    const hl_look_t *look = e->look;
    const studioseq_t *seq = Studio_Seq(st, look->pose.sequence);
    const studioseq_t *was = Studio_Seq(st, look->was.sequence);
    float frame = seq ? Studio_Frame(seq, &look->pose, cl.time) : 0;
    const hl_dress_t *dress = HL_Dress(look);
    vec3_t angles;

    if (dress && dress->on) {	/* a gun: the one who has it is there */
	static bonemat_t his[STUDIO_BONES];
	const studio_t *by = Studio_Data(dress->on->model);
	if (by && dress->on->look && dress->on->look != look) {
	    R_StudioPose(dress->on, by, his);
	    Studio_WornBones(st, &look->pose, by, his, bones);
	    return;
	}
    }
    VectorCopy(e->angles, angles);
    Studio_PersonBones(st, &look->pose, frame,
		       look->left > 0 && was ? &look->was : NULL, look->wasframe, look->left,
		       dress ? dress->gait : 0, dress ? dress->gaitframe : 0,
		       e->origin, angles, bones);
    if (look->wide > 1) {
	vec3_t f, r, u;
	int i, j, k;
	AngleVectors(angles, f, r, u);
	for (i = 0; i < st->hdr->numbones; i++)
	    for (j = 0; j < 4; j++) {
		float d = 0;
		for (k = 0; k < 3; k++)
		    d += (bones[i][k][j] - (j == 3 ? e->origin[k] : 0)) * r[k];
		for (k = 0; k < 3; k++)
		    bones[i][k][j] += d * (look->wide - 1) * r[k];
	    }
    }
}

qboolean
R_StudioAttachment(const entity_t *e, int num, vec3_t org)
{
    const studio_t *st = Studio_Data(e->model);

    if (!st || !e->look || num < 0 || num >= st->hdr->numattachments)
	return false;
    R_StudioPose(e, st, studio_bones);
    Studio_Attachment(st, studio_bones, num, org);
    return true;
}

/* The bones of the last two views, for an upscaler, which is told how each
 * part of a model went: of as many as there is room for. */
#define BONES_KEPT  2048
#define MODELS_KEPT 128
typedef struct kept_s {
    unsigned view;
    int nummodels, numbones;
    struct {
	int id, first, count;
	const model_t *model;
    } of[MODELS_KEPT];
    bonemat_t bones[BONES_KEPT];
} kept_t;
static kept_t studio_kept[2];
static float studio_ways[STUDIO_CORNERS][3];

/* Keeps the bones, and gives those that it had in the last view, or NULL */
static bonemat_t *
R_StudioKeep(const entity_t *e, int count, bonemat_t *bones)
{
    const int id = e == &cl.viewent ? -1 : e->motion_id;
    const unsigned view = (unsigned)r_framecount;
    kept_t *now = &studio_kept[view & 1], *was = &studio_kept[~view & 1];
    int i, k;

    if (!hw_upscale_active || !id)
	return NULL;
    if (now->view != view) {
	now->view      = view;
	now->nummodels = now->numbones = 0;
    }
    if (now->nummodels < MODELS_KEPT && now->numbones + count <= BONES_KEPT) {
	k = now->nummodels++;
	now->of[k].id    = id;
	now->of[k].model = e->model;
	now->of[k].first = now->numbones;
	now->of[k].count = count;
	memcpy(now->bones[now->numbones], bones, count * sizeof(*bones));
	now->numbones += count;
    }
    if (was->view != view - 1)
	return NULL;
    for (i = 0; i < was->nummodels; i++) {
	bonemat_t *b = &was->bones[was->of[i].first];
	float leap = 0.0f;

	if (was->of[i].id != id || was->of[i].model != e->model || was->of[i].count != count)
	    continue;
	for (k = 0; k < 3; k++)
	    leap += (float)fabs(b[0][k][3] - bones[0][k][3]);
	return leap > 96.0f && id != -1 ? NULL : b;
    }
    return NULL;
}

static void
R_StudioMeshSW(const studiomesh_t *mesh, void *arg)
{
    const entity_t *e = (const entity_t *)arg;
    const float smax = (float)(mesh->width - 1), tmax = (float)(mesh->height - 1);
    const byte *own, *raw, *rgba;
    const qboolean adds = R_IsGlass(e) && e->look->rendermode == HL_RENDER_ADD;
    int i, batch = 0;

    r_affinetridesc.pskin = (void *)mesh->skin;
    r_affinetridesc.skinwidth = mesh->width;
    r_affinetridesc.skinheight = mesh->height;
    r_affinetridesc.seamfixupX16 = 0;
    r_affinetridesc.drawtype = 0;
    own = HL_Lights(mesh->skin, &raw, &rgba);
    acolormap = own ? (void *)own : (void *)vid.colormap;
    d_polyset_own = own != NULL;
    d_polyset_colors = rgba;
    ziscale = (float)0x8000 * (float)0x10000 * (e == &cl.viewent ? 3.0f : 1.0f);
    /* (no nearer: ziscale by one over it has to fit) */
    if (e == &cl.viewent)
	r_aliasnear = 3.75f;

    for (i = 0; i < mesh->numverts; i++) {
	const studiovert_t *v = &mesh->verts[i];
	finalvert_t *fv = &studio_final[i];
	auxvert_t *av = &studio_aux[i];
	vec3_t d;

	VectorSubtract(v->pos, r_origin, d);
	av->fv[0] = DotProduct(d, vright);
	av->fv[1] = -DotProduct(d, vup);	/* (down the screen) */
	av->fv[2] = DotProduct(d, vpn);
	fv->v[2] = (int)(v->s < 0 ? 0 : v->s > smax ? smax : v->s) << 16;
	fv->v[3] = (int)(v->t < 0 ? 0 : v->t > tmax ? tmax : v->t) << 16;
	fv->v[4] = adds ? 8000 : v->light;	/* (as the texture is) */
	fv->flags = 0;
	fv->n[0] = fv->n[1] = 0;
	fv->n[2] = 1;
	if (av->fv[2] < r_aliasnear) {
	    fv->flags = ALIAS_Z_CLIP;
	    continue;
	}
	R_AliasProjectFinalVert(fv, av);
	if (fv->v[0] < r_refdef.aliasvrect.x)
	    fv->flags |= ALIAS_LEFT_CLIP;
	if (fv->v[1] < r_refdef.aliasvrect.y)
	    fv->flags |= ALIAS_TOP_CLIP;
	if (fv->v[0] > r_refdef.aliasvrectright)
	    fv->flags |= ALIAS_RIGHT_CLIP;
	if (fv->v[1] > r_refdef.aliasvrectbottom)
	    fv->flags |= ALIAS_BOTTOM_CLIP;
    }
    if (gpu_walls.moves)
	R_AliasFinePoints(studio_final, studio_aux, mesh->numverts);

    for (i = 0; i < 3; i++)
	d_polyset_tint[i] = (int)(r_studiotint[i] * 256.0f + 0.5f);
    /* (what the rasteriser does by the pixel is one light for all here) */
    d_polyset_holes = (mesh->flags & STUDIO_MASKED) ? ALIAS_HOLES : ALIAS_PLAIN;
    if (R_IsGlass(e)) {
	d_polyset_over = D_MixStart(e->look);
	d_polyset_holes = d_polyset_holes == ALIAS_HOLES ? ALIAS_MIX_HOLES : ALIAS_MIX;
    }
    if (mesh->moves && gpu_walls.moves) {
	for (i = 0; i < mesh->numverts; i++)
	    GpuMotion_Bend(mesh->verts[i].pos, mesh->verts[i].was, studio_ways[i]);
	d_polyset_bend.by = (const float (*)[3])studio_ways;
	d_polyset_bend.of = studio_final;
    }
    r_affinetridesc.numtriangles = 1;
    for (i = 0; i + 2 < mesh->numindices; i += 3) {
	const int *t = &mesh->indices[i];
	const int f0 = studio_final[t[0]].flags;
	const int f1 = studio_final[t[1]].flags;
	const int f2 = studio_final[t[2]].flags;
	mtriangle_t *tri = &studio_tris[batch];

	if (f0 & f1 & f2)
	    continue;
	tri->facesfront = 1;
	tri->vertindex[0] = t[0];
	tri->vertindex[1] = t[1];
	tri->vertindex[2] = t[2];
	if (f0 | f1 | f2)
	    R_AliasClipTriangle(tri, studio_final, studio_aux);
	else
	    batch++;
    }
    if (batch) {
	r_affinetridesc.pfinalverts = studio_final;
	r_affinetridesc.ptriangles = studio_tris;
	r_affinetridesc.numtriangles = batch;
	D_PolysetDraw();
    }
    d_polyset_bend.of = NULL;
    d_polyset_holes = 0;
    d_polyset_own = false;
    r_aliasnear = ALIAS_Z_CLIP_PLANE;
}

static void
R_StudioMeshHW(const studiomesh_t *mesh, void *arg)
{
    hw_render_studio(mesh, (const entity_t *)arg);
}

extern int coloredlights;
extern vec3_t lightcolor;	/* r_light.c */

void
R_DrawStudioModel(entity_t *e)
{
    const studio_t *st = Studio_Data(e->model);
    studiolight_t light;
    int ambient, shade, i, k;
    vec3_t rgb;

    if (!st || !e->look)
	return;

    ambient = shade = R_LightPoint(e->origin);
    for (i = 0; i < 3; i++)
	rgb[i] = coloredlights ? lightcolor[i] : (float)ambient;
    if (e == &cl.viewent && ambient < 24) {
	for (i = 0; i < 3; i++)
	    rgb[i] = ambient > 0 ? rgb[i] * 24 / ambient : 24;
	ambient = shade = 24;
    }
    for (i = 0; i < MAX_DLIGHTS; i++)
	if (cl_dlights[i].die > 0) {
	    vec3_t dist;
	    float add;
	    VectorSubtract(e->origin, cl_dlights[i].origin, dist);
	    add = cl_dlights[i].radius - Length(dist);
	    if (add > 0) {
		/* (a half of dl_colors is all of a colour: see r_surf.c) */
		const float *c = cl_dlights[i].own;
		const qboolean own = coloredlights && cl_dlights[i].color == c;
		if (own)
		    add *= 2 * qmax(c[0], qmax(c[1], c[2]));
		for (k = 0; k < 3; k++)
		    rgb[k] += own ? add * c[k] / (qmax(c[0], qmax(c[1], c[2])) + 0.001f) : add;
		ambient += (int)add;
	    }
	}
    for (i = 0; i < 3; i++)
	r_studiotint[i] = coloredlights && ambient > 0 ? rgb[i] / ambient : 1.0f;
    if (ambient > 128)
	ambient = 128;
    if (ambient + shade > 192)
	shade = 192 - ambient;

    light.dir[0] = 0.3f;
    light.dir[1] = 0;
    light.dir[2] = -0.954f;
    light.ambient = (255 - ambient) << VID_CBITS;
    if (light.ambient < 1)
	light.ambient = 1;
    light.shade = (float)(shade * VID_GRADES);
    VectorCopy(vright, light.vright);
    VectorCopy(vup, light.vup);

    R_StudioPose(e, st, studio_bones);
    r_amodels_drawn++;
    if (gpu_walls.moves) {
	vec3_t x, y, z;
	AngleVectors(e->angles, x, y, z);
	VectorInverse(y);
	GpuMotion_Entity(e == &cl.viewent ? -1 : e->motion_id, x, y, z, e->origin,
			 NULL);
	if (R_IsGlass(e)) {	/* (it goes its way where it hides half) */
	    vec3_t to;
	    float away;

	    VectorSubtract(e->origin, r_origin, to);
	    away = DotProduct(to, vpn);
	    if (e->look->rendermode == HL_RENDER_ADD || e->look->alpha < 128)
		gpu_walls.motion = 0;
	    else
		GpuMotion_Flat(away > 1.0f ? 1.0f / away : 1.0f);
	}
    }
    Studio_Meshes(st, &e->look->pose, studio_bones,
		  R_StudioKeep(e, st->hdr->numbones, studio_bones), &light,
		  g_rhi_hw_raster ? R_StudioMeshHW : R_StudioMeshSW, e);
}
