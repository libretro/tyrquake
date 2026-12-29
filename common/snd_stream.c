/*
 * Streaming Ogg Vorbis, FLAC and MP3 music through libretro-common.
 *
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

#include "quakedef.h"
#include "sound.h"
#include "common.h"
#include "snd_codec.h"
#include "snd_codeci.h"
#include <stdlib.h>
#include <limits.h>
#ifdef USE_CODEC_VORBIS
#include "snd_vorbis.h"
#include <formats/rvorbis.h>
#endif
#ifdef USE_CODEC_FLAC
#include "snd_flac.h"
#include <formats/rflac.h>
#endif
#ifdef USE_CODEC_MP3
#include "snd_mp3.h"
#include <formats/rmp3.h>
#endif

typedef struct
{
#ifdef USE_CODEC_VORBIS
	rvorbis_stream_t *vorbis;
#endif
#ifdef USE_CODEC_FLAC
	rflac_t *flac;
#endif
#ifdef USE_CODEC_MP3
	rmp3_stream_t *mp3;
	size_t taken, given;	/* of the window: it takes a part at a time */
#endif
	byte input[32768];
} music_decoder_t;

/* The decoders borrow this window until they ask for more input.
 * FS_fread keeps the last window inside the current pack member. */
static qboolean Music_Fill(snd_stream_t *stream)
{
	music_decoder_t *d = stream->priv;
	size_t n = FS_fread(d->input, 1, sizeof(d->input), &stream->fh);
	if (!n || n > sizeof(d->input))
		return false;
#ifdef USE_CODEC_VORBIS
	if (d->vorbis)
		rvorbis_stream_set_in(d->vorbis, d->input, n);
#endif
#ifdef USE_CODEC_FLAC
	if (d->flac)
	{
		rflac_set_in(d->flac, d->input, n);
		if (FS_feof(&stream->fh))
			rflac_set_eof(d->flac);
	}
#endif
#ifdef USE_CODEC_MP3
	if (d->mp3)
	{
		d->taken = 0;
		d->given = n;
		if (FS_feof(&stream->fh))
			rmp3_stream_set_eof(d->mp3);
	}
#endif
	return true;
}

#ifdef USE_CODEC_MP3
/* A tag in front, with a picture in it say, is passed over unread. */
static int Music_Mp3(snd_stream_t *stream, float *out, size_t frames, size_t *wrote)
{
	music_decoder_t *d = stream->priv;
	size_t took = 0;
	int status;

	rmp3_stream_set_in(d->mp3, d->input + d->taken, d->given - d->taken);
	rmp3_stream_set_out_f32(d->mp3, out, frames);
	status = rmp3_stream_process(d->mp3, &took, wrote);
	d->taken += took;
	if (status == RMP3_STREAM_NEED_IN)
	{
		const long at = FS_ftell(&stream->fh);
		const uint64_t skip = rmp3_stream_skip_in(d->mp3, INT_MAX / 2);
		if (skip && (at < 0 || FS_fseek(&stream->fh, (long)skip, SEEK_CUR)))
			return RMP3_STREAM_ERROR;
	}
	return status;
}
#endif

static void Music_Free(snd_stream_t *stream)
{
	music_decoder_t *d = stream->priv;
#ifdef USE_CODEC_VORBIS
	rvorbis_stream_free(d->vorbis);
#endif
#ifdef USE_CODEC_FLAC
	rflac_free(d->flac);
#endif
#ifdef USE_CODEC_MP3
	rmp3_stream_free(d->mp3);
#endif
	free(d);
	stream->priv = NULL;
}

static int Music_Rewind(snd_stream_t *stream);

static qboolean Music_Open(snd_stream_t *stream)
{
	music_decoder_t *d = calloc(1, sizeof(*d));
	unsigned channels = 0, rate = 0;
	if (!d)
		return false;
	stream->priv = d;
#ifdef USE_CODEC_VORBIS
	if (stream->codec->type == CODECTYPE_VORBIS)
	{
		rvorbis_info info;
		d->vorbis = rvorbis_stream_new();
		if (!d->vorbis)
			goto fail;
		do
		{
			if (!Music_Fill(stream) ||
			    rvorbis_stream_process(d->vorbis, NULL, NULL) < 0)
				goto fail;
		} while (!rvorbis_stream_info(d->vorbis, &info));
		rate = info.sample_rate;
		channels = info.channels;
	}
#endif
#ifdef USE_CODEC_FLAC
	if (stream->codec->type == CODECTYPE_FLAC)
	{
		const rflac_format_t *info;
		d->flac = rflac_new();
		if (!d->flac)
			goto fail;
		do
		{
			if (!Music_Fill(stream) ||
			    rflac_process(d->flac, NULL, NULL) == RFLAC_PROCESS_ERROR)
				goto fail;
			info = rflac_format(d->flac);
		} while (!info);
		rate = info->sample_rate;
		channels = info->channels;
	}
#endif
#ifdef USE_CODEC_MP3
	if (stream->codec->type == CODECTYPE_MP3)
	{
		size_t wrote = 0;
		int status;
		d->mp3 = rmp3_stream_new();
		if (!d->mp3 || !Music_Fill(stream))
			goto fail;
		rmp3_stream_set_gapless(d->mp3, 1);
		/* The first frame says what it is, and is played later. */
		while (!rmp3_stream_info(d->mp3, &channels, &rate))
		{
			status = Music_Mp3(stream, NULL, 0, &wrote);
			if (status == RMP3_STREAM_NEED_IN ? !Music_Fill(stream)
				: status != RMP3_STREAM_OK)
				goto fail;
		}
		if (Music_Rewind(stream) < 0)
			goto fail;
	}
#endif
	if (!rate || rate > INT_MAX || !channels || channels > 2)
		goto fail;
	stream->info.rate = rate;
	stream->info.channels = channels;
	stream->info.width = 4;	/* float: what the mixer works in */
	stream->info.bits = stream->info.width * 8;
	return true;

fail:
	Music_Free(stream);
	return false;
}

