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
/* h2_progs.c -- Hexen II's progs: their machine and their entities
 *
 * Out of Hammer of Thyrion (uHexen2), for this core.
 */

#include "forget.h"
#include "h2_local.h"
#include "savestate.h"

/*
 * A QuakeC boolean is the float 1.0 or 0.0.  It is stored as those exact bit
 * patterns, as an integer, and not by assigning a C truth value to a float:
 * with -ffast-math (so -fno-signed-zeros) a compiler may give the false case
 * as an operand that is zero, and so as -0.0 (0x80000000).  OP_IF and OP_IFNOT
 * test the bits as an integer, where that is true, and a program that tests
 * "a || b" in one place and "!a && !b" in another then calls itself forever
 * (player_stand1 and player_run, with a velocity of -0.0).
 */
#define PR_FLOAT_ONE_BITS	0x3f800000
#define PR_BOOL(x)		((x) ? PR_FLOAT_ONE_BITS : 0)
typedef char pr_float_is_an_int[(sizeof(float) == sizeof(int)) ? 1 : -1];


/* HEADER FILES ------------------------------------------------------------ */

/* MACROS ------------------------------------------------------------------ */

#define H2_MAX_STACK_DEPTH	64	/* was 32 */
#define H2_LOCALSTACK_SIZE	2048

/* TYPES ------------------------------------------------------------------- */

typedef struct
{
	int		s;
	h2_dfunction_t	*f;
} h2_prstack_t;

/* switch types */
enum {
	SWITCH_F,
	SWITCH_V,
	SWITCH_S,
	SWITCH_E,
	SWITCH_FNC
};

/* EXTERNAL FUNCTION PROTOTYPES -------------------------------------------- */

const char *H2_PR_GlobalString(int ofs);
const char *H2_PR_GlobalStringNoContents(int ofs);

/* PUBLIC FUNCTION PROTOTYPES ---------------------------------------------- */

/* PRIVATE FUNCTION PROTOTYPES --------------------------------------------- */

static int EnterFunction(h2_dfunction_t *f);
static int LeaveFunction(void);
static void PrintStatement(h2_dstatement_t *s);
static void PrintCallHistory(void);

/* EXTERNAL DATA DECLARATIONS ---------------------------------------------- */

/* PUBLIC DATA DEFINITIONS ------------------------------------------------- */

qboolean	h2_pr_trace;
h2_dfunction_t	*h2_pr_xfunction;
int		h2_pr_xstatement;
int		h2_pr_argc;

/* PRIVATE DATA DEFINITIONS ------------------------------------------------ */

static h2_prstack_t h2_pr_stack[H2_MAX_STACK_DEPTH];
static int h2_pr_depth;
static int h2_localstack[H2_LOCALSTACK_SIZE];
static int h2_localstack_used;

static const char *h2_pr_opnames[] =
{
	"DONE",
	"MUL_F", "MUL_V",  "MUL_FV", "MUL_VF",
	"DIV",
	"ADD_F", "ADD_V",
	"SUB_F", "SUB_V",
	"EQ_F", "EQ_V", "EQ_S", "EQ_E", "EQ_FNC",
	"NE_F", "NE_V", "NE_S", "NE_E", "NE_FNC",
	"LE", "GE", "LT", "GT",
	"INDIRECT", "INDIRECT", "INDIRECT",
	"INDIRECT", "INDIRECT", "INDIRECT",
	"ADDRESS",
	"STORE_F", "STORE_V", "STORE_S",
	"STORE_ENT", "STORE_FLD", "STORE_FNC",
	"STOREP_F", "STOREP_V", "STOREP_S",
	"STOREP_ENT", "STOREP_FLD", "STOREP_FNC",
	"RETURN",
	"NOT_F", "NOT_V", "NOT_S", "NOT_ENT", "NOT_FNC",
	"IF", "IFNOT",
	"CALL0", "CALL1", "CALL2", "CALL3", "CALL4",
	"CALL5", "CALL6", "CALL7", "CALL8",
	"STATE",
	"GOTO",
	"AND", "OR",
	"BITAND", "BITOR",
	"OP_MULSTORE_F", "OP_MULSTORE_V", "OP_MULSTOREP_F", "OP_MULSTOREP_V",
	"OP_DIVSTORE_F", "OP_DIVSTOREP_F",
	"OP_ADDSTORE_F", "OP_ADDSTORE_V", "OP_ADDSTOREP_F", "OP_ADDSTOREP_V",
	"OP_SUBSTORE_F", "OP_SUBSTORE_V", "OP_SUBSTOREP_F", "OP_SUBSTOREP_V",
	"OP_FETCH_GBL_F",
	"OP_FETCH_GBL_V",
	"OP_FETCH_GBL_S",
	"OP_FETCH_GBL_E",
	"OP_FETCH_GBL_FNC",
	"OP_CSTATE", "OP_CWSTATE",

	"OP_THINKTIME",

	"OP_BITSET", "OP_BITSETP", "OP_BITCLR",	"OP_BITCLRP",

	"OP_RAND0", "OP_RAND1",	"OP_RAND2",	"OP_RANDV0", "OP_RANDV1", "OP_RANDV2",

	"OP_SWITCH_F", "OP_SWITCH_V", "OP_SWITCH_S", "OP_SWITCH_E", "OP_SWITCH_FNC",

	"OP_CASE",
	"OP_CASERANGE"

};

/* CODE -------------------------------------------------------------------- */

/* PR_ExecuteProgram */

/* unsigned short casts were needed with progs version 6.
 * we are now processing progs internally as version 7. */
#define OPA ((h2_eval_t *)&h2_pr_globals[st->a])
#define OPB ((h2_eval_t *)&h2_pr_globals[st->b])
#define OPC ((h2_eval_t *)&h2_pr_globals[st->c])

/* What the program makes a pointer of, or a field, lies in the edicts; the
 * field that is a vector ends there too */
#define H2_CHECK_POINTER() \
	do { \
		if ((unsigned)b->_int > (unsigned)(edicts_size - 12) || (b->_int & 3)) \
			goto bad_pointer; \
	} while (0)
#define H2_CHECK_FIELD() \
	do { \
		if ((unsigned)a->edict > (unsigned)(edicts_size - h2_pr_edict_size) \
			|| (a->edict & 3) || (unsigned)b->_int >= (unsigned)h2_progs->entityfields) \
			goto bad_pointer; \
	} while (0)

