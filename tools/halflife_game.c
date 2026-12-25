/* halflife_game.c -- a game library for the core's tests
 *
 * It speaks Half-Life's interface 140 as common/hl_api.h has it, and does
 * next to nothing: the test level (halflife_level.py) spawns in it, a clock
 * thinks, a trigger is walked into, a level ends and the next begins, and
 * what it kept comes back with a saved game.  It tells of all that on the
 * console ("TEST ..."), beside the results of its sums (halflife_kernel.c).
 * Built for 32 bit Windows without its libraries:
 *
 *   i686-w64-mingw32-gcc -shared -nostdlib -O2 -Icommon ... -lgcc
 */
#define HL_API_FUNCS
#include "model.h"
#include "hl_api.h"

#define EXPORT __declspec(dllexport)

typedef struct {
    int magic, thoughts, touched;
    unsigned kind;
} own_t;

enum { OTHER, WORLD, PLAYER, CLOCK, GATE, BOX, GLASS };

void KernelOld(unsigned out[2]);
void KernelNew(unsigned out[2]);
void KernelSmall(unsigned out[2]);

static hl_engine_t eng;
static hl_globals_t *globals;
static int global_state;

#define E1(e) ((hl_ent1_t *)((char *)(e) + 120))
#define E2(e) ((hl_ent2_t *)((char *)(e) + 288))
#define OWN(e) ((own_t *)E1(e)->data)

void *memset(void *p, int c, size_t n)
{
    void *r = p;
    __asm__ volatile("cld; rep stosb" : "+D"(p), "+c"(n) : "a"(c) : "memory");
    return r;
}
void *memcpy(void *p, const void *s, size_t n)
{
    void *r = p;
    __asm__ volatile("cld; rep movsb" : "+D"(p), "+S"(s), "+c"(n) : : "memory");
    return r;
}
void *memmove(void *p, const void *s, size_t n)
{
    char *d = (char *)p + n;
    const char *f = (const char *)s + n;
    if ((char *)p < (const char *)s)
	return memcpy(p, s, n);
    while (n--)
	*--d = *--f;
    return p;
}
static int Same(const char *a, const char *b)
{
    while (*a && *a == *b)
	a++, b++;
    return *a == *b;
}

/* Sines and their kin: near enough to what they are, not the same bits */
static int Curves(void)
{
    double s, c, t, p, a = 0.7;
    int wrong = 0;
    __asm__("fsin" : "=t"(s) : "0"(a));
    __asm__("fcos" : "=t"(c) : "0"(a));
    __asm__("fpatan" : "=t"(t) : "0"(2.0), "u"(1.0) : "st(1)");
    __asm__("fyl2x" : "=t"(p) : "0"(10.0), "u"(1.0) : "st(1)");
    s -= 0.644217687237691; c -= 0.764842187284489;
    t -= 0.463647609000806; p -= 3.321928094887362;
    wrong |= s * s > 1e-18;
    wrong |= (c * c > 1e-18) << 1;
    wrong |= (t * t > 1e-18) << 2;
    wrong |= (p * p > 1e-18) << 3;
    return wrong;
}

static own_t *Make(hl_edict_t *e, unsigned kind)
{
    own_t *o = E1(e)->data ? OWN(e) : (own_t *)eng.alloc_private(e, sizeof(own_t));
    o->magic = 0x1234;
    o->kind = kind;
    return o;
}

static void Init(void)
{
    unsigned a[2], b[2], c[2];
    KernelOld(a);
    KernelNew(b);
    KernelSmall(c);
    eng.alert_message(1, "TEST sums %08x %08x\n", a[0], a[1]);
    eng.alert_message(1, "TEST sums %08x %08x\n", b[0], b[1]);
    eng.alert_message(1, "TEST sums %08x %08x\n", c[0], c[1]);
    eng.alert_message(1, "TEST curves %d\n", Curves());
    eng.alert_message(1, "TEST words %s %d %.3f %c %x\n", "one", -2, 3.25, '4', 0x5a);
}

static int Spawn(hl_edict_t *e)
{
    const char *name = (const char *)globals->string_base + E1(e)->classname;
    own_t *o = Make(e, Same(name, "worldspawn") ? WORLD : Same(name, "test_clock") ? CLOCK
		    : Same(name, "test_gate") ? GATE : Same(name, "test_box") ? BOX
		    : Same(name, "test_glass") ? GLASS : OTHER);
    static const float mins[3] = { -4096, -4096, -4096 }, maxs[3] = { 4096, 4096, 4096 };

    if (o->kind == CLOCK)
	E2(e)->nextthink = E2(e)->ltime + globals->time + 0.1f;
    if (o->kind == GATE) {
	E2(e)->solid = 1;	/* a trigger as big as the level */
	eng.set_size(e, mins, maxs);
	eng.set_origin(e, E1(e)->origin);
    }
    if (o->kind == BOX) {
	eng.precache_model("models/test.mdl");
	eng.set_model(e, "models/test.mdl");
	E2(e)->framerate = 1;
	E2(e)->animtime = globals->time;
	eng.set_origin(e, E1(e)->origin);
    }
    if (o->kind == GLASS) {
	eng.set_model(e, "*1");
	E2(e)->rendermode = HL_RENDER_TEXTURE;
	E2(e)->renderamt = 128;
	eng.set_origin(e, E1(e)->origin);
    }
    if (o->kind == CLOCK || o->kind == GATE)
	eng.alert_message(1, "TEST spawn %s \"%s\" at %.0f %.0f %.0f\n", name,
			  (const char *)globals->string_base + E2(e)->message,
			  E1(e)->origin[0], E1(e)->origin[1], E1(e)->origin[2]);
    return 0;
}

