/*
 * MIDI music: a player of standard MIDI files with a synthesiser of its
 * own.  It plays the instruments of a SoundFont, version 2, where there is
 * one, and those of midi_bank.c where there is none.
 *
 * This program is free software; you can redistribute it and/or modify
 * it under the terms of the GNU General Public License as published by
 * the Free Software Foundation; either version 2 of the License, or (at
 * your option) any later version.
 *
 * This program is distributed in the hope that it will be useful, but
 * WITHOUT ANY WARRANTY; without even the implied warranty of
 * MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.
 *
 * See the GNU General Public License for more details.
 */

#include "quakedef.h"

#ifdef USE_CODEC_MIDI
#include <math.h>
#include <stdlib.h>
#include <string.h>
#include <streams/file_stream.h>
#include <retro_dirent.h>
#include <file/file_path.h>
#include <compat/strl.h>

#include "sound.h"
#include "common.h"
#include "console.h"
#include "sys.h"
#include "snd_codec.h"
#include "snd_codeci.h"
#include "snd_midi.h"

#ifndef M_PI
#define M_PI 3.14159265358979323846
#endif

/* forward declarations */
RFILE *rfopen(const char *path, const char *mode);
int rfclose(RFILE *stream);
int64_t rfseek(RFILE *stream, int64_t offset, int origin);
int64_t rftell(RFILE *stream);
int64_t rfread(void *buffer, size_t elem_size, size_t elem_count, RFILE *stream);

#define MIDI_CHANNELS 16
#define MIDI_DRUMS    9
#define MIDI_VOICES   96
#define MIDI_BLOCK    64	/* frames between two looks at the envelopes */
#define MIDI_SILENCE  96.0f	/* dB down: not heard */
#define MIDI_MOST     (4 << 20)	/* the largest file taken */

/* ------------------------------------------------------------------ */
/* Instruments                                                          */
/* ------------------------------------------------------------------ */

static midi_program_t midi_programs[MIDI_PROGRAMS];

void Midi_RegionDefaults (midi_region_t *r)
{
	static const byte never[] = { 21, 23, 25, 26, 27, 28, 30, 33, 34, 35, 36, 38 };
	int i;

	memset(r, 0, sizeof(*r));
	for (i = 0; i < (int)sizeof(never); i++)
		r->gen[never[i]] = -12000;
	r->gen[SF_FILTER] = 13500;
	r->gen[SF_SCALE]  = 100;
	r->gen[SF_KEY] = r->gen[SF_VELOCITY] = r->gen[SF_ROOT] = -1;
	r->key_hi = r->vel_hi = 127;
	r->gain   = 1.0f;
}

midi_sample_t *Midi_NewSample (int frames)
{
	midi_sample_t *s = (midi_sample_t *)calloc(1, sizeof(*s)
			+ ((size_t)frames + 2 * MIDI_GUARD) * sizeof(int16_t));
	if (s)
	{
		s->pcm    = (int16_t *)(s + 1) + MIDI_GUARD;
		s->frames = frames;
	}
	return s;
}

/* A SoundFont stays open for as long as its instruments may be asked for:
 * only the samples that a tune plays are read. */
typedef struct { byte *data; int count; } font_table_t;
enum { PHDR, PBAG, PGEN, INST, IBAG, IGEN, SHDR, FONT_TABLES };
static const char font_names[FONT_TABLES][5] =
	{ "phdr", "pbag", "pgen", "inst", "ibag", "igen", "shdr" };
static const byte font_sizes[FONT_TABLES] = { 38, 4, 4, 22, 4, 4, 46 };
static struct {
	RFILE          *file;
	int64_t         pcm_at;		/* where the samples are in it */
	int64_t         pcm_frames;
	font_table_t    table[FONT_TABLES];
	midi_sample_t **samples;	/* as many as SHDR has */
	qboolean        looked;
} font;

static unsigned int Get16 (const byte *p) { return p[0] | p[1] << 8; }
static unsigned int Get32 (const byte *p) { return Get16(p) | Get16(p + 2) << 16; }

static void Font_Close (void)
{
	int i;

	if (font.samples)
		for (i = 0; i < font.table[SHDR].count; i++)
			free(font.samples[i]);
	free(font.samples);
	for (i = 0; i < FONT_TABLES; i++)
		free(font.table[i].data);
	if (font.file)
		rfclose(font.file);
	memset(&font, 0, sizeof(font));
}

/* Reads the lists of the file from `at` to `end` */
static qboolean Font_Lists (int64_t at, int64_t end)
{
	byte    head[12];
	int     i;
	int64_t size;

	while (at + 8 <= end)
	{
		if (rfseek(font.file, at, SEEK_SET) < 0
				|| rfread(head, 1, 8, font.file) != 8)
			return false;
		size = Get32(head + 4);
		at  += 8;
		if (size > end - at)
			size = end - at;
		if (!memcmp(head, "LIST", 4) && size >= 4)
		{
			if (rfread(head, 1, 4, font.file) != 4)
				return false;
			/* (they are not in one another: two deep and no more) */
			if (memcmp(head, "INFO", 4))
			{
				at += 4;
				continue;
			}
		}
		else if (!memcmp(head, "smpl", 4))
		{
			font.pcm_at     = at;
			font.pcm_frames = size / 2;
		}
		else
			for (i = 0; i < FONT_TABLES; i++)
				if (!memcmp(head, font_names[i], 4) && !font.table[i].data
						&& size >= font_sizes[i] && size < (64 << 20))
				{
					font.table[i].count = (int)(size / font_sizes[i]);
					size = (int64_t)font.table[i].count * font_sizes[i];
					font.table[i].data = (byte *)malloc((size_t)size);
					if (!font.table[i].data || rfread(font.table[i].data, 1,
							(size_t)size, font.file) != size)
						return false;
				}
		at += size + (size & 1);
	}
	for (i = 0; i < FONT_TABLES; i++)
		if (font.table[i].count < 2 && i != SHDR)
			return false;
	return font.table[SHDR].count > 0 && font.pcm_frames > 0;
}

