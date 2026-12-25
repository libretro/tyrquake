/*
 * snd_kernel.h -- the mixer's inner loops, apart from the rest of the
 * engine so that tools/snd_kernel_test.c can run and time them alone.
 *
 * A sound is resampled once, when it is loaded, to 16 bit samples at the
 * output rate.  Mixing a voice is then a multiply and an add: every
 * sample times the voice's two gains into the two halves of the bus,
 * which is 32 bit integers, left and right apart.  Each loop is written
 * three times: for SSE2, for NEON, and plainly.  The integer loops give
 * the same numbers in all three, and the plain one is the reference: the
 * test tool holds the vector ones to it.
 *
 * Define SNDK_LOADER, SNDK_MIXER or both before including, for the half
 * that is wanted.
 *
 * A gain is 0 to SNDK_UNITY (2048), so a full scale sample at full gain
 * is 2^26 on the bus and thirty-two of those fit in it.
 */
#ifndef SND_KERNEL_H
#define SND_KERNEL_H

#include <stddef.h>
#include <math.h>

#define SNDK_UNITY_BITS 11
#define SNDK_UNITY      (1 << SNDK_UNITY_BITS)
/* The bus value of a sample at full scale and full gain, as a float */
#define SNDK_BUS_FULL   (32768.0f * (float)SNDK_UNITY)

#if !defined(SND_KERNEL_NO_SIMD)
#if defined(__SSE2__) || defined(_M_X64) || (defined(_M_IX86_FP) && _M_IX86_FP >= 2)
#include <emmintrin.h>
#define SNDK_SSE2 1
#elif defined(__ARM_NEON) || defined(__ARM_NEON__) || defined(_M_ARM64)
#include <arm_neon.h>
#define SNDK_NEON 1
#endif
#endif

#define SNDK_SRC8(p, i)  (((int)(p)[i] - 128) * 256)
#define SNDK_SRC16(p, i) ((int)(short)((p)[(size_t)(i) * 2] | ((p)[(size_t)(i) * 2 + 1] << 8)))

#if defined(SNDK_LOADER)
/* ------------------------------------------------------------------ */
/* Loading: a sound's file samples to the cache                        */
/* ------------------------------------------------------------------ */

/* A sample out is on the cubic through the four of the file's around it:
 * it goes through the file's own and turns no corner at them, as straight
 * lines from one to the next do - which take the top off what is high in a
 * sound and put noise above it.  What of each of the four it is, in
 * 1 / 16384, for each of SNDK_PLACES between the second and the third. */
#define SNDK_PLACE_BITS 11
#define SNDK_PLACES     (1 << SNDK_PLACE_BITS)
static short sndk_curve[SNDK_PLACES][4];

static void
sndk_curve_fill(void)
{
    int i;
    if (sndk_curve[0][1])
	return;
    for (i = 0; i < SNDK_PLACES; i++) {
	const double t = (double)i / SNDK_PLACES, u = 1.0 - t;
	const int a = (int)floor(-8192.0 * t * u * u + 0.5);
	const int d = (int)floor(-8192.0 * t * t * u + 0.5);
	const int c = (int)floor(8192.0 * t * (1.0 + t * (4.0 - 3.0 * t)) + 0.5);
	sndk_curve[i][0] = (short)a;
	sndk_curve[i][1] = (short)(16384 - a - c - d);
	sndk_curve[i][2] = (short)c;
	sndk_curve[i][3] = (short)d;
    }
}

/* The four that are `x` (32 bits) of the way from b to c */
#define SNDK_PLACE(x) sndk_curve[(uint32_t)(x) >> (32 - SNDK_PLACE_BITS)]

static short
sndk_on_curve(const short *w, int a, int b, int c, int d)
{
    const int v = (w[0] * a + w[1] * b + w[2] * c + w[3] * d + 8192) >> 14;
    return (short)(v > 32767 ? 32767 : v < -32768 ? -32768 : v);
}

/* A file's sample, or what stands there past its ends */
static int
sndk_file(const unsigned char *src, int width, int count, int after, int beyond, int64_t k)
{
    if (k < 0)
	k = 0;
    if (k >= count)
	return k == count ? after : beyond;
    return width == 2 ? SNDK_SRC16(src, k) : SNDK_SRC8(src, k);
}

/* The largest magnitude there is */
static int
sndk_largest(const short *s, int n)
{
    int i = 0, lo = 0, hi = 0;
#if defined(SNDK_SSE2)
    if (n >= 8) {
	__m128i l = _mm_setzero_si128(), h = l;
	short t[16];
	int k;
	for (; i + 8 <= n; i += 8) {
	    const __m128i x = _mm_loadu_si128((const __m128i *)(s + i));
	    l = _mm_min_epi16(l, x);
	    h = _mm_max_epi16(h, x);
	}
	_mm_storeu_si128((__m128i *)t, l);
	_mm_storeu_si128((__m128i *)(t + 8), h);
	for (k = 0; k < 8; k++) {
	    if (t[k] < lo)
		lo = t[k];
	    if (t[k + 8] > hi)
		hi = t[k + 8];
	}
    }
#endif
    for (; i < n; i++) {
	if (s[i] < lo)
	    lo = s[i];
	if (s[i] > hi)
	    hi = s[i];
    }
    return -lo > hi ? -lo : hi;
}

/* n output samples from `count` file samples (8 bit unsigned, or 16 bit
 * signed with the low byte first), `step` file samples apart in 32.32,
 * each on the curve through the four around it.  The two past the last
 * sample are `after` and `beyond`; before the first stands itself.
 * Returns the largest magnitude among the output's samples. */
