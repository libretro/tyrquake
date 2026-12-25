/*
Copyright (C) 1996-1997  Id Software, Inc.
Copyright (C) 1997-1998  Raven Software Corp.
Copyright (C) 2005-2026  O.Sezer <sezero@users.sourceforge.net> and others
Copyright (C) 2026 The libretro team

This program is free software; you can redistribute it and/or
modify it under the terms of the GNU General Public License
as published by the Free Software Foundation; either version 2
of the License, or (at your option) any later version.

See the GNU General Public License for more details.
*/
/* h2_world.c -- who is where in Hexen II, and what is in the way
 *
 * Out of Hammer of Thyrion (uHexen2), for this core.
 */

#include "h2_local.h"
#include "savestate.h"

typedef struct
{
	vec3_t		boxmins, boxmaxs;/* enclose the test object along entire move */
	float		*mins, *maxs;	/* size of the moving object */
	vec3_t		mins2, maxs2;	/* size when clipping against mosnters */
	float		*start, *end;
	h2_trace_t		trace;
	int			type;
	h2_edict_t		*passedict;
} h2_moveclip_t;

static int H2_SV_HullPointContents (hull_t *hull, int num, vec3_t p);

/*
===============================================================================

HULL BOXES

===============================================================================
*/

static	hull_t		h2_box_hull;
static	mclipnode_t	h2_box_clipnodes[6];
static	mplane_t	h2_box_planes[6];
static	int			h2_move_type;

/*
===================
SV_InitBoxHull

Set up the planes and clipnodes so that the six floats of a bounding box
can just be stored out and get a proper hull_t structure.
===================
*/
static void H2_SV_InitBoxHull (void)
{
	int		i;
	int		side;

	h2_box_hull.clipnodes = h2_box_clipnodes;
	h2_box_hull.planes = h2_box_planes;
	h2_box_hull.firstclipnode = 0;
	h2_box_hull.lastclipnode = 5;

	for (i = 0; i < 6; i++)
	{
		h2_box_clipnodes[i].planenum = i;

		side = i & 1;

		h2_box_clipnodes[i].children[side] = CONTENTS_EMPTY;
		if (i != 5)
			h2_box_clipnodes[i].children[side^1] = i + 1;
		else
			h2_box_clipnodes[i].children[side^1] = CONTENTS_SOLID;

		h2_box_planes[i].type = i>>1;
		h2_box_planes[i].normal[i>>1] = 1;
	}
}

/*
===================
SV_HullForBox

To keep everything totally uniform, bounding boxes are turned into small
BSP trees instead of being compared directly.
===================
*/
static hull_t	*H2_SV_HullForBox (vec3_t mins, vec3_t maxs)
{
	h2_box_planes[0].dist = maxs[0];
	h2_box_planes[1].dist = mins[0];
	h2_box_planes[2].dist = maxs[1];
	h2_box_planes[3].dist = mins[1];
	h2_box_planes[4].dist = maxs[2];
	h2_box_planes[5].dist = mins[2];

	return &h2_box_hull;
}

/*
================
SV_HullForEntity

Returns a hull that can be used for testing or clipping an object of mins/maxs
size.
Offset is filled in to contain the adjustment that must be added to the
testing object's origin to get a point to use with the returned hull.
================
*/
static hull_t *H2_SV_HullForEntity (h2_edict_t *ent, vec3_t mins, vec3_t maxs, vec3_t offset, h2_edict_t *move_ent)
{
	model_t	*model;
	vec3_t		size;
	vec3_t		hullmins, hullmaxs;
	hull_t		*hull;
	int			idx;

	/* decide which clipping hull to use, based on the size */
	if (ent->v.solid == H2_SOLID_BSP)
	{	/* explicit hulls in the BSP model */
		if (ent->v.movetype != H2_MOVETYPE_PUSH)
			Host_Error ("SOLID_BSP without MOVETYPE_PUSH");

		model = h2_sv.models[ (int)ent->v.modelindex ];

		if (!model || model->type != mod_brush)
			Host_Error ("SOLID_BSP with a non bsp model");

		VectorSubtract (maxs, mins, size);

		/* THIS IS WHERE THE MONSTER STEPPING ERROR WAS- IN CHECKBOTTOM, */
		/* A '0 0 0' MINS AND MAXS WERE SENT, BUT HERE, IT LOOKS TO SEE */
		/* IF THE MONSTER HAS A HULL AND CALCULATES THE OFFSET FROM */
		/* THE HULL MINS AND MAXS AND THE PASSED MINS AND MAXS, */
		/* THIS WILL INCORRECTLY OFFSET THE TEST MOVE BY THE MINS AND */
		/* MAXS OF THE MONSTER!  WILL CHECK FOR SIDE EFFECTS... */

		if (move_ent->v.hull)	/* Entity is specifying which hull to use */
		{
			idx = move_ent->v.hull-1;
			hull = &model->hulls[idx];
			if (!hull)  /* Invalid hull */
			{
				Con_Printf ("ERROR: hull %d is null.\n", idx);
				hull = &model->hulls[0];
			}
		}
		else	/* Using the old way uses size to determine hull to use */
		{
		/* if ((int)move_ent->v.flags & FL_MONSTER) */
		/* Con_DPrintf("ERROR: auto-detecing hull for monster!\n"); */
			if (size[0] < 3) /* Point */
				hull = &model->hulls[0];
			else if ( (size[0] <= 8) && ((int)(h2_sv.edicts->v.spawnflags) & 1) )  /* Pentacles */
				hull = &model->hulls[4];
			else if (size[0] <= 32 && size[2] <= 28) /* Half Player */
				hull = &model->hulls[3];
			else if (size[0] <= 32) /* Full Player */
				hull = &model->hulls[1];
			else /* Golem */
				hull = &model->hulls[5];
		}

	/* calculate an offset value to center the origin: */
		VectorSubtract (hull->clip_mins, mins, offset);
		if ((int)move_ent->v.flags & H2_FL_MONSTER)
		{
			if (offset[0] != 0 || offset[1] != 0)
			{
			/* Con_DPrintf("ERROR: Non-zero offset (%f,%f,%f)!!!\n", */
			/* offset[0], offset[1], offset[2]); */
			/* 524288 (FL_MISMATCHEDBOUNDS ?) is an abandoned H2MP flag? */
			/* if ((int)move_ent->v.flags2 & 524288) */
				offset[0] = 0;
				offset[1] = 0;
			}
		}
		VectorAdd (offset, ent->v.origin, offset);
	}
	else
	{	/* create a temp hull from bounding box sizes */
		VectorSubtract (ent->v.mins, maxs, hullmins);
		VectorSubtract (ent->v.maxs, mins, hullmaxs);
		hull = H2_SV_HullForBox (hullmins, hullmaxs);

		VectorCopy (ent->v.origin, offset);
	}

	return hull;
}

