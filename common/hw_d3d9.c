/*
 * Direct3D 9 device of the hardware rasteriser (hw_render.h).
 *
 * The shaders are bytecode the tree carries (shaders/generated/d3d9), made
 * of the GLSL the other devices' are by tools/shaders_regen.sh: nothing is
 * compiled here, and the frontend's compiler is not asked for.  There is
 * one set for shader model 3 and one for shader model 2, and a device gets
 * the one or the other (d9_shader_model); Direct3D 9 does not draw with a
 * pair of two models.  The device is shared with the frontend and taken
 * only around uploads and the frame's draws.
 */

#include "hw_render.h"
#include "quakedef.h"
#include "sys.h"

#ifdef RHI_HAVE_D3D9

#include <stdlib.h>
#include <string.h>

#define COBJMACROS
#define CINTERFACE
#include <libretro.h>
#include <libretro_d3d9.h>

extern retro_environment_t environ_cb;
extern retro_log_printf_t  log_cb;

#include "shaders/generated/d3d9/hw_vs.h"
#include "shaders/generated/d3d9/hw_model_vs.h"
#include "shaders/generated/d3d9/hw_particle_vs.h"
#include "shaders/generated/d3d9/hw_lit_fs.h"
#include "shaders/generated/d3d9/hw_turb_fs.h"
#include "shaders/generated/d3d9/hw_sky_fs.h"
#include "shaders/generated/d3d9/hw_flat_fs.h"
#include "shaders/generated/d3d9/hw_world_fs.h"
#include "shaders/generated/d3d9/hw_light_fs.h"
#include "shaders/generated/d3d9/hw_phong_fs.h"

/* [0] shader model 2, [1] shader model 3 */
static const unsigned int *const d9_vs_code[2][2] = {
    { d3d9_sm2_hw_vs, d3d9_sm2_hw_model_vs },
    { d3d9_sm3_hw_vs, d3d9_sm3_hw_model_vs }
};
static const unsigned int *const d9_fs_code[2][HW_FS_COUNT] = {
    { d3d9_sm2_hw_lit_fs, d3d9_sm2_hw_turb_fs, d3d9_sm2_hw_sky_fs, d3d9_sm2_hw_flat_fs,
      d3d9_sm2_hw_world_fs, d3d9_sm2_hw_light_fs, d3d9_sm2_hw_phong_fs },
    { d3d9_sm3_hw_lit_fs, d3d9_sm3_hw_turb_fs, d3d9_sm3_hw_sky_fs, d3d9_sm3_hw_flat_fs,
      d3d9_sm3_hw_world_fs, d3d9_sm3_hw_light_fs, d3d9_sm3_hw_phong_fs }
};

#define D9_MAX_SLOTS 8
#define D9_MAX_VBS   16

typedef struct {
    IDirect3DTexture9 *tex;
    unsigned char      used, linear, levels, clamp;
    unsigned short     w, h;       /* as the core has it */
    unsigned short     tw, th;     /* as the device has it (d9_pot_repeat) */
} d9_tex_t;

static struct retro_hw_render_callback d9_hw;
static const struct retro_hw_render_interface_d3d9 *d9_if;
static IDirect3DDevice9 *d9_dev;
static unsigned          d9_generation, d9_counter;

static IDirect3DVertexShader9      *d9_vs[HW_IN_COUNT];
static IDirect3DPixelShader9       *d9_fs[HW_FS_COUNT];
static IDirect3DVertexDeclaration9 *d9_decl[HW_IN_COUNT];
static IDirect3DVertexBuffer9      *d9_stream_vb, *d9_vbs[D9_MAX_VBS];
static IDirect3DIndexBuffer9       *d9_stream_ib;
static IDirect3DTexture9           *d9_targets[D9_MAX_SLOTS];
static IDirect3DSurface9           *d9_depth;
static d9_tex_t                     d9_tex[HW_MAX_TEXTURES];
static unsigned                     d9_vb_count[D9_MAX_VBS];
static unsigned                     d9_num_slots, d9_slot;
static unsigned d9_ring;
static int                          d9_w, d9_h;
static qboolean                     d9_in_frame;
static int                          d9_model;       /* shader model, 3 or 2 */
/* What an older device may lack: textures that repeat, or have levels, at a
 * size that is no power of two, and 32-bit indices. */
static qboolean                     d9_pot_repeat, d9_index_16bit;
static unsigned                     d9_run_indices; /* the most a draw takes */

static hw_vertex_t *d9_verts;
static unsigned    *d9_indices;
static hw_consts_t *d9_consts;

#define D9_RELEASE(p) do { if (p) { IUnknown_Release((IUnknown *)(p)); (p) = NULL; } } while (0)

static unsigned d9_pot(unsigned v)
{
    unsigned p = 1;
    while (p < v)
        p <<= 1;
    return p;
}

