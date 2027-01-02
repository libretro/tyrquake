/* headless: a libretro frontend without a window, for renderer
 * regression runs.  Developer tooling, not part of the core build.
 *
 * Runs a core for a number of frames and writes chosen frames as PPM.
 * Software frames come straight from the video callback; --vulkan makes
 * a Vulkan device (lavapipe will do) and reads back the image the core
 * hands over; --gl / --glcore make an OpenGL context through EGL's
 * surfaceless platform (llvmpipe will do).  --validate turns on the
 * Vulkan validation layer and makes any message fail the run;
 * --upscale WxH stands in for a frontend temporal upscaler and checks
 * what the core hands it; --expect NAME fails the run unless that
 * renderer came up and drew.  --wav FILE records the audio, --float-audio
 * offers the core the float callback, --expect-audio fails the run on
 * silence or on samples at full scale, --expect-smooth on a step from
 * one sample to the next as well, and --expect-quiet-audio DB on a level
 * over DB.  tools/ci_render.sh runs the
 * set.
 *
 *   cc -o headless tools/headless.c -Ilibretro-common/include \
 *      -Ideps/vulkan/include -ldl -lvulkan -lEGL -lGL -lm
 *   headless tyrquake_libretro.so id1/pak0.pak --frames 600 --dump 300 \
 *      --vulkan --validate --opt tyrquake_renderer=vulkan \
 *      --opt tyrquake_compute_rendering=disabled
 *
 * --near N has the core draw only the frames written with --dump and the
 * N before each; the others it runs without video, as for run-ahead, and
 * most of a run's time is saved.
 *
 * A camera can be placed from autoexec.cfg with the setpos command.
 *
 * HL_STUCK_SYNC=1 in the environment makes the frontend behave as one
 * with its video on another thread looks to a core: the sync index does
 * not follow the core's frames and nothing waits for the GPU between
 * them.  A renderer that leans on the sync index for its frames' life
 * fails validation under it:
 *
 *   HL_STUCK_SYNC=1 headless tyrquake_libretro.so id1/pak0.pak \
 *      --frames 300 --vulkan --validate --opt tyrquake_renderer=vulkan
 *
 * The core is handed its Vulkan entry points through the frontend, which
 * counts every wait for the GPU (vkWaitForFences, vkQueueWaitIdle,
 * vkDeviceWaitIdle) made inside retro_run and fails the run on one.
 * HL_BUSY_FENCE=N has vkGetFenceStatus answer "not ready" for three
 * frames in every N, as a GPU that has fallen behind would: the core is
 * to skip those frames and carry on.  The run fails as well when a
 * descriptor set is written to that a frame in flight reads, or memory
 * that it copies from.  HL_MOST_PICTURES=N fails it when more than N
 * frames were sent a picture as large as they are, which the CPU then drew.
 *
 * HL_AUDIO_LUMPY=1 has the frontend take no audio two frames in every
 * fifty: with --expect-audio the run fails unless the core still gets
 * all of its audio across.
 *
 * --before N:FILE plays another game first, for N frames, and puts it
 * away; the core stays loaded, as one that is linked into its frontend
 * does, and its saves and settings are in the directory of --save with
 * "_before" behind its name.  It can be given up to eight times.
 * One that cannot be loaded is as good.  --before-opt K=V is a core option of theirs.  What is written and counted
 * is of the last game alone, which is to be as if it were the first; the
 * run fails on a socket that the core has left open.
 *
 * Save states: --run-ahead N runs the core as RetroArch's run-ahead does,
 * every frame followed by a save, N frames that are not heard and of
 * which the last is shown, and a load.  --hashes FILE writes the number
 * of each frame shown and a hash of it: with --run-ahead they are to be
 * those of a plain run, and so is the sound.  --save-state N:FILE writes
 * the state after frame N, --load-state N:FILE loads one before frame N
 * (and from then on frames are numbered on from the one it was saved
 * after), and --state-check N saves, loads and saves every N frames and
 * fails the run unless both states are the same.  --hold ID:FROM:TO
 * holds a RetroPad button.  --load-each N:PREFIX:COUNT:GAP loads PREFIX000
 * and on, one every GAP frames from frame N, whether they are refused or
 * not.  --state-times prints what they cost.
 *
 * --lose N takes the context away every N frames, device and all, and
 * gives the core a new one, as a frontend does when it goes to full screen
 * and back.  What the core shows is to be what it would have been.
 * --reset N is the frontend's Restart, before frame N.
 *
 * HL_SHOW_JITTER=1 with --upscale prints each frame's part of a pixel.
 * HL_SHOW_MASK=1 with --upscale writes its mask of what light comes through
 * beside each picture that is dumped (.mask, a byte a pixel), and as it.
 * HL_UPSCALE_RESIZE=N with --upscale asks for another size every N frames.
 * HL_UPSCALE_TOGGLE=N with --upscale switches the stand-in upscaler off
 * and on every N frames, as from the frontend's menu during play, and
 * touches each frame's depth and motion vectors a frame late.  A
 * renderer that destroys its targets on the change fails validation.
 *
 * --deko3d, in a build with -DHAVE_DEKO3D, is a Switch frontend on the
 * deko3d in software of tools/deko3d: it runs the shaders' machine code
 * and reports each use of the interface, and each missing barrier, that a
 * console would not forgive; any report fails the run.  Nothing the core
 * submits runs until a fence of it is waited for.  HL_BUSY_FENCE and
 * HL_STUCK_SYNC work with it as they do with --vulkan.  Built with
 * tools/deko3d/build.sh.
 *
 * --metal, in a build with -DHAVE_METAL, is a frontend like RetroArch's
 * Metal driver on the stand-in for Metal of tools/metal: it holds the core
 * to Metal's rules and draws by running the shaders' AIR, and fails a run
 * over a rule broken, an object never let go of or a wait for the GPU.
 * HL_BUSY_FENCE and HL_STUCK_SYNC work with it as they do with --vulkan.
 * Built with tools/metal/build.sh.
 */
#include <math.h>
#include <stdio.h>
#ifdef __linux__
#include <unistd.h>
#endif
#include <stdlib.h>
#include <string.h>
#include <stdarg.h>
#include <stdint.h>
#include <dlfcn.h>
#include <time.h>
#include <vulkan/vulkan.h>
#include "libretro.h"
#include "libretro_vulkan.h"
#include <EGL/egl.h>
#include <EGL/eglext.h>
#include <GL/gl.h>
#include <GL/glext.h>
#ifdef HAVE_DEKO3D
#include "libretro_deko3d.h"
#include "deko3d/mock.h"
#endif
#ifdef HAVE_METAL
#include <objc/message.h>
#include <objc/runtime.h>
#include "libretro_metal.h"
#include "metal/mtlsim.h"
#endif

static struct {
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
   void (*get_system_av_info)(struct retro_system_av_info *);
   size_t (*serialize_size)(void);
   bool (*serialize)(void *, size_t);
   bool (*unserialize)(const void *, size_t);
   void (*reset)(void);
} core;

#define MAX_OPTS 64
static const char *opt_key[MAX_OPTS];
static const char *opt_val[MAX_OPTS];
static int         opt_count;
static const char *sys_dir  = "/tmp/hl_sys";
static const char *save_dir = "/tmp/hl_save";
static const char *out_prefix = "/tmp/frame";
static int   want_vulkan;
static int   frame_no;
/* Which frame of the game this is: ahead of frame_no in run-ahead. */
static int   tick;
static int   dump_near = -1;	/* --near */
static int   av_enable = 3;	/* RETRO_ENVIRONMENT_GET_AUDIO_VIDEO_ENABLE */
static FILE *hash_file;
static int before_playing;	/* a game of --before */
static const char *before_opt;	/* a core option of those alone, k=v */
static char before_save[1024];	/* and where it saves */
#define MAX_HOLDS 16
static int   hold_id[MAX_HOLDS], hold_from[MAX_HOLDS], hold_to[MAX_HOLDS], hold_count;
static int   want_gl;      /* 1 compat, 2 core */
static int   want_dk;
static int   want_mtl;
static unsigned up_w, up_h, up_calls, up_bad, up_resets;
/* HL_UPSCALE_TOGGLE=N: the upscaler is off for N frames, on for N, and
 * so on, as when it is switched in the frontend's menu during play.  The
 * images of the frame before are then touched one frame late, as a video
 * thread that has not come to them yet would. */
static struct retro_hw_upscaler_inputs up_cur, up_prev;
static int up_have_cur, up_have_prev, up_cur_frame, up_prev_frame;
static unsigned up_ask;       /* the width that was asked for */
static bool up_get_request(void *h, struct retro_hw_upscaler_request *rq)
{
   const char *t = getenv("HL_UPSCALE_TOGGLE");
   (void)h;
   if (t && atoi(t) > 0 && ((frame_no / atoi(t)) & 1) == 0)
      return false;
   rq->output_width = up_w * 2; rq->output_height = up_h * 2;
   /* HL_UPSCALE_RESIZE=N: another size every N frames, of five */
   t = getenv("HL_UPSCALE_RESIZE");
   up_ask = t && atoi(t) > 0 ? up_w - (unsigned)(frame_no / atoi(t) % 5) * 32 : up_w;
   rq->render_width = up_ask; rq->render_height = up_h;
   /* HL_UPSCALE_LEAST=N: it takes no picture smaller than that, and a core
    * that keeps a size of its own has to do without it */
   t = getenv("HL_UPSCALE_LEAST");
   rq->min_render_width = rq->min_render_height = t && atoi(t) > 16 ? (unsigned)atoi(t) : 16;
   rq->max_render_width = 8192; rq->max_render_height = 8192;
   /* HL_UPSCALE_BIAS: 0 for a frontend that asks for no sharper textures */
   t = getenv("HL_UPSCALE_BIAS");
   rq->mip_bias = t ? (float)atof(t) : -2.0f;
   return true;
}
/* As the frontend does, only the pointer is kept here; what it points
 * at is read when the video callback comes, after the stack the core
 * was on when it made the call has been written over. */
