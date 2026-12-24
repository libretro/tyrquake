/*
 * The two loops that write entities' vertices for a hardware rasteriser:
 * alias models, blended between two poses and moved into the world, and
 * particles.  They write memory the device lends, in order and once, and
 * never read it.  tools/hw_kernel_test.c holds the vector forms to the
 * plain one.
 */
#ifndef HW_KERNEL_H
#define HW_KERNEL_H

#include "hw_render.h"
#include "model.h"

#if !defined(HW_KERNEL_NO_SIMD) \
    && (defined(__SSE2__) || defined(_M_X64) || (defined(_M_IX86_FP) && _M_IX86_FP >= 2))
#include <emmintrin.h>
typedef __m128 hwk_f4;
#define hwk_set(x, y, z)  _mm_set_ps(0.0f, (z), (y), (x))
#define hwk_all(x)        _mm_set1_ps(x)
#define hwk_add(a, b)     _mm_add_ps((a), (b))
#define hwk_sub(a, b)     _mm_sub_ps((a), (b))
#define hwk_mul(a, b)     _mm_mul_ps((a), (b))
#define hwk_mulx(a, v)    _mm_mul_ps((a), _mm_shuffle_ps((v), (v), 0))
#define hwk_muly(a, v)    _mm_mul_ps((a), _mm_shuffle_ps((v), (v), 85))
#define hwk_mulz(a, v)    _mm_mul_ps((a), _mm_shuffle_ps((v), (v), 170))
#define hwk_store(p, a)   _mm_storeu_ps((p), (a))	/* p[3] too */
static INLINE hwk_f4
hwk_bytes(const byte *b)
{
    const __m128i zero = _mm_setzero_si128();
    int w;
    memcpy(&w, b, 4);
    return _mm_cvtepi32_ps(_mm_unpacklo_epi16(
	       _mm_unpacklo_epi8(_mm_cvtsi32_si128(w), zero), zero));
}

#elif !defined(HW_KERNEL_NO_SIMD) && (defined(__ARM_NEON) || defined(__ARM_NEON__)) \
      && !defined(MSB_FIRST)
#include <arm_neon.h>
typedef float32x4_t hwk_f4;
static INLINE hwk_f4
hwk_set(float x, float y, float z)
{
    float v[4];
    v[0] = x; v[1] = y; v[2] = z; v[3] = 0.0f;
    return vld1q_f32(v);
}
#define hwk_all(x)        vdupq_n_f32(x)
#define hwk_add(a, b)     vaddq_f32((a), (b))
#define hwk_sub(a, b)     vsubq_f32((a), (b))
#define hwk_mul(a, b)     vmulq_f32((a), (b))
#define hwk_mulx(a, v)    vmulq_lane_f32((a), vget_low_f32(v), 0)
#define hwk_muly(a, v)    vmulq_lane_f32((a), vget_low_f32(v), 1)
#define hwk_mulz(a, v)    vmulq_lane_f32((a), vget_high_f32(v), 0)
#define hwk_store(p, a)   vst1q_f32((p), (a))
static INLINE hwk_f4
hwk_bytes(const byte *b)
{
    unsigned w;
    memcpy(&w, b, 4);
    return vcvtq_f32_u32(vmovl_u16(vget_low_u16(vmovl_u8(
	       vreinterpret_u8_u32(vdup_n_u32(w))))));
}

#else
typedef struct { float v[4]; } hwk_f4;
static INLINE hwk_f4
hwk_set(float x, float y, float z)
{
    hwk_f4 r;
    r.v[0] = x; r.v[1] = y; r.v[2] = z; r.v[3] = 0.0f;
    return r;
}
#define HWK_OP(name, op) \
static INLINE hwk_f4 name(hwk_f4 a, hwk_f4 b) \
{ \
    a.v[0] = a.v[0] op b.v[0]; \
    a.v[1] = a.v[1] op b.v[1]; \
    a.v[2] = a.v[2] op b.v[2]; \
    return a; \
}
HWK_OP(hwk_add, +)
HWK_OP(hwk_sub, -)
HWK_OP(hwk_mul, *)
#undef HWK_OP
static INLINE hwk_f4
hwk_all(float x)
{
    return hwk_set(x, x, x);
}
#define hwk_mulx(a, w)    hwk_mul((a), hwk_all((w).v[0]))
#define hwk_muly(a, w)    hwk_mul((a), hwk_all((w).v[1]))
#define hwk_mulz(a, w)    hwk_mul((a), hwk_all((w).v[2]))
static INLINE void
hwk_store(float *p, hwk_f4 a)
{
    p[0] = a.v[0]; p[1] = a.v[1]; p[2] = a.v[2];
}
static INLINE hwk_f4
hwk_bytes(const byte *b)
{
    return hwk_set(b[0], b[1], b[2]);
}
#endif

/* st[0] after pos: a vector store of pos has run over it. */
static INLINE void
hwk_vertex(hw_vertex_t *out, hwk_f4 pos, float s, float t, const byte *color)
{
    hwk_store(out->pos, pos);
    out->st[0] = s;
    out->st[1] = t;
    out->lm[0] = 0.5f;
    out->lm[1] = 0.5f;
    memcpy(out->color, color, 4);
}

/* Vertex i of n is the pose's vertex src[i] with texture coordinates
 * st[i]; m has a column for each of the pose's bytes and the origin, and
 * light a color for each normal. */
static void
hwk_alias(hw_vertex_t *out, int n, const unsigned short *src,
	  const float (*st)[2], const trivertx_t *p0, const trivertx_t *p1,
	  float blend, const float m[4][3], const byte (*light)[4])
{
    const hwk_f4 c0 = hwk_set(m[0][0], m[0][1], m[0][2]);
    const hwk_f4 c1 = hwk_set(m[1][0], m[1][1], m[1][2]);
    const hwk_f4 c2 = hwk_set(m[2][0], m[2][1], m[2][2]);
    const hwk_f4 c3 = hwk_set(m[3][0], m[3][1], m[3][2]);
    const hwk_f4 t  = hwk_all(blend);
    const trivertx_t *lit = blend < 0.5f ? p0 : p1;
    int i;

    for (i = 0; i < n; i++, out++) {
	const int k = src[i];
	hwk_f4 v = hwk_bytes(p0[k].v);
	hwk_f4 w = hwk_bytes(p1[k].v);
	v = hwk_add(v, hwk_mul(hwk_sub(w, v), t));
	w = hwk_add(hwk_add(hwk_mulx(c0, v), hwk_muly(c1, v)),
		    hwk_add(hwk_mulz(c2, v), c3));
	hwk_vertex(out, w, st[i][0], st[i][1], light[lit[k].lightnormalindex]);
    }
}

/* A square with its corner at org and the sides given */
static INLINE void
hwk_particle(hw_vertex_t *out, const float *org, hwk_f4 across, hwk_f4 down,
	     float size, const byte *color)
{
    const hwk_f4 s = hwk_all(size);
    const hwk_f4 a = hwk_mul(across, s);
    const hwk_f4 d = hwk_mul(down, s);
    const hwk_f4 o = hwk_set(org[0], org[1], org[2]);
    const hwk_f4 r = hwk_add(o, a);

    hwk_vertex(out + 0, o, 0.5f, 0.5f, color);
    hwk_vertex(out + 1, r, 0.5f, 0.5f, color);
    hwk_vertex(out + 2, hwk_add(r, d), 0.5f, 0.5f, color);
    hwk_vertex(out + 3, hwk_add(o, d), 0.5f, 0.5f, color);
}

#endif /* HW_KERNEL_H */
