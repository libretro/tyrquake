/*
Copyright (C) 2026 The libretro team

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
/* disc.c -- the image of a game's CD as a directory
 *
 * An ISO 9660 file system, in an image of its 2048 bytes a sector or of all
 * that a sector has (2352), alone or named by a .cue sheet; the sheet's
 * audio tracks, as WAV files in the game's directory; and what is packed in
 * the setup program on it: each file of the game a stream of its own, of
 * deflate (Wise's) or of LHA (Quake's own for DOS).  The large ones are not unpacked anywhere: a stream is gone
 * through once, and at every so many bytes it is noted how to go on from
 * there.  A read then unpacks from the last such place.
 *
 * The core sees it through its files: Disc_Init puts itself before the
 * frontend's.
 */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <compat/posix_string.h>
#include <compat/strl.h>
#include <encodings/crc32.h>
#include <encodings/deflate.h>
#include <file/file_path.h>
#include <retro_dirent.h>
#include <streams/file_stream.h>
#include <vfs/vfs_implementation.h>

#include "quakedef.h"
#include "console.h"
#include "disc.h"
#include "lha.h"

#define SECTOR      2048
#define RAW_SECTOR  2352
#define RAW_AT_ONCE 16
#define DISC_IMAGES 112		/* (a disc may have a file for each of 99 tracks) */
#define WAV_HEAD    52
#define DISC_FILES  16384
#define POINT_EVERY (512 * 1024)	/* bytes of a file from one to the next */
#define LHA_EVERY   (96 * 1024)		/* (these take less, and Quake's packs have
					 * many small files) */
#define WINDOW      32768
#define WHOLE       (4 * 1024 * 1024)	/* up to here a file is just unpacked */

typedef struct {
    int64_t out, bits;		/* so far of the file, and of the stream */
} point_t;

typedef struct {
    point_t *points;
    byte *windows;		/* what is before each */
    int count, room;
} index_t;

typedef struct {
    char *name;			/* small letters, '/' */
    unsigned hash;
    int image;
    qboolean packed;
    qboolean lha;		/* with that; its crc has 16 bits then */
    qboolean track;		/* a WAV file: its head is made up */
    qboolean emphasis;		/* with that: its treble is raised */
    int64_t offset, stored, size;
    uint32_t crc;
    index_t *index;		/* of a packed one, once it is read */
} disc_file_t;

static struct retro_vfs_interface inner, outer;
static struct retro_vfs_interface_info outer_info;
static qboolean disc_ready;

static char over[1024];		/* the directory beside the disc, or "" */

typedef struct {
    struct retro_vfs_file_handle *file;
    int64_t begin;		/* where in the file its first sector is */
    int sector, skip;		/* bytes of one, and what is before its data; */
} image_t;			/* sector 0: the file as it is */

static image_t images[DISC_IMAGES];
static byte *raw;		/* RAW_AT_ONCE sectors */
static int num_images;
static disc_file_t *files;
static int num_files;

/*
================
The names
================
*/
static unsigned
Disc_Clean(const char *in, char *out, size_t size)
{
    unsigned hash = 5381;
    size_t n = 0;

    while (*in && n + 1 < size) {
	char c = *in++;
	if (c == '\\')
	    c = '/';
	if (c >= 'A' && c <= 'Z')
	    c += 'a' - 'A';
	if (c == '/' && (!n || out[n - 1] == '/'))
	    continue;
	out[n++] = c;
    }
    while (n && out[n - 1] == '/')
	n--;
    out[n] = 0;
    for (n = 0; out[n]; n++)
	hash = hash * 33u + (byte)out[n];
    return hash;
}

static qboolean
Disc_IsPath(const char *path)
{
    return path && !strncmp(path, DISC_ROOT, sizeof(DISC_ROOT) - 1);
}

static disc_file_t *
Disc_Find(const char *path)
{
    char name[256];
    const unsigned hash = Disc_Clean(path, name, sizeof(name));
    int i;

    for (i = 0; i < num_files; i++)
	if (files[i].hash == hash && !strcmp(files[i].name, name))
	    return &files[i];
    return NULL;
}

static qboolean
Disc_IsDir(const char *path)
{
    char name[256];
    size_t len;
    int i;

    Disc_Clean(path, name, sizeof(name));
    len = strlen(name);
    for (i = 0; i < num_files; i++)
	if (!len || (!strncmp(files[i].name, name, len) && files[i].name[len] == '/'))
	    return true;
    return false;
}

/* A file of a game's own directory beside the disc goes before the disc's:
 * that is how what the game's makers brought out later gets in.  Null when
 * there is no such directory. */
static const char *
Disc_Over(const char *path, char *out, size_t size)
{
    while (*path == '/' || *path == '\\')
	path++;
    if (!over[0] || strstr(path, ".."))
	return NULL;
    if (strlcpy(out, over, size) >= size || strlcat(out, "/", size) >= size
	|| strlcat(out, path, size) >= size)
	return NULL;
    return out;
}

void
Disc_SetOver(const char *dir)
{
    strlcpy(over, dir, sizeof(over));
}

static disc_file_t *
Disc_Add(const char *path, int64_t offset, int64_t size)
{
    char name[256];
    disc_file_t *f;
    unsigned hash;

    if (num_files == DISC_FILES || Disc_Find(path))
	return NULL;
    hash = Disc_Clean(path, name, sizeof(name));
    if (!files)
	files = (disc_file_t *)malloc(DISC_FILES * sizeof(*files));
    if (!files || !name[0])
	return NULL;
    f = &files[num_files];
    memset(f, 0, sizeof(*f));
    f->name = strdup(name);
    if (!f->name)
	return NULL;
    f->hash = hash;
    f->image = num_images;
    f->offset = offset;
    f->size = f->stored = size;
    num_files++;
    return f;
}

qboolean
Disc_HasFile(const char *name)
{
    return Disc_Find(name) != NULL;
}

const char *
Disc_Game(int n)
{
    static char game[64];
    int i;

    for (i = 0; i < num_files; i++) {
	const char *slash = strchr(files[i].name, '/');
	if (slash && !strcmp(slash, "/liblist.gam") && slash - files[i].name < 64
	    && n-- == 0) {
	    strlcpy(game, files[i].name, (size_t)(slash - files[i].name) + 1);
	    return game;
	}
    }
    return NULL;
}

/*
================
Reading
================
*/
static int64_t
File_Read(struct retro_vfs_file_handle *f, void *out, int64_t at, int64_t size)
{
    int64_t got = 0;

    if (at < 0 || inner.seek(f, at, RETRO_VFS_SEEK_POSITION_START) < 0)
	return 0;
    while (got < size) {
	const int64_t n = inner.read(f, (byte *)out + got, (uint64_t)(size - got));
	if (n <= 0)
	    break;
	got += n;
    }
    return got;
}

