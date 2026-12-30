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

/* FIXME - just for the htons() call below */
#if defined(_WIN32)
#ifdef _XBOX
#include <xtl.h>
#else
#include <winsock2.h>
#endif
#elif defined(MSB_FIRST)
/* Is already big-endian */
#ifndef htons
#define htons(x) (x)
#define ntohs(x) (x)
#endif
#elif defined(VITA) || defined(_3DS)
#else
#include <arpa/inet.h>
#endif

#include "forget.h"
#include "compat/strl.h"

#include "cmd.h"
#include "console.h"
#include "net.h"
#include "quakedef.h"
#include "client.h"
#include "hl_server.h"
#include "net_dgrm.h"
#include "net_loop.h"
#include "savestate.h"
#include "server.h"
#include "sys.h"
#include "zone.h"


#ifdef MSB_FIRST

#ifndef htons
#define htons(A) (A)
#endif

#ifndef htonl
#define htonl(A) (A)
#endif

#ifndef ntohs
#define ntohs(A) (A)
#endif

#ifndef ntohl
#define ntohl(A) (A)
#endif

#else

#ifndef htons
#define htons(A) ((((uint16_t)(A) & 0xff00) >> 8) | \
(((uint16_t)(A) & 0x00ff) << 8))
#endif

#ifndef htonl
#define htonl(A) ((((uint32_t)(A) & 0xff000000) >> 24) | \
(((uint32_t)(A) & 0x00ff0000) >> 8) | \
(((uint32_t)(A) & 0x0000ff00) << 8) | \
(((uint32_t)(A) & 0x000000ff) << 24))
#endif

#ifndef ntohs
#define ntohs htons
#endif

#ifndef ntohl
#define ntohl htohl
#endif
#endif

qsocket_t *net_activeSockets = NULL;
qsocket_t *net_freeSockets = NULL;
static int net_numsockets = 0;

qboolean tcpipAvailable = false;

int net_hostport;
int DEFAULTnet_hostport = 26000;

char my_tcpip_address[NET_NAMELEN];

static qboolean listening = false;

qboolean slistInProgress = false;
qboolean slistSilent = false;
qboolean slistLocal = true;
#define IS_LOOP_DRIVER(p) ((p) == &net_drivers[0])

static double slistStartTime;
static int slistLastShown;

static void Slist_Send(void *);
static void Slist_Poll(void *);
static PollProcedure slistSendProcedure = { NULL, 0.0, Slist_Send };
static PollProcedure slistPollProcedure = { NULL, 0.0, Slist_Poll };

sizebuf_t net_message;
byte net_scratch[NET_MAXMESSAGE];
int net_activeconnections = 0;

int messagesSent = 0;
int messagesReceived = 0;
int unreliableMessagesSent = 0;
int unreliableMessagesReceived = 0;

cvar_t net_messagetimeout = { "net_messagetimeout", "300" };
cvar_t hostname = { "hostname", "UNNAMED" };

net_driver_t *net_driver;
double net_time;


const char *
NET_GameName(void)
{
    return HL_Playable() ? "HALFLIFE" : "QUAKE";
}

const char *
NET_AdrToString(const netadr_t *a)
{
    static char s[64];
    const byte *b = a->ip.b;

    snprintf(s, sizeof(s), "%i.%i.%i.%i:%i", b[0], b[1], b[2], b[3], ntohs(a->port));

    return s;
}


double
SetNetTime(void)
{
    /* net_time used to come from Sys_DoubleTime, the
     * platform wall clock.  In a libretro core that's
     * a poor source -- it makes timeout / retransmit /
     * scheduling decisions vary with frontend pacing
     * jitter and host CPU load, instead of being
     * deterministic per frame.  host_time is a
     * synthetic clock advanced by exactly host_frametime
     * each Host_Frame (= 1.0/framerate from retro_run).
     * Same units (seconds), same monotonic property,
     * but tied to frame count instead of wall clock. */
    net_time = host_time;
    return net_time;
}


/*
 * ===================
 * NET_NewQSocket
 *
 * Called by drivers when a new communications endpoint is required
 * The sequence and buffer fields will be filled in properly
 * ===================
 */
