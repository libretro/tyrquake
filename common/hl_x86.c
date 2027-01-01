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
/* hl_x86.c -- carries out i386 instructions, as compilers write them
 *
 * User mode, flat memory, no segments but for fs, which is where Windows
 * has a few words for the thread.  The x87 registers are doubles, which is
 * what Windows has them round to.
 */

#include <math.h>
#include <string.h>

#include <retro_inline.h>

#include "hl_x86.h"

x86_t x86;
uint8_t *x86_mem;
uint32_t x86_size;

#define X86_FS 0x10000		/* where fs:0 is */

#define EAX x86.r[0]
#define ECX x86.r[1]
#define EDX x86.r[2]
#define ESP x86.r[4]
#define EBP x86.r[5]
#define ESI x86.r[6]
#define EDI x86.r[7]

static uint32_t
X86_Fault(uint32_t why, uint32_t at)
{
    if (!x86.fault) {
	x86.fault = why;
	x86.fault_at = at;
	x86.fault_eip = x86.eip;
    }
    x86.left = 0;		/* the next jump is the last */
    return X86_RETURN + 4;	/* (somewhere that does no harm) */
}

/* The first page is nobody's: what is read or written through a null
 * pointer is caught. */
static INLINE uint8_t *
At(uint32_t a)
{
    if (a - 0x10000u >= x86_size - 0x10000u)
	a = X86_Fault(X86_BAD_ADDRESS, a);
    return x86_mem + a;
}

static INLINE uint32_t R32(uint32_t a) { uint32_t v; memcpy(&v, At(a), 4); return v; }
static INLINE uint32_t R16(uint32_t a) { uint16_t v; memcpy(&v, At(a), 2); return v; }
static INLINE uint32_t R8(uint32_t a) { return *At(a); }
static INLINE void W32(uint32_t a, uint32_t v) { memcpy(At(a), &v, 4); }
static INLINE void W16(uint32_t a, uint32_t v) { uint16_t w = (uint16_t)v; memcpy(At(a), &w, 2); }
static INLINE void W8(uint32_t a, uint32_t v) { *At(a) = (uint8_t)v; }

static INLINE float RF(uint32_t a) { float v; memcpy(&v, At(a), 4); return v; }
static INLINE double RD(uint32_t a) { double v; memcpy(&v, At(a), 8); return v; }
static INLINE void WF(uint32_t a, float v) { memcpy(At(a), &v, 4); }
static INLINE void WD(uint32_t a, double v) { memcpy(At(a), &v, 8); }

static INLINE void Push(uint32_t v) { ESP -= 4; W32(ESP, v); }
static INLINE uint32_t Pop(void) { uint32_t v = R32(ESP); ESP += 4; return v; }

/* 8 bit registers: al cl dl bl ah ch dh bh */
static INLINE uint32_t G8(int n) { return n < 4 ? x86.r[n] & 255 : (x86.r[n - 4] >> 8) & 255; }
static INLINE void
S8(int n, uint32_t v)
{
    if (n < 4)
	x86.r[n] = (x86.r[n] & ~255u) | (v & 255);
    else
	x86.r[n - 4] = (x86.r[n - 4] & ~0xff00u) | ((v & 255) << 8);
}
static INLINE void S16(int n, uint32_t v) { x86.r[n] = (x86.r[n] & 0xffff0000u) | (v & 0xffff); }

/*
================
Flags
================
*/
#define SEXT(v, bits) ((int32_t)((uint32_t)(v) << (32 - (bits))) >> (32 - (bits)))
#define SETRES(v, bits) (x86.res = SEXT(v, bits), x86.par = (uint32_t)(v))
#define LOGIC(v, bits) (x86.cf = x86.of = 0, SETRES(v, bits))

static uint32_t
Parity(void)
{
    uint32_t v = x86.par & 255;
    v ^= v >> 4;
    return !((0x6996 >> (v & 15)) & 1);
}

static uint32_t
Flags(void)
{
    return 0x202 | x86.cf | (Parity() << 2) | ((x86.res == 0) << 6)
	| ((x86.res < 0) << 7) | (x86.df << 10) | (x86.of << 11);
}

static void
SetFlags(uint32_t f)
{
    x86.cf = f & 1;
    x86.of = (f >> 11) & 1;
    x86.df = (f >> 10) & 1;
    x86.res = f & 0x40 ? 0 : (f & 0x80 ? -1 : 1);
    x86.par = f & 4 ? 0 : 1;
}

/* zf, pf and cf as the floating point compares leave them */
static void
FloatFlags(double a, double b)
{
    x86.of = 0;
    if (a != a || b != b)
	x86.cf = 1, x86.res = 0, x86.par = 0;
    else
	x86.cf = a < b, x86.res = a != b, x86.par = 1;
}

static INLINE int
Cond(uint32_t cc)
{
    int yes;

    switch (cc >> 1) {
    case 0: yes = (int)x86.of; break;
    case 1: yes = (int)x86.cf; break;
    case 2: yes = x86.res == 0; break;
    case 3: yes = x86.cf || x86.res == 0; break;
    case 4: yes = x86.res < 0; break;
    case 5: yes = (int)Parity(); break;
    case 6: yes = (uint32_t)(x86.res < 0) != x86.of; break;
    default: yes = x86.res == 0 || (uint32_t)(x86.res < 0) != x86.of; break;
    }
    return yes ^ (int)(cc & 1);
}

/* add or adc sbb and sub xor cmp */
static INLINE uint32_t
Alu32(int op, uint32_t a, uint32_t b)
{
    uint32_t r;

    switch (op) {
    case 0: r = a + b; x86.cf = r < a; x86.of = ((a ^ r) & (b ^ r)) >> 31; break;
    case 1: r = a | b; x86.cf = x86.of = 0; break;
    case 2: {
	const uint64_t s = (uint64_t)a + b + x86.cf;
	r = (uint32_t)s; x86.cf = (uint32_t)(s >> 32);
	x86.of = ((a ^ r) & (b ^ r)) >> 31; break;
    }
    case 3: {
	const uint64_t s = (uint64_t)a - b - x86.cf;
	r = (uint32_t)s; x86.cf = (uint32_t)(s >> 32) & 1;
	x86.of = ((a ^ b) & (a ^ r)) >> 31; break;
    }
    case 4: r = a & b; x86.cf = x86.of = 0; break;
    case 6: r = a ^ b; x86.cf = x86.of = 0; break;
    default: r = a - b; x86.cf = a < b; x86.of = ((a ^ b) & (a ^ r)) >> 31; break;
    }
    x86.res = (int32_t)r;
    x86.par = r;
    return r;
}

static uint32_t
AluSmall(int op, uint32_t a, uint32_t b, int bits)
{
    const uint32_t mask = (1u << bits) - 1;
    uint32_t r, wide;

    switch (op) {
    case 0: case 2:
	wide = a + b + (op == 2 ? x86.cf : 0);
	r = wide & mask; x86.cf = wide >> bits;
	x86.of = (((a ^ r) & (b ^ r)) >> (bits - 1)) & 1; break;
    case 1: r = a | b; x86.cf = x86.of = 0; break;
    case 4: r = a & b; x86.cf = x86.of = 0; break;
    case 6: r = a ^ b; x86.cf = x86.of = 0; break;
    default:
	wide = a - b - (op == 3 ? x86.cf : 0);
	r = wide & mask; x86.cf = (wide >> bits) & 1;
	x86.of = (((a ^ b) & (a ^ r)) >> (bits - 1)) & 1; break;
    }
    SETRES(r, bits);
    return r;
}

/* rol ror rcl rcr shl shr sal sar */
static uint32_t
Shift(int op, uint32_t a, uint32_t n, int bits)
{
    const uint32_t mask = bits == 32 ? 0xffffffffu : (1u << bits) - 1;
    const uint32_t high = 1u << (bits - 1);
    uint32_t r = a, i;

    n &= 31;
    if (!n)
	return a;
    switch (op) {
    case 0:
	n &= (uint32_t)bits - 1;
	if (n)
	    r = ((a << n) | (a >> ((uint32_t)bits - n))) & mask;
	x86.cf = r & 1;
	x86.of = ((r & high) != 0) ^ x86.cf;
	return r;
    case 1:
	n &= (uint32_t)bits - 1;
	if (n)
	    r = ((a >> n) | (a << ((uint32_t)bits - n))) & mask;
	x86.cf = (r & high) != 0;
	x86.of = ((r & high) != 0) ^ ((r & (high >> 1)) != 0);
	return r;
    case 2:
	for (i = 0; i < n; i++) {
	    const uint32_t out = (r & high) != 0;
	    r = ((r << 1) | x86.cf) & mask;
	    x86.cf = out;
	}
	x86.of = ((r & high) != 0) ^ x86.cf;
	return r;
    case 3:
	for (i = 0; i < n; i++) {
	    const uint32_t out = r & 1;
	    r = (r >> 1) | (x86.cf ? high : 0);
	    x86.cf = out;
	}
	x86.of = ((r & high) != 0) ^ ((r & (high >> 1)) != 0);
	return r;
    case 5:
	x86.cf = n <= (uint32_t)bits ? (a >> (n - 1)) & 1 : 0;
	r = n < (uint32_t)bits ? a >> n : 0;
	x86.of = (a & high) != 0;
	break;
    case 7: {
	const int32_t s = SEXT(a, bits);
	x86.cf = (uint32_t)(s >> (n - 1)) & 1;
	r = (uint32_t)(s >> n) & mask;
	x86.of = 0;
	break;
    }
    default:
	x86.cf = n <= (uint32_t)bits ? (a >> ((uint32_t)bits - n)) & 1 : 0;
	r = n < (uint32_t)bits ? (a << n) & mask : 0;
	x86.of = ((r & high) != 0) ^ x86.cf;
	break;
    }
    SETRES(r, bits);
    return r;
}

/*
================
Where an operand is
================
*/
static uint32_t cur;		/* what is read next (eip) */
static uint32_t segment;

