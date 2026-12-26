/*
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
/* hl_palette.c -- the colours a level of Half-Life's is drawn in where there
 * are 256 for the picture
 *
 * Each of its textures has 256 of its own, and Quake's palette has few of
 * them: next to every grey there are a green and an orange.  So the level is
 * given a palette made of what is seen in it, each texture by how much of it
 * there is and in which light; a third of it is kept for what comes later,
 * the models and the pictures of the menus and the display, which are in the
 * game's palette and go by view_map.  And what is lit does not become one of
 * the 256 first and is lit then: each texture has a table of its own, from
 * its colours in 64 lights to the palette's nearest.
 */

#include <math.h>
#include <stdlib.h>
#include <string.h>

#include "forget.h"
#include "quakedef.h"
#include "client.h"
#include "console.h"
#include "draw.h"
#include "halflife.h"
#include "host.h"
#include "model.h"
#include "rhi.h"
#include "view.h"
#include "vid.h"
#include "zone.h"

#define LIGHTS   64
#define COLOURS  255		/* (the last is a hole) */
#define GREYS    16
#define SHARED   64		/* of the game's palette, behind the greys */
#define FIXED    (GREYS + SHARED)
#define CELLS    64		/* a side of the cube, by the root of a colour */

const byte *view_palette;
const byte *view_map;
qboolean hl_owncolours;

static byte identity[256], level_palette[768], level_map[256];
static byte root[256];		/* of a colour, to 255 */
static int roots[COLOURS][3];	/* the palette's */
static byte lit[LIGHTS + 1][256];	/* which cell a value in a light is in */
static byte *nearest;		/* on the hunk: the cube, COLOURS where not asked yet */
static float seen[32768][4];	/* how much of a colour, and its sums; 5 bits each */

/*
================
The nearest colour

By the roots of what they are, which is about how different they look.
================
*/
static int
Distance(const int *a, const int *b)
{
    const int r = a[0] - b[0], g = a[1] - b[1], bl = a[2] - b[2];

    return r * r * 4 + g * g * 6 + bl * bl * 3;
}

static byte
Cell_Fill(int r, int g, int b)
{
    int c[3], i, best = 0, least = 0x7fffffff;

    /* (the first cell is black, and the others are asked by their middle) */
    c[0] = r ? r * 4 + 2 : 0;
    c[1] = g ? g * 4 + 2 : 0;
    c[2] = b ? b * 4 + 2 : 0;
    for (i = 0; i < COLOURS; i++) {
	const int d = Distance(c, roots[i]);
	if (d < least) {
	    least = d;
	    best = i;
	}
    }
    return nearest[(r * CELLS + g) * CELLS + b] = (byte)best;
}

/* Of 0 to 63 a channel */
static INLINE byte
Cell(int r, int g, int b)
{
    const byte is = nearest[(r * CELLS + g) * CELLS + b];

    return is != COLOURS ? is : Cell_Fill(r, g, b);
}

void
HL_LevelMap(byte *map, const byte *rgb, int colours)
{
    int i;

    if (view_palette != level_palette) {
	HL_PaletteMap(map, rgb, colours);
	return;
    }
    for (i = 0; i < colours; i++, rgb += 3)
	map[i] = Cell(lit[32][rgb[0]], lit[32][rgb[1]], lit[32][rgb[2]]);
}

/* As Quake's colormap: the 32nd light is the colour as it is, the first
 * twice that and the last one 32nd of it. */
byte *
HL_LightTable(const byte *rgba, int hole)
{
    byte *table, *out;
    int l, i;

    if (view_palette != level_palette)
	return NULL;
    table = out = (byte *)Hunk_Alloc(LIGHTS * 256);
    for (l = LIGHTS; l > 0; l--)
	for (i = 0; i < 256; i++) {
	    const byte *c = rgba + i * 4;
	    *out++ = i == hole ? 255 : Cell(lit[l][c[0]], lit[l][c[1]], lit[l][c[2]]);
	}
    return table;
}