qsocket_t *
NET_NewQSocket(void)
{
    qsocket_t *sock;

    if (!net_freeSockets)
	return NULL;

    if (net_activeconnections >= svs.maxclients)
	return NULL;

    /* get one from free list */
    sock = net_freeSockets;
    net_freeSockets = sock->next;

    /* add it to active list */
    sock->next = net_activeSockets;
    net_activeSockets = sock;

    sock->disconnected = false;
    sock->connecttime = net_time;
    strlcpy(sock->address, "UNSET ADDRESS", sizeof(sock->address));
    sock->driver = net_driver;
    sock->socket = 0;
    sock->driverdata = NULL;
    sock->canSend = true;
    sock->sendNext = false;
    sock->lastMessageTime = net_time;
    sock->ackSequence = 0;
    sock->sendSequence = 0;
    sock->unreliableSendSequence = 0;
    sock->sendMessageLength = 0;
    sock->receiveSequence = 0;
    sock->unreliableReceiveSequence = 0;
    sock->receiveMessageLength = 0;

    return sock;
}


void
NET_FreeQSocket(qsocket_t *sock)
{
    qsocket_t *s;

    /* remove it from active list */
    if (sock == net_activeSockets)
	net_activeSockets = net_activeSockets->next;
    else {
	for (s = net_activeSockets; s; s = s->next)
	    if (s->next == sock) {
		s->next = sock->next;
		break;
	    }
	if (!s) {
	    Sys_Error("%s: not active", __func__);
	    return;
	}
    }

    /* add it to free list */
    sock->next = net_freeSockets;
    net_freeSockets = sock;
    sock->disconnected = true;
}


static void
NET_Listen_f(void)
{
    int i;

    if (Cmd_Argc() != 2) {
	Con_Printf("\"listen\" is \"%u\"\n", listening ? 1 : 0);
	return;
    }

    listening = Q_atoi(Cmd_Argv(1)) ? true : false;

    for (i = 0; i < net_numdrivers;i++) {
	net_driver = &net_drivers[i];
	if (net_driver->initialized == false)
	    continue;
	net_driver->Listen(listening);
    }
}


static void
MaxPlayers_f(void)
{
    int n;

    if (Cmd_Argc() != 2) {
	Con_Printf("\"maxplayers\" is \"%u\"\n", svs.maxclients);
	return;
    }

    if (sv.active || HL_Active()) {
	Con_Printf
	    ("maxplayers can not be changed while a server is running.\n");
	return;
    }

    n = Q_atoi(Cmd_Argv(1));
    if (n < 1)
	n = 1;
    if (n > svs.maxclientslimit) {
	n = svs.maxclientslimit;
	Con_Printf("\"maxplayers\" set to \"%u\"\n", n);
    }

    if ((n == 1) && listening)
	Cbuf_AddText("listen 0\n");

    if ((n > 1) && (!listening))
	Cbuf_AddText("listen 1\n");

    svs.maxclients = n;
    if (n == 1) {
	Cvar_Set("deathmatch", "0");
	Cvar_Set("coop", "0");
    } else {
	if (coop.value)
	    Cvar_Set("deathmatch", "0");
	else
	    Cvar_Set("deathmatch", "1");
    }
}


static void
NET_Port_f(void)
{
    int n;

    if (Cmd_Argc() != 2) {
	Con_Printf("\"port\" is \"%u\"\n", net_hostport);
	return;
    }

    n = Q_atoi(Cmd_Argv(1));
    if (n < 1 || n > 65534) {
	Con_Printf("Bad value, must be between 1 and 65534\n");
	return;
    }

    DEFAULTnet_hostport = n;
    net_hostport = n;

    if (listening) {
	/* force a change to the new port */
	Cbuf_AddText("listen 0\n");
	Cbuf_AddText("listen 1\n");
    }
}


static void
PrintSlistHeader(void)
{
    Con_Printf("Server          Map             Users\n");
    Con_Printf("--------------- --------------- -----\n");
    slistLastShown = 0;
}


