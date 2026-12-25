/* SPDX-License-Identifier: GPL-2.0-or-later */
/* deko3d without a console (mock.h): devices, memory, images, command
 * buffers and queues. The drawing is in mock_draw.c. */

#include <math.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "mock_internal.h"

struct mock_state mock;

/* ---- reports */

void mock_error(const char *fmt, ...)
{
   va_list ap;
   mock.errors++;
   if (mock.errors > 40)
      return;
   fprintf(stderr, "deko3d mock: ");
   va_start(ap, fmt);
   vfprintf(stderr, fmt, ap);
   va_end(ap);
   fprintf(stderr, "\n");
}

unsigned mock_errors(void)
{
   return mock.errors;
}

void mock_print_counts(void)
{
   printf("deko3d lists=%lu draws=%lu triangles=%lu pixels=%lu clears=%lu copies=%lu "
         "barriers=%lu/%lu/%lu waits=%lu memory=%luMiB errors=%u\n", mock.num_lists,
         mock.num_draws, mock.num_triangles, mock.num_pixels, mock.num_clears, mock.num_copies,
         mock.num_barriers[0], mock.num_barriers[1], mock.num_barriers[2], mock.num_waits,
         (unsigned long)(mock.most_memory >> 20), mock.errors);
}

/* ---- devices */

DkDevice dkDeviceCreate(DkDeviceMaker const *maker)
{
   DkDevice dev = (DkDevice)calloc(1, sizeof(*dev));
   dev->maker = *maker;
   return dev;
}

void dkDeviceDestroy(DkDevice dev)
{
   if (dev->objects)
      mock_error("the device goes with %u objects left", dev->objects);
   free(dev);
}

/* ---- memory */

DkMemBlock dkMemBlockCreate(DkMemBlockMaker const *maker)
{
   DkMemBlock b;
   const uint32_t cpu = maker->flags & 3;
   unsigned i;
   MOCK_CHECK(maker->size && !(maker->size & (DK_MEMBLOCK_ALIGNMENT - 1)), ("block size %x",
         maker->size));
   for (i = 0; i < MOCK_BLOCKS && mock.blocks[i]; i++)
   {
   }
   if (i == MOCK_BLOCKS)
   {
      mock_error("too many memory blocks");
      return NULL;
   }
   b        = (DkMemBlock)calloc(1, sizeof(*b));
   b->dev   = maker->device;
   b->size  = maker->size;
   b->flags = maker->flags;
   b->gpu   = (uint8_t*)malloc(b->size);
   /* what was there before is anyone's */
   memset(b->gpu, 0xCD, b->size);
   if (cpu == DkMemAccess_Cached)
   {
      b->cached = (uint8_t*)malloc(b->size);
      b->line   = (uint8_t*)malloc(b->size);
      memcpy(b->cached, b->gpu, b->size);
      memcpy(b->line, b->gpu, b->size);
   }
   if (!mock.next_address)
      mock.next_address = 0x0000000500000000ull;
   b->address         = mock.next_address;
   mock.next_address += ((uint64_t)b->size + 0x3FFFFF) & ~0x1FFFFFull;
   mock.blocks[i]     = b;
   mock.memory       += b->size;
   if (mock.memory > mock.most_memory)
      mock.most_memory = mock.memory;
   b->dev->objects++;
   return b;
}

void dkMemBlockDestroy(DkMemBlock b)
{
   unsigned i;
   /* the lists still to run have to be done with it */
   if (mock.pending)
      mock_run_all();
   for (i = 0; i < MOCK_BLOCKS; i++)
      if (mock.blocks[i] == b)
         mock.blocks[i] = NULL;
   if (mock.last_block == b)
      mock.last_block = NULL;
   b->dev->objects--;
   mock.memory -= b->size;
   free(b->gpu);
   free(b->cached);
   free(b->line);
   free(b);
}

void *dkMemBlockGetCpuAddr(DkMemBlock b)
{
   if (!(b->flags & 3))
   {
      mock_error("the CPU's address of a block it has no access to");
      return NULL;
   }
   return b->cached ? b->cached : b->gpu;
}

DkGpuAddr dkMemBlockGetGpuAddr(DkMemBlock b)
{
   return b->address;
}

uint32_t dkMemBlockGetSize(DkMemBlock b)
{
   return b->size;
}

/* Lines the CPU wrote go to memory, then all are fetched again */
DkResult dkMemBlockFlushCpuCache(DkMemBlock b, uint32_t offset, uint32_t size)
{
   uint32_t i;
   MOCK_CHECK(offset + size <= b->size, ("cache range"));
   if (!b->cached)
      return DkResult_Success;
   for (i = offset & ~63u; i < offset + size; i += 64)
   {
      if (memcmp(b->cached + i, b->line + i, 64))
         memcpy(b->gpu + i, b->cached + i, 64);
      memcpy(b->cached + i, b->gpu + i, 64);
      memcpy(b->line + i, b->gpu + i, 64);
   }
   return DkResult_Success;
}

