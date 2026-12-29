/*
 * Background music handling for Quakespasm (adapted from uHexen2)
 * Handles streaming music as raw sound samples and runs the midi driver
 *
 * Copyright (C) 1999-2005 Id Software, Inc.
 * Copyright (C) 2010-2012 O.Sezer <sezero@users.sourceforge.net>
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
 *
 * You should have received a copy of the GNU General Public License along
 * with this program; if not, write to the Free Software Foundation, Inc.,
 * 51 Franklin Street, Fifth Floor, Boston, MA  02110-1301  USA
 *
 */

#include <math.h>
#include "forget.h"
#include "quakedef.h"
#include "console.h"
#include "common.h"
#include "cmd.h"
#include "sound.h"

#include "snd_codec.h"
#ifdef USE_CODEC_MIDI
#include "snd_midi.h"
#endif
#include <compat/strl.h>
#include "bgmusic.h"
#include "savestate.h"

#define MUSIC_DIRNAME	"music"

qboolean	bgmloop;
cvar_t		bgm_extmusic = {"bgm_extmusic", "1", false};

static qboolean	no_extmusic= false;
static float	old_volume = -1.0f;

typedef enum _bgm_player
{
	BGM_NONE = -1,
	BGM_MIDIDRV = 1,
	BGM_STREAMER,
	ENSURE_INT_BGMPLAYER = 0x70000000
} bgm_player_t;

typedef struct music_handler_s
{
	unsigned int	type;	/* 1U << n (see snd_codec.h)	*/
	bgm_player_t	player;	/* Enumerated bgm player type	*/
	int	is_available;	/* -1 means not present		*/
	const char	*ext;	/* Expected file extension	*/
	const char	*dir;	/* Where to look for music file */
	struct music_handler_s	*next;
} music_handler_t;

static music_handler_t wanted_handlers[] =
{
	{ CODECTYPE_VORBIS,BGM_STREAMER,-1,  "ogg", MUSIC_DIRNAME, NULL },
	{ CODECTYPE_OPUS, BGM_STREAMER, -1, "opus", MUSIC_DIRNAME, NULL },
	{ CODECTYPE_MP3,  BGM_STREAMER, -1,  "mp3", MUSIC_DIRNAME, NULL },
	{ CODECTYPE_FLAC, BGM_STREAMER, -1, "flac", MUSIC_DIRNAME, NULL },
	{ CODECTYPE_WAV,  BGM_STREAMER, -1,  "wav", MUSIC_DIRNAME, NULL },
	{ CODECTYPE_MOD,  BGM_STREAMER, -1,  "it",  MUSIC_DIRNAME, NULL },
	{ CODECTYPE_MOD,  BGM_STREAMER, -1,  "s3m", MUSIC_DIRNAME, NULL },
	{ CODECTYPE_MOD,  BGM_STREAMER, -1,  "xm",  MUSIC_DIRNAME, NULL },
	{ CODECTYPE_MOD,  BGM_STREAMER, -1,  "mod", MUSIC_DIRNAME, NULL },
	{ CODECTYPE_UMX,  BGM_STREAMER, -1,  "umx", MUSIC_DIRNAME, NULL },
	{ CODECTYPE_MIDI, BGM_STREAMER, -1,  "mid", "midi",        NULL },
	{ CODECTYPE_NONE, BGM_NONE,     -1,   NULL,         NULL,  NULL }
};

static music_handler_t *music_handlers = NULL;

#define ANY_CODECTYPE	0xFFFFFFFF
#define CDRIP_TYPES	(CODECTYPE_VORBIS | CODECTYPE_MP3 | CODECTYPE_FLAC | CODECTYPE_WAV)
#define CDRIPTYPE(x)	(((x) & CDRIP_TYPES) != 0)

static snd_stream_t *bgmstream = NULL;
static const snd_stream_t *bgm_buf_stream;	/* whose samples the mix buffer holds */

/* The music the game has asked for, and the one last started or stopped.
 * They are brought together when a frame is heard (BGM_Update): a frame
 * nobody hears, of which run-ahead makes many, opens and closes nothing. */
enum { bgm_none = 0, bgm_track, bgm_file };
typedef struct {
	int      kind;
	int      track;
	qboolean looping;
	char     name[MAX_QPATH];
	unsigned serial;	/* times the game has asked so far */
} bgm_ask_t;
static bgm_ask_t bgm_want, bgm_now;
static qboolean  bgm_paused;
/* Seconds since a track that is played once was asked for: where it is, for
 * whoever opens it later than that.  Of the one that is open, how much of
 * it was passed over to get there, or -1 when it is there; and where the
 * last one ended. */
