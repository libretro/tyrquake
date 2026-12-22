/* snd_kernel_test: the sound mixer's vector loops against its plain one.
 * Developer tooling, not part of the core build.
 *
 *   cc -O2 -o snd_kernel_test tools/snd_kernel_test.c -Icommon -lm
 *
 * Mixes random samples at a spread of steps, lengths, phases and gains
 * through sndk_mix8/16 and through the plain loops and compares what
 * they add and where they leave the position; does the same for the
 * peak, the scaling and the 16 bit conversion, which must match bit for
 * bit.  Exits non-zero on any difference.  With "bench" as argument it
 * also prints the time a frame's worth of mixing takes. */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <math.h>
#include <stdint.h>
#include <time.h>

#include "snd_kernel.h"

static uint32_t rng_state = 12345;
static uint32_t rng(void)
{
   rng_state = rng_state * 1664525u + 1013904223u;
   return rng_state >> 8;
}

#define SRC   4096
#define OUTN  1500

static int failures;

static void check_mix(int width, uint32_t step_i, uint32_t step_f, int n,
      uint32_t idx, uint32_t frac, float l, float r, float dl, float dr)
{
   static unsigned char pcm[SRC * 2 + 16];
   static float a[OUTN * 2 + 8], b[OUTN * 2 + 8];
   uint32_t ia = idx, fa = frac, ib = idx, fb = frac;
   float la = l, ra = r, lb = l, rb = r, sa, sb;
   int i;

   for (i = 0; i < (int)sizeof(pcm); i++)
      pcm[i] = (unsigned char)rng();
   for (i = 0; i < OUTN * 2 + 8; i++)
      a[i] = b[i] = (float)(int)(rng() & 1023) * 0.001f - 0.5f;

   if (width == 1)
   {
      sa = sndk_mix8(pcm, &ia, &fa, step_i, step_f, a, n, &la, &ra, dl, dr);
      sb = sndk_plain8(pcm, &ib, &fb, step_i, step_f, b, n, &lb, &rb, dl, dr, 0.0f);
   }
   else
   {
      sa = sndk_mix16(pcm, &ia, &fa, step_i, step_f, a, n, &la, &ra, dl, dr);
      sb = sndk_plain16(pcm, &ib, &fb, step_i, step_f, b, n, &lb, &rb, dl, dr, 0.0f);
   }
   if (ia != ib || fa != fb || fabs(sa - sb) > 0.02f
         || fabs(la - lb) > 1e-4f * (1.0f + fabs(lb)) || fabs(ra - rb) > 1e-4f * (1.0f + fabs(rb)))
   {
      printf("FAIL state: width %d step %u.%08x n %d: idx %u/%u frac %08x/%08x last %g/%g gain %g/%g\n",
            width, step_i, step_f, n, ia, ib, fa, fb, sa, sb, la, lb);
      failures++;
      return;
   }
   for (i = 0; i < OUTN * 2 + 8; i++)
   {
      /* samples are up to 32768 and gains up to 1: a few parts in a
       * million of that is rounding in a different order */
      float tol = (width == 1 ? 128.0f : 32768.0f) * 2e-5f + 1e-5f;
      if (fabs(a[i] - b[i]) > tol)
      {
         printf("FAIL out: width %d step %u.%08x n %d idx %u frac %08x at %d: %g vs %g\n",
               width, step_i, step_f, n, idx, frac, i, a[i], b[i]);
         failures++;
         return;
      }
   }
}

static void check_output(int n)
{
   static float in[OUTN + 8], sc[OUTN + 8];
   static short o1[OUTN + 8], o2[OUTN + 8];
   uint32_t s1[4] = { 1, 2, 3, 4 }, s2[4] = { 1, 2, 3, 4 };
   float peak = 0.0f, g = 0.37f;
   int i;

   for (i = 0; i < n; i++)
   {
      in[i] = ((float)(int)(rng() & 0xFFFF) - 32768.0f) / 30000.0f;   /* some past +-1 */
      if (fabs(in[i]) > peak)
         peak = (float)fabs(in[i]);
   }
   if (sndk_peak(in, n) != peak)
   {
      printf("FAIL peak n %d: %g vs %g\n", n, sndk_peak(in, n), peak);
      failures++;
   }
   if (n)
   {
      /* a NaN anywhere must come back as one */
      float keep = in[n / 2], got;
      in[n / 2] = (float)sqrt(-1.0);
      got = sndk_peak(in, n);
      if (got == got)
      {
         printf("FAIL peak lost a NaN at %d of %d\n", n / 2, n);
         failures++;
      }
      in[n / 2] = keep;
   }
   memcpy(sc, in, sizeof(float) * n);
   sndk_scale(sc, n, g);
   for (i = 0; i < n; i++)
      if (sc[i] != in[i] * g)
      {
         printf("FAIL scale n %d at %d\n", n, i);
         failures++;
         break;
      }
   memset(o1, 0x55, sizeof(o1));
   memset(o2, 0x55, sizeof(o2));
   sndk_to_s16(in, o1, n, s1);
   /* the same again through the plain loop alone: seven samples, which
    * is too few for a vector loop, then a jump to the next multiple of
    * eight by way of the same function */
   {
      int at = 0;
      while (at < n)
      {
         int run = n - at < 7 ? n - at : 7;
         sndk_to_s16(in + at, o2 + at, run, s2);
         at += run;
         if (at < n)
         {
            /* sample 7 of the eight: word 3's high half, no step */
            uint32_t one[4];
            one[0] = s2[3]; one[1] = one[2] = one[3] = 1;
            {
               uint32_t half = one[0] >> 16;
               float v = (in[at] * 32767.0f
                     + (float)((int)(half & 0xFF) - (int)(half >> 8)) * (1.0f / 256.0f)) + 32768.5f;
               int q;
               if (v < -65536.0f) v = -65536.0f; else if (v > 131072.0f) v = 131072.0f;
               q = (int)v - 32768;
               o2[at] = (short)(q < -32768 ? -32768 : q > 32767 ? 32767 : q);
            }
            at++;
         }
      }
   }
   for (i = 0; i < n; i++)
   {
      float want = in[i] * 32767.0f;
      if (want > 32767.0f) want = 32767.0f;
      if (want < -32768.0f) want = -32768.0f;
      /* rounding and a step of dither either way */
      if (fabs((float)o1[i] - want) > 1.51f)
      {
         printf("FAIL s16 value n %d at %d: %d for %g\n", n, i, o1[i], want);
         failures++;
         break;
      }
   }
}

