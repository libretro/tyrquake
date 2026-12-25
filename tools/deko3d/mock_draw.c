/* SPDX-License-Identifier: GPL-2.0-or-later */
/* The deko3d mock's GPU (mock.h): command lists run against memory, the
 * triangles drawn a quad of pixels at a time by the shaders' own code. */

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "gm20b.h"
#include "mock_internal.h"

/* A shader decoded, kept by its code */
struct program
{
   struct program   *next;
   uint8_t          *code;
   uint32_t          size;
   uint32_t          entry;
   uint32_t          sph[20];
   struct gm_shader *shader;
};

#define PROGRAMS 1024
static struct program *s_programs[PROGRAMS];

/* A vertex as the vertex stage left it: outputs by address / 4 */
struct vertex
{
   float a[256];
};

struct target
{
   uint8_t        *mem;
   uint32_t        pitch, w, h;
   uint32_t        format;
};

/* One draw */
struct draw
{
   struct mock_gfx       *g;
   const struct program  *vs, *fs;
   struct gm_env          env[2];
   uint32_t               cb0[2][0x1000 / 4];
   struct mock_texture_desc tex[2][DK_NUM_TEXTURE_BINDINGS];
   struct target          color, depth;
   /* the vertices being run, by lane */
   uint32_t               index[GM_LANES];
   uint32_t               instance;
   struct vertex         *out[GM_LANES];
   /* the triangle being drawn */
   const struct vertex   *v[3];
   double                 over_w[3];
   double                 bary[GM_LANES][3]; /* a pixel's weights */
   float                  frag[GM_LANES][4]; /* x, y, z, 1 / w */
   uint32_t               front;
   bool                   early;
   int                    stage;
};

static uint32_t f2u(float f)
{
   uint32_t v;
   memcpy(&v, &f, 4);
   return v;
}

static float u2f(uint32_t v)
{
   float f;
   memcpy(&f, &v, 4);
   return f;
}

static float clampf(float v, float lo, float hi)
{
   return v > lo ? (v < hi ? v : hi) : lo; /* NaN is lo */
}

static float half_to_float(uint16_t h)
{
   const unsigned e = (h >> 10) & 31;
   const unsigned m = h & 1023;
   float f;
   if (e == 31)
      f = m ? (float)NAN : (float)INFINITY;
   else
      f = e ? (float)ldexp(1024 + m, (int)e - 25) : (float)ldexp(m, -24);
   return h & 0x8000 ? -f : f;
}

static uint16_t float_to_half(float f)
{
   const uint16_t sign = signbit(f) ? 0x8000 : 0;
   int e;
   double m;
   if (f != f)
      return 0x7E00;
   f = (float)fabs(f);
   if (f >= 65520.0f)
      return sign | 0x7C00;
   if (f < (float)ldexp(1, -14))
      return (uint16_t)(sign | (uint16_t)rint(ldexp(f, 24)));
   m = frexp(f, &e);
   return (uint16_t)(sign + ((e + 14) << 10) + (uint16_t)rint(ldexp(m, 11)) - 1024);
}

/* ---- what is done with images, against the barriers in between */

static struct mock_use *use_of(struct mock_gfx *g, uint64_t address)
{
   uint32_t h = (uint32_t)(address >> 8) * 2654435761u >> 16;
   for (;; h++)
   {
      struct mock_use *u = &g->uses[h % MOCK_USES];
      if (u->address == address)
         return u;
      if (!u->address)
      {
         u->address = address;
         return u;
      }
   }
}

static struct mock_gfx *s_only_gfx;

void mock_forget_image(uint64_t address, uint64_t size)
{
   unsigned i;
   (void)size;
   if (!s_only_gfx || !address)
      return;
   for (i = 0; i < MOCK_USES; i++)
      if (s_only_gfx->uses[i].address == address)
      {
         memset(&s_only_gfx->uses[i], 0, sizeof(s_only_gfx->uses[i]));
         s_only_gfx->uses[i].address = address;
      }
}

static void use_sampled(struct mock_gfx *g, uint64_t address)
{
   struct mock_use *u = use_of(g, address);
   MOCK_CHECK(u->copied_to != g->full, ("an image sampled before a copy to it is done"));
   MOCK_CHECK(u->drawn != g->frag, ("an image sampled before the drawing in it is done"));
   MOCK_CHECK(!u->written || u->written != g->inval, ("an image sampled from a stale cache"));
   u->sampled      = g->frag;
   u->sampled_idle = g->idle;
}

static void use_drawn(struct mock_gfx *g, uint64_t address, const char *what)
{
   struct mock_use *u = use_of(g, address);
   MOCK_CHECK(u->copied_to != g->full && u->copied_from != g->full,
         ("%s drawn into before a copy with it is done", what));
   MOCK_CHECK(u->sampled != g->frag, ("%s drawn into while it is sampled", what));
   u->drawn      = g->frag;
   u->drawn_idle = g->idle;
   u->written    = g->inval;
}

static void use_copied(struct mock_gfx *g, uint64_t address, bool to)
{
   struct mock_use *u = use_of(g, address);
   MOCK_CHECK(u->drawn_idle != g->idle, ("an image copied %s before the drawing in it is done",
         to ? "to" : "from"));
   if (to)
   {
      MOCK_CHECK(u->sampled_idle != g->idle, ("an image copied to while it is sampled"));
      u->copied_to = g->full;
      u->written   = g->inval;
   }
   else
      u->copied_from = g->full;
}

/* ---- shaders */

static const struct program *program_of(const struct mock_shader *s)
{
   const uint8_t *code = mock_memory(s->address, s->code_size);
   struct program *p;
   uint32_t h = 2166136261u;
   uint32_t i;
   char err[256];
   if (s->magic != MOCK_SHADER || !code)
      return NULL;
   for (i = 0; i + 4 <= s->code_size; i += 4)
   {
      uint32_t w;
      memcpy(&w, code + i, 4);
      h = (h ^ w) * 16777619u;
      h ^= h >> 15;
   }
   for (p = s_programs[h % PROGRAMS]; p; p = p->next)
      if (p->size == s->code_size && p->entry == s->program[1]
            && !memcmp(p->code, code, p->size))
         return p->shader ? p : NULL;
   p        = (struct program*)calloc(1, sizeof(*p));
   p->size  = s->code_size;
   p->entry = s->program[1];
   p->code  = (uint8_t*)malloc(p->size);
   memcpy(p->code, code, p->size);
   memcpy(p->sph, p->code + p->entry, sizeof(p->sph));
   p->shader = gm_load(p->code + p->entry + 80, p->size - p->entry - 80, err, sizeof(err));
   if (!p->shader)
      mock_error("shader code: %s", err);
   p->next                  = s_programs[h % PROGRAMS];
   s_programs[h % PROGRAMS] = p;
   return p->shader ? p : NULL;
}

/* ---- textures */

static uint32_t rd16(const uint8_t *p)
{
   return p[0] | (uint32_t)p[1] << 8;
}

static uint32_t rd32(const uint8_t *p)
{
   return rd16(p) | rd16(p + 2) << 16;
}

static void bc_color(const uint8_t *p, unsigned at, bool four, float *out)
{
   const uint32_t c0 = rd16(p);
   const uint32_t c1 = rd16(p + 2);
   const unsigned s  = (rd32(p + 4) >> (2 * at)) & 3;
   float c[4][4];
   unsigned i;
   for (i = 0; i < 2; i++)
   {
      const uint32_t v = i ? c1 : c0;
      c[i][0] = (float)(v >> 11) / 31.0f;
      c[i][1] = (float)((v >> 5) & 63) / 63.0f;
      c[i][2] = (float)(v & 31) / 31.0f;
      c[i][3] = 1.0f;
   }
   for (i = 0; i < 4; i++)
   {
      if (four || c0 > c1)
      {
         c[2][i] = (2.0f * c[0][i] + c[1][i]) / 3.0f;
         c[3][i] = (c[0][i] + 2.0f * c[1][i]) / 3.0f;
      }
      else
      {
         c[2][i] = (c[0][i] + c[1][i]) / 2.0f;
         c[3][i] = 0.0f;
      }
   }
   memcpy(out, c[s], sizeof(c[s]));
}