static const struct retro_hw_upscaler_inputs *up_pending;
static void up_set_inputs(void *h, const struct retro_hw_upscaler_inputs *in)
{
   (void)h;
   up_calls++;
   up_resets += in && (in->flags & RETRO_HW_UPSCALER_RESET) != 0;
   up_pending = in;
   if (!in)
      up_bad++;
}
#if defined(__GNUC__)
__attribute__((noinline))
#endif
static void up_scribble(void)
{
   volatile unsigned char pad[32768];
   size_t i;
   for (i = 0; i < sizeof(pad); i++)
      pad[i] = 0xA5;
}
static void up_take_inputs(void)
{
   const struct retro_hw_upscaler_inputs *in = up_pending;
   up_pending = NULL;
   if (!in)
      return;
   up_scribble();
   if (!in->motion_vectors.image || !in->depth.image || !in->transparency_mask.image
         || in->transparency_mask.width != up_ask || in->transparency_mask.height != up_h
         || in->motion_vectors.width != up_ask || in->depth.height != up_h
         || in->jitter_x < -0.5f || in->jitter_x > 0.5f || in->jitter_y < -0.5f || in->jitter_y > 0.5f)
   {
      up_bad++;
      return;
   }
   up_prev = up_cur; up_have_prev = up_have_cur; up_prev_frame = up_cur_frame;
   up_cur  = *in;    up_have_cur  = 1;
   up_cur_frame = frame_no;
   if (getenv("HL_SHOW_JITTER"))
      printf("upscaler jitter %d %.4f %.4f\n", frame_no, in->jitter_x, in->jitter_y);
}
static struct retro_hw_render_upscaler_interface up_if = { 1, NULL, up_get_request, up_set_inputs };
static EGLDisplay egl_dpy;
static EGLContext egl_ctx;
static GLuint gl_fbo, gl_color, gl_depthrb;
static uintptr_t gl_get_fbo(void) { return gl_fbo; }
static retro_proc_address_t gl_get_proc(const char *sym) { return (retro_proc_address_t)eglGetProcAddress(sym); }
static int gl_setup(int core)
{
   static const EGLint cfg_attr[] = { EGL_SURFACE_TYPE, EGL_PBUFFER_BIT, EGL_RENDERABLE_TYPE, EGL_OPENGL_BIT, EGL_NONE };
   EGLint core_attr[] = { EGL_CONTEXT_MAJOR_VERSION, 3, EGL_CONTEXT_MINOR_VERSION, 3,
      EGL_CONTEXT_OPENGL_PROFILE_MASK, EGL_CONTEXT_OPENGL_CORE_PROFILE_BIT, EGL_NONE };
   EGLint compat_attr[] = { EGL_NONE };
   EGLConfig cfg; EGLint n = 0, maj, min;
   void (*GenFramebuffers)(GLsizei, GLuint *); void (*BindFramebuffer)(GLenum, GLuint);
   void (*FramebufferTexture2D)(GLenum, GLenum, GLenum, GLuint, GLint);
   void (*GenRenderbuffers)(GLsizei, GLuint *); void (*BindRenderbuffer)(GLenum, GLuint);
   void (*RenderbufferStorage)(GLenum, GLenum, GLsizei, GLsizei);
   void (*FramebufferRenderbuffer)(GLenum, GLenum, GLenum, GLuint);
   PFNEGLGETPLATFORMDISPLAYEXTPROC gpd = (PFNEGLGETPLATFORMDISPLAYEXTPROC)eglGetProcAddress("eglGetPlatformDisplayEXT");
   egl_dpy = gpd ? gpd(EGL_PLATFORM_SURFACELESS_MESA, EGL_DEFAULT_DISPLAY, NULL) : EGL_NO_DISPLAY;
   if (egl_dpy == EGL_NO_DISPLAY || !eglInitialize(egl_dpy, &maj, &min)) return 0;
   eglBindAPI(EGL_OPENGL_API);
   if (!eglChooseConfig(egl_dpy, cfg_attr, &cfg, 1, &n) || !n) return 0;
   egl_ctx = eglCreateContext(egl_dpy, cfg, EGL_NO_CONTEXT, core ? core_attr : compat_attr);
   if (egl_ctx == EGL_NO_CONTEXT || !eglMakeCurrent(egl_dpy, EGL_NO_SURFACE, EGL_NO_SURFACE, egl_ctx)) return 0;
   *(void **)&GenFramebuffers = (void *)eglGetProcAddress("glGenFramebuffers");
   *(void **)&BindFramebuffer = (void *)eglGetProcAddress("glBindFramebuffer");
   *(void **)&FramebufferTexture2D = (void *)eglGetProcAddress("glFramebufferTexture2D");
   *(void **)&GenRenderbuffers = (void *)eglGetProcAddress("glGenRenderbuffers");
   *(void **)&BindRenderbuffer = (void *)eglGetProcAddress("glBindRenderbuffer");
   *(void **)&RenderbufferStorage = (void *)eglGetProcAddress("glRenderbufferStorage");
   *(void **)&FramebufferRenderbuffer = (void *)eglGetProcAddress("glFramebufferRenderbuffer");
   glGenTextures(1, &gl_color); glBindTexture(GL_TEXTURE_2D, gl_color);
   glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, 2048, 2048, 0, GL_RGBA, GL_UNSIGNED_BYTE, NULL);
   glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
   glBindTexture(GL_TEXTURE_2D, 0);
   GenRenderbuffers(1, &gl_depthrb); BindRenderbuffer(GL_RENDERBUFFER, gl_depthrb);
   RenderbufferStorage(GL_RENDERBUFFER, GL_DEPTH_COMPONENT24, 2048, 2048);
   GenFramebuffers(1, &gl_fbo); BindFramebuffer(GL_FRAMEBUFFER, gl_fbo);
   FramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, gl_color, 0);
   FramebufferRenderbuffer(GL_FRAMEBUFFER, GL_DEPTH_ATTACHMENT, GL_RENDERBUFFER, gl_depthrb);
   fprintf(stderr, "GL: %s\n", (const char *)glGetString(GL_VERSION));
   return 1;
}
static void write_ppm(const uint8_t *rgb, unsigned w, unsigned h);
static void gl_readback(unsigned w, unsigned h)
{
   uint8_t *px = (uint8_t *)malloc((size_t)w * h * 4), *rgb = (uint8_t *)malloc((size_t)w * h * 3);
   unsigned x, y;
   void (*BindFramebuffer)(GLenum, GLuint);
   *(void **)&BindFramebuffer = (void *)eglGetProcAddress("glBindFramebuffer");
   BindFramebuffer(GL_FRAMEBUFFER, gl_fbo);
   glPixelStorei(GL_PACK_ALIGNMENT, 1);
   glReadPixels(0, 0, w, h, GL_RGBA, GL_UNSIGNED_BYTE, px);
   for (y = 0; y < h; y++)
      for (x = 0; x < w; x++)
      {
         const uint8_t *s = px + ((size_t)(h - 1 - y) * w + x) * 4;
         uint8_t *o = rgb + ((size_t)y * w + x) * 3;
         o[0] = s[0]; o[1] = s[1]; o[2] = s[2];
      }
   write_ppm(rgb, w, h);
   free(px); free(rgb);
   if (glGetError() != GL_NO_ERROR) { static int n; if (n++ < 5) fprintf(stderr, "GL error at frame %d\n", frame_no); }
}
static int   dump_every;
static int   dump_list[256];
static int   dump_count;
static int   quiet;
static enum retro_pixel_format pixfmt = RETRO_PIXEL_FORMAT_0RGB1555;
static struct retro_hw_render_callback hw;
static int   hw_active;
static uint64_t frame_hash_acc;

/* Vulkan state */
static VkInstance       vk_inst;
static VkPhysicalDevice vk_gpu;
static VkDevice         vk_dev;
static VkQueue          vk_q;
static uint32_t         vk_qfam;
static VkCommandPool    vk_pool;
static struct retro_hw_render_interface_vulkan vk_if;
static struct retro_vulkan_image vk_img;
static int              vk_img_valid;
static VkSemaphore      vk_sems[8];
static uint32_t         vk_nsems;
static VkDebugUtilsMessengerEXT vk_dbg;
static int              vk_validation_errors;

/* --expect NAME: the run fails unless the core reports "rhi: NAME
 * backend active", hands over a picture that is not dark, and (with
 * --upscale) gives the upscaler nothing it would refuse. */
static int resolution_option_visible = 1;	/* as the core last set it */
static int resolution_option_at_end = 1;
static const char *expect_backend;
static int expect_seen;
static unsigned pictures, last_lit, last_pixels;

static void log_printf(enum retro_log_level level, const char *fmt, ...)
{
   char line[1024];
   va_list ap;
   va_start(ap, fmt);
   vsnprintf(line, sizeof(line), fmt, ap);
   va_end(ap);
   if (expect_backend && !strncmp(line, "rhi: ", 5))
   {
      size_t n = strlen(expect_backend);
      if (!strncmp(line + 5, expect_backend, n)
            && !strncmp(line + 5 + n, " backend active", 15))
         expect_seen = 1;
   }
   if (quiet && level < RETRO_LOG_WARN)
      return;
   fputs(line, stderr);
}

static VKAPI_ATTR VkBool32 VKAPI_CALL dbg_cb(
      VkDebugUtilsMessageSeverityFlagBitsEXT sev,
      VkDebugUtilsMessageTypeFlagsEXT type,
      const VkDebugUtilsMessengerCallbackDataEXT *d, void *u)
{
   (void)type; (void)u;
   if (sev >= VK_DEBUG_UTILS_MESSAGE_SEVERITY_WARNING_BIT_EXT)
   {
      vk_validation_errors++;
      if (vk_validation_errors <= 40)
         fprintf(stderr, "[VALIDATION f%d] %s\n", frame_no, d->pMessage);
   }
   return VK_FALSE;
}

static void vk_set_image(void *handle, const struct retro_vulkan_image *image,
      uint32_t num_semaphores, const VkSemaphore *semaphores,
      uint32_t src_queue_family)
{
   uint32_t i;
   (void)handle; (void)src_queue_family;
   if (image)
   {
      vk_img = *image;
      vk_img_valid = 1;
   }
   else
      vk_img_valid = 0;
   vk_nsems = num_semaphores > 8 ? 8 : num_semaphores;
   for (i = 0; i < vk_nsems; i++)
      vk_sems[i] = semaphores[i];
}
static uint32_t vk_sync_index;
static uint32_t vk_get_sync_index(void *h) { (void)h; return vk_sync_index; }
static uint32_t vk_get_sync_index_mask(void *h) { (void)h; return 0x7; }
static void vk_set_command_buffers(void *h, uint32_t n, const VkCommandBuffer *c)
{ (void)h; (void)n; (void)c; }
static void vk_wait_sync_index(void *h) { (void)h; }
static void vk_lock_queue(void *h) { (void)h; }
static void vk_unlock_queue(void *h) { (void)h; }
static void vk_set_signal_semaphore(void *h, VkSemaphore s) { (void)h; (void)s; }

/* Waits for the GPU the core makes during play, and a GPU that is busy. */
static int      in_run;
static unsigned waits_in_run;
static unsigned busy_answers;
static int      frame_no_for_fence;

static VKAPI_ATTR VkResult VKAPI_CALL hl_WaitForFences(VkDevice d, uint32_t n,
      const VkFence *f, VkBool32 all, uint64_t t)
{
   if (in_run)
      waits_in_run++;
   return vkWaitForFences(d, n, f, all, t);
}

static VKAPI_ATTR VkResult VKAPI_CALL hl_QueueWaitIdle(VkQueue q)
{
   if (in_run)
      waits_in_run++;
   return vkQueueWaitIdle(q);
}

static VKAPI_ATTR VkResult VKAPI_CALL hl_DeviceWaitIdle(VkDevice d)
{
   if (in_run)
      waits_in_run++;
   return vkDeviceWaitIdle(d);
}

/* Memory the GPU copies from may not change from the submit until the
 * fence of it has passed.  What is copied is hashed at the submit, and
 * again when the core is told that the fence has. */
#define HL_MAPS   4096
#define HL_CMDS   64
#define HL_COPIES 8192
static struct { VkDeviceMemory mem; const uint8_t *ptr; } hl_maps[HL_MAPS];
static struct { VkBuffer buf; VkDeviceMemory mem; VkDeviceSize off; } hl_bufs[HL_MAPS];
typedef struct { VkBuffer buf; const uint8_t *from; size_t size; uint64_t hash; } hl_copy_t;
static struct hl_cmd { VkCommandBuffer cb; VkFence fence; unsigned n; hl_copy_t c[HL_COPIES]; }
   *hl_cmds[HL_CMDS];
static unsigned copies_changed, copies_seen;
static unsigned whole_pictures;       /* that the CPU drew and the GPU was sent */

