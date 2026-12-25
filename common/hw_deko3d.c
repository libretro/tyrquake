/*
 * deko3d device of the hardware rasteriser (hw_render.h): Nintendo
 * Switch, and Switch 2 with drako3d, whose interface is the same.
 *
 * The device is the frontend's; the queue is the core's own.  The
 * library is the frontend's as well: its functions are referred to
 * weakly, and with a frontend that has none of them no context is asked
 * for.  It ends the process when it cannot allocate, so everything it is
 * given is allocated here.
 *
 * An image for each of the frontend's sync indices is drawn into and
 * handed over as it is, behind a fence.  What a frame is recorded with
 * comes from a ring of the core's own: the index stands still over frames
 * the frontend skips, and then says nothing of the core's work.
 *
 * Memory is one for the CPU and the GPU: vertices, indices, constants and
 * a level's static buffers are written where the GPU reads them.  Only
 * textures are copied, out of the slot's staging memory, as their texels
 * are laid out otherwise.
 *
 * There are no pipeline objects: a pipeline is a pair of shaders and a few
 * words of state in the frame's commands.  The shaders are DKSH, machine
 * code for the one GPU or the other (shaders/generated/dksh and dksh2).
 * The frontend has no temporal upscaler on this API: no motion vectors.
 */

#include "hw_render.h"
#include "quakedef.h"
#include "sys.h"

#ifdef RHI_HAVE_DEKO3D

#include <malloc.h>
#include <stddef.h>
#include <stdlib.h>
#include <string.h>

#include <libretro.h>
#include <libretro_deko3d.h>

#ifdef __SWITCH2__
#include "shaders/generated/dksh2/hw_vs.h"
#include "shaders/generated/dksh2/hw_model_vs.h"
#include "shaders/generated/dksh2/hw_particle_vs.h"
#include "shaders/generated/dksh2/hw_lit_fs.h"
#include "shaders/generated/dksh2/hw_world_fs.h"
#include "shaders/generated/dksh2/hw_light_fs.h"
#include "shaders/generated/dksh2/hw_phong_fs.h"
#include "shaders/generated/dksh2/hw_turb_fs.h"
#include "shaders/generated/dksh2/hw_sky_fs.h"
#include "shaders/generated/dksh2/hw_flat_fs.h"
#else
#include "shaders/generated/dksh/hw_vs.h"
#include "shaders/generated/dksh/hw_model_vs.h"
#include "shaders/generated/dksh/hw_particle_vs.h"
#include "shaders/generated/dksh/hw_lit_fs.h"
#include "shaders/generated/dksh/hw_world_fs.h"
#include "shaders/generated/dksh/hw_light_fs.h"
#include "shaders/generated/dksh/hw_phong_fs.h"
#include "shaders/generated/dksh/hw_turb_fs.h"
#include "shaders/generated/dksh/hw_sky_fs.h"
#include "shaders/generated/dksh/hw_flat_fs.h"
#endif

extern retro_environment_t environ_cb;
extern retro_log_printf_t  log_cb;

/* Every function of the library's that is called here */
#define DKR_LIBRARY(F) \
    F(dkCmdBufAddMemory) F(dkCmdBufBarrier) F(dkCmdBufBindBlendStates) \
    F(dkCmdBufBindColorState) F(dkCmdBufBindColorWriteState) \
    F(dkCmdBufBindDepthStencilState) F(dkCmdBufBindIdxBuffer) \
    F(dkCmdBufBindImageDescriptorSet) F(dkCmdBufBindRasterizerState) \
    F(dkCmdBufBindRenderTargets) F(dkCmdBufBindSamplerDescriptorSet) F(dkCmdBufBindShaders) \
    F(dkCmdBufBindTextures) F(dkCmdBufBindUniformBuffers) F(dkCmdBufBindVtxAttribState) \
    F(dkCmdBufBindVtxBufferState) F(dkCmdBufBindVtxBuffers) F(dkCmdBufClear) \
    F(dkCmdBufClearColor) F(dkCmdBufClearDepthStencil) F(dkCmdBufCopyBufferToImage) \
    F(dkCmdBufCopyImage) F(dkCmdBufCreate) F(dkCmdBufDestroy) F(dkCmdBufDrawIndexed) \
    F(dkCmdBufFinishList) F(dkCmdBufSetScissors) F(dkCmdBufSetViewports) F(dkFenceWait) \
    F(dkImageDescriptorInitialize) F(dkImageInitialize) F(dkImageLayoutGetAlignment) \
    F(dkImageLayoutGetSize) F(dkImageLayoutInitialize) F(dkMemBlockCreate) \
    F(dkMemBlockDestroy) F(dkMemBlockGetCpuAddr) F(dkMemBlockGetGpuAddr) F(dkQueueCreate) \
    F(dkQueueDestroy) F(dkQueueFlush) F(dkQueueIsInErrorState) F(dkQueueSignalFence) \
    F(dkQueueSubmitCommands) F(dkQueueWaitIdle) F(dkSamplerDescriptorInitialize) \
    F(dkShaderInitialize) F(dkShaderIsValid)

#pragma weak dkCmdBufAddMemory
#pragma weak dkCmdBufBarrier
#pragma weak dkCmdBufBindBlendStates
#pragma weak dkCmdBufBindColorState
#pragma weak dkCmdBufBindColorWriteState
#pragma weak dkCmdBufBindDepthStencilState
#pragma weak dkCmdBufBindIdxBuffer
#pragma weak dkCmdBufBindImageDescriptorSet
#pragma weak dkCmdBufBindRasterizerState
#pragma weak dkCmdBufBindRenderTargets
#pragma weak dkCmdBufBindSamplerDescriptorSet
#pragma weak dkCmdBufBindShaders
#pragma weak dkCmdBufBindTextures
#pragma weak dkCmdBufBindUniformBuffers
#pragma weak dkCmdBufBindVtxAttribState
#pragma weak dkCmdBufBindVtxBufferState
#pragma weak dkCmdBufBindVtxBuffers
#pragma weak dkCmdBufClear
#pragma weak dkCmdBufClearColor
#pragma weak dkCmdBufClearDepthStencil
#pragma weak dkCmdBufCopyBufferToImage
#pragma weak dkCmdBufCopyImage
#pragma weak dkCmdBufCreate
#pragma weak dkCmdBufDestroy
#pragma weak dkCmdBufDrawIndexed
#pragma weak dkCmdBufFinishList
#pragma weak dkCmdBufSetScissors
#pragma weak dkCmdBufSetViewports
#pragma weak dkFenceWait
#pragma weak dkImageDescriptorInitialize
#pragma weak dkImageInitialize
#pragma weak dkImageLayoutGetAlignment
#pragma weak dkImageLayoutGetSize
#pragma weak dkImageLayoutInitialize
#pragma weak dkMemBlockCreate
#pragma weak dkMemBlockDestroy
#pragma weak dkMemBlockGetCpuAddr
#pragma weak dkMemBlockGetGpuAddr
#pragma weak dkQueueCreate
#pragma weak dkQueueDestroy
#pragma weak dkQueueFlush
#pragma weak dkQueueIsInErrorState
#pragma weak dkQueueSignalFence
#pragma weak dkQueueSubmitCommands
#pragma weak dkQueueWaitIdle
#pragma weak dkSamplerDescriptorInitialize
#pragma weak dkShaderInitialize
#pragma weak dkShaderIsValid

