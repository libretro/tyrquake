/*
 * Metal device of the hardware rasteriser (hw_render.h): macOS, iOS and
 * tvOS.
 *
 * Written in C: Metal is reached through the Objective-C runtime, each
 * message sent as the function its method is.  The device and the queue
 * are the frontend's (libretro_metal.h); a frame is one command buffer,
 * committed before the picture is handed over.  Command buffers on a
 * queue run in the order they were committed and keep what they use, so
 * there is no fence and nothing is set aside: what is retired is released
 * at once.
 *
 * The picture is one of a ring of textures of the core's own order, as
 * the frontend's sync index is not the core's frame; it is handed over as
 * it is.  What a frame is recorded with comes from a ring of slots as
 * well: a slot is written again once its command buffer says it has
 * completed, which is asked and never waited for, and with none free the
 * frame is not drawn.
 *
 * Vertices, indices, constants and a level's static buffers are written
 * where the GPU reads them.  Textures are copied out of the slot's staging
 * memory by the frame's command buffer, behind the frames that still
 * sample them.
 *
 * The shaders are AIR, the Apple Intermediate Representation, in Metal's
 * library container (shaders/generated/air): no shader source is compiled,
 * and every pipeline state is made when the context comes up.  The
 * frontend has no temporal upscaler on this API: no motion vectors.
 */

#include "hw_render.h"
#include "quakedef.h"
#include "sys.h"

#ifdef RHI_HAVE_METAL

#include <stddef.h>
#include <stdlib.h>
#include <string.h>

#include <TargetConditionals.h>
#include <objc/message.h>
#include <objc/runtime.h>

#include <libretro.h>
#include <libretro_metal.h>

#include "shaders/generated/air/hw_vs.h"
#include "shaders/generated/air/hw_model_vs.h"
#include "shaders/generated/air/hw_particle_vs.h"
#include "shaders/generated/air/hw_lit_fs.h"
#include "shaders/generated/air/hw_world_fs.h"
#include "shaders/generated/air/hw_light_fs.h"
#include "shaders/generated/air/hw_phong_fs.h"
#include "shaders/generated/air/hw_turb_fs.h"
#include "shaders/generated/air/hw_sky_fs.h"
#include "shaders/generated/air/hw_flat_fs.h"

extern retro_environment_t environ_cb;
extern retro_log_printf_t  log_cb;

/* dispatch_data_create, of libdispatch.  Its header has this only where
 * the compiler has blocks, and with types of its own, and others of the
 * system's may include it: here it has another name.  Without a
 * destructor the data is copied. */
#define HW_MTL_STR2(s) #s
#define HW_MTL_STR(s)  HW_MTL_STR2(s)
extern id hw_mtl_data_create(const void *buffer, size_t size, void *queue,
      void *destructor)
      __asm__(HW_MTL_STR(__USER_LABEL_PREFIX__) "dispatch_data_create");

typedef unsigned long mtl_uint;   /* NSUInteger */

/* From Metal's headers */
#define MTL_FORMAT_RGBA8          70
#define MTL_FORMAT_DEPTH32        252
#define MTL_STORAGE_SHARED        0
#define MTL_STORAGE_PRIVATE       2
#define MTL_STORAGE_MEMORYLESS    3
#define MTL_RESOURCE_STORAGE(m)   ((mtl_uint)(m) << 4)
#define MTL_USAGE_SHADER_READ     1
#define MTL_USAGE_RENDER_TARGET   4
#define MTL_VERTEX_UCHAR4_NORM    9
#define MTL_VERTEX_FLOAT2         29
#define MTL_VERTEX_FLOAT3         30
#define MTL_STEP_PER_INSTANCE     2
#define MTL_BLEND_ONE             1
#define MTL_BLEND_SRC_ALPHA       4
#define MTL_BLEND_INV_SRC_ALPHA   5
#define MTL_WRITE_RGB             14
#define MTL_COMPARE_LESS_EQUAL    3
#define MTL_COMPARE_ALWAYS        7
#define MTL_FILTER_LINEAR         1
#define MTL_MIPS_NEAREST          1
#define MTL_ADDRESS_REPEAT        2
#define MTL_CULL_NONE             0
#define MTL_CULL_BACK             2
#define MTL_PRIMITIVE_TRIANGLE    3
#define MTL_INDEX_UINT32          1
#define MTL_LOAD_DONT_CARE        0
#define MTL_LOAD_LOAD             1
#define MTL_LOAD_CLEAR            2
#define MTL_STORE_DONT_CARE       0
#define MTL_STORE                 1
#define MTL_STATUS_COMPLETED      4
#define MTL_GPU_FAMILY_APPLE1     1001

typedef struct { mtl_uint width, height, depth; } mtl_size_t;
typedef struct { mtl_uint x, y, z; } mtl_origin_t;
typedef struct { mtl_uint x, y, width, height; } mtl_rect_t;
typedef struct { double red, green, blue, alpha; } mtl_color_t;
typedef struct { double x, y, width, height, znear, zfar; } mtl_viewport_t;

/* Where the shaders have them (tools/gen_air.py): a vertex function's
 * constants come after the up to three buffers of its vertices, a fragment
 * function's are its first buffer; a texture and its sampler have the
 * number of their binding. */
#define MTL_VB_CONSTS    3
#define MTL_FB_CONSTS    0
#define MTL_TEX0         1
#define MTL_TEX1         2

#define MTL_MAX_SLOTS    3
#define MTL_MAX_TARGETS  4
#define MTL_MAX_VBS      16
#define MTL_CB_STRIDE    256u
#define MTL_STAGING      (16u << 20)
#define MTL_MAX_STAGING  64

typedef struct {
    id             tex;         /* NULL: no texture */
    unsigned short w, h;
    unsigned char  linear, levels;
} mtl_tex_t;

typedef struct {
    id  tex;
    int w, h;
} mtl_target_t;

/* What a frame is recorded with: written again only once the command
 * buffer that read it has completed */
typedef struct {
    id             verts, indices, consts;
    void          *verts_map, *indices_map, *consts_map;
    id             staging[MTL_MAX_STAGING];
    unsigned char *staging_map[MTL_MAX_STAGING];
    unsigned       staging_chunk, staging_used;
    id             flown;       /* its last frame's command buffer, kept */
} mtl_slot_t;

static struct retro_hw_render_callback mtl_hw;
static const struct retro_hw_render_interface_metal *mtl_if;
static id            mtl_dev, mtl_queue;
static unsigned      mtl_generation, mtl_counter;
static qboolean      mtl_tiled;      /* depth can live in tile memory alone */

