/*
 * The MIDI player's own instruments, for where there is no SoundFont.
 * There are no recordings: each instrument is a few numbers, and its
 * samples are worked out from them when a tune first needs them.
 *
 * What is held (strings, voices, wind) is a sum of sines around each
 * harmonic, as wide as many players are out of tune, made by a Fourier
 * transform into a loop with no seam.  What is struck or plucked is a sum
 * of sines that each die away at their own rate.  Drums are that and noise.
 *
 * This program is free software; you can redistribute it and/or modify
 * it under the terms of the GNU General Public License as published by
 * the Free Software Foundation; either version 2 of the License, or (at
 * your option) any later version.
 */

#include "quakedef.h"

#ifdef USE_CODEC_MIDI
#include <math.h>
#include <stdlib.h>
#include <string.h>

#include "snd_midi.h"

#ifndef M_PI
#define M_PI 3.14159265358979323846
#endif

#define BANK_BITS  15
#define BANK_LOOP  (1 << BANK_BITS)	/* frames of what is held */
#define BANK_RATE  44100.0
#define BANK_ZONES 7			/* a sample an octave, from C1 up */
#define ZONE_ROOT(z) (24 + (z) * 12)

static uint32_t bank_seed;

static float Bank_Random (void)		/* -1 to 1 */
{
	bank_seed = bank_seed * 1664525u + 1013904223u;
	return (float)(int)(bank_seed >> 8) * (1.0f / 8388608.0f) - 1.0f;
}

/* ------------------------------------------------------------------ */
/* What is held                                                         */
/* ------------------------------------------------------------------ */

typedef struct { short hz, wide; float gain; } formant_t;
#define FORMANTS 4
typedef struct {
	float     slope;	/* harmonic h is h ^ -slope */
	short     dark;		/* above this many Hz it falls off fast */
	short     cents;	/* how wide a harmonic is */
	float     even;		/* the even harmonics' share */
	float     dry;		/* what passes beside the formants */
	formant_t formants[FORMANTS];
} held_t;

enum {
	H_STRINGS, H_SYNTH_STRINGS, H_AAH, H_OOH, H_TRUMPET, H_HORN, H_BRASS,
	H_OBOE, H_ENGLISH, H_BASSOON, H_CLARINET, H_SAX, H_FLUTE, H_SOLO,
	H_ORGAN, H_CHURCH, H_REED_ORGAN, H_SQUARE, H_SAW, H_WARM, H_GLASS,
	H_HALO, H_PIPES, H_COUNT
};
static const held_t held[H_COUNT] = {
	/* strings */    { 1.0f, 3800, 26, 1.0f, 0.55f, {{ 300, 150, 0.8f }, { 700, 300, 0.7f }, { 1600, 600, 0.6f }, { 3000, 900, 0.7f }} },
	/* synth str. */ { 1.0f, 4500, 34, 1.0f, 1.0f, {{ 0, 0, 0 }} },
	/* aah */        { 1.0f, 4000, 28, 1.0f, 0.06f, {{ 620, 130, 1.0f }, { 1080, 160, 0.7f }, { 2500, 300, 0.28f }, { 3300, 400, 0.18f }} },
	/* ooh */        { 1.2f, 3000, 24, 1.0f, 0.08f, {{ 340, 120, 1.0f }, { 750, 150, 0.35f }, { 2300, 300, 0.05f }} },
	/* trumpet */    { 0.6f, 4200, 3, 1.0f, 0.5f, {{ 1200, 700, 0.8f }, { 2400, 900, 0.5f }} },
	/* horn */       { 1.0f, 1500, 6, 1.0f, 0.4f, {{ 400, 300, 1.0f }} },
	/* brass */      { 0.7f, 3200, 14, 1.0f, 0.5f, {{ 600, 400, 0.7f }, { 1500, 800, 0.5f }} },
	/* oboe */       { 0.7f, 5000, 3, 1.0f, 0.12f, {{ 1050, 350, 1.0f }, { 2800, 500, 0.45f }} },
	/* english h. */ { 0.7f, 3800, 3, 1.0f, 0.12f, {{ 800, 300, 1.0f }, { 2300, 500, 0.35f }} },
	/* bassoon */    { 0.7f, 2600, 3, 1.0f, 0.15f, {{ 480, 200, 1.0f }, { 1200, 300, 0.4f }} },
	/* clarinet */   { 1.0f, 3000, 3, 0.12f, 1.0f, {{ 0, 0, 0 }} },
	/* sax */        { 0.8f, 3600, 4, 1.0f, 0.4f, {{ 700, 400, 0.8f }, { 2000, 700, 0.4f }} },
	/* flute */      { 2.0f, 3500, 5, 0.8f, 1.0f, {{ 0, 0, 0 }} },
	/* solo str. */  { 0.9f, 4500, 4, 1.0f, 0.4f, {{ 290, 120, 0.8f }, { 480, 150, 0.8f }, { 2600, 900, 0.7f }} },
	/* organ */      { 0.3f, 2200, 2, 1.0f, 1.0f, {{ 0, 0, 0 }} },
	/* church */     { 0.8f, 5000, 7, 1.0f, 1.0f, {{ 0, 0, 0 }} },
	/* reed organ */ { 0.7f, 3500, 5, 0.8f, 0.6f, {{ 900, 500, 0.6f }} },
	/* square */     { 1.0f, 5000, 3, 0.0f, 1.0f, {{ 0, 0, 0 }} },
	/* saw */        { 1.0f, 5500, 7, 1.0f, 1.0f, {{ 0, 0, 0 }} },
	/* warm */       { 1.3f, 1800, 38, 1.0f, 1.0f, {{ 0, 0, 0 }} },
	/* glass */      { 1.6f, 5000, 20, 0.5f, 1.0f, {{ 0, 0, 0 }} },
	/* halo */       { 1.0f, 5000, 45, 1.0f, 0.2f, {{ 800, 250, 0.8f }, { 1200, 300, 0.6f }, { 2700, 600, 0.6f }} },
	/* bagpipe */    { 0.4f, 4500, 6, 1.0f, 0.5f, {{ 1100, 500, 0.8f }} }
};

/* Two parts to work in, and two of the transform's cosines and sines */
static float *bank_scratch;