void H2_PR_ExecuteProgram (h2_func_t fnum)
{
	const int	edicts_size = H2_MAX_EDICTS * h2_pr_edict_size;
	h2_eval_t		*ptr, *a, *b, *c;
	float		*vecptr;
	h2_dstatement_t	*st;
	h2_dfunction_t	*f, *newf;
	h2_edict_t		*ed;
	int		jump_ofs;
	int exitdepth;
	int profile, startprofile;
	/* switch/case support:  */
	int	case_type = -1;
	float	switch_float = 0;

	if (!fnum || fnum >= h2_progs->numfunctions)
	{
		if (*h2_sv_globals.self)
		{
			H2_ED_Print(H2_PROG_TO_EDICT(*h2_sv_globals.self));
		}
		Host_Error("%s: NULL function", __func__);
	}

	f = &h2_pr_functions[fnum];

	h2_pr_trace = false;

	exitdepth = h2_pr_depth;

	st = &h2_pr_statements[EnterFunction(f)];
	startprofile = profile = 0;

    while (1)
    {
	st++;	/* next statement */
	a = OPA;
	b = OPB;
	c = OPC;

	if (++profile > 100000)
	{
		h2_pr_xstatement = st - h2_pr_statements;
		H2_PR_RunError("runaway loop error");
	}

	if (h2_pr_trace)
	{
		PrintStatement(st);
	}

	switch (st->op)
	{
	case H2_OP_ADD_F:
		c->_float = a->_float + b->_float;
		break;
	case H2_OP_ADD_V:
		c->vector[0] = a->vector[0] + b->vector[0];
		c->vector[1] = a->vector[1] + b->vector[1];
		c->vector[2] = a->vector[2] + b->vector[2];
		break;

	case H2_OP_SUB_F:
		c->_float = a->_float - b->_float;
		break;
	case H2_OP_SUB_V:
		c->vector[0] = a->vector[0] - b->vector[0];
		c->vector[1] = a->vector[1] - b->vector[1];
		c->vector[2] = a->vector[2] - b->vector[2];
		break;

	case H2_OP_MUL_F:
		c->_float = a->_float * b->_float;
		break;
	case H2_OP_MUL_V:
		c->_float = a->vector[0] * b->vector[0] +
			    a->vector[1] * b->vector[1] +
			    a->vector[2] * b->vector[2];
		break;
	case H2_OP_MUL_FV:
		c->vector[0] = a->_float * b->vector[0];
		c->vector[1] = a->_float * b->vector[1];
		c->vector[2] = a->_float * b->vector[2];
		break;
	case H2_OP_MUL_VF:
		c->vector[0] = b->_float * a->vector[0];
		c->vector[1] = b->_float * a->vector[1];
		c->vector[2] = b->_float * a->vector[2];
		break;

	case H2_OP_DIV_F:
		c->_float = a->_float / b->_float;
		break;

	case H2_OP_BITAND:
		c->_float = (int)a->_float & (int)b->_float;
		break;

	case H2_OP_BITOR:
		c->_float = (int)a->_float | (int)b->_float;
		break;

	case H2_OP_GE:
		c->_int = PR_BOOL(a->_float >= b->_float);
		break;
	case H2_OP_LE:
		c->_int = PR_BOOL(a->_float <= b->_float);
		break;
	case H2_OP_GT:
		c->_int = PR_BOOL(a->_float > b->_float);
		break;
	case H2_OP_LT:
		c->_int = PR_BOOL(a->_float < b->_float);
		break;
	case H2_OP_AND:
		c->_int = PR_BOOL(a->_float && b->_float);
		break;
	case H2_OP_OR:
		c->_int = PR_BOOL(a->_float || b->_float);
		break;

	case H2_OP_NOT_F:
		c->_int = PR_BOOL(!a->_float);
		break;
	case H2_OP_NOT_V:
		c->_int = PR_BOOL(!a->vector[0] && !a->vector[1] && !a->vector[2]);
		break;
	case H2_OP_NOT_S:
		c->_int = PR_BOOL(!a->string || !*H2_PR_GetString(a->string));
		break;
	case H2_OP_NOT_FNC:
		c->_int = PR_BOOL(!a->function);
		break;
	case H2_OP_NOT_ENT:
		c->_int = PR_BOOL((H2_PROG_TO_EDICT(a->edict) == h2_sv.edicts));
		break;

	case H2_OP_EQ_F:
		c->_int = PR_BOOL(a->_float == b->_float);
		break;
	case H2_OP_EQ_V:
		c->_int = PR_BOOL((a->vector[0] == b->vector[0]) &&
			    (a->vector[1] == b->vector[1]) &&
			    (a->vector[2] == b->vector[2]));
		break;
	case H2_OP_EQ_S:
		c->_int = PR_BOOL(!strcmp(H2_PR_GetString(a->string), H2_PR_GetString(b->string)));
		break;
	case H2_OP_EQ_E:
		c->_int = PR_BOOL(a->_int == b->_int);
		break;
	case H2_OP_EQ_FNC:
		c->_int = PR_BOOL(a->function == b->function);
		break;

	case H2_OP_NE_F:
		c->_int = PR_BOOL(a->_float != b->_float);
		break;
	case H2_OP_NE_V:
		c->_int = PR_BOOL((a->vector[0] != b->vector[0]) ||
			    (a->vector[1] != b->vector[1]) ||
			    (a->vector[2] != b->vector[2]));
		break;
	case H2_OP_NE_S:
		c->_float = strcmp(H2_PR_GetString(a->string), H2_PR_GetString(b->string));
		break;
	case H2_OP_NE_E:
		c->_int = PR_BOOL(a->_int != b->_int);
		break;
	case H2_OP_NE_FNC:
		c->_int = PR_BOOL(a->function != b->function);
		break;

	case H2_OP_STORE_F:
	case H2_OP_STORE_ENT:
	case H2_OP_STORE_FLD:	/* integers */
	case H2_OP_STORE_S:
	case H2_OP_STORE_FNC:	/* pointers */
		b->_int = a->_int;
		break;
	case H2_OP_STORE_V:
		b->vector[0] = a->vector[0];
		b->vector[1] = a->vector[1];
		b->vector[2] = a->vector[2];
		break;

	case H2_OP_STOREP_F:
	case H2_OP_STOREP_ENT:
	case H2_OP_STOREP_FLD:	/* integers */
	case H2_OP_STOREP_S:
	case H2_OP_STOREP_FNC:	/* pointers */
		H2_CHECK_POINTER();
		ptr = (h2_eval_t *)((byte *)h2_sv.edicts + b->_int);
		ptr->_int = a->_int;
		break;
	case H2_OP_STOREP_V:
		H2_CHECK_POINTER();
		ptr = (h2_eval_t *)((byte *)h2_sv.edicts + b->_int);
		ptr->vector[0] = a->vector[0];
		ptr->vector[1] = a->vector[1];
		ptr->vector[2] = a->vector[2];
		break;

	case OP_MULSTORE_F:	/* f *= f */
		b->_float *= a->_float;
		break;
	case OP_MULSTORE_V:	/* v *= f */
		b->vector[0] *= a->_float;
		b->vector[1] *= a->_float;
		b->vector[2] *= a->_float;
		break;
	case OP_MULSTOREP_F:	/* e.f *= f */
		H2_CHECK_POINTER();
		ptr = (h2_eval_t *)((byte *)h2_sv.edicts + b->_int);
		c->_float = (ptr->_float *= a->_float);
		break;
	case OP_MULSTOREP_V:	/* e.v *= f */
		H2_CHECK_POINTER();
		ptr = (h2_eval_t *)((byte *)h2_sv.edicts + b->_int);
		c->vector[0] = (ptr->vector[0] *= a->_float);
		c->vector[0] = (ptr->vector[1] *= a->_float);
		c->vector[0] = (ptr->vector[2] *= a->_float);
		break;

	case OP_DIVSTORE_F:	/* f /= f */
		b->_float /= a->_float;
		break;
	case OP_DIVSTOREP_F:	/* e.f /= f */
		H2_CHECK_POINTER();
		ptr = (h2_eval_t *)((byte *)h2_sv.edicts + b->_int);
		c->_float = (ptr->_float /= a->_float);
		break;

	case OP_ADDSTORE_F:	/* f += f */
		b->_float += a->_float;
		break;
	case OP_ADDSTORE_V:	/* v += v */
		b->vector[0] += a->vector[0];
		b->vector[1] += a->vector[1];
		b->vector[2] += a->vector[2];
		break;
	case OP_ADDSTOREP_F:	/* e.f += f */
		H2_CHECK_POINTER();
		ptr = (h2_eval_t *)((byte *)h2_sv.edicts + b->_int);
		c->_float = (ptr->_float += a->_float);
		break;
	case OP_ADDSTOREP_V:	/* e.v += v */
		H2_CHECK_POINTER();
		ptr = (h2_eval_t *)((byte *)h2_sv.edicts + b->_int);
		c->vector[0] = (ptr->vector[0] += a->vector[0]);
		c->vector[1] = (ptr->vector[1] += a->vector[1]);
		c->vector[2] = (ptr->vector[2] += a->vector[2]);
		break;

	case OP_SUBSTORE_F:	/* f -= f */
		b->_float -= a->_float;
		break;
	case OP_SUBSTORE_V:	/* v -= v */
		b->vector[0] -= a->vector[0];
		b->vector[1] -= a->vector[1];
		b->vector[2] -= a->vector[2];
		break;
	case OP_SUBSTOREP_F:	/* e.f -= f */
		H2_CHECK_POINTER();
		ptr = (h2_eval_t *)((byte *)h2_sv.edicts + b->_int);
		c->_float = (ptr->_float -= a->_float);
		break;
	case OP_SUBSTOREP_V:	/* e.v -= v */
		H2_CHECK_POINTER();
		ptr = (h2_eval_t *)((byte *)h2_sv.edicts + b->_int);
		c->vector[0] = (ptr->vector[0] -= a->vector[0]);
		c->vector[1] = (ptr->vector[1] -= a->vector[1]);
		c->vector[2] = (ptr->vector[2] -= a->vector[2]);
		break;

	case H2_OP_ADDRESS:
		H2_CHECK_FIELD();
		ed = H2_PROG_TO_EDICT(a->edict);
		if (ed == (h2_edict_t *)h2_sv.edicts && h2_sv.state == H2_ss_active)
		{
			h2_pr_xstatement = st - h2_pr_statements;
			H2_PR_RunError("assignment to world entity");
		}
		c->_int = (byte *)((int *)&ed->v + b->_int) - (byte *)h2_sv.edicts;
		break;

	case H2_OP_LOAD_F:
	case H2_OP_LOAD_FLD:
	case H2_OP_LOAD_ENT:
	case H2_OP_LOAD_S:
	case H2_OP_LOAD_FNC:
		H2_CHECK_FIELD();
		ed = H2_PROG_TO_EDICT(a->edict);
		ptr = (h2_eval_t *)((int *)&ed->v + b->_int);
		c->_int = ptr->_int;
		break;

	case H2_OP_LOAD_V:
		H2_CHECK_FIELD();
		ed = H2_PROG_TO_EDICT(a->edict);
		ptr = (h2_eval_t *)((int *)&ed->v + b->_int);
		c->vector[0] = ptr->vector[0];
		c->vector[1] = ptr->vector[1];
		c->vector[2] = ptr->vector[2];
		break;

	case OP_FETCH_GBL_F:
	case OP_FETCH_GBL_S:
	case OP_FETCH_GBL_E:
	case OP_FETCH_GBL_FNC:
	  {	int i = (int)b->_float;
		if (i < 0 || i > H2_G_INT(st->a - 1) || i >= h2_progs->numglobals - st->a)
		{
			h2_pr_xstatement = st - h2_pr_statements;
			H2_PR_RunError("array index out of bounds: %d", i);
		}
		ptr = (h2_eval_t *)&h2_pr_globals[st->a + i];
		c->_int = ptr->_int;
	  }	break;
	case OP_FETCH_GBL_V:
	  {	int i = (int)b->_float;
		if (i < 0 || i > H2_G_INT(st->a - 1) || i >= (h2_progs->numglobals - st->a) / 3)
		{
			h2_pr_xstatement = st - h2_pr_statements;
			H2_PR_RunError("array index out of bounds: %d", i);
		}
		ptr = (h2_eval_t *)&h2_pr_globals[st->a + (i * 3)];
		c->vector[0] = ptr->vector[0];
		c->vector[1] = ptr->vector[1];
		c->vector[2] = ptr->vector[2];
	  }	break;

	case H2_OP_IFNOT:
		if (!a->_int)
		{
		/* Pa3PyX: a, b, and c used to be signed shorts for progs v6,
		 * now they are signed ints.  The problem is, they were used
		 * as signed sometimes and as unsigned other times - most of
		 * the time they were used as unsigned with an explicit cast
		 * in PR_ExecuteProgram().  When we convert the old progs to
		 * to the new format in PR_ConvertOldStmts(), we zero-extend
		 * them instead of sign-extending them for that reason: if we
		 * sign-extend them, most of the code will not work - we will
		 * have negative array offsets in PR_ExecuteProgram(), among
		 * other things.  Note that they are cast to unsigned short
		 * in PR_ConvertOldStmts() prior to assigning them to what is
		 * now int.  There are a few instances where these shorts are
		 * used as signed as in the case below where negative offsets
		 * are needed.  Since we now have a zero-extended number in a,
		 * b, and c, we must change it back to signed short, so that
		 * when it is added with and assigned to an int, the result
		 * ends up sign-extended and we get a proper negative offset,
		 * if there is one.
		 */
			jump_ofs = st->b;
			if (h2_is_progs_v6) jump_ofs = (signed short)jump_ofs;
			st += jump_ofs - 1;	/* -1 to offset the st++ */
		}
		break;

	case H2_OP_IF:
		if (a->_int)
		{
			jump_ofs = st->b;
			if (h2_is_progs_v6) jump_ofs = (signed short)jump_ofs;
			st += jump_ofs - 1;	/* -1 to offset the st++ */
		}
		break;

	case H2_OP_GOTO:
		jump_ofs = st->a;
		if (h2_is_progs_v6) jump_ofs = (signed short)jump_ofs;
		st += jump_ofs - 1;	/* -1 to offset the st++ */
		break;

	case H2_OP_CALL8:
	case H2_OP_CALL7:
	case H2_OP_CALL6:
	case H2_OP_CALL5:
	case H2_OP_CALL4:
	case H2_OP_CALL3:
	case H2_OP_CALL2:	/* Copy second arg to shared space */
		vecptr = H2_G_VECTOR(H2_OFS_PARM1);
		VectorCopy(c->vector, vecptr);
	case H2_OP_CALL1:	/* Copy first arg to shared space */
		vecptr = H2_G_VECTOR(H2_OFS_PARM0);
		VectorCopy(b->vector, vecptr);
	case H2_OP_CALL0:
		h2_pr_xfunction->profile += profile - startprofile;
		startprofile = profile;
		h2_pr_xstatement = st - h2_pr_statements;
		h2_pr_argc = st->op - H2_OP_CALL0;
		if (!a->function)
		{
			H2_PR_RunError("NULL function");
		}
		if ((unsigned)a->function >= (unsigned)h2_progs->numfunctions)
		{
			H2_PR_RunError("no function %d", (int)a->function);
		}
		newf = &h2_pr_functions[a->function];
		if (newf->first_statement < 0)
		{ /* Built-in function */
			const int i = newf->first_statement;
			if (i <= -h2_pr_numbuiltins)
			{
				H2_PR_RunError("Bad builtin call number %d", i);
			}
			h2_pr_builtins[-i]();
			break;
		}
		/* Normal function */
		st = &h2_pr_statements[EnterFunction(newf)];
		break;

	case H2_OP_DONE:
	case H2_OP_RETURN:
	  {
		float *retptr = &h2_pr_globals[H2_OFS_RETURN];
		float *valptr = &h2_pr_globals[st->a];
		h2_pr_xfunction->profile += profile - startprofile;
		startprofile = profile;
		h2_pr_xstatement = st - h2_pr_statements;
		*retptr++ = *valptr++;
		*retptr++ = *valptr++;
		*retptr   = *valptr;
		st = &h2_pr_statements[LeaveFunction()];
		if (h2_pr_depth == exitdepth)
		{ /* Done */
			return;
		}
	  }	break;

	case H2_OP_STATE:
		ed = H2_PROG_TO_EDICT(*h2_sv_globals.self);
/* Id 1.07 changes
#ifdef FPS_20
		ed->v.nextthink = *sv_globals.time + 0.05;
#else
		ed->v.nextthink = *sv_globals.time + 0.1;
#endif
*/
		ed->v.nextthink = *h2_sv_globals.time + HX_FRAME_TIME;
		ed->v.frame = a->_float;
		ed->v.think = b->function;
		break;

	case OP_CSTATE:	/* Cycle state */
	  {	int startFrame, endFrame;
		ed = H2_PROG_TO_EDICT(*h2_sv_globals.self);
		ed->v.nextthink = *h2_sv_globals.time + HX_FRAME_TIME;
		ed->v.think = h2_pr_xfunction - h2_pr_functions;
		*h2_sv_globals.cycle_wrapped = false;
		startFrame = (int)a->_float;
		endFrame = (int)b->_float;
		if (startFrame <= endFrame)
		{ /* Increment */
			if (ed->v.frame < startFrame || ed->v.frame > endFrame)
			{
				ed->v.frame = startFrame;
			}
			else
			{
				ed->v.frame++;
				if (ed->v.frame > endFrame)
				{
					*h2_sv_globals.cycle_wrapped = true;
					ed->v.frame = startFrame;
				}
			}
		}
		else
		{ /* Decrement */
			if (ed->v.frame > startFrame || ed->v.frame < endFrame)
			{
				ed->v.frame = startFrame;
			}
			else
			{
				ed->v.frame--;
				if (ed->v.frame < endFrame)
				{
					*h2_sv_globals.cycle_wrapped = true;
					ed->v.frame = startFrame;
				}
			}
		}
	  }	break;

	case OP_CWSTATE:	/* Cycle weapon state */
	  {	int startFrame, endFrame;
		ed = H2_PROG_TO_EDICT(*h2_sv_globals.self);
		ed->v.nextthink = *h2_sv_globals.time + HX_FRAME_TIME;
		ed->v.think = h2_pr_xfunction - h2_pr_functions;
		*h2_sv_globals.cycle_wrapped = false;
		startFrame = (int)a->_float;
		endFrame = (int)b->_float;
		if (startFrame <= endFrame)
		{ /* Increment */
			if (ed->v.weaponframe < startFrame
				|| ed->v.weaponframe > endFrame)
			{
				ed->v.weaponframe = startFrame;
			}
			else
			{
				ed->v.weaponframe++;
				if (ed->v.weaponframe > endFrame)
				{
					*h2_sv_globals.cycle_wrapped = true;
					ed->v.weaponframe = startFrame;
				}
			}
		}
		else
		{ /* Decrement */
			if (ed->v.weaponframe > startFrame
				|| ed->v.weaponframe < endFrame)
			{
				ed->v.weaponframe = startFrame;
			}
			else
			{
				ed->v.weaponframe--;
				if (ed->v.weaponframe < endFrame)
				{
					*h2_sv_globals.cycle_wrapped = true;
					ed->v.weaponframe = startFrame;
				}
			}
		}
	  }	break;

	case OP_THINKTIME:
		if ((unsigned)a->edict > (unsigned)(edicts_size - h2_pr_edict_size) || (a->edict & 3))
			goto bad_pointer;
		ed = H2_PROG_TO_EDICT(a->edict);
		if (ed == (h2_edict_t *)h2_sv.edicts && h2_sv.state == H2_ss_active)
		{
			h2_pr_xstatement = st - h2_pr_statements;
			H2_PR_RunError("assignment to world entity");
		}
		ed->v.nextthink = *h2_sv_globals.time + b->_float;
		break;

	case OP_BITSET:		/* f (+) f */
		b->_float = (int)b->_float | (int)a->_float;
		break;
	case OP_BITSETP:	/* e.f (+) f */
		H2_CHECK_POINTER();
		ptr = (h2_eval_t *)((byte *)h2_sv.edicts + b->_int);
		ptr->_float = (int)ptr->_float | (int)a->_float;
		break;
	case OP_BITCLR:		/* f (-) f */
		b->_float = (int)b->_float & ~((int)a->_float);
		break;
	case OP_BITCLRP:	/* e.f (-) f */
		H2_CHECK_POINTER();
		ptr = (h2_eval_t *)((byte *)h2_sv.edicts + b->_int);
		ptr->_float = (int)ptr->_float & ~((int)a->_float);
		break;

	case OP_RAND0:
	  {	float val;
		val = Q_rand() * (1.0 / 0x7fffffff);
		H2_G_FLOAT(H2_OFS_RETURN) = val;
	  }	break;
	case OP_RAND1:
	  {	float val;
		val = Q_rand() * (1.0 / 0x7fffffff) * a->_float;
		H2_G_FLOAT(H2_OFS_RETURN) = val;
	  }	break;
	case OP_RAND2:
	  {	float val;
		if (a->_float < b->_float)
		{
			val = a->_float + (Q_rand() * (1.0 / 0x7fffffff) * (b->_float - a->_float));
		}
		else
		{
			val = b->_float + (Q_rand() * (1.0 / 0x7fffffff) * (a->_float - b->_float));
		}
		H2_G_FLOAT(H2_OFS_RETURN) = val;
	  }	break;
	case OP_RANDV0:
	  {	float val;
		float *retptr = &H2_G_FLOAT(H2_OFS_RETURN);
		val = Q_rand() * (1.0 / 0x7fffffff);
		*retptr++ = val;
		val = Q_rand() * (1.0 / 0x7fffffff);
		*retptr++ = val;
		val = Q_rand() * (1.0 / 0x7fffffff);
		*retptr   = val;
	  }	break;
	case OP_RANDV1:
	  {	float val;
		float *retptr = &H2_G_FLOAT(H2_OFS_RETURN);
		val = Q_rand() * (1.0 / 0x7fffffff) * a->vector[0];
		*retptr++ = val;
		val = Q_rand() * (1.0 / 0x7fffffff) * a->vector[1];
		*retptr++ = val;
		val = Q_rand() * (1.0 / 0x7fffffff) * a->vector[2];
		*retptr   = val;
	  }	break;
	case OP_RANDV2:
	  {	float val;
		int	i;
		float *retptr = &H2_G_FLOAT(H2_OFS_RETURN);
		for (i = 0; i < 3; i++)
		{
			if (a->vector[i] < b->vector[i])
			{
				val = a->vector[i] + (Q_rand() * (1.0 / 0x7fffffff) * (b->vector[i] - a->vector[i]));
			}
			else
			{
				val = b->vector[i] + (Q_rand() * (1.0 / 0x7fffffff) * (a->vector[i] - b->vector[i]));
			}
			*retptr++ = val;
		}
	  }	break;
	case OP_SWITCH_F:
		case_type = SWITCH_F;
		switch_float = a->_float;
		jump_ofs = st->b;
		if (h2_is_progs_v6) jump_ofs = (signed short)jump_ofs;
		st += jump_ofs - 1;	/* -1 to offset the st++ */
		break;
	case OP_SWITCH_V:
	case OP_SWITCH_S:
	case OP_SWITCH_E:
	case OP_SWITCH_FNC:
		h2_pr_xstatement = st - h2_pr_statements;
		H2_PR_RunError("%s not done yet!", h2_pr_opnames[st->op]);
		break;

	case OP_CASERANGE:
		if (case_type != SWITCH_F)
		{
			h2_pr_xstatement = st - h2_pr_statements;
			H2_PR_RunError("caserange fucked!");
		}
		if ((switch_float >= a->_float) && (switch_float <= b->_float))
		{
			jump_ofs = st->c;
			if (h2_is_progs_v6) jump_ofs = (signed short)jump_ofs;
			st += jump_ofs - 1;	/* -1 to offset the st++ */
		}
		break;
	case OP_CASE:
		switch (case_type)
		{
		case SWITCH_F:
			if (switch_float == a->_float)
			{
				jump_ofs = st->b;
				if (h2_is_progs_v6) jump_ofs = (signed short)jump_ofs;
				st += jump_ofs - 1;	/* -1 to offset the st++ */
			}
			break;
		case SWITCH_V:
		case SWITCH_S:
		case SWITCH_E:
		case SWITCH_FNC:
			h2_pr_xstatement = st - h2_pr_statements;
			H2_PR_RunError("OP_CASE for %s not done yet!",
					h2_pr_opnames[case_type + OP_SWITCH_F - SWITCH_F]);
			break;
		default:
			h2_pr_xstatement = st - h2_pr_statements;
			H2_PR_RunError("fucked case!");
		}
		break;

	default:
		h2_pr_xstatement = st - h2_pr_statements;
		H2_PR_RunError("Bad opcode %i", st->op);
	}
	continue;
bad_pointer:
	h2_pr_xstatement = st - h2_pr_statements;
	H2_PR_RunError("bad pointer");
    }	/* end of while(1) loop */
}
#undef OPA
#undef OPB
#undef OPC