static int Music_Read(snd_stream_t *stream, int bytes, void *buffer)
{
	music_decoder_t *d = stream->priv;
	int stride = stream->info.channels * stream->info.width;
	int done = 0;
	while (bytes - done >= stride)
	{
		size_t frames = (bytes - done) / stride;
		size_t wrote = 0;
		void *out = (byte *)buffer + done;
		int status;
#ifdef USE_CODEC_VORBIS
		if (d->vorbis)
		{
			if (stream->info.width == 4)
				rvorbis_stream_set_out_f32(d->vorbis, out, frames);
			else
				rvorbis_stream_set_out_s16(d->vorbis, out, frames);
			status = rvorbis_stream_process(d->vorbis, NULL, &wrote);
			if (status == RVORBIS_STREAM_ERROR)
				return -1;
			done += wrote * stride;
			if (status != RVORBIS_STREAM_NEED_IN)
				break;
		}
#endif
#ifdef USE_CODEC_FLAC
		if (d->flac)
		{
			if (stream->info.width == 4)
				rflac_set_out_f32(d->flac, out, frames);
			else
				rflac_set_out_s16(d->flac, out, frames);
			status = rflac_process(d->flac, NULL, &wrote);
			if (status == RFLAC_PROCESS_ERROR)
				return -1;
			done += wrote * stride;
			if (status == RFLAC_PROCESS_END)
				break;
			/* Drain the current FLAC block before replacing input. */
			if (wrote)
				continue;
		}
#endif
#ifdef USE_CODEC_MP3
		if (d->mp3)
		{
			status = Music_Mp3(stream, out, frames, &wrote);
			if (status == RMP3_STREAM_ERROR)
				return -1;
			done += wrote * stride;
			if (status == RMP3_STREAM_END)
				break;
			if (status != RMP3_STREAM_NEED_IN)
				continue;
		}
#endif
		if (!Music_Fill(stream))
			break;
	}
	return done;
}

static int Music_Rewind(snd_stream_t *stream)
{
	music_decoder_t *d = stream->priv;
	long start = 0;
#ifdef USE_CODEC_MP3
	if (d->mp3)
		start = (long)rmp3_stream_rewind(d->mp3);
#endif
	if (FS_fseek(&stream->fh, start, SEEK_SET))
		return -1;
#ifdef USE_CODEC_VORBIS
	if (d->vorbis)
		rvorbis_stream_rewind(d->vorbis);
#endif
#ifdef USE_CODEC_FLAC
	if (d->flac)
		rflac_reset(d->flac);
#endif
	return Music_Fill(stream) ? 0 : -1;
}

static void Music_Close(snd_stream_t *stream)
{
	Music_Free(stream);
	S_CodecUtilClose(&stream);
}

static qboolean Music_Init(void)
{
	return true;
}

static void Music_Shutdown(void)
{
}

#ifdef USE_CODEC_VORBIS
snd_codec_t vorbis_codec =
{
	CODECTYPE_VORBIS, true, "ogg", Music_Init, Music_Shutdown,
	Music_Open, Music_Read, Music_Rewind, Music_Close, NULL
};
#endif

#ifdef USE_CODEC_FLAC
snd_codec_t flac_codec =
{
	CODECTYPE_FLAC, true, "flac", Music_Init, Music_Shutdown,
	Music_Open, Music_Read, Music_Rewind, Music_Close, NULL
};
#endif

#ifdef USE_CODEC_MP3
snd_codec_t mp3_codec =
{
	CODECTYPE_MP3, true, "mp3", Music_Init, Music_Shutdown,
	Music_Open, Music_Read, Music_Rewind, Music_Close, NULL
};
#endif
