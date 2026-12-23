/* snd_kernel.h -- the sound mixer's inner loops
 *
 * Reads a sound's samples where its file has them (unsigned 8 bit, or
 * signed 16 bit with the low byte first), resamples them by linear
 * interpolation at a 32.32 fixed point step and adds them to a stereo
 * float buffer with gains that move by a fixed amount each frame.
 *
 * Included by snd_main.c, and by tools/snd_kernel_test.c, which checks
 * the vector loops against the plain one.  Nothing here knows about
 * the engine.
 */

#ifndef SND_KERNEL_H
#define SND_KERNEL_H

#include <stddef.h>
#include <math.h>

#if !defined(SND_KERNEL_NO_SIMD)
#if defined(__SSE2__) || defined(_M_X64) || (defined(_M_IX86_FP) && _M_IX86_FP >= 2)
#include <emmintrin.h>
#define SNDK_SIMD 1
typedef __m128 sndk_v4;
#define SNDK_SET1(x)          _mm_set1_ps(x)
#define SNDK_SETR(a, b, c, d) _mm_setr_ps(a, b, c, d)
#define SNDK_ADD(a, b)        _mm_add_ps(a, b)
#define SNDK_SUB(a, b)        _mm_sub_ps(a, b)
#define SNDK_MUL(a, b)        _mm_mul_ps(a, b)
#define SNDK_LOAD(p)          _mm_loadu_ps(p)
#define SNDK_STORE(p, v)      _mm_storeu_ps(p, v)
#define SNDK_ZIPLO(a, b)      _mm_unpacklo_ps(a, b)
#define SNDK_ZIPHI(a, b)      _mm_unpackhi_ps(a, b)
#define SNDK_SSE2 1
#elif defined(__ARM_NEON) || defined(__ARM_NEON__) || defined(_M_ARM64)
#include <arm_neon.h>
#define SNDK_SIMD 1
typedef float32x4_t sndk_v4;
static sndk_v4 sndk_setr(float a, float b, float c, float d)
{
    float t[4];
    t[0] = a; t[1] = b; t[2] = c; t[3] = d;
    return vld1q_f32(t);
}
#define SNDK_SET1(x)          vdupq_n_f32(x)
#define SNDK_SETR(a, b, c, d) sndk_setr(a, b, c, d)
#define SNDK_ADD(a, b)        vaddq_f32(a, b)
#define SNDK_SUB(a, b)        vsubq_f32(a, b)
#define SNDK_MUL(a, b)        vmulq_f32(a, b)
#define SNDK_LOAD(p)          vld1q_f32(p)
#define SNDK_STORE(p, v)      vst1q_f32(p, v)
#define SNDK_ZIPLO(a, b)      (vzipq_f32(a, b).val[0])
#define SNDK_ZIPHI(a, b)      (vzipq_f32(a, b).val[1])
#define SNDK_NEON 1
#endif
#endif /* !SND_KERNEL_NO_SIMD */

#define SNDK_S8(p, i)  ((int)(p)[i] - 128)
#define SNDK_S16(p, i) ((int)(short)((p)[(size_t)(i) * 2] | ((p)[(size_t)(i) * 2 + 1] << 8)))
/* The top 24 bits of a fraction: all a float holds. */
/* (the parameter is not called f: MSVC 2005 and 2010 would replace the f
 * of 1.0f with it as well) */
#define SNDK_FRAC(frac32) ((float)(int)((frac32) >> 8) * (1.0f / 16777216.0f))

/* Every loop below has this shape.  n output frames are read starting
 * at sample *pidx, fraction *pfrac; the caller sees to it that each of
 * them starts before the last sample, so that the sample to its right
 * exists.  The gains start at *pl, *pr and move by dl, dr a frame.
 * Position and gains are left where the next frame would take them, and
 * the value of the last sample mixed is returned. */

#define SNDK_PLAIN_LOOP(SAMPLE)						\
    uint32_t idx = *pidx, frac = *pfrac;				\
    float l = *pl, r = *pr, s = last;					\
    int i;								\
    for (i = 0; i < n; i++) {						\
	float a = (float)SAMPLE(pcm, idx);				\
	float b = (float)SAMPLE(pcm, idx + 1);				\
	uint32_t f = frac;						\
	s = a + (b - a) * SNDK_FRAC(f);					\
	out[i * 2]     += s * l;					\
	out[i * 2 + 1] += s * r;					\
	l += dl;							\
	r += dr;							\
	frac += step_f;							\
	idx  += step_i + (frac < f);					\
    }									\
    *pidx = idx; *pfrac = frac; *pl = l; *pr = r;			\
    return s

