/*
Copyright (C) 1996-1997 Id Software, Inc.

This program is free software; you can redistribute it and/or
modify it under the terms of the GNU General Public License
as published by the Free Software Foundation; either version 2
of the License, or (at your option) any later version.

This program is distributed in the hope that it will be useful,
but WITHOUT ANY WARRANTY; without even the implied warranty of
MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.

See the GNU General Public License for more details.

You should have received a copy of the GNU General Public License
along with this program; if not, write to the Free Software
Foundation, Inc., 59 Temple Place - Suite 330, Boston, MA  02111-1307, USA.

*/

/* draw.c -- this is the only file outside the refresh that touches the */
/* vid buffer */

#include "forget.h"
#include "compat/strl.h"
#include "common.h"
#include "console.h"
#include "d_iface.h"
#include "draw.h"
#include "gpu_walls.h"
#include "h2_server.h"
#include "hl_font.h"
#include "quakedef.h"
#include "halflife.h"
#include "rhi.h"
#include "standin.h"
#include "sys.h"
#include "vid.h"
#include "view.h"
#include "wad.h"
#include "zone.h"

#include "sound.h"

typedef struct {
    int width;
    int height;
    const byte *ptexbytes;
    int rowbytes;
} rectdesc_t;

static rectdesc_t r_rectdesc;

byte *draw_chars;		/* 8*8 graphic characters */
const qpic_t *draw_disc;
static const qpic_t *draw_backtile;


/* ============================================================================= */
/* Support Routines */

typedef struct cachepic_s {
    char name[MAX_QPATH];
    cache_user_t cache;
} cachepic_t;

#define	MAX_CACHED_PICS		320	/* (Hexen II's bar has many) */
static cachepic_t menu_cachepics[MAX_CACHED_PICS];

/* What Hexen II calls the pictures that the core asks for by Quake's names */
static const char *const draw_h2names[][2] = {
    { "gfx/conback.lmp", "gfx/menu/conback.lmp" },
    { "gfx/loading.lmp", "gfx/menu/loading.lmp" },
    { "gfx/pause.lmp", "gfx/menu/paused.lmp" },
    { "gfx/qplaque.lmp", "gfx/menu/hplaque.lmp" },
    { "gfx/ttl_main.lmp", "gfx/menu/title0.lmp" },
    { "gfx/ttl_sgl.lmp", "gfx/menu/title1.lmp" },
    { "gfx/p_load.lmp", "gfx/menu/load.lmp" },
    { "gfx/p_save.lmp", "gfx/menu/save.lmp" },
    { "gfx/p_option.lmp", "gfx/menu/title3.lmp" },
    { "gfx/p_multi.lmp", "gfx/menu/title4.lmp" },
    { "gfx/ttl_cstm.lmp", "gfx/menu/title6.lmp" },
    { "gfx/menudot1.lmp", "gfx/menu/menudot1.lmp" },
    { "gfx/menudot2.lmp", "gfx/menu/menudot2.lmp" },
    { "gfx/menudot3.lmp", "gfx/menu/menudot3.lmp" },
    { "gfx/menudot4.lmp", "gfx/menu/menudot4.lmp" },
    { "gfx/menudot5.lmp", "gfx/menu/menudot5.lmp" },
    { "gfx/menudot6.lmp", "gfx/menu/menudot6.lmp" },
    { "gfx/help0.lmp", "gfx/menu/help01.lmp" },
    { "gfx/help1.lmp", "gfx/menu/help02.lmp" },
    { "gfx/help2.lmp", "gfx/menu/help03.lmp" },
    { "gfx/help3.lmp", "gfx/menu/help04.lmp" },
    { "gfx/help4.lmp", "gfx/menu/help05.lmp" },
    { "gfx/help5.lmp", "gfx/menu/help05.lmp" }
};

static const char *
Draw_PicName(const char *path)
{
    int i;

    if (hexen2_game && strncmp(path, "gfx/menu/", 9))
	for (i = 0; i < (int)(sizeof(draw_h2names) / sizeof(draw_h2names[0])); i++)
	    if (!strcmp(path, draw_h2names[i][0]))
		return draw_h2names[i][1];
    return path;
}

/* Hexen II's letters: 512 in a row of 32 each.  Of them Quake's 256 are the
 * first half of white ones and the first half of coloured. */
static void
Draw_Hexen2Chars(void)
{
    const byte *from = (const byte *)COM_LoadHunkFile("gfx/menu/conchars.lmp");
    byte *to = (byte *)Hunk_Alloc(128 * 128);
    int i, x, y;

    draw_chars = to;
    if (!from || com_filesize < 256 * 128)
	return;
    for (i = 0; i < 256; i++) {
	const int num = i < 128 ? i : i + 128;
	for (y = 0; y < 8; y++)
	    for (x = 0; x < 8; x++)
		to[((i >> 4) * 8 + y) * 128 + (i & 15) * 8 + x] =
		    from[((num >> 5) * 8 + y) * 256 + (num & 31) * 8 + x];
    }
}

static int menu_numcachepics;


void *Draw_PicFromWad(const char *name)
{
    return (qpic_t*)W_GetLumpName(name);
}

/* What stands in for a picture that could not be had: a small one of
 * the palette's first colour (with a size, which its users divide by). */
static struct {
    int width, height;
    byte data[8 * 8];
} draw_nopic_mem = { 8, 8, { 0 } };
#define draw_nopic (*(qpic_t *)&draw_nopic_mem)

