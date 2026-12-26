/*
Copyright (C) 1996-1997 Id Software, Inc.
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
/* hl_world.c -- where Half-Life's entities are, and what stops a line or a
 * box: world.c for another kind of entity, whose brushes turn, whose models
 * are hit where they are, and some of whose brushes are only water */

#include <math.h>
#include <string.h>

#include "forget.h"
#include "quakedef.h"
#include "console.h"
#include "hl_local.h"
#include "world.h"

#define AREA_DEPTH 4
#define AREA_NODES 32

typedef struct hl_link_s { struct hl_link_s *prev, *next; } hl_link_t;

typedef struct hl_area_s {
    int axis;			/* -1 at the end */
    float dist;
    struct hl_area_s *children[2];
    hl_link_t triggers, solids;
} hl_area_t;

static hl_area_t hl_areas[AREA_NODES];
static int hl_numareas;
static int hl_touching;		/* how deep one touch is in another */

static hl_link_t hl_links[HL_EDICTS];
#define EDICT_OF(l) ((HL_Edict((l) - hl_links)))

static void
Link_Clear(hl_link_t *l)
{
    l->prev = l->next = l;
}

static void
Link_Before(hl_link_t *l, hl_link_t *before)
{
    l->next = before;
    l->prev = before->prev;
    l->prev->next = l;
    l->next->prev = l;
}

static hl_area_t *
HL_MakeArea(int depth, const vec3_t mins, const vec3_t maxs)
{
    hl_area_t *a = &hl_areas[hl_numareas++];
    vec3_t size, mins1, maxs1, mins2, maxs2;

    Link_Clear(&a->triggers);
    Link_Clear(&a->solids);
    if (depth == AREA_DEPTH) {
	a->axis = -1;
	a->children[0] = a->children[1] = NULL;
	return a;
    }
    VectorSubtract(maxs, mins, size);
    a->axis = size[0] > size[1] ? 0 : 1;
    a->dist = 0.5f * (maxs[a->axis] + mins[a->axis]);
    VectorCopy(mins, mins1);
    VectorCopy(mins, mins2);
    VectorCopy(maxs, maxs1);
    VectorCopy(maxs, maxs2);
    maxs1[a->axis] = mins2[a->axis] = a->dist;
    a->children[0] = HL_MakeArea(depth + 1, mins2, maxs2);
    a->children[1] = HL_MakeArea(depth + 1, mins1, maxs1);
    return a;
}

void
HL_ClearLinks(void)
{
    int i;

    hl_numareas = 0;
    HL_MakeArea(0, hls.worldmodel->mins, hls.worldmodel->maxs);
    for (i = 0; i < HL_EDICTS; i++)
	hl_links[i].prev = hl_links[i].next = NULL;
}

void
HL_UnlinkEdict(hl_edict_t *e)
{
    hl_link_t *l = &hl_links[HL_NUM(e)];

    if (!l->prev)
	return;
    l->next->prev = l->prev;
    l->prev->next = l->next;
    l->prev = l->next = NULL;
}

/* Who follows whom in the lists, by number: who is touched first goes by it.
 * Behind the entities come the lists' own two ends. */
#define LINK_ENDS (2 * AREA_NODES)

static hl_link_t *
Link_Of(int n)
{
    return n < 0 ? NULL : n < HL_EDICTS ? &hl_links[n]
	: ((n - HL_EDICTS) & 1) ? &hl_areas[(n - HL_EDICTS) >> 1].solids
	: &hl_areas[(n - HL_EDICTS) >> 1].triggers;
}

static int
Link_Number(const hl_link_t *l)
{
    int i;

    if (!l)
	return -1;
    if (l >= hl_links && l < hl_links + HL_EDICTS)
	return (int)(l - hl_links);
    for (i = 0; i < hl_numareas; i++) {
	if (l == &hl_areas[i].triggers)
	    return HL_EDICTS + 2 * i;
	if (l == &hl_areas[i].solids)
	    return HL_EDICTS + 2 * i + 1;
    }
    return -1;
}