static float bc3_alpha(const uint8_t *p, unsigned at)
{
   const float a0 = (float)p[0];
   const float a1 = (float)p[1];
   const uint64_t bits = (uint64_t)rd16(p + 2) | (uint64_t)rd32(p + 4) << 16;
   const unsigned s    = (unsigned)(bits >> (3 * at)) & 7;
   if (s < 2)
      return (s ? a1 : a0) / 255.0f;
   if (p[0] > p[1])
      return ((float)(8 - s) * a0 + (float)(s - 1) * a1) / 7.0f / 255.0f;
   if (s == 6)
      return 0.0f;
   if (s == 7)
      return 1.0f;
   return ((float)(6 - s) * a0 + (float)(s - 1) * a1) / 5.0f / 255.0f;
}

/* A texel of a block at p: floats, or the integers of integer formats */
static void decode(uint32_t format, const uint8_t *p, unsigned x, unsigned y, uint32_t *out)
{
   float c[4];
   unsigned i;
   c[0] = c[1] = c[2] = 0.0f;
   c[3] = 1.0f;
   switch (format)
   {
      case DkImageFormat_R8_Uint:
      case DkImageFormat_R16_Uint:
      case DkImageFormat_RG32_Uint:
      case DkImageFormat_RGBA8_Uint:
         out[0] = format == DkImageFormat_R8_Uint || format == DkImageFormat_RGBA8_Uint ? p[0] :
            format == DkImageFormat_R16_Uint ? rd16(p) : rd32(p);
         out[1] = format == DkImageFormat_RGBA8_Uint ? p[1] :
            format == DkImageFormat_RG32_Uint ? rd32(p + 4) : 0;
         out[2] = format == DkImageFormat_RGBA8_Uint ? p[2] : 0;
         out[3] = format == DkImageFormat_RGBA8_Uint ? p[3] : 1;
         return;
      case DkImageFormat_RGBA8_Unorm:
         for (i = 0; i < 4; i++)
            c[i] = (float)p[i] / 255.0f;
         break;
      case DkImageFormat_BGRA8_Unorm:
         c[0] = (float)p[2] / 255.0f;
         c[1] = (float)p[1] / 255.0f;
         c[2] = (float)p[0] / 255.0f;
         c[3] = (float)p[3] / 255.0f;
         break;
      case DkImageFormat_RGB10A2_Unorm:
         for (i = 0; i < 3; i++)
            c[i] = (float)((rd32(p) >> (10 * i)) & 1023) / 1023.0f;
         c[3] = (float)(rd32(p) >> 30) / 3.0f;
         break;
      case DkImageFormat_RGBA16_Float:
         for (i = 0; i < 4; i++)
            c[i] = half_to_float((uint16_t)rd16(p + 2 * i));
         break;
      case DkImageFormat_RG16_Float:
         c[0] = half_to_float((uint16_t)rd16(p));
         c[1] = half_to_float((uint16_t)rd16(p + 2));
         break;
      case DkImageFormat_R16_Unorm:
         c[0] = (float)rd16(p) / 65535.0f;
         break;
      case DkImageFormat_Z16:
         c[0] = c[1] = c[2] = (float)rd16(p) / 65535.0f;
         break;
      case DkImageFormat_R32_Float:
         c[0] = u2f(rd32(p));
         break;
      case DkImageFormat_ZF32:
      case DkImageFormat_ZF32_X24S8:
         c[0] = c[1] = c[2] = u2f(rd32(p));
         break;
      case DkImageFormat_RGBA_BC1:
         bc_color(p, y * 4 + x, false, c);
         break;
      case DkImageFormat_RGBA_BC2:
         bc_color(p + 8, y * 4 + x, true, c);
         c[3] = (float)((rd16(p + 2 * y) >> (4 * x)) & 15) / 15.0f;
         break;
      case DkImageFormat_RGBA_BC3:
         bc_color(p + 8, y * 4 + x, true, c);
         c[3] = bc3_alpha(p, y * 4 + x);
         break;
      default:
         mock_error("sampling format %u is not in the mock", format);
         break;
   }
   for (i = 0; i < 4; i++)
      out[i] = f2u(c[i]);
}

static void texel(const struct mock_texture_desc *d, uint32_t level, uint32_t layer, int x, int y,
      uint32_t *out)
{
   const struct mock_format f = mock_format(d->format);
   struct mock_image im;
   struct mock_level l;
   const uint8_t *p;
   memset(&im, 0, sizeof(im));
   im.w      = d->w;
   im.h      = d->h;
   im.format = d->format;
   if (d->type == DkImageType_Buffer)
   {
      p = (uint32_t)x < d->w ? mock_memory(d->address + (uint64_t)x * f.bytes, f.bytes) : NULL;
      if (p)
         decode(d->format, p, 0, 0, out);
      else
         memset(out, 0, 16);
      return;
   }
   mock_level(&im, level, &l);
   if (x < 0 || y < 0 || (uint32_t)x >= l.w || (uint32_t)y >= l.h || level >= d->levels)
   {
      memset(out, 0, 16);
      return;
   }
   /* a layer's size as the layout made it */
   mock_level(&im, d->levels - 1u, &l);
   im.layer_size = (l.offset + l.pitch * ((l.rows + 7) & ~7u) + 511) & ~511u;
   mock_level(&im, level, &l);
   p = mock_memory(d->address + (uint64_t)layer * im.layer_size + l.offset
         + (uint64_t)((uint32_t)y / f.block) * l.pitch
         + (uint64_t)((uint32_t)x / f.block) * f.bytes, f.bytes);
   if (!p)
   {
      mock_error("sampling memory that is gone");
      memset(out, 0, 16);
      return;
   }
   decode(d->format, p, (uint32_t)x % f.block, (uint32_t)y % f.block, out);
}

static int wrap(int v, int size, unsigned mode)
{
   if (mode == DkWrapMode_Repeat)
   {
      v %= size;
      return v < 0 ? v + size : v;
   }
   if (mode == DkWrapMode_MirroredRepeat)
   {
      v %= 2 * size;
      if (v < 0)
         v += 2 * size;
      return v < size ? v : 2 * size - 1 - v;
   }
   return v < 0 ? 0 : v >= size ? size - 1 : v;
}

static void sample_level(const struct mock_texture_desc *d, const struct mock_sampler_desc *s,
      uint32_t level, uint32_t layer, float u, float v, const int *offset, bool linear,
      float *out)
{
   const int w = (int)(d->w >> level ? d->w >> level : 1);
   const int h = (int)(d->h >> level ? d->h >> level : 1);
   float x     = u * (float)w;
   float y     = v * (float)h;
   uint32_t t[4];
   unsigned i, k;
   if (!(x > -1e6f && x < 1e6f))
      x = 0.0f;
   if (!(y > -1e6f && y < 1e6f))
      y = 0.0f;
   if (!linear)
   {
      texel(d, level, layer, wrap((int)floorf(x) + offset[0], w, s->wrap[0]),
            wrap((int)floorf(y) + offset[1], h, s->wrap[1]), t);
      for (k = 0; k < 4; k++)
         out[k] = u2f(t[k]);
      return;
   }
   x -= 0.5f;
   y -= 0.5f;
   /* weights of eight bits */
   x = floorf(x * 256.0f + 0.5f) / 256.0f;
   y = floorf(y * 256.0f + 0.5f) / 256.0f;
   for (k = 0; k < 4; k++)
      out[k] = 0.0f;
   for (i = 0; i < 4; i++)
   {
      const float fx = x - floorf(x);
      const float fy = y - floorf(y);
      const float weight = (i & 1 ? fx : 1.0f - fx) * (i & 2 ? fy : 1.0f - fy);
      if (weight == 0.0f)
         continue;
      texel(d, level, layer, wrap((int)floorf(x) + (int)(i & 1) + offset[0], w, s->wrap[0]),
            wrap((int)floorf(y) + (int)(i >> 1) + offset[1], h, s->wrap[1]), t);
      for (k = 0; k < 4; k++)
         out[k] += weight * u2f(t[k]);
   }
}