/*
================
Draw_CachePic
================
*/
qpic_t *
Draw_CachePic(const char *path)
{
    cachepic_t *pic;
    int i;
    qpic_t *dat;

    path = Draw_PicName(path);

    for (pic = menu_cachepics, i = 0; i < menu_numcachepics; pic++, i++)
	if (!strcmp(path, pic->name))
	    break;

    if (i == menu_numcachepics) {
	if (menu_numcachepics == MAX_CACHED_PICS) {
	    Sys_Error("menu_numcachepics == MAX_CACHED_PICS");
	    return &draw_nopic;
	}
	menu_numcachepics++;
	strlcpy(pic->name, path, sizeof(pic->name));
    }

    dat = (qpic_t*)Cache_Check(&pic->cache);

    if (dat)
	return dat;

/**/
/* load the pic from disk */
/**/
    COM_LoadCacheFile(path, &pic->cache);

    dat = (qpic_t *)pic->cache.data;
    if (!dat) {
	Sys_Error("%s: failed to load %s", __func__, path);
	return &draw_nopic;
    }

    SwapPic(dat);

    /* Defensive: the on-disk .lmp format is just `int width;
     * int height; byte data[width*height]`.  Both fields are
     * file-controlled.  Without bounds, dat->width = -1 (or any
     * negative) makes Draw_Pic's `memcpy(dest, source,
     * pic->width)` interpret the size as size_t = SIZE_MAX --
     * catastrophic write.  dat->height huge with a tiny
     * pic->width walks pic->data[] far past the cache extent
     * (com_filesize bytes loaded) on every redraw.  Cap each
     * dimension to vid.maxwidth/maxheight (qpic was never
     * intended to exceed screen size; the largest legitimate
     * Quake .lmp is 320x200 conback) and require the implied
     * total fits within the loaded file. */
    if (dat->width <= 0 || dat->height <= 0
        || dat->width > 4096 || dat->height > 4096
        || (size_t)com_filesize < sizeof(qpic_t)
        || (size_t)dat->width * (size_t)dat->height
             > (size_t)com_filesize - offsetof(qpic_t, data))
    {
	Sys_Error("%s: %s has bad dimensions %dx%d (filesize %d)",
                  __func__, path, dat->width, dat->height,
                  com_filesize);
	Cache_Free(&pic->cache);
	return &draw_nopic;
    }

    return dat;
}



/* Every picture the menus, the console and the intermission ask for
 * by name. */
static const char *const draw_cachepic_names[] = {
    "gfx/conback.lmp",  "gfx/loading.lmp",  "gfx/qplaque.lmp",
    "gfx/ttl_main.lmp", "gfx/mainmenu.lmp", "gfx/ttl_sgl.lmp",
    "gfx/sp_menu.lmp",  "gfx/p_load.lmp",   "gfx/p_save.lmp",
    "gfx/p_multi.lmp",  "gfx/mp_menu.lmp",  "gfx/p_option.lmp",
    "gfx/ttl_cstm.lmp", "gfx/menuplyr.lmp", "gfx/bigbox.lmp",
    "gfx/menudot1.lmp", "gfx/menudot2.lmp", "gfx/menudot3.lmp",
    "gfx/menudot4.lmp", "gfx/menudot5.lmp", "gfx/menudot6.lmp",
    "gfx/help0.lmp",    "gfx/help1.lmp",    "gfx/help2.lmp",
    "gfx/help3.lmp",    "gfx/help4.lmp",    "gfx/help5.lmp",
    "gfx/box_tl.lmp",   "gfx/box_tm.lmp",   "gfx/box_tr.lmp",
    "gfx/box_ml.lmp",   "gfx/box_mm.lmp",   "gfx/box_mm2.lmp",
    "gfx/box_mr.lmp",   "gfx/box_bl.lmp",   "gfx/box_bm.lmp",
    "gfx/box_br.lmp",   "gfx/complete.lmp", "gfx/inter.lmp",
    "gfx/finale.lmp",   "gfx/ranking.lmp"
};

/*
===============
Draw_PrecachePics

Reads those pictures now, so that opening a menu during play reads no
file, and hands each to the caller.
===============
*/
void Draw_PrecachePics(void (*each)(const qpic_t *pic))
{
    size_t i;

    for (i = 0; i < sizeof(draw_cachepic_names) / sizeof(draw_cachepic_names[0]); i++)
    {
        const qpic_t *pic;
        if (!COM_FileExists(Draw_PicName(draw_cachepic_names[i])))
            continue;
        pic = Draw_CachePic(draw_cachepic_names[i]);
        if (pic && each)
            each(pic);
    }
#ifdef HAVE_HEXEN2
    if (hexen2_game)
    {
        const char *name;
        int j;
        for (j = 0; (name = H2_PicName(j)) != NULL; j++)
            if (COM_FileExists(name))
            {
                const qpic_t *pic = Draw_CachePic(name);
                if (pic && each)
                    each(pic);
            }
        for (j = 0; each && H2_OwnPic(j); j++)
            each((const qpic_t *)H2_OwnPic(j));
    }
#endif
}

/*
===============
Draw_Init
===============
*/

extern void VID_SetPalette2(unsigned char *palette);

/* Colored Lighting lookup tables */
byte palmap2[64][64][64];	

/* Nearest of the view's colours 0..254 to every 6-bit-per-channel colour,
 * the lowest index among equals, as a plain search of all of them finds it.
 * A cube of 4 of those a side at a time: what is farther from all of it
 * than another colour is from any of it is not nearest anywhere in it, and
 * few are left to search. */
static void Draw_Generate18BPPTable (void)
{
	int	order[255], close[255];
	int	r, g, b, i, k, x, y, z;

	for (r = 0; r < 256; r += 16)
	for (g = 0; g < 256; g += 16)
	for (b = 0; b < 256; b += 16)
	{
		int least = 0x7fffffff, count = 0;

		for (i = 0; i < 255; i++)
		{
			const byte *pal = view_palette + i * 3;
			int low = 0, high = 0;
			for (k = 0; k < 3; k++)
			{
				/* from its first to its last, which is 12 on */
				const int first = (k ? k == 1 ? g : b : r) - pal[k], last = first + 12;
				const int past = first > 0 ? first : last < 0 ? -last : 0;
				const int away = -first > last ? -first : last;
				low  += past * past;
				high += away * away;
			}
			close[i] = low;
			if (high < least)
				least = high;
		}
		for (i = 0; i < 255; i++)
			if (close[i] <= least)
				order[count++] = i;
		for (x = r; x < r + 16; x += 4)
		for (y = g; y < g + 16; y += 4)
		for (z = b; z < b + 16; z += 4)
		{
			int best = 0x7fffffff, pick = 0;
			for (i = 0; i < count; i++)
			{
				const byte *pal = view_palette + order[i] * 3;
				const int dr = x - pal[0], dg = y - pal[1], db = z - pal[2];
				const int d  = dr * dr + dg * dg + db * db;
				if (d < best)
				{
					best = d;
					pick = order[i];
				}
			}
			palmap2[x >> 2][y >> 2][z >> 2] = (byte)pick;
		}
	}
}

static byte draw_made[768];	/* the palette they were made for */
static qboolean draw_ready;

