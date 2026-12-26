/*
 * headless_d3d12.c: a small Direct3D 12 frontend, for the Windows core under
 * Wine with vkd3d-proton (or on Windows), with the arguments of
 * headless_d3d11.c.
 *
 * HL_D3D12_V1=1 gives the core version 1 of RetroArch's interface, else it
 * is version 2, with a fence that says when the frame is done.
 *
 * It holds the core to what a real one would: a call that fails, a list that
 * cannot be closed, shader bytecode whose checksum is wrong or missing (which
 * Windows refuses), a barrier from a state a target or a texture is not in.
 * The exit code is headless.c's: 3 for an error, 4 where --expect was not
 * seen, 6 with no picture.
 */
#define COBJMACROS
#define CINTERFACE
#define WIDL_C_INLINE_WRAPPERS    /* for what returns a structure */
#include <windows.h>
#include <initguid.h>
#include <d3d12.h>
#include "libretro.h"
#include "libretro_d3d12.h"

#define HLD_NAME        "d3d12"
#define HLD_CONTEXT     RETRO_HW_CONTEXT_D3D12
#define HLD_NEGOTIATION RETRO_HW_RENDER_CONTEXT_NEGOTIATION_INTERFACE_D3D12
#define HLD_BEFORE
#include "headless_win.h"

/* --- the device -------------------------------------------------------- */

#define HLD_STATE D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE

static ID3D12Device *hld_dev;
static ID3D12CommandQueue *hld_queue;
static ID3D12CommandAllocator *hld_alloc;
static ID3D12GraphicsCommandList *hld_list;
static ID3D12Fence *hld_fence;
static ID3D12DeviceVtbl hld_real, hld_held;
static ID3D12GraphicsCommandListVtbl hld_lreal, hld_lheld;
static ID3D12Resource *hld_shown;
static ID3D12Fence *hld_shown_fence;
static UINT64 hld_shown_value, hld_value;
static struct retro_hw_render_interface_d3d12 hld_if;
static unsigned hld_sync;

/* What state each resource is in, by the lists as they are recorded: the
 * core records and submits in one order. */
static struct { ID3D12Resource *res; D3D12_RESOURCE_STATES state; } hld_states[2048];
static unsigned hld_states_n;

/* The table itself is written to: vkd3d-proton knows its own by where that is */
static void hld_table(void *table, const void *of, size_t size)
{
   DWORD was;
   if (VirtualProtect(table, size, PAGE_READWRITE, &was))
      memcpy(table, of, size);
   else
      hld_error("the calls cannot be watched");
}

static HRESULT hld_result(HRESULT hr, const char *what)
{
   if (FAILED(hr))
      hld_error("%s failed (0x%lx)", what, (unsigned long)hr);
   return hr;
}

static void hld_state_is(ID3D12Resource *res, D3D12_RESOURCE_STATES state)
{
   unsigned i;
   for (i = 0; i < hld_states_n; i++)
      if (hld_states[i].res == res)
         break;
   if (i == sizeof(hld_states) / sizeof(hld_states[0]))
      return;
   if (i == hld_states_n)
      hld_states_n++;
   hld_states[i].res   = res;
   hld_states[i].state = state;
}

static HRESULT WINAPI hld_CreateCommittedResource(ID3D12Device *d, const D3D12_HEAP_PROPERTIES *hp,
      D3D12_HEAP_FLAGS flags, const D3D12_RESOURCE_DESC *desc, D3D12_RESOURCE_STATES state,
      const D3D12_CLEAR_VALUE *clear, REFIID iid, void **to)
{
   HRESULT hr = hld_result(hld_real.CreateCommittedResource(d, hp, flags, desc, state, clear, iid, to),
         "CreateCommittedResource");
   if (SUCCEEDED(hr) && to)
      hld_state_is((ID3D12Resource *)*to, state);
   return hr;
}

