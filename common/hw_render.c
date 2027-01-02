/*
 * Hardware rasteriser, the part every graphics API shares.  See
 * hw_render.h.
 *
 * The world and brush models are drawn as indexed triangles out of one
 * static vertex buffer made when a level starts, textured from RGBA
 * copies of the miptex data and lit from a lightmap atlas.  Alias
 * models, sprites and particles arrive in world space (hw_entity.h) and
 * are drawn with the world's matrix.  2D arrives through the queue_2d_*
 * hooks.
 */

#include "quakedef.h"
#include "client.h"
#include "console.h"
#include "d_iface.h"
#include "d_local.h"
#include "draw.h"
#include "host.h"
#include "hw_entity.h"
#include "hl_api.h"
#include "hl_client.h"
#include "hl_studio.h"
#include "halflife.h"
#include "hl_decal.h"
#include "hl_server.h"

extern int host_fullbrights;
#include "hw_kernel.h"
#include "hw_render.h"
#include "gpu_walls.h"
#include "model.h"
#include "r_local.h"
#include "r_shared.h"
#include "r_subdiv.h"
#include "render.h"
#include "screen.h"
#include "sys.h"
#include "vid.h"
#include "view.h"
#include "wad.h"

#include <stdlib.h>
#include <string.h>
#include <math.h>
#include <libretro.h>

extern retro_log_printf_t log_cb;
extern retro_video_refresh_t video_cb;
extern bool did_flip;
extern cvar_t v_gamma, v_brightness, v_contrast;
extern cvar_t dither_filter, d_mipscale;
extern int    coloredlights;
extern float  r_particle_step;

void R_RenderViewHW(void (*draw_world)(void));
void R_BuildLightMapHW(msurface_t *surf, unsigned char *out, int pitch,
                       qboolean dlights);

const hw_pipe_desc_t hw_pipe_desc[HW_PIPE_COUNT] = {
    /* fs          test write blend cull input */
    { HW_FS_WORLD, 1,   1,    0,    1,   0 },   /* WORLD */
    { HW_FS_TURB,  1,   1,    0,    0,   0 },   /* TURB */
    { HW_FS_TURB,  1,   0,    1,    1,   0 },   /* TURB_BLEND: a level has both sides of it */
    { HW_FS_SKY,   1,   1,    0,    1,   0 },   /* SKY */
    { HW_FS_LIT,   1,   1,    0,    1,   0 },   /* ALIAS */
    { HW_FS_FLAT,  1,   1,    0,    0,   0 },   /* SPRITE */
    { HW_FS_FLAT,  0,   0,    1,    0,   0 },   /* 2D */
    { HW_FS_FLAT,  1,   0,    1,    0,   0 },   /* SHADOW */
    { HW_FS_LIT,   1,   1,    0,    1,   HW_IN_POSES },   /* MODEL */
    { HW_FS_FLAT,  1,   0,    1,    0,   HW_IN_POSES },   /* MODEL_SHADOW */
    { HW_FS_LIGHT, 1,   1,    0,    1,   0 },   /* LIGHT */
    { HW_FS_FLAT,  1,   1,    0,    0,   HW_IN_PARTICLES },  /* PARTICLE */
    { HW_FS_PHONG, 1,   1,    0,    1,   HW_IN_POSES },   /* MODEL_PHONG */
    { HW_FS_FLAT,  0,   0,    0,    0,   0 },   /* PICTURE */
    { HW_FS_FLAT,  1,   0,    1,    1,   0 },   /* OVER */
    { HW_FS_FLAT,  1,   0,    2,    0,   0 },   /* ADD */
    { HW_FS_FLAT,  0,   0,    2,    0,   0 }    /* 2D_ADD */
};

hw_view_t hw_view;
qboolean  hw_upscale_active;
qboolean  hw_gpu_poses, hw_gpu_lights, hw_gpu_particles;
int       hw_can_grab, hw_level_filter;
static unsigned hw_jitter_index, hw_jitter_places = 16;
static int      hw_rt_w, hw_rt_h;      /* size of the image drawn into */

#define HW_FAR  32768.0f

#define LM_PAGE      1024
#define LM_MAX_PAGES 8
#define LM_MAX_BLOCK 18      /* texels a side the lightmap builder handles */

typedef struct hw_surf_s {
    unsigned       first_vert;
    unsigned short num_verts;
    unsigned char  lm_page;
    unsigned char  lit;         /* has a lightmap block */
    unsigned short lm_x, lm_y;
    int            styles[MAXLIGHTMAPS];  /* light style values baked in */
    int            dlight;      /* dynamic light was baked in */
    int            drawframe;
    /* The level's own, see "World": */
    int            group;       /* index into hw_groups, or -1 */
    int            visframe;    /* listed at this hw_vis_stamp */
    int            litframe;    /* a moving light reached it, hw_drawframe */
    unsigned       lights;      /* those that did */
    struct hw_surf_s *chain;
    const msurface_t *surf;
} hw_surf_t;

typedef struct hw_model_s {
    const model_t *model;       /* a brush model with its own surfaces */
    msurface_t    *surfaces;
    hw_surf_t     *surfs;
} hw_model_t;

/* Pointer keyed texture cache: miptex, skins, sprite frames, pics. */
typedef struct hw_texref_s {
    const void *key;
    const void *key2;
    int         w, h;
    short       tex;
    short       tex2;     /* sky: the front layer */
    unsigned char level;  /* freed with the level */
    unsigned char used;
    unsigned char framed; /* twice as large, the picture in its middle */
    unsigned    sum;      /* a skin: its translated colours */
} hw_texref_t;

#define HW_TEXREF_BITS 12
#define HW_TEXREF_SIZE (1 << HW_TEXREF_BITS)

static const hw_device_t *hw_dev;
static unsigned     hw_gen;            /* device generation resources belong to */
static qboolean     hw_in_frame;
static hw_frame_t   hw_frame;
static hw_draw_t    hw_draws[HW_MAX_DRAWS];
static unsigned     hw_num_draws, hw_num_verts, hw_num_indices, hw_num_consts;
static unsigned     hw_consts_2d;      /* constants of this frame's 2D, or ~0 */
static unsigned     hw_consts_world;   /* constants of what is in world space, or ~0 */
static int          hw_scissor[4];

static hw_texref_t  hw_texrefs[HW_TEXREF_SIZE];
static int          hw_tex_white = -1;
static int          hw_tex_picture = -1;   /* the view, to ripple under water, */
static int          hw_picture_w, hw_picture_h;         /* and its size */
static int          hw_tex_chars = -1;
static int          hw_tex_translate = -1;
static int          hw_translate_w, hw_translate_h;

static const model_t *hw_world;
static hw_model_t  *hw_models;
static int          hw_num_models;
static int          hw_level_vb = -1;
static int          hw_lm_tex[LM_MAX_PAGES];
static int          hw_lm_pages;
static int          hw_lm_alloc[LM_MAX_PAGES][LM_PAGE];
static int          hw_drawframe;
static unsigned     hw_rgba_pal[256];  /* base palette, alpha 255 */

static float        hw_viewproj[16];
static float        hw_viewproj_still[16];
static float        hw_prev_viewproj[16];
static qboolean     hw_prev_valid;
static vec3_t       hw_prev_origin;
static qboolean     hw_reproject_ok;
static unsigned     hw_view_count;
static unsigned     hw_draw_motion = HW_NO_MOTION;   /* stamped on new draws */
static void         hw_motion_forget(void);
static vec3_t       hw_modelorg;

/* Translucent liquid, drawn after everything opaque. */
#define HW_MAX_BLEND 256
static struct { unsigned first, count, consts; int tex, vb; } hw_blend[HW_MAX_BLEND];
static int          hw_num_blend;

static qboolean hw_blend_count_add(int vb, int tex, unsigned consts, unsigned first,
                                   unsigned count)
{
    if (hw_num_blend >= HW_MAX_BLEND)
        return false;
    hw_blend[hw_num_blend].vb     = vb;
    hw_blend[hw_num_blend].tex    = tex;
    hw_blend[hw_num_blend].consts = consts;
    hw_blend[hw_num_blend].first  = first;
    hw_blend[hw_num_blend].count  = count;
    hw_num_blend++;
    return true;
}

/* ------------------------------------------------------------------ */
/* Small helpers                                                       */
/* ------------------------------------------------------------------ */

static void hw_mat_mul(float *out, const float *a, const float *b)
{
    int c, r;
    float tmp[16];
    for (c = 0; c < 4; c++)
        for (r = 0; r < 4; r++)
            tmp[c * 4 + r] = a[0 * 4 + r] * b[c * 4 + 0]
                           + a[1 * 4 + r] * b[c * 4 + 1]
                           + a[2 * 4 + r] * b[c * 4 + 2]
                           + a[3 * 4 + r] * b[c * 4 + 3];
    memcpy(out, tmp, sizeof(tmp));
}

/* A view, without the part of a pixel that it is moved by: where the eye is
 * and its axes, and what takes those to clip space (hw_setup_view) */
typedef struct hw_eye_s {
    float  origin[3], right[3], up[3], ahead[3];
    double sx, sy, cx, cy, a, b;
} hw_eye_t;
static hw_eye_t hw_eye_now, hw_eye_was;

/* From one view's clip space to another's.  From the eye, and not by way of
 * the world, whose numbers are large: as little as a hundredth of a pixel
 * that is not so, in every frame, makes a picture that stands still swim. */
static void hw_from_eye_to_eye(float *out, const hw_eye_t *now, const hw_eye_t *was, double ysign)
{
    double move[3], view[3];
    int c, i;

    if (!memcmp(now, was, sizeof(*now)))
    {
        memset(out, 0, 16 * sizeof(*out));
        out[0] = out[5] = out[10] = out[15] = 1.0f;
        return;
    }
    for (i = 0; i < 3; i++)
        move[i] = (double)now->origin[i] - was->origin[i];
    for (c = 0; c < 4; c++)
    {
        /* what a clip coordinate alone is from the eye, and its share of 1 */
        const double z   = c == 3;
        const double one = c == 2 ? 1.0 / now->b : c == 3 ? -now->a / now->b : 0.0;
        const double x   = ((c == 0) - now->cx * z) / now->sx;
        const double y   = (now->cy * z - ysign * (c == 1)) / now->sy;
        double to[3];

        for (i = 0; i < 3; i++)
            to[i] = x * now->right[i] + y * now->up[i] + z * now->ahead[i] + one * move[i];
        view[0] = to[0] * was->right[0] + to[1] * was->right[1] + to[2] * was->right[2];
        view[1] = to[0] * was->up[0] + to[1] * was->up[1] + to[2] * was->up[2];
        view[2] = to[0] * was->ahead[0] + to[1] * was->ahead[1] + to[2] * was->ahead[2];
        out[c * 4 + 0] = (float)(was->sx * view[0] + was->cx * view[2]);
        out[c * 4 + 1] = (float)(ysign * (was->cy * view[2] - was->sy * view[1]));
        out[c * 4 + 2] = (float)(was->a * view[2] + was->b * one);
        out[c * 4 + 3] = (float)view[2];
    }
}

static void hw_tone(float *tone)
{
    tone[0] = v_gamma.value > 0.0f ? v_gamma.value : 1.0f;
    tone[1] = v_contrast.value;
    tone[2] = v_brightness.value;
    tone[3] = 0.0f;
}

/* The frame's constant blocks are the device's own memory where it can
 * lend it, spaced as its buffer wants them. */
#define HW_CONSTS(i) ((hw_consts_t *)((char *)hw_frame.consts \
                      + (size_t)(i) * hw_frame.consts_stride))

static hw_consts_t *hw_new_consts(unsigned *index)
{
    hw_consts_t *c;
    if (hw_num_consts >= HW_MAX_CONSTS)
        hw_num_consts = HW_MAX_CONSTS - 1;   /* reuse the last one */
    *index = hw_num_consts;
    c      = HW_CONSTS(hw_num_consts);
    hw_num_consts++;
    memset(c, 0, HW_CONSTS_BASE);
    c->color[0] = c->color[1] = c->color[2] = c->color[3] = 1.0f;
    c->params[0] = 1.0f;
    c->eye_time[3] = (float)cl.time;
    hw_tone(c->tone);
    return c;
}

/* The software renderer's liquids swing to one side only, from 0 to 16
 * texels, and the shader's from -8 to 8.  Their coordinates have the mean
 * in them; it is in what the shader takes the sine of too, and the time
 * these texels take is not in the time. */
#define HW_TURB_MEAN  ((float)((TURB_SURF_AMP) >> 16))
static unsigned hw_turb_of, hw_turb_ci;    /* consts, and what they became */

static unsigned hw_turb_consts(unsigned consts)
{
    if (hw_turb_of != consts)
    {
        hw_consts_t *c = hw_new_consts(&hw_turb_ci);
        memcpy(c, HW_CONSTS(consts), HW_CONSTS_BASE);
        c->eye_time[3] = (float)(cl.time - HW_TURB_MEAN / TURB_SPEED);
        hw_turb_of = consts;
    }
    return hw_turb_ci;
}

/* Appends a draw, or grows the last one when it continues it. */
static void hw_add_draw(int pipe, int vb, int tex0, int tex1,
                        unsigned consts, unsigned first, unsigned count,
                        unsigned flags)
{
    hw_draw_t *d;

    if (!count)
        return;
    if (hw_num_draws)
    {
        d = &hw_draws[hw_num_draws - 1];
        if (   d->pipe == pipe && d->vb == vb && d->tex0 == tex0
            && d->tex1 == tex1 && d->consts == consts && d->flags == flags
            && d->motion == hw_draw_motion
            && d->first + d->count == first)
        {
            d->count += count;
            return;
        }
    }
    if (hw_num_draws >= HW_MAX_DRAWS)
        return;
    d         = &hw_draws[hw_num_draws++];
    d->first  = first;
    d->count  = count;
    d->consts = (unsigned short)consts;
    d->motion = (unsigned short)hw_draw_motion;
    d->tex0   = (short)tex0;
    d->tex1   = (short)tex1;
    d->vb     = (short)vb;
    d->pipe   = (unsigned char)pipe;
    d->flags  = (unsigned char)flags;
    d->pose[0] = d->pose[1] = d->st = d->verts = 0;
    d->instances = 1;
    d->was[0] = d->was[1] = 0;
}

static qboolean hw_room(unsigned verts, unsigned indices)
{
    return hw_in_frame
        && hw_num_verts + verts <= HW_MAX_VERTS
        && hw_num_indices + indices <= HW_MAX_INDICES;
}

/* ------------------------------------------------------------------ */
/* Texture cache                                                       */
/* ------------------------------------------------------------------ */

static void hw_build_palette(void)
{
    int i;
    const byte *p = host_basepal;
    for (i = 0; i < 256; i++, p += 3)
    {
        unsigned char *o = (unsigned char *)&hw_rgba_pal[i];
        o[0] = p[0];
        o[1] = p[1];
        o[2] = p[2];
        o[3] = 255;
    }
}

static hw_texref_t *hw_texref_find(const void *key, const void *key2, qboolean add)
{
    size_t h = ((size_t)key >> 4) * 2654435761u + ((size_t)key2 >> 4) * 40503u;
    unsigned i, slot = (unsigned)(h & (HW_TEXREF_SIZE - 1));
    for (i = 0; i < HW_TEXREF_SIZE; i++)
    {
        hw_texref_t *r = &hw_texrefs[(slot + i) & (HW_TEXREF_SIZE - 1)];
        if (!r->used)
        {
            if (!add)
                return NULL;
            r->used = 1;
            r->key  = key;
            r->key2 = key2;
            r->tex  = -1;
            r->tex2 = -1;
            return r;
        }
        if (r->key == key && r->key2 == key2)
            return r;
    }
    return NULL;
}

/* Converts 8-bit texels: holes are index `hole` (or none with -1),
 * fullbright colours get alpha 128 when mark_fullbright is set. */
static void hw_convert(unsigned *out, const byte *in, int count,
                       const unsigned *pal, int hole, qboolean mark_fullbright)
{
    int i;
    for (i = 0; i < count; i++)
    {
        unsigned c = pal[in[i]];
        unsigned char *o = (unsigned char *)&out[i];
        out[i] = c;
        if (in[i] == hole)
            out[i] = 0;
        else if (mark_fullbright && in[i] >= host_fullbrights)
            o[3] = 128;
    }
}

static unsigned *hw_scratch;
static int       hw_scratch_size;

static unsigned *hw_scratch_get(int texels)
{
    if (texels > hw_scratch_size)
    {
        free(hw_scratch);
        hw_scratch      = (unsigned *)malloc((size_t)texels * 4);
        hw_scratch_size = hw_scratch ? texels : 0;
    }
    return hw_scratch;
}

/* An 8-bit image as a single level texture. */
static int hw_tex_from_indexed(const byte *data, int w, int h,
                               const unsigned *pal, int hole,
                               qboolean mark_fullbright)
{
    unsigned *px;
    int tex;
    if (w <= 0 || h <= 0 || w > 4096 || h > 4096)
        return -1;
    tex = hw_dev->tex_create(w, h, 1, 0);
    if (tex < 0)
        return -1;
    /* Converted straight into the device's memory where it lends some. */
    if (hw_dev->tex_lend)
    {
        int pitch = 0;
        px = (unsigned *)hw_dev->tex_lend(tex, 0, 0, w, h, &pitch);
        if (px && pitch == w * 4)
        {
            hw_convert(px, data, w * h, pal, hole, mark_fullbright);
            return tex;
        }
        if (px)
        {
            /* Rows further apart than they are wide */
            int row;
            for (row = 0; row < h; row++)
                hw_convert((unsigned *)((unsigned char *)px + (size_t)row * pitch),
                           data + (size_t)row * w, w, pal, hole, mark_fullbright);
            return tex;
        }
    }
    px = hw_scratch_get(w * h);
    if (!px)
    {
        hw_dev->tex_destroy(tex);
        return -1;
    }
    hw_convert(px, data, w * h, pal, hole, mark_fullbright);
    hw_dev->tex_upload(tex, 0, 0, 0, w, h, (const unsigned char *)px, w * 4);
    return tex;
}

/* With the level goes what the cache no longer has (hw_notify_invalidate):
 * the next level may have a texture where that was. */
#define HW_TEXREF_STAYS(r) (!(r)->level && (r)->w >= 0)

static void hw_free_textures(qboolean level_only)
{
    int i;
    for (i = 0; i < HW_TEXREF_SIZE; i++)
    {
        hw_texref_t *r = &hw_texrefs[i];
        if (!r->used || (level_only && HW_TEXREF_STAYS(r)))
            continue;
        if (hw_dev && hw_gen == hw_dev->generation())
        {
            if (r->tex >= 0)
                hw_dev->tex_destroy(r->tex);
            if (r->tex2 >= 0)
                hw_dev->tex_destroy(r->tex2);
        }
    }
    if (level_only)
    {
        /* Rehash what stays. */
        static hw_texref_t keep[HW_TEXREF_SIZE];
        int n = 0;
        for (i = 0; i < HW_TEXREF_SIZE; i++)
            if (hw_texrefs[i].used && HW_TEXREF_STAYS(&hw_texrefs[i]))
                keep[n++] = hw_texrefs[i];
        memset(hw_texrefs, 0, sizeof(hw_texrefs));
        for (i = 0; i < n; i++)
        {
            hw_texref_t *r = hw_texref_find(keep[i].key, keep[i].key2, true);
            if (r)
                *r = keep[i];
        }
    }
    else
        memset(hw_texrefs, 0, sizeof(hw_texrefs));
}

/* ------------------------------------------------------------------ */
/* Level resources                                                     */
/* ------------------------------------------------------------------ */

static void hw_mesh_free_all(void);
static void hw_vis_free(void);
static void hw_vis_create(hw_model_t *hm);
static int  hw_pose_vb = -1;    /* every pose of the level's models */

static void hw_level_free(void)
{
    int i;
    qboolean live = hw_dev && hw_gen == hw_dev->generation() && hw_gen;

    hw_free_textures(true);
    hw_mesh_free_all();
    hw_vis_free();
    if (live)
    {
        if (hw_level_vb >= 0)
            hw_dev->vb_destroy(hw_level_vb);
        if (hw_pose_vb >= 0)
            hw_dev->vb_destroy(hw_pose_vb);
        for (i = 0; i < hw_lm_pages; i++)
            if (hw_lm_tex[i] >= 0)
                hw_dev->tex_destroy(hw_lm_tex[i]);
    }
    hw_level_vb = -1;
    hw_pose_vb  = -1;
    hw_lm_pages = 0;
    for (i = 0; i < hw_num_models; i++)
        free(hw_models[i].surfs);
    free(hw_models);
    hw_models     = NULL;
    hw_num_models = 0;
    hw_world      = NULL;
}

static qboolean hw_lm_alloc_block(int w, int h, int *page, int *x, int *y)
{
    int p, i, j;
    for (p = 0; p < LM_MAX_PAGES; p++)
    {
        int best = LM_PAGE, best_x = -1;
        for (i = 0; i + w <= LM_PAGE; i++)
        {
            int top = 0;
            for (j = 0; j < w; j++)
            {
                if (hw_lm_alloc[p][i + j] >= best)
                    break;
                if (hw_lm_alloc[p][i + j] > top)
                    top = hw_lm_alloc[p][i + j];
            }
            if (j == w)
            {
                best   = top;
                best_x = i;
            }
        }
        if (best_x < 0 || best + h > LM_PAGE)
            continue;
        for (j = 0; j < w; j++)
            hw_lm_alloc[p][best_x + j] = best + h;
        *page = p;
        *x    = best_x;
        *y    = best;
        if (p + 1 > hw_lm_pages)
            hw_lm_pages = p + 1;
        return true;
    }
    return false;
}

/* A face of a model by itself (a box of shells) ends where its texture
 * does, and the texture may have what no face shows: a filter would take
 * some of that, or of the opposite side, into the face's edge.  What the
 * faces show of a texture, in one tile of it, as from and to: false when
 * they need more than that. */
static float hw_tile(float low, float high, float size)
{
    return (float)floor((low + high) * 0.5f / size) * size;
}

static void hw_surf_span(const model_t *m, const msurface_t *s, float *low, float *high)
{
    int i, k;
    for (i = 0; i < s->numedges; i++)
    {
        int e = m->surfedges[s->firstedge + i];
        const float *p = m->vertexes[e >= 0 ? m->edges[e].v[0] : m->edges[-e].v[1]].position;
        for (k = 0; k < 2; k++)
        {
            float f = DotProduct(p, s->texinfo->vecs[k]) + s->texinfo->vecs[k][3];
            if (!i || f < low[k])
                low[k] = f;
            if (!i || f > high[k])
                high[k] = f;
        }
    }
}