static void Think(hl_edict_t *e)
{
    own_t *o = OWN(e);
    if (!o || o->kind != CLOCK)
	return;
    o->thoughts++;
    if (o->thoughts <= 3 || !(o->thoughts % 5))
	eng.alert_message(1, "TEST thought %d on %s\n", o->thoughts,
			  (const char *)globals->string_base + globals->mapname);
    E2(e)->nextthink = globals->time + 0.1f;
}

static void Touch(hl_edict_t *e, hl_edict_t *other)
{
    own_t *o = OWN(e);
    if (!o || o->kind != GATE || !OWN(other) || OWN(other)->kind != PLAYER)
	return;
    if (++o->touched == 1)
	eng.alert_message(1, "TEST touched by the player\n");
    if (o->touched == 30 && E2(e)->message) {
	global_state++;
	OWN(other)->thoughts = 77;
	eng.change_level((const char *)globals->string_base + E2(e)->message, "mark");
    }
}

static void KeyValue(hl_edict_t *e, hl_keyvalue_t *kv)
{
    const char *k = (const char *)kv->key, *v = (const char *)kv->value;
    if (Same(k, "message")) {
	E2(e)->message = eng.alloc_string(v);
	kv->handled = 1;
    } else if (Same(k, "targetname")) {
	E2(e)->targetname = eng.alloc_string(v);
	kv->handled = 1;
    } else if (Same(k, "origin")) {
	int i, n = 0, sign = 1;
	for (i = 0; i < 3; i++) {
	    while (*v == ' ') v++;
	    sign = *v == '-' ? v++, -1 : 1;
	    for (n = 0; *v >= '0' && *v <= '9'; v++)
		n = n * 10 + *v - '0';
	    while (*v && *v != ' ') v++;
	    E1(e)->origin[i] = (float)(n * sign);
	}
	kv->handled = 1;
    }
}

static void PutAgain(hl_edict_t *e)
{
    static const float mins[3] = { -16, -16, -36 }, maxs[3] = { 16, 16, 36 };
    E1(e)->classname = eng.alloc_string("player");
    E2(e)->flags = HL_FL_CLIENT;
    E2(e)->movetype = 3;
    E2(e)->solid = 3;
    E2(e)->health = 100;
    E2(e)->view_ofs[2] = 28;
    eng.set_size(e, mins, maxs);
}

/* Each of the two levels leads to the other, by the landmark */
static void Leads(void)
{
    hl_savedata_t *sd = (hl_savedata_t *)globals->savedata;
    hl_edict_t *mark = eng.find_by_string(0, "targetname", "mark");
    const char *here = (const char *)globals->string_base + globals->mapname;
    if (!sd || !mark || !E1(mark)->classname)
	return;
    sd->connection_count = 1;
    memset(&sd->levels[0], 0, sizeof(sd->levels[0]));
    memcpy(sd->levels[0].mapname, Same(here, "hltest1") ? "hltest2" : "hltest1", 8);
    memcpy(sd->levels[0].landmark, "mark", 5);
    sd->levels[0].ent = (hl_ref_t)mark;
    VectorCopy(E1(mark)->origin, sd->levels[0].origin);
}

/* One entry of the list per entity, and its bytes as they are */
static void Put(hl_savedata_t *sd, const void *p, int n)
{
    if (sd->size + n > sd->buffer_size)
	return;
    memcpy((void *)sd->current, p, n);
    sd->current += n;
    sd->size += n;
}

static void Save(hl_edict_t *e, hl_savedata_t *sd)
{
    hl_entry_t *t = (hl_entry_t *)sd->table + sd->current_index;
    t->location = sd->size;
    t->classname = E1(e)->classname;
    Put(sd, E1(e), sizeof(hl_ent1_t));
    Put(sd, OWN(e), sizeof(own_t));
    t->size = sd->size - t->location;
    t->flags |= OWN(e)->kind == PLAYER ? HL_ENTRY_MOVEABLE : 0;
}

