/*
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
/* lha.c -- see lha.h
 *
 * A block has a count of its symbols, the code lengths of three Huffman
 * codes (the lengths of the second are in the first) and the symbols: bytes,
 * and matches with a distance of up to LHA_WINDOW.  A code goes by its
 * length and then by its symbol, and is read from its highest bit on.
 */

#include <stdlib.h>
#include <string.h>

#include "lha.h"

#define MAX_LENGTH 16
#define SYMBOLS    510		/* bytes, and matches of 3 to 256 */
#define DISTANCES  14
#define LENGTHS    19
#define FAST       11		/* bits: a code of up to so many is one look */

typedef struct {
    uint16_t fast[1 << FAST];	/* symbol << 5 | length, 0: a longer one */
    uint32_t limit[MAX_LENGTH + 2];	/* behind the last code of a length */
    int first[MAX_LENGTH + 2];	/* what added to a code is its place */
    uint16_t sorted[SYMBOLS];
    int only;			/* the one symbol there is, of no bits; or -1 */
} code_t;

struct lha_s {
    lha_more_t more;
    void *of;
    const uint8_t *in, *in_end;
    uint64_t bits;		/* the next one is the highest */
    int have;
    int64_t taken;		/* bytes */
    int lacking;		/* zeros it was given behind the end */
    int left;			/* symbols of the block */
    int length, distance;	/* of a match that is not all there yet */
    code_t lengths, symbols, distances;
    uint8_t window[LHA_WINDOW];
};

lha_t *
Lha_New(void)
{
    return (lha_t *)malloc(sizeof(lha_t));
}

void
Lha_Free(lha_t *z)
{
    free(z);
}

/*
================
Bits
================
*/
static void
Fill(lha_t *z)
{
    while (z->have <= 56) {
	if (z->in == z->in_end) {
	    const size_t n = z->lacking ? 0 : z->more(z->of, &z->in);
	    z->in_end = z->in + n;
	    if (!n) {
		z->in = z->in_end = NULL;
		z->lacking++;
		z->have += 8;
		z->taken++;
		continue;
	    }
	}
	z->bits |= (uint64_t)*z->in++ << (56 - z->have);
	z->have += 8;
	z->taken++;
    }
}

#define PEEK(z, n) ((uint32_t)((z)->bits >> (64 - (n))))
#define SKIP(z, n) ((z)->bits <<= (n), (z)->have -= (n))

static uint32_t
Take(lha_t *z, int n)		/* 1 to 16 */
{
    uint32_t v;

    if (z->have < n)
	Fill(z);
    v = PEEK(z, n);
    SKIP(z, n);
    return v;
}

/*
================
Codes
================
*/
static int
Code_Make(code_t *c, const uint8_t *length, int count)
{
    int many[MAX_LENGTH + 1], at[MAX_LENGTH + 2];
    uint32_t code = 0;
    int i, l;

    c->only = -1;
    memset(many, 0, sizeof(many));
    for (i = 0; i < count; i++)
	many[length[i]]++;
    at[1] = 0;
    for (l = 1; l <= MAX_LENGTH; l++) {
	c->first[l] = at[l] - (int)code;
	at[l + 1] = at[l] + many[l];
	code += (uint32_t)many[l];
	c->limit[l] = code << (MAX_LENGTH - l);
	if (c->limit[l] > 1u << MAX_LENGTH)
	    return 0;
	code <<= 1;
    }
    if (c->limit[MAX_LENGTH] != 1u << MAX_LENGTH)
	return 0;
    for (i = 0; i < count; i++)
	if (length[i])
	    c->sorted[at[length[i]]++] = (uint16_t)i;
    memset(c->fast, 0, sizeof(c->fast));
    for (i = 0, l = 1; i < 1 << FAST; i++) {
	while (l <= FAST && (uint32_t)i << (MAX_LENGTH - FAST) >= c->limit[l])
	    l++;
	if (l > FAST)
	    break;
	c->fast[i] = (uint16_t)(c->sorted[(i >> (FAST - l)) + c->first[l]] << 5 | l);
    }
    return 1;
}

/* (with MAX_LENGTH bits there) */
static int
Code_Next(lha_t *z, const code_t *c)
{
    uint32_t bits;
    int l;

    if (c->only >= 0)
	return c->only;
    l = c->fast[PEEK(z, FAST)];
    if (l) {
	SKIP(z, l & 31);
	return l >> 5;
    }
    bits = PEEK(z, MAX_LENGTH);
    for (l = FAST + 1; l < MAX_LENGTH && bits >= c->limit[l]; l++)
	;
    SKIP(z, l);
    return c->sorted[(int)(bits >> (MAX_LENGTH - l)) + c->first[l]];
}