static struct hl_cmd *hl_cmd_of(VkCommandBuffer cb)
{
   unsigned i;
   for (i = 0; i < HL_CMDS && hl_cmds[i]; i++)
      if (hl_cmds[i]->cb == cb)
         return hl_cmds[i];
   if (i == HL_CMDS || !(hl_cmds[i] = (struct hl_cmd *)calloc(1, sizeof(*hl_cmds[i]))))
      return NULL;
   hl_cmds[i]->cb = cb;
   return hl_cmds[i];
}

static uint64_t hl_hash(const uint8_t *p, size_t n)
{
   uint64_t h = 14695981039346656037ull, v;
   for (; n >= 8; n -= 8, p += 8)
   {
      memcpy(&v, p, 8);
      h = (h ^ v) * 1099511628211ull;
      h ^= h >> 29;
   }
   while (n--)
      h = (h ^ *p++) * 1099511628211ull;
   return h;
}

static VKAPI_ATTR VkResult VKAPI_CALL hl_MapMemory(VkDevice d, VkDeviceMemory m,
      VkDeviceSize off, VkDeviceSize size, VkMemoryMapFlags fl, void **p)
{
   VkResult r = vkMapMemory(d, m, off, size, fl, p);
   unsigned i;
   for (i = 0; r == VK_SUCCESS && i < HL_MAPS; i++)
      if (!hl_maps[i].mem || hl_maps[i].mem == m)
      {
         hl_maps[i].mem = m;
         hl_maps[i].ptr = (const uint8_t *)*p - off;
         break;
      }
   return r;
}

static VKAPI_ATTR void VKAPI_CALL hl_FreeMemory(VkDevice d, VkDeviceMemory m,
      const VkAllocationCallbacks *a)
{
   unsigned i;
   for (i = 0; m && i < HL_MAPS; i++)
      if (hl_maps[i].mem == m)
         hl_maps[i].mem = VK_NULL_HANDLE;
   vkFreeMemory(d, m, a);
}

static VKAPI_ATTR VkResult VKAPI_CALL hl_BindBufferMemory(VkDevice d, VkBuffer b,
      VkDeviceMemory m, VkDeviceSize off)
{
   unsigned i;
   for (i = 0; i < HL_MAPS; i++)
      if (!hl_bufs[i].buf || hl_bufs[i].buf == b)
      {
         hl_bufs[i].buf = b;
         hl_bufs[i].mem = m;
         hl_bufs[i].off = off;
         break;
      }
   return vkBindBufferMemory(d, b, m, off);
}

static VKAPI_ATTR void VKAPI_CALL hl_DestroyBuffer(VkDevice d, VkBuffer b,
      const VkAllocationCallbacks *a)
{
   unsigned i, k, n;
   for (i = 0; b && i < HL_MAPS; i++)
      if (hl_bufs[i].buf == b)
         hl_bufs[i].buf = VK_NULL_HANDLE;
   for (k = 0; b && k < HL_CMDS && hl_cmds[k]; k++)
      for (n = 0; n < hl_cmds[k]->n; n++)
         if (hl_cmds[k]->c[n].buf == b)
            hl_cmds[k]->c[n].size = 0;
   vkDestroyBuffer(d, b, a);
}

static void hl_copied(VkCommandBuffer cb, VkBuffer b, VkDeviceSize off, size_t size)
{
   struct hl_cmd *c = hl_cmd_of(cb);
   unsigned i, k;
   if (!c || c->n == HL_COPIES)
      return;
   for (i = 0; i < HL_MAPS && hl_bufs[i].buf != b; i++) { }
   for (k = 0; i < HL_MAPS && k < HL_MAPS && hl_maps[k].mem != hl_bufs[i].mem; k++) { }
   if (i == HL_MAPS || k == HL_MAPS)
      return;
   c->c[c->n].buf    = b;
   c->c[c->n].from   = hl_maps[k].ptr + hl_bufs[i].off + off;
   c->c[c->n++].size = size;
}

static VKAPI_ATTR void VKAPI_CALL hl_CmdCopyBufferToImage(VkCommandBuffer cb, VkBuffer b,
      VkImage im, VkImageLayout l, uint32_t n, const VkBufferImageCopy *r)
{
   uint32_t i;
   /* (a byte a pixel at the least: what the format is, is not known here) */
   for (i = 0; i < n; i++)
      if (last_pixels && r[i].imageExtent.width * r[i].imageExtent.height == last_pixels)
         whole_pictures++;
   for (i = 0; i < n; i++)
      hl_copied(cb, b, r[i].bufferOffset, (size_t)r[i].imageExtent.height
            * (r[i].bufferRowLength ? r[i].bufferRowLength : r[i].imageExtent.width));
   vkCmdCopyBufferToImage(cb, b, im, l, n, r);
}

static VKAPI_ATTR void VKAPI_CALL hl_CmdCopyBuffer(VkCommandBuffer cb, VkBuffer b,
      VkBuffer to, uint32_t n, const VkBufferCopy *r)
{
   uint32_t i;
   for (i = 0; i < n; i++)
   {
      hl_copied(cb, b, r[i].srcOffset, (size_t)r[i].size);
      if (last_pixels && r[i].size == last_pixels)
         whole_pictures++;
   }
   vkCmdCopyBuffer(cb, b, to, n, r);
}

static VKAPI_ATTR VkResult VKAPI_CALL hl_BeginCommandBuffer(VkCommandBuffer cb,
      const VkCommandBufferBeginInfo *bi)
{
   struct hl_cmd *c = hl_cmd_of(cb);
   if (c)
   {
      c->n     = 0;
      c->fence = VK_NULL_HANDLE;
   }
   return vkBeginCommandBuffer(cb, bi);
}

static VKAPI_ATTR VkResult VKAPI_CALL hl_QueueSubmit(VkQueue q, uint32_t n,
      const VkSubmitInfo *si, VkFence f)
{
   uint32_t i, k;
   unsigned m;
   for (i = 0; f && i < n; i++)
      for (k = 0; k < si[i].commandBufferCount; k++)
      {
         struct hl_cmd *c = hl_cmd_of(si[i].pCommandBuffers[k]);
         if (!c)
            continue;
         c->fence = f;
         for (m = 0; m < c->n; m++)
            c->c[m].hash = hl_hash(c->c[m].from, c->c[m].size);
      }
   return vkQueueSubmit(q, n, si, f);
}

static void hl_copies_check(VkFence f)
{
   unsigned i, m;
   for (i = 0; i < HL_CMDS && hl_cmds[i]; i++)
   {
      if (!f || hl_cmds[i]->fence != f)
         continue;
      hl_cmds[i]->fence = VK_NULL_HANDLE;
      for (m = 0; m < hl_cmds[i]->n; m++)
      {
         const hl_copy_t *c = &hl_cmds[i]->c[m];
         if (!c->size)
            continue;
         copies_seen++;
         if (hl_hash(c->from, c->size) != c->hash)
            copies_changed++;
      }
   }
}

static VKAPI_ATTR VkResult VKAPI_CALL hl_GetFenceStatus(VkDevice d, VkFence f)
{
   const char *e = getenv("HL_BUSY_FENCE");
   int         n = e ? atoi(e) : 0;
   if (in_run && n > 3 && frame_no_for_fence % n < 3)
   {
      busy_answers++;
      return VK_NOT_READY;
   }
   {
      VkResult r = vkGetFenceStatus(d, f);
      if (r == VK_SUCCESS)
         hl_copies_check(f);
      return r;
   }
}

/* A descriptor set may not be written to while a frame in flight reads it.
 * The driver here is done with a frame at once, a GPU is not: the frame
 * before counts as being drawn still, whatever its fence says. */
#define HL_SETS 16384
static struct { VkDescriptorSet set; int used; } hl_sets[HL_SETS];
static unsigned sets_in_use;
static int *hl_set_used(VkDescriptorSet set)
{
   unsigned i = (unsigned)(((uint64_t)(uintptr_t)set >> 4) * 2654435761u) % HL_SETS, n;
   for (n = 0; n < HL_SETS; n++, i = (i + 1) % HL_SETS)
      if (hl_sets[i].set == set || !hl_sets[i].set)
         break;
   if (n == HL_SETS)
      return NULL;
   if (!hl_sets[i].set)
      hl_sets[i].used = -100;
   hl_sets[i].set = set;
   return &hl_sets[i].used;
}

static VKAPI_ATTR void VKAPI_CALL hl_CmdBindDescriptorSets(VkCommandBuffer cb,
      VkPipelineBindPoint at, VkPipelineLayout layout, uint32_t first, uint32_t n,
      const VkDescriptorSet *sets, uint32_t nd, const uint32_t *dyn)
{
   uint32_t i;
   for (i = 0; i < n; i++)
   {
      int *used = hl_set_used(sets[i]);
      if (used)
         *used = frame_no_for_fence;
   }
   vkCmdBindDescriptorSets(cb, at, layout, first, n, sets, nd, dyn);
}

static VKAPI_ATTR void VKAPI_CALL hl_UpdateDescriptorSets(VkDevice d, uint32_t n,
      const VkWriteDescriptorSet *w, uint32_t nc, const VkCopyDescriptorSet *c)
{
   uint32_t i;
   for (i = 0; i < n; i++)
   {
      const int *used = hl_set_used(w[i].dstSet);
      if (in_run && used && frame_no_for_fence - *used < 2)
         sets_in_use++;
   }
   vkUpdateDescriptorSets(d, n, w, nc, c);
}

/* (the same handle again is another set) */
static VKAPI_ATTR VkResult VKAPI_CALL hl_AllocateDescriptorSets(VkDevice d,
      const VkDescriptorSetAllocateInfo *ai, VkDescriptorSet *sets)
{
   VkResult r = vkAllocateDescriptorSets(d, ai, sets);
   uint32_t i;
   for (i = 0; r == VK_SUCCESS && i < ai->descriptorSetCount; i++)
   {
      int *used = hl_set_used(sets[i]);
      if (used)
         *used = -100;
   }
   return r;
}

static VKAPI_ATTR PFN_vkVoidFunction VKAPI_CALL hl_GetDeviceProcAddr(VkDevice d,
      const char *name)
{
   if (!strcmp(name, "vkWaitForFences"))
      return (PFN_vkVoidFunction)hl_WaitForFences;
   if (!strcmp(name, "vkQueueWaitIdle"))
      return (PFN_vkVoidFunction)hl_QueueWaitIdle;
   if (!strcmp(name, "vkDeviceWaitIdle"))
      return (PFN_vkVoidFunction)hl_DeviceWaitIdle;
   if (!strcmp(name, "vkGetFenceStatus"))
      return (PFN_vkVoidFunction)hl_GetFenceStatus;
   if (!strcmp(name, "vkMapMemory"))
      return (PFN_vkVoidFunction)hl_MapMemory;
   if (!strcmp(name, "vkFreeMemory"))
      return (PFN_vkVoidFunction)hl_FreeMemory;
   if (!strcmp(name, "vkBindBufferMemory"))
      return (PFN_vkVoidFunction)hl_BindBufferMemory;
   if (!strcmp(name, "vkDestroyBuffer"))
      return (PFN_vkVoidFunction)hl_DestroyBuffer;
   if (!strcmp(name, "vkCmdCopyBufferToImage"))
      return (PFN_vkVoidFunction)hl_CmdCopyBufferToImage;
   if (!strcmp(name, "vkCmdCopyBuffer"))
      return (PFN_vkVoidFunction)hl_CmdCopyBuffer;
   if (!strcmp(name, "vkBeginCommandBuffer"))
      return (PFN_vkVoidFunction)hl_BeginCommandBuffer;
   if (!strcmp(name, "vkQueueSubmit"))
      return (PFN_vkVoidFunction)hl_QueueSubmit;
   if (!strcmp(name, "vkCmdBindDescriptorSets"))
      return (PFN_vkVoidFunction)hl_CmdBindDescriptorSets;
   if (!strcmp(name, "vkUpdateDescriptorSets"))
      return (PFN_vkVoidFunction)hl_UpdateDescriptorSets;
   if (!strcmp(name, "vkAllocateDescriptorSets"))
      return (PFN_vkVoidFunction)hl_AllocateDescriptorSets;
   return vkGetDeviceProcAddr(d, name);
}

