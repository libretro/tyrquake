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
/* halflife.c -- Half-Life's levels in Quake
 *
 * A Half-Life level (BSP version 30) is a Quake level but for this: each
 * texture has a palette of its own, or is kept in a WAD3 archive; light is
 * red, green and blue; the hulls are those of Half-Life's player.  How the
 * formats go was learnt from QuakeSpasm (gl_model.c, BSP29_VALVE), vkQuake
 * (WAD3) and FTEQW (hulls), all under the GPL.
 *
 * Everything that draws here works in Quake's palette, so a texture is
 * brought into it as it is loaded, away from the colours that ignore light.
 *
 * Half-Life's own game is not here: its source has a licence that does not
 * go with this one.  A level is played with Quake's rules, and has of its
 * entities what Quake has too.
 */

#include <ctype.h>
#include <math.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#include <compat/posix_string.h>
#include <streams/file_stream.h>
#include "forget.h"
#include "compat/strl.h"

#include "quakedef.h"
#include "client.h"
#include "cmd.h"
#include "common.h"
#include "console.h"
#include "halflife.h"
#include "host.h"
#include "server.h"
#include "sys.h"
#include "zone.h"

/* forward declarations */
int64_t rfread(void* buffer,
   size_t elem_size, size_t elem_count, RFILE* stream);
int rfclose(RFILE* stream);
int64_t rftell(RFILE* stream);
int64_t rfseek(RFILE* stream, int64_t offset, int origin);

#define HL_MAX_WADS     32
#define HL_TYP_MIPTEX   0x43
#define HL_FIRST_BRIGHT 224	/* from here on Quake's colours ignore light */
#define HL_HOLE         255
#define HL_TURB_SIZE    64	/* what the liquids' drawing takes */
#define HL_SKY_LAYER    128

typedef struct {
    int32_t filepos;
    int32_t disksize;
    int32_t size;
    char type;
    char compression;
    char pad1, pad2;
    char name[16];
} hl_lump_t;

typedef struct {
    RFILE *file;
    int64_t base;		/* of the archive in the file (a pack) */
    int length;
    int numlumps;
    hl_lump_t *lumps;
} hl_wad_t;

static hl_wad_t hl_wads[HL_MAX_WADS];
static int hl_numwads;
static char hl_skyname[64];

#define HL_OWNS 16384		/* a power of two */
typedef struct { const byte *data, *raw, *rgba, *lights; } hl_own_t;
static hl_own_t *hl_owns;	/* the level's, by where data is */
static int hl_numowns;

extern byte *host_basepal;

/*
================
The archives
================
*/
void
HL_CloseWads(void)
{
    int i;

    for (i = 0; i < hl_numwads; i++) {
	free(hl_wads[i].lumps);
	rfclose(hl_wads[i].file);
    }
    hl_numwads = 0;
}

static void
HL_OpenWad(const char *path)
{
    char name[MAX_QPATH];
    const char *base = path;
    const char *s;
    hl_wad_t *w;
    int32_t head[3];
    int i;

    /* (the path is that of the machine the level was made on) */
    for (s = path; *s; s++)
	if (*s == '/' || *s == '\\')
	    base = s + 1;
    if (!*base || hl_numwads == HL_MAX_WADS)
	return;
    strlcpy(name, base, sizeof(name));

    w = &hl_wads[hl_numwads];
    w->length = COM_FOpenFile(name, &w->file);
    if (!w->file) {
	for (i = 0; name[i]; i++)
	    name[i] = tolower((unsigned char)name[i]);
	w->length = COM_FOpenFile(name, &w->file);
    }
    if (!w->file) {
	Con_DPrintf("%s is not here: its textures are missing\n", name);
	return;
    }

    w->base = rftell(w->file);
    w->lumps = NULL;
    if (w->length >= (int)sizeof(head)
	&& rfread(head, 1, sizeof(head), w->file) == sizeof(head)
	&& !memcmp(head, "WAD3", 4)) {
	int count = LittleLong(head[1]);
	int ofs = LittleLong(head[2]);
	if (count > 0 && ofs >= 0 && ofs <= w->length
	    && count <= (w->length - ofs) / (int)sizeof(hl_lump_t)) {
	    size_t bytes = (size_t)count * sizeof(hl_lump_t);
	    w->lumps = (hl_lump_t *)malloc(bytes);
	    w->numlumps = count;
	    rfseek(w->file, w->base + ofs, SEEK_SET);
	    if (w->lumps
		&& (size_t)rfread(w->lumps, 1, bytes, w->file) != bytes) {
		free(w->lumps);
		w->lumps = NULL;
	    }
	}
    }
    if (!w->lumps) {
	Con_DPrintf("%s is not a texture archive\n", name);
	rfclose(w->file);
	return;
    }
    hl_numwads++;
}