static void swizzle(const struct mock_texture_desc *d, const uint32_t *in, uint32_t *out)
{
   unsigned k;
   for (k = 0; k < 4; k++)
   {
      const unsigned s = (d->swizzle >> (3 * k)) & 7;
      out[k] = s == DkImageSwizzle_Zero ? 0 : s == DkImageSwizzle_One ? f2u(1.0f) :
         in[s - DkImageSwizzle_Red];
   }
}

static void draw_tex(void *ud, struct gm_tex *t)
{
   struct draw *d = (struct draw*)ud;
   struct mock_gfx *g = d->g;
   struct mock_texture_desc im[GM_LANES];
   struct mock_sampler_desc sm[GM_LANES];
   float rho = 0.0f;
   unsigned l, k;
   for (l = 0; l < GM_LANES; l++)
   {
      const uint32_t image   = t->handle[l] & 0xFFFFF;
      const uint32_t sampler = t->handle[l] >> 20;
      const uint8_t *p;
      memset(&im[l], 0, sizeof(im[l]));
      memset(&sm[l], 0, sizeof(sm[l]));
      if (!((t->mask >> l) & 1))
         continue;
      p = image < g->num_images ? mock_memory(g->image_set + image * 32u, 32) : NULL;
      if (p)
         memcpy(&im[l], p, sizeof(im[l]));
      if (im[l].magic != MOCK_TEXTURE)
      {
         mock_error("image descriptor %u is not one", image);
         memset(&im[l], 0, sizeof(im[l]));
      }
      p = sampler < g->num_samplers ? mock_memory(g->sampler_set + sampler * 32u, 32) : NULL;
      if (p)
         memcpy(&sm[l], p, sizeof(sm[l]));
      if (sm[l].magic != MOCK_SAMPLER)
         mock_error("sampler descriptor %u is not one", sampler);
      if (im[l].magic && im[l].type != DkImageType_Buffer)
      {
         MOCK_CHECK(t->array == (im[l].type == DkImageType_2DArray)
               || t->kind == GM_TEX_SIZE, ("a texture sampled as another type"));
         use_sampled(g, im[l].address);
      }
   }
   if (t->kind == GM_TEX_SAMPLE && t->mask == 15 && im[0].magic)
   {
      const float w  = (float)im[0].w;
      const float h  = (float)im[0].h;
      const float ux = (u2f(t->coord[1][0]) - u2f(t->coord[0][0])) * w;
      const float vx = (u2f(t->coord[1][1]) - u2f(t->coord[0][1])) * h;
      const float uy = (u2f(t->coord[2][0]) - u2f(t->coord[0][0])) * w;
      const float vy = (u2f(t->coord[2][1]) - u2f(t->coord[0][1])) * h;
      const float a  = ux * ux + vx * vx;
      const float b  = uy * uy + vy * vy;
      rho = a > b ? a : b;
   }
   for (l = 0; l < GM_LANES; l++)
   {
      uint32_t c[4];
      if (!im[l].magic)
      {
         memset(t->out[l], 0, sizeof(t->out[l]));
         continue;
      }
      if (t->kind == GM_TEX_SIZE)
      {
         const uint32_t level = t->lod[l];
         t->out[l][0] = im[l].w >> level ? im[l].w >> level : 1;
         t->out[l][1] = im[l].h >> level ? im[l].h >> level : 1;
         t->out[l][2] = im[l].layers;
         t->out[l][3] = im[l].levels;
         continue;
      }
      if (t->kind == GM_TEX_FETCH)
      {
         texel(&im[l], t->lod_mode == GM_LOD_GIVEN ? t->lod[l] : 0,
               t->array ? (t->layer[l] < im[l].layers ? t->layer[l] : im[l].layers - 1u) : 0,
               (int)t->coord[l][0] + t->offset[l][0],
               t->dims == 2 ? (int)t->coord[l][1] + t->offset[l][1] : 0, c);
         swizzle(&im[l], c, t->out[l]);
         continue;
      }
      {
         const float u        = u2f(t->coord[l][0]);
         const float v        = u2f(t->coord[l][1]);
         const uint32_t layer = t->array ? (t->layer[l] < im[l].layers ? t->layer[l]
               : im[l].layers - 1u) : 0;
         float lod = t->lod_mode == GM_LOD_ZERO ? 0.0f : t->lod_mode == GM_LOD_GIVEN ?
            u2f(t->lod[l]) : rho > 0.0f ? 0.5f * log2f(rho) : -100.0f;
         float a[4], b[4];
         if (t->lod_mode == GM_LOD_BIAS)
            lod += u2f(t->lod[l]);
         if (t->lod_mode != GM_LOD_ZERO)
            lod += sm[l].bias;
         lod = clampf(lod, sm[l].lod_min, sm[l].lod_max);
         if (lod <= 0.0f)
            sample_level(&im[l], &sm[l], 0, layer, u, v, t->offset[l],
                  sm[l].mag == DkFilter_Linear, a);
         else
         {
            const bool linear = sm[l].min == DkFilter_Linear;
            const float top   = (float)(im[l].levels - 1);
            lod = lod > top ? top : lod;
            if (sm[l].mip == DkMipFilter_None)
               lod = 0.0f;
            if (sm[l].mip == DkMipFilter_Linear)
            {
               const uint32_t low = (uint32_t)lod;
               const float part   = floorf((lod - (float)low) * 256.0f) / 256.0f;
               sample_level(&im[l], &sm[l], low, layer, u, v, t->offset[l], linear, a);
               if (part > 0.0f)
               {
                  sample_level(&im[l], &sm[l], low + 1, layer, u, v, t->offset[l], linear, b);
                  for (k = 0; k < 4; k++)
                     a[k] += part * (b[k] - a[k]);
               }
            }
            else
               sample_level(&im[l], &sm[l], (uint32_t)(ceilf(lod + 0.5f) - 1.0f), layer, u, v,
                     t->offset[l], linear, a);
         }
         for (k = 0; k < 4; k++)
            c[k] = f2u(a[k]);
         swizzle(&im[l], c, t->out[l]);
      }
   }
}

static uint8_t *draw_mem(void *ud, uint64_t address, uint32_t size)
{
   const struct draw *d       = (const struct draw*)ud;
   const DkBufExtents *buffers = d->g->storage[d->stage];
   unsigned i;
   for (i = 0; i < 16; i++)
      if (address >= buffers[i].addr && address + size <= buffers[i].addr + buffers[i].size)
         return mock_memory(address, size);
   return NULL;
}

/* ---- vertices */

