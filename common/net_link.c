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

/*
 * Quake's datagrams over the frontend's link bus
 * (RETRO_ENVIRONMENT_GET_LINK_INTERFACE), as a LAN driver beside UDP: the
 * datagram driver above it, with its sequencing and its connection
 * handshake, is the one every other transport uses.
 *
 * Protocol id "quake-dgram" (RETRO_LINK_PROTOCOL_QUAKE_DGRAM; RetroArch's
 * libretro-common/link/PROTOCOLS.md gives the format too).  A tick is one
 * frame of the console that owns the port, so the clock rate is its frame
 * rate, which this core takes at start and keeps.  A message is
 *
 *   bytes 0-1  the receiving socket's port, big-endian
 *   bytes 2-3  the sending socket's port, big-endian
 *   bytes 4-   one datagram, as Quake puts it in a UDP packet
 *
 * sent to one peer's index on the bus, or to RETRO_LINK_BROADCAST by a
 * console looking for a game.  Port 26000 (net_hostport) is where a
 * console that hosts a game listens.
 *
 * Time: everything a frame sends is stamped at the end of that frame, and
 * the port promises as much a frame ahead, so no advance ever has to wait
 * for a peer that has finished its last frame.  A frame takes what has
 * landed by its start.  A datagram therefore takes one frame to arrive.
 */

#include <stdio.h>
#include <string.h>

#include "common.h"
#include "console.h"
#include "net.h"
#include "net_link.h"
#include "quakedef.h"
#include "savestate.h"

#include "libretro.h"

#define LINK_PROTOCOL   RETRO_LINK_PROTOCOL_QUAKE_DGRAM
#define LINK_MAX_PORTS  8      /* consoles on one cable */
#define LINK_MAX_SOCKS  32
#define LINK_MAX_INBOX  64     /* datagrams one frame can take */
#define LINK_INBOX_SIZE 32768
#define LINK_HEADER     4
#define LINK_MTU        1400
#define LINK_FIRST_PORT 1024
#define LINK_BROADCAST_INDEX 255

/* An address is 0.76.75.<index on the bus>, which no host on a real
 * network has: the UDP driver and this one never take each other's. */
#define LINK_IP1 76
#define LINK_IP2 75

typedef struct {
    unsigned short port;   /* 0 for a free socket */
    qboolean       lost;   /* the cable changed under it */
} link_sock_t;

typedef struct {
    unsigned       ofs, len;
    unsigned short dst, src;
    unsigned char  from;
    unsigned char  taken;
} link_msg_t;

static struct retro_link_interface  link_if;
static struct retro_link_port_info  link_port;
static const struct retro_link_port_info *link_ports[2];
static retro_environment_t link_env;
static retro_link_port_t  *link_handle;
static qboolean  link_have_if;
static qboolean  link_in_run;
static uint64_t  link_tick;       /* this frame's start */
static int       link_me = -1;    /* index on the bus, -1 with no cable */
static unsigned  link_count;      /* ports on the bus, this one included */

static link_sock_t   link_socks[LINK_MAX_SOCKS];
static int           link_accept = -1;
static unsigned short link_next_port = LINK_FIRST_PORT;

static link_msg_t    link_inbox[LINK_MAX_INBOX];
static unsigned      link_inbox_count;
static unsigned      link_inbox_used;
static unsigned char link_inbox_data[LINK_INBOX_SIZE];
static unsigned char link_out[LINK_HEADER + NET_MAXMESSAGE];

static void Link_SetAddr(netadr_t *addr, unsigned index, int port)
{
    addr->ip.b[0] = 0;
    addr->ip.b[1] = LINK_IP1;
    addr->ip.b[2] = LINK_IP2;
    addr->ip.b[3] = (byte)index;
    addr->pad     = 0;
    NET_SetSocketPort(addr, port);
}

static qboolean Link_IsAddr(const netadr_t *addr)
{
    return addr->ip.b[0] == 0 && addr->ip.b[1] == LINK_IP1
        && addr->ip.b[2] == LINK_IP2;
}

/* ------------------------------------------------------------------ */
/* The frontend's side: the port and its clock                         */
/* ------------------------------------------------------------------ */

