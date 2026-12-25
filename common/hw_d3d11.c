/*
 * Direct3D 11 device of the hardware rasteriser (hw_render.h).
 *
 * Shaders are the precompiled bytecode under shaders/generated/dxbc;
 * nothing is compiled at run time.  The frontend's interface version 2
 * is asked for and used when granted (the context is taken only around
 * uploads and the frame's draws, and the frame is one texture per sync
 * index); version 1 leaves the frame bound at pixel shader slot 0.
 */

#include "hw_render.h"
#include "quakedef.h"
#include "sys.h"

#ifdef RHI_HAVE_D3D11

#include <stdlib.h>
#include <string.h>

#define COBJMACROS
#define CINTERFACE
#include <libretro.h>
#include <libretro_d3d11.h>

#include "shaders/generated/dxbc/hw_vs.h"
#include "shaders/generated/dxbc/hw_model_vs.h"
#include "shaders/generated/dxbc/hw_particle_vs.h"
#include "shaders/generated/dxbc/hw_lit_fs.h"
#include "shaders/generated/dxbc/hw_world_fs.h"
#include "shaders/generated/dxbc/hw_light_fs.h"
#include "shaders/generated/dxbc/hw_phong_fs.h"
#include "shaders/generated/dxbc/hw_turb_fs.h"
#include "shaders/generated/dxbc/hw_sky_fs.h"
#include "shaders/generated/dxbc/hw_flat_fs.h"

extern retro_environment_t environ_cb;
extern retro_log_printf_t  log_cb;

#define D11_MAX_SLOTS 8
#define D11_MAX_VBS   16

typedef struct {
    ID3D11Texture2D          *tex;
    ID3D11ShaderResourceView *srv;
    unsigned char             used, linear, levels;
} d11_tex_t;

typedef struct {
    ID3D11Texture2D          *tex;
    ID3D11RenderTargetView   *rtv;
    ID3D11ShaderResourceView *srv;
} d11_target_t;

static struct retro_hw_render_callback d11_hw;
static struct retro_hw_render_context_negotiation_interface_d3d11 d11_neg;
static const struct retro_hw_render_interface_d3d11 *d11_if;
static ID3D11Device        *d11_dev;
static ID3D11DeviceContext *d11_ctx;
static unsigned             d11_generation, d11_counter;
static qboolean             d11_v2;

static ID3D11VertexShader      *d11_vs[HW_IN_COUNT];
static ID3D11PixelShader       *d11_fs[HW_FS_COUNT];
static ID3D11InputLayout       *d11_layout[HW_IN_COUNT];
static ID3D11BlendState        *d11_blend[3];
static ID3D11DepthStencilState *d11_depth[3];   /* none, test, test + write */
static ID3D11RasterizerState   *d11_raster[2];   /* no culling, back faces */
static ID3D11SamplerState      *d11_sampler[HW_SAMPLER_COUNT];
static ID3D11Buffer            *d11_cbuf, *d11_stream_vb, *d11_stream_ib;
static ID3D11Buffer            *d11_vbs[D11_MAX_VBS];
static d11_tex_t                d11_tex[HW_MAX_TEXTURES];
static d11_target_t             d11_targets[D11_MAX_SLOTS];
static unsigned                 d11_ring;
static unsigned                 d11_num_slots, d11_slot;
static ID3D11Texture2D         *d11_depth_tex;
static ID3D11DepthStencilView  *d11_dsv;
static int                      d11_w, d11_h;
static qboolean                 d11_in_frame;

static hw_vertex_t *d11_verts;
static unsigned    *d11_indices;
static hw_consts_t *d11_consts;

#define D11_RELEASE(p) do { if (p) { IUnknown_Release((IUnknown *)(p)); (p) = NULL; } } while (0)

static void d11_lock(void)
{
    if (d11_v2 && d11_if->lock_context)
        d11_if->lock_context(d11_if->handle);
}

static void d11_unlock(void)
{
    if (d11_v2 && d11_if->unlock_context)
        d11_if->unlock_context(d11_if->handle);
}