void
HL_WorldState(state_t *st)
{
    static short to[HL_EDICTS + LINK_ENDS], from[HL_EDICTS + LINK_ENDS];
    const int count = HL_EDICTS + 2 * hl_numareas;
    int i;

    memset(to, 0, sizeof(to));
    if (!st->loading)
	for (i = 0; i < count; i++)
	    to[i] = (short)Link_Number(Link_Of(i)->next);
    State_Shorts(st, to, HL_EDICTS + LINK_ENDS);
    if (!st->loading || st->failed)
	return;
    /* each is followed by one and follows one, or stands alone */
    for (i = 0; i < count; i++)
	from[i] = -1;
    for (i = 0; i < count; i++) {
	if (to[i] < -1 || to[i] >= count || (to[i] >= 0 && from[to[i]] >= 0)
	    || (to[i] < 0 && i >= HL_EDICTS)) {
	    st->failed = true;
	    HL_ClearLinks();
	    return;
	}
	if (to[i] >= 0)
	    from[to[i]] = (short)i;
    }
    for (i = 0; i < count; i++) {
	hl_link_t *l = Link_Of(i);
	l->next = Link_Of(to[i]);
	l->prev = l->next ? Link_Of(from[i]) : NULL;
	if (l->next && !l->prev)
	    st->failed = true;
    }
    if (st->failed)
	HL_ClearLinks();
}

static void
HL_FindLeafsIn(hl_edict_t *e, mnode_t *node)
{
    int side;

    if (node->contents == CONTENTS_SOLID)
	return;
    if (node->contents < 0) {
	if (e->num_leafs < hl_layout.leafs)
	    HL_Leafs(e)[e->num_leafs] = (short)((mleaf_t *)node
						- hls.worldmodel->leafs - 1);
	e->num_leafs++;
	return;
    }
    side = BoxOnPlaneSide(EV2(e)->absmin, EV2(e)->absmax, node->plane);
    if (side & 1)
	HL_FindLeafsIn(e, node->children[0]);
    if (side & 2)
	HL_FindLeafsIn(e, node->children[1]);
}

void
HL_FindLeafs(hl_edict_t *e)
{
    e->num_leafs = 0;
    if (EV2(e)->modelindex)
	HL_FindLeafsIn(e, hls.worldmodel->nodes);
}

static qboolean
HL_BoxesApart(const vec3_t mins1, const vec3_t maxs1, const vec3_t mins2,
	      const vec3_t maxs2)
{
    return mins1[0] > maxs2[0] || mins1[1] > maxs2[1] || mins1[2] > maxs2[2]
	|| maxs1[0] < mins2[0] || maxs1[1] < mins2[1] || maxs1[2] < mins2[2];
}

static void
HL_TouchAreas(hl_edict_t *e, hl_area_t *a)
{
    /* (a touch may take anything out of the list) */
    hl_link_t *l, *next;

    for (l = a->triggers.next; l && l != &a->triggers; l = next) {
	hl_edict_t *t = EDICT_OF(l);
	next = l->next;
	if (t == e || EV2(t)->solid != SOLID_TRIGGER || t->isfree)
	    continue;
	if (HL_BoxesApart(EV2(e)->absmin, EV2(e)->absmax, EV2(t)->absmin, EV2(t)->absmax))
	    continue;
	/* a brush touches with its shape */
	if (EV2(t)->modelindex > 0 && EV2(t)->modelindex < HL_MODELS
	    && hls.models[EV2(t)->modelindex]
	    && hls.models[EV2(t)->modelindex]->type == mod_brush) {
	    const model_t *m = hls.models[EV2(t)->modelindex];
	    hull_t *hull = HL_HullForSize(m, EV2(e)->size);
	    vec3_t ofs;
	    if (EV2(e)->size[0] <= 8)	/* (a point: its middle) */
		VectorCopy(vec3_origin, ofs);
	    else
		VectorSubtract(hull->clip_mins, EV2(e)->mins, ofs);
	    VectorAdd(ofs, EV1(t)->origin, ofs);
	    if (HL_InHull(hull, ofs, EV1(t)->angles, EV1(e)->origin) != CONTENTS_SOLID)
		continue;
	}
	hl_globals.time = (float)hls.time;
	hl_game.touch(t, e);
	if (e->isfree)
	    return;
	if (next && !next->prev)	/* it is gone: from the start */
	    next = a->triggers.next;
    }
    if (a->axis == -1)
	return;
    if (EV2(e)->absmax[a->axis] > a->dist)
	HL_TouchAreas(e, a->children[0]);
    if (EV2(e)->absmin[a->axis] < a->dist)
	HL_TouchAreas(e, a->children[1]);
}

