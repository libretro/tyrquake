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
/* hl_client.c -- what is seen, heard and pressed in Half-Life
 *
 * In Half-Life this is a second library (client.dll).  Here it is ours, and
 * smaller: the server's entities are put before the renderer as they are,
 * its messages become numbers on the screen, and what a gun does to eyes
 * and ears is in one table.
 */

#include <ctype.h>
#include <math.h>
#include <stdlib.h>
#include <string.h>

#include <compat/posix_string.h>

#include "compat/strl.h"

#include "quakedef.h"
#include "bgmusic.h"
#include "client.h"
#include "cmd.h"
#include "common.h"
#include "console.h"
#include "draw.h"
#include "hl_local.h"
#include "host.h"
#include "keys.h"
#include "screen.h"
#include "sound.h"
#include "sys.h"
#include "view.h"

#define HL_SPRITES  96		/* flashes and smoke, that come and go */
#define HL_SPEAKERS 16
#define HL_WORDS    24
#define HL_WEAPONS  32

extern qboolean scr_drawloading;

static hl_look_t hl_looks[HL_EDICTS];
static struct { int serial, model, sequence; float frame, eventframe; } hl_seen[HL_EDICTS];
static hl_look_t hl_viewlook;
static int hl_viewseq;
static float hl_viewstart, hl_viewevent;

typedef struct {
    model_t *model;		/* NULL: free */
    vec3_t org, vel;
    float start, die, rate, scale;
    int frame, alpha, mode;
    byte color[3];
} hl_sprite_t;
static hl_sprite_t hl_sprites[HL_SPRITES];
static entity_t hl_spriteents[HL_SPRITES];
static hl_look_t hl_spritelooks[HL_SPRITES];

/* What the player has, as the game's messages tell */
typedef struct { char name[32]; int slot, pos, ammo1, ammo2, max1; } hl_weapon_t;
static hl_weapon_t hl_weapons[HL_WEAPONS];
static int hl_ammo[32];
static struct {
    int health, battery, weapon, clip, flashlight, flashbat, hidden, fov;
    float weaponshown;
    char pick[32];
    float damage;
    float shake, shaketime, shakeamp;
    struct { float start, end, hold; int flags; byte color[4]; } fade;
} hl_hud;

static int hl_duck, hl_attack2, hl_reload;
static char hl_msgnames[256][32];
static char *hl_titles, *hl_sentences;

/*
===============================================================================

KEYS

===============================================================================
*/
static void HL_DuckDown_f(void) { hl_duck = 3; }
static void HL_DuckUp_f(void) { hl_duck &= 2; }
static void HL_Attack2Down_f(void) { hl_attack2 = 3; }
static void HL_Attack2Up_f(void) { hl_attack2 &= 2; }
static void HL_ReloadDown_f(void) { hl_reload = 3; }
static void HL_ReloadUp_f(void) { hl_reload &= 2; }

static qboolean
HL_HasWeapon(int id)
{
    return hl_weapons[id].name[0] && (EV2(HL_PLAYER)->weapons & (1u << id));
}

static void
HL_Tell(const char *command)
{
    char line[64];

    strlcpy(line, command, sizeof(line));
    Cmd_ExecuteString(line, src_command);
}

static void
HL_Select(int id)
{
    if (id < 0)
	return;
    strlcpy(hl_hud.pick, hl_weapons[id].name, sizeof(hl_hud.pick));
    hl_hud.weaponshown = 1.5f;
    HL_Tell(hl_weapons[id].name);
}

/* The next weapon of a slot, or of all, before or after the one there is */
static int
HL_NextWeapon(int slot, int dir)
{
    int i, best = -1, first = -1;
    const hl_weapon_t *now = &hl_weapons[hl_hud.weapon & 31];
    const int at = now->name[0] ? now->slot * 16 + now->pos : -1;
    int bestplace = 0, firstplace = 0;

    for (i = 0; i < HL_WEAPONS; i++) {
	const int place = (hl_weapons[i].slot * 16 + hl_weapons[i].pos) * dir;
	if (!HL_HasWeapon(i) || (slot >= 0 && hl_weapons[i].slot != slot))
	    continue;
	if (first < 0 || place < firstplace) {
	    first = i;
	    firstplace = place;
	}
	if (place > at * dir && (best < 0 || place < bestplace)) {
	    best = i;
	    bestplace = place;
	}
    }
    return best >= 0 ? best : first;
}

static void HL_InvNext_f(void) { if (hls.active) HL_Select(HL_NextWeapon(-1, 1)); }
static void HL_InvPrev_f(void) { if (hls.active) HL_Select(HL_NextWeapon(-1, -1)); }

void
HL_ClientInit(void)
{
    Cmd_AddCommand("+duck", HL_DuckDown_f);
    Cmd_AddCommand("-duck", HL_DuckUp_f);
    Cmd_AddCommand("+attack2", HL_Attack2Down_f);
    Cmd_AddCommand("-attack2", HL_Attack2Up_f);
    Cmd_AddCommand("+reload", HL_ReloadDown_f);
    Cmd_AddCommand("-reload", HL_ReloadUp_f);
    Cmd_AddCommand("invnext", HL_InvNext_f);
    Cmd_AddCommand("invprev", HL_InvPrev_f);
}

void
HL_ClientMove(hl_usercmd_t *cmd, int msec)
{
    usercmd_t q;
    int impulse;

    memset(cmd, 0, sizeof(*cmd));
    memset(&q, 0, sizeof(q));
    CL_BaseMove(&q);
    IN_Move(&q);
    cl.cmd = q;
    cmd->msec = (byte)(msec > 250 ? 250 : msec < 0 ? 0 : msec);
    cmd->lerp_msec = 0;
    VectorCopy(cl.viewangles, cmd->viewangles);
    cmd->forwardmove = q.forwardmove;
    cmd->sidemove = q.sidemove;
    cmd->upmove = q.upmove;
    cmd->lightlevel = (byte)qclamp(R_LightPoint(cl_entities[1].origin), 0, 255);

    if (in_attack.state & 3)
	cmd->buttons |= HL_IN_ATTACK;
    if (in_jump.state & 3)
	cmd->buttons |= HL_IN_JUMP;
    if (in_use.state & 3)
	cmd->buttons |= HL_IN_USE;
    in_attack.state &= ~2;
    in_jump.state &= ~2;
    in_use.state &= ~2;
    if (hl_duck || q.upmove < 0)
	cmd->buttons |= HL_IN_DUCK;
    if (hl_attack2)
	cmd->buttons |= HL_IN_ATTACK2;
    if (hl_reload)
	cmd->buttons |= HL_IN_RELOAD;
    /* (one pressed and let go between two frames was pressed for one) */
    hl_duck &= 1;
    hl_attack2 &= 1;
    hl_reload &= 1;
    if (q.forwardmove > 0)
	cmd->buttons |= HL_IN_FORWARD;
    if (q.forwardmove < 0)
	cmd->buttons |= HL_IN_BACK;
    if (q.sidemove < 0)
	cmd->buttons |= HL_IN_MOVELEFT;
    if (q.sidemove > 0)
	cmd->buttons |= HL_IN_MOVERIGHT;

    /* Quake's numbers for the weapons do for Half-Life's too */
    impulse = in_impulse;
    in_impulse = 0;
    if (impulse >= 1 && impulse <= 8)
	HL_Select(HL_NextWeapon(impulse - 1 > 4 ? 4 : impulse - 1, 1));
    else if (impulse == 10)
	HL_Select(HL_NextWeapon(-1, 1));
    else if (impulse == 12)
	HL_Select(HL_NextWeapon(-1, -1));
    else
	cmd->impulse = (byte)impulse;
}

/*
===============================================================================

SOUND

===============================================================================
*/
/* Somebody saying a sentence: one sound after the other */
typedef struct {
    int ent, channel;
    char words[HL_WORDS][40];
    int count, next;
    float wait, volume, attenuation;
    vec3_t org;
} hl_speaker_t;
static hl_speaker_t hl_speakers[HL_SPEAKERS];

void
HL_ClientPrecacheSound(const char *name)
{
    if (*name == '*')
	name++;
    S_PrecacheSound(name);
}

