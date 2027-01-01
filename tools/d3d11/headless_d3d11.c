/*
 * headless_d3d11.c: a small Direct3D 11 frontend, for the Windows core under
 * Wine (or on Windows).  It is tools/headless.c for what that cannot be, as
 * tools/d3d9/headless_d3d9.c is for Direct3D 9, and takes the same arguments:
 *
 *   headless_d3d11.exe tyrquake_libretro.dll id1/pak0.pak [--frames N]
 *      [--dump a,b,c] [--every N] [--near N] [--out PREFIX] [--save DIR]
 *      [--sys DIR] [--opt key=value]... [--hold ID:FROM:TO]...
 *      [--expect BACKEND] [--hashes FILE] [--quiet]
 *      [--before N:FILE]... [--before-opt key=value]
 *
 * HL_D3D11_V1=1 gives the core version 1 of RetroArch's interface, where the
 * frame is what it leaves at pixel shader slot 0; else it is version 2, with
 * the context to be taken and let go of.
 *
 * It holds the core to what a real one would: a call on the context without
 * having it (version 2), a call that fails, shader bytecode whose checksum
 * is wrong (which Windows refuses), a texture that is drawn to
 * while the shader reads it.  All state is cleared at every frame, as if the
 * frontend had drawn.  The exit code is headless.c's: 3 for an error, 4
 * where --expect was not seen, 6 with no picture.
 */
#define COBJMACROS
#define CINTERFACE
#include <windows.h>
#include <initguid.h>
#include <d3d11.h>
#include "libretro.h"
#include "libretro_d3d11.h"

#define HLD_NAME        "d3d11"
#define HLD_CONTEXT     RETRO_HW_CONTEXT_D3D11
#define HLD_NEGOTIATION RETRO_HW_RENDER_CONTEXT_NEGOTIATION_INTERFACE_D3D11
#define HLD_BEFORE
#include "headless_win.h"

/* --- the device -------------------------------------------------------- */

static ID3D11Device *hld_dev;
static ID3D11DeviceContext *hld_ctx;
static ID3D11DeviceVtbl hld_dreal, hld_dheld;
static ID3D11DeviceContextVtbl hld_creal, hld_cheld;
static ID3D11Texture2D *hld_shown;
static struct retro_hw_render_interface_d3d11 hld_if;
static int hld_touched = 1;
static unsigned hld_sync;

static void hld_result(HRESULT hr, const char *what)
{
   if (FAILED(hr))
      hld_error("%s failed (0x%lx)", what, (unsigned long)hr);
}
static void hld_mine(const char *what)
{
   if (!hld_v1 && !hld_lock)
      hld_error("%s without the context", what);
}