static int64_t
Image_Read(int image, void *out, int64_t at, int64_t size)
{
    const image_t *m = &images[image];
    int64_t got = 0;

    if (at < 0)
	return 0;
    if (!m->sector)
	return File_Read(m->file, out, at, size);
    while (got < size) {
	const int64_t first = (at + got) / SECTOR;
	int skip = (int)((at + got) % SECTOR);
	int64_t n = (skip + size - got + SECTOR - 1) / SECTOR;
	int i;
	if (n > RAW_AT_ONCE)
	    n = RAW_AT_ONCE;
	n = File_Read(m->file, raw, m->begin + first * m->sector, n * m->sector)
	    / m->sector;
	if (n <= 0)
	    break;
	for (i = 0; i < n && got < size; i++, skip = 0) {
	    int64_t bytes = SECTOR - skip;
	    if (bytes > size - got)
		bytes = size - got;
	    memcpy((byte *)out + got, raw + i * m->sector + m->skip + skip, (size_t)bytes);
	    got += bytes;
	}
    }
    return got;
}

static void
Put32(byte *p, uint32_t v)
{
    p[0] = (byte)v;
    p[1] = (byte)(v >> 8);
    p[2] = (byte)(v >> 16);
    p[3] = (byte)(v >> 24);
}

/* An audio track: what a WAV file begins with, and then the disc's bytes */
static int64_t
Track_Read(const disc_file_t *f, byte *out, int64_t at, int64_t size)
{
    byte head[WAV_HEAD];
    int64_t n = 0;

    if (at < WAV_HEAD) {
	memcpy(head, "RIFF....WAVEfmt \20\0\0\0\1\0\2\0", 24);
	Put32(head + 4, (uint32_t)(f->size - 8));
	Put32(head + 24, 44100);
	Put32(head + 28, 44100 * 4);
	Put32(head + 32, 4 | 16 << 16);
	/* (a chunk that is ours, for snd_wave.c) */
	memcpy(head + 36, f->emphasis ? "emph\0\0\0\0data" : "none\0\0\0\0data", 12);
	Put32(head + 48, (uint32_t)(f->size - WAV_HEAD));
	n = WAV_HEAD - at < size ? WAV_HEAD - at : size;
	memcpy(out, head + at, (size_t)n);
    }
    if (n < size)
	n += Image_Read(f->image, out + n, f->offset + at + n - WAV_HEAD, size - n);
    return n;
}

typedef struct {
    disc_file_t *file;
    int64_t pos;
    byte *whole;		/* a small one that was packed */

    void *inflate;		/* a large one: how far it is unpacked */
    lha_t *lha;
    int64_t out, in;		/* in: what is to be read next */
    byte *input;
    int64_t given;		/* bytes of input it was given last */
    qboolean ended, blocks;	/* blocks: it is to stop at each */
} disc_handle_t;

#define INPUT 65536
#define SKIP  32768		/* behind it: what is unpacked and not wanted */

/* What is before a place in a file, for it to be gone on from there */
static size_t
Packed_Window(const disc_file_t *f)
{
    return f->lha ? LHA_WINDOW : WINDOW;
}

static uint32_t
Packed_Sum(const disc_file_t *f, uint32_t sum, const byte *data, size_t size)
{
    return f->lha ? Lha_Sum((uint16_t)sum, data, size) : encoding_crc32(sum, data, size);
}

static size_t
Packed_More(void *of, const uint8_t **data)
{
    disc_handle_t *h = (disc_handle_t *)of;
    int64_t n = h->file->offset + h->file->stored - h->in;

    if (n > INPUT)
	n = INPUT;
    if (n > 0)
	n = Image_Read(h->file->image, h->input, h->in, n);
    if (n <= 0)
	return 0;
    h->in += n;
    *data = h->input;
    return (size_t)n;
}

/* Unpacks up to size bytes from where it is */
static int64_t
Packed_Next(disc_handle_t *h, byte *out, int64_t size, int *how)
{
    const int64_t end = h->file->offset + h->file->stored;
    int64_t got = 0;

    *how = RDEFLATE_PROCESS_NEXT;
    if (h->lha) {
	size_t n;
	const lha_result_t r = Lha_Read(h->lha, out, (size_t)size, h->blocks, &n);
	if (r != LHA_OK)
	    *how = r == LHA_BLOCK ? RDEFLATE_PROCESS_BLOCK : RDEFLATE_PROCESS_ERROR;
	h->out += (int64_t)n;
	h->ended = h->out == h->file->size;
	return (int64_t)n;
    }
    rinflate_set_out(h->inflate, out, (size_t)size);
    while (got < size && !h->ended) {
	size_t used = 0, wrote = 0;
	*how = rinflate_process(h->inflate, &used, &wrote);
	got += (int64_t)wrote;
	if (*how == RDEFLATE_PROCESS_END)
	    h->ended = true;
	else if (*how == RDEFLATE_PROCESS_ERROR)
	    break;
	else if (*how == RDEFLATE_PROCESS_BLOCK)
	    break;
	else if (got < size) {
	    int64_t n = end - h->in;
	    if (n > INPUT)
		n = INPUT;
	    if (n <= 0 || (n = Image_Read(h->file->image, h->input, h->in, n)) <= 0) {
		*how = RDEFLATE_PROCESS_ERROR;
		break;
	    }
	    rinflate_set_in(h->inflate, h->input, (size_t)n);
	    h->in += n;
	    h->given = n;
	}
    }
    h->out += got;
    return got;
}

static qboolean
Packed_Begin(disc_handle_t *h, const point_t *p, const byte *window)
{
    const int64_t bits = p ? p->bits : 0;

    if (!h->input)
	h->input = (byte *)malloc(INPUT + SKIP);
    if (h->file->lha) {
	if (!h->lha)
	    h->lha = Lha_New();
	if (!h->lha || !h->input)
	    return false;
	h->in = h->file->offset + (bits >> 3);
	h->out = p ? p->out : 0;
	h->ended = false;
	Lha_Begin(h->lha, Packed_More, h, (int)(bits & 7), p ? window : NULL);
	return true;
    }
    if (!h->inflate)
	h->inflate = rinflate_new(-15);
    else
	rinflate_reset(h->inflate, -15);
    if (!h->inflate || !h->input)
	return false;
    if (p && p->out)
	rinflate_set_dictionary(h->inflate, window, WINDOW);
    if (bits & 7)
	rinflate_set_start_bit(h->inflate, (int)(bits & 7));
    rinflate_set_in(h->inflate, h->input, 0);
    h->in = h->file->offset + (bits >> 3);
    h->out = p ? p->out : 0;
    h->given = 0;
    h->ended = false;
    return true;
}

/* Goes through a file once, and notes the places to go on from.  Its sum is
 * checked on the way. */