static int vk_setup(int validation)
{
   VkApplicationInfo app;
   VkInstanceCreateInfo ici;
   VkDeviceCreateInfo dci;
   VkDeviceQueueCreateInfo qci;
   VkCommandPoolCreateInfo pci;
   VkPhysicalDeviceFeatures feats;
   uint32_t n = 1, nq = 0, i;
   VkQueueFamilyProperties qf[16];
   float prio = 1.0f;
   const char *layers[] = { "VK_LAYER_KHRONOS_validation" };
   const char *iexts[]  = { "VK_EXT_debug_utils" };

   memset(&app, 0, sizeof(app));
   app.sType = VK_STRUCTURE_TYPE_APPLICATION_INFO;
   app.apiVersion = VK_API_VERSION_1_1;
   memset(&ici, 0, sizeof(ici));
   ici.sType = VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO;
   ici.pApplicationInfo = &app;
   if (validation)
   {
      ici.enabledLayerCount = 1;
      ici.ppEnabledLayerNames = layers;
      ici.enabledExtensionCount = 1;
      ici.ppEnabledExtensionNames = iexts;
   }
   if (vkCreateInstance(&ici, NULL, &vk_inst) != VK_SUCCESS)
      return 0;
   if (validation)
   {
      VkDebugUtilsMessengerCreateInfoEXT mci;
      PFN_vkCreateDebugUtilsMessengerEXT f = (PFN_vkCreateDebugUtilsMessengerEXT)
         vkGetInstanceProcAddr(vk_inst, "vkCreateDebugUtilsMessengerEXT");
      memset(&mci, 0, sizeof(mci));
      mci.sType = VK_STRUCTURE_TYPE_DEBUG_UTILS_MESSENGER_CREATE_INFO_EXT;
      mci.messageSeverity = VK_DEBUG_UTILS_MESSAGE_SEVERITY_WARNING_BIT_EXT
                          | VK_DEBUG_UTILS_MESSAGE_SEVERITY_ERROR_BIT_EXT;
      mci.messageType = VK_DEBUG_UTILS_MESSAGE_TYPE_GENERAL_BIT_EXT
                      | VK_DEBUG_UTILS_MESSAGE_TYPE_VALIDATION_BIT_EXT;
      mci.pfnUserCallback = dbg_cb;
      if (f) f(vk_inst, &mci, NULL, &vk_dbg);
   }
   if (vkEnumeratePhysicalDevices(vk_inst, &n, &vk_gpu) < 0 || n == 0)
      return 0;
   nq = 16;
   vkGetPhysicalDeviceQueueFamilyProperties(vk_gpu, &nq, qf);
   for (i = 0; i < nq; i++)
      if ((qf[i].queueFlags & (VK_QUEUE_GRAPHICS_BIT | VK_QUEUE_COMPUTE_BIT))
            == (VK_QUEUE_GRAPHICS_BIT | VK_QUEUE_COMPUTE_BIT))
         break;
   if (i == nq)
      return 0;
   vk_qfam = i;
   memset(&qci, 0, sizeof(qci));
   qci.sType = VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO;
   qci.queueFamilyIndex = vk_qfam;
   qci.queueCount = 1;
   qci.pQueuePriorities = &prio;
   vkGetPhysicalDeviceFeatures(vk_gpu, &feats);
   memset(&dci, 0, sizeof(dci));
   dci.sType = VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO;
   dci.queueCreateInfoCount = 1;
   dci.pQueueCreateInfos = &qci;
   dci.pEnabledFeatures = &feats;
   if (vkCreateDevice(vk_gpu, &dci, NULL, &vk_dev) != VK_SUCCESS)
      return 0;
   vkGetDeviceQueue(vk_dev, vk_qfam, 0, &vk_q);
   memset(&pci, 0, sizeof(pci));
   pci.sType = VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO;
   pci.queueFamilyIndex = vk_qfam;
   pci.flags = VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT;
   vkCreateCommandPool(vk_dev, &pci, NULL, &vk_pool);

   memset(&vk_if, 0, sizeof(vk_if));
   vk_if.interface_type = RETRO_HW_RENDER_INTERFACE_VULKAN;
   vk_if.interface_version = RETRO_HW_RENDER_INTERFACE_VULKAN_VERSION;
   vk_if.handle = &vk_if;
   vk_if.instance = vk_inst;
   vk_if.gpu = vk_gpu;
   vk_if.device = vk_dev;
   vk_if.get_device_proc_addr = hl_GetDeviceProcAddr;
   vk_if.get_instance_proc_addr = vkGetInstanceProcAddr;
   vk_if.queue = vk_q;
   vk_if.queue_index = vk_qfam;
   vk_if.set_image = vk_set_image;
   vk_if.get_sync_index = vk_get_sync_index;
   vk_if.get_sync_index_mask = vk_get_sync_index_mask;
   vk_if.set_command_buffers = vk_set_command_buffers;
   vk_if.wait_sync_index = vk_wait_sync_index;
   vk_if.lock_queue = vk_lock_queue;
   vk_if.unlock_queue = vk_unlock_queue;
   vk_if.set_signal_semaphore = vk_set_signal_semaphore;
   return 1;
}

static void vk_teardown(void)
{
   vkDestroyCommandPool(vk_dev, vk_pool, NULL);
   vkDestroyDevice(vk_dev, NULL);
   if (vk_dbg)
   {
      PFN_vkDestroyDebugUtilsMessengerEXT f = (PFN_vkDestroyDebugUtilsMessengerEXT)
         vkGetInstanceProcAddr(vk_inst, "vkDestroyDebugUtilsMessengerEXT");
      if (f) f(vk_inst, vk_dbg, NULL);
      vk_dbg = VK_NULL_HANDLE;
   }
   vkDestroyInstance(vk_inst, NULL);
   vk_img_valid = 0;
   vk_nsems     = 0;
}

static uint32_t find_mem(uint32_t bits, VkMemoryPropertyFlags want)
{
   VkPhysicalDeviceMemoryProperties mp;
   uint32_t i;
   vkGetPhysicalDeviceMemoryProperties(vk_gpu, &mp);
   for (i = 0; i < mp.memoryTypeCount; i++)
      if ((bits & (1u << i)) && (mp.memoryTypes[i].propertyFlags & want) == want)
         return i;
   return 0;
}

static int should_dump(void)
{
   int i;
   if (dump_every && (tick % dump_every) == 0)
      return 1;
   for (i = 0; i < dump_count; i++)
      if (dump_list[i] == tick)
         return 1;
   return 0;
}

/* --near: is a frame to be written that this one leads up to? */
static int leads_to_dump(void)
{
   int i;
   if (dump_near < 0 || should_dump())
      return 1;
   for (i = 0; i < dump_count; i++)
      if (dump_list[i] >= tick && dump_list[i] - tick <= dump_near)
         return 1;
   return 0;
}

static uint64_t fnv(const uint8_t *p, size_t n, uint64_t h)
{
   size_t i;
   for (i = 0; i < n; i++) { h ^= p[i]; h *= 1099511628211ull; }
   return h;
}

static void write_ppm(const uint8_t *rgb, unsigned w, unsigned h)
{
   char path[1024];
   FILE *f;
   if (!(av_enable & 1))
      return;
   if (hash_file && in_run && !before_playing)
      fprintf(hash_file, "%d %016llx\n", tick,
            (unsigned long long)fnv(rgb, (size_t)w * h * 3, 1469598103934665603ull));
   if (!before_playing)
      frame_hash_acc = fnv(rgb, (size_t)w * h * 3, frame_hash_acc ? frame_hash_acc : 1469598103934665603ull);
   if (expect_backend)
   {
      size_t k, n = (size_t)w * h;
      for (last_lit = 0, k = 0; k < n; k++)
         if (rgb[k * 3] > 8 || rgb[k * 3 + 1] > 8 || rgb[k * 3 + 2] > 8)
            last_lit++;
      last_pixels = (unsigned)n;
      pictures++;
   }
   if (!should_dump())
      return;
   snprintf(path, sizeof(path), "%s_%05d.ppm", out_prefix, tick);
   f = fopen(path, "wb");
   if (!f) return;
   fprintf(f, "P6\n%u %u\n255\n", w, h);
   fwrite(rgb, 1, (size_t)w * h * 3, f);
   fclose(f);
}

static float half_float(unsigned hf)
{
   int e   = (int)((hf >> 10) & 31);
   float m = (float)(hf & 1023) / 1024.0f;
   float v = e ? (1.0f + m) * (float)pow(2.0, e - 15) : m * (float)pow(2.0, -14);
   return (hf & 0x8000) ? -v : v;
}