static float
HL_SoundLength(const char *name)
{
    sfx_t *sfx = S_PrecacheSound(name);

    if (!sfx || !S_LoadSound(sfx) || snd_speed <= 0)
	return 0;
    return (float)sfx->length / (float)snd_speed;
}

unsigned
HL_ClientWaveLength(const char *name)
{
    if (!strncmp(name, "sound/", 6))
	name += 6;
    return (unsigned)(HL_SoundLength(name) * 1000.0f);
}

/* A line of sentences.txt by its name or its number, or NULL */
static const char *
HL_FindSentence(const char *name, char *out, size_t size)
{
    const char *p = hl_sentences;
    const int number = isdigit((unsigned char)*name) ? atoi(name) : -1;
    int i = 0;

    while (p && *p) {
	const char *end = strchr(p, '\n');
	const char *s = p, *n;
	size_t len = end ? (size_t)(end - p) : strlen(p);
	p = end ? end + 1 : NULL;
	while (len && isspace((unsigned char)*s)) {
	    s++;
	    len--;
	}
	if (!len || *s == '/')
	    continue;
	for (n = s; n < s + len && !isspace((unsigned char)*n); n++);
	if (number >= 0 ? i == number
	    : (size_t)(n - s) == strlen(name) && !strncasecmp(s, name, n - s)) {
	    len -= n - s;
	    if (len >= size)
		len = size - 1;
	    memcpy(out, n, len);
	    out[len] = 0;
	    return out;
	}
	i++;
    }
    return NULL;
}

static void
HL_Say(int ent, int channel, const char *sentence, const float *org, float volume,
       float attenuation)
{
    char line[512], dir[32] = "vox/";
    hl_speaker_t *sp = NULL;
    char *s, *slash;
    int i;

    if (!HL_FindSentence(sentence, line, sizeof(line)))
	return;
    for (i = 0; i < HL_SPEAKERS; i++)
	if (hl_speakers[i].count && hl_speakers[i].ent == ent
	    && hl_speakers[i].channel == channel)
	    sp = &hl_speakers[i];
    for (i = 0; !sp && i < HL_SPEAKERS; i++)
	if (!hl_speakers[i].count)
	    sp = &hl_speakers[i];
    if (!sp)
	return;
    memset(sp, 0, sizeof(*sp));
    sp->ent = ent;
    sp->channel = channel;
    sp->volume = volume;
    sp->attenuation = attenuation;
    VectorCopy(org, sp->org);

    s = line;
    while (isspace((unsigned char)*s))
	s++;
    slash = strchr(s, '/');
    if (slash) {		/* the first word may name a directory */
	char *last = slash, *c;
	for (c = s; *c && !isspace((unsigned char)*c) && *c != '('; c++)
	    if (*c == '/')
		last = c;
	if (last > s && last < c) {
	    size_t n = (size_t)(last - s) + 1;
	    if (n < sizeof(dir)) {
		memcpy(dir, s, n);
		dir[n] = 0;
		s = last + 1;
	    }
	}
    }
    while (*s && sp->count < HL_WORDS) {
	char word[32];
	size_t n = 0;
	int stop = 0;
	if (isspace((unsigned char)*s)) {
	    s++;
	    continue;
	}
	if (*s == '(' || *s == '{') {	/* how it is said */
	    while (*s && *s != ')' && *s != '}')
		s++;
	    if (*s)
		s++;
	    continue;
	}
	while (*s && !isspace((unsigned char)*s) && *s != '(' && *s != ',' && *s != '.') {
	    if (n < sizeof(word) - 1)
		word[n++] = *s;
	    s++;
	}
	while (*s == ',' || *s == '.') {
	    stop = 1;
	    s++;
	}
	word[n] = 0;
	if (n)
	    snprintf(sp->words[sp->count++], sizeof(sp->words[0]), "%.6s%s.wav",
		     strlen(dir) > 6 ? "" : dir, word);
	if (n && strlen(dir) > 6)
	    snprintf(sp->words[sp->count - 1], sizeof(sp->words[0]), "%s%.*s.wav", dir,
		     (int)(sizeof(sp->words[0]) - strlen(dir) - 5), word);
	if (stop && sp->count < HL_WORDS)
	    sp->words[sp->count++][0] = 0;	/* a breath */
    }
}

static void
HL_Speak(void)
{
    int i;

    for (i = 0; i < HL_SPEAKERS; i++) {
	hl_speaker_t *sp = &hl_speakers[i];
	if (!sp->count)
	    continue;
	sp->wait -= (float)host_frametime;
	while (sp->wait <= 0) {
	    const char *w;
	    if (sp->next == sp->count) {
		sp->count = 0;
		break;
	    }
	    w = sp->words[sp->next++];
	    if (!*w) {
		sp->wait += 0.25f;
		continue;
	    }
	    if (sp->ent > 0 && sp->ent < hls.num_edicts && !HL_Edict(sp->ent)->isfree)
		VectorCopy(EV1(HL_Edict(sp->ent))->origin, sp->org);
	    sp->wait += HL_SoundLength(w);
	    S_StartSound(sp->ent, sp->channel, S_PrecacheSound(w), sp->org, sp->volume,
			 sp->attenuation);
	}
    }
}

void
HL_ClientSound(int ent, int channel, const char *sample, const float *org,
	       float volume, float attenuation, int flags, int pitch)
{
    vec3_t at;
    int i;

    (void)pitch;
    if (!sample || !*sample)
	return;
    if (channel == 5)		/* (a stream is a voice like another) */
	channel = 2;
    if (flags & 32) {
	S_StopSound(ent, channel);
	for (i = 0; i < HL_SPEAKERS; i++)
	    if (hl_speakers[i].ent == ent && hl_speakers[i].channel == channel)
		hl_speakers[i].count = 0;
	return;
    }
    if (flags & 3)		/* louder or higher: it plays on */
	return;
    VectorCopy(org, at);
    if (*sample == '!') {
	HL_Say(ent, channel, sample + 1, at, volume, attenuation);
	return;
    }
    if (*sample == '*')
	sample++;
    if (channel == 2)
	for (i = 0; i < HL_SPEAKERS; i++)
	    if (hl_speakers[i].ent == ent && hl_speakers[i].channel == channel)
		hl_speakers[i].count = 0;
    /* (the player is always at his own ears) */
    S_StartSound(ent == 1 ? cl.viewentity : ent, channel, S_PrecacheSound(sample), at,
		 volume > 1 ? 1 : volume, attenuation);
}

/*
===============================================================================

FLASHES, SMOKE, SPARKS

===============================================================================
*/
static hl_sprite_t *
HL_AddSprite(int model, const vec3_t org, float scale, float rate, float life,
	     int mode, int alpha)
{
    int i;

    if (model <= 0 || model >= HL_MODELS || !hls.models[model]
	|| hls.models[model]->type != mod_sprite)
	return NULL;
    for (i = 0; i < HL_SPRITES; i++)
	if (!hl_sprites[i].model) {
	    hl_sprite_t *s = &hl_sprites[i];
	    memset(s, 0, sizeof(*s));
	    s->model = hls.models[model];
	    VectorCopy(org, s->org);
	    s->start = (float)hls.time;
	    s->rate = rate;
	    s->die = s->start + (life > 0 ? life
				 : rate > 0 ? s->model->numframes / rate : 0.1f);
	    s->scale = scale;
	    s->mode = mode;
	    s->alpha = alpha;
	    memset(s->color, 255, 3);
	    return s;
	}
    return NULL;
}

static byte
HL_Colour(int r, int g, int b)
{
    byte rgb[3], c;

    rgb[0] = (byte)r;
    rgb[1] = (byte)g;
    rgb[2] = (byte)b;
    HL_PaletteMap(&c, rgb, 1);
    return c;
}

/* A beam, as a line of specks */
static void
HL_Beam(const vec3_t from, const vec3_t to, float life, int noise, byte colour)
{
    vec3_t dir, p;
    float len;
    int i, j, n;

    VectorSubtract(to, from, dir);
    len = VectorNormalize(dir);
    n = (int)(len / 6);
    if (n > 256)
	n = 256;
    for (i = 0; i <= n; i++) {
	VectorMA(from, n ? len * i / n : 0, dir, p);
	if (noise)
	    for (j = 0; j < 3; j++)
		p[j] += HL_RandomFloat(-1, 1) * noise * 0.1f;
	R_AddSpeck(p, colour, life);
    }
}