/*
===============================================================================

ENTITY AREA CHECKING

===============================================================================
*/

static	h2_areanode_t	h2_sv_areanodes[H2_AREA_NODES];
static	int			h2_sv_numareanodes;

/*
===============
SV_CreateAreaNode

===============
*/
static h2_areanode_t *H2_SV_CreateAreaNode (int depth, vec3_t mins, vec3_t maxs)
{
	h2_areanode_t	*anode;
	vec3_t		size;
	vec3_t		mins1, maxs1, mins2, maxs2;

	anode = &h2_sv_areanodes[h2_sv_numareanodes];
	h2_sv_numareanodes++;

	ClearLink (&anode->trigger_edicts);
	ClearLink (&anode->solid_edicts);

	if (depth == H2_AREA_DEPTH)
	{
		anode->axis = -1;
		anode->children[0] = anode->children[1] = NULL;
		return anode;
	}

	VectorSubtract (maxs, mins, size);
	if (size[0] > size[1])
		anode->axis = 0;
	else
		anode->axis = 1;

	anode->dist = 0.5 * (maxs[anode->axis] + mins[anode->axis]);
	VectorCopy (mins, mins1);
	VectorCopy (mins, mins2);
	VectorCopy (maxs, maxs1);
	VectorCopy (maxs, maxs2);

	maxs1[anode->axis] = mins2[anode->axis] = anode->dist;

	anode->children[0] = H2_SV_CreateAreaNode (depth+1, mins2, maxs2);
	anode->children[1] = H2_SV_CreateAreaNode (depth+1, mins1, maxs1);

	return anode;
}

/*
===============
SV_ClearWorld

===============
*/
void H2_SV_ClearWorld (void)
{
	H2_SV_InitBoxHull ();

	memset (h2_sv_areanodes, 0, sizeof(h2_sv_areanodes));
	h2_sv_numareanodes = 0;
	H2_SV_CreateAreaNode (0, h2_sv.worldmodel->mins, h2_sv.worldmodel->maxs);
}

/*
===============
SV_UnlinkEdict

===============
*/
static link_t	**sv_link_next;
static link_t	**sv_link_prev;

void H2_SV_UnlinkEdict (h2_edict_t *ent)
{
	if (!ent->area.prev)
		return;		/* not linked in anywhere */
	RemoveLink (&ent->area);
	if (sv_link_next && *sv_link_next == &ent->area)
		*sv_link_next = ent->area.next;
	if (sv_link_prev && *sv_link_prev == &ent->area)
		*sv_link_prev = ent->area.prev;
	ent->area.prev = ent->area.next = NULL;
}

/*
====================
SV_TouchLinks
====================
*/
static void H2_SV_TouchLinks (h2_edict_t *ent, h2_areanode_t *node)
{
	link_t		*l, *lnext;
	h2_edict_t		*touch;
	int			old_self, old_other;

loc0:
	/* touch linked edicts */
	sv_link_next = &lnext;
	for (l = node->trigger_edicts.next ; l != &node->trigger_edicts ; l = lnext)
	{
		if (!l)
		{
		/* my area got removed out from under me! */
			Con_Printf ("%s: encountered NULL link!\n", __func__);
			break;
		}

		lnext = l->next;
		touch = H2_EDICT_FROM_AREA(l);
		if (touch == ent)
			continue;
		if (!touch->v.touch || touch->v.solid != H2_SOLID_TRIGGER)
			continue;
		if (ent->v.absmin[0] > touch->v.absmax[0]
				|| ent->v.absmin[1] > touch->v.absmax[1]
				|| ent->v.absmin[2] > touch->v.absmax[2]
				|| ent->v.absmax[0] < touch->v.absmin[0]
				|| ent->v.absmax[1] < touch->v.absmin[1]
				|| ent->v.absmax[2] < touch->v.absmin[2] )
			continue;

		old_self = *h2_sv_globals.self;
		old_other = *h2_sv_globals.other;

		*h2_sv_globals.self = H2_EDICT_TO_PROG(touch);
		*h2_sv_globals.other = H2_EDICT_TO_PROG(ent);
		*h2_sv_globals.time = h2_sv.time;
		H2_PR_ExecuteProgram (touch->v.touch);

		*h2_sv_globals.self = old_self;
		*h2_sv_globals.other = old_other;
	}

	sv_link_next = NULL;

	/* recurse down both sides */
	if (node->axis == -1)
		return;

	/* LordHavoc: optimized recursion */
	/* if (ent->v.absmax[node->axis] > node->dist) SV_TouchLinks (ent, node->children[0]); */
	/* if (ent->v.absmin[node->axis] < node->dist) SV_TouchLinks (ent, node->children[1]); */
	if (ent->v.absmax[node->axis] > node->dist)
	{
		if (ent->v.absmin[node->axis] < node->dist)
			H2_SV_TouchLinks(ent, node->children[1]); /* order reversed to reduce code */
		node = node->children[0];
		goto loc0;
	}
	else
	{
		if (ent->v.absmin[node->axis] < node->dist)
		{
			node = node->children[1];
			goto loc0;
		}
	}
}

/*
===============
SV_FindTouchedLeafs

===============
*/
static void H2_SV_FindTouchedLeafs (h2_edict_t *ent, mnode_t *node)
{
	mplane_t	*splitplane;
	mleaf_t		*leaf;
	int			sides;
	int			leafnum;

loc0:
	if (node->contents == CONTENTS_SOLID)
		return;

	/* add an efrag if the node is a leaf */

	if (node->contents < 0)
	{
		if (ent->num_leafs == H2_MAX_ENT_LEAFS)
			return;

		leaf = (mleaf_t *)node;
		leafnum = leaf - h2_sv.worldmodel->leafs - 1;

		ent->leafnums[ent->num_leafs] = leafnum;
		ent->num_leafs++;
		return;
	}

	/* NODE_MIXED */

	splitplane = node->plane;
	sides = BOX_ON_PLANE_SIDE(ent->v.absmin, ent->v.absmax, splitplane);

	/* recurse down the contacted sides */
	/* LordHavoc: optimized recursion */
	/* if (sides & 1) SV_FindTouchedLeafs (ent, node->children[0]); */
	/* if (sides & 2) SV_FindTouchedLeafs (ent, node->children[1]); */
	switch (sides)
	{
	case 1:
		node = node->children[0];
		goto loc0;
	case 2:
		node = node->children[1];
		goto loc0;
	default: /* 3 */
		if (node->children[0]->contents != CONTENTS_SOLID)
			H2_SV_FindTouchedLeafs (ent, node->children[0]);
		node = node->children[1];
		goto loc0;
	}
}

