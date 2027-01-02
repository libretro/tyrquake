/*
 * Direct3D 12 device of the hardware rasteriser (hw_render.h).
 *
 * Shaders are the DXIL under shaders/generated/dxil; every pipeline
 * state is made in context_reset, none at a draw.  Interface version 2
 * is asked for and used when granted (one frame texture per sync index,
 * handed over with a fence); version 1 keeps a ring of its own.  The
 * frontend's temporal upscaler gets depth, motion vectors and jitter.
 */

#include "hw_render.h"
#include "quakedef.h"
#include "sys.h"

#ifdef RHI_HAVE_D3D12

#include <stdlib.h>
#include <string.h>

#define COBJMACROS
#define CINTERFACE
#include <libretro.h>
#include <libretro_d3d12.h>

#include "shaders/generated/dxil/cs_spans_cs.h"
#include "shaders/generated/dxil/cs_pixels_cs.h"
#include "shaders/generated/dxil/cs_warp_cs.h"
#include "shaders/generated/dxil/cs_models_cs.h"
#include "shaders/generated/dxil/cs_final_vs.h"
#include "shaders/generated/dxil/cs_final_fs.h"
#include "shaders/generated/dxil/cs_depth_fs.h"
#include "shaders/generated/dxil/cs_motion_fs.h"
#include "shaders/generated/dxil/cs_mask_fs.h"
#include "shaders/generated/dxil/hw_vs.h"
#include "shaders/generated/dxil/hw_model_vs.h"
#include "shaders/generated/dxil/hw_particle_vs.h"
#include "shaders/generated/dxil/hw_motion_model_vs.h"
#include "shaders/generated/dxil/hw_motion_particle_vs.h"
#include "shaders/generated/dxil/hw_lit_fs.h"
#include "shaders/generated/dxil/hw_world_fs.h"
#include "shaders/generated/dxil/hw_light_fs.h"
#include "shaders/generated/dxil/hw_phong_fs.h"
#include "shaders/generated/dxil/hw_turb_fs.h"
#include "shaders/generated/dxil/hw_sky_fs.h"
#include "shaders/generated/dxil/hw_flat_fs.h"
#include "shaders/generated/dxil/hw_mv_vs.h"
#include "shaders/generated/dxil/hw_mv_fs.h"
#include "shaders/generated/dxil/hw_motion_vs.h"
#include "shaders/generated/dxil/hw_motion_fs.h"
#include "shaders/generated/dxil/hw_motion_cut_fs.h"
#include "shaders/generated/dxil/hw_still_fs.h"
#include "shaders/generated/dxil/hw_mask_fs.h"
#include "shaders/generated/dxil/hw_layer_fs.h"
#include "shaders/generated/dxil/hw_mask_turb_fs.h"

extern retro_environment_t environ_cb;
extern retro_log_printf_t  log_cb;

/* Declared here so that no import library is needed. */
static const GUID d12_iid_resource  = { 0x696442be, 0xa72e, 0x4059, { 0xbc, 0x79, 0x5b, 0x5c, 0x98, 0x04, 0x0f, 0xad } };
static const GUID d12_iid_allocator = { 0x6102dee4, 0xaf59, 0x4b09, { 0xb9, 0x99, 0xb4, 0x4d, 0x73, 0xf0, 0x9b, 0x24 } };
static const GUID d12_iid_list      = { 0x5b160d0f, 0xac1b, 0x4185, { 0x8b, 0xa8, 0xb3, 0xae, 0x42, 0xa5, 0xa4, 0x55 } };
static const GUID d12_iid_fence     = { 0x0a753dcf, 0xc4d8, 0x4b91, { 0xad, 0xf6, 0xbe, 0x5a, 0x60, 0xd9, 0x5a, 0x76 } };
static const GUID d12_iid_heap      = { 0x8efb471d, 0x616c, 0x4f49, { 0x90, 0xf7, 0x12, 0x7b, 0xb7, 0x63, 0xfa, 0x51 } };
static const GUID d12_iid_pso       = { 0x765a30f3, 0xf624, 0x4c6f, { 0xa8, 0x28, 0xac, 0xe9, 0x48, 0x62, 0x24, 0x45 } };
static const GUID d12_iid_rootsig   = { 0xc54a6b66, 0x72df, 0x4ee8, { 0x8b, 0xe5, 0xa9, 0x46, 0xa1, 0x42, 0x92, 0x14 } };

#define D12_MAX_SLOTS    8
#define D12_MAX_VBS      16
#define D12_SAMPLERS     HW_SAMPLER_LEVEL(HW_FILTER_COUNT * HW_SHARP)
#define D12_STAGING_SIZE (hw_cs ? HW_CS_DATA_SIZE : 16u * 1024u * 1024u)
#define D12_MAX_EXTRA    64
#define D12_VIEWS        (HW_MAX_TEXTURES * 2)  /* as many in use as let go of */
#define D12_MAX_DEAD     (D12_VIEWS + 256)
#define D12_CB_STRIDE    256

typedef struct {
    ID3D12Resource *res;
    unsigned        view;       /* its place in the heap */
    unsigned char   used, linear, levels;
} d12_tex_t;

typedef struct {
    ID3D12CommandAllocator    *alloc;
    ID3D12GraphicsCommandList *list;
    ID3D12Resource *color, *depth, *mv, *mask, *layer;
    ID3D12Resource *verts, *indices, *consts, *staging;
    void           *verts_ptr, *indices_ptr, *consts_ptr, *staging_ptr;
    ID3D12Resource *extra[D12_MAX_EXTRA];
    void           *extra_ptr;
    UINT64          staging_used, extra_size;
    int             num_extra;
    qboolean        depth_new;  /* the heap has not got it yet */
    UINT64          fence_value;
    /* What the upscaler was told about this slot's frame.  The
     * frontend keeps the pointer until the video callback returns, and
     * its video thread may read it after that. */
    struct retro_hw_upscaler_inputs up_in;
} d12_slot_t;

static struct retro_hw_render_callback d12_hw;
static struct retro_hw_render_context_negotiation_interface_d3d12 d12_neg;
static const struct retro_hw_render_interface_d3d12 *d12_if;
static const struct retro_hw_render_upscaler_interface *d12_up;
static ID3D12Device       *d12_dev;
static ID3D12CommandQueue *d12_queue;
static unsigned            d12_generation, d12_counter;
static qboolean            d12_v2;

static ID3D12RootSignature *d12_rootsig;
static ID3D12PipelineState *d12_pso[HW_PIPE_COUNT], *d12_mv_pso;
static ID3D12PipelineState *d12_motion_pso[HW_IN_COUNT];   /* entities that moved, by HW_IN_* */
static ID3D12PipelineState *d12_still_pso;                 /* what is over the view */
static ID3D12PipelineState *d12_cut_pso;                   /* HW_DRAW_CUT */
/* HW_DRAW_THROUGH: with both faces, with the front ones, and water; HW_STAYS,
 * which hides them */
static ID3D12PipelineState *d12_mask_pso[4];
static ID3D12PipelineState *d12_layer_pso[2], *d12_laid_pso;   /* 2D and 2D_ADD */
static qboolean             d12_w_up;      /* the targets have an upscaler's */
static ID3D12DescriptorHeap *d12_srv_heap, *d12_sampler_heap, *d12_rtv_heap, *d12_dsv_heap;
static UINT                d12_srv_size, d12_rtv_size, d12_dsv_size, d12_sampler_size;
static ID3D12Fence        *d12_fence;
static UINT64              d12_fence_next;
static HANDLE              d12_event;
static d12_slot_t          d12_slots[D12_MAX_SLOTS];
static unsigned            d12_num_slots, d12_ring;
static d12_slot_t         *d12_cur;
static unsigned            d12_cur_index;
static int                 d12_w, d12_h;
static d12_tex_t           d12_tex[HW_MAX_TEXTURES];
static ID3D12Resource     *d12_vbs[D12_MAX_VBS];
static unsigned            d12_vb_bytes[D12_MAX_VBS];
/* The compute renderer's (hw_cs_t) */
static ID3D12RootSignature *d12_cs_rootsig;
static ID3D12PipelineState *d12_cs_pso[HW_CS_COUNT], *d12_cs_final, *d12_cs_depth,
                           *d12_cs_motion, *d12_cs_mask;
static ID3D12Resource      *d12_cs_frame, *d12_cs_texels;

#define D12_RELEASE(p) do { if (p) { IUnknown_Release((IUnknown *)(p)); (p) = NULL; } } while (0)

/* The C bindings of these two differ between SDK generations; the ABI
 * does not: the result is written through a hidden second argument. */
static D3D12_CPU_DESCRIPTOR_HANDLE d12_cpu_start(ID3D12DescriptorHeap *h)
{
    D3D12_CPU_DESCRIPTOR_HANDLE r;
    ((void (STDMETHODCALLTYPE *)(ID3D12DescriptorHeap *, D3D12_CPU_DESCRIPTOR_HANDLE *))
        (void *)h->lpVtbl->GetCPUDescriptorHandleForHeapStart)(h, &r);
    return r;
}

static D3D12_GPU_DESCRIPTOR_HANDLE d12_gpu_start(ID3D12DescriptorHeap *h)
{
    D3D12_GPU_DESCRIPTOR_HANDLE r;
    ((void (STDMETHODCALLTYPE *)(ID3D12DescriptorHeap *, D3D12_GPU_DESCRIPTOR_HANDLE *))
        (void *)h->lpVtbl->GetGPUDescriptorHandleForHeapStart)(h, &r);
    return r;
}

static D3D12_CPU_DESCRIPTOR_HANDLE d12_cpu(ID3D12DescriptorHeap *h, UINT size, unsigned i)
{
    D3D12_CPU_DESCRIPTOR_HANDLE r = d12_cpu_start(h);
    r.ptr += (SIZE_T)size * i;
    return r;
}

static D3D12_GPU_DESCRIPTOR_HANDLE d12_gpu(ID3D12DescriptorHeap *h, UINT size, unsigned i)
{
    D3D12_GPU_DESCRIPTOR_HANDLE r = d12_gpu_start(h);
    r.ptr += (UINT64)size * i;
    return r;
}

/* What shaders read has its place in one heap: the textures', then the depth
 * of each slot.  None is written to while a frame in flight may read it. */
#define D12_SRV_DEPTH(slot) (D12_VIEWS + (slot))
#define D12_SRV_LAYER(slot) (D12_VIEWS + D12_MAX_SLOTS + (slot))
#define D12_NO_VIEW D12_VIEWS
static unsigned short d12_free_views[D12_VIEWS];
static unsigned       d12_num_free_views;

static unsigned d12_view_take(void)
{
    return d12_num_free_views ? d12_free_views[--d12_num_free_views] : D12_NO_VIEW;
}

/* What was let go of, first to last, and the value of the fence with which
 * the last frame that may read it is done: nothing else keeps it, neither
 * the device nor the lists.  (A frame may be in flight between frames too.) */
static struct {
    ID3D12Resource *res;
    unsigned        view;
    UINT64          value;
} d12_dead[D12_MAX_DEAD];
static unsigned d12_dead_first, d12_num_dead;

static ID3D12Resource *d12_buffer_flags(UINT64 size, qboolean upload, void **ptr,
                                        D3D12_RESOURCE_STATES state,
                                        D3D12_RESOURCE_FLAGS flags)
{
    D3D12_HEAP_PROPERTIES hp;
    D3D12_RESOURCE_DESC rd;
    ID3D12Resource *res = NULL;

    memset(&hp, 0, sizeof(hp));
    hp.Type = upload ? D3D12_HEAP_TYPE_UPLOAD : D3D12_HEAP_TYPE_DEFAULT;
    memset(&rd, 0, sizeof(rd));
    rd.Dimension        = D3D12_RESOURCE_DIMENSION_BUFFER;
    rd.Width            = size;
    rd.Height           = 1;
    rd.DepthOrArraySize = 1;
    rd.MipLevels        = 1;
    rd.SampleDesc.Count = 1;
    rd.Flags            = flags;
    rd.Layout           = D3D12_TEXTURE_LAYOUT_ROW_MAJOR;
    if (FAILED(ID3D12Device_CreateCommittedResource(d12_dev, &hp, D3D12_HEAP_FLAG_NONE,
                    &rd, upload ? D3D12_RESOURCE_STATE_GENERIC_READ : state, NULL,
                    &d12_iid_resource, (void **)&res)))
        return NULL;
    if (ptr && FAILED(ID3D12Resource_Map(res, 0, NULL, ptr)))
    {
        D12_RELEASE(res);
        return NULL;
    }
    return res;
}

