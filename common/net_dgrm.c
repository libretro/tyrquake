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

extern int m_state;

/* Nothing here knows of sockets: the LAN drivers under this one do
 * (UDP), or do not (the link cable), and a platform without a network
 * builds this file all the same. */
#include <stdlib.h>
#include <string.h>

#include "compat/strl.h"
#include "compat/posix_string.h"

#include "cmd.h"
#include "common.h"
#include "console.h"
#include "keys.h"
#include "menu.h"
#include "net.h"
#include "net_dgrm.h"
#include "net_link.h"
#include "quakedef.h"
#include "hl_server.h"
#include "savestate.h"
#include "server.h"
#include "screen.h"
#include "sys.h"

/* statistic counters */
static int packetsSent = 0;
static int packetsReSent = 0;
static int packetsReceived = 0;
static int receivedDuplicateCount = 0;
static int shortPacketCount = 0;
static int droppedDatagrams;

static net_driver_t *dgrm_driver;

static struct {
    unsigned int length;
    unsigned int sequence;
    byte data[NET_MAXMESSAGE];
} packetBuffer;

#ifdef DEBUG
static const char *
StrAddr(netadr_t *addr)
{
    static char buf[32];

    snprintf(buf, sizeof(buf), "%d.%d.%d.%d:%d",
	    addr->ip.b[0], addr->ip.b[1], addr->ip.b[2], addr->ip.b[3],
	    (((const byte *)&addr->port)[0] << 8) | ((const byte *)&addr->port)[1]);
    return buf;
}
#endif

/* The outer struct has a union as its first member; explicit braces
 * around the union initializer keep GCC 15's -Wmissing-braces quiet. */
#define DG_ADDR_ANY  0u
#define DG_ADDR_NONE 0xFFFFFFFFu
static netadr_t banAddr = { { DG_ADDR_ANY  }, 0, 0 };
static netadr_t banMask = { { DG_ADDR_NONE }, 0, 0 };

/* "a.b.c.d" as an address in network order; DG_ADDR_NONE if it is not one */
static unsigned
Datagram_ParseAddr(const char *text)
{
    netadr_t a;
    int i;

    a.ip.l = 0;
    for (i = 0; i < 4; i++) {
	char *end;
	long v = strtol(text, &end, 10);
	if (end == text || v < 0 || v > 255 || *end != (i < 3 ? '.' : 0))
	    return DG_ADDR_NONE;
	a.ip.b[i] = (byte)v;
	text = end + 1;
    }
    return a.ip.l;
}

static void
NET_Ban_f(void)
{
   char addrStr[32];
   char maskStr[32];
   void (*print)(const char *fmt, ...);

   if (cmd_source == src_command) {
      if (!sv.active) {
         Cmd_ForwardToServer();
         return;
      }
      print = Con_Printf;
   }
   else
   {
      if (pr_global_struct->deathmatch)
         return;
      print = SV_ClientPrintf;
   }

   switch (Cmd_Argc())
   {
      case 1:
         if (banAddr.ip.l != DG_ADDR_ANY)
         {
            strlcpy(addrStr, NET_AdrToString(&banAddr), sizeof(addrStr));
            strlcpy(maskStr, NET_AdrToString(&banMask), sizeof(maskStr));
            print("Banning %s [%s]\n", addrStr, maskStr);
         } else
            print("Banning not active\n");
         break;

      case 2:
         if (strcasecmp(Cmd_Argv(1), "off") == 0)
            banAddr.ip.l = DG_ADDR_ANY;
         else
            banAddr.ip.l = Datagram_ParseAddr(Cmd_Argv(1));
         banMask.ip.l = DG_ADDR_NONE;
         break;

      case 3:
         banAddr.ip.l = Datagram_ParseAddr(Cmd_Argv(1));
         banMask.ip.l = Datagram_ParseAddr(Cmd_Argv(2));
         break;

      default:
         print("BAN ip_address [mask]\n");
         break;
   }
}

/* The next piece of the message in hand, or with resend the piece last
 * sent again, under the sequence number it went out with */
static int
SendPacket(qsocket_t *sock, qboolean resend)
{
    unsigned int packetLen;
    unsigned int dataLen;
    unsigned int eom;

    if (sock->sendMessageLength <= sock->mtu) {
	dataLen = sock->sendMessageLength;
	eom = NETFLAG_EOM;
    } else {
	dataLen = sock->mtu;
	eom = 0;
    }
    packetLen = NET_HEADERSIZE + dataLen;

    packetBuffer.length = BigLong(packetLen | (NETFLAG_DATA | eom));
    if (resend)
	packetBuffer.sequence = BigLong(sock->sendSequence - 1);
    else
	packetBuffer.sequence = BigLong(sock->sendSequence++);
    memcpy(packetBuffer.data, sock->sendMessage, dataLen);

    if (sock->landriver->Write(sock->socket, &packetBuffer, packetLen,
			       &sock->addr) == -1)
	return -1;

    sock->lastSendTime = net_time;
    packetsSent++;

    return 1;
}

/*
 * A connection being made.  No reply can come back inside the frame that
 * asked, and nothing waits for one: the socket is handed to the client at
 * once, and until the host has accepted it, it carries nothing.
 */
#define CONNECT_RESEND  1.0
#define CONNECT_TIMEOUT 10.0

static struct {
    qsocket_t *sock;
    netadr_t   to;
    qboolean   any;        /* whoever answers is meant */
    double     resend;     /* net_time of the next request */
    double     deadline;
} dg_connect;

