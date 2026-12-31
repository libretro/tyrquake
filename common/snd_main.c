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
/* snd_main.c -- the sound system
 *
 * Each video frame the platform layer asks for that frame's samples and
 * hands what it gets to the frontend.  There is no output ring and no
 * play cursor.
 *
 * It is run once a frame with nothing of it in the cache, so what it
 * costs is mostly what it touches, and it is laid out for that:
 *
 *  - A sound is resampled once, when it is loaded, to 16 bit samples at
 *    the output rate (snd_mem.c).  A voice is then added to the mix with
 *    a multiply and an add, sixteen samples a step
 *    (common/snd_kernel.h), and its samples are asked for ahead of the
 *    loop that reads them.
 *  - S_Update leaves a list of the voices that have something to add,
 *    and S_Render goes through that and nothing else.  A voice that is
 *    not heard is not visited at all: it is moved on when it next is.
 *    A static sound out of range is passed by on sixteen bytes.
 *  - The mix is a bus of 32 bit integers.  While nothing in it passes
 *    full scale, which is nearly always, it leaves in one pass.
 *
 * Three things keep the output free of clicks:
 *  - a voice's gains move to their new values over the frame instead of
 *    jumping at its start;
 *  - where a voice starts, stops, is cut off or is replaced, the step it
 *    would leave in the output is taken up by an offset that dies away
 *    over a couple of milliseconds;
 *  - the sum is not clamped at full scale: its level follows how loud
 *    things have been, and a limiter that sees a millisecond ahead is
 *    down before a peak arrives (S_Level, S_Finish).
 */

#include <math.h>
#include <string.h>
#include <stdlib.h>

#include "forget.h"
#include "compat/strl.h"
#include "bspfile.h"
#include "client.h"
#include "cmd.h"
#include "common.h"
#include "console.h"
#include "model.h"
#include "quakedef.h"
#include "sound.h"
#include "snd_codec.h"
#include "bgmusic.h"
#include "sys.h"
#include "host.h"
#define SNDK_MIXER
#include "snd_kernel.h"
#include "savestate.h"
#include "snd_room.h"

typedef struct {
    sfx_t *sfx;			/* NULL: free */
    int entnum;			/* to allow overriding a specific sound */
    int entchannel;
    vec3_t origin;
    vec_t dist_mult;		/* distance multiplier (attenuation/clipK) */
    float master_vol;		/* 0-255 */
    float leftvol, rightvol;	/* what the gains are heading for, 0-255;
				 * not rounded to whole steps */

    int pos;			/* next sample of the sound, at the output rate */
    int gain_l, gain_r;		/* gains in effect, 0 to SNDK_UNITY */
    int out_l, out_r;		/* what it last added to the bus */
    unsigned seen;		/* snd_clock when pos was where the voice was:
				 * a voice that is not heard is not visited,
				 * and is moved on when it next is */
    unsigned listed;		/* the S_Update that put it on snd_heard */
    qboolean fresh;		/* started since the last frame was mixed */

    /* Half-Life's (see S_Bend): how much of the sound goes by in a frame of
     * the output, 16.16, or 0 for one that is played as it is and has none
     * of the rest; the part of a sample `pos` is past; how much of it is
     * left out, in a hundred; and where it ends, or 0 */
    int step, frac;
    int squeeze, end;
} channel_t;

/* Channel layout:
 *   0 to NUM_AMBIENTS-1                                  = ambients (water, sky, slime, lava)
 *   NUM_AMBIENTS to NUM_AMBIENTS+MAX_DYNAMIC_CHANNELS-1  = dynamic entity sounds
 *   NUM_AMBIENTS+MAX_DYNAMIC_CHANNELS to total_channels  = static sounds
 */
static channel_t channels[MAX_CHANNELS];
static int total_channels;

/* The voices S_Update found to have something to add, for S_Render to
 * go through in place of every channel there is.  Good for the one
 * S_Render after it, and only while no voice was started since. */
static unsigned short snd_heard[MAX_CHANNELS];
static int      snd_heard_count;
static qboolean snd_heard_valid;
static unsigned snd_update = 1;		/* S_Update calls so far */
/* What S_Update needs of a static sound to pass it by while it is out of
 * range, as most of a level's are at any moment: where it is and the
 * square of how far it carries, and whether it has anything left to
 * fade out.  Kept apart from the channels so that passing them by
 * touches little memory. */
static float    snd_cull[MAX_CHANNELS][4];
static unsigned char snd_live[MAX_CHANNELS];
static unsigned short snd_near[MAX_CHANNELS];	/* S_Update's own: those to go through */
static int      snd_dyn_top = NUM_AMBIENTS;	/* no dynamic voice at or past it */
static unsigned snd_clock;		/* output frames rendered so far */

int snd_speed = 44100;

static qboolean snd_initialized;
static qboolean sound_started;

static vec3_t listener_origin;
static vec3_t listener_forward;
static vec3_t listener_right;
static vec3_t listener_up;
static vec_t sound_nominal_clip_dist = 1000.0;

#ifdef SND_SMALL_HEAP
#define	MAX_SFX 512
#else
#define	MAX_SFX 3072		/* (all that Half-Life has are 2500) */
#endif
#define SFX_CHAINS 256
static short sfx_first[SFX_CHAINS], sfx_next[MAX_SFX];	/* one past each */
static sfx_t *known_sfx;	/* hunk allocated [MAX_SFX] */
static int num_sfx;

static sfx_t *ambient_sfx[NUM_AMBIENTS];
static float ambient_vol_accum[NUM_AMBIENTS];
static uint32_t snd_seed = 0x2545F491u;	/* where in a sound a voice starts */

/* The bus voices are added into: 32 bit, left and right apart, the
 * frames kept back for the limiter to see ahead and then the newest. */
#define SND_LOOK_SECONDS 0.001f
#define SND_LOOK_MAX     128
#define SND_BUS_FRAMES (AUDIO_MAX_FRAMES + SND_LOOK_MAX)
#define SND_BUS_SLACK  32		/* room past each side's end (SNDK_ROUND) */
static int   snd_bus_mem[(SND_BUS_FRAMES + SND_BUS_SLACK) * 2 + 8];
static int  *snd_bus_l, *snd_bus_r;	/* in snd_bus_mem, on 16 byte lines:
					 * the mixer's loops add into them
					 * where they lie */
/* The same frames as floats, for the frames that need levelling or
 * limiting or have music in them (see S_Finish).  What S_Render returns
 * points here. */
static float snd_mix[(AUDIO_MAX_FRAMES + SND_LOOK_MAX + SND_BUS_SLACK) * 2];
static float snd_env[(AUDIO_MAX_FRAMES + SND_LOOK_MAX) / 4 + 2];
static float snd_g0[AUDIO_MAX_FRAMES / 4 + 2];
static float snd_g1[AUDIO_MAX_FRAMES / 4 + 2];
static int   snd_look = 44;		/* frames kept back, a multiple of 4 */
static int   snd_kept_at;		/* where on the bus they are, in frames */
static qboolean snd_kept_float;		/* snd_mix has them too */
static qboolean snd_kept_plain;		/* and they are the bus's, untouched */
static float snd_carry_peak;		/* their largest magnitude, or a bound on it */
static float snd_last_peak;		/* the last frame's, as it was before levelling */

/* A voice that starts or stops in the middle of its wave makes a step.
 * The step is taken up by an offset that dies away: snd_decay holds the
 * curve, SNDK_UNITY at first, and a step of v output units adds
 * v * snd_decay[i] to the bus.  snd_step_* is what frames to come still
 * owe, in bus units. */
#define SND_DECAY_MAX 4096
static short snd_decay[SND_DECAY_MAX + 8];
static int   snd_decay_len[12];		/* samples worth adding, by bits in v */
static int   snd_step_l, snd_step_r;
#define SND_STEP_LIMIT (1 << 29)
/* Where the output stands while frames go by that nobody hears: what the
 * voices were putting out when the last one that was heard ended. */
static int      snd_left_l, snd_left_r;
static qboolean snd_unheard;
/* The same for what the music leaves, in floats */
static float snd_fstep_l, snd_fstep_r;
static float snd_fdecay = 0.99f;
#define SND_STEP_SECONDS 0.0015f	/* time for it to fall to 1/e */
#define SND_STEP_FLOOR   (1.0f / 131072.0f)

static int      snd_dither[SNDK_DITHER];
static float    snd_ditherf[SNDK_DITHER];
static unsigned snd_frame;		/* S_Render calls so far */
#define SND_CEILING_16 32112		/* SND_CEILING in 16 bit output */
static unsigned snd_dither_at = 1;

static float snd_limit;			/* the limiter's gain (see S_Finish) */
static float snd_limit_rise;		/* share of the way back to 1, a frame */
#define SND_LIMIT_SECONDS 0.05f
#define SND_CEILING       0.98f
/* The level under the limiter (see S_Finish): down in a tenth of a second
 * or so, back up over seconds. */