/* EnterFunction */

static int EnterFunction (h2_dfunction_t *f)
{
	int	i, j, c, o;

	h2_pr_stack[h2_pr_depth].s = h2_pr_xstatement;
	h2_pr_stack[h2_pr_depth].f = h2_pr_xfunction;
	h2_pr_depth++;
	if (h2_pr_depth >= H2_MAX_STACK_DEPTH)
	{
		H2_PR_RunError("stack overflow");
	}

	/* save off any locals that the new function steps on */
	c = f->locals;
	if (h2_localstack_used + c > H2_LOCALSTACK_SIZE)
	{
		H2_PR_RunError ("%s: locals stack overflow", __func__);
	}

	for (i = 0; i < c ; i++)
	{
		h2_localstack[h2_localstack_used + i] = ((int *)h2_pr_globals)[f->parm_start + i];
	}
	h2_localstack_used += c;

	/* copy parameters */
	o = f->parm_start;
	for (i = 0; i < f->numparms; i++)
	{
		for (j = 0; j < f->parm_size[i]; j++)
		{
			((int *)h2_pr_globals)[o] = ((int *)h2_pr_globals)[H2_OFS_PARM0 + i*3 + j];
			o++;
		}
	}

	h2_pr_xfunction = f;
	return f->first_statement - 1;	/* offset the s++ */
}

/* LeaveFunction */

static int LeaveFunction (void)
{
	int	i, c;

	if (h2_pr_depth <= 0)
	{
		Host_Error("prog stack underflow");
	}

	/* Restore locals from the stack */
	c = h2_pr_xfunction->locals;
	h2_localstack_used -= c;
	if (h2_localstack_used < 0)
	{
		H2_PR_RunError("%s: locals stack underflow", __func__);
	}

	for (i = 0; i < c; i++)
	{
		((int *)h2_pr_globals)[h2_pr_xfunction->parm_start + i] = h2_localstack[h2_localstack_used + i];
	}

	/* up stack */
	h2_pr_depth--;
	h2_pr_xfunction = h2_pr_stack[h2_pr_depth].f;
	return h2_pr_stack[h2_pr_depth].s;
}

/* PR_RunError */

void H2_PR_RunError (const char *error, ...)
{
	va_list	argptr;
	char	string[1024];

	va_start (argptr, error);
	vsnprintf (string, sizeof(string), error, argptr);
	va_end (argptr);

	PrintStatement(h2_pr_statements + h2_pr_xstatement);
	PrintCallHistory();

	Con_Printf("%s\n", string);

	h2_pr_depth = 0;	/* dump the stack so host_error can shutdown functions */

	Host_Error("Program error");
}

/* PrintCallHistory */

static void PrintCallHistory (void)
{
	int		i;
	h2_dfunction_t	*f;

	if (h2_pr_depth == 0)
	{
		Con_Printf("<NO STACK>\n");
		return;
	}

	h2_pr_stack[h2_pr_depth].f = h2_pr_xfunction;
	for (i = h2_pr_depth; i >= 0; i--)
	{
		f = h2_pr_stack[i].f;
		if (!f)
		{
			Con_Printf("<NO FUNCTION>\n");
		}
		else
		{
			Con_Printf("%12s : %s\n", H2_PR_GetString(f->s_file), H2_PR_GetString(f->s_name));
		}
	}
}

/* PrintStatement */

static void PrintStatement (h2_dstatement_t *s)
{
	int	i;

	if ((unsigned int)s->op < H2_COUNT(h2_pr_opnames))
	{
		Con_Printf("%s ", h2_pr_opnames[s->op]);
		i = strlen(h2_pr_opnames[s->op]);
		for ( ; i < 10; i++)
		{
			Con_Printf(" ");
		}
	}

	if (s->op == H2_OP_IF || s->op == H2_OP_IFNOT)
	{
		Con_Printf("%sbranch %i", H2_PR_GlobalString(s->a), s->b);
	}
	else if (s->op == H2_OP_GOTO)
	{
		Con_Printf("branch %i", s->a);
	}
	else if ((unsigned int)(s->op-H2_OP_STORE_F) < 6)
	{
		Con_Printf("%s", H2_PR_GlobalString(s->a));
		Con_Printf("%s", H2_PR_GlobalStringNoContents(s->b));
	}
	else
	{
		if (s->a)
		{
			Con_Printf("%s", H2_PR_GlobalString(s->a));
		}
		if (s->b)
		{
			Con_Printf("%s", H2_PR_GlobalString(s->b));
		}
		if (s->c)
		{
			Con_Printf("%s", H2_PR_GlobalStringNoContents(s->c));
		}
	}
	Con_Printf("\n");
}


#define SV_MAXCLIENTS	h2_svs.maxclients
#define SV_ACTIVE	h2_sv.active
#define SV_CURSKILL	h2_current_skill

h2_dprograms_t		*h2_progs;
h2_dfunction_t		*h2_pr_functions;

static	char		pr_null_string[] = "";
static	char		*h2_pr_strings;
static	int		pr_stringssize;
static	const char	**pr_knownstrings;
static	int		pr_maxknownstrings;
static	int		pr_numknownstrings;
static	h2_ddef_t		*h2_pr_fielddefs;
static	h2_ddef_t		*h2_pr_globaldefs;

h2_dstatement_t	*h2_pr_statements;
float		*h2_pr_globals;
sv_globals_t	h2_sv_globals;
int		h2_pr_edict_size;		/* in bytes */

qboolean	h2_is_progs_v6;

qboolean	h2_ignore_precache = false;

unsigned short	h2_pr_crc;

static int	h2_type_size[8] = {
	1,	/* ev_void */
	1,	/* ev_string */
	1,	/* ev_float */
	3,	/* ev_vector */
	1,	/* ev_entity */
	1,	/* ev_field */
	1,	/* ev_function */
	1	/* ev_pointer */
};

typedef struct sv_def_s
{
	h2_etype_t		type;
	int		offset;
	void		*field;
} sv_def_t;

#define OFS_V103(m)	(int)offsetof(globalvars_v103_t,m)/4
#define OFS_V111(m)	(int)offsetof(globalvars_v111_t,m)/4
#define OFS_V112(m)	(int)offsetof(globalvars_v112_t,m)/4

static sv_def_t globals_v103[] = {
	{H2_ev_entity,	OFS_V103(self),			&h2_sv_globals.self},
	{H2_ev_entity,	OFS_V103(other),		&h2_sv_globals.other},
	{H2_ev_entity,	OFS_V103(world),		&h2_sv_globals.world},
	{H2_ev_float,	OFS_V103(time),			&h2_sv_globals.time},
	{H2_ev_float,	OFS_V103(frametime),		&h2_sv_globals.frametime},
	{H2_ev_float,	OFS_V103(force_retouch),	&h2_sv_globals.force_retouch},
	{H2_ev_string,	OFS_V103(mapname),		&h2_sv_globals.mapname},
	{H2_ev_string,	OFS_V103(startspot),		&h2_sv_globals.startspot},
	{H2_ev_float,	OFS_V103(deathmatch),		&h2_sv_globals.deathmatch},
	{H2_ev_float,	OFS_V103(coop),			&h2_sv_globals.coop},
	{H2_ev_float,	OFS_V103(teamplay),		&h2_sv_globals.teamplay},
	{H2_ev_float,	OFS_V103(serverflags),		&h2_sv_globals.serverflags},
	{H2_ev_float,	OFS_V103(total_secrets),	&h2_sv_globals.total_secrets},
	{H2_ev_float,	OFS_V103(total_monsters),	&h2_sv_globals.total_monsters},
	{H2_ev_float,	OFS_V103(found_secrets),	&h2_sv_globals.found_secrets},
	{H2_ev_float,	OFS_V103(killed_monsters),	&h2_sv_globals.killed_monsters},
	{H2_ev_float,	OFS_V103(chunk_cnt),		&h2_sv_globals.chunk_cnt},
	{H2_ev_float,	OFS_V103(done_precache),	&h2_sv_globals.done_precache},
	{H2_ev_float,	OFS_V103(parm1),		&h2_sv_globals.parm},
	{H2_ev_vector,	OFS_V103(v_forward),		&h2_sv_globals.v_forward},
	{H2_ev_vector,	OFS_V103(v_up),			&h2_sv_globals.v_up},
	{H2_ev_vector,	OFS_V103(v_right),		&h2_sv_globals.v_right},
	{H2_ev_float,	OFS_V103(trace_allsolid),	&h2_sv_globals.trace_allsolid},
	{H2_ev_float,	OFS_V103(trace_startsolid),	&h2_sv_globals.trace_startsolid},
	{H2_ev_float,	OFS_V103(trace_fraction),	&h2_sv_globals.trace_fraction},
	{H2_ev_vector,	OFS_V103(trace_endpos),		&h2_sv_globals.trace_endpos},
	{H2_ev_vector,	OFS_V103(trace_plane_normal),	&h2_sv_globals.trace_plane_normal},
	{H2_ev_float,	OFS_V103(trace_plane_dist),	&h2_sv_globals.trace_plane_dist},
	{H2_ev_entity,	OFS_V103(trace_ent),		&h2_sv_globals.trace_ent},
	{H2_ev_float,	OFS_V103(trace_inopen),		&h2_sv_globals.trace_inopen},
	{H2_ev_float,	OFS_V103(trace_inwater),	&h2_sv_globals.trace_inwater},
	{H2_ev_entity,	OFS_V103(msg_entity),		&h2_sv_globals.msg_entity},
	{H2_ev_float,	OFS_V103(cycle_wrapped),	&h2_sv_globals.cycle_wrapped},
	{H2_ev_float,	OFS_V103(crouch_cnt),		&h2_sv_globals.crouch_cnt},
	{H2_ev_float,	OFS_V103(modelindex_assassin),	&h2_sv_globals.modelindex_assassin},
	{H2_ev_float,	OFS_V103(modelindex_crusader),	&h2_sv_globals.modelindex_crusader},
	{H2_ev_float,	OFS_V103(modelindex_paladin),	&h2_sv_globals.modelindex_paladin},
	{H2_ev_float,	OFS_V103(modelindex_necromancer),&h2_sv_globals.modelindex_necromancer},
	{H2_ev_float,	OFS_V103(modelindex_sheep),	&h2_sv_globals.modelindex_sheep},
	{H2_ev_float,	OFS_V103(num_players),		&h2_sv_globals.num_players},
	{H2_ev_float,	OFS_V103(exp_mult),		&h2_sv_globals.exp_mult},

	{H2_ev_function,	OFS_V103(main),			&h2_sv_globals.main},
	{H2_ev_function,	OFS_V103(StartFrame),		&h2_sv_globals.StartFrame},
	{H2_ev_function,	OFS_V103(PlayerPreThink),	&h2_sv_globals.PlayerPreThink},
	{H2_ev_function,	OFS_V103(PlayerPostThink),	&h2_sv_globals.PlayerPostThink},
	{H2_ev_function,	OFS_V103(ClientKill),		&h2_sv_globals.ClientKill},
	{H2_ev_function,	OFS_V103(ClientConnect),	&h2_sv_globals.ClientConnect},
	{H2_ev_function,	OFS_V103(PutClientInServer),	&h2_sv_globals.PutClientInServer},
	{H2_ev_function,	OFS_V103(ClientReEnter),	&h2_sv_globals.ClientReEnter},
	{H2_ev_function,	OFS_V103(ClientDisconnect),	&h2_sv_globals.ClientDisconnect},
	{H2_ev_function,	OFS_V103(ClassChangeWeapon),	&h2_sv_globals.ClassChangeWeapon},
	{H2_ev_void,	0,				NULL }
};