static void Link_Membership(void)
{
    unsigned count = 0;
    int me = link_handle ? link_if.peers(link_handle, &count) : -1;
    int i;

    if (me < 0)
        count = 0;
    if (me == link_me && count == link_count)
        return;
    /* Indexes on the bus are addresses here, and they hold only while
     * the membership does: every connection over the old cable ends. */
    for (i = 0; i < LINK_MAX_SOCKS; i++)
        if (link_socks[i].port && i != link_accept)
            link_socks[i].lost = true;
    link_me    = me;
    link_count = count;
}

static void Link_Attach(unsigned rate)
{
    memset(&link_if, 0, sizeof(link_if));
    link_have_if = false;
    link_handle  = NULL;
    if (!link_env || !rate)
        return;

    link_port.port        = 0;
    link_port.protocol_id = LINK_PROTOCOL;
    link_port.desc        = "Link Cable";
    link_port.clock_rate  = rate;
    link_port.max_ports   = LINK_MAX_PORTS;
    link_port.flags       = 0;
    link_port.idle_ticks  = 0;
    link_ports[0]         = &link_port;
    link_ports[1]         = NULL;

    link_if.interface_version = RETRO_LINK_INTERFACE_VERSION;
    link_if.ports             = link_ports;
    if (!link_env(RETRO_ENVIRONMENT_GET_LINK_INTERFACE, &link_if))
        return;
    link_have_if = true;
    link_handle  = link_if.attach(0, LINK_PROTOCOL, rate);
}

void Link_Setup(retro_environment_t env, unsigned rate)
{
    link_env  = env;
    link_tick = 0;
    link_me   = -1;
    link_count = 0;
    Link_Attach(rate);
}

void Link_Unload(void)
{
    if (link_have_if && link_handle)
        link_if.detach(link_handle);
    link_handle  = NULL;
    link_have_if = false;
    link_in_run  = false;
    link_me      = -1;
    link_count   = 0;
}

void Link_FrameBegin(void)
{
    uint32_t wake = RETRO_LINK_WAKE_MESSAGE;
    uint64_t at;
    unsigned from;
    size_t len;
    const unsigned char *p;

    link_inbox_count = 0;
    link_inbox_used  = 0;
    if (!link_have_if || !link_handle)
        return;

    link_in_run = true;
    link_if.advance(link_handle, link_tick, link_tick + 1, link_tick + 1, &wake);
    Link_Membership();

    while ((p = (const unsigned char *)
                link_if.peek(link_handle, &at, &from, &len)) != NULL) {
        /* What lands during this frame is next frame's. */
        if (at > link_tick)
            break;
        if (   len >= LINK_HEADER && len <= LINK_HEADER + NET_MAXMESSAGE
            && link_inbox_count < LINK_MAX_INBOX
            && link_inbox_used + (len - LINK_HEADER) <= LINK_INBOX_SIZE) {
            link_msg_t *m = &link_inbox[link_inbox_count++];
            m->ofs   = link_inbox_used;
            m->len   = (unsigned)(len - LINK_HEADER);
            m->dst   = (unsigned short)((p[0] << 8) | p[1]);
            m->src   = (unsigned short)((p[2] << 8) | p[3]);
            m->from  = (unsigned char)from;
            m->taken = 0;
            memcpy(link_inbox_data + m->ofs, p + LINK_HEADER, m->len);
            link_inbox_used += m->len;
        }
        link_if.recv_msg(link_handle, NULL, NULL, NULL, NULL);
    }
}

void Link_FrameEnd(void)
{
    if (!link_in_run)
        return;
    link_in_run = false;
    link_tick++;
    /* Nothing is sent before the end of the frame to come. */
    link_if.advance(link_handle, link_tick, link_tick + 1, link_tick, NULL);
}

qboolean Link_Available(void)
{
    return link_have_if && link_handle != NULL;
}

int Link_Peers(void)
{
    if (!Link_Available() || link_me < 0 || !link_count)
        return -1;
    return (int)link_count - 1;
}

/* ------------------------------------------------------------------ */
/* The LAN driver                                                      */
/* ------------------------------------------------------------------ */