static ID3D12Resource *d12_buffer(UINT64 size, qboolean upload, void **ptr,
                                  D3D12_RESOURCE_STATES state)
{
    return d12_buffer_flags(size, upload, ptr, state, D3D12_RESOURCE_FLAG_NONE);
}

static ID3D12Resource *d12_texture(int w, int h, int levels, DXGI_FORMAT format,
                                   D3D12_RESOURCE_FLAGS flags,
                                   D3D12_RESOURCE_STATES state,
                                   const D3D12_CLEAR_VALUE *clear)
{
    D3D12_HEAP_PROPERTIES hp;
    D3D12_RESOURCE_DESC rd;
    ID3D12Resource *res = NULL;

    memset(&hp, 0, sizeof(hp));
    hp.Type = D3D12_HEAP_TYPE_DEFAULT;
    memset(&rd, 0, sizeof(rd));
    rd.Dimension        = D3D12_RESOURCE_DIMENSION_TEXTURE2D;
    rd.Width            = (UINT64)w;
    rd.Height           = (UINT)h;
    rd.DepthOrArraySize = 1;
    rd.MipLevels        = (UINT16)levels;
    rd.Format           = format;
    rd.SampleDesc.Count = 1;
    rd.Flags            = flags;
    if (FAILED(ID3D12Device_CreateCommittedResource(d12_dev, &hp, D3D12_HEAP_FLAG_NONE,
                    &rd, state, clear, &d12_iid_resource, (void **)&res)))
        return NULL;
    return res;
}

static void d12_transition(ID3D12Resource *res, UINT sub,
                           D3D12_RESOURCE_STATES from, D3D12_RESOURCE_STATES to)
{
    D3D12_RESOURCE_BARRIER b;
    if (from == to)
        return;
    memset(&b, 0, sizeof(b));
    b.Type                   = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
    b.Transition.pResource   = res;
    b.Transition.Subresource = sub;
    b.Transition.StateBefore = from;
    b.Transition.StateAfter  = to;
    ID3D12GraphicsCommandList_ResourceBarrier(d12_cur->list, 1, &b);
}

/* Upload memory for this frame; overflows into chunks kept with the slot. */
static void *d12_stage(UINT64 size, ID3D12Resource **res, UINT64 *offset)
{
    d12_slot_t *s   = d12_cur;
    UINT64 at       = (s->staging_used + 511) & ~(UINT64)511;
    UINT64 cap      = s->num_extra ? s->extra_size : D12_STAGING_SIZE;
    ID3D12Resource *r = s->num_extra ? s->extra[s->num_extra - 1] : s->staging;
    void *base      = s->num_extra ? s->extra_ptr : s->staging_ptr;

    if (at + size > cap)
    {
        if (s->num_extra >= D12_MAX_EXTRA)
            return NULL;
        cap = size > D12_STAGING_SIZE ? size : D12_STAGING_SIZE;
        r   = d12_buffer(cap, true, &base, D3D12_RESOURCE_STATE_GENERIC_READ);
        if (!r)
            return NULL;
        s->extra[s->num_extra++] = r;
        s->extra_ptr  = base;
        s->extra_size = cap;
        at            = 0;
    }
    s->staging_used = at + size;
    *res    = r;
    *offset = at;
    return (char *)base + at;
}

static void d12_retire(ID3D12Resource *res, unsigned view)
{
    unsigned i;
    if (!res)
        return;
    if (d12_num_dead == D12_MAX_DEAD)
        return;                 /* (cannot be; and better kept than read when gone) */
    i = (d12_dead_first + d12_num_dead++) % D12_MAX_DEAD;
    d12_dead[i].res   = res;
    d12_dead[i].view  = view;
    d12_dead[i].value = d12_fence_next + (d12_cur ? 1 : 0);
}

/* Lets go of what the frames that are done were the last to read */
static void d12_collect(UINT64 done)
{
    while (d12_num_dead && d12_dead[d12_dead_first].value <= done)
    {
        D12_RELEASE(d12_dead[d12_dead_first].res);
        if (d12_dead[d12_dead_first].view != D12_NO_VIEW)
            d12_free_views[d12_num_free_views++] = (unsigned short)d12_dead[d12_dead_first].view;
        d12_dead_first = (d12_dead_first + 1) % D12_MAX_DEAD;
        d12_num_dead--;
    }
}

static void d12_slot_collect(d12_slot_t *s)
{
    int i;
    for (i = 0; i < s->num_extra; i++)
        D12_RELEASE(s->extra[i]);
    s->num_extra = 0;
    s->staging_used = 0;
}

static int hwd12_tex_create(int w, int h, int levels, unsigned flags)
{
    d12_tex_t *t;
    int i;

    if (!d12_cur)
        return -1;
    for (i = 0; i < HW_MAX_TEXTURES; i++)
        if (!d12_tex[i].used)
            break;
    if (i == HW_MAX_TEXTURES || !d12_num_free_views)
        return -1;
    t      = &d12_tex[i];
    t->res = d12_texture(w, h, levels, DXGI_FORMAT_R8G8B8A8_UNORM, D3D12_RESOURCE_FLAG_NONE,
                         D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE, NULL);
    if (!t->res)
        return -1;
    t->view = d12_view_take();
    ID3D12Device_CreateShaderResourceView(d12_dev, t->res, NULL,
            d12_cpu(d12_srv_heap, d12_srv_size, t->view));
    t->used   = 1;
    t->linear = (flags & HW_TEX_LINEAR_CLAMP) ? 1 : 0;
    t->levels = (unsigned char)levels;
    return i;
}

/* Upload memory for a w by h block of a texture's level, with the copy
 * out of it recorded: the GPU reads the memory when the list runs, so it
 * is written any time before the frame is submitted. */
static unsigned char *d12_tex_block(int tex, int level, int x, int y, int w, int h,
                                    unsigned *row_pitch)
{
    D3D12_TEXTURE_COPY_LOCATION dst, src;
    ID3D12Resource *up;
    UINT64 off;
    unsigned char *p;

    if (   !d12_cur || tex < 0 || tex >= HW_MAX_TEXTURES || !d12_tex[tex].used
        || w <= 0 || h <= 0)
        return NULL;
    *row_pitch = ((unsigned)w * 4 + 255) & ~255u;
    p = (unsigned char *)d12_stage((UINT64)*row_pitch * (unsigned)h, &up, &off);
    if (!p)
        return NULL;

    memset(&dst, 0, sizeof(dst));
    dst.pResource        = d12_tex[tex].res;
    dst.Type             = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX;
    dst.SubresourceIndex = (UINT)level;
    memset(&src, 0, sizeof(src));
    src.pResource = up;
    src.Type      = D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT;
    src.PlacedFootprint.Offset             = off;
    src.PlacedFootprint.Footprint.Format   = DXGI_FORMAT_R8G8B8A8_UNORM;
    src.PlacedFootprint.Footprint.Width    = (UINT)w;
    src.PlacedFootprint.Footprint.Height   = (UINT)h;
    src.PlacedFootprint.Footprint.Depth    = 1;
    src.PlacedFootprint.Footprint.RowPitch = *row_pitch;

    d12_transition(d12_tex[tex].res, (UINT)level,
                   D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE, D3D12_RESOURCE_STATE_COPY_DEST);
    ID3D12GraphicsCommandList_CopyTextureRegion(d12_cur->list, &dst, (UINT)x, (UINT)y, 0, &src, NULL);
    d12_transition(d12_tex[tex].res, (UINT)level,
                   D3D12_RESOURCE_STATE_COPY_DEST, D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE);
    return p;
}

static void hwd12_tex_upload(int tex, int level, int x, int y, int w, int h,
                             const unsigned char *rgba, int pitch)
{
    unsigned row_pitch = 0;
    unsigned char *p = d12_tex_block(tex, level, x, y, w, h, &row_pitch);
    int row;

    if (!p)
        return;
    for (row = 0; row < h; row++)
        memcpy(p + (size_t)row * row_pitch, rgba + (size_t)row * pitch, (size_t)w * 4);
}

static unsigned char *hwd12_tex_lend(int tex, int x, int y, int w, int h, int *pitch)
{
    unsigned row_pitch = 0;
    unsigned char *p = d12_tex_block(tex, 0, x, y, w, h, &row_pitch);
    if (p)
        *pitch = (int)row_pitch;
    return p;
}

static void hwd12_tex_destroy(int tex)
{
    if (tex < 0 || tex >= HW_MAX_TEXTURES || !d12_tex[tex].used)
        return;
    d12_retire(d12_tex[tex].res, d12_tex[tex].view);
    d12_tex[tex].res  = NULL;
    d12_tex[tex].used = 0;
}

/* The upload memory a lent vertex buffer is being built in */
static ID3D12Resource *d12_vb_up;
static UINT64          d12_vb_off;

static hw_vertex_t *hwd12_vb_lend(unsigned count, int *vb)
{
    UINT64 size = (UINT64)count * sizeof(hw_vertex_t);
    void *p;
    int i;

    if (!d12_cur || !count)
        return NULL;
    for (i = 0; i < D12_MAX_VBS; i++)
        if (!d12_vbs[i])
            break;
    if (i == D12_MAX_VBS)
        return NULL;
    p = d12_stage(size, &d12_vb_up, &d12_vb_off);
    if (!p)
        return NULL;
    d12_vbs[i] = d12_buffer(size, false, NULL, D3D12_RESOURCE_STATE_COPY_DEST);
    if (!d12_vbs[i])
        return NULL;
    d12_vb_bytes[i] = (unsigned)size;
    *vb = i;
    return (hw_vertex_t *)p;
}

static int hwd12_vb_done(int vb, unsigned used)
{
    if (!d12_cur || vb < 0 || vb >= D12_MAX_VBS || !d12_vbs[vb])
        return -1;
    if (used)
        ID3D12GraphicsCommandList_CopyBufferRegion(d12_cur->list, d12_vbs[vb], 0,
                d12_vb_up, d12_vb_off, (UINT64)used * sizeof(hw_vertex_t));
    d12_transition(d12_vbs[vb], 0, D3D12_RESOURCE_STATE_COPY_DEST,
                   D3D12_RESOURCE_STATE_VERTEX_AND_CONSTANT_BUFFER);
    return vb;
}

static int hwd12_vb_create(const hw_vertex_t *v, unsigned count)
{
    int vb = -1;
    hw_vertex_t *dst = hwd12_vb_lend(count, &vb);
    if (!dst)
        return -1;
    memcpy(dst, v, (size_t)count * sizeof(*v));
    return hwd12_vb_done(vb, count);
}

static void hwd12_vb_destroy(int vb)
{
    if (vb < 0 || vb >= D12_MAX_VBS || !d12_vbs[vb])
        return;
    d12_retire(d12_vbs[vb], D12_NO_VIEW);
    d12_vbs[vb] = NULL;
}

/* Waits for everything submitted so far: only where sizes change and
 * at teardown. */
static void d12_drain(void)
{
    UINT64 v;
    if (!d12_fence || !d12_queue)
        return;
    v = ++d12_fence_next;
    ID3D12CommandQueue_Signal(d12_queue, d12_fence, v);
    if (ID3D12Fence_GetCompletedValue(d12_fence) < v && d12_event)
    {
        ID3D12Fence_SetEventOnCompletion(d12_fence, v, d12_event);
        WaitForSingleObject(d12_event, INFINITE);
    }
}

#define D12_MAX_RETIRED   8
static void d12_retired_release(unsigned k);

/* The slots' targets now: such as nothing was drawn to */
static void d12_targets_drop(void)
{
    unsigned i;
    for (i = 0; i < D12_MAX_SLOTS; i++)
    {
        D12_RELEASE(d12_slots[i].color);
        D12_RELEASE(d12_slots[i].depth);
        D12_RELEASE(d12_slots[i].mv);
        D12_RELEASE(d12_slots[i].mask);
        D12_RELEASE(d12_slots[i].layer);
    }
    d12_w = d12_h = 0;
}

static void d12_targets_destroy(void)
{
    unsigned i;
    d12_targets_drop();
    for (i = 0; i < D12_MAX_RETIRED; i++)
        d12_retired_release(i);
}