static float
sndk_plain8(const unsigned char *pcm, uint32_t *pidx, uint32_t *pfrac,
	    uint32_t step_i, uint32_t step_f, float *out, int n,
	    float *pl, float *pr, float dl, float dr, float last)
{
    SNDK_PLAIN_LOOP(SNDK_S8);
}

static float
sndk_plain16(const unsigned char *pcm, uint32_t *pidx, uint32_t *pfrac,
	     uint32_t step_i, uint32_t step_f, float *out, int n,
	     float *pl, float *pr, float dl, float dr, float last)
{
    SNDK_PLAIN_LOOP(SNDK_S16);
}

#ifdef SNDK_SIMD

/* Four frames at a time.  How the four sample pairs and their fractions
 * are put together depends on the step:
 *  - a quarter (11025 Hz in a 44100 Hz mix, what nearly every Quake
 *    sound is): the four frames lie in one sample, at fractions a
 *    quarter apart, and nothing is gathered at all;
 *  - a half: two frames to a sample;
 *  - anything else: each frame's pair is looked up by itself. */
#define SNDK_EMIT4(a, d, t)						\
    do {								\
	sndk_v4 o0, o1, vl_, vr_;					\
	vs  = SNDK_ADD(a, SNDK_MUL(d, t));				\
	vl_ = SNDK_MUL(vs, vl);						\
	vr_ = SNDK_MUL(vs, vr);						\
	o0  = SNDK_ADD(SNDK_LOAD(out + i * 2), SNDK_ZIPLO(vl_, vr_));	\
	o1  = SNDK_ADD(SNDK_LOAD(out + i * 2 + 4), SNDK_ZIPHI(vl_, vr_)); \
	SNDK_STORE(out + i * 2, o0);					\
	SNDK_STORE(out + i * 2 + 4, o1);				\
	vl = SNDK_ADD(vl, vdl);						\
	vr = SNDK_ADD(vr, vdr);						\
    } while (0)

#define SNDK_VECTOR_LOOP(SAMPLE, PLAIN)					\
    uint32_t idx = *pidx, frac = *pfrac;				\
    float l0 = *pl, r0 = *pr, tail[4];					\
    sndk_v4 vl, vr, vdl, vdr, vs;					\
    int i = 0, lead = 0;						\
									\
    /* Up to the first frame that starts a sample, for the two steps	\
     * that divide one evenly. */					\
    if (!step_i && (step_f == 0x40000000u || step_f == 0x80000000u))	\
	while (lead < n && frac >= step_f) {				\
	    last = PLAIN(pcm, &idx, &frac, step_i, step_f,		\
			 out + lead * 2, 1, &l0, &r0, dl, dr, last);	\
	    lead++;							\
	}								\
    out += lead * 2;							\
    n   -= lead;							\
    if (n >= 4) {							\
	vl  = SNDK_ADD(SNDK_SET1(l0), SNDK_MUL(SNDK_SET1(dl),		\
				SNDK_SETR(0.0f, 1.0f, 2.0f, 3.0f)));	\
	vr  = SNDK_ADD(SNDK_SET1(r0), SNDK_MUL(SNDK_SET1(dr),		\
				SNDK_SETR(0.0f, 1.0f, 2.0f, 3.0f)));	\
	vdl = SNDK_SET1(dl * 4.0f);					\
	vdr = SNDK_SET1(dr * 4.0f);					\
	vs  = SNDK_SET1(last);						\
	if (!step_i && step_f == 0x40000000u) {				\
	    float   p  = SNDK_FRAC(frac);				\
	    sndk_v4 vt = SNDK_SETR(p, p + 0.25f, p + 0.5f, p + 0.75f);	\
	    float   b  = (float)SAMPLE(pcm, idx);			\
	    for (; i + 4 <= n; i += 4) {				\
		float a = b;						\
		idx++;							\
		b = (float)SAMPLE(pcm, idx);				\
		SNDK_EMIT4(SNDK_SET1(a), SNDK_SET1(b - a), vt);		\
	    }								\
	} else if (!step_i && step_f == 0x80000000u) {			\
	    float   p  = SNDK_FRAC(frac);				\
	    sndk_v4 vt = SNDK_SETR(p, p + 0.5f, p, p + 0.5f);		\
	    float   c  = (float)SAMPLE(pcm, idx);			\
	    for (; i + 4 <= n; i += 4) {				\
		float a = c;						\
		float b = (float)SAMPLE(pcm, idx + 1);			\
		idx += 2;						\
		c = (float)SAMPLE(pcm, idx);				\
		SNDK_EMIT4(SNDK_SETR(a, a, b, b),			\
			   SNDK_SETR(b - a, b - a, c - b, c - b), vt);	\
	    }								\
	} else {							\
	    for (; i + 4 <= n; i += 4) {				\
		uint32_t i0 = idx, f0 = frac, i1, f1, i2, f2, i3, f3;	\
		float a0, a1, a2, a3;					\
		f1 = f0 + step_f; i1 = i0 + step_i + (f1 < f0);		\
		f2 = f1 + step_f; i2 = i1 + step_i + (f2 < f1);		\
		f3 = f2 + step_f; i3 = i2 + step_i + (f3 < f2);		\
		frac = f3 + step_f; idx = i3 + step_i + (frac < f3);	\
		a0 = (float)SAMPLE(pcm, i0); a1 = (float)SAMPLE(pcm, i1); \
		a2 = (float)SAMPLE(pcm, i2); a3 = (float)SAMPLE(pcm, i3); \
		SNDK_EMIT4(SNDK_SETR(a0, a1, a2, a3),			\
			   SNDK_SETR((float)SAMPLE(pcm, i0 + 1) - a0,	\
				     (float)SAMPLE(pcm, i1 + 1) - a1,	\
				     (float)SAMPLE(pcm, i2 + 1) - a2,	\
				     (float)SAMPLE(pcm, i3 + 1) - a3),	\
			   SNDK_SETR(SNDK_FRAC(f0), SNDK_FRAC(f1),	\
				     SNDK_FRAC(f2), SNDK_FRAC(f3)));	\
	    }								\
	}								\
	SNDK_STORE(tail, vs);						\
	last = tail[3];							\
	l0  += dl * (float)i;						\
	r0  += dr * (float)i;						\
    }									\
    if (i < n)								\
	last = PLAIN(pcm, &idx, &frac, step_i, step_f, out + i * 2,	\
		     n - i, &l0, &r0, dl, dr, last);			\
    *pidx = idx; *pfrac = frac; *pl = l0; *pr = r0;			\
    return last

