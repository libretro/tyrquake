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

#include "forget.h"
#include "compat/strl.h"

#include "quakedef.h"
#include "rhi.h"
#include "bgmusic.h"
#include "client.h"
#include "cmd.h"
#include "common.h"
#include "console.h"
#include "draw.h"
#include "hl_decal.h"
#include "hl_hud.h"
#include "hl_net.h"
#include "hl_pieces.h"
#include "host.h"
#include "keys.h"
#include "r_shared.h"
#include "screen.h"
#include "snd_room.h"
#include "sound.h"
#include "sys.h"
#include "view.h"

#define HL_SPRITES  96		/* flashes and smoke, that come and go */
#define HL_SPEAKERS 16
#define HL_WORDS    24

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
    int falls;			/* so much faster in a second, until it lands */
    int alpha, mode;
    byte color[3];
} hl_sprite_t;
static hl_sprite_t hl_sprites[HL_SPRITES];
#define HL_FLAMES "sprites/muzzleflash%d.spr"
static entity_t hl_spriteents[HL_SPRITES];
static hl_look_t hl_spritelooks[HL_SPRITES];

/* What the client keeps of a beam; one that follows something leaves lines */
enum { BEAM_FREE, BEAM_LINE, BEAM_RING, BEAM_CYLINDER, BEAM_DISK, BEAM_TORUS, BEAM_FOLLOW };
#define HL_BEAMS 128
typedef struct {
    int kind, model;
    int ends[2];		/* whom it is tied to, or 0 */
    vec3_t from, to;
    float start, die, life;
    float width, noise, bright, rate, scroll;
    int frame, fades, serial, colour;
} hl_kept_beam_t;
static hl_kept_beam_t hl_kept[HL_BEAMS];
static hl_beam_t hl_beams[HL_BEAMS + 64];	/* as they are shown */
static int hl_num_beams;

/* Whose mouth moves to what he says */
#define HL_VOICES 16
typedef struct {
    int ent;			/* 0: free */
    float start;
    char name[64];
} hl_voice_t;
static hl_voice_t hl_voices[HL_VOICES];
static int hl_voicepitch[HL_VOICES];	/* in a hundred */

/* The players: how they walk, and what they carry */
typedef struct {
    model_t *model;		/* the one he has chosen, or NULL */
    hl_dress_t legs, gun;
    hl_look_t gunlook;
    vec3_t was;			/* where he was, */
    double when;		/* and when that was */
    float yaw;			/* the way his legs go */
} hl_person_t;
static hl_person_t hl_people[HL_MAXPLAYERS + 1];

extern qboolean sb_showscores;
static int hl_duck, hl_attack2, hl_reload;
static int hl_room;
/* The view is shaken: so often a second it goes for another place; how far it
 * is on its way from the last one, which it has by now or not */
static struct { float often, way, from[2], to[2]; } hl_shake;
static float hl_crossangle[2];	/* where the game aims beside the middle */
static char hl_msgnames[256][32];
static char *hl_sentences;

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

/* One button of the pad for two: ahead, and among several the score */
static void
HL_LookScoreDown_f(void)
{
    if (hl_net.maxplayers > 1)
	sb_showscores = true;
    else
	Cbuf_InsertText("centerview\n");
}
static void HL_LookScoreUp_f(void) { sb_showscores = false; }

static void HL_InvNext_f(void) { if (hls.active) HL_HudChoose(-1, 1); }
static void HL_InvPrev_f(void) { if (hls.active) HL_HudChoose(-1, -1); }