static int   snd_last_frames;
static float snd_last_fall = 1.0f;	/* the share of it left behind so many */
static float snd_level = 1.0f;
#define SND_LEVEL_DOWN_SECONDS 0.15f
#define SND_LEVEL_UP_SECONDS   4.0f

cvar_t bgmvolume = { "bgmvolume", "1", true };
cvar_t sfxvolume = { "volume", "0.7", true };

static cvar_t precache = { "precache", "1" };
static cvar_t ambient_level = { "ambient_level", "0.3" };
static cvar_t ambient_fade = { "ambient_fade", "100" };

static void S_Play(void);
static void S_PlayVol(void);
static void S_StopAllSoundsC(void);

static void
S_BusInit(void)
{
    snd_bus_l = snd_bus_mem + ((16 - ((size_t)snd_bus_mem & 15)) & 15) / sizeof(int);
    snd_bus_r = snd_bus_l + SND_BUS_FRAMES + SND_BUS_SLACK;
}

int
S_ValidSfx(const sfx_t *sfx)
{
    uintptr_t base, p, off;

    if (!sfx || !known_sfx)
	return 0;
    base = (uintptr_t)known_sfx;
    p    = (uintptr_t)sfx;
    if (p < base)
	return 0;
    off = p - base;
    if (off >= (uintptr_t)MAX_SFX * sizeof(sfx_t))
	return 0;
    return (off % sizeof(sfx_t)) == 0;
}

void
S_Startup(void)
{
    if (!snd_initialized)
	return;
    if (snd_speed <= 0)
	snd_speed = 44100;
    snd_fdecay     = (float)exp(-1.0 / (SND_STEP_SECONDS * (double)snd_speed));
    {
	/* The curve, to where it rounds to nothing, and how much of it a
	 * step of so many bits is still half an output unit on */
	double v = (double)SNDK_UNITY, k = exp(-1.0 / (SND_STEP_SECONDS * (double)snd_speed));
	int i, n = 0, bits;
	for (i = 0; i < SND_DECAY_MAX + 8; i++, v *= k) {
	    snd_decay[i] = i < SND_DECAY_MAX ? (short)(v + 0.5) : 0;
	    if (snd_decay[i])
		n = i + 1;
	}
	for (bits = 0; bits < 12; bits++) {
	    int floor_at = (SNDK_UNITY / 2) >> bits, len = 0;
	    for (i = 0; i < n; i++)
		if (snd_decay[i] > floor_at)
		    len = i + 1;
	    snd_decay_len[bits] = len;
	}
    }
    sndk_dither_fill(snd_dither, snd_ditherf);
    snd_kept_at    = 0;
    snd_kept_float = snd_kept_plain = false;
    snd_carry_peak = snd_last_peak = 0.0f;
    S_BusInit();
    memset(snd_bus_mem, 0, sizeof(snd_bus_mem));
    snd_limit_rise = 1.0f - (float)exp(-1.0 / (SND_LIMIT_SECONDS * (double)snd_speed));
    snd_limit      = 1.0f;
    snd_level      = 1.0f;
    snd_look       = ((int)(SND_LOOK_SECONDS * (float)snd_speed) + 3) & ~3;
    if (snd_look < 16)
	snd_look = 16;
    else if (snd_look > SND_LOOK_MAX)
	snd_look = SND_LOOK_MAX;
    sound_started = true;
}

void
S_Init(void)
{
    Con_Printf("\nSound Initialization\n");

    Cmd_AddCommand("play", S_Play);
    Cmd_AddCommand("playvol", S_PlayVol);
    Cmd_AddCommand("stopsound", S_StopAllSoundsC);

    Cvar_RegisterVariable(&sfxvolume);
    Cvar_RegisterVariable(&precache);
    Cvar_RegisterVariable(&bgmvolume);
    Cvar_RegisterVariable(&ambient_level);
    Cvar_RegisterVariable(&ambient_fade);

    snd_initialized = true;
    S_Startup();

    known_sfx = (sfx_t*)Hunk_Alloc(MAX_SFX * sizeof(sfx_t));
    num_sfx = 0;

    if (sound_started)
	Con_Printf("Sound sampling rate: %i\n", snd_speed);

    ambient_sfx[AMBIENT_WATER] = S_PrecacheSound("ambience/water1.wav");
    ambient_sfx[AMBIENT_SKY] = S_PrecacheSound("ambience/wind2.wav");

    S_CodecInit();
    S_StopAllSounds(true);
}

void
S_Shutdown(void)
{
    sound_started = false;
    S_CodecShutdown();
}

static sfx_t *
S_FindName(const char *name)
{
    unsigned sum = 0;
    const char *c;
    int i;
    sfx_t *sfx;

    if (!name || strlen(name) >= MAX_QPATH) {
	Con_Printf("S_FindName: bad name\n");
	return NULL;
    }
    for (c = name; *c; c++)
	sum = sum * 33 + (unsigned char)*c;
    sum = (sum ^ (sum >> 8)) % SFX_CHAINS;
    for (i = sfx_first[sum]; i; i = sfx_next[i - 1])
	if (!strcmp(known_sfx[i - 1].name, name))
	    return &known_sfx[i - 1];
    if (num_sfx == MAX_SFX) {
	Con_Printf("S_FindName: out of sfx_t\n");
	return NULL;
    }
    sfx = &known_sfx[num_sfx];
    strlcpy(sfx->name, name, sizeof(sfx->name));
    sfx_next[num_sfx] = sfx_first[sum];
    sfx_first[sum]    = (short)++num_sfx;
    return sfx;
}

void
S_TouchSound(const char *name)
{
    sfx_t *sfx;

    if (!sound_started)
	return;
    sfx = S_FindName(name);
    if (sfx)
	Cache_Check(&sfx->cache);
}

sfx_t *
S_PrecacheSound(const char *name)
{
    sfx_t *sfx;

    if (!sound_started)
	return NULL;
    sfx = S_FindName(name);
    if (sfx && precache.value)
	S_LoadSound(sfx);
    return sfx;
}

/* ------------------------------------------------------------------ */
/* Voices                                                               */
/* ------------------------------------------------------------------ */

/* A voice goes quiet at once: what it was putting out becomes a step for
 * the offset to take up. */
static void
S_Release(channel_t *ch)
{
    if (ch->sfx) {
	snd_step_l += ch->out_l;
	snd_step_r += ch->out_r;
	if (snd_step_l > SND_STEP_LIMIT) snd_step_l = SND_STEP_LIMIT;
	else if (snd_step_l < -SND_STEP_LIMIT) snd_step_l = -SND_STEP_LIMIT;
	if (snd_step_r > SND_STEP_LIMIT) snd_step_r = SND_STEP_LIMIT;
	else if (snd_step_r < -SND_STEP_LIMIT) snd_step_r = -SND_STEP_LIMIT;
    }
    ch->sfx   = NULL;
    ch->out_l = ch->out_r = 0;
}

/* How much of its sound has gone by since a voice was where `pos` is */
static unsigned
S_Passed(const channel_t *ch)
{
    const unsigned n = snd_clock - ch->seen;

    if (!ch->step)
	return n;
    return (unsigned)((((uint64_t)n * (unsigned)ch->step + (unsigned)ch->frac) >> 16) * 100
		      / (unsigned)(100 - ch->squeeze));
}

static unsigned
S_Length(const channel_t *ch)
{
    return (unsigned)(ch->step && ch->end ? ch->end : ch->sfx->length);
}

#ifndef SND_SMALL_HEAP
/* Where a voice is that got to @pos: around, or at the end */
static int
S_Around(const channel_t *ch, unsigned pos)
{
    const unsigned length = S_Length(ch), from = (unsigned)ch->sfx->loopstart;

    if (pos < length)
	return (int)pos;
    if (ch->sfx->loopstart < 0 || (ch->step && ch->end))
	return (int)length;
    return (int)(from + (pos - from) % (length - from));
}
#endif

/* Seconds of the sound a voice still has to play. */
static float
S_LifeLeft(const channel_t *ch)
{
    const sfx_t *s = ch->sfx;
    unsigned at;
    if (!s || s->state <= 0)
	return 0.0f;
    at = (unsigned)ch->pos + S_Passed(ch);
    if (at >= S_Length(ch))
	return 0.0f;
    return (float)(S_Length(ch) - at) / (float)snd_speed;
}