static id            mtl_pso[HW_PIPE_COUNT];
static id            mtl_depth_state[3];     /* none, test, test + write */
static id            mtl_sampler[HW_SAMPLER_COUNT];
static mtl_tex_t     mtl_tex[HW_MAX_TEXTURES];
static id            mtl_vbs[MTL_MAX_VBS];

static mtl_slot_t    mtl_slots[MTL_MAX_SLOTS];
static unsigned      mtl_ring;
static mtl_slot_t   *mtl_cur;        /* this frame's, NULL outside one */
static mtl_target_t  mtl_targets[MTL_MAX_TARGETS];
static unsigned      mtl_target_ring;
static mtl_target_t *mtl_target;     /* this frame's */
static id            mtl_depth;
static int           mtl_depth_w, mtl_depth_h;
/* This frame's command buffer, and the encoder its copies go through
 * while there is one; both kept */
static id            mtl_cmd, mtl_blit;

/* What every draw sends */
static SEL mtl_sel_pipeline, mtl_sel_depth, mtl_sel_cull, mtl_sel_scissor;
static SEL mtl_sel_vertex_buffer, mtl_sel_vertex_offset, mtl_sel_fragment_offset;
static SEL mtl_sel_fragment_texture, mtl_sel_fragment_sampler;
static SEL mtl_sel_draw, mtl_sel_draw_instances, mtl_sel_copy_in;

/* ---- messages, by what they take and return ---- */

/* objc_msgSend() goes on to the method with the arguments as they are:
 * it has to be called as what the method is, never as what it is
 * declared. */
static void (*mtl_message)(void) = (void (*)(void))objc_msgSend;

#define MTL_SEL(name) sel_registerName(name)

static id mtl_send(id object, const char *name)
{
    return ((id (*)(id, SEL))mtl_message)(object, MTL_SEL(name));
}

static id mtl_send_uint(id object, const char *name, mtl_uint value)
{
    return ((id (*)(id, SEL, mtl_uint))mtl_message)(object, MTL_SEL(name), value);
}

static id mtl_send_id(id object, const char *name, id value)
{
    return ((id (*)(id, SEL, id))mtl_message)(object, MTL_SEL(name), value);
}

static void mtl_set(id object, const char *name, mtl_uint value)
{
    ((void (*)(id, SEL, mtl_uint))mtl_message)(object, MTL_SEL(name), value);
}

static void mtl_set_bool(id object, const char *name, int value)
{
    ((void (*)(id, SEL, BOOL))mtl_message)(object, MTL_SEL(name), value ? 1 : 0);
}

static void mtl_set_id(id object, const char *name, id value)
{
    ((void (*)(id, SEL, id))mtl_message)(object, MTL_SEL(name), value);
}

static void mtl_buffer_at(id object, SEL sel, id buffer, mtl_uint offset, mtl_uint slot)
{
    ((void (*)(id, SEL, id, mtl_uint, mtl_uint))mtl_message)(object, sel, buffer, offset, slot);
}

static void mtl_offset_at(id object, SEL sel, mtl_uint offset, mtl_uint slot)
{
    ((void (*)(id, SEL, mtl_uint, mtl_uint))mtl_message)(object, sel, offset, slot);
}

static void mtl_id_at(id object, SEL sel, id value, mtl_uint slot)
{
    ((void (*)(id, SEL, id, mtl_uint))mtl_message)(object, sel, value, slot);
}

/* The caller's to release */
static id mtl_new(const char *name)
{
    return mtl_send((id)objc_getClass(name), "new");
}

static void mtl_release(id *object)
{
    if (*object)
        mtl_send(*object, "release");
    *object = NULL;
}

/* What the calls hand out without a reference goes with this.  Every
 * entry that can meet such an object has one. */
static id mtl_pool_new(void)
{
    return mtl_new("NSAutoreleasePool");
}

static void mtl_pool_drain(id pool)
{
    mtl_send(pool, "drain");
}

static void mtl_log_error(const char *what, id error)
{
    id text = error ? mtl_send(error, "localizedDescription") : NULL;
    if (log_cb)
        log_cb(RETRO_LOG_ERROR, "hw-metal: %s: %s\n", what,
               text ? (const char *)mtl_send(text, "UTF8String") : "no reason given");
}

/* ---- buffers and textures ---- */

static id mtl_buffer_new(mtl_uint size, void **map)
{
    id b = ((id (*)(id, SEL, mtl_uint, mtl_uint))mtl_message)(mtl_dev,
            MTL_SEL("newBufferWithLength:options:"), size,
            MTL_RESOURCE_STORAGE(MTL_STORAGE_SHARED));
    *map = b ? (void *)mtl_send(b, "contents") : NULL;
    if (b && !*map)
        mtl_release(&b);
    return b;
}

static id mtl_texture_new(mtl_uint format, int w, int h, int levels,
                          mtl_uint storage, mtl_uint usage)
{
    id tex;
    id desc = mtl_new("MTLTextureDescriptor");
    mtl_set(desc, "setPixelFormat:", format);
    mtl_set(desc, "setWidth:", (mtl_uint)w);
    mtl_set(desc, "setHeight:", (mtl_uint)h);
    mtl_set(desc, "setMipmapLevelCount:", (mtl_uint)levels);
    mtl_set(desc, "setStorageMode:", storage);
    mtl_set(desc, "setUsage:", usage);
    tex = mtl_send_id(mtl_dev, "newTextureWithDescriptor:", desc);
    mtl_release(&desc);
    return tex;
}

/* ---- a frame's copies ---- */

/* Memory of this frame's for a copy; a level's textures take more chunks
 * than the one a frame of play does, and they are kept. */
static unsigned char *mtl_stage(unsigned size, id *buffer, mtl_uint *offset)
{
    mtl_slot_t *s = mtl_cur;

    size = (size + 63u) & ~63u;
    if (size > MTL_STAGING)
        return NULL;
    if (!s->staging[s->staging_chunk] || s->staging_used + size > MTL_STAGING)
    {
        unsigned chunk = s->staging[s->staging_chunk] ? s->staging_chunk + 1 : s->staging_chunk;
        if (chunk >= MTL_MAX_STAGING)
            return NULL;
        if (!s->staging[chunk])
        {
            void *map = NULL;
            s->staging[chunk]     = mtl_buffer_new(MTL_STAGING, &map);
            s->staging_map[chunk] = (unsigned char *)map;
            if (!s->staging[chunk])
                return NULL;
        }
        s->staging_chunk = chunk;
        s->staging_used  = 0;
    }
    *buffer = s->staging[s->staging_chunk];
    *offset = s->staging_used;
    s->staging_used += size;
    return s->staging_map[s->staging_chunk] + *offset;
}