void
HL_OpenWads(const char *entities)
{
    static char wads[4096];
    char key[32];
    const char *data = entities;
    char *s, *next;

    HL_CloseWads();
    wads[0] = 0;
    strlcpy(hl_skyname, "desert", sizeof(hl_skyname));
    memset(&hl_sky, 0, sizeof(hl_sky));
    hl_owns = (hl_own_t *)Hunk_Alloc(HL_OWNS * (int)sizeof(*hl_owns));
    hl_numowns = 0;

    /* the first entity is the level itself.  (COM_Parse cuts a value at
     * the size of its token, and a list of archives can be longer) */
    data = COM_Parse(data);
    while (data) {
	data = COM_Parse(data);
	if (!data || com_token[0] == '}')
	    break;
	strlcpy(key, com_token, sizeof(key));
	if (!strcmp(key, "wad")) {
	    size_t n = 0;
	    while (*data && *data != '"')
		data++;
	    if (*data)
		data++;
	    for (; *data && *data != '"'; data++)
		if (n + 1 < sizeof(wads))
		    wads[n++] = *data;
	    wads[n] = 0;
	    if (*data)
		data++;
	    continue;
	}
	data = COM_Parse(data);
	if (data && !strcmp(key, "skyname") && com_token[0])
	    strlcpy(hl_skyname, com_token, sizeof(hl_skyname));
    }

    for (s = wads; s; s = next) {
	next = strchr(s, ';');
	if (next)
	    *next++ = 0;
	if (*s)
	    HL_OpenWad(s);
    }
    if (!hl_numwads)
	HL_OpenWad("halflife.wad");
}

/* A texture out of the archives; the caller frees it. */
static miptex_t *
HL_ReadWadTexture(const char *name, int *size)
{
    int i, j;

    for (i = 0; i < hl_numwads; i++) {
	hl_wad_t *w = &hl_wads[i];
	for (j = 0; j < w->numlumps; j++) {
	    hl_lump_t *l = &w->lumps[j];
	    int pos = LittleLong(l->filepos);
	    int len = LittleLong(l->disksize);
	    byte *data;

	    if (l->type != HL_TYP_MIPTEX || l->compression
		|| strncasecmp(l->name, name, sizeof(l->name)))
		continue;
	    if (pos < 0 || len < (int)sizeof(miptex_t) || pos > w->length
		|| len > w->length - pos)
		continue;
	    data = (byte *)malloc(len);
	    if (!data)
		return NULL;
	    rfseek(w->file, w->base + pos, SEEK_SET);
	    if (rfread(data, 1, len, w->file) != len) {
		free(data);
		return NULL;
	    }
	    *size = len;
	    return (miptex_t *)data;
	}
    }
    return NULL;
}

/*
================
The colours
================
*/
static byte
HL_NearestColour(int r, int g, int b)
{
    const byte *pal = host_basepal;
    int i, best = 0, bestdist = 0x7fffffff;

    for (i = 0; i < HL_FIRST_BRIGHT; i++, pal += 3) {
	int dr = pal[0] - r;
	int dg = pal[1] - g;
	int db = pal[2] - b;
	int dist = dr * dr + dg * dg + db * db;
	if (dist < bestdist) {
	    bestdist = dist;
	    best = i;
	    if (!dist)
		break;
	}
    }
    return (byte)best;
}

void
HL_PaletteMap(byte *map, const byte *rgb, int colours)
{
    int i;

    for (i = 0; i < colours; i++, rgb += 3)
	map[i] = HL_NearestColour(rgb[0], rgb[1], rgb[2]);
}

/*
================
Light

By the settings that its config.cfg comes with: gamma 2.5, brightness 1, and
2.5 and 2 for what the light and the textures were made with.
================
*/
#define HL_GAMMA 2.5f
#define HL_TEXGAMMA 2.0f
#define HL_DARK 0.05f	/* (brightness 1) up to here is raised to an eighth */