int
Datagram_SendMessage(qsocket_t *sock, sizebuf_t *data)
{
#ifdef DEBUG
    if (data->cursize == 0)
	Sys_Error("%s: zero length message", __func__);

    if (sock->canSend == false)
	Sys_Error("%s: called with canSend == false", __func__);
#endif

    /* This one stays out of the DEBUG gate.  The other two
     * assertions above are protocol-state sanity checks;
     * this one guards a memcpy into sock->sendMessage,
     * which is sized NET_MAXMESSAGE.  Currently the engine
     * keeps every sizebuf_t passed in here at maxsize <=
     * NET_MAXMESSAGE (SZ_GetSpace enforces cursize <=
     * maxsize, so the precondition holds transitively), so
     * this never fires in well-behaved code.  But if a
     * future change ever wires a larger sizebuf through
     * here -- or if SZ_GetSpace's invariant gets broken
     * upstream -- the memcpy below overruns sock->
     * sendMessage straight into adjacent qsocket_t fields
     * (sendMessageLength, mtu, the function-pointer ack
     * accounting, etc.). Crash loudly rather than corrupt
     * silently. */
    if (data->cursize > NET_MAXMESSAGE) {
	Sys_Error("%s: message too big %u", __func__, data->cursize);
	return -1;
    }

    memcpy(sock->sendMessage, data->data, data->cursize);
    sock->sendMessageLength = data->cursize;
    sock->canSend = false;

    return SendPacket(sock, false);
}

static int
SendMessageNext(qsocket_t *sock)
{
    sock->sendNext = false;

    return SendPacket(sock, false);
}

static int
ReSendMessage(qsocket_t *sock)
{
    sock->sendNext = false;

    return SendPacket(sock, true);
}


qboolean
Datagram_CanSendMessage(qsocket_t *sock)
{
    if (dg_connect.sock == sock)
	return false;
    if (sock->sendNext)
	SendMessageNext(sock);

    return sock->canSend;
}


qboolean
Datagram_CanSendUnreliableMessage(qsocket_t *sock)
{
    return true;
}


int
Datagram_SendUnreliableMessage(qsocket_t *sock, sizebuf_t *data)
{
    int packetLen;

#ifdef DEBUG
    if (data->cursize == 0)
	Sys_Error("%s: zero length message", __func__);

    if (data->cursize > sock->mtu)
	Sys_Error("%s: message too big %u", __func__, data->cursize);
#endif

    /* Memory bound on the unreliable path.  See Datagram_
     * SendMessage for the full reasoning; the same memcpy-
     * past-buffer-end concern applies here but against the
     * shared packetBuffer.data (sized NET_MAXMESSAGE) rather
     * than sock->sendMessage.  The DEBUG check above is the
     * stricter MTU-compliance assertion; this one is the
     * weaker but mandatory memory-safety floor that must
     * survive a release build. */
    if (data->cursize > NET_MAXMESSAGE) {
	Sys_Error("%s: message too big %u", __func__, data->cursize);
	return -1;
    }

    packetLen = NET_HEADERSIZE + data->cursize;

    packetBuffer.length = BigLong(packetLen | NETFLAG_UNRELIABLE);
    packetBuffer.sequence = BigLong(sock->unreliableSendSequence++);
    memcpy(packetBuffer.data, data->data, data->cursize);

    if (sock->landriver->Write(sock->socket, &packetBuffer, packetLen,
			       &sock->addr) == -1)
	return -1;

    packetsSent++;
    return 1;
}


static void
Datagram_ConnectRequest(qsocket_t *sock)
{
    SZ_Clear(&net_message);
    /* save space for the header, filled in later */
    MSG_WriteLong(&net_message, 0);
    MSG_WriteByte(&net_message, CCREQ_CONNECT);
    MSG_WriteString(&net_message, NET_GameName());
    MSG_WriteByte(&net_message, NET_PROTOCOL_VERSION);
    MSG_WriteControlHeader(&net_message);
    sock->landriver->Write(sock->socket, net_message.data,
			   net_message.cursize, &dg_connect.to);
    SZ_Clear(&net_message);
    dg_connect.resend = net_time + CONNECT_RESEND;
}

static void
Datagram_ConnectFailed(const char *reason)
{
    dg_connect.sock = NULL;
    Con_Printf("%s\n", reason);
    snprintf(m_return_reason, sizeof(m_return_reason), "%s", reason);
    if (m_return_onerror) {
	key_dest = key_menu;
	m_state = m_return_state;
	m_return_onerror = false;
    }
}

/* 0 while the host has not answered, -1 when there will be no game, 1
 * once it has accepted: what it sent behind its answer is then read */
static int
Datagram_ConnectPoll(qsocket_t *sock)
{
    net_landriver_t *driver = sock->landriver;
    netadr_t readaddr;
    int ret, control, command;

    for (;;) {
	SZ_Clear(&net_message);
	ret = driver->Read(sock->socket, net_message.data,
			   net_message.maxsize, &readaddr);
	if (ret < 0) {
	    Datagram_ConnectFailed("Network Error");
	    return -1;
	}
	if (ret == 0)
	    break;
	if (ret < (int)sizeof(int)
	    || (!dg_connect.any && NET_AddrCompare(&readaddr, &dg_connect.to)))
	    continue;
	net_message.cursize = ret;
	MSG_BeginReading();
	control = MSG_ReadControlHeader();
	if (control == -1
	    || (control & (~NETFLAG_LENGTH_MASK)) != NETFLAG_CTL
	    || (control & NETFLAG_LENGTH_MASK) != ret)
	    continue;
	command = MSG_ReadByte();
	if (command == CCREP_REJECT) {
	    Datagram_ConnectFailed(MSG_ReadString());
	    return -1;
	}
	if (command != CCREP_ACCEPT)
	    continue;
	/* The host answers from where it listens; the game is on the
	 * socket it names. */
	sock->addr = readaddr;
	NET_SetSocketPort(&sock->addr, MSG_ReadLong());
	driver->GetNameFromAddr(&readaddr, sock->address);
	Con_Printf("Connection accepted\n");
	sock->lastMessageTime = net_time;
	m_return_onerror = false;
	if (key_dest == key_menu && m_state == m_return_state) {
	    key_dest = key_game;	/* (it was waited for there) */
	    m_state = 0;
	}
	dg_connect.sock = NULL;
	SZ_Clear(&net_message);
	return 1;
    }
    SZ_Clear(&net_message);
    /* (over the cable a game is waited for as long as he likes) */
    if (dg_connect.any ? Link_Peers() < 0 : net_time >= dg_connect.deadline) {
	Datagram_ConnectFailed("No Response");
	return -1;
    }
    if (net_time >= dg_connect.resend)
	Datagram_ConnectRequest(sock);
    return 0;
}