/* The lengths of the codes of the symbols' lengths, and of the distances */
static int
Small_Code(lha_t *z, code_t *c, int count, int bits, int gap)
{
    uint8_t length[LENGTHS];
    const int n = (int)Take(z, bits);
    int i = 0;

    memset(length, 0, sizeof(length));
    if (!n) {
	c->only = (int)Take(z, bits);
	return c->only < count;
    }
    if (n > count)
	return 0;
    while (i < n) {
	int l = (int)Take(z, 3);
	if (l == 7)
	    while (Take(z, 1))
		if (++l > MAX_LENGTH)
		    return 0;
	length[i++] = (uint8_t)l;
	if (i == gap)
	    i += (int)Take(z, 2);
    }
    return i <= count && Code_Make(c, length, count);
}

static int
Block_Begin(lha_t *z)
{
    uint8_t length[SYMBOLS];
    int n, i = 0;

    z->left = (int)Take(z, 16);
    if (!z->left || !Small_Code(z, &z->lengths, LENGTHS, 5, 3))
	return 0;
    n = (int)Take(z, 9);
    if (!n) {
	z->symbols.only = (int)Take(z, 9);
	if (z->symbols.only >= SYMBOLS)
	    return 0;
    } else {
	if (n > SYMBOLS)
	    return 0;
	memset(length, 0, sizeof(length));
	while (i < n) {
	    int l;
	    if (z->have < MAX_LENGTH)
		Fill(z);
	    l = Code_Next(z, &z->lengths);
	    if (l > 2)
		length[i++] = (uint8_t)(l - 2);
	    else
		i += !l ? 1 : l == 1 ? (int)Take(z, 4) + 3 : (int)Take(z, 9) + 20;
	}
	if (i > SYMBOLS || !Code_Make(&z->symbols, length, SYMBOLS))
	    return 0;
    }
    return Small_Code(z, &z->distances, DISTANCES, 4, -1);
}

/*
================
The stream
================
*/
void
Lha_Begin(lha_t *z, lha_more_t more, void *of, int bit, const uint8_t *window)
{
    z->more = more;
    z->of = of;
    z->in = z->in_end = NULL;
    z->bits = 0;
    z->have = z->lacking = z->left = z->length = 0;
    z->taken = 0;
    if (window)
	memcpy(z->window, window, LHA_WINDOW);
    else
	memset(z->window, ' ', LHA_WINDOW);	/* (matches may be of it) */
    if (bit)
	Take(z, bit);
}

int64_t
Lha_Tell(const lha_t *z)
{
    return z->taken * 8 - z->have;
}

lha_result_t
Lha_Read(lha_t *z, uint8_t *out, size_t size, int at_block, size_t *got)
{
    lha_result_t result = LHA_OK;
    size_t n = 0;

    while (n < size) {
	if (z->length) {
	    const size_t distance = (size_t)z->distance;
	    size_t many = (size_t)z->length;
	    if (many > size - n)
		many = size - n;
	    z->length -= (int)many;
	    for (; many && distance > n; many--, n++)
		out[n] = z->window[LHA_WINDOW - (distance - n)];
	    for (; many; many--, n++)
		out[n] = out[n - distance];
	    continue;
	}
	if (!z->left) {
	    if (at_block && n) {
		result = LHA_BLOCK;
		break;
	    }
	    if (!Block_Begin(z)) {
		result = LHA_DAMAGED;
		break;
	    }
	}
	/* (a match is 16 bits, 16 and 12 at most) */
	if (z->have < 48)
	    Fill(z);
	{
	    const int symbol = Code_Next(z, &z->symbols);
	    z->left--;
	    if (symbol < 256)
		out[n++] = (uint8_t)symbol;
	    else {
		int d = Code_Next(z, &z->distances);
		if (d > 1)
		    d = (1 << (d - 1)) + (int)Take(z, d - 1);
		z->distance = d + 1;
		z->length = symbol - 253;
	    }
	}
	if (z->lacking && z->have < z->lacking * 8) {
	    result = LHA_DAMAGED;	/* it has gone past its end */
	    break;
	}
    }
    if (n >= LHA_WINDOW)
	memcpy(z->window, out + n - LHA_WINDOW, LHA_WINDOW);
    else if (n) {
	memmove(z->window, z->window + n, LHA_WINDOW - n);
	memcpy(z->window + LHA_WINDOW - n, out, n);
    }
    *got = n;
    return result;
}

uint16_t
Lha_Sum(uint16_t sum, const uint8_t *data, size_t size)
{
    static const uint16_t nibble[16] = {
	0x0000, 0xcc01, 0xd801, 0x1400, 0xf001, 0x3c00, 0x2800, 0xe401,
	0xa001, 0x6c00, 0x7800, 0xb401, 0x5000, 0x9c01, 0x8801, 0x4400
    };

    while (size--) {
	sum ^= *data++;
	sum = (uint16_t)(sum >> 4 ^ nibble[sum & 15]);
	sum = (uint16_t)(sum >> 4 ^ nibble[sum & 15]);
    }
    return sum;
}