/* The transform in place, from frequencies to frames */
static void Bank_Transform (float *re, float *im)
{
	int i, j, k, half;

	for (i = 1, j = 0; i < BANK_LOOP; i++)
	{
		int bit = BANK_LOOP >> 1;
		for (; j & bit; bit >>= 1)
			j ^= bit;
		j |= bit;
		if (i < j)
		{
			float t = re[i]; re[i] = re[j]; re[j] = t;
			t = im[i]; im[i] = im[j]; im[j] = t;
		}
	}
	/* Each pass's turns lie together, one pass after another. */
	for (half = 1; half < BANK_LOOP; half <<= 1)
	{
		const float *c = bank_scratch + 2 * BANK_LOOP + half;
		const float *d = bank_scratch + 3 * BANK_LOOP + half;
		for (i = 0; i < BANK_LOOP; i += half * 2)
		{
			float *ra = re + i, *rb = ra + half, *ia = im + i, *ib = ia + half;
			for (k = 0; k < half; k++)
			{
				const float x = rb[k] * c[k] - ib[k] * d[k];
				const float y = rb[k] * d[k] + ib[k] * c[k];
				rb[k]  = ra[k] - x;
				ib[k]  = ia[k] - y;
				ra[k] += x;
				ia[k] += y;
			}
		}
	}
}

/* Copies what was made to a sample, at the level all of them have */
static void Bank_Finish (midi_sample_t *s, const float *from, float loud)
{
	double sum = 0.0;
	float  peak = 1e-9f, scale;
	int    i, n = s->frames < 22050 ? s->frames : 22050;

	for (i = 0; i < s->frames; i++)
	{
		float a = from[i] < 0.0f ? -from[i] : from[i];
		if (a > peak)
			peak = a;
		if (i < n)
			sum += (double)from[i] * from[i];
	}
	scale = (float)(loud * 32768.0 / sqrt(sum / n + 1e-18));
	if (scale * peak > 32000.0f)
		scale = 32000.0f / peak;
	for (i = 0; i < s->frames; i++)
		s->pcm[i] = (int16_t)(from[i] * scale);
}

static float Held_Gain (const held_t *t, int kind, int h, float hz)
{
	/* the stops drawn, and the ranks of pipes */
	static const float drawn[] = { 0, 1.0f, 0.8f, 0.6f, 0.35f, 0, 0.2f, 0, 0.25f };
	float gain, body = t->dry, x;
	int   i;

	if (kind == H_ORGAN)
	{
		if (h > 8)
			return 0.0f;
		gain = drawn[h];
	}
	else if (kind == H_FLUTE)
		gain = h == 1 ? 1.0f : h == 2 ? 0.35f : h == 3 ? 0.14f : 0.3f / (h * h);
	else
		gain = (float)pow(h, -t->slope);
	if (kind == H_CHURCH && !(h & (h - 1)))
		gain *= 2.5f;
	if (kind == H_GLASS && (h == 3 || h == 5))
		gain *= 2.0f;
	if (!(h & 1))
		gain *= t->even;
	for (i = 0; i < FORMANTS && t->formants[i].hz; i++)
	{
		x     = (hz - t->formants[i].hz) / t->formants[i].wide;
		body += t->formants[i].gain / (1.0f + x * x);
	}
	x = hz / t->dark;
	return gain * body / (1.0f + x * x * x * x);
}

static midi_sample_t *Held_Make (int kind, int root)
{
	const held_t  *t  = &held[kind];
	float         *re = bank_scratch, *im = bank_scratch + BANK_LOOP;
	const double   f0 = 440.0 * pow(2.0, (root - 69) / 12.0);
	/* The first harmonic is a whole number of turns: the rate makes up
	 * for what that puts it out of tune. */
	const int      turns = (int)(f0 * BANK_LOOP / BANK_RATE + 0.5);
	const double   rate  = f0 * BANK_LOOP / turns;
	midi_sample_t *s;
	int            h, bin;

	memset(bank_scratch, 0, 2 * BANK_LOOP * sizeof(float));
	bank_seed = kind * 7919u + root * 104729u + 1u;
	for (h = 1; h * f0 < 12000.0; h++)
	{
		const float middle = (float)h * turns;
		const float gain   = Held_Gain(t, kind, h, (float)(h * f0));
		/* (wider in Hz the higher, but not all the way) */
		const float wide   = (float)((pow(2.0, t->cents / 1200.0) - 1.0)
				* turns * pow(h, 0.85)) + 0.05f;
		const int   first  = (int)(middle - wide * 3.0f), last = (int)(middle + wide * 3.0f);

		for (bin = first; bin <= last + 1; bin++)
		{
			float x = (bin - middle) / wide, a;
			double phase;
			if (bin < 1 || bin >= BANK_LOOP / 2 || x < -3.0f || x > 3.0f)
				continue;
			a       = gain * (float)exp(-x * x) / (float)sqrt(wide);
			phase   = Bank_Random() * M_PI;
			re[bin] += a * (float)cos(phase);
			im[bin] += a * (float)sin(phase);
		}
	}
	Bank_Transform(re, im);
	if (!(s = Midi_NewSample(BANK_LOOP)))
		return NULL;
	Bank_Finish(s, re, 0.2f);
	/* what follows the loop's end, and comes before its start */
	for (h = 0; h < MIDI_GUARD; h++)
	{
		s->pcm[BANK_LOOP + h]      = s->pcm[h];
		s->pcm[h - MIDI_GUARD]     = s->pcm[BANK_LOOP - MIDI_GUARD + h];
	}
	s->loop_to = BANK_LOOP;
	s->rate    = rate;
	s->root    = root;
	return s;
}

/* ------------------------------------------------------------------ */
/* What is struck or plucked                                            */
/* ------------------------------------------------------------------ */

enum { P_STRING, P_BAR, P_XYLO, P_GLOCK, P_BELL, P_DRUM, P_TINE, P_COUNT };
static const float partials[P_COUNT][8] = {
	{ 0 },		/* (all of the harmonics) */
	{ 1.0f, 3.98f, 9.2f, 16.0f },
	{ 1.0f, 3.0f, 6.1f, 10.2f },
	{ 1.0f, 2.76f, 5.40f, 8.93f, 13.3f },
	{ 2.0f, 3.0f, 4.17f, 1.0f, 5.43f, 6.8f, 8.21f, 0.5f },
	{ 1.0f, 1.504f, 1.742f, 2.0f, 2.245f, 2.494f, 2.8f, 2.98f },
	{ 1.0f, 2.0f, 3.0f, 7.0f, 14.1f }
};
typedef struct {
	byte  set;
	float slope;	/* partial h is h ^ -slope */
	short dark;
	float at;	/* where on the string it is plucked, 0 for none */
	float seconds;	/* how long middle C takes to go down 60 dB */
	float damp;	/* how much faster its harmonics go */
	float stiff;	/* how sharp they are */
	float knock;	/* the noise of what strikes it */
} struck_t;