#define BGM_LONGEST 3600.0f
static float     bgm_played;
static float     bgm_passed = -1.0f;
static float     bgm_ended;

static void BGM_Close (void);

static void BGM_Ask (int kind, int track, qboolean looping, const char *name)
{
	bgm_want.kind    = kind;
	bgm_want.track   = track;
	bgm_want.looping = looping;
	memset(bgm_want.name, 0, sizeof(bgm_want.name));
	strlcpy(bgm_want.name, name, sizeof(bgm_want.name));
	bgm_want.serial++;
	bgm_paused       = false;
	bgm_played       = 0.0f;
}

static void BGM_Play_f (void)
{
	if (Cmd_Argc() == 2)
	{
		BGM_Play (Cmd_Argv(1));
	}
	else
	{
		Con_Printf ("music <musicfile>\n");
		return;
	}
}

static void BGM_Pause_f (void)
{
	BGM_Pause ();
}

static void BGM_Resume_f (void)
{
	BGM_Resume ();
}

static void BGM_Loop_f (void)
{
	if (Cmd_Argc() == 2)
	{
		if (strcasecmp(Cmd_Argv(1),  "0") == 0 ||
		    strcasecmp(Cmd_Argv(1),"off") == 0)
			bgmloop = false;
		else if (strcasecmp(Cmd_Argv(1), "1") == 0 ||
		         strcasecmp(Cmd_Argv(1),"on") == 0)
			bgmloop = true;
		else if (strcasecmp(Cmd_Argv(1),"toggle") == 0)
			bgmloop = !bgmloop;
	}

	if (bgmloop)
		Con_Printf("Music will be looped\n");
	else
		Con_Printf("Music will not be looped\n");
}

static void BGM_Stop_f (void)
{
	BGM_Stop();
}

/* What a drive with the game's disc in it is told: the tracks are files here.
 * Half-Life's levels ask for their music with it. */
static void BGM_CD_f (void)
{
	const char *what = Cmd_Argv(1);
	const int track = Cmd_Argc() > 2 ? Q_atoi(Cmd_Argv(2)) : 0;
	const qboolean loop = !strcasecmp(what, "loop");

	if (loop || !strcasecmp(what, "play"))
	{
		if (track > 0 && track < 100)
			BGM_PlayCDtrack((byte)track, loop);
		else
			BGM_Stop();
	}
	else if (!strcasecmp(what, "stop"))
		BGM_Stop();
	else if (!strcasecmp(what, "pause"))
		BGM_Pause();
	else if (!strcasecmp(what, "resume"))
		BGM_Resume();
	else
		Con_Printf("cd play|loop <track>, stop, pause, resume\n");
}

qboolean BGM_Init (void)
{
	music_handler_t *handlers = NULL;
	int i;

	Cvar_RegisterVariable(&bgm_extmusic);
	Cmd_AddCommand("music", BGM_Play_f);
	Cmd_AddCommand("cd", BGM_CD_f);
	Cmd_AddCommand("music_pause", BGM_Pause_f);
	Cmd_AddCommand("music_resume", BGM_Resume_f);
	Cmd_AddCommand("music_loop", BGM_Loop_f);
	Cmd_AddCommand("music_stop", BGM_Stop_f);

	if (COM_CheckParm("-noextmusic") != 0)
		no_extmusic = true;

	bgmloop = true;

	for (i = 0; wanted_handlers[i].type != CODECTYPE_NONE; i++)
	{
		switch (wanted_handlers[i].player)
		{
		case BGM_MIDIDRV:
		/* not supported in quake */
			break;
		case BGM_STREAMER:
			wanted_handlers[i].is_available =
				S_CodecIsAvailable(wanted_handlers[i].type);
			break;
		case BGM_NONE:
		default:
			break;
		}
		if (wanted_handlers[i].is_available != -1)
		{
			if (handlers)
			{
				handlers->next = &wanted_handlers[i];
				handlers = handlers->next;
			}
			else
			{
				music_handlers = &wanted_handlers[i];
				handlers = music_handlers;
			}
		}
	}

	return true;
}

void BGM_Shutdown (void)
{
	BGM_Stop();
	BGM_Close();
	bgm_now = bgm_want;
/* sever our connections to
 * midi_drv and snd_codec */
	music_handlers = NULL;

	/* Reset -noextmusic latch so a fresh argv parse on the next
	 * BGM_Init takes effect.  Without this, removing -noextmusic
	 * between sessions on a statically-linked target leaves
	 * external music silently disabled. */
	no_extmusic = false;
}