static void
HL_Light(const vec3_t org, float radius, float life, int key)
{
    dlight_t *dl = CL_AllocDlight(key);

    VectorCopy(org, dl->origin);
    dl->radius = radius;
    dl->die = life;
    dl->color = dl_colors[DLIGHT_FLASH];
}

typedef struct { const byte *p, *end; } hl_read_t;

static int
HL_ReadByte(hl_read_t *r)
{
    return r->p < r->end ? *r->p++ : 0;
}

static int
HL_ReadShort(hl_read_t *r)
{
    int v = HL_ReadByte(r);

    v |= HL_ReadByte(r) << 8;
    return (short)v;
}

static void
HL_ReadCoords(hl_read_t *r, vec3_t v)
{
    v[0] = HL_ReadShort(r) * 0.125f;
    v[1] = HL_ReadShort(r) * 0.125f;
    v[2] = HL_ReadShort(r) * 0.125f;
}

static const char *
HL_ReadString(hl_read_t *r)
{
    static char s[4][512];
    static int which;
    int n = 0, c;

    which = (which + 1) & 3;
    while ((c = HL_ReadByte(r)) != 0)
	if (n < (int)sizeof(s[0]) - 1)
	    s[which][n++] = (char)c;
    s[which][n] = 0;
    return s[which];
}

static void
HL_Sparks(const vec3_t org, const vec3_t dir, int count)
{
    vec3_t o, d;

    VectorCopy(org, o);
    VectorCopy(dir, d);
    R_RunParticleEffect(o, d, 224, count);
}

static qboolean
HL_BeamEnd(int code, vec3_t org)
{
    const int num = code & 0xfff, att = (code >> 12) & 15;
    const hl_edict_t *e;

    if (num <= 0 || num >= hls.num_edicts || HL_Edict(num)->isfree)
	return false;
    e = (HL_Edict(num));
    if (num == 1) {
	/* (out of the gun he holds) */
	vec3_t f, r, u;
	AngleVectors(cl.viewangles, f, r, u);
	VectorAdd(EV1(e)->origin, EV2(e)->view_ofs, org);
	VectorMA(org, 16, f, org);
	VectorMA(org, 6, r, org);
	VectorMA(org, -6, u, org);
	return true;
    }
    VectorCopy(EV1(e)->origin, org);
    if (att && EV2(e)->modelindex > 0) {
	const studio_t *st = Studio_Data(hls.models[EV2(e)->modelindex]);
	static bonemat_t bones[STUDIO_BONES];
	if (st && HL_EdictBones(e, bones))
	    Studio_Attachment(st, bones, att - 1, org);
    } else {
	int i;
	for (i = 0; i < 3; i++)
	    org[i] += (EV2(e)->mins[i] + EV2(e)->maxs[i]) * 0.5f;
    }
    return true;
}

static void
HL_Explosion(const vec3_t org, int sprite, float scale, float rate, int flags)
{
    static const char *const sounds[3] = {
	"weapons/explode3.wav", "weapons/explode4.wav", "weapons/explode5.wav"
    };
    vec3_t o;

    VectorCopy(org, o);
    if (scale > 0)
	HL_AddSprite(sprite, o, scale, rate, 0,
		     (flags & 1) ? HL_RENDER_NORMAL : HL_RENDER_ADD, 200);
    if (!(flags & 2))
	HL_Light(o, 350, 0.5f, 0);
    if (!(flags & 8))
	R_RunParticleEffect(o, (float *)vec3_origin, 107, 30);
    if (!(flags & 4))
	HL_ClientSound(0, 0, sounds[HL_RandomLong(0, 2)], o, 1, 0.3f, 0, 100);
}

