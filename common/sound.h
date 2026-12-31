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

#ifndef SOUND_H
#define SOUND_H

#include "cvar.h"
#include "mathlib.h"
#include "qtypes.h"
#include "zone.h"

#include "quakedef.h"

/* sound.h -- the sound system
 *
 * One call per video frame: S_Update places the listener and S_Render
 * mixes that frame's stereo samples.  A sound is resampled once, when it
 * is loaded, to 16 bit samples at the output rate; mixing a voice is
 * then a multiply and an add (common/snd_kernel.h). */

/* Stereo frames one S_Render call may be asked for: the lowest frame
 * rate at the highest sample rate, with room. */
#define AUDIO_MAX_FRAMES 16384
/* Frames of room S_Render's 16 bit buffer must have past the frames it
 * is asked for: its loops work in whole steps, and the last one may
 * write that much further. */
#define AUDIO_OUT_SLACK 16
/* The same for a sound's samples, which the loops read. */
#define SND_CACHE_PAD 16

/* FIXME - QW defines these in protocol.h, which is better? */
#define DEFAULT_SOUND_PACKET_VOLUME 255
#define DEFAULT_SOUND_PACKET_ATTENUATION 1.0

/* Machines whose heap a level's sounds would fill at the output rate
 * (eight times their files' size at 44100 Hz) keep them as their files
 * have them, and the mixer makes each voice's part of a frame from that. */
#if defined(HW_DOL) || (defined(HW_RVL) && !defined(WIIU)) || defined(_XBOX1)
#define SND_SMALL_HEAP
#endif

typedef struct sfx_s {
    char name[MAX_QPATH];
    cache_user_t cache;	/* its samples: 16 bit, one channel, at snd_speed,
			 * and SND_CACHE_PAD more that are nothing */
#ifdef SND_SMALL_HEAP
    /* (the cache has the file's samples instead, and these say how the
     * ones above are made from them: see sndk_window) */
    uint64_t step;
    int count, width, after, both;
#endif
    int length;		/* in samples */
    int loopstart;	/* in samples, -1 for a sound that plays once */
    int peak;		/* the largest magnitude among them */
    int state;		/* 0 not loaded yet, 1 loaded, -1 cannot be played */
} sfx_t;

#define WAV_FORMAT_PCM	1

typedef struct
{
	int	rate;
	int	width;
	int	channels;
	int	loopstart;
	int	samples;
	int	dataofs;		/* chunk starts this many bytes from file start	*/
} wavinfo_t;

void S_Init(void);
void S_Startup(void);
void S_Shutdown(void);
void S_StartSound(int entnum, int entchannel, sfx_t *sfx,
		  vec3_t origin, float fvol, float attenuation);
void S_StaticSound(sfx_t *sfx, vec3_t origin, float vol, float attenuation);
void S_StopSound(int entnum, int entchannel);

/* What Half-Life has more of.  `pitch` is how fast it goes, in a hundred;
 * `start` and `end` cut it and `squeeze` leaves that much of it out all along,
 * all in a hundred too (0, 100 and 0: all of it).  One that repeats is there
 * from now on, whether it is heard as yet or not. */
typedef struct {
    int entnum, entchannel;
    sfx_t *sfx;
    vec3_t origin;
    float volume, attenuation;
    int pitch, start, end, squeeze;
} s_voice_t;
void S_StartVoice(const s_voice_t *v);
/* One that plays goes on louder (volume >= 0) or faster (pitch > 0); false:
 * there is none */
qboolean S_ChangeVoice(int entnum, int entchannel, const sfx_t *sfx, float volume, int pitch);
/* Sounds go with what makes them: @where has where that is, or is false */
void S_FollowSounds(qboolean (*where)(int entnum, vec3_t origin));
void S_MoveSound(int entnum, int entchannel, const vec3_t origin);
void S_StopAllSounds(qboolean clear);
void S_Listen(const vec3_t origin, const vec3_t right);
void S_Update(vec3_t origin, vec3_t v_forward, vec3_t v_right, vec3_t v_up);

/* Mixes the next `frames` stereo frames and returns them: floats in
 * [-1, 1], good until the next call.  With `out16` they are also written
 * there as signed 16 bit, for a frontend that takes nothing else.  What
 * comes out is a millisecond behind what was mixed (the limiter looks
 * that far ahead).  With `silent` nothing is mixed, the sounds only move
 * on by that much time, and NULL is returned. */
const float *S_Render(short *out16, int frames, qboolean silent);

/* For whatever adds to the mix besides the voices (the music): a step of
 * (l, r) that its coming in or going out leaves at out[0], with n frames
 * left in the buffer.  It is taken up by an offset that dies away. */
void S_AddStep(float *out, int n, float l, float r);

/* Before what takes longer than the frontend has sound for, as a level's
 * files do: the sound goes down to silence, and what there is of this
 * frame's goes out now.  It comes back with the next (libretro.c). */
void Audio_Rest(void);

sfx_t *S_PrecacheSound(const char *sample);
void S_TouchSound(const char *sample);
void S_BeginPrecaching(void);
void S_EndPrecaching(void);

/*
 * Returns true iff sfx points to an aligned slot inside the
 * known_sfx[] array.  Use as a guard at every call site that
 * dereferences a sfx_t pointer of uncertain provenance.
 */
int S_ValidSfx(const sfx_t *sfx);

/* The samples of a sound, read on the first call: NULL when it cannot be
 * played.  The pointer is good until the next call for another sound. */
const short *S_LoadSound(sfx_t *s);
/* How loud it is so many seconds after its beginning: 0 to 255, for the
 * twentieth of a second around then; -1 when it is over */
int S_Loudness(sfx_t *s, float at);
wavinfo_t *GetWavinfo (const char *name, byte *wav, int wavlength);

void S_LocalSound(const char *s);

#define	MAX_CHANNELS		512
#define	MAX_DYNAMIC_CHANNELS	128

/* The rate everything is mixed at, in Hz: set by the platform layer
 * before S_Init. */
extern int snd_speed;

extern cvar_t bgmvolume;
extern cvar_t sfxvolume;

#endif /* SOUND_H */
