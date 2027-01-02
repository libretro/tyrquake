/* gpu_walls.c - the view for the GPU to fill (gpu_walls.h) */

#include <stddef.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#include "quakedef.h"
#include "d_local.h"
#include "r_local.h"
#include "gpu_walls.h"
#include "halflife.h"
#include "hl_api.h"
#include "hl_client.h"
#include "client.h"
#include "screen.h"

gpu_walls_t gpu_walls;
gpu_layer_t gpu_layer;

/* Which copy of the surface cache the GPU has, and which frame this is */
static unsigned walls_copy = 1, walls_frame = 1;

/* What wants the pixels in one frame does in the next as well, mostly: the
 * CPU draws so many from the start, before it is tried again */
#define WALLS_REST 7
static unsigned walls_rest;

extern surfcache_t *sc_base;
extern int sc_size;

/* Textures are as sharp as an upscaler would have them for as long as what is
 * seen of them fits the surface cache, and a frame does not build too many. */
static float walls_sharp = 1.0f;
static unsigned cache_seen;
extern byte palmap2[64][64][64];
extern unsigned d_8to24table[256];
extern surfcache_t *pcurrentcache;

/* The depth buffer that a model is drawn into while the GPU has the world's:
 * nothing is in it but what the open model has drawn, EMPTY elsewhere. */
#define EMPTY (-1)
static short *pixels_z, *world_z;
static byte *pixels_color;	/* and where its colours go */
static int pixels_width, pixels_height;

/* The tiles that the open model may have drawn to, and the rows of them */
#define TILE_W 64
#define TILE_H 16
#define TILES_ACROSS ((MAXWIDTH + TILE_W - 1) / TILE_W)
#define TILES_DOWN   ((MAXHEIGHT + TILE_H - 1) / TILE_H)
static byte tiles[TILES_DOWN][TILES_ACROSS];
static int tiles_first = TILES_DOWN, tiles_last = -1;
static unsigned tiles_pixels;	/* that are in them */

/* Textures that are kept after the surface cache, by where they are here */
#define MORE_TEXTURES 1024
static struct {
    const byte *from;
    unsigned at, frame;		/* and when it was asked for last */
} more[MORE_TEXTURES];
static unsigned num_more, more_used;
static unsigned short more_last[256];	/* where one was found, by its address */
static qboolean more_full;
#define SKY_BYTES (256 * 128)

/* Pixels that do something to what is there.  Where one comes to lie on
 * another they go one after the other, in as many layers; the scratch depth
 * buffer counts them. */
#define PUT_LAYERS 32
#define PUT_PIXELS (1 << 19)
typedef struct put_s {
    unsigned at, what, layer;
} put_t;
static put_t *put;
static unsigned num_put;
static qboolean put_full;

/* Sprites and pictures that wait: a row for each line from @y on, and what is
 * drawn under all of the ones it lies over is of an earlier layer */
#define LAID_MOST 1024
#define LAID_ROWS 32768
#define PARTICLE_LARGE 100	/* pixels */
typedef struct laid_s {
    short x0, x1, y0, y1;
    unsigned row, surf, layer;
} laid_t;
typedef struct laid_row_s {
    short u, count;
} laid_row_t;
static laid_t laid[LAID_MOST];
static laid_row_t *laid_rows;
static unsigned num_laid, num_laid_rows, laid_pieces;

static gpu_look_t *looks;	/* of the frame's models, GPU_MODELS */

/* Rows of models that light comes through wait too, for their layers */
#define VEIL_ROWS 32768
typedef struct veil_s {
    gpu_row_t row;
    unsigned layer;
} veil_t;
static veil_t *veil;
static unsigned num_veil;
static qboolean veil_full, rows_veil;

/* The first of the frame's pixels are the colormap's row for shadows */
#define PIXELS_FIRST (256 / sizeof(gpu_pixel_t))
#define SHADE_ROW 52

qboolean
GpuWalls_Init(int width, int height)
{
    GpuWalls_Shutdown();
    pixels_z = (short *)malloc((size_t)width * height * sizeof(*pixels_z));
    put      = (put_t *)malloc(PUT_PIXELS * sizeof(*put));
    looks    = (gpu_look_t *)malloc(GPU_MODELS * sizeof(*looks));
    laid_rows = (laid_row_t *)malloc(LAID_ROWS * sizeof(*laid_rows));
    veil     = (veil_t *)malloc(VEIL_ROWS * sizeof(*veil));
    if (!pixels_z || !put || !looks || !laid_rows || !veil) {
	GpuWalls_Shutdown();
	return false;
    }
    pixels_color = (byte *)calloc((size_t)width, height);
    if (!pixels_color) {
	GpuWalls_Shutdown();
	return false;
    }
    memset(pixels_z, 0xff, (size_t)width * height * sizeof(*pixels_z));
    pixels_width  = width;
    pixels_height = height;
    return true;
}

void
GpuWalls_Shutdown(void)
{
    GpuWalls_End();
    free(pixels_z);
    free(put);
    free(looks);
    free(laid_rows);
    free(veil);
    veil      = NULL;
    laid_rows = NULL;
    free(pixels_color);
    looks    = NULL;
    pixels_color = NULL;
    pixels_z = NULL;
    put      = NULL;
}

void
GpuWalls_Begin(const gpu_frame_t *frame)
{
    gpu_walls.f = *frame;
    if (more_full)
	num_more = more_used = 0;
    more_full = false;
    gpu_walls.num_pieces = gpu_walls.num_surfs = 0;
    gpu_walls.num_copies = gpu_walls.texels_used = 0;
    gpu_walls.num_pixels = PIXELS_FIRST;
    gpu_walls.num_queued = gpu_walls.num_overs = 0;
    gpu_walls.num_rows = gpu_walls.num_tris = gpu_walls.num_models = 0;
    gpu_walls.rows_queued = 0;
    gpu_walls.warp = gpu_walls.moves = false;
    gpu_walls.motion = 0;
    gpu_walls.jitter[0] = gpu_walls.jitter[1] = 0.0f;
    gpu_walls.sharp = 1.0f;
    gpu_walls.on = !walls_rest && pixels_z && vid.colormap;
    if (walls_rest)
	walls_rest--;
    if (!++walls_frame)
	walls_frame = 1;
    if (gpu_walls.on) {
	memcpy(gpu_walls.f.pixels, (const byte *)vid.colormap + SHADE_ROW * 256, 256);
	world_z = d_pzbuffer;
	D_SetZBuffer(pixels_z);
    }
}

void
GpuWalls_End(void)
{
    if (gpu_walls.on)
	D_SetZBuffer(world_z);
    gpu_walls.on = false;
}

/* The pieces so far are drawn before what comes now */
static void Put_Send(void);
static void Rows_Send(void);
static void Laid_Send(void);
static void Pixels_Send(void);

static void
Walls_Cut(void)
{
    if (gpu_walls.on && gpu_walls.num_pieces > gpu_walls.num_queued) {
	gpu_walls.f.queue_spans(gpu_walls.num_queued,
				gpu_walls.num_pieces - gpu_walls.num_queued);
	gpu_walls.num_queued = gpu_walls.num_pieces;
    }
}

/* (what is pending is either pieces, or pixels, or rows, or what
 * is laid over) */
void
GpuWalls_Cut(void)
{
    if (num_put)
	Put_Send();
    Rows_Send();
    Laid_Send();
    Walls_Cut();
}

void
GpuWalls_NewView(void)
{
    if (gpu_walls.on) {
	GpuWalls_Cut();
	gpu_walls.f.drop();
	gpu_walls.num_rows = gpu_walls.num_tris = gpu_walls.num_models = 0;
	gpu_walls.rows_queued = 0;
	gpu_walls.num_queued = 0;
	gpu_walls.num_pixels = PIXELS_FIRST;
    }
    gpu_walls.num_pieces = gpu_walls.num_surfs = 0;
}

byte *
GpuWalls_Picture(void)
{
    return pixels_color;
}

void
GpuWalls_Forget(void)
{
    GpuMotion_Forget();
    if (!++walls_copy)
	walls_copy = 1;
    num_more = more_used = 0;
    gpu_walls.num_copies = 0;
}

void
GpuWalls_Gone(const void *data, int size)
{
    const byte *start = (const byte *)data;
    unsigned i;

    for (i = 0; i < num_more; i++)
	if (more[i].from >= start && more[i].from < start + size) {
	    if (more[i].frame == walls_frame)
		GpuWalls_Wanted();	/* (while it is there) */
	    more[i].from = NULL;
	}
}