int
Datagram_GetMessage(qsocket_t *sock)
{
    unsigned int length;
    unsigned int flags;
    int ret = 0;
    netadr_t readaddr;
    unsigned int sequence;
    unsigned int count;

    if (dg_connect.sock == sock) {
	ret = Datagram_ConnectPoll(sock);
	if (ret <= 0)
	    return ret;
	ret = 0;
    }

    if (!sock->canSend)
	if ((net_time - sock->lastSendTime) > 1.0)
	    ReSendMessage(sock);

    while (1) {
	int actual;
	length = sock->landriver->Read(sock->socket, &packetBuffer,
				       NET_MESSAGESIZE, &readaddr);
	if (length == 0)
	    break;

	if (length == -1) {
	    Con_Printf("Read error\n");
	    return -1;
	}

	if (NET_AddrCompare(&readaddr, &sock->addr) != 0) {
#ifdef DEBUG
	    Con_DPrintf("Forged packet received\n");
	    Con_DPrintf("Expected: %s\n", StrAddr(&sock->addr));
	    Con_DPrintf("Received: %s\n", StrAddr(&readaddr));
#endif
	    continue;
	}

	if (length < NET_HEADERSIZE) {
	    shortPacketCount++;
	    continue;
	}

	/* Stash the wire-read byte count before we overwrite
	 * 'length' with the in-packet announced length below.
	 * Without this the announced length is trusted blindly:
	 * a peer that has cleared the source-address check
	 * (a previously-authenticated client, or anyone on a
	 * spoofable / connectionless transport) can send a
	 * tiny actual datagram whose header announces up to
	 * NETFLAG_LENGTH_MASK (0xFFFF) bytes, and the
	 * SZ_Write / memcpy below then copies up to that many
	 * bytes of stale packetBuffer.data from the previous
	 * recv into net_message or sock->receiveMessage.  In
	 * the DATA path the same overcount accumulates across
	 * fragments into sock->receiveMessage[NET_MAXMESSAGE],
	 * which sock->receiveMessageLength can drive past the
	 * end of that fixed buffer. */
	actual = (int)length;

	length = BigLong(packetBuffer.length);
	flags = length & (~NETFLAG_LENGTH_MASK);
	length &= NETFLAG_LENGTH_MASK;

	/* Announced length must (a) cover at least the header
	 * we already required, and (b) not exceed what we
	 * actually read off the wire.  Drop the packet rather
	 * than try to recover -- it's malformed by definition. */
	if ((int)length < NET_HEADERSIZE || (int)length > actual) {
	    shortPacketCount++;
	    continue;
	}

	if (flags & NETFLAG_CTL)
	    continue;

	sequence = BigLong(packetBuffer.sequence);
	packetsReceived++;

	if (flags & NETFLAG_UNRELIABLE) {
	    if (sequence < sock->unreliableReceiveSequence) {
		Con_DPrintf("Got a stale datagram\n");
		ret = 0;
		break;
	    }
	    if (sequence != sock->unreliableReceiveSequence) {
		count = sequence - sock->unreliableReceiveSequence;
		droppedDatagrams += count;
		Con_DPrintf("Dropped %u datagram(s)\n", count);
	    }
	    sock->unreliableReceiveSequence = sequence + 1;

	    length -= NET_HEADERSIZE;

	    SZ_Clear(&net_message);
	    SZ_Write(&net_message, packetBuffer.data, length);

	    ret = 2;
	    break;
	}

	if (flags & NETFLAG_ACK) {
	    if (sequence != (sock->sendSequence - 1)) {
		Con_DPrintf("Stale ACK received\n");
		continue;
	    }
	    if (sequence == sock->ackSequence) {
		sock->ackSequence++;
		if (sock->ackSequence != sock->sendSequence)
		    Con_DPrintf("ack sequencing error\n");
	    } else {
		Con_DPrintf("Duplicate ACK received\n");
		continue;
	    }
	    sock->sendMessageLength -= sock->mtu;
	    if (sock->sendMessageLength > 0) {
		memmove(sock->sendMessage, sock->sendMessage + sock->mtu,
			sock->sendMessageLength);
		sock->sendNext = true;
	    } else {
		sock->sendMessageLength = 0;
		sock->canSend = true;
	    }
	    continue;
	}

	if (flags & NETFLAG_DATA) {
	    packetBuffer.length = BigLong(NET_HEADERSIZE | NETFLAG_ACK);
	    packetBuffer.sequence = BigLong(sequence);
	    sock->landriver->Write(sock->socket, &packetBuffer, NET_HEADERSIZE,
				   &readaddr);

	    if (sequence != sock->receiveSequence) {
		receivedDuplicateCount++;
		continue;
	    }
	    sock->receiveSequence++;

	    length -= NET_HEADERSIZE;

	    /* receiveMessage is a NET_MAXMESSAGE-sized
	     * accumulator across DATA fragments.  Reject
	     * fragments that would push us off the end --
	     * a peer cycling sequenced DATA packets that
	     * each declare a fragment near the per-packet
	     * cap would otherwise overrun sock->
	     * receiveMessage long before the EOM. */
	    if (sock->receiveMessageLength + length > NET_MAXMESSAGE) {
		Con_DPrintf("Datagram_GetMessage: oversized DATA fragment, "
			    "dropping connection\n");
		return -1;
	    }

	    if (flags & NETFLAG_EOM) {
		SZ_Clear(&net_message);
		SZ_Write(&net_message, sock->receiveMessage,
			 sock->receiveMessageLength);
		SZ_Write(&net_message, packetBuffer.data, length);
		sock->receiveMessageLength = 0;

		ret = 1;
		break;
	    }

	    memcpy(sock->receiveMessage + sock->receiveMessageLength,
		   packetBuffer.data, length);
	    sock->receiveMessageLength += length;
	    continue;
	}
    }

    if (sock->sendNext)
	SendMessageNext(sock);

    return ret;
}