static HRESULT WINAPI hld_CreateGraphicsPipelineState(ID3D12Device *d,
      const D3D12_GRAPHICS_PIPELINE_STATE_DESC *desc, REFIID iid, void **to)
{
   hld_bytecode(desc->VS.pShaderBytecode, desc->VS.BytecodeLength);
   hld_bytecode(desc->PS.pShaderBytecode, desc->PS.BytecodeLength);
   return hld_result(hld_real.CreateGraphicsPipelineState(d, desc, iid, to), "CreateGraphicsPipelineState");
}

static HRESULT WINAPI hld_CreateRootSignature(ID3D12Device *d, UINT mask, const void *blob, SIZE_T n, REFIID iid, void **to)
{
   return hld_result(hld_real.CreateRootSignature(d, mask, blob, n, iid, to), "CreateRootSignature");
}

static void WINAPI hld_ResourceBarrier(ID3D12GraphicsCommandList *l, UINT n, const D3D12_RESOURCE_BARRIER *b)
{
   UINT i;
   unsigned k;
   for (i = 0; i < n; i++)
   {
      const D3D12_RESOURCE_TRANSITION_BARRIER *t = &b[i].Transition;
      if (b[i].Type != D3D12_RESOURCE_BARRIER_TYPE_TRANSITION)
         continue;
      if (t->StateBefore == t->StateAfter)
         hld_error("a barrier from state 0x%x to itself", (unsigned)t->StateBefore);
      /* (of one level of many it says nothing about the others) */
      if (t->Subresource && t->Subresource != D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES)
         continue;
      for (k = 0; k < hld_states_n; k++)
         if (hld_states[k].res == t->pResource && hld_states[k].state != t->StateBefore)
            hld_error("a barrier from state 0x%x of a resource in 0x%x", (unsigned)t->StateBefore,
                  (unsigned)hld_states[k].state);
      hld_state_is(t->pResource, t->StateAfter);
   }
   hld_lreal.ResourceBarrier(l, n, b);
}

static HRESULT WINAPI hld_Close(ID3D12GraphicsCommandList *l)
{
   return hld_result(hld_lreal.Close(l), "Close");
}
static void WINAPI hld_DrawIndexedInstanced(ID3D12GraphicsCommandList *l, UINT n, UINT many, UINT first, INT base, UINT at)
{
   hld_draws++;
   hld_instanced += many > 1;
   hld_lreal.DrawIndexedInstanced(l, n, many, first, base, at);
}

static HRESULT WINAPI hld_CreateCommandList(ID3D12Device *d, UINT mask, D3D12_COMMAND_LIST_TYPE type,
      ID3D12CommandAllocator *a, ID3D12PipelineState *p, REFIID iid, void **to)
{
   HRESULT hr = hld_result(hld_real.CreateCommandList(d, mask, type, a, p, iid, to), "CreateCommandList");
   if (SUCCEEDED(hr))
   {
      ID3D12GraphicsCommandList *l = (ID3D12GraphicsCommandList *)*to;
      if (!hld_lreal.Close)
      {
         hld_lreal = hld_lheld = *l->lpVtbl;
         hld_lheld.Close                = hld_Close;
         hld_lheld.ResourceBarrier      = hld_ResourceBarrier;
         hld_lheld.DrawIndexedInstanced = hld_DrawIndexedInstanced;
         hld_table((void *)l->lpVtbl, &hld_lheld, sizeof(hld_lheld));
      }
   }
   return hr;
}

static void hld_set_texture(void *h, ID3D12Resource *t, DXGI_FORMAT format)
{
   (void)h;
   (void)format;
   hld_shown       = t;
   hld_shown_fence = NULL;
}
static void hld_set_texture_fenced(void *h, ID3D12Resource *t, DXGI_FORMAT format, ID3D12Fence *f, UINT64 value)
{
   hld_set_texture(h, t, format);
   hld_shown_fence = f;
   hld_shown_value = value;
}
static unsigned hld_sync_index(void *h) { (void)h; return hld_sync; }
static unsigned hld_sync_mask(void *h) { (void)h; return (1u << HLD_SYNCS) - 1u; }
static void hld_sync_wait(void *h) { (void)h; }

/* Until the device has done what it was given: the core leaves a frame out
 * where that is behind, and the same frames are to come every time */
