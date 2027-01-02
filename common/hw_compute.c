/*
 * The software renderer's picture, made by compute shaders on Vulkan and
 * Direct3D 12 (rhi.h).
 *
 * The renderer goes through a view as it always does and finds out what is
 * seen where; the spans of the walls, of liquids and of the sky, and the
 * pixels of models, sprites and particles are handed over instead of drawn
 * (gpu_walls.h).  They become jobs for the device (hw_render.h), in the order
 * in which they came.  The status bar, the menu and the console are drawn
 * here, into vid.buffer, which is a layer over the view, and those of its
 * rows that were drawn to are sent.
 *
 * What the shaders cannot do has the CPU draw that frame, and the layer is
 * all of the picture then.
 */

#include <string.h>
#include <libretro.h>

#include "quakedef.h"
#include "d_local.h"
#include "r_local.h"
#include "client.h"
#include "screen.h"
#include "gpu_walls.h"
#include "hw_render.h"
#include "rhi.h"

extern retro_video_refresh_t video_cb;
extern retro_log_printf_t log_cb;
extern bool did_flip;
extern int sc_size;

hw_cs_t *hw_cs;

/* Where things are in the frame's memory, in bytes.  Every size is the most
 * that a picture of any size has. */
#define CS_PALETTE 0u		/* 256 words, then two waves of 256: they are
				 * not quite the same in their second half */
#define CS_WAVES   1024u
#define CS_RIPPLE  2048u
#define CS_ROWS    3072u	/* D_WarpLine's two (cs_final.frag) */
#define CS_COLUMNS (CS_ROWS + 1208u * 4u)
#define CS_PIECES  (CS_COLUMNS + 1928u * 4u)
#define CS_SURFS   (CS_PIECES + GPU_WALL_PIECES * 12u)
#define CS_TEXELS  (CS_SURFS + GPU_WALL_SURFS * 80u)
#define CS_TEXELS_SIZE (8u << 20)
#define CS_LAYER   (CS_TEXELS + CS_TEXELS_SIZE)
#define CS_ROWS_AT (CS_LAYER + MAXWIDTH * MAXHEIGHT + GPU_MOTIONS * 48u + 32u)
#define CS_TRIS    (CS_ROWS_AT + GPU_ROWS * 36u)
#define CS_MODELS  (CS_TRIS + GPU_TRIS * 56u)
#define CS_OVERS   (CS_MODELS + GPU_MODELS * 96u)
#define CS_MOTIONS (CS_ROWS_AT - GPU_MOTIONS * 48u - 32u)
#define CS_PIXELS  (CS_OVERS + GPU_OVERS * 2048u)	/* (right after them) */
#define CS_PIXELS_COUNT ((HW_CS_DATA_SIZE - CS_PIXELS) / 8u)

/* And in the texels that the device keeps: the surface cache, other
 * textures, the layer */
#define CS_CACHE_SIZE (10u << 20)
#define CS_MORE_SIZE  (8u << 20)
#define CS_LAYER_AT   (CS_CACHE_SIZE + CS_MORE_SIZE)

/* The view, in words, and where it is once it has rippled */
#define CS_VIEW (MAXWIDTH * MAXHEIGHT)

/* A frame has this many jobs, or the CPU draws it */
#define CS_JOBS 4096

static const hw_device_t *cs_dev;
static unsigned cs_gen;
static int cs_width, cs_height;
static qboolean cs_in_frame;
static qboolean cs_forgot;	/* the view has no models yet */
static qboolean cs_seen;	/* the GPU drew the view, to its end */
static unsigned cs_view;		/* where it is now: 0, or CS_VIEW */
static unsigned cs_ripple;	/* the phase it ripples in and one more, or 0 */
static hw_cs_t cs;
static hw_cs_job_t cs_jobs[CS_JOBS];
static hw_cs_copy_t cs_copies[GPU_WALL_COPIES + MAXHEIGHT];

static unsigned *
Cs_Job(unsigned what, unsigned count)
{
    hw_cs_job_t *j;

    if (!gpu_walls.on)
	return NULL;
    if (cs.num_jobs == CS_JOBS) {
	GpuWalls_Give();
	return NULL;
    }
    j = &cs_jobs[cs.num_jobs++];
    j->what   = what;
    j->groups = (count + 63u) / 64u;
    return j->push;
}

static void
Cs_Spans(unsigned first, unsigned count)
{
    unsigned *push = Cs_Job(HW_CS_SPANS, count);

    if (!push)
	return;
    push[0] = first;
    push[1] = count;
    push[2] = vid.width;
    push[3] = cs_view;
    push[4] = CS_PIECES / 4u;
    push[5] = CS_SURFS / 4u;
    push[6] = CS_WAVES / 4u;
    push[7] = CS_OVERS / 4u;
}

