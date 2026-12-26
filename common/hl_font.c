/*
Copyright (C) 1996-1997 Id Software, Inc.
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
/* hl_font.c -- Half-Life's letters
 *
 * Its GFX.WAD has two sorts, each as wide as it needs to be: CONCHARS, 12
 * high, and CREDITSFONT, 19 high.  They take the place of Quake's, which are
 * all 8 by 8, wherever something is written while a game of Half-Life's is
 * played.  A place for one of Quake's letters is 8 by 8 times the scale:
 * these are drawn as large as goes into such a line.
 */

#include <stdlib.h>
#include <string.h>

#include "compat/strl.h"

#include "quakedef.h"
#include "common.h"
#include "draw.h"
#include "halflife.h"
#include "hl_font.h"
#include "hl_local.h"
#include "standin.h"
#include "sys.h"

#define FONT_ORANGE 128		/* as Quake's second half is another colour */

typedef struct {
    int high, rows;
    qpic_t *light;		/* how bright, for what is added to the view */
    qpic_t *pic[2];		/* in colours: white, and orange */
    drawpart_t at[128];		/* w 0: it has none */
} hl_font_t;

static hl_font_t hl_fonts[2];
static qboolean hl_fontready;

static qpic_t *
Font_Pic(int rows)
{
    qpic_t *pic = (qpic_t *)calloc(1, sizeof(*pic) + 256 * (size_t)rows);

    if (pic) {
	pic->width = 256;
	pic->height = rows;
    }
    return pic;
}

static void
Font_Free(hl_font_t *font)
{
    free(font->light);
    free(font->pic[0]);
    free(font->pic[1]);
    memset(font, 0, sizeof(*font));
}

/* A lump of letters: its width, its height, letters in a row, how high they
 * are, 256 of where each is and how wide, the picture, and its colours */
static qboolean
Font_Read(hl_font_t *font, const byte *f, int size)
{
    static const byte shades[2][3] = { { 240, 240, 240 }, { 255, 180, 30 } };
    byte bright[256], map[2][256], rgb[768];
    const byte *pal, *in;
    int rows, i, j, k, most = 1;

    if (size < 1040)
	return false;
    rows = f[4] | f[5] << 8;
    font->high = f[12];
    if (rows < 1 || rows > 512 || font->high < 1 || font->high > rows
	|| size - 1040 - 2 - 768 < rows * 256)
	return false;
    in = f + 1040;
    pal = in + rows * 256 + 2;
    font->rows = rows;
    font->light = Font_Pic(rows + font->high);
    font->pic[0] = Font_Pic(rows + font->high);
    font->pic[1] = Font_Pic(rows + font->high);
    if (!font->light || !font->pic[0] || !font->pic[1])
	return false;

    for (i = 0; i < 256; i++, pal += 3) {
	const int c = qmax(pal[0], qmax(pal[1], pal[2]));
	bright[i] = (byte)(i == 255 ? 0 : c);
    }
    for (i = 0; i < 128; i++) {
	drawpart_t *at = &font->at[i];
	const byte *p = f + 16 + i * 4;
	at->s = p[0];
	at->t = p[1];
	at->w = (short)(p[2] | p[3] << 8);
	at->h = (short)font->high;
	if (at->w < 0 || at->s + at->w > 256 || at->t + at->h > rows)
	    at->w = 0;
	for (j = 0; at->w && j < at->h; j++)
	    for (k = 0; k < at->w; k++)
		most = qmax(most, bright[in[(at->t + j) * 256 + at->s + k]]);
    }
    /* (what is dark is the edge about a letter, which would lie over the
     * line above) */
    for (i = 0; i < 256; i++) {
	const int c = qmin(255, bright[i] * 255 / most);
	bright[i] = (byte)(c < 60 && font->high < 16 ? 0 : c);
    }
    for (k = 0; k < 2; k++) {
	for (i = 0; i < 256; i++)
	    for (j = 0; j < 3; j++)
		rgb[i * 3 + j] = (byte)(shades[k][j] * bright[i] / 255);
	HL_PaletteMap(map[k], rgb, 256);
	for (i = 0; i < 256; i++)
	    if (bright[i] < 40)
		map[k][i] = 255;
    }
    for (i = 0; i < rows * 256; i++) {
	font->light->data[i] = bright[in[i]];
	font->pic[0]->data[i] = map[0][in[i]];
	font->pic[1]->data[i] = map[1][in[i]];
    }
    return true;
}

