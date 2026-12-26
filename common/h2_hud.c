/*
Copyright (C) 1996-1997 Id Software, Inc.
Copyright (C) 1997-1998 Raven Software Corp.
Copyright (C) 2005-2012 O.Sezer <sezero@users.sourceforge.net>
Copyright (C) 2026 The libretro team

This program is free software; you can redistribute it and/or
modify it under the terms of the GNU General Public License
as published by the Free Software Foundation; either version 2
of the License, or (at your option) any later version.

See the GNU General Public License for more details.
*/
/* h2_hud.c -- Hexen II's bar, inventory, plaques and what is told between
 * its chapters */

#include "forget.h"
#include "h2_local.h"
#include "h2_client.h"
#include "h2_server.h"
#include "savestate.h"
#include "cmd.h"
#include "draw.h"
#include "menu.h"
#include "screen.h"
#include "sound.h"

extern qboolean scr_drawloading;

#define BAR_TOP 46		/* what is seen of the bar */
#define BAR_ALL 144		/* with what one is and has */
#define BAR_NONE -23		/* nothing but the numbers */
#define INV_ICONS 6
#define INV_SECONDS 4
#define ABILITIES 400		/* in strings.txt */
#define PLAQUE_WIDTH 26
#define PLAQUE_LINES 27
#define RING_FLIGHT 1
#define RING_WATER 2
#define RING_TURNING 8

/* the counts of what one carries follow one another */
#define H2_CARRIED(n) ((int)(&h2_me.cnt_torch)[n])

static const qpic_t *h2_nums[11];
static qpic_t *h2_small[64];		/* the tiny letters, one by one */
static qpic_t *h2_big[27];		/* the large: A to Z and the slash */
static const signed char *h2_bigwidth;	/* of one before another, 27 by 27 */
static int h2_bar = BAR_TOP;
static qboolean h2_showinfo, h2_showpuzzles, h2_showtasks;
static int h2_impulse;
static char *h2_puzzles, *h2_tasks;	/* the lines of two files */

/* (of every class: amulet, bracer, breastplate, helmet) */
static const byte h2_armor[H2_CLASSES][4] = {
    { 8, 6, 2, 4 }, { 4, 8, 6, 2 }, { 2, 4, 8, 6 }, { 6, 2, 4, 8 }, { 6, 2, 4, 8 }
};

/* ----------------------------------------------------------------------
 * Pictures
 * ------------------------------------------------------------------- */

static const char *const h2_pics[] = {
    "topbar1", "topbar2", "topbumpl", "topbumpm", "topbumpr", "bmana",
    "bmanacov", "gmana", "gmanacov", "hpchain", "hpgem", "chnlcov", "chnrcov",
    "bmmana", "gmmana", "btmbar1", "btmbar2", "armor1", "armor2", "armor3",
    "armor4", "ring_f", "ring_w", "ring_t", "ring_r", "artisel", "ringhlth",
    "rhlthcvr", "rhlthcv2", "cport1", "cport2", "cport3", "cport4", "cport5"
};
static const char h2_turning[][8] = {	/* sixteen each */
    "rngfly", "rngwtr", "rngtrn", "pwrbook", "durhst", "durshd"
};

/* The names of the pictures that play needs, until there is none */
const char *
H2_PicName(int i)
{
    if (i < H2_COUNT(h2_pics))
	return va("gfx/%s.lmp", h2_pics[i]);
    i -= H2_COUNT(h2_pics);
    if (i < 10)
	return va("gfx/artinum%d.lmp", i);
    i -= 10;
    if (i < 15)
	return va("gfx/arti%02d.lmp", i);
    i -= 15;
    if (i < H2_COUNT(h2_turning) * 16)
	return va("gfx/%s%d.lmp", h2_turning[i / 16], (i & 15) + 1);
    return NULL;
}

/* Those that are in no file by themselves */
const void *
H2_OwnPic(int i)
{
    return i < 11 ? (const void *)h2_nums[i] : i < 75 ? h2_small[i - 11]
	: i < 75 + 27 ? h2_big[i - 75] : NULL;
}