static int
sndk_resample(const unsigned char *src, int width, int count, int after,
	      int beyond, short *out, int n, uint64_t step)
{
    uint64_t pos = 0;
    int i = 0, inside = 0;

    if (count <= 0 || n <= 0)
	return 0;
    if (step == ((uint64_t)1 << 32)) {
	/* The file is at the output rate already */
	const int m = n < count ? n : count;
	if (width == 2)
	    for (; i < m; i++)
		out[i] = (short)SNDK_SRC16(src, i);
	else
	    for (; i < m; i++)
		out[i] = (short)SNDK_SRC8(src, i);
	pos = (uint64_t)m << 32;
    } else {
	/* As many as have all four in the file are made with nothing to
	 * ask about them: the first sample's have not */
	sndk_curve_fill();
	if (count >= 4) {
	    const uint64_t fit = ((((uint64_t)(count - 2)) << 32) - 1) / step + 1;
	    inside = fit < (uint64_t)n ? (int)fit : n;
	}
	for (; i < n && (pos >> 32) < 1; i++, pos += step)
	    out[i] = sndk_on_curve(SNDK_PLACE(pos), sndk_file(src, width, count, after, beyond, -1),
				sndk_file(src, width, count, after, beyond, 0),
				sndk_file(src, width, count, after, beyond, 1),
				sndk_file(src, width, count, after, beyond, 2));
	if (width == 1 && step == ((uint64_t)1 << 30)) {
	    /* A quarter of the rate, as 11025 in 44100: four out to one
	     * in, and in whole numbers */
	    int k = 1;
#if defined(SNDK_SSE2)
	    const __m128i zero = _mm_setzero_si128(), middle = _mm_set1_epi16(128);
	    for (; k + 10 <= count && (k + 8) * 4 <= inside; k += 8) {
#define SNDK_EIGHT(o) _mm_sub_epi16(_mm_unpacklo_epi8( \
	_mm_loadl_epi64((const __m128i *)(src + k + (o))), zero), middle)
#define SNDK_PART(x, w) _mm_mullo_epi16(x, _mm_set1_epi16(w))
		const __m128i a = SNDK_EIGHT(-1), b = SNDK_EIGHT(0);
		const __m128i c = SNDK_EIGHT(1), d = SNDK_EIGHT(2);
		__m128i p0 = _mm_slli_epi16(b, 8), p1, p2, p3, x, y;
		p1 = _mm_add_epi16(_mm_add_epi16(SNDK_PART(a, -9), SNDK_PART(b, 111)),
				   _mm_add_epi16(SNDK_PART(c, 29), SNDK_PART(d, -3)));
		p2 = _mm_slli_epi16(_mm_sub_epi16(SNDK_PART(_mm_add_epi16(b, c), 9),
						  _mm_add_epi16(a, d)), 3);
		p3 = _mm_add_epi16(_mm_add_epi16(SNDK_PART(a, -3), SNDK_PART(b, 29)),
				   _mm_add_epi16(SNDK_PART(c, 111), SNDK_PART(d, -9)));
		p1 = _mm_adds_epi16(p1, p1);
		p2 = _mm_adds_epi16(p2, p2);
		p3 = _mm_adds_epi16(p3, p3);
		x = _mm_unpacklo_epi16(p0, p1);
		y = _mm_unpacklo_epi16(p2, p3);
		_mm_storeu_si128((__m128i *)(out + k * 4), _mm_unpacklo_epi32(x, y));
		_mm_storeu_si128((__m128i *)(out + k * 4 + 8), _mm_unpackhi_epi32(x, y));
		x = _mm_unpackhi_epi16(p0, p1);
		y = _mm_unpackhi_epi16(p2, p3);
		_mm_storeu_si128((__m128i *)(out + k * 4 + 16), _mm_unpacklo_epi32(x, y));
		_mm_storeu_si128((__m128i *)(out + k * 4 + 24), _mm_unpackhi_epi32(x, y));
#undef SNDK_EIGHT
#undef SNDK_PART
	    }
#elif defined(SNDK_NEON)
	    const uint8x8_t middle = vdup_n_u8(128);
	    for (; k + 10 <= count && (k + 8) * 4 <= inside; k += 8) {
#define SNDK_EIGHT(o) vreinterpretq_s16_u16(vsubl_u8(vld1_u8(src + k + (o)), middle))
		const int16x8_t a = SNDK_EIGHT(-1), b = SNDK_EIGHT(0);
		const int16x8_t c = SNDK_EIGHT(1), d = SNDK_EIGHT(2);
		int16x8x4_t p;
		p.val[0] = vshlq_n_s16(b, 8);
		p.val[1] = vmlaq_n_s16(vmlaq_n_s16(vmlaq_n_s16(vmulq_n_s16(b, 111), a, -9), c, 29), d, -3);
		p.val[2] = vshlq_n_s16(vsubq_s16(vmulq_n_s16(vaddq_s16(b, c), 9), vaddq_s16(a, d)), 3);
		p.val[3] = vmlaq_n_s16(vmlaq_n_s16(vmlaq_n_s16(vmulq_n_s16(c, 111), a, -3), b, 29), d, -9);
		p.val[1] = vqaddq_s16(p.val[1], p.val[1]);
		p.val[2] = vqaddq_s16(p.val[2], p.val[2]);
		p.val[3] = vqaddq_s16(p.val[3], p.val[3]);
		vst4q_s16(out + k * 4, p);
#undef SNDK_EIGHT
	    }
#endif
	    for (; (k + 1) * 4 <= inside; k++) {
		const int a = src[k - 1] - 128, b = src[k] - 128;
		const int c = src[k + 1] - 128, d = src[k + 2] - 128;
		const int p1 = (111 * b - 9 * a + 29 * c - 3 * d) * 2;
		const int p2 = (9 * (b + c) - a - d) * 16;
		const int p3 = (29 * b - 3 * a + 111 * c - 9 * d) * 2;
		out[k * 4]     = (short)(b * 256);
		out[k * 4 + 1] = (short)(p1 > 32767 ? 32767 : p1 < -32768 ? -32768 : p1);
		out[k * 4 + 2] = (short)(p2 > 32767 ? 32767 : p2 < -32768 ? -32768 : p2);
		out[k * 4 + 3] = (short)(p3 > 32767 ? 32767 : p3 < -32768 ? -32768 : p3);
	    }
	    if (k * 4 > i) {
		i   = k * 4;
		pos = (uint64_t)k << 32;
	    }
	}
	if (width == 2) {
	    for (; i < inside; i++, pos += step) {
		const unsigned char *p = src + (size_t)(pos >> 32) * 2;
		out[i] = sndk_on_curve(SNDK_PLACE(pos), (short)(p[-2] | (p[-1] << 8)), SNDK_SRC16(p, 0),
				    SNDK_SRC16(p, 1), SNDK_SRC16(p, 2));
	    }
	} else {
	    for (; i < inside; i++, pos += step) {
		const unsigned char *p = src + (size_t)(pos >> 32);
		out[i] = sndk_on_curve(SNDK_PLACE(pos), (p[-1] - 128) * 256, SNDK_SRC8(p, 0),
				    SNDK_SRC8(p, 1), SNDK_SRC8(p, 2));
	    }
	}
    }
    /* The last ones, and what may be asked for past them */
    for (; i < n; i++, pos += step) {
	const int64_t k = (int64_t)(pos >> 32);
	if (k >= count)
	    break;
	out[i] = sndk_on_curve(SNDK_PLACE(pos), sndk_file(src, width, count, after, beyond, k - 1),
			    sndk_file(src, width, count, after, beyond, k),
			    sndk_file(src, width, count, after, beyond, k + 1),
			    sndk_file(src, width, count, after, beyond, k + 2));
    }
    for (; i < n; i++)
	out[i] = (short)after;
    return sndk_largest(out, n);
}