enum {
	S_PIANO, S_EPIANO, S_HARPSI, S_CLAVI, S_CELESTA, S_GLOCK, S_MUSICBOX,
	S_VIBES, S_MARIMBA, S_XYLO, S_TUBULAR, S_DULCIMER, S_NYLON, S_STEEL,
	S_ELECTRIC, S_MUTED, S_BASS, S_FINGERED, S_PICKED, S_SLAP, S_SYNTH_BASS,
	S_PIZZICATO, S_HARP, S_TIMPANI, S_SITAR, S_KOTO, S_KALIMBA, S_STEELPAN,
	S_WOODBLOCK, S_TAIKO, S_TOM, S_SYNTH_DRUM, S_AGOGO, S_CRYSTAL, S_COUNT
};
static const struck_t struck[S_COUNT] = {
	/* piano */    { P_STRING, 1.1f, 3800, 0.12f, 7.0f, 0.30f, 0.0004f, 0.06f },
	/* epiano */   { P_TINE,   1.8f, 6000, 0.0f,  5.0f, 1.2f,  0.0f,    0.02f },
	/* harpsi. */  { P_STRING, 0.4f, 7000, 0.09f, 3.5f, 0.12f, 0.0001f, 0.08f },
	/* clavi */    { P_STRING, 0.5f, 5000, 0.15f, 2.5f, 0.25f, 0.0001f, 0.08f },
	/* celesta */  { P_TINE,   1.6f, 8000, 0.0f,  2.5f, 1.0f,  0.0f,    0.04f },
	/* glock. */   { P_GLOCK,  1.2f, 14000, 0.0f, 3.0f, 0.8f,  0.0f,    0.03f },
	/* music b. */ { P_GLOCK,  1.6f, 12000, 0.0f, 2.5f, 1.0f,  0.0f,    0.05f },
	/* vibes */    { P_BAR,    1.7f, 9000, 0.0f,  5.0f, 1.8f,  0.0f,    0.02f },
	/* marimba */  { P_BAR,    1.3f, 6000, 0.0f,  1.1f, 2.0f,  0.0f,    0.06f },
	/* xylo. */    { P_XYLO,   0.8f, 9000, 0.0f,  0.7f, 0.8f,  0.0f,    0.10f },
	/* tubular */  { P_BELL,   0.3f, 6000, 0.0f,  6.0f, 0.5f,  0.0f,    0.04f },
	/* dulcimer */ { P_STRING, 0.7f, 6000, 0.13f, 3.0f, 0.20f, 0.0003f, 0.08f },
	/* nylon */    { P_STRING, 1.1f, 3000, 0.20f, 2.6f, 0.45f, 0.0001f, 0.05f },
	/* steel */    { P_STRING, 0.7f, 5000, 0.15f, 3.5f, 0.25f, 0.0002f, 0.06f },
	/* electric */ { P_STRING, 0.9f, 3500, 0.20f, 4.5f, 0.30f, 0.0001f, 0.03f },
	/* muted */    { P_STRING, 0.8f, 2500, 0.15f, 0.5f, 0.30f, 0.0001f, 0.08f },
	/* bass */     { P_STRING, 1.2f, 1500, 0.25f, 2.2f, 0.50f, 0.0001f, 0.06f },
	/* fingered */ { P_STRING, 1.0f, 1800, 0.20f, 4.0f, 0.35f, 0.0001f, 0.03f },
	/* picked */   { P_STRING, 0.7f, 3000, 0.13f, 4.0f, 0.30f, 0.0001f, 0.06f },
	/* slap */     { P_STRING, 0.5f, 4500, 0.10f, 3.5f, 0.35f, 0.0002f, 0.12f },
	/* synth b. */ { P_STRING, 1.0f, 2500, 0.0f,  2.5f, 0.60f, 0.0f,    0.0f },
	/* pizz. */    { P_STRING, 1.0f, 2600, 0.22f, 0.7f, 0.35f, 0.0001f, 0.08f },
	/* harp */     { P_STRING, 1.2f, 3500, 0.30f, 3.5f, 0.40f, 0.0001f, 0.03f },
	/* timpani */  { P_DRUM,   0.9f, 1500, 0.0f,  2.0f, 0.35f, 0.0f,    0.25f },
	/* sitar */    { P_STRING, 0.3f, 5000, 0.07f, 3.5f, 0.08f, 0.0002f, 0.05f },
	/* koto */     { P_STRING, 0.8f, 4500, 0.10f, 2.2f, 0.25f, 0.0002f, 0.08f },
	/* kalimba */  { P_GLOCK,  2.0f, 6000, 0.0f,  1.2f, 1.5f,  0.0f,    0.10f },
	/* steel pan */{ P_TINE,   0.9f, 5000, 0.0f,  1.6f, 0.6f,  0.0f,    0.05f },
	/* woodbl. */  { P_XYLO,   0.7f, 7000, 0.0f,  0.18f, 0.5f, 0.0f,    0.25f },
	/* taiko */    { P_DRUM,   0.8f, 900, 0.0f,   1.4f, 0.50f, 0.0f,    0.35f },
	/* tom */      { P_DRUM,   1.0f, 1800, 0.0f,  0.9f, 0.60f, 0.0f,    0.25f },
	/* synth dr. */{ P_DRUM,   1.6f, 1500, 0.0f,  0.9f, 0.60f, 0.0f,    0.12f },
	/* agogo */    { P_GLOCK,  0.6f, 9000, 0.0f,  0.7f, 0.5f,  0.0f,    0.05f },
	/* crystal */  { P_GLOCK,  0.9f, 9000, 0.0f,  5.0f, 0.4f,  0.0f,    0.02f }
};

/* Adds a sine that dies away to out: one that turns and shrinks, eight
 * frames at a time. */
#define LANES 8
static void Struck_Partial (float *out, int frames, double turn, double shrink, float gain, float phase)
{
	const double less = pow(shrink, LANES);
	const float  c = (float)(cos(turn * LANES) * less), s = (float)(sin(turn * LANES) * less);
	float x[LANES], y[LANES];
	int   i, k;

	for (k = 0; k < LANES; k++)
	{
		const double loud = gain * pow(shrink, k);
		x[k] = (float)(loud * sin(phase + turn * k));
		y[k] = (float)(loud * cos(phase + turn * k));
	}
	for (i = 0; i + LANES <= frames; i += LANES)
	{
		for (k = 0; k < LANES; k++)
		{
			const float next = x[k] * c + y[k] * s;
			out[i + k] += x[k];
			y[k] = y[k] * c - x[k] * s;
			x[k] = next;
		}
		if (!(i & 1023) && x[0] * x[0] + y[0] * y[0] < 1e-9f)
			return;
	}
}

