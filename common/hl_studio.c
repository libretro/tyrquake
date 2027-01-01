/*
Copyright (C) 1996-1997 Id Software, Inc.
Copyright (C) 2001 James 'Ender' Brown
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
/* hl_studio.c -- Half-Life's models: bones, hitboxes, meshes
 *
 * The format as FTEQW's model_hl.h has it.  The file stays as it is, lent
 * by the pack where it is in one, and is read in place: every offset in it
 * is checked when it is loaded, but for the animations, which are runs of
 * unknown length and are read with their end in sight.  (Little-endian
 * machines only: no other has a library to play the game with.)
 */

#include <math.h>
#include <stdlib.h>
#include <string.h>

#include "compat/strl.h"

#include "quakedef.h"
#include "common.h"
#include "console.h"
#include "halflife.h"
#include "host.h"
#include "hl_studio.h"
#include "vid.h"
#include "world.h"
#include "zone.h"

typedef struct {
    char name[32];
    int parent, flags;
    int controller[6];
    float value[6], scale[6];
} studiobone_t;

typedef struct { int bone, type; float start, end; int rest, index; } studioctl_t;
typedef struct { int bone, group; vec3_t mins, maxs; } studiobox_t;
typedef struct { char label[32], name[64]; int cache, data; } studiogroup_t;
typedef struct { char name[64]; int nummodels, base, models; } studiopart_t;
typedef struct { char name[32]; int type, bone; vec3_t org, vectors[3]; } studioatt_t;

typedef struct {
    char name[64];
    int type;
    float radius;
    int nummesh, meshes;
    int numverts, vertbones, verts;
    int numnorms, normbones, norms;
    int numgroups, groups;
} studiomodel_t;

typedef struct { int numtris, tris, skin, numnorms, norms; } studiofilemesh_t;
typedef struct { unsigned short offset[6]; } studioanim_t;

#define AT(base, ofs, type) ((const type *)((const byte *)(base) + (ofs)))

/*
===============================================================================

LOADING

===============================================================================
*/
static void
Studio_Range(const char *name, const char *what, int ofs, int count, size_t each,
	     int size)
{
    if (count < 0 || ofs < 0 || ofs > size || (ofs & 1)
	|| (size_t)count > (size_t)(size - ofs) / each)
	Mod_Error("%s: %s out of the file (%d at %d of %d)", name, what, count,
		  ofs, size);
}

/* (one of sequences has less of a head, and may have nothing else) */
#define STUDIO_GROUPHEAD 76

static const studiohdr_t *
Studio_ReadFile(const char *path, int *size, size_t least)
{
    unsigned long length = 0;
    const void *file = COM_BorrowFile(path, 4, &length);

    if (!file) {
	file = COM_LoadHunkFile(path);
	length = com_filesize;
    }
    if (!file || length < least)
	return NULL;
    *size = (int)length;
    return (const studiohdr_t *)file;
}

static float
Studio_Radius(const vec3_t mins, const vec3_t maxs)
{
    vec3_t corner;
    int i;

    for (i = 0; i < 3; i++)
	corner[i] = qmax(fabsf(mins[i]), fabsf(maxs[i]));
    return Length(corner);
}

static void
Studio_Skins(studio_t *st, const char *name)
{
    const studiohdr_t *hdr = st->texhdr;
    const studiotex_t *tex = AT(hdr, hdr->textures, studiotex_t);
    int i, j;

    Studio_Range(name, "textures", hdr->textures, hdr->numtextures, sizeof(*tex),
		 st->texsize);
    if (hdr->numskinfamilies > 0 && hdr->numskinref > 65536 / hdr->numskinfamilies)
	Mod_Error("%s: too many skins", name);
    Studio_Range(name, "skins", hdr->skins, hdr->numskinref * hdr->numskinfamilies,
		 sizeof(short), st->texsize);
    st->skins = (byte **)Hunk_Alloc((hdr->numtextures + 1) * sizeof(*st->skins));
    for (i = 0; i < hdr->numtextures; i++, tex++) {
	const byte *in;
	byte map[256], colour[256 * 3], *out;
	int edge, count = tex->width * tex->height;

	if (tex->width < 1 || tex->height < 1 || tex->width > 1024
	    || tex->height > 1024)
	    Mod_Error("%s: skin %d is %d by %d", name, i, tex->width, tex->height);
	Studio_Range(name, "skin", tex->pixels & ~1, count + 768 + (tex->pixels & 1), 1, st->texsize);
	in = AT(hdr, tex->pixels, byte);
	HL_BendPalette(colour, in + count, 256);
	if (view_palette != host_basepal)	/* (its table does that) */
	    for (j = 0; j < 256; j++)
		map[j] = (byte)j;
	else
	    HL_PaletteMap(map, colour, 256);
	if (tex->flags & STUDIO_MASKED)
	    map[255] = 255;
	/* A triangle's edge is rounded, so the software renderer can step one
	 * texel off the skin: what it finds there is the skin's edge again. */
	edge = tex->width + 1;
	out = (byte *)Hunk_Alloc(count + 2 * edge) + edge;
	for (j = 0; j < count; j++)
	    out[j] = map[in[j]];
	for (j = 0; j < edge; j++) {
	    out[j - edge] = out[j ? j - 1 : 0];
	    out[count + j] = out[count - tex->width
				 + (j < tex->width ? j : tex->width - 1)];
	}
	st->skins[i] = out;
	HL_KeepOwn(out, in, HL_OwnPalette(colour, (tex->flags & STUDIO_MASKED) ? 255 : -1));
	HL_KeepLights(out, (tex->flags & STUDIO_MASKED) ? 255 : -1);
    }
}