static channel_t *
SND_PickChannel(int entnum, int entchannel)
{
    int i;
    float life_left = 1e30f;
    channel_t *channel;
    channel_t *first_to_die = NULL;

    /* Check for replacement sound, or find the best one to replace */
    for (i = NUM_AMBIENTS; i < NUM_AMBIENTS + MAX_DYNAMIC_CHANNELS; i++) {
	float life;
	channel = &channels[i];
	/* channel 0 never overrides, and one that is over is nobody's */
	if (entchannel != 0 && channel->sfx && channel->entnum == entnum &&
	    (channel->entchannel == entchannel || entchannel == -1)) {
	    /* always override sound from same entity */
	    first_to_die = channel;
	    break;
	}
	/* don't let monster sounds override player sounds */
	if (channel->entnum == cl.viewentity
	    && entnum != cl.viewentity && channel->sfx)
	    continue;

	life = S_LifeLeft(channel);
	if (life < life_left) {
	    life_left = life;
	    first_to_die = channel;
	}
    }

    if (first_to_die)
	S_Release(first_to_die);
    return first_to_die;
}

static void
SND_Spatialize(channel_t *ch)
{
    vec_t dot;
    vec_t dist;
    vec_t lscale, rscale, scale;
    vec3_t source_vec;

    /* anything coming from the view entity will always be full volume */
    if (ch->entnum == cl.viewentity) {
	ch->leftvol = ch->master_vol;
	ch->rightvol = ch->master_vol;
	return;
    }

    /* calculate stereo seperation and distance attenuation */
    VectorSubtract(ch->origin, listener_origin, source_vec);
    /* Out of range, as most of a level's static sounds are at any
     * moment: known from the squared distance, without the root. */
    if (DotProduct(source_vec, source_vec) * ch->dist_mult * ch->dist_mult >= 1.0f) {
	ch->leftvol = ch->rightvol = 0.0f;
	return;
    }
    dist = VectorNormalize(source_vec) * ch->dist_mult;
    dot = DotProduct(listener_right, source_vec);

    rscale = 1.0 + dot;
    lscale = 1.0 - dot;

    /* add in distance effect */
    /* Under one step of 255 a side is silent, as it was when the
     * volumes were whole numbers; above that they keep their fraction. */
    scale = (1.0 - dist) * rscale;
    ch->rightvol = ch->master_vol * scale;
    if (!(ch->rightvol >= 1.0f))
	ch->rightvol = 0.0f;

    scale = (1.0 - dist) * lscale;
    ch->leftvol = ch->master_vol * scale;
    if (!(ch->leftvol >= 1.0f))
	ch->leftvol = 0.0f;
}

static channel_t *
S_Start(int entnum, int entchannel, sfx_t *sfx, const vec3_t origin,
	float fvol, float attenuation)
{
    channel_t *target_chan, *check;
    int ch_idx;

    if (!sound_started || !sfx || !S_ValidSfx(sfx))
	return NULL;

    /* pick a channel to play on */
    target_chan = SND_PickChannel(entnum, entchannel);
    if (!target_chan)
	return NULL;

    /* spatialize */
    memset(target_chan, 0, sizeof(*target_chan));
    VectorCopy(origin, target_chan->origin);
    target_chan->dist_mult = attenuation / sound_nominal_clip_dist;
    target_chan->master_vol = fvol * 255.0f;
    target_chan->entnum = entnum;
    target_chan->entchannel = entchannel;
    SND_Spatialize(target_chan);

    if (!target_chan->leftvol && !target_chan->rightvol)
	return NULL;		/* not audible at all */

    if (!S_LoadSound(sfx))
	return NULL;		/* couldn't load the sound's data */

    target_chan->sfx   = sfx;
    target_chan->fresh = true;
    target_chan->seen  = snd_clock;
    snd_heard_valid    = false;
    if ((int)(target_chan - channels) >= snd_dyn_top)
	snd_dyn_top = (int)(target_chan - channels) + 1;

    /* if an identical sound has also been started this frame, offset the
     * pos a bit to keep it from just making the first one louder */
    check = &channels[NUM_AMBIENTS];
    for (ch_idx = NUM_AMBIENTS; ch_idx < NUM_AMBIENTS + MAX_DYNAMIC_CHANNELS;
	 ch_idx++, check++) {
	if (check == target_chan)
	    continue;
	if (check->sfx == sfx && check->fresh && !check->pos) {
	    /* (its own sequence: the game's rand() is left alone) */
	    int span = snd_speed / 10;
	    int skip;
	    snd_seed = snd_seed * 1664525u + 1013904223u;
	    skip = span > 0 ? (int)((snd_seed >> 8) % (uint32_t)span) : 0;
	    if (skip >= sfx->length)
		skip = sfx->length - 1;
	    target_chan->pos = skip;
	    break;
	}
    }
    return target_chan;
}

void
S_StartSound(int entnum, int entchannel, sfx_t *sfx, vec3_t origin,
	     float fvol, float attenuation)
{
    S_Start(entnum, entchannel, sfx, origin, fvol, attenuation);
}

void
S_StopSound(int entnum, int entchannel)
{
    int i;

    for (i = NUM_AMBIENTS; i < NUM_AMBIENTS + MAX_DYNAMIC_CHANNELS; i++) {
	/* (one that is over is nobody's, and is not what is to stop) */
	if (channels[i].sfx && channels[i].entnum == entnum
	    && channels[i].entchannel == entchannel) {
	    S_Release(&channels[i]);
	    return;
	}
    }
    /* (Half-Life's that repeat; the others there are nobody's) */
    for (; entnum > 0 && i < total_channels; i++)
	if (channels[i].entnum == entnum && channels[i].entchannel == entchannel)
	    S_Release(&channels[i]);
}

/* A sound goes with what makes it (Hexen II says where to) */
void
S_MoveSound(int entnum, int entchannel, const vec3_t origin)
{
    int i;

    for (i = NUM_AMBIENTS; i < NUM_AMBIENTS + MAX_DYNAMIC_CHANNELS; i++)
	if (channels[i].entnum == entnum && channels[i].entchannel == entchannel)
	    VectorCopy(origin, channels[i].origin);
}

void
S_StopAllSounds(qboolean clear)
{
    int i;

    if (!sound_started)
	return;

    for (i = 0; i < MAX_CHANNELS; i++)
	S_Release(&channels[i]);
    total_channels = MAX_DYNAMIC_CHANNELS + NUM_AMBIENTS;	/* no statics */
    memset(channels, 0, sizeof(channels));
    snd_heard_valid = false;
    snd_dyn_top     = NUM_AMBIENTS;

    /* There is no buffer of old samples to clear: what the voices were
     * putting out dies away through the offset, without a click. */
    (void)clear;
}

static void
S_StopAllSoundsC(void)
{
    S_StopAllSounds(true);
}

/* What S_Update passes a static sound by with (see snd_cull). */
static void
S_CullEntry(int i)
{
    const channel_t *ch = &channels[i];
    float *c = snd_cull[i];

    VectorCopy(ch->origin, c);
    /* (what he has with him is as loud as it is wherever it says it is) */
    c[3] = ch->dist_mult > 0.0f && (!ch->entnum || ch->entnum != cl.viewentity) ? 1.0f / (ch->dist_mult * ch->dist_mult) : 3.0e38f;
    snd_live[i] = 1;
}

static void S_CullEntry(int i);

static int
S_Step(int pitch)
{
    pitch = pitch < 1 ? 1 : pitch > 255 ? 255 : pitch;
    return pitch * 65536 / 100;
}

void
S_StartVoice(const s_voice_t *v)
{
    channel_t *ch = NULL;
    sfx_t *sfx = v->sfx;
    int i;

    if (!sound_started || !sfx || !S_ValidSfx(sfx) || !S_LoadSound(sfx))
	return;
    if (v->entchannel != 0)
	S_StopSound(v->entnum, v->entchannel);
    if (sfx->loopstart >= 0) {
	for (i = NUM_AMBIENTS + MAX_DYNAMIC_CHANNELS; i < total_channels; i++)
	    if (!channels[i].sfx)
		break;
	if (i < MAX_CHANNELS) {
	    ch = &channels[i];
	    if (i == total_channels)
		total_channels++;
	    memset(ch, 0, sizeof(*ch));
	    ch->sfx        = sfx;
	    ch->entnum     = v->entnum;
	    ch->entchannel = v->entchannel;
	    VectorCopy(v->origin, ch->origin);
	    ch->master_vol = v->volume * 255.0f;
	    ch->dist_mult  = v->attenuation / sound_nominal_clip_dist;
	    ch->fresh      = true;
	    ch->seen       = snd_clock;
	    snd_heard_valid = false;
	    S_CullEntry(i);
	    SND_Spatialize(ch);
	}
    }
    if (!ch)
	ch = S_Start(v->entnum, v->entchannel, sfx, v->origin, v->volume, v->attenuation);
    if (!ch)
	return;
#ifndef SND_SMALL_HEAP
    if (v->pitch != 100 || v->squeeze > 0 || (v->end > 0 && v->end < 100)) {
	ch->step    = S_Step(v->pitch);
	ch->squeeze = v->squeeze < 0 ? 0 : v->squeeze > 90 ? 90 : v->squeeze;
	if (v->end > 0 && v->end < 100)
	    ch->end = (int)((int64_t)sfx->length * v->end / 100) + 1;
    }
    if (v->start > 0 && v->start < 100)
	ch->pos = (int)((int64_t)sfx->length * v->start / 100);
#endif
}