static int hwd11_tex_create(int w, int h, int levels, unsigned flags)
{
    D3D11_TEXTURE2D_DESC td;
    d11_tex_t *t;
    int i;

    if (!d11_dev)
        return -1;
    for (i = 0; i < HW_MAX_TEXTURES; i++)
        if (!d11_tex[i].used)
            break;
    if (i == HW_MAX_TEXTURES)
        return -1;
    t = &d11_tex[i];
    memset(&td, 0, sizeof(td));
    td.Width            = (UINT)w;
    td.Height           = (UINT)h;
    td.MipLevels        = (UINT)levels;
    td.ArraySize        = 1;
    td.Format           = DXGI_FORMAT_R8G8B8A8_UNORM;
    td.SampleDesc.Count = 1;
    td.Usage            = D3D11_USAGE_DEFAULT;
    td.BindFlags        = D3D11_BIND_SHADER_RESOURCE;
    if (FAILED(ID3D11Device_CreateTexture2D(d11_dev, &td, NULL, &t->tex)))
        return -1;
    if (FAILED(ID3D11Device_CreateShaderResourceView(d11_dev,
                    (ID3D11Resource *)t->tex, NULL, &t->srv)))
    {
        D11_RELEASE(t->tex);
        return -1;
    }
    t->used   = 1;
    t->linear = (flags & HW_TEX_LINEAR_CLAMP) ? 1 : 0;
    t->levels = (unsigned char)levels;
    return i;
}

static void hwd11_tex_upload(int tex, int level, int x, int y, int w, int h,
                             const unsigned char *rgba, int pitch)
{
    D3D11_BOX box;
    if (tex < 0 || tex >= HW_MAX_TEXTURES || !d11_tex[tex].used)
        return;
    box.left   = (UINT)x;
    box.top    = (UINT)y;
    box.front  = 0;
    box.right  = (UINT)(x + w);
    box.bottom = (UINT)(y + h);
    box.back   = 1;
    d11_lock();
    ID3D11DeviceContext_UpdateSubresource(d11_ctx,
            (ID3D11Resource *)d11_tex[tex].tex, (UINT)level, &box, rgba,
            (UINT)pitch, 0);
    d11_unlock();
}

static void hwd11_tex_destroy(int tex)
{
    if (tex < 0 || tex >= HW_MAX_TEXTURES || !d11_tex[tex].used)
        return;
    D11_RELEASE(d11_tex[tex].srv);
    D11_RELEASE(d11_tex[tex].tex);
    d11_tex[tex].used = 0;
}

static int hwd11_vb_create(const hw_vertex_t *v, unsigned count)
{
    D3D11_BUFFER_DESC bd;
    D3D11_SUBRESOURCE_DATA sd;
    int i;

    if (!d11_dev || !count)
        return -1;
    for (i = 0; i < D11_MAX_VBS; i++)
        if (!d11_vbs[i])
            break;
    if (i == D11_MAX_VBS)
        return -1;
    memset(&bd, 0, sizeof(bd));
    bd.ByteWidth = count * (UINT)sizeof(*v);
    bd.Usage     = D3D11_USAGE_IMMUTABLE;
    bd.BindFlags = D3D11_BIND_VERTEX_BUFFER;
    memset(&sd, 0, sizeof(sd));
    sd.pSysMem = v;
    if (FAILED(ID3D11Device_CreateBuffer(d11_dev, &bd, &sd, &d11_vbs[i])))
        return -1;
    return i;
}

static void hwd11_vb_destroy(int vb)
{
    if (vb >= 0 && vb < D11_MAX_VBS)
        D11_RELEASE(d11_vbs[vb]);
}

static void d11_targets_destroy(void)
{
    unsigned i;
    for (i = 0; i < D11_MAX_SLOTS; i++)
    {
        D11_RELEASE(d11_targets[i].srv);
        D11_RELEASE(d11_targets[i].rtv);
        D11_RELEASE(d11_targets[i].tex);
    }
    D11_RELEASE(d11_dsv);
    D11_RELEASE(d11_depth_tex);
    d11_w = d11_h = 0;
}

static qboolean d11_targets_create(int w, int h)
{
    D3D11_TEXTURE2D_DESC td;
    unsigned i;

    memset(&td, 0, sizeof(td));
    td.Width            = (UINT)w;
    td.Height           = (UINT)h;
    td.MipLevels        = 1;
    td.ArraySize        = 1;
    td.Format           = DXGI_FORMAT_R8G8B8A8_UNORM;
    td.SampleDesc.Count = 1;
    td.Usage            = D3D11_USAGE_DEFAULT;
    td.BindFlags        = D3D11_BIND_RENDER_TARGET | D3D11_BIND_SHADER_RESOURCE;
    for (i = 0; i < d11_num_slots; i++)
    {
        d11_target_t *t = &d11_targets[i];
        if (   FAILED(ID3D11Device_CreateTexture2D(d11_dev, &td, NULL, &t->tex))
            || FAILED(ID3D11Device_CreateRenderTargetView(d11_dev,
                        (ID3D11Resource *)t->tex, NULL, &t->rtv))
            || FAILED(ID3D11Device_CreateShaderResourceView(d11_dev,
                        (ID3D11Resource *)t->tex, NULL, &t->srv)))
            return false;
    }
    td.Format    = DXGI_FORMAT_D32_FLOAT;
    td.BindFlags = D3D11_BIND_DEPTH_STENCIL;
    if (   FAILED(ID3D11Device_CreateTexture2D(d11_dev, &td, NULL, &d11_depth_tex))
        || FAILED(ID3D11Device_CreateDepthStencilView(d11_dev,
                    (ID3D11Resource *)d11_depth_tex, NULL, &d11_dsv)))
        return false;
    d11_w = w;
    d11_h = h;
    return true;
}

