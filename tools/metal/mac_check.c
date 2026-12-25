/* mac_check.c: the core on a Mac's own Metal.
 *
 *   mac_check <core.dylib> <pak0.pak> <metal|software> <out prefix> <frames> <dump,dump,...>
 *
 * A frontend as small as it can be, like RetroArch's Metal driver: the
 * system's device, one queue, the texture the core hands over read back
 * through a copy on that queue.  With "software" the same frames come from
 * the software renderer, to lay the two beside each other.  It writes the
 * frames named as <out prefix>_NNNNN.ppm and fails when the Metal renderer
 * did not come up - which is what Metal refusing a shader's AIR or a
 * pipeline state looks like - or drew nothing.
 *
 * tools/headless.c is the frontend of every other check and is not built
 * here: it wants Vulkan and EGL.  What the Metal renderer has to keep to
 * is checked on Linux, on the stand-in (mtlsim.h); this shows what only
 * Apple's Metal can: that it takes the AIR.  Run it with MTL_DEBUG_LAYER=1.
 *
 *   cc -O1 -o mac_check tools/metal/mac_check.c -Ilibretro-common/include \
 *      -framework Metal -framework Foundation -lobjc
 */
#include <dlfcn.h>
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <objc/message.h>
#include <objc/runtime.h>

#include "libretro.h"
#include "libretro_metal.h"

extern id MTLCreateSystemDefaultDevice(void);

typedef unsigned long mt_uint;
typedef struct { mt_uint width, height, depth; } mt_size_t;
typedef struct { mt_uint x, y, z; } mt_origin_t;

static struct retro_hw_render_interface_metal mt_if;
static struct retro_hw_render_callback hw;
static id       mt_dev, mt_queue, mt_texture, mt_readback;
static mt_uint  mt_readback_size;
static unsigned mt_index;
static void   (*mt_msg)(void) = (void (*)(void))objc_msgSend;

static int         want_metal, hw_active, came_up, went_wrong;
static enum retro_pixel_format pixel_format = RETRO_PIXEL_FORMAT_0RGB1555;
static const char *out_prefix;
static int         frame_no, dumps[64], num_dumps;
static unsigned    pictures, last_lit, last_pixels;

static id mt_send(id o, const char *name)
{
   return ((id (*)(id, SEL))mt_msg)(o, sel_registerName(name));
}
static void mt_release(id *o) { if (*o) mt_send(*o, "release"); *o = NULL; }

static void mt_set_texture(void *h, void *tex)
{
   (void)h;
   if (tex)
      mt_send((id)tex, "retain");
   mt_release(&mt_texture);
   mt_texture = (id)tex;
}
static unsigned mt_get_sync_index(void *h) { (void)h; return mt_index; }
static unsigned mt_get_sync_index_mask(void *h) { (void)h; return 7; }
static void mt_wait_sync_index(void *h) { (void)h; }

static void take_frame(const uint8_t *rgb, unsigned w, unsigned h)
{
   size_t k, n = (size_t)w * h;
   char path[1024];
   FILE *f;
   int i;
   for (last_lit = 0, k = 0; k < n; k++)
      if (rgb[k * 3] > 8 || rgb[k * 3 + 1] > 8 || rgb[k * 3 + 2] > 8)
         last_lit++;
   last_pixels = (unsigned)n;
   pictures++;
   for (i = 0; i < num_dumps; i++)
      if (dumps[i] == frame_no)
         break;
   if (i == num_dumps)
      return;
   snprintf(path, sizeof(path), "%s_%05d.ppm", out_prefix, frame_no);
   if (!(f = fopen(path, "wb")))
      return;
   fprintf(f, "P6\n%u %u\n255\n", w, h);
   fwrite(rgb, 1, n * 3, f);
   fclose(f);
}