void
Mod_LoadStudioModel(model_t *mod, const void *buffer, int size, qboolean lent)
{
    const studiohdr_t *hdr = (const studiohdr_t *)buffer;
    const studioseq_t *seq;
    const studiobone_t *bone;
    const studiopart_t *part;
    studio_t *st;
    char path[MAX_QPATH];
    int i, j, k;

    if (size < (int)sizeof(*hdr) || hdr->version != STUDIO_VERSION)
	Mod_Error("%s is not a model of version %d", mod->name, STUDIO_VERSION);

    st = (studio_t *)Hunk_Alloc(sizeof(*st));
    if (!lent) {
	void *copy = Hunk_Alloc(size);
	memcpy(copy, buffer, size);
	hdr = (const studiohdr_t *)copy;
    }
    st->hdr = hdr;
    st->size = size;

    if (hdr->numbones < 1 || hdr->numbones > STUDIO_BONES)
	Mod_Error("%s has %d bones", mod->name, hdr->numbones);
    Studio_Range(mod->name, "bones", hdr->bones, hdr->numbones, sizeof(*bone), size);
    bone = AT(hdr, hdr->bones, studiobone_t);
    for (i = 0; i < hdr->numbones; i++) {
	if (bone[i].parent < -1 || bone[i].parent >= i)
	    Mod_Error("%s: bone %d hangs on %d", mod->name, i, bone[i].parent);
	for (j = 0; j < 6; j++)
	    if (bone[i].controller[j] < -1 || bone[i].controller[j] >= 8)
		Mod_Error("%s: bone %d has no such controller", mod->name, i);
    }
    if (hdr->numcontrollers > 8)
	Mod_Error("%s has %d controllers", mod->name, hdr->numcontrollers);
    Studio_Range(mod->name, "controllers", hdr->controllers, hdr->numcontrollers,
		 sizeof(studioctl_t), size);
    Studio_Range(mod->name, "hitboxes", hdr->hitboxes, hdr->numhitboxes,
		 sizeof(studiobox_t), size);
    for (i = 0; i < hdr->numhitboxes; i++)
	if ((unsigned)AT(hdr, hdr->hitboxes, studiobox_t)[i].bone
	    >= (unsigned)hdr->numbones)
	    Mod_Error("%s: hitbox %d on no bone", mod->name, i);
    Studio_Range(mod->name, "attachments", hdr->attachments, hdr->numattachments,
		 sizeof(studioatt_t), size);
    for (i = 0; i < hdr->numattachments; i++)
	if ((unsigned)AT(hdr, hdr->attachments, studioatt_t)[i].bone
	    >= (unsigned)hdr->numbones)
	    Mod_Error("%s: attachment %d on no bone", mod->name, i);

    /* sequences, some in files of their own (name01.mdl and on) */
    Studio_Range(mod->name, "sequence groups", hdr->seqgroups, hdr->numseqgroups,
		 sizeof(studiogroup_t), size);
    if (hdr->numseqgroups > 32)
	Mod_Error("%s has %d sequence groups", mod->name, hdr->numseqgroups);
    Studio_Range(mod->name, "sequences", hdr->seqs, hdr->numseq, sizeof(*seq), size);
    st->groups[0] = hdr;
    st->groupsize[0] = size;
    for (i = 1; i < hdr->numseqgroups; i++) {
	strlcpy(path, mod->name, sizeof(path));
	COM_StripExtension(path);
	snprintf(path + strlen(path), sizeof(path) - strlen(path), "%02d.mdl", i);
	st->groups[i] = Studio_ReadFile(path, &st->groupsize[i], STUDIO_GROUPHEAD);
	if (!st->groups[i])
	    Con_DPrintf("%s is missing\n", path);
    }
    seq = AT(hdr, hdr->seqs, studioseq_t);
    for (i = 0; i < hdr->numseq; i++, seq++) {
	if (seq->numframes < 1 || seq->numblends < 1 || seq->numblends > 16
	    || (unsigned)seq->seqgroup >= 32
	    || (unsigned)seq->motionbone >= (unsigned)hdr->numbones)
	    Mod_Error("%s: bad sequence %d", mod->name, i);
	Studio_Range(mod->name, "events", seq->events, seq->numevents, 76, size);
	if (st->groups[seq->seqgroup])
	    Studio_Range(mod->name, "animation",
			 seq->anims + (seq->seqgroup ? 0 :
				       AT(hdr, hdr->seqgroups, studiogroup_t)->data),
			 seq->numblends * hdr->numbones, sizeof(studioanim_t),
			 st->groupsize[seq->seqgroup]);
    }

    /* the meshes, and the skins, often in name + "T.mdl" */
    Studio_Range(mod->name, "body parts", hdr->bodyparts, hdr->numbodyparts,
		 sizeof(*part), size);
    part = AT(hdr, hdr->bodyparts, studiopart_t);
    for (i = 0; i < hdr->numbodyparts; i++, part++) {
	const studiomodel_t *m;
	if (part->base < 1 || part->nummodels < 1)
	    Mod_Error("%s: bad body part %d", mod->name, i);
	Studio_Range(mod->name, "models", part->models, part->nummodels, sizeof(*m), size);
	m = AT(hdr, part->models, studiomodel_t);
	for (j = 0; j < part->nummodels; j++, m++) {
	    if (m->numverts > STUDIO_VERTS || m->numnorms > STUDIO_VERTS)
		Mod_Error("%s: %d points in a part", mod->name, m->numverts);
	    Studio_Range(mod->name, "meshes", m->meshes, m->nummesh,
			 sizeof(studiofilemesh_t), size);
	    Studio_Range(mod->name, "points", m->verts, m->numverts, sizeof(vec3_t), size);
	    Studio_Range(mod->name, "normals", m->norms, m->numnorms, sizeof(vec3_t), size);
	    Studio_Range(mod->name, "points' bones", m->vertbones & ~1,
			 m->numverts ? m->numverts + 1 : 0, 1, size);
	    Studio_Range(mod->name, "normals' bones", m->normbones & ~1,
			 m->numnorms ? m->numnorms + 1 : 0, 1, size);
	    for (k = 0; k < m->numverts; k++)
		if (AT(hdr, m->vertbones, byte)[k] >= hdr->numbones)
		    Mod_Error("%s: point on no bone", mod->name);
	    for (k = 0; k < m->numnorms; k++)
		if (AT(hdr, m->normbones, byte)[k] >= hdr->numbones)
		    Mod_Error("%s: normal on no bone", mod->name);
	    for (k = 0; k < m->nummesh; k++)
		Studio_Range(mod->name, "triangles",
			     AT(hdr, m->meshes, studiofilemesh_t)[k].tris, 1, 2, size);
	}
    }
    st->texhdr = hdr;
    st->texsize = size;
    if (!hdr->numtextures) {
	strlcpy(path, mod->name, sizeof(path));
	COM_StripExtension(path);
	strlcat(path, "T.mdl", sizeof(path));
	st->texhdr = Studio_ReadFile(path, &st->texsize, sizeof(studiohdr_t));
	if (!st->texhdr) {
	    path[strlen(path) - 5] = 't';
	    st->texhdr = Studio_ReadFile(path, &st->texsize, sizeof(studiohdr_t));
	}
	if (st->texhdr && st->texhdr->id != IDSTUDIOHEADER)
	    st->texhdr = NULL;
    }
    if (st->texhdr)
	Studio_Skins(st, mod->name);
    else
	Con_DPrintf("%s has no skins\n", mod->name);

    mod->type = mod_studio;
    mod->flags = 0;
    mod->numframes = hdr->numseq;
    mod->synctype = ST_SYNC;
    VectorCopy(vec3_origin, mod->mins);
    VectorCopy(vec3_origin, mod->maxs);
    mod->radius = 0;
    for (i = 0; i < hdr->numseq; i++) {
	const studioseq_t *s = AT(hdr, hdr->seqs, studioseq_t) + i;
	float r = Studio_Radius(s->mins, s->maxs);
	if (r > mod->radius)
	    mod->radius = r;
    }
    mod->cache.data = st;
}