/* Targets of a size no longer drawn at.  The frontend may still hold
 * the last frames made in them, and their depth and motion vectors for
 * its upscaler: they are kept for a number of frames and then let go. */
#define D12_RETIRE_FRAMES 16
static struct {
    ID3D12Resource *res[D12_MAX_SLOTS * 5];
    int             frames_left;
} d12_retired[D12_MAX_RETIRED];

static void d12_retired_release(unsigned k)
{
    unsigned i;
    for (i = 0; i < D12_MAX_SLOTS * 5; i++)
        D12_RELEASE(d12_retired[k].res[i]);
    d12_retired[k].frames_left = 0;
}

static qboolean d12_targets_retire(void)
{
    unsigned i, k;
    if (!d12_w)
        return true;            /* (there are none yet) */
    for (k = 0; k < D12_MAX_RETIRED; k++)
        if (d12_retired[k].frames_left <= 0)
            break;
    if (k == D12_MAX_RETIRED)
        return false;
    for (i = 0; i < D12_MAX_SLOTS; i++)
    {
        d12_retired[k].res[i * 5 + 0] = d12_slots[i].color;
        d12_retired[k].res[i * 5 + 1] = d12_slots[i].depth;
        d12_retired[k].res[i * 5 + 2] = d12_slots[i].mv;
        d12_retired[k].res[i * 5 + 3] = d12_slots[i].mask;
        d12_retired[k].res[i * 5 + 4] = d12_slots[i].layer;
        d12_slots[i].color = NULL;
        d12_slots[i].depth = NULL;
        d12_slots[i].mv    = NULL;
        d12_slots[i].mask  = NULL;
        d12_slots[i].layer = NULL;
    }
    d12_retired[k].frames_left = D12_RETIRE_FRAMES;
    d12_w = d12_h = 0;
    return true;
}

static void d12_retired_tick(void)
{
    unsigned k;
    for (k = 0; k < D12_MAX_RETIRED; k++)
        if (d12_retired[k].frames_left > 0 && --d12_retired[k].frames_left == 0)
            d12_retired_release(k);
}

static qboolean d12_targets_create(int w, int h)
{
    D3D12_CLEAR_VALUE cv;
    D3D12_DEPTH_STENCIL_VIEW_DESC dv;
    unsigned i;

    for (i = 0; i < d12_num_slots; i++)
    {
        d12_slot_t *s = &d12_slots[i];
        memset(&cv, 0, sizeof(cv));
        cv.Format   = DXGI_FORMAT_R8G8B8A8_UNORM;
        cv.Color[3] = 1.0f;
        s->color = d12_texture(w, h, 1, DXGI_FORMAT_R8G8B8A8_UNORM,
                               D3D12_RESOURCE_FLAG_ALLOW_RENDER_TARGET,
                               d12_if->required_state, &cv);
        cv.Format   = DXGI_FORMAT_R16G16_FLOAT;
        cv.Color[3] = 0.0f;
        s->mv = d12_texture(w, h, 1, DXGI_FORMAT_R16G16_FLOAT,
                            D3D12_RESOURCE_FLAG_ALLOW_RENDER_TARGET,
                            D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE, &cv);
        if (hw_upscale_active)
        {
            cv.Format = DXGI_FORMAT_R8_UNORM;
            s->mask   = d12_texture(w, h, 1, DXGI_FORMAT_R8_UNORM,
                                    D3D12_RESOURCE_FLAG_ALLOW_RENDER_TARGET,
                                    D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE, &cv);
            cv.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
            s->layer  = d12_texture(w, h, 1, DXGI_FORMAT_R8G8B8A8_UNORM,
                                    D3D12_RESOURCE_FLAG_ALLOW_RENDER_TARGET,
                                    D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE, &cv);
            if (!s->mask || !s->layer)
                return false;
            ID3D12Device_CreateRenderTargetView(d12_dev, s->mask, NULL,
                    d12_cpu(d12_rtv_heap, d12_rtv_size, i * 4 + 2));
            ID3D12Device_CreateRenderTargetView(d12_dev, s->layer, NULL,
                    d12_cpu(d12_rtv_heap, d12_rtv_size, i * 4 + 3));
        }
        memset(&cv, 0, sizeof(cv));
        cv.Format             = DXGI_FORMAT_D32_FLOAT;
        cv.DepthStencil.Depth = 1.0f;
        s->depth = d12_texture(w, h, 1, DXGI_FORMAT_R32_TYPELESS,
                               D3D12_RESOURCE_FLAG_ALLOW_DEPTH_STENCIL,
                               D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE, &cv);
        if (!s->color || !s->mv || !s->depth)
            return false;
        ID3D12Device_CreateRenderTargetView(d12_dev, s->color, NULL,
                d12_cpu(d12_rtv_heap, d12_rtv_size, i * 4));
        ID3D12Device_CreateRenderTargetView(d12_dev, s->mv, NULL,
                d12_cpu(d12_rtv_heap, d12_rtv_size, i * 4 + 1));
        memset(&dv, 0, sizeof(dv));
        dv.Format        = DXGI_FORMAT_D32_FLOAT;
        dv.ViewDimension = D3D12_DSV_DIMENSION_TEXTURE2D;
        ID3D12Device_CreateDepthStencilView(d12_dev, s->depth, &dv,
                d12_cpu(d12_dsv_heap, d12_dsv_size, i));
        s->depth_new = true;
    }
    d12_w = w;
    d12_h = h;
    d12_w_up = hw_upscale_active;
    return true;
}

static qboolean hwd12_frame_begin(int *pw, int *ph, hw_frame_t *frame)
{
    d12_slot_t *s;
    unsigned index;
    UINT64 done;

    d12_cur = NULL;
    if (!d12_generation)
        return false;

    /* The slots go round in the core's own order, each done when the
     * device's fence has passed the value its frame signalled.  The
     * frontend's sync index is its video thread's frame, not the
     * core's, and says nothing about them.  A slot the GPU has not
     * finished is not touched: the frame is skipped, never waited for. */
    index = d12_ring % d12_num_slots;
    s     = &d12_slots[index];
    done  = ID3D12Fence_GetCompletedValue(d12_fence);
    d12_collect(done);
    if (done < s->fence_value)
        return false;
    d12_ring++;

    hw_sharpness(0.0f);
    if (d12_up && d12_up->get_request)
    {
        struct retro_hw_upscaler_request rq;
        memset(&rq, 0, sizeof(rq));
        if (   d12_up->get_request(d12_up->handle, &rq)
            && rq.render_width  >= 16 && rq.render_width  <= 8192
            && rq.render_height >= 16 && rq.render_height <= 8192)
        {
            hw_upscale_active = !hw_cs || hw_cs_upscaled(&rq, *pw, *ph);
            hw_sharpness(hw_upscale_active ? rq.mip_bias : 0.0f);
        }
        if (hw_upscale_active && !hw_cs)
        {
            *pw = (int)rq.render_width;
            *ph = (int)rq.render_height;
        }
        if (hw_upscale_active)
            hw_jitter_cycle(&rq, *pw, *ph);
    }
    if (*pw != d12_w || *ph != d12_h || (hw_upscale_active && !d12_w_up))
    {
        /* The old targets are set aside, not released and not waited
         * for: the frontend may still be showing a frame made in them.
         * Where the size keeps changing and there is no room for more, the
         * frame is left out, until the oldest are done with. */
        if (!d12_targets_retire())
        {
            d12_retired_tick();
            return false;
        }
        if (!d12_targets_create(*pw, *ph))
        {
            d12_targets_drop();
            return false;
        }
    }
    d12_slot_collect(s);
    if (s->depth_new)
    {
        /* (now, as this slot's last frame is done, and not when it was made) */
        D3D12_SHADER_RESOURCE_VIEW_DESC sv;
        memset(&sv, 0, sizeof(sv));
        sv.Format                  = DXGI_FORMAT_R32_FLOAT;
        sv.ViewDimension           = D3D12_SRV_DIMENSION_TEXTURE2D;
        sv.Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;
        sv.Texture2D.MipLevels     = 1;
        ID3D12Device_CreateShaderResourceView(d12_dev, s->depth, &sv,
                d12_cpu(d12_srv_heap, d12_srv_size, D12_SRV_DEPTH(index)));
        if (s->layer)
        {
            sv.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
            ID3D12Device_CreateShaderResourceView(d12_dev, s->layer, &sv,
                    d12_cpu(d12_srv_heap, d12_srv_size, D12_SRV_LAYER(index)));
        }
        s->depth_new = false;
    }
    if (   FAILED(ID3D12CommandAllocator_Reset(s->alloc))
        || FAILED(ID3D12GraphicsCommandList_Reset(s->list, s->alloc, NULL)))
        return false;

    d12_cur        = s;
    d12_cur_index  = index;
    if (hw_cs)
        hw_cs->data = (unsigned char *)s->staging_ptr;
    frame->verts   = (hw_vertex_t *)s->verts_ptr;
    frame->indices = (unsigned *)s->indices_ptr;
    /* The blocks are written straight into the slot's constant buffer. */
    frame->consts        = (hw_consts_t *)s->consts_ptr;
    frame->consts_stride = D12_CB_STRIDE;
    return true;
}

/* Binds what a draw reads its vertices from; *cur is the buffer that is
 * bound now, -2 for none that another draw could go on with.  was: those
 * of the last frame too, for the motion pass. */
static void d12_bind_vertices(d12_slot_t *s, const hw_draw_t *d, unsigned num_verts,
                              qboolean was, int *cur)
{
    const int input = hw_pipe_desc[d->pipe].input;
    D3D12_VERTEX_BUFFER_VIEW vbv[5];
    int i;

    if (input == HW_IN_POSES)
    {
        const D3D12_GPU_VIRTUAL_ADDRESS at = ID3D12Resource_GetGPUVirtualAddress(d12_vbs[d->vb]);
        vbv[0].BufferLocation = at + d->st;
        vbv[0].StrideInBytes  = 2 * sizeof(float);
        vbv[0].SizeInBytes    = d->verts * vbv[0].StrideInBytes;
        for (i = 0; i < 4; i++)
        {
            vbv[i + 1].BufferLocation = at + (i < 2 ? d->pose[i] : d->was[i - 2]);
            vbv[i + 1].StrideInBytes  = sizeof(hw_pose_t);
            vbv[i + 1].SizeInBytes    = d->verts * (UINT)sizeof(hw_pose_t);
        }
        ID3D12GraphicsCommandList_IASetVertexBuffers(s->list, 0, was ? 5 : 3, vbv);
        *cur = -2;
    }
    else if (input == HW_IN_PARTICLES)
    {
        const D3D12_GPU_VIRTUAL_ADDRESS at = ID3D12Resource_GetGPUVirtualAddress(s->verts);
        vbv[0].BufferLocation = at + d->st;
        vbv[0].StrideInBytes  = 2 * sizeof(float);
        vbv[0].SizeInBytes    = d->verts * vbv[0].StrideInBytes;
        vbv[1].BufferLocation = at + d->pose[0];
        vbv[1].StrideInBytes  = sizeof(hw_particle_t);
        vbv[1].SizeInBytes    = d->instances * vbv[1].StrideInBytes;
        vbv[2]                = vbv[1];
        vbv[2].BufferLocation = at + d->was[0];
        ID3D12GraphicsCommandList_IASetVertexBuffers(s->list, 0, was ? 3 : 2, vbv);
        *cur = -2;
    }
    else if (d->vb != *cur)
    {
        if (d->vb == HW_VB_STREAM)
        {
            vbv[0].BufferLocation = ID3D12Resource_GetGPUVirtualAddress(s->verts);
            vbv[0].SizeInBytes    = (num_verts ? num_verts : 1) * (UINT)sizeof(hw_vertex_t);
        }
        else
        {
            vbv[0].BufferLocation = ID3D12Resource_GetGPUVirtualAddress(d12_vbs[d->vb]);
            vbv[0].SizeInBytes    = d12_vb_bytes[d->vb];
        }
        vbv[0].StrideInBytes = sizeof(hw_vertex_t);
        ID3D12GraphicsCommandList_IASetVertexBuffers(s->list, 0, 1, vbv);
        *cur = d->vb;
    }
}

/* The compute renderer's frame: the view is made in its buffer.  (Both
 * buffers are in no state again when the list is done, as buffers are, and
 * come to be in their first one by being used.) */