cvar_t r_hl_light = { "r_hl_light", "1", true };
const unsigned short *hl_light;
static unsigned short hl_surflight[256], hl_modellight[256];

static float
HL_Bent(float light)
{
    float f = powf(light > 1 ? 1 : light, HL_GAMMA);

    f = f <= HL_DARK ? f / HL_DARK * 0.125f
	: 0.125f + (f - HL_DARK) / (1 - HL_DARK) * 0.875f;
    return powf(f, 1 / HL_GAMMA);
}

void
HL_UseLight(qboolean halflife)
{
    /* what a style of full light comes to there, Quake's (264) taken out */
    const float scale = powf(2, 1 / HL_GAMMA) * 256 / 255 / 256;
    int i;

    halflife = halflife && r_hl_light.value;
    hl_light = halflife ? hl_surflight : NULL;
    for (i = 0; i < 256 && halflife; i++) {
	hl_surflight[i] = (unsigned short)(HL_Bent(i * scale) * (128 << 8));
	hl_modellight[i] = (unsigned short)(HL_Bent(i / 255.0f) * 128 + 0.5f);
    }
}

int
HL_ModelLight(int light)
{
    return hl_light ? hl_modellight[light < 0 ? 0 : light > 255 ? 255 : light] : light;
}

void
HL_BendPalette(byte *out, const byte *rgb, int colours)
{
    int i;

    if (!r_hl_light.value) {
	memcpy(out, rgb, (size_t)colours * 3);
	return;
    }
    for (i = 0; i < colours * 3; i++)
	out[i] = (byte)(powf(rgb[i] / 255.0f, HL_TEXGAMMA / HL_GAMMA) * 255 + 0.5f);
}

static hl_own_t *
HL_FindOwn(const byte *data)
{
    unsigned at = (unsigned)(((size_t)data >> 4) * 2654435761u) & (HL_OWNS - 1);

    while (hl_owns[at].data && hl_owns[at].data != data)
	at = (at + 1) & (HL_OWNS - 1);
    return &hl_owns[at];
}

void
HL_KeepOwn(const byte *data, const byte *raw, const byte *rgba)
{
    hl_own_t *o;

    if (!hl_owns || hl_numowns >= HL_OWNS / 2)
	return;
    o = HL_FindOwn(data);
    if (!o->data)
	hl_numowns++;
    o->data = data;
    o->raw = raw;
    o->rgba = rgba;
}

const byte *
HL_OwnAtLoad(const byte *data, const byte **rgba)
{
    const hl_own_t *o;

    if (!hl_owns)
	return NULL;
    o = HL_FindOwn(data);
    *rgba = o->rgba;
    return o->raw;
}

const byte *
HL_Own(const byte *data, const byte **rgba)
{
    if (!cl.worldmodel || !cl.worldmodel->halflife)
	return NULL;
    return HL_OwnAtLoad(data, rgba);
}

const byte *
HL_Lights(const byte *data, const byte **raw, const byte **rgba)
{
    const hl_own_t *o;

    if (view_palette == host_basepal || !hl_owns)
	return NULL;
    o = HL_FindOwn(data);
    *raw = o->raw;
    *rgba = o->rgba;
    return o->lights;
}

/* A skin or a texture of what is loaded gets its table */
void
HL_KeepLights(const byte *data, int hole)
{
    hl_own_t *o = hl_owns ? HL_FindOwn(data) : NULL;

    if (o && o->data)
	o->lights = HL_LightTable(o->rgba, hole);
}

byte *
HL_OwnPalette(const byte *rgb, int hole)
{
    byte *rgba = (byte *)Hunk_Alloc(256 * 4);
    int i;

    for (i = 0; i < 256; i++) {
	memcpy(rgba + i * 4, rgb + i * 3, 3);
	rgba[i * 4 + 3] = i == hole ? 0 : 255;
    }
    return rgba;
}

/* A picture of the sky box as red, green and blue from the top row down,
 * or NULL; the caller frees it.  They are there in true colours, some only
 * with a palette of their own. */