static void
Cs_Pixels(unsigned first, unsigned count)
{
    unsigned *push = Cs_Job(HW_CS_PIXELS, count);

    if (!push)
	return;
    push[0] = first;
    push[1] = count;
    push[2] = vid.width;
    push[3] = cs_view;
    push[4] = CS_PIXELS / 4u;
    push[5] = gpu_walls.tint_at;
    push[6] = gpu_walls.over_at;
    push[7] = gpu_walls.colours_at;
}

/* What models find out about their pixels is in the frame's other half, which
 * has nothing else until the view ripples into it */
static void
Cs_Models(unsigned how, unsigned first, unsigned count, unsigned groups)
{
    unsigned *push = Cs_Job(HW_CS_MODELS, groups);

    if (!push)
	return;
    push[0] = first;
    push[1] = count;
    push[2] = vid.width;
    push[3] = how;
    push[4] = how ? CS_ROWS_AT / 4u : (unsigned)scr_vrect.width;
    push[5] = CS_TRIS / 4u;
    push[6] = CS_MODELS / 4u;
    push[7] = how == 3 ? CS_OVERS / 4u : CS_VIEW;
}

static void
Cs_Rows(unsigned first, unsigned count)
{
    if (!cs_forgot) {
	const unsigned size = (unsigned)(scr_vrect.width * scr_vrect.height);

	cs_forgot = true;
	Cs_Models(0, (unsigned)scr_vrect.x | (unsigned)scr_vrect.y << 16, size, size);
    }
    Cs_Models(1, first, count, count);
    Cs_Models(2, first, count, count);
}

static void
Cs_Veils(unsigned first, unsigned count)
{
    Cs_Models(3, first, count, count);
}

static void
Cs_Warp(void)
{
    static int line[WARP_LINE(MAXWIDTH)];
    unsigned *push = Cs_Job(HW_CS_WARP, (unsigned)(scr_vrect.width * scr_vrect.height));

    if (!push)
	return;
    push[0] = (unsigned)scr_vrect.x;
    push[1] = (unsigned)scr_vrect.y;
    push[2] = (unsigned)scr_vrect.width;
    push[3] = (unsigned)scr_vrect.height;
    push[4] = vid.width;
    push[5] = CS_VIEW;
    cs_ripple = ((unsigned)(cl.time * TURB_SPEED) & (TURB_CYCLE - 1)) + 1;
    push[6] = CS_RIPPLE / 4u + cs_ripple - 1;
    push[7] = CS_ROWS / 4u;
    cs_view = CS_VIEW;
    memcpy(cs.data + CS_RIPPLE, intsintable, 1024);
    D_WarpLine(line, scr_vrect.height, scr_vrect.height);
    memcpy(cs.data + CS_ROWS, line, WARP_LINE(scr_vrect.height) * sizeof(int));
    D_WarpLine(line, scr_vrect.width, scr_vrect.width);
    memcpy(cs.data + CS_COLUMNS, line, WARP_LINE(scr_vrect.width) * sizeof(int));
}

static void
Cs_Drop(void)
{
    cs.num_jobs = 0;
    cs_forgot   = false;
}

/* The CPU does the jobs after all */
static void
Cs_Give(void)
{
    unsigned i;

    for (i = 0; i < cs.num_jobs; i++) {
	const hw_cs_job_t *j = &cs_jobs[i];

	if (j->what == HW_CS_SPANS)
	    GpuWalls_DrawSpans(j->push[0], j->push[1]);
	else if (j->what == HW_CS_PIXELS)
	    GpuWalls_DrawPixels(j->push[0], j->push[1]);
	else if (j->what == HW_CS_WARP)
	    GpuWalls_DrawWarp();
	else if (j->push[3] >= 2)
	    GpuWalls_DrawRows(j->push[0], j->push[1]);
    }
    cs.num_jobs = 0;
}

static qboolean
Cs_Init(const hw_device_t *dev)
{
    if (!dev->init)
	return false;
    memset(&cs, 0, sizeof(cs));
    cs.frame_size  = CS_VIEW * 2u * 4u;
    cs.texels_size = CS_LAYER_AT + MAXWIDTH * MAXHEIGHT;
    hw_cs       = &cs;		/* (the context may come up at once) */
    cs_gen      = 0;
    cs_in_frame = false;
    cs_width    = cs_height = 0;
    if (!dev->init()) {
	hw_cs = NULL;
	return false;
    }
    cs_dev = dev;
    GpuLayer_Start(true);
    return true;
}