static qboolean
Packed_Index(disc_handle_t *h)
{
    disc_file_t *f = h->file;
    index_t *ix = (index_t *)calloc(1, sizeof(*ix));
    const size_t room = WINDOW + 262144;
    const size_t window = Packed_Window(f);
    const int every = f->lha ? LHA_EVERY : POINT_EVERY;
    byte *buf = (byte *)malloc(room);
    size_t have = 0;		/* in buf, the last of it being the newest */
    uint32_t crc = 0;
    int how = 0;
    qboolean ok = ix && buf && Packed_Begin(h, NULL, NULL);

    if (ok) {
	ix->room = (int)(f->size / every) + 2;
	ix->points = (point_t *)malloc((size_t)ix->room * sizeof(point_t));
	ix->windows = (byte *)malloc((size_t)ix->room * window);
	ok = ix->points && ix->windows;
	h->blocks = true;
	if (!f->lha)
	    rinflate_set_stop_at_block(h->inflate, 1);
    }
    while (ok && !h->ended) {
	int64_t n;
	if (room - have < 65536) {
	    memmove(buf, buf + have - WINDOW, WINDOW);
	    have = WINDOW;
	}
	n = (int64_t)(room - have);
	if (f->lha && n > f->size - h->out)
	    n = f->size - h->out;	/* (it does not say where it ends) */
	n = Packed_Next(h, buf + have, n, &how);
	if (how == RDEFLATE_PROCESS_ERROR || h->out > f->size) {
	    ok = false;
	    break;
	}
	crc = Packed_Sum(f, crc, buf + have, (size_t)n);
	have += (size_t)n;
	if (how == RDEFLATE_PROCESS_BLOCK && have >= WINDOW && ix->count < ix->room
	    && h->out >= (ix->count ? ix->points[ix->count - 1].out : 0) + every) {
	    point_t *p = &ix->points[ix->count];
	    p->out = h->out;
	    /* (told from the start of the input it has) */
	    p->bits = f->lha ? Lha_Tell(h->lha) : (h->in - f->offset - h->given) * 8
		+ (int64_t)rinflate_tell_bits(h->inflate);
	    memcpy(ix->windows + (size_t)ix->count * window, buf + have - window, window);
	    ix->count++;
	}
    }
    free(buf);
    if (ok && (h->out != f->size || crc != f->crc))
	ok = false;
    if (!ok) {
	Con_Printf("%s: the disc is damaged there\n", f->name);
	if (ix) {
	    free(ix->points);
	    free(ix->windows);
	}
	free(ix);
	return false;
    }
    h->blocks = false;
    if (!f->lha)
	rinflate_set_stop_at_block(h->inflate, 0);
    f->index = ix;
    return true;
}

static int64_t
Packed_Read(disc_handle_t *h, byte *out, int64_t at, int64_t size)
{
    const index_t *ix = h->file->index;
    int low = -1, high = ix->count - 1;
    int64_t got;
    int how;

    while (low < high) {	/* the last place not behind it */
	const int mid = (low + high + 1) / 2;
	if (ix->points[mid].out <= at)
	    low = mid;
	else
	    high = mid - 1;
    }
    if ((!h->inflate && !h->lha) || h->out > at || (low >= 0 && ix->points[low].out > h->out)) {
	if (!Packed_Begin(h, low >= 0 ? &ix->points[low] : NULL,
			  low >= 0 ? ix->windows + (size_t)low * Packed_Window(h->file) : NULL))
	    return 0;
    }
    while (h->out < at) {
	int64_t n = at - h->out;
	if (n > SKIP)
	    n = SKIP;
	if (Packed_Next(h, h->input + INPUT, n, &how) != n)
	    return 0;
    }
    got = Packed_Next(h, out, size, &how);
    return got;
}

/*
================
As files of the core's
================
*/
static struct retro_vfs_file_handle *
Disc_Wrap(void *p)
{
    return (struct retro_vfs_file_handle *)p;
}

/* Every handle given out is one of these: of a disc's file or around one
 * of the frontend's. */
typedef struct {
    struct retro_vfs_file_handle *theirs;
    disc_handle_t ours;
} handle_t;

static handle_t *Disc_Of(struct retro_vfs_file_handle *s) { return (handle_t *)(void *)s; }

static int RETRO_CALLCONV
Disc_Close(struct retro_vfs_file_handle *stream)
{
    handle_t *h = Disc_Of(stream);
    int r = 0;

    if (!h)
	return -1;
    if (h->theirs)
	r = inner.close(h->theirs);
    if (h->ours.inflate)
	rinflate_free(h->ours.inflate);
    Lha_Free(h->ours.lha);
    free(h->ours.input);
    free(h->ours.whole);
    free(h);
    return r;
}

static struct retro_vfs_file_handle * RETRO_CALLCONV
Disc_Open(const char *path, unsigned mode, unsigned hints)
{
    handle_t *h = (handle_t *)calloc(1, sizeof(*h));
    disc_file_t *f;
    char real[1280];

    if (!h)
	return NULL;
    if (Disc_IsPath(path) && !(mode & RETRO_VFS_FILE_ACCESS_WRITE)
	&& Disc_Over(path + sizeof(DISC_ROOT) - 1, real, sizeof(real))) {
	h->theirs = inner.open(real, mode, hints);
	if (h->theirs)
	    return Disc_Wrap(h);
    }
    if (!Disc_IsPath(path)) {
	h->theirs = inner.open(path, mode, hints);
	if (!h->theirs) {
	    free(h);
	    return NULL;
	}
	return Disc_Wrap(h);
    }
    f = Disc_Find(path + sizeof(DISC_ROOT) - 1);
    if (!f || (mode & RETRO_VFS_FILE_ACCESS_WRITE)) {
	free(h);
	return NULL;
    }
    h->ours.file = f;
    if (f->packed && f->size <= WHOLE) {
	int how;
	h->ours.whole = (byte *)malloc((size_t)f->size + 1);
	if (!h->ours.whole || !Packed_Begin(&h->ours, NULL, NULL)
	    || Packed_Next(&h->ours, h->ours.whole, f->size, &how) != f->size
	    || Packed_Sum(f, 0, h->ours.whole, (size_t)f->size) != f->crc) {
	    Con_Printf("%s: the disc is damaged there\n", f->name);
	    Disc_Close(Disc_Wrap(h));
	    return NULL;
	}
    } else if (f->packed && !f->index && !Packed_Index(&h->ours)) {
	Disc_Close(Disc_Wrap(h));
	return NULL;
    }
    return Disc_Wrap(h);
}

static const char * RETRO_CALLCONV
Disc_GetPath(struct retro_vfs_file_handle *stream)
{
    handle_t *h = Disc_Of(stream);
    return h->theirs ? inner.get_path(h->theirs) : h->ours.file->name;
}

static int64_t RETRO_CALLCONV
Disc_Size(struct retro_vfs_file_handle *stream)
{
    handle_t *h = Disc_Of(stream);
    return h->theirs ? inner.size(h->theirs) : h->ours.file->size;
}