const studio_t *
Studio_Data(const model_t *mod)
{
    return mod && mod->type == mod_studio && !mod->needload
	? (const studio_t *)mod->cache.data : NULL;
}

int
Studio_Bodies(const model_t *mod)
{
    const studio_t *st = Studio_Data(mod);
    const studiopart_t *part;
    int i, count = 1;

    if (!st)
	return 1;
    part = AT(st->hdr, st->hdr->bodyparts, studiopart_t);
    for (i = 0; i < st->hdr->numbodyparts && count < 65536; i++, part++)
	count *= qclamp(part->nummodels, 1, 256);
    return count;
}

const studioseq_t *
Studio_Seq(const studio_t *st, int seq)
{
    if (st->hdr->numseq < 1)
	return NULL;
    if (seq < 0 || seq >= st->hdr->numseq)
	seq = 0;
    return AT(st->hdr, st->hdr->seqs, studioseq_t) + seq;
}

/*
===============================================================================

BONES

===============================================================================
*/
float
Studio_Frame(const studioseq_t *seq, const studiopose_t *pose, double time)
{
    float last = (float)(seq->numframes - 1);
    double f;

    if (seq->numframes <= 1)
	return 0;
    f = pose->frame * last / 256.0;
    if (time > pose->animtime)
	f += (time - pose->animtime) * pose->framerate * seq->fps;
    if (seq->flags & 1) {
	f -= (int)(f / last) * last;
	if (f < 0)
	    f += last;
    } else if (f > last - 0.001)
	f = last - 0.001;
    if (!(f > 0))
	f = 0;
    return (float)f;
}