static qboolean hwd11_frame_begin(int *pw, int *ph, hw_frame_t *frame)
{
    d11_in_frame = false;
    if (!d11_generation)
        return false;
    /* The targets go round in the core's own order: the frontend's sync
     * index is its video thread's frame and may stand still for the
     * core's, which would draw over the texture being shown. */
    d11_slot = d11_ring++ % d11_num_slots;
    if (*pw != d11_w || *ph != d11_h)
    {
        d11_lock();
        d11_targets_destroy();
        if (!d11_targets_create(*pw, *ph))
        {
            d11_targets_destroy();
            d11_unlock();
            return false;
        }
        d11_unlock();
    }
    frame->verts   = d11_verts;
    frame->indices = d11_indices;
    frame->consts  = d11_consts;
    frame->consts_stride = sizeof(hw_consts_t);
    d11_in_frame   = true;
    return true;
}

static void hwd11_frame_end(const hw_draw_t *draws, unsigned num_draws,
                            unsigned num_verts, unsigned num_indices,
                            unsigned num_consts, const int *scissor)
{
    static const float clear[4] = { 0.0f, 0.0f, 0.0f, 1.0f };
    ID3D11DeviceContext *c = d11_ctx;
    d11_target_t *target   = &d11_targets[d11_slot];
    D3D11_MAPPED_SUBRESOURCE map;
    D3D11_VIEWPORT vp;
    D3D11_RECT rects[2];
    ID3D11ShaderResourceView *null_srv[2] = { NULL, NULL };
    UINT stride = sizeof(hw_vertex_t), zero = 0;
    unsigned i;
    int cur_pipe = -1, cur_vb = -2, cur_t0 = -1, cur_t1 = -1, cur_sc = -1;
    unsigned cur_consts = ~0u;

    (void)num_consts;
    if (!d11_in_frame)
        return;
    d11_in_frame = false;
    d11_lock();

    if (num_verts && SUCCEEDED(ID3D11DeviceContext_Map(c,
                    (ID3D11Resource *)d11_stream_vb, 0, D3D11_MAP_WRITE_DISCARD, 0, &map)))
    {
        memcpy(map.pData, d11_verts, (size_t)num_verts * sizeof(hw_vertex_t));
        ID3D11DeviceContext_Unmap(c, (ID3D11Resource *)d11_stream_vb, 0);
    }
    if (num_indices && SUCCEEDED(ID3D11DeviceContext_Map(c,
                    (ID3D11Resource *)d11_stream_ib, 0, D3D11_MAP_WRITE_DISCARD, 0, &map)))
    {
        memcpy(map.pData, d11_indices, (size_t)num_indices * sizeof(unsigned));
        ID3D11DeviceContext_Unmap(c, (ID3D11Resource *)d11_stream_ib, 0);
    }

    /* The frontend may have left one of these bound as an input. */
    ID3D11DeviceContext_PSSetShaderResources(c, 0, 1, null_srv);
    ID3D11DeviceContext_PSSetShaderResources(c, 1, 2, null_srv);
    ID3D11DeviceContext_OMSetRenderTargets(c, 1, &target->rtv, d11_dsv);
    ID3D11DeviceContext_ClearRenderTargetView(c, target->rtv, clear);
    ID3D11DeviceContext_ClearDepthStencilView(c, d11_dsv, D3D11_CLEAR_DEPTH, 1.0f, 0);

    vp.TopLeftX = vp.TopLeftY = 0.0f;
    vp.Width    = (float)d11_w;
    vp.Height   = (float)d11_h;
    vp.MinDepth = 0.0f;
    vp.MaxDepth = 1.0f;
    ID3D11DeviceContext_RSSetViewports(c, 1, &vp);
    rects[0].left   = 0;
    rects[0].top    = 0;
    rects[0].right  = d11_w;
    rects[0].bottom = d11_h;
    rects[1].left   = scissor[0] < 0 ? 0 : scissor[0];
    rects[1].top    = scissor[1] < 0 ? 0 : scissor[1];
    rects[1].right  = scissor[0] + scissor[2] > d11_w ? d11_w : scissor[0] + scissor[2];
    rects[1].bottom = scissor[1] + scissor[3] > d11_h ? d11_h : scissor[1] + scissor[3];

    ID3D11DeviceContext_IASetPrimitiveTopology(c, D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
    ID3D11DeviceContext_IASetIndexBuffer(c, d11_stream_ib, DXGI_FORMAT_R32_UINT, 0);
    ID3D11DeviceContext_VSSetConstantBuffers(c, 0, 1, &d11_cbuf);
    ID3D11DeviceContext_PSSetConstantBuffers(c, 0, 1, &d11_cbuf);
    ID3D11DeviceContext_GSSetShader(c, NULL, NULL, 0);
    ID3D11DeviceContext_HSSetShader(c, NULL, NULL, 0);
    ID3D11DeviceContext_DSSetShader(c, NULL, NULL, 0);

    for (i = 0; i < num_draws; i++)
    {
        const hw_draw_t *d = &draws[i];
        const hw_pipe_desc_t *p = &hw_pipe_desc[d->pipe];
        int sc = (d->flags & HW_DRAW_SCISSOR) ? 1 : 0;

        if (d->tex0 < 0 || d->tex1 < 0 || !d11_tex[d->tex0].used || !d11_tex[d->tex1].used)
            continue;
        if (d->vb != HW_VB_STREAM && (d->vb < 0 || !d11_vbs[d->vb]))
            continue;
        if (d->flags & HW_DRAW_GRAB)
            ID3D11DeviceContext_CopyResource(c, (ID3D11Resource *)d11_tex[d->tex0].tex,
                                             (ID3D11Resource *)target->tex);
        if (d->pipe != cur_pipe)
        {
            ID3D11DeviceContext_IASetInputLayout(c, d11_layout[p->input]);
            ID3D11DeviceContext_VSSetShader(c, d11_vs[p->input], NULL, 0);
            ID3D11DeviceContext_RSSetState(c, d11_raster[p->cull]);
            ID3D11DeviceContext_PSSetShader(c, d11_fs[p->fs], NULL, 0);
            ID3D11DeviceContext_OMSetBlendState(c, d11_blend[p->blend], NULL, 0xffffffffu);
            ID3D11DeviceContext_OMSetDepthStencilState(c,
                    d11_depth[p->depth_test ? (p->depth_write ? 2 : 1) : 0], 0);
            cur_pipe = d->pipe;
        }
        if (sc != cur_sc)
        {
            ID3D11DeviceContext_RSSetScissorRects(c, 1, &rects[sc]);
            cur_sc = sc;
        }
        if (p->input == HW_IN_POSES)
        {
            /* texture coordinates, then the two poses */
            static const UINT strides[3] = {
                2 * sizeof(float), sizeof(hw_pose_t), sizeof(hw_pose_t)
            };
            ID3D11Buffer *bufs[3];
            UINT at[3];
            bufs[0] = bufs[1] = bufs[2] = d11_vbs[d->vb];
            at[0] = d->st;
            at[1] = d->pose[0];
            at[2] = d->pose[1];
            ID3D11DeviceContext_IASetVertexBuffers(c, 0, 3, bufs, strides, at);
            cur_vb = -2;
        }
        else if (p->input == HW_IN_PARTICLES)
        {
            static const UINT strides[2] = { 2 * sizeof(float), sizeof(hw_particle_t) };
            ID3D11Buffer *bufs[2];
            UINT at[2];
            bufs[0] = bufs[1] = d11_stream_vb;
            at[0] = d->st;
            at[1] = d->pose[0];
            ID3D11DeviceContext_IASetVertexBuffers(c, 0, 2, bufs, strides, at);
            cur_vb = -2;
        }
        else if (d->vb != cur_vb)
        {
            ID3D11DeviceContext_IASetVertexBuffers(c, 0, 1,
                    d->vb == HW_VB_STREAM ? &d11_stream_vb : &d11_vbs[d->vb],
                    &stride, &zero);
            cur_vb = d->vb;
        }
        if (d->consts != cur_consts)
        {
            if (SUCCEEDED(ID3D11DeviceContext_Map(c, (ID3D11Resource *)d11_cbuf, 0,
                            D3D11_MAP_WRITE_DISCARD, 0, &map)))
            {
                memcpy(map.pData, &d11_consts[d->consts],
                       d->pipe == HW_PIPE_LIGHT ? sizeof(hw_consts_t) : HW_CONSTS_BASE);
                ID3D11DeviceContext_Unmap(c, (ID3D11Resource *)d11_cbuf, 0);
            }
            cur_consts = d->consts;
        }
        if (d->tex0 != cur_t0)
        {
            ID3D11DeviceContext_PSSetShaderResources(c, 1, 1, &d11_tex[d->tex0].srv);
            ID3D11DeviceContext_PSSetSamplers(c, 1, 1, &d11_sampler[
                    HW_SAMPLER(d11_tex[d->tex0].levels, d11_tex[d->tex0].linear)]);
            cur_t0 = d->tex0;
        }
        if (d->tex1 != cur_t1)
        {
            ID3D11DeviceContext_PSSetShaderResources(c, 2, 1, &d11_tex[d->tex1].srv);
            ID3D11DeviceContext_PSSetSamplers(c, 2, 1, &d11_sampler[
                    HW_SAMPLER(d11_tex[d->tex1].levels, d11_tex[d->tex1].linear)]);
            cur_t1 = d->tex1;
        }
        if (p->input == HW_IN_PARTICLES)
            ID3D11DeviceContext_DrawIndexedInstanced(c, d->count, d->instances, d->first, 0, 0);
        else
            ID3D11DeviceContext_DrawIndexed(c, d->count, d->first, 0);
    }

    ID3D11DeviceContext_OMSetRenderTargets(c, 0, NULL, NULL);
    if (d11_v2 && d11_if->set_texture)
        d11_if->set_texture(d11_if->handle, target->tex);
    else
        ID3D11DeviceContext_PSSetShaderResources(c, 0, 1, &target->srv);
    d11_unlock();
}

static unsigned hwd11_generation(void)
{
    return d11_generation;
}

static void d11_resources_destroy(void)
{
    unsigned i;
    for (i = 0; i < HW_MAX_TEXTURES; i++)
        if (d11_tex[i].used)
            hwd11_tex_destroy((int)i);
    for (i = 0; i < D11_MAX_VBS; i++)
        D11_RELEASE(d11_vbs[i]);
    d11_targets_destroy();
    for (i = 0; i < HW_IN_COUNT; i++)
    {
        D11_RELEASE(d11_vs[i]);
        D11_RELEASE(d11_layout[i]);
    }
    for (i = 0; i < HW_FS_COUNT; i++)
        D11_RELEASE(d11_fs[i]);
    D11_RELEASE(d11_blend[0]);
    D11_RELEASE(d11_blend[1]);
    D11_RELEASE(d11_blend[2]);
    for (i = 0; i < 3; i++)
        D11_RELEASE(d11_depth[i]);
    D11_RELEASE(d11_raster[0]);
    D11_RELEASE(d11_raster[1]);
    for (i = 0; i < HW_SAMPLER_COUNT; i++)
        D11_RELEASE(d11_sampler[i]);
    D11_RELEASE(d11_cbuf);
    D11_RELEASE(d11_stream_vb);
    D11_RELEASE(d11_stream_ib);
    free(d11_verts);
    free(d11_indices);
    free(d11_consts);
    d11_verts   = NULL;
    d11_indices = NULL;
    d11_consts  = NULL;
}

static qboolean d11_resources_create(void)
{
    static const D3D11_INPUT_ELEMENT_DESC elems[4] = {
        { "TEXCOORD", 0, DXGI_FORMAT_R32G32B32_FLOAT, 0, 0,  D3D11_INPUT_PER_VERTEX_DATA, 0 },
        { "TEXCOORD", 1, DXGI_FORMAT_R32G32_FLOAT,    0, 12, D3D11_INPUT_PER_VERTEX_DATA, 0 },
        { "TEXCOORD", 2, DXGI_FORMAT_R32G32_FLOAT,    0, 20, D3D11_INPUT_PER_VERTEX_DATA, 0 },
        { "TEXCOORD", 3, DXGI_FORMAT_R8G8B8A8_UNORM,  0, 28, D3D11_INPUT_PER_VERTEX_DATA, 0 }
    };
    static const D3D11_INPUT_ELEMENT_DESC posed[5] = {
        { "TEXCOORD", 0, DXGI_FORMAT_R32G32_FLOAT,   0, 0, D3D11_INPUT_PER_VERTEX_DATA, 0 },
        { "TEXCOORD", 1, DXGI_FORMAT_R8G8B8A8_UNORM, 1, 0, D3D11_INPUT_PER_VERTEX_DATA, 0 },
        { "TEXCOORD", 2, DXGI_FORMAT_R8G8B8A8_UNORM, 1, 4, D3D11_INPUT_PER_VERTEX_DATA, 0 },
        { "TEXCOORD", 3, DXGI_FORMAT_R8G8B8A8_UNORM, 2, 0, D3D11_INPUT_PER_VERTEX_DATA, 0 },
        { "TEXCOORD", 4, DXGI_FORMAT_R8G8B8A8_UNORM, 2, 4, D3D11_INPUT_PER_VERTEX_DATA, 0 }
    };
    static const D3D11_INPUT_ELEMENT_DESC particles[3] = {
        { "TEXCOORD", 0, DXGI_FORMAT_R32G32_FLOAT,    0, 0,  D3D11_INPUT_PER_VERTEX_DATA,   0 },
        { "TEXCOORD", 1, DXGI_FORMAT_R32G32B32_FLOAT, 1, 0,  D3D11_INPUT_PER_INSTANCE_DATA, 1 },
        { "TEXCOORD", 2, DXGI_FORMAT_R8G8B8A8_UNORM,  1, 12, D3D11_INPUT_PER_INSTANCE_DATA, 1 }
    };
    D3D11_BLEND_DESC bd;
    D3D11_DEPTH_STENCIL_DESC dd;
    D3D11_RASTERIZER_DESC rd;
    D3D11_SAMPLER_DESC sd;
    D3D11_BUFFER_DESC bud;
    ID3D11Device *dev = d11_dev;
    unsigned i, mask;

#define D11_FS(slot, code) \
    if (FAILED(ID3D11Device_CreatePixelShader(dev, code, sizeof(code), NULL, &d11_fs[slot]))) \
        return false
    if (   FAILED(ID3D11Device_CreateVertexShader(dev, dxbc_hw_vs, sizeof(dxbc_hw_vs),
                    NULL, &d11_vs[0]))
        || FAILED(ID3D11Device_CreateVertexShader(dev, dxbc_hw_model_vs, sizeof(dxbc_hw_model_vs),
                    NULL, &d11_vs[1]))
        || FAILED(ID3D11Device_CreateVertexShader(dev, dxbc_hw_particle_vs,
                    sizeof(dxbc_hw_particle_vs), NULL, &d11_vs[2])))
        return false;
    D11_FS(HW_FS_LIT, dxbc_hw_lit_fs);
    D11_FS(HW_FS_TURB, dxbc_hw_turb_fs);
    D11_FS(HW_FS_SKY, dxbc_hw_sky_fs);
    D11_FS(HW_FS_FLAT, dxbc_hw_flat_fs);
    D11_FS(HW_FS_WORLD, dxbc_hw_world_fs);
    D11_FS(HW_FS_LIGHT, dxbc_hw_light_fs);
    D11_FS(HW_FS_PHONG, dxbc_hw_phong_fs);
#undef D11_FS
    if (   FAILED(ID3D11Device_CreateInputLayout(dev, elems, 4, dxbc_hw_vs,
                    sizeof(dxbc_hw_vs), &d11_layout[0]))
        || FAILED(ID3D11Device_CreateInputLayout(dev, posed, 5, dxbc_hw_model_vs,
                    sizeof(dxbc_hw_model_vs), &d11_layout[1]))
        || FAILED(ID3D11Device_CreateInputLayout(dev, particles, 3, dxbc_hw_particle_vs,
                    sizeof(dxbc_hw_particle_vs), &d11_layout[2])))
        return false;
    hw_gpu_poses = hw_gpu_lights = hw_gpu_particles = true;
    hw_can_grab  = 1;

    memset(&bd, 0, sizeof(bd));
    bd.RenderTarget[0].RenderTargetWriteMask = D3D11_COLOR_WRITE_ENABLE_ALL;
    bd.RenderTarget[0].SrcBlend       = D3D11_BLEND_ONE;
    bd.RenderTarget[0].DestBlend      = D3D11_BLEND_ZERO;
    bd.RenderTarget[0].BlendOp        = D3D11_BLEND_OP_ADD;
    bd.RenderTarget[0].SrcBlendAlpha  = D3D11_BLEND_ONE;
    bd.RenderTarget[0].DestBlendAlpha = D3D11_BLEND_ZERO;
    bd.RenderTarget[0].BlendOpAlpha   = D3D11_BLEND_OP_ADD;
    if (FAILED(ID3D11Device_CreateBlendState(dev, &bd, &d11_blend[0])))
        return false;
    bd.RenderTarget[0].BlendEnable    = TRUE;
    bd.RenderTarget[0].SrcBlend       = D3D11_BLEND_SRC_ALPHA;
    bd.RenderTarget[0].DestBlend      = D3D11_BLEND_INV_SRC_ALPHA;
    bd.RenderTarget[0].SrcBlendAlpha  = D3D11_BLEND_ZERO;
    bd.RenderTarget[0].DestBlendAlpha = D3D11_BLEND_ONE;
    if (FAILED(ID3D11Device_CreateBlendState(dev, &bd, &d11_blend[1])))
        return false;
    bd.RenderTarget[0].DestBlend      = D3D11_BLEND_ONE;
    if (FAILED(ID3D11Device_CreateBlendState(dev, &bd, &d11_blend[2])))
        return false;

    memset(&dd, 0, sizeof(dd));
    dd.DepthFunc = D3D11_COMPARISON_LESS_EQUAL;
    for (i = 0; i < 3; i++)
    {
        dd.DepthEnable    = i ? TRUE : FALSE;
        dd.DepthWriteMask = (i == 2) ? D3D11_DEPTH_WRITE_MASK_ALL : D3D11_DEPTH_WRITE_MASK_ZERO;
        if (FAILED(ID3D11Device_CreateDepthStencilState(dev, &dd, &d11_depth[i])))
            return false;
    }

    memset(&rd, 0, sizeof(rd));
    rd.FillMode        = D3D11_FILL_SOLID;
    rd.CullMode        = D3D11_CULL_NONE;
    rd.DepthClipEnable = TRUE;
    rd.ScissorEnable   = TRUE;
    if (FAILED(ID3D11Device_CreateRasterizerState(dev, &rd, &d11_raster[0])))
        return false;
    rd.CullMode        = D3D11_CULL_BACK;
    if (FAILED(ID3D11Device_CreateRasterizerState(dev, &rd, &d11_raster[1])))
        return false;

    memset(&sd, 0, sizeof(sd));
    sd.Filter         = D3D11_FILTER_MIN_MAG_MIP_POINT;
    sd.AddressU       = sd.AddressV = sd.AddressW = D3D11_TEXTURE_ADDRESS_WRAP;
    sd.ComparisonFunc = D3D11_COMPARISON_NEVER;
    sd.MaxLOD         = D3D11_FLOAT32_MAX;
    if (FAILED(ID3D11Device_CreateSamplerState(dev, &sd, &d11_sampler[0])))
        return false;
    for (i = 0; i < HW_FILTER_COUNT; i++)
    {
        sd.Filter = (i & HW_FILTER_LINEAR) ? D3D11_FILTER_MIN_MAG_LINEAR_MIP_POINT
                                           : D3D11_FILTER_MIN_MAG_MIP_POINT;
        sd.MaxLOD = (i & HW_FILTER_NO_MIPS) ? 0.0f : D3D11_FLOAT32_MAX;
        if (FAILED(ID3D11Device_CreateSamplerState(dev, &sd, &d11_sampler[HW_SAMPLER_LEVEL(i)])))
            return false;
    }
    sd.MaxLOD   = D3D11_FLOAT32_MAX;
    sd.Filter   = D3D11_FILTER_MIN_MAG_LINEAR_MIP_POINT;
    sd.AddressU = sd.AddressV = sd.AddressW = D3D11_TEXTURE_ADDRESS_CLAMP;
    if (FAILED(ID3D11Device_CreateSamplerState(dev, &sd, &d11_sampler[1])))
        return false;

    memset(&bud, 0, sizeof(bud));
    bud.Usage          = D3D11_USAGE_DYNAMIC;
    bud.CPUAccessFlags = D3D11_CPU_ACCESS_WRITE;
    bud.ByteWidth      = sizeof(hw_consts_t);
    bud.BindFlags      = D3D11_BIND_CONSTANT_BUFFER;
    if (FAILED(ID3D11Device_CreateBuffer(dev, &bud, NULL, &d11_cbuf)))
        return false;
    bud.ByteWidth = sizeof(hw_vertex_t) * HW_MAX_VERTS;
    bud.BindFlags = D3D11_BIND_VERTEX_BUFFER;
    if (FAILED(ID3D11Device_CreateBuffer(dev, &bud, NULL, &d11_stream_vb)))
        return false;
    bud.ByteWidth = sizeof(unsigned) * HW_MAX_INDICES;
    bud.BindFlags = D3D11_BIND_INDEX_BUFFER;
    if (FAILED(ID3D11Device_CreateBuffer(dev, &bud, NULL, &d11_stream_ib)))
        return false;

    d11_verts   = (hw_vertex_t *)malloc(sizeof(hw_vertex_t) * HW_MAX_VERTS);
    d11_indices = (unsigned *)malloc(sizeof(unsigned) * HW_MAX_INDICES);
    d11_consts  = (hw_consts_t *)malloc(sizeof(hw_consts_t) * HW_MAX_CONSTS);
    if (!d11_verts || !d11_indices || !d11_consts)
        return false;

    /* The frame being drawn and the three before it, which the frontend
     * may still be showing or holding for its video thread. */
    (void)mask;
    (void)i;
    d11_num_slots = 4;
    d11_ring      = 0;
    return true;
}

static void hwd11_context_destroy(void)
{
    hw_render_context_lost();
    d11_generation = 0;
    if (d11_dev)
    {
        d11_lock();
        d11_resources_destroy();
        d11_unlock();
    }
    d11_dev = NULL;
    d11_ctx = NULL;
    d11_if  = NULL;
}

static void hwd11_context_reset(void)
{
    const struct retro_hw_render_interface *base = NULL;

    if (d11_dev)
        hwd11_context_destroy();
    if (   !environ_cb(RETRO_ENVIRONMENT_GET_HW_RENDER_INTERFACE, (void *)&base)
        || !base || base->interface_type != RETRO_HW_RENDER_INTERFACE_D3D11)
    {
        if (log_cb)
            log_cb(RETRO_LOG_ERROR, "hw-d3d11: no Direct3D 11 render interface\n");
        return;
    }
    d11_if  = (const struct retro_hw_render_interface_d3d11 *)base;
    d11_dev = d11_if->device;
    d11_ctx = d11_if->context;
    d11_v2  = d11_if->interface_version >= RETRO_HW_RENDER_INTERFACE_D3D11_VERSION_2;

    d11_lock();
    if (!d11_resources_create())
    {
        d11_resources_destroy();
        d11_unlock();
        if (log_cb)
            log_cb(RETRO_LOG_ERROR, "hw-d3d11: could not create resources\n");
        return;
    }
    d11_unlock();
    d11_generation = ++d11_counter;
    if (log_cb)
        log_cb(RETRO_LOG_INFO, "hw-d3d11: context up, interface version %u\n",
               d11_if->interface_version);
}

static qboolean hwd11_init(void)
{
    struct retro_hw_render_context_negotiation_interface probe;

    if (!environ_cb)
        return false;
    memset(&d11_hw, 0, sizeof(d11_hw));
    d11_hw.context_type    = RETRO_HW_CONTEXT_D3D11;
    d11_hw.version_major   = 11;
    d11_hw.version_minor   = 0;
    d11_hw.context_reset   = hwd11_context_reset;
    d11_hw.context_destroy = hwd11_context_destroy;
    if (!environ_cb(RETRO_ENVIRONMENT_SET_HW_RENDER, &d11_hw))
        return false;

    /* Ask for interface version 2 where the frontend knows of it. */
    memset(&probe, 0, sizeof(probe));
    probe.interface_type    = RETRO_HW_RENDER_CONTEXT_NEGOTIATION_INTERFACE_D3D11;
    probe.interface_version = 0;
    if (   environ_cb(RETRO_ENVIRONMENT_GET_HW_RENDER_CONTEXT_NEGOTIATION_INTERFACE_SUPPORT, &probe)
        && probe.interface_version >= 1)
    {
        d11_neg.interface_type    = RETRO_HW_RENDER_CONTEXT_NEGOTIATION_INTERFACE_D3D11;
        d11_neg.interface_version = RETRO_HW_RENDER_CONTEXT_NEGOTIATION_INTERFACE_D3D11_VERSION;
        d11_neg.max_render_interface_version = RETRO_HW_RENDER_INTERFACE_D3D11_VERSION_2;
        environ_cb(RETRO_ENVIRONMENT_SET_HW_RENDER_CONTEXT_NEGOTIATION_INTERFACE, &d11_neg);
    }
    return true;
}

static void hwd11_shutdown(void)
{
    if (d11_dev)
    {
        d11_generation = 0;
        d11_lock();
        d11_resources_destroy();
        d11_unlock();
    }
}

const hw_device_t hw_device_d3d11 = {
    "direct3d11", RHI_BACKEND_D3D11, 1,
    hwd11_init, hwd11_shutdown, hwd11_generation,
    hwd11_tex_create, hwd11_tex_upload, hwd11_tex_destroy, NULL,
    hwd11_vb_create, hwd11_vb_destroy,
    hwd11_frame_begin, hwd11_frame_end
};

#else /* !RHI_HAVE_D3D11 */

static qboolean hwd11_init(void) { return false; }

const hw_device_t hw_device_d3d11 = {
    "direct3d11", RHI_BACKEND_D3D11, 1,
    hwd11_init, NULL, NULL, NULL, NULL, NULL, NULL, NULL, NULL, NULL
};

#endif