/*
===============
SV_LinkEdict

===============
*/
void H2_SV_LinkEdict (h2_edict_t *ent, qboolean touch_triggers)
{
	h2_areanode_t	*node;

	if (ent->area.prev)
		H2_SV_UnlinkEdict (ent);	/* unlink from old position */

	if (ent == h2_sv.edicts)
		return;		/* don't add the world */

	if (ent->free)
		return;

	/* set the abs box */
	if (ent->v.solid == H2_SOLID_BSP &&
		(ent->v.angles[0] || ent->v.angles[1] || ent->v.angles[2]) )
	{	/* expand for rotation */
		float		v, maxv;
		int			i;

		maxv = 0;
		for (i = 0; i < 3; i++)
		{
			v = fabs(ent->v.mins[i]);
			if (v > maxv)
				maxv = v;
			v = fabs(ent->v.maxs[i]);
			if (v > maxv)
				maxv = v;
		}
		for (i = 0; i < 3; i++)
		{
			ent->v.absmin[i] = ent->v.origin[i] - maxv;
			ent->v.absmax[i] = ent->v.origin[i] + maxv;
		}
	}
	else
	{
		VectorAdd (ent->v.origin, ent->v.mins, ent->v.absmin);
		VectorAdd (ent->v.origin, ent->v.maxs, ent->v.absmax);
	}

/* to make items easier to pick up and allow them to be grabbed off */
/* of shelves, the abs sizes are expanded */

	if ((int)ent->v.flags & H2_FL_ITEM)
	{
		ent->v.absmin[0] -= 15;
		ent->v.absmin[1] -= 15;
		ent->v.absmax[0] += 15;
		ent->v.absmax[1] += 15;
	}
	else
	{	/* because movement is clipped an epsilon away from an actual edge, */
		/* we must fully check even when bounding boxes don't quite touch */
		ent->v.absmin[0] -= 1;
		ent->v.absmin[1] -= 1;
		ent->v.absmin[2] -= 1;
		ent->v.absmax[0] += 1;
		ent->v.absmax[1] += 1;
		ent->v.absmax[2] += 1;
	}

	/* link to PVS leafs */
	ent->num_leafs = 0;
	if (ent->v.modelindex)
		H2_SV_FindTouchedLeafs (ent, h2_sv.worldmodel->nodes);

	if (ent->v.solid == H2_SOLID_NOT)
		return;

	/* find the first node that the ent's box crosses */
	node = h2_sv_areanodes;
	while (1)
	{
		if (node->axis == -1)
			break;
		if (ent->v.absmin[node->axis] > node->dist)
			node = node->children[0];
		else if (ent->v.absmax[node->axis] < node->dist)
			node = node->children[1];
		else
			break;		/* crosses the node */
	}

	/* link it in */

	if (ent->v.solid == H2_SOLID_TRIGGER)
		InsertLinkBefore (&ent->area, &node->trigger_edicts);
	else
		InsertLinkBefore (&ent->area, &node->solid_edicts);

	/* if touch_triggers, touch all entities at this node and decend for more */
	if (touch_triggers)
		H2_SV_TouchLinks ( ent, h2_sv_areanodes );
}

/*
===============================================================================

POINT TESTING IN HULLS

===============================================================================
*/

/*
==================
SV_HullPointContents

==================
*/
static int H2_SV_HullPointContents (hull_t *hull, int num, vec3_t p)
{
	float		d;
	mclipnode_t	*node;
	mplane_t	*plane;

	while (num >= 0)
	{
		if (num < hull->firstclipnode || num > hull->lastclipnode)
			Host_Error ("%s: bad node number", __func__);

		node = hull->clipnodes + num;
		plane = hull->planes + node->planenum;

		if (plane->type < 3)
			d = p[plane->type] - plane->dist;
		else
			d = H2_Dot(plane->normal, p) - plane->dist;
		if (d < 0)
			num = node->children[1];
		else
			num = node->children[0];
	}

	return num;
}

/*
==================
SV_PointContents

==================
*/
int H2_SV_PointContents (vec3_t p)
{
	int		cont;

	cont = H2_SV_HullPointContents (&h2_sv.worldmodel->hulls[0], 0, p);
	if (cont <= CONTENTS_CURRENT_0 && cont >= CONTENTS_CURRENT_DOWN)
		cont = CONTENTS_WATER;
	return cont;
}

/*
============
SV_TestEntityPosition

This could be a lot more efficient...
FIXME!!!  For rotating doors, this is totally inaccurate
============
*/
h2_edict_t	*H2_SV_TestEntityPosition (h2_edict_t *ent)
{
	h2_trace_t	trace;

	trace = H2_SV_Move (ent->v.origin, ent->v.mins, ent->v.maxs, ent->v.origin, 0, ent);

	if (trace.startsolid)
	{
	/* Con_DPrintf("%s inside check\n", PR_GetString(trace.ent->v.classname)); */
		return h2_sv.edicts;
	}

	return NULL;
}

/*
===============================================================================

LINE TESTING IN HULLS

===============================================================================
*/

static void WackyBugFixer(float *p1, float *p2, float *frac, float *mid)
{
	int i;

	for (i = 0; i < 3; i++)
		mid[i] = p1[i] + (*frac)*(p2[i] - p1[i]);
}

