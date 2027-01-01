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

enum { OTHER, WORLD, PLAYER, CLOCK, GATE, BOX, GLASS, CAMERA };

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
static int Number(const char *s)
{
    int n = 0;

    while (*s >= '0' && *s <= '9')
	n = n * 10 + *s++ - '0';
    return n;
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
    static hl_cvar_t limits[4];
    static const char *const names[4] = { "mp_teamplay", "mp_fraglimit", "mp_timelimit",
					  "test_many" };
    unsigned a[2], b[2], c[2];
    int i;
    for (i = 0; i < 4; i++) {
	limits[i].name = (hl_ref_t)names[i];
	limits[i].string = (hl_ref_t)"0";
	eng.cvar_register(&limits[i]);
    }
    KernelOld(a);
    KernelNew(b);
    KernelSmall(c);
    eng.alert_message(1, "TEST sums %08x %08x\n", a[0], a[1]);
    eng.alert_message(1, "TEST sums %08x %08x\n", b[0], b[1]);
    eng.alert_message(1, "TEST sums %08x %08x\n", c[0], c[1]);
    eng.alert_message(1, "TEST curves %d\n", Curves());
    eng.alert_message(1, "TEST words %s %d %.3f %c %x\n", "one", -2, 3.25, '4', 0x5a);
}

static int frames, settled = -1;	/* those of the level before there is a player */
static int ruled, moves, crated;
static hl_edict_t *turner, *crate, *speaker;
static int making;
static int beam, smoke;
static int lost;			/* so many more frames: "test_reload" */

static hl_edict_t *Thing(const float *at, int solid, int movetype, const float *mins,
			 const float *maxs)
{
    hl_edict_t *e = eng.create_entity();
    E1(e)->classname = eng.alloc_string("light");
    Make(e, OTHER);
    E2(e)->solid = solid;
    E2(e)->movetype = movetype;
    E2(e)->flags = HL_FL_MONSTER;
    eng.set_size(e, mins, maxs);
    eng.set_origin(e, at);
    return e;
}

/* What the game's own engine answers, where one is easily led astray: seen
 * by running the original beside this.  A bit for each that is wrong. */
static int Rules(hl_edict_t *clock)
{
    static const char *const blood[] = { "violence_hblood", "violence_ablood",
					 "violence_hgibs", "violence_agibs" };
    static const float mins[3] = { -16, -16, 0 }, maxs[3] = { 16, 16, 32 };
    static const float least[3] = { -4, -4, 0 }, most[3] = { 4, 4, 4 };
    hl_edict_t *start = eng.find_by_string(0, "classname", "info_player_start");
    hl_edict_t *many[130], *walker, *wall, *item;
    hl_trace_t tr;
    float at[3], a[3], b[3], was;
    int i, wrong = 0;

    /* more things than fit where a size in C is taken for the library's */
    for (i = 0; i < 130; i++)
	many[i] = eng.create_entity();
    for (i = 0; i < 130; i++)
	wrong |= eng.ent_of_index_all(eng.index_of_edict(many[i])) != many[i]
	    || eng.index_of_edict(many[i]) == 0;
    for (i = 0; i < 130; i++)
	eng.remove_entity(many[i]);
    for (i = 0; i < 4; i++)
	wrong |= (eng.cvar_get_float(blood[i]) == 0) << 1;

    VectorCopy(E1(start)->origin, at);	/* (beside the player) */
    at[0] -= 64;
    at[1] += 64;
    walker = Thing(at, 3, 4, mins, maxs);
    wrong |= (eng.drop_to_floor(walker) != 1) << 2;
    /* a line that never leaves what is solid goes all the way */
    VectorCopy(E1(walker)->origin, a);
    VectorCopy(a, b);
    b[2] -= 200;
    eng.trace_line(a, b, 1, 0, &tr);
    a[2] = tr.endpos[2] - 2;
    b[2] = tr.endpos[2] - 4;
    eng.trace_line(a, b, 1, 0, &tr);
    wrong |= (!tr.allsolid || tr.fraction != 1) << 3;

    /* a step that is only tried is taken all the same */
    was = E1(walker)->origin[0];
    wrong |= (eng.walk_move(walker, 0, 8, 2) != 1 || E1(walker)->origin[0] < was + 7) << 4;
    /* and one that is refused leaves whom it was refused for */
    VectorCopy(E1(walker)->origin, b);
    b[0] += 40;
    wall = Thing(b, 3, 0, mins, maxs);
    globals->trace_ent = 0;
    for (i = 0; i < 6 && eng.walk_move(walker, 0, 8, 2); i++)
	;
    wrong |= (i > 1 || (hl_edict_t *)globals->trace_ent != wall) << 5;

    /* who looks past monsters sees crates, and no monsters */
    VectorCopy(E1(walker)->origin, a);
    a[2] += 16;
    VectorCopy(a, b);
    b[0] += 60;
    eng.trace_line(a, b, 1, walker, &tr);
    wrong |= (tr.fraction != 1) << 6;
    E2(wall)->movetype = HL_MOVE_PUSHSTEP;
    eng.trace_line(a, b, 1, walker, &tr);
    wrong |= ((hl_edict_t *)tr.ent != wall) << 7;
    /* a thing to be picked up lies on them */
    VectorCopy(E1(wall)->origin, b);
    b[2] += 40;
    item = Thing(b, 1, 6, least, most);
    eng.drop_to_floor(item);
    wrong |= (E1(item)->origin[2] < E1(wall)->origin[2] + 32) << 8;
    eng.remove_entity(item);
    eng.remove_entity(wall);

    /* towards a goal is where it is turned to, not where that is */
    VectorCopy(E1(walker)->origin, a);
    VectorCopy(a, b);
    b[0] += 500;
    E2(walker)->ideal_yaw = 180;
    eng.move_to_origin(walker, b, 8, 0);
    wrong |= (E1(walker)->origin[0] > a[0] - 7) << 9;
    eng.remove_entity(walker);
    return wrong;
}