/* Wait for the core's submit and copy the image to host memory. */
static void vk_readback(unsigned w, unsigned h)
{
   VkBufferCreateInfo bci;
   VkBuffer buf;
   VkDeviceMemory mem;
   VkMemoryRequirements mr;
   VkMemoryAllocateInfo mai;
   VkCommandBufferAllocateInfo cai;
   VkCommandBuffer cb;
   VkCommandBufferBeginInfo cbi;
   VkImageMemoryBarrier b;
   VkBufferImageCopy reg;
   VkSubmitInfo si;
   VkPipelineStageFlags stages[8];
   VkFence fence;
   VkFenceCreateInfo fci;
   void *p;
   uint8_t *rgb;
   uint32_t i;
   VkImage image = vk_img.create_info.image;
   int bgr = (vk_img.create_info.format == VK_FORMAT_B8G8R8A8_UNORM
           || vk_img.create_info.format == VK_FORMAT_B8G8R8A8_SRGB);
   int need = should_dump() || 1;
   VkImageLayout layout = vk_img.image_layout;
   /* HL_SHOW_MOTION=S: the frames written are the motion vectors handed
    * to the upscaler, S grey levels to the pixel around mid grey, x in
    * red and y in green. */
   int show_mv = getenv("HL_SHOW_MOTION") && up_have_cur && up_cur_frame == frame_no;
   /* HL_SHOW_MASK: they are its mask of what light comes through */
   int show_mask = getenv("HL_SHOW_MASK") && up_have_cur && up_cur_frame == frame_no;

   /* HL_STUCK_SYNC: the frame is neither read nor waited for, and the
    * sync index stands still. */
   if (getenv("HL_STUCK_SYNC"))
   {
      vk_nsems = 0;
      return;
   }

   if (show_mask)
   {
      show_mv = 0;
      image   = (VkImage)(uintptr_t)up_cur.transparency_mask.image;
      layout  = (VkImageLayout)up_cur.transparency_mask.state;
   }
   if (show_mv)
   {
      image  = (VkImage)(uintptr_t)up_cur.motion_vectors.image;
      layout = (VkImageLayout)up_cur.motion_vectors.state;
   }

   memset(&cai, 0, sizeof(cai));
   cai.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO;
   cai.commandPool = vk_pool;
   cai.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY;
   cai.commandBufferCount = 1;
   vkAllocateCommandBuffers(vk_dev, &cai, &cb);

   memset(&bci, 0, sizeof(bci));
   bci.sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO;
   bci.size = (VkDeviceSize)w * h * 4;
   bci.usage = VK_BUFFER_USAGE_TRANSFER_DST_BIT;
   vkCreateBuffer(vk_dev, &bci, NULL, &buf);
   vkGetBufferMemoryRequirements(vk_dev, buf, &mr);
   memset(&mai, 0, sizeof(mai));
   mai.sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO;
   mai.allocationSize = mr.size;
   mai.memoryTypeIndex = find_mem(mr.memoryTypeBits,
         VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT);
   vkAllocateMemory(vk_dev, &mai, NULL, &mem);
   vkBindBufferMemory(vk_dev, buf, mem, 0);

   memset(&cbi, 0, sizeof(cbi));
   cbi.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO;
   vkBeginCommandBuffer(cb, &cbi);
   if (up_have_prev && getenv("HL_UPSCALE_TOGGLE") && frame_no - up_prev_frame <= 3)
   {
      VkImageMemoryBarrier t[2];
      memset(t, 0, sizeof(t));
      t[0].sType = t[1].sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER;
      t[0].srcQueueFamilyIndex = t[0].dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
      t[1].srcQueueFamilyIndex = t[1].dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
      t[0].oldLayout = t[0].newLayout = (VkImageLayout)up_prev.motion_vectors.state;
      t[0].image = (VkImage)(uintptr_t)up_prev.motion_vectors.image;
      t[0].subresourceRange.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
      t[0].subresourceRange.levelCount = t[0].subresourceRange.layerCount = 1;
      t[1].oldLayout = t[1].newLayout = (VkImageLayout)up_prev.depth.state;
      t[1].image = (VkImage)(uintptr_t)up_prev.depth.image;
      t[1].subresourceRange.aspectMask = VK_IMAGE_ASPECT_DEPTH_BIT;
      t[1].subresourceRange.levelCount = t[1].subresourceRange.layerCount = 1;
      vkCmdPipelineBarrier(cb, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT,
            VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, 0, 0, NULL, 0, NULL, 2, t);
   }
   memset(&b, 0, sizeof(b));
   b.sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER;
   b.srcAccessMask = 0;
   b.dstAccessMask = VK_ACCESS_TRANSFER_READ_BIT;
   b.oldLayout = layout;
   b.newLayout = VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL;
   b.srcQueueFamilyIndex = b.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
   b.image = image;
   b.subresourceRange.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
   b.subresourceRange.levelCount = 1;
   b.subresourceRange.layerCount = 1;
   vkCmdPipelineBarrier(cb, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT,
         VK_PIPELINE_STAGE_TRANSFER_BIT, 0, 0, NULL, 0, NULL, 1, &b);
   memset(&reg, 0, sizeof(reg));
   reg.imageSubresource.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
   reg.imageSubresource.layerCount = 1;
   reg.imageExtent.width = w;
   reg.imageExtent.height = h;
   reg.imageExtent.depth = 1;
   vkCmdCopyImageToBuffer(cb, image, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, buf, 1, &reg);
   b.srcAccessMask = VK_ACCESS_TRANSFER_READ_BIT;
   b.dstAccessMask = 0;
   b.oldLayout = VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL;
   b.newLayout = layout;
   vkCmdPipelineBarrier(cb, VK_PIPELINE_STAGE_TRANSFER_BIT,
         VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, 0, 0, NULL, 0, NULL, 1, &b);
   vkEndCommandBuffer(cb);

   for (i = 0; i < 8; i++)
      stages[i] = VK_PIPELINE_STAGE_ALL_COMMANDS_BIT;
   memset(&si, 0, sizeof(si));
   si.sType = VK_STRUCTURE_TYPE_SUBMIT_INFO;
   si.waitSemaphoreCount = vk_nsems;
   si.pWaitSemaphores = vk_sems;
   si.pWaitDstStageMask = stages;
   si.commandBufferCount = 1;
   si.pCommandBuffers = &cb;
   memset(&fci, 0, sizeof(fci));
   fci.sType = VK_STRUCTURE_TYPE_FENCE_CREATE_INFO;
   vkCreateFence(vk_dev, &fci, NULL, &fence);
   vkQueueSubmit(vk_q, 1, &si, fence);
   vkWaitForFences(vk_dev, 1, &fence, VK_TRUE, ~0ull);
   vk_nsems = 0;

   if (need)
   {
      const uint8_t *s;
      size_t n = (size_t)w * h, k;
      vkMapMemory(vk_dev, mem, 0, VK_WHOLE_SIZE, 0, &p);
      s = (const uint8_t *)p;
      rgb = (uint8_t *)malloc(n * 3);
      /* HL_SHOW_MOTION_RAW=1: the vectors in pixels, as the frontend
       * takes them (two floats a pixel, after mv_scale), beside the
       * picture, for a script to check. */
      if (show_mv && getenv("HL_SHOW_MOTION_RAW") && should_dump())
      {
         char path[1024];
         FILE *f;
         snprintf(path, sizeof(path), "%s_%05d.mv", out_prefix, frame_no);
         f = fopen(path, "wb");
         if (f)
         {
            for (k = 0; k < n * 2; k++)
            {
               float v = half_float(s[k * 2] | (s[k * 2 + 1] << 8))
                       * (k & 1 ? up_cur.mv_scale_y : up_cur.mv_scale_x);
               fwrite(&v, 4, 1, f);
            }
            fclose(f);
         }
      }
      for (k = 0; show_mv && k < n; k++)
      {
         /* R16G16_SFLOAT */
         float scale = (float)atof(getenv("HL_SHOW_MOTION"));
         int c;
         for (c = 0; c < 2; c++)
         {
            unsigned hf = s[k * 4 + c * 2] | (s[k * 4 + c * 2 + 1] << 8);
            float g = 128.0f + half_float(hf) * scale
                    * (c ? up_cur.mv_scale_y : up_cur.mv_scale_x);
            rgb[k * 3 + c] = (uint8_t)(g < 0.0f ? 0 : g > 255.0f ? 255 : g);
         }
         rgb[k * 3 + 2] = 128;
      }
      if (show_mask && should_dump())
      {
         char path[1024];
         FILE *f;
         snprintf(path, sizeof(path), "%s_%05d.mask", out_prefix, frame_no);
         f = fopen(path, "wb");
         if (f)
         {
            fwrite(s, 1, n, f);
            fclose(f);
         }
      }
      for (k = 0; show_mask && k < n; k++)
         rgb[k * 3] = rgb[k * 3 + 1] = rgb[k * 3 + 2] = s[k];
      for (k = 0; !show_mv && !show_mask && k < n; k++)
      {
         rgb[k * 3 + 0] = s[k * 4 + (bgr ? 2 : 0)];
         rgb[k * 3 + 1] = s[k * 4 + 1];
         rgb[k * 3 + 2] = s[k * 4 + (bgr ? 0 : 2)];
      }
      write_ppm(rgb, w, h);
      free(rgb);
      vkUnmapMemory(vk_dev, mem);
   }
   vkDestroyFence(vk_dev, fence, NULL);
   vkFreeCommandBuffers(vk_dev, vk_pool, 1, &cb);
   vkDestroyBuffer(vk_dev, buf, NULL);
   vkFreeMemory(vk_dev, mem, NULL);
   if (!getenv("HL_STUCK_SYNC"))
      vk_sync_index = (vk_sync_index + 1) % 3;
}

#ifdef HAVE_DEKO3D
/* A Switch frontend: three images in flight, each waited for when its turn
 * comes round.  What it was handed is read as the callback comes. */
#define DK_INDICES 3
static struct retro_hw_render_interface_deko3d dk_if;
static struct { DkImage image; DkFence fence; unsigned w, h; int have; } dk_shown;
static uint32_t dk_index;

static void dk_set_image(void *h, const struct retro_deko3d_image *image, const DkFence *fence)
{
   (void)h;
   dk_shown.have = image != NULL;
   if (!image)
      return;
   dk_shown.image = *image->image;
   dk_shown.w     = image->width;
   dk_shown.h     = image->height;
   if (fence)
      dk_shown.fence = *fence;
}
static uint32_t dk_get_sync_index(void *h) { (void)h; return dk_index; }
static uint32_t dk_get_sync_index_mask(void *h) { (void)h; return (1u << DK_INDICES) - 1; }
static void dk_wait_sync_index(void *h)
{
   (void)h;
   waits_in_run += in_run;
}

static int dk_setup(void)
{
   DkDeviceMaker dm;
   dkDeviceMakerDefaults(&dm);
   dm.flags = DkDeviceFlags_DepthZeroToOne | DkDeviceFlags_OriginUpperLeft;
   dk_if.interface_type      = RETRO_HW_RENDER_INTERFACE_DEKO3D;
   dk_if.interface_version   = RETRO_HW_RENDER_INTERFACE_DEKO3D_VERSION;
   dk_if.device              = dkDeviceCreate(&dm);
   dk_if.set_image           = dk_set_image;
   dk_if.get_sync_index      = dk_get_sync_index;
   dk_if.get_sync_index_mask = dk_get_sync_index_mask;
   dk_if.wait_sync_index     = dk_wait_sync_index;
   return dk_if.device != NULL;
}

static void dk_readback(unsigned w, unsigned h)
{
   static DkFence before;
   static int have_before;
   size_t n = (size_t)w * h, k;
   uint8_t *px;
   int was_in_run = in_run;
   in_run = 0;                  /* what is waited for here, the core does not */
   if (getenv("HL_STUCK_SYNC"))
   {
      /* the GPU is a frame behind, and the index stands still */
      if (have_before)
         dkFenceWait(&before, -1);
      before      = dk_shown.fence;
      have_before = 1;
      in_run      = was_in_run;
      return;
   }
   in_run = was_in_run;
   if (!dk_shown.have || dk_shown.w != w || dk_shown.h != h)
      return;
   px = (uint8_t *)malloc(n * 4);
   in_run = 0;
   if (px && !mock_read_image(&dk_shown.image, &dk_shown.fence, w, h, px))
   {
      for (k = 0; k < n; k++)
         memmove(px + k * 3, px + k * 4, 3);
      in_run = was_in_run;
      write_ppm(px, w, h);
   }
   in_run = was_in_run;
   free(px);
   dk_index = (dk_index + 1) % DK_INDICES;
}

/* The core's looks at its fences come here first. */
DkResult dkFenceWait(DkFence *fence, int64_t ns)
{
   static DkResult (*next)(DkFence *, int64_t);
   const char *e = getenv("HL_BUSY_FENCE");
   if (!next)
      *(void **)&next = dlsym(RTLD_NEXT, "dkFenceWait");
   if (in_run && ns)
      waits_in_run++;
   if (in_run && e && atoi(e) > 0 && frame_no_for_fence % atoi(e) < 3)
   {
      busy_answers++;
      return DkResult_Timeout;
   }
   return next(fence, ns);
}
#endif

#ifdef HAVE_METAL
/* A Mac frontend: it keeps the texture it was handed and draws from it on
 * the queue the core rendered on, three frames in flight. */