static qboolean Font_Take (RFILE *file, int64_t length, const char *name)
{
	byte    head[12];
	int64_t start = rftell(file);

	font.file = file;
	if (rfread(head, 1, 12, file) == 12 && !memcmp(head, "RIFF", 4)
			&& !memcmp(head + 8, "sfbk", 4)
			&& Font_Lists(start + 12, start + length))
	{
		font.samples = (midi_sample_t **)calloc(font.table[SHDR].count,
				sizeof(*font.samples));
		if (font.samples)
		{
			Con_DPrintf("MIDI: %s\n", name);
			font.looked = true;
			return true;
		}
	}
	Con_Printf("%s is no SoundFont that can be played\n", name);
	Font_Close();
	return false;
}

/* midi/soundfont.sf2 of the game, or the first .sf2 by name in the
 * frontend's system directory */
static void Font_Find (void)
{
	RFILE      *file = NULL;
	char        best[256], path[MAX_OSPATH];
	const char *dir = Sys_SystemDirectory();
	struct RDIR *list;
	int64_t     length;

	font.looked = true;
	length = COM_FOpenFile("midi/soundfont.sf2", &file);
	if (length > 0 && file && Font_Take(file, length, "midi/soundfont.sf2"))
		return;
	font.looked = true;
	if (!dir || !dir[0] || !(list = retro_opendir(dir)))
		return;
	best[0] = 0;
	while (retro_readdir(list))
	{
		const char *name = retro_dirent_get_name(list);
		const char *ext  = name ? strrchr(name, '.') : NULL;
		if (ext && !strcasecmp(ext, ".sf2") && strlen(name) < sizeof(best)
				&& (!best[0] || strcasecmp(name, best) < 0))
			strlcpy(best, name, sizeof(best));
	}
	retro_closedir(list);
	if (!best[0])
		return;
	fill_pathname_join(path, dir, best, sizeof(path));
	if (!(file = rfopen(path, "rb")))
		return;
	rfseek(file, 0, SEEK_END);
	length = rftell(file);
	rfseek(file, 0, SEEK_SET);
	Font_Take(file, length, path);
	font.looked = true;
}

/* The generators of one bag, put or added to what is there.  Returns the
 * last one's amount if it is `ends`, which points a level down; or -1. */
static int Font_Bag (int gens, unsigned int from, unsigned int to, int ends,
		qboolean add, midi_region_t *r)
{
	const font_table_t *t = &font.table[gens];

	if (to > (unsigned int)t->count)
		to = t->count;
	for (; from < to; from++)
	{
		const byte *g    = t->data + from * 4;
		int         what = Get16(g), amount = (int16_t)Get16(g + 2);

		if (what == ends)
			return amount & 0xffff;
		if (what == SF_KEYS || what == SF_VELOCITIES)
		{
			byte *lo = what == SF_KEYS ? &r->key_lo : &r->vel_lo;
			byte *hi = what == SF_KEYS ? &r->key_hi : &r->vel_hi;
			*lo = g[2];
			*hi = g[3];
		}
		else if (what < SF_COUNT)
		{
			/* (a preset has no word on these) */
			if (add && (what <= SF_START_COARSE || what == SF_END_COARSE
					|| (what >= SF_LOOPSTART_COARSE && what <= SF_VELOCITY)
					|| what == SF_LOOPEND_COARSE || what == SF_LOOPS
					|| what == SF_EXCLUSIVE || what == SF_ROOT))
				continue;
			if (add)
				amount += r->gen[what];
			r->gen[what] = (int16_t)(amount > 32767 ? 32767
					: amount < -32768 ? -32768 : amount);
		}
	}
	return -1;
}

static unsigned int Font_Index (int table, int i, int at)
{
	const font_table_t *t = &font.table[table];
	return i < t->count ? Get16(t->data + (size_t)i * font_sizes[table] + at) : 0;
}

static void Font_Limit (midi_region_t *r, int what, int least, int most)
{
	if (r->gen[what] < least)
		r->gen[what] = (int16_t)least;
	if (r->gen[what] > most)
		r->gen[what] = (int16_t)most;
}

/* The regions of a program, without their samples */
static void Font_Program (midi_program_t *p, int program)
{
	const font_table_t *presets = &font.table[PHDR];
	int bank = program >= 128 ? 128 : 0, best = -1, rank = 0, i;
	unsigned int zone, zone_end, iz, iz_end;
	midi_region_t preset_all, preset, inst_all, r;

	for (i = 0; i < presets->count - 1; i++)
	{
		int has_program = Font_Index(PHDR, i, 20), score;
		if ((int)Font_Index(PHDR, i, 22) != bank)
			continue;
		score = has_program == (program & 127) ? 3 : has_program == 0 ? 2 : 1;
		if (score > rank)
		{
			rank = score;
			best = i;
		}
	}
	if (best < 0)
		return;
	memset(&preset_all, 0, sizeof(preset_all));
	preset_all.key_hi = preset_all.vel_hi = 127;
	zone     = Font_Index(PHDR, best, 24);
	zone_end = Font_Index(PHDR, best + 1, 24);
	for (i = 0; zone < zone_end && zone + 1 < (unsigned int)font.table[PBAG].count; zone++, i++)
	{
		int inst, k;
		preset = preset_all;
		inst   = Font_Bag(PGEN, Font_Index(PBAG, zone, 0),
				Font_Index(PBAG, zone + 1, 0), SF_INSTRUMENT, false, &preset);
		if (inst < 0)
		{
			if (i == 0)
				preset_all = preset;
			continue;
		}
		if (inst + 1 >= font.table[INST].count)
			continue;
		Midi_RegionDefaults(&inst_all);
		iz     = Font_Index(INST, inst, 20);
		iz_end = Font_Index(INST, inst + 1, 20);
		for (k = 0; iz < iz_end && iz + 1 < (unsigned int)font.table[IBAG].count; iz++, k++)
		{
			midi_region_t *grown;
			int sample, g;

			r      = inst_all;
			sample = Font_Bag(IGEN, Font_Index(IBAG, iz, 0),
					Font_Index(IBAG, iz + 1, 0), SF_SAMPLE, false, &r);
			if (sample < 0)
			{
				if (k == 0)
					inst_all = r;
				continue;
			}
			if (preset.key_lo > r.key_lo) r.key_lo = preset.key_lo;
			if (preset.key_hi < r.key_hi) r.key_hi = preset.key_hi;
			if (preset.vel_lo > r.vel_lo) r.vel_lo = preset.vel_lo;
			if (preset.vel_hi < r.vel_hi) r.vel_hi = preset.vel_hi;
			if (r.key_lo > r.key_hi || r.vel_lo > r.vel_hi
					|| sample >= font.table[SHDR].count || p->count >= 4096)
				continue;
			for (g = 0; g < SF_COUNT; g++)
			{
				int sum = r.gen[g] + preset.gen[g];
				/* What only an instrument says */
				if (g <= SF_START_COARSE || g == SF_END_COARSE
						|| (g >= SF_LOOPSTART_COARSE && g <= SF_VELOCITY)
						|| g == SF_LOOPEND_COARSE || g == SF_LOOPS
						|| g == SF_EXCLUSIVE || g == SF_ROOT)
					continue;
				r.gen[g] = (int16_t)(sum > 32767 ? 32767 : sum < -32768 ? -32768 : sum);
			}
			/* (no more than the format has it) */
			Font_Limit(&r, SF_FILTER_Q, 0, 960);
			Font_Limit(&r, SF_MODLFO_VOLUME, -960, 960);
			Font_Limit(&r, SF_VOLENV_KEYHOLD, -1200, 1200);
			Font_Limit(&r, SF_VOLENV_KEYDECAY, -1200, 1200);
			Font_Limit(&r, SF_MODENV_KEYHOLD, -1200, 1200);
			Font_Limit(&r, SF_MODENV_KEYDECAY, -1200, 1200);
			Font_Limit(&r, SF_REVERB, 0, 1000);
			Font_Limit(&r, SF_SCALE, 0, 1200);
			r.gen[SF_SAMPLE] = (int16_t)sample;
			/* The makers of the first fonts heard 0.4 dB where these say one */
			r.gain = (float)pow(10.0, -0.4 / 200.0
					* (r.gen[SF_ATTENUATION] > 0 ? r.gen[SF_ATTENUATION] : 0));
			grown = (midi_region_t *)realloc(p->regions,
					(p->count + 1) * sizeof(*grown));
			if (!grown)
				return;
			p->regions = grown;
			p->regions[p->count++] = r;
		}
	}
}