static void BGM_Play_noext (const char *filename, unsigned int allowed_types)
{
	char tmp[MAX_OSPATH];
	music_handler_t *handler;

	handler = music_handlers;
	while (handler)
	{
		if (! (handler->type & allowed_types))
		{
			handler = handler->next;
			continue;
		}
		if (!handler->is_available)
		{
			handler = handler->next;
			continue;
		}
		snprintf(tmp, sizeof(tmp), "%s/%s.%s",
			   handler->dir, filename, handler->ext);
		switch (handler->player)
		{
		case BGM_MIDIDRV:
		/* not supported in quake */
			break;
		case BGM_STREAMER:
			bgmstream = S_CodecOpenStreamType(tmp, handler->type);
			if (bgmstream)
				return;		/* success */
			break;
		case BGM_NONE:
		default:
			break;
		}
		handler = handler->next;
	}

	Con_Printf("Couldn't handle music file %s\n", filename);
}

static void BGM_OpenFile (const char *filename)
{
	char tmp[MAX_OSPATH];
	const char *ext;
	music_handler_t *handler;

	if (music_handlers == NULL)
		return;

	if (!filename || !*filename)
	{
		Con_DPrintf("null music file name\n");
		return;
	}

	ext = COM_FileExtension(filename);
	if (! *ext)	/* try all things */
	{
		BGM_Play_noext(filename, ANY_CODECTYPE);
		return;
	}

	handler = music_handlers;
	while (handler)
	{
		if (handler->is_available &&
		    !strcasecmp(ext, handler->ext))
			break;
		handler = handler->next;
	}
	if (!handler)
	{
		Con_Printf("Unhandled extension for %s\n", filename);
		return;
	}
	snprintf(tmp, sizeof(tmp), "%s/%s", handler->dir, filename);
	switch (handler->player)
	{
	case BGM_MIDIDRV:
	/* not supported in quake */
		break;
	case BGM_STREAMER:
		bgmstream = S_CodecOpenStreamType(tmp, handler->type);
		if (bgmstream)
			return;		/* success */
		break;
	case BGM_NONE:
	default:
		break;
	}

	Con_Printf("Couldn't handle music file %s\n", filename);
}

/* The names that the tracks of Half-Life's disc, from the second on, have as
 * files in its media directory */
static const char *BGM_MediaName (int track, char *name, int size)
{
	/* Half-Life, Prospero and Suspense, by their letter and number */
	static const char names[27][4] = {
		"H01", "P01", "H12", "H07", "H10", "S01", "S03", "H09", "H02",
		"H13", "H04", "H15", "H14", "H16", "S02", "H03", "H08", "P02",
		"H05", "P04", "H11", "H06", "P03", "H17", "P05", "S05", "S07"
	};
	const char *n;

	if (track < 2 || track > 28)
		return NULL;
	n = names[track - 2];
	snprintf(name, size, "media/%s%s.mp3", *n == 'H' ? "Half-Life"
			: *n == 'P' ? "Prospero" : "Suspense", n + 1);
	return name;
}

/* Is there a file for it?  Its kind, and in name[MAX_OSPATH] which. */
static unsigned int BGM_FindTrack (byte track, char *name)
{
	char tmp[MAX_OSPATH];
	unsigned int type = 0;
	music_handler_t *handler;

	if (no_extmusic || !bgm_extmusic.value)
		return 0;
	for (handler = music_handlers; handler; handler = handler->next)
	{
		if (!handler->is_available || !CDRIPTYPE(handler->type))
			continue;
		snprintf(tmp, sizeof(tmp), "%s/track%02d.%s",
				MUSIC_DIRNAME, (int)track, handler->ext);
		if (!COM_FileExists(tmp))
			continue;
		type = handler->type;
		memcpy(name, tmp, sizeof(tmp));
	}
	if (!type && S_CodecIsAvailable(CODECTYPE_MP3) == 1
			&& BGM_MediaName(track, tmp, sizeof(tmp)) && COM_FileExists(tmp))
	{
		type = CODECTYPE_MP3;
		memcpy(name, tmp, sizeof(tmp));
	}
	return type;
}

qboolean BGM_HasTrack (byte track)
{
	char name[MAX_OSPATH];

	return BGM_FindTrack(track, name) != 0;
}