/* One of a bone's six numbers at a frame, and the one after it.  They come
 * in runs: so many frames, for which so many values are there. */
static void
Studio_AnimValues(const byte *anim, int ofs, const byte *end, int frame,
		  float *now, float *next)
{
    const byte *run = anim + ofs;
    int valid, total;

    *now = *next = 0;
#define VALUE(i) ((float)*(const short *)(run + 2 * (i)))
#define THERE(i) (run + 2 * (i) + 2 <= end)
    for (;;) {
	if (!THERE(1))
	    return;
	valid = run[0];
	total = run[1];
	if (total > frame)
	    break;
	if (!total)
	    return;
	frame -= total;
	run += 2 * (valid + 1);
    }
    if (!valid || !THERE(valid))
	return;
    *now = VALUE(valid > frame ? frame + 1 : valid);
    if (valid > frame + 1)
	*next = VALUE(frame + 2);
    else if (total > frame + 1)
	*next = VALUE(valid);
    else {
	run += 2 * (valid + 1);
	*next = THERE(1) && run[0] ? VALUE(1) : *now;
    }
#undef THERE
#undef VALUE
}

typedef float vec4_t[4];

static void
Studio_AngleQuat(const vec3_t a, vec4_t q)
{
    float sr = sinf(a[0] * 0.5f), cr = cosf(a[0] * 0.5f);
    float sp = sinf(a[1] * 0.5f), cp = cosf(a[1] * 0.5f);
    float sy = sinf(a[2] * 0.5f), cy = cosf(a[2] * 0.5f);

    q[0] = sr * cp * cy - cr * sp * sy;
    q[1] = cr * sp * cy + sr * cp * sy;
    q[2] = cr * cp * sy - sr * sp * cy;
    q[3] = cr * cp * cy + sr * sp * sy;
}

static void
Studio_Slerp(const vec4_t p, const vec4_t to, float t, vec4_t out)
{
    float cosom = p[0] * to[0] + p[1] * to[1] + p[2] * to[2] + p[3] * to[3];
    float sign = 1, sp, sq;
    int i;

    if (cosom < 0) {
	cosom = -cosom;
	sign = -1;
    }
    if (cosom < 0.9999f) {
	float omega = acosf(cosom), sinom = sinf(omega);
	sp = sinf((1 - t) * omega) / sinom;
	sq = sinf(t * omega) / sinom;
    } else {
	sp = 1 - t;
	sq = t;
    }
    for (i = 0; i < 4; i++)
	out[i] = sp * p[i] + sq * sign * to[i];
}

static void
Studio_Controllers(const studiohdr_t *hdr, const studiopose_t *pose, float *adj)
{
    const studioctl_t *c = AT(hdr, hdr->controllers, studioctl_t);
    int i;

    for (i = 0; i < hdr->numcontrollers; i++, c++) {
	float v;
	if (c->index >= 0 && c->index < 4) {
	    if (c->type & 0x8000)
		v = pose->controller[c->index] * (360.0f / 256.0f) + c->start;
	    else {
		v = pose->controller[c->index] / 255.0f;
		v = (1 - v) * c->start + v * c->end;
	    }
	} else {
	    v = pose->mouth / 64.0f;
	    if (v > 1)
		v = 1;
	    v = (1 - v) * c->start + v * c->end;
	}
	/* (about an axis: 8, 16 and 32) */
	adj[i] = (c->type & 0x7fff) >= 8 ? v * (float)(M_PI / 180.0) : v;
    }
}