static void
HL_SetAbsBox(hl_edict_t *e)
{
    int i;

    if (EV2(e)->solid == SOLID_BSP
	&& (EV1(e)->angles[0] || EV1(e)->angles[1] || EV1(e)->angles[2])) {
	float most = 0;
	for (i = 0; i < 3; i++) {
	    float v = fabsf(EV2(e)->mins[i]);
	    if (v > most)
		most = v;
	    v = fabsf(EV2(e)->maxs[i]);
	    if (v > most)
		most = v;
	}
	most *= 1.7321f;
	for (i = 0; i < 3; i++) {
	    EV2(e)->absmin[i] = EV1(e)->origin[i] - most;
	    EV2(e)->absmax[i] = EV1(e)->origin[i] + most;
	}
    } else {
	VectorAdd(EV1(e)->origin, EV2(e)->mins, EV2(e)->absmin);
	VectorAdd(EV1(e)->origin, EV2(e)->maxs, EV2(e)->absmax);
    }
    for (i = 0; i < 3; i++) {
	EV2(e)->absmin[i] -= 1;
	EV2(e)->absmax[i] += 1;
    }
}

void
HL_LinkEdict(hl_edict_t *e, qboolean touch)
{
    hl_area_t *a;

    HL_UnlinkEdict(e);
    if (e == hl_edicts || e->isfree)
	return;
    if (hl_game.set_abs_box)
	hl_game.set_abs_box(e);
    else
	HL_SetAbsBox(e);
    HL_FindLeafs(e);

    /* (water and ladders are not solid, and still are somewhere) */
    if (EV2(e)->solid == SOLID_NOT && EV2(e)->skin >= -1)
	return;
    if (EV2(e)->solid == SOLID_BSP
	&& (EV2(e)->modelindex <= 0 || EV2(e)->modelindex >= HL_MODELS
	    || !hls.models[EV2(e)->modelindex]))
	return;

    for (a = hl_areas; a->axis != -1;) {
	if (EV2(e)->absmin[a->axis] > a->dist)
	    a = a->children[0];
	else if (EV2(e)->absmax[a->axis] < a->dist)
	    a = a->children[1];
	else
	    break;
    }
    Link_Before(&hl_links[HL_NUM(e)], EV2(e)->solid == SOLID_TRIGGER ? &a->triggers : &a->solids);

    if (touch && !hl_touching) {
	hl_touching = 1;
	HL_TouchAreas(e, hl_areas);
	hl_touching = 0;
    }
}

/*
===============================================================================

CONTENTS

===============================================================================
*/
static void
HL_IntoModel(const vec3_t in, const vec3_t offset, const vec3_t angles, vec3_t out)
{
    vec3_t p, f, r, u;

    VectorSubtract(in, offset, p);
    if (angles && (angles[0] || angles[1] || angles[2])) {
	AngleVectors(angles, f, r, u);
	out[0] = DotProduct(p, f);
	out[1] = -DotProduct(p, r);
	out[2] = DotProduct(p, u);
    } else
	VectorCopy(p, out);
}

int
HL_InHull(hull_t *hull, const vec3_t offset, const vec3_t angles, const vec3_t p)
{
    vec3_t local;

    HL_IntoModel(p, offset, angles, local);
    return SV_HullPointContents(hull, hull->firstclipnode, local);
}

static int
HL_AreaContents(const vec3_t p, const hl_area_t *a, int contents)
{
    const hl_link_t *l;

    for (l = a->solids.next; l != &a->solids; l = l->next) {
	hl_edict_t *t = EDICT_OF(l);
	model_t *m;
	if (EV2(t)->solid != SOLID_NOT || EV2(t)->skin >= -1)
	    continue;
	m = hls.models[EV2(t)->modelindex];
	if (!m || m->type != mod_brush
	    || HL_BoxesApart(p, p, EV2(t)->absmin, EV2(t)->absmax))
	    continue;
	if (HL_InHull(&m->hulls[0], EV1(t)->origin, EV1(t)->angles, p) == CONTENTS_EMPTY)
	    continue;
	return EV2(t)->skin;
    }
    if (a->axis == -1)
	return contents;
    return HL_AreaContents(p, a->children[p[a->axis] > a->dist ? 0 : 1], contents);
}