#define DEV(name, args, pass) \
   static HRESULT WINAPI hld_##name args \
   { HRESULT hr = hld_dreal.name pass; hld_result(hr, #name); return hr; }
#define CODE(name, kind) \
   static HRESULT WINAPI hld_##name(ID3D11Device *d, const void *code, SIZE_T n, ID3D11ClassLinkage *l, kind **to) \
   { HRESULT hr = hld_dreal.name(d, code, n, l, to); hld_result(hr, #name); hld_bytecode(code, n); return hr; }
CODE(CreateVertexShader, ID3D11VertexShader)
CODE(CreatePixelShader, ID3D11PixelShader)
DEV(CreateBuffer, (ID3D11Device *d, const D3D11_BUFFER_DESC *a, const D3D11_SUBRESOURCE_DATA *b, ID3D11Buffer **to), (d, a, b, to))
DEV(CreateTexture2D, (ID3D11Device *d, const D3D11_TEXTURE2D_DESC *a, const D3D11_SUBRESOURCE_DATA *b, ID3D11Texture2D **to), (d, a, b, to))
DEV(CreateInputLayout, (ID3D11Device *d, const D3D11_INPUT_ELEMENT_DESC *a, UINT n, const void *c, SIZE_T s, ID3D11InputLayout **to), (d, a, n, c, s, to))
DEV(CreateShaderResourceView, (ID3D11Device *d, ID3D11Resource *r, const D3D11_SHADER_RESOURCE_VIEW_DESC *a, ID3D11ShaderResourceView **to), (d, r, a, to))
DEV(CreateRenderTargetView, (ID3D11Device *d, ID3D11Resource *r, const D3D11_RENDER_TARGET_VIEW_DESC *a, ID3D11RenderTargetView **to), (d, r, a, to))

/* A render target that is read by the same draw: Windows unbinds it there
 * without a word, and what is read is nothing */
static void hld_check(void)
{
   ID3D11RenderTargetView *rt = NULL;
   ID3D11DepthStencilView *ds = NULL;
   ID3D11ShaderResourceView *sr[4];
   ID3D11VertexShader *vs = NULL;
   ID3D11PixelShader *ps = NULL;
   ID3D11InputLayout *il = NULL;
   ID3D11Resource *to = NULL, *from;
   D3D11_VIEWPORT vp;
   UINT n = 1;
   int i;
   hld_draws++;
   hld_mine("a draw");
   ID3D11DeviceContext_OMGetRenderTargets(hld_ctx, 1, &rt, &ds);
   ID3D11DeviceContext_PSGetShaderResources(hld_ctx, 0, 4, sr);
   ID3D11DeviceContext_VSGetShader(hld_ctx, &vs, NULL, NULL);
   ID3D11DeviceContext_PSGetShader(hld_ctx, &ps, NULL, NULL);
   ID3D11DeviceContext_IAGetInputLayout(hld_ctx, &il);
   ID3D11DeviceContext_RSGetViewports(hld_ctx, &n, &vp);
   if (!rt || !ds || !vs || !ps || !il || !n)
      hld_error("a draw without %s", !rt ? "a target" : !ds ? "depth" : !vs ? "a vertex shader"
            : !ps ? "a pixel shader" : !il ? "a layout" : "a viewport");
   if (rt)
      ID3D11RenderTargetView_GetResource(rt, &to);
   for (i = 0; i < 4; i++)
      if (sr[i])
      {
         ID3D11ShaderResourceView_GetResource(sr[i], &from);
         if (from == to)
            hld_error("a draw to a texture that it reads");
         ID3D11Resource_Release(from);
         ID3D11ShaderResourceView_Release(sr[i]);
      }
   if (to) ID3D11Resource_Release(to);
   if (rt) ID3D11RenderTargetView_Release(rt);
   if (ds) ID3D11DepthStencilView_Release(ds);
   if (vs) ID3D11VertexShader_Release(vs);
   if (ps) ID3D11PixelShader_Release(ps);
   if (il) ID3D11InputLayout_Release(il);
}

static void WINAPI hld_DrawIndexed(ID3D11DeviceContext *c, UINT n, UINT first, INT base)
{
   hld_check();
   hld_creal.DrawIndexed(c, n, first, base);
}
static void WINAPI hld_DrawIndexedInstanced(ID3D11DeviceContext *c, UINT n, UINT many, UINT first, INT base, UINT at)
{
   hld_check();
   hld_instanced++;
   hld_creal.DrawIndexedInstanced(c, n, many, first, base, at);
}
static HRESULT WINAPI hld_Map(ID3D11DeviceContext *c, ID3D11Resource *r, UINT sub, D3D11_MAP how, UINT flags, D3D11_MAPPED_SUBRESOURCE *to)
{
   HRESULT hr = hld_creal.Map(c, r, sub, how, flags, to);
   hld_mine("Map");
   hld_result(hr, "Map");
   return hr;
}
static void WINAPI hld_UpdateSubresource(ID3D11DeviceContext *c, ID3D11Resource *r, UINT sub, const D3D11_BOX *box, const void *data, UINT row, UINT depth)
{
   hld_mine("UpdateSubresource");
   hld_creal.UpdateSubresource(c, r, sub, box, data, row, depth);
}
static void WINAPI hld_CopyResource(ID3D11DeviceContext *c, ID3D11Resource *to, ID3D11Resource *from)
{
   hld_mine("CopyResource");
   hld_creal.CopyResource(c, to, from);
}

static bool hld_lock_context(void *h)
{
   bool touched = hld_touched != 0;
   (void)h;
   hld_lock++;
   hld_touched = 0;
   return touched;
}
static void hld_unlock_context(void *h)
{
   (void)h;
   if (--hld_lock < 0)
      hld_error("the context was let go of more often than taken");
}
static void hld_set_texture(void *h, ID3D11Texture2D *t)
{
   (void)h;
   if (!hld_lock)
      hld_error("a texture handed over without the context");
   hld_shown = t;
}
static unsigned hld_sync_index(void *h) { (void)h; return hld_sync; }
static unsigned hld_sync_mask(void *h) { (void)h; return (1u << HLD_SYNCS) - 1u; }
static void hld_sync_wait(void *h)
{
   (void)h;
   if (hld_lock)
      hld_error("a wait with the context held");
}

static int hld_start(void)
{
   static const D3D_FEATURE_LEVEL want = D3D_FEATURE_LEVEL_11_0;
   D3D_FEATURE_LEVEL got;
   HRESULT hr = D3D11CreateDevice(NULL, D3D_DRIVER_TYPE_HARDWARE, NULL, 0, &want, 1,
         D3D11_SDK_VERSION, &hld_dev, &got, &hld_ctx);
   if (FAILED(hr))
   {
      fprintf(stderr, "no Direct3D 11 device (0x%lx)\n", (unsigned long)hr);
      return 0;
   }
   hld_v1    = getenv("HL_D3D11_V1");
   hld_dreal = hld_dheld = *hld_dev->lpVtbl;
   hld_creal = hld_cheld = *hld_ctx->lpVtbl;
   hld_dheld.CreateVertexShader       = hld_CreateVertexShader;
   hld_dheld.CreatePixelShader        = hld_CreatePixelShader;
   hld_dheld.CreateBuffer             = hld_CreateBuffer;
   hld_dheld.CreateTexture2D          = hld_CreateTexture2D;
   hld_dheld.CreateInputLayout        = hld_CreateInputLayout;
   hld_dheld.CreateShaderResourceView = hld_CreateShaderResourceView;
   hld_dheld.CreateRenderTargetView   = hld_CreateRenderTargetView;
   hld_cheld.DrawIndexed              = hld_DrawIndexed;
   hld_cheld.DrawIndexedInstanced     = hld_DrawIndexedInstanced;
   hld_cheld.Map                      = hld_Map;
   hld_cheld.UpdateSubresource        = hld_UpdateSubresource;
   hld_cheld.CopyResource             = hld_CopyResource;
   hld_dev->lpVtbl = &hld_dheld;
   hld_ctx->lpVtbl = &hld_cheld;
   hld_if.interface_type      = RETRO_HW_RENDER_INTERFACE_D3D11;
   /* (what was agreed on with the core holds for its next device) */
   if (!hld_if.interface_version)
      hld_if.interface_version = RETRO_HW_RENDER_INTERFACE_D3D11_VERSION;
   hld_if.device              = hld_dev;
   hld_if.context             = hld_ctx;
   hld_if.featureLevel        = got;
   if (!hld_v1)
   {
      hld_if.lock_context        = hld_lock_context;
      hld_if.unlock_context      = hld_unlock_context;
      hld_if.set_texture         = hld_set_texture;
      hld_if.get_sync_index      = hld_sync_index;
      hld_if.get_sync_index_mask = hld_sync_mask;
      hld_if.wait_sync_index     = hld_sync_wait;
   }
   return 1;
}

static void hld_stop(void)
{
   HRESULT hr = ID3D11Device_GetDeviceRemovedReason(hld_dev);
   if (hr != S_OK)
      hld_error("the device was lost (0x%lx)", (unsigned long)hr);
   hld_dev->lpVtbl = &hld_dreal;
   hld_ctx->lpVtbl = &hld_creal;
   ID3D11DeviceContext_ClearState(hld_ctx);
   ID3D11DeviceContext_Flush(hld_ctx);
   ID3D11DeviceContext_Release(hld_ctx);
   if (ID3D11Device_Release(hld_dev))
      hld_error("the core kept something of the device's");
   printf("d3d11: %u draws, %u instanced, %u shaders, %d errors\n",
         hld_draws, hld_instanced, hld_shaders, hld_errors);
}

/* The frame the core has handed over, one way or the other */
static void hld_frame_shown(unsigned w, unsigned h)
{
   ID3D11Texture2D *from = hld_shown, *to = NULL;
   ID3D11ShaderResourceView *view = NULL;
   D3D11_TEXTURE2D_DESC td;
   D3D11_MAPPED_SUBRESOURCE at;
   hld_sync = (hld_sync + 1) % HLD_SYNCS;
   if (hld_v1)
   {
      from = NULL;
      ID3D11DeviceContext_PSGetShaderResources(hld_ctx, 0, 1, &view);
      if (view)
      {
         ID3D11ShaderResourceView_GetResource(view, (ID3D11Resource **)(void *)&from);
         ID3D11ShaderResourceView_Release(view);
      }
   }
   if (!from)
      hld_error("a frame, and no texture for it");
   else if (hld_looked_at())
   {
      ID3D11Texture2D_GetDesc(from, &td);
      if (td.Width != w || td.Height != h)
         hld_error("a texture of %ux%u for a frame of %ux%u", td.Width, td.Height, w, h);
      td.Usage          = D3D11_USAGE_STAGING;
      td.BindFlags      = 0;
      td.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
      td.MiscFlags      = 0;
      if (     SUCCEEDED(hld_dreal.CreateTexture2D(hld_dev, &td, NULL, &to)))
      {
         hld_creal.CopyResource(hld_ctx, (ID3D11Resource *)to, (ID3D11Resource *)from);
         if (SUCCEEDED(hld_creal.Map(hld_ctx, (ID3D11Resource *)to, 0, D3D11_MAP_READ, 0, &at)))
         {
            hld_picture(at.pData, td.Width, td.Height, at.RowPitch,
                  td.Format == DXGI_FORMAT_R8G8B8A8_UNORM);
            ID3D11DeviceContext_Unmap(hld_ctx, (ID3D11Resource *)to, 0);
         }
         else
            hld_error("the frame could not be read back");
         ID3D11Texture2D_Release(to);
      }
      else
         hld_error("the frame could not be read back");
   }
   if (hld_v1 && from)
      ID3D11Texture2D_Release(from);
   ID3D11DeviceContext_ClearState(hld_ctx);   /* the frontend has drawn */
   hld_touched = 1;
}

#include "headless_win.h"
