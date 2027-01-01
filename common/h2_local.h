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
/* h2_local.h -- Hexen II's game: shared by its files
 *
 * Out of Hammer of Thyrion (uHexen2), for this core.
 */

#ifndef H2_LOCAL_H
#define H2_LOCAL_H

#include <math.h>
#include <stdlib.h>
#include <string.h>
#include <stdarg.h>
#include <stddef.h>
#include <stdio.h>

#include <compat/posix_string.h>
#include <compat/strl.h>
#include "quakedef.h"
#include "client.h"
#include "cmd.h"
#include "console.h"
#include "crc.h"
#include "cvar.h"
#include "host.h"
#include "keys.h"
#include "view.h"
#include "mathlib.h"
#include "model.h"
#include "net.h"
#include "sound.h"
#include "sys.h"
#include "world.h"
#include "server.h"
#include "render.h"
#include "wad.h"
#include "zone.h"
#include "draw.h"
#include "h2_server.h"

/* ---- comp.h */

typedef struct h2_file_s {
    char *data;
    int size, room, at;
} h2_file_t;		/* text that is kept, not on a disk */

/* (mathlib.h's take no expressions, and vectors in the globals are) */
#undef VectorCopy
#undef VectorAdd
#undef VectorSubtract
#undef DotProduct
#define VectorCopy(a, b) \
    do { (b)[0] = (a)[0]; (b)[1] = (a)[1]; (b)[2] = (a)[2]; } while (0)
#define VectorAdd(a, b, c) \
    do { (c)[0] = (a)[0] + (b)[0]; (c)[1] = (a)[1] + (b)[1]; (c)[2] = (a)[2] + (b)[2]; } while (0)
#define VectorSubtract(a, b, c) \
    do { (c)[0] = (a)[0] - (b)[0]; (c)[1] = (a)[1] - (b)[1]; (c)[2] = (a)[2] - (b)[2]; } while (0)
#define DotProduct(a, b) ((a)[0] * (b)[0] + (a)[1] * (b)[1] + (a)[2] * (b)[2])
#ifndef VectorClear
#define VectorClear(a) ((a)[0] = (a)[1] = (a)[2] = 0)
#endif
#define H2_Negate(a, b) ((b)[0] = -(a)[0], (b)[1] = -(a)[1], (b)[2] = -(a)[2])
#define H2_Dot(a, b) ((double)(a)[0] * (b)[0] + (double)(a)[1] * (b)[1] + (double)(a)[2] * (b)[2])
#define H2_Length(a) sqrt(H2_Dot(a, a))
#define DIST_EPSILON (0.03125)

/* out of a text that is kept: one thing, and on */
#define H2_FScan1(f, fmt, p) \
    (h2_scanned = 0, sscanf(H2_FPeek(f), fmt "%n", p, &h2_scanned) == 1 \
     ? ((f)->at += h2_scanned, 1) : 0)
#define H2_FScan2(f, fmt, p, q) \
    (h2_scanned = 0, sscanf(H2_FPeek(f), fmt "%n", p, q, &h2_scanned) == 2 \
     ? ((f)->at += h2_scanned, 2) : 0)
extern int h2_scanned;
const char *H2_FPeek(h2_file_t *f);

typedef int	h2_func_t;
typedef int	h2_string_t;

typedef enum
{
	ev_bad = -1,
	H2_ev_void = 0,
	H2_ev_string,
	H2_ev_float,
	H2_ev_vector,
	H2_ev_entity,
	H2_ev_field,
	H2_ev_function,
	H2_ev_pointer
} h2_etype_t;

#define	H2_OFS_NULL		0
#define	H2_OFS_RETURN		1
#define	H2_OFS_PARM0		4	/* leave 3 ofs for each parm to hold vectors */
#define	H2_OFS_PARM1		7
#define	H2_OFS_PARM2		10
#define	H2_OFS_PARM3		13
#define	H2_OFS_PARM4		16
#define	H2_OFS_PARM5		19
#define	H2_OFS_PARM6		22
#define	H2_OFS_PARM7		25
#define	H2_RESERVED_OFS	28

#define	IMMEDIATE_NAME	"I+"		/* was "IMMEDIATE" in qcc */

enum
{
	H2_OP_DONE,
	H2_OP_MUL_F,
	H2_OP_MUL_V,
	H2_OP_MUL_FV,
	H2_OP_MUL_VF,
	H2_OP_DIV_F,
	H2_OP_ADD_F,
	H2_OP_ADD_V,
	H2_OP_SUB_F,
	H2_OP_SUB_V,

	H2_OP_EQ_F,
	H2_OP_EQ_V,
	H2_OP_EQ_S,
	H2_OP_EQ_E,
	H2_OP_EQ_FNC,

	H2_OP_NE_F,
	H2_OP_NE_V,
	H2_OP_NE_S,
	H2_OP_NE_E,
	H2_OP_NE_FNC,

	H2_OP_LE,
	H2_OP_GE,
	H2_OP_LT,
	H2_OP_GT,

	H2_OP_LOAD_F,
	H2_OP_LOAD_V,
	H2_OP_LOAD_S,
	H2_OP_LOAD_ENT,
	H2_OP_LOAD_FLD,
	H2_OP_LOAD_FNC,

	H2_OP_ADDRESS,

	H2_OP_STORE_F,
	H2_OP_STORE_V,
	H2_OP_STORE_S,
	H2_OP_STORE_ENT,
	H2_OP_STORE_FLD,
	H2_OP_STORE_FNC,

	H2_OP_STOREP_F,
	H2_OP_STOREP_V,
	H2_OP_STOREP_S,
	H2_OP_STOREP_ENT,
	H2_OP_STOREP_FLD,
	H2_OP_STOREP_FNC,

	H2_OP_RETURN,
	H2_OP_NOT_F,
	H2_OP_NOT_V,
	H2_OP_NOT_S,
	H2_OP_NOT_ENT,
	H2_OP_NOT_FNC,
	H2_OP_IF,
	H2_OP_IFNOT,
	H2_OP_CALL0,
	H2_OP_CALL1,
	H2_OP_CALL2,
	H2_OP_CALL3,
	H2_OP_CALL4,
	H2_OP_CALL5,
	H2_OP_CALL6,
	H2_OP_CALL7,
	H2_OP_CALL8,
	H2_OP_STATE,
	H2_OP_GOTO,
	H2_OP_AND,
	H2_OP_OR,

	H2_OP_BITAND,
	H2_OP_BITOR,

	OP_MULSTORE_F,
	OP_MULSTORE_V,
	OP_MULSTOREP_F,
	OP_MULSTOREP_V,

	OP_DIVSTORE_F,
	OP_DIVSTOREP_F,

	OP_ADDSTORE_F,
	OP_ADDSTORE_V,
	OP_ADDSTOREP_F,
	OP_ADDSTOREP_V,

	OP_SUBSTORE_F,
	OP_SUBSTORE_V,
	OP_SUBSTOREP_F,
	OP_SUBSTOREP_V,

	OP_FETCH_GBL_F,
	OP_FETCH_GBL_V,
	OP_FETCH_GBL_S,
	OP_FETCH_GBL_E,
	OP_FETCH_GBL_FNC,

	OP_CSTATE,
	OP_CWSTATE,

	OP_THINKTIME,

	OP_BITSET,
	OP_BITSETP,
	OP_BITCLR,
	OP_BITCLRP,

	OP_RAND0,
	OP_RAND1,
	OP_RAND2,
	OP_RANDV0,
	OP_RANDV1,
	OP_RANDV2,

	OP_SWITCH_F,
	OP_SWITCH_V,
	OP_SWITCH_S,
	OP_SWITCH_E,
	OP_SWITCH_FNC,

	OP_CASE,
	OP_CASERANGE
};

typedef struct statement_v6_s
{
	unsigned short	op;
	short	a, b, c;
} dstatement_v6_t;

typedef struct statement_v7_s
{
	unsigned short	pad;
	unsigned short	op;
	int	a, b, c;
} dstatement_v7_t;

typedef struct
{
	unsigned short	type;	/* if DEF_SAVEGLOBAL bit is set */
				/* the variable needs to be saved in savegames */
	unsigned short	ofs;
	int		s_name;
} ddef_v6_t;

typedef struct
{
	unsigned short	pad;
	unsigned short	type;	/* if DEF_SAVEGLOBAL bit is set */
				/* the variable needs to be saved in savegames */
	int		ofs;
	int		s_name;
} ddef_v7_t;