/* Noise through a band pass, that dies away in `seconds` */
static void Struck_Noise (float *out, int frames, double rate, double hz, double narrow,
		double seconds, float gain)
{
	double w  = 2.0 * M_PI * (hz < rate * 0.45 ? hz : rate * 0.45) / rate;
	double al = sin(w) / (2.0 * narrow), a0 = 1.0 + al;
	float  b0 = (float)(al / a0), a1 = (float)(-2.0 * cos(w) / a0), a2 = (float)((1.0 - al) / a0);
	float  z1 = 0.0f, z2 = 0.0f, shrink = (float)pow(10.0, -3.0 / (seconds * rate));
	int    i;

	gain *= (float)sqrt(narrow * rate / (hz + 1.0)) * 0.7f;
	for (i = 0; i < frames && gain > 1e-6f; i++)
	{
		float x = Bank_Random(), y = b0 * x + z1;
		z1 = z2 - a1 * y;
		z2 = -b0 * x - a2 * y;
		out[i] += y * gain;
		gain   *= shrink;
	}
}

/* The end of what was cut short, made quiet */
static midi_sample_t *Struck_Done (float *out, int frames, double rate, int root, float loud)
{
	midi_sample_t *s;
	int i, last = frames / 8;

	for (i = 0; i < last; i++)
		out[frames - 1 - i] *= (float)i / last;
	for (i = 0; i < 24; i++)
		out[i] *= (i + 0.5f) / 24.0f;
	if (!(s = Midi_NewSample(frames)))
		return NULL;
	Bank_Finish(s, out, loud);
	s->rate = rate;
	s->root = root;
	return s;
}

static midi_sample_t *Struck_Make (int kind, int root)
{
	const struck_t *t  = &struck[kind];
	const double    f0 = 440.0 * pow(2.0, (root - 69) / 12.0);
	const double    rate = root < 48 && t->dark < 6000 ? BANK_RATE / 2 : BANK_RATE;
	/* the lower, the longer */
	const double    seconds = t->seconds * pow(2.0, (60 - root) / 24.0);
	double          length  = seconds * 0.9;
	float          *out = bank_scratch;
	int             frames, h;

	/* (the scratch is what two transforms take) */
	frames = (int)(length * rate);
	if (frames > 2 * BANK_LOOP)
		frames = 2 * BANK_LOOP;
	if (frames < 1024)
		frames = 1024;
	memset(out, 0, frames * sizeof(float));
	bank_seed = kind * 6101u + root * 15485863u + 1u;
	for (h = 1; h <= (t->set == P_STRING ? 48 : 8); h++)
	{
		double ratio = t->set == P_STRING ? h * sqrt(1.0 + t->stiff * h * h) : partials[t->set][h - 1];
		double hz    = f0 * ratio, x = hz / t->dark;
		double gain, die;

		if (ratio <= 0.0 || hz > rate * 0.42 || x > 3.0)
			break;
		gain = pow(h, -t->slope) / (1.0 + x * x * x * x);
		if (t->at > 0.0f)
			gain *= fabs(sin(M_PI * h * t->at)) + 0.05;
		die = seconds / (1.0 + t->damp * (h - 1));
		Struck_Partial(out, frames, 2.0 * M_PI * hz / rate,
				pow(10.0, -3.0 / (die * rate)), (float)gain,
				(float)((Bank_Random() + 1.0f) * M_PI));
	}
	if (t->knock > 0.0f)
		Struck_Noise(out, frames, rate, t->dark * 0.5, 0.7, 0.03 + 0.02 * seconds, t->knock * 2.0f);
	return Struck_Done(out, frames, rate, root, 0.1f);
}

/* ------------------------------------------------------------------ */
/* The drum kit                                                         */
/* ------------------------------------------------------------------ */