static uint32_t fetch_attribute(const struct draw *d, unsigned lane, unsigned location,
      unsigned component)
{
   const DkVtxAttribState *a = &d->g->attributes[location];
   const unsigned stream     = a->bufferId < MOCK_STREAMS ? a->bufferId : 0;
   const DkVtxBufferState *b = &d->g->streams[stream];
   const DkBufExtents *from  = &d->g->vertices[stream];
   const uint32_t which      = b->divisor ? d->instance / b->divisor : d->index[lane];
   const uint64_t address    = from->addr + (uint64_t)which * b->stride + a->offset;
   unsigned count, bytes;
   const uint8_t *p;
   uint32_t v;
   if (a->isFixed)
      return component == 3 ? f2u(1.0f) : 0;
   switch (a->size)
   {
      case DkVtxAttribSize_1x32: count = 1; bytes = 4; break;
      case DkVtxAttribSize_2x32: count = 2; bytes = 4; break;
      case DkVtxAttribSize_3x32: count = 3; bytes = 4; break;
      case DkVtxAttribSize_4x32: count = 4; bytes = 4; break;
      case DkVtxAttribSize_1x16: count = 1; bytes = 2; break;
      case DkVtxAttribSize_2x16: count = 2; bytes = 2; break;
      case DkVtxAttribSize_3x16: count = 3; bytes = 2; break;
      case DkVtxAttribSize_4x16: count = 4; bytes = 2; break;
      case DkVtxAttribSize_1x8:  count = 1; bytes = 1; break;
      case DkVtxAttribSize_2x8:  count = 2; bytes = 1; break;
      case DkVtxAttribSize_3x8:  count = 3; bytes = 1; break;
      default:                   count = 4; bytes = 1; break;
   }
   if (component >= count)
      return component < 3 ? 0 :
         a->type == DkVtxAttribType_Uint || a->type == DkVtxAttribType_Sint ? 1 : f2u(1.0f);
   if (address + (uint64_t)count * bytes > from->addr + from->size
         || !(p = mock_memory(address + component * bytes, bytes)))
   {
      mock_error("vertex %u is out of its buffer", which);
      return 0;
   }
   v = bytes == 4 ? rd32(p) : bytes == 2 ? rd16(p) : p[0];
   switch (a->type)
   {
      case DkVtxAttribType_Float:
         return bytes == 2 ? f2u(half_to_float((uint16_t)v)) : v;
      case DkVtxAttribType_Unorm:
         return f2u((float)v / (bytes == 2 ? 65535.0f : 255.0f));
      case DkVtxAttribType_Snorm:
         return f2u(clampf(bytes == 2 ? (float)(int16_t)v / 32767.0f : (float)(int8_t)v / 127.0f,
                  -1.0f, 1.0f));
      case DkVtxAttribType_Sint:
         return bytes == 2 ? (uint32_t)(int16_t)v : bytes == 1 ? (uint32_t)(int8_t)v : v;
      case DkVtxAttribType_Uint:
         return v;
      default:
         mock_error("attribute type %u", (unsigned)a->type);
         return 0;
   }
}

/* Exact where the three are one value */
static double interpolate(const double *weights, double a, double b, double c)
{
   return a + weights[1] * (b - a) + weights[2] * (c - a);
}

/* What the pixel being run reads, or the vertex */
static uint32_t draw_attr(void *ud, unsigned lane, uint32_t address, unsigned mode)
{
   const struct draw *d = (const struct draw*)ud;
   const uint32_t at    = (address / 4) & 255;
   double v;
   if (d->stage == 0)
   {
      if (address == 0x2FC)
         return d->index[lane];
      if (address == 0x2F8)
         return d->instance;
      if (address >= 0x80 && address < 0x180)
         return fetch_attribute(d, lane, (address - 0x80) / 16, (address / 4) & 3);
      mock_error("vertex input %x", address);
      return 0;
   }
   if (address >= 0x70 && address < 0x80)
      return f2u(d->frag[lane][at & 3]);
   if (address == 0x3FC)
      return d->front;
   if (mode == 2)
      return f2u(d->v[2]->a[at]);
   v = interpolate(d->bary[lane], d->v[0]->a[at] * d->over_w[0], d->v[1]->a[at] * d->over_w[1],
         d->v[2]->a[at] * d->over_w[2]);
   /* over w as the interpolator leaves it, or as it is */
   return f2u((float)(mode == 1 ? v : v / d->frag[lane][3]));
}

static void draw_out(void *ud, unsigned lane, uint32_t address, uint32_t value)
{
   const struct draw *d = (const struct draw*)ud;
   if (d->out[lane])
      d->out[lane]->a[(address / 4) & 255] = u2f(value);
}

static bool run_vertices(struct draw *d, const uint32_t *indices, uint32_t n, struct vertex *out)
{
   static struct gm_quad q;
   char err[256];
   uint32_t i, l;
   d->stage = 0;
   for (i = 0; i < n; i += GM_LANES)
   {
      unsigned mask = 0;
      memset(q.p, 0, sizeof(q.p));
      memset(q.cc, 0, sizeof(q.cc));
      q.killed = 0;
      q.steps  = 0;
      for (l = 0; l < GM_LANES; l++)
      {
         d->index[l] = indices[i + l < n ? i + l : i];
         d->out[l]   = i + l < n ? &out[i + l] : NULL;
         if (i + l < n)
         {
            memset(&out[i + l], 0, sizeof(out[i + l]));
            mask |= 1u << l;
         }
      }
      if (gm_run(d->vs->shader, &d->env[0], &q, 15, err, sizeof(err)))
      {
         mock_error("vertex shader: %s", err);
         return false;
      }
      (void)mask;
   }
   return true;
}

/* ---- pixels */

static bool compare(DkCompareOp op, float a, float b)
{
   switch (op)
   {
      case DkCompareOp_Never:    return false;
      case DkCompareOp_Less:     return a < b;
      case DkCompareOp_Equal:    return a == b;
      case DkCompareOp_Lequal:   return a <= b;
      case DkCompareOp_Greater:  return a > b;
      case DkCompareOp_NotEqual: return a != b;
      case DkCompareOp_Gequal:   return a >= b;
      default:                   return true;
   }
}

static float quantize_depth(uint32_t format, float z)
{
   if (format == DkImageFormat_Z16)
      return (float)rint(z * 65535.0f) / 65535.0f;
   return z;
}

static bool depth_test(const struct draw *d, int x, int y, float z)
{
   const DkDepthStencilState *s = &d->g->depth_state;
   uint8_t *p;
   uint32_t v;
   if (!d->depth.mem || !s->depthTestEnable)
      return true;
   p = d->depth.mem + (size_t)y * d->depth.pitch
      + (size_t)x * mock_format(d->depth.format).bytes;
   if (d->depth.format == DkImageFormat_Z16)
      v = f2u((float)rd16(p) / 65535.0f);
   else
      v = rd32(p);
   z = quantize_depth(d->depth.format, z);
   if (!compare(s->depthCompareOp, z, u2f(v)))
      return false;
   if (s->depthWriteEnable)
   {
      if (d->depth.format == DkImageFormat_Z16)
      {
         const uint16_t w = (uint16_t)rint(z * 65535.0f);
         memcpy(p, &w, 2);
      }
      else
         memcpy(p, &z, 4);
   }
   return true;
}

static void blend_factor(DkBlendFactor f, const float *src, const float *src1, const float *dst,
      float *out)
{
   unsigned i;
   for (i = 0; i < 4; i++)
   {
      switch (f)
      {
         case DkBlendFactor_Zero:         out[i] = 0.0f; break;
         case DkBlendFactor_One:          out[i] = 1.0f; break;
         case DkBlendFactor_SrcColor:     out[i] = src[i]; break;
         case DkBlendFactor_InvSrcColor:  out[i] = 1.0f - src[i]; break;
         case DkBlendFactor_SrcAlpha:     out[i] = src[3]; break;
         case DkBlendFactor_InvSrcAlpha:  out[i] = 1.0f - src[3]; break;
         case DkBlendFactor_DstAlpha:     out[i] = dst[3]; break;
         case DkBlendFactor_InvDstAlpha:  out[i] = 1.0f - dst[3]; break;
         case DkBlendFactor_DstColor:     out[i] = dst[i]; break;
         case DkBlendFactor_InvDstColor:  out[i] = 1.0f - dst[i]; break;
         case DkBlendFactor_Src1Alpha:    out[i] = src1[3]; break;
         case DkBlendFactor_InvSrc1Alpha: out[i] = 1.0f - src1[3]; break;
         default:
            mock_error("blend factor %u", (unsigned)f);
            out[i] = 1.0f;
            break;
      }
   }
}