static int Restore(hl_edict_t *e, hl_savedata_t *sd, int global)
{
    hl_ent1_t was;
    own_t mine;
    const char *p = (const char *)sd->current;
    memcpy(&was, p, sizeof(was));
    memcpy(&mine, p + sizeof(was), sizeof(mine));
    if (mine.magic != 0x1234) {
	eng.alert_message(1, "TEST what was saved is not there\n");
	return -1;
    }
    Make(e, mine.kind);
    *OWN(e) = mine;
    VectorAdd(was.origin, sd->landmark_offset, E1(e)->origin);
    eng.set_origin(e, E1(e)->origin);
    if (mine.kind == CLOCK) {
	E2(e)->nextthink = globals->time + 0.1f;
	eng.alert_message(1, "TEST clock back with %d\n", mine.thoughts);
    } else if (mine.kind == GATE || mine.kind == BOX || mine.kind == GLASS)
	Spawn(e);
    else if (mine.kind == PLAYER)
    {
	PutAgain(e);
	VectorCopy(was.v_angle, E1(e)->angles);
	E2(e)->fixangle = 1;
	eng.alert_message(1, "TEST player back with %d, moved %.0f %.0f %.0f\n", mine.thoughts,
			  sd->landmark_offset[0], sd->landmark_offset[1], sd->landmark_offset[2]);
    }
    return 0;
}

static void SaveGlobal(hl_savedata_t *sd) { Put(sd, &global_state, 4); }
static void RestoreGlobal(hl_savedata_t *sd)
{
    global_state = *(int *)sd->current;
    eng.alert_message(1, "TEST global %d\n", global_state);
}
static void ResetGlobal(void) { global_state = 0; }

static int Connect(hl_edict_t *e, const char *n, const char *a, char r[128]) { return 1; }
static void PutInServer(hl_edict_t *e)
{
    hl_edict_t *start = eng.find_by_string(0, "classname", "info_player_start");
    Make(e, PLAYER);
    PutAgain(e);
    if (start && E1(start)->classname)
	eng.set_origin(e, E1(start)->origin);
    E1(e)->angles[1] = 90;
    E2(e)->fixangle = 1;
    eng.alert_message(1, "TEST player at %.0f %.0f\n", E1(e)->origin[0], E1(e)->origin[1]);
}
/* Work for each frame: over a game it comes to more than one call may do
 * (the suite's core is built for that with X86_JUMPS=2000000) */
static void Busy(void)
{
    int i;
    for (i = 0; i < 50000; i++)
	__asm__ volatile("");
}
static int Zero(void) { return 0; }
static const char *Description(void) { return "Test"; }

static void AbsBox(hl_edict_t *e)
{
    int i;
    for (i = 0; i < 3; i++) {
	E2(e)->absmin[i] = E1(e)->origin[i] + E2(e)->mins[i] - 1;
	E2(e)->absmax[i] = E1(e)->origin[i] + E2(e)->maxs[i] + 1;
    }
}

static void Move(hl_playermove_t *pm, int server)
{
    pm->origin[0] += pm->cmd.forwardmove * pm->cmd.msec * 0.0001f;
    pm->velocity[0] = pm->velocity[1] = pm->velocity[2] = 0;
}

static int HullBounds(int hull, float *mins, float *maxs)
{
    mins[0] = mins[1] = -16;
    maxs[0] = maxs[1] = 16;
    mins[2] = hull == 1 ? -18 : -36;
    maxs[2] = -mins[2];
    return hull < 2;
}

/* It has a table of 32 bit pointers, which is what they are here */
static hl_gamefuncs_t game;

EXPORT void __stdcall GiveFnptrsToDll(hl_engine_t *e, hl_globals_t *g)
{
    eng = *e;
    globals = g;
}

EXPORT int GetEntityAPI2(hl_gamefuncs_t *t, int *version)
{
    void **f = (void **)&game;
    size_t i;
    if (*version != HL_API_VERSION)
	return 0;
    for (i = 0; i < sizeof(game) / sizeof(*f); i++)
	f[i] = (void *)Zero;
    game.init = Init;
    game.spawn = Spawn;
    game.think = Think;
    game.touch = Touch;
    game.key_value = KeyValue;
    game.save = Save;
    game.restore = Restore;
    game.set_abs_box = AbsBox;
    game.save_global = SaveGlobal;
    game.restore_global = RestoreGlobal;
    game.reset_global = ResetGlobal;
    game.parms_change_level = Leads;
    game.client_connect = Connect;
    game.client_put_in_server = PutInServer;
    game.start_frame = Busy;
    game.description = Description;
    game.pm_move = Move;
    game.hull_bounds = HullBounds;
    *t = game;
    return 1;
}

/* The makers of the classes */
#define CLASS(name) EXPORT void name(void *v) \
    { Make(eng.ent_by_vars(v), OTHER); }
CLASS(worldspawn)
CLASS(player)
CLASS(info_player_start)
CLASS(test_clock)
CLASS(test_gate)
CLASS(test_box)
CLASS(test_glass)
CLASS(info_landmark)
CLASS(func_door)
CLASS(func_wall)
CLASS(func_button)
CLASS(func_illusionary)
CLASS(light)

int __stdcall DllMain(void *h, unsigned why, void *r) { return 1; }