static qboolean hw_texture_shown(const model_t *m, const texture_t *t, int *from, int *to)
{
    int i, k, size[2];

    if (m == cl.worldmodel || t->name[0] == '*' || t->name[0] == '+'
        || !strncmp(t->name, "sky", 3) || t->width > 256 || t->height > 256)
        return false;
    size[0] = (int)t->width;
    size[1] = (int)t->height;
    from[0] = size[0];
    from[1] = size[1];
    to[0]   = to[1] = 0;
    for (i = 0; i < m->numsurfaces; i++)
    {
        const msurface_t *s = &m->surfaces[i];
        float low[2], high[2];
        if (s->texinfo->texture != t || s->numedges < 1)
            continue;
        hw_surf_span(m, s, low, high);
        for (k = 0; k < 2; k++)
        {
            float tile = hw_tile(low[k], high[k], (float)size[k]);
            int   a    = (int)floor(low[k] - tile + 0.01f);
            int   b    = (int)ceil(high[k] - tile - 0.01f);
            if (a < 0 || b > size[k])
                return false;
            if (a < from[k])
                from[k] = a;
            if (b > to[k])
                to[k] = b;
        }
    }
    return from[0] < to[0] && from[1] < to[1];
}

/* A level of a texture into the middle of one twice as large, and around
 * what is shown of it the nearest of that. */
static void hw_put_framed(byte *out, const byte *in, int w, int h, int level,
                     const int *from, const int *to)
{
    int x, y, k, low[2], high[2];
    for (k = 0; k < 2; k++)
    {
        int size = k ? h : w;
        low[k]   = from[k] >> level;
        high[k]  = (to[k] + (1 << level) - 1) >> level;
        if (high[k] > size)
            high[k] = size;
        if (low[k] >= high[k])
            low[k] = high[k] - 1;
    }
    for (y = 0; y < h * 2; y++)
    {
        int v = y - h / 2;
        const byte *row = in + (size_t)(v < low[1] ? low[1] : v >= high[1] ? high[1] - 1 : v) * w;
        for (x = 0; x < w * 2; x++)
        {
            int u  = x - w / 2;
            *out++ = row[u < low[0] ? low[0] : u >= high[0] ? high[0] - 1 : u];
        }
    }
}

/* A level of a texture from the one twice as large, in its place */
static void hw_halve(unsigned *px, int w, int h)
{
    const int step = w < 2 ? 0 : 1, line = h < 2 ? 0 : w;
    byte *out = (byte *)px;
    int x, y, k;
    for (y = 0; y + 1 < h || !y; y += 2)
        for (x = 0; x + 1 < w || !x; x += 2)
        {
            const byte *a = (const byte *)(px + (size_t)y * w + x);
            const byte *b = a + line * 4;
            for (k = 0; k < 4; k++)
                *out++ = (byte)((a[k] + a[step * 4 + k] + b[k] + b[step * 4 + k] + 2) >> 2);
        }
}

static void hw_level_texture(const model_t *m, texture_t *t)
{
    int          from[2], to[2];
    hw_texref_t *r;
    const byte  *src, *own, *rgba, *in;
    unsigned    *px;
    int          level, w, h;

    if (!t || hw_texref_find(t, NULL, false))
        return;
    r = hw_texref_find(t, NULL, true);
    if (!r)
        return;
    r->level = 1;
    r->w     = (int)t->width;
    r->h     = (int)t->height;
    src      = (const byte *)t + t->offsets[0];

    if (!strncmp(t->name, "sky", 3) && t->width == 256 && t->height == 128)
    {
        /* Left half: the masked front layer; right half: the back. */
        static byte layer[128 * 128];
        int  y;
        for (y = 0; y < 128; y++)
            memcpy(layer + y * 128, src + y * 256 + 128, 128);
        r->tex = hw_tex_from_indexed(layer, 128, 128, hw_rgba_pal, -1, false);
        for (y = 0; y < 128; y++)
            memcpy(layer + y * 128, src + y * 256, 128);
        r->tex2 = hw_tex_from_indexed(layer, 128, 128, hw_rgba_pal, 0, false);
        return;
    }

    r->framed = hw_texture_shown(m, t, from, to) != 0;
    r->tex = hw_dev->tex_create((int)t->width << r->framed, (int)t->height << r->framed,
                                MIPLEVELS, 0);
    if (r->tex < 0)
        return;
    /* (one that is framed has its indices behind its colours) */
    px = hw_scratch_get((int)(t->width * t->height) * (r->framed ? 5 : 1));
    if (!px)
        return;
    own = HL_Own(src, &rgba);
    for (level = 0; level < MIPLEVELS; level++)
    {
        w = (int)t->width >> level;
        h = (int)t->height >> level;
        if (w < 1 || h < 1)
            break;
        /* The software renderer has no use for the smaller ones of a
         * liquid, and those of some are of quite another colour. */
        if (level && !r->framed && (t->name[0] == '*' || t->name[0] == '!'))
        {
            hw_halve(px, w * 2, h * 2);
            hw_dev->tex_upload(r->tex, level, 0, 0, w, h,
                               (const unsigned char *)px, w * 4);
            continue;
        }
        in = own ? own + (t->offsets[level] - t->offsets[0])
                 : (const byte *)t + t->offsets[level];
        if (r->framed)
        {
            byte *framed = (byte *)(px + (size_t)t->width * t->height * 4);
            hw_put_framed(framed, in, w, h, level, from, to);
            in = framed;
            w *= 2;
            h *= 2;
        }
        if (own)
            hw_convert(px, in, w * h, (const unsigned *)(const void *)rgba, -1, false);
        else
            hw_convert(px, in, w * h, hw_rgba_pal,
                       t->name[0] == '{' ? 255 : -1, t->name[0] != '*');
        hw_dev->tex_upload(r->tex, level, 0, 0, w, h,
                           (const unsigned char *)px, w * 4);
    }
}

static int hw_count_model_verts(const model_t *m)
{
    int i, n = 0;
    for (i = 0; i < m->numsurfaces; i++)
        n += m->surfaces[i].numedges;
    return n;
}

/* What a corner has besides its place and the texture's: where the light is,
 * and which way it faces */
static void hw_surf_vertex(hw_vertex_t *v, const hw_surf_t *hs, float fs, float ft)
{
    const msurface_t *s = hs->surf;
    int k;

    if (hs->lit)
    {
        v->lm[0] = (fs - s->texturemins[0] + hs->lm_x * 16 + 8) / (LM_PAGE * 16.0f);
        v->lm[1] = (ft - s->texturemins[1] + hs->lm_y * 16 + 8) / (LM_PAGE * 16.0f);
    }
    else
    {
        /* The white texel every page starts with. */
        v->lm[0] = 0.5f / LM_PAGE;
        v->lm[1] = 0.5f / LM_PAGE;
    }
    for (k = 0; k < 3; k++)
        v->color[k] = (byte)(s->plane->normal[k] * 127.0f + 128.5f);
    v->color[3] = 255;
}

static void hw_build_model(hw_model_t *hm, hw_vertex_t *verts, unsigned *cursor)
{
    const model_t *m = hm->model;
    int i, j;

    for (i = 0; i < m->numsurfaces; i++)
    {
        msurface_t      *s   = &m->surfaces[i];
        hw_surf_t       *hs  = &hm->surfs[i];
        const mtexinfo_t *ti = s->texinfo;
        const texture_t *t   = ti->texture;
        int   smax = (s->extents[0] >> 4) + 1;
        int   tmax = (s->extents[1] >> 4) + 1;
        float tw   = 64.0f, th = 64.0f, ds = 0.0f, dt = 0.0f;
        const hw_texref_t *r = hw_texref_find(t, NULL, false);
        int   page = 0, lx = 0, ly = 0;

        hs->surf       = s;
        hs->first_vert = *cursor;
        hs->num_verts  = (unsigned short)s->numedges;
        hs->drawframe  = -1;
        hs->lit        = 0;

        if (   !(s->flags & (SURF_DRAWSKY | SURF_DRAWTURB))
            && smax <= LM_MAX_BLOCK && tmax <= LM_MAX_BLOCK
            && smax > 0 && tmax > 0
            && hw_lm_alloc_block(smax, tmax, &page, &lx, &ly))
        {
            hs->lit     = 1;
            hs->lm_page = (unsigned char)page;
            hs->lm_x    = (unsigned short)lx;
            hs->lm_y    = (unsigned short)ly;
        }
        if (s->flags & SURF_DRAWTURB)
            ds = dt = HW_TURB_MEAN;
        else if (t)
        {
            tw = (float)t->width;
            th = (float)t->height;
        }
        if (t && r && r->framed)
        {
            float low[2], high[2];
            hw_surf_span(m, s, low, high);
            ds  = tw * 0.5f - hw_tile(low[0], high[0], tw);
            dt  = th * 0.5f - hw_tile(low[1], high[1], th);
            tw *= 2.0f;
            th *= 2.0f;
        }

        for (j = 0; j < s->numedges; j++)
        {
            int e = m->surfedges[s->firstedge + j];
            const float *p = (e >= 0)
                ? m->vertexes[m->edges[e].v[0]].position
                : m->vertexes[m->edges[-e].v[1]].position;
            hw_vertex_t *v = &verts[(*cursor)++];
            float fs = DotProduct(p, ti->vecs[0]) + ti->vecs[0][3];
            float ft = DotProduct(p, ti->vecs[1]) + ti->vecs[1][3];

            v->pos[0] = p[0];
            v->pos[1] = p[1];
            v->pos[2] = p[2];
            v->st[0]  = (fs + ds) / tw;
            v->st[1]  = (ft + dt) / th;
            hw_surf_vertex(v, hs, fs, ft);
        }
    }
}

static void hw_surf_light(hw_surf_t *hs, unsigned char *page_px, qboolean dlights)
{
    msurface_t *s = (msurface_t *)hs->surf;
    int smax = (s->extents[0] >> 4) + 1;
    int tmax = (s->extents[1] >> 4) + 1;
    int i;

    for (i = 0; i < MAXLIGHTMAPS; i++)
        hs->styles[i] = (s->styles[i] != 255) ? d_lightstylevalue[s->styles[i]] : 0;
    hs->dlight = dlights;

    if (page_px)
        R_BuildLightMapHW(s, page_px + ((size_t)hs->lm_y * LM_PAGE + hs->lm_x) * 4,
                          LM_PAGE * 4, dlights);
    else
    {
        /* Built in the device's own memory where it lends some. */
        int pitch = 0;
        unsigned char *lent = hw_dev->tex_lend
            ? hw_dev->tex_lend(hw_lm_tex[hs->lm_page], hs->lm_x, hs->lm_y,
                               smax, tmax, &pitch)
            : NULL;
        if (lent)
            R_BuildLightMapHW(s, lent, pitch, dlights);
        else
        {
            unsigned char block[LM_MAX_BLOCK * LM_MAX_BLOCK * 4];
            R_BuildLightMapHW(s, block, smax * 4, dlights);
            hw_dev->tex_upload(hw_lm_tex[hs->lm_page], 0, hs->lm_x, hs->lm_y,
                               smax, tmax, block, smax * 4);
        }
    }
}

static void hw_level_build(void)
{
    int i, j, total = 0, nmodels = 0, lent = -1;
    unsigned cursor = 0;
    hw_vertex_t *verts;
    unsigned char *page_px;
    static const model_t *list[MAX_MODELS];

    hw_level_free();
    hw_build_palette();
    hw_gen   = hw_dev->generation();
    hw_world = cl.worldmodel;
    hw_prev_valid = false;
    memset(hw_lm_alloc, 0, sizeof(hw_lm_alloc));

    for (i = 1; i < MAX_MODELS && cl.model_precache[i]; i++)
    {
        const model_t *m = cl.model_precache[i];
        if (m->type != mod_brush || m->name[0] == '*')
            continue;
        list[nmodels++] = m;
        total += hw_count_model_verts(m);
    }
    if (!nmodels || !total)
        return;

    hw_models     = (hw_model_t *)calloc((size_t)nmodels, sizeof(*hw_models));
    if (!hw_models)
        return;
    /* The level is built straight into the device's memory where it
     * lends some */
    verts = hw_dev->vb_lend ? hw_dev->vb_lend((unsigned)total, &lent) : NULL;
    if (!verts)
    {
        lent  = -1;
        verts = (hw_vertex_t *)malloc((size_t)total * sizeof(*verts));
        if (!verts)
            return;
    }
    hw_num_models = nmodels;

    /* The first texel of every page is white, for unlit surfaces. */
    for (i = 0; i < LM_MAX_PAGES; i++)
        hw_lm_alloc[i][0] = hw_lm_alloc[i][1] = 2;

    for (i = 0; i < nmodels; i++)
    {
        hw_model_t *hm = &hw_models[i];
        hm->model    = list[i];
        hm->surfaces = list[i]->surfaces;
        hm->surfs    = (hw_surf_t *)calloc((size_t)list[i]->numsurfaces + 1,
                                           sizeof(hw_surf_t));
        if (!hm->surfs)
            continue;
        for (j = 0; j < list[i]->numtextures; j++)
            hw_level_texture(list[i], list[i]->textures[j]);
        hw_build_model(hm, verts, &cursor);
        if (hm->model == cl.worldmodel)
            hw_vis_create(hm);
    }

    if (lent >= 0)
        hw_level_vb = hw_dev->vb_done(lent, cursor);
    else
    {
        hw_level_vb = hw_dev->vb_create(verts, cursor);
        free(verts);
    }

    page_px = NULL;
    for (i = 0; i < hw_lm_pages; i++)
    {
        int m, s;
        unsigned char *px;
        int pitch = 0;
        hw_lm_tex[i] = hw_dev->tex_create(LM_PAGE, LM_PAGE, 1, HW_TEX_LINEAR_CLAMP);
        if (hw_lm_tex[i] < 0)
            continue;
        /* The page is filled in the device's memory where it lends some,
         * and in one buffer kept for all the pages where it does not. */
        px = hw_dev->tex_lend
           ? hw_dev->tex_lend(hw_lm_tex[i], 0, 0, LM_PAGE, LM_PAGE, &pitch) : NULL;
        if (!px)
        {
            if (!page_px)
                page_px = (unsigned char *)malloc((size_t)LM_PAGE * LM_PAGE * 4);
            if (!page_px)
                continue;
        }
        memset(px ? px : page_px, 128, (size_t)LM_PAGE * LM_PAGE * 4);
        for (m = 0; m < hw_num_models; m++)
        {
            hw_model_t *hm = &hw_models[m];
            if (!hm->surfs)
                continue;
            for (s = 0; s < hm->model->numsurfaces; s++)
                if (hm->surfs[s].lit && hm->surfs[s].lm_page == i)
                    hw_surf_light(&hm->surfs[s], px ? px : page_px, false);
        }
        if (!px)
            hw_dev->tex_upload(hw_lm_tex[i], 0, 0, 0, LM_PAGE, LM_PAGE,
                               page_px, LM_PAGE * 4);
    }
    free(page_px);
}

static void hw_preload_pic(const qpic_t *pic);

static void hw_base_textures(void)
{
    static const unsigned white = 0xffffffffu;
    if (hw_tex_white < 0)
    {
        hw_tex_white = hw_dev->tex_create(1, 1, 1, 0);
        if (hw_tex_white >= 0)
            hw_dev->tex_upload(hw_tex_white, 0, 0, 0, 1, 1,
                               (const unsigned char *)&white, 4);
        /* The menus can come up before any level does. */
        Draw_PrecachePics(hw_preload_pic);
    }
    if (hw_tex_chars < 0 && draw_chars)
        hw_tex_chars = hw_tex_from_indexed(draw_chars, 128, 128, hw_rgba_pal, 0, false);
    /* With the size, and not when the view first enters water */
    if (hw_can_grab && (hw_picture_w != (int)vid.width || hw_picture_h != (int)vid.height))
    {
        if (hw_tex_picture >= 0)
            hw_dev->tex_destroy(hw_tex_picture);
        hw_picture_w   = (int)vid.width;
        hw_picture_h   = (int)vid.height;
        hw_tex_picture = hw_dev->tex_create(hw_picture_w, hw_picture_h, 1,
                                            HW_TEX_LINEAR_CLAMP | HW_TEX_PICTURE);
    }
}

/* Brings the resources in line with the device and the level. */
/* A skin's texture.  Every skin of the level's models is made when the
 * level loads, the player model's in each player's colours too. */
static hw_texref_t *hw_skin_texture(const byte *skin, int skin_w, int skin_h,
                                    const byte *colormap)
{
    hw_texref_t *r = hw_texref_find(skin, colormap, true);
    unsigned pal[256], sum = 0;
    const unsigned *use = hw_rgba_pal;
    int i;
    if (!r)
        return NULL;
    if (colormap && colormap != (const byte *)vid.colormap)
    {
        /* A player's translated colours, at normal light. */
        for (i = 0; i < 256; i++)
        {
            pal[i] = hw_rgba_pal[colormap[(31 << 8) + i]];
            sum    = sum * 31u + pal[i];
        }
        use  = pal;
        sum |= 1u;
    }
    if (r->tex < 0 || r->w != skin_w || r->h != skin_h)
    {
        if (r->tex >= 0)
            hw_dev->tex_destroy(r->tex);
        r->tex   = hw_tex_from_indexed(skin, skin_w, skin_h, use, -1, true);
        r->w     = skin_w;
        r->h     = skin_h;
        r->level = 1;
    }
    else if (r->sum != sum)
    {
        /* The player changed colours: the texture is written again. */
        unsigned *px = hw_scratch_get(skin_w * skin_h);
        if (px)
        {
            hw_convert(px, skin, skin_w * skin_h, use, -1, true);
            hw_dev->tex_upload(r->tex, 0, 0, 0, skin_w, skin_h,
                               (const unsigned char *)px, skin_w * 4);
        }
    }
    r->sum = sum;
    return r;
}

/* A skin of Hexen II's with colours that let light through, or one of stone
 * cut to the model's size */
static hw_texref_t *hw_over_texture(const hw_alias_t *a)
{
    static const byte modes[ALIAS_TINT + 1] = { 0 };
    const int w = a->hdr->skinwidth, h = a->hdr->skinheight;
    hw_texref_t *r = hw_texref_find(a->skin + (a->stone ? w * 4099 + h : 0),
                                    &modes[a->mode], true);
    const byte *skin = a->skin;
    unsigned pal[256];
    byte *cut = NULL;
    int i, j;

    if (!r || (r->tex >= 0 && r->w == w && r->h == h))
        return r;
    for (i = 0; i < 256; i++)
    {
        unsigned char *c = (unsigned char *)&pal[i];
        pal[i] = hw_rgba_pal[i];
        if (a->mode == ALIAS_OVER || (a->mode == ALIAS_ODD && (i & 1)))
            c[3] = 87;          /* a third, as the table has it */
        else if (a->mode == ALIAS_TINT)
        {
            float rgb[3];
            const float through = R_TintColor(i, rgb);
            for (j = 0; j < 3; j++)
                c[j] = (unsigned char)(rgb[j] * 255.0f);
            c[3] = (unsigned char)((1.0f - through) * 255.0f);
        }
    }
    if (a->stone)
    {
        cut = (byte *)malloc((size_t)w * h);
        if (!cut)
            return NULL;
        for (i = 0; i < h; i++)
            memcpy(cut + (size_t)i * w, a->skin + (size_t)i * a->stonewidth, (size_t)w);
        skin = cut;
    }
    if (r->tex >= 0)
        hw_dev->tex_destroy(r->tex);
    r->tex   = hw_tex_from_indexed(skin, w, h, pal, a->mode ? 0 : -1, !a->mode);
    r->w     = w;
    r->h     = h;
    r->level = 1;
    free(cut);
    return r;
}

static hw_texref_t *hw_sprite_texture(const byte *texdata, int tex_w, int tex_h,
                                      int transparent_idx)
{
    hw_texref_t *r = hw_texref_find(texdata, NULL, true);
    const byte *own, *rgba;
    if (!r)
        return NULL;
    if (r->tex < 0 || r->w != tex_w || r->h != tex_h)
    {
        if (r->tex >= 0)
            hw_dev->tex_destroy(r->tex);
        own      = HL_Own(texdata, &rgba);
        r->tex   = own ? hw_tex_from_indexed(own, tex_w, tex_h,
                                             (const unsigned *)(const void *)rgba, -1, false)
                       : hw_tex_from_indexed(texdata, tex_w, tex_h, hw_rgba_pal,
                                             transparent_idx, false);
        r->w     = tex_w;
        r->h     = tex_h;
        r->level = 1;
    }
    return r;
}

static int hw_pic_make(const qpic_t *pic)
{
    hw_texref_t *r = hw_texref_find(pic, NULL, true);
    if (!r)
        return -1;
    if (r->tex < 0 || r->w != pic->width || r->h != pic->height)
    {
        if (r->tex >= 0)
            hw_dev->tex_destroy(r->tex);
        r->tex = hw_tex_from_indexed(pic->data, pic->width, pic->height,
                                     hw_rgba_pal, 255, false);
        r->w   = pic->width;
        r->h   = pic->height;
    }
    return r->tex;
}

/* One of Half-Life's, that goes with the level: light is white, and the byte
 * how much of it */
static int hw_part_make(const qpic_t *pic, qboolean light)
{
    static const byte lit = 0;
    hw_texref_t *r = hw_texref_find(pic, &lit, true);
    unsigned pal[256];
    int i;
    if (!r)
        return -1;
    if (r->tex < 0 || r->w != pic->width || r->h != pic->height)
    {
        for (i = 0; i < 256; i++)
        {
            memset(&pal[i], 255, 4);
            ((unsigned char *)&pal[i])[3] = (unsigned char)i;
        }
        if (r->tex >= 0)
            hw_dev->tex_destroy(r->tex);
        r->tex   = hw_tex_from_indexed(pic->data, pic->width, pic->height,
                                       light ? pal : hw_rgba_pal, light ? -1 : 255, false);
        r->w     = pic->width;
        r->h     = pic->height;
        r->level = 1;
    }
    return r->tex;
}

static void hw_preload_part(const qpic_t *pic, qboolean light)
{
    hw_part_make(pic, light);
}