/* Where each bone is on the one it hangs on, for one of a sequence's
 * animations */
static void
Studio_Rotations(const studio_t *st, const studioseq_t *seq, const byte *anims,
		 const byte *end, const float *adj, float f, vec3_t *pos, vec4_t *q,
		 qboolean moves)
{
    const studiobone_t *bone = AT(st->hdr, st->hdr->bones, studiobone_t);
    const studioanim_t *anim = (const studioanim_t *)anims;
    int i, j, frame;
    float s;

    if (f > seq->numframes - 1)
	f = 0;
    else if (f < -0.01f)
	f = -0.01f;
    frame = (int)f;
    s = f - frame;

    for (i = 0; i < st->hdr->numbones; i++, bone++, anim++) {
	vec3_t a1, a2;
	vec4_t q1, q2;
	for (j = 0; j < 6; j++) {
	    float v1 = 0, v2 = 0, base = bone->value[j];
	    if (anim->offset[j])
		Studio_AnimValues((const byte *)anim, anim->offset[j], end, frame,
				  &v1, &v2);
	    v1 = base + v1 * bone->scale[j];
	    v2 = base + v2 * bone->scale[j];
	    if (bone->controller[j] >= 0) {
		v1 += adj[bone->controller[j]];
		v2 += adj[bone->controller[j]];
	    }
	    if (j < 3)
		pos[i][j] = v1 + s * (v2 - v1);
	    else {
		a1[j - 3] = v1;
		a2[j - 3] = v2;
	    }
	}
	Studio_AngleQuat(a1, q1);
	if (s > 0 && !VectorCompare(a1, a2)) {
	    Studio_AngleQuat(a2, q2);
	    Studio_Slerp(q1, q2, s, q[i]);
	} else
	    memcpy(q[i], q1, sizeof(q1));
    }
    for (j = 0; j < 3; j++)
	if ((seq->motiontype & (1 << j)) && !moves)
	    pos[seq->motionbone][j] = 0;
}

static void
Studio_Mix(int count, vec3_t *p1, vec4_t *q1, vec3_t *p2, vec4_t *q2, float s)
{
    int i, j;

    for (i = 0; i < count; i++) {
	vec4_t q;
	Studio_Slerp(q1[i], q2[i], s, q);
	memcpy(q1[i], q, sizeof(q));
	for (j = 0; j < 3; j++)
	    p1[i][j] += s * (p2[i][j] - p1[i][j]);
    }
}

static qboolean
Studio_Pose(const studio_t *st, const studiopose_t *pose, float frame,
	    vec3_t *pos, vec4_t *q)
{
    static vec3_t pos2[3][STUDIO_BONES];
    static vec4_t q2[3][STUDIO_BONES];
    const studioseq_t *seq = Studio_Seq(st, pose->sequence);
    const byte *anims, *end;
    const int count = st->hdr->numbones;
    size_t each = count * sizeof(studioanim_t);
    float adj[8];

    if (!seq || !st->groups[seq->seqgroup])
	return false;
    anims = AT(st->groups[seq->seqgroup], seq->anims, byte);
    if (!seq->seqgroup)
	anims += AT(st->hdr, st->hdr->seqgroups, studiogroup_t)->data;
    end = AT(st->groups[seq->seqgroup], st->groupsize[seq->seqgroup], byte);
    memset(adj, 0, sizeof(adj));
    Studio_Controllers(st->hdr, pose, adj);
    Studio_Rotations(st, seq, anims, end, adj, frame, pos, q, pose->moves);
    if (seq->numblends > 1) {
	float s = pose->blending[0] / 255.0f;
	Studio_Rotations(st, seq, anims + each, end, adj, frame, pos2[0], q2[0], pose->moves);
	Studio_Mix(count, pos, q, pos2[0], q2[0], s);
	if (seq->numblends == 4) {
	    Studio_Rotations(st, seq, anims + 2 * each, end, adj, frame, pos2[1], q2[1], pose->moves);
	    Studio_Rotations(st, seq, anims + 3 * each, end, adj, frame, pos2[2], q2[2], pose->moves);
	    Studio_Mix(count, pos2[1], q2[1], pos2[2], q2[2], s);
	    Studio_Mix(count, pos, q, pos2[1], q2[1], pose->blending[1] / 255.0f);
	}
    }
    return true;
}