qboolean BGM_HasFile (const char *name)
{
	music_handler_t *handler;

	for (handler = music_handlers; handler; handler = handler->next)
		if (handler->is_available && COM_FileExists(va("%s/%s.%s",
				handler->dir, name, handler->ext)))
			return true;
	return false;
}

/* Makes ready what a file takes time for, while the level loads. */
void BGM_Prepare (const char *name)
{
#ifdef USE_CODEC_MIDI
	music_handler_t *handler;

	for (handler = music_handlers; handler; handler = handler->next)
		if (handler->is_available && COM_FileExists(va("%s/%s.%s",
				handler->dir, name, handler->ext)))
		{
			if (handler->type == CODECTYPE_MIDI)
				S_MidiPrepare(va("%s/%s.%s", handler->dir, name, handler->ext));
			break;
		}
#endif
}

static void BGM_OpenTrack (byte track)
{
/* instead of searching by the order of music_handlers, do so by
 * the order of searchpath priority: the file from the searchpath
 * with the highest path_id is most likely from our own gamedir
 * itself. This way, if a mod has track02 as a *.mp3 file, which
 * is below *.ogg in the music_handler order, the mp3 will still
 * have priority over track02.ogg from, say, id1.
 */
	char name[MAX_OSPATH];
	const unsigned int type = BGM_FindTrack(track, name);

	if (!type)
		return;
	bgmstream = S_CodecOpenStreamType(name, type);
	if (!bgmstream)
		Con_Printf("Couldn't handle music file %s\n", name);
}

static void BGM_Close (void)
{
	if (bgmstream)
	{
		bgmstream->status = STREAM_NONE;
		S_CodecCloseStream(bgmstream);
		bgmstream = NULL;
		/* What was decoded of it and not played is dropped with it. */
		bgm_buf_stream = NULL;
	}
}

void BGM_Play (const char *filename)
{
	BGM_Ask(bgm_file, 0, false, filename ? filename : "");
}

void BGM_PlayCDtrack (byte track, qboolean looping)
{
	BGM_Ask(bgm_track, track, looping, "");
}

void BGM_Stop (void)
{
	BGM_Ask(bgm_none, 0, false, "");
}

void BGM_Pause (void)
{
	bgm_paused = true;
}

void BGM_Resume (void)
{
	bgm_paused = false;
}

void BGM_State (state_t *st, int version)
{
	State_Range(st, &bgm_want.kind, bgm_none, bgm_file);
	State_Range(st, &bgm_want.track, 0, 255);
	State_Word(st, &bgm_want.looping);
	State_String(st, bgm_want.name, sizeof(bgm_want.name));
	State_Word(st, &bgm_want.serial);
	State_Word(st, &bgm_paused);
	if (version >= 5)
		State_Word(st, &bgm_played);
	else
		bgm_played = 0.0f;
	if (st->loading)
	{
		/* Music that is playing already plays on. */
		qboolean same = bgm_now.kind == bgm_want.kind
			&& bgm_now.track == bgm_want.track
			&& bgm_now.looping == bgm_want.looping
			&& !strcmp(bgm_now.name, bgm_want.name);
		if (!(bgm_played >= 0.0f && bgm_played <= BGM_LONGEST))
			bgm_played = 0.0f;
		/* (that has ended since is begun again) */
		if (same && !bgmstream && version >= 5 && bgm_want.kind == bgm_track
				&& !bgm_want.looping && bgm_played + 1.0f < bgm_ended)
			same = false;
		bgm_now.serial = same ? bgm_want.serial : bgm_want.serial - 1;
	}
}

/* ------------------------------------------------------------------ */
/* The stream's way into the mix                                        */
/* ------------------------------------------------------------------ */

/* The decoder writes here and the mixer reads it from here: there is
 * no queue of converted samples in between.  One frame more than is
 * decoded at a time, for the frame kept back to interpolate from. */
#define BGM_FRAMES 2048
static union {
	float   f[(BGM_FRAMES + 1) * 2];
	int16_t s[(BGM_FRAMES + 1) * 2];
	byte    b[(BGM_FRAMES + 1) * 2 * 4];
} bgm_buf;
static int      bgm_have;	/* source frames in the buffer */
static uint32_t bgm_pos;	/* frame the next output sample starts in */
static uint32_t bgm_frac;	/* and how far into it, in 2^-32 */

/* Sample k (frame * channels + channel) as a float in [-1, 1]. */
#if !defined(SND_KERNEL_NO_SIMD) \
    && (defined(__SSE2__) || defined(_M_X64) || (defined(_M_IX86_FP) && _M_IX86_FP >= 2))