/* The frame's copies come before its pass, in one encoder */
static id mtl_blit_open(void)
{
    if (!mtl_blit && mtl_cmd)
    {
        id pool  = mtl_pool_new();
        mtl_blit = mtl_send(mtl_send(mtl_cmd, "blitCommandEncoder"), "retain");
        mtl_pool_drain(pool);
    }
    return mtl_blit;
}

static void mtl_blit_close(void)
{
    if (mtl_blit)
        mtl_send(mtl_blit, "endEncoding");
    mtl_release(&mtl_blit);
}

/* ---- textures ---- */

static int hwmtl_tex_create(int w, int h, int levels, unsigned flags)
{
    mtl_tex_t *t;
    id pool;
    int i;

    if (!mtl_cur || w <= 0 || h <= 0 || w > 65535 || h > 65535)
        return -1;
    for (i = 0; i < HW_MAX_TEXTURES; i++)
        if (!mtl_tex[i].tex)
            break;
    if (i == HW_MAX_TEXTURES)
        return -1;
    t = &mtl_tex[i];
    pool   = mtl_pool_new();
    t->tex = mtl_texture_new(MTL_FORMAT_RGBA8, w, h, levels, MTL_STORAGE_PRIVATE,
                             MTL_USAGE_SHADER_READ);
    mtl_pool_drain(pool);
    if (!t->tex)
        return -1;
    t->linear = (flags & HW_TEX_LINEAR_CLAMP) ? 1 : 0;
    t->levels = (unsigned char)levels;
    t->w      = (unsigned short)w;
    t->h      = (unsigned short)h;
    return i;
}

/* Staging memory for a w by h block of a texture's level, with the copy
 * out of it recorded: the GPU reads the memory when the command buffer
 * runs, so it is written any time before the frame is committed. */
static unsigned char *mtl_tex_block(int tex, int level, int x, int y, int w, int h)
{
    mtl_origin_t at;
    mtl_size_t size;
    mtl_uint offset = 0;
    id buffer = NULL, blit;
    unsigned char *p;

    if (   !mtl_cur || tex < 0 || tex >= HW_MAX_TEXTURES || !mtl_tex[tex].tex
        || w <= 0 || h <= 0)
        return NULL;
    p = mtl_stage((unsigned)w * (unsigned)h * 4, &buffer, &offset);
    if (!p || !(blit = mtl_blit_open()))
        return NULL;
    at.x = (mtl_uint)x;
    at.y = (mtl_uint)y;
    at.z = 0;
    size.width  = (mtl_uint)w;
    size.height = (mtl_uint)h;
    size.depth  = 1;
    ((void (*)(id, SEL, id, mtl_uint, mtl_uint, mtl_uint, mtl_size_t, id,
               mtl_uint, mtl_uint, mtl_origin_t))mtl_message)(blit, mtl_sel_copy_in,
            buffer, offset, (mtl_uint)w * 4, (mtl_uint)w * 4 * (mtl_uint)h, size,
            mtl_tex[tex].tex, 0, (mtl_uint)level, at);
    return p;
}

static void hwmtl_tex_upload(int tex, int level, int x, int y, int w, int h,
                             const unsigned char *rgba, int pitch)
{
    unsigned char *p = mtl_tex_block(tex, level, x, y, w, h);
    int row;

    if (!p)
        return;
    for (row = 0; row < h; row++)
        memcpy(p + (size_t)row * w * 4, rgba + (size_t)row * pitch, (size_t)w * 4);
}

static unsigned char *hwmtl_tex_lend(int tex, int x, int y, int w, int h, int *pitch)
{
    *pitch = w * 4;
    return mtl_tex_block(tex, 0, x, y, w, h);
}

/* The command buffers that sample it keep it until they are done. */
static void hwmtl_tex_destroy(int tex)
{
    if (tex < 0 || tex >= HW_MAX_TEXTURES || !mtl_tex[tex].tex)
        return;
    mtl_release(&mtl_tex[tex].tex);
    memset(&mtl_tex[tex], 0, sizeof(mtl_tex[tex]));
}

/* ---- static vertex buffers ---- */

static hw_vertex_t *hwmtl_vb_lend(unsigned count, int *vb)
{
    void *map = NULL;
    id pool;
    int i;

    if (!mtl_generation || !count)
        return NULL;
    for (i = 0; i < MTL_MAX_VBS; i++)
        if (!mtl_vbs[i])
            break;
    if (i == MTL_MAX_VBS)
        return NULL;
    pool       = mtl_pool_new();
    mtl_vbs[i] = mtl_buffer_new((mtl_uint)count * sizeof(hw_vertex_t), &map);
    mtl_pool_drain(pool);
    if (!mtl_vbs[i])
        return NULL;
    *vb = i;
    return (hw_vertex_t *)map;
}

/* It was built where the GPU reads it. */
static int hwmtl_vb_done(int vb, unsigned used)
{
    (void)used;
    return vb >= 0 && vb < MTL_MAX_VBS && mtl_vbs[vb] ? vb : -1;
}

static int hwmtl_vb_create(const hw_vertex_t *v, unsigned count)
{
    int vb = -1;
    hw_vertex_t *dst = hwmtl_vb_lend(count, &vb);
    if (!dst)
        return -1;
    memcpy(dst, v, (size_t)count * sizeof(*v));
    return vb;
}

static void hwmtl_vb_destroy(int vb)
{
    if (vb >= 0 && vb < MTL_MAX_VBS)
        mtl_release(&mtl_vbs[vb]);
}

/* ---- the frame ---- */

/* The GPU has read all the slot's frame gave it; asked, never waited for */
static qboolean mtl_slot_done(mtl_slot_t *s)
{
    if (!s->flown)
        return true;
    if (((mtl_uint (*)(id, SEL))mtl_message)(s->flown, MTL_SEL("status")) < MTL_STATUS_COMPLETED)
        return false;
    mtl_release(&s->flown);
    return true;
}

/* The frame's command buffer goes to the GPU, and the slot is its until
 * it has completed. */
static void mtl_commit(void)
{
    mtl_blit_close();
    if (mtl_cmd)
    {
        mtl_send(mtl_cmd, "commit");
        if (mtl_cur)
        {
            mtl_cur->flown = mtl_cmd;
            mtl_cmd        = NULL;
        }
        mtl_release(&mtl_cmd);
    }
    mtl_cur = NULL;
}

