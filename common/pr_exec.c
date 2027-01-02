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

#include "forget.h"
#include "console.h"
#include "pr_comp.h"
#include "progs.h"
#include "server.h"
#include "sys.h"
#include "zone.h"

#include "host.h"
#include "quakedef.h"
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


typedef struct {
    int s;
    dfunction_t *f;
} prstack_t;

#define	MAX_STACK_DEPTH		32
prstack_t pr_stack[MAX_STACK_DEPTH];
int pr_depth;

#define	LOCALSTACK_SIZE		2048
int localstack[LOCALSTACK_SIZE];
int localstack_used;

dfunction_t *pr_xfunction;
int pr_xstatement;
int pr_argc;

const char *pr_opnames[] = {
    "DONE",

    "MUL_F",
    "MUL_V",
    "MUL_FV",
    "MUL_VF",

    "DIV",

    "ADD_F",
    "ADD_V",

    "SUB_F",
    "SUB_V",

    "EQ_F",
    "EQ_V",
    "EQ_S",
    "EQ_E",
    "EQ_FNC",

    "NE_F",
    "NE_V",
    "NE_S",
    "NE_E",
    "NE_FNC",

    "LE",
    "GE",
    "LT",
    "GT",

    "INDIRECT",
    "INDIRECT",
    "INDIRECT",
    "INDIRECT",
    "INDIRECT",
    "INDIRECT",

    "ADDRESS",

    "STORE_F",
    "STORE_V",
    "STORE_S",
    "STORE_ENT",
    "STORE_FLD",
    "STORE_FNC",

    "STOREP_F",
    "STOREP_V",
    "STOREP_S",
    "STOREP_ENT",
    "STOREP_FLD",
    "STOREP_FNC",

    "RETURN",

    "NOT_F",
    "NOT_V",
    "NOT_S",
    "NOT_ENT",
    "NOT_FNC",

    "IF",
    "IFNOT",

    "CALL0",
    "CALL1",
    "CALL2",
    "CALL3",
    "CALL4",
    "CALL5",
    "CALL6",
    "CALL7",
    "CALL8",

    "STATE",

    "GOTO",

    "AND",
    "OR",

    "BITAND",
    "BITOR"
};

char *PR_GlobalString(int ofs);
char *PR_GlobalStringNoContents(int ofs);


/* ============================================================================= */

/*
=================
PR_PrintStatement
=================
*/
static void
PR_PrintStatement(dstatement_t *s)
{
    int i;

    if ((unsigned)s->op < sizeof(pr_opnames) / sizeof(pr_opnames[0])) {
	Con_Printf("%s ", pr_opnames[s->op]);
	i = strlen(pr_opnames[s->op]);
	for (; i < 10; i++)
	    Con_Printf(" ");
    }

    if (s->op == OP_IF || s->op == OP_IFNOT)
	Con_Printf("%sbranch %i", PR_GlobalString(s->a), s->b);
    else if (s->op == OP_GOTO) {
	Con_Printf("branch %i", s->a);
    } else if ((unsigned)(s->op - OP_STORE_F) < 6) {
	Con_Printf("%s", PR_GlobalString(s->a));
	Con_Printf("%s", PR_GlobalStringNoContents(s->b));
    } else {
	if (s->a)
	    Con_Printf("%s", PR_GlobalString(s->a));
	if (s->b)
	    Con_Printf("%s", PR_GlobalString(s->b));
	if (s->c)
	    Con_Printf("%s", PR_GlobalStringNoContents(s->c));
    }
    Con_Printf("\n");
}

/*
============
PR_StackTrace
============
*/
static void
PR_StackTrace(void)
{
    dfunction_t *f;
    int i;

    if (pr_depth == 0) {
	Con_Printf("<NO STACK>\n");
	return;
    }

    pr_stack[pr_depth].f = pr_xfunction;
    for (i = pr_depth; i >= 0; i--) {
	f = pr_stack[i].f;
	if (!f)
	    Con_Printf("<NO FUNCTION>\n");
	else
	    Con_Printf("%12s : %s\n", PR_GetString(f->s_file),
		       PR_GetString(f->s_name));
    }
}