/* What is left on walls: of one colour, and the byte how much of it */
static int hw_mark_make(const hl_mark_t *mark)
{
    hw_texref_t *r = hw_texref_find(mark->data, NULL, true);
    unsigned pal[256];
    int i;
    if (!r)
        return -1;
    if (r->tex < 0 || r->w != mark->w || r->h != mark->h)
    {
        for (i = 0; i < 256; i++)
        {
            unsigned char *c = (unsigned char *)&pal[i];
            memcpy(c, mark->color, 3);
            c[3] = (unsigned char)i;
        }
        if (r->tex >= 0)
            hw_dev->tex_destroy(r->tex);
        r->tex   = hw_tex_from_indexed(mark->data, mark->w, mark->h, pal, -1, false);
        r->w     = mark->w;
        r->h     = mark->h;
        r->level = 1;
    }
    return r->tex;
}

static void hw_preload_mark(const hl_mark_t *mark)
{
    hw_mark_make(mark);
}

/* A side of the box round one of Half-Life's levels, in its own colours */
static int hw_skyside_make(int i)
{
    const int w = hl_sky.width[i], h = hl_sky.height[i];
    hw_texref_t *r = hw_texref_find(hl_sky.rgb[i], NULL, true);
    unsigned *px;
    int j;
    if (!r)
        return -1;
    if (r->tex < 0 || r->w != w || r->h != h)
    {
        px = hw_scratch_get(w * h);
        if (!px)
            return -1;
        for (j = 0; j < w * h; j++)
        {
            memcpy(&px[j], hl_sky.rgb[i] + j * 3, 3);
            ((unsigned char *)&px[j])[3] = 255;
        }
        if (r->tex >= 0)
            hw_dev->tex_destroy(r->tex);
        r->tex = hw_dev->tex_create(w, h, 1, HW_TEX_LINEAR_CLAMP);
        if (r->tex >= 0)
            hw_dev->tex_upload(r->tex, 0, 0, 0, w, h, (const unsigned char *)px, w * 4);
        r->w     = w;
        r->h     = h;
        r->level = 1;
    }
    return r->tex;
}

static qboolean hw_has_skybox(void)
{
    return cl.worldmodel && cl.worldmodel->halflife && hl_sky.sides;
}

/* Textures for everything the level can show, made while it loads so
 * that none is created in the middle of play. */
static void hw_preload_pic(const qpic_t *pic)
{
    hw_pic_make(pic);
}

static void hw_preload_poses(void);
static hw_texref_t *hw_glow_texture(const byte *data, int w, int h);

/* A frame of a sprite of Half-Life's can be drawn either way */
static void hw_preload_frame(const mspriteframe_t *f)
{
    hw_sprite_texture(&f->rdata[0], f->width, f->height, 255);
    if (cl.worldmodel && cl.worldmodel->halflife)
        hw_glow_texture(&f->rdata[0], f->width, f->height);
}

/* The skins of a model of Half-Life's, and what a brush of its that shines
 * is made of */
static void hw_preload_halflife(const model_t *m, qboolean shines)
{
    const studio_t *st = m->type == mod_studio ? Studio_Data(m) : NULL;
    int i;

    if (st)
        for (i = 0; i < st->texhdr->numtextures; i++)
        {
            const studiotex_t *tex = (const studiotex_t *)(const void *)
                ((const byte *)st->texhdr + st->texhdr->textures) + i;
            hw_sprite_texture(st->skins[i], tex->width, tex->height,
                              (tex->flags & STUDIO_MASKED) ? 255 : -1);
            if (shines)
                hw_glow_texture(st->skins[i], tex->width, tex->height);
        }
    if (m->type == mod_brush && shines)
        for (i = 0; i < m->nummodelsurfaces; i++)
        {
            const texture_t *t = m->surfaces[m->firstmodelsurface + i].texinfo->texture;
            hw_glow_texture((const byte *)t + t->offsets[0], t->width, t->height);
        }
}

static void hw_preload(void)
{
    int i, j, k;

    hw_preload_poses();
    Draw_PrecachePics(hw_preload_pic);
    if (HL_Active())
    {
        HL_HudPics(hw_preload_part);
        HL_EachMark(hw_preload_mark);
    }
    if (hw_has_skybox())
        for (i = 0; i < HL_SKY_SIDES; i++)
            hw_skyside_make(i);

    if (wad_base && wad_lumps)
        for (i = 0; i < wad_numlumps; i++)
        {
            const qpic_t *pic = (const qpic_t *)(wad_base + wad_lumps[i].filepos);
            if (   wad_lumps[i].type == TYP_QPIC && wad_lumps[i].size >= 8
                && pic->width > 0 && pic->height > 0
                && pic->width <= 4096 && pic->height <= 4096
                && pic->width * pic->height <= wad_lumps[i].size - 8)
                hw_pic_make(pic);
        }

    for (i = 1; i < MAX_MODELS; i++)
    {
        model_t *m = cl.model_precache[i];
        if (!m && !HL_Active())
            break;
        if (!m)
            continue;
        if (HL_Active())
            hw_preload_halflife(m, HL_ModelShines(i));
        if (m->type == mod_alias)
        {
            aliashdr_t *hdr = (aliashdr_t *)Mod_Extradata(m);
            maliasskindesc_t *sd;
            int frames = 0, bytes;
            if (!hdr || hdr->skinwidth <= 0 || hdr->skinheight <= 0)
                continue;
            sd    = (maliasskindesc_t *)((byte *)hdr + hdr->skindesc);
            bytes = hdr->skinwidth * hdr->skinheight;
            for (j = 0; j < hdr->numskins; j++)
                if (sd[j].firstframe + sd[j].numframes > frames)
                    frames = sd[j].firstframe + sd[j].numframes;
            for (j = 0; j < frames; j++)
                hw_skin_texture((const byte *)hdr + hdr->skindata + j * bytes,
                                hdr->skinwidth, hdr->skinheight,
                                (const byte *)vid.colormap);
            /* The player model once more per player, in their colours. */
            if (cl.players && !strcmp(m->name, "progs/player.mdl"))
                for (k = 0; k < cl.maxclients; k++)
                    for (j = 0; j < frames; j++)
                        hw_skin_texture((const byte *)hdr + hdr->skindata + j * bytes,
                                        hdr->skinwidth, hdr->skinheight,
                                        cl.players[k].translations);
        }
        else if (m->type == mod_sprite && m->cache.data)
        {
            msprite_t *spr = (msprite_t *)m->cache.data;
            for (j = 0; j < spr->numframes; j++)
            {
                if (spr->frames[j].type == SPR_SINGLE)
                {
                    mspriteframe_t *f = spr->frames[j].frameptr;
                    hw_preload_frame(f);
                }
                else
                {
                    mspritegroup_t *g = (mspritegroup_t *)spr->frames[j].frameptr;
                    for (k = 0; k < g->numframes; k++)
                        hw_preload_frame(g->frames[k]);
                }
            }
        }
    }
}

static qboolean hw_sync(void)
{
    static float fullbright;
    unsigned gen = hw_dev->generation();
    if (!gen)
        return false;
    if (gen != hw_gen)
    {
        /* A new context: every handle is gone with the old one. */
        hw_render_context_lost();
        hw_gen = gen;
        hw_build_palette();
    }
    hw_base_textures();
    if (r_fullbright.value != fullbright)
    {
        fullbright = r_fullbright.value;
        hw_world   = NULL;           /* every lightmap is another */
    }
    if (cl.worldmodel != hw_world && cl.worldmodel)
    {
        hw_level_build();
        hw_preload();
    }
    return true;
}

/* A level is starting: its model and texture addresses may repeat the
 * last one's. */
void hw_render_new_map(void)
{
    hw_world = NULL;
    hw_motion_forget();
}

void hw_render_context_lost(void)
{
    int i;
    memset(hw_texrefs, 0, sizeof(hw_texrefs));
    hw_tex_white = hw_tex_chars = hw_tex_translate = hw_tex_picture = -1;
    hw_picture_w = hw_picture_h = 0;
    hw_level_vb  = -1;
    hw_pose_vb   = -1;
    hw_lm_pages  = 0;
    hw_vis_free();
    for (i = 0; i < hw_num_models; i++)
        free(hw_models[i].surfs);
    free(hw_models);
    hw_models     = NULL;
    hw_num_models = 0;
    hw_world      = NULL;
    hw_gen        = 0;
    hw_in_frame   = false;
    hw_prev_valid = false;
    hw_motion_forget();
}

/* ------------------------------------------------------------------ */
/* World                                                               */
/* ------------------------------------------------------------------ */

static hw_model_t *hw_find_model(const model_t *m)
{
    int i;
    for (i = 0; i < hw_num_models; i++)
        if (hw_models[i].surfaces == m->surfaces)
            return &hw_models[i];
    return NULL;
}

/* View and projection from the software renderer's own projection, so
 * that vertices it projects land where the ones drawn here do. */
/* The view ripples under water (hw_dispatch_warp).  An upscaler is given
 * where things are and move, which a ripple is not in, and some devices
 * cannot copy the picture: there the view is stretched one way and then
 * the other, about its centre and never to less than its plain size, so
 * nothing outside what the software front end kept comes into view. */
static qboolean hw_ripples(void)
{
    return hw_can_grab && hw_tex_picture >= 0 && !hw_upscale_active;
}

static void hw_setup_view(void)
{
    float w = (float)vid.width, h = (float)vid.height;
    float warp_x = 1.0f, warp_y = 1.0f;
    float sx, sy;
    float cx = (xcenter + 0.5f) * 2.0f / w - 1.0f
             + hw_view.jitter[0] * 2.0f / (float)hw_rt_w;
    float cy = (ycenter + 0.5f) * 2.0f / h - 1.0f
             + hw_view.jitter[1] * 2.0f / (float)hw_rt_h;
    float a  = HW_FAR / (HW_FAR - HW_NEAR);
    float b  = -HW_FAR * HW_NEAR / (HW_FAR - HW_NEAR);
    float ysign = hw_dev->y_up ? -1.0f : 1.0f;
    float *m = hw_viewproj;
    float ox = DotProduct(r_origin, vright);
    float oy = DotProduct(r_origin, vup);
    float oz = DotProduct(r_origin, vpn);
    int i;

    if (   r_waterwarp.value && R_ViewContents() <= CONTENTS_WATER
        && !hw_ripples())
    {
        float swing = 0.03f * (float)sin(cl.time * 1.5);
        warp_x = 1.03f + swing;
        warp_y = 1.03f - swing;
    }
    sx = warp_x * xscale * 2.0f / w;
    sy = warp_y * yscale * 2.0f / h;

    /* clip = [sx*xv + cx*zv, -sy*yv + cy*zv, a*zv + b, zv] */
    for (i = 0; i < 3; i++)
    {
        m[i * 4 + 0] = sx * vright[i] + cx * vpn[i];
        m[i * 4 + 1] = ysign * (-sy * vup[i] + cy * vpn[i]);
        m[i * 4 + 2] = a * vpn[i];
        m[i * 4 + 3] = vpn[i];
    }
    m[12] = -(sx * ox + cx * oz);
    m[13] = -ysign * (-sy * oy + cy * oz);
    m[14] = -a * oz + b;
    m[15] = -oz;

    /* The same view without the jitter, for motion vectors. */
    memcpy(hw_viewproj_still, m, sizeof(hw_viewproj_still));
    {
        float jx = hw_view.jitter[0] * 2.0f / (float)hw_rt_w;
        float jy = ysign * hw_view.jitter[1] * 2.0f / (float)hw_rt_h;
        for (i = 0; i < 4; i++)
        {
            hw_viewproj_still[i * 4 + 0] -= jx * m[i * 4 + 3];
            hw_viewproj_still[i * 4 + 1] -= jy * m[i * 4 + 3];
        }
    }

    memset(&hw_eye_now, 0, sizeof(hw_eye_now));
    VectorCopy(r_origin, hw_eye_now.origin);
    VectorCopy(vright, hw_eye_now.right);
    VectorCopy(vup, hw_eye_now.up);
    VectorCopy(vpn, hw_eye_now.ahead);
    hw_eye_now.sx = sx;
    hw_eye_now.sy = sy;
    hw_eye_now.cx = (xcenter + 0.5) * 2.0 / w - 1.0;
    hw_eye_now.cy = (ycenter + 0.5) * 2.0 / h - 1.0;
    hw_eye_now.a  = a;
    hw_eye_now.b  = b;

    hw_view_count++;
    if (GpuMotion_Leapt(hw_prev_origin))
        hw_prev_valid = false;
    VectorCopy(r_origin, hw_prev_origin);
    hw_reproject_ok = hw_upscale_active && hw_prev_valid;

    hw_scissor[0] = r_refdef.vrect.x;
    hw_scissor[1] = r_refdef.vrect.y;
    hw_scissor[2] = r_refdef.vrect.width;
    hw_scissor[3] = r_refdef.vrect.height;
}

/* Brings a surface's lightmap up to date, with the moving lights in it
 * where the GPU does not add them. */
static void hw_check_light(hw_surf_t *hs, qboolean dlights)
{
    const msurface_t *s = hs->surf;
    int i;
    qboolean dirty = hs->dlight || dlights;
    for (i = 0; i < MAXLIGHTMAPS && s->styles[i] != 255 && !dirty; i++)
        if (hs->styles[i] != d_lightstylevalue[s->styles[i]])
            dirty = true;
    if (dirty)
        hw_surf_light(hs, NULL, dlights);
}

/* The moving lights of the surfaces being chained, in sets a draw can
 * have; each set has its constants. */
#ifndef HW_LIGHT_SETS
#define HW_LIGHT_SETS 32     /* 0: into the lightmaps with all of them */
#endif
typedef struct hw_light_set_s {
    unsigned lights;      /* bits by index into cl_dlights */
    unsigned consts;
} hw_light_set_t;
static hw_light_set_t hw_light_sets[HW_LIGHT_SETS + 1];
static int            hw_num_light_sets;

static int hw_count_bits(unsigned v)
{
    int n;
    for (n = 0; v; n++)
        v &= v - 1;
    return n;
}

/* The lights that add something to the surface, of those near its node */
static unsigned hw_surf_dlights(const msurface_t *s)
{
    unsigned marked = s->dlightbits[0], out = 0;
    int i;
    if (s->dlightframe != r_framecount || r_fullbright.value || !cl.worldmodel->lightdata)
        return 0;
    for (i = 0; marked; i++, marked >>= 1)
        if (marked & 1)
        {
            const dlight_t *dl = &cl_dlights[i];
            float dist = DotProduct(dl->origin, s->plane->normal) - s->plane->dist;
            if (dl->radius - (float)fabs(dist) >= dl->minlight)
                out |= 1u << i;
        }
    return out;
}

/* A set with these lights in it, found, added to or begun; -1 where
 * there is no room. */
static int hw_light_set(unsigned lights)
{
    int i;
    for (i = 0; i < hw_num_light_sets; i++)
        if ((hw_light_sets[i].lights & lights) == lights)
            return i;
    if (hw_count_bits(lights) > HW_DRAW_LIGHTS)
        return -1;
    for (i = 0; i < hw_num_light_sets; i++)
        if (hw_count_bits(hw_light_sets[i].lights | lights) <= HW_DRAW_LIGHTS)
        {
            hw_light_sets[i].lights |= lights;
            return i;
        }
    if (i == HW_LIGHT_SETS)
        return -1;
    hw_light_sets[i].lights = lights;
    hw_num_light_sets++;
    return i;
}

/* The constants of the sets, once they are complete */
static void hw_light_set_consts(const float *mvp)
{
    int i, k, n;
    for (i = 0; i < hw_num_light_sets; i++)
    {
        unsigned bits  = hw_light_sets[i].lights;
        hw_consts_t *c = hw_new_consts(&hw_light_sets[i].consts);
        memcpy(c->mvp, mvp, sizeof(c->mvp));
        for (n = 0, k = 0; n < HW_DRAW_LIGHTS; n++)
        {
            const dlight_t *dl;
            /* What one unit of light is in the lightmap */
            float unit = 1.0f / 255.0f;
            while (bits && !(bits & 1))
            {
                bits >>= 1;
                k++;
            }
            dl = bits ? &cl_dlights[k] : NULL;
            c->eye_time[n] = dl ? dl->radius : 0.0f;
            c->params[n]   = dl ? dl->minlight : 0.0f;
            c->light_pos[n][0] = dl ? dl->origin[0] : 0.0f;
            c->light_pos[n][1] = dl ? dl->origin[1] : 0.0f;
            c->light_pos[n][2] = dl ? dl->origin[2] : 0.0f;
            c->light_pos[n][3] = 0.0f;
            if (!dl)
                unit = 0.0f;
            if (dl && coloredlights && dl->color)
            {
                c->light_rgb[n][0] = dl->color[0] * 2.0f * unit;
                c->light_rgb[n][1] = dl->color[1] * 2.0f * unit;
                c->light_rgb[n][2] = dl->color[2] * 2.0f * unit;
            }
            else
                c->light_rgb[n][0] = c->light_rgb[n][1] = c->light_rgb[n][2] = unit;
            c->light_rgb[n][3] = 0.0f;
            bits >>= 1;
            k++;
        }
    }
}

/* Are they the shader's to add?  Half-Life bends the sum of all light, which
 * the lightmaps have done already, and never lights beyond the texture's own
 * brightness: there they go into the lightmaps, as they did in the game. */
static qboolean hw_lights_drawn(void)
{
    return hw_gpu_lights && !hl_light;
}

/* Per-texture chains of visible surfaces. */
#define HW_MAX_CHAINS 1024
/* ------------------------------------------------------------------ */
/* Motion of entities, for the upscaler                                */
/* ------------------------------------------------------------------ */

/* The depth pass gives every pixel the motion of something that stands
 * still.  An entity that moved is drawn a second time into the motion
 * image with the matrix made here, which carries its clip space
 * position to where the same point of it was a frame ago. */
#define HW_MOTION_SLOTS 1024
#define HW_MOTION_PROBE 8
/* Further than this in one frame is a teleport, not a movement. */
#define HW_MOTION_MAX_STEP 96.0f

/* What a model is drawn as: two of its poses, and where between them */
typedef struct hw_between_s {
    const void *mesh;
    unsigned    pose[2];
    float       blend;
} hw_between_t;

typedef struct hw_motion_s {
    int             id;        /* entity_t.motion_id, 0 for a free slot */
    float           m[16];     /* model to world when last drawn */
    unsigned        view;      /* hw_view_count of that draw */
    unsigned        consts;    /* its constants in that view */
    hw_between_t    between;
} hw_motion_t;

static hw_motion_t hw_motion_tab[HW_MOTION_SLOTS];

static void hw_motion_forget(void)
{
    memset(hw_motion_tab, 0, sizeof(hw_motion_tab));
}

/* The last view's matrix with this one's jitter, which then cancels in the
 * difference between the two */
static void hw_prev_jittered(float *r)
{
    const float jx = hw_view.jitter[0] * 2.0f / (float)hw_rt_w;
    const float jy = (hw_dev->y_up ? -1.0f : 1.0f)
                   * hw_view.jitter[1] * 2.0f / (float)hw_rt_h;
    int i;

    for (i = 0; i < 4; i++)
    {
        r[i * 4 + 0] = hw_prev_viewproj[i * 4 + 0] + jx * hw_prev_viewproj[i * 4 + 3];
        r[i * 4 + 1] = hw_prev_viewproj[i * 4 + 1] + jy * hw_prev_viewproj[i * 4 + 3];
        r[i * 4 + 2] = hw_prev_viewproj[i * 4 + 2];
        r[i * 4 + 3] = hw_prev_viewproj[i * 4 + 3];
    }
}

/* Motion constants for what is drawn with mvp.  place takes its vertices
 * to the world and d the world now to the world then, each NULL for the
 * identity; stays: it is where it was on the screen. */
static hw_consts_t *hw_motion_new(const float *mvp, const float *place,
                                  const float *d, qboolean stays, unsigned *ci)
{
    float then[16], r[16];
    hw_consts_t *c;
    int i;

    if (stays)
        memcpy(r, mvp, sizeof(r));
    else
    {
        /* The draw is jittered, so the last view's matrix is given the
         * same jitter, and it cancels in the difference. */
        const float jx = hw_view.jitter[0] * 2.0f / (float)hw_rt_w;
        const float jy = (hw_dev->y_up ? -1.0f : 1.0f)
                       * hw_view.jitter[1] * 2.0f / (float)hw_rt_h;
        memcpy(r, hw_prev_viewproj, sizeof(r));
        if (d)
        {
            hw_mat_mul(then, r, d);
            memcpy(r, then, sizeof(r));
        }
        if (place)
        {
            hw_mat_mul(then, r, place);
            memcpy(r, then, sizeof(r));
        }
        for (i = 0; i < 4; i++)
        {
            r[i * 4 + 0] += jx * r[i * 4 + 3];
            r[i * 4 + 1] += jy * r[i * 4 + 3];
        }
    }

    c = hw_new_consts(ci);
    memcpy(c->mvp, mvp, sizeof(c->mvp));
    for (i = 0; i < 4; i++)
    {
        c->eye_time[i] = r[0 * 4 + i];
        c->params[i]   = r[1 * 4 + i];
        c->tone[i]     = r[2 * 4 + i];
        c->color[i]    = r[3 * 4 + i];
    }
    c->eye_time[2] = hw_dev->y_up ? 1.0f : 0.0f;
    c->params[2]   = c->tone[2] = c->color[2] = 0.0f;
    return c;
}

/* Constants for the motion of entity id, whose vertices place takes to
 * the world (NULL: they are there) and mvp to the picture, or
 * HW_NO_MOTION when it has not moved since the last view or was not in
 * it.  between, for a posed draw, goes in as it is now and comes out as
 * it was. */