static int hwd9_tex_create(int w, int h, int levels, unsigned flags)
{
    int i;
    UINT tw = (UINT)w, th = (UINT)h;
    if (!d9_dev)
        return -1;
    if (d9_pot_repeat && levels > 1)
    {
        tw = d9_pot(tw);
        th = d9_pot(th);
    }
    for (i = 0; i < HW_MAX_TEXTURES; i++)
        if (!d9_tex[i].used)
            break;
    if (i == HW_MAX_TEXTURES)
        return -1;
    d9_if->lock_context(d9_if->handle);
    if (FAILED(IDirect3DDevice9_CreateTexture(d9_dev, tw, th, (UINT)levels,
                    (flags & HW_TEX_PICTURE) ? D3DUSAGE_RENDERTARGET : D3DUSAGE_DYNAMIC,
                    (flags & HW_TEX_PICTURE) ? D3DFMT_X8R8G8B8 : D3DFMT_A8R8G8B8,
                    D3DPOOL_DEFAULT, &d9_tex[i].tex, NULL)))
    {
        d9_if->unlock_context(d9_if->handle);
        return -1;
    }
    d9_if->unlock_context(d9_if->handle);
    d9_tex[i].used   = 1;
    d9_tex[i].linear = (flags & HW_TEX_LINEAR_CLAMP) ? 1 : 0;
    d9_tex[i].levels = (unsigned char)levels;
    /* A skin or a picture, which has the one level, is whole at any size as
     * long as it does not repeat, and none of those does. */
    d9_tex[i].clamp  = (flags & HW_TEX_LINEAR_CLAMP)
                    || (d9_pot_repeat && (d9_pot(tw) != tw || d9_pot(th) != th));
    d9_tex[i].w      = (unsigned short)w;
    d9_tex[i].h      = (unsigned short)h;
    d9_tex[i].tw     = (unsigned short)tw;
    d9_tex[i].th     = (unsigned short)th;
    return i;
}

/* Of a row or a column that is n texels long and tn on the device, where
 * texel i of the device's comes from: a texel drawn as large as it is, or
 * larger, is the one it would have been. */
#define D9_FROM(i, n, tn) ((int)((2u * (unsigned)(i) + 1u) * (unsigned)(n) / (2u * (unsigned)(tn))))

/* hwd9_tex_upload for a texture made a power of two, with the device held */
static void d9_upload_pot(const d9_tex_t *t, int level, int x, int y, int w, int h,
                          const unsigned char *rgba, int pitch)
{
    const int n  = t->w >> level > 1 ? t->w >> level : 1;
    const int m  = t->h >> level > 1 ? t->h >> level : 1;
    const int tn = t->tw >> level > 1 ? t->tw >> level : 1;
    const int tm = t->th >> level > 1 ? t->th >> level : 1;
    D3DLOCKED_RECT lr;
    RECT rc;
    int row, col, from;

    rc.left = rc.top = 0;
    while (rc.left < tn && D9_FROM(rc.left, n, tn) < x)
        rc.left++;
    while (rc.top < tm && D9_FROM(rc.top, m, tm) < y)
        rc.top++;
    rc.right  = rc.left;
    rc.bottom = rc.top;
    while (rc.right < tn && D9_FROM(rc.right, n, tn) < x + w)
        rc.right++;
    while (rc.bottom < tm && D9_FROM(rc.bottom, m, tm) < y + h)
        rc.bottom++;
    if (   rc.right <= rc.left || rc.bottom <= rc.top
        || FAILED(IDirect3DTexture9_LockRect(t->tex, (UINT)level, &lr, &rc, 0)))
        return;
    for (row = rc.top; row < rc.bottom; row++)
    {
        const unsigned char *s = rgba + (size_t)(D9_FROM(row, m, tm) - y) * pitch;
        unsigned char *d       = (unsigned char *)lr.pBits + (size_t)(row - rc.top) * lr.Pitch;
        for (col = rc.left; col < rc.right; col++, d += 4)
        {
            from = (D9_FROM(col, n, tn) - x) * 4;
            d[0] = s[from + 2];
            d[1] = s[from + 1];
            d[2] = s[from];
            d[3] = s[from + 3];
        }
    }
    IDirect3DTexture9_UnlockRect(t->tex, (UINT)level);
}

static void hwd9_tex_upload(int tex, int level, int x, int y, int w, int h,
                            const unsigned char *rgba, int pitch)
{
    D3DLOCKED_RECT lr;
    RECT rc;
    int row, col;

    if (tex < 0 || tex >= HW_MAX_TEXTURES || !d9_tex[tex].used)
        return;
    rc.left   = x;
    rc.top    = y;
    rc.right  = x + w;
    rc.bottom = y + h;
    d9_if->lock_context(d9_if->handle);
    if (d9_tex[tex].tw != d9_tex[tex].w || d9_tex[tex].th != d9_tex[tex].h)
        d9_upload_pot(&d9_tex[tex], level, x, y, w, h, rgba, pitch);
    else if (SUCCEEDED(IDirect3DTexture9_LockRect(d9_tex[tex].tex, (UINT)level, &lr, &rc, 0)))
    {
        for (row = 0; row < h; row++)
        {
            const unsigned char *s = rgba + (size_t)row * pitch;
            unsigned char *d       = (unsigned char *)lr.pBits + (size_t)row * lr.Pitch;
            /* RGBA bytes to the BGRA of D3DFMT_A8R8G8B8 */
            for (col = 0; col < w; col++, s += 4, d += 4)
            {
                d[0] = s[2];
                d[1] = s[1];
                d[2] = s[0];
                d[3] = s[3];
            }
        }
        IDirect3DTexture9_UnlockRect(d9_tex[tex].tex, (UINT)level);
    }
    d9_if->unlock_context(d9_if->handle);
}

