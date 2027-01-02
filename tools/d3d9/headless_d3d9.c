/*
 * headless_d3d9.c: a small Direct3D 9 frontend, for the Windows core under
 * Wine (or on Windows).  It is tools/headless.c for what that cannot be,
 * and takes those of its arguments that a renderer's checks need:
 *
 *   headless_d3d9.exe tyrquake_libretro.dll id1/pak0.pak [--frames N]
 *      [--dump a,b,c] [--every N] [--near N] [--out PREFIX] [--save DIR]
 *      [--sys DIR] [--opt key=value]... [--hold ID:FROM:TO]...
 *      [--expect BACKEND] [--hashes FILE] [--quiet]
 *      [--before N:FILE]... [--before-opt key=value]
 *
 * HL_D3D9_SM2=1 makes the device one of shader model 2 and holds the core
 * to it: its capabilities say 2.0, 16-bit indices, no UBYTE4N, and sizes of
 * a power of two where a texture repeats or has levels; what such a device
 * would refuse is an error: a shader of model 3 or longer than 64
 * arithmetic and 32 texture instructions, 32-bit indices, UBYTE4N,
 * instances, or an odd size that repeats.  HL_D3D9_SM2=mixed leaves the
 * vertex shaders 3.0, as where the CPU does the vertices.
 *
 * Whatever the device, a draw with shaders of two models is an error, and
 * so is asking the interface for its compiler: it has none here.  The exit
 * code is headless.c's: 3 for an error, 4 where --expect was not seen, 6
 * with no picture.
 */
#define COBJMACROS
#include <windows.h>
#include <d3d9.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdarg.h>
#include "libretro.h"
#include "libretro_d3d9.h"

#define HLD_SYNCS 3
#define HLD_MAX   256

static struct
{
   void (*init)(void);
   void (*deinit)(void);
   void (*run)(void);
   bool (*load_game)(const struct retro_game_info *);
   void (*unload_game)(void);
   void (*set_environment)(retro_environment_t);
   void (*set_video_refresh)(retro_video_refresh_t);
   void (*set_audio_sample)(retro_audio_sample_t);
   void (*set_audio_sample_batch)(retro_audio_sample_batch_t);
   void (*set_input_poll)(retro_input_poll_t);
   void (*set_input_state)(retro_input_state_t);
} hld_core;

static const char *hld_key[HLD_MAX], *hld_val[HLD_MAX];
static int hld_opts;
static const char *hld_sys = ".", *hld_save = ".", *hld_out = "frame", *hld_expect;
static int hld_dump[HLD_MAX], hld_dumps, hld_every, hld_near = -1;
static int hld_hold[HLD_MAX][3], hld_holds;
static int hld_quiet, hld_seen, hld_frame, hld_frames = 60, hld_errors;
static unsigned hld_pictures, hld_lit, hld_pixels, hld_draws, hld_instanced;
static unsigned hld_most_alu;
static FILE *hld_hashes;      /* a line for each frame drawn */
static struct retro_hw_render_callback hld_hw;
static int hld_hw_active;

static void hld_error(const char *fmt, ...)
{
   va_list ap;
   if (hld_errors++ >= 8)
      return;
   va_start(ap, fmt);
   fprintf(stderr, "d3d9: ");
   vfprintf(stderr, fmt, ap);
   fprintf(stderr, "\n");
   va_end(ap);
}

/* --- the device -------------------------------------------------------- */

static IDirect3D9 *hld_d3d;
static IDirect3DDevice9 *hld_dev;
static IDirect3DDevice9Vtbl hld_real, hld_held;
static IDirect3DTexture9 *hld_shown;
static struct retro_hw_render_interface_d3d9 hld_if;
static const char *hld_sm2;
static int hld_lock, hld_vs_model, hld_ps_model;
static unsigned hld_sync;
static struct { const void *shader; int model; } hld_made[1024];  /* (--before: those of several games) */
static unsigned hld_made_n;

