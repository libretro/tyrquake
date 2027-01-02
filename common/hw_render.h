/*
 * Hardware rasteriser shared by the Vulkan, OpenGL, Direct3D 9, 11
 * and 12, deko3d and Metal backends.
 *
 * hw_render.c holds everything that does not depend on the graphics
 * API: the level's vertex buffer, lightmap atlas and texture cache, the
 * per-frame draw list and the 2D queue.  A device (hw_vulkan.c,
 * hw_gl.c, hw_d3d9.c, hw_d3d11.c, hw_d3d12.c, hw_deko3d.c, hw_metal.c) owns the API objects and executes
 * the list.  Every pipeline a draw can name is made when the device
 * comes up; nothing is compiled or created by a draw.
 */

#ifndef HW_RENDER_H
#define HW_RENDER_H

#include "qtypes.h"
#include "rhi.h"

/* 32 bytes.  The level's and its brush models' are in model space, and
 * their color is the surface's normal, 128 for 0; those of other
 * entities (hw_entity.h) are in world space. */
typedef struct hw_vertex_s {
    float         pos[3];
    float         st[2];
    float         lm[2];
    unsigned char color[4];
} hw_vertex_t;

/* One vertex of one pose of an alias model, 8 bytes.  A draw with a posed
 * pipeline reads two of its model's poses at once, and a third array of
 * two floats a vertex with the texture coordinates; the vertex shader
 * (hw_model.vert) blends, lights and places them. */
typedef struct hw_pose_s {
    unsigned char pos[4];       /* as in the model file */
    unsigned char normal[4];    /* 0..255 for -1..1 */
} hw_pose_t;

/* A particle, 16 bytes; HW_PIPE_PARTICLE draws a square for each. */
typedef struct hw_particle_s {
    float         pos[3];
    unsigned char color[4];
} hw_particle_t;

/* Moving lights a draw can have (hw_light.frag) */
#define HW_DRAW_LIGHTS 4

/* The shaders' uniform block (std140), 256 bytes; all but HW_PIPE_LIGHT
 * have the first 128. */
typedef struct hw_consts_s {
    float mvp[16];
    float eye_time[4];
    float params[4];
    float tone[4];
    float color[4];
    /* The lights' places, and their colours; their radii and what they
     * add at least are in eye_time and params. */
    float light_pos[HW_DRAW_LIGHTS][4];
    float light_rgb[HW_DRAW_LIGHTS][4];
} hw_consts_t;
#define HW_CONSTS_BASE 128u

enum {
    HW_PIPE_WORLD = 0,   /* world fs, depth test + write, back faces culled */
    HW_PIPE_TURB,        /* turb fs, depth test + write */
    HW_PIPE_TURB_BLEND,  /* as TURB, alpha blended, no depth write, back faces culled */
    HW_PIPE_SKY,         /* sky fs, as WORLD */
    HW_PIPE_ALIAS,       /* lit fs, depth test + write, back faces culled */
    HW_PIPE_SPRITE,      /* flat fs, depth test + write */
    HW_PIPE_2D,          /* flat fs, alpha blended, no depth */
    HW_PIPE_SHADOW,      /* flat fs, alpha blended, depth test */
    HW_PIPE_MODEL,       /* as ALIAS, posed */
    HW_PIPE_MODEL_SHADOW,/* as SHADOW, posed */
    HW_PIPE_LIGHT,       /* light fs, as WORLD: with moving lights */
    HW_PIPE_PARTICLE,    /* as SPRITE, instanced */
    HW_PIPE_MODEL_PHONG, /* phong fs, as MODEL: lit at every pixel */
    HW_PIPE_PICTURE,     /* flat fs, no depth: over all that is there */
    HW_PIPE_OVER,        /* as SHADOW, back faces culled: a model */
    HW_PIPE_ADD,         /* as SHADOW, added to what is there */
    HW_PIPE_2D_ADD,      /* as 2D, added to what is there */
    HW_PIPE_COUNT
};

