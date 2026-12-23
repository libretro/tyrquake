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
 * hands the buffer it gets back to the frontend.  There is no output
 * ring, no play cursor and no paint buffer in between: every voice is
 * mixed straight into the buffer that leaves the core.
 *
 * A voice reads its sound's samples where the file has them (8 or 16 bit,
 * at the file's own rate, usually inside the mapped pack) and resamples
 * them as it mixes, with a 32.32 fixed point position and linear
 * interpolation that runs across the loop point.  Loading a sound
 * therefore converts and allocates nothing.
 *
 * Three things keep the output free of clicks:
 *  - a voice's gains move to their new values over the frame instead of
 *    jumping at its start;
 *  - where a voice starts, stops, is cut off or is replaced, the step it
 *    would leave in the output is taken up by an offset that dies away
 *    over a couple of milliseconds;
 *  - the sum is not clamped at full scale: a limiter turns a passage
 *    that would pass it down as a whole, and sees a millisecond ahead
 *    so that it is down before the peak arrives.
 */

#include <math.h>
#include <string.h>
#include <stdlib.h>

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
#include "snd_kernel.h"

typedef struct {
    sfx_t *sfx;			/* NULL: free */
    int entnum;			/* to allow overriding a specific sound */
    int entchannel;
    vec3_t origin;
    vec_t dist_mult;		/* distance multiplier (attenuation/clipK) */
    float master_vol;		/* 0-255 */
    float leftvol, rightvol;	/* what the gains are heading for, 0-255;
				 * not rounded to whole steps */

    uint32_t pos;		/* sample the next output sample starts in */
    uint32_t frac;		/* and how far into it, in 2^-32 */
    uint32_t idle;		/* output frames a looping voice has not
				 * been moved on by yet, while unheard */
    float gain_l, gain_r;	/* gains in effect, sample units to output */
    float out_l, out_r;		/* what it last added to the output */
    qboolean fresh;		/* started since the last frame was mixed */
} channel_t;

/* Channel layout:
 *   0 to NUM_AMBIENTS-1                                  = ambients (water, sky, slime, lava)
 *   NUM_AMBIENTS to NUM_AMBIENTS+MAX_DYNAMIC_CHANNELS-1  = dynamic entity sounds
 *   NUM_AMBIENTS+MAX_DYNAMIC_CHANNELS to total_channels  = static sounds
 */
static channel_t channels[MAX_CHANNELS];
static int total_channels;

int snd_speed = 44100;

static qboolean snd_initialized;
static qboolean sound_started;

static vec3_t listener_origin;
static vec3_t listener_forward;
static vec3_t listener_right;
static vec3_t listener_up;
static vec_t sound_nominal_clip_dist = 1000.0;

#define	MAX_SFX 512
static sfx_t *known_sfx;	/* hunk allocated [MAX_SFX] */
static int num_sfx;

static sfx_t *ambient_sfx[NUM_AMBIENTS];

/* The offset that takes up the steps voices leave: added to every output
 * sample and multiplied by snd_decay after each. */
static float snd_step_l, snd_step_r;
static float snd_limit;			/* the limiter's gain (see S_Finish) */
static float snd_limit_rise;		/* share of the way back to 1, a frame */
/* The mix.  What S_Render returns points here: the frames kept back for
 * the limiter to see ahead, then the newest. */
#define SND_LOOK_SECONDS 0.001f
#define SND_LOOK_MAX     128
static float snd_mix[(AUDIO_MAX_FRAMES + SND_LOOK_MAX) * 2];
static float snd_env[(AUDIO_MAX_FRAMES + SND_LOOK_MAX) / 4 + 2];
static int   snd_look = 44;		/* frames kept back, a multiple of 4 */
static int   snd_kept_at;		/* where in snd_mix they are, in frames */
static float snd_carry_peak;		/* their largest magnitude */
#define SND_LIMIT_SECONDS 0.05f
#define SND_CEILING       0.98f
/* The level under the limiter (see S_Finish): down in a tenth of a second
 * or so, back up over seconds. */
static float snd_level = 1.0f;
#define SND_LEVEL_DOWN_SECONDS 0.15f
#define SND_LEVEL_UP_SECONDS   4.0f
static float snd_decay = 0.99f;
#define SND_STEP_SECONDS 0.0015f	/* time for it to fall to 1/e */
#define SND_STEP_FLOOR   (1.0f / 131072.0f)