#define	H2_DEF_SAVEGLOBAL	(1<<15)

#define	H2_MAX_PARMS	8

typedef struct
{
	int		first_statement;	/* negative numbers are builtins */
	int		parm_start;
	int		locals;			/* total ints of parms + locals */

	unsigned	profile;		/* runtime */

	int		s_name;
	int		s_file;			/* source file defined in */

	int		numparms;
	byte	parm_size[H2_MAX_PARMS];
} h2_dfunction_t;

#define	PROG_VERSION_V6		6
#define	PROG_VERSION_V7		7

/* process the progs internally as version 7: */
#define	H2_PROG_VERSION		(PROG_VERSION_V7)
typedef ddef_v7_t	h2_ddef_t;
typedef dstatement_v7_t	h2_dstatement_t;

typedef struct
{
	int		version;
	int		crc;		/* check of header file */

	int		ofs_statements;
	int		numstatements;	/* statement 0 is an error */

	int		ofs_globaldefs;
	int		numglobaldefs;

	int		ofs_fielddefs;
	int		numfielddefs;

	int		ofs_functions;
	int		numfunctions;	/* function 0 is an empty */

	int		ofs_strings;
	int		numstrings;	/* first string is a null string */

	int		ofs_globals;
	int		numglobals;

	int		entityfields;
} h2_dprograms_t;

/* ---- limits and numbers */
#define HX_FRAME_TIME	0.05
#define HX_FPS		20
#define	H2_MAX_CLIENTS	16
#define	H2_MAX_MSGLEN	20000		/* for mission pack tibet2 */
#define	H2_MAX_DATAGRAM	NET_MAXMESSAGE		/* max length of unreliable message */
#define	H2_MAX_EDICTS	600		/* FIXME: ouch! ouch! ouch! */
#define	H2_MAX_LIGHTSTYLES	64
#define	H2_MAX_MODELS	512		/* Sent over the net as a word */
#define	MAX_SOUNDS_OLD	256		/* Hexen2 v1.11 (protocol 18) and older: sent as a byte	*/
#define	MAX_SOUNDS_H2MP	512		/* Mission Pack (protocol 19), messy thing:		*/
#define	H2_MAX_SOUNDS	(MAX_SOUNDS_H2MP)
#define	H2_MAX_CL_STATS		32
#define	H2_STAT_FRAGS		1
#define	H2_STAT_WEAPON		2
#define	H2_STAT_ARMOR		4
#define	H2_STAT_WEAPONFRAME	5
#define	H2_STAT_TOTALSECRETS	11
#define	H2_STAT_TOTALMONSTERS	12
#define	H2_STAT_SECRETS		13	/* bumped on client side by svc_foundsecret */
#define	H2_STAT_MONSTERS		14	/* bumped by svc_killedmonster */
#define	MAX_INVENTORY		15	/* Max inventory array size */
#define	H2_SAVEGAME_VERSION	5
#define	H2_SAVEGAME_COMMENT_LENGTH	39	/* 0-19: level name, 21-rest: save time */
#define	ART_HASTE			(1 << 0)
#define	ART_INVINCIBILITY		(1 << 1)
#define	ART_TOMEOFPOWER			(1 << 2)
#define	ART_INVISIBILITY		(1 << 3)
#define	ARTFLAG_FROZEN			(1 << 7)
#define	ARTFLAG_STONED			(1 << 8)
#define	ARTFLAG_DIVINE_INTERVENTION	(1 << 9)
#define MLS_MASKIN			7	/* MLS: Model Light Style */
#define MLS_MASKOUT			248
#define MLS_NONE			0
#define MLS_FULLBRIGHT			1
#define MLS_POWERMODE			2
#define MLS_TORCH			3
#define MLS_TOTALDARK			4
#define MLS_ABSLIGHT			7
#define SCALE_TYPE_MASKIN		24
#define SCALE_TYPE_MASKOUT		231
#define SCALE_TYPE_UNIFORM		0	/* Scale X, Y, and Z */
#define SCALE_TYPE_XYONLY		8	/* Scale X and Y */
#define SCALE_TYPE_ZONLY		16	/* Scale Z */
#define SCALE_ORIGIN_MASKIN		96
#define SCALE_ORIGIN_MASKOUT		159
#define SCALE_ORIGIN_CENTER		0	/* Scaling origin at object center */
#define SCALE_ORIGIN_BOTTOM		32	/* Scaling origin at object bottom */
#define SCALE_ORIGIN_TOP		64	/* Scaling origin at object top */
#define DRF_TRANSLUCENT			128
#define DRF_ANIMATEONCE			256
#define MAX_PLAYER_CLASS	5	/* total number of available player classes			*/
#define PORTALS_EXTRA_CLASSES	1	/* number of player classes only available in the mission pack	*/
#define ABILITIES_STR_INDEX	400	/* starting number of class ability lines in strings.txt - 1	*/
#define CLASS_PALADIN		1
#define CLASS_CLERIC		2
#define CLASS_CRUSADER		CLASS_CLERIC	/* alias, the progs actually use this one */
#define CLASS_NECROMANCER	3
#define CLASS_THEIF		4
#define CLASS_THIEF		CLASS_THEIF	/* for those who type correctly ;) */
#define CLASS_ASSASSIN		CLASS_THEIF	/* another alias, progs actually use this one */
#define CLASS_DEMON		5
#define CLASS_SUCCUBUS		CLASS_DEMON	/* alias, the h2w progs actually use this one */

/* ---- progdefs.h */

/* glabals structure for Hexen II v1.03 progs: */
/* found in the cdrom version and the old demo:
 * randomclass NOT in globalvars_t, hence the CRC
 * change. the newclass impulses 171 to 174 not
 * supported. the effect stuff CE_TELEPORTERPUFFS,
 * CE_TELEPORTERBODY,CE_BONESHARD,CE_BONESHRAPNEL
 * not supported.  */
typedef struct
{	int	pad[28];
	int	self;
	int	other;
	int	world;
	float	time;
	float	frametime;
	float	force_retouch;
	h2_string_t	mapname;
	h2_string_t	startspot;
	float	deathmatch;
		/* no randomclass in v1.03 */
	float	coop;
	float	teamplay;
		/* no cl_playerclass in v1.03-1.11 */
	float	serverflags;
	float	total_secrets;
	float	total_monsters;
	float	found_secrets;
	float	killed_monsters;
	float	chunk_cnt;
	float	done_precache;
	float	parm1;
	float	parm2;
	float	parm4;
	float	parm5;
	float	parm6;
	float	parm7;
	float	parm8;
	float	parm9;
	float	parm10;
	float	parm11;
	float	parm12;
	float	parm13;
	float	parm14;
	float	parm15;
	float	parm16;
	h2_string_t	parm3;
	vec3_t	v_forward;
	vec3_t	v_up;
	vec3_t	v_right;
	float	trace_allsolid;
	float	trace_startsolid;
	float	trace_fraction;
	vec3_t	trace_endpos;
	vec3_t	trace_plane_normal;
	float	trace_plane_dist;
	int	trace_ent;
	float	trace_inopen;
	float	trace_inwater;
	int	msg_entity;
	float	cycle_wrapped;
	float	crouch_cnt;
	/* modelindex_assassin ... _necromancer
	 * only in Hexen II v1.03 to 1.11 progs */
	float	modelindex_assassin;
	float	modelindex_crusader;
	float	modelindex_paladin;
	float	modelindex_necromancer;
	float	modelindex_sheep;
	float	num_players;
	float	exp_mult;
	h2_func_t	main;
	h2_func_t	StartFrame;
	h2_func_t	PlayerPreThink;
	h2_func_t	PlayerPostThink;
	h2_func_t	ClientKill;
	h2_func_t	ClientConnect;
	h2_func_t	PutClientInServer;
	h2_func_t	ClientReEnter;
	h2_func_t	ClientDisconnect;
	h2_func_t	ClassChangeWeapon;
} globalvars_v103_t;