uint8_t *mock_memory(uint64_t address, uint64_t size)
{
   const DkMemBlock last = mock.last_block;
   unsigned i;
   if (last && address >= last->address && address + size <= last->address + last->size)
      return last->gpu + (address - last->address);
   for (i = 0; i < MOCK_BLOCKS; i++)
   {
      const DkMemBlock b = mock.blocks[i];
      if (b && address >= b->address && address + size <= b->address + b->size)
      {
         mock.last_block = b;
         return b->gpu + (address - b->address);
      }
   }
   return NULL;
}

/* ---- images */

struct mock_format mock_format(uint32_t format)
{
   struct mock_format f;
   memset(&f, 0, sizeof(f));
   f.block = 1;
   switch (format)
   {
      case DkImageFormat_R8_Unorm:
      case DkImageFormat_R8_Uint:      f.bytes = 1; f.target = 1; break;
      case DkImageFormat_R16_Unorm:
      case DkImageFormat_R16_Uint:     f.bytes = 2; f.target = 1; break;
      case DkImageFormat_R32_Float:
      case DkImageFormat_RG16_Float:
      case DkImageFormat_RGBA8_Unorm:
      case DkImageFormat_BGRA8_Unorm:
      case DkImageFormat_RGBA8_Uint:
      case DkImageFormat_RGB10A2_Unorm: f.bytes = 4; f.target = 1; break;
      case DkImageFormat_RG32_Uint:
      case DkImageFormat_RGBA16_Float: f.bytes = 8; f.target = 1; break;
      case DkImageFormat_Z16:          f.bytes = 2; f.depth = 1; break;
      case DkImageFormat_ZF32:
      case DkImageFormat_Z24S8:        f.bytes = 4; f.depth = 1; break;
      case DkImageFormat_ZF32_X24S8:   f.bytes = 8; f.depth = 1; break;
      case DkImageFormat_RGBA_BC1:     f.bytes = 8; f.block = 4; break;
      case DkImageFormat_RGBA_BC2:
      case DkImageFormat_RGBA_BC3:
      case DkImageFormat_RGBA_BC7_Unorm: f.bytes = 16; f.block = 4; break;
      default:
         mock_error("image format %u is not in the mock", format);
         f.bytes = 4;
         break;
   }
   return f;
}

static uint32_t at_least_1(uint32_t v)
{
   return v ? v : 1;
}

void mock_level(const struct mock_image *im, uint32_t level, struct mock_level *out)
{
   const struct mock_format f = mock_format(im->format);
   uint32_t offset            = 0;
   uint32_t i;
   for (i = 0;; i++)
   {
      out->w      = at_least_1(im->w >> i);
      out->h      = at_least_1(im->h >> i);
      out->pitch  = ((out->w + f.block - 1) / f.block * f.bytes + 63) & ~63u;
      out->offset = offset;
      out->rows   = (out->h + f.block - 1) / f.block;
      if (i == level)
         return;
      offset += out->pitch * ((out->rows + 7) & ~7u);
   }
}

void dkImageLayoutInitialize(DkImageLayout *layout, DkImageLayoutMaker const *maker)
{
   struct mock_image *im      = (struct mock_image*)(void*)layout;
   const struct mock_format f = mock_format(maker->format);
   struct mock_level level;
   memset(layout, 0, sizeof(*layout));
   MOCK_CHECK(maker->mipLevels > 0 && maker->dimensions[0] > 0, ("image dimensions"));
   im->magic  = MOCK_LAYOUT;
   im->type   = maker->type;
   im->format = maker->format;
   im->flags  = maker->flags;
   im->w      = maker->dimensions[0];
   im->h      = maker->type == DkImageType_Buffer ? 1 : maker->dimensions[1];
   im->layers = maker->type == DkImageType_2DArray ? maker->dimensions[2] :
      maker->type == DkImageType_Cubemap ? 6 : 1;
   im->levels = maker->mipLevels;
   MOCK_CHECK(im->h > 0 && im->layers > 0, ("image dimensions"));
   MOCK_CHECK(!(maker->flags & DkImageFlags_UsageRender) || f.target || f.depth,
         ("format %u is not drawn into", maker->format));
   MOCK_CHECK(!(maker->flags & DkImageFlags_Usage2DEngine) || f.block == 1,
         ("format %u with the 2D engine", maker->format));
   if (maker->type == DkImageType_Buffer)
   {
      im->layer_size = im->w * f.bytes;
      im->size       = im->layer_size;
      im->align      = f.bytes;
      return;
   }
   mock_level(im, im->levels - 1, &level);
   im->layer_size = (level.offset + level.pitch * ((level.rows + 7) & ~7u) + 511) & ~511u;
   im->size       = (uint64_t)im->layer_size * im->layers;
   im->align      = 512;
   if (f.depth)
   {
      /* memory of a kind of its own, by large pages */
      im->align = 0x10000;
      im->size  = (im->size + 0xFFFF) & ~0xFFFFull;
   }
}

uint64_t dkImageLayoutGetSize(DkImageLayout const *layout)
{
   return ((const struct mock_image*)(const void*)layout)->size;
}