static uint32_t logic_op(DkLogicOp op, uint32_t s, uint32_t d)
{
   uint32_t v = 0;
   /* the op's bits are its truth table: s and d, s alone, d alone, neither */
   static const uint8_t table[16] = {
      0x0, 0x8, 0x4, 0xC, 0x2, 0xA, 0x6, 0xE, 0x1, 0x9, 0x5, 0xD, 0x3, 0xB, 0x7, 0xF
   };
   const unsigned t = table[op & 15];
   if (t & 8)
      v |= s & d;
   if (t & 4)
      v |= s & ~d;
   if (t & 2)
      v |= ~s & d;
   if (t & 1)
      v |= ~s & ~d;
   return v;
}

static void write_color(uint32_t format, uint8_t *p, const float *c, uint32_t mask)
{
   uint32_t v[4];
   unsigned i;
   switch (format)
   {
      case DkImageFormat_RGBA8_Unorm:
      case DkImageFormat_BGRA8_Unorm:
         for (i = 0; i < 4; i++)
            if ((mask >> i) & 1)
               p[format == DkImageFormat_BGRA8_Unorm && i < 3 ? 2 - i : i] =
                  (uint8_t)rint(clampf(c[i], 0.0f, 1.0f) * 255.0f);
         break;
      case DkImageFormat_RGB10A2_Unorm:
      {
         uint32_t w = rd32(p);
         for (i = 0; i < 3; i++)
            if ((mask >> i) & 1)
               w = (w & ~(1023u << (10 * i)))
                  | (uint32_t)rint(clampf(c[i], 0.0f, 1.0f) * 1023.0f) << (10 * i);
         if (mask & 8)
            w = (w & 0x3FFFFFFFu) | (uint32_t)rint(clampf(c[3], 0.0f, 1.0f) * 3.0f) << 30;
         memcpy(p, &w, 4);
         break;
      }
      case DkImageFormat_RGBA16_Float:
      case DkImageFormat_RG16_Float:
         for (i = 0; i < (format == DkImageFormat_RG16_Float ? 2u : 4u); i++)
            if ((mask >> i) & 1)
            {
               const uint16_t h = float_to_half(c[i]);
               memcpy(p + 2 * i, &h, 2);
            }
         break;
      case DkImageFormat_R16_Unorm:
         if (mask & 1)
         {
            const uint16_t h = (uint16_t)rint(clampf(c[0], 0.0f, 1.0f) * 65535.0f);
            memcpy(p, &h, 2);
         }
         break;
      case DkImageFormat_R32_Float:
         if (mask & 1)
            memcpy(p, &c[0], 4);
         break;
      default:
         (void)v;
         mock_error("drawing format %u is not in the mock", format);
         break;
   }
}

static void draw_pixel(const struct draw *d, int x, int y, const float *src, const float *src1)
{
   const struct mock_gfx *g = d->g;
   const uint32_t format    = d->color.format;
   const uint32_t mask      = g->write.masks & 15;
   uint8_t *p;
   uint32_t t[4];
   float dst[4], out[4];
   unsigned i;
   if (!d->color.mem || !mask)
      return;
   p = d->color.mem + (size_t)y * d->color.pitch + (size_t)x * mock_format(format).bytes;
   if (g->color_state.logicOp != DkLogicOp_Copy && !g->color_state.blendEnableMask)
   {
      if (format != DkImageFormat_RGBA8_Unorm)
      {
         mock_error("a logic op on format %u", format);
         return;
      }
      for (i = 0; i < 4; i++)
         if ((mask >> i) & 1)
            p[i] = (uint8_t)logic_op(g->color_state.logicOp,
                  (uint32_t)rint(clampf(src[i], 0.0f, 1.0f) * 255.0f), p[i]);
      return;
   }
   if (!g->color_state.blendEnableMask)
   {
      write_color(format, p, src, mask);
      return;
   }
   {
      const bool fixed = format == DkImageFormat_RGBA8_Unorm
         || format == DkImageFormat_BGRA8_Unorm || format == DkImageFormat_RGB10A2_Unorm;
      float s[4], s1[4], fs[4], fd[4], fsa[4], fda[4];
      decode(format, p, 0, 0, t);
      for (i = 0; i < 4; i++)
      {
         dst[i] = u2f(t[i]);
         s[i]   = fixed ? clampf(src[i], 0.0f, 1.0f) : src[i];
         s1[i]  = fixed ? clampf(src1[i], 0.0f, 1.0f) : src1[i];
      }
      blend_factor(g->blend.srcColorBlendFactor, s, s1, dst, fs);
      blend_factor(g->blend.dstColorBlendFactor, s, s1, dst, fd);
      blend_factor(g->blend.srcAlphaBlendFactor, s, s1, dst, fsa);
      blend_factor(g->blend.dstAlphaBlendFactor, s, s1, dst, fda);
      for (i = 0; i < 4; i++)
      {
         const DkBlendOp op = i < 3 ? g->blend.colorBlendOp : g->blend.alphaBlendOp;
         const float a      = s[i] * (i < 3 ? fs[i] : fsa[i]);
         const float b      = dst[i] * (i < 3 ? fd[i] : fda[i]);
         if (op != DkBlendOp_Add && op != DkBlendOp_RevSub)
            mock_error("blend op %u", (unsigned)op);
         out[i] = op == DkBlendOp_Add ? a + b : b - a;
      }
      write_color(format, p, out, mask);
   }
}

/* The pixels of a quad covered, at x and y (even) */
static bool shade_quad(struct draw *d, int x, int y, unsigned covered)
{
   static struct gm_quad q;
   struct mock_gfx *g     = d->g;
   const uint32_t targets = d->fs->sph[18];
   const bool has_depth   = (d->fs->sph[19] >> 1) & 1;
   unsigned l, k, count = 0;
   char err[256];
   if (d->early)
      for (l = 0; l < GM_LANES; l++)
         if (((covered >> l) & 1)
               && !depth_test(d, x + (int)(l & 1), y + (int)(l >> 1), d->frag[l][2]))
            covered &= ~(1u << l);
   if (!covered)
      return true;
   memset(q.p, 0, sizeof(q.p));
   memset(q.cc, 0, sizeof(q.cc));
   q.killed          = 0;
   q.steps           = 0;
   d->stage          = 1;
   d->env[1].helpers = ~covered & 15;
   if (gm_run(d->fs->shader, &d->env[1], &q, 15, err, sizeof(err)))
   {
      mock_error("pixel shader: %s", err);
      return false;
   }
   MOCK_CHECK(!q.undefined, ("a pixel shader reads a register never written, at %u",
         (unsigned)q.undefined_pc));
   for (k = 0; k < 32; k++)
      count += (targets >> k) & 1;
   covered &= ~q.killed;
   for (l = 0; l < GM_LANES; l++)
   {
      const int px = x + (int)(l & 1);
      const int py = y + (int)(l >> 1);
      float c[2][4];
      unsigned r = 0;
      if (!((covered >> l) & 1))
         continue;
      if (!d->early)
      {
         float z = d->frag[l][2];
         if (has_depth)
            z = clampf(u2f(q.r[l][count + 1]), g->viewport.near < g->viewport.far
                  ? g->viewport.near : g->viewport.far, g->viewport.near < g->viewport.far
                  ? g->viewport.far : g->viewport.near);
         if (!depth_test(d, px, py, z))
            continue;
      }
      g->samples++;
      mock.num_pixels++;
      for (k = 0; k < 8; k++)
         c[k >> 2][k & 3] = (targets >> k) & 1 ? u2f(q.r[l][r++]) : (k & 3) == 3 ? 1.0f : 0.0f;
      draw_pixel(d, px, py, c[0], c[1]);
   }
   return true;
}