static void
PrintStats(qsocket_t *s)
{
    Con_Printf("canSend = %4u   \n", s->canSend);
    Con_Printf("sendSeq = %4u   ", s->sendSequence);
    Con_Printf("recvSeq = %4u   \n", s->receiveSequence);
    Con_Printf("\n");
}

static void
NET_Stats_f(void)
{
    qsocket_t *s;

    if (Cmd_Argc() == 1) {
	Con_Printf("unreliable messages sent   = %i\n",
		   unreliableMessagesSent);
	Con_Printf("unreliable messages recv   = %i\n",
		   unreliableMessagesReceived);
	Con_Printf("reliable messages sent     = %i\n", messagesSent);
	Con_Printf("reliable messages received = %i\n", messagesReceived);
	Con_Printf("packetsSent                = %i\n", packetsSent);
	Con_Printf("packetsReSent              = %i\n", packetsReSent);
	Con_Printf("packetsReceived            = %i\n", packetsReceived);
	Con_Printf("receivedDuplicateCount     = %i\n",
		   receivedDuplicateCount);
	Con_Printf("shortPacketCount           = %i\n", shortPacketCount);
	Con_Printf("droppedDatagrams           = %i\n", droppedDatagrams);
    } else if (strcmp(Cmd_Argv(1), "*") == 0) {
	for (s = net_activeSockets; s; s = s->next)
	    PrintStats(s);
	for (s = net_freeSockets; s; s = s->next)
	    PrintStats(s);
    } else {
	for (s = net_activeSockets; s; s = s->next)
	    if (strcasecmp(Cmd_Argv(1), s->address) == 0)
		break;
	if (s == NULL)
	    for (s = net_freeSockets; s; s = s->next)
		if (strcasecmp(Cmd_Argv(1), s->address) == 0)
		    break;
	if (s == NULL)
	    return;
	PrintStats(s);
    }
}


struct test_poll_state
{
   qboolean inProgress;
   int pollCount;
   int socket;
   net_landriver_t *driver;
   PollProcedure *procedure;
};


static void
Test_Poll(void *vstate)
{
    netadr_t clientaddr;
    int control;
    int len;
    char *name;
    char *address;
    int colors;
    int frags;
    int connectTime;
    byte playerNumber;
    struct test_poll_state *state = (struct test_poll_state *) vstate;

    while (1) {
	len = state->driver->Read(state->socket, net_message.data,
				  net_message.maxsize, &clientaddr);
	if (len < (int)sizeof(int))
	    break;

	net_message.cursize = len;

	MSG_BeginReading();
	control = MSG_ReadControlHeader();
	if (control == -1)
	    break;
	if ((control & (~NETFLAG_LENGTH_MASK)) != NETFLAG_CTL)
	    break;
	if ((control & NETFLAG_LENGTH_MASK) != len)
	    break;

	if (MSG_ReadByte() != CCREP_PLAYER_INFO) {
	    Sys_Error("Unexpected repsonse to Player Info request");
	    break;
	}

	playerNumber = MSG_ReadByte();
	name = MSG_ReadString();
	colors = MSG_ReadLong();
	frags = MSG_ReadLong();
	connectTime = MSG_ReadLong();
	address = MSG_ReadString();

	Con_Printf("%s (%d)\n  frags:%3i  colors:%u %u  time:%u\n  %s\n",
		   name, (int)playerNumber, frags, colors >> 4, colors & 0x0f,
		   connectTime / 60, address);
    }

    state->pollCount--;
    if (state->pollCount) {
	SchedulePollProcedure(state->procedure, 0.1);
    } else {
	state->driver->CloseSocket(state->socket);
	state->inProgress = false;
    }
}


static void
Test_f(void)
{
    const char *host;
    int i, n;
    int max = MAX_SCOREBOARD;
    netadr_t sendaddr;
    net_landriver_t *driver = NULL;

    static struct test_poll_state state =
    {
       false,
       0,
       0,
       NULL,
       NULL
    };
    static PollProcedure poll_procedure =
    {
       NULL,
       0.0,
       Test_Poll,
       &state
    };

    if (state.inProgress)
	return;

    host = Cmd_Argv(1);

    if (host && hostCacheCount) {
	for (n = 0; n < hostCacheCount; n++)
	    if (strcasecmp(host, hostcache[n].name) == 0) {
		if (hostcache[n].driver != dgrm_driver)
		    continue;
		driver = hostcache[n].ldriver;
		max = hostcache[n].maxusers;
		sendaddr = hostcache[n].addr;
		break;
	    }
	if (driver)
	    goto JustDoIt;
    }

    for (i = 0; i < net_numlandrivers; i++) {
	driver = &net_landrivers[i];
	if (!driver->initialized)
	    continue;

	/* see if we can resolve the host name */
	if (driver->GetAddrFromName(host, &sendaddr) != -1)
	    break;
    }
    if (!driver)
	return;

  JustDoIt:
    state.socket = driver->OpenSocket(0);
    if (state.socket == -1)
	return;

    state.inProgress = true;
    state.pollCount = 20;
    state.driver = driver;
    state.procedure = &poll_procedure;

    for (n = 0; n < max; n++) {
	SZ_Clear(&net_message);
	/* save space for the header, filled in later */
	MSG_WriteLong(&net_message, 0);
	MSG_WriteByte(&net_message, CCREQ_PLAYER_INFO);
	MSG_WriteByte(&net_message, n);
	MSG_WriteControlHeader(&net_message);
	driver->Write(state.socket, net_message.data, net_message.cursize,
		      &sendaddr);
    }
    SZ_Clear(&net_message);
    SchedulePollProcedure(&poll_procedure, 0.1);
}