/*
============
PR_Profile_f

============
*/
void
PR_Profile_f(void)
{
    dfunction_t *f, *best;
    int max;
    int num;
    int i;

    /* FIXME - progs get unloaded? if so, check that progs gets zero'd */
    if (!progs)
	return;

    num = 0;
    do {
	max = 0;
	best = NULL;
	for (i = 0; i < progs->numfunctions; i++) {
	    f = &pr_functions[i];
	    if (f->profile > max) {
		max = f->profile;
		best = f;
	    }
	}
	if (best) {
	    if (num < 10)
		Con_Printf("%7i %s\n", best->profile,
			   PR_GetString(best->s_name));
	    num++;
	    best->profile = 0;
	}
    } while (best);
}


/*
============
PR_RunError

Aborts the currently executing function
============
*/
void
PR_RunError(const char *error, ...)
{
    va_list argptr;
    char string[MAX_PRINTMSG];

    va_start(argptr, error);
    vsnprintf(string, sizeof(string), error, argptr);
    va_end(argptr);

    PR_PrintStatement(pr_statements + pr_xstatement);
    PR_StackTrace();
    Con_Printf("%s\n", string);

    /* dump the stack so SV/Host_Error can shutdown functions */
    pr_depth = 0;

    Host_Error("Program error");
}

/*
============================================================================
PR_ExecuteProgram

The interpretation main loop
============================================================================
*/

/*
====================
PR_EnterFunction

Returns the function's first statement
====================
*/
static int
PR_EnterFunction(dfunction_t *f)
{
    int i, j, c;
    int *save, *local;
    const int *parm;

    pr_stack[pr_depth].s = pr_xstatement;
    pr_stack[pr_depth].f = pr_xfunction;
    pr_depth++;
    if (pr_depth >= MAX_STACK_DEPTH)
	PR_RunError("stack overflow");

/* save off any locals that the new function steps on */
    c = f->locals;
    if (localstack_used + c > LOCALSTACK_SIZE)
	PR_RunError("PR_ExecuteProgram: locals stack overflow\n");

    save  = localstack + localstack_used;
    local = (int *)pr_globals + f->parm_start;
    for (i = 0; i < c; i++)
	save[i] = local[i];
    localstack_used += c;

/* copy parameters */
    parm = (const int *)pr_globals + OFS_PARM0;
    for (i = 0; i < f->numparms; i++, parm += 3)
	for (j = 0; j < f->parm_size[i]; j++)
	    *local++ = parm[j];

    pr_xfunction = f;
    return f->first_statement;
}

/*
====================
PR_LeaveFunction
====================
*/
static int
PR_LeaveFunction(void)
{
    int i, c;
    const int *save;
    int *local;

    if (pr_depth <= 0)
	Host_Error("prog stack underflow");

/* restore locals from the stack */
    c = pr_xfunction->locals;
    localstack_used -= c;
    if (localstack_used < 0)
	PR_RunError("PR_ExecuteProgram: locals stack underflow\n");

    save  = localstack + localstack_used;
    local = (int *)pr_globals + pr_xfunction->parm_start;
    for (i = 0; i < c; i++)
	local[i] = save[i];

/* up stack */
    pr_depth--;
    pr_xfunction = pr_stack[pr_depth].f;
    return pr_stack[pr_depth].s;
}


/*
====================
PR_ExecuteProgram

The statement being run is a local: pr_xstatement is brought up to date
(PR_SYNC) where something outside the loop looks at it, which is a call, a
return and an error, and pr_xfunction->profile where the function changes.
PR_LoadProgs has checked every operand and jump, and that the last
statement does not run on past the end.
====================
*/
#define PR_SYNC() (pr_xstatement = (int)(st - pr_statements))
#define PR_COUNT() (pr_xfunction->profile += counted - runaway, \
		    counted = runaway)