/* glabals structure for Hexen II v1.11 progs: */
typedef struct
{	int	pad[28];
	int	self;
	int	other;
	int	world;
	float	time;
	float	frametime;
	float	force_retouch;
	h2_string_t	mapname;
	h2_string_t	startspot;
	float	deathmatch;
	float	randomclass;	/* since v1.09 */
	float	coop;
	float	teamplay;
		/* no cl_playerclass in v1.03-1.11 */
	float	serverflags;
	float	total_secrets;
	float	total_monsters;
	float	found_secrets;
	float	killed_monsters;
	float	chunk_cnt;
	float	done_precache;
	float	parm1;
	float	parm2;
	float	parm4;
	float	parm5;
	float	parm6;
	float	parm7;
	float	parm8;
	float	parm9;
	float	parm10;
	float	parm11;
	float	parm12;
	float	parm13;
	float	parm14;
	float	parm15;
	float	parm16;
	h2_string_t	parm3;
	vec3_t	v_forward;
	vec3_t	v_up;
	vec3_t	v_right;
	float	trace_allsolid;
	float	trace_startsolid;
	float	trace_fraction;
	vec3_t	trace_endpos;
	vec3_t	trace_plane_normal;
	float	trace_plane_dist;
	int	trace_ent;
	float	trace_inopen;
	float	trace_inwater;
	int	msg_entity;
	float	cycle_wrapped;
	float	crouch_cnt;
	/* modelindex_assassin ... _necromancer
	 * only in Hexen II v1.03 to 1.11 progs */
	float	modelindex_assassin;
	float	modelindex_crusader;
	float	modelindex_paladin;
	float	modelindex_necromancer;
	float	modelindex_sheep;
	float	num_players;
	float	exp_mult;
	h2_func_t	main;
	h2_func_t	StartFrame;
	h2_func_t	PlayerPreThink;
	h2_func_t	PlayerPostThink;
	h2_func_t	ClientKill;
	h2_func_t	ClientConnect;
	h2_func_t	PutClientInServer;
	h2_func_t	ClientReEnter;
	h2_func_t	ClientDisconnect;
	h2_func_t	ClassChangeWeapon;
} globalvars_v111_t;

/* glabals structure for Mission Pack v1.12 progs: */
typedef struct
{	int	pad[28];
	int	self;
	int	other;
	int	world;
	float	time;
	float	frametime;
	float	force_retouch;
	h2_string_t	mapname;
	h2_string_t	startspot;
	float	deathmatch;
	float	randomclass;	/* since v1.09 */
	float	coop;
	float	teamplay;
	float	cl_playerclass;	/* only in mission pack (v1.12) */
	float	serverflags;
	float	total_secrets;
	float	total_monsters;
	float	found_secrets;
	float	killed_monsters;
	float	chunk_cnt;
	float	done_precache;
	float	parm1;
	float	parm2;
	float	parm4;
	float	parm5;
	float	parm6;
	float	parm7;
	float	parm8;
	float	parm9;
	float	parm10;
	float	parm11;
	float	parm12;
	float	parm13;
	float	parm14;
	float	parm15;
	float	parm16;
	h2_string_t	parm3;
	vec3_t	v_forward;
	vec3_t	v_up;
	vec3_t	v_right;
	float	trace_allsolid;
	float	trace_startsolid;
	float	trace_fraction;
	vec3_t	trace_endpos;
	vec3_t	trace_plane_normal;
	float	trace_plane_dist;
	int	trace_ent;
	float	trace_inopen;
	float	trace_inwater;
	int	msg_entity;
	float	cycle_wrapped;
	float	crouch_cnt;
		/* modelindex_assassin ... _necromancer
		 * not in Portal of Praevus v1.12 progs */
	float	modelindex_sheep;
	float	num_players;
	float	exp_mult;
	h2_func_t	main;
	h2_func_t	StartFrame;
	h2_func_t	PlayerPreThink;
	h2_func_t	PlayerPostThink;
	h2_func_t	ClientKill;
	h2_func_t	ClientConnect;
	h2_func_t	PutClientInServer;
	h2_func_t	ClientReEnter;
	h2_func_t	ClientDisconnect;
	h2_func_t	ClassChangeWeapon;
} globalvars_v112_t;

typedef struct
{
	int	*self;		/* @ offset 28. */
	int	*other;
	int	*world;
	float	*time;
	float	*frametime;
	float	*force_retouch;
	h2_string_t	*mapname;
	h2_string_t	*startspot;
	float	*deathmatch;
	float	*randomclass;		/* only since v1.09 */
	float	*coop;
	float	*teamplay;
	float	*cl_playerclass;	/* only in v1.12 */
	float	*serverflags;
	float	*total_secrets;
	float	*total_monsters;
	float	*found_secrets;
	float	*killed_monsters;
	float	*chunk_cnt;
	float	*done_precache;
	/* parm1-16 form an array.  Unlike Quake, Hexen II progs has them
	 * in order parms1..2 parms4..16 as float and parm3 as string_t */
	float	*parm;
	vec3_t	*v_forward;
	vec3_t	*v_up;
	vec3_t	*v_right;
	float	*trace_allsolid;
	float	*trace_startsolid;
	float	*trace_fraction;
	vec3_t	*trace_endpos;
	vec3_t	*trace_plane_normal;
	float	*trace_plane_dist;
	int	*trace_ent;
	float	*trace_inopen;
	float	*trace_inwater;
	int	*msg_entity;
	float	*cycle_wrapped;
	float	*crouch_cnt;
	/* modelindex_assassin ... _necromancer NOT in v1.12 */
	float	*modelindex_assassin;
	float	*modelindex_crusader;
	float	*modelindex_paladin;
	float	*modelindex_necromancer;
	float	*modelindex_sheep;
	float	*num_players;
	float	*exp_mult;
	/* functions */
	h2_func_t	*main;
	h2_func_t	*StartFrame;
	h2_func_t	*PlayerPreThink;
	h2_func_t	*PlayerPostThink;
	h2_func_t	*ClientKill;
	h2_func_t	*ClientConnect;
	h2_func_t	*PutClientInServer;
	h2_func_t	*ClientReEnter;
	h2_func_t	*ClientDisconnect;
	h2_func_t	*ClassChangeWeapon;
} sv_globals_t;

typedef struct
{
	float	modelindex;
	vec3_t	absmin;
	vec3_t	absmax;
	float	ltime;
	float	movetype;
	float	solid;
	vec3_t	origin;
	vec3_t	oldorigin;
	vec3_t	velocity;
	vec3_t	angles;
	vec3_t	avelocity;
	vec3_t	punchangle;
	h2_string_t	classname;
	h2_string_t	model;
	float	frame;
	float	skin;
	float	effects;
	float	scale;
	float	drawflags;
	float	abslight;
	vec3_t	mins;
	vec3_t	maxs;
	vec3_t	size;
	float	hull;
	h2_func_t	touch;
	h2_func_t	use;
	h2_func_t	think;
	h2_func_t	blocked;
	float	nextthink;
	int	groundentity;
	float	stats_restored;
	float	frags;
	float	weapon;
	h2_string_t	weaponmodel;
	float	weaponframe;
	float	health;
	float	max_health;
	float	playerclass;
	float	bluemana;
	float	greenmana;
	float	max_mana;
	float	armor_amulet;
	float	armor_bracer;
	float	armor_breastplate;
	float	armor_helmet;
	float	level;
	float	intelligence;
	float	wisdom;
	float	dexterity;
	float	strength;
	float	experience;
	float	ring_flight;
	float	ring_water;
	float	ring_turning;
	float	ring_regeneration;
	float	haste_time;
	float	tome_time;
	h2_string_t	puzzle_inv1;
	h2_string_t	puzzle_inv2;
	h2_string_t	puzzle_inv3;
	h2_string_t	puzzle_inv4;
	h2_string_t	puzzle_inv5;
	h2_string_t	puzzle_inv6;
	h2_string_t	puzzle_inv7;
	h2_string_t	puzzle_inv8;
	float	experience_value;
	float	items;
	float	takedamage;
	int	chain;
	float	deadflag;
	vec3_t	view_ofs;
	float	button0;
	float	button1;
	float	button2;
	float	impulse;
	float	fixangle;
	vec3_t	v_angle;
	float	idealpitch;
	float	idealroll;
	float	hoverz;
	h2_string_t	netname;
	int	enemy;
	float	flags;
	float	flags2;
	float	artifact_flags;
	float	colormap;
	float	team;
	float	light_level;
	float	teleport_time;
	float	armortype;
	float	armorvalue;
	float	waterlevel;
	float	watertype;
	float	friction;
	float	ideal_yaw;
	float	yaw_speed;
	int	goalentity;
	float	spawnflags;
	h2_string_t	target;
	h2_string_t	targetname;
	float	dmg_take;
	float	dmg_save;
	int	dmg_inflictor;
	int	owner;
	vec3_t	movedir;
	float	message;
	float	soundtype;
	h2_string_t	noise;
	h2_string_t	noise1;
	h2_string_t	noise2;
	h2_string_t	noise3;
	float	rings;
	float	rings_active;
	float	rings_low;
	float	artifacts;
	float	artifact_active;
	float	artifact_low;
	float	hasted;
	float	inventory;
	float	cnt_torch;
	float	cnt_h_boost;
	float	cnt_sh_boost;
	float	cnt_mana_boost;
	float	cnt_teleport;
	float	cnt_tome;
	float	cnt_summon;
	float	cnt_invisibility;
	float	cnt_glyph;
	float	cnt_haste;
	float	cnt_blast;
	float	cnt_polymorph;
	float	cnt_flight;
	float	cnt_cubeofforce;
	float	cnt_invincibility;
	int	cameramode;
	int	movechain;
	h2_func_t	chainmoved;
	float	string_index;
} h2_entvars_t;