/*
================
The palette
================
*/
typedef struct { int first, count; float worst; int axis; } box_t;

static int   num_points;
static float (*points)[4];	/* weight, and the roots of the colour */
static int   sort_axis;

static int
Point_Order(const void *a, const void *b)
{
    const float x = ((const float *)a)[sort_axis], y = ((const float *)b)[sort_axis];

    return x < y ? -1 : x > y;
}

/* How far a box's points are from their middle in all, and where most */
static void
Box_Measure(box_t *box)
{
    double w = 0, sum[3] = {0, 0, 0}, sq[3] = {0, 0, 0};
    static const float much[3] = {4, 6, 3};
    int i, k;

    for (i = box->first; i < box->first + box->count; i++) {
	const float *p = points[i];
	w += p[0];
	for (k = 0; k < 3; k++) {
	    sum[k] += p[0] * p[k + 1];
	    sq[k] += p[0] * p[k + 1] * p[k + 1];
	}
    }
    box->worst = 0;
    box->axis = 1;
    for (k = 0; k < 3 && w > 0 && box->count > 1; k++) {
	const float v = (float)((sq[k] - sum[k] * sum[k] / w) * much[k]);
	if (v > box->worst) {
	    box->worst = v;
	    box->axis = k + 1;
	}
    }
}

/* The points in as many boxes, the worst of them split again and again; and
 * then each to the nearest middle, a few times.  "have" are there already. */
static void
Palette_Fit(float (*middle)[3], int have, int count)
{
    static box_t boxes[COLOURS];
    static double sums[COLOURS][4];
    int num = 1, i, k, round;

    boxes[0].first = 0;
    boxes[0].count = num_points;
    Box_Measure(&boxes[0]);
    while (num < count - have) {
	box_t *b = &boxes[0], *n = &boxes[num];
	double half = 0, w = 0;
	for (i = 1; i < num; i++)
	    if (boxes[i].worst > b->worst)
		b = &boxes[i];
	if (b->worst <= 0)
	    break;
	sort_axis = b->axis;
	qsort(points + b->first, (size_t)b->count, sizeof(*points), Point_Order);
	for (i = 0; i < b->count; i++)
	    half += points[b->first + i][0] * points[b->first + i][sort_axis];
	for (i = 0; i < b->count; i++)
	    w += points[b->first + i][0];
	half /= w;
	for (i = 1; i < b->count - 1 && points[b->first + i][sort_axis] < half; i++)
	    ;
	n->first = b->first + i;
	n->count = b->count - i;
	b->count = i;
	Box_Measure(b);
	Box_Measure(n);
	num++;
    }
    for (i = 0; i < count - have; i++) {
	const box_t *b = &boxes[i < num ? i : 0];
	double w = 0, sum[3] = {0, 0, 0};
	int j;
	for (j = b->first; j < b->first + b->count; j++) {
	    w += points[j][0];
	    for (k = 0; k < 3; k++)
		sum[k] += points[j][0] * points[j][k + 1];
	}
	for (k = 0; k < 3; k++)
	    middle[have + i][k] = w > 0 ? (float)(sum[k] / w) : 0;
    }
    for (round = 0; round < 5; round++) {
	memset(sums, 0, sizeof(sums));
	for (i = 0; i < num_points; i++) {
	    const float *p = points[i];
	    float least = 1e30f;
	    int best = 0, j;
	    for (j = 0; j < count; j++) {
		const float r = p[1] - middle[j][0], g = p[2] - middle[j][1];
		const float b = p[3] - middle[j][2], d = r * r * 4 + g * g * 6 + b * b * 3;
		if (d < least) {
		    least = d;
		    best = j;
		}
	    }
	    sums[best][3] += p[0];
	    for (k = 0; k < 3; k++)
		sums[best][k] += p[0] * p[k + 1];
	}
	for (i = have; i < count; i++)
	    for (k = 0; k < 3 && sums[i][3] > 0; k++)
		middle[i][k] = (float)(sums[i][k] / sums[i][3]);
    }
}