/* The size changed: an event.  The frontend keeps the picture it was
 * given for as long as it reads it, as the command buffers do. */
static qboolean mtl_target_size(mtl_target_t *t, int w, int h)
{
    if (t->w != w || t->h != h)
    {
        mtl_release(&t->tex);
        t->w = t->h = 0;
        if (!(t->tex = mtl_texture_new(MTL_FORMAT_RGBA8, w, h, 1, MTL_STORAGE_PRIVATE,
                        MTL_USAGE_RENDER_TARGET | MTL_USAGE_SHADER_READ)))
            return false;
        t->w = w;
        t->h = h;
    }
    if (mtl_depth_w != w || mtl_depth_h != h)
    {
        /* One for all frames: they are drawn one after the other. */
        mtl_release(&mtl_depth);
        mtl_depth_w = mtl_depth_h = 0;
        if (!(mtl_depth = mtl_texture_new(MTL_FORMAT_DEPTH32, w, h, 1,
                        mtl_tiled ? MTL_STORAGE_MEMORYLESS : MTL_STORAGE_PRIVATE,
                        MTL_USAGE_RENDER_TARGET)))
            return false;
        mtl_depth_w = w;
        mtl_depth_h = h;
    }
    return true;
}

static qboolean hwmtl_frame_begin(int *pw, int *ph, hw_frame_t *frame)
{
    mtl_slot_t *s;
    id pool;
    qboolean ok;

    /* (a frame that was begun and never ended: its copies were recorded) */
    if (mtl_cur)
        mtl_commit();
    if (!mtl_generation)
        return false;

    /* The slots go round in the core's own order.  One the GPU has not
     * finished with is not touched: the frame is skipped, never waited
     * for. */
    s = &mtl_slots[mtl_ring % MTL_MAX_SLOTS];
    if (!mtl_slot_done(s))
        return false;
    mtl_ring++;
    s->staging_chunk = s->staging_used = 0;

    pool    = mtl_pool_new();
    mtl_cmd = mtl_send(mtl_send(mtl_queue, "commandBuffer"), "retain");
    /* The pictures go round in the core's own order as well: the
     * frontend's sync index is its video thread's frame and may stand
     * still for the core's. */
    mtl_target = &mtl_targets[mtl_target_ring++ % MTL_MAX_TARGETS];
    ok = mtl_cmd && mtl_target_size(mtl_target, *pw, *ph);
    mtl_pool_drain(pool);
    if (!ok)
    {
        mtl_release(&mtl_cmd);
        return false;
    }
    mtl_cur = s;

    frame->verts         = (hw_vertex_t *)s->verts_map;
    frame->indices       = (unsigned *)s->indices_map;
    frame->consts        = (hw_consts_t *)s->consts_map;
    frame->consts_stride = MTL_CB_STRIDE;
    return true;
}

/* A pass over the picture.  first: it is cleared, with the depth; else
 * what is there is drawn over, the depth with nothing in it.  Tile memory
 * keeps no depth from one pass to the next, and nothing that comes after a
 * grab is tested against it. */
static id mtl_pass_begin(qboolean first)
{
    mtl_color_t black;
    mtl_viewport_t vp;
    id a, enc;
    id desc = mtl_send((id)objc_getClass("MTLRenderPassDescriptor"), "renderPassDescriptor");

    black.red   = black.green = black.blue = 0.0;
    black.alpha = 1.0;
    a = mtl_send_uint(mtl_send(desc, "colorAttachments"), "objectAtIndexedSubscript:", 0);
    mtl_set_id(a, "setTexture:", mtl_target->tex);
    mtl_set(a, "setLoadAction:", first ? MTL_LOAD_CLEAR : MTL_LOAD_LOAD);
    mtl_set(a, "setStoreAction:", MTL_STORE);
    ((void (*)(id, SEL, mtl_color_t))mtl_message)(a, MTL_SEL("setClearColor:"), black);
    a = mtl_send(desc, "depthAttachment");
    mtl_set_id(a, "setTexture:", mtl_depth);
    mtl_set(a, "setLoadAction:", MTL_LOAD_CLEAR);
    mtl_set(a, "setStoreAction:", MTL_STORE_DONT_CARE);
    ((void (*)(id, SEL, double))mtl_message)(a, MTL_SEL("setClearDepth:"), 1.0);
    enc = mtl_send_id(mtl_cmd, "renderCommandEncoderWithDescriptor:", desc);
    if (!enc)
        return NULL;

    vp.x      = vp.y = 0.0;
    vp.width  = (double)mtl_target->w;
    vp.height = (double)mtl_target->h;
    vp.znear  = 0.0;
    vp.zfar   = 1.0;
    ((void (*)(id, SEL, mtl_viewport_t))mtl_message)(enc, MTL_SEL("setViewport:"), vp);
    mtl_buffer_at(enc, mtl_sel_vertex_buffer, mtl_cur->consts, 0, MTL_VB_CONSTS);
    mtl_buffer_at(enc, MTL_SEL("setFragmentBuffer:offset:atIndex:"), mtl_cur->consts, 0,
                  MTL_FB_CONSTS);
    return enc;
}

/* The picture so far into a texture of its size */
static void mtl_grab(const mtl_tex_t *to)
{
    mtl_origin_t zero;
    mtl_size_t size;
    id blit;

    if (to->w != mtl_target->w || to->h != mtl_target->h)
        return;
    blit = mtl_send(mtl_cmd, "blitCommandEncoder");
    memset(&zero, 0, sizeof(zero));
    size.width  = to->w;
    size.height = to->h;
    size.depth  = 1;
    ((void (*)(id, SEL, id, mtl_uint, mtl_uint, mtl_origin_t, mtl_size_t, id,
               mtl_uint, mtl_uint, mtl_origin_t))mtl_message)(blit,
            MTL_SEL("copyFromTexture:sourceSlice:sourceLevel:sourceOrigin:sourceSize:"
                    "toTexture:destinationSlice:destinationLevel:destinationOrigin:"),
            mtl_target->tex, 0, 0, zero, size, to->tex, 0, 0, zero);
    mtl_send(blit, "endEncoding");
}

/* Binds what a draw reads its vertices from; *cur is the buffer that is
 * bound now, -2 for none that another draw could go on with. */