typedef struct {
	byte  key;
	signed char pan;	/* of 50 */
	byte  group;		/* one of these ends another */
	float level;
	short hz, falls;	/* its tone and how much higher that starts */
	float seconds, tone;
	short hiss, metal;	/* its noise's middle, and a clang's lowest */
	float narrow, hiss_seconds, hissing;
} drum_t;
static const drum_t drums[] = {
	/* key pan grp level  tone                     noise */
	{ 27, 10, 0, 0.50f, 900, 2000, 0.10f, 1.0f, 3000, 0, 1.0f, 0.05f, 0.2f },
	{ 28, 0, 0, 0.60f, 0, 0, 0, 0, 1800, 0, 1.0f, 0.12f, 1.0f },
	{ 29, 10, 7, 0.40f, 0, 0, 0, 0, 2500, 0, 2.0f, 0.15f, 1.0f },
	{ 30, 10, 7, 0.40f, 0, 0, 0, 0, 1800, 0, 2.0f, 0.25f, 1.0f },
	{ 31, 0, 0, 0.50f, 0, 0, 0, 0, 3500, 0, 1.0f, 0.04f, 1.0f },
	{ 32, 0, 0, 0.40f, 0, 0, 0, 0, 2000, 0, 1.0f, 0.02f, 1.0f },
	{ 33, 0, 0, 0.50f, 1600, 0, 0.05f, 0.7f, 4000, 0, 1.0f, 0.02f, 0.5f },
	{ 34, 0, 0, 0.50f, 0, 0, 0, 0, 0, 1500, 1.0f, 0.8f, 0.5f },
	{ 35, 0, 0, 1.40f, 50, 60, 0.45f, 1.0f, 900, 0, 0.7f, 0.04f, 0.15f },
	{ 36, 0, 0, 1.40f, 58, 80, 0.38f, 1.0f, 1600, 0, 0.7f, 0.03f, 0.2f },
	{ 37, 0, 0, 1.14f, 480, 0, 0.08f, 0.6f, 2200, 0, 1.5f, 0.05f, 0.7f },
	{ 38, 0, 0, 1.69f, 185, 60, 0.24f, 1.0f, 2200, 0, 0.5f, 0.28f, 0.7f },
	{ 39, 8, 0, 0.88f, 0, 0, 0, 0, 1300, 0, 1.6f, 0.22f, 1.0f },
	{ 40, 0, 0, 1.43f, 220, 70, 0.20f, 0.9f, 2600, 0, 0.5f, 0.24f, 0.8f },
	{ 41, -25, 0, 1.64f, 78, 25, 0.9f, 1.0f, 700, 0, 0.7f, 0.08f, 0.2f },
	{ 42, 12, 1, 0.45f, 0, 0, 0, 0, 9000, 3300, 0.7f, 0.09f, 1.0f },
	{ 43, -15, 0, 1.56f, 95, 28, 0.85f, 1.0f, 800, 0, 0.7f, 0.08f, 0.2f },
	{ 44, 12, 1, 0.51f, 0, 0, 0, 0, 7500, 3300, 0.7f, 0.12f, 1.0f },
	{ 45, -5, 0, 1.47f, 118, 32, 0.8f, 1.0f, 900, 0, 0.7f, 0.07f, 0.2f },
	{ 46, 12, 1, 0.24f, 0, 0, 0, 0, 7000, 2400, 0.6f, 1.2f, 0.8f },
	{ 47, 5, 0, 1.33f, 142, 36, 0.75f, 1.0f, 1000, 0, 0.7f, 0.07f, 0.2f },
	{ 48, 15, 0, 1.28f, 170, 40, 0.7f, 1.0f, 1200, 0, 0.7f, 0.06f, 0.2f },
	{ 49, -18, 0, 0.86f, 0, 0, 0, 0, 5000, 1500, 0.5f, 2.8f, 0.9f },
	{ 50, 25, 0, 1.25f, 205, 45, 0.6f, 1.0f, 1400, 0, 0.7f, 0.06f, 0.2f },
	{ 51, 18, 0, 0.16f, 0, 0, 0, 0, 7000, 2600, 0.8f, 1.6f, 0.5f },
	{ 52, -18, 0, 0.78f, 0, 0, 0, 0, 5000, 1700, 0.5f, 1.8f, 1.0f },
	{ 53, 18, 0, 0.21f, 0, 0, 0, 0, 3500, 1300, 1.0f, 2.2f, 0.1f },
	{ 54, 8, 0, 0.60f, 0, 0, 0, 0, 8000, 4600, 1.2f, 0.45f, 0.7f },
	{ 55, -10, 0, 0.57f, 0, 0, 0, 0, 7500, 2700, 0.6f, 0.8f, 1.0f },
	{ 56, 10, 0, 0.96f, 0, 0, 0, 0, 2000, 480, 1.0f, 0.3f, 0.05f },
	{ 57, 18, 0, 0.84f, 0, 0, 0, 0, 5200, 1650, 0.5f, 3.0f, 0.9f },
	{ 58, -10, 0, 0.46f, 160, 0, 0.4f, 0.4f, 3500, 0, 3.0f, 0.5f, 1.0f },
	{ 59, 18, 0, 0.14f, 0, 0, 0, 0, 7500, 2800, 0.8f, 1.5f, 0.5f },
	{ 60, 22, 0, 0.79f, 400, 60, 0.18f, 1.0f, 1800, 0, 1.0f, 0.02f, 0.3f },
	{ 61, 22, 0, 1.05f, 290, 50, 0.25f, 1.0f, 1500, 0, 1.0f, 0.02f, 0.3f },
	{ 62, -22, 0, 0.96f, 330, 40, 0.09f, 1.0f, 1900, 0, 1.0f, 0.03f, 0.5f },
	{ 63, -22, 0, 0.99f, 300, 40, 0.40f, 1.0f, 1500, 0, 1.0f, 0.02f, 0.3f },
	{ 64, -22, 0, 1.26f, 210, 35, 0.50f, 1.0f, 1200, 0, 1.0f, 0.02f, 0.3f },
	{ 65, 15, 0, 1.22f, 420, 40, 0.35f, 1.0f, 3000, 0, 0.8f, 0.06f, 0.4f },
	{ 66, 15, 0, 1.35f, 290, 30, 0.40f, 1.0f, 2500, 0, 0.8f, 0.06f, 0.4f },
	{ 67, -15, 0, 0.71f, 0, 0, 0, 0, 3000, 910, 1.0f, 0.35f, 0.05f },
	{ 68, -15, 0, 0.82f, 0, 0, 0, 0, 3000, 680, 1.0f, 0.40f, 0.05f },
	{ 69, -20, 0, 1.20f, 0, 0, 0, 0, 7000, 0, 1.2f, 0.08f, 1.0f },
	{ 70, -20, 0, 0.73f, 0, 0, 0, 0, 8000, 0, 1.0f, 0.06f, 1.0f },
	{ 71, 15, 2, 1.62f, 2300, 0, 0.25f, 1.0f, 2300, 0, 6.0f, 0.2f, 0.3f },
	{ 72, 15, 2, 1.77f, 2200, 0, 0.7f, 1.0f, 2200, 0, 6.0f, 0.6f, 0.3f },
	{ 73, 15, 3, 1.14f, 0, 0, 0, 0, 3800, 0, 2.0f, 0.09f, 1.0f },
	{ 74, 15, 3, 0.77f, 0, 0, 0, 0, 3500, 0, 2.0f, 0.30f, 1.0f },
	{ 75, 10, 0, 1.32f, 2500, 0, 0.07f, 1.0f, 3500, 0, 2.0f, 0.02f, 0.2f },
	{ 76, 18, 0, 1.28f, 980, 0, 0.10f, 1.0f, 2000, 0, 2.0f, 0.02f, 0.3f },
	{ 77, 18, 0, 1.39f, 720, 0, 0.12f, 1.0f, 1600, 0, 2.0f, 0.02f, 0.3f },
	{ 78, -10, 4, 1.87f, 620, -120, 0.16f, 1.0f, 1000, 0, 1.0f, 0.05f, 0.2f },
	{ 79, -10, 4, 1.37f, 420, -100, 0.28f, 1.0f, 800, 0, 1.0f, 0.05f, 0.2f },
	{ 80, -22, 5, 0.32f, 0, 0, 0, 0, 9000, 4300, 1.0f, 0.12f, 0.05f },
	{ 81, -22, 5, 0.48f, 0, 0, 0, 0, 9000, 4300, 1.0f, 2.0f, 0.05f },
	{ 82, 10, 0, 0.88f, 0, 0, 0, 0, 8500, 0, 1.2f, 0.10f, 1.0f },
	{ 83, 10, 0, 0.91f, 0, 0, 0, 0, 9000, 5600, 1.2f, 0.6f, 0.4f },
	{ 84, 10, 0, 0.81f, 0, 0, 0, 0, 9000, 3700, 1.2f, 2.0f, 0.1f },
	{ 85, 10, 0, 0.57f, 1500, 0, 0.04f, 1.0f, 3000, 0, 1.0f, 0.03f, 0.7f },
	{ 86, 0, 6, 0.86f, 72, 15, 0.35f, 1.0f, 600, 0, 0.7f, 0.05f, 0.2f },
	{ 87, 0, 6, 1.95f, 65, 15, 1.10f, 1.0f, 600, 0, 0.7f, 0.05f, 0.2f }
};

