/*
 * Save states: what one is made of, and how one is put back.
 *
 * A state is the game as it is between two frames.  It does not hold the
 * level: that comes from the same files when the state is loaded.  Where
 * the level (or the demo) the state was made in is still the one being
 * played, which is always so for rewind, run-ahead and netplay, only the
 * variables are put back.  Where it is not, the level is started first
 * with the random numbers and settings it was started with, so that every
 * model, sound and baseline has the number it had.
 *
 * What belongs to the frontend's side stays out: the sound output's own
 * state, the picture, bindings, and the settings a player makes for
 * himself.  A game on somebody else's server cannot be saved, but for one
 * over the frontend's link cable: there the frontend saves and loads all the
 * consoles together, and what is on the cable with them.  Who has joined
 * has what the server told him of the level in his state, and comes into it
 * again by that.
 */
#include <compat/strl.h>

#include "forget.h"
#include "client.h"
#include "cmd.h"
#include "common.h"
#include "console.h"
#include "cvar.h"
#include "host.h"
#include "input.h"
#include "keys.h"
#include "model.h"
#include "net.h"
#include "net_dgrm.h"
#include "net_loop.h"
#include "progs.h"
#include "protocol.h"
#include "quakedef.h"
#include "h2_server.h"
#include "hl_server.h"
#include "savestate.h"
#include "screen.h"
#include "server.h"
#include "sound.h"
#include "sys.h"

#ifndef CORE_STATE_KB
#if SV_EDICTS < 1000
#define CORE_STATE_KB 1024
#else
#define CORE_STATE_KB 2048
#endif
#endif

#define STATE_MAGIC   0x54535154	/* "TQST" */

enum { STATE_IDLE = 0, STATE_LEVEL, STATE_DEMO, STATE_HALFLIFE, STATE_HEXEN2,
       STATE_JOINED };

typedef struct {
    int magic;
    int version;
    int used;			/* bytes, with this */
    int sum;			/* of what follows this word */
    int packed;
    int kind;
    int joined;			/* the client has the level's serverinfo */
    int signon;
    /* the level, enough of it to start it again */
    int progs_crc;
    int entityfields, numglobals;
    int num_edicts;
    int names;			/* a sum over its models' and sounds' names */
    int seed;
    int serverflags;
    int skill;
    int protocol;
    int maxclients;
    /* the demo, and where in it */
    int demo_level;
    int demo_at;
} state_header_t;
#define HEADER_WORDS ((int)(sizeof(state_header_t) / sizeof(int)))
#define SUMMED_FROM  (4 * sizeof(int))

/* ------------------------------------------------------------------ */
/* Random numbers                                                      */
/* ------------------------------------------------------------------ */

static unsigned rand_state = 0x9e3779b9u;

int
Q_rand(void)
{
    unsigned x = rand_state;

    x ^= x << 13;
    x ^= (x & 0xffffffffu) >> 17;
    x ^= x << 5;
    rand_state = x & 0xffffffffu;
    /* (a multiply spreads what neighbours in the sequence share) */
    return (int)(((rand_state * 0x9e3779b1u) & 0xffffffffu) >> 1);
}

unsigned
Q_RandState(void)
{
    return rand_state;
}

void
Q_SetRandState(unsigned state)
{
    rand_state = state ? state : 0x9e3779b9u;
}

/* ------------------------------------------------------------------ */
/* The stream                                                          */
/* ------------------------------------------------------------------ */

static byte *
State_Room(state_t *st, size_t bytes)
{
    byte *at;

    if (st->failed || bytes > st->size - st->at) {
	st->failed = true;
	return NULL;
    }
    at = st->data + st->at;
    st->at += bytes;
    return at;
}

const byte *
State_Skip(state_t *st, int n)
{
    return State_Room(st, ((size_t)n + 3) & ~(size_t)3);
}

