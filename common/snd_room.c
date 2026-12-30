/*
Copyright (C) 2026 The libretro team

This program is free software; you can redistribute it and/or
modify it under the terms of the GNU General Public License
as published by the Free Software Foundation; either version 2
of the License, or (at your option) any later version.

See the GNU General Public License for more details.
*/
/* snd_room.c -- how a place sounds (snd_room.h)
 *
 * Four delays of different lengths feed each other, all of them each, less
 * so much that what rings has gone down by 60 dB after the room's time, and
 * duller every time round.  Where the walls are far there is an echo before
 * it that goes from side to side.  The kinds are the ones that the game's
 * levels name; what they are made of here is our own. */

#ifdef HAVE_HALFLIFE

#include <math.h>
#include <string.h>

#include "forget.h"

#include "quakedef.h"
#include "snd_room.h"
#include "sound.h"

typedef struct {
    float size;			/* the longest delay, in seconds */
    float time;			/* to 60 dB less */
    float bright;		/* what is above it dies sooner, in Hz */
    float wet;			/* how loud, of what is heard at once */
    float far_away;		/* the echo, in seconds */
    float again, loud;		/* what comes back of it, and how loud */
    float dull;			/* what is heard at once is, above so many Hz */
} room_t;

static const room_t rooms[ROOMS] = {
    { 0, 0, 0, 0, 0, 0, 0, 0 },
    { .024f, .5f, 4000, .20f, 0, 0, 0, 0 },	/* any */
    { .013f, .6f, 9000, .30f, 0, 0, 0, 0 },	/* metal: small, medium, large */
    { .027f, 1.0f, 9000, .30f, 0, 0, 0, 0 },
    { .046f, 1.7f, 8000, .32f, 0, 0, 0, 0 },
    { .017f, .6f, 5000, .32f, 0, 0, 0, 0 },	/* a tunnel */
    { .032f, 1.2f, 5000, .35f, 0, 0, 0, 0 },
    { .052f, 2.0f, 5000, .38f, 0, 0, 0, 0 },
    { .019f, .5f, 3500, .25f, 0, 0, 0, 0 },	/* a chamber */
    { .034f, 1.0f, 3500, .28f, 0, 0, 0, 0 },
    { .053f, 1.6f, 3500, .32f, 0, 0, 0, 0 },
    { .015f, .5f, 12000, .25f, 0, 0, 0, 0 },	/* a bright one */
    { .029f, .9f, 12000, .27f, 0, 0, 0, 0 },
    { .047f, 1.5f, 12000, .30f, 0, 0, 0, 0 },
    { .022f, .8f, 900, .45f, 0, 0, 0, 1200 },	/* water */
    { .036f, 1.3f, 900, .50f, 0, 0, 0, 1000 },
    { .055f, 2.0f, 900, .55f, 0, 0, 0, 800 },
    { .018f, .5f, 6000, .25f, 0, 0, 0, 0 },	/* concrete */
    { .033f, 1.0f, 6000, .28f, 0, 0, 0, 0 },
    { .051f, 1.7f, 6000, .32f, 0, 0, 0, 0 },
    { .045f, .7f, 3000, .08f, .17f, .25f, .22f, 0 },	/* out in the open */
    { .055f, .9f, 3000, .08f, .26f, .30f, .24f, 0 },
    { .065f, 1.1f, 3000, .08f, .36f, .35f, .26f, 0 },
    { .037f, 1.4f, 3000, .32f, .11f, .30f, .12f, 0 },	/* a cavern */
    { .053f, 2.2f, 3000, .36f, .17f, .35f, .14f, 0 },
    { .071f, 3.2f, 3000, .40f, .24f, .40f, .16f, 0 },
    { .007f, .5f, 10000, .40f, .05f, .60f, .25f, 0 },	/* strange ones */
    { .009f, 1.2f, 6000, .45f, .09f, .60f, .30f, 0 },
    { .071f, 4.0f, 2000, .50f, .31f, .55f, .30f, 0 }
};