qboolean
S_ChangeVoice(int entnum, int entchannel, const sfx_t *sfx, float volume, int pitch)
{
    qboolean found = false;
    int i;

    for (i = NUM_AMBIENTS; sound_started && i < total_channels; i++) {
	channel_t *ch = &channels[i];

	if (!ch->sfx || ch->sfx != sfx || ch->entnum != entnum || ch->entchannel != entchannel)
	    continue;
	found = true;
	if (volume >= 0.0f)
	    ch->master_vol = volume * 255.0f;
#ifndef SND_SMALL_HEAP
	if (pitch > 0 && (pitch != 100 || ch->step)) {
	    /* (what went by did at the pitch it had) */
	    ch->pos   = S_Around(ch, (unsigned)ch->pos + S_Passed(ch));
	    ch->seen  = snd_clock;
	    ch->step  = S_Step(pitch);
	}
#endif
    }
    return found;
}

void
S_FollowSounds(qboolean (*where)(int entnum, vec3_t origin))
{
    int i;

    for (i = NUM_AMBIENTS; sound_started && i < total_channels; i++) {
	channel_t *ch = &channels[i];
	vec3_t at;

	if (i == snd_dyn_top && i < NUM_AMBIENTS + MAX_DYNAMIC_CHANNELS) {
	    i = NUM_AMBIENTS + MAX_DYNAMIC_CHANNELS - 1;
	    continue;
	}
	if (!ch->sfx || ch->entnum <= 0 || !where(ch->entnum, at)
	    || VectorCompare(at, ch->origin))
	    continue;
	VectorCopy(at, ch->origin);
	if (i >= NUM_AMBIENTS + MAX_DYNAMIC_CHANNELS)
	    S_CullEntry(i);
    }
}

void
S_StaticSound(sfx_t *sfx, vec3_t origin, float vol, float attenuation)
{
    channel_t *ss;

    if (!sfx || !S_ValidSfx(sfx))
	return;

    if (total_channels == MAX_CHANNELS) {
	Con_Printf("total_channels == MAX_CHANNELS\n");
	return;
    }

    if (!S_LoadSound(sfx))
	return;

    if (sfx->loopstart == -1) {
	Con_Printf("Sound %s not looped\n", sfx->name);
	return;
    }

    ss = &channels[total_channels];
    total_channels++;

    memset(ss, 0, sizeof(*ss));
    ss->sfx = sfx;
    VectorCopy(origin, ss->origin);
    ss->master_vol = vol;
    ss->dist_mult = (attenuation / 64) / sound_nominal_clip_dist;
    ss->fresh = true;
    ss->seen  = snd_clock;
    snd_heard_valid = false;
    S_CullEntry((int)(ss - channels));

    SND_Spatialize(ss);
}

static void
S_UpdateAmbientSounds(void)
{
    mleaf_t *leaf;
    int ambient_channel;

    if (!cl.worldmodel)
	return;

    leaf = Mod_PointInLeaf(cl.worldmodel, listener_origin);
    if (!leaf || !ambient_level.value)
    {
	for (ambient_channel = 0; ambient_channel < NUM_AMBIENTS;
	     ambient_channel++) {
	    S_Release(&channels[ambient_channel]);
	    ambient_vol_accum[ambient_channel] = 0.0f;
	}
	return;
    }

    for (ambient_channel = 0; ambient_channel < NUM_AMBIENTS;
	 ambient_channel++)
    {
	float target;
	float accum;
	channel_t *chan = &channels[ambient_channel];

	if (chan->sfx != ambient_sfx[ambient_channel]) {
	    S_Release(chan);
	    memset(chan, 0, sizeof(*chan));
	    chan->sfx   = ambient_sfx[ambient_channel];
	    chan->fresh = true;
	    chan->seen  = snd_clock;
	}

	target = ambient_level.value * leaf->ambient_sound_level[ambient_channel];
	if (target < 8)
	    target = 0;

	/* don't adjust volume too fast */
	accum = ambient_vol_accum[ambient_channel];
	if (accum < target) {
	    accum += host_frametime * ambient_fade.value;
	    if (accum > target)
		accum = target;
	} else if (accum > target) {
	    accum -= host_frametime * ambient_fade.value;
	    if (accum < target)
		accum = target;
	}
	if (IS_NAN(accum) || accum < 0.0f)
	    accum = 0.0f;
	else if (accum > 255.0f)
	    accum = 255.0f;
	ambient_vol_accum[ambient_channel] = accum;

	chan->master_vol = accum < 1.0f ? 0.0f : accum;
	chan->leftvol    = chan->master_vol;
	chan->rightvol   = chan->master_vol;
    }
}

static void
S_Heard(channel_t *ch)
{
    if (ch->listed != snd_update) {
	ch->listed = snd_update;
	snd_heard[snd_heard_count++] = (unsigned short)(ch - channels);
    }
}

/* A state has been loaded: the player listens from where the last view was,
 * and what is too far from there does not begin */
void
S_Listen(const vec3_t origin, const vec3_t right)
{
    VectorCopy(origin, listener_origin);
    VectorCopy(right, listener_right);
}

/*
============
S_Update

Places the listener and works out what every voice's gains should be.
============
*/
void
S_Update(vec3_t origin, vec3_t forward, vec3_t right, vec3_t up)
{
    int i, j, k, dyn_end, reach;
    channel_t *ch;
    channel_t *combine;

    if (!sound_started)
	return;

    VectorCopy(origin, listener_origin);
    VectorCopy(forward, listener_forward);
    VectorCopy(right, listener_right);
    VectorCopy(up, listener_up);

    /* update general area ambient sound sources */
    S_UpdateAmbientSounds();

    snd_update++;
    snd_heard_count = 0;
    for (i = 0, ch = channels; i < NUM_AMBIENTS; i++, ch++)
	if (ch->sfx && (ch->leftvol != 0.0f || (ch->gain_l | ch->gain_r)))
	    S_Heard(ch);

    /* update spatialization for dynamic sounds, as far as there are any */
    dyn_end = NUM_AMBIENTS;
    ch  = channels + NUM_AMBIENTS;
    for (i = NUM_AMBIENTS; i < snd_dyn_top; i++, ch++) {
	const sfx_t *s = ch->sfx;
	if (!s)
	    continue;
	dyn_end = i + 1;
	SND_Spatialize(ch);
	if (ch->leftvol != 0.0f || ch->rightvol != 0.0f || (ch->gain_l | ch->gain_r))
	    S_Heard(ch);
	else if (s < known_sfx || s >= known_sfx + MAX_SFX
		 || (s->loopstart < 0 && (unsigned)ch->pos
		     + S_Passed(ch) >= S_Length(ch)))
	    /* Not heard, and not visited by S_Render: one that plays
	     * once is over when it would have been. */
	    ch->sfx = NULL;
    }
    snd_dyn_top = dyn_end;

    /* and for static sounds.  Most of a level's are out of range at any
     * moment, and which are is not to be guessed: they are told apart
     * first, with no branch taken on it, and only those in range (or
     * with something left to fade out) are gone through. */
    reach = 0;
    if (cl.viewentity) {
	const float lx = listener_origin[0], ly = listener_origin[1], lz = listener_origin[2];
	for (i = MAX_DYNAMIC_CHANNELS + NUM_AMBIENTS; i < total_channels; i++) {
	    const float *c = snd_cull[i];
	    const float dx = c[0] - lx, dy = c[1] - ly, dz = c[2] - lz;
	    snd_near[reach] = (unsigned short)i;
	    reach += (dx * dx + dy * dy + dz * dz < c[3]) | snd_live[i];
	}
    } else {
	/* (no view entity yet: SND_Spatialize has every one at full
	 * volume, so every one is gone through) */
	for (i = MAX_DYNAMIC_CHANNELS + NUM_AMBIENTS; i < total_channels; i++) {
	    snd_near[reach++] = (unsigned short)i;
	    snd_live[i]      = 1;
	}
    }
    combine = NULL;
    for (k = 0; k < reach; k++) {
	i  = snd_near[k];
	ch = channels + i;
	if (cl.viewentity) {
	    const float *c = snd_cull[i];
	    const float dx = c[0] - listener_origin[0];
	    const float dy = c[1] - listener_origin[1];
	    const float dz = c[2] - listener_origin[2];
	    if (dx * dx + dy * dy + dz * dz >= c[3]) {
		/* Out of range, and was heard a moment ago */
		ch->leftvol = ch->rightvol = 0.0f;
		if (ch->gain_l | ch->gain_r)
		    S_Heard(ch);
		else
		    snd_live[i] = 0;
		continue;
	    }
	    snd_live[i] = 1;
	}
	if (!ch->sfx)
	    continue;
	SND_Spatialize(ch);
	if (!ch->leftvol && !ch->rightvol) {
	    if (ch->gain_l | ch->gain_r)
		S_Heard(ch);
	    continue;
	}

	/* try to combine static sounds with a previous channel of the
	 * same sound effect so we don't mix five torches every frame */
	/* see if it can just use the last one */
	if (!combine || combine->sfx != ch->sfx || combine->step != ch->step) {
	    /* search for one (the search ends on this one itself) */
	    combine = channels + MAX_DYNAMIC_CHANNELS + NUM_AMBIENTS;
	    for (j = MAX_DYNAMIC_CHANNELS + NUM_AMBIENTS; j < i;
		 j++, combine++)
		if (combine->sfx == ch->sfx && combine->step == ch->step)
		    break;
	}
	if (combine != ch) {
	    combine->leftvol += ch->leftvol;
	    combine->rightvol += ch->rightvol;
	    ch->leftvol = ch->rightvol = 0;
	    /* (the one it is added to may be out of range itself: it is
	     * gone through next frame all the same, to be started from
	     * nothing again) */
	    snd_live[combine - channels] = 1;
	    S_Heard(combine);
	    if (!(ch->gain_l | ch->gain_r))
		continue;
	}
	S_Heard(ch);
    }
    snd_heard_valid = true;
}

