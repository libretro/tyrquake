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
/* hl_guest.c -- the game library: its memory, its loading, what little it
 * wants of Windows, and the way in and out of it
 *
 * hl_x86.c carries out its instructions.  Everything it hands over is
 * checked here: a pointer is one into its memory, an entity is one of the
 * list.
 */

#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <retro_inline.h>

#include "compat/strl.h"

#include "quakedef.h"
#include "common.h"
#include "console.h"
#define HL_API_FUNCS
#include "hl_local.h"
#include "hl_x86.h"
#include "host.h"

/* Where things are.  Below the first of them is nothing. */
#define G_MEMORY   (96u * 1024 * 1024)
#define G_THREAD   0x10000u	/* what fs: is, see hl_x86.c */
#define G_SCRATCH  0x12000u	/* words and vectors on their way in, */
#define G_SCRATCHSIZE 0x20000u	/* used round and round */
#define G_STACK    0x40000u
#define G_STACKEND 0x1fff00u
#define G_IMAGE    0x200000u

/* A save state has it in pieces of this size */
#define G_CHUNK    512u

/* The numbers of what can be called from there (address / 4) */
#define G_ENGINE  0x100
#define G_MOVE    0x200
#define G_WINDOWS 0x300

/* the structures are as long as the library's */
typedef char g_check1[sizeof(hl_ent1_t) == 136 && sizeof(hl_ent2_t) == 364
	&& sizeof(hl_ent3_t) == 152 ? 1 : -1];
typedef char g_check2[sizeof(hl_physent_t) == 224 ? 1 : -1];
typedef char g_check3[sizeof(hl_pmtrace_t) == 68 ? 1 : -1];
typedef char g_check4[sizeof(hl_usercmd_t) == 52 ? 1 : -1];
typedef char g_check5[sizeof(hl_playermove_t) == 325072 ? 1 : -1];
typedef char g_check6[sizeof(hl_globals_t) == 172 && sizeof(hl_savedata_t) == 1396
	&& sizeof(hl_trace_t) == 56 && sizeof(hl_entry_t) == 24
	&& sizeof(hl_connection_t) == 80 ? 1 : -1];

static uint32_t g_heap, g_heapstart;	/* where it is free from */
static uint32_t g_free[128];		/* freed blocks, by size */
static uint32_t g_scratch;
static uint32_t g_image, g_imagesize;
static uint32_t g_exports, g_numexports;
static uint8_t *g_first;		/* the image as it was before it was run */
static int g_depth;
static hl_pmfuncs_t hl_pmfuncs;

#define EAX x86.r[0]
#define ESP x86.r[4]

static INLINE uint32_t
G32(uint32_t a)
{
    uint32_t v = 0;
    if (a >= 0x10000 && a < x86_size)
	memcpy(&v, x86_mem + a, 4);
    return v;
}

static INLINE void
P32(uint32_t a, uint32_t v)
{
    if (a >= 0x10000 && a < x86_size)
	memcpy(x86_mem + a, &v, 4);
}

static INLINE uint32_t G16(uint32_t a) { return G32(a) & 0xffff; }

/* A pointer of its, as one of ours.  One to nowhere stops it. */
void *
HL_At(hl_ref_t ref, size_t size)
{
    if (!ref)
	return NULL;
    if (ref < 0x10000 || ref >= x86_size || size > x86_size - ref) {
	if (!x86.fault) {
	    x86.fault = X86_BAD_ADDRESS;
	    x86.fault_at = ref;
	    x86.fault_eip = x86.eip;
	}
	x86.left = 0;
	return size <= G_SCRATCHSIZE ? x86_mem + G_SCRATCH : NULL;
    }
    return x86_mem + ref;
}

/* (memory ends in zeros, so every string ends) */
const char *
HL_StringAt(hl_ref_t ref)
{
    return ref >= 0x10000 && ref < x86_size ? (const char *)x86_mem + ref : "";
}

hl_edict_t *
HL_EdictAt(hl_ref_t ref)
{
    const uint32_t from = ref - HL_Ref(hl_edicts);

    return !ref || !hl_layout.stride
	|| from >= (uint32_t)(HL_EDICTS * hl_layout.stride) ? NULL
	: HL_Edict((int)from / hl_layout.stride);
}

/* One of ours, as one of its */
hl_ref_t
HL_Ref(const void *p)
{
    const uint8_t *b = (const uint8_t *)p;

    return b && b >= x86_mem && b < x86_mem + x86_size ? (hl_ref_t)(b - x86_mem) : 0;
}

/* The same for what lies elsewhere: a copy, for the moment */
hl_ref_t
HL_RefCopy(const void *p, size_t size)
{
    hl_ref_t r;

    if (!p)
	return 0;
    r = HL_Ref(p);
    if (r)
	return r;
    if (size > G_SCRATCHSIZE / 4)
	size = G_SCRATCHSIZE / 4;
    if (g_scratch + size + 1 > G_SCRATCH + G_SCRATCHSIZE)
	g_scratch = G_SCRATCH;
    r = g_scratch;
    memcpy(x86_mem + r, p, size);
    x86_mem[r + size] = 0;
    g_scratch += (uint32_t)(size + 16) & ~15u;
    return r;
}

hl_ref_t
HL_RefString(const char *s)
{
    return s ? HL_RefCopy(s, strlen(s) + 1) : 0;
}

/*
================
Its heap

Blocks come in sizes four to a doubling, and one that is given back waits
for the next of its size.  In front of each stands which it is.
================
*/
static uint32_t
G_Class(uint32_t size, uint32_t *whole)
{
    uint32_t n = 0, step = 16, at = 16;

    while (at < size) {
	at += step;
	n++;
	if ((n & 3) == 3 && n > 3)
	    step *= 2;
    }
    *whole = at;
    return n;
}

hl_ref_t
HL_GuestAlloc(uint32_t size)
{
    uint32_t whole, n, at;

    if (size > G_MEMORY / 2)
	return 0;
    n = G_Class(size, &whole);
    at = g_free[n];
    if (at)
	g_free[n] = G32(at);
    else {
	if (whole + 16 > x86_size - g_heap)
	    return 0;
	at = g_heap + 16;
	g_heap += whole + 16;
    }
    P32(at - 16, n);
    P32(at - 12, size);
    P32(at - 8, 0x4b434f4c);
    memset(x86_mem + at, 0, whole);
    return at;
}

static uint32_t
G_Size(hl_ref_t at)
{
    return at >= g_heapstart + 16 && !(at & 15) && G32(at - 8) == 0x4b434f4c
	&& G32(at - 16) < 128 ? G32(at - 12) : 0xffffffffu;
}

void
HL_GuestFree(hl_ref_t at)
{
    uint32_t n;

    if (G_Size(at) == 0xffffffffu)
	return;
    n = G32(at - 16);
    P32(at - 8, 0);
    P32(at, g_free[n]);
    g_free[n] = at;
}

static hl_ref_t
G_Realloc(hl_ref_t at, uint32_t size)
{
    const uint32_t was = at ? G_Size(at) : 0;
    hl_ref_t to;

    if (was == 0xffffffffu)
	return 0;
    to = HL_GuestAlloc(size);
    if (to && at) {
	memcpy(x86_mem + to, x86_mem + at, was < size ? was : size);
	HL_GuestFree(at);
    }
    return to;
}

/*
================
printf, with arguments from there
================
*/
static const char *
HL_FormatAt(const char *f, uint32_t at)
{
    static char text[4][1024];
    static int which;
    char *out = text[which = (which + 1) & 3], *end = out + sizeof(text[0]) - 1;
    char spec[32], one[512];

    for (; *f && out < end; f++) {
	size_t n = 0;
	uint32_t v[2];
	int star[2], stars = 0;
	qboolean isfloat;
	if (*f != '%') {
	    *out++ = *f;
	    continue;
	}
	if (f[1] == '%') {
	    *out++ = *f++;
	    continue;
	}
	spec[n++] = *f++;
	while (*f && strchr("-+ #0123456789.*hlLI", *f) && n < sizeof(spec) - 2) {
	    if (*f == '*' && stars < 2) {
		/* (a number like the rest, once it is known) */
		star[0] = (int)G32(at);
		at += 4;
		stars++;
		star[0] = star[0] < -99 ? -99 : star[0] > 99 ? 99 : star[0];
		if (n < sizeof(spec) - 6)
		    n += (size_t)snprintf(spec + n, sizeof(spec) - n - 1, "%d", star[0]);
	    } else if (!strchr("hlLI", *f))
		spec[n++] = *f;
	    f++;
	}
	if (!*f)
	    break;
	spec[n++] = *f;
	spec[n] = 0;
	v[0] = G32(at);
	isfloat = strchr("eEfgG", *f) != NULL;
	if (isfloat) {
	    double d;
	    v[1] = G32(at + 4);
	    memcpy(&d, v, 8);
	    at += 8;
	    snprintf(one, sizeof(one), spec, d);
	} else {
	    at += 4;
	    if (*f == 's')
		snprintf(one, sizeof(one), spec, v[0] ? HL_StringAt(v[0]) : "(null)");
	    else if (strchr("diouxXc", *f))
		snprintf(one, sizeof(one), spec, (int)v[0]);
	    else
		snprintf(one, sizeof(one), "%08x", (unsigned)v[0]);
	}
	for (n = 0; one[n] && out < end; n++)
	    *out++ = one[n];
    }
    *out = 0;
    return text[which];
}

/*
================
Windows, as far as a program needs it that opens no window and no file

(what the C library asks for when it starts, mostly)
================
*/
typedef struct {
    const char *name;
    short args;			/* how many it takes with it */
    short what;
} g_windows_t;

enum { W_ZERO, W_ONE, W_MINUS, W_HEAPALLOC, W_HEAPFREE, W_HEAPREALLOC, W_HEAPSIZE,
       W_VIRTUALALLOC, W_TLSALLOC, W_TLSGET, W_TLSSET, W_CMDLINE, W_CMDLINEW,
       W_ENV, W_VERSION, W_VERSIONEX, W_STARTUP, W_CPINFO, W_ACP, W_ADDRESSTEXT, W_HOST, W_HOSTNAME, W_STRINGTYPEW,
       W_STRINGTYPEA, W_LCMAPA, W_LCMAPW, W_TOWIDE, W_TOBYTES, W_FILENAME,
       W_FILENAMEW, W_MODULE, W_MODULEEX, W_SAME, W_INC, W_DEC, W_XCHG, W_CMPXCHG,
       W_EXIT, W_TIME, W_WRITE, W_GETERR, W_SETERR, W_ZEROLIST, W_UNWIND, W_PROC,
       W_FILETYPE, W_CREATE, W_CLOSE, W_SEEK, W_PROCESS };