void
GpuWalls_BlockGoes(const surfcache_t *cache)
{
    if (gpu_walls.on && cache->gpu_frame == walls_frame)
	GpuWalls_Give();
}

static qboolean
Texels_Send(const byte *from, unsigned at, unsigned size)
{
    gpu_copy_t *c;

    if (gpu_walls.num_copies == GPU_WALL_COPIES
	|| size > gpu_walls.f.texels_size - gpu_walls.texels_used)
	return false;
    memcpy(gpu_walls.f.texels + gpu_walls.texels_used, from, size);
    c = &gpu_walls.copies[gpu_walls.num_copies++];
    c->from = gpu_walls.texels_used;
    c->to   = at;
    c->size = size;
    gpu_walls.texels_used += (size + 3) & ~3u;
    if (gpu_walls.texels_used > gpu_walls.f.texels_size)
	gpu_walls.texels_used = gpu_walls.f.texels_size;
    return true;
}

/* The block is in the GPU's copy when the frame is drawn */
static qboolean
Walls_Send(surfcache_t *cache, unsigned at, unsigned size)
{
    if (cache->gpu_copy == walls_copy)
	return true;
    if (!Texels_Send(cache->data, at, size))
	return false;
    cache->gpu_copy = walls_copy;
    return true;
}

/* A texture that is no surface: where the GPU has it, or ~0u */
static unsigned
More_Send(const byte *from, unsigned size)
{
    const unsigned base = ((unsigned)sc_size + 3) & ~3u;
    unsigned short *last = &more_last[((size_t)from >> 6 ^ (size_t)from >> 14) & 255];
    unsigned i;

    if (*last < num_more && more[*last].from == from) {
	more[*last].frame = walls_frame;
	return more[*last].at;
    }
    for (i = 0; i < num_more; i++)
	if (more[i].from == from) {
	    *last = (unsigned short)i;
	    more[i].frame = walls_frame;
	    return more[i].at;
	}
    if (num_more == MORE_TEXTURES || size > gpu_walls.f.more_texels - more_used) {
	more_full = true;	/* (all go when the CPU has drawn this frame) */
	return ~0u;
    }
    if (!Texels_Send(from, base + more_used, size))
	return ~0u;
    more[num_more].from = from;
    more[num_more].frame = walls_frame;
    more[num_more].at   = base + more_used;
    more_used += size;
    return more[num_more++].at;
}

static qboolean Walls_Whole(const espan_t *spans);

static qboolean
Walls_Spans(const espan_t *span)
{
    const unsigned surf = gpu_walls.num_surfs;
    gpu_piece_t *p = gpu_walls.f.pieces + gpu_walls.num_pieces;
    unsigned left = GPU_WALL_PIECES - gpu_walls.num_pieces;

    if (r_renderpass >= 3)
	return Walls_Whole(span);	/* (they may lie over one another) */
    if (num_put)
	Put_Send();
    Rows_Send();
    Laid_Send();
    for (; span; span = span->pnext) {
	const unsigned at = (unsigned)span->u | (unsigned)span->v << 16;
	const unsigned n = ((unsigned)span->count + GPU_WALL_PIECE - 1) / GPU_WALL_PIECE;
	unsigned i;

	if (n > left)
	    return false;	/* (none of them counts) */
	left -= n;
	for (i = 0; i < n; i++, p++) {
	    p->at     = at;
	    p->length = (unsigned)span->count | i << 16;
	    p->surf   = surf;
	}
    }
    gpu_walls.num_pieces = GPU_WALL_PIECES - left;
    gpu_walls.num_surfs++;
    return true;
}

static void
Walls_Depth(gpu_surf_t *s)
{
    s->zi_origin = d_ziorigin;
    s->zi_stepu  = d_zistepu;
    s->zi_stepv  = d_zistepv;
    s->zi_step   = (int)(d_zistepu * 0x8000 * 0x10000);
}

static void
Walls_Gradients(gpu_surf_t *s)
{
    Walls_Depth(s);
    s->sdivz[0]  = d_sdivzorigin;
    s->sdivz[1]  = d_sdivzstepu;
    s->sdivz[2]  = d_sdivzstepv;
    s->tdivz[0]  = d_tdivzorigin;
    s->tdivz[1]  = d_tdivzstepu;
    s->tdivz[2]  = d_tdivzstepv;
    s->sadjust   = sadjust;
    s->tadjust   = tadjust;
    s->bbextents = bbextents;
    s->bbextentt = bbextentt;
}

static qboolean
Walls_Liquid(const espan_t *spans, unsigned how, unsigned flags, unsigned table)
{
    gpu_surf_t *s;
    unsigned at;

    if (!gpu_walls.on)
	return false;
    at = More_Send((const byte *)cacheblock, TURB_TEX_SIZE * TURB_TEX_SIZE);
    if (at != ~0u && table != ~0u && gpu_walls.num_surfs < GPU_WALL_SURFS) {
	s = &gpu_walls.f.surfs[gpu_walls.num_surfs];
	Walls_Gradients(s);
	s->texels = at;
	s->width  = how;
	s->flags  = GPU_WALL_TURB | flags | gpu_walls.motion;
	s->table  = table;
	if (Walls_Spans(spans))
	    return true;
    }
    GpuWalls_Give();
    return false;
}

qboolean
GpuWalls_Turb(const espan_t *spans, int phase, int alpha, qboolean ztest)
{
    return Walls_Liquid(spans, (unsigned)phase | (unsigned)alpha << 8,
			ztest ? GPU_WALL_ZTEST : 0, 0);
}

qboolean
GpuWalls_OwnTurb(const espan_t *spans, int phase)
{
    if (!gpu_walls.on)
	return false;
    return Walls_Liquid(spans, (unsigned)phase | 255u << 8,
			GPU_WALL_ZTEST | GPU_WALL_TAB, More_Send(r_overtab, 65536));
}

void
GpuWalls_SkyChanged(void)
{
    unsigned i;

    for (i = 0; i < num_more; i++)
	if (more[i].from == skyoverlay)
	    more[i].from = NULL;
}

/* (see GpuMotion_*) */
#define MOTION_SKY 2u

qboolean
GpuWalls_Sky(const espan_t *spans)
{
    const qboolean box = cl.worldmodel && cl.worldmodel->halflife && hl_sky.sides;
    gpu_skybox_t *sides;
    gpu_sky_t *s;
    unsigned at = 0;
    int i;

    if (!gpu_walls.on)
	return false;
    if (gpu_walls.num_surfs + 2 > GPU_WALL_SURFS)
	at = ~0u;
    else if (!box)
	at = More_Send(skyoverlay, SKY_BYTES);
    else {
	sides = (gpu_skybox_t *)&gpu_walls.f.surfs[gpu_walls.num_surfs + 1];
	for (i = 0; i < 6 && at != ~0u; i++) {
	    const int w = hl_sky.width[i], h = hl_sky.height[i];

	    at = More_Send(hl_sky.data[i], (unsigned)(w * h));
	    sides->texels[i] = at;
	    sides->size[i]   = (unsigned)w | (unsigned)h << 16;
	}
    }
    if (at == ~0u) {
	GpuWalls_Give();
	return false;
    }
    s = (gpu_sky_t *)&gpu_walls.f.surfs[gpu_walls.num_surfs];
    VectorCopy(vpn, s->vpn);
    VectorCopy(vright, s->vright);
    VectorCopy(vup, s->vup);
    s->xcenter  = xcenter;
    s->ycenter  = ycenter;
    s->xscale   = xscale;
    s->yscale   = yscale;
    s->speed[0] = skytime * skyspeed;
    s->speed[1] = s->speed[0] * 2.0f;
    s->texels   = at;
    s->flags    = GPU_WALL_SKY | (box ? GPU_WALL_BOX : 0)
	| (gpu_walls.moves ? MOTION_SKY << 24 : 0);
    s->zi_origin = d_ziorigin;
    s->zi_stepu  = d_zistepu;
    s->zi_stepv  = d_zistepv;
    if (Walls_Spans(spans)) {
	gpu_walls.num_surfs += box;
	return true;
    }
    GpuWalls_Give();
    return false;
}