/* See X86_GoOn */
int32_t x86_slice;
qboolean x86_parked;
x86_t x86_park;
static int x86_level;		/* calls that are in one another */

/* The program's own bytes.  Where an instruction begins is looked at, and
 * none is as long as what there is behind the end of the block. */
static INLINE uint32_t C32(const uint8_t *in) { uint32_t v; memcpy(&v, in, 4); return v; }
static INLINE uint32_t C16(const uint8_t *in) { uint16_t v; memcpy(&v, in, 2); return v; }

static INLINE uint32_t F8(void) { return x86_mem[cur++]; }
static INLINE uint32_t F16(void) { const uint32_t v = C16(x86_mem + cur); cur += 2; return v; }
static INLINE uint32_t F32(void) { const uint32_t v = C32(x86_mem + cur); cur += 4; return v; }
static INLINE uint32_t FS8(void) { return (uint32_t)(int32_t)(int8_t)x86_mem[cur++]; }

/* The address that @modrm and what is read at @at say, and in the upper half
 * where it goes on from there */
static uint64_t
Where(uint32_t modrm, uint32_t at)
{
    const uint8_t *const mem = x86_mem;
    const uint32_t mod = modrm >> 6;
    uint32_t base = modrm & 7, a;

    if (base == 4) {
	const uint32_t sib = mem[at++];
	base = sib & 7;
	if (base == 5 && mod == 0) {
	    a = C32(mem + at);
	    at += 4;
	} else
	    a = x86.r[base];
	if ((sib & 0x38) != 0x20)
	    a += x86.r[(sib >> 3) & 7] << (sib >> 6);
    } else if (base == 5 && mod == 0) {
	a = C32(mem + at);
	at += 4;
    } else
	a = x86.r[base];
    if (mod == 1)
	a += (uint32_t)(int32_t)(int8_t)mem[at++];
    else if (mod == 2) {
	a += C32(mem + at);
	at += 4;
    }
    return (uint64_t)at << 32 | a;
}

static uint32_t
Address(uint32_t modrm)
{
    const uint64_t where = Where(modrm, cur);

    cur = (uint32_t)(where >> 32);
    return (uint32_t)where + segment;
}

/*
================
Floating point
================
*/
#define ST(n) x86.st[(x86.fptop + (uint32_t)(n)) & 7]

static INLINE void FPush(double v) { x86.fptop = (x86.fptop - 1) & 7; x86.st[x86.fptop] = v; }
static INLINE void FPop(void) { x86.fptop = (x86.fptop + 1) & 7; }

static double
FRound(double v)
{
    double f;

    switch ((x86.fpcw >> 10) & 3) {
    case 0:
	f = floor(v);
	if (v - f > 0.5 || (v - f == 0.5 && fmod(f, 2) != 0))
	    f += 1;
	return f;
    case 1: return floor(v);
    case 2: return ceil(v);
    default: return v < 0 ? ceil(v) : floor(v);
    }
}

static uint32_t
FToInt(double v)
{
    if (!(v >= -2147483648.0 && v < 2147483648.0))
	return 0x80000000u;
    return (uint32_t)(int32_t)v;
}

static uint64_t
FToInt64(double v)
{
    if (!(v >= -9223372036854775808.0 && v < 9223372036854775808.0))
	return (uint64_t)1 << 63;
    return (uint64_t)(int64_t)v;
}

static void
FCompare(double a, double b)
{
    x86.fpsw &= ~0x4500u;
    if (a != a || b != b)
	x86.fpsw |= 0x4500;
    else if (a < b)
	x86.fpsw |= 0x0100;
    else if (a == b)
	x86.fpsw |= 0x4000;
}

static INLINE double
FArith(int op, double a, double b)
{
    switch (op) {
    case 0: return a + b;
    case 1: return a * b;
    case 4: return a - b;
    case 5: return b - a;
    case 6: return a / b;
    default: return b / a;
    }
}

/* 80 bits, as a program keeps them for a while */
static void
FStore80(uint32_t a, double v)
{
    uint64_t bits, m;
    uint32_t e, sign;

    memcpy(&bits, &v, 8);
    sign = (uint32_t)(bits >> 63) << 15;
    e = (uint32_t)(bits >> 52) & 0x7ff;
    m = (bits << 11) & (((uint64_t)1 << 63) - 1);
    if (e == 0x7ff)
	e = 0x7fff, m |= (uint64_t)1 << 63;
    else if (e)
	e += 16383 - 1023, m |= (uint64_t)1 << 63;
    else
	m = 0;
    memcpy(At(a), &m, 8);
    W16(a + 8, e | sign);
}

static double
FLoad80(uint32_t a)
{
    uint64_t m, bits;
    const uint32_t se = R16(a + 8);
    int e = (int)(se & 0x7fff);
    double v;

    memcpy(&m, At(a), 8);
    if (!m)
	bits = 0;
    else if (e == 0x7fff)
	bits = ((uint64_t)0x7ff << 52) | ((m << 1) >> 12);
    else {
	e += 1023 - 16383;
	if (e >= 0x7ff)
	    bits = (uint64_t)0x7ff << 52;
	else if (e <= 0)
	    bits = 0;
	else
	    bits = ((uint64_t)e << 52) | ((m << 1) >> 12);
    }
    bits |= (uint64_t)(se >> 15) << 63;
    memcpy(&v, &bits, 8);
    return v;
}