static midi_sample_t *Font_Sample (int index)
{
	const byte    *h = font.table[SHDR].data + (size_t)index * font_sizes[SHDR];
	unsigned int   from = Get32(h + 20), to = Get32(h + 24), rate = Get32(h + 36);
	unsigned int   loop_from = Get32(h + 28), loop_to = Get32(h + 32);
	midi_sample_t *s;
	int            i;

	if (font.samples[index])
		return font.samples[index];
	/* (0x8000: it is in the ROM of a sound card) */
	if ((Get16(h + 44) & 0x8000) || to <= from || to > font.pcm_frames
			|| to - from > (64u << 20) || rate < 400 || rate > 192000)
		return NULL;
	if (!(s = Midi_NewSample((int)(to - from))))
		return NULL;
	if (rfseek(font.file, font.pcm_at + (int64_t)from * 2, SEEK_SET) < 0
			|| rfread(s->pcm, 2, s->frames, font.file) != s->frames)
	{
		free(s);
		return NULL;
	}
	if (LittleShort(1) != 1)
		for (i = 0; i < s->frames; i++)
			s->pcm[i] = LittleShort(s->pcm[i]);
	s->rate      = rate;
	s->root      = h[40] < 128 ? h[40] : 60;
	s->tune      = (signed char)h[41];
	s->loop_from = loop_from > from && loop_from < to ? (int)(loop_from - from) : 0;
	s->loop_to   = loop_to > from && loop_to <= to ? (int)(loop_to - from) : s->frames;
	return font.samples[index] = s;
}

static void Midi_Need (int program, int key)
{
	midi_program_t *p = &midi_programs[program];
	int i;

	if (!font.looked)
		Font_Find();
	if (!font.file)
	{
		MidiBank_Need(p, program, key);
		return;
	}
	if (!p->count)
		Font_Program(p, program);
	for (i = 0; i < p->count; i++)
	{
		midi_region_t *r = &p->regions[i];
		if (!r->sample && key >= r->key_lo && key <= r->key_hi)
			r->sample = Font_Sample((uint16_t)r->gen[SF_SAMPLE]);
	}
}

/* ------------------------------------------------------------------ */
/* The tune                                                             */
/* ------------------------------------------------------------------ */

typedef struct {
	uint32_t when;		/* ticks, then frames */
	uint32_t order;
	byte     what, one, two, pad;
	uint32_t tempo;		/* of what 0xff: microseconds a beat */
} midi_event_t;

typedef struct {
	byte  program, volume, expression, pan, wheel, pressure, sustain, echo;
	short bend;
	byte  bend_range;
	unsigned short parameter;	/* the one that data entry sets */
	/* made of them */
	float gain, pan_by, bend_by, wheel_by;
} midi_channel_t;

typedef struct {
	int   stage;
	float left;		/* seconds the stage still takes */
	float at;		/* 0 to 1, or dB down once it decays */
} midi_env_t;

typedef struct {
	const midi_sample_t *sample;	/* NULL: this voice is free */
	const midi_region_t *r;
	uint32_t   pos, frac, order;
	int        from, to, end;
	byte       channel, key, loops, held, exclusive;
	float      cents, gain, pan;
	midi_env_t vol, mod;
	float      mod_wait, mod_phase, mod_rate;
	float      vib_wait, vib_phase, vib_rate;
	/* what the last block worked out, and of what */
	float      down_was, loud, pan_was, pan_l, pan_r, cents_was;
	double     step;
	float      out_l, out_r;	/* gain as the last block left it */
	qboolean   begun;
	float      down;		/* dB, for who is to make room */
	/* filter */
	float      cutoff, b0, b1, a1, a2, z1, z2;
} midi_voice_t;

#define ECHO_LINES 8
typedef struct {
	midi_event_t  *events;
	int            count, next;
	uint32_t       now, length;	/* frames */
	int            rate;
	uint32_t       started;
	midi_channel_t channels[MIDI_CHANNELS];
	midi_voice_t   voices[MIDI_VOICES];
	float         *echo;
	int            echo_size[ECHO_LINES], echo_at[ECHO_LINES];
	float         *echo_line[ECHO_LINES];
	float          echo_back[ECHO_LINES], echo_dull[ECHO_LINES];
	float          echo_low;
} midi_t;

static int Midi_Compare (const void *a, const void *b)
{
	const midi_event_t *x = (const midi_event_t *)a, *y = (const midi_event_t *)b;
	if (x->when != y->when)
		return x->when < y->when ? -1 : 1;
	return x->order < y->order ? -1 : x->order > y->order;
}