void
State_Words(state_t *st, void *p, int n)
{
    byte *at = State_Room(st, (size_t)n * 4);

    if (!at) {
	if (st->loading)
	    memset(p, 0, (size_t)n * 4);
	return;
    }
#ifdef MSB_FIRST
    {
	unsigned *w = (unsigned *)p;
	unsigned v;
	int i;
	for (i = 0; i < n; i++, at += 4) {
	    if (st->loading) {
		memcpy(&v, at, 4);
		w[i] = (unsigned)LittleLong((int)v);
	    } else {
		v = (unsigned)LittleLong((int)w[i]);
		memcpy(at, &v, 4);
	    }
	}
    }
#else
    if (st->loading)
	memcpy(p, at, (size_t)n * 4);
    else
	memcpy(at, p, (size_t)n * 4);
#endif
}

void
State_Block(state_t *st, void *p, int n)
{
    unsigned *w = (unsigned *)p;
    unsigned mask;
    int i, k;

    if (!st->packed) {
	State_Words(st, p, n);
	return;
    }
    /* thirty-two words at a time: which of them are not zero, and those */
    for (; n > 0; n -= 32, w += 32) {
	k = n < 32 ? n : 32;
	mask = 0;
	if (!st->loading)
	    for (i = 0; i < k; i++)
		if (w[i])
		    mask |= 1u << i;
	State_Word(st, &mask);
	for (i = 0; i < k; i++) {
	    if (mask & (1u << i))
		State_Word(st, &w[i]);
	    else if (st->loading)
		w[i] = 0;
	}
    }
}

void
State_Double(state_t *st, double *p)
{
    union { double d; unsigned w[2]; } u;
    unsigned lohi[2];

    u.d = *p;
#ifdef MSB_FIRST
    lohi[0] = u.w[1];
    lohi[1] = u.w[0];
#else
    lohi[0] = u.w[0];
    lohi[1] = u.w[1];
#endif
    State_Words(st, lohi, 2);
    if (!st->loading)
	return;
#ifdef MSB_FIRST
    u.w[1] = lohi[0];
    u.w[0] = lohi[1];
#else
    u.w[0] = lohi[0];
    u.w[1] = lohi[1];
#endif
    /* (no clock and no time of the game's is anything but a number) */
    if (((lohi[1] >> 20) & 0x7ff) == 0x7ff) {
	st->failed = true;
	u.d = 0;
    }
    *p = u.d;
}

void
State_Shorts(state_t *st, short *p, int n)
{
    int i, v;

    for (i = 0; i < n; i++) {
	v = p[i];
	State_Word(st, &v);
	p[i] = (short)v;
    }
}

void
State_Bytes(state_t *st, void *p, int n)
{
    byte *at = State_Room(st, ((size_t)n + 3) & ~(size_t)3);

    if (!at) {
	if (st->loading)
	    memset(p, 0, (size_t)n);
	return;
    }
    if (st->loading)
	memcpy(p, at, (size_t)n);
    else {
	memcpy(at, p, (size_t)n);
	while (n & 3)
	    at[n++] = 0;
    }
}

void
State_String(state_t *st, char *s, int size)
{
    if (!st->loading) {
	/* what lies past the end is no part of the game */
	size_t len = strlen(s) + 1;
	if (len < (size_t)size)
	    memset(s + len, 0, (size_t)size - len);
    }
    State_Bytes(st, s, size);
    s[size - 1] = '\0';
}

void
State_Range(state_t *st, int *p, int lo, int hi)
{
    State_Word(st, p);
    if (*p < lo || *p > hi) {
	st->failed = true;
	*p = lo;
    }
}

void
State_Sizebuf(state_t *st, sizebuf_t *buf)
{
    State_Word(st, &buf->overflowed);
    State_Range(st, &buf->cursize, 0, buf->maxsize);
    if (buf->cursize)
	State_Bytes(st, buf->data, buf->cursize);
}

/* A model or a sound: its number in the level's list, -1 for none, or -2
 * and its name.  The lists are long and the same few are asked for: where
 * one was last found is tried first. */
#define REF_SLOTS 256
#define REF_SLOT(p) ((((size_t)(p)) >> 5) % REF_SLOTS)

static int
State_FindRef(const void *p, const void *const *list, int n, short *slots)
{
    int i = slots[REF_SLOT(p)];

    if (i < n && list[i] == p)
	return i;
    for (i = 1; i < n; i++)
	if (list[i] == p) {
	    slots[REF_SLOT(p)] = (short)i;
	    return i;
	}
    return -2;
}