static void
Float(uint32_t op)
{
    const uint32_t modrm = F8();
    const int reg = (int)(modrm >> 3) & 7;
    const int rm = (int)modrm & 7;
    uint32_t a;
    double v;

    if (modrm < 0xc0) {
	a = Address(modrm);
	switch (op) {
	case 0xd8: case 0xdc: case 0xda: case 0xde:
	    v = op == 0xd8 ? RF(a) : op == 0xdc ? RD(a)
		: op == 0xda ? (double)(int32_t)R32(a) : (double)(int16_t)R16(a);
	    if (reg == 2 || reg == 3) {
		FCompare(ST(0), v);
		if (reg == 3)
		    FPop();
	    } else
		ST(0) = FArith(reg, ST(0), v);
	    return;
	case 0xd9:
	    switch (reg) {
	    case 0: FPush(RF(a)); return;
	    case 2: WF(a, (float)ST(0)); return;
	    case 3: WF(a, (float)ST(0)); FPop(); return;
	    case 4: x86.fpcw = R16(a); return;		/* fldenv */
	    case 5: x86.fpcw = R16(a); return;
	    case 6:
		W32(a, x86.fpcw); W32(a + 4, x86.fpsw | (x86.fptop << 11));
		W32(a + 8, 0xffff); W32(a + 12, 0); W32(a + 16, 0);
		W32(a + 20, 0); W32(a + 24, 0); return;
	    case 7: W16(a, x86.fpcw); return;
	    }
	    break;
	case 0xdb:
	    switch (reg) {
	    case 0: FPush((double)(int32_t)R32(a)); return;
	    case 1: W32(a, FToInt(ST(0))); FPop(); return;
	    case 2: W32(a, FToInt(FRound(ST(0)))); return;
	    case 3: W32(a, FToInt(FRound(ST(0)))); FPop(); return;
	    case 5: FPush(FLoad80(a)); return;
	    case 7: FStore80(a, ST(0)); FPop(); return;
	    }
	    break;
	case 0xdd:
	    switch (reg) {
	    case 0: FPush(RD(a)); return;
	    case 1: { const uint64_t q = FToInt64(ST(0)); memcpy(At(a), &q, 8); FPop(); return; }
	    case 2: WD(a, ST(0)); return;
	    case 3: WD(a, ST(0)); FPop(); return;
	    case 7: W16(a, x86.fpsw | (x86.fptop << 11)); return;
	    }
	    break;
	case 0xdf:
	    switch (reg) {
	    case 0: FPush((double)(int16_t)R16(a)); return;
	    case 1: W16(a, FToInt(ST(0))); FPop(); return;
	    case 2: W16(a, FToInt(FRound(ST(0)))); return;
	    case 3: W16(a, FToInt(FRound(ST(0)))); FPop(); return;
	    case 5: { int64_t q; memcpy(&q, At(a), 8); FPush((double)q); return; }
	    case 7: { const uint64_t q = FToInt64(FRound(ST(0))); memcpy(At(a), &q, 8); FPop(); return; }
	    }
	    break;
	}
	X86_Fault(X86_BAD_CODE, x86.eip);
	return;
    }

    switch (op) {
    case 0xd8:
	if (reg == 2 || reg == 3) {
	    FCompare(ST(0), ST(rm));
	    if (reg == 3)
		FPop();
	} else
	    ST(0) = FArith(reg, ST(0), ST(rm));
	return;
    case 0xd9:
	switch (modrm) {
	case 0xd0: return;
	case 0xe0: ST(0) = -ST(0); return;
	case 0xe1: ST(0) = fabs(ST(0)); return;
	case 0xe4: FCompare(ST(0), 0); return;
	case 0xe5:				/* fxam */
	    v = ST(0);
	    x86.fpsw &= ~0x4700u;
	    if (v < 0 || (v == 0 && 1 / v < 0))
		x86.fpsw |= 0x200;
	    if (v != v)
		x86.fpsw |= 0x100;
	    else if (v == 0)
		x86.fpsw |= 0x4000;
	    else if (v - v != 0)
		x86.fpsw |= 0x500;
	    else
		x86.fpsw |= 0x400;
	    return;
	case 0xe8: FPush(1); return;
	case 0xe9: FPush(3.32192809488736234787); return;
	case 0xea: FPush(1.44269504088896340736); return;
	case 0xeb: FPush(3.14159265358979323846); return;
	case 0xec: FPush(0.30102999566398119521); return;
	case 0xed: FPush(0.69314718055994530942); return;
	case 0xee: FPush(0); return;
	case 0xf0: ST(0) = pow(2, ST(0)) - 1; return;
	case 0xf1: v = ST(1) * log(ST(0)) * 1.44269504088896340736; FPop(); ST(0) = v; return;
	case 0xf2: ST(0) = tan(ST(0)); FPush(1); x86.fpsw &= ~0x400u; return;
	case 0xf3: v = atan2(ST(1), ST(0)); FPop(); ST(0) = v; return;
	case 0xf4: {				/* fxtract */
	    int e;
	    v = frexp(ST(0), &e);
	    ST(0) = e - 1;
	    FPush(v * 2);
	    return;
	}
	case 0xf5: case 0xf8: {			/* fprem1, fprem */
	    const double n = ST(0), d = ST(1);
	    double q = n / d, whole;
	    whole = modrm == 0xf8 ? (q < 0 ? ceil(q) : floor(q)) : floor(q + 0.5);
	    ST(0) = modrm == 0xf8 ? fmod(n, d) : n - whole * d;
	    q = fmod(fabs(whole), 8);
	    x86.fpsw &= ~0x4700u;
	    if (q == q) {
		const int k = (int)q;
		x86.fpsw |= (k & 4 ? 0x100u : 0) | (k & 2 ? 0x4000u : 0) | (k & 1 ? 0x200u : 0);
	    }
	    return;
	}
	case 0xf6: x86.fptop = (x86.fptop - 1) & 7; return;
	case 0xf7: x86.fptop = (x86.fptop + 1) & 7; return;
	case 0xf9: v = ST(1) * log(ST(0) + 1) * 1.44269504088896340736; FPop(); ST(0) = v; return;
	case 0xfa: ST(0) = sqrt(ST(0)); return;
	case 0xfb: v = ST(0); ST(0) = sin(v); FPush(cos(v)); x86.fpsw &= ~0x400u; return;
	case 0xfc: ST(0) = FRound(ST(0)); return;
	case 0xfd: v = ST(1); v = v < 0 ? ceil(v) : floor(v);
	    ST(0) = ldexp(ST(0), v > 4000 ? 4000 : v < -4000 ? -4000 : (int)v); return;
	case 0xfe: ST(0) = sin(ST(0)); x86.fpsw &= ~0x400u; return;
	case 0xff: ST(0) = cos(ST(0)); x86.fpsw &= ~0x400u; return;
	}
	if (reg == 0) {
	    v = ST(rm);
	    FPush(v);
	    return;
	}
	if (reg == 1) {
	    v = ST(0);
	    ST(0) = ST(rm);
	    ST(rm) = v;
	    return;
	}
	break;
    case 0xda: case 0xdb: {
	int yes;
	if (modrm == 0xe9 && op == 0xda) {	/* fucompp */
	    FCompare(ST(0), ST(1));
	    FPop();
	    FPop();
	    return;
	}
	if (op == 0xdb && (modrm == 0xe2 || modrm == 0xe4))
	    return;				/* fnclex */
	if (op == 0xdb && modrm == 0xe3) {	/* fninit */
	    x86.fpcw = 0x27f;
	    x86.fpsw = x86.fptop = 0;
	    return;
	}
	if (op == 0xdb && reg >= 5) {		/* fucomi, fcomi */
	    FloatFlags(ST(0), ST(rm));
	    return;
	}
	if (reg > 3)
	    break;
	yes = reg == 0 ? (int)x86.cf : reg == 1 ? x86.res == 0
	    : reg == 2 ? (x86.cf || x86.res == 0) : (int)Parity();
	if (yes ^ (op == 0xdb))
	    ST(0) = ST(rm);
	return;
    }
    case 0xdc: case 0xde:
	if (op == 0xde && modrm == 0xd9) {	/* fcompp */
	    FCompare(ST(0), ST(1));
	    FPop();
	    FPop();
	    return;
	}
	if (reg == 2 || reg == 3)
	    break;
	/* (here sub and div are the other way round) */
	ST(rm) = FArith(reg >= 4 ? reg ^ 1 : reg, ST(rm), ST(0));
	if (op == 0xde)
	    FPop();
	return;
    case 0xdd:
	switch (reg) {
	case 0: return;
	case 2: ST(rm) = ST(0); return;
	case 3: ST(rm) = ST(0); FPop(); return;
	case 4: FCompare(ST(0), ST(rm)); return;
	case 5: FCompare(ST(0), ST(rm)); FPop(); return;
	}
	break;
    case 0xdf:
	if (modrm == 0xe0) {
	    S16(0, x86.fpsw | (x86.fptop << 11));
	    return;
	}
	if (reg >= 5) {
	    FloatFlags(ST(0), ST(rm));
	    FPop();
	    return;
	}
	break;
    }
    X86_Fault(X86_BAD_CODE, x86.eip);
}

/*
================
SSE

What a compiler writes for floats, and to clear and copy.
================
*/
static float
SseF(int op, float a, float b)
{
    switch (op) {
    case 0x51: return (float)sqrt(b);
    case 0x58: return a + b;
    case 0x59: return a * b;
    case 0x5c: return a - b;
    case 0x5d: return a < b ? a : b;
    case 0x5e: return a / b;
    case 0x52: return 1 / (float)sqrt(b);
    case 0x53: return 1 / b;
    default: return a > b ? a : b;
    }
}

static double
SseD(int op, double a, double b)
{
    switch (op) {
    case 0x51: return sqrt(b);
    case 0x58: return a + b;
    case 0x59: return a * b;
    case 0x5c: return a - b;
    case 0x5d: return a < b ? a : b;
    case 0x5e: return a / b;
    default: return a > b ? a : b;
    }
}

static int
SseCompare(int how, double a, double b)
{
    int yes;

    switch (how & 3) {
    case 0: yes = a == b; break;
    case 1: yes = a < b; break;
    case 2: yes = a <= b; break;
    default: yes = a != a || b != b; break;
    }
    return yes ^ ((how >> 2) & 1);
}

static uint32_t SseInt(double v, qboolean cut) { return FToInt(cut ? v : (floor(v + 0.5) - (v - floor(v) == 0.5 && fmod(floor(v), 2) == 0))); }