static midi_sample_t *Drum_Make (const drum_t *d)
{
	/* six bars that are in no tune, as a cymbal rings */
	static const float clang[] = { 1.0f, 1.342f, 1.524f, 1.876f, 2.219f, 2.677f, 3.33f, 4.11f };
	float *out = bank_scratch;
	double length = (d->seconds > d->hiss_seconds ? d->seconds : d->hiss_seconds) + 0.02;
	int    frames = (int)(length * BANK_RATE), i, k;

	if (frames > 2 * BANK_LOOP)
		frames = 2 * BANK_LOOP;
	memset(out, 0, frames * sizeof(float));
	bank_seed = d->key * 32452843u + 1u;
	if (d->tone > 0.0f)
	{
		/* The skin is tight when it is struck, and gives. */
		double phase = 0.0;
		float  gain  = d->tone, shrink = (float)pow(10.0, -3.0 / (d->seconds * BANK_RATE));
		float  bent  = 1.0f, less = (float)pow(10.0, -3.0 / (0.12 * BANK_RATE));
		for (i = 0; i < frames; i++)
		{
			out[i] += gain * (float)sin(phase);
			phase  += 2.0 * M_PI * (d->hz + d->falls * bent) / BANK_RATE;
			gain   *= shrink;
			bent   *= less;
		}
	}
	if (d->hissing > 0.0f)
		Struck_Noise(out, frames, BANK_RATE, d->hiss, d->narrow, d->hiss_seconds, d->hissing);
	if (d->metal)
		for (k = 0; k < 8; k++)
			for (i = 1; i <= 2; i++)
				if (d->metal * clang[k] * i < 18000.0f)
					Struck_Partial(out, frames, 2.0 * M_PI * d->metal * clang[k] * i / BANK_RATE,
							pow(10.0, -3.0 / (d->hiss_seconds * (1.2 - 0.1 * k) * BANK_RATE)),
							0.16f / i, (float)(k * 2.4));
	return Struck_Done(out, frames, BANK_RATE, d->key, 0.1f);
}

/* ------------------------------------------------------------------ */
/* The instruments                                                      */
/* ------------------------------------------------------------------ */

/* How one is played: H_ or S_ and S below, how loud, and its envelope */
#define S 64
typedef struct {
	byte  tone;
	byte  flags;
	signed char octave;
	byte  level;		/* of 100 */
	short attack, release;	/* milliseconds */
} program_t;
enum { WIDE = 1, VIBRATO = 2, TREMOLO = 4, SWELL = 8, DAMPED = 16, BLOWN = 32, FADES = 64 };