void
State_Model(state_t *st, model_t **model)
{
    static short slots[REF_SLOTS];
    char name[MAX_QPATH];
    int ref = -1;

    if (!st->loading && *model)
	ref = State_FindRef(*model, (const void *const *)cl.model_precache,
			    MAX_MODELS, slots);
    State_Range(st, &ref, -2, MAX_MODELS - 1);
    if (ref == -2) {
	if (!st->loading)
	    strlcpy(name, (*model)->name, sizeof(name));
	State_String(st, name, sizeof(name));
    }
    if (!st->loading)
	return;
    *model = NULL;
    if (ref >= 0) {
	*model = cl.model_precache[ref];
	if (!*model)
	    st->failed = true;
    } else if (ref == -2 && !st->failed) {
	if (!name[0] || !(*model = Mod_ForName(name, false)))
	    st->failed = true;
    }
}

void
State_Sound(state_t *st, sfx_t **sfx)
{
    static short slots[REF_SLOTS];
    char name[MAX_QPATH];
    int ref = -1;

    if (!st->loading && *sfx)
	ref = State_FindRef(*sfx, (const void *const *)cl.sound_precache,
			    MAX_SOUNDS, slots);
    State_Range(st, &ref, -2, MAX_SOUNDS - 1);
    if (ref == -2) {
	if (!st->loading)
	    strlcpy(name, (*sfx)->name, sizeof(name));
	State_String(st, name, sizeof(name));
    }
    if (!st->loading)
	return;
    /* (a sound that is not there is not heard, and nothing worse) */
    *sfx = NULL;
    if (ref >= 0)
	*sfx = cl.sound_precache[ref];
    else if (ref == -2 && !st->failed && name[0])
	*sfx = S_PrecacheSound(name);
}

/* ------------------------------------------------------------------ */
/* What a state is made of                                             */
/* ------------------------------------------------------------------ */

/* The settings the game's own program reads or the server moves things
 * by.  The rest are the player's. */
static const char *const state_cvars[] = {
    "skill", "deathmatch", "coop", "teamplay", "fraglimit", "timelimit",
    "samelevel", "noexit", "pausable", "nomonsters", "temp1", "gamecfg",
    "savedgamecfg", "scratch1", "scratch2", "scratch3", "scratch4",
    "saved1", "saved2", "saved3", "saved4", "sv_maxvelocity", "sv_gravity",
    "sv_nostep", "sv_friction", "edgefriction", "sv_stopspeed",
    "sv_maxspeed", "sv_accelerate", "sv_idealpitchscale", "sv_aim"
};
#define NUM_STATE_CVARS ((int)(sizeof(state_cvars) / sizeof(state_cvars[0])))
#define STATE_CVAR_LEN 32

static void
State_Cvars(state_t *st)
{
    char value[STATE_CVAR_LEN];
    cvar_t *var;
    int i;

    for (i = 0; i < NUM_STATE_CVARS; i++) {
	var = Cvar_FindVar(state_cvars[i]);
	memset(value, 0, sizeof(value));
	if (!st->loading && var)
	    strlcpy(value, var->string, sizeof(value));
	State_String(st, value, sizeof(value));
	if (st->loading && !st->failed && var
	    && strncmp(value, var->string, sizeof(value) - 1))
	    Cvar_Set(state_cvars[i], value);
    }
}

/* Everything after the header, the names and the settings.  What changes
 * its length from frame to frame comes last, so that a frontend that
 * keeps only what differs from one state to the next has little to keep;
 * the particles are the very last, for they may be left out. */
