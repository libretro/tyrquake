/* snd_kernel_test: the sound mixer's vector loops against its plain ones.
 * Developer tooling, not part of the core build.
 *
 *   cc -O2 -o snd_kernel_test tools/snd_kernel_test.c -Icommon -lm
 *
 * Runs random samples at a spread of lengths, places in a 16 byte line
 * and gains through every loop of common/snd_kernel.h in each form it
 * is written in (SSE2, NEON) and
 * through the plain one, and compares what they leave: bit for bit.
 * The loader's resampling is held to a straight statement of what it is
 * to produce.  Exits non-zero on any difference.  With "bench" as
 * argument it also prints the time a frame's worth of each takes. */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <math.h>
#include <stdint.h>
#include <time.h>

#define SNDK_LOADER
#define SNDK_MIXER
#define SND_SMALL_HEAP
#include "snd_kernel.h"

static uint32_t rng_state = 12345;
static uint32_t rng(void)
{
   rng_state = rng_state * 1664525u + 1013904223u;
   return rng_state >> 8;
}

#define OUTN 1500

static int failures;

static void fail(const char *what, int n, int at)
{
   if (failures < 20)
      printf("FAIL %s: n %d, at %d\n", what, n, at);
   failures++;
}

/* Two buses, each as far into a 16 byte line as wanted */
static int bus_a[4][OUTN + 64], bus_b[4][OUTN + 64];
static short pcm[OUTN + 64];
static int   dither[SNDK_DITHER];
static float ditherf[SNDK_DITHER];

static int *place(int *mem, int off)
{
   return mem + 8 + ((16 - ((size_t)mem & 15)) & 15) / sizeof(int) + off;
}

static void check_mac(int n, int offl, int offr, int vl, int vr,
      int al, int ar, int dl, int dr, int form)
{
   int *l0 = place(bus_a[0], offl), *r0 = place(bus_a[1], offr);
   int *l1 = place(bus_b[0], offl), *r1 = place(bus_b[1], offr);
   const short *s = pcm + (rng() & 7);
   int i;
   for (i = -4; i < n + 20; i++)
   {
      l0[i] = l1[i] = (int)rng() - (1 << 23);
      r0[i] = r1[i] = (int)rng() - (1 << 23);
   }
   switch (form)
   {
      case 0:
         sndk_mac(s, n, l0, r0, vl, vr);
         sndk_mac_plain(s, n, l1, r1, vl, vr);
         break;
      default:
         sndk_mac_ramp(s, n, l0, r0, al, ar, dl, dr);
         sndk_mac_ramp_plain(s, n, l1, r1, al, ar, dl, dr);
         break;
   }
   for (i = -4; i < n + 20; i++)
      if (l0[i] != l1[i] || r0[i] != r1[i])
      {
         fail(form == 0 ? "mac" : "mac_ramp", n, i);
         break;
      }
}

static void check_mixing(void)
{
   int t;
   for (t = 0; t < 6000; t++)
   {
      int n    = (t % 5 == 0) ? (int)(rng() % OUTN) : (int)(rng() % 70);
      int offl = (int)(rng() & 3), offr = (t % 9 == 0) ? (int)(rng() & 3) : offl;
      int g0l  = (int)(rng() % (SNDK_UNITY + 1)), g0r = (int)(rng() % (SNDK_UNITY + 1));
      int g1l  = (int)(rng() % (SNDK_UNITY + 1)), g1r = (int)(rng() % (SNDK_UNITY + 1));
      int dl, dr;
      if (t % 3 == 0)
      {
         /* a gain that barely moves, as most do */
         g1l = g0l + (int)(rng() % 7) - 3;
         g1r = g0r + (int)(rng() % 7) - 3;
         if (g1l < 0) g1l = 0;
         if (g1r < 0) g1r = 0;
      }
      dl = (g1l - g0l) * 65536 / (n / SNDK_RAMP + 1);
      dr = (g1r - g0r) * 65536 / (n / SNDK_RAMP + 1);
      /* (a step's gains have a sign) */
      check_mac(n, offl, offr, (t & 1) ? g0l : (int)(rng() % 65535) - 32767,
            (t & 1) ? g0r : (int)(rng() % 65535) - 32767, 0, 0, 0, 0, 0);
      check_mac(n, offl, offr, 0, 0, g0l << 16, g0r << 16, dl, dr, 1);
   }
}