/* pre: 0, 0x66, 0xf2 or 0xf3 before it.  False: none of these */
static qboolean
Sse(uint32_t op, uint32_t pre)
{
    const uint32_t modrm = F8();
    const int reg = (int)(modrm >> 3) & 7;
    const int rm = (int)modrm & 7;
    const qboolean isreg = modrm >= 0xc0;
    x86_xmm_t *d = &x86.xmm[reg], s, r;
    uint32_t a = 0, i, size;

    /* how much of the operand is there to read */
    size = 16;
    if ((op >= 0x51 && op <= 0x5f) || op == 0x10 || op == 0xc2 || op == 0x2a
	|| op == 0x2c || op == 0x2d)
	size = pre == 0xf3 ? 4 : pre == 0xf2 ? 8 : 16;
    if (op == 0x2e || op == 0x2f)
	size = pre == 0x66 ? 8 : 4;
    if (op == 0x12 || op == 0x16 || op == 0xd6 || (op == 0x7e && pre == 0xf3)
	|| (op == 0x5a && pre == 0) || (op == 0xe6 && pre == 0xf3))
	size = 8;
    if (op == 0x6e || op == 0xc4 || (op == 0x2a && (pre == 0xf2 || pre == 0xf3)))
	size = 4;
    if (!isreg)
	a = Address(modrm);
    memset(&s, 0, sizeof(s));
    if (op == 0x11 || op == 0x13 || op == 0x17 || op == 0x29 || op == 0x2b
	|| op == 0x7f || op == 0xd6 || op == 0xe7 || (op == 0x7e && pre == 0x66))
	size = 0;
    else if (isreg) {
	if (op == 0x6e || op == 0xc4 || (op == 0x2a && (pre == 0xf2 || pre == 0xf3)))
	    s.u[0] = x86.r[rm];
	else
	    s = x86.xmm[rm];
    } else
	memcpy(&s, At(a), size);
    r = *d;

    switch (op) {
    case 0x10:
	if (isreg && pre == 0xf3)
	    r.u[0] = s.u[0];
	else if (isreg && pre == 0xf2)
	    r.q[0] = s.q[0];
	else
	    r = s;
	break;
    case 0x11: case 0x29: case 0x7f: case 0x2b: case 0xe7:
	size = op == 0x11 ? (pre == 0xf3 ? 4 : pre == 0xf2 ? 8 : 16) : 16;
	if (isreg)
	    memcpy(&x86.xmm[rm], d, size);
	else
	    memcpy(At(a), d, size);
	return true;
    case 0x28: case 0x6f: r = s; break;
    case 0x12:
	if (pre == 0xf2)
	    r.q[0] = r.q[1] = s.q[0];
	else
	    r.q[0] = isreg ? s.q[1] : s.q[0];
	break;
    case 0x16: r.q[1] = s.q[0]; break;
    case 0x13: memcpy(At(a), &d->q[0], 8); return true;
    case 0x17: memcpy(At(a), &d->q[1], 8); return true;
    case 0xd6:
	if (isreg) {
	    x86.xmm[rm].q[0] = d->q[0];
	    x86.xmm[rm].q[1] = 0;
	} else
	    memcpy(At(a), &d->q[0], 8);
	return true;
    case 0x14: if (pre) r.q[1] = s.q[0];
	else r.u[1] = s.u[0], r.u[2] = d->u[1], r.u[3] = s.u[1];
	break;
    case 0x15: if (pre) r.q[0] = d->q[1], r.q[1] = s.q[1];
	else r.u[0] = d->u[2], r.u[1] = s.u[2], r.u[2] = d->u[3], r.u[3] = s.u[3];
	break;
    case 0x2a:
	if (pre == 0xf3) r.f[0] = (float)s.i[0];
	else if (pre == 0xf2) r.d[0] = s.i[0];
	else return false;
	break;
    case 0x2c: case 0x2d:
	if (pre != 0xf3 && pre != 0xf2)
	    return false;
	x86.r[reg] = SseInt(pre == 0xf3 ? s.f[0] : s.d[0], op == 0x2c);
	return true;
    case 0x2e: case 0x2f:
	if (pre) FloatFlags(d->d[0], s.d[0]);
	else FloatFlags(d->f[0], s.f[0]);
	return true;
    case 0x50:
	x86.r[reg] = pre ? (uint32_t)(s.q[0] >> 63) | ((uint32_t)(s.q[1] >> 63) << 1)
	    : (s.u[0] >> 31) | ((s.u[1] >> 31) << 1) | ((s.u[2] >> 31) << 2) | ((s.u[3] >> 31) << 3);
	return true;
    case 0x51: case 0x52: case 0x53: case 0x58: case 0x59:
    case 0x5c: case 0x5d: case 0x5e: case 0x5f:
	if (pre == 0xf3) r.f[0] = SseF((int)op, d->f[0], s.f[0]);
	else if (pre == 0xf2) r.d[0] = SseD((int)op, d->d[0], s.d[0]);
	else if (pre) for (i = 0; i < 2; i++) r.d[i] = SseD((int)op, d->d[i], s.d[i]);
	else for (i = 0; i < 4; i++) r.f[i] = SseF((int)op, d->f[i], s.f[i]);
	break;
    case 0x54: case 0xdb: r.q[0] &= s.q[0]; r.q[1] &= s.q[1]; break;
    case 0x55: case 0xdf: r.q[0] = ~r.q[0] & s.q[0]; r.q[1] = ~r.q[1] & s.q[1]; break;
    case 0x56: case 0xeb: r.q[0] |= s.q[0]; r.q[1] |= s.q[1]; break;
    case 0x57: case 0xef: r.q[0] ^= s.q[0]; r.q[1] ^= s.q[1]; break;
    case 0x5a:
	if (pre == 0xf3) r.d[0] = s.f[0];
	else if (pre == 0xf2) r.f[0] = (float)s.d[0];
	else if (pre) r.f[0] = (float)s.d[0], r.f[1] = (float)s.d[1], r.q[1] = 0;
	else r.d[0] = s.f[0], r.d[1] = s.f[1];
	break;
    case 0x5b:
	for (i = 0; i < 4; i++)
	    if (pre) r.u[i] = SseInt(s.f[i], pre == 0xf3);
	    else r.f[i] = (float)s.i[i];
	break;
    case 0xe6:
	if (pre == 0xf3) r.d[0] = s.i[0], r.d[1] = s.i[1];
	else r.u[0] = SseInt(s.d[0], pre == 0x66), r.u[1] = SseInt(s.d[1], pre == 0x66), r.q[1] = 0;
	break;
    case 0xc2: {
	const int how = (int)F8();
	if (pre == 0xf3) r.u[0] = SseCompare(how, d->f[0], s.f[0]) ? ~0u : 0;
	else if (pre == 0xf2) r.q[0] = SseCompare(how, d->d[0], s.d[0]) ? ~(uint64_t)0 : 0;
	else if (pre) for (i = 0; i < 2; i++) r.q[i] = SseCompare(how, d->d[i], s.d[i]) ? ~(uint64_t)0 : 0;
	else for (i = 0; i < 4; i++) r.u[i] = SseCompare(how, d->f[i], s.f[i]) ? ~0u : 0;
	break;
    }
    case 0xc6: {
	const uint32_t how = F8();
	if (pre) r.q[0] = d->q[how & 1], r.q[1] = s.q[(how >> 1) & 1];
	else {
	    r.u[0] = d->u[how & 3]; r.u[1] = d->u[(how >> 2) & 3];
	    r.u[2] = s.u[(how >> 4) & 3]; r.u[3] = s.u[(how >> 6) & 3];
	}
	break;
    }
    case 0x70: {
	const uint32_t how = F8();
	r = s;
	for (i = 0; i < 4; i++)
	    if (pre == 0x66) r.u[i] = s.u[(how >> (2 * i)) & 3];
	    else if (pre == 0xf2) r.w[i] = s.w[(how >> (2 * i)) & 3];
	    else r.w[4 + i] = s.w[4 + ((how >> (2 * i)) & 3)];
	break;
    }
    case 0x6e: memset(&r, 0, sizeof(r)); r.u[0] = s.u[0]; break;
    case 0x7e:
	if (pre == 0xf3) { r.q[0] = s.q[0]; r.q[1] = 0; break; }
	if (isreg) x86.r[rm] = d->u[0];
	else W32(a, d->u[0]);
	return true;
    case 0x60: case 0x68:
	for (i = 0; i < 8; i++) {
	    const uint32_t k = i + (op == 0x68 ? 8 : 0);
	    r.b[2 * i] = d->b[k]; r.b[2 * i + 1] = s.b[k];
	}
	break;
    case 0x61: case 0x69:
	for (i = 0; i < 4; i++) {
	    const uint32_t k = i + (op == 0x69 ? 4 : 0);
	    r.w[2 * i] = d->w[k]; r.w[2 * i + 1] = s.w[k];
	}
	break;
    case 0x62: r.u[1] = s.u[0]; r.u[2] = d->u[1]; r.u[3] = s.u[1]; break;
    case 0x6a: r.u[0] = d->u[2]; r.u[1] = s.u[2]; r.u[2] = d->u[3]; r.u[3] = s.u[3]; break;
    case 0x6c: r.q[1] = s.q[0]; break;
    case 0x6d: r.q[0] = d->q[1]; r.q[1] = s.q[1]; break;
    case 0x74: for (i = 0; i < 16; i++) r.b[i] = d->b[i] == s.b[i] ? 255 : 0; break;
    case 0x75: for (i = 0; i < 8; i++) r.w[i] = d->w[i] == s.w[i] ? 0xffff : 0; break;
    case 0x76: for (i = 0; i < 4; i++) r.u[i] = d->u[i] == s.u[i] ? ~0u : 0; break;
    case 0x64: for (i = 0; i < 16; i++) r.b[i] = (int8_t)d->b[i] > (int8_t)s.b[i] ? 255 : 0; break;
    case 0x66: for (i = 0; i < 4; i++) r.u[i] = d->i[i] > s.i[i] ? ~0u : 0; break;
    case 0xda: for (i = 0; i < 16; i++) r.b[i] = d->b[i] < s.b[i] ? d->b[i] : s.b[i]; break;
    case 0xfe: for (i = 0; i < 4; i++) r.u[i] = d->u[i] + s.u[i]; break;
    case 0xfa: for (i = 0; i < 4; i++) r.u[i] = d->u[i] - s.u[i]; break;
    case 0xfd: for (i = 0; i < 8; i++) r.w[i] = (uint16_t)(d->w[i] + s.w[i]); break;
    case 0xf9: for (i = 0; i < 8; i++) r.w[i] = (uint16_t)(d->w[i] - s.w[i]); break;
    case 0xfc: for (i = 0; i < 16; i++) r.b[i] = (uint8_t)(d->b[i] + s.b[i]); break;
    case 0xf8: for (i = 0; i < 16; i++) r.b[i] = (uint8_t)(d->b[i] - s.b[i]); break;
    case 0xd4: for (i = 0; i < 2; i++) r.q[i] = d->q[i] + s.q[i]; break;
    case 0xfb: for (i = 0; i < 2; i++) r.q[i] = d->q[i] - s.q[i]; break;
    case 0xf4: for (i = 0; i < 2; i++) r.q[i] = (uint64_t)d->u[2 * i] * s.u[2 * i]; break;
    case 0xd5: for (i = 0; i < 8; i++) r.w[i] = (uint16_t)((uint32_t)d->w[i] * s.w[i]); break;
    case 0xd7:
	x86.r[reg] = 0;
	for (i = 0; i < 16; i++)
	    x86.r[reg] |= (uint32_t)(s.b[i] >> 7) << i;
	return true;
    case 0x71: case 0x72: case 0x73: {		/* shifts, by a number */
	x86_xmm_t *x = &x86.xmm[rm];
	const uint32_t n = F8();
	const x86_xmm_t o = *x;
	if (!isreg)
	    return false;
	if (op == 0x73 && (reg == 3 || reg == 7)) {
	    for (i = 0; i < 16; i++)
		x->b[i] = reg == 3 ? (i + n < 16 ? o.b[i + n] : 0) : (i >= n ? o.b[i - n] : 0);
	    return true;
	}
	for (i = 0; i < (op == 0x71 ? 8u : op == 0x72 ? 4u : 2u); i++)
	    if (op == 0x71)
		x->w[i] = (uint16_t)(reg == 4 ? (int16_t)o.w[i] >> (n > 15 ? 15 : n) : n > 15 ? 0 : reg == 2 ? o.w[i] >> n : o.w[i] << n);
	    else if (op == 0x72)
		x->u[i] = reg == 4 ? (uint32_t)(o.i[i] >> (n > 31 ? 31 : n)) : n > 31 ? 0 : reg == 2 ? o.u[i] >> n : o.u[i] << n;
	    else
		x->q[i] = n > 63 ? 0 : reg == 2 ? o.q[i] >> n : o.q[i] << n;
	return true;
    }
    case 0xd2: case 0xf2: case 0xe2:
	for (i = 0; i < 4; i++) {
	    const uint32_t n = s.q[0] > 31 ? 32 : s.u[0];
	    r.u[i] = op == 0xe2 ? (uint32_t)(d->i[i] >> (n > 31 ? 31 : n)) : n > 31 ? 0 : op == 0xd2 ? d->u[i] >> n : d->u[i] << n;
	}
	break;
    case 0xd3: case 0xf3:
	for (i = 0; i < 2; i++)
	    r.q[i] = s.q[0] > 63 ? 0 : op == 0xd3 ? d->q[i] >> s.q[0] : d->q[i] << s.q[0];
	break;
    case 0xc4: r.w[F8() & 7] = (uint16_t)s.u[0]; break;
    case 0xc5: x86.r[reg] = s.w[F8() & 7]; return true;
    default:
	return false;
    }
    *d = r;
    return true;
}