static sv_def_t globals_v111[] = {
	{H2_ev_entity,	OFS_V111(self),			&h2_sv_globals.self},
	{H2_ev_entity,	OFS_V111(other),		&h2_sv_globals.other},
	{H2_ev_entity,	OFS_V111(world),		&h2_sv_globals.world},
	{H2_ev_float,	OFS_V111(time),			&h2_sv_globals.time},
	{H2_ev_float,	OFS_V111(frametime),		&h2_sv_globals.frametime},
	{H2_ev_float,	OFS_V111(force_retouch),	&h2_sv_globals.force_retouch},
	{H2_ev_string,	OFS_V111(mapname),		&h2_sv_globals.mapname},
	{H2_ev_string,	OFS_V111(startspot),		&h2_sv_globals.startspot},
	{H2_ev_float,	OFS_V111(deathmatch),		&h2_sv_globals.deathmatch},
	{H2_ev_float,	OFS_V111(randomclass),		&h2_sv_globals.randomclass},
	{H2_ev_float,	OFS_V111(coop),			&h2_sv_globals.coop},
	{H2_ev_float,	OFS_V111(teamplay),		&h2_sv_globals.teamplay},
	{H2_ev_float,	OFS_V111(serverflags),		&h2_sv_globals.serverflags},
	{H2_ev_float,	OFS_V111(total_secrets),	&h2_sv_globals.total_secrets},
	{H2_ev_float,	OFS_V111(total_monsters),	&h2_sv_globals.total_monsters},
	{H2_ev_float,	OFS_V111(found_secrets),	&h2_sv_globals.found_secrets},
	{H2_ev_float,	OFS_V111(killed_monsters),	&h2_sv_globals.killed_monsters},
	{H2_ev_float,	OFS_V111(chunk_cnt),		&h2_sv_globals.chunk_cnt},
	{H2_ev_float,	OFS_V111(done_precache),	&h2_sv_globals.done_precache},
	{H2_ev_float,	OFS_V111(parm1),		&h2_sv_globals.parm},
	{H2_ev_vector,	OFS_V111(v_forward),		&h2_sv_globals.v_forward},
	{H2_ev_vector,	OFS_V111(v_up),			&h2_sv_globals.v_up},
	{H2_ev_vector,	OFS_V111(v_right),		&h2_sv_globals.v_right},
	{H2_ev_float,	OFS_V111(trace_allsolid),	&h2_sv_globals.trace_allsolid},
	{H2_ev_float,	OFS_V111(trace_startsolid),	&h2_sv_globals.trace_startsolid},
	{H2_ev_float,	OFS_V111(trace_fraction),	&h2_sv_globals.trace_fraction},
	{H2_ev_vector,	OFS_V111(trace_endpos),		&h2_sv_globals.trace_endpos},
	{H2_ev_vector,	OFS_V111(trace_plane_normal),	&h2_sv_globals.trace_plane_normal},
	{H2_ev_float,	OFS_V111(trace_plane_dist),	&h2_sv_globals.trace_plane_dist},
	{H2_ev_entity,	OFS_V111(trace_ent),		&h2_sv_globals.trace_ent},
	{H2_ev_float,	OFS_V111(trace_inopen),		&h2_sv_globals.trace_inopen},
	{H2_ev_float,	OFS_V111(trace_inwater),	&h2_sv_globals.trace_inwater},
	{H2_ev_entity,	OFS_V111(msg_entity),		&h2_sv_globals.msg_entity},
	{H2_ev_float,	OFS_V111(cycle_wrapped),	&h2_sv_globals.cycle_wrapped},
	{H2_ev_float,	OFS_V111(crouch_cnt),		&h2_sv_globals.crouch_cnt},
	{H2_ev_float,	OFS_V111(modelindex_assassin),	&h2_sv_globals.modelindex_assassin},
	{H2_ev_float,	OFS_V111(modelindex_crusader),	&h2_sv_globals.modelindex_crusader},
	{H2_ev_float,	OFS_V111(modelindex_paladin),	&h2_sv_globals.modelindex_paladin},
	{H2_ev_float,	OFS_V111(modelindex_necromancer),&h2_sv_globals.modelindex_necromancer},
	{H2_ev_float,	OFS_V111(modelindex_sheep),	&h2_sv_globals.modelindex_sheep},
	{H2_ev_float,	OFS_V111(num_players),		&h2_sv_globals.num_players},
	{H2_ev_float,	OFS_V111(exp_mult),		&h2_sv_globals.exp_mult},

	{H2_ev_function,	OFS_V111(main),			&h2_sv_globals.main},
	{H2_ev_function,	OFS_V111(StartFrame),		&h2_sv_globals.StartFrame},
	{H2_ev_function,	OFS_V111(PlayerPreThink),	&h2_sv_globals.PlayerPreThink},
	{H2_ev_function,	OFS_V111(PlayerPostThink),	&h2_sv_globals.PlayerPostThink},
	{H2_ev_function,	OFS_V111(ClientKill),		&h2_sv_globals.ClientKill},
	{H2_ev_function,	OFS_V111(ClientConnect),	&h2_sv_globals.ClientConnect},
	{H2_ev_function,	OFS_V111(PutClientInServer),	&h2_sv_globals.PutClientInServer},
	{H2_ev_function,	OFS_V111(ClientReEnter),	&h2_sv_globals.ClientReEnter},
	{H2_ev_function,	OFS_V111(ClientDisconnect),	&h2_sv_globals.ClientDisconnect},
	{H2_ev_function,	OFS_V111(ClassChangeWeapon),	&h2_sv_globals.ClassChangeWeapon},
	{H2_ev_void,	0,				NULL }
};

static sv_def_t globals_v112[] = {
	{H2_ev_entity,	OFS_V112(self),			&h2_sv_globals.self},
	{H2_ev_entity,	OFS_V112(other),		&h2_sv_globals.other},
	{H2_ev_entity,	OFS_V112(world),		&h2_sv_globals.world},
	{H2_ev_float,	OFS_V112(time),			&h2_sv_globals.time},
	{H2_ev_float,	OFS_V112(frametime),		&h2_sv_globals.frametime},
	{H2_ev_float,	OFS_V112(force_retouch),	&h2_sv_globals.force_retouch},
	{H2_ev_string,	OFS_V112(mapname),		&h2_sv_globals.mapname},
	{H2_ev_string,	OFS_V112(startspot),		&h2_sv_globals.startspot},
	{H2_ev_float,	OFS_V112(deathmatch),		&h2_sv_globals.deathmatch},
	{H2_ev_float,	OFS_V112(randomclass),		&h2_sv_globals.randomclass},
	{H2_ev_float,	OFS_V112(coop),			&h2_sv_globals.coop},
	{H2_ev_float,	OFS_V112(teamplay),		&h2_sv_globals.teamplay},
	{H2_ev_float,	OFS_V112(cl_playerclass),	&h2_sv_globals.cl_playerclass},
	{H2_ev_float,	OFS_V112(serverflags),		&h2_sv_globals.serverflags},
	{H2_ev_float,	OFS_V112(total_secrets),	&h2_sv_globals.total_secrets},
	{H2_ev_float,	OFS_V112(total_monsters),	&h2_sv_globals.total_monsters},
	{H2_ev_float,	OFS_V112(found_secrets),	&h2_sv_globals.found_secrets},
	{H2_ev_float,	OFS_V112(killed_monsters),	&h2_sv_globals.killed_monsters},
	{H2_ev_float,	OFS_V112(chunk_cnt),		&h2_sv_globals.chunk_cnt},
	{H2_ev_float,	OFS_V112(done_precache),	&h2_sv_globals.done_precache},
	{H2_ev_float,	OFS_V112(parm1),		&h2_sv_globals.parm},
	{H2_ev_vector,	OFS_V112(v_forward),		&h2_sv_globals.v_forward},
	{H2_ev_vector,	OFS_V112(v_up),			&h2_sv_globals.v_up},
	{H2_ev_vector,	OFS_V112(v_right),		&h2_sv_globals.v_right},
	{H2_ev_float,	OFS_V112(trace_allsolid),	&h2_sv_globals.trace_allsolid},
	{H2_ev_float,	OFS_V112(trace_startsolid),	&h2_sv_globals.trace_startsolid},
	{H2_ev_float,	OFS_V112(trace_fraction),	&h2_sv_globals.trace_fraction},
	{H2_ev_vector,	OFS_V112(trace_endpos),		&h2_sv_globals.trace_endpos},
	{H2_ev_vector,	OFS_V112(trace_plane_normal),	&h2_sv_globals.trace_plane_normal},
	{H2_ev_float,	OFS_V112(trace_plane_dist),	&h2_sv_globals.trace_plane_dist},
	{H2_ev_entity,	OFS_V112(trace_ent),		&h2_sv_globals.trace_ent},
	{H2_ev_float,	OFS_V112(trace_inopen),		&h2_sv_globals.trace_inopen},
	{H2_ev_float,	OFS_V112(trace_inwater),	&h2_sv_globals.trace_inwater},
	{H2_ev_entity,	OFS_V112(msg_entity),		&h2_sv_globals.msg_entity},
	{H2_ev_float,	OFS_V112(cycle_wrapped),	&h2_sv_globals.cycle_wrapped},
	{H2_ev_float,	OFS_V112(crouch_cnt),		&h2_sv_globals.crouch_cnt},
	{H2_ev_float,	OFS_V112(modelindex_sheep),	&h2_sv_globals.modelindex_sheep},
	{H2_ev_float,	OFS_V112(num_players),		&h2_sv_globals.num_players},
	{H2_ev_float,	OFS_V112(exp_mult),		&h2_sv_globals.exp_mult},

	{H2_ev_function,	OFS_V112(main),			&h2_sv_globals.main},
	{H2_ev_function,	OFS_V112(StartFrame),		&h2_sv_globals.StartFrame},
	{H2_ev_function,	OFS_V112(PlayerPreThink),	&h2_sv_globals.PlayerPreThink},
	{H2_ev_function,	OFS_V112(PlayerPostThink),	&h2_sv_globals.PlayerPostThink},
	{H2_ev_function,	OFS_V112(ClientKill),		&h2_sv_globals.ClientKill},
	{H2_ev_function,	OFS_V112(ClientConnect),	&h2_sv_globals.ClientConnect},
	{H2_ev_function,	OFS_V112(PutClientInServer),	&h2_sv_globals.PutClientInServer},
	{H2_ev_function,	OFS_V112(ClientReEnter),	&h2_sv_globals.ClientReEnter},
	{H2_ev_function,	OFS_V112(ClientDisconnect),	&h2_sv_globals.ClientDisconnect},
	{H2_ev_function,	OFS_V112(ClassChangeWeapon),	&h2_sv_globals.ClassChangeWeapon},
	{H2_ev_void,	0,				NULL }
};

static h2_ddef_t	*H2_ED_FieldAtOfs (int ofs);
static qboolean	H2_ED_ParseEpair (void *base, h2_ddef_t *key, const char *s);

static char field_name[256], h2_class_name[256];
static qboolean RemoveBadReferences;

#define	H2_MAX_FIELD_LEN	64
#define	H2_GEFV_CACHESIZE	2