void
H2_HudInit(void)
{
    const byte *font = (const byte *)W_GetLumpName("tinyfont");
    int i, x, y;

    for (i = 0; i < 10; i++)
	h2_nums[i] = (const qpic_t *)Draw_PicFromWad(va("num_%i", i));
    h2_nums[10] = (const qpic_t *)Draw_PicFromWad("num_minus");
    for (i = 0; i < 64; i++) {
	const byte *from = font + ((i >> 4) << 10) + ((i & 15) << 3);
	qpic_t *pic = (qpic_t *)Hunk_Alloc(sizeof(qpic_t) + 8 * 5);
	pic->width = 8;
	pic->height = 5;
	for (y = 0; y < 5; y++)
	    for (x = 0; x < 8; x++)
		pic->data[y * 8 + x] = from[y * 128 + x] ? from[y * 128 + x] : 255;
	h2_small[i] = pic;
    }
}

/* (the menu's pages are there before a game is) */
void
H2_MenuInit(void)
{
    const qpic_t *font;
    int i, x, y;

    for (i = 0; i < 27; i++)
	h2_big[i] = (qpic_t *)Hunk_Alloc(sizeof(qpic_t) + 20 * 20);
    font = Draw_CachePic("gfx/menu/bigfont.lmp");
    for (i = 0; i < 27; i++) {
	qpic_t *pic = h2_big[i];
	pic->width = pic->height = 20;
	memset(pic->data, 255, 20 * 20);
	for (y = 0; y < 20 && font->width == 160 && font->height == 80; y++)
	    for (x = 0; x < 20; x++) {
		const byte c = font->data[((i >> 3) * 20 + y) * 160 + (i & 7) * 20 + x];
		pic->data[y * 20 + x] = c ? c : 255;
	    }
    }
    h2_bigwidth = (const signed char *)COM_LoadHunkFile("gfx/menu/fontsize.lmp");
    if (com_filesize < 27 * 27)
	h2_bigwidth = NULL;
}

static int
H2_BigLetter(int c)
{
    return c >= 'A' && c <= 'Z' ? c - 'A' : c == '/' ? 26 : -1;
}

/* How far it is from one letter to the next */
static int
H2_BigStep(const char *s)
{
    const int c = H2_BigLetter(s[0]), next = H2_BigLetter(s[1]);

    if (c < 0)
	return s[0] == ' ' ? 12 : 0;
    return next < 0 || !h2_bigwidth ? 20
	: h2_bigwidth[c * 27 + next] + (s[0] == 'C' && s[1] == 'P' ? 3 : 0);
}

int
H2_BigWidth(const char *s)
{
    int w = 0;

    for (; *s; s++)
	w += H2_BigStep(s);
    return w;
}

void
H2_BigText(int x, int y, const char *s)
{
    const int scale = SCR_GetUIScale(), left = (vid.width - 320 * scale) / 2;

    for (; *s; x += H2_BigStep(s), s++)
	if (H2_BigLetter(*s) >= 0)
	    Draw_TransPicScaled(left + x * scale, y * scale, h2_big[H2_BigLetter(*s)], scale);
}

static int h2_scale, h2_left, h2_line;	/* of the bar, while it is drawn */

static void
H2_Pic(int x, int y, const char *name)
{
    const qpic_t *pic = Draw_CachePic(name);

    if (h2_line + (y + pic->height) * h2_scale > vid.height
	|| h2_line + y * h2_scale < 0)
	return;
    Draw_TransPicScaled(h2_left + x * h2_scale, h2_line + y * h2_scale, pic, h2_scale);
}

static void
H2_Small(int x, int y, const char *s)
{
    int c;

    for (; *s; s++, x += 6) {
	c = (byte)*s;
	c = c < 32 ? 0 : c >= 'a' && c <= 'z' ? c - 64 : c > '_' ? 0 : c - 32;
	if (c && h2_line + (y + 5) * h2_scale <= vid.height)
	    Draw_TransPicScaled(h2_left + x * h2_scale, h2_line + y * h2_scale,
				h2_small[c], h2_scale);
    }
}