int Link_OpenSocket(int port)
{
    int i, tries;

    if (!port) {
        for (tries = 0; tries < 65536 && !port; tries++) {
            unsigned short p = link_next_port++;
            if (link_next_port < LINK_FIRST_PORT)
                link_next_port = LINK_FIRST_PORT;
            if (p == net_hostport || p < LINK_FIRST_PORT)
                continue;
            for (i = 0; i < LINK_MAX_SOCKS; i++)
                if (link_socks[i].port == p)
                    break;
            if (i == LINK_MAX_SOCKS)
                port = p;
        }
    }
    for (i = 0; i < LINK_MAX_SOCKS; i++)
        if (!link_socks[i].port)
            break;
    if (i == LINK_MAX_SOCKS || !port)
        return -1;
    link_socks[i].port = (unsigned short)port;
    link_socks[i].lost = false;
    return i;
}

int Link_CloseSocket(int socket)
{
    if (socket < 0 || socket >= LINK_MAX_SOCKS)
        return -1;
    link_socks[socket].port = 0;
    link_socks[socket].lost = false;
    if (socket == link_accept)
        link_accept = -1;
    return 0;
}

int Link_Init(void)
{
    memset(link_socks, 0, sizeof(link_socks));
    link_accept    = -1;
    link_next_port = LINK_FIRST_PORT;
    return Link_OpenSocket(0);
}

void Link_Shutdown(void)
{
    memset(link_socks, 0, sizeof(link_socks));
    link_accept = -1;
}

void Link_Listen(qboolean state)
{
    if (state) {
        if (link_accept < 0)
            link_accept = Link_OpenSocket(net_hostport);
        return;
    }
    if (link_accept >= 0)
        Link_CloseSocket(link_accept);
}

int Link_CheckNewConnections(void)
{
    unsigned i;

    if (link_accept < 0)
        return -1;
    for (i = 0; i < link_inbox_count; i++)
        if (!link_inbox[i].taken
                && link_inbox[i].dst == link_socks[link_accept].port)
            return link_accept;
    return -1;
}

int Link_Read(int socket, void *buf, int len, netadr_t *addr)
{
    unsigned i;
    link_sock_t *s;

    if (socket < 0 || socket >= LINK_MAX_SOCKS || !link_socks[socket].port)
        return -1;
    s = &link_socks[socket];
    if (s->lost) {
        s->lost = false;
        return -1;
    }
    for (i = 0; i < link_inbox_count; i++) {
        link_msg_t *m = &link_inbox[i];
        if (m->taken || m->dst != s->port)
            continue;
        m->taken = 1;
        if ((int)m->len > len)
            continue;
        memcpy(buf, link_inbox_data + m->ofs, m->len);
        Link_SetAddr(addr, m->from, m->src);
        return (int)m->len;
    }
    return 0;
}

static int Link_Send(int socket, const void *buf, int len, unsigned to, int port)
{
    link_sock_t *s;

    if (socket < 0 || socket >= LINK_MAX_SOCKS || !link_socks[socket].port)
        return -1;
    if (len < 0 || len > NET_MAXMESSAGE)
        return -1;
    /* With no cable, or outside a frame, it goes nowhere, as into a
     * socket with nothing at its other end. */
    if (!link_in_run || link_me < 0)
        return len;
    s = &link_socks[socket];
    link_out[0] = (unsigned char)(port >> 8);
    link_out[1] = (unsigned char)port;
    link_out[2] = (unsigned char)(s->port >> 8);
    link_out[3] = (unsigned char)s->port;
    memcpy(link_out + LINK_HEADER, buf, (size_t)len);
    link_if.send_msg(link_handle, link_tick + 1,
            to == LINK_BROADCAST_INDEX ? RETRO_LINK_BROADCAST : to,
            link_out, (size_t)len + LINK_HEADER);
    return len;
}

int Link_Write(int socket, const void *buf, int len, const netadr_t *addr)
{
    if (!Link_IsAddr(addr))
        return -1;
    return Link_Send(socket, buf, len, addr->ip.b[3], NET_GetSocketPort(addr));
}