static qboolean Midi_Number (const byte **p, const byte *end, uint32_t *value)
{
	int i;

	*value = 0;
	for (i = 0; i < 4 && *p < end; i++)
	{
		byte b = *(*p)++;
		*value = *value << 7 | (b & 127);
		if (b < 128)
			return true;
	}
	return false;
}

static uint32_t Big32 (const byte *p)
{
	return (uint32_t)p[0] << 24 | (uint32_t)p[1] << 16 | (uint32_t)p[2] << 8 | p[3];
}

/* One track's events; where it is damaged it ends. */
static void Midi_Track (midi_t *m, const byte *p, const byte *end, uint32_t *last)
{
	uint32_t      tick = 0, n;
	int           status = 0;
	midi_event_t *e;

	while (p < end && Midi_Number(&p, end, &n) && p < end)
	{
		tick += n;
		if (tick > 0x0fffffff)
			break;
		if (tick > *last)
			*last = tick;
		e = &m->events[m->count];
		e->when  = tick;
		e->order = m->count;
		if (*p == 0xff)
		{
			int kind;
			if (end - p < 2)
				break;
			kind = p[1];
			p   += 2;
			if (!Midi_Number(&p, end, &n) || n > (uint32_t)(end - p) || kind == 0x2f)
				break;
			if (kind == 0x51 && n == 3)
			{
				e->what  = 0xff;
				e->tempo = p[0] << 16 | p[1] << 8 | p[2];
				if (e->tempo)
					m->count++;
			}
			p += n;
			continue;
		}
		if (*p == 0xf0 || *p == 0xf7)
		{
			p++;
			if (!Midi_Number(&p, end, &n) || n > (uint32_t)(end - p))
				break;
			p += n;
			continue;
		}
		if (*p & 0x80)
			status = *p++;
		if (status < 0x80 || status >= 0xf0)
			break;
		n = (status & 0xe0) == 0xc0 ? 1 : 2;
		if ((uint32_t)(end - p) < n)
			break;
		e->what = (byte)status;
		e->one  = p[0] & 127;
		e->two  = n == 2 ? p[1] & 127 : 0;
		p += n;
		m->count++;
	}
}

static qboolean Midi_Parse (midi_t *m, const byte *data, int size)
{
	const byte *p = data, *end = data + size;
	uint32_t    last = 0, tick = 0, n;
	double      per_tick, at = 0.0;
	int         division, i;

	if (size < 14 || memcmp(p, "MThd", 4) || (n = Big32(p + 4)) < 6
			|| n > (uint32_t)size - 8 || (p[8] << 8 | p[9]) > 1)
		return false;
	division = p[12] << 8 | p[13];
	p += 8 + n;
	/* An event takes two bytes at least. */
	m->events = (midi_event_t *)calloc(size / 2 + 1, sizeof(*m->events));
	if (!m->events || !division)
		return false;
	while (end - p >= 8)
	{
		qboolean track = !memcmp(p, "MTrk", 4);
		n  = Big32(p + 4);
		p += 8;
		if (n > (uint32_t)(end - p))
			n = (uint32_t)(end - p);
		if (track)
			Midi_Track(m, p, p + n, &last);
		p += n;
	}
	if (!m->count)
		return false;
	qsort(m->events, m->count, sizeof(*m->events), Midi_Compare);

	/* From ticks to frames */
	if (division & 0x8000)
	{
		int per_second = 256 - (division >> 8), parts = division & 255;
		per_tick = (double)m->rate / (per_second * (parts ? parts : 1));
	}
	else
		per_tick = 0.5 * m->rate / division;
	for (i = 0; i <= m->count; i++)
	{
		midi_event_t *e = &m->events[i];
		uint32_t when = i < m->count ? e->when : last;
		at  += (when - tick) * per_tick;
		tick = when;
		if (at > 2.0e9)
			return false;
		if (i == m->count)
			break;
		e->when = (uint32_t)at;
		if (e->what == 0xff && !(division & 0x8000))
			per_tick = e->tempo * 1e-6 * m->rate / division;
	}
	m->length = (uint32_t)at + 1;
	return true;
}

/* What the tune will play, made before it starts */
static void Midi_NeedAll (const midi_t *m)
{
	byte programs[MIDI_CHANNELS];
	int  i;

	memset(programs, 0, sizeof(programs));
	for (i = 0; i < m->count; i++)
	{
		const midi_event_t *e = &m->events[i];
		int channel = e->what & 15;
		if ((e->what & 0xf0) == 0xc0)
			programs[channel] = e->one;
		else if ((e->what & 0xf0) == 0x90 && e->two)
			Midi_Need((channel == MIDI_DRUMS ? 128 : 0) + programs[channel], e->one);
	}
}

/* ------------------------------------------------------------------ */
/* Voices                                                               */
/* ------------------------------------------------------------------ */

static float Midi_Seconds (int cents)
{
	return cents <= -12000 ? 0.0f : (float)pow(2.0, cents / 1200.0);
}

static void Midi_ChannelGain (midi_channel_t *c)
{
	const float v = c->volume / 127.0f, x = c->expression / 127.0f;

	c->gain     = v * v * x * x;
	c->pan_by   = (c->pan - 64) * (500.0f / 64.0f);
	c->bend_by  = c->bend * (1.0f / 8192.0f) * c->bend_range * 100.0f;
	c->wheel_by = (c->wheel + c->pressure) * (50.0f / 127.0f);
}

static void Midi_Reset (midi_t *m)
{
	int i;

	for (i = 0; i < MIDI_CHANNELS; i++)
	{
		midi_channel_t *c = &m->channels[i];
		memset(c, 0, sizeof(*c));
		c->volume     = 100;
		c->expression = 127;
		c->pan        = 64;
		c->bend_range = 2;
		c->parameter  = 0x3fff;
		c->echo       = 40;
		Midi_ChannelGain(c);
	}
}

/* The stages: delay, attack, hold, decay, sustain, release, over */
enum { STAGE_SUSTAIN = 4, STAGE_RELEASE, STAGE_OVER };

/* Moves an envelope on by dt.  at is 0 to 1 while it attacks and holds,
 * and how far down it is, in parts of `whole`, from there on. */
