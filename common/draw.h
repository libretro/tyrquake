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

#ifndef DRAW_H
#define DRAW_H

#include "wad.h"

/* draw.h -- these are the only functions outside the refresh allowed */
/* to touch the vid buffer */

extern const qpic_t *draw_disc;	/* also used on sbar */
extern byte *draw_chars;

void Draw_Init(void);
void Draw_ColourTables(void);	/* the level has another palette (hl_palette.c) */
void Draw_Character(int x, int y, int num);
void Draw_Pic(int x, int y, const qpic_t *pic);
void Draw_TransPic(int x, int y, const qpic_t *pic);
void Draw_TransPicTranslate(int x, int y, const qpic_t *pic,
			    byte *translation);
void Draw_ConsoleBackground(int lines);
void Draw_BeginDisc(void);
void Draw_EndDisc(void);
void Draw_TileClear(int x, int y, int w, int h);
void Draw_Fill(int x, int y, int w, int h, int c);
void Draw_FadeScreen(void);
void Draw_String(int x, int y, char *str);
void *Draw_PicFromWad(const char *name);
qpic_t *Draw_CachePic(const char *path);
void Draw_PrecachePics(void (*each)(const qpic_t *pic));

void Draw_Crosshair(void);

/* Scaled (pixel-doubled) entry points. The integer 'scale' is typically
 * SCR_GetUIScale(); pass 1 for unscaled (which falls through to the
 * non-Scaled functions). Destination (x, y) and Fill widths/heights
 * are in *physical* screen pixels; pic dimensions and character cells
 * scale by the factor. See draw.c for the full contract. */
void Draw_PicScaled(int x, int y, const qpic_t *pic, int scale);
void Draw_TransPicScaled(int x, int y, const qpic_t *pic, int scale);
void Draw_TransPicTranslateScaled(int x, int y, const qpic_t *pic,
				  byte *translation, int scale);
void Draw_CharacterScaled(int x, int y, int num, int scale);
void Draw_StringScaled(int x, int y, char *str, int scale);

/* A part of a pic whose bytes are not colours but how much of one, tint, is
 * added to what is there; or, with no tint, are colours and 255 is nothing.
 * No pic: all of it is light.  What is not on the screen is left out. */
typedef struct { int s, t, w, h; } drawpart_t;
/* A fade of Half-Life's, over the view and under what is drawn on it; percent
 * is of 256, as a cshift_t's.  (One to a colour, not to the dark, is a shift of
 * the palette where there is one: those colours are not in it.) */
typedef struct { byte color[3]; int percent; } viewfade_t;
extern viewfade_t view_fade;
void Draw_ViewFade(void);

void Draw_Part(int x, int y, const qpic_t *pic, const drawpart_t *part,
	       int scale, const byte *tint);

#endif /* DRAW_H */
