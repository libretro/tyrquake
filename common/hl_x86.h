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
/* hl_x86.h -- the processor a Half-Life game library was built for
 *
 * The library is a program for 32 bit Windows.  It is not loaded into the
 * core: its instructions are carried out here, on a block of memory that is
 * all it can see.  So it plays on every machine, and nothing it does wrong
 * reaches the core.
 *
 * An address of the library's ("guest" address, uint32_t) is an offset into
 * that block.  The bytes in it are in the order of an i386: this is only
 * built for machines that have the same.
 */

#ifndef HL_X86_H
#define HL_X86_H

#include <stddef.h>
#include <stdint.h>

#include "qtypes.h"

/* Calls to below this address leave the library: they are the engine's
 * functions, the address being the number of the function times 4. */
#define X86_OUT      0x8000
#define X86_RETURN   0xfffc	/* where a call from here returns to */

typedef union {
    float f[4];
    double d[2];
    uint32_t u[4];
    int32_t i[4];
    uint64_t q[2];
    uint8_t b[16];
    uint16_t w[8];
} x86_xmm_t;

typedef struct {
    uint32_t r[8];		/* eax ecx edx ebx esp ebp esi edi */
    uint32_t eip;
    uint32_t cf, of;		/* 0 or 1 */
    int32_t res;		/* zf, sf: of the last result... */
    uint32_t par;		/* ...pf: of the low byte of this */
    uint32_t df;		/* 0 or 1 */
    double st[8];
    uint32_t fptop;
    uint32_t fpcw, fpsw;
    x86_xmm_t xmm[8];
    uint32_t mxcsr;
    int32_t left;		/* jumps till it counts as stuck */
    uint32_t fault;		/* why it stopped, 0: it did not */
    uint32_t fault_at, fault_eip;
} x86_t;

enum { X86_OK, X86_BAD_ADDRESS, X86_BAD_CODE, X86_STUCK, X86_DIVIDE, X86_BREAK };

extern x86_t x86;
extern uint8_t *x86_mem;	/* the block, */
extern uint32_t x86_size;	/* a few bytes short of its end */

/* Calls a function in the library, arguments as pushed.  The answer is eax;
 * a float's is X86_Float() right after. */
uint32_t X86_Call(uint32_t address, int count, const uint32_t *args);
/* __thiscall is the same with ecx */
float X86_Float(void);
void X86_Reset(uint32_t stack);

/* A call that may take long is made with x86_slice set to how many jumps it
 * may make at once: if those do not do, it is left in the middle, with
 * x86_parked set and all it needs in x86_park and on its stack, and
 * X86_GoOn has it make some more. */
extern int32_t x86_slice;
extern qboolean x86_parked;
extern x86_t x86_park;
void X86_GoOn(int32_t slice);

/* The one who is called for an address below X86_OUT.  Arguments are from
 * esp + 4.  Returns how many bytes of them the function takes with it
 * (__stdcall); the answer goes to x86.r[0], or on the floating point stack
 * by X86_ReturnFloat. */
uint32_t X86_Outside(uint32_t number);
void X86_ReturnFloat(float value);

#endif /* HL_X86_H */