/* ------------------------------------------------------------------ */
/* Mixing                                                               */
/* ------------------------------------------------------------------ */

/* A step of (l, r) at out[0], dying away over n frames, in the float
 * mix: the music's.  What is left of it after them is kept for the next
 * frame. */
void
S_AddStep(float *out, int n, float l, float r)
{
    const float k = snd_fdecay;
    int i;

    for (i = 0; i < n; i++) {
	if (l < SND_STEP_FLOOR && l > -SND_STEP_FLOOR
	    && r < SND_STEP_FLOOR && r > -SND_STEP_FLOOR)
	    return;
	out[i * 2]     += l;
	out[i * 2 + 1] += r;
	l *= k;
	r *= k;
    }
    snd_fstep_l += l;
    snd_fstep_r += r;
}

static void
S_OweStep(int l, int r)
{
    snd_step_l += l;
    snd_step_r += r;
    if (snd_step_l > SND_STEP_LIMIT) snd_step_l = SND_STEP_LIMIT;
    else if (snd_step_l < -SND_STEP_LIMIT) snd_step_l = -SND_STEP_LIMIT;
    if (snd_step_r > SND_STEP_LIMIT) snd_step_r = SND_STEP_LIMIT;
    else if (snd_step_r < -SND_STEP_LIMIT) snd_step_r = -SND_STEP_LIMIT;
}

/* A step of (sl, sr), in bus units, at l[0] and r[0], dying away over
 * the n frames there are.  Returns its size, for the bound. */
static int
S_BusStep(int *l, int *r, int n, int sl, int sr)
{
    int vl = sl / SNDK_UNITY, vr = sr / SNDK_UNITY, m, bits = 0, len;

    if (vl > 32767) vl = 32767; else if (vl < -32767) vl = -32767;
    if (vr > 32767) vr = 32767; else if (vr < -32767) vr = -32767;
    m = vl < 0 ? -vl : vl;
    if ((vr < 0 ? -vr : vr) > m)
	m = vr < 0 ? -vr : vr;
    if (!m)
	return 0;
    while (bits < 11 && (m >> bits))
	bits++;
    len = snd_decay_len[bits];
    if (len > n) {
	S_OweStep(vl * snd_decay[n], vr * snd_decay[n]);
	len = n;
    }
    sndk_mac(snd_decay, len, l, r, vl, vr);
    return m * SNDK_UNITY;
}

#ifdef SND_SMALL_HEAP
/* A voice's samples for the frame, made from its file's (which is what
 * `pcm` is here) where the others have them made already. */
static short snd_win[SND_BUS_FRAMES + SND_BUS_SLACK + SND_CACHE_PAD];

static const short *
S_Window(const sfx_t *s, const short *pcm, int at, int n)
{
    sndk_window((const unsigned char *)pcm, s->width, s->count, s->after,
		s->step, s->both, s->length, at, snd_win, n + SND_CACHE_PAD);
    return snd_win;
}

static int
S_Sample(const sfx_t *s, const short *pcm, int at)
{
    short v;
    sndk_window((const unsigned char *)pcm, s->width, s->count, s->after,
		s->step, s->both, s->length, at, &v, 1);
    return v;
}
#else
#define S_Window(s, pcm, at, n) ((pcm) + (at))
#define S_Sample(s, pcm, at)    ((pcm)[at])
#endif

/* Mixes `frames` frames of a voice into the bus, its gains going from
 * where they are to (gl, gr).  False when its sound ended on the way. */
static qboolean
S_MixChannel(channel_t *ch, const sfx_t *s, const short *pcm, int *l, int *r,
	     int frames, int gl, int gr, float *bound)
{
    int al, ar, dl = 0, dr = 0, v, loudest;
    qboolean ramp;

    if (ch->fresh) {
	/* No ramp up from nothing: an attack stays an attack.  The step
	 * its first sample makes is taken up instead. */
	ch->gain_l = gl;
	ch->gain_r = gr;
	ch->fresh  = false;
	v = S_Sample(s, pcm, ch->pos);
	if (v)
	    *bound += (float)S_BusStep(l, r, frames, -v * gl, -v * gr);
    }
    ramp = ch->gain_l != gl || ch->gain_r != gr;
    al   = ch->gain_l << 16;
    ar   = ch->gain_r << 16;
    loudest  = gl > gr ? gl : gr;
    if (ramp) {
	/* (in as many steps as the frame has runs of SNDK_RAMP samples;
	 * the first run is at the gain it had) */
	const int steps = (frames + SNDK_RAMP - 1) / SNDK_RAMP;
	dl = (gl - ch->gain_l) * 65536 / steps;
	dr = (gr - ch->gain_r) * 65536 / steps;
	if (ch->gain_l > loudest) loudest = ch->gain_l;
	if (ch->gain_r > loudest) loudest = ch->gain_r;
    }
    *bound += (float)(s->peak * loudest);

    while (frames > 0) {
	int n = s->length - ch->pos, m;
	if (n > frames)
	    n = frames;
	/* (to the frame's end the loop runs in whole steps, past the end
	 * if need be: the bus has the room, a sound's samples have it
	 * too, and what is added there is never read) */
	m = n == frames ? SNDK_ROUND(n) : n;
	if (ramp) {
	    sndk_mac_ramp(S_Window(s, pcm, ch->pos, m), m, l, r, al, ar, dl, dr);
	    al += dl * (n / SNDK_RAMP);
	    ar += dr * (n / SNDK_RAMP);
	} else
	    sndk_mac(S_Window(s, pcm, ch->pos, m), m, l, r, gl, gr);
	ch->pos += n;
	l       += n;
	r       += n;
	frames  -= n;
	if (ch->pos >= s->length) {
	    if (s->loopstart < 0) {
		/* Over: the value it stopped on dies away from here. */
		v = S_Sample(s, pcm, s->length - 1);
		if (ramp)
		    S_BusStep(l, r, frames, v * (al >> 16), v * (ar >> 16));
		else
		    S_BusStep(l, r, frames, v * gl, v * gr);
		ch->out_l = ch->out_r = 0;
		return false;
	    }
	    ch->pos = s->loopstart;
	    if (!frames) {
		v = S_Sample(s, pcm, s->length - 1);
		goto done;
	    }
	}
    }
    v = S_Sample(s, pcm, ch->pos - 1);
done:
    ch->gain_l = gl;
    ch->gain_r = gr;
    ch->out_l  = v * gl;
    ch->out_r  = v * gr;
    return true;
}

/* The first `frames` of the bus as 16 bit output.  Returns the largest
 * magnitude among them.  (Run to a whole step: see AUDIO_OUT_SLACK.) */
static int
S_BusOut16(short *out, int frames)
{
    const int *l = snd_bus_l, *r = snd_bus_r;
    int peak = 0;
    while (frames > 0) {
	const int n = frames > 128 ? 128 : frames;
	int p;
	snd_dither_at = snd_dither_at * 1664525u + 1013904223u;
	p = sndk_out16(l, r, SNDK_ROUND(n), out, snd_dither + ((snd_dither_at >> 16) & 104));
	if (p > peak)
	    peak = p;
	l      += n;
	r      += n;
	out    += n * 2;
	frames -= n;
    }
    return peak;
}