typedef struct {
	h2_ddef_t	*pcache;
	char	field[H2_MAX_FIELD_LEN];
} h2_gefv_cache;

static h2_gefv_cache	h2_gefvCache[H2_GEFV_CACHESIZE] =
{
		{ NULL,	"" },
		{ NULL,	"" }
};

cvar_t	h2_max_temp_edicts = { "max_temp_edicts", "30" };

/* these actually are not used in hexen2, but mods may use them. */
cvar_t	h2_nomonsters = { "nomonsters", "0" };
cvar_t	h2_gamecfg = { "gamecfg", "0" };
cvar_t	h2_savedgamecfg = { "savedgamecfg", "0" };
cvar_t	h2_saved1 = { "saved1", "0" };
cvar_t	h2_saved2 = { "saved2", "0" };
cvar_t	h2_saved3 = { "saved3", "0" };
cvar_t	h2_saved4 = { "saved4", "0" };
cvar_t	h2_scratch1 = { "scratch1", "0" };
cvar_t	h2_scratch2 = { "scratch2", "0" };
cvar_t	h2_scratch3 = { "scratch3", "0" };
cvar_t	h2_scratch4 = { "scratch4", "0" };

/*
=================
ED_ClearEdict

Sets everything to NULL
=================
*/
void H2_ED_ClearEdict (h2_edict_t *e)
{
	memset (&e->v, 0, h2_progs->entityfields * 4);
	memset (&e->baseline, 0, sizeof(e->baseline));
	e->free = false;
}

/*
=================
ED_Alloc

Either finds a free edict, or allocates a new one.
Try to avoid reusing an entity that was recently freed, because it
can cause the client to think the entity morphed into something else
instead of being removed and recreated, which can cause interpolated
angles and bad trails.
=================
*/
h2_edict_t *H2_ED_Alloc (void)
{
	int			i;
	h2_edict_t		*e;

	for (i = SV_MAXCLIENTS + 1 + (int)h2_max_temp_edicts.value; i < h2_sv.num_edicts; i++)
	{
		e = H2_EDICT_NUM(i);
		/* the first couple seconds of server time can involve a lot of */
		/* freeing and allocating, so relax the replacement policy */
		if (e->free && (e->freetime < 2 || h2_sv.time - e->freetime > 0.5))
		{
			H2_ED_ClearEdict (e);
			return e;
		}
	}

	if (i == H2_MAX_EDICTS)
	{
		
		Host_Error ("%s: no free edicts", __func__);
	}
	h2_sv.num_edicts++;
	e = H2_EDICT_NUM(i);
	H2_ED_ClearEdict (e);

	return e;
}

h2_edict_t *H2_ED_Alloc_Temp (void)
{
	int			i, j;
	h2_edict_t		*e, *Least;

	Least = NULL;
	for (i = SV_MAXCLIENTS + 1, j = 0; j < (int)h2_max_temp_edicts.value; i++, j++)
	{
		e = H2_EDICT_NUM(i);
		/* the first couple seconds of server time can involve a lot of */
		/* freeing and allocating, so relax the replacement policy */
		if (e->free && (e->freetime < 2 || h2_sv.time - e->freetime > 0.5))
		{
			H2_ED_ClearEdict (e);
			e->alloctime = h2_sv.time;

			return e;
		}
		if (Least == NULL || e->alloctime < Least->alloctime)
		{
			Least = e;
		}
	}

	H2_ED_Free(Least);
	H2_ED_ClearEdict (Least);
	Least->alloctime = h2_sv.time;

	return Least;
}

/*
=================
ED_Free

Marks the edict as free
FIXME: walk all entities and NULL out references to this entity
=================
*/
void H2_ED_Free (h2_edict_t *ed)
{
	H2_SV_UnlinkEdict (ed);		/* unlink from world bsp */

	ed->free = true;
	ed->v.model = 0;
	ed->v.takedamage = 0;
	ed->v.modelindex = 0;
	ed->v.colormap = 0;
	ed->v.skin = 0;
	ed->v.frame = 0;
	VectorClear (ed->v.origin);
	VectorClear (ed->v.angles);
	ed->v.nextthink = -1;
	ed->v.solid = 0;

	ed->freetime = h2_sv.time;
	ed->alloctime = -1;
}

/*
============
ED_GlobalAtOfs
============
*/
static h2_ddef_t *H2_ED_GlobalAtOfs (int ofs)
{
	h2_ddef_t		*def;
	int			i;

	for (i = 0; i < h2_progs->numglobaldefs; i++)
	{
		def = &h2_pr_globaldefs[i];
		if (def->ofs == ofs)
			return def;
	}
	return NULL;
}

/*
============
ED_FieldAtOfs
============
*/
static h2_ddef_t *H2_ED_FieldAtOfs (int ofs)
{
	h2_ddef_t		*def;
	int			i;

	for (i = 0; i < h2_progs->numfielddefs; i++)
	{
		def = &h2_pr_fielddefs[i];
		if (def->ofs == ofs)
			return def;
	}
	return NULL;
}

/*
============
ED_FindField
============
*/
static h2_ddef_t *H2_ED_FindField (const char *name)
{
	h2_ddef_t		*def;
	int			i;

	for (i = 0; i < h2_progs->numfielddefs; i++)
	{
		def = &h2_pr_fielddefs[i];
		if ( !strcmp(H2_PR_GetString(def->s_name), name) )
			return def;
	}
	return NULL;
}

/*
============
ED_FindGlobal
============
*/
static h2_ddef_t *H2_ED_FindGlobal (const char *name)
{
	h2_ddef_t		*def;
	int			i;

	for (i = 0; i < h2_progs->numglobaldefs; i++)
	{
		def = &h2_pr_globaldefs[i];
		if ( !strcmp(H2_PR_GetString(def->s_name), name) )
			return def;
	}
	return NULL;
}

/*
============
ED_FindFunction
============
*/
static h2_dfunction_t *H2_ED_FindFunction (const char *fn_name)
{
	h2_dfunction_t		*func;
	int				i;

	for (i = 0; i < h2_progs->numfunctions; i++)
	{
		func = &h2_pr_functions[i];
		if ( !strcmp(H2_PR_GetString(func->s_name), fn_name) )
			return func;
	}
	return NULL;
}

h2_dfunction_t *H2_ED_FindFunctioni (const char *fn_name)
{
	h2_dfunction_t		*func;
	int				i;

	for (i = 0; i < h2_progs->numfunctions; i++)
	{
		func = &h2_pr_functions[i];
		if ( !strcasecmp(H2_PR_GetString(func->s_name), fn_name) )
			return func;
	}
	return NULL;
}

h2_eval_t *H2_GetEdictFieldValue(h2_edict_t *ed, const char *field)
{
	h2_ddef_t			*def = NULL;
	int				i;
	static int		rep = 0;

	for (i = 0; i < H2_GEFV_CACHESIZE; i++)
	{
		if (!strcmp(field, h2_gefvCache[i].field))
		{
			def = h2_gefvCache[i].pcache;
			goto Done;
		}
	}

	def = H2_ED_FindField (field);

	if (strlen(field) < H2_MAX_FIELD_LEN)
	{
		h2_gefvCache[rep].pcache = def;
		strcpy (h2_gefvCache[rep].field, field);
		rep ^= 1;
	}

Done:
	if (!def)
		return NULL;

	return (h2_eval_t *)((char *)&ed->v + def->ofs*4);
}

/*
============
PR_ValueString
(etype_t type, eval_t *val)

Returns a string describing *data in a type specific manner
=============
*/
static const char *H2_PR_ValueString (int type, h2_eval_t *val)
{
	static char	line[512];
	h2_ddef_t		*def;
	h2_dfunction_t	*f;

	type &= ~H2_DEF_SAVEGLOBAL;

	switch (type)
	{
	case H2_ev_string:
		snprintf (line, sizeof(line), "%s", H2_PR_GetString(val->string));
		break;
	case H2_ev_entity:
		snprintf (line, sizeof(line), "entity %i", H2_NUM_FOR_EDICT(H2_PROG_TO_EDICT(val->edict)) );
		break;
	case H2_ev_function:
		f = h2_pr_functions + val->function;
		snprintf (line, sizeof(line), "%s()", H2_PR_GetString(f->s_name));
		break;
	case H2_ev_field:
		def = H2_ED_FieldAtOfs ( val->_int );
		snprintf (line, sizeof(line), ".%s", H2_PR_GetString(def->s_name));
		break;
	case H2_ev_void:
		snprintf (line, sizeof(line), "void");
		break;
	case H2_ev_float:
		snprintf (line, sizeof(line), "%5.1f", val->_float);
		break;
	case H2_ev_vector:
		snprintf (line, sizeof(line), "'%5.1f %5.1f %5.1f'", val->vector[0], val->vector[1], val->vector[2]);
		break;
	case H2_ev_pointer:
		snprintf (line, sizeof(line), "pointer");
		break;
	default:
		snprintf (line, sizeof(line), "bad type %i", type);
		break;
	}

	return line;
}

/*
============
PR_UglyValueString
(etype_t type, eval_t *val)

Returns a string describing *data in a type specific manner
Easier to parse than PR_ValueString
=============
*/
static const char *H2_PR_UglyValueString (int type, h2_eval_t *val)
{
	static char	line[512];
	h2_ddef_t		*def;
	h2_dfunction_t	*f;

	type &= ~H2_DEF_SAVEGLOBAL;

	switch (type)
	{
	case H2_ev_string:
		snprintf (line, sizeof(line), "%s", H2_PR_GetString(val->string));
		break;
	case H2_ev_entity:
		snprintf (line, sizeof(line), "%i", H2_NUM_FOR_EDICT(H2_PROG_TO_EDICT(val->edict)));
		break;
	case H2_ev_function:
		f = h2_pr_functions + val->function;
		snprintf (line, sizeof(line), "%s", H2_PR_GetString(f->s_name));
		break;
	case H2_ev_field:
		def = H2_ED_FieldAtOfs ( val->_int );
		snprintf (line, sizeof(line), "%s", H2_PR_GetString(def->s_name));
		break;
	case H2_ev_void:
		snprintf (line, sizeof(line), "void");
		break;
	case H2_ev_float:
		snprintf (line, sizeof(line), "%f", val->_float);
		break;
	case H2_ev_vector:
		snprintf (line, sizeof(line), "%f %f %f", val->vector[0], val->vector[1], val->vector[2]);
		break;
	default:
		snprintf (line, sizeof(line), "bad type %i", type);
		break;
	}

	return line;
}

/*
============
PR_GlobalString

Returns a string with a description and the contents of a global,
padded to 20 field width
============
*/
const char *H2_PR_GlobalString (int ofs)
{
	static char	line[512];
	static const int lastchari = H2_COUNT(line) - 2;
	const char	*s;
	int		i;
	h2_ddef_t		*def;
	void		*val;

	val = (void *)&h2_pr_globals[ofs];
	def = H2_ED_GlobalAtOfs(ofs);
	if (!def)
		snprintf (line, sizeof(line), "%i(?)", ofs);
	else
	{
		s = H2_PR_ValueString (def->type, (h2_eval_t *)val);
		snprintf (line, sizeof(line), "%i(%s)%s", ofs, H2_PR_GetString(def->s_name), s);
	}

	i = strlen(line);
	for ( ; i < 20; i++)
		strcat (line, " ");

	if (i < lastchari)
		strcat (line, " ");
	else
		line[lastchari] = ' ';

	return line;
}

const char *H2_PR_GlobalStringNoContents (int ofs)
{
	static char	line[512];
	static const int lastchari = H2_COUNT(line) - 2;
	int		i;
	h2_ddef_t		*def;

	def = H2_ED_GlobalAtOfs(ofs);
	if (!def)
		snprintf (line, sizeof(line), "%i(?)", ofs);
	else
		snprintf (line, sizeof(line), "%i(%s)", ofs, H2_PR_GetString(def->s_name));

	i = strlen(line);
	for ( ; i < 20; i++)
		strcat (line, " ");

	if (i < lastchari)
		strcat (line, " ");
	else
		line[lastchari] = ' ';

	return line;
}

/*
=============
ED_Print

For debugging
=============
*/
void H2_ED_Print (h2_edict_t *ed)
{
	h2_ddef_t	*d;
	int		*v;
	int		i, j, l;
	const char	*name;
	int		type;

	if (ed->free)
	{
		Con_Printf ("FREE\n");
		return;
	}

	Con_Printf("\nEDICT %i:\n", H2_NUM_FOR_EDICT(ed));
	for (i = 1; i < h2_progs->numfielddefs; i++)
	{
		d = &h2_pr_fielddefs[i];
		name = H2_PR_GetString(d->s_name);
		l = strlen (name);
		j = l - 1;
		if (j > 0 && name[j-1] == '_' && name[j] >= 'x' && name[j] <= 'z')
			continue;	/* skip _x, _y, _z vars */

		v = (int *)((char *)&ed->v + d->ofs*4);

	/* if the value is still all 0, skip the field */
		type = d->type & ~H2_DEF_SAVEGLOBAL;

		for (j = 0; j < h2_type_size[type]; j++)
		{
			if (v[j])
				break;
		}
		if (j == h2_type_size[type])
			continue;

		Con_Printf ("%s", name);
		while (l++ < 15)
			Con_Printf (" ");

		Con_Printf ("%s\n", H2_PR_ValueString(d->type, (h2_eval_t *)v));
	}
}

