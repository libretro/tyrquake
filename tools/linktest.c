/* linktest - two to four instances of the core on one link cable.
 *
 * The frontend's side of RETRO_ENVIRONMENT_GET_LINK_INTERFACE is
 * libretro-common's link bus, the one RetroArch hosts.  The consoles are
 * the same core loaded once each, each from its own content directory
 * (so each has an autoexec.cfg of its own), all on one cable and run
 * frame about.  Console 0 is the first content file named, and so on.
 *
 *   linktest tyrquake_libretro.so host/id1/pak0.pak join/id1/pak0.pak \
 *            [third/id1/pak0.pak [fourth/id1/pak0.pak]] \
 *            [--frames N] [--expect-game] [--dump PREFIX] [--pad C:FRAME:ID]...
 *            [--unplug FRAME] [--replug FRAME] [--expect-quiet]
 *            [--verbose] [--trace]
 *
 * --expect-game fails the run unless, over its last second, every console
 * sent unreliable game datagrams: the host sends those only to a client
 * it has spawned (and must have sent each of them its share), and a
 * client only once it is in the game.
 * Every run fails if an advance after the first frame's has to wait for
 * the peer (the core would stand still in retro_run), and on any breach
 * the bus counts.
 *
 * --unplug pulls the cable after frame FRAME and --replug puts it back.
 * --expect-quiet fails the run if a game datagram went over the cable in
 * its last second (and takes --expect-game back): a game that was cut
 * off must not carry on by itself when the cable is back.
 *
 * --verbose shows the cores' logs, each line with its console's number.
 * --loss PERCENT loses datagrams, --lag FRAMES brings each so much later:
 * what a network does and a cable does not.
 * --damage SEED changes bytes in one datagram of sixteen on the way: nobody
 * may crash or stop (a console may leave the game over it).
 * --opt KEY=VALUE sets a core option on every console.
 * --dump writes each console's last frame as PREFIX0.ppm and PREFIX1.ppm.
 * --pad presses joypad button ID on console C for two frames from FRAME,
 * to walk the built-in menu.  --rate C:FPS sets console C's frame rate
 * option; the consoles are kept level in emulated time.  --unplug and
 * --replug move console 0's end of the cable.
 *
 * --ahead N runs every frame as a frontend's run-ahead does: heard, then N
 * more, of which the last is seen, and back to where the first ended.
 * --again N goes back, every 40th frame, to where the consoles were N frames
 * before, runs those again, and fails if anybody shows anything else.
 * --save FRAME:FILE and --load FRAME:FILE: the whole session, to another
 * run; the first writes each console's state as FILE.0 and FILE.1 too.
 * --moves has the players do something else every 20 frames.
 * --hashes FILE: what each console showed, and played, and in which frame.
 *
 * Build:
 *   cc -O1 -o linktest tools/linktest.c libretro-common/link/link_bus.c \
 *      -Ilibretro-common/include -ldl
 */
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <dlfcn.h>
#include <ucontext.h>
#include <unistd.h>

#include <libretro.h>
#include <link/link_bus.h>

#define CONSOLES 4   /* at most */
static unsigned nc = 2;
#define MAX_PADS 64

struct core
{
   void *dl;
   void (*init)(void);
   void (*deinit)(void);
   void (*run)(void);
   bool (*load_game)(const struct retro_game_info *);
   void (*unload_game)(void);
   void (*get_system_av_info)(struct retro_system_av_info *);
   void (*set_environment)(retro_environment_t);
   void (*set_video_refresh)(retro_video_refresh_t);
   void (*set_audio_sample)(retro_audio_sample_t);
   void (*set_audio_sample_batch)(retro_audio_sample_batch_t);
   void (*set_input_poll)(retro_input_poll_t);
   void (*set_input_state)(retro_input_state_t);
   size_t (*serialize_size)(void);
   bool (*serialize)(void *, size_t);
   bool (*unserialize)(const void *, size_t);
   unsigned picture, sound;   /* sums of what the frame showed and played */
   char dir[1024];
   unsigned short *frame;
   unsigned fw, fh;
};

static struct core cores[CONSOLES];
static int av_enable = 3;  /* the frame is seen (1), and heard (2) */
static bool moves;
static int held_frame;     /* whose buttons are held */
static link_bus_t *bus;
static int quiet = 1;
static unsigned running;   /* the console that is run now */
static int trace;
static int frame_no;
static unsigned would_block;
static struct { int console, frame, id; } pads[MAX_PADS];
static int num_pads;
static const char *opts[16];       /* core options, "key=value" */
static int num_opts;
static unsigned parked;
/* Each console's frame rate and where it stands in emulated time, in
 * 1/14400 s */