/*
================
Strings: movs stos cmps scas lods
================
*/
static void
String(uint32_t op, int size, int rep)
{
    const uint32_t step = x86.df ? (uint32_t)-size : (uint32_t)size;
    uint32_t n = rep ? ECX : 1;

    if (!n)
	return;
    op &= 0xfe;
    if (rep && !x86.df && (op == 0xa4 || op == 0xaa)) {
	/* most of the time it is this */
	const uint32_t bytes = n * (uint32_t)size;
	uint8_t *d = At(EDI), *s = op == 0xa4 ? At(ESI) : NULL;
	uint32_t i;
	if (n > 0x4000000 || bytes > x86_size - EDI || (s && bytes > x86_size - ESI)
	    || x86.fault) {
	    X86_Fault(X86_BAD_ADDRESS, EDI);
	    return;
	}
	if (op == 0xa4) {
	    if (EDI - ESI >= bytes)
		memmove(d, s, bytes);
	    else			/* a pattern, repeated */
		for (i = 0; i < bytes; i += (uint32_t)size)
		    memcpy(d + i, s + i, (size_t)size);
	    ESI += bytes;
	} else if (size == 1 || EAX == 0)
	    memset(d, (int)(EAX & 255), bytes);
	else
	    for (i = 0; i < bytes; i += (uint32_t)size)
		memcpy(d + i, &x86.r[0], (size_t)size);
	EDI += bytes;
	ECX = 0;
	return;
    }
    if (rep == 0xf2 && !x86.df && op == 0xae && size == 1
	&& EDI >= 0x10000 && EDI < x86_size && n) {
	/* and this, how long a string is */
	const uint8_t *d = x86_mem + EDI;
	const uint32_t most = n < x86_size - EDI ? n : x86_size - EDI;
	const uint8_t *at = (const uint8_t *)memchr(d, (int)(EAX & 255), most);

	if (at || most == n) {
	    const uint32_t seen = at ? (uint32_t)(at - d) + 1 : n;
	    EDI += seen;
	    ECX = n - seen;
	    AluSmall(7, EAX & 255, d[seen - 1], 8);
	    return;
	}
    }
    while (n) {
	switch (op) {
	case 0xa4:
	    if (size == 4) W32(EDI, R32(ESI));
	    else if (size == 2) W16(EDI, R16(ESI));
	    else W8(EDI, R8(ESI));
	    ESI += step; EDI += step; break;
	case 0xaa:
	    if (size == 4) W32(EDI, EAX);
	    else if (size == 2) W16(EDI, EAX);
	    else W8(EDI, EAX);
	    EDI += step; break;
	case 0xac:
	    if (size == 4) EAX = R32(ESI);
	    else if (size == 2) S16(0, R16(ESI));
	    else S8(0, R8(ESI));
	    ESI += step; break;
	case 0xa6:
	    if (size == 4) Alu32(7, R32(ESI), R32(EDI));
	    else if (size == 2) AluSmall(7, R16(ESI), R16(EDI), 16);
	    else AluSmall(7, R8(ESI), R8(EDI), 8);
	    ESI += step; EDI += step; break;
	default:
	    if (size == 4) Alu32(7, EAX, R32(EDI));
	    else if (size == 2) AluSmall(7, EAX & 0xffff, R16(EDI), 16);
	    else AluSmall(7, EAX & 255, R8(EDI), 8);
	    EDI += step; break;
	}
	n--;
	if (rep) {
	    ECX = n;
	    if ((op == 0xa6 || op == 0xae) && (x86.res == 0) != (rep == 0xf3))
		return;
	}
	if (x86.fault)
	    return;
    }
}

/* mul, imul, div, idiv and the two before them */
static void
Group3(uint32_t modrm, int bits)
{
    const int op = (int)(modrm >> 3) & 7, rm = (int)modrm & 7;
    const qboolean isreg = modrm >= 0xc0;
    const uint32_t a = isreg ? 0 : Address(modrm);
    uint32_t v;

    if (bits == 32) v = isreg ? x86.r[rm] : R32(a);
    else if (bits == 16) v = isreg ? x86.r[rm] & 0xffff : R16(a);
    else v = isreg ? G8(rm) : R8(a);

    switch (op) {
    case 0: case 1:
	if (bits == 32) v &= F32();
	else if (bits == 16) v &= F16();
	else v &= F8();
	LOGIC(v, bits);
	return;
    case 2: case 3:
	if (op == 2)
	    v = ~v;
	else if (bits == 32)
	    v = Alu32(5, 0, v);
	else
	    v = AluSmall(5, 0, v, bits);
	if (bits == 32) { if (isreg) x86.r[rm] = v; else W32(a, v); }
	else if (bits == 16) { if (isreg) S16(rm, v); else W16(a, v); }
	else { if (isreg) S8(rm, v); else W8(a, v); }
	return;
    case 4:
	if (bits == 32) {
	    const uint64_t p = (uint64_t)EAX * v;
	    EAX = (uint32_t)p; EDX = (uint32_t)(p >> 32);
	    x86.cf = x86.of = EDX != 0;
	} else if (bits == 16) {
	    const uint32_t p = (EAX & 0xffff) * v;
	    S16(0, p); S16(2, p >> 16);
	    x86.cf = x86.of = (p >> 16) != 0;
	} else {
	    S16(0, (EAX & 255) * v);
	    x86.cf = x86.of = (EAX & 0xff00) != 0;
	}
	return;
    case 5:
	if (bits == 32) {
	    const int64_t p = (int64_t)(int32_t)EAX * (int32_t)v;
	    EAX = (uint32_t)p; EDX = (uint32_t)((uint64_t)p >> 32);
	    x86.cf = x86.of = p != (int32_t)p;
	} else if (bits == 16) {
	    const int32_t p = (int32_t)(int16_t)EAX * (int16_t)v;
	    S16(0, (uint32_t)p); S16(2, (uint32_t)p >> 16);
	    x86.cf = x86.of = p != (int16_t)p;
	} else {
	    const int32_t p = (int32_t)(int8_t)EAX * (int8_t)v;
	    S16(0, (uint32_t)p);
	    x86.cf = x86.of = p != (int8_t)p;
	}
	return;
    }
    if (!v) {
	X86_Fault(X86_DIVIDE, x86.eip);
	return;
    }
    if (bits == 32) {
	const uint64_t n = ((uint64_t)EDX << 32) | EAX;
	if (op == 6) {
	    const uint64_t q = n / v;
	    if (q >> 32) { X86_Fault(X86_DIVIDE, x86.eip); return; }
	    EDX = (uint32_t)(n % v); EAX = (uint32_t)q;
	} else {
	    const int64_t d = (int32_t)v;
	    int64_t q;
	    if (d == -1 && n == (uint64_t)1 << 63) { X86_Fault(X86_DIVIDE, x86.eip); return; }
	    q = (int64_t)n / d;
	    if (q != (int32_t)q) { X86_Fault(X86_DIVIDE, x86.eip); return; }
	    EDX = (uint32_t)((int64_t)n % d); EAX = (uint32_t)q;
	}
    } else if (bits == 16) {
	const uint32_t n = (EDX << 16) | (EAX & 0xffff);
	if (op == 6) { S16(0, n / v); S16(2, n % v); }
	else { const int64_t m = (int32_t)n; const int32_t d = (int16_t)v;
	    S16(0, (uint32_t)(m / d)); S16(2, (uint32_t)(m % d)); }
    } else {
	const uint32_t n = EAX & 0xffff;
	if (op == 6) S16(0, ((n / v) & 255) | ((n % v) << 8));
	else { const int32_t m = (int16_t)n, d = (int8_t)v;
	    S16(0, ((uint32_t)(m / d) & 255) | ((uint32_t)(m % d) << 8)); }
    }
}