/* A triangle with its w all positive */
static bool raster(struct draw *d, const struct vertex *const *v)
{
   const struct mock_gfx *g = d->g;
   const DkViewport *vp     = &g->viewport;
   double px[3], py[3], pz[3], pw[3];
   int64_t fx[3], fy[3];
   int64_t area;
   int x0, y0, x1, y1, x, y;
   unsigned i;
   bool swap;
   for (i = 0; i < 3; i++)
   {
      const float *p = &v[i]->a[0x70 / 4];
      pw[i] = 1.0 / p[3];
      px[i] = vp->x + (p[0] * pw[i] + 1.0) * 0.5 * vp->width;
      /* the device's origin is the upper left, clip space's y up */
      py[i] = vp->y + ((g->turned ? p[1] : -p[1]) * pw[i] + 1.0) * 0.5 * vp->height;
      pz[i] = vp->near + p[2] * pw[i] * (vp->far - vp->near);
      if (!(fabs(px[i]) < 1e6 && fabs(py[i]) < 1e6))
         return true;
      fx[i] = (int64_t)rint(px[i] * 256.0);
      fy[i] = (int64_t)rint(py[i] * 256.0);
   }
   area = (fx[1] - fx[0]) * (fy[2] - fy[0]) - (fx[2] - fx[0]) * (fy[1] - fy[0]);
   if (!area)
      return true;
   /* counter clockwise as seen with the first row at the top */
   d->front = (area < 0) == (g->rasterizer.frontFace == DkFrontFace_CCW) ? ~0u : 0;
   if (g->rasterizer.cullMode & (d->front ? DkFace_Front : DkFace_Back))
      return true;
   mock.num_triangles++;
   swap = area < 0;
   if (swap)
   {
      int64_t t = fx[1]; fx[1] = fx[2]; fx[2] = t;
      t = fy[1]; fy[1] = fy[2]; fy[2] = t;
      area = -area;
   }
   /* the scissor, the target and the viewport */
   x0 = (int)g->scissor.x;
   y0 = (int)g->scissor.y;
   x1 = (int)(g->scissor.x + g->scissor.width);
   y1 = (int)(g->scissor.y + g->scissor.height);
   {
      const struct target *t = d->color.mem ? &d->color : &d->depth;
      const int64_t minx = fx[0] < fx[1] ? (fx[0] < fx[2] ? fx[0] : fx[2])
         : (fx[1] < fx[2] ? fx[1] : fx[2]);
      const int64_t maxx = fx[0] > fx[1] ? (fx[0] > fx[2] ? fx[0] : fx[2])
         : (fx[1] > fx[2] ? fx[1] : fx[2]);
      const int64_t miny = fy[0] < fy[1] ? (fy[0] < fy[2] ? fy[0] : fy[2])
         : (fy[1] < fy[2] ? fy[1] : fy[2]);
      const int64_t maxy = fy[0] > fy[1] ? (fy[0] > fy[2] ? fy[0] : fy[2])
         : (fy[1] > fy[2] ? fy[1] : fy[2]);
#define MOCK_MAX(a, b) if ((b) > (a)) (a) = (b)
#define MOCK_MIN(a, b) if ((b) < (a)) (a) = (b)
      MOCK_MIN(x1, (int)t->w);
      MOCK_MIN(y1, (int)t->h);
      MOCK_MAX(x0, (int)floorf(vp->x));
      MOCK_MAX(y0, (int)floorf(vp->y));
      MOCK_MIN(x1, (int)ceilf(vp->x + vp->width));
      MOCK_MIN(y1, (int)ceilf(vp->y + vp->height));
      MOCK_MAX(x0, (int)(minx >> 8));
      MOCK_MAX(y0, (int)(miny >> 8));
      MOCK_MIN(x1, (int)(maxx >> 8) + 1);
      MOCK_MIN(y1, (int)(maxy >> 8) + 1);
   }
   d->v[0] = v[0];
   d->v[1] = v[1];
   d->v[2] = v[2];
   for (i = 0; i < 3; i++)
      d->over_w[i] = pw[i];
   for (y = y0 & ~1; y < y1; y += 2)
      for (x = x0 & ~1; x < x1; x += 2)
      {
         unsigned covered = 0;
         unsigned l;
         for (l = 0; l < GM_LANES; l++)
         {
            const int qx     = x + (int)(l & 1);
            const int qy     = y + (int)(l >> 1);
            const int64_t cx = (int64_t)qx * 256 + 128;
            const int64_t cy = (int64_t)qy * 256 + 128;
            int64_t e[3];
            bool in = true;
            for (i = 0; i < 3; i++)
            {
               const unsigned a = (i + 1) % 3;
               const unsigned b = (i + 2) % 3;
               const int64_t dx = fx[b] - fx[a];
               const int64_t dy = fy[b] - fy[a];
               e[i] = dx * (cy - fy[a]) - dy * (cx - fx[a]);
               /* an edge's own pixels are the top and left ones' */
               if (e[i] < 0 || (!e[i] && !(dy < 0 || (!dy && dx > 0))))
                  in = false;
            }
            if (swap)
            {
               const int64_t t = e[1]; e[1] = e[2]; e[2] = t;
            }
            {
               double z;
               for (i = 0; i < 3; i++)
                  d->bary[l][i] = (double)e[i] / (double)area;
               z             = interpolate(d->bary[l], pz[0], pz[1], pz[2]);
               d->frag[l][0] = (float)qx + 0.5f;
               d->frag[l][1] = (float)qy + 0.5f;
               d->frag[l][2] = clampf((float)z, vp->near < vp->far ? vp->near : vp->far,
                     vp->near < vp->far ? vp->far : vp->near);
               d->frag[l][3] = (float)interpolate(d->bary[l], pw[0], pw[1], pw[2]);
            }
            if (in && qx >= x0 && qx < x1 && qy >= y0 && qy < y1)
               covered |= 1u << l;
         }
         if (covered && !shade_quad(d, x, y, covered))
            return false;
      }
   return true;
}

/* A vertex's distance to a plane: before the eye, the clip distances the
 * shader writes, and far out of the viewport */
static float plane(const struct draw *d, const struct vertex *v, unsigned i)
{
   const float *p = &v->a[0x70 / 4];
   const float guard = 64.0f;
   switch (i)
   {
      case 0:  return p[3] - 1e-5f;
      case 1:  return p[0] + guard * p[3];
      case 2:  return guard * p[3] - p[0];
      case 3:  return p[1] + guard * p[3];
      case 4:  return guard * p[3] - p[1];
      default:
         return (d->vs->sph[18] >> (i - 5)) & 1 ? v->a[(0x2C0 + 4 * (i - 5)) / 4] : 1.0f;
   }
}

static bool draw_triangle(struct draw *d, const struct vertex *a, const struct vertex *b,
      const struct vertex *c)
{
   static struct vertex pool[2][32];
   const struct vertex *poly[32];
   const struct vertex *tri[3];
   unsigned n = 3;
   unsigned i, k, side = 0;
   poly[0] = a;
   poly[1] = b;
   poly[2] = c;
   for (i = 0; i < 13; i++)
   {
      struct vertex *out = pool[side];
      const struct vertex *next[32];
      unsigned m = 0, made = 0;
      bool cut = false;
      for (k = 0; k < n; k++)
         if (!(plane(d, poly[k], i) >= 0.0f))
            cut = true;
      if (!cut)
         continue;
      for (k = 0; k < n; k++)
      {
         const struct vertex *p = poly[k];
         const struct vertex *q = poly[(k + 1) % n];
         const float dp         = plane(d, p, i);
         const float dq         = plane(d, q, i);
         if (dp >= 0.0f)
            next[m++] = p;
         if ((dp >= 0.0f) != (dq >= 0.0f))
         {
            const float t = dp / (dp - dq);
            unsigned j;
            for (j = 0; j < 256; j++)
               out[made].a[j] = p->a[j] + t * (q->a[j] - p->a[j]);
            next[m++] = &out[made++];
         }
      }
      n = m;
      if (n < 3)
         return true;
      /* those kept are copied out of the pool the next plane cuts into */
      for (k = 0; k < n; k++)
      {
         if (next[k] >= pool[side ^ 1] && next[k] < pool[side ^ 1] + 32)
         {
            out[made] = *next[k];
            next[k]   = &out[made++];
         }
         poly[k] = next[k];
      }
      side ^= 1;
   }
   for (k = 2; k < n; k++)
   {
      tri[0] = poly[0];
      tri[1] = poly[k - 1];
      tri[2] = poly[k];
      if (!raster(d, tri))
         return false;
   }
   return true;
}

