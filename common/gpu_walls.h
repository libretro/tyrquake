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
struct sspan_s;

/* A span is cut into pieces of so many pixels; a piece is an invocation */
#define GPU_WALL_PIECE  64
#define GPU_WALL_PIECES (1 << 19)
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
#define GPU_WALL_FENCE  4u	/* D_DrawFenceSpans */
#define GPU_WALL_TURB   8u	/* liquid; @width: phase | alpha << 8 */
#define GPU_WALL_ZTEST  16u	/* where nothing is nearer, and it leaves no depth */
#define GPU_WALL_SKY    32u	/* the record is a gpu_sky_t */
#define GPU_WALL_BOX    64u	/* and the next a gpu_skybox_t */
#define GPU_WALL_GLASS  128u	/* D_DrawGlassSpans, by @over's colours */
#define GPU_WALL_TAB    256u	/* liquid by r_overtab, which is at @table */
#define GPU_WALL_SPRITE 512u	/* D_SpriteDrawSpans; GLASS: laid over */
#define GPU_WALL_ADDS   2048u	/* the CPU's: SPRITE_ADD */
#define GPU_WALL_COVER  4096u	/* SPRITE: a texel says by which over, from @over
				 * on, or by none */
#define GPU_WALL_PART   1024u	/* Draw_Part in a tint: @sadjust and @tadjust are
				 * where it is, @bbextents its first texel,
				 * @zi_step how often each is there */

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
    unsigned over;		/* which of the frame's gpu_walls.over */
    unsigned table;		/* where in the texels: palmap2, or r_overtab */
    unsigned look;		/* the CPU's: alpha, and how << 8; a sprite's
				 * alpha, and its colour << 8 */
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

/* Half-Life's sky, the pictures of its sides */
typedef struct gpu_skybox_s {
    unsigned texels[6], size[6];	/* the width, and the height << 16 */
    unsigned pad[8];
} gpu_skybox_t;

typedef struct gpu_copy_s {
    unsigned from, to, size;	/* in the frame's memory, in the cache */
} gpu_copy_t;

/* cs_pixels.comp's own */
typedef struct gpu_pixel_s {
    unsigned at;		/* u, and v << 16; an over's bits << 11, << 27 */
    unsigned what;		/* the colour, what to do, and the depth << 16 */
} gpu_pixel_t;
/* What to do: where nothing is nearer, */
#define GPU_PIXEL_DRAW   0u		/* it is drawn, and goes the way @over */
#define GPU_PIXEL_DARKEN (1u << 8)	/* what is there is darkened */
#define GPU_PIXEL_TINT   (2u << 8)	/* r_tinttab has what becomes of it */
#define GPU_PIXEL_OVER   (3u << 8)	/* r_overtab does */
#define GPU_PIXEL_BLEND  (4u << 8)	/* it is laid over it by an over */
#define GPU_PIXEL_WHAT   (7u << 8)
#define GPU_PIXEL_DEPTH  (8u << 8)	/* and leaves its depth */

/* An over: how 256 colours are laid over 256.  For each of the ones red,
 * green << 8 and blue << 16 to add, for each of the others what is left of
 * it; a quarter of the sums, to 63, is what palmap2 is asked. */
#define GPU_OVERS 128
typedef struct gpu_over_s { unsigned adds[256], leaves[256]; } gpu_over_t;

#define GPU_ROW_PIECE 128	/* (255 is the most that gpu_row_t can say) */
/* cs_models.comp's own: no more than GPU_ROW_PIECE pixels of a row of a
 * triangle, */
typedef struct gpu_row_s {
    unsigned at;		/* u, and v << 16 */
    unsigned length;		/* the pixels, and the triangle << 8 */
    int texel;			/* the first one's, from the skin's start */
    unsigned frac;		/* of s, and of t << 16 */
    int light, zi;
    float normal[3];
} gpu_row_t;

/* what goes on from pixel to pixel, */
typedef struct gpu_tri_s {
    int zi_step, light_step, texel_step;
    unsigned frac_step;
    float normal_step[3];
    unsigned model;
    float way[6];		/* an upscaler's (d_polyset_bend): how far
				 * across and down; the same by x, and by y */
} gpu_tri_t;