static int64_t RETRO_CALLCONV
Disc_Tell(struct retro_vfs_file_handle *stream)
{
    handle_t *h = Disc_Of(stream);
    return h->theirs ? inner.tell(h->theirs) : h->ours.pos;
}

static int64_t RETRO_CALLCONV
Disc_Seek(struct retro_vfs_file_handle *stream, int64_t offset, int from)
{
    handle_t *h = Disc_Of(stream);
    int64_t to;

    if (h->theirs)
	return inner.seek(h->theirs, offset, from);
    to = offset + (from == RETRO_VFS_SEEK_POSITION_CURRENT ? h->ours.pos
		   : from == RETRO_VFS_SEEK_POSITION_END ? h->ours.file->size : 0);
    if (to < 0)
	return -1;
    h->ours.pos = to;
    return to;
}

static int64_t RETRO_CALLCONV
Disc_Read(struct retro_vfs_file_handle *stream, void *out, uint64_t len)
{
    handle_t *h = Disc_Of(stream);
    disc_handle_t *o = &h->ours;
    int64_t n;

    if (h->theirs)
	return inner.read(h->theirs, out, len);
    n = o->file->size - o->pos;
    if (n <= 0)
	return 0;
    if ((uint64_t)n > len)
	n = (int64_t)len;
    if (o->whole)
	memcpy(out, o->whole + o->pos, (size_t)n);
    else if (o->file->packed)
	n = Packed_Read(o, (byte *)out, o->pos, n);
    else if (o->file->track)
	n = Track_Read(o->file, (byte *)out, o->pos, n);
    else
	n = Image_Read(o->file->image, out, o->file->offset + o->pos, n);
    o->pos += n;
    return n;
}

static int64_t RETRO_CALLCONV
Disc_Write(struct retro_vfs_file_handle *stream, const void *s, uint64_t len)
{
    handle_t *h = Disc_Of(stream);
    return h->theirs ? inner.write(h->theirs, s, len) : -1;
}

static int RETRO_CALLCONV
Disc_Flush(struct retro_vfs_file_handle *stream)
{
    handle_t *h = Disc_Of(stream);
    return h->theirs ? inner.flush(h->theirs) : 0;
}

static int64_t RETRO_CALLCONV
Disc_Truncate(struct retro_vfs_file_handle *stream, int64_t length)
{
    handle_t *h = Disc_Of(stream);
    return h->theirs ? inner.truncate(h->theirs, length) : -1;
}

static int RETRO_CALLCONV
Disc_Remove(const char *path)
{
    return Disc_IsPath(path) ? -1 : inner.remove(path);
}

static int RETRO_CALLCONV
Disc_Rename(const char *from, const char *to)
{
    return Disc_IsPath(from) || Disc_IsPath(to) ? -1 : inner.rename(from, to);
}

static int RETRO_CALLCONV
Disc_Stat(const char *path, int32_t *size)
{
    const disc_file_t *f;
    char real[1280];

    if (!Disc_IsPath(path))
	return inner.stat(path, size);
    path += sizeof(DISC_ROOT) - 1;
    if (Disc_Over(path, real, sizeof(real))) {
	const int found = inner.stat(real, size);
	if (found & RETRO_VFS_STAT_IS_VALID)
	    return found;
    }
    f = Disc_Find(path);
    if (size)
	*size = f ? (int32_t)f->size : 0;
    return f ? RETRO_VFS_STAT_IS_VALID : Disc_IsDir(path)
	? RETRO_VFS_STAT_IS_VALID | RETRO_VFS_STAT_IS_DIRECTORY : 0;
}

static int RETRO_CALLCONV
Disc_Mkdir(const char *dir)
{
    return Disc_IsPath(dir) ? -1 : inner.mkdir(dir);
}

typedef struct {
    struct retro_vfs_dir_handle *theirs;
    char dir[256], name[256];
    int next;
    qboolean isdir;
} dir_t;

static struct retro_vfs_dir_handle * RETRO_CALLCONV
Disc_Opendir(const char *path, bool hidden)
{
    dir_t *d = (dir_t *)calloc(1, sizeof(*d));

    if (!d)
	return NULL;
    if (!Disc_IsPath(path)) {
	d->theirs = inner.opendir(path, hidden);
	if (!d->theirs) {
	    free(d);
	    return NULL;
	}
    } else {
	Disc_Clean(path + sizeof(DISC_ROOT) - 1, d->dir, sizeof(d->dir));
	if (!Disc_IsDir(d->dir)) {
	    free(d);
	    return NULL;
	}
    }
    return (struct retro_vfs_dir_handle *)(void *)d;
}

/* (a directory in it is told of once for each file it has: nobody here
 * minds) */
static bool RETRO_CALLCONV
Disc_Readdir(struct retro_vfs_dir_handle *stream)
{
    dir_t *d = (dir_t *)(void *)stream;
    const size_t len = strlen(d->dir);

    if (d->theirs)
	return inner.readdir(d->theirs);
    while (d->next < num_files) {
	const char *n = files[d->next++].name, *slash;
	if (len && (strncmp(n, d->dir, len) || n[len] != '/'))
	    continue;
	n += len ? len + 1 : 0;
	slash = strchr(n, '/');
	d->isdir = slash != NULL;
	strlcpy(d->name, n, slash ? (size_t)(slash - n) + 1 : sizeof(d->name));
	return true;
    }
    return false;
}

static const char * RETRO_CALLCONV
Disc_DirentName(struct retro_vfs_dir_handle *stream)
{
    dir_t *d = (dir_t *)(void *)stream;
    return d->theirs ? inner.dirent_get_name(d->theirs) : d->name;
}

static bool RETRO_CALLCONV
Disc_DirentIsDir(struct retro_vfs_dir_handle *stream)
{
    dir_t *d = (dir_t *)(void *)stream;
    return d->theirs ? inner.dirent_is_dir(d->theirs) : d->isdir != 0;
}

static int RETRO_CALLCONV
Disc_Closedir(struct retro_vfs_dir_handle *stream)
{
    dir_t *d = (dir_t *)(void *)stream;
    const int r = d->theirs ? inner.closedir(d->theirs) : 0;
    free(d);
    return r;
}