#define DKR_ALIGN(v, a)  (((v) + ((a) - 1u)) & ~((unsigned)(a) - 1u))

#define DKR_MAX_SLOTS    4
#define DKR_MAX_TARGETS  8              /* sync indices there may be */
#define DKR_MAX_VBS      16
#define DKR_CB_STRIDE    DK_UNIFORM_BUF_ALIGNMENT
#define DKR_STAGING      (16u << 20)
#define DKR_MAX_STAGING  64
#define DKR_DESCRIPTORS  (HW_MAX_TEXTURES * 2)
/* No frame retires more: the descriptors, the vertex buffers, a target
 * and its depth */
#define DKR_MAX_GARBAGE  (DKR_DESCRIPTORS + 64)

/* A frame's commands.  The library ends the process when a command finds
 * no room, so room is made sure of first; the steps are what it reserves
 * for the calls of one at most. */
#define DKR_COMMANDS     (2u << 20)
#define DKR_MAX_COMMANDS 8
#define DKR_PASS_BYTES   2048u
#define DKR_DRAW_BYTES   1536u
#define DKR_COPY_BYTES   512u

/* Textures' memory: blocks they are placed in.  A level's are of a few
 * sizes, so what one leaves is kept by its size for the next; a block
 * with nothing left in it starts over. */
#define DKR_POOL         (16u << 20)
#define DKR_MAX_POOLS    64
#define DKR_MAX_HOLES    1024

typedef struct {
    DkMemBlock     block;
    void          *storage;
    unsigned char *cpu;
    DkGpuAddr      gpu;
} dkr_mem_t;

/* Where an image lies: in memory of its own, or in a pool */
typedef struct {
    dkr_mem_t mem;
    unsigned  pool;             /* 1 + its index, 0 with memory of its own */
    unsigned  offset, size;
} dkr_place_t;

typedef struct {
    dkr_mem_t mem;
    unsigned  live, used;
} dkr_pool_t;

typedef struct {
    unsigned pool, offset, size;
} dkr_hole_t;

typedef struct {
    DkImage        image;
    dkr_place_t    place;
    unsigned       descriptor;  /* 1 + its index, 0: no texture */
    unsigned short w, h;
    unsigned char  linear, levels;
} dkr_tex_t;

typedef struct {
    dkr_place_t place;
    unsigned    descriptor;
} dkr_garbage_t;

/* What a sync index owns, which the frontend may hold until the index
 * comes round again */
typedef struct {
    DkImage     image;
    dkr_place_t place;
    int         w, h;
} dkr_target_t;

/* What a frame is recorded with: written again only once its fence has
 * passed */
typedef struct {
    DkFence        fence;
    DkCmdBuf       cmd;
    dkr_mem_t      commands[DKR_MAX_COMMANDS];
    dkr_mem_t      verts, indices, consts;
    dkr_mem_t      staging[DKR_MAX_STAGING];
    dkr_garbage_t *garbage;
    unsigned       num_garbage;
    unsigned       command_chunk, command_used;
    unsigned       staging_chunk, staging_used;
    qboolean       flying;      /* submitted, not yet seen finished */
} dkr_slot_t;

static struct retro_hw_render_callback dkr_hw;
static const struct retro_hw_render_interface_deko3d *dkr_if;
static unsigned      dkr_generation, dkr_counter;

static DkQueue       dkr_queue;
static dkr_mem_t     dkr_code, dkr_descs;
static DkShader      dkr_vs[HW_IN_COUNT], dkr_fs[HW_FS_COUNT];
static dkr_pool_t    dkr_pools[DKR_MAX_POOLS];
static dkr_hole_t    dkr_holes[DKR_MAX_HOLES];
static unsigned      dkr_num_holes;
static dkr_tex_t     dkr_tex[HW_MAX_TEXTURES];
static unsigned short dkr_free_desc[DKR_DESCRIPTORS];
static unsigned      dkr_num_free_desc;
static dkr_mem_t     dkr_vbs[DKR_MAX_VBS];
static unsigned      dkr_vb_bytes[DKR_MAX_VBS];

static dkr_slot_t    dkr_slots[DKR_MAX_SLOTS];
static unsigned      dkr_num_slots, dkr_ring;
static dkr_slot_t   *dkr_cur;
static dkr_target_t  dkr_targets[DKR_MAX_TARGETS];
static dkr_target_t *dkr_target;        /* this frame's */
static dkr_target_t *dkr_shown;         /* the one handed over last */
static DkImage       dkr_depth;
static dkr_place_t   dkr_depth_place;
static int           dkr_depth_w, dkr_depth_h;
/* Retired outside a frame: the next frame takes them */
static dkr_garbage_t *dkr_orphans;
static unsigned      dkr_num_orphans;
/* This frame: whether it has begun to copy, and whether what its draws
 * read has changed */
static qboolean      dkr_copying, dkr_touched, dkr_full;

/* ---- memory ---- */

static qboolean dkr_mem_make(dkr_mem_t *m, unsigned size, uint32_t flags)
{
    DkMemBlockMaker mm;

    memset(m, 0, sizeof(*m));
    size       = DKR_ALIGN(size, DK_MEMBLOCK_ALIGNMENT);
    m->storage = memalign(DK_MEMBLOCK_ALIGNMENT, size);
    if (!m->storage)
        return false;
    dkMemBlockMakerDefaults(&mm, dkr_if->device, size);
    mm.flags   = flags | DkMemBlockFlags_GpuCached;
    mm.storage = m->storage;
    m->block   = dkMemBlockCreate(&mm);
    if (!m->block)
    {
        free(m->storage);
        m->storage = NULL;
        return false;
    }
    if (flags & DkMemBlockFlags_CpuAccessMask)
        m->cpu = (unsigned char *)dkMemBlockGetCpuAddr(m->block);
    m->gpu = dkMemBlockGetGpuAddr(m->block);
    return true;
}

/* Memory the CPU writes and the GPU reads in place */
static qboolean dkr_buffer_make(dkr_mem_t *m, unsigned size)
{
    return dkr_mem_make(m, size, DkMemBlockFlags_CpuUncached);
}

static void dkr_mem_free(dkr_mem_t *m)
{
    if (m->block)
        dkMemBlockDestroy(m->block);
    free(m->storage);
    memset(m, 0, sizeof(*m));
}