/* and what it is a part of.  Where things are is where in the texels. */
typedef struct gpu_model_s {
    unsigned flags;
    unsigned skin, width, size;	/* (its last byte) */
    unsigned colormap;
    unsigned fullbrights;	/* the first colour that shines */
    int ambient;
    float shade, light[3], half[3];
    unsigned color[3];
    unsigned specular, palette, palmap;
    unsigned over, table;	/* (the last two kinds') */
    unsigned pad[2];
} gpu_model_t;
#define GPU_MODEL_HOLES  1u
#define GPU_MODEL_RGB    2u	/* coloured light */
#define GPU_MODEL_PHONG  4u
#define GPU_MODEL_SHINE  8u
#define GPU_MODEL_DITHER 16u
#define GPU_MODEL_OWN    32u	/* no colour shines */
#define GPU_MODEL_FIRST  64u	/* HOLES: texel 0 is one, not 255 */
/* Light comes through these: their triangles go one over another */
#define GPU_MODEL_MIX    128u	/* by @over; leaves no depth */
#define GPU_MODEL_VEIL   256u	/* by @table, which is r_overtab, */
#define GPU_MODEL_ODD    512u	/* of the odd texels alone, */
#define GPU_MODEL_TINT   1024u	/* or r_tinttab, by the texel */
#define GPU_MODEL_LAID   (GPU_MODEL_MIX | GPU_MODEL_VEIL)

#define GPU_ROWS   (1 << 17)	/* (all that the shader has bits for) */
#define GPU_TRIS   (1 << 15)
#define GPU_MODELS 4096

