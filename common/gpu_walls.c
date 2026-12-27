/* gpu_walls.c - the view for the GPU to fill (gpu_walls.h) */

#include <stddef.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#include "quakedef.h"
#include "d_local.h"
#include "r_local.h"
#include "gpu_walls.h"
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
#define MORE_TEXTURES 256
static struct {
    const byte *from;
    unsigned at;
} more[MORE_TEXTURES];
static unsigned num_more, more_used;
#define SKY_BYTES (256 * 128)

/* A shadow's pixels, which its triangles darken once each: as many layers.
 * The scratch depth buffer counts them. */
#define SHADE_LAYERS 32
#define SHADE_PIXELS (1 << 16)
typedef struct shade_s {
    unsigned at;
    unsigned short z;
    unsigned short layer;
} shade_t;
static shade_t *shade;
static unsigned num_shade;
static qboolean shade_full;

/* The first of the frame's pixels are the colormap's row for shadows */
#define PIXELS_FIRST (256 / sizeof(gpu_pixel_t))
#define SHADE_ROW 52

qboolean
GpuWalls_Init(int width, int height)
{
    GpuWalls_Shutdown();
    pixels_z = (short *)malloc((size_t)width * height * sizeof(*pixels_z));
    shade    = (shade_t *)malloc(SHADE_PIXELS * sizeof(*shade));
    if (!pixels_z || !shade) {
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
    free(shade);
    free(pixels_color);
    pixels_color = NULL;
    pixels_z = NULL;
    shade    = NULL;
}

void
GpuWalls_Begin(const gpu_frame_t *frame)
{
    gpu_walls.f = *frame;
    gpu_walls.num_pieces = gpu_walls.num_surfs = 0;
    gpu_walls.num_copies = gpu_walls.texels_used = 0;
    gpu_walls.num_pixels = PIXELS_FIRST;
    gpu_walls.num_queued = 0;
    gpu_walls.warp = false;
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
void
GpuWalls_Cut(void)
{
    if (gpu_walls.on && gpu_walls.num_pieces > gpu_walls.num_queued) {
	gpu_walls.f.queue_spans(gpu_walls.num_queued,
				gpu_walls.num_pieces - gpu_walls.num_queued);
	gpu_walls.num_queued = gpu_walls.num_pieces;
    }
}

void
GpuWalls_NewView(void)
{
    if (gpu_walls.on) {
	gpu_walls.f.drop();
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
    if (!++walls_copy)
	walls_copy = 1;
    num_more = more_used = 0;
    gpu_walls.num_copies = 0;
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
    unsigned i;

    for (i = 0; i < num_more; i++)
	if (more[i].from == from)
	    return more[i].at;
    if (num_more == MORE_TEXTURES || size > gpu_walls.f.more_texels - more_used) {
	/* (none is used by a frame after this one, which the CPU draws) */
	num_more = more_used = 0;
	return ~0u;
    }
    if (!Texels_Send(from, base + more_used, size))
	return ~0u;
    more[num_more].from = from;
    more[num_more].at   = base + more_used;
    more_used += size;
    return more[num_more++].at;
}

static qboolean
Walls_Spans(const espan_t *span)
{
    const unsigned surf = gpu_walls.num_surfs;
    gpu_piece_t *p = gpu_walls.f.pieces + gpu_walls.num_pieces;
    unsigned left = GPU_WALL_PIECES - gpu_walls.num_pieces;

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

qboolean
GpuWalls_Turb(const espan_t *spans, int phase, int alpha, qboolean ztest)
{
    static qboolean tested;	/* the last one was */
    gpu_surf_t *s;
    unsigned at;

    if (!gpu_walls.on)
	return false;
    at = More_Send((const byte *)cacheblock, TURB_TEX_SIZE * TURB_TEX_SIZE);
    if (at == ~0u || gpu_walls.num_surfs == GPU_WALL_SURFS) {
	GpuWalls_Give();
	return false;
    }
    if (ztest && !(tested && gpu_walls.num_queued))
	GpuWalls_Cut();		/* (what it is tested against is there) */
    tested = ztest;
    s = &gpu_walls.f.surfs[gpu_walls.num_surfs];
    Walls_Gradients(s);
    s->texels = at;
    s->width  = (unsigned)phase | (unsigned)alpha << 8;
    s->flags  = GPU_WALL_TURB | (ztest ? GPU_WALL_ZTEST : 0);
    if (Walls_Spans(spans))
	return true;
    GpuWalls_Give();
    return false;
}

void
GpuWalls_SkyChanged(void)
{
    unsigned i;

    for (i = 0; i < num_more; i++)
	if (more[i].from == skyoverlay)
	    more[i].from = NULL;
}

qboolean
GpuWalls_Sky(const espan_t *spans)
{
    gpu_sky_t *s;
    unsigned at;

    if (!gpu_walls.on)
	return false;
    at = More_Send(skyoverlay, SKY_BYTES);
    if (at == ~0u || gpu_walls.num_surfs == GPU_WALL_SURFS) {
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
    s->flags    = GPU_WALL_SKY;
    s->zi_origin = d_ziorigin;
    s->zi_stepu  = d_zistepu;
    s->zi_stepv  = d_zistepv;
    if (Walls_Spans(spans))
	return true;
    GpuWalls_Give();
    return false;
}

qboolean
GpuWalls_Surface(const espan_t *spans, surfcache_t *cache, qboolean dither)
{
    gpu_surf_t *s;
    const unsigned at = (unsigned)(cache->data - (byte *)sc_base);

    if (!gpu_walls.on)
	return false;
    if (gpu_walls.num_surfs == GPU_WALL_SURFS
	|| !Walls_Send(cache, at, cache->width * ((unsigned)(bbextentt >> 16) + 1)))
	goto full;

    s = &gpu_walls.f.surfs[gpu_walls.num_surfs];
    Walls_Gradients(s);
    s->texels    = at;
    s->width     = cache->width;
    s->flags     = dither ? GPU_WALL_DITHER : 0;
    if (!Walls_Spans(spans))
	goto full;
    cache->gpu_frame = walls_frame;
    return true;
full:
    GpuWalls_Give();
    return false;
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
	gpu_walls.f.queue_pixels(first, gpu_walls.num_pixels - first, false);
    }
}

/* The pixels of a layer are of one dispatch: they are sorted by it */
static void
Shade_Send(void)
{
    unsigned count[SHADE_LAYERS], at[SHADE_LAYERS];
    unsigned i, next = gpu_walls.num_pixels;

    memset(count, 0, sizeof(count));
    for (i = 0; i < num_shade; i++)
	count[shade[i].layer]++;
    for (i = 0; i < SHADE_LAYERS; i++) {
	at[i] = next;
	next += count[i];
    }
    for (i = 0; i < num_shade; i++) {
	gpu_pixel_t *p = gpu_walls.f.pixels + at[shade[i].layer]++;

	p->at   = shade[i].at;
	p->what = (unsigned)shade[i].z << 16;
	pixels_z[(shade[i].at >> 16) * pixels_width + (shade[i].at & 0xffff)] = EMPTY;
    }
    GpuWalls_Cut();
    for (i = 0; i < SHADE_LAYERS && count[i]; i++) {
	gpu_walls.f.queue_pixels(gpu_walls.num_pixels, count[i], true);
	gpu_walls.num_pixels += count[i];
    }
    num_shade = 0;
    shade_full = false;
}

qboolean
GpuPixels_Shade(int x, int y, int count, float zi, float zi_step)
{
    short *layer;
    shade_t *s;

    if (!gpu_walls.on)
	return false;
    if (shade_full || num_shade + count > SHADE_PIXELS
	|| num_shade + count > Pixels_Left())
	Shade_Send();
    if (r_dowarp || (unsigned)count > Pixels_Left()) {
	GpuWalls_Give();
	return false;
    }
    layer = pixels_z + y * pixels_width + x;
    for (s = shade + num_shade; count > 0; count--, x++, layer++) {
	const short z = (short)(zi * (float)0x8000);

	zi += zi_step;
	if (z < 0)
	    continue;		/* (the world's is none) */
	s->at    = (unsigned)x | (unsigned)y << 16;
	s->z     = (unsigned short)z;
	s->layer = (unsigned short)++*layer;
	if (s->layer == SHADE_LAYERS - 1)
	    shade_full = true;
	s++;
    }
    num_shade = (unsigned)(s - shade);
    return true;
}

void
GpuPixels_End(void)
{
    if (!gpu_walls.on)
	return;
    if (num_shade)
	Shade_Send();
    if (tiles_last >= 0)
	Pixels_Send();
}

/* A liquid as it was handed over (Turbulent8 has the time from cl.time) */
static void
Walls_DrawTurb(const gpu_surf_t *s, espan_t *span)
{
    const int alpha = r_turb_alpha, mode = r_turb_blendmode, ztest = r_turb_ztest;
    unsigned i;

    cacheblock = NULL;
    for (i = 0; i < num_more; i++)
	if (more[i].at == s->texels)
	    cacheblock = (pixel_t *)more[i].from;
    if (!cacheblock)
	return;
    r_turb_alpha     = (int)(s->width >> 8);
    r_turb_blendmode = r_turb_alpha < 255;
    r_turb_ztest     = (s->flags & GPU_WALL_ZTEST) != 0;
    Turbulent8(span);
    if (!r_turb_ztest)
	D_DrawZSpans(span);
    r_turb_alpha     = alpha;
    r_turb_blendmode = mode;
    r_turb_ztest     = ztest;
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
	    cacheblock    = (pixel_t *)((byte *)sc_base + s->texels);
	    cachewidth    = (int)s->width;
	    pcurrentcache = (surfcache_t *)((byte *)cacheblock
					    - offsetof(surfcache_t, data));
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
GpuWalls_DrawPixels(unsigned first, unsigned count, qboolean darken)
{
    const byte *row = (const byte *)vid.colormap + SHADE_ROW * 256;
    unsigned i;

    for (i = first; i < first + count; i++) {
	const gpu_pixel_t *p = &gpu_walls.f.pixels[i];
	const int u = (int)(p->at & 0xffff), v = (int)(p->at >> 16);
	const short z = (short)(p->what >> 16);
	short *at = d_pzbuffer + d_zwidth * v + u;
	byte *pix = (byte *)d_viewbuffer + screenwidth * v + u;

	if (z < *at)
	    continue;
	if (darken)
	    *pix = row[*pix];
	else {
	    *pix = (byte)p->what;
	    *at  = z;
	}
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

/* The view in pixels_color comes to be in the layer, where that has nothing
 * or, @all, everywhere; and it ripples as D_WarpScreen has it */
static void
Layer_Compose(qboolean all)
{
    const int width = scr_vrect.width, height = scr_vrect.height;
    const int *turb = intsintable + ((int)(cl.time * TURB_SPEED) & (TURB_CYCLE - 1));
    static int row[WARP_LINE(MAXHEIGHT)], column[WARP_LINE(MAXWIDTH)];
    const byte *view   = pixels_color + scr_vrect.y * pixels_width + scr_vrect.x;
    int u, v;

    if (ripple) {
	D_WarpLine(row, height, height);
	D_WarpLine(column, width, width);
    }
    for (v = 0; v < height; v++) {
	byte *out = (byte *)vid.buffer + (scr_vrect.y + v) * vid.rowbytes + scr_vrect.x;
	const byte *in = view + v * pixels_width;

	for (u = 0; u < width; u++) {
	    if (!all && out[u] != LAYER_NOTHING)
		continue;
	    out[u] = !ripple ? in[u]
		: view[row[v + turb[u & (TURB_CYCLE - 1)]] * pixels_width
		       + column[u + turb[v & (TURB_CYCLE - 1)]]];
	}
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
    ripple = now && gpu_walls.warp;
    if (gpu_walls.num_surfs)
	Layer_Compose(false);
    ripple = !now && gpu_walls.warp;
    if (now)
	GpuLayer_ViewDone();
    gpu_walls.warp = false;
    gpu_walls.num_pieces = gpu_walls.num_surfs = 0;
}