static void mtl_bind_vertices(id enc, const hw_draw_t *d, int *cur)
{
    const int input = hw_pipe_desc[d->pipe].input;

    if (input == HW_IN_POSES)
    {
        /* texture coordinates, then the two poses */
        mtl_buffer_at(enc, mtl_sel_vertex_buffer, mtl_vbs[d->vb], d->st, 0);
        mtl_buffer_at(enc, mtl_sel_vertex_buffer, mtl_vbs[d->vb], d->pose[0], 1);
        mtl_buffer_at(enc, mtl_sel_vertex_buffer, mtl_vbs[d->vb], d->pose[1], 2);
        *cur = -2;
    }
    else if (input == HW_IN_PARTICLES)
    {
        /* the corners, and a particle for each instance */
        mtl_buffer_at(enc, mtl_sel_vertex_buffer, mtl_cur->verts, d->st, 0);
        mtl_buffer_at(enc, mtl_sel_vertex_buffer, mtl_cur->verts, d->pose[0], 1);
        *cur = -2;
    }
    else if (d->vb != *cur)
    {
        mtl_buffer_at(enc, mtl_sel_vertex_buffer,
                      d->vb == HW_VB_STREAM ? mtl_cur->verts : mtl_vbs[d->vb], 0, 0);
        *cur = d->vb;
    }
}

static void hwmtl_frame_end(const hw_draw_t *draws, unsigned num_draws,
                            unsigned num_verts, unsigned num_indices,
                            unsigned num_consts, const int *scissor)
{
    mtl_slot_t *s = mtl_cur;
    mtl_rect_t rects[2];
    const hw_pipe_desc_t *cur_pipe = NULL;
    int cur_vb = -2, cur_sc = 0, cur_depth = -1, cur_cull = -1, w, h, x1, y1;
    unsigned cur_consts = ~0u, i;
    id bound[2], bound_sampler[2];
    id pool, enc;

    (void)num_verts;
    (void)num_indices;
    (void)num_consts;
    if (!s)
        return;
    pool = mtl_pool_new();
    mtl_blit_close();
    w = mtl_target->w;
    h = mtl_target->h;

    rects[0].x      = rects[0].y = 0;
    rects[0].width  = (mtl_uint)w;
    rects[0].height = (mtl_uint)h;
    x1 = scissor[0] + scissor[2] > w ? w : scissor[0] + scissor[2];
    y1 = scissor[1] + scissor[3] > h ? h : scissor[1] + scissor[3];
    rects[1].x      = (mtl_uint)(scissor[0] < 0 ? 0 : scissor[0]);
    rects[1].y      = (mtl_uint)(scissor[1] < 0 ? 0 : scissor[1]);
    rects[1].width  = x1 > (int)rects[1].x ? (mtl_uint)x1 - rects[1].x : 0;
    rects[1].height = y1 > (int)rects[1].y ? (mtl_uint)y1 - rects[1].y : 0;
    bound[0] = bound[1] = bound_sampler[0] = bound_sampler[1] = NULL;

    /* The pass a frame's draws are in, also where there are none */
    enc = mtl_pass_begin(true);
    for (i = 0; enc && i < num_draws; i++)
    {
        const hw_draw_t *d      = &draws[i];
        const hw_pipe_desc_t *p = &hw_pipe_desc[d->pipe];
        const int sc    = (d->flags & HW_DRAW_SCISSOR) ? 1 : 0;
        const int depth = p->depth_test ? (p->depth_write ? 2 : 1) : 0;
        const mtl_tex_t *t[2];
        id tex[2], sampler[2];
        int k;

        if (d->tex0 < 0 || d->tex1 < 0 || !mtl_tex[d->tex0].tex || !mtl_tex[d->tex1].tex)
            continue;
        if (d->vb != HW_VB_STREAM && (d->vb < 0 || d->vb >= MTL_MAX_VBS || !mtl_vbs[d->vb]))
            continue;
        if (sc && (!rects[1].width || !rects[1].height))
            continue;
        t[0] = &mtl_tex[d->tex0];
        t[1] = &mtl_tex[d->tex1];
        if (d->flags & HW_DRAW_GRAB)
        {
            /* A copy is not made inside a pass: this one ends, and what
             * was bound in it is bound again in the next. */
            mtl_send(enc, "endEncoding");
            mtl_grab(t[0]);
            if (!(enc = mtl_pass_begin(false)))
                break;
            cur_pipe   = NULL;
            cur_vb     = -2;
            cur_sc     = 0;
            cur_depth  = cur_cull = -1;
            cur_consts = ~0u;
            bound[0]   = bound[1] = bound_sampler[0] = bound_sampler[1] = NULL;
        }
        if (cur_pipe != p)
        {
            ((void (*)(id, SEL, id))mtl_message)(enc, mtl_sel_pipeline, mtl_pso[d->pipe]);
            if (depth != cur_depth)
                ((void (*)(id, SEL, id))mtl_message)(enc, mtl_sel_depth, mtl_depth_state[depth]);
            if (p->cull != cur_cull)
                ((void (*)(id, SEL, mtl_uint))mtl_message)(enc, mtl_sel_cull,
                        p->cull ? MTL_CULL_BACK : MTL_CULL_NONE);
            cur_pipe  = p;
            cur_depth = depth;
            cur_cull  = p->cull;
        }
        if (sc != cur_sc)
        {
            ((void (*)(id, SEL, mtl_rect_t))mtl_message)(enc, mtl_sel_scissor, rects[sc]);
            cur_sc = sc;
        }
        mtl_bind_vertices(enc, d, &cur_vb);
        if (d->consts != cur_consts)
        {
            mtl_offset_at(enc, mtl_sel_vertex_offset, (mtl_uint)d->consts * MTL_CB_STRIDE,
                          MTL_VB_CONSTS);
            mtl_offset_at(enc, mtl_sel_fragment_offset, (mtl_uint)d->consts * MTL_CB_STRIDE,
                          MTL_FB_CONSTS);
            cur_consts = d->consts;
        }
        for (k = 0; k < 2; k++)
        {
            tex[k]     = t[k]->tex;
            sampler[k] = mtl_sampler[HW_SAMPLER(t[k]->levels, t[k]->linear)];
            if (tex[k] != bound[k])
            {
                mtl_id_at(enc, mtl_sel_fragment_texture, tex[k], (mtl_uint)(MTL_TEX0 + k));
                bound[k] = tex[k];
            }
            if (sampler[k] != bound_sampler[k])
            {
                mtl_id_at(enc, mtl_sel_fragment_sampler, sampler[k], (mtl_uint)(MTL_TEX0 + k));
                bound_sampler[k] = sampler[k];
            }
        }
        if (p->input == HW_IN_PARTICLES)
            ((void (*)(id, SEL, mtl_uint, mtl_uint, mtl_uint, id, mtl_uint, mtl_uint))mtl_message)(
                    enc, mtl_sel_draw_instances, MTL_PRIMITIVE_TRIANGLE, d->count,
                    MTL_INDEX_UINT32, s->indices, (mtl_uint)d->first * 4, d->instances);
        else
            ((void (*)(id, SEL, mtl_uint, mtl_uint, mtl_uint, id, mtl_uint))mtl_message)(
                    enc, mtl_sel_draw, MTL_PRIMITIVE_TRIANGLE, d->count,
                    MTL_INDEX_UINT32, s->indices, (mtl_uint)d->first * 4);
    }
    if (enc)
        mtl_send(enc, "endEncoding");

    /* before video_refresh: the frontend's work on the queue comes after */
    mtl_commit();
    mtl_if->set_texture(mtl_if->handle, mtl_target->tex);
    mtl_pool_drain(pool);
}