static const g_windows_t g_windows[] = {
    { "HeapAlloc", 3, W_HEAPALLOC }, { "HeapFree", 3, W_HEAPFREE },
    { "HeapReAlloc", 4, W_HEAPREALLOC }, { "HeapSize", 3, W_HEAPSIZE },
    { "HeapCreate", 3, W_ONE }, { "HeapDestroy", 1, W_ONE }, { "GetProcessHeap", 0, W_ONE },
    { "HeapQueryInformation", 5, W_ZERO }, { "HeapSetInformation", 4, W_ONE },
    { "HeapValidate", 3, W_ONE },
    { "VirtualAlloc", 4, W_VIRTUALALLOC }, { "VirtualFree", 3, W_ONE },
    { "VirtualProtect", 4, W_ONE }, { "VirtualQuery", 3, W_ZERO },
    { "TlsAlloc", 0, W_TLSALLOC }, { "TlsFree", 1, W_ONE },
    { "TlsGetValue", 1, W_TLSGET }, { "TlsSetValue", 2, W_TLSSET },
    { "FlsAlloc", 1, W_TLSALLOC }, { "FlsFree", 1, W_ONE },
    { "FlsGetValue", 1, W_TLSGET }, { "FlsSetValue", 2, W_TLSSET },
    { "GetCommandLineA", 0, W_CMDLINE }, { "GetCommandLineW", 0, W_CMDLINEW },
    { "GetEnvironmentStrings", 0, W_ENV }, { "GetEnvironmentStringsA", 0, W_ENV },
    { "GetEnvironmentStringsW", 0, W_ENV },
    { "FreeEnvironmentStringsA", 1, W_ONE }, { "FreeEnvironmentStringsW", 1, W_ONE },
    { "GetEnvironmentVariableA", 3, W_ZERO }, { "SetEnvironmentVariableA", 2, W_ONE },
    { "SetEnvironmentVariableW", 2, W_ONE },
    { "GetVersion", 0, W_VERSION }, { "GetVersionExA", 1, W_VERSIONEX },
    { "GetStartupInfoA", 1, W_STARTUP }, { "GetStartupInfoW", 1, W_STARTUP },
    { "GetCPInfo", 2, W_CPINFO }, { "GetACP", 0, W_ACP }, { "GetOEMCP", 0, W_ACP },
    { "IsValidCodePage", 1, W_ONE }, { "IsValidLocale", 2, W_ONE },
    { "GetLocaleInfoA", 4, W_ZERO }, { "GetLocaleInfoW", 4, W_ZERO },
    { "GetUserDefaultLCID", 0, W_ONE }, { "EnumSystemLocalesA", 2, W_ONE },
    { "EnumSystemLocalesW", 2, W_ONE },
    { "GetStringTypeW", 4, W_STRINGTYPEW }, { "GetStringTypeA", 5, W_STRINGTYPEA },
    { "LCMapStringA", 6, W_LCMAPA }, { "LCMapStringW", 6, W_LCMAPW },
    { "CompareStringA", 6, W_ZERO }, { "CompareStringW", 6, W_ZERO },
    { "MultiByteToWideChar", 6, W_TOWIDE }, { "WideCharToMultiByte", 8, W_TOBYTES },
    { "GetModuleFileNameA", 3, W_FILENAME }, { "GetModuleFileNameW", 3, W_FILENAMEW },
    { "GetModuleHandleA", 1, W_MODULE }, { "GetModuleHandleW", 1, W_MODULE },
    { "GetModuleHandleExA", 3, W_ZERO }, { "GetModuleHandleExW", 3, W_ZERO },
    { "LoadLibraryA", 1, W_ZERO }, { "LoadLibraryW", 1, W_ZERO },
    { "LoadLibraryExA", 3, W_ZERO }, { "LoadLibraryExW", 3, W_ZERO },
    { "FreeLibrary", 1, W_ONE }, { "GetProcAddress", 2, W_PROC },
    { "DisableThreadLibraryCalls", 1, W_ONE },
    { "EncodePointer", 1, W_SAME }, { "DecodePointer", 1, W_SAME },
    { "InterlockedIncrement", 1, W_INC }, { "InterlockedDecrement", 1, W_DEC },
    { "InterlockedExchange", 2, W_XCHG }, { "InterlockedCompareExchange", 3, W_CMPXCHG },
    { "InitializeSListHead", 1, W_ZEROLIST }, { "InterlockedFlushSList", 1, W_ZERO },
    { "InitializeCriticalSection", 1, W_ONE },
    { "InitializeCriticalSectionAndSpinCount", 2, W_ONE },
    { "InitializeCriticalSectionEx", 3, W_ONE },
    { "DeleteCriticalSection", 1, W_ONE }, { "EnterCriticalSection", 1, W_ONE },
    { "LeaveCriticalSection", 1, W_ONE }, { "TryEnterCriticalSection", 1, W_ONE },
    { "AcquireSRWLockExclusive", 1, W_ONE }, { "ReleaseSRWLockExclusive", 1, W_ONE },
    { "WakeAllConditionVariable", 1, W_ONE },
    { "SleepConditionVariableSRW", 4, W_ZERO },
    { "ExitProcess", 1, W_EXIT }, { "TerminateProcess", 2, W_EXIT },
    { "FatalAppExitA", 2, W_EXIT }, { "RaiseException", 4, W_EXIT },
    { "UnhandledExceptionFilter", 1, W_ONE },
    { "SetUnhandledExceptionFilter", 1, W_ZERO }, { "RtlUnwind", 4, W_EXIT },
    { "SetConsoleCtrlHandler", 2, W_ONE },
    { "GetCurrentProcess", 0, W_MINUS }, { "GetCurrentProcessId", 0, W_ONE },
    { "GetCurrentThread", 0, W_ONE }, { "GetCurrentThreadId", 0, W_ONE },
    { "IsDebuggerPresent", 0, W_ZERO }, { "IsProcessorFeaturePresent", 1, W_ZERO },
    { "IsBadWritePtr", 2, W_ZERO }, { "IsBadReadPtr", 2, W_ZERO },
    { "IsBadCodePtr", 1, W_ZERO },
    { "GetLastError", 0, W_GETERR }, { "SetLastError", 1, W_SETERR },
    { "Sleep", 1, W_ZERO }, { "GetTickCount", 0, W_TIME },
    { "GetTickCount64", 0, W_TIME }, { "timeGetTime", 0, W_TIME },
    { "GetSystemTimeAsFileTime", 1, W_ZERO }, { "GetLocalTime", 1, W_ZERO },
    { "GetSystemTime", 1, W_ZERO }, { "GetTimeZoneInformation", 1, W_ZERO },
    { "QueryPerformanceCounter", 1, W_ZERO }, { "QueryPerformanceFrequency", 1, W_ZERO },
    { "SetHandleCount", 1, W_SAME }, { "GetStdHandle", 1, W_ZERO },
    { "GetFileType", 1, W_FILETYPE }, { "SetStdHandle", 2, W_ONE },
    { "CloseHandle", 1, W_CLOSE }, { "WriteFile", 5, W_WRITE }, { "ReadFile", 5, W_ZERO },
    { "SetFilePointer", 4, W_SEEK }, { "SetFilePointerEx", 5, W_ZERO },
    { "FlushFileBuffers", 1, W_ONE }, { "SetEndOfFile", 1, W_ZERO },
    { "CreateFileA", 7, W_CREATE }, { "CreateFileW", 7, W_MINUS },
    { "GetConsoleMode", 2, W_ZERO }, { "GetConsoleCP", 0, W_ZERO },
    { "GetConsoleOutputCP", 0, W_ZERO }, { "WriteConsoleW", 5, W_ZERO },
    { "ReadConsoleW", 5, W_ZERO },
    { "CreateDirectoryA", 2, W_ZERO }, { "GetCurrentDirectoryA", 2, W_ZERO },
    { "DeleteFileA", 1, W_ZERO }, { "GetDriveTypeA", 1, W_ONE },
    { "GetLogicalDriveStringsA", 2, W_ZERO }, { "WriteProfileStringA", 3, W_ZERO },
    { "GetProfileStringA", 5, W_ZERO }, { "CreateProcessA", 10, W_PROCESS },
    { "WaitForSingleObject", 2, W_ZERO }, { "FindFirstFileA", 2, W_MINUS },
    { "FindNextFileA", 2, W_ZERO }, { "FindFirstFileExW", 6, W_MINUS },
    { "FindFirstFileExA", 6, W_MINUS }, { "FindNextFileW", 2, W_ZERO },
    { "FindClose", 1, W_ONE }, { "FileTimeToSystemTime", 2, W_ZERO },
    { "FileTimeToLocalFileTime", 2, W_ZERO },
    { "MessageBeep", 1, W_ONE }, { "MessageBoxA", 4, W_ZERO },
    { "OutputDebugStringA", 1, W_ZERO },
    { "RegOpenKeyExA", 5, W_ONE }, { "RegQueryValueExA", 6, W_ONE },
    { "RegCloseKey", 1, W_ZERO }, { "RegDeleteKeyA", 2, W_ONE },
    /* Opposing Force asks an online service who the players are.  It is no
     * more, and what is said here is that: every call fails, and nobody is
     * vouched for. */
    { "WONInitialize", 0, W_MINUS }, { "WONTerminate", 0, W_MINUS },
    { "WONPump", 0, W_ZERO }, { "WONAuthHasCDKey", 0, W_ZERO },
    { "WONAuthSetWillHash", 0, W_MINUS }, { "WONAuthSetLoginKeyFileA", 0, W_MINUS },
    { "WONAuthSetCDKeyString", 0, W_MINUS }, { "WONAuthCloseHandle", 0, W_MINUS },
    { "WONAuthLoadVerifierKeyFromFileA", 0, W_MINUS },
    { "WONAuthLoginA", 0, W_MINUS }, { "WONAuthRefresh", 0, W_MINUS },
    { "WONAuthHasExpired", 0, W_ONE }, { "WONAuthGetPublicKey", 0, W_ZERO },
    { "WONAuthGetPrivateKey", 0, W_ZERO }, { "WONAuthGetCertificate", 0, W_ZERO },
    { "WONDirQueryServerListA", 0, W_MINUS },
    { "WONIPAddressSetFromString", 0, W_MINUS },
    { "WONPeerAuthServerStateCreate", 0, W_MINUS },
    { "WONPeerAuthServerStateCloseHandle", 0, W_MINUS },
    { "WONPeerAuthServerRecvAuth1Request", 0, W_MINUS },
    { "WONPeerAuthServerRecvChallenge2", 0, W_MINUS },
    { "WSAStartup", 2, W_ZERO }, { "WSACleanup", 0, W_ZERO },
    { "inet_ntoa", 1, W_ADDRESSTEXT }, { "gethostbyname", 1, W_HOST },
    { "gethostname", 2, W_HOSTNAME }
};
#define G_NUMWINDOWS ((int)(sizeof(g_windows) / sizeof(g_windows[0])))