uint32_t dkImageLayoutGetAlignment(DkImageLayout const *layout)
{
   return ((const struct mock_image*)(const void*)layout)->align;
}

void dkImageInitialize(DkImage *image, DkImageLayout const *layout, DkMemBlock block,
      uint32_t offset)
{
   struct mock_image *im = (struct mock_image*)(void*)image;
   memset(image, 0, sizeof(*image));
   memcpy(im, layout, sizeof(*im));
   MOCK_CHECK(im->magic == MOCK_LAYOUT, ("a layout not made"));
   MOCK_CHECK(offset % im->align == 0, ("image at %x, aligned to %x", offset, im->align));
   MOCK_CHECK(offset + im->size <= block->size, ("image past the end of its memory"));
   MOCK_CHECK(im->type == DkImageType_Buffer || (block->flags & DkMemBlockFlags_Image),
         ("image in memory not for images"));
   im->magic   = MOCK_IMAGE;
   im->address = block->address + offset;
   /* a new image: nothing done with what was there matters */
   if (im->type != DkImageType_Buffer)
      mock_forget_image(im->address, im->size);
}

DkGpuAddr dkImageGetGpuAddr(DkImage const *image)
{
   return ((const struct mock_image*)(const void*)image)->address;
}

const struct mock_image *mock_view_image(DkImageView const *view, struct mock_view *out)
{
   const struct mock_image *im = (const struct mock_image*)(const void*)view->pImage;
   if (!im || im->magic != MOCK_IMAGE)
   {
      mock_error("a view of no image");
      return NULL;
   }
   out->image = *im;
   if (view->type)
      out->image.type = view->type;
   if (view->format)
   {
      MOCK_CHECK(mock_format(view->format).bytes == mock_format(im->format).bytes, ("view format"));
      out->image.format = view->format;
   }
   out->level = view->mipLevelOffset;
   out->layer = view->layerOffset;
   MOCK_CHECK(out->level < im->levels, ("level %u of %u", out->level, im->levels));
   MOCK_CHECK(out->layer < im->layers, ("layer %u of %u", out->layer, im->layers));
   return im;
}

void dkImageDescriptorInitialize(DkImageDescriptor *desc, DkImageView const *view,
      bool load_store, bool decay)
{
   struct mock_texture_desc d;
   struct mock_view v;
   unsigned i;
   (void)load_store;
   (void)decay;
   memset(&d, 0, sizeof(d));
   if (mock_view_image(view, &v))
   {
      d.magic   = MOCK_TEXTURE;
      d.address = v.image.address;
      d.w       = v.image.w;
      d.h       = (uint16_t)v.image.h;
      d.layers  = (uint16_t)v.image.layers;
      d.levels  = (uint8_t)v.image.levels;
      d.type    = (uint8_t)v.image.type;
      d.format  = (uint8_t)v.image.format;
      for (i = 0; i < 4; i++)
         d.swizzle |= (uint16_t)(view->swizzle[i] << (3 * i));
      MOCK_CHECK(!v.level && !v.layer, ("sampling part of an image"));
   }
   memcpy(desc, &d, sizeof(d));
}

void dkSamplerDescriptorInitialize(DkSamplerDescriptor *desc, DkSampler const *s)
{
   struct mock_sampler_desc d;
   memset(&d, 0, sizeof(d));
   d.magic = MOCK_SAMPLER;
   d.min   = (uint8_t)s->minFilter;
   d.mag   = (uint8_t)s->magFilter;
   d.mip   = (uint8_t)s->mipFilter;
   d.wrap[0] = (uint8_t)s->wrapMode[0];
   d.wrap[1] = (uint8_t)s->wrapMode[1];
   d.lod_min = s->lodClampMin;
   d.lod_max = s->lodClampMax;
   d.bias    = s->lodBias;
   MOCK_CHECK(s->maxAnisotropy >= 1.0f && s->maxAnisotropy <= 16.0f, ("anisotropy"));
   memcpy(desc, &d, sizeof(d));
}

/* ---- shaders */

void dkShaderInitialize(DkShader *shader, DkShaderMaker const *maker)
{
   struct mock_shader *s = (struct mock_shader*)(void*)shader;
   const uint32_t *words = (const uint32_t*)maker->control;
   memset(shader, 0, sizeof(*shader));
   MOCK_CHECK(maker->codeMem->flags & DkMemBlockFlags_Code, ("code in memory not for code"));
   MOCK_CHECK(!(maker->codeOffset & (DK_SHADER_CODE_ALIGNMENT - 1)), ("code alignment"));
   if (!words || words[0] != 0x48534B44u)
   {
      mock_error("a shader that is not a DKSH");
      return;
   }
   MOCK_CHECK(maker->codeOffset + words[3] <= maker->codeMem->size - DK_SHADER_CODE_UNUSABLE_SIZE,
         ("code in the unusable end of its memory"));
   s->magic     = MOCK_SHADER;
   s->address   = maker->codeMem->address + maker->codeOffset;
   s->code_size = words[3];
   memcpy(s->program, (const uint8_t*)maker->control + words[4], sizeof(s->program));
}