static unsigned fps[CONSOLES] = { 60, 60, 60, 60 };
static char rate_text[CONSOLES][16];
static unsigned long long now[CONSOLES];
static unsigned long frames_run[CONSOLES];
#define TIME_UNITS 14400

/* Each console runs on a stack of its own, as under a frontend: an
 * advance the bus cannot grant yet hands the thread back, and the
 * console is carried on once its peer has moved. */
#define AT_EDGE 0
#define BLOCKED 1
#define STACK_SIZE (8u << 20)
static ucontext_t sched_ctx, console_ctx[CONSOLES];
static int state[CONSOLES];
static struct retro_link_wait *const *blocked_w[CONSOLES];
static unsigned blocked_n[CONSOLES];

static void console_main(int c)
{
   for (;;)
   {
      link_bus_frame_start(bus, (unsigned)c);
      cores[c].run();
      link_bus_frame_end(bus, (unsigned)c);
      now[c] += TIME_UNITS / fps[c];
      frames_run[c]++;
      state[c] = AT_EDGE;
      swapcontext(&console_ctx[c], &sched_ctx);
   }
}

static void park(unsigned c, struct retro_link_wait *const *w, unsigned n)
{
   parked++;
   while (!link_bus_grantable(bus, c, w, n))
   {
      state[c]     = BLOCKED;
      blocked_w[c] = w;
      blocked_n[c] = n;
      swapcontext(&console_ctx[c], &sched_ctx);
   }
   state[c] = AT_EDGE;
}

/* Runs the consoles until console 0 has made one more frame and the
 * others are level with it in emulated time.  False if none can move. */
static bool step(void)
{
   unsigned long target = frames_run[0] + 1;
   for (;;)
   {
      unsigned c;
      int pick = -1, behind = -1;
      bool done = frames_run[0] >= target, stuck = false;
      for (c = 0; c < nc; c++)
      {
         if (state[c] != AT_EDGE || now[c] < now[0])
            done = false;
         if (state[c] == BLOCKED)
         {
            if (pick < 0 && link_bus_grantable(bus, c, blocked_w[c], blocked_n[c]))
               pick = (int)c;
            else
               stuck = true;
         }
         else if (behind < 0 || now[c] < now[behind])
            behind = (int)c;
      }
      if (done)
         return true;
      /* Otherwise the console at its edge that is furthest behind starts
       * a frame: because it is behind, or it is console 0 with a frame
       * still to make, or another waits for somebody to move. */
      if (pick < 0 && behind >= 0
            && (stuck || now[behind] < now[0]
               || (behind == 0 && frames_run[0] < target)))
         pick = behind;
      if (pick < 0 && state[0] == AT_EDGE && frames_run[0] < target)
         pick = 0;
      if (pick < 0)
         return false;
      running = (unsigned)pick;
      swapcontext(&sched_ctx, &console_ctx[pick]);
   }
}

static void log_printf(enum retro_log_level level, const char *fmt, ...)
{
   static int begins = 1;
   char line[2048];
   va_list ap;
   if (quiet && level < RETRO_LOG_ERROR)
      return;
   va_start(ap, fmt);
   vsnprintf(line, sizeof(line), fmt, ap);
   va_end(ap);
   fprintf(stderr, begins ? "%u: %s" : "%.0u%s", running, line);
   begins = !line[0] || line[strlen(line) - 1] == '\n';
}

/* The link interface, one set of entries for each console */
static retro_link_port_t *lk_attach(unsigned c, unsigned port, const char *id, uint64_t rate)
{
   return link_bus_attach(bus, c, port, id, rate);
}

static uint64_t lk_advance(unsigned c, retro_link_port_t *h, uint64_t local,
      uint64_t safe, uint64_t request, uint32_t *wake)
{
   struct retro_link_wait w, *list[1];
   w.handle       = h;
   w.local_tick   = local;
   w.safe_tick    = safe;
   w.request_tick = request;
   w.grant        = 0;
   w.wake_flags   = wake ? RETRO_LINK_WAKE_MESSAGE : RETRO_LINK_WAKE_NONE;
   list[0]        = &w;
   link_bus_publish(bus, c, list, 1);
   if (!link_bus_grantable(bus, c, list, 1))
      park(c, list, 1);
   link_bus_grant(bus, c, list, 1);
   if (wake)
      *wake = w.wake_flags;
   return w.grant;
}

static void lk_advance_multi(unsigned c, struct retro_link_wait *const *w, unsigned n)
{
   link_bus_publish(bus, c, w, n);
   if (!link_bus_grantable(bus, c, w, n))
      park(c, w, n);
   link_bus_grant(bus, c, w, n);
}