#endif /* SNDK_LOADER */

#if defined(SND_SMALL_HEAP)
/* Samples `start` to `start + n - 1` of the `length` that a file's come to
 * at the output rate, and nothing past them.  They are made each frame
 * (SND_SMALL_HEAP), so each is drawn straight between its two neighbours
 * in the file and not on sndk_resample's curve.  `both` is how many of the
 * samples have both of them there. */
static void
sndk_window(const unsigned char *src, int width, int count, int after,
	    uint64_t step, int both, int length, int start, short *out, int n)
{
    uint64_t pos = (uint64_t)(unsigned)start * step;
    int i = 0, live = length - start, whole;

    if (live > n)
	live = n;
    whole = both - start;
    if (whole > live)
	whole = live;
    if (width == 2) {
	for (; i < whole; i++, pos += step) {
	    const size_t k = (size_t)(pos >> 32);
	    const int f = (int)(((uint32_t)pos) >> 17);
	    const int a = SNDK_SRC16(src, k), b = SNDK_SRC16(src, k + 1);
	    out[i] = (short)(a + (((b - a) * f) >> 15));
	}
    } else {
	for (; i < whole; i++, pos += step) {
	    const size_t k = (size_t)(pos >> 32);
	    const int f = (int)(((uint32_t)pos) >> 17);
	    const int a = src[k], b = src[k + 1];
	    out[i] = (short)((a - 128) * 256 + (((b - a) * f) >> 7));
	}
    }
    for (; i < live; i++, pos += step) {
	const uint32_t k = (uint32_t)(pos >> 32);
	const int f = (int)(((uint32_t)pos) >> 17);
	int a;
	if (k >= (uint32_t)count) {
	    out[i] = (short)after;
	    continue;
	}
	a = width == 2 ? SNDK_SRC16(src, k) : SNDK_SRC8(src, k);
	out[i] = (short)(a + (((after - a) * f) >> 15));
    }
    for (; i < n; i++)
	out[i] = 0;
}
#endif /* SND_SMALL_HEAP */

#if defined(SNDK_MIXER)
/* ------------------------------------------------------------------ */
/* Mixing: a voice into the bus                                         */
/* ------------------------------------------------------------------ */

/* What the vector loops work in.  A caller whose buffers have that much
 * room past their end can round a length up to it, and the loop is then
 * whole steps with nothing left over to do one at a time. */
#if defined(SNDK_SSE2) || defined(SNDK_NEON)
#define SNDK_PAD 16
#else
#define SNDK_PAD 1
#endif
#define SNDK_ROUND(n) (((n) + SNDK_PAD - 1) & ~(SNDK_PAD - 1))

/* Asks for the memory at p to be on its way.  A frame's sound is mixed
 * with nothing of it in the cache, and what takes the time is fetching
 * a voice's samples a line at a time as the loop gets to them; asked for
 * together and ahead, the lines come in side by side. */
#if defined(__GNUC__) || defined(__clang__)
#define SNDK_FETCH(p) __builtin_prefetch((p), 0, 3)
#elif defined(SNDK_SSE2)
#define SNDK_FETCH(p) _mm_prefetch((const char *)(p), _MM_HINT_T0)
#else
#define SNDK_FETCH(p) ((void)0)
#endif

/* Where the vector loops want the bus: l and r as far into a 16 byte
 * line as each other.  How many values then stand before the next line
 * (-1 where they are not, or are not whole ints: no vector loop). */
#define SNDK_HEAD(l, r) \
    ((((size_t)(l) ^ (size_t)(r)) & 15) || ((size_t)(l) & 3) ? -1 \
     : (int)(((16 - ((size_t)(l) & 15)) & 15) >> 2))

/* l[i] += s[i] * vl and r[i] += s[i] * vr for n samples; the gains fit
 * 16 bits with their sign. */
static void
sndk_mac_plain(const short *s, int n, int *l, int *r, int vl, int vr)
{
    int i;
    for (i = 0; i < n; i++) {
	l[i] += s[i] * vl;
	r[i] += s[i] * vr;
    }
}

#if defined(SNDK_SSE2)
/* A sample beside a zero, times a gain beside a zero, is one 32 bit
 * product from PMADDWD: four of them an instruction, and added to the
 * bus where it lies. */
#define SNDK_MAC8(o) do { \
    const __m128i x_ = _mm_loadu_si128((const __m128i *)(s + (o))); \
    const __m128i a_ = _mm_unpacklo_epi16(x_, zero); \
    const __m128i b_ = _mm_unpackhi_epi16(x_, zero); \
    _mm_store_si128((__m128i *)(l + (o)), _mm_add_epi32(_mm_madd_epi16(a_, gl), \
		_mm_load_si128((const __m128i *)(l + (o))))); \
    _mm_store_si128((__m128i *)(r + (o)), _mm_add_epi32(_mm_madd_epi16(a_, gr), \
		_mm_load_si128((const __m128i *)(r + (o))))); \
    _mm_store_si128((__m128i *)(l + (o) + 4), _mm_add_epi32(_mm_madd_epi16(b_, gl), \
		_mm_load_si128((const __m128i *)(l + (o) + 4)))); \
    _mm_store_si128((__m128i *)(r + (o) + 4), _mm_add_epi32(_mm_madd_epi16(b_, gr), \
		_mm_load_si128((const __m128i *)(r + (o) + 4)))); \
} while (0)
#endif