/* What it wants that is not among these: told when it is called for */
#define G_UNKNOWN 64
static char g_unknown[G_UNKNOWN][64];
static int g_numunknown;
static qboolean g_process;	/* another program was to run */
static uint32_t g_tls[64], g_numtls, g_error;

/* what a letter is, for whom it is told: of the first 128 */
static uint32_t
G_CharType(uint32_t c)
{
    uint32_t t = 0;

    if (c >= 'A' && c <= 'Z') t |= 1;
    if (c >= 'a' && c <= 'z') t |= 2;
    if (c >= '0' && c <= '9') t |= 4;
    if (c == ' ' || (c >= 9 && c <= 13)) t |= 8;
    if (c < 32 || c == 127) t |= 0x20;
    if (c == ' ' || c == 9) t |= 0x40;
    if ((c >= '0' && c <= '9') || (c >= 'A' && c <= 'F') || (c >= 'a' && c <= 'f')) t |= 0x80;
    if (t & 3) t |= 0x100;
    if (c > 32 && c < 127 && !(t & 7)) t |= 0x10;
    return t;
}

/* The two files it writes, one at a time: a level's paths, which are kept
 * (HL_KeepPaths), and a report on them, which nobody reads. */
enum { G_REPORT = 0x1000, G_PATHS };
#define G_ISFILE(h) ((h) == G_REPORT || (h) == G_PATHS)
static byte *g_paths;
static uint32_t g_pathsize;
static char g_pathname[MAX_QPATH];

static void
G_DropFile(void)
{
    free(g_paths);
    g_paths = NULL;
    g_pathsize = 0;
    g_pathname[0] = 0;
}

static uint32_t
G_CreateFile(const char *name)
{
    if (!strcasecmp(COM_FileExtension(name), "nrp"))
	return G_REPORT;
    if (strcasecmp(COM_FileExtension(name), "nod"))
	return 0xffffffffu;
    G_DropFile();
    strlcpy(g_pathname, name, sizeof(g_pathname));
    return G_PATHS;
}

static void
G_WriteFile(uint32_t file, const void *data, uint32_t size)
{
    byte *grown;

    if (file != G_PATHS || !data || !g_pathname[0] || !size || size > (16u << 20) - g_pathsize)
	return;
    if (!(grown = (byte *)realloc(g_paths, g_pathsize + size))) {
	G_DropFile();
	return;
    }
    g_paths = grown;
    memcpy(g_paths + g_pathsize, data, size);
    g_pathsize += size;
}

static void
G_CloseFile(uint32_t file)
{
    if (file != G_PATHS)
	return;
    if (g_pathsize)
	HL_KeepPaths(g_pathname, g_paths, (int)g_pathsize);
    G_DropFile();
}

static uint32_t
HL_WindowsCall(uint32_t n)
{
    const uint32_t at = ESP + 4;
#define A(i) G32(at + 4 * (i))
    uint32_t i, count, v = 0;

    if (n >= (uint32_t)G_NUMWINDOWS) {
	n -= (uint32_t)G_NUMWINDOWS;
	Con_Printf("The game library wants %s\n",
		   n < (uint32_t)g_numunknown ? g_unknown[n] : "something");
	x86.fault = X86_BAD_CODE;
	return 0;
    }
    switch (g_windows[n].what) {
    case W_ZERO: break;
    case W_PROCESS: g_process = true; break;
    case W_HOSTNAME:
	if (A(1) >= 10)
	    memcpy(HL_At(A(0), 10), "localhost", 10);
	break;
    case W_HOST:	/* (this one, and no other is known) */
	v = HL_GuestAlloc(44);
	if (!v)
	    break;
	P32(v, v + 32);		/* what it is called: "me" */
	P32(v + 4, v + 28);	/* nothing else */
	P32(v + 8, 2 | (4 << 16));	/* the kind of address, and its length */
	P32(v + 12, v + 16);
	P32(v + 16, v + 24);
	P32(v + 20, 0);
	P32(v + 24, 0x0100007f);	/* 127.0.0.1 */
	P32(v + 28, 0);
	P32(v + 32, 'm' | ('e' << 8));
	break;
    case W_ADDRESSTEXT:
	v = HL_GuestAlloc(16);
	if (v)
	    snprintf((char *)HL_At(v, 16), 16, "%d.%d.%d.%d", (int)(A(0) & 255),
		     (int)(A(0) >> 8 & 255), (int)(A(0) >> 16 & 255), (int)(A(0) >> 24));
	break;
    case W_ONE: v = 1; break;
    case W_MINUS: v = 0xffffffffu; break;
    case W_HEAPALLOC: v = HL_GuestAlloc(A(2)); break;
    case W_HEAPFREE: HL_GuestFree(A(2)); v = 1; break;
    case W_HEAPREALLOC: v = G_Realloc(A(2), A(3)); break;
    case W_HEAPSIZE: v = G_Size(A(2)); break;
    case W_VIRTUALALLOC:
	if (A(0))
	    v = A(0);		/* (kept before, used now) */
	else {
	    v = HL_GuestAlloc(A(1) + 0x10000);
	    if (v)
		v = (v + 0xffff) & ~0xffffu;
	}
	break;
    case W_TLSALLOC: v = g_numtls < 64 ? g_numtls++ : 0xffffffffu; break;
    case W_TLSGET: v = A(0) < 64 ? g_tls[A(0)] : 0; g_error = 0; break;
    case W_TLSSET: if (A(0) < 64) g_tls[A(0)] = A(1), v = 1; break;
    case W_CMDLINE: v = HL_RefString("hl.exe"); break;
    case W_CMDLINEW: v = HL_RefCopy("h\0l\0\0\0", 6); break;
    case W_ENV: v = HL_GuestAlloc(16); break;
    case W_VERSION: v = 4 | (0x565u << 16); break;	/* NT 4 */
    case W_VERSIONEX: P32(A(0) + 4, 4); P32(A(0) + 8, 0); P32(A(0) + 12, 1381);
	P32(A(0) + 16, 2); v = 1; break;
    case W_STARTUP: { byte *p = (byte *)HL_At(A(0), 68); if (p) memset(p, 0, 68); break; }
    case W_CPINFO: { byte *p = (byte *)HL_At(A(1), 20);
	if (p) { memset(p, 0, 20); p[0] = 1; p[4] = '?'; }
	v = 1; break; }
    case W_ACP: v = 1252; break;
    case W_STRINGTYPEW: case W_STRINGTYPEA: {
	const int k = g_windows[n].what == W_STRINGTYPEA;
	const uint32_t from = A(1 + k), to = A(3 + k);
	count = A(2 + k);
	for (i = 0; i < count && i < 0x10000; i++) {
	    const uint32_t c = k ? G32(from + i) & 255 : G16(from + 2 * i);
	    uint16_t t = (uint16_t)(A(k ? 1 : 0) == 1 ? G_CharType(c) : 0);
	    void *p = HL_At(to + 2 * i, 2);
	    if (p) memcpy(p, &t, 2);
	}
	v = 1;
	break;
    }
    case W_LCMAPA: case W_LCMAPW: {
	const uint32_t wide = g_windows[n].what == W_LCMAPW ? 2 : 1;
	const uint32_t how = A(1), from = A(2), to = A(4);
	count = A(3) > 0x10000 ? 1 : A(3);
	v = count;
	if (!A(5) || (how & 0x400))
	    break;
	for (i = 0; i < count && i < A(5); i++) {
	    uint32_t c = G32(from + wide * i) & (wide == 2 ? 0xffff : 255);
	    void *p = HL_At(to + wide * i, 2);
	    if ((how & 0x100) && c >= 'A' && c <= 'Z') c += 32;
	    if ((how & 0x200) && c >= 'a' && c <= 'z') c -= 32;
	    if (p && !x86.fault) memcpy(p, &c, wide);
	}
	break;
    }
    case W_TOWIDE:
	count = A(3) == 0xffffffffu ? (uint32_t)strlen(HL_StringAt(A(2))) + 1 : A(3);
	v = count;
	if (A(5))
	    for (i = 0; i < count && i < A(5); i++) {
		const uint16_t c = (uint16_t)(G32(A(2) + i) & 255);
		void *p = HL_At(A(4) + 2 * i, 2);
		if (p) memcpy(p, &c, 2);
	    }
	break;
    case W_TOBYTES:
	for (count = 0; A(3) == 0xffffffffu ? count < 0x10000 && G16(A(2) + 2 * count) : count < A(3); count++)
	    ;
	if (A(3) == 0xffffffffu)
	    count++;
	v = count;
	if (A(5))
	    for (i = 0; i < count && i < A(5); i++) {
		byte *p = (byte *)HL_At(A(4) + i, 1);
		if (p) *p = (byte)G16(A(2) + 2 * i);
	    }
	break;
    case W_FILENAME: { char *p = (char *)HL_At(A(1), A(2));
	if (p && A(2) > 6) strcpy(p, "hl.exe");
	v = 6; break; }
    case W_FILENAMEW: { char *p = (char *)HL_At(A(1), A(2) * 2);
	if (p && A(2) > 6) memcpy(p, "h\0l\0.\0e\0x\0e\0\0\0", 14);
	v = 6; break; }
    case W_MODULE: v = A(0) ? 0 : g_image; break;
    case W_MODULEEX: break;
    case W_SAME: v = A(0); break;
    case W_INC: v = G32(A(0)) + 1; P32(A(0), v); break;
    case W_DEC: v = G32(A(0)) - 1; P32(A(0), v); break;
    case W_XCHG: v = G32(A(0)); P32(A(0), A(1)); break;
    case W_CMPXCHG: v = G32(A(0)); if (v == A(2)) P32(A(0), A(1)); break;
    case W_EXIT:
	Con_Printf("The game library gave up (%s)\n", g_windows[n].name);
	x86.fault = X86_BREAK;
	break;
    case W_TIME: v = (uint32_t)(hls.time * 1000); break;
    case W_WRITE: G_WriteFile(A(0), HL_At(A(1), A(2)), A(2)); P32(A(3), A(2)); v = 1; break;
    case W_FILETYPE: v = G_ISFILE(A(0)); break;	/* (on a disk) */
    case W_CREATE: v = (A(1) & 0x40000000) ? G_CreateFile(HL_StringAt(A(0))) : 0xffffffffu; break;
    case W_CLOSE: G_CloseFile(A(0)); v = 1; break;
    case W_SEEK: v = G_ISFILE(A(0)) ? 0 : 0xffffffffu; break;
    case W_GETERR: v = g_error; break;
    case W_SETERR: g_error = A(0); break;
    case W_ZEROLIST: P32(A(0), 0); P32(A(0) + 4, 0); break;
    case W_PROC: break;
    }
    EAX = v;
    return (uint32_t)g_windows[n].args * 4;
}