/* ---- draws */

static bool bind_target(const struct mock_view *v, struct target *t)
{
   struct mock_level level;
   uint8_t *mem = mock_memory(v->image.address, v->image.size);
   if (!mem)
   {
      mock_error("drawing into memory that is gone");
      return false;
   }
   mock_level(&v->image, v->level, &level);
   t->mem    = mem + v->layer * v->image.layer_size + level.offset;
   t->pitch  = level.pitch;
   t->w      = level.w;
   t->h      = level.h;
   t->format = v->image.format;
   return true;
}

static bool setup_draw(struct mock_gfx *g, struct draw *d)
{
   static const uint32_t bases[2] = {0x010, 0x690};
   unsigned s, i;
   memset(d, 0, sizeof(*d));
   d->g  = g;
   d->vs = program_of(&g->shaders[0]);
   d->fs = program_of(&g->shaders[1]);
   if (!d->vs || !d->fs)
   {
      mock_error("a draw without its shaders");
      return false;
   }
   if (!g->has_color && !g->has_depth)
   {
      mock_error("a draw into nothing");
      return false;
   }
   if (g->has_color && !bind_target(&g->color, &d->color))
      return false;
   if (g->has_depth && !bind_target(&g->depth, &d->depth))
      return false;
   for (s = 0; s < 2; s++)
   {
      struct gm_env *e = &d->env[s];
      const uint32_t at = bases[s] / 4;
      e->ud         = d;
      e->attr       = draw_attr;
      e->out        = draw_out;
      e->tex        = draw_tex;
      e->mem        = draw_mem;
      e->cb[0]      = (const uint8_t*)d->cb0[s];
      e->cb_size[0] = sizeof(d->cb0[s]);
      for (i = 0; i < DK_NUM_TEXTURE_BINDINGS; i++)
         d->cb0[s][at + i] = g->textures[s][i];
      for (i = 0; i < 16; i++)
      {
         d->cb0[s][at + 40 + i * 4]     = (uint32_t)g->storage[s][i].addr;
         d->cb0[s][at + 40 + i * 4 + 1] = (uint32_t)(g->storage[s][i].addr >> 32);
         d->cb0[s][at + 40 + i * 4 + 2] = g->storage[s][i].size;
         if (!g->uniforms[s][i].size)
            continue;
         e->cb[i + 2]      = mock_memory(g->uniforms[s][i].addr, g->uniforms[s][i].size);
         e->cb_size[i + 2] = g->uniforms[s][i].size;
         if (!e->cb[i + 2])
         {
            mock_error("a uniform buffer in memory that is gone");
            return false;
         }
      }
   }
   /* tested before shading where the shader asks for it, or it cannot show:
    * without discards, depth or writes of its own */
   d->early = ((const uint8_t*)&g->shaders[1].program[6])[1]
      || !((d->fs->sph[0] >> 15) & 3 || (d->fs->sph[19] >> 1) & 1);
   return true;
}

static void run_draw(struct mock_gfx *g, const struct mock_cmd *cmd)
{
   static struct draw d;
   const bool indexed = cmd->op == MOCK_DRAW_INDEXED;
   const uint32_t n   = cmd->b;
   uint32_t *index;
   struct vertex *v;
   uint8_t *cut;
   const uint8_t *from = NULL;
   uint32_t i, instance;
   mock.num_draws++;
   if (!n || !setup_draw(g, &d))
      return;
   if (g->has_color)
      use_drawn(g, g->color.image.address, "the colour target is");
   if (g->has_depth)
      use_drawn(g, g->depth.image.address, "the depth target is");
   if (g->storage_pushed == g->shader_inval)
   {
      mock_error("a storage buffer read from a stale cache");
      g->storage_pushed = 0;
   }
   g->storage_used = g->idle;
   if (indexed)
   {
      from = mock_memory(g->indices + (uint64_t)cmd->c * g->index_size, (uint64_t)n * g->index_size);
      if (!from)
      {
         mock_error("indices out of memory");
         return;
      }
   }
   index = (uint32_t*)malloc(n * sizeof(*index));
   cut   = (uint8_t*)calloc(n, 1);
   v     = (struct vertex*)malloc(n * sizeof(*v));
   for (i = 0; i < n; i++)
   {
      index[i] = !indexed ? cmd->c + i : g->index_size == 4 ? rd32(from + i * 4) : rd16(from + i * 2);
      if (indexed && g->restart && index[i] == g->restart_index)
      {
         cut[i]   = 1;
         index[i] = i ? index[i - 1] : 0;
         continue;
      }
      if (indexed)
         index[i] += (uint32_t)cmd->d;
   }
   for (instance = 0; instance < cmd->address; instance++)
   {
      d.instance = instance;
      if (!run_vertices(&d, index, n, v))
         break;
      if (cmd->a == DkPrimitive_Triangles)
      {
         for (i = 0; i + 3 <= n; i += 3)
            if (!draw_triangle(&d, &v[i], &v[i + 1], &v[i + 2]))
               break;
      }
      else if (cmd->a == DkPrimitive_TriangleStrip)
      {
         uint32_t len = 0;
         for (i = 0; i < n; i++)
         {
            if (cut[i])
            {
               len = 0;
               continue;
            }
            if (++len < 3)
               continue;
            /* odd ones turned round, the last vertex still last */
            if (!(len & 1 ? draw_triangle(&d, &v[i - 2], &v[i - 1], &v[i])
                     : draw_triangle(&d, &v[i - 1], &v[i - 2], &v[i])))
               break;
         }
      }
      else
         mock_error("primitive %u is not in the mock", cmd->a);
   }
   free(index);
   free(cut);
   free(v);
}

static void run_clear(struct mock_gfx *g, bool color, const float *value, uint32_t mask)
{
   const struct mock_view *view = color ? &g->color : &g->depth;
   struct target t;
   uint32_t layer, x, y;
   mock.num_clears++;
   if (!(color ? g->has_color : g->has_depth))
   {
      mock_error("clearing a target that is not there");
      return;
   }
   use_drawn(g, view->image.address, "a target cleared is");
   for (layer = 0; layer < view->image.layers; layer++)
   {
      struct mock_view one = *view;
      one.layer = layer;
      if (!bind_target(&one, &t))
         return;
      for (y = g->scissor.y; y < g->scissor.y + g->scissor.height && y < t.h; y++)
         for (x = g->scissor.x; x < g->scissor.x + g->scissor.width && x < t.w; x++)
         {
            uint8_t *p = t.mem + (size_t)y * t.pitch + (size_t)x * mock_format(t.format).bytes;
            if (color)
               write_color(t.format, p, value, mask);
            else if (t.format == DkImageFormat_Z16)
            {
               const uint16_t w = (uint16_t)rint(value[0] * 65535.0f);
               memcpy(p, &w, 2);
            }
            else
               memcpy(p, value, 4);
         }
   }
}

/* ---- copies */