/* The renderer's, for one frame */
typedef struct gpu_frame_s {
    gpu_piece_t *pieces;
    gpu_surf_t *surfs;
    byte *texels;
    gpu_pixel_t *pixels;
    gpu_row_t *rows;
    gpu_tri_t *tris;
    gpu_model_t *models;
    unsigned texels_size, pixels_size;
    /* Room in the GPU's texels after the surface cache */
    unsigned more_texels;
    /* These pieces are drawn, or these pixels are drawn or darken, after what
     * was handed over before them and before what comes after.  None of them
     * is there twice. */
    void (*queue_spans)(unsigned first, unsigned count);
    void (*queue_pixels)(unsigned first, unsigned count);
    /* These rows are of models, and may lie over one another */
    void (*queue_rows)(unsigned first, unsigned count);
    /* These are of GPU_MODEL_LAID, and none lies over another */
    void (*queue_veils)(unsigned first, unsigned count);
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
    unsigned num_rows, num_tris, num_models, rows_queued;
    unsigned num_overs;
    gpu_over_t over[GPU_OVERS];
    /* Where in the texels these are, if they are */
    unsigned tint_at, over_at, colours_at;
    /* The GPU draws the view of this frame */
    qboolean on;
    qboolean warp;		/* and has the view ripple */
    /* An upscaler takes the picture: the view is off its place by @jitter
     * pixels, and what is drawn moves as @motion says, which goes into the
     * flags of a surface or a model (GpuMotion_*) */
    qboolean moves;
    unsigned motion;
    float jitter[2];
    /* How much smaller a texture's level is taken for the size of what comes
     * out of it: 1, or less */
    float sharp;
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
/* What was in this memory is about to be gone, or another */
void GpuWalls_Gone(const void *data, int size);

/* For an upscaler: which way everything in the view went since the last one.
 * A frame begins, whose view is off by so much; what is drawn from here on is
 * of this entity, whose axes and origin these are (an id of -1 rides with the
 * eye); it is the level's again.  At the end of a frame the motions are
 * written for cs_motion.frag: 12 floats each, GPU_MOTIONS of them at most.
 * False: there is no last view to tell it by. */
#define GPU_MOTIONS 256
#define GPU_MOTIONS_MOST 128	/* in use: a pixel has 7 bits for them */
/* A model whose shape changes has moved as well: the two poses it stands
 * between (where in it they are), and how far it is from the first.  Comes
 * back as it was in the last view. */
typedef struct gpu_pose_s {
    const void *model;
    int pose[2];
    float blend;
} gpu_pose_t;
void GpuMotion_Begin(const float *jitter, float sharp);
void GpuMotion_Entity(int id, const float *x, const float *y, const float *z,
		      const float *origin, gpu_pose_t *pose);
#define GpuMotion_Level() (gpu_walls.motion = 0)
/* How much further this point of what is drawn came than all of it did, which
 * was there: in the view, across and down in pixels times z, and z.  Call it
 * after GpuMotion_Entity. */
void GpuMotion_Bend(const float *now, const float *was, float *way);
/* What that was for leaves no depth, and is all of it at 1/z @z */
void GpuMotion_Flat(float z);
/* Small things, by how many pixels further back they were than what stands
 * there would have been: many ways are one.  For GPU_PIXEL_DRAW's @over, and
 * GPU_PIXEL_TINT's, which leaves no depth: @z is its 1/z, else 0. */
int GpuMotion_Way(float x, float y, float z);
qboolean GpuMotion_End(float *out);
/* Is the eye elsewhere than it was, and did not get there by moving?  Then the
 * last view says nothing of this one (a teleporter, a saved game, another
 * camera), and a view begins without one before it. */
qboolean GpuMotion_Leapt(const float *was);
void GpuMotion_View(void);
void GpuMotion_Lost(void);	/* no view this time */
void GpuMotion_Forget(void);	/* other models may be where they were */

/* A surface with the globals D_DrawSpans goes by.  False: draw it here. */
qboolean GpuWalls_Surface(const espan_t *spans, struct surfcache_s *cache,
			  qboolean dither);
qboolean GpuWalls_Plain(const espan_t *spans, int color);
/* A liquid, with the globals Turbulent8 goes by; the sky */
qboolean GpuWalls_Turb(const espan_t *spans, int phase, int alpha, qboolean ztest);
/* The same by r_overtab; a surface with holes; glass, of a Half-Life look */
qboolean GpuWalls_OwnTurb(const espan_t *spans, int phase);
qboolean GpuWalls_Fence(const espan_t *spans, struct surfcache_s *cache);
struct hl_look_s;
qboolean GpuWalls_Glass(const espan_t *spans, struct surfcache_s *cache,
			const struct hl_look_s *look);
qboolean GpuWalls_Sky(const espan_t *spans);
/* A sprite, with the globals D_SpriteDrawSpans goes by; a part of a picture in
 * a tint (@texels NULL: a plain one) from @u to @end, @v to @down of the view,
 * where its first texel is at @x, @y.  These may lie over one another.
 * False: draw it some other way. */
/* A square particle that light comes through (r_tinttab); false: as pixels */
qboolean GpuWalls_Particle(int u, int v, int wide, int high, int color, int z);
qboolean GpuWalls_Sprite(const struct sspan_s *spans, int height, int over);
typedef struct gpu_part_s {
    const byte *texels;
    int width, height, first;	/* of all of the picture */
    int x, y, scale, over;
    int u, end, v, down;
} gpu_part_t;
qboolean GpuWalls_Part(const gpu_part_t *part);
/* d_sprite.c: draws a row as it does, for a frame that was given back */
void D_SpriteRow(const struct sspan_s *row, unsigned flags, unsigned look);
void D_MixTables(const gpu_over_t *over);	/* D_MixOver's; NULL: D_MixStart's */
void D_CoverRow(const struct sspan_s *row, const gpu_over_t *overs, unsigned look);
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
void GpuWalls_DrawPixels(unsigned first, unsigned count);
void GpuWalls_DrawRows(unsigned first, unsigned count);
void GpuWalls_DrawWarp(void);

/* The number of an over, which @make fills for the first who asks with this
 * @key in a frame (no more than 8 bytes); -1: there is no room */
int GpuWalls_OverFor(const byte *key, void (*make)(gpu_over_t *over));

/* The CPU draws a model, or a part of one, within these pixels, as it always
 * does.  A shadow's pixels: false, darken them here.  The model is complete. */
void GpuPixels_Begin(int x0, int y0, int x1, int y1);
qboolean GpuPixels_Shade(int x, int y, int count, float zi, float zi_step);
void GpuPixels_End(void);

/* A model's triangles that the GPU fills.  First what they are of; false: it
 * cannot.  Then for each triangle whether there is room for so many rows of
 * it, and what goes on from pixel to pixel; and then where each row starts,
 * which is written to by who asks. */
typedef struct gpu_look_s {
    gpu_model_t m;
    const byte *skin, *colormap;
    const int *specular;	/* 256 */
    const byte *colors;		/* of GPU_MODEL_OWN: 256 of 4 */
} gpu_look_t;
qboolean GpuRows_Model(const gpu_look_t *look);
qboolean GpuRows_Tri(int rows, const gpu_tri_t *tri);
gpu_row_t *GpuRows_Next(int u, int v, int count);
/* d_polyse.c: draws one as it does, for a frame that was given back */
void D_PolysetRow(const gpu_row_t *row, const gpu_tri_t *tri, const gpu_look_t *look);

/* Pixels that do something to what is there, in the order that they come.
 * First whether there is room for so many that do @what; if not, the CPU has
 * to draw them (GpuWalls_Wanted).  What there is no room for is not drawn. */
qboolean GpuPixels_Room(int count, unsigned what);
void GpuPixels_Put(int x, int y, unsigned what, int z, int over);

/* @cache is about to be another's, or drawn anew */
void GpuWalls_BlockGoes(const struct surfcache_s *cache);

void GpuWalls_Give(void);
/* The CPU is about to read or write the view's pixels or their depth */
#define GpuWalls_Wanted() do { if (gpu_walls.on) GpuWalls_Give(); } while (0)

#endif /* GPU_WALLS_H */