static const program_t bank[128] = {
	/* pianos */
	{ S + S_PIANO, 0, 0, 105, 0, 300 }, { S + S_PIANO, 0, 0, 105, 0, 300 },
	{ S + S_PIANO, 0, 0, 120, 0, 300 }, { S + S_PIANO, TREMOLO, 0, 130, 0, 300 },
	{ S + S_EPIANO, 0, 0, 180, 0, 250 }, { S + S_EPIANO, TREMOLO, 0, 130, 0, 250 },
	{ S + S_HARPSI, 0, 0, 105, 0, 200 }, { S + S_CLAVI, 0, 0, 120, 0, 100 },
	/* chromatic percussion */
	{ S + S_CELESTA, 0, 0, 100, 0, 900 }, { S + S_GLOCK, 0, 1, 140, 0, 1200 },
	{ S + S_MUSICBOX, 0, 0, 165, 0, 1200 }, { S + S_VIBES, TREMOLO, 0, 250, 0, 900 },
	{ S + S_MARIMBA, 0, 0, 90, 0, 600 }, { S + S_XYLO, 0, 0, 70, 0, 500 },
	{ S + S_TUBULAR, 0, 0, 220, 0, 1800 }, { S + S_DULCIMER, 0, 0, 110, 0, 600 },
	/* organs */
	{ H_ORGAN, 0, 0, 100, 5, 60 }, { H_ORGAN, 0, 0, 85, 3, 60 },
	{ H_ORGAN, TREMOLO, 0, 110, 5, 60 }, { H_CHURCH, WIDE, 0, 85, 60, 350 },
	{ H_REED_ORGAN, 0, 0, 95, 40, 100 }, { H_REED_ORGAN, WIDE, 0, 80, 30, 100 },
	{ H_REED_ORGAN, VIBRATO, 0, 90, 20, 100 }, { H_REED_ORGAN, WIDE, 0, 65, 30, 100 },
	/* guitars */
	{ S + S_NYLON, 0, 0, 175, 0, 200 }, { S + S_STEEL, 0, 0, 125, 0, 200 },
	{ S + S_ELECTRIC, 0, 0, 210, 0, 200 }, { S + S_ELECTRIC, 0, 0, 90, 0, 200 },
	{ S + S_MUTED, 0, 0, 145, 0, 150 }, { H_BRASS, FADES, 0, 100, 3, 150 },
	{ H_SAW, FADES, 0, 125, 3, 150 }, { S + S_EPIANO, 0, 1, 190, 0, 200 },
	/* basses */
	{ S + S_BASS, 0, 0, 150, 0, 150 }, { S + S_FINGERED, 0, 0, 180, 0, 120 },
	{ S + S_PICKED, 0, 0, 125, 0, 120 }, { S + S_FINGERED, VIBRATO, 0, 190, 0, 120 },
	{ S + S_SLAP, 0, 0, 195, 0, 100 }, { S + S_SLAP, 0, 0, 80, 0, 100 },
	{ S + S_SYNTH_BASS, 0, 0, 160, 0, 100 }, { S + S_SYNTH_BASS, 0, 0, 155, 0, 100 },
	/* strings */
	{ H_SOLO, VIBRATO, 0, 130, 70, 180 }, { H_SOLO, VIBRATO, 0, 125, 80, 200 },
	{ H_SOLO, VIBRATO, 0, 135, 90, 220 }, { H_SOLO, VIBRATO, 0, 110, 100, 240 },
	{ H_STRINGS, WIDE | TREMOLO, 0, 80, 80, 300 }, { S + S_PIZZICATO, 0, 0, 125, 0, 250 },
	{ S + S_HARP, 0, 0, 250, 0, 700 }, { S + S_TIMPANI, 0, 0, 125, 0, 900 },
	/* ensembles */
	{ H_STRINGS, WIDE, 0, 85, 90, 350 }, { H_STRINGS, WIDE, 0, 85, 250, 600 },
	{ H_SYNTH_STRINGS, WIDE, 0, 65, 60, 450 }, { H_SYNTH_STRINGS, WIDE | SWELL, 0, 110, 200, 600 },
	{ H_AAH, WIDE, 0, 110, 130, 400 }, { H_OOH, WIDE, 0, 90, 120, 400 },
	{ H_AAH, WIDE | VIBRATO, 0, 110, 60, 300 }, { H_BRASS, DAMPED | WIDE, 0, 250, 0, 300 },
	/* brass */
	{ H_TRUMPET, BLOWN | VIBRATO, 0, 75, 30, 120 }, { H_BRASS, BLOWN, 0, 80, 40, 140 },
	{ H_HORN, BLOWN, 0, 80, 45, 150 }, { H_TRUMPET, BLOWN, 0, 50, 30, 120 },
	{ H_HORN, BLOWN | WIDE, 0, 185, 60, 200 }, { H_BRASS, BLOWN | WIDE, 0, 60, 35, 160 },
	{ H_SAW, BLOWN | WIDE, 0, 130, 30, 200 }, { H_WARM, BLOWN | WIDE, 0, 115, 50, 250 },
	/* reeds */
	{ H_SAX, BLOWN | VIBRATO, 0, 80, 35, 120 }, { H_SAX, BLOWN | VIBRATO, 0, 75, 35, 120 },
	{ H_SAX, BLOWN | VIBRATO, 0, 85, 40, 120 }, { H_SAX, BLOWN | VIBRATO, 0, 60, 45, 120 },
	{ H_OBOE, VIBRATO, 0, 105, 40, 120 }, { H_ENGLISH, VIBRATO, 0, 100, 45, 130 },
	{ H_BASSOON, 0, 0, 90, 45, 120 }, { H_CLARINET, 0, 0, 95, 45, 120 },
	/* pipes */
	{ H_FLUTE, VIBRATO, 0, 125, 50, 130 }, { H_FLUTE, VIBRATO, 0, 105, 60, 140 },
	{ H_FLUTE, 0, 0, 120, 40, 110 }, { H_FLUTE, WIDE | VIBRATO, 0, 105, 70, 200 },
	{ H_FLUTE, 0, 0, 80, 50, 150 }, { H_FLUTE, VIBRATO, 0, 110, 80, 180 },
	{ H_FLUTE, VIBRATO, 0, 175, 40, 100 }, { H_FLUTE, VIBRATO, 0, 170, 50, 130 },
	/* leads */
	{ H_SQUARE, 0, 0, 165, 5, 100 }, { H_SAW, 0, 0, 140, 5, 100 },
	{ H_FLUTE, VIBRATO, 0, 150, 20, 150 }, { H_SQUARE, FADES, 0, 135, 3, 150 },
	{ H_SAW, FADES, 0, 130, 3, 150 }, { H_AAH, VIBRATO, 0, 160, 40, 200 },
	{ H_SAW, WIDE, 0, 110, 5, 150 }, { H_SAW, WIDE, 0, 160, 5, 150 },
	/* pads */
	{ H_GLASS, WIDE | FADES, 0, 100, 20, 900 }, { H_WARM, WIDE, 0, 95, 350, 900 },
	{ H_SYNTH_STRINGS, WIDE, 0, 80, 40, 500 }, { H_AAH, WIDE, 0, 110, 300, 900 },
	{ H_GLASS, WIDE, 0, 60, 300, 900 }, { H_GLASS, WIDE | SWELL, 0, 95, 200, 1200 },
	{ H_HALO, WIDE, 0, 105, 350, 1000 }, { H_SAW, WIDE | SWELL, 0, 95, 400, 1000 },
	/* effects */
	{ S + S_CRYSTAL, WIDE, 0, 155, 0, 1500 }, { H_WARM, WIDE | SWELL, 0, 105, 300, 1200 },
	{ S + S_CRYSTAL, WIDE, 0, 140, 0, 1500 }, { H_HALO, WIDE | FADES, 0, 150, 20, 1000 },
	{ H_GLASS, WIDE | FADES, 0, 165, 10, 1000 }, { H_OOH, WIDE | VIBRATO | SWELL, 0, 105, 400, 1200 },
	{ H_WARM, WIDE | FADES, 0, 155, 20, 900 }, { H_SAW, WIDE | SWELL, 0, 110, 100, 800 },
	/* plucked round the world */
	{ S + S_SITAR, 0, 0, 105, 0, 400 }, { S + S_STEEL, 0, 0, 155, 0, 200 },
	{ S + S_KOTO, 0, 0, 75, 0, 200 }, { S + S_KOTO, 0, 0, 135, 0, 400 },
	{ S + S_KALIMBA, 0, 0, 170, 0, 400 }, { H_PIPES, 0, 0, 85, 20, 80 },
	{ H_SOLO, VIBRATO, 0, 110, 50, 150 }, { H_PIPES, VIBRATO, 0, 90, 30, 100 },
	/* struck */
	{ S + S_CRYSTAL, 0, 1, 170, 0, 900 }, { S + S_AGOGO, 0, 0, 75, 0, 500 },
	{ S + S_STEELPAN, 0, 0, 135, 0, 400 }, { S + S_WOODBLOCK, 0, 0, 120, 0, 300 },
	{ S + S_TAIKO, 0, 0, 195, 0, 900 }, { S + S_TOM, 0, 0, 85, 0, 700 },
	{ S + S_SYNTH_DRUM, 0, 0, 170, 0, 700 }, { H_HALO, SWELL, 0, 20, 1200, 200 },
	/* noises */
	{ S + S_MUTED, 0, 1, 40, 0, 100 }, { H_FLUTE, WIDE, 1, 20, 100, 200 },
	{ H_WARM, WIDE | SWELL, -1, 40, 900, 1500 }, { H_FLUTE, VIBRATO, 1, 40, 20, 100 },
	{ S + S_GLOCK, TREMOLO, 0, 60, 0, 300 }, { H_WARM, WIDE | TREMOLO, -1, 60, 200, 900 },
	{ H_HALO, WIDE | TREMOLO, -1, 40, 200, 900 }, { S + S_TAIKO, 0, 0, 120, 0, 500 }
};
#undef S

/* The samples, by what they are of */
static midi_sample_t *bank_held[H_COUNT][BANK_ZONES];
static midi_sample_t *bank_struck[S_COUNT][BANK_ZONES];
static midi_sample_t *bank_drums[sizeof(drums) / sizeof(drums[0])];
static midi_program_t *bank_programs[MIDI_PROGRAMS];

static int16_t Bank_Cents (int milliseconds)
{
	return (int16_t)(milliseconds < 1 ? -12000
			: 1200.0 * log(milliseconds / 1000.0) / 0.69314718055994531);
}