static void
H2_SmallNumber(int x, int y, const char *fmt, float value)
{
    char s[32];

    snprintf(s, sizeof(s), fmt, (int)value);
    H2_Small(x, y, s);
}

static void
H2_Number(int x, int y, int number, int digits)
{
    char s[16];
    const char *p = s;
    int len;

    len = snprintf(s, sizeof(s), "%d", number);
    if (len > digits)
	p += len - digits;
    else
	x += (digits - len) * 13 / 2;
    for (; *p; p++, x += 13)
	Draw_TransPicScaled(h2_left + x * h2_scale, h2_line + y * h2_scale,
			    h2_nums[*p == '-' ? 10 : *p - '0'], h2_scale);
}

/* ----------------------------------------------------------------------
 * What one carries
 * ------------------------------------------------------------------- */

static void
H2_InventoryUpdate(void)
{
    h2_client_state_t *c = &h2_client;
    qboolean had[MAX_INVENTORY];
    int i, n;

    memset(had, 0, sizeof(had));
    for (i = n = 0; i < c->inv_count; i++)
	if (H2_CARRIED(c->inv_order[i]) > 0) {
	    had[c->inv_order[i]] = true;
	    c->inv_order[n++] = c->inv_order[i];
	}
    for (i = 0; i < MAX_INVENTORY; i++)
	if (!had[i] && H2_CARRIED(i) > 0)
	    c->inv_order[n++] = (byte)i;
    c->inv_count = n;
    if (c->inv_selected >= n)
	c->inv_selected = n - 1;
    if (n && c->inv_selected < 0)
	c->inv_selected = 0;
    if (n <= 1)
	c->inv_first = 0;
    else if (c->inv_first >= n || (c->inv_selected - c->inv_first + n) % n >= INV_ICONS)
	c->inv_first = c->inv_selected;
    h2_me.inventory = n ? (float)(c->inv_order[c->inv_selected] + 1) : 0;
    if (c->inv_seconds > 0)
	c->inv_seconds -= (float)host_frametime;
}

static void
H2_InventoryMove(int by)
{
    h2_client_state_t *c = &h2_client;
    const int n = c->inv_count;

    if (!H2_Active() || !n || cl.intermission)
	return;
    if (c->inv_seconds > 0) {
	const int seen = n < INV_ICONS ? n : INV_ICONS;
	const int edge = by < 0 ? c->inv_first : (c->inv_first + seen - 1) % n;
	if (c->inv_selected == edge)
	    c->inv_first = (c->inv_first + by + n) % n;
	c->inv_selected = (c->inv_selected + by + n) % n;
    }
    S_LocalSound("misc/invmove.wav");
    c->inv_seconds = INV_SECONDS;
}

static void H2_InvLeft_f(void) { H2_InventoryMove(-1); }
static void H2_InvRight_f(void) { H2_InventoryMove(1); }

static void
H2_InventoryGive(int impulse)
{
    if (!H2_Active() || !h2_client.inv_count || cl.intermission)
	return;
    h2_client.inv_seconds = 0;
    h2_impulse = impulse;
}

static void
H2_InvUse_f(void)
{
    if (H2_Active() && h2_client.inv_count && !cl.intermission)
	S_LocalSound("misc/invuse.wav");
    H2_InventoryGive(23);
}

static void H2_InvDrop_f(void) { H2_InventoryGive(44); }
static void H2_InvOff_f(void) { h2_client.inv_seconds = 0; }

int
H2_HudImpulse(void)
{
    const int i = h2_impulse;

    h2_impulse = 0;
    return i;
}

static void
H2_ShowInfo(qboolean on)
{
    if (!H2_Active() || cl.intermission || on == h2_showinfo)
	return;
    S_LocalSound(on ? "misc/barmovup.wav" : "misc/barmovdn.wav");
    h2_showinfo = on;
}

static void H2_InfoDown_f(void) { H2_ShowInfo(true); }
static void H2_InfoUp_f(void) { H2_ShowInfo(false); }
static void H2_PuzzlesDown_f(void) { h2_showpuzzles = true; }
static void H2_PuzzlesUp_f(void) { h2_showpuzzles = false; }
static void H2_TasksDown_f(void) { h2_showtasks = true; }
static void H2_TasksUp_f(void) { h2_showtasks = false; }

