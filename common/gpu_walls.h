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
 * A model that the CPU draws (far away, Phong shaded, in coloured light) is
 * drawn into a depth buffer with nothing in it, and what comes of it is
 * handed over as pixels, each with its depth, for the GPU to test against
 * the world (pixels.comp). So are the pixels that a shadow darkens.
 *
 * What the CPU otherwise draws over the world needs the world's pixels: it
 * asks for them (GpuWalls_Wanted), and the frame's surfaces are then drawn
 * here after all, as they were.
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
#define GPU_WALL_HOLE   4u	/* sky or liquid: it is infinitely far */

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

/* pixels.comp's own */
typedef struct gpu_pixel_s {
    unsigned at;		/* u, and v << 16 */
    unsigned what;		/* the colour, and the depth << 16 */
} gpu_pixel_t;

/* The backend's, for one frame */
typedef struct gpu_frame_s {
    gpu_piece_t *pieces;
    gpu_surf_t *surfs;
    byte *texels;
    gpu_pixel_t *pixels;
    unsigned texels_size, pixels_size;
    /* The pixels are drawn, or darkened, after what was handed over before
     * them and before what comes after. None of them is there twice. */
    void (*queue_pixels)(unsigned first, unsigned count, qboolean darken);
} gpu_frame_t;

typedef struct gpu_walls_s {
    gpu_frame_t f;

    unsigned num_pieces, num_surfs, num_copies, texels_used, num_pixels;
    gpu_copy_t copies[GPU_WALL_COPIES];
    /* The GPU draws the walls of this frame */
    qboolean on;
} gpu_walls_t;

extern gpu_walls_t gpu_walls;

/* Backend: what is kept for a resolution; a frame begins, with its memory;
 * it is over.  The GPU's copy of the surface cache is as good as empty. */
qboolean GpuWalls_Init(int width, int height);
void GpuWalls_Shutdown(void);
void GpuWalls_Begin(const gpu_frame_t *frame);
void GpuWalls_End(void);
/* A view is drawn; one before it in the same frame is covered by it */
void GpuWalls_NewView(void);
void GpuWalls_Forget(void);

/* A surface with the globals D_DrawSpans goes by.  False: draw it here. */
qboolean GpuWalls_Surface(const espan_t *spans, struct surfcache_s *cache,
			  qboolean dither);
qboolean GpuWalls_Plain(const espan_t *spans, int color);
/* What the GPU draws there itself has no depth yet */
void GpuWalls_Hole(const espan_t *spans);

/* The CPU draws a model, or a part of one, within these pixels, as it always
 * does.  A shadow's pixels: false, darken them here.  The model is complete. */
void GpuPixels_Begin(int x0, int y0, int x1, int y1);
qboolean GpuPixels_Shade(int x, int y, int count, float zi, float zi_step);
void GpuPixels_End(void);

/* @cache is about to be another's, or drawn anew */
void GpuWalls_BlockGoes(const struct surfcache_s *cache);

void GpuWalls_Give(void);
/* The CPU is about to read or write the view's pixels or their depth */
#define GpuWalls_Wanted() do { if (gpu_walls.on) GpuWalls_Give(); } while (0)

#endif /* GPU_WALLS_H */