/* Fragment shaders, for the devices' tables.  There is a vertex
 * shader for each kind of input: hw.vert, hw_model.vert and
 * hw_particle.vert. */
enum { HW_FS_LIT = 0, HW_FS_TURB, HW_FS_SKY, HW_FS_FLAT,
       HW_FS_WORLD, HW_FS_LIGHT, HW_FS_PHONG, HW_FS_COUNT };

/* What a pipeline's vertices are read from */
enum {
    HW_IN_VERTEX = 0,    /* hw_vertex_t */
    HW_IN_POSES,         /* two of hw_pose_t, and texture coordinates */
    HW_IN_PARTICLES,     /* corners (two floats), and a hw_particle_t for
                          * each instance */
    HW_IN_COUNT,
    /* The same in the motion pass, with those of the last frame */
    HW_IN_POSES_WAS = HW_IN_COUNT,
    HW_IN_PARTICLES_WAS,
    HW_IN_ALL
};

typedef struct hw_pipe_desc_s {
    unsigned char fs;
    unsigned char depth_test, depth_write;
    unsigned char blend;    /* 1: by its alpha, 2: so much of it added,
                             * or HW_BLEND_LAYER, HW_BLEND_LAID */
    unsigned char cull;      /* front faces go clockwise in the picture */
    unsigned char input;     /* HW_IN_* */
} hw_pipe_desc_t;

extern const hw_pipe_desc_t hw_pipe_desc[HW_PIPE_COUNT];

/* tex_create flags */
#define HW_TEX_LINEAR_CLAMP 1u   /* lightmaps; otherwise point, repeat */
#define HW_TEX_PICTURE      2u   /* what HW_DRAW_GRAB copies to; not uploaded to */

#define HW_MAX_TEXTURES 4096
/* Sized for a view full of tessellated alias models. */
#define HW_MAX_VERTS    (512 * 1024)
#define HW_MAX_INDICES  (2 * 1024 * 1024)
#define HW_MAX_CONSTS   4096
#define HW_MAX_DRAWS    8192

#define HW_VB_STREAM (-1)

#define HW_DRAW_SCISSOR 1u   /* clip to the 3D view rectangle */
/* The picture as it is before this draw is copied to tex0, a HW_TEX_PICTURE
 * of the picture's size.  Not with an upscaler. */
#define HW_DRAW_GRAB    2u
/* Its motion is only where tex0 has it hide half of what is behind it */
#define HW_DRAW_CUT     4u
/* Blends of the layer that an upscaler's 2D goes into (hw_layer.frag): as 1,
 * with the alpha kept, and a layer over what is there */
#define HW_BLEND_LAYER 3
#define HW_BLEND_LAID  4
/* Light comes through it, which an upscaler is told (hw_mask.frag) */
#define HW_DRAW_THROUGH 8u

#define HW_NO_MOTION 0xFFFFu
#define HW_STAYS     0xFFFEu  /* it is over the view and does not move with it */

typedef struct hw_draw_s {
    unsigned       first;    /* first index */
    unsigned       count;    /* index count */
    unsigned short consts;   /* index into the frame's constants */
    /* Constants to draw this again with for the motion of an entity
     * that moved, or HW_NO_MOTION or HW_STAYS: mvp as in consts, the four vectors
     * after it the columns of the matrix that took the same vertices to
     * the last frame's clip space.  Their z is free: eye_time.z is the device's
     * y_up, params.z and tone.z are the vertex shader's. */
    unsigned short motion;
    short          tex0, tex1;
    short          vb;       /* static buffer, or HW_VB_STREAM */
    unsigned char  pipe;
    unsigned char  flags;
    /* Where in vb, in bytes, the two poses and the texture coordinates
     * are; or the particles, in pose[0], and the corners, in st.  And how
     * many vertices those have. */
    unsigned       pose[2], st, verts;
    unsigned       instances;
    /* The motion pass: where the poses or the particles of the last frame
     * are, set when motion is. */
    unsigned       was[2];
} hw_draw_t;