static unsigned hw_motion_consts(int id, const float *model, const float *mvp,
                                 const float *place, qboolean fixed_to_view, hw_between_t *between)
{
    hw_motion_t *slot = NULL;
    unsigned h = ((unsigned)id * 2654435761u) % HW_MOTION_SLOTS;
    float prev[16], inv[16], d[16];
    float step;
    hw_between_t was;
    hw_consts_t *c;
    qboolean posed_anew = false;
    unsigned ci;
    int i;

    if (!hw_reproject_ok || !id)
        return HW_NO_MOTION;
    for (i = 0; i < HW_MOTION_PROBE; i++)
    {
        hw_motion_t *s = &hw_motion_tab[(h + (unsigned)i) % HW_MOTION_SLOTS];
        if (s->id == id)
        {
            slot = s;
            break;
        }
        /* One not drawn in the last view is free to take. */
        if (!slot && (!s->id || hw_view_count - s->view > 1))
            slot = s;
    }
    if (!slot)
        return HW_NO_MOTION;
    if (slot->id == id && slot->view == hw_view_count)
        return slot->consts;   /* a second batch of the same entity */
    if (slot->id != id || hw_view_count - slot->view != 1)
    {
        slot->id     = id;
        slot->view   = hw_view_count;
        slot->consts = HW_NO_MOTION;
        memcpy(slot->m, model, sizeof(slot->m));
        memset(&slot->between, 0, sizeof(slot->between));
        if (between)
            slot->between = *between;
        return HW_NO_MOTION;
    }
    memcpy(prev, slot->m, sizeof(prev));
    memcpy(slot->m, model, sizeof(slot->m));
    slot->view   = hw_view_count;
    slot->consts = HW_NO_MOTION;
    if (between)
    {
        /* Another model in its place is not a movement of this one. */
        was = slot->between.mesh == between->mesh ? slot->between : *between;
        slot->between = *between;
        posed_anew = was.pose[0] != between->pose[0] || was.pose[1] != between->pose[1]
                  || (was.blend != between->blend && was.pose[0] != was.pose[1]);
    }

    step =  (float)fabs(prev[12] - model[12]) + (float)fabs(prev[13] - model[13])
          + (float)fabs(prev[14] - model[14]);
    if (step > HW_MOTION_MAX_STEP)
        return HW_NO_MOTION;
    if (!fixed_to_view && !posed_anew && !memcmp(prev, model, sizeof(prev)))
        return HW_NO_MOTION;
    if (hw_num_consts >= HW_MAX_CONSTS)
        return HW_NO_MOTION;

    if (!fixed_to_view)
    {
        /* Inverse of a rotation and a translation. */
        memset(inv, 0, sizeof(inv));
        for (i = 0; i < 3; i++)
        {
            inv[0 * 4 + i] = model[i * 4 + 0];
            inv[1 * 4 + i] = model[i * 4 + 1];
            inv[2 * 4 + i] = model[i * 4 + 2];
            inv[3 * 4 + i] = -(  model[i * 4 + 0] * model[12]
                               + model[i * 4 + 1] * model[13]
                               + model[i * 4 + 2] * model[14]);
        }
        inv[15] = 1.0f;
        hw_mat_mul(d, prev, inv);          /* world now to world then */
    }
    /* The weapon rides with the eye. */
    c = hw_motion_new(mvp, place, d, fixed_to_view, &ci);
    if (between)
    {
        c->params[2] = between->blend;
        c->tone[2]   = was.blend;
        *between     = was;
    }
    slot->consts = ci;
    return ci;
}

static hw_surf_t  *hw_chain_head[HW_MAX_CHAINS];
static texture_t  *hw_chain_tex[HW_MAX_CHAINS];
static short       hw_chain_set[HW_MAX_CHAINS];   /* of lights, or -1 */
static int         hw_num_chains;

static void hw_chain_add(hw_surf_t *hs, texture_t *t, int set)
{
    int i;
    for (i = hw_num_chains - 1; i >= 0; i--)
        if (hw_chain_tex[i] == t && hw_chain_set[i] == set)
            break;
    if (i < 0)
    {
        if (hw_num_chains >= HW_MAX_CHAINS)
            return;
        i = hw_num_chains++;
        hw_chain_tex[i]  = t;
        hw_chain_set[i]  = (short)set;
        hw_chain_head[i] = NULL;
    }
    hs->chain        = hw_chain_head[i];
    hw_chain_head[i] = hs;
}

static unsigned hw_write_fan(unsigned *idx, const hw_surf_t *hs)
{
    unsigned n = 0, k;
    for (k = 2; k < hs->num_verts; k++)
    {
        idx[n++] = hs->first_vert;
        idx[n++] = hs->first_vert + k - 1;
        idx[n++] = hs->first_vert + k;
    }
    return n;
}

static unsigned hw_emit_fan(const hw_surf_t *hs)
{
    const unsigned n = hw_write_fan(&hw_frame.indices[hw_num_indices], hs);
    hw_num_indices += n;
    return n;
}

static unsigned hw_surf_indices(const hw_surf_t *hs)
{
    return hs->num_verts > 2 ? (unsigned)(hs->num_verts - 2) * 3 : 0;
}

/* The part of a polygon on one side of a line of its texture's: s (which
 * is 0) or t is at least, or at most, a number; or its depth is, where the
 * third has that.  in and out have room for
 * one more than there are. */
#define HW_DECAL_VERTS 72
typedef struct { float pos[3], st[3]; } hw_cut_t;
static int hw_cut(const hw_cut_t *in, int n, hw_cut_t *out, int which, float at, float sign)
{
    int i, j, count = 0;
    for (i = 0; i < n && count < HW_DECAL_VERTS - 2; i++)
    {
        const hw_cut_t *a = &in[i], *b = &in[(i + 1) % n];
        const float da = (a->st[which] - at) * sign, db = (b->st[which] - at) * sign;
        if (da >= 0.0f)
            out[count++] = *a;
        if ((da > 0.0f && db < 0.0f) || (da < 0.0f && db > 0.0f))
        {
            const float f = da / (da - db);
            for (j = 0; j < 3; j++)
                out[count].pos[j] = a->pos[j] + (b->pos[j] - a->pos[j]) * f;
            for (j = 0; j < 3; j++)
                out[count].st[j] = a->st[j] + (b->st[j] - a->st[j]) * f;
            count++;
        }
    }
    return count;
}

/* A liquid that the eye is right before is in most of the view nearer than
 * what the device cuts off, and what is behind it was seen there.  That part
 * of a polygon that is in the view goes on the plane where that ends, to
 * where it is in the picture: in bands, since there it all is as deep and
 * the texture has to be right.  eye is where that is in the space of the
 * vertices, and mvp their matrix.  Returns how many indices it took. */
#define HW_NEAR_LIQUID (HW_NEAR * 2.5f)
static unsigned hw_near_liquid(const hw_cut_t *poly, int n, const float *eye,
                               const float *mvp, const byte *color)
{
    static const float bands[] = { 0.03f, 0.06f, 0.12f, 0.25f, 0.5f, 1.0f };
    static hw_cut_t a[HW_DECAL_VERTS], b[HW_DECAL_VERTS];
    static hw_cut_t seen[HW_DECAL_VERTS];
    const unsigned first = hw_num_indices;
    int i, k, m;

    memcpy(seen, poly, (size_t)n * sizeof(seen[0]));
    for (i = 0; i < 5; i++)         /* the view's four sides, and the depth */
    {
        const float sign = i & 1 ? -1.0f : 1.0f;
        for (k = 0; k < n; k++)
        {
            const float *p = seen[k].pos;
            const float w = p[0] * mvp[3] + p[1] * mvp[7] + p[2] * mvp[11] + mvp[15];
            const int c = i >> 1;
            seen[k].st[2] = i == 4 ? w : w * 1.01f
                + sign * (p[0] * mvp[c] + p[1] * mvp[4 + c] + p[2] * mvp[8 + c] + mvp[12 + c]);
        }
        if (i == 4)
            break;
        n = hw_cut(seen, n, a, 2, 0.0f, 1.0f);
        memcpy(seen, a, (size_t)n * sizeof(seen[0]));
    }
    for (i = 0; i < 5; i++)
    {
        m = hw_cut(seen, n, a, 2, bands[i] * HW_NEAR, 1.0f);
        m = hw_cut(a, m, b, 2, bands[i + 1] * HW_NEAR, -1.0f);
        if (m < 3 || !hw_room((unsigned)m, (unsigned)(m - 2) * 3))
            continue;
        for (k = 0; k < m; k++)
        {
            const float far_off = HW_NEAR * 1.002f / b[k].st[2];
            hwk_vertex(&hw_frame.verts[hw_num_verts + (unsigned)k],
                       hwk_set(eye[0] + (b[k].pos[0] - eye[0]) * far_off,
                               eye[1] + (b[k].pos[1] - eye[1]) * far_off,
                               eye[2] + (b[k].pos[2] - eye[2]) * far_off),
                       b[k].st[0], b[k].st[1], color);
        }
        for (k = 2; k < m; k++)
        {
            hw_frame.indices[hw_num_indices++] = hw_num_verts;
            hw_frame.indices[hw_num_indices++] = hw_num_verts + (unsigned)k - 1;
            hw_frame.indices[hw_num_indices++] = hw_num_verts + (unsigned)k;
        }
        hw_num_verts += (unsigned)m;
    }
    return hw_num_indices - first;
}

/* What is in one plane with something else, a few steps nearer in depth */
static void hw_step_nearer(float *mvp, int steps)
{
    int i;

    for (i = 0; steps && i < 4; i++)
        mvp[i * 4 + 2] -= mvp[i * 4 + 3] * 1e-6f * steps;
}

/* The sky is as far off wherever the eye goes, and not where the surfaces are
 * that show it: for an upscaler those went along with the eye */
static unsigned hw_motion_sky(unsigned consts)
{
    static unsigned view, own;

    if (!hw_reproject_ok || hw_num_consts >= HW_MAX_CONSTS
        || VectorCompare(hw_eye_was.origin, hw_eye_now.origin)
        || memcmp(HW_CONSTS(consts)->mvp, hw_viewproj, sizeof(hw_viewproj)))
        return HW_NO_MOTION;
    if (view != hw_view_count)
    {
        float d[16];

        memset(d, 0, sizeof(d));
        d[0] = d[5] = d[10] = d[15] = 1.0f;
        VectorSubtract(hw_eye_was.origin, hw_eye_now.origin, (d + 12));
        hw_motion_new(hw_viewproj, NULL, d, false, &own);
        view = hw_view_count;
    }
    return own;
}

/* Draws indices already in the frame as the texture's kind of surface.
 * set is of moving lights, or -1. */
static void hw_draw_surfaces(texture_t *t, int flags, int page, int set, int vb,
                             unsigned consts, unsigned first, unsigned n)
{
    const hw_texref_t *r = hw_texref_find(t, NULL, false);

    if (!r || r->tex < 0)
        return;
    if ((flags & SURF_DRAWSKY) && hw_has_skybox())
        return;             /* it is there already */
    if (flags & SURF_DRAWSKY)
    {
        const unsigned moves = hw_draw_motion;

        hw_draw_motion = hw_motion_sky(consts);
        hw_add_draw(HW_PIPE_SKY, vb, r->tex,
                    r->tex2 >= 0 ? r->tex2 : hw_tex_white,
                    consts, first, n, HW_DRAW_SCISSOR);
        hw_draw_motion = moves;
    }
    else if (flags & SURF_DRAWTURB)
    {
        float alpha = 1.0f;
        if (!n)
            return;
        consts = hw_turb_consts(consts);
        if (R_LiquidsAreTransparent())
        {
            alpha = R_LiquidAlphaForTexture(t);
            if (alpha >= 0.95f || alpha <= 0.05f)
                alpha = 1.0f;
        }
        if (alpha < 1.0f)
        {
            /* Blended liquid goes after everything opaque: note the
             * range and replay it from hw_flush_blend. */
            unsigned ci;
            hw_consts_t *c = hw_new_consts(&ci);
            memcpy(c, HW_CONSTS(consts), HW_CONSTS_BASE);
            c->params[0] = alpha;
            /* (over what is in its very plane, such as ice or a shore) */
            hw_step_nearer(c->mvp, 2);
            if (hw_blend_count_add(vb, r->tex, ci, first, n))
                return;
        }
        hw_add_draw(HW_PIPE_TURB, vb, r->tex, hw_tex_white,
                    consts, first, n, HW_DRAW_SCISSOR);
    }
    else
        hw_add_draw(set >= 0 ? HW_PIPE_LIGHT : HW_PIPE_WORLD, vb, r->tex,
                    hw_lm_tex[page], set >= 0 ? hw_light_sets[set].consts : consts,
                    first, n, HW_DRAW_SCISSOR);
}

/* Draws and empties the chains with one set of constants. */
/* Whose liquids are drawn: the model, the eye in its space and the matrix for
 * what is there */
static struct { const model_t *m; const float *eye, *mvp; } hw_liquids;

static void hw_liquids_of(const model_t *m, const float *eye, const float *mvp)
{
    hw_liquids.m   = m;
    hw_liquids.eye = eye;
    hw_liquids.mvp = mvp;
}

static void hw_draw_near_liquid(texture_t *t, const msurface_t *s, unsigned consts)
{
    static hw_cut_t poly[HW_DECAL_VERTS];
    static const byte white[4] = { 255, 255, 255, 255 };
    const model_t *m = hw_liquids.m;
    const mtexinfo_t *ti = s->texinfo;
    const unsigned first = hw_num_indices;
    unsigned n;
    int i, k;

    if (   fabs(DotProduct(hw_liquids.eye, s->plane->normal) - s->plane->dist) > HW_NEAR_LIQUID
        || s->numedges > HW_DECAL_VERTS - 4)
        return;
    for (i = 0; i < s->numedges; i++)
    {
        const int e = m->surfedges[s->firstedge + i];
        const float *p = e >= 0 ? m->vertexes[m->edges[e].v[0]].position
                                : m->vertexes[m->edges[-e].v[1]].position;
        VectorCopy(p, poly[i].pos);
        for (k = 0; k < 2; k++)     /* (as in the level's own) */
            poly[i].st[k] = (DotProduct(p, ti->vecs[k]) + ti->vecs[k][3] + HW_TURB_MEAN) / 64.0f;
    }
    n = hw_near_liquid(poly, s->numedges, hw_liquids.eye, hw_liquids.mvp, white);
    if (n)
        hw_draw_surfaces(t, s->flags, 0, -1, HW_VB_STREAM, consts, first, n);
}

static void hw_flush_chains(unsigned consts)
{
    int i, page;

    for (i = 0; i < hw_num_chains; i++)
    {
        hw_surf_t *hs    = hw_chain_head[i], *p;
        const int  flags = hs->surf->flags;
        const int  pages = (flags & (SURF_DRAWSKY | SURF_DRAWTURB)) ? 1 : hw_lm_pages;

        for (page = 0; page < pages; page++)
        {
            unsigned first = hw_num_indices, n = 0;
            for (p = hs; p; p = p->chain)
                if (   p->lm_page == page
                    && hw_num_indices + hw_surf_indices(p) <= HW_MAX_INDICES)
                    n += hw_emit_fan(p);
            hw_draw_surfaces(hw_chain_tex[i], flags, page, hw_chain_set[i], hw_level_vb,
                             consts, first, n);
        }
        if (flags & SURF_DRAWTURB)
            for (p = hs; p; p = p->chain)
                hw_draw_near_liquid(hw_chain_tex[i], p->surf, consts);
    }
    hw_num_chains     = 0;
    hw_num_light_sets = 0;
}

/* What is seen through goes over all else: kept till that is drawn */
#define HW_MAX_GLASS 128
static const entity_t *hw_glass[HW_MAX_GLASS];
static float hw_glass_dist[HW_MAX_GLASS];	/* the farthest first */
static int hw_num_glass;
static void hw_draw_glass(const entity_t *e);

static void hw_flush_blend(void)
{
    int i;
    for (i = 0; i < hw_num_blend; i++)
        hw_add_draw(HW_PIPE_TURB_BLEND, hw_blend[i].vb, hw_blend[i].tex,
                    hw_tex_white, hw_blend[i].consts, hw_blend[i].first,
                    hw_blend[i].count, HW_DRAW_SCISSOR | HW_DRAW_THROUGH);
    hw_num_blend = 0;
    for (i = 0; i < hw_num_glass; i++)
        hw_draw_glass(hw_glass[i]);
    hw_num_glass = 0;
}

static void hw_mark_surface(hw_model_t *hm, msurface_t *s, const entity_t *e,
                            const vec3_t org)
{
    hw_surf_t *hs = &hm->surfs[s - hm->surfaces];
    float d;
    int set = -1;

    if (hs->drawframe == hw_drawframe || hs->num_verts < 3)
        return;
    d = DotProduct(org, s->plane->normal) - s->plane->dist;
    if (s->flags & SURF_PLANEBACK)
        d = -d;
    if (d < -0.01f && !(s->flags & SURF_DRAWTURB))
        return;
    hs->drawframe = hw_drawframe;
    if (hs->lit)
    {
        const unsigned lights = hw_surf_dlights(s);
        if (lights && hw_lights_drawn())
            set = hw_light_set(lights);
        hw_check_light(hs, lights && set < 0);
    }
    hw_chain_add(hs, R_TextureAnimation(e, s->texinfo->texture), set);
}

#define HW_DECAL_OFF 0.25f

/* Of a square of 16 texels, those that are no holes: a bit for each */
static unsigned hw_solid_texels(const msurface_t *s, int i, int j, unsigned short *rows)
{
    const texture_t *t = s->texinfo->texture;
    const byte *data = (const byte *)t + t->offsets[0];
    const int w = (int)t->width, h = (int)t->height;
    int x = (s->texturemins[0] + i * 16) % w, y = (s->texturemins[1] + j * 16) % h;
    unsigned any = 0;
    int u, v;

    x += x < 0 ? w : 0;
    y += y < 0 ? h : 0;
    for (v = 0; v < 16; v++, y = y + 1 == h ? 0 : y + 1)
    {
        const byte *row = data + (size_t)y * w;
        int at = x;
        rows[v] = 0;
        for (u = 0; u < 16; u++, at = at + 1 == w ? 0 : at + 1)
            if (row[at] != 255)
                rows[v] |= 1u << u;
        any |= rows[v];
    }
    return any;
}

/* The next rectangle of them, as wide as it is in its first row: it is taken
 * out of there.  False: that was all. */
static qboolean hw_solid_part(unsigned short *rows, int *u, int *v, int *w, int *h)
{
    unsigned run;
    for (*v = 0; *v < 16 && !rows[*v]; (*v)++)
        ;
    if (*v == 16)
        return false;
    for (*u = 0; !(rows[*v] & (1u << *u)); (*u)++)
        ;
    for (*w = 1; *u + *w < 16 && (rows[*v] & (1u << (*u + *w))); (*w)++)
        ;
    run = ((1u << *w) - 1) << *u;
    for (*h = 0; *v + *h < 16 && (rows[*v + *h] & run) == run; (*h)++)
        rows[*v + *h] &= ~run;
    return true;
}

/* What is left on one surface of a model, from there on: the part of it
 * that each covers is drawn over it, cut where the light has its samples,
 * so that the light at the corners makes that between.  org is the eye in
 * the model's space, consts of hw_decal_consts. */
static void hw_draw_decals(const model_t *m, msurface_t *s, const hl_decal_t *d,
                           const vec3_t org, unsigned consts, qboolean glass, qboolean dlights)
{
    static hw_cut_t whole[HW_DECAL_VERTS], a[HW_DECAL_VERTS], b[HW_DECAL_VERTS],
                    strip[HW_DECAL_VERTS];
    static unsigned char light[LM_MAX_BLOCK * LM_MAX_BLOCK * 4];
    const int smax = (s->extents[0] >> 4) + 1, tmax = (s->extents[1] >> 4) + 1;
    const mtexinfo_t *ti = s->texinfo;
    const float side = DotProduct(org, s->plane->normal) - s->plane->dist;
    /* All of it that much nearer to the eye is where it was in the picture,
     * and HW_DECAL_OFF before the wall, however that is turned: near by its
     * depth may change by more in a pixel than by what hw_decal_consts has */
    const float off = qmin(HW_DECAL_OFF / qmax((float)fabs(side), HW_DECAL_OFF), 0.5f);
    const qboolean fence = (s->flags & SURF_DRAWFENCE) && s->texinfo->texture;
    int i, j, k, n;

    if (   ((s->flags & SURF_PLANEBACK) ? side > 0.0f : side < 0.0f)
        || s->numedges < 3 || s->numedges > HW_DECAL_VERTS - 8
        || smax > LM_MAX_BLOCK || tmax > LM_MAX_BLOCK)
        return;
    if (glass)      /* (which shows its colours as they are, and so it does those) */
        memset(light, 128, (size_t)smax * tmax * 4);
    else
        R_BuildLightMapHW(s, light, smax * 4, dlights);
    for (i = 0; i < s->numedges; i++)
    {
        const int e = m->surfedges[s->firstedge + i];
        const float *p = e >= 0 ? m->vertexes[m->edges[e].v[0]].position
                                : m->vertexes[m->edges[-e].v[1]].position;
        for (k = 0; k < 3; k++)
            whole[i].pos[k] = p[k] + (org[k] - p[k]) * off;
        for (k = 0; k < 2; k++)
            whole[i].st[k] = DotProduct(p, ti->vecs[k]) + ti->vecs[k][3] - s->texturemins[k];
        whole[i].st[2] = 0.0f;
    }
    for (; d; d = d->next)
    {
        const float w = d->mark->w * d->ds, h = d->mark->h * d->dt;
        const float s0 = d->at.s - s->texturemins[0] - w * 0.5f;
        const float t0 = d->at.t - s->texturemins[1] - h * 0.5f;
        const int tex = hw_mark_make(d->mark);
        const unsigned first = hw_num_indices;
        if (tex < 0)
            continue;
        n = hw_cut(whole, s->numedges, a, 0, s0, 1.0f);
        n = hw_cut(a, n, b, 0, s0 + w, -1.0f);
        n = hw_cut(b, n, a, 1, t0, 1.0f);
        n = hw_cut(a, n, b, 1, t0 + h, -1.0f);
        if (n < 3)
            continue;
        memcpy(a, b, (size_t)n * sizeof(a[0]));
        for (j = (int)floorf(qmax(t0, 0.0f)) >> 4; j < tmax && j * 16 < t0 + h; j++)
        {
            int ns = hw_cut(a, n, b, 1, (float)(j * 16), 1.0f);
            ns = hw_cut(b, ns, strip, 1, (float)(j * 16 + 16), -1.0f);
            if (ns < 3)
                continue;
            for (i = (int)floorf(qmax(s0, 0.0f)) >> 4; i < smax && i * 16 < s0 + w; i++)
            {
                hw_vertex_t *out;
                static hw_cut_t cell[HW_DECAL_VERTS], solid[HW_DECAL_VERTS];
                static unsigned short rows[16];
                int all, nc = hw_cut(strip, ns, b, 0, (float)(i * 16), 1.0f);
                nc = all = hw_cut(b, nc, cell, 0, (float)(i * 16 + 16), -1.0f);
                if (nc < 3 || (fence && !hw_solid_texels(s, i, j, rows)))
                    continue;
                for (;;)
                {
                    const hw_cut_t *part = cell;
                    if (fence)      /* only on what there is of it */
                    {
                        int u, v, wide, high;
                        if (!hw_solid_part(rows, &u, &v, &wide, &high))
                            break;
                        nc = hw_cut(cell, all, b, 0, (float)(i * 16 + u), 1.0f);
                        nc = hw_cut(b, nc, solid, 0, (float)(i * 16 + u + wide), -1.0f);
                        nc = hw_cut(solid, nc, b, 1, (float)(j * 16 + v), 1.0f);
                        nc = hw_cut(b, nc, solid, 1, (float)(j * 16 + v + high), -1.0f);
                        part = solid;
                    }
                    if (nc >= 3 && hw_room((unsigned)nc, (unsigned)(nc - 2) * 3))
                    {
                        out = &hw_frame.verts[hw_num_verts];
                        for (k = 0; k < nc; k++, out++)
                        {
                            const float ls = part[k].st[0] / 16.0f, lt = part[k].st[1] / 16.0f;
                            const float fs = ls - i, ft = lt - j;
                            const unsigned char *l = &light[(j * smax + i) * 4];
                            const int right = i < smax - 1 ? 4 : 0;
                            const int down = j < tmax - 1 ? smax * 4 : 0;
                            byte color[4];
                            int c;
                            for (c = 0; c < 3; c++)
                            {
                                const float v = (l[c] * (1.0f - fs) + l[c + right] * fs) * (1.0f - ft)
                                              + (l[c + down] * (1.0f - fs) + l[c + down + right] * fs) * ft;
                                color[c] = (byte)(v * 2.0f > 255.0f ? 255.0f : v * 2.0f);
                            }
                            color[3] = 255;
                            hwk_vertex(out, hwk_set(part[k].pos[0], part[k].pos[1], part[k].pos[2]),
                                       (part[k].st[0] - s0) / w, (part[k].st[1] - t0) / h, color);
                        }
                        for (k = 2; k < nc; k++)
                        {
                            hw_frame.indices[hw_num_indices++] = hw_num_verts;
                            hw_frame.indices[hw_num_indices++] = hw_num_verts + (unsigned)k - 1;
                            hw_frame.indices[hw_num_indices++] = hw_num_verts + (unsigned)k;
                        }
                        hw_num_verts += (unsigned)nc;
                    }
                    if (!fence)
                        break;
                }
            }
        }
        if (hw_num_indices > first)
            hw_add_draw(HW_PIPE_SHADOW, HW_VB_STREAM, tex, hw_tex_white, consts, first,
                        hw_num_indices - first, HW_DRAW_SCISSOR);
    }
}