static void
Cs_Shutdown(void)
{
    if (!cs_dev)
	return;
    GpuWalls_Shutdown();
    GpuLayer_Start(false);
    cs_dev->shutdown();
    cs_dev = NULL;
    hw_cs  = NULL;
}

static void
Cs_BeginFrame(void)
{
    int w = (int)vid.width, h = (int)vid.height;
    hw_frame_t unused;
    gpu_frame_t f;
    unsigned gen;

    cs_in_frame = false;
    cs_seen     = false;
    hw_upscale_active = false;
    if (!cs_dev)
	return;
    if (w != cs_width || h != cs_height) {
	if (!GpuWalls_Init(w, h))
	    return;
	GpuLayer_Start(true);
	cs_width  = w;
	cs_height = h;
    }
    gen = cs_dev->generation();
    if (!gen || !cs_dev->frame_begin(&w, &h, &unused)) {
	/* What a frame moves on is moved on all the same: the view, the
	 * console, where sound is heard from */
	scr_unseen = true;
	return;
    }
    if (gen != cs_gen) {
	cs_gen = gen;
	GpuWalls_Forget();
	memset(gpu_layer.changed, 1, sizeof(gpu_layer.changed));
    }
    cs_in_frame   = true;
    cs.num_jobs   = 0;
    cs.num_copies = 0;

    if ((unsigned)sc_size > CS_CACHE_SIZE)
	return;
    memset(&f, 0, sizeof(f));
    f.pieces       = (gpu_piece_t *)(cs.data + CS_PIECES);
    f.surfs        = (gpu_surf_t *)(cs.data + CS_SURFS);
    f.texels       = cs.data + CS_TEXELS;
    f.pixels       = (gpu_pixel_t *)(cs.data + CS_PIXELS);
    f.texels_size  = CS_TEXELS_SIZE;
    f.pixels_size  = CS_PIXELS_COUNT;
    f.queue_pixels = Cs_Pixels;
    f.queue_spans  = Cs_Spans;
    f.rows         = (gpu_row_t *)(cs.data + CS_ROWS_AT);
    f.tris         = (gpu_tri_t *)(cs.data + CS_TRIS);
    f.models       = (gpu_model_t *)(cs.data + CS_MODELS);
    f.queue_rows   = Cs_Rows;
    f.queue_veils  = Cs_Veils;
    f.give         = Cs_Give;
    f.drop         = Cs_Drop;
    f.more_texels  = CS_MORE_SIZE;
    GpuWalls_Begin(&f);
    if (hw_upscale_active) {
	hw_jitter_next();
	GpuMotion_Begin(hw_view.jitter, hw_view.sharp);
    }
}

qboolean
hw_cs_upscaled(const struct retro_hw_upscaler_request *rq, int w, int h)
{
    static unsigned told;
    const unsigned wide = (unsigned)w, high = (unsigned)h;
    /* (without a range it takes what it asks for) */
    const unsigned lw = rq->max_render_width  ? rq->min_render_width  : rq->render_width;
    const unsigned lh = rq->max_render_height ? rq->min_render_height : rq->render_height;
    const unsigned mw = rq->max_render_width  ? rq->max_render_width  : rq->render_width;
    const unsigned mh = rq->max_render_height ? rq->max_render_height : rq->render_height;
    const qboolean takes = wide >= lw && wide <= mw && high >= lh && high <= mh;

    if (!takes && told != (lw ^ (mh << 16)) && log_cb)
	log_cb(RETRO_LOG_INFO, "The upscaler takes pictures of %ux%u to %ux%u: "
	       "\"Internal resolution\" has to be in between for compute rendering\n",
	       lw, lh, mw, mh);
    told = takes ? 0 : lw ^ (mh << 16);
    return takes;
}

static void
Cs_DrawView(const refdef_t *rd)
{
    (void)rd;
    GpuLayer_View();
    cs_forgot = false;
    cs_ripple = 0;
    if (gpu_walls.on)
	cs_view = 0;
    R_RenderView();
    GpuPixels_End();
    GpuWalls_Cut();
    cs_seen = gpu_walls.on;
    if (gpu_walls.warp)
	Cs_Warp();
    GpuLayer_ViewDone();
}

/* The rows of the layer that something was drawn to */
static void
Cs_SendLayer(void)
{
    const unsigned width = vid.width;
    int y, end;

    for (y = 0; y < (int)vid.height; y = end) {
	hw_cs_copy_t *c;

	end = y + 1;
	if (!gpu_layer.changed[y])
	    continue;
	while (end < (int)vid.height && gpu_layer.changed[end])
	    end++;
	memset(gpu_layer.changed + y, 0, (size_t)(end - y));
	memcpy(cs.data + CS_LAYER + (unsigned)y * width,
	       (const byte *)vid.buffer + (unsigned)y * width, (size_t)(end - y) * width);
	c = &cs_copies[cs.num_copies++];
	c->from = CS_LAYER + (unsigned)y * width;
	c->to   = CS_LAYER_AT + (unsigned)y * width;
	c->size = (unsigned)(end - y) * width;
    }
}