/* For the palette that the view is in now, unless they are already */
void Draw_ColourTables(void)
{
    if (draw_ready && !memcmp(draw_made, view_palette, sizeof(draw_made)))
	return;
    memcpy(draw_made, view_palette, sizeof(draw_made));
    draw_ready = true;
    VID_SetPalette2((byte *)view_palette);
    Draw_Generate18BPPTable();
}

void Draw_Init(void)
{
    if (hexen2_game) {
	Draw_Hexen2Chars();
	draw_backtile = Draw_CachePic("gfx/menu/backtile.lmp");
    } else {
	draw_chars = (byte*)W_GetLumpName("conchars");
	draw_disc = (const qpic_t*)W_GetLumpName("disc");
	draw_backtile = (const qpic_t*)W_GetLumpName("backtile");
    }

    HL_FontInit();

    r_rectdesc.width = draw_backtile->width;
    r_rectdesc.height = draw_backtile->height;
    r_rectdesc.ptexbytes = draw_backtile->data;
    r_rectdesc.rowbytes = draw_backtile->width;

    /* Always build the 18bpp palette LUT and 64x64x64 palmap2.
     * These are needed by D_PolysetDrawSpansRGB (and the Phong-RGB
     * variant) whenever r_coloredlight is enabled at runtime, and
     * having them built unconditionally lets the user toggle the
     * cvar without a restart.  Cost is one-time at startup. */
    Draw_ColourTables();

    Draw_PrecachePics(NULL);
}

/*
================
Draw_Character

Draws one 8*8 graphics character with 0 being transparent.
It can be clipped to the top of the screen to allow the console to be
smoothly scrolled off.
================
*/
void Draw_Character(int x, int y, int num)
{
    byte *dest;
    byte *source;
    int drawline;
    int row, col;

    num &= 255;

    if (y <= -8)
	return;

    if (y > vid.height - 8 || x < 0 || x > vid.width - 8)
	return;
    if (num < 0 || num > 255)
	return;
    if (HL_FontChar(x, y, num, 1))
	return;

    /* Phase 4o: if the active backend implements a
     * Draw_Character intercept (Vulkan: queue_2d_char
     * pushes one quad sampling the conchars atlas at
     * the right sub-UV), forward and skip the SW
     * memcpy-into-vid.buffer below.  When no backend
     * implements the intercept (SW-only builds, SW
     * backend selected), the field stays NULL and
     * Draw_Character falls through to its original
     * behaviour. */
    if (g_rhi && g_rhi->queue_2d_char) {
	g_rhi->queue_2d_char(x, y, num, 1);
	return;
    }

    row = num >> 4;
    col = num & 15;
    source = draw_chars + (row << 10) + (col << 3);

    if (y < 0) {		/* clipped */
	drawline = 8 + y;
	source -= 128 * y;
	y = 0;
    } else
	drawline = 8;

    {
	GpuWalls_Over(y, drawline);
	dest = vid.conbuffer + y * vid.conrowbytes + x;

	while (drawline--)
	{
	    if (source[0])
		dest[0] = view_map[source[0]];
	    if (source[1])
		dest[1] = view_map[source[1]];
	    if (source[2])
		dest[2] = view_map[source[2]];
	    if (source[3])
		dest[3] = view_map[source[3]];
	    if (source[4])
		dest[4] = view_map[source[4]];
	    if (source[5])
		dest[5] = view_map[source[5]];
	    if (source[6])
		dest[6] = view_map[source[6]];
	    if (source[7])
		dest[7] = view_map[source[7]];
	    source += 128;
	    dest += vid.conrowbytes;
	}
    }
}

/*
================
Draw_String
================
*/
void Draw_String(int x, int y, char *str)
{
   while (*str)
   {
      Draw_Character(x, y, *str);
      str++;
      x += 8;
   }
}

static void Draw_Pixel(int x, int y, byte color)
{
      uint8_t *dest;
      /* Defensive: x and y come from float arithmetic that
       * folds in user cvars (cl_crossx, cl_crossy).  A NaN
       * cvar value (e.g. "cl_crossx nan", reachable via
       * svc_stufftext from a hostile NQ server) propagates
       * to (int)NaN at the implicit cast and yields INT_MIN
       * on x86 -- a wild address single-byte write through
       * vid.conbuffer otherwise.  Bound to the visible
       * framebuffer rectangle. */
      if (x < 0 || y < 0
          || (unsigned)x >= vid.width
          || (unsigned)y >= vid.height)
         return;
      if (g_rhi && g_rhi->queue_2d_fill)
      {
         g_rhi->queue_2d_fill(x, y, 1, 1, color);
         return;
      }
      GpuWalls_Over(y, 1);
      dest = vid.conbuffer + y * vid.conrowbytes + x;
      *dest = view_map[color];
}

void
Draw_Crosshair(void)
{
   int x, y;
   float cx = cl_crossx.value;
   float cy = cl_crossy.value;
   byte c;

   /* Cvars below feed an int conversion via Draw_Pixel /
    * Draw_Character.  NaN/Inf cvar values (reachable via
    * svc_stufftext "cl_crossx nan" from a hostile server)
    * make the cast UB.  Draw_Pixel clamps the resulting
    * coordinates defensively but treat the cvars at the
    * source too -- silently coerces wild values to 0 so
    * the crosshair stays visible at center. */
   if (IS_NAN(cx))
      cx = 0;
   if (IS_NAN(cy))
      cy = 0;
   if (IS_NAN(crosshaircolor.value))
      c = 0;
   else
      c = (byte)((int)crosshaircolor.value & 0xFF);

   if (crosshair.value == 2)
   {
      x = scr_vrect.x + scr_vrect.width / 2 + (int)cx;
      y = scr_vrect.y + scr_vrect.height / 2 + (int)cy;
      Draw_Pixel(x - 1, y, c);
      Draw_Pixel(x - 3, y, c);
      Draw_Pixel(x + 1, y, c);
      Draw_Pixel(x + 3, y, c);
      Draw_Pixel(x, y - 1, c);
      Draw_Pixel(x, y - 3, c);
      Draw_Pixel(x, y + 1, c);
      Draw_Pixel(x, y + 3, c);
   }
   else if (crosshair.value)
      Draw_Character(scr_vrect.x + scr_vrect.width / 2 - 4 +
            (int)cx,
            scr_vrect.y + scr_vrect.height / 2 - 4 +
            (int)cy, '+');
}