static void hwd9_tex_destroy(int tex)
{
    if (tex < 0 || tex >= HW_MAX_TEXTURES || !d9_tex[tex].used)
        return;
    d9_if->lock_context(d9_if->handle);
    D9_RELEASE(d9_tex[tex].tex);
    d9_if->unlock_context(d9_if->handle);
    d9_tex[tex].used = 0;
}

static int hwd9_vb_create(const hw_vertex_t *v, unsigned count)
{
    void *p;
    int i;
    if (!d9_dev || !count)
        return -1;
    for (i = 0; i < D9_MAX_VBS; i++)
        if (!d9_vbs[i])
            break;
    if (i == D9_MAX_VBS)
        return -1;
    d9_if->lock_context(d9_if->handle);
    if (   FAILED(IDirect3DDevice9_CreateVertexBuffer(d9_dev, count * (UINT)sizeof(*v),
                    D3DUSAGE_WRITEONLY, 0, D3DPOOL_DEFAULT, &d9_vbs[i], NULL))
        || FAILED(IDirect3DVertexBuffer9_Lock(d9_vbs[i], 0, 0, &p, 0)))
    {
        D9_RELEASE(d9_vbs[i]);
        d9_if->unlock_context(d9_if->handle);
        return -1;
    }
    memcpy(p, v, (size_t)count * sizeof(*v));
    IDirect3DVertexBuffer9_Unlock(d9_vbs[i]);
    d9_if->unlock_context(d9_if->handle);
    d9_vb_count[i] = count;
    return i;
}

static void hwd9_vb_destroy(int vb)
{
    if (vb < 0 || vb >= D9_MAX_VBS || !d9_vbs[vb])
        return;
    d9_if->lock_context(d9_if->handle);
    D9_RELEASE(d9_vbs[vb]);
    d9_if->unlock_context(d9_if->handle);
}

static void d9_targets_destroy(void)
{
    unsigned i;
    for (i = 0; i < D9_MAX_SLOTS; i++)
        D9_RELEASE(d9_targets[i]);
    D9_RELEASE(d9_depth);
    d9_w = d9_h = 0;
}

static qboolean d9_targets_create(int w, int h)
{
    unsigned i;
    for (i = 0; i < d9_num_slots; i++)
        if (FAILED(IDirect3DDevice9_CreateTexture(d9_dev, (UINT)w, (UINT)h, 1,
                        D3DUSAGE_RENDERTARGET, D3DFMT_X8R8G8B8, D3DPOOL_DEFAULT,
                        &d9_targets[i], NULL)))
            return false;
    if (FAILED(IDirect3DDevice9_CreateDepthStencilSurface(d9_dev, (UINT)w, (UINT)h,
                    D3DFMT_D24X8, D3DMULTISAMPLE_NONE, 0, TRUE, &d9_depth, NULL)))
        return false;
    d9_w = w;
    d9_h = h;
    return true;
}

static qboolean hwd9_frame_begin(int *pw, int *ph, hw_frame_t *frame)
{
    d9_in_frame = false;
    if (!d9_generation)
        return false;
    /* The targets go round in the core's own order: the frontend's sync
     * index is its video thread's frame, not the core's. */
    d9_slot = d9_ring++ % d9_num_slots;
    if (*pw != d9_w || *ph != d9_h)
    {
        qboolean ok;
        d9_if->lock_context(d9_if->handle);
        d9_targets_destroy();
        ok = d9_targets_create(*pw, *ph);
        if (!ok)
            d9_targets_destroy();
        d9_if->unlock_context(d9_if->handle);
        if (!ok)
            return false;
    }
    frame->verts   = d9_verts;
    frame->indices = d9_indices;
    frame->consts  = d9_consts;
    frame->consts_stride = sizeof(hw_consts_t);
    d9_in_frame    = true;
    return true;
}

static void d9_sampler(DWORD stage, const d9_tex_t *t)
{
    const int level = t->levels > 1 ? hw_level_filter : 0;
    DWORD filter = t->linear || (level & HW_FILTER_LINEAR) ? D3DTEXF_LINEAR : D3DTEXF_POINT;
    DWORD addr   = t->clamp ? D3DTADDRESS_CLAMP : D3DTADDRESS_WRAP;
    IDirect3DDevice9_SetSamplerState(d9_dev, stage, D3DSAMP_MINFILTER, filter);
    IDirect3DDevice9_SetSamplerState(d9_dev, stage, D3DSAMP_MAGFILTER, filter);
    IDirect3DDevice9_SetSamplerState(d9_dev, stage, D3DSAMP_MIPFILTER,
                                     (level & HW_FILTER_NO_MIPS) ? D3DTEXF_NONE : D3DTEXF_POINT);
    IDirect3DDevice9_SetSamplerState(d9_dev, stage, D3DSAMP_ADDRESSU, addr);
    IDirect3DDevice9_SetSamplerState(d9_dev, stage, D3DSAMP_ADDRESSV, addr);
}