static unsigned hwmtl_generation(void)
{
    return mtl_generation;
}

/* ---- the context ---- */

static id mtl_function(const unsigned char *air, size_t size, const char *name)
{
    id error = NULL, function = NULL;
    id data  = hw_mtl_data_create(air, size, NULL, NULL);
    id lib   = ((id (*)(id, SEL, id, id *))mtl_message)(mtl_dev,
            MTL_SEL("newLibraryWithData:error:"), data, &error);
    mtl_release(&data);
    if (!lib)
    {
        mtl_log_error(name, error);
        return NULL;
    }
    function = mtl_send_id(lib, "newFunctionWithName:",
            ((id (*)(id, SEL, const char *))mtl_message)((id)objc_getClass("NSString"),
                MTL_SEL("stringWithUTF8String:"), name));
    mtl_release(&lib);
    if (!function && log_cb)
        log_cb(RETRO_LOG_ERROR, "hw-metal: no function %s in its library\n", name);
    return function;
}

static void mtl_attribute(id desc, unsigned location, mtl_uint format, mtl_uint offset,
                          mtl_uint buffer)
{
    id a = mtl_send_uint(mtl_send(desc, "attributes"), "objectAtIndexedSubscript:", location);
    mtl_set(a, "setFormat:", format);
    mtl_set(a, "setOffset:", offset);
    mtl_set(a, "setBufferIndex:", buffer);
}

static void mtl_layout(id desc, mtl_uint buffer, mtl_uint stride, qboolean instances)
{
    id l = mtl_send_uint(mtl_send(desc, "layouts"), "objectAtIndexedSubscript:", buffer);
    mtl_set(l, "setStride:", stride);
    if (instances)
        mtl_set(l, "setStepFunction:", MTL_STEP_PER_INSTANCE);
}

/* What the vertex shaders read (hw_render.h) */
static id mtl_vertex_descriptor(int input)
{
    id desc = mtl_send((id)objc_getClass("MTLVertexDescriptor"), "vertexDescriptor");

    if (input == HW_IN_VERTEX)
    {
        mtl_attribute(desc, 0, MTL_VERTEX_FLOAT3, offsetof(hw_vertex_t, pos), 0);
        mtl_attribute(desc, 1, MTL_VERTEX_FLOAT2, offsetof(hw_vertex_t, st), 0);
        mtl_attribute(desc, 2, MTL_VERTEX_FLOAT2, offsetof(hw_vertex_t, lm), 0);
        mtl_attribute(desc, 3, MTL_VERTEX_UCHAR4_NORM, offsetof(hw_vertex_t, color), 0);
        mtl_layout(desc, 0, sizeof(hw_vertex_t), false);
    }
    else if (input == HW_IN_POSES)
    {
        mtl_attribute(desc, 0, MTL_VERTEX_FLOAT2, 0, 0);
        mtl_attribute(desc, 1, MTL_VERTEX_UCHAR4_NORM, offsetof(hw_pose_t, pos), 1);
        mtl_attribute(desc, 2, MTL_VERTEX_UCHAR4_NORM, offsetof(hw_pose_t, normal), 1);
        mtl_attribute(desc, 3, MTL_VERTEX_UCHAR4_NORM, offsetof(hw_pose_t, pos), 2);
        mtl_attribute(desc, 4, MTL_VERTEX_UCHAR4_NORM, offsetof(hw_pose_t, normal), 2);
        mtl_layout(desc, 0, 2 * sizeof(float), false);
        mtl_layout(desc, 1, sizeof(hw_pose_t), false);
        mtl_layout(desc, 2, sizeof(hw_pose_t), false);
    }
    else
    {
        mtl_attribute(desc, 0, MTL_VERTEX_FLOAT2, 0, 0);
        mtl_attribute(desc, 1, MTL_VERTEX_FLOAT3, offsetof(hw_particle_t, pos), 1);
        mtl_attribute(desc, 2, MTL_VERTEX_UCHAR4_NORM, offsetof(hw_particle_t, color), 1);
        mtl_layout(desc, 0, 2 * sizeof(float), false);
        mtl_layout(desc, 1, sizeof(hw_particle_t), true);
    }
    return desc;
}

static qboolean mtl_pipeline_make(int which, id vs, id fs, id layout)
{
    const hw_pipe_desc_t *p = &hw_pipe_desc[which];
    id error = NULL, color;
    id desc  = mtl_new("MTLRenderPipelineDescriptor");

    mtl_set_id(desc, "setVertexFunction:", vs);
    mtl_set_id(desc, "setFragmentFunction:", fs);
    mtl_set_id(desc, "setVertexDescriptor:", layout);
    mtl_set(desc, "setDepthAttachmentPixelFormat:", MTL_FORMAT_DEPTH32);
    color = mtl_send_uint(mtl_send(desc, "colorAttachments"), "objectAtIndexedSubscript:", 0);
    mtl_set(color, "setPixelFormat:", MTL_FORMAT_RGBA8);
    /* The picture's alpha stays the 1 it was cleared to. */
    mtl_set(color, "setWriteMask:", MTL_WRITE_RGB);
    if (p->blend)
    {
        mtl_set_bool(color, "setBlendingEnabled:", 1);
        mtl_set(color, "setSourceRGBBlendFactor:", MTL_BLEND_SRC_ALPHA);
        mtl_set(color, "setDestinationRGBBlendFactor:",
                p->blend == 2 ? MTL_BLEND_ONE : MTL_BLEND_INV_SRC_ALPHA);
    }
    mtl_pso[which] = ((id (*)(id, SEL, id, id *))mtl_message)(mtl_dev,
            MTL_SEL("newRenderPipelineStateWithDescriptor:error:"), desc, &error);
    mtl_release(&desc);
    if (!mtl_pso[which])
    {
        mtl_log_error("a pipeline state", error);
        if (log_cb)
            log_cb(RETRO_LOG_ERROR, "hw-metal: no pipeline state %d\n", which);
    }
    return mtl_pso[which] != NULL;
}