/* And what is only seen a while later */
static int Later(hl_edict_t *clock)
{
    static const float none[3];
    float at[3];
    int i, wrong = 0;

    if (!turner) {
	turner = Thing(none, 0, 7, none, none);
	E1(turner)->avelocity[1] = 90000;
	E2(turner)->nextthink = E2(turner)->ltime + 1000;
	E2(clock)->effects |= 32 | 2;
	/* a crate above the player */
	crate = Thing(none, 2, HL_MOVE_PUSHSTEP, none, none);
	eng.set_model(crate, "*1");
	for (i = 0; i < 3; i++)
	    at[i] = E1(eng.ent_of_index_all(1))->origin[i]
		- (E2(crate)->mins[i] + E2(crate)->maxs[i]) * 0.5f;
	at[2] += 150;
	eng.set_origin(crate, at);
	return 0;
    }
    /* (it is not wound back: the game counts on where it is) */
    wrong |= E1(turner)->angles[1] < 5000;
    wrong |= ((E2(clock)->effects & (32 | 2)) != 0) << 1;
    /* (to him it is its box, not its shape) */
    wrong |= (crated != 1) << 2;
    eng.remove_entity(crate);
    eng.remove_entity(turner);
    crate = turner = 0;
    return wrong;
}

/* "test_paths": the ways through the level, as a game library has them from
 * a file, or makes them in one think if there is none: too long a work for a
 * frame, and it is asked for things of the engine's all the while */
#define PATH_STEPS 8000000
#define PATH_FILE  "maps/graphs/hltest1.nod"

static void Paths(hl_edict_t *clock)
{
    unsigned x = 1;
    DWORD done;
    int i, size = 0, inside = 0;
    const unsigned *kept = (const unsigned *)eng.load_file(PATH_FILE, &size);
    HANDLE f;

    if (kept) {
	eng.alert_message(1, "TEST paths kept %d %08x\n", size, kept[1]);
	eng.free_file((void *)kept);
	return;
    }
    if (!clock) {
	making = 1;
	return;
    }
    making = 0;
    for (i = 0; i < PATH_STEPS; i++) {
	x = x * 1103515245u + 12345u;
	__asm__ volatile("" : "+r"(x));
	if (!(i % 100000))
	    inside += eng.point_contents(E1(eng.ent_of_index_all(1))->origin);
    }
    eng.alert_message(1, "TEST paths made %08x %d\n", x, inside);
    f = CreateFileA("valve/" PATH_FILE, 0x40000000, 0, 0, 2, 0x80, 0);
    i = 16;
    WriteFile(f, &i, 4, &done, 0);
    WriteFile(f, &x, 4, &done, 0);
    CloseHandle(f);
}