#include <emmintrin.h>
#define BGM_SSE2 1
#endif

/* The frames from pos and frac on, each drawn between its two
 * neighbours, times a gain that moves, added to out: GET is the sample
 * at an index as a float, CHANNELS how many a frame has. */
#define BGM_GET_F(k) (bgm_buf.f[k])
#define BGM_GET_S(k) ((float)bgm_buf.s[k] * (1.0f / 32768.0f))
#define BGM_GET_B(k) ((float)((int)bgm_buf.b[k] - 128) * (1.0f / 128.0f))
#define BGM_LERP_LOOP(GET, CHANNELS) \
	for (i = 0; i < n; i++, g += dg) \
	{ \
		const float    part_ = (float)(int)(frac >> 8) * (1.0f / 16777216.0f); \
		const uint32_t was_  = frac; \
		const int      at_   = (int)pos * (CHANNELS); \
		float one_ = GET(at_), two_ = GET(at_ + (CHANNELS)); \
		l = r = one_ + (two_ - one_) * part_; \
		if ((CHANNELS) == 2) \
		{ \
			one_ = GET(at_ + 1); \
			two_ = GET(at_ + 3); \
			r    = one_ + (two_ - one_) * part_; \
		} \
		out[i * 2]     += l * g; \
		out[i * 2 + 1] += r * g; \
		frac += step_f; \
		pos  += step_i + (frac < was_); \
	}

static float BGM_Sample (int width, int k)
{
	if (width == 4)
		return bgm_buf.f[k];
	if (width == 2)
		return (float)bgm_buf.s[k] * (1.0f / 32768.0f);
	return (float)((int)bgm_buf.b[k] - 128) * (1.0f / 128.0f);
}

/* A stream at a higher rate than the output's has what lies above the
 * output's range taken out before it is resampled, or it would fold back
 * down as tones that are not in the music: two second order low-pass
 * sections, run over the frames as they are decoded, in place.  Float
 * streams only (Vorbis, FLAC); the few tracks that come as plain PCM
 * are resampled as they are. */
static struct {
	int   in_rate, out_rate;	/* what the coefficients are for; 0: none */
	float b0, b1, b2, a1, a2;
	float z[2][2][2];		/* [section][channel][delay] */
} bgm_lp;
static int bgm_out_rate;

static void BGM_LowPass (float *frames, int count, int channels)
{
	const int in_rate = bgmstream->info.rate;
	int sec, c, i;

	if (in_rate <= bgm_out_rate || bgm_out_rate <= 0)
		return;
	if (bgm_lp.in_rate != in_rate || bgm_lp.out_rate != bgm_out_rate)
	{
		/* Butterworth, at nine tenths of the output's half rate. */
		double w  = 2.0 * 3.14159265358979323846 * 0.45 * bgm_out_rate / in_rate;
		double cs = cos(w), al = sin(w) / (2.0 * 0.7071067811865476);
		double a0 = 1.0 + al;
		bgm_lp.b0 = (float)((1.0 - cs) * 0.5 / a0);
		bgm_lp.b1 = (float)((1.0 - cs) / a0);
		bgm_lp.b2 = bgm_lp.b0;
		bgm_lp.a1 = (float)(-2.0 * cs / a0);
		bgm_lp.a2 = (float)((1.0 - al) / a0);
		bgm_lp.in_rate  = in_rate;
		bgm_lp.out_rate = bgm_out_rate;
		memset(bgm_lp.z, 0, sizeof(bgm_lp.z));
	}
	for (sec = 0; sec < 2; sec++)
		for (c = 0; c < channels; c++)
		{
			float z1 = bgm_lp.z[sec][c][0], z2 = bgm_lp.z[sec][c][1];
			float *p = frames + c;
			for (i = 0; i < count; i++, p += channels)
			{
				float x = *p;
				float y = bgm_lp.b0 * x + z1;
				z1 = bgm_lp.b1 * x - bgm_lp.a1 * y + z2;
				z2 = bgm_lp.b2 * x - bgm_lp.a2 * y;
				*p = y;
			}
			/* (nothing so small that it slows the arithmetic) */
			if (z1 < 1e-20f && z1 > -1e-20f) z1 = 0.0f;
			if (z2 < 1e-20f && z2 > -1e-20f) z2 = 0.0f;
			bgm_lp.z[sec][c][0] = z1;
			bgm_lp.z[sec][c][1] = z2;
		}
}