static qboolean mtl_pipelines_make(void)
{
    id vs[HW_IN_COUNT], fs[HW_FS_COUNT], layout[HW_IN_COUNT];
    qboolean ok = true;
    int i;

    memset(fs, 0, sizeof(fs));
    vs[HW_IN_VERTEX]    = mtl_function(air_hw_vs, sizeof(air_hw_vs), "hw_vs");
    vs[HW_IN_POSES]     = mtl_function(air_hw_model_vs, sizeof(air_hw_model_vs), "hw_model_vs");
    vs[HW_IN_PARTICLES] = mtl_function(air_hw_particle_vs, sizeof(air_hw_particle_vs),
                                       "hw_particle_vs");
    fs[HW_FS_LIT]   = mtl_function(air_hw_lit_fs, sizeof(air_hw_lit_fs), "hw_lit_fs");
    fs[HW_FS_TURB]  = mtl_function(air_hw_turb_fs, sizeof(air_hw_turb_fs), "hw_turb_fs");
    fs[HW_FS_SKY]   = mtl_function(air_hw_sky_fs, sizeof(air_hw_sky_fs), "hw_sky_fs");
    fs[HW_FS_FLAT]  = mtl_function(air_hw_flat_fs, sizeof(air_hw_flat_fs), "hw_flat_fs");
    fs[HW_FS_WORLD] = mtl_function(air_hw_world_fs, sizeof(air_hw_world_fs), "hw_world_fs");
    fs[HW_FS_LIGHT] = mtl_function(air_hw_light_fs, sizeof(air_hw_light_fs), "hw_light_fs");
    fs[HW_FS_PHONG] = mtl_function(air_hw_phong_fs, sizeof(air_hw_phong_fs), "hw_phong_fs");
    for (i = 0; i < HW_IN_COUNT; i++)
    {
        layout[i] = mtl_vertex_descriptor(i);
        ok = ok && vs[i] && layout[i];
    }
    for (i = 0; i < HW_FS_COUNT; i++)
        ok = ok && fs[i];
    for (i = 0; ok && i < HW_PIPE_COUNT; i++)
        ok = mtl_pipeline_make(i, vs[hw_pipe_desc[i].input], fs[hw_pipe_desc[i].fs],
                               layout[hw_pipe_desc[i].input]);
    for (i = 0; i < HW_IN_COUNT; i++)
        mtl_release(&vs[i]);
    for (i = 0; i < HW_FS_COUNT; i++)
        mtl_release(&fs[i]);
    return ok;
}

static qboolean mtl_sampler_make(unsigned i, qboolean linear, qboolean mips, qboolean repeat)
{
    id desc = mtl_new("MTLSamplerDescriptor");
    if (linear)
    {
        mtl_set(desc, "setMinFilter:", MTL_FILTER_LINEAR);
        mtl_set(desc, "setMagFilter:", MTL_FILTER_LINEAR);
    }
    if (mips)
        mtl_set(desc, "setMipFilter:", MTL_MIPS_NEAREST);
    if (repeat)
    {
        mtl_set(desc, "setSAddressMode:", MTL_ADDRESS_REPEAT);
        mtl_set(desc, "setTAddressMode:", MTL_ADDRESS_REPEAT);
    }
    mtl_sampler[i] = mtl_send_id(mtl_dev, "newSamplerStateWithDescriptor:", desc);
    mtl_release(&desc);
    return mtl_sampler[i] != NULL;
}

static qboolean mtl_states_make(void)
{
    unsigned i;

    for (i = 0; i < 3; i++)
    {
        id desc = mtl_new("MTLDepthStencilDescriptor");
        mtl_set(desc, "setDepthCompareFunction:", i ? MTL_COMPARE_LESS_EQUAL : MTL_COMPARE_ALWAYS);
        mtl_set_bool(desc, "setDepthWriteEnabled:", i == 2);
        mtl_depth_state[i] = mtl_send_id(mtl_dev, "newDepthStencilStateWithDescriptor:", desc);
        mtl_release(&desc);
        if (!mtl_depth_state[i])
            return false;
    }
    if (!mtl_sampler_make(0, false, true, true) || !mtl_sampler_make(1, true, true, false))
        return false;
    for (i = 0; i < HW_FILTER_COUNT; i++)
        if (!mtl_sampler_make(HW_SAMPLER_LEVEL(i), (i & HW_FILTER_LINEAR) != 0,
                              !(i & HW_FILTER_NO_MIPS), true))
            return false;

    mtl_sel_pipeline         = MTL_SEL("setRenderPipelineState:");
    mtl_sel_depth            = MTL_SEL("setDepthStencilState:");
    mtl_sel_cull             = MTL_SEL("setCullMode:");
    mtl_sel_scissor          = MTL_SEL("setScissorRect:");
    mtl_sel_vertex_buffer    = MTL_SEL("setVertexBuffer:offset:atIndex:");
    mtl_sel_vertex_offset    = MTL_SEL("setVertexBufferOffset:atIndex:");
    mtl_sel_fragment_offset  = MTL_SEL("setFragmentBufferOffset:atIndex:");
    mtl_sel_fragment_texture = MTL_SEL("setFragmentTexture:atIndex:");
    mtl_sel_fragment_sampler = MTL_SEL("setFragmentSamplerState:atIndex:");
    mtl_sel_draw             = MTL_SEL("drawIndexedPrimitives:indexCount:indexType:"
                                       "indexBuffer:indexBufferOffset:");
    mtl_sel_draw_instances   = MTL_SEL("drawIndexedPrimitives:indexCount:indexType:"
                                       "indexBuffer:indexBufferOffset:instanceCount:");
    mtl_sel_copy_in          = MTL_SEL("copyFromBuffer:sourceOffset:sourceBytesPerRow:"
                                       "sourceBytesPerImage:sourceSize:toTexture:"
                                       "destinationSlice:destinationLevel:destinationOrigin:");
    return true;
}

/* Nothing is waited for: the command buffers in flight keep what they use
 * until they are done. */