/* The picture as a frontend draws it: a copy on the core's queue. */
static void mt_read(unsigned w, unsigned h)
{
   mt_origin_t zero;
   mt_size_t size;
   id pool, cmd, blit;
   const uint8_t *px;
   uint8_t *rgb;
   size_t n = (size_t)w * h, k;

   if (!mt_texture)
      return;
   pool = mt_send((id)objc_getClass("NSAutoreleasePool"), "new");
   if (mt_readback_size < n * 4)
   {
      mt_release(&mt_readback);
      mt_readback_size = n * 4;
      mt_readback = ((id (*)(id, SEL, mt_uint, mt_uint))mt_msg)(mt_dev,
            sel_registerName("newBufferWithLength:options:"), mt_readback_size, 0);
   }
   memset(&zero, 0, sizeof(zero));
   size.width = w; size.height = h; size.depth = 1;
   cmd  = mt_send(mt_queue, "commandBuffer");
   blit = mt_send(cmd, "blitCommandEncoder");
   ((void (*)(id, SEL, id, mt_uint, mt_uint, mt_origin_t, mt_size_t, id, mt_uint, mt_uint, mt_uint))mt_msg)(
         blit, sel_registerName("copyFromTexture:sourceSlice:sourceLevel:sourceOrigin:sourceSize:"
            "toBuffer:destinationOffset:destinationBytesPerRow:destinationBytesPerImage:"),
         mt_texture, 0, 0, zero, size, mt_readback, 0, (mt_uint)w * 4, (mt_uint)n * 4);
   mt_send(blit, "endEncoding");
   mt_send(cmd, "commit");
   mt_send(cmd, "waitUntilCompleted");
   px  = (const uint8_t *)mt_send(mt_readback, "contents");
   rgb = (uint8_t *)malloc(n * 3);
   for (k = 0; rgb && k < n; k++)
      memcpy(rgb + k * 3, px + k * 4, 3);
   if (rgb)
      take_frame(rgb, w, h);
   free(rgb);
   mt_send(pool, "drain");
   mt_index = (mt_index + 1) % 3;
}

static void video_cb(const void *data, unsigned w, unsigned h, size_t pitch)
{
   uint8_t *rgb;
   unsigned x, y;
   if (!data)
      return;
   if (data == RETRO_HW_FRAME_BUFFER_VALID)
   {
      mt_read(w, h);
      return;
   }
   if (!(rgb = (uint8_t *)malloc((size_t)w * h * 3)))
      return;
   for (y = 0; y < h; y++)
      for (x = 0; x < w; x++)
      {
         uint8_t *o = rgb + ((size_t)y * w + x) * 3;
         if (pixel_format == RETRO_PIXEL_FORMAT_XRGB8888)
         {
            uint32_t p = ((const uint32_t *)(const void *)((const uint8_t *)data + y * pitch))[x];
            o[0] = (uint8_t)(p >> 16); o[1] = (uint8_t)(p >> 8); o[2] = (uint8_t)p;
         }
         else
         {
            uint16_t p = ((const uint16_t *)(const void *)((const uint8_t *)data + y * pitch))[x];
            o[0] = (uint8_t)((p >> 11) * 255 / 31);
            o[1] = (uint8_t)(((p >> 5) & 63) * 255 / 63);
            o[2] = (uint8_t)((p & 31) * 255 / 31);
         }
      }
   take_frame(rgb, w, h);
   free(rgb);
}

static void log_printf(enum retro_log_level level, const char *fmt, ...)
{
   char line[2048];
   va_list ap;
   va_start(ap, fmt);
   vsnprintf(line, sizeof(line), fmt, ap);
   va_end(ap);
   if (strstr(line, "rhi: metal backend active"))
      came_up = 1;
   if (strstr(line, "hw-metal:") && level >= RETRO_LOG_ERROR)
      went_wrong = 1;
   if (level >= RETRO_LOG_WARN || strstr(line, "rhi:") || strstr(line, "hw-metal:"))
      fputs(line, stderr);
}

static bool env_cb(unsigned cmd, void *data)
{
   switch (cmd)
   {
      case RETRO_ENVIRONMENT_GET_LOG_INTERFACE:
         ((struct retro_log_callback *)data)->log = log_printf;
         return true;
      case RETRO_ENVIRONMENT_SET_PIXEL_FORMAT:
         pixel_format = *(const enum retro_pixel_format *)data;
         return true;
      case RETRO_ENVIRONMENT_GET_SYSTEM_DIRECTORY:
      case RETRO_ENVIRONMENT_GET_SAVE_DIRECTORY:
         *(const char **)data = "/tmp/mac_check";
         return true;
      case RETRO_ENVIRONMENT_GET_VARIABLE:
      {
         struct retro_variable *v = (struct retro_variable *)data;
         v->value = NULL;
         if (!strcmp(v->key, "tyrquake_renderer"))
            v->value = want_metal ? "metal" : "software";
         else if (!strcmp(v->key, "tyrquake_resolution"))
            v->value = "640x480";
         return v->value != NULL;
      }
      case RETRO_ENVIRONMENT_GET_VARIABLE_UPDATE:
         *(bool *)data = false;
         return true;
      case RETRO_ENVIRONMENT_GET_PREFERRED_HW_RENDER:
         *(unsigned *)data = want_metal ? RETRO_HW_CONTEXT_METAL : RETRO_HW_CONTEXT_NONE;
         return true;
      case RETRO_ENVIRONMENT_SET_HW_RENDER:
      {
         const struct retro_hw_render_callback *cb = (const struct retro_hw_render_callback *)data;
         if (!want_metal || cb->context_type != RETRO_HW_CONTEXT_METAL)
            return false;
         hw        = *cb;
         hw_active = 1;
         return true;
      }
      case RETRO_ENVIRONMENT_GET_HW_RENDER_INTERFACE:
         if (!hw_active)
            return false;
         *(const struct retro_hw_render_interface **)data =
            (const struct retro_hw_render_interface *)&mt_if;
         return true;
      default:
         break;
   }
   return false;
}