/* The same under the limiter's gain on its way back up, from g by dg a
 * frame.  Returns the largest magnitude before the gain, of full scale. */
static float
S_BusOut16Gain(short *out, int frames, float g, float dg)
{
    const int *l = snd_bus_l, *r = snd_bus_r;
    float peak = 0.0f;
    while (frames > 0) {
	const int n = frames > 128 ? 128 : frames;
	float p;
	snd_dither_at = snd_dither_at * 1664525u + 1013904223u;
	p = sndk_out16_gain(l, r, SNDK_ROUND(n), out,
			    snd_ditherf + ((snd_dither_at >> 16) & 232),
			    g * 32768.0f, dg * (4.0f * 32768.0f));
	if (p > peak)
	    peak = p;
	g      += dg * (float)n;
	l      += n;
	r      += n;
	out    += n * 2;
	frames -= n;
    }
    return peak;
}

static void
S_FloatOut16(const float *in, short *out, int n)
{
    while (n > 0) {
	const int c = n > 256 ? 256 : n;
	snd_dither_at = snd_dither_at * 1664525u + 1013904223u;
	sndk_f_to_s16(in, out, SNDK_ROUND(c), snd_ditherf + ((snd_dither_at >> 16) & 232));
	in  += c;
	out += c;
	n   -= c;
    }
}

/* A battle's worth of effects adds up to several times full scale, and
 * stays there.  A limiter alone would be pulling the gain down and
 * letting it back up around every shot, and everything quieter would be
 * heard to pump with it.  So the mix is first brought to a level that
 * follows how loud things have been lately, slowly enough that it is
 * heard as a steady level and not as a movement, and the limiter is left
 * the peaks that still stand out of that.
 *
 * The level costs nothing: it is part of every voice's gain, and of the
 * music's, which move to a new one over a frame as they move to any
 * other.  This is where it is set, for the frame about to be mixed, from
 * how loud the last one was. */
static float
S_Level(int frames)
{
    const float l0 = snd_level, last = snd_last_peak;
    float l1 = l0, x;

    if (last * l0 > SND_CEILING) {
	x  = (float)frames / (SND_LEVEL_DOWN_SECONDS * (float)snd_speed);
	l1 = l0 + (SND_CEILING / last - l0) * (x / (1.0f + x));
    } else if (l0 < 1.0f) {
	x  = (float)frames / (SND_LEVEL_UP_SECONDS * (float)snd_speed);
	l1 = l0 + (1.0f - l0) * (x / (1.0f + x));
	if (l1 > 0.9999f)
	    l1 = 1.0f;
    }
    if (!(l1 > 0.001f))		/* (a NaN too) */
	l1 = 0.001f;
    snd_level = l1;
    return l1;
}

/* The bus holds snd_look frames kept back from the last call and then
 * the `frames` just mixed.  The first `frames` of that go out; the last
 * snd_look stay for the next call.
 *
 * Nearly always they go out as they are: the bus shifted down to 16
 * bits, or scaled to floats, and that is all.  The pass that does it
 * says how large the largest of them was, and while that is under the
 * ceiling there was nothing more to do.
 *
 * When it is not, or there is music to add, the frame is worked on as
 * floats.  The
 * limiter's gain drops ahead of a sample that would pass the ceiling and
 * comes back over SND_LIMIT_SECONDS.  It knows of a peak snd_look frames
 * before it has to put it out, and has its gain down by the time the
 * peak comes: nothing is flattened on the way there.  Left and right
 * share the gain.  Worked in blocks of four frames. */
static void
S_Finish(short *out16, int frames, float bound, qboolean music, float level)
{
    const float inv  = 1.0f / SNDK_BUS_FULL;
    const int   look = snd_look;
    float *buf = snd_mix, *o = snd_mix + look * 2;
    float pk, peak, carried = snd_carry_peak, g = snd_limit;
    const qboolean fstep = snd_fstep_l != 0.0f || snd_fstep_r != 0.0f;

    if (!music && !fstep && carried <= SND_CEILING
	&& (!snd_kept_float || snd_kept_plain)) {
	float g1 = g, dg = 0.0f;
	snd_kept_float = false;
	if (g < 1.0f) {
	    /* The limiter is on its way back from a peak.  With no new
	     * one in sight that is a gain that only rises, taken here
	     * in a straight line across the frame (which stays under
	     * the curve it would follow block by block). */
	    if (frames != snd_last_frames) {
		snd_last_frames = frames;
		snd_last_fall   = (float)exp(-(double)frames
				/ (SND_LIMIT_SECONDS * (double)snd_speed));
	    }
	    g1 = 1.0f - (1.0f - g) * snd_last_fall;
	    if (g1 > 0.9999f)
		g1 = 1.0f;
	    dg = (g1 - g) / (float)frames;
	}
	if (bound == 0.0f && carried == 0.0f) {
	    /* Silence stays silence: no dither on a buffer of zeros. */
	    if (out16)
		memset(out16, 0, (size_t)frames * 2 * sizeof(short));
	    else
		memset(buf, 0, (size_t)frames * 2 * sizeof(float));
	    snd_carry_peak = snd_last_peak = 0.0f;
	    snd_limit      = g1;
	    return;
	}
	if (out16)
	    pk = g == 1.0f ? (float)S_BusOut16(out16, frames) * (1.0f / 32768.0f)
			   : S_BusOut16Gain(out16, frames, g, dg);
	else if (g == 1.0f)
	    pk = sndk_outf(snd_bus_l, snd_bus_r, SNDK_ROUND(frames), buf, inv);
	else
	    pk = sndk_outf_gain(snd_bus_l, snd_bus_r, SNDK_ROUND(frames), buf, g, dg * 4.0f);
	if (pk <= SND_CEILING) {
	    /* The frames that stay for the next call have to be under
	     * the ceiling too: the way down to a peak among them would
	     * have had to start in the ones that just went out.  (They
	     * are made into floats where the next call would look for
	     * them, which is as cheap a way as any to measure them.) */
	    const float tail = sndk_outf(snd_bus_l + frames, snd_bus_r + frames,
					 look, buf + frames * 2, inv);
	    if (tail <= SND_CEILING) {
		snd_kept_float = snd_kept_plain = true;
		snd_carry_peak = tail;
		snd_last_peak  = (tail > pk ? tail : pk) / level;
		snd_limit      = g1;
		return;
	    }
	}
	/* Too loud after all: the frame is done again, the long way. */
    }

    if (!snd_kept_float)
	sndk_outf(snd_bus_l, snd_bus_r, look, buf, inv);
    pk = sndk_outf(snd_bus_l + look, snd_bus_r + look, frames, o, inv);
    if (music || fstep) {
	if (fstep) {
	    float fl = snd_fstep_l, fr = snd_fstep_r;
	    snd_fstep_l = snd_fstep_r = 0.0f;
	    if (IS_NAN(fl) || IS_NAN(fr) || fl > 4.0f || fl < -4.0f || fr > 4.0f || fr < -4.0f)
		fl = fr = 0.0f;
	    S_AddStep(o, frames, fl, fr);
	}
	if (music)
	    BGM_Mix(o, frames, snd_speed, level);
	pk = sndk_peak(o, frames * 2);
	if (!(pk < 1e6f)) {	/* (a NaN or an infinity got in) */
	    memset(o, 0, (size_t)frames * 2 * sizeof(float));
	    pk = 0.0f;
	}
    }
    snd_last_peak  = pk / level;
    snd_kept_float = true;
    snd_kept_plain = !music && !fstep;
    snd_carry_peak = sndk_peak(buf + frames * 2, look * 2);
    peak = carried > pk ? carried : pk;

    if (peak > SND_CEILING || g < 1.0f) {
	const float rise  = snd_limit_rise;
	const float rise4 = 1.0f - (1.0f - rise) * (1.0f - rise)
				 * (1.0f - rise) * (1.0f - rise);
	const int total  = frames + look;
	const int blocks = (total + 3) / 4;
	const int out_b  = (frames + 3) / 4;
	int b;
	if (peak > SND_CEILING) {
	    /* The lowest gain each block may have: what its own peak
	     * allows, and no more than a step above the block after it,
	     * so that the way down to a peak is a ramp snd_look long. */
	    const float step = 4.0f / (float)look;
	    float e = 1.0f;
	    sndk_block_peaks(buf, total / 4, snd_env);
	    if (total / 4 < blocks)
		snd_env[blocks - 1] = sndk_peak(buf + (total / 4) * 8, (total & 3) * 2);
	    for (b = blocks - 1; b >= 0; b--) {
		const float a = snd_env[b];
		e += step;
		if (e > 1.0f)
		    e = 1.0f;
		if (a * e > SND_CEILING)
		    e = SND_CEILING / a;
		snd_env[b] = e;
	    }
	    if (g > snd_env[0])
		g = snd_env[0];
	}
	/* g is the gain a block starts with.  On the way down the gain
	 * slides to the next block's across the block, sample by sample,
	 * so that it never jumps (it only gets lower on the way, so the
	 * block stays under the ceiling); on the way back up the steps
	 * are a few parts in ten thousand and it is held. */
	for (b = 0; b < out_b; b++) {
	    float next = g + (1.0f - g) * rise4;
	    if (peak > SND_CEILING && b + 1 < blocks && next > snd_env[b + 1])
		next = snd_env[b + 1];
	    snd_g0[b] = g;
	    snd_g1[b] = next < g ? next : g;
	    g = next;
	}
	sndk_gain_blocks(buf, frames / 4, snd_g0, snd_g1);
	if (frames & 3) {
	    b = frames / 4;
	    sndk_ramp(buf + b * 8, frames & 3, snd_g0[b],
		      (snd_g1[b] - snd_g0[b]) / (float)(frames & 3));
	}
	if (g > 0.9999f)
	    g = 1.0f;
	snd_limit = g;
    }
    if (out16) {
	if (peak == 0.0f)
	    memset(out16, 0, (size_t)frames * 2 * sizeof(short));
	else
	    S_FloatOut16(buf, out16, frames * 2);
    }
}