static void
Studio_QuatMatrix(const vec4_t q, const vec3_t pos, bonemat_t m)
{
    m[0][0] = 1 - 2 * q[1] * q[1] - 2 * q[2] * q[2];
    m[1][0] = 2 * q[0] * q[1] + 2 * q[3] * q[2];
    m[2][0] = 2 * q[0] * q[2] - 2 * q[3] * q[1];
    m[0][1] = 2 * q[0] * q[1] - 2 * q[3] * q[2];
    m[1][1] = 1 - 2 * q[0] * q[0] - 2 * q[2] * q[2];
    m[2][1] = 2 * q[1] * q[2] + 2 * q[3] * q[0];
    m[0][2] = 2 * q[0] * q[2] + 2 * q[3] * q[1];
    m[1][2] = 2 * q[1] * q[2] - 2 * q[3] * q[0];
    m[2][2] = 1 - 2 * q[0] * q[0] - 2 * q[1] * q[1];
    m[0][3] = pos[0];
    m[1][3] = pos[1];
    m[2][3] = pos[2];
}

static void
Studio_Concat(bonemat_t a, bonemat_t b, bonemat_t out)
{
    int i, j;

    for (i = 0; i < 3; i++) {
	for (j = 0; j < 4; j++)
	    out[i][j] = a[i][0] * b[0][j] + a[i][1] * b[1][j] + a[i][2] * b[2][j];
	out[i][3] += a[i][3];
    }
}

void
Studio_Bones(const studio_t *st, const studiopose_t *pose, float frame,
	     const studiopose_t *was, float wasframe, float left,
	     const vec3_t origin, const vec3_t angles, bonemat_t *bones)
{
    Studio_PersonBones(st, pose, frame, was, wasframe, left, 0, 0, origin, angles, bones);
}

void
Studio_WornBones(const studio_t *st, const studiopose_t *pose, const studio_t *by,
		 bonemat_t *his, bonemat_t *bones)
{
    static vec3_t pos[STUDIO_BONES];
    static vec4_t q[STUDIO_BONES];
    const studiobone_t *bone = AT(st->hdr, st->hdr->bones, studiobone_t);
    const studiobone_t *body = AT(by->hdr, by->hdr->bones, studiobone_t);
    const qboolean posed = Studio_Pose(st, pose, 0, pos, q);
    int i, j;

    for (i = 0; i < st->hdr->numbones; i++) {
	bonemat_t m;
	for (j = 0; j < by->hdr->numbones; j++)
	    if (!strncasecmp(bone[i].name, body[j].name, sizeof(bone[i].name)))
		break;
	if (j < by->hdr->numbones) {
	    memcpy(bones[i], his[j], sizeof(bonemat_t));
	    continue;
	}
	if (!posed || bone[i].parent < 0) {
	    memcpy(bones[i], his[0], sizeof(bonemat_t));
	    continue;
	}
	Studio_QuatMatrix(q[i], pos[i], m);
	Studio_Concat(bones[bone[i].parent], m, bones[i]);
    }
}

void
Studio_PersonBones(const studio_t *st, const studiopose_t *pose, float frame,
		   const studiopose_t *was, float wasframe, float left,
		   int gait, float gaitframe,
		   const vec3_t origin, const vec3_t angles, bonemat_t *bones)
{
    static vec3_t pos[STUDIO_BONES], pos2[STUDIO_BONES];
    static vec4_t q[STUDIO_BONES], q2[STUDIO_BONES];
    const studiobone_t *bone = AT(st->hdr, st->hdr->bones, studiobone_t);
    vec3_t a, f, r, u;
    bonemat_t root;
    int i;

    /* (a model looks up for a pitch that has a player look down) */
    VectorCopy(angles, a);
    a[PITCH] = -a[PITCH];
    AngleVectors(a, f, r, u);
    for (i = 0; i < 3; i++) {
	root[i][0] = f[i];
	root[i][1] = -r[i];
	root[i][2] = u[i];
	root[i][3] = origin[i];
    }
    if (!Studio_Pose(st, pose, frame, pos, q)) {
	for (i = 0; i < st->hdr->numbones; i++)
	    memcpy(bones[i], root, sizeof(root));
	return;
    }
    if (was && left > 0 && Studio_Pose(st, was, wasframe, pos2, q2))
	Studio_Mix(st->hdr->numbones, pos, q, pos2, q2, left);
    if (gait > 0) {
	/* (his legs come first, and up from there he is the body's) */
	studiopose_t legs = *pose;
	legs.sequence = gait;
	if (Studio_Pose(st, &legs, gaitframe, pos2, q2))
	    for (i = 0; i < st->hdr->numbones; i++) {
		if (!strncmp(bone[i].name, "Bip01 Spine", sizeof(bone[i].name)))
		    break;
		VectorCopy(pos2[i], pos[i]);
		memcpy(q[i], q2[i], sizeof(q[i]));
	    }
    }

    for (i = 0; i < st->hdr->numbones; i++) {
	bonemat_t m;
	Studio_QuatMatrix(q[i], pos[i], m);
	Studio_Concat(bone[i].parent < 0 ? root : bones[bone[i].parent], m, bones[i]);
    }
}