/* Arithmetic and texture instructions, as shader model 2 counts them */
static void hld_count(const DWORD *code, unsigned *alu, unsigned *tex)
{
   const DWORD *at;
   *alu = *tex = 0;
   for (at = code + 1; (*at & 0xffffu) != D3DSIO_END; at++)
   {
      DWORD op = *at & D3DSI_OPCODE_MASK;
      if (op == D3DSIO_COMMENT)
      {
         at += (*at & D3DSI_COMMENTSIZE_MASK) >> D3DSI_COMMENTSIZE_SHIFT;
         continue;
      }
      switch (op)
      {
         case D3DSIO_TEX:
            ++*tex;
            break;
         case D3DSIO_DCL: case D3DSIO_DEF: case D3DSIO_NOP:
            break;
         case D3DSIO_LRP: case D3DSIO_DP2ADD: case D3DSIO_CRS:
            *alu += 2;
            break;
         case D3DSIO_POW: case D3DSIO_NRM: case D3DSIO_M3x3:
            *alu += 3;
            break;
         case D3DSIO_SINCOS:
            *alu += 8;
            break;
         default:
            ++*alu;
      }
      at += (*at & D3DSI_INSTLENGTH_MASK) >> D3DSI_INSTLENGTH_SHIFT;
   }
}

static void hld_shader(const DWORD *code, const void *shader, int pixel)
{
   unsigned alu, tex;
   int model = (int)(*code >> 8 & 0xff);
   hld_count(code, &alu, &tex);
   if (hld_sm2 && (model > 2 || (pixel && (alu > 64 || tex > 32))))
      hld_error("a %s shader of model %d with %u + %u instructions on a shader model 2 device",
            pixel ? "pixel" : "vertex", model, alu, tex);
   if (pixel && alu > hld_most_alu)
      hld_most_alu = alu;
   if (hld_made_n < sizeof(hld_made) / sizeof(hld_made[0]))
   {
      hld_made[hld_made_n].shader  = shader;
      hld_made[hld_made_n++].model = model;
   }
}

static int hld_model(const void *shader)
{
   unsigned i = hld_made_n;
   while (i--)
      if (hld_made[i].shader == shader)
         return hld_made[i].model;
   return 0;
}

static HRESULT WINAPI hld_caps(IDirect3DDevice9 *d, D3DCAPS9 *caps)
{
   HRESULT hr = hld_real.GetDeviceCaps(d, caps);
   if (hld_sm2)
   {
      if (strcmp(hld_sm2, "mixed"))
         caps->VertexShaderVersion = D3DVS_VERSION(2, 0);
      caps->PixelShaderVersion   = D3DPS_VERSION(2, 0);
      caps->MaxVertexShaderConst = 256;
      caps->DeclTypes           &= ~(DWORD)D3DDTCAPS_UBYTE4N;
      caps->MaxVertexIndex       = 0xffff;
      caps->MaxPrimitiveCount    = 0xffff;
      caps->TextureCaps         |= D3DPTEXTURECAPS_POW2 | D3DPTEXTURECAPS_NONPOW2CONDITIONAL;
   }
   return hr;
}

static HRESULT WINAPI hld_create_vs(IDirect3DDevice9 *d, const DWORD *code, IDirect3DVertexShader9 **to)
{
   HRESULT hr = hld_real.CreateVertexShader(d, code, to);
   if (SUCCEEDED(hr))
      hld_shader(code, *to, 0);
   else
      hld_error("a vertex shader was refused (0x%lx)", (unsigned long)hr);
   return hr;
}

static HRESULT WINAPI hld_create_ps(IDirect3DDevice9 *d, const DWORD *code, IDirect3DPixelShader9 **to)
{
   HRESULT hr = hld_real.CreatePixelShader(d, code, to);
   if (SUCCEEDED(hr))
      hld_shader(code, *to, 1);
   else
      hld_error("a pixel shader was refused (0x%lx)", (unsigned long)hr);
   return hr;
}

static HRESULT WINAPI hld_set_vs(IDirect3DDevice9 *d, IDirect3DVertexShader9 *s)
{
   hld_vs_model = hld_model(s);
   return hld_real.SetVertexShader(d, s);
}