static byte *
HL_ReadSkyPicture(const char *side, int *width, int *height)
{
    char name[128];
    RFILE *f;
    byte *in, *out = NULL;
    const byte *pal = NULL;
    int len, w = 0, h = 0, x, y, start = 0, bytes = 0, pitch = 0, down = 0;

    snprintf(name, sizeof(name), "gfx/env/%s%s.tga", hl_skyname, side);
    len = COM_FOpenFile(name, &f);
    if (!f) {
	snprintf(name, sizeof(name), "gfx/env/%s%s.bmp", hl_skyname, side);
	len = COM_FOpenFile(name, &f);
    }
    if (!f)
	return NULL;
    in = len > 54 ? (byte *)malloc(len) : NULL;
    if (in && rfread(in, 1, len, f) == len) {
	if (in[0] == 'B' && in[1] == 'M') {
	    /* (its size at 18 and 22, bits and no packing from 28 on) */
	    w = in[18] | (in[19] << 8);
	    h = in[22] | (in[23] << 8);
	    start = in[10] | (in[11] << 8);
	    pal = in + 14 + in[14];
	    pitch = (w + 3) & ~3;
	    if (in[28] == 8 && !in[30] && pal + 256 * 4 <= in + len)
		bytes = 1;
	} else if (in[2] == 2 && !in[1]) {
	    w = in[12] | (in[13] << 8);
	    h = in[14] | (in[15] << 8);
	    start = 18 + in[0];
	    bytes = in[16] == 24 ? 3 : in[16] == 32 ? 4 : 0;
	    pitch = w * bytes;
	    down = in[17] & 0x20;
	}
	if (bytes && w >= HL_TURB_SIZE && h >= HL_TURB_SIZE && w <= 2048 && h <= 2048
	    && start + pitch * h <= len)
	    out = (byte *)malloc((size_t)w * h * 3);
	if (out) {
	    for (y = 0; y < h; y++) {
		const byte *s = in + start + (size_t)(down ? y : h - 1 - y) * pitch;
		byte *d = out + (size_t)y * w * 3;
		for (x = 0; x < w; x++, s += bytes, d += 3) {
		    const byte *c = bytes == 1 ? pal + *s * 4 : s;
		    d[0] = c[2];
		    d[1] = c[1];
		    d[2] = c[0];
		}
	    }
	    *width = w;
	    *height = h;
	}
    }
    free(in);
    rfclose(f);
    return out;
}

hl_sky_t hl_sky;
const hl_skyside_t hl_skysides[HL_SKY_SIDES] = {
    { 1, 2, 0, -1, 1, 1 }, { 1, 2, 0, 1, 1, -1 }, { 0, 2, 1, 1, 1, 1 },
    { 0, 2, 1, -1, 1, -1 }, { 1, 0, 2, -1, -1, 1 }, { 1, 0, 2, -1, 1, -1 }
};

/* In Quake's colours, what one is off by handed to those beside it and
 * below: a sky is little else than one colour going over into another. */
static void
HL_DitherSky(byte *out, const byte *rgb, int w, int h)
{
    int *off = (int *)calloc((size_t)(w + 2) * 3 * 2, sizeof(int));
    int x, y, i;

    for (y = 0; y < h; y++) {
	int *here = off ? off + (y & 1) * (w + 2) * 3 : NULL;
	int *below = off ? off + (~y & 1) * (w + 2) * 3 : NULL;
	if (off)
	    memset(below, 0, (size_t)(w + 2) * 3 * sizeof(int));
	for (x = 0; x < w; x++, rgb += 3) {
	    int c[3];
	    const byte *got;
	    for (i = 0; i < 3; i++) {
		c[i] = rgb[i] + (off ? here[(x + 1) * 3 + i] / 16 : 0);
		c[i] = c[i] < 0 ? 0 : c[i] > 255 ? 255 : c[i];
	    }
	    *out = palmap2[c[0] >> 2][c[1] >> 2][c[2] >> 2];
	    got = view_palette + *out++ * 3;
	    for (i = 0; off && i < 3; i++) {
		const int d = c[i] - got[i];
		here[(x + 2) * 3 + i] += d * 7;
		below[x * 3 + i] += d * 3;
		below[(x + 1) * 3 + i] += d * 5;
		below[(x + 2) * 3 + i] += d;
	    }
	}
    }
    free(off);
}