/* crc for Hexen II v1.03 progs.dat headers	*/
#define	PROGS_V103_CRC		14046

/* crc for Hexen II v1.11 progs.dat headers	*/
#define	PROGS_V111_CRC		38488
#define	PROGS_V109_CRC		(PROGS_V111_CRC)

/* crc for Mission Pack v1.12 progs.dat headers	*/
#define	PROGS_V112_CRC		26905

/* the default valid crc:			*/
#define	H2_PROGHEADER_CRC		(PROGS_V112_CRC)

/* ---- protocol.h */

#define	PROTOCOL_RAVEN_107		15	/* cd version, aka 1.03 (not supported) */
#define	PROTOCOL_RAVEN_109		17	/* official 1.09 update (not supported) */
#define	PROTOCOL_RAVEN_111		18	/* official 1.11 update */
#define	PROTOCOL_RAVEN_112		19	/* 1.12, mission pack */
#define	PROTOCOL_UQE_113		20	/* Korax UQE patch 1.13 */
/* the default protocol: */
#define	PROTOCOL_VERSION		(PROTOCOL_RAVEN_112)

/* note that constant.hc may mirror to some of these numbers */
/* also related to svc_strings[] in cl_parse */

/* server to client */

#define	H2_svc_bad			0
#define	H2_svc_nop			1
#define	H2_svc_disconnect		2
#define	H2_svc_updatestat		3	/* [byte] [long] */
#define	H2_svc_version		4	/* [long] server version */
#define	H2_svc_setview		5	/* [short] entity number */
#define	H2_svc_sound		6	/* <see code> */
#define	H2_svc_time		7	/* [float] server time */
#define	H2_svc_print		8	/* [string] null terminated string */
#define	H2_svc_stufftext		9	/* [string] stuffed into client's console buffer */
					/* the string should be \n terminated */

#define	H2_svc_setangle		10	/* [angle3] set the view angle to this absolute value */

#define	H2_svc_serverinfo		11	/* [long] version */
					/* [string] signon string */
					/* [string]..[0]model cache */
					/* [string]...[0]sounds cache */

#define	H2_svc_lightstyle		12	/* [byte] [string] */
#define	H2_svc_updatename		13	/* [byte] [string] */
#define	H2_svc_updatefrags		14	/* [byte] [short] */
#define	H2_svc_clientdata		15	/* <shortbits + data> */
#define	H2_svc_stopsound		16	/* <see code> */
#define	H2_svc_updatecolors	17	/* [byte] [byte] */
#define	H2_svc_particle		18	/* [vec3] <variable> */
#define	H2_svc_damage		19
#define	H2_svc_spawnstatic		20
#define	svc_raineffect		21
#define	H2_svc_spawnbaseline	22
#define	H2_svc_temp_entity		23
#define	H2_svc_setpause		24	/* [byte] on / off */
#define	H2_svc_signonnum		25	/* [byte]  used for the signon sequence */
#define	H2_svc_centerprint		26	/* [string] to put in center of the screen */
#define	H2_svc_killedmonster	27
#define	H2_svc_foundsecret		28
#define	H2_svc_spawnstaticsound	29	/* [coord3] [byte] samp [byte] vol [byte] aten */
#define	H2_svc_intermission	30	/* [string] music */
#define	H2_svc_finale		31	/* [string] music [string] text */
#define	H2_svc_cdtrack		32	/* [byte] track [byte] looptrack */
#define	H2_svc_sellscreen		33
#define	svc_particle2		34	/* [vec3] <variable> */
#define	H2_svc_cutscene		35
#define	svc_midi_name		36	/* [string] name */
#define	svc_updateclass		37	/* [byte] [byte] */
#define	svc_particle3		38
#define	svc_particle4		39
#define	svc_set_view_flags	40
#define	svc_clear_view_flags	41
#define	svc_start_effect	42
#define	svc_end_effect		43
#define	svc_plaque		44
#define	svc_particle_explosion	45
#define	svc_set_view_tint	46
#define	svc_reference		47
#define	svc_clear_edicts	48
#define	svc_update_inv		49

#define	svc_setangle_interpolate	50
#define	svc_update_kingofhill	51
#define	svc_toggle_statbar	52
#define	svc_sound_update_pos	53	/* [short] ent+channel [coord3] pos */
#define	svc_mod_name		54	/* [string] name (UQE v1.13 by Korax, music file name) */
#define	svc_skybox		55	/* [string] name (UQE v1.13 by Korax, skybox name) */

/* client to server */

#define	H2_clc_bad			0
#define	H2_clc_nop 		1
#define	H2_clc_disconnect		2
#define	H2_clc_move		3	/* [usercmd_t] */
#define	H2_clc_stringcmd		4	/* [string] message */
#define	clc_inv_select		5
#define	clc_frame		6

/* if the high bit of the servercmd is set, the low bits are fast update flags: */
#define	H2_U_MOREBITS	(1<<0)
#define	H2_U_ORIGIN1	(1<<1)
#define	H2_U_ORIGIN2	(1<<2)
#define	H2_U_ORIGIN3	(1<<3)
#define	H2_U_ANGLE2	(1<<4)
#define	H2_U_NOLERP	(1<<5)		/* don't interpolate movement */
#define	H2_U_FRAME		(1<<6)
#define	H2_U_SIGNAL	(1<<7)		/* just differentiates from other updates */

/* svc_update can pass all of the fast update bits, plus more */
#define	H2_U_ANGLE1	(1<<8)
#define	H2_U_ANGLE3	(1<<9)
#define	H2_U_MODEL		(1<<10)
#define	U_CLEAR_ENT	(1<<11)
#define	U_ENT_OFF	(1<<13)
#define	H2_U_LONGENTITY	(1<<14)
#define	U_MOREBITS2	(1<<15)

#define	H2_U_SKIN		(1<<16)
#define	H2_U_EFFECTS	(1<<17)
#define	U_SCALE		(1<<18)
#define	H2_U_COLORMAP	(1<<19)

#define	BE_ON		(1<<0)

#define	H2_SU_VIEWHEIGHT	(1<<0)
#define	H2_SU_IDEALPITCH	(1<<1)
#define	H2_SU_PUNCH1	(1<<2)
#define	H2_SU_PUNCH2	(1<<3)
#define	H2_SU_PUNCH3	(1<<4)
#define	H2_SU_VELOCITY1	(1<<5)
#define	H2_SU_VELOCITY2	(1<<6)
#define	H2_SU_VELOCITY3	(1<<7)
/* define	SU_AIMENT	(1<<8)  AVAILABLE BIT */
#define	SU_IDEALROLL	(1<<8)	/* I'll take that available bit */
#define	SU_SC1		(1<<9)
#define	H2_SU_ONGROUND	(1<<10)	/* no data follows, the bit is it */
#define	H2_SU_INWATER	(1<<11)	/* no data follows, the bit is it */
#define	H2_SU_WEAPONFRAME	(1<<12)
#define	H2_SU_ARMOR	(1<<13)
#define	H2_SU_WEAPON	(1<<14)
#define	SU_SC2		(1<<15)

