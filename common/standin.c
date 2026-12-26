/*
Copyright (C) 2026 The libretro team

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
/* standin.c -- what is made up in the place of Quake's
 *
 * Half-Life has levels, models and sounds; the menus, the letters and the
 * colours the core draws with are files of Quake's.  Played without those,
 * from a disc of Half-Life's and nothing else, they are made here: in
 * Half-Life's own letters (hl_font.c), or plain ones of ours.  And they are
 * where Quake is there as well: a game of Half-Life's looks like itself.
 */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <compat/posix_string.h>
#include <file/file_path.h>

#include "forget.h"
#include "quakedef.h"
#include "common.h"
#include "h2_server.h"
#include "hl_font.h"
#include "hl_server.h"
#include "halflife.h"
#include "standin.h"
#include "wad.h"
#include "zone.h"

/* ' ' to '~', five columns each, the lowest bit on top */
static const byte letters[95][5] = {
    {0,0,0,0,0}, {0,0,0x5f,0,0}, {0,7,0,7,0}, {0x14,0x7f,0x14,0x7f,0x14},
    {0x24,0x2a,0x7f,0x2a,0x12}, {0x23,0x13,8,0x64,0x62}, {0x36,0x49,0x55,0x22,0x50},
    {0,5,3,0,0}, {0,0x1c,0x22,0x41,0}, {0,0x41,0x22,0x1c,0}, {0x14,8,0x3e,8,0x14},
    {8,8,0x3e,8,8}, {0,0x50,0x30,0,0}, {8,8,8,8,8}, {0,0x60,0x60,0,0},
    {0x20,0x10,8,4,2}, {0x3e,0x51,0x49,0x45,0x3e}, {0,0x42,0x7f,0x40,0},
    {0x42,0x61,0x51,0x49,0x46}, {0x21,0x41,0x45,0x4b,0x31}, {0x18,0x14,0x12,0x7f,0x10},
    {0x27,0x45,0x45,0x45,0x39}, {0x3c,0x4a,0x49,0x49,0x30}, {1,0x71,9,5,3},
    {0x36,0x49,0x49,0x49,0x36}, {6,0x49,0x49,0x29,0x1e}, {0,0x36,0x36,0,0},
    {0,0x56,0x36,0,0}, {8,0x14,0x22,0x41,0}, {0x14,0x14,0x14,0x14,0x14},
    {0,0x41,0x22,0x14,8}, {2,1,0x51,9,6}, {0x32,0x49,0x79,0x41,0x3e},
    {0x7e,0x11,0x11,0x11,0x7e}, {0x7f,0x49,0x49,0x49,0x36}, {0x3e,0x41,0x41,0x41,0x22},
    {0x7f,0x41,0x41,0x22,0x1c}, {0x7f,0x49,0x49,0x49,0x41}, {0x7f,9,9,9,1},
    {0x3e,0x41,0x49,0x49,0x7a}, {0x7f,8,8,8,0x7f}, {0,0x41,0x7f,0x41,0},
    {0x20,0x40,0x41,0x3f,1}, {0x7f,8,0x14,0x22,0x41}, {0x7f,0x40,0x40,0x40,0x40},
    {0x7f,2,0xc,2,0x7f}, {0x7f,4,8,0x10,0x7f}, {0x3e,0x41,0x41,0x41,0x3e},
    {0x7f,9,9,9,6}, {0x3e,0x41,0x51,0x21,0x5e}, {0x7f,9,0x19,0x29,0x46},
    {0x46,0x49,0x49,0x49,0x31}, {1,1,0x7f,1,1}, {0x3f,0x40,0x40,0x40,0x3f},
    {0x1f,0x20,0x40,0x20,0x1f}, {0x3f,0x40,0x38,0x40,0x3f}, {0x63,0x14,8,0x14,0x63},
    {7,8,0x70,8,7}, {0x61,0x51,0x49,0x45,0x43}, {0,0x7f,0x41,0x41,0},
    {2,4,8,0x10,0x20}, {0,0x41,0x41,0x7f,0}, {4,2,1,2,4}, {0x40,0x40,0x40,0x40,0x40},
    {0,1,2,4,0}, {0x20,0x54,0x54,0x54,0x78}, {0x7f,0x48,0x44,0x44,0x38},
    {0x38,0x44,0x44,0x44,0x20}, {0x38,0x44,0x44,0x48,0x7f}, {0x38,0x54,0x54,0x54,0x18},
    {8,0x7e,9,1,2}, {0xc,0x52,0x52,0x52,0x3e}, {0x7f,8,4,4,0x78}, {0,0x44,0x7d,0x40,0},
    {0x20,0x40,0x44,0x3d,0}, {0x7f,0x10,0x28,0x44,0}, {0,0x41,0x7f,0x40,0},
    {0x7c,4,0x18,4,0x78}, {0x7c,8,4,4,0x78}, {0x38,0x44,0x44,0x44,0x38},
    {0x7c,0x14,0x14,0x14,8}, {8,0x14,0x14,0x18,0x7c}, {0x7c,8,4,4,8},
    {0x48,0x54,0x54,0x54,0x20}, {4,0x3f,0x44,0x40,0x20}, {0x3c,0x40,0x40,0x20,0x7c},
    {0x1c,0x20,0x40,0x20,0x1c}, {0x3c,0x40,0x30,0x40,0x3c}, {0x44,0x28,0x10,0x28,0x44},
    {0xc,0x50,0x50,0x50,0x3c}, {0x44,0x64,0x54,0x4c,0x44}, {0,8,0x36,0x41,0},
    {0,0,0x7f,0,0}, {0,0x41,0x36,8,0}, {8,8,0x2a,0x1c,8}
};

