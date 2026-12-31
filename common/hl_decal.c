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
/* hl_decal.c -- what is left on the walls (hl_decal.h) */

#include <math.h>
#include <stdlib.h>
#include <string.h>

#include <compat/posix_string.h>

#include "forget.h"
#include "compat/strl.h"

#include "quakedef.h"
#include "bspfile.h"
#include "client.h"
#include "common.h"
#include "d_local.h"
#include "gpu_walls.h"
#include "halflife.h"
#include "hl_decal.h"
#include "hl_local.h"
#include "r_local.h"
#include "vid.h"
#include "zone.h"

#define MARKS   512		/* what decals.wad may have */
#define REACH   4.0f		/* so far from a wall it is on it */
#define LAYERS  4		/* so many over each other, and one goes */

extern int coloredlights;
extern int blocklights[];

typedef struct { hl_mark_t mark; char name[16]; } decal_mark_t;
static decal_mark_t *decal_marks;
static int decal_nummarks;

static hl_decal_t decals[HL_DECALS];	/* the oldest first */
static int decal_count;
static const hl_decal_t **decal_first;	/* [the world's surfaces] */
static const model_t *decal_world;
static surfcache_t **decal_sheets;	/* likewise: HL_DecalSheet */

void
HL_DecalsNewMap(void)
{
    int len, i, count, at;
    byte *wad = HL_LoadFile("decals.wad", &len);

    decal_nummarks = decal_count = 0;
    decal_marks = NULL;
    decal_world = hls.worldmodel;
    decal_first = (const hl_decal_t **)
	Hunk_Alloc((decal_world->numsurfaces + 1) * (int)sizeof(*decal_first));
    decal_sheets = (surfcache_t **)
	Hunk_Alloc((decal_world->numsurfaces + 1) * (int)sizeof(*decal_sheets));
    if (!wad || len < 12 || memcmp(wad, "WAD3", 4)) {
	free(wad);
	return;
    }
    memcpy(&count, wad + 4, 4);
    memcpy(&at, wad + 8, 4);
    count = LittleLong(count);
    at = LittleLong(at);
    if (at < 12 || at > len || count < 0)
	count = 0;
    count = qmin(count, (len - at) / 32);
    count = qmin(count, MARKS);
    decal_marks = (decal_mark_t *)Hunk_Alloc((count + 1) * (int)sizeof(*decal_marks));
    /* (a place in the list is what the game knows one by, so that what
     * cannot be drawn has its place too) */
    for (i = 0; i < count; i++, at += 32) {
	decal_mark_t *m = &decal_marks[decal_nummarks++];
	int pos, w, h, mips[4], tail;
	const byte *pal;
	byte *data;
	memcpy(m->name, wad + at + 16, sizeof(m->name));
	m->name[15] = 0;
	memcpy(&pos, wad + at, 4);
	pos = LittleLong(pos);
	if (pos < 0 || pos > len - 40)
	    continue;
	memcpy(&w, wad + pos + 16, 4);
	memcpy(&h, wad + pos + 20, 4);
	memcpy(mips, wad + pos + 24, 16);
	w = LittleLong(w);
	h = LittleLong(h);
	mips[0] = LittleLong(mips[0]);
	mips[3] = LittleLong(mips[3]);
	if (w < 1 || h < 1 || w > 512 || h > 512)
	    continue;
	tail = mips[3] + (w >> 3) * (h >> 3) + 2;
	if (mips[0] < 40 || mips[0] > len - pos - w * h || mips[3] < 40
	    || tail > len - pos - 768)
	    continue;
	/* the palette's last is its colour, and a byte how much of it */
	pal = wad + pos + tail + 255 * 3;
	data = (byte *)Hunk_Alloc(w * h);
	memcpy(data, wad + pos + mips[0], (size_t)(w * h));
	memcpy(m->mark.color, pal, 3);
	HL_LevelMap(&m->mark.nearest, pal, 1);
	m->mark.w = w;
	m->mark.h = h;
	m->mark.data = data;
    }
    free(wad);
}

void
HL_EachMark(void (*each)(const hl_mark_t *mark))
{
    int i;

    for (i = 0; i < decal_nummarks; i++)
	if (decal_marks[i].mark.data)
	    each(&decal_marks[i].mark);
}