/* Keeps the frames not read yet and decodes up to `want` more behind
 * them.  False when there is nothing more to come: the stream ended and
 * does not loop, or failed, and has been stopped. */
static qboolean BGM_Fill (int want)
{
	const int frame_bytes = bgmstream->info.width * bgmstream->info.channels;
	qboolean  just_rewound = false;
	int       keep, res;

	keep = bgm_have - (int)bgm_pos;
	if (keep < 0)
		keep = 0;
	if (keep && bgm_pos)
		memmove(bgm_buf.b, bgm_buf.b + (size_t)bgm_pos * frame_bytes,
				(size_t)keep * frame_bytes);
	bgm_have = keep;
	bgm_pos  = 0;

	if (want > BGM_FRAMES + 1 - keep)
		want = BGM_FRAMES + 1 - keep;
	if (want <= 0)
		return true;

	for (;;)
	{
		res = S_CodecReadStream(bgmstream, want * frame_bytes,
				bgm_buf.b + (size_t)keep * frame_bytes);
		if (res > 0)
		{
			if (bgmstream->info.width == 4)
				BGM_LowPass(bgm_buf.f + (size_t)keep * bgmstream->info.channels,
						res / frame_bytes, bgmstream->info.channels);
			bgm_have += res / frame_bytes;
			return true;
		}
		if (res < 0)
		{
			Con_Printf("Stream read error (%i), stopping.\n", res);
			break;
		}
		/* EOF */
		bgm_ended = bgm_played;
		if (!bgmloop || (bgm_now.kind == bgm_track && !bgm_now.looping))
			break;
		if (just_rewound)
		{
			Con_Printf("Stream produced no data after rewind, stopping.\n");
			break;
		}
		res = S_CodecRewindStream(bgmstream);
		if (res != 0)
		{
			Con_Printf("Stream seek error (%i), stopping.\n", res);
			break;
		}
		just_rewound = true;
	}
	BGM_Close();
	return false;
}

/* The music's contribution to the output as it stood after the last
 * mix: its gain, the last frame it added, and whether it added any.
 * Where it comes in, goes out or stops short, the step that leaves in
 * the output is handed to S_AddStep, as a voice's is. */
static float    bgm_gain;
static float    bgm_out_l, bgm_out_r;
static qboolean bgm_sounding;

/* The frame at the read position, interpolated. */
static void BGM_Frame (int width, int channels, float *l, float *r)
{
	float t = (float)(int)(bgm_frac >> 8) * (1.0f / 16777216.0f);
	int   k = (int)bgm_pos * channels;
	float a = BGM_Sample(width, k);
	float b = BGM_Sample(width, k + channels);
	*l = *r = a + (b - a) * t;
	if (channels == 2)
	{
		a  = BGM_Sample(width, k + 1);
		b  = BGM_Sample(width, k + 3);
		*r = a + (b - a) * t;
	}
}

/* Whether BGM_Mix has anything to add to the next frame, the step a
 * stream that stopped leaves included. */
qboolean BGM_Active (void)
{
	const float vol = bgmvolume.value;
	return bgm_sounding
		|| (bgmstream && bgmstream->status == STREAM_PLAY
				&& !IS_NAN(vol) && vol > 0.0f);
}