/*
================
What it calls
================
*/
#define I(n) ((int)A(n))
#define F(n) G_Float(A(n))
#define S(n) ((char *)HL_StringAt(A(n)))	/* (empty where there is none) */
#define E(n) HL_EdictAt(A(n))
#define V(n) ((float *)HL_At(A(n), 12))
#define P(n, size) HL_At(A(n), size)
/* The same where nothing at all will not do */
#define NE(n) HL_NeedEdict(A(n))
#define NV(n) ((float *)HL_Need(A(n), 12))
#define NP(n, size) HL_Need(A(n), size)

static void *
HL_Need(hl_ref_t r, size_t size)
{
    return HL_At(r ? r : 1, size);	/* (1 is no address: it stops there) */
}

static hl_edict_t *
HL_NeedEdict(hl_ref_t r)
{
    hl_edict_t *e = HL_EdictAt(r);

    if (!e) {
	HL_At(1, 1);
	e = hl_edicts;
    }
    return e;
}

static INLINE float G_Float(uint32_t v) { float f; memcpy(&f, &v, 4); return f; }
static INLINE uint32_t HL_Bits(float f) { uint32_t v; memcpy(&v, &f, 4); return v; }
static INLINE char *HL_WordAt(hl_ref_t r) { return r ? (char *)HL_StringAt(r) : NULL; }
static const char *HL_Format(int n)
{
    const uint32_t at = ESP + 4 + 4 * (uint32_t)n;
    return HL_FormatAt(HL_StringAt(G32(at)), at + 4);
}

static void
X86_Stop(uint32_t n)
{
    Con_Printf("The game library calls number %u\n", (unsigned)n);
    x86.fault = X86_BAD_CODE;
}

static void
G_CheckFault(void)
{
    if (!g_depth && x86.fault) {
	static const char *const why[] = {
	    "", "an address of nothing", "an instruction not known here",
	    "going round and round", "a division by zero", "giving up"
	};
	Host_Error("Half-Life's game stopped at %05x: %s (%08x)",
		   (unsigned)(x86.fault_eip - g_image), why[x86.fault], (unsigned)x86.fault_at);
    }
}

static uint32_t
X86_Enter(uint32_t address, int count, const uint32_t *args)
{
    uint32_t v;

    if (!g_depth)		/* (what is parked keeps its stack) */
	X86_Reset(x86_parked ? (x86_park.r[4] - 1024) & ~255u : G_STACKEND);
    g_depth++;
    v = X86_Call(address, count, args);
    g_depth--;
    G_CheckFault();
    return v;
}

/*
================
A think that takes long

There is one: where a level comes without its monsters' paths the game makes
them, in a single call that can take minutes.  It is made a slice in each
frame, and nothing else of the level happens till it is through.
================
*/
#define G_FIRSTSLICE 1000000	/* the most a think takes else is 700000 */
#define G_SLICE      400000	/* jumps, a few milliseconds */
#define G_MOSTSLICES 50000
static int g_slices;

qboolean
HL_GuestParked(void)
{
    return x86_parked;
}

qboolean
HL_GuestAskedForCD(void)
{
    return g_process;
}

void
HL_GuestForget(void)
{
    x86_parked = false;
    g_slices = 0;
}

void
HL_GuestGoOn(void)
{
    g_depth++;
    X86_GoOn(G_SLICE);
    g_depth--;
    if (!x86_parked)
	g_slices = 0;
    else if (++g_slices > G_MOSTSLICES) {
	HL_GuestForget();
	x86.fault = X86_STUCK;
	x86.fault_eip = x86.eip;
    }
    G_CheckFault();
}

void
HL_ParkState(state_t *st)
{
    State_Word(st, &x86_parked);
    State_Word(st, &g_slices);
    if (x86_parked)
	State_Words(st, &x86_park, (int)(sizeof(x86_park) / 4));
    if (st->loading && (st->failed || x86_park.r[4] < G_STACK || x86_park.r[4] > G_STACKEND))
	HL_GuestForget();
}