/*
=============
Draw_Pic
=============
*/
void Draw_Pic(int x, int y, const qpic_t *pic)
{
   int v;
   uint8_t *dest;
   const byte *source;

   /* Defensive: pic pointers can come from long-lived globals
    * (sb_nums[][], menu_cachepics[], etc) and have been
    * observed holding stale values across content reloads.
    * Skip gracefully rather than crashing the renderer. */
   if (!Hunk_PointerInHunk(pic))
      return;

   if (x < 0 || x + pic->width > vid.width ||
         y < 0 || y + pic->height > vid.height) {
      Sys_Error("%s: bad coordinates", __func__);
      return;
   }

   /* Phase 4l: forward to the active RHI backend's 2D
    * intercept if it implements one, and skip the SW
    * memcpy below when it does.  The Vulkan overlay
    * renders the pic at native resolution; the compute
    * upload no longer needs the SW-rasterised copy in
    * vid.buffer.  When no backend implements the
    * intercept (SW-only builds, SW backend selected),
    * the field stays NULL and Draw_Pic falls through to
    * its original memcpy-into-vid.buffer behaviour. */
   if (g_rhi && g_rhi->queue_2d_pic) {
      g_rhi->queue_2d_pic(x, y, pic);
      return;
   }

   source = pic->data;

   GpuWalls_Over(y, pic->height);
   dest = vid.buffer + y * vid.rowbytes + x;

   for (v = 0; v < pic->height; v++)
   {
      int u;
      for (u = 0; u < pic->width; u++)
         dest[u] = view_map[source[u]];
      dest   += vid.rowbytes;
      source += pic->width;
   }
}


/*
=============
Draw_TransPic
=============
*/
void Draw_TransPic(int x, int y, const qpic_t *pic)
{
   byte *dest, tbyte;
   const byte *source, *const map = view_map;
   int v, u;

   /* Defensive: see Draw_Pic. */
   if (!Hunk_PointerInHunk(pic))
      return;

   if (x < 0 || (unsigned)(x + pic->width) > vid.width ||
         y < 0 || (unsigned)(y + pic->height) > vid.height) {
      Sys_Error("%s: bad coordinates", __func__);
      return;
   }

   /* Phase 4l: same intercept as Draw_Pic.  The overlay
    * FS gained a discard on palette index 255
    * (TRANSPARENT_COLOR in d_iface.h) at this phase, so
    * the Vulkan-rendered TransPic gets the same per-
    * pixel transparency the SW loop below provides.
    * On intercept, skip the SW path entirely. */
   if (g_rhi && g_rhi->queue_2d_pic) {
      g_rhi->queue_2d_pic(x, y, pic);
      return;
   }

   source = pic->data;

   {
      GpuWalls_Over(y, pic->height);
      dest = vid.buffer + y * vid.rowbytes + x;

      if (pic->width & 7) {	/* general */
         for (v = 0; v < pic->height; v++) {
            for (u = 0; u < pic->width; u++)
               if ((tbyte = source[u]) != TRANSPARENT_COLOR)
                  dest[u] = map[tbyte];

            dest += vid.rowbytes;
            source += pic->width;
         }
      } else {		/* unwound */
         for (v = 0; v < pic->height; v++) {
            for (u = 0; u < pic->width; u += 8) {
               if ((tbyte = source[u]) != TRANSPARENT_COLOR)
                  dest[u] = map[tbyte];
               if ((tbyte = source[u + 1]) != TRANSPARENT_COLOR)
                  dest[u + 1] = map[tbyte];
               if ((tbyte = source[u + 2]) != TRANSPARENT_COLOR)
                  dest[u + 2] = map[tbyte];
               if ((tbyte = source[u + 3]) != TRANSPARENT_COLOR)
                  dest[u + 3] = map[tbyte];
               if ((tbyte = source[u + 4]) != TRANSPARENT_COLOR)
                  dest[u + 4] = map[tbyte];
               if ((tbyte = source[u + 5]) != TRANSPARENT_COLOR)
                  dest[u + 5] = map[tbyte];
               if ((tbyte = source[u + 6]) != TRANSPARENT_COLOR)
                  dest[u + 6] = map[tbyte];
               if ((tbyte = source[u + 7]) != TRANSPARENT_COLOR)
                  dest[u + 7] = map[tbyte];
            }
            dest += vid.rowbytes;
            source += pic->width;
         }
      }
   }
}


/*
=============
Draw_TransPicTranslate
=============
*/
void Draw_TransPicTranslate(int x, int y, const qpic_t *pic, byte *translation)
{
   byte *dest, tbyte;
   const byte *source, *const map = view_map;
   int v, u;

   /* Defensive: see Draw_Pic. */
   if (!Hunk_PointerInHunk(pic))
      return;

   if (x < 0 || (unsigned)(x + pic->width) > vid.width ||
         y < 0 || (unsigned)(y + pic->height) > vid.height) {
      Sys_Error("%s: bad coordinates", __func__);
      return;
   }

   source = pic->data;

   {
      GpuWalls_Over(y, pic->height);
      dest = vid.buffer + y * vid.rowbytes + x;

      if (pic->width & 7) {	/* general */
         for (v = 0; v < pic->height; v++) {
            for (u = 0; u < pic->width; u++)
               if ((tbyte = source[u]) != TRANSPARENT_COLOR)
                  dest[u] = map[translation[tbyte]];

            dest += vid.rowbytes;
            source += pic->width;
         }
      } else {		/* unwound */
         for (v = 0; v < pic->height; v++) {
            for (u = 0; u < pic->width; u += 8) {
               if ((tbyte = source[u]) != TRANSPARENT_COLOR)
                  dest[u] = map[translation[tbyte]];
               if ((tbyte = source[u + 1]) != TRANSPARENT_COLOR)
                  dest[u + 1] = map[translation[tbyte]];
               if ((tbyte = source[u + 2]) != TRANSPARENT_COLOR)
                  dest[u + 2] = map[translation[tbyte]];
               if ((tbyte = source[u + 3]) != TRANSPARENT_COLOR)
                  dest[u + 3] = map[translation[tbyte]];
               if ((tbyte = source[u + 4]) != TRANSPARENT_COLOR)
                  dest[u + 4] = map[translation[tbyte]];
               if ((tbyte = source[u + 5]) != TRANSPARENT_COLOR)
                  dest[u + 5] = map[translation[tbyte]];
               if ((tbyte = source[u + 6]) != TRANSPARENT_COLOR)
                  dest[u + 6] = map[translation[tbyte]];
               if ((tbyte = source[u + 7]) != TRANSPARENT_COLOR)
                  dest[u + 7] = map[translation[tbyte]];
            }
            dest += vid.rowbytes;
            source += pic->width;
         }
      }
   }
}