static void
HL_TempEntity(hl_read_t *r)
{
    const int type = HL_ReadByte(r);
    vec3_t a, b;
    int i, j, k;

    switch (type) {
    case 0:			/* a beam from here to there */
    case 1:			/* ... from somebody */
    case 7:
    case 8:			/* ... between two */
    case 24: {
	int s, e, frame, rate, life, width, noise, red, green, blue;
	qboolean ok = true;
	if (type == 0 || type == 7)
	    HL_ReadCoords(r, a);
	else {
	    s = HL_ReadShort(r);
	    ok = HL_BeamEnd(s, a);
	}
	if (type == 8 || type == 24) {
	    e = HL_ReadShort(r);
	    ok = HL_BeamEnd(e, b) && ok;
	} else
	    HL_ReadCoords(r, b);
	if (type == 7) {
	    HL_Beam(a, b, 0.2f, 20, HL_Colour(255, 255, 255));
	    break;
	}
	HL_ReadShort(r);
	frame = HL_ReadByte(r);
	rate = HL_ReadByte(r);
	life = HL_ReadByte(r);
	width = HL_ReadByte(r);
	noise = HL_ReadByte(r);
	red = HL_ReadByte(r);
	green = HL_ReadByte(r);
	blue = HL_ReadByte(r);
	(void)frame; (void)rate; (void)width;
	if (ok)
	    HL_Beam(a, b, life * 0.1f, noise, HL_Colour(red, green, blue));
	break;
    }
    case 2:			/* a shot in a wall */
	HL_ReadCoords(r, a);
	HL_Sparks(a, vec3_origin, 8);
	break;
    case 3:			/* sprite, tenths, rate, flags */
	HL_ReadCoords(r, a);
	i = HL_ReadShort(r);
	j = HL_ReadByte(r);
	k = HL_ReadByte(r);
	HL_Explosion(a, i, j * 0.1f, (float)k, HL_ReadByte(r));
	break;
    case 4:
	HL_ReadCoords(r, a);
	R_BlobExplosion(a);
	break;
    case 5: {			/* smoke */
	hl_sprite_t *s;
	HL_ReadCoords(r, a);
	i = HL_ReadShort(r);
	j = HL_ReadByte(r);
	k = HL_ReadByte(r);
	s = HL_AddSprite(i, a, j * 0.1f, (float)k, 0, HL_RENDER_TEXTURE, 128);
	if (s) {
	    s->vel[2] = 30;
	    s->color[0] = s->color[1] = s->color[2] = (byte)HL_RandomLong(20, 35);
	}
	break;
    }
    case 6:			/* a bullet seen going by */
	HL_ReadCoords(r, a);
	HL_ReadCoords(r, b);
	HL_Beam(a, b, 0.05f, 0, HL_Colour(255, 220, 120));
	break;
    case 9:
	HL_ReadCoords(r, a);
	HL_Sparks(a, vec3_origin, 15);
	HL_Light(a, 80, 0.05f, 0);
	break;
    case 10:
	HL_ReadCoords(r, a);
	R_LavaSplash(a);
	break;
    case 11:
	HL_ReadCoords(r, a);
	R_TeleportSplash(a);
	break;
    case 14:
	HL_ReadCoords(r, a);
	break;
    case 15: {			/* sprites flying from here to there */
	int count, life, scale, vel;
	vec3_t d;
	HL_ReadCoords(r, a);
	HL_ReadCoords(r, b);
	i = HL_ReadShort(r);
	count = HL_ReadByte(r);
	life = HL_ReadByte(r);
	scale = HL_ReadByte(r);
	vel = HL_ReadByte(r) * 10;
	VectorSubtract(b, a, d);
	VectorNormalize(d);
	for (j = 0; j < count; j++) {
	    hl_sprite_t *s = HL_AddSprite(i, a, scale * 0.1f, 0, life * 0.1f + 0.5f,
					  HL_RENDER_ADD, 220);
	    if (!s)
		break;
	    for (k = 0; k < 3; k++)
		s->vel[k] = d[k] * vel + HL_RandomFloat(-20, 20);
	}
	break;
    }
    case 17:			/* a sprite, once through */
	HL_ReadCoords(r, a);
	i = HL_ReadShort(r);
	j = HL_ReadByte(r);
	HL_AddSprite(i, a, j * 0.1f, 10, 0, HL_RENDER_ADD, HL_ReadByte(r));
	break;
    case 18:
	HL_ReadCoords(r, a);
	HL_ReadCoords(r, b);
	HL_Beam(a, b, 0.1f, 0, HL_Colour(255, 255, 255));
	i = HL_ReadShort(r);
	i = HL_ReadShort(r);
	HL_AddSprite(i, b, 1, 10, 0, HL_RENDER_ADD, 255);
	break;
    case 19:			/* rings that grow: ... */
    case 20:
    case 21: {
	int life, red, green, blue;
	float radius;
	byte c;
	HL_ReadCoords(r, a);
	HL_ReadCoords(r, b);
	HL_ReadShort(r);
	HL_ReadByte(r);
	HL_ReadByte(r);
	life = HL_ReadByte(r);
	HL_ReadByte(r);
	HL_ReadByte(r);
	red = HL_ReadByte(r);
	green = HL_ReadByte(r);
	blue = HL_ReadByte(r);
	c = HL_Colour(red, green, blue);
	radius = (b[2] - a[2]) * 0.5f;
	for (i = 0; i < 64; i++) {	/* (... where they come to) */
	    float t = (float)(i * M_PI / 32);
	    vec3_t p;
	    p[0] = a[0] + cosf(t) * radius;
	    p[1] = a[1] + sinf(t) * radius;
	    p[2] = a[2];
	    R_AddSpeck(p, c, life * 0.1f);
	}
	break;
    }
    case 23:			/* a glow that goes out */
	HL_ReadCoords(r, a);
	i = HL_ReadShort(r);
	j = HL_ReadByte(r);
	k = HL_ReadByte(r);
	HL_AddSprite(i, a, k * 0.1f, 0, j * 0.1f, HL_RENDER_GLOW, HL_ReadByte(r));
	break;
    case 25:			/* streaks */
	HL_ReadCoords(r, a);
	HL_ReadCoords(r, b);
	i = HL_ReadByte(r);
	j = HL_ReadShort(r);
	R_RunParticleEffect(a, b, 224, j > 64 ? 64 : j);
	break;
    case 27:
	HL_ReadCoords(r, a);
	i = HL_ReadByte(r) * 10;
	HL_ReadByte(r);
	HL_ReadByte(r);
	HL_ReadByte(r);
	HL_Light(a, (float)i, HL_ReadByte(r) * 0.1f, 0);
	break;
    case 28:
	HL_ReadShort(r);
	HL_ReadCoords(r, a);
	HL_Light(a, HL_ReadShort(r) * 0.125f, 0.1f, 0);
	break;
    case 29: {			/* text, at a place, in a colour */
	const char *s;
	int effect;
	HL_ReadByte(r);
	HL_ReadShort(r);
	HL_ReadShort(r);
	effect = HL_ReadByte(r);
	for (i = 0; i < 8; i++)
	    HL_ReadByte(r);
	HL_ReadShort(r);
	HL_ReadShort(r);
	HL_ReadShort(r);
	if (effect == 2)
	    HL_ReadShort(r);
	s = HL_ReadString(r);
	if (*s)
	    SCR_CenterPrint(s);
	break;
    }
    case 100:			/* the way out of Xen and in */
	HL_ReadCoords(r, a);
	R_TeleportSplash(a);
	break;
    case 101:			/* blood */
    case 103:
	HL_ReadCoords(r, a);
	HL_ReadCoords(r, b);
	i = HL_ReadByte(r);
	j = HL_ReadByte(r);
	R_RunParticleEffect(a, b, i == 247 || i == 70 ? 73 : 73 + (i == 195 ? 120 : 0),
			    j > 60 ? 60 : j);
	break;
    case 104:			/* marks on walls: the specks they come with */
    case 109:
	HL_ReadCoords(r, a);
	HL_Sparks(a, vec3_origin, 4);
	break;
    case 108: {			/* what is broken, in pieces */
	int m, count;
	HL_ReadCoords(r, a);
	HL_ReadCoords(r, b);
	HL_ReadCoords(r, b);
	HL_ReadByte(r);
	m = HL_ReadShort(r);
	count = HL_ReadByte(r);
	(void)m;
	R_RunParticleEffect(a, b, 5, count ? count * 4 : 40);
	break;
    }
    case 111:
	HL_ReadCoords(r, a);
	HL_Sparks(a, vec3_origin, 6);
	break;
    case 113:			/* bubbles */
    case 114:
	HL_ReadCoords(r, a);
	HL_ReadCoords(r, b);
	R_RunParticleEffect(a, (float *)vec3_origin, 4, 10);
	break;
    case 115: {			/* blood that flies */
	int spray, drop, colour, scale;
	HL_ReadCoords(r, a);
	spray = HL_ReadShort(r);
	drop = HL_ReadShort(r);
	colour = HL_ReadByte(r);
	scale = HL_ReadByte(r);
	(void)spray; (void)drop;
	R_RunParticleEffect(a, (float *)vec3_origin, colour == 195 ? 193 : 73, 5 + scale * 3);
	break;
    }
    case 120:			/* sprites thrown about */
    case 110: {
	int count, speed, noise;
	HL_ReadCoords(r, a);
	HL_ReadCoords(r, b);
	i = HL_ReadShort(r);
	count = HL_ReadByte(r);
	speed = HL_ReadByte(r);
	noise = HL_ReadByte(r);
	for (j = 0; j < count; j++) {
	    hl_sprite_t *s = HL_AddSprite(i, a, 0.5f, 0, 0.6f, HL_RENDER_ALPHA, 255);
	    if (!s)
		break;
	    for (k = 0; k < 3; k++)
		s->vel[k] = (b[k] + HL_RandomFloat(-1, 1) * noise * 0.01f) * speed;
	}
	break;
    }
    case 122:
	HL_ReadCoords(r, a);
	HL_ReadShort(r);
	R_RunParticleEffect(a, (float *)vec3_origin, HL_ReadByte(r), 40);
	break;
    default:
	break;
    }
}

/* A gun is heard, kicks and flashes: Half-Life leaves that to the client.
 * An event by its file's name; the sounds of one are any of so many. */
typedef struct {
    const char *name;
    const char *sound;
    int sounds;			/* how many there are, from 1 */
    int anim, anims;
    float kick;
    int shots;			/* that leave marks and are seen */
} hl_event_t;

static const hl_event_t hl_events[] = {
    { "glock1", "weapons/pl_gun3.wav", 0, 3, 1, 2, 1 },
    { "glock2", "weapons/pl_gun3.wav", 0, 3, 1, 2, 1 },
    { "mp5", "weapons/hks%d.wav", 3, 5, 3, 2, 1 },
    { "mp52", "weapons/glauncher%d.wav", 2, 2, 1, 10, 0 },
    { "shotgun1", "weapons/sbarrel1.wav", 0, 1, 1, 5, 6 },
    { "shotgun2", "weapons/dbarrel1.wav", 0, 2, 1, 10, 12 },
    { "python", "weapons/357_shot%d.wav", 2, 2, 1, 10, 1 },
    { "crossbow1", "weapons/xbow_fire1.wav", 0, 4, 1, 2, 0 },
    { "crossbow2", "weapons/xbow_fire1.wav", 0, 4, 1, 2, 0 },
    { "rpg", "weapons/rocketfire1.wav", 0, 3, 1, 5, 0 },
    { "gauss", "weapons/gauss2.wav", 0, 6, 1, 2, 1 },
    { "gaussspin", "ambience/pulsemachine.wav", 0, -1, 0, 0, 0 },
    { "egon_fire", "weapons/egon_windup2.wav", 0, 5, 4, 0, 0 },
    { "egon_stop", "weapons/egon_off1.wav", 0, 0, 1, 0, 0 },
    { "firehornet", "agrunt/ag_fire%d.wav", 3, 5, 1, 2, 0 },
    { "snarkfire", NULL, 0, 5, 1, 0, 0 },
    { "tripfire", NULL, 0, 6, 1, 0, 0 },
    { "crowbar", "weapons/cbar_miss1.wav", 0, 4, 1, 0, 0 },
    { "train", NULL, 0, -1, 0, 0, 0 }
};

