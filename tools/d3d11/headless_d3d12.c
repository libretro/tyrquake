/*
 * headless_d3d12.c: a small Direct3D 12 frontend, for the Windows core under
 * Wine with vkd3d-proton (or on Windows), with the arguments of
 * headless_d3d11.c.
 *
 * HL_D3D12_V1=1 gives the core version 1 of RetroArch's interface, else it
 * is version 2, with a fence that says when the frame is done.
 * --upscale WxH stands in for the frontend's temporal upscaler and checks
 * what the core gives it; HL_SHOW_MOTION_RAW=1 writes the motion vectors of
 * the frames that are dumped as PREFIX_NNNNN.mv.
 *
 * The device is behind: what the core's fence says is two frames late
 * (HL_BUSY_FENCE=N: N frames), however fast it is, and what a frame reads is
 * noted as it is recorded.  So a resource that is let go of, or a descriptor
 * that is written over, while a frame in flight reads it is an error.
 *
 * It holds the core to what a real one would: a call that fails, a list that
 * cannot be closed, a wait for the device in retro_run, shader bytecode whose checksum is wrong or missing (which
 * Windows refuses), a barrier from a state a target or a texture is not in, a
 * buffer used as what it is not at the time, a dispatch that meets what the
 * one before it wrote with no barrier between them.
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
static ID3D12FenceVtbl hld_freal, hld_fheld;
static ID3D12Resource *hld_shown;
static ID3D12Fence *hld_shown_fence;
static UINT64 hld_shown_value, hld_value;
static struct retro_hw_render_interface_d3d12 hld_if;
static unsigned hld_sync;

/* What state each resource is in, by the lists as they are recorded: the
 * core records and submits in one order. */
static struct {
   ID3D12Resource *res;
   D3D12_RESOURCE_STATES state;
   UINT64 at, size;           /* a buffer's address */
   UINT64 used;               /* the last frame that reads or writes it */
} hld_states[8192];
static unsigned hld_states_n;
static ID3D12CommandQueueVtbl hld_qreal, hld_qheld;
static ID3D12ResourceVtbl hld_rreal, hld_rheld;
static UINT64 hld_core_value;   /* what the core's fence was last told to say */
#define HLD_CORE_VALUE hld_core_value
static int hld_behind = 2;

/* The heap of what shaders read, and the last frame that reads each */
#define HLD_VIEWS 65536
static D3D12_CPU_DESCRIPTOR_HANDLE hld_views_cpu;
static D3D12_GPU_DESCRIPTOR_HANDLE hld_views_gpu;
static unsigned hld_views_n, hld_views_step;
static struct { ID3D12Resource *res; UINT64 used; } hld_views[HLD_VIEWS];

static UINT64 hld_core_done(void)
{
   return hld_core_value > (UINT64)hld_behind ? hld_core_value - (UINT64)hld_behind : 0;
}
static int hld_find(const ID3D12Resource *res)
{
   unsigned i;
   for (i = 0; i < hld_states_n; i++)
      if (hld_states[i].res == res)
         return (int)i;
   return -1;
}
static void hld_use(const ID3D12Resource *res)
{
   const int i = hld_find(res);
   if (i >= 0)
      hld_states[i].used = hld_core_value + 1;
}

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
   int i = hld_find(res);
   if (i < 0)
   {
      if (hld_states_n == sizeof(hld_states) / sizeof(hld_states[0]))
      {
         hld_error("too many resources for this frontend");
         return;
      }
      i = (int)hld_states_n++;
      memset(&hld_states[i], 0, sizeof(hld_states[i]));
   }
   hld_states[i].res   = res;
   hld_states[i].state = state;
}

static ULONG WINAPI hld_Release(ID3D12Resource *res)
{
   const ULONG left = hld_rreal.Release(res);
   const int i      = left ? -1 : hld_find(res);
   if (i >= 0)
   {
      if (hld_running && hld_states[i].used > hld_core_done())
         hld_error("a resource is let go of that frame %u reads, and %u are done",
               (unsigned)hld_states[i].used, (unsigned)hld_core_done());
      hld_states[i] = hld_states[--hld_states_n];
   }
   return left;
}