static qboolean standin;

/* Sixteen to a row, from dark to light but where light says so: as the
 * core expects of a palette (blood, fire, water and dust have their places)
 * and with what Half-Life's pictures are made of */
static const struct { byte dark[3], light[3], back; } ramps[14] = {
    {{0, 0, 0}, {235, 235, 235}, 0}, {{12, 9, 6}, {150, 118, 82}, 0},
    {{10, 11, 16}, {142, 148, 172}, 0}, {{8, 9, 4}, {126, 128, 84}, 0},
    {{10, 0, 0}, {190, 12, 8}, 0}, {{20, 16, 4}, {196, 160, 44}, 0},
    {{24, 8, 0}, {255, 170, 56}, 1}, {{16, 8, 6}, {226, 176, 140}, 0},
    {{14, 10, 14}, {150, 126, 146}, 1}, {{14, 6, 6}, {186, 110, 90}, 1},
    {{16, 13, 10}, {206, 190, 162}, 1}, {{4, 12, 8}, {96, 160, 116}, 1},
    {{22, 18, 2}, {252, 232, 100}, 1}, {{0, 4, 16}, {84, 148, 236}, 1}
};

static byte *
Standin_Palette(int *size)
{
    byte *pal = (byte *)malloc(768), *p = pal;
    int i, j, k;

    if (!pal)
	return NULL;
    for (i = 0; i < 14; i++)
	for (j = 0; j < 16; j++) {
	    const int n = ramps[i].back ? 15 - j : j;
	    for (k = 0; k < 3; k++)
		*p++ = (byte)(ramps[i].dark[k]
			      + (ramps[i].light[k] - ramps[i].dark[k]) * n / 15);
	}
    /* these shine: fire, and the end of the list */
    for (j = 0; j < 16; j++) {
	*p++ = (byte)(96 + j * 159 / 15);
	*p++ = (byte)(j * j * 240 / 225);
	*p++ = (byte)(j * j * j * 160 / 3375);
    }
    for (j = 0; j < 16; j++) {
	static const byte last[16][3] = {
	    {120, 0, 0}, {200, 0, 0}, {255, 60, 40}, {0, 120, 0}, {0, 200, 60},
	    {120, 255, 140}, {0, 60, 160}, {0, 120, 255}, {120, 200, 255},
	    {255, 160, 0}, {255, 208, 64}, {255, 244, 160}, {160, 80, 255},
	    {210, 170, 255}, {255, 255, 255}, {159, 91, 83}
	};
	for (k = 0; k < 3; k++)
	    *p++ = last[j][k];
    }
    *size = 768;
    return pal;
}

