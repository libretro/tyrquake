/*
 * headless_win.h: what headless_d3d11.c and headless_d3d12.c share, which is
 * all of a small libretro frontend for Windows but its device.  Before it
 * comes HLD_NAME, HLD_CONTEXT and HLD_NEGOTIATION; the device has hld_if,
 * hld_start, hld_stop and hld_frame_shown.  Included twice: with HLD_BEFORE
 * for what the device uses, and without, after it.
 */
#ifdef HLD_BEFORE
#undef HLD_BEFORE
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdarg.h>
#include "libretro.h"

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
static unsigned hld_whole;            /* pictures that the CPU drew */
static FILE *hld_hashes;      /* a line for each frame drawn */
static struct retro_hw_render_callback hld_hw;
static int hld_hw_active;
static const char *hld_v1;    /* the first version of the interface is asked for */
static unsigned hld_shaders;
static int hld_running;       /* in retro_run */
static unsigned hld_up_w, hld_up_h;   /* --upscale: what a temporal upscaler asks for */
static int hld_lock;          /* how often the core has the context */

static void hld_error(const char *fmt, ...)
{
   va_list ap;
   if (hld_errors++ >= 8)
      return;
   va_start(ap, fmt);
   fprintf(stderr, HLD_NAME ": ");
   vfprintf(stderr, fmt, ap);
   fprintf(stderr, "\n");
   va_end(ap);
}

/* The checksum of a container of bytecode: MD5 but for how it ends */
static void hld_md5(uint32_t *h, const unsigned char *p)
{
   static const unsigned char turn[16] = { 7, 12, 17, 22, 5, 9, 14, 20, 4, 11, 16, 23, 6, 10, 15, 21 };
   static const uint32_t add[64] = {
      0xd76aa478u, 0xe8c7b756u, 0x242070dbu, 0xc1bdceeeu, 0xf57c0fafu, 0x4787c62au,
      0xa8304613u, 0xfd469501u, 0x698098d8u, 0x8b44f7afu, 0xffff5bb1u, 0x895cd7beu,
      0x6b901122u, 0xfd987193u, 0xa679438eu, 0x49b40821u, 0xf61e2562u, 0xc040b340u,
      0x265e5a51u, 0xe9b6c7aau, 0xd62f105du, 0x02441453u, 0xd8a1e681u, 0xe7d3fbc8u,
      0x21e1cde6u, 0xc33707d6u, 0xf4d50d87u, 0x455a14edu, 0xa9e3e905u, 0xfcefa3f8u,
      0x676f02d9u, 0x8d2a4c8au, 0xfffa3942u, 0x8771f681u, 0x6d9d6122u, 0xfde5380cu,
      0xa4beea44u, 0x4bdecfa9u, 0xf6bb4b60u, 0xbebfbc70u, 0x289b7ec6u, 0xeaa127fau,
      0xd4ef3085u, 0x04881d05u, 0xd9d4d039u, 0xe6db99e5u, 0x1fa27cf8u, 0xc4ac5665u,
      0xf4292244u, 0x432aff97u, 0xab9423a7u, 0xfc93a039u, 0x655b59c3u, 0x8f0ccc92u,
      0xffeff47du, 0x85845dd1u, 0x6fa87e4fu, 0xfe2ce6e0u, 0xa3014314u, 0x4e0811a1u,
      0xf7537e82u, 0xbd3af235u, 0x2ad7d2bbu, 0xeb86d391u
   };
   uint32_t a = h[0], b = h[1], c = h[2], d = h[3], m[16], f, t;
   int i, g;
   memcpy(m, p, sizeof(m));
   for (i = 0; i < 64; i++)
   {
      switch (i >> 4)
      {
         case 0:  f = (b & c) | (~b & d); g = i; break;
         case 1:  f = (d & b) | (~d & c); g = (5 * i + 1) & 15; break;
         case 2:  f = b ^ c ^ d;          g = (3 * i + 5) & 15; break;
         default: f = c ^ (b | ~d);       g = (7 * i) & 15; break;
      }
      t = d;
      d = c;
      c = b;
      f += a + add[i] + m[g];
      a = t;
      g = turn[(i >> 4) * 4 + (i & 3)];
      b += f << g | f >> (32 - g);
   }
   h[0] += a;
   h[1] += b;
   h[2] += c;
   h[3] += d;
}