/* Constants to draw over what is there already with others, a hair before it */
static unsigned hw_decal_consts(unsigned consts)
{
    unsigned ci;
    hw_consts_t *c = hw_new_consts(&ci);
    int i;
    memcpy(c, HW_CONSTS(consts), HW_CONSTS_BASE);
    for (i = 0; i < 4; i++)
        c->mvp[i * 4 + 2] -= c->mvp[i * 4 + 3] * 2.0e-5f;
    c->params[0] = 1.0f;
    return ci;
}

static void hw_draw_model_decals(const model_t *m, const vec3_t org, unsigned consts,
                                 qboolean glass)
{
    unsigned mine = ~0u;
    int i;
    for (i = 0; i < m->nummodelsurfaces; i++)
    {
        msurface_t *s = &m->surfaces[m->firstmodelsurface + i];
        const hl_decal_t *d = HL_SurfDecals(s);
        if (!d)
            continue;
        if (mine == ~0u)
            mine = hw_decal_consts(consts);
        hw_draw_decals(m, s, d, org, mine, glass, s->dlightframe == r_framecount);
    }
}

/* Model to world: x forward, y left, z up; and the eye in the model's space */
static void hw_brush_place(const entity_t *e, float *model, vec3_t org)
{
    vec3_t fwd, right, up, rel;
    int i;

    AngleVectors(e->angles, fwd, right, up);
    VectorSubtract(r_origin, e->origin, rel);
    org[0] = DotProduct(rel, fwd);
    org[1] = -DotProduct(rel, right);
    org[2] = DotProduct(rel, up);
    for (i = 0; i < 3; i++)
    {
        model[0 * 4 + i] = fwd[i];
        model[1 * 4 + i] = -right[i];
        model[2 * 4 + i] = up[i];
        model[3 * 4 + i] = e->origin[i];
    }
    model[3] = model[7] = model[11] = 0.0f;
    model[15] = 1.0f;
}

/* The matrix of such an entity, or of its faces that are in the very plane of
 * a wall: a little nearer (1) or further (-1) in depth than that is. */
static void hw_brush_mvp(float *mvp, const float *model, int nearer)
{
    hw_mat_mul(mvp, hw_viewproj, model);
    hw_step_nearer(mvp, nearer);
}

static void hw_draw_glass(const entity_t *e)
{
    const model_t *m = e->model;
    const hl_look_t *look = e->look;
    static hw_cut_t poly[HW_DECAL_VERTS];
    vec3_t fwd, right, up, rel, org;
    float st[2];
    byte color[4];
    int i, j, k;

    AngleVectors(e->angles, fwd, right, up);
    VectorSubtract(r_origin, e->origin, rel);
    org[0] = DotProduct(rel, fwd);
    org[1] = -DotProduct(rel, right);
    org[2] = DotProduct(rel, up);
    memset(color, 255, sizeof(color));
    if (R_OwnLit(e))        /* (twice the texture at most: the solid pipe doubles it) */
        color[0] = color[1] = color[2] = !look ? (byte)(e->abslight >> 1)
            : e->abslight > 127 ? 255 : (byte)(e->abslight * 2);
    if (look)
        color[3] = (byte)look->alpha;
    for (i = 0; i < m->nummodelsurfaces; i++)
    {
        const msurface_t *s = &m->surfaces[m->firstmodelsurface + i];
        const mtexinfo_t *ti = s->texinfo;
        const texture_t *t = R_TextureAnimation(e, ti->texture);
        const unsigned first = hw_num_indices, base = hw_num_verts;
        const hw_texref_t *r;
        const float gone = R_Scroll(e, t);
        qboolean near_eye;
        float d = DotProduct(org, s->plane->normal) - s->plane->dist;
        if (s->flags & SURF_PLANEBACK)
            d = -d;
        if (   d < 0 || (s->flags & SURF_DRAWSKY) || s->numedges < 3
            || (s->flags & SURF_HIDDEN)
            || !hw_room((unsigned)s->numedges, (unsigned)(s->numedges - 2) * 3))
            continue;
        r = look && look->rendermode == HL_RENDER_ADD
            ? hw_glow_texture((const byte *)t + t->offsets[0], t->width, t->height)
            : hw_texref_find(t, NULL, false);
        if (!r || r->tex < 0)
            continue;
        near_eye = d < HW_NEAR_LIQUID && s->numedges <= HW_DECAL_VERTS - 4;
        for (j = 0; j < s->numedges; j++)
        {
            const int n = m->surfedges[s->firstedge + j];
            const float *p = n >= 0
                ? m->vertexes[m->edges[n].v[0]].position
                : m->vertexes[m->edges[-n].v[1]].position;
            vec3_t pos;
            for (k = 0; k < 3; k++)
                pos[k] = e->origin[k] + fwd[k] * p[0] - right[k] * p[1] + up[k] * p[2];
            st[0] = (DotProduct(p, ti->vecs[0]) + ti->vecs[0][3] + gone) / (float)t->width;
            st[1] = (DotProduct(p, ti->vecs[1]) + ti->vecs[1][3]) / (float)t->height;
            hwk_vertex(&hw_frame.verts[base + (unsigned)j],
                       hwk_set(pos[0], pos[1], pos[2]), st[0], st[1], color);
            if (near_eye)
            {
                VectorCopy(pos, poly[j].pos);
                poly[j].st[0] = st[0];
                poly[j].st[1] = st[1];
            }
        }
        for (j = 2; j < s->numedges; j++)
        {
            hw_frame.indices[hw_num_indices++] = base;
            hw_frame.indices[hw_num_indices++] = base + (unsigned)j - 1;
            hw_frame.indices[hw_num_indices++] = base + (unsigned)j;
        }
        hw_num_verts += (unsigned)s->numedges;
        if (near_eye)
            hw_near_liquid(poly, s->numedges, r_origin, hw_viewproj, color);
        hw_add_draw(!look ? HW_PIPE_ALIAS : look->rendermode == HL_RENDER_ADD
                    ? HW_PIPE_ADD : HW_PIPE_SHADOW, HW_VB_STREAM, r->tex, hw_tex_white,
                    hw_consts_world, first, hw_num_indices - first,
                    HW_DRAW_SCISSOR | (look ? HW_DRAW_THROUGH : 0));
    }
    for (i = 0; i < m->nummodelsurfaces; i++)
        if (HL_SurfDecals(&m->surfaces[m->firstmodelsurface + i]))
        {
            float model[16];
            unsigned ci;
            hw_consts_t *c = hw_new_consts(&ci);
            hw_brush_place(e, model, org);
            hw_brush_mvp(c->mvp, model, e->model->onwall);
            hw_draw_model_decals(m, org, ci, true);
            break;
        }
}

/* A surface of a belt, by itself: its texture lies elsewhere every frame */
static qboolean hw_draw_belt(hw_model_t *hm, msurface_t *s, const entity_t *e,
                             const vec3_t org, unsigned consts)
{
    hw_surf_t *hs = &hm->surfs[s - hm->surfaces];
    const model_t *m = hm->model;
    const mtexinfo_t *ti = s->texinfo;
    texture_t *t = R_TextureAnimation(e, ti->texture);
    const float gone = R_Scroll(e, t), side = DotProduct(org, s->plane->normal) - s->plane->dist;
    const unsigned first = hw_num_indices, base = hw_num_verts;
    const hw_texref_t *r;
    int j;

    if (gone == 0.0f || !hs->lit || !(r = hw_texref_find(t, NULL, false))
        || r->tex < 0 || r->framed)
        return false;
    if (   ((s->flags & SURF_PLANEBACK) ? side > 0.0f : side < 0.0f)
        || !hw_room((unsigned)s->numedges, (unsigned)(s->numedges - 2) * 3))
        return true;
    hw_check_light(hs, hw_surf_dlights(s) != 0);
    for (j = 0; j < s->numedges; j++)
    {
        const int n = m->surfedges[s->firstedge + j];
        const float *p = n >= 0
            ? m->vertexes[m->edges[n].v[0]].position
            : m->vertexes[m->edges[-n].v[1]].position;
        const float fs = DotProduct(p, ti->vecs[0]) + ti->vecs[0][3];
        const float ft = DotProduct(p, ti->vecs[1]) + ti->vecs[1][3];
        hw_vertex_t v;

        v.pos[0] = p[0];
        v.pos[1] = p[1];
        v.pos[2] = p[2];
        v.st[0]  = (fs + gone) / (float)t->width;
        v.st[1]  = ft / (float)t->height;
        hw_surf_vertex(&v, hs, fs, ft);
        hw_frame.verts[base + (unsigned)j] = v;
    }
    for (j = 2; j < s->numedges; j++)
    {
        hw_frame.indices[hw_num_indices++] = base;
        hw_frame.indices[hw_num_indices++] = base + (unsigned)j - 1;
        hw_frame.indices[hw_num_indices++] = base + (unsigned)j;
    }
    hw_num_verts += (unsigned)s->numedges;
    hw_add_draw(HW_PIPE_WORLD, HW_VB_STREAM, r->tex, hw_lm_tex[hs->lm_page],
                consts, first, hw_num_indices - first, HW_DRAW_SCISSOR);
    return true;
}

static void hw_draw_brush_entity(entity_t *e)
{
    model_t    *m  = e->model;
    hw_model_t *hm = hw_find_model(m);
    hw_consts_t *c;
    unsigned ci;
    vec3_t org;
    float model[16], mvp[16];
    int i, k;

    if (!hm || !hm->surfs)
        return;
    if (R_IsGlass(e))
    {
        const float dist = R_GlassDistance(e);

        if (hw_num_glass == HW_MAX_GLASS)
            return;
        for (i = hw_num_glass++; i > 0 && hw_glass_dist[i - 1] < dist; i--)
        {
            hw_glass[i]      = hw_glass[i - 1];
            hw_glass_dist[i] = hw_glass_dist[i - 1];
        }
        hw_glass[i]      = e;
        hw_glass_dist[i] = dist;
        return;
    }
    if (R_OwnLit(e))
    {
        hw_draw_glass(e);
        return;
    }

    hw_brush_place(e, model, org);

    if (m->firstmodelsurface != 0)
        R_PushDlights(m->nodes + m->hulls[0].firstclipnode);

    hw_drawframe++;
    hw_brush_mvp(mvp, model, 0);
    hw_draw_motion = hw_motion_consts(e->motion_id, model, mvp, model, false, NULL);
    /* (a wall's plane is what few have a face in, and it comes last) */
    for (k = 0; k < (m->onwall ? 3 : 1); k++)
    {
        static const int which[3] = { 0, SURF_ONWALL, SURF_ONWALL | SURF_BEFORE };

        hw_brush_mvp(mvp, model, k == 2 ? 1 : -k);
        c = hw_new_consts(&ci);
        memcpy(c->mvp, mvp, sizeof(c->mvp));
        c->eye_time[0] = org[0];
        c->eye_time[1] = org[1];
        c->eye_time[2] = org[2];
        for (i = 0; i < m->nummodelsurfaces; i++)
        {
            msurface_t *s = &m->surfaces[m->firstmodelsurface + i];
            if (   (s->flags & (SURF_ONWALL | SURF_BEFORE)) == which[k] && !(s->flags & SURF_HIDDEN)
                && (!e->look || !hw_draw_belt(hm, s, e, org, ci)))
                hw_mark_surface(hm, s, e, org);
        }
        hw_light_set_consts(mvp);
        hw_liquids_of(m, org, mvp);
        hw_flush_chains(ci);
    }
    hw_draw_model_decals(m, org, ci, false);
    hw_draw_motion = HW_NO_MOTION;
}

/* The level's surfaces are grouped by what they are drawn with.  The
 * groups list those that can be seen from the leaf the view is in, and
 * their triangles, ready to copy; that changes with the leaf only, and
 * the GPU clips to the view and culls what faces away. */
typedef struct hw_group_s {
    texture_t *texture;
    int        flags;       /* the surfaces' */
    int        page;        /* of the lightmaps */
    int        surfs_at, num_surfs;      /* in hw_vis_surfs */
    unsigned   indices_at, num_indices;  /* in hw_vis_indices */
    int        litframe;    /* one of them is lit, hw_drawframe */
} hw_group_t;

static hw_group_t *hw_groups;
static int         hw_num_groups;
static hw_surf_t **hw_vis_surfs;
static unsigned   *hw_vis_indices;
static int         hw_vis_stamp;            /* counts the lists made */
static int         hw_vis_count = -1;       /* r_visframecount of this one */
static int         hw_vis_styles[256];      /* light styles it is lit by */
/* The surfaces moving lights reach this frame, and those that have had
 * such a light put into their lightmap, this frame and the last */
static hw_surf_t **hw_lit_surfs, **hw_baked_surfs[2];
static int         hw_num_lit, hw_num_baked[2];

static void hw_vis_free(void)
{
    free(hw_groups);
    free(hw_vis_surfs);
    free(hw_vis_indices);
    hw_groups       = NULL;
    hw_vis_surfs    = NULL;
    hw_vis_indices  = NULL;
    hw_num_groups   = 0;
    hw_vis_count    = -1;
    hw_num_baked[0] = hw_num_baked[1] = 0;
}

static void hw_vis_create(hw_model_t *hm)
{
    const model_t *m = hm->model;
    unsigned total = 0;
    int i, g, at = 0;

    hw_vis_free();
    if (m->numsurfaces < 1)
        return;
    hw_groups    = (hw_group_t *)calloc((size_t)m->numsurfaces, sizeof(*hw_groups));
    /* the visible, the lit and two of the baked */
    hw_vis_surfs = (hw_surf_t **)malloc((size_t)m->numsurfaces * 4 * sizeof(*hw_vis_surfs));
    if (!hw_groups || !hw_vis_surfs)
    {
        hw_vis_free();
        return;
    }
    hw_lit_surfs      = hw_vis_surfs + m->numsurfaces;
    hw_baked_surfs[0] = hw_lit_surfs + m->numsurfaces;
    hw_baked_surfs[1] = hw_baked_surfs[0] + m->numsurfaces;

    for (i = 0; i < m->numsurfaces; i++)
    {
        hw_surf_t *hs = &hm->surfs[i];
        texture_t *t  = hs->surf->texinfo->texture;
        hs->group    = -1;
        hs->visframe = hs->litframe = -1;
        if (!t || hs->num_verts < 3)
            continue;
        for (g = hw_num_groups - 1; g >= 0; g--)
            if (   hw_groups[g].texture == t && hw_groups[g].page == hs->lm_page
                && hw_groups[g].flags == hs->surf->flags)
                break;
        if (g < 0)
        {
            g = hw_num_groups++;
            hw_groups[g].texture  = t;
            hw_groups[g].page     = hs->lm_page;
            hw_groups[g].flags    = hs->surf->flags;
            hw_groups[g].litframe = -1;
        }
        hs->group = g;
        hw_groups[g].num_surfs++;
        hw_groups[g].num_indices += hw_surf_indices(hs);
    }
    for (g = 0; g < hw_num_groups; g++)
    {
        hw_groups[g].surfs_at   = at;
        hw_groups[g].indices_at = total;
        at    += hw_groups[g].num_surfs;
        total += hw_groups[g].num_indices;
        hw_groups[g].num_surfs   = 0;
        hw_groups[g].num_indices = 0;
    }
    hw_vis_indices = (unsigned *)malloc(((size_t)total + 1) * sizeof(*hw_vis_indices));
    if (!hw_vis_indices)
        hw_vis_free();
}

/* Lists what can be seen from the view's leaf, when that has changed,
 * and brings its lightmaps up to date with the light styles. */
static void hw_vis_update(hw_model_t *hm)
{
    const model_t *wm = hm->model;
    int i, j;

    if (hw_vis_count != r_visframecount)
    {
        hw_vis_count = r_visframecount;
        hw_vis_stamp++;
        for (i = 0; i < hw_num_groups; i++)
        {
            hw_groups[i].num_surfs   = 0;
            hw_groups[i].num_indices = 0;
        }
        for (i = 0; i < wm->numleafs; i++)
        {
            const mleaf_t *leaf = &wm->leafs[i + 1];
            msurface_t **mark = leaf->firstmarksurface;
            if (leaf->visframe != r_visframecount || leaf->contents == CONTENTS_SOLID)
                continue;
            for (j = 0; j < leaf->nummarksurfaces; j++, mark++)
            {
                hw_surf_t *hs = &hm->surfs[*mark - hm->surfaces];
                hw_group_t *g;
                if (hs->visframe == hw_vis_stamp || hs->group < 0)
                    continue;
                hs->visframe = hw_vis_stamp;
                g = &hw_groups[hs->group];
                hw_vis_surfs[g->surfs_at + g->num_surfs++] = hs;
                g->num_indices += hw_write_fan(
                    &hw_vis_indices[g->indices_at + g->num_indices], hs);
            }
        }
    }
    else if (!memcmp(hw_vis_styles, d_lightstylevalue, sizeof(hw_vis_styles)))
        return;

    memcpy(hw_vis_styles, d_lightstylevalue, sizeof(hw_vis_styles));
    for (i = 0; i < hw_num_groups; i++)
        for (j = 0; j < hw_groups[i].num_surfs; j++)
        {
            hw_surf_t *hs = hw_vis_surfs[hw_groups[i].surfs_at + j];
            if (hs->lit)
                hw_check_light(hs, false);
        }
}

/* Does the light, this far from the surface's plane, reach the surface?
 * Measured the shorter way of the texture's space and the world's. */
static qboolean hw_light_reaches(const dlight_t *dl, const msurface_t *s, float dist)
{
    const float rad = dl->radius - (float)fabs(dist);
    int i;
    if (rad < dl->minlight)
        return false;
    for (i = 0; i < 2; i++)
    {
        const float *v = s->texinfo->vecs[i];
        /* where the light's foot on the plane is */
        const float at = DotProduct(dl->origin, v) - dist * DotProduct(s->plane->normal, v)
                       + v[3] - s->texturemins[i];
        const float over = at < 0.0f ? -at : at - s->extents[i];
        if (over > rad && over * over > rad * rad * DotProduct(v, v))
            return false;
    }
    return true;
}

/* Adds light num to the listed surfaces it reaches below the node. */
static void hw_light_world(hw_model_t *hm, int num, const mnode_t *node)
{
    const dlight_t *dl = &cl_dlights[num];

    while (node->contents >= 0)
    {
        const mplane_t *plane = node->plane;
        const float dist = DotProduct(dl->origin, plane->normal) - plane->dist;
        hw_surf_t *hs;
        int i;

        if (dist > dl->radius)
        {
            node = node->children[0];
            continue;
        }
        if (dist < -dl->radius)
        {
            node = node->children[1];
            continue;
        }
        hs = &hm->surfs[node->firstsurface];
        for (i = 0; i < node->numsurfaces; i++, hs++)
        {
            if (   hs->visframe != hw_vis_stamp || !hs->lit
                || !hw_light_reaches(dl, hs->surf, dist))
                continue;
            if (hs->litframe != hw_drawframe)
            {
                hs->litframe = hw_drawframe;
                hs->lights   = 0;
                hw_lit_surfs[hw_num_lit++] = hs;
            }
            hs->lights |= 1u << num;
        }
        hw_light_world(hm, num, node->children[0]);
        node = node->children[1];
    }
}

/* Finds the surfaces moving lights reach.  They leave their groups for
 * the chains, with the lights in the draw or in the lightmap. */