static void
HL_LoadSkyBox(void)
{
    static const char *const names[HL_SKY_SIDES] = { "rt", "lf", "bk", "ft", "up", "dn" };
    int i;

    if (hl_sky.sides)
	return;			/* (a level can have the texture twice) */
    for (i = 0; i < HL_SKY_SIDES; i++) {
	int w, h;
	byte *rgb = HL_ReadSkyPicture(names[i], &w, &h);
	if (!rgb)
	    return;
	hl_sky.width[i] = w;
	hl_sky.height[i] = h;
	hl_sky.rgb[i] = (byte *)Hunk_Alloc(w * h * 3);
	hl_sky.data[i] = (byte *)Hunk_Alloc(w * h);
	memcpy(hl_sky.rgb[i], rgb, (size_t)w * h * 3);
	HL_DitherSky(hl_sky.data[i], rgb, w, h);
	free(rgb);
    }
    hl_sky.sides = HL_SKY_SIDES;
}

/* Where there is no box, Quake's sky, two layers of cloud on a dome, stands
 * in for it.  The picture straight up becomes the far one, mirrored so that it has no seams, and
 * nothing the near one; without the picture, the texture's mean colour. */
static texture_t *
HL_MakeSky(const miptex_t *mt, int mr, int mg, int mb)
{
    const int half = HL_SKY_LAYER / 2;
    texture_t *tx;
    byte *rgb, *dst;
    int x, y, i, j, w = 0, h = 0;
    byte flat = HL_NearestColour(mr, mg, mb);

    tx = (texture_t *)Hunk_Alloc(sizeof(*tx)
				 + 2 * HL_SKY_LAYER * HL_SKY_LAYER / 64 * 85);
    memcpy(tx->name, mt->name, sizeof(tx->name) - 1);
    memcpy(tx->name, "sky", 3);
    tx->width = 2 * HL_SKY_LAYER;
    tx->height = HL_SKY_LAYER;
    for (i = 0, j = sizeof(*tx); i < MIPLEVELS; i++) {
	tx->offsets[i] = j;
	j += (tx->width >> i) * (tx->height >> i);
    }

    dst = (byte *)(tx + 1);
    rgb = HL_ReadSkyPicture("up", &w, &h);
    for (y = 0; y < half; y++)
	for (x = 0; x < half; x++) {
	    byte c = flat;
	    if (rgb) {
		int x0 = x * w / half, x1 = (x + 1) * w / half;
		int y0 = y * h / half, y1 = (y + 1) * h / half;
		int r = 0, g = 0, b = 0, n = (x1 - x0) * (y1 - y0);
		for (j = y0; j < y1; j++)
		    for (i = x0; i < x1; i++) {
			const byte *s = rgb + ((size_t)j * w + i) * 3;
			r += s[0];
			g += s[1];
			b += s[2];
		    }
		c = HL_NearestColour(r / n, g / n, b / n);
	    }
	    for (j = 0; j < 2; j++)
		for (i = 0; i < 2; i++) {
		    int px = i ? HL_SKY_LAYER - 1 - x : x;
		    int py = j ? HL_SKY_LAYER - 1 - y : y;
		    dst[py * 2 * HL_SKY_LAYER + HL_SKY_LAYER + px] = c;
		}
	}
    free(rgb);
    return tx;
}

/* When the level's palette is there: what is not lit goes into it (water,
 * the sky), and what is gets its table */
void
HL_ColourTextures(model_t *world)
{
    byte map[256], rgb[256 * 3];
    const byte *raw, *rgba;
    int i, j, size;

    for (i = 0; i < world->numtextures; i++) {
	texture_t *t = world->textures[i];
	byte *data = t ? (byte *)t + t->offsets[0] : NULL;
	if (!t)
	    continue;
	size = (int)(t->width * t->height / 64 * 85);
	raw = HL_OwnAtLoad(data, &rgba);
	if (!raw) {
	    for (j = 0; j < size && !strncmp(t->name, "sky", 3); j++)
		data[j] = view_map[data[j]];
	    continue;
	}
	for (j = 0; j < 256; j++)
	    memcpy(rgb + j * 3, rgba + j * 4, 3);
	HL_LevelMap(map, rgb, 256);
	if (t->name[0] == '{')
	    map[HL_HOLE] = HL_HOLE;
	for (j = 0; j < size; j++)
	    data[j] = map[raw[j]];
	if (t->name[0] != '*')
	    HL_KeepLights(data, t->name[0] == '{' ? HL_HOLE : -1);
    }
    for (i = 0; i < hl_sky.sides; i++)
	HL_DitherSky(hl_sky.data[i], hl_sky.rgb[i], hl_sky.width[i], hl_sky.height[i]);
}