static void
sndk_mac(const short *s, int n, int *l, int *r, int vl, int vr)
{
#if defined(SNDK_SSE2)
    const int head = SNDK_HEAD(l, r);
    if (head >= 0 && n >= head + 8) {
	const __m128i zero = _mm_setzero_si128();
	const __m128i gl   = _mm_set1_epi32(vl);
	const __m128i gr   = _mm_set1_epi32(vr);
	if (head) {
	    sndk_mac_plain(s, head, l, r, vl, vr);
	    s += head; l += head; r += head; n -= head;
	}
	for (; n >= 16; n -= 16, s += 16, l += 16, r += 16) {
	    SNDK_MAC8(0);
	    SNDK_MAC8(8);
	}
	if (n >= 8) {
	    SNDK_MAC8(0);
	    n -= 8; s += 8; l += 8; r += 8;
	}
	if (n >= 4) {
	    const __m128i a = _mm_unpacklo_epi16(
		    _mm_loadl_epi64((const __m128i *)s), zero);
	    _mm_store_si128((__m128i *)l, _mm_add_epi32(_mm_madd_epi16(a, gl),
			_mm_load_si128((const __m128i *)l)));
	    _mm_store_si128((__m128i *)r, _mm_add_epi32(_mm_madd_epi16(a, gr),
			_mm_load_si128((const __m128i *)r)));
	    n -= 4; s += 4; l += 4; r += 4;
	}
    }
#elif defined(SNDK_NEON)
    const int16x4_t gl = vdup_n_s16((short)vl);
    const int16x4_t gr = vdup_n_s16((short)vr);
    for (; n >= 8; n -= 8, s += 8, l += 8, r += 8) {
	const int16x8_t x = vld1q_s16(s);
	const int16x4_t a = vget_low_s16(x), b = vget_high_s16(x);
	vst1q_s32(l,     vmlal_s16(vld1q_s32(l),     a, gl));
	vst1q_s32(l + 4, vmlal_s16(vld1q_s32(l + 4), b, gl));
	vst1q_s32(r,     vmlal_s16(vld1q_s32(r),     a, gr));
	vst1q_s32(r + 4, vmlal_s16(vld1q_s32(r + 4), b, gr));
    }
#endif
    sndk_mac_plain(s, n, l, r, vl, vr);
}

/* The same with the gains moving, a step every SNDK_RAMP samples: the
 * samples from i * SNDK_RAMP on are taken at gain (al + i * dl) >> 16 and
 * (ar + i * dr) >> 16.  (A gain is a whole number, so one that moves
 * across a frame moves in steps however often it is worked out; sixteen
 * samples are a third of a millisecond.)  The gains stay within 0 and
 * 32767 all the way. */
#define SNDK_RAMP 16

static void
sndk_mac_ramp_plain(const short *s, int n, int *l, int *r,
		    int al, int ar, int dl, int dr)
{
    int i;
    for (i = 0; i < n; i++) {
	if (i && !(i & (SNDK_RAMP - 1))) {
	    al += dl;
	    ar += dr;
	}
	l[i] += s[i] * (al >> 16);
	r[i] += s[i] * (ar >> 16);
    }
}

static void
sndk_mac_ramp(const short *s, int n, int *l, int *r,
	      int al, int ar, int dl, int dr)
{
#if defined(SNDK_SSE2)
    if (SNDK_HEAD(l, r) == 0) {
	const __m128i zero = _mm_setzero_si128();
	const __m128i sl = _mm_set1_epi32(dl), sr = _mm_set1_epi32(dr);
	__m128i xl = _mm_set1_epi32(al), xr = _mm_set1_epi32(ar);
	for (; n >= 16; n -= 16, s += 16, l += 16, r += 16) {
	    const __m128i gl = _mm_srli_epi32(xl, 16);
	    const __m128i gr = _mm_srli_epi32(xr, 16);
	    SNDK_MAC8(0);
	    SNDK_MAC8(8);
	    xl = _mm_add_epi32(xl, sl);
	    xr = _mm_add_epi32(xr, sr);
	    al += dl;
	    ar += dr;
	}
    }
#elif defined(SNDK_NEON)
    for (; n >= 16; n -= 16, s += 16, l += 16, r += 16) {
	const int16x4_t gl = vdup_n_s16((short)(al >> 16));
	const int16x4_t gr = vdup_n_s16((short)(ar >> 16));
	const int16x8_t x = vld1q_s16(s), y = vld1q_s16(s + 8);
	vst1q_s32(l,      vmlal_s16(vld1q_s32(l),      vget_low_s16(x),  gl));
	vst1q_s32(l + 4,  vmlal_s16(vld1q_s32(l + 4),  vget_high_s16(x), gl));
	vst1q_s32(l + 8,  vmlal_s16(vld1q_s32(l + 8),  vget_low_s16(y),  gl));
	vst1q_s32(l + 12, vmlal_s16(vld1q_s32(l + 12), vget_high_s16(y), gl));
	vst1q_s32(r,      vmlal_s16(vld1q_s32(r),      vget_low_s16(x),  gr));
	vst1q_s32(r + 4,  vmlal_s16(vld1q_s32(r + 4),  vget_high_s16(x), gr));
	vst1q_s32(r + 8,  vmlal_s16(vld1q_s32(r + 8),  vget_low_s16(y),  gr));
	vst1q_s32(r + 12, vmlal_s16(vld1q_s32(r + 12), vget_high_s16(y), gr));
	al += dl;
	ar += dr;
    }
#endif
    sndk_mac_ramp_plain(s, n, l, r, al, ar, dl, dr);
}

/* n values of the bus to nothing */
static void
sndk_zero(int *p, int n)
{
    int i = 0;
#if defined(SNDK_SSE2)
    const __m128i zero = _mm_setzero_si128();
    for (; i + 8 <= n; i += 8) {
	_mm_storeu_si128((__m128i *)(p + i), zero);
	_mm_storeu_si128((__m128i *)(p + i + 4), zero);
    }
#elif defined(SNDK_NEON)
    const int32x4_t zero = vdupq_n_s32(0);
    for (; i + 8 <= n; i += 8) {
	vst1q_s32(p + i, zero);
	vst1q_s32(p + i + 4, zero);
    }
#endif
    for (; i < n; i++)
	p[i] = 0;
}

/* ------------------------------------------------------------------ */
/* The output pass                                                      */
/* ------------------------------------------------------------------ */

/* Noise to round with: SNDK_DITHER values, each the difference of two
 * uniform numbers under SNDK_UNITY (so between -1 and 1 output steps,
 * triangular) plus the half step that makes the shift round.  Read in
 * short runs from places of the caller's choosing, so what repeats is not
 * heard; small, so that it is at hand in the cache. */
#define SNDK_DITHER 512

static void
sndk_dither_fill(int *table, float *ftable)
{
    unsigned x = 0x9E3779B9u;
    int i;
    for (i = 0; i < SNDK_DITHER; i++) {
	int a, b;
	x ^= x << 13; x ^= x >> 17; x ^= x << 5;
	a  = (int)(x & (SNDK_UNITY - 1));
	b  = (int)((x >> 16) & (SNDK_UNITY - 1));
	table[i]  = a - b + SNDK_UNITY / 2;
	/* (for sndk_f_to_s16: in output steps, and 32768 up) */
	ftable[i] = (float)table[i] * (1.0f / (float)SNDK_UNITY) + 32768.0f;
    }
}