static void Env_Move (midi_env_t *e, const int16_t *gen, float hold_by, float decay_by,
		float whole, float dt)
{
	float seconds;

	for (;;)
	{
		if (e->stage < ENV_DECAY)
		{
			if (e->left > dt)
			{
				if (e->stage == ENV_ATTACK)
					e->at += (1.0f - e->at) * dt / e->left;
				e->left -= dt;
				return;
			}
			dt     -= e->left;
			e->stage++;
			e->left = e->stage == ENV_DECAY ? 0.0f
				: Midi_Seconds(gen[e->stage]) * (e->stage == ENV_HOLD ? hold_by : 1.0f);
			e->at   = e->stage == ENV_HOLD ? 1.0f : 0.0f;
			continue;
		}
		if (e->stage == ENV_DECAY)
		{
			float down = gen[ENV_SUSTAIN] * (whole / 1000.0f);
			if (whole == 100.0f)
				down = gen[ENV_SUSTAIN] * 0.1f;
			if (down > whole)
				down = whole;
			if (down < 0.0f)
				down = 0.0f;
			seconds = Midi_Seconds(gen[ENV_DECAY]) * decay_by;
			e->at   = seconds > dt * 0.01f ? e->at + whole * dt / seconds : down;
			if (e->at >= down)
			{
				e->at    = down;
				e->stage = STAGE_SUSTAIN;
			}
		}
		else if (e->stage == STAGE_RELEASE)
		{
			/* (never so short that it is heard as a click) */
			seconds = Midi_Seconds(gen[ENV_RELEASE]);
			if (seconds < 0.03f)
				seconds = 0.03f;
			e->at  += whole * dt / seconds;
			if (e->at >= whole)
			{
				e->at    = whole;
				e->stage = STAGE_OVER;
			}
		}
		return;
	}
}

static void Env_Release (midi_env_t *e, qboolean decibels)
{
	if (e->stage >= STAGE_RELEASE)
		return;
	if (e->stage < ENV_DECAY)
	{
		float level = e->stage == ENV_DELAY ? 0.0f : e->at;
		e->at = !decibels ? 1.0f - level
			: level > 1e-5f ? (float)(-20.0 * log10(level)) : 100.0f;
	}
	e->stage = STAGE_RELEASE;
}

static void Voice_Release (midi_voice_t *v)
{
	v->held = 0;
	Env_Release(&v->vol, true);
	Env_Release(&v->mod, false);
	if (v->loops == 3)
		v->loops = 0;
}

static void Midi_NoteOff (midi_t *m, int channel, int key)
{
	int i;

	for (i = 0; i < MIDI_VOICES; i++)
	{
		midi_voice_t *v = &m->voices[i];
		if (!v->sample || v->held != 1 || v->channel != channel || v->key != key)
			continue;
		if (m->channels[channel].sustain >= 64)
			v->held = 2;
		else
			Voice_Release(v);
	}
}

/* Lets go of what a channel, or with -1 every one, holds */
static void Midi_LetGo (midi_t *m, int channel, qboolean pedal_only)
{
	int i;

	for (i = 0; i < MIDI_VOICES; i++)
	{
		midi_voice_t *v = &m->voices[i];
		if (v->sample && v->held && (channel < 0 || v->channel == channel)
				&& (v->held == 2 || !pedal_only))
			Voice_Release(v);
	}
}

static midi_voice_t *Midi_FreeVoice (midi_t *m)
{
	midi_voice_t *best = &m->voices[0];
	int i;

	for (i = 0; i < MIDI_VOICES; i++)
	{
		midi_voice_t *v = &m->voices[i];
		if (!v->sample)
			return v;
		if (v->down - (v->held ? 100.0f : 0.0f)
				> best->down - (best->held ? 100.0f : 0.0f))
			best = v;
	}
	return best;
}

static void Midi_StartVoice (midi_t *m, const midi_region_t *r, int channel, int key, int velocity)
{
	const midi_sample_t *s = r->sample;
	const int16_t       *g = r->gen;
	midi_voice_t        *v;
	int                  from, to, end, start, i;
	float                loud;

	if (g[SF_EXCLUSIVE])
		for (i = 0; i < MIDI_VOICES; i++)
		{
			v = &m->voices[i];
			/* (the other regions of this very note stay) */
			if (v->sample && v->channel == channel && v->order != m->started
					&& v->exclusive == (byte)g[SF_EXCLUSIVE])
			{
				Voice_Release(v);
				if (v->vol.at < 70.0f)
					v->vol.at = 70.0f;
			}
		}
	start = g[SF_START] + g[SF_START_COARSE] * 32768;
	end   = s->frames + g[SF_END] + g[SF_END_COARSE] * 32768;
	from  = s->loop_from + g[SF_LOOPSTART] + g[SF_LOOPSTART_COARSE] * 32768;
	to    = s->loop_to + g[SF_LOOPEND] + g[SF_LOOPEND_COARSE] * 32768;
	if (end > s->frames)
		end = s->frames;
	if (start < 0 || start >= end)
		start = 0;
	if (end <= start)
		return;

	v = Midi_FreeVoice(m);
	memset(v, 0, sizeof(*v));
	v->loops = g[SF_LOOPS] & 3;
	if (from < 0 || to > s->frames || to - from < 8)
		v->loops = 0;
	if (g[SF_KEY] >= 0 && g[SF_KEY] < 128)
		key = g[SF_KEY];
	if (g[SF_VELOCITY] > 0 && g[SF_VELOCITY] < 128)
		velocity = g[SF_VELOCITY];
	v->sample    = s;
	v->r         = r;
	v->pos       = start;
	v->from      = from;
	v->to        = to;
	v->end       = end;
	v->channel   = channel;
	v->held      = 1;
	v->order     = m->started;
	v->exclusive = (byte)g[SF_EXCLUSIVE];
	v->cents     = (float)((key - (g[SF_ROOT] >= 0 && g[SF_ROOT] < 128 ? g[SF_ROOT] : s->root))
			* g[SF_SCALE] + g[SF_TUNE_COARSE] * 100 + g[SF_TUNE_FINE] + s->tune);
	loud         = velocity / 127.0f;
	v->gain      = loud * loud * r->gain / 32768.0f;
	v->pan       = g[SF_PAN];
	v->cutoff    = -1.0f;
	v->down_was  = v->pan_was = v->cents_was = -1e9f;
	v->vol.left  = Midi_Seconds(g[SF_VOLENV]);
	v->mod.left  = Midi_Seconds(g[SF_MODENV]);
	v->mod_wait  = Midi_Seconds(g[SF_MODLFO_DELAY]);
	v->vib_wait  = Midi_Seconds(g[SF_VIBLFO_DELAY]);
	v->mod_rate  = (float)(8.176 * pow(2.0, g[SF_MODLFO_RATE] / 1200.0));
	v->vib_rate  = (float)(8.176 * pow(2.0, g[SF_VIBLFO_RATE] / 1200.0));
}