static void check_output(int n, int off)
{
   static short o1[OUTN * 2 + 16], o2[OUTN * 2 + 16];
   static float f1[OUTN * 2 + 16], f2[OUTN * 2 + 16], sc[OUTN * 2 + 16];
   static float pk1[OUTN / 4 + 4], g0[OUTN / 4 + 4], g1[OUTN / 4 + 4];
   int *l = place(bus_a[0], off), *r = place(bus_a[1], off);
   const int scale = 1 << (10 + (rng() % 18));
   const float g = 1.0f / SNDK_BUS_FULL;
   float p1, p2;
   int i, a, b, run, frames = n > 128 ? 128 : n, blocks = n / 4;

   for (i = 0; i < n; i++)
   {
      l[i] = (int)((int64_t)((int)rng() - (1 << 23)) * scale >> 22);
      r[i] = (int)((int64_t)((int)rng() - (1 << 23)) * scale >> 22);
   }
   /* 16 bit, and its peak */
   b = sndk_out16_plain(l, r, frames, o2, dither + 8);
   a = sndk_out16(l, r, frames, o1, dither + 8);
   if (a != b || memcmp(o1, o2, (size_t)frames * 2 * sizeof(short)))
      fail("out16", frames, a - b);

   /* 16 bit and floats under a moving gain: to a step of the output,
    * since a compiler may fuse the multiply and the add */
   {
      const float gg = (float)(rng() & 255) / 255.0f, dg = (1.0f - gg) / (float)(n + 1);
      int fr = n > 128 ? 128 : n;
      p1 = sndk_out16_gain(l, r, fr, o1, ditherf + 8, gg * 32768.0f, dg * 32768.0f);
      p2 = sndk_out16_gain_plain(l, r, fr, o2, ditherf + 8, gg * 32768.0f, dg * 32768.0f);
      if (p1 != p2)
         fail("out16_gain peak", fr, 0);
      for (i = 0; i < fr * 2; i++)
         if (abs(o1[i] - o2[i]) > 1)
         {
            fail("out16_gain", fr, i);
            break;
         }
      p1 = sndk_outf_gain(l, r, n, f1, gg, dg);
      p2 = sndk_outf_gain_plain(l, r, n, f2, gg, dg);
      if (p1 != p2 || memcmp(f1, f2, (size_t)n * 2 * sizeof(float)))
         fail("outf_gain", n, 0);
   }

   /* floats, and their peak */
   p1 = sndk_outf(l, r, n, f1, g);
   p2 = sndk_outf_plain(l, r, n, f2, g);
   if (p1 != p2 || memcmp(f1, f2, (size_t)n * 2 * sizeof(float)))
      fail("outf", n, 0);
   p2 = 0.0f;
   for (i = 0; i < n * 2; i++)
      if (fabsf(f1[i]) > p2)
         p2 = fabsf(f1[i]);
   if (sndk_peak(f1, n * 2) != p2)
      fail("peak", n, 0);
   if (n > 3)
   {
      float keep = f1[n], got;
      f1[n] = (float)sqrt(-1.0);
      got = sndk_peak(f1, n * 2);
      if (got == got)
         fail("peak of a NaN", n, 0);
      f1[n] = keep;
   }

   /* the limiter's block peaks and gains */
   sndk_block_peaks(f1, blocks, pk1);
   for (i = 0; i < blocks; i++)
   {
      float m = 0.0f;
      int k;
      for (k = 0; k < 8; k++)
         if (fabsf(f1[i * 8 + k]) > m)
            m = fabsf(f1[i * 8 + k]);
      if (pk1[i] != m)
      {
         fail("block_peaks", n, i);
         break;
      }
      g0[i] = (float)(rng() & 1023) / 1023.0f;
      g1[i] = (float)(rng() & 1023) / 1023.0f;
   }
   memcpy(sc, f1, (size_t)n * 2 * sizeof(float));
   sndk_gain_blocks(sc, blocks, g0, g1);
   for (i = 0; i < blocks * 4; i++)
   {
      const float gk = g0[i / 4] + (g1[i / 4] - g0[i / 4]) * (0.25f * (float)(i & 3));
      /* (to a rounding: a compiler may fuse the multiply and the add) */
      if (fabsf(sc[i * 2] - f1[i * 2] * gk) > 1e-6f * fabsf(f1[i * 2])
            || fabsf(sc[i * 2 + 1] - f1[i * 2 + 1] * gk) > 1e-6f * fabsf(f1[i * 2 + 1]))
      {
         fail("gain_blocks", n, i);
         break;
      }
   }

   /* a ramp, and the bus cleared */
   memcpy(sc, f2, (size_t)n * 2 * sizeof(float));
   sndk_ramp(sc, n, 0.25f, 0.001f);
   for (i = 0; i < n; i++)
      if (fabsf(sc[i * 2] - f2[i * 2] * (0.25f + (float)i * 0.001f))
            > 1e-6f * fabsf(f2[i * 2]))
      {
         fail("ramp", n, i);
         break;
      }
   l[n] = 77;
   sndk_zero(l, n);
   for (i = 0; i < n; i++)
      if (l[i])
      {
         fail("zero", n, i);
         break;
      }
   if (l[n] != 77)
      fail("zero past its end", n, n);

   /* floats to 16 bit: the same in any run lengths, NaNs and values
    * past full scale included */
   for (i = 0; i < n * 2; i++)
      f1[i] *= 3.0f;
   if (n > 5)
      f1[5] = (float)sqrt(-1.0);
   run = n * 2 > 256 ? 256 : n * 2;
   sndk_f_to_s16(f1, o1, run, ditherf + 16);
   sndk_f_to_s16_plain(f1, o2, run, ditherf + 16);
   if (memcmp(o1, o2, (size_t)run * sizeof(short)))
      fail("f_to_s16", run, 0);
}