bool dkShaderIsValid(DkShader const *shader)
{
   return ((const struct mock_shader*)(const void*)shader)->magic == MOCK_SHADER;
}

/* ---- command buffers */

DkCmdBuf dkCmdBufCreate(DkCmdBufMaker const *maker)
{
   DkCmdBuf c = (DkCmdBuf)calloc(1, sizeof(*c));
   c->maker = *maker;
   c->maker.device->objects++;
   return c;
}

static void clear_lists(DkCmdBuf c)
{
   while (c->lists)
   {
      struct mock_list *next = c->lists->next;
      if (c->lists->pending)
         mock_error("a command list cleared before it ran");
      free(c->lists->cmds);
      free(c->lists->data);
      free(c->lists);
      c->lists = next;
   }
}

void dkCmdBufDestroy(DkCmdBuf c)
{
   clear_lists(c);
   if (c->cur)
   {
      free(c->cur->cmds);
      free(c->cur->data);
      free(c->cur);
   }
   c->maker.device->objects--;
   free(c);
}

void dkCmdBufAddMemory(DkCmdBuf c, DkMemBlock mem, uint32_t offset, uint32_t size)
{
   MOCK_CHECK((mem->flags & 15) == (DkMemBlockFlags_CpuUncached | DkMemBlockFlags_GpuCached),
         ("command memory flags"));
   MOCK_CHECK(!(offset & 3) && !(size & 3) && offset + size <= mem->size, ("command memory"));
   c->room  = size;
   c->whole = size;
   c->mem   = mem->gpu + offset;
}

void dkCmdBufClear(DkCmdBuf c)
{
   clear_lists(c);
   MOCK_CHECK(!c->cur || !c->cur->n, ("commands cleared unfinished"));
   /* back to the start of the memory added last */
   c->room = c->whole;
}

/* A command of about so many words, in the memory there is */
static struct mock_cmd *record(DkCmdBuf c, enum mock_op op, uint32_t words)
{
   const uint32_t bytes = (words + 4) * 4;
   struct mock_list *l;
   struct mock_cmd *cmd;
   if (c->room < bytes)
   {
      c->room = 0;
      if (c->maker.cbAddMem)
         c->maker.cbAddMem(c->maker.userData, c, bytes);
      if (c->room < bytes)
      {
         mock_error("out of command memory");
         c->room = bytes;
      }
   }
   /* written over, as commands would be: nothing else may be kept there */
   if (c->mem && c->whole >= c->room)
      memset(c->mem + (c->whole - c->room), 0xEE, bytes - 16);
   c->room -= bytes;
   if (!c->cur)
      c->cur = (struct mock_list*)calloc(1, sizeof(*c->cur));
   l = c->cur;
   if (l->n == l->cap)
   {
      l->cap  = l->cap ? l->cap * 2 : 256;
      l->cmds = (struct mock_cmd*)realloc(l->cmds, l->cap * sizeof(*l->cmds));
   }
   cmd = &l->cmds[l->n++];
   memset(cmd, 0, sizeof(*cmd));
   cmd->op = op;
   return cmd;
}

/* What a command points to, copied behind it */
static uint32_t record_data(DkCmdBuf c, const void *data, size_t size)
{
   struct mock_list *l = c->cur;
   const uint32_t at   = l->data_size;
   if (l->data_size + size > l->data_cap)
   {
      l->data_cap = (uint32_t)(l->data_size + size) * 2 + 1024;
      l->data     = (uint8_t*)realloc(l->data, l->data_cap);
   }
   memcpy(l->data + at, data, size);
   l->data_size += (uint32_t)((size + 7) & ~(size_t)7);
   if (l->data_size > l->data_cap)
   {
      l->data_cap = l->data_size * 2;
      l->data     = (uint8_t*)realloc(l->data, l->data_cap);
   }
   return at;
}

DkCmdList dkCmdBufFinishList(DkCmdBuf c)
{
   struct mock_list *l = c->cur;
   if (!l)
      l = (struct mock_list*)calloc(1, sizeof(*l));
   c->cur   = NULL;
   l->next  = c->lists;
   c->lists = l;
   return (DkCmdList)l;
}

void dkCmdBufBarrier(DkCmdBuf c, DkBarrier mode, uint32_t flags)
{
   struct mock_cmd *cmd = record(c, MOCK_BARRIER, 8);
   cmd->a = mode;
   cmd->b = flags;
}

void dkCmdBufBindShaders(DkCmdBuf c, uint32_t mask, DkShader const *const shaders[], uint32_t n)
{
   struct mock_cmd *cmd = record(c, MOCK_SHADERS, 30);
   struct mock_shader s[2];
   uint32_t i;
   MOCK_CHECK(mask == DkStageFlag_GraphicsMask && n <= 2, ("shader stages %x", mask));
   memset(s, 0, sizeof(s));
   for (i = 0; i < n; i++)
   {
      const struct mock_shader *from = (const struct mock_shader*)(const void*)shaders[i];
      MOCK_CHECK(from->magic == MOCK_SHADER, ("a shader not made"));
      s[from->program[0] == 1] = *from;
   }
   cmd = &c->cur->cmds[c->cur->n - 1];
   cmd->data = record_data(c, s, sizeof(s));
}