static qboolean dkr_pool_take(dkr_place_t *p, unsigned size, unsigned align)
{
    unsigned i;

    if (size > DKR_POOL / 4)
        return false;
    for (i = 0; i < dkr_num_holes; i++)
    {
        const dkr_hole_t *h = &dkr_holes[i];
        if (h->size == size && !(h->offset % align))
        {
            p->pool   = h->pool + 1;
            p->offset = h->offset;
            p->size   = size;
            dkr_pools[h->pool].live++;
            dkr_holes[i] = dkr_holes[--dkr_num_holes];
            return true;
        }
    }
    for (i = 0; i < DKR_MAX_POOLS; i++)
    {
        dkr_pool_t *b = &dkr_pools[i];
        unsigned at;
        if (!b->mem.block)
        {
            if (!dkr_mem_make(&b->mem, DKR_POOL, DkMemBlockFlags_Image))
                return false;
            b->used = b->live = 0;
        }
        at = DKR_ALIGN(b->used, align);
        if (at + size > DKR_POOL)
            continue;
        b->used   = at + size;
        b->live++;
        p->pool   = i + 1;
        p->offset = at;
        p->size   = size;
        return true;
    }
    return false;
}

static void dkr_place_free(dkr_place_t *p)
{
    unsigned i;

    if (p->pool)
    {
        dkr_pool_t *b = &dkr_pools[p->pool - 1];
        if (--b->live)
        {
            /* With no room to note it, it is lost until the pool is empty. */
            if (dkr_num_holes < DKR_MAX_HOLES)
            {
                dkr_hole_t *h = &dkr_holes[dkr_num_holes++];
                h->pool   = p->pool - 1;
                h->offset = p->offset;
                h->size   = p->size;
            }
        }
        else
        {
            b->used = 0;
            for (i = 0; i < dkr_num_holes; )
            {
                if (dkr_holes[i].pool == p->pool - 1)
                    dkr_holes[i] = dkr_holes[--dkr_num_holes];
                else
                    i++;
            }
        }
    }
    dkr_mem_free(&p->mem);
    memset(p, 0, sizeof(*p));
}

static qboolean dkr_image_make(DkImage *image, dkr_place_t *p, DkImageFormat format,
                               int w, int h, int levels, uint32_t flags, qboolean pooled)
{
    DkImageLayoutMaker lm;
    DkImageLayout layout;
    unsigned size;

    memset(p, 0, sizeof(*p));
    dkImageLayoutMakerDefaults(&lm, dkr_if->device);
    lm.flags         = flags;
    lm.format        = format;
    lm.dimensions[0] = (uint32_t)w;
    lm.dimensions[1] = (uint32_t)h;
    lm.mipLevels     = (uint32_t)levels;
    dkImageLayoutInitialize(&layout, &lm);
    size = (unsigned)dkImageLayoutGetSize(&layout);
    if (pooled && dkr_pool_take(p, size, dkImageLayoutGetAlignment(&layout)))
        dkImageInitialize(image, &layout, dkr_pools[p->pool - 1].mem.block, p->offset);
    else
    {
        if (!dkr_mem_make(&p->mem, size, DkMemBlockFlags_Image))
            return false;
        dkImageInitialize(image, &layout, p->mem.block, 0);
    }
    return true;
}

static void dkr_garbage_free(dkr_garbage_t *g, unsigned *count)
{
    unsigned i;
    for (i = 0; i < *count; i++)
    {
        dkr_place_free(&g[i].place);
        if (g[i].descriptor)
            dkr_free_desc[dkr_num_free_desc++] = (unsigned short)g[i].descriptor;
    }
    *count = 0;
}

/* Let go of when this frame's fence has passed: the frames handed over
 * before it may still read it. */
static void dkr_retire(dkr_place_t *p, unsigned descriptor)
{
    dkr_garbage_t *g;

    if (dkr_cur && dkr_cur->num_garbage < DKR_MAX_GARBAGE)
        g = &dkr_cur->garbage[dkr_cur->num_garbage++];
    else if (dkr_num_orphans < DKR_MAX_GARBAGE)
        g = &dkr_orphans[dkr_num_orphans++];
    else
        return;                 /* (there are not that many things to retire) */
    g->place      = *p;
    g->descriptor = descriptor;
    memset(p, 0, sizeof(*p));
}

/* ---- a frame's commands and staging memory ---- */

/* Whether bytes more of commands can be recorded: in the chunk there is or
 * in the slot's next, which is kept once a frame has needed it. */
static qboolean dkr_room(unsigned bytes)
{
    dkr_slot_t *s = dkr_cur;

    if (s->command_used + bytes > DKR_COMMANDS)
    {
        dkr_mem_t *m = &s->commands[s->command_chunk + 1];
        if (   dkr_full || s->command_chunk + 1 >= DKR_MAX_COMMANDS
            || (!m->block && !dkr_buffer_make(m, DKR_COMMANDS)))
        {
            dkr_full = true;
            return false;
        }
        s->command_chunk++;
        s->command_used = 0;
        dkCmdBufAddMemory(s->cmd, m->block, 0, DKR_COMMANDS);
    }
    s->command_used += bytes;
    return true;
}

/* Memory for a copy of this frame's; a level's textures take more chunks
 * than the one a frame of play does, and they are kept. */
static unsigned char *dkr_stage(unsigned size, DkGpuAddr *gpu)
{
    dkr_slot_t *s = dkr_cur;
    unsigned char *p;

    size = DKR_ALIGN(size, 64);
    if (size > DKR_STAGING)
        return NULL;
    if (s->staging_used + size > DKR_STAGING)
    {
        dkr_mem_t *m = &s->staging[s->staging_chunk + 1];
        if (   s->staging_chunk + 1 >= DKR_MAX_STAGING
            || (!m->block && !dkr_buffer_make(m, DKR_STAGING)))
            return NULL;
        s->staging_chunk++;
        s->staging_used = 0;
    }
    p    = s->staging[s->staging_chunk].cpu + s->staging_used;
    *gpu = s->staging[s->staging_chunk].gpu + s->staging_used;
    s->staging_used += size;
    return p;
}

/* ---- textures ---- */

static int hwdk_tex_create(int w, int h, int levels, unsigned flags)
{
    DkImageDescriptor *set = (DkImageDescriptor *)(void *)
        (dkr_descs.cpu + HW_SAMPLER_COUNT * sizeof(DkSamplerDescriptor));
    DkImageView view;
    dkr_tex_t *t;
    int i;

    if (!dkr_cur || !dkr_num_free_desc)
        return -1;
    for (i = 0; i < HW_MAX_TEXTURES; i++)
        if (!dkr_tex[i].descriptor)
            break;
    if (i == HW_MAX_TEXTURES)
        return -1;
    t = &dkr_tex[i];
    if (!dkr_image_make(&t->image, &t->place, DkImageFormat_RGBA8_Unorm, w, h, levels, 0, true))
        return -1;
    t->descriptor = dkr_free_desc[--dkr_num_free_desc];
    t->linear     = (flags & HW_TEX_LINEAR_CLAMP) ? 1 : 0;
    t->levels     = (unsigned char)levels;
    t->w          = (unsigned short)w;
    t->h          = (unsigned short)h;
    dkImageViewDefaults(&view, &t->image);
    dkImageDescriptorInitialize(&set[t->descriptor - 1], &view, false, false);
    dkr_touched   = true;
    return i;
}