/* A datagram on its way, damaged now and then: a few bytes behind the
 * header, which says how long it is and is checked by itself. */
static unsigned damage, damage_seed;
/* and one that is lost, or late by so many of the sender's frames */
static unsigned loss, loss_seed = 1, lag;
/* what each console sent in frames that stand, and of it the unreliable game
 * datagrams, counted over the tail */
static unsigned long game[CONSOLES], sent[CONSOLES];
static bool taken_back;
static int frames = 600;

static void count_sent(unsigned c, unsigned to, uint64_t t, const unsigned char *b, size_t l)
{
   if (taken_back)
      return;
   sent[c]++;
   if (l < 8)
      return;
   if (trace)
      printf("frame %d: %u -> %d, %u bytes, stamp %llu: %02x%02x %02x%02x %02x%02x%02x%02x\n",
            frame_no, c, (int)to, (unsigned)l, (unsigned long long)t,
            b[0], b[1], b[2], b[3], b[4], b[5], b[6], b[7]);
   /* header: two ports, then Quake's length and flags, big-endian; 0x0010
    * in the flags is an unreliable datagram */
   if (frame_no >= frames - 60 && b[4] == 0x00 && b[5] == 0x10)
      game[c]++;
}

static bool send_damaged(unsigned c, retro_link_port_t *h, uint64_t t, unsigned to,
      const void *b, size_t l)
{
   static unsigned char copy[65536];
   int k;
   count_sent(c, to, t, (const unsigned char *)b, l);
   if (loss && ((loss_seed = loss_seed * 1103515245u + 12345u) >> 16) % 100 < loss)
      return true;
   t += lag;       /* (a tick is a frame) */
   if (!damage || l < 12 || l > sizeof(copy)
         || (damage_seed = damage_seed * 1103515245u + 12345u) >> 16 & (damage - 1))
      return link_bus_send(bus, c, h, t, to, b, l);
   memcpy(copy, b, l);
   for (k = 0; k < 3; k++)
   {
      damage_seed = damage_seed * 1103515245u + 12345u;
      copy[8 + (damage_seed >> 8) % (l - 8)] = (unsigned char)(damage_seed >> 3);
   }
   return link_bus_send(bus, c, h, t, to, copy, l);
}

#define LINK_ENTRIES(C) \
static retro_link_port_t *RETRO_CALLCONV attach##C(unsigned p, const char *id, uint64_t r) { return lk_attach(C, p, id, r); } \
static void RETRO_CALLCONV detach##C(retro_link_port_t *h) { link_bus_detach(bus, C, h); } \
static int RETRO_CALLCONV peers##C(retro_link_port_t *h, unsigned *n) { return link_bus_peers(bus, C, h, n); } \
static bool RETRO_CALLCONV send##C(retro_link_port_t *h, uint64_t t, unsigned to, const void *b, size_t l) { return send_damaged(C, h, t, to, b, l); } \
static bool RETRO_CALLCONV recv##C(retro_link_port_t *h, uint64_t *t, unsigned *f, void *b, size_t *l) { return link_bus_recv(bus, C, h, t, f, b, l); } \
static const void *RETRO_CALLCONV peek##C(retro_link_port_t *h, uint64_t *t, unsigned *f, size_t *l) { return link_bus_peek(bus, C, h, t, f, l); } \
static uint64_t RETRO_CALLCONV advance##C(retro_link_port_t *h, uint64_t a, uint64_t s, uint64_t r, uint32_t *w) { return lk_advance(C, h, a, s, r, w); } \
static void RETRO_CALLCONV multi##C(struct retro_link_wait *const *w, unsigned n) { lk_advance_multi(C, w, n); } \
static void link_fill##C(struct retro_link_interface *i) \
{ \
   link_bus_set_ports(bus, C, i->ports); \
   i->interface_version = RETRO_LINK_INTERFACE_VERSION; \
   i->attach = attach##C; i->detach = detach##C; i->peers = peers##C; \
   i->send_msg = send##C; i->recv_msg = recv##C; i->advance = advance##C; \
   i->advance_multi = multi##C; i->peek = peek##C; \
}
LINK_ENTRIES(0)
LINK_ENTRIES(1)
LINK_ENTRIES(2)
LINK_ENTRIES(3)
static void (*const link_fill[CONSOLES])(struct retro_link_interface *) =
   { link_fill0, link_fill1, link_fill2, link_fill3 };