static void hw_vis_lights(hw_model_t *hm)
{
    hw_surf_t **old = hw_baked_surfs[0];
    const int num_old = hw_num_baked[0];
    int i;

    hw_baked_surfs[0] = hw_baked_surfs[1];
    hw_baked_surfs[1] = old;
    hw_num_baked[0]   = 0;
    hw_num_lit        = 0;
    if (!r_fullbright.value && hm->model->lightdata)
        for (i = 0; i < MAX_DLIGHTS; i++)
            if (cl_dlights[i].die > 0 && cl_dlights[i].radius > 0 && !cl_dlights[i].models)
                hw_light_world(hm, i, hm->model->nodes);

    for (i = 0; i < hw_num_lit; i++)
    {
        hw_surf_t *hs = hw_lit_surfs[i];
        msurface_t *s = (msurface_t *)hs->surf;
        const float side = DotProduct(r_origin, s->plane->normal) - s->plane->dist;
        int set;

        hw_groups[hs->group].litframe = hw_drawframe;
        if ((s->flags & SURF_PLANEBACK) ? side > 0.01f : side < -0.01f)
            continue;
        set = hw_lights_drawn() ? hw_light_set(hs->lights) : -1;
        if (set < 0)
        {
            s->dlightbits[0] = hs->lights;    /* for R_AddDynamicLights */
            hw_baked_surfs[0][hw_num_baked[0]++] = hs;
        }
        hw_check_light(hs, set < 0);
        hw_chain_add(hs, R_TextureAnimation(&r_worldentity, s->texinfo->texture), set);
    }
    /* The lights that have left again */
    for (i = 0; i < num_old; i++)
        if (old[i]->dlight && old[i]->litframe != hw_drawframe)
            hw_check_light(old[i], false);
}

static void hw_draw_groups(unsigned consts)
{
    int i, j;
    for (i = 0; i < hw_num_groups; i++)
    {
        const hw_group_t *g = &hw_groups[i];
        const unsigned first = hw_num_indices;
        unsigned n = g->num_indices;

        if (!n)
            continue;
        if (n > HW_MAX_INDICES - first)
            n = (HW_MAX_INDICES - first) / 3 * 3;
        if (g->litframe != hw_drawframe)
        {
            memcpy(&hw_frame.indices[first], &hw_vis_indices[g->indices_at],
                   n * sizeof(unsigned));
            hw_num_indices += n;
        }
        else
        {
            for (n = 0, j = 0; j < g->num_surfs; j++)
            {
                const hw_surf_t *hs = hw_vis_surfs[g->surfs_at + j];
                if (   hs->litframe != hw_drawframe
                    && hw_num_indices + hw_surf_indices(hs) <= HW_MAX_INDICES)
                    n += hw_emit_fan(hs);
            }
        }
        hw_draw_surfaces(R_TextureAnimation(&r_worldentity, g->texture), g->flags,
                         g->page, -1, hw_level_vb, consts, first, n);
        if (g->flags & SURF_DRAWTURB)
            for (j = 0; j < g->num_surfs; j++)
                hw_draw_near_liquid(R_TextureAnimation(&r_worldentity, g->texture),
                                    hw_vis_surfs[g->surfs_at + j]->surf, consts);
    }
}

/* The world's have a list of their own: it has too many surfaces to ask. */
static void hw_draw_world_decals(const model_t *m, const hw_model_t *hm, unsigned consts)
{
    unsigned mine = ~0u;
    msurface_t *s;
    const hl_decal_t *d;
    int i;
    for (i = 0; (d = HL_FirstDecal(i, &s)) != NULL; i++)
    {
        const hw_surf_t *hs = &hm->surfs[s - m->surfaces];
        if (   d != HL_SurfDecals(s) || s >= m->surfaces + m->nummodelsurfaces
            || hs->visframe != hw_vis_stamp)
            continue;
        if (mine == ~0u)
            mine = hw_decal_consts(consts);
        /* (hw_vis_lights has put those that move into its lightmap) */
        hw_draw_decals(m, s, d, r_origin, mine, false,
                       hs->dlight && hs->litframe == hw_drawframe);
    }
}

/* The box, before all else and over nothing: what of it is not covered is
 * where the level lets it be seen. */
static void hw_draw_skybox(unsigned consts)
{
    static const byte white[4] = { 255, 255, 255, 255 };
    const float far_off = 512.0f;
    int i, j, k;

    for (i = 0; i < hw_num_groups; i++)
        if ((hw_groups[i].flags & SURF_DRAWSKY) && hw_groups[i].num_indices)
            break;
    if (i == hw_num_groups || !hw_has_skybox())
        return;
    for (i = 0; i < HL_SKY_SIDES; i++)
    {
        const hl_skyside_t *at = &hl_skysides[i];
        const int tex = hw_skyside_make(i);
        const unsigned first = hw_num_indices, base = hw_num_verts;
        if (tex < 0 || !hw_room(4, 6))
            return;
        for (j = 0; j < 4; j++)
        {
            const float s = (j == 1 || j == 2) ? 1.0f : 0.0f, t = j >= 2 ? 1.0f : 0.0f;
            vec3_t p;
            p[at->right] = r_origin[at->right] + (s * 2.0f - 1.0f) * at->rightsign * far_off;
            p[at->up]    = r_origin[at->up] + (1.0f - t * 2.0f) * at->upsign * far_off;
            p[at->in]    = r_origin[at->in] + at->insign * far_off;
            hwk_vertex(&hw_frame.verts[base + (unsigned)j], hwk_set(p[0], p[1], p[2]), s, t,
                       white);
        }
        for (k = 0; k < 6; k++)
        {
            static const unsigned char corner[6] = { 0, 1, 2, 0, 2, 3 };
            hw_frame.indices[hw_num_indices++] = base + corner[k];
        }
        hw_num_verts += 4;
        hw_add_draw(HW_PIPE_PICTURE, HW_VB_STREAM, tex, hw_tex_white, consts, first, 6,
                    HW_DRAW_SCISSOR);
    }
}

static void hw_draw_world(void)
{
    const model_t *wm = cl.worldmodel;
    hw_model_t *hm;
    hw_consts_t *c;
    unsigned ci;
    int i;

    hw_num_blend = 0;
    if (!hw_in_frame || !wm || wm != hw_world || hw_level_vb < 0)
        return;
    hm = hw_find_model(wm);
    if (!hm || !hm->surfs || !hw_groups)
        return;

    hw_setup_view();
    hw_view.valid = true;
    VectorCopy(r_origin, hw_modelorg);

    hw_drawframe++;
    hw_vis_update(hm);
    hw_vis_lights(hm);

    c = hw_new_consts(&ci);
    memcpy(c->mvp, hw_viewproj, sizeof(c->mvp));
    c->eye_time[0] = r_origin[0];
    c->eye_time[1] = r_origin[1];
    c->eye_time[2] = r_origin[2];
    hw_consts_world = ci;
    hw_light_set_consts(hw_viewproj);
    hw_draw_skybox(ci);
    hw_liquids_of(wm, r_origin, hw_viewproj);
    hw_draw_groups(ci);
    hw_flush_chains(ci);
    hw_draw_world_decals(wm, hm, ci);

    if (r_drawentities.value)
        for (i = 0; i < cl_numvisedicts; i++)
        {
            entity_t *e = &cl_visedicts[i];
            if (e->model && e->model->type == mod_brush)
                hw_draw_brush_entity(e);
        }
}

/* ------------------------------------------------------------------ */
/* Entities, in world space (hw_entity.h)                               */
/* ------------------------------------------------------------------ */

/* The parts of an alias model that every pose shares, as they are drawn:
 * its triangles, and a second vertex for each one on the skin's seam
 * that a triangle of the back half uses. */
typedef struct hw_mesh_s {
    const model_t  *model;
    int             pose_verts, num_tris;   /* the model's own, to know it by */
    int             num_verts;
    unsigned short *src;       /* [num_verts]: which of the pose's it is */
    float         (*st)[2];    /* [num_verts] */
    unsigned       *indices;   /* [num_tris * 3] */
    qboolean        posed;     /* in hw_pose_vb, all of it: */
    unsigned        pose_at;   /* the poses, one after the other, */
    unsigned        st_at;     /* and st */
} hw_mesh_t;
#define HW_NORMALS 162         /* r_avertexnormals has that many */
#define HW_MESH_SLOTS 4096
static hw_mesh_t *hw_meshes[HW_MESH_SLOTS];

static void hw_mesh_free_all(void)
{
    int i;
    for (i = 0; i < HW_MESH_SLOTS; i++)
    {
        free(hw_meshes[i]);
        hw_meshes[i] = NULL;
    }
}

static hw_mesh_t *hw_mesh_make(const model_t *m, aliashdr_t *hdr)
{
    static int seam[MAXALIASVERTS_RUNTIME];
    const stvert_t    *stv = (const stvert_t *)((byte *)hdr + SW_Aliashdr(hdr)->stverts);
    const mtriangle_t *tri = (const mtriangle_t *)((byte *)hdr + SW_Aliashdr(hdr)->triangles);
    const float inv_w = 1.0f / (float)hdr->skinwidth;
    const float inv_h = 1.0f / (float)hdr->skinheight;
    hw_mesh_t *mesh;
    size_t st_at, idx_at, size;
    int i, j, n = hdr->numverts;

    if (   hdr->numverts < 1 || hdr->numverts > MAXALIASVERTS_RUNTIME
        || hdr->numtris < 1 || hdr->skinwidth < 1 || hdr->skinheight < 1)
        return NULL;
    memset(seam, 0, (size_t)hdr->numverts * sizeof(seam[0]));
    for (i = 0; i < hdr->numtris; i++)
        for (j = 0; j < 3; j++)
        {
            int v = tri[i].vertindex[j];
            if (v < 0 || v >= hdr->numverts)
                return NULL;
            if (!tri[i].facesfront && stv[v].onseam && !seam[v])
                seam[v] = n++;
        }

    st_at  = sizeof(*mesh);
    idx_at = st_at + (size_t)n * sizeof(mesh->st[0]);
    size   = idx_at + (size_t)hdr->numtris * 3 * sizeof(unsigned)
           + (size_t)n * sizeof(unsigned short);
    mesh   = (hw_mesh_t *)malloc(size);
    if (!mesh)
        return NULL;
    mesh->model      = m;
    mesh->pose_verts = hdr->numverts;
    mesh->num_tris   = hdr->numtris;
    mesh->num_verts  = n;
    mesh->posed      = false;
    mesh->st         = (float (*)[2])((char *)mesh + st_at);
    mesh->indices    = (unsigned *)((char *)mesh + idx_at);
    mesh->src        = (unsigned short *)(mesh->indices + hdr->numtris * 3);
    for (i = 0; i < hdr->numverts; i++)
    {
        const float s = ((float)stv[i].s / 65536.0f + 0.5f) * inv_w;
        const float t = ((float)stv[i].t / 65536.0f + 0.5f) * inv_h;
        mesh->src[i]   = (unsigned short)i;
        mesh->st[i][0] = s;
        mesh->st[i][1] = t;
        if (seam[i])
        {
            mesh->src[seam[i]]   = (unsigned short)i;
            mesh->st[seam[i]][0] = s + (float)(hdr->skinwidth >> 1) * inv_w;
            mesh->st[seam[i]][1] = t;
        }
    }
    for (i = 0; i < hdr->numtris; i++)
        for (j = 0; j < 3; j++)
        {
            int v = tri[i].vertindex[j];
            mesh->indices[i * 3 + j] = (unsigned)
                ((!tri[i].facesfront && stv[v].onseam) ? seam[v] : v);
        }
    return mesh;
}

/* Made for every model of the level when it loads. */
static hw_mesh_t *hw_mesh(const model_t *m, aliashdr_t *hdr)
{
    unsigned h = (unsigned)(((size_t)m >> 4) * 2654435761u) % HW_MESH_SLOTS;
    int i;
    for (i = 0; i < HW_MESH_SLOTS; i++, h = (h + 1) % HW_MESH_SLOTS)
    {
        hw_mesh_t *mesh = hw_meshes[h];
        if (mesh && mesh->model != m)
            continue;
        if (   mesh && mesh->pose_verts == hdr->numverts
            && mesh->num_tris == hdr->numtris)
            return mesh;
        free(mesh);
        hw_meshes[h] = hw_mesh_make(m, hdr);
        return hw_meshes[h];
    }
    return NULL;
}

/* What the poses of a level may take in the GPU's memory.  A model that
 * does not fit (r_polysubdiv can make one many times its size) is
 * blended on the CPU. */
#ifndef HW_POSE_MAX_BYTES
#define HW_POSE_MAX_BYTES (64u * 1024u * 1024u)
#endif

static hw_mesh_t *hw_precached_mesh(int i, aliashdr_t **hdr)
{
    model_t *m = cl.model_precache[i];
    if (m->type != mod_alias)
        return NULL;
    *hdr = (aliashdr_t *)Mod_Extradata(m);
    return *hdr ? hw_mesh(m, *hdr) : NULL;
}

/* Every pose of every model of the level, into one static buffer */
static void hw_preload_poses(void)
{
    hw_pose_t normal[256];
    unsigned char *mem;
    unsigned bytes = 0, count;
    int i, j, k, lent = -1;

    for (i = 1; i < MAX_MODELS && cl.model_precache[i]; i++)
    {
        aliashdr_t *hdr;
        hw_mesh_t *mesh = hw_precached_mesh(i, &hdr);
        double need;
        if (!mesh || mesh->posed || !hw_gpu_poses || hdr->numposes < 1)
            continue;
        need = (double)mesh->num_verts
             * ((double)hdr->numposes * sizeof(hw_pose_t) + sizeof(mesh->st[0]));
        if (bytes + need > (double)HW_POSE_MAX_BYTES)
            continue;
        mesh->posed   = true;
        mesh->pose_at = bytes;
        mesh->st_at   = bytes + (unsigned)hdr->numposes
                      * (unsigned)mesh->num_verts * (unsigned)sizeof(hw_pose_t);
        bytes        += (unsigned)need;
    }
    if (!bytes)
        return;

    /* Devices count their buffers in hw_vertex_t. */
    count = (bytes + (unsigned)sizeof(hw_vertex_t) - 1) / (unsigned)sizeof(hw_vertex_t);
    mem   = hw_dev->vb_lend ? (unsigned char *)hw_dev->vb_lend(count, &lent) : NULL;
    if (!mem)
    {
        lent = -1;
        mem  = (unsigned char *)malloc((size_t)count * sizeof(hw_vertex_t));
        if (!mem)
            return;
    }
    memset(normal, 0, sizeof(normal));
    for (i = 0; i < HW_NORMALS; i++)
        for (j = 0; j < 3; j++)
            normal[i].normal[j] = (byte)((r_avertexnormals[i][j] + 1.0f) * 127.5f + 0.5f);
    for (; i < 256; i++)
        normal[i].normal[0] = normal[i].normal[1] = normal[i].normal[2] = 128;

    for (i = 1; i < MAX_MODELS && cl.model_precache[i]; i++)
    {
        aliashdr_t *hdr;
        const hw_mesh_t *mesh = hw_precached_mesh(i, &hdr);
        const trivertx_t *pose;
        hw_pose_t *out;
        if (!mesh || !mesh->posed)
            continue;
        pose = (const trivertx_t *)((const byte *)hdr + hdr->posedata);
        out  = (hw_pose_t *)(mem + mesh->pose_at);
        for (j = 0; j < hdr->numposes; j++, pose += hdr->numverts)
            for (k = 0; k < mesh->num_verts; k++, out++)
            {
                const trivertx_t *v = &pose[mesh->src[k]];
                hw_pose_t p = normal[v->lightnormalindex];
                p.pos[0] = v->v[0];
                p.pos[1] = v->v[1];
                p.pos[2] = v->v[2];
                *out = p;
            }
        memcpy(mem + mesh->st_at, mesh->st, (size_t)mesh->num_verts * sizeof(mesh->st[0]));
    }
    if (lent >= 0)
        hw_pose_vb = hw_dev->vb_done(lent, count);
    else
    {
        hw_pose_vb = hw_dev->vb_create((const hw_vertex_t *)mem, count);
        free(mem);
    }
}

/* The light of a vertex by its normal: a colormap row in 8.8, 0 the
 * brightest (twice the texture), 32 the texture as it is; the shader
 * scales by four. */
static void hw_alias_light(byte (*light)[4], const hw_alias_t *a)
{
    int i, j;
    for (i = 0; i < HW_NORMALS; i++)
    {
        float cosine = DotProduct(r_avertexnormals[i], a->plightvec);
        int   row    = a->ambient, l;
        if (cosine < 0.0f)
            row += (int)(a->shade * cosine);
        if (row < 0)
            row = 0;
        l = (63 * 256 - row) / 128;
        l = l < 0 ? 0 : l > 255 ? 255 : l;
        for (j = 0; j < 3; j++)
        {
            const float t = (float)l * a->tint[j];
            light[i][j] = t < 255.0f ? (byte)t : 255;
        }
        light[i][3] = 255;
        if (a->mode == ALIAS_TINT)      /* (it has a light of its own) */
            memset(light[i], 255, 4);
        else if (a->mode > ALIAS_HOLEY) /* (this pipe leaves them as they are) */
            for (j = 0; j < 3; j++)
                light[i][j] = light[i][j] > 63 ? 255 : (byte)(light[i][j] * 4);
    }
}

static void hw_add_posed(int pipe, int tex0, const hw_mesh_t *mesh,
                         const hw_between_t *now, const hw_between_t *was,
                         unsigned consts, unsigned first)
{
    const unsigned before = hw_num_draws;
    hw_draw_t *d;
    int i;

    hw_add_draw(pipe, hw_pose_vb, tex0, hw_tex_white, consts, first,
                (unsigned)mesh->num_tris * 3, HW_DRAW_SCISSOR);
    if (hw_num_draws == before)
        return;
    d = &hw_draws[before];
    for (i = 0; i < 2; i++)
    {
        d->pose[i] = now->pose[i];
        d->was[i]  = was->pose[i];
    }
    d->st    = mesh->st_at;
    d->verts = (unsigned)mesh->num_verts;
}

/* Where in the poses' buffer the model's two are */
static void hw_alias_between(hw_between_t *b, const hw_alias_t *a, const hw_mesh_t *mesh)
{
    const trivertx_t *poses = (const trivertx_t *)((const byte *)a->hdr + a->hdr->posedata);
    const unsigned size = (unsigned)mesh->num_verts * (unsigned)sizeof(hw_pose_t);
    int i;
    for (i = 0; i < 2; i++)
        b->pose[i] = mesh->pose_at
                   + (unsigned)((a->pose[i] - poses) / a->hdr->numverts) * size;
    b->blend = a->blend;
    b->mesh  = mesh;
}

/* model takes the bytes of a pose to the world; the shader has them as
 * 0..1. */
static void hw_posed_place(float *out, const float (*model)[3])
{
    int i, j;
    for (i = 0; i < 4; i++)
    {
        for (j = 0; j < 3; j++)
            out[i * 4 + j] = i < 3 ? model[i][j] * 255.0f : model[i][j];
        out[i * 4 + 3] = i < 3 ? 0.0f : 1.0f;
    }
}

/* The constants of a posed draw (hw_model.vert, hw_phong.frag) */
static hw_consts_t *hw_posed_consts(const hw_alias_t *a, const float *mvp, unsigned *ci)
{
    hw_consts_t *c = hw_new_consts(ci);
    int i;
    memcpy(c->mvp, mvp, sizeof(c->mvp));
    c->eye_time[0] = a->plightvec[0];
    c->eye_time[1] = a->plightvec[1];
    c->eye_time[2] = a->plightvec[2];
    c->eye_time[3] = (float)a->ambient;
    c->params[0]   = a->shade;
    c->params[1]   = a->blend;
    if (a->phalfvec)
    {
        c->params[2] = a->phalfvec[0];
        c->params[3] = a->phalfvec[1];
        c->tone[3]   = a->phalfvec[2];
    }
    for (i = 0; i < 3; i++)
        c->color[i] = a->tint[i];
    return c;
}

/* The matrix that draws the world flattened along the light onto the
 * floor under the model */
static void hw_shadow_viewproj(float *out, const hw_alias_t *a)
{
    const float sx = -a->shadow_dir[0] / a->shadow_dir[2];
    const float sy = -a->shadow_dir[1] / a->shadow_dir[2];
    float flat[16];
    memset(flat, 0, sizeof(flat));
    flat[0]  = flat[5] = flat[15] = 1.0f;
    flat[8]  = sx;
    flat[9]  = sy;
    flat[12] = -sx * a->floor_z;
    flat[13] = -sy * a->floor_z;
    flat[14] = a->floor_z;
    hw_mat_mul(out, hw_viewproj, flat);
}

static void hw_shadow_color(hw_consts_t *c)
{
    c->color[0] = c->color[1] = c->color[2] = 0.0f;
    c->color[3] = 0.5f;
}

/* A model that is about the eye is cut off ALIAS_Z_CLIP_PLANE before it, as
 * in software: it would hide the weapon and all of the view.  It is made
 * here first then, since what is in the frame is not to be read. */
#define HW_NEAR_VERTS 8192
static hw_vertex_t hw_near[HW_NEAR_VERTS];

static float       hw_near_depth[HW_NEAR_VERTS];    /* past where it is cut */
static unsigned    hw_near_at[HW_NEAR_VERTS];       /* in the frame, if it is */

/* Are the @n vertices there to be cut, and is there room for what they give? */
static qboolean hw_near_room(unsigned n, unsigned indices)
{
    return n <= HW_NEAR_VERTS && hw_room(n + indices / 3 * 2, indices * 2);
}

/* Those of hw_near's @n that are far enough go into the frame */
static void hw_near_begin(unsigned n, float least)
{
    const float from = DotProduct(r_origin, vpn) + least;
    unsigned i;

    for (i = 0; i < n; i++)
    {
        hw_near_depth[i] = DotProduct(hw_near[i].pos, vpn) - from;
        if (hw_near_depth[i] >= 0.0f)
        {
            hw_near_at[i] = hw_num_verts;
            hw_frame.verts[hw_num_verts++] = hw_near[i];
        }
    }
}