const hl_decal_t *
HL_SurfDecals(const msurface_t *surf)
{
    /* (models that are files of their own have surfaces of their own) */
    if (!decal_count || cl.worldmodel != decal_world || surf < decal_world->surfaces
	|| surf >= decal_world->surfaces + decal_world->numsurfaces)
	return NULL;
    return decal_first[surf - decal_world->surfaces];
}

const hl_decal_t *
HL_FirstDecal(int n, msurface_t **surf)
{
    if (n < 0 || n >= decal_count || cl.worldmodel != decal_world)
	return NULL;
    *surf = decal_world->surfaces + decals[n].at.surf;
    return &decals[n];
}

/*
 * Putting them there
 */
/* The surface's picture is painted anew */
static void
Decal_Touch(int surf)
{
    msurface_t *s = decal_world->surfaces + surf;
    int i;

    for (i = 0; i < MIPLEVELS; i++)
	if (s->cachespots[i])
	    s->cachespots[i]->texture = NULL;
    if (decal_sheets[surf])
	decal_sheets[surf]->texture = NULL;
}

static void
Decal_Chain(void)
{
    int i;

    for (i = 0; i < decal_count; i++)
	decal_first[decals[i].at.surf] = NULL;
    for (i = decal_count - 1; i >= 0; i--) {
	decals[i].next = decal_first[decals[i].at.surf];
	decal_first[decals[i].at.surf] = &decals[i];
    }
}

static void
Decal_Remove(int n)
{
    const int surf = decals[n].at.surf;

    Decal_Touch(surf);
    decal_first[surf] = NULL;
    decal_count--;
    memmove(&decals[n], &decals[n + 1], (size_t)(decal_count - n) * sizeof(decals[0]));
    Decal_Chain();
}

static float
Decal_Length(const float *v)
{
    return sqrtf(DotProduct(v, v));
}

static qboolean
Decal_Add(const hl_place_t *at)
{
    const msurface_t *s;
    hl_decal_t *d;
    int i, over = 0, lowest = -1;

    if (at->mark < 0 || at->mark >= decal_nummarks || !decal_marks[at->mark].mark.data
	|| at->surf < 0 || at->surf >= decal_world->numsurfaces)
	return false;
    s = decal_world->surfaces + at->surf;
    if (!s->texinfo || (s->flags & (SURF_DRAWSKY | SURF_DRAWTURB | SURF_DRAWTILED)))
	return false;

    /* the same place again: the lowest there makes room */
    if (!at->lasting && decal_first[at->surf])
	for (i = 0; i < decal_count; i++) {
	    const hl_decal_t *o = &decals[i];
	    if (o->at.surf != at->surf || o->at.lasting
		|| fabsf(o->at.s - at->s) > o->mark->w * o->ds * 0.25f
		|| fabsf(o->at.t - at->t) > o->mark->h * o->dt * 0.25f)
		continue;
	    if (lowest < 0)
		lowest = i;
	    over++;
	}
    if (over >= LAYERS)
	Decal_Remove(lowest);
    if (decal_count == HL_DECALS) {
	for (i = 0; i < decal_count - 1 && decals[i].at.lasting; i++)
	    ;
	Decal_Remove(i);
    }

    d = &decals[decal_count++];
    d->at = *at;
    d->mark = &decal_marks[at->mark].mark;
    d->ds = Decal_Length(s->texinfo->vecs[0]);
    d->dt = Decal_Length(s->texinfo->vecs[1]);
    if (d->ds < 0.001f || d->dt < 0.001f) {
	decal_count--;
	return false;
    }
    Decal_Touch(at->surf);
    Decal_Chain();
    return true;
}

static void
Decal_Node(const mnode_t *node, const vec3_t org, hl_place_t *at, float reach)
{
    const hl_mark_t *m = &decal_marks[at->mark].mark;

    while (node->contents == 0) {
	const float dist = DotProduct(org, node->plane->normal) - node->plane->dist;
	unsigned i;
	if (dist > reach) {
	    node = node->children[0];
	    continue;
	}
	if (dist < -reach) {
	    node = node->children[1];
	    continue;
	}
	for (i = 0; i < node->numsurfaces && fabsf(dist) < REACH; i++) {
	    const msurface_t *s = decal_world->surfaces + node->firstsurface + i;
	    const mtexinfo_t *t = s->texinfo;
	    float u, v, w, h;
	    if (s->flags & (SURF_DRAWSKY | SURF_DRAWTURB | SURF_DRAWTILED))
		continue;
	    at->s = DotProduct(org, t->vecs[0]) + t->vecs[0][3];
	    at->t = DotProduct(org, t->vecs[1]) + t->vecs[1][3];
	    u = at->s - s->texturemins[0];
	    v = at->t - s->texturemins[1];
	    w = m->w * Decal_Length(t->vecs[0]) * 0.5f;
	    h = m->h * Decal_Length(t->vecs[1]) * 0.5f;
	    if (u + w <= 0 || v + h <= 0 || u - w >= s->extents[0] || v - h >= s->extents[1])
		continue;
	    at->surf = (int)(s - decal_world->surfaces);
	    Decal_Add(at);
	}
	Decal_Node(node->children[0], org, at, reach);
	node = node->children[1];
    }
}