static void d12_cs_record(d12_slot_t *s)
{
    ID3D12GraphicsCommandList *l = s->list;
    unsigned i;

    for (i = 0; i < hw_cs->num_copies; i++)
        ID3D12GraphicsCommandList_CopyBufferRegion(l, d12_cs_texels, hw_cs->copies[i].to,
                s->staging, hw_cs->copies[i].from, hw_cs->copies[i].size);
    if (hw_cs->num_copies)
        d12_transition(d12_cs_texels, 0, D3D12_RESOURCE_STATE_COPY_DEST,
                       D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE
                       | D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE);
    if (!hw_cs->num_jobs)
        return;
    ID3D12GraphicsCommandList_SetComputeRootSignature(l, d12_cs_rootsig);
    ID3D12GraphicsCommandList_SetComputeRootUnorderedAccessView(l, 1,
            ID3D12Resource_GetGPUVirtualAddress(d12_cs_frame));
    ID3D12GraphicsCommandList_SetComputeRootShaderResourceView(l, 3,
            ID3D12Resource_GetGPUVirtualAddress(s->staging));
    ID3D12GraphicsCommandList_SetComputeRootShaderResourceView(l, 4,
            ID3D12Resource_GetGPUVirtualAddress(d12_cs_texels));
    for (i = 0; i < hw_cs->num_jobs; i++)
    {
        const hw_cs_job_t *j = &hw_cs->jobs[i];

        if (i)
        {
            D3D12_RESOURCE_BARRIER b;
            memset(&b, 0, sizeof(b));
            b.Type          = D3D12_RESOURCE_BARRIER_TYPE_UAV;
            b.UAV.pResource = d12_cs_frame;
            ID3D12GraphicsCommandList_ResourceBarrier(l, 1, &b);
        }
        if (!i || j->what != j[-1].what)
            ID3D12GraphicsCommandList_SetPipelineState(l, d12_cs_pso[j->what]);
        ID3D12GraphicsCommandList_SetComputeRoot32BitConstants(l, 0, 8, j->push, 0);
        ID3D12GraphicsCommandList_Dispatch(l, j->groups, 1, 1);
    }
    d12_transition(d12_cs_frame, 0, D3D12_RESOURCE_STATE_UNORDERED_ACCESS,
                   D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE);
}

/* For an upscaler: what light comes through, over the depth it was drawn
 * against.  The depth's views are bound (the motion pass). */
static void d12_mask_record(d12_slot_t *s, const hw_draw_t *draws, unsigned num_draws,
                            unsigned num_verts, const D3D12_RECT *rects)
{
    static const float none[4] = { 0.0f, 0.0f, 0.0f, 0.0f };
    ID3D12GraphicsCommandList *l = s->list;
    const D3D12_CPU_DESCRIPTOR_HANDLE rtv
        = d12_cpu(d12_rtv_heap, d12_rtv_size, d12_cur_index * 4 + 2);
    int pipe = -1, cur_vb = -2;
    unsigned i;

    d12_transition(s->mask, 0, D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE,
                   D3D12_RESOURCE_STATE_RENDER_TARGET);
    ID3D12GraphicsCommandList_OMSetRenderTargets(l, 1, &rtv, FALSE, NULL);
    if (hw_cs)
    {
        ID3D12GraphicsCommandList_SetPipelineState(l, d12_cs_mask);
        ID3D12GraphicsCommandList_DrawInstanced(l, 3, 1, 0, 0);
        num_draws = 0;
    }
    else
        ID3D12GraphicsCommandList_ClearRenderTargetView(l, rtv, none, 0, NULL);
    for (i = 0; i < num_draws; i++)
    {
        const hw_draw_t *d = &draws[i];
        const qboolean stays = d->motion == HW_STAYS;
        const int want = stays ? 3 : d->pipe == HW_PIPE_TURB_BLEND ? 2
                                   : hw_pipe_desc[d->pipe].cull;

        /* (nothing to hide before there is something) */
        if (!(stays ? pipe >= 0 : d->flags & HW_DRAW_THROUGH)
            || d->tex0 < 0 || !d12_tex[d->tex0].used)
            continue;
        if (d->vb != HW_VB_STREAM && (d->vb < 0 || !d12_vbs[d->vb]))
            continue;
        if (pipe < 0 || (pipe == 3) != stays)
        {
            ID3D12GraphicsCommandList_RSSetScissorRects(l, 1, &rects[!stays]);
            if (!stays)
                ID3D12GraphicsCommandList_SetGraphicsRootDescriptorTable(l, 1,
                        d12_gpu(d12_srv_heap, d12_srv_size, D12_SRV_DEPTH(d12_cur_index)));
        }
        if (pipe != want)
            ID3D12GraphicsCommandList_SetPipelineState(l, d12_mask_pso[want]);
        pipe = want;
        d12_bind_vertices(s, d, num_verts, false, &cur_vb);
        ID3D12GraphicsCommandList_SetGraphicsRootConstantBufferView(l, 0,
                ID3D12Resource_GetGPUVirtualAddress(s->consts)
                + (UINT64)d->consts * D12_CB_STRIDE);
        ID3D12GraphicsCommandList_SetGraphicsRootDescriptorTable(l, stays ? 1 : 2,
                d12_gpu(d12_srv_heap, d12_srv_size, d12_tex[d->tex0].view));
        ID3D12GraphicsCommandList_DrawIndexedInstanced(l, d->count, d->instances, d->first, 0, 0);
    }
    d12_transition(s->mask, 0, D3D12_RESOURCE_STATE_RENDER_TARGET,
                   D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE);
}

/* For an upscaler: what is over the view goes into a layer of its own, which
 * is then laid over it a part of a pixel off, as the view is */
/* The texture of what is over the view, for both of hw_flat.frag's */
static void d12_bind_flat(ID3D12GraphicsCommandList *l, int tex)
{
    const D3D12_GPU_DESCRIPTOR_HANDLE view = d12_gpu(d12_srv_heap, d12_srv_size, d12_tex[tex].view);
    const D3D12_GPU_DESCRIPTOR_HANDLE how  = d12_gpu(d12_sampler_heap, d12_sampler_size,
            (unsigned)HW_SAMPLER(d12_tex[tex].levels, d12_tex[tex].linear));

    ID3D12GraphicsCommandList_SetGraphicsRootDescriptorTable(l, 1, view);
    ID3D12GraphicsCommandList_SetGraphicsRootDescriptorTable(l, 2, view);
    ID3D12GraphicsCommandList_SetGraphicsRootDescriptorTable(l, 3, how);
    ID3D12GraphicsCommandList_SetGraphicsRootDescriptorTable(l, 4, how);
}

static void d12_layer_record(d12_slot_t *s, const hw_draw_t *draws, unsigned first,
                             unsigned num_draws, unsigned num_verts, const D3D12_RECT *full)
{
    static const float none[4] = { 0.0f, 0.0f, 0.0f, 0.0f };
    ID3D12GraphicsCommandList *l = s->list;
    const D3D12_CPU_DESCRIPTOR_HANDLE rtv
        = d12_cpu(d12_rtv_heap, d12_rtv_size, d12_cur_index * 4 + 3);
    int pipe = -1, cur_vb = -2;
    unsigned i;

    d12_transition(s->layer, 0, D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE,
                   D3D12_RESOURCE_STATE_RENDER_TARGET);
    ID3D12GraphicsCommandList_OMSetRenderTargets(l, 1, &rtv, FALSE, NULL);
    ID3D12GraphicsCommandList_ClearRenderTargetView(l, rtv, none, 0, NULL);
    ID3D12GraphicsCommandList_RSSetScissorRects(l, 1, full);
    for (i = first; i < num_draws; i++)
    {
        const hw_draw_t *d = &draws[i];
        const int want     = d->pipe == HW_PIPE_2D_ADD;

        if (d->tex0 < 0 || !d12_tex[d->tex0].used)
            continue;
        if (pipe != want)
            ID3D12GraphicsCommandList_SetPipelineState(l, d12_layer_pso[want]);
        pipe = want;
        d12_bind_vertices(s, d, num_verts, false, &cur_vb);
        ID3D12GraphicsCommandList_SetGraphicsRootConstantBufferView(l, 0,
                ID3D12Resource_GetGPUVirtualAddress(s->consts)
                + (UINT64)d->consts * D12_CB_STRIDE);
        d12_bind_flat(l, d->tex0);
        ID3D12GraphicsCommandList_DrawIndexedInstanced(l, d->count, d->instances, d->first, 0, 0);
    }
    d12_transition(s->layer, 0, D3D12_RESOURCE_STATE_RENDER_TARGET,
                   D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE);
}