static qboolean
Walls_Block(const espan_t *spans, surfcache_t *cache, unsigned flags, int over,
	    unsigned table, unsigned look)
{
    gpu_surf_t *s;
    const unsigned at = (unsigned)(cache->data - (byte *)sc_base);

    if (over < 0 || table == ~0u || gpu_walls.num_surfs == GPU_WALL_SURFS
	|| !Walls_Send(cache, at, cache->width * ((unsigned)(bbextentt >> 16) + 1)))
	goto full;

    s = &gpu_walls.f.surfs[gpu_walls.num_surfs];
    Walls_Gradients(s);
    s->texels    = at;
    s->width     = cache->width;
    s->flags     = flags | gpu_walls.motion;
    s->over      = (unsigned)over;
    s->table     = table;
    s->look      = look;
    if (!Walls_Spans(spans))
	goto full;
    if (cache->gpu_frame != walls_frame)
	cache_seen += (unsigned)cache->size;
    cache->gpu_frame = walls_frame;
    return true;
full:
    GpuWalls_Give();
    return false;
}

qboolean
GpuWalls_Surface(const espan_t *spans, surfcache_t *cache, qboolean dither)
{
    return gpu_walls.on
	&& Walls_Block(spans, cache, dither ? GPU_WALL_DITHER : 0, 0, 0, 0);
}

qboolean
GpuWalls_Fence(const espan_t *spans, surfcache_t *cache)
{
    return gpu_walls.on && Walls_Block(spans, cache, GPU_WALL_FENCE, 0, 0, 0);
}

qboolean
GpuWalls_Glass(const espan_t *spans, surfcache_t *cache, const hl_look_t *look)
{
    return gpu_walls.on
	&& Walls_Block(spans, cache, GPU_WALL_GLASS, D_GlassOver(look),
		       More_Send(&palmap2[0][0][0], sizeof(palmap2)),
		       look->alpha | (unsigned)look->rendermode << 8);
}

int
GpuWalls_OverFor(const byte *key, void (*make)(gpu_over_t *over))
{
    static byte keys[GPU_OVERS][8];
    static unsigned last;
    unsigned i;

    if (last < gpu_walls.num_overs && !memcmp(keys[last], key, 8))
	return (int)last;
    for (i = 0; i < gpu_walls.num_overs; i++)
	if (!memcmp(keys[i], key, 8))
	    return (int)(last = i);
    if (i == GPU_OVERS)
	return -1;
    memcpy(keys[i], key, 8);
    make(&gpu_walls.over[i]);
    gpu_walls.num_overs++;
    return (int)(last = i);
}

qboolean
GpuWalls_Plain(const espan_t *spans, int color)
{
    gpu_surf_t *s;

    if (!gpu_walls.on)
	return false;
    if (gpu_walls.num_surfs < GPU_WALL_SURFS) {
	s = &gpu_walls.f.surfs[gpu_walls.num_surfs];
	Walls_Depth(s);
	s->texels = (unsigned)color & 255;
	s->width  = 0;
	s->flags  = GPU_WALL_PLAIN;
	if (Walls_Spans(spans))
	    return true;
    }
    GpuWalls_Give();
    return false;
}

/* What waits is handed over, a layer at a time */
static void
Laid_Send(void)
{
    static unsigned next[LAID_MOST];	/* of a layer, the one after this */
    static unsigned first[LAID_MOST], last[LAID_MOST];
    const unsigned num = num_laid;
    unsigned i, k, layers = 0;

    if (!num)
	return;
    num_laid = num_laid_rows = laid_pieces = 0;
    Walls_Cut();
    for (i = 0; i < num; i++) {
	const unsigned l = laid[i].layer;

	next[i] = LAID_MOST;
	if (l == layers)
	    first[layers++] = i;	/* (there is one of each before it) */
	else
	    next[last[l]] = i;
	last[l] = i;
    }
    for (k = 0; k < layers && gpu_walls.on; k++) {
	gpu_piece_t *p = gpu_walls.f.pieces + gpu_walls.num_pieces;

	for (i = first[k]; i != LAID_MOST; i = next[i]) {
	    const laid_t *l = &laid[i];
	    const laid_row_t *r = &laid_rows[l->row];
	    int y, x;

	    for (y = l->y0; y < l->y1; y++, r++)
		for (x = 0; x * GPU_WALL_PIECE < r->count; x++, p++) {
		    p->at     = (unsigned)r->u | (unsigned)y << 16;
		    p->length = (unsigned)r->count | (unsigned)x << 16;
		    p->surf   = l->surf;
		}
	}
	gpu_walls.num_pieces = (unsigned)(p - gpu_walls.f.pieces);
	Walls_Cut();
    }
}

/* The next of them, with its rows yet to come; NULL: there is no room */
static laid_t *
Laid_Next(int x0, int x1, int y0, int y1)
{
    const unsigned rows = (unsigned)(y1 - y0);
    const unsigned pieces = rows * ((unsigned)(x1 - x0) / GPU_WALL_PIECE + 1);
    laid_t *l;

    if (num_put)
	Put_Send();
    if (tiles_last >= 0)
	Pixels_Send();
    Rows_Send();
    if (num_laid == LAID_MOST || num_laid_rows + rows > LAID_ROWS)
	Laid_Send();
    if (!gpu_walls.on || gpu_walls.num_surfs == GPU_WALL_SURFS || rows > LAID_ROWS
	|| gpu_walls.num_pieces + laid_pieces + pieces > GPU_WALL_PIECES)
	return NULL;
    laid_pieces += pieces;	/* (or more than it comes to) */
    l = &laid[num_laid];
    l->x0    = (short)x0;
    l->x1    = (short)x1;
    l->y0    = (short)y0;
    l->y1    = (short)y1;
    l->row   = num_laid_rows;
    l->surf  = gpu_walls.num_surfs;
    l->layer = 0;
    return l;
}

/* Its rows are there: what does it lie over? */
static void
Laid_Done(laid_t *l)
{
    const laid_row_t *rows = laid_rows + l->row - l->y0;
    unsigned i;
    int y;

    for (i = 0; i < num_laid; i++) {
	const laid_t *a = &laid[i];
	const laid_row_t *under = laid_rows + a->row - a->y0;
	const int end = qmin(a->y1, l->y1);

	if (a->layer < l->layer || a->x0 >= l->x1 || a->x1 <= l->x0)
	    continue;
	for (y = qmax(a->y0, l->y0); y < end; y++)
	    if (rows[y].count > 0 && under[y].count > 0
		&& rows[y].u < under[y].u + under[y].count
		&& under[y].u < rows[y].u + rows[y].count) {
		l->layer = a->layer + 1;
		break;
	    }
    }
    num_laid++;
    num_laid_rows += (unsigned)(l->y1 - l->y0);
    gpu_walls.num_surfs++;
}

/* A surface of which there is a span for each line, from the last on */
static qboolean
Walls_Whole(const espan_t *spans)
{
    const espan_t *p, *first = spans;
    int x0 = MAXWIDTH, x1 = 0;
    laid_row_t *r;
    laid_t *l;

    for (p = spans; p; first = p, p = p->pnext) {
	if (p != spans && p->v >= first->v)
	    return false;
	x0 = qmin(x0, p->u);
	x1 = qmax(x1, p->u + p->count);
    }
    l = Laid_Next(x0, x1, first->v, spans->v + 1);
    if (!l)
	return false;
    r = &laid_rows[l->row];
    memset(r, 0, (size_t)(l->y1 - l->y0) * sizeof(*r));
    for (p = spans; p; p = p->pnext) {
	r[p->v - l->y0].u     = (short)p->u;
	r[p->v - l->y0].count = (short)p->count;
    }
    Laid_Done(l);
    return true;
}

qboolean
GpuWalls_Sprite(const sspan_t *spans, int height, int over)
{
    const sspan_t *p;
    unsigned at, table = 0;
    int x0 = MAXWIDTH, x1 = 0;
    laid_row_t *r;
    gpu_surf_t *s;
    laid_t *l;

    if (!gpu_walls.on || over < 0)
	return false;
    for (p = spans; p->count != DS_SPAN_LIST_END; p++)
	if (p->count > 0) {
	    x0 = qmin(x0, p->u);
	    x1 = qmax(x1, p->u + p->count);
	}
    if (x0 >= x1)
	return true;
    at = More_Send((const byte *)cacheblock, (unsigned)(cachewidth * height));
    if (r_spritelook.mode != SPRITE_SOLID)
	table = More_Send(&palmap2[0][0][0], sizeof(palmap2));
    if (at == ~0u || table == ~0u
	|| !(l = Laid_Next(x0, x1, spans->v, spans->v + (int)(p - spans))))
	return false;
    r = &laid_rows[l->row];
    for (p = spans; p->count != DS_SPAN_LIST_END; p++, r++) {
	r->u     = (short)p->u;
	r->count = (short)qmax(p->count, 0);
    }
    s = &gpu_walls.f.surfs[l->surf];
    Walls_Gradients(s);
    s->texels = at;
    s->width  = (unsigned)cachewidth;
    s->flags  = GPU_WALL_SPRITE | (r_spritelook.mode == SPRITE_SOLID ? 0 : GPU_WALL_GLASS)
	| (r_spritelook.mode == SPRITE_ADD ? GPU_WALL_ADDS : 0)
	| (r_spritelook.mode >= SPRITE_COVER ? GPU_WALL_COVER : 0)
	/* (what light comes through goes its way where it hides half) */
	| (r_spritelook.mode == SPRITE_MIX && r_spritelook.alpha < 128 ? 0 : gpu_walls.motion);
    s->over   = (unsigned)over;
    s->table  = table;
    s->look   = (unsigned)r_spritelook.alpha | (unsigned)r_spritelook.color[0] << 8
	| (unsigned)r_spritelook.color[1] << 16 | (unsigned)r_spritelook.color[2] << 24;
    Laid_Done(l);
    return true;
}