static void
Test2_Poll(void *vstate)
{
    netadr_t clientaddr;
    int control;
    int len;
    char *name;
    char *value;
    struct test_poll_state *state = (struct test_poll_state *) vstate;

    len = state->driver->Read(state->socket, net_message.data,
			      net_message.maxsize, &clientaddr);
    if (len < (int)sizeof(int))
	goto Reschedule;

    net_message.cursize = len;

    MSG_BeginReading();
    control = MSG_ReadControlHeader();
    if (control == -1)
	goto Error;
    if ((control & (~NETFLAG_LENGTH_MASK)) != NETFLAG_CTL)
	goto Error;
    if ((control & NETFLAG_LENGTH_MASK) != len)
	goto Error;

    if (MSG_ReadByte() != CCREP_RULE_INFO)
	goto Error;

    name = MSG_ReadString();
    if (!name[0])
	goto Done;
    value = MSG_ReadString();

    Con_Printf("%-16.16s  %-16.16s\n", name, value);

    SZ_Clear(&net_message);
    /* save space for the header, filled in later */
    MSG_WriteLong(&net_message, 0);
    MSG_WriteByte(&net_message, CCREQ_RULE_INFO);
    MSG_WriteString(&net_message, name);
    MSG_WriteControlHeader(&net_message);
    state->driver->Write(state->socket, net_message.data, net_message.cursize,
			 &clientaddr);
    SZ_Clear(&net_message);

  Reschedule:
    SchedulePollProcedure(state->procedure, 0.05);
    return;

  Error:
    Con_Printf("Unexpected repsonse to Rule Info request\n");
  Done:
    state->driver->CloseSocket(state->socket);
    state->inProgress = false;
    return;
}

static void
Test2_f(void)
{
   const char *host;
   int i, n;
   netadr_t sendaddr;

   static struct test_poll_state state = {
      false,
      0,
      0,
      NULL,
      NULL
   };
   static PollProcedure poll_procedure = 
   {
      NULL,
      0.0,
      Test2_Poll,
      &state
   };

   if (state.inProgress)
      return;

   host = Cmd_Argv(1);

   if (host && hostCacheCount) {
      for (n = 0; n < hostCacheCount; n++)
         if (strcasecmp(host, hostcache[n].name) == 0) {
            if (hostcache[n].driver != dgrm_driver)
               continue;
            state.driver = hostcache[n].ldriver;
            sendaddr = hostcache[n].addr;
            break;
         }
      if (state.driver)
         goto JustDoIt;
   }

   for (i = 0; i < net_numlandrivers; i++) {
      if (!net_landrivers[i].initialized)
         continue;
      /* see if we can resolve the host name */
      if (net_landrivers[i].GetAddrFromName(host, &sendaddr) != -1) {
         state.driver = &net_landrivers[i];
         break;
      }
   }
   if (!state.driver)
      return;

JustDoIt:
   state.socket = state.driver->OpenSocket(0);
   if (state.socket == -1)
      return;

   state.inProgress = true;
   state.procedure = &poll_procedure;

   SZ_Clear(&net_message);
   /* save space for the header, filled in later */
   MSG_WriteLong(&net_message, 0);
   MSG_WriteByte(&net_message, CCREQ_RULE_INFO);
   MSG_WriteString(&net_message, "");
   MSG_WriteControlHeader(&net_message);
   state.driver->Write(state.socket, net_message.data, net_message.cursize,
         &sendaddr);
   SZ_Clear(&net_message);
   SchedulePollProcedure(&poll_procedure, 0.05);
}


int
Datagram_Init(void)
{
    int i, csock, num_inited;

    dgrm_driver = net_driver;
    Cmd_AddCommand("net_stats", NET_Stats_f);

    if (COM_CheckParm("-nolan"))
	return -1;

    num_inited = 0;
    for (i = 0; i < net_numlandrivers; i++) {
	csock = net_landrivers[i].Init();
	if (csock == -1)
	    continue;
	net_landrivers[i].initialized = true;
	net_landrivers[i].controlSock = csock;
	num_inited++;
    }

    if (num_inited == 0)
	return -1;

    Cmd_AddCommand("ban", NET_Ban_f);
    Cmd_AddCommand("test", Test_f);
    Cmd_AddCommand("test2", Test2_f);

    return 0;
}


void
Datagram_Shutdown(void)
{
    int i;

/**/
/* shutdown the lan drivers */
/**/
    for (i = 0; i < net_numlandrivers; i++) {
	if (net_landrivers[i].initialized) {
	    net_landrivers[i].Shutdown();
	    net_landrivers[i].initialized = false;
	}
    }
}


void
Datagram_Close(qsocket_t *sock)
{
    if (dg_connect.sock == sock)
	dg_connect.sock = NULL;
    sock->landriver->CloseSocket(sock->socket);
}


void
Datagram_Listen(qboolean state)
{
    int i;

    for (i = 0; i < net_numlandrivers; i++)
	if (net_landrivers[i].initialized)
	    net_landrivers[i].Listen(state);
}