static HRESULT WINAPI hld_CreateDescriptorHeap(ID3D12Device *d, const D3D12_DESCRIPTOR_HEAP_DESC *desc, REFIID iid, void **to)
{
   HRESULT hr = hld_result(hld_real.CreateDescriptorHeap(d, desc, iid, to), "CreateDescriptorHeap");
   if (     SUCCEEDED(hr) && desc->Type == D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV
         && (desc->Flags & D3D12_DESCRIPTOR_HEAP_FLAG_SHADER_VISIBLE))
   {
      ID3D12DescriptorHeap *heap = (ID3D12DescriptorHeap *)*to;
      hld_views_cpu  = ID3D12DescriptorHeap_GetCPUDescriptorHandleForHeapStart(heap);
      hld_views_gpu  = ID3D12DescriptorHeap_GetGPUDescriptorHandleForHeapStart(heap);
      hld_views_step = ID3D12Device_GetDescriptorHandleIncrementSize(d, desc->Type);
      hld_views_n    = desc->NumDescriptors < HLD_VIEWS ? desc->NumDescriptors : HLD_VIEWS;
      memset(hld_views, 0, sizeof(hld_views));
   }
   return hr;
}

static void WINAPI hld_CreateShaderResourceView(ID3D12Device *d, ID3D12Resource *res,
      const D3D12_SHADER_RESOURCE_VIEW_DESC *desc, D3D12_CPU_DESCRIPTOR_HANDLE at)
{
   const SIZE_T i = hld_views_step ? (at.ptr - hld_views_cpu.ptr) / hld_views_step : HLD_VIEWS;
   if (at.ptr >= hld_views_cpu.ptr && i < hld_views_n)
   {
      if (hld_running && hld_views[i].used > hld_core_done())
         hld_error("a descriptor is written over that frame %u reads, and %u are done",
               (unsigned)hld_views[i].used, (unsigned)hld_core_done());
      hld_views[i].res = res;
   }
   hld_real.CreateShaderResourceView(d, res, desc, at);
}

static void WINAPI hld_SetGraphicsRootDescriptorTable(ID3D12GraphicsCommandList *l, UINT root, D3D12_GPU_DESCRIPTOR_HANDLE at)
{
   const UINT64 i = hld_views_step ? (at.ptr - hld_views_gpu.ptr) / hld_views_step : HLD_VIEWS;
   if (at.ptr >= hld_views_gpu.ptr && i < hld_views_n && hld_views[i].res)
   {
      hld_views[i].used = hld_core_value + 1;
      hld_use(hld_views[i].res);
   }
   hld_lreal.SetGraphicsRootDescriptorTable(l, root, at);
}

static void WINAPI hld_IASetVertexBuffers(ID3D12GraphicsCommandList *l, UINT slot, UINT n, const D3D12_VERTEX_BUFFER_VIEW *v)
{
   UINT i;
   unsigned k;
   for (i = 0; v && i < n; i++)
      for (k = 0; k < hld_states_n; k++)
         if (hld_states[k].at && v[i].BufferLocation >= hld_states[k].at
               && v[i].BufferLocation < hld_states[k].at + hld_states[k].size)
            hld_states[k].used = hld_core_value + 1;
   hld_lreal.IASetVertexBuffers(l, slot, n, v);
}

static HRESULT WINAPI hld_Signal(ID3D12CommandQueue *q, ID3D12Fence *f, UINT64 value)
{
   if (f != hld_fence)
      hld_core_value = value;
   return hld_qreal.Signal(q, f, value);
}
static UINT64 WINAPI hld_GetCompletedValue(ID3D12Fence *f)
{
   const UINT64 real = hld_freal.GetCompletedValue(f);
   return hld_running && f != hld_fence && real > hld_core_done() ? hld_core_done() : real;
}

static HRESULT WINAPI hld_CreateCommittedResource(ID3D12Device *d, const D3D12_HEAP_PROPERTIES *hp,
      D3D12_HEAP_FLAGS flags, const D3D12_RESOURCE_DESC *desc, D3D12_RESOURCE_STATES state,
      const D3D12_CLEAR_VALUE *clear, REFIID iid, void **to)
{
   HRESULT hr = hld_result(hld_real.CreateCommittedResource(d, hp, flags, desc, state, clear, iid, to),
         "CreateCommittedResource");
   if (SUCCEEDED(hr) && to)
   {
      ID3D12Resource *res = (ID3D12Resource *)*to;
      int i;
      if (!hld_rreal.Release)
      {
         hld_rreal = hld_rheld = *res->lpVtbl;
         hld_rheld.Release = hld_Release;
         hld_table((void *)res->lpVtbl, &hld_rheld, sizeof(hld_rheld));
      }
      hld_state_is(res, state);
      i = hld_find(res);
      if (i >= 0 && desc->Dimension == D3D12_RESOURCE_DIMENSION_BUFFER)
      {
         hld_states[i].at   = ID3D12Resource_GetGPUVirtualAddress(res);
         hld_states[i].size = desc->Width;
      }
   }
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

static HRESULT WINAPI hld_SetEventOnCompletion(ID3D12Fence *f, UINT64 value, HANDLE event)
{
   if (hld_running)
      hld_error("the core waits for the device in retro_run");
   return hld_freal.SetEventOnCompletion(f, value, event);
}

static bool hld_wrote;             /* a dispatch has, since the last barrier */

static void WINAPI hld_ResourceBarrier(ID3D12GraphicsCommandList *l, UINT n, const D3D12_RESOURCE_BARRIER *b)
{
   UINT i;
   unsigned k;
   hld_wrote = false;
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
      hld_use(t->pResource);
   }
   hld_lreal.ResourceBarrier(l, n, b);
}