/* Staging memory for a w by h block of a texture's level, with the copy out
 * of it recorded: the GPU reads the memory when the list runs, so it is
 * written any time before the frame is submitted. */
static unsigned char *dkr_tex_block(int tex, int level, int x, int y, int w, int h)
{
    DkCopyBuf from;
    DkImageView view;
    DkImageRect rect;
    unsigned char *p;

    if (   !dkr_cur || tex < 0 || tex >= HW_MAX_TEXTURES || !dkr_tex[tex].descriptor
        || w <= 0 || h <= 0)
        return NULL;
    p = dkr_stage((unsigned)w * (unsigned)h * 4, &from.addr);
    if (!p || !dkr_room(DKR_COPY_BYTES))
        return NULL;
    if (!dkr_copying)
    {
        /* The copy engine runs beside the 3D engine: the frames before are
         * through with what they sample first. */
        dkCmdBufBarrier(dkr_cur->cmd, DkBarrier_Full, 0);
        dkr_copying = dkr_touched = true;
    }
    from.rowLength      = 0;
    from.imageHeight    = 0;
    dkImageViewDefaults(&view, &dkr_tex[tex].image);
    view.mipLevelOffset = (uint8_t)level;
    rect.x      = (uint32_t)x;
    rect.y      = (uint32_t)y;
    rect.z      = 0;
    rect.width  = (uint32_t)w;
    rect.height = (uint32_t)h;
    rect.depth  = 1;
    dkCmdBufCopyBufferToImage(dkr_cur->cmd, &from, &view, &rect, 0);
    return p;
}

static void hwdk_tex_upload(int tex, int level, int x, int y, int w, int h,
                            const unsigned char *rgba, int pitch)
{
    unsigned char *p = dkr_tex_block(tex, level, x, y, w, h);
    int row;

    if (!p)
        return;
    for (row = 0; row < h; row++)
        memcpy(p + (size_t)row * w * 4, rgba + (size_t)row * pitch, (size_t)w * 4);
}

static unsigned char *hwdk_tex_lend(int tex, int x, int y, int w, int h, int *pitch)
{
    *pitch = w * 4;
    return dkr_tex_block(tex, 0, x, y, w, h);
}

static void hwdk_tex_destroy(int tex)
{
    if (tex < 0 || tex >= HW_MAX_TEXTURES || !dkr_tex[tex].descriptor)
        return;
    dkr_retire(&dkr_tex[tex].place, dkr_tex[tex].descriptor);
    memset(&dkr_tex[tex], 0, sizeof(dkr_tex[tex]));
}

/* ---- static vertex buffers ---- */

static hw_vertex_t *hwdk_vb_lend(unsigned count, int *vb)
{
    int i;

    if (!dkr_cur || !count)
        return NULL;
    for (i = 0; i < DKR_MAX_VBS; i++)
        if (!dkr_vbs[i].block)
            break;
    if (i == DKR_MAX_VBS || !dkr_buffer_make(&dkr_vbs[i], count * (unsigned)sizeof(hw_vertex_t)))
        return NULL;
    dkr_vb_bytes[i] = count * (unsigned)sizeof(hw_vertex_t);
    *vb = i;
    return (hw_vertex_t *)(void *)dkr_vbs[i].cpu;
}

/* It was built where the GPU reads it. */
static int hwdk_vb_done(int vb, unsigned used)
{
    (void)used;
    return vb >= 0 && vb < DKR_MAX_VBS && dkr_vbs[vb].block ? vb : -1;
}

static int hwdk_vb_create(const hw_vertex_t *v, unsigned count)
{
    int vb = -1;
    hw_vertex_t *dst = hwdk_vb_lend(count, &vb);
    if (!dst)
        return -1;
    memcpy(dst, v, (size_t)count * sizeof(*v));
    return vb;
}

static void hwdk_vb_destroy(int vb)
{
    dkr_place_t p;

    if (vb < 0 || vb >= DKR_MAX_VBS || !dkr_vbs[vb].block)
        return;
    memset(&p, 0, sizeof(p));
    p.mem = dkr_vbs[vb];
    dkr_retire(&p, 0);
    memset(&dkr_vbs[vb], 0, sizeof(dkr_vbs[vb]));
}

/* ---- the frame ---- */

/* The picture is drawn into, then read by the frontend's 2D engine. */
static qboolean dkr_target_make(dkr_target_t *t, int w, int h)
{
    if (dkr_shown == t)
    {
        /* The frontend shows it again until it is given another: not once
         * its memory has gone. */
        dkr_if->set_image(dkr_if->handle, NULL, NULL);
        dkr_shown = NULL;
    }
    if (t->w)
        dkr_retire(&t->place, 0);
    t->w = t->h = 0;
    if (!dkr_image_make(&t->image, &t->place, DkImageFormat_RGBA8_Unorm, w, h, 1,
                        DkImageFlags_UsageRender | DkImageFlags_Usage2DEngine, false))
        return false;
    t->w = w;
    t->h = h;
    return true;
}

/* One for all frames: they are drawn one after the other. */
static qboolean dkr_depth_make(int w, int h)
{
    if (dkr_depth_w)
        dkr_retire(&dkr_depth_place, 0);
    dkr_depth_w = dkr_depth_h = 0;
    if (!dkr_image_make(&dkr_depth, &dkr_depth_place, DkImageFormat_ZF32, w, h, 1,
                        DkImageFlags_UsageRender | DkImageFlags_HwCompression, false))
        return false;
    dkr_depth_w = w;
    dkr_depth_h = h;
    return true;
}

/* What was recorded goes to the GPU, and the slot is its until the fence
 * has passed. */
static void dkr_send(void)
{
    dkr_slot_t *s = dkr_cur;

    dkQueueSubmitCommands(dkr_queue, dkCmdBufFinishList(s->cmd));
    dkQueueSignalFence(dkr_queue, &s->fence, true);
    dkQueueFlush(dkr_queue);
    s->flying = true;
    dkr_cur   = NULL;
}