static bool env_common(unsigned c, unsigned cmd, void *data)
{
   switch (cmd)
   {
      case RETRO_ENVIRONMENT_GET_AUDIO_VIDEO_ENABLE:
         *(int *)data = av_enable;
         return true;
      case RETRO_ENVIRONMENT_GET_LOG_INTERFACE:
         ((struct retro_log_callback *)data)->log = log_printf;
         return true;
      case RETRO_ENVIRONMENT_SET_PIXEL_FORMAT:
         return *(const enum retro_pixel_format *)data == RETRO_PIXEL_FORMAT_RGB565;
      case RETRO_ENVIRONMENT_GET_SYSTEM_DIRECTORY:
      case RETRO_ENVIRONMENT_GET_SAVE_DIRECTORY:
         *(const char **)data = cores[c].dir;
         return true;
      case RETRO_ENVIRONMENT_GET_VARIABLE:
      {
         struct retro_variable *v = (struct retro_variable *)data;
         int i;
         if (rate_text[c][0] && !strcmp(v->key, "tyrquake_framerate"))
         {
            v->value = rate_text[c];
            return true;
         }
         for (i = 0; i < num_opts; i++)
         {
            const size_t n = strlen(v->key);
            if (!strncmp(opts[i], v->key, n) && opts[i][n] == '=')
            {
               v->value = opts[i] + n + 1;
               return true;
            }
         }
         v->value = NULL;
         return false;
      }
      case RETRO_ENVIRONMENT_GET_VARIABLE_UPDATE:
         *(bool *)data = false;
         return true;
      case RETRO_ENVIRONMENT_GET_LINK_INTERFACE:
      {
         struct retro_link_interface *i = (struct retro_link_interface *)data;
         if (!i || !i->interface_version)
            return false;
         link_fill[c](i);
         return true;
      }
   }
   return false;
}

static unsigned sum(const void *data, size_t shorts)
{
   const unsigned short *p = (const unsigned short *)data;
   unsigned h = 2166136261u;
   while (shorts--)
      h = (h ^ *p++) * 16777619u;
   return h;
}

static void video_common(unsigned c, const void *data, unsigned w, unsigned h, size_t pitch)
{
   unsigned y;
   struct core *k = &cores[c];
   if (!data || !w || !h)
      return;
   if (w != k->fw || h != k->fh)
   {
      free(k->frame);
      k->frame = (unsigned short *)malloc((size_t)w * h * 2);
      k->fw    = w;
      k->fh    = h;
   }
   for (y = 0; y < h; y++)
      memcpy(k->frame + (size_t)y * w, (const char *)data + y * pitch, (size_t)w * 2);
   k->picture = sum(k->frame, (size_t)w * h);
}

static int16_t input_common(unsigned c, unsigned port, unsigned device, unsigned index, unsigned id)
{
   int i;
   (void)index;
   if (port || device != RETRO_DEVICE_JOYPAD)
      return 0;
   for (i = 0; i < num_pads; i++)
      if (pads[i].console == (int)c && pads[i].id == (int)id
            && held_frame >= pads[i].frame && held_frame < pads[i].frame + 2)
         return 1;
   /* (forward, a turn, a shot, a jump: each console its own) */
   if (moves && held_frame >= 120)
   {
      static const int does[4] = { RETRO_DEVICE_ID_JOYPAD_UP, RETRO_DEVICE_ID_JOYPAD_LEFT,
         RETRO_DEVICE_ID_JOYPAD_R2, RETRO_DEVICE_ID_JOYPAD_RIGHT };
      return does[(held_frame / 20 + c) & 3] == (int)id;
   }
   return 0;
}

static void audio_sample(int16_t l, int16_t r) { (void)l; (void)r; }
static size_t audio_batch(const int16_t *d, size_t n)
{
   cores[running].sound = sum(d, n * 2);
   return n;
}
static void input_poll(void) { }

#define CORE_ENTRIES(C) \
static bool RETRO_CALLCONV env##C(unsigned cmd, void *data) { return env_common(C, cmd, data); } \
static void RETRO_CALLCONV video##C(const void *d, unsigned w, unsigned h, size_t p) { video_common(C, d, w, h, p); } \
static int16_t RETRO_CALLCONV input##C(unsigned p, unsigned d, unsigned i, unsigned id) { return input_common(C, p, d, i, id); }
CORE_ENTRIES(0)
CORE_ENTRIES(1)
CORE_ENTRIES(2)
CORE_ENTRIES(3)
static const retro_environment_t envs[CONSOLES]     = { env0, env1, env2, env3 };
static const retro_video_refresh_t videos[CONSOLES] = { video0, video1, video2, video3 };
static const retro_input_state_t inputs[CONSOLES]   = { input0, input1, input2, input3 };