static HRESULT WINAPI hld_set_ps(IDirect3DDevice9 *d, IDirect3DPixelShader9 *s)
{
   hld_ps_model = hld_model(s);
   return hld_real.SetPixelShader(d, s);
}

static HRESULT WINAPI hld_create_decl(IDirect3DDevice9 *d, const D3DVERTEXELEMENT9 *e,
      IDirect3DVertexDeclaration9 **to)
{
   const D3DVERTEXELEMENT9 *at;
   for (at = e; hld_sm2 && at->Stream != 0xff; at++)
      if (at->Type > D3DDECLTYPE_SHORT4)
         hld_error("vertex format %u, which a shader model 2 device may lack", at->Type);
   return hld_real.CreateVertexDeclaration(d, e, to);
}

static HRESULT WINAPI hld_create_ib(IDirect3DDevice9 *d, UINT size, DWORD usage, D3DFORMAT fmt,
      D3DPOOL pool, IDirect3DIndexBuffer9 **to, HANDLE *share)
{
   if (hld_sm2 && fmt == D3DFMT_INDEX32)
      hld_error("32-bit indices on a device without");
   return hld_real.CreateIndexBuffer(d, size, usage, fmt, pool, to, share);
}

static HRESULT WINAPI hld_freq(IDirect3DDevice9 *d, UINT stream, UINT freq)
{
   if (freq & D3DSTREAMSOURCE_INSTANCEDATA)
   {
      hld_instanced++;
      if (hld_sm2)
         hld_error("instances on a shader model 2 device");
   }
   return hld_real.SetStreamSourceFreq(d, stream, freq);
}

static HRESULT WINAPI hld_draw(IDirect3DDevice9 *d, D3DPRIMITIVETYPE type, INT base, UINT lowest,
      UINT nv, UINT first, UINT n)
{
   DWORD stage;
   HRESULT hr;
   hld_draws++;
   if (!hld_vs_model || hld_vs_model != hld_ps_model)
      hld_error("a draw with shaders of models %d and %d", hld_vs_model, hld_ps_model);
   if (hld_sm2 && (lowest + nv > 0xffff || n > 0xffff))
      hld_error("a draw of %u vertices and %u triangles", nv, n);
   for (stage = 0; hld_sm2 && stage < 2; stage++)
   {
      IDirect3DBaseTexture9 *t = NULL;
      D3DSURFACE_DESC sd;
      DWORD u = 0, v = 0;
      if (FAILED(IDirect3DDevice9_GetTexture(d, stage, &t)) || !t)
         continue;
      IDirect3DDevice9_GetSamplerState(d, stage, D3DSAMP_ADDRESSU, &u);
      IDirect3DDevice9_GetSamplerState(d, stage, D3DSAMP_ADDRESSV, &v);
      IDirect3DTexture9_GetLevelDesc((IDirect3DTexture9 *)t, 0, &sd);
      if (     (u != D3DTADDRESS_CLAMP || v != D3DTADDRESS_CLAMP || IDirect3DBaseTexture9_GetLevelCount(t) > 1)
            && ((sd.Width & (sd.Width - 1)) || (sd.Height & (sd.Height - 1))))
         hld_error("a texture of %ux%u repeats or has levels", sd.Width, sd.Height);
      IDirect3DBaseTexture9_Release(t);
   }
   hr = hld_real.DrawIndexedPrimitive(d, type, base, lowest, nv, first, n);
   if (FAILED(hr))
      hld_error("a draw failed (0x%lx)", (unsigned long)hr);
   return hr;
}

static bool hld_lock_context(void *h) { (void)h; hld_lock++; return true; }
static void hld_unlock_context(void *h)
{
   (void)h;
   if (--hld_lock < 0)
      hld_error("the context was let go of more often than taken");
}
static void hld_set_texture(void *h, IDirect3DTexture9 *t)
{
   (void)h;
   if (!hld_lock)
      hld_error("a texture handed over without the context");
   hld_shown = t;
}
static unsigned hld_sync_index(void *h) { (void)h; return hld_sync; }
static unsigned hld_sync_mask(void *h) { (void)h; return (1u << HLD_SYNCS) - 1u; }
static void hld_sync_wait(void *h) { (void)h; }