void
H2_HudCommands(void)
{
    Cmd_AddCommand("invleft", H2_InvLeft_f);
    Cmd_AddCommand("invright", H2_InvRight_f);
    Cmd_AddCommand("invuse", H2_InvUse_f);
    Cmd_AddCommand("invdrop", H2_InvDrop_f);
    Cmd_AddCommand("invoff", H2_InvOff_f);
    Cmd_AddCommand("+showinfo", H2_InfoDown_f);
    Cmd_AddCommand("-showinfo", H2_InfoUp_f);
    Cmd_AddCommand("+showdm", H2_PuzzlesDown_f);
    Cmd_AddCommand("-showdm", H2_PuzzlesUp_f);
    Cmd_AddCommand("+infoplaque", H2_TasksDown_f);
    Cmd_AddCommand("-infoplaque", H2_TasksUp_f);
}

void
H2_HudNewLevel(void)
{
    h2_impulse = 0;
    h2_showinfo = h2_showpuzzles = h2_showtasks = false;
    h2_client.inv_selected = -1;
    h2_puzzles = (char *)COM_LoadHunkFile("puzzles.txt");
    h2_tasks = H2_Portals() ? (char *)COM_LoadHunkFile("infolist.txt") : NULL;
}

/* A line of a text; false: it has none of that number */
static qboolean
H2_TextLine(const char *text, int num, char *line, int size)
{
    int n = 0;

    while (text && num-- > 0) {
	text = strchr(text, '\n');
	if (text)
	    text++;
    }
    if (!text || !*text)
	return false;
    while (*text && *text != '\n' && *text != '\r' && n < size - 1)
	line[n++] = *text++;
    line[n] = 0;
    return true;
}

/* ----------------------------------------------------------------------
 * The bar
 * ------------------------------------------------------------------- */

static void
H2_Mana(int x, const char *pic, const char *cover, float value)
{
    const int most = (int)h2_me.max_mana;
    const int mana = qclamp((int)value, 0, most);

    H2_SmallNumber(x + 11, 22, "%03d", (float)mana);
    if (mana) {
	H2_Pic(x, 26 - (int)(mana * 18.0f / most + 0.5f), pic);
	H2_Pic(x, 27, cover);
    }
}

static int
H2_ArmorClass(int class_)
{
    float has[4];
    int i, all = 0;

    has[0] = h2_me.armor_amulet;
    has[1] = h2_me.armor_bracer;
    has[2] = h2_me.armor_breastplate;
    has[3] = h2_me.armor_helmet;
    for (i = 0; i < 4; i++)
	if (has[i] > 0)
	    all += h2_armor[class_][i] + (int)has[i] / 5;
    return all;
}

static void
H2_Artifact(int x, int y, int num)
{
    const int count = H2_CARRIED(num);

    H2_Pic(x, y, va("gfx/arti%02d.lmp", num));
    if (count >= 10)
	H2_Pic(x + 16, y + 21, va("gfx/artinum%d.lmp", count / 10 % 10));
    if (count > 0)
	H2_Pic(x + 20, y + 21, va("gfx/artinum%d.lmp", count % 10));
}

static void
H2_Ring(int x, const char *pic, float left, const char *cover)
{
    if (left <= 0)
	return;
    H2_Pic(x, 119, pic);
    H2_Pic(x + 29 - (int)(26 * qclamp(left, 0.0f, 100.0f) / 100), 142, "gfx/ringhlth.lmp");
    H2_Pic(x + 29, 142, cover);
}

static void
H2_Armor(int x, const char *pic, float value)
{
    if (value <= 0)
	return;
    H2_Pic(x, 115, pic);
    H2_SmallNumber(x + 3, 136, "+%d", value);
}

/* The pieces of puzzles that one has */
static const char *
H2_PuzzlePiece(int i)
{
    const h2_string_t *p = &h2_me.puzzle_inv1;

    return p[i] ? H2_PR_GetString(p[i]) : "";
}