static void
PrintSlist(void)
{
    int n;

    for (n = slistLastShown; n < hostCacheCount; n++) {
	if (hostcache[n].maxusers)
	    Con_Printf("%-15.15s %-15.15s %2u/%2u\n", hostcache[n].name,
		       hostcache[n].map, hostcache[n].users,
		       hostcache[n].maxusers);
	else
	    Con_Printf("%-15.15s %-15.15s\n", hostcache[n].name,
		       hostcache[n].map);
    }
    slistLastShown = n;
}


static void
PrintSlistTrailer(void)
{
    if (hostCacheCount)
	Con_Printf("== end list ==\n\n");
    else
	Con_Printf("No games found.\n\n");
}


void
NET_Slist_f(void)
{
    if (slistInProgress)
	return;

    if (!slistSilent) {
	Con_Printf("Looking for games...\n");
	PrintSlistHeader();
    }

    slistInProgress = true;
    slistStartTime = host_time;

    SchedulePollProcedure(&slistSendProcedure, 0.0);
    SchedulePollProcedure(&slistPollProcedure, 0.001);

    hostCacheCount = 0;
}


static void
Slist_Send(void *arg)
{
    int i;

    for (i = 0; i < net_numdrivers; i++) {
	net_driver = &net_drivers[i];

	/* Only list the loop driver if slistLocal is true */
	if (!slistLocal && IS_LOOP_DRIVER(net_driver))
	    continue;
	if (net_driver->initialized == false)
	    continue;
	net_driver->SearchForHosts(true);
    }

    if ((host_time - slistStartTime) < 0.5)
	SchedulePollProcedure(&slistSendProcedure, 0.75);
}


static void
Slist_Poll(void *arg)
{
    int i;

    for (i = 0; i < net_numdrivers; i++) {
	net_driver = &net_drivers[i];

	/* Only list the loop driver if slistLocal is true */
	if (!slistLocal && IS_LOOP_DRIVER(net_driver))
	    continue;
	if (net_driver->initialized == false)
	    continue;
	net_driver->SearchForHosts(false);
    }

    if (!slistSilent)
	PrintSlist();

    if ((host_time - slistStartTime) < 1.5) {
	/* (every frame: what comes over the cable is there for one) */
	SchedulePollProcedure(&slistPollProcedure, 0.001);
	return;
    }

    if (!slistSilent)
	PrintSlistTrailer();
    slistInProgress = false;
    slistSilent = false;
    slistLocal = true;
}


/*
 * ===================
 * NET_Connect
 * ===================
 */
int hostCacheCount = 0;
hostcache_t hostcache[HOSTCACHESIZE];

qsocket_t *
NET_Connect(const char *host)
{
    qsocket_t *ret;
    int i, n;
    int numdrivers = net_numdrivers;
	
    SetNetTime();

    if (host && *host == 0)
	host = NULL;

    if (host) {
	if (strcasecmp(host, "local") == 0) {
	    numdrivers = 1;
	    goto JustDoIt;
	}

	if (hostCacheCount) {
	    for (n = 0; n < hostCacheCount; n++)
		if (strcasecmp(host, hostcache[n].name) == 0) {
		    host = hostcache[n].cname;
		    break;
		}
	    if (n < hostCacheCount)
		goto JustDoIt;
	}
    }

    /* The list of games is what the searches so far have found.  A
     * search takes frames, and nothing here waits for one: with no host
     * named and no single game known, one is started for the next try. */
    if (host == NULL) {
	if (hostCacheCount != 1) {
	    slistSilent = false;
	    NET_Slist_f();
	    return NULL;
	}
	host = hostcache[0].cname;
	Con_Printf("Connecting to...\n%s @ %s\n\n", hostcache[0].name, host);
    }

    if (hostCacheCount)
	for (n = 0; n < hostCacheCount; n++)
	    if (strcasecmp(host, hostcache[n].name) == 0) {
		host = hostcache[n].cname;
		break;
	    }

  JustDoIt:
    for (i = 0; i < numdrivers; i++) {
	net_driver = &net_drivers[i];
	if (net_driver->initialized == false)
	    continue;
	ret = net_driver->Connect(host);
	if (ret)
	    return ret;
    }

    if (host) {
	Con_Printf("\n");
	PrintSlistHeader();
	PrintSlist();
	PrintSlistTrailer();
    }

    return NULL;
}