int
HL_ClientDecalIndex(const char *name)
{
    int i;

    for (i = 0; i < decal_nummarks; i++)
	if (!strcasecmp(decal_marks[i].name, name))
	    return i;
    return -1;
}

void
HL_ClientDecal(const float *org, int decal, int ent, qboolean lasting)
{
    const model_t *m = decal_world;
    hl_place_t at;
    vec3_t in;

    if (decal < 0 || decal >= decal_nummarks || !decal_marks[decal].mark.data
	|| !decal_world || hls.worldmodel != decal_world)
	return;
    VectorCopy(org, in);
    if (ent > 0) {
	const hl_edict_t *e;
	vec3_t f, r, u, d;
	if (ent >= hls.num_edicts || HL_Edict(ent)->isfree)
	    return;
	e = HL_Edict(ent);
	m = EV2(e)->modelindex > 0 && EV2(e)->modelindex < HL_MODELS
	    ? hls.models[EV2(e)->modelindex] : NULL;
	if (!m || m->type != mod_brush || m->surfaces != decal_world->surfaces)
	    return;
	VectorSubtract(org, EV1(e)->origin, d);
	AngleVectors(EV1(e)->angles, f, r, u);
	in[0] = DotProduct(d, f);
	in[1] = -DotProduct(d, r);
	in[2] = DotProduct(d, u);
    }
    at.mark = decal;
    at.surf = 0;
    at.lasting = lasting;
    at.s = at.t = 0;
    Decal_Node(m->nodes + m->hulls[0].firstclipnode, in, &at,
	       0.5f * qmax(decal_marks[decal].mark.w, decal_marks[decal].mark.h));
}

int
HL_KeepDecals(hl_place_t *out)
{
    int i;

    for (i = 0; i < decal_count; i++)
	out[i] = decals[i].at;
    return decal_count;
}

/* In place of all there are */
void
HL_PutDecals(const hl_place_t *in, int count)
{
    int i;

    for (i = 0; i < decal_count; i++) {
	Decal_Touch(decals[i].at.surf);
	decal_first[decals[i].at.surf] = NULL;
    }
    decal_count = 0;
    for (i = 0; i < count && i < HL_DECALS; i++) {
	hl_place_t at = in[i];
	const int lasting = at.lasting;
	if (IS_NAN(at.s) || IS_NAN(at.t))
	    continue;
	at.lasting = 1;		/* (they were there together before) */
	if (Decal_Add(&at))
	    decals[decal_count - 1].at.lasting = lasting != 0;
    }
}

/*
 * In software
 */
/* The light on the surface where its picture is, between the samples that
 * R_DrawSurface has built: as many of them as the light has colours */
static void
Decal_Light(int s, int t, int across, int rows, int channels, int *out)
{
    const int cs = s >> 4, ct = t >> 4, fs = s & 15, ft = t & 15;
    const int *a = &blocklights[(qmin(ct, rows - 1) * across + qmin(cs, across - 1)) * channels];
    const int right = cs < across - 1 ? channels : 0;
    const int down = ct < rows - 1 ? across * channels : 0;
    int i;

    for (i = 0; i < channels; i++) {
	const int up = a[i] * (16 - fs) + a[i + right] * fs;
	const int low = a[i + down] * (16 - fs) + a[i + down + right] * fs;
	out[i] = (up >> 4) * (16 - ft) + (low >> 4) * ft;
	out[i] >>= 4;
    }
}