/* Bits to help send server info about the client's edict variables */
#define SC1_HEALTH		(1<<0)		/* changes stat bar */
#define SC1_LEVEL		(1<<1)		/* changes stat bar */
#define SC1_INTELLIGENCE	(1<<2)		/* changes stat bar */
#define SC1_WISDOM		(1<<3)		/* changes stat bar */
#define SC1_STRENGTH		(1<<4)		/* changes stat bar */
#define SC1_DEXTERITY		(1<<5)		/* changes stat bar */
#define SC1_WEAPON		(1<<6)		/* changes stat bar */
#define SC1_BLUEMANA		(1<<7)		/* changes stat bar */
#define SC1_GREENMANA		(1<<8)		/* changes stat bar */
#define SC1_EXPERIENCE		(1<<9)		/* changes stat bar */
#define SC1_CNT_TORCH		(1<<10)		/* changes stat bar */
#define SC1_CNT_H_BOOST		(1<<11)		/* changes stat bar */
#define SC1_CNT_SH_BOOST	(1<<12)		/* changes stat bar */
#define SC1_CNT_MANA_BOOST	(1<<13)		/* changes stat bar */
#define SC1_CNT_TELEPORT	(1<<14)		/* changes stat bar */
#define SC1_CNT_TOME		(1<<15)		/* changes stat bar */
#define SC1_CNT_SUMMON		(1<<16)		/* changes stat bar */
#define SC1_CNT_INVISIBILITY	(1<<17)		/* changes stat bar */
#define SC1_CNT_GLYPH		(1<<18)		/* changes stat bar */
#define SC1_CNT_HASTE		(1<<19)		/* changes stat bar */
#define SC1_CNT_BLAST		(1<<20)		/* changes stat bar */
#define SC1_CNT_POLYMORPH	(1<<21)		/* changes stat bar */
#define SC1_CNT_FLIGHT		(1<<22)		/* changes stat bar */
#define SC1_CNT_CUBEOFFORCE	(1<<23)		/* changes stat bar */
#define SC1_CNT_INVINCIBILITY	(1<<24)		/* changes stat bar */
#define SC1_ARTIFACT_ACTIVE	(1<<25)
#define SC1_ARTIFACT_LOW	(1<<26)
#define SC1_MOVETYPE		(1<<27)
#define SC1_CAMERAMODE		(1<<28)
#define SC1_HASTED		(1<<29)
#define SC1_INVENTORY		(1<<30)
#define SC1_RINGS_ACTIVE	(1<<31)

#define SC2_RINGS_LOW		(1<<0)
#define SC2_AMULET		(1<<1)
#define SC2_BRACER		(1<<2)
#define SC2_BREASTPLATE		(1<<3)
#define SC2_HELMET		(1<<4)
#define SC2_FLIGHT_T		(1<<5)
#define SC2_WATER_T		(1<<6)
#define SC2_TURNING_T		(1<<7)
#define SC2_REGEN_T		(1<<8)
#define SC2_HASTE_T		(1<<9)
#define SC2_TOME_T		(1<<10)
#define SC2_PUZZLE1		(1<<11)
#define SC2_PUZZLE2		(1<<12)
#define SC2_PUZZLE3		(1<<13)
#define SC2_PUZZLE4		(1<<14)
#define SC2_PUZZLE5		(1<<15)
#define SC2_PUZZLE6		(1<<16)
#define SC2_PUZZLE7		(1<<17)
#define SC2_PUZZLE8		(1<<18)
#define SC2_MAXHEALTH		(1<<19)
#define SC2_MAXMANA		(1<<20)
#define SC2_FLAGS		(1<<21)
#define SC2_OBJ			(1<<22)
#define SC2_OBJ2		(1<<23)

/* This is to mask out those items that need to generate a stat bar change */
#define SC1_STAT_BAR	0x01ffffff
#define SC2_STAT_BAR	0x0000001e

/* This is to mask out those items in the inventory (for inventory changes) */
#define SC1_INV		0x01fffc00
#define SC2_INV		0x00000000

/* a sound with no channel is a local only sound */
#define	H2_SND_VOLUME	(1<<0)	/* a byte	*/
#define	H2_SND_ATTENUATION	(1<<1)	/* a byte	*/
#define	SND_OVERFLOW	(1<<2)	/* add 256 to snd num			*/
#define	SND_OVERFLOW2	(1<<3)	/* add 512 to snd num: a UQE/1.13 thing	*/

/* gonna use the rest of the bits to pack the ent+channel */
#define H2_DEFAULT_SOUND_PACKET_VOLUME		255
#define H2_DEFAULT_SOUND_PACKET_ATTENUATION	1.0

/* defaults for clientinfo messages */
#define	H2_DEFAULT_VIEWHEIGHT	22
#define	DEFAULT_ITEMS		16385

/* game types sent by serverinfo */
/* these determine which intermission screen plays */
#define	H2_GAME_COOP		0
#define	H2_GAME_DEATHMATCH		1

/*
==========================================================

  ELEMENTS COMMUNICATED ACROSS THE NET

==========================================================
*/

/* entity states and client frames */

typedef struct
{
	vec3_t	origin;
	vec3_t	angles;
	short	modelindex;
	byte	frame;
	byte	colormap;
	byte	skin;
	byte	effects;
	byte	scale;
	byte	drawflags;
	byte	abslight;
	byte	ClearCount[32];
} h2_entity_state_t;

typedef struct
{
	byte	flags;
	short	index;

	vec3_t	origin;
	vec3_t	angles;
	short	modelindex;
	byte	frame;
	byte	colormap;
	byte	skin;
	byte	effects;
	byte	scale;
	byte	drawflags;
	byte	abslight;
} entity_state2_t;

typedef struct
{
	byte	flags;

	vec3_t	origin;
	vec3_t	angles;
	short	modelindex;
	byte	frame;
	byte	colormap;
	byte	skin;
	byte	effects;
	byte	scale;
	byte	drawflags;
	byte	abslight;
} entity_state3_t;

#define MAX_CLIENT_STATES	150
#define MAX_FRAMES		5
#define CLEAR_LIMIT		2

#define ENT_STATE_ON		1
#define ENT_CLEARED		2

typedef struct
{
	entity_state2_t	states[MAX_CLIENT_STATES];
/* unsigned long	frame; */
/* unsigned long	flags; */
	int		count;
} client_frames_t;

typedef struct
{
	entity_state2_t	states[MAX_CLIENT_STATES*2];
	int		count;
} client_frames2_t;

typedef struct
{
	client_frames_t	frames[MAX_FRAMES+2];	/* 0 = base, 1-max = proposed, max+1 = too late */
} client_state2_t;

typedef struct usercmd_s
{
	vec3_t		viewangles;

/* intended velocities */
	float		forwardmove;
	float		sidemove;
	float		upmove;
	byte		lightlevel;
} h2_usercmd_t;

/* ---- effects.h */

#define MAX_EFFECTS		256

/* Types for various chunks */
#define THINGTYPE_GREYSTONE	1
#define THINGTYPE_WOOD		2
#define THINGTYPE_METAL		3
#define THINGTYPE_FLESH		4
#define THINGTYPE_FIRE		5
#define THINGTYPE_CLAY		6
#define THINGTYPE_LEAVES	7
#define THINGTYPE_HAY		8
#define THINGTYPE_BROWNSTONE	9
#define THINGTYPE_CLOTH		10
#define THINGTYPE_WOOD_LEAF	11
#define THINGTYPE_WOOD_METAL	12
#define THINGTYPE_WOOD_STONE	13
#define THINGTYPE_METAL_STONE	14
#define THINGTYPE_METAL_CLOTH	15
#define THINGTYPE_WEBS		16
#define THINGTYPE_GLASS		17
#define THINGTYPE_ICE		18
#define THINGTYPE_CLEARGLASS	19
#define THINGTYPE_REDGLASS	20
#define THINGTYPE_ACID		21
#define THINGTYPE_METEOR	22
#define THINGTYPE_GREENFLESH	23
#define THINGTYPE_BONE		24