static void hld_wait(ID3D12Fence *f, UINT64 value)
{
   DWORD t = GetTickCount();
   while (ID3D12Fence_GetCompletedValue(f) < value)
   {
      if (GetTickCount() - t > 60000)
      {
         hld_error("the device does not get done");
         return;
      }
      Sleep(0);
   }
}

static int hld_start(void)
{
   D3D12_COMMAND_QUEUE_DESC qd;
   HRESULT hr = D3D12CreateDevice(NULL, D3D_FEATURE_LEVEL_11_0, &IID_ID3D12Device, (void **)&hld_dev);
   if (FAILED(hr))
   {
      fprintf(stderr, "no Direct3D 12 device (0x%lx)\n", (unsigned long)hr);
      return 0;
   }
   memset(&qd, 0, sizeof(qd));
   if (     FAILED(ID3D12Device_CreateCommandQueue(hld_dev, &qd, &IID_ID3D12CommandQueue, (void **)&hld_queue))
         || FAILED(ID3D12Device_CreateCommandAllocator(hld_dev, D3D12_COMMAND_LIST_TYPE_DIRECT,
               &IID_ID3D12CommandAllocator, (void **)&hld_alloc))
         || FAILED(ID3D12Device_CreateCommandList(hld_dev, 0, D3D12_COMMAND_LIST_TYPE_DIRECT, hld_alloc, NULL,
               &IID_ID3D12GraphicsCommandList, (void **)&hld_list))
         || FAILED(ID3D12Device_CreateFence(hld_dev, 0, D3D12_FENCE_FLAG_NONE, &IID_ID3D12Fence,
               (void **)&hld_fence)))
      return 0;
   ID3D12GraphicsCommandList_Close(hld_list);
   hld_v1   = getenv("HL_D3D12_V1");
   hld_real = hld_held = *hld_dev->lpVtbl;
   hld_held.CreateCommittedResource     = hld_CreateCommittedResource;
   hld_held.CreateGraphicsPipelineState = hld_CreateGraphicsPipelineState;
   hld_held.CreateRootSignature         = hld_CreateRootSignature;
   hld_held.CreateCommandList           = hld_CreateCommandList;
   hld_table((void *)hld_dev->lpVtbl, &hld_held, sizeof(hld_held));
   hld_if.interface_type    = RETRO_HW_RENDER_INTERFACE_D3D12;
   hld_if.interface_version = RETRO_HW_RENDER_INTERFACE_D3D12_VERSION;
   hld_if.device            = hld_dev;
   hld_if.queue             = hld_queue;
   hld_if.required_state    = HLD_STATE;
   hld_if.set_texture       = hld_set_texture;
   if (!hld_v1)
   {
      hld_if.get_sync_index      = hld_sync_index;
      hld_if.get_sync_index_mask = hld_sync_mask;
      hld_if.wait_sync_index     = hld_sync_wait;
      hld_if.set_texture_fenced  = hld_set_texture_fenced;
   }
   return 1;
}

static void hld_stop(void)
{
   HRESULT hr = ID3D12Device_GetDeviceRemovedReason(hld_dev);
   if (hr != S_OK)
      hld_error("the device was lost (0x%lx)", (unsigned long)hr);
   hld_table((void *)hld_dev->lpVtbl, &hld_real, sizeof(hld_real));
   ID3D12GraphicsCommandList_Release(hld_list);
   ID3D12CommandAllocator_Release(hld_alloc);
   ID3D12Fence_Release(hld_fence);
   ID3D12CommandQueue_Release(hld_queue);
   if (ID3D12Device_Release(hld_dev))
      hld_error("the core kept something of the device's");
   printf("d3d12: %u draws, %u instanced, %u shaders, %d errors\n",
         hld_draws, hld_instanced, hld_shaders, hld_errors);
}