/* 0f .. */
static void
TwoBytes(uint32_t pre, qboolean half)
{
    const uint32_t op = F8();
    uint32_t modrm, a = 0, v;
    int reg, rm;
    qboolean isreg;

    if ((op & 0xf0) == 0x80) {
	const uint32_t to = F32();
	if (Cond(op & 15)) {
	    cur += to;
	    x86.left--;		/* (looked at by who called) */
	}
	return;
    }
    if ((op >= 0x10 && op <= 0x17) || (op >= 0x28 && op <= 0x2f)
	|| (op >= 0x50 && op <= 0x76) || op == 0x7e || op == 0x7f || op == 0xc2
	|| (op >= 0xc4 && op <= 0xc6) || op >= 0xd0) {
	if (!Sse(op, pre))
	    X86_Fault(X86_BAD_CODE, x86.eip);
	return;
    }
    switch (op) {
    case 0x05: case 0x0b: X86_Fault(X86_BAD_CODE, x86.eip); return;
    case 0x31: EAX = EDX = 0; return;		/* rdtsc: there is no clock */
    case 0x77: return;
    case 0xa2:					/* cpuid: a plain Pentium */
	v = EAX;
	EAX = v ? 0x543 : 1;
	x86.r[3] = v ? 0 : 0x756e6547;
	EDX = v ? 0x8011 : 0x49656e69;
	ECX = v ? 0 : 0x6c65746e;
	return;
    }
    if (op >= 0xc8 && op <= 0xcf) {
	v = x86.r[op & 7];
	x86.r[op & 7] = (v >> 24) | ((v >> 8) & 0xff00) | ((v << 8) & 0xff0000) | (v << 24);
	return;
    }
    modrm = F8();
    reg = (int)(modrm >> 3) & 7;
    rm = (int)modrm & 7;
    isreg = modrm >= 0xc0;
    if (!isreg)
	a = Address(modrm);
#define E32 (isreg ? x86.r[rm] : R32(a))
#define PUT32(x) do { const uint32_t put = (x); if (isreg) x86.r[rm] = put; else W32(a, put); } while (0)
    if ((op & 0xf0) == 0x40) {
	v = half ? (isreg ? x86.r[rm] : R16(a)) : E32;
	if (Cond(op & 15)) {
	    if (half) S16(reg, v);
	    else x86.r[reg] = v;
	}
	return;
    }
    if ((op & 0xf0) == 0x90) {
	v = (uint32_t)Cond(op & 15);
	if (isreg) S8(rm, v);
	else W8(a, v);
	return;
    }
    switch (op) {
    case 0x18: case 0x1f: case 0xae: return;	/* prefetch, nop, fences */
    case 0xa3: case 0xab: case 0xb3: case 0xbb: case 0xba: {
	uint32_t bit = op == 0xba ? F8() & 31 : x86.r[reg], mask;
	const int what = op == 0xba ? reg & 3 : (int)(op >> 3) & 3;
	if (!isreg && op != 0xba)
	    a += (uint32_t)(((int32_t)bit >> 5) * 4);
	mask = 1u << (bit & 31);
	v = E32;
	x86.cf = (v & mask) != 0;
	if (what == 1) PUT32(v | mask);
	else if (what == 2) PUT32(v & ~mask);
	else if (what == 3) PUT32(v ^ mask);
	return;
    }
    case 0xa4: case 0xa5: case 0xac: case 0xad: {
	const uint32_t n = ((op & 1) ? ECX : F8()) & 31;
	uint32_t r;
	if (!n)
	    return;
	v = E32;
	if (op < 0xa8) {
	    r = (v << n) | (x86.r[reg] >> (32 - n));
	    x86.cf = (v >> (32 - n)) & 1;
	} else {
	    r = (v >> n) | (x86.r[reg] << (32 - n));
	    x86.cf = (v >> (n - 1)) & 1;
	}
	x86.of = (v ^ r) >> 31;
	SETRES(r, 32);
	PUT32(r);
	return;
    }
    case 0xaf:
	if (half) {
	    const int32_t p = (int32_t)(int16_t)x86.r[reg] * (int16_t)(isreg ? x86.r[rm] : R16(a));
	    S16(reg, (uint32_t)p);
	    x86.cf = x86.of = p != (int16_t)p;
	} else {
	    const int64_t p = (int64_t)(int32_t)x86.r[reg] * (int32_t)E32;
	    x86.r[reg] = (uint32_t)p;
	    x86.cf = x86.of = p != (int32_t)p;
	}
	return;
    case 0xb0: v = isreg ? G8(rm) : R8(a);
	AluSmall(7, EAX & 255, v, 8);
	if (x86.res == 0) { if (isreg) S8(rm, G8(reg)); else W8(a, G8(reg)); }
	else S8(0, v);
	return;
    case 0xb1: v = E32;
	Alu32(7, EAX, v);
	if (x86.res == 0) PUT32(x86.r[reg]);
	else EAX = v;
	return;
    case 0xc1: v = E32;
	{ const uint32_t sum = Alu32(0, v, x86.r[reg]); x86.r[reg] = v; PUT32(sum); }
	return;
    case 0xb6: v = isreg ? G8(rm) : R8(a); break;
    case 0xb7: v = isreg ? x86.r[rm] & 0xffff : R16(a); break;
    case 0xbe: v = (uint32_t)SEXT(isreg ? G8(rm) : R8(a), 8); break;
    case 0xbf: v = (uint32_t)SEXT(isreg ? x86.r[rm] : R16(a), 16); break;
    case 0xbc: case 0xbd: {
	uint32_t n = op == 0xbc ? 0 : 31;
	v = E32;
	x86.res = v != 0;
	if (!v)
	    return;
	while (!(v & (1u << n)))
	    n += op == 0xbc ? 1 : (uint32_t)-1;
	x86.r[reg] = n;
	return;
    }
    default:
	X86_Fault(X86_BAD_CODE, x86.eip);
	return;
    }
    if (half) S16(reg, v);
    else x86.r[reg] = v;
}

/* Everything with 16 bit operands: rare enough to have a place of its own */
static void
Small(uint32_t op)
{
    uint32_t modrm, a = 0, v;
    int reg, rm;
    qboolean isreg;

    if (op < 0x40 && (op & 7) == 5) {
	v = AluSmall((int)(op >> 3), EAX & 0xffff, F16(), 16);
	if (op >> 3 != 7) S16(0, v);
	return;
    }
    if (op >= 0x40 && op < 0x50) {
	const uint32_t cf = x86.cf;
	S16((int)op & 7, AluSmall(op < 0x48 ? 0 : 5, x86.r[op & 7] & 0xffff, 1, 16));
	x86.cf = cf;
	return;
    }
    switch (op) {
    case 0x90: return;
    case 0x98: S16(0, (uint32_t)SEXT(EAX, 8)); return;
    case 0x99: S16(2, EAX & 0x8000 ? 0xffff : 0); return;
    case 0xa1: S16(0, R16(F32() + segment)); return;
    case 0xa3: W16(F32() + segment, EAX); return;
    case 0xa9: v = EAX & F16(); LOGIC(v, 16); return;
    case 0xa5: case 0xa7: case 0xab: case 0xad: case 0xaf: String(op, 2, 0); return;
    }
    if (op >= 0xb8 && op <= 0xbf) { S16((int)op & 7, F16()); return; }
    if (op >= 0x50 && op < 0x58) { ESP -= 2; W16(ESP, x86.r[op & 7]); return; }
    if (op >= 0x58 && op < 0x60) { v = R16(ESP); ESP += 2; S16((int)op & 7, v); return; }
    if (op > 0x90 && op < 0x98) { v = EAX; S16(0, x86.r[op & 7]); S16((int)op & 7, v); return; }

    modrm = F8();
    if (op == 0xf7) { Group3(modrm, 16); return; }
    reg = (int)(modrm >> 3) & 7;
    rm = (int)modrm & 7;
    isreg = modrm >= 0xc0;
    if (!isreg)
	a = Address(modrm);
#define E16 (isreg ? x86.r[rm] & 0xffff : R16(a))
#define PUT16(x) do { const uint32_t put = (x); if (isreg) S16(rm, put); else W16(a, put); } while (0)
    if (op < 0x40 && (op & 7) == 1) {
	v = AluSmall((int)(op >> 3), E16, x86.r[reg] & 0xffff, 16);
	if (op >> 3 != 7) PUT16(v);
	return;
    }
    if (op < 0x40 && (op & 7) == 3) {
	v = AluSmall((int)(op >> 3), x86.r[reg] & 0xffff, E16, 16);
	if (op >> 3 != 7) S16(reg, v);
	return;
    }
    switch (op) {
    case 0x81: v = AluSmall(reg, E16, F16(), 16); if (reg != 7) PUT16(v); return;
    case 0x83: v = AluSmall(reg, E16, FS8() & 0xffff, 16); if (reg != 7) PUT16(v); return;
    case 0x85: v = E16 & x86.r[reg]; LOGIC(v & 0xffff, 16); return;
    case 0x87: v = E16; PUT16(x86.r[reg]); S16(reg, v); return;
    case 0x89: PUT16(x86.r[reg]); return;
    case 0x8b: S16(reg, E16); return;
    case 0x8d: S16(reg, a - segment); return;
    case 0xc7: PUT16(F16()); return;
    case 0xc1: v = E16; v = Shift(reg, v, F8(), 16); PUT16(v); return;
    case 0xd1: PUT16(Shift(reg, E16, 1, 16)); return;
    case 0xd3: PUT16(Shift(reg, E16, ECX, 16)); return;
    case 0x69: v = E16; S16(reg, (uint32_t)((int32_t)(int16_t)v * (int16_t)F16())); return;
    case 0x6b: v = E16; S16(reg, (uint32_t)((int32_t)(int16_t)v * (int32_t)FS8())); return;
    case 0xff:
	if (reg < 2) {
	    const uint32_t cf = x86.cf;
	    PUT16(AluSmall(reg ? 5 : 0, E16, 1, 16));
	    x86.cf = cf;
	    return;
	}
	if (reg == 6) { v = E16; ESP -= 2; W16(ESP, v); return; }
	break;
    }
    X86_Fault(X86_BAD_CODE, x86.eip);
}

/* What comes behind a 66, f2, f3 or fs: */
static void
Prefixed(uint32_t op)
{
    qboolean half = false;
    int rep = 0;
    uint32_t pre = 0;

    for (;; op = R8(cur++)) {
	if (op == 0x66) half = true, pre = pre ? pre : 0x66;
	else if (op == 0xf2 || op == 0xf3) pre = op, rep = (int)op;
	else if (op == 0x64) segment = X86_FS;
	else if (op != 0xf0 && op != 0x2e && op != 0x36 && op != 0x3e && op != 0x26)
	    break;
	if (x86.fault)
	    return;
    }
    if (op == 0x0f) {
	TwoBytes(pre, half);
	return;
    }
    if ((op >= 0xa4 && op <= 0xa7) || (op >= 0xaa && op <= 0xaf)) {
	String(op, op & 1 ? (half ? 2 : 4) : 1, rep);
	return;
    }
    if (half && ((op & 1) || (op >= 0x40 && op < 0x60) || (op >= 0x90 && op < 0x9a)
		  || (op >= 0xb8 && op < 0xc0))
	&& op != 0xc3 && !(op >= 0x70 && op < 0x80) && op != 0xeb && !(op >= 0xd8 && op < 0xe0)
	&& !(op >= 0xb1 && op < 0xb8)) {
	Small(op);
	return;
    }
    /* (it means nothing to the rest, but fs: does) */
    switch (op) {
    case 0x90: return;				/* pause */
    case 0xa1: EAX = R32(F32() + segment); return;
    case 0xa3: W32(F32() + segment, EAX); return;
    case 0x8b: case 0x89: case 0x8f: case 0xff: case 0xc7: case 0x83: case 0x81:
    case 0x3b: case 0x39: case 0x33: case 0x03: {
	const uint32_t modrm = F8();
	const uint32_t a = modrm < 0xc0 ? Address(modrm) : 0;
	uint32_t *reg = &x86.r[(modrm >> 3) & 7], v;
	const int n = (int)(modrm >> 3) & 7;
	if (modrm >= 0xc0)
	    break;
	switch (op) {
	case 0x8b: *reg = R32(a); return;
	case 0x89: W32(a, *reg); return;
	case 0x8f: v = Pop(); W32(a, v); return;
	case 0xc7: W32(a, F32()); return;
	case 0x3b: Alu32(7, *reg, R32(a)); return;
	case 0x39: Alu32(7, R32(a), *reg); return;
	case 0x33: *reg = Alu32(6, *reg, R32(a)); return;
	case 0x03: *reg = Alu32(0, *reg, R32(a)); return;
	case 0x83: case 0x81:
	    v = Alu32(n, R32(a), op == 0x83 ? FS8() : F32());
	    if (n != 7) W32(a, v);
	    return;
	case 0xff:
	    if (n == 6) { Push(R32(a)); return; }
	    if (n < 2) { const uint32_t cf = x86.cf; W32(a, Alu32(n ? 5 : 0, R32(a), 1)); x86.cf = cf; return; }
	    break;
	}
	break;
    }
    }
    if (op == 0xc3) { cur = Pop(); return; }	/* rep ret */
    X86_Fault(X86_BAD_CODE, x86.eip);
}