/* Of n indices, how many one draw with 16-bit ones takes: whole triangles
 * whose vertices lie within 65535 of each other.  The lowest is the draw's
 * base vertex, and span how many there are from it. */
static unsigned d9_run(const unsigned *index, unsigned n, unsigned *base, unsigned *span)
{
    unsigned i, k, lo = index[0], hi = index[0];
    if (n > d9_run_indices)
        n = d9_run_indices;
    for (i = 0; i + 3 <= n; i += 3)
    {
        unsigned low = lo, high = hi;
        for (k = i; k < i + 3; k++)
        {
            if (index[k] < low)
                low = index[k];
            if (index[k] > high)
                high = index[k];
        }
        if (high - low > 0xfffeu)
            break;
        lo = low;
        hi = high;
    }
    *base = lo;
    *span = i ? hi - lo + 1 : 0;
    return i ? i : 3;       /* a triangle 16 bits do not hold is left out */
}

/* The frame's indices for a device with 16-bit ones, one draw's after the
 * other's, as d9_index_draw takes them. */
static void d9_index_write(const hw_draw_t *draws, unsigned num_draws)
{
    unsigned i, k, at, n, base, span, cursor = 0;
    void *p;
    WORD *to;
    if (FAILED(IDirect3DIndexBuffer9_Lock(d9_stream_ib, 0, 0, &p, D3DLOCK_DISCARD)))
        return;
    to = (WORD *)p;
    for (i = 0; i < num_draws; i++)
    {
        if (cursor + draws[i].count > 2u * HW_MAX_INDICES)
            break;
        for (at = 0; at + 3 <= draws[i].count; at += n)
        {
            const unsigned *from = d9_indices + draws[i].first + at;
            n = d9_run(from, draws[i].count - at, &base, &span);
            for (k = 0; span && k < n; k++)
                to[cursor + at + k] = (WORD)(from[k] - base);
        }
        cursor += draws[i].count;
    }
    IDirect3DIndexBuffer9_Unlock(d9_stream_ib);
}

static void d9_index_draw(IDirect3DDevice9 *dev, const hw_draw_t *d, unsigned cursor)
{
    unsigned at, n, base, span;
    if (cursor + d->count > 2u * HW_MAX_INDICES)
        return;
    for (at = 0; at + 3 <= d->count; at += n)
    {
        n = d9_run(d9_indices + d->first + at, d->count - at, &base, &span);
        if (span)
            IDirect3DDevice9_DrawIndexedPrimitive(dev, D3DPT_TRIANGLELIST, (INT)base, 0, span,
                    cursor + at, n / 3);
    }
}