static int Spawn(hl_edict_t *e)
{
    const char *name = (const char *)globals->string_base + E1(e)->classname;
    own_t *o = Make(e, Same(name, "worldspawn") ? WORLD : Same(name, "test_clock") ? CLOCK
		    : Same(name, "test_gate") ? GATE : Same(name, "test_box") ? BOX
		    : Same(name, "test_glass") ? GLASS
		    : Same(name, "trigger_camera") ? CAMERA : OTHER);
    static const float mins[3] = { -4096, -4096, -4096 }, maxs[3] = { 4096, 4096, 4096 };

    if (o->kind == CLOCK || o->kind == CAMERA)
	E2(e)->nextthink = E2(e)->ltime + globals->time + 0.1f;
    if (o->kind == GATE) {
	E2(e)->solid = 1;	/* a trigger as big as the level */
	eng.set_size(e, mins, maxs);
	eng.set_origin(e, E1(e)->origin);
    }
    if (o->kind == BOX) {
	eng.precache_model("models/test.mdl");
	eng.set_model(e, "models/test.mdl");
	eng.alert_message(1, "TEST bodies %d\n",
			  eng.model_frames(eng.model_index("models/test.mdl")));
	eng.precache_sound("test.wav");
	eng.precache_sound("loop.wav");
	eng.precache_sound("tick.wav");
	speaker = e;
	E2(e)->framerate = 1;
	E2(e)->animtime = globals->time;
	eng.set_origin(e, E1(e)->origin);
    }
    if (o->kind == WORLD) {
	lost = 0;
	beam = eng.precache_model("sprites/beam.spr");
	smoke = eng.precache_model("sprites/smoke.spr");
	eng.precache_model("models/gun.mdl");
	/* (many levels have more models between them than any has) */
	if (eng.cvar_get_float("test_many") > 0) {
	    static char many[300][16];
	    const char *level = (const char *)globals->string_base + globals->mapname;
	    int i;
	    for (i = 0; i < 300; i++) {
		char *n = many[i];
		n[0] = 'm', n[1] = '/', n[2] = level[6], n[3] = (char)('0' + i / 100);
		n[4] = (char)('0' + i / 10 % 10), n[5] = (char)('0' + i % 10);
		n[6] = '.', n[7] = 'm', n[8] = 'd', n[9] = 'l', n[10] = 0;
		eng.precache_model(n);
	    }
	}
	/* (one there is not, as theirs do, and in one level only) */
	if (Same((const char *)globals->string_base + globals->mapname, "hltest2"))
	    eng.precache_model("models/none.mdl");
	/* (the same as ever, as their levels write them) */
	eng.precache_model("MODELS/Test.mdl");
	eng.precache_model("/models//test.MDL");
	eng.precache_sound("/Test.wav");
	eng.precache_sound(".\\test.wav" + 1);
	speaker = 0;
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
    if (o && o->kind == CAMERA) {	/* takes hold of the player, unasked */
	((volatile own_t *)OWN(eng.ent_of_index_all(1)))->touched++;
	return;
    }
    if (!o || o->kind != CLOCK)
	return;
    o->thoughts++;
    if (making)
	Paths(e);
    if (o->thoughts <= 3 || !(o->thoughts % 5))
	eng.alert_message(1, "TEST thought %d on %s\n", o->thoughts,
			  (const char *)globals->string_base + globals->mapname);
    if (settled >= 0 && o->thoughts > 20 && !ruled) {
	eng.alert_message(1, "TEST rules %x\n", Rules(e));
	Later(e);
	ruled = 1;
    } else if (ruled == 1 && turner) {
	eng.alert_message(1, "TEST later %x\n", Later(e));
	ruled = 2;
    }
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

static int again;		/* he is to be told that he begins */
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
	again = 1;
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
    if (settled < 0) {
	settled = frames;
	eng.alert_message(1, "TEST settled in %d, told %d\n", settled,
			  (int)(globals->frametime * 1000));
    }
    Make(e, PLAYER);
    PutAgain(e);
    if (start && E1(start)->classname)
	eng.set_origin(e, E1(start)->origin);
    E1(e)->angles[1] = 90;
    E2(e)->fixangle = 1;
    eng.alert_message(1, "TEST player at %.0f %.0f\n", E1(e)->origin[0], E1(e)->origin[1]);
}
/* "test_show": what a player has and is told, in messages.  (The pictures
 * for it are those of halflife_level.py, tools/hud_check.py knows where.) */
static void Tell(const char *name, const char *text, int bytes, const int *b)
{
    static struct { const char *name; int number; } told[16];
    int i;
    for (i = 0; told[i].name && !Same(told[i].name, name); i++)
	;
    if (!told[i].name) {
	told[i].name = name;
	told[i].number = eng.reg_user_msg(name, -1);
    }
    eng.message_begin(1, told[i].number, 0, eng.ent_of_index_all(1));
    if (text)
	eng.write_string(text);
    for (i = 0; i < bytes; i++)
	eng.write_byte(b[i]);
    eng.message_end();
}
/* "test_mark": something is left on the wall before him, above the way on */
static void Mark(hl_edict_t *e)
{
    hl_trace_t tr;
    float a[3], b[3];
    int i;
    VectorCopy(E1(e)->origin, a);
    a[2] += 28;
    VectorCopy(a, b);
    b[1] += 4000;
    b[2] += 1880;
    eng.trace_line(a, b, 1, e, &tr);
    eng.message_begin(0, 23, 0, 0);
    eng.write_byte(116);
    for (i = 0; i < 3; i++)
	eng.write_coord(tr.endpos[i]);
    eng.write_byte(eng.decal_index("{mark"));
    eng.message_end();
}
/* "test_pane <yaw> <look> [model]": a door before him, turned about its middle; to
 * be seen through (2) with something left on it, or not (0) */
static void Pane(hl_edict_t *e, int yaw, int look, const char *which)
{
    const float s = yaw == 90, c = yaw == 0;	/* (these two there are) */
    hl_trace_t tr;
    float a[3], b[3], half[3];
    int i, k;
    for (i = 1; i < 1000; i++) {
	hl_edict_t *o = eng.ent_of_index_all(i);
	if (!o || o->isfree || !OWN(o) || OWN(o)->kind != GLASS)
	    continue;
	eng.set_model(o, which);
	for (k = 0; k < 3; k++)
	    half[k] = (E2(o)->mins[k] + E2(o)->maxs[k]) / 2;
	a[0] = E1(e)->origin[0] - (c * half[0] - s * half[1]);
	a[1] = E1(e)->origin[1] + 140 - (s * half[0] + c * half[1]);
	a[2] = E1(e)->origin[2] + 40 - half[2];
	E1(o)->angles[1] = (float)yaw;
	E2(o)->rendermode = look;
	E2(o)->solid = 4;
	E2(o)->movetype = 7;
	eng.set_origin(o, a);
	if (!look)
	    continue;
	VectorCopy(E1(e)->origin, a);
	a[2] += 28;
	VectorCopy(a, b);
	b[1] += 400;
	eng.trace_line(a, b, 0, e, &tr);
	eng.message_begin(0, 23, 0, 0);
	eng.write_byte(104);
	for (k = 0; k < 3; k++)
	    eng.write_coord(tr.endpos[k]);
	eng.write_byte(eng.decal_index("{mark"));
	eng.write_short(i);
	eng.message_end();
    }
}
/* "test_beam": a straight one across the view, for ten seconds */
static void Beam(hl_edict_t *e)
{
    static const int rest[] = { 0, 0, 100, 60, 0, 0, 200, 0, 255, 0 };
    int i;
    eng.message_begin(0, 23, 0, 0);
    eng.write_byte(0);
    for (i = 0; i < 6; i++)
	eng.write_coord(E1(e)->origin[i % 3] + (i % 3 == 2 ? 28 : i % 3 ? 100 : i ? 60 : -60));
    eng.write_short(beam);
    for (i = 0; i < 10; i++)
	eng.write_byte(rest[i]);
    eng.message_end();
}
/* "test_bolts": crooked ones, one behind the other: some of their faces are
 * seen from next to the side */
static void Bolts(hl_edict_t *e)
{
    static const int rest[] = { 0, 0, 100, 40, 200, 200, 120, 60, 200, 0 };
    int i, j;
    for (j = 0; j < 12; j++) {
	eng.message_begin(0, 23, 0, 0);
	eng.write_byte(0);
	for (i = 0; i < 6; i++)
	    eng.write_coord(E1(e)->origin[i % 3] + (i % 3 == 2 ? 28 + j * 2 - 12
			: i % 3 ? 60 + j * 8 + (i > 2 ? j * 12 : 0) : i ? 90 : -90));
	eng.write_short(beam);
	for (i = 0; i < 10; i++)
	    eng.write_byte(rest[i]);
	eng.message_end();
    }
}
/* "test_laser": the same as an entity, which counts its pictures past the last */
static void Laser(hl_edict_t *e)
{
    static const float none[3];
    hl_edict_t *b = Thing(E1(e)->origin, 0, 0, none, none);
    int i;
    eng.set_model(b, "sprites/beam.spr");
    for (i = 0; i < 3; i++) {
	E1(b)->origin[i] = E1(e)->origin[i] + (i == 2 ? 28 : i ? 100 : -60);
	E1(b)->angles[i] = E1(e)->origin[i] + (i == 2 ? 28 : i ? 100 : 60);
    }
    E2(b)->flags |= HL_FL_CUSTOMENTITY;
    E2(b)->rendercolor[1] = 255;
    E2(b)->renderamt = 200;
    E2(b)->scale = 60;
    E2(b)->frame = 3;
}
/* "test_glow": lights all around his very eye, too near to be seen: their
 * corners come out beside the picture, as a number has only so many places */
static void Glow(hl_edict_t *e)
{
    static const float none[3];
    int i, j;
    for (j = 0; j < 125; j++) {
	const int step[3] = { j % 5 - 2, j / 5 % 5 - 2, j / 25 - 2 };
	hl_edict_t *b;
	float at[3];
	for (i = 0; i < 3; i++)
	    at[i] = E1(e)->origin[i] + E2(e)->view_ofs[i] + 0.03125f + 0.008f * step[i];
	b = Thing(at, 0, 0, none, none);
	eng.set_model(b, "sprites/beam.spr");
	E2(b)->rendermode = HL_RENDER_ADD;
	E2(b)->renderamt = 255;
	E2(b)->scale = 1;
    }
}
/* What flies about for a while, in front of him.  "test_smoke": what an
 * explosion leaves; "test_shell": one that falls; "test_broken": a pane;
 * "test_bubbles": two, that rise */
static void Pieces(hl_edict_t *e, int type)
{
    static const float add[] = { -32, 130, 0, 32, 180, 40 }, front[] = { 0, 90, -2 };
    int i;
    eng.message_begin(0, 23, 0, 0);
    eng.write_byte(type);
    for (i = 0; i < (type == 113 ? 6 : 3); i++)
	eng.write_coord(E1(e)->origin[i % 3] + (type == 113 ? add[i] : type == 5 ? front[i]
							: i ? i == 1 ? 120 : 16 : 0));
    if (type == 5) {
	eng.write_short(smoke);
	eng.write_byte(8);
	eng.write_byte(1);
    } else if (type == 113) {
	eng.write_coord(120);
	eng.write_short(smoke);
	eng.write_byte(8);
	eng.write_coord(40);
    } else {
	for (i = 0; i < 3; i++)
	    eng.write_coord(type == 108 ? 16 : i == 2 ? 100 : 0);
	for (i = 0; type == 108 && i < 3; i++)
	    eng.write_coord(0);
	eng.write_byte(type == 108 ? 4 : 0);
	eng.write_short(eng.model_index("models/test.mdl"));
	eng.write_byte(type == 108 ? 3 : 1);
	eng.write_byte(15);
	if (type == 108)
	    eng.write_byte(1);
    }
    eng.message_end();
}
static void Command(hl_edict_t *e)
{
    static const int weapon[] = { 2, 90, 255, 255, 1, 1, 2, 0 }, current[] = { 1, 2, 30 };
    static const int ammo[] = { 2, 45 }, armor[] = { 50, 0 }, health[] = { 73 };
    static const int two[] = { 2 };
    /* ten of harm by fire, from far in front */
    int harm[] = { 0, 10, 8, 0, 0, 0, 0, 0, 0, 0, 0, 0 }, lamp[] = { 1, 100 };
    int far_y = (int)(E1(e)->origin[1] + 400) * 8, x = (int)E1(e)->origin[0] * 8;
    if (Same(eng.cmd_argv(0), "test_mark")) {
	Mark(e);
	return;
    }
    if (Same(eng.cmd_argv(0), "test_reload")) {	/* as theirs, of one who died */
	lost = 100;
	return;
    }
    /* test_room <kind>: how it sounds where he is */
    if (Same(eng.cmd_argv(0), "test_room")) {
	eng.message_begin(1, 37, 0, e);
	eng.write_short(Number(eng.cmd_argv(1)));
	eng.message_end();
	return;
    }
    if (Same(eng.cmd_argv(0), "test_unlit")) {	/* the lights go out */
	eng.light_style(0, "a");
	return;
    }
    /* test_lit <type>: a red light in front of him for a second (27), or one
     * that only models are lit by (28); test_streaks; test_quake: the view
     * shakes for a second; test_aim <pitch> <yaw>: he is helped to aim */
    if (Same(eng.cmd_argv(0), "test_lit")) {
	const int type = Number(eng.cmd_argv(1));
	eng.message_begin(0, 23, 0, 0);
	eng.write_byte(type);
	if (type == 28)
	    eng.write_short(1);
	eng.write_coord(E1(e)->origin[0]);
	eng.write_coord(E1(e)->origin[1] + 90);
	eng.write_coord(E1(e)->origin[2]);
	if (type == 28)
	    eng.write_coord(250);
	else
	    eng.write_byte(25);
	eng.write_byte(255);
	eng.write_byte(0);
	eng.write_byte(0);
	eng.write_byte(10);
	if (type == 28)
	    eng.write_coord(0);
	else
	    eng.write_byte(0);
	eng.message_end();
	return;
    }
    /* the door and the gate go by, 64 in a second (hltest5); the boxes are of
     * light, or about to burst; blood */
    if (Same(eng.cmd_argv(0), "test_belt") || Same(eng.cmd_argv(0), "test_holo")
	|| Same(eng.cmd_argv(0), "test_swell")) {
	const int belt = Same(eng.cmd_argv(0), "test_belt");
	int i;
	for (i = 1; i < 1000; i++) {
	    hl_edict_t *o = eng.ent_of_index_all(i);
	    if (!o || o->isfree)
		continue;
	    if (belt && E2(o)->solid != 3) {
		E2(o)->rendercolor[0] = 0;
		E2(o)->rendercolor[1] = 64 * 16 >> 8;
		E2(o)->rendercolor[2] = 0;
	    } else if (!belt && E2(o)->modelindex == eng.model_index("models/test.mdl")) {
		if (Same(eng.cmd_argv(0), "test_swell")) {
		    E2(o)->renderfx = 18;
		    E2(o)->animtime = globals->time;
		    continue;
		}
		E2(o)->rendermode = 5;
		E2(o)->renderamt = 200;
	    }
	}
	return;
    }
    if (Same(eng.cmd_argv(0), "test_pane")) {
	Pane(e, Number(eng.cmd_argv(1)), Number(eng.cmd_argv(2)),
	     eng.cmd_argc() > 3 ? eng.cmd_argv(3) : "*2");
	return;
    }
    /* the glass is the level's sign (halflife_level.py), where that is */
    if (Same(eng.cmd_argv(0), "test_sign")) {
	static const float at[3];
	int i;
	for (i = 1; i < 1000; i++) {
	    hl_edict_t *o = eng.ent_of_index_all(i);
	    if (!o || o->isfree || !OWN(o) || OWN(o)->kind != GLASS)
		continue;
	    eng.set_model(o, "*55");
	    E2(o)->rendermode = 0;
	    E2(o)->solid = 0;
	    eng.set_origin(o, at);
	}
	return;
    }
    /* the glass is water */
    if (Same(eng.cmd_argv(0), "test_water")) {
	int i;
	for (i = 1; i < 1000; i++) {
	    hl_edict_t *o = eng.ent_of_index_all(i);
	    if (!o || o->isfree || !OWN(o) || OWN(o)->kind != GLASS)
		continue;
	    E2(o)->solid = 0;
	    E2(o)->skin = -3;
	    eng.set_origin(o, E1(o)->origin);
	}
	return;
    }
    if (Same(eng.cmd_argv(0), "test_blood")) {
	eng.message_begin(0, 23, 0, 0);
	eng.write_byte(115);
	eng.write_coord(E1(e)->origin[0]);
	eng.write_coord(E1(e)->origin[1] + 80);
	eng.write_coord(E1(e)->origin[2] + 30);
	eng.write_short(smoke);
	eng.write_short(smoke);
	eng.write_byte(247);
	eng.write_byte(16);
	eng.message_end();
	return;
    }
    /* a gun that comes close to the eye */
    if (Same(eng.cmd_argv(0), "test_gun")) {
	E2(e)->viewmodel = eng.alloc_string("models/gun.mdl");
	return;
    }
    if (Same(eng.cmd_argv(0), "test_shoot")) {
	eng.message_begin(1, 35, 0, e);
	eng.write_byte(0);
	eng.write_byte(0);
	eng.message_end();
	return;
    }
    if (Same(eng.cmd_argv(0), "test_streaks")) {
	eng.message_begin(0, 23, 0, 0);
	eng.write_byte(25);
	eng.write_coord(E1(e)->origin[0]);
	eng.write_coord(E1(e)->origin[1] + 100);
	eng.write_coord(E1(e)->origin[2] + 20);
	eng.write_coord(0);
	eng.write_coord(0);
	eng.write_coord(1);
	eng.write_byte(0);
	eng.write_short(60);
	eng.write_short(150);
	eng.write_short(100);
	eng.message_end();
	return;
    }
    if (Same(eng.cmd_argv(0), "test_quake")) {
	/* (sixteen as far as can be, for a second, so often in it) */
	int shake[6];
	shake[0] = shake[1] = 255;
	shake[2] = 0, shake[3] = 16;
	shake[4] = 0, shake[5] = Number(eng.cmd_argv(1));
	Tell("ScreenShake", 0, 6, shake);
	return;
    }
    if (Same(eng.cmd_argv(0), "test_aim")) {
	eng.crosshair_angle(e, (float)Number(eng.cmd_argv(1)), (float)Number(eng.cmd_argv(2)));
	return;
    }
    if (Same(eng.cmd_argv(0), "test_smoke")) {
	Pieces(e, 5);
	return;
    }
    if (Same(eng.cmd_argv(0), "test_shell")) {
	Pieces(e, 106);
	return;
    }
    if (Same(eng.cmd_argv(0), "test_broken")) {
	Pieces(e, 108);
	return;
    }
    if (Same(eng.cmd_argv(0), "test_bubbles")) {
	Pieces(e, 113);
	return;
    }
    if (Same(eng.cmd_argv(0), "test_beam")) {
	Beam(e);
	return;
    }
    if (Same(eng.cmd_argv(0), "test_bolts")) {
	Bolts(e);
	return;
    }
    if (Same(eng.cmd_argv(0), "test_laser")) {
	Laser(e);
	return;
    }
    if (Same(eng.cmd_argv(0), "test_glow")) {
	Glow(e);
	return;
    }
    if (Same(eng.cmd_argv(0), "test_paths")) {
	Paths(0);
	return;
    }
    if (Same(eng.cmd_argv(0), "test_autosave")) {
	eng.server_command("autosave\n");
	return;
    }
    if (Same(eng.cmd_argv(0), "test_panes")) {	/* what is seen through what is seen through */
	int i;
	for (i = 0; i < 4; i++) {
	    float at[3];
	    hl_edict_t *b;
	    at[0] = i * 14 + 290;
	    at[1] = i * 120 - 740;
	    at[2] = 36;
	    b = Thing(at, 0, 0, at, at);
	    eng.set_model(b, "*1");
	    E2(b)->rendermode = HL_RENDER_TEXTURE;
	    E2(b)->renderamt = 128;
	    eng.set_origin(b, at);
	}
	return;
    }
    if (Same(eng.cmd_argv(0), "test_look")) {	/* from somewhere else, as in a scene */
	static const float none[3];
	float at[3];
	VectorCopy(E1(e)->origin, at);
	at[2] += 80;
	eng.set_view(e, Thing(at, 0, 0, none, none));
	return;
    }
    if (Same(eng.cmd_argv(0), "test_lost")) {	/* he falls, and the level asks for one */
	static const float none[3];
	hl_edict_t *b = Thing(none, 0, 0, none, none);
	E1(b)->classname = eng.alloc_string("player_loadsaved");
	E2(b)->nextthink = globals->time + 5;
	eng.server_command("autosave\n");
	return;
    }
    if (Same(eng.cmd_argv(0), "test_end")) {
	eng.end_section("oem_end_credits");
	return;
    }
    if (Same(eng.cmd_argv(0), "test_seen")) {	/* (nobody is told of a thing without a model) */
	eng.set_model(e, "*1");
	return;
    }
    if (Same(eng.cmd_argv(0), "test_tell")) {
	eng.client_printf(e, 0, "TEST told him\n");
	return;
    }
    if (Same(eng.cmd_argv(0), "test_say")) {
	if (speaker)
	    eng.emit_sound(speaker, 2, "test.wav", 1, 0.8f, 0, 100);
	return;
    }
    /* test_snd <who> <channel> <file> <volume> <attenuation> <flags> <pitch>,
     * of the box or (0) of the level where the player is; in a hundred */
    if (Same(eng.cmd_argv(0), "test_snd")) {
	if (!Number(eng.cmd_argv(1)))
	    eng.emit_ambient(0, E1(e)->origin, eng.cmd_argv(3), Number(eng.cmd_argv(4)) * 0.01f,
			     Number(eng.cmd_argv(5)) * 0.01f, Number(eng.cmd_argv(6)),
			     Number(eng.cmd_argv(7)));
	else if (speaker)
	    eng.emit_sound(speaker, Number(eng.cmd_argv(2)), eng.cmd_argv(3),
			   Number(eng.cmd_argv(4)) * 0.01f, Number(eng.cmd_argv(5)) * 0.01f,
			   Number(eng.cmd_argv(6)), Number(eng.cmd_argv(7)));
	return;
    }
    /* test_fade: to red, for good */
    if (Same(eng.cmd_argv(0), "test_fade")) {
	static const int fade[10] = { 0, 16, 0, 16, 5, 0, 200, 0, 0, 150 };
	Tell("ScreenFade", 0, 10, fade);
	return;
    }
    /* test_dark: the same to black at once, and the game's name on it */
    if (Same(eng.cmd_argv(0), "test_dark")) {
	static const int fade[10] = { 0, 16, 0, 16, 5, 0, 0, 0, 0, 255 };
	static const int none[1] = { 0 };
	Tell("ScreenFade", 0, 10, fade);
	Tell("GameTitle", 0, 1, none);
	return;
    }
    /* test_away <how far>: the box goes there */
    if (Same(eng.cmd_argv(0), "test_away")) {
	if (speaker) {
	    float at[3];
	    at[0] = E1(e)->origin[0] + (float)Number(eng.cmd_argv(1));
	    at[1] = E1(e)->origin[1];
	    at[2] = E1(e)->origin[2];
	    eng.set_origin(speaker, at);
	}
	return;
    }
    if (!Same(eng.cmd_argv(0), "test_show"))
	return;
    harm[6] = x & 255, harm[7] = x >> 8 & 255;
    harm[8] = far_y & 255, harm[9] = far_y >> 8 & 255;
    E2(e)->weapons = (int)0x80000004;
    E2(e)->health = 73;
    Tell("WeaponList", "weapon_test", 8, weapon);
    Tell("Health", 0, 1, health);
    Tell("Battery", 0, 2, armor);
    Tell("AmmoX", 0, 2, ammo);
    Tell("CurWeapon", 0, 3, current);
    Tell("WeapPickup", 0, 1, two);
    Tell("Flashlight", 0, 2, lamp);
    Tell("Damage", 0, 12, harm);
    Tell("Train", 0, 1, two);
    Tell("HudText", "TESTTITLE", 0, 0);
}
/* Work for each frame: over a game it comes to more than one call may do
 * (the suite's core is built for that with X86_JUMPS=2000000) */
static void Busy(void)
{
    static const int none[1] = { 0 };
    int i;
    frames++;
    if (lost > 0 && lost--)
	eng.server_command("reload\n");
    if (again)
	Tell("ResetHUD", 0, 1, none);
    again = 0;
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
    if (E1(e)->angles[1] && E2(e)->solid == 4)	/* (all it may reach, turned) */
	for (i = 0; i < 3; i++) {
	    E2(e)->absmin[i] = E1(e)->origin[i] - 1200;
	    E2(e)->absmax[i] = E1(e)->origin[i] + 1200;
	}
}

static void Move(hl_playermove_t *pm, int server)
{
    int i;

    /* (what he stood on is still there the next time) */
    if (++moves == 2)
	eng.alert_message(1, "TEST stands on %d\n", pm->onground);
    pm->onground = 0;
    if (crate)
	for (i = 1; i < pm->numphysent; i++)
	    if (pm->physents[i].solid == 2)
		crated |= pm->physents[i].model ? 2 : 1;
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

/* As he begins to shoot: where the first player is for it */
static void Shoot(hl_edict_t *e)
{
    static int was[33];
    const int n = eng.index_of_edict(e), now = E2(e)->button & 1;
    if (now && !was[n & 31])
	eng.alert_message(1, "TEST shot by %d: 1 is at %.2f\n", n,
			  E1(eng.ent_of_index_all(1))->origin[0]);
    was[n & 31] = now;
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
    game.client_command = Command;
    game.player_postthink = Shoot;
    game.start_frame = Busy;
    game.description = Description;
    game.pm_move = Move;
    game.hull_bounds = HullBounds;
#ifdef HOLE
    f[HOLE] = 0;
#endif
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
CLASS(trigger_camera)
CLASS(func_door)
CLASS(func_wall)
CLASS(func_button)
CLASS(func_illusionary)
CLASS(light)

int __stdcall DllMain(void *h, unsigned why, void *r) { return 1; }