static void
HL_ViewAnim(int sequence)
{
    hl_viewseq = sequence;
    hl_viewstart = (float)hls.time;
    hl_viewevent = -1;
}

void
HL_ClientEvent(int flags, int ent, const char *name, const float *org,
	       const float *angles, float f1, float f2, int i1, int i2, int b1, int b2)
{
    char stem[32], sound[64];
    const char *base = strrchr(name, '/');
    int i;

    (void)flags; (void)f1; (void)f2; (void)i1; (void)i2; (void)b1; (void)b2;
    strlcpy(stem, base ? base + 1 : name, sizeof(stem));
    for (i = 0; stem[i]; i++)
	if (stem[i] == '.')
	    stem[i] = 0;
    for (i = 0; i < (int)(sizeof(hl_events) / sizeof(hl_events[0])); i++) {
	const hl_event_t *ev = &hl_events[i];
	vec3_t eye, f, r, u, end;
	int j;
	if (strcasecmp(stem, ev->name))
	    continue;
	if (ev->sound) {
	    snprintf(sound, sizeof(sound), ev->sound,
		     HL_RandomLong(1, ev->sounds ? ev->sounds : 1));
	    HL_ClientSound(ent, 1, sound, org, 1, 0.8f, 0, 100);
	}
	if (ent != 1)
	    break;
	if (ev->anims)
	    HL_ViewAnim(ev->anim + (ev->anims > 1 ? HL_RandomLong(0, ev->anims - 1) : 0));
	cl.punchangle[PITCH] -= ev->kick;
	VectorAdd(EV1(HL_PLAYER)->origin, EV2(HL_PLAYER)->view_ofs, eye);
	AngleVectors(angles, f, r, u);
	if (ev->shots || ev->kick) {
	    VectorMA(eye, 16, f, end);
	    HL_Light(end, 200, 0.05f, 1);
	}
	for (j = 0; j < ev->shots; j++) {
	    const float spread = ev->shots > 1 ? 0.08f : 0.01f;
	    hl_move_t tr;
	    int k;
	    for (k = 0; k < 3; k++)
		end[k] = eye[k] + 4096 * (f[k] + r[k] * HL_RandomFloat(-spread, spread)
					  + u[k] * HL_RandomFloat(-spread, spread));
	    tr = HL_Move(eye, vec3_origin, vec3_origin, end, HL_TRACE_NORMAL, HL_PLAYER);
	    if (tr.fraction < 1 && tr.ent && EV2(tr.ent)->solid == SOLID_BSP)
		HL_Sparks(tr.endpos, tr.normal, 5);
	    if (!strcmp(ev->name, "gauss")) {
		VectorMA(eye, 6, r, eye);
		VectorMA(eye, -6, u, eye);
		HL_Beam(eye, tr.endpos, 0.1f, 0, HL_Colour(255, 170, 40));
	    }
	}
	break;
    }
}

void
HL_ClientLightStyle(int style, const char *val)
{
    if (style < 0 || style >= MAX_LIGHTSTYLES)
	return;
    strlcpy(cl_lightstyle[style].map, val, sizeof(cl_lightstyle[style].map));
    cl_lightstyle[style].length = (int)strlen(cl_lightstyle[style].map);
}

int
HL_ClientDecalIndex(const char *name)
{
    (void)name;
    return 0;
}

void
HL_ClientDecal(const float *org, int decal, int ent)
{
    (void)org; (void)decal; (void)ent;
}

/*
===============================================================================

MESSAGES

===============================================================================
*/
/* What titles.txt has under a name, or the name */
static const char *
HL_Title(const char *name)
{
    static char text[1024];
    const char *p = hl_titles;
    const size_t len = strlen(name);

    /* (some messages have no name: nothing is found again and again) */
    while (p && len && (p = strstr(p, name)) != NULL) {
	const char *q = p + len;
	if (p == hl_titles || p[-1] == '\n') {
	    while (*q && isspace((unsigned char)*q))
		q++;
	    if (*q == '{') {
		size_t n = 0;
		q++;
		while (*q == '\r' || *q == '\n')
		    q++;
		while (*q && *q != '}' && n < sizeof(text) - 1) {
		    if (*q != '\r')
			text[n++] = *q;
		    q++;
		}
		while (n && isspace((unsigned char)text[n - 1]))
		    n--;
		text[n] = 0;
		return text;
	    }
	}
	p += len;
    }
    return name;
}

void
HL_ClientUserMessage(int type, const char *name, int size)
{
    (void)size;
    if (type >= 64 && type < 256)
	strlcpy(hl_msgnames[type], name, sizeof(hl_msgnames[0]));
}

static void
HL_GameMessage(const char *name, hl_read_t *r)
{
    int i;

    if (!strcmp(name, "Health"))
	hl_hud.health = HL_ReadByte(r);
    else if (!strcmp(name, "Battery"))
	hl_hud.battery = HL_ReadShort(r);
    else if (!strcmp(name, "CurWeapon")) {
	const int state = HL_ReadByte(r), id = (signed char)HL_ReadByte(r);
	const int clip = (signed char)HL_ReadByte(r);
	if (id < 1) {
	    hl_hud.weapon = 0;
	    hl_hud.clip = -1;
	} else if (state) {
	    hl_hud.weapon = id & 31;
	    hl_hud.clip = clip;
	}
    } else if (!strcmp(name, "AmmoX")) {
	i = HL_ReadByte(r) & 31;
	hl_ammo[i] = HL_ReadByte(r);
    } else if (!strcmp(name, "WeaponList")) {
	hl_weapon_t w;
	int id;
	memset(&w, 0, sizeof(w));
	strlcpy(w.name, HL_ReadString(r), sizeof(w.name));
	w.ammo1 = (signed char)HL_ReadByte(r);
	w.max1 = HL_ReadByte(r);
	w.ammo2 = (signed char)HL_ReadByte(r);
	HL_ReadByte(r);
	w.slot = HL_ReadByte(r);
	w.pos = HL_ReadByte(r);
	id = HL_ReadByte(r) & 31;
	hl_weapons[id] = w;
    } else if (!strcmp(name, "Flashlight")) {
	hl_hud.flashlight = HL_ReadByte(r);
	hl_hud.flashbat = HL_ReadByte(r);
    } else if (!strcmp(name, "FlashBat"))
	hl_hud.flashbat = HL_ReadByte(r);
    else if (!strcmp(name, "HideWeapon"))
	hl_hud.hidden = HL_ReadByte(r);
    else if (!strcmp(name, "SetFOV"))
	hl_hud.fov = HL_ReadByte(r);
    else if (!strcmp(name, "HudText") || !strcmp(name, "HudTextPro"))
	SCR_CenterPrint(HL_Title(HL_ReadString(r)));
    else if (!strcmp(name, "TextMsg")) {
	const int dest = HL_ReadByte(r);
	const char *s = HL_ReadString(r);
	if (*s == '#')
	    s = HL_Title(s + 1);
	if (dest == 4)
	    SCR_CenterPrint(s);
	else
	    Con_Printf("%s\n", s);
    } else if (!strcmp(name, "GameTitle")) {
	if (HL_ReadByte(r))
	    SCR_CenterPrint("H A L F - L I F E");
    } else if (!strcmp(name, "Damage")) {
	const int armor = HL_ReadByte(r), blood = HL_ReadByte(r);
	const int count = blood + armor;
	if (count > 0) {
	    cshift_t *c = &cl.cshifts[CSHIFT_DAMAGE];
	    c->percent = c->percent + 3 * (count < 10 ? 10 : count);
	    if (c->percent > 150)
		c->percent = 150;
	    c->destcolor[0] = 255;
	    c->destcolor[1] = c->destcolor[2] = blood ? 0 : 100;
	}
    } else if (!strcmp(name, "ScreenShake")) {
	const float amp = (unsigned short)HL_ReadShort(r) / 4096.0f;
	const float life = (unsigned short)HL_ReadShort(r) / 4096.0f;
	hl_hud.shakeamp = amp;
	hl_hud.shaketime = hl_hud.shake = life;
    } else if (!strcmp(name, "ScreenFade")) {
	const float life = (unsigned short)HL_ReadShort(r) / 4096.0f;
	const float hold = (unsigned short)HL_ReadShort(r) / 4096.0f;
	hl_hud.fade.flags = HL_ReadShort(r);
	hl_hud.fade.start = (float)hls.time;
	hl_hud.fade.end = (float)hls.time + life;
	hl_hud.fade.hold = hold;
	for (i = 0; i < 4; i++)
	    hl_hud.fade.color[i] = (byte)HL_ReadByte(r);
    } else if (!strcmp(name, "ResetHUD")) {
	hl_hud.hidden = 0;
	hl_hud.fov = 0;
	memset(&hl_hud.fade, 0, sizeof(hl_hud.fade));
    } else if (!strcmp(name, "WeapPickup")) {
	i = HL_ReadByte(r) & 31;
	strlcpy(hl_hud.pick, hl_weapons[i].name, sizeof(hl_hud.pick));
	hl_hud.weaponshown = 2;
    } else if (!strcmp(name, "ItemPickup")) {
	strlcpy(hl_hud.pick, HL_ReadString(r), sizeof(hl_hud.pick));
	hl_hud.weaponshown = 2;
    } else if (!strcmp(name, "SayText")) {
	HL_ReadByte(r);
	Con_Printf("%s", HL_ReadString(r));
    }
}