static void
See(int r, int g, int b, float much)
{
    float *s;

    r = root[r > 255 ? 255 : r];
    g = root[g > 255 ? 255 : g];
    b = root[b > 255 ? 255 : b];
    s = seen[(r >> 3) << 10 | (g >> 3) << 5 | b >> 3];
    s[0] += much;
    s[1] += much * r;
    s[2] += much * g;
    s[3] += much * b;
}

/* What was seen, as points; what there is much of is not all there is */
static void
Points_Make(void)
{
    int i, k;

    num_points = 0;
    for (i = 0; i < 32768; i++)
	if (seen[i][0] > 0) {
	    float *p = points[num_points++];
	    for (k = 1; k < 4; k++)
		p[k] = seen[i][k] / seen[i][0];
	    p[0] = powf(seen[i][0], 0.6f);
	}
}

static byte
Unroot(float v)
{
    const float c = v * v / 255 + 0.5f;

    return (byte)(c < 0 ? 0 : c > 255 ? 255 : c);
}

/* What of the light each texture is seen in, by the 16 texels of a luxel */
static void
Level_Lights(const model_t *m, const texture_t *t, float *lights)
{
    int i, j;

    memset(lights, 0, (LIGHTS / 4) * sizeof(*lights));
    for (i = 0; i < m->numsurfaces; i++) {
	const msurface_t *s = &m->surfaces[i];
	const int size = ((s->extents[0] >> 4) + 1) * ((s->extents[1] >> 4) + 1);
	if (s->texinfo->texture != t)
	    continue;
	if (!s->samples || (s->flags & (SURF_DRAWTURB | SURF_DRAWSKY))) {
	    lights[s->samples || (s->flags & SURF_DRAWTURB) ? 8 : 15] += size;
	    continue;
	}
	for (j = 0; j < size; j++) {
	    const int sum = s->samples[j] * 264;
	    int row = hl_light ? hl_light[sum >> 8 > 255 ? 255 : sum >> 8] : sum;
	    row = (255 * 256 - row) >> 10;
	    lights[(row < 0 ? 0 : row > LIGHTS - 1 ? LIGHTS - 1 : row) >> 2] += 1;
	}
    }
}