#define CE_NONE			0
#define CE_RAIN			1
#define CE_FOUNTAIN		2
#define CE_QUAKE		3
#define CE_WHITE_SMOKE		4	/* whtsmk1.spr */
#define CE_BLUESPARK		5	/* bspark.spr */
#define CE_YELLOWSPARK		6	/* spark.spr */
#define CE_SM_CIRCLE_EXP	7	/* fcircle.spr */
#define CE_BG_CIRCLE_EXP	8	/* fcircle.spr */
#define CE_SM_WHITE_FLASH	9	/* sm_white.spr */
#define CE_WHITE_FLASH		10	/* gryspt.spr */
#define CE_YELLOWRED_FLASH	11	/* yr_flash.spr */
#define CE_BLUE_FLASH		12	/* bluflash.spr */
#define CE_SM_BLUE_FLASH	13	/* bluflash.spr */
#define CE_RED_FLASH		14	/* redspt.spr */
#define CE_SM_EXPLOSION		15	/* sm_expld.spr */
#define CE_LG_EXPLOSION		16	/* bg_expld.spr */
#define CE_FLOOR_EXPLOSION	17	/* fl_expld.spr */
#define CE_RIDER_DEATH		18
#define CE_BLUE_EXPLOSION	19	/* xpspblue.spr */
#define CE_GREEN_SMOKE		20	/* grnsmk1.spr */
#define CE_GREY_SMOKE		21	/* grysmk1.spr */
#define CE_RED_SMOKE		22	/* redsmk1.spr */
#define CE_SLOW_WHITE_SMOKE	23	/* whtsmk1.spr */
#define CE_REDSPARK		24	/* rspark.spr */
#define CE_GREENSPARK		25	/* gspark.spr */
#define CE_TELESMK1		26	/* telesmk1.spr */
#define CE_TELESMK2		27	/* telesmk2.spr */
#define CE_ICEHIT		28	/* icehit.spr */
#define CE_MEDUSA_HIT		29	/* medhit.spr */
#define CE_MEZZO_REFLECT	30	/* mezzoref.spr */
#define CE_FLOOR_EXPLOSION2	31	/* flrexpl2.spr */
#define CE_XBOW_EXPLOSION	32	/* xbowexpl.spr */
#define CE_NEW_EXPLOSION	33	/* gen_expl.spr */
#define CE_MAGIC_MISSILE_EXPLOSION 34	/* mm_expld.spr */
#define CE_GHOST		35	/* ghost.spr */
#define CE_BONE_EXPLOSION	36
#define CE_REDCLOUD		37
#define CE_TELEPORTERPUFFS	38
#define CE_TELEPORTERBODY	39
#define CE_BONESHARD		40
#define CE_BONESHRAPNEL		41

/* New for Mission Pack... */
#define CE_FLAMESTREAM		42	/* Flamethrower */
#define CE_SNOW			43
#define CE_GRAVITYWELL		44
#define CE_BLDRN_EXPL		45
#define CE_ACID_MUZZFL		46
#define CE_ACID_HIT		47
#define CE_FIREWALL_SMALL	48
#define CE_FIREWALL_MEDIUM	49
#define CE_FIREWALL_LARGE	50
#define CE_LBALL_EXPL		51
#define CE_ACID_SPLAT		52
#define CE_ACID_EXPL		53
#define CE_FBOOM		54
#define CE_CHUNK		55
#define CE_BOMB			56
#define CE_BRN_BOUNCE		57
#define CE_LSHOCK		58
#define CE_FLAMEWALL		59
#define CE_FLAMEWALL2		60
#define CE_FLOOR_EXPLOSION3	61
#define CE_ONFIRE		62

struct EffectT
{
	int			type;
	float		expire_time;

	union
	{
		struct
		{
			vec3_t e_size, dir, min_org, max_org;
			float next_time, wait;
			int color, count, veer, flags;
		} Rain;
		struct
		{
			vec3_t pos, angle, movedir;
			vec3_t vforward, vup, vright;
			int color, cnt;
		} Fountain;
		struct
		{
			vec3_t origin;
			float radius;
		} Quake;
		struct
		{
			vec3_t origin;
			vec3_t velocity;
			int entity_index;
			float time_amount, framelength, frame;
		} Smoke;
		struct
		{
			vec3_t origin;
			int entity_index;
			float time_amount;
			int reverse;	/* Forward animation has been
					   run, now go backwards */
		} Flash;
		struct
		{
			vec3_t origin;
			int entity_index[13];
			float time_amount;
			int stage;
			int color;
			float lifetime;
		} RD; /* Rider Death */
		struct
		{
			int entity_index[16];
			vec3_t origin;
			vec3_t velocity[16];
			float time_amount, framelength;
			float skinnum;
		} Teleporter;
		struct
		{
			vec3_t angle;
			vec3_t origin;
			vec3_t avelocity;
			vec3_t velocity;
			int entity_index;
			float time_amount;
		} Missile;
		struct
		{
			int	entity_index[16];
			vec3_t	velocity[16];
			vec3_t	avel[3];
			vec3_t	origin;
			int	type;
			vec3_t	srcVel;
			int	numChunks;
			float	time_amount;
			float	aveScale;
		} Chunk;

	} ef;
};

/* ---- progs.h */

#define HX2_PROGS_H

typedef union h2_eval_s
{
	h2_string_t	string;
	float		_float;
	float		vector[3];
	h2_func_t		function;
	int		_int;
	int		edict;
} h2_eval_t;

#define	H2_MAX_ENT_LEAFS	16
typedef struct h2_edict_s
{
	qboolean	free;
	link_t		area;			/* linked to a division node or leaf */

	int		num_leafs;
	int		leafnums[H2_MAX_ENT_LEAFS];

	h2_entity_state_t	baseline;

	float		freetime;		/* sv.time when the object was freed */
	float		alloctime;		/* sv.time when the object was allocated */
	h2_entvars_t	v;			/* C exported fields from progs */

	/* other fields from progs come immediately after */
} h2_edict_t;

#define	H2_EDICT_FROM_AREA(l)	((h2_edict_t *)((byte *)(l) - offsetof(h2_edict_t, area)))

extern	h2_dprograms_t	*h2_progs;
extern	h2_dfunction_t	*h2_pr_functions;
extern	h2_dstatement_t	*h2_pr_statements;
extern	sv_globals_t	h2_sv_globals;
extern	float		*h2_pr_globals;	/* same as sv_globals */

extern	int		h2_pr_edict_size;	/* in bytes */

extern	qboolean	h2_is_progs_v6;

/* If USE_MULTIPLE_PROGS is defined as 1, Hexen II will look for a file
 * named "maplist.txt" in its searchpath and load a map-specific progs
 * file using the information therein.  The boss levels used this trick
 * in original Hexen II. The Portal of Praevus expansion and HexenWorld
 * do not do this, as they use a combined single progs.dat.
 * When progs.dat exists (it usually does), uHexen2 accepts maplist.txt
 * only if it is from the same game directory as progs.dat itself or if
 * it is from a searchpath with a higher priority.
 * Only for original hexen2, not for hexenworld. */
#define	USE_MULTIPLE_PROGS	1

void H2_PR_Init (void);

void H2_PR_ExecuteProgram (h2_func_t fnum);
void H2_PR_LoadProgs (void);

const char *H2_PR_GetString (int num);
int H2_PR_SetEngineString (const char *s);
int H2_PR_AllocString (int bufferlength, char **ptr);

void H2_PR_Profile_f (void);

h2_edict_t *H2_ED_Alloc (void);
h2_edict_t *H2_ED_Alloc_Temp (void);
void H2_ED_Free (h2_edict_t *ed);
void H2_ED_ClearEdict (h2_edict_t *e);

void H2_ED_Print (h2_edict_t *ed);
void H2_ED_Write (h2_file_t *f, h2_edict_t *ed);
const char *H2_ED_ParseEdict (const char *data, h2_edict_t *ent);

void H2_ED_WriteGlobals (h2_file_t *f);
void H2_ED_ParseGlobals (const char *data);

void H2_ED_LoadFromFile (const char *data);

/*
#define EDICT_NUM(n)		((edict_t *)(sv.edicts+ (n)*pr_edict_size))
#define NUM_FOR_EDICT(e)	(((byte *)(e) - sv.edicts) / pr_edict_size)
*/
h2_edict_t *H2_EDICT_NUM(int);
int H2_NUM_FOR_EDICT(h2_edict_t*);

#define	H2_NEXT_EDICT(e)		((h2_edict_t *)( (byte *)e + h2_pr_edict_size))

#define	H2_EDICT_TO_PROG(e)	(int)((byte *)e - (byte *)h2_sv.edicts)
#define H2_PROG_TO_EDICT(e)	((h2_edict_t *)((byte *)h2_sv.edicts + e))

#define	H2_G_FLOAT(o)		(h2_pr_globals[o])
#define	H2_G_INT(o)		(*(int *)&h2_pr_globals[o])
#define	H2_G_EDICT(o)		((h2_edict_t *)((byte *)h2_sv.edicts+ *(int *)&h2_pr_globals[o]))
#define H2_G_EDICTNUM(o)		H2_NUM_FOR_EDICT(H2_G_EDICT(o))
#define	H2_G_VECTOR(o)		(&h2_pr_globals[o])
#define	H2_G_STRING(o)		(H2_PR_GetString(*(h2_string_t *)&h2_pr_globals[o]))
#define	H2_G_FUNCTION(o)		(*(h2_func_t *)&h2_pr_globals[o])