static float
sndk_mix8(const unsigned char *pcm, uint32_t *pidx, uint32_t *pfrac,
	  uint32_t step_i, uint32_t step_f, float *out, int n,
	  float *pl, float *pr, float dl, float dr)
{
    float last = 0.0f;
    SNDK_VECTOR_LOOP(SNDK_S8, sndk_plain8);
}

static float
sndk_mix16(const unsigned char *pcm, uint32_t *pidx, uint32_t *pfrac,
	   uint32_t step_i, uint32_t step_f, float *out, int n,
	   float *pl, float *pr, float dl, float dr)
{
    float last = 0.0f;
    SNDK_VECTOR_LOOP(SNDK_S16, sndk_plain16);
}

#else /* !SNDK_SIMD */

static float
sndk_mix8(const unsigned char *pcm, uint32_t *pidx, uint32_t *pfrac,
	  uint32_t step_i, uint32_t step_f, float *out, int n,
	  float *pl, float *pr, float dl, float dr)
{
    return sndk_plain8(pcm, pidx, pfrac, step_i, step_f, out, n, pl, pr,
		       dl, dr, 0.0f);
}

static float
sndk_mix16(const unsigned char *pcm, uint32_t *pidx, uint32_t *pfrac,
	   uint32_t step_i, uint32_t step_f, float *out, int n,
	   float *pl, float *pr, float dl, float dr)
{
    return sndk_plain16(pcm, pidx, pfrac, step_i, step_f, out, n, pl, pr,
			dl, dr, 0.0f);
}

#endif /* SNDK_SIMD */

/* ------------------------------------------------------------------ */
/* The output pass                                                      */
/* ------------------------------------------------------------------ */

/* The largest magnitude among n samples; a NaN among them comes back
 * as a NaN (the vector maximum alone would lose it). */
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

/* n samples times g, in place. */
static void
sndk_scale(float *p, int n, float g)
{
    int i = 0;
#ifdef SNDK_SIMD
    const sndk_v4 vg = SNDK_SET1(g);
    for (; i + 4 <= n; i += 4)
	SNDK_STORE(p + i, SNDK_MUL(SNDK_LOAD(p + i), vg));
#endif
    for (; i < n; i++)
	p[i] *= g;
}

/* n float samples in [-1, 1] to signed 16 bit, rounded to the nearest
 * step, with triangular dither of one step either way: what is lost in
 * the narrowing then comes out as a faint steady hiss and not as
 * distortion that follows the signal.  state is four words of the
 * dither's generator, none of them zero.  A word is stepped once for
 * two samples (2k and 2k + 1 take word k & 3, its low and its high
 * half, each half's two bytes being the two uniform numbers), so the
 * plain loop and the vector ones give the same numbers. */