/*
==================
SV_RecursiveHullCheck

==================
*/
qboolean H2_SV_RecursiveHullCheck (hull_t *hull, int num, float p1f, float p2f, vec3_t p1, vec3_t p2, h2_trace_t *trace)
{
	mclipnode_t	*node;
	mplane_t	*plane;
	float		t1, t2;
	float		frac;
	int			i;
	vec3_t		mid;
	int			side;
	float		midf;
	int			contents;

loc0: /* optimized recursion */

/* check for empty */
	if (num < 0)
	{
		if (num != CONTENTS_SOLID)
		{
			trace->allsolid = false;
			if (num == CONTENTS_EMPTY)
				trace->inopen = true;
			else
				trace->inwater = true;
		}
		else
			trace->startsolid = true;

		return true;		/* empty */
	}

	if (num < hull->firstclipnode || num > hull->lastclipnode)
		Host_Error ("%s: bad node number", __func__);

/* find the point distances */

	node = hull->clipnodes + num;
	plane = hull->planes + node->planenum;

	if (plane->type < 3)
	{
		t1 = p1[plane->type] - plane->dist;
		t2 = p2[plane->type] - plane->dist;
	}
	else
	{
		t1 = H2_Dot(plane->normal, p1) - plane->dist;
		t2 = H2_Dot(plane->normal, p2) - plane->dist;
	}

	if (t1 >= 0 && t2 >= 0)
	{
		/* return SV_RecursiveHullCheck (hull, node->children[0], p1f, p2f, p1, p2, trace); */
		num = node->children[0];
		goto loc0;
	}
	if (t1 < 0 && t2 < 0)
	{
		/* return SV_RecursiveHullCheck (hull, node->children[1], p1f, p2f, p1, p2, trace); */
		num = node->children[1];
		goto loc0;
	}

/* put the crosspoint DIST_EPSILON pixels on the near side */
	side = (t1 < 0);
	if (side)
		frac = (t1 + DIST_EPSILON)/(t1-t2);
	else
		frac = (t1 - DIST_EPSILON)/(t1-t2);
	if (frac < 0)
		frac = 0;
	else if (frac > 1)
		frac = 1;

	midf = p1f + (p2f - p1f)*frac;
	for (i = 0; i < 3; i++)
		mid[i] = p1[i] + frac*(p2[i] - p1[i]);

/* move up to the node */
	if (!H2_SV_RecursiveHullCheck (hull, node->children[side], p1f, midf, p1, mid, trace) )
		return false;

	/* LordHavoc: this recursion can not be optimized because mid would need to be duplicated on a stack */
	contents = H2_SV_HullPointContents (hull, node->children[side^1], mid);
/* if (contents != CONTENTS_SOLID && (contents == CONTENTS_WATER || move_type != MOVE_WATER)) */
	if (contents != CONTENTS_SOLID)
		/* go past the node */
		return H2_SV_RecursiveHullCheck (hull, node->children[side^1], midf, p2f, mid, p2, trace);

	if (trace->allsolid)
		return false;		/* never got out of the solid area */

/* the other side of the node is solid, this is the impact point */

	if (!side)
	{
		VectorCopy (plane->normal, trace->plane.normal);
		trace->plane.dist = plane->dist;
	}
	else
	{
		H2_Negate (plane->normal, trace->plane.normal);
		trace->plane.dist = -plane->dist;
	}

/* while (SV_HullPointContents (hull, hull->firstclipnode, mid) == CONTENTS_SOLID) */
	while (1)
	{
	/* shouldn't really happen, but does occasionally */
		contents = H2_SV_HullPointContents (hull, hull->firstclipnode, mid);
	/* if (contents != CONTENTS_SOLID && (contents == CONTENTS_WATER || move_type != MOVE_WATER)) */
		if (contents != CONTENTS_SOLID)
			break;

		frac -= 0.1;
		if (frac < 0)
		{
			trace->fraction = midf;
			VectorCopy (mid, trace->endpos);
			Con_DPrintf ("backup past 0\n");
			return false;
		}
		midf = p1f + (p2f - p1f)*frac;

	/* for (i = 0; i < 3; i++) */
	/* mid[i] = p1[i] + frac * (p2[i] - p1[i]); */

		WackyBugFixer(p1, p2, &frac, mid);
	}

	trace->fraction = midf;
	VectorCopy (mid, trace->endpos);

	return false;
}

/*
==================
SV_ClipMoveToEntity

Handles selection or creation of a clipping hull, and offseting (and
eventually rotation) of the end points
==================
*/
static h2_trace_t H2_SV_ClipMoveToEntity (h2_edict_t *ent, vec3_t start, vec3_t mins, vec3_t maxs, vec3_t end, h2_edict_t *move_ent)
{
	h2_trace_t		trace;
	vec3_t		offset;
	vec3_t		start_l, end_l;
	hull_t		*hull;

/* fill in a default trace */
	memset (&trace, 0, sizeof(h2_trace_t));
	trace.fraction = 1;
	trace.allsolid = true;
	VectorCopy (end, trace.endpos);

/* get the clipping hull */
	hull = H2_SV_HullForEntity (ent, mins, maxs, offset, move_ent);

	VectorSubtract (start, offset, start_l);
	VectorSubtract (end, offset, end_l);

	/* rotate start and end into the models frame of reference */
	if (ent->v.solid == H2_SOLID_BSP &&
		(fabs(ent->v.angles[0]) > 1 || fabs(ent->v.angles[1]) > 1 || fabs(ent->v.angles[2]) > 1) )
	{
		vec3_t	forward, right, up;
		vec3_t	temp;

		AngleVectors (ent->v.angles, forward, right, up);

		VectorCopy (start_l, temp);
		start_l[0] = DotProduct (temp, forward);
		start_l[1] = -DotProduct (temp, right);
		start_l[2] = DotProduct (temp, up);

		VectorCopy (end_l, temp);
		end_l[0] = DotProduct (temp, forward);
		end_l[1] = -DotProduct (temp, right);
		end_l[2] = DotProduct (temp, up);
	}

/* trace a line through the apropriate clipping hull */
	H2_SV_RecursiveHullCheck (hull, hull->firstclipnode, 0, 1, start_l, end_l, &trace);

	if (h2_move_type == H2_MOVE_WATER)
	{
		if (H2_SV_PointContents (trace.endpos) != CONTENTS_WATER)
		{
			VectorCopy(start_l, trace.endpos);
			trace.fraction = 0;
		}
	}

	/* rotate endpos back to world frame of reference */
	if (ent->v.solid == H2_SOLID_BSP &&
		(fabs(ent->v.angles[0]) > 1 || fabs(ent->v.angles[1]) > 1 || fabs(ent->v.angles[2]) > 1) )
	{
		vec3_t	a;
		vec3_t	forward, right, up;
		vec3_t	temp;

		if (trace.fraction != 1)
		{
			H2_Negate (ent->v.angles, a);
			AngleVectors (a, forward, right, up);

			VectorCopy (trace.endpos, temp);
			trace.endpos[0] = DotProduct (temp, forward);
			trace.endpos[1] = -DotProduct (temp, right);
			trace.endpos[2] = DotProduct (temp, up);

			VectorCopy (trace.plane.normal, temp);
			trace.plane.normal[0] = DotProduct (temp, forward);
			trace.plane.normal[1] = -DotProduct (temp, right);
			trace.plane.normal[2] = DotProduct (temp, up);
		}
	}

/* fix trace up by the offset */
	if (trace.fraction != 1)
		VectorAdd (trace.endpos, offset, trace.endpos);

/* did we clip the move? */
	if (trace.fraction < 1 || trace.startsolid)
		trace.ent = ent;

	return trace;
}