/* The pass a frame's draws are in, also where there are none */
static void dkr_pass(int w, int h)
{
    static const float clear[4] = { 0.0f, 0.0f, 0.0f, 1.0f };
    DkCmdBuf cmd = dkr_cur->cmd;
    DkImageView color, depth;
    const DkImageView *colors[1];
    DkColorWriteState writes;
    DkViewport vp;
    DkScissor sc;

    if (dkr_touched)
        dkCmdBufBarrier(cmd, DkBarrier_Full,
                        DkInvalidateFlags_Image | DkInvalidateFlags_Descriptors);
    dkImageViewDefaults(&color, &dkr_target->image);
    dkImageViewDefaults(&depth, &dkr_depth);
    colors[0] = &color;
    dkCmdBufBindRenderTargets(cmd, colors, 1, &depth);
    vp.x      = 0.0f;
    vp.y      = 0.0f;
    vp.width  = (float)w;
    vp.height = (float)h;
    vp.near   = 0.0f;
    vp.far    = 1.0f;
    dkCmdBufSetViewports(cmd, 0, &vp, 1);
    sc.x      = 0;
    sc.y      = 0;
    sc.width  = (uint32_t)w;
    sc.height = (uint32_t)h;
    dkCmdBufSetScissors(cmd, 0, &sc, 1);
    dkColorWriteStateDefaults(&writes);
    dkCmdBufBindColorWriteState(cmd, &writes);
    dkCmdBufClearColor(cmd, 0, DkColorMask_RGBA, clear);
    dkCmdBufClearDepthStencil(cmd, true, 1.0f, 0, 0);
    /* The picture's alpha stays the 1 it was cleared to. */
    dkColorWriteStateSetMask(&writes, 0, DkColorMask_R | DkColorMask_G | DkColorMask_B);
    dkCmdBufBindColorWriteState(cmd, &writes);

    dkCmdBufBindSamplerDescriptorSet(cmd, dkr_descs.gpu, HW_SAMPLER_COUNT);
    dkCmdBufBindImageDescriptorSet(cmd,
            dkr_descs.gpu + HW_SAMPLER_COUNT * sizeof(DkSamplerDescriptor), DKR_DESCRIPTORS);
    dkCmdBufBindIdxBuffer(cmd, DkIdxFormat_Uint32, dkr_cur->indices.gpu);
}

static qboolean hwdk_frame_begin(int *pw, int *ph, hw_frame_t *frame)
{
    dkr_slot_t *s = NULL;
    unsigned index;

    dkr_cur = NULL;
    if (!dkr_generation || dkQueueIsInErrorState(dkr_queue))
        return false;

    /* The slots go round in the core's own order.  One the GPU has not
     * finished is not touched: the frame is skipped, never waited for. */
    s = &dkr_slots[dkr_ring % dkr_num_slots];
    if (s->flying && dkFenceWait(&s->fence, 0) != DkResult_Success)
        return false;
    s->flying = false;
    index = dkr_if->get_sync_index(dkr_if->handle);
    if (index >= DKR_MAX_TARGETS)
        return false;
    dkr_ring++;

    dkr_garbage_free(s->garbage, &s->num_garbage);
    dkCmdBufClear(s->cmd);
    dkCmdBufAddMemory(s->cmd, s->commands[0].block, 0, DKR_COMMANDS);
    s->command_chunk = s->command_used = 0;
    s->staging_chunk = s->staging_used = 0;
    dkr_cur     = s;
    dkr_copying = dkr_touched = dkr_full = false;
    while (dkr_num_orphans)
        s->garbage[s->num_garbage++] = dkr_orphans[--dkr_num_orphans];

    dkr_target = &dkr_targets[index];
    if (   ((dkr_target->w != *pw || dkr_target->h != *ph) && !dkr_target_make(dkr_target, *pw, *ph))
        || ((dkr_depth_w != *pw || dkr_depth_h != *ph) && !dkr_depth_make(*pw, *ph)))
    {
        /* What it was given to let go of may still be read: it goes with
         * the fence of a frame that draws nothing. */
        dkr_room(DKR_COPY_BYTES);
        dkCmdBufBarrier(s->cmd, DkBarrier_Full, 0);
        dkr_send();
        return false;
    }

    frame->verts         = (hw_vertex_t *)(void *)s->verts.cpu;
    frame->indices       = (unsigned *)(void *)s->indices.cpu;
    frame->consts        = (hw_consts_t *)(void *)s->consts.cpu;
    frame->consts_stride = DKR_CB_STRIDE;
    return true;
}

/* What the vertex shaders read */
typedef struct {
    unsigned         num_attribs, num_buffers;
    DkVtxAttribState attribs[5];
    DkVtxBufferState buffers[3];
} dkr_layout_t;

static const dkr_layout_t dkr_layouts[HW_IN_COUNT] = {
    {
        4, 1,
        {
            { 0, 0, offsetof(hw_vertex_t, pos),   DkVtxAttribSize_3x32, DkVtxAttribType_Float, 0 },
            { 0, 0, offsetof(hw_vertex_t, st),    DkVtxAttribSize_2x32, DkVtxAttribType_Float, 0 },
            { 0, 0, offsetof(hw_vertex_t, lm),    DkVtxAttribSize_2x32, DkVtxAttribType_Float, 0 },
            { 0, 0, offsetof(hw_vertex_t, color), DkVtxAttribSize_4x8,  DkVtxAttribType_Unorm, 0 }
        },
        { { sizeof(hw_vertex_t), 0 } }
    },
    {
        /* texture coordinates, then the two poses */
        5, 3,
        {
            { 0, 0, 0,                          DkVtxAttribSize_2x32, DkVtxAttribType_Float, 0 },
            { 1, 0, offsetof(hw_pose_t, pos),    DkVtxAttribSize_4x8,  DkVtxAttribType_Unorm, 0 },
            { 1, 0, offsetof(hw_pose_t, normal), DkVtxAttribSize_4x8,  DkVtxAttribType_Unorm, 0 },
            { 2, 0, offsetof(hw_pose_t, pos),    DkVtxAttribSize_4x8,  DkVtxAttribType_Unorm, 0 },
            { 2, 0, offsetof(hw_pose_t, normal), DkVtxAttribSize_4x8,  DkVtxAttribType_Unorm, 0 }
        },
        { { 2 * sizeof(float), 0 }, { sizeof(hw_pose_t), 0 }, { sizeof(hw_pose_t), 0 } }
    },
    {
        /* the corners, and a particle for each instance */
        3, 2,
        {
            { 0, 0, 0,                              DkVtxAttribSize_2x32, DkVtxAttribType_Float, 0 },
            { 1, 0, offsetof(hw_particle_t, pos),   DkVtxAttribSize_3x32, DkVtxAttribType_Float, 0 },
            { 1, 0, offsetof(hw_particle_t, color), DkVtxAttribSize_4x8,  DkVtxAttribType_Unorm, 0 }
        },
        { { 2 * sizeof(float), 0 }, { sizeof(hw_particle_t), 1 } }
    }
};