#define ROOM_LONGEST  .072f
#define ROOM_FARTHEST .37f
/* (none is a multiple of another) */
static const float room_parts[4] = { 1.0f, 0.839f, 0.711f, 0.593f };

int room_type;
static int room_now;		/* the one that rings: it goes out first */
static int room_most;		/* the longest delay there is memory for, */
static int room_mostfar;	/* and the longest echo */
static float *room_lines[4], *room_echo[2];
static int room_len[4], room_at[4], room_far, room_farat;
static float room_gain[4], room_low[4], room_dull[2];
static float room_soft, room_wet, room_dullness;
static int room_left;		/* frames until nothing is left of it */

void
Room_Init(void)
{
    int i;

    room_most    = (int)(ROOM_LONGEST * (float)snd_speed) + 2;
    room_mostfar = (int)(ROOM_FARTHEST * (float)snd_speed) + 2;
    for (i = 0; i < 4; i++)
	room_lines[i] = (float *)Hunk_Alloc(room_most * (int)sizeof(float));
    for (i = 0; i < 2; i++)
	room_echo[i] = (float *)Hunk_Alloc(room_mostfar * (int)sizeof(float));
}

void
Room_Set(int type)
{
    room_type = type > 0 && type < ROOMS && room_lines[0] ? type : 0;
}

/* The share of the way that a value goes in a sample to be so dull */
static float
Room_Softness(float hz)
{
    return 1.0f - (float)exp(-6.2831853 * hz / (double)snd_speed);
}

static void
Room_Begin(int type)
{
    const room_t *k = &rooms[type];
    float rings = 0;
    int i;

    room_now  = type;
    room_left = 0;
    if (!type)
	return;
    for (i = 0; i < 4; i++) {
	room_len[i]  = qclamp((int)(k->size * room_parts[i] * (float)snd_speed) | 1, 1, room_most);
	room_gain[i] = (float)pow(10.0, -3.0 * room_len[i] / (k->time * (double)snd_speed));
	room_at[i]   = 0;
	room_low[i]  = 0;
	rings += room_gain[i] * room_gain[i] * 0.25f;
	memset(room_lines[i], 0, (size_t)room_len[i] * sizeof(float));
    }
    /* (as loud whether it rings for long or not) */
    room_wet   = k->wet * (float)sqrt(1.0 - rings);
    room_soft  = Room_Softness(k->bright);
    room_far   = qclamp((int)(k->far_away * (float)snd_speed), 0, room_mostfar);
    room_farat = 0;
    for (i = 0; i < 2 && room_far; i++)
	memset(room_echo[i], 0, (size_t)room_far * sizeof(float));
    room_dullness = Room_Softness(k->dull);
    room_dull[0] = room_dull[1] = 0;
}

/* The parts of a room, for frames in which no delay goes round.  What each
 * adds goes from @g on by @dg a frame, in and out with the room. */
static void
Room_Dull(int *l, int *r, int n, float g, float dg)
{
    const float k = room_dullness;
    float a = room_dull[0], b = room_dull[1];
    int i;

    for (i = 0; i < n; i++, g += dg) {
	const float x = (float)l[i], y = (float)r[i];

	a += (x - a) * k;
	b += (y - b) * k;
	l[i] = (int)(x + (a - x) * g);
	r[i] = (int)(y + (b - y) * g);
    }
    room_dull[0] = a;
    room_dull[1] = b;
}

static void
Room_Echo(int *l, int *r, int n, float g, float dg)
{
    const float again = rooms[room_now].again, loud = rooms[room_now].loud;
    float *a = room_echo[0] + room_farat, *b = room_echo[1] + room_farat;
    int i;

    for (i = 0; i < n; i++, g += dg) {
	const float x = a[i], y = b[i];

	a[i] = (float)l[i] + y * again;		/* (to the other side) */
	b[i] = (float)r[i] + x * again;
	l[i] += (int)(y * loud * g);
	r[i] += (int)(x * loud * g);
    }
    if ((room_farat += n) == room_far)
	room_farat = 0;
}