void
HL_PaintDecals(void)
{
    const msurface_t *s = r_drawsurf.surf;
    const hl_decal_t *d = HL_SurfDecals(s);
    const int mip = r_drawsurf.surfmip, half = (1 << mip) >> 1;
    const int across = (s->extents[0] >> 4) + 1, rows = (s->extents[1] >> 4) + 1;

    for (; d; d = d->next) {
	const hl_mark_t *m = d->mark;
	const float left = d->at.s - s->texturemins[0] - m->w * d->ds * 0.5f;
	const float up = d->at.t - s->texturemins[1] - m->h * d->dt * 0.5f;
	const int step = (int)(65536.0f * (1 << mip) / d->ds);
	int u, v;
	const int first = qmax(0, (int)ceilf((left - half) / (1 << mip)));
	const int last = qmin(r_drawsurf.surfwidth,
			      (int)ceilf((left + m->w * d->ds - half) / (1 << mip)));

	v = qmax(0, (int)ceilf((up - half) / (1 << mip)));
	for (; v < r_drawsurf.surfheight; v++) {
	    const int t = (v << mip) + half;
	    const int row = (int)((t - up) / d->dt);
	    byte *out = (byte *)r_drawsurf.surfdat + v * r_drawsurf.rowbytes;
	    const byte *in = m->data + row * m->w;
	    int x = (int)(((first << mip) + half - left) / d->ds * 65536.0f);
	    if (row >= m->h)
		break;
	    for (u = first; u < last; u++, x += step) {
		const int a = in[qclamp(x >> 16, 0, m->w - 1)];
		const byte *there;
		int light[3], c[3], i;
		if (!a || (out[u] == 255 && s->texinfo->texture->name[0] == '{'))
		    continue;
		if (coloredlights) {
		    Decal_Light((u << mip) + half, t, across, rows, 3, light);
		    for (i = 0; i < 3; i++) {
			c[i] = (m->color[i] * light[i]) >> 17;
			c[i] = qclamp(c[i], 0, 63);
		    }
		} else {
		    const byte *lit;
		    Decal_Light((u << mip) + half, t, across, rows, 1, light);
		    lit = view_palette
			+ ((const byte *)vid.colormap)[(light[0] & 0xff00) + m->nearest] * 3;
		    for (i = 0; i < 3; i++)
			c[i] = lit[i] >> 2;
		}
		there = view_palette + out[u] * 3;
		for (i = 0; i < 3; i++)
		    c[i] = ((there[i] >> 2) * (255 - a) + c[i] * a + 127) / 255;
		out[u] = palmap2[c[0]][c[1]][c[2]];
	    }
	}
    }
}

surfcache_t *
HL_DecalSheet(msurface_t *s)
{
    surfcache_t **own = &decal_sheets[s - decal_world->surfaces];
    const int width = s->extents[0], height = s->extents[1];
    const hl_decal_t *d;

    if (*own && (*own)->texture)
	return *own;
    if (!*own) {
	*own = D_SCAlloc(width, width * height);
	(*own)->owner = own;
	(*own)->mipscale = 1;
    }
    GpuWalls_BlockGoes(*own);
    (*own)->gpu_copy = 0;
    (*own)->texture = s->texinfo->texture;	/* (it is there) */
    memset((*own)->data, 255, (size_t)width * height);

    for (d = HL_SurfDecals(s); d; d = d->next) {
	const hl_mark_t *m = d->mark;
	const float left = d->at.s - s->texturemins[0] - m->w * d->ds * 0.5f;
	const float up = d->at.t - s->texturemins[1] - m->h * d->dt * 0.5f;
	const int last = qmin(width, (int)ceilf(left + m->w * d->ds));
	const int step = (int)(65536.0f / d->ds);
	int u, v;

	for (v = qmax(0, (int)ceilf(up)); v < height; v++) {
	    const int row = (int)((v - up) / d->dt);
	    byte *out = (*own)->data + v * width;
	    int x;
	    if (row >= m->h)
		break;
	    u = qmax(0, (int)ceilf(left));
	    x = (int)((u - left) / d->ds * 65536.0f);
	    for (; u < last; u++, x += step)
		if (m->data[row * m->w + qclamp(x >> 16, 0, m->w - 1)] > 127)
		    out[u] = m->nearest;
	}
    }
    return *own;
}

/* (forget.h) */
void HL_DecalForget(void)
{
   FORGET(decal_marks);
   FORGET(decal_nummarks);
   FORGET(decals);
   FORGET(decal_count);
   FORGET(decal_first);
   FORGET(decal_world);
   FORGET(decal_sheets);
}
