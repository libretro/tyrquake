/*
 * headless_before.h: --before for the frontends of Direct3D 9, 11 and 12, as
 * tools/headless.c has it.  Other games are played first, each put away
 * again, on the one device and in the one copy of the core; what is written
 * and counted is of the last game alone.  And --lose: the device goes away
 * every so many frames, and the core is given another.
 */
static int  hld_start(void);
static void hld_stop(void);
static int  hld_lose;
static const char *hld_before[8], *hld_before_opt;
static int hld_befores, hld_before_playing;
static char hld_before_save[1024];
static const char *hld_save_now(void) { return hld_before_playing ? hld_before_save : hld_save; }

/* What --before-opt has for an option while those are played, or NULL */
static const char *hld_before_value(const char *key)
{
   const size_t n = strlen(key);
   if (!hld_before_playing || !hld_before_opt || strncmp(hld_before_opt, key, n) || hld_before_opt[n] != '=')
      return NULL;
   return hld_before_opt + n + 1;
}

static int hld_before_arg(const char *a, const char *b)
{
   if (!strcmp(a, "--before-opt"))
      hld_before_opt = b;
   else if (!strcmp(a, "--lose"))
      hld_lose = atoi(b);
   else if (!strcmp(a, "--before") && hld_befores < 8)
      hld_before[hld_befores++] = b;
   else
      return 0;
   return 1;
}

static bool hld_load(const char *content)
{
   static char full[MAX_PATH];
   struct retro_game_info gi;
   memset(&gi, 0, sizeof(gi));
   /* with a drive and backslashes, as a Windows frontend has it */
   gi.path = GetFullPathNameA(content, sizeof(full), full, NULL) ? full : content;
   hld_frame = -1;               /* (what is shown as it loads is no frame's) */
   hld_core.init();
   if (!hld_core.load_game(&gi))
      return false;
   if (hld_hw_active && hld_hw.context_reset)
      hld_hw.context_reset();
   return true;
}

/* Before a frame: is it time for another device?  False without one. */
static bool hld_still_there(void)
{
   if (!hld_lose || !hld_hw_active || !hld_frame || hld_frame % hld_lose)
      return true;
   if (hld_hw.context_destroy)
      hld_hw.context_destroy();
   hld_shown = NULL;
#ifdef HLD_CORE_VALUE
   HLD_CORE_VALUE = 0;
#endif
   hld_stop();
   if (!hld_start())
      return false;
   hld_hw.context_reset();
   return true;
}

static void hld_unload(void)
{
   if (hld_hw_active && hld_hw.context_destroy)
      hld_hw.context_destroy();
   hld_core.unload_game();
   hld_core.deinit();
   hld_hw_active = 0;
   hld_shown     = NULL;
#ifdef HLD_CORE_VALUE
   HLD_CORE_VALUE = 0;           /* the next game has a fence of its own */
#endif
}

static void hld_play_before(void)
{
   int i;
   sprintf(hld_before_save, "%.1000s_before", hld_save);
   hld_before_playing = 1;
   for (i = 0; i < hld_befores; i++)
   {
      const char *file = strchr(hld_before[i], ':');
      const int frames = atoi(hld_before[i]);
      if (!hld_load(file ? file + 1 : hld_before[i]))
      {
         hld_core.deinit();      /* (one that cannot be loaded is as good) */
         hld_hw_active = 0;
         continue;
      }
      for (hld_frame = 0; hld_frame < frames; hld_frame++)
         hld_run();
      hld_unload();
   }
   hld_before_playing = 0;
   hld_seen           = 0;
   hld_pictures       = 0;
}