void
PR_ExecuteProgram(func_t fnum)
{
    eval_t *a, *b, *c, *ptr;
    dstatement_t *st;
    dfunction_t *newf;
    edict_t *ed;
    int i, runaway, counted, exitdepth;
    /* None of these changes while a program runs. */
    float *const globals = pr_globals;
    byte *const edicts = (byte *)sv.edicts;
    const unsigned edict_bytes = sv.max_edicts * pr_edict_size;
    const unsigned entityfields = progs->entityfields;

    if (!fnum || (unsigned)fnum >= (unsigned)progs->numfunctions) {
	if (pr_global_struct->self)
	    ED_Print(PROG_TO_EDICT(pr_global_struct->self));
	Host_Error("PR_ExecuteProgram: NULL function");
    }

    runaway = counted = 1000000;

/* make a stack frame */
    exitdepth = pr_depth;

    newf = &pr_functions[fnum];
    i = PR_EnterFunction(newf);
    if (i < 0)
	PR_RunError("PR_ExecuteProgram: %s is a builtin",
		    PR_GetString(newf->s_name));
    st = pr_statements + i - 1;	/* offset the st++ */

    while (1) {
	st++;			/* next statement */

	if (--runaway <= 50000) {
	    PR_SYNC();
	    if (!runaway)
		PR_RunError("runaway loop error");
	    if (!(runaway % 5000))
		Con_DPrintf("%s: progs execution running away (%i left)\n",
			    __func__, runaway);
	}

	/* (a jump's operand is no global, and is not used as one) */
	a = (eval_t *)(globals + st->a);
	b = (eval_t *)(globals + st->b);
	c = (eval_t *)(globals + st->c);

	switch (st->op) {
	case OP_ADD_F:
	    c->_float = a->_float + b->_float;
	    break;
	case OP_ADD_V:
	    c->vector[0] = a->vector[0] + b->vector[0];
	    c->vector[1] = a->vector[1] + b->vector[1];
	    c->vector[2] = a->vector[2] + b->vector[2];
	    break;

	case OP_SUB_F:
	    c->_float = a->_float - b->_float;
	    break;
	case OP_SUB_V:
	    c->vector[0] = a->vector[0] - b->vector[0];
	    c->vector[1] = a->vector[1] - b->vector[1];
	    c->vector[2] = a->vector[2] - b->vector[2];
	    break;

	case OP_MUL_F:
	    c->_float = a->_float * b->_float;
	    break;
	case OP_MUL_V:
	    c->_float = a->vector[0] * b->vector[0]
		+ a->vector[1] * b->vector[1]
		+ a->vector[2] * b->vector[2];
	    break;
	case OP_MUL_FV:
	    c->vector[0] = a->_float * b->vector[0];
	    c->vector[1] = a->_float * b->vector[1];
	    c->vector[2] = a->_float * b->vector[2];
	    break;
	case OP_MUL_VF:
	    c->vector[0] = b->_float * a->vector[0];
	    c->vector[1] = b->_float * a->vector[1];
	    c->vector[2] = b->_float * a->vector[2];
	    break;

	case OP_DIV_F:
	    c->_float = a->_float / b->_float;
	    break;

	case OP_BITAND:
	    c->_float = (int)a->_float & (int)b->_float;
	    break;

	case OP_BITOR:
	    c->_float = (int)a->_float | (int)b->_float;
	    break;


	case OP_GE:
	    c->_int = PR_BOOL(a->_float >= b->_float);
	    break;
	case OP_LE:
	    c->_int = PR_BOOL(a->_float <= b->_float);
	    break;
	case OP_GT:
	    c->_int = PR_BOOL(a->_float > b->_float);
	    break;
	case OP_LT:
	    c->_int = PR_BOOL(a->_float < b->_float);
	    break;
	case OP_AND:
	    c->_int = PR_BOOL(a->_float && b->_float);
	    break;
	case OP_OR:
	    c->_int = PR_BOOL(a->_float || b->_float);
	    break;

	case OP_NOT_F:
	    c->_int = PR_BOOL(!a->_float);
	    break;
	case OP_NOT_V:
	    c->_int = PR_BOOL(!a->vector[0] && !a->vector[1] && !a->vector[2]);
	    break;
	case OP_NOT_S:
	    c->_int = PR_BOOL(!a->string || !*PR_GetString(a->string));
	    break;
	case OP_NOT_FNC:
	    c->_int = PR_BOOL(!a->function);
	    break;
	case OP_NOT_ENT:
	    c->_int = PR_BOOL((PROG_TO_EDICT(a->edict) == sv.edicts));
	    break;

	case OP_EQ_F:
	    c->_int = PR_BOOL(a->_float == b->_float);
	    break;
	case OP_EQ_V:
	    c->_int = PR_BOOL((a->vector[0] == b->vector[0]) &&
		(a->vector[1] == b->vector[1]) &&
		(a->vector[2] == b->vector[2]));
	    break;
	case OP_EQ_S:
	    c->_int = PR_BOOL(!strcmp(PR_GetString(a->string), PR_GetString(b->string)));
	    break;
	case OP_EQ_E:
	    c->_int = PR_BOOL(a->_int == b->_int);
	    break;
	case OP_EQ_FNC:
	    c->_int = PR_BOOL(a->function == b->function);
	    break;

	case OP_NE_F:
	    c->_int = PR_BOOL(a->_float != b->_float);
	    break;
	case OP_NE_V:
	    c->_int = PR_BOOL((a->vector[0] != b->vector[0]) ||
		(a->vector[1] != b->vector[1]) ||
		(a->vector[2] != b->vector[2]));
	    break;
	case OP_NE_S:
	    c->_float =
		strcmp(PR_GetString(a->string), PR_GetString(b->string));
	    break;
	case OP_NE_E:
	    c->_int = PR_BOOL(a->_int != b->_int);
	    break;
	case OP_NE_FNC:
	    c->_int = PR_BOOL(a->function != b->function);
	    break;

/* ================== */
	case OP_STORE_F:
	case OP_STORE_ENT:
	case OP_STORE_FLD:	/* integers */
	case OP_STORE_S:
	case OP_STORE_FNC:	/* pointers */
	    b->_int = a->_int;
	    break;
	case OP_STORE_V:
	    b->vector[0] = a->vector[0];
	    b->vector[1] = a->vector[1];
	    b->vector[2] = a->vector[2];
	    break;

	case OP_STOREP_F:
	case OP_STOREP_ENT:
	case OP_STOREP_FLD:	/* integers */
	case OP_STOREP_S:
	case OP_STOREP_FNC:	/* pointers */
	    /* b->_int is a runtime-computed byte offset into the
	     * edict region (sv.edicts[0 .. max_edicts * pr_edict_size]).
	     * A corrupt value gives an arbitrary write primitive
	     * within the host process; bound it before deref. */
	    if ((unsigned)b->_int >
		edict_bytes - (unsigned)sizeof(int)) {
		PR_SYNC();
		PR_RunError("OP_STOREP: bad offset %i (edict region "
			    "is %i bytes)",
			    b->_int, sv.max_edicts * pr_edict_size);
	    }
	    ptr = (eval_t *)(edicts + b->_int);
	    ptr->_int = a->_int;
	    break;
	case OP_STOREP_V:
	    if ((unsigned)b->_int >
		edict_bytes - 3 * (unsigned)sizeof(int)) {
		PR_SYNC();
		PR_RunError("OP_STOREP_V: bad offset %i (edict region "
			    "is %i bytes)",
			    b->_int, sv.max_edicts * pr_edict_size);
	    }
	    ptr = (eval_t *)(edicts + b->_int);
	    ptr->vector[0] = a->vector[0];
	    ptr->vector[1] = a->vector[1];
	    ptr->vector[2] = a->vector[2];
	    break;

	case OP_ADDRESS:
	    /* a->edict is byte offset of an edict in sv.edicts;
	     * b->_int is field offset in int units within that
	     * edict's v[].  Bound both before computing the pointer
	     * the result of which can later become an OP_STOREP
	     * target. */
	    if ((unsigned)a->edict >=
		edict_bytes) {
		PR_SYNC();
		PR_RunError("OP_ADDRESS: bad edict offset %i", a->edict);
	    }
	    if ((unsigned)b->_int >= entityfields) {
		PR_SYNC();
		PR_RunError("OP_ADDRESS: bad field offset %i "
			    "(entityfields=%i)",
			    b->_int, progs->entityfields);
	    }
	    ed = (edict_t *)(edicts + a->edict);
	    if (!a->edict && sv.state == ss_active) {
		PR_SYNC();
		PR_RunError("assignment to world entity");
	    }
	    c->_int = (byte *)((int *)&ed->v + b->_int) - edicts;
	    break;

	case OP_LOAD_F:
	case OP_LOAD_FLD:
	case OP_LOAD_ENT:
	case OP_LOAD_S:
	case OP_LOAD_FNC:
	    if ((unsigned)a->edict >=
		edict_bytes) {
		PR_SYNC();
		PR_RunError("OP_LOAD: bad edict offset %i", a->edict);
	    }
	    if ((unsigned)b->_int >= entityfields) {
		PR_SYNC();
		PR_RunError("OP_LOAD: bad field offset %i "
			    "(entityfields=%i)",
			    b->_int, progs->entityfields);
	    }
	    ed = (edict_t *)(edicts + a->edict);
	    a = (eval_t *)((int *)&ed->v + b->_int);
	    c->_int = a->_int;
	    break;

	case OP_LOAD_V:
	    if ((unsigned)a->edict >=
		edict_bytes) {
		PR_SYNC();
		PR_RunError("OP_LOAD_V: bad edict offset %i", a->edict);
	    }
	    if ((unsigned)b->_int >= entityfields - 2) {
		PR_SYNC();
		PR_RunError("OP_LOAD_V: bad field offset %i "
			    "(entityfields=%i)",
			    b->_int, progs->entityfields);
	    }
	    ed = (edict_t *)(edicts + a->edict);
	    a = (eval_t *)((int *)&ed->v + b->_int);
	    c->vector[0] = a->vector[0];
	    c->vector[1] = a->vector[1];
	    c->vector[2] = a->vector[2];
	    break;

/* ================== */

	case OP_IFNOT:
	    if (!a->_int)
		st += st->b - 1;	/* offset the st++ */
	    break;

	case OP_IF:
	    if (a->_int)
		st += st->b - 1;	/* offset the st++ */
	    break;

	case OP_GOTO:
	    st += st->a - 1;	/* offset the st++ */
	    break;

	case OP_CALL0:
	case OP_CALL1:
	case OP_CALL2:
	case OP_CALL3:
	case OP_CALL4:
	case OP_CALL5:
	case OP_CALL6:
	case OP_CALL7:
	case OP_CALL8:
	    PR_SYNC();
	    pr_argc = st->op - OP_CALL0;
	    if (!a->function)
		PR_RunError("NULL function");

	    /* a->function is a runtime-computed function index; load-time
	     * validation can't catch a corrupt value coming from globals
	     * written by a malicious mod or by a bug.  Bound against the
	     * known function count before pr_functions[] is dereferenced. */
	    if ((unsigned)a->function >= (unsigned)progs->numfunctions)
		PR_RunError("Bad function call %u (numfunctions=%i)",
			    (unsigned)a->function, progs->numfunctions);

	    newf = &pr_functions[a->function];

	    /* negative statements are built in functions */
	    if (newf->first_statement < 0) {
		i = -newf->first_statement;
		if (i >= pr_numbuiltins)
		    PR_RunError("Bad builtin call number");
		pr_builtins[i] ();
		break;
	    }

	    PR_COUNT();
	    st = pr_statements + PR_EnterFunction(newf) - 1;
	    break;

	case OP_DONE:
	case OP_RETURN:
	    PR_SYNC();
	    PR_COUNT();
	    globals[OFS_RETURN] = globals[st->a];
	    globals[OFS_RETURN + 1] = globals[st->a + 1];
	    globals[OFS_RETURN + 2] = globals[st->a + 2];

	    st = pr_statements + PR_LeaveFunction();
	    if (pr_depth == exitdepth)
		return;		/* all done */
	    break;

	case OP_STATE:
	    ed = PROG_TO_EDICT(pr_global_struct->self);
	    ed->v.nextthink = pr_global_struct->time + 0.1;
	    if (a->_float != ed->v.frame) {
		ed->v.frame = a->_float;
	    }
	    ed->v.think = b->function;
	    break;

	default:
	    PR_SYNC();
	    PR_RunError("Bad opcode %i", st->op);
	}
    }
}
#undef PR_SYNC
#undef PR_COUNT