static void hwd12_frame_end(const hw_draw_t *draws, unsigned num_draws,
                            unsigned num_verts, unsigned num_indices,
                            unsigned num_consts, const int *scissor)
{
    static const float clear[4] = { 0.0f, 0.0f, 0.0f, 1.0f };
    static const float clear_mv[4] = { 0.0f, 0.0f, 0.0f, 0.0f };
    d12_slot_t *s = d12_cur;
    ID3D12GraphicsCommandList *l;
    ID3D12DescriptorHeap *heaps[2];
    D3D12_CPU_DESCRIPTOR_HANDLE rtv, dsv, mv_rtv;
    D3D12_VIEWPORT vp;
    D3D12_RECT rects[2];
    D3D12_INDEX_BUFFER_VIEW ibv;
    ID3D12CommandList *lists[1];
    qboolean mv_pass = hw_upscale_active && hw_view.valid && num_consts < HW_MAX_CONSTS;
    unsigned i;
    int cur_pipe = -1, cur_vb = -2, cur_t0 = -1, cur_t1 = -1, cur_sc = -1;
    unsigned cur_consts = ~0u, over = num_draws;

    if (!s)
        return;
    l = s->list;
    if (hw_cs)
        d12_cs_record(s);

    rtv    = d12_cpu(d12_rtv_heap, d12_rtv_size, d12_cur_index * 4);
    mv_rtv = d12_cpu(d12_rtv_heap, d12_rtv_size, d12_cur_index * 4 + 1);
    dsv    = d12_cpu(d12_dsv_heap, d12_dsv_size, d12_cur_index);

    d12_transition(s->color, 0, d12_if->required_state, D3D12_RESOURCE_STATE_RENDER_TARGET);
    d12_transition(s->depth, 0, D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE,
                   D3D12_RESOURCE_STATE_DEPTH_WRITE);
    ID3D12GraphicsCommandList_OMSetRenderTargets(l, 1, &rtv, FALSE, &dsv);
    ID3D12GraphicsCommandList_ClearRenderTargetView(l, rtv, clear, 0, NULL);
    ID3D12GraphicsCommandList_ClearDepthStencilView(l, dsv, D3D12_CLEAR_FLAG_DEPTH, 1.0f, 0, 0, NULL);

    vp.TopLeftX = vp.TopLeftY = 0.0f;
    vp.Width    = (float)d12_w;
    vp.Height   = (float)d12_h;
    vp.MinDepth = 0.0f;
    vp.MaxDepth = 1.0f;
    ID3D12GraphicsCommandList_RSSetViewports(l, 1, &vp);
    rects[0].left   = 0;
    rects[0].top    = 0;
    rects[0].right  = d12_w;
    rects[0].bottom = d12_h;
    rects[1].left   = scissor[0] < 0 ? 0 : scissor[0];
    rects[1].top    = scissor[1] < 0 ? 0 : scissor[1];
    rects[1].right  = scissor[0] + scissor[2] > d12_w ? d12_w : scissor[0] + scissor[2];
    rects[1].bottom = scissor[1] + scissor[3] > d12_h ? d12_h : scissor[1] + scissor[3];

    heaps[0] = d12_srv_heap;
    heaps[1] = d12_sampler_heap;
    ID3D12GraphicsCommandList_SetDescriptorHeaps(l, 2, heaps);
    ID3D12GraphicsCommandList_SetGraphicsRootSignature(l, d12_rootsig);
    ID3D12GraphicsCommandList_IASetPrimitiveTopology(l, D3D_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
    if (hw_cs)
    {
        ID3D12GraphicsCommandList_SetGraphicsRootSignature(l, d12_cs_rootsig);
        ID3D12GraphicsCommandList_SetPipelineState(l, hw_upscale_active ? d12_cs_depth
                                                                        : d12_cs_final);
        ID3D12GraphicsCommandList_RSSetScissorRects(l, 1, &rects[0]);
        ID3D12GraphicsCommandList_SetGraphicsRoot32BitConstants(l, 0, 8, hw_cs->final_push, 0);
        ID3D12GraphicsCommandList_SetGraphicsRootShaderResourceView(l, 2,
                ID3D12Resource_GetGPUVirtualAddress(d12_cs_frame));
        ID3D12GraphicsCommandList_SetGraphicsRootShaderResourceView(l, 3,
                ID3D12Resource_GetGPUVirtualAddress(s->staging));
        ID3D12GraphicsCommandList_SetGraphicsRootShaderResourceView(l, 4,
                ID3D12Resource_GetGPUVirtualAddress(d12_cs_texels));
        ID3D12GraphicsCommandList_DrawInstanced(l, 3, 1, 0, 0);
    }
    ibv.BufferLocation = ID3D12Resource_GetGPUVirtualAddress(s->indices);
    ibv.SizeInBytes    = (num_indices ? num_indices : 1) * (UINT)sizeof(unsigned);
    ibv.Format         = DXGI_FORMAT_R32_UINT;
    ID3D12GraphicsCommandList_IASetIndexBuffer(l, &ibv);
    if (mv_pass && !hw_cs)
        over = hw_first_over(draws, num_draws);
    if (over < num_draws)
    {
        d12_layer_record(s, draws, over, num_draws, num_verts, &rects[0]);
        ID3D12GraphicsCommandList_OMSetRenderTargets(l, 1, &rtv, FALSE, &dsv);
    }

    for (i = 0; i < over; i++)
    {
        const hw_draw_t *d = &draws[i];
        int sc = (d->flags & HW_DRAW_SCISSOR) ? 1 : 0;

        if (d->tex0 < 0 || d->tex1 < 0 || !d12_tex[d->tex0].used || !d12_tex[d->tex1].used)
            continue;
        if (d->vb != HW_VB_STREAM && (d->vb < 0 || !d12_vbs[d->vb]))
            continue;
        if (d->flags & HW_DRAW_GRAB)
        {
            ID3D12Resource *to = d12_tex[d->tex0].res;
            d12_transition(s->color, 0, D3D12_RESOURCE_STATE_RENDER_TARGET,
                           D3D12_RESOURCE_STATE_COPY_SOURCE);
            d12_transition(to, 0, D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE,
                           D3D12_RESOURCE_STATE_COPY_DEST);
            ID3D12GraphicsCommandList_CopyResource(l, to, s->color);
            d12_transition(to, 0, D3D12_RESOURCE_STATE_COPY_DEST,
                           D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE);
            d12_transition(s->color, 0, D3D12_RESOURCE_STATE_COPY_SOURCE,
                           D3D12_RESOURCE_STATE_RENDER_TARGET);
        }
        if (d->pipe != cur_pipe)
        {
            ID3D12GraphicsCommandList_SetPipelineState(l, d12_pso[d->pipe]);
            cur_pipe = d->pipe;
        }
        if (sc != cur_sc)
        {
            ID3D12GraphicsCommandList_RSSetScissorRects(l, 1, &rects[sc]);
            cur_sc = sc;
        }
        d12_bind_vertices(s, d, num_verts, false, &cur_vb);
        if (d->consts != cur_consts)
        {
            ID3D12GraphicsCommandList_SetGraphicsRootConstantBufferView(l, 0,
                    ID3D12Resource_GetGPUVirtualAddress(s->consts)
                    + (UINT64)d->consts * D12_CB_STRIDE);
            cur_consts = d->consts;
        }
        if (d->tex0 != cur_t0)
        {
            ID3D12GraphicsCommandList_SetGraphicsRootDescriptorTable(l, 1,
                    d12_gpu(d12_srv_heap, d12_srv_size, d12_tex[d->tex0].view));
            ID3D12GraphicsCommandList_SetGraphicsRootDescriptorTable(l, 3,
                    d12_gpu(d12_sampler_heap, d12_sampler_size, (unsigned)
                            HW_SAMPLER(d12_tex[d->tex0].levels, d12_tex[d->tex0].linear)
                            + (d12_tex[d->tex0].levels > 1
                               ? hw_view.sharper * HW_FILTER_COUNT : 0)));
            cur_t0 = d->tex0;
        }
        if (d->tex1 != cur_t1)
        {
            ID3D12GraphicsCommandList_SetGraphicsRootDescriptorTable(l, 2,
                    d12_gpu(d12_srv_heap, d12_srv_size, d12_tex[d->tex1].view));
            ID3D12GraphicsCommandList_SetGraphicsRootDescriptorTable(l, 4,
                    d12_gpu(d12_sampler_heap, d12_sampler_size, (unsigned)
                            HW_SAMPLER(d12_tex[d->tex1].levels, d12_tex[d->tex1].linear)));
            cur_t1 = d->tex1;
        }
        ID3D12GraphicsCommandList_DrawIndexedInstanced(l, d->count, d->instances, d->first, 0, 0);
    }
    if (over < num_draws)
    {
        /* (the block of the motion pass has the way) */
        ID3D12GraphicsCommandList_SetPipelineState(l, d12_laid_pso);
        ID3D12GraphicsCommandList_RSSetScissorRects(l, 1, &rects[0]);
        ID3D12GraphicsCommandList_SetGraphicsRootConstantBufferView(l, 0,
                ID3D12Resource_GetGPUVirtualAddress(s->consts)
                + (UINT64)num_consts * D12_CB_STRIDE);
        ID3D12GraphicsCommandList_SetGraphicsRootDescriptorTable(l, 1,
                d12_gpu(d12_srv_heap, d12_srv_size, D12_SRV_LAYER(d12_cur_index)));
        ID3D12GraphicsCommandList_DrawInstanced(l, 3, 1, 0, 0);
    }

    d12_transition(s->color, 0, D3D12_RESOURCE_STATE_RENDER_TARGET, d12_if->required_state);
    d12_transition(s->depth, 0, D3D12_RESOURCE_STATE_DEPTH_WRITE,
                   D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE);

    /* Motion vectors for the upscaler, from depth and the two views. */
    if (mv_pass && hw_cs)
    {
        d12_transition(s->mv, 0, D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE,
                       D3D12_RESOURCE_STATE_RENDER_TARGET);
        ID3D12GraphicsCommandList_OMSetRenderTargets(l, 1, &mv_rtv, FALSE, NULL);
        ID3D12GraphicsCommandList_SetPipelineState(l, d12_cs_motion);
        ID3D12GraphicsCommandList_DrawInstanced(l, 3, 1, 0, 0);
        d12_transition(s->mv, 0, D3D12_RESOURCE_STATE_RENDER_TARGET,
                       D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE);
    }
    else if (mv_pass)
    {
        hw_consts_t mvc;
        memset(&mvc, 0, sizeof(mvc));
        memcpy(mvc.mvp, hw_view.reproject, sizeof(mvc.mvp));
        mvc.params[0] = hw_view.jitter[0] * 2.0f / (float)d12_w;
        mvc.params[1] = -hw_view.jitter[1] * 2.0f / (float)d12_h;
        mvc.color[0]  = 1.0f;   /* clip space +Y is up */
        mvc.tone[0]   = hw_view.jitter[0];
        mvc.tone[1]   = hw_view.jitter[1];
        mvc.tone[2]   = (float)(d12_w - 1);
        mvc.tone[3]   = (float)(d12_h - 1);
        memcpy((char *)s->consts_ptr + (size_t)num_consts * D12_CB_STRIDE, &mvc, sizeof(mvc));

        d12_transition(s->mv, 0, D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE,
                       D3D12_RESOURCE_STATE_RENDER_TARGET);
        ID3D12GraphicsCommandList_OMSetRenderTargets(l, 1, &mv_rtv, FALSE, NULL);
        ID3D12GraphicsCommandList_ClearRenderTargetView(l, mv_rtv, clear_mv, 0, NULL);
        ID3D12GraphicsCommandList_RSSetScissorRects(l, 1, &rects[0]);
        ID3D12GraphicsCommandList_SetPipelineState(l, d12_mv_pso);
        ID3D12GraphicsCommandList_SetGraphicsRootConstantBufferView(l, 0,
                ID3D12Resource_GetGPUVirtualAddress(s->consts)
                + (UINT64)num_consts * D12_CB_STRIDE);
        ID3D12GraphicsCommandList_SetGraphicsRootDescriptorTable(l, 1,
                d12_gpu(d12_srv_heap, d12_srv_size, D12_SRV_DEPTH(d12_cur_index)));
        ID3D12GraphicsCommandList_SetGraphicsRootDescriptorTable(l, 2,
                d12_gpu(d12_srv_heap, d12_srv_size, D12_SRV_DEPTH(d12_cur_index)));
        ID3D12GraphicsCommandList_SetGraphicsRootDescriptorTable(l, 3,
                d12_gpu(d12_sampler_heap, d12_sampler_size, 0));
        ID3D12GraphicsCommandList_SetGraphicsRootDescriptorTable(l, 4,
                d12_gpu(d12_sampler_heap, d12_sampler_size, 0));
        ID3D12GraphicsCommandList_DrawInstanced(l, 3, 1, 0, 0);

        /* Entities that moved, over what the depth pass wrote. */
        cur_pipe = -1;
        cur_vb   = -2;
        for (i = 0; i < num_draws; i++)
        {
            const hw_draw_t *d = &draws[i];

            if (d->motion == HW_NO_MOTION || d->motion >= num_consts)
                continue;
            if (d->vb != HW_VB_STREAM && (d->vb < 0 || !d12_vbs[d->vb]))
                continue;
            if (cur_pipe < 0)
                ID3D12GraphicsCommandList_RSSetScissorRects(l, 1, &rects[1]);
            if (d->flags & HW_DRAW_CUT)
            {
                if (d->tex0 < 0 || !d12_tex[d->tex0].used)
                    continue;
                if (cur_pipe != HW_IN_ALL)
                    ID3D12GraphicsCommandList_SetPipelineState(l, d12_cut_pso);
                cur_pipe = HW_IN_ALL;
                ID3D12GraphicsCommandList_SetGraphicsRootDescriptorTable(l, 2,
                        d12_gpu(d12_srv_heap, d12_srv_size, d12_tex[d->tex0].view));
            }
            else if (cur_pipe != hw_pipe_desc[d->pipe].input)
            {
                cur_pipe = hw_pipe_desc[d->pipe].input;
                ID3D12GraphicsCommandList_SetPipelineState(l, d12_motion_pso[cur_pipe]);
            }
            d12_bind_vertices(s, d, num_verts, true, &cur_vb);
            ID3D12GraphicsCommandList_SetGraphicsRootConstantBufferView(l, 0,
                    ID3D12Resource_GetGPUVirtualAddress(s->consts)
                    + (UINT64)d->motion * D12_CB_STRIDE);
            ID3D12GraphicsCommandList_DrawIndexedInstanced(l, d->count, d->instances, d->first, 0, 0);
        }

        /* And what is over the view stays. */
        cur_pipe = -1;
        for (i = 0; i < num_draws; i++)
        {
            const hw_draw_t *d = &draws[i];

            if (d->motion != HW_STAYS || d->tex0 < 0 || !d12_tex[d->tex0].used)
                continue;
            if (cur_pipe < 0)
            {
                cur_pipe = 0;
                ID3D12GraphicsCommandList_RSSetScissorRects(l, 1, &rects[0]);
                ID3D12GraphicsCommandList_SetPipelineState(l, d12_still_pso);
            }
            d12_bind_vertices(s, d, num_verts, true, &cur_vb);
            ID3D12GraphicsCommandList_SetGraphicsRootConstantBufferView(l, 0,
                    ID3D12Resource_GetGPUVirtualAddress(s->consts)
                    + (UINT64)d->consts * D12_CB_STRIDE);
            ID3D12GraphicsCommandList_SetGraphicsRootDescriptorTable(l, 1,
                    d12_gpu(d12_srv_heap, d12_srv_size, d12_tex[d->tex0].view));
            ID3D12GraphicsCommandList_DrawIndexedInstanced(l, d->count, d->instances, d->first, 0, 0);
        }
        d12_transition(s->mv, 0, D3D12_RESOURCE_STATE_RENDER_TARGET,
                       D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE);
    }

    if (mv_pass)
        d12_mask_record(s, draws, num_draws, num_verts, rects);

    ID3D12GraphicsCommandList_Close(l);
    lists[0] = (ID3D12CommandList *)l;
    ID3D12CommandQueue_ExecuteCommandLists(d12_queue, 1, lists);
    s->fence_value = ++d12_fence_next;
    ID3D12CommandQueue_Signal(d12_queue, d12_fence, s->fence_value);

    if (mv_pass && d12_up && d12_up->set_inputs)
    {
        struct retro_hw_upscaler_inputs *in = &s->up_in;
        memset(in, 0, sizeof(*in));
        in->flags = hw_view.reset ? RETRO_HW_UPSCALER_RESET : 0;
        in->motion_vectors.image  = (uint64_t)(size_t)s->mv;
        in->motion_vectors.format = (unsigned)DXGI_FORMAT_R16G16_FLOAT;
        in->motion_vectors.state  = (unsigned)D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE;
        in->motion_vectors.width  = (unsigned)d12_w;
        in->motion_vectors.height = (unsigned)d12_h;
        in->depth.image  = (uint64_t)(size_t)s->depth;
        in->depth.format = (unsigned)DXGI_FORMAT_R32_TYPELESS;
        in->depth.state  = (unsigned)D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE;
        in->depth.width  = (unsigned)d12_w;
        in->depth.height = (unsigned)d12_h;
        in->transparency_mask        = in->motion_vectors;
        in->transparency_mask.image  = (uint64_t)(size_t)s->mask;
        in->transparency_mask.format = (unsigned)DXGI_FORMAT_R8_UNORM;
        in->jitter_x     = hw_view.jitter[0];
        in->jitter_y     = hw_view.jitter[1];
        in->mv_scale_x   = (float)d12_w;
        in->mv_scale_y   = -(float)d12_h;   /* the shader's +Y is up */
        if (hw_cs)
        {
            in->flags     |= RETRO_HW_UPSCALER_DEPTH_INVERTED;
            in->mv_scale_x = in->mv_scale_y = 1.0f;
        }
        d12_up->set_inputs(d12_up->handle, in);
    }

    if (d12_v2 && d12_if->set_texture_fenced)
        d12_if->set_texture_fenced(d12_if->handle, s->color, DXGI_FORMAT_R8G8B8A8_UNORM,
                                   d12_fence, s->fence_value);
    else
        d12_if->set_texture(d12_if->handle, s->color, DXGI_FORMAT_R8G8B8A8_UNORM);
    d12_retired_tick();
    d12_cur = NULL;
}

static unsigned hwd12_generation(void)
{
    return d12_generation;
}

static void d12_resources_destroy(void)
{
    unsigned i;
    d12_drain();
    d12_cur = NULL;
    for (i = 0; i < HW_MAX_TEXTURES; i++)
    {
        D12_RELEASE(d12_tex[i].res);
        d12_tex[i].used = 0;
    }
    for (i = 0; i < D12_MAX_VBS; i++)
        D12_RELEASE(d12_vbs[i]);
    d12_targets_destroy();
    d12_collect(~(UINT64)0);
    for (i = 0; i < D12_MAX_SLOTS; i++)
    {
        d12_slot_t *s = &d12_slots[i];
        d12_slot_collect(s);
        D12_RELEASE(s->list);
        D12_RELEASE(s->alloc);
        D12_RELEASE(s->verts);
        D12_RELEASE(s->indices);
        D12_RELEASE(s->consts);
        D12_RELEASE(s->staging);
        memset(s, 0, sizeof(*s));
    }
    for (i = 0; i < HW_PIPE_COUNT; i++)
        D12_RELEASE(d12_pso[i]);
    D12_RELEASE(d12_mv_pso);
    D12_RELEASE(d12_still_pso);
    D12_RELEASE(d12_cut_pso);
    for (i = 0; i < 4; i++)
        D12_RELEASE(d12_mask_pso[i]);
    for (i = 0; i < 2; i++)
        D12_RELEASE(d12_layer_pso[i]);
    D12_RELEASE(d12_laid_pso);
    for (i = 0; i < HW_IN_COUNT; i++)
        D12_RELEASE(d12_motion_pso[i]);
    for (i = 0; i < HW_CS_COUNT; i++)
        D12_RELEASE(d12_cs_pso[i]);
    D12_RELEASE(d12_cs_final);
    D12_RELEASE(d12_cs_depth);
    D12_RELEASE(d12_cs_motion);
    D12_RELEASE(d12_cs_mask);
    D12_RELEASE(d12_cs_rootsig);
    D12_RELEASE(d12_cs_frame);
    D12_RELEASE(d12_cs_texels);
    D12_RELEASE(d12_rootsig);
    D12_RELEASE(d12_srv_heap);
    D12_RELEASE(d12_sampler_heap);
    D12_RELEASE(d12_rtv_heap);
    D12_RELEASE(d12_dsv_heap);
    D12_RELEASE(d12_fence);
    if (d12_event)
        CloseHandle(d12_event);
    d12_event = NULL;
}

static ID3D12DescriptorHeap *d12_heap(D3D12_DESCRIPTOR_HEAP_TYPE type, UINT count,
                                      qboolean shader_visible)
{
    D3D12_DESCRIPTOR_HEAP_DESC hd;
    ID3D12DescriptorHeap *h = NULL;
    memset(&hd, 0, sizeof(hd));
    hd.Type           = type;
    hd.NumDescriptors = count;
    hd.Flags          = shader_visible ? D3D12_DESCRIPTOR_HEAP_FLAG_SHADER_VISIBLE
                                       : D3D12_DESCRIPTOR_HEAP_FLAG_NONE;
    ID3D12Device_CreateDescriptorHeap(d12_dev, &hd, &d12_iid_heap, (void **)&h);
    return h;
}

typedef HRESULT (WINAPI *d12_serialize_t)(const D3D12_ROOT_SIGNATURE_DESC *,
        D3D_ROOT_SIGNATURE_VERSION, ID3DBlob **, ID3DBlob **);

static qboolean d12_rootsig_make(const D3D12_ROOT_SIGNATURE_DESC *desc,
                                 ID3D12RootSignature **sig)
{
    ID3DBlob *blob = NULL, *err = NULL;
    HMODULE dll = GetModuleHandleA("d3d12.dll");
    d12_serialize_t serialize = dll
        ? (d12_serialize_t)(void *)GetProcAddress(dll, "D3D12SerializeRootSignature") : NULL;
    HRESULT hr;

    if (!serialize)
        return false;
    hr = serialize(desc, D3D_ROOT_SIGNATURE_VERSION_1, &blob, &err);
    if (err)
        ID3D10Blob_Release(err);
    if (FAILED(hr) || !blob)
        return false;
    hr = ID3D12Device_CreateRootSignature(d12_dev, 0, ID3D10Blob_GetBufferPointer(blob),
            ID3D10Blob_GetBufferSize(blob), &d12_iid_rootsig, (void **)sig);
    ID3D10Blob_Release(blob);
    return SUCCEEDED(hr);
}

/* The compute renderer's: the constants in b1, u0, and t0 to t2 */
static qboolean d12_cs_rootsig_create(void)
{
    D3D12_ROOT_PARAMETER params[5];
    D3D12_ROOT_SIGNATURE_DESC desc;
    int i;

    memset(params, 0, sizeof(params));
    params[0].ParameterType            = D3D12_ROOT_PARAMETER_TYPE_32BIT_CONSTANTS;
    params[0].Constants.ShaderRegister = 1;
    params[0].Constants.Num32BitValues = 8;
    params[1].ParameterType            = D3D12_ROOT_PARAMETER_TYPE_UAV;
    for (i = 0; i < 3; i++)
    {
        params[2 + i].ParameterType             = D3D12_ROOT_PARAMETER_TYPE_SRV;
        params[2 + i].Descriptor.ShaderRegister = (UINT)i;
    }
    for (i = 0; i < 5; i++)
        params[i].ShaderVisibility = D3D12_SHADER_VISIBILITY_ALL;
    memset(&desc, 0, sizeof(desc));
    desc.NumParameters = 5;
    desc.pParameters   = params;
    return d12_rootsig_make(&desc, &d12_cs_rootsig);
}

static qboolean d12_rootsig_create(void)
{
    D3D12_DESCRIPTOR_RANGE ranges[4];
    D3D12_ROOT_PARAMETER params[5];
    D3D12_ROOT_SIGNATURE_DESC desc;
    int i;

    memset(ranges, 0, sizeof(ranges));
    memset(params, 0, sizeof(params));
    params[0].ParameterType             = D3D12_ROOT_PARAMETER_TYPE_CBV;
    params[0].Descriptor.ShaderRegister = 0;
    params[0].ShaderVisibility          = D3D12_SHADER_VISIBILITY_ALL;
    for (i = 0; i < 4; i++)
    {
        /* t1, t2, s1, s2 */
        ranges[i].RangeType          = i < 2 ? D3D12_DESCRIPTOR_RANGE_TYPE_SRV
                                             : D3D12_DESCRIPTOR_RANGE_TYPE_SAMPLER;
        ranges[i].NumDescriptors     = 1;
        ranges[i].BaseShaderRegister = (UINT)(i % 2) + 1;
        params[i + 1].ParameterType  = D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE;
        params[i + 1].DescriptorTable.NumDescriptorRanges = 1;
        params[i + 1].DescriptorTable.pDescriptorRanges   = &ranges[i];
        params[i + 1].ShaderVisibility = D3D12_SHADER_VISIBILITY_PIXEL;
    }
    memset(&desc, 0, sizeof(desc));
    desc.NumParameters = 5;
    desc.pParameters   = params;
    desc.Flags         = D3D12_ROOT_SIGNATURE_FLAG_ALLOW_INPUT_ASSEMBLER_INPUT_LAYOUT;
    return d12_rootsig_make(&desc, &d12_rootsig);
}

static ID3D12PipelineState *d12_pipeline(const void *vs, size_t vs_len,
                                         const void *fs, size_t fs_len,
                                         const hw_pipe_desc_t *p, DXGI_FORMAT rt,
                                         qboolean vertex_input, qboolean depth_target,
                                         ID3D12RootSignature *rootsig)
{
    static const D3D12_INPUT_ELEMENT_DESC elems[4] = {
        { "TEXCOORD", 0, DXGI_FORMAT_R32G32B32_FLOAT, 0, 0,  D3D12_INPUT_CLASSIFICATION_PER_VERTEX_DATA, 0 },
        { "TEXCOORD", 1, DXGI_FORMAT_R32G32_FLOAT,    0, 12, D3D12_INPUT_CLASSIFICATION_PER_VERTEX_DATA, 0 },
        { "TEXCOORD", 2, DXGI_FORMAT_R32G32_FLOAT,    0, 20, D3D12_INPUT_CLASSIFICATION_PER_VERTEX_DATA, 0 },
        { "TEXCOORD", 3, DXGI_FORMAT_R8G8B8A8_UNORM,  0, 28, D3D12_INPUT_CLASSIFICATION_PER_VERTEX_DATA, 0 }
    };
    /* texture coordinates, then the two poses, and in the motion pass
     * those of the last frame */
    static const D3D12_INPUT_ELEMENT_DESC posed[7] = {
        { "TEXCOORD", 0, DXGI_FORMAT_R32G32_FLOAT,   0, 0, D3D12_INPUT_CLASSIFICATION_PER_VERTEX_DATA, 0 },
        { "TEXCOORD", 1, DXGI_FORMAT_R8G8B8A8_UNORM, 1, 0, D3D12_INPUT_CLASSIFICATION_PER_VERTEX_DATA, 0 },
        { "TEXCOORD", 2, DXGI_FORMAT_R8G8B8A8_UNORM, 1, 4, D3D12_INPUT_CLASSIFICATION_PER_VERTEX_DATA, 0 },
        { "TEXCOORD", 3, DXGI_FORMAT_R8G8B8A8_UNORM, 2, 0, D3D12_INPUT_CLASSIFICATION_PER_VERTEX_DATA, 0 },
        { "TEXCOORD", 4, DXGI_FORMAT_R8G8B8A8_UNORM, 2, 4, D3D12_INPUT_CLASSIFICATION_PER_VERTEX_DATA, 0 },
        { "TEXCOORD", 5, DXGI_FORMAT_R8G8B8A8_UNORM, 3, 0, D3D12_INPUT_CLASSIFICATION_PER_VERTEX_DATA, 0 },
        { "TEXCOORD", 6, DXGI_FORMAT_R8G8B8A8_UNORM, 4, 0, D3D12_INPUT_CLASSIFICATION_PER_VERTEX_DATA, 0 }
    };
    static const D3D12_INPUT_ELEMENT_DESC particles[4] = {
        { "TEXCOORD", 0, DXGI_FORMAT_R32G32_FLOAT,    0, 0,  D3D12_INPUT_CLASSIFICATION_PER_VERTEX_DATA,   0 },
        { "TEXCOORD", 1, DXGI_FORMAT_R32G32B32_FLOAT, 1, 0,  D3D12_INPUT_CLASSIFICATION_PER_INSTANCE_DATA, 1 },
        { "TEXCOORD", 2, DXGI_FORMAT_R8G8B8A8_UNORM,  1, 12, D3D12_INPUT_CLASSIFICATION_PER_INSTANCE_DATA, 1 },
        { "TEXCOORD", 3, DXGI_FORMAT_R32G32B32_FLOAT, 2, 0,  D3D12_INPUT_CLASSIFICATION_PER_INSTANCE_DATA, 1 }
    };
    static const D3D12_INPUT_ELEMENT_DESC *const inputs[HW_IN_ALL] = {
        elems, posed, particles, posed, particles
    };
    static const UINT num_inputs[HW_IN_ALL] = { 4, 5, 3, 7, 4 };
    D3D12_GRAPHICS_PIPELINE_STATE_DESC d;
    ID3D12PipelineState *pso = NULL;

    memset(&d, 0, sizeof(d));
    d.pRootSignature     = rootsig;
    d.VS.pShaderBytecode = vs;
    d.VS.BytecodeLength  = vs_len;
    d.PS.pShaderBytecode = fs;
    d.PS.BytecodeLength  = fs_len;
    d.BlendState.RenderTarget[0].RenderTargetWriteMask = D3D12_COLOR_WRITE_ENABLE_ALL;
    d.BlendState.RenderTarget[0].SrcBlend       = D3D12_BLEND_ONE;
    d.BlendState.RenderTarget[0].DestBlend      = D3D12_BLEND_ZERO;
    d.BlendState.RenderTarget[0].BlendOp        = D3D12_BLEND_OP_ADD;
    d.BlendState.RenderTarget[0].SrcBlendAlpha  = D3D12_BLEND_ONE;
    d.BlendState.RenderTarget[0].DestBlendAlpha = D3D12_BLEND_ZERO;
    d.BlendState.RenderTarget[0].BlendOpAlpha   = D3D12_BLEND_OP_ADD;
    if (p->blend)
    {
        d.BlendState.RenderTarget[0].BlendEnable    = TRUE;
        d.BlendState.RenderTarget[0].SrcBlend       = p->blend == HW_BLEND_LAID
                                                       ? D3D12_BLEND_ONE : D3D12_BLEND_SRC_ALPHA;
        d.BlendState.RenderTarget[0].DestBlend      = p->blend == 2 ? D3D12_BLEND_ONE
                                                       : D3D12_BLEND_INV_SRC_ALPHA;
        d.BlendState.RenderTarget[0].SrcBlendAlpha  = p->blend == HW_BLEND_LAYER
                                                       ? D3D12_BLEND_ONE : D3D12_BLEND_ZERO;
        d.BlendState.RenderTarget[0].DestBlendAlpha = p->blend == HW_BLEND_LAYER
                                                       ? D3D12_BLEND_INV_SRC_ALPHA
                                                       : D3D12_BLEND_ONE;
    }
    d.SampleMask                       = 0xffffffffu;
    d.RasterizerState.FillMode         = D3D12_FILL_MODE_SOLID;
    d.RasterizerState.CullMode         = p->cull ? D3D12_CULL_MODE_BACK : D3D12_CULL_MODE_NONE;
    d.RasterizerState.DepthClipEnable  = TRUE;
    d.DepthStencilState.DepthEnable    = p->depth_test ? TRUE : FALSE;
    d.DepthStencilState.DepthWriteMask = p->depth_write ? D3D12_DEPTH_WRITE_MASK_ALL
                                                        : D3D12_DEPTH_WRITE_MASK_ZERO;
    d.DepthStencilState.DepthFunc      = D3D12_COMPARISON_FUNC_LESS_EQUAL;
    if (vertex_input)
    {
        d.InputLayout.pInputElementDescs = inputs[p->input];
        d.InputLayout.NumElements        = num_inputs[p->input];
    }
    if (depth_target)
        d.DSVFormat = DXGI_FORMAT_D32_FLOAT;
    d.PrimitiveTopologyType = D3D12_PRIMITIVE_TOPOLOGY_TYPE_TRIANGLE;
    d.NumRenderTargets      = 1;
    d.RTVFormats[0]         = rt;
    d.SampleDesc.Count      = 1;
    ID3D12Device_CreateGraphicsPipelineState(d12_dev, &d, &d12_iid_pso, (void **)&pso);
    return pso;
}

static qboolean d12_cs_create(void)
{
    static const hw_pipe_desc_t final_desc = { 0, 0, 0, 0, 0, 0 };
    static const hw_pipe_desc_t depth_desc = { 0, 1, 1, 0, 0, 0 };
    static const void *const code[HW_CS_COUNT] = {
        dxil_cs_spans_cs, dxil_cs_pixels_cs, dxil_cs_warp_cs, dxil_cs_models_cs
    };
    static const size_t len[HW_CS_COUNT] = {
        sizeof(dxil_cs_spans_cs), sizeof(dxil_cs_pixels_cs), sizeof(dxil_cs_warp_cs),
        sizeof(dxil_cs_models_cs)
    };
    unsigned i;

    d12_cs_frame  = d12_buffer_flags(hw_cs->frame_size, false, NULL,
            D3D12_RESOURCE_STATE_COMMON, D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS);
    d12_cs_texels = d12_buffer(hw_cs->texels_size, false, NULL, D3D12_RESOURCE_STATE_COMMON);
    if (!d12_cs_frame || !d12_cs_texels || !d12_cs_rootsig_create())
        return false;
    for (i = 0; i < HW_CS_COUNT; i++)
    {
        D3D12_COMPUTE_PIPELINE_STATE_DESC d;

        memset(&d, 0, sizeof(d));
        d.pRootSignature     = d12_cs_rootsig;
        d.CS.pShaderBytecode = code[i];
        d.CS.BytecodeLength  = len[i];
        if (FAILED(ID3D12Device_CreateComputePipelineState(d12_dev, &d, &d12_iid_pso,
                        (void **)&d12_cs_pso[i])))
            return false;
    }
    d12_cs_final = d12_pipeline(dxil_cs_final_vs, sizeof(dxil_cs_final_vs), dxil_cs_final_fs,
                                sizeof(dxil_cs_final_fs), &final_desc,
                                DXGI_FORMAT_R8G8B8A8_UNORM, false, true, d12_cs_rootsig);
    d12_cs_depth = d12_pipeline(dxil_cs_final_vs, sizeof(dxil_cs_final_vs), dxil_cs_depth_fs,
                                sizeof(dxil_cs_depth_fs), &depth_desc,
                                DXGI_FORMAT_R8G8B8A8_UNORM, false, true, d12_cs_rootsig);
    d12_cs_motion = d12_pipeline(dxil_cs_final_vs, sizeof(dxil_cs_final_vs), dxil_cs_motion_fs,
                                 sizeof(dxil_cs_motion_fs), &final_desc,
                                 DXGI_FORMAT_R16G16_FLOAT, false, false, d12_cs_rootsig);
    d12_cs_mask = d12_pipeline(dxil_cs_final_vs, sizeof(dxil_cs_final_vs), dxil_cs_mask_fs,
                               sizeof(dxil_cs_mask_fs), &final_desc,
                               DXGI_FORMAT_R8_UNORM, false, false, d12_cs_rootsig);
    return d12_cs_final && d12_cs_depth && d12_cs_motion && d12_cs_mask;
}

static qboolean d12_resources_create(void)
{
    static const hw_pipe_desc_t mv_desc = { 0, 0, 0, 0, 0, 0 };
    static const hw_pipe_desc_t motion_desc[HW_IN_COUNT] = {
        { 0, 0, 0, 1, 0, HW_IN_VERTEX },
        { 0, 0, 0, 1, 0, HW_IN_POSES_WAS },
        { 0, 0, 0, 1, 0, HW_IN_PARTICLES_WAS }
    };
    static const void *const vs[HW_IN_COUNT] = {
        dxil_hw_vs, dxil_hw_model_vs, dxil_hw_particle_vs
    };
    static const size_t vs_len[HW_IN_COUNT] = {
        sizeof(dxil_hw_vs), sizeof(dxil_hw_model_vs), sizeof(dxil_hw_particle_vs)
    };
    const void *fs[HW_FS_COUNT];
    size_t fs_len[HW_FS_COUNT];
    D3D12_SAMPLER_DESC sd;
    unsigned i, mask;

    for (i = 0; i < D12_VIEWS; i++)
        d12_free_views[i] = (unsigned short)(D12_VIEWS - 1 - i);
    d12_num_free_views = D12_VIEWS;
    d12_dead_first     = d12_num_dead = 0;

    fs[HW_FS_LIT]    = dxil_hw_lit_fs;    fs_len[HW_FS_LIT]    = sizeof(dxil_hw_lit_fs);
    fs[HW_FS_TURB]   = dxil_hw_turb_fs;   fs_len[HW_FS_TURB]   = sizeof(dxil_hw_turb_fs);
    fs[HW_FS_SKY]    = dxil_hw_sky_fs;    fs_len[HW_FS_SKY]    = sizeof(dxil_hw_sky_fs);
    fs[HW_FS_FLAT]   = dxil_hw_flat_fs;   fs_len[HW_FS_FLAT]   = sizeof(dxil_hw_flat_fs);
    fs[HW_FS_WORLD]  = dxil_hw_world_fs;  fs_len[HW_FS_WORLD]  = sizeof(dxil_hw_world_fs);
    fs[HW_FS_LIGHT]  = dxil_hw_light_fs;  fs_len[HW_FS_LIGHT]  = sizeof(dxil_hw_light_fs);
    fs[HW_FS_PHONG]  = dxil_hw_phong_fs;  fs_len[HW_FS_PHONG]  = sizeof(dxil_hw_phong_fs);

    d12_srv_size     = ID3D12Device_GetDescriptorHandleIncrementSize(d12_dev, D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV);
    d12_sampler_size = ID3D12Device_GetDescriptorHandleIncrementSize(d12_dev, D3D12_DESCRIPTOR_HEAP_TYPE_SAMPLER);
    d12_rtv_size     = ID3D12Device_GetDescriptorHandleIncrementSize(d12_dev, D3D12_DESCRIPTOR_HEAP_TYPE_RTV);
    d12_dsv_size     = ID3D12Device_GetDescriptorHandleIncrementSize(d12_dev, D3D12_DESCRIPTOR_HEAP_TYPE_DSV);
    d12_srv_heap     = d12_heap(D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV, D12_VIEWS + D12_MAX_SLOTS * 2, true);
    d12_sampler_heap = d12_heap(D3D12_DESCRIPTOR_HEAP_TYPE_SAMPLER, D12_SAMPLERS, true);
    d12_rtv_heap     = d12_heap(D3D12_DESCRIPTOR_HEAP_TYPE_RTV, D12_MAX_SLOTS * 4, false);
    d12_dsv_heap     = d12_heap(D3D12_DESCRIPTOR_HEAP_TYPE_DSV, D12_MAX_SLOTS, false);
    if (!d12_srv_heap || !d12_sampler_heap || !d12_rtv_heap || !d12_dsv_heap)
        return false;

    memset(&sd, 0, sizeof(sd));
    sd.Filter         = D3D12_FILTER_MIN_MAG_MIP_POINT;
    sd.AddressU       = sd.AddressV = sd.AddressW = D3D12_TEXTURE_ADDRESS_MODE_WRAP;
    sd.ComparisonFunc = D3D12_COMPARISON_FUNC_NEVER;
    sd.MaxLOD         = D3D12_FLOAT32_MAX;
    ID3D12Device_CreateSampler(d12_dev, &sd, d12_cpu(d12_sampler_heap, d12_sampler_size, 0));
    for (i = 0; i < HW_FILTER_COUNT * HW_SHARP; i++)
    {
        sd.MipLODBias = HW_SHARP_BIAS(i / HW_FILTER_COUNT);
        sd.Filter = (i & HW_FILTER_LINEAR) ? D3D12_FILTER_MIN_MAG_LINEAR_MIP_POINT
                                           : D3D12_FILTER_MIN_MAG_MIP_POINT;
        sd.MaxLOD = (i & HW_FILTER_NO_MIPS) ? 0.0f : D3D12_FLOAT32_MAX;
        ID3D12Device_CreateSampler(d12_dev, &sd,
                d12_cpu(d12_sampler_heap, d12_sampler_size, HW_SAMPLER_LEVEL(i)));
    }
    sd.MipLODBias = 0.0f;
    sd.MaxLOD   = D3D12_FLOAT32_MAX;
    sd.Filter   = D3D12_FILTER_MIN_MAG_LINEAR_MIP_POINT;
    sd.AddressU = sd.AddressV = sd.AddressW = D3D12_TEXTURE_ADDRESS_MODE_CLAMP;
    ID3D12Device_CreateSampler(d12_dev, &sd, d12_cpu(d12_sampler_heap, d12_sampler_size, 1));

    if (!d12_rootsig_create())
        return false;
    for (i = 0; i < HW_PIPE_COUNT; i++)
    {
        const hw_pipe_desc_t *p = &hw_pipe_desc[i];
        d12_pso[i] = d12_pipeline(vs[p->input], vs_len[p->input],
                                  fs[p->fs], fs_len[p->fs], p,
                                  DXGI_FORMAT_R8G8B8A8_UNORM, true, true, d12_rootsig);
        if (!d12_pso[i])
            return false;
    }
    for (i = 0; i < 2; i++)
    {
        hw_pipe_desc_t desc = hw_pipe_desc[i ? HW_PIPE_2D_ADD : HW_PIPE_2D];

        if (!i)
            desc.blend = HW_BLEND_LAYER;
        d12_layer_pso[i] = d12_pipeline(vs[desc.input], vs_len[desc.input], fs[desc.fs],
                                        fs_len[desc.fs], &desc, DXGI_FORMAT_R8G8B8A8_UNORM,
                                        true, false, d12_rootsig);
        if (!d12_layer_pso[i])
            return false;
    }
    {
        hw_pipe_desc_t desc = mv_desc;

        desc.blend   = HW_BLEND_LAID;
        d12_laid_pso = d12_pipeline(dxil_hw_mv_vs, sizeof(dxil_hw_mv_vs), dxil_hw_layer_fs,
                                    sizeof(dxil_hw_layer_fs), &desc, DXGI_FORMAT_R8G8B8A8_UNORM,
                                    false, true, d12_rootsig);
        if (!d12_laid_pso)
            return false;
    }
    d12_mv_pso = d12_pipeline(dxil_hw_mv_vs, sizeof(dxil_hw_mv_vs), dxil_hw_mv_fs,
                              sizeof(dxil_hw_mv_fs), &mv_desc, DXGI_FORMAT_R16G16_FLOAT, false,
                              false, d12_rootsig);
    if (!d12_mv_pso)
        return false;
    d12_motion_pso[0] = d12_pipeline(dxil_hw_motion_vs, sizeof(dxil_hw_motion_vs),
            dxil_hw_motion_fs, sizeof(dxil_hw_motion_fs), &motion_desc[0],
            DXGI_FORMAT_R16G16_FLOAT, true, false, d12_rootsig);
    d12_motion_pso[1] = d12_pipeline(dxil_hw_motion_model_vs, sizeof(dxil_hw_motion_model_vs),
            dxil_hw_motion_fs, sizeof(dxil_hw_motion_fs), &motion_desc[1],
            DXGI_FORMAT_R16G16_FLOAT, true, false, d12_rootsig);
    d12_motion_pso[2] = d12_pipeline(dxil_hw_motion_particle_vs,
            sizeof(dxil_hw_motion_particle_vs),
            dxil_hw_motion_fs, sizeof(dxil_hw_motion_fs), &motion_desc[2],
            DXGI_FORMAT_R16G16_FLOAT, true, false, d12_rootsig);
    d12_cut_pso   = d12_pipeline(dxil_hw_motion_vs, sizeof(dxil_hw_motion_vs),
            dxil_hw_motion_cut_fs, sizeof(dxil_hw_motion_cut_fs), &motion_desc[0],
            DXGI_FORMAT_R16G16_FLOAT, true, false, d12_rootsig);
    for (i = 0; i < 4; i++)
    {
        static const void *const mask[4] = { dxil_hw_mask_fs, dxil_hw_mask_fs,
                                             dxil_hw_mask_turb_fs, dxil_hw_still_fs };
        static const size_t len[4] = { sizeof(dxil_hw_mask_fs), sizeof(dxil_hw_mask_fs),
                                       sizeof(dxil_hw_mask_turb_fs), sizeof(dxil_hw_still_fs) };
        hw_pipe_desc_t desc = i == 3 ? mv_desc : motion_desc[0];

        desc.cull       = i == 1 || i == 2;
        d12_mask_pso[i] = d12_pipeline(dxil_hw_vs, sizeof(dxil_hw_vs), mask[i], len[i],
                &desc, DXGI_FORMAT_R8_UNORM, true, false, d12_rootsig);
        if (!d12_mask_pso[i])
            return false;
    }
    d12_still_pso = d12_pipeline(dxil_hw_vs, sizeof(dxil_hw_vs), dxil_hw_still_fs,
            sizeof(dxil_hw_still_fs), &mv_desc, DXGI_FORMAT_R16G16_FLOAT, true, false, d12_rootsig);
    if (!d12_motion_pso[0] || !d12_motion_pso[1] || !d12_motion_pso[2] || !d12_still_pso
        || !d12_cut_pso)
        return false;
    hw_gpu_poses = hw_gpu_lights = hw_gpu_particles = true;
    hw_can_grab  = 1;

    if (FAILED(ID3D12Device_CreateFence(d12_dev, 0, D3D12_FENCE_FLAG_NONE, &d12_iid_fence,
                    (void **)&d12_fence)))
        return false;
    d12_fence_next = 0;
    d12_event      = CreateEventA(NULL, FALSE, FALSE, NULL);

    /* The frame being drawn and the three before it, which the frontend
     * may still be showing or holding for its video thread. */
    (void)mask;
    d12_num_slots = 4;
    d12_ring      = 0;
    for (i = 0; i < d12_num_slots; i++)
    {
        d12_slot_t *s = &d12_slots[i];
        if (   FAILED(ID3D12Device_CreateCommandAllocator(d12_dev, D3D12_COMMAND_LIST_TYPE_DIRECT,
                        &d12_iid_allocator, (void **)&s->alloc))
            || FAILED(ID3D12Device_CreateCommandList(d12_dev, 0, D3D12_COMMAND_LIST_TYPE_DIRECT,
                        s->alloc, NULL, &d12_iid_list, (void **)&s->list)))
            return false;
        ID3D12GraphicsCommandList_Close(s->list);
        s->verts   = d12_buffer(sizeof(hw_vertex_t) * HW_MAX_VERTS, true, &s->verts_ptr, 0);
        s->indices = d12_buffer(sizeof(unsigned) * HW_MAX_INDICES, true, &s->indices_ptr, 0);
        s->consts  = d12_buffer((UINT64)D12_CB_STRIDE * (HW_MAX_CONSTS + 1), true, &s->consts_ptr, 0);
        s->staging = d12_buffer(D12_STAGING_SIZE, true, &s->staging_ptr, 0);
        if (!s->verts || !s->indices || !s->consts || !s->staging)
            return false;
    }
    return !hw_cs || d12_cs_create();
}

static void hwd12_context_destroy(void)
{
    hw_render_context_lost();
    d12_generation = 0;
    if (d12_dev)
        d12_resources_destroy();
    d12_dev   = NULL;
    d12_queue = NULL;
    d12_if    = NULL;
    d12_up    = NULL;
}

static void hwd12_context_reset(void)
{
    const struct retro_hw_render_interface *base = NULL;

    if (d12_dev)
        hwd12_context_destroy();
    if (   !environ_cb(RETRO_ENVIRONMENT_GET_HW_RENDER_INTERFACE, (void *)&base)
        || !base || base->interface_type != RETRO_HW_RENDER_INTERFACE_D3D12)
    {
        if (log_cb)
            log_cb(RETRO_LOG_ERROR, "hw-d3d12: no Direct3D 12 render interface\n");
        return;
    }
    d12_if    = (const struct retro_hw_render_interface_d3d12 *)base;
    d12_dev   = d12_if->device;
    d12_queue = d12_if->queue;
    d12_v2    = d12_if->interface_version >= RETRO_HW_RENDER_INTERFACE_D3D12_VERSION_2;
    if (!d12_resources_create())
    {
        d12_resources_destroy();
        if (log_cb)
            log_cb(RETRO_LOG_ERROR, "hw-d3d12: could not create resources\n");
        return;
    }
    d12_up = NULL;
    if (   !environ_cb(RETRO_ENVIRONMENT_GET_HW_RENDER_UPSCALER_INTERFACE, (void *)&d12_up)
        || !d12_up || d12_up->interface_version < 1)
        d12_up = NULL;
    d12_generation = ++d12_counter;
    if (log_cb)
        log_cb(RETRO_LOG_INFO, "hw-d3d12: context up, interface version %u, %u frame slots\n",
               d12_if->interface_version, d12_num_slots);
}

static qboolean hwd12_init(void)
{
    struct retro_hw_render_context_negotiation_interface probe;
    const struct retro_hw_render_upscaler_interface *up = NULL;

    if (!environ_cb)
        return false;
    memset(&d12_hw, 0, sizeof(d12_hw));
    d12_hw.context_type    = RETRO_HW_CONTEXT_D3D12;
    d12_hw.version_major   = 12;
    d12_hw.version_minor   = 0;
    d12_hw.context_reset   = hwd12_context_reset;
    d12_hw.context_destroy = hwd12_context_destroy;
    if (!environ_cb(RETRO_ENVIRONMENT_SET_HW_RENDER, &d12_hw))
        return false;

    memset(&probe, 0, sizeof(probe));
    probe.interface_type    = RETRO_HW_RENDER_CONTEXT_NEGOTIATION_INTERFACE_D3D12;
    probe.interface_version = 0;
    if (   environ_cb(RETRO_ENVIRONMENT_GET_HW_RENDER_CONTEXT_NEGOTIATION_INTERFACE_SUPPORT, &probe)
        && probe.interface_version >= 1)
    {
        d12_neg.interface_type    = RETRO_HW_RENDER_CONTEXT_NEGOTIATION_INTERFACE_D3D12;
        d12_neg.interface_version = RETRO_HW_RENDER_CONTEXT_NEGOTIATION_INTERFACE_D3D12_VERSION;
        d12_neg.max_render_interface_version = RETRO_HW_RENDER_INTERFACE_D3D12_VERSION_2;
        environ_cb(RETRO_ENVIRONMENT_SET_HW_RENDER_CONTEXT_NEGOTIATION_INTERFACE, &d12_neg);
    }
    /* So that the frontend makes the context for its upscaler. */
    environ_cb(RETRO_ENVIRONMENT_GET_HW_RENDER_UPSCALER_INTERFACE, (void *)&up);
    return true;
}

static void hwd12_shutdown(void)
{
    if (d12_dev)
    {
        d12_generation = 0;
        d12_resources_destroy();
    }
}

const hw_device_t hw_device_d3d12 = {
    "direct3d12", RHI_BACKEND_D3D12, 1,
    hwd12_init, hwd12_shutdown, hwd12_generation,
    hwd12_tex_create, hwd12_tex_upload, hwd12_tex_destroy, hwd12_tex_lend,
    hwd12_vb_create, hwd12_vb_destroy,
    hwd12_frame_begin, hwd12_frame_end,
    hwd12_vb_lend, hwd12_vb_done
};

#else /* !RHI_HAVE_D3D12 */

static qboolean hwd12_init(void) { return false; }

const hw_device_t hw_device_d3d12 = {
    "direct3d12", RHI_BACKEND_D3D12, 1,
    hwd12_init, NULL, NULL, NULL, NULL, NULL, NULL, NULL, NULL, NULL
};

#endif
