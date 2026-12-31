/*
 * Save states (retro_serialize).
 *
 * savestate.c says what a state is made of and checks one before the
 * game is touched.  Each file that keeps part of the game in variables of
 * its own has one function that puts them into a state and takes them out
 * of one, so that the two cannot differ.  A state is little-endian
 * 32 bit words whatever the machine, and holds no pointer and no size of
 * a structure: models and sounds go by their number in the level's lists
 * or by name, entities by number.
 */
#ifndef SAVESTATE_H
#define SAVESTATE_H

#include <stddef.h>

#include "common.h"
#include "qtypes.h"

struct model_s;
struct sfx_s;

typedef struct state_s {
    byte    *data;
    size_t   size;
    size_t   at;
    qboolean loading;
    qboolean failed;	/* no room left, or nonsense read: what follows is
			 * neither written nor read (reads give zeros) */
    qboolean packed;	/* State_Block leaves out words that are zero */
} state_t;

/* n 32 bit values: int, unsigned, float, qboolean, enum */
void State_Words(state_t *st, void *p, int n);
#define State_Word(st, p) State_Words((st), (p), 1)
/* the same for a block that is mostly zeros */
void State_Block(state_t *st, void *p, int n);
void State_Double(state_t *st, double *p);
void State_Shorts(state_t *st, short *p, int n);
void State_Bytes(state_t *st, void *p, int n);
/* Loading: where so many bytes are in it, for who looks before he takes them */
const byte *State_Skip(state_t *st, int n);
/* a string in an array of that size; terminated when it is loaded */
void State_String(state_t *st, char *s, int size);
void State_Sizebuf(state_t *st, sizebuf_t *buf);
void State_Model(state_t *st, struct model_s **model);
void State_Sound(state_t *st, struct sfx_s **sfx);
/* a number that must be in [lo, hi]: one that is not fails the load */
void State_Range(state_t *st, int *p, int lo, int hi);

#define STATE_VERSION 11	/* (1 to 10 are read too: see where it is asked) */
size_t   State_Size(void);
qboolean State_Save(void *data, size_t size);
qboolean State_Load(const void *data, size_t size);

/* The game's random numbers.  The C library's have a state that cannot be
 * saved, and differ from one library to the next. */
int      Q_rand(void);	/* 0 to 0x7fffffff */
unsigned Q_RandState(void);
void     Q_SetRandState(unsigned state);

/* The parts, each in the file that has the variables */
void PR_State(state_t *st);		/* pr_exec.c: the strings */
void PR_TempState(state_t *st);		/* pr_cmds.c */
void ED_State(state_t *st);		/* pr_edict.c: globals and edicts */
void SV_WorldState(state_t *st);	/* world.c: who is linked where */
void SV_State(state_t *st);		/* sv_main.c */
void CL_State(state_t *st);		/* cl_main.c */
struct entity_s;
void CL_EntityState(state_t *st, struct entity_s *ent);
void CL_TEntState(state_t *st);		/* cl_tent.c */
void CL_InputState(state_t *st);	/* cl_input.c */
void R_ViewState(state_t *st);		/* r_main.c: where the last view was from */
void R_TrailState(state_t *st);		/* r_part.c */
void R_PartState(state_t *st);
void V_State(state_t *st);		/* view.c */
void SCR_State(state_t *st);		/* screen.c */
void Con_State(state_t *st);		/* console.c */
void Key_State(state_t *st);		/* keys.c */
void M_State(state_t *st);		/* menu.c */
void Cmd_State(state_t *st);		/* cmd.c */
void Host_State(state_t *st);		/* host.c */
void Loop_State(state_t *st);		/* net_loop.c */
void NET_State(state_t *st, qboolean idle, qboolean joined);	/* net_main.c */
void CL_SignonKeep(void);		/* cl_parse.c */
void CL_SignonState(state_t *st, qboolean up);
void CL_SignonDone(void);
void CL_KeepaliveState(state_t *st);
void M_SearchState(state_t *st);	/* menu.c */
void S_State(state_t *st, qboolean older);		/* snd_main.c */
void BGM_State(state_t *st, int version);	/* bgmusic.c */
void Sys_State(state_t *st);		/* libretro.c */

#endif /* SAVESTATE_H */