static void bind_buffers(DkCmdBuf c, enum mock_op op, DkStage stage, uint32_t first,
      DkBufExtents const *buffers, uint32_t n)
{
   uint32_t i;
   MOCK_CHECK((stage == DkStage_Vertex || stage == DkStage_Fragment) && first + n <= 16,
         ("buffer slots"));
   for (i = 0; i < n; i++)
   {
      struct mock_cmd *cmd = record(c, op, 6);
      cmd->a       = stage == DkStage_Fragment;
      cmd->b       = first + i;
      cmd->c       = buffers[i].size;
      cmd->address = buffers[i].addr;
      if (op != MOCK_UNIFORM)
         continue;
      MOCK_CHECK(!(buffers[i].addr & (DK_UNIFORM_BUF_ALIGNMENT - 1)), ("uniform buffer address"));
      MOCK_CHECK(!(buffers[i].size & (DK_UNIFORM_BUF_ALIGNMENT - 1))
            && buffers[i].size <= DK_UNIFORM_BUF_MAX_SIZE, ("uniform buffer of %x",
            buffers[i].size));
   }
}

void dkCmdBufBindUniformBuffers(DkCmdBuf c, DkStage stage, uint32_t first,
      DkBufExtents const buffers[], uint32_t n)
{
   bind_buffers(c, MOCK_UNIFORM, stage, first, buffers, n);
}

void dkCmdBufBindStorageBuffers(DkCmdBuf c, DkStage stage, uint32_t first,
      DkBufExtents const buffers[], uint32_t n)
{
   bind_buffers(c, MOCK_STORAGE, stage, first, buffers, n);
}

void dkCmdBufBindTextures(DkCmdBuf c, DkStage stage, uint32_t first, DkResHandle const handles[],
      uint32_t n)
{
   struct mock_cmd *cmd = record(c, MOCK_TEXTURES, n + 6);
   MOCK_CHECK(first + n <= DK_NUM_TEXTURE_BINDINGS, ("texture slots"));
   cmd->a    = stage == DkStage_Fragment;
   cmd->b    = first;
   cmd->c    = n;
   cmd->data = record_data(c, handles, n * sizeof(*handles));
}

static void bind_set(DkCmdBuf c, enum mock_op op, DkGpuAddr address, uint32_t n)
{
   struct mock_cmd *cmd = record(c, op, 6);
   MOCK_CHECK(!(address & (DK_IMAGE_DESCRIPTOR_ALIGNMENT - 1)) && n, ("descriptor set"));
   cmd->address = address;
   cmd->a       = n;
}

void dkCmdBufBindImageDescriptorSet(DkCmdBuf c, DkGpuAddr address, uint32_t n)
{
   bind_set(c, MOCK_IMAGE_SET, address, n);
}

void dkCmdBufBindSamplerDescriptorSet(DkCmdBuf c, DkGpuAddr address, uint32_t n)
{
   bind_set(c, MOCK_SAMPLER_SET, address, n);
}

void dkCmdBufBindRenderTargets(DkCmdBuf c, DkImageView const *const color[], uint32_t n,
      DkImageView const *depth)
{
   struct mock_cmd *cmd = record(c, MOCK_TARGETS, 60);
   struct mock_view v[2];
   memset(v, 0, sizeof(v));
   MOCK_CHECK(n <= 1, ("colour targets"));
   if (n && mock_view_image(color[0], &v[0]))
   {
      MOCK_CHECK(v[0].image.flags & DkImageFlags_UsageRender, ("a colour target not for drawing"));
      MOCK_CHECK(!mock_format(v[0].image.format).depth, ("a depth image as colour target"));
   }
   if (depth && mock_view_image(depth, &v[1]))
   {
      MOCK_CHECK(v[1].image.flags & DkImageFlags_UsageRender, ("a depth target not for drawing"));
      MOCK_CHECK(mock_format(v[1].image.format).depth, ("a colour image as depth target"));
   }
   cmd->a    = n;
   cmd->b    = depth != NULL;
   cmd->data = record_data(c, v, sizeof(v));
}

static void record_struct(DkCmdBuf c, enum mock_op op, const void *data, size_t size, uint32_t a)
{
   struct mock_cmd *cmd = record(c, op, (uint32_t)(size / 4) + 4);
   cmd->a    = a;
   cmd->data = record_data(c, data, size);
}

void dkCmdBufBindRasterizerState(DkCmdBuf c, DkRasterizerState const *s)
{
   record_struct(c, MOCK_RASTERIZER, s, sizeof(*s), 0);
}

void dkCmdBufBindMultisampleState(DkCmdBuf c, DkMultisampleState const *s)
{
   MOCK_CHECK(s->mode == DkMsMode_1x, ("samples"));
   record(c, MOCK_NOTHING, 10);
}

