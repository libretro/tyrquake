/*
 * Direct3D 9 device of the hardware rasteriser (hw_render.h).
 *
 * The shaders are shader model 2 and are compiled once, in
 * context_reset, with the compiler the frontend's interface carries;
 * nothing is compiled at a draw.  The source below is the one in
 * shaders/src/hw_d3d9.hlsl.  The device is shared with the frontend and
 * taken only around uploads and the frame's draws.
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

static const char d9_source[] =
    "float4 m0 : register(c0);\n"
    "float4 m1 : register(c1);\n"
    "float4 m2 : register(c2);\n"
    "float4 m3 : register(c3);\n"
    "float4 eye_time : register(c4);\n"
    "float4 params : register(c5);\n"
    "float4 tone : register(c6);\n"
    "float4 tint : register(c7);\n"
    "float4 halfpixel : register(c8);\n"
    "sampler2D tex0 : register(s0);\n"
    "sampler2D tex1 : register(s1);\n"
    "struct VIN\n"
    "{\n"
    "   float3 pos : POSITION;\n"
    "   float2 st : TEXCOORD0;\n"
    "   float2 lm : TEXCOORD1;\n"
    "   float4 color : COLOR0;\n"
    "};\n"
    "struct VOUT\n"
    "{\n"
    "   float4 pos : POSITION;\n"
    "   float4 uv : TEXCOORD0;\n"
    "   float4 color : TEXCOORD1;\n"
    "   float4 wpos : TEXCOORD2;\n"
    "};\n"
    "VOUT vs_world(VIN i)\n"
    "{\n"
    "   VOUT o;\n"
    "   o.uv    = float4(i.st, i.lm);\n"
    "   o.color = i.color * tint;\n"
    "   o.wpos  = float4(i.pos, 1.0);\n"
    "   o.pos   = m0 * i.pos.x + m1 * i.pos.y + m2 * i.pos.z + m3;\n"
    "   o.pos.xy += halfpixel.xy * o.pos.w;\n"
    "   return o;\n"
    "}\n"
    "struct PIN\n"
    "{\n"
    "   float2 st : TEXCOORD0;\n"
    "   float4 pos0 : POSITION0;\n"
    "   float4 normal0 : NORMAL0;\n"
    "   float4 pos1 : POSITION1;\n"
    "   float4 normal1 : NORMAL1;\n"
    "};\n"
    "VOUT vs_model(PIN i)\n"
    "{\n"
    "   VOUT o;\n"
    "   float3 p  = lerp(i.pos0.xyz, i.pos1.xyz, params.y);\n"
    "   float3 n  = lerp(i.normal0.xyz, i.normal1.xyz, step(0.5, params.y)) * 2.0 - 1.0;\n"
    "   float row = max(eye_time.w + min(dot(n, eye_time.xyz), 0.0) * params.x, 0.0);\n"
    "   float l   = saturate((16128.0 - row) / 32640.0);\n"
    "   o.uv    = float4(i.st, 0.5, 0.5);\n"
    "   o.color = float4(l, l, l, 1.0) * tint;\n"
    "   o.wpos  = float4(n, 1.0);\n"
    "   o.pos   = m0 * p.x + m1 * p.y + m2 * p.z + m3;\n"
    "   o.pos.xy += halfpixel.xy * o.pos.w;\n"
    "   return o;\n"
    "}\n"
    "struct QIN\n"
    "{\n"
    "   float2 corner : TEXCOORD0;\n"
    "   float3 pos : POSITION;\n"
    "   float4 color : COLOR0;\n"
    "};\n"
    "VOUT vs_particle(QIN i)\n"
    "{\n"
    "   VOUT o;\n"
    "   float4 c   = m0 * i.pos.x + m1 * i.pos.y + m2 * i.pos.z + m3;\n"
    "   float size = max(min(c.w * 4.0, 256.0), c.w) * step(8.0, c.w);\n"
    "   o.uv    = 0.5;\n"
    "   o.color = i.color * tint;\n"
    "   o.wpos  = float4(i.pos, 1.0);\n"
    "   o.pos   = float4(c.xy + i.corner * params.xy * size, c.zw);\n"
    "   o.pos.xy += halfpixel.xy * o.pos.w;\n"
    "   return o;\n"
    "}\n"
    "float3 hw_tone(float3 c)\n"
    "{\n"
    "   c = (c + tone.z - 0.5) * tone.y + 0.5;\n"
    "   return pow(saturate(c), tone.x);\n"
    "}\n"
    "float4 ps_lit(VOUT i) : COLOR0\n"
    "{\n"
    "   float4 t = tex2D(tex0, i.uv.xy);\n"
    "   float3 l = tex2D(tex1, i.uv.zw).rgb * i.color.rgb * 4.0;\n"
    "   clip(t.a - 0.25);\n"
    "   if (t.a < 0.75)\n"
    "      l = float3(1.0, 1.0, 1.0);\n"
    "   return float4(hw_tone(t.rgb * l), 1.0);\n"
    "}\n"
    "float4 ps_world(VOUT i) : COLOR0\n"
    "{\n"
    "   float4 t = tex2D(tex0, i.uv.xy);\n"
    "   float3 l = tex2D(tex1, i.uv.zw).rgb * 2.0078431;\n"
    "   clip(t.a - 0.25);\n"
    "   if (t.a < 0.75)\n"
    "      l = float3(1.0, 1.0, 1.0);\n"
    "   return float4(hw_tone(t.rgb * l), 1.0);\n"
    "}\n"
    "float4 light_pos[4] : register(c16);\n"
    "float4 light_rgb[4] : register(c20);\n"
    "float4 ps_light(VOUT i) : COLOR0\n"
    "{\n"
    "   float4 t = tex2D(tex0, i.uv.xy);\n"
    "   float3 l = tex2D(tex1, i.uv.zw).rgb;\n"
    "   float3 n = i.color.rgb * 2.0078740 - 1.0078740;\n"
    "   float3 a = light_pos[0].xyz - i.wpos.xyz;\n"
    "   float3 b = light_pos[1].xyz - i.wpos.xyz;\n"
    "   float3 c = light_pos[2].xyz - i.wpos.xyz;\n"
    "   float3 d = light_pos[3].xyz - i.wpos.xyz;\n"
    "   float4 h = float4(dot(a, n), dot(b, n), dot(c, n), dot(d, n));\n"
    "   float4 q = float4(dot(a, a), dot(b, b), dot(c, c), dot(d, d));\n"
    "   float4 v;\n"
    "   q  = max(q - h * h, 0.01);\n"
    "   v  = eye_time - abs(h) - q * rsqrt(q) * 1.0854;\n"
    "   v  = max(v, 0.0) * saturate((v - params) * 0.0625 + 0.5);\n"
    "   l += light_rgb[0].rgb * v.x + light_rgb[1].rgb * v.y\n"
    "      + light_rgb[2].rgb * v.z + light_rgb[3].rgb * v.w;\n"
    "   l  = saturate(l) * 2.0078431;\n"
    "   clip(t.a - 0.25);\n"
    "   if (t.a < 0.75)\n"
    "      l = float3(1.0, 1.0, 1.0);\n"
    "   return float4(hw_tone(t.rgb * l), 1.0);\n"
    "}\n"
    "float4 ps_phong(VOUT i) : COLOR0\n"
    "{\n"
    "   float4 t  = tex2D(tex0, i.uv.xy);\n"
    "   float3 n  = normalize(i.wpos.xyz);\n"
    "   float row = max(eye_time.w + min(dot(n, eye_time.xyz), 0.0) * params.x, 0.0);\n"
    "   float s   = max(dot(n, float3(params.zw, tone.w)), 0.0);\n"
    "   float3 l;\n"
    "   s   = s * s;\n"
    "   s   = s * s;\n"
    "   s   = s * s;\n"
    "   s   = s * s;\n"
    "   row = max(row - s * 5120.0, 0.0);\n"
    "   l   = tint.rgb * clamp((16128.0 - row) / 8160.0, 0.0, 4.0);\n"
    "   clip(t.a - 0.25);\n"
    "   if (t.a < 0.75)\n"
    "      l = float3(1.0, 1.0, 1.0);\n"
    "   return float4(hw_tone(t.rgb * l), 1.0);\n"
    "}\n"
    "float4 ps_turb(VOUT i) : COLOR0\n"
    "{\n"
    "   float2 st = i.uv.xy + 0.125 * sin(i.uv.yx * 3.14159265 + eye_time.w * 0.98174770);\n"
    "   float4 t  = tex2D(tex0, st);\n"
    "   return float4(hw_tone(t.rgb), params.x);\n"
    "}\n"
    "float4 ps_sky(VOUT i) : COLOR0\n"
    "{\n"
    "   float3 d = i.wpos.xyz - eye_time.xyz;\n"
    "   float len;\n"
    "   float2 st;\n"
    "   float4 back;\n"
    "   float4 front;\n"
    "   d.z  *= 3.0;\n"
    "   len   = 378.0 / length(d);\n"
    "   st    = d.xy * len;\n"
    "   back  = tex2D(tex0, (st + eye_time.w * 8.0) / 128.0);\n"
    "   front = tex2D(tex1, (st + eye_time.w * 16.0) / 128.0);\n"
    "   return float4(hw_tone(lerp(back.rgb, front.rgb, front.a)), 1.0);\n"
    "}\n"
    "float4 ps_flat(VOUT i) : COLOR0\n"
    "{\n"
    "   float4 t = tex2D(tex0, i.uv.xy) * i.color;\n"
    "   clip(t.a - 0.004);\n"
    "   return float4(hw_tone(t.rgb), t.a);\n"
    "}\n"
    /* Shader model 3 does not mix with 2: ps_flat for vs_particle */
    "float4 ps_particle(float4 color : TEXCOORD1) : COLOR0\n"
    "{\n"
    "   return float4(hw_tone(color.rgb), color.a);\n"
    "}\n";