#ifndef SND_SMALL_HEAP
/* The next frames of a voice that is not played as it is: faster or slower,
 * between samples in a straight line, and without a part of every twentieth
 * of a second when it is squeezed, one end of which goes over into the other.
 * Returns how many there are before it ends. */
#define SND_BEND_FADE 128
static short snd_bent[AUDIO_MAX_FRAMES + SND_BUS_SLACK];

static int
S_Bend(channel_t *ch, const sfx_t *s, const short *pcm, int frames)
{
    const unsigned step = (unsigned)ch->step;
    const int length = (int)S_Length(ch);
    const int from = s->loopstart >= 0 && !ch->end ? s->loopstart : -1;
    const int block = snd_speed / 20, skip = block * ch->squeeze / 100;
    int pos = ch->pos, i;
    unsigned frac = (unsigned)ch->frac;

    for (i = 0; i < frames; i++) {
	int v, after;

	if (pos >= length) {
	    if (from < 0)
		break;
	    pos = from + (pos - from) % (length - from);
	}
	after = pos + 1 < length ? pcm[pos + 1] : from >= 0 ? pcm[from] : pcm[pos];
	v = pcm[pos] + (((after - pcm[pos]) * (int)(frac >> 2)) >> 14);
	if (skip) {
	    const int left = block - skip - pos % block;

	    if (left <= 0) {
		pos += block - pos % block;
		i--;
		continue;
	    }
	    if (left < SND_BEND_FADE)
		v += ((pos + skip < length ? pcm[pos + skip] : 0) - v)
		    * (SND_BEND_FADE - left) / SND_BEND_FADE;
	}
	snd_bent[i] = (short)v;
	frac += step;
	pos  += (int)(frac >> 16);
	frac &= 0xffff;
    }
    memset(snd_bent + i, 0, (size_t)(frames + SND_BUS_SLACK - i) * sizeof(short));
    ch->pos  = S_Around(ch, (unsigned)pos);
    ch->frac = (int)frac;
    return i;
}

#endif

/* One voice's part of a frame. */
static void
S_Voice(channel_t *ch, int idx, int *bl, int *br, int frames, float vol,
	float *bound)
{
    sfx_t *s = ch->sfx;
    const short *pcm;
    unsigned behind;
    int gl, gr;
#ifndef SND_SMALL_HEAP
    sfx_t bent;
    int go_on = 0;
#endif

    if (!s)
	return;
    /* Defensive: a sfx pointer that does not point into known_sfx[] was
     * corrupted by a stomp elsewhere. */
    if (s < known_sfx || s >= known_sfx + MAX_SFX || s->state <= 0
	|| ch->pos < 0) {
	ch->sfx = NULL;
	return;
    }
    /* SND_Spatialize can ask for up to twice master_vol, and combined
     * static sounds for more: one voice is capped at full volume. */
    gl = (int)((ch->leftvol  > 255.0f ? 255.0f : ch->leftvol)  * vol + 0.5f);
    gr = (int)((ch->rightvol > 255.0f ? 255.0f : ch->rightvol) * vol + 0.5f);

    /* (the bus has room for thirty-two voices at full scale and full
     * gain at once; one that could take it past that is not added) */
    if (!(gl | gr | ch->gain_l | ch->gain_r) || *bound > 2.0e9f) {
	/* Not heard.  It plays on all the same (see `seen`), and one
	 * that plays once is over when it would have been. */
	ch->fresh  = false;
	ch->out_l  = ch->out_r = 0;
	ch->gain_l = ch->gain_r = 0;
	if (s->loopstart < 0 && (unsigned)ch->pos + S_Passed(ch)
				+ (unsigned)frames >= S_Length(ch))
	    ch->sfx = NULL;
	return;
    }
    /* Where it has got to while it was not heard */
    behind = S_Passed(ch);
    if (behind || (!ch->step && ch->pos >= s->length)) {
	uint64_t at = (uint64_t)(unsigned)ch->pos + behind;
	if (at >= (unsigned)s->length) {
	    if (s->loopstart < 0) {
		ch->sfx = NULL;
		return;
	    }
	    at = (unsigned)s->loopstart
	       + (at - (unsigned)s->loopstart) % (unsigned)(s->length - s->loopstart);
	}
	ch->pos = (int)at;
    }
    ch->seen = snd_clock + (unsigned)frames;

    /* Its samples.  The cache is told that they are in use now and
     * then, not for every frame of every voice. */
    pcm = (const short *)s->cache.data;
    if (!pcm || ch->fresh || !((snd_frame + (unsigned)idx) & 31))
	pcm = S_LoadSound(s);
#ifndef SND_SMALL_HEAP
    if (pcm && ch->step) {	/* what is made of them, as a sound to itself */
	const int made = S_Bend(ch, s, pcm, frames);
	bent           = *s;
	bent.length    = made < frames ? made : frames + 1;
	bent.loopstart = -1;
	go_on   = ch->pos;
	ch->pos = 0;
	s       = &bent;
	pcm     = made ? snd_bent : NULL;
    }
#endif
    if (!pcm || !S_MixChannel(ch, s, pcm, bl, br, frames, gl, gr, bound))
	ch->sfx = NULL;
#ifndef SND_SMALL_HEAP
    if (ch->step)
	ch->pos = go_on;
#endif
}

static void
S_LeaveOutput(void)
{
    int i;

    if (snd_unheard)
	return;
    snd_unheard = true;
    snd_left_l  = snd_step_l;
    snd_left_r  = snd_step_r;
    for (i = 0; i < total_channels; i++)
	if (channels[i].sfx) {
	    snd_left_l += channels[i].out_l;
	    snd_left_r += channels[i].out_r;
	}
}

static int
S_ClampStep(int v)
{
    return v > SND_STEP_LIMIT ? SND_STEP_LIMIT
	 : v < -SND_STEP_LIMIT ? -SND_STEP_LIMIT : v;
}