static void hwd9_frame_end(const hw_draw_t *draws, unsigned num_draws,
                           unsigned num_verts, unsigned num_indices,
                           unsigned num_consts, const int *scissor)
{
    IDirect3DDevice9 *dev = d9_dev;
    IDirect3DSurface9 *rt = NULL;
    D3DVIEWPORT9 vp;
    RECT rects[2];
    float half[4];
    void *p;
    unsigned i;
    int cur_pipe = -1, cur_vb = -2, cur_t0 = -1, cur_t1 = -1, cur_sc = -1;
    unsigned cur_consts = ~0u, cursor = 0;

    (void)num_consts;
    if (!d9_in_frame)
        return;
    d9_in_frame = false;
    d9_if->lock_context(d9_if->handle);

    if (num_verts && SUCCEEDED(IDirect3DVertexBuffer9_Lock(d9_stream_vb, 0,
                    num_verts * (UINT)sizeof(hw_vertex_t), &p, D3DLOCK_DISCARD)))
    {
        memcpy(p, d9_verts, (size_t)num_verts * sizeof(hw_vertex_t));
        IDirect3DVertexBuffer9_Unlock(d9_stream_vb);
    }
    if (num_indices && d9_index_16bit)
        d9_index_write(draws, num_draws);
    else if (num_indices && SUCCEEDED(IDirect3DIndexBuffer9_Lock(d9_stream_ib, 0,
                    num_indices * (UINT)sizeof(unsigned), &p, D3DLOCK_DISCARD)))
    {
        memcpy(p, d9_indices, (size_t)num_indices * sizeof(unsigned));
        IDirect3DIndexBuffer9_Unlock(d9_stream_ib);
    }

    if (FAILED(IDirect3DTexture9_GetSurfaceLevel(d9_targets[d9_slot], 0, &rt)))
    {
        d9_if->unlock_context(d9_if->handle);
        return;
    }
    IDirect3DDevice9_SetTexture(dev, 0, NULL);
    IDirect3DDevice9_SetTexture(dev, 1, NULL);
    IDirect3DDevice9_SetRenderTarget(dev, 0, rt);
    IDirect3DDevice9_SetDepthStencilSurface(dev, d9_depth);
    vp.X = vp.Y = 0;
    vp.Width  = (DWORD)d9_w;
    vp.Height = (DWORD)d9_h;
    vp.MinZ   = 0.0f;
    vp.MaxZ   = 1.0f;
    IDirect3DDevice9_SetViewport(dev, &vp);
    IDirect3DDevice9_SetRenderState(dev, D3DRS_SCISSORTESTENABLE, FALSE);
    IDirect3DDevice9_Clear(dev, 0, NULL, D3DCLEAR_TARGET | D3DCLEAR_ZBUFFER, 0xff000000u, 1.0f, 0);
    IDirect3DDevice9_BeginScene(dev);

    rects[0].left   = 0;
    rects[0].top    = 0;
    rects[0].right  = d9_w;
    rects[0].bottom = d9_h;
    rects[1].left   = scissor[0] < 0 ? 0 : scissor[0];
    rects[1].top    = scissor[1] < 0 ? 0 : scissor[1];
    rects[1].right  = scissor[0] + scissor[2] > d9_w ? d9_w : scissor[0] + scissor[2];
    rects[1].bottom = scissor[1] + scissor[3] > d9_h ? d9_h : scissor[1] + scissor[3];

    IDirect3DDevice9_SetRenderState(dev, D3DRS_SCISSORTESTENABLE, TRUE);
    IDirect3DDevice9_SetRenderState(dev, D3DRS_CULLMODE, D3DCULL_NONE);
    IDirect3DDevice9_SetRenderState(dev, D3DRS_LIGHTING, FALSE);
    IDirect3DDevice9_SetRenderState(dev, D3DRS_ALPHATESTENABLE, FALSE);
    IDirect3DDevice9_SetRenderState(dev, D3DRS_STENCILENABLE, FALSE);
    IDirect3DDevice9_SetRenderState(dev, D3DRS_FOGENABLE, FALSE);
    IDirect3DDevice9_SetRenderState(dev, D3DRS_ZFUNC, D3DCMP_LESSEQUAL);
    IDirect3DDevice9_SetRenderState(dev, D3DRS_SRCBLEND, D3DBLEND_SRCALPHA);
    IDirect3DDevice9_SetRenderState(dev, D3DRS_DESTBLEND, D3DBLEND_INVSRCALPHA);
    IDirect3DDevice9_SetRenderState(dev, D3DRS_COLORWRITEENABLE, 0xf);
    IDirect3DDevice9_SetIndices(dev, d9_stream_ib);
    /* A pixel's centre is half a pixel off where the other APIs have it. */
    half[0] = 1.0f / (float)d9_w;
    half[1] = 1.0f / (float)d9_h;
    half[2] = half[3] = 0.0f;
    IDirect3DDevice9_SetVertexShaderConstantF(dev, 8, half, 1);

    for (i = 0; i < num_draws; i++)
    {
        const hw_draw_t *d = &draws[i];
        const hw_pipe_desc_t *pd = &hw_pipe_desc[d->pipe];
        int sc = (d->flags & HW_DRAW_SCISSOR) ? 1 : 0;
        unsigned nverts, index_at = cursor;

        cursor += d->count;
        if (d->tex0 < 0 || d->tex1 < 0 || !d9_tex[d->tex0].used || !d9_tex[d->tex1].used)
            continue;
        if (d->vb != HW_VB_STREAM && (d->vb < 0 || !d9_vbs[d->vb]))
            continue;
        if (d->flags & HW_DRAW_GRAB)
        {
            IDirect3DSurface9 *to = NULL;
            if (SUCCEEDED(IDirect3DTexture9_GetSurfaceLevel(d9_tex[d->tex0].tex, 0, &to)))
            {
                IDirect3DDevice9_StretchRect(dev, rt, NULL, to, NULL, D3DTEXF_NONE);
                IDirect3DSurface9_Release(to);
            }
        }
        if (d->pipe != cur_pipe)
        {
            IDirect3DDevice9_SetVertexDeclaration(dev, d9_decl[pd->input]);
            IDirect3DDevice9_SetVertexShader(dev, d9_vs[pd->input]);
            IDirect3DDevice9_SetRenderState(dev, D3DRS_CULLMODE, pd->cull ? D3DCULL_CCW : D3DCULL_NONE);
            IDirect3DDevice9_SetPixelShader(dev, d9_fs[pd->fs]);
            IDirect3DDevice9_SetRenderState(dev, D3DRS_ALPHABLENDENABLE, pd->blend ? TRUE : FALSE);
            IDirect3DDevice9_SetRenderState(dev, D3DRS_DESTBLEND,
                                            pd->blend == 2 ? D3DBLEND_ONE : D3DBLEND_INVSRCALPHA);
            IDirect3DDevice9_SetRenderState(dev, D3DRS_ZENABLE, pd->depth_test ? D3DZB_TRUE : D3DZB_FALSE);
            IDirect3DDevice9_SetRenderState(dev, D3DRS_ZWRITEENABLE, pd->depth_write ? TRUE : FALSE);
            cur_pipe = d->pipe;
        }
        if (sc != cur_sc)
        {
            IDirect3DDevice9_SetScissorRect(dev, &rects[sc]);
            cur_sc = sc;
        }
        if (pd->input == HW_IN_POSES)
        {
            /* texture coordinates, then the two poses */
            IDirect3DDevice9_SetStreamSource(dev, 0, d9_vbs[d->vb], d->st, 2 * sizeof(float));
            IDirect3DDevice9_SetStreamSource(dev, 1, d9_vbs[d->vb], d->pose[0], sizeof(hw_pose_t));
            IDirect3DDevice9_SetStreamSource(dev, 2, d9_vbs[d->vb], d->pose[1], sizeof(hw_pose_t));
            cur_vb = -2;
        }
        else if (pd->input == HW_IN_PARTICLES)
        {
            IDirect3DDevice9_SetStreamSource(dev, 0, d9_stream_vb, d->st, 2 * sizeof(float));
            IDirect3DDevice9_SetStreamSource(dev, 1, d9_stream_vb, d->pose[0], sizeof(hw_particle_t));
            IDirect3DDevice9_SetStreamSourceFreq(dev, 0, D3DSTREAMSOURCE_INDEXEDDATA | d->instances);
            IDirect3DDevice9_SetStreamSourceFreq(dev, 1, D3DSTREAMSOURCE_INSTANCEDATA | 1u);
            cur_vb = -2;
        }
        else if (d->vb != cur_vb)
        {
            IDirect3DDevice9_SetStreamSource(dev, 0,
                    d->vb == HW_VB_STREAM ? d9_stream_vb : d9_vbs[d->vb], 0, sizeof(hw_vertex_t));
            cur_vb = d->vb;
        }
        if (d->consts != cur_consts)
        {
            IDirect3DDevice9_SetVertexShaderConstantF(dev, 0, (const float *)&d9_consts[d->consts], 8);
            IDirect3DDevice9_SetPixelShaderConstantF(dev, 0, (const float *)&d9_consts[d->consts],
                    d->pipe == HW_PIPE_LIGHT ? 8 + 2 * HW_DRAW_LIGHTS : 8);
            cur_consts = d->consts;
        }
        if (d->tex0 != cur_t0)
        {
            IDirect3DDevice9_SetTexture(dev, 0, (IDirect3DBaseTexture9 *)d9_tex[d->tex0].tex);
            d9_sampler(0, &d9_tex[d->tex0]);
            cur_t0 = d->tex0;
        }
        if (d->tex1 != cur_t1)
        {
            IDirect3DDevice9_SetTexture(dev, 1, (IDirect3DBaseTexture9 *)d9_tex[d->tex1].tex);
            d9_sampler(1, &d9_tex[d->tex1]);
            cur_t1 = d->tex1;
        }
        nverts = pd->input != HW_IN_VERTEX ? d->verts : d->vb == HW_VB_STREAM ? (num_verts ? num_verts : 1) : d9_vb_count[d->vb];
        if (d9_index_16bit)
            d9_index_draw(dev, d, index_at);
        else
            IDirect3DDevice9_DrawIndexedPrimitive(dev, D3DPT_TRIANGLELIST, 0, 0, nverts,
                    d->first, d->count / 3);
        if (pd->input == HW_IN_PARTICLES)
        {
            IDirect3DDevice9_SetStreamSourceFreq(dev, 0, 1);
            IDirect3DDevice9_SetStreamSourceFreq(dev, 1, 1);
        }
    }

    IDirect3DDevice9_EndScene(dev);
    IDirect3DSurface9_Release(rt);
    d9_if->set_texture(d9_if->handle, d9_targets[d9_slot]);
    d9_if->unlock_context(d9_if->handle);
}