#define MT_INDICES 3
typedef unsigned long mt_uint;
typedef struct { mt_uint width, height, depth; } mt_size_t;
typedef struct { mt_uint x, y, z; } mt_origin_t;
static struct retro_hw_render_interface_metal mt_if;
static id       mt_dev, mt_queue, mt_texture, mt_readback;
static mt_uint  mt_readback_size;
static unsigned mt_index, mt_own_waits;
static void   (*mt_msg)(void) = (void (*)(void))objc_msgSend;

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
static unsigned mt_get_sync_index_mask(void *h) { (void)h; return (1u << MT_INDICES) - 1; }
static void mt_wait_sync_index(void *h) { (void)h; waits_in_run += in_run; }

/* The core's looks at its command buffers come here first. */
static int mt_busy(void)
{
   const char *e = getenv("HL_BUSY_FENCE");
   if (in_run && e && atoi(e) > 0 && frame_no_for_fence % atoi(e) < 3)
   {
      busy_answers++;
      return 1;
   }
   return 0;
}

static int mt_setup(void)
{
   mtlsim_busy = mt_busy;
   if (!(mt_dev = MTLCreateSystemDefaultDevice()) || !(mt_queue = mt_send(mt_dev, "newCommandQueue")))
      return 0;
   mt_if.interface_type      = RETRO_HW_RENDER_INTERFACE_METAL;
   mt_if.interface_version   = RETRO_HW_RENDER_INTERFACE_METAL_VERSION;
   mt_if.handle              = &mt_if;
   mt_if.device              = mt_dev;
   mt_if.command_queue       = mt_queue;
   mt_if.set_texture         = mt_set_texture;
   mt_if.get_sync_index      = mt_get_sync_index;
   mt_if.get_sync_index_mask = mt_get_sync_index_mask;
   mt_if.wait_sync_index     = mt_wait_sync_index;
   return 1;
}

/* The picture as the frontend draws it: a copy on the core's queue,
 * waited for. */
static void mt_readback_frame(unsigned w, unsigned h)
{
   mt_origin_t zero;
   mt_size_t size;
   id pool, cmd, blit;
   const uint8_t *px;
   uint8_t *rgb;
   size_t n = (size_t)w * h, k;

   if (getenv("HL_STUCK_SYNC"))
   {
      /* the GPU is a frame behind, and the index stands still */
      mtlsim_advance(mt_queue, 1);
      return;
   }
   if (!mt_texture)
      return;
   pool = mt_send((id)objc_getClass("NSAutoreleasePool"), "new");
   if (   ((mt_uint (*)(id, SEL))mt_msg)(mt_texture, sel_registerName("width")) < w
       || ((mt_uint (*)(id, SEL))mt_msg)(mt_texture, sel_registerName("height")) < h
       || ((mt_uint (*)(id, SEL))mt_msg)(mt_texture, sel_registerName("pixelFormat")) != 70)
   {
      mtlsim_error("the core's texture is smaller than its frame, or not RGBA8");
      mt_send(pool, "drain");
      return;
   }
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
   mt_own_waits++;
   mt_send(cmd, "waitUntilCompleted");
   px  = (const uint8_t *)mt_send(mt_readback, "contents");
   rgb = (uint8_t *)malloc(n * 3);
   if (rgb)
   {
      for (k = 0; k < n; k++)
         memcpy(rgb + k * 3, px + k * 4, 3);
      write_ppm(rgb, w, h);
      free(rgb);
   }
   mt_send(pool, "drain");
   mt_index = (mt_index + 1) % MT_INDICES;
}
#endif

static void video_cb(const void *data, unsigned w, unsigned h, size_t pitch)
{
   uint8_t *rgb;
   unsigned x, y;
   up_take_inputs();
   if (!data)
      return;
   if (data == RETRO_HW_FRAME_BUFFER_VALID && want_gl)
   {
      gl_readback(w, h);
      return;
   }
#ifdef HAVE_METAL
   if (data == RETRO_HW_FRAME_BUFFER_VALID && want_mtl)
   {
      mt_readback_frame(w, h);
      return;
   }
#endif
#ifdef HAVE_DEKO3D
   if (data == RETRO_HW_FRAME_BUFFER_VALID && want_dk)
   {
      dk_readback(w, h);
      return;
   }
#endif
   if (data == RETRO_HW_FRAME_BUFFER_VALID)
   {
      if (hw_active && vk_img_valid)
         vk_readback(w, h);
      return;
   }
   rgb = (uint8_t *)malloc((size_t)w * h * 3);
   for (y = 0; y < h; y++)
   {
      const uint8_t *row = (const uint8_t *)data + y * pitch;
      uint8_t *o = rgb + (size_t)y * w * 3;
      if (pixfmt == RETRO_PIXEL_FORMAT_XRGB8888)
      {
         const uint32_t *s = (const uint32_t *)row;
         for (x = 0; x < w; x++)
         {
            o[x*3+0] = (s[x] >> 16) & 0xff;
            o[x*3+1] = (s[x] >> 8) & 0xff;
            o[x*3+2] = s[x] & 0xff;
         }
      }
      else
      {
         const uint16_t *s = (const uint16_t *)row;
         for (x = 0; x < w; x++)
         {
            unsigned r = (s[x] >> 11) & 0x1f, g = (s[x] >> 5) & 0x3f, b = s[x] & 0x1f;
            o[x*3+0] = (r << 3) | (r >> 2);
            o[x*3+1] = (g << 2) | (g >> 4);
            o[x*3+2] = (b << 3) | (b >> 2);
         }
      }
   }
   write_ppm(rgb, w, h);
   free(rgb);
}

/* --wav FILE: what the core plays, as a 16 bit stereo WAV; with
 * --float-audio the frontend offers the float callback, as RetroArch
 * does, and the WAV is written from that. */
/* --expect-audio fails the run when nothing was heard, or when any
 * sample sat at full scale: a mix that is clamped there crackles. */
static FILE *wav_file;
static int   want_float_audio, expect_audio;
static unsigned long wav_frames, audio_frames, audio_heard, audio_full;
/* --expect-quiet-audio DB also fails the run when the audio's level over
 * the whole of it (RMS, in dB of full scale) is above DB: a scene whose
 * sounds are all far off has to sound it. */
static double audio_power, audio_level_max = 1.0;
/* --expect-smooth also fails the run on a step: a jump from one sample
 * to the next of more than 4% of full scale that is over six times the
 * change before it and after it, which a wave does not do and a voice
 * cut off square does.  Counted on the left channel. */
static int  expect_smooth;
static long step_prev, step_d1, step_d2;	/* last sample, last two changes */
static unsigned long audio_steps;
static void audio_step_check(long v)
{
   long d = v - step_prev, a1 = labs(step_d1), a0 = labs(step_d2), a2 = labs(d);
   if (a1 > 1311 && a1 > 6 * a0 && a1 > 6 * a2)
      audio_steps++;
   step_d2   = step_d1;
   step_d1   = d;
   step_prev = v;
}
/* HL_AUDIO_LUMPY=1: a frontend that has no room for audio two frames in
 * every fifty and says so by taking none, and takes whatever it is
 * offered the rest of the time.  A core loses nothing to it if it offers
 * again what was not taken. */
static int    audio_lumpy;
static double audio_per_frame;
static size_t audio_take(size_t f)
{
   return (audio_lumpy && frame_no_for_fence % 50 < 2) ? 0 : f;
}
static void audio_sample(int16_t l, int16_t r) { (void)l; (void)r; }
static size_t audio_batch(const int16_t *d, size_t f)
{
   size_t i;
   if (before_playing)
      return f;
   f = audio_take(f);
   for (i = 0; i < f * 2; i++)
   {
      if (d[i])
         audio_heard++;
      if (d[i] >= 32767 || d[i] <= -32767)
         audio_full++;
      audio_power += (double)d[i] * (double)d[i] * (1.0 / (32768.0 * 32768.0));
      if (!(i & 1))
         audio_step_check(d[i]);
   }
   audio_frames += (unsigned long)f;
   if (wav_file)
   {
      fwrite(d, 4, f, wav_file);
      wav_frames += (unsigned long)f;
   }
   return f;
}
static size_t audio_batch_float(const float *d, size_t f)
{
   size_t i;
   if (before_playing)
      return f;
   f = audio_take(f);
   for (i = 0; i < f * 2; i++)
   {
      float v = d[i] * 32767.0f;
      int16_t o = (int16_t)(v > 32767.0f ? 32767 : v < -32768.0f ? -32768 : (int)v);
      if (d[i] != 0.0f)
         audio_heard++;
      if (!(d[i] < 0.99997f && d[i] > -0.99997f))
         audio_full++;
      audio_power += (double)d[i] * (double)d[i];
      if (!(i & 1))
         audio_step_check(o);
      if (wav_file)
         fwrite(&o, 2, 1, wav_file);
   }
   audio_frames += (unsigned long)f;
   if (wav_file)
      wav_frames += (unsigned long)f;
   return f;
}
static void wav_header(FILE *f, unsigned rate, unsigned long frames)
{
   unsigned char h[44];
   unsigned long bytes = frames * 4;
   memcpy(h, "RIFF", 4); memcpy(h + 8, "WAVEfmt ", 8); memcpy(h + 36, "data", 4);
#define LE32(o, v) do { h[o] = (v) & 255; h[o+1] = ((v) >> 8) & 255; h[o+2] = ((v) >> 16) & 255; h[o+3] = ((v) >> 24) & 255; } while (0)
   LE32(4, bytes + 36); LE32(16, 16); h[20] = 1; h[21] = 0; h[22] = 2; h[23] = 0;
   LE32(24, rate); LE32(28, rate * 4); h[32] = 4; h[33] = 0; h[34] = 16; h[35] = 0;
   LE32(40, bytes);
#undef LE32
   fseek(f, 0, SEEK_SET);
   fwrite(h, 1, 44, f);
}
static void input_poll(void) {}
static int16_t input_state(unsigned p, unsigned d, unsigned i, unsigned id)
{
   int k;
   (void)i;
   if (!p && d == RETRO_DEVICE_JOYPAD)
      for (k = 0; k < hold_count; k++)
         if (hold_id[k] == (int)id && tick >= hold_from[k] && tick < hold_to[k])
            return 1;
   return 0;
}