/*
============
S_Render
============
*/
const float *
S_Render(short *out16, int frames, qboolean silent)
{
    const int look = snd_look;
    int i, *bl, *br;
    float vol, level, bound = 0.0f;

    if (frames <= 0)
	return NULL;
    if (frames > AUDIO_MAX_FRAMES)
	frames = AUDIO_MAX_FRAMES;
    if (silent) {
	/* Nothing is mixed and no voice is visited: they are moved on
	 * when they are next heard. */
	S_LeaveOutput();
	snd_clock      += (unsigned)frames;
	snd_step_l      = snd_step_r = 0;
	snd_heard_valid = false;
	return NULL;
    }
    snd_unheard = false;
    if (!snd_bus_l)
	S_BusInit();
    /* The frames kept back come to the front (a millisecond of samples;
     * the mix itself is never copied) and the new ones are mixed in
     * behind them. */
    if (snd_kept_at) {
	memmove(snd_bus_l, snd_bus_l + snd_kept_at, (size_t)look * sizeof(int));
	memmove(snd_bus_r, snd_bus_r + snd_kept_at, (size_t)look * sizeof(int));
	if (snd_kept_float)
	    memmove(snd_mix, snd_mix + (size_t)snd_kept_at * 2,
		    (size_t)look * 2 * sizeof(float));
    }
    snd_kept_at = frames;
    bl = snd_bus_l + look;
    br = snd_bus_r + look;
    sndk_zero(bl, SNDK_ROUND(frames));
    sndk_zero(br, SNDK_ROUND(frames));
    if (!sound_started) {
	if (out16)
	    memset(out16, 0, (size_t)frames * 2 * sizeof(short));
	memset(snd_mix, 0, (size_t)frames * 2 * sizeof(float));
	return snd_mix;
    }

    /* sfxvolume is a user cvar; NaN must not reach the gains. */
    vol = sfxvolume.value;
    if (IS_NAN(vol) || vol < 0.0f)
	vol = 0.0f;
    else if (vol > 1.0f)
	vol = 1.0f;
    level = S_Level(frames);
    vol  *= level * ((float)SNDK_UNITY / 256.0f);

    /* What voices that were stopped since the last frame left. */
    if (snd_step_l || snd_step_r) {
	const int sl = snd_step_l, sr = snd_step_r;
	snd_step_l = snd_step_r = 0;
	bound += (float)S_BusStep(bl, br, frames, sl, sr);
    }

    snd_frame++;
    if (!snd_heard_valid) {
	/* No S_Update since the last frame, or a voice started after
	 * it: every channel that has one, then. */
	snd_heard_count = 0;
	for (i = 0; i < total_channels; i++)
	    if (channels[i].sfx)
		snd_heard[snd_heard_count++] = (unsigned short)i;
    }
#ifndef SND_SMALL_HEAP
    /* Their samples are asked for before the first is mixed (see
     * SNDK_FETCH). */
    for (i = 0; i < snd_heard_count; i++) {
	const channel_t *ch = &channels[snd_heard[i]];
	const sfx_t *s = ch->sfx;
	if (s >= known_sfx && s < known_sfx + MAX_SFX && s->cache.data) {
	    const char *p = (const char *)s->cache.data
			  + (size_t)((unsigned)ch->pos + S_Passed(ch)) * sizeof(short);
	    int k;
	    for (k = 0; k < frames * (int)sizeof(short); k += 64)
		SNDK_FETCH(p + k);
	}
    }
#endif
    for (i = 0; i < snd_heard_count; i++)
	S_Voice(&channels[snd_heard[i]], snd_heard[i], bl, br, frames, vol, &bound);
    snd_heard_valid = false;
    snd_clock      += (unsigned)frames;
#ifdef HAVE_HALFLIFE
    bound += Room_Mix(bl, br, frames, bound);
#endif

    S_Finish(out16, frames, bound * (1.0f / SNDK_BUS_FULL), BGM_Active(), level);
    return snd_mix;
}

/*
===============================================================================
console functions
===============================================================================
*/

static void S_PlayArgs(int *hash, qboolean with_volume)
{
    char name[256];
    int i = 1;

    while (i < Cmd_Argc())
    {
	sfx_t *sfx;
	float vol = 1.0f;

	if (!strrchr(Cmd_Argv(i), '.'))
	{
	    strlcpy(name, Cmd_Argv(i), sizeof(name));
	    strlcat(name, ".wav", sizeof(name));
	}
	else
	    strlcpy(name, Cmd_Argv(i), sizeof(name));
	sfx = S_PrecacheSound(name);
	if (with_volume)
	    vol = Q_atof(Cmd_Argv(i + 1));
	S_StartSound((*hash)++, 0, sfx, listener_origin, vol, 1.0);
	i += with_volume ? 2 : 1;
    }
}

static void S_Play(void)
{
    static int hash = 345;
    S_PlayArgs(&hash, false);
}

static void S_PlayVol(void)
{
    static int hash = 543;
    S_PlayArgs(&hash, true);
}

void S_LocalSound(const char *sound)
{
    sfx_t *sfx;

    if (!sound_started)
	return;

    sfx = S_PrecacheSound(sound);
    if (!sfx) {
	Con_Printf("S_LocalSound: can't cache %s\n", sound);
	return;
    }
    S_StartSound(cl.viewentity, -1, sfx, vec3_origin, 1, 1);
}

void S_BeginPrecaching(void)
{
}

void S_EndPrecaching(void)
{
}

/* The voices.  What has been mixed already is on its way to the player and
 * stays as it is: where the voices of a loaded state stand somewhere else
 * than the output does, the difference is a step like any other. */
void
S_State(state_t *st, qboolean older)
{
    int i, count = sound_started ? total_channels : 0;
    int rate = snd_speed;
    channel_t ch;

    State_Range(st, &count, 0, MAX_CHANNELS);
    State_Range(st, &rate, 1000, 1000000);
    if (st->loading && sound_started) {
	S_LeaveOutput();
	memset(channels, 0, sizeof(channels));
	total_channels = NUM_AMBIENTS + MAX_DYNAMIC_CHANNELS;
	if (count > total_channels)
	    total_channels = count;
    }
    State_Word(st, &snd_clock);
    State_Word(st, &snd_seed);
    State_Words(st, ambient_vol_accum, NUM_AMBIENTS);
    for (i = 0; i < count && !st->failed; i++) {
	memset(&ch, 0, sizeof(ch));
	/* (one that cannot be played would not come back) */
	if (!st->loading && channels[i].sfx && channels[i].sfx->state >= 0)
	    ch = channels[i];
	State_Sound(st, &ch.sfx);
	State_Word(st, &ch.entnum);
	State_Word(st, &ch.entchannel);
	State_Words(st, ch.origin, 3);
	State_Word(st, &ch.dist_mult);
	State_Word(st, &ch.master_vol);
	State_Word(st, &ch.leftvol);
	State_Word(st, &ch.rightvol);
	State_Range(st, &ch.pos, 0, 0x7fffffff);
	State_Range(st, &ch.gain_l, 0, SNDK_UNITY);
	State_Range(st, &ch.gain_r, 0, SNDK_UNITY);
	State_Range(st, &ch.out_l, -SND_STEP_LIMIT, SND_STEP_LIMIT);
	State_Range(st, &ch.out_r, -SND_STEP_LIMIT, SND_STEP_LIMIT);
	State_Word(st, &ch.seen);
	State_Word(st, &ch.fresh);
	if (!st->loading || !sound_started || !ch.sfx || !S_LoadSound(ch.sfx))
	    continue;
	if (rate != snd_speed) {
	    const double by = (double)snd_speed / rate;
	    ch.pos  = (int)(ch.pos * by);
	    ch.seen = snd_clock - (unsigned)((snd_clock - ch.seen) * by);
	}
	if (ch.pos > ch.sfx->length)
	    ch.pos = ch.sfx->length;
	channels[i] = ch;
	if (i >= NUM_AMBIENTS + MAX_DYNAMIC_CHANNELS)
	    S_CullEntry(i);
    }
    for (i = 0; i < count && !older && !st->failed; i++) {
	memset(&ch, 0, sizeof(ch));
	if (!st->loading && channels[i].sfx && channels[i].sfx->state >= 0)
	    ch = channels[i];
	State_Range(st, &ch.step, 0, 3 * 65536);
	State_Range(st, &ch.frac, 0, 65535);
	State_Range(st, &ch.squeeze, 0, 90);
	State_Range(st, &ch.end, 0, 0x7fffffff);
	if (!st->loading || !sound_started || !channels[i].sfx)
	    continue;
	channels[i].step    = ch.step;
	channels[i].frac    = ch.frac;
	channels[i].squeeze = ch.squeeze;
	if (rate != snd_speed)
	    ch.end = (int)((double)ch.end * snd_speed / rate);
	channels[i].end     = qmin(ch.end, channels[i].sfx->length);
    }
    if (!st->loading || !sound_started)
	return;
    snd_heard_valid = false;
    snd_dyn_top     = NUM_AMBIENTS + MAX_DYNAMIC_CHANNELS;
    for (i = 0; i < total_channels; i++)
	if (channels[i].sfx) {
	    snd_left_l -= channels[i].out_l;
	    snd_left_r -= channels[i].out_r;
	}
    snd_step_l  = S_ClampStep(snd_left_l);
    snd_step_r  = S_ClampStep(snd_left_r);
    snd_unheard = false;
}

/* (forget.h) */
void S_Forget(void)
{
   FORGET(channels);
   FORGET(total_channels);
   FORGET(snd_heard_count);
   FORGET(snd_heard_valid);
   FORGET(snd_cull);
   FORGET(snd_live);
   FORGET(snd_clock);
   FORGET(snd_initialized);
   FORGET(sound_started);
   FORGET(listener_origin);
   FORGET(listener_right);
   FORGET(known_sfx);
   FORGET(num_sfx);
   FORGET(sfx_first);
   FORGET(ambient_sfx);
   FORGET(ambient_vol_accum);
   FORGET(snd_step_l);
   FORGET(snd_step_r);
   FORGET(snd_left_l);
   FORGET(snd_left_r);
   FORGET(snd_unheard);
   FORGET(snd_fstep_l);
   FORGET(snd_fstep_r);
   FORGET(snd_frame);
   FORGET(snd_last_frames);
   snd_update    = 1;
   snd_dyn_top   = NUM_AMBIENTS;
   snd_seed      = 0x2545F491u;
   snd_dither_at = 1;
   snd_last_fall = 1.0f;
}