static void
H2_LowerBar(int class_)
{
    int i, piece;

    H2_Pic(0, 46, "gfx/btmbar1.lmp");
    H2_Pic(160, 46, "gfx/btmbar2.lmp");
    H2_Small(11, 48, H2_ClassName(class_));
    H2_Small(11, 58, "int");
    H2_SmallNumber(33, 58, "%02d", h2_me.intelligence);
    H2_Small(11, 64, "wis");
    H2_SmallNumber(33, 64, "%02d", h2_me.wisdom);
    H2_Small(11, 70, "dex");
    H2_SmallNumber(33, 70, "%02d", h2_me.dexterity);
    H2_Small(58, 58, "str");
    H2_SmallNumber(80, 58, "%02d", h2_me.strength);
    H2_Small(58, 64, "lvl");
    H2_SmallNumber(80, 64, "%02d", h2_me.level);
    H2_Small(58, 70, "exp");
    H2_SmallNumber(80, 70, "%06d", h2_me.experience);
    H2_Small(11, 79, "abilities");
    if ((int)h2_me.flags & FL_SPECIAL_ABILITY1)
	H2_Small(8, 89, H2_GetString(ABILITIES + (class_ - 1) * 2));
    if ((int)h2_me.flags & FL_SPECIAL_ABILITY2)
	H2_Small(8, 96, H2_GetString(ABILITIES + (class_ - 1) * 2 + 1));
    H2_Pic(134, 50, va("gfx/cport%d.lmp", class_));
    H2_Armor(164, "gfx/armor1.lmp", h2_me.armor_helmet);
    H2_Armor(205, "gfx/armor2.lmp", h2_me.armor_amulet);
    H2_Armor(246, "gfx/armor3.lmp", h2_me.armor_breastplate);
    H2_Armor(285, "gfx/armor4.lmp", h2_me.armor_bracer);
    H2_Ring(6, "gfx/ring_f.lmp", h2_me.ring_flight, "gfx/rhlthcvr.lmp");
    H2_Ring(44, "gfx/ring_w.lmp", h2_me.ring_water, "gfx/rhlthcvr.lmp");
    H2_Ring(81, "gfx/ring_t.lmp", h2_me.ring_turning, "gfx/rhlthcvr.lmp");
    H2_Ring(119, "gfx/ring_r.lmp", h2_me.ring_regeneration, "gfx/rhlthcv2.lmp");
    for (i = piece = 0; i < 8; i++) {
	const char *s = H2_PuzzlePiece(i);
	if (!*s)
	    continue;
	H2_Pic(194 + (piece % 4) * 31, piece < 4 ? 51 : 82, va("gfx/puzzle/%.9s.lmp", s));
	piece++;
    }
}