void dkCmdBufBindColorState(DkCmdBuf c, DkColorState const *s)
{
   record_struct(c, MOCK_COLOR, s, sizeof(*s), 0);
}

void dkCmdBufBindColorWriteState(DkCmdBuf c, DkColorWriteState const *s)
{
   record_struct(c, MOCK_WRITE, s, sizeof(*s), 0);
}

static DkBlendState blend_given;
void dkCmdBufBindBlendStates(DkCmdBuf c, uint32_t first, DkBlendState const states[], uint32_t n)
{
   MOCK_CHECK(!first && n == 1, ("blend states"));
   /* deko3d 0.5.0's fault: the alpha gets the colour's destination factor */
   blend_given = states[0];
   blend_given.dstAlphaBlendFactor = states[0].dstColorBlendFactor;
   record_struct(c, MOCK_BLEND, &blend_given, sizeof(blend_given), 0);
}

/* Only what puts that right: the 3D engine's IndependentBlend[0].FuncAlphaDst */
void dkCmdBufReplayCmds(DkCmdBuf c, const uint32_t *words, uint32_t n)
{
   MOCK_CHECK(n == 2 && words[0] == 0x20010786u, ("commands replayed"));
   blend_given.dstAlphaBlendFactor = (DkBlendFactor)((words[1] & 0x1fu) | ((words[1] & 0xc000u) ? 0x20u : 0u));
   record_struct(c, MOCK_BLEND, &blend_given, sizeof(blend_given), 0);
}

void dkCmdBufBindDepthStencilState(DkCmdBuf c, DkDepthStencilState const *s)
{
   record_struct(c, MOCK_DEPTH, s, sizeof(*s), 0);
}

void dkCmdBufBindVtxAttribState(DkCmdBuf c, DkVtxAttribState const attribs[], uint32_t n)
{
   MOCK_CHECK(n <= 16, ("attributes"));
   record_struct(c, MOCK_ATTRIBUTES, attribs, n * sizeof(*attribs), n);
}

void dkCmdBufBindVtxBufferState(DkCmdBuf c, DkVtxBufferState const buffers[], uint32_t n)
{
   uint32_t i;
   MOCK_CHECK(n && n <= MOCK_STREAMS, ("vertex buffer state"));
   for (i = 0; i < n; i++)
      MOCK_CHECK(buffers[i].divisor <= 1 && buffers[i].stride < 4096, ("a vertex buffer's state"));
   record_struct(c, MOCK_STRIDE, buffers, n * sizeof(*buffers), n);
}

void dkCmdBufBindVtxBuffers(DkCmdBuf c, uint32_t first, DkBufExtents const buffers[], uint32_t n)
{
   uint32_t i;
   MOCK_CHECK(!first && n && n <= MOCK_STREAMS, ("vertex buffers"));
   for (i = 0; i < n; i++)
      MOCK_CHECK(buffers[i].size, ("an empty vertex buffer"));
   record_struct(c, MOCK_VERTICES, buffers, n * sizeof(*buffers), n);
}

void dkCmdBufBindIdxBuffer(DkCmdBuf c, DkIdxFormat format, DkGpuAddr address)
{
   struct mock_cmd *cmd = record(c, MOCK_INDICES, 4);
   MOCK_CHECK((format == DkIdxFormat_Uint16 && !(address & 1))
         || (format == DkIdxFormat_Uint32 && !(address & 3)), ("index buffer"));
   cmd->address = address;
   cmd->a       = format == DkIdxFormat_Uint32 ? 4 : 2;
}

void dkCmdBufSetViewportSwizzles(DkCmdBuf c, uint32_t first, DkViewportSwizzle const swizzles[],
      uint32_t n)
{
   MOCK_CHECK(!first && n == 1 && swizzles[0].x == DkSwizzle_PositiveX
         && swizzles[0].z == DkSwizzle_PositiveZ && swizzles[0].w == DkSwizzle_PositiveW,
         ("viewport swizzles"));
   record_struct(c, MOCK_SWIZZLE, swizzles, sizeof(*swizzles), 0);
}

void dkCmdBufSetViewports(DkCmdBuf c, uint32_t first, DkViewport const viewports[], uint32_t n)
{
   MOCK_CHECK(!first && n == 1, ("viewports"));
   MOCK_CHECK(viewports[0].x + viewports[0].width < 65536.0f
         && viewports[0].y + viewports[0].height < 65536.0f, ("viewport size"));
   record_struct(c, MOCK_VIEWPORT, viewports, sizeof(*viewports), 0);
}

void dkCmdBufSetScissors(DkCmdBuf c, uint32_t first, DkScissor const scissors[], uint32_t n)
{
   MOCK_CHECK(!first && n == 1, ("scissors"));
   MOCK_CHECK(scissors[0].x + scissors[0].width < 65536
         && scissors[0].y + scissors[0].height < 65536, ("scissor %u %u %u %u", scissors[0].x,
         scissors[0].y, scissors[0].width, scissors[0].height));
   record_struct(c, MOCK_SCISSOR, scissors, sizeof(*scissors), 0);
}