static void
sndk_to_s16(const float *in, short *out, int n, uint32_t *state)
{
    int i = 0;
#if defined(SNDK_SSE2)
    if (n >= 8) {
	const __m128  scale = _mm_set1_ps(32767.0f);
	const __m128  bias  = _mm_set1_ps(32768.5f), unit = _mm_set1_ps(1.0f / 256.0f);
	const __m128i low   = _mm_set1_epi16(0x00FF), back = _mm_set1_epi32(32768);
	__m128i x = _mm_loadu_si128((const __m128i *)state);
	for (; i + 8 <= n; i += 8) {
	    __m128i t, q0, q1;
	    __m128 v0, v1;
	    x  = _mm_xor_si128(x, _mm_slli_epi32(x, 13));
	    x  = _mm_xor_si128(x, _mm_srli_epi32(x, 17));
	    x  = _mm_xor_si128(x, _mm_slli_epi32(x, 5));
	    t  = _mm_sub_epi16(_mm_and_si128(x, low), _mm_srli_epi16(x, 8));
	    v0 = _mm_mul_ps(_mm_cvtepi32_ps(_mm_srai_epi32(_mm_unpacklo_epi16(t, t), 16)), unit);
	    v1 = _mm_mul_ps(_mm_cvtepi32_ps(_mm_srai_epi32(_mm_unpackhi_epi16(t, t), 16)), unit);
	    v0 = _mm_add_ps(_mm_add_ps(_mm_mul_ps(_mm_loadu_ps(in + i), scale), v0), bias);
	    v1 = _mm_add_ps(_mm_add_ps(_mm_mul_ps(_mm_loadu_ps(in + i + 4), scale), v1), bias);
	    q0 = _mm_sub_epi32(_mm_cvttps_epi32(v0), back);
	    q1 = _mm_sub_epi32(_mm_cvttps_epi32(v1), back);
	    _mm_storeu_si128((__m128i *)(out + i), _mm_packs_epi32(q0, q1));
	}
	_mm_storeu_si128((__m128i *)state, x);
    }
#elif defined(SNDK_NEON)
    if (n >= 8) {
	const float32x4_t scale = vdupq_n_f32(32767.0f);
	const float32x4_t bias  = vdupq_n_f32(32768.5f), unit = vdupq_n_f32(1.0f / 256.0f);
	const uint16x8_t  low   = vdupq_n_u16(0x00FF);
	const int32x4_t   back  = vdupq_n_s32(32768);
	uint32x4_t x = vld1q_u32(state);
	for (; i + 8 <= n; i += 8) {
	    uint16x8_t h;
	    int16x8_t t;
	    float32x4_t v0, v1;
	    int32x4_t q0, q1;
	    x  = veorq_u32(x, vshlq_n_u32(x, 13));
	    x  = veorq_u32(x, vshrq_n_u32(x, 17));
	    x  = veorq_u32(x, vshlq_n_u32(x, 5));
	    h  = vreinterpretq_u16_u32(x);
	    t  = vsubq_s16(vreinterpretq_s16_u16(vandq_u16(h, low)),
			   vreinterpretq_s16_u16(vshrq_n_u16(h, 8)));
	    v0 = vmulq_f32(vcvtq_f32_s32(vmovl_s16(vget_low_s16(t))), unit);
	    v1 = vmulq_f32(vcvtq_f32_s32(vmovl_s16(vget_high_s16(t))), unit);
	    v0 = vaddq_f32(vaddq_f32(vmulq_f32(vld1q_f32(in + i), scale), v0), bias);
	    v1 = vaddq_f32(vaddq_f32(vmulq_f32(vld1q_f32(in + i + 4), scale), v1), bias);
	    q0 = vsubq_s32(vcvtq_s32_f32(v0), back);
	    q1 = vsubq_s32(vcvtq_s32_f32(v1), back);
	    vst1q_s16(out + i, vcombine_s16(vqmovn_s32(q0), vqmovn_s32(q1)));
	}
	vst1q_u32(state, x);
    }
#endif
    for (; i < n; i++) {
	uint32_t x = state[(i >> 1) & 3], half;
	float v;
	int q;
	if (!(i & 1)) {
	    x ^= x << 13;
	    x ^= x >> 17;
	    x ^= x << 5;
	    state[(i >> 1) & 3] = x;
	}
	half = (i & 1) ? x >> 16 : x & 0xFFFF;
	v = (in[i] * 32767.0f
	     + (float)((int)(half & 0xFF) - (int)(half >> 8)) * (1.0f / 256.0f))
	  + 32768.5f;
	/* (kept inside what the cast can hold; the vector loops saturate) */
	if (v < -65536.0f)
	    v = -65536.0f;
	else if (v > 131072.0f)
	    v = 131072.0f;
	q = (int)v - 32768;
	out[i] = (short)(q < -32768 ? -32768 : q > 32767 ? 32767 : q);
    }
}

#endif /* SND_KERNEL_H */