/* The bus as 16 bit output, left and right in turn: each value plus its
 * noise, shifted down, and held at full scale.  dither has n values to
 * read for each side, the right side's starting SNDK_DITHER / 2 on.
 * Returns the largest magnitude written (32768 at most). */
static int
sndk_out16_plain(const int *l, const int *r, int n, short *out,
		 const int *dither)
{
    int i, lo = 0, hi = 0;
    for (i = 0; i < n; i++) {
	int a = (l[i] + dither[i]) >> SNDK_UNITY_BITS;
	int b = (r[i] + dither[i + SNDK_DITHER / 2]) >> SNDK_UNITY_BITS;
	a = a > 32767 ? 32767 : a < -32768 ? -32768 : a;
	b = b > 32767 ? 32767 : b < -32768 ? -32768 : b;
	out[i * 2]     = (short)a;
	out[i * 2 + 1] = (short)b;
	if (a > hi) hi = a;
	if (a < lo) lo = a;
	if (b > hi) hi = b;
	if (b < lo) lo = b;
    }
    return hi > -lo ? hi : -lo;
}

static int
sndk_out16(const int *l, const int *r, int n, short *out, const int *dither)
{
    int peak = 0, p;
#if defined(SNDK_SSE2)
    const int head = SNDK_HEAD(l, r);
    if (head >= 0 && n >= head + 8) {
	__m128i mx = _mm_setzero_si128(), mn = _mm_setzero_si128();
	short t[8];
	int k;
	if (head) {
	    peak = sndk_out16_plain(l, r, head, out, dither);
	    l += head; r += head; out += head * 2; dither += head; n -= head;
	}
	for (; n >= 8; n -= 8, l += 8, r += 8, out += 16, dither += 8) {
	    __m128i a0 = _mm_add_epi32(_mm_loadu_si128((const __m128i *)dither),
				       _mm_load_si128((const __m128i *)l));
	    __m128i a1 = _mm_add_epi32(_mm_loadu_si128((const __m128i *)(dither + 4)),
				       _mm_load_si128((const __m128i *)(l + 4)));
	    __m128i b0 = _mm_add_epi32(_mm_loadu_si128((const __m128i *)(dither + SNDK_DITHER / 2)),
				       _mm_load_si128((const __m128i *)r));
	    __m128i b1 = _mm_add_epi32(_mm_loadu_si128((const __m128i *)(dither + SNDK_DITHER / 2 + 4)),
				       _mm_load_si128((const __m128i *)(r + 4)));
	    a0 = _mm_packs_epi32(_mm_srai_epi32(a0, SNDK_UNITY_BITS),
				 _mm_srai_epi32(a1, SNDK_UNITY_BITS));
	    b0 = _mm_packs_epi32(_mm_srai_epi32(b0, SNDK_UNITY_BITS),
				 _mm_srai_epi32(b1, SNDK_UNITY_BITS));
	    mx = _mm_max_epi16(mx, _mm_max_epi16(a0, b0));
	    mn = _mm_min_epi16(mn, _mm_min_epi16(a0, b0));
	    _mm_storeu_si128((__m128i *)out,       _mm_unpacklo_epi16(a0, b0));
	    _mm_storeu_si128((__m128i *)(out + 8), _mm_unpackhi_epi16(a0, b0));
	}
	_mm_storeu_si128((__m128i *)t, mx);
	for (k = 0; k < 8; k++)
	    if (t[k] > peak)
		peak = t[k];
	_mm_storeu_si128((__m128i *)t, mn);
	for (k = 0; k < 8; k++)
	    if (-t[k] > peak)
		peak = -t[k];
    }
#elif defined(SNDK_NEON)
    int16x8_t mx = vdupq_n_s16(0), mn = vdupq_n_s16(0);
    short t[8];
    int k;
    for (; n >= 8; n -= 8, l += 8, r += 8, out += 16, dither += 8) {
	int16x8x2_t o;
	o.val[0] = vcombine_s16(
		vqshrn_n_s32(vaddq_s32(vld1q_s32(l), vld1q_s32(dither)), SNDK_UNITY_BITS),
		vqshrn_n_s32(vaddq_s32(vld1q_s32(l + 4), vld1q_s32(dither + 4)), SNDK_UNITY_BITS));
	o.val[1] = vcombine_s16(
		vqshrn_n_s32(vaddq_s32(vld1q_s32(r), vld1q_s32(dither + SNDK_DITHER / 2)), SNDK_UNITY_BITS),
		vqshrn_n_s32(vaddq_s32(vld1q_s32(r + 4), vld1q_s32(dither + SNDK_DITHER / 2 + 4)), SNDK_UNITY_BITS));
	mx = vmaxq_s16(mx, vmaxq_s16(o.val[0], o.val[1]));
	mn = vminq_s16(mn, vminq_s16(o.val[0], o.val[1]));
	vst2q_s16(out, o);
    }
    vst1q_s16(t, mx);
    for (k = 0; k < 8; k++)
	if (t[k] > peak)
	    peak = t[k];
    vst1q_s16(t, mn);
    for (k = 0; k < 8; k++)
	if (-t[k] > peak)
	    peak = -t[k];
#endif
    p = sndk_out16_plain(l, r, n, out, dither);
    return p > peak ? p : peak;
}

/* The bus as 16 bit output under a gain that moves: k is the gain times
 * 32768 (the gain is 1 or under), and dk is added to it every four
 * frames.  The noise is from the float table, as sndk_f_to_s16 takes it.
 * Returns the largest magnitude there was before the gain, full scale
 * being 1. */
static float
sndk_out16_gain_plain(const int *l, const int *r, int n, short *out,
		      const float *dither, float k, float dk)
{
    const float full = 1.0f / SNDK_BUS_FULL;
    float peak = 0.0f;
    int i;
    for (i = 0; i < n; i++) {
	const float a = (float)l[i] * full, b = (float)r[i] * full;
	float x, y;
	if (i && !(i & 3))
	    k += dk;
	x = a * k + dither[i * 2];
	y = b * k + dither[i * 2 + 1];
	if (a > peak) peak = a; else if (-a > peak) peak = -a;
	if (b > peak) peak = b; else if (-b > peak) peak = -b;
	if (!(x > 0.0f)) x = 0.0f; else if (x > 65535.0f) x = 65535.0f;
	if (!(y > 0.0f)) y = 0.0f; else if (y > 65535.0f) y = 65535.0f;
	out[i * 2]     = (short)((int)x - 32768);
	out[i * 2 + 1] = (short)((int)y - 32768);
    }
    return peak;
}