/*
====================
SV_ClipToLinks

Mins and maxs enclose the entire area swept by the move
====================
*/
static void H2_SV_ClipToLinks (h2_areanode_t *node, h2_moveclip_t *clip)
{
	link_t		*l, *next;
	h2_edict_t		*touch;
	h2_trace_t		trace;

loc0: /* optimized recursion */

/* touch linked edicts */
	for (l = node->solid_edicts.next ; l != &node->solid_edicts ; l = next)
	{
		next = l->next;
		touch = H2_EDICT_FROM_AREA(l);
		if (touch->v.solid == H2_SOLID_NOT)
			continue;
		if (touch == clip->passedict)
			continue;
		if (touch->v.solid == H2_SOLID_TRIGGER)
			Host_Error ("Trigger in clipping list (%s)", H2_PR_GetString(touch->v.classname));

		if ((clip->type == H2_MOVE_NOMONSTERS || clip->type == H2_MOVE_PHASE)
				&& touch->v.solid != H2_SOLID_BSP)
			continue;

		if (clip->boxmins[0] > touch->v.absmax[0]
				|| clip->boxmins[1] > touch->v.absmax[1]
				|| clip->boxmins[2] > touch->v.absmax[2]
				|| clip->boxmaxs[0] < touch->v.absmin[0]
				|| clip->boxmaxs[1] < touch->v.absmin[1]
				|| clip->boxmaxs[2] < touch->v.absmin[2] )
			continue;

		if (clip->passedict && clip->passedict->v.size[0] && !touch->v.size[0])
			continue;	/* points never interact */

	/* might intersect, so do an exact clip */
		if (clip->trace.allsolid)
			return;
		if (clip->passedict)
		{
			if (H2_PROG_TO_EDICT(touch->v.owner) == clip->passedict)
				continue;	/* don't clip against own missiles */
			if (H2_PROG_TO_EDICT(clip->passedict->v.owner) == touch)
				continue;	/* don't clip against owner */
		}

		if ((int)touch->v.flags & H2_FL_MONSTER)
			trace = H2_SV_ClipMoveToEntity (touch, clip->start, clip->mins2, clip->maxs2, clip->end, touch);
		else
			trace = H2_SV_ClipMoveToEntity (touch, clip->start, clip->mins, clip->maxs, clip->end, touch);
		if (trace.allsolid || trace.startsolid || trace.fraction < clip->trace.fraction)
		{
			trace.ent = touch;
			if (clip->trace.startsolid)
			{
				clip->trace = trace;
				clip->trace.startsolid = true;
			}
			else
				clip->trace = trace;
		}
		else if (trace.startsolid)
			clip->trace.startsolid = true;
	}

/* recurse down both sides */
	if (node->axis == -1)
		return;

	if ( clip->boxmaxs[node->axis] > node->dist )
	{
		/* SV_ClipToLinks ( node->children[0], clip ); */
		if (clip->boxmins[node->axis] < node->dist)
			H2_SV_ClipToLinks(node->children[1], clip);
		node = node->children[0];
		goto loc0;
	}
	else if ( clip->boxmins[node->axis] < node->dist )
	{
		/* SV_ClipToLinks ( node->children[1], clip ); */
		node = node->children[1];
		goto loc0;
	}
}

/*
==================
SV_MoveBounds
==================
*/
static void H2_SV_MoveBounds (vec3_t start, vec3_t mins, vec3_t maxs, vec3_t end, vec3_t boxmins, vec3_t boxmaxs)
{
	int		i;

	for (i = 0; i < 3; i++)
	{
		if (end[i] > start[i])
		{
			boxmins[i] = start[i] + mins[i] - 1;
			boxmaxs[i] = end[i] + maxs[i] + 1;
		}
		else
		{
			boxmins[i] = end[i] + mins[i] - 1;
			boxmaxs[i] = start[i] + maxs[i] + 1;
		}
	}
}

/*
==================
SV_Move
==================
*/
h2_trace_t H2_SV_Move (vec3_t start, vec3_t mins, vec3_t maxs, vec3_t end, int type, h2_edict_t *passedict)
{
	h2_moveclip_t	clip;
	int			i;

/* type = MOVE_WATER; */
	memset ( &clip, 0, sizeof ( h2_moveclip_t ) );

	h2_move_type = type;
/* clip to world */
	clip.trace = H2_SV_ClipMoveToEntity ( h2_sv.edicts, start, mins, maxs, end, passedict );

	clip.start = start;
	clip.end = end;
	clip.mins = mins;
	clip.maxs = maxs;
	clip.type = type;
	clip.passedict = passedict;

	if (type == H2_MOVE_MISSILE || type == H2_MOVE_PHASE)
	{
	/* Larger for projectiles against monsters */
		for (i = 0; i < 3; i++)
		{
			clip.mins2[i] = -15;
			clip.maxs2[i] = 15;
		}
	}
	else
	{
		VectorCopy (mins, clip.mins2);
		VectorCopy (maxs, clip.maxs2);
	}

/* create the bounding box of the entire move */
	H2_SV_MoveBounds ( start, clip.mins2, clip.maxs2, end, clip.boxmins, clip.boxmaxs );

/* clip to entities */
	H2_SV_ClipToLinks ( h2_sv_areanodes, &clip );

	return clip.trace;
}

#define	H2_STEPSIZE	18

