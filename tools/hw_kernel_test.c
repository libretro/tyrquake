/* hw_kernel_test.c: the loops of common/hw_kernel.h against plain C.
 *
 *   cc -O2 -o hw_kernel_test tools/hw_kernel_test.c -Icommon ... -lm
 *
 * Also built with -DHW_KERNEL_NO_SIMD, and for AArch64 under qemu.  A
 * position may be off by rounding, every other member not at all, and
 * nothing outside the vertices asked for may be written. */
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "quakedef.h"
#include "hw_kernel.h"

#define VERTS 300
#define GUARD 4

static hw_vertex_t out[VERTS + GUARD];
static trivertx_t  pose[2][256];
static unsigned short src[VERTS];
static float st[VERTS][2];
static byte  light[256][4];
static int   bad;

static float rnd(float lo, float hi)
{
    return lo + (hi - lo) * (float)rand() / (float)RAND_MAX;
}

static void check(const hw_vertex_t *v, const double *pos, float s, float t,
                  const byte *color, double slack, const char *what, int i)
{
    int k, ok = 1;
    for (k = 0; k < 3; k++)
        if (!(fabs(v->pos[k] - pos[k]) <= slack))
            ok = 0;
    if (v->st[0] != s || v->st[1] != t || v->lm[0] != 0.5f || v->lm[1] != 0.5f
        || memcmp(v->color, color, 4))
        ok = 0;
    if (!ok && bad++ < 8)
        printf("%s: vertex %d is %f %f %f, not %f %f %f\n", what, i,
               v->pos[0], v->pos[1], v->pos[2], pos[0], pos[1], pos[2]);
}

static void check_guard(int n, const char *what)
{
    const byte *b = (const byte *)&out[n], *end = (const byte *)(out + VERTS + GUARD);
    for (; b < end; b++)
        if (*b != 0xa5)
        {
            printf("%s: wrote past its %d vertices\n", what, n);
            bad++;
            return;
        }
}

static void test_alias(int n, float blend)
{
    const trivertx_t *lit = blend < 0.5f ? pose[0] : pose[1];
    float m[4][3];
    int i, k;

    for (i = 0; i < 4; i++)
        for (k = 0; k < 3; k++)
            m[i][k] = i < 3 ? rnd(-1.0f, 1.0f) : rnd(-4096.0f, 4096.0f);
    memset(out, 0xa5, sizeof(out));
    hwk_alias(out, n, src, (const float (*)[2])st, pose[0], pose[1], blend,
              (const float (*)[3])m, (const byte (*)[4])light);
    for (i = 0; i < n; i++)
    {
        const trivertx_t *a = &pose[0][src[i]], *b = &pose[1][src[i]];
        double pos[3], v[3];
        for (k = 0; k < 3; k++)
            v[k] = a->v[k] + ((double)b->v[k] - a->v[k]) * blend;
        for (k = 0; k < 3; k++)
            pos[k] = m[0][k] * v[0] + m[1][k] * v[1] + m[2][k] * v[2] + m[3][k];
        check(&out[i], pos, st[i][0], st[i][1], light[lit[src[i]].lightnormalindex],
              0.002, "alias", i);
    }
    check_guard(n, "alias");
}

static void test_particle(void)
{
    static const byte color[4] = { 1, 2, 3, 255 };
    float org[3], a[3], d[3], size = rnd(0.1f, 20.0f);
    int i, k;

    for (k = 0; k < 3; k++)
    {
        org[k] = rnd(-4096.0f, 4096.0f);
        a[k]   = rnd(-1.0f, 1.0f);
        d[k]   = rnd(-1.0f, 1.0f);
    }
    memset(out, 0xa5, sizeof(out));
    hwk_particle(out, org, hwk_set(a[0], a[1], a[2]), hwk_set(d[0], d[1], d[2]),
                 size, color);
    for (i = 0; i < 4; i++)
    {
        double pos[3];
        for (k = 0; k < 3; k++)
            pos[k] = org[k] + (i == 1 || i == 2 ? (double)a[k] * size : 0.0)
                            + (i >= 2 ? (double)d[k] * size : 0.0);
        check(&out[i], pos, 0.5f, 0.5f, color, 0.002, "particle", i);
    }
    check_guard(4, "particle");
}

int main(void)
{
    static const float blends[] = { 0.0f, 0.25f, 0.4999f, 0.5f, 0.75f, 1.0f };
    int i, k;

    srand(1);
    for (i = 0; i < 256; i++)
        for (k = 0; k < 4; k++)
        {
            light[i][k] = (byte)rand();
            pose[0][i].v[k % 3] = (byte)(i < 2 ? i * 255 : rand());
            pose[1][i].v[k % 3] = (byte)(i < 2 ? 255 - i * 255 : rand());
            pose[0][i].lightnormalindex = (byte)i;
            pose[1][i].lightnormalindex = (byte)(255 - i);
        }
    for (i = 0; i < VERTS; i++)
    {
        src[i]   = (unsigned short)(i < 256 ? i : rand() & 255);
        st[i][0] = rnd(0.0f, 1.0f);
        st[i][1] = rnd(0.0f, 1.0f);
    }
    for (i = 0; i <= 9; i++)
        test_alias(i, 0.3f);
    for (i = 0; i < 6; i++)
        test_alias(VERTS, blends[i]);
    for (i = 0; i < 1000; i++)
        test_particle();
    if (bad)
        printf("%d wrong\n", bad);
    return bad != 0;
}