void
HL_LevelColours(model_t *m)
{
    static float middle[COLOURS][3];
    static float lights[LIGHTS / 4];
    const byte *rgba, *raw;
    byte *map;
    int i, j, k, l, mark;

    if (!hl_owncolours)
	return;
    HL_UseLight(true);
    for (i = 0; i < 256; i++)
	root[i] = (byte)(sqrt(i / 255.0) * 255 + 0.5);
    for (l = 0; l <= LIGHTS; l++)
	for (i = 0; i < 256; i++) {
	    const int v = i * l >> 5;
	    lit[l][i] = root[v > 255 ? 255 : v] >> 2;
	}
    nearest = (byte *)Hunk_Alloc(CELLS * CELLS * CELLS);
    memset(nearest, COLOURS, CELLS * CELLS * CELLS);
    map = (byte *)Hunk_Alloc(LIGHTS * 256 + 4);
    mark = Hunk_LowMark();
    points = (float (*)[4])Hunk_Alloc(32768 * sizeof(*points));

    /* The greys and black, and what is nearest to all of the game's palette */
    for (i = 0; i < GREYS; i++)
	for (k = 0; k < 3; k++)
	    middle[i][k] = (float)root[i * 240 / (GREYS - 1)];
    memset(seen, 0, sizeof(seen));
    for (i = 0; i < 256 - 1; i++)
	See(host_basepal[i * 3], host_basepal[i * 3 + 1], host_basepal[i * 3 + 2], 1);
    for (i = 1; i < 9; i++)	/* its display is of this, more or less of it */
	See(255 * i / 8, 160 * i / 8, 0, 20);
    for (i = 1; i < 7; i++)	/* and a model may be of any */
	for (k = 40; k < 256; k += 50)
	    See(i & 1 ? k : k / 6, i & 2 ? k : k / 6, i & 4 ? k : k / 6, 12);
    Points_Make();
    Palette_Fit(middle, GREYS, FIXED);

    memset(seen, 0, sizeof(seen));
    for (i = 0; i < m->numtextures; i++) {
	const texture_t *t = m->textures[i];
	int much[256], size;
	if (!t || !(raw = HL_OwnAtLoad((const byte *)t + t->offsets[0], &rgba)))
	    continue;
	Level_Lights(m, t, lights);
	/* (the third of its pictures says as much, and is a 16th of it) */
	raw += t->offsets[2] - t->offsets[0];
	size = (int)((t->width >> 2) * (t->height >> 2));
	memset(much, 0, sizeof(much));
	for (j = 0; j < size; j++)
	    much[raw[j]]++;
	for (l = 0; l < LIGHTS / 4; l++) {
	    const int light = LIGHTS - 2 - l * 4;
	    if (!lights[l])
		continue;
	    for (j = 0; j < 256; j++) {
		const byte *c = rgba + j * 4;
		if (much[j] && c[3])
		    See(c[0] * light >> 5, c[1] * light >> 5, c[2] * light >> 5,
			lights[l] * much[j] / size);
	    }
	}
    }
    for (i = 0; i < hl_sky.sides; i++) {
	const int n = hl_sky.width[i] * hl_sky.height[i];
	for (j = 0; j < n; j += 7) {
	    const byte *c = hl_sky.rgb[i] + j * 3;
	    See(c[0], c[1], c[2], 2000.0f * 7 / n);
	}
    }
    Points_Make();
    if (num_points)
	Palette_Fit(middle, FIXED, COLOURS);
    else
	memset(middle + FIXED, 0, (COLOURS - FIXED) * sizeof(*middle));
    Hunk_FreeToLowMark(mark);
    points = NULL;

    for (i = 0; i < COLOURS; i++)
	for (k = 0; k < 3; k++) {
	    level_palette[i * 3 + k] = Unroot(middle[i][k]);
	    roots[i][k] = root[level_palette[i * 3 + k]];
	}
    memcpy(level_palette + COLOURS * 3, host_basepal + COLOURS * 3, 3);
    view_palette = level_palette;
    HL_LevelMap(level_map, host_basepal, COLOURS);
    level_map[255] = 255;
    view_map = level_map;
    Draw_ColourTables();

    /* The colormap of what has no table of its own */
    for (l = 0; l < LIGHTS; l++)
	for (i = 0; i < 256; i++) {
	    const byte *c = level_palette + i * 3;
	    const int n = LIGHTS - l;
	    map[l * 256 + i] = i == 255 || n == 32 ? (byte)i
		: Cell(lit[n][c[0]], lit[n][c[1]], lit[n][c[2]]);
	}
    vid.colormap = map;
    HL_ColourTextures(m);
    V_ResetPalette();
    if (g_rhi && g_rhi->notify_cache_invalidate)
	g_rhi->notify_cache_invalidate(NULL, -1);
}

void
HL_DropColours(void)
{
    int i;

    hl_owncolours = false;
    if (view_palette && view_palette != level_palette)
	return;
    for (i = 0; i < 256; i++)
	identity[i] = (byte)i;
    view_map = identity;
    if (!view_palette) {
	view_palette = host_basepal;
	return;
    }
    view_palette = host_basepal;
    vid.colormap = host_colormap;
    V_ResetPalette();
    if (g_rhi && g_rhi->notify_cache_invalidate)
	g_rhi->notify_cache_invalidate(NULL, -1);
}

/* (forget.h) */
void HL_PaletteForget(void)
{
   FORGET(view_palette);
   FORGET(view_map);
   FORGET(hl_owncolours);
   FORGET(identity);
   FORGET(level_palette);
   FORGET(level_map);
   FORGET(nearest);
   FORGET(num_points);
   FORGET(sort_axis);
}