/* One triangle of hw_near, as much of it as is far enough */
static void hw_near_triangle(unsigned a, unsigned b, unsigned c)
{
    unsigned v[3], at[4];
    unsigned n = 0, k;
    int i;

    v[0] = a;
    v[1] = b;
    v[2] = c;
    for (i = 0; i < 3; i++)
    {
        const unsigned p = v[i], q = v[i == 2 ? 0 : i + 1];
        const float d = hw_near_depth[p], e = hw_near_depth[q];

        if (d >= 0.0f)
            at[n++] = hw_near_at[p];
        if ((d >= 0.0f) != (e >= 0.0f))
        {
            const hw_vertex_t *to = &hw_near[q];
            const float f = d / (d - e);
            hw_vertex_t cut = hw_near[p];
            for (k = 0; k < 3; k++)
                cut.pos[k] += (to->pos[k] - cut.pos[k]) * f;
            for (k = 0; k < 2; k++)
                cut.st[k] += (to->st[k] - cut.st[k]) * f;
            for (k = 0; k < 2; k++)
                cut.lm[k] += (to->lm[k] - cut.lm[k]) * f;
            for (k = 0; k < 4; k++)
                cut.color[k] = (byte)(cut.color[k] + (to->color[k] - cut.color[k]) * f);
            at[n++] = hw_num_verts;
            hw_frame.verts[hw_num_verts++] = cut;
        }
    }
    for (k = 2; k < n; k++)
    {
        hw_frame.indices[hw_num_indices++] = at[0];
        hw_frame.indices[hw_num_indices++] = at[k - 1];
        hw_frame.indices[hw_num_indices++] = at[k];
    }
}

/* Blends the model into the frame's vertices, and returns the first */
static void hw_alias_vertices(hw_vertex_t *out, const hw_alias_t *a, const hw_mesh_t *mesh,
                              const float (*m)[3])
{
    static byte light[256][4];
    hw_alias_light(light, a);
    hwk_alias(out, mesh->num_verts, mesh->src,
              (const float (*)[2])mesh->st, a->pose[0], a->pose[1], a->blend,
              m, (const byte (*)[4])light);
}

void hw_render_alias(const hw_alias_t *a)
{
    const hw_mesh_t *mesh;
    hw_texref_t *r;
    hw_consts_t *c;
    float m[4][3], place[16], shadow[16], mvp[16];
    unsigned first, n, k, ci = hw_consts_world;
    hw_between_t now, was;
    qboolean posed, near_eye = false;
    int i;

    if (hw_consts_world == ~0u)
        return;
    mesh = hw_mesh(a->model, a->hdr);
    if (!mesh)
        return;
    for (i = 0; i < 3; i++)
    {
        m[0][i] = a->scale[0] * a->forward[i];
        m[1][i] = a->scale[1] * -a->right[i];
        m[2][i] = a->scale[2] * a->up[i];
        m[3][i] = a->origin[i] + a->scale_origin[0] * a->forward[i]
                               - a->scale_origin[1] * a->right[i]
                               + a->scale_origin[2] * a->up[i];
    }
    if (!a->viewmodel)
    {
        /* (its box, of which each side is 255 long before that) */
        float d = DotProduct(m[3], vpn) - DotProduct(r_origin, vpn);
        for (i = 0; i < 3; i++)
            d += qmin(255.0f * DotProduct(m[i], vpn), 0.0f);
        near_eye = d < ALIAS_Z_CLIP_PLANE
            && hw_near_room((unsigned)mesh->num_verts, (unsigned)mesh->num_tris * 3);
    }
    /* A shadow, the model and its motion */
    posed = !near_eye && mesh->posed && !a->mode && hw_pose_vb >= 0 && hw_num_consts + 3 <= HW_MAX_CONSTS;
    n = (unsigned)mesh->num_tris * 3;
    if (!hw_room(posed ? 0 : (unsigned)mesh->num_verts, n))
        return;
    r = a->mode || a->stone ? hw_over_texture(a)
        : hw_skin_texture(a->skin, a->hdr->skinwidth, a->hdr->skinheight, a->colormap);
    if (!r || r->tex < 0)
        return;

    /* The weapon is drawn a third of its size a third as far away: the
     * same picture, and in front of the wall it would reach into. */
    if (a->viewmodel)
        for (i = 0; i < 3; i++)
        {
            m[0][i] /= 3.0f;
            m[1][i] /= 3.0f;
            m[2][i] /= 3.0f;
            m[3][i]  = r_origin[i] + (m[3][i] - r_origin[i]) / 3.0f;
        }

    first = hw_num_indices;
    if (posed)
    {
        memcpy(&hw_frame.indices[first], mesh->indices, n * sizeof(unsigned));
        hw_posed_place(place, (const float (*)[3])m);
        hw_alias_between(&now, a, mesh);
        was = now;
    }
    else if (near_eye)
    {
        hw_alias_vertices(hw_near, a, mesh, (const float (*)[3])m);
        hw_near_begin((unsigned)mesh->num_verts, ALIAS_Z_CLIP_PLANE);
        for (k = 0; k < n; k += 3)
            hw_near_triangle(mesh->indices[k], mesh->indices[k + 1], mesh->indices[k + 2]);
        n = hw_num_indices - first;
        hw_num_indices = first;
        if (!n)
            return;
    }
    else
    {
        const unsigned base = hw_num_verts;
        unsigned *idx = &hw_frame.indices[first];
        hw_alias_vertices(&hw_frame.verts[base], a, mesh, (const float (*)[3])m);
        hw_num_verts += (unsigned)mesh->num_verts;
        for (k = 0; k < n; k++)
            idx[k] = mesh->indices[k] + base;
    }
    hw_num_indices += n;

    /* The shadow is the same vertices through another matrix.  It goes
     * first: what stands on the floor covers it. */
    if (a->shadow && hw_num_consts < HW_MAX_CONSTS)
    {
        unsigned si;
        hw_shadow_viewproj(shadow, a);
        if (posed)
        {
            hw_mat_mul(mvp, shadow, place);
            hw_shadow_color(hw_posed_consts(a, mvp, &si));
            hw_add_posed(HW_PIPE_MODEL_SHADOW, hw_tex_white, mesh, &now, &now, si, first);
        }
        else
        {
            c = hw_new_consts(&si);
            memcpy(c->mvp, shadow, sizeof(c->mvp));
            hw_shadow_color(c);
            hw_add_draw(HW_PIPE_SHADOW, HW_VB_STREAM, hw_tex_white, hw_tex_white,
                        si, first, n, HW_DRAW_SCISSOR);
        }
    }

    if (posed)
    {
        hw_mat_mul(mvp, hw_viewproj, place);
        hw_posed_consts(a, mvp, &ci);
    }
    else
        memcpy(mvp, hw_viewproj, sizeof(mvp));
    if (hw_reproject_ok)
    {
        float model[16];
        for (i = 0; i < 3; i++)
        {
            model[0 * 4 + i] = a->forward[i];
            model[1 * 4 + i] = -a->right[i];
            model[2 * 4 + i] = a->up[i];
            model[3 * 4 + i] = a->origin[i];
        }
        model[3]  = model[7] = model[11] = 0.0f;
        model[15] = 1.0f;
        hw_draw_motion = hw_motion_consts(a->viewmodel ? -1 : a->motion_id, model, mvp,
                                          posed ? place : NULL, a->viewmodel,
                                          posed ? &was : NULL);
    }
    if (posed)
        hw_add_posed(a->phong ? HW_PIPE_MODEL_PHONG : HW_PIPE_MODEL, r->tex, mesh, &now, &was, ci, first);
    else
        hw_add_draw(a->mode > ALIAS_HOLEY ? HW_PIPE_OVER : HW_PIPE_ALIAS,
                    HW_VB_STREAM, r->tex, hw_tex_white, ci, first, n,
                    HW_DRAW_SCISSOR | (a->mode > ALIAS_HOLEY ? HW_DRAW_THROUGH : 0));
    hw_draw_motion = HW_NO_MOTION;
}

/* Two triangles over the last four vertices */
static void hw_quad_indices(unsigned base)
{
    unsigned *idx = &hw_frame.indices[hw_num_indices];
    idx[0] = base; idx[1] = base + 1; idx[2] = base + 2;
    idx[3] = base; idx[4] = base + 2; idx[5] = base + 3;
    hw_num_indices += 6;
}

/* Colours that are added: how much of one there is becomes its alpha */
static hw_texref_t *hw_glow_texture(const byte *data, int w, int h)
{
    static const byte glow = 0;
    hw_texref_t *r = hw_texref_find(data, &glow, true);
    const byte *rgba, *own;
    unsigned pal[256];
    int i;
    if (!r || (r->tex >= 0 && r->w == w && r->h == h))
        return r;
    own = HL_Own(data, &rgba);
    for (i = 0; i < 256; i++)
    {
        const unsigned char *c = own ? rgba + i * 4
                                     : (const unsigned char *)&hw_rgba_pal[i];
        unsigned char *o = (unsigned char *)&pal[i];
        int most = c[0] > c[1] ? c[0] : c[1];
        if (c[2] > most)
            most = c[2];
        if (!most)
            most = 1;
        o[0] = (unsigned char)(c[0] * 255 / most);
        o[1] = (unsigned char)(c[1] * 255 / most);
        o[2] = (unsigned char)(c[2] * 255 / most);
        o[3] = (unsigned char)(own ? most * c[3] / 255 : most);
    }
    if (r->tex >= 0)
        hw_dev->tex_destroy(r->tex);
    r->tex   = hw_tex_from_indexed(own ? own : data, w, h, pal, own ? -1 : 255, false);
    r->w     = w;
    r->h     = h;
    r->level = 1;
    return r;
}

/* What is drawn has in each vertex's lm where that was in the picture:
 * one for all that do so in this view */
static unsigned hw_motion_by_vertex(void)
{
    static unsigned view, own;

    if (view != hw_view_count)
    {
        hw_motion_new(hw_viewproj, NULL, NULL, false, &own)->params[2] = 1.0f;
        view = hw_view_count;
    }
    return own;
}

void hw_render_studio(const studiomesh_t *mesh, const entity_t *e)
{
    const qboolean over  = e->look->rendermode != HL_RENDER_NORMAL
                        && e->look->rendermode != HL_RENDER_ALPHA;
    const qboolean adds  = over && e->look->rendermode == HL_RENDER_ADD;
    const qboolean mine  = e == &cl.viewent;
    hw_texref_t *r;
    unsigned first = hw_num_indices, base = hw_num_verts, num = 0;
    const float least = ALIAS_Z_CLIP_PLANE;
    const float eye = DotProduct(r_origin, vpn);
    float nearest = least, farthest = -1e9f, then[16];
    const qboolean moves = mesh->moves && hw_reproject_ok
                        && hw_num_consts < HW_MAX_CONSTS;
    hw_vertex_t *out;
    unsigned *idx;
    int i, k;

    if (hw_consts_world == ~0u
        || !hw_room((unsigned)mesh->numverts, (unsigned)mesh->numindices))
        return;
    r = adds ? hw_glow_texture(mesh->skin, mesh->width, mesh->height)
        : hw_sprite_texture(mesh->skin, mesh->width, mesh->height,
                            (mesh->flags & STUDIO_MASKED) ? 255 : -1);
    if (!r || r->tex < 0)
        return;
    for (i = 0; i < mesh->numverts; i++)
    {
        const float d = DotProduct(mesh->verts[i].pos, vpn) - eye;

        nearest  = qmin(nearest, d);
        farthest = qmax(farthest, d);
    }
    if (!mine && farthest < least)
        return;         /* all of it is behind the view */
    if (mine || !hw_near_room((unsigned)mesh->numverts, (unsigned)mesh->numindices))
        nearest = least;
    out = nearest < least ? hw_near : &hw_frame.verts[base];
    if (moves)
        hw_prev_jittered(then);
    for (i = 0; i < mesh->numverts; i++)
    {
        const studiovert_t *v = &mesh->verts[i];
        vec3_t pos;
        byte color[4];
        int  l = (63 * 256 - v->light) / 128;

        l = l < 0 ? 0 : l > 255 ? 255 : l;
        if (over)
            l = adds || l * 4 > 255 ? 255 : l * 4;	/* (the solid pipe does) */
        for (k = 0; k < 3; k++)
        {
            const float t = adds ? l : l * r_studiotint[k];
            color[k] = t < 255.0f ? (byte)t : 255;
        }
        color[3] = over ? (byte)e->look->alpha : 255;
        VectorCopy(v->pos, pos);
        if (mine)       /* (see hw_render_alias) */
        {
            pos[0] = r_origin[0] + (pos[0] - r_origin[0]) / 3.0f;
            pos[1] = r_origin[1] + (pos[1] - r_origin[1]) / 3.0f;
            pos[2] = r_origin[2] + (pos[2] - r_origin[2]) / 3.0f;
        }
        hwk_vertex(&out[i],
                   hwk_set(pos[0], pos[1], pos[2]),
                   (v->s + 0.5f) / (float)mesh->width,
                   (v->t + 0.5f) / (float)mesh->height, color);
        if (moves)      /* (its lightmap is a white one: there is room) */
        {
            const float *m = v->was[0] * then[3] + v->was[1] * then[7]
                           + v->was[2] * then[11] + then[15] > 1.0f ? then : hw_viewproj;
            const float *p = m == then ? v->was : pos;
            const float w  = p[0] * m[3] + p[1] * m[7] + p[2] * m[11] + m[15];

            for (k = 0; k < 2 && w > 0.01f; k++)
                out[i].lm[k] = (p[0] * m[k] + p[1] * m[4 + k] + p[2] * m[8 + k]
                                + m[12 + k]) / w;
        }
    }
    if (nearest < least)
        hw_near_begin((unsigned)mesh->numverts, least);
    idx = &hw_frame.indices[first];
    for (i = 0; i + 2 < mesh->numindices; i += 3)
    {
        const int *t = &mesh->indices[i];
        if (adds)       /* (that pipe shows what faces away as well) */
        {
            const float *p = mesh->verts[t[0]].pos;
            vec3_t a, b, n, d;
            VectorSubtract(mesh->verts[t[1]].pos, p, a);
            VectorSubtract(mesh->verts[t[2]].pos, p, b);
            VectorSubtract(p, r_origin, d);
            CrossProduct(a, b, n);
            if (DotProduct(n, d) <= 0)
                continue;
        }
        if (nearest < least)
        {
            hw_near_triangle((unsigned)t[0], (unsigned)t[1], (unsigned)t[2]);
            continue;
        }
        for (k = 0; k < 3; k++)
            idx[num++] = base + (unsigned)t[k];
    }
    if (nearest < least)
        num = hw_num_indices - first;
    else if (num)
    {
        hw_num_verts   += (unsigned)mesh->numverts;
        hw_num_indices += num;
    }
    if (!num)
        return;
    if (moves)
        hw_draw_motion = hw_motion_by_vertex();
    hw_add_draw(adds ? HW_PIPE_ADD : over ? HW_PIPE_OVER : HW_PIPE_ALIAS, HW_VB_STREAM,
                r->tex, hw_tex_white, hw_consts_world, first, num,
                HW_DRAW_SCISSOR | (over ? HW_DRAW_CUT | HW_DRAW_THROUGH
                                   : (mesh->flags & STUDIO_MASKED) ? HW_DRAW_CUT : 0));
    hw_draw_motion = HW_NO_MOTION;
}

void hw_render_sprite(const float (*corner)[5], mspriteframe_t *frame)
{
    const int over = r_spritelook.mode;
    const qboolean adds = over == SPRITE_ADD || over == SPRITE_COVER_ADD;
    const spritedesc_t *s = &r_spritedesc;
    float model[16];
    byte white[4];
    hw_texref_t *r;
    unsigned first = hw_num_indices;
    int i;

    if (hw_consts_world == ~0u || !hw_room(4, 6))
        return;
    memset(white, 255, sizeof(white));
    if (over)
    {
        memcpy(white, r_spritelook.color, 3);
        white[3] = (byte)r_spritelook.alpha;
    }
    r = adds
        ? hw_glow_texture((const byte *)&frame->rdata[0], frame->width, frame->height)
        : hw_sprite_texture((const byte *)&frame->rdata[0], frame->width,
                            frame->height, 255);
    if (!r || r->tex < 0)
        return;
    for (i = 0; i < 4; i++)
        hwk_vertex(&hw_frame.verts[hw_num_verts + (unsigned)i],
                   hwk_set(corner[i][0], corner[i][1], corner[i][2]),
                   corner[i][3] / (float)frame->width,
                   corner[i][4] / (float)frame->height, white);
    hw_quad_indices(hw_num_verts);
    hw_num_verts += 4;
    if (s->motion_id && hw_reproject_ok)
    {
        memset(model, 0, sizeof(model));
        memcpy(&model[0], s->vright, sizeof(vec3_t));
        memcpy(&model[4], s->vup, sizeof(vec3_t));
        memcpy(&model[8], s->vpn, sizeof(vec3_t));
        memcpy(&model[12], s->origin, sizeof(vec3_t));
        model[15]      = 1.0f;
        hw_draw_motion = hw_motion_consts(s->motion_id, model, hw_viewproj, NULL, false, NULL);
    }
    hw_add_draw(adds ? HW_PIPE_ADD : over ? HW_PIPE_SHADOW : HW_PIPE_SPRITE,
                HW_VB_STREAM, r->tex, hw_tex_white, hw_consts_world, first, 6,
                HW_DRAW_SCISSOR | HW_DRAW_CUT | (over ? HW_DRAW_THROUGH : 0));
    hw_draw_motion = HW_NO_MOTION;
}

#ifndef HW_INSTANCES
#define HW_INSTANCES 1       /* 0: particles are the CPU's, for comparison */
#endif
/* Everything about a particle but where it is and its colour is the
 * vertex shader's.  They go where the frame's vertices do, two to one,
 * behind the corners. */
static void hw_particle_instances(const particle_t *p, float unit, float tall)
{
    static const float corners[4][2] = { { 0, 0 }, { 1, 0 }, { 1, 1 }, { 0, 1 } };
    const unsigned before = hw_num_draws, first = hw_num_indices;
    const unsigned at = hw_num_verts * (unsigned)sizeof(hw_vertex_t);
    hw_particle_t *out;
    hw_consts_t *c;
    unsigned ci, n = 0, room, count;
    float across = 0.0f, down = 0.0f;
    const particle_t *head = p;
    int i;

    if (!p || !hw_room(2, 6) || hw_num_consts >= HW_MAX_CONSTS)
        return;
    /* twice as many with those of the last frame, a multiple of two */
    room = (HW_MAX_VERTS - hw_num_verts - 1) / 2 * 2;
    memcpy(&hw_frame.verts[hw_num_verts], corners, sizeof(corners));
    out  = (hw_particle_t *)&hw_frame.verts[hw_num_verts + 1];
    for (; p && n < room; p = p->next, n++, out++)
    {
        memcpy(out->pos, p->org, sizeof(out->pos));
        memcpy(out->color, &hw_rgba_pal[(int)p->color & 255], sizeof(out->color));
    }

    for (i = 0; i < 3; i++)
    {
        across += hw_viewproj[i * 4 + 0] * vright[i];
        down   -= hw_viewproj[i * 4 + 1] * vup[i];
    }
    c = hw_new_consts(&ci);
    memcpy(c->mvp, hw_viewproj, sizeof(c->mvp));
    c->params[0] = across * unit;
    c->params[1] = down * unit * tall;

    count = (n + 1) / 2;
    if (hw_reproject_ok && hw_num_consts < HW_MAX_CONSTS)
    {
        /* And where they were in the last view, for the motion pass */
        unsigned k;
        out = (hw_particle_t *)&hw_frame.verts[hw_num_verts + 1 + count];
        for (p = head, k = 0; k < n; p = p->next, k++, out++)
        {
            out->pos[0] = p->org[0] - p->vel[0] * r_particle_step;
            out->pos[1] = p->org[1] - p->vel[1] * r_particle_step;
            out->pos[2] = p->org[2] - p->vel[2] * r_particle_step;
        }
        count *= 2;
        c = hw_motion_new(hw_viewproj, NULL, NULL, false, &hw_draw_motion);
        c->params[2] = across * unit;
        c->tone[2]   = down * unit * tall;
    }

    hw_quad_indices(0);
    hw_add_draw(HW_PIPE_PARTICLE, HW_VB_STREAM, hw_tex_white, hw_tex_white,
                ci, first, 6, HW_DRAW_SCISSOR);
    if (hw_num_draws != before)
    {
        hw_draw_t *d = &hw_draws[before];
        d->st        = at;
        d->pose[0]   = at + (unsigned)sizeof(hw_vertex_t);
        d->verts     = 4;
        d->instances = n;
        d->was[0]    = d->pose[0] + (n + 1) / 2 * (unsigned)sizeof(hw_vertex_t);
    }
    hw_draw_motion = HW_NO_MOTION;
    hw_num_verts  += 1 + count;
}

/* Where the corners of a particle were in the last view: that is for one
 * that hides most of what is behind it */
static void hw_particle_was(hw_vertex_t *v, const particle_t *p, const float *then)
{
    const qboolean goes = R_TINT_HIDES((int)p->color);
    int i, k;

    for (i = 0; i < 4 && goes; i++, v++)
    {
        const float x = v->pos[0] - p->vel[0] * r_particle_step;
        const float y = v->pos[1] - p->vel[1] * r_particle_step;
        const float z = v->pos[2] - p->vel[2] * r_particle_step;
        const float w = x * then[3] + y * then[7] + z * then[11] + then[15];

        if (w < 1.0f)
            break;
        for (k = 0; k < 2; k++)
            v->lm[k] = (x * then[k] + y * then[4 + k] + z * then[8 + k] + then[12 + k]) / w;
    }
    if (i < 4)
        for (v -= i, i = 0; i < 4; i++, v++)
            v->lm[0] = 1e9f;
}