static void
HL_EngineCall(uint32_t n)
{
    const uint32_t at = ESP + 4;

    switch (n) {
    case 0: EAX = (uint32_t)hl_engine.precache_model(S(0)); break;
    case 1: EAX = (uint32_t)hl_engine.precache_sound(S(0)); break;
    case 2: hl_engine.set_model(NE(0), S(1)); break;
    case 3: EAX = (uint32_t)hl_engine.model_index(S(0)); break;
    case 4: EAX = (uint32_t)hl_engine.model_frames(I(0)); break;
    case 5: hl_engine.set_size(NE(0), NV(1), NV(2)); break;
    case 6: hl_engine.change_level(S(0), HL_WordAt(A(1))); break;
    case 7: hl_engine.get_spawn_parms(E(0)); break;
    case 8: hl_engine.save_spawn_parms(E(0)); break;
    case 9: X86_ReturnFloat((float)hl_engine.vec_to_yaw(NV(0))); break;
    case 10: hl_engine.vec_to_angles(NV(0), NV(1)); break;
    case 11: hl_engine.move_to_origin(NE(0), NV(1), F(2), I(3)); break;
    case 12: hl_engine.change_yaw(NE(0)); break;
    case 13: hl_engine.change_pitch(NE(0)); break;
    case 14: EAX = HL_Ref(hl_engine.find_by_string(E(0), S(1), S(2))); break;
    case 15: EAX = (uint32_t)hl_engine.entity_illum(NE(0)); break;
    case 16: EAX = HL_Ref(hl_engine.find_in_sphere(E(0), NV(1), F(2))); break;
    case 17: EAX = HL_Ref(hl_engine.find_client_in_pvs(NE(0))); break;
    case 18: EAX = HL_Ref(hl_engine.entities_in_pvs(NE(0))); break;
    case 19: hl_engine.make_vectors(NV(0)); break;
    case 20: hl_engine.angle_vectors(NV(0), V(1), V(2), V(3)); break;
    case 21: EAX = HL_Ref(hl_engine.create_entity()); break;
    case 22: hl_engine.remove_entity(NE(0)); break;
    case 23: EAX = HL_Ref(hl_engine.create_named_entity(I(0))); break;
    case 24: hl_engine.make_static(NE(0)); break;
    case 25: EAX = (uint32_t)hl_engine.is_on_floor(NE(0)); break;
    case 26: EAX = (uint32_t)hl_engine.drop_to_floor(NE(0)); break;
    case 27: EAX = (uint32_t)hl_engine.walk_move(NE(0), F(1), F(2),
	I(3)); break;
    case 28: hl_engine.set_origin(NE(0), NV(1)); break;
    case 29: hl_engine.emit_sound(E(0), I(1), S(2), F(3), F(4), I(5),
	I(6)); break;
    case 30: hl_engine.emit_ambient(E(0), V(1), S(2), F(3), F(4), I(5),
	I(6)); break;
    case 31: hl_engine.trace_line(NV(0), NV(1), I(2), E(3), (hl_trace_t *)NP(4,
	sizeof(hl_trace_t))); break;
    case 32: hl_engine.trace_toss(NE(0), E(1), (hl_trace_t *)NP(2,
	sizeof(hl_trace_t))); break;
    case 33: EAX = (uint32_t)hl_engine.trace_monster_hull(NE(0), NV(1), NV(2),
	I(3), E(4), (hl_trace_t *)P(5, sizeof(hl_trace_t))); break;
    case 34: hl_engine.trace_hull(NV(0), NV(1), I(2), I(3), E(4),
	(hl_trace_t *)NP(5, sizeof(hl_trace_t))); break;
    case 35: hl_engine.trace_model(NV(0), NV(1), I(2), NE(3), (hl_trace_t *)NP(4,
	sizeof(hl_trace_t))); break;
    case 36: EAX = HL_RefString(hl_engine.trace_texture(E(0), NV(1),
	NV(2))); break;
    case 37: hl_engine.trace_sphere(NV(0), NV(1), I(2), F(3), E(4),
	(hl_trace_t *)NP(5, sizeof(hl_trace_t))); break;
    case 38: hl_engine.aim_vector(E(0), F(1), NV(2)); break;
    case 39: hl_engine.server_command(S(0)); break;
    case 40: hl_engine.server_execute(); break;
    case 41: hl_engine.client_command(E(0), "%s", HL_Format(1)); break;
    case 42: hl_engine.particle_effect(NV(0), NV(1), F(2), F(3)); break;
    case 43: hl_engine.light_style(I(0), S(1)); break;
    case 44: EAX = (uint32_t)hl_engine.decal_index(S(0)); break;
    case 45: EAX = (uint32_t)hl_engine.point_contents(NV(0)); break;
    case 46: hl_engine.message_begin(I(0), I(1), V(2), E(3)); break;
    case 47: hl_engine.message_end(); break;
    case 48: hl_engine.write_byte(I(0)); break;
    case 49: hl_engine.write_char(I(0)); break;
    case 50: hl_engine.write_short(I(0)); break;
    case 51: hl_engine.write_long(I(0)); break;
    case 52: hl_engine.write_angle(F(0)); break;
    case 53: hl_engine.write_coord(F(0)); break;
    case 54: hl_engine.write_string(S(0)); break;
    case 55: hl_engine.write_entity(I(0)); break;
    case 56: hl_engine.cvar_register((hl_cvar_t *)P(0,
	sizeof(hl_cvar_t))); break;
    case 57: X86_ReturnFloat((float)hl_engine.cvar_get_float(S(0))); break;
    case 58: EAX = HL_RefString(hl_engine.cvar_get_string(S(0))); break;
    case 59: hl_engine.cvar_set_float(S(0), F(1)); break;
    case 60: hl_engine.cvar_set_string(S(0), S(1)); break;
    case 61: hl_engine.alert_message(I(0), "%s", HL_Format(1)); break;
    case 62: hl_engine.engine_fprintf(A(0), "%s", HL_Format(1)); break;
    case 63: EAX = HL_Ref(hl_engine.alloc_private(NE(0), I(1))); break;
    case 64: EAX = HL_Ref(hl_engine.private_data(E(0))); break;
    case 65: hl_engine.free_private(NE(0)); break;
    case 66: EAX = HL_RefString(hl_engine.string_from_index(I(0))); break;
    case 67: EAX = (uint32_t)hl_engine.alloc_string(S(0)); break;
    case 68: EAX = HL_Ref(hl_engine.vars_of_ent(E(0))); break;
    case 69: EAX = HL_Ref(hl_engine.ent_of_offset(I(0))); break;
    case 70: EAX = (uint32_t)hl_engine.offset_of_ent(E(0)); break;
    case 71: EAX = (uint32_t)hl_engine.index_of_edict(E(0)); break;
    case 72: EAX = HL_Ref(hl_engine.ent_of_index(I(0))); break;
    case 73: EAX = HL_Ref(hl_engine.ent_by_vars(P(0, 4))); break;
    case 74: EAX = HL_Ref(hl_engine.model_ptr(E(0))); break;
    case 75: EAX = (uint32_t)hl_engine.reg_user_msg(S(0), I(1)); break;
    case 76: hl_engine.animation_automove(E(0), F(1)); break;
    case 77: hl_engine.bone_position(NE(0), I(1), V(2), V(3)); break;
    case 78: EAX = (uint32_t)hl_engine.function_from_name(S(0)); break;
    case 79: EAX = HL_RefString(hl_engine.name_for_function(A(0))); break;
    case 80: hl_engine.client_printf(E(0), I(1), S(2)); break;
    case 81: hl_engine.server_print(S(0)); break;
    case 82: EAX = HL_RefString(hl_engine.cmd_args()); break;
    case 83: EAX = HL_RefString(hl_engine.cmd_argv(I(0))); break;
    case 84: EAX = (uint32_t)hl_engine.cmd_argc(); break;
    case 85: hl_engine.attachment(NE(0), I(1), V(2), V(3)); break;
    case 86: hl_engine.crc_init((unsigned *)P(0, sizeof(unsigned))); break;
    case 87: hl_engine.crc_buffer((unsigned *)P(0, sizeof(unsigned)),
	(void *)P(1, 4), I(2)); break;
    case 88: hl_engine.crc_byte((unsigned *)P(0, sizeof(unsigned)),
	(unsigned char)A(1)); break;
    case 89: EAX = (uint32_t)hl_engine.crc_final(A(0)); break;
    case 90: EAX = (uint32_t)hl_engine.random_long(I(0), I(1)); break;
    case 91: X86_ReturnFloat((float)hl_engine.random_float(F(0), F(1))); break;
    case 92: hl_engine.set_view(E(0), E(1)); break;
    case 93: X86_ReturnFloat((float)hl_engine.game_time()); break;
    case 94: hl_engine.crosshair_angle(E(0), F(1), F(2)); break;
    case 95: EAX = HL_Ref(hl_engine.load_file(S(0), (int *)P(1,
	sizeof(int)))); break;
    case 96: hl_engine.free_file((void *)P(0, 4)); break;
    case 97: hl_engine.end_section(S(0)); break;
    case 98: EAX = (uint32_t)hl_engine.compare_file_time(S(0), S(1),
	(int *)P(2, sizeof(int))); break;
    case 99: hl_engine.game_dir((char *)NP(0, 64)); break;
    case 100: hl_engine.cvar_register_engine((hl_cvar_t *)P(0,
	sizeof(hl_cvar_t))); break;
    case 101: hl_engine.fade_client_volume(E(0), I(1), I(2), I(3),
	I(4)); break;
    case 102: hl_engine.client_maxspeed(NE(0), F(1)); break;
    case 103: EAX = HL_Ref(hl_engine.create_fake_client(S(0))); break;
    case 104: hl_engine.run_player_move(E(0), V(1), F(2), F(3), F(4),
	(unsigned short)A(5), (byte)A(6), (byte)A(7)); break;
    case 105: EAX = (uint32_t)hl_engine.number_of_entities(); break;
    case 106: EAX = HL_RefString(hl_engine.info_buffer(E(0))); break;
    case 107: EAX = HL_RefString(hl_engine.info_value(S(0), S(1))); break;
    case 108: hl_engine.set_key_value((char *)NP(0, 256), S(1), S(2)); break;
    case 109: hl_engine.set_client_key_value(I(0), (char *)NP(1, 256), S(2), S(3)); break;
    case 110: EAX = (uint32_t)hl_engine.is_map_valid(S(0)); break;
    case 111: hl_engine.static_decal(V(0), I(1), I(2), I(3)); break;
    case 112: EAX = (uint32_t)hl_engine.precache_generic(S(0)); break;
    case 113: EAX = (uint32_t)hl_engine.player_userid(E(0)); break;
    case 114: hl_engine.build_sound_msg(E(0), I(1), S(2), F(3), F(4), I(5),
	I(6), I(7), I(8), V(9), E(10)); break;
    case 115: EAX = (uint32_t)hl_engine.is_dedicated(); break;
    case 116: EAX = HL_Ref(hl_engine.cvar_pointer(S(0))); break;
    case 117: EAX = (uint32_t)hl_engine.player_wonid(E(0)); break;
    case 118: hl_engine.info_remove((char *)NP(0, 256), S(1)); break;
    case 119: EAX = HL_RefString(hl_engine.physics_key(E(0), S(1))); break;
    case 120: hl_engine.set_physics_key(E(0), S(1), S(2)); break;
    case 121: EAX = HL_RefString(hl_engine.physics_info(E(0))); break;
    case 122: EAX = (uint32_t)hl_engine.precache_event(I(0), S(1)); break;
    case 123: hl_engine.playback_event(I(0), E(1), (unsigned short)A(2), F(3),
	V(4), V(5), F(6), F(7), I(8), I(9), I(10), I(11)); break;
    case 124: EAX = HL_Ref(hl_engine.set_fat_pvs(V(0))); break;
    case 125: EAX = HL_Ref(hl_engine.set_fat_pas(V(0))); break;
    case 126: EAX = (uint32_t)hl_engine.check_visibility(NE(0), (byte *)P(1,
	4)); break;
    case 127: hl_engine.delta_set((void *)P(0, 4), S(1)); break;
    case 128: hl_engine.delta_unset((void *)P(0, 4), S(1)); break;
    case 129: hl_engine.delta_encoder(S(0), A(1)); break;
    case 130: EAX = (uint32_t)hl_engine.current_player(); break;
    case 131: EAX = (uint32_t)hl_engine.can_skip_player(E(0)); break;
    case 132: EAX = (uint32_t)hl_engine.delta_find((void *)P(0, 4),
	S(1)); break;
    case 133: hl_engine.delta_set_index((void *)P(0, 4), I(1)); break;
    case 134: hl_engine.delta_unset_index((void *)P(0, 4), I(1)); break;
    case 135: hl_engine.group_mask(I(0), I(1)); break;
    case 136: EAX = (uint32_t)hl_engine.instanced_baseline(I(0), (void *)P(1,
	4)); break;
    case 137: hl_engine.cvar_direct_set((hl_cvar_t *)P(0, sizeof(hl_cvar_t)),
	S(1)); break;
    case 138: hl_engine.force_unmodified(I(0), V(1), V(2), S(3)); break;
    case 139: hl_engine.player_stats(E(0), (int *)P(1, sizeof(int)),
	(int *)P(2, sizeof(int))); break;
    case 140: hl_engine.add_server_command(S(0), A(1)); break;
    case 141: EAX = (uint32_t)hl_engine.voice_get(I(0), I(1)); break;
    case 142: EAX = (uint32_t)hl_engine.voice_set(I(0), I(1), I(2)); break;
    case 143: EAX = HL_RefString(hl_engine.player_authid(E(0))); break;
    case 144: EAX = HL_Ref(hl_engine.sequence_get(S(0), S(1))); break;
    case 145: EAX = HL_Ref(hl_engine.sequence_sentence(S(0), I(1), (int *)P(2,
	sizeof(int)))); break;
    case 146: EAX = (uint32_t)hl_engine.file_size(S(0)); break;
    case 147: EAX = (uint32_t)hl_engine.wave_length(S(0)); break;
    case 148: EAX = (uint32_t)hl_engine.is_career(); break;
    case 149: EAX = (uint32_t)hl_engine.localized_length(S(0)); break;
    case 150: hl_engine.tutor_shown(I(0)); break;
    case 151: EAX = (uint32_t)hl_engine.tutor_times(I(0)); break;
    case 152: hl_engine.tutor_process((int *)P(0, sizeof(int)), I(1)); break;
    case 153: hl_engine.tutor_construct((int *)P(0, sizeof(int)), I(1)); break;
    case 154: hl_engine.tutor_reset(); break;
    case 155: hl_engine.query_cvar(E(0), S(1)); break;
    case 156: hl_engine.query_cvar2(E(0), S(1), I(2)); break;
    case 157: EAX = (uint32_t)hl_engine.check_parm(S(0), (hl_ref_t *)P(1,
	sizeof(hl_ref_t))); break;
    case 158: EAX = HL_Ref(hl_engine.ent_of_index_all(I(0))); break;
    default: X86_Stop(n); break;
    }
}