static void hld_frame_shown(unsigned w, unsigned h)
{
   ID3D12Resource *to = NULL;
   D3D12_RESOURCE_DESC desc, bd;
   D3D12_HEAP_PROPERTIES hp;
   D3D12_PLACED_SUBRESOURCE_FOOTPRINT at;
   D3D12_TEXTURE_COPY_LOCATION src, dst;
   D3D12_RESOURCE_BARRIER b;
   ID3D12CommandList *lists[1];
   UINT64 size = 0;
   void *data = NULL;
   unsigned k;

   hld_sync = (hld_sync + 1) % HLD_SYNCS;
   if (!hld_shown)
   {
      hld_error("a frame, and no texture for it");
      return;
   }
   for (k = 0; k < hld_states_n; k++)
      if (hld_states[k].res == hld_shown && hld_states[k].state != HLD_STATE)
         hld_error("the frame is handed over in state 0x%x", (unsigned)hld_states[k].state);
   ID3D12CommandQueue_Signal(hld_queue, hld_fence, ++hld_value);
   hld_wait(hld_fence, hld_value);
   if (hld_shown_fence && ID3D12Fence_GetCompletedValue(hld_shown_fence) < hld_shown_value)
      hld_error("the fence of the frame says it is not done, and it is");
   if (!hld_looked_at())
      return;

   desc = ID3D12Resource_GetDesc(hld_shown);
   if (desc.Width != w || desc.Height != h)
      hld_error("a texture of %ux%u for a frame of %ux%u", (unsigned)desc.Width, desc.Height, w, h);
   ID3D12Device_GetCopyableFootprints(hld_dev, &desc, 0, 1, 0, &at, NULL, NULL, &size);
   memset(&hp, 0, sizeof(hp));
   hp.Type = D3D12_HEAP_TYPE_READBACK;
   memset(&bd, 0, sizeof(bd));
   bd.Dimension        = D3D12_RESOURCE_DIMENSION_BUFFER;
   bd.Width            = size;
   bd.Height           = bd.DepthOrArraySize = bd.MipLevels = 1;
   bd.SampleDesc.Count = 1;
   bd.Layout           = D3D12_TEXTURE_LAYOUT_ROW_MAJOR;
   if (FAILED(hld_real.CreateCommittedResource(hld_dev, &hp, D3D12_HEAP_FLAG_NONE, &bd,
         D3D12_RESOURCE_STATE_COPY_DEST, NULL, &IID_ID3D12Resource, (void **)&to)))
   {
      hld_error("the frame could not be read back");
      return;
   }
   ID3D12CommandAllocator_Reset(hld_alloc);
   ID3D12GraphicsCommandList_Reset(hld_list, hld_alloc, NULL);
   memset(&b, 0, sizeof(b));
   b.Type                   = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
   b.Transition.pResource   = hld_shown;
   b.Transition.Subresource = D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES;
   b.Transition.StateBefore = HLD_STATE;
   b.Transition.StateAfter  = D3D12_RESOURCE_STATE_COPY_SOURCE;
   hld_lreal.ResourceBarrier(hld_list, 1, &b);
   memset(&src, 0, sizeof(src));
   memset(&dst, 0, sizeof(dst));
   src.pResource       = hld_shown;
   src.Type            = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX;
   dst.pResource       = to;
   dst.Type            = D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT;
   dst.PlacedFootprint = at;
   ID3D12GraphicsCommandList_CopyTextureRegion(hld_list, &dst, 0, 0, 0, &src, NULL);
   b.Transition.StateBefore = D3D12_RESOURCE_STATE_COPY_SOURCE;
   b.Transition.StateAfter  = HLD_STATE;
   hld_lreal.ResourceBarrier(hld_list, 1, &b);
   ID3D12GraphicsCommandList_Close(hld_list);
   lists[0] = (ID3D12CommandList *)hld_list;
   ID3D12CommandQueue_ExecuteCommandLists(hld_queue, 1, lists);
   ID3D12CommandQueue_Signal(hld_queue, hld_fence, ++hld_value);
   hld_wait(hld_fence, hld_value);
   if (SUCCEEDED(ID3D12Resource_Map(to, 0, NULL, &data)))
   {
      hld_picture(data, (unsigned)desc.Width, desc.Height, at.Footprint.RowPitch,
            desc.Format == DXGI_FORMAT_R8G8B8A8_UNORM);
      ID3D12Resource_Unmap(to, 0, NULL);
   }
   ID3D12Resource_Release(to);
}

#include "headless_win.h"