/*
=============
ED_Write

For savegames
=============
*/
void H2_ED_Write (h2_file_t *f, h2_edict_t *ed)
{
	h2_ddef_t	*d;
	int		*v;
	int		i, j;
	const char	*name;
	int		type;

	H2_FPrintf (f, "{\n");

	if (ed->free)
	{
		H2_FPrintf (f, "}\n");
		return;
	}

	RemoveBadReferences = true;

	if (ed->v.classname)
		strlcpy (h2_class_name, H2_PR_GetString(ed->v.classname), sizeof(h2_class_name));
	else
		h2_class_name[0] = 0;

	for (i = 1; i < h2_progs->numfielddefs; i++)
	{
		d = &h2_pr_fielddefs[i];
		name = H2_PR_GetString(d->s_name);
		j = strlen(name) - 1;
		if (j > 0 && name[j-1] == '_' && name[j] >= 'x' && name[j] <= 'z')
			continue;	/* skip _x, _y, _z vars */

		v = (int *)((char *)&ed->v + d->ofs*4);

	/* if the value is still all 0, skip the field */
		type = d->type & ~H2_DEF_SAVEGLOBAL;
		for (j = 0; j < h2_type_size[type]; j++)
		{
			if (v[j])
				break;
		}
		if (j == h2_type_size[type])
			continue;

		strlcpy(field_name, name, sizeof(field_name));
		H2_FPrintf (f, "\"%s\" ", name);
		H2_FPrintf (f, "\"%s\"\n", H2_PR_UglyValueString(d->type, (h2_eval_t *)v));
	}

	field_name[0] = 0;
	h2_class_name[0] = 0;

	H2_FPrintf (f, "}\n");

	RemoveBadReferences = false;
}

void H2_ED_PrintNum (int ent)
{
	H2_ED_Print (H2_EDICT_NUM(ent));
}

/*
=============
ED_PrintEdicts

For debugging, prints all the entities in the current server
=============
*/
void H2_ED_PrintEdicts (void)
{
	int		i;

	if (!SV_ACTIVE)
		return;

	Con_Printf ("%i entities\n", h2_sv.num_edicts);
	for (i = 0; i < h2_sv.num_edicts; i++)
		H2_ED_PrintNum (i);
}



/*
==============================================================================

ARCHIVING GLOBALS

FIXME: need to tag constants, doesn't really work
==============================================================================
*/

/*
=============
ED_WriteGlobals
=============
*/
void H2_ED_WriteGlobals (h2_file_t *f)
{
	h2_ddef_t		*def;
	int			i;
	const char		*name;
	int			type;

	H2_FPrintf (f, "{\n");
	for (i = 0; i < h2_progs->numglobaldefs; i++)
	{
		def = &h2_pr_globaldefs[i];
		type = def->type;
		if ( !(def->type & H2_DEF_SAVEGLOBAL) )
			continue;
		type &= ~H2_DEF_SAVEGLOBAL;

		if (type != H2_ev_string && type != H2_ev_float && type != H2_ev_entity)
			continue;

		name = H2_PR_GetString(def->s_name);
		H2_FPrintf (f, "\"%s\" ", name);
		H2_FPrintf (f, "\"%s\"\n", H2_PR_UglyValueString(type, (h2_eval_t *)&h2_pr_globals[def->ofs]));
	}
	H2_FPrintf (f, "}\n");
}

/*
=============
ED_ParseGlobals
=============
*/
void H2_ED_ParseGlobals (const char *data)
{
	char	keyname[64];
	h2_ddef_t	*key;

	while (1)
	{
	/* parse key */
		data = COM_Parse (data);
		if (com_token[0] == '}')
			break;
		if (!data)
			Host_Error ("%s: EOF without closing brace", __func__);

		strlcpy (keyname, com_token, sizeof(keyname));

	/* parse value */
		data = COM_Parse (data);
		if (!data)
			Host_Error ("%s: EOF without closing brace", __func__);

		if (com_token[0] == '}')
			Host_Error ("%s: closing brace without data", __func__);

		key = H2_ED_FindGlobal (keyname);
		if (!key)
		{
			Con_Printf ("'%s' is not a global\n", keyname);
			continue;
		}

		if (!H2_ED_ParseEpair ((void *)h2_pr_globals, key, com_token))
			Host_Error ("%s: parse error", __func__);
	}
}

/*
=============
ED_NewString
=============
*/
static h2_string_t H2_ED_NewString (const char *string)
{
	char	*new_p;
	int		i, l;
	h2_string_t	num;

	l = strlen(string) + 1;
	num = H2_PR_AllocString (l, &new_p);

	for (i = 0; i < l; i++)
	{
		if (string[i] == '\\' && i < l-1)
		{
			i++;
			if (string[i] == 'n')
				*new_p++ = '\n';
			else
				*new_p++ = '\\';
		}
		else
			*new_p++ = string[i];
	}

	return num;
}

/*
=============
ED_ParseEval

Can parse either fields or globals
returns false if error
=============
*/
static qboolean	H2_ED_ParseEpair (void *base, h2_ddef_t *key, const char *s)
{
	int		i;
	char	string[128];
	h2_ddef_t	*def;
	char	*v, *w;
	char	*end;
	void	*d;
	h2_dfunction_t	*func;

	d = (void *)((int *)base + key->ofs);

	switch (key->type & ~H2_DEF_SAVEGLOBAL)
	{
	case H2_ev_string:
		*(h2_string_t *)d = H2_ED_NewString(s);
		break;

	case H2_ev_float:
		*(float *)d = atof (s);
		break;

	case H2_ev_vector:
		strlcpy (string, s, sizeof(string));
		end = (char *)string + strlen(string);
		v = string;
		w = string;

		for (i = 0; i < 3 && (w <= end); i++) /* ericw -- added (w <= end) check */
		{
		/* set v to the next space (or 0 byte), and change that char to a 0 byte */
			while (*v && *v != ' ')
				v++;
			*v = 0;
			((float *)d)[i] = atof (w);
			w = v = v+1;
		}
		/* ericw -- fill remaining elements to 0 in case we hit the end of string */
		/* before reading 3 floats. */
		if (i < 3)
		{
			Con_DPrintf ("Avoided reading garbage for \"%s\" \"%s\"\n",
				     H2_PR_GetString(key->s_name), s);
			for (; i < 3; i++)
				((float *)d)[i] = 0.0f;
		}
		break;

	case H2_ev_entity:
		*(int *)d = H2_EDICT_TO_PROG(H2_EDICT_NUM(atoi (s)));
		break;

	case H2_ev_field:
		def = H2_ED_FindField (s);
		if (!def)
		{
			Con_Printf ("Can't find field %s\n", s);
			return false;
		}
		*(int *)d = H2_G_INT(def->ofs);
		break;

	case H2_ev_function:
		func = H2_ED_FindFunction (s);
		if (!func)
		{
			Con_Printf ("Can't find function %s\n", s);
			return false;
		}
		*(h2_func_t *)d = func - h2_pr_functions;
		break;

	default:
		break;
	}
	return true;
}

/*
====================
ED_ParseEdict

Parses an edict out of the given string, returning the new position
ed should be a properly initialized empty edict.
Used for initial level load and for savegames.
====================
*/
const char *H2_ED_ParseEdict (const char *data, h2_edict_t *ent)
{
	h2_ddef_t		*key;
	char		keyname[256];
	qboolean	anglehack, init;
	int		n;

	init = false;

	/* clear it */
	if (ent != h2_sv.edicts)	/* hack // we rely on this.. */
		memset (&ent->v, 0, h2_progs->entityfields * 4);

	/* go through all the dictionary pairs */
	while (1)
	{
		/* parse key */
		data = COM_Parse (data);
		if (com_token[0] == '}')
			break;
		if (!data)
			Host_Error ("%s: EOF without closing brace", __func__);

		/* anglehack is to allow QuakeEd to write single scalar angles */
		/* and allow them to be turned into vectors. (FIXME...) */
		if (!strcmp(com_token, "angle"))
		{
			strcpy (com_token, "angles");
			anglehack = true;
		}
		else
			anglehack = false;

		/* FIXME: change light to _light to get rid of this hack */
		if (!strcmp(com_token, "light"))
			strcpy (com_token, "light_lev");	/* hack for single light def */

		strlcpy (keyname, com_token, sizeof(keyname));

		/* another hack to fix keynames with trailing spaces */
		n = strlen(keyname);
		while (n && keyname[n-1] == ' ')
		{
			keyname[n-1] = 0;
			n--;
		}

		/* parse value */
		/* HACK: we allow truncation when reading the wad field, */
		/* otherwise maps using lots of wads with absolute paths */
		/* could cause a parse error */
		data = COM_Parse(data);
		if (!data)
			Host_Error ("%s: EOF without closing brace", __func__);

		if (com_token[0] == '}')
			Host_Error ("%s: closing brace without data", __func__);

		init = true;

		/* keynames with a leading underscore are used for utility comments, */
		/* and are immediately discarded by quake */
		if (keyname[0] == '_')
			continue;

		if (strcasecmp(keyname,"MIDI") == 0)
		{
			strlcpy(h2_sv.midi_name, com_token, sizeof(h2_sv.midi_name));
			continue;
		}
		else if (strcasecmp(keyname,"CD") == 0)
		{
			h2_sv.cd_track = (byte)atoi(com_token);
			continue;
		}

		key = H2_ED_FindField (keyname);
		if (!key)
		{
			Con_Printf ("'%s' is not a field\n", keyname);
			continue;
		}

		if (anglehack)
		{
			char	temp[32];
			strcpy (temp, com_token);
			sprintf (com_token, "0 %s 0", temp);
		}

		if (!H2_ED_ParseEpair ((void *)&ent->v, key, com_token))
			Host_Error ("%s: parse error", __func__);
	}

	if (!init)
		ent->free = true;

	return data;
}

/*
================
ED_LoadFromFile

The entities are directly placed in the array, rather than allocated with
ED_Alloc, because otherwise an error loading the map would have entity
number references out of order.

Creates a server's entity / program execution context by
parsing textual entity definitions out of an ent file.

Used for both fresh maps and savegame loads.  A fresh map would also need
to call ED_CallSpawnFunctions () to let the objects initialize themselves.
================
*/
void H2_ED_LoadFromFile (const char *data)
{
	h2_dfunction_t	*func;
	h2_edict_t		*ent = NULL;
	int		inhibit = 0;

	*h2_sv_globals.time = h2_sv.time;

	/* parse ents */
	while (1)
	{
		/* parse the opening brace */
		data = COM_Parse (data);
		if (!data)
			break;

		if (com_token[0] != '{')
			Host_Error ("%s: found %s when expecting {", __func__, com_token);

		if (!ent)
			ent = H2_EDICT_NUM(0);
		else
			ent = H2_ED_Alloc ();
		data = H2_ED_ParseEdict (data, ent);

		/* remove things from different skill levels or deathmatch */
		if ((int)coop.value)
		{
			if (((int)ent->v.spawnflags & SPAWNFLAG_NOT_COOP))
			{
				H2_ED_Free (ent);
				inhibit++;
				continue;
			}
		}
		else
		{ /* Gotta be single player */
			int		skip;

			if (((int)ent->v.spawnflags & SPAWNFLAG_NOT_SINGLE))
			{
				H2_ED_Free (ent);
				inhibit++;
				continue;
			}

			skip = 0;

			switch ((int)h2_cl_playerclass.value)
			{
			case CLASS_PALADIN:
				if ((int)ent->v.spawnflags & SPAWNFLAG_NOT_PALADIN) {
					skip = 1;
				}
				break;

			case CLASS_CLERIC:
				if ((int)ent->v.spawnflags & SPAWNFLAG_NOT_CLERIC) {
					skip = 1;
				}
				break;

			case CLASS_DEMON:
			case CLASS_NECROMANCER:
				if ((int)ent->v.spawnflags & SPAWNFLAG_NOT_NECROMANCER) {
					skip = 1;
				}
				break;

			case CLASS_THEIF:
				if ((int)ent->v.spawnflags & SPAWNFLAG_NOT_THEIF) {
					skip = 1;
				}
				break;
			}

			if (skip)
			{
				H2_ED_Free (ent);
				inhibit++;
				continue;
			}
		}

		if ((SV_CURSKILL == 0 && ((int)ent->v.spawnflags & H2_SPAWNFLAG_NOT_EASY)) ||
		    (SV_CURSKILL == 1 && ((int)ent->v.spawnflags & H2_SPAWNFLAG_NOT_MEDIUM)) ||
		    (SV_CURSKILL >= 2 && ((int)ent->v.spawnflags & H2_SPAWNFLAG_NOT_HARD)) ) {
			H2_ED_Free (ent);
			inhibit++;
			continue;
		}

/* immediately call spawn function */

		if (!ent->v.classname)
		{
			Con_Printf ("No classname for:\n");
			H2_ED_Print (ent);
			H2_ED_Free (ent);
			continue;
		}

	/* look for the spawn function */
		func = H2_ED_FindFunction ( H2_PR_GetString(ent->v.classname) );

		if (!func)
		{
			Con_Printf ("No spawn function for:\n");
			H2_ED_Print (ent);
			H2_ED_Free (ent);
			continue;
		}

		*h2_sv_globals.self = H2_EDICT_TO_PROG(ent);
		H2_PR_ExecuteProgram (func - h2_pr_functions);
	}

	Con_DPrintf ("%i entities inhibited\n", inhibit);
}