static qsocket_t *
_Datagram_CheckNewConnections(net_landriver_t *driver)
{
    netadr_t clientaddr;
    netadr_t newaddr;
    netadr_t testAddr;

    int newsock;
    int acceptsock;
    qsocket_t *sock;
    qsocket_t *s;
    int len;
    int command;
    int control;
    int ret;

    acceptsock = driver->CheckNewConnections();
    if (acceptsock == -1)
	return NULL;

    SZ_Clear(&net_message);

    len = driver->Read(acceptsock, net_message.data, net_message.maxsize,
		       &clientaddr);
    if (len < (int)sizeof(int))
	return NULL;
    net_message.cursize = len;

    MSG_BeginReading();
    control = MSG_ReadControlHeader();
    if (control == -1)
	return NULL;
    if ((control & (~NETFLAG_LENGTH_MASK)) != NETFLAG_CTL)
	return NULL;
    if ((control & NETFLAG_LENGTH_MASK) != len)
	return NULL;

    command = MSG_ReadByte();
    if (command == CCREQ_SERVER_INFO) {
	if (strcmp(MSG_ReadString(), NET_GameName()) != 0)
	    return NULL;

	SZ_Clear(&net_message);
	/* save space for the header, filled in later */
	MSG_WriteLong(&net_message, 0);
	MSG_WriteByte(&net_message, CCREP_SERVER_INFO);
	driver->GetSocketAddr(acceptsock, &newaddr);
	MSG_WriteString(&net_message, NET_AdrToString(&newaddr));
	MSG_WriteString(&net_message, hostname.string);
	MSG_WriteString(&net_message, HL_Active() ? HL_LevelName() : sv.name);
	/* (who has Half-Life's game is in it, with no connection) */
	MSG_WriteByte(&net_message, net_activeconnections + (HL_Active() ? 1 : 0));
	MSG_WriteByte(&net_message, svs.maxclients);
	MSG_WriteByte(&net_message, NET_PROTOCOL_VERSION);
	MSG_WriteControlHeader(&net_message);
	driver->Write(acceptsock, net_message.data, net_message.cursize,
		      &clientaddr);
	SZ_Clear(&net_message);
	return NULL;
    }

    if (command == CCREQ_PLAYER_INFO) {
	int playerNumber;
	int activeNumber;
	int clientNumber;
	client_t *client;

	playerNumber = MSG_ReadByte();
	activeNumber = -1;
	for (clientNumber = 0, client = svs.clients;
	     clientNumber < svs.maxclients; clientNumber++, client++) {
	    if (client->active) {
		activeNumber++;
		if (activeNumber == playerNumber)
		    break;
	    }
	}
	if (clientNumber == svs.maxclients)
	    return NULL;

	SZ_Clear(&net_message);
	/* save space for the header, filled in later */
	MSG_WriteLong(&net_message, 0);
	MSG_WriteByte(&net_message, CCREP_PLAYER_INFO);
	MSG_WriteByte(&net_message, playerNumber);
	MSG_WriteString(&net_message, client->name);
	MSG_WriteLong(&net_message, client->colors);
	MSG_WriteLong(&net_message, (int)client->edict->v.frags);
	MSG_WriteLong(&net_message,
		      (int)(net_time - client->netconnection->connecttime));
	MSG_WriteString(&net_message, client->netconnection->address);
	MSG_WriteControlHeader(&net_message);
	driver->Write(acceptsock, net_message.data, net_message.cursize,
		      &clientaddr);
	SZ_Clear(&net_message);

	return NULL;
    }

    if (command == CCREQ_RULE_INFO) {
	char *prevCvarName;
	cvar_t *var;

	/* find the search start location */
	prevCvarName = MSG_ReadString();
	var = Cvar_NextServerVar(prevCvarName);
	if (!var)
	    return NULL;

	/* send the response */

	SZ_Clear(&net_message);
	/* save space for the header, filled in later */
	MSG_WriteLong(&net_message, 0);
	MSG_WriteByte(&net_message, CCREP_RULE_INFO);
	if (var) {
	    MSG_WriteString(&net_message, var->name);
	    MSG_WriteString(&net_message, var->string);
	}
	MSG_WriteControlHeader(&net_message);
	driver->Write(acceptsock, net_message.data, net_message.cursize,
		      &clientaddr);
	SZ_Clear(&net_message);

	return NULL;
    }

    if (command != CCREQ_CONNECT)
	return NULL;

    if (strcmp(MSG_ReadString(), NET_GameName()) != 0)
	return NULL;

    if (MSG_ReadByte() != NET_PROTOCOL_VERSION) {
	SZ_Clear(&net_message);
	/* save space for the header, filled in later */
	MSG_WriteLong(&net_message, 0);
	MSG_WriteByte(&net_message, CCREP_REJECT);
	MSG_WriteString(&net_message, "Incompatible version.\n");
	MSG_WriteControlHeader(&net_message);
	driver->Write(acceptsock, net_message.data, net_message.cursize,
		      &clientaddr);
	SZ_Clear(&net_message);
	return NULL;
    }

    /* check for a ban */
    testAddr.ip.l = clientaddr.ip.l;
    if ((testAddr.ip.l & banMask.ip.l) == banAddr.ip.l) {
	SZ_Clear(&net_message);
	/* save space for the header, filled in later */
	MSG_WriteLong(&net_message, 0);
	MSG_WriteByte(&net_message, CCREP_REJECT);
	MSG_WriteString(&net_message, "You have been banned.\n");
	MSG_WriteControlHeader(&net_message);
	driver->Write(acceptsock, net_message.data, net_message.cursize,
		      &clientaddr);
	SZ_Clear(&net_message);
	return NULL;
    }

    /* see if this guy is already connected */
    for (s = net_activeSockets; s; s = s->next) {
	if (s->driver != net_driver)
	    continue;
	ret = NET_AddrCompare(&clientaddr, &s->addr);
	if (ret >= 0) {
	    /* is this a duplicate connection reqeust? */
	    if (ret == 0 && net_time - s->connecttime < 2.0) {
		/* yes, so send a duplicate reply */
		SZ_Clear(&net_message);
		/* save space for the header, filled in later */
		MSG_WriteLong(&net_message, 0);
		MSG_WriteByte(&net_message, CCREP_ACCEPT);
		driver->GetSocketAddr(s->socket, &newaddr);
		MSG_WriteLong(&net_message, NET_GetSocketPort(&newaddr));
		MSG_WriteControlHeader(&net_message);
		driver->Write(acceptsock, net_message.data,
			      net_message.cursize, &clientaddr);
		SZ_Clear(&net_message);
		return NULL;
	    }
	    /*
	     * it's somebody coming back in from a crash/disconnect
	     * so close the old qsocket and let their retry get them back in
	     */
	    NET_Close(s);
	    return NULL;
	}
    }

    /* allocate a QSocket */
    sock = NET_NewQSocket();
    if (sock == NULL) {
	/* no room; try to let him know */
	SZ_Clear(&net_message);
	/* save space for the header, filled in later */
	MSG_WriteLong(&net_message, 0);
	MSG_WriteByte(&net_message, CCREP_REJECT);
	MSG_WriteString(&net_message, "Server is full.\n");
	MSG_WriteControlHeader(&net_message);
	driver->Write(acceptsock, net_message.data, net_message.cursize,
		      &clientaddr);
	SZ_Clear(&net_message);
	return NULL;
    }
    /* allocate a network socket */
    newsock = driver->OpenSocket(0);
    if (newsock == -1) {
	NET_FreeQSocket(sock);
	return NULL;
    }

    /* everything is allocated, just fill in the details */
    sock->socket = newsock;
    sock->landriver = driver;
    sock->addr = clientaddr;
    strlcpy(sock->address, NET_AdrToString(&clientaddr), sizeof(sock->address));
    sock->mtu = driver->GetDefaultMTU() - NET_HEADERSIZE;

    /* send him back the info about the server connection he has been allocated */
    SZ_Clear(&net_message);
    /* save space for the header, filled in later */
    MSG_WriteLong(&net_message, 0);
    MSG_WriteByte(&net_message, CCREP_ACCEPT);
    driver->GetSocketAddr(newsock, &newaddr);
    MSG_WriteLong(&net_message, NET_GetSocketPort(&newaddr));
    MSG_WriteControlHeader(&net_message);
    driver->Write(acceptsock, net_message.data, net_message.cursize,
		  &clientaddr);
    SZ_Clear(&net_message);

    return sock;
}