static void
Cs_EndFrame(void)
{
    static const int whole[4] = { 0, 0, 0, 0 };
    static unsigned ripple_was;
    unsigned i;

    if (!cs_in_frame)
	return;
    cs_in_frame = false;
    GpuWalls_Cut();
    hw_view.valid = cs_seen && gpu_walls.on && gpu_walls.moves && !gpu_layer.whole;
    if (hw_view.valid) {
	unsigned *at = (unsigned *)(cs.data + CS_MOTIONS);

	hw_view.reset = !GpuMotion_End((float *)at);
	/* (a view that ripples is where the rows were noted) */
	at += GPU_MOTIONS * 12;
	at[0] = CS_ROWS_AT / 4u;
	at[1] = CS_TRIS / 4u;
	at[2] = CS_MODELS / 4u;
	at[3] = cs_forgot && !cs_view ? CS_VIEW : 0;
	at[7] = ripple_was | cs_ripple << 16;
	if (at[7])
	    memcpy(cs.data + CS_RIPPLE, intsintable, 1024);
	ripple_was = cs_ripple;
    } else
	GpuMotion_Lost();
    /* By how much of a pixel what is over the view is moved as well (float
     * words), and the picture's height (cs_final.inc) */
    {
	float *way = (float *)(cs.data + CS_MOTIONS) + GPU_MOTIONS * 12 + 4;
	const unsigned high = vid.height;

	way[0] = hw_view.valid ? hw_view.jitter[0] : 0.0f;
	way[1] = hw_view.valid ? hw_view.jitter[1] : 0.0f;
	memcpy(&way[2], &high, sizeof(high));
    }
    GpuWalls_End();

    memcpy(cs.data + CS_PALETTE, d_8to24table_shifted, 1024);
    memcpy(cs.data + CS_WAVES, sintable, 1024);
    memcpy(cs.data + CS_OVERS, gpu_walls.over, gpu_walls.num_overs * sizeof(gpu_over_t));
    for (i = 0; i < gpu_walls.num_copies; i++) {
	cs_copies[i].from = CS_TEXELS + gpu_walls.copies[i].from;
	cs_copies[i].to   = gpu_walls.copies[i].to;
	cs_copies[i].size = gpu_walls.copies[i].size;
    }
    cs.num_copies       = gpu_walls.num_copies;
    gpu_walls.num_copies = 0;
    Cs_SendLayer();
    cs.copies = cs_copies;
    cs.jobs   = cs_jobs;

    cs.final_push[0] = (unsigned)scr_vrect.x;
    cs.final_push[1] = (unsigned)scr_vrect.y;
    cs.final_push[2] = gpu_layer.whole ? 0 : (unsigned)scr_vrect.width;
    cs.final_push[3] = (unsigned)scr_vrect.height;
    cs.final_push[4] = vid.width;
    cs.final_push[5] = CS_LAYER_AT;
    cs.final_push[6] = cs_view;
    cs.final_push[7] = CS_MOTIONS / 4u;

    cs_dev->frame_end(NULL, 0, 0, 0, 0, whole);
    if (video_cb)
	video_cb(RETRO_HW_FRAME_BUFFER_VALID, vid.width, vid.height, 0);
    did_flip = true;
}

/* Textures are not what they were */
static void
Cs_Invalidate(const void *data, int size)
{
    if (!data)
	GpuWalls_Forget();
    else
	GpuWalls_Gone(data, size);
}

static void
Cs_SkyTexture(const byte *front, const byte *back)
{
    (void)front;
    (void)back;
    GpuWalls_SkyChanged();
}

#define CS_BACKEND(sym, label, kind_, device)				\
    static qboolean sym##_init(void) { return Cs_Init(&device); }	\
    const render_backend_t sym = {					\
	label, kind_, sym##_init, Cs_Shutdown, Cs_BeginFrame,		\
	Cs_DrawView, Cs_EndFrame,					\
	NULL, NULL, NULL, NULL, NULL, NULL, NULL, NULL,			\
	Cs_Invalidate, Cs_SkyTexture, NULL, NULL			\
    }

CS_BACKEND(g_rhi_backend_cs_vk, "vulkan compute", RHI_BACKEND_VULKAN, hw_device_vulkan);
CS_BACKEND(g_rhi_backend_cs_d3d12, "direct3d12 compute", RHI_BACKEND_D3D12,
	   hw_device_d3d12);