static void Bank_Region (midi_region_t *r, const program_t *p, int zone)
{
	int16_t *g = r->gen;

	Midi_RegionDefaults(r);
	r->key_lo = (byte)(zone ? ZONE_ROOT(zone) - 6 : 0);
	r->key_hi = (byte)(zone < BANK_ZONES - 1 ? ZONE_ROOT(zone) + 5 : 127);
	r->gain   = p->level * 0.01f;
	g[SF_TUNE_COARSE] = p->octave * 12;
	g[SF_VOLENV + ENV_ATTACK]  = Bank_Cents(p->attack);
	g[SF_VOLENV + ENV_RELEASE] = Bank_Cents(p->release * 2);
	if (p->tone < 64)
		g[SF_LOOPS] = 1;
	if (p->flags & VIBRATO)
	{
		g[SF_VIBLFO_DELAY] = Bank_Cents(350);
		g[SF_VIBLFO_RATE]  = -650;		/* 5.6 Hz */
		g[SF_VIBLFO_PITCH] = 14;
	}
	if (p->flags & TREMOLO)
	{
		g[SF_MODLFO_RATE]   = p->tone == H_STRINGS ? 250 : -700;
		g[SF_MODLFO_VOLUME] = p->tone == H_STRINGS ? 45 : 20;
	}
	if (p->flags & FADES)
	{
		g[SF_VOLENV + ENV_DECAY]   = Bank_Cents(9000);
		g[SF_VOLENV + ENV_SUSTAIN] = 300;
	}
	if (p->flags & DAMPED)
	{
		g[SF_VOLENV + ENV_DECAY]   = Bank_Cents(1400);
		g[SF_VOLENV + ENV_SUSTAIN] = 1000;
	}
	if (p->flags & (SWELL | BLOWN))
	{
		/* it opens as it is held, or as it is blown harder at first */
		g[SF_FILTER]                = (int16_t)(p->flags & SWELL ? 8200 : 9000);
		g[SF_MODENV_FILTER]         = (int16_t)(p->flags & SWELL ? 3600 : 3800);
		g[SF_MODENV + ENV_ATTACK]   = Bank_Cents(p->flags & SWELL ? 2500 : p->attack * 2);
		g[SF_MODENV + ENV_DECAY]    = Bank_Cents(3000);
		g[SF_MODENV + ENV_SUSTAIN]  = (int16_t)(p->flags & SWELL ? 0 : 300);
		g[SF_MODENV + ENV_RELEASE]  = Bank_Cents(1500);
	}
}

static qboolean Bank_Scratch (void)
{
	int half, k;

	if (bank_scratch)
		return true;
	bank_scratch = (float *)malloc(4 * BANK_LOOP * sizeof(float));
	if (!bank_scratch)
		return false;
	for (half = 1; half < BANK_LOOP; half <<= 1)
		for (k = 0; k < half; k++)
		{
			bank_scratch[2 * BANK_LOOP + half + k] = (float)cos(M_PI * k / half);
			bank_scratch[3 * BANK_LOOP + half + k] = (float)sin(M_PI * k / half);
		}
	return true;
}

static void Bank_Drum (midi_program_t *p, int key)
{
	const int      count = (int)(sizeof(drums) / sizeof(drums[0]));
	const drum_t  *d;
	midi_region_t *r;
	int            i;

	if (!p->regions)
	{
		if (!(p->regions = (midi_region_t *)calloc(count, sizeof(*r))))
			return;
		p->count = count;
		for (i = 0; i < count; i++)
		{
			d = &drums[i];
			r = &p->regions[i];
			Midi_RegionDefaults(r);
			r->key_lo = r->key_hi = d->key;
			/* (those beyond the set are its last and its first) */
			if (i == count - 1)
				r->key_hi = 127;
			if (!i)
				r->key_lo = 0;
			r->gain                    = d->level;
			r->gen[SF_SCALE]           = 0;
			r->gen[SF_PAN]             = d->pan * 10;
			r->gen[SF_EXCLUSIVE]       = d->group;
			r->gen[SF_ROOT]            = d->key;
			r->gen[SF_VOLENV + ENV_RELEASE] = Bank_Cents(6000);
		}
	}
	for (i = 0; i < count; i++)
	{
		r = &p->regions[i];
		if (r->sample || key < r->key_lo || key > r->key_hi)
			continue;
		if (!bank_drums[i] && Bank_Scratch())
			bank_drums[i] = Drum_Make(&drums[i]);
		r->sample = bank_drums[i];
	}
}

void MidiBank_Need (midi_program_t *p, int program, int key)
{
	const program_t *how;
	int zone, side, sides;

	bank_programs[program] = p;
	if (program >= 128)
	{
		Bank_Drum(p, key);
		return;
	}
	how   = &bank[program];
	sides = how->flags & WIDE ? 2 : 1;
	if (!p->regions)
	{
		if (!(p->regions = (midi_region_t *)calloc(BANK_ZONES * sides, sizeof(*p->regions))))
			return;
		p->count = BANK_ZONES * sides;
		for (zone = 0; zone < p->count; zone++)
		{
			midi_region_t *r = &p->regions[zone];
			Bank_Region(r, how, zone / sides);
			if (sides == 2)
			{
				/* two groups of players: the same loop from two places */
				r->gen[SF_PAN] = zone & 1 ? 280 : -280;
				r->gain       *= 0.75f;
				if (zone & 1 && how->tone < 64)
					r->gen[SF_START] = 13007;
				else if (zone & 1)
					r->gen[SF_TUNE_FINE] = 7;
			}
		}
	}
	for (side = 0; side < p->count; side++)
	{
		midi_region_t  *r = &p->regions[side];
		midi_sample_t **s;

		if (r->sample || key < r->key_lo || key > r->key_hi)
			continue;
		zone = side / sides;
		s    = how->tone < 64 ? &bank_held[how->tone][zone] : &bank_struck[how->tone - 64][zone];
		if (!*s && Bank_Scratch())
			*s = how->tone < 64 ? Held_Make(how->tone, ZONE_ROOT(zone))
				: Struck_Make(how->tone - 64, ZONE_ROOT(zone));
		r->sample = *s;
	}
}

void MidiBank_Free (void)
{
	int i, z;

	for (i = 0; i < MIDI_PROGRAMS; i++)
		if (bank_programs[i])
			free(bank_programs[i]->regions);
	for (z = 0; z < BANK_ZONES; z++)
	{
		for (i = 0; i < H_COUNT; i++)
			free(bank_held[i][z]);
		for (i = 0; i < S_COUNT; i++)
			free(bank_struck[i][z]);
	}
	for (i = 0; i < (int)(sizeof(bank_drums) / sizeof(bank_drums[0])); i++)
		free(bank_drums[i]);
	free(bank_scratch);
	bank_scratch = NULL;
	memset(bank_held, 0, sizeof(bank_held));
	memset(bank_struck, 0, sizeof(bank_struck));
	memset(bank_drums, 0, sizeof(bank_drums));
	memset(bank_programs, 0, sizeof(bank_programs));
}
#endif /* USE_CODEC_MIDI */