static void Midi_NoteOn (midi_t *m, int channel, int key, int velocity)
{
	const midi_channel_t *c = &m->channels[channel];
	const midi_program_t *p = &midi_programs[(channel == MIDI_DRUMS ? 128 : 0) + c->program];
	int i;

	Midi_NoteOff(m, channel, key);
	m->started++;
	for (i = 0; i < p->count; i++)
	{
		const midi_region_t *r = &p->regions[i];
		if (!r->sample || key < r->key_lo || key > r->key_hi
				|| velocity < r->vel_lo || velocity > r->vel_hi)
			continue;
		Midi_StartVoice(m, r, channel, key, velocity);
	}
	for (i = 0; i < MIDI_VOICES; i++)
		if (m->voices[i].sample && m->voices[i].order == m->started)
			m->voices[i].key = (byte)key;
}

static void Midi_Control (midi_t *m, int channel, int what, int value)
{
	midi_channel_t *c = &m->channels[channel];

	switch (what)
	{
	case 1:   c->wheel      = value; break;
	case 6:   if (c->parameter == 0) c->bend_range = value > 24 ? 24 : value; break;
	case 7:   c->volume     = value; break;
	case 10:  c->pan        = value; break;
	case 11:  c->expression = value; break;
	case 91:  c->echo       = value; break;
	case 98:
	case 99:  c->parameter  = 0x3fff; break;
	case 100: c->parameter  = (c->parameter & 0x3f80) | value; break;
	case 101: c->parameter  = (c->parameter & 127) | value << 7; break;
	case 64:
		c->sustain = value;
		if (value < 64)
			Midi_LetGo(m, channel, true);
		break;
	case 121:
		c->wheel = c->pressure = 0;
		c->bend  = 0;
		c->expression = 127;
		c->parameter  = 0x3fff;
		if (c->sustain)
			Midi_LetGo(m, channel, true);
		c->sustain = 0;
		break;
	case 120:
	case 123: Midi_LetGo(m, channel, false); break;
	default: return;
	}
	Midi_ChannelGain(c);
}

static void Midi_Event (midi_t *m, const midi_event_t *e)
{
	const int       channel = e->what & 15;
	midi_channel_t *c = &m->channels[channel];

	switch (e->what & 0xf0)
	{
	case 0x80: Midi_NoteOff(m, channel, e->one); break;
	case 0x90:
		if (e->two)
			Midi_NoteOn(m, channel, e->one, e->two);
		else
			Midi_NoteOff(m, channel, e->one);
		break;
	case 0xb0: Midi_Control(m, channel, e->one, e->two); break;
	case 0xc0: c->program = e->one; break;
	case 0xd0: c->pressure = e->one; Midi_ChannelGain(c); break;
	case 0xe0: c->bend = (short)((e->one | e->two << 7) - 8192); Midi_ChannelGain(c); break;
	}
}

/* ------------------------------------------------------------------ */
/* The sound                                                            */
/* ------------------------------------------------------------------ */

/* A triangle of -1 to 1 that starts at nothing and goes up */
static float Lfo_Move (float *wait, float *phase, float rate, float dt)
{
	float p;

	if (*wait > 0.0f)
	{
		*wait -= dt;
		return 0.0f;
	}
	*phase += rate * dt;
	if (*phase >= 1.0f)
		*phase -= (float)(int)*phase;
	p = *phase;
	return p < 0.25f ? p * 4.0f : p < 0.75f ? 2.0f - p * 4.0f : p * 4.0f - 4.0f;
}

static void Voice_Filter (midi_voice_t *v, float cents, int rate)
{
	double hz, w, q, cs, al, a0, gain;
	float  resonance = v->r->gen[SF_FILTER_Q] * 0.1f - 3.01f;

	hz = 8.176 * pow(2.0, cents / 1200.0);
	if (hz > rate * 0.45)
		hz = rate * 0.45;
	q    = pow(10.0, resonance / 20.0);
	gain = v->r->gen[SF_FILTER_Q] > 0 ? 1.0 / sqrt(q) : 1.0;
	w    = 2.0 * M_PI * hz / rate;
	cs   = cos(w);
	al   = sin(w) / (2.0 * q);
	a0   = 1.0 + al;
	v->b0 = (float)((1.0 - cs) * 0.5 * gain / a0);
	v->b1 = (float)((1.0 - cs) * gain / a0);
	v->a1 = (float)(-2.0 * cs / a0);
	v->a2 = (float)((1.0 - al) / a0);
	v->cutoff = cents;
}