int
HL_TruePointContents(const vec3_t p)
{
    int c;
    vec3_t at;

    VectorCopy(p, at);
    c = SV_HullPointContents(&hls.worldmodel->hulls[0],
			     hls.worldmodel->hulls[0].firstclipnode, at);
    return c == CONTENTS_SOLID ? c : HL_AreaContents(p, hl_areas, c);
}

int
HL_PointContents(const vec3_t p)
{
    int c = HL_TruePointContents(p);

    return c <= CONTENTS_CURRENT_0 && c >= CONTENTS_CURRENT_DOWN ? CONTENTS_WATER : c;
}

/*
===============================================================================

LINES AND BOXES

===============================================================================
*/
hull_t *
HL_HullForSize(const model_t *m, const vec3_t size)
{
    const hull_t *hull;

    if (size[0] <= 8)
	hull = &m->hulls[0];
    else if (size[0] <= 36)
	hull = size[2] <= 36 ? &m->hulls[3] : &m->hulls[1];
    else
	hull = &m->hulls[2];
    return (hull_t *)(hull->clipnodes ? hull : &m->hulls[0]);
}

/* A box as a hull */
hull_t *
HL_HullForBox(const vec3_t mins, const vec3_t maxs)
{
    static hull_t hull;
    static mclipnode_t nodes[6];
    static mplane_t planes[6];
    int i;

    if (!hull.clipnodes) {
	hull.clipnodes = nodes;
	hull.planes = planes;
	hull.firstclipnode = 0;
	hull.lastclipnode = 5;
	for (i = 0; i < 6; i++) {
	    int side = i & 1;
	    nodes[i].planenum = i;
	    nodes[i].children[side] = CONTENTS_EMPTY;
	    nodes[i].children[side ^ 1] = i != 5 ? i + 1 : CONTENTS_SOLID;
	    planes[i].type = i >> 1;
	    planes[i].normal[i >> 1] = 1;
	}
    }
    for (i = 0; i < 3; i++) {
	planes[2 * i].dist = maxs[i];
	planes[2 * i + 1].dist = mins[i];
    }
    return &hull;
}

static void
HL_TakeTrace(const trace_t *tr, const vec3_t start, const vec3_t end, hl_move_t *out)
{
    int i;

    memset(out, 0, sizeof(*out));
    out->allsolid = tr->allsolid;
    out->startsolid = tr->startsolid;
    out->inopen = tr->inopen;
    out->inwater = tr->inwater;
    out->fraction = tr->fraction;	/* (1 when it is solid all the way) */
    if (out->fraction == 1)
	VectorCopy(end, out->endpos);
    else
	for (i = 0; i < 3; i++)
	    out->endpos[i] = start[i] + out->fraction * (end[i] - start[i]);
    VectorCopy(tr->plane.normal, out->normal);
    out->dist = tr->plane.dist;		/* (as the hull has it) */
}

void
HL_HullTrace(hull_t *hull, const vec3_t offset, const vec3_t angles,
	     const vec3_t start, const vec3_t end, hl_move_t *out)
{
    trace_t tr;
    vec3_t from, to;
    int i;

    HL_IntoModel(start, offset, angles, from);
    HL_IntoModel(end, offset, angles, to);
    memset(&tr, 0, sizeof(tr));
    tr.fraction = 1;
    tr.allsolid = true;
    VectorCopy(to, tr.endpos);
    if (hull->firstclipnode < 0) {
	/* (all of one kind) */
	tr.allsolid = tr.startsolid = hull->firstclipnode == CONTENTS_SOLID;
    } else
	SV_RecursiveHullCheck(hull, hull->firstclipnode, 0, 1, from, to, &tr);

    HL_TakeTrace(&tr, start, end, out);
    if (tr.fraction < 1 && angles && (angles[0] || angles[1] || angles[2])) {
	vec3_t f, r, u;
	AngleVectors(angles, f, r, u);
	for (i = 0; i < 3; i++)
	    out->normal[i] = tr.plane.normal[0] * f[i] - tr.plane.normal[1] * r[i]
		+ tr.plane.normal[2] * u[i];
    }
}