#define D9_MAX_SLOTS 8
#define D9_MAX_VBS   16

/* ID3DBlob, as far as it is used: <d3dcompiler.h> is not required. */
typedef struct d9_blob_vtbl {
    HRESULT (WINAPI *QueryInterface)(void *, REFIID, void **);
    ULONG   (WINAPI *AddRef)(void *);
    ULONG   (WINAPI *Release)(void *);
    void   *(WINAPI *GetBufferPointer)(void *);
    SIZE_T  (WINAPI *GetBufferSize)(void *);
} d9_blob_vtbl;
typedef struct d9_blob { const d9_blob_vtbl *vtbl; } d9_blob;

typedef struct {
    IDirect3DTexture9 *tex;
    unsigned char      used, linear, levels;
} d9_tex_t;

static struct retro_hw_render_callback d9_hw;
static const struct retro_hw_render_interface_d3d9 *d9_if;
static IDirect3DDevice9 *d9_dev;
static unsigned          d9_generation, d9_counter;

static IDirect3DVertexShader9      *d9_vs[HW_IN_COUNT];
static IDirect3DPixelShader9       *d9_particle_fs;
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

static hw_vertex_t *d9_verts;
static unsigned    *d9_indices;
static hw_consts_t *d9_consts;

#define D9_RELEASE(p) do { if (p) { IUnknown_Release((IUnknown *)(p)); (p) = NULL; } } while (0)