qboolean
GpuWalls_Particle(int u, int v, int wide, int high, int color, int z)
{
    unsigned table;
    laid_row_t *r;
    gpu_surf_t *s;
    laid_t *l;
    int y;

    /* A small one is less as pixels, but goes with the large before it */
    if (!gpu_walls.on || (!num_laid && wide * high < PARTICLE_LARGE))
	return false;
    table = More_Send(r_tinttab, 65536);
    if (table == ~0u || !(l = Laid_Next(u, u + wide, v, v + high)))
	return false;
    r = &laid_rows[l->row];
    for (y = 0; y < high; y++, r++) {
	r->u     = (short)u;
	r->count = (short)wide;
    }
    s = &gpu_walls.f.surfs[l->surf];
    s->zi_step = z;
    s->texels  = (unsigned)color & 255;
    s->flags   = GPU_WALL_PLAIN | GPU_WALL_TAB;
    s->table   = table;
    Laid_Done(l);
    return true;
}

qboolean
GpuWalls_Part(const gpu_part_t *part)
{
    unsigned at = ~0u, table;
    laid_row_t *r;
    gpu_surf_t *s;
    laid_t *l;
    int y;

    if (!gpu_walls.on || part->over < 0)
	return false;
    if (part->texels)
	at = More_Send(part->texels, (unsigned)(part->width * part->height));
    table = More_Send(&palmap2[0][0][0], sizeof(palmap2));
    if ((part->texels && at == ~0u) || table == ~0u
	|| !(l = Laid_Next(part->u, part->end, part->v, part->down)))
	return false;
    r = &laid_rows[l->row];
    for (y = part->v; y < part->down; y++, r++) {
	r->u     = (short)part->u;
	r->count = (short)(part->end - part->u);
    }
    s = &gpu_walls.f.surfs[l->surf];
    memset(s, 0, sizeof(*s));
    s->zi_step   = part->scale;
    s->sadjust   = part->x;
    s->tadjust   = part->y;
    s->bbextents = part->first;
    s->texels    = at;
    s->width     = (unsigned)part->width;
    s->flags     = GPU_WALL_PART;
    s->over      = (unsigned)part->over;
    s->table     = table;
    Laid_Done(l);
    return true;
}

static unsigned
Pixels_Left(void)
{
    return gpu_walls.f.pixels_size - gpu_walls.num_pixels;
}

void
GpuPixels_Begin(int x0, int y0, int x1, int y1)
{
    unsigned added = 0;
    int x, y;

    if (!gpu_walls.on)
	return;
    if (num_put)
	Put_Send();
    Rows_Send();
    Laid_Send();
    x0 = qmax(x0, 0) / TILE_W;
    y0 = qmax(y0, 0) / TILE_H;
    x1 = (qmin(x1, pixels_width) + TILE_W - 1) / TILE_W;
    y1 = (qmin(y1, pixels_height) + TILE_H - 1) / TILE_H;
    if (x0 >= x1 || y0 >= y1)
	return;
    for (y = y0; y < y1; y++)
	for (x = x0; x < x1; x++)
	    added += !tiles[y][x];
    if (added) {
	added *= TILE_W * TILE_H;
	if (r_dowarp || tiles_pixels + added > Pixels_Left()) {
	    GpuWalls_Give();
	    return;
	}
	tiles_pixels += added;
	for (y = y0; y < y1; y++)
	    memset(&tiles[y][x0], 1, (size_t)(x1 - x0));
    }
    tiles_first = qmin(tiles_first, y0);
    tiles_last  = qmax(tiles_last, y1 - 1);
}

/* What a row of a tile has, and the depth buffer empty again */
static gpu_pixel_t *
Pixels_Row(gpu_pixel_t *p, int x, int y, int end)
{
    short *z = pixels_z + y * pixels_width;
    const byte *pix = (const byte *)d_viewbuffer + d_scantable[y];

    for (; x < end; x++) {
	if (x + 4 <= end) {
	    uint32_t four[2];

	    memcpy(four, z + x, sizeof(four));
	    if ((four[0] & four[1]) == 0xffffffffu) {
		x += 3;
		continue;
	    }
	}
	if (z[x] == EMPTY)
	    continue;
	if (z[x] >= 0) {
	    p->at   = (unsigned)x | (unsigned)y << 16;
	    p->what = pix[x] | (unsigned)z[x] << 16;
	    p++;
	}
	z[x] = EMPTY;
    }
    return p;
}

/* The model that was drawn is handed over */
static void
Pixels_Send(void)
{
    const unsigned first = gpu_walls.num_pixels;
    gpu_pixel_t *p = gpu_walls.f.pixels + first;
    int x, y, row;

    for (y = tiles_first; y <= tiles_last; y++)
	for (x = 0; x < TILES_ACROSS; x++) {
	    int end = x;

	    while (end < TILES_ACROSS && tiles[y][end])
		tiles[y][end++] = 0;
	    if (end == x)
		continue;
	    for (row = y * TILE_H; row < qmin((y + 1) * TILE_H, pixels_height); row++)
		p = Pixels_Row(p, x * TILE_W, row, qmin(end * TILE_W, pixels_width));
	    x = end;
	}
    tiles_first  = TILES_DOWN;
    tiles_last   = -1;
    tiles_pixels = 0;
    gpu_walls.num_pixels = (unsigned)(p - gpu_walls.f.pixels);
    if (gpu_walls.num_pixels > first) {
	GpuWalls_Cut();
	gpu_walls.f.queue_pixels(first, gpu_walls.num_pixels - first);
    }
}

/* The pixels of a layer are of one dispatch: they are sorted by it */
static void
Put_Send(void)
{
    unsigned count[PUT_LAYERS], at[PUT_LAYERS];
    unsigned i, next = gpu_walls.num_pixels;

    memset(count, 0, sizeof(count));
    for (i = 0; i < num_put; i++)
	count[put[i].layer]++;
    for (i = 0; i < PUT_LAYERS; i++) {
	at[i] = next;
	next += count[i];
    }
    for (i = 0; i < num_put; i++) {
	const unsigned u = put[i].at & 2047, v = put[i].at >> 16 & 2047;
	gpu_pixel_t *p = gpu_walls.f.pixels + at[put[i].layer]++;

	p->at   = put[i].at;
	p->what = put[i].what;
	pixels_z[v * pixels_width + u] = EMPTY;
    }
    num_put = 0;
    put_full = false;
    Walls_Cut();
    for (i = 0; i < PUT_LAYERS && count[i]; i++) {
	gpu_walls.f.queue_pixels(gpu_walls.num_pixels, count[i]);
	gpu_walls.num_pixels += count[i];
    }
}

static qboolean
Put_Fits(unsigned count)
{
    if (tiles_last >= 0)
	Pixels_Send();
    Rows_Send();
    Laid_Send();
    if (put_full || num_put + count > PUT_PIXELS)
	Put_Send();
    return count <= PUT_PIXELS && num_put + count <= Pixels_Left();
}

qboolean
GpuPixels_Room(int count, unsigned what)
{
    unsigned at = 0;

    if (!gpu_walls.on)
	return false;
    switch (what & GPU_PIXEL_WHAT) {
	case GPU_PIXEL_TINT:
	    at = gpu_walls.tint_at = More_Send(r_tinttab, 65536);
	    break;
	case GPU_PIXEL_OVER:
	    at = gpu_walls.over_at = More_Send(r_overtab, 65536);
	    break;
	case GPU_PIXEL_BLEND:
	    at = gpu_walls.colours_at = More_Send(&palmap2[0][0][0], sizeof(palmap2));
	    break;
    }
    return at != ~0u && Put_Fits((unsigned)count);
}

