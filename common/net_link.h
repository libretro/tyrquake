/*
Copyright (C) 1996-1997 Id Software, Inc.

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

#ifndef NET_LINK_H
#define NET_LINK_H

#include "net.h"
#include "qtypes.h"

#include "libretro.h"

/* The LAN driver: Quake's datagrams over the frontend's link bus */
int  Link_Init(void);
void Link_Shutdown(void);
void Link_Listen(qboolean state);
int  Link_OpenSocket(int port);
int  Link_CloseSocket(int socket);
int  Link_CheckNewConnections(void);
int  Link_Read(int socket, void *buf, int len, netadr_t *addr);
int  Link_Write(int socket, const void *buf, int len, const netadr_t *addr);
int  Link_Broadcast(int socket, const void *buf, int len);
int  Link_GetSocketAddr(int socket, netadr_t *addr);
int  Link_GetNameFromAddr(const netadr_t *addr, char *name);
int  Link_GetAddrFromName(const char *name, netadr_t *addr);
int  Link_GetDefaultMTU(void);
qboolean Link_SocketOpen(int socket);

/* The frontend's side.  rate is the core's frames per second, the same
 * for as long as the game is loaded.  Setup is for retro_load_game and
 * Unload for retro_unload_game; FrameBegin and FrameEnd go round
 * everything a retro_run does. */
void Link_Setup(retro_environment_t env, unsigned rate);
void Link_Unload(void);
void Link_FrameBegin(void);
void Link_FrameEnd(void);

/* The frontend hosts a link bus for this console */
qboolean Link_Available(void);
/* The other consoles on the cable, -1 with nothing plugged in */
int Link_Peers(void);

/* For a save state (savestate.h) */
struct state_s;
void Link_State(struct state_s *st);

#endif /* NET_LINK_H */