/* CREDITSFONT has strokes in the place of what no title needs.  Those are made
 * out of the others, in a line of them more below it: < is where 127 goes. */
static void
Font_Mend(hl_font_t *font)
{
    static const struct { byte make, from, how; } mend[] = {
	{ '<', 127, 0 }, { '>', 127, 1 }, { '\\', '/', 1 }, { '=', '-', 2 }
    };
    qpic_t *pics[3];
    int i, k, x, y, left = 0;

    pics[0] = font->light;
    pics[1] = font->pic[0];
    pics[2] = font->pic[1];
    for (i = 0; i < 4; i++) {
	const drawpart_t at = font->at[mend[i].from];
	drawpart_t *to = &font->at[mend[i].make];
	*to = at;
	to->s = left;
	to->t = font->rows;
	left += at.w;
	for (k = 0; k < 3 && at.w && left <= 256; k++)
	    for (y = 0; y < at.h; y++)
		for (x = 0; x < at.w; x++) {
		    const byte *in = pics[k]->data + at.t * 256 + at.s;
		    const int none = k ? 255 : 0;
		    int c = in[y * 256 + (mend[i].how == 1 ? at.w - 1 - x : x)];
		    if (mend[i].how == 2) {	/* twice, up and down */
			const int up = y + 2 < at.h ? in[(y + 2) * 256 + x] : none;
			const int down = y >= 2 ? in[(y - 2) * 256 + x] : none;
			c = up != none ? up : down;
		    }
		    pics[k]->data[(to->t + y) * 256 + to->s + x] = (byte)c;
		}
    }
}

/* Once the palette is there, and before anything is drawn.  (In small
 * letters the file's name is Quake's own, see COM_NotHere.) */
void
HL_FontInit(void)
{
    static const char *const names[2] = { "CONCHARS", "CREDITSFONT" };
    qboolean got[2] = { false, false };
    byte *wad;
    int len, count, at, i, k;

    hl_fontready = false;
    Font_Free(&hl_fonts[0]);
    Font_Free(&hl_fonts[1]);
    if (!Standin_Active())
	return;
    wad = HL_LoadFile("GFX.WAD", &len);
    if (wad && len >= 12 && !memcmp(wad, "WAD3", 4)) {
	memcpy(&count, wad + 4, 4);
	memcpy(&at, wad + 8, 4);
	count = LittleLong(count);
	at = LittleLong(at);
	for (i = 0; i < count && at >= 12 && at <= len - 32; i++, at += 32) {
	    int pos;
	    memcpy(&pos, wad + at, 4);
	    pos = LittleLong(pos);
	    for (k = 0; k < 2; k++)
		if (!got[k] && pos >= 0 && pos < len
		    && !strncasecmp((const char *)wad + at + 16, names[k], 12))
		    got[k] = Font_Read(&hl_fonts[k], wad + pos, len - pos);
	}
    }
    free(wad);
    hl_fontready = got[0] && got[1];
    if (hl_fontready)
	Font_Mend(&hl_fonts[1]);
    if (!hl_fontready) {
	Font_Free(&hl_fonts[0]);
	Font_Free(&hl_fonts[1]);
    }
}

qboolean
HL_FontReady(void)
{
    return hl_fontready;
}

void
HL_FontShutdown(void)
{
    hl_fontready = false;
    Font_Free(&hl_fonts[0]);
    Font_Free(&hl_fonts[1]);
}

