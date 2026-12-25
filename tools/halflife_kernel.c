/* halflife_kernel.c -- sums whose results are known
 *
 * Built three ways into the test game library (halflife_game.c), which the
 * core runs in its own interpreter of 32 bit x86 code, and once for the
 * machine at hand: all four must agree.
 */
#include <math.h>
#include <string.h>

#ifndef KERNEL
#define KERNEL Kernel
#endif

typedef unsigned int u32;
typedef unsigned long long u64;

static u32 state;

static u32 __attribute__((noinline))
Next(void)
{
    state ^= state << 13;
    state ^= state >> 17;
    state ^= state << 5;
    return state;
}

static void
Mix(u32 *h, u32 v)
{
    *h = ((*h << 7) | (*h >> 25)) ^ v;
    *h *= 0x9e3779b1u;
}

static int
Order(const void *a, const void *b)
{
    const int x = *(const int *)a, y = *(const int *)b;
    return (x > y) - (x < y);
}

static void __attribute__((noinline))
Sort(int *v, int n, int (*cmp)(const void *, const void *))
{
    int i, j;
    for (i = 1; i < n; i++)
	for (j = i; j && cmp(&v[j - 1], &v[j]) > 0; j--) {
	    const int t = v[j];
	    v[j] = v[j - 1];
	    v[j - 1] = t;
	}
}

static int __attribute__((noinline))
Case(int n, int v)
{
    switch (n) {
    case 0: return v + 1;
    case 1: return v * 3;
    case 2: return v >> 3;
    case 3: return -v;
    case 4: return ~v;
    case 5: return v / 7;
    case 6: return v % 1000;
    case 7: return (short)v;
    case 8: return (signed char)v;
    case 9: return (unsigned char)v * (unsigned short)(v >> 8);
    default: return v ^ n;
    }
}

static u32
Integers(void)
{
    u32 h = 1, i;
    int v[24];
    char a[64], b[64];

    for (i = 0; i < 400; i++) {
	const u32 x = Next(), y = Next() | 1;
	const int s = (int)Next() >> (i & 15), t = (int)(y >> (i % 29)) | 1;
	const u64 w = (u64)x * y, z = ((u64)y << 32) | x;
	Mix(&h, x + y * (x >> 3));
	Mix(&h, x / t);
	Mix(&h, x % y);
	Mix(&h, (u32)(s / (t & 0x7fffffff)));
	Mix(&h, (u32)(s % (t & 0x7fffffff)));
	Mix(&h, (u32)(w >> 32) ^ (u32)w);
	Mix(&h, (u32)((w + z) >> 32));
	Mix(&h, (u32)((w - z) >> 32));
	Mix(&h, (u32)(z >> (i & 63)));
	Mix(&h, (u32)((long long)z >> (i & 63)));
	Mix(&h, (u32)((z << (i & 63)) >> 32));
	Mix(&h, (u32)((long long)s * t >> 20));
	Mix(&h, (x << (y & 31)) | (x >> (-y & 31)));
	Mix(&h, (u32)__builtin_ctz(y << (x & 15)) + (u32)__builtin_clz(y));
	Mix(&h, __builtin_bswap32(x));
	Mix(&h, (u32)(s < t) + 2u * (x < y) + 4u * (s <= (int)y) + 8u * (w > z));
	Mix(&h, (u32)(s < 0 ? t : s) + (x > y ? x : y));
	Mix(&h, (u32)Case((int)(x % 11), s));
    }
    for (i = 0; i < 24; i++)
	v[i] = (int)Next();
    Sort(v, 24, Order);
    for (i = 0; i < 24; i++)
	Mix(&h, (u32)v[i]);
    for (i = 0; i < 64; i++)
	a[i] = (char)Next();
    memset(b, 5, sizeof(b));
    memcpy(b + 3, a, 41);
    memmove(b + 7, b + 3, 30);
    for (i = 0; i < 64; i++)
	Mix(&h, (u32)b[i]);
    return h;
}

static u32
Bits(double d)
{
    u32 v[2];
    memcpy(v, &d, 8);
    return v[0] ^ v[1] * 31;
}

static u32
Reals(void)
{
    u32 h = 2, i;
    double sum = 0;
    float f[4] = { 1, 2, 3, 4 };

    for (i = 0; i < 400; i++) {
	const double a = (int)Next() / 65536.0, b = (int)(Next() | 1) / 1048576.0;
	const float x = (float)a, y = (float)(b * 3.0);
	const double c = a * b + a / b - (a - b) * 0.125;
	u32 bits;
	int k;
	Mix(&h, Bits(c));
	Mix(&h, Bits(__builtin_sqrt(__builtin_fabs(c))));
	Mix(&h, (u32)(int)(a * 0.75));
	Mix(&h, (u32)(a < b) + 2u * (a >= b) + 4u * (x == y) + 8u * (c != a));
	Mix(&h, Bits(a > 0 ? -a : b));
	Mix(&h, Bits((double)(long long)(a * 1e6)));
	Mix(&h, Bits((double)Next()));
	sum += c * 1e-3;
	for (k = 0; k < 4; k++)
	    f[k] = (float)((double)f[(k + 1) & 3] * 0.5 + (double)x * 0.25 - (double)y);
	memcpy(&bits, &f[i & 3], 4);
	Mix(&h, bits);
    }
    Mix(&h, Bits(sum));
    return h;
}

void
KERNEL(u32 out[2])
{
    state = 0x12345678u;
    out[0] = Integers();
    out[1] = Reals();
}

#ifdef KERNEL_MAIN
#include <stdio.h>
int
main(void)
{
    u32 r[2];
    KERNEL(r);
    printf("%08x %08x\n", r[0], r[1]);
    return 0;
}
#endif