cvar_t bgmvolume = { "bgmvolume", "1", true };
cvar_t sfxvolume = { "volume", "0.7", true };

static cvar_t precache = { "precache", "1" };
static cvar_t ambient_level = { "ambient_level", "0.3" };
static cvar_t ambient_fade = { "ambient_fade", "100" };

static void S_Play(void);
static void S_PlayVol(void);
static void S_StopAllSoundsC(void);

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
    snd_decay      = (float)exp(-1.0 / (SND_STEP_SECONDS * (double)snd_speed));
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
}

static sfx_t *
S_FindName(const char *name)
{
    int i;
    sfx_t *sfx;

    if (!name || strlen(name) >= MAX_QPATH) {
	Con_Printf("S_FindName: bad name\n");
	return NULL;
    }
    for (i = 0; i < num_sfx; i++)
	if (!strcmp(known_sfx[i].name, name))
	    return &known_sfx[i];
    if (num_sfx == MAX_SFX) {
	Con_Printf("S_FindName: out of sfx_t\n");
	return NULL;
    }
    sfx = &known_sfx[i];
    strlcpy(sfx->name, name, sizeof(sfx->name));
    num_sfx++;
    return sfx;
}

void
S_TouchSound(const char *name)
{
    sfx_t *sfx;

    if (!sound_started)
	return;
    sfx = S_FindName(name);
    if (sfx && !sfx->pcm)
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
    }
    ch->sfx   = NULL;
    ch->out_l = ch->out_r = 0.0f;
}

