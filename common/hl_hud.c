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
/* hl_hud.c -- Half-Life's numbers, weapons and words on the screen
 *
 * The pictures are the game's own: sprites/hud.txt and one file a weapon say
 * which part of which sprite is what, for a picture 320 across and for one
 * 640 across.  They are light, laid over the view in one colour.  All is read
 * as the level loads.  Where the files are missing the console's letters do.
 */

#include <file/file_path.h>
#include <math.h>
#include <stdlib.h>
#include <string.h>

#include "forget.h"
#include "compat/strl.h"

#include "quakedef.h"
#include "bspfile.h"
#include "client.h"
#include "cmd.h"
#include "common.h"
#include "console.h"
#include "cvar.h"
#include "draw.h"
#include "halflife.h"
#include "hl_font.h"
#include "hl_hud.h"
#include "hl_net.h"
#include "keys.h"
#include "screen.h"
#include "sound.h"
#include "zone.h"

extern qboolean scr_drawloading, sb_showscores;
extern byte *host_basepal;

hl_hud_t hl_hud;
static double hud_loaded = -1;	/* when a saved game was */
hl_weapon_t hl_weapons[HL_WEAPONS];
int hl_ammo[HL_AMMOS];
static char *hl_titles;

/* 1: a weapon is taken as it is chosen; 0: when fire is pressed */
static cvar_t hud_fastswitch = { "hud_fastswitch", "1", true };

#define HUD_HIDE_WEAPONS 1
#define HUD_HIDE_LAMP    2
#define HUD_HIDE_ALL     4
#define HUD_HIDE_HEALTH  8

/*
===============================================================================

THE PICTURES

===============================================================================
*/
#define HUD_SHEETS 40
#define HUD_ARTS   48		/* weapons that have a file */
#define HUD_FRAMES 5

typedef struct {
    char name[24];
    const qpic_t *pic[HUD_FRAMES];
    int frames;
    qboolean holes;		/* not light: colours, and nothing at 255 */
    byte color[3];		/* of its light */
} hud_sheet_t;

typedef struct { const hud_sheet_t *sheet; drawpart_t at; } hud_part_t;

/* Each with one for 320 and one for 640 */
enum { PART_SELECTION, PART_BUCKET, PART_HARM = PART_BUCKET + 6,
       PART_NUMBER = PART_HARM + HL_HARMS, PART_DIVIDER = PART_NUMBER + 10,
       PART_CROSS, PART_SUIT, PART_NOSUIT, PART_LAMP, PART_NOLAMP, PART_BEAM,
       PART_HALF, PART_LIFE, PART_BATTERY, PART_HEALTHKIT, PART_LONGJUMP,
       PART_KILL, PART_SKULL = PART_KILL + 16, PART_COUNT };
static const char *const hud_partnames[PART_COUNT] = {
    "selection", "bucket1", "bucket2", "bucket3", "bucket4", "bucket5", "bucket0",
    "dmg_poison", "dmg_chem", "dmg_cold", "dmg_drown", "dmg_heat", "dmg_gas",
    "dmg_rad", "dmg_shock", "dmg_bio",
    "number_0", "number_1", "number_2", "number_3", "number_4", "number_5",
    "number_6", "number_7", "number_8", "number_9",
    "divider", "cross", "suit_full", "suit_empty", "flash_full", "flash_empty",
    "flash_beam", "title_half", "title_life",
    "item_battery", "item_healthkit", "item_longjump",
    "d_crowbar", "d_9mmhandgun", "d_357", "d_9mmAR", "d_shotgun", "d_bolt", "d_crossbow",
    "d_rpg_rocket", "d_gauss", "d_egon", "d_hornet", "d_grenade", "d_satchel", "d_tripmine",
    "d_snark", "d_tracktrain", "d_skull"
};
/* what the game calls the harm a picture is of */
static const int hud_harms[HL_HARMS] = {
    1 << 17, 1 << 20, (1 << 4) | (1 << 22), 1 << 14, (1 << 3) | (1 << 21),
    1 << 16, 1 << 18, 1 << 8, 0
};

enum { ART_WEAPON, ART_CHOSEN, ART_AMMO, ART_AMMO2, ART_CROSS, ART_AIMED,
       ART_ZOOM, ART_ZOOMED, ART_COUNT };
static const char *const hud_artnames[ART_COUNT] = {
    "weapon", "weapon_s", "ammo", "ammo2", "crosshair", "autoaim", "zoom",
    "zoom_autoaim"
};
typedef struct { char name[32]; hud_part_t parts[ART_COUNT][2]; } hud_art_t;

static hud_sheet_t hud_sheets[HUD_SHEETS];
static hud_part_t hud_parts[PART_COUNT][2];
static hud_art_t hud_arts[HUD_ARTS];
static int hud_numsheets, hud_numarts;
static qboolean hud_ready[2];	/* the pictures are all there */
static const hud_sheet_t *hud_pain[2], *hud_train[2];

static const qpic_t *hud_smallfont;	/* see Hud_LoadFont */
#define HUD_SHADE 128
static qpic_t *hud_shade;	/* for a game among several */

/* Of a game with others: how each stands, and the last who were killed */
#define HUD_KILLS 4
static struct { int frags, deaths; char team[16]; } hud_scores[HL_MAXPLAYERS + 1];
static struct { char by[32], who[32]; int part; float until; } hud_kills[HUD_KILLS];
static qboolean hud_teams;

static int hud_size;		/* 0: those for 320, 1: for 640 */
static int hud_scale, hud_w, hud_h;
static byte hud_color[3];

static qpic_t *
Hud_NewPic(int w, int h)
{
    qpic_t *pic = (qpic_t *)Hunk_Alloc((int)sizeof(*pic) + w * h);

    pic->width = w;
    pic->height = h;
    return pic;
}

/* A sprite, as what it adds to the view: how bright, and one colour for all
 * of it. */
static const hud_sheet_t *
Hud_Sheet(const char *name)
{
    hud_sheet_t *sheet;
    char path[MAX_QPATH];
    byte *file, map[256];
    const byte *pal, *p, *end;
    int i, j, len, head, colours, frames, most = 0;

    for (i = 0; i < hud_numsheets; i++)
	if (!strcasecmp(hud_sheets[i].name, name))
	    return hud_sheets[i].frames ? &hud_sheets[i] : NULL;
    if (hud_numsheets == HUD_SHEETS)
	return NULL;
    sheet = &hud_sheets[hud_numsheets++];
    memset(sheet, 0, sizeof(*sheet));
    strlcpy(sheet->name, name, sizeof(sheet->name));
    snprintf(path, sizeof(path), "sprites/%s.spr", name);
    file = HL_LoadFile(path, &len);
    if (!file)
	return NULL;
    /* (version 2: ident, version, type, how it is drawn, radius, the size,
     * frames, two more; colours; frames of a group number and a place) */
    head = 42;
    if (len < head || memcmp(file, "IDSP", 4) || LittleLong(((const int *)(void *)file)[1]) != 2)
	goto done;
    sheet->holes = LittleLong(((const int *)(void *)file)[3]) == 3;
    frames = LittleLong(((const int *)(void *)file)[7]);
    colours = file[40] | file[41] << 8;
    pal = file + head;
    p = pal + colours * 3;
    end = file + len;
    if (colours < 1 || colours > 256 || p > end)
	goto done;
    memset(map, 0, sizeof(map));
    if (sheet->holes) {
	HL_PaletteMap(map, pal, colours);
	map[255] = 255;
    } else {
	for (i = 0; i < colours; i++) {
	    const byte *c = pal + i * 3;
	    const int big = qmax(c[0], qmax(c[1], c[2]));
	    map[i] = (byte)big;
	    if (big > most) {
		most = big;
		for (j = 0; j < 3; j++)
		    sheet->color[j] = (byte)(c[j] * 255 / big);
	    }
	}
    }
    for (i = 0; i < frames && i < HUD_FRAMES; i++) {
	int f[5];
	qpic_t *pic;
	if (end - p < 20)
	    break;
	memcpy(f, p, sizeof(f));
	p += 20;
	f[3] = LittleLong(f[3]);
	f[4] = LittleLong(f[4]);
	if (f[0] || f[3] < 1 || f[4] < 1 || f[3] > 1024 || f[4] > 1024
	    || end - p < f[3] * f[4])
	    break;
	pic = Hud_NewPic(f[3], f[4]);
	for (j = 0; j < f[3] * f[4]; j++)
	    pic->data[j] = map[*p++];
	sheet->pic[sheet->frames++] = pic;
    }
done:
    free(file);
    return sheet->frames ? sheet : NULL;
}