void
GpuPixels_Put(int x, int y, unsigned what, int z, int over)
{
    put_t *p;
    int layer;

    if (z < 0)
	return;			/* (what is there never is) */
    if ((put_full || num_put == PUT_PIXELS || num_put == Pixels_Left())
	&& !Put_Fits(1)) {
	walls_rest = WALLS_REST;
	return;
    }
    layer    = ++pixels_z[y * pixels_width + x];
    p        = &put[num_put++];
    p->at    = (unsigned)x | (unsigned)y << 16
	     | ((unsigned)over & 31) << 11 | (unsigned)over >> 5 << 27;
    p->what  = what | (unsigned)z << 16;
    p->layer = (unsigned)layer;
    if (layer == PUT_LAYERS - 1)
	put_full = true;
}

qboolean
GpuPixels_Shade(int x, int y, int count, float zi, float zi_step)
{
    if (!gpu_walls.on)
	return false;
    if (!GpuPixels_Room(count, GPU_PIXEL_DARKEN)) {
	GpuWalls_Give();
	return false;
    }
    for (; count > 0; count--, x++, zi += zi_step)
	GpuPixels_Put(x, y, GPU_PIXEL_DARKEN, (short)(zi * (float)0x8000), 0);
    return true;
}

void
GpuPixels_End(void)
{
    if (gpu_walls.on && tiles_last >= 0)
	Pixels_Send();
}

static void
Veil_Send(void)
{
    unsigned count[PUT_LAYERS], at[PUT_LAYERS];
    unsigned i, next = gpu_walls.num_rows;

    memset(count, 0, sizeof(count));
    for (i = 0; i < num_veil; i++)
	count[veil[i].layer]++;
    for (i = 0; i < PUT_LAYERS; i++) {
	at[i] = next;
	next += count[i];
    }
    for (i = 0; i < num_veil; i++) {
	const gpu_row_t *r = &veil[i].row;

	gpu_walls.f.rows[at[veil[i].layer]++] = *r;
	memset(pixels_z + (r->at >> 16) * pixels_width + (r->at & 0xffff), 0xff,
	       (r->length & 255) * sizeof(*pixels_z));
    }
    num_veil  = 0;
    veil_full = false;
    Walls_Cut();
    for (i = 0; i < PUT_LAYERS && count[i]; i++) {
	gpu_walls.f.queue_veils(gpu_walls.num_rows, count[i]);
	gpu_walls.num_rows += count[i];
    }
    gpu_walls.rows_queued = gpu_walls.num_rows;
}

static void
Rows_Send(void)
{
    const unsigned first = gpu_walls.rows_queued;

    if (num_veil) {
	Veil_Send();
	return;
    }
    if (gpu_walls.num_rows == first)
	return;
    Walls_Cut();
    gpu_walls.rows_queued = gpu_walls.num_rows;
    gpu_walls.f.queue_rows(first, gpu_walls.num_rows - first);
}

qboolean
GpuRows_Model(const gpu_look_t *look)
{
    gpu_look_t *l = &looks[gpu_walls.num_models];
    gpu_model_t *m = &l->m;

    if (!gpu_walls.on)
	return false;
    if (gpu_walls.num_models && !memcmp(look, l - 1, offsetof(gpu_model_t, skin))
	&& look->skin == l[-1].skin && look->colormap == l[-1].colormap
	&& look->m.size == l[-1].m.size && look->m.width == l[-1].m.width
	&& look->m.over == l[-1].m.over
	&& !memcmp(&look->m.fullbrights, &l[-1].m.fullbrights,
		   offsetof(gpu_model_t, specular) - offsetof(gpu_model_t, fullbrights)))
	return true;		/* another part of it */
    if (gpu_walls.num_models == GPU_MODELS)
	return false;
    *l = *look;
    m->skin     = More_Send(l->skin, l->m.size + 1);
    m->colormap = m->skin == ~0u ? ~0u : More_Send(l->colormap, 64 * 256);
    if (m->colormap == ~0u)
	return false;
    if (m->flags & GPU_MODEL_RGB) {
	m->palette = More_Send((m->flags & GPU_MODEL_OWN) ? l->colors
				: (const byte *)d_8to24table, 1024);
	m->palmap  = More_Send(&palmap2[0][0][0], sizeof(palmap2));
	if (m->palette == ~0u || m->palmap == ~0u)
	    return false;
    }
    if (m->flags & GPU_MODEL_MIX)
	m->palmap = More_Send(&palmap2[0][0][0], sizeof(palmap2));
    if (m->flags & GPU_MODEL_VEIL)
	m->table = More_Send((m->flags & GPU_MODEL_TINT) ? r_tinttab : r_overtab, 65536);
    if (m->palmap == ~0u || m->table == ~0u)
	return false;
    if (m->flags & GPU_MODEL_SHINE) {
	m->specular = More_Send((const byte *)l->specular, 1024);
	if (m->specular == ~0u)
	    return false;
    }
    gpu_walls.f.models[gpu_walls.num_models++] = *m;
    return true;
}

qboolean
GpuRows_Tri(int rows, const gpu_tri_t *tri)
{
    gpu_tri_t *t;

    if (!gpu_walls.on || gpu_walls.num_tris == GPU_TRIS
	|| rows > (int)(GPU_ROWS - gpu_walls.num_rows - num_veil) || rows > VEIL_ROWS)
	return false;
    if (num_put)
	Put_Send();
    if (tiles_last >= 0)
	Pixels_Send();
    Laid_Send();
    rows_veil = (looks[gpu_walls.num_models - 1].m.flags & GPU_MODEL_LAID) != 0;
    if (rows_veil ? gpu_walls.num_rows > gpu_walls.rows_queued || veil_full
			|| num_veil + (unsigned)rows > VEIL_ROWS : num_veil)
	Rows_Send();
    t  = &gpu_walls.f.tris[gpu_walls.num_tris++];
    *t = *tri;
    t->model = gpu_walls.num_models - 1;
    return true;
}

gpu_row_t *
GpuRows_Next(int u, int v, int count)
{
    gpu_row_t *r;

    if (rows_veil) {
	/* It lies over all that any of its pixels has had so far */
	short *z = pixels_z + v * pixels_width + u;
	int i, last = EMPTY;

	for (i = 0; i < count; i++)
	    last = qmax(last, z[i]);
	last++;
	for (i = 0; i < count; i++)
	    z[i] = (short)last;
	if (last == PUT_LAYERS - 1)
	    veil_full = true;
	veil[num_veil].layer = (unsigned)last;
	r = &veil[num_veil++].row;
    } else
	r = &gpu_walls.f.rows[gpu_walls.num_rows++];
    r->at     = (unsigned)u | (unsigned)v << 16;
    r->length = (unsigned)count | (gpu_walls.num_tris - 1) << 8;
    return r;
}

void
GpuWalls_DrawRows(unsigned first, unsigned count)
{
    unsigned i;

    for (i = first; i < first + count; i++) {
	const gpu_row_t *r = &gpu_walls.f.rows[i];
	const gpu_tri_t *t = &gpu_walls.f.tris[r->length >> 8];

	D_PolysetRow(r, t, &looks[t->model]);
    }
}

/* Where a texture that is no surface is here */
static const byte *
More_From(unsigned at)
{
    static unsigned last;
    unsigned i;

    if (last < num_more && more[last].at == at && more[last].from)
	return more[last].from;
    for (i = 0; i < num_more; i++)
	if (more[i].at == at && more[i].from)
	    return more[last = i].from;
    return NULL;
}

/* A liquid as it was handed over (Turbulent8 has the time from cl.time) */
static void
Walls_DrawTurb(const gpu_surf_t *s, espan_t *span)
{
    const int alpha = r_turb_alpha, mode = r_turb_blendmode, ztest = r_turb_ztest;

    cacheblock = (pixel_t *)More_From(s->texels);
    if (!cacheblock)
	return;
    r_turb_alpha     = (int)(s->width >> 8);
    r_turb_blendmode = s->flags & GPU_WALL_TAB ? 2 : r_turb_alpha < 255;
    r_turb_ztest     = (s->flags & GPU_WALL_ZTEST) != 0;
    Turbulent8(span);
    if (!r_turb_ztest)
	D_DrawZSpans(span);
    r_turb_alpha     = alpha;
    r_turb_blendmode = mode;
    r_turb_ztest     = ztest;
}