/* A file's sample, or what stands past its ends */
static int file_at(const unsigned char *src, int width, int count, int after, int beyond, long k)
{
   if (k < 0)
      k = 0;
   if (k >= count)
      return k == count ? after : beyond;
   return width == 2 ? SNDK_SRC16(src, k) : SNDK_SRC8(src, k);
}

/* What the loader's resampling is to give, stated plainly: the cubic
 * through four samples whose slope at each is that between the two beside
 * it.  How far what it gave is from that. */
static double resample_off(const unsigned char *src, int width, int count,
      int after, int beyond, const short *out, int n, uint64_t step)
{
   double most = 0;
   int i;
   for (i = 0; i < n; i++)
   {
      const uint64_t pos = step * (uint64_t)i;
      const long k = (long)(pos >> 32);
      const double t = (double)(uint32_t)pos / 4294967296.0;
      double v = after;
      if (k < count)
      {
         const double a = file_at(src, width, count, after, beyond, k - 1);
         const double b = file_at(src, width, count, after, beyond, k);
         const double c = file_at(src, width, count, after, beyond, k + 1);
         const double d = file_at(src, width, count, after, beyond, k + 2);
         const double u = 1 - t;
         v = b * (1 + 2 * t) * u * u + c * t * t * (3 - 2 * t)
            + (c - a) / 2 * t * u * u - (d - b) / 2 * t * t * u;
      }
      v = v > 32767 ? 32767 : v < -32768 ? -32768 : v;
      if (fabs(v - out[i]) > most)
         most = fabs(v - out[i]);
   }
   return most;
}

