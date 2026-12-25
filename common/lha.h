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
/* lha.h -- what LHA packed ("-lh5-"), as a stream that is unpacked from its
 * start or from the start of any block of it
 */

#ifndef LHA_H
#define LHA_H

#include <stddef.h>
#include <stdint.h>

#define LHA_WINDOW 8192

typedef struct lha_s lha_t;

/* More of what is packed: how many bytes, 0 behind the last */
typedef size_t (*lha_more_t)(void *of, const uint8_t **data);

typedef enum { LHA_OK, LHA_BLOCK, LHA_DAMAGED } lha_result_t;

lha_t *Lha_New(void);
void Lha_Free(lha_t *z);
/* From the byte that "more" gives first, "bit" bits into it (0 to 7).
 * window: LHA_WINDOW bytes that are before what comes; NULL at the start */
void Lha_Begin(lha_t *z, lha_more_t more, void *of, int bit, const uint8_t *window);
/* Unpacks size bytes, or stops where a block begins if that is asked for.
 * The stream does not say where it ends: the caller knows. */
lha_result_t Lha_Read(lha_t *z, uint8_t *out, size_t size, int at_block, size_t *got);
/* The bits it has gone through, from the byte it began in */
int64_t Lha_Tell(const lha_t *z);

uint16_t Lha_Sum(uint16_t sum, const uint8_t *data, size_t size);

#endif /* LHA_H */