static void
State_Game(state_t *st, const state_header_t *h)
{
    unsigned seed = Q_RandState();

    State_Word(st, &seed);
    if (st->loading)
	Q_SetRandState(seed);
    Sys_State(st);
    Host_State(st);
    CL_InputState(st);
    Key_State(st);
    M_State(st);
    SCR_State(st);
    V_State(st);
    Con_State(st);
    BGM_State(st, h->version);
    if (h->kind == STATE_LEVEL) {
	PR_State(st);
	PR_TempState(st);
	ED_State(st);
	SV_WorldState(st);
	SV_State(st);
    }
    if (h->kind == STATE_HALFLIFE)
	HL_GameState(st, h->version);
    if (h->kind != STATE_IDLE) {
	CL_State(st);
	CL_TEntState(st);
	if (h->kind == STATE_LEVEL)
	    Loop_State(st);
    }
    if (h->version >= 9) {
	NET_State(st, h->kind == STATE_IDLE, h->kind == STATE_JOINED
		  || (h->kind == STATE_HALFLIFE && HL_NetJoined()));
	M_SearchState(st);
	CL_KeepaliveState(st);
	/* (what colors the screen fades by it, with no game as well) */
	if (h->kind == STATE_IDLE)
	    State_Double(st, &cl.time);
	if (h->version >= 10 && h->kind == STATE_JOINED && HL_Playable())
	    HL_NetMineState(st);
    } else if (h->kind == STATE_LEVEL) {
	int i;
	NET_CutLink();
	for (i = 0; i < svs.maxclients; i++)
	    if (svs.clients[i].active)
		svs.clients[i].netconnection = Loop_Server();
    }
    if (h->kind == STATE_HEXEN2)
	H2_State(st);
    Cmd_State(st);
    S_State(st, h->version < 4);
    if (h->kind == STATE_HALFLIFE) {
	HL_LevelsState(st);
	HL_ClientMoreState(st, h->version);
	if (h->version >= 3)
	    HL_ParkState(st);
	else
	    HL_GuestForget();
    }
    if (h->version >= 11) {
	R_ViewState(st);
	R_TrailState(st);
    }
    if (h->kind == STATE_HEXEN2)
	H2_PartState(st);
    else if (h->kind != STATE_IDLE)
	R_PartState(st);
}

static int
State_Sum(const byte *p, size_t bytes)
{
    unsigned a = 1, b = 0, v;

    for (; bytes >= 4; bytes -= 4, p += 4) {
#ifdef MSB_FIRST
	v = p[0] | (p[1] << 8) | (p[2] << 16) | ((unsigned)p[3] << 24);
#else
	memcpy(&v, p, 4);
#endif
	a += v;
	b += a;
    }
    return (int)(a ^ ((b << 7) | ((b & 0xffffffffu) >> 25)));
}

static int
State_Names(void)
{
    unsigned sum = 5381;
    const char *s;
    int i;

    for (i = 1; i < MAX_MODELS && sv.model_precache[i]; i++)
	for (s = sv.model_precache[i]; *s; s++)
	    sum = sum * 33 + (byte)*s;
    for (i = 1; i < MAX_SOUNDS && sv.sound_precache[i]; i++)
	for (s = sv.sound_precache[i]; *s; s++)
	    sum = sum * 33 + (byte)*s;
    return (int)sum;
}

/* Is the game one that can be saved, and of what kind? */
static qboolean
State_Kind(int *kind)
{
    if (cls.state == ca_dedicated)
	return false;
    if (H2_Active()) {
	*kind = STATE_HEXEN2;
	return true;
    }
    if (cls.demoplayback) {
	*kind = STATE_DEMO;
	return !sv.active && cls.demofile != NULL;
    }
    if (HL_Active()) {
	*kind = STATE_HALFLIFE;
	return HL_NetCanSave();
    }
    if (sv.active) {
	int i;
	*kind = STATE_LEVEL;
	if (cls.state < ca_connected || !Loop_IsLocal(cls.netcon))
	    return false;
	for (i = 0; i < svs.maxclients; i++)
	    if (svs.clients[i].active
		&& !Loop_IsLocal(svs.clients[i].netconnection)
		&& !Datagram_IsLink(svs.clients[i].netconnection))
		return false;
	return sv.state == ss_active;
    }
    if (cls.state >= ca_connected) {
	*kind = STATE_JOINED;
	return Datagram_IsLink(cls.netcon);
    }
    *kind = STATE_IDLE;
    return cls.state == ca_disconnected;
}