static void
HL_MoveCall(uint32_t n)
{
    const uint32_t at = ESP + 4;

    switch (n) {
    case 0: EAX = HL_RefString(hl_pmfuncs.info_value(S(0), S(1))); break;
    case 1: hl_pmfuncs.particle(NV(0), I(1), F(2), I(3), I(4)); break;
    case 2: EAX = (uint32_t)hl_pmfuncs.test_position(NV(0),
	(hl_pmtrace_t *)P(1, sizeof(hl_pmtrace_t))); break;
    case 3: hl_pmfuncs.con_nprintf(I(0), "%s", HL_Format(1)); break;
    case 4: hl_pmfuncs.con_dprintf("%s", HL_Format(0)); break;
    case 5: hl_pmfuncs.con_printf("%s", HL_Format(0)); break;
    case 6: X86_ReturnFloat((float)hl_pmfuncs.float_time()); break;
    case 7: hl_pmfuncs.stuck_touch(I(0), (hl_pmtrace_t *)NP(1,
	sizeof(hl_pmtrace_t))); break;
    case 8: EAX = (uint32_t)hl_pmfuncs.point_contents(NV(0), (int *)P(1,
	sizeof(int))); break;
    case 9: EAX = (uint32_t)hl_pmfuncs.true_point_contents(NV(0)); break;
    case 10: EAX = (uint32_t)hl_pmfuncs.hull_point_contents(HL_HullOf(A(0)),
	I(1), NV(2)); break;
    case 11: *(hl_pmtrace_t *)NP(0,
	sizeof(hl_pmtrace_t)) = hl_pmfuncs.player_trace(NV(1), NV(2), I(3),
	I(4)); EAX = A(0); break;
    case 12: EAX = HL_RefCopy(hl_pmfuncs.trace_line(NV(0), NV(1), I(2), I(3),
	I(4)), sizeof(hl_pmtrace_t)); break;
    case 13: EAX = (uint32_t)hl_pmfuncs.random_long(I(0), I(1)); break;
    case 14: X86_ReturnFloat((float)hl_pmfuncs.random_float(F(0),
	F(1))); break;
    case 15: EAX = (uint32_t)hl_pmfuncs.model_type(I(0)); break;
    case 16: hl_pmfuncs.model_bounds(I(0), NV(1), NV(2)); break;
    case 17: EAX = HL_Ref(hl_pmfuncs.hull_for_bsp((hl_physent_t *)NP(0,
	sizeof(hl_physent_t)), NV(1))); break;
    case 18: X86_ReturnFloat((float)hl_pmfuncs.trace_model((hl_physent_t
	*)NP(0, sizeof(hl_physent_t)), NV(1), NV(2), (int *)P(3, sizeof(int)))); break;
    case 19: EAX = (uint32_t)hl_pmfuncs.file_size(S(0)); break;
    case 20: EAX = HL_Ref(hl_pmfuncs.load_file(S(0), I(1), (int *)P(2,
	sizeof(int)))); break;
    case 21: hl_pmfuncs.free_file((void *)P(0, 4)); break;
    case 22: EAX = HL_RefString(hl_pmfuncs.mem_fgets((byte *)NP(0,
	(size_t)qmax(I(1), 0)), I(1), (int *)NP(2, sizeof(int)),
	(char *)NP(3, (size_t)qmax(I(4), 0)), I(4))); break;
    case 23: hl_pmfuncs.play_sound(I(0), S(1), F(2), F(3), I(4), I(5)); break;
    case 24: EAX = HL_RefString(hl_pmfuncs.trace_texture(I(0), NV(1),
	NV(2))); break;
    case 25: hl_pmfuncs.playback_event(I(0), I(1), (unsigned short)A(2), F(3),
	V(4), V(5), F(6), F(7), I(8), I(9), I(10), I(11)); break;
    case 26: *(hl_pmtrace_t *)NP(0,
	sizeof(hl_pmtrace_t)) = hl_pmfuncs.player_trace_ex(NV(1), NV(2), I(3),
	A(4)); EAX = A(0); break;
    case 27: EAX = (uint32_t)hl_pmfuncs.test_position_ex(NV(0),
	(hl_pmtrace_t *)P(1, sizeof(hl_pmtrace_t)), A(2)); break;
    case 28: EAX = HL_RefCopy(hl_pmfuncs.trace_line_ex(NV(0), NV(1), I(2), I(3),
	A(4)), sizeof(hl_pmtrace_t)); break;
    case 29: EAX = HL_Ref(hl_pmfuncs.trace_surface(I(0), NV(1), NV(2))); break;
    default: X86_Stop(n); break;
    }
}

/* The other way round: what the engine calls in the library */
static uint32_t game_at[50], new_at[5];

static void
Game_init(void)
{
    X86_Enter(game_at[0], 0, NULL);
}

static int
Game_spawn(hl_edict_t *e)
{
    uint32_t a[1];

    a[0] = HL_Ref(e);
    return (int)X86_Enter(game_at[1], 1, a);
}

static void
Game_think(hl_edict_t *e)
{
    uint32_t a[1];

    a[0] = HL_Ref(e);
    if (!g_depth && !x86_parked)
	x86_slice = G_FIRSTSLICE;
    X86_Enter(game_at[2], 1, a);
    if (!g_depth)
	x86_slice = 0;
}

static void
Game_use(hl_edict_t *used, hl_edict_t *other)
{
    uint32_t a[2];

    a[0] = HL_Ref(used);
    a[1] = HL_Ref(other);
    X86_Enter(game_at[3], 2, a);
}

static void
Game_touch(hl_edict_t *touched, hl_edict_t *other)
{
    uint32_t a[2];

    a[0] = HL_Ref(touched);
    a[1] = HL_Ref(other);
    X86_Enter(game_at[4], 2, a);
}

static void
Game_blocked(hl_edict_t *blocked, hl_edict_t *other)
{
    uint32_t a[2];

    a[0] = HL_Ref(blocked);
    a[1] = HL_Ref(other);
    X86_Enter(game_at[5], 2, a);
}

static void
Game_key_value(hl_edict_t *e, hl_keyvalue_t *kv)
{
    uint32_t a[2];

    a[0] = HL_Ref(e);
    a[1] = HL_Ref(kv);
    X86_Enter(game_at[6], 2, a);
}

static void
Game_save(hl_edict_t *e, hl_savedata_t *sd)
{
    uint32_t a[2];

    a[0] = HL_Ref(e);
    a[1] = HL_Ref(sd);
    X86_Enter(game_at[7], 2, a);
}

static int
Game_restore(hl_edict_t *e, hl_savedata_t *sd, int global)
{
    uint32_t a[3];

    a[0] = HL_Ref(e);
    a[1] = HL_Ref(sd);
    a[2] = (uint32_t)global;
    return (int)X86_Enter(game_at[8], 3, a);
}

static void
Game_set_abs_box(hl_edict_t *e)
{
    uint32_t a[1];

    a[0] = HL_Ref(e);
    X86_Enter(game_at[9], 1, a);
}

static void
Game_save_global(hl_savedata_t *sd)
{
    uint32_t a[1];

    a[0] = HL_Ref(sd);
    X86_Enter(game_at[12], 1, a);
}

static void
Game_restore_global(hl_savedata_t *sd)
{
    uint32_t a[1];

    a[0] = HL_Ref(sd);
    X86_Enter(game_at[13], 1, a);
}

static void
Game_reset_global(void)
{
    X86_Enter(game_at[14], 0, NULL);
}

static qboolean
Game_client_connect(hl_edict_t *e, const char *name, const char *address, char *reason)
{
    uint32_t a[4];

    a[0] = HL_Ref(e);
    a[1] = HL_RefString(name);
    a[2] = HL_RefString(address);
    a[3] = HL_RefCopy(reason, 128);
    return (qboolean)X86_Enter(game_at[15], 4, a);
}

static void
Game_client_disconnect(hl_edict_t *e)
{
    uint32_t a[1];

    a[0] = HL_Ref(e);
    X86_Enter(game_at[16], 1, a);
}

static void
Game_client_kill(hl_edict_t *e)
{
    uint32_t a[1];

    a[0] = HL_Ref(e);
    X86_Enter(game_at[17], 1, a);
}

static void
Game_client_put_in_server(hl_edict_t *e)
{
    uint32_t a[1];

    a[0] = HL_Ref(e);
    X86_Enter(game_at[18], 1, a);
}

static void
Game_client_command(hl_edict_t *e)
{
    uint32_t a[1];

    a[0] = HL_Ref(e);
    X86_Enter(game_at[19], 1, a);
}

static void
Game_client_info_changed(hl_edict_t *e, char *info)
{
    uint32_t a[2];

    a[0] = HL_Ref(e);
    a[1] = HL_RefString(info);
    X86_Enter(game_at[20], 2, a);
}

static void
Game_activate(hl_edict_t *edicts, int count, int maxclients)
{
    uint32_t a[3];

    a[0] = HL_Ref(edicts);
    a[1] = (uint32_t)count;
    a[2] = (uint32_t)maxclients;
    X86_Enter(game_at[21], 3, a);
}

static void
Game_deactivate(void)
{
    X86_Enter(game_at[22], 0, NULL);
}

static void
Game_player_prethink(hl_edict_t *e)
{
    uint32_t a[1];

    a[0] = HL_Ref(e);
    X86_Enter(game_at[23], 1, a);
}

static void
Game_player_postthink(hl_edict_t *e)
{
    uint32_t a[1];

    a[0] = HL_Ref(e);
    X86_Enter(game_at[24], 1, a);
}

static void
Game_start_frame(void)
{
    X86_Enter(game_at[25], 0, NULL);
}

static void
Game_parms_new_level(void)
{
    X86_Enter(game_at[26], 0, NULL);
}

static void
Game_parms_change_level(void)
{
    X86_Enter(game_at[27], 0, NULL);
}

static void
Game_pm_move(hl_playermove_t *pm, qboolean server)
{
    uint32_t a[2];

    a[0] = HL_Ref(pm);
    a[1] = (uint32_t)server;
    X86_Enter(game_at[34], 2, a);
}

static void
Game_pm_init(hl_playermove_t *pm)
{
    uint32_t a[1];

    a[0] = HL_Ref(pm);
    X86_Enter(game_at[35], 1, a);
}

static void
Game_register_encoders(void)
{
    X86_Enter(game_at[41], 0, NULL);
}

static void
Game_cmd_start(const hl_edict_t *e, const hl_usercmd_t *cmd, unsigned seed)
{
    uint32_t a[3];

    a[0] = HL_Ref(e);
    a[1] = HL_RefCopy(cmd, sizeof(*cmd));
    a[2] = (uint32_t)seed;
    X86_Enter(game_at[43], 3, a);
}

