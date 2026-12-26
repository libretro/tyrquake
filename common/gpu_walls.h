/* gpu_walls.h - the world's surfaces filled by the GPU
 *
 * The software renderer finds out which surface is seen where, line by line
 * (r_edge.c), and that is little work at any resolution.  Filling what it
 * found is the most of it, and is done here by a compute shader
 * (walls.comp): D_DrawSurfaces hands each surface over with its spans, and
 * the shader does with them what D_DrawSpans and D_DrawZSpans do.
 *
 * All of it is written straight into memory that the backend gives for the
 * frame.  The surface cache stays where it is, with a copy of it on the GPU
 * that is sent each block as it is built.
 *
 * What the CPU still draws over the world needs the world's pixels: it asks
 * for them (GpuWalls_Wanted), and the frame's surfaces are then drawn here
 * after all, as they were.
 */
#ifndef GPU_WALLS_H
#define GPU_WALLS_H

#include "qtypes.h"
#include "r_shared.h"

struct surfcache_s;

/* A span is cut into pieces of so many pixels; a piece is an invocation */
#define GPU_WALL_PIECE  64
#define GPU_WALL_PIECES (1 << 17)
#define GPU_WALL_SURFS  (1 << 14)
#define GPU_WALL_COPIES 4096

/* walls.comp's own: 3 words */
typedef struct gpu_piece_s {
    unsigned at;		/* the span's u, and v << 16 */
    unsigned length;		/* the span's pixels, and the piece << 16 */
    unsigned surf;
} gpu_piece_t;

#define GPU_WALL_DITHER 1u	/* D_DrawSpans16QbDither */
#define GPU_WALL_PLAIN  2u	/* one colour, in @texels */

/* 80 bytes, std430 */
typedef struct gpu_surf_s {
    float sdivz[3], zi_origin;	/* origin, step along u, step along v */
    float tdivz[3], zi_stepu;
    float zi_stepv;
    int zi_step;		/* 1/z's step along u, as in the Z buffer */
    int sadjust, tadjust;
    int bbextents, bbextentt;
    unsigned texels;		/* where in the surface cache */
    unsigned width;
    unsigned flags;
    unsigned pad[3];
} gpu_surf_t;

typedef struct gpu_copy_s {
    unsigned from, to, size;	/* in the frame's memory, in the cache */
} gpu_copy_t;

typedef struct gpu_walls_s {
    /* the backend's, for one frame */
    gpu_piece_t *pieces;
    gpu_surf_t *surfs;
    byte *texels;
    unsigned texels_size;

    unsigned num_pieces, num_surfs, num_copies, texels_used;
    gpu_copy_t copies[GPU_WALL_COPIES];
    /* The GPU draws the walls of this frame */
    qboolean on;
} gpu_walls_t;

extern gpu_walls_t gpu_walls;

/* Backend: a frame begins, with its memory; it is over.  The GPU's copy of
 * the surface cache is as good as empty. */
void GpuWalls_Begin(gpu_piece_t *pieces, gpu_surf_t *surfs, byte *texels,
		    unsigned texels_size);
void GpuWalls_End(void);
/* A view is drawn; one before it in the same frame is covered by it */
void GpuWalls_NewView(void);
void GpuWalls_Forget(void);

/* A surface with the globals D_DrawSpans goes by.  False: draw it here. */
qboolean GpuWalls_Surface(const espan_t *spans, struct surfcache_s *cache,
			  qboolean dither);
qboolean GpuWalls_Plain(const espan_t *spans, int color);

/* @cache is about to be another's, or drawn anew */
void GpuWalls_BlockGoes(const struct surfcache_s *cache);

void GpuWalls_Give(void);
/* The CPU is about to read or write the view's pixels or their depth */
#define GpuWalls_Wanted() do { if (gpu_walls.on) GpuWalls_Give(); } while (0)

#endif /* GPU_WALLS_H */