static byte
Pixel_Over(const gpu_over_t *over, byte color, byte there)
{
    const unsigned a = over->adds[color], b = over->leaves[there];
    const unsigned red   = (a & 255) + (b & 255);
    const unsigned green = (a >> 8 & 255) + (b >> 8 & 255);
    const unsigned blue  = (a >> 16) + (b >> 16);

    return palmap2[red > 255 ? 63 : red >> 2][green > 255 ? 63 : green >> 2]
		  [blue > 255 ? 63 : blue >> 2];
}

/* A row of a particle that light comes through */
static void
Walls_DrawParticle(const gpu_surf_t *s, const espan_t *span)
{
    const byte *tint = r_tinttab + (s->texels << 8);
    const short *z = d_pzbuffer + d_zwidth * span->v + span->u;
    byte *pix = (byte *)d_viewbuffer + screenwidth * span->v + span->u;
    int i;

    for (i = 0; i < span->count; i++)
	if (z[i] <= s->zi_step)
	    pix[i] = tint[pix[i]];
}

/* A row of a picture in a tint */
static void
Walls_DrawPart(const gpu_surf_t *s, const espan_t *span)
{
    const byte *in = s->texels == ~0u ? NULL : More_From(s->texels);
    byte *pix = (byte *)d_viewbuffer + screenwidth * span->v + span->u;
    int i;

    if (!in && s->texels != ~0u)
	return;
    if (in)
	in += s->bbextents + (span->v - s->tadjust) / s->zi_step * (int)s->width;
    for (i = 0; i < span->count; i++) {
	const byte c = in ? in[(span->u + i - s->sadjust) / s->zi_step] : 255;

	if (c)
	    pix[i] = Pixel_Over(&gpu_walls.over[s->over], c, pix[i]);
    }
}

void
GpuWalls_DrawSpans(unsigned first, unsigned count)
{
    const float sorigin = d_sdivzorigin, sstepu = d_sdivzstepu, sstepv = d_sdivzstepv;
    const float torigin = d_tdivzorigin, tstepu = d_tdivzstepu, tstepv = d_tdivzstepv;
    const float zorigin = d_ziorigin, zstepu = d_zistepu, zstepv = d_zistepv;
    const fixed16_t sadj = sadjust, tadj = tadjust, sbb = bbextents, tbb = bbextentt;
    pixel_t *const block = cacheblock;
    const int blockwidth = cachewidth;
    surfcache_t *const cache = pcurrentcache;
    unsigned i;

    for (i = first; i < first + count; i++) {
	const gpu_piece_t *p = &gpu_walls.f.pieces[i];
	const gpu_surf_t *s  = &gpu_walls.f.surfs[p->surf];
	espan_t span;

	if (p->length >> 16)
	    continue;		/* (it is of the span before) */
	span.u     = (int)(p->at & 0xffff);
	span.v     = (int)(p->at >> 16);
	span.count = (int)(p->length & 0xffff);
	span.pnext = NULL;
	if (s->flags & GPU_WALL_SKY) {
	    const gpu_sky_t *sky = (const gpu_sky_t *)s;

	    d_ziorigin = sky->zi_origin;
	    d_zistepu  = sky->zi_stepu;
	    d_zistepv  = sky->zi_stepv;
	    D_DrawSkyScans8(&span);
	    D_DrawZSpans(&span);
	    continue;
	}
	if (s->flags & GPU_WALL_PART) {
	    Walls_DrawPart(s, &span);
	    continue;
	}
	if ((s->flags & GPU_WALL_PLAIN) && (s->flags & GPU_WALL_TAB)) {
	    Walls_DrawParticle(s, &span);
	    continue;
	}
	d_ziorigin = s->zi_origin;
	d_zistepu  = s->zi_stepu;
	d_zistepv  = s->zi_stepv;
	if (s->flags & GPU_WALL_PLAIN)
	    memset((byte *)d_viewbuffer + screenwidth * span.v + span.u,
		   (int)s->texels, (size_t)span.count);
	else {
	    d_sdivzorigin = s->sdivz[0];
	    d_sdivzstepu  = s->sdivz[1];
	    d_sdivzstepv  = s->sdivz[2];
	    d_tdivzorigin = s->tdivz[0];
	    d_tdivzstepu  = s->tdivz[1];
	    d_tdivzstepv  = s->tdivz[2];
	    sadjust       = s->sadjust;
	    tadjust       = s->tadjust;
	    bbextents     = s->bbextents;
	    bbextentt     = s->bbextentt;
	    if (s->flags & GPU_WALL_TURB) {
		Walls_DrawTurb(s, &span);
		continue;
	    }
	    if (s->flags & GPU_WALL_SPRITE) {
		sspan_t row[2];

		row[0].u     = span.u;
		row[0].v     = span.v;
		row[0].count = span.count;
		row[1].count = DS_SPAN_LIST_END;
		cacheblock   = (pixel_t *)More_From(s->texels);
		cachewidth   = (int)s->width;
		if (cacheblock && (s->flags & GPU_WALL_COVER))
		    D_CoverRow(row, &gpu_walls.over[s->over], s->look);
		else if (cacheblock)
		    D_SpriteRow(row, s->flags, s->look);
		continue;
	    }
	    cacheblock    = (pixel_t *)((byte *)sc_base + s->texels);
	    cachewidth    = (int)s->width;
	    pcurrentcache = (surfcache_t *)((byte *)cacheblock
					    - offsetof(surfcache_t, data));
	    if (s->flags & GPU_WALL_FENCE) {
		D_DrawFenceSpans(&span);
		continue;
	    }
	    if (s->flags & GPU_WALL_GLASS) {
		hl_look_t look;

		memset(&look, 0, sizeof(look));
		look.alpha      = s->look & 255;
		look.rendermode = s->look >> 8;
		D_DrawGlassSpans(&span, &look);
		continue;
	    }
	    D_DrawSpans(&span);
	}
	D_DrawZSpans(&span);
    }

    d_sdivzorigin = sorigin; d_sdivzstepu = sstepu; d_sdivzstepv = sstepv;
    d_tdivzorigin = torigin; d_tdivzstepu = tstepu; d_tdivzstepv = tstepv;
    d_ziorigin = zorigin; d_zistepu = zstepu; d_zistepv = zstepv;
    sadjust = sadj; tadjust = tadj; bbextents = sbb; bbextentt = tbb;
    cacheblock = block; cachewidth = blockwidth; pcurrentcache = cache;
}

void
GpuWalls_DrawPixels(unsigned first, unsigned count)
{
    const byte *row = (const byte *)vid.colormap + SHADE_ROW * 256;
    unsigned i;

    for (i = first; i < first + count; i++) {
	const gpu_pixel_t *p = &gpu_walls.f.pixels[i];
	const int u = (int)(p->at & 2047), v = (int)(p->at >> 16 & 2047);
	const unsigned over = (p->at >> 11 & 31) | p->at >> 27 << 5;
	const byte color = (byte)p->what;
	const short z = (short)(p->what >> 16);
	short *at = d_pzbuffer + d_zwidth * v + u;
	byte *pix = (byte *)d_viewbuffer + screenwidth * v + u;

	if (z < *at)
	    continue;
	switch (p->what & GPU_PIXEL_WHAT) {
	    case GPU_PIXEL_DRAW:   *pix = color; *at = z; break;
	    case GPU_PIXEL_DARKEN: *pix = row[*pix]; break;
	    case GPU_PIXEL_TINT:   *pix = r_tinttab[(color << 8) + *pix]; break;
	    case GPU_PIXEL_OVER:   *pix = r_overtab[(color << 8) + *pix]; break;
	    case GPU_PIXEL_BLEND:
		*pix = Pixel_Over(&gpu_walls.over[over], color, *pix);
		break;
	}
	if (p->what & GPU_PIXEL_DEPTH)
	    *at = z;
    }
}

/* ------------------------------------------------------------------ */
/* The layer                                                           */
/* ------------------------------------------------------------------ */

/* The view of this frame was handed over and given back: whether that is all
 * of it, and it has yet to ripple */
static qboolean view_done, ripple;

void
GpuLayer_Start(qboolean on)
{
    gpu_layer.on = gpu_layer.whole = on;
    memset(gpu_layer.changed, 1, sizeof(gpu_layer.changed));
    memset(gpu_layer.drawn, 1, sizeof(gpu_layer.drawn));
    view_done = ripple = false;
}

void
GpuLayer_Touch(int y, int height)
{
    const int end = qmin(y + height, (int)vid.height);

    y = qmax(y, 0);
    if (y >= end)
	return;
    memset(gpu_layer.changed + y, 1, (size_t)(end - y));
    memset(gpu_layer.drawn + y, 1, (size_t)(end - y));
}