size_t
State_Size(void)
{
    size_t size = (size_t)CORE_STATE_KB * 1024;

    /* (Half-Life's library has a memory of its own, and the levels that
     * have been left are kept) */
    return COM_HalfLifeDir(0) ? size * HL_STATE_SIZES : size;
}

static qboolean
State_Write(byte *data, size_t size, int kind, qboolean packed)
{
    state_header_t h;
    state_t st;
    char name[MAX_QPATH];

    memset(&h, 0, sizeof(h));
    h.magic   = STATE_MAGIC;
    h.version = STATE_VERSION;
    h.packed  = packed;
    h.kind    = kind;
    memset(name, 0, sizeof(name));
    if (kind != STATE_IDLE) {
	h.joined = cl.worldmodel != NULL;
	h.signon = cls.signon;
    }
    if (kind == STATE_LEVEL) {
	h.progs_crc    = pr_crc;
	h.entityfields = progs->entityfields;
	h.numglobals   = progs->numglobals;
	h.num_edicts   = sv.num_edicts;
	h.names        = State_Names();
	h.seed         = (int)sv.seed;
	h.serverflags  = svs.serverflags;
	h.skill        = current_skill;
	h.protocol     = sv.protocol;
	h.maxclients   = svs.maxclients;
	strlcpy(name, sv.name, sizeof(name));
    } else if (kind == STATE_DEMO) {
	h.demo_level = cls.demolevel;
	h.demo_at    = CL_DemoTell();
	strlcpy(name, cls.demoname, sizeof(name));
    } else if (kind == STATE_HALFLIFE) {
	strlcpy(name, cl.mapname, sizeof(name));
    } else if (kind == STATE_HEXEN2) {
	h2_state_level_t l;
	memset(&l, 0, sizeof(l));
	H2_StateLevel(&l);
	h.progs_crc    = l.progs_crc;
	h.entityfields = l.entityfields;
	h.numglobals   = l.numglobals;
	h.num_edicts   = l.num_edicts;
	h.names        = l.names;
	h.seed         = l.seed;
	h.skill        = l.skill;
	h.maxclients   = 1;
	h.protocol     = l.class_;
	strlcpy(name, l.name, sizeof(name));
    }

    memset(&st, 0, sizeof(st));
    st.data   = data;
    st.size   = size;
    st.packed = packed;
    State_Words(&st, &h, HEADER_WORDS);
    State_String(&st, name, sizeof(name));
    State_Cvars(&st);
    if (kind == STATE_HALFLIFE && !HL_EnterState(&st, h.version))
	return false;
    if (kind == STATE_JOINED && h.joined)
	CL_SignonState(&st, true);
    State_Game(&st, &h);
    if (st.failed)
	return false;

    h.used = (int)st.at;
    h.sum  = State_Sum(data + SUMMED_FROM, st.at - SUMMED_FROM);
    memset(data + st.at, 0, size - st.at);
    st.at = 0;
    State_Words(&st, &h, HEADER_WORDS);
    return true;
}

qboolean
State_Save(void *data, size_t size)
{
    int kind;

    if (!host_initialized || size < State_Size() || !State_Kind(&kind))
	return false;
    /* (a level with more in it than there is room for as it stands) */
    return (kind != STATE_HALFLIFE
	    && State_Write((byte *)data, State_Size(), kind, false))
	|| State_Write((byte *)data, State_Size(), kind, true);
}

/* ------------------------------------------------------------------ */
/* Loading                                                             */
/* ------------------------------------------------------------------ */

/* Ends what is being played.  The game's own program is not asked to see
 * the player off: after half a state its variables are not to be used. */
static void
State_Leave(void)
{
    CL_SignonDone();
    NET_CutLink();
    if (H2_StopGame())
	return;
    if (sv.active)
	Host_ShutdownServer(true);
    if (cls.state != ca_disconnected || cls.demoplayback)
	CL_Disconnect();
}