/*
============
BGM_Mix

Adds `frames` stereo frames of the music to out, decoding only what
those frames need and resampling from the decoder's rate as it adds.
level is the mix's level (see S_Finish), which the music's gain moves to
over the frame as the voices' gains do.
============
*/
void BGM_Mix (float *out, int frames, int out_rate, float level)
{
	float    vol, g, dg, l = 0.0f, r = 0.0f;
	uint64_t step;
	uint32_t step_i, step_f;
	int      width = 0, channels = 0, i;
	qboolean plays;

	vol   = bgmvolume.value;
	plays = bgmstream && bgmstream->status == STREAM_PLAY && out_rate > 0
		&& !IS_NAN(vol) && vol > 0.0f;
	if (plays)
	{
		width    = bgmstream->info.width;
		channels = bgmstream->info.channels;
		plays    = bgmstream->info.rate > 0 && channels >= 1 && channels <= 2
			&& (width == 1 || width == 2 || width == 4);
	}
	if (!plays)
	{
		/* Stopped, paused or turned right down since the last frame. */
		if (bgm_sounding)
			S_AddStep(out, frames, bgm_out_l, bgm_out_r);
		bgm_sounding = false;
		return;
	}
	if (vol > 1.0f)
		vol = 1.0f;
	vol *= level;
	if (bgm_buf_stream != bgmstream)
	{
		/* (the one before it was not let end) */
		if (bgm_sounding)
			S_AddStep(out, frames, bgm_out_l, bgm_out_r);
		bgm_sounding   = false;
		bgm_buf_stream = bgmstream;
		bgm_have = 0;
		bgm_pos  = bgm_frac = 0;
		memset(bgm_lp.z, 0, sizeof(bgm_lp.z));
	}
	bgm_out_rate = out_rate;
	step   = (((uint64_t)(uint32_t)bgmstream->info.rate) << 32) / (uint32_t)out_rate;
	step_i = (uint32_t)(step >> 32);
	step_f = (uint32_t)step;
	/* The gain moves to a new volume over the frame. */
	g  = bgm_sounding ? bgm_gain : vol;
	dg = (vol - g) / (float)frames;

	while (frames > 0)
	{
		uint64_t room, fit;
		int      n;

		/* An output sample is made from a frame and the one after. */
		if ((int)bgm_pos + 1 >= bgm_have)
		{
			uint64_t need = (step * (uint64_t)frames >> 32) + 3;
			if (!BGM_Fill(need > BGM_FRAMES ? BGM_FRAMES : (int)need)
					|| (int)bgm_pos + 1 >= bgm_have)
			{
				/* Over, in the middle of the frame. */
				if (bgm_sounding)
					S_AddStep(out, frames, bgm_out_l, bgm_out_r);
				bgm_sounding = false;
				return;
			}
			continue;
		}
		if (!bgm_sounding)
		{
			/* Coming in: the step its first frame makes. */
			BGM_Frame(width, channels, &l, &r);
			S_AddStep(out, frames, -l * g, -r * g);
			bgm_sounding = true;
		}
		room = (((uint64_t)(bgm_have - 1)) << 32)
		     - (((uint64_t)bgm_pos) << 32 | bgm_frac);
		fit  = (room + step - 1) / step;
		n    = fit > (uint64_t)frames ? frames : (int)fit;

		if (width == 4 && channels == 2 && step_i == 1 && !step_f && !bgm_frac)
		{
			/* The decoder's rate is the output's: a plain add. */
			const float *src = &bgm_buf.f[bgm_pos * 2];
			if (dg == 0.0f)
				for (i = 0; i < n * 2; i++)
					out[i] += src[i] * g;
			else
				for (i = 0; i < n; i++, g += dg)
				{
					out[i * 2]     += src[i * 2] * g;
					out[i * 2 + 1] += src[i * 2 + 1] * g;
				}
			bgm_out_l = src[n * 2 - 2] * (dg == 0.0f ? g : g - dg);
			bgm_out_r = src[n * 2 - 1] * (dg == 0.0f ? g : g - dg);
			bgm_pos  += (uint32_t)n;
		}
		else
		{
			/* (a loop for each width and count of channels, with where
			 * it has got to in registers: this is run for every frame
			 * of a track that is not at the output's rate) */
			uint32_t pos = bgm_pos, frac = bgm_frac;
#if defined(BGM_SSE2)
			if (channels == 2 && width != 1)
			{
				/* Two channels, which is what a track nearly always
				 * has: the pair and the pair after it in one register,
				 * and both sides drawn between them at once. */
				const __m128 unit = _mm_set1_ps(1.0f / 32768.0f);
				__m128 v = _mm_setzero_ps();
				float  lr[4];
				for (i = 0; i < n; i++, g += dg)
				{
					const __m128   part = _mm_set1_ps((float)(int)(frac >> 8) * (1.0f / 16777216.0f));
					const uint32_t was  = frac;
					__m128 x, o;
					if (width == 2)
					{
						__m128i w = _mm_loadl_epi64((const __m128i *)&bgm_buf.s[pos * 2]);
						x = _mm_mul_ps(_mm_cvtepi32_ps(_mm_srai_epi32(_mm_unpacklo_epi16(w, w), 16)), unit);
					}
					else
						x = _mm_loadu_ps(&bgm_buf.f[pos * 2]);
					v = _mm_add_ps(x, _mm_mul_ps(_mm_sub_ps(_mm_movehl_ps(x, x), x), part));
					o = _mm_loadl_pi(_mm_setzero_ps(), (const __m64 *)(out + i * 2));
					_mm_storel_pi((__m64 *)(out + i * 2), _mm_add_ps(o, _mm_mul_ps(v, _mm_set1_ps(g))));
					frac += step_f;
					pos  += step_i + (frac < was);
				}
				_mm_storeu_ps(lr, v);
				l = lr[0];
				r = lr[1];
			}
			else
#endif
			if (width == 4 && channels == 2)
			{
				BGM_LERP_LOOP(BGM_GET_F, 2)
			}
			else if (width == 4)
			{
				BGM_LERP_LOOP(BGM_GET_F, 1)
			}
			else if (width == 2 && channels == 2)
			{
				BGM_LERP_LOOP(BGM_GET_S, 2)
			}
			else if (width == 2)
			{
				BGM_LERP_LOOP(BGM_GET_S, 1)
			}
			else if (channels == 2)
			{
				BGM_LERP_LOOP(BGM_GET_B, 2)
			}
			else
			{
				BGM_LERP_LOOP(BGM_GET_B, 1)
			}
			bgm_pos   = pos;
			bgm_frac  = frac;
			bgm_out_l = l * (g - dg);
			bgm_out_r = r * (g - dg);
		}
		out    += n * 2;
		frames -= n;
	}
	bgm_gain = vol;
}