static int hld_start(void)
{
   D3DPRESENT_PARAMETERS pp;
   HWND window = CreateWindowA("STATIC", "headless_d3d9", WS_OVERLAPPEDWINDOW, 0, 0, 320, 240,
         NULL, NULL, NULL, NULL);
   HRESULT hr;
   hld_d3d = Direct3DCreate9(D3D_SDK_VERSION);
   if (!hld_d3d)
      return 0;
   memset(&pp, 0, sizeof(pp));
   pp.Windowed         = TRUE;
   pp.SwapEffect       = D3DSWAPEFFECT_DISCARD;
   pp.hDeviceWindow    = window;
   pp.BackBufferWidth  = 320;
   pp.BackBufferHeight = 240;
   pp.BackBufferFormat = D3DFMT_X8R8G8B8;
   hr = IDirect3D9_CreateDevice(hld_d3d, D3DADAPTER_DEFAULT, D3DDEVTYPE_HAL, window,
         D3DCREATE_HARDWARE_VERTEXPROCESSING | D3DCREATE_MULTITHREADED | D3DCREATE_FPU_PRESERVE,
         &pp, &hld_dev);
   if (FAILED(hr))
   {
      fprintf(stderr, "no Direct3D 9 device (0x%lx)\n", (unsigned long)hr);
      return 0;
   }
   hld_sm2  = getenv("HL_D3D9_SM2");
   hld_real = hld_held = *hld_dev->lpVtbl;
   hld_held.GetDeviceCaps           = hld_caps;
   hld_held.CreateVertexShader      = hld_create_vs;
   hld_held.CreatePixelShader       = hld_create_ps;
   hld_held.SetVertexShader         = hld_set_vs;
   hld_held.SetPixelShader          = hld_set_ps;
   hld_held.CreateVertexDeclaration = hld_create_decl;
   hld_held.CreateIndexBuffer       = hld_create_ib;
   hld_held.SetStreamSourceFreq     = hld_freq;
   hld_held.DrawIndexedPrimitive    = hld_draw;
   hld_dev->lpVtbl = &hld_held;
   hld_if.interface_type      = RETRO_HW_RENDER_INTERFACE_D3D9;
   hld_if.interface_version   = RETRO_HW_RENDER_INTERFACE_D3D9_VERSION;
   hld_if.device              = hld_dev;
   hld_if.lock_context        = hld_lock_context;
   hld_if.unlock_context      = hld_unlock_context;
   hld_if.set_texture         = hld_set_texture;
   hld_if.get_sync_index      = hld_sync_index;
   hld_if.get_sync_index_mask = hld_sync_mask;
   hld_if.wait_sync_index     = hld_sync_wait;
   return 1;
}

static void hld_stop(void)
{
   if (FAILED(IDirect3DDevice9_TestCooperativeLevel(hld_dev)))
      hld_error("the device was lost");
   hld_dev->lpVtbl = &hld_real;
   if (IDirect3DDevice9_Release(hld_dev))
      hld_error("the core kept something of the device's");
   printf("d3d9: %u draws, %u instanced, %u arithmetic instructions in a pixel shader at most, %d errors\n",
         hld_draws, hld_instanced, hld_most_alu, hld_errors);
   IDirect3D9_Release(hld_d3d);
}

/* --- the frontend ------------------------------------------------------ */

static void hld_run(void) { hld_core.run(); }
#include "../d3d11/headless_before.h"

static void hld_log(enum retro_log_level level, const char *fmt, ...)
{
   char line[1024];
   va_list ap;
   va_start(ap, fmt);
   vsnprintf(line, sizeof(line), fmt, ap);
   va_end(ap);
   if (hld_expect && !strncmp(line, "rhi: ", 5))
   {
      size_t n = strlen(hld_expect);
      if (!strncmp(line + 5, hld_expect, n) && !strncmp(line + 5 + n, " backend active", 15))
         hld_seen = 1;
   }
   if (!hld_quiet || level >= RETRO_LOG_WARN || strstr(line, "hw-d3d9"))
      fputs(line, stderr);
}