/* =============================================================================
 *
 *   Scaled (pixel-doubled) draw entry points
 *
 *   The original Draw_* functions blit native-resolution UI assets at
 *   1:1 pixel size. At modern render resolutions (e.g. 1920x1200) the
 *   menu and status bar end up as a tiny strip in the middle of the
 *   screen because the assets themselves are 320x200-native and the
 *   draw routines don't scale.
 *
 *   The Scaled variants take an integer scale factor (typically the
 *   value returned by SCR_GetUIScale()) and pixel-double the source
 *   asset by 'scale' in both dimensions on the way out. The (x, y)
 *   destination coordinates are in *physical screen pixels*, not
 *   logical 320x200-space pixels, so callers are responsible for
 *   multiplying their own logical coordinates by 'scale' before
 *   passing them in (and for adjusting any 320-based centering math
 *   to use 320*scale).
 *
 *   Bounds-clipping uses the destination extents (pic->width*scale,
 *   pic->height*scale) and silently clips off-screen rather than
 *   Sys_Error()ing; off-by-one centering arithmetic shouldn't be
 *   fatal.
 * ============================================================================= */

/* @n copies of @b at @d, for a source pixel scaled up @n times: the
 * small counts (every UI scale in use) as plain stores, not a memset
 * call per pixel */
static INLINE void Draw_Run(byte *d, byte b, int n)
{
    switch (n) {
    case 4: d[3] = b; /* fall through */
    case 3: d[2] = b; /* fall through */
    case 2: d[1] = b; /* fall through */
    case 1: d[0] = b; break;
    default: memset(d, b, (size_t)n); break;
    }
}

void
Draw_PicScaled(int x, int y, const qpic_t *pic, int scale)
{
    byte *dest;
    const byte *source;
    int v, u, sy;
    int dw, dh;

    /* Defensive: see Draw_Pic. */
    if (!Hunk_PointerInHunk(pic))
	return;

    if (scale < 1)
	scale = 1;

    if (scale == 1) {
	Draw_Pic(x, y, pic);
	return;
    }

    dw = pic->width  * scale;
    dh = pic->height * scale;

    if (x < 0 || y < 0 || x + dw > (int)vid.width || y + dh > (int)vid.height)
	return;

    /* Phase 4q: forward the scale > 1 path to the
     * overlay queue when a backend implements it,
     * skipping the stretched-memcpy SW write below.
     * Backends without the entry (SW backend, NULL
     * field) keep the original behaviour.  scale == 1
     * was already handled by the Draw_Pic branch
     * above, which routes through queue_2d_pic. */
    if (g_rhi && g_rhi->queue_2d_pic_scaled) {
	g_rhi->queue_2d_pic_scaled(x, y, pic, scale);
	return;
    }

    source = pic->data;
    GpuWalls_Over(y, pic->height * scale);
    dest = vid.buffer + y * vid.rowbytes + x;

    /* Each source row scaled across once, then copied down: the
     * rows a source row covers are the same bytes */
    for (v = 0; v < pic->height; v++) {
	for (u = 0; u < pic->width; u++)
	    Draw_Run(dest + u * scale, view_map[source[u]], scale);
	for (sy = 1; sy < scale; sy++)
	    memcpy(dest + sy * vid.rowbytes, dest, (size_t)dw);
	dest   += scale * vid.rowbytes;
	source += pic->width;
    }
}

void
Draw_TransPicScaled(int x, int y, const qpic_t *pic, int scale)
{
    byte *dest;
    const byte *source;
    int v, u, sy;
    int dw, dh;

    /* Defensive: see Draw_Pic. */
    if (!Hunk_PointerInHunk(pic))
	return;

    if (scale < 1)
	scale = 1;

    if (scale == 1) {
	Draw_TransPic(x, y, pic);
	return;
    }

    dw = pic->width  * scale;
    dh = pic->height * scale;

    if (x < 0 || y < 0 || x + dw > (int)vid.width || y + dh > (int)vid.height)
	return;

    /* Phase 4q: same intercept as Draw_PicScaled above.
     * The overlay FS byte-255 discard reproduces the
     * `if (b != TRANSPARENT_COLOR) ...` SW skip for
     * free (TRANSPARENT_COLOR == 255). */
    if (g_rhi && g_rhi->queue_2d_pic_scaled) {
	g_rhi->queue_2d_pic_scaled(x, y, pic, scale);
	return;
    }

    source = pic->data;
    GpuWalls_Over(y, pic->height * scale);
    dest = vid.buffer + y * vid.rowbytes + x;

    for (v = 0; v < pic->height; v++) {
	for (sy = 0; sy < scale; sy++) {
	    byte *d = dest + sy * vid.rowbytes;
	    for (u = 0; u < pic->width; u++) {
		byte b = source[u];
		if (b != TRANSPARENT_COLOR)
		    Draw_Run(d + u * scale, view_map[b], scale);
	    }
	}
	dest   += scale * vid.rowbytes;
	source += pic->width;
    }
}