static unsigned hwd9_generation(void)
{
    return d9_generation;
}

static void d9_resources_destroy(void)
{
    unsigned i;
    for (i = 0; i < HW_MAX_TEXTURES; i++)
    {
        D9_RELEASE(d9_tex[i].tex);
        d9_tex[i].used = 0;
    }
    for (i = 0; i < D9_MAX_VBS; i++)
        D9_RELEASE(d9_vbs[i]);
    d9_targets_destroy();
    for (i = 0; i < HW_IN_COUNT; i++)
    {
        D9_RELEASE(d9_vs[i]);
        D9_RELEASE(d9_decl[i]);
    }
    for (i = 0; i < HW_FS_COUNT; i++)
        D9_RELEASE(d9_fs[i]);
    D9_RELEASE(d9_stream_vb);
    D9_RELEASE(d9_stream_ib);
    free(d9_verts);
    free(d9_indices);
    free(d9_consts);
    d9_verts   = NULL;
    d9_indices = NULL;
    d9_consts  = NULL;
}

/* Shader model 3 where both kinds of shader and the vertex format are
 * there, else 2, else 0.  A chip whose vertices the CPU does has vertex
 * shader 3 beside pixel shader 2: that is a device of model 2. */
static int d9_shader_model(const D3DCAPS9 *caps)
{
    if (   caps->VertexShaderVersion >= D3DVS_VERSION(3, 0)
        && caps->PixelShaderVersion >= D3DPS_VERSION(3, 0)
        && (caps->DeclTypes & D3DDTCAPS_UBYTE4N))
        return 3;
    if (   caps->VertexShaderVersion >= D3DVS_VERSION(2, 0)
        && caps->PixelShaderVersion >= D3DPS_VERSION(2, 0))
        return 2;
    return 0;
}

/* Instances need shader model 3; a device without draws the particles
 * the CPU has written out. */