static int hwd9_tex_create(int w, int h, int levels, unsigned flags)
{
    int i;
    if (!d9_dev)
        return -1;
    for (i = 0; i < HW_MAX_TEXTURES; i++)
        if (!d9_tex[i].used)
            break;
    if (i == HW_MAX_TEXTURES)
        return -1;
    d9_if->lock_context(d9_if->handle);
    if (FAILED(IDirect3DDevice9_CreateTexture(d9_dev, (UINT)w, (UINT)h, (UINT)levels,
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
    return i;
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
    if (SUCCEEDED(IDirect3DTexture9_LockRect(d9_tex[tex].tex, (UINT)level, &lr, &rc, 0)))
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
    DWORD addr   = t->linear ? D3DTADDRESS_CLAMP : D3DTADDRESS_WRAP;
    IDirect3DDevice9_SetSamplerState(d9_dev, stage, D3DSAMP_MINFILTER, filter);
    IDirect3DDevice9_SetSamplerState(d9_dev, stage, D3DSAMP_MAGFILTER, filter);
    IDirect3DDevice9_SetSamplerState(d9_dev, stage, D3DSAMP_MIPFILTER,
                                     (level & HW_FILTER_NO_MIPS) ? D3DTEXF_NONE : D3DTEXF_POINT);
    IDirect3DDevice9_SetSamplerState(d9_dev, stage, D3DSAMP_ADDRESSU, addr);
    IDirect3DDevice9_SetSamplerState(d9_dev, stage, D3DSAMP_ADDRESSV, addr);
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
    unsigned cur_consts = ~0u;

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
    if (num_indices && SUCCEEDED(IDirect3DIndexBuffer9_Lock(d9_stream_ib, 0,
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
    half[0] = -1.0f / (float)d9_w;
    half[1] = 1.0f / (float)d9_h;
    half[2] = half[3] = 0.0f;
    IDirect3DDevice9_SetVertexShaderConstantF(dev, 8, half, 1);

    for (i = 0; i < num_draws; i++)
    {
        const hw_draw_t *d = &draws[i];
        const hw_pipe_desc_t *pd = &hw_pipe_desc[d->pipe];
        int sc = (d->flags & HW_DRAW_SCISSOR) ? 1 : 0;
        unsigned nverts;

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
            IDirect3DDevice9_SetPixelShader(dev, pd->input == HW_IN_PARTICLES
                                            ? d9_particle_fs : d9_fs[pd->fs]);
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
            IDirect3DDevice9_SetPixelShaderConstantF(dev, 0, (const float *)&d9_consts[d->consts], 8);
            if (d->pipe == HW_PIPE_LIGHT)
                IDirect3DDevice9_SetPixelShaderConstantF(dev, 16,
                        &d9_consts[d->consts].light_pos[0][0], 2 * HW_DRAW_LIGHTS);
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
    D9_RELEASE(d9_particle_fs);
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

static d9_blob *d9_compile(const char *entry, const char *target)
{
    d9_blob *code = NULL, *err = NULL;
    HRESULT hr = d9_if->D3DCompile(d9_source, sizeof(d9_source) - 1, "hw_d3d9.hlsl",
            NULL, NULL, entry, target, 1 << 15, 0, (void **)&code, (void **)&err);
    if (err)
    {
        if (FAILED(hr) && log_cb)
            log_cb(RETRO_LOG_ERROR, "hw-d3d9: %s: %s\n", entry,
                   (const char *)err->vtbl->GetBufferPointer(err));
        err->vtbl->Release(err);
    }
    return SUCCEEDED(hr) ? code : NULL;
}

/* Instances need shader model 3; a device without draws the particles
 * the CPU has written out. */
static qboolean d9_particles_create(const D3DCAPS9 *caps)
{
    static const D3DVERTEXELEMENT9 elems[4] = {
        { 0, 0,  D3DDECLTYPE_FLOAT2,  D3DDECLMETHOD_DEFAULT, D3DDECLUSAGE_TEXCOORD, 0 },
        { 1, 0,  D3DDECLTYPE_FLOAT3,  D3DDECLMETHOD_DEFAULT, D3DDECLUSAGE_POSITION, 0 },
        { 1, 12, D3DDECLTYPE_UBYTE4N, D3DDECLMETHOD_DEFAULT, D3DDECLUSAGE_COLOR,    0 },
        D3DDECL_END()
    };
    d9_blob *vs, *fs;
    qboolean ok;

    if (   caps->VertexShaderVersion < D3DVS_VERSION(3, 0)
        || caps->PixelShaderVersion < D3DPS_VERSION(3, 0)
        || !(caps->DevCaps2 & D3DDEVCAPS2_STREAMOFFSET) || caps->MaxStreams < 2)
        return false;
    vs = d9_compile("vs_particle", "vs_3_0");
    fs = d9_compile("ps_particle", "ps_3_0");
    ok = vs && fs
      && SUCCEEDED(IDirect3DDevice9_CreateVertexShader(d9_dev,
                    (const DWORD *)vs->vtbl->GetBufferPointer(vs), &d9_vs[HW_IN_PARTICLES]))
      && SUCCEEDED(IDirect3DDevice9_CreatePixelShader(d9_dev,
                    (const DWORD *)fs->vtbl->GetBufferPointer(fs), &d9_particle_fs))
      && SUCCEEDED(IDirect3DDevice9_CreateVertexDeclaration(d9_dev, elems,
                    &d9_decl[HW_IN_PARTICLES]));
    if (vs)
        vs->vtbl->Release(vs);
    if (fs)
        fs->vtbl->Release(fs);
    return ok;
}

static qboolean d9_resources_create(void)
{
    static const D3DVERTEXELEMENT9 elems[5] = {
        { 0, 0,  D3DDECLTYPE_FLOAT3,  D3DDECLMETHOD_DEFAULT, D3DDECLUSAGE_POSITION, 0 },
        { 0, 12, D3DDECLTYPE_FLOAT2,  D3DDECLMETHOD_DEFAULT, D3DDECLUSAGE_TEXCOORD, 0 },
        { 0, 20, D3DDECLTYPE_FLOAT2,  D3DDECLMETHOD_DEFAULT, D3DDECLUSAGE_TEXCOORD, 1 },
        { 0, 28, D3DDECLTYPE_UBYTE4N, D3DDECLMETHOD_DEFAULT, D3DDECLUSAGE_COLOR,    0 },
        D3DDECL_END()
    };
    static const D3DVERTEXELEMENT9 posed[6] = {
        { 0, 0, D3DDECLTYPE_FLOAT2,  D3DDECLMETHOD_DEFAULT, D3DDECLUSAGE_TEXCOORD, 0 },
        { 1, 0, D3DDECLTYPE_UBYTE4N, D3DDECLMETHOD_DEFAULT, D3DDECLUSAGE_POSITION, 0 },
        { 1, 4, D3DDECLTYPE_UBYTE4N, D3DDECLMETHOD_DEFAULT, D3DDECLUSAGE_NORMAL,   0 },
        { 2, 0, D3DDECLTYPE_UBYTE4N, D3DDECLMETHOD_DEFAULT, D3DDECLUSAGE_POSITION, 1 },
        { 2, 4, D3DDECLTYPE_UBYTE4N, D3DDECLMETHOD_DEFAULT, D3DDECLUSAGE_NORMAL,   1 },
        D3DDECL_END()
    };
    static const char *const vs_entry[2] = { "vs_world", "vs_model" };
    static const char *const fs_entry[HW_FS_COUNT] = {
        "ps_lit", "ps_turb", "ps_sky", "ps_flat", "ps_world", "ps_light",
        "ps_phong"
    };
    IDirect3DDevice9 *dev = d9_dev;
    D3DCAPS9 caps;
    unsigned i, mask;

    if (!d9_if->D3DCompile)
    {
        if (log_cb)
            log_cb(RETRO_LOG_ERROR, "hw-d3d9: the frontend has no shader compiler\n");
        return false;
    }
    for (i = 0; i < 2; i++)
    {
        d9_blob *b = d9_compile(vs_entry[i], "vs_2_0");
        HRESULT hr;
        if (!b)
            return false;
        hr = IDirect3DDevice9_CreateVertexShader(dev, (const DWORD *)b->vtbl->GetBufferPointer(b), &d9_vs[i]);
        b->vtbl->Release(b);
        if (FAILED(hr))
            return false;
    }
    for (i = 0; i < HW_FS_COUNT; i++)
    {
        d9_blob *b = d9_compile(fs_entry[i], "ps_2_0");
        HRESULT hr;
        /* The light shader is close to what ps_2_0 may be long; the
         * lights go into the lightmaps where it does not compile. */
        if (!b && i == HW_FS_LIGHT)
            continue;
        if (!b)
            return false;
        hr = IDirect3DDevice9_CreatePixelShader(dev, (const DWORD *)b->vtbl->GetBufferPointer(b), &d9_fs[i]);
        b->vtbl->Release(b);
        if (FAILED(hr))
            return false;
    }
    if (   FAILED(IDirect3DDevice9_CreateVertexDeclaration(dev, elems, &d9_decl[0]))
        || FAILED(IDirect3DDevice9_CreateVertexDeclaration(dev, posed, &d9_decl[1]))
        || FAILED(IDirect3DDevice9_CreateVertexBuffer(dev, sizeof(hw_vertex_t) * HW_MAX_VERTS,
                    D3DUSAGE_DYNAMIC | D3DUSAGE_WRITEONLY, 0, D3DPOOL_DEFAULT, &d9_stream_vb, NULL))
        || FAILED(IDirect3DDevice9_CreateIndexBuffer(dev, sizeof(unsigned) * HW_MAX_INDICES,
                    D3DUSAGE_DYNAMIC | D3DUSAGE_WRITEONLY, D3DFMT_INDEX32, D3DPOOL_DEFAULT,
                    &d9_stream_ib, NULL)))
        return false;

    d9_verts   = (hw_vertex_t *)malloc(sizeof(hw_vertex_t) * HW_MAX_VERTS);
    d9_indices = (unsigned *)malloc(sizeof(unsigned) * HW_MAX_INDICES);
    d9_consts  = (hw_consts_t *)malloc(sizeof(hw_consts_t) * HW_MAX_CONSTS);
    if (!d9_verts || !d9_indices || !d9_consts)
        return false;

    hw_gpu_lights = d9_fs[HW_FS_LIGHT] != NULL;
    /* A pose is found by its offset in a stream. */
    memset(&caps, 0, sizeof(caps));
    hw_gpu_poses = SUCCEEDED(IDirect3DDevice9_GetDeviceCaps(dev, &caps))
                && (caps.DevCaps2 & D3DDEVCAPS2_STREAMOFFSET) && caps.MaxStreams >= 3;
    hw_gpu_particles = d9_particles_create(&caps);
    hw_can_grab      = 1;

    (void)mask;
    (void)i;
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
        log_cb(RETRO_LOG_INFO, "hw-d3d9: context up\n");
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
