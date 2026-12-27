/* gpu_walls.h - the software renderer's view, filled by the GPU
 *
 * The software renderer finds out which surface is seen where, line by line
 * (r_edge.c), and that is little work at any resolution.  Filling what it
 * found is the most of it, and is done here by a compute shader
 * (cs_spans.comp): D_DrawSurfaces hands each surface over with its spans, and
 * the shader does with them what D_DrawSpans and D_DrawZSpans do, Turbulent8
 * for a liquid and D_DrawSkyScans8 for the sky.
 *
 * All of it is written straight into memory that the renderer (hw_compute.c)
 * gives for the frame.  The surface cache stays where it is, with a copy of
 * it on the GPU that is sent each block as it is built.
 *
 * Models, sprites and particles are drawn by the CPU, into a depth buffer
 * with nothing in it, and what comes of it is handed over as pixels, each
 * with its depth, for the GPU to test against the world (cs_pixels.comp).
 * So are the pixels that a shadow darkens.  vid.buffer has none of the view:
 * it is a layer over it, with the status bar, the menu and the console.
 *
 * What the CPU otherwise draws over the world needs the world's pixels: it
 * asks for them (GpuWalls_Wanted), and what was handed over is then drawn
 * here after all, as it was.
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

/* cs_spans.comp's own: 3 words */
typedef struct gpu_piece_s {
    unsigned at;		/* the span's u, and v << 16 */
    unsigned length;		/* the span's pixels, and the piece << 16 */
    unsigned surf;
} gpu_piece_t;

#define GPU_WALL_DITHER 1u	/* D_DrawSpans16QbDither */
#define GPU_WALL_PLAIN  2u	/* one colour, in @texels */
#define GPU_WALL_TURB   8u	/* liquid; @width: phase | alpha << 8 */
#define GPU_WALL_ZTEST  16u	/* where nothing is nearer, and it leaves no depth */
#define GPU_WALL_SKY    32u	/* the record is a gpu_sky_t */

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

/* The view that a sky is seen in; the same size, and flags at the same place */
typedef struct gpu_sky_s {
    float vpn[3], xcenter;
    float vright[3], ycenter;
    float vup[3], xscale;
    float yscale, speed[2];
    unsigned texels;
    unsigned flags;
    float zi_origin, zi_stepu, zi_stepv;
} gpu_sky_t;

typedef struct gpu_copy_s {
    unsigned from, to, size;	/* in the frame's memory, in the cache */
} gpu_copy_t;

/* cs_pixels.comp's own */
typedef struct gpu_pixel_s {
    unsigned at;		/* u, and v << 16 */
    unsigned what;		/* the colour, and the depth << 16 */
} gpu_pixel_t;

/* The renderer's, for one frame */
typedef struct gpu_frame_s {
    gpu_piece_t *pieces;
    gpu_surf_t *surfs;
    byte *texels;
    gpu_pixel_t *pixels;
    unsigned texels_size, pixels_size;
    /* Room in the GPU's texels after the surface cache */
    unsigned more_texels;
    /* These pieces are drawn, or these pixels are drawn or darken, after what
     * was handed over before them and before what comes after.  None of them
     * is there twice. */
    void (*queue_spans)(unsigned first, unsigned count);
    void (*queue_pixels)(unsigned first, unsigned count, qboolean darken);
    /* The frame is to be the CPU's after all: hand back what was queued.  A
     * view covers the one that was queued before it. */
    void (*give)(void);
    void (*drop)(void);
} gpu_frame_t;

typedef struct gpu_walls_s {
    gpu_frame_t f;

    unsigned num_pieces, num_surfs, num_copies, texels_used, num_pixels;
    gpu_copy_t copies[GPU_WALL_COPIES];
    unsigned num_queued;	/* of the pieces */
    /* The GPU draws the view of this frame */
    qboolean on;
    qboolean warp;		/* and has the view ripple */
} gpu_walls_t;

extern gpu_walls_t gpu_walls;

/* Renderer: what is kept for a resolution; a frame begins, with its memory;
 * it is over.  The GPU's copy of the surface cache is as good as empty. */
qboolean GpuWalls_Init(int width, int height);
void GpuWalls_Shutdown(void);
void GpuWalls_Begin(const gpu_frame_t *frame);
void GpuWalls_End(void);
/* A view is drawn; one before it in the same frame is covered by it */
void GpuWalls_NewView(void);
/* The pieces so far are drawn before what comes after them */
void GpuWalls_Cut(void);
void GpuWalls_Forget(void);

/* A surface with the globals D_DrawSpans goes by.  False: draw it here. */
qboolean GpuWalls_Surface(const espan_t *spans, struct surfcache_s *cache,
			  qboolean dither);
qboolean GpuWalls_Plain(const espan_t *spans, int color);
/* A liquid, with the globals Turbulent8 goes by; the sky */
qboolean GpuWalls_Turb(const espan_t *spans, int phase, int alpha, qboolean ztest);
qboolean GpuWalls_Sky(const espan_t *spans);
void GpuWalls_SkyChanged(void);
/* Where a view is drawn while the GPU has the walls: not into the layer */
byte *GpuWalls_Picture(void);

/* The layer: vid.buffer for a renderer that draws the view elsewhere, with
 * LAYER_NOTHING where the view is seen.  What is drawn to it stays until the
 * next view, and only the rows that something was drawn to are sent. */
#define LAYER_NOTHING 255
typedef struct gpu_layer_s {
    qboolean on;		/* there is such a renderer */
    qboolean whole;		/* it has the view too, from the CPU */
    byte changed[MAXHEIGHT];	/* since the row was sent */
    byte drawn[MAXHEIGHT];	/* since the view was cleared */
} gpu_layer_t;
extern gpu_layer_t gpu_layer;

/* A renderer begins with it or is done with it; rows of it are drawn to; a
 * view begins; a view is done */
void GpuLayer_Start(qboolean on);
void GpuLayer_Touch(int y, int height);
void GpuLayer_View(void);
void GpuLayer_ViewDone(void);
/* These rows of vid.buffer are about to be drawn to */
#define GpuWalls_Over(y, height) do { \
	if (gpu_layer.on) GpuLayer_Touch(y, height); } while (0)
/* For the renderer's give(): what it had queued, in that order */
void GpuWalls_DrawSpans(unsigned first, unsigned count);
void GpuWalls_DrawPixels(unsigned first, unsigned count, qboolean darken);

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