qsocket_t *
Datagram_CheckNewConnections(void)
{
    unsigned i;
    net_landriver_t *driver;
    qsocket_t *ret = NULL;

    for (i = 0; i < net_numlandrivers; i++) {
	driver = &net_landrivers[i];
	if (driver->initialized)
	    if ((ret = _Datagram_CheckNewConnections(driver)) != NULL)
		break;
    }

    return ret;
}


static void
_Datagram_SearchForHosts(qboolean xmit, net_landriver_t *driver)
{
    int ret;
    int i, len, hostnum;
    netadr_t readaddr;
    netadr_t myaddr;
    int control;
    hostcache_t *host;

    driver->GetSocketAddr(driver->controlSock, &myaddr);
    if (xmit) {
	SZ_Clear(&net_message);
	/* save space for the header, filled in later */
	MSG_WriteLong(&net_message, 0);
	MSG_WriteByte(&net_message, CCREQ_SERVER_INFO);
	MSG_WriteString(&net_message, NET_GameName());
	MSG_WriteByte(&net_message, NET_PROTOCOL_VERSION);
	MSG_WriteControlHeader(&net_message);
	driver->Broadcast(driver->controlSock, net_message.data,
			  net_message.cursize);
	SZ_Clear(&net_message);
    }

    while ((ret = driver->Read(driver->controlSock, net_message.data,
			       net_message.maxsize, &readaddr)) > 0) {
	if (ret < (int)sizeof(int))
	    continue;
	net_message.cursize = ret;

	/* don't answer our own query */
	if (NET_AddrCompare(&readaddr, &myaddr) >= 0)
	    continue;

	/* is the cache full? */
	if (hostCacheCount == HOSTCACHESIZE)
	    continue;

	MSG_BeginReading();
	control = MSG_ReadControlHeader();
	if (control == -1)
	    continue;
	if ((control & (~NETFLAG_LENGTH_MASK)) != NETFLAG_CTL)
	    continue;
	if ((control & NETFLAG_LENGTH_MASK) != ret)
	    continue;

	if (MSG_ReadByte() != CCREP_SERVER_INFO)
	    continue;

	driver->GetAddrFromName(MSG_ReadString(), &readaddr);
	/* search the cache for this server */
	for (i = 0, host = hostcache; i < hostCacheCount; i++, host++)
	    if (NET_AddrCompare(&readaddr, &host->addr) == 0)
		break;
	hostnum = i;

	/* is it already there? */
	if (hostnum < hostCacheCount)
	    continue;

	/* add it */
	hostCacheCount++;

	snprintf(host->name, sizeof(host->name), "%s", MSG_ReadString());
	snprintf(host->map, sizeof(host->map), "%s", MSG_ReadString());
	host->users = MSG_ReadByte();
	host->maxusers = MSG_ReadByte();
	if (MSG_ReadByte() != NET_PROTOCOL_VERSION) {
	    strlcpy(host->cname, host->name, sizeof(host->cname));
	    host->cname[14] = 0;
	    strlcpy(host->name, "*", sizeof(host->name));
	    strlcat(host->name, host->cname, sizeof(host->name));
	}
	host->addr = readaddr;
	host->driver = net_driver;
	host->ldriver = driver;
	strlcpy(host->cname, NET_AdrToString(&readaddr), sizeof(host->cname));

	/*
	 * check for a name conflict (FIXME - gross!)
	 */
	for (i = 0; i < hostCacheCount; i++) {
	    if (i == hostnum)
		continue;
	    if (!strcasecmp(host->name, hostcache[i].name)) {
		const int max = sizeof(host->name);
		len = strlen(host->name);
		/*
		 * If there's room to add an extra character and the current
		 * ending character doesn't look like one we might have
		 * just added, add a zero.
		 *
		 * Otherwise, just increment the final character.
		 */
		if (len < max - 1 &&
		    host->name[len - 1] > '0' + HOSTCACHESIZE) {
		    host->name[len] = '0';
		    host->name[len + 1] = 0;
		} else
		    host->name[len - 1]++;
		i = -1; /* reset the loop counter */
	    }
	}
    }
}