/*----------------------*/

#define PR_STRTBL_CHUNK 256
static const char **pr_strtbl = NULL;
static int pr_strtbl_size;
static int num_prstr;
/* Strings a loaded state has that the level does not: ones out of a saved
 * game that was loaded over it, mostly.  Kept for as long as the level. */
static char pr_kept[16384];
static int pr_kept_used;

void
PR_InitStringTable(void)
{
    if (pr_strtbl) {
	Z_Free(pr_strtbl);
	pr_strtbl = NULL;
    }
    pr_strtbl_size = 0;
    num_prstr = 0;
    pr_kept_used = 0;
}

const char *
PR_GetString(int num)
{
    const char *s = "";

    if (num >= 0 && num < pr_strings_size - 1)
	s = pr_strings + num;
    else if (num < 0 && num >= -num_prstr) {
	s = pr_strtbl[-num - 1];
	/* Defensive: if a registered out-of-block string slot was
	 * NULLed (e.g. memory it pointed to was freed and the
	 * caller never updated the table), return the empty
	 * string rather than NULL.  Several call sites pass our
	 * return value directly to strcmp() without their own
	 * null check (e.g. SV_StartSound, OP_EQ_S/OP_NE_S in the
	 * QuakeC interpreter), and crashing on such a slot would
	 * be much worse than silently returning a string that
	 * compares unequal to anything meaningful. */
	if (!s)
	    s = "";
    }
    else
	Host_Error("%s: invalid string offset %d (%d to %d valid)\n",
		 __func__, num, -num_prstr, pr_strings_size - 2);

    return s;
}