void
VectorTransformBone(const vec3_t in, bonemat_t bone, vec3_t out)
{
    out[0] = DotProduct(in, bone[0]) + bone[0][3];
    out[1] = DotProduct(in, bone[1]) + bone[1][3];
    out[2] = DotProduct(in, bone[2]) + bone[2][3];
}

void
Studio_Attachment(const studio_t *st, bonemat_t *bones, int num, vec3_t org)
{
    const studioatt_t *a = AT(st->hdr, st->hdr->attachments, studioatt_t) + num;

    if (num >= 0 && num < st->hdr->numattachments)
	VectorTransformBone(a->org, bones[a->bone], org);
}

qboolean
Studio_Movement(const studioseq_t *seq, vec3_t out)
{
    VectorCopy(seq->linearmovement, out);
    return seq->numframes > 1;
}

/* Each hitbox is a hull of six planes, turned with its bone and as much
 * bigger as what moves is, and a move is stopped by it as by any other. */
void
Studio_TraceHitboxes(const studio_t *st, bonemat_t *bones, const vec3_t start,
		     const vec3_t end, const vec3_t half, trace_t *out, int *group)
{
    static mclipnode_t nodes[6];
    static mplane_t planes[6];
    static hull_t hull;
    const studiobox_t *box = AT(st->hdr, st->hdr->hitboxes, studiobox_t);
    int i, j, k, hit = 0;
    vec3_t from, to;

    VectorCopy(start, from);
    VectorCopy(end, to);
    memset(out, 0, sizeof(*out));
    out->fraction = 1;
    out->inopen = true;
    VectorCopy(to, out->endpos);
    hull.clipnodes = nodes;
    hull.planes = planes;
    hull.firstclipnode = 0;
    hull.lastclipnode = 5;
    for (i = 0; i < st->hdr->numhitboxes; i++) {
	bonemat_t *b = &bones[box[i].bone];
	trace_t tr;
	for (j = 0; j < 6; j++) {
	    const int axis = j >> 1;
	    mplane_t *p = &planes[j];
	    float at = 0, more = 0;
	    nodes[j].planenum = j;
	    nodes[j].children[j & 1] = CONTENTS_EMPTY;
	    nodes[j].children[(j & 1) ^ 1] = j != 5 ? j + 1 : CONTENTS_SOLID;
	    p->type = PLANE_ANYZ;
	    for (k = 0; k < 3; k++) {
		p->normal[k] = (*b)[k][axis];
		at += p->normal[k] * (*b)[k][3];
		more += fabsf(p->normal[k] * half[k]);
	    }
	    p->dist = j & 1 ? at + box[i].mins[axis] - more : at + box[i].maxs[axis] + more;
	}
	memset(&tr, 0, sizeof(tr));
	tr.fraction = 1;
	tr.allsolid = true;
	VectorCopy(to, tr.endpos);
	SV_RecursiveHullCheck(&hull, 0, 0, 1, from, to, &tr);
	if (tr.allsolid || tr.startsolid || tr.fraction < out->fraction) {
	    const qboolean started = out->startsolid;
	    *out = tr;
	    if (started)
		out->startsolid = true;
	    hit = i;
	}
    }
    *group = st->hdr->numhitboxes > 0 ? box[hit].group : 0;
}

/*
===============================================================================

MESHES

===============================================================================
*/
static int
Studio_Light(const studiolight_t *light, const vec3_t n, int flags)
{
    float cosine;
    int l;

    if (flags & STUDIO_FULLBRIGHT)
	return 32 << 8;		/* (as bright as painted) */
    l = light->ambient;
    cosine = (flags & STUDIO_FLAT) ? -0.8f : DotProduct(n, light->dir);
    if (cosine < 0) {
	l += (int)(light->shade * cosine);
	if (l < 0)
	    l = 0;
    }
    return (255 - HL_ModelLight(255 - (l >> VID_CBITS))) << VID_CBITS;
}