void
Disc_Init(const struct retro_vfs_interface_info *frontend)
{
    if (disc_ready)
	return;
    if (frontend && frontend->iface && frontend->required_interface_version >= 3)
	inner = *frontend->iface;
    else {
	memset(&inner, 0, sizeof(inner));
	inner.get_path = (retro_vfs_get_path_t)retro_vfs_file_get_path_impl;
	inner.open = (retro_vfs_open_t)retro_vfs_file_open_impl;
	inner.close = (retro_vfs_close_t)retro_vfs_file_close_impl;
	inner.size = (retro_vfs_size_t)retro_vfs_file_size_impl;
	inner.tell = (retro_vfs_tell_t)retro_vfs_file_tell_impl;
	inner.seek = (retro_vfs_seek_t)retro_vfs_file_seek_impl;
	inner.read = (retro_vfs_read_t)retro_vfs_file_read_impl;
	inner.write = (retro_vfs_write_t)retro_vfs_file_write_impl;
	inner.flush = (retro_vfs_flush_t)retro_vfs_file_flush_impl;
	inner.truncate = (retro_vfs_truncate_t)retro_vfs_file_truncate_impl;
	inner.remove = retro_vfs_file_remove_impl;
	inner.rename = retro_vfs_file_rename_impl;
	inner.stat = retro_vfs_stat_impl;
	inner.mkdir = retro_vfs_mkdir_impl;
	inner.opendir = (retro_vfs_opendir_t)retro_vfs_opendir_impl;
	inner.readdir = (retro_vfs_readdir_t)retro_vfs_readdir_impl;
	inner.dirent_get_name = (retro_vfs_dirent_get_name_t)retro_vfs_dirent_get_name_impl;
	inner.dirent_is_dir = (retro_vfs_dirent_is_dir_t)retro_vfs_dirent_is_dir_impl;
	inner.closedir = (retro_vfs_closedir_t)retro_vfs_closedir_impl;
    }
    memset(&outer, 0, sizeof(outer));
    outer.get_path = Disc_GetPath;
    outer.open = Disc_Open;
    outer.close = Disc_Close;
    outer.size = Disc_Size;
    outer.tell = Disc_Tell;
    outer.seek = Disc_Seek;
    outer.read = Disc_Read;
    outer.write = Disc_Write;
    outer.flush = Disc_Flush;
    outer.truncate = Disc_Truncate;
    outer.remove = Disc_Remove;
    outer.rename = Disc_Rename;
    outer.stat = Disc_Stat;
    outer.mkdir = Disc_Mkdir;
    outer.opendir = Disc_Opendir;
    outer.readdir = Disc_Readdir;
    outer.dirent_get_name = Disc_DirentName;
    outer.dirent_is_dir = Disc_DirentIsDir;
    outer.closedir = Disc_Closedir;
    outer_info.required_interface_version = 3;
    outer_info.iface = &outer;
    filestream_vfs_init(&outer_info);
    dirent_vfs_init(&outer_info);
    path_vfs_init(&outer_info);
    disc_ready = true;
}

void
Disc_Shutdown(void)
{
    struct retro_vfs_interface_info none;
    int i;

    if (!disc_ready)
	return;
    for (i = 0; i < num_files; i++) {
	free(files[i].name);
	if (files[i].index) {
	    free(files[i].index->points);
	    free(files[i].index->windows);
	    free(files[i].index);
	}
    }
    free(files);
    files = NULL;
    num_files = 0;
    while (num_images)
	inner.close(images[--num_images].file);
    free(raw);
    raw = NULL;
    none.required_interface_version = 0;
    none.iface = NULL;
    filestream_vfs_init(&none);
    dirent_vfs_init(&none);
    path_vfs_init(&none);
    disc_ready = false;
}