#define	H2_E_FLOAT(e,o)		(((float*)&e->v)[o])
#define	H2_E_INT(e,o)		(*(int *)&((float*)&e->v)[o])
#define	H2_E_VECTOR(e,o)		(&((float*)&e->v)[o])
#define	H2_E_STRING(e,o)		(H2_PR_GetString(*(h2_string_t *)&((float*)&e->v)[o]))

typedef void (*h2_builtin_t) (void);
extern const h2_builtin_t *h2_pr_builtins;
extern const int h2_pr_numbuiltins;

extern	int		h2_pr_argc;

extern	qboolean	h2_pr_trace;
extern	h2_dfunction_t	*h2_pr_xfunction;
extern	int		h2_pr_xstatement;

extern	unsigned short	h2_pr_crc;

void H2_PR_RunError(const char *error, ...);

void H2_ED_PrintEdicts (void);
void H2_ED_PrintNum (int ent);

h2_eval_t *H2_GetEdictFieldValue(h2_edict_t *ed, const char *field);

extern	cvar_t		h2_max_temp_edicts;

extern	qboolean	h2_ignore_precache;

/* ---- world.h */

typedef struct
{
	vec3_t	normal;
	float	dist;
} h2_plane_t;

typedef struct
{
	qboolean	allsolid;	/* if true, plane is not valid */
	qboolean	startsolid;	/* if true, the initial point was in a solid area */
	qboolean	inopen, inwater;
	float	fraction;		/* time completed, 1.0 = didn't hit anything */
	vec3_t	endpos;			/* final position */
	h2_plane_t	plane;			/* surface normal at impact */
	h2_edict_t	*ent;			/* entity the surface is on */
} h2_trace_t;

#define	H2_MOVE_NORMAL		0
#define	H2_MOVE_NOMONSTERS	1
#define	H2_MOVE_MISSILE	2
#define	H2_MOVE_WATER		3
#define	H2_MOVE_PHASE		4

typedef struct h2_areanode_s
{
	int		axis;		/* -1 = leaf node */
	float	dist;
	struct h2_areanode_s	*children[2];
	link_t	trigger_edicts;
	link_t	solid_edicts;
} h2_areanode_t;

#define	H2_AREA_DEPTH	4
#define	H2_AREA_NODES	32

void H2_SV_ClearWorld (void);
/* called after the world model has been loaded, before linking any entities */

void H2_SV_UnlinkEdict (h2_edict_t *ent);
/* call before removing an entity, and before trying to move one, */
/* so it doesn't clip against itself */
/* flags ent->v.modified */

void H2_SV_LinkEdict (h2_edict_t *ent, qboolean touch_triggers);
/* Needs to be called any time an entity changes origin, mins, maxs, or solid */
/* flags ent->v.modified */
/* sets ent->v.absmin and ent->v.absmax */
/* if touchtriggers, calls prog functions for the intersected triggers */

int H2_SV_PointContents (vec3_t p);
/* returns the CONTENTS_* value from the world at the given point. */
/* does not check any entities at all */
/* the non-true version remaps the water current contents to content_water */

h2_edict_t	*H2_SV_TestEntityPosition (h2_edict_t *ent);

h2_trace_t H2_SV_Move (vec3_t start, vec3_t mins, vec3_t maxs, vec3_t end, int type, h2_edict_t *passedict);
/* mins and maxs are reletive */

/* if the entire move stays in a solid volume, trace.allsolid will be set */

/* if the starting point is in a solid, it will be allowed to move out */
/* to an open area */

/* nomonsters is used for line of sight or edge testing, where mosnters */
/* shouldn't be considered solid objects */

/* passedict is explicitly excluded from clipping checks (normally NULL) */

qboolean H2_SV_RecursiveHullCheck (hull_t *hull, int num, float p1f, float p2f, vec3_t p1, vec3_t p2, h2_trace_t *trace);

/* ---- server.h */

typedef struct
{
	int			maxclients;
	int			maxclientslimit;
	struct h2_client_s	*clients;		/* [maxclients] */
	int			serverflags;	/* episode completion information */
	qboolean	changelevel_issued;	/* cleared when at SV_SpawnServer */
} h2_server_static_t;

typedef enum
{
	H2_ss_loading,
	H2_ss_active
} h2_server_state_t;

typedef struct
{
	qboolean	active;		/* false if only a net client */
	unsigned	seed;		/* the random numbers it began with */

	qboolean	paused;
	qboolean	loadgame;	/* handle connections specially */

	double		time;

	int		lastcheck;	/* used by PF_checkclient */
	double		lastchecktime;

	char		name[64];	/* map name */
	char		midi_name[128];	/* midi file name */
	byte		cd_track;	/* cd track number */

	char		startspot[64];
	char		modelname[MAX_QPATH];	/* maps/<name>.bsp, for model_precache[0] */
	model_t	*worldmodel;
	const char	*model_precache[H2_MAX_MODELS];	/* NULL terminated */
	model_t	*models[H2_MAX_MODELS];
	const char	*sound_precache[H2_MAX_SOUNDS];	/* NULL terminated */
	const char	*lightstyles[H2_MAX_LIGHTSTYLES];
	struct EffectT	Effects[MAX_EFFECTS];

	int		num_edicts;
	h2_edict_t		*edicts;	/* can NOT be array indexed, because */
					/* edict_t is variable sized, but can */
					/* be used to reference the world ent */

	h2_server_state_t	state;		/* some actions are only valid during load */

	sizebuf_t	datagram;
	byte		datagram_buf[NET_MAXMESSAGE];

	sizebuf_t	reliable_datagram;	/* copied to all clients at end of frame */
	byte		reliable_datagram_buf[NET_MAXMESSAGE];

	sizebuf_t	signon;
	byte		signon_buf[NET_MAXMESSAGE];
} h2_server_t;

#define	H2_NUM_PING_TIMES		16
#define	H2_NUM_SPAWN_PARMS		16

typedef struct h2_client_s
{
	qboolean	active;		/* false = client is free */
	qboolean	spawned;	/* false = not in the level yet */
	h2_usercmd_t	cmd;		/* movement */
	vec3_t		wishdir;	/* intended motion calced from cmd */
	sizebuf_t	message;	/* what this one alone is told */
	byte		msgbuf[H2_MAX_MSGLEN];
	sizebuf_t	datagram;
	byte		datagram_buf[NET_MAXMESSAGE];
	h2_edict_t	*edict;		/* EDICT_NUM(clientnum+1) */
	char		name[32];
	int		colors;
	float		playerclass;
	float		spawn_parms[H2_NUM_SPAWN_PARMS];
	unsigned int	info_mask, info_mask2;	/* objectives */
} h2_client_t;

/* edict->movetype values */

#define	H2_MOVETYPE_NONE		0		/* never moves */
#define	H2_MOVETYPE_ANGLENOCLIP	1
#define	H2_MOVETYPE_ANGLECLIP	2
#define	H2_MOVETYPE_WALK		3		/* gravity */
#define	H2_MOVETYPE_STEP		4		/* gravity, special edge handling */
#define	H2_MOVETYPE_FLY		5
#define	H2_MOVETYPE_TOSS		6		/* gravity */
#define	H2_MOVETYPE_PUSH		7		/* no clip to world, push and crush */
#define	H2_MOVETYPE_NOCLIP		8
#define	H2_MOVETYPE_FLYMISSILE	9		/* extra size to monsters */
#define	H2_MOVETYPE_BOUNCE		10
/* #ifdef QUAKE2 */
#define	MOVETYPE_BOUNCEMISSILE	11		/* bounce w/o gravity */
#define	MOVETYPE_FOLLOW		12		/* track movement of aiment */
/* #endif */
#define	MOVETYPE_PUSHPULL	13		/* pushable/pullable object */
#define	MOVETYPE_SWIM		14		/* should keep the object in water */

/* edict->solid values */

#define	H2_SOLID_NOT		0		/* no interaction with other objects */
#define	H2_SOLID_TRIGGER		1		/* touch on edge, but not blocking */
#define	H2_SOLID_BBOX		2		/* touch on edge, block */
#define	H2_SOLID_SLIDEBOX		3		/* touch on edge, but not an onground */
#define	H2_SOLID_BSP		4		/* bsp clip, touch on edge, block */
#define	SOLID_PHASE		5		/* won't slow down when hitting entities flagged as FL_MONSTER */

/* edict->deadflag values */

#define	H2_DEAD_NO			0
#define	H2_DEAD_DYING		1
#define	H2_DEAD_DEAD		2