/* From which of the draws on all are over the view: num_draws for none */
unsigned hw_first_over(const hw_draw_t *draws, unsigned num_draws);

/* Storage the device lends for one frame, write only. */
typedef struct hw_frame_s {
    hw_vertex_t *verts;
    unsigned    *indices;
    hw_consts_t *consts;
    unsigned     consts_stride;  /* bytes from one block to the next */
} hw_frame_t;

typedef struct hw_device_s {
    const char       *name;
    rhi_backend_kind  kind;
    int               y_up;      /* clip space +Y is up (Direct3D) */

    qboolean (*init)(void);      /* asks the frontend for the context */
    void     (*shutdown)(void);

    /* Counts the contexts made so far, 0 while there is none: the
     * renderer rebuilds its resources when it changes. */
    unsigned (*generation)(void);

    int      (*tex_create)(int w, int h, int levels, unsigned flags);
    void     (*tex_upload)(int tex, int level, int x, int y, int w, int h,
                           const unsigned char *rgba, int pitch);
    void     (*tex_destroy)(int tex);
    /* Memory to write a w by h block of level 0 into, taken as the upload
     * when the frame is recorded; NULL (the entry or its answer) where
     * the device cannot lend, and the caller then uses tex_upload. */
    unsigned char *(*tex_lend)(int tex, int x, int y, int w, int h, int *pitch);

    int      (*vb_create)(const hw_vertex_t *v, unsigned count);
    void     (*vb_destroy)(int vb);

    /* False when there is nothing to draw into this frame.  w and h
     * come in as the view's size; a device whose frontend upscales
     * sets hw_upscale_active and changes them to the size to render. */
    qboolean (*frame_begin)(int *w, int *h, hw_frame_t *frame);
    /* Draws the list into the frame's image and hands it to the
     * frontend.  scissor is x, y, w, h of the 3D view in the image. */
    void     (*frame_end)(const hw_draw_t *draws, unsigned num_draws,
                          unsigned num_verts, unsigned num_indices,
                          unsigned num_consts, const int *scissor);

    /* Memory to build a vertex buffer of up to count vertices in, and
     * the buffer made of the first used of them (-1 on failure, as
     * vb_create).  The memory is written only, never read.  NULL (the
     * entry or its answer) where the device cannot lend: the caller
     * then builds in memory of its own and uses vb_create. */
    hw_vertex_t *(*vb_lend)(unsigned count, int *vb);
    int      (*vb_done)(int vb, unsigned used);
} hw_device_t;

/* The software renderer's picture made by compute shaders (hw_compute.c)
 * goes through the same devices: a frame is then no list of draws but these
 * jobs, and cs_final's triangle over the image.  What they work with is one
 * buffer of the frame's own, which the CPU writes, and two that the device
 * keeps.  Vulkan and Direct3D 12. */
#define HW_CS_DATA_SIZE (38u * 1024u * 1024u)   /* the slot's staging memory */
enum { HW_CS_SPANS, HW_CS_PIXELS, HW_CS_WARP, HW_CS_MODELS, HW_CS_COUNT };

typedef struct hw_cs_job_s {
    unsigned what;         /* HW_CS_* */
    unsigned groups;
    unsigned push[8];      /* the shader's constants */
} hw_cs_job_t;

typedef struct hw_cs_copy_s {
    unsigned from, to, size;    /* in bytes: in data, in texels */
} hw_cs_copy_t;

typedef struct hw_cs_s {
    /* Set before the device comes up: how large to make the two, in bytes */
    unsigned frame_size, texels_size;
    /* The device's, from a frame_begin on */
    unsigned char *data;
    /* For frame_end.  Jobs are done one after another, after the copies. */
    const hw_cs_copy_t *copies;
    const hw_cs_job_t *jobs;
    unsigned num_copies, num_jobs;
    unsigned final_push[8];
} hw_cs_t;
/* NULL: the devices rasterise */
extern hw_cs_t *hw_cs;