/*
================
The setup program

Behind the program itself: pictures, a script and the files, all deflate
streams with their sum after them.  The script says which file is where,
as "%MAINDIR%\valve\pak0.pak", and which are just copied from the disc.
================
*/
static uint32_t
Le32(const byte *p)
{
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

/* One small stream out of what is in memory.  Gives its end behind the sum,
 * 0 if it is none. */
static size_t
Wise_Stream(const byte *in, size_t size, byte *out, size_t room, size_t *length)
{
    void *z = rinflate_new(-15);
    size_t used = 0, wrote = 0;
    int how;

    if (!z)
	return 0;
    rinflate_set_in(z, in, size);
    rinflate_set_out(z, out, room);
    how = rinflate_process(z, &used, &wrote);
    /* ("used" has what it looked ahead in it) */
    used = (size_t)((rinflate_tell_bits(z) + 7) >> 3);
    rinflate_free(z);
    if (how != RDEFLATE_PROCESS_END || wrote < 16 || used + 4 > size
	|| encoding_crc32(0, out, wrote) != Le32(in + used))
	return 0;
    *length = wrote;
    return used + 4;
}

#define WISE_HEAD   (1024 * 1024)
#define WISE_ROOM   (1024 * 1024)
#define MAINDIR     "%maindir%\\"

typedef struct { uint32_t start, end, size, crc; } wise_file_t;

/* What stands before a file's name in the script */
static qboolean
Wise_File(const byte *script, size_t name, int64_t limit, wise_file_t *f)
{
    const byte *p = script + name - 43;
    int i;

    if (name < 43 || p[0] || p[1] != 0x80 || p[2])
	return false;
    f->start = Le32(p + 3);
    f->end = Le32(p + 7);
    f->size = Le32(p + 15);
    f->crc = Le32(p + 39);
    for (i = 19; i < 39; i++)
	if (p[i])
	    return false;
    return f->size && f->end > f->start + 4 && (int64_t)f->end < limit;
}

/* The next name from "at" on that is of the game's directory, 0: none */
static size_t
Wise_Next(const char *s, size_t size, size_t at)
{
    for (; at + sizeof(MAINDIR) < size; at++)
	if (s[at] == '%' && !strncasecmp(s + at, MAINDIR, sizeof(MAINDIR) - 1))
	    return at;
    return 0;
}

static void
Wise_Mount(int64_t offset, int64_t size)
{
    byte *head = (byte *)malloc(WISE_HEAD), *out = (byte *)malloc(WISE_ROOM);
    byte *script = NULL;
    size_t have, at, end = 0, n, length = 0, scriptsize = 0, base[16];
    int64_t files_at = -1;
    wise_file_t least, f;
    int i, num = 0;

    if (!head || !out)
	goto done;
    have = (size_t)Image_Read(num_images, head, offset, size < WISE_HEAD ? size : WISE_HEAD);
    if (have < 4096 || head[0] != 'M' || head[1] != 'Z')
	goto done;
    at = Le32(head + 60);
    if (at > have - 512 || Le32(head + at) != 0x4550)
	goto done;
    n = head[at + 6];
    at += 24 + (size_t)(head[at + 20] | (head[at + 21] << 8));
    for (; n && at + 40 <= have; n--, at += 40)
	if ((size_t)Le32(head + at + 16) + Le32(head + at + 20) > end)
	    end = (size_t)Le32(head + at + 16) + Le32(head + at + 20);
    if (end >= have)
	goto done;
    /* (the length of what is before the first is not told where all the
     * versions have it) */
    for (at = end; at < end + 1024 && at < have; at++) {
	n = Wise_Stream(head + at, have - at, out, WISE_ROOM, &length);
	if (n)
	    break;
    }
    if (at >= end + 1024 || at >= have)
	goto done;
    for (i = 0; i < 16 && n; i++) {
	base[num++] = at;
	if (i == 1) {
	    script = (byte *)malloc(length + 1);
	    if (!script)
		goto done;
	    memcpy(script, out, length);
	    script[length] = 0;
	    scriptsize = length;
	}
	at += n;
	n = at < have ? Wise_Stream(head + at, have - at, out, WISE_ROOM, &length) : 0;
    }
    if (at < have && num < 16)
	base[num++] = at;
    if (!script)
	goto done;

    /* What the files' places are counted from: one of the streams in front
     * is the first of them.  The smallest file tells. */
    memset(&least, 0, sizeof(least));
    for (at = 0; (at = Wise_Next((char *)script, scriptsize, at)) != 0; at++)
	if (Wise_File(script, at, size, &f) && f.size >= 16
	    && (!least.size || f.size < least.size))
	    least = f;
    for (i = 0; i < num && least.size && files_at < 0; i++) {
	const int64_t bytes = least.end - least.start;
	if (bytes > WISE_HEAD || Image_Read(num_images, head, offset
		+ (int64_t)base[i] + least.start, bytes) != bytes)
	    continue;
	if (Wise_Stream(head, (size_t)bytes, out, WISE_ROOM, &length)
	    && length == least.size)
	    files_at = offset + (int64_t)base[i];
    }
    if (files_at < 0)
	goto done;

    for (at = 0; (at = Wise_Next((char *)script, scriptsize, at)) != 0; at++) {
	const char *name = (char *)script + at + sizeof(MAINDIR) - 1;
	if (Wise_File(script, at, size, &f)) {
	    disc_file_t *d = Disc_Add(name, files_at + f.start, f.size);
	    if (d) {
		d->packed = true;
		d->stored = f.end - f.start;
		d->crc = f.crc;
	    }
	} else {
	    const char *from = name + strlen(name) + 1;
	    int skip;
	    for (skip = 0; skip < 4 && !*from; skip++)
		from++;
	    if (from + 8 < (char *)script + scriptsize && !strncasecmp(from, "%inst%\\", 7)) {
		char path[256];
		disc_file_t *there;
		snprintf(path, sizeof(path), "/%d/%s", num_images, from + 7);
		there = Disc_Find(path);
		if (there)
		    Disc_Add(name, there->offset, there->size);
	    }
	}
    }
done:
    free(head);
    free(out);
    free(script);
}

/*
================
Quake's own setup program, for DOS

"deice" joins the parts of the game that are named resource.1 and so on (a
CD has one) to a program that LHA made: what unpacks, and behind it a file
after the other, each with a head of its own.  Heads of the levels 0 and 1.
================
*/
#define LHA_FIRST 65536		/* the unpacking program is not longer */

static qboolean
Lha_Head(const byte *p, size_t size)
{
    size_t i;
    byte sum = 0;

    if (size < 24 || p[2] != '-' || p[3] != 'l' || p[4] != 'h' || p[6] != '-'
	|| p[0] < 22 || (size_t)p[0] + 2 > size || p[20] > 1 || p[21] + 22 > p[0])
	return false;
    for (i = 2; i < (size_t)p[0] + 2; i++)
	sum = (byte)(sum + p[i]);
    return sum == p[1];
}

static void
Lha_Mount(int64_t offset, int64_t size)
{
    byte head[258], *start = (byte *)malloc(LHA_FIRST);
    int64_t at = 0, have = 0;

    if (start)
	have = Image_Read(num_images, start, offset, size < LHA_FIRST ? size : LHA_FIRST);
    if (have > 2 && start[0] == 'M' && start[1] == 'Z')
	while (at < have && !Lha_Head(start + at, (size_t)(have - at)))
	    at++;
    free(start);
    if (at >= have)
	return;
    while (at < size) {
	const int64_t n = size - at < (int64_t)sizeof(head) ? size - at : (int64_t)sizeof(head);
	int64_t stored, data;
	char name[256];
	disc_file_t *f;
	memset(head, 0, sizeof(head));
	if (Image_Read(num_images, head, offset + at, n) != n || !Lha_Head(head, (size_t)n))
	    break;
	stored = Le32(head + 7);
	data = at + 2 + head[0];
	if (stored > size - data)
	    break;
	at = data + stored;
	memcpy(name, head + 22, head[21]);
	name[head[21]] = 0;
	if (head[20]) {		/* heads that go on, and count as stored */
	    byte more[2];
	    int next = head[head[0]] | head[head[0] + 1] << 8;
	    while (next > 2 && next <= stored
		   && Image_Read(num_images, more, offset + data + next - 2, 2) == 2) {
		data += next;
		stored -= next;
		next = more[0] | more[1] << 8;
	    }
	    if (next)
		continue;
	}
	if ((head[5] != '5' && (head[5] != '0' || stored != Le32(head + 11)))
	    || (!strchr(name, '\\') && !strchr(name, '/')))
	    continue;		/* (what is for DOS is not in a directory) */
	f = Disc_Add(name, offset + data, Le32(head + 11));
	if (f && head[5] == '5') {
	    f->packed = f->lha = true;
	    f->stored = stored;
	    f->crc = head[22 + head[21]] | (uint32_t)head[23 + head[21]] << 8;
	}
    }
}

/*
================
The disc
================
*/
static void
Iso_Directory(const char *path, uint32_t sector, uint32_t size, int depth)
{
    byte *dir;
    uint32_t at = 0;

    if (depth > 8 || !size || size > 4 * 1024 * 1024)
	return;
    dir = (byte *)malloc(size);
    if (dir && Image_Read(num_images, dir, (int64_t)sector * SECTOR, size) == size)
	while (at + 34 < size) {
	    const uint32_t len = dir[at], n = dir[at + 32];
	    char name[256];
	    size_t k;
	    if (!len) {		/* the rest of a sector is left empty */
		at = (at + SECTOR) & ~(uint32_t)(SECTOR - 1);
		continue;
	    }
	    if (len < 34 || at + len > size || n > len - 33)
		break;
	    k = strlcpy(name, path, sizeof(name));
	    if (n > 1 && k + n + 2 < sizeof(name)) {
		name[k++] = '/';
		memcpy(name + k, dir + at + 33, n);
		name[k + n] = 0;
		if (strchr(name + k, ';'))
		    *strchr(name + k, ';') = 0;
		k = strlen(name);
		if (k && name[k - 1] == '.')
		    name[k - 1] = 0;
		if (dir[at + 25] & 2)
		    Iso_Directory(name, Le32(dir + at + 2), Le32(dir + at + 10), depth + 1);
		else
		    Disc_Add(name, (int64_t)Le32(dir + at + 2) * SECTOR, Le32(dir + at + 10));
	    }
	    at += len;
	}
    free(dir);
}

/* A track of a .cue sheet */
typedef struct {
    int number;
    qboolean audio;
    int sector;
    int image;			/* the file it is in */
    char ext[5];		/* that is a sound file by itself: which kind */
    qboolean emphasis;
    int64_t begin, end;		/* bytes in it */
} track_t;

#define MAX_TRACKS 99

/* Where the data of a sector is: by what the sector says, or as told */
static void
Image_Sectors(image_t *m, int64_t begin, int sector)
{
    static const byte sync[12] = {
	0, 255, 255, 255, 255, 255, 255, 255, 255, 255, 255, 0
    };
    byte head[16];

    m->begin = begin;
    m->sector = sector;
    m->skip = 0;
    if (File_Read(m->file, head, begin, sizeof(head)) == sizeof(head)
	&& !memcmp(head, sync, sizeof(sync))) {
	m->sector = RAW_SECTOR;
	m->skip = head[15] == 2 ? 24 : 16;
    } else if (sector == 2336)
	m->skip = 8;
    if (m->sector == SECTOR && !begin)
	m->sector = 0;
}

static qboolean
Image_Open(const char *path)
{
    if (num_images == DISC_IMAGES)
	return false;
    if (!raw)
	raw = (byte *)malloc(RAW_AT_ONCE * RAW_SECTOR);
    if (!raw)
	return false;
    memset(&images[num_images], 0, sizeof(images[0]));
    images[num_images].file = inner.open(path, RETRO_VFS_FILE_ACCESS_READ,
					 RETRO_VFS_FILE_ACCESS_HINT_NONE);
    return images[num_images].file != NULL;
}

/* A word of a line, or what is between its quotes */
static const char *
Cue_Word(const char *s, char *word, size_t size)
{
    size_t n = 0;
    const char *end;

    while (*s == ' ' || *s == '\t')
	s++;
    end = *s == '"' ? strchr(++s, '"') : NULL;
    while (*s && (end ? s < end : *s != ' ' && *s != '\t')) {
	if (n + 1 < size)
	    word[n++] = *s;
	s++;
    }
    word[n] = 0;
    return end ? end + 1 : s;
}

/* Reads a sheet, and opens the files that it names: images, from
 * num_images on, which they are not yet counted among.  How many tracks;
 * *opened: how many files. */
static int
Cue_Read(const char *path, track_t *tracks, int *opened)
{
    struct retro_vfs_file_handle *f;
    char *text, *line, *next, *slash;
    char word[32], name[1024], file[2048];
    const char *rest;
    int count = 0, m, s, fr, index, i;
    const int first = num_images;
    qboolean usable = false;
    char ext[5];
    int64_t size, length = 0, at = 0, from = 0;
    track_t *t = NULL;

    *opened = 0;
    f = inner.open(path, RETRO_VFS_FILE_ACCESS_READ, RETRO_VFS_FILE_ACCESS_HINT_NONE);
    if (!f)
	return 0;
    size = inner.size(f);
    text = size > 0 && size < 256 * 1024 ? (char *)malloc((size_t)size + 1) : NULL;
    if (text)
	text[File_Read(f, text, 0, size)] = 0;
    inner.close(f);
    ext[0] = 0;
    for (line = text; line && *line; line = next) {
	next = line + strcspn(line, "\r\n");
	while (*next == '\r' || *next == '\n')
	    *next++ = 0;
	if (!strncmp(line, "\357\273\277", 3))	/* (a mark some editors make) */
	    line += 3;
	rest = Cue_Word(line, word, sizeof(word));
	if (!strcasecmp(word, "FILE")) {
	    t = NULL;
	    rest = Cue_Word(rest, name, sizeof(name));
	    Cue_Word(rest, word, sizeof(word));
	    /* beside the sheet, whatever directory it was once in */
	    for (slash = name; *slash; slash++)
		if (*slash == '\\')
		    *slash = '/';
	    slash = strrchr(name, '/');
	    fill_pathname_basedir(file, path, sizeof(file));
	    strlcat(file, slash ? slash + 1 : name, sizeof(file));
	    num_images = first + *opened;
	    usable = Image_Open(file);
	    num_images = first;
	    if (!usable) {
		Con_Printf("%s: not found\n", file);
		continue;
	    }
	    length = inner.size(images[first + *opened].file);
	    ++*opened;
	    strlcpy(ext, path_get_extension(name), sizeof(ext));
	    for (i = 0; ext[i]; i++)
		if (ext[i] >= 'A' && ext[i] <= 'Z')
		    ext[i] += 'a' - 'A';
	    if (!strcasecmp(word, "BINARY"))
		ext[0] = 0;
	    else if (strcmp(ext, "wav") && strcmp(ext, "ogg") && strcmp(ext, "mp3")
		     && strcmp(ext, "flac"))
		usable = false;
	    at = from = 0;
	} else if (!strcasecmp(word, "TRACK") && usable && count < MAX_TRACKS) {
	    t = &tracks[count++];
	    memset(t, 0, sizeof(*t));
	    rest = Cue_Word(rest, word, sizeof(word));
	    t->number = atoi(word);
	    Cue_Word(rest, word, sizeof(word));
	    t->audio = !strcasecmp(word, "AUDIO");
	    t->sector = RAW_SECTOR;
	    if (!t->audio && strchr(word, '/'))
		t->sector = atoi(strchr(word, '/') + 1);
	    if (t->sector < SECTOR || t->sector > RAW_SECTOR)
		t->sector = RAW_SECTOR;
	    t->image = first + *opened - 1;
	    t->begin = -1;
	    strlcpy(t->ext, ext, sizeof(t->ext));
	} else if (!strcasecmp(word, "FLAGS") && t) {
	    while (*rest) {
		rest = Cue_Word(rest, word, sizeof(word));
		if (!strcasecmp(word, "PRE"))
		    t->emphasis = true;
	    }
	} else if (!strcasecmp(word, "INDEX") && t
		   && sscanf(rest, "%d %d:%d:%d", &index, &m, &s, &fr) == 4
		   && m >= 0 && m < 1000 && s >= 0 && s < 60 && fr >= 0 && fr < 75) {
	    const int64_t frame = (m * 60 + s) * 75 + fr;
	    const track_t *was = t > tracks && t[-1].image == t->image ? t - 1 : NULL;
	    if (t->begin >= 0 || frame < from)
		continue;
	    /* (up to here the sectors are as long as the last track's) */
	    at += (frame - from) * (was && !was->end ? was->sector : t->sector);
	    from = frame;
	    for (i = (int)(t - tracks) - 1; i >= 0 && tracks[i].image == t->image
		 && !tracks[i].end; i--)
		tracks[i].end = at < length ? at : length;
	    if (index == 1)
		t->begin = at;
	}
    }
    free(text);
    for (i = 0; i < count; i++) {
	if (!tracks[i].end)
	    tracks[i].end = inner.size(images[tracks[i].image].file);
	if (tracks[i].begin < 0 || tracks[i].begin >= tracks[i].end)
	    tracks[i].number = 0;
    }
    return count;
}

/* Which tracks were recorded with their treble raised, for the player to
 * lower it.  The disc says so beside the sound, and a sheet seldom hands it
 * on: so what cdrdao wrote of the disc is asked too, the .toc beside the
 * sheet; and Quake's CD is known by where its tracks are. */
static void
Cue_Emphasis(const char *path, track_t *tracks, int count)
{
    char file[2048], word[32];
    struct retro_vfs_file_handle *f;
    char *text, *line, *next;
    int64_t size;
    int n = -1, i;

    if (count == 11 && tracks[1].audio && tracks[1].image == tracks[10].image
	&& tracks[2].begin - tracks[1].begin == 23145 * RAW_SECTOR
	&& tracks[10].begin - tracks[1].begin == 241535 * RAW_SECTOR)
	for (i = 1; i < count; i++)
	    tracks[i].emphasis = true;
    strlcpy(file, path, sizeof(file));
    path_remove_extension(file);
    strlcat(file, ".toc", sizeof(file));
    f = inner.open(file, RETRO_VFS_FILE_ACCESS_READ, RETRO_VFS_FILE_ACCESS_HINT_NONE);
    if (!f)
	return;
    size = inner.size(f);
    text = size > 0 && size < 256 * 1024 ? (char *)malloc((size_t)size + 1) : NULL;
    if (text)
	text[File_Read(f, text, 0, size)] = 0;
    inner.close(f);
    for (line = text; line && *line; line = next) {
	next = line + strcspn(line, "\r\n");
	while (*next == '\r' || *next == '\n')
	    *next++ = 0;
	Cue_Word(line, word, sizeof(word));
	if (!strcmp(word, "TRACK"))
	    n++;
	else if (!strcmp(word, "PRE_EMPHASIS") && n >= 0 && n < count && tracks[n].audio)
	    tracks[n].emphasis = true;
    }
    free(text);
}

/* The sheet's music, where a game looks for it: track02.wav */
static void
Disc_AddTracks(const char *game, const track_t *tracks, int count)
{
    char name[128];
    disc_file_t *f;
    int i;

    for (i = 0; i < count; i++) {
	const track_t *t = &tracks[i];
	if (!t->audio || t->number < 1 || t->number > 99
	    || t->end - t->begin > 0x7fffff00 || images[t->image].sector)
	    continue;
	snprintf(name, sizeof(name), "%s/music/track%02d.%s", game, t->number,
		 t->ext[0] ? t->ext : "wav");
	if (t->ext[0])		/* (one with more than one track is not taken apart) */
	    f = t->begin ? NULL : Disc_Add(name, 0, t->end);
	else {
	    f = Disc_Add(name, t->begin, ((t->end - t->begin) & ~(int64_t)3) + WAV_HEAD);
	    if (f) {
		f->track = true;
		f->emphasis = t->emphasis;
	    }
	}
	if (f)
	    f->image = t->image;
    }
}

qboolean
Disc_Mount(const char *path)
{
    static track_t tracks[MAX_TRACKS];
    byte volume[SECTOR];
    char root[8], game[64];
    int first, last, i, count = 0, opened = 0;
    size_t rootlen;

    if (!strcasecmp(path_get_extension(path), "cue")) {
	count = Cue_Read(path, tracks, &opened);
	Cue_Emphasis(path, tracks, count);
	for (i = 0; i < count && (tracks[i].audio || !tracks[i].number); i++)
	    ;
	if (i < count) {	/* the data goes first, and by itself */
	    const int data = tracks[i].image, own = num_images + opened;
	    const image_t swap = images[num_images];
	    int k;
	    /* (a file with music in it too is looked at in two ways) */
	    for (k = 0; k < count && !(tracks[k].audio && tracks[k].image == data); k++)
		;
	    if (k < count && own < DISC_IMAGES) {
		images[own].file = NULL;
		num_images = own;
		k = Image_Open(inner.get_path(images[data].file));
		num_images = own - opened;
		if (k) {
		    opened++;
		    images[own].begin = 0;
		    for (k = 0; k < count; k++)
			if (tracks[k].audio && tracks[k].image == data)
			    tracks[k].image = own;
		}
	    }
	    images[num_images] = images[data];
	    images[data] = swap;
	    for (k = 0; k < count; k++)
		tracks[k].image = tracks[k].image == data ? num_images
				: tracks[k].image == num_images ? data : tracks[k].image;
	    Image_Sectors(&images[num_images], tracks[i].begin, tracks[i].sector);
	} else
	    goto none;
    } else {
	if (!Image_Open(path))
	    return false;
	opened = 1;
	Image_Sectors(&images[num_images], 0, SECTOR);
    }
    if (Image_Read(num_images, volume, 16 * SECTOR, SECTOR) != SECTOR
	|| volume[0] != 1 || memcmp(volume + 1, "CD001", 5))
	goto none;
    /* As it is, under a name nobody asks for: each disc has its own */
    first = num_files;
    snprintf(root, sizeof(root), "/%d", num_images);
    rootlen = strlen(root);		/* ("0/", cleaned) */
    Iso_Directory(root, Le32(volume + 156 + 2), Le32(volume + 156 + 10), 0);
    last = num_files;

    /* The games in the open: a directory with their list or their pack */
    for (i = first; i < last; i++) {
	const char *n = files[i].name, *base;
	const size_t len = strlen(n);
	size_t dirlen;
	int j;
	if (len < 14 || (strcmp(n + len - 12, "/liblist.gam")
			 && strcmp(n + len - 9, "/pak0.pak")
			 && strcmp(n + len - 9, "/pak3.pak")))	/* (Hexen II's second) */
	    continue;
	dirlen = (size_t)(strrchr(n, '/') - n);
	for (base = n + dirlen; base > n && base[-1] != '/'; base--)
	    ;
	for (j = first; j < last; j++)
	    if (!strncmp(files[j].name, n, dirlen) && files[j].name[dirlen] == '/')
		Disc_Add(files[j].name + (base - n), files[j].offset, files[j].size);
    }
    /* and in the setup program */
    for (i = first; i < last; i++) {
	const char *n = files[i].name + rootlen;
	const size_t len = strlen(n);
	if (len > 4 && !strcmp(n + len - 4, ".exe") && !strchr(n, '/')
	    && (strstr(n, "setup") || strstr(n, "install")))
	    Wise_Mount(files[i].offset, files[i].size);
	if (!strcmp(n, "resource.1"))
	    Lha_Mount(files[i].offset, files[i].size);
    }
    /* The music, for each game that is there now */
    last = num_files;
    for (i = first; i < last && count; i++) {
	const char *n = files[i].name, *slash = strchr(n, '/');
	if (!slash || slash == n || slash - n >= 64 || strchr(slash + 1, '/')
	    || (n[0] >= '0' && n[0] <= '9')
	    || (strcmp(slash, "/liblist.gam") && strcmp(slash, "/pak0.pak")
		&& strcmp(slash, "/pak3.pak")))
	    continue;
	memcpy(game, n, (size_t)(slash - n));
	game[slash - n] = 0;
	Disc_AddTracks(game, tracks, count);
    }
    num_images += opened;
    return num_files > first;

none:
    while (opened)
	inner.close(images[num_images + --opened].file);
    return false;
}