void
Studio_Meshes(const studio_t *st, const studiopose_t *pose, bonemat_t *bones,
	      bonemat_t *was, const studiolight_t *light,
	      void (*draw)(const studiomesh_t *mesh, void *arg), void *arg)
{
    static vec3_t points[STUDIO_VERTS], normals[STUDIO_VERTS], before[STUDIO_VERTS];
    static studiovert_t corners[STUDIO_CORNERS];
    static int indices[STUDIO_INDICES];
    const studiohdr_t *hdr = st->hdr;
    const studiohdr_t *th = st->texhdr;
    const studiopart_t *part = AT(hdr, hdr->bodyparts, studiopart_t);
    const byte *end = (const byte *)hdr + st->size;
    const short *family;
    int i, j, k;

    if (!th || !th->numtextures)
	return;
    family = AT(th, th->skins, short);
    if (pose->skin > 0 && pose->skin < th->numskinfamilies)
	family += pose->skin * th->numskinref;

    for (i = 0; i < hdr->numbodyparts; i++, part++) {
	const studiomodel_t *m = AT(hdr, part->models, studiomodel_t)
	    + (pose->body < 0 ? 0 : pose->body / part->base) % part->nummodels;
	const vec3_t *v = AT(hdr, m->verts, vec3_t);
	const vec3_t *n = AT(hdr, m->norms, vec3_t);
	const byte *vb = AT(hdr, m->vertbones, byte);
	const byte *nb = AT(hdr, m->normbones, byte);
	const studiofilemesh_t *mesh = AT(hdr, m->meshes, studiofilemesh_t);

	for (j = 0; j < m->numverts; j++)
	    VectorTransformBone(v[j], bones[vb[j]], points[j]);
	if (was)
	    for (j = 0; j < m->numverts; j++)
		VectorTransformBone(v[j], was[vb[j]], before[j]);
	for (j = 0; j < m->numnorms; j++) {
	    bonemat_t *b = &bones[nb[j]];
	    normals[j][0] = DotProduct(n[j], (*b)[0]);
	    normals[j][1] = DotProduct(n[j], (*b)[1]);
	    normals[j][2] = DotProduct(n[j], (*b)[2]);
	}

	for (j = 0; j < m->nummesh; j++, mesh++) {
	    const short *cmd = AT(hdr, mesh->tris, short);
	    const studiotex_t *tex;
	    studiomesh_t out;
	    int skin = mesh->skin >= 0 && mesh->skin < th->numskinref
		? family[mesh->skin] : 0;

	    if (skin < 0 || skin >= th->numtextures)
		skin = 0;
	    tex = AT(th, th->textures, studiotex_t) + skin;
	    out.numverts = out.numindices = 0;

	    /* strips, and fans where the count is negative */
	    while ((const byte *)(cmd + 1) <= end && *cmd) {
		int count = *cmd++;
		const int fan = count < 0;
		const int first = out.numverts;
		if (fan)
		    count = -count;
		if ((const byte *)(cmd + 4 * count) > end
		    || out.numverts + count > STUDIO_CORNERS
		    || out.numindices + 3 * count > STUDIO_INDICES)
		    break;
		for (k = 0; k < count; k++, cmd += 4) {
		    studiovert_t *c = &corners[out.numverts++];
		    int pi = (unsigned short)cmd[0] < m->numverts ? cmd[0] : 0;
		    int ni = (unsigned short)cmd[1] < m->numnorms ? cmd[1] : 0;
		    VectorCopy(points[pi], c->pos);
		    if (was)
			VectorCopy(before[pi], c->was);
		    if (tex->flags & STUDIO_CHROME) {
			c->s = (DotProduct(normals[ni], light->vright) + 1) * 0.5f
			    * tex->width;
			c->t = (1 - DotProduct(normals[ni], light->vup)) * 0.5f
			    * tex->height;
		    } else {
			c->s = cmd[2];
			c->t = cmd[3];
		    }
		    c->light = Studio_Light(light, normals[ni], tex->flags);
		    if (k >= 2) {
			int *t = &indices[out.numindices];
			t[0] = fan ? first : first + k - 2;
			t[1] = first + k - 1;
			t[2] = first + k;
			if (!fan && (k & 1)) {
			    t[0] = first + k - 1;
			    t[1] = first + k - 2;
			}
			out.numindices += 3;
		    }
		}
	    }
	    if (!out.numindices)
		continue;
	    out.skin = st->skins[skin];
	    out.width = tex->width;
	    out.height = tex->height;
	    out.flags = tex->flags;
	    out.moves = was != NULL;
	    out.verts = corners;
	    out.indices = indices;
	    draw(&out, arg);
	}
    }
}