/* Every colour in 64 lights, the 32nd as it is */
static byte *
Standin_Colormap(int *size)
{
    byte *map = (byte *)malloc(16385), *pal;
    int l, i, k, n;

    pal = Standin_Palette(&n);
    if (!map || !pal) {
	free(map);
	free(pal);
	return NULL;
    }
    for (l = 0; l < 64; l++)
	for (i = 0; i < 256; i++) {
	    int rgb[3], best = 0, least = 0x7fffffff;
	    if (i >= 224 || l == 32) {
		map[l * 256 + i] = (byte)i;
		continue;
	    }
	    for (k = 0; k < 3; k++) {
		rgb[k] = pal[i * 3 + k] * (64 - l) / 32;
		if (rgb[k] > 255)
		    rgb[k] = 255;
	    }
	    for (k = 0; k < 224; k++) {
		const int r = pal[k * 3] - rgb[0], g = pal[k * 3 + 1] - rgb[1];
		const int b = pal[k * 3 + 2] - rgb[2];
		const int d = r * r * 3 + g * g * 5 + b * b * 2;
		if (d < least) {
		    least = d;
		    best = k;
		}
	    }
	    map[l * 256 + i] = (byte)best;
	}
    map[16384] = 32;
    free(pal);
    *size = 16385;
    return map;
}

/* A line of large letters into a picture, 24 high for each time the scale;
 * how wide it is */
static int
Standin_Text(byte *pic, int width, int height, int x, int y, int scale,
	     const char *text, int light, int dark)
{
    int c, r, i, j;

    if (HL_FontReady())
	return HL_FontInto(pic, width, height, x, y, text, light != 0xc0);
    for (; *text; text++, x += 6 * scale) {
	const byte *l = letters[(byte)*text >= 32 && (byte)*text < 127 ? *text - 32 : 0];
	for (c = 0; c < 5 && pic; c++)
	    for (r = 0; r < 8; r++) {
		if (!(l[c] & (1 << r)))
		    continue;
		for (j = 0; j < scale; j++)
		    for (i = 0; i < scale; i++) {
			const int px = x + c * scale + i, py = y + r * scale + j;
			if (px >= 0 && px < width && py >= 0 && py < height)
			    pic[py * width + px] = (byte)(light + (dark - light) * r / 7);
		    }
	    }
    }
    return x;
}

static byte *
Standin_Pic(int width, int height, int fill, int *size)
{
    byte *p = (byte *)malloc((size_t)width * height + 8);
    int dims[2];

    if (!p)
	return NULL;
    dims[0] = LittleLong(width);
    dims[1] = LittleLong(height);
    memcpy(p, dims, 8);
    memset(p + 8, fill, (size_t)width * height);
    *size = width * height + 8;
    return p;
}

/* The console's back: Half-Life has one */
static byte *
Standin_Conback(int *size)
{
    byte *p = Standin_Pic(320, 200, 0, size), *w;
    unsigned long length;
    int mark, i, n, ofs;

    if (!p)
	return NULL;
    for (i = 0; i < 320 * 200; i++)
	p[8 + i] = (byte)(1 + (200 - i / 320) / 80);
    mark = Hunk_LowMark();
    w = (byte *)COM_LoadHunkFile("cached.wad");
    length = w ? (unsigned long)com_filesize : 0;
    if (length > 12 && !memcmp(w, "WAD3", 4)) {
	n = LittleLong(((const int *)(const void *)w)[1]);
	ofs = LittleLong(((const int *)(const void *)w)[2]);
	for (i = 0; i < n && ofs >= 0 && (unsigned long)ofs + 32ul * (i + 1) <= length; i++) {
	    const byte *e = w + ofs + 32 * i;
	    int at;
	    byte map[256];
	    memcpy(&at, e, 4);
	    at = LittleLong(at);
	    if (strncasecmp((const char *)e + 16, "conback", 8) || at < 0
		|| (unsigned long)at + 8 + 64000 + 2 + 768 > length)
		continue;
	    if (LittleLong(*(const int *)(const void *)(w + at)) != 320
		|| LittleLong(*(const int *)(const void *)(w + at + 4)) != 200)
		continue;
	    HL_PaletteMap(map, w + at + 8 + 64000 + 2, 256);
	    for (n = 0; n < 64000; n++)
		p[8 + n] = map[w[at + 8 + n]];
	    break;
	}
    }
    Hunk_FreeToLowMark(mark);
    return p;
}

/* By the directory it is in */
static const char *
Standin_Game(void)
{
    const char *dir = COM_HalfLifeDir(0);

    dir = dir ? path_basename(dir) : "";
    return !strcasecmp(dir, "bshift") ? "BLUE SHIFT"
	: !strcasecmp(dir, "gearbox") ? "OPPOSING FORCE" : "HALF-LIFE";
}