void
HL_ClientInit(void)
{
    Cmd_AddCommand("+duck", HL_DuckDown_f);
    Cmd_AddCommand("+lookscore", HL_LookScoreDown_f);
    Cmd_AddCommand("-lookscore", HL_LookScoreUp_f);
    Cmd_AddCommand("-duck", HL_DuckUp_f);
    Cmd_AddCommand("+attack2", HL_Attack2Down_f);
    Cmd_AddCommand("-attack2", HL_Attack2Up_f);
    Cmd_AddCommand("+reload", HL_ReloadDown_f);
    Cmd_AddCommand("-reload", HL_ReloadUp_f);
    Cmd_AddCommand("invnext", HL_InvNext_f);
    Cmd_AddCommand("invprev", HL_InvPrev_f);
    HL_HudInit();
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
    cmd->lightlevel = (byte)qclamp(R_LightPoint(cl_entities[hl_net.me].origin), 0, 255);

    if (!HL_HudFire((in_attack.state & 3) != 0) && (in_attack.state & 3))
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
	HL_HudChoose(impulse - 1 > 4 ? 4 : impulse - 1, 1);
    else if (impulse == 10)
	HL_HudChoose(-1, 1);
    else if (impulse == 12)
	HL_HudChoose(-1, -1);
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
/* and how: "word(p110 v80 s10 e90 t20)" is higher, not so loud, without its
 * beginning and end, and quicker, all in a hundred */
enum { SAID_PITCH = 0, SAID_VOLUME, SAID_START, SAID_END, SAID_TIME, SAID_COUNT };
typedef struct {
    int pitch;			/* his */
    byte how[HL_WORDS][8];	/* (SAID_COUNT of them) */
} hl_speech_t;
static hl_speech_t hl_speech[HL_SPEAKERS];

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

/* He says this now, or nothing (NULL) */
static void
HL_Voice(int ent, const char *name, int pitch)
{
    hl_voice_t *v = NULL;
    int i;

    for (i = 0; i < HL_VOICES; i++)
	if (hl_voices[i].ent == ent)
	    v = &hl_voices[i];
    for (i = 0; !v && name && i < HL_VOICES; i++)
	if (!hl_voices[i].ent)
	    v = &hl_voices[i];
    if (!v || ent < 1 || ent == hl_net.me)
	return;
    memset(v, 0, sizeof(*v));
    if (!name)
	return;
    v->ent = ent;
    v->start = (float)hls.time;
    strlcpy(v->name, name, sizeof(v->name));
    hl_voicepitch[v - hl_voices] = pitch;
}

/* How far his mouth is open: as loud as he is just now */
static byte
HL_Mouth(int ent)
{
    int i;

    for (i = 0; i < HL_VOICES; i++)
	if (hl_voices[i].ent == ent) {
	    const float now = ((float)hls.time - hl_voices[i].start)
		* (float)hl_voicepitch[i] * 0.01f;
	    const int loud = S_Loudness(S_PrecacheSound(hl_voices[i].name), now);
	    if (loud < 0)
		hl_voices[i].ent = 0;	/* it is over */
	    return (byte)(loud < 0 ? 0 : loud > 255 ? 255 : loud);
	}
    return 0;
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

/* What is in brackets, from @s on; returns where it ends */
static const char *
HL_HowSaid(const char *s, byte *how)
{
    static const char keys[] = "pvset";

    while (*s && *s != ')' && *s != '}') {
	const char *key = strchr(keys, *s);
	if (key && isdigit((unsigned char)s[1])) {
	    const int n = atoi(s + 1);
	    how[key - keys] = (byte)(n > 255 ? 255 : n);
	}
	s++;
    }
    return *s ? s + 1 : s;
}

static void
HL_Say(int ent, int channel, const char *sentence, const float *org, float volume,
       float attenuation, int pitch)
{
    byte how[8] = { 100, 100, 0, 100, 0, 0, 0, 0 };	/* of those to come */
    hl_speech_t *said;
    char line[512], dir[32] = "vox/";
    hl_speaker_t *sp = NULL;
    const char *s, *slash;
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
    said = &hl_speech[sp - hl_speakers];
    memset(said, 0, sizeof(*said));
    said->pitch = pitch;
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
	const char *last = slash, *c;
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
	if (*s == '(' || *s == '{') {	/* how the rest is said */
	    s = HL_HowSaid(s + 1, how);
	    continue;
	}
	while (*s && !isspace((unsigned char)*s) && *s != '(' && *s != ',' && *s != '.') {
	    if (n < sizeof(word) - 1)
		word[n++] = *s;
	    s++;
	}
	if (n && sp->count < HL_WORDS) {
	    memcpy(said->how[sp->count], how, sizeof(how));
	    if (*s == '(')		/* how this one is */
		s = HL_HowSaid(s + 1, said->how[sp->count]);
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

/* (the player is always at his own ears) */
static int
HL_Ears(int ent)
{
    return ent == hl_net.me ? cl.viewentity : ent;
}

/* A sound goes with what makes it, where that is anything */
static qboolean
HL_WhereIs(int ent, vec3_t org)
{
    const hl_edict_t *e;
    int i;

    if (ent <= 0 || ent >= hls.num_edicts || ent == cl.viewentity)
	return false;
    e = HL_Edict(ent);
    if (e->isfree || !EV2(e)->modelindex)
	return false;
    for (i = 0; i < 3; i++)
	org[i] = EV1(e)->origin[i] + (EV2(e)->mins[i] + EV2(e)->maxs[i]) * 0.5f;
    return true;
}

static void
HL_Speak(void)
{
    int i;

    for (i = 0; i < HL_SPEAKERS; i++) {
	hl_speaker_t *sp = &hl_speakers[i];
	const hl_speech_t *said = &hl_speech[i];
	if (!sp->count)
	    continue;
	sp->wait -= (float)host_frametime;
	while (sp->wait <= 0) {
	    s_voice_t v;
	    const byte *how;
	    const char *w;
	    if (sp->next == sp->count) {
		sp->count = 0;
		break;
	    }
	    how = said->how[sp->next];
	    w = sp->words[sp->next++];
	    if (!*w) {
		sp->wait += 0.25f;
		continue;
	    }
	    if (sp->ent > 0 && sp->ent < hls.num_edicts && !HL_Edict(sp->ent)->isfree)
		VectorCopy(EV1(HL_Edict(sp->ent))->origin, sp->org);
	    v.entnum      = HL_Ears(sp->ent);
	    v.entchannel  = sp->channel;
	    v.sfx         = S_PrecacheSound(w);
	    VectorCopy(sp->org, v.origin);
	    v.volume      = sp->volume * (float)how[SAID_VOLUME] * 0.01f;
	    v.attenuation = sp->attenuation;
	    v.pitch       = qclamp(how[SAID_PITCH] + said->pitch - 100, 1, 255);
	    v.start       = qmin((int)how[SAID_START], 99);
	    v.end         = qclamp((int)how[SAID_END], v.start + 1, 100);
	    v.squeeze     = qmin((int)how[SAID_TIME], 90);
	    v.volume      = qmin(v.volume, 1.0f);
	    sp->wait += HL_SoundLength(w) * (float)(v.end - v.start)
		* (float)(100 - v.squeeze) / (float)(v.pitch * 100);
	    S_StartVoice(&v);
	    if (sp->channel == 2)
		HL_Voice(sp->ent, w, v.pitch);
	}
    }
}

void
HL_ClientSound(int ent, int channel, const char *sample, const float *org,
	       float volume, float attenuation, int flags, int pitch)
{
    s_voice_t v;
    int i;

    if (!sample || !*sample)
	return;
    if (channel == 5)		/* (a stream is a voice like another) */
	channel = 2;
    volume = qclamp(volume, 0.0f, 1.0f);
    if (pitch < 1 || pitch > 255)
	pitch = 100;
    if (flags & HL_SND_STOP) {
	S_StopSound(HL_Ears(ent), channel);
	if (channel == 2)
	    HL_Voice(ent, NULL, 0);
	for (i = 0; i < HL_SPEAKERS; i++)
	    if (hl_speakers[i].ent == ent && hl_speakers[i].channel == channel)
		hl_speakers[i].count = 0;
	return;
    }
    if (*sample == '!') {
	for (i = 0; (flags & HL_SND_CHANGE) && i < HL_SPEAKERS; i++)
	    if (hl_speakers[i].count && hl_speakers[i].ent == ent
		&& hl_speakers[i].channel == channel) {
		if (flags & HL_SND_VOLUME)
		    hl_speakers[i].volume = volume;
		if (flags & HL_SND_PITCH)
		    hl_speech[i].pitch = pitch;
		return;
	    }
	HL_Say(ent, channel, sample + 1, org, volume, attenuation, pitch);
	return;
    }
    if (*sample == '*')
	sample++;
    v.sfx = S_PrecacheSound(sample);
    if ((flags & HL_SND_CHANGE)
	&& S_ChangeVoice(HL_Ears(ent), channel, v.sfx, flags & HL_SND_VOLUME ? volume : -1.0f,
			 flags & HL_SND_PITCH ? pitch : 0))
	return;
    if (channel == 2) {
	for (i = 0; i < HL_SPEAKERS; i++)
	    if (hl_speakers[i].ent == ent && hl_speakers[i].channel == channel)
		hl_speakers[i].count = 0;
	HL_Voice(ent, sample, pitch);
    }
    v.entnum      = HL_Ears(ent);
    /* (what the level itself makes, as bullets do on it, goes on at once) */
    v.entchannel  = ent ? channel : 0;
    VectorCopy(org, v.origin);
    v.volume      = volume;
    v.attenuation = attenuation;
    v.pitch       = pitch;
    v.start       = 0;
    v.end         = 100;
    v.squeeze     = 0;
    S_StartVoice(&v);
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

/* The way of a bullet, as a line of specks */
static void
HL_Tracer(const vec3_t from, const vec3_t to, float life, byte colour)
{
    vec3_t dir, p;
    float len;
    int i, n;

    VectorSubtract(to, from, dir);
    len = VectorNormalize(dir);
    n = (int)(len / 6);
    if (n > 256)
	n = 256;
    for (i = 0; i <= n; i++) {
	VectorMA(from, n ? len * i / n : 0, dir, p);
	R_AddSpeck(p, colour, life);
    }
}

static qboolean
HL_IsSprite(int model)
{
    return model > 0 && model < HL_MODELS && hls.models[model]
	&& hls.models[model]->type == mod_sprite;
}

/* One in the place of which another may be put is the one that ends first */
static hl_kept_beam_t *
HL_AddBeam(int kind, int model, const vec3_t from, const vec3_t to, float life)
{
    hl_kept_beam_t *b = NULL;
    int i;

    if (!HL_IsSprite(model))
	return NULL;
    for (i = 0; i < HL_BEAMS; i++) {
	if (hl_kept[i].kind == BEAM_FREE) {
	    b = &hl_kept[i];
	    break;
	}
	if (hl_kept[i].kind != BEAM_FOLLOW && (!b || hl_kept[i].die < b->die))
	    b = &hl_kept[i];
    }
    if (!b)
	return NULL;
    memset(b, 0, sizeof(*b));
    b->kind = kind;
    b->model = model;
    VectorCopy(from, b->from);
    VectorCopy(to, b->to);
    b->start = (float)hls.time;
    b->life = life;
    b->die = b->start + life;
    b->width = 1;
    b->bright = 1;
    b->colour = 0xffffff;
    return b;
}

static const byte light_white[3] = { 255, 255, 255 };
static const byte light_shot[3] = { 255, 190, 70 };
static const byte light_blast[3] = { 255, 235, 160 };

static dlight_t *
HL_Light(const vec3_t org, float radius, float life, int key, const byte *rgb)
{
    int i;
    dlight_t *dl = CL_AllocDlight(key);

    VectorCopy(org, dl->origin);
    dl->radius = radius;
    dl->die = life;
    for (i = 0; i < 3; i++)
	dl->own[i] = rgb[i] / 510.0f;
    dl->color = dl->own;
    return dl;
}

int
HL_ReadByte(hl_read_t *r)
{
    return r->p < r->end ? *r->p++ : 0;
}

int
HL_ReadShort(hl_read_t *r)
{
    int v = HL_ReadByte(r);

    v |= HL_ReadByte(r) << 8;
    return (short)v;
}

void
HL_ReadCoords(hl_read_t *r, vec3_t v)
{
    v[0] = HL_ReadShort(r) * 0.125f;
    v[1] = HL_ReadShort(r) * 0.125f;
    v[2] = HL_ReadShort(r) * 0.125f;
}

const char *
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

/* Specks that are thrown and fall, each with two more behind it */
static void
HL_Streaks(const vec3_t org, const vec3_t dir, int colour, int count, float speed, float random)
{
    static const byte colours[5][3] = {
	{ 255, 255, 255 }, { 255, 0, 0 }, { 0, 255, 0 }, { 0, 0, 255 }, { 255, 220, 120 }
    };
    const byte *const rgb = colours[colour >= 0 && colour < 4 ? colour : 4];
    const int c = HL_Colour(rgb[0], rgb[1], rgb[2]);
    vec3_t vel, at;
    int i, k;

    for (i = 0; i < count; i++) {
	const float life = HL_RandomFloat(0.2f, 0.6f);

	for (k = 0; k < 3; k++)
	    vel[k] = dir[k] * speed + HL_RandomFloat(-random, random);
	for (k = 0; k < 3; k++) {
	    VectorMA(org, k * -0.008f, vel, at);
	    R_ThrowSpeck(at, vel, c, life);
	}
    }
}

static const hl_edict_t *
HL_EdictOf(int code)
{
    const int num = code & 0xfff;

    return num > 0 && num < hls.num_edicts && !HL_Edict(num)->isfree ? HL_Edict(num) : NULL;
}

static qboolean
HL_BeamEnd(int code, vec3_t org)
{
    const int num = code & 0xfff, att = (code >> 12) & 15;
    const hl_edict_t *e = HL_EdictOf(code);

    if (!e)
	return false;
    if (num == hl_net.me) {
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

/* Blood where somebody is hit: a cloud of it, and drops that fall */
static void
HL_BloodSprites(const vec3_t org, int cloud, int drop, int colour, int size)
{
    static const byte colours[2][3] = { { 150, 10, 5 }, { 160, 160, 30 } };
    const byte *const rgb = colours[colour == 195];
    hl_sprite_t *s;
    int i, k;

    size = qclamp(size, 1, 32);
    s = HL_AddSprite(cloud, org, size * 0.033f, 40, 0, HL_RENDER_TEXTURE, 255);
    if (!s) {
	R_RunParticleEffect((float *)org, (float *)vec3_origin, colour == 195 ? 193 : 73,
			    5 + size * 3);
	return;
    }
    memcpy(s->color, rgb, 3);
    for (i = 4 + size / 2; i; i--) {
	s = HL_AddSprite(drop, org, size * HL_RandomFloat(0.04f, 0.065f), 0, 1.5f,
			 HL_RENDER_TEXTURE, 255);
	if (!s)
	    break;
	memcpy(s->color, rgb, 3);
	for (k = 0; k < 2; k++)
	    s->vel[k] = HL_RandomFloat(-90, 90);
	s->vel[2] = HL_RandomFloat(-20, 100);
	s->falls  = 400;
    }
}

/* The flame before a gun, for as long as a frame: at a place of its model's */
static void
HL_MuzzleFlame(int ent, int place, int type)
{
    char name[40];
    vec3_t org;
    hl_sprite_t *s;

    snprintf(name, sizeof(name), HL_FLAMES, abs(type) % 10 % 3 + 1);
    if (ent == hl_net.me) {
	/* (his own is where the view was: it goes with that) */
	vec3_t at, f, r, u;
	if (!R_StudioAttachment(&cl.viewent, place, at))
	    return;
	VectorSubtract(at, r_origin, at);
	AngleVectors(cl.viewangles, f, r, u);
	VectorAdd(EV1(HL_ME)->origin, EV2(HL_ME)->view_ofs, org);
	VectorMA(org, DotProduct(at, vpn), f, org);
	VectorMA(org, DotProduct(at, vright), r, org);
	VectorMA(org, DotProduct(at, vup), u, org);
    } else if (!HL_BeamEnd((ent & 0xfff) | (place + 1) << 12, org))
	return;
    s = HL_AddSprite(HL_ModelIndex(name, false), org,
		     type >= 10 ? abs(type) / 10 * 0.1f : 0.5f, 100, 0.03f, HL_RENDER_ADD, 255);
    if (!s)
	return;
    s->start -= HL_RandomLong(0, 3) * 0.01f;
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
	HL_Light(o, 350, 0.5f, 0, light_blast);
    if (!(flags & 8))
	R_RunParticleEffect(o, (float *)vec3_origin, 107, 30);
    if (!(flags & 4))
	HL_ClientSound(0, 0, sounds[HL_RandomLong(0, 2)], o, 1, 0.3f, 0, 100);
}

/* What all beams are told of but where they are; it may have found no room */
static void
HL_ReadBeam(hl_read_t *r, hl_kept_beam_t *b)
{
    int v[10], i;

    for (i = 0; i < 10; i++)
	v[i] = HL_ReadByte(r);
    if (!b)
	return;
    b->frame = v[0];
    b->rate = v[1] * 0.1f;
    b->life = v[2] * 0.1f;
    b->die = b->start + b->life;
    b->width = v[3] * 0.1f;
    b->noise = v[4] * 0.01f;
    b->colour = v[5] << 16 | v[6] << 8 | v[7];
    b->bright = v[8] / 255.0f;
    b->scroll = v[9] * 0.1f;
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
	int s = 0, e = 0, life, width, noise;
	qboolean ok = true;
	hl_kept_beam_t *beam;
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
	    life = HL_ReadByte(r);
	    width = HL_ReadByte(r);
	    noise = HL_ReadByte(r);
	    beam = HL_AddBeam(BEAM_LINE, HL_ReadShort(r), a, b, life * 0.1f);
	    if (beam) {
		beam->width = width * 0.1f;
		beam->noise = noise * 0.01f;
	    }
	    break;
	}
	i = HL_ReadShort(r);
	beam = ok ? HL_AddBeam(type == 24 ? BEAM_RING : BEAM_LINE, i, a, b, 0) : NULL;
	HL_ReadBeam(r, beam);
	if (beam) {
	    beam->ends[0] = s;
	    beam->ends[1] = e;
	}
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
	s = HL_AddSprite(i, a, j * 0.1f, (float)k, 0, HL_RENDER_ALPHA, 255);
	if (s) {
	    s->vel[2] = 30;
	    /* (of two greys: each one takes tables of its own) */
	    s->color[0] = s->color[1] = s->color[2] = (byte)(HL_RandomLong(0, 1) ? 32 : 24);
	}
	break;
    }
    case 6:			/* a bullet seen going by */
	HL_ReadCoords(r, a);
	HL_ReadCoords(r, b);
	HL_Tracer(a, b, 0.05f, HL_Colour(255, 220, 120));
	break;
    case 9:
	HL_ReadCoords(r, a);
	HL_Sparks(a, vec3_origin, 15);
	HL_Light(a, 80, 0.05f, 0, light_shot);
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
	int count, life, scale, vel, noise;
	vec3_t d;
	HL_ReadCoords(r, a);
	HL_ReadCoords(r, b);
	i = HL_ReadShort(r);
	count = HL_ReadByte(r);
	life = HL_ReadByte(r);
	scale = HL_ReadByte(r);
	vel = HL_ReadByte(r) * 10;
	noise = HL_ReadByte(r) * 10;
	VectorSubtract(b, a, d);
	VectorNormalize(d);
	for (j = 0; j < count; j++) {
	    hl_sprite_t *s = HL_AddSprite(i, a, scale * 0.1f, 0, life * 0.1f + 0.5f,
					  HL_RENDER_ADD, 220);
	    if (!s)
		break;
	    for (k = 0; k < 3; k++)
		s->vel[k] = d[k] * vel + HL_RandomFloat((float)-noise, (float)noise);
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
	HL_Tracer(a, b, 0.1f, HL_Colour(255, 255, 255));
	i = HL_ReadShort(r);
	i = HL_ReadShort(r);
	HL_AddSprite(i, b, 1, 10, 0, HL_RENDER_ADD, 255);
	break;
    case 19:			/* rings that grow: ... */
    case 20:
    case 21:
	HL_ReadCoords(r, a);
	HL_ReadCoords(r, b);
	i = HL_ReadShort(r);
	HL_ReadBeam(r, HL_AddBeam(type == 19 ? BEAM_TORUS : type == 20 ? BEAM_DISK
				  : BEAM_CYLINDER, i, a, b, 0));
	break;
    case 22: {			/* what follows somebody */
	hl_kept_beam_t *beam;
	i = HL_ReadShort(r);
	j = HL_ReadShort(r);
	beam = HL_BeamEnd(i, a) ? HL_AddBeam(BEAM_FOLLOW, j, a, a, 0) : NULL;
	j = HL_ReadByte(r);
	k = HL_ReadByte(r);
	if (beam) {
	    beam->ends[0] = i;
	    beam->serial = HL_EdictOf(i)->serial;
	    beam->life = j * 0.1f;
	    beam->width = k * 0.1f;
	}
	i = HL_ReadByte(r) << 16;
	i |= HL_ReadByte(r) << 8;
	i |= HL_ReadByte(r);
	j = HL_ReadByte(r);
	if (beam) {
	    beam->colour = i;
	    beam->bright = j / 255.0f;
	}
	break;
    }
    case 99:			/* no more of somebody's */
	j = HL_ReadShort(r) & 0xfff;
	for (i = 0; i < HL_BEAMS; i++)
	    if ((hl_kept[i].ends[0] & 0xfff) == j && j)
		hl_kept[i].kind = BEAM_FREE;
	break;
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
	k = HL_ReadShort(r);
	HL_Streaks(a, b, i, qmin(j, 128), (float)k, (float)HL_ReadShort(r));
	break;
    case 27:
    case 28: {			/* ... that only models are lit by */
	dlight_t *dl;
	byte rgb[3];
	float life, reach;
	const int who = type == 28 ? HL_ReadShort(r) & 0xfff : 0;
	HL_ReadCoords(r, a);
	reach = type == 28 ? HL_ReadShort(r) * 0.125f : HL_ReadByte(r) * 10.0f;
	for (i = 0; i < 3; i++)
	    rgb[i] = (byte)HL_ReadByte(r);
	life = HL_ReadByte(r) * 0.1f;
	/* (it is apart from the one that he throws on the level) */
	dl = HL_Light(a, reach, life, who ? who | 0x1000 : 0, rgb);
	dl->decay = type == 28 ? HL_ReadShort(r) * 0.125f : HL_ReadByte(r) * 10.0f;
	dl->models = type == 28;
	break;
    }
    case 29:			/* text, at a place, in a colour */
	HL_HudText(r);
	break;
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
    case 13:			/* what is left on walls: a sign */
	HL_ReadCoords(r, a);
	i = HL_ReadShort(r);
	HL_ClientDecal(a, i, HL_ReadShort(r), true);
	break;
    case 104:			/* blood and soot */
    case 118:
	HL_ReadCoords(r, a);
	i = HL_ReadByte(r);
	HL_ClientDecal(a, type == 118 ? i + 256 : i, HL_ReadShort(r), false);
	break;
    case 116:
    case 117:
	HL_ReadCoords(r, a);
	i = HL_ReadByte(r);
	HL_ClientDecal(a, type == 117 ? i + 256 : i, 0, false);
	break;
    case 109:			/* a hole, with specks */
	HL_ReadCoords(r, a);
	i = HL_ReadShort(r);
	HL_ClientDecal(a, HL_ReadByte(r), i, false);
	HL_Sparks(a, vec3_origin, 4);
	break;
    case 112:			/* a player's own paint */
	HL_ReadByte(r);
	HL_ReadCoords(r, a);
	i = HL_ReadShort(r);
	HL_ClientDecal(a, HL_ClientDecalIndex("{lambda06"), i, false);
	break;
    case 105: {			/* water that fizzes */
	const hl_edict_t *e = HL_EdictOf(HL_ReadShort(r));
	i = HL_ReadShort(r);
	j = HL_ReadByte(r);
	if (e)
	    HL_Bubbles(EV2(e)->absmin, EV2(e)->absmax,
		       EV2(e)->absmax[2] - EV2(e)->absmin[2], i, j + 1, 0, false);
	break;
    }
    case 106: {			/* a shell, thrown out */
	float yaw;
	HL_ReadCoords(r, a);
	HL_ReadCoords(r, b);
	yaw = HL_ReadByte(r) * (360.0f / 256);
	i = HL_ReadShort(r);
	j = HL_ReadByte(r);
	HL_Shell(i, a, b, yaw, j, HL_ReadByte(r) * 0.1f);
	break;
    }
    case 107: {			/* one model, thrown all over */
	float speed;
	HL_ReadCoords(r, a);
	speed = HL_ReadShort(r) * 0.125f;
	i = HL_ReadShort(r);
	j = HL_ReadShort(r);
	HL_Break(i, a, vec3_origin, vec3_origin, speed, qmax(j, 1),
		 HL_ReadByte(r) * 0.1f, 0);
	break;
    }
    case 108: {			/* what is broken, in pieces */
	vec3_t size;
	float random;
	int count, life;
	HL_ReadCoords(r, a);
	HL_ReadCoords(r, size);
	HL_ReadCoords(r, b);
	random = HL_ReadByte(r) * 10.0f;
	i = HL_ReadShort(r);
	count = HL_ReadByte(r);
	life = HL_ReadByte(r);
	HL_Break(i, a, size, b, random, count, life * 0.1f, HL_ReadByte(r));
	break;
    }
    case 111:
	HL_ReadCoords(r, a);
	HL_Sparks(a, vec3_origin, 6);
	break;
    case 113:			/* bubbles */
    case 114: {			/* ... behind something */
	float height;
	HL_ReadCoords(r, a);
	HL_ReadCoords(r, b);
	height = HL_ReadShort(r) * 0.125f;
	i = HL_ReadShort(r);
	j = HL_ReadByte(r);
	HL_Bubbles(a, b, height, i, j, HL_ReadShort(r) * 0.125f, type == 114);
	break;
    }
    case 115: {			/* blood that flies */
	int cloud, drop, colour;
	HL_ReadCoords(r, a);
	cloud = HL_ReadShort(r);
	drop = HL_ReadShort(r);
	colour = HL_ReadByte(r);
	HL_BloodSprites(a, cloud, drop, colour, HL_ReadByte(r));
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
    int shells;			/* thrown out: 1, or of a shotgun, 2 and 3 */
} hl_event_t;

static const hl_event_t hl_events[] = {
    { "glock1", "weapons/pl_gun3.wav", 0, 3, 1, 2, 1, 1 },
    { "glock2", "weapons/pl_gun3.wav", 0, 3, 1, 2, 1, 1 },
    { "mp5", "weapons/hks%d.wav", 3, 5, 3, 2, 1, 1 },
    { "mp52", "weapons/glauncher%d.wav", 2, 2, 1, 10, 0, 0 },
    { "shotgun1", "weapons/sbarrel1.wav", 0, 1, 1, 5, 6, 2 },
    { "shotgun2", "weapons/dbarrel1.wav", 0, 2, 1, 10, 12, 3 },
    { "python", "weapons/357_shot%d.wav", 2, 2, 1, 10, 1, 0 },
    { "crossbow1", "weapons/xbow_fire1.wav", 0, 4, 1, 2, 0, 0 },
    { "crossbow2", "weapons/xbow_fire1.wav", 0, 4, 1, 2, 0, 0 },
    { "rpg", "weapons/rocketfire1.wav", 0, 3, 1, 5, 0, 0 },
    { "gauss", "weapons/gauss2.wav", 0, 6, 1, 2, 1, 0 },
    { "gaussspin", "ambience/pulsemachine.wav", 0, -1, 0, 0, 0, 0 },
    { "egon_fire", "weapons/egon_windup2.wav", 0, 5, 4, 0, 0, 0 },
    { "egon_stop", "weapons/egon_off1.wav", 0, 0, 1, 0, 0, 0 },
    { "firehornet", "agrunt/ag_fire%d.wav", 3, 5, 1, 2, 0, 0 },
    { "snarkfire", NULL, 0, 5, 1, 0, 0, 0 },
    { "tripfire", NULL, 0, 6, 1, 0, 0, 0 },
    { "crowbar", "weapons/cbar_miss1.wav", 0, 4, 1, 0, 0, 0 },
    { "train", NULL, 0, -1, 0, 0, 0, 0 }
};

static void
HL_ViewAnim(int sequence)
{
    hl_viewseq = sequence;
    hl_viewstart = (float)hls.time;
    hl_viewevent = -1;
}

/* What a shot of his leaves: his guns' are not the server's to tell */
static void
HL_BulletHole(const hl_move_t *tr, const char *gun)
{
    char name[16];

    if (!strcmp(gun, "gauss"))
	strlcpy(name, "{gaussshot1", sizeof(name));
    else if (EV2(tr->ent)->rendermode != HL_RENDER_NORMAL) {
	if (!strcmp(HL_STRING(EV1(tr->ent)->classname), "func_breakable"))
	    snprintf(name, sizeof(name), "{break%d", HL_RandomLong(1, 3));
	else
	    strlcpy(name, "{bproof1", sizeof(name));
    } else
	snprintf(name, sizeof(name), "{shot%d", HL_RandomLong(1, 5));
    HL_ClientDecal(tr->endpos, HL_ClientDecalIndex(name), HL_NUM(tr->ent), false);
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
	hl_edict_t *who;
	int j;
	if (strcasecmp(stem, ev->name))
	    continue;
	if (ev->sound) {
	    snprintf(sound, sizeof(sound), ev->sound,
		     HL_RandomLong(1, ev->sounds ? ev->sounds : 1));
	    HL_ClientSound(ent, 1, sound, org, 1, 0.8f, 0, 100);
	}
	if (!HL_IsPlayer(ent) || (ent != hl_net.me && HL_Edict(ent)->isfree))
	    break;
	who = HL_Edict(ent);
	if (ent == hl_net.me) {
	    if (ev->anims)
		HL_ViewAnim(ev->anim + (ev->anims > 1 ? HL_RandomLong(0, ev->anims - 1) : 0));
	    cl.punchangle[PITCH] -= ev->kick;
	}
	VectorAdd(EV1(who)->origin, EV2(who)->view_ofs, eye);
	AngleVectors(angles, f, r, u);
	if (ev->shots || ev->kick) {
	    VectorMA(eye, 16, f, end);
	    HL_Light(end, 200, 0.05f, ent, light_shot);
	}
	for (j = 1; j <= ev->shells; j++) {
	    /* (a shotgun's second and third are its one or two) */
	    const int shell = HL_ModelIndex(ev->shells > 1 ? "models/shotgunshell.mdl"
					    : "models/shell.mdl", false);
	    const float side = HL_RandomFloat(50, 70), high = HL_RandomFloat(100, 150);
	    vec3_t vel;
	    int k;
	    if (ev->shells > 1 && j == 1)
		continue;
	    for (k = 0; k < 3; k++) {
		end[k] = eye[k] - u[k] * 12 + f[k] * 20 + r[k] * 4;
		vel[k] = EV1(who)->velocity[k] + r[k] * side + u[k] * high + f[k] * 25;
	    }
	    HL_Shell(shell, end, vel, angles[YAW], ev->shells > 1 ? 2 : 1, 2.5f);
	}
	for (j = 0; j < ev->shots; j++) {
	    const float spread = ev->shots > 1 ? 0.08f : 0.01f;
	    hl_move_t tr;
	    int k;
	    for (k = 0; k < 3; k++)
		end[k] = eye[k] + 4096 * (f[k] + r[k] * HL_RandomFloat(-spread, spread)
					  + u[k] * HL_RandomFloat(-spread, spread));
	    tr = HL_Move(eye, vec3_origin, vec3_origin, end, HL_TRACE_NORMAL, who);
	    if (tr.fraction < 1 && tr.ent && EV2(tr.ent)->solid == SOLID_BSP) {
		HL_Sparks(tr.endpos, tr.normal, 5);
		HL_BulletHole(&tr, ev->name);
	    }
	    if (!strcmp(ev->name, "gauss")) {
		hl_kept_beam_t *b;
		VectorMA(eye, 6, r, eye);
		VectorMA(eye, -6, u, eye);
		b = HL_AddBeam(BEAM_LINE, HL_ModelIndex("sprites/smoke.spr", false),
			       eye, tr.endpos, 0.1f);
		if (b)
		    b->colour = 0xff8000;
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

/*
===============================================================================

MESSAGES

===============================================================================
*/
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

    if (HL_HudMessage(name, r))
	return;
    if (!strcmp(name, "TextMsg")) {
	const int dest = HL_ReadByte(r);
	const char *s = HL_ReadString(r);
	static char said[512];
	size_t n = 0;
	if (*s == '#')
	    s = HL_Title(s + 1);
	/* (what goes in the places for it comes behind) */
	for (; *s && n < sizeof(said) - 1; s++) {
	    if (s[0] == '%' && s[1] == 's') {
		const char *in = HL_ReadString(r);
		if (*in == '#')
		    in = HL_Title(in + 1);
		s++;
		while (*in && n < sizeof(said) - 1)
		    said[n++] = *in++;
	    } else
		said[n++] = *s;
	}
	said[n] = 0;
	s = said;
	if (dest == 4)
	    SCR_CenterPrint(s);
	else
	    Con_Printf("%s\n", s);
    } else if (!strcmp(name, "ScreenShake")) {
	const float amp = (unsigned short)HL_ReadShort(r) / 4096.0f;
	const float life = (unsigned short)HL_ReadShort(r) / 4096.0f;
	hl_hud.shakeamp = amp;
	hl_hud.shaketime = hl_hud.shake = life;
	hl_shake.often = (unsigned short)HL_ReadShort(r) / 256.0f;
    } else if (!strcmp(name, "ScreenFade")) {
	const float life = (unsigned short)HL_ReadShort(r) / 4096.0f;
	const float hold = (unsigned short)HL_ReadShort(r) / 4096.0f;
	hl_hud.fade.flags = HL_ReadShort(r);
	hl_hud.fade.start = (float)hls.time;
	hl_hud.fade.end = (float)hls.time + life;
	hl_hud.fade.hold = hold;
	for (i = 0; i < 4; i++)
	    hl_hud.fade.color[i] = (byte)HL_ReadByte(r);
    } else if (!strcmp(name, "SayText")) {
	const char *s;
	HL_ReadByte(r);
	s = HL_ReadString(r);
	Con_Printf("%s", *s == 2 ? s + 1 : s);	/* (2: his name is in his colour) */
	S_LocalSound("common/menu2.wav");
    } else if (!strcmp(name, "MOTD")) {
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
    case 8:			/* on the console */
	Con_Printf("%s", HL_ReadString(&r));
	break;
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
    case 37:
	hl_room = HL_ReadShort(&r);
	hl_room = hl_room > 0 && hl_room < ROOMS ? hl_room : 0;
	break;
    case 47:			/* (of a client's own: he is helped to aim) */
	hl_crossangle[0] = (signed char)HL_ReadByte(&r) * 0.2f;
	hl_crossangle[1] = (signed char)HL_ReadByte(&r) * 0.2f;
	break;
    default:
	break;
    }
}

void
HL_ClientAnew(void)
{
    hl_room = 0;
    memset(&hl_shake, 0, sizeof(hl_shake));
    memset(hl_crossangle, 0, sizeof(hl_crossangle));
}

/*
===============================================================================

THE VIEW

===============================================================================
*/
/* (it goes with the memory of the library, which it was read into) */
void
HL_ClientDropFiles(void)
{
    hl_sentences = NULL;
}

/* (who has joined has the names of the one he plays with) */
static void
HL_FlamesNewMap(void)
{
    char name[40];
    int i;

    for (i = 1; i <= 3 && !hl_net.joined; i++) {
	snprintf(name, sizeof(name), HL_FLAMES, i);
	if (HL_FileSize(name) > 0)
	    (void)HL_ModelIndex(name, true);
    }
}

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
    memset(hl_kept, 0, sizeof(hl_kept));
    memset(hl_voices, 0, sizeof(hl_voices));
    memset(hl_people, 0, sizeof(hl_people));
    hl_num_beams = 0;
    S_StopAllSounds(true);

    cl.maxclients = hl_net.maxplayers;
    cl.players = (player_info_t *)Hunk_Alloc(HL_MAXPLAYERS * sizeof(*cl.players));
    cl.protocol = PROTOCOL_VERSION_NQ;
    cl.viewentity = hl_net.me;
    cl.num_entities = HL_EDICTS;
    cl.worldmodel = cl_entities[0].model = hls.worldmodel;
    strlcpy(cl.mapname, hls.name, sizeof(cl.mapname));
    strlcpy(cl.levelname, hls.name, sizeof(cl.levelname));
    for (i = 0; i < 64; i++)
	cl_entities[i].colormap = vid.colormap;
    HL_HudNewMap();
    HL_DecalsNewMap();
    HL_PiecesNewMap();
    HL_FlamesNewMap();
    HL_FlamesNewMap();
    if (!hl_sentences)
	hl_sentences = (char *)HL_LoadFilePm("sound/sentences.txt", 0, &len);
}

static void
HL_DecalsState(state_t *st)
{
    static hl_place_t kept[HL_DECALS];
    int count = st->loading ? 0 : HL_KeepDecals(kept);

    State_Range(st, &count, 0, HL_DECALS);
    State_Words(st, kept, count * (int)(sizeof(kept[0]) / 4));
    if (st->loading && !st->failed)
	HL_PutDecals(kept, count);
}

/* A save state: what is seen and heard that the server does not know of.
 * (Written as it lies: this is only built where that is the same.) */
void
HL_ClientState(state_t *st)
{
    int i;

#define STATE_ALL(x) State_Block(st, &(x), (int)(sizeof(x) / 4))
    STATE_ALL(hl_looks);
    STATE_ALL(hl_seen);
    STATE_ALL(hl_viewlook);
    STATE_ALL(hl_viewseq);
    STATE_ALL(hl_viewstart);
    STATE_ALL(hl_viewevent);
    STATE_ALL(hl_speakers);
    STATE_ALL(hl_msgnames);
    STATE_ALL(hl_duck);
    STATE_ALL(hl_attack2);
    STATE_ALL(hl_reload);
#undef STATE_ALL
    HL_HudState(st);
    for (i = 0; i < HL_SPRITES && !st->failed; i++) {
	hl_sprite_t *s = &hl_sprites[i];
	State_Model(st, &s->model);
	State_Words(st, s->org, 3);
	State_Words(st, s->vel, 3);
	State_Word(st, &s->start);
	State_Word(st, &s->die);
	State_Word(st, &s->rate);
	State_Word(st, &s->scale);
	State_Range(st, &s->falls, 0, 2000);
	State_Word(st, &s->alpha);
	State_Word(st, &s->mode);
	State_Bytes(st, s->color, 3);
    }
    HL_DecalsState(st);
    if (!st->loading)
	return;
    for (i = 0; i < 256; i++)
	hl_msgnames[i][31] = 0;
    for (i = 0; i < HL_SPEAKERS; i++) {
	int j;
	hl_speakers[i].count = qclamp(hl_speakers[i].count, 0, HL_WORDS);
	hl_speakers[i].next = qclamp(hl_speakers[i].next, 0, HL_WORDS);
	for (j = 0; j < HL_WORDS; j++)
	    hl_speakers[i].words[j][39] = 0;
    }
}

/* What is heard, for a saved game: who is in the middle of a sentence, what
 * else sounds, and the music */
void
HL_HeardState(state_t *st, int version)
{
    int i, j;

    State_Block(st, hl_speakers, (int)(sizeof(hl_speakers) / 4));
    State_Block(st, hl_speech, (int)(sizeof(hl_speech) / 4));
    State_Block(st, hl_voices, (int)(sizeof(hl_voices) / 4));
    State_Words(st, hl_voicepitch, HL_VOICES);
    if (st->loading) {
	for (i = 0; i < HL_SPEAKERS; i++) {
	    hl_speakers[i].count = qclamp(hl_speakers[i].count, 0, HL_WORDS);
	    hl_speakers[i].next = qclamp(hl_speakers[i].next, 0, HL_WORDS);
	    for (j = 0; j < HL_WORDS; j++)
		hl_speakers[i].words[j][39] = 0;
	}
	for (i = 0; i < HL_VOICES; i++)
	    hl_voices[i].name[sizeof(hl_voices[i].name) - 1] = 0;
    }
    S_State(st, version < 4);
    BGM_State(st, version);
    /* (games from before it end here) */
    if (!st->loading || st->at < st->size)
	State_Range(st, &hl_room, 0, ROOMS - 1);
}

/* What is seen that the level does not know of, for a saved game: words, a
 * fade, the beams, and what his hands are at.  Models have other numbers in
 * a level that is made again: they go by name. */
void
HL_SeenState(state_t *st)
{
    char name[MAX_QPATH];
    int i, count = 0;

    if (!st->loading)
	for (i = 0; i < HL_BEAMS; i++)
	    if (hl_kept[i].kind != BEAM_FREE)
		count = i + 1;
    HL_HudState(st);
    State_Word(st, &hl_viewseq);
    State_Word(st, &hl_viewstart);
    State_Word(st, &hl_viewevent);
    State_Range(st, &count, 0, HL_BEAMS);
    for (i = 0; i < count && !st->failed; i++) {
	hl_kept_beam_t b = hl_kept[i];
	memset(name, 0, sizeof(name));
	if (!st->loading && b.kind != BEAM_FREE && b.model > 0 && b.model < HL_MODELS)
	    strlcpy(name, hls.models_name[b.model], sizeof(name));
	State_Words(st, &b, (int)(sizeof(b) / 4));
	State_String(st, name, sizeof(name));
	if (!st->loading || st->failed)
	    continue;
	b.model = b.kind != BEAM_FREE ? HL_ModelIndex(name, true) : 0;
	if (b.kind < BEAM_FREE || b.kind > BEAM_FOLLOW || b.model <= 0)
	    b.kind = BEAM_FREE;
	if (HL_EdictOf(b.ends[0]))
	    b.serial = HL_EdictOf(b.ends[0])->serial;
	hl_kept[i] = b;
    }
    if (st->loading)
	HL_HudLoaded();
}

/* What came to it with the second version of the states: an older one has
 * none of it */
void
HL_ClientMoreState(state_t *st, int version)
{
    int i, j;

    if (version < 6)
	HL_PiecesNewMap();
    else
	HL_PiecesState(st);
    if (version < 7)
	hl_room = 0;
    else
	State_Range(st, &hl_room, 0, ROOMS - 1);
    if (version < 8) {
	memset(&hl_shake, 0, sizeof(hl_shake));
	memset(hl_crossangle, 0, sizeof(hl_crossangle));
    } else {
	State_Block(st, &hl_shake, (int)(sizeof(hl_shake) / 4));
	State_Words(st, hl_crossangle, 2);
	for (i = 0; i < 2 && st->loading; i++)
	    if (!(fabsf(hl_shake.from[i]) <= 1 && fabsf(hl_shake.to[i]) <= 1
		  && fabsf(hl_crossangle[i]) <= 30))
		hl_shake.from[i] = hl_shake.to[i] = hl_crossangle[i] = 0;
	for (i = 0; i < MAX_DLIGHTS; i++) {
	    dlight_t *dl = &cl_dlights[i];
	    int own = (dl->color && dl->color == dl->own) | (dl->models ? 2 : 0);

	    State_Range(st, &own, 0, 3);
	    State_Words(st, dl->own, 3);
	    if (!st->loading)
		continue;
	    for (j = 0; j < 3; j++)
		if (!(dl->own[j] >= 0 && dl->own[j] <= 0.5f))
		    dl->own[j] = 0;
	    dl->models = (own & 2) != 0;
	    if (own & 1)
		dl->color = dl->own;
	}
    }

    if (version < 4) {		/* (all of them spoke alike) */
	for (i = 0; i < HL_VOICES; i++)
	    hl_voicepitch[i] = 100;
	for (i = 0; i < HL_SPEAKERS; i++) {
	    hl_speech[i].pitch = 100;
	    for (j = 0; j < HL_WORDS; j++) {
		memset(hl_speech[i].how[j], 0, sizeof(hl_speech[i].how[j]));
		hl_speech[i].how[j][SAID_PITCH] = hl_speech[i].how[j][SAID_VOLUME]
		    = hl_speech[i].how[j][SAID_END] = 100;
	    }
	}
    } else {
	State_Words(st, hl_voicepitch, HL_VOICES);
	State_Block(st, hl_speech, (int)(sizeof(hl_speech) / 4));
    }
    if (version < 2) {
	memset(hl_kept, 0, sizeof(hl_kept));
	memset(hl_voices, 0, sizeof(hl_voices));
	return;
    }
    State_Block(st, hl_kept, (int)(sizeof(hl_kept) / 4));
    State_Block(st, hl_voices, (int)(sizeof(hl_voices) / 4));
    if (!st->loading)
	return;
    for (i = 0; i < HL_BEAMS; i++)
	if (hl_kept[i].kind < BEAM_FREE || hl_kept[i].kind > BEAM_FOLLOW)
	    hl_kept[i].kind = BEAM_FREE;
    for (i = 0; i < HL_VOICES; i++)
	hl_voices[i].name[sizeof(hl_voices[i].name) - 1] = 0;
}

/* The track that a level has of its own, as the ride at the start does, once;
 * with none, or 1, which is no music, what plays goes on. */
static void
HL_LevelMusic(void)
{
    const char *data = COM_Parse(cl.worldmodel ? cl.worldmodel->entities : NULL);
    char key[64];
    int track;

    while (data && (data = COM_Parse(data)) && com_token[0] != '}') {
	strlcpy(key, com_token, sizeof(key));
	data = COM_Parse(data);
	if (!data || strcmp(key, "sounds"))
	    continue;
	track = Q_atoi(com_token);
	if (track > 1 && track < 100)
	    BGM_PlayCDtrack((byte)track, false);
	return;
    }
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
    VectorCopy(EV1(HL_ME)->v_angle, cl.viewangles);
    if (EV2(HL_ME)->fixangle)
	VectorCopy(EV1(HL_ME)->angles, cl.viewangles);
    EV2(HL_ME)->fixangle = 0;
    /* (settings kept from before the score was on it) */
    if (keybindings[K_JOY_R3] && !strcmp(keybindings[K_JOY_R3], "centerview"))
	Key_SetBinding(K_JOY_R3, "+lookscore");
    cls.state = ca_active;
    cls.signon = SIGNONS;
    cls.demonum = -1;
    key_dest = key_game;
    vid.recalc_refdef = 1;	/* no status bar */
    R_NewMap();
    HL_LevelMusic();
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
	{
	    HL_Light(org, 160, 0.05f, ent, light_shot);
	    HL_MuzzleFlame(ent, (ev->event - 5001) / 10, atoi(name));
	}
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
    case 9: a = sinf(t * 4) < 0 ? 0 : a; break;
    case 10: a = sinf(t * 16) < 0 ? 0 : a; break;
    case 11: a = sinf(t * 36) < 0 ? 0 : a; break;
    case 12: a = sinf(t * 2) + sinf(t * 17) < 0 ? 0 : a; break;
    case 13: a = sinf(t * 16) + sinf(t * 23) < 0 ? 0 : a; break;
    case 16: {			/* made of light: it flickers, and is not there from afar */
	vec3_t f, r, u, way;
	float far_off;
	AngleVectors(cl.viewangles, f, r, u);
	VectorSubtract(EV1(e)->origin, EV1(HL_ME)->origin, way);
	far_off = DotProduct(way, f);
	a = far_off <= 0 ? 0 : far_off <= 100 ? 180 : (int)(180 * (1 - (far_off - 100) / 400));
	a = a > 0 ? a + (int)(sinf(t * 91) * 16 + sinf(t * 57) * 16) : 0;
	break;
    }
    default: break;
    }
    return a < 0 ? 0 : a > 255 ? 255 : a;
}

const hl_dress_t *
HL_Dress(const hl_look_t *look)
{
    int i;

    for (i = 1; i <= hl_net.maxplayers && hl_net.maxplayers > 1; i++) {
	if (look == &hl_looks[i])
	    return hl_people[i].legs.gait ? &hl_people[i].legs : NULL;
	if (look == &hl_people[i].gunlook)
	    return &hl_people[i].gun;
    }
    return NULL;
}

/* What he is to look like.  (Loaded when he says so, not as he is seen.) */
void
HL_ClientPlayerInfo(int num)
{
    const char *name = HL_InfoValue(hl_net.infos[num], "model");
    char path[MAX_QPATH + 8];

    if (hl_net.maxplayers == 1)
	return;
    hl_people[num].model = NULL;
    if (*name && !strpbrk(name, "/\\.:") && strlen(name) < 24) {
	snprintf(path, sizeof(path), "models/player/%.23s/%.23s.mdl", name, name);
	if (HL_FileSize(path) > 0)
	    hl_people[num].model = Mod_ForName(path, false);
    }
    if (cl.players && num <= cl.maxclients)
	strlcpy(cl.players[num - 1].name, HL_InfoValue(hl_net.infos[num], "name"),
		sizeof(cl.players[0].name));
}

static float
HL_Between(float a)		/* -180 and 180 */
{
    a = anglemod(a);
    return a > 180 ? a - 360 : a;
}

/* A player is put together: his body aims where he looks, his legs go where
 * he goes, and he is turned between the two. */
static void
HL_ShowPlayer(int num, const hl_edict_t *e, entity_t *ent, hl_look_t *look, const studio_t *st)
{
    hl_person_t *p = &hl_people[num];
    const studioseq_t *seq = Studio_Seq(st, look->pose.sequence);
    const studioseq_t *gait = EV2(e)->gaitsequence > 0
	? Studio_Seq(st, EV2(e)->gaitsequence) : NULL;
    const float view = EV1(e)->angles[YAW], pitch = EV1(e)->angles[PITCH] * 3;
    const float dt = (float)(hls.time - p->when);
    const int weapon = EV2(e)->weaponmodel
	? HL_ModelIndex(HL_STRING(EV2(e)->weaponmodel), false) : 0;
    int i;

    /* up and down is two ways of standing, mixed */
    ent->angles[PITCH] = 0;
    if (seq && seq->numblends > 1) {
	const float lo = seq->blendstart[0], hi = seq->blendend[0];
	look->pose.blending[0] = (byte)(hi - lo < 0.1f ? 127
	    : 255 * (qclamp(pitch, lo, hi) - lo) / (hi - lo));
    }
    memset(look->pose.controller, 127, 4);
    p->legs.gait = gait ? EV2(e)->gaitsequence : 0;
    if (gait) {
	vec3_t way;
	float speed, twist, going = 0;
	VectorSubtract(EV1(e)->origin, p->was, way);
	way[2] = 0;
	speed = Length(way);
	if (dt < 0 || dt > 0.5f || speed > 100) {
	    p->yaw = view;	/* he has just come */
	    p->legs.gaitframe = 0;
	    p->when = hls.time;
	    VectorCopy(EV1(e)->origin, p->was);
	} else if (dt > 0) {
	    if (speed / dt < 5)
		p->yaw = anglemod(p->yaw + HL_Between(view - p->yaw) * qmin(1.0f, dt * 4));
	    else {
		p->yaw = anglemod(atan2f(way[1], way[0]) * (float)(180 / M_PI));
		going = speed;
	    }
	    if (fabsf(HL_Between(view - p->yaw)) > 120) {
		p->yaw = anglemod(p->yaw + 180);	/* backwards */
		going = -going;
	    }
	    if (gait->linearmovement[0] > 0)
		p->legs.gaitframe += going / gait->linearmovement[0] * gait->numframes;
	    else
		p->legs.gaitframe += gait->fps * dt;
	    if (gait->numframes > 1)
		p->legs.gaitframe -= floorf(p->legs.gaitframe / (gait->numframes - 1))
		    * (gait->numframes - 1);
	    else
		p->legs.gaitframe = 0;
	    p->when = hls.time;
	    VectorCopy(EV1(e)->origin, p->was);
	}
	twist = HL_Between(view - p->yaw);
	for (i = 0; i < 4; i++)	/* (four of his bones a quarter each, 30 at most) */
	    look->pose.controller[i] = (byte)(qclamp(twist / 4 + 30, 0.0f, 60.0f) * 255 / 60);
	ent->angles[YAW] = p->yaw;
    }

    p->gun.on = NULL;
    if (weapon && hls.models[weapon] && hls.models[weapon]->type == mod_studio)
	p->gun.on = ent;
}

static void
HL_ShowGun(int num, const hl_edict_t *e, const entity_t *body)
{
    hl_person_t *p = &hl_people[num];
    const int weapon = HL_ModelIndex(HL_STRING(EV2(e)->weaponmodel), false);
    entity_t gun;

    if (!p->gun.on || cl_numvisedicts >= MAX_VISEDICTS)
	return;
    gun = *body;
    gun.model = hls.models[weapon];
    gun.motion_id = MOTION_OWN * 16 + num;
    p->gunlook = *body->look;
    p->gunlook.left = 0;
    p->gunlook.pose.sequence = 0;
    p->gunlook.pose.body = p->gunlook.pose.skin = 0;
    gun.look = &p->gunlook;
    cl_visedicts[cl_numvisedicts++] = gun;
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
    const qboolean person = hl_net.maxplayers > 1 && HL_IsPlayer(num)
	&& m->type == mod_studio;

    if (person && hl_people[num].model && !strcmp(m->name, "models/player.mdl"))
	m = hl_people[num].model;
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
	look->pose.mouth = HL_Mouth(num);
	/* what is about to burst swells, to twice of it in a tenth of a second */
	look->wide = EV2(e)->renderfx != 18 ? 1
	    : qclamp(1 + (float)(hls.time - EV2(e)->animtime) * 10, 1.0f, 2.0f);
	if (person)
	    HL_ShowPlayer(num, e, ent, look, st);
	frame = seq ? Studio_Frame(seq, &look->pose, hls.time) : 0;
	if (look->left > 0) {
	    look->left -= (float)host_frametime * 5;
	    if (look->left < 0)
		look->left = 0;
	}
	if (!fresh)
	    HL_StudioEvents(m, EV2(e)->sequence, hl_seen[num].sequence == EV2(e)->sequence
			    ? hl_seen[num].frame : -1, frame, num, EV1(e)->origin);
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
    if (person)
	HL_ShowGun(num, e, ent);
}

/* One more to draw, or NULL */
static hl_beam_t *
HL_NewBeam(int model, int shape, const vec3_t from, const vec3_t to)
{
    hl_beam_t *b;

    if (!HL_IsSprite(model) || hl_num_beams == HL_BEAMS + 64)
	return NULL;
    b = &hl_beams[hl_num_beams++];
    memset(b, 0, sizeof(*b));
    b->sprite = hls.models[model];
    b->shape = shape;
    VectorCopy(from, b->from);
    VectorCopy(to, b->to);
    b->time = (float)hls.time;
    /* (another way sixty times a second, the same whoever asks) */
    b->seed = ((unsigned)(int)(hls.time * 60) * 2654435761u) ^ (unsigned)(hl_num_beams * 40503);
    return b;
}

/* A ring that has its two ends across from each other */
static void
HL_RingBetween(hl_beam_t *b)
{
    vec3_t way;

    VectorSubtract(b->to, b->from, way);
    b->radius = Length(way) * 0.5f;
    VectorMA(b->from, 0.5f, way, b->from);
}

static void
HL_ShowBeam(const hl_edict_t *e)
{
    vec3_t a, b;
    qboolean ok = true;
    hl_beam_t *beam;
    int i;

    if (EV2(e)->effects & HL_EF_NODRAW)
	return;
    VectorCopy(EV1(e)->origin, a);
    VectorCopy(EV1(e)->angles, b);
    switch (EV2(e)->rendermode & 15) {
    case 1:			/* a point and somebody */
	ok = HL_BeamEnd(EV2(e)->skin, b);
	break;
    case 2:			/* two */
    case 3:
	ok = HL_BeamEnd(EV2(e)->sequence, a) && HL_BeamEnd(EV2(e)->skin, b);
	break;
    default:
	break;
    }
    beam = ok ? HL_NewBeam(EV2(e)->modelindex, (EV2(e)->rendermode & 15) == 3
			   ? HL_BEAM_TORUS : HL_BEAM_LINE, a, b) : NULL;
    if (!beam)
	return;
    beam->flags = EV2(e)->rendermode & 0xf0;
    /* (Half-Life's last level starts one past its last picture) */
    i = beam->sprite->numframes;
    beam->frame = i > 0 ? abs((int)EV2(e)->frame) % i : 0;
    beam->width = EV2(e)->scale * 0.1f;
    beam->noise = EV2(e)->body * 0.01f;
    beam->scroll = EV2(e)->animtime * 0.1f;
    beam->bright = HL_RenderAmount(e, HL_NUM(e)) / 255.0f;
    for (i = 0; i < 3; i++)
	beam->color[i] = (byte)EV2(e)->rendercolor[i];
    if (beam->shape == HL_BEAM_TORUS)
	HL_RingBetween(beam);
}

static void
HL_ShowBeams(void)
{
    static const int shapes[] = {
	0, HL_BEAM_LINE, HL_BEAM_TORUS, HL_BEAM_CYLINDER, HL_BEAM_DISK, HL_BEAM_TORUS, HL_BEAM_LINE
    };
    const float now = (float)hls.time;
    int i;

    for (i = 0; i < HL_BEAMS; i++) {
	hl_kept_beam_t *k = &hl_kept[i], *left;
	const qboolean grows = k->kind >= BEAM_CYLINDER && k->kind <= BEAM_TORUS;
	hl_beam_t *b;
	if (k->kind == BEAM_FREE)
	    continue;
	if (k->kind == BEAM_FOLLOW) {
	    const hl_edict_t *e = HL_EdictOf(k->ends[0]);
	    if (!e || e->serial != k->serial || !HL_BeamEnd(k->ends[0], k->to)) {
		k->kind = BEAM_FREE;
		continue;
	    }
	    if (now - k->start >= 0.05f) {
		left = HL_AddBeam(BEAM_LINE, k->model, k->from, k->to, k->life);
		if (left) {
		    left->width = k->width;
		    left->colour = k->colour;
		    left->bright = k->bright;
		    left->fades = 1;
		}
		VectorCopy(k->to, k->from);
		k->start = now;
	    }
	} else if (k->die < now
		   || (k->ends[0] && !HL_BeamEnd(k->ends[0], k->from))
		   || (k->ends[1] && !HL_BeamEnd(k->ends[1], k->to))) {
	    k->kind = BEAM_FREE;
	    continue;
	}
	b = HL_NewBeam(k->model, shapes[k->kind], k->from, k->to);
	if (!b)
	    continue;
	b->frame = k->frame + (int)((now - k->start) * k->rate);
	if (b->sprite->numframes > 0)
	    b->frame %= b->sprite->numframes;
	b->width = k->width;
	b->noise = k->noise;
	b->scroll = k->scroll;
	b->bright = k->bright;
	b->color[0] = (byte)(k->colour >> 16);
	b->color[1] = (byte)(k->colour >> 8);
	b->color[2] = (byte)k->colour;
	if (k->fades && k->life > 0)
	    b->bright *= (k->die - now) / k->life;
	if (k->kind == BEAM_RING)
	    HL_RingBetween(b);
	else if (grows)
	    b->radius = k->life > 0
		? fabsf(k->to[2] - k->from[2]) * (now - k->start) / k->life : 0;
    }
}

int
HL_Beams(const hl_beam_t **list)
{
    *list = hl_beams;
    return hls.active ? hl_num_beams : 0;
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
	if (s->falls) {
	    const hl_ref_t was = hl_globals.trace_ent;
	    vec3_t to;
	    hl_move_t tr;
	    s->vel[2] -= s->falls * (float)host_frametime;
	    VectorMA(s->org, (float)host_frametime, s->vel, to);
	    tr = HL_Move(s->org, vec3_origin, vec3_origin, to, HL_TRACE_NOMONSTERS, NULL);
	    hl_globals.trace_ent = was;
	    if (tr.fraction < 1) {
		s->model = NULL;
		continue;
	    }
	}
	VectorMA(s->org, (float)host_frametime, s->vel, s->org);
	memset(ent, 0, sizeof(*ent));
	ent->model = s->model;
	VectorCopy(s->org, ent->origin);
	ent->frame = s->rate > 0 ? (int)((hls.time - s->start) * s->rate) : 0;
	if (ent->frame >= s->model->numframes)
	    ent->frame = s->model->numframes - 1;
	ent->look = look;
	ent->motion_id = MOTION_OWN * 8 + i + HL_SPRITES * ((int)(s->start * 64) & 1023);
	look->rendermode = s->mode;
	look->scale = s->scale;
	/* (it fades in the end, unless it is but a flash) */
	look->alpha = left < 0.25f && s->die - s->start > 0.1f ? (int)(s->alpha * left * 4)
	    : s->alpha;
	memcpy(look->color, s->color, 3);
	if (cl_numvisedicts < MAX_VISEDICTS)
	    cl_visedicts[cl_numvisedicts++] = *ent;
    }
}

static void
HL_ViewWeapon(void)
{
    const hl_edict_t *p = HL_ME;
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
    HL_StudioEvents(hls.models[m], hl_viewseq, hl_viewevent, frame, hl_net.me, EV1(p)->origin);
    hl_viewevent = frame;
}

static void
HL_PlayerState(void)
{
    hl_edict_t *p = HL_ME;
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

    cl.viewentity = hl_net.me;
    ent = &cl_entities[hl_net.me];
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
	/* (as often as the game says and no matter how many frames there are;
	 * a saved game does not know) */
	hl_shake.way += (float)host_frametime * (hl_shake.often > 0 ? qmin(hl_shake.often, 60.0f) : 20);
	if (!(hl_shake.way < 1)) {
	    hl_shake.way = 0;
	    memcpy(hl_shake.from, hl_shake.to, sizeof(hl_shake.from));
	    hl_shake.to[0] = HL_RandomFloat(-1, 1);
	    hl_shake.to[1] = HL_RandomFloat(-1, 1);
	}
	cl.punchangle[ROLL]  = s * 0.25f * (hl_shake.from[0]
			     + (hl_shake.to[0] - hl_shake.from[0]) * hl_shake.way);
	cl.punchangle[PITCH] = s * 0.1f * (hl_shake.from[1]
			     + (hl_shake.to[1] - hl_shake.from[1]) * hl_shake.way);
    }

    view_fade.percent = c->initialpct = c->percent = 0;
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
	i = (int)(a * hl_hud.fade.color[3]);
	if (g_rhi_hw_raster || qmax(hl_hud.fade.color[0], qmax(hl_hud.fade.color[1],
						hl_hud.fade.color[2])) <= 32) {
	    memcpy(view_fade.color, hl_hud.fade.color, 3);
	    view_fade.percent = i;
	} else {
	    /* (V_UpdatePalette takes from it by the time since) */
	    c->initialpct = c->percent = i;
	    c->time = cl.time;
	    c->destcolor[0] = hl_hud.fade.color[0];
	    c->destcolor[1] = hl_hud.fade.color[1];
	    c->destcolor[2] = hl_hud.fade.color[2];
	}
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
	HL_Light(end, 160, 0.001f, hl_net.me, light_white);
    }
}

/* Where the crosshair is, of half of the screen: right and down */
void
HL_CrossPlace(float *x, float *y)
{
    /* (the view is drawn at another size than it has where it is stretched) */
    *x = -tanf(hl_crossangle[1] * (float)(M_PI / 180)) * 2 * xscale * scr_vrect.width
	/ ((float)qmax(r_refdef.vrect.width, 1) * vid.width);
    *y = -tanf(hl_crossangle[0] * (float)(M_PI / 180)) * 2 * yscale * scr_vrect.height
	/ ((float)qmax(r_refdef.vrect.height, 1) * vid.height);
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

static float hl_fov;		/* what the view was laid out for */

float
HL_ViewFov(void)
{
    float now = hls.active ? EV3(HL_ME)->fov : 0;

    if (now >= 90 || now < 5)
	now = 0;
    if (now != hl_fov)
	vid.recalc_refdef = true;
    hl_fov = now;
    return now;
}

static const texture_t *
HL_LiquidOf(const model_t *m, msurface_t **marks, int count)
{
    int i;

    for (i = 0; i < count; i++) {
	const msurface_t *s = marks ? marks[i] : &m->surfaces[m->firstmodelsurface + i];
	if (s->flags & SURF_DRAWTURB)
	    return s->texinfo->texture;
    }
    return NULL;
}

/* The liquid that the eye is in says what colour things have there */
static void
HL_LookAtWater(const vec3_t eye)
{
    static const byte any[4] = { 24, 32, 20, 110 };
    const texture_t *t = NULL;
    const byte *murk;
    int i;

    hl_eyecontents = HL_PointContents(eye);
    if (hl_eyecontents > CONTENTS_WATER || hl_eyecontents < CONTENTS_LAVA) {
	hl_eyecontents = CONTENTS_EMPTY;
	return;
    }
    for (i = hl_net.maxplayers + 1; i < hls.num_edicts && !t; i++) {
	const hl_edict_t *e = HL_Edict(i);
	const model_t *m;

	if (e->isfree || EV2(e)->solid != SOLID_NOT || EV2(e)->skin != hl_eyecontents
	    || EV2(e)->modelindex <= 0 || EV2(e)->modelindex >= HL_MODELS
	    || eye[0] < EV2(e)->absmin[0] || eye[0] > EV2(e)->absmax[0]
	    || eye[1] < EV2(e)->absmin[1] || eye[1] > EV2(e)->absmax[1]
	    || eye[2] < EV2(e)->absmin[2] || eye[2] > EV2(e)->absmax[2])
	    continue;
	m = hls.models[EV2(e)->modelindex];
	if (m && m->type == mod_brush)
	    t = HL_LiquidOf(m, NULL, m->nummodelsurfaces);
    }
    if (!t) {
	/* the level's own: what is seen from right below its surface */
	vec3_t at;
	const mleaf_t *leaf = Mod_PointInLeaf(hls.worldmodel, eye);

	VectorCopy(eye, at);
	for (i = 0; i < 256; i++) {
	    const mleaf_t *next;
	    const texture_t *here = HL_LiquidOf(NULL, leaf->firstmarksurface, leaf->nummarksurfaces);

	    t = here ? here : t;
	    at[2] += 16;
	    next = Mod_PointInLeaf(hls.worldmodel, at);
	    if (next->contents != leaf->contents)
		break;
	    leaf = next;
	}
    }
    for (i = 0; i < hls.worldmodel->numtextures && !t; i++)
	if (hls.worldmodel->textures[i] && hls.worldmodel->textures[i]->name[0] == '*')
	    t = hls.worldmodel->textures[i];
    murk = t ? t->murk : any;
    for (i = 0; i < 3; i++)
	hl_eyemurk.destcolor[i] = murk[i];
    /* It gets thicker with how far a thing is, all of it at 1536 less four times
     * the last: here it is as thick all over as it is a good way off */
    hl_eyemurk.percent = 300 * 256 / (1536 - 4 * murk[3]);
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
    cls.signon = SIGNONS;
    cls.state = ca_active;
    if (!hls.active)
	return;

    HL_HudFrame();
    HL_PlayerState();
    cl_numvisedicts = 0;
    hl_num_beams = 0;
    if (hls.view && !hls.view->isfree) {
	/* through a camera */
	entity_t *ent = &cl_entities[hl_net.me];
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

    VectorCopy(cl_entities[hl_net.me].origin, eye);
    if (cl.intermission != 4)
	eye[2] += cl.viewheight;
    pvs = Mod_LeafPVS(hls.worldmodel, Mod_PointInLeaf(hls.worldmodel, eye));
    for (i = 1; i < hls.num_edicts; i++) {
	hl_edict_t *e = (HL_Edict(i));
	int j;
	if (e->isfree || i == hl_net.me)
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
	    HL_Light(EV1(e)->origin, 200, 0.05f, i, light_shot);
	}
	if (EV2(e)->effects & EF_BRIGHTLIGHT)
	    HL_Light(EV1(e)->origin, 400, 0.001f, i, light_white);
	if (EV2(e)->effects & (EF_DIMLIGHT | HL_EF_LIGHT))
	    HL_Light(EV1(e)->origin, 200, 0.001f, i, light_white);
    }
    HL_ShowBeams();
    HL_ShowSprites();
    HL_ShowPieces();
    HL_Speak();
    S_FollowSounds(HL_WhereIs);
    Room_Set(EV2(HL_ME)->waterlevel > 2 ? ROOM_WATER : hl_room);
    CL_UpdateTEnts();
    HL_LookAtWater(eye);
}

/* (forget.h) */
void HL_ClientForget(void)
{
   FORGET(hl_looks);
   FORGET(hl_seen);
   FORGET(hl_viewlook);
   FORGET(hl_viewseq);
   FORGET(hl_viewevent);
   FORGET(hl_viewstart);
   FORGET(hl_sprites);
   FORGET(hl_spriteents);
   FORGET(hl_spritelooks);
   FORGET(hl_kept);
   FORGET(hl_beams);
   FORGET(hl_num_beams);
   FORGET(hl_voices);
   FORGET(hl_voicepitch);
   FORGET(hl_speech);
   FORGET(hl_people);
   FORGET(hl_attack2);
   FORGET(hl_duck);
   FORGET(hl_reload);
   FORGET(hl_room);
   FORGET(hl_shake);
   FORGET(hl_crossangle);
   FORGET(hl_msgnames);
   FORGET(hl_speakers);
   FORGET(hl_fov);
   HL_ClientDropFiles();
}