static void
H2_Bar(void)
{
    const int class_ = qclamp((int)h2_cl_playerclass.value, 1, H2_CLASSES);
    const float most = h2_me.max_health > 0 ? h2_me.max_health : 100;
    float *chain = &h2_client.chain;
    const float to = qclamp(h2_me.health, 0.0f, most) * 195 / most;
    float step;

    h2_scale = SCR_GetUIScale();
    h2_left = (vid.width - 320 * h2_scale) / 2;
    h2_bar = h2_showinfo ? BAR_ALL : scr_viewsize.value > 110 ? BAR_NONE : BAR_TOP;
    h2_line = vid.height - h2_bar * h2_scale;

    /* the gem moves to where it belongs */
    step = fabsf(to - *chain) * 5 * (float)host_frametime;
    if (step < 0.5f)
	step = 0.5f;
    *chain += qclamp(to - *chain, -step, step);

    if (h2_client.inv_seconds > 0) {
	const int y = h2_bar < 0 ? h2_bar - 34 : -37;
	const int n = h2_client.inv_count;
	int i;
	for (i = 0; i < INV_ICONS && i < n; i++) {
	    const int at = (h2_client.inv_first + i) % n;
	    if (at == h2_client.inv_selected)
		H2_Pic(73 + i * 33, y - 12, "gfx/artisel.lmp");
	    H2_Artifact(64 + i * 33, y, h2_client.inv_order[at]);
	}
    }
    if (h2_bar < 0) {
	const int y = h2_bar - 37;
	const int off = h2_left;
	h2_left = 0;
	H2_Pic(3, y, "gfx/bmmana.lmp");
	H2_Pic(3, y + 18, "gfx/gmmana.lmp");
	H2_SmallNumber(10, y + 6, "%03d", qclamp(h2_me.bluemana, 0.0f, h2_me.max_mana));
	H2_SmallNumber(10, y + 24, "%03d", qclamp(h2_me.greenmana, 0.0f, h2_me.max_mana));
	H2_Number(38, y + 18, (int)h2_me.health, 3);
	h2_left = off * 2;
	if (h2_client.inv_count)
	    H2_Artifact(288, y + 7, h2_client.inv_order[h2_client.inv_selected]);
	return;
    }
    H2_Pic(0, -23, "gfx/topbumpl.lmp");
    H2_Pic(138, -8, "gfx/topbumpm.lmp");
    H2_Pic(269, -23, "gfx/topbumpr.lmp");
    H2_Pic(0, 0, "gfx/topbar1.lmp");
    H2_Pic(160, 0, "gfx/topbar2.lmp");
    H2_Mana(190, "gfx/bmana.lmp", "gfx/bmanacov.lmp", h2_me.bluemana);
    H2_Mana(232, "gfx/gmana.lmp", "gfx/gmanacov.lmp", h2_me.greenmana);
    H2_Number(58, 14, h2_me.health < -99 ? -99 : (int)h2_me.health, 3);
    H2_Pic(45 + ((int)*chain & 7), 38, "gfx/hpchain.lmp");
    H2_Pic(45 + (int)*chain, 36, "gfx/hpgem.lmp");
    H2_Pic(43, 36, "gfx/chnlcov.lmp");
    H2_Pic(267, 36, "gfx/chnrcov.lmp");
    H2_Number(105, 14, H2_ArmorClass(class_ - 1), 2);
    if (h2_bar == BAR_ALL)
	H2_LowerBar(class_);
    if (h2_client.inv_count)
	H2_Artifact(144, 3, h2_client.inv_order[h2_client.inv_selected]);
}

/* What works on him, in the corner */
static void
H2_Active_(void)
{
    static const struct { byte flag, pics, art; } on[] = {
	{ RING_TURNING, 2, 0 }, { RING_WATER, 1, 0 }, { RING_FLIGHT, 0, 0 },
	{ ART_TOMEOFPOWER, 3, 1 }, { ART_HASTE, 4, 1 }, { ART_INVINCIBILITY, 5, 1 }
    };
    const int frame = 1 + ((int)(cl.time * 16) & 15);
    int i, x, ring = 1;

    for (i = 0; i < 3; i++)
	if ((int)h2_me.rings_active & on[i].flag) {
	    Draw_TransPicScaled(vid.width - 50 * h2_scale, ring * h2_scale,
		Draw_CachePic(va("gfx/%s%d.lmp", h2_turning[on[i].pics], frame)), h2_scale);
	    ring += 33;
	}
    for (x = ring > 1 ? 100 : 50; i < H2_COUNT(on); i++)
	if ((int)h2_me.artifact_active & on[i].flag) {
	    Draw_TransPicScaled(vid.width - x * h2_scale, h2_scale,
		Draw_CachePic(va("gfx/%s%d.lmp", h2_turning[on[i].pics], frame)), h2_scale);
	    x += 50;
	}
}

/* ----------------------------------------------------------------------
 * Words
 * ------------------------------------------------------------------- */

typedef struct {
    short from[PLAQUE_LINES], to[PLAQUE_LINES];
    int count;
} h2_lines_t;

/* Where the lines of a text break: at '@', and at a width */
static void
H2_Break(const char *text, int width, h2_lines_t *l)
{
    int at = 0, start = 0, space = -1, was;

    for (l->count = 0;; at++) {
	if (at - start >= width || text[at] == '@' || !text[at]) {
	    was = space;
	    if (text[at] == '@' || space == -1 || !text[at])
		space = at;
	    l->from[l->count] = (short)start;
	    l->to[l->count] = (short)space;
	    if (++l->count == PLAQUE_LINES)
		return;
	    start = text[at] == '@' ? at + 1 : was == -1 ? space : space + 1;
	    space = -1;
	}
	if (text[at] == ' ')
	    space = at;
	else if (!text[at])
	    return;
    }
}