/* Seconds of the sound a voice still has to play. */
static float
S_LifeLeft(const channel_t *ch)
{
    const sfx_t *s = ch->sfx;
    if (!s || s->state <= 0 || s->rate <= 0 || ch->pos >= (uint32_t)s->length)
	return 0.0f;
    return (float)((uint32_t)s->length - ch->pos) / (float)s->rate;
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
	/* channel 0 never overrides */
	if (entchannel != 0 && channel->entnum == entnum &&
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

void
S_StartSound(int entnum, int entchannel, sfx_t *sfx, vec3_t origin,
	     float fvol, float attenuation)
{
    channel_t *target_chan, *check;
    int ch_idx;

    if (!sound_started || !sfx || !S_ValidSfx(sfx))
	return;

    /* pick a channel to play on */
    target_chan = SND_PickChannel(entnum, entchannel);
    if (!target_chan)
	return;

    /* spatialize */
    memset(target_chan, 0, sizeof(*target_chan));
    VectorCopy(origin, target_chan->origin);
    target_chan->dist_mult = attenuation / sound_nominal_clip_dist;
    target_chan->master_vol = fvol * 255.0f;
    target_chan->entnum = entnum;
    target_chan->entchannel = entchannel;
    SND_Spatialize(target_chan);

    if (!target_chan->leftvol && !target_chan->rightvol)
	return;			/* not audible at all */

    if (!S_LoadSound(sfx))
	return;			/* couldn't load the sound's data */

    target_chan->sfx   = sfx;
    target_chan->fresh = true;

    /* if an identical sound has also been started this frame, offset the
     * pos a bit to keep it from just making the first one louder */
    check = &channels[NUM_AMBIENTS];
    for (ch_idx = NUM_AMBIENTS; ch_idx < NUM_AMBIENTS + MAX_DYNAMIC_CHANNELS;
	 ch_idx++, check++) {
	if (check == target_chan)
	    continue;
	if (check->sfx == sfx && check->fresh && !check->pos) {
	    /* (its own sequence: the game's rand() is left alone) */
	    static uint32_t seed = 0x2545F491u;
	    int span = sfx->rate / 10;
	    int skip;
	    seed = seed * 1664525u + 1013904223u;
	    skip = span > 0 ? (int)((seed >> 8) % (uint32_t)span) : 0;
	    if (skip >= sfx->length)
		skip = sfx->length - 1;
	    target_chan->pos = (uint32_t)skip;
	    break;
	}
    }
}

void
S_StopSound(int entnum, int entchannel)
{
    int i;

    for (i = NUM_AMBIENTS; i < NUM_AMBIENTS + MAX_DYNAMIC_CHANNELS; i++) {
	if (channels[i].entnum == entnum
	    && channels[i].entchannel == entchannel) {
	    S_Release(&channels[i]);
	    return;
	}
    }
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

    /* There is no buffer of old samples to clear: what the voices were
     * putting out dies away through the offset, without a click. */
    (void)clear;
}

static void
S_StopAllSoundsC(void)
{
    S_StopAllSounds(true);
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

    SND_Spatialize(ss);
}

static void
S_UpdateAmbientSounds(void)
{
    mleaf_t *leaf;
    int ambient_channel;
    static float ambient_vol_accum[NUM_AMBIENTS];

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

/*
============
S_Update

Places the listener and works out what every voice's gains should be.
============
*/
void
S_Update(vec3_t origin, vec3_t forward, vec3_t right, vec3_t up)
{
    int i, j;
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

    combine = NULL;

    /* update spatialization for static and dynamic sounds */
    ch = channels + NUM_AMBIENTS;
    for (i = NUM_AMBIENTS; i < total_channels; i++, ch++) {
	if (!ch->sfx)
	    continue;
	SND_Spatialize(ch);
	if (!ch->leftvol && !ch->rightvol)
	    continue;

	/* try to combine static sounds with a previous channel of the
	 * same sound effect so we don't mix five torches every frame */
	if (i >= MAX_DYNAMIC_CHANNELS + NUM_AMBIENTS) {
	    /* see if it can just use the last one */
	    if (combine && combine->sfx == ch->sfx) {
		combine->leftvol += ch->leftvol;
		combine->rightvol += ch->rightvol;
		ch->leftvol = ch->rightvol = 0;
		continue;
	    }
	    /* search for one */
	    combine = channels + MAX_DYNAMIC_CHANNELS + NUM_AMBIENTS;
	    for (j = MAX_DYNAMIC_CHANNELS + NUM_AMBIENTS; j < i;
		 j++, combine++)
		if (combine->sfx == ch->sfx)
		    break;

	    if (j == total_channels) {
		combine = NULL;
	    } else {
		if (combine != ch) {
		    combine->leftvol += ch->leftvol;
		    combine->rightvol += ch->rightvol;
		    ch->leftvol = ch->rightvol = 0;
		}
		continue;
	    }
	}
    }
}

/* ------------------------------------------------------------------ */
/* Mixing                                                               */
/* ------------------------------------------------------------------ */

/* A step of (l, r) at out[0], dying away over n frames; what is left of
 * it after them is put back into the offset. */
void
S_AddStep(float *out, int n, float l, float r)
{
    const float k = snd_decay;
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
    snd_step_l += l;
    snd_step_r += r;
}

/* Takes a position that has run past the end back into the loop.  False
 * when the sound has no loop: it is over. */
static qboolean
S_Wrap(const sfx_t *s, uint32_t *pos)
{
    uint32_t len = (uint32_t)s->length, start, span;

    if (*pos < len)
	return true;
    if (s->loopstart < 0)
	return false;
    start = (uint32_t)s->loopstart;
    span  = len - start;
    *pos  = start + (*pos - start) % span;
    return true;
}

/* Moves a voice on by `frames` output frames without mixing it.  False
 * when its sound ended. */
static qboolean
S_Skip(channel_t *ch, const sfx_t *s, uint32_t frames)
{
    uint64_t lo  = (uint64_t)s->step_f * frames + ch->frac;
    uint64_t idx = (uint64_t)s->step_i * frames + (lo >> 32) + ch->pos;

    if (idx >= (uint32_t)s->length) {
	uint32_t start, span;
	if (s->loopstart < 0)
	    return false;
	start = (uint32_t)s->loopstart;
	span  = (uint32_t)s->length - start;
	idx   = start + (idx - start) % span;
    }
    ch->pos  = (uint32_t)idx;
    ch->frac = (uint32_t)lo;
    return true;
}

/* Mixes `frames` frames of a voice into out, its gains going from where
 * they are to (gl, gr).  False when its sound ended on the way. */
static qboolean
S_MixChannel(channel_t *ch, const sfx_t *s, const byte *pcm, float *out,
	     int frames, float gl, float gr)
{
    const uint32_t step_i = s->step_i;
    const uint32_t step_f = s->step_f;
    const uint64_t step   = ((uint64_t)step_i) << 32 | step_f;
    const uint32_t last   = (uint32_t)s->length - 1;
    const float    unit   = s->width == 2 ? 1.0f / 32768.0f : 1.0f / 128.0f;
    float l, r, dl, dr, v = 0.0f;

    gl *= unit;
    gr *= unit;
    if (ch->fresh) {
	/* No ramp up from nothing: an attack stays an attack.  The step
	 * its first sample makes is taken up instead. */
	float a, b;
	ch->gain_l = gl;
	ch->gain_r = gr;
	ch->fresh  = false;
	if (ch->pos < last) {
	    a = (float)(s->width == 2 ? SNDK_S16(pcm, ch->pos) : SNDK_S8(pcm, ch->pos));
	    b = (float)(s->width == 2 ? SNDK_S16(pcm, ch->pos + 1) : SNDK_S8(pcm, ch->pos + 1));
	    a += (b - a) * SNDK_FRAC(ch->frac);
	    S_AddStep(out, frames, -a * gl, -a * gr);
	}
    }
    l  = ch->gain_l;
    r  = ch->gain_r;
    dl = (gl - l) / (float)frames;
    dr = (gr - r) / (float)frames;

    while (frames > 0) {
	int n;

	if (ch->pos < last) {
	    /* As many frames as start before the last sample: each has
	     * a neighbour to its right. */
	    uint64_t room = (((uint64_t)last) << 32)
			  - (((uint64_t)ch->pos) << 32 | ch->frac);
	    uint64_t fit  = (room + step - 1) / step;
	    n = fit > (uint64_t)frames ? frames : (int)fit;
	    if (s->width == 2)
		v = sndk_mix16(pcm, &ch->pos, &ch->frac, step_i, step_f, out,
			       n, &l, &r, dl, dr);
	    else
		v = sndk_mix8(pcm, &ch->pos, &ch->frac, step_i, step_f, out,
			      n, &l, &r, dl, dr);
	} else {
	    /* The last sample: its neighbour is the loop's first, or
	     * itself where the sound just ends. */
	    uint32_t f = ch->frac;
	    float a, b;
	    a = (float)(s->width == 2 ? SNDK_S16(pcm, last) : SNDK_S8(pcm, last));
	    b = a;
	    if (s->loopstart >= 0)
		b = (float)(s->width == 2 ? SNDK_S16(pcm, s->loopstart)
					  : SNDK_S8(pcm, s->loopstart));
	    v = a + (b - a) * SNDK_FRAC(f);
	    out[0] += v * l;
	    out[1] += v * r;
	    l += dl;
	    r += dr;
	    ch->frac += step_f;
	    ch->pos  += step_i + (ch->frac < f);
	    n = 1;
	}
	out    += n * 2;
	frames -= n;

	if (!S_Wrap(s, &ch->pos)) {
	    /* Over: the value it stopped on dies away from here. */
	    S_AddStep(out, frames, v * (l - dl), v * (r - dr));
	    ch->out_l = ch->out_r = 0.0f;
	    return false;
	}
    }
    ch->gain_l = gl;
    ch->gain_r = gr;
    ch->out_l  = v * (l - dl);
    ch->out_r  = v * (r - dr);
    return true;
}

/* The sum of everything can pass full scale, where a clamp would cut
 * the top off every cycle and crackle.  A limiter holds it under
 * instead: its gain drops the moment a sample would pass the ceiling
 * and comes back over SND_LIMIT_SECONDS, so a loud passage is turned
 * down as a whole and keeps its shape.  Left and right share the gain.
 * While nothing passes the ceiling the gain is 1 and the samples are
 * not touched at all. */
static uint32_t snd_dither[4] = { 0x9E3779B9u, 0x7F4A7C15u, 0xF39CC060u, 0x5CEDC834u };

/* A battle's worth of effects adds up to several times full scale, and
 * stays there.  A limiter alone would be pulling the gain down and
 * letting it back up around every shot, and everything quieter would be
 * heard to pump with it.  So the mix is first brought to a level that
 * follows how loud things have been lately, slowly enough that it is
 * heard as a steady level and not as a movement, and the limiter is left
 * the peaks that still stand out of that.
 *
 * buf holds snd_look frames kept back from the last call and then the
 * `frames` just mixed.  The first `frames` of that are finished here and
 * go out; the last snd_look stay as they are for the next call.  So the
 * limiter knows of a peak snd_look frames before it has to put it out,
 * and has its gain down by the time the peak comes: nothing is flattened
 * on the way there.  Worked in blocks of four frames. */
static void
S_Finish(float *buf, short *out16, int frames)
{
    const int look   = snd_look;
    const int total  = frames + look;
    const int blocks = (total + 3) / 4;
    float peak = sndk_peak(buf + look * 2, frames * 2), g = snd_limit;
    float carried = snd_carry_peak;
    int b;

    if (!(peak < 1e6f)) {	/* (a NaN or an infinity got in) */
	memset(buf + look * 2, 0, (size_t)frames * 2 * sizeof(float));
	peak = 0.0f;
    }
    if (peak * snd_level > SND_CEILING || snd_level < 1.0f) {
	/* The level moves across the frames just mixed, never in a step */
	const float l0 = snd_level;
	float *o = buf + look * 2;
	float l1, x, l, d;
	int   k;
	if (peak * l0 > SND_CEILING) {
	    x  = (float)frames / (SND_LEVEL_DOWN_SECONDS * (float)snd_speed);
	    l1 = l0 + (SND_CEILING / peak - l0) * (x / (1.0f + x));
	} else {
	    x  = (float)frames / (SND_LEVEL_UP_SECONDS * (float)snd_speed);
	    l1 = l0 + (1.0f - l0) * (x / (1.0f + x));
	    if (l1 > 0.9999f)
		l1 = 1.0f;
	}
	d = (l1 - l0) / (float)frames;
	for (k = 0, l = l0; k < frames; k++, l += d) {
	    o[k * 2]     *= l;
	    o[k * 2 + 1] *= l;
	}
	snd_level = l1;
	peak      = sndk_peak(o, frames * 2);
    }
    snd_carry_peak = sndk_peak(buf + frames * 2, look * 2);
    if (carried > peak)
	peak = carried;

    if (peak > SND_CEILING || g < 1.0f) {
	const float rise  = snd_limit_rise;
	const float rise4 = 1.0f - (1.0f - rise) * (1.0f - rise)
				 * (1.0f - rise) * (1.0f - rise);
	if (peak > SND_CEILING) {
	    /* The lowest gain each block may have: what its own peak
	     * allows, and no more than a step above the block after it,
	     * so that the way down to a peak is a ramp snd_look long. */
	    const float step = 4.0f / (float)look;
	    float e = 1.0f;
	    for (b = blocks - 1; b >= 0; b--) {
		int   n = total - b * 4 < 4 ? total - b * 4 : 4;
		float a = sndk_peak(buf + b * 8, n * 2);
		e += step;
		if (e > 1.0f)
		    e = 1.0f;
		if (a * e > SND_CEILING)
		    e = SND_CEILING / a;
		snd_env[b] = e;
	    }
	}
	/* g is the gain a block starts with.  On the way down the gain
	 * slides to the next block's across the block, sample by sample,
	 * so that it never jumps (it only gets lower on the way, so the
	 * block stays under the ceiling); on the way back up the steps
	 * are a few parts in ten thousand and it is held. */
	if (peak > SND_CEILING && g > snd_env[0])
	    g = snd_env[0];
	for (b = 0; b * 4 < frames; b++) {
	    int   n    = frames - b * 4 < 4 ? frames - b * 4 : 4;
	    float next = g + (1.0f - g) * rise4;
	    float *o   = buf + b * 8;
	    if (peak > SND_CEILING && b + 1 < blocks && next > snd_env[b + 1])
		next = snd_env[b + 1];
	    if (next < g) {
		const float d = (next - g) / (float)n;
		float gs = g;
		int   k;
		for (k = 0; k < n; k++, gs += d) {
		    o[k * 2]     *= gs;
		    o[k * 2 + 1] *= gs;
		}
	    } else if (g < 1.0f)
		sndk_scale(o, n * 2, g);
	    g = next;
	}
	if (g > 0.9999f)
	    g = 1.0f;
	snd_limit = g;
    }
    if (out16) {
	/* Silence stays silence: no dither on a buffer of zeros. */
	if (peak == 0.0f)
	    memset(out16, 0, (size_t)frames * 2 * sizeof(short));
	else
	    sndk_to_s16(buf, out16, frames * 2, snd_dither);
    }
}

/*
============
S_Render
============
*/
const float *
S_Render(short *out16, int frames, qboolean silent)
{
    int i;
    channel_t *ch;
    float vol;
    float *out = NULL;

    if (frames <= 0)
	return NULL;
    if (frames > AUDIO_MAX_FRAMES)
	frames = AUDIO_MAX_FRAMES;
    if (!silent) {
	/* The frames kept back come to the front (a millisecond of
	 * samples; the mix itself is never copied) and the new ones are
	 * mixed in behind them. */
	if (snd_kept_at)
	    memmove(snd_mix, snd_mix + (size_t)snd_kept_at * 2,
		    (size_t)snd_look * 2 * sizeof(float));
	snd_kept_at = frames;
	out = snd_mix + (size_t)snd_look * 2;
	memset(out, 0, (size_t)frames * 2 * sizeof(float));
    }
    if (!sound_started) {
	if (out16 && !silent)
	    memset(out16, 0, (size_t)frames * 2 * sizeof(short));
	return silent ? NULL : snd_mix;
    }

    /* sfxvolume is a user cvar; NaN must not reach the gains. */
    vol = sfxvolume.value;
    if (IS_NAN(vol) || vol < 0.0f)
	vol = 0.0f;
    else if (vol > 1.0f)
	vol = 1.0f;
    vol *= 1.0f / 256.0f;

    if (out) {
	/* What voices that were stopped since the last frame left. */
	float l = snd_step_l, r = snd_step_r;
	snd_step_l = snd_step_r = 0.0f;
	if (IS_NAN(l) || IS_NAN(r) || l > 4.0f || l < -4.0f || r > 4.0f || r < -4.0f)
	    l = r = 0.0f;
	S_AddStep(out, frames, l, r);
    } else
	snd_step_l = snd_step_r = 0.0f;

    ch = channels;
    for (i = 0; i < total_channels; i++, ch++) {
	sfx_t *s = ch->sfx;
	const byte *pcm;
	float lv, rv;

	if (!s)
	    continue;
	/* Defensive: a sfx pointer that does not point into known_sfx[]
	 * was corrupted by a stomp elsewhere. */
	if ((size_t)(s - known_sfx) >= (size_t)MAX_SFX
	    || (s->state <= 0 && !S_LoadSound(s))) {
	    ch->sfx = NULL;
	    continue;
	}

	/* SND_Spatialize can ask for up to twice master_vol, and combined
	 * static sounds for more: one voice is capped at full volume. */
	lv = ch->leftvol  > 255.0f ? 255.0f : ch->leftvol;
	rv = ch->rightvol > 255.0f ? 255.0f : ch->rightvol;

	if (!out || (lv == 0.0f && rv == 0.0f
		     && ch->gain_l == 0.0f && ch->gain_r == 0.0f)) {
	    /* Not heard.  It still plays on, so that it is where it
	     * should be when it is heard again and ends when it would;
	     * a looping one, which never ends, is only moved on once
	     * it is wanted. */
	    if (s->loopstart >= 0)
		ch->idle += (uint32_t)frames;
	    else if (!S_Skip(ch, s, (uint32_t)frames))
		ch->sfx = NULL;
	    if (ch->fresh || ch->out_l != 0.0f || ch->out_r != 0.0f) {
		ch->fresh = false;
		ch->out_l = ch->out_r = 0.0f;
	    }
	    continue;
	}

	pcm = S_LoadSound(s);
	if (!pcm) {
	    ch->sfx = NULL;
	    continue;
	}
	if (ch->idle) {
	    S_Skip(ch, s, ch->idle);
	    ch->idle = 0;
	}
	if (ch->pos >= (uint32_t)s->length && !S_Wrap(s, &ch->pos)) {
	    ch->sfx = NULL;
	    continue;
	}
	if (!S_MixChannel(ch, s, pcm, out, frames, lv * vol, rv * vol))
	    ch->sfx = NULL;
    }

    if (!out)
	return NULL;
    BGM_Mix(out, frames, snd_speed);
    S_Finish(snd_mix, out16, frames);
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