static bool env_cb(unsigned cmd, void *data)
{
   switch (cmd)
   {
      case RETRO_ENVIRONMENT_GET_LOG_INTERFACE:
         ((struct retro_log_callback *)data)->log = log_printf;
         return true;
      case RETRO_ENVIRONMENT_SET_PIXEL_FORMAT:
         pixfmt = *(const enum retro_pixel_format *)data;
         return true;
      case RETRO_ENVIRONMENT_GET_SYSTEM_DIRECTORY:
         *(const char **)data = sys_dir;
         return true;
      case RETRO_ENVIRONMENT_GET_SAVE_DIRECTORY:
         *(const char **)data = before_playing ? before_save : save_dir;
         return true;
      case RETRO_ENVIRONMENT_SET_CORE_OPTIONS_DISPLAY:
      {
         const struct retro_core_option_display *d = (const struct retro_core_option_display *)data;
         if (d && d->key && !strcmp(d->key, "tyrquake_resolution"))
            resolution_option_visible = d->visible ? 1 : 0;
         return true;
      }
      case RETRO_ENVIRONMENT_GET_AUDIO_SAMPLE_BATCH_FLOAT:
         if (!want_float_audio)
            return false;
         ((struct retro_audio_sample_float_callback *)data)->batch = audio_batch_float;
         return true;
      case RETRO_ENVIRONMENT_GET_VARIABLE:
      {
         struct retro_variable *v = (struct retro_variable *)data;
         int i;
         if (before_playing && before_opt && !strncmp(before_opt, v->key, strlen(v->key))
               && before_opt[strlen(v->key)] == '=')
         {
            v->value = before_opt + strlen(v->key) + 1;
            return true;
         }
         for (i = 0; i < opt_count; i++)
            if (!strcmp(opt_key[i], v->key))
            {
               v->value = opt_val[i];
               return true;
            }
         v->value = NULL;
         return false;
      }
      case RETRO_ENVIRONMENT_GET_VARIABLE_UPDATE:
         *(bool *)data = false;
         return true;
      case RETRO_ENVIRONMENT_GET_PREFERRED_HW_RENDER:
         *(unsigned *)data = want_vulkan ? RETRO_HW_CONTEXT_VULKAN
            : want_dk ? RETRO_HW_CONTEXT_DEKO3D
            : want_mtl ? RETRO_HW_CONTEXT_METAL
            : want_gl == 2 ? RETRO_HW_CONTEXT_OPENGL_CORE : want_gl ? RETRO_HW_CONTEXT_OPENGL : RETRO_HW_CONTEXT_NONE;
         return true;
      case RETRO_ENVIRONMENT_SET_HW_RENDER:
      {
         struct retro_hw_render_callback *cb = (struct retro_hw_render_callback *)data;
         if (want_gl)
         {
            if (want_gl == 2 && cb->context_type != RETRO_HW_CONTEXT_OPENGL_CORE) return false;
            if (want_gl == 1 && cb->context_type != RETRO_HW_CONTEXT_OPENGL) return false;
            cb->get_current_framebuffer = gl_get_fbo;
            cb->get_proc_address = gl_get_proc;
            hw = *cb;
            hw_active = 1;
            return true;
         }
         if (cb->context_type != (want_dk ? RETRO_HW_CONTEXT_DEKO3D
                  : want_mtl ? RETRO_HW_CONTEXT_METAL : RETRO_HW_CONTEXT_VULKAN)
               || (!want_vulkan && !want_dk && !want_mtl))
            return false;
         hw = *cb;
         hw_active = 1;
         return true;
      }
      case RETRO_ENVIRONMENT_GET_HW_RENDER_INTERFACE:
         if (!hw_active || want_gl)
            return false;
#ifdef HAVE_DEKO3D
         if (want_dk)
         {
            *(const struct retro_hw_render_interface **)data =
               (const struct retro_hw_render_interface *)&dk_if;
            return true;
         }
#endif
#ifdef HAVE_METAL
         if (want_mtl)
         {
            *(const struct retro_hw_render_interface **)data =
               (const struct retro_hw_render_interface *)&mt_if;
            return true;
         }
#endif
         *(const struct retro_hw_render_interface **)data =
            (const struct retro_hw_render_interface *)&vk_if;
         return true;
      case RETRO_ENVIRONMENT_GET_HW_RENDER_UPSCALER_INTERFACE:
         if (!up_w || !hw_active || !vk_dev)
            return false;
         *(const struct retro_hw_render_upscaler_interface **)data = &up_if;
         return true;
      case RETRO_ENVIRONMENT_GET_AUDIO_VIDEO_ENABLE:
         *(int *)data = av_enable;
         return true;
      case RETRO_ENVIRONMENT_GET_CAN_DUPE:
         *(bool *)data = true;
         return true;
      default:
         return false;
   }
}