/* How much of them has come is given, and what was not is given back */
static int
H2_Lines(const char *text, const h2_lines_t *l, int y, int letters, qboolean white)
{
    char s[80];
    int i, n;

    for (i = 0; i < l->count && letters > 0; i++, y += 8) {
	n = l->to[i] - l->from[i];
	n = n > 79 ? 79 : n;
	n = n > letters ? letters : n;
	letters -= n;
	memcpy(s, text + l->from[i], n);
	s[n] = 0;
	if (white)
	    M_PrintWhite((40 - n) * 4, y, s);
	else
	    M_Print((40 - n) * 4, y, s);
    }
    return letters;
}

static void
H2_Plaque(const char *text, int width)
{
    h2_lines_t l;
    int y;

    if (!*text)
	return;
    H2_Break(text, width, &l);
    y = (25 - l.count) * 4;
    M_DrawTextBox((40 - width - 6) * 4, y - 16, width + 4, l.count + 2);
    H2_Lines(text, &l, y, 9999, false);
}

/* The text in the middle, as the core has it: with ends to its lines */
void
H2_CenterPrint(const char *text)
{
    char s[1024];
    h2_lines_t l;
    int i, n = 0;

    H2_Break(text, 38, &l);
    for (i = 0; i < l.count; i++) {
	const int len = l.to[i] - l.from[i];
	if (n + len + 2 > (int)sizeof(s))
	    break;
	if (i)
	    s[n++] = '\n';
	memcpy(s + n, text + l.from[i], len);
	n += len;
    }
    s[n] = 0;
    SCR_CenterPrint(s);
}

static void
H2_Puzzles(void)
{
    char line[96], name[24];
    int i, j, piece = 0;

    for (i = 0; i < 8; i++) {
	const char *s = H2_PuzzlePiece(i);
	const char *full = "Unknown";
	const int y = 40 + (piece & 3) * 32;
	if (!*s)
	    continue;
	strlcpy(name, s, sizeof(name));
	for (j = 1; H2_TextLine(h2_puzzles, j, line, sizeof(line)); j++) {
	    char *space = strpbrk(line, " \t");
	    if (!space)
		continue;
	    *space = 0;
	    if (!strcasecmp(line, name)) {
		full = space + 1 + strspn(space + 1, " \t");
		break;
	    }
	}
	Draw_TransPicScaled((vid.width - 320 * h2_scale) / 2 + (piece < 4 ? 10 : 278) * h2_scale,
			    y * h2_scale, Draw_CachePic(va("gfx/puzzle/%.9s.lmp", name)),
			    h2_scale);
	if (piece < 4)
	    M_PrintWhite(45, y, full);
	else
	    M_PrintWhite(275 - (int)strlen(full) * 8, y + 18, full);
	piece++;
    }
}

/* What is still to do (the mission pack says so) */
static void
H2_Tasks(void)
{
    char text[1024], line[128];
    int i;

    strlcpy(text, "Objectives:", sizeof(text));
    for (i = 0; i < 64; i++)
	if ((i < 32 ? h2_info_mask >> i : h2_info_mask2 >> (i - 32)) & 1
	    && H2_TextLine(h2_tasks, i, line, sizeof(line))) {
	    strlcat(text, "@@", sizeof(text));
	    strlcat(text, line, sizeof(text));
	}
    H2_Plaque(text, PLAQUE_WIDTH + 4);
}