void
Draw_TransPicTranslateScaled(int x, int y, const qpic_t *pic,
			     byte *translation, int scale)
{
    byte *dest;
    const byte *source;
    int v, u, sy;
    int dw, dh;

    /* Defensive: see Draw_Pic. */
    if (!Hunk_PointerInHunk(pic))
	return;

    if (scale < 1)
	scale = 1;

    if (scale == 1) {
	Draw_TransPicTranslate(x, y, pic, translation);
	return;
    }

    dw = pic->width  * scale;
    dh = pic->height * scale;

    if (x < 0 || y < 0 || x + dw > (int)vid.width || y + dh > (int)vid.height)
	return;

    /* Phase 4s: forward the scale > 1 translated path to
     * the overlay queue when a backend implements it.
     * The intercept handles the per-pixel translation
     * (CPU-side, into a scratch buffer) before queuing.
     * Skip the SW stretched-memcpy-with-translation
     * loop below.  Backends without the entry (SW
     * backend, NULL field) fall through. */
    if (g_rhi && g_rhi->queue_2d_pic_translate_scaled) {
	g_rhi->queue_2d_pic_translate_scaled(x, y, pic, translation, scale);
	return;
    }

    source = pic->data;
    GpuWalls_Over(y, pic->height * scale);
    dest = vid.buffer + y * vid.rowbytes + x;

    for (v = 0; v < pic->height; v++) {
	for (sy = 0; sy < scale; sy++) {
	    byte *d = dest + sy * vid.rowbytes;
	    for (u = 0; u < pic->width; u++) {
		byte b = source[u];
		if (b != TRANSPARENT_COLOR)
		    Draw_Run(d + u * scale, view_map[translation[b]], scale);
	    }
	}
	dest   += scale * vid.rowbytes;
	source += pic->width;
    }
}

void
Draw_CharacterScaled(int x, int y, int num, int scale)
{
    byte *dest;
    byte *source;
    int drawline;
    int row, col;
    int u, sy;

    if (scale < 1)
	scale = 1;

    if (HL_FontChar(x, y, num, scale))
	return;

    if (scale == 1) {
	Draw_Character(x, y, num);
	return;
    }

    num &= 255;
    if (num < 0 || num > 255)
	return;

    if (x < 0 || y < 0 ||
	x + 8 * scale > (int)vid.width ||
	y + 8 * scale > (int)vid.height)
	return;

    /* Phase 4o: see Draw_Character intercept above. */
    if (g_rhi && g_rhi->queue_2d_char) {
	g_rhi->queue_2d_char(x, y, num, scale);
	return;
    }

    row = num >> 4;
    col = num & 15;
    source = draw_chars + (row << 10) + (col << 3);

    drawline = 8;
    GpuWalls_Over(y, 8 * scale);
    dest = vid.conbuffer + y * vid.conrowbytes + x;

    while (drawline--) {
	for (sy = 0; sy < scale; sy++) {
	    byte *d = dest + sy * vid.conrowbytes;
	    for (u = 0; u < 8; u++) {
		byte b = source[u];
		if (b)
		    Draw_Run(d + u * scale, view_map[b], scale);
	    }
	}
	source += 128;
	dest += scale * vid.conrowbytes;
    }
}

void
Draw_StringScaled(int x, int y, char *str, int scale)
{
    if (scale < 1)
	scale = 1;
    if (HL_FontReady()) {
	HL_FontLine(x, y, str, -1, 0, scale);
	return;
    }
    while (*str) {
	Draw_CharacterScaled(x, y, *str, scale);
	str++;
	x += 8 * scale;
    }
}

static const byte *part_tint;

static void
Draw_MakeOver(gpu_over_t *over)
{
    const byte *c = view_palette;
    int i;

    for (i = 0; i < 256; i++, c += 3) {
	over->adds[i] = (unsigned)(part_tint[0] * i / 255 | part_tint[1] * i / 255 << 8
				   | part_tint[2] * i / 255 << 16);
	over->leaves[i] = (unsigned)(c[0] | c[1] << 8 | c[2] << 16);
    }
}

void
Draw_Part(int x, int y, const qpic_t *pic, const drawpart_t *part, int scale,
	  const byte *tint)
{
    const int w = part->w * scale, h = part->h * scale;
    const int first = x < 0 ? -x : 0, up = y < 0 ? -y : 0;
    const int last = x + w > (int)vid.width ? (int)vid.width - x : w;
    const int down = y + h > (int)vid.height ? (int)vid.height - y : h;
    qboolean view = false, sent = false, inside = false;
    byte adds[256][3], key[8];
    int i, j, u, v, over = 0;

    if (first >= last || up >= down)
	return;
    if (g_rhi && g_rhi->queue_2d_part) {
	g_rhi->queue_2d_part(x, y, pic, part->s, part->t, part->w, part->h,
			     scale, tint);
	return;
    }
    if (tint) {
	/* (what is there is read, and where that is the view the GPU does) */
	part_tint = tint;
	memset(key, 0, sizeof(key));
	memcpy(key + 1, tint, 3);
	if (gpu_walls.on && gpu_walls.num_surfs) {
	    gpu_part_t p;

	    over = GpuWalls_OverFor(key, Draw_MakeOver);
	    p.texels = pic ? pic->data : NULL;
	    p.width  = pic ? pic->width : 0;
	    p.height = pic ? pic->height : 0;
	    p.first  = pic ? part->t * pic->width + part->s : 0;
	    p.x      = x;
	    p.y      = y;
	    p.scale  = scale;
	    p.over   = over;
	    p.u      = qmax(x + first, scr_vrect.x);
	    p.end    = qmin(x + last, scr_vrect.x + scr_vrect.width);
	    p.v      = qmax(y + up, scr_vrect.y);
	    p.down   = qmin(y + down, scr_vrect.y + scr_vrect.height);
	    sent = p.u >= p.end || p.v >= p.down || GpuWalls_Part(&p);
	    if (!sent && (over < 0 || !GpuPixels_Room((last - first) * (down - up),
						      GPU_PIXEL_BLEND)))
		GpuWalls_Give();
	}
	view = gpu_layer.on && !gpu_layer.whole;
	/* (and the CPU what else of the layer it lies over) */
	inside = sent && view && x + first >= scr_vrect.x
	    && x + last <= scr_vrect.x + scr_vrect.width;
    }
    if (!sent)
	GpuWalls_Over(y + up, down - up);
    if (tint)
	for (i = 0; i < 256; i++)
	    for (j = 0; j < 3; j++)
		adds[i][j] = (byte)(tint[j] * i / 255);
    for (v = up; v < down; v++) {
	const byte *in = pic ? pic->data + (part->t + v / scale) * pic->width + part->s : NULL;
	byte *out = vid.buffer + (y + v) * vid.rowbytes + x;
	int at = first / scale;

	if (sent) {
	    if (inside && !gpu_layer.drawn[y + v] && y + v >= scr_vrect.y
		&& y + v < scr_vrect.y + scr_vrect.height)
		continue;	/* nothing is there */
	    GpuWalls_Over(y + v, 1);
	}
	for (u = first; u < last; at++) {
	    const int c = in ? in[at] : 255, end = qmin((at + 1) * scale, last);

	    if (tint ? !c : c == TRANSPARENT_COLOR) {
		u = end;
		continue;
	    }
	    for (; u < end; u++) {
		if (!tint)
		    out[u] = view_map[c];
		else if (view && out[u] == LAYER_NOTHING) {
		    if (!sent && gpu_walls.num_surfs && gpu_walls.on)
			GpuPixels_Put(x + u, y + v, GPU_PIXEL_BLEND | (unsigned)c,
				      0x7fff, over);
		} else {
		    const byte *there = view_palette + out[u] * 3, *add = adds[c];
		    const int red = there[0] + add[0], green = there[1] + add[1];
		    const int blue = there[2] + add[2];

		    out[u] = palmap2[red > 255 ? 63 : red >> 2][green > 255 ? 63 : green >> 2]
				    [blue > 255 ? 63 : blue >> 2];
		}
	    }
	}
    }
}