static byte *
Standin_Menu(const char *name, int *size)
{
    static const struct { const char *name, *text; } titles[] = {
	{"ttl_main", "HALF-LIFE"}, {"ttl_sgl", "NEW GAME"}, {"p_load", "LOAD"},
	{"p_save", "SAVE"}, {"p_multi", "MULTIPLAYER"}, {"p_option", "OPTIONS"},
	{"ttl_cstm", "CONTROLS"}, {"loading", "LOADING"}, {"pause", "PAUSED"},
	{"ranking", "RANKING"}, {"complete", "COMPLETE"}, {"finale", "THE END"}
    };
    static const char *const items[3][5] = {
	{"Single Player", "Multiplayer", "Options", "Quit", ""},
	{"New Game", "Load", "Save", "", ""},
	{"Join a Game", "New Game", "Setup", "", ""}
    };
    byte *p;
    int i;

    for (i = 0; i < (int)(sizeof(titles) / sizeof(titles[0])); i++)
	if (!strcmp(titles[i].name, name)) {
	    const char *text = i ? titles[i].text : Standin_Game();
	    const int wide = Standin_Text(NULL, 0, 0, 0, 0, 3, text, 0, 0);
	    p = Standin_Pic(wide, 24, 255, size);
	    if (p)
		Standin_Text(p + 8, wide, 24, 0, 0, 3, text, 0xc0, 0xc9);
	    return p;
	}
    if (!strcmp(name, "mainmenu") || !strcmp(name, "sp_menu") || !strcmp(name, "mp_menu")) {
	p = Standin_Pic(240, 112, 255, size);
	for (i = 0; p && i < 5; i++)
	    Standin_Text(p + 8, 240, 112, 0, i * 20 + (HL_FontReady() ? 0 : 2), 2,
			 items[name[0] == 's' ? 1 : name[1] == 'p' ? 2 : 0][i], 0x0e, 0x09);
	return p;
    }
    if (!strncmp(name, "menudot", 7)) {
	const int n = name[7] >= '1' && name[7] <= '6' ? name[7] - '1' : 0;
	p = Standin_Pic(16, 20, 255, size);
	if (p)
	    Standin_Text(p + 8, 16, 20, n < 3 ? n : 6 - n, 2, 2, ">", 0xc0, 0xc9);
	return p;
    }
    if (!strncmp(name, "box_", 4))
	return Standin_Pic(name[4] && name[5] == 'm' ? 16 : 8, 8, 1, size);
    if (!strcmp(name, "conback"))
	return Standin_Conback(size);
    if (!strcmp(name, "qplaque"))
	return Standin_Pic(32, 144, 255, size);
    if (!strncmp(name, "help", 4))
	return Standin_Pic(320, 200, 0, size);
    if (!strcmp(name, "menuplyr"))
	return Standin_Pic(48, 56, 255, size);
    if (!strcmp(name, "bigbox"))
	return Standin_Pic(72, 72, 255, size);
    return Standin_Pic(24, 24, 255, size);
}

static const char standin_rc[] =
    "exec default.cfg\nexec config.cfg\nmenu_main\nexec autoexec.cfg\nstuffcmds\n";
static const char standin_cfg[] =
    "unbindall\nbind LALT +strafe\nbind , +moveleft\nbind . +moveright\n"
    "bind UPARROW +forward\nbind DOWNARROW +back\nbind LEFTARROW +left\n"
    "bind RIGHTARROW +right\nbind LSHIFT +speed\nbind SPACE +jump\n"
    "bind LCTRL +duck\nbind ENTER +attack\nbind MOUSE1 +attack\nbind MOUSE2 +attack2\n"
    "bind PAUSE pause\nbind TAB +showscores\nbind t messagemode\nbind y messagemode2\nbind ESCAPE togglemenu\nbind ~ toggleconsole\n"
    "bind ` toggleconsole\nbind F6 \"save quick\"\nbind F9 \"load quick\"\n"
    "bind F2 menu_save\nbind F3 menu_load\nbind F4 menu_options\nbind F10 quit\n"
    "bind 1 \"impulse 1\"\nbind 2 \"impulse 2\"\nbind 3 \"impulse 3\"\n"
    "bind 4 \"impulse 4\"\nbind 5 \"impulse 5\"\nbind w +forward\nbind s +back\nbind a +moveleft\n"
    "bind d +moveright\nbind e +use\nbind r +reload\nbind f \"impulse 100\"\n"
    "bind q invprev\nbind MWHEELUP invprev\nbind MWHEELDOWN invnext\n+mlook\ncl_forwardspeed 400\ncl_backspeed 400\ncl_sidespeed 400\n";

