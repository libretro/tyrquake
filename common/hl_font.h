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
/* hl_font.h -- Half-Life's letters, in the place of Quake's */

#ifndef HL_FONT_H
#define HL_FONT_H

#include "draw.h"
#include "qtypes.h"

#ifdef HAVE_HALFLIFE
void HL_FontInit(void);
void HL_FontShutdown(void);
qboolean HL_FontReady(void);
qboolean HL_FontChar(int x, int y, int num, int scale);
int HL_FontWidth(const char *s, int len, int scale);
void HL_FontLine(int x, int y, const char *s, int len, int half, int scale);
const qpic_t *HL_FontLight(int big, int c, const drawpart_t **at);
int HL_FontInto(byte *pic, int width, int height, int x, int y, const char *s, qboolean orange);
void HL_FontPics(void (*each)(const qpic_t *pic, qboolean light));
#else
#define HL_FontInit()                    ((void)0)
#define HL_FontShutdown()                ((void)0)
#define HL_FontReady()                   false
#define HL_FontChar(x, y, num, scale)    false
#define HL_FontWidth(s, len, scale)      0
#define HL_FontLine(x, y, s, len, half, scale)   ((void)0)
#define HL_FontInto(pic, w, h, x, y, s, orange)  0
#endif

#endif /* HL_FONT_H */