/* A small heap's: straight from one sample to the next */
static void window_ref(const unsigned char *src, int width, int count,
      int after, short *out, int n, uint64_t step)
{
   int i;
   for (i = 0; i < n; i++)
   {
      const uint64_t pos = step * (uint64_t)i;
      const long k = (long)(pos >> 32);
      const int f = (int)(((uint32_t)pos) >> 17);
      const int a = file_at(src, width, count, after, after, k);
      const int b = file_at(src, width, count, after, after, k + 1);
      out[i] = (short)(a + (((b - a) * f) >> 15));
   }
}

static void check_resample(void)
{
   static const int rates[][2] = {
      { 11025, 44100 }, { 11025, 48000 }, { 22050, 44100 }, { 44100, 44100 },
      { 22050, 48000 }, { 44100, 48000 }, { 48000, 44100 }, { 11025, 22050 },
      { 8000, 96000 }, { 44100, 11025 }
   };
   static unsigned char src[2048 * 2];
   static short o1[2048 * 12 + 8], o2[2048 * 12 + 8];
   int t, w, i;
   for (t = 0; t < 400; t++)
      for (w = 1; w <= 2; w++)
      {
         const int *r = rates[t % 10];
         /* (short ones as well, that end where they start) */
         const int count = 1 + (int)(rng() % (t % 40 < 10 ? 12 : 2047));
         const uint64_t step = ((uint64_t)r[0] << 32) / (uint32_t)r[1];
         int n = (int)(((uint64_t)count << 32) / step), after, beyond, p1, p2 = 0;
         if (n < 1)
            n = 1;
         for (i = 0; i < count * w; i++)
            src[i] = (unsigned char)rng();
         after  = (int)(rng() % 65536) - 32768;
         beyond = (int)(rng() % 65536) - 32768;
         o1[n] = 77;
         p1 = sndk_resample(src, w, count, after, beyond, o1, n, step);
         /* (noise from end to end of the range is the worst there is for
          * the places being a 2048th apart; the common rates hit them) */
         if (resample_off(src, w, count, after, beyond, o1, n, step)
               > (r[1] == r[0] || r[1] == r[0] * 2 || r[1] == r[0] * 4 ? 4.0 : 72.0))
            fail("resample", n, r[0]);
         if (o1[n] != 77)
            fail("resample, past the end", n, r[0]);
         for (i = 0; i < n; i++)
            if (abs(o1[i]) > p2)
               p2 = abs(o1[i]);
         if (p1 != p2)
            fail("resample peak", p1, p2);
         /* Made a piece at a time from the file, as a small heap's
          * mixer has them, and nothing past them. */
         {
            int both = 0, at = 0;
            window_ref(src, w, count, after, o1, n, step);
            if (count >= 2)
            {
               const uint64_t fit = ((((uint64_t)(count - 1)) << 32) - 1) / step + 1;
               both = fit < (uint64_t)n ? (int)fit : n;
            }
            memset(o2, 0x55, sizeof(o2));
            while (at < n)
            {
               const int piece = 1 + (int)(rng() % 700);
               sndk_window(src, w, count, after, step, both, n, at, o2 + at, piece);
               at += piece;
            }
            if (memcmp(o1, o2, (size_t)n * sizeof(short)))
               fail("window", n, r[0]);
            for (i = n; i < at; i++)
               if (o2[i])
               {
                  fail("window, past the end", n, i);
                  break;
               }
         }
      }

   /* A tone near the top of what a file at 11025 Hz has keeps its
    * loudness: straight lines took a third off this one. */
   {
      double power = 0;
      for (i = 0; i < 2048; i++)
      {
         const int v = (int)(16000.0 * sin(6.283185307179586 * 3700.0 * i / 11025.0));
         src[i * 2] = (unsigned char)(v & 255);
         src[i * 2 + 1] = (unsigned char)((v >> 8) & 255);
      }
      sndk_resample(src, 2, 2048, 0, 0, o1, 8192, (uint64_t)1 << 30);
      for (i = 400; i < 7600; i++)
         power += (double)o1[i] * o1[i];
      power = sqrt(power / 7200) / (16000.0 / sqrt(2.0));
      printf("snd_kernel_test: 3700 Hz comes out of an 11025 Hz file at %.2f of itself\n", power);
      if (power < 0.80 || power > 1.02)
         fail("a high tone's loudness", (int)(power * 100), 0);
   }
}