viewfade_t view_fade;

static void
Draw_FadeColours(byte (*to)[3])
{
    const byte *c = view_palette;
    int i, j;

    for (i = 0; i < 256; i++, c += 3)
	for (j = 0; j < 3; j++)
	    to[i][j] = (byte)(c[j] + ((view_fade.percent * (view_fade.color[j] - c[j])) >> 8));
}

static void
Draw_MakeFade(gpu_over_t *over)
{
    byte to[256][3];
    int i;

    Draw_FadeColours(to);
    for (i = 0; i < 256; i++) {
	over->adds[i] = 0;
	over->leaves[i] = (unsigned)(to[i][0] | to[i][1] << 8 | to[i][2] << 16);
    }
}

/* Where a picture is the palette's bytes: each is what is nearest to its colour
 * in the fade.  (The hardware renderers have it in their frame.) */
void
Draw_ViewFade(void)
{
    const int x = scr_vrect.x, y = scr_vrect.y, w = scr_vrect.width, h = scr_vrect.height;
    qboolean view, sent = false;
    byte to[256][3], map[256];
    int i, u, v;

    if (view_fade.percent <= 0 || g_rhi_hw_raster)
	return;
    if (gpu_walls.on && gpu_walls.num_surfs) {
	gpu_part_t p;
	byte key[8];

	memset(key, 0, sizeof(key));
	key[0] = 1;
	memcpy(key + 1, view_fade.color, 3);
	key[4] = (byte)view_fade.percent;
	memset(&p, 0, sizeof(p));
	p.x     = p.u = x;
	p.y     = p.v = y;
	p.end   = x + w;
	p.down  = y + h;
	p.scale = 1;
	p.over  = GpuWalls_OverFor(key, Draw_MakeFade);
	sent    = GpuWalls_Part(&p);
	if (!sent)
	    GpuWalls_Give();
    }
    view = gpu_layer.on && !gpu_layer.whole;
    if (!sent)
	GpuWalls_Over(y, h);
    Draw_FadeColours(to);
    for (i = 0; i < 256; i++)
	map[i] = palmap2[to[i][0] >> 2][to[i][1] >> 2][to[i][2] >> 2];
    if (view)
	map[LAYER_NOTHING] = LAYER_NOTHING;
    for (v = y; v < y + h; v++) {
	byte *out = vid.buffer + v * vid.rowbytes + x;

	if (sent && !gpu_layer.drawn[v])
	    continue;		/* nothing is there */
	if (sent)
	    GpuWalls_Over(v, 1);
	for (u = 0; u < w; u++)
	    out[u] = map[out[u]];
    }
}



#define CONBACK_CHAR_W	8
#define CONBACK_CHAR_H	8

static void
Draw_ScaledCharToConback(const qpic_t *conback, int num, byte *dest)
{
    int y;
    int drawlines = conback->height * CONBACK_CHAR_H / 200;
    int drawwidth = conback->width * CONBACK_CHAR_W / 320;
    int row       = num >> 4;
    int col       = num & 15;
    byte *source  = draw_chars + (row << 10) + (col << 3);
    int fstep     = 320 * 0x10000 / conback->width;

    for (y = 0; y < drawlines; y++, dest += conback->width)
    {
	int x;
	int f = 0;
	byte *src = source + (y * CONBACK_CHAR_H / drawlines) * 128;
	for (x = 0; x < drawwidth; x++, f += fstep)
	{
	    if (src[f >> 16])
		dest[x] = 0x60 + src[f >> 16];
	}
    }
}

/*
 * Draw_ConbackString
 *
 * This function draws a string to a very specific location on the console
 * background. The position is such that for a 320x200 background, the text
 * will be 6 pixels from the bottom and 11 pixels from the right. For other
 * sizes, the positioning is scaled so as to make it appear the same size and
 * at the same location.
 */
static void Draw_ConbackString(qpic_t *cb, const char *str)
{
    int x;
    size_t len = strlen(str);
    int row    = cb->height - ((CONBACK_CHAR_H + 6) * cb->height / 200);
    int col    = cb->width - ((11 + CONBACK_CHAR_W * len) * cb->width / 320);
    byte *dest = cb->data + cb->width * row + col;
    for (x = 0; x < len; x++)
	Draw_ScaledCharToConback(cb, str[x], dest + (x * CONBACK_CHAR_W *
						     cb->width / 320));
}