void
GpuLayer_View(void)
{
    int y;

    view_done = ripple = false;
    if (!gpu_walls.on)
	return;
    for (y = scr_vrect.y; y < scr_vrect.y + scr_vrect.height; y++) {
	if (!gpu_layer.drawn[y])
	    continue;
	memset((byte *)vid.buffer + y * vid.rowbytes + scr_vrect.x, LAYER_NOTHING,
	       (size_t)scr_vrect.width);
	gpu_layer.drawn[y]   = 0;
	gpu_layer.changed[y] = 1;
    }
    gpu_layer.whole = false;
}

/* What is in pixels_color ripples as D_WarpScreen has it; the scratch depth
 * buffer, with nothing in it at the time, has the picture meanwhile */
void
GpuWalls_DrawWarp(void)
{
    static int row[WARP_LINE(MAXHEIGHT)], column[WARP_LINE(MAXWIDTH)];
    const int width = scr_vrect.width, height = scr_vrect.height;
    const int *turb = intsintable + ((int)(cl.time * TURB_SPEED) & (TURB_CYCLE - 1));
    byte *view = pixels_color + scr_vrect.y * pixels_width + scr_vrect.x;
    byte *was  = (byte *)pixels_z;
    int u, v;

    D_WarpLine(row, height, height);
    D_WarpLine(column, width, width);
    for (v = 0; v < height; v++)
	memcpy(was + v * width, view + v * pixels_width, (size_t)width);
    for (v = 0; v < height; v++, view += pixels_width)
	for (u = 0; u < width; u++)
	    view[u] = was[row[v + turb[u & (TURB_CYCLE - 1)]] * width
			  + column[u + turb[v & (TURB_CYCLE - 1)]]];
    memset(pixels_z, 0xff, (size_t)width * height);
}

/* The view in pixels_color comes to be in the layer, where that has nothing
 * or, @all, everywhere */
static void
Layer_Compose(qboolean all)
{
    int u, v;

    for (v = scr_vrect.y; v < scr_vrect.y + scr_vrect.height; v++) {
	byte *out = (byte *)vid.buffer + v * vid.rowbytes;
	const byte *in = pixels_color + v * pixels_width;

	for (u = scr_vrect.x; u < scr_vrect.x + scr_vrect.width; u++)
	    if (all || out[u] == LAYER_NOTHING)
		out[u] = in[u];
    }
}

void
GpuLayer_ViewDone(void)
{
    int y;

    view_done = true;
    if (gpu_walls.on)
	return;
    if (ripple) {
	for (y = scr_vrect.y; y < scr_vrect.y + scr_vrect.height; y++)
	    memcpy(pixels_color + y * pixels_width + scr_vrect.x,
		   (byte *)vid.buffer + y * vid.rowbytes + scr_vrect.x,
		   (size_t)scr_vrect.width);
	GpuWalls_DrawWarp();
	Layer_Compose(true);
	ripple = false;
    }
    GpuLayer_Touch(scr_vrect.y, scr_vrect.height);
    gpu_layer.whole = true;
}

/* All of the frame so far is drawn by the CPU, and so is the rest of it */
void
GpuWalls_Give(void)
{
    const qboolean now = view_done;

    if (!gpu_walls.on)
	return;
    GpuPixels_End();
    GpuWalls_Cut();
    if (!gpu_walls.on)
	return;			/* (the one or the other has) */
    gpu_walls.on = false;
    D_SetZBuffer(world_z);
    if (gpu_walls.num_surfs)
	walls_rest = WALLS_REST;
    d_viewbuffer = (pixel_t *)pixels_color;
    gpu_walls.f.give();
    d_viewbuffer = (pixel_t *)vid.buffer;
    if (gpu_walls.num_surfs)
	Layer_Compose(false);
    ripple = !now && gpu_walls.warp;
    if (now)
	GpuLayer_ViewDone();
    gpu_walls.warp = false;
    gpu_walls.num_pieces = gpu_walls.num_surfs = 0;
}

/* Motion, for an upscaler.  What moved is known by its motion_id: where it
 * was in the last view is here, and how it came from there to where it is.
 * The first motions are of what stands in the level, of what rides with the
 * eye, and of the sky, which is as far off wherever the eye goes. */
typedef struct entity_was_s {
    int id;			/* 0: free */
    unsigned frame, motion;
    float axes[3][3], origin[3];
    gpu_pose_t pose;
} entity_was_t;
#define ENTITIES_WAS 1024
#define ENTITY_PROBE 8
#define ENTITY_LEAP  96.0f	/* further in a frame is no movement */

typedef struct eye_s {
    float origin[3], vpn[3], vright[3], vup[3];
    float xcenter, ycenter, xscale, yscale;
} eye_t;

static entity_was_t entities_was[ENTITIES_WAS];
static double motions[GPU_MOTIONS][3][4];	/* the world now to then */
static float ways[GPU_MOTIONS][2];		/* and so many pixels more */
static float ways_z[GPU_MOTIONS];		/* and from this 1/z, not the pixel's, or 0 */
static struct { unsigned frame; short x, y, step, motion; } way_known[512];
static unsigned num_motions, motion_frame;
static int ways_from;		/* from this one on they are of particles; 0: none */
static eye_t eye_was;
static const model_t *eye_level;	/* NULL: there was no view */
static gpu_pose_t held_was;	/* what rides with the eye */
static unsigned held_frame;

void
GpuMotion_Begin(const float *jitter, float sharp)
{
    if (!gpu_walls.on)
	return;
    gpu_walls.moves     = true;
    gpu_walls.jitter[0] = jitter[0];
    gpu_walls.jitter[1] = jitter[1];
    num_motions         = MOTION_SKY + 1;
    ways_from           = 0;
    motion_frame++;
    if (cache_seen > (unsigned)sc_size / 10 * 7)
	walls_sharp *= 1.2f;
    else if (cache_seen < (unsigned)sc_size / 10 * 4)
	walls_sharp /= 1.2f;
    walls_sharp     = qclamp(walls_sharp, sharp, 1.0f);
    gpu_walls.sharp = walls_sharp;
    cache_seen      = 0;
}

void
GpuMotion_Entity(int id, const float *x, const float *y, const float *z,
		 const float *origin, gpu_pose_t *pose)
{
    const unsigned hash = ((unsigned)id * 2654435761u) % ENTITIES_WAS;
    entity_was_t *e = NULL, was;
    float leap = 0.0f;
    gpu_pose_t now;
    int i, j;

    gpu_walls.motion = id == -1 ? 1u << 24 : 0;
    if (!gpu_walls.moves)
	return;
    memset(&now, 0, sizeof(now));
    if (pose)
	now = *pose;
    if (id == -1) {
	if (pose && held_was.model == now.model && motion_frame - held_frame <= 1)
	    *pose = held_was;
	if (held_frame != motion_frame)
	    held_was = now;
	held_frame = motion_frame;
    }
    if (id <= 0)
	return;
    for (i = 0; i < ENTITY_PROBE; i++) {
	entity_was_t *s = &entities_was[(hash + (unsigned)i) % ENTITIES_WAS];

	if (s->id == id) {
	    e = s;
	    break;
	}
	if (!e && (!s->id || motion_frame - s->frame > 1))
	    e = s;
    }
    if (!e)
	return;
    if (e->id == id && e->frame == motion_frame) {
	gpu_walls.motion = e->motion;	/* another part of it */
	return;
    }
    was       = *e;
    e->id     = id;
    e->frame  = motion_frame;
    e->motion = 0;
    e->pose   = now;
    for (i = 0; i < 3; i++) {
	e->axes[0][i] = x[i];
	e->axes[1][i] = y[i];
	e->axes[2][i] = z[i];
	e->origin[i]  = origin[i];
	leap += (float)fabs(was.origin[i] - origin[i]);
    }
    if (was.id != id || motion_frame - was.frame != 1 || leap > ENTITY_LEAP
	|| num_motions == GPU_MOTIONS_MOST)
	return;
    if (was.pose.model != now.model)
	was.pose = now;		/* another in its place */
    if (leap == 0.0f && !memcmp(was.axes, e->axes, sizeof(was.axes))
	&& was.pose.pose[0] == now.pose[0] && was.pose.pose[1] == now.pose[1]
	&& (was.pose.blend == now.blend || now.pose[0] == now.pose[1]))
	return;
    if (pose)
	*pose = was.pose;
    /* Along its axes now is along its axes then */
    for (i = 0; i < 3; i++) {
	double *row = motions[num_motions][i];

	row[3] = was.origin[i];
	for (j = 0; j < 3; j++) {
	    row[j]  = (double)was.axes[0][i] * e->axes[0][j]
		+ (double)was.axes[1][i] * e->axes[1][j]
		+ (double)was.axes[2][i] * e->axes[2][j];
	    row[3] -= row[j] * origin[j];
	}
    }
    ways[num_motions][0] = ways[num_motions][1] = ways_z[num_motions] = 0.0f;
    e->motion = gpu_walls.motion = num_motions++ << 24;
}