static void *sym(struct core *k, const char *name)
{
   void *p = dlsym(k->dl, name);
   if (!p)
   {
      fprintf(stderr, "%s missing\n", name);
      exit(2);
   }
   return p;
}

/* The same file opened twice is one instance: every console after the
 * first loads a copy. */
static int core_open(struct core *k, const char *path, int copy)
{
   char tmp[1024];
   if (copy)
   {
      FILE *in, *out;
      char buf[65536];
      size_t n;
      /* (a name of its own: the loader knows a library by its path) */
      snprintf(tmp, sizeof(tmp), "/tmp/linktest_%ld_%d.so", (long)getpid(), copy);
      in  = fopen(path, "rb");
      out = fopen(tmp, "wb");
      if (!in || !out)
         return 0;
      while ((n = fread(buf, 1, sizeof(buf), in)) > 0)
         fwrite(buf, 1, n, out);
      fclose(in);
      fclose(out);
      path = tmp;
   }
   k->dl = dlopen(path, RTLD_NOW | RTLD_LOCAL);
   if (copy)
      remove(tmp);
   if (!k->dl)
   {
      fprintf(stderr, "%s\n", dlerror());
      return 0;
   }
   *(void **)&k->init                   = sym(k, "retro_init");
   *(void **)&k->deinit                 = sym(k, "retro_deinit");
   *(void **)&k->run                    = sym(k, "retro_run");
   *(void **)&k->load_game              = sym(k, "retro_load_game");
   *(void **)&k->unload_game            = sym(k, "retro_unload_game");
   *(void **)&k->get_system_av_info     = sym(k, "retro_get_system_av_info");
   *(void **)&k->set_environment        = sym(k, "retro_set_environment");
   *(void **)&k->set_video_refresh      = sym(k, "retro_set_video_refresh");
   *(void **)&k->set_audio_sample       = sym(k, "retro_set_audio_sample");
   *(void **)&k->set_audio_sample_batch = sym(k, "retro_set_audio_sample_batch");
   *(void **)&k->set_input_poll         = sym(k, "retro_set_input_poll");
   *(void **)&k->set_input_state        = sym(k, "retro_set_input_state");
   *(void **)&k->serialize_size         = sym(k, "retro_serialize_size");
   *(void **)&k->serialize              = sym(k, "retro_serialize");
   *(void **)&k->unserialize            = sym(k, "retro_unserialize");
   return 1;
}

static void dump(const struct core *k, const char *prefix, unsigned c)
{
   char name[1024];
   FILE *f;
   unsigned i;
   if (!k->frame)
      return;
   snprintf(name, sizeof(name), "%s%u.ppm", prefix, c);
   f = fopen(name, "wb");
   if (!f)
      return;
   fprintf(f, "P6\n%u %u\n255\n", k->fw, k->fh);
   for (i = 0; i < k->fw * k->fh; i++)
   {
      unsigned v = k->frame[i];
      unsigned char rgb[3];
      rgb[0] = (unsigned char)(((v >> 11) & 31) * 255 / 31);
      rgb[1] = (unsigned char)(((v >> 5) & 63) * 255 / 63);
      rgb[2] = (unsigned char)((v & 31) * 255 / 31);
      fwrite(rgb, 1, 3, f);
   }
   fclose(f);
}

/* The session: every console, and what is on the cable */
struct session
{
   void *core[CONSOLES], *cable;
   size_t size[CONSOLES], cable_size, cable_room;
   unsigned long long now[CONSOLES];
   unsigned long frames_run[CONSOLES];
};

static bool session_save(struct session *s)
{
   unsigned c;
   memcpy(s->now, now, sizeof(now));
   memcpy(s->frames_run, frames_run, sizeof(frames_run));
   s->cable_size = link_bus_save_size(bus);
   if (s->cable_size > s->cable_room)
      s->cable = realloc(s->cable, s->cable_room = s->cable_size * 2);
   if (!s->cable || !link_bus_save(bus, s->cable, s->cable_size))
   {
      fprintf(stderr, "frame %d: the cable is not saved\n", frame_no);
      return false;
   }
   for (c = 0; c < nc; c++)
   {
      s->size[c] = cores[c].serialize_size();
      if (!s->core[c])
         s->core[c] = malloc(s->size[c]);
      if (!s->core[c] || !cores[c].serialize(s->core[c], s->size[c]))
      {
         fprintf(stderr, "frame %d: console %u has no state\n", frame_no, c);
         return false;
      }
   }
   return true;
}