static float
sndk_out16_gain(const int *l, const int *r, int n, short *out,
		const float *dither, float k, float dk)
{
    float peak = 0.0f, t;
    int i = 0;
#if defined(SNDK_SSE2)
    if (n >= 4) {
	const __m128  sign = _mm_set1_ps(-0.0f), full = _mm_set1_ps(1.0f / SNDK_BUS_FULL);
	const __m128  limit  = _mm_set1_ps(65535.0f), zero = _mm_setzero_ps();
	const __m128i back = _mm_set1_epi32(32768);
	const __m128  step = _mm_set1_ps(dk);
	__m128 m = _mm_setzero_ps(), kv = _mm_set1_ps(k);
	float q[4];
	for (; i + 4 <= n; i += 4, kv = _mm_add_ps(kv, step)) {
	    const __m128 a = _mm_mul_ps(_mm_cvtepi32_ps(
			_mm_loadu_si128((const __m128i *)(l + i))), full);
	    const __m128 b = _mm_mul_ps(_mm_cvtepi32_ps(
			_mm_loadu_si128((const __m128i *)(r + i))), full);
	    const __m128 ak = _mm_mul_ps(a, kv), bk = _mm_mul_ps(b, kv);
	    __m128 x = _mm_add_ps(_mm_unpacklo_ps(ak, bk), _mm_loadu_ps(dither + i * 2));
	    __m128 y = _mm_add_ps(_mm_unpackhi_ps(ak, bk), _mm_loadu_ps(dither + i * 2 + 4));
	    m = _mm_max_ps(m, _mm_max_ps(_mm_andnot_ps(sign, a), _mm_andnot_ps(sign, b)));
	    x = _mm_min_ps(_mm_max_ps(x, zero), limit);
	    y = _mm_min_ps(_mm_max_ps(y, zero), limit);
	    _mm_storeu_si128((__m128i *)(out + i * 2), _mm_packs_epi32(
			_mm_sub_epi32(_mm_cvttps_epi32(x), back),
			_mm_sub_epi32(_mm_cvttps_epi32(y), back)));
	}
	_mm_storeu_ps(q, m);
	peak = q[0];
	if (q[1] > peak) peak = q[1];
	if (q[2] > peak) peak = q[2];
	if (q[3] > peak) peak = q[3];
	_mm_store_ss(&k, kv);
    }
#elif defined(SNDK_NEON)
    if (n >= 4) {
	const float32x4_t full = vdupq_n_f32(1.0f / SNDK_BUS_FULL);
	const float32x4_t limit  = vdupq_n_f32(65535.0f), zero = vdupq_n_f32(0.0f);
	const int32x4_t   back = vdupq_n_s32(32768);
	float32x4_t m = vdupq_n_f32(0.0f);
	float q[4];
	for (; i + 4 <= n; i += 4, k += dk) {
	    const float32x4_t kv = vdupq_n_f32(k);
	    const float32x4_t a = vmulq_f32(vcvtq_f32_s32(vld1q_s32(l + i)), full);
	    const float32x4_t b = vmulq_f32(vcvtq_f32_s32(vld1q_s32(r + i)), full);
	    const float32x4x2_t z = vzipq_f32(vmulq_f32(a, kv), vmulq_f32(b, kv));
	    float32x4_t x = vaddq_f32(z.val[0], vld1q_f32(dither + i * 2));
	    float32x4_t y = vaddq_f32(z.val[1], vld1q_f32(dither + i * 2 + 4));
	    m = vmaxq_f32(m, vmaxq_f32(vabsq_f32(a), vabsq_f32(b)));
	    x = vminq_f32(vbslq_f32(vcgtq_f32(x, zero), x, zero), limit);
	    y = vminq_f32(vbslq_f32(vcgtq_f32(y, zero), y, zero), limit);
	    vst1q_s16(out + i * 2, vcombine_s16(
			vmovn_s32(vsubq_s32(vcvtq_s32_f32(x), back)),
			vmovn_s32(vsubq_s32(vcvtq_s32_f32(y), back))));
	}
	vst1q_f32(q, m);
	peak = q[0];
	if (q[1] > peak) peak = q[1];
	if (q[2] > peak) peak = q[2];
	if (q[3] > peak) peak = q[3];
    }
#endif
    t = sndk_out16_gain_plain(l + i, r + i, n - i, out + i * 2, dither + i * 2,
			      k, dk);
    return t > peak ? t : peak;
}

/* The bus as floats, left and right in turn, each value times g (the
 * bus's full scale is SNDK_BUS_FULL).  Returns the largest magnitude
 * written. */
static float
sndk_outf_plain(const int *l, const int *r, int n, float *out, float g)
{
    float peak = 0.0f;
    int i;
    for (i = 0; i < n; i++) {
	const float a = (float)l[i] * g, b = (float)r[i] * g;
	out[i * 2]     = a;
	out[i * 2 + 1] = b;
	if (a > peak) peak = a; else if (-a > peak) peak = -a;
	if (b > peak) peak = b; else if (-b > peak) peak = -b;
    }
    return peak;
}

static float
sndk_outf(const int *l, const int *r, int n, float *out, float g)
{
    float peak = 0.0f, t;
#if defined(SNDK_SSE2)
    const int head = SNDK_HEAD(l, r);
    if (head >= 0 && n >= head + 4) {
	const __m128 sign = _mm_set1_ps(-0.0f), k = _mm_set1_ps(g);
	__m128 m;
	float q[4];
	if (head) {
	    peak = sndk_outf_plain(l, r, head, out, g);
	    l += head; r += head; out += head * 2; n -= head;
	}
	m = _mm_set1_ps(peak);
	for (; n >= 4; n -= 4, l += 4, r += 4, out += 8) {
	    const __m128 a = _mm_mul_ps(_mm_cvtepi32_ps(
			_mm_load_si128((const __m128i *)l)), k);
	    const __m128 b = _mm_mul_ps(_mm_cvtepi32_ps(
			_mm_load_si128((const __m128i *)r)), k);
	    m = _mm_max_ps(m, _mm_max_ps(_mm_andnot_ps(sign, a), _mm_andnot_ps(sign, b)));
	    _mm_storeu_ps(out,     _mm_unpacklo_ps(a, b));
	    _mm_storeu_ps(out + 4, _mm_unpackhi_ps(a, b));
	}
	_mm_storeu_ps(q, m);
	peak = q[0];
	if (q[1] > peak) peak = q[1];
	if (q[2] > peak) peak = q[2];
	if (q[3] > peak) peak = q[3];
    }
#elif defined(SNDK_NEON)
    if (n >= 4) {
	const float32x4_t k = vdupq_n_f32(g);
	float32x4_t m = vdupq_n_f32(0.0f);
	float q[4];
	for (; n >= 4; n -= 4, l += 4, r += 4, out += 8) {
	    float32x4x2_t o;
	    o.val[0] = vmulq_f32(vcvtq_f32_s32(vld1q_s32(l)), k);
	    o.val[1] = vmulq_f32(vcvtq_f32_s32(vld1q_s32(r)), k);
	    m = vmaxq_f32(m, vmaxq_f32(vabsq_f32(o.val[0]), vabsq_f32(o.val[1])));
	    vst2q_f32(out, o);
	}
	vst1q_f32(q, m);
	peak = q[0];
	if (q[1] > peak) peak = q[1];
	if (q[2] > peak) peak = q[2];
	if (q[3] > peak) peak = q[3];
    }
#endif
    t = sndk_outf_plain(l, r, n, out, g);
    return t > peak ? t : peak;
}