void
HL_ClientMessage(int type, const byte *data, int size)
{
    hl_read_t r;
    const char *s;

    r.p = data;
    r.end = data + size;
    if (type >= 64) {
	HL_GameMessage(hl_msgnames[type & 255], &r);
	return;
    }
    switch (type) {
    case 9:			/* for the console */
	s = HL_ReadString(&r);
	Cbuf_AddText("%s", s);
	break;
    case 12: {
	const int style = HL_ReadByte(&r);
	HL_ClientLightStyle(style, HL_ReadString(&r));
	break;
    }
    case 23:
	HL_TempEntity(&r);
	break;
    case 26:			/* (in the middle) */
	SCR_CenterPrint(HL_ReadString(&r));
	break;
    case 30:			/* the end */
	cl.intermission = 3;
	break;
    case 31:
	cl.intermission = 2;
	SCR_CenterPrint(HL_Title(HL_ReadString(&r)));
	break;
    case 32: {
	const int track = HL_ReadByte(&r);
	BGM_PlayCDtrack((byte)track, HL_ReadByte(&r) != 0);
	break;
    }
    case 35:
	HL_ViewAnim(HL_ReadByte(&r));
	break;
    default:
	break;
    }
}

/*
===============================================================================

THE VIEW

===============================================================================
*/
void
HL_ClientNewMap(void)
{
    int i, len;

    CL_ClearTEnts();
    memset(&cl, 0, sizeof(cl));
    memset(cl_efrags, 0, sizeof(cl_efrags));
    memset(cl_entities, 0, sizeof(cl_entities));
    memset(cl_dlights, 0, sizeof(cl_dlights));
    memset(cl_lightstyle, 0, sizeof(cl_lightstyle));
    cl.free_efrags = cl_efrags;
    for (i = 0; i < MAX_EFRAGS - 1; i++)
	cl.free_efrags[i].entnext = &cl.free_efrags[i + 1];
    memset(hl_seen, 0, sizeof(hl_seen));
    memset(hl_sprites, 0, sizeof(hl_sprites));
    memset(hl_speakers, 0, sizeof(hl_speakers));
    memset(hl_ammo, 0, sizeof(hl_ammo));
    memset(&hl_hud, 0, sizeof(hl_hud));
    hl_hud.clip = -1;
    S_StopAllSounds(true);

    cl.maxclients = 1;
    cl.players = (player_info_t *)Hunk_Alloc(sizeof(*cl.players));
    cl.protocol = PROTOCOL_VERSION_NQ;
    cl.viewentity = 1;
    cl.num_entities = HL_EDICTS;
    cl.worldmodel = cl_entities[0].model = hls.worldmodel;
    strlcpy(cl.mapname, hls.name, sizeof(cl.mapname));
    strlcpy(cl.levelname, hls.name, sizeof(cl.levelname));
    for (i = 0; i < 64; i++)
	cl_entities[i].colormap = vid.colormap;
    if (!hl_titles)
	hl_titles = (char *)HL_LoadFilePm("titles.txt", 0, &len);
    if (!hl_sentences)
	hl_sentences = (char *)HL_LoadFilePm("sound/sentences.txt", 0, &len);
}

/* Everything is loaded: the player opens his eyes. */
void
HL_ClientBegin(void)
{
    int i;

    for (i = 1; i < HL_MODELS; i++)
	cl.model_precache[i] = hls.models[i];
    cl.time = cl.oldtime = hls.time;
    cl.mtime[0] = cl.mtime[1] = hls.time;
    VectorCopy(EV1(HL_PLAYER)->v_angle, cl.viewangles);
    if (EV2(HL_PLAYER)->fixangle)
	VectorCopy(EV1(HL_PLAYER)->angles, cl.viewangles);
    EV2(HL_PLAYER)->fixangle = 0;
    cls.state = ca_active;
    cls.signon = SIGNONS;
    cls.demonum = -1;
    key_dest = key_game;
    vid.recalc_refdef = 1;	/* no status bar */
    R_NewMap();
    SCR_EndLoadingPlaque();
}

/* What a model does as it moves, that the client is to do: speak, flash.
 * (numbers from 5000 on; the game does the others itself) */
static void
HL_StudioEvents(const model_t *m, int sequence, float from, float to, int ent,
		const vec3_t org)
{
    typedef struct { int frame, event, type; char options[64]; } studioevent_t;
    const studio_t *st = Studio_Data(m);
    const studioseq_t *seq = st ? Studio_Seq(st, sequence) : NULL;
    const studioevent_t *ev;
    int i;

    if (!seq || !seq->numevents || from == to)
	return;
    ev = (const studioevent_t *)((const byte *)st->hdr + seq->events);
    for (i = 0; i < seq->numevents; i++, ev++) {
	char name[65];
	const float at = (float)ev->frame;
	if (ev->event < 5000)
	    continue;
	if (from < to ? (at <= from || at > to) : (at <= from && at > to))
	    continue;
	memcpy(name, ev->options, 64);
	name[64] = 0;
	if (ev->event == 5004)
	    HL_ClientSound(ent, 0, name, org, 1, 0.8f, 0, 100);
	else if (ev->event == 5001 || ev->event == 5011 || ev->event == 5021
		 || ev->event == 5031)
	    HL_Light(org, 160, 0.05f, ent);
	else if (ev->event == 5002)
	    HL_Sparks(org, vec3_origin, 6);
    }
}

static int
HL_RenderAmount(const hl_edict_t *e, int num)
{
    const float t = (float)hls.time + num * 0.36f;
    int a = (int)EV2(e)->renderamt;

    switch (EV2(e)->renderfx) {
    case 1: a += (int)(16 * sinf(t * 2)); break;
    case 2: a += (int)(16 * sinf(t * 8)); break;
    case 3: a += (int)(64 * sinf(t * 2)); break;
    case 4: a += (int)(64 * sinf(t * 8)); break;
    case 9: a = 20 * (int)(sinf(t * 4) * 16) < 0 ? 0 : a; break;
    case 10: a = 20 * (int)(sinf(t * 16) * 16) < 0 ? 0 : a; break;
    case 11: a = 20 * (int)(sinf(t * 36) * 16) < 0 ? 0 : a; break;
    case 12: a = 20 * (int)(sinf(t * 2) + sinf(t * 17)) < 0 ? 0 : a; break;
    case 13: a = 20 * (int)(sinf(t * 16) + sinf(t * 23)) < 0 ? 0 : a; break;
    default: break;
    }
    return a < 0 ? 0 : a > 255 ? 255 : a;
}