void dkCmdBufSetPrimitiveRestart(DkCmdBuf c, bool enable, uint32_t index)
{
   struct mock_cmd *cmd = record(c, MOCK_RESTART, 3);
   cmd->a = enable;
   cmd->b = index;
}

void dkCmdBufClearColor(DkCmdBuf c, uint32_t target, uint32_t mask, const void *data)
{
   MOCK_CHECK(!target, ("clearing target %u", target));
   record_struct(c, MOCK_CLEAR_COLOR, data, 16, mask);
}

void dkCmdBufClearDepthStencil(DkCmdBuf c, bool depth, float value, uint8_t mask,
      uint8_t stencil)
{
   (void)mask;
   (void)stencil;
   record_struct(c, MOCK_CLEAR_DEPTH, &value, 4, depth);
}

void dkCmdBufDraw(DkCmdBuf c, DkPrimitive prim, uint32_t count, uint32_t instances,
      uint32_t first, uint32_t first_instance)
{
   struct mock_cmd *cmd = record(c, MOCK_DRAW, 12);
   MOCK_CHECK(instances && !first_instance, ("instances"));
   cmd->address = instances;
   cmd->a = prim;
   cmd->b = count;
   cmd->c = first;
}

void dkCmdBufDrawIndexed(DkCmdBuf c, DkPrimitive prim, uint32_t count, uint32_t instances,
      uint32_t first, int32_t offset, uint32_t first_instance)
{
   struct mock_cmd *cmd = record(c, MOCK_DRAW_INDEXED, 12);
   MOCK_CHECK(instances && !first_instance, ("instances"));
   cmd->address = instances;
   cmd->a = prim;
   cmd->b = count;
   cmd->c = first;
   cmd->d = offset;
}

void dkCmdBufPushData(DkCmdBuf c, DkGpuAddr address, const void *data, uint32_t size)
{
   struct mock_cmd *cmd = record(c, MOCK_PUSH, size / 4 + 7);
   MOCK_CHECK(!(size & 3) && size <= 0x7FFC, ("pushed data"));
   cmd->address = address;
   cmd->a       = size;
   cmd->data    = record_data(c, data, size);
}

void dkCmdBufReportCounter(DkCmdBuf c, DkCounter type, DkGpuAddr address)
{
   struct mock_cmd *cmd = record(c, MOCK_REPORT, 6);
   MOCK_CHECK(!(address & 15) && type == DkCounter_SamplesPassed, ("counter report"));
   cmd->address = address;
}

static void check_rect(const struct mock_image *im, DkImageRect const *r, const char *what)
{
   MOCK_CHECK(r && r->width && r->height && r->depth == 1, ("%s: an empty rectangle", what));
   MOCK_CHECK(r->x + r->width <= im->w && r->y + r->height <= im->h,
         ("%s: %u,%u %ux%u of an image of %ux%u", what, r->x, r->y, r->width, r->height, im->w,
         im->h));
   MOCK_CHECK(r->z < im->layers, ("%s: layer %u of %u", what, r->z, im->layers));
}

void dkCmdBufCopyImage(DkCmdBuf c, DkImageView const *src, DkImageRect const *src_rect,
      DkImageView const *dst, DkImageRect const *dst_rect, uint32_t flags)
{
   struct mock_copy copy;
   memset(&copy, 0, sizeof(copy));
   if (!mock_view_image(src, &copy.src) || !mock_view_image(dst, &copy.dst))
      return;
   check_rect(&copy.src.image, src_rect, "copy source");
   check_rect(&copy.dst.image, dst_rect, "copy destination");
   MOCK_CHECK(src_rect->width == dst_rect->width && src_rect->height == dst_rect->height,
         ("copy sizes"));
   MOCK_CHECK(!flags, ("copy flags"));
   MOCK_CHECK(mock_format(copy.src.image.format).bytes == mock_format(copy.dst.image.format).bytes,
         ("copy formats"));
   copy.src_rect = *src_rect;
   copy.dst_rect = *dst_rect;
   record_struct(c, MOCK_COPY_IMAGE, &copy, sizeof(copy), 0);
}

void dkCmdBufCopyBufferToImage(DkCmdBuf c, DkCopyBuf const *src, DkImageView const *dst,
      DkImageRect const *rect, uint32_t flags)
{
   struct mock_copy copy;
   memset(&copy, 0, sizeof(copy));
   if (!mock_view_image(dst, &copy.dst))
      return;
   check_rect(&copy.dst.image, rect, "upload");
   MOCK_CHECK(!flags && !src->imageHeight, ("copy flags"));
   copy.dst_rect = *rect;
   copy.buffer   = *src;
   record_struct(c, MOCK_COPY_TO_IMAGE, &copy, sizeof(copy), 0);
}

