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
/* disc.h -- the image of a game's CD as a directory
 *
 * What lies on it in the open is found as "disc:/game/file", and so is what
 * its setup program would write, out of the setup program.
 */

#ifndef DISC_H
#define DISC_H

#include <libretro.h>

#include "qtypes.h"

#define DISC_ROOT "disc:"

/* Between the frontend's files (NULL: there are none of its) and the core */
void Disc_Init(const struct retro_vfs_interface_info *frontend);
void Disc_Shutdown(void);

/* Adds a disc's games to the directory.  Of a name that is there already
 * the first one stays. */
qboolean Disc_Mount(const char *path);
/* The directory the disc lies in: "dir/valve/x" goes before the disc's.
 * Told when it has a directory of the game's name; "" for none. */
void Disc_SetOver(const char *dir);
qboolean Disc_HasFile(const char *name);	/* "valve/pak0.pak" */
/* The n-th directory that has a list of what a Half-Life game is made of */
const char *Disc_Game(int n);

#endif /* DISC_H */