static void
PR_GrowStringTable(void)
{
    pr_strtbl_size += PR_STRTBL_CHUNK;
    pr_strtbl = (const char**)Z_Realloc(pr_strtbl, pr_strtbl_size * sizeof(char *));
}

int
PR_SetString(const char *s)
{
    int i;

    if (s - pr_strings < 0 || s - pr_strings > pr_strings_size - 2) {
	for (i = 0; i < num_prstr; i++)
	    if (pr_strtbl[i] == s)
		break;
	if (i < num_prstr)
	    return -i - 1;
	if (num_prstr == pr_strtbl_size)
	    PR_GrowStringTable();
	pr_strtbl[num_prstr] = s;
	num_prstr++;
	return -num_prstr;
    }
    return (int)(s - pr_strings);
}

/* Somewhere the text is that stays there as long as the level does. */
static const char *
PR_FindString(const char *text, int known)
{
    const char *s;
    int i;

    for (i = 0; i < known; i++) {
	s = pr_strtbl[i];
	if (s && !SV_IsClientName(s) && !PR_IsTempString(s)
	    && !strcmp(s, text))
	    return s;
    }
    for (i = 0; i < pr_kept_used; i += (int)strlen(pr_kept + i) + 1)
	if (!strcmp(pr_kept + i, text))
	    return pr_kept + i;
    i = (int)strlen(text) + 1;
    if (i > (int)sizeof(pr_kept) - pr_kept_used)
	return NULL;
    s = pr_kept + pr_kept_used;
    memcpy(pr_kept + pr_kept_used, text, i);
    pr_kept_used += i;
    return s;
}