/*
================
HL_LoadTexture
================
*/
static texture_t *
HL_BuildTexture(const miptex_t *mt, int avail)
{
    const byte *base = (const byte *)mt;
    const byte *pal;
    byte map[256], colour[256 * 3], *own, *raw;
    texture_t *tx;
    unsigned ofs[MIPLEVELS];
    unsigned width, height, w, h, x, y, end;
    int i, colours, pixels;
    qboolean liquid = mt->name[0] == '!' || mt->name[0] == '*';
    qboolean fence = mt->name[0] == '{';

    width = (unsigned)LittleLong(mt->width);
    height = (unsigned)LittleLong(mt->height);
    if (!width || !height || width > 4096 || height > 4096
	|| (width & 15) || (height & 15))
	return NULL;
    for (i = 0; i < MIPLEVELS; i++) {
	ofs[i] = (unsigned)LittleLong(mt->offsets[i]);
	if (ofs[i] < sizeof(*mt) || ofs[i] > (unsigned)avail
	    || (width >> i) * (height >> i) > (unsigned)avail - ofs[i])
	    return NULL;
    }

    /* the palette comes after the smallest picture */
    end = ofs[MIPLEVELS - 1]
	+ (width >> (MIPLEVELS - 1)) * (height >> (MIPLEVELS - 1));
    if ((unsigned)avail - end < 2)
	return NULL;
    colours = base[end] | (base[end + 1] << 8);
    pal = base + end + 2;
    if (colours > 256)
	colours = 256;
    if ((unsigned)avail - end - 2 < (unsigned)colours * 3)
	return NULL;
    memset(colour, 0, sizeof(colour));
    HL_BendPalette(colour, pal, colours);
    pal = colour;
    memset(map, 0, sizeof(map));
    HL_PaletteMap(map, pal, colours);
    if (fence)
	map[HL_HOLE] = HL_HOLE;

    if (!strncasecmp(mt->name, "sky", 3)) {
	const byte *s = base + ofs[MIPLEVELS - 1];
	unsigned n = (width >> (MIPLEVELS - 1)) * (height >> (MIPLEVELS - 1));
	unsigned r = 0, g = 0, b = 0;
	for (x = 0; x < n; x++) {
	    const byte *c = pal + (s[x] < colours ? s[x] * 3 : 0);
	    r += colours ? c[0] : 0;
	    g += colours ? c[1] : 0;
	    b += colours ? c[2] : 0;
	}
	HL_LoadSkyBox();
	return HL_MakeSky(mt, r / n, g / n, b / n);
    }

    w = liquid ? HL_TURB_SIZE : width;
    h = liquid ? HL_TURB_SIZE : height;
    pixels = (int)(w * h / 64 * 85);
    tx = (texture_t *)Hunk_Alloc(sizeof(*tx) + pixels);
    own = raw = (byte *)Hunk_Alloc(pixels);
    HL_KeepOwn((const byte *)tx + sizeof(*tx), own,
	       HL_OwnPalette(colour, fence ? HL_HOLE : -1));
    memcpy(tx->name, mt->name, sizeof(tx->name) - 1);
    if (liquid) {
	tx->name[0] = '*';
	memcpy(tx->murk, pal + 9, 4);	/* (it has the last from the next colour) */
    }
    tx->width = w;
    tx->height = h;
    end = sizeof(*tx);
    for (i = 0; i < MIPLEVELS; i++) {
	const byte *s = base + ofs[i];
	unsigned sw = width >> i, sh = height >> i;
	byte *d = (byte *)tx + end;
	tx->offsets[i] = end;
	if (liquid) {
	    for (y = 0; y < (h >> i); y++)
		for (x = 0; x < (w >> i); x++) {
		    *raw = s[y * sh / (h >> i) * sw + x * sw / (w >> i)];
		    *d++ = map[*raw++];
		}
	} else {
	    for (x = 0; x < sw * sh; x++) {
		*raw++ = s[x];
		*d++ = map[s[x]];
	    }
	}
	end += (w >> i) * (h >> i);
    }
    return tx;
}