static void mtl_resources_destroy(void)
{
    unsigned i, k;

    mtl_blit_close();
    mtl_release(&mtl_cmd);
    mtl_cur = NULL;
    for (i = 0; i < HW_MAX_TEXTURES; i++)
        mtl_release(&mtl_tex[i].tex);
    memset(mtl_tex, 0, sizeof(mtl_tex));
    for (i = 0; i < MTL_MAX_VBS; i++)
        mtl_release(&mtl_vbs[i]);
    for (i = 0; i < MTL_MAX_SLOTS; i++)
    {
        mtl_slot_t *s = &mtl_slots[i];
        mtl_release(&s->verts);
        mtl_release(&s->indices);
        mtl_release(&s->consts);
        mtl_release(&s->flown);
        for (k = 0; k < MTL_MAX_STAGING; k++)
            mtl_release(&s->staging[k]);
        memset(s, 0, sizeof(*s));
    }
    for (i = 0; i < MTL_MAX_TARGETS; i++)
    {
        mtl_release(&mtl_targets[i].tex);
        mtl_targets[i].w = mtl_targets[i].h = 0;
    }
    mtl_release(&mtl_depth);
    mtl_depth_w = mtl_depth_h = 0;
    for (i = 0; i < HW_PIPE_COUNT; i++)
        mtl_release(&mtl_pso[i]);
    for (i = 0; i < 3; i++)
        mtl_release(&mtl_depth_state[i]);
    for (i = 0; i < HW_SAMPLER_COUNT; i++)
        mtl_release(&mtl_sampler[i]);
}

static qboolean mtl_resources_create(void)
{
    unsigned i;

#if TARGET_OS_IPHONE
    /* of iOS 10, like textures in tile memory alone */
    mtl_tiled = objc_getClass("MTLHeapDescriptor") != NULL;
#else
    {
        SEL family = MTL_SEL("supportsFamily:");
        mtl_tiled  = ((BOOL (*)(id, SEL, SEL))mtl_message)(mtl_dev,
                MTL_SEL("respondsToSelector:"), family)
            && ((BOOL (*)(id, SEL, long))mtl_message)(mtl_dev, family, MTL_GPU_FAMILY_APPLE1);
    }
#endif
    if (!mtl_pipelines_make() || !mtl_states_make())
        return false;
    for (i = 0; i < MTL_MAX_SLOTS; i++)
    {
        mtl_slot_t *s = &mtl_slots[i];
        s->verts   = mtl_buffer_new(sizeof(hw_vertex_t) * HW_MAX_VERTS, &s->verts_map);
        s->indices = mtl_buffer_new(sizeof(unsigned) * HW_MAX_INDICES, &s->indices_map);
        s->consts  = mtl_buffer_new(MTL_CB_STRIDE * HW_MAX_CONSTS, &s->consts_map);
        if (!s->verts || !s->indices || !s->consts)
            return false;
    }
    mtl_ring = mtl_target_ring = 0;
    hw_gpu_poses = hw_gpu_lights = hw_gpu_particles = true;
    hw_can_grab  = 1;
    return true;
}

static void hwmtl_context_destroy(void)
{
    hw_render_context_lost();
    mtl_generation = 0;
    if (mtl_dev)
    {
        id pool = mtl_pool_new();
        if (mtl_if)
            mtl_if->set_texture(mtl_if->handle, NULL);
        mtl_resources_destroy();
        mtl_pool_drain(pool);
    }
    mtl_dev   = NULL;
    mtl_queue = NULL;
    mtl_if    = NULL;
}

static void hwmtl_context_reset(void)
{
    const struct retro_hw_render_interface *base = NULL;
    id pool;
    qboolean ok;

    if (mtl_dev)
        hwmtl_context_destroy();
    if (   !environ_cb(RETRO_ENVIRONMENT_GET_HW_RENDER_INTERFACE, (void *)&base)
        || !base || base->interface_type != RETRO_HW_RENDER_INTERFACE_METAL
        || base->interface_version < RETRO_HW_RENDER_INTERFACE_METAL_VERSION)
    {
        if (log_cb)
            log_cb(RETRO_LOG_ERROR, "hw-metal: no Metal render interface\n");
        return;
    }
    mtl_if    = (const struct retro_hw_render_interface_metal *)base;
    mtl_dev   = (id)mtl_if->device;
    mtl_queue = (id)mtl_if->command_queue;
    if (!mtl_dev || !mtl_queue)
    {
        mtl_dev = mtl_queue = NULL;
        mtl_if  = NULL;
        return;
    }

    pool = mtl_pool_new();
    ok   = mtl_resources_create();
    if (!ok)
        mtl_resources_destroy();
    mtl_pool_drain(pool);
    if (!ok)
    {
        if (log_cb)
            log_cb(RETRO_LOG_ERROR, "hw-metal: could not create resources\n");
        mtl_dev = mtl_queue = NULL;
        mtl_if  = NULL;
        return;
    }
    mtl_generation = ++mtl_counter;
    if (log_cb)
        log_cb(RETRO_LOG_INFO, "hw-metal: context up%s\n",
               mtl_tiled ? ", depth in tile memory" : "");
}

static qboolean hwmtl_init(void)
{
    if (!environ_cb)
        return false;
    memset(&mtl_hw, 0, sizeof(mtl_hw));
    mtl_hw.context_type    = RETRO_HW_CONTEXT_METAL;
    mtl_hw.context_reset   = hwmtl_context_reset;
    mtl_hw.context_destroy = hwmtl_context_destroy;
    /* The device stays when the frontend restarts its video. */
    mtl_hw.cache_context   = true;
    return environ_cb(RETRO_ENVIRONMENT_SET_HW_RENDER, &mtl_hw);
}

static void hwmtl_shutdown(void)
{
    if (mtl_dev)
    {
        id pool = mtl_pool_new();
        mtl_generation = 0;
        if (mtl_if)
            mtl_if->set_texture(mtl_if->handle, NULL);
        mtl_resources_destroy();
        mtl_pool_drain(pool);
    }
}

const hw_device_t hw_device_metal = {
    "metal", RHI_BACKEND_METAL, 1,
    hwmtl_init, hwmtl_shutdown, hwmtl_generation,
    hwmtl_tex_create, hwmtl_tex_upload, hwmtl_tex_destroy, hwmtl_tex_lend,
    hwmtl_vb_create, hwmtl_vb_destroy,
    hwmtl_frame_begin, hwmtl_frame_end,
    hwmtl_vb_lend, hwmtl_vb_done
};

#else /* !RHI_HAVE_METAL */

static qboolean hwmtl_init(void) { return false; }

const hw_device_t hw_device_metal = {
    "metal", RHI_BACKEND_METAL, 1,
    hwmtl_init, NULL, NULL, NULL, NULL, NULL, NULL, NULL, NULL, NULL
};

#endif