static void
Game_cmd_end(const hl_edict_t *e)
{
    uint32_t a[1];

    a[0] = HL_Ref(e);
    X86_Enter(game_at[44], 1, a);
}

static int
Game_hull_bounds(int hull, float *mins, float *maxs)
{
    uint32_t a[3];

    a[0] = (uint32_t)hull;
    a[1] = HL_Ref(mins);
    a[2] = HL_Ref(maxs);
    return (int)X86_Enter(game_at[46], 3, a);
}

static void
New_free_private(hl_edict_t *e)
{
    uint32_t a[1];

    a[0] = HL_Ref(e);
    X86_Enter(new_at[0], 1, a);
}

static void
New_shutdown(void)
{
    X86_Enter(new_at[1], 0, NULL);
}

static int
New_should_collide(hl_edict_t *touched, hl_edict_t *other)
{
    uint32_t a[2];

    a[0] = HL_Ref(touched);
    a[1] = HL_Ref(other);
    return (int)X86_Enter(new_at[2], 2, a);
}

static void
HL_FillGame(void)
{
    memset(&hl_game, 0, sizeof(hl_game));
    memset(&hl_game_new, 0, sizeof(hl_game_new));
    if (game_at[0]) hl_game.init = Game_init;
    if (game_at[1]) hl_game.spawn = Game_spawn;
    if (game_at[2]) hl_game.think = Game_think;
    if (game_at[3]) hl_game.use = Game_use;
    if (game_at[4]) hl_game.touch = Game_touch;
    if (game_at[5]) hl_game.blocked = Game_blocked;
    if (game_at[6]) hl_game.key_value = Game_key_value;
    if (game_at[7]) hl_game.save = Game_save;
    if (game_at[8]) hl_game.restore = Game_restore;
    if (game_at[9]) hl_game.set_abs_box = Game_set_abs_box;
    if (game_at[12]) hl_game.save_global = Game_save_global;
    if (game_at[13]) hl_game.restore_global = Game_restore_global;
    if (game_at[14]) hl_game.reset_global = Game_reset_global;
    if (game_at[15]) hl_game.client_connect = Game_client_connect;
    if (game_at[16]) hl_game.client_disconnect = Game_client_disconnect;
    if (game_at[17]) hl_game.client_kill = Game_client_kill;
    if (game_at[18]) hl_game.client_put_in_server = Game_client_put_in_server;
    if (game_at[19]) hl_game.client_command = Game_client_command;
    if (game_at[20]) hl_game.client_info_changed = Game_client_info_changed;
    if (game_at[21]) hl_game.activate = Game_activate;
    if (game_at[22]) hl_game.deactivate = Game_deactivate;
    if (game_at[23]) hl_game.player_prethink = Game_player_prethink;
    if (game_at[24]) hl_game.player_postthink = Game_player_postthink;
    if (game_at[25]) hl_game.start_frame = Game_start_frame;
    if (game_at[26]) hl_game.parms_new_level = Game_parms_new_level;
    if (game_at[27]) hl_game.parms_change_level = Game_parms_change_level;
    if (game_at[34]) hl_game.pm_move = Game_pm_move;
    if (game_at[35]) hl_game.pm_init = Game_pm_init;
    if (game_at[41]) hl_game.register_encoders = Game_register_encoders;
    if (game_at[43]) hl_game.cmd_start = Game_cmd_start;
    if (game_at[44]) hl_game.cmd_end = Game_cmd_end;
    if (game_at[46]) hl_game.hull_bounds = Game_hull_bounds;
    if (new_at[0]) hl_game_new.free_private = New_free_private;
    if (new_at[1]) hl_game_new.shutdown = New_shutdown;
    if (new_at[2]) hl_game_new.should_collide = New_should_collide;
}

uint32_t
X86_Outside(uint32_t n)
{
    if (n >= G_WINDOWS)
	return HL_WindowsCall(n - G_WINDOWS);
    if (n >= G_MOVE)
	HL_MoveCall(n - G_MOVE);
    else if (n >= G_ENGINE)
	HL_EngineCall(n - G_ENGINE);
    else
	X86_Stop(n);
    return 0;
}

qboolean
HL_GuestBusy(void)
{
    return g_depth > 0 || x86.fault != 0;
}

int
HL_GuestIgnores(hl_ref_t function, const hl_physent_t *pe)
{
    uint32_t a = HL_Ref(pe);
    return (int)X86_Enter(function, 1, &a);
}

/* The world's entities are made by functions named as they are. */
void
HL_GuestSpawn(hl_ref_t function, hl_edict_t *e)
{
    uint32_t a = HL_Ref(&EV1(e)->classname);
    X86_Enter(function, 1, &a);
}

/*
================
The file

A program for 32 bit Windows: put where it would be, told where that is.
================
*/
static uint32_t
G_Outside(const char *name)
{
    int i;

    for (i = 0; i < G_NUMWINDOWS; i++)
	if (!strcmp(g_windows[i].name, name))
	    return (uint32_t)(G_WINDOWS + i) * 4;
    if (g_numunknown == G_UNKNOWN)
	return (uint32_t)(G_WINDOWS + G_NUMWINDOWS + G_UNKNOWN) * 4;
    strlcpy(g_unknown[g_numunknown], name, sizeof(g_unknown[0]));
    return (uint32_t)(G_WINDOWS + G_NUMWINDOWS + g_numunknown++) * 4;
}

/* WinSock's functions are asked for by number; and no other library's are */
static const char *
G_Numbered(uint32_t number)
{
    switch (number) {
    case 11: return "inet_ntoa";
    case 52: return "gethostbyname";
    case 57: return "gethostname";
    case 115: return "WSAStartup";
    case 116: return "WSACleanup";
    }
    return "a function without a name";
}

hl_ref_t
HL_Symbol(const char *name)
{
    const uint32_t names = g_image + G32(g_exports + 32);
    const uint32_t ords = g_image + G32(g_exports + 36);
    const uint32_t funcs = g_image + G32(g_exports + 28);
    int low = 0, high = (int)g_numexports - 1;

    while (low <= high) {
	const int mid = (low + high) / 2;
	const int c = strcmp(name, HL_StringAt(g_image + G32(names + 4 * (uint32_t)mid)));
	if (!c)
	    return g_image + G32(funcs + 4 * G16(ords + 2 * (uint32_t)mid));
	if (c < 0)
	    high = mid - 1;
	else
	    low = mid + 1;
    }
    return 0;
}

/* The other way: a saved game has the names of functions in it. */
const char *
HL_SymbolName(hl_ref_t function)
{
    const uint32_t names = g_image + G32(g_exports + 32);
    const uint32_t ords = g_image + G32(g_exports + 36);
    const uint32_t funcs = g_image + G32(g_exports + 28);
    uint32_t i;

    /* (through a jump, the way from one part of the library to another
     * can be) */
    for (;;) {
	for (i = 0; i < g_numexports; i++)
	    if (g_image + G32(funcs + 4 * G16(ords + 2 * i)) == function)
		return HL_StringAt(g_image + G32(names + 4 * i));
	if ((G32(function) & 255) != 0xe9)
	    return NULL;
	function += 5 + G32(function + 1);
    }
}

static qboolean
G_Load(const byte *file, uint32_t size)
{
    uint32_t pe, i, n, sect, at, end, base, delta, tls;
#define L32(o) ((o) + 4 <= size ? (uint32_t)LittleLong(*(const int *)(const void *)(file + (o))) : 0)
#define L16(o) ((o) + 2 <= size ? (uint32_t)(file[o] | (file[(o) + 1] << 8)) : 0)

    if (size < 512 || file[0] != 'M' || file[1] != 'Z')
	return false;
    pe = L32(60);
    if ((pe & 3) || pe > size - 256 || L32(pe) != 0x4550 || L16(pe + 4) != 0x14c
	|| L16(pe + 24) != 0x10b)
	return false;
    n = L16(pe + 6);
    sect = pe + 24 + L16(pe + 20);
    base = L32(pe + 52);
    g_image = G_IMAGE;
    g_imagesize = L32(pe + 80);
    if (g_imagesize > G_MEMORY / 4)
	return false;
    at = L32(pe + 84);
    memcpy(x86_mem + g_image, file, at < size && at < g_imagesize ? at : 512);
    for (i = 0; i < n; i++, sect += 40) {
	const uint32_t to = L32(sect + 12), from = L32(sect + 20);
	uint32_t bytes = L32(sect + 16);
	if (L32(sect + 8) && bytes > L32(sect + 8))
	    bytes = L32(sect + 8);
	if (!bytes || !from)
	    continue;
	if (to > g_imagesize || bytes > g_imagesize - to || from > size || bytes > size - from)
	    return false;
	memcpy(x86_mem + g_image + to, file + from, bytes);
    }

    /* its own addresses */
    delta = g_image - base;
    at = L32(pe + 160);
    end = at + L32(pe + 164);
    if (!at)
	return false;
    while (at + 8 <= end) {
	const uint32_t page = G32(g_image + at), bytes = G32(g_image + at + 4);
	if (bytes < 8 || bytes > end - at)
	    break;
	for (i = 8; i + 2 <= bytes; i += 2) {
	    const uint32_t r = G16(g_image + at + i);
	    if (r >> 12 == 3) {
		const uint32_t where = g_image + page + (r & 0xfff);
		P32(where, G32(where) + delta);
	    }
	}
	at += bytes;
    }

    /* what it wants */
    at = L32(pe + 128);
    for (i = 0; at && i < 64 && G32(g_image + at + 12); i++, at += 20) {
	uint32_t from = G32(g_image + at), to = g_image + G32(g_image + at + 16);
	from = g_image + (from ? from : G32(g_image + at + 16));
	for (n = 0; n < 1024 && G32(from); n++, from += 4, to += 4) {
	    const uint32_t what = G32(from);
	    P32(to, G_Outside(what >> 31 ? G_Numbered(what & 0xffff)
			      : HL_StringAt(g_image + what + 2)));
	}
    }

    g_exports = g_image + L32(pe + 120);
    g_numexports = G32(g_exports + 24);
    if (!L32(pe + 120) || g_numexports > 65536)
	return false;

    g_first = (uint8_t *)malloc(g_imagesize + G_CHUNK);
    if (!g_first)
	return false;
    memcpy(g_first, x86_mem + g_image, g_imagesize + G_CHUNK);

    /* the thread's own variables: there is one thread */
    tls = L32(pe + 192);
    g_heap = g_heapstart = (g_image + g_imagesize + 0xffff) & ~0xffffu;
    P32(G_THREAD, 0xffffffffu);
    P32(G_THREAD + 4, G_STACKEND);
    P32(G_THREAD + 8, G_STACK);
    P32(G_THREAD + 0x18, G_THREAD);
    if (tls) {
	const uint32_t first = G32(g_image + tls), bytes = G32(g_image + tls + 4) - first;
	const uint32_t block = HL_GuestAlloc(bytes + 64);
	const void *from = HL_At(first, bytes);
	if (!block || !from)
	    return false;
	memcpy(x86_mem + block, from, bytes);
	P32(G_THREAD + 0x100, block);
	P32(G_THREAD + 0x2c, G_THREAD + 0x100);
	P32(G32(g_image + tls + 8), 0);
    }
    {
	const uint32_t entry = L32(pe + 40);
	uint32_t a[3];
	a[0] = g_image;
	a[1] = 1;
	a[2] = 0;
	if (entry && !X86_Enter(g_image + entry, 3, a))
	    return false;
    }
    return true;
#undef L32
#undef L16
}