/*
=============
SV_CheckBottom

Returns false if any part of the bottom of the entity is off an edge that
is not a staircase.
=============
*/
qboolean H2_SV_CheckBottom (h2_edict_t *ent)
{
	/* By this point, ent has been moved to its new position after the */
	/* move, and adjusted for steps */
/*	model_t	*model;
	hull_t	*wclip_hull;
	int	index;
	vec3_t	check, size; */
	vec3_t	mins, maxs, start, stop;
	h2_trace_t	trace;
	int	x, y;
	float	mid, bottom;
	float	save_hull;

	VectorAdd (ent->v.origin, ent->v.mins, mins);
	VectorAdd (ent->v.origin, ent->v.maxs, maxs);

/*	// Make it use the clipping hull's size, not their bounding box...
	model = sv.models[ (int)sv.edicts->v.modelindex ];
	VectorSubtract (ent->v.maxs, ent->v.mins, size);
	if (ent->v.hull)
	{
		index = ent->v.hull-1;
		wclip_hull = &model->hulls[index];
		if (!wclip_hull) // Invalid hull
		{
			Con_Printf ("ERROR: hull %d is null.\n",wclip_hull);
			wclip_hull = &model->hulls[0];
		}
	}
	else  // Using the old way uses size to determine hull to use
	{
		if (size[0] < 3) // Point
			wclip_hull = &model->hulls[0];
		else if (size[0] <= 8)  // Pentacles
			wclip_hull = &model->hulls[4];
		else if (size[0] <= 32 && size[2] <= 28)  // Half Player
			wclip_hull = &model->hulls[3];
		else if (size[0] <= 32)  // Full Player
			wclip_hull = &model->hulls[1];
		else // Golumn
			wclip_hull = &model->hulls[5];
	}
	VectorAdd (ent->v.origin, wclip_hull->clip_mins, mins);
	VectorAdd (ent->v.origin, wclip_hull->clip_maxs, maxs);
*/
	/* if all of the points under the corners are solid world, don't bother */
	/* with the tougher checks */
	/* the corners must be within 16 of the midpoint */
	start[2] = mins[2] - 1;
	for (x = 0; x < 2; x++)
	{
		for (y = 0; y < 2; y++)
		{
		/* start[0] = x ? maxs[0] : mins[0]; */
		/* start[1] = y ? maxs[1] : mins[1]; */
			if (x)
				start[0] = maxs[0];
			else
				start[0] = mins[0];
			if (y)
				start[1] = maxs[1];
			else
				start[1] = mins[1];

			if (H2_SV_PointContents (start) != CONTENTS_SOLID)
				goto realcheck;
		}
	}

	return true;	/* we got out easy */

realcheck:	/* check it for real... */

	start[2] = mins[2];

	/* the midpoint must be within 16 of the bottom */
	start[0] = stop[0] = (mins[0] + maxs[0]) * 0.5;
	start[1] = stop[1] = (mins[1] + maxs[1]) * 0.5;
	stop[2] = start[2] - 2*H2_STEPSIZE;

	/* do a trace from the bottom center of the ent down */
	/* to 36 below the bottom center of the ent, using a point hull */
	/* the "true" in this function is telling SV_Move to consider */
	/* this ent's movement as MOVE_NOMONSTERS - means it will */
	/* not clip against entities in this move */
	/* NOTE: these don't check for trace_allsolid of trace_startsolid. */
	/* Technically, these can't possibly be a valid result since */
	/* the start point is in the ent, but what about imprecision? */

	save_hull = ent->v.hull;/* temp hack so it HullForEntity doesn't calculate the wrong offset */
	ent->v.hull = 0;
	trace = H2_SV_Move (start, vec3_origin, vec3_origin, stop, true, ent);
	ent->v.hull = save_hull;

/*	if ((int)ent->v.flags & FL_MONSTER)
	{
		if (trace.allsolid)
			Con_DPrintf("Checkbottom midpoint check was all solid!!!\n");
		else if (trace.startsolid)
			Con_DPrintf("Checkbottom midpoint check started solid!!!\n");
	}
*/
	if (trace.fraction == 1.0)
		return false;

	/* trace did not reach full 36 below, so set mid and bottom */
	/* to whatever distance it did get to below the ent's */
	/* bottom centerpoint (start[2]) */
	mid = bottom = trace.endpos[2];

	/* the corners must be within 16 of the midpoint */
	for (x = 0; x < 2; x++)
	{
		for (y = 0; y < 2; y++)
		{
			/* check 4 corners, in this order: */
			/* x = 0, y = 0 (NE) */
			/* x = 0, y = 1 (SE) */
			/* x = 1, y = 0 (NW) */
			/* x = 1, y = 1 (SW) */

		/* start[0] = stop[0] = x ? maxs[0] : mins[0]; */
		/* start[1] = stop[1] = y ? maxs[1] : mins[1]; */
			if (x)
				start[0] = stop[0] = maxs[0];
			else
				start[0] = stop[0] = mins[0];
			if (y)
				start[1] = stop[1] = maxs[1];
			else
				start[1] = stop[1] = mins[1];

			/* same check as above, just from the 4 corners down 36 */
			save_hull = ent->v.hull;/* temp hack so it HullForEntity doesn't calculate the wrong offset */
			ent->v.hull = 0;
			trace = H2_SV_Move (start, vec3_origin, vec3_origin, stop, true, ent);
			ent->v.hull = save_hull;

		/*	if ((int)ent->v.flags & FL_MONSTER)
			{
				if (trace.allsolid)
					Con_DPrintf("Checkbottom (x=%d,y=%d) check was all solid!!!\n",x,y);
				else if (trace.startsolid)
					Con_DPrintf("Checkbottom (x=%d,y=%d) check started solid!!!\n",x,y);
			}*/

			/* Hit a closer surface than did when checked center, */
			/* so set the "bottom" to the new, closer z height */
			/* we hit */
			if (trace.fraction != 1.0 && trace.endpos[2] > bottom)
				bottom = trace.endpos[2];

			/* one of the corners does not have a surface within */
			/* 36 below it, or the surface it did hit is more than */
			/* 54 below this corner. This is a really stupid check, */
			/* because if it hits a surface more than 54 below the */
			/* ent,the trace_fraction will be 1 */
			if (trace.fraction == 1.0 || mid - trace.endpos[2] > H2_STEPSIZE)
				return false;
		}
	}

	return true;
}

static void set_move_trace(h2_trace_t *trace)
{
	*h2_sv_globals.trace_allsolid = trace->allsolid;
	*h2_sv_globals.trace_startsolid = trace->startsolid;
	*h2_sv_globals.trace_fraction = trace->fraction;
	*h2_sv_globals.trace_inwater = trace->inwater;
	*h2_sv_globals.trace_inopen = trace->inopen;
	VectorCopy (trace->endpos, *h2_sv_globals.trace_endpos);
	VectorCopy (trace->plane.normal, *h2_sv_globals.trace_plane_normal);
	*h2_sv_globals.trace_plane_dist =  trace->plane.dist;
	if (trace->ent)
		*h2_sv_globals.trace_ent = H2_EDICT_TO_PROG(trace->ent);
	else
		*h2_sv_globals.trace_ent = H2_EDICT_TO_PROG(h2_sv.edicts);
}