/*
===============
PR_GetProgFilename

return the correct progs filename based on map name
by parsing maplist.txt
===============
*/
static const char def_progname[] = "progs.dat";
static const char *PR_GetProgFilename (void)
{
	/* original format:
	 * line #1 : <number of lines excluding this one>
	 * line #2+: <map name><one space><prog filename> */
	static char	name[MAX_QPATH];
	const char	*list;

	if (H2_Portals())	/* (it has one for all) */
		return def_progname;
	list = (const char *)COM_LoadHunkFile("maplist.txt");
	if (list)
		list = COM_Parse(list);
	while (list && (list = COM_Parse(list)) != NULL)
	{
		const qboolean	found = !strcasecmp(com_token, h2_sv.name);
		list = COM_Parse(list);
		if (!list)
			break;
		if (found && COM_FileExists(com_token))
		{
			strlcpy(name, com_token, sizeof(name));
			return name;
		}
	}
	return def_progname;
}

static void set_address (sv_def_t *def, void *address)
{
	switch (def->type) {
		case H2_ev_void:
		case ev_bad:
			break;
		case H2_ev_float:
		case H2_ev_vector:
			*(float **)def->field = (float *) address;
			break;
		case H2_ev_string:
		case H2_ev_entity:
		case H2_ev_field:
		case H2_ev_function:
		case H2_ev_pointer:
			*(int **)def->field = (int *) address;
			break;
	}
}

/*
===============
PR_ConvertV6Defs, PR_ConvertV6Stmts -- Pa3PyX

Convert ddef_v6_t and dstatement_v6_t arrays into _v7 format
with byte swapping.  See PR_ExecuteProgram() for more info.
===============
*/
static ddef_v7_t *PR_ConvertV6Defs (ddef_v6_t *v6defs, int numdefs)
{
	int		i;
	ddef_v7_t	*v7defs, *v7ptr;
	ddef_v6_t	*v6ptr;

	v7defs = (ddef_v7_t *) H2_HunkAlloc(sizeof(ddef_v7_t) * numdefs, "prog7defs");
	for (i = 0, v6ptr = v6defs, v7ptr = v7defs; i < numdefs; i++, v6ptr++, v7ptr++)
	{
		v7ptr->type = LittleShort(v6ptr->type);
		v7ptr->ofs = (unsigned short)LittleShort(v6ptr->ofs);
		v7ptr->s_name = LittleLong(v6ptr->s_name);
	}

	return v7defs;
}

static dstatement_v7_t *PR_ConvertV6Stmts (dstatement_v6_t *v6stmts, int numstmts)
{
	int		i;
	dstatement_v7_t	*v7stmts, *v7ptr;
	dstatement_v6_t	*v6ptr;

	v7stmts = (dstatement_v7_t *) H2_HunkAlloc(sizeof(dstatement_v7_t) * numstmts, "prog7stmt");
	for (i = 0, v6ptr = v6stmts, v7ptr = v7stmts; i < numstmts; i++, v6ptr++, v7ptr++)
	{
		v7ptr->op = LittleShort(v6ptr->op);
		v7ptr->a = (unsigned short)LittleShort(v6ptr->a);
		v7ptr->b = (unsigned short)LittleShort(v6ptr->b);
		v7ptr->c = (unsigned short)LittleShort(v6ptr->c);
	}

	return v7stmts;
}

/* A file that says of itself what is not so is no program */
static void PR_CheckLumps (const char *name)
{
	const int	v6 = h2_progs->version == PROG_VERSION_V6;
	const int	*lump = &h2_progs->ofs_statements;
	int		size[6], i;

	size[0] = v6 ? sizeof(dstatement_v6_t) : sizeof(dstatement_v7_t);
	size[1] = size[2] = v6 ? sizeof(ddef_v6_t) : sizeof(ddef_v7_t);
	size[3] = sizeof(h2_dfunction_t);
	size[4] = 1;
	size[5] = 4;
	for (i = 0; i < 6; i++, lump += 2)
	{
		if (lump[0] < 0 || lump[1] <= 0 || lump[0] > com_filesize || (i != 4 && (lump[0] & 3))
			|| lump[1] > (com_filesize - lump[0]) / size[i])
			Host_Error ("%s: lump %d goes past the end of the file", name, i);
	}
	if (h2_progs->entityfields < (int)(sizeof(h2_entvars_t) / 4) || h2_progs->entityfields > 8192)
		Host_Error ("%s: %d fields in an entity", name, h2_progs->entityfields);
	if (((char *)h2_progs)[h2_progs->ofs_strings + h2_progs->numstrings - 1])
		Host_Error ("%s: the last string has no end", name);
}

/* How many globals from its place on a statement's operand is */
static int PR_OperandWords (int op, int which)
{
	static const byte	vectors[][2] = {	/* bits: a 1, b 2, c 4 */
		{ H2_OP_MUL_V, 3 }, { H2_OP_MUL_FV, 6 }, { H2_OP_MUL_VF, 5 },
		{ H2_OP_ADD_V, 7 }, { H2_OP_SUB_V, 7 }, { H2_OP_EQ_V, 3 },
		{ H2_OP_NE_V, 3 }, { H2_OP_LOAD_V, 4 }, { H2_OP_STORE_V, 3 },
		{ H2_OP_STOREP_V, 1 }, { H2_OP_RETURN, 1 }, { H2_OP_DONE, 1 },
		{ H2_OP_NOT_V, 1 }, { OP_MULSTORE_V, 2 }, { OP_MULSTOREP_V, 4 },
		{ OP_ADDSTORE_V, 3 }, { OP_ADDSTOREP_V, 5 }, { OP_SUBSTORE_V, 3 },
		{ OP_SUBSTOREP_V, 5 }, { OP_FETCH_GBL_V, 4 }, { OP_RANDV1, 1 },
		{ OP_RANDV2, 3 }
	};
	int		i;

	if (op >= H2_OP_CALL1 && op <= H2_OP_CALL8)
		return which == 1 || (which == 2 && op >= H2_OP_CALL2) ? 3 : 1;
	for (i = 0; i < (int)(sizeof(vectors) / sizeof(vectors[0])); i++)
		if (vectors[i][0] == op)
			return vectors[i][1] >> which & 1 ? 3 : 1;
	return 1;
}

static void PR_CheckProgram (const char *name)
{
	const int	globals = h2_progs->numglobals;
	const int	statements = h2_progs->numstatements;
	const int	strings = h2_progs->numstrings;
	int		i, k, ofs, words, jump;

	for (i = 0; i < statements; i++)
	{
		const h2_dstatement_t	*st = &h2_pr_statements[i];
		int		v[3];

		v[0] = st->a;
		v[1] = st->b;
		v[2] = st->c;
		jump = -1;
		if (st->op == H2_OP_GOTO)
			jump = 0;
		else if (st->op == H2_OP_IF || st->op == H2_OP_IFNOT || st->op == OP_CASE
			|| (st->op >= OP_SWITCH_F && st->op <= OP_SWITCH_FNC))
			jump = 1;
		else if (st->op == OP_CASERANGE)
			jump = 2;
		for (k = 0; k < 3; k++)
		{
			ofs = v[k];
			if (k == jump)
			{
				if (h2_is_progs_v6)
					ofs = (signed short)ofs;
				if (ofs < -i || ofs >= statements - i)
					Host_Error ("%s: statement %d goes nowhere", name, i);
			}
			else if (jump < 0 || k < jump)
			{
				words = PR_OperandWords(st->op, k);
				if (ofs < 0 || ofs > globals - words)
					Host_Error ("%s: statement %d has no such global", name, i);
			}
		}
		if (st->op >= OP_FETCH_GBL_F && st->op <= OP_FETCH_GBL_FNC && st->a < 1)
			Host_Error ("%s: statement %d has no array", name, i);
	}
	/* (what runs on past the last one is stopped there) */
	if (h2_pr_statements[statements - 1].op != H2_OP_DONE
		&& h2_pr_statements[statements - 1].op != H2_OP_RETURN)
		h2_pr_statements[statements - 1].op = 0xffff;
	for (i = 0; i < h2_progs->numfunctions; i++)
	{
		const h2_dfunction_t	*f = &h2_pr_functions[i];

		words = 0;
		for (k = 0; k < H2_MAX_PARMS; k++)
			if (k < f->numparms)
				words += f->parm_size[k];
		if (f->first_statement >= statements || f->numparms > H2_MAX_PARMS
			|| f->parm_start < 0 || f->locals < 0 || f->parm_start > globals
			|| f->locals > globals - f->parm_start || words > globals - f->parm_start
			|| f->s_name < 0 || f->s_name >= strings || f->s_file < 0 || f->s_file >= strings)
			Host_Error ("%s: function %d is damaged", name, i);
	}
	for (i = 0; i < h2_progs->numglobaldefs + h2_progs->numfielddefs; i++)
	{
		const int	field = i >= h2_progs->numglobaldefs;
		const h2_ddef_t	*d = field ? &h2_pr_fielddefs[i - h2_progs->numglobaldefs] : &h2_pr_globaldefs[i];
		const int	type = d->type & ~H2_DEF_SAVEGLOBAL;

		if (type > 7 || d->s_name < 0 || d->s_name >= strings
			|| (int)d->ofs < 0 || (int)d->ofs > (field ? h2_progs->entityfields : globals) - h2_type_size[type])
			Host_Error ("%s: definition %d is damaged", name, i);
	}
	if (globals < (int)(sizeof(globalvars_v103_t) / 4))
		Host_Error ("%s: the globals of the game are not there", name);
}

/*
===============
PR_LoadProgs
===============
*/
void H2_PR_LoadProgs (void)
{
	int			i;
	const char	*progname;
	const char	*progvstr;
	sv_def_t	*def;

	/* flush the non-C variable lookup cache */
	for (i = 0; i < H2_GEFV_CACHESIZE; i++)
		h2_gefvCache[i].field[0] = 0;

	progname = PR_GetProgFilename();
	h2_progs = (h2_dprograms_t *)COM_LoadHunkFile(progname);
	if (!h2_progs)
		Host_Error ("%s: couldn't load %s", __func__, progname);
	Con_DPrintf ("Programs occupy %ldK.\n", com_filesize / 1024);

	h2_pr_crc = CRC_Block ((byte *)h2_progs, com_filesize);

	/* byte swap the header */
	for (i = 0; i < (int) sizeof(*h2_progs) / 4; i++)
		((int *)h2_progs)[i] = LittleLong ( ((int *)h2_progs)[i] );

	switch (h2_progs->version) {
	case PROG_VERSION_V6:
		h2_is_progs_v6 = true;
		break;
	case PROG_VERSION_V7:
		h2_is_progs_v6 = false;
		break;
	default:
		Host_Error ("%s is of unsupported version (%d, should be %d or %d)",
			    progname, h2_progs->version, PROG_VERSION_V6, PROG_VERSION_V7);
		return; /* silence compiler */
	}

	switch (h2_progs->crc) {
	case PROGS_V103_CRC:
		def = globals_v103;
		progvstr = "H2/v1.03";
		break;
	case PROGS_V111_CRC:
		def = globals_v111;
		progvstr = "H2/v1.11";
		break;
	case PROGS_V112_CRC:
		def = globals_v112;
		progvstr = "H2MP/v1.12";
		break;
	default:
		Host_Error ("Unexpected crc ( %d ) for %s", h2_progs->crc, progname);
		return; /* silence compiler */
	}

	PR_CheckLumps (progname);
	h2_pr_functions = (h2_dfunction_t *)((byte *)h2_progs + h2_progs->ofs_functions);
	h2_pr_strings = (char *)h2_progs + h2_progs->ofs_strings;
	if (h2_progs->ofs_strings + h2_progs->numstrings >= com_filesize)
		Host_Error ("%s: strings go past end of file\n", progname);

	/* initialize the strings */
	pr_numknownstrings = 0;
	pr_maxknownstrings = 0;
	pr_stringssize = h2_progs->numstrings;
	if (pr_knownstrings)
		Z_Free ((void *)pr_knownstrings);
	pr_knownstrings = NULL;
	H2_PR_SetEngineString(pr_null_string);

	if (h2_progs->version == PROG_VERSION_V6)
	{
		h2_pr_globaldefs = PR_ConvertV6Defs ((ddef_v6_t *)((byte *)h2_progs + h2_progs->ofs_globaldefs), h2_progs->numglobaldefs);
		h2_pr_fielddefs  = PR_ConvertV6Defs ((ddef_v6_t *)((byte *)h2_progs + h2_progs->ofs_fielddefs),  h2_progs->numfielddefs);
		h2_pr_statements = PR_ConvertV6Stmts((dstatement_v6_t *)((byte *)h2_progs + h2_progs->ofs_statements), h2_progs->numstatements);
	}
	else
	{
		h2_pr_globaldefs = (h2_ddef_t *)((byte *)h2_progs + h2_progs->ofs_globaldefs);
		h2_pr_fielddefs = (h2_ddef_t *)((byte *)h2_progs + h2_progs->ofs_fielddefs);
		h2_pr_statements = (h2_dstatement_t *)((byte *)h2_progs + h2_progs->ofs_statements);
	}

	Con_DPrintf ("Loaded %s, v%d, %d crc, %s structures\n",
			progname, h2_progs->version, h2_progs->crc, progvstr);

	memset (&h2_sv_globals, 0, sizeof(h2_sv_globals));
	h2_pr_globals = (float *)((byte *)h2_progs + h2_progs->ofs_globals);
	for (; def->field; def++)
		set_address (def, &H2_G_FLOAT(def->offset));

	/* byte swap the lumps */
	for (i = 0; i < h2_progs->numfunctions; i++)
	{
		h2_pr_functions[i].first_statement = LittleLong (h2_pr_functions[i].first_statement);
		h2_pr_functions[i].parm_start = LittleLong (h2_pr_functions[i].parm_start);
		h2_pr_functions[i].s_name = LittleLong (h2_pr_functions[i].s_name);
		h2_pr_functions[i].s_file = LittleLong (h2_pr_functions[i].s_file);
		h2_pr_functions[i].numparms = LittleLong (h2_pr_functions[i].numparms);
		h2_pr_functions[i].locals = LittleLong (h2_pr_functions[i].locals);
	}

	if (h2_progs->version == PROG_VERSION_V7)
	{
		for (i = 0; i < h2_progs->numstatements; i++)
		{
			h2_pr_statements[i].op = LittleShort(h2_pr_statements[i].op);
			h2_pr_statements[i].a = LittleLong(h2_pr_statements[i].a);
			h2_pr_statements[i].b = LittleLong(h2_pr_statements[i].b);
			h2_pr_statements[i].c = LittleLong(h2_pr_statements[i].c);
		}

		for (i = 0; i < h2_progs->numglobaldefs; i++)
		{
			h2_pr_globaldefs[i].type = LittleShort (h2_pr_globaldefs[i].type);
			h2_pr_globaldefs[i].ofs = LittleLong (h2_pr_globaldefs[i].ofs);
			h2_pr_globaldefs[i].s_name = LittleLong (h2_pr_globaldefs[i].s_name);
		}

		for (i = 0; i < h2_progs->numfielddefs; i++)
		{
			h2_pr_fielddefs[i].type = LittleShort (h2_pr_fielddefs[i].type);
			h2_pr_fielddefs[i].ofs = LittleLong (h2_pr_fielddefs[i].ofs);
			h2_pr_fielddefs[i].s_name = LittleLong (h2_pr_fielddefs[i].s_name);
		}
	}

	for (i = 0; i < h2_progs->numfielddefs; i++)
	{
		if (h2_pr_fielddefs[i].type & H2_DEF_SAVEGLOBAL)
			Host_Error ("%s: pr_fielddefs[i].type & DEF_SAVEGLOBAL", __func__);
	}

	for (i = 0; i < h2_progs->numglobals; i++)
		((int *)h2_pr_globals)[i] = LittleLong (((int *)h2_pr_globals)[i]);

	h2_pr_edict_size = h2_progs->entityfields * 4 + sizeof(h2_edict_t) - sizeof(h2_entvars_t);
	/* round off to next highest whole word address (esp for Alpha) */
	/* this ensures that pointers in the engine data area are always */
	/* properly aligned */
	h2_pr_edict_size += sizeof(void *) - 1;
	h2_pr_edict_size &= ~(sizeof(void *) - 1);

	PR_CheckProgram (progname);

	/* set the cl_playerclass value after sv_globals has been created */
	if (h2_sv_globals.cl_playerclass)
		*h2_sv_globals.cl_playerclass = h2_cl_playerclass.value;
}