void dkCmdBufCopyImageToBuffer(DkCmdBuf c, DkImageView const *src, DkImageRect const *rect,
      DkCopyBuf const *dst, uint32_t flags)
{
   struct mock_copy copy;
   memset(&copy, 0, sizeof(copy));
   if (!mock_view_image(src, &copy.src))
      return;
   check_rect(&copy.src.image, rect, "readback");
   MOCK_CHECK(!flags && !dst->imageHeight, ("copy flags"));
   copy.src_rect = *rect;
   copy.buffer   = *dst;
   record_struct(c, MOCK_COPY_TO_BUFFER, &copy, sizeof(copy), 0);
}

/* ---- queues */

DkQueue dkQueueCreate(DkQueueMaker const *maker)
{
   DkQueue q = (DkQueue)calloc(1, sizeof(*q));
   MOCK_CHECK(maker->commandMemorySize >= DK_QUEUE_MIN_CMDMEM_SIZE, ("queue command memory"));
   q->dev = maker->device;
   q->dev->objects++;
   q->gfx = mock_gfx_create();
   return q;
}

void dkQueueDestroy(DkQueue q)
{
   mock_run_all();
   q->dev->objects--;
   mock_gfx_destroy(q->gfx);
   free(q);
}

bool dkQueueIsInErrorState(DkQueue q)
{
   (void)q;
   return false;
}

static struct mock_job *add_job(DkQueue q)
{
   struct mock_job *j = (struct mock_job*)calloc(1, sizeof(*j));
   struct mock_job **at;
   j->queue = q;
   for (at = &mock.jobs; *at; at = &(*at)->next)
   {
   }
   *at = j;
   mock.pending++;
   q->unflushed = true;
   return j;
}

void dkQueueSubmitCommands(DkQueue q, DkCmdList list)
{
   struct mock_list *l = (struct mock_list*)list;
   MOCK_CHECK(!l->pending, ("a list submitted again while it is pending"));
   l->pending       = true;
   add_job(q)->list = l;
   mock.num_lists++;
}

void dkQueueSignalFence(DkQueue q, DkFence *fence, bool flush)
{
   struct mock_fence *f = (struct mock_fence*)(void*)fence;
   memset(fence, 0, sizeof(*fence));
   f->magic   = MOCK_FENCE;
   f->queue   = q;
   f->value   = ++mock.fence_next;
   f->flushed = flush;
   add_job(q)->fence = f->value;
}

void dkQueueFlush(DkQueue q)
{
   struct mock_job *j;
   for (j = mock.jobs; j; j = j->next)
      if (j->queue == q)
         j->kicked = true;
   q->unflushed = false;
}

/* The jobs in order, up to a fence */
static void run_until(uint64_t fence)
{
   while (mock.jobs && mock.fence_done < fence)
   {
      struct mock_job *j = mock.jobs;
      if (!j->kicked)
      {
         mock_error("waiting for commands that were never flushed");
         j->kicked = true;
      }
      if (j->list)
      {
         mock_run_list(j->queue->gfx, j->list);
         j->list->pending = false;
      }
      if (j->fence)
      {
         mock.fence_done       = j->fence;
         j->queue->gfx->inval += 1; /* the flush before the next list */
         j->queue->gfx->shader_inval += 1;
      }
      mock.jobs = j->next;
      mock.pending--;
      free(j);
   }
}

void mock_run_all(void)
{
   run_until(~0ull);
}

void dkQueueWaitIdle(DkQueue q)
{
   dkQueueFlush(q);
   mock_run_all();
}

DkResult dkFenceWait(DkFence *fence, int64_t timeout)
{
   struct mock_fence *f = (struct mock_fence*)(void*)fence;
   if (f->magic != MOCK_FENCE)
      return DkResult_Success;
   if (f->value <= mock.fence_done)
      return DkResult_Success;
   /* the GPU is as late as it can be */
   if (!timeout)
      return DkResult_Timeout;
   mock.num_waits++;
   run_until(f->value);
   return DkResult_Success;
}

int mock_read_image(const DkImage *image, DkFence *fence, unsigned w, unsigned h,
      unsigned char *out)
{
   const struct mock_image *im = (const struct mock_image*)(const void*)image;
   const struct mock_fence *f  = (const struct mock_fence*)(const void*)fence;
   struct mock_level level;
   const uint8_t *from;
   unsigned y;
   MOCK_CHECK(f && f->magic == MOCK_FENCE && f->flushed, ("a picture without a fence"));
   MOCK_CHECK(!f || !f->queue || !f->queue->unflushed, ("a picture's fence was not flushed"));
   if (fence)
      dkFenceWait(fence, -1);
   if (im->magic != MOCK_IMAGE || im->format != DkImageFormat_RGBA8_Unorm)
      return -1;
   MOCK_CHECK(im->flags & DkImageFlags_Usage2DEngine, ("a picture not for the 2D engine"));
   MOCK_CHECK(w <= im->w && h <= im->h, ("a picture larger than its image"));
   mock_level(im, 0, &level);
   from = mock_memory(im->address, im->size);
   if (!from)
      return -1;
   for (y = 0; y < h; y++)
      memcpy(out + (size_t)y * w * 4, from + (size_t)y * level.pitch, (size_t)w * 4);
   return 0;
}