/* Adds n frames of a voice to out, and to what echoes */
static void Voice_Mix (midi_t *m, midi_voice_t *v, float *out, float *send, int n)
{
	const midi_channel_t *c   = &m->channels[v->channel];
	const int16_t        *g   = v->r->gen;
	const int16_t        *pcm = v->sample->pcm;
	const float           dt  = (float)n / m->rate;
	const float           key = (float)(60 - v->key);
	float     mod, vib, bright, cents, level, pan, gain_l, gain_r, step_l, step_r, echo;
	float     l, r, z1 = v->z1, z2 = v->z2;
	double    step;
	uint32_t  step_i, step_f, pos = v->pos, frac = v->frac, was;
	qboolean  filtered;
	float     x[MIDI_BLOCK];
	qboolean  ended = false;
	int       i;

	Env_Move(&v->vol, g + SF_VOLENV,
			g[SF_VOLENV_KEYHOLD] ? (float)pow(2.0, g[SF_VOLENV_KEYHOLD] * key / 1200.0) : 1.0f,
			g[SF_VOLENV_KEYDECAY] ? (float)pow(2.0, g[SF_VOLENV_KEYDECAY] * key / 1200.0) : 1.0f,
			100.0f, dt);
	if (v->vol.stage == ENV_DELAY)
		return;
	Env_Move(&v->mod, g + SF_MODENV,
			g[SF_MODENV_KEYHOLD] ? (float)pow(2.0, g[SF_MODENV_KEYHOLD] * key / 1200.0) : 1.0f,
			g[SF_MODENV_KEYDECAY] ? (float)pow(2.0, g[SF_MODENV_KEYDECAY] * key / 1200.0) : 1.0f,
			1.0f, dt);
	bright = v->mod.stage < ENV_DECAY ? v->mod.at : 1.0f - v->mod.at;
	mod    = Lfo_Move(&v->mod_wait, &v->mod_phase, v->mod_rate, dt);
	vib    = Lfo_Move(&v->vib_wait, &v->vib_phase, v->vib_rate, dt);

	/* How loud, moving there over the block */
	v->down = v->vol.stage < ENV_DECAY ? 0.0f : v->vol.at;
	if (v->down != v->down_was)
	{
		v->down_was = v->down;
		v->loud     = (float)exp(v->down * -0.11512925464970229);
	}
	level   = v->vol.stage < ENV_DECAY ? v->vol.at : v->loud;
	if (g[SF_MODLFO_VOLUME])
		level *= (float)exp(mod * g[SF_MODLFO_VOLUME] * 0.011512925464970229);
	if (v->vol.stage == STAGE_OVER || (v->vol.stage >= STAGE_SUSTAIN && v->down >= MIDI_SILENCE))
		level = 0.0f;
	level *= v->gain * c->gain;
	/* (let go, and at its loudest the last bit) */
	if (v->vol.stage >= STAGE_RELEASE && level * 32768.0f < 1.0f / 32768.0f)
		level = 0.0f;
	pan    = v->pan + c->pan_by;
	if (pan < -500.0f) pan = -500.0f;
	if (pan > 500.0f)  pan = 500.0f;
	if (pan != v->pan_was)
	{
		v->pan_was = pan;
		v->pan_l   = (float)cos((pan + 500.0f) * (M_PI / 2000.0));
		v->pan_r   = (float)sin((pan + 500.0f) * (M_PI / 2000.0));
	}
	gain_l = level * v->pan_l;
	gain_r = level * v->pan_r;
	if (!v->begun)
	{
		/* What starts at once has its start whole. */
		v->begun = true;
		if (v->vol.stage != ENV_ATTACK)
		{
			v->out_l = gain_l;
			v->out_r = gain_r;
		}
	}
	step_l = (gain_l - v->out_l) / n;
	step_r = (gain_r - v->out_r) / n;
	l = v->out_l;
	r = v->out_r;
	v->out_l = gain_l;
	v->out_r = gain_r;
	echo = c->echo * (1.0f / 127.0f) * 0.5f + g[SF_REVERB] * 0.001f;

	/* How high */
	cents = v->cents + c->bend_by + mod * g[SF_MODLFO_PITCH]
		+ vib * (g[SF_VIBLFO_PITCH] + c->wheel_by) + bright * g[SF_MODENV_PITCH];
	if (cents != v->cents_was)
	{
		v->cents_was = cents;
		v->step      = v->sample->rate / m->rate * exp(cents * (0.69314718055994531 / 1200.0));
		if (v->step > 64.0)
			v->step = 64.0;
	}
	step   = v->step;
	step_i = (uint32_t)step;
	step_f = (uint32_t)((step - step_i) * 4294967295.0);

	cents    = g[SF_FILTER] + bright * g[SF_MODENV_FILTER] + mod * g[SF_MODLFO_FILTER];
	if (cents < 1500.0f)
		cents = 1500.0f;
	filtered = cents < 13400.0f || g[SF_FILTER_Q] > 0;
	if (filtered)
	{
		if (cents > 13500.0f)
			cents = 13500.0f;
		if (cents - v->cutoff > 4.0f || v->cutoff - cents > 4.0f)
			Voice_Filter(v, cents, m->rate);
	}

	/* What is read, a run at a time between the loop's ends */
	for (i = 0; i < n; )
	{
		uint32_t stop = v->loops ? (uint32_t)v->to : (uint32_t)v->end;
		int      run;

		if (v->loops)
			while (pos >= stop)
				pos -= v->to - v->from;
		else if (pos >= stop)
		{
			ended = true;
			break;
		}
		run = (int)((double)(stop - pos) / step);
		if (run > n - i)
			run = n - i;
		/* (one at a time where the end is close) */
		if (run < 1)
			run = 1;
		for (; run > 0; run--, i++)
		{
			const int16_t *p = pcm + pos;
			const float t = (float)(int)(frac >> 8) * (1.0f / 16777216.0f);
			const float before = p[-1], one = p[0], two = p[1], after = p[2];
			/* a cubic through four of them */
			x[i] = one + 0.5f * t * (two - before
				+ t * (2.0f * before - 5.0f * one + 4.0f * two - after
				+ t * (3.0f * (one - two) + after - before)));
			was   = frac;
			frac += step_f;
			pos  += step_i + (frac < was);
		}
	}
	n = i;
	if (filtered)
	{
		const float b0 = v->b0, b1 = v->b1, a1 = v->a1, a2 = v->a2;
		for (i = 0; i < n; i++)
		{
			const float y = b0 * x[i] + z1;
			z1   = b1 * x[i] - a1 * y + z2;
			z2   = b0 * x[i] - a2 * y;
			x[i] = y;
		}
	}
	for (i = 0; i < n; i++)
	{
		const float by_l = l + step_l * (float)i, by_r = r + step_r * (float)i;
		out[i * 2]     += x[i] * by_l;
		out[i * 2 + 1] += x[i] * by_r;
		send[i]        += x[i] * (by_l + by_r) * echo;
	}
	if (ended)
	{
		v->sample = NULL;
		return;
	}
	v->pos  = pos;
	v->frac = frac;
	/* (nothing so small that it slows the arithmetic) */
	v->z1 = z1 < 1e-15f && z1 > -1e-15f ? 0.0f : z1;
	v->z2 = z2 < 1e-15f && z2 > -1e-15f ? 0.0f : z2;
	if (level == 0.0f && v->vol.stage >= STAGE_SUSTAIN)
		v->sample = NULL;
}

/* A hall: eight delays that feed one another.  They are long and die away
 * soon: else a few pitches ring in them, and a note held on one of those is
 * nearly undone by its own echo. */