/* A file of parts: how many, and in each line a name, a size of picture, a
 * sprite and the part's place in it.  Given a name at a time to a table. */
static void
Hud_ReadParts(const char *path, const char *const *names, int count,
	      hud_part_t (*parts)[2])
{
    int len, i, k;
    byte *file = HL_LoadFile(path, &len);
    char *text, name[32], sheet[24];
    const char *p;

    if (!file)
	return;
    text = (char *)malloc((size_t)len + 1);
    if (!text) {
	free(file);
	return;
    }
    memcpy(text, file, (size_t)len);
    text[len] = 0;
    free(file);

    p = COM_Parse(text);
    while (p) {
	int v[5];
	p = COM_Parse(p);
	if (!p)
	    break;
	strlcpy(name, com_token, sizeof(name));
	p = COM_Parse(p);
	if (!p)
	    break;
	v[4] = atoi(com_token) == 640;
	p = COM_Parse(p);
	if (!p)
	    break;
	strlcpy(sheet, com_token, sizeof(sheet));
	for (i = 0; i < 4 && p; i++) {
	    p = COM_Parse(p);
	    v[i] = p ? atoi(com_token) : 0;
	}
	if (i < 4)
	    break;
	for (k = 0; k < count; k++)
	    if (!strcasecmp(names[k], name))
		break;
	if (k < count && !parts[k][v[4]].sheet) {
	    hud_part_t *part = &parts[k][v[4]];
	    const hud_sheet_t *from = Hud_Sheet(sheet);
	    const qpic_t *pic = from ? from->pic[0] : NULL;
	    if (pic && v[0] >= 0 && v[1] >= 0 && v[2] > 0 && v[3] > 0
		&& v[0] < pic->width && v[1] < pic->height) {
		part->sheet = from;
		part->at.s = v[0];
		part->at.t = v[1];
		part->at.w = qmin(v[2], pic->width - v[0]);
		part->at.h = qmin(v[3], pic->height - v[1]);
	    }
	}
    }
    free(text);
}

static const hud_art_t *
Hud_Art(const char *name)
{
    int i;

    for (i = 0; i < hud_numarts; i++)
	if (!strcasecmp(hud_arts[i].name, name))
	    return &hud_arts[i];
    return NULL;
}

/* The game has a weapon of this name, or may */
void
HL_HudWeapon(const char *name)
{
    char path[MAX_QPATH];
    hud_art_t *art;

    if (strncmp(name, "weapon_", 7) || Hud_Art(name) || hud_numarts == HUD_ARTS)
	return;
    art = &hud_arts[hud_numarts++];
    memset(art, 0, sizeof(*art));
    strlcpy(art->name, name, sizeof(art->name));
    snprintf(path, sizeof(path), "sprites/%s.txt", art->name);
    Hud_ReadParts(path, hud_artnames, ART_COUNT, art->parts);
}

/* Where the game has no letters: the console's, 8 by 8 */
static void
Hud_LoadFont(void)
{
    int i, most = 1;
    qpic_t *pic;

    hud_smallfont = NULL;
    if (HL_FontReady())
	return;
    pic = Hud_NewPic(128, 128);
    for (i = 0; i < 128 * 128; i++) {
	const byte *c = host_basepal + draw_chars[i] * 3;
	pic->data[i] = draw_chars[i] ? qmax(c[0], qmax(c[1], c[2])) : 0;
	most = qmax(most, pic->data[i]);
    }
    for (i = 0; i < 128 * 128; i++)
	pic->data[i] = (byte)(pic->data[i] * 255 / most);
    hud_smallfont = pic;
}

/* Before the game's library makes the level's things */
void
HL_HudNewMap(void)
{
    static const char *const ours[2] = { "320", "640" };
    const char *dir = COM_HalfLifeDir(0), *game = dir ? path_basename(dir) : "";
    byte *file;
    int i, len;

    memset(hl_ammo, 0, sizeof(hl_ammo));
    memset(&hl_hud, 0, sizeof(hl_hud));
    memset(hud_scores, 0, sizeof(hud_scores));
    memset(hud_kills, 0, sizeof(hud_kills));
    hl_hud.clip = -1;
    hl_titles = NULL;
    file = HL_LoadFile("titles.txt", &len);
    if (file) {
	hl_titles = (char *)Hunk_Alloc(len + 1);
	memcpy(hl_titles, file, (size_t)len);
	hl_titles[len] = 0;
	free(file);
    }

    hud_shade = hl_net.maxplayers > 1 ? Hud_NewPic(HUD_SHADE, HUD_SHADE) : NULL;
    for (i = 0; hud_shade && i < HUD_SHADE * HUD_SHADE; i++)
	hud_shade->data[i] = (i ^ i / HUD_SHADE) & 1 ? 0 : 255;

    hud_numsheets = hud_numarts = 0;
    memset(hud_parts, 0, sizeof(hud_parts));
    Hud_ReadParts("sprites/hud.txt", hud_partnames, PART_COUNT, hud_parts);
    for (i = 0; i < 2; i++) {
	char name[16];
	snprintf(name, sizeof(name), "%s_pain", ours[i]);
	hud_pain[i] = Hud_Sheet(name);
	snprintf(name, sizeof(name), "%s_train", ours[i]);
	hud_train[i] = Hud_Sheet(name);
	hud_ready[i] = hud_parts[PART_NUMBER][i].sheet && hud_parts[PART_CROSS][i].sheet
	    && hud_parts[PART_SUIT][i].sheet && hud_parts[PART_NOSUIT][i].sheet;
    }
    HL_HudWeapon("weapon_question");
    for (i = 0; i < HL_WEAPONS; i++)	/* those of the level before */
	if (hl_weapons[i].name[0])
	    HL_HudWeapon(hl_weapons[i].name);
    Hud_LoadFont();

    /* Each of the three has a colour of its own */
    hud_color[0] = 255, hud_color[1] = 160, hud_color[2] = 0;
    if (!strcasecmp(game, "gearbox"))
	hud_color[0] = 0;
    else if (!strcasecmp(game, "bshift"))
	hud_color[0] = hud_color[1] = 95, hud_color[2] = 255;
}

/* For the renderers that want it all before the level starts */
void
HL_HudPics(void (*each)(const qpic_t *pic, qboolean light))
{
    int i, j;

    for (i = 0; i < hud_numsheets; i++)
	for (j = 0; j < hud_sheets[i].frames; j++)
	    each(hud_sheets[i].pic[j], !hud_sheets[i].holes);
    HL_FontPics(each);
    if (hud_smallfont)
	each(hud_smallfont, true);
    if (hud_shade)
	each(hud_shade, false);
}

/*
===============================================================================

WHAT IS SAID

===============================================================================
*/
/* The text a title stands for: where it starts in the file, -1 for none, and
 * how it is to look, which is what the lines before it last said. */