static int hld_wanted(void)
{
   int i;
   for (i = 0; i < hld_dumps; i++)
      if (hld_dump[i] == hld_frame)
         return 1;
   return hld_every > 0 && !(hld_frame % hld_every);
}
/* and the last one, if only to see that there is a picture */
static int hld_last_too(void) { return hld_wanted() || hld_frame == hld_frames - 1; }
static int hld_looked_at(void) { return !hld_before_playing && (hld_hashes != NULL || hld_last_too()); }

/* --near: only what leads to a frame that is looked at is drawn */
static int hld_leads(void)
{
   int i;
   if (hld_near < 0 || hld_last_too())
      return 1;
   for (i = 0; i < hld_dumps; i++)
      if (hld_dump[i] >= hld_frame && hld_dump[i] - hld_near <= hld_frame)
         return 1;
   return 0;
}

static void hld_picture(const void *data, unsigned w, unsigned h, size_t pitch)
{
   char name[600];
   unsigned x, y;
   unsigned char *rgb;
   FILE *f;
   rgb = (unsigned char *)malloc((size_t)w * h * 3);
   if (!rgb)
      return;
   hld_lit    = 0;
   hld_pixels = w * h;
   for (y = 0; y < h; y++)
   {
      const DWORD *s = (const DWORD *)(const void *)((const char *)data + (size_t)y * pitch);
      unsigned char *o = rgb + (size_t)y * w * 3;
      for (x = 0; x < w; x++, o += 3)
      {
         o[0] = (unsigned char)(s[x] >> 16);
         o[1] = (unsigned char)(s[x] >> 8);
         o[2] = (unsigned char)s[x];
         hld_lit += o[0] + o[1] + o[2] > 24;
      }
   }
   hld_pictures++;
   if (hld_hashes && hld_leads())
   {
      uint32_t hash = 2166136261u;
      size_t i;
      for (i = 0; i < (size_t)w * h * 3; i++)
         hash = (hash ^ rgb[i]) * 16777619u;
      fprintf(hld_hashes, "%d %08lx\n", hld_frame, (unsigned long)hash);
   }
   sprintf(name, "%.500s_%05d.ppm", hld_out, hld_frame);
   f = hld_wanted() ? fopen(name, "wb") : NULL;
   if (f)
   {
      fprintf(f, "P6\n%u %u\n255\n", w, h);
      fwrite(rgb, 3, (size_t)w * h, f);
      fclose(f);
   }
   else if (hld_wanted())
      hld_error("%s cannot be written", name);
   free(rgb);
}

static void hld_video(const void *data, unsigned w, unsigned h, size_t pitch)
{
   if (hld_lock)
      hld_error("the video callback with the context held");
   if (!data)
      return;
   if (data != RETRO_HW_FRAME_BUFFER_VALID)
   {
      if (hld_looked_at())
         hld_picture(data, w, h, pitch);
      return;
   }
   hld_sync = (hld_sync + 1) % HLD_SYNCS;
   if (hld_looked_at() && hld_shown)
   {
      IDirect3DSurface9 *from = NULL, *to = NULL;
      D3DSURFACE_DESC sd;
      D3DLOCKED_RECT lr;
      IDirect3DTexture9_GetSurfaceLevel(hld_shown, 0, &from);
      IDirect3DSurface9_GetDesc(from, &sd);
      if (     sd.Width == w && sd.Height == h
            && SUCCEEDED(IDirect3DDevice9_CreateOffscreenPlainSurface(hld_dev, w, h, sd.Format,
                  D3DPOOL_SYSTEMMEM, &to, NULL))
            && SUCCEEDED(IDirect3DDevice9_GetRenderTargetData(hld_dev, from, to))
            && SUCCEEDED(IDirect3DSurface9_LockRect(to, &lr, NULL, D3DLOCK_READONLY)))
      {
         hld_picture(lr.pBits, w, h, (size_t)lr.Pitch);
         IDirect3DSurface9_UnlockRect(to);
      }
      else
         hld_error("the frame could not be read back");
      if (to)
         IDirect3DSurface9_Release(to);
      IDirect3DSurface9_Release(from);
   }
}