/* What a pipeline changes of the one before it, was, NULL for the first */
static void dkr_bind_pipe(const hw_pipe_desc_t *p, const hw_pipe_desc_t *was)
{
    DkCmdBuf cmd = dkr_cur->cmd;

    if (!was || p->fs != was->fs || p->input != was->input)
    {
        DkShader const *both[2];
        both[0] = &dkr_vs[p->input];
        both[1] = &dkr_fs[p->fs];
        dkCmdBufBindShaders(cmd, DkStageFlag_GraphicsMask, both, 2);
    }
    if (!was || p->input != was->input)
    {
        const dkr_layout_t *l = &dkr_layouts[p->input];
        dkCmdBufBindVtxAttribState(cmd, l->attribs, l->num_attribs);
        dkCmdBufBindVtxBufferState(cmd, l->buffers, l->num_buffers);
    }
    if (!was || p->cull != was->cull)
    {
        DkRasterizerState rs;
        dkRasterizerStateDefaults(&rs);
        rs.cullMode  = p->cull ? DkFace_Back : DkFace_None;
        rs.frontFace = DkFrontFace_CW;
        dkCmdBufBindRasterizerState(cmd, &rs);
    }
    if (!was || p->blend != was->blend)
    {
        DkColorState cs;
        dkColorStateDefaults(&cs);
        dkColorStateSetBlendEnable(&cs, 0, p->blend != 0);
        dkCmdBufBindColorState(cmd, &cs);
        if (p->blend)
        {
            DkBlendState bs;
            dkBlendStateDefaults(&bs);
            dkBlendStateSetFactors(&bs, DkBlendFactor_SrcAlpha,
                                   p->blend == 2 ? DkBlendFactor_One : DkBlendFactor_InvSrcAlpha,
                                   DkBlendFactor_SrcAlpha, DkBlendFactor_InvSrcAlpha);
            dkCmdBufBindBlendStates(cmd, 0, &bs, 1);
        }
    }
    if (!was || p->depth_test != was->depth_test || p->depth_write != was->depth_write)
    {
        DkDepthStencilState ds;
        dkDepthStencilStateDefaults(&ds);
        ds.depthTestEnable  = p->depth_test ? 1 : 0;
        ds.depthWriteEnable = p->depth_write ? 1 : 0;
        ds.depthCompareOp   = DkCompareOp_Lequal;
        dkCmdBufBindDepthStencilState(cmd, &ds);
    }
}

/* Binds what a draw reads its vertices from; *cur is the buffer that is
 * bound now, -2 for none that another draw could go on with. */
static void dkr_bind_vertices(const hw_draw_t *d, int *cur)
{
    const dkr_slot_t *s = dkr_cur;
    const int input     = hw_pipe_desc[d->pipe].input;
    DkBufExtents from[3];

    if (input == HW_IN_POSES)
    {
        const DkGpuAddr at = dkr_vbs[d->vb].gpu;
        from[0].addr = at + d->st;
        from[0].size = d->verts * 2 * (uint32_t)sizeof(float);
        from[1].addr = at + d->pose[0];
        from[1].size = d->verts * (uint32_t)sizeof(hw_pose_t);
        from[2].addr = at + d->pose[1];
        from[2].size = from[1].size;
        dkCmdBufBindVtxBuffers(s->cmd, 0, from, 3);
        *cur = -2;
    }
    else if (input == HW_IN_PARTICLES)
    {
        from[0].addr = s->verts.gpu + d->st;
        from[0].size = d->verts * 2 * (uint32_t)sizeof(float);
        from[1].addr = s->verts.gpu + d->pose[0];
        from[1].size = d->instances * (uint32_t)sizeof(hw_particle_t);
        dkCmdBufBindVtxBuffers(s->cmd, 0, from, 2);
        *cur = -2;
    }
    else if (d->vb != *cur)
    {
        const qboolean stream = d->vb == HW_VB_STREAM;
        from[0].addr = stream ? s->verts.gpu : dkr_vbs[d->vb].gpu;
        from[0].size = stream ? HW_MAX_VERTS * (uint32_t)sizeof(hw_vertex_t) : dkr_vb_bytes[d->vb];
        dkCmdBufBindVtxBuffers(s->cmd, 0, from, 1);
        *cur = d->vb;
    }
}

/* The picture so far into a texture of its size, by the copy engine */
static void dkr_grab(const dkr_tex_t *to, int w, int h)
{
    DkCmdBuf cmd = dkr_cur->cmd;
    DkImageView src, dst;
    DkImageRect rect;

    if (to->w != w || to->h != h)
        return;
    dkImageViewDefaults(&src, &dkr_target->image);
    dkImageViewDefaults(&dst, &to->image);
    memset(&rect, 0, sizeof(rect));
    rect.width  = (uint32_t)w;
    rect.height = (uint32_t)h;
    rect.depth  = 1;
    dkCmdBufBarrier(cmd, DkBarrier_Full, 0);
    dkCmdBufCopyImage(cmd, &src, &rect, &dst, &rect, 0);
    dkCmdBufBarrier(cmd, DkBarrier_Full, DkInvalidateFlags_Image);
}

static void hwdk_frame_end(const hw_draw_t *draws, unsigned num_draws,
                           unsigned num_verts, unsigned num_indices,
                           unsigned num_consts, const int *scissor)
{
    dkr_slot_t *s = dkr_cur;
    struct retro_deko3d_image out;
    DkScissor rects[2];
    const hw_pipe_desc_t *cur_pipe = NULL;
    int cur_vb = -2, cur_sc = 0, w, h, x1, y1;
    unsigned cur_consts = ~0u, i;
    DkResHandle bound[2];

    (void)num_verts;
    (void)num_indices;
    (void)num_consts;
    if (!s)
        return;
    w = dkr_target->w;
    h = dkr_target->h;
    /* (there is room: a frame's copies leave some, or it is full) */
    if (dkr_room(DKR_PASS_BYTES))
        dkr_pass(w, h);

    rects[0].x      = rects[0].y = 0;
    rects[0].width  = (uint32_t)w;
    rects[0].height = (uint32_t)h;
    x1 = scissor[0] + scissor[2] > w ? w : scissor[0] + scissor[2];
    y1 = scissor[1] + scissor[3] > h ? h : scissor[1] + scissor[3];
    rects[1].x      = (uint32_t)(scissor[0] < 0 ? 0 : scissor[0]);
    rects[1].y      = (uint32_t)(scissor[1] < 0 ? 0 : scissor[1]);
    rects[1].width  = x1 > (int)rects[1].x ? (uint32_t)x1 - rects[1].x : 0;
    rects[1].height = y1 > (int)rects[1].y ? (uint32_t)y1 - rects[1].y : 0;
    bound[0] = bound[1] = ~(DkResHandle)0;

    for (i = 0; i < num_draws; i++)
    {
        const hw_draw_t *d = &draws[i];
        const int sc = (d->flags & HW_DRAW_SCISSOR) ? 1 : 0;
        const dkr_tex_t *t[2];
        DkResHandle tex[2];

        if (d->tex0 < 0 || d->tex1 < 0 || !dkr_tex[d->tex0].descriptor || !dkr_tex[d->tex1].descriptor)
            continue;
        if (d->vb != HW_VB_STREAM && (d->vb < 0 || !dkr_vbs[d->vb].block))
            continue;
        if (sc && (!rects[1].width || !rects[1].height))
            continue;
        if (!dkr_room(DKR_DRAW_BYTES))
            break;
        t[0] = &dkr_tex[d->tex0];
        t[1] = &dkr_tex[d->tex1];
        if (d->flags & HW_DRAW_GRAB)
            dkr_grab(t[0], w, h);
        if (cur_pipe != &hw_pipe_desc[d->pipe])
        {
            dkr_bind_pipe(&hw_pipe_desc[d->pipe], cur_pipe);
            cur_pipe = &hw_pipe_desc[d->pipe];
        }
        if (sc != cur_sc)
        {
            dkCmdBufSetScissors(s->cmd, 0, &rects[sc], 1);
            cur_sc = sc;
        }
        dkr_bind_vertices(d, &cur_vb);
        if (d->consts != cur_consts)
        {
            DkBufExtents ub;
            ub.addr = s->consts.gpu + d->consts * DKR_CB_STRIDE;
            ub.size = DKR_CB_STRIDE;
            dkCmdBufBindUniformBuffers(s->cmd, DkStage_Vertex, 0, &ub, 1);
            dkCmdBufBindUniformBuffers(s->cmd, DkStage_Fragment, 0, &ub, 1);
            cur_consts = d->consts;
        }
        tex[0] = dkMakeTextureHandle(t[0]->descriptor - 1,
                                     (uint32_t)HW_SAMPLER(t[0]->levels, t[0]->linear));
        tex[1] = dkMakeTextureHandle(t[1]->descriptor - 1,
                                     (uint32_t)HW_SAMPLER(t[1]->levels, t[1]->linear));
        if (tex[0] != bound[0] || tex[1] != bound[1])
        {
            /* the shaders' bindings 1 and 2 */
            dkCmdBufBindTextures(s->cmd, DkStage_Fragment, 1, tex, 2);
            bound[0] = tex[0];
            bound[1] = tex[1];
        }
        dkCmdBufDrawIndexed(s->cmd, DkPrimitive_Triangles, d->count, d->instances, d->first, 0, 0);
    }
    dkr_send();

    out.image        = &dkr_target->image;
    out.x            = out.y = 0;
    out.width        = out.image_width  = (unsigned)w;
    out.height       = out.image_height = (unsigned)h;
    dkr_if->set_image(dkr_if->handle, &out, &s->fence);
    dkr_shown = dkr_target;
}