/*
================
The program
================
*/
#define JUMP(to) do { at = (to); if (--x86.left <= 0) goto stuck; } while (0)

/* X86_Run has where it is to itself, and the rest of them is told */
#define F8() ((uint32_t)mem[at++])
#define F16() (at += 2, C16(mem + at - 2))
#define F32() (at += 4, C32(mem + at - 4))
#define FS8() ((uint32_t)(int32_t)(int8_t)mem[at++])
#define Address(modrm) (where = Where(modrm, at), at = (uint32_t)(where >> 32), (uint32_t)where)
#define ELSEWHERE(what) do { cur = at; what; at = cur; } while (0)

/* Runs till the call it began with returns */
static void
X86_Run(void)
{
    const uint8_t *const mem = x86_mem;
    const uint32_t end = x86_size - 0x10000u;
    uint32_t op, modrm, a, v, at = x86.eip;
    uint64_t where;
    int reg, rm;

more:
    for (;;) {
	x86.eip = at;
	if (at - 0x10000u >= end) {
	    X86_Fault(X86_BAD_ADDRESS, at);
	    goto stuck;
	}
	op = F8();
	switch (op) {
#define ALU(n) \
	case (n) * 8: modrm = F8(); reg = (int)(modrm >> 3) & 7; \
	    if (modrm >= 0xc0) { v = AluSmall(n, G8(modrm & 7), G8(reg), 8); if (n != 7) S8(modrm & 7, v); } \
	    else { a = Address(modrm); v = AluSmall(n, R8(a), G8(reg), 8); if (n != 7) W8(a, v); } \
	    break; \
	case (n) * 8 + 1: modrm = F8(); v = x86.r[(modrm >> 3) & 7]; \
	    if (modrm >= 0xc0) { v = Alu32(n, x86.r[modrm & 7], v); if (n != 7) x86.r[modrm & 7] = v; } \
	    else { a = Address(modrm); v = Alu32(n, R32(a), v); if (n != 7) W32(a, v); } \
	    break; \
	case (n) * 8 + 2: modrm = F8(); reg = (int)(modrm >> 3) & 7; \
	    v = AluSmall(n, G8(reg), modrm >= 0xc0 ? G8(modrm & 7) : R8(Address(modrm)), 8); \
	    if (n != 7) S8(reg, v); \
	    break; \
	case (n) * 8 + 3: modrm = F8(); reg = (int)(modrm >> 3) & 7; \
	    v = modrm >= 0xc0 ? x86.r[modrm & 7] : R32(Address(modrm)); \
	    v = Alu32(n, x86.r[reg], v); if (n != 7) x86.r[reg] = v; \
	    break; \
	case (n) * 8 + 4: v = AluSmall(n, EAX & 255, F8(), 8); if (n != 7) S8(0, v); break; \
	case (n) * 8 + 5: v = Alu32(n, EAX, F32()); if (n != 7) EAX = v; break;
	ALU(0) ALU(1) ALU(2) ALU(3) ALU(4) ALU(5) ALU(6) ALU(7)

	case 0x0f: ELSEWHERE(TwoBytes(0, false)); if (x86.left <= 0) goto stuck; break;

	case 0x40: case 0x41: case 0x42: case 0x43: case 0x44: case 0x45: case 0x46: case 0x47:
	    v = ++x86.r[op & 7]; x86.of = v == 0x80000000u; x86.res = (int32_t)v; x86.par = v; break;
	case 0x48: case 0x49: case 0x4a: case 0x4b: case 0x4c: case 0x4d: case 0x4e: case 0x4f:
	    v = --x86.r[op & 7]; x86.of = v == 0x7fffffffu; x86.res = (int32_t)v; x86.par = v; break;
	case 0x50: case 0x51: case 0x52: case 0x53: case 0x54: case 0x55: case 0x56: case 0x57:
	    v = x86.r[op & 7]; Push(v); break;
	case 0x58: case 0x59: case 0x5a: case 0x5b: case 0x5c: case 0x5d: case 0x5e: case 0x5f:
	    v = Pop(); x86.r[op & 7] = v; break;
	case 0x60: v = ESP; Push(EAX); Push(ECX); Push(EDX); Push(x86.r[3]); Push(v); Push(EBP); Push(ESI); Push(EDI); break;
	case 0x61: EDI = Pop(); ESI = Pop(); EBP = Pop(); Pop(); x86.r[3] = Pop(); EDX = Pop(); ECX = Pop(); EAX = Pop(); break;

	/* The segments that are all the same, and lock: as if not there */
	case 0x26: case 0x2e: case 0x36: case 0x3e: case 0xf0:
	    break;
	case 0x64: case 0x66: case 0xf2: case 0xf3:
	    ELSEWHERE(Prefixed(op));
	    segment = 0;
	    if (x86.left <= 0) goto stuck;
	    break;

	case 0x68: Push(F32()); break;
	case 0x6a: Push(FS8()); break;
	case 0x69: case 0x6b: {
	    int64_t p;
	    modrm = F8();
	    v = modrm >= 0xc0 ? x86.r[modrm & 7] : R32(Address(modrm));
	    p = (int64_t)(int32_t)v * (int32_t)(op == 0x69 ? F32() : FS8());
	    x86.r[(modrm >> 3) & 7] = (uint32_t)p;
	    x86.cf = x86.of = p != (int32_t)p;
	    break;
	}
	case 0x70: case 0x71: case 0x72: case 0x73: case 0x74: case 0x75: case 0x76: case 0x77:
	case 0x78: case 0x79: case 0x7a: case 0x7b: case 0x7c: case 0x7d: case 0x7e: case 0x7f:
	    v = FS8();
	    if (Cond(op & 15))
		JUMP(at + v);
	    break;

	case 0x80: modrm = F8(); reg = (int)(modrm >> 3) & 7;
	    if (modrm >= 0xc0) { rm = (int)modrm & 7; v = AluSmall(reg, G8(rm), F8(), 8); if (reg != 7) S8(rm, v); }
	    else { a = Address(modrm); v = AluSmall(reg, R8(a), F8(), 8); if (reg != 7) W8(a, v); }
	    break;
	case 0x81: case 0x83: modrm = F8(); reg = (int)(modrm >> 3) & 7;
	    if (modrm >= 0xc0) {
		v = Alu32(reg, x86.r[modrm & 7], op == 0x81 ? F32() : FS8());
		if (reg != 7) x86.r[modrm & 7] = v;
	    } else {
		a = Address(modrm);
		v = Alu32(reg, R32(a), op == 0x81 ? F32() : FS8());
		if (reg != 7) W32(a, v);
	    }
	    break;
	case 0x84: modrm = F8();
	    v = (modrm >= 0xc0 ? G8(modrm & 7) : R8(Address(modrm))) & G8((modrm >> 3) & 7);
	    LOGIC(v, 8); break;
	case 0x85: modrm = F8();
	    v = (modrm >= 0xc0 ? x86.r[modrm & 7] : R32(Address(modrm))) & x86.r[(modrm >> 3) & 7];
	    LOGIC(v, 32); break;
	case 0x86: modrm = F8(); reg = (int)(modrm >> 3) & 7;
	    if (modrm >= 0xc0) { v = G8(modrm & 7); S8(modrm & 7, G8(reg)); }
	    else { a = Address(modrm); v = R8(a); W8(a, G8(reg)); }
	    S8(reg, v); break;
	case 0x87: modrm = F8(); reg = (int)(modrm >> 3) & 7;
	    if (modrm >= 0xc0) { v = x86.r[modrm & 7]; x86.r[modrm & 7] = x86.r[reg]; }
	    else { a = Address(modrm); v = R32(a); W32(a, x86.r[reg]); }
	    x86.r[reg] = v; break;
	case 0x88: modrm = F8(); v = G8((modrm >> 3) & 7);
	    if (modrm >= 0xc0) S8(modrm & 7, v); else { a = Address(modrm); W8(a, v); }
	    break;
	case 0x89: modrm = F8(); v = x86.r[(modrm >> 3) & 7];
	    if (modrm >= 0xc0) x86.r[modrm & 7] = v; else { a = Address(modrm); W32(a, v); }
	    break;
	case 0x8a: modrm = F8();
	    v = modrm >= 0xc0 ? G8(modrm & 7) : R8(Address(modrm));
	    S8((modrm >> 3) & 7, v); break;
	case 0x8b: modrm = F8();
	    v = modrm >= 0xc0 ? x86.r[modrm & 7] : R32(Address(modrm));
	    x86.r[(modrm >> 3) & 7] = v; break;
	case 0x8d: modrm = F8();
	    if (modrm >= 0xc0) goto bad;
	    v = Address(modrm); x86.r[(modrm >> 3) & 7] = v; break;
	case 0x8f: modrm = F8(); v = Pop();
	    if (modrm >= 0xc0) x86.r[modrm & 7] = v; else { a = Address(modrm); W32(a, v); }
	    break;

	case 0x90: case 0x9b: break;
	case 0x91: case 0x92: case 0x93: case 0x94: case 0x95: case 0x96: case 0x97:
	    v = EAX; EAX = x86.r[op & 7]; x86.r[op & 7] = v; break;
	case 0x98: EAX = (uint32_t)(int32_t)(int16_t)EAX; break;
	case 0x99: EDX = (uint32_t)((int32_t)EAX >> 31); break;
	case 0x9c: Push(Flags()); break;
	case 0x9d: SetFlags(Pop()); break;
	case 0x9e: v = x86.of; a = x86.df; SetFlags((EAX >> 8) & 255); x86.of = v; x86.df = a; break;
	case 0x9f: S8(4, Flags()); break;

	case 0xa0: S8(0, R8(F32())); break;
	case 0xa1: EAX = R32(F32()); break;
	case 0xa2: W8(F32(), EAX); break;
	case 0xa3: W32(F32(), EAX); break;
	case 0xa4: case 0xa6: case 0xaa: case 0xac: case 0xae: ELSEWHERE(String(op, 1, 0)); break;
	case 0xa5: case 0xa7: case 0xab: case 0xad: case 0xaf: ELSEWHERE(String(op, 4, 0)); break;
	case 0xa8: v = EAX & F8(); LOGIC(v, 8); break;
	case 0xa9: v = EAX & F32(); LOGIC(v, 32); break;

	case 0xb0: case 0xb1: case 0xb2: case 0xb3: case 0xb4: case 0xb5: case 0xb6: case 0xb7:
	    S8((int)op & 7, F8()); break;
	case 0xb8: case 0xb9: case 0xba: case 0xbb: case 0xbc: case 0xbd: case 0xbe: case 0xbf:
	    x86.r[op & 7] = F32(); break;

	case 0xc0: case 0xd0: case 0xd2: modrm = F8(); reg = (int)(modrm >> 3) & 7;
	    rm = (int)modrm & 7;
	    a = modrm >= 0xc0 ? 0 : Address(modrm);
	    v = op == 0xc0 ? F8() : op == 0xd0 ? 1 : ECX & 255;
	    v = Shift(reg, modrm >= 0xc0 ? G8(rm) : R8(a), v, 8);
	    if (modrm >= 0xc0) S8(rm, v); else W8(a, v);
	    break;
	case 0xc1: case 0xd1: case 0xd3: modrm = F8(); reg = (int)(modrm >> 3) & 7;
	    a = modrm >= 0xc0 ? 0 : Address(modrm);
	    v = op == 0xc1 ? F8() : op == 0xd1 ? 1 : ECX & 255;
	    v = Shift(reg, modrm >= 0xc0 ? x86.r[modrm & 7] : R32(a), v, 32);
	    if (modrm >= 0xc0) x86.r[modrm & 7] = v; else W32(a, v);
	    break;
	case 0xc2: v = F16(); a = Pop(); ESP += v; at = a; goto returned;
	case 0xc3: at = Pop();
	returned:
	    if (at == X86_RETURN)
		goto done;
	    if (--x86.left <= 0) goto stuck;
	    break;
	case 0xc6: modrm = F8();
	    if (modrm >= 0xc0) S8(modrm & 7, F8()); else { a = Address(modrm); W8(a, F8()); }
	    break;
	case 0xc7: modrm = F8();
	    if (modrm >= 0xc0) x86.r[modrm & 7] = F32(); else { a = Address(modrm); W32(a, F32()); }
	    break;
	case 0xc8: v = F16(); if (F8()) goto bad; Push(EBP); EBP = ESP; ESP -= v; break;
	case 0xc9: ESP = EBP; EBP = Pop(); break;
	case 0xcc: X86_Fault(X86_BREAK, x86.eip); goto stuck;

	case 0xd8: case 0xd9: case 0xda: case 0xdb: case 0xdc: case 0xdd: case 0xde: case 0xdf:
	    ELSEWHERE(Float(op)); break;

	case 0xe2: v = FS8(); if (--ECX) JUMP(at + v); break;
	case 0xe3: v = FS8(); if (!ECX) JUMP(at + v); break;
	case 0xe9: v = F32(); JUMP(at + v); break;
	case 0xeb: v = FS8(); JUMP(at + v); break;
	case 0xe8: v = F32(); a = at + v; goto call;

	case 0xd7: S8(0, R8(x86.r[3] + (EAX & 255))); break;
	case 0xf5: x86.cf ^= 1; break;
	case 0xf8: x86.cf = 0; break;
	case 0xf9: x86.cf = 1; break;
	case 0xfc: x86.df = 0; break;
	case 0xfd: x86.df = 1; break;
	case 0xf6: modrm = F8(); ELSEWHERE(Group3(modrm, 8)); break;
	case 0xf7: modrm = F8(); ELSEWHERE(Group3(modrm, 32)); break;
	case 0xfe: modrm = F8(); reg = (int)(modrm >> 3) & 7;
	    if (reg > 1) goto bad;
	    {
		const uint32_t cf = x86.cf;
		if (modrm >= 0xc0) S8(modrm & 7, AluSmall(reg ? 5 : 0, G8(modrm & 7), 1, 8));
		else { a = Address(modrm); W8(a, AluSmall(reg ? 5 : 0, R8(a), 1, 8)); }
		x86.cf = cf;
	    }
	    break;
	case 0xff: modrm = F8(); reg = (int)(modrm >> 3) & 7;
	    a = modrm >= 0xc0 ? 0 : Address(modrm);
	    v = modrm >= 0xc0 ? x86.r[modrm & 7] : R32(a);
	    if (reg < 2) {
		const uint32_t cf = x86.cf;
		v = Alu32(reg ? 5 : 0, v, 1);
		x86.cf = cf;
		if (modrm >= 0xc0) x86.r[modrm & 7] = v; else W32(a, v);
		break;
	    }
	    if (reg == 6) { Push(v); break; }
	    a = v;
	    if (reg == 2) goto call;
	    if (reg == 4) {
		if (a < X86_OUT) { at = Pop(); goto outside; }
		JUMP(a);
		break;
	    }
	    goto bad;

	default:
	    goto bad;
	}
	continue;
    call:
	if (a >= X86_OUT) {
	    Push(at);
	    JUMP(a);
	    continue;
	}
    outside: {
	    /* (the engine finds the arguments where a function would) */
	    const uint32_t back = at;
	    Push(back);
	    x86.eip = back;
	    v = X86_Outside(a >> 2);
	    ESP += 4 + v;
	    at = back;
	    if (at == X86_RETURN)
		goto done;
	    if (x86.left <= 0 || x86.fault)
		goto stuck;
	    continue;
	}
    }
bad:
    X86_Fault(X86_BAD_CODE, x86.eip);
stuck:
    if (!x86.fault && x86_slice) {
	/* Its time for now is up.  What the engine was called for in the
	 * middle of it is seen through first. */
	if (x86_level > 1) {
	    x86.left = 1000;
	    goto more;
	}
	x86.eip = at;
	x86_parked = true;
	x86_park = x86;
	return;
    }
    if (!x86.fault)
	X86_Fault(X86_STUCK, x86.eip);
done:
    x86.eip = at;
}