static void hld_sample(int16_t l, int16_t r) { (void)l; (void)r; }
static size_t hld_batch(const int16_t *d, size_t n) { (void)d; return n; }
static void hld_poll(void) { }
static int16_t hld_state(unsigned port, unsigned device, unsigned at, unsigned id)
{
   int i;
   (void)at;
   for (i = 0; !port && device == RETRO_DEVICE_JOYPAD && i < hld_holds; i++)
      if (hld_hold[i][0] == (int)id && hld_frame >= hld_hold[i][1] && hld_frame < hld_hold[i][2])
         return 1;
   return 0;
}

static bool hld_env(unsigned cmd, void *data)
{
   int i;
   switch (cmd)
   {
      case RETRO_ENVIRONMENT_GET_LOG_INTERFACE:
         ((struct retro_log_callback *)data)->log = hld_log;
         return true;
      case RETRO_ENVIRONMENT_SET_PIXEL_FORMAT:
         return *(const enum retro_pixel_format *)data == RETRO_PIXEL_FORMAT_XRGB8888;
      case RETRO_ENVIRONMENT_GET_SYSTEM_DIRECTORY:
         *(const char **)data = hld_sys;
         return true;
      case RETRO_ENVIRONMENT_GET_SAVE_DIRECTORY:
         *(const char **)data = hld_save_now();
         return true;
      case RETRO_ENVIRONMENT_GET_VARIABLE:
      {
         struct retro_variable *v = (struct retro_variable *)data;
         v->value = NULL;
         for (i = 0; i < hld_opts; i++)
            if (!strcmp(hld_key[i], v->key))
               v->value = hld_val[i];
         if (hld_before_value(v->key))
            v->value = hld_before_value(v->key);
         return v->value != NULL;
      }
      case RETRO_ENVIRONMENT_GET_VARIABLE_UPDATE:
         *(bool *)data = false;
         return true;
      case RETRO_ENVIRONMENT_GET_PREFERRED_HW_RENDER:
         *(unsigned *)data = RETRO_HW_CONTEXT_D3D9;
         return true;
      case RETRO_ENVIRONMENT_SET_HW_RENDER:
         if (((struct retro_hw_render_callback *)data)->context_type != RETRO_HW_CONTEXT_D3D9)
            return false;
         hld_hw        = *(struct retro_hw_render_callback *)data;
         hld_hw_active = 1;
         return true;
      case RETRO_ENVIRONMENT_GET_HW_RENDER_INTERFACE:
         if (!hld_hw_active)
            return false;
         *(const void **)data = &hld_if;
         return true;
      case RETRO_ENVIRONMENT_GET_AUDIO_VIDEO_ENABLE:
         *(int *)data = hld_leads() ? 3 : 2;
         return true;
      case RETRO_ENVIRONMENT_GET_CAN_DUPE:
         *(bool *)data = true;
         return true;
      default:
         return false;
   }
}