/*
===============
PR_Init
===============
*/
void H2_PR_Init (void)
{

	H2_Cvar (&h2_max_temp_edicts);

	H2_Cvar (&h2_nomonsters);
	H2_Cvar (&h2_gamecfg);
	H2_Cvar (&h2_savedgamecfg);
	H2_Cvar (&h2_scratch1);
	H2_Cvar (&h2_scratch2);
	H2_Cvar (&h2_scratch3);
	H2_Cvar (&h2_scratch4);
	H2_Cvar (&h2_saved1);
	H2_Cvar (&h2_saved2);
	H2_Cvar (&h2_saved3);
	H2_Cvar (&h2_saved4);
}

h2_edict_t *H2_EDICT_NUM(int n)
{
	if (n < 0 || n >= H2_MAX_EDICTS)
		Host_Error ("%s: bad number %i", __func__, n);
	return (h2_edict_t *)((byte *)h2_sv.edicts + (n)*h2_pr_edict_size);
}

int H2_NUM_FOR_EDICT(h2_edict_t *e)
{
	int		b;

	b = (byte *)e - (byte *)h2_sv.edicts;
	b = b / h2_pr_edict_size;

	if (b < 0 || b >= h2_sv.num_edicts)
	{
		if (!RemoveBadReferences)
		{
			Con_DPrintf ("%s: bad pointer, Class: %s Field: %s, Index %d, Total %d\n",
					__func__, h2_class_name, field_name, b, h2_sv.num_edicts);
		}
		return 0;
	}
	if (e->free && RemoveBadReferences)
	{
	/* Con_DPrintf ("%s: freed edict, Class: %s Field: %s, Index %d, Total %d\n", */
	/* __func__, class_name, field_name, b, sv.num_edicts); */
		return 0;
	}
	return b;
}

#define	PR_STRING_ALLOCSLOTS	256

static void PR_AllocStringSlots (void)
{
	pr_maxknownstrings += PR_STRING_ALLOCSLOTS;
	Con_DPrintf("%s: realloc'ing for %d slots\n", __func__, pr_maxknownstrings);
	pr_knownstrings = (const char **) Z_Realloc((void *)pr_knownstrings, pr_maxknownstrings * sizeof(char *));
}

const char *H2_PR_GetString (int num)
{
	if (num >= 0 && num < pr_stringssize)
		return h2_pr_strings + num;
	else if (num < 0 && num >= -pr_numknownstrings)
	{
		if (!pr_knownstrings[-1 - num])
		{
			Host_Error ("%s: attempt to get a non-existant string %d\n",
								__func__, num);
			return "";
		}
		return pr_knownstrings[-1 - num];
	}
	else
	{
		Host_Error ("%s: invalid string offset %d\n", __func__, num);
		return "";
	}
}

int H2_PR_SetEngineString (const char *s)
{
	int		i;

	if (!s)
		return 0;
	if (s >= h2_pr_strings && s <= h2_pr_strings + pr_stringssize - 2)
		return (int)(s - h2_pr_strings);
	for (i = 0; i < pr_numknownstrings; i++)
	{
		if (pr_knownstrings[i] == s)
			return -1 - i;
	}
	/* new unknown engine string */
	Con_DPrintf ("%s: new engine string %p\n", __func__, s);
/* if (i >= pr_numknownstrings) */
/* { */
		if (i >= pr_maxknownstrings)
			PR_AllocStringSlots();
		pr_numknownstrings++;
/* } */
	pr_knownstrings[i] = s;
	return -1 - i;
}

int H2_PR_AllocString (int size, char **ptr)
{
	int		i;

	if (!size)
		return 0;
	for (i = 0; i < pr_numknownstrings; i++)
	{
		if (!pr_knownstrings[i])
			break;
	}
/* if (i >= pr_numknownstrings) */
/* { */
		if (i >= pr_maxknownstrings)
			PR_AllocStringSlots();
		pr_numknownstrings++;
/* } */
	pr_knownstrings[i] = (char *)H2_HunkAlloc(size, "string");
	if (ptr)
		*ptr = (char *) pr_knownstrings[i];
	return -1 - i;
}

/* ----------------------------------------------------------------------
 * Save states
 * ------------------------------------------------------------------- */

enum { H2_IS_TEXT, H2_IS_NAME, H2_IS_LEVEL, H2_IS_SPOT, H2_IS_TEMP };

/* Where a string is that is written over as the game goes */
static int
H2_StringKind(const char *s)
{
    const int temp = H2_TempStringIndex(s);

    if (temp >= 0)
	return H2_IS_TEMP + temp;
    if (s == h2_svs.clients->name)
	return H2_IS_NAME;
    if (s == h2_sv.name)
	return H2_IS_LEVEL;
    return s == h2_sv.startspot ? H2_IS_SPOT : H2_IS_TEXT;
}

static const char *
H2_StringOfKind(int kind)
{
    switch (kind) {
    case H2_IS_NAME:
	return h2_svs.clients->name;
    case H2_IS_LEVEL:
	return h2_sv.name;
    case H2_IS_SPOT:
	return h2_sv.startspot;
    default:
	return H2_TempString(kind - H2_IS_TEMP);
    }
}

/* The strings that the game was given numbers for */
void
H2_PR_State(state_t *st)
{
    const int known = pr_numknownstrings;
    char text[1024];
    const char *s;
    int i, j, kind, len, count = known;

    State_Range(st, &count, 1, 0x10000);
    for (i = 0; i < count && !st->failed; i++) {
	s = !st->loading && pr_knownstrings[i] ? pr_knownstrings[i] : "";
	kind = st->loading ? 0 : H2_StringKind(s);
	State_Range(st, &kind, 0, H2_IS_TEMP + STRINGTEMP_BUFFERS - 1);
	if (kind == H2_IS_TEXT) {
	    len = (int)strlen(s);
	    if (len > (int)sizeof(text) - 1)	/* (no other text is so long) */
		len = (int)sizeof(text) - 1;
	    State_Range(st, &len, 0, (int)sizeof(text) - 1);
	    memcpy(text, s, st->loading ? 0 : len);
	    if (len)
		State_Bytes(st, text, len);
	    text[len] = 0;
	}
	if (!st->loading || st->failed)
	    continue;
	if (kind != H2_IS_TEXT)
	    s = H2_StringOfKind(kind);
	else {
	    s = NULL;
	    for (j = -1; j < known && !s; j++) {	/* (as a rule it is there) */
		const char *was = j >= 0 ? pr_knownstrings[j]
				: i < known ? pr_knownstrings[i] : NULL;
		if (was && H2_StringKind(was) == H2_IS_TEXT
		    && !strncmp(was, text, sizeof(text) - 1))
		    s = was;
	    }
	    if (!s)
		s = H2_Strdup(text);
	}
	if (i >= pr_maxknownstrings)
	    PR_AllocStringSlots();
	pr_knownstrings[i] = s;
    }
    if (st->loading && !st->failed)
	pr_numknownstrings = count;
}

static int
H2_StateEntity(int v, qboolean loading)
{
    if (loading)
	return v > 0 && v < H2_MAX_EDICTS ? v * h2_pr_edict_size : 0;
    return v > 0 && !(v % h2_pr_edict_size) ? v / h2_pr_edict_size : 0;
}

static void
H2_StateGlobals(const byte *entities, qboolean loading)
{
    int *globals = (int *)h2_pr_globals;
    int i;

    for (i = 0; i < h2_progs->numglobals && i < 65536; i++)
	if (entities[i >> 3] & (1 << (i & 7)))
	    globals[i] = H2_StateEntity(globals[i], loading);
}

/* The globals and the edicts.  What is an entity among them has the size of
 * an edict in it, which is not the same everywhere: its number is saved. */
void
H2_ED_State(state_t *st)
{
    static byte globals[65536 / 8], fields[65536 / 8];
    const int words = h2_progs->entityfields;
    int i, n, flags, count = h2_sv.num_edicts;
    h2_edict_t *ent;
    int *v;

    memset(globals, 0, sizeof(globals));
    memset(fields, 0, sizeof(fields));
    for (i = 0; i < h2_progs->numglobaldefs; i++) {
	const h2_ddef_t *def = &h2_pr_globaldefs[i];
	if ((def->type & ~DEF_SAVEGLOBAL) == ev_entity && def->ofs < 65536)
	    globals[def->ofs >> 3] |= 1 << (def->ofs & 7);
    }
    for (i = 0; i < h2_progs->numfielddefs; i++) {
	const h2_ddef_t *def = &h2_pr_fielddefs[i];
	if ((def->type & ~DEF_SAVEGLOBAL) == ev_entity && def->ofs < words
	    && def->ofs < 65536)
	    fields[def->ofs >> 3] |= 1 << (def->ofs & 7);
    }
    if (!st->loading)
	H2_StateGlobals(globals, false);
    State_Block(st, h2_pr_globals, h2_progs->numglobals);
    H2_StateGlobals(globals, true);

    State_Range(st, &count, 2, H2_MAX_EDICTS);
    h2_sv.num_edicts = count;
    for (n = 0; n < count && !st->failed; n++) {
	ent = H2_EDICT_NUM(n);
	flags = (ent->free ? 1 : 0) | (ent->num_leafs ? 2 : 0);
	State_Word(st, &flags);
	ent->free = flags & 1;
	if (st->loading)
	    ent->num_leafs = flags >> 1 & 1;	/* found by H2_WorldState */
	State_Word(st, &ent->freetime);
	State_Word(st, &ent->alloctime);
	/* (in place, and back after) */
	v = (int *)&ent->v;
	if (!st->loading)
	    for (i = 0; i < words; i++)
		if (v[i] && fields[i >> 3] & (1 << (i & 7)))
		    v[i] = H2_StateEntity(v[i], false);
	State_Block(st, v, words);
	for (i = 0; i < words; i++)
	    if (v[i] && fields[i >> 3] & (1 << (i & 7)))
		v[i] = H2_StateEntity(v[i], true);
    }
    if (st->loading)
	for (; n < H2_MAX_EDICTS; n++)
	    memset(H2_EDICT_NUM(n), 0, h2_pr_edict_size);
}

/* (forget.h) */
void H2_ProgsForget(void)
{
   FORGET(h2_pr_depth);
   FORGET(h2_localstack_used);
   FORGET(h2_progs);
   FORGET(h2_pr_functions);
   FORGET(h2_pr_strings);
   FORGET(pr_stringssize);
   FORGET(pr_knownstrings);
   FORGET(pr_maxknownstrings);
   FORGET(pr_numknownstrings);
   FORGET(h2_pr_fielddefs);
   FORGET(h2_pr_globaldefs);
   FORGET(h2_pr_statements);
   FORGET(h2_pr_globals);
   FORGET(h2_sv_globals);
   FORGET(h2_pr_edict_size);
   FORGET(h2_is_progs_v6);
   FORGET(h2_ignore_precache);
   FORGET(h2_pr_crc);
   FORGET(RemoveBadReferences);
   FORGET(h2_gefvCache);
}