static uint8_t *image_at(const struct mock_view *v, const DkImageRect *r, struct mock_level *l)
{
   const struct mock_format f = mock_format(v->image.format);
   uint8_t *mem               = mock_memory(v->image.address, v->image.size);
   if (!mem)
   {
      mock_error("copying an image whose memory is gone");
      return NULL;
   }
   mock_level(&v->image, v->level, l);
   if (((r->x + r->width + f.block - 1) / f.block) * f.bytes > l->pitch
         || (r->y + r->height + f.block - 1) / f.block > ((l->rows + 7) & ~7u))
   {
      mock_error("copying past the end of a level");
      return NULL;
   }
   return mem + (v->layer + r->z) * v->image.layer_size + l->offset + r->y / f.block * l->pitch
      + r->x / f.block * f.bytes;
}

static void run_copy(struct mock_gfx *g, const struct mock_cmd *cmd, const uint8_t *data)
{
   struct mock_copy c;
   struct mock_level sl, dl;
   const uint8_t *src;
   uint8_t *dst;
   uint32_t rows, bytes, y;
   memcpy(&c, data + cmd->data, sizeof(c));
   mock.num_copies++;
   {
      const struct mock_view *v  = cmd->op == MOCK_COPY_TO_BUFFER ? &c.src : &c.dst;
      const DkImageRect *r       = cmd->op == MOCK_COPY_TO_BUFFER ? &c.src_rect : &c.dst_rect;
      const struct mock_format f = mock_format(v->image.format);
      rows  = (r->height + f.block - 1) / f.block;
      bytes = (r->width + f.block - 1) / f.block * f.bytes;
   }
   memset(&sl, 0, sizeof(sl));
   memset(&dl, 0, sizeof(dl));
   if (cmd->op == MOCK_COPY_TO_IMAGE)
   {
      sl.pitch = c.buffer.rowLength ? c.buffer.rowLength : bytes;
      src      = mock_memory(c.buffer.addr, (uint64_t)sl.pitch * (rows - 1) + bytes);
   }
   else
   {
      src = image_at(&c.src, &c.src_rect, &sl);
      use_copied(g, c.src.image.address, false);
   }
   if (cmd->op == MOCK_COPY_TO_BUFFER)
   {
      dl.pitch = c.buffer.rowLength ? c.buffer.rowLength : bytes;
      dst      = mock_memory(c.buffer.addr, (uint64_t)dl.pitch * (rows - 1) + bytes);
   }
   else
   {
      dst = image_at(&c.dst, &c.dst_rect, &dl);
      use_copied(g, c.dst.image.address, true);
   }
   if (!src || !dst)
   {
      mock_error("a copy with memory that is gone");
      return;
   }
   for (y = 0; y < rows; y++)
      memmove(dst + (size_t)y * dl.pitch, src + (size_t)y * sl.pitch, bytes);
}

/* ---- lists */

struct mock_gfx *mock_gfx_create(void)
{
   struct mock_gfx *g = (struct mock_gfx*)calloc(1, sizeof(*g));
   g->frag = g->idle = g->full = g->inval = g->shader_inval = 1;
   s_only_gfx = g;
   return g;
}

void mock_gfx_destroy(struct mock_gfx *g)
{
   if (s_only_gfx == g)
      s_only_gfx = NULL;
   free(g);
}

void mock_run_list(struct mock_gfx *g, const struct mock_list *list)
{
   const uint8_t *data = list->data;
   uint32_t i;
   for (i = 0; i < list->n; i++)
   {
      const struct mock_cmd *c = &list->cmds[i];
      const uint8_t *p         = data + c->data;
      switch (c->op)
      {
         case MOCK_NOTHING:
            break;
         case MOCK_BARRIER:
            if (c->a >= DkBarrier_Fragments)
               g->frag++;
            if (c->a >= DkBarrier_Primitives)
               g->idle++;
            if (c->a >= DkBarrier_Full)
               g->full++;
            if (c->a >= DkBarrier_Fragments)
               mock.num_barriers[c->a - DkBarrier_Fragments]++;
            if (c->b & DkInvalidateFlags_Image)
               g->inval++;
            if (c->b & DkInvalidateFlags_Shader)
               g->shader_inval++;
            break;
         case MOCK_SHADERS:
            memcpy(g->shaders, p, sizeof(g->shaders));
            break;
         case MOCK_UNIFORM:
            g->uniforms[c->a][c->b].addr = c->address;
            g->uniforms[c->a][c->b].size = c->c;
            break;
         case MOCK_STORAGE:
            g->storage[c->a][c->b].addr = c->address;
            g->storage[c->a][c->b].size = c->c;
            break;
         case MOCK_TEXTURES:
            memcpy(&g->textures[c->a][c->b], p, c->c * sizeof(uint32_t));
            break;
         case MOCK_IMAGE_SET:
            g->image_set  = c->address;
            g->num_images = c->a;
            break;
         case MOCK_SAMPLER_SET:
            g->sampler_set  = c->address;
            g->num_samplers = c->a;
            break;
         case MOCK_TARGETS:
         {
            struct mock_view v[2];
            memcpy(v, p, sizeof(v));
            g->color     = v[0];
            g->depth     = v[1];
            g->has_color = c->a;
            g->has_depth = c->b;
            break;
         }
         case MOCK_RASTERIZER:
            memcpy(&g->rasterizer, p, sizeof(g->rasterizer));
            break;
         case MOCK_COLOR:
            memcpy(&g->color_state, p, sizeof(g->color_state));
            break;
         case MOCK_WRITE:
            memcpy(&g->write, p, sizeof(g->write));
            break;
         case MOCK_BLEND:
            memcpy(&g->blend, p, sizeof(g->blend));
            break;
         case MOCK_DEPTH:
            memcpy(&g->depth_state, p, sizeof(g->depth_state));
            break;
         case MOCK_ATTRIBUTES:
            memcpy(g->attributes, p, c->a * sizeof(g->attributes[0]));
            break;
         case MOCK_STRIDE:
            memcpy(g->streams, p, c->a * sizeof(g->streams[0]));
            break;
         case MOCK_VERTICES:
            memcpy(g->vertices, p, c->a * sizeof(g->vertices[0]));
            break;
         case MOCK_INDICES:
            g->indices    = c->address;
            g->index_size = c->a;
            break;
         case MOCK_VIEWPORT:
            memcpy(&g->viewport, p, sizeof(g->viewport));
            break;
         case MOCK_SWIZZLE:
            g->turned = ((const DkViewportSwizzle*)p)->y == DkSwizzle_NegativeY;
            break;
         case MOCK_SCISSOR:
            memcpy(&g->scissor, p, sizeof(g->scissor));
            break;
         case MOCK_RESTART:
            g->restart       = c->a;
            g->restart_index = c->b;
            break;
         case MOCK_CLEAR_COLOR:
         case MOCK_CLEAR_DEPTH:
         {
            float value[4];
            memcpy(value, p, c->op == MOCK_CLEAR_COLOR ? 16 : 4);
            run_clear(g, c->op == MOCK_CLEAR_COLOR, value, c->a);
            break;
         }
         case MOCK_DRAW:
         case MOCK_DRAW_INDEXED:
            run_draw(g, c);
            break;
         case MOCK_PUSH:
         {
            uint8_t *to = mock_memory(c->address, c->a);
            MOCK_CHECK(to != NULL, ("pushing data out of memory"));
            MOCK_CHECK(g->storage_used != g->idle, ("data pushed before the draws are done"));
            if (to)
               memcpy(to, p, c->a);
            g->storage_pushed = g->shader_inval;
            break;
         }
         case MOCK_REPORT:
         {
            uint8_t *to = mock_memory(c->address, 16);
            MOCK_CHECK(to != NULL, ("a report out of memory"));
            if (to)
            {
               memcpy(to, &g->samples, 8);
               memset(to + 8, 0, 8);
            }
            break;
         }
         case MOCK_COPY_IMAGE:
         case MOCK_COPY_TO_IMAGE:
         case MOCK_COPY_TO_BUFFER:
            run_copy(g, c, data);
            break;
      }
   }
}