/* Makes the memory and loads the library into it. */
qboolean
HL_OpenGuest(const byte *file, int size)
{
    HL_CloseGuest();
    x86_mem = (uint8_t *)calloc(1, G_MEMORY);
    if (!x86_mem)
	return false;
    x86_size = G_MEMORY - 256;
    g_scratch = G_SCRATCH;
    memset(g_free, 0, sizeof(g_free));
    memset(g_tls, 0, sizeof(g_tls));
    g_numtls = 1;
    g_error = 0;
    g_numunknown = 0;
    g_process    = false;
    g_depth = 0;
    if (!G_Load(file, (uint32_t)size)) {
	HL_CloseGuest();
	return false;
    }
    return true;
}

void
HL_CloseGuest(void)
{
    free(x86_mem);
    free(g_first);
    x86_mem = NULL;
    g_first = NULL;
    x86_size = 0;
    g_depth = 0;
    x86_slice = 0;
    HL_GuestForget();
    G_DropFile();
    memset(&x86, 0, sizeof(x86));
}

/* What the library was made for: its table of functions is only given to one
 * who asks for the right one.  (Asked before it has met the engine: it just
 * copies the table.) */
qboolean
HL_GuestLayout(void)
{
    static const hl_layout_t known[2] = {
	{ 140, 804, 120, 288, 652, 48 }, { 138, 712, 212, 348, 0, 24 }
    };
    const hl_ref_t api = HL_Symbol("GetEntityAPI");
    const hl_ref_t t = HL_GuestAlloc(1024);
    uint32_t a[2];
    int i;

    if (HL_Symbol("GetEntityAPI2")) {
	hl_layout = known[0];
	return true;
    }
    for (i = 0; i < 2 && api && t; i++) {
	a[0] = t;
	a[1] = (uint32_t)known[i].version;
	if (X86_Enter(api, 2, a)) {
	    hl_layout = known[i];
	    HL_GuestFree(t);
	    return true;
	}
    }
    Con_Printf("The game library is for an interface not known here\n");
    return false;
}

/* Tells the library where the engine is, and has it tell where it is. */
qboolean
HL_MeetGuest(void)
{
    static const byte needed[] = { 0, 1, 2, 3, 4, 5, 6, 7, 8, 12, 13, 15, 17,
				   18, 19, 21, 23, 24, 25, 27 };
    const hl_ref_t give = HL_Symbol("GiveFnptrsToDll");
    const hl_ref_t api = HL_Symbol("GetEntityAPI");
    const hl_ref_t api2 = HL_Symbol("GetEntityAPI2");
    const hl_ref_t getnew = HL_Symbol("GetNewDLLFunctions");
    const uint32_t table = HL_GuestAlloc(1024), version = HL_GuestAlloc(16);
    uint32_t a[2], i;
    qboolean ok = false;

    if (!give || (!api && !api2) || !table || !version)
	return false;
    for (i = 0; i < sizeof(hl_engine_t) / sizeof(void (*)(void)); i++)
	P32(table + 4 * i, (G_ENGINE + i) * 4);
    a[0] = table;
    a[1] = HL_Ref(&hl_globals);
    X86_Enter(give, 2, a);

    for (i = 0; i < 2 && !ok; i++) {
	const hl_ref_t f = i ? api : api2;
	uint32_t j, t = HL_GuestAlloc(1024);
	P32(version, (uint32_t)hl_layout.version);
	a[0] = t;
	a[1] = i ? (uint32_t)hl_layout.version : version;
	ok = f && X86_Enter(f, 2, a);
	for (j = 0; ok && j < sizeof(game_at) / 4; j++)
	    game_at[j] = G32(t + 4 * j);
	/* (138 is not told of a level's end, and leaves the player's
	 * movement and all from there on to the engine) */
	if (ok && hl_layout.version == 138) {
	    memset(game_at + 33, 0, sizeof(game_at) - 33 * 4);
	    for (j = 32; j > 22; j--)
		game_at[j] = game_at[j - 1];
	    game_at[22] = 0;
	}
	HL_GuestFree(t);
    }
    if (!ok)
	return false;
    /* What is called without asking has to be there. */
    for (i = 0; i < sizeof(needed); i++)
	if (!game_at[needed[i]])
	    return false;
    memset(new_at, 0, sizeof(new_at));
    if (getnew) {
	const uint32_t t = HL_GuestAlloc(256);
	P32(version, 1);
	a[0] = t;
	a[1] = version;
	if (X86_Enter(getnew, 2, a))
	    for (i = 0; i < sizeof(new_at) / 4; i++)
		new_at[i] = G32(t + 4 * i);
	HL_GuestFree(t);
    }
    HL_GuestFree(version);
    HL_FillGame();
    return true;
}

/* The player's movement is given a table of its own. */
void
HL_GivePmFuncs(hl_playermove_t *pm, const hl_pmfuncs_t *f)
{
    uint32_t i;

    hl_pmfuncs = *f;
    for (i = 0; i < HL_PMFUNCS; i++)
	pm->funcs[i] = (G_MOVE + i) * 4;
    pm->runfuncs = true;
    for (i = 0; i < HL_PMFUNCS2; i++)
	pm->morefuncs[i] = (G_MOVE + HL_PMFUNCS + i) * 4;
}

/*
===============================================================================

SAVE STATES

Of the block only what is neither zero nor as the library's file has it is
written, a chunk at a time, with a bit for each that says so.  What lies in
a "held" range is left out: copies of the level's models, which are made
again from those, and what has been given back, which nobody may read.
===============================================================================
*/
#define G_CHUNKS (G_MEMORY / G_CHUNK)
static uint32_t g_written[G_CHUNKS / 32], g_held[G_CHUNKS / 32];

static void
G_Hold(uint32_t from, uint32_t bytes)
{
    uint32_t c = (from + G_CHUNK - 1) / G_CHUNK;
    const uint32_t end = (from + bytes) / G_CHUNK;

    for (; c < end && c < G_CHUNKS; c++)
	g_held[c / 32] |= 1u << (c & 31);
}

/* What a chunk is when nothing has been written to it */
static const uint8_t *
G_Untouched(uint32_t chunk)
{
    static const uint8_t zeros[G_CHUNK];
    const uint32_t at = chunk * G_CHUNK;

    return at >= g_image && at < g_image + g_imagesize ? g_first + (at - g_image) : zeros;
}

/* models: where the copies are and how long, 0 for none */
void
HL_GuestState(state_t *st, const hl_ref_t *models, const uint32_t *sizes, int count)
{
    uint32_t classes[128];
    uint32_t c, at, n, was = g_heap;
    int i;

    State_Words(st, &g_heap, 1);
    State_Words(st, &g_scratch, 1);
    State_Words(st, g_free, 128);
    State_Words(st, g_tls, 64);
    State_Words(st, &g_numtls, 1);
    State_Words(st, &g_error, 1);
    if (g_heap < g_heapstart || g_heap > x86_size)
	st->failed = true;
    if (st->failed) {
	g_heap = was;
	return;
    }

    memset(g_held, 0, sizeof(g_held));
    for (i = 0; i < count; i++)
	if (models[i])
	    G_Hold(models[i], sizes[i]);
    if (!st->loading) {
	/* what has been given back and is large (saved games were in it) */
	for (at = 16, n = 0, i = 0, c = 16; n < 128; n++) {
	    classes[n] = at;
	    at += c;
	    if (((n + 1) & 3) == 3 && n + 1 > 3)
		c *= 2;
	    if (at > G_MEMORY)
		at = G_MEMORY;
	}
	for (at = g_heapstart + 16; at < g_heap; at += classes[n] + 16) {
	    n = G32(at - 16);
	    if (n > 127)
		break;
	    if (!G32(at - 8) && classes[n] > 4 * G_CHUNK)
		G_Hold(at + 4, classes[n] - 4);
	}
	memset(g_written, 0, sizeof(g_written));
	for (c = G_THREAD / G_CHUNK; c * G_CHUNK < g_heap; c++)
	    if (!(g_held[c / 32] >> (c & 31) & 1)
		&& memcmp(x86_mem + c * G_CHUNK, G_Untouched(c), G_CHUNK))
		g_written[c / 32] |= 1u << (c & 31);
    }
    State_Words(st, g_written, G_CHUNKS / 32);
    if (st->loading && st->failed)
	return;
    for (c = G_THREAD / G_CHUNK; c < G_CHUNKS - 1 && !st->failed; c++) {
	uint8_t *p = x86_mem + c * G_CHUNK;
	if (g_written[c / 32] >> (c & 31) & 1)
	    State_Words(st, p, G_CHUNK / 4);
	else if (st->loading && c * G_CHUNK < g_heap
		 && !(g_held[c / 32] >> (c & 31) & 1)
		 && memcmp(p, G_Untouched(c), G_CHUNK))
	    memcpy(p, G_Untouched(c), G_CHUNK);
    }
    g_depth = 0;
}

int
HL_GuestSum(void)
{
    uint32_t i, a = 1;

    for (i = 0; g_first && i < g_imagesize; i += 4) {
	uint32_t v;
	memcpy(&v, g_first + i, 4);
	a = a * 33 + v;
    }
    return (int)a;
}