/*
 * ===================
 * NET_CheckNewConnections
 * ===================
 */
qsocket_t *
NET_CheckNewConnections(void)
{
    int i;
    qsocket_t *ret = NULL;

    SetNetTime();

    for (i = 0; i < net_numdrivers; i++) {
	net_driver = &net_drivers[i];
	if (net_driver->initialized == false)
	    continue;
	if (!IS_LOOP_DRIVER(net_driver) && listening == false)
	    continue;
	ret = net_driver->CheckNewConnections();
	if (ret)
	    break;
    }

    return ret;
}

/*
 * ===================
 * NET_Close
 * ===================
 */
void
NET_Close(qsocket_t *sock)
{
    if (!sock)
	return;

    if (sock->disconnected)
	return;

    SetNetTime();

    /* call the driver_Close function */
    sock->driver->Close(sock);

    NET_FreeQSocket(sock);
}


/*
 * =================
 * NET_GetMessage
 *
 * If there is a complete message, return it in net_message
 *
 * returns 0 if no data is waiting
 * returns 1 if a message was received
 * returns -1 if connection is invalid
 * =================
 */
int
NET_GetMessage(qsocket_t *sock)
{
    int ret;

    if (!sock)
	return -1;

    if (sock->disconnected) {
	Con_Printf("%s: disconnected socket\n", __func__);
	return -1;
    }

    SetNetTime();

    ret = sock->driver->QGetMessage(sock);

    /* see if this connection has timed out (not for loop) */
    if (ret == 0 && (!IS_LOOP_DRIVER(sock->driver))) {
	if (net_time - sock->lastMessageTime > net_messagetimeout.value) {
	    NET_Close(sock);
	    return -1;
	}
    }

    if (ret > 0) {
	if (!IS_LOOP_DRIVER(sock->driver)) {
	    sock->lastMessageTime = net_time;
	    if (ret == 1)
		messagesReceived++;
	    else if (ret == 2)
		unreliableMessagesReceived++;
	}
    }

    return ret;
}


/*
 * ==================
 * NET_SendMessage
 *
 * Try to send a complete length+message unit over the reliable stream.
 * returns  0 : if the message cannot be delivered reliably, but the connection
 *	        is still considered valid
 * returns  1 : if the message was sent properly
 * returns -1 : if the connection died
 * ==================
 */
int
NET_SendMessage(qsocket_t *sock, sizebuf_t *data)
{
    int r;

    if (!sock)
	return -1;

    if (sock->disconnected) {
	Con_Printf("%s: disconnected socket\n", __func__);
	return -1;
    }

    SetNetTime();
    r = sock->driver->QSendMessage(sock, data);
    if (r == 1 && !IS_LOOP_DRIVER(sock->driver))
	messagesSent++;

    return r;
}


int
NET_SendUnreliableMessage(qsocket_t *sock, sizebuf_t *data)
{
    int r;

    if (!sock)
	return -1;

    if (sock->disconnected) {
	Con_Printf("NET_SendMessage: disconnected socket\n");
	return -1;
    }

    SetNetTime();
    r = sock->driver->SendUnreliableMessage(sock, data);
    if (r == 1 && !IS_LOOP_DRIVER(sock->driver))
	unreliableMessagesSent++;

    return r;
}


/*
 * ==================
 * NET_CanSendMessage
 *
 * Returns true or false if the given qsocket can currently accept a
 * message to be transmitted.
 * ==================
 */
qboolean
NET_CanSendMessage(qsocket_t *sock)
{
    int r;

    if (!sock)
	return false;

    if (sock->disconnected)
	return false;

    SetNetTime();

    r = sock->driver->CanSendMessage(sock);

    return r;
}