#define HLD_SYM(n) do { *(FARPROC *)(void *)&hld_core.n = GetProcAddress(dll, "retro_" #n); \
   if (!hld_core.n) { fprintf(stderr, "missing retro_" #n "\n"); return 1; } } while (0)

int main(int argc, char **argv)
{
   const char *core = NULL, *content = NULL;
   HMODULE dll;
   FILE *ended;
   int i;

   for (i = 1; i < argc; i++)
   {
      const char *a = argv[i], *b = i + 1 < argc ? argv[i + 1] : NULL;
      if (!strcmp(a, "--quiet"))
         hld_quiet = 1;
      else if (!strcmp(a, "--d3d9"))
         ;
      else if (a[0] == '-' && !b)
      {
         fprintf(stderr, "%s wants a value\n", a);
         return 2;
      }
      else if (a[0] == '-')
      {
         i++;
         if      (!strcmp(a, "--frames")) hld_frames = atoi(b);
         else if (!strcmp(a, "--every"))  hld_every  = atoi(b);
         else if (!strcmp(a, "--near"))   hld_near   = atoi(b);
         else if (!strcmp(a, "--out"))    hld_out    = b;
         else if (!strcmp(a, "--save"))   hld_save   = b;
         else if (!strcmp(a, "--sys"))    hld_sys    = b;
         else if (!strcmp(a, "--expect")) hld_expect = b;
         else if (!strcmp(a, "--hashes")) hld_hashes = fopen(b, "w");
         else if (hld_before_arg(a, b))
            ;
         else if (!strcmp(a, "--dump"))
         {
            char *s = argv[i];
            while (*s && hld_dumps < HLD_MAX)
            {
               hld_dump[hld_dumps++] = (int)strtol(s, &s, 10);
               if (*s == ',')
                  s++;
            }
         }
         else if (!strcmp(a, "--opt") && strchr(b, '=') && hld_opts < HLD_MAX)
         {
            char *eq = strchr(argv[i], '=');
            *eq = 0;
            hld_key[hld_opts]   = b;
            hld_val[hld_opts++] = eq + 1;
         }
         else if (!strcmp(a, "--hold") && hld_holds < HLD_MAX
               && sscanf(b, "%d:%d:%d", &hld_hold[hld_holds][0], &hld_hold[hld_holds][1],
                  &hld_hold[hld_holds][2]) == 3)
            hld_holds++;
         else
         {
            fprintf(stderr, "%s %s is not known here\n", a, b);
            return 2;
         }
      }
      else if (!core)
         core = a;
      else
         content = a;
   }
   if (!core || !content)
   {
      fprintf(stderr, "usage: headless_d3d9 core.dll content [--frames N] [--dump a,b] [--out prefix] [--opt k=v]\n");
      return 2;
   }
   dll = LoadLibraryA(core);
   if (!dll)
   {
      fprintf(stderr, "%s does not load (%lu)\n", core, (unsigned long)GetLastError());
      return 1;
   }
   HLD_SYM(init); HLD_SYM(deinit); HLD_SYM(run); HLD_SYM(load_game); HLD_SYM(unload_game);
   HLD_SYM(set_environment); HLD_SYM(set_video_refresh); HLD_SYM(set_audio_sample);
   HLD_SYM(set_audio_sample_batch); HLD_SYM(set_input_poll); HLD_SYM(set_input_state);
   if (!hld_start())
      return 1;
   hld_core.set_environment(hld_env);
   hld_core.set_video_refresh(hld_video);
   hld_core.set_audio_sample(hld_sample);
   hld_core.set_audio_sample_batch(hld_batch);
   hld_core.set_input_poll(hld_poll);
   hld_core.set_input_state(hld_state);
   hld_play_before();
   if (!hld_load(content))
   {
      fprintf(stderr, "load_game failed\n");
      return 1;
   }
   for (hld_frame = 0; hld_frame < hld_frames; hld_frame++)
   {
      if (!hld_still_there())
         return 1;
      hld_run();
   }
   if (hld_hashes)
      fclose(hld_hashes);
   hld_unload();
   hld_stop();
   if (hld_errors)
      return 3;
   if (hld_expect && !hld_seen)
   {
      fprintf(stderr, "expected the %s backend, it did not come up\n", hld_expect);
      return 4;
   }
   if (!hld_pictures || hld_lit < hld_pixels / 8)
   {
      fprintf(stderr, "no picture: %u frames read, %u of %u pixels lit in the last\n",
            hld_pictures, hld_lit, hld_pixels);
      return 6;
   }
   /* (tools/wine_run.sh: 0 alone does not say so) */
   if (getenv("HL_ENDED") && (ended = fopen(getenv("HL_ENDED"), "w")))
   {
      fputs("ended\n", ended);
      fclose(ended);
   }
   return 0;
}