void
GpuMotion_Flat(float z)
{
    const unsigned n = gpu_walls.motion >> 24;

    if (n > 1)
	ways_z[n] = z;
}

void
GpuMotion_Bend(const float *now, const float *was, float *way)
{
    const unsigned n = gpu_walls.motion >> 24;
    float d[3];
    int i;

    way[0] = way[1] = way[2] = 0.0f;
    if (eye_level != cl.worldmodel)
	return;
    if (n == 1) {		/* seen from the eye, then and now */
	VectorSubtract(was, eye_was.origin, d);
	way[0] = DotProduct(d, eye_was.vright);
	way[1] = DotProduct(d, eye_was.vup);
	way[2] = DotProduct(d, eye_was.vpn);
	VectorSubtract(now, r_origin, d);
	way[0] -= DotProduct(d, vright);
	way[1] -= DotProduct(d, vup);
	way[2] -= DotProduct(d, vpn);
    } else {
	for (i = 0; i < 3; i++) {
	    const double *m = motions[n][i];

	    d[i] = (float)(was[i] - (n ? m[0] * now[0] + m[1] * now[1] + m[2] * now[2] + m[3]
				     : now[i]));
	}
	way[0] = DotProduct(d, vright);
	way[1] = DotProduct(d, vup);
	way[2] = DotProduct(d, vpn);
    }
    way[0] *= xscale;
    way[1] *= -yscale;
}

int
GpuMotion_Way(float x, float y, float z)
{
    const float far_off = qmax((float)fabs(x), (float)fabs(y));
    int step = far_off < 3.0f ? 1 : far_off < 8.0f ? 2 : far_off < 20.0f ? 4 : 8;
    const int wide = step;

    if (!gpu_walls.moves || (far_off < 0.25f && z <= 0.0f) || !(far_off < 2000.0f))
	return 0;
    if (z > 0.0f) {		/* (the nearest of four for each doubling) */
	int deep;
	const int part = (int)((frexp(z, &deep) - 0.5) * 8.0);

	step += (deep * 4 + part) * 16;
	z     = (float)ldexp(0.5625 + part * 0.125, deep);
    }
    {				/* (steps of halves of a pixel) */
	const int qx = (int)floor(x * 2.0f / wide + 0.5f);
	const int qy = (int)floor(y * 2.0f / wide + 0.5f);
	unsigned i = ((unsigned)qx * 73u + (unsigned)qy * 1031u + (unsigned)step * 37u) & 511;

	for (; way_known[i].frame == motion_frame; i = (i + 1) & 511)
	    if (way_known[i].x == qx && way_known[i].y == qy && way_known[i].step == step)
		return way_known[i].motion;
	if (num_motions == GPU_MOTIONS_MOST) {
	    /* One that is about the same */
	    float least = z > 0.0f ? 1e9f : x * x + y * y;
	    int best = 0, n;

	    for (n = ways_from; n && n < GPU_MOTIONS_MOST; n++) {
		const float dx = ways[n][0] - x, dy = ways[n][1] - y;

		if (ways_z[n] == z && dx * dx + dy * dy < least) {
		    least = dx * dx + dy * dy;
		    best  = n;
		}
	    }
	    return best;
	}
	if (!ways_from)
	    ways_from = (int)num_motions;
	way_known[i].frame  = motion_frame;
	way_known[i].x      = (short)qx;
	way_known[i].y      = (short)qy;
	way_known[i].step   = (short)step;
	way_known[i].motion = (short)num_motions;
	memset(motions[num_motions], 0, sizeof(motions[0]));
	motions[num_motions][0][0] = motions[num_motions][1][1] = 1.0;
	motions[num_motions][2][2] = 1.0;
	ways[num_motions][0] = qx * wide * 0.5f;
	ways[num_motions][1] = qy * wide * 0.5f;
	ways_z[num_motions]  = z;
	return (int)num_motions++;
    }
}

/* A pixel at x and y of the view, and 1/z, is a point of the world times 1/z;
 * it goes to where it was, and through the last view to a pixel there, which
 * is off its place by as much as this one. */
qboolean
GpuMotion_End(float *out)
{
    const double jx = gpu_walls.jitter[0], jy = gpu_walls.jitter[1];
    const qboolean known = eye_level == cl.worldmodel;
    const eye_t last = eye_was;
    double now[3][4];
    eye_t *e = &eye_was;
    unsigned n;
    int i, j, k;

    eye_level = cl.worldmodel;
    VectorCopy(r_origin, e->origin);
    VectorCopy(base_vpn, e->vpn);
    VectorCopy(base_vright, e->vright);
    VectorCopy(base_vup, e->vup);
    e->xcenter = xcenter - gpu_walls.jitter[0];
    e->ycenter = ycenter - gpu_walls.jitter[1];
    e->xscale  = xscale;
    e->yscale  = yscale;

    memset(motions[0], 0, (MOTION_SKY + 1) * sizeof(motions[0]));
    memset(ways[0], 0, (MOTION_SKY + 1) * sizeof(ways[0]));
    memset(ways_z, 0, (MOTION_SKY + 1) * sizeof(ways_z[0]));
    for (i = 0; i < 3; i++) {
	motions[0][i][i] = motions[MOTION_SKY][i][i] = 1.0;
	motions[MOTION_SKY][i][3] = (double)last.origin[i] - e->origin[i];
	now[i][0] = e->vright[i] / (double)xscale;
	now[i][1] = -e->vup[i] / (double)yscale;
	now[i][2] = e->vpn[i] - now[i][0] * xcenter - now[i][1] * ycenter;
	now[i][3] = e->origin[i];
    }
    for (n = 0; n < num_motions; n++, out += 12) {
	double was[3][4], in[3][4];

	if (n == 1 || !known) {
	    for (i = 0; i < 12; i++)
		out[i] = i % 5 == 0 ? 1.0f : 0.0f;
	    continue;
	}
	for (i = 0; i < 3; i++) {
	    for (j = 0; j < 4; j++)
		was[i][j] = motions[n][i][0] * now[0][j] + motions[n][i][1] * now[1][j]
		    + motions[n][i][2] * now[2][j];
	    was[i][3] += motions[n][i][3] - last.origin[i];
	}
	memset(in, 0, sizeof(in));
	for (j = 0; j < 4; j++)
	    for (k = 0; k < 3; k++) {
		in[0][j] += was[k][j] * last.vright[k] * last.xscale;
		in[1][j] -= was[k][j] * last.vup[k] * last.yscale;
		in[2][j] += was[k][j] * last.vpn[k];
	    }
	for (j = 0; j < 4; j++) {
	    out[j]     = (float)(in[0][j] + (last.xcenter + jx + ways[n][0]) * in[2][j]);
	    out[4 + j] = (float)(in[1][j] + (last.ycenter + jy + ways[n][1]) * in[2][j]);
	    out[8 + j] = (float)in[2][j];
	}
	if (ways_z[n] > 0.0f)	/* what the last of four times 1/z is, for all */
	    for (i = 2; i < 12; i += 4) {
		out[i]    += out[i + 1] * ways_z[n];
		out[i + 1] = 0.0f;
	    }
    }
    return known;
}

/* No view was shown, so the next has none before it */
#define EYE_LEAP 128.0f		/* (the fastest that anything moves is 2000 a second) */

qboolean
GpuMotion_Leapt(const float *was)
{
    vec3_t way;

    VectorSubtract(r_origin, was, way);
    return DotProduct(way, way) > EYE_LEAP * EYE_LEAP;
}

void
GpuMotion_View(void)
{
    if (eye_level && GpuMotion_Leapt(eye_was.origin))
	eye_level = NULL;
}

void
GpuMotion_Lost(void)
{
    eye_level = NULL;
}

void
GpuMotion_Forget(void)
{
    memset(entities_was, 0, sizeof(entities_was));
    memset(&held_was, 0, sizeof(held_was));
    eye_level = NULL;
}