texture_t *
HL_LoadTexture(const miptex_t *mt, int avail)
{
    texture_t *tx = NULL;
    char name[17];

    memcpy(name, mt->name, 16);
    name[16] = 0;
    if (mt->offsets[0])
	tx = HL_BuildTexture(mt, avail);
    else {
	int size = 0;
	miptex_t *wt = HL_ReadWadTexture(name, &size);
	if (wt) {
	    tx = HL_BuildTexture(wt, size);
	    free(wt);
	}
    }
    if (!tx)
	Con_DPrintf("texture %s is missing\n", name);
    return tx;
}

/* A frame's place in its animation: 0-9 the main one, 10-19 the other,
 * or -1. */
static int
HL_AnimationFrame(const texture_t *tx)
{
    int c = tx->name[1];

    if (c >= '0' && c <= '9')
	return c - '0';
    c = toupper(c);
    return c >= 'A' && c <= 'J' ? c - 'A' + 10 : -1;
}

void
HL_CheckAnimations(texture_t **textures, int count)
{
    int i, j;

    for (i = 0; i < count; i++) {
	char rest[14];
	unsigned have = 0, main_, other;
	if (!textures[i] || textures[i]->name[0] != '+')
	    continue;
	strlcpy(rest, textures[i]->name + 2, sizeof(rest));
	for (j = 0; j < count; j++)
	    if (textures[j] && textures[j]->name[0] == '+'
		&& !strcmp(textures[j]->name + 2, rest)) {
		int frame = HL_AnimationFrame(textures[j]);
		have |= frame < 0 ? 1u << 31 : 1u << frame;
	    }
	/* (each run of frames starts at its first and has no gap) */
	main_ = have & 0x3ff;
	other = (have >> 10) & 0x3ff;
	if (!(have >> 31) && !(main_ & (main_ + 1)) && !(other & (other + 1)))
	    continue;
	for (j = 0; j < count; j++)
	    if (textures[j] && textures[j]->name[0] == '+'
		&& !strcmp(textures[j]->name + 2, rest))
		textures[j]->name[0] = '_';
    }
}

/*
================
HL_FixEntity
================
*/
void
HL_FixEntity(edict_t *ent)
{
    /* Seen, and passed through: what would break, turn or be pushed in
     * Half-Life must not stand in the way for good. */
    static const char *const seen[] = {
	"func_breakable", "func_pushable", "func_rotating",
	"func_door_rotating", "func_rot_button", "momentary_rot_button",
	"func_pendulum", "func_water", "func_conveyor", "func_tracktrain",
	"func_trackchange", "func_wall_toggle"
    };
    const char *name;
    int i, keep = ~0;

    if (!ent->v.classname)
	return;
    name = PR_GetString(ent->v.classname);
    for (i = 0; i < (int)(sizeof(seen) / sizeof(seen[0])); i++)
	if (!strcmp(name, seen[i])) {
	    ent->v.classname = PR_SetString("func_illusionary");
	    break;
	}

    /* The flags that leave a thing out of a skill are other flags there,
     * and so are those of doors (keys) and triggers (not by touch). */
    keep = ~(SPAWNFLAG_NOT_EASY | SPAWNFLAG_NOT_MEDIUM | SPAWNFLAG_NOT_HARD);
    if (!strcmp(name, "func_door"))
	keep = 1 | 4 | 32 | SPAWNFLAG_NOT_DEATHMATCH;
    else if (!strncmp(name, "trigger_", 8))
	keep = SPAWNFLAG_NOT_DEATHMATCH;
    /* (a way out that something else has to open) */
    if (!strcmp(name, "trigger_changelevel") && ((int)ent->v.spawnflags & 2))
	ent->v.classname = PR_SetString("info_null");
    ent->v.spawnflags = (float)((int)ent->v.spawnflags & keep);
}

/* (forget.h) */
void HL_TexturesForget(void)
{
   FORGET(hl_skyname);
   FORGET(hl_owns);
   FORGET(hl_numowns);
   FORGET(hl_light);
   FORGET(hl_surflight);
   FORGET(hl_modellight);
   FORGET(hl_sky);
}
