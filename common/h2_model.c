/*
Copyright (C) 2026 The libretro team

This program is free software; you can redistribute it and/or
modify it under the terms of the GNU General Public License
as published by the Free Software Foundation; either version 2
of the License, or (at your option) any later version.

See the GNU General Public License for more details.
*/
/* h2_model.c -- the models of Hexen II's mission pack.  A point of theirs may
 * have several places on the skin; it is made into as many points, and the
 * model into one like all others. */

#include <stdlib.h>
#include <string.h>

#include "common.h"
#include "h2_server.h"
#include "modelgen.h"

#define RAPO_VERSION 50
#define RAPO_HEADER (21 * 4)	/* and the number of places on the skin */
#define RAPO_TRIANGLE (4 + 6 * 2)
#define FRAME_HEADER 24		/* its box and its name */
#define MAX_POINTS 2048		/* (of the core's models) */

static int
H2_Int(const byte *p)
{
    return (int)(p[0] | (p[1] << 8) | (p[2] << 16) | ((unsigned)p[3] << 24));
}

static void
H2_PutInt(byte *p, int v)
{
    p[0] = (byte)v;
    p[1] = (byte)(v >> 8);
    p[2] = (byte)(v >> 16);
    p[3] = (byte)(v >> 24);
}

/* So many bytes from one to the other; false: they aren't there */
typedef struct {
    const byte *in, *end;
    byte *out, *outend;
} h2_walk_t;

static qboolean
H2_Copy(h2_walk_t *w, int size)
{
    if (size < 0 || w->end - w->in < size || w->outend - w->out < size)
	return false;
    memcpy(w->out, w->in, size);
    w->in += size;
    w->out += size;
    return true;
}

static qboolean
H2_CopySkins(h2_walk_t *w, int skins, int size)
{
    int i;

    for (i = 0; i < skins; i++) {
	int count = 1;
	if (w->end - w->in < 8)
	    return false;
	if (H2_Int(w->in)) {	/* several, with how long each is there */
	    count = H2_Int(w->in + 4);
	    if (count < 1 || count > 1024 || !H2_Copy(w, 8 + count * 4))
		return false;
	} else if (!H2_Copy(w, 4))
	    return false;
	while (count-- > 0)
	    if (!H2_Copy(w, size))
		return false;
    }
    return true;
}

static qboolean
H2_CopyFrames(h2_walk_t *w, int frames, int points, const unsigned short *of, int now)
{
    int i, j;

    for (i = 0; i < frames; i++) {
	int count = 1;
	if (w->end - w->in < 8)
	    return false;
	if (H2_Int(w->in)) {
	    count = H2_Int(w->in + 4);
	    if (count < 1 || count > 1024 || !H2_Copy(w, 8 + 8 + count * 4))
		return false;
	} else if (!H2_Copy(w, 4))
	    return false;
	while (count-- > 0) {
	    if (!H2_Copy(w, FRAME_HEADER) || w->end - w->in < points * 4
		|| w->outend - w->out < now * 4)
		return false;
	    for (j = 0; j < now; j++, w->out += 4)
		memcpy(w->out, w->in + of[j] * 4, 4);
	    w->in += points * 4;
	}
    }
    return true;
}

/* The points of the triangles, each with one place on the skin */
static int
H2_SplitPoints(const byte *tris, int numtris, int points, int places,
	       unsigned short *of, unsigned short *place, unsigned short *corner)
{
    static short first[MAX_POINTS], next[MAX_POINTS];
    int i, j, k, n = 0;

    memset(first, -1, sizeof(first));
    for (i = 0; i < numtris; i++, tris += RAPO_TRIANGLE)
	for (j = 0; j < 3; j++) {
	    const int v = tris[4 + j * 2] | (tris[5 + j * 2] << 8);
	    const int st = tris[10 + j * 2] | (tris[11 + j * 2] << 8);
	    if (v >= points || st >= places)
		return 0;
	    for (k = first[v]; k >= 0 && place[k] != st; k = next[k])
		;
	    if (k < 0) {
		if (n == MAX_POINTS)
		    return 0;
		k = n++;
		of[k] = (unsigned short)v;
		place[k] = (unsigned short)st;
		next[k] = first[v];
		first[v] = (short)k;
	    }
	    corner[i * 3 + j] = (unsigned short)k;
	}
    return n;
}