/* Goes through the sign-on without a frame in between. */
static qboolean
State_Join(void)
{
    int i;

    for (i = 0; i < 64 && cls.signon < SIGNONS; i++) {
	CL_SendCmd();
	SV_ClearDatagram();
	SV_CheckForNewClients();
	SV_RunClients();
	SV_SendClientMessages();
	if (cls.state < ca_connected || !sv.active)
	    return false;
	CL_ReadFromServer();
    }
    return cls.signon == SIGNONS && cl.worldmodel != NULL;
}

static qboolean
State_EnterLevel(const state_header_t *h, const char *name, state_t *cvars)
{
    const size_t cvars_at = cvars->at;
    char level[MAX_QPATH];

    if (sv.active && cls.state >= ca_connected && !cls.demoplayback
	&& Loop_IsLocal(cls.netcon) && (int)sv.seed == h->seed
	&& !strcmp(sv.name, name) && svs.maxclients == h->maxclients
	&& pr_crc == h->progs_crc && sv.protocol == h->protocol
	&& current_skill == h->skill && State_Names() == h->names) {
	State_Cvars(cvars);
	if (!h->joined) {
	    if (cl.worldmodel)
		CL_ClearState();
	    return true;
	}
	if ((cl.worldmodel && cl.signon_seen >= h->signon) || State_Join())
	    return true;
	cvars->at = cvars_at;
    }

    State_Leave();
    if (h->maxclients > svs.maxclientslimit)
	return false;
    svs.maxclients  = h->maxclients;
    svs.serverflags = h->serverflags;
    sv_protocol     = h->protocol;
    State_Cvars(cvars);
    Cvar_SetValue("skill", (float)h->skill);
    Q_SetRandState((unsigned)h->seed);
    strlcpy(level, name, sizeof(level));
    SV_SpawnServer(level);
    if (!sv.active || (int)sv.seed != h->seed)
	return false;
    if (pr_crc != h->progs_crc || progs->entityfields != h->entityfields
	|| progs->numglobals != h->numglobals || State_Names() != h->names) {
	Con_Printf("This state is from another version of the game\n");
	return false;
    }
    CL_EstablishConnection("local");
    if (cls.state < ca_connected || !State_Join())
	return false;
    /* (the level was started with the skill it had, which may not be what
     * the setting says) */
    cvars->at = cvars_at;
    State_Cvars(cvars);
    if (!h->joined)
	CL_ClearState();
    return true;
}

/* The level is the one a server on another console has */
static qboolean
State_EnterJoined(const state_header_t *h, state_t *st)
{
    qboolean up = !sv.active && !cls.demoplayback && !HL_Active()
	&& !HL_Joining() && cls.state >= ca_connected && cl.worldmodel;

    if (sv.active || cls.demoplayback || HL_Active() || (h->joined && !up))
	State_Leave();
    State_Cvars(st);
    if (h->joined)
	CL_SignonState(st, up);
    else if (cl.worldmodel)
	CL_ClearState();
    return !st->failed;
}

static qboolean
State_EnterDemo(const state_header_t *h, const char *name, state_t *cvars)
{
    int i;

    State_Cvars(cvars);
    if (!cls.demoplayback || strcmp(cls.demoname, name)) {
	State_Leave();
	if (!CL_OpenDemo(name))
	    return false;
	cls.demolevel = -1;
    }
    if (!h->joined) {
	if (cl.worldmodel)
	    CL_ClearState();
    } else if (!cl.worldmodel || cls.demolevel != h->demo_level
	       || cl.signon_seen < h->signon) {
	if (!CL_DemoSeek(h->demo_level))
	    return false;
	cls.state  = ca_connected;
	cls.signon = 0;
	for (i = 0; i < 64 && cls.demoplayback && cls.signon < SIGNONS; i++)
	    CL_ReadFromServer();
	if (!cls.demoplayback || cls.signon < SIGNONS || !cl.worldmodel)
	    return false;
    }
    cls.demolevel = h->demo_level;
    return CL_DemoSeek(h->demo_at);
}