static float
Room_Rings(int *l, int *r, int n, float g, float dg)
{
    float *a = room_lines[0] + room_at[0], *b = room_lines[1] + room_at[1];
    float *c = room_lines[2] + room_at[2], *d = room_lines[3] + room_at[3];
    const float ga = room_gain[0], gb = room_gain[1], gc = room_gain[2], gd = room_gain[3];
    const float soft = room_soft;
    float la = room_low[0], lb = room_low[1], lc = room_low[2], ld = room_low[3];
    float high = 0, low = 0;
    int i;

    g  *= room_wet;
    dg *= room_wet;
    for (i = 0; i < n; i++, g += dg) {
	const float in_l = (float)l[i], in_r = (float)r[i];
	const float oa = a[i], ob = b[i], oc = c[i], od = d[i];
	const float half = (oa + ob + oc + od) * 0.5f;
	const float out_l = (oa + oc) * g, out_r = (ob + od) * g;

	la += (oa - half - la) * soft;
	lb += (ob - half - lb) * soft;
	lc += (oc - half - lc) * soft;
	ld += (od - half - ld) * soft;
	a[i] = in_l + la * ga;
	b[i] = in_r + lb * gb;
	c[i] = in_l + lc * gc;
	d[i] = in_r + ld * gd;
	high = out_l > high ? out_l : high;
	low  = out_l < low  ? out_l : low;
	high = out_r > high ? out_r : high;
	low  = out_r < low  ? out_r : low;
	l[i] += (int)out_l;
	r[i] += (int)out_r;
    }
    room_low[0] = la;
    room_low[1] = lb;
    room_low[2] = lc;
    room_low[3] = ld;
    for (i = 0; i < 4; i++)
	if ((room_at[i] += n) == room_len[i])
	    room_at[i] = 0;
    return high > -low ? high : -low;
}

float
Room_Mix(int *l, int *r, int frames, float bound)
{
    const qboolean goes = room_type != room_now;
    float g = 1.0f, dg = 0.0f, most = 0.0f;

    if (goes && !room_now)
	Room_Begin(room_type);	/* (it has nothing in it yet) */
    if (!room_now)
	return 0.0f;
    if (bound > 0.0f)		/* twice its time: 120 dB */
	room_left = (int)((rooms[room_now].time + rooms[room_now].far_away * 6)
			  * 2 * (float)snd_speed);
    if (room_type != room_now)
	dg = -1.0f / (float)frames;
    /* (nothing rings, or it is louder than the bus has room for) */
    if (room_left > 0 && bound < 8.0e8f) {
	const qboolean echo = room_far > 0, dull = rooms[room_now].dull > 0;

	room_left -= frames;
	while (frames > 0) {
	    int i, n = frames;
	    float m;

	    for (i = 0; i < 4; i++)
		n = qmin(n, room_len[i] - room_at[i]);
	    if (echo)
		n = qmin(n, room_far - room_farat);
	    if (dull)
		Room_Dull(l, r, n, g, dg);
	    if (echo)
		Room_Echo(l, r, n, g, dg);
	    m = Room_Rings(l, r, n, g, dg);
	    most    = qmax(most, m);
	    g      += dg * (float)n;
	    l      += n;
	    r      += n;
	    frames -= n;
	}
	if (echo)
	    most += bound * rooms[room_now].loud * 2;
    }
    if (room_type != room_now)
	Room_Begin(room_type);
    return most;
}

/* (forget.h) */
void Room_Forget(void)
{
   FORGET(room_type);
   FORGET(room_now);
   FORGET(room_left);
   FORGET(room_lines);
   FORGET(room_echo);
}

#endif /* HAVE_HALFLIFE */