void *
H2_ConvertModel(const void *data, int size, int *newsize)
{
    static unsigned short of[MAX_POINTS], place[MAX_POINTS];
    const byte *in = (const byte *)data, *skins, *st, *tris;
    unsigned short *corner = NULL;
    int numskins, width, height, points, numtris, frames, places, now, i, j, room;
    byte *made = NULL;
    h2_walk_t w;

    if (size < RAPO_HEADER + 4 || H2_Int(in + 4) != RAPO_VERSION)
	return NULL;
    numskins = H2_Int(in + 48);
    width = H2_Int(in + 52);
    height = H2_Int(in + 56);
    points = H2_Int(in + 60);
    numtris = H2_Int(in + 64);
    frames = H2_Int(in + 68);
    places = H2_Int(in + RAPO_HEADER);
    if (numskins < 1 || numskins > 1024 || width < 1 || width > 4096 || height < 1
	|| height > 4096 || points < 1 || points > MAX_POINTS || numtris < 1
	|| numtris > 8192 || frames < 1 || frames > 4096 || places < 1 || places > 65535)
	return NULL;

    /* where the skins end is only known behind them */
    room = size + numtris * 16 + MAX_POINTS * 12;
    made = (byte *)malloc((size_t)size);
    if (!made)
	return NULL;
    skins = in + RAPO_HEADER + 4;
    w.in = skins;
    w.end = in + size;
    w.out = made;
    w.outend = made + size;
    if (!H2_CopySkins(&w, numskins, width * height)
	|| w.end - w.in < (size_t)places * 12 + (size_t)numtris * RAPO_TRIANGLE)
	goto bad;
    st = w.in;
    tris = st + places * 12;
    corner = (unsigned short *)malloc((size_t)numtris * 3 * sizeof(*corner));
    if (!corner)
	goto bad;
    now = H2_SplitPoints(tris, numtris, points, places, of, place, corner);
    if (!now)
	goto bad;

    /* (each frame has so many more points) */
    room += (now > points ? now - points : 0) * 4 * (size / (FRAME_HEADER + points * 4) + 1);
    free(made);
    made = (byte *)malloc((size_t)room);
    if (!made)
	goto bad;
    w.in = in;
    w.out = made;
    w.outend = made + room;
    H2_Copy(&w, RAPO_HEADER);
    H2_PutInt(made, IDPOLYHEADER);
    H2_PutInt(made + 4, ALIAS_VERSION);
    H2_PutInt(made + 60, now);
    w.in = skins;
    if (!H2_CopySkins(&w, numskins, width * height))
	goto bad;
    for (i = 0; i < now; i++, w.out += 12)
	memcpy(w.out, st + place[i] * 12, 12);
    for (i = 0; i < numtris; i++, w.out += 16) {
	memcpy(w.out, tris + i * RAPO_TRIANGLE, 4);
	for (j = 0; j < 3; j++)
	    H2_PutInt(w.out + 4 + j * 4, corner[i * 3 + j]);
    }
    w.in = tris + numtris * RAPO_TRIANGLE;
    if (!H2_CopyFrames(&w, frames, points, of, now))
	goto bad;
    free(corner);
    *newsize = (int)(w.out - made);
    return made;

bad:
    free(corner);
    free(made);
    return NULL;
}

/* What is around the parts of a skin takes the colour of what is nearest:
 * it is black, and far off, where one texel is many, it would darken them. */
void
H2_FillSkin(byte *skin, int width, int height)
{
    const int size = width * height;
    const byte around = skin[0];
    int *todo = (int *)malloc((size_t)size * sizeof(int));
    byte *kind = (byte *)calloc(1, (size_t)size);	/* 1 around, 2 done */
    int i, k, n = 0, m = 0, pass, at, x;

    if (!todo || !kind)
	goto done;
    todo[n++] = 0;
    kind[0] = 1;
    for (pass = 0; pass < 2; pass++) {
	for (i = 0; i < n; i++) {
	    at = todo[i];
	    x = at % width;
	    for (k = 0; k < 4; k++) {
		int to = k == 0 ? (x > 0 ? at - 1 : -1)
		       : k == 1 ? (x < width - 1 ? at + 1 : -1)
		       : k == 2 ? at - width : at + width;
		if (to < 0 || to >= size)
		    continue;
		if (!pass) {
		    if (skin[to] == around && !kind[to]) {
			kind[to] = 1;
			todo[n++] = to;
		    }
		} else if (kind[to] == 1) {
		    kind[to] = 2;
		    skin[to] = skin[at];
		    todo[n++] = to;
		}
	    }
	}
	if (pass)
	    break;
	/* from the edges on; (n is again no more than there are texels) */
	if (n == size)
	    break;
	for (n = 0, m = 0; m < size; m++)
	    if (!kind[m]) {
		x = m % width;
		if ((x > 0 && kind[m - 1]) || (x < width - 1 && kind[m + 1])
		    || (m >= width && kind[m - width])
		    || (m < size - width && kind[m + width]))
		    todo[n++] = m;
	    }
    }
done:
    free(todo);
    free(kind);
}