/* A track goes on where it was: what is before that is decoded and dropped,
 * so much a frame that no frame waits for it. */
static void BGM_CatchUp (void)
{
	const int frame_bytes = bgmstream->info.width * bgmstream->info.channels;
	const int rate = bgmstream->info.rate;
	int left, n, res;

	if (rate <= 0 || frame_bytes <= 0)
	{
		bgm_passed = -1.0f;
		return;
	}
	bgm_buf_stream = NULL;		/* (it is the room for that too) */
	for (left = rate / 2; left > 0; left -= n)
	{
		n = (int)((bgm_played - bgm_passed) * (float)rate);
		if (n <= 0)
		{
			bgm_passed = -1.0f;
			return;
		}
		if (n > BGM_FRAMES)
			n = BGM_FRAMES;
		res = S_CodecReadStream(bgmstream, n * frame_bytes, bgm_buf.b);
		if (res <= 0)
		{
			bgm_ended = bgm_passed;
			BGM_Close();
			return;
		}
		bgm_passed += (float)(res / frame_bytes) / (float)rate;
	}
}

void BGM_Update (qboolean heard, float seconds)
{
	const qboolean once = bgm_want.kind == bgm_track && !bgm_want.looping;

	if (heard && bgm_now.serial != bgm_want.serial)
	{
		BGM_Close();
		bgm_now = bgm_want;
		if (bgm_now.kind == bgm_track)
			BGM_OpenTrack((byte)bgm_now.track);
		else if (bgm_now.kind == bgm_file)
			BGM_OpenFile(bgm_now.name);
		/* (not for the frames that run-ahead hides) */
		bgm_passed = once && bgm_played > 0.5f ? 0.0f : -1.0f;
	}
	if (heard && bgmstream && bgm_passed >= 0.0f)
		BGM_CatchUp();
	if (heard && bgmstream && bgmstream->status != STREAM_NONE)
		bgmstream->status = bgm_paused || bgm_passed >= 0.0f ? STREAM_PAUSE : STREAM_PLAY;
	if (once && !bgm_paused && bgm_played < BGM_LONGEST)
		bgm_played += seconds;

	/* NaN compares false with everything: test for it by name, or a
	 * 'bgmvolume nan' from the console is never put right. */
	if (old_volume != bgmvolume.value)
	{
		if (IS_NAN(bgmvolume.value) || bgmvolume.value < 0)
			Cvar_Set ("bgmvolume", "0");
		else if (bgmvolume.value > 1)
			Cvar_Set ("bgmvolume", "1");
		old_volume = bgmvolume.value;
	}
}

/* (forget.h) */
void BGM_Forget(void)
{
   FORGET(bgm_want);
   FORGET(bgm_now);
   FORGET(bgm_paused);
   FORGET(bgm_played);
   FORGET(bgm_ended);
   bgm_passed = -1.0f;
   FORGET(bgm_buf);
   FORGET(bgm_have);
   FORGET(bgm_pos);
   FORGET(bgm_frac);
   FORGET(bgm_lp);
   FORGET(bgm_out_rate);
   FORGET(bgm_gain);
   FORGET(bgm_out_l);
   FORGET(bgm_out_r);
   FORGET(bgm_sounding);
   bgmloop    = false;
   old_volume = -1.0f;
   bgm_buf_stream = NULL;
}
