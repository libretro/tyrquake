/*
 * Hardware rasteriser shared by the Vulkan, Direct3D 9, 11 and 12
 * backends.
 *
 * hw_render.c holds everything that does not depend on the graphics
 * API: the level's vertex buffer, lightmap atlas and texture cache, the
 * per-frame draw list and the 2D queue.  A device (hw_vulkan.c,
 * hw_d3d9.c, hw_d3d11.c, hw_d3d12.c) owns the API objects and executes
 * the list.  Every pipeline a draw can name is made when the device
 * comes up; nothing is compiled or created by a draw.
 */

#ifndef HW_RENDER_H
#define HW_RENDER_H

#include "qtypes.h"
#include "rhi.h"

/* 32 bytes.  World vertices are in model space; a HW_PIPE_ALIAS or
 * HW_PIPE_SPRITE vertex is already projected: pos is x/w, y/w (y down)
 * and depth, lm[0] is w. */
typedef struct hw_vertex_s {
    float         pos[3];
    float         st[2];
    float         lm[2];
    unsigned char color[4];
} hw_vertex_t;

/* The shaders' uniform block (std140), 128 bytes. */
typedef struct hw_consts_s {
    float mvp[16];
    float eye_time[4];
    float params[4];
    float tone[4];
    float color[4];
} hw_consts_t;

enum {
    HW_PIPE_WORLD = 0,   /* world vs, lit fs, depth test + write */
    HW_PIPE_TURB,        /* world vs, turb fs, depth test + write */
    HW_PIPE_TURB_BLEND,  /* as TURB, alpha blended, no depth write */
    HW_PIPE_SKY,         /* world vs, sky fs, depth test + write */
    HW_PIPE_ALIAS,       /* screen vs, lit fs, depth test + write */
    HW_PIPE_SPRITE,      /* screen vs, flat fs, depth test + write */
    HW_PIPE_2D,          /* world vs, flat fs, alpha blended, no depth */
    HW_PIPE_SHADOW,      /* screen vs, flat fs, alpha blended, depth test */
    HW_PIPE_COUNT
};

/* Shader stages, for the devices' tables. */
enum { HW_VS_WORLD = 0, HW_VS_SCREEN, HW_VS_COUNT };
enum { HW_FS_LIT = 0, HW_FS_TURB, HW_FS_SKY, HW_FS_FLAT, HW_FS_COUNT };

typedef struct hw_pipe_desc_s {
    unsigned char vs, fs;
    unsigned char depth_test, depth_write, blend;
} hw_pipe_desc_t;

extern const hw_pipe_desc_t hw_pipe_desc[HW_PIPE_COUNT];

/* tex_create flags */
#define HW_TEX_LINEAR_CLAMP 1u   /* lightmaps; otherwise point, repeat */

#define HW_MAX_TEXTURES 4096
/* Sized for a view full of tessellated alias models. */
#define HW_MAX_VERTS    (512 * 1024)
#define HW_MAX_INDICES  (2 * 1024 * 1024)
#define HW_MAX_CONSTS   2048
#define HW_MAX_DRAWS    8192

#define HW_VB_STREAM (-1)

#define HW_DRAW_SCISSOR 1u   /* clip to the 3D view rectangle */

#define HW_NO_MOTION 0xFFFFu

typedef struct hw_draw_s {
    unsigned       first;    /* first index */
    unsigned       count;    /* index count */
    unsigned short consts;   /* index into the frame's constants */
    /* Constants to draw this again with for the motion of an entity
     * that moved, or HW_NO_MOTION: mvp as in consts, the four vectors
     * after it the columns of the matrix from this frame's clip space
     * to the last frame's (z unused; eye_time.z is the device's y_up). */
    unsigned short motion;
    short          tex0, tex1;
    short          vb;       /* static buffer, or HW_VB_STREAM */
    unsigned char  pipe;
    unsigned char  flags;
} hw_draw_t;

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

extern const hw_device_t hw_device_vulkan;
extern const hw_device_t hw_device_d3d9;
extern const hw_device_t hw_device_d3d11;
extern const hw_device_t hw_device_d3d12;
extern const hw_device_t hw_device_opengl;

/* Called by a device when its context goes away, before it destroys
 * anything: the renderer forgets every handle it holds. */
void hw_render_context_lost(void);

/* Temporal upscaler support (Vulkan, Direct3D 12): the sub-pixel
 * jitter of this frame in pixels, and the view-projection matrices a
 * device needs to write motion vectors. */
typedef struct hw_view_s {
    float jitter[2];       /* in pixels of the rendered image */
    float reproject[16];   /* this frame's clip space to last frame's */
    qboolean valid;        /* a 3D view was drawn this frame */
    qboolean reset;        /* history is not usable (new level, cut) */
} hw_view_t;

extern hw_view_t hw_view;

/* Set by a device before frame_begin returns when the frontend's
 * upscaler takes this frame. */
extern qboolean hw_upscale_active;

#endif /* HW_RENDER_H */