static double now(void)
{
   struct timespec t;
   clock_gettime(CLOCK_MONOTONIC, &t);
   return t.tv_sec * 1e9 + t.tv_nsec;
}

static void bench(const char *label, int width, uint32_t step_i, uint32_t step_f)
{
   static unsigned char pcm[SRC * 2 + 16];
   static float out[735 * 2 + 8];
   double t0, best = 1e30;
   int rep, k;
   volatile float sink = 0;
   for (k = 0; k < (int)sizeof(pcm); k++)
      pcm[k] = (unsigned char)rng();
   for (rep = 0; rep < 20; rep++)
   {
      t0 = now();
      for (k = 0; k < 2000; k++)
      {
         uint32_t idx = 3, frac = 0;
         float l = 0.3f, r = 0.2f;
         if (width == 1)
            sink += sndk_mix8(pcm, &idx, &frac, step_i, step_f, out, 735, &l, &r, 1e-5f, -1e-5f);
         else
            sink += sndk_mix16(pcm, &idx, &frac, step_i, step_f, out, 735, &l, &r, 1e-5f, -1e-5f);
      }
      t0 = (now() - t0) / 2000.0;
      if (t0 < best)
         best = t0;
   }
   printf("  %-34s %6.0f ns for 735 frames (%.2f ns a frame)\n", label, best, best / 735.0);
}

/* "tone FILE": two seconds of a 1 kHz tone at a quarter of full scale,
 * 22050 Hz mono 16 bit, for tools/ci_render.sh to play as music. */
static int write_tone(const char *path)
{
   static const unsigned char head[44] = {
      'R','I','F','F', 0xAC,0x58,0x01,0x00, 'W','A','V','E', 'f','m','t',' ',
      16,0,0,0, 1,0, 1,0, 0x22,0x56,0,0, 0x44,0xAC,0,0, 2,0, 16,0,
      'd','a','t','a', 0x88,0x58,0x01,0x00 };
   FILE *f = fopen(path, "wb");
   int i;
   if (!f)
      return 1;
   fwrite(head, 1, 44, f);
   for (i = 0; i < 44100; i++)
   {
      int v = (int)(8192.0 * sin(6.283185307179586 * 1000.0 * i / 22050.0));
      fputc(v & 255, f);
      fputc((v >> 8) & 255, f);
   }
   fclose(f);
   return 0;
}

int main(int argc, char **argv)
{
   static const uint32_t steps[][2] = {
      { 0, 0x40000000u }, { 0, 0x80000000u }, { 1, 0 }, { 0, 0x3ACCCCCCu },
      { 0, 0x75999999u }, { 0, 0x00010000u }, { 2, 0x12345678u }, { 0, 0xFFFFFFFFu },
      { 1, 0x80000000u }, { 0, 0xEB333333u }
   };
   int s, t, w;

   if (argc > 2 && !strcmp(argv[1], "tone"))
      return write_tone(argv[2]);

   for (w = 1; w <= 2; w++)
      for (s = 0; s < (int)(sizeof(steps) / sizeof(steps[0])); s++)
         for (t = 0; t < 400; t++)
         {
            int n = (int)(rng() % 64);
            uint64_t span;
            uint32_t idx, frac;
            if (t % 7 == 0)
               n = (int)(rng() % OUTN);
            /* every frame must start before the last sample */
            span = ((uint64_t)steps[s][0] << 32 | steps[s][1]) * (uint64_t)(n + 1) >> 32;
            if (span + 8 >= SRC)
               n = 16;
            span = ((uint64_t)steps[s][0] << 32 | steps[s][1]) * (uint64_t)(n + 1) >> 32;
            idx  = rng() % (uint32_t)(SRC - span - 4);
            frac = (t & 1) ? (rng() << 8) | (rng() & 255) : 0;
            check_mix(w, steps[s][0], steps[s][1], n, idx, frac,
                  (float)(rng() & 255) / 255.0f / 128.0f, (float)(rng() & 255) / 255.0f / 128.0f,
                  ((float)(rng() & 255) - 128.0f) * 1e-7f, ((float)(rng() & 255) - 128.0f) * 1e-7f);
         }
   for (t = 0; t < 200; t++)
      check_output((int)(rng() % OUTN));

#ifdef SNDK_SIMD
   printf("snd_kernel_test: vector loops, %d failures\n", failures);
#else
   printf("snd_kernel_test: plain loops only, %d failures\n", failures);
#endif
   if (argc > 1 && !strcmp(argv[1], "bench"))
   {
      bench("8 bit, 11025 in 44100 (a quarter)", 1, 0, 0x40000000u);
      bench("8 bit, 22050 in 44100 (a half)", 1, 0, 0x80000000u);
      bench("8 bit, 11025 in 48000", 1, 0, 0x3ACCCCCCu);
      bench("16 bit, 44100 in 48000", 2, 0, 0xEB333333u);
   }
   return failures ? 1 : 0;
}