void
HL_EdictPose(const hl_edict_t *e, studiopose_t *pose)
{
    memset(pose, 0, sizeof(*pose));
    pose->sequence = EV2(e)->sequence;
    pose->frame = EV2(e)->frame;
    pose->animtime = EV2(e)->animtime;
    pose->framerate = EV2(e)->framerate;
    memcpy(pose->controller, EV2(e)->controller, 4);
    memcpy(pose->blending, EV2(e)->blending, 2);
    pose->body = EV2(e)->body;
    pose->skin = EV2(e)->skin;
}

qboolean
HL_EdictBones(const hl_edict_t *e, bonemat_t *bones)
{
    const studio_t *st = EV2(e)->modelindex > 0 && EV2(e)->modelindex < HL_MODELS
	? Studio_Data(hls.models[EV2(e)->modelindex]) : NULL;
    const studioseq_t *seq;
    studiopose_t pose;
    vec3_t angles;

    if (!st)
	return false;
    HL_EdictPose(e, &pose);
    VectorCopy(EV1(e)->angles, angles);
    seq = Studio_Seq(st, pose.sequence);
    if (seq && (EV2(e)->flags & HL_FL_CLIENT)) {
	/* a player looks up and down by how he aims, and turns as a whole */
	const float lo = seq->blendstart[0], hi = seq->blendend[0];
	const float aim = (float)(int)(angles[PITCH] * 3);
	memset(pose.controller, 127, 4);
	pose.blending[1] = 0;
	if (aim < lo) {
	    angles[PITCH] -= lo / 3;
	    pose.blending[0] = 0;
	} else if (aim > hi) {
	    angles[PITCH] -= hi / 3;
	    pose.blending[0] = 255;
	} else {
	    angles[PITCH] = 0;
	    pose.blending[0] = hi - lo < 0.1f ? 127 : (byte)(255 * (aim - lo) / (hi - lo));
	}
    }
    pose.framerate = 0;		/* where the game last put it */
    pose.moves = true;
    Studio_Bones(st, &pose, seq ? Studio_Frame(seq, &pose, pose.animtime) : 0,
		 NULL, 0, 0, EV1(e)->origin, angles, bones);
    return true;
}

hl_move_t
HL_ClipTo(hl_edict_t *e, const vec3_t start, const vec3_t mins,
	  const vec3_t maxs, const vec3_t end, int type)
{
    static bonemat_t bones[STUDIO_BONES];
    hl_move_t tr;
    const model_t *m = EV2(e)->modelindex > 0 && EV2(e)->modelindex < HL_MODELS
	? hls.models[EV2(e)->modelindex] : NULL;
    vec3_t ofs, size;
    hull_t *hull;

    VectorSubtract(maxs, mins, size);
    if (EV2(e)->solid == SOLID_BSP && m && m->type == mod_brush) {
	hull = HL_HullForSize(m, size);
	if (hull == &m->hulls[0])
	    VectorCopy(EV1(e)->origin, ofs);
	else {
	    VectorSubtract(hull->clip_mins, mins, ofs);
	    VectorAdd(ofs, EV1(e)->origin, ofs);
	}
	HL_HullTrace(hull, ofs, EV1(e)->angles, start, end, &tr);
    } else {
	vec3_t bmins, bmaxs;
	VectorSubtract(EV2(e)->mins, maxs, bmins);
	VectorSubtract(EV2(e)->maxs, mins, bmaxs);
	hull = HL_HullForBox(bmins, bmaxs);
	HL_HullTrace(hull, EV1(e)->origin, NULL, start, end, &tr);
	/* A line is asked where on the model it goes in, and some models ask
	 * that of everything. */
	if (m && m->type == mod_studio
	    && ((!size[0] && !(type & HL_TRACE_BOXES))
		|| (Studio_Data(m)->hdr->flags & STUDIO_HITBOXES))
	    && Studio_Data(m)->hdr->numhitboxes > 0 && HL_EdictBones(e, bones)) {
	    trace_t hit;
	    vec3_t half;
	    int group;
	    VectorScale(size, 0.5f, half);
	    if (!size[0] && (EV2(e)->flags & HL_FL_CLIENT))	/* (sv_clienttrace) */
		half[0] = half[1] = half[2] = 0.5f;
	    Studio_TraceHitboxes(Studio_Data(m), bones, start, end, half, &hit, &group);
	    HL_TakeTrace(&hit, start, end, &tr);
	    tr.hitgroup = group;
	}
    }
    if (tr.fraction < 1 || tr.startsolid)
	tr.ent = e;
    return tr;
}