/*
================
Draw_ConsoleBackground

================
*/
void
Draw_ConsoleBackground(int lines)
{
    int x, y, v;
    const byte *src;
    byte *dest;
    int f, fstep;
    qpic_t *conback = Draw_CachePic("gfx/conback.lmp");

    /* hack the version number directly into the pic */
    if (!Standin_Active())	/* (Half-Life's own has none) */
	Draw_ConbackString(conback, stringify(TYR_VERSION));

    /* Phase 4r (re-attempt of 67c8f47 / Phase 4p, see
     * 02c3181 for the revert and 8a9268d / Phase 4q for
     * the unblocking scale > 1 pic intercept): forward
     * to the backend's overlay-queue intercept when
     * non-NULL.  The intercept queues a stretched-
     * bottom-portion quad after any prior 2D pushes so
     * earlier overlay entries (Sbar HUD pics / digits,
     * etc.) are covered, and later overlay pushes
     * (console-text characters from Con_DrawConsole's
     * character loop, menu pics from M_Draw) correctly
     * draw on top.  Must be called *after*
     * Draw_ConbackString above so the cached upload
     * captures the version-stamped pixels.  When the
     * field is NULL (SW backend, SW-only build),
     * Draw_ConsoleBackground falls through to its
     * original memcpy-into-vid.buffer behaviour. */
    if (g_rhi && g_rhi->queue_2d_console_background) {
	g_rhi->queue_2d_console_background(lines, conback);
	return;
    }

    /* draw the pic */
    {
	int lastv = -1;

	GpuWalls_Over(0, lines);
	dest = vid.conbuffer;

	for (y = 0; y < lines; y++, dest += vid.conrowbytes) {
	    v = (vid.conheight - lines + y) * conback->height / vid.conheight;
	    src = conback->data + v * conback->width;
	    /* A row the pic was scaled up into: the same bytes as the
	     * one above it */
	    if (v == lastv)
		memcpy(dest, dest - vid.conrowbytes, vid.conwidth);
	    else if (vid.conwidth == conback->width)
		for (x = 0; x < vid.conwidth; x++)
		    dest[x] = view_map[src[x]];
	    else {
		f = 0;
		fstep = conback->width * 0x10000 / vid.conwidth;
		for (x = 0; x < vid.conwidth; x += 4) {
		    dest[x] = view_map[src[f >> 16]];
		    f += fstep;
		    dest[x + 1] = view_map[src[f >> 16]];
		    f += fstep;
		    dest[x + 2] = view_map[src[f >> 16]];
		    f += fstep;
		    dest[x + 3] = view_map[src[f >> 16]];
		    f += fstep;
		}
	    }
	    lastv = v;
	}
    }
}


/*
=============
Draw_TileClear

This repeats a 64*64 tile graphic to fill the screen around a sized down
refresh window.
=============
*/
void
Draw_TileClear(int x, int y, int w, int h)
{
    const int tile_w = r_rectdesc.width, tile_h = r_rectdesc.height;
    const byte *psrc;
    byte *dest;
    int u, v, n;

    if (x < 0 || (unsigned)(x + w) > vid.width ||
	y < 0 || (unsigned)(y + h) > vid.height) {
	Sys_Error("%s: bad coordinates", __func__);
	return;
    }

    if (g_rhi && g_rhi->queue_2d_tile_clear) {
	g_rhi->queue_2d_tile_clear(x, y, w, h, draw_backtile);
	return;
    }

    if (w <= 0 || h <= 0)
	return;
    GpuWalls_Over(y, h);
    dest = (byte *)vid.buffer + y * vid.rowbytes + x;

    /* Each row of the tile once, and only as much of it as there is; what
     * comes after it, and the rows a tile further down, are the same */
    for (v = 0; v < h; v++, dest += vid.rowbytes) {
	if (v >= tile_h) {
	    memcpy(dest, dest - tile_h * vid.rowbytes, (size_t)w);
	    continue;
	}
	psrc = r_rectdesc.ptexbytes + ((y + v) % tile_h) * r_rectdesc.rowbytes;
	for (u = 0; u < w && u < tile_w; u++)
	    dest[u] = view_map[psrc[(x + u) % tile_w]];
	for (; u < w; u += n) {
	    n = u < w - u ? u : w - u;
	    memcpy(dest + u, dest, (size_t)n);
	}
    }
}


/*
=============
Draw_Fill

Fills a box of pixels with a single color
=============
*/
void Draw_Fill(int x, int y, int w, int h, int c)
{
    byte *dest;
    int u, v;

    if (x < 0 || x + w > vid.width || y < 0 || y + h > vid.height)
    {
	Con_Printf("Bad Draw_Fill(%d, %d, %d, %d, %c)\n", x, y, w, h, c);
	return;
    }

    /* Phase 4t: forward to the backend's solid-color
     * intercept when non-NULL.  See queue_2d_fill in
     * rhi.h for semantics.  When NULL (SW backend),
     * fall through to the original vid.buffer loop. */
    if (g_rhi && g_rhi->queue_2d_fill) {
	g_rhi->queue_2d_fill(x, y, w, h, c);
	return;
    }

    {
	const byte colour = view_map[c & 255];
	GpuWalls_Over(y, h);
	dest = vid.buffer + y * vid.rowbytes + x;
	for (v = 0; v < h; v++, dest += vid.rowbytes)
	    for (u = 0; u < w; u++)
		dest[u] = colour;
    }
}

/* ============================================================================= */

/*
================
Draw_FadeScreen

================
*/
void Draw_FadeScreen(void)
{
   int x, y;

   /* Phase 4t: forward to the backend's full-screen
    * checkerboard-fade intercept when non-NULL.  See
    * queue_2d_fade_screen in rhi.h.  When NULL (SW
    * backend), fall through to the original vid.buffer
    * checkerboard write. */
   if (g_rhi && g_rhi->queue_2d_fade_screen) {
      g_rhi->queue_2d_fade_screen();
      return;
   }

   GpuWalls_Over(0, vid.height);
   for (y = 0; y < vid.height; y++)
   {
      byte *pbuf = (byte *)(vid.buffer + vid.rowbytes * y);
      int t      = (y & 1) << 1;

      for (x = 0; x < vid.width; x++) {
         if ((x & 3) != t)
            pbuf[x] = 0;
      }
   }
}

/* ============================================================================= */

/*
================
Draw_BeginDisc

Draws the little blue disc in the corner of the screen.
Call before beginning any disc IO.
================
*/
void Draw_BeginDisc(void)
{
    /* Disc IO can start before Draw_Init has found the pic */
    if (!draw_disc)
	return;
    D_BeginDirectRect(vid.width - 24, 0, draw_disc->data, 24, 24);
}

/*
================
Draw_EndDisc

Erases the disc icon.
Call after completing any disc IO
================
*/
void Draw_EndDisc(void)
{
    D_EndDirectRect(vid.width - 24, 0, 24, 24);
}

/* (forget.h) */
void Draw_Forget(void)
{
   FORGET(r_rectdesc);
   FORGET(draw_chars);
   FORGET(view_fade);
   FORGET(draw_disc);
   FORGET(draw_backtile);
   FORGET(menu_cachepics);
   FORGET(menu_numcachepics);
   FORGET(draw_made);
   FORGET(draw_ready);
}