/*
=============
SV_movestep

Called by monster program code.
The move will be adjusted for slopes and stairs, but if the move isn't
possible, no move is done, false is returned, and
*sv_globals.trace_normal is set to the normal of the blocking wall
=============
*/
qboolean H2_SV_movestep (h2_edict_t *ent, vec3_t move, qboolean relink, qboolean noenemy, qboolean set_trace)
{
	float		dz;
	vec3_t		oldorg, neworg, end;
	h2_trace_t		trace;
	int			i;
	h2_edict_t		*enemy = NULL;	/* avoid compiler warning. */

	/* try the move */
	VectorCopy (ent->v.origin, oldorg);
	VectorAdd (ent->v.origin, move, neworg);

	/* flying monsters don't step up */
	/* unless no_z turned on */
	if ( ((int)ent->v.flags & (H2_FL_SWIM|H2_FL_FLY))
		&& !((int)ent->v.flags & FL_HUNTFACE)
		&& !((int)ent->v.flags & FL_NOZ) )
	{
		/* try one move with vertical motion, then one without */
		for (i = 0; i < 2; i++)
		{
			VectorAdd (ent->v.origin, move, neworg);
			if (!noenemy)
			{
				enemy = H2_PROG_TO_EDICT(ent->v.enemy);
				if (i == 0 && enemy != h2_sv.edicts)
				{
					dz = ent->v.origin[2] - H2_PROG_TO_EDICT(ent->v.enemy)->v.origin[2];
					/* This is utterly broken: we already made sure */
					/* that FL_HUNTFACE is not set just above. -O.S */
					if ((int)ent->v.flags & FL_HUNTFACE)/* Go for face */
						dz += H2_PROG_TO_EDICT(ent->v.enemy)->v.view_ofs[2];

					if (dz > 40)
						neworg[2] -= 8;
					else if (dz < 30)
						neworg[2] += 8;
				}
			}

			if ( ((int)ent->v.flags & H2_FL_SWIM) && H2_SV_PointContents(neworg) == CONTENTS_EMPTY )
			{	/* Would end up out of water, don't do z move */
				neworg[2] = ent->v.origin[2];
				trace = H2_SV_Move (ent->v.origin, ent->v.mins, ent->v.maxs, neworg, false, ent);
				if (set_trace)
					set_move_trace(&trace);
				if (trace.fraction < 1 || H2_SV_PointContents(trace.endpos) == CONTENTS_EMPTY )
					return false;	/* swim monster left water */
			}
			else
			{
				trace = H2_SV_Move (ent->v.origin, ent->v.mins, ent->v.maxs, neworg, false, ent);
				if (set_trace)
					set_move_trace(&trace);
			}

			if (trace.fraction == 1)
			{
				VectorCopy (trace.endpos, ent->v.origin);
				if (relink)
					H2_SV_LinkEdict (ent, true);

				return true;
			}

			if (noenemy || enemy == h2_sv.edicts)
				break;
		}

		return false;
	}

	/* push down from a step height above the wished position */
	neworg[2] += H2_STEPSIZE;
	VectorCopy (neworg, end);
	end[2] -= H2_STEPSIZE*2;

	trace = H2_SV_Move (neworg, ent->v.mins, ent->v.maxs, end, false, ent);

	if (set_trace)
	{
		set_move_trace(&trace);
	}

	if (trace.allsolid)
	{
		return false;
	}

	if (trace.startsolid)
	{
		neworg[2] -= H2_STEPSIZE;
		trace = H2_SV_Move (neworg, ent->v.mins, ent->v.maxs, end, false, ent);
		if (set_trace)
		{
			set_move_trace(&trace);
		}
		if (trace.allsolid || trace.startsolid)
		{
			return false;
		}
	}
	if (trace.fraction == 1)
	{
		/* if monster had the ground pulled out, go ahead and fall */
		if ( (int)ent->v.flags & H2_FL_PARTIALGROUND )
		{
			VectorAdd (ent->v.origin, move, ent->v.origin);
			if (relink)
				H2_SV_LinkEdict (ent, true);
			ent->v.flags = (int)ent->v.flags & ~H2_FL_ONGROUND;
		/* Con_Printf ("fall down\n"); */
			return true;
		}

		return false;	/* walked off an edge */
	}

	/* check point traces down for dangling corners */
	VectorCopy (trace.endpos, ent->v.origin);

	if (!H2_SV_CheckBottom (ent))
	{
		if ( (int)ent->v.flags & H2_FL_PARTIALGROUND )
		{	/* entity had floor mostly pulled out from underneath it */
			/* and is trying to correct */
			if (relink)
				H2_SV_LinkEdict (ent, true);
			return true;
		}

		VectorCopy (oldorg, ent->v.origin);
		return false;
	}

	if ( (int)ent->v.flags & H2_FL_PARTIALGROUND )
	{
	/* Con_Printf ("back on ground\n"); */
		ent->v.flags = (int)ent->v.flags & ~H2_FL_PARTIALGROUND;
	}
	ent->v.groundentity = H2_EDICT_TO_PROG(trace.ent);

	/* the move is ok */
	if (relink)
		H2_SV_LinkEdict (ent, true);
	return true;
}

/*
======================
SV_StepDirection

Turns to the movement direction, and walks the current distance if
facing it.
======================
*/
extern void H2_PF_changeyaw (void);
static qboolean H2_SV_StepDirection (h2_edict_t *ent, float yaw, float dist)
{
	vec3_t		move, oldorigin;
	float		delta;
	qboolean	set_trace_plane;

	ent->v.ideal_yaw = yaw;
	H2_PF_changeyaw();

	yaw = yaw * M_PI * 2 / 360;
	move[0] = cos(yaw) * dist;
	move[1] = sin(yaw) * dist;
	move[2] = 0;	/* FIXME: Make wallcrawlers and flying monsters use this! */

	VectorCopy (ent->v.origin, oldorigin);
	if ((int)ent->v.flags & FL_SET_TRACE)
		set_trace_plane = true;
	else
		set_trace_plane = false;

	if (H2_SV_movestep (ent, move, false, false, set_trace_plane))
	{
		delta = ent->v.angles[YAW] - ent->v.ideal_yaw;
		if (delta > 45 && delta < 315)
		{	/* not turned far enough, so don't take the step */
			VectorCopy (oldorigin, ent->v.origin);
		}
		H2_SV_LinkEdict (ent, true);
		return true;
	}
	H2_SV_LinkEdict (ent, true);

	return false;
}

/*
======================
SV_FixCheckBottom

======================
*/
static void H2_SV_FixCheckBottom (h2_edict_t *ent)
{
/* Con_Printf ("SV_FixCheckBottom\n"); */
	ent->v.flags = (int)ent->v.flags | H2_FL_PARTIALGROUND;
}