typedef struct {
    vec3_t boxmins, boxmaxs;	/* all the way */
    vec3_t mins, maxs;		/* of what moves */
    vec3_t mins2, maxs2;	/* of the same against monsters */
    const float *start, *end;
    hl_move_t trace;
    int type;
    hl_edict_t *skip;
} hl_sweep_t;

static void
HL_ClipAreas(hl_sweep_t *s, hl_area_t *a)
{
    hl_link_t *l, *next;

    for (l = a->solids.next; l != &a->solids; l = next) {
	hl_edict_t *t = EDICT_OF(l);
	hl_move_t tr;
	const int kind = s->type & 0xff;

	next = l->next;
	if (t == s->skip || EV2(t)->solid == SOLID_NOT || EV2(t)->solid == SOLID_TRIGGER)
	    continue;
	if (s->skip && EV3(s->skip)->groupinfo && EV3(t)->groupinfo
	    && ((EV3(s->skip)->groupinfo & EV3(t)->groupinfo) != 0) == hls.group_op)
	    continue;
	if (kind == HL_TRACE_WORLDONLY
	    && (EV2(t)->solid != SOLID_BSP || !(EV2(t)->flags & HL_FL_WORLDBRUSH)))
	    continue;
	if (kind == HL_TRACE_NOMONSTERS && EV2(t)->solid != SOLID_BSP
	    && EV2(t)->movetype != HL_MOVE_PUSHSTEP)	/* (crates count) */
	    continue;
	if (EV2(t)->solid == SOLID_BSP && (EV2(t)->flags & HL_FL_MONSTERCLIP)
	    && !(s->skip && (EV2(s->skip)->flags & HL_FL_MONSTERCLIP)))
	    continue;
	if ((s->type & HL_TRACE_NOGLASS) && EV2(t)->rendermode != HL_RENDER_NORMAL
	    && !(EV2(t)->flags & HL_FL_WORLDBRUSH))
	    continue;
	if (HL_BoxesApart(s->boxmins, s->boxmaxs, EV2(t)->absmin, EV2(t)->absmax))
	    continue;
	if (s->skip && EV2(s->skip)->size[0] && !EV2(t)->size[0])
	    continue;		/* points never interact */
	if (s->trace.allsolid)
	    return;
	if (s->skip) {
	    if (HL_EdictAt(EV2(t)->owner) == s->skip || HL_EdictAt(EV2(s->skip)->owner) == t)
		continue;
	    if (hl_game_new.should_collide
		&& !hl_game_new.should_collide(t, s->skip))
		continue;
	}
	tr = (EV2(t)->flags & HL_FL_MONSTER)
	    ? HL_ClipTo(t, s->start, s->mins2, s->maxs2, s->end, s->type)
	    : HL_ClipTo(t, s->start, s->mins, s->maxs, s->end, s->type);
	if (tr.allsolid || tr.startsolid || tr.fraction < s->trace.fraction) {
	    qboolean started = s->trace.startsolid;
	    s->trace = tr;
	    s->trace.ent = t;
	    if (started)
		s->trace.startsolid = true;
	}
    }
    if (a->axis == -1)
	return;
    if (s->boxmaxs[a->axis] > a->dist)
	HL_ClipAreas(s, a->children[0]);
    if (s->boxmins[a->axis] < a->dist)
	HL_ClipAreas(s, a->children[1]);
}