#undef F8
#undef F16
#undef F32
#undef FS8
#undef Address
#undef ELSEWHERE

/* So many jumps in one call and it goes round in circles.  (The most a call
 * takes in Half-Life's own levels is 700000.) */
#ifndef X86_JUMPS
#define X86_JUMPS 50000000
#endif

static uint32_t stack_end;

/* It goes on where it was parked.  Parked again, or through. */
void
X86_GoOn(int32_t slice)
{
    x86 = x86_park;
    x86_parked = false;
    x86_level = 1;
    x86_slice = x86.left = slice;
    segment = 0;
    X86_Run();
    x86_slice = 0;
    x86_level = 0;
}

uint32_t
X86_Call(uint32_t address, int count, const uint32_t *args)
{
    const uint32_t eip = x86.eip, seg = segment;
    uint32_t keep[8];
    int i;

    if (x86.fault)
	return 0;
    /* Each time the engine calls it anew, not when it is called back */
    if (ESP == stack_end)
	x86.left = x86_slice ? x86_slice : X86_JUMPS;
    memcpy(keep, x86.r, sizeof(keep));
    ESP &= ~15u;
    ESP -= (uint32_t)((4 - (count & 3)) & 3) * 4;
    for (i = count - 1; i >= 0; i--)
	Push(args[i]);
    Push(X86_RETURN);
    if (address < X86_OUT) {
	X86_Fault(X86_BAD_CODE, address);
	return 0;
    }
    x86.eip = address;
    segment = 0;
    x86_level++;
    X86_Run();
    x86_level--;
    /* (all but the answer is as it was, whatever became of the call) */
    x86.eip = eip;
    segment = seg;
    memcpy(x86.r + 1, keep + 1, sizeof(keep) - sizeof(keep[0]));
    i = (int)x86.r[0];
    x86.r[0] = keep[0];
    return (uint32_t)i;
}

float
X86_Float(void)
{
    const float v = (float)ST(0);
    FPop();
    return v;
}

void
X86_ReturnFloat(float value)
{
    FPush(value);
}

void
X86_Reset(uint32_t stack)
{
    memset(&x86, 0, sizeof(x86));
    x86_level = 0;
    ESP = stack_end = stack;
    x86.fpcw = 0x27f;
    x86.mxcsr = 0x1f80;
    x86.left = X86_JUMPS;
    x86.res = 1;
}