int
NET_SendToAll(sizebuf_t *data, double blocktime)
{
    int i;
    int count = 0;
    /* Loop is bounded by an iteration cap rather than
     * a wall-clock timeout: each iteration probes all
     * clients with non-blocking NET_CanSendMessage /
     * NET_GetMessage, so spinning depends on the
     * driver returning false repeatedly, not on time
     * passing.  In practice for the loopback driver
     * count is 0 from the start and the outer while
     * exits immediately.  For real-network clients
     * we cap at (blocktime seconds * 10000 iters/sec
     * worst case) -- if the driver hasn't drained in
     * that many spins something's broken and the
     * historical 3-second wall-clock timeout would
     * also have given up. */
    int max_iters = (int)(blocktime * 10000);
    int iters = 0;
    qboolean msg_init[MAX_SCOREBOARD]; /* data written */
    qboolean msg_sent[MAX_SCOREBOARD]; /* send completed */

    for (i = 0, host_client = svs.clients; i < svs.maxclients;
	 i++, host_client++) {
	if (host_client->netconnection && host_client->active) {
	    /*
	     * Loopback driver guarantees delivery, skip checks
	     */
	    if (IS_LOOP_DRIVER(host_client->netconnection->driver)) {
		NET_SendMessage(host_client->netconnection, data);
		msg_init[i] = true;
		msg_sent[i] = true;
		continue;
	    }
	    count++;
	    msg_init[i] = false;
	    msg_sent[i] = false;
	} else {
	    msg_init[i] = true;
	    msg_sent[i] = true;
	}
    }

    while (count) {
	count = 0;
	for (i = 0, host_client = svs.clients; i < svs.maxclients;
	     i++, host_client++) {
	    if (!msg_init[i]) {
		if (NET_CanSendMessage(host_client->netconnection)) {
		    msg_init[i] = true;
		    NET_SendMessage(host_client->netconnection, data);
		} else {
		    NET_GetMessage(host_client->netconnection);
		}
		count++;
		continue;
	    }

	    if (!msg_sent[i]) {
		if (NET_CanSendMessage(host_client->netconnection)) {
		    msg_sent[i] = true;
		} else {
		    NET_GetMessage(host_client->netconnection);
		}
		count++;
		continue;
	    }
	}
	if (++iters > max_iters)
	    break;
    }
    return count;
}


/*
 * ====================
 * NET_Init
 * ====================
 */
void
NET_Init(void)
{
    int i, num_inited;
    int controlSocket;
    qsocket_t *s;

    i = COM_CheckParm("-port");
    if (!i)
	i = COM_CheckParm("-udpport");

    if (i) {
	if (i < com_argc - 1)
	    DEFAULTnet_hostport = Q_atoi(com_argv[i + 1]);
	else
	    Sys_Error("%s: you must specify a number after -port", __func__);
    }
    net_hostport = DEFAULTnet_hostport;

    if (COM_CheckParm("-listen") || cls.state == ca_dedicated)
	listening = true;
    net_numsockets = svs.maxclientslimit;
    if (cls.state != ca_dedicated)
	net_numsockets++;

    SetNetTime();

    for (i = 0; i < net_numsockets; i++) {
	s = (qsocket_t *)Hunk_Alloc(sizeof(qsocket_t));
	s->next = net_freeSockets;
	net_freeSockets = s;
	s->disconnected = true;
    }

    /* allocate space for network message buffer */
    SZ_Alloc(&net_message, NET_MAXMESSAGE);

    Cvar_RegisterVariable(&net_messagetimeout);
    Cvar_RegisterVariable(&hostname);

    Cmd_AddCommand("slist", NET_Slist_f);
    Cmd_AddCommand("listen", NET_Listen_f);
    Cmd_AddCommand("maxplayers", MaxPlayers_f);
    Cmd_AddCommand("port", NET_Port_f);

    /* initialize all the drivers */
    num_inited = 0;
    for (i = 0; i < net_numdrivers; i++) {
	net_driver = &net_drivers[i];
	controlSocket = net_driver->Init();
	if (controlSocket == -1)
	    continue;
	num_inited++;
	net_driver->initialized = true;
	net_driver->controlSock = controlSocket;
	if (listening)
	    net_driver->Listen(true);
    }

    if (num_inited == 0 && cls.state == ca_dedicated)
	Sys_Error("Network not available!");

    if (*my_tcpip_address)
	Con_DPrintf("TCP/IP address %s\n", my_tcpip_address);
}