/* The table that the program's negative string numbers index.  A string
 * goes in as its text, or as what it is where the text is not its own. */
void
PR_State(state_t *st)
{
    enum { is_text = 0, is_temp = 1, is_client = 2 };
    char text[1024];
    const char *s;
    int i, kind, len, count = num_prstr;
    const int known = num_prstr;

    State_Range(st, &count, 0, 0x10000);
    for (i = 0; i < count && !st->failed; i++) {
	s = !st->loading ? pr_strtbl[i] : NULL;
	if (!s)
	    s = "";
	kind = is_text;
	if (!st->loading) {
	    if (PR_IsTempString(s))
		kind = is_temp;
	    else if (SV_IsClientName(s))
		kind = is_client + SV_IsClientName(s) - 1;
	}
	State_Range(st, &kind, 0, is_client + svs.maxclients - 1);
	if (kind == is_text) {
	    /* (nothing in the table is longer, but for a map's own texts) */
	    len = (int)strlen(s);
	    if (len > (int)sizeof(text) - 1)
		len = (int)sizeof(text) - 1;
	    State_Range(st, &len, 0, (int)sizeof(text) - 1);
	    if (!st->loading)
		memcpy(text, s, len);
	    if (len)
		State_Bytes(st, text, len);
	    text[len] = '\0';
	}
	if (!st->loading || st->failed)
	    continue;
	if (kind == is_temp)
	    s = PR_TempString();
	else if (kind >= is_client)
	    s = svs.clients[kind - is_client].name;
	else if (i < known && pr_strtbl[i] && !PR_IsTempString(pr_strtbl[i])
		 && !SV_IsClientName(pr_strtbl[i])
		 && !strncmp(pr_strtbl[i], text, sizeof(text) - 1))
	    continue;		/* as it is already */
	else {
	    s = PR_FindString(text, i < known ? known : i);
	    if (!s) {
		st->failed = true;
		return;
	    }
	}
	if (i == pr_strtbl_size)
	    PR_GrowStringTable();
	pr_strtbl[i] = s;
    }
    if (st->loading && !st->failed)
	num_prstr = count;
}

/* (forget.h) */
void PR_Forget(void)
{
   FORGET(pr_stack);
   FORGET(pr_depth);
   FORGET(localstack_used);
   FORGET(pr_xfunction);
   FORGET(pr_xstatement);
   FORGET(pr_argc);
   FORGET(pr_strtbl);
   FORGET(pr_strtbl_size);
   FORGET(num_prstr);
   FORGET(pr_kept_used);
}
