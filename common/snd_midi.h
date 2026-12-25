/*
 * MIDI music: what the player (snd_midi.c) and its own instruments
 * (midi_bank.c) share.
 *
 * This program is free software; you can redistribute it and/or modify
 * it under the terms of the GNU General Public License as published by
 * the Free Software Foundation; either version 2 of the License, or (at
 * your option) any later version.
 */
#ifndef SND_MIDI_H
#define SND_MIDI_H

#include "qtypes.h"
#include "snd_codec.h"

/* What a region says, by the numbers SoundFont 2 gives them. */
enum {
	SF_START = 0, SF_END = 1, SF_LOOPSTART = 2, SF_LOOPEND = 3,
	SF_START_COARSE = 4, SF_MODLFO_PITCH = 5, SF_VIBLFO_PITCH = 6,
	SF_MODENV_PITCH = 7, SF_FILTER = 8, SF_FILTER_Q = 9,
	SF_MODLFO_FILTER = 10, SF_MODENV_FILTER = 11, SF_END_COARSE = 12,
	SF_MODLFO_VOLUME = 13, SF_REVERB = 16, SF_PAN = 17,
	SF_MODLFO_DELAY = 21, SF_MODLFO_RATE = 22, SF_VIBLFO_DELAY = 23,
	SF_VIBLFO_RATE = 24, SF_MODENV = 25, SF_MODENV_KEYHOLD = 31,
	SF_MODENV_KEYDECAY = 32, SF_VOLENV = 33, SF_VOLENV_KEYHOLD = 39,
	SF_VOLENV_KEYDECAY = 40, SF_INSTRUMENT = 41, SF_KEYS = 43,
	SF_VELOCITIES = 44, SF_LOOPSTART_COARSE = 45, SF_KEY = 46,
	SF_VELOCITY = 47, SF_ATTENUATION = 48, SF_LOOPEND_COARSE = 50,
	SF_TUNE_COARSE = 51, SF_TUNE_FINE = 52, SF_SAMPLE = 53,
	SF_LOOPS = 54, SF_SCALE = 56, SF_EXCLUSIVE = 57, SF_ROOT = 58,
	SF_COUNT = 61
};
/* An envelope is six of them in a row, from SF_MODENV or SF_VOLENV on. */
enum { ENV_DELAY, ENV_ATTACK, ENV_HOLD, ENV_DECAY, ENV_SUSTAIN, ENV_RELEASE };

/* The samples have MIDI_GUARD more, of silence, on either side. */
#define MIDI_GUARD 4
typedef struct {
	int16_t *pcm;
	int      frames;
	int      loop_from, loop_to;
	double   rate;		/* frames a second at key `root` */
	int      root;
	int      tune;		/* in cents */
} midi_sample_t;

typedef struct {
	int16_t gen[SF_COUNT];
	byte    key_lo, key_hi, vel_lo, vel_hi;
	float   gain;
	midi_sample_t *sample;
} midi_region_t;

/* 0-127 are the instruments, 128 and more the drum kits. */
#define MIDI_PROGRAMS 256
typedef struct {
	midi_region_t *regions;
	int            count;
} midi_program_t;

void     Midi_RegionDefaults (midi_region_t *r);
midi_sample_t *Midi_NewSample (int frames);

/* Makes what is needed to play one key of a program of the built-in
 * instruments, if it is not there yet. */
void     MidiBank_Need (midi_program_t *p, int program, int key);
void     MidiBank_Free (void);

extern snd_codec_t midi_codec;

/* Before the level starts: everything but the notes themselves. */
void     S_MidiPrepare (const char *filename);

#endif