/*
 * ====================
 * NET_Shutdown
 * ====================
 */
void
NET_Shutdown(void)
{
    int i;
    qsocket_t *sock, *next;

    SetNetTime();

    for (sock = net_activeSockets; sock; sock = next) {
	next = sock->next;	/* (closing it moves it to the free ones) */
	NET_Close(sock);
    }

    /*
     * shutdown the drivers
     */
    for (i = 0; i < net_numdrivers; i++) {
	net_driver = &net_drivers[i];
	if (net_driver->initialized == true) {
	    net_driver->Shutdown();
	    net_driver->initialized = false;
	}
    }

    /* Reset socket-list heads.  Both lists are made of qsocket_t structs
     * Hunk_Alloc'd by NET_Init, which disappear when the libretro frontend
     * frees the heap between deinit and the next load_game.  Without this
     * reset, the old pointers persist into the next session and the first
     * NET_NewQSocket / iteration over net_activeSockets after reinit would
     * dereference freed memory. */
    net_freeSockets   = NULL;
    net_activeSockets = NULL;
}


static PollProcedure *pollProcedureList = NULL;

void
NET_Poll(void)
{
    PollProcedure *pp;

    SetNetTime();

    /*
     * FIXME - A procedure could schedule itself to the head of the list, but
     *         wouldn't be executed until next frame/tic; problem?
     */
    for (pp = pollProcedureList; pp; pp = pp->next) {
	if (pp->nextTime > net_time)
	    break;
	pollProcedureList = pp->next;
#ifdef _WIN32
        /* not sure what is going on here - params is void in NQ/net.h? */
        pp->procedure(pp->arg);
#else
	pp->procedure(pp->arg);
#endif
    }
}


void
SchedulePollProcedure(PollProcedure *proc, double timeOffset)
{
    PollProcedure *pp, *prev;

    /* Schedule against host_time (synthetic per-frame
     * clock).  The procedure list is processed in
     * NET_Poll where SetNetTime() copies host_time
     * into net_time and procedures with nextTime <=
     * net_time fire.  Same scale, no wall clock. */
    proc->nextTime = host_time + timeOffset;
    for (pp = pollProcedureList, prev = NULL; pp; pp = pp->next) {
	if (pp->nextTime >= proc->nextTime)
	    break;
	prev = pp;
    }

    if (prev == NULL) {
	proc->next = pollProcedureList;
	pollProcedureList = proc;
	return;
    }

    proc->next = pp;
    prev->next = proc;
}

/* ------------------------------------------------------------------ */
/* Save states                                                         */
/* ------------------------------------------------------------------ */

static void
NET_Unschedule(PollProcedure *proc)
{
    PollProcedure **pp;

    for (pp = &pollProcedureList; *pp; pp = &(*pp)->next)
	if (*pp == proc) {
	    *pp = proc->next;
	    return;
	}
}

static void
NET_ProcedureState(state_t *st, PollProcedure *proc)
{
    PollProcedure *pp;
    int waits = 0;
    double at = proc->nextTime;

    for (pp = pollProcedureList; pp; pp = pp->next)
	if (pp == proc)
	    waits = 1;
    State_Range(st, &waits, 0, 1);
    State_Double(st, &at);
    if (!st->loading)
	return;
    NET_Unschedule(proc);
    if (waits) {
	SchedulePollProcedure(proc, at - host_time);
	proc->nextTime = at;
    }
}

/* Lets go of the connections to other consoles, without a word to them */
void
NET_CutLink(void)
{
    qsocket_t *sock, *next;
    int i;

    for (sock = net_activeSockets; sock; sock = next) {
	next = sock->next;
	if (IS_LOOP_DRIVER(sock->driver))
	    continue;
	for (i = 0; i < svs.maxclients; i++)
	    if (svs.clients[i].netconnection == sock)
		svs.clients[i].netconnection = NULL;
	HL_NetCut(sock);
	if (cls.netcon == sock)
	    cls.netcon = NULL;
	NET_Close(sock);
    }
}