int Link_Broadcast(int socket, const void *buf, int len)
{
    return Link_Send(socket, buf, len, LINK_BROADCAST_INDEX, net_hostport);
}

int Link_GetSocketAddr(int socket, netadr_t *addr)
{
    int port = 0;
    if (socket >= 0 && socket < LINK_MAX_SOCKS)
        port = link_socks[socket].port;
    /* With no cable there is no index: one no peer has stands in. */
    Link_SetAddr(addr, link_me < 0 ? LINK_BROADCAST_INDEX - 1 : (unsigned)link_me,
                 port);
    return 0;
}

int Link_GetNameFromAddr(const netadr_t *addr, char *name)
{
    snprintf(name, NET_NAMELEN, "link cable, console %d", addr->ip.b[3] + 1);
    return 0;
}

/* "link" is whoever hosts on the cable; an address as NET_AdrToString
 * writes it is the console it names. */
int Link_GetAddrFromName(const char *name, netadr_t *addr)
{
    int n = 0, port = 0, digits = 0;
    const char *p;
    char prefix[16];

    if (!strcmp(name, "link")) {
        Link_SetAddr(addr, LINK_BROADCAST_INDEX, net_hostport);
        return 0;
    }
    snprintf(prefix, sizeof(prefix), "0.%d.%d.", LINK_IP1, LINK_IP2);
    if (strncmp(name, prefix, strlen(prefix)))
        return -1;
    for (p = name + strlen(prefix); *p >= '0' && *p <= '9' && digits < 3; p++, digits++)
        n = n * 10 + (*p - '0');
    if (!digits || n > 255)
        return -1;
    if (*p == ':') {
        for (p++, digits = 0; *p >= '0' && *p <= '9' && digits < 5; p++, digits++)
            port = port * 10 + (*p - '0');
        if (!digits || port > 65535)
            return -1;
    } else
        port = net_hostport;
    if (*p)
        return -1;
    Link_SetAddr(addr, (unsigned)n, port);
    return 0;
}

int Link_GetDefaultMTU(void)
{
    return LINK_MTU;
}

/* Where the port and its sockets are.  What is on its way over the cable is
 * the frontend's to keep: it saves and loads the consoles of a session
 * together, and the cable with them.  Between two frames nothing that came
 * is still waiting here. */
void Link_State(state_t *st)
{
    unsigned tick[2];
    int i, port, count = (int)link_count, next = link_next_port;

    tick[0] = (unsigned)(link_tick & 0xffffffffu);
    tick[1] = (unsigned)(link_tick >> 32);
    State_Words(st, tick, 2);
    State_Range(st, &link_me, -1, LINK_BROADCAST_INDEX - 1);
    State_Range(st, &count, 0, LINK_BROADCAST_INDEX);
    State_Range(st, &next, 0, 0xffff);
    State_Range(st, &link_accept, -1, LINK_MAX_SOCKS - 1);
    for (i = 0; i < LINK_MAX_SOCKS; i++) {
        port = link_socks[i].port | (link_socks[i].lost ? 0x10000 : 0);
        State_Range(st, &port, 0, 0x1ffff);
        link_socks[i].port = (unsigned short)port;
        link_socks[i].lost = port > 0xffff;
    }
    if (!st->loading)
        return;
    link_tick        = ((uint64_t)tick[1] << 32) | tick[0];
    link_count       = (unsigned)count;
    link_next_port   = (unsigned short)next;
    link_inbox_count = 0;
    link_inbox_used  = 0;
    if (link_accept >= 0 && !link_socks[link_accept].port)
        link_accept = -1;
    /* (where the cable is another one now, the next frame finds out:
     * Link_Membership.  With none there is nobody to find it out from.) */
    if (!Link_Available() && link_me >= 0) {
        for (i = 0; i < LINK_MAX_SOCKS; i++)
            if (link_socks[i].port && i != link_accept)
                link_socks[i].lost = true;
        link_me    = -1;
        link_count = 0;
    }
}

qboolean Link_SocketOpen(int socket)
{
    return socket >= 0 && socket < LINK_MAX_SOCKS && link_socks[socket].port;
}