hl_move_t
HL_Move(const vec3_t start, const vec3_t mins, const vec3_t maxs,
	const vec3_t end, int type, hl_edict_t *skip)
{
    hl_sweep_t s;
    vec3_t to;
    float world;
    int i;

    memset(&s, 0, sizeof(s));
    s.trace = HL_ClipTo(hl_edicts, start, mins, maxs, end, type);
    if (!s.trace.fraction)
	return s.trace;

    /* What the world stops goes no further, and how far the rest lets it is
     * counted from there: seen where it begins in something solid. */
    VectorCopy(s.trace.endpos, to);
    world = s.trace.fraction;
    s.trace.fraction = 1;
    s.start = start;
    s.end = to;
    s.type = type;
    s.skip = skip;
    VectorCopy(mins, s.mins);
    VectorCopy(maxs, s.maxs);
    if ((type & 0xff) == HL_TRACE_MISSILE)
	for (i = 0; i < 3; i++) {
	    s.mins2[i] = -15;
	    s.maxs2[i] = 15;
	}
    else {
	VectorCopy(mins, s.mins2);
	VectorCopy(maxs, s.maxs2);
    }
    for (i = 0; i < 3; i++) {
	if (to[i] > start[i]) {
	    s.boxmins[i] = start[i] + s.mins2[i] - 1;
	    s.boxmaxs[i] = to[i] + s.maxs2[i] + 1;
	} else {
	    s.boxmins[i] = to[i] + s.mins2[i] - 1;
	    s.boxmaxs[i] = start[i] + s.maxs2[i] + 1;
	}
    }
    HL_ClipAreas(&s, hl_areas);
    s.trace.fraction *= world;
    /* (the game reads it after a step that was refused: who was in the way) */
    hl_globals.trace_ent = HL_Ref(s.trace.ent);
    return s.trace;
}

hl_edict_t *
HL_TestPosition(hl_edict_t *e)
{
    hl_move_t tr = HL_Move(EV1(e)->origin, EV2(e)->mins, EV2(e)->maxs, EV1(e)->origin,
			   HL_TRACE_NORMAL, e);

    return tr.startsolid ? (tr.ent ? tr.ent : hl_edicts) : NULL;
}

/* The texture a line hits first */
static const char *
HL_TextureIn(const model_t *m, const mnode_t *node, const vec3_t start, const vec3_t end)
{
    float front, back, frac;
    vec3_t mid;
    const mplane_t *plane;
    const char *found;
    int i, side;

    if (node->contents < 0)
	return NULL;
    plane = node->plane;
    front = DotProduct(start, plane->normal) - plane->dist;
    back = DotProduct(end, plane->normal) - plane->dist;
    side = front < 0;
    if ((back < 0) == side)
	return HL_TextureIn(m, node->children[side], start, end);
    frac = front / (front - back);
    for (i = 0; i < 3; i++)
	mid[i] = start[i] + (end[i] - start[i]) * frac;
    found = HL_TextureIn(m, node->children[side], start, mid);
    if (found)
	return found;
    for (i = 0; i < node->numsurfaces; i++) {
	const msurface_t *s = m->surfaces + node->firstsurface + i;
	int ds, dt;
	if (s->flags & SURF_DRAWTILED)
	    continue;
	ds = (int)(DotProduct(mid, s->texinfo->vecs[0]) + s->texinfo->vecs[0][3]);
	dt = (int)(DotProduct(mid, s->texinfo->vecs[1]) + s->texinfo->vecs[1][3]);
	if (ds < s->texturemins[0] || dt < s->texturemins[1])
	    continue;
	if (ds - s->texturemins[0] > s->extents[0]
	    || dt - s->texturemins[1] > s->extents[1])
	    continue;
	return s->texinfo->texture->name;
    }
    return HL_TextureIn(m, node->children[!side], mid, end);
}

const char *
HL_TraceTexture(const model_t *m, const vec3_t origin, const vec3_t angles,
		const vec3_t start, const vec3_t end)
{
    vec3_t from, to;

    if (!m || m->type != mod_brush)
	return NULL;
    HL_IntoModel(start, origin, angles, from);
    HL_IntoModel(end, origin, angles, to);
    return HL_TextureIn(m, m->nodes + m->hulls[0].firstclipnode, from, to);
}

/* (forget.h) */
void HL_WorldForget(void)
{
   FORGET(hl_areas);
   FORGET(hl_numareas);
   FORGET(hl_links);
   FORGET(hl_touching);
}