/* Those of Quake's that are no letters: what stands for them here */
static int
Font_Letter(int num)
{
    const int c = num & 127;

    if (c >= 0x12 && c < 0x1c)
	return c - 0x12 + '0';
    if (c >= 0x1d && c < 0x20)
	return '-';
    if (c == 0x10)
	return '[';
    if (c == 0x11)
	return ']';
    if (c == 13)
	return '>';
    return c == 11 ? '_' : c < 32 ? ' ' : c;
}

/* Of the two the one that goes into a line of 8 times the scale, and how many
 * times as large */
static const hl_font_t *
Font_For(int scale, int *times)
{
    *times = scale < 4 ? 1 : scale / 2;
    return &hl_fonts[scale >= 2];
}

static void
Font_Draw(const hl_font_t *font, int x, int y, int num, int scale, int times)
{
    const drawpart_t *at = &font->at[Font_Letter(num)];

    if (at->w && Font_Letter(num) != ' ')
	Draw_Part(x, y + (8 * scale - font->high * times) / 2,
		  font->pic[(num & FONT_ORANGE) != 0], at, times, NULL);
}

/* One in the middle of the place it has among Quake's.  Not a slider's. */
qboolean
HL_FontChar(int x, int y, int num, int scale)
{
    const hl_font_t *font;
    int times;

    num &= 255;
    if (!hl_fontready || (num >= 128 && num <= 131))
	return false;
    font = Font_For(scale, &times);
    Font_Draw(font, x + (8 * scale - font->at[Font_Letter(num)].w * times) / 2, y,
	      num, scale, times);
    return true;
}

/* A line, of len or up to its end, and how wide it is.  Behind two spaces and
 * more a letter is no further left than where it would be of Quake's, for
 * what is laid out in columns.  half: 128 to have it all in orange. */
static int
Font_Line(int x, int y, const char *s, int len, int half, int scale, qboolean draw)
{
    int times, i, spaces = 0, wide = 0, end = 0;
    const hl_font_t *font = Font_For(scale, &times);

    for (i = 0; (len < 0 || i < len) && s[i]; i++) {
	const int num = (byte)s[i] | half, c = Font_Letter(num);
	if (c == ' ')
	    spaces++;
	else {
	    if (spaces > 1)
		wide = qmax(wide, i * 8 * scale);
	    spaces = 0;
	    if (draw)
		Font_Draw(font, x + wide, y, num, scale, times);
	}
	wide += font->at[c].w * times;
	if (c != ' ')
	    end = wide;
    }
    return end;
}

int
HL_FontWidth(const char *s, int len, int scale)
{
    return Font_Line(0, 0, s, len, 0, scale, false);
}

void
HL_FontLine(int x, int y, const char *s, int len, int half, int scale)
{
    Font_Line(x, y, s, len, half, scale, true);
}

/* For the titles over the view, which are light */
const qpic_t *
HL_FontLight(int big, int c, const drawpart_t **at)
{
    *at = &hl_fonts[big].at[c & 127];
    return hl_fonts[big].light;
}

/* The large ones into a picture of the menu's, 19 to a line and as wide as it
 * comes to; pic NULL: only how wide */
int
HL_FontInto(byte *pic, int width, int height, int x, int y, const char *s, qboolean orange)
{
    const hl_font_t *font = &hl_fonts[1];
    int i, j;

    for (; *s; s++) {
	const drawpart_t *at = &font->at[Font_Letter((byte)*s)];
	const byte *in = font->pic[orange]->data + at->t * 256 + at->s;
	for (j = 0; pic && j < at->h; j++)
	    for (i = 0; i < at->w; i++)
		if (in[j * 256 + i] != 255 && x + i >= 0 && x + i < width
		    && y + j >= 0 && y + j < height)
		    pic[(y + j) * width + x + i] = in[j * 256 + i];
	x += at->w;
    }
    return x;
}

/* For the renderers that want it all before the level starts */
void
HL_FontPics(void (*each)(const qpic_t *pic, qboolean light))
{
    int i;

    for (i = 0; i < 2 && hl_fontready; i++) {
	each(hl_fonts[i].light, true);
	each(hl_fonts[i].pic[0], false);
	each(hl_fonts[i].pic[1], false);
    }
}