static void audio_sample(int16_t l, int16_t r) { (void)l; (void)r; }
static size_t audio_batch(const int16_t *d, size_t f) { (void)d; return f; }
static void input_poll(void) {}
static int16_t input_state(unsigned p, unsigned d, unsigned i, unsigned id)
{
   (void)p; (void)d; (void)i; (void)id;
   return 0;
}

int main(int argc, char **argv)
{
   struct retro_game_info gi;
   void *lib;
   const char *list;
   int frames;
   typedef void (*plain_t)(void);
   typedef void (*setter_t)(void *);
   typedef bool (*load_t)(const struct retro_game_info *);
#define SYM(name, type) type name = (type)dlsym(lib, "retro_" #name)
   if (argc != 7)
   {
      fprintf(stderr, "usage: mac_check <core> <pak> <metal|software> <out> <frames> <dumps>\n");
      return 2;
   }
   want_metal = !strcmp(argv[3], "metal");
   out_prefix = argv[4];
   frames     = atoi(argv[5]);
   for (list = argv[6]; *list && num_dumps < 64; list += strcspn(list, ","), list += *list == ',')
      dumps[num_dumps++] = atoi(list);
   if (!(lib = dlopen(argv[1], RTLD_NOW)))
   {
      fprintf(stderr, "%s\n", dlerror());
      return 2;
   }
   if (want_metal)
   {
      if (!(mt_dev = MTLCreateSystemDefaultDevice()))
      {
         fprintf(stderr, "no Metal device here\n");
         return 77;
      }
      mt_queue = mt_send(mt_dev, "newCommandQueue");
      mt_if.interface_type      = RETRO_HW_RENDER_INTERFACE_METAL;
      mt_if.interface_version   = RETRO_HW_RENDER_INTERFACE_METAL_VERSION;
      mt_if.handle              = &mt_if;
      mt_if.device              = mt_dev;
      mt_if.command_queue       = mt_queue;
      mt_if.set_texture         = mt_set_texture;
      mt_if.get_sync_index      = mt_get_sync_index;
      mt_if.get_sync_index_mask = mt_get_sync_index_mask;
      mt_if.wait_sync_index     = mt_wait_sync_index;
   }
   {
      SYM(set_environment, setter_t);
      SYM(set_video_refresh, setter_t);
      SYM(set_audio_sample, setter_t);
      SYM(set_audio_sample_batch, setter_t);
      SYM(set_input_poll, setter_t);
      SYM(set_input_state, setter_t);
      SYM(init, plain_t);
      SYM(deinit, plain_t);
      SYM(run, plain_t);
      SYM(load_game, load_t);
      SYM(unload_game, plain_t);

      set_environment((void *)env_cb);
      set_video_refresh((void *)video_cb);
      set_audio_sample((void *)audio_sample);
      set_audio_sample_batch((void *)audio_batch);
      set_input_poll((void *)input_poll);
      set_input_state((void *)input_state);
      init();
      memset(&gi, 0, sizeof(gi));
      gi.path = argv[2];
      if (!load_game(&gi))
      {
         fprintf(stderr, "load_game failed\n");
         return 1;
      }
      if (hw_active && hw.context_reset)
         hw.context_reset();
      for (frame_no = 0; frame_no < frames; frame_no++)
         run();
      if (hw_active && hw.context_destroy)
         hw.context_destroy();
      unload_game();
      deinit();
   }
   printf("%s: %u pictures, %u of %u pixels lit in the last\n", argv[3], pictures, last_lit,
         last_pixels);
   if (want_metal && (!came_up || went_wrong))
   {
      fprintf(stderr, "the Metal renderer did not come up: Metal refused something of it\n");
      return 4;
   }
   if (!pictures || last_lit < last_pixels / 8)
   {
      fprintf(stderr, "no picture\n");
      return 6;
   }
   return 0;
}