static int
Hud_FindTitle(const char *name, hl_message_t *m)
{
    const char *p = hl_titles;
    int found = -1;

    if (!*name)
	return -1;
    while (p && *p) {
	const char *line = p;
	int len;
	while (*p && *p != '\n' && *p != '\r')
	    p++;
	len = (int)(p - line);
	while (*p == '\n' || *p == '\r')
	    p++;
	while (len && (byte)line[len - 1] <= ' ')
	    len--;
	while (len && (byte)*line <= ' ')
	    line++, len--;
	if (!len || (len > 1 && line[0] == '/' && line[1] == '/'))
	    continue;
	if (*line == '$') {
	    const char *v = line;
	    char *next;
	    while (v < line + len && (byte)*v > ' ')
		v++;
	    if (!strncasecmp(line, "$position", 9)) {
		m->x = (float)strtod(v, &next);
		m->y = (float)strtod(next, NULL);
	    } else if (!strncasecmp(line, "$effect", 7))
		m->effect = atoi(v);
	    else if (!strncasecmp(line, "$fadein", 7))
		m->in = (float)atof(v);
	    else if (!strncasecmp(line, "$fadeout", 8))
		m->out = (float)atof(v);
	    else if (!strncasecmp(line, "$holdtime", 9))
		m->hold = (float)atof(v);
	    else if (!strncasecmp(line, "$fxtime", 7))
		m->fx = (float)atof(v);
	    else if (!strncasecmp(line, "$color", 6)) {
		byte *c = line[6] == '2' ? m->color2 : m->color;
		int i;
		for (i = 0; i < 3; i++, v = next) {
		    const int n = (int)strtol(v, &next, 10);
		    c[i] = (byte)qclamp(n, 0, 255);
		}
	    }
	    continue;
	}
	if (*line == '{') {
	    if (found >= 0) {
		while (*p == '\n' || *p == '\r')
		    p++;
		return (int)(p - hl_titles);
	    }
	    while (*p && *p != '}')
		p++;
	    if (*p)
		p++;
	    continue;
	}
	found = len == (int)strlen(name) && !strncasecmp(line, name, (size_t)len) ? 0 : -1;
    }
    return -1;
}

static void
Hud_PlainMessage(hl_message_t *m)
{
    memset(m, 0, sizeof(*m));
    m->title = -1;
    m->x = -1;
    m->y = 0.3f;
    m->in = 0.2f;
    m->out = 0.5f;
    m->hold = 4;
    m->color[0] = m->color[1] = m->color[2] = 200;
}

static const char *
Hud_Words(const hl_message_t *m, int *length)
{
    const char *s = m->title >= 0 ? hl_titles + m->title : m->told;
    int n = 0;

    while (s[n] && (m->title < 0 || s[n] != '}'))
	n++;
    while (n && (byte)s[n - 1] <= ' ')
	n--;
    *length = n;
    return s;
}

/* What titles.txt has under a name, or the name */
const char *
HL_Title(const char *name)
{
    static char text[1024];
    hl_message_t m;
    const char *s;
    int i, len, n = 0;

    m.title = Hud_FindTitle(name, &m);
    if (m.title < 0)
	return name;
    s = Hud_Words(&m, &len);
    for (i = 0; i < len && n < (int)sizeof(text) - 1; i++)
	if (s[i] != '\r')
	    text[n++] = s[i];
    text[n] = 0;
    return text;
}

/* One takes the place of another that is where it goes */
static void
Hud_Say(const hl_message_t *m, int channel)
{
    int i, len, at = channel;

    Hud_Words(m, &len);
    for (i = 4; i < HL_MESSAGES && at < 0; i++)
	if (hl_hud.messages[i].used && hl_hud.messages[i].y == m->y)
	    at = i;
    for (i = 4; i < HL_MESSAGES && at < 0; i++)
	if (!hl_hud.messages[i].used)
	    at = i;
    if (at < 0) {
	at = 4;
	for (i = 5; i < HL_MESSAGES; i++)
	    if (hl_hud.messages[i].start < hl_hud.messages[at].start)
		at = i;
    }
    hl_hud.messages[at] = *m;
    hl_hud.messages[at].start = (float)hls.time;
    hl_hud.messages[at].used = len > 0;
}

static void
Hud_SayTitle(const char *name)
{
    static hl_message_t m;

    Hud_PlainMessage(&m);
    if (*name == '#')
	name++;
    m.title = Hud_FindTitle(name, &m);
    if (m.title < 0) {
	Hud_PlainMessage(&m);
	strlcpy(m.told, name, sizeof(m.told));
    }
    Hud_Say(&m, -1);
}

void
HL_HudText(hl_read_t *r)
{
    static hl_message_t m;
    const int channel = HL_ReadByte(r) & 3;
    int i, x, y;

    memset(&m, 0, sizeof(m));
    m.title = -1;
    x = HL_ReadShort(r);
    y = HL_ReadShort(r);
    m.x = x / 8192.0f;
    m.y = y / 8192.0f;
    m.effect = HL_ReadByte(r);
    for (i = 0; i < 4; i++)
	m.color[i] = (byte)HL_ReadByte(r);
    for (i = 0; i < 4; i++)
	m.color2[i] = (byte)HL_ReadByte(r);
    m.in = (unsigned short)HL_ReadShort(r) / 256.0f;
    m.out = (unsigned short)HL_ReadShort(r) / 256.0f;
    m.hold = (unsigned short)HL_ReadShort(r) / 256.0f;
    if (m.effect == 2)
	m.fx = (unsigned short)HL_ReadShort(r) / 256.0f;
    strlcpy(m.told, HL_ReadString(r), sizeof(m.told));
    Hud_Say(&m, channel);
}

static void
Hud_Got(int kind, int which, int count)
{
    int i, at = 0;

    for (i = 0; i < HL_GOTTEN; i++) {
	if (hl_hud.got[i].until <= hls.time) {
	    at = i;
	    break;
	}
	if (hl_hud.got[i].until < hl_hud.got[at].until)
	    at = i;
    }
    hl_hud.got[at].kind = kind;
    hl_hud.got[at].which = which;
    hl_hud.got[at].count = count;
    hl_hud.got[at].until = (float)hls.time + 5;
}

/* Where it came from, as seen: from close by it is all round */
static void
Hud_Hurt(const vec3_t from)
{
    vec3_t to, f, r, u;
    float dist, side, front;
    int i;

    VectorSubtract(from, EV1(HL_ME)->origin, to);
    dist = VectorNormalize(to);
    if (dist <= 50) {
	for (i = 0; i < 4; i++)
	    hl_hud.pain[i] = 1;
	return;
    }
    AngleVectors(cl.viewangles, f, r, u);
    front = DotProduct(to, f);
    side = DotProduct(to, r);
    if (front > 0.3f)
	hl_hud.pain[0] = qmax(hl_hud.pain[0], front);
    if (side > 0.3f)
	hl_hud.pain[1] = qmax(hl_hud.pain[1], side);
    if (front < -0.3f)
	hl_hud.pain[2] = qmax(hl_hud.pain[2], -front);
    if (side < -0.3f)
	hl_hud.pain[3] = qmax(hl_hud.pain[3], -side);
}

static const char *
Hud_PlayerName(int num)
{
    return HL_IsPlayer(num) ? HL_InfoValue(hl_net.infos[num], "name") : "";
}

