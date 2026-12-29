/*
Copyright (C) 2026 The libretro team

This program is free software; you can redistribute it and/or
modify it under the terms of the GNU General Public License
as published by the Free Software Foundation; either version 2
of the License, or (at your option) any later version.

See the GNU General Public License for more details.
*/
/* hl_pieces.h -- what flies and lies about in Half-Life's levels and only the
 * client knows of: the pieces of what breaks, empty shells, and bubbles */

#ifndef HL_PIECES_H
#define HL_PIECES_H

#include "savestate.h"

/* How one sounds as it lands */
enum { PIECE_SILENT = 0, PIECE_SHELL, PIECE_SHOTSHELL, PIECE_GLASS, PIECE_METAL,
       PIECE_FLESH, PIECE_WOOD, PIECE_CONCRETE, PIECE_SOUNDS };

void HL_PiecesNewMap(void);
void HL_ShowPieces(void);
void HL_PiecesState(state_t *st);

/* Models by the level's number; sound is the message's: 0, 1 or 2 */
void HL_Shell(int model, const vec3_t org, const vec3_t vel, float yaw, int sound, float life);
/* count 0: as many as so large a thing has; flags are the message's */
void HL_Break(int model, const vec3_t org, const vec3_t size, const vec3_t vel, float random,
	      int count, float life, int flags);
/* speed 0: as they like */
void HL_Bubbles(const vec3_t from, const vec3_t to, float height, int model, int count,
		float speed, qboolean line);

#endif /* HL_PIECES_H */
