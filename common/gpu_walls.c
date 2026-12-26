/* gpu_walls.c - the world's surfaces for the GPU to fill (gpu_walls.h) */

#include <stddef.h>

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

void
GpuWalls_Begin(gpu_piece_t *pieces, gpu_surf_t *surfs, byte *texels,
	       unsigned texels_size)
{
    gpu_walls.pieces      = pieces;
    gpu_walls.surfs       = surfs;
    gpu_walls.texels      = texels;
    gpu_walls.texels_size = texels_size;
    gpu_walls.num_pieces = gpu_walls.num_surfs = 0;
    gpu_walls.num_copies = gpu_walls.texels_used = 0;
    gpu_walls.on = !walls_rest;
    if (walls_rest)
	walls_rest--;
    if (!++walls_frame)
	walls_frame = 1;
}

void
GpuWalls_End(void)
{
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
	|| size > gpu_walls.texels_size - gpu_walls.texels_used)
	return false;
    memcpy(gpu_walls.texels + gpu_walls.texels_used, cache->data, size);
    c = &gpu_walls.copies[gpu_walls.num_copies++];
    c->from = gpu_walls.texels_used;
    c->to   = at;
    c->size = size;
    gpu_walls.texels_used += (size + 3) & ~3u;
    if (gpu_walls.texels_used > gpu_walls.texels_size)
	gpu_walls.texels_used = gpu_walls.texels_size;
    cache->gpu_copy = walls_copy;
    return true;
}

static qboolean
Walls_Spans(const espan_t *span)
{
    const unsigned surf = gpu_walls.num_surfs;
    gpu_piece_t *p = gpu_walls.pieces + gpu_walls.num_pieces;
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

    s = &gpu_walls.surfs[gpu_walls.num_surfs];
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
	s = &gpu_walls.surfs[gpu_walls.num_surfs];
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
    gpu_walls.on = false;
    if (gpu_walls.num_surfs)
	walls_rest = WALLS_REST;
    for (i = 0; i < gpu_walls.num_pieces; i++) {
	const gpu_piece_t *p = &gpu_walls.pieces[i];
	const gpu_surf_t *s  = &gpu_walls.surfs[p->surf];
	espan_t span;

	if (p->length >> 16)
	    continue;		/* (it is of the span before) */
	span.u     = (int)(p->at & 0xffff);
	span.v     = (int)(p->at >> 16);
	span.count = (int)(p->length & 0xffff);
	span.pnext = NULL;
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