/* An edict before the renderer */
static void
HL_ShowEntity(int num, const hl_edict_t *e)
{
    entity_t *ent = &cl_entities[num];
    hl_look_t *look = &hl_looks[num];
    model_t *m = hls.models[EV2(e)->modelindex];
    const qboolean fresh = hl_seen[num].serial != e->serial
	|| hl_seen[num].model != EV2(e)->modelindex;

    ent->model = m;
    ent->colormap = vid.colormap;
    ent->motion_id = num;
    ent->skinnum = 0;
    ent->effects = EV2(e)->effects;
    ent->look = look;
    VectorCopy(EV1(e)->origin, ent->origin);
    VectorCopy(EV1(e)->angles, ent->angles);
    ent->frame = (int)EV2(e)->frame;
    look->rendermode = EV2(e)->rendermode;
    look->alpha = EV2(e)->rendermode ? HL_RenderAmount(e, num) : 255;
    look->scale = EV2(e)->scale;
    look->color[0] = (byte)EV2(e)->rendercolor[0];
    look->color[1] = (byte)EV2(e)->rendercolor[1];
    look->color[2] = (byte)EV2(e)->rendercolor[2];
    if (EV2(e)->rendermode && !look->alpha)
	return;

    if (m->type == mod_studio) {
	const studio_t *st = Studio_Data(m);
	const studioseq_t *seq = Studio_Seq(st, EV2(e)->sequence);
	float frame;
	if (fresh)
	    look->left = 0;
	else if (hl_seen[num].sequence != EV2(e)->sequence) {
	    look->was = look->pose;	/* out of what it did into this */
	    look->wasframe = hl_seen[num].frame;
	    look->left = 1;
	}
	HL_EdictPose(e, &look->pose);
	frame = seq ? Studio_Frame(seq, &look->pose, hls.time) : 0;
	if (look->left > 0) {
	    look->left -= (float)host_frametime * 5;
	    if (look->left < 0)
		look->left = 0;
	}
	if (!fresh && hl_seen[num].sequence == EV2(e)->sequence)
	    HL_StudioEvents(m, EV2(e)->sequence, hl_seen[num].frame, frame, num, EV1(e)->origin);
	hl_seen[num].frame = frame;
    } else if (m->type == mod_sprite) {
	if (ent->frame >= m->numframes || ent->frame < 0)
	    ent->frame = 0;
	if (EV2(e)->movetype == HL_MOVE_FOLLOW && HL_EdictAt(EV2(e)->aiment) && EV2(e)->body)
	    HL_BeamEnd(HL_NUM(HL_EdictAt(EV2(e)->aiment)) | (EV2(e)->body << 12), ent->origin);
    }
    hl_seen[num].serial = e->serial;
    hl_seen[num].model = EV2(e)->modelindex;
    hl_seen[num].sequence = EV2(e)->sequence;

    if (cl_numvisedicts < MAX_VISEDICTS)
	cl_visedicts[cl_numvisedicts++] = *ent;
}

static void
HL_ShowBeam(const hl_edict_t *e)
{
    vec3_t a, b;
    qboolean ok = true;

    if (EV2(e)->effects & HL_EF_NODRAW)
	return;
    VectorCopy(EV1(e)->origin, a);
    VectorCopy(EV1(e)->angles, b);
    switch (EV2(e)->rendermode & 15) {
    case 1:			/* a point and somebody */
	ok = HL_BeamEnd(EV2(e)->skin, b);
	break;
    case 2:			/* two */
	ok = HL_BeamEnd(EV2(e)->sequence, a) && HL_BeamEnd(EV2(e)->skin, b);
	break;
    default:
	break;
    }
    if (ok)
	HL_Beam(a, b, 0.001f, EV2(e)->body, HL_Colour((int)EV2(e)->rendercolor[0],
						   (int)EV2(e)->rendercolor[1],
						   (int)EV2(e)->rendercolor[2]));
}

static void
HL_ShowSprites(void)
{
    int i;

    for (i = 0; i < HL_SPRITES; i++) {
	hl_sprite_t *s = &hl_sprites[i];
	entity_t *ent = &hl_spriteents[i];
	hl_look_t *look = &hl_spritelooks[i];
	float left;
	if (!s->model)
	    continue;
	left = s->die - (float)hls.time;
	if (left <= 0) {
	    s->model = NULL;
	    continue;
	}
	VectorMA(s->org, (float)host_frametime, s->vel, s->org);
	memset(ent, 0, sizeof(*ent));
	ent->model = s->model;
	VectorCopy(s->org, ent->origin);
	ent->frame = s->rate > 0 ? (int)((hls.time - s->start) * s->rate) : 0;
	if (ent->frame >= s->model->numframes)
	    ent->frame = s->model->numframes - 1;
	ent->look = look;
	look->rendermode = s->mode;
	look->scale = s->scale;
	look->alpha = left < 0.25f ? (int)(s->alpha * left * 4) : s->alpha;
	memcpy(look->color, s->color, 3);
	if (cl_numvisedicts < MAX_VISEDICTS)
	    cl_visedicts[cl_numvisedicts++] = *ent;
    }
}

static void
HL_ViewWeapon(void)
{
    const hl_edict_t *p = HL_PLAYER;
    const int m = EV2(p)->viewmodel ? HL_ModelIndex(HL_STRING(EV2(p)->viewmodel), false) : 0;
    const studio_t *st;
    const studioseq_t *seq;
    float frame;

    cl.stats[STAT_WEAPON] = m;
    cl.stats[STAT_WEAPONFRAME] = 0;
    cl.model_precache[m] = hls.models[m];
    st = m ? Studio_Data(hls.models[m]) : NULL;
    if (!st || (hl_hud.hidden & 1) || cl.stats[STAT_HEALTH] <= 0) {
	cl.stats[STAT_WEAPON] = 0;
	cl.viewent.look = NULL;
	return;
    }
    if (hl_viewlook.pose.sequence != hl_viewseq || hl_viewlook.pose.animtime != hl_viewstart)
	hl_viewevent = -1;
    memset(&hl_viewlook, 0, sizeof(hl_viewlook));
    hl_viewlook.pose.sequence = hl_viewseq;
    hl_viewlook.pose.animtime = hl_viewstart;
    hl_viewlook.pose.framerate = 1;
    hl_viewlook.pose.body = EV2(p)->body;
    hl_viewlook.alpha = 255;
    cl.viewent.look = &hl_viewlook;
    seq = Studio_Seq(st, hl_viewseq);
    frame = seq ? Studio_Frame(seq, &hl_viewlook.pose, hls.time) : 0;
    HL_StudioEvents(hls.models[m], hl_viewseq, hl_viewevent, frame, 1, EV1(p)->origin);
    hl_viewevent = frame;
}