static unsigned hwdk_generation(void)
{
    return dkr_generation;
}

/* ---- the context ---- */

static void dkr_resources_destroy(void)
{
    unsigned i, k;

    /* Teardown is the one place the GPU is waited for, the frontend's
     * reading included. */
    dkr_if->set_image(dkr_if->handle, NULL, NULL);
    dkr_if->wait_sync_index(dkr_if->handle);
    if (dkr_queue)
        dkQueueWaitIdle(dkr_queue);
    dkr_cur = NULL;
    for (i = 0; i < DKR_MAX_SLOTS; i++)
    {
        dkr_slot_t *s = &dkr_slots[i];
        if (s->garbage)
            dkr_garbage_free(s->garbage, &s->num_garbage);
        free(s->garbage);
        if (s->cmd)
            dkCmdBufDestroy(s->cmd);
        for (k = 0; k < DKR_MAX_COMMANDS; k++)
            dkr_mem_free(&s->commands[k]);
        for (k = 0; k < DKR_MAX_STAGING; k++)
            dkr_mem_free(&s->staging[k]);
        dkr_mem_free(&s->verts);
        dkr_mem_free(&s->indices);
        dkr_mem_free(&s->consts);
    }
    if (dkr_orphans)
        dkr_garbage_free(dkr_orphans, &dkr_num_orphans);
    free(dkr_orphans);
    dkr_orphans = NULL;
    for (i = 0; i < HW_MAX_TEXTURES; i++)
        if (dkr_tex[i].descriptor)
            dkr_place_free(&dkr_tex[i].place);
    for (i = 0; i < DKR_MAX_VBS; i++)
        dkr_mem_free(&dkr_vbs[i]);
    for (i = 0; i < DKR_MAX_TARGETS; i++)
        if (dkr_targets[i].w)
            dkr_place_free(&dkr_targets[i].place);
    if (dkr_depth_w)
        dkr_place_free(&dkr_depth_place);
    dkr_depth_w = dkr_depth_h = 0;
    for (i = 0; i < DKR_MAX_POOLS; i++)
        dkr_mem_free(&dkr_pools[i].mem);
    if (dkr_queue)
        dkQueueDestroy(dkr_queue);
    dkr_queue = NULL;
    dkr_mem_free(&dkr_code);
    dkr_mem_free(&dkr_descs);
    memset(dkr_slots, 0, sizeof(dkr_slots));
    memset(dkr_tex, 0, sizeof(dkr_tex));
    memset(dkr_targets, 0, sizeof(dkr_targets));
    memset(dkr_pools, 0, sizeof(dkr_pools));
    dkr_num_holes = dkr_num_free_desc = 0;
    dkr_target = dkr_shown = NULL;
}

/* The code goes into the block the GPU runs it from; what the library reads
 * of a module, its first part, stays where it is. */
static qboolean dkr_shader_make(DkShader *out, const unsigned int *dksh, unsigned *at)
{
    DkShaderMaker sm;

    memcpy(dkr_code.cpu + *at, dksh + dksh[2] / 4, dksh[3]);
    dkShaderMakerDefaults(&sm, dkr_code.block, *at);
    sm.control = dksh;
    dkShaderInitialize(out, &sm);
    *at += DKR_ALIGN(dksh[3], DK_SHADER_CODE_ALIGNMENT);
    return dkShaderIsValid(out);
}

static qboolean dkr_shaders_make(void)
{
    const unsigned int *vs[HW_IN_COUNT], *fs[HW_FS_COUNT];
    unsigned size = DK_SHADER_CODE_UNUSABLE_SIZE, at = 0, i;

    vs[HW_IN_VERTEX]    = dksh_hw_vs;
    vs[HW_IN_POSES]     = dksh_hw_model_vs;
    vs[HW_IN_PARTICLES] = dksh_hw_particle_vs;
    fs[HW_FS_LIT]       = dksh_hw_lit_fs;
    fs[HW_FS_TURB]      = dksh_hw_turb_fs;
    fs[HW_FS_SKY]       = dksh_hw_sky_fs;
    fs[HW_FS_FLAT]      = dksh_hw_flat_fs;
    fs[HW_FS_WORLD]     = dksh_hw_world_fs;
    fs[HW_FS_LIGHT]     = dksh_hw_light_fs;
    fs[HW_FS_PHONG]     = dksh_hw_phong_fs;
    for (i = 0; i < HW_IN_COUNT; i++)
        size += DKR_ALIGN(vs[i][3], DK_SHADER_CODE_ALIGNMENT);
    for (i = 0; i < HW_FS_COUNT; i++)
        size += DKR_ALIGN(fs[i][3], DK_SHADER_CODE_ALIGNMENT);
    if (!dkr_mem_make(&dkr_code, size, DkMemBlockFlags_CpuUncached | DkMemBlockFlags_Code))
        return false;
    for (i = 0; i < HW_IN_COUNT; i++)
        if (!dkr_shader_make(&dkr_vs[i], vs[i], &at))
            return false;
    for (i = 0; i < HW_FS_COUNT; i++)
        if (!dkr_shader_make(&dkr_fs[i], fs[i], &at))
            return false;
    return true;
}