static qboolean d9_particles_create(const D3DCAPS9 *caps)
{
    static const D3DVERTEXELEMENT9 elems[4] = {
        { 0, 0,  D3DDECLTYPE_FLOAT2,  D3DDECLMETHOD_DEFAULT, D3DDECLUSAGE_TEXCOORD, 0 },
        { 1, 0,  D3DDECLTYPE_FLOAT3,  D3DDECLMETHOD_DEFAULT, D3DDECLUSAGE_TEXCOORD, 1 },
        { 1, 12, D3DDECLTYPE_UBYTE4N, D3DDECLMETHOD_DEFAULT, D3DDECLUSAGE_TEXCOORD, 2 },
        D3DDECL_END()
    };
    if (d9_model < 3 || !(caps->DevCaps2 & D3DDEVCAPS2_STREAMOFFSET) || caps->MaxStreams < 2)
        return false;
    return SUCCEEDED(IDirect3DDevice9_CreateVertexShader(d9_dev,
                    (const DWORD *)(const void *)d3d9_sm3_hw_particle_vs, &d9_vs[HW_IN_PARTICLES]))
        && SUCCEEDED(IDirect3DDevice9_CreateVertexDeclaration(d9_dev, elems,
                    &d9_decl[HW_IN_PARTICLES]));
}

static qboolean d9_resources_create(void)
{
    /* The inputs are texture coordinates by their location in the GLSL,
     * and shader model 2 has its bytes as D3DCOLOR, which is the one
     * format of bytes every device reads (tools/gen_d3d9.py). */
#define D9_ELEMS(bytes) { \
        { 0, 0,  D3DDECLTYPE_FLOAT3, D3DDECLMETHOD_DEFAULT, D3DDECLUSAGE_TEXCOORD, 0 }, \
        { 0, 12, D3DDECLTYPE_FLOAT2, D3DDECLMETHOD_DEFAULT, D3DDECLUSAGE_TEXCOORD, 1 }, \
        { 0, 20, D3DDECLTYPE_FLOAT2, D3DDECLMETHOD_DEFAULT, D3DDECLUSAGE_TEXCOORD, 2 }, \
        { 0, 28, bytes,              D3DDECLMETHOD_DEFAULT, D3DDECLUSAGE_TEXCOORD, 3 }, \
        D3DDECL_END() }
#define D9_POSED(bytes) { \
        { 0, 0, D3DDECLTYPE_FLOAT2, D3DDECLMETHOD_DEFAULT, D3DDECLUSAGE_TEXCOORD, 0 }, \
        { 1, 0, bytes,              D3DDECLMETHOD_DEFAULT, D3DDECLUSAGE_TEXCOORD, 1 }, \
        { 1, 4, bytes,              D3DDECLMETHOD_DEFAULT, D3DDECLUSAGE_TEXCOORD, 2 }, \
        { 2, 0, bytes,              D3DDECLMETHOD_DEFAULT, D3DDECLUSAGE_TEXCOORD, 3 }, \
        { 2, 4, bytes,              D3DDECLMETHOD_DEFAULT, D3DDECLUSAGE_TEXCOORD, 4 }, \
        D3DDECL_END() }
    static const D3DVERTEXELEMENT9 elems[2][5] = {
        D9_ELEMS(D3DDECLTYPE_D3DCOLOR), D9_ELEMS(D3DDECLTYPE_UBYTE4N)
    };
    static const D3DVERTEXELEMENT9 posed[2][6] = {
        D9_POSED(D3DDECLTYPE_D3DCOLOR), D9_POSED(D3DDECLTYPE_UBYTE4N)
    };