/* Between the chapters: a picture and what goes with it */
static void
H2_Intermission(void)
{
    const char *text = H2_GetString(h2_client.message_index);
    const int flags = h2_client.intermission_flags;
    const int scale = SCR_GetUIScale();
    h2_lines_t l;
    int letters;

    if (COM_FileExists(h2_client.intermission_pic)) {
	Draw_Fill(0, 0, vid.width, vid.height, 0);
	/* (white is no hole here) */
	Draw_PicScaled((vid.width - 320 * scale) / 2, (vid.height - 200 * scale) / 2,
		       Draw_CachePic(h2_client.intermission_pic), scale);
    }
    h2_client.intermission_time += (float)host_frametime;
    letters = (int)(h2_client.intermission_time * 20);
    if (flags & INTERMISSION_PRINT_DELAY)
	letters = letters > 50 ? letters - 50 : 0;
    H2_Break(text, 38, &l);
    letters = H2_Lines(text, &l, flags & INTERMISSION_PRINT_TOPMOST ? 16
		       : (25 - l.count) * 4, letters, (flags & INTERMISSION_PRINT_WHITE) != 0);
    if (h2_client.lasting_time && letters >= 20 * h2_client.lasting_time)
	H2_CL_SetupIntermission(h2_client.intermission_next);
}

void
H2_DrawHud(void)
{
    if (!H2_Active() || scr_drawloading)
	return;
    if (cl.intermission) {
	H2_Intermission();
	return;
    }
    H2_InventoryUpdate();
    H2_Bar();
    H2_Active_();
    if (key_dest != key_game)
	return;
    if (h2_showpuzzles)
	H2_Puzzles();
    if (h2_showtasks)
	H2_Tasks();
    H2_Plaque(h2_client.plaque, PLAQUE_WIDTH);
}

/* ------------------------------------------------------------------- */

static const struct {
    short message;
    byte flags, lasts, next;
    char pic[8];
} h2_chapters[] = {
#define SLOW (INTERMISSION_PRINT_DELAY | INTERMISSION_PRINT_WHITE)
    { 0, 0, 0, 0, "" },
    { 395, 0, 0, 0, "meso" },	/* famine is dead */
    { 396, 0, 0, 0, "egypt" },	/* death */
    { 397, 0, 0, 0, "roman" },	/* pestilence */
    { 398, 0, 0, 0, "castle" },	/* war */
    { 408, 0, 0, 0, "castle" },	/* the demo is over */
    { 392, SLOW | INTERMISSION_PRINT_TOP, 15, 7, "end-1" },	/* eidolon */
    { 393, SLOW | INTERMISSION_PRINT_TOP, 15, 8, "end-2" },
    { 394, SLOW | INTERMISSION_PRINT_TOPMOST, 0, 0, "end-3" },
    { 391, INTERMISSION_PRINT_WHITE, 0, 0, "castle" },	/* the bundled one */
    { 538, 0, 0, 0, "mpend" },	/* praevus */
    { 545, 0, 0, 0, "mpmid" },	/* to tibet */
    { 561, INTERMISSION_NO_MENUS, 0, 0, "end-3" }
#undef SLOW
};

void
H2_CL_SetupIntermission(int num)
{
    cl.intermission = num;
    if (num < 1 || num >= H2_COUNT(h2_chapters))
	return;
    h2_client.message_index = h2_chapters[num].message;
    h2_client.intermission_flags = h2_chapters[num].flags;
    h2_client.lasting_time = h2_chapters[num].lasts;
    h2_client.intermission_next = h2_chapters[num].next;
    strlcpy(h2_client.intermission_pic, va("gfx/%s.lmp", h2_chapters[num].pic),
	    sizeof(h2_client.intermission_pic));
    h2_client.intermission_time = 0;
}

void
H2_HudState(state_t *st)
{
    State_Word(st, &h2_impulse);
    State_Word(st, &h2_showinfo);
    State_Word(st, &h2_showpuzzles);
    State_Word(st, &h2_showtasks);
}

/* (forget.h) */
void H2_HudForget(void)
{
   FORGET(h2_small);
   FORGET(h2_big);
   FORGET(h2_bigwidth);
   FORGET(h2_showinfo);
   FORGET(h2_showpuzzles);
   FORGET(h2_showtasks);
   FORGET(h2_impulse);
   FORGET(h2_puzzles);
   FORGET(h2_tasks);
   h2_bar = BAR_TOP;
}