static void
HL_PlayerState(void)
{
    hl_edict_t *p = HL_PLAYER;
    cshift_t *c = &cl.cshifts[CSHIFT_BONUS];
    entity_t *ent;
    int i;

    if (EV2(p)->fixangle == 1)
	VectorCopy(EV1(p)->angles, cl.viewangles);
    else if (EV2(p)->fixangle == 2) {
	cl.viewangles[YAW] = anglemod(cl.viewangles[YAW] + EV1(p)->avelocity[YAW]);
	EV1(p)->avelocity[YAW] = 0;
    }
    EV2(p)->fixangle = 0;

    cl.viewentity = 1;
    ent = &cl_entities[1];
    VectorCopy(EV1(p)->origin, ent->origin);
    ent->colormap = vid.colormap;
    VectorCopy(EV1(p)->velocity, cl.velocity);
    cl.viewheight = EV2(p)->view_ofs[2];
    cl.onground = (EV2(p)->flags & HL_FL_ONGROUND) != 0;
    cl.inwater = EV2(p)->waterlevel > 1;
    cl.stats[STAT_HEALTH] = (int)EV2(p)->health > 0 ? (int)EV2(p)->health : 0;
    cl.stats[STAT_ARMOR] = (int)EV2(p)->armorvalue;
    /* (the kick of the game's, and of the guns' which dies away here) */
    for (i = 0; i < 3; i++) {
	cl.punchangle[i] -= cl.punchangle[i] * 10 * (float)host_frametime;
	if (EV1(p)->punchangle[i])
	    cl.punchangle[i] = EV1(p)->punchangle[i];
	if (fabsf(cl.punchangle[i]) < 0.01f)
	    cl.punchangle[i] = 0;
    }
    if (hl_hud.shake > 0) {
	const float s = hl_hud.shakeamp * hl_hud.shake / (hl_hud.shaketime + 0.001f);
	hl_hud.shake -= (float)host_frametime;
	cl.punchangle[ROLL] = HL_RandomFloat(-s, s) * 0.25f;
	cl.punchangle[PITCH] = HL_RandomFloat(-s, s) * 0.1f;
    }

    if (hl_hud.fade.color[3] && (hl_hud.fade.end > 0 || (hl_hud.fade.flags & 4))) {
	const float now = (float)hls.time;
	const float life = hl_hud.fade.end - hl_hud.fade.start;
	float a = 0;
	if (hl_hud.fade.flags & 4)	/* it stays */
	    a = 1;
	else if (hl_hud.fade.flags & 1) {	/* out: it comes */
	    a = life > 0 ? (now - hl_hud.fade.start) / life : 1;
	    if (now > hl_hud.fade.end + hl_hud.fade.hold)
		a = 0;
	} else {			/* in: it goes */
	    a = now < hl_hud.fade.start + hl_hud.fade.hold ? 1
		: life > 0 ? 1 - (now - hl_hud.fade.start - hl_hud.fade.hold) / life : 0;
	}
	a = a < 0 ? 0 : a > 1 ? 1 : a;
	c->percent = (int)(a * hl_hud.fade.color[3]);
	c->destcolor[0] = hl_hud.fade.color[0];
	c->destcolor[1] = hl_hud.fade.color[1];
	c->destcolor[2] = hl_hud.fade.color[2];
	if (!a && now > hl_hud.fade.end + hl_hud.fade.hold)
	    hl_hud.fade.color[3] = 0;
    }

    if (EV2(p)->effects & EF_DIMLIGHT) {	/* his lamp */
	vec3_t eye, f, r, u, end;
	hl_move_t tr;
	VectorAdd(EV1(p)->origin, EV2(p)->view_ofs, eye);
	AngleVectors(cl.viewangles, f, r, u);
	VectorMA(eye, 1500, f, end);
	tr = HL_Move(eye, vec3_origin, vec3_origin, end, HL_TRACE_NORMAL, p);
	VectorMA(tr.endpos, -8, f, end);
	HL_Light(end, 160, 0.001f, 1);
    }
}

qboolean
HL_ModelShines(int index)
{
    int i;

    for (i = 1; i < hls.num_edicts; i++)
	if (!HL_Edict(i)->isfree && EV2(HL_Edict(i))->modelindex == index
	    && EV2(HL_Edict(i))->rendermode == HL_RENDER_ADD)
	    return true;
    return false;
}

float
HL_ViewFov(void)
{
    static float was;
    float now = hls.active ? EV3(HL_PLAYER)->fov : 0;

    if (now >= 90 || now < 5)
	now = 0;
    if (now != was)
	vid.recalc_refdef = true;
    was = now;
    return now;
}

void
HL_ReadFromServer(void)
{
    const leafbits_t *pvs;
    vec3_t eye;
    int i;

    cl.oldtime = cl.time;
    cl.time = hls.time;
    cl.mtime[1] = cl.mtime[0];
    cl.mtime[0] = hls.time;
    scr_centertime_start += (float)host_frametime;
    if (hl_hud.weaponshown > 0)
	hl_hud.weaponshown -= (float)host_frametime;
    cls.signon = SIGNONS;
    cls.state = ca_active;
    if (!hls.active)
	return;

    HL_PlayerState();
    cl_numvisedicts = 0;
    if (hls.view && !hls.view->isfree) {
	/* through a camera */
	entity_t *ent = &cl_entities[1];
	VectorAdd(EV1(hls.view)->origin, EV2(hls.view)->view_ofs, ent->origin);
	VectorCopy(EV1(hls.view)->angles, ent->angles);
	ent->angles[PITCH] = EV1(hls.view)->angles[PITCH];
	if (EV2(hls.view)->modelindex > 0 && hls.models[EV2(hls.view)->modelindex]
	    && hls.models[EV2(hls.view)->modelindex]->type == mod_studio)
	    ent->angles[PITCH] = -ent->angles[PITCH];
	cl.intermission = 4;
    } else if (cl.intermission == 4)
	cl.intermission = 0;
    HL_ViewWeapon();

    VectorCopy(cl_entities[1].origin, eye);
    if (cl.intermission != 4)
	eye[2] += cl.viewheight;
    pvs = Mod_LeafPVS(hls.worldmodel, Mod_PointInLeaf(hls.worldmodel, eye));
    for (i = 2; i < hls.num_edicts; i++) {
	hl_edict_t *e = (HL_Edict(i));
	int j;
	if (e->isfree)
	    continue;
	if (EV2(e)->flags & HL_FL_CUSTOMENTITY) {
	    HL_ShowBeam(e);
	    continue;
	}
	if (EV2(e)->modelindex <= 0 || EV2(e)->modelindex >= HL_MODELS
	    || !hls.models[EV2(e)->modelindex] || (EV2(e)->effects & HL_EF_NODRAW))
	    continue;
	if (e->num_leafs <= hl_layout.leafs && EV2(e)->movetype != HL_MOVE_FOLLOW) {
	    for (j = 0; j < e->num_leafs; j++)
		if (HL_Leafs(e)[j] >= 0 && Mod_TestLeafBit(pvs, HL_Leafs(e)[j]))
		    break;
	    if (j == e->num_leafs)
		continue;
	}
	HL_ShowEntity(i, e);
	if (EV2(e)->effects & EF_MUZZLEFLASH) {
	    HL_Light(EV1(e)->origin, 200, 0.05f, i);
	    EV2(e)->effects &= ~EF_MUZZLEFLASH;
	}
	if (EV2(e)->effects & EF_BRIGHTLIGHT)
	    HL_Light(EV1(e)->origin, 400, 0.001f, i);
	if (EV2(e)->effects & (EF_DIMLIGHT | HL_EF_LIGHT))
	    HL_Light(EV1(e)->origin, 200, 0.001f, i);
    }
    HL_ShowSprites();
    HL_Speak();
    CL_UpdateTEnts();
}

/*
===============================================================================

NUMBERS

===============================================================================
*/
void
HL_DrawHud(void)
{
    const int scale = SCR_GetUIScale();
    const int line = vid.height - 14 * scale;
    char s[64];

    if (!hls.active || cl.intermission || key_dest == key_menu || scr_drawloading)
	return;
    if (hl_hud.weaponshown > 0) {
	const char *n = hl_hud.pick;
	if (!strncmp(n, "weapon_", 7))
	    n += 7;
	strlcpy(s, n, sizeof(s));
	Draw_StringScaled((vid.width - (int)strlen(s) * 8 * scale) / 2,
			  vid.height - 40 * scale, s, scale);
    }
    if (hl_hud.hidden & 4)
	return;
    snprintf(s, sizeof(s), "+%d", cl.stats[STAT_HEALTH]);
    Draw_StringScaled(8 * scale, line, s, scale);
    if (hl_hud.battery > 0) {
	snprintf(s, sizeof(s), "[%d]", hl_hud.battery);
	Draw_StringScaled(56 * scale, line, s, scale);
    }
    if (hl_hud.flashlight) {
	snprintf(s, sizeof(s), "lamp %d", hl_hud.flashbat);
	Draw_StringScaled(8 * scale, line - 10 * scale, s, scale);
    }
    if (hl_hud.weapon && hl_weapons[hl_hud.weapon].name[0]) {
	const hl_weapon_t *w = &hl_weapons[hl_hud.weapon];
	int n = 0;
	s[0] = 0;
	if (w->ammo1 >= 0 && hl_hud.clip >= 0)
	    n = snprintf(s, sizeof(s), "%d|%d", hl_hud.clip, hl_ammo[w->ammo1 & 31]);
	else if (w->ammo1 >= 0)
	    n = snprintf(s, sizeof(s), "%d", hl_ammo[w->ammo1 & 31]);
	if (w->ammo2 >= 0)
	    snprintf(s + n, sizeof(s) - n, " %d", hl_ammo[w->ammo2 & 31]);
	Draw_StringScaled(vid.width - ((int)strlen(s) + 1) * 8 * scale, line, s, scale);
	if (!(hl_hud.hidden & 1))
	    Draw_StringScaled(vid.width / 2 - 4 * scale, vid.height / 2 - 4 * scale, "+",
			      scale);
    }
}