/* The size of its picture is the core option's and no upscaler's; but one
 * that takes such a picture (hw_upscale_active) gets it with the depth, by
 * cs_depth, and with the motion of each pixel, by cs_motion.  Whether it does,
 * a device asks with what was asked of it. */
struct retro_hw_upscaler_request;
qboolean hw_cs_upscaled(const struct retro_hw_upscaler_request *rq, int w, int h);

extern const hw_device_t hw_device_vulkan;
extern const hw_device_t hw_device_d3d9;
extern const hw_device_t hw_device_d3d11;
extern const hw_device_t hw_device_d3d12;
extern const hw_device_t hw_device_deko3d;
extern const hw_device_t hw_device_metal;
extern const hw_device_t hw_device_opengl;

/* Called by a device when its context goes away, before it destroys
 * anything: the renderer forgets every handle it holds. */
void hw_render_context_lost(void);

/* Temporal upscaler support (Vulkan, Direct3D 12): the sub-pixel
 * jitter of this frame in pixels, and the view-projection matrices a
 * device needs to write motion vectors. */
typedef struct hw_view_s {
    float jitter[2];       /* in pixels of the rendered image */
    float sharp;           /* 1, or how much smaller a level of a texture is
                            * to be than fits these pixels (hw_sharpness) */
    int   sharper;         /* the same: this many of HW_SHARP's */
    float reproject[16];   /* this frame's clip space to last frame's */
    qboolean valid;        /* a 3D view was drawn this frame */
    qboolean reset;        /* history is not usable (new level, cut) */
} hw_view_t;

extern hw_view_t hw_view;

/* The bias of an upscaler's request (mip_bias), 0 for none.  A device has a
 * sampler for each of these, HW_SHARP_BIAS(0) is none. */
#define HW_SHARP 4
#define HW_SHARP_BIAS(i) ((i) ? -0.5f - 0.5f * (float)(i) : 0.0f)
/* How many places in a pixel the frames go round: as many for each of those
 * the upscaler makes of it, however large it makes them */
struct retro_hw_upscaler_request;
void hw_jitter_cycle(const struct retro_hw_upscaler_request *rq, int w, int h);
void hw_sharpness(float bias);

/* The next of the offsets that a view goes through */
void hw_jitter_next(void);

/* Set by a device while its context comes up: whether it takes the posed
 * pipelines.  Without them models are blended and lit on the CPU. */
extern qboolean hw_gpu_poses;
/* The same for HW_PIPE_PARTICLE: whether it draws instances.  Without it
 * the CPU writes the four corners of every particle. */
extern qboolean hw_gpu_particles;
/* The same for HW_PIPE_LIGHT; without it moving lights go into the
 * lightmaps. */
extern qboolean hw_gpu_lights;

/* The same for HW_DRAW_GRAB: 0, or 1 when the copy's first row is the
 * picture's upper one and -1 when it is the lowest (OpenGL). */
extern int hw_can_grab;

/* How the level's textures are sampled, which are those with more than one
 * level of detail: HW_FILTER_* together.  Fixed for a frame. */
#define HW_FILTER_LINEAR  1   /* dither_filter: what the dither is instead of */
#define HW_FILTER_NO_MIPS 2   /* d_mipscale 0 */
#define HW_FILTER_COUNT   4
extern int hw_level_filter;
/* A device's samplers: point repeat, linear clamp, one for each filter */
#define HW_SAMPLER_LEVEL(filter) (2 + (filter))
#define HW_SAMPLER_COUNT  HW_SAMPLER_LEVEL(HW_FILTER_COUNT)
#define HW_SAMPLER(levels, linear) \
    ((levels) > 1 ? HW_SAMPLER_LEVEL(hw_level_filter) : (linear) ? 1 : 0)

/* Set by a device before frame_begin returns when the frontend's
 * upscaler takes this frame. */
extern qboolean hw_upscale_active;

#endif /* HW_RENDER_H */