static bool session_load(const struct session *s)
{
   unsigned c;
   if (!link_bus_load(bus, s->cable, s->cable_size))
   {
      fprintf(stderr, "frame %d: the cable is not loaded\n", frame_no);
      return false;
   }
   memcpy(now, s->now, sizeof(now));
   memcpy(frames_run, s->frames_run, sizeof(frames_run));
   for (c = 0; c < nc; c++)
   {
      running = c;
      if (!cores[c].unserialize(s->core[c], s->size[c]))
      {
         fprintf(stderr, "frame %d: console %u does not load its state\n", frame_no, c);
         return false;
      }
   }
   return true;
}

static bool session_file(struct session *s, const char *name, bool out)
{
   FILE *f = fopen(name, out ? "wb" : "rb");
   unsigned c;
   bool ok = f != NULL;
#define PART(p, n) (ok = ok && (out ? fwrite(p, 1, n, f) : fread(p, 1, n, f)) == (n))
   PART(s->now, sizeof(now));
   PART(s->frames_run, sizeof(frames_run));
   PART(&s->cable_size, sizeof(s->cable_size));
   if (ok && !out)
      s->cable = malloc(s->cable_size);
   PART(s->cable, s->cable_size);
   for (c = 0; c < nc; c++)
   {
      PART(&s->size[c], sizeof(s->size[c]));
      if (ok && !out)
         s->core[c] = malloc(s->size[c]);
      PART(s->core[c], s->size[c]);
   }
#undef PART
   if (f)
      fclose(f);
   if (!ok)
      fprintf(stderr, "%s: no session\n", name);
   return ok;
}

/* ...and each console's own, as FILE.0 and on */
static bool session_parts(const struct session *s, const char *name)
{
   char part[1024];
   unsigned c;
   for (c = 0; c < nc; c++)
   {
      FILE *f;
      bool ok;
      snprintf(part, sizeof(part), "%s.%u", name, c);
      f  = fopen(part, "wb");
      ok = f && fwrite(s->core[c], 1, s->size[c], f) == s->size[c];
      if (f)
         fclose(f);
      if (!ok)
         return false;
   }
   return true;
}

/* One frame for whoever counts them; false where nobody can move */
static int ahead, again, again_done;
static const char *dump_prefix;
static bool step_all(void)
{
   static struct session s;
   unsigned heard[CONSOLES];
   int i;
   held_frame = frame_no;
   if (!ahead)
      return step();
   av_enable = 2;
   if (!step() || !session_save(&s))
      return false;
   for (i = 0; i < (int)nc; i++)
      heard[i] = cores[i].sound;
   taken_back = true;
   for (i = 1; i <= ahead; i++)
   {
      av_enable = i == ahead;
      if (!step())
         return false;
   }
   for (i = 0; i < (int)nc; i++)
      cores[i].sound = heard[i];
   av_enable  = 3;
   taken_back = false;
   return session_load(&s);
}

/* Goes back over the last frames, and compares */
static bool run_again(void)
{
   static struct session s;
   static unsigned was[256][CONSOLES];
   int i, turn;
   unsigned c;
   if (!session_save(&s))
      return false;
   taken_back = true;
   for (turn = 0; turn < 2; turn++)
   {
      for (i = 0; i < again && i < 256; i++)
      {
         held_frame = frame_no + 1 + i;
         for (c = 0; c < nc; c++)
            cores[c].picture = 0;
         if (!step())
            return false;
         for (c = 0; c < nc; c++)
         {
            if (!turn)
               was[i][c] = cores[c].picture;
            else if (was[i][c] != cores[c].picture)
            {
               fprintf(stderr, "console %u, %d frames on from the state of frame %d: another picture\n",
                     c, i + 1, frame_no);
               if (dump_prefix)
                  dump(&cores[c], dump_prefix, c);
               return false;
            }
         }
      }
      if (!session_load(&s))
         return false;
   }
   taken_back = false;
   again_done++;
   return true;
}