static void dkr_sampler_make(unsigned i, DkFilter filter, DkMipFilter mips, DkWrapMode wrap)
{
    DkSampler sm;

    dkSamplerDefaults(&sm);
    sm.minFilter   = sm.magFilter = filter;
    sm.mipFilter   = mips;
    sm.wrapMode[0] = sm.wrapMode[1] = sm.wrapMode[2] = wrap;
    dkSamplerDescriptorInitialize((DkSamplerDescriptor *)(void *)dkr_descs.cpu + i, &sm);
}

static qboolean dkr_resources_create(void)
{
    DkQueueMaker qm;
    DkCmdBufMaker cm;
    unsigned i;

    dkQueueMakerDefaults(&qm, dkr_if->device);
    qm.flags  = DkQueueFlags_Graphics;
    dkr_queue = dkQueueCreate(&qm);
    if (!dkr_queue || !dkr_shaders_make())
        return false;

    if (!dkr_buffer_make(&dkr_descs, (unsigned)(HW_SAMPLER_COUNT * sizeof(DkSamplerDescriptor)
                                                + DKR_DESCRIPTORS * sizeof(DkImageDescriptor))))
        return false;
    dkr_sampler_make(0, DkFilter_Nearest, DkMipFilter_Nearest, DkWrapMode_Repeat);
    dkr_sampler_make(1, DkFilter_Linear,  DkMipFilter_Nearest, DkWrapMode_ClampToEdge);
    for (i = 0; i < HW_FILTER_COUNT; i++)
        dkr_sampler_make(HW_SAMPLER_LEVEL(i),
                         (i & HW_FILTER_LINEAR) ? DkFilter_Linear : DkFilter_Nearest,
                         (i & HW_FILTER_NO_MIPS) ? DkMipFilter_None : DkMipFilter_Nearest,
                         DkWrapMode_Repeat);
    dkr_num_free_desc = 0;
    for (i = DKR_DESCRIPTORS; i > 0; i--)
        dkr_free_desc[dkr_num_free_desc++] = (unsigned short)i;

    dkr_orphans = (dkr_garbage_t *)calloc(DKR_MAX_GARBAGE, sizeof(*dkr_orphans));
    if (!dkr_orphans)
        return false;
    dkr_num_orphans = 0;
    dkr_num_slots   = 3;
    dkr_ring        = 0;
    for (i = 0; i < dkr_num_slots; i++)
    {
        dkr_slot_t *s = &dkr_slots[i];
        dkCmdBufMakerDefaults(&cm, dkr_if->device);
        s->cmd     = dkCmdBufCreate(&cm);
        s->garbage = (dkr_garbage_t *)calloc(DKR_MAX_GARBAGE, sizeof(*s->garbage));
        if (   !s->cmd || !s->garbage
            || !dkr_buffer_make(&s->commands[0], DKR_COMMANDS)
            || !dkr_buffer_make(&s->staging[0], DKR_STAGING)
            || !dkr_buffer_make(&s->verts, (unsigned)sizeof(hw_vertex_t) * HW_MAX_VERTS)
            || !dkr_buffer_make(&s->indices, (unsigned)sizeof(unsigned) * HW_MAX_INDICES)
            || !dkr_buffer_make(&s->consts, DKR_CB_STRIDE * HW_MAX_CONSTS))
            return false;
    }
    hw_gpu_poses = hw_gpu_lights = hw_gpu_particles = true;
    hw_can_grab  = 1;
    return true;
}

static void hwdk_context_destroy(void)
{
    hw_render_context_lost();
    dkr_generation = 0;
    if (dkr_if)
        dkr_resources_destroy();
    dkr_if = NULL;
}

static void hwdk_context_reset(void)
{
    const struct retro_hw_render_interface_deko3d *iface = NULL;

    if (dkr_if)
        hwdk_context_destroy();
    if (   !environ_cb(RETRO_ENVIRONMENT_GET_HW_RENDER_INTERFACE, (void *)&iface)
        || !iface || iface->interface_type != RETRO_HW_RENDER_INTERFACE_DEKO3D
        || iface->interface_version < RETRO_HW_RENDER_INTERFACE_DEKO3D_VERSION)
    {
        if (log_cb)
            log_cb(RETRO_LOG_ERROR, "hw-deko3d: no deko3d render interface\n");
        return;
    }
    dkr_if = iface;
    if (!dkr_resources_create())
    {
        dkr_resources_destroy();
        dkr_if = NULL;
        if (log_cb)
            log_cb(RETRO_LOG_ERROR, "hw-deko3d: could not create resources\n");
        return;
    }
    dkr_generation = ++dkr_counter;
    if (log_cb)
        log_cb(RETRO_LOG_INFO, "hw-deko3d: context up, %u frame slots\n", dkr_num_slots);
}

/* Whether the frontend has the library */
static qboolean dkr_linked(void)
{
#define DKR_LINKED(f) if (!f) return false;
    DKR_LIBRARY(DKR_LINKED)
#undef DKR_LINKED
    return true;
}

static qboolean hwdk_init(void)
{
    if (!environ_cb)
        return false;
    if (!dkr_linked())
    {
        if (log_cb)
            log_cb(RETRO_LOG_WARN, "hw-deko3d: the frontend was built without deko3d\n");
        return false;
    }
    memset(&dkr_hw, 0, sizeof(dkr_hw));
    dkr_hw.context_type    = RETRO_HW_CONTEXT_DEKO3D;
    dkr_hw.version_major   = 1;
    dkr_hw.context_reset   = hwdk_context_reset;
    dkr_hw.context_destroy = hwdk_context_destroy;
    return environ_cb(RETRO_ENVIRONMENT_SET_HW_RENDER, &dkr_hw);
}

static void hwdk_shutdown(void)
{
    if (dkr_if)
    {
        dkr_generation = 0;
        dkr_resources_destroy();
        dkr_if = NULL;
    }
}

const hw_device_t hw_device_deko3d = {
    "deko3d", RHI_BACKEND_DEKO3D, 1,
    hwdk_init, hwdk_shutdown, hwdk_generation,
    hwdk_tex_create, hwdk_tex_upload, hwdk_tex_destroy, hwdk_tex_lend,
    hwdk_vb_create, hwdk_vb_destroy,
    hwdk_frame_begin, hwdk_frame_end,
    hwdk_vb_lend, hwdk_vb_done
};

#else /* !RHI_HAVE_DEKO3D */

static qboolean hwdk_init(void) { return false; }

const hw_device_t hw_device_deko3d = {
    "deko3d", RHI_BACKEND_DEKO3D, 1,
    hwdk_init, NULL, NULL, NULL, NULL, NULL, NULL, NULL, NULL, NULL
};

#endif