/* All of the network's side that is not the loop's (net_loop.c): who is
 * connected over the cable, and which games are looked for and found.  It
 * comes after the server's clients, which are told their connections here. */
void
NET_State(state_t *st, qboolean idle, qboolean joined)
{
    qsocket_t *socks[MAX_SCOREBOARD + 1], *sock;
    int i, k, n = 0, ref, was = listening;

    State_Double(st, &net_time);
    if (!st->loading) {
	for (sock = net_activeSockets; sock; sock = sock->next)
	    if (!IS_LOOP_DRIVER(sock->driver) && n < MAX_SCOREBOARD + 1)
		socks[n++] = sock;
    } else
	NET_CutLink();
    State_Range(st, &n, 0, MAX_SCOREBOARD + 1);
    if (st->loading) {
	/* (the last of them first: each goes to the head of the list) */
	for (i = n - 1; i >= 0; i--) {
	    if (!(sock = net_freeSockets)) {
		st->failed = true;
		return;
	    }
	    net_freeSockets    = sock->next;
	    sock->next         = net_activeSockets;
	    net_activeSockets  = sock;
	    sock->disconnected = false;
	    sock->driverdata   = NULL;
	    /* (closed like any other, should what follows fail) */
	    sock->driver       = &net_drivers[1];
	    sock->landriver    = &net_landrivers[0];
	    sock->socket       = -1;
	    socks[i]           = sock;
	}
    }

    if (idle)
	State_Range(st, &svs.maxclients, 1, svs.maxclientslimit);
    State_Range(st, &listening, 0, 1);
    if (st->loading && listening != was)
	for (i = 0; i < net_numdrivers; i++) {
	    net_driver = &net_drivers[i];
	    if (net_driver->initialized)
		net_driver->Listen(listening);
	}
    Datagram_State(st, socks, n);

    State_Range(st, &net_activeconnections, -MAX_SCOREBOARD, 2 * MAX_SCOREBOARD);
    if (sv.active)
	for (i = 0; i < svs.maxclients; i++) {
	    client_t *client = &svs.clients[i];
	    ref = -1;
	    if (!client->active)
		continue;
	    if (!st->loading)
		for (k = 0; k < n; k++)
		    if (client->netconnection == socks[k])
			ref = k;
	    State_Range(st, &ref, -1, n - 1);
	    if (st->loading)
		client->netconnection = ref < 0 ? Loop_Server() : socks[ref];
	}
    if (HL_Active())
	HL_NetLineState(st, socks, n);
    if (joined) {
	ref = -1;
	for (k = 0; k < n && !st->loading; k++)
	    if (cls.netcon == socks[k])
		ref = k;
	State_Range(st, &ref, 0, n - 1);
	if (st->loading)
	    cls.netcon = n > 0 && !st->failed ? socks[ref] : NULL;
    }

    State_Word(st, &slistInProgress);
    State_Word(st, &slistSilent);
    State_Word(st, &slistLocal);
    State_Double(st, &slistStartTime);
    State_Range(st, &slistLastShown, 0, HOSTCACHESIZE);
    NET_ProcedureState(st, &slistSendProcedure);
    NET_ProcedureState(st, &slistPollProcedure);
    State_Range(st, &hostCacheCount, 0, HOSTCACHESIZE);
    for (i = 0; i < hostCacheCount; i++)
	Datagram_HostState(st, &hostcache[i]);
}

/* (forget.h) */
void NET_Forget(void)
{
   FORGET(net_numsockets);
   FORGET(tcpipAvailable);
   FORGET(net_hostport);
   FORGET(my_tcpip_address);
   FORGET(listening);
   FORGET(slistInProgress);
   FORGET(slistSilent);
   FORGET(slistStartTime);
   FORGET(slistLastShown);
   FORGET(net_message);
   FORGET(net_activeconnections);
   FORGET(messagesSent);
   FORGET(messagesReceived);
   FORGET(unreliableMessagesSent);
   FORGET(unreliableMessagesReceived);
   FORGET(net_driver);
   FORGET(net_time);
   FORGET(hostCacheCount);
   FORGET(hostcache);
   FORGET(pollProcedureList);
   slistLocal = true;
}