#undef D9_ELEMS
#undef D9_POSED
    IDirect3DDevice9 *dev = d9_dev;
    D3DCAPS9 caps;
    unsigned i, set;

    memset(&caps, 0, sizeof(caps));
    IDirect3DDevice9_GetDeviceCaps(dev, &caps);
    d9_model       = d9_shader_model(&caps);
    d9_pot_repeat  = (caps.TextureCaps & D3DPTEXTURECAPS_POW2) ? true : false;
    d9_index_16bit = caps.MaxVertexIndex <= 0xffff ? true : false;
    d9_run_indices = caps.MaxPrimitiveCount && caps.MaxPrimitiveCount < 0x100000
                   ? (unsigned)caps.MaxPrimitiveCount * 3u : 0x300000u;
    /* The frame is of any size, and it is a texture. */
    if (!d9_model || (d9_pot_repeat && !(caps.TextureCaps & D3DPTEXTURECAPS_NONPOW2CONDITIONAL)))
    {
        if (log_cb)
            log_cb(RETRO_LOG_ERROR, "hw-d3d9: the device has no shader model 2, or no textures of any size\n");
        return false;
    }
    set = d9_model == 3;
    for (i = 0; i < 2; i++)
        if (FAILED(IDirect3DDevice9_CreateVertexShader(dev,
                        (const DWORD *)(const void *)d9_vs_code[set][i], &d9_vs[i])))
            return false;
    for (i = 0; i < HW_FS_COUNT; i++)
        if (FAILED(IDirect3DDevice9_CreatePixelShader(dev,
                        (const DWORD *)(const void *)d9_fs_code[set][i], &d9_fs[i])))
            return false;
    if (   FAILED(IDirect3DDevice9_CreateVertexDeclaration(dev, elems[set], &d9_decl[0]))
        || FAILED(IDirect3DDevice9_CreateVertexDeclaration(dev, posed[set], &d9_decl[1]))
        || FAILED(IDirect3DDevice9_CreateVertexBuffer(dev, sizeof(hw_vertex_t) * HW_MAX_VERTS,
                    D3DUSAGE_DYNAMIC | D3DUSAGE_WRITEONLY, 0, D3DPOOL_DEFAULT, &d9_stream_vb, NULL))
        || FAILED(IDirect3DDevice9_CreateIndexBuffer(dev, sizeof(unsigned) * HW_MAX_INDICES,
                    D3DUSAGE_DYNAMIC | D3DUSAGE_WRITEONLY,
                    d9_index_16bit ? D3DFMT_INDEX16 : D3DFMT_INDEX32, D3DPOOL_DEFAULT,
                    &d9_stream_ib, NULL)))
        return false;

    d9_verts   = (hw_vertex_t *)malloc(sizeof(hw_vertex_t) * HW_MAX_VERTS);
    d9_indices = (unsigned *)malloc(sizeof(unsigned) * HW_MAX_INDICES);
    d9_consts  = (hw_consts_t *)malloc(sizeof(hw_consts_t) * HW_MAX_CONSTS);
    if (!d9_verts || !d9_indices || !d9_consts)
        return false;

    hw_gpu_lights = 1;
    /* A pose is found by its offset in a stream. */
    hw_gpu_poses = (caps.DevCaps2 & D3DDEVCAPS2_STREAMOFFSET) && caps.MaxStreams >= 3;
    hw_gpu_particles = d9_particles_create(&caps);
    hw_can_grab      = 1;

    d9_num_slots = 4;
    d9_ring      = 0;
    return true;
}

static void hwd9_context_destroy(void)
{
    hw_render_context_lost();
    d9_generation = 0;
    if (d9_dev && d9_if)
    {
        d9_if->lock_context(d9_if->handle);
        d9_resources_destroy();
        d9_if->unlock_context(d9_if->handle);
    }
    d9_dev = NULL;
    d9_if  = NULL;
}

static void hwd9_context_reset(void)
{
    const struct retro_hw_render_interface *base = NULL;
    qboolean ok;

    if (d9_dev)
        hwd9_context_destroy();
    if (   !environ_cb(RETRO_ENVIRONMENT_GET_HW_RENDER_INTERFACE, (void *)&base)
        || !base || base->interface_type != RETRO_HW_RENDER_INTERFACE_D3D9)
    {
        if (log_cb)
            log_cb(RETRO_LOG_ERROR, "hw-d3d9: no Direct3D 9 render interface\n");
        return;
    }
    d9_if  = (const struct retro_hw_render_interface_d3d9 *)base;
    d9_dev = d9_if->device;
    d9_if->lock_context(d9_if->handle);
    ok = d9_resources_create();
    if (!ok)
        d9_resources_destroy();
    d9_if->unlock_context(d9_if->handle);
    if (!ok)
    {
        if (log_cb)
            log_cb(RETRO_LOG_ERROR, "hw-d3d9: could not create resources\n");
        return;
    }
    d9_generation = ++d9_counter;
    if (log_cb)
        log_cb(RETRO_LOG_INFO, "hw-d3d9: context up, shader model %d%s%s\n", d9_model,
               d9_index_16bit ? ", 16-bit indices" : "",
               d9_pot_repeat ? ", powers of two" : "");
}

static qboolean hwd9_init(void)
{
    if (!environ_cb)
        return false;
    memset(&d9_hw, 0, sizeof(d9_hw));
    d9_hw.context_type    = RETRO_HW_CONTEXT_D3D9;
    d9_hw.version_major   = 9;
    d9_hw.context_reset   = hwd9_context_reset;
    d9_hw.context_destroy = hwd9_context_destroy;
    return environ_cb(RETRO_ENVIRONMENT_SET_HW_RENDER, &d9_hw) ? true : false;
}

static void hwd9_shutdown(void)
{
    if (d9_dev && d9_if)
    {
        d9_generation = 0;
        d9_if->lock_context(d9_if->handle);
        d9_resources_destroy();
        d9_if->unlock_context(d9_if->handle);
    }
}

const hw_device_t hw_device_d3d9 = {
    "direct3d9", RHI_BACKEND_D3D9, 1,
    hwd9_init, hwd9_shutdown, hwd9_generation,
    hwd9_tex_create, hwd9_tex_upload, hwd9_tex_destroy, NULL,
    hwd9_vb_create, hwd9_vb_destroy,
    hwd9_frame_begin, hwd9_frame_end
};

#else /* !RHI_HAVE_D3D9 */

static qboolean hwd9_init(void) { return false; }

const hw_device_t hw_device_d3d9 = {
    "direct3d9", RHI_BACKEND_D3D9, 1,
    hwd9_init, NULL, NULL, NULL, NULL, NULL, NULL, NULL, NULL, NULL
};

#endif