/* What there is only in a game with others */
static qboolean
Hud_OthersMessage(const char *name, hl_read_t *r)
{
    int i, n;

    if (!strcmp(name, "ScoreInfo")) {
	n = HL_ReadByte(r) % (HL_MAXPLAYERS + 1);
	hud_scores[n].frags = HL_ReadShort(r);
	hud_scores[n].deaths = HL_ReadShort(r);
    } else if (!strcmp(name, "TeamInfo")) {
	n = HL_ReadByte(r) % (HL_MAXPLAYERS + 1);
	strlcpy(hud_scores[n].team, HL_ReadString(r), sizeof(hud_scores[n].team));
    } else if (!strcmp(name, "GameMode"))
	hud_teams = HL_ReadByte(r) != 0;
    else if (!strcmp(name, "DeathMsg")) {
	const int by = HL_ReadByte(r), who = HL_ReadByte(r);
	char what[40];
	snprintf(what, sizeof(what), "d_%.30s", HL_ReadString(r));
	for (i = PART_KILL; i < PART_SKULL; i++)
	    if (!strcasecmp(hud_partnames[i], what))
		break;
	memmove(&hud_kills[1], &hud_kills[0], sizeof(hud_kills[0]) * (HUD_KILLS - 1));
	strlcpy(hud_kills[0].by, by == who ? "" : Hud_PlayerName(by), sizeof(hud_kills[0].by));
	strlcpy(hud_kills[0].who, Hud_PlayerName(who), sizeof(hud_kills[0].who));
	hud_kills[0].part = by == who ? PART_SKULL : i;
	hud_kills[0].until = (float)hls.time + 6;
    } else
	return false;
    return true;
}