/*
================
SV_NewChaseDir

================
*/
#define	H2_DI_NODIR	-1
static void H2_SV_NewChaseDir (h2_edict_t *actor, h2_edict_t *enemy, float dist)
{
	float		deltax, deltay;
/* float		deltaz; */
	float			d[3];
	float		tdir, olddir, turnaround;

	olddir = anglemod( (int)(actor->v.ideal_yaw / 45) * 45 );
	turnaround = anglemod(olddir - 180);

	deltax = enemy->v.origin[0] - actor->v.origin[0];
	deltay = enemy->v.origin[1] - actor->v.origin[1];

/*	if ((int)actor->v.flags & FL_FLY)	//Pentacles
		deltaz = enemy->v.origin[2] + enemy->v.view_ofs[2] - actor->v.origin[2];
	else
		deltaz = enemy->v.origin[2] - actor->v.origin[2];
*/
	if (deltax > 10)
		d[1] = 0;
	else if (deltax < -10)
		d[1] = 180;
	else
		d[1] = H2_DI_NODIR;

	if (deltay < -10)
		d[2] = 270;
	else if (deltay > 10)
		d[2] = 90;
	else
		d[2] = H2_DI_NODIR;

/*	if (deltaz < -10)//Below
		d[0] = ;
	else if (deltaz > 10)//above
		d[0] = ;
	else
		d[0] = DI_NODIR;
*/
	/* try direct route */
	if (d[1] != H2_DI_NODIR && d[2] != H2_DI_NODIR)
	{
		if (d[1] == 0)
			tdir = d[2] == 90 ? 45 : 315;
		else
			tdir = d[2] == 90 ? 135 : 215;

		if (tdir != turnaround && H2_SV_StepDirection(actor, tdir, dist))
			return;
	}

	/* try other directions */
	if ( ((Q_rand() & 3) & 1) || abs((int)deltay) > abs((int)deltax) )/* If north/sounth diff is greater than east/west diff?!! */
	{
		tdir = d[1];
		d[1] = d[2];
		d[2] = tdir;
	}

	if (d[1] != H2_DI_NODIR && d[1] != turnaround && H2_SV_StepDirection(actor, d[1], dist))
		return;

	if (d[2] != H2_DI_NODIR && d[2] != turnaround && H2_SV_StepDirection(actor, d[2], dist))
		return;

	/* there is no direct path to the player, so pick another direction */

	if (olddir != H2_DI_NODIR && H2_SV_StepDirection(actor, olddir, dist))
		return;

	if (Q_rand() & 1)	/* randomly determine direction of search */
	{
		for (tdir = 0; tdir <= 315; tdir += 45)
		{
			if (tdir != turnaround && H2_SV_StepDirection(actor, tdir, dist) )
				return;
		}
	}
	else
	{
		for (tdir = 315; tdir >= 0; tdir -= 45)
		{
			if (tdir != turnaround && H2_SV_StepDirection(actor, tdir, dist) )
				return;
		}
	}

	if (turnaround != H2_DI_NODIR && H2_SV_StepDirection(actor, turnaround, dist) )
		return;

	actor->v.ideal_yaw = olddir;	/* can't move */

	/* if a bridge was pulled out from underneath a monster, it may not have */
	/* a valid standing position at all */

	if (!H2_SV_CheckBottom (actor))
		H2_SV_FixCheckBottom (actor);
}

/*
======================
SV_CloseEnough

======================
*/
static qboolean H2_SV_CloseEnough (h2_edict_t *ent, h2_edict_t *goal, float dist)
{
	int		i;

	for (i = 0; i < 3; i++)
	{
		if (goal->v.absmin[i] > ent->v.absmax[i] + dist)
			return false;
		if (goal->v.absmax[i] < ent->v.absmin[i] - dist)
			return false;
	}
	return true;
}

/*
======================
SV_MoveToGoal

======================
*/
void H2_SV_MoveToGoal (void)
{
	h2_edict_t		*ent, *goal;
	float		dist;

	ent = H2_PROG_TO_EDICT(*h2_sv_globals.self);		/* Entity moving */
	goal = H2_PROG_TO_EDICT(ent->v.goalentity);	/* its goalentity */
	dist = H2_G_FLOAT(H2_OFS_PARM0);			/* how far to move */

	/* Reset trace_plane_normal */
	VectorClear(*h2_sv_globals.trace_plane_normal);

	/* If not onground, flying, or swimming, return 0 */
	if ( !( (int)ent->v.flags & (H2_FL_ONGROUND|H2_FL_FLY|H2_FL_SWIM) ) )
	{
		H2_G_FLOAT(H2_OFS_RETURN) = 0;
		return;
	}

	/* if the next step hits the enemy, return immediately */
	if ( H2_PROG_TO_EDICT(ent->v.enemy) != h2_sv.edicts &&  H2_SV_CloseEnough(ent, goal, dist) )
	{
		H2_G_FLOAT(H2_OFS_RETURN) = 0;
		return;
	}

	/* bump around... */

	/* If can't go in a direction (including step check) or 30% chance... */
	if (!H2_SV_StepDirection (ent, ent->v.ideal_yaw, dist))
	{
		/* Find a new direction to go in instead */
		H2_SV_NewChaseDir (ent, goal, dist);
		H2_G_FLOAT(H2_OFS_RETURN) = 0;
	}
	else
	{
		if ((Q_rand() & 3) == 1)
		{
			/* Find a new direction to go in instead */
			H2_SV_NewChaseDir (ent, goal, dist);
		}
		H2_G_FLOAT(H2_OFS_RETURN) = 1;
	}
}

/* ----------------------------------------------------------------------
 * Save states: who is linked where, in the order that they are gone through
 * ------------------------------------------------------------------- */

void
H2_WorldState(state_t *st)
{
    h2_edict_t *ent;
    int i, k, n;

    if (st->loading) {
	H2_SV_ClearWorld();
	for (i = 0; i < h2_sv.num_edicts; i++) {
	    ent = H2_EDICT_NUM(i);
	    ent->area.prev = ent->area.next = NULL;
	    /* the leafs it touches follow from where it is */
	    if (ent->num_leafs) {
		ent->num_leafs = 0;
		H2_SV_FindTouchedLeafs(ent, h2_sv.worldmodel->nodes);
	    }
	}
    }
    for (i = 0; i < h2_sv_numareanodes; i++)
	for (k = 0; k < 2; k++) {
	    link_t *list = k ? &h2_sv_areanodes[i].solid_edicts
			     : &h2_sv_areanodes[i].trigger_edicts;
	    link_t *l = list->next;
	    for (;;) {
		n = 0;
		if (!st->loading && l != list) {
		    n = H2_NUM_FOR_EDICT(H2_EDICT_FROM_AREA(l));
		    l = l->next;
		}
		State_Range(st, &n, 0, h2_sv.num_edicts - 1);
		if (!n)
		    break;
		if (!st->loading)
		    continue;
		ent = H2_EDICT_NUM(n);
		if (ent->area.prev) {
		    st->failed = true;
		    return;
		}
		InsertLinkBefore(&ent->area, list);
	    }
	}
}
