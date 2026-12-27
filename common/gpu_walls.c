/* gpu_walls.c - the world's surfaces for the GPU to fill (gpu_walls.h) */

#include <stddef.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#include "quakedef.h"
#include "d_local.h"
#include "r_local.h"
#include "gpu_walls.h"

gpu_walls_t gpu_walls;

/* Which copy of the surface cache the GPU has, and which frame this is */
static unsigned walls_copy = 1, walls_frame = 1;

/* What wants the pixels in one frame does in the next as well, mostly: the
 * CPU draws so many from the start, before it is tried again */
#define WALLS_REST 7
static unsigned walls_rest;

extern surfcache_t *sc_base;
extern surfcache_t *pcurrentcache;

/* The depth buffer that a model is drawn into while the GPU has the world's:
 * nothing is in it but what the open model has drawn, EMPTY elsewhere. */
#define EMPTY (-1)
static short *pixels_z, *world_z;
static int pixels_width, pixels_height;
static int box_x0, box_y0, box_x1, box_y1;	/* the open model's */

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

void
GpuWalls_NewView(void)
{
    gpu_walls.num_pieces = gpu_walls.num_surfs = 0;
}

void
GpuWalls_Forget(void)
{
    if (!++walls_copy)
	walls_copy = 1;
}

void
GpuWalls_BlockGoes(const surfcache_t *cache)
{
    if (gpu_walls.on && cache->gpu_frame == walls_frame)
	GpuWalls_Give();
}

/* The block is in the GPU's copy when the frame is drawn */
static qboolean
Walls_Send(surfcache_t *cache, unsigned at, unsigned size)
{
    gpu_copy_t *c;

    if (cache->gpu_copy == walls_copy)
	return true;
    if (gpu_walls.num_copies == GPU_WALL_COPIES
	|| size > gpu_walls.f.texels_size - gpu_walls.texels_used)
	return false;
    memcpy(gpu_walls.f.texels + gpu_walls.texels_used, cache->data, size);
    c = &gpu_walls.copies[gpu_walls.num_copies++];
    c->from = gpu_walls.texels_used;
    c->to   = at;
    c->size = size;
    gpu_walls.texels_used += (size + 3) & ~3u;
    if (gpu_walls.texels_used > gpu_walls.f.texels_size)
	gpu_walls.texels_used = gpu_walls.f.texels_size;
    cache->gpu_copy = walls_copy;
    return true;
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

void
GpuWalls_Hole(const espan_t *spans)
{
    gpu_surf_t *s;

    if (!gpu_walls.on)
	return;
    if (gpu_walls.num_surfs < GPU_WALL_SURFS) {
	s = &gpu_walls.f.surfs[gpu_walls.num_surfs];
	s->flags = GPU_WALL_HOLE;
	if (Walls_Spans(spans))
	    return;
    }
    GpuWalls_Give();
}

static unsigned
Pixels_Left(void)
{
    return gpu_walls.f.pixels_size - gpu_walls.num_pixels;
}

void
GpuPixels_Begin(int x0, int y0, int x1, int y1)
{
    if (!gpu_walls.on)
	return;
    if (box_x1 > box_x0) {
	x0 = qmin(x0, box_x0);
	y0 = qmin(y0, box_y0);
	x1 = qmax(x1, box_x1);
	y1 = qmax(y1, box_y1);
    }
    x0 = qmax(x0, 0);
    y0 = qmax(y0, 0);
    x1 = qmin(x1, pixels_width);
    y1 = qmin(y1, pixels_height);
    if (x0 >= x1 || y0 >= y1)
	return;
    if (r_dowarp || (unsigned)(x1 - x0) * (unsigned)(y1 - y0) > Pixels_Left()) {
	GpuWalls_Give();
	return;
    }
    box_x0 = x0;
    box_y0 = y0;
    box_x1 = x1;
    box_y1 = y1;
}

/* The model that was drawn is handed over, and the depth buffer empty */
static void
Pixels_Send(void)
{
    const unsigned first = gpu_walls.num_pixels;
    gpu_pixel_t *p = gpu_walls.f.pixels + first;
    int x, y;

    for (y = box_y0; y < box_y1; y++) {
	short *z = pixels_z + y * pixels_width;
	const byte *pix = (const byte *)d_viewbuffer + d_scantable[y];

	for (x = box_x0; x < box_x1; x++) {
	    if (x + 4 <= box_x1) {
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
    }
    box_x0 = box_x1 = box_y0 = box_y1 = 0;
    gpu_walls.num_pixels = (unsigned)(p - gpu_walls.f.pixels);
    if (gpu_walls.num_pixels > first)
	gpu_walls.f.queue_pixels(first, gpu_walls.num_pixels - first, false);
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
    if (box_x1 > box_x0)
	Pixels_Send();
}

/* All of the frame so far is drawn by the CPU, and so is the rest of it */
void
GpuWalls_Give(void)
{
    const float sorigin = d_sdivzorigin, sstepu = d_sdivzstepu, sstepv = d_sdivzstepv;
    const float torigin = d_tdivzorigin, tstepu = d_tdivzstepu, tstepv = d_tdivzstepv;
    const float zorigin = d_ziorigin, zstepu = d_zistepu, zstepv = d_zistepv;
    const fixed16_t sadj = sadjust, tadj = tadjust, sbb = bbextents, tbb = bbextentt;
    pixel_t *const block = cacheblock;
    const int blockwidth = cachewidth;
    surfcache_t *const cache = pcurrentcache;
    unsigned i;

    if (!gpu_walls.on)
	return;
    GpuPixels_End();
    gpu_walls.on = false;
    D_SetZBuffer(world_z);
    if (gpu_walls.num_surfs)
	walls_rest = WALLS_REST;
    for (i = 0; i < gpu_walls.num_pieces; i++) {
	const gpu_piece_t *p = &gpu_walls.f.pieces[i];
	const gpu_surf_t *s  = &gpu_walls.f.surfs[p->surf];
	espan_t span;

	if (p->length >> 16)
	    continue;		/* (it is of the span before) */
	span.u     = (int)(p->at & 0xffff);
	span.v     = (int)(p->at >> 16);
	span.count = (int)(p->length & 0xffff);
	span.pnext = NULL;
	if (s->flags & GPU_WALL_HOLE) {
	    memset(d_pzbuffer + d_zwidth * span.v + span.u, 0,
		   (size_t)span.count * sizeof(*d_pzbuffer));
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
	    cacheblock    = (pixel_t *)((byte *)sc_base + s->texels);
	    cachewidth    = (int)s->width;
	    pcurrentcache = (surfcache_t *)((byte *)cacheblock
					    - offsetof(surfcache_t, data));
	    D_DrawSpans(&span);
	}
	D_DrawZSpans(&span);
    }
    gpu_walls.num_pieces = gpu_walls.num_surfs = 0;

    d_sdivzorigin = sorigin; d_sdivzstepu = sstepu; d_sdivzstepv = sstepv;
    d_tdivzorigin = torigin; d_tdivzstepu = tstepu; d_tdivzstepv = tstepv;
    d_ziorigin = zorigin; d_zistepu = zstepu; d_zistepv = zstepv;
    sadjust = sadj; tadjust = tadj; bbextents = sbb; bbextentt = tbb;
    cacheblock = block; cachewidth = blockwidth; pcurrentcache = cache;
}