static void hw_dispatch_particles(struct particle_s *head)
{
    static byte tints[256][4];
    static int k;
    const particle_t *p;
    const unsigned first = hw_num_indices;
    /* (Hexen II's that light comes through: they are the last) */
    const qboolean over = head && head->color >= 256;
    /* The software size: 256/z pixels at 320 wide, from one to four of
     * those pixels.  Held to the sides of a square in the world. */
    const float width = (float)r_refdef.vrect.width / 320.0f;
    const float unit  = (width < 1.0f ? 1.0f : width) / xscale;
    const float tall  = xscale / yscale;
    const hwk_f4 across = hwk_set(vright[0], vright[1], vright[2]);
    const hwk_f4 down   = hwk_set(-vup[0] * tall, -vup[1] * tall, -vup[2] * tall);

    const qboolean moves = over && hw_reproject_ok && hw_num_consts < HW_MAX_CONSTS;
    float then[16];

    if (hw_consts_world == ~0u)
        return;
    if (moves)
        hw_prev_jittered(then);
    if (hw_gpu_particles && HW_INSTANCES && !over)
    {
        hw_particle_instances(head, unit, tall);
        return;
    }
    if (over)
        for (; k < 256; k++)
        {
            float rgb[3];
            const float through = R_TintColor(k, rgb);
            tints[k][0] = (byte)(rgb[0] * 255.0f);
            tints[k][1] = (byte)(rgb[1] * 255.0f);
            tints[k][2] = (byte)(rgb[2] * 255.0f);
            tints[k][3] = (byte)((1.0f - through) * 255.0f);
        }
    for (p = head; p; p = p->next)
    {
        const float z = (p->org[0] - r_origin[0]) * vpn[0]
                      + (p->org[1] - r_origin[1]) * vpn[1]
                      + (p->org[2] - r_origin[2]) * vpn[2];
        if (z < PARTICLE_Z_CLIP)
            continue;
        if (!hw_room(4, 6))
            break;
        hwk_particle(&hw_frame.verts[hw_num_verts], p->org, across, down,
                     (z < 64.0f ? z * 4.0f : z < 256.0f ? 256.0f : z) * unit,
                     over ? tints[(int)p->color & 255]
                          : (const byte *)&hw_rgba_pal[(int)p->color & 255]);
        if (moves)
            hw_particle_was(&hw_frame.verts[hw_num_verts], p, then);
        hw_quad_indices(hw_num_verts);
        hw_num_verts += 4;
    }
    if (moves)
        hw_draw_motion = hw_motion_by_vertex();
    hw_add_draw(over ? HW_PIPE_SHADOW : HW_PIPE_SPRITE, HW_VB_STREAM, hw_tex_white, hw_tex_white,
                hw_consts_world, first, hw_num_indices - first,
                HW_DRAW_SCISSOR | (over ? HW_DRAW_THROUGH : 0));
    hw_draw_motion = HW_NO_MOTION;
}

static void hw_notify_invalidate(const void *data, int size)
{
    int i;
    const char *lo = (const char *)data;
    if (size <= 0)
        return;
    for (i = 0; i < HW_TEXREF_SIZE; i++)
    {
        hw_texref_t *r = &hw_texrefs[i];
        const char *k = (const char *)r->key;
        if (!r->used || k < lo || k >= lo + size)
            continue;
        /* Keep the slot so probing still works; the texture is remade
         * when the key is seen again with other dimensions, and the
         * dimensions are cleared to force that. */
        r->w = r->h = -1;
    }
}

/* ------------------------------------------------------------------ */
/* 2D                                                                  */
/* ------------------------------------------------------------------ */

static qboolean hw_2d_begin(void)
{
    hw_consts_t *c;
    if (!hw_in_frame)
        return false;
    if (hw_consts_2d != ~0u)
        return true;
    c = hw_new_consts(&hw_consts_2d);
    c->mvp[0]  = 2.0f / (float)vid.width;
    c->mvp[5]  = (hw_dev->y_up ? -2.0f : 2.0f) / (float)vid.height;
    c->mvp[10] = 1.0f;
    c->mvp[12] = -1.0f;
    c->mvp[13] = hw_dev->y_up ? 1.0f : -1.0f;
    c->mvp[15] = 1.0f;
    return true;
}

static void hw_quad_with(int tex, float x, float y, float w, float h,
                         float s0, float t0, float s1, float t1, unsigned rgba,
                         int pipe)
{
    hw_vertex_t *out;
    unsigned *idx, base;
    int k;

    if (tex < 0 || !hw_2d_begin() || !hw_room(4, 6))
        return;
    base = hw_num_verts;
    out  = &hw_frame.verts[base];
    for (k = 0; k < 4; k++, out++)
    {
        int right = (k == 1 || k == 2), bottom = (k >= 2);
        out->pos[0] = x + (right ? w : 0.0f);
        out->pos[1] = y + (bottom ? h : 0.0f);
        out->pos[2] = 0.0f;
        out->st[0]  = right ? s1 : s0;
        out->st[1]  = bottom ? t1 : t0;
        out->lm[0]  = out->lm[1] = 0.0f;
        memcpy(out->color, &rgba, 4);
    }
    hw_num_verts += 4;
    idx = &hw_frame.indices[hw_num_indices];
    idx[0] = base;     idx[1] = base + 1; idx[2] = base + 2;
    idx[3] = base;     idx[4] = base + 2; idx[5] = base + 3;
    /* (a tint of the whole view is not a thing that is in front of it) */
    if (tex != hw_tex_white || ((const unsigned char *)&rgba)[3] == 255)
        hw_draw_motion = HW_STAYS;
    hw_add_draw(pipe, HW_VB_STREAM, tex, hw_tex_white, hw_consts_2d,
                hw_num_indices, 6, 0);
    hw_draw_motion  = HW_NO_MOTION;
    hw_num_indices += 6;
}

static void hw_quad(int tex, float x, float y, float w, float h,
                    float s0, float t0, float s1, float t1, unsigned rgba)
{
    hw_quad_with(tex, x, y, w, h, s0, t0, s1, t1, rgba, HW_PIPE_2D);
}

/* The view under water, as D_WarpScreen ripples it: a wave of 3 pixels
 * across by the row and one down by the column, 128 to a cycle, and the
 * view squeezed by their reach so that nothing beyond it comes in.  Those
 * are pixels of a view 320 across, and grow with it, and the wave moves
 * with every frame.  The view is drawn over itself as a grid, 16 cells to
 * a cycle. */
#define HW_RIPPLE_CELL  8.0f
#define HW_RIPPLE_MAX   160   /* cells a side */
static void hw_dispatch_warp(void)
{
    static float across[HW_RIPPLE_MAX + 1], down[HW_RIPPLE_MAX + 1];
    const float vx = (float)r_refdef.vrect.x, vy = (float)r_refdef.vrect.y;
    const float vw = (float)r_refdef.vrect.width, vh = (float)r_refdef.vrect.height;
    const float unit  = vw > 320.0f ? vw / 320.0f : 1.0f;
    const float cell  = HW_RIPPLE_CELL * unit;
    const float reach = 6.0f * unit;
    const float phase = (float)fmod(cl.time * 20.0, 128.0);
    const int   cols  = (int)ceil(vw / cell), rows = (int)ceil(vh / cell);
    const unsigned rgba = 0xffffffffu;
    unsigned base, *idx, ci;
    hw_vertex_t *out;
    hw_consts_t *c;
    int i, x, y;

    if (   !hw_ripples() || !hw_2d_begin() || hw_num_consts >= HW_MAX_CONSTS
        || cols < 1 || rows < 1 || cols > HW_RIPPLE_MAX || rows > HW_RIPPLE_MAX
        || !hw_room((unsigned)((cols + 1) * (rows + 1)), (unsigned)(cols * rows * 6)))
        return;
    for (i = 0; i <= rows; i++)
        across[i] = reach * 0.5f
                  * (1.0f + (float)sin((phase + (float)i * HW_RIPPLE_CELL) * (M_PI / 64.0)));
    for (i = 0; i <= cols; i++)
        down[i]   = reach * 0.5f
                  * (1.0f + (float)sin((phase + (float)i * HW_RIPPLE_CELL) * (M_PI / 64.0)));

    base = hw_num_verts;
    out  = &hw_frame.verts[base];
    for (y = 0; y <= rows; y++)
        for (x = 0; x <= cols; x++, out++)
        {
            const float px = (float)x * cell, py = (float)y * cell;
            const float s  = (vx + (px + across[y]) * vw / (vw + reach)) / (float)hw_picture_w;
            const float t  = (vy + (py + down[x]) * vh / (vh + reach)) / (float)hw_picture_h;
            out->pos[0] = vx + px;
            out->pos[1] = vy + py;
            out->pos[2] = 0.0f;
            out->st[0]  = s;
            out->st[1]  = hw_can_grab > 0 ? t : 1.0f - t;
            out->lm[0]  = out->lm[1] = 0.0f;
            memcpy(out->color, &rgba, 4);
        }
    hw_num_verts += (unsigned)((cols + 1) * (rows + 1));
    idx = &hw_frame.indices[hw_num_indices];
    for (y = 0; y < rows; y++)
        for (x = 0; x < cols; x++, idx += 6)
        {
            const unsigned at = base + (unsigned)(y * (cols + 1) + x);
            idx[0] = at;     idx[1] = at + 1; idx[2] = at + (unsigned)cols + 2;
            idx[3] = at;     idx[4] = at + (unsigned)cols + 2;
            idx[5] = at + (unsigned)cols + 1;
        }

    /* What is in the picture has its gamma already */
    c = hw_new_consts(&ci);
    memcpy(c->mvp, HW_CONSTS(hw_consts_2d)->mvp, sizeof(c->mvp));
    c->tone[0] = c->tone[1] = 1.0f;
    c->tone[2] = 0.0f;
    hw_add_draw(HW_PIPE_PICTURE, HW_VB_STREAM, hw_tex_picture, hw_tex_white, ci,
                hw_num_indices, (unsigned)(cols * rows * 6), HW_DRAW_SCISSOR | HW_DRAW_GRAB);
    hw_num_indices += (unsigned)(cols * rows * 6);
}

static int hw_pic_texture(const qpic_t *pic)
{
    if (!pic || !hw_in_frame)
        return -1;
    return hw_pic_make(pic);
}

static void hw_queue_pic_scaled(int x, int y, const qpic_t *pic, int scale)
{
    hw_quad(hw_pic_texture(pic), (float)x, (float)y,
            (float)(pic->width * scale), (float)(pic->height * scale),
            0.0f, 0.0f, 1.0f, 1.0f, 0xffffffffu);
}

static void hw_queue_pic(int x, int y, const qpic_t *pic)
{
    hw_queue_pic_scaled(x, y, pic, 1);
}

static void hw_queue_char(int x, int y, int num, int scale)
{
    float s = (float)(num & 15) / 16.0f;
    float t = (float)((num >> 4) & 15) / 16.0f;
    hw_quad(hw_tex_chars, (float)x, (float)y, (float)(8 * scale), (float)(8 * scale),
            s, t, s + 1.0f / 16.0f, t + 1.0f / 16.0f, 0xffffffffu);
}

static void hw_queue_console_background(int lines, const qpic_t *pic)
{
    float t0 = 1.0f - (float)lines / (float)vid.height;
    hw_quad(hw_pic_texture(pic), 0.0f, 0.0f, (float)vid.width, (float)lines,
            0.0f, t0, 1.0f, 1.0f, 0xffffffffu);
}

static void hw_queue_pic_translate_scaled(int x, int y, const qpic_t *pic,
                                          const byte *translation, int scale)
{
    unsigned *px;
    int i, n;

    if (!pic || !hw_in_frame)
        return;
    n  = pic->width * pic->height;
    px = hw_scratch_get(n);
    if (!px)
        return;
    if (hw_tex_translate < 0 || hw_translate_w != pic->width
        || hw_translate_h != pic->height)
    {
        if (hw_tex_translate >= 0)
            hw_dev->tex_destroy(hw_tex_translate);
        hw_tex_translate = hw_dev->tex_create(pic->width, pic->height, 1, 0);
        hw_translate_w   = pic->width;
        hw_translate_h   = pic->height;
    }
    if (hw_tex_translate < 0)
        return;
    for (i = 0; i < n; i++)
        px[i] = pic->data[i] == 255 ? 0 : hw_rgba_pal[translation[pic->data[i]]];
    hw_dev->tex_upload(hw_tex_translate, 0, 0, 0, pic->width, pic->height,
                       (const unsigned char *)px, pic->width * 4);
    hw_quad(hw_tex_translate, (float)x, (float)y, (float)(pic->width * scale),
            (float)(pic->height * scale), 0.0f, 0.0f, 1.0f, 1.0f, 0xffffffffu);
}

static void hw_queue_fill(int x, int y, int w, int h, int c)
{
    hw_quad(hw_tex_white, (float)x, (float)y, (float)w, (float)h,
            0.5f, 0.5f, 0.5f, 0.5f, hw_rgba_pal[c & 255]);
}

static void hw_queue_fade_screen(void)
{
    unsigned rgba = 0;
    ((unsigned char *)&rgba)[3] = 192;
    hw_quad(hw_tex_white, 0.0f, 0.0f, (float)vid.width, (float)vid.height,
            0.5f, 0.5f, 0.5f, 0.5f, rgba);
}

static void hw_queue_tile_clear(int x, int y, int w, int h, const qpic_t *tile)
{
    if (!tile || tile->width <= 0 || tile->height <= 0)
        return;
    hw_quad(hw_pic_texture(tile), (float)x, (float)y, (float)w, (float)h,
            (float)x / (float)tile->width, (float)y / (float)tile->height,
            (float)(x + w) / (float)tile->width,
            (float)(y + h) / (float)tile->height, 0xffffffffu);
}

/* Light is added to what is there */
static void hw_queue_part(int x, int y, const qpic_t *pic, int s, int t,
                          int w, int h, int scale, const byte *tint)
{
    const float dx = pic ? 1.0f / (float)pic->width : 1.0f;
    const float dy = pic ? 1.0f / (float)pic->height : 1.0f;
    unsigned rgba = 0xffffffffu;

    if (!hw_in_frame)
        return;
    if (tint)
    {
        unsigned char *c = (unsigned char *)&rgba;
        int i, most = 1;
        for (i = 0; i < 3; i++)
            if (tint[i] > most)
                most = tint[i];
        for (i = 0; i < 3; i++)
            c[i] = (unsigned char)(tint[i] * 255 / most);
        c[3] = (unsigned char)most;
    }
    hw_quad_with(pic ? hw_part_make(pic, tint != NULL) : hw_tex_white, (float)x, (float)y,
                 (float)(w * scale), (float)(h * scale), (float)s * dx, (float)t * dy,
                 (float)(s + w) * dx, (float)(t + h) * dy, rgba,
                 tint ? HW_PIPE_2D_ADD : HW_PIPE_2D);
}

/* The palette shifts (damage, pickups, liquids, powerups) as blends
 * over the finished frame, in the order V_UpdatePalette applies them. */
static void hw_queue_cshifts(void)
{
    int i;
    for (i = 0; i < NUM_CSHIFTS; i++)
    {
        unsigned rgba = 0;
        unsigned char *c = (unsigned char *)&rgba;
        int pct = cl.cshifts[i].percent;
        if (pct <= 0)
            continue;
        if (pct > 255)
            pct = 255;
        c[0] = (unsigned char)cl.cshifts[i].destcolor[0];
        c[1] = (unsigned char)cl.cshifts[i].destcolor[1];
        c[2] = (unsigned char)cl.cshifts[i].destcolor[2];
        c[3] = (unsigned char)pct;
        hw_quad(hw_tex_white, 0.0f, 0.0f, (float)vid.width, (float)vid.height,
                0.5f, 0.5f, 0.5f, 0.5f, rgba);
    }
}

/* ------------------------------------------------------------------ */
/* Backend entry points                                                */
/* ------------------------------------------------------------------ */

qboolean g_rhi_hw_raster;

static qboolean hw_init(const hw_device_t *dev)
{
    if (!dev->init || !dev->init())
        return false;
    hw_dev          = dev;
    g_rhi_hw_raster = true;
    hw_gen          = 0;
    hw_in_frame     = false;
    memset(&hw_view, 0, sizeof(hw_view));
    return true;
}

static void hw_shutdown(void)
{
    if (!hw_dev)
        return;
    hw_level_free();
    hw_free_textures(false);
    free(hw_scratch);
    hw_scratch      = NULL;
    hw_scratch_size = 0;
    hw_dev->shutdown();
    hw_render_context_lost();
    hw_dev          = NULL;
    g_rhi_hw_raster = false;
}

void hw_sharpness(float bias)
{
    hw_view.sharper = bias > -0.75f ? 0 : bias > -1.25f ? 1 : bias > -1.75f ? 2 : 3;
    hw_view.sharp   = (float)pow(2.0, HW_SHARP_BIAS(hw_view.sharper));
}

unsigned hw_first_over(const hw_draw_t *draws, unsigned num_draws)
{
    while (num_draws && (draws[num_draws - 1].pipe == HW_PIPE_2D
                         || draws[num_draws - 1].pipe == HW_PIPE_2D_ADD))
        num_draws--;
    return num_draws;
}

void hw_jitter_cycle(const struct retro_hw_upscaler_request *rq, int w, int h)
{
    const double more = w > 0 && h > 0
        ? (double)rq->output_width * rq->output_height / ((double)w * h) : 1.0;

    /* (what makers of upscalers ask for: eight for each) */
    hw_jitter_places = more <= 2.0 ? 16 : more >= 9.0 ? 72 : (unsigned)(8.0 * more + 0.5);
}

void hw_jitter_next(void)
{
    /* Halton (2, 3) */
    unsigned i = hw_jitter_index++ % hw_jitter_places + 1, n;
    float f = 0.5f, x = 0.0f, y = 0.0f;
    for (n = i; n; n >>= 1, f *= 0.5f)
        if (n & 1)
            x += f;
    for (n = i, f = 1.0f / 3.0f; n; n /= 3, f /= 3.0f)
        y += f * (float)(n % 3);
    hw_view.jitter[0] = x - 0.5f;
    hw_view.jitter[1] = y - 0.5f;
}

static void hw_begin_frame(void)
{
    hw_in_frame      = false;
    hw_num_draws     = hw_num_verts = hw_num_indices = hw_num_consts = 0;
    hw_turb_of       = ~0u;
    hw_num_blend     = 0;
    hw_consts_2d     = ~0u;
    hw_consts_world  = ~0u;
    hw_draw_motion   = HW_NO_MOTION;
    hw_view.valid    = false;
    hw_view.jitter[0] = hw_view.jitter[1] = 0.0f;
    hw_scissor[0] = hw_scissor[1] = 0;
    hw_scissor[2] = (int)vid.width;
    hw_scissor[3] = (int)vid.height;

    if (!hw_dev)
        return;
    if (!hw_dev->generation())
        return;
    hw_rt_w           = (int)vid.width;
    hw_rt_h           = (int)vid.height;
    hw_upscale_active = false;
    hw_level_filter   = (dither_filter.value == 1.0f ? HW_FILTER_LINEAR : 0)
                      | (d_mipscale.value <= 0.0f ? HW_FILTER_NO_MIPS : 0);
    if (!hw_dev->frame_begin(&hw_rt_w, &hw_rt_h, &hw_frame))
        return;
    if (hw_upscale_active)
    {
        hw_jitter_next();
    }
    hw_in_frame = true;
    if (!hw_sync())
    {
        hw_in_frame = false;
        return;
    }
    hw_in_frame = true;
}

static void hw_draw_view(const refdef_t *rd)
{
    (void)rd;
    R_RenderViewHW(hw_draw_world);
    hw_flush_blend();
    if (r_waterwarp.value && R_ViewContents() <= CONTENTS_WATER)
        hw_dispatch_warp();
    if (view_fade.percent > 0 && HL_Active())
    {
        unsigned rgba = 0;
        memcpy(&rgba, view_fade.color, 3);
        ((unsigned char *)&rgba)[3] = (unsigned char)view_fade.percent;
        hw_quad(hw_tex_white, (float)scr_vrect.x, (float)scr_vrect.y, (float)scr_vrect.width,
                (float)scr_vrect.height, 0.5f, 0.5f, 0.5f, 0.5f, rgba);
    }
}

static void hw_end_frame(void)
{
    if (!hw_in_frame)
        return;
    hw_queue_cshifts();

    /* Motion for the upscaler: where this frame's clip space was a
     * frame ago. */
    if (hw_view.valid)
    {
        hw_view.reset = !hw_prev_valid;
        hw_from_eye_to_eye(hw_view.reproject, &hw_eye_now,
                           hw_prev_valid ? &hw_eye_was : &hw_eye_now,
                           hw_dev->y_up ? -1.0 : 1.0);
        hw_eye_was = hw_eye_now;
        memcpy(hw_prev_viewproj, hw_viewproj_still, sizeof(hw_viewproj));
        hw_prev_valid = true;
    }
    else
        hw_prev_valid = false;

    /* The view rectangle in the image's pixels. */
    hw_scissor[0] = hw_scissor[0] * hw_rt_w / (int)vid.width;
    hw_scissor[1] = hw_scissor[1] * hw_rt_h / (int)vid.height;
    hw_scissor[2] = (hw_scissor[2] * hw_rt_w + (int)vid.width - 1) / (int)vid.width;
    hw_scissor[3] = (hw_scissor[3] * hw_rt_h + (int)vid.height - 1) / (int)vid.height;

    hw_dev->frame_end(hw_draws, hw_num_draws, hw_num_verts, hw_num_indices,
                      hw_num_consts, hw_scissor);
    hw_in_frame = false;
    if (video_cb)
        video_cb(RETRO_HW_FRAME_BUFFER_VALID, (unsigned)hw_rt_w, (unsigned)hw_rt_h, 0);
    did_flip = true;
}

#define HW_BACKEND(sym, label, kind_, device)                               \
    static qboolean sym##_init(void) { return hw_init(&device); }           \
    const render_backend_t sym = {                                          \
        label, kind_, sym##_init, hw_shutdown, hw_begin_frame,              \
        hw_draw_view, hw_end_frame,                                         \
        hw_queue_pic, hw_queue_char, hw_queue_pic_scaled,                   \
        hw_queue_console_background, hw_queue_pic_translate_scaled,         \
        hw_queue_fill, hw_queue_fade_screen,                                \
        hw_dispatch_particles, hw_notify_invalidate, NULL,                  \
        hw_queue_tile_clear, hw_queue_part                                  \
    }

HW_BACKEND(g_rhi_backend_hw_vk,    "vulkan rasteriser", RHI_BACKEND_VULKAN, hw_device_vulkan);
HW_BACKEND(g_rhi_backend_hw_d3d9,  "direct3d9",  RHI_BACKEND_D3D9,   hw_device_d3d9);
HW_BACKEND(g_rhi_backend_hw_d3d11, "direct3d11", RHI_BACKEND_D3D11,  hw_device_d3d11);
HW_BACKEND(g_rhi_backend_hw_d3d12, "direct3d12", RHI_BACKEND_D3D12,  hw_device_d3d12);
HW_BACKEND(g_rhi_backend_hw_deko3d, "deko3d",    RHI_BACKEND_DEKO3D, hw_device_deko3d);
HW_BACKEND(g_rhi_backend_hw_metal, "metal",      RHI_BACKEND_METAL,  hw_device_metal);
HW_BACKEND(g_rhi_backend_hw_gl,    "opengl",     RHI_BACKEND_GL,     hw_device_opengl);