int main(int argc, char **argv)
{
   int save_at = -1, load_at = -1;
   const char *save_to = NULL, *load_from = NULL;
   FILE *hashes = NULL;
   const char *paks[CONSOLES];
   int expect_game = 0, expect_quiet = 0, unplug = -1, replug = -1, i, rc = 0, rates_differ;
   unsigned c;
   struct link_bus_counts counts;
   struct retro_system_av_info av;

   if (argc < 4)
   {
      fprintf(stderr, "usage: linktest core.so host/id1/pak0.pak join/id1/pak0.pak [third [fourth]] "
            "[--frames N] [--expect-game] [--unplug FRAME] [--replug FRAME] [--expect-quiet] [--dump PREFIX] [--pad C:FRAME:ID] [--rate C:FPS] [--verbose] [--trace]\n");
      return 2;
   }
   paks[0] = argv[2];
   paks[1] = argv[3];
   for (i = 4; i < argc && nc < CONSOLES && strncmp(argv[i], "--", 2); i++)
      paks[nc++] = argv[i];
   for (; i < argc; i++)
   {
      if (!strcmp(argv[i], "--frames") && i + 1 < argc) frames = atoi(argv[++i]);
      else if (!strcmp(argv[i], "--expect-game")) expect_game = 1;
      else if (!strcmp(argv[i], "--expect-quiet")) { expect_quiet = 1; expect_game = 0; }
      else if (!strcmp(argv[i], "--unplug") && i + 1 < argc) unplug = atoi(argv[++i]);
      else if (!strcmp(argv[i], "--replug") && i + 1 < argc) replug = atoi(argv[++i]);
      else if (!strcmp(argv[i], "--verbose")) quiet = 0;
      else if (!strcmp(argv[i], "--moves")) moves = true;
      else if (!strcmp(argv[i], "--ahead") && i + 1 < argc) ahead = atoi(argv[++i]);
      else if (!strcmp(argv[i], "--again") && i + 1 < argc) again = atoi(argv[++i]);
      else if (!strcmp(argv[i], "--hashes") && i + 1 < argc) hashes = fopen(argv[++i], "w");
      else if ((!strcmp(argv[i], "--save") || !strcmp(argv[i], "--load")) && i + 1 < argc)
      {
         const char *file = strchr(argv[i + 1], ':');
         if (!file)
            return 2;
         if (argv[i][2] == 's')
         {
            save_at = atoi(argv[i + 1]);
            save_to = file + 1;
         }
         else
         {
            load_at   = atoi(argv[i + 1]);
            load_from = file + 1;
         }
         i++;
      }
      else if (!strcmp(argv[i], "--trace")) trace = 1;
      else if (!strcmp(argv[i], "--dump") && i + 1 < argc) dump_prefix = argv[++i];
      else if (!strcmp(argv[i], "--rate") && i + 1 < argc)
      {
         int rc_, rr;
         if (sscanf(argv[++i], "%d:%d", &rc_, &rr) == 2
               && rc_ >= 0 && rc_ < CONSOLES && rr > 0)
         {
            fps[rc_] = (unsigned)rr;
            snprintf(rate_text[rc_], sizeof(rate_text[rc_]), "%d", rr);
         }
      }
      else if (!strcmp(argv[i], "--loss") && i + 1 < argc) loss = (unsigned)atoi(argv[++i]);
      else if (!strcmp(argv[i], "--lag") && i + 1 < argc) lag = (unsigned)atoi(argv[++i]);
      else if (!strcmp(argv[i], "--damage") && i + 1 < argc)
      {
         damage_seed = (unsigned)atoi(argv[++i]);
         damage      = 16;
      }
      else if (!strcmp(argv[i], "--opt") && i + 1 < argc && num_opts < 16) opts[num_opts++] = argv[++i];
      else if (!strcmp(argv[i], "--pad") && i + 1 < argc && num_pads < MAX_PADS)
      {
         if (sscanf(argv[++i], "%d:%d:%d", &pads[num_pads].console,
                  &pads[num_pads].frame, &pads[num_pads].id) == 3)
            num_pads++;
      }
   }

   rates_differ = 0;
   for (c = 1; c < nc; c++)
      if (fps[c] != fps[0])
         rates_differ = 1;
   bus = link_bus_new(nc);
   if (!bus)
      return 2;

   for (c = 0; c < nc; c++)
   {
      struct core *k = &cores[c];
      struct retro_game_info gi;
      char *slash;
      if (!core_open(k, argv[1], (int)c))
         return 2;
      snprintf(k->dir, sizeof(k->dir), "%s", paks[c]);
      slash = strrchr(k->dir, '/');
      if (slash)
         *slash = 0;
      k->set_environment(envs[c]);
      k->set_video_refresh(videos[c]);
      k->set_audio_sample(audio_sample);
      k->set_audio_sample_batch(audio_batch);
      k->set_input_poll(input_poll);
      k->set_input_state(inputs[c]);
      k->init();
      memset(&gi, 0, sizeof(gi));
      gi.path = paks[c];
      if (!k->load_game(&gi))
      {
         fprintf(stderr, "console %u: load_game failed\n", c);
         return 2;
      }
      k->get_system_av_info(&av);
   }
   for (c = 1; c < nc; c++)
      if (!link_bus_cable(bus, 0, 0, c, 0))
      {
         fprintf(stderr, "the consoles' ports do not join: no link port attached?\n");
         return 3;
      }

   for (c = 0; c < nc; c++)
   {
      getcontext(&console_ctx[c]);
      console_ctx[c].uc_stack.ss_sp   = malloc(STACK_SIZE);
      console_ctx[c].uc_stack.ss_size = STACK_SIZE;
      console_ctx[c].uc_link          = &sched_ctx;
      if (!console_ctx[c].uc_stack.ss_sp)
         return 2;
      makecontext(&console_ctx[c], (void (*)(void))console_main, 1, (int)c);
   }
   for (frame_no = 0; frame_no < frames; frame_no++)
   {
      /* Console 0 sets the pace; console 1 is kept level with it in
       * emulated time, whatever their frame rates */
      if (!step_all())
      {
         struct link_bus_blocker why;
         memset(&why, 0, sizeof(why));
         link_bus_blocked_by(bus, 0, blocked_w[0], blocked_n[0], &why);
         fprintf(stderr, "frame %d: neither console can move (console 0 asks for %llu, held at %llu)\n",
               frame_no, (unsigned long long)why.request, (unsigned long long)why.bound);
         would_block++;
         break;
      }
      link_bus_step_end(bus);
      if (hashes)
      {
         for (c = 0; c < nc; c++)
            fprintf(hashes, "%d sees %08x at %d\n%d hears %08x at %d\n",
                  c, cores[c].picture, frame_no + ahead, c, cores[c].sound, frame_no);
      }
      if (again && frame_no >= 40 && frame_no % 40 == 0 && !run_again())
      {
         rc = 7;
         break;
      }
      if (frame_no == save_at || frame_no == load_at)
      {
         static struct session s;
         if (!(frame_no == save_at ? session_save(&s)
                  && session_file(&s, save_to, true) && session_parts(&s, save_to)
                  : session_file(&s, load_from, false) && session_load(&s)))
         {
            rc = 7;
            break;
         }
      }

      if (frame_no == unplug && !link_bus_uncable(bus, 0, 0))
      {
         fprintf(stderr, "frame %d: the cable would not come out\n", frame_no);
         rc = 3;
      }
      if (frame_no == replug && !link_bus_cable(bus, 0, 0, 1, 0))
      {
         fprintf(stderr, "frame %d: the cable would not go back in\n", frame_no);
         rc = 3;
      }
   }

   if (hashes)
      fclose(hashes);
   if (again)
      printf("went back %d times and saw the same\n", again_done);
   link_bus_get_counts(bus, &counts);
   printf("frames %d, advances that waited for a peer %u;", frames, parked);
   for (c = 0; c < nc; c++)
      printf(" console %u sent %lu, %lu of the game in the last second%s", c, sent[c],
            game[c], c + 1 < nc ? ";" : "\n");
   if (would_block)
      rc = 4;
   /* The first frame waits for the peer to say where it stands; after
    * that this core's promise is a frame ahead and, between consoles of
    * one frame rate, none does. */
   if (parked > nc - 1 && !rates_differ)
   {
      fprintf(stderr, "%u advances had to wait for the peer\n", parked);
      rc = 4;
   }
   if (   counts.skipped_publish || counts.left_out || counts.misplaced_call
       || counts.refused_reply || counts.lowered_promise || counts.low_stamp
       || counts.request_past_promise || counts.request_past_frame_end)
   {
      fprintf(stderr, "bus: skipped_publish %llu left_out %llu misplaced_call %llu "
            "lowered_promise %llu low_stamp %llu request_past_promise %llu "
            "request_past_frame_end %llu\n",
            (unsigned long long)counts.skipped_publish, (unsigned long long)counts.left_out,
            (unsigned long long)counts.misplaced_call, (unsigned long long)counts.lowered_promise,
            (unsigned long long)counts.low_stamp, (unsigned long long)counts.request_past_promise,
            (unsigned long long)counts.request_past_frame_end);
      rc = 5;
   }
   for (c = 0; expect_game && c < nc; c++)
      /* (the host sends every client its share) */
      if (game[c] < 30 * (c ? 1 : nc - 1))
      {
         fprintf(stderr, "console %u is not in a game with the others\n", c);
         if (!rc)
            rc = 6;
         break;
      }
   for (c = 0, i = 0; c < nc; c++)
      i |= game[c] != 0;
   if (expect_quiet && i)
   {
      fprintf(stderr, "a game went on over the cable\n");
      if (!rc)
         rc = 6;
   }
   if (dump_prefix)
      for (c = 0; c < nc; c++)
         dump(&cores[c], dump_prefix, c);

   for (c = 0; c < nc; c++)
   {
      cores[c].unload_game();
      link_bus_console_gone(bus, c);
      cores[c].deinit();
   }
   link_bus_free(bus);
   return rc;
}