static qboolean
State_EnterHexen2(const state_header_t *h, const char *name, state_t *cvars)
{
    h2_state_level_t l;

    memset(&l, 0, sizeof(l));
    l.progs_crc    = h->progs_crc;
    l.entityfields = h->entityfields;
    l.numglobals   = h->numglobals;
    l.num_edicts   = h->num_edicts;
    l.names        = h->names;
    l.seed         = h->seed;
    l.skill        = h->skill;
    l.class_       = h->protocol;
    strlcpy(l.name, name, sizeof(l.name));
    State_Cvars(cvars);
    return H2_StateEnter(&l);
}

static qboolean
State_Read(state_t *st, const state_header_t *h, const char *name)
{
    qboolean ok = true;

    if (h->kind == STATE_LEVEL)
	ok = State_EnterLevel(h, name, st);
    else if (h->kind == STATE_DEMO)
	ok = State_EnterDemo(h, name, st);
    else if (h->kind == STATE_HALFLIFE) {
	State_Cvars(st);
	if (sv.active || cls.demoplayback)
	    State_Leave();
	ok = HL_EnterState(st, h->version);
    }
    else if (h->kind == STATE_HEXEN2)
	ok = State_EnterHexen2(h, name, st);
    else if (h->kind == STATE_JOINED)
	ok = State_EnterJoined(h, st);
    else {
	State_Leave();
	State_Cvars(st);
    }
    if (ok) {
	State_Game(st, h);
	ok = !st->failed;
    }
    if (!ok) {
	/* half a game is none */
	if (h->kind == STATE_HALFLIFE)
	    HL_AbandonGame();
	State_Leave();
	SCR_EndLoadingPlaque();
	return false;
    }
    vid.recalc_refdef = true;
    return true;
}

typedef struct {
    state_t st;
    state_header_t h;
    char name[MAX_QPATH];
    qboolean ok;
} state_load_t;

static void
State_ReadGuarded(void *arg)
{
    state_load_t *load = (state_load_t *)arg;

    load->ok = State_Read(&load->st, &load->h, load->name);
}

static void
State_LeaveGuarded(void *arg)
{
    (void)arg;
    State_Leave();
    SCR_EndLoadingPlaque();
}

qboolean
State_Load(const void *data, size_t size)
{
    state_load_t load;
    state_t *st = &load.st;
    state_header_t *h = &load.h;
    int kind;

    if (!host_initialized || size < HEADER_WORDS * sizeof(int))
	return false;
    if (size > State_Size())
	size = State_Size();

    /* Nothing of the game is touched before all of this holds. */
    memset(&load, 0, sizeof(load));
    st->data    = (byte *)data;	/* only read from */
    st->size    = size;
    st->loading = true;
    State_Words(st, h, HEADER_WORDS);
    if (h->magic != STATE_MAGIC || h->version < 1 || h->version > STATE_VERSION
	|| h->used < (int)(HEADER_WORDS * sizeof(int)) || (h->used & 3)
	|| (size_t)h->used > size)
	return false;
    if (h->sum != State_Sum(st->data + SUMMED_FROM, h->used - SUMMED_FROM))
	return false;
    st->size   = (size_t)h->used;
    st->packed = h->packed != 0;
    State_String(st, load.name, sizeof(load.name));
    if (st->failed || h->kind < STATE_IDLE || h->kind > STATE_JOINED
	|| h->signon < 0 || h->signon > SIGNONS)
	return false;
    if (h->kind != STATE_IDLE && h->kind != STATE_JOINED && !load.name[0])
	return false;
    if ((h->kind == STATE_HEXEN2) != (hexen2_game && h->kind != STATE_IDLE))
	return false;	/* another game's */
    if (h->kind == STATE_LEVEL
	&& (h->maxclients < 1 || h->maxclients > MAX_SCOREBOARD
	    || h->num_edicts <= h->maxclients || h->num_edicts > SV_EDICTS
	    || h->skill < 0 || h->skill > 3 || !Protocol_Known(h->protocol)))
	return false;
    /* A game on somebody else's machine is not ours to leave. */
    if (!State_Kind(&kind))
	return false;

    if (Host_Guarded(State_ReadGuarded, &load))
	return load.ok;
    Host_Guarded(State_LeaveGuarded, NULL);
    return false;
}

/* (forget.h) */
void State_Forget(void)
{
   rand_state = 0x9e3779b9u;
}