static double now(void)
{
   struct timespec t;
   clock_gettime(CLOCK_MONOTONIC, &t);
   return t.tv_sec * 1e9 + t.tv_nsec;
}

#define BENCH(label, frames, call) do { \
   double t0_, best_ = 1e30; \
   int rep_, k_; \
   for (rep_ = 0; rep_ < 20; rep_++) { \
      memset(bus_a, 0, sizeof(bus_a)); \
      t0_ = now(); \
      for (k_ = 0; k_ < 2000; k_++) { call; } \
      t0_ = (now() - t0_) / 2000.0; \
      if (t0_ < best_) best_ = t0_; \
   } \
   printf("  %-36s %.3f ns a frame\n", label, best_ / (double)(frames)); \
} while (0)

static void bench(void)
{
   static short o[128 * 2 + 64];
   static float f[128 * 2 + 64];
   int *l = place(bus_a[0], 0), *r = place(bus_a[1], 0);
   volatile float sink = 0;
   {
      static unsigned char src[8192];
      static short long_out[32768 + 64];
      int i, k;
      for (k = 0; k < 2; k++)
      {
         double t0 = now();
         for (i = 0; i < 200; i++)
            sndk_resample(src, 1, 8192, 0, 0, long_out, k ? 35664 / 2 : 32768,
                  k ? ((uint64_t)11025 << 32) / 48000 : (uint64_t)1 << 30);
         printf("  loading, 11025 Hz to %-15s %.3f ns a sample\n", k ? "48000" : "44100", (now() - t0) / 200 / (k ? 17832 : 32768));
      }
   }
   BENCH("a voice, gains still", 736, sndk_mac(pcm, 736, l, r, 7, 3));
   BENCH("a voice, gains moving", 736, sndk_mac_ramp(pcm, 736, l, r, 7 << 16, 3 << 16, 30, -20));
   BENCH("a voice, plain", 736, sndk_mac_plain(pcm, 736, l, r, 7, 3));
   BENCH("the bus to 16 bit", 128, sink += sndk_out16(l, r, 128, o, dither));
   BENCH("the bus to 16 bit, gain moving", 128, sink += sndk_out16_gain(l, r, 128, o, ditherf, 16384.0f, 3.0f));
   BENCH("the bus to floats", 128, sink += sndk_outf(l, r, 128, f, 1.0f / SNDK_BUS_FULL));
   BENCH("floats to 16 bit", 128, sndk_f_to_s16(f, o, 256, ditherf));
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

static void check_all(void)
{
   int t;
   check_mixing();
   for (t = 0; t < 300; t++)
      check_output((int)(rng() % OUTN), (int)(rng() & 3));
}

int main(int argc, char **argv)
{
   int i;

   if (argc > 2 && !strcmp(argv[1], "tone"))
      return write_tone(argv[2]);

   for (i = 0; i < (int)(sizeof(pcm) / sizeof(pcm[0])); i++)
      pcm[i] = (short)rng();
   sndk_dither_fill(dither, ditherf);

   check_resample();
   check_all();
#if defined(SNDK_SSE2)
   printf("snd_kernel_test: SSE2 loops, %d failures\n", failures);
#elif defined(SNDK_NEON)
   printf("snd_kernel_test: NEON loops, %d failures\n", failures);
#else
   printf("snd_kernel_test: plain loops only, %d failures\n", failures);
#endif
   if (argc > 1 && !strcmp(argv[1], "bench"))
   {
      bench();
   }
   return failures ? 1 : 0;
}