void
Datagram_SearchForHosts(qboolean xmit)
{
    int i;
    net_landriver_t *driver;

    for (i = 0; i < net_numlandrivers; i++) {
	if (hostCacheCount == HOSTCACHESIZE)
	    break;
	driver = &net_landrivers[i];
	if (driver->initialized)
	    _Datagram_SearchForHosts(xmit, driver);
    }
}


static qsocket_t *
_Datagram_Connect(const char *host, net_landriver_t *driver)
{
    netadr_t sendaddr;
    qsocket_t *sock;
    int newsock;

    /* see if we can resolve the host name */
    if (driver->GetAddrFromName(host, &sendaddr) == -1)
	return NULL;

    newsock = driver->OpenSocket(0);
    if (newsock == -1)
	return NULL;

    sock = NET_NewQSocket();
    if (sock == NULL) {
	driver->CloseSocket(newsock);
	return NULL;
    }

    sock->socket = newsock;
    sock->landriver = driver;
    sock->mtu = driver->GetDefaultMTU() - NET_HEADERSIZE;

    /* Asked now, answered in the frames to come: see Datagram_ConnectPoll */
    Con_Printf("trying...\n");
    SetNetTime();
    sock->addr = sendaddr;
    sock->lastMessageTime = net_time;
    dg_connect.sock = sock;
    dg_connect.to = sendaddr;
    dg_connect.any = !strcmp(host, "link");
    dg_connect.deadline = net_time + CONNECT_TIMEOUT;
    Datagram_ConnectRequest(sock);
    return sock;
}

qboolean
Datagram_Connecting(void)
{
    return dg_connect.sock != NULL;
}

qsocket_t *
Datagram_Connect(const char *host)
{
    int i;
    qsocket_t *ret = NULL;
    net_landriver_t *driver;

    for (i = 0; i < net_numlandrivers; i++) {
	driver = &net_landrivers[i];
	if (driver->initialized)
	    if ((ret = _Datagram_Connect(host, driver)) != NULL)
		break;
    }
    return ret;
}
/* Is this a connection over the link cable?  Only the frontend's own can be
 * taken back to where they were: nobody rolls back the rest of a network. */
qboolean
Datagram_IsLink(const qsocket_t *sock)
{
    return sock && sock->landriver && sock->landriver->Init == Link_Init;
}

qboolean
Datagram_HostOnLink(const hostcache_t *host)
{
    return host->ldriver && host->ldriver->Init == Link_Init;
}

static void
Datagram_AddrState(state_t *st, netadr_t *addr)
{
    State_Bytes(st, &addr->ip, sizeof(addr->ip));
    State_Bytes(st, &addr->port, sizeof(addr->port));
}

static void
Datagram_SocketState(state_t *st, qsocket_t *sock)
{
    State_Double(st, &sock->connecttime);
    State_Double(st, &sock->lastMessageTime);
    State_Double(st, &sock->lastSendTime);
    State_Word(st, &sock->canSend);
    State_Word(st, &sock->sendNext);
    State_Range(st, &sock->socket, 0, 0xffff);
    State_Range(st, &sock->mtu, 1, NET_MAXMESSAGE);
    State_Word(st, &sock->ackSequence);
    State_Word(st, &sock->sendSequence);
    State_Word(st, &sock->unreliableSendSequence);
    State_Word(st, &sock->receiveSequence);
    State_Word(st, &sock->unreliableReceiveSequence);
    Datagram_AddrState(st, &sock->addr);
    State_String(st, sock->address, sizeof(sock->address));
    State_Range(st, &sock->sendMessageLength, 0, NET_MAXMESSAGE);
    State_Bytes(st, sock->sendMessage, sock->sendMessageLength);
    State_Range(st, &sock->receiveMessageLength, 0, NET_MAXMESSAGE);
    State_Bytes(st, sock->receiveMessage, sock->receiveMessageLength);
    if (st->loading && (st->failed || !Link_SocketOpen(sock->socket))) {
	st->failed   = true;
	sock->socket = -1;
    }
}

/* The connections over the link cable, as many as n, and the one being made
 * (its number among them, -1 for none).  NET_State has them in socks. */
void
Datagram_State(state_t *st, qsocket_t **socks, int n)
{
    net_landriver_t *driver = NULL;
    int i, connecting = -1;

    Link_State(st);
    for (i = 0; i < net_numlandrivers; i++)
	if (net_landrivers[i].initialized
	    && net_landrivers[i].Init == Link_Init)
	    driver = &net_landrivers[i];
    if (!driver && n) {
	st->failed = true;
	return;
    }
    for (i = 0; i < n; i++) {
	Datagram_SocketState(st, socks[i]);
	if (st->loading) {
	    socks[i]->driver    = dgrm_driver;
	    socks[i]->landriver = driver;
	}
	if (dg_connect.sock == socks[i])
	    connecting = i;
    }
    State_Range(st, &connecting, -1, n - 1);
    if (st->loading)
	dg_connect.sock = connecting < 0 ? NULL : socks[connecting];
    if (connecting < 0)
	return;
    Datagram_AddrState(st, &dg_connect.to);
    State_Word(st, &dg_connect.any);
    State_Double(st, &dg_connect.resend);
    State_Double(st, &dg_connect.deadline);
}

/* A game found on the cable, as the list of them has it */
void
Datagram_HostState(state_t *st, hostcache_t *host)
{
    int i, driver = 0;

    State_String(st, host->name, sizeof(host->name));
    State_String(st, host->map, sizeof(host->map));
    State_String(st, host->cname, sizeof(host->cname));
    State_Word(st, &host->users);
    State_Word(st, &host->maxusers);
    Datagram_AddrState(st, &host->addr);
    for (i = 0; i < net_numlandrivers; i++)
	if (host->ldriver == &net_landrivers[i])
	    driver = i + 1;
    State_Range(st, &driver, 0, net_numlandrivers);
    if (!st->loading)
	return;
    host->driver  = driver ? dgrm_driver : &net_drivers[0];
    host->ldriver = driver ? &net_landrivers[driver - 1] : NULL;
}