static qboolean Echo_Make (midi_t *m)
{
	static const short sizes[ECHO_LINES] = { 1931, 2213, 2591, 2969, 3347, 3779, 4211, 4691 };
	int i, all = 0;

	for (i = 0; i < ECHO_LINES; i++)
	{
		m->echo_size[i] = (int)(sizes[i] * (double)m->rate / 44100.0) + 1;
		/* down 60 dB in 1.2 seconds */
		m->echo_back[i] = (float)pow(10.0, -3.0 * m->echo_size[i] / (1.2 * m->rate));
		all += m->echo_size[i];
	}
	if (!(m->echo = (float *)calloc(all, sizeof(float))))
		return false;
	for (i = 0, all = 0; i < ECHO_LINES; i++)
	{
		m->echo_line[i] = m->echo + all;
		all += m->echo_size[i];
	}
	return true;
}

static void Echo_Mix (midi_t *m, float *out, const float *send, int n)
{
	int i, k;

	for (i = 0; i < n; i++)
	{
		float got[ECHO_LINES], sum = 0.0f, in;
		/* no rumble: from about 200 Hz up */
		m->echo_low += (send[i] - m->echo_low) * 0.028f;
		in = send[i] - m->echo_low + 1e-18f;
		for (k = 0; k < ECHO_LINES; k++)
		{
			float x = m->echo_line[k][m->echo_at[k]];
			/* the walls take the highs */
			m->echo_dull[k] += (x - m->echo_dull[k]) * 0.6f;
			got[k] = m->echo_dull[k] * m->echo_back[k];
			sum   += got[k];
		}
		sum *= 2.0f / ECHO_LINES;
		for (k = 0; k < ECHO_LINES; k++)
		{
			m->echo_line[k][m->echo_at[k]] = in + got[k] - sum;
			if (++m->echo_at[k] >= m->echo_size[k])
				m->echo_at[k] = 0;
		}
		out[i * 2]     += (got[0] - got[2] + got[4] - got[6]) * 0.2f;
		out[i * 2 + 1] += (got[1] - got[3] + got[5] - got[7]) * 0.2f;
	}
}

static void Midi_Frames (midi_t *m, float *out, int frames)
{
	float send[MIDI_BLOCK];
	int   i, n;

	memset(out, 0, (size_t)frames * 2 * sizeof(float));
	while (frames > 0)
	{
		while (m->next < m->count && m->events[m->next].when <= m->now)
			Midi_Event(m, &m->events[m->next++]);
		n = frames > MIDI_BLOCK ? MIDI_BLOCK : frames;
		if (m->next < m->count && m->events[m->next].when - m->now < (uint32_t)n)
			n = (int)(m->events[m->next].when - m->now);
		memset(send, 0, sizeof(send));
		for (i = 0; i < MIDI_VOICES; i++)
			if (m->voices[i].sample)
				Voice_Mix(m, &m->voices[i], out, send, n);
		Echo_Mix(m, out, send, n);
		out    += n * 2;
		frames -= n;
		m->now += n;
	}
}

/* ------------------------------------------------------------------ */
/* The codec                                                            */
/* ------------------------------------------------------------------ */

static void Midi_Free (midi_t *m)
{
	if (!m)
		return;
	free(m->events);
	free(m->echo);
	free(m);
}

static midi_t *Midi_Load (RFILE *file, int size, int rate)
{
	midi_t  *m;
	byte    *data;
	qboolean good = false;

	if (size < 14 || size > MIDI_MOST)
		return NULL;
	m    = (midi_t *)calloc(1, sizeof(*m));
	data = (byte *)malloc(size);
	if (m && data && rfread(data, 1, size, file) == size)
	{
		m->rate = rate;
		good    = Midi_Parse(m, data, size) && Echo_Make(m);
	}
	free(data);
	if (good)
	{
		Midi_NeedAll(m);
		return m;
	}
	Midi_Free(m);
	return NULL;
}

void S_MidiPrepare (const char *filename)
{
	RFILE *file = NULL;
	int    size = COM_FOpenFile(filename, &file);

	if (!file)
		return;
	if (size > 0)
		Midi_Free(Midi_Load(file, size, 44100));
	rfclose(file);
}

static qboolean S_MIDI_CodecInitialize (void)
{
	return true;
}

static void S_MIDI_CodecShutdown (void)
{
	int i;

	if (font.file)
		for (i = 0; i < MIDI_PROGRAMS; i++)
			free(midi_programs[i].regions);
	else
		MidiBank_Free();
	memset(midi_programs, 0, sizeof(midi_programs));
	Font_Close();
}

static qboolean S_MIDI_CodecOpenStream (snd_stream_t *stream)
{
	int     rate = snd_speed >= 8000 && snd_speed <= 192000 ? snd_speed : 44100;
	midi_t *m    = Midi_Load(stream->fh.file, (int)stream->fh.length, rate);

	if (!m)
	{
		Con_Printf("%s is no MIDI file that can be played\n", stream->name);
		return false;
	}
	Midi_Reset(m);
	stream->priv          = m;
	stream->info.rate     = rate;
	stream->info.bits     = 32;
	stream->info.width    = 4;
	stream->info.channels = 2;
	return true;
}

static int S_MIDI_CodecReadStream (snd_stream_t *stream, int bytes, void *buffer)
{
	midi_t  *m      = (midi_t *)stream->priv;
	uint32_t frames = (uint32_t)bytes / (2 * sizeof(float));

	if (m->now >= m->length)
		return 0;
	if (frames > m->length - m->now)
		frames = m->length - m->now;
	Midi_Frames(m, (float *)buffer, (int)frames);
	return (int)(frames * 2 * sizeof(float));
}

/* From the start again, over what still sounds */
static int S_MIDI_CodecRewindStream (snd_stream_t *stream)
{
	midi_t *m = (midi_t *)stream->priv;

	Midi_LetGo(m, -1, false);
	Midi_Reset(m);
	m->now  = 0;
	m->next = 0;
	return 0;
}

static void S_MIDI_CodecCloseStream (snd_stream_t *stream)
{
	Midi_Free((midi_t *)stream->priv);
	stream->priv = NULL;
	S_CodecUtilClose(&stream);
}

snd_codec_t midi_codec =
{
	CODECTYPE_MIDI,
	true,	/* always available. */
	"mid",
	S_MIDI_CodecInitialize,
	S_MIDI_CodecShutdown,
	S_MIDI_CodecOpenStream,
	S_MIDI_CodecReadStream,
	S_MIDI_CodecRewindStream,
	S_MIDI_CodecCloseStream,
	NULL
};
#endif /* USE_CODEC_MIDI */