static void hld_bytecode(const void *code, SIZE_T size)
{
   uint32_t h[4], bits, after;
   const unsigned char *p = (const unsigned char *)code + 20;
   unsigned char last[128];
   SIZE_T n, left;
   hld_shaders++;
   if (size < 32 || memcmp(code, "DXBC", 4))
   {
      hld_error("this is no container of bytecode");
      return;
   }
   h[0] = 0x67452301u;
   h[1] = 0xefcdab89u;
   h[2] = 0x98badcfeu;
   h[3] = 0x10325476u;
   n     = size - 20;
   bits  = (uint32_t)n * 8;
   after = bits >> 2 | 1;
   for (left = n; left >= 64; left -= 64, p += 64)
      hld_md5(h, p);
   memset(last, 0, sizeof(last));
   if (left >= 56)
   {
      memcpy(last, p, left);
      last[left] = 0x80;
      memcpy(last + 64, &bits, 4);
      memcpy(last + 124, &after, 4);
      hld_md5(h, last);
      hld_md5(h, last + 64);
   }
   else
   {
      memcpy(last, &bits, 4);
      memcpy(last + 4, p, left);
      last[4 + left] = 0x80;
      memcpy(last + 60, &after, 4);
      hld_md5(h, last);
   }
   if (memcmp(h, (const char *)code + 4, 16))
      hld_error("bytecode with a wrong checksum, which Windows refuses");
}

static int hld_looked_at(void), hld_wanted(void);
static void hld_picture(const void *data, unsigned w, unsigned h, size_t pitch, int red_first);

#else
/* --- the frontend ------------------------------------------------------ */

static void hld_run(void)
{
   hld_running = 1;
   hld_core.run();
   hld_running = 0;
}
#include "headless_before.h"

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
   if (!hld_quiet || level >= RETRO_LOG_WARN || strstr(line, "hw-" HLD_NAME))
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

static void hld_picture(const void *data, unsigned w, unsigned h, size_t pitch, int red_first)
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
      const uint32_t *s = (const uint32_t *)(const void *)((const char *)data + (size_t)y * pitch);
      unsigned char *o = rgb + (size_t)y * w * 3;
      for (x = 0; x < w; x++, o += 3)
      {
         o[0] = (unsigned char)(s[x] >> (red_first ? 0 : 16));
         o[1] = (unsigned char)(s[x] >> 8);
         o[2] = (unsigned char)(s[x] >> (red_first ? 16 : 0));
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
         hld_picture(data, w, h, pitch, 0);
      return;
   }
   hld_frame_shown(w, h);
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
         *(unsigned *)data = HLD_CONTEXT;
         return true;
      case RETRO_ENVIRONMENT_SET_HW_RENDER:
         if (((struct retro_hw_render_callback *)data)->context_type != HLD_CONTEXT)
            return false;
         hld_hw        = *(struct retro_hw_render_callback *)data;
         hld_hw_active = 1;
         return true;
      case RETRO_ENVIRONMENT_GET_HW_RENDER_INTERFACE:
         if (!hld_hw_active)
            return false;
         *(const void **)data = &hld_if;
         return true;
      case RETRO_ENVIRONMENT_GET_HW_RENDER_CONTEXT_NEGOTIATION_INTERFACE_SUPPORT:
      {
         struct retro_hw_render_context_negotiation_interface *n =
               (struct retro_hw_render_context_negotiation_interface *)data;
         if (     hld_v1 || n->interface_type != HLD_NEGOTIATION)
            return false;
         n->interface_version = 1;
         return true;
      }
      case RETRO_ENVIRONMENT_SET_HW_RENDER_CONTEXT_NEGOTIATION_INTERFACE:
         if (hld_v1)
            return false;
         hld_if.interface_version = 2;
         return true;
      case RETRO_ENVIRONMENT_GET_AUDIO_VIDEO_ENABLE:
         *(int *)data = hld_leads() ? 3 : 2;
         return true;
      case RETRO_ENVIRONMENT_GET_CAN_DUPE:
         *(bool *)data = true;
         return true;
#ifdef HLD_UPSCALER
      case RETRO_ENVIRONMENT_GET_HW_RENDER_UPSCALER_INTERFACE:
         if (!hld_up_w || !hld_hw_active)
            return false;
         *(const struct retro_hw_render_upscaler_interface **)data = &HLD_UPSCALER;
         return true;
#endif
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
      else if (!strcmp(a, "--" HLD_NAME))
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
         else if (!strcmp(a, "--upscale")) sscanf(b, "%ux%u", &hld_up_w, &hld_up_h);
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
      fprintf(stderr, "usage: headless_" HLD_NAME " core.dll content [--frames N] [--dump a,b] [--out prefix] [--opt k=v]\n");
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
   if (getenv("HL_MOST_PICTURES") && hld_whole > (unsigned)atoi(getenv("HL_MOST_PICTURES")))
   {
      fprintf(stderr, "%u pictures were drawn by the CPU\n", hld_whole);
      return 13;
   }
#ifdef HLD_UPSCALER
   if (hld_up_w && !hld_up_calls)
   {
      fprintf(stderr, "the upscaler was given nothing\n");
      return 5;
   }
#endif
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
#endif