/* The bus as floats under a gain that moves: k, and dk added to it every
 * four frames.  Returns the largest magnitude there was before the gain,
 * full scale being 1. */
static float
sndk_outf_gain_plain(const int *l, const int *r, int n, float *out,
		     float k, float dk)
{
    const float full = 1.0f / SNDK_BUS_FULL;
    float peak = 0.0f;
    int i;
    for (i = 0; i < n; i++) {
	const float a = (float)l[i] * full, b = (float)r[i] * full;
	if (i && !(i & 3))
	    k += dk;
	out[i * 2]     = a * k;
	out[i * 2 + 1] = b * k;
	if (a > peak) peak = a; else if (-a > peak) peak = -a;
	if (b > peak) peak = b; else if (-b > peak) peak = -b;
    }
    return peak;
}

static float
sndk_outf_gain(const int *l, const int *r, int n, float *out, float k, float dk)
{
    float peak = 0.0f, t;
    int i = 0;
#if defined(SNDK_SSE2)
    if (n >= 4) {
	const __m128 sign = _mm_set1_ps(-0.0f), full = _mm_set1_ps(1.0f / SNDK_BUS_FULL);
	const __m128 step = _mm_set1_ps(dk);
	__m128 m = _mm_setzero_ps(), kv = _mm_set1_ps(k);
	float q[4];
	for (; i + 4 <= n; i += 4, kv = _mm_add_ps(kv, step)) {
	    const __m128 a = _mm_mul_ps(_mm_cvtepi32_ps(
			_mm_loadu_si128((const __m128i *)(l + i))), full);
	    const __m128 b = _mm_mul_ps(_mm_cvtepi32_ps(
			_mm_loadu_si128((const __m128i *)(r + i))), full);
	    const __m128 ak = _mm_mul_ps(a, kv), bk = _mm_mul_ps(b, kv);
	    m = _mm_max_ps(m, _mm_max_ps(_mm_andnot_ps(sign, a), _mm_andnot_ps(sign, b)));
	    _mm_storeu_ps(out + i * 2,     _mm_unpacklo_ps(ak, bk));
	    _mm_storeu_ps(out + i * 2 + 4, _mm_unpackhi_ps(ak, bk));
	}
	_mm_storeu_ps(q, m);
	peak = q[0];
	if (q[1] > peak) peak = q[1];
	if (q[2] > peak) peak = q[2];
	if (q[3] > peak) peak = q[3];
	_mm_store_ss(&k, kv);
    }
#elif defined(SNDK_NEON)
    if (n >= 4) {
	const float32x4_t full = vdupq_n_f32(1.0f / SNDK_BUS_FULL);
	float32x4_t m = vdupq_n_f32(0.0f);
	float q[4];
	for (; i + 4 <= n; i += 4, k += dk) {
	    const float32x4_t kv = vdupq_n_f32(k);
	    const float32x4_t a = vmulq_f32(vcvtq_f32_s32(vld1q_s32(l + i)), full);
	    const float32x4_t b = vmulq_f32(vcvtq_f32_s32(vld1q_s32(r + i)), full);
	    float32x4x2_t o;
	    o.val[0] = vmulq_f32(a, kv);
	    o.val[1] = vmulq_f32(b, kv);
	    m = vmaxq_f32(m, vmaxq_f32(vabsq_f32(a), vabsq_f32(b)));
	    vst2q_f32(out + i * 2, o);
	}
	vst1q_f32(q, m);
	peak = q[0];
	if (q[1] > peak) peak = q[1];
	if (q[2] > peak) peak = q[2];
	if (q[3] > peak) peak = q[3];
    }
#endif
    t = sndk_outf_gain_plain(l + i, r + i, n - i, out + i * 2, k, dk);
    return t > peak ? t : peak;
}

/* The largest magnitude among n floats; a NaN among them comes back as
 * a NaN (the vector maximum alone would lose it). */
static float
sndk_peak(const float *p, int n)
{
    float peak = 0.0f;
    int i = 0;
#if defined(SNDK_SSE2)
    if (n >= 4) {
	const __m128 sign = _mm_set1_ps(-0.0f);
	__m128 m = _mm_setzero_ps(), bad = _mm_setzero_ps();
	float t[4];
	for (; i + 4 <= n; i += 4) {
	    __m128 x = _mm_loadu_ps(p + i);
	    bad = _mm_or_ps(bad, _mm_cmpunord_ps(x, x));
	    m   = _mm_max_ps(m, _mm_andnot_ps(sign, x));
	}
	if (_mm_movemask_ps(bad))
	    return (float)sqrt(-1.0);
	_mm_storeu_ps(t, m);
	peak = t[0];
	if (t[1] > peak) peak = t[1];
	if (t[2] > peak) peak = t[2];
	if (t[3] > peak) peak = t[3];
    }
#elif defined(SNDK_NEON)
    if (n >= 4) {
	float32x4_t m = vdupq_n_f32(0.0f);
	uint32x4_t ok = vdupq_n_u32(0xFFFFFFFFu);
	uint32_t okw[4];
	float t[4];
	for (; i + 4 <= n; i += 4) {
	    float32x4_t x = vld1q_f32(p + i);
	    ok = vandq_u32(ok, vceqq_f32(x, x));
	    m  = vmaxq_f32(m, vabsq_f32(x));
	}
	vst1q_u32(okw, ok);
	if ((okw[0] & okw[1] & okw[2] & okw[3]) != 0xFFFFFFFFu)
	    return (float)sqrt(-1.0);
	vst1q_f32(t, m);
	peak = t[0];
	if (t[1] > peak) peak = t[1];
	if (t[2] > peak) peak = t[2];
	if (t[3] > peak) peak = t[3];
    }
#endif
    for (; i < n; i++) {
	float a = p[i] < 0.0f ? -p[i] : p[i];
	if (p[i] != p[i])
	    return p[i];
	if (a > peak)
	    peak = a;
    }
    return peak;
}