qboolean
HL_HudMessage(const char *name, hl_read_t *r)
{
    int i, n;

    if (Hud_OthersMessage(name, r))
	return true;

    if (!strcmp(name, "Health")) {
	n = HL_ReadByte(r);
	if (n != hl_hud.health)
	    hl_hud.lit[0] = 1;
	hl_hud.health = n;
    } else if (!strcmp(name, "Battery")) {
	n = HL_ReadShort(r);
	if (n != hl_hud.battery)
	    hl_hud.lit[1] = 1;
	hl_hud.battery = n;
    } else if (!strcmp(name, "CurWeapon")) {
	const int state = HL_ReadByte(r), id = (signed char)HL_ReadByte(r);
	const int clip = (signed char)HL_ReadByte(r);
	if (id < 1) {
	    hl_hud.weapon = 0;
	    hl_hud.clip = -1;
	} else {
	    hl_weapons[id & 31].clip = clip;
	    if (state) {
		if (hl_hud.weapon != (id & 31) || hl_hud.clip != clip)
		    hl_hud.lit[2] = 1;
		hl_hud.weapon = id & 31;
		hl_hud.clip = clip;
		hl_hud.aimed = state > 1;
	    }
	}
    } else if (!strcmp(name, "AmmoX")) {
	i = HL_ReadByte(r) & 31;
	n = HL_ReadByte(r);
	if (hl_ammo[i] != n)
	    hl_hud.lit[2] = 1;
	hl_ammo[i] = n;
    } else if (!strcmp(name, "WeaponList")) {
	hl_weapon_t w;
	int id;
	memset(&w, 0, sizeof(w));
	strlcpy(w.name, HL_ReadString(r), sizeof(w.name));
	w.ammo1 = (signed char)HL_ReadByte(r);
	w.max1 = HL_ReadByte(r);
	w.ammo2 = (signed char)HL_ReadByte(r);
	w.max2 = HL_ReadByte(r);
	w.slot = HL_ReadByte(r);
	w.pos = HL_ReadByte(r);
	id = HL_ReadByte(r) & 31;
	w.flags = HL_ReadByte(r);
	w.clip = hl_weapons[id].clip;
	hl_weapons[id] = w;
	HL_HudWeapon(w.name);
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
	Hud_SayTitle(HL_ReadString(r));
    else if (!strcmp(name, "GameTitle")) {
	/* (what is in it is 0: that it comes is what it says) */
	hl_hud.title = (float)hls.time;
    } else if (!strcmp(name, "Damage")) {
	vec3_t from;
	int armor = HL_ReadByte(r), blood = HL_ReadByte(r), bits;
	bits = HL_ReadShort(r) & 0xffff;
	bits |= (HL_ReadShort(r) & 0x7fff) << 16;
	HL_ReadCoords(r, from);
	for (i = 0; i < HL_HARMS; i++)
	    if (bits & hud_harms[i])
		hl_hud.harm[i] = (float)hls.time + 2;
	if ((armor > 0 || blood > 0) && !(bits & (1 << 14)))
	    Hud_Hurt(from);
	if ((armor > 0 || blood > 0) && !hud_pain[0]) {
	    cshift_t *c = &cl.cshifts[CSHIFT_DAMAGE];
	    c->initialpct = c->percent = qmin(150, c->percent + 3 * qmax(10, blood + armor));
	    c->time = cl.time;
	    c->destcolor[0] = 255;
	    c->destcolor[1] = c->destcolor[2] = blood ? 0 : 100;
	}
    } else if (!strcmp(name, "Train"))
	hl_hud.train = HL_ReadByte(r);
    else if (!strcmp(name, "Geiger"))
	hl_hud.geiger = HL_ReadByte(r);
    else if (!strcmp(name, "ResetHUD")) {
	if (hls.time >= hud_loaded && hls.time < hud_loaded + 0.5)
	    return true;
	hl_hud.hidden = hl_hud.fov = hl_hud.train = hl_hud.geiger = 0;
	memset(&hl_hud.fade, 0, sizeof(hl_hud.fade));
	memset(hl_hud.pain, 0, sizeof(hl_hud.pain));
	memset(hl_hud.harm, 0, sizeof(hl_hud.harm));
	memset(hl_hud.got, 0, sizeof(hl_hud.got));
    } else if (!strcmp(name, "WeapPickup")) {
	Hud_Got(HL_GOT_WEAPON, HL_ReadByte(r) & 31, 0);
    } else if (!strcmp(name, "AmmoPickup")) {
	i = HL_ReadByte(r) & 31;
	Hud_Got(HL_GOT_AMMO, i, HL_ReadByte(r));
    } else if (!strcmp(name, "ItemPickup")) {
	const char *what = HL_ReadString(r);
	for (i = PART_BATTERY; i < PART_COUNT; i++)
	    if (!strcasecmp(hud_partnames[i], what))
		Hud_Got(HL_GOT_ITEM, i, 0);
    } else
	return false;
    return true;
}

/*
===============================================================================

WHICH WEAPON

===============================================================================
*/
static qboolean
Hud_HasWeapon(int id)
{
    return hl_weapons[id].name[0] && (EV2(HL_ME)->weapons & (1u << id));
}

/* The game refuses one that has nothing to fire */
static qboolean
Hud_HasAmmo(int id)
{
    const hl_weapon_t *w = &hl_weapons[id];

    return w->ammo1 < 0 || (w->flags & 1) || w->clip > 0 || hl_ammo[w->ammo1 & 31] > 0
	|| (w->ammo2 >= 0 && hl_ammo[w->ammo2 & 31] > 0);
}

static void
Hud_Take(int id)
{
    char line[64];

    strlcpy(line, hl_weapons[id].name, sizeof(line));
    Cmd_ExecuteString(line, src_command);
}

void
HL_HudChoose(int slot, int dir)
{
    const qboolean open = hl_hud.menu > hls.time && Hud_HasWeapon(hl_hud.choice);
    const hl_weapon_t *now = &hl_weapons[open ? hl_hud.choice : hl_hud.weapon & 31];
    const int at = now->name[0] ? now->slot * 16 + now->pos : -1;
    int i, best = -1, first = -1, bestplace = 0, firstplace = 0;

    for (i = 0; i < HL_WEAPONS; i++) {
	const int place = (hl_weapons[i].slot * 16 + hl_weapons[i].pos) * dir;
	if (!Hud_HasWeapon(i) || !Hud_HasAmmo(i)
	    || (slot >= 0 && hl_weapons[i].slot != slot))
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
    if (best < 0)
	best = first;
    if (best < 0)
	return;
    hl_hud.choice = best;
    if (hud_fastswitch.value) {
	hl_hud.choosing = 0;
	hl_hud.menu = (float)hls.time + 1.5f;
	Hud_Take(best);
    } else {
	hl_hud.choosing = 1;
	hl_hud.menu = (float)hls.time + 5;
    }
}

qboolean
HL_HudFire(qboolean fire)
{
    if (hl_hud.choosing == 1 && hl_hud.menu <= hls.time)
	hl_hud.choosing = 0;
    if (hl_hud.choosing == 1 && fire) {
	hl_hud.choosing = 2;	/* until it is let go */
	hl_hud.menu = 0;
	if (Hud_HasWeapon(hl_hud.choice))
	    Hud_Take(hl_hud.choice);
    } else if (hl_hud.choosing == 2 && !fire)
	hl_hud.choosing = 0;
    return hl_hud.choosing == 2;
}

void
HL_HudInit(void)
{
    Cvar_RegisterVariable(&hud_fastswitch);
}

/* What goes on by itself */
void
HL_HudFrame(void)
{
    const float step = (float)host_frametime;
    int i;

    for (i = 0; i < 3; i++)
	hl_hud.lit[i] = qmax(0, hl_hud.lit[i] - step * 0.2f);
    for (i = 0; i < 4; i++)
	hl_hud.pain[i] = qmax(0, hl_hud.pain[i] - step * 2);

    /* The nearer it is, the oftener it clicks. */
    if (hl_hud.geiger > 0 && hl_hud.geiger * 4 < 1000 && hls.time > hl_hud.clicked) {
	static const struct { int range, chance, sounds; } clicks[] = {
	    { 75, 90, 6 }, { 100, 80, 6 }, { 150, 60, 5 }, { 200, 28, 5 },
	    { 300, 8, 3 }, { 400, 8, 2 }, { 600, 4, 1 }, { 1000, 2, 1 }
	};
	for (i = 0; clicks[i].range < hl_hud.geiger * 4; i++)
	    ;
	hl_hud.clicked = (float)hls.time + 0.05f;
	if (HL_RandomLong(0, 127) < clicks[i].chance) {
	    char name[32];
	    snprintf(name, sizeof(name), "player/geiger%d.wav",
		     HL_RandomLong(1, clicks[i].sounds));
	    HL_ClientSound(hl_net.me, 0, name, EV1(HL_ME)->origin, 0.6f, 0, 0, 100);
	}
    }
}

/* The game begins with him anew then and says so, but what was on his screen
 * is there again already */
void
HL_HudLoaded(void)
{
    hud_loaded = hls.time;
}

/* A save state.  (Written as it lies: this is only built where that is the
 * same.) */
void
HL_HudState(state_t *st)
{
    int i;

    State_Block(st, hl_weapons, (int)(sizeof(hl_weapons) / 4));
    State_Block(st, hl_ammo, (int)(sizeof(hl_ammo) / 4));
    State_Block(st, &hl_hud, (int)(sizeof(hl_hud) / 4));
    if (!st->loading)
	return;
    hl_hud.weapon &= HL_WEAPONS - 1;
    hl_hud.choice &= HL_WEAPONS - 1;
    hl_hud.geiger &= 255;
    for (i = 0; i < HL_WEAPONS; i++) {
	hl_weapons[i].name[31] = 0;
	/* (a level that was begun for the state has made no weapons) */
	HL_HudWeapon(hl_weapons[i].name);
	hl_weapons[i].slot &= 7;
	hl_weapons[i].pos &= 31;
    }
    for (i = 0; i < HL_GOTTEN; i++) {
	hl_gotten_t *g = &hl_hud.got[i];
	g->which = g->kind == HL_GOT_ITEM ? qclamp(g->which, 0, PART_COUNT - 1) : g->which & 31;
    }
    for (i = 0; i < HL_MESSAGES; i++) {
	hl_message_t *m = &hl_hud.messages[i];
	m->told[HL_TOLD - 1] = 0;
	if (!hl_titles || m->title >= (int)strlen(hl_titles) || m->title < -1)
	    m->title = -1;
    }
}

/*
===============================================================================

WHAT IS SEEN

===============================================================================
*/
/* In a picture hud_w by hud_h; amount from 0 to 1 */
static void
Hud_Put(int x, int y, const hud_part_t *p, const byte *color, float amount)
{
    byte tint[3];
    int i;

    if (!p->sheet)
	return;
    amount = qclamp(amount, 0.0f, 1.0f);
    for (i = 0; i < 3; i++)
	tint[i] = (byte)(color[i] * amount);
    Draw_Part(x * hud_scale, y * hud_scale, p->sheet->pic[0], &p->at, hud_scale,
	      p->sheet->holes ? NULL : tint);
}

static void
Hud_PutFrame(int x, int y, const hud_sheet_t *sheet, int frame, const byte *color,
	     float amount)
{
    drawpart_t at;
    byte tint[3];
    int i;

    if (!sheet || frame < 0 || frame >= sheet->frames)
	return;
    for (i = 0; i < 3; i++)
	tint[i] = (byte)(color[i] * qclamp(amount, 0.0f, 1.0f));
    at.s = at.t = 0;
    at.w = sheet->pic[frame]->width;
    at.h = sheet->pic[frame]->height;
    Draw_Part(x * hud_scale, y * hud_scale, sheet->pic[frame], &at, hud_scale, tint);
}

static void
Hud_Fill(int x, int y, int w, int h, const byte *color, float amount)
{
    drawpart_t at;
    byte tint[3];
    int i;

    for (i = 0; i < 3; i++)
	tint[i] = (byte)(color[i] * amount);
    at.s = at.t = 0;
    at.w = w;
    at.h = h;
    Draw_Part(x * hud_scale, y * hud_scale, NULL, &at, hud_scale, tint);
}

static int
Hud_Width(int part)
{
    return hud_parts[part][hud_size].at.w;
}

static int
Hud_Height(int part)
{
    return hud_parts[part][hud_size].at.h;
}

/* Up to three figures, in the place of three when wide; gives where next */
static int
Hud_Number(int x, int y, int n, qboolean wide, const byte *color, float amount)
{
    const int w = Hud_Width(PART_NUMBER);
    int div;

    n = qclamp(n, 0, 999);
    for (div = 100; div; div /= 10) {
	if (n >= div || div == 1)
	    Hud_Put(x, y, &hud_parts[PART_NUMBER + n / div % 10][hud_size], color, amount);
	else if (!wide)
	    continue;
	x += w;
    }
    return x;
}

static float
Hud_Lit(int which)
{
    return 0.4f + 0.5f * hl_hud.lit[which];
}

static const byte hud_red[3] = { 250, 0, 0 };
static const byte hud_white[3] = { 255, 255, 255 };

static void
Hud_DrawHealth(void)
{
    const int figure = Hud_Width(PART_NUMBER), high = Hud_Height(PART_NUMBER);
    const int y = hud_h - high - high / 2;
    const int cross = Hud_Width(PART_CROSS);
    const hud_part_t *empty = &hud_parts[PART_NOSUIT][hud_size];
    hud_part_t full = hud_parts[PART_SUIT][hud_size];
    const byte *color = hl_hud.health > 15 ? hud_color : hud_red;
    const int health = cl.stats[STAT_HEALTH];
    float a = health <= 15 ? 1 : Hud_Lit(0);
    int i, x, gone, shown = 0;

    Hud_Put(cross / 2, y - (Hud_Height(PART_CROSS) - high) / 2,
	    &hud_parts[PART_CROSS][hud_size], color, a);
    x = Hud_Number(cross + figure / 2, y, health, true, color, a);
    Hud_Put(x + figure / 2, y - (Hud_Height(PART_DIVIDER) - high) / 2,
	    &hud_parts[PART_DIVIDER][hud_size], hud_color, a);

    /* The suit fills up from below. */
    x = hud_w / 5;
    a = Hud_Lit(1);
    i = y - (empty->at.h - high) / 2;
    gone = full.at.h * (100 - qclamp(hl_hud.battery, 0, 100)) / 100;
    Hud_Put(x, i, empty, hud_color, a);
    full.at.t += gone;
    full.at.h -= gone;
    if (full.at.h > 0)
	Hud_Put(x, i + gone, &full, hud_color, a);
    Hud_Number(x + empty->at.w, y, hl_hud.battery, true, hud_color, a);

    /* What does harm, above */
    for (i = 0; i < HL_HARMS; i++) {
	const hud_part_t *p = &hud_parts[PART_HARM + i][hud_size];
	const float left = hl_hud.harm[i] - (float)hls.time;
	if (left <= 0)
	    continue;
	shown++;
	Hud_Put(p->at.w / 8, hud_h - p->at.h * (shown + 1), p, hud_color,
		0.55f + 0.4f * (float)sin(hls.time * 6));
    }
}

static void
Hud_DrawPain(void)
{
    const hud_sheet_t *s = hud_pain[hud_size];
    const int cx = hud_w / 2, cy = hud_h / 2;
    int i;

    if (!s)
	return;
    for (i = 0; i < 4 && i < s->frames; i++) {
	const int w = s->pic[i]->width, h = s->pic[i]->height;
	const int x = i == 1 ? cx + w * 2 : i == 3 ? cx - w * 3 : cx - w / 2;
	const int y = i == 0 ? cy - h * 3 : i == 2 ? cy + h * 2 : cy - h / 2;
	if (hl_hud.pain[i] > 0)
	    Hud_PutFrame(x, y, s, i, s->color, hl_hud.pain[i]);
    }
}

static void
Hud_DrawLamp(void)
{
    const hud_part_t *empty = &hud_parts[PART_NOLAMP][hud_size];
    hud_part_t full = hud_parts[PART_LAMP][hud_size];
    const int w = empty->at.w;
    const int x = hud_w - w - w / 2, y = Hud_Height(PART_NUMBER) / 2;
    const int gone = w * (100 - qclamp(hl_hud.flashbat, 0, 100)) / 100;
    const byte *color = hl_hud.flashbat < 20 ? hud_red : hud_color;
    const float a = hl_hud.flashlight ? 0.9f : 0.4f;

    Hud_Put(x, y, empty, color, a);
    if (hl_hud.flashlight)
	Hud_Put(hud_w - w / 2, y, &hud_parts[PART_BEAM][hud_size], color, a);
    full.at.s += gone;
    full.at.w -= gone;
    if (full.at.w > 0)
	Hud_Put(x + gone, y, &full, color, a);
}

static void
Hud_DrawAmmo(void)
{
    const hl_weapon_t *w = &hl_weapons[hl_hud.weapon];
    const hud_art_t *art = Hud_Art(w->name);
    const int figure = Hud_Width(PART_NUMBER), high = Hud_Height(PART_NUMBER);
    const float a = Hud_Lit(2);
    int x, y = hud_h - high - high / 2, icon;

    if (!w->name[0] || (hl_hud.hidden & HUD_HIDE_WEAPONS))
	return;
    icon = art && art->parts[ART_AMMO][hud_size].sheet
	? art->parts[ART_AMMO][hud_size].at.w : 0;
    if (w->ammo1 >= 0) {
	x = hud_w - 4 * figure - icon;
	if (hl_hud.clip >= 0) {
	    x = Hud_Number(x - 4 * figure, y, hl_hud.clip, true, hud_color, a);
	    Hud_Fill(x + figure / 2, y, qmax(1, figure / 10), high, hud_color, a);
	    x += figure;
	}
	x = Hud_Number(x, y, hl_ammo[w->ammo1 & 31], true, hud_color, a);
	if (icon)
	    Hud_Put(x, y - icon / 8, &art->parts[ART_AMMO][hud_size], hud_color, a);
    }
    if (w->ammo2 >= 0 && hl_ammo[w->ammo2 & 31] > 0) {
	y -= high + high / 4;
	x = Hud_Number(hud_w - 4 * figure - icon, y, hl_ammo[w->ammo2 & 31], true,
		       hud_color, a);
	if (art)
	    Hud_Put(x, y - icon / 8, &art->parts[ART_AMMO2][hud_size], hud_color, a);
    }
}

static qboolean
Hud_DrawCrosshair(void)
{
    const hud_art_t *art = Hud_Art(hl_weapons[hl_hud.weapon].name);
    const qboolean closer = HL_ViewFov() != 0;
    const hud_part_t *p;
    float x, y;

    if (!art || (hl_hud.hidden & HUD_HIDE_WEAPONS) || cl.stats[STAT_HEALTH] <= 0)
	return art != NULL;
    p = &art->parts[closer ? ART_ZOOM : ART_CROSS][hud_size];
    if (hl_hud.aimed && art->parts[closer ? ART_ZOOMED : ART_AIMED][hud_size].sheet)
	p = &art->parts[closer ? ART_ZOOMED : ART_AIMED][hud_size];
    if (closer && !p->sheet)
	p = &art->parts[ART_CROSS][hud_size];
    HL_CrossPlace(&x, &y);
    Hud_Put((hud_w - p->at.w + (int)(x * hud_w)) / 2,
	    (hud_h - p->at.h + (int)(y * hud_h)) / 2, p, hud_white, 1);
    return true;
}

/* How much is left of it, as a line */
static void
Hud_AmmoLine(int x, int y, int id)
{
    static const byte green[3] = { 0, 255, 0 };
    const hl_weapon_t *w = &hl_weapons[id];
    const int wide = hud_size ? 20 : 10, high = hud_size ? 4 : 2;
    int full;

    if (w->ammo1 < 0 || w->max1 < 1)
	return;
    full = qclamp(hl_ammo[w->ammo1 & 31] * wide / w->max1, 0, wide);
    if (full)
	Hud_Fill(x, y, full, high, green, 1);
    if (full < wide)
	Hud_Fill(x + full, y, wide - full, high, hud_color, 0.5f);
}

static void
Hud_DrawMenu(void)
{
    const int choice = hl_hud.choice, slot = hl_weapons[choice].slot;
    const int bw = Hud_Width(PART_BUCKET), bh = Hud_Height(PART_BUCKET);
    const int gap = hud_size ? 5 : 2;
    int i, s, x = hud_size ? 10 : 4, top_y = hud_size ? 10 : 4;

    if (hl_hud.menu <= hls.time || !Hud_HasWeapon(choice))
	return;
    for (s = 0; s < 5; s++) {
	int y = top_y, wide = bw, pos;
	Hud_Put(x, y, &hud_parts[PART_BUCKET + s][hud_size], hud_color,
		s == slot ? 1 : 0.75f);
	y += bh + gap;
	for (pos = 0; pos < 32; pos++) {
	    for (i = 0; i < HL_WEAPONS; i++)
		if (hl_weapons[i].slot == s && hl_weapons[i].pos == pos && Hud_HasWeapon(i))
		    break;
	    if (i == HL_WEAPONS)
		continue;
	    if (s != slot) {
		Hud_Fill(x, y, bw, bh, Hud_HasAmmo(i) ? hud_color : hud_red, 0.4f);
		y += bh + gap;
	    } else {
		const hud_art_t *art = Hud_Art(hl_weapons[i].name);
		const hud_part_t *p;
		const byte *color = Hud_HasAmmo(i) ? hud_color : hud_red;
		if (!art || !art->parts[ART_WEAPON][hud_size].sheet)
		    art = Hud_Art("weapon_question");
		if (!art)
		    continue;
		p = &art->parts[i == choice ? ART_CHOSEN : ART_WEAPON][hud_size];
		Hud_Put(x, y, p, color, i == choice ? 1 : 0.75f);
		if (i == choice)
		    Hud_Put(x, y, &hud_parts[PART_SELECTION][hud_size], color, 1);
		Hud_AmmoLine(x + gap, y, i);
		wide = qmax(wide, p->at.w);
		y += p->at.h + gap;
	    }
	}
	x += wide + gap;
    }
}

static void
Hud_DrawGotten(void)
{
    const int step = hud_size ? 45 : 25;
    int i, k;

    for (i = 0; i < HL_GOTTEN; i++) {
	const hl_gotten_t *g = &hl_hud.got[i];
	const float left = g->until - (float)hls.time;
	const int y = hud_h - step * 3 - step * i;
	const hud_art_t *art = NULL;
	const hud_part_t *p = NULL;
	if (left <= 0 || y < 0)
	    continue;
	if (g->kind == HL_GOT_WEAPON) {
	    art = Hud_Art(hl_weapons[g->which].name);
	    p = art ? &art->parts[ART_WEAPON][hud_size] : NULL;
	} else if (g->kind == HL_GOT_ITEM)
	    p = &hud_parts[g->which][hud_size];
	else if (g->kind == HL_GOT_AMMO)
	    for (k = 0; k < HL_WEAPONS && !p; k++) {
		const hl_weapon_t *w = &hl_weapons[k];
		if (!w->name[0] || (w->ammo1 != g->which && w->ammo2 != g->which))
		    continue;
		art = Hud_Art(w->name);
		if (art)
		    p = &art->parts[w->ammo1 == g->which ? ART_AMMO : ART_AMMO2][hud_size];
		if (p && !p->sheet)
		    p = NULL;
	    }
	if (!p || !p->sheet)
	    continue;
	if (g->kind == HL_GOT_AMMO) {
	    const int x = hud_w - p->at.w - 10;
	    const int figures = g->count > 99 ? 3 : g->count > 9 ? 2 : 1;
	    Hud_Put(x, y, p, hud_color, left * 0.6f);
	    Hud_Number(x - 10 - figures * Hud_Width(PART_NUMBER), y, g->count, false,
		       hud_color, left * 0.6f);
	} else
	    Hud_Put(hud_w - p->at.w - 10, y, p, hud_color, left * 0.6f);
    }
}

/*
 * Letters
 */
static const qpic_t *
Hud_LetterAt(int c, const drawpart_t **at)
{
    static drawpart_t place;

    if (!hud_smallfont)
	return HL_FontLight(hud_size, c, at);
    place.s = (c & 15) * 8;
    place.t = (c >> 4) * 8;
    place.w = place.h = 8;
    *at = &place;
    return hud_smallfont;
}

static int
Hud_LetterWidth(int c)
{
    const drawpart_t *at;

    Hud_LetterAt(c, &at);
    return at->w;
}

static int
Hud_LineHeight(void)
{
    const drawpart_t *at;

    Hud_LetterAt('A', &at);
    return at->h + (hud_smallfont != NULL);
}

static void
Hud_Letter(int x, int y, int c, const byte *tint)
{
    const drawpart_t *at;
    const qpic_t *pic = Hud_LetterAt(c, &at);

    if (c > ' ' && at->w)
	Draw_Part(x * hud_scale, y * hud_scale, pic, at, hud_scale, tint);
}

/* A line of it: how many letters, which is up to the last space that lets it
 * stay in the picture; how wide; and how many are used up */
static int
Hud_Line(const char *s, int len, int *wide, int *used)
{
    int i, w = 0, space = -1, spacewide = 0;

    for (i = 0; i < len && s[i] != '\n'; i++) {
	const int c = (byte)s[i];
	if (c == '\r')
	    continue;
	if (c == ' ') {
	    space = i;
	    spacewide = w;
	}
	w += Hud_LetterWidth(c);
	if (w > hud_w - 8 && space > 0) {
	    *wide = spacewide;
	    *used = space + 1;
	    return space;
	}
    }
    *wide = w;
    *used = i < len ? i + 1 : i;
    return i;
}

static int
Hud_Place(float at, int size, int whole)
{
    if (at == -1)
	return (whole - size) / 2;
    return at < 0 ? (int)((1 + at) * whole) - size : (int)(at * whole);
}

/* Effect 2 writes a letter at a time, each lit up in a colour of its own as
 * it comes; the others come and go as a whole. */
static void
Hud_DrawMessage(hl_message_t *m)
{
    const float now = (float)hls.time - m->start;
    float amount = 1, end;
    int len, i, at, high = 0, y, wide, used, n;
    const char *s = Hud_Words(m, &len);

    end = (m->effect == 2 ? m->in * len : m->in) + m->hold;
    if (now > end + m->out || now < 0) {
	m->used = 0;
	return;
    }
    if (now > end)
	amount = 1 - (now - end) / m->out;
    else if (m->effect != 2 && now < m->in)
	amount = now / m->in;
    for (at = 0; at < len; at += used) {
	Hud_Line(s + at, len - at, &wide, &used);
	high += Hud_LineHeight();
    }
    y = Hud_Place(m->y, high, hud_h);
    y = qclamp(y, 0, qmax(0, hud_h - high));
    for (at = 0; at < len; at += used, y += Hud_LineHeight()) {
	int x;
	n = Hud_Line(s + at, len - at, &wide, &used);
	x = qmax(0, Hud_Place(m->x, wide, hud_w));
	for (i = 0; i < n; i++) {
	    const int c = (byte)s[at + i];
	    byte tint[3];
	    int k;
	    float old = 1;
	    if (c == '\r')
		continue;
	    if (m->effect == 2) {
		const float since = now - m->in * (at + i);
		if (since < 0)
		    return;
		old = since < m->fx ? since / m->fx : 1;
	    }
	    for (k = 0; k < 3; k++)
		tint[k] = (byte)(amount * (m->color[k] * old + m->color2[k] * (1 - old)));
	    Hud_Letter(x, y, c, tint);
	    x += Hud_LetterWidth(c);
	}
    }
}

static int
Hud_WordWidth(const char *s)
{
    int w = 0;

    for (; *s; s++)
	w += Hud_LetterWidth((byte)*s);
    return w;
}

static void
Hud_Word(int x, int y, const char *s, const byte *color, float amount)
{
    byte tint[3];
    int i;

    for (i = 0; i < 3; i++)
	tint[i] = (byte)(color[i] * amount);
    for (; *s; s++) {
	Hud_Letter(x, y, (byte)*s, tint);
	x += Hud_LetterWidth((byte)*s);
    }
}

/* Who has killed whom with what, in the upper right */
static void
Hud_DrawKills(void)
{
    const int high = qmax(Hud_LineHeight(), hud_parts[PART_SKULL][hud_size].at.h) + 2;
    int i, y = high;

    for (i = 0; i < HUD_KILLS; i++, y += high) {
	const hud_part_t *p = &hud_parts[hud_kills[i].part][hud_size];
	const float left = hud_kills[i].until - (float)hls.time;
	const int drop = (p->at.h - Hud_LineHeight()) / 2;
	int x = hud_w - 6;
	if (left <= 0)
	    continue;
	x -= Hud_WordWidth(hud_kills[i].who);
	Hud_Word(x, y + drop, hud_kills[i].who, hud_color, qmin(1.0f, left));
	x -= p->at.w + 4;
	Hud_Put(x, y, p, hud_color, qmin(1.0f, left));
	x -= Hud_WordWidth(hud_kills[i].by) + 4;
	Hud_Word(x, y + drop, hud_kills[i].by, hud_color, qmin(1.0f, left));
    }
}

/* How everybody stands, the best first */
/* Letters of light are lost on a bright sky: half of it is taken away behind
 * them, by a pic of which every other dot is black */
static void
Hud_Shade(int x, int y, int w, int h)
{
    drawpart_t part;
    int u, v;

    if (!hud_shade)
	return;
    x *= hud_scale, y *= hud_scale, w *= hud_scale, h *= hud_scale;
    part.s = part.t = 0;
    for (v = 0; v < h; v += HUD_SHADE)
	for (u = 0; u < w; u += HUD_SHADE) {
	    part.w = qmin(w - u, HUD_SHADE);
	    part.h = qmin(h - v, HUD_SHADE);
	    Draw_Part(x + u, y + v, hud_shade, &part, 1, NULL);
	}
}

static void
Hud_DrawScores(void)
{
    static const byte white[3] = { 230, 230, 230 };
    const int wide = qmin(hud_w - 16, (hud_size ? 420 : 280)), left = (hud_w - wide) / 2;
    int order[HL_MAXPLAYERS], count = 0, i, j, y = hud_h / 6;
    char s[32];

    for (i = 1; i <= hl_net.maxplayers; i++) {
	if (!hl_net.infos[i][0])
	    continue;
	for (j = count++; j > 0 && (hud_scores[order[j - 1]].frags < hud_scores[i].frags
		|| (hud_scores[order[j - 1]].frags == hud_scores[i].frags
		    && hud_scores[order[j - 1]].deaths > hud_scores[i].deaths)); j--)
	    order[j] = order[j - 1];
	order[j] = i;
    }
    Hud_Shade(left - 8, y - 6, wide + 16, (count + 1) * Hud_LineHeight() + 16);
    Hud_Word(left, y, hls.name, white, 1);
    Hud_Word(left + wide * 3 / 4 - Hud_WordWidth("score"), y, "score", white, 1);
    Hud_Word(left + wide - Hud_WordWidth("deaths"), y, "deaths", white, 1);
    y += Hud_LineHeight() + 4;
    for (i = 0; i < count && y < hud_h - Hud_LineHeight(); i++, y += Hud_LineHeight()) {
	const int num = order[i];
	const byte *color = num == hl_net.me ? white : hud_color;
	Hud_Word(left, y, Hud_PlayerName(num), color, 1);
	if (hud_teams)
	    Hud_Word(left + wide / 2 - Hud_WordWidth(hud_scores[num].team) / 2, y,
		     hud_scores[num].team, color, 1);
	snprintf(s, sizeof(s), "%d", hud_scores[num].frags);
	Hud_Word(left + wide * 3 / 4 - Hud_WordWidth(s), y, s, color, 1);
	snprintf(s, sizeof(s), "%d", hud_scores[num].deaths);
	Hud_Word(left + wide - Hud_WordWidth(s), y, s, color, 1);
    }
}

static void
Hud_DrawWords(void)
{
    int i;

    for (i = 0; i < HL_MESSAGES; i++)
	if (hl_hud.messages[i].used)
	    Hud_DrawMessage(&hl_hud.messages[i]);
    if (hl_hud.title > 0) {
	/* (as the title of that name in the file: a second, three, and one
	 * and a half) */
	static const byte grey[3] = { 180, 180, 180 };
	const hud_part_t *half = &hud_parts[PART_HALF][hud_size];
	const hud_part_t *life = &hud_parts[PART_LIFE][hud_size];
	const float now = (float)hls.time - hl_hud.title;
	const float a = now < 1 ? now : now < 4 ? 1 : 1 - (now - 4) / 1.5f;
	const int x = (hud_w - half->at.w - life->at.w) / 2, y = (hud_h - half->at.h) / 2;
	if (a < 0 || now > 5.5f)
	    hl_hud.title = 0;
	else if (half->sheet && life->sheet) {
	    Hud_Put(x, y, half, grey, a);
	    Hud_Put(x + half->at.w, y, life, grey, a);
	} else {
	    SCR_CenterPrint("H A L F - L I F E");
	    hl_hud.title = 0;
	}
    }
}

/* Without the pictures */
static void
Hud_DrawPlain(void)
{
    const int scale = SCR_GetUIScale();
    const int line = vid.height - 14 * scale;
    const hl_weapon_t *w = &hl_weapons[hl_hud.weapon];
    char s[64];

    if (hl_hud.menu > hls.time) {
	const char *n = hl_weapons[hl_hud.choice].name;
	if (!strncmp(n, "weapon_", 7))
	    n += 7;
	strlcpy(s, n, sizeof(s));
	Draw_StringScaled((vid.width - (int)strlen(s) * 8 * scale) / 2,
			  vid.height - 40 * scale, s, scale);
    }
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
    if (hl_hud.weapon && w->name[0]) {
	int n = 0;
	s[0] = 0;
	if (w->ammo1 >= 0 && hl_hud.clip >= 0)
	    n = snprintf(s, sizeof(s), "%d|%d", hl_hud.clip, hl_ammo[w->ammo1 & 31]);
	else if (w->ammo1 >= 0)
	    n = snprintf(s, sizeof(s), "%d", hl_ammo[w->ammo1 & 31]);
	if (w->ammo2 >= 0)
	    snprintf(s + n, sizeof(s) - n, " %d", hl_ammo[w->ammo2 & 31]);
	Draw_StringScaled(vid.width - ((int)strlen(s) + 1) * 8 * scale, line, s, scale);
    }
}

void
HL_DrawHud(void)
{
    qboolean suit;

    if (!hls.active || key_dest == key_menu || scr_drawloading)
	return;
    hud_scale = SCR_GetUIScale();
    hud_size = hud_scale >= 2 && vid.width >= 640 && hud_ready[1];
    if (hud_size)
	hud_scale /= 2;
    hud_w = (int)vid.width / hud_scale;
    hud_h = (int)vid.height / hud_scale;

    Hud_DrawWords();
    if (hl_net.maxplayers > 1) {
	Hud_DrawKills();
	if (sb_showscores || cl.intermission || cl.stats[STAT_HEALTH] <= 0)
	    Hud_DrawScores();
    }
    if (cl.intermission || (hl_hud.hidden & HUD_HIDE_ALL))
	return;
    suit = (EV2(HL_ME)->weapons & 0x80000000u) != 0;
    if (hud_ready[hud_size]) {
	Hud_DrawPain();
	if (suit && !(hl_hud.hidden & HUD_HIDE_HEALTH))
	    Hud_DrawHealth();
	if (suit && !(hl_hud.hidden & (HUD_HIDE_LAMP | HUD_HIDE_HEALTH)))
	    Hud_DrawLamp();
	if (suit) {
	    Hud_DrawAmmo();
	    Hud_DrawMenu();
	}
	Hud_DrawGotten();
	if (hl_hud.train > 0 && hud_train[hud_size]) {
	    const hud_sheet_t *s = hud_train[hud_size];
	    const int f = qclamp(hl_hud.train - 1, 0, s->frames - 1);
	    Hud_PutFrame(hud_w / 3 + s->pic[f]->width / 4,
			 hud_h - s->pic[f]->height - Hud_Height(PART_NUMBER), s, f,
			 hud_color, 1);
	}
    } else
	Hud_DrawPlain();
    if (hl_hud.weapon && !(hl_hud.hidden & HUD_HIDE_WEAPONS) && !Hud_DrawCrosshair())
	Draw_StringScaled(vid.width / 2 - 4 * SCR_GetUIScale(),
			  vid.height / 2 - 4 * SCR_GetUIScale(), "+", SCR_GetUIScale());
}

/* (forget.h) */
void HL_HudForget(void)
{
   FORGET(hl_hud);
   hud_loaded = -1;
   FORGET(hl_weapons);
   FORGET(hl_ammo);
   FORGET(hl_titles);
   FORGET(hud_sheets);
   FORGET(hud_parts);
   FORGET(hud_arts);
   FORGET(hud_numarts);
   FORGET(hud_numsheets);
   FORGET(hud_ready);
   FORGET(hud_pain);
   FORGET(hud_train);
   FORGET(hud_smallfont);
   FORGET(hud_shade);
   FORGET(hud_scores);
   FORGET(hud_kills);
   FORGET(hud_teams);
   FORGET(hud_size);
   FORGET(hud_scale);
   FORGET(hud_w);
   FORGET(hud_h);
}