/* A file that is Quake's, malloc'd.  NULL: Quake's own is wanted, or it can
 * do without that one. */
byte *
Standin_File(const char *path, int *size)
{
    char name[32];
    const char *text = NULL;
    byte *p;

    if (!standin)
	return NULL;
    if (!strcmp(path, "gfx/palette.lmp"))
	return Standin_Palette(size);
    if (!strcmp(path, "gfx/colormap.lmp"))
	return Standin_Colormap(size);
    if (!strcmp(path, "quake.rc"))
	text = standin_rc;
    else if (!strcmp(path, "default.cfg"))
	text = standin_cfg;
    if (text) {
	*size = (int)strlen(text);
	p = (byte *)malloc((size_t)*size + 1);
	if (p)
	    memcpy(p, text, (size_t)*size + 1);
	return p;
    }
    if (!strncmp(path, "gfx/", 4) && strlen(path) < 32
	&& COM_CheckExtension(path, ".lmp")) {
	strcpy(name, path + 4);
	if (strlen(name) > 4 && !strchr(name, '/')) {
	    name[strlen(name) - 4] = 0;
	    if (strcmp(name, "pop"))
		return Standin_Menu(name, size);
	}
    }
    return NULL;
}

/* Sounds of the menus' that both have */
const char *
Standin_Name(const char *path)
{
    static char other[40];

    if (hexen2_game && !strncmp(path, "sound/misc/menu", 15) && strlen(path) <= 24) {
	snprintf(other, sizeof(other), "sound/raven/%s", path + 11);
	return other;
    }
    if (!standin || strncmp(path, "sound/misc/menu", 15) || strlen(path) > 24)
	return path;
    snprintf(other, sizeof(other), "sound/common/%s", path + 11);
    return other;
}

static byte *standin_chars, *standin_none, *standin_tile;

/* A picture by its name out of gfx.wad */
void *
Standin_Lump(const char *name)
{
    int i, x, y, size;

    if (!standin)
	return NULL;
    if (!strcmp(name, "conchars")) {
	if (!standin_chars) {
	    standin_chars = (byte *)calloc(1, 128 * 128);
	    if (!standin_chars)
		return NULL;
	    for (i = 0; i < 256; i++) {
		const int n = i & 127;
		byte *to = standin_chars + (i >> 4) * 1024 + (i & 15) * 8;
		char s[2];
		const int light = i & 128 ? 0xc0 : 0x0f, dark = i & 128 ? 0xc7 : 0x0a;
		s[0] = n >= 0x12 && n < 0x1c ? (char)(n - 0x12 + '0')
		    : n == 13 || n == 0x11 ? '>' : n == 0x10 ? '<' : n == 11 ? '_' : (char)n;
		s[1] = 0;
		for (y = 0; y < 8; y++)
		    memset(to + y * 128, 0, 8);
		if (i >= 128 && i <= 130)	/* the rail of a slider, */
		    for (y = 3; y < 5; y++)
			memset(to + y * 128, 6, 8);
		else if (i == 131)		/* and what slides */
		    for (y = 1; y < 7; y++)
			memset(to + y * 128 + 2, 0xc3, 4);
		else
		    for (x = 0; x < 5; x++)
			for (y = 0; y < 7 && s[0] >= 32 && s[0] < 127; y++)
			    if (letters[s[0] - 32][x] & (1 << y))
				to[y * 128 + x + 1] = (byte)(light + (dark - light) * y / 6);
	    }
	}
	return standin_chars;
    }
    if (!strcmp(name, "backtile")) {
	if (!standin_tile) {
	    standin_tile = Standin_Pic(64, 64, 2, &size);
	    for (i = 0; standin_tile && i < 4096; i++)
		standin_tile[8 + i] = (byte)(2 + ((i ^ (i >> 6)) & 1));
	}
	return standin_tile;
    }
    if (!standin_none)
	standin_none = Standin_Pic(24, 24, 255, &size);
    return standin_none;
}

qboolean
Standin_Active(void)
{
    return standin;
}

/* Called when it is known where files are */
void
Standin_Init(void)
{
    standin = false;
    if (COM_HalfLifeDir(0)
	&& (HL_HasLibrary() || !COM_FileExists("gfx/palette.lmp")))
	standin = true;
}

/* (forget.h) */
void Standin_Forget(void)
{
   FORGET(standin);
   free(standin_chars);
   free(standin_none);
   free(standin_tile);
   standin_chars = standin_none = standin_tile = NULL;
}