/* The largest magnitude in each block of four frames (eight floats) of
 * `blocks` whole blocks. */
static void
sndk_block_peaks(const float *p, int blocks, float *peaks)
{
    int b = 0;
#if defined(SNDK_SSE2)
    const __m128 sign = _mm_set1_ps(-0.0f);
    for (; b < blocks; b++) {
	__m128 m = _mm_max_ps(_mm_andnot_ps(sign, _mm_loadu_ps(p + b * 8)),
			      _mm_andnot_ps(sign, _mm_loadu_ps(p + b * 8 + 4)));
	m = _mm_max_ps(m, _mm_movehl_ps(m, m));
	m = _mm_max_ss(m, _mm_shuffle_ps(m, m, 1));
	_mm_store_ss(peaks + b, m);
    }
#else
    for (; b < blocks; b++) {
	float m = 0.0f;
	int i;
	for (i = 0; i < 8; i++) {
	    float a = p[b * 8 + i] < 0.0f ? -p[b * 8 + i] : p[b * 8 + i];
	    if (a > m)
		m = a;
	}
	peaks[b] = m;
    }
#endif
}

/* Block b of four frames times a gain that goes from g[b] to e[b]
 * across it (reaching e[b] with the frame after its last), for `blocks`
 * whole blocks. */
static void
sndk_gain_blocks(float *p, int blocks, const float *g, const float *e)
{
    int b = 0;
#if defined(SNDK_SSE2)
    const __m128 w0 = _mm_setr_ps(0.0f, 0.0f, 0.25f, 0.25f);
    const __m128 w1 = _mm_setr_ps(0.5f, 0.5f, 0.75f, 0.75f);
    for (; b < blocks; b++) {
	const __m128 a = _mm_set1_ps(g[b]);
	const __m128 d = _mm_set1_ps(e[b] - g[b]);
	_mm_storeu_ps(p + b * 8, _mm_mul_ps(_mm_loadu_ps(p + b * 8),
		    _mm_add_ps(a, _mm_mul_ps(d, w0))));
	_mm_storeu_ps(p + b * 8 + 4, _mm_mul_ps(_mm_loadu_ps(p + b * 8 + 4),
		    _mm_add_ps(a, _mm_mul_ps(d, w1))));
    }
#else
    for (; b < blocks; b++) {
	const float a = g[b], d = e[b] - g[b];
	int k;
	for (k = 0; k < 4; k++) {
	    const float gk = a + d * (0.25f * (float)k);
	    p[b * 8 + k * 2]     *= gk;
	    p[b * 8 + k * 2 + 1] *= gk;
	}
    }
#endif
}

/* n floats, the pair i times (g + i * dg) */
static void
sndk_ramp(float *p, int frames, float g, float dg)
{
    int i;
    for (i = 0; i < frames; i++) {
	const float k = g + (float)i * dg;
	p[i * 2]     *= k;
	p[i * 2 + 1] *= k;
    }
}

/* Floats (full scale at 1) as 16 bit output: each times 32768 plus its
 * noise, rounded down and held at full scale.  dither has n values, from
 * sndk_dither_fill's float table. */
static void
sndk_f_to_s16_plain(const float *in, short *out, int n, const float *dither)
{
    int i;
    for (i = 0; i < n; i++) {
	float v = in[i] * 32768.0f + dither[i];
	if (!(v > 0.0f))
	    v = 0.0f;		/* (a NaN too) */
	else if (v > 65535.0f)
	    v = 65535.0f;
	out[i] = (short)((int)v - 32768);
    }
}

static void
sndk_f_to_s16(const float *in, short *out, int n, const float *dither)
{
    int i = 0;
#if defined(SNDK_SSE2)
    const __m128  scale = _mm_set1_ps(32768.0f);
    const __m128  limit   = _mm_set1_ps(65535.0f), zero = _mm_setzero_ps();
    const __m128i back  = _mm_set1_epi32(32768);
    for (; i + 8 <= n; i += 8) {
	__m128 v0 = _mm_add_ps(_mm_mul_ps(_mm_loadu_ps(in + i), scale),
			       _mm_loadu_ps(dither + i));
	__m128 v1 = _mm_add_ps(_mm_mul_ps(_mm_loadu_ps(in + i + 4), scale),
			       _mm_loadu_ps(dither + i + 4));
	/* (max first: it gives its second operand for a NaN) */
	v0 = _mm_min_ps(_mm_max_ps(v0, zero), limit);
	v1 = _mm_min_ps(_mm_max_ps(v1, zero), limit);
	_mm_storeu_si128((__m128i *)(out + i), _mm_packs_epi32(
		    _mm_sub_epi32(_mm_cvttps_epi32(v0), back),
		    _mm_sub_epi32(_mm_cvttps_epi32(v1), back)));
    }
#elif defined(SNDK_NEON)
    const float32x4_t scale = vdupq_n_f32(32768.0f);
    const float32x4_t limit   = vdupq_n_f32(65535.0f), zero = vdupq_n_f32(0.0f);
    const int32x4_t   back  = vdupq_n_s32(32768);
    for (; i + 8 <= n; i += 8) {
	float32x4_t v0 = vaddq_f32(vmulq_f32(vld1q_f32(in + i), scale), vld1q_f32(dither + i));
	float32x4_t v1 = vaddq_f32(vmulq_f32(vld1q_f32(in + i + 4), scale), vld1q_f32(dither + i + 4));
	/* (a NaN compares false and takes zero) */
	v0 = vminq_f32(vbslq_f32(vcgtq_f32(v0, zero), v0, zero), limit);
	v1 = vminq_f32(vbslq_f32(vcgtq_f32(v1, zero), v1, zero), limit);
	vst1q_s16(out + i, vcombine_s16(
		    vmovn_s32(vsubq_s32(vcvtq_s32_f32(v0), back)),
		    vmovn_s32(vsubq_s32(vcvtq_s32_f32(v1), back))));
    }
#endif
    sndk_f_to_s16_plain(in + i, out + i, n - i, dither + i);
}

#endif /* SNDK_MIXER */

#endif /* SND_KERNEL_H */