/* A buffer is in no state when a list begins, and comes to be in one by being
 * used, or in more than one where they only read. */
#define HLD_READS (D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE \
      | D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE | D3D12_RESOURCE_STATE_COPY_SOURCE)
static void hld_buffer(const ID3D12Resource *res, UINT64 at, D3D12_RESOURCE_STATES as)
{
   unsigned k;
   for (k = 0; k < hld_states_n; k++)
   {
      const D3D12_RESOURCE_STATES is = hld_states[k].state;
      if (!hld_states[k].at || (res ? hld_states[k].res != res
               : at < hld_states[k].at || at >= hld_states[k].at + hld_states[k].size))
         continue;
      if (!is || (!(is & ~HLD_READS) && !(as & ~HLD_READS)))
         hld_states[k].state |= as;
      else if ((is & as) != as)
         hld_error("a buffer in state 0x%x is used as 0x%x", (unsigned)is, (unsigned)as);
      hld_states[k].used = hld_core_value + 1;
      return;
   }
   hld_error("no buffer is there");
}

static void WINAPI hld_CopyBufferRegion(ID3D12GraphicsCommandList *l, ID3D12Resource *to, UINT64 at,
      ID3D12Resource *from, UINT64 from_at, UINT64 n)
{
   hld_buffer(to, 0, D3D12_RESOURCE_STATE_COPY_DEST);
   hld_buffer(from, 0, D3D12_RESOURCE_STATE_COPY_SOURCE);
   if (hld_pixels && n == hld_pixels)
      hld_whole++;
   hld_lreal.CopyBufferRegion(l, to, at, from, from_at, n);
}
static void WINAPI hld_SetComputeRootUnorderedAccessView(ID3D12GraphicsCommandList *l, UINT root, D3D12_GPU_VIRTUAL_ADDRESS at)
{
   hld_buffer(NULL, at, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
   hld_lreal.SetComputeRootUnorderedAccessView(l, root, at);
}
static void WINAPI hld_SetComputeRootShaderResourceView(ID3D12GraphicsCommandList *l, UINT root, D3D12_GPU_VIRTUAL_ADDRESS at)
{
   hld_buffer(NULL, at, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
   hld_lreal.SetComputeRootShaderResourceView(l, root, at);
}
static void WINAPI hld_SetGraphicsRootShaderResourceView(ID3D12GraphicsCommandList *l, UINT root, D3D12_GPU_VIRTUAL_ADDRESS at)
{
   hld_buffer(NULL, at, D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE);
   hld_lreal.SetGraphicsRootShaderResourceView(l, root, at);
}
static void WINAPI hld_Dispatch(ID3D12GraphicsCommandList *l, UINT x, UINT y, UINT z)
{
   if (hld_wrote)
      hld_error("no barrier between two dispatches");
   if (!x || x > 65535 || !y || !z)
      hld_error("a dispatch of %u groups", x);
   hld_wrote = true;
   hld_draws++;
   hld_lreal.Dispatch(l, x, y, z);
}
static HRESULT WINAPI hld_CreateComputePipelineState(ID3D12Device *d,
      const D3D12_COMPUTE_PIPELINE_STATE_DESC *desc, REFIID iid, void **to)
{
   hld_bytecode(desc->CS.pShaderBytecode, desc->CS.BytecodeLength);
   return hld_result(hld_real.CreateComputePipelineState(d, desc, iid, to), "CreateComputePipelineState");
}

static HRESULT WINAPI hld_Close(ID3D12GraphicsCommandList *l)
{
   unsigned k;
   for (k = 0; k < hld_states_n; k++)
      if (hld_states[k].at && hld_states[k].state != D3D12_RESOURCE_STATE_GENERIC_READ)
         hld_states[k].state = D3D12_RESOURCE_STATE_COMMON;
   hld_wrote = false;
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
         hld_lheld.IASetVertexBuffers   = hld_IASetVertexBuffers;
         hld_lheld.CopyBufferRegion     = hld_CopyBufferRegion;
         hld_lheld.Dispatch             = hld_Dispatch;
         hld_lheld.SetComputeRootUnorderedAccessView = hld_SetComputeRootUnorderedAccessView;
         hld_lheld.SetComputeRootShaderResourceView  = hld_SetComputeRootShaderResourceView;
         hld_lheld.SetGraphicsRootShaderResourceView = hld_SetGraphicsRootShaderResourceView;
         hld_lheld.SetGraphicsRootDescriptorTable = hld_SetGraphicsRootDescriptorTable;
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

/* A temporal upscaler that wants frames of --upscale's size.
 * HL_UPSCALE_TOGGLE=N: it is off for N frames, on for N, and so on;
 * HL_UPSCALE_RESIZE=N: another size every N frames, of five. */
static const struct retro_hw_upscaler_inputs *hld_up_in;
static unsigned hld_up_calls, hld_up_ask;
static bool hld_up_request(void *h, struct retro_hw_upscaler_request *rq)
{
   const char *t = getenv("HL_UPSCALE_TOGGLE");
   (void)h;
   if (t && atoi(t) > 0 && !(hld_frame / atoi(t) & 1))
      return false;
   t = getenv("HL_UPSCALE_RESIZE");
   hld_up_ask = t && atoi(t) > 0 ? hld_up_w - (unsigned)(hld_frame / atoi(t) % 5) * 32 : hld_up_w;
   rq->render_width     = hld_up_ask;
   rq->render_height    = hld_up_h;
   rq->output_width     = hld_up_w * 2;
   rq->output_height    = hld_up_h * 2;
   rq->min_render_width = rq->min_render_height = 16;
   rq->max_render_width = rq->max_render_height = 8192;
   t = getenv("HL_UPSCALE_BIAS");
   rq->mip_bias = t ? (float)atof(t) : -2.0f;
   return true;
}
static void hld_up_inputs(void *h, const struct retro_hw_upscaler_inputs *in)
{
   (void)h;
   if (!in)
      hld_error("the upscaler was given NULL");
   hld_up_in = in;
}
static struct retro_hw_render_upscaler_interface hld_up = { 1, NULL, hld_up_request, hld_up_inputs };
#define HLD_UPSCALER hld_up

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
   hld_held.CreateComputePipelineState  = hld_CreateComputePipelineState;
   hld_held.CreateRootSignature         = hld_CreateRootSignature;
   hld_held.CreateCommandList           = hld_CreateCommandList;
   hld_held.CreateDescriptorHeap        = hld_CreateDescriptorHeap;
   hld_held.CreateShaderResourceView    = hld_CreateShaderResourceView;
   hld_table((void *)hld_dev->lpVtbl, &hld_held, sizeof(hld_held));
   hld_freal = hld_fheld = *hld_fence->lpVtbl;
   hld_fheld.SetEventOnCompletion = hld_SetEventOnCompletion;
   hld_fheld.GetCompletedValue    = hld_GetCompletedValue;
   hld_qreal = hld_qheld = *hld_queue->lpVtbl;
   hld_qheld.Signal = hld_Signal;
   hld_table((void *)hld_queue->lpVtbl, &hld_qheld, sizeof(hld_qheld));
   if (getenv("HL_BUSY_FENCE"))
      hld_behind = atoi(getenv("HL_BUSY_FENCE"));
   hld_table((void *)hld_fence->lpVtbl, &hld_fheld, sizeof(hld_fheld));
   hld_if.interface_type    = RETRO_HW_RENDER_INTERFACE_D3D12;
   /* (what was agreed on with the core holds for its next device) */
   if (!hld_if.interface_version)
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
   hld_table((void *)hld_queue->lpVtbl, &hld_qreal, sizeof(hld_qreal));
   hld_table((void *)hld_fence->lpVtbl, &hld_freal, sizeof(hld_freal));
   ID3D12GraphicsCommandList_Release(hld_list);
   ID3D12CommandAllocator_Release(hld_alloc);
   ID3D12Fence_Release(hld_fence);
   ID3D12CommandQueue_Release(hld_queue);
   if (ID3D12Device_Release(hld_dev))
      hld_error("the core kept something of the device's");
   printf("d3d12: %u draws, %u instanced, %u shaders, %d errors\n",
         hld_draws, hld_instanced, hld_shaders, hld_errors);
}

/* What is in the first level of a texture, to be freed; NULL where it is not
 * to be had */
static void *hld_read(ID3D12Resource *res, D3D12_RESOURCE_STATES state, D3D12_RESOURCE_DESC *desc, size_t *pitch)
{
   ID3D12Resource *to = NULL;
   D3D12_RESOURCE_DESC bd;
   D3D12_HEAP_PROPERTIES hp;
   D3D12_PLACED_SUBRESOURCE_FOOTPRINT at;
   D3D12_TEXTURE_COPY_LOCATION src, dst;
   D3D12_RESOURCE_BARRIER b;
   ID3D12CommandList *lists[1];
   UINT64 size = 0;
   void *data = NULL, *copy = NULL;

   *desc = ID3D12Resource_GetDesc(res);
   ID3D12Device_GetCopyableFootprints(hld_dev, desc, 0, 1, 0, &at, NULL, NULL, &size);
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
      hld_error("a texture could not be read back");
      return NULL;
   }
   ID3D12CommandAllocator_Reset(hld_alloc);
   ID3D12GraphicsCommandList_Reset(hld_list, hld_alloc, NULL);
   memset(&b, 0, sizeof(b));
   b.Type                   = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
   b.Transition.pResource   = res;
   b.Transition.Subresource = D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES;
   b.Transition.StateBefore = state;
   b.Transition.StateAfter  = D3D12_RESOURCE_STATE_COPY_SOURCE;
   hld_lreal.ResourceBarrier(hld_list, 1, &b);
   memset(&src, 0, sizeof(src));
   memset(&dst, 0, sizeof(dst));
   src.pResource       = res;
   src.Type            = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX;
   dst.pResource       = to;
   dst.Type            = D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT;
   dst.PlacedFootprint = at;
   ID3D12GraphicsCommandList_CopyTextureRegion(hld_list, &dst, 0, 0, 0, &src, NULL);
   b.Transition.StateBefore = D3D12_RESOURCE_STATE_COPY_SOURCE;
   b.Transition.StateAfter  = state;
   hld_lreal.ResourceBarrier(hld_list, 1, &b);
   ID3D12GraphicsCommandList_Close(hld_list);
   lists[0] = (ID3D12CommandList *)hld_list;
   ID3D12CommandQueue_ExecuteCommandLists(hld_queue, 1, lists);
   ID3D12CommandQueue_Signal(hld_queue, hld_fence, ++hld_value);
   hld_wait(hld_fence, hld_value);
   if (SUCCEEDED(ID3D12Resource_Map(to, 0, NULL, &data)))
   {
      copy = malloc((size_t)size);
      if (copy)
         memcpy(copy, data, (size_t)size);
      ID3D12Resource_Unmap(to, 0, NULL);
   }
   ID3D12Resource_Release(to);
   *pitch = at.Footprint.RowPitch;
   return copy;
}

static void hld_in_state(ID3D12Resource *res, D3D12_RESOURCE_STATES state, const char *what)
{
   unsigned k;
   for (k = 0; k < hld_states_n; k++)
      if (hld_states[k].res == res && hld_states[k].state != state)
         hld_error("%s is handed over in state 0x%x and not 0x%x", what,
               (unsigned)hld_states[k].state, (unsigned)state);
}

static float hld_half(unsigned v)
{
   const float sign = v & 0x8000 ? -1.0f : 1.0f;
   int exp          = (int)(v >> 10 & 31);
   float f          = (float)(v & 1023) / 1024.0f;
   if (!exp)
      exp = 1;
   else
      f += 1.0f;
   for (; exp > 15; exp--)
      f *= 2.0f;
   for (; exp < 15; exp++)
      f *= 0.5f;
   return sign * f;
}

/* The upscaler has its inputs when the frame comes: what is not as
 * libretro.h has it is an error.  The vectors of a frame that is wanted are
 * written beside its picture, in pixels, two floats each.  And those of the
 * frame before are read again, as by a video thread that is a frame late. */
static void hld_upscale(void)
{
   static ID3D12Resource *late;
   static D3D12_RESOURCE_STATES late_state;
   const struct retro_hw_upscaler_inputs *in = hld_up_in;
   ID3D12Resource *mv, *depth, *mask;
   D3D12_RESOURCE_DESC desc;
   size_t pitch, n;
   unsigned x, y;
   char name[600];
   void *data;
   FILE *f;

   hld_up_in = NULL;
   if (late)
   {
      free(hld_read(late, late_state, &desc, &pitch));
      late = NULL;
   }
   if (!in)
      return;
   hld_up_calls++;
   mv    = (ID3D12Resource *)(size_t)in->motion_vectors.image;
   depth = (ID3D12Resource *)(size_t)in->depth.image;
   mask  = (ID3D12Resource *)(size_t)in->transparency_mask.image;
   if (     !mv || !depth || !mask || in->jitter_x < -0.5f || in->jitter_x > 0.5f
         || in->jitter_y < -0.5f || in->jitter_y > 0.5f
         || in->motion_vectors.width != hld_up_ask || in->motion_vectors.height != hld_up_h
         || in->depth.width != hld_up_ask || in->depth.height != hld_up_h
         || in->transparency_mask.width != hld_up_ask || in->transparency_mask.height != hld_up_h)
   {
      hld_error("the upscaler would refuse what it is given");
      return;
   }
   if (getenv("HL_SHOW_JITTER"))
      printf("upscaler jitter %d %.4f %.4f\n", hld_frame, in->jitter_x, in->jitter_y);
   hld_in_state(mv, (D3D12_RESOURCE_STATES)in->motion_vectors.state, "the motion vectors");
   hld_in_state(depth, (D3D12_RESOURCE_STATES)in->depth.state, "the depth");
   hld_in_state(mask, (D3D12_RESOURCE_STATES)in->transparency_mask.state, "the mask");
   /* HL_SHOW_MASK=1: a byte a pixel, beside the picture */
   if (getenv("HL_SHOW_MASK") && hld_wanted())
   {
      data = hld_read(mask, (D3D12_RESOURCE_STATES)in->transparency_mask.state, &desc, &pitch);
      sprintf(name, "%.500s_%05d.mask", hld_out, hld_frame);
      f = data ? fopen(name, "wb") : NULL;
      for (y = 0; f && y < hld_up_h; y++)
      {
         n = fwrite((const char *)data + y * pitch, 1, hld_up_ask, f);
         (void)n;
      }
      if (f)
         fclose(f);
      free(data);
   }
   late       = mv;
   late_state = (D3D12_RESOURCE_STATES)in->motion_vectors.state;
   if (!getenv("HL_SHOW_MOTION_RAW") || !hld_wanted())
      return;
   data = hld_read(mv, late_state, &desc, &pitch);
   sprintf(name, "%.500s_%05d.mv", hld_out, hld_frame);
   f = data ? fopen(name, "wb") : NULL;
   if (f)
   {
      for (y = 0; y < hld_up_h; y++)
         for (x = 0; x < hld_up_ask * 2; x++)
         {
            const unsigned char *p = (const unsigned char *)data + y * pitch + x * 2;
            const float v = hld_half(p[0] | (unsigned)p[1] << 8) * (x & 1 ? in->mv_scale_y : in->mv_scale_x);
            n = fwrite(&v, 4, 1, f);
            (void)n;
         }
      fclose(f);
   }
   free(data);
}

static void hld_frame_shown(unsigned w, unsigned h)
{
   D3D12_RESOURCE_DESC desc;
   size_t pitch;
   void *data;

   hld_sync = (hld_sync + 1) % HLD_SYNCS;
   if (!hld_shown)
   {
      hld_error("a frame, and no texture for it");
      return;
   }
   hld_in_state(hld_shown, HLD_STATE, "the frame");
   ID3D12CommandQueue_Signal(hld_queue, hld_fence, ++hld_value);
   hld_wait(hld_fence, hld_value);
   if (hld_shown_fence && hld_freal.GetCompletedValue(hld_shown_fence) < hld_shown_value)
      hld_error("the fence of the frame says it is not done, and it is");
   if (hld_up_w)
      hld_upscale();
   if (!hld_looked_at())
      return;
   data = hld_read(hld_shown, HLD_STATE, &desc, &pitch);
   if (desc.Width != w || desc.Height != h)
      hld_error("a texture of %ux%u for a frame of %ux%u", (unsigned)desc.Width, desc.Height, w, h);
   if (data)
      hld_picture(data, (unsigned)desc.Width, desc.Height, pitch, desc.Format == DXGI_FORMAT_R8G8B8A8_UNORM);
   free(data);
}

#include "headless_win.h"