#define SYM(n) do { *(void **)&core.n = dlsym(h, "retro_" #n); \
   if (!core.n) { fprintf(stderr, "missing retro_" #n "\n"); return 1; } } while (0)

static double now_us(void)
{
   struct timespec t;
   clock_gettime(CLOCK_MONOTONIC, &t);
   return t.tv_sec * 1e6 + t.tv_nsec * 1e-3;
}

static void *read_file(const char *path, size_t *size)
{
   void *p = NULL;
   FILE *f = fopen(path, "rb");
   if (!f)
      return NULL;
   fseek(f, 0, SEEK_END);
   *size = (size_t)ftell(f);
   fseek(f, 0, SEEK_SET);
   p = malloc(*size + 1);
   if (fread(p, 1, *size, f) != *size)
      *size = 0;
   fclose(f);
   return p;
}

/* The sockets that are open in this process (where /proc says so) */
static int sockets_open(void)
{
   int n = 0;
#ifdef __linux__
   int fd;
   for (fd = 0; fd < 1024; fd++)
   {
      char path[64], what[64];
      ssize_t len;
      snprintf(path, sizeof(path), "/proc/self/fd/%d", fd);
      len = readlink(path, what, sizeof(what) - 1);
      if (len > 7 && !strncmp(what, "socket:", 7))
         n++;
   }
#endif
   return n;
}

int main(int argc, char **argv)
{
   const char *before[8];
   int before_count = 0, sockets;
   int lose = 0, reset_at = -1, run_ahead = 0, state_check = 0, state_times = 0, refused = 0, k;
   int save_at = -1, load_at = -1;
   const char *save_path = NULL, *load_path = NULL;
   char each_prefix[512] = "";
   int each_at = 0, each_count = 0, each_ok = 0, each_gap = 2;
   unsigned char *state_a = NULL, *state_b = NULL;
   size_t state_size;
   double us_save = 0, us_load = 0;
   unsigned n_save = 0, n_load = 0;
   int tick_ahead = 0, state_bad = 0;
   void *h;
   struct retro_game_info gi;
   struct retro_system_av_info av;
   const char *corepath = NULL, *content = NULL;
   int frames = 60, i, validation = 0;

   for (i = 1; i < argc; i++)
   {
      if (!strcmp(argv[i], "--frames") && i + 1 < argc) frames = atoi(argv[++i]);
      else if (!strcmp(argv[i], "--out") && i + 1 < argc) out_prefix = argv[++i];
      else if (!strcmp(argv[i], "--every") && i + 1 < argc) dump_every = atoi(argv[++i]);
      else if (!strcmp(argv[i], "--near") && i + 1 < argc) dump_near = atoi(argv[++i]);
      else if (!strcmp(argv[i], "--sys") && i + 1 < argc) sys_dir = argv[++i];
      else if (!strcmp(argv[i], "--save") && i + 1 < argc) save_dir = argv[++i];
      else if (!strcmp(argv[i], "--vulkan")) want_vulkan = 1;
      else if (!strcmp(argv[i], "--gl")) want_gl = 1;
#ifdef HAVE_DEKO3D
      else if (!strcmp(argv[i], "--deko3d")) want_dk = 1;
#endif
#ifdef HAVE_METAL
      else if (!strcmp(argv[i], "--metal")) want_mtl = 1;
#endif
      else if (!strcmp(argv[i], "--upscale") && i + 1 < argc) sscanf(argv[++i], "%ux%u", &up_w, &up_h);
      else if (!strcmp(argv[i], "--glcore")) want_gl = 2;
      else if (!strcmp(argv[i], "--validate")) validation = 1;
      else if (!strcmp(argv[i], "--float-audio")) want_float_audio = 1;
      else if (!strcmp(argv[i], "--expect-audio")) expect_audio = 1;
      else if (!strcmp(argv[i], "--expect-quiet-audio") && i + 1 < argc)
      {
         expect_audio    = 1;
         audio_level_max = atof(argv[++i]);
      }
      else if (!strcmp(argv[i], "--expect-smooth")) expect_audio = expect_smooth = 1;
      else if (!strcmp(argv[i], "--wav") && i + 1 < argc)
      {
         wav_file = fopen(argv[++i], "wb");
         if (wav_file)
            wav_header(wav_file, 0, 0);
      }
      else if (!strcmp(argv[i], "--expect") && i + 1 < argc) expect_backend = argv[++i];
      else if (!strcmp(argv[i], "--quiet")) quiet = 1;
      else if (!strcmp(argv[i], "--before-opt") && i + 1 < argc) before_opt = argv[++i];
      else if (!strcmp(argv[i], "--before") && i + 1 < argc && before_count < 8) before[before_count++] = argv[++i];
      else if (!strcmp(argv[i], "--run-ahead") && i + 1 < argc) run_ahead = atoi(argv[++i]);
      else if (!strcmp(argv[i], "--state-check") && i + 1 < argc) state_check = atoi(argv[++i]);
      else if (!strcmp(argv[i], "--state-times")) state_times = 1;
      else if (!strcmp(argv[i], "--reset") && i + 1 < argc) reset_at = atoi(argv[++i]);
      else if (!strcmp(argv[i], "--lose") && i + 1 < argc) lose = atoi(argv[++i]);
      else if (!strcmp(argv[i], "--load-each") && i + 1 < argc)
         sscanf(argv[++i], "%d:%511[^:]:%d:%d", &each_at, each_prefix, &each_count, &each_gap);
      else if (!strcmp(argv[i], "--hashes") && i + 1 < argc) hash_file = fopen(argv[++i], "w");
      else if ((!strcmp(argv[i], "--save-state") || !strcmp(argv[i], "--load-state")) && i + 1 < argc)
      {
         const char *colon = strchr(argv[i + 1], ':');
         if (!colon) { fprintf(stderr, "%s N:FILE\n", argv[i]); return 2; }
         if (argv[i][2] == 's') { save_at = atoi(argv[i + 1]); save_path = colon + 1; }
         else { load_at = atoi(argv[i + 1]); load_path = colon + 1; }
         i++;
      }
      else if (!strcmp(argv[i], "--hold") && i + 1 < argc && hold_count < MAX_HOLDS)
      {
         if (sscanf(argv[++i], "%d:%d:%d", &hold_id[hold_count], &hold_from[hold_count], &hold_to[hold_count]) == 3)
            hold_count++;
      }
      else if (!strcmp(argv[i], "--dump") && i + 1 < argc)
      {
         char *s = argv[++i];
         while (*s && dump_count < 256)
         {
            dump_list[dump_count++] = (int)strtol(s, &s, 10);
            if (*s == ',') s++;
         }
      }
      else if (!strcmp(argv[i], "--opt") && i + 1 < argc)
      {
         char *eq = strchr(argv[++i], '=');
         if (eq && opt_count < MAX_OPTS)
         {
            *eq = 0;
            opt_key[opt_count] = argv[i];
            opt_val[opt_count++] = eq + 1;
         }
      }
      else if (!corepath) corepath = argv[i];
      else if (!content) content = argv[i];
   }
   if (!corepath || !content)
   {
      fprintf(stderr, "usage: headless core.so content [--frames N] [--dump a,b] [--every N] [--out prefix] [--vulkan] [--validate] [--opt k=v]\n");
      return 2;
   }
   h = dlopen(corepath, RTLD_NOW);
   if (!h) { fprintf(stderr, "dlopen: %s\n", dlerror()); return 1; }
   SYM(init); SYM(deinit); SYM(run); SYM(load_game); SYM(unload_game);
   SYM(set_environment); SYM(set_video_refresh); SYM(set_audio_sample);
   SYM(set_audio_sample_batch); SYM(set_input_poll); SYM(set_input_state);
   SYM(get_system_av_info); SYM(serialize_size); SYM(serialize); SYM(unserialize); SYM(reset);

   if (want_vulkan && !vk_setup(validation))
   {
      fprintf(stderr, "vulkan setup failed\n");
      return 1;
   }
#ifdef HAVE_DEKO3D
   if (want_dk && !dk_setup())
      return 1;
#endif
#ifdef HAVE_METAL
   if (want_mtl && !mt_setup())
      return 1;
#endif
   if (want_gl && !gl_setup(want_gl == 2))
   {
      fprintf(stderr, "gl setup failed\n");
      return 1;
   }
   core.set_environment(env_cb);
   core.set_video_refresh(video_cb);
   core.set_audio_sample(audio_sample);
   core.set_audio_sample_batch(audio_batch);
   core.set_input_poll(input_poll);
   core.set_input_state(input_state);
   sockets = sockets_open();
   snprintf(before_save, sizeof(before_save), "%s_before", save_dir);
   before_playing = 1;
   for (i = 0; i < before_count; i++)
   {
      const char *file = strchr(before[i], ':');
      core.init();
      memset(&gi, 0, sizeof(gi));
      gi.path = file ? file + 1 : before[i];
      if (!core.load_game(&gi))
      {
         core.deinit();
         hw_active = 0;
         continue;
      }
      core.get_system_av_info(&av);
      if (hw_active && hw.context_reset)
         hw.context_reset();
      av_enable = 3;
      for (k = 0; k < atoi(before[i]); k++)
         core.run();
      if (hw_active)
      {
         if (want_vulkan)
            vkDeviceWaitIdle(vk_dev);
         if (hw.context_destroy)
            hw.context_destroy();
      }
      core.unload_game();
      core.deinit();
      hw_active = 0;
   }
   before_playing = 0;
   core.init();
   memset(&gi, 0, sizeof(gi));
   gi.path = content;
   if (!core.load_game(&gi)) { fprintf(stderr, "load_game failed\n"); return 1; }
   core.get_system_av_info(&av);
   if (hw_active && hw.context_reset)
      hw.context_reset();
   state_size = core.serialize_size();
   state_a    = (unsigned char *)calloc(1, state_size + 1);
   state_b    = (unsigned char *)calloc(1, state_size + 1);
   audio_lumpy     = getenv("HL_AUDIO_LUMPY") != NULL;
   audio_per_frame = av.timing.sample_rate / av.timing.fps;
   for (frame_no = 0; frame_no < frames; frame_no++)
   {
      frame_no_for_fence = frame_no;
      if (lose && hw_active && frame_no && !(frame_no % lose) && (want_vulkan || want_gl))
      {
         if (want_vulkan)
            vkDeviceWaitIdle(vk_dev);
         if (hw.context_destroy)
            hw.context_destroy();
         if (want_vulkan)
            vk_teardown();
         else
         {
            eglMakeCurrent(egl_dpy, EGL_NO_SURFACE, EGL_NO_SURFACE, EGL_NO_CONTEXT);
            eglDestroyContext(egl_dpy, egl_ctx);
         }
         if (want_vulkan ? !vk_setup(validation) : !gl_setup(want_gl == 2))
            return 1;
         hw.context_reset();
      }
      if (frame_no == load_at)
      {
         /* its last eight bytes are ours: the frame it was saved after */
         size_t size = 0;
         unsigned char *p = (unsigned char *)read_file(load_path, &size);
         bool ok = p && size > 8 && core.unserialize(p, size - 8);
         printf("state loaded: %s\n", ok ? "yes" : "no");
         if (ok)
            tick_ahead = (p[size - 8] | p[size - 7] << 8 | p[size - 6] << 16) + 1 - frame_no;
         free(p);
      }
      if (each_count && frame_no >= each_at && each_gap > 0
            && !((frame_no - each_at) % each_gap)
            && (frame_no - each_at) / each_gap < each_count)
      {
         char path[600];
         size_t size = 0;
         void *p;
         snprintf(path, sizeof(path), "%s%03d", each_prefix, (frame_no - each_at) / each_gap);
         p = read_file(path, &size);
         if (p && core.unserialize(p, size))
            each_ok++;
         free(p);
      }
      if (frame_no == reset_at)
         core.reset();
      tick      = frame_no + tick_ahead;
      av_enable = run_ahead || !leads_to_dump() ? 2 : 3;
      in_run    = 1;
      core.run();
      in_run    = 0;
      if (run_ahead)
      {
         double t = now_us();
         bool saved = core.serialize(state_a, state_size);
         us_save += now_us() - t; n_save++;
         if (!saved)
            refused++;
         for (k = 1; k <= run_ahead; k++)
         {
            tick++;
            av_enable = k == run_ahead ? 1 : 0;
            in_run    = 1;
            core.run();
            in_run    = 0;
         }
         t = now_us();
         if (saved && !core.unserialize(state_a, state_size))
            refused++;
         us_load += now_us() - t; n_load++;
      }
      if (state_check && !(frame_no % state_check))
      {
         if (!core.serialize(state_a, state_size)
               || !core.unserialize(state_a, state_size)
               || !core.serialize(state_b, state_size))
            refused++;
         else if (memcmp(state_a, state_b, state_size))
         {
            size_t at = 0;
            while (state_a[at] == state_b[at])
               at++;
            fprintf(stderr, "frame %d: the state differs from itself at byte %lu\n",
                  frame_no, (unsigned long)at);
            state_bad++;
         }
      }
      if (frame_no == save_at)
      {
         FILE *f = fopen(save_path, "wb");
         unsigned char mark[8] = { 0 };
         mark[0] = (unsigned char)tick;
         mark[1] = (unsigned char)(tick >> 8);
         mark[2] = (unsigned char)(tick >> 16);
         if (!f || !core.serialize(state_a, state_size))
            refused++;
         else
         {
            fwrite(state_a, 1, state_size, f);
            fwrite(mark, 1, 8, f);
         }
         if (f) fclose(f);
      }
   }
   if (state_times && n_save && n_load)
      printf("state %lu bytes, %d used, save %.0f us, load %.0f us\n",
            (unsigned long)state_size, ((int *)(void *)state_a)[2],
            us_save / n_save, us_load / n_load);
   if (each_count)
      printf("damaged states loaded %d of %d\n", each_ok, each_count);
   if (hash_file)
      fclose(hash_file);
   if (state_check || run_ahead)
      printf("states refused %d, different %d\n", refused, state_bad);
   resolution_option_at_end = resolution_option_visible;	/* (unloading shows it again) */
   if (wav_file)
   {
      wav_header(wav_file, (unsigned)av.timing.sample_rate, wav_frames);
      fclose(wav_file);
   }
   printf("hash %016llx frames %d validation_errors %d\n",
         (unsigned long long)frame_hash_acc, frames, vk_validation_errors);
   if (up_w)
      printf("upscaler inputs %u bad %u resets %u\n", up_calls, up_bad, up_resets);
   if (hw_active && (want_gl || want_dk || want_mtl))
   {
      if (hw.context_destroy)
         hw.context_destroy();
   }
   else if (hw_active)
   {
      vkDeviceWaitIdle(vk_dev);
      if (hw.context_destroy)
         hw.context_destroy();
   }
   core.unload_game();
   core.deinit();
   if (sockets_open() > sockets)
   {
      fprintf(stderr, "the core left a socket open\n");
      return 13;
   }
#ifdef HAVE_METAL
   if (want_mtl)
   {
      /* the GPU gets to the end of what it was given */
      mtlsim_advance(mt_queue, 0);
      if (mt_texture)
         mtlsim_error("the core's texture is still the frontend's after its context went");
      mt_release(&mt_texture);
      mt_release(&mt_readback);
      if (mtlsim_waits != mt_own_waits)
         waits_in_run += mtlsim_waits - mt_own_waits;
      /* the device and the queue are ours */
      if (mtlsim_alive() != 2)
         mtlsim_error("%u objects were never let go of", mtlsim_alive() - 2);
      printf("metal: %u triangles drawn, %u draws in a frame at most, %u errors\n",
            mtlsim_triangles, mtlsim_most_draws, mtlsim_errors);
      if (mtlsim_errors)
         return 3;
   }
#endif
#ifdef HAVE_DEKO3D
   if (want_dk)
   {
      dkDeviceDestroy(dk_if.device);
      mock_print_counts();
      if (mock_errors())
         return 3;
   }
#endif
   if (want_vulkan)
      vk_teardown();
   if (vk_validation_errors)
      return 3;
   if (refused || state_bad)
      return 10;
   if (expect_audio)
   {
      printf("audio frames %lu, samples heard %lu, at full scale %lu, steps %lu\n",
            audio_frames, audio_heard, audio_full, audio_steps);
      if (audio_lumpy && (double)audio_frames < audio_per_frame * (frames - 4))
      {
         fprintf(stderr, "audio: %lu frames taken of %.0f made\n", audio_frames,
               audio_per_frame * frames);
         return 7;
      }
      if (expect_smooth && audio_steps)
      {
         fprintf(stderr, "audio: steps\n");
         return 7;
      }
      if (audio_level_max < 1.0 && audio_frames)
      {
         double db = 10.0 * log10(audio_power / (2.0 * (double)audio_frames) + 1e-30);
         printf("audio level %.1f dB\n", db);
         if (db > audio_level_max)
         {
            fprintf(stderr, "audio: level %.1f dB, over %.1f\n", db, audio_level_max);
            return 7;
         }
      }
      if (!audio_heard || audio_full)
      {
         fprintf(stderr, "audio: %s\n", audio_heard ? "samples at full scale" : "silence");
         return 7;
      }
   }
   if (expect_backend)
   {
      if (!expect_seen)
      {
         fprintf(stderr, "expected the %s backend, it did not come up\n", expect_backend);
         return 4;
      }
      if (waits_in_run)
      {
         fprintf(stderr, "the core waited for the GPU %u times during play\n",
               waits_in_run);
         return 9;
      }
      if (sets_in_use)
      {
         fprintf(stderr, "a descriptor set was written to %u times while a frame could read it\n",
               sets_in_use);
         return 11;
      }
      if (getenv("HL_MOST_PICTURES") && whole_pictures > (unsigned)atoi(getenv("HL_MOST_PICTURES")))
      {
         fprintf(stderr, "%u pictures were drawn by the CPU\n", whole_pictures);
         return 13;
      }
      if (copies_changed)
      {
         fprintf(stderr, "%u of %u copies were from memory written to before the GPU was done\n",
               copies_changed, copies_seen);
         return 12;
      }
      if (getenv("HL_BUSY_FENCE") && !busy_answers)
      {
         fprintf(stderr, "the core never asked whether the GPU was done\n");
         return 9;
      }
      if (up_w && (up_bad || !up_calls == !getenv("HL_UPSCALE_LEAST")))
      {
         fprintf(stderr, "upscaler: %u calls, %u refused\n", up_calls, up_bad);
         return 5;
      }
      /* The resolution option is the upscaler's to decide while it
       * takes the frames, and is hidden then; but the compute renderer's
       * picture is as large as the option says. */
      if (!getenv("HL_UPSCALE_TOGGLE") && !getenv("HL_STUCK_SYNC")
            && resolution_option_at_end == (up_w && up_calls && !strstr(expect_backend, "compute") ? 1 : 0))
      {
         fprintf(stderr, "resolution option %s with the upscaler %s\n",
               resolution_option_at_end ? "shown" : "hidden", up_w ? "on" : "off");
         return 8;
      }
      if (!getenv("HL_STUCK_SYNC") && (!pictures || last_lit < last_pixels / 8))
      {
         fprintf(stderr, "no picture: %u frames read, %u of %u pixels lit in the last\n",
               pictures, last_lit, last_pixels);
         return 6;
      }
   }
   return 0;
}