#define	H2_DAMAGE_NO		0		/* Cannot be damaged */
#define	H2_DAMAGE_YES		1		/* Can be damaged */
#define	DAMAGE_NO_GRENADE	2		/* Will not set off grenades */

/* edict->flags */

#define	H2_FL_FLY			1
#define	H2_FL_SWIM			2
#define	H2_FL_CONVEYOR		4
#define	H2_FL_CLIENT		8
#define	H2_FL_INWATER		16
#define	H2_FL_MONSTER		32
#define	H2_FL_GODMODE		64
#define	H2_FL_NOTARGET		128
#define	H2_FL_ITEM			256
#define	H2_FL_ONGROUND		512
#define	H2_FL_PARTIALGROUND	1024	/* not all corners are valid */
#define	H2_FL_WATERJUMP		2048	/* player jumping out of water */
#define	H2_FL_JUMPRELEASED		4096	/* for jump debouncing */
#define	FL_FLASHLIGHT		8192
#define	FL_ARCHIVE_OVERRIDE	1048576
#define	FL_ARTIFACTUSED		16384
#define	FL_MOVECHAIN_ANGLE	32768	/* when in a move chain, will update the angle */
/* the following three are for monster_pentacles of the mission pack */
#define	FL_HUNTFACE		65536	/* Makes monster go for enemy view_ofs thwn moving */
#define	FL_NOZ			131072	/* Monster will not automove on Z if flying or swimming */
#define	FL_SET_TRACE		262144	/* Trace will always be set for this monster (pentacles) */

#define	FL_CLASS_DEPENDENT	2097152	/* model will appear different to each player */
#define	FL_SPECIAL_ABILITY1	4194304	/* has 1st special ability */
#define	FL_SPECIAL_ABILITY2	8388608	/* has 2nd special ability */

#define	FL2_CROUCHED		4096

/* Built-in Spawn Flags */

#define	SPAWNFLAG_NOT_PALADIN		0x00000100
#define	SPAWNFLAG_NOT_CLERIC		0x00000200
#define	SPAWNFLAG_NOT_NECROMANCER	0x00000400
#define	SPAWNFLAG_NOT_THEIF		0x00000800
#define	H2_SPAWNFLAG_NOT_EASY		0x00001000
#define	H2_SPAWNFLAG_NOT_MEDIUM		0x00002000
#define	H2_SPAWNFLAG_NOT_HARD		0x00004000
#define	H2_SPAWNFLAG_NOT_DEATHMATCH	0x00008000
#define	SPAWNFLAG_NOT_COOP		0x00010000
#define	SPAWNFLAG_NOT_SINGLE		0x00020000
/* SPAWNFLAG_NOT_DEMON is NOT used: ED_LoadFromFile
 * checks SPAWNFLAG_NOT_NECROMANCER for CLASS_DEMON !! */
#define	SPAWNFLAG_NOT_DEMON		0x00040000

/* server flags */

#define	SFL_EPISODE_1		1
#define	SFL_EPISODE_2		2
#define	SFL_EPISODE_3		4
#define	SFL_EPISODE_4		8
#define	SFL_NEW_UNIT		16
#define	SFL_NEW_EPISODE		32
#define	SFL_CROSS_TRIGGERS	65280

extern	cvar_t	h2_randomclass, h2_cl_playerclass;

extern	h2_server_static_t	h2_svs;		/* persistant server info */
extern	h2_server_t	*h2_sv_p;		/* local server */
#define h2_sv (*h2_sv_p)

extern	int		h2_sv_protocol;	/* protocol version to use */

extern	h2_client_t	*h2_host_client;

extern	h2_edict_t		*h2_sv_player;

void H2_SV_Init (void);
void H2_SV_UserInit (void);

void H2_SV_StartParticle (vec3_t org, vec3_t dir, int color, int count);
void H2_SV_StartParticle2 (vec3_t org, vec3_t dmin, vec3_t dmax, int color, int effect, int count);
void H2_SV_StartParticle3 (vec3_t org, vec3_t box, int color, int effect, int count);
void H2_SV_StartParticle4 (vec3_t org, float radius, int color, int effect, int count);
void H2_SV_StartSound (h2_edict_t *entity, int channel, const char *sample, int volume, float attenuation);
void H2_SV_StopSound (h2_edict_t *entity, int channel);
void H2_SV_UpdateSoundPos (h2_edict_t *entity, int channel);

void H2_SV_DropClient (qboolean crash);

void H2_SV_Edicts (const char *Name);

void H2_SV_SendClientMessages (void);
void H2_SV_ClearDatagram (void);

int H2_SV_ModelIndex (const char *name);

void H2_SV_SetIdealPitch (void);

void H2_SV_AddUpdates (void);

void H2_SV_ClientThink (void);
void H2_SV_AddClientToServer (struct qsocket_s	*ret);

void H2_SV_ClientPrintf (unsigned int unused, const char *fmt, ...);
void H2_SV_BroadcastPrintf (const char *fmt, ...);

void H2_SV_Physics (void);

qboolean H2_SV_CheckBottom (h2_edict_t *ent);
qboolean H2_SV_movestep (h2_edict_t *ent, vec3_t move, qboolean relink, qboolean noenemy,
					  qboolean set_trace);


void H2_SV_MoveToGoal (void);

void H2_SV_RunClients (void);
void H2_SV_SpawnServer (const char *server, const char *startspot);

const char *H2_SV_GetLevelname (void);

void H2_SV_ParseEffect (sizebuf_t *sb);
void H2_SV_UpdateEffects (sizebuf_t *sb);
void H2_SV_SaveEffects (h2_file_t *FH);
void H2_SV_LoadEffects (h2_file_t *FH);



/* h2_main.c */
#define H2_CLASSES 5
#define H2_COUNT(a) ((int)(sizeof(a) / sizeof((a)[0])))
#define H2_EF_NODRAW 0x80
#define H2_EF_DARKLIGHT 0x10
#define H2_EF_DARKFIELD 0x20
#define H2_EF_LIGHT 0x40

/* what a model of its is drawn with */


extern int h2_current_skill;
extern unsigned h2_info_mask, h2_info_mask2;	/* objectives */
extern int h2_host_string_count;

void H2_Buffer(sizebuf_t *b, byte *data, int size);
void H2_FPrintf(h2_file_t *f, const char *fmt, ...);
qboolean H2_FGets(h2_file_t *f, char *line, int size);
void H2_ClientCommands(const char *fmt, ...);
void H2_Cvar(cvar_t *v);
extern const mleaf_t *h2_checkleaf;
void H2_ClearMemory(void);
int H2_SaveGamestate(qboolean clients);
qboolean H2_Portals(void);
void *H2_HunkAlloc(int size, const char *name);
char *H2_Strdup(const char *s);
void H2_LoadStrings(void);
const char *H2_GetString(int i);

#define h2_msg_badread msg_badread
#define H2_MSG_WriteChar MSG_WriteChar
#define H2_MSG_WriteByte MSG_WriteByte
#define H2_MSG_WriteShort MSG_WriteShort
#define H2_MSG_WriteLong MSG_WriteLong
#define H2_MSG_WriteFloat MSG_WriteFloat
#define H2_MSG_WriteString MSG_WriteString
#define H2_MSG_BeginReading MSG_BeginReading
#define H2_MSG_ReadChar MSG_ReadChar
#define H2_MSG_ReadByte MSG_ReadByte
#define H2_MSG_ReadShort MSG_ReadShort
#define H2_MSG_ReadLong MSG_ReadLong
#define H2_MSG_ReadFloat MSG_ReadFloat
#define H2_MSG_ReadString MSG_ReadString
void H2_MSG_WriteCoord(sizebuf_t *sb, float f);
void H2_MSG_WriteAngle(sizebuf_t *sb, float f);
float H2_MSG_ReadCoord(void);
float H2_MSG_ReadAngle(void);
void H2_SV_ConnectClient(qboolean keep);
void H2_SV_CleanupEnts(void);
void H2_SV_DropClient(qboolean crash);

#define	STRINGTEMP_BUFFERS		16
int H2_TempStringIndex(const char *s);	/* -1: none of them */
const char *H2_TempString(int i);

/* Save states, each part in the file that has the variables */
struct state_s;
void H2_PF_State(struct state_s *st);
void H2_PR_State(struct state_s *st);	/* the strings */
void H2_ED_State(struct state_s *st);
void H2_WorldState(struct state_s *st);
void H2_CL_State(struct state_s *st);
void H2_EffectState(struct state_s *st);
void H2_HudState(struct state_s *st);

#endif /* H2_LOCAL_H */
