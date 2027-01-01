/*
Copyright (C) 2026 The libretro team

This program is free software; you can redistribute it and/or
modify it under the terms of the GNU General Public License
as published by the Free Software Foundation; either version 2
of the License, or (at your option) any later version.

See the GNU General Public License for more details.
*/
/* hl_studio.h -- Half-Life's models (IDST, version 10) */

#ifndef HL_STUDIO_H
#define HL_STUDIO_H

#include "world.h"
#include "mathlib.h"
#include "model.h"
#include "qtypes.h"

#define IDSTUDIOHEADER (('T' << 24) + ('S' << 16) + ('D' << 8) + 'I')
#define STUDIO_VERSION 10

#define STUDIO_BONES   128
#define STUDIO_VERTS   2048	/* of one part */
#define STUDIO_CORNERS 8192	/* of a mesh, with their places on the skin */
#define STUDIO_INDICES 24576

#define STUDIO_HITBOXES   0x0200	/* of a model: they are its shape */
#define STUDIO_FLAT       0x0001
#define STUDIO_CHROME     0x0002
#define STUDIO_FULLBRIGHT 0x0004
#define STUDIO_MASKED     0x0040

typedef struct {
    int id, version;
    char name[64];
    int length;
    vec3_t eye, mins, maxs, clip_mins, clip_maxs;
    int flags;
    int numbones, bones;
    int numcontrollers, controllers;
    int numhitboxes, hitboxes;
    int numseq, seqs;
    int numseqgroups, seqgroups;
    int numtextures, textures, texturedata;
    int numskinref, numskinfamilies, skins;
    int numbodyparts, bodyparts;
    int numattachments, attachments;
    int sounds[4], transitions[2];
} studiohdr_t;

typedef struct {
    char name[32];
    float fps;
    int flags;			/* 1: goes round */
    int activity, weight;
    int numevents, events;
    int numframes;
    int numpivots, pivots;
    int motiontype, motionbone;
    vec3_t linearmovement;
    int automovepos, automoveangle;
    vec3_t mins, maxs;
    int numblends, anims;
    int blendtype[2];
    float blendstart[2], blendend[2];
    int blendparent;
    int seqgroup;
    int entrynode, exitnode, nodeflags, nextseq;
} studioseq_t;

typedef struct {
    char name[64];
    int flags, width, height, pixels;
} studiotex_t;

/* What a loaded model has */
typedef struct {
    const studiohdr_t *hdr;	/* the file, as it is */
    int size;
    const studiohdr_t *texhdr;	/* that with the skins: often another */
    int texsize;
    const studiohdr_t *groups[32];	/* sequences kept in files of their own */
    int groupsize[32];
    byte **skins;		/* each texture, in Quake's palette */
} studio_t;

/* How a model stands */
typedef struct {
    int sequence;
    float frame;		/* 0 to 255, as the game counts */
    float animtime, framerate;
    byte controller[4], blending[2];
    byte mouth;
    int body, skin;
    qboolean moves;		/* the way its root goes is in it */
} studiopose_t;

typedef float bonemat_t[3][4];

void Mod_LoadStudioModel(model_t *mod, const void *buffer, int size, qboolean lent);

const studio_t *Studio_Data(const model_t *mod);
int Studio_Bodies(const model_t *mod);	/* how many it can look like */
const studioseq_t *Studio_Seq(const studio_t *st, int seq);

/* The frame a pose is at by now, in frames of its sequence */
float Studio_Frame(const studioseq_t *seq, const studiopose_t *pose, double time);

/* Every bone in the world, into bones.  was: a pose it is coming from, of
 * which there is so much left, or NULL. */
void Studio_Bones(const studio_t *st, const studiopose_t *pose, float frame,
		  const studiopose_t *was, float wasframe, float left,
		  const vec3_t origin, const vec3_t angles, bonemat_t *bones);

/* The same with legs that do something else, in frames of that (gait 0: they
 * do not); and one in somebody's hand: where he has a bone by the same name,
 * that is where it is */
void Studio_PersonBones(const studio_t *st, const studiopose_t *pose, float frame,
			const studiopose_t *was, float wasframe, float left,
			int gait, float gaitframe,
			const vec3_t origin, const vec3_t angles, bonemat_t *bones);
void Studio_WornBones(const studio_t *st, const studiopose_t *pose, const studio_t *by,
		      bonemat_t *his, bonemat_t *bones);

/* A move from start to end, of something so big, against the hitboxes, and
 * the group of the one that is hit. */
void Studio_TraceHitboxes(const studio_t *st, bonemat_t *bones, const vec3_t start,
			  const vec3_t end, const vec3_t half, trace_t *out,
			  int *group);

void Studio_Attachment(const studio_t *st, bonemat_t *bones, int num, vec3_t org);

/* The movement a sequence makes between two frames (0 to 255) */
qboolean Studio_Movement(const studioseq_t *seq, vec3_t out);

void VectorTransformBone(const vec3_t in, bonemat_t bone, vec3_t out);

/*
 * Drawing: a mesh as triangles, in the world
 */
typedef struct {
    vec3_t pos;
    float s, t;			/* in texels */
    int light;			/* a row of the colormap, in 8.8 */
    vec3_t was;			/* where it was, if the mesh has that */
} studiovert_t;

typedef struct studiomesh_s {
    const byte *skin;
    int width, height, flags;
    const studiovert_t *verts;
    int numverts;
    const int *indices;
    int numindices;
    int moves;			/* the vertices have where they were */
} studiomesh_t;

typedef struct {
    vec3_t dir;			/* the way the light goes, in the world */
    int ambient;		/* as R_AliasSetupLighting has them */
    float shade;
    vec3_t vright, vup;		/* for chrome */
} studiolight_t;

/* @was: the bones of the last view, or NULL */
void Studio_Meshes(const studio_t *st, const studiopose_t *pose, bonemat_t *bones,
		   bonemat_t *was,
		   const studiolight_t *light,
		   void (*draw)(const studiomesh_t *mesh, void *arg), void *arg);

#endif /* HL_STUDIO_H */
