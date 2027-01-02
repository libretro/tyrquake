/*
 * Vulkan device of the hardware rasteriser (hw_render.h).
 *
 * Shaders are the SPIR-V under shaders/generated/spv; every pipeline is
 * made in context_reset.  Frames go round a ring of the device's own:
 * one colour image, command buffer, fence and set of stream buffers per
 * slot, reused only once its fence has signalled and never waited for.
 * The frontend's sync index is not used: with its video on another
 * thread it does not follow the core's frames.  No libvulkan link: every entry
 * point comes from the frontend's loader.
 */

#include "hw_render.h"
#include "quakedef.h"
#include "sys.h"

#ifdef RHI_HAVE_VULKAN

#include <stdlib.h>
#include <string.h>
#include <libretro.h>
#include "vulkan/vulkan_core.h"
#include <libretro_vulkan.h>

#include "shaders/generated/spv/cs_spans_cs.h"
#include "shaders/generated/spv/cs_pixels_cs.h"
#include "shaders/generated/spv/cs_warp_cs.h"
#include "shaders/generated/spv/cs_models_cs.h"
#include "shaders/generated/spv/cs_final_vs.h"
#include "shaders/generated/spv/cs_final_fs.h"
#include "shaders/generated/spv/cs_depth_fs.h"
#include "shaders/generated/spv/cs_motion_fs.h"
#include "shaders/generated/spv/cs_mask_fs.h"
#include "shaders/generated/spv/hw_vs.h"
#include "shaders/generated/spv/hw_model_vs.h"
#include "shaders/generated/spv/hw_particle_vs.h"
#include "shaders/generated/spv/hw_motion_model_vs.h"
#include "shaders/generated/spv/hw_motion_particle_vs.h"
#include "shaders/generated/spv/hw_lit_fs.h"
#include "shaders/generated/spv/hw_world_fs.h"
#include "shaders/generated/spv/hw_light_fs.h"
#include "shaders/generated/spv/hw_phong_fs.h"
#include "shaders/generated/spv/hw_turb_fs.h"
#include "shaders/generated/spv/hw_sky_fs.h"
#include "shaders/generated/spv/hw_flat_fs.h"
#include "shaders/generated/spv/hw_mv_vs.h"
#include "shaders/generated/spv/hw_mv_fs.h"
#include "shaders/generated/spv/hw_motion_vs.h"
#include "shaders/generated/spv/hw_motion_fs.h"
#include "shaders/generated/spv/hw_motion_cut_fs.h"
#include "shaders/generated/spv/hw_still_fs.h"
#include "shaders/generated/spv/hw_mask_fs.h"
#include "shaders/generated/spv/hw_layer_fs.h"
#include "shaders/generated/spv/hw_mask_turb_fs.h"

extern retro_environment_t environ_cb;
extern retro_log_printf_t  log_cb;

#define VKF_LIST(X) \
    X(DeviceWaitIdle) X(CreateImage) X(DestroyImage) \
    X(GetImageMemoryRequirements) X(AllocateMemory) X(FreeMemory) \
    X(BindImageMemory) X(CreateImageView) X(DestroyImageView) \
    X(CreateCommandPool) X(DestroyCommandPool) X(AllocateCommandBuffers) \
    X(BeginCommandBuffer) X(EndCommandBuffer) X(ResetCommandBuffer) \
    X(CmdPipelineBarrier) X(QueueSubmit) \
    X(CreateFence) X(DestroyFence) X(ResetFences) X(GetFenceStatus) \
    X(CreateShaderModule) X(DestroyShaderModule) \
    X(CreatePipelineLayout) X(DestroyPipelineLayout) \
    X(CreateGraphicsPipelines) X(DestroyPipeline) \
    X(CreateRenderPass) X(DestroyRenderPass) \
    X(CreateFramebuffer) X(DestroyFramebuffer) \
    X(CmdBindPipeline) X(CmdBeginRenderPass) X(CmdEndRenderPass) \
    X(CmdDrawIndexed) X(CmdDraw) X(CmdBindVertexBuffers) X(CmdBindIndexBuffer) \
    X(CmdSetViewport) X(CmdSetScissor) \
    X(CreateSampler) X(DestroySampler) X(CreateBuffer) X(DestroyBuffer) \
    X(GetBufferMemoryRequirements) X(BindBufferMemory) X(MapMemory) \
    X(CreateDescriptorSetLayout) X(DestroyDescriptorSetLayout) \
    X(CreateDescriptorPool) X(DestroyDescriptorPool) \
    X(AllocateDescriptorSets) X(FreeDescriptorSets) X(UpdateDescriptorSets) \
    X(CmdCopyBufferToImage) X(CmdCopyBuffer) X(CmdCopyImage) X(CmdBindDescriptorSets) \
    X(CreateComputePipelines) X(CmdDispatch) X(CmdPushConstants)

static struct {
#define X(n) PFN_vk##n n;
    VKF_LIST(X)
#undef X
    PFN_vkGetPhysicalDeviceMemoryProperties GetPhysicalDeviceMemoryProperties;
    PFN_vkGetPhysicalDeviceProperties       GetPhysicalDeviceProperties;
    PFN_vkGetPhysicalDeviceFormatProperties GetPhysicalDeviceFormatProperties;
} vkf;

/* A non-dispatchable handle as the 64 bits the upscaler interface
 * carries: a pointer on 64-bit targets, an integer elsewhere. */
#if defined(VK_USE_64_BIT_PTR_DEFINES) && VK_USE_64_BIT_PTR_DEFINES == 1
#define VK_HANDLE64(h) ((uint64_t)(size_t)(h))
#else
#define VK_HANDLE64(h) ((uint64_t)(h))
#endif

#define VK_MAX_SLOTS    8
/* a texture with levels: one set for each filter and sharpness, and as tex1 */
#define VK_TEX_SETS     (1 + HW_FILTER_COUNT * HW_SHARP)
#define VK_MAX_VBS      16
#define VK_STAGING_SIZE (hw_cs ? HW_CS_DATA_SIZE : 16u * 1024u * 1024u)
#define VK_MAX_EXTRA    64
#define VK_MAX_GARBAGE  HW_MAX_TEXTURES   /* a level has no more to let go of */

typedef struct {
    VkBuffer       buf;
    VkDeviceMemory mem;
    void          *ptr;
} vk_buffer_t;

typedef struct {
    VkImage         image;
    VkDeviceMemory  mem;
    VkImageView     view;
    /* as tex0 and as tex1, and as tex0 with the filters after the first
     * where there are levels */
    VkDescriptorSet set[VK_TEX_SETS];
    int             w, h, levels;
    unsigned char   used, inited[8];
} vk_tex_t;

typedef struct {
    VkImage         image, mv_image, mask, layer, depth;
    VkDeviceMemory  mem, mv_mem, mask_mem, layer_mem, depth_mem;
    VkImageView     view, mv_view, mask_view, layer_view, depth_view;
    VkFramebuffer   fb, mv_fb, mask_fb, layer_fb;
    VkCommandBuffer cmd;
    VkFence         fence;    /* signalled when the slot's frame is done */
    qboolean        pending;  /* submitted and not yet seen done */
    vk_buffer_t     verts, indices, ubo, staging;
    vk_buffer_t     extra[VK_MAX_EXTRA];
    int             num_extra;
    VkDeviceSize    staging_used, extra_size;
    VkDescriptorSet ubo_set;
    VkDescriptorSet depth_set, layer_set;
    qboolean        depth_new;  /* and the set has not got it yet */
    vk_tex_t        dead_tex[VK_MAX_GARBAGE];
    vk_buffer_t     dead_buf[VK_MAX_VBS];
    int             num_dead_tex, num_dead_buf;
    struct retro_vulkan_image retro;
    /* What the upscaler was told about this slot's frame.  The
     * frontend keeps the pointer until the video callback returns, and
     * its video thread may read it after that. */
    struct retro_hw_upscaler_inputs up_in;
} vk_slot_t;

static struct retro_hw_render_callback vk_hw;
static const struct retro_hw_render_interface_vulkan *vk_if;
static const struct retro_hw_render_upscaler_interface *vk_up;
static VkDevice         vk_dev;
static VkPhysicalDevice vk_gpu;
static unsigned         vk_generation, vk_counter;
static VkPhysicalDeviceMemoryProperties vk_memprops;
static VkDeviceSize     vk_ubo_stride;
static VkFormat         vk_depth_format;

static VkCommandPool    vk_pool;
static VkRenderPass     vk_pass, vk_pass_on;   /* _on: goes on with a picture */
static VkRenderPass     vk_mv_pass, vk_mask_pass, vk_layer_pass;
static VkPipeline       vk_layer_pipe[2], vk_laid_pipe;    /* 2D and 2D_ADD */
static VkShaderModule   vk_layer_fs;
static qboolean         vk_w_up;       /* the targets have an upscaler's */
/* HW_DRAW_THROUGH: with both faces, with the front ones, and water; HW_STAYS,
 * which hides them */
static VkPipeline       vk_mask_pipe[4];
static VkShaderModule   vk_mask_fs[2];
static VkDescriptorSetLayout vk_layout_ubo, vk_layout_tex[2];
static VkPipelineLayout vk_pipe_layout;
static VkDescriptorPool vk_desc_pool;
static VkSampler        vk_sampler[HW_SAMPLER_LEVEL(HW_FILTER_COUNT * HW_SHARP)];
static VkPipeline       vk_pipes[HW_PIPE_COUNT], vk_mv_pipe;
static VkPipeline       vk_motion_pipe[HW_IN_COUNT];   /* entities that moved, by HW_IN_* */
static VkShaderModule   vk_vs[HW_IN_COUNT], vk_fs[HW_FS_COUNT], vk_mv_vs, vk_mv_fs;
static VkPipeline       vk_still_pipe;      /* what is over the view */
static VkPipeline       vk_cut_pipe;        /* HW_DRAW_CUT */
static VkShaderModule   vk_motion_vs[HW_IN_COUNT], vk_motion_fs, vk_still_fs, vk_cut_fs;

static vk_slot_t       *vk_slots;
#define VK_FRAME_SLOTS 4
static unsigned         vk_num_slots, vk_next_slot;
static vk_slot_t       *vk_cur;
static int              vk_w, vk_h;
static vk_tex_t         vk_tex[HW_MAX_TEXTURES];
static vk_buffer_t      vk_vbs[VK_MAX_VBS];

/* The compute renderer's (hw_cs_t) */
static VkPipeline            vk_cs_pipe[HW_CS_COUNT], vk_cs_final, vk_cs_depth, vk_cs_motion,
                             vk_cs_mask;
static VkShaderModule        vk_cs_mod[HW_CS_COUNT], vk_cs_vs, vk_cs_fs[4];
static VkDescriptorSetLayout vk_cs_set_layout;
static VkPipelineLayout      vk_cs_layout;
static VkDescriptorPool      vk_cs_pool;
static VkDescriptorSet       vk_cs_set[VK_FRAME_SLOTS];
static vk_buffer_t           vk_cs_frame, vk_cs_texels;

/* ------------------------------------------------------------------ */

static uint32_t vk_mem_type(uint32_t bits, VkMemoryPropertyFlags want)
{
    uint32_t i;
    for (i = 0; i < vk_memprops.memoryTypeCount; i++)
        if ((bits & (1u << i))
            && (vk_memprops.memoryTypes[i].propertyFlags & want) == want)
            return i;
    return 0xffffffffu;
}

static qboolean vk_buffer_create(vk_buffer_t *b, VkDeviceSize size,
                                 VkBufferUsageFlags usage, qboolean host)
{
    VkBufferCreateInfo   ci;
    VkMemoryRequirements mr;
    VkMemoryAllocateInfo ai;

    memset(b, 0, sizeof(*b));
    memset(&ci, 0, sizeof(ci));
    ci.sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO;
    ci.size  = size;
    ci.usage = usage;
    if (vkf.CreateBuffer(vk_dev, &ci, NULL, &b->buf) != VK_SUCCESS)
        return false;
    vkf.GetBufferMemoryRequirements(vk_dev, b->buf, &mr);
    memset(&ai, 0, sizeof(ai));
    ai.sType           = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO;
    ai.allocationSize  = mr.size;
    ai.memoryTypeIndex = vk_mem_type(mr.memoryTypeBits, host
        ? (VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT)
        : VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT);
    if (ai.memoryTypeIndex == 0xffffffffu)
        ai.memoryTypeIndex = vk_mem_type(mr.memoryTypeBits, 0);
    if (   vkf.AllocateMemory(vk_dev, &ai, NULL, &b->mem) != VK_SUCCESS
        || vkf.BindBufferMemory(vk_dev, b->buf, b->mem, 0) != VK_SUCCESS)
        return false;
    if (host && vkf.MapMemory(vk_dev, b->mem, 0, VK_WHOLE_SIZE, 0, &b->ptr) != VK_SUCCESS)
        return false;
    return true;
}

static void vk_buffer_destroy(vk_buffer_t *b)
{
    if (b->buf)
        vkf.DestroyBuffer(vk_dev, b->buf, NULL);
    if (b->mem)
        vkf.FreeMemory(vk_dev, b->mem, NULL);
    memset(b, 0, sizeof(*b));
}

static qboolean vk_image_create(VkImage *image, VkDeviceMemory *mem,
                                VkImageView *view, VkFormat format, int w, int h,
                                int levels, VkImageUsageFlags usage,
                                VkImageAspectFlags aspect,
                                VkImageViewCreateInfo *view_ci_out)
{
    VkImageCreateInfo     ci;
    VkMemoryRequirements  mr;
    VkMemoryAllocateInfo  ai;
    VkImageViewCreateInfo vi;

    memset(&ci, 0, sizeof(ci));
    ci.sType         = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO;
    ci.imageType     = VK_IMAGE_TYPE_2D;
    ci.format        = format;
    ci.extent.width  = (uint32_t)w;
    ci.extent.height = (uint32_t)h;
    ci.extent.depth  = 1;
    ci.mipLevels     = (uint32_t)levels;
    ci.arrayLayers   = 1;
    ci.samples       = VK_SAMPLE_COUNT_1_BIT;
    ci.tiling        = VK_IMAGE_TILING_OPTIMAL;
    ci.usage         = usage;
    ci.initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;
    if (vkf.CreateImage(vk_dev, &ci, NULL, image) != VK_SUCCESS)
        return false;
    vkf.GetImageMemoryRequirements(vk_dev, *image, &mr);
    memset(&ai, 0, sizeof(ai));
    ai.sType           = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO;
    ai.allocationSize  = mr.size;
    ai.memoryTypeIndex = vk_mem_type(mr.memoryTypeBits, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT);
    if (ai.memoryTypeIndex == 0xffffffffu)
        ai.memoryTypeIndex = vk_mem_type(mr.memoryTypeBits, 0);
    if (   vkf.AllocateMemory(vk_dev, &ai, NULL, mem) != VK_SUCCESS
        || vkf.BindImageMemory(vk_dev, *image, *mem, 0) != VK_SUCCESS)
        return false;
    memset(&vi, 0, sizeof(vi));
    vi.sType    = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO;
    vi.image    = *image;
    vi.viewType = VK_IMAGE_VIEW_TYPE_2D;
    vi.format   = format;
    vi.components.r = VK_COMPONENT_SWIZZLE_R;
    vi.components.g = VK_COMPONENT_SWIZZLE_G;
    vi.components.b = VK_COMPONENT_SWIZZLE_B;
    vi.components.a = VK_COMPONENT_SWIZZLE_A;
    vi.subresourceRange.aspectMask = aspect;
    vi.subresourceRange.levelCount = (uint32_t)levels;
    vi.subresourceRange.layerCount = 1;
    if (vkf.CreateImageView(vk_dev, &vi, NULL, view) != VK_SUCCESS)
        return false;
    if (view_ci_out)
        *view_ci_out = vi;
    return true;
}

static void vk_tex_free(vk_tex_t *t)
{
    if (t->set[0])
        vkf.FreeDescriptorSets(vk_dev, vk_desc_pool,
                               t->levels > 1 ? VK_TEX_SETS : 2, t->set);
    if (t->view)
        vkf.DestroyImageView(vk_dev, t->view, NULL);
    if (t->image)
        vkf.DestroyImage(vk_dev, t->image, NULL);
    if (t->mem)
        vkf.FreeMemory(vk_dev, t->mem, NULL);
    memset(t, 0, sizeof(*t));
}

/* Releases what was retired the last time this slot was current. */
/* The frontend may be using the queue on its video thread, and waiting
 * for the device needs the queues to itself: the wait is taken under
 * the frontend's queue lock.  It is for the rare places that have to
 * destroy what the GPU may still be using (the context going away), never
 * for a frame. */
static void vk_wait_idle_locked(void)
{
    if (!vk_dev || !vkf.DeviceWaitIdle)
        return;
    if (vk_if && vk_if->lock_queue)
        vk_if->lock_queue(vk_if->handle);
    vkf.DeviceWaitIdle(vk_dev);
    if (vk_if && vk_if->unlock_queue)
        vk_if->unlock_queue(vk_if->handle);
}

/* Textures and buffers let go outside a frame wait here for the next
 * frame's slot to retire them. */
static vk_tex_t    vk_late_tex[VK_MAX_GARBAGE];
static vk_buffer_t vk_late_buf[VK_MAX_VBS];
static int         vk_num_late_tex, vk_num_late_buf;

static void vk_slot_collect(vk_slot_t *s)
{
    int i;
    for (i = 0; i < s->num_dead_tex; i++)
        vk_tex_free(&s->dead_tex[i]);
    for (i = 0; i < s->num_dead_buf; i++)
        vk_buffer_destroy(&s->dead_buf[i]);
    for (i = 0; i < s->num_extra; i++)
        vk_buffer_destroy(&s->extra[i]);
    s->num_dead_tex = s->num_dead_buf = s->num_extra = 0;
    s->staging_used = 0;
}

static void vk_write_sampler_set(VkDescriptorSet set, uint32_t binding,
                                 VkImageView view, VkSampler sampler,
                                 VkImageLayout layout)
{
    VkDescriptorImageInfo ii;
    VkWriteDescriptorSet  w;
    ii.sampler     = sampler;
    ii.imageView   = view;
    ii.imageLayout = layout;
    memset(&w, 0, sizeof(w));
    w.sType           = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
    w.dstSet          = set;
    w.dstBinding      = binding;
    w.descriptorCount = 1;
    w.descriptorType  = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
    w.pImageInfo      = &ii;
    vkf.UpdateDescriptorSets(vk_dev, 1, &w, 0, NULL);
}

/* ------------------------------------------------------------------ */
/* Device entry points                                                 */
/* ------------------------------------------------------------------ */

static int hwvk_tex_create(int w, int h, int levels, unsigned flags)
{
    int i;
    vk_tex_t *t;
    VkDescriptorSetAllocateInfo ai;
    VkDescriptorSetLayout layouts[VK_TEX_SETS];

    if (!vk_cur || levels > 8)
        return -1;
    for (i = 0; i < HW_MAX_TEXTURES; i++)
        if (!vk_tex[i].used)
            break;
    if (i == HW_MAX_TEXTURES)
        return -1;
    t = &vk_tex[i];
    memset(t, 0, sizeof(*t));
    if (!vk_image_create(&t->image, &t->mem, &t->view, VK_FORMAT_R8G8B8A8_UNORM,
                         w, h, levels,
                         VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT,
                         VK_IMAGE_ASPECT_COLOR_BIT, NULL))
    {
        vk_tex_free(t);
        return -1;
    }
    memset(&ai, 0, sizeof(ai));
    ai.sType              = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO;
    ai.descriptorPool     = vk_desc_pool;
    ai.descriptorSetCount = levels > 1 ? VK_TEX_SETS : 2;
    ai.pSetLayouts        = layouts;
    for (i = 0; i < VK_TEX_SETS; i++)
        layouts[i] = vk_layout_tex[i == 1];
    if (vkf.AllocateDescriptorSets(vk_dev, &ai, t->set) != VK_SUCCESS)
    {
        memset(t->set, 0, sizeof(t->set));
        vk_tex_free(t);
        return -1;
    }
    for (i = 0; i < (int)ai.descriptorSetCount; i++)
        vk_write_sampler_set(t->set[i], i == 1 ? 2 : 1, t->view,
                             vk_sampler[i > 1 ? HW_SAMPLER_LEVEL(i - 1)
                                        : (flags & HW_TEX_LINEAR_CLAMP) ? 1 : 0],
                             VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);
    t->w      = w;
    t->h      = h;
    t->levels = levels;
    t->used   = 1;
    return (int)(t - vk_tex);
}

/* Room in this frame's staging memory, a buffer and an offset in it.
 * A level load overflows the slot's own buffer into further chunks,
 * released when the slot comes round again. */
static void *vk_stage(VkDeviceSize size, VkBuffer *buf, VkDeviceSize *offset)
{
    vk_slot_t *s = vk_cur;
    VkDeviceSize at = (s->staging_used + 15) & ~(VkDeviceSize)15;
    vk_buffer_t *b  = s->num_extra ? &s->extra[s->num_extra - 1] : &s->staging;
    VkDeviceSize cap = s->num_extra ? s->extra_size : VK_STAGING_SIZE;

    if (at + size > cap)
    {
        if (s->num_extra >= VK_MAX_EXTRA)
            return NULL;
        cap = size > VK_STAGING_SIZE ? size : VK_STAGING_SIZE;
        b   = &s->extra[s->num_extra];
        if (!vk_buffer_create(b, cap, VK_BUFFER_USAGE_TRANSFER_SRC_BIT, true))
        {
            vk_buffer_destroy(b);
            return NULL;
        }
        s->num_extra++;
        s->extra_size = cap;
        at            = 0;
    }
    s->staging_used = at + size;
    *buf    = b->buf;
    *offset = at;
    return (char *)b->ptr + at;
}

static void vk_image_barrier(VkImage image, uint32_t level, VkImageLayout from,
                             VkImageLayout to, VkAccessFlags src_access,
                             VkAccessFlags dst_access, VkPipelineStageFlags src,
                             VkPipelineStageFlags dst, VkImageAspectFlags aspect)
{
    VkImageMemoryBarrier b;
    memset(&b, 0, sizeof(b));
    b.sType               = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER;
    b.srcAccessMask       = src_access;
    b.dstAccessMask       = dst_access;
    b.oldLayout           = from;
    b.newLayout           = to;
    b.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    b.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    b.image               = image;
    b.subresourceRange.aspectMask   = aspect;
    b.subresourceRange.baseMipLevel = level;
    b.subresourceRange.levelCount   = 1;
    b.subresourceRange.layerCount   = 1;
    vkf.CmdPipelineBarrier(vk_cur->cmd, src, dst, 0, 0, NULL, 0, NULL, 1, &b);
}

/* Blocks lent for one texture gather here and go out as one copy with
 * one pair of layout changes, however many there are. */
#define VK_MAX_LENT 256
static VkBufferImageCopy vk_lent[VK_MAX_LENT];
static unsigned          vk_num_lent;
static int               vk_lent_tex = -1;
static VkBuffer          vk_lent_buf;

static qboolean vk_lent_overlaps(int x, int y, int w, int h)
{
    unsigned i;
    for (i = 0; i < vk_num_lent; i++)
    {
        const VkBufferImageCopy *r = &vk_lent[i];
        if (   x < r->imageOffset.x + (int)r->imageExtent.width
            && r->imageOffset.x < x + w
            && y < r->imageOffset.y + (int)r->imageExtent.height
            && r->imageOffset.y < y + h)
            return true;
    }
    return false;
}

static void vk_lent_flush(void)
{
    vk_tex_t *t;
    if (!vk_num_lent || !vk_cur || vk_lent_tex < 0)
    {
        vk_num_lent = 0;
        return;
    }
    t = &vk_tex[vk_lent_tex];
    if (t->inited[0])
        vk_image_barrier(t->image, 0,
                         VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL,
                         VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
                         VK_ACCESS_SHADER_READ_BIT, VK_ACCESS_TRANSFER_WRITE_BIT,
                         VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT,
                         VK_PIPELINE_STAGE_TRANSFER_BIT, VK_IMAGE_ASPECT_COLOR_BIT);
    else
        vk_image_barrier(t->image, 0, VK_IMAGE_LAYOUT_UNDEFINED,
                         VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
                         0, VK_ACCESS_TRANSFER_WRITE_BIT,
                         VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT,
                         VK_PIPELINE_STAGE_TRANSFER_BIT, VK_IMAGE_ASPECT_COLOR_BIT);
    t->inited[0] = 1;
    vkf.CmdCopyBufferToImage(vk_cur->cmd, vk_lent_buf, t->image,
                             VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
                             vk_num_lent, vk_lent);
    vk_image_barrier(t->image, 0,
                     VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
                     VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL,
                     VK_ACCESS_TRANSFER_WRITE_BIT, VK_ACCESS_SHADER_READ_BIT,
                     VK_PIPELINE_STAGE_TRANSFER_BIT,
                     VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT, VK_IMAGE_ASPECT_COLOR_BIT);
    vk_num_lent = 0;
}

static unsigned char *hwvk_tex_lend(int tex, int x, int y, int w, int h, int *pitch)
{
    VkBuffer buf;
    VkDeviceSize off;
    VkBufferImageCopy *r;
    unsigned char *dst;

    if (!vk_cur || tex < 0 || tex >= HW_MAX_TEXTURES || !vk_tex[tex].used
        || w <= 0 || h <= 0)
        return NULL;
    dst = (unsigned char *)vk_stage((VkDeviceSize)w * h * 4, &buf, &off);
    if (!dst)
        return NULL;
    /* Overlapping blocks of one copy are not allowed, and a first copy
     * into a texture stands alone: both go out before this one. */
    if (   vk_num_lent
        && (   tex != vk_lent_tex || buf != vk_lent_buf
            || vk_num_lent >= VK_MAX_LENT || !vk_tex[tex].inited[0]
            || vk_lent_overlaps(x, y, w, h)))
        vk_lent_flush();
    vk_lent_tex = tex;
    vk_lent_buf = buf;
    r = &vk_lent[vk_num_lent++];
    memset(r, 0, sizeof(*r));
    r->bufferOffset                = off;
    r->imageSubresource.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
    r->imageSubresource.layerCount = 1;
    r->imageOffset.x      = x;
    r->imageOffset.y      = y;
    r->imageExtent.width  = (uint32_t)w;
    r->imageExtent.height = (uint32_t)h;
    r->imageExtent.depth  = 1;
    *pitch = w * 4;
    return dst;
}

static void hwvk_tex_upload(int tex, int level, int x, int y, int w, int h,
                            const unsigned char *rgba, int pitch)
{
    vk_tex_t *t;
    VkBuffer buf;
    VkDeviceSize off;
    unsigned char *dst;
    VkBufferImageCopy r;
    int row;

    vk_lent_flush();
    if (!vk_cur || tex < 0 || tex >= HW_MAX_TEXTURES || !vk_tex[tex].used
        || level >= vk_tex[tex].levels)
        return;
    t   = &vk_tex[tex];
    dst = (unsigned char *)vk_stage((VkDeviceSize)w * h * 4, &buf, &off);
    if (!dst)
        return;
    for (row = 0; row < h; row++)
        memcpy(dst + (size_t)row * w * 4, rgba + (size_t)row * pitch, (size_t)w * 4);

    if (t->inited[level])
        vk_image_barrier(t->image, (uint32_t)level,
                         VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL,
                         VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
                         VK_ACCESS_SHADER_READ_BIT, VK_ACCESS_TRANSFER_WRITE_BIT,
                         VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT,
                         VK_PIPELINE_STAGE_TRANSFER_BIT, VK_IMAGE_ASPECT_COLOR_BIT);
    else
        vk_image_barrier(t->image, (uint32_t)level, VK_IMAGE_LAYOUT_UNDEFINED,
                         VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
                         0, VK_ACCESS_TRANSFER_WRITE_BIT,
                         VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT,
                         VK_PIPELINE_STAGE_TRANSFER_BIT, VK_IMAGE_ASPECT_COLOR_BIT);
    t->inited[level] = 1;

    memset(&r, 0, sizeof(r));
    r.bufferOffset                = off;
    r.imageSubresource.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
    r.imageSubresource.mipLevel   = (uint32_t)level;
    r.imageSubresource.layerCount = 1;
    r.imageOffset.x      = x;
    r.imageOffset.y      = y;
    r.imageExtent.width  = (uint32_t)w;
    r.imageExtent.height = (uint32_t)h;
    r.imageExtent.depth  = 1;
    vkf.CmdCopyBufferToImage(vk_cur->cmd, buf, t->image,
                             VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &r);
    vk_image_barrier(t->image, (uint32_t)level,
                     VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
                     VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL,
                     VK_ACCESS_TRANSFER_WRITE_BIT, VK_ACCESS_SHADER_READ_BIT,
                     VK_PIPELINE_STAGE_TRANSFER_BIT,
                     VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT, VK_IMAGE_ASPECT_COLOR_BIT);
}

static void hwvk_tex_destroy(int tex)
{
    vk_tex_t *t;
    if (tex < 0 || tex >= HW_MAX_TEXTURES || !vk_tex[tex].used)
        return;
    if (tex == vk_lent_tex)
        vk_lent_flush();
    t = &vk_tex[tex];
    /* A frame in flight may still sample it: retire it with the slot. */
    if (vk_cur && vk_cur->num_dead_tex < VK_MAX_GARBAGE)
    {
        vk_cur->dead_tex[vk_cur->num_dead_tex++] = *t;
        memset(t, 0, sizeof(*t));
    }
    else if (vk_num_late_tex < VK_MAX_GARBAGE)
    {
        vk_late_tex[vk_num_late_tex++] = *t;
        memset(t, 0, sizeof(*t));
    }
    else
    {
        vk_wait_idle_locked();
        vk_tex_free(t);
    }
}

/* The staging a lent vertex buffer is being built in */
static VkBuffer     vk_vb_src;
static VkDeviceSize vk_vb_off;

static hw_vertex_t *hwvk_vb_lend(unsigned count, int *vb)
{
    int i;
    VkDeviceSize size = (VkDeviceSize)count * sizeof(hw_vertex_t);
    void *dst;

    if (!vk_cur || !count)
        return NULL;
    for (i = 0; i < VK_MAX_VBS; i++)
        if (!vk_vbs[i].buf)
            break;
    if (i == VK_MAX_VBS)
        return NULL;
    dst = vk_stage(size, &vk_vb_src, &vk_vb_off);
    if (!dst || !vk_buffer_create(&vk_vbs[i], size,
            VK_BUFFER_USAGE_VERTEX_BUFFER_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT, false))
    {
        vk_buffer_destroy(&vk_vbs[i]);
        return NULL;
    }
    *vb = i;
    return (hw_vertex_t *)dst;
}

static int hwvk_vb_done(int vb, unsigned used)
{
    VkBufferCopy r;
    VkBufferMemoryBarrier b;

    if (!vk_cur || vb < 0 || vb >= VK_MAX_VBS || !vk_vbs[vb].buf)
        return -1;
    if (!used)
        return vb;
    r.srcOffset = vk_vb_off;
    r.dstOffset = 0;
    r.size      = (VkDeviceSize)used * sizeof(hw_vertex_t);
    vkf.CmdCopyBuffer(vk_cur->cmd, vk_vb_src, vk_vbs[vb].buf, 1, &r);
    /* The draws of this same command buffer read what was just copied. */
    memset(&b, 0, sizeof(b));
    b.sType               = VK_STRUCTURE_TYPE_BUFFER_MEMORY_BARRIER;
    b.srcAccessMask       = VK_ACCESS_TRANSFER_WRITE_BIT;
    b.dstAccessMask       = VK_ACCESS_VERTEX_ATTRIBUTE_READ_BIT;
    b.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    b.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    b.buffer              = vk_vbs[vb].buf;
    b.size                = VK_WHOLE_SIZE;
    vkf.CmdPipelineBarrier(vk_cur->cmd, VK_PIPELINE_STAGE_TRANSFER_BIT,
                           VK_PIPELINE_STAGE_VERTEX_INPUT_BIT, 0,
                           0, NULL, 1, &b, 0, NULL);
    return vb;
}

static int hwvk_vb_create(const hw_vertex_t *v, unsigned count)
{
    int vb = -1;
    hw_vertex_t *dst = hwvk_vb_lend(count, &vb);
    if (!dst)
        return -1;
    memcpy(dst, v, (size_t)count * sizeof(*v));
    return hwvk_vb_done(vb, count);
}

static void hwvk_vb_destroy(int vb)
{
    if (vb < 0 || vb >= VK_MAX_VBS || !vk_vbs[vb].buf)
        return;
    if (vk_cur && vk_cur->num_dead_buf < VK_MAX_VBS)
    {
        vk_cur->dead_buf[vk_cur->num_dead_buf++] = vk_vbs[vb];
        memset(&vk_vbs[vb], 0, sizeof(vk_vbs[vb]));
    }
    else if (vk_num_late_buf < VK_MAX_VBS)
    {
        vk_late_buf[vk_num_late_buf++] = vk_vbs[vb];
        memset(&vk_vbs[vb], 0, sizeof(vk_vbs[vb]));
    }
    else
    {
        vk_wait_idle_locked();
        vk_buffer_destroy(&vk_vbs[vb]);
    }
}

/* One slot's images, views and framebuffers. */
typedef struct vk_target_set_s {
    VkImage        image, mv_image, mask, layer, depth;
    VkDeviceMemory mem, mv_mem, mask_mem, layer_mem, depth_mem;
    VkImageView    view, mv_view, mask_view, layer_view, depth_view;
    VkFramebuffer  fb, mv_fb, mask_fb, layer_fb;
} vk_target_set_t;

/* Targets of a size no longer drawn at.  The frontend may still hold
 * the last frames made in them, and their depth and motion vectors for
 * its upscaler, so they are kept for a number of frames after the
 * change and only then destroyed. */
#define VK_RETIRE_FRAMES 16
#define VK_MAX_RETIRED   8
static struct {
    vk_target_set_t set[VK_FRAME_SLOTS];
    int             frames_left;
} vk_retired[VK_MAX_RETIRED];

static void vk_target_set_destroy(vk_target_set_t *t)
{
    if (t->fb)         vkf.DestroyFramebuffer(vk_dev, t->fb, NULL);
    if (t->mv_fb)      vkf.DestroyFramebuffer(vk_dev, t->mv_fb, NULL);
    if (t->mask_fb)    vkf.DestroyFramebuffer(vk_dev, t->mask_fb, NULL);
    if (t->layer_fb)   vkf.DestroyFramebuffer(vk_dev, t->layer_fb, NULL);
    if (t->view)       vkf.DestroyImageView(vk_dev, t->view, NULL);
    if (t->mv_view)    vkf.DestroyImageView(vk_dev, t->mv_view, NULL);
    if (t->mask_view)  vkf.DestroyImageView(vk_dev, t->mask_view, NULL);
    if (t->layer_view) vkf.DestroyImageView(vk_dev, t->layer_view, NULL);
    if (t->depth_view) vkf.DestroyImageView(vk_dev, t->depth_view, NULL);
    if (t->image)      vkf.DestroyImage(vk_dev, t->image, NULL);
    if (t->mv_image)   vkf.DestroyImage(vk_dev, t->mv_image, NULL);
    if (t->mask)       vkf.DestroyImage(vk_dev, t->mask, NULL);
    if (t->layer)      vkf.DestroyImage(vk_dev, t->layer, NULL);
    if (t->depth)      vkf.DestroyImage(vk_dev, t->depth, NULL);
    if (t->mem)        vkf.FreeMemory(vk_dev, t->mem, NULL);
    if (t->mv_mem)     vkf.FreeMemory(vk_dev, t->mv_mem, NULL);
    if (t->mask_mem)   vkf.FreeMemory(vk_dev, t->mask_mem, NULL);
    if (t->layer_mem)  vkf.FreeMemory(vk_dev, t->layer_mem, NULL);
    if (t->depth_mem)  vkf.FreeMemory(vk_dev, t->depth_mem, NULL);
    memset(t, 0, sizeof(*t));
}

static void vk_slot_take_targets(vk_slot_t *s, vk_target_set_t *t)
{
    t->image = s->image;   t->mv_image = s->mv_image;   t->depth = s->depth;
    t->mem   = s->mem;     t->mv_mem   = s->mv_mem;     t->depth_mem = s->depth_mem;
    t->view  = s->view;    t->mv_view  = s->mv_view;    t->depth_view = s->depth_view;
    t->fb    = s->fb;      t->mv_fb    = s->mv_fb;
    t->mask  = s->mask;    t->mask_mem = s->mask_mem;
    t->mask_view = s->mask_view;       t->mask_fb = s->mask_fb;
    s->mask      = VK_NULL_HANDLE;
    s->mask_mem  = VK_NULL_HANDLE;
    s->mask_view = VK_NULL_HANDLE;
    s->mask_fb   = VK_NULL_HANDLE;
    t->layer      = s->layer;      t->layer_mem = s->layer_mem;
    t->layer_view = s->layer_view; t->layer_fb  = s->layer_fb;
    s->layer      = VK_NULL_HANDLE;
    s->layer_mem  = VK_NULL_HANDLE;
    s->layer_view = VK_NULL_HANDLE;
    s->layer_fb   = VK_NULL_HANDLE;
    s->fb = s->mv_fb = VK_NULL_HANDLE;
    s->view = s->mv_view = s->depth_view = VK_NULL_HANDLE;
    s->image = s->mv_image = s->depth = VK_NULL_HANDLE;
    s->mem = s->mv_mem = s->depth_mem = VK_NULL_HANDLE;
}

/* Destroys the slots' targets now: such as nothing was drawn to. */
static void vk_targets_drop(void)
{
    unsigned i;
    for (i = 0; i < vk_num_slots; i++)
    {
        vk_target_set_t t;
        vk_slot_take_targets(&vk_slots[i], &t);
        vk_target_set_destroy(&t);
    }
    vk_w = vk_h = 0;
}

/* And those set aside too: for the context going away, after a wait. */
static void vk_targets_destroy(void)
{
    unsigned i, k;
    vk_targets_drop();
    for (k = 0; k < VK_MAX_RETIRED; k++)
    {
        for (i = 0; i < VK_FRAME_SLOTS; i++)
            vk_target_set_destroy(&vk_retired[k].set[i]);
        vk_retired[k].frames_left = 0;
    }
    vk_w = vk_h = 0;
}

/* Sets the targets aside for a change of size.  False: as many are kept as
 * there is room for, and the size stays. */
static qboolean vk_targets_retire(void)
{
    unsigned i, k;
    if (!vk_w)
        return true;            /* (there are none yet) */
    for (k = 0; k < VK_MAX_RETIRED; k++)
        if (vk_retired[k].frames_left <= 0)
            break;
    if (k == VK_MAX_RETIRED)
        return false;
    for (i = 0; i < vk_num_slots && i < VK_FRAME_SLOTS; i++)
        vk_slot_take_targets(&vk_slots[i], &vk_retired[k].set[i]);
    vk_retired[k].frames_left = VK_RETIRE_FRAMES;
    vk_w = vk_h = 0;
    return true;
}

/* A frame has gone out: the sets kept are one frame nearer their end. */
static void vk_retired_tick(void)
{
    unsigned i, k;
    for (k = 0; k < VK_MAX_RETIRED; k++)
        if (vk_retired[k].frames_left > 0 && --vk_retired[k].frames_left == 0)
            for (i = 0; i < VK_FRAME_SLOTS; i++)
                vk_target_set_destroy(&vk_retired[k].set[i]);
}

static qboolean vk_targets_create(int w, int h)
{
    unsigned i;
    VkFramebufferCreateInfo fi;
    VkImageView att[2];

    for (i = 0; i < vk_num_slots; i++)
    {
        vk_slot_t *s = &vk_slots[i];
        /* Depth is per slot: the upscaler reads it with the frame. */
        if (!vk_image_create(&s->depth, &s->depth_mem, &s->depth_view, vk_depth_format,
                             w, h, 1,
                             VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT | VK_IMAGE_USAGE_SAMPLED_BIT,
                             VK_IMAGE_ASPECT_DEPTH_BIT, NULL))
            return false;
        if (!vk_image_create(&s->image, &s->mem, &s->view, VK_FORMAT_R8G8B8A8_UNORM,
                             w, h, 1,
                             VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_SAMPLED_BIT
                             | VK_IMAGE_USAGE_TRANSFER_SRC_BIT,
                             VK_IMAGE_ASPECT_COLOR_BIT, &s->retro.create_info))
            return false;
        if (!vk_image_create(&s->mv_image, &s->mv_mem, &s->mv_view,
                             VK_FORMAT_R16G16_SFLOAT, w, h, 1,
                             VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_SAMPLED_BIT,
                             VK_IMAGE_ASPECT_COLOR_BIT, NULL))
            return false;
        if (hw_upscale_active
            && (!vk_image_create(&s->mask, &s->mask_mem, &s->mask_view,
                                 VK_FORMAT_R8_UNORM, w, h, 1,
                                 VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_SAMPLED_BIT,
                                 VK_IMAGE_ASPECT_COLOR_BIT, NULL)
                || !vk_image_create(&s->layer, &s->layer_mem, &s->layer_view,
                                    VK_FORMAT_R8G8B8A8_UNORM, w, h, 1,
                                    VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT
                                    | VK_IMAGE_USAGE_SAMPLED_BIT,
                                    VK_IMAGE_ASPECT_COLOR_BIT, NULL)))
            return false;
        s->retro.image_view   = s->view;
        s->retro.image_layout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;

        att[0] = s->view;
        att[1] = s->depth_view;
        memset(&fi, 0, sizeof(fi));
        fi.sType           = VK_STRUCTURE_TYPE_FRAMEBUFFER_CREATE_INFO;
        fi.renderPass      = vk_pass;
        fi.attachmentCount = 2;
        fi.pAttachments    = att;
        fi.width           = (uint32_t)w;
        fi.height          = (uint32_t)h;
        fi.layers          = 1;
        if (vkf.CreateFramebuffer(vk_dev, &fi, NULL, &s->fb) != VK_SUCCESS)
            return false;
        fi.renderPass      = vk_mv_pass;
        fi.attachmentCount = 1;
        fi.pAttachments    = &s->mv_view;
        if (vkf.CreateFramebuffer(vk_dev, &fi, NULL, &s->mv_fb) != VK_SUCCESS)
            return false;
        fi.renderPass      = vk_mask_pass;
        fi.pAttachments    = &s->mask_view;
        if (s->mask && vkf.CreateFramebuffer(vk_dev, &fi, NULL, &s->mask_fb) != VK_SUCCESS)
            return false;
        fi.renderPass      = vk_layer_pass;
        fi.pAttachments    = &s->layer_view;
        if (s->layer && vkf.CreateFramebuffer(vk_dev, &fi, NULL, &s->layer_fb) != VK_SUCCESS)
            return false;
        s->depth_new = true;
    }
    vk_w = w;
    vk_h = h;
    vk_w_up = hw_upscale_active;
    return true;
}

static qboolean hwvk_frame_begin(int *pw, int *ph, hw_frame_t *frame)
{
    VkCommandBufferBeginInfo bi;
    unsigned index;
    vk_slot_t *s;
    int w, h;

    vk_cur = NULL;
    if (!vk_generation || !vk_if)
        return false;
    /* The slots go round in the core's own order, each with a fence of
     * its own: the frontend's sync index says nothing about them once
     * its video runs on another thread, where it is that thread's frame
     * and not this one's.  A slot whose last frame the GPU has not
     * finished is not touched: the frame is skipped, never waited for. */
    index = vk_next_slot;
    s     = &vk_slots[index];
    if (s->pending)
    {
        if (vkf.GetFenceStatus(vk_dev, s->fence) != VK_SUCCESS)
            return false;
        s->pending = false;
    }

    /* The upscaler: whether it takes this frame, and at what size. */
    hw_sharpness(0.0f);
    if (vk_up && vk_up->get_request)
    {
        struct retro_hw_upscaler_request rq;
        memset(&rq, 0, sizeof(rq));
        if (   vk_up->get_request(vk_up->handle, &rq)
            && rq.render_width  >= 16 && rq.render_width  <= 8192
            && rq.render_height >= 16 && rq.render_height <= 8192)
        {
            hw_upscale_active = !hw_cs || hw_cs_upscaled(&rq, *pw, *ph);
            hw_sharpness(hw_upscale_active ? rq.mip_bias : 0.0f);
        }
        if (hw_upscale_active && !hw_cs)
        {
            *pw = (int)rq.render_width;
            *ph = (int)rq.render_height;
        }
        if (hw_upscale_active)
            hw_jitter_cycle(&rq, *pw, *ph);
    }
    w = *pw;
    h = *ph;

    if (w != vk_w || h != vk_h || (hw_upscale_active && !vk_w_up))
    {
        /* The old targets are set aside, not destroyed and not waited
         * for: the frontend may still be showing a frame made in them.
         * Where the size keeps changing and there is no room for more, the
         * frame is left out, until the oldest are done with. */
        if (!vk_targets_retire())
        {
            vk_retired_tick();
            return false;
        }
        if (!vk_targets_create(w, h))
        {
            vk_targets_drop();
            return false;
        }
    }
    vk_slot_collect(s);
    if (s->depth_new)
    {
        /* (now, as this slot's last frame is done, and not when it was made) */
        vk_write_sampler_set(s->depth_set, 1, s->depth_view, vk_sampler[0],
                             VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);
        if (s->layer)
            vk_write_sampler_set(s->layer_set, 1, s->layer_view, vk_sampler[0],
                                 VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);
        s->depth_new = false;
    }
    /* What was let go between frames retires with this slot. */
    while (vk_num_late_tex && s->num_dead_tex < VK_MAX_GARBAGE)
        s->dead_tex[s->num_dead_tex++] = vk_late_tex[--vk_num_late_tex];
    while (vk_num_late_buf && s->num_dead_buf < VK_MAX_VBS)
        s->dead_buf[s->num_dead_buf++] = vk_late_buf[--vk_num_late_buf];

    vkf.ResetCommandBuffer(s->cmd, 0);
    memset(&bi, 0, sizeof(bi));
    bi.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO;
    bi.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
    if (vkf.BeginCommandBuffer(s->cmd, &bi) != VK_SUCCESS)
        return false;

    vk_cur         = s;
    vk_num_lent    = 0;
    if (hw_cs)
        hw_cs->data = (unsigned char *)s->staging.ptr;
    frame->verts   = (hw_vertex_t *)s->verts.ptr;
    frame->indices = (unsigned *)s->indices.ptr;
    /* The blocks are written straight into the slot's uniform buffer. */
    frame->consts        = (hw_consts_t *)s->ubo.ptr;
    frame->consts_stride = (unsigned)vk_ubo_stride;
    return true;
}

/* Binds what a draw reads its vertices from; *cur is the buffer that is
 * bound now, -2 for none that another draw could go on with.  was: those
 * of the last frame too, for the motion pass. */
static void vk_bind_vertices(vk_slot_t *s, const hw_draw_t *d, qboolean was, int *cur)
{
    const int input = hw_pipe_desc[d->pipe].input;

    if (input == HW_IN_POSES)
    {
        VkBuffer     buf[5];
        VkDeviceSize at[5];
        buf[0] = buf[1] = buf[2] = buf[3] = buf[4] = vk_vbs[d->vb].buf;
        at[0]  = d->st;
        at[1]  = d->pose[0];
        at[2]  = d->pose[1];
        at[3]  = d->was[0];
        at[4]  = d->was[1];
        vkf.CmdBindVertexBuffers(s->cmd, 0, was ? 5 : 3, buf, at);
        *cur = -2;
    }
    else if (input == HW_IN_PARTICLES)
    {
        VkBuffer     buf[3];
        VkDeviceSize at[3];
        buf[0] = buf[1] = buf[2] = s->verts.buf;
        at[0]  = d->st;
        at[1]  = d->pose[0];
        at[2]  = d->was[0];
        vkf.CmdBindVertexBuffers(s->cmd, 0, was ? 3 : 2, buf, at);
        *cur = -2;
    }
    else if (d->vb != *cur)
    {
        const VkDeviceSize zero = 0;
        vkf.CmdBindVertexBuffers(s->cmd, 0, 1,
            d->vb == HW_VB_STREAM ? &s->verts.buf : &vk_vbs[d->vb].buf, &zero);
        *cur = d->vb;
    }
}

/* HW_DRAW_GRAB: out of the render pass, a copy, and on with the pass */
static void vk_grab(vk_slot_t *s, vk_tex_t *t, VkRenderPassBeginInfo *rp)
{
    VkImageCopy r;

    vkf.CmdEndRenderPass(s->cmd);
    vk_image_barrier(s->image, 0, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL,
                     VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
                     VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT, VK_ACCESS_TRANSFER_READ_BIT,
                     VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT
                     | VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT,
                     VK_PIPELINE_STAGE_TRANSFER_BIT, VK_IMAGE_ASPECT_COLOR_BIT);
    /* (an earlier frame may be reading it) */
    vk_image_barrier(t->image, 0, VK_IMAGE_LAYOUT_UNDEFINED,
                     VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
                     0, VK_ACCESS_TRANSFER_WRITE_BIT,
                     VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT,
                     VK_PIPELINE_STAGE_TRANSFER_BIT, VK_IMAGE_ASPECT_COLOR_BIT);
    memset(&r, 0, sizeof(r));
    r.srcSubresource.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
    r.srcSubresource.layerCount = 1;
    r.dstSubresource            = r.srcSubresource;
    r.extent.width              = (uint32_t)(t->w < vk_w ? t->w : vk_w);
    r.extent.height             = (uint32_t)(t->h < vk_h ? t->h : vk_h);
    r.extent.depth              = 1;
    vkf.CmdCopyImage(s->cmd, s->image, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
                     t->image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &r);
    vk_image_barrier(t->image, 0, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
                     VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL,
                     VK_ACCESS_TRANSFER_WRITE_BIT, VK_ACCESS_SHADER_READ_BIT,
                     VK_PIPELINE_STAGE_TRANSFER_BIT,
                     VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT, VK_IMAGE_ASPECT_COLOR_BIT);
    vk_image_barrier(s->image, 0, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
                     VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL,
                     0, VK_ACCESS_COLOR_ATTACHMENT_READ_BIT
                     | VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT,
                     VK_PIPELINE_STAGE_TRANSFER_BIT,
                     VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT, VK_IMAGE_ASPECT_COLOR_BIT);
    vk_image_barrier(s->depth, 0, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL,
                     VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL,
                     VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT,
                     VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_READ_BIT
                     | VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT,
                     VK_PIPELINE_STAGE_LATE_FRAGMENT_TESTS_BIT
                     | VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT,
                     VK_PIPELINE_STAGE_EARLY_FRAGMENT_TESTS_BIT
                     | VK_PIPELINE_STAGE_LATE_FRAGMENT_TESTS_BIT, VK_IMAGE_ASPECT_DEPTH_BIT);
    rp->renderPass = vk_pass_on;
    vkf.CmdBeginRenderPass(s->cmd, rp, VK_SUBPASS_CONTENTS_INLINE);
}

#define VK_CS_STAGES (VK_SHADER_STAGE_COMPUTE_BIT | VK_SHADER_STAGE_FRAGMENT_BIT)

static void vk_cs_barrier(VkPipelineStageFlags src, VkAccessFlags src_access,
                          VkPipelineStageFlags dst, VkAccessFlags dst_access)
{
    VkMemoryBarrier b;
    memset(&b, 0, sizeof(b));
    b.sType         = VK_STRUCTURE_TYPE_MEMORY_BARRIER;
    b.srcAccessMask = src_access;
    b.dstAccessMask = dst_access;
    vkf.CmdPipelineBarrier(vk_cur->cmd, src, dst, 0, 1, &b, 0, NULL, 0, NULL);
}

/* What light comes through, over the depth it was drawn against */
static void vk_mask_record(vk_slot_t *s, const hw_draw_t *draws, unsigned num_draws,
                           const VkRect2D *view, const VkRect2D *full)
{
    int pipe = -1, cur_vb = -2;
    unsigned i;

    for (i = 0; i < num_draws; i++)
    {
        const hw_draw_t *d = &draws[i];
        const qboolean stays = d->motion == HW_STAYS;
        const int want = stays ? 3 : d->pipe == HW_PIPE_TURB_BLEND ? 2
                                   : hw_pipe_desc[d->pipe].cull;
        const uint32_t dyn = (uint32_t)(d->consts * vk_ubo_stride);

        /* (nothing to hide before there is something) */
        if (!(stays ? pipe >= 0 : d->flags & HW_DRAW_THROUGH)
            || d->tex0 < 0 || !vk_tex[d->tex0].used)
            continue;
        if (d->vb != HW_VB_STREAM && (d->vb < 0 || !vk_vbs[d->vb].buf))
            continue;
        if (pipe < 0 || (pipe == 3) != stays)
        {
            vkf.CmdSetScissor(s->cmd, 0, 1, stays ? full : view);
            if (!stays)
                vkf.CmdBindDescriptorSets(s->cmd, VK_PIPELINE_BIND_POINT_GRAPHICS,
                                          vk_pipe_layout, 1, 1, &s->depth_set, 0, NULL);
        }
        if (pipe != want)
            vkf.CmdBindPipeline(s->cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, vk_mask_pipe[want]);
        pipe = want;
        vk_bind_vertices(s, d, false, &cur_vb);
        vkf.CmdBindDescriptorSets(s->cmd, VK_PIPELINE_BIND_POINT_GRAPHICS,
                                  vk_pipe_layout, 0, 1, &s->ubo_set, 1, &dyn);
        vkf.CmdBindDescriptorSets(s->cmd, VK_PIPELINE_BIND_POINT_GRAPHICS,
                                  vk_pipe_layout, stays ? 1 : 2, 1,
                                  &vk_tex[d->tex0].set[stays ? 0 : 1], 0, NULL);
        vkf.CmdDrawIndexed(s->cmd, d->count, d->instances, d->first, 0, 0);
    }
}

/* The compute renderer's frame: the view is made in its buffer */
static void vk_cs_record(vk_slot_t *s)
{
    VkBufferCopy c[64];
    unsigned i, n = 0;

    /* (the frames before this one read and write the same two) */
    vk_cs_barrier(VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT | VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT,
                  VK_ACCESS_SHADER_WRITE_BIT,
                  VK_PIPELINE_STAGE_TRANSFER_BIT | VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,
                  VK_ACCESS_TRANSFER_WRITE_BIT | VK_ACCESS_SHADER_READ_BIT
                  | VK_ACCESS_SHADER_WRITE_BIT);
    for (i = 0; i < hw_cs->num_copies; i++)
    {
        c[n].srcOffset = hw_cs->copies[i].from;
        c[n].dstOffset = hw_cs->copies[i].to;
        c[n].size      = hw_cs->copies[i].size;
        if (++n == 64 || i + 1 == hw_cs->num_copies)
        {
            vkf.CmdCopyBuffer(s->cmd, s->staging.buf, vk_cs_texels.buf, n, c);
            n = 0;
        }
    }
    if (hw_cs->num_copies)
        vk_cs_barrier(VK_PIPELINE_STAGE_TRANSFER_BIT, VK_ACCESS_TRANSFER_WRITE_BIT,
                      VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT
                      | VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT, VK_ACCESS_SHADER_READ_BIT);
    vkf.CmdBindDescriptorSets(s->cmd, VK_PIPELINE_BIND_POINT_COMPUTE, vk_cs_layout,
                              0, 1, &vk_cs_set[s - vk_slots], 0, NULL);
    for (i = 0; i < hw_cs->num_jobs; i++)
    {
        const hw_cs_job_t *j = &hw_cs->jobs[i];

        if (!i || j->what != j[-1].what)
            vkf.CmdBindPipeline(s->cmd, VK_PIPELINE_BIND_POINT_COMPUTE, vk_cs_pipe[j->what]);
        vkf.CmdPushConstants(s->cmd, vk_cs_layout, VK_CS_STAGES, 0, sizeof(j->push), j->push);
        vkf.CmdDispatch(s->cmd, j->groups, 1, 1);
        vk_cs_barrier(VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_ACCESS_SHADER_WRITE_BIT,
                      VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT
                      | VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT,
                      VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_SHADER_WRITE_BIT);
    }
}

/* For an upscaler: what is over the view goes into a layer of its own, which
 * is then laid over it a part of a pixel off, as the view is */
static void vk_layer_record(vk_slot_t *s, const hw_draw_t *draws, unsigned first,
                            unsigned num_draws, VkRenderPassBeginInfo rp, const VkViewport *vp,
                            const VkRect2D *full)
{
    VkClearValue none;
    int pipe = -1, cur_vb = -2;
    unsigned i;

    memset(&none, 0, sizeof(none));
    rp.renderPass      = vk_layer_pass;
    rp.framebuffer     = s->layer_fb;
    rp.clearValueCount = 1;
    rp.pClearValues    = &none;
    vkf.CmdBeginRenderPass(s->cmd, &rp, VK_SUBPASS_CONTENTS_INLINE);
    vkf.CmdSetViewport(s->cmd, 0, 1, vp);
    vkf.CmdSetScissor(s->cmd, 0, 1, full);
    vkf.CmdBindIndexBuffer(s->cmd, s->indices.buf, 0, VK_INDEX_TYPE_UINT32);
    for (i = first; i < num_draws; i++)
    {
        const hw_draw_t *d = &draws[i];
        const int want     = d->pipe == HW_PIPE_2D_ADD;
        const uint32_t dyn = (uint32_t)(d->consts * vk_ubo_stride);

        if (d->tex0 < 0 || !vk_tex[d->tex0].used)
            continue;
        if (pipe != want)
            vkf.CmdBindPipeline(s->cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, vk_layer_pipe[want]);
        pipe = want;
        vk_bind_vertices(s, d, false, &cur_vb);
        vkf.CmdBindDescriptorSets(s->cmd, VK_PIPELINE_BIND_POINT_GRAPHICS,
                                  vk_pipe_layout, 0, 1, &s->ubo_set, 1, &dyn);
        vkf.CmdBindDescriptorSets(s->cmd, VK_PIPELINE_BIND_POINT_GRAPHICS,
                                  vk_pipe_layout, 1, 1, &vk_tex[d->tex0].set[0], 0, NULL);
        vkf.CmdDrawIndexed(s->cmd, d->count, d->instances, d->first, 0, 0);
    }
    vkf.CmdEndRenderPass(s->cmd);
}

static void hwvk_frame_end(const hw_draw_t *draws, unsigned num_draws,
                           unsigned num_verts, unsigned num_indices,
                           unsigned num_consts, const int *scissor)
{
    vk_slot_t *s = vk_cur;
    VkRenderPassBeginInfo rp;
    VkClearValue clear[2];
    VkViewport vp;
    VkRect2D full, view;
    VkSubmitInfo si;
    unsigned i;
    int cur_pipe = -1, cur_vb = -2, cur_t0 = -1, cur_t1 = -1, cur_sc = -1;
    unsigned cur_consts = ~0u, over = num_draws;
    int level;

    (void)num_verts;
    (void)num_indices;
    if (!s)
        return;
    vk_lent_flush();
    if (hw_cs)
        vk_cs_record(s);

    memset(clear, 0, sizeof(clear));
    clear[0].color.float32[3]   = 1.0f;
    clear[1].depthStencil.depth = 1.0f;
    memset(&rp, 0, sizeof(rp));
    rp.sType                    = VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO;
    rp.renderPass               = vk_pass;
    rp.framebuffer              = s->fb;
    rp.renderArea.extent.width  = (uint32_t)vk_w;
    rp.renderArea.extent.height = (uint32_t)vk_h;
    rp.clearValueCount          = 2;
    rp.pClearValues             = clear;

    vp.x = vp.y = 0.0f;
    vp.width    = (float)vk_w;
    vp.height   = (float)vk_h;
    vp.minDepth = 0.0f;
    vp.maxDepth = 1.0f;
    full.offset.x = full.offset.y = 0;
    full.extent.width  = (uint32_t)vk_w;
    full.extent.height = (uint32_t)vk_h;
    view.offset.x = scissor[0] < 0 ? 0 : scissor[0];
    view.offset.y = scissor[1] < 0 ? 0 : scissor[1];
    view.extent.width  = (uint32_t)(scissor[2] > vk_w - view.offset.x
                                    ? vk_w - view.offset.x : scissor[2]);
    view.extent.height = (uint32_t)(scissor[3] > vk_h - view.offset.y
                                    ? vk_h - view.offset.y : scissor[3]);
    if (hw_upscale_active && hw_view.valid && !hw_cs && num_consts < HW_MAX_CONSTS)
        over = hw_first_over(draws, num_draws);
    if (over < num_draws)
        vk_layer_record(s, draws, over, num_draws, rp, &vp, &full);
    vkf.CmdBeginRenderPass(s->cmd, &rp, VK_SUBPASS_CONTENTS_INLINE);
    vkf.CmdSetViewport(s->cmd, 0, 1, &vp);
    if (hw_cs)
    {
        vkf.CmdSetScissor(s->cmd, 0, 1, &full);
        vkf.CmdBindPipeline(s->cmd, VK_PIPELINE_BIND_POINT_GRAPHICS,
                            hw_upscale_active ? vk_cs_depth : vk_cs_final);
        vkf.CmdBindDescriptorSets(s->cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, vk_cs_layout,
                                  0, 1, &vk_cs_set[s - vk_slots], 0, NULL);
        vkf.CmdPushConstants(s->cmd, vk_cs_layout, VK_CS_STAGES, 0,
                             sizeof(hw_cs->final_push), hw_cs->final_push);
        vkf.CmdDraw(s->cmd, 3, 1, 0, 0);
    }
    level = hw_level_filter + hw_view.sharper * HW_FILTER_COUNT;
    if (num_draws)
        vkf.CmdBindIndexBuffer(s->cmd, s->indices.buf, 0, VK_INDEX_TYPE_UINT32);

    for (i = 0; i < over; i++)
    {
        const hw_draw_t *d = &draws[i];
        int sc = (d->flags & HW_DRAW_SCISSOR) ? 1 : 0;

        if (d->tex0 < 0 || d->tex1 < 0 || !vk_tex[d->tex0].used
            || !vk_tex[d->tex1].used)
            continue;
        if (d->vb != HW_VB_STREAM && (d->vb < 0 || !vk_vbs[d->vb].buf))
            continue;
        if (d->flags & HW_DRAW_GRAB)
            vk_grab(s, &vk_tex[d->tex0], &rp);
        if (d->pipe != cur_pipe)
        {
            vkf.CmdBindPipeline(s->cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, vk_pipes[d->pipe]);
            cur_pipe = d->pipe;
        }
        if (sc != cur_sc)
        {
            vkf.CmdSetScissor(s->cmd, 0, 1, sc ? &view : &full);
            cur_sc = sc;
        }
        vk_bind_vertices(s, d, false, &cur_vb);
        if (d->consts != cur_consts)
        {
            uint32_t dyn = (uint32_t)(d->consts * vk_ubo_stride);
            vkf.CmdBindDescriptorSets(s->cmd, VK_PIPELINE_BIND_POINT_GRAPHICS,
                                      vk_pipe_layout, 0, 1, &s->ubo_set, 1, &dyn);
            cur_consts = d->consts;
        }
        if (d->tex0 != cur_t0)
        {
            vkf.CmdBindDescriptorSets(s->cmd, VK_PIPELINE_BIND_POINT_GRAPHICS,
                                      vk_pipe_layout, 1, 1, &vk_tex[d->tex0].set[
                                          vk_tex[d->tex0].levels > 1 && level
                                          ? 1 + level : 0], 0, NULL);
            cur_t0 = d->tex0;
        }
        if (d->tex1 != cur_t1)
        {
            vkf.CmdBindDescriptorSets(s->cmd, VK_PIPELINE_BIND_POINT_GRAPHICS,
                                      vk_pipe_layout, 2, 1, &vk_tex[d->tex1].set[1], 0, NULL);
            cur_t1 = d->tex1;
        }
        vkf.CmdDrawIndexed(s->cmd, d->count, d->instances, d->first, 0, 0);
    }
    if (over < num_draws)
    {
        /* (the block of the motion pass has the way) */
        const uint32_t dyn = (uint32_t)(num_consts * vk_ubo_stride);

        vkf.CmdBindPipeline(s->cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, vk_laid_pipe);
        vkf.CmdSetScissor(s->cmd, 0, 1, &full);
        vkf.CmdBindDescriptorSets(s->cmd, VK_PIPELINE_BIND_POINT_GRAPHICS,
                                  vk_pipe_layout, 0, 1, &s->ubo_set, 1, &dyn);
        vkf.CmdBindDescriptorSets(s->cmd, VK_PIPELINE_BIND_POINT_GRAPHICS,
                                  vk_pipe_layout, 1, 1, &s->layer_set, 0, NULL);
        vkf.CmdDraw(s->cmd, 3, 1, 0, 0);
    }
    vkf.CmdEndRenderPass(s->cmd);

    /* Motion vectors for the upscaler, from depth and the two views. */
    if (hw_cs && hw_upscale_active && hw_view.valid)
    {
        rp.renderPass      = vk_mv_pass;
        rp.framebuffer     = s->mv_fb;
        rp.clearValueCount = 1;
        vkf.CmdBeginRenderPass(s->cmd, &rp, VK_SUBPASS_CONTENTS_INLINE);
        vkf.CmdBindPipeline(s->cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, vk_cs_motion);
        vkf.CmdDraw(s->cmd, 3, 1, 0, 0);
        vkf.CmdEndRenderPass(s->cmd);
    }
    else if (hw_upscale_active && hw_view.valid && num_consts < HW_MAX_CONSTS)
    {
        hw_consts_t mvc;
        uint32_t dyn = (uint32_t)(num_consts * vk_ubo_stride);
        memset(&mvc, 0, sizeof(mvc));
        memcpy(mvc.mvp, hw_view.reproject, sizeof(mvc.mvp));
        mvc.params[0] = hw_view.jitter[0] * 2.0f / (float)vk_w;
        mvc.params[1] = hw_view.jitter[1] * 2.0f / (float)vk_h;
        mvc.params[2] = (float)vk_w;
        mvc.params[3] = (float)vk_h;
        mvc.tone[0]   = hw_view.jitter[0];
        mvc.tone[1]   = hw_view.jitter[1];
        mvc.tone[2]   = (float)(vk_w - 1);
        mvc.tone[3]   = (float)(vk_h - 1);
        memcpy((char *)s->ubo.ptr + (size_t)num_consts * (size_t)vk_ubo_stride,
               &mvc, sizeof(mvc));

        rp.renderPass      = vk_mv_pass;
        rp.framebuffer     = s->mv_fb;
        rp.clearValueCount = 1;
        vkf.CmdBeginRenderPass(s->cmd, &rp, VK_SUBPASS_CONTENTS_INLINE);
        vkf.CmdBindPipeline(s->cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, vk_mv_pipe);
        vkf.CmdSetViewport(s->cmd, 0, 1, &vp);
        vkf.CmdSetScissor(s->cmd, 0, 1, &full);
        vkf.CmdBindDescriptorSets(s->cmd, VK_PIPELINE_BIND_POINT_GRAPHICS,
                                  vk_pipe_layout, 0, 1, &s->ubo_set, 1, &dyn);
        vkf.CmdBindDescriptorSets(s->cmd, VK_PIPELINE_BIND_POINT_GRAPHICS,
                                  vk_pipe_layout, 1, 1, &s->depth_set, 0, NULL);
        vkf.CmdDraw(s->cmd, 3, 1, 0, 0);

        /* Entities that moved, over what the depth pass wrote. */
        cur_pipe = -1;
        cur_vb   = -2;
        for (i = 0; i < num_draws; i++)
        {
            const hw_draw_t *d = &draws[i];

            if (d->motion == HW_NO_MOTION || d->motion >= num_consts)
                continue;
            if (d->vb != HW_VB_STREAM && (d->vb < 0 || !vk_vbs[d->vb].buf))
                continue;
            if (cur_pipe < 0)
                vkf.CmdSetScissor(s->cmd, 0, 1, &view);
            if (d->flags & HW_DRAW_CUT)
            {
                if (d->tex0 < 0 || !vk_tex[d->tex0].used)
                    continue;
                if (cur_pipe != HW_IN_ALL)
                    vkf.CmdBindPipeline(s->cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, vk_cut_pipe);
                cur_pipe = HW_IN_ALL;
                vkf.CmdBindDescriptorSets(s->cmd, VK_PIPELINE_BIND_POINT_GRAPHICS,
                                          vk_pipe_layout, 2, 1, &vk_tex[d->tex0].set[1], 0, NULL);
            }
            else if (cur_pipe != hw_pipe_desc[d->pipe].input)
            {
                cur_pipe = hw_pipe_desc[d->pipe].input;
                vkf.CmdBindPipeline(s->cmd, VK_PIPELINE_BIND_POINT_GRAPHICS,
                                    vk_motion_pipe[cur_pipe]);
            }
            vk_bind_vertices(s, d, true, &cur_vb);
            dyn = (uint32_t)(d->motion * vk_ubo_stride);
            vkf.CmdBindDescriptorSets(s->cmd, VK_PIPELINE_BIND_POINT_GRAPHICS,
                                      vk_pipe_layout, 0, 1, &s->ubo_set, 1, &dyn);
            vkf.CmdDrawIndexed(s->cmd, d->count, d->instances, d->first, 0, 0);
        }

        /* And what is over the view stays. */
        cur_pipe = -1;
        for (i = 0; i < num_draws; i++)
        {
            const hw_draw_t *d = &draws[i];

            if (d->motion != HW_STAYS || d->tex0 < 0 || !vk_tex[d->tex0].used)
                continue;
            if (cur_pipe < 0)
            {
                cur_pipe = 0;
                vkf.CmdSetScissor(s->cmd, 0, 1, &full);
                vkf.CmdBindPipeline(s->cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, vk_still_pipe);
            }
            vk_bind_vertices(s, d, true, &cur_vb);
            dyn = (uint32_t)(d->consts * vk_ubo_stride);
            vkf.CmdBindDescriptorSets(s->cmd, VK_PIPELINE_BIND_POINT_GRAPHICS,
                                      vk_pipe_layout, 0, 1, &s->ubo_set, 1, &dyn);
            vkf.CmdBindDescriptorSets(s->cmd, VK_PIPELINE_BIND_POINT_GRAPHICS,
                                      vk_pipe_layout, 1, 1, &vk_tex[d->tex0].set[0], 0, NULL);
            vkf.CmdDrawIndexed(s->cmd, d->count, d->instances, d->first, 0, 0);
        }
        vkf.CmdEndRenderPass(s->cmd);
    }
    if (hw_upscale_active && hw_view.valid)
    {
        rp.renderPass      = vk_mask_pass;
        rp.framebuffer     = s->mask_fb;
        rp.clearValueCount = 1;
        vkf.CmdBeginRenderPass(s->cmd, &rp, VK_SUBPASS_CONTENTS_INLINE);
        if (hw_cs)
        {
            vkf.CmdBindPipeline(s->cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, vk_cs_mask);
            vkf.CmdDraw(s->cmd, 3, 1, 0, 0);
        }
        else
            vk_mask_record(s, draws, num_draws, &view, &full);
        vkf.CmdEndRenderPass(s->cmd);
    }

    vkf.EndCommandBuffer(s->cmd);

    memset(&si, 0, sizeof(si));
    si.sType              = VK_STRUCTURE_TYPE_SUBMIT_INFO;
    si.commandBufferCount = 1;
    si.pCommandBuffers    = &s->cmd;
    vkf.ResetFences(vk_dev, 1, &s->fence);
    if (vk_if->lock_queue)
        vk_if->lock_queue(vk_if->handle);
    if (vkf.QueueSubmit(vk_if->queue, 1, &si, s->fence) == VK_SUCCESS)
        s->pending = true;
    if (vk_if->unlock_queue)
        vk_if->unlock_queue(vk_if->handle);
    vk_next_slot = (vk_next_slot + 1) % vk_num_slots;
    vk_retired_tick();

    if (hw_upscale_active && hw_view.valid && vk_up && vk_up->set_inputs)
    {
        struct retro_hw_upscaler_inputs *in = &s->up_in;
        memset(in, 0, sizeof(*in));
        in->flags = hw_view.reset ? RETRO_HW_UPSCALER_RESET : 0;
        in->motion_vectors.image  = VK_HANDLE64(s->mv_image);
        in->motion_vectors.view   = VK_HANDLE64(s->mv_view);
        in->motion_vectors.format = (unsigned)VK_FORMAT_R16G16_SFLOAT;
        in->motion_vectors.state  = (unsigned)VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
        in->motion_vectors.width  = (unsigned)vk_w;
        in->motion_vectors.height = (unsigned)vk_h;
        in->depth.image  = VK_HANDLE64(s->depth);
        in->depth.view   = VK_HANDLE64(s->depth_view);
        in->depth.format = (unsigned)vk_depth_format;
        in->depth.state  = (unsigned)VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
        in->depth.width  = (unsigned)vk_w;
        in->depth.height = (unsigned)vk_h;
        in->transparency_mask        = in->motion_vectors;
        in->transparency_mask.image  = VK_HANDLE64(s->mask);
        in->transparency_mask.view   = VK_HANDLE64(s->mask_view);
        in->transparency_mask.format = (unsigned)VK_FORMAT_R8_UNORM;
        in->jitter_x     = hw_view.jitter[0];
        in->jitter_y     = hw_view.jitter[1];
        in->mv_scale_x   = (float)vk_w;
        in->mv_scale_y   = (float)vk_h;
        if (hw_cs)
        {
            in->flags     |= RETRO_HW_UPSCALER_DEPTH_INVERTED;
            in->mv_scale_x = in->mv_scale_y = 1.0f;
        }
        vk_up->set_inputs(vk_up->handle, in);
    }

    vk_if->set_image(vk_if->handle, &s->retro, 0, NULL, VK_QUEUE_FAMILY_IGNORED);
    vk_cur = NULL;
}

static unsigned hwvk_generation(void)
{
    return vk_generation;
}

/* ------------------------------------------------------------------ */
/* Context                                                             */
/* ------------------------------------------------------------------ */

static VkShaderModule vk_module(const uint32_t *code, size_t size)
{
    VkShaderModuleCreateInfo ci;
    VkShaderModule m = VK_NULL_HANDLE;
    memset(&ci, 0, sizeof(ci));
    ci.sType    = VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO;
    ci.codeSize = size;
    ci.pCode    = code;
    vkf.CreateShaderModule(vk_dev, &ci, NULL, &m);
    return m;
}

static VkPipeline vk_pipeline(VkShaderModule vs, VkShaderModule fs,
                              const hw_pipe_desc_t *desc, VkRenderPass pass,
                              qboolean vertex_input, VkPipelineLayout layout)
{
    VkPipelineShaderStageCreateInfo stages[2];
    static const uint32_t bindings[HW_IN_ALL] = { 1, 3, 2, 5, 3 };
    static const uint32_t attribs[HW_IN_ALL]  = { 4, 5, 3, 7, 4 };
    VkVertexInputBindingDescription bind[5];
    VkVertexInputAttributeDescription attr[7];
    VkPipelineVertexInputStateCreateInfo vi;
    VkPipelineInputAssemblyStateCreateInfo ia;
    VkPipelineViewportStateCreateInfo vps;
    VkPipelineRasterizationStateCreateInfo rs;
    VkPipelineMultisampleStateCreateInfo ms;
    VkPipelineDepthStencilStateCreateInfo ds;
    VkPipelineColorBlendAttachmentState ba;
    VkPipelineColorBlendStateCreateInfo cb;
    VkPipelineDynamicStateCreateInfo dyn;
    VkDynamicState dyns[2];
    VkGraphicsPipelineCreateInfo ci;
    VkPipeline p = VK_NULL_HANDLE;
    unsigned i;

    memset(stages, 0, sizeof(stages));
    stages[0].sType  = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;
    stages[0].stage  = VK_SHADER_STAGE_VERTEX_BIT;
    stages[0].module = vs;
    stages[0].pName  = "main";
    stages[1].sType  = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;
    stages[1].stage  = VK_SHADER_STAGE_FRAGMENT_BIT;
    stages[1].module = fs;
    stages[1].pName  = "main";

    memset(bind, 0, sizeof(bind));
    memset(attr, 0, sizeof(attr));
    bind[0].stride = sizeof(hw_vertex_t);
    attr[0].location = 0; attr[0].format = VK_FORMAT_R32G32B32_SFLOAT; attr[0].offset = 0;
    attr[1].location = 1; attr[1].format = VK_FORMAT_R32G32_SFLOAT;    attr[1].offset = 12;
    attr[2].location = 2; attr[2].format = VK_FORMAT_R32G32_SFLOAT;    attr[2].offset = 20;
    attr[3].location = 3; attr[3].format = VK_FORMAT_R8G8B8A8_UNORM;   attr[3].offset = 28;
    if (desc->input == HW_IN_POSES || desc->input == HW_IN_POSES_WAS)
    {
        /* texture coordinates, then the two poses */
        bind[0].stride  = 2 * sizeof(float);
        bind[1].binding = 1;
        bind[1].stride  = sizeof(hw_pose_t);
        bind[2].binding = 2;
        bind[2].stride  = sizeof(hw_pose_t);
        for (i = 1; i < 5; i++)
        {
            attr[i].location = i;
            attr[i].binding  = (i + 1) / 2;
            attr[i].format   = VK_FORMAT_R8G8B8A8_UNORM;
            attr[i].offset   = (i & 1) ? offsetof(hw_pose_t, pos)
                                       : offsetof(hw_pose_t, normal);
        }
        attr[0].format = VK_FORMAT_R32G32_SFLOAT;
        for (i = 3; i < 5; i++)
        {
            /* and those of the last frame */
            bind[i].binding      = i;
            bind[i].stride       = sizeof(hw_pose_t);
            attr[i + 2].location = i + 2;
            attr[i + 2].binding  = i;
            attr[i + 2].format   = VK_FORMAT_R8G8B8A8_UNORM;
            attr[i + 2].offset   = offsetof(hw_pose_t, pos);
        }
    }
    else if (desc->input == HW_IN_PARTICLES || desc->input == HW_IN_PARTICLES_WAS)
    {
        bind[0].stride    = 2 * sizeof(float);
        bind[1].binding   = 1;
        bind[1].stride    = sizeof(hw_particle_t);
        bind[1].inputRate = VK_VERTEX_INPUT_RATE_INSTANCE;
        attr[0].format    = VK_FORMAT_R32G32_SFLOAT;
        attr[1].binding   = 1;
        attr[1].format    = VK_FORMAT_R32G32B32_SFLOAT;
        attr[1].offset    = offsetof(hw_particle_t, pos);
        attr[2].binding   = 1;
        attr[2].format    = VK_FORMAT_R8G8B8A8_UNORM;
        attr[2].offset    = offsetof(hw_particle_t, color);
        bind[2]           = bind[1];
        bind[2].binding   = 2;
        attr[3]           = attr[1];
        attr[3].location  = 3;
        attr[3].binding   = 2;
    }
    memset(&vi, 0, sizeof(vi));
    vi.sType = VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO;
    if (vertex_input)
    {
        vi.vertexBindingDescriptionCount   = bindings[desc->input];
        vi.pVertexBindingDescriptions      = bind;
        vi.vertexAttributeDescriptionCount = attribs[desc->input];
        vi.pVertexAttributeDescriptions    = attr;
    }
    memset(&ia, 0, sizeof(ia));
    ia.sType    = VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO;
    ia.topology = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST;
    memset(&vps, 0, sizeof(vps));
    vps.sType         = VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO;
    vps.viewportCount = 1;
    vps.scissorCount  = 1;
    memset(&rs, 0, sizeof(rs));
    rs.sType       = VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO;
    rs.polygonMode = VK_POLYGON_MODE_FILL;
    rs.cullMode    = desc->cull ? VK_CULL_MODE_BACK_BIT : VK_CULL_MODE_NONE;
    rs.frontFace   = VK_FRONT_FACE_CLOCKWISE;
    rs.lineWidth   = 1.0f;
    memset(&ms, 0, sizeof(ms));
    ms.sType                = VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO;
    ms.rasterizationSamples = VK_SAMPLE_COUNT_1_BIT;
    memset(&ds, 0, sizeof(ds));
    ds.sType            = VK_STRUCTURE_TYPE_PIPELINE_DEPTH_STENCIL_STATE_CREATE_INFO;
    ds.depthTestEnable  = desc->depth_test ? VK_TRUE : VK_FALSE;
    ds.depthWriteEnable = desc->depth_write ? VK_TRUE : VK_FALSE;
    ds.depthCompareOp   = VK_COMPARE_OP_LESS_OR_EQUAL;
    memset(&ba, 0, sizeof(ba));
    ba.colorWriteMask = VK_COLOR_COMPONENT_R_BIT | VK_COLOR_COMPONENT_G_BIT
                      | VK_COLOR_COMPONENT_B_BIT | VK_COLOR_COMPONENT_A_BIT;
    if (desc->blend)
    {
        ba.blendEnable         = VK_TRUE;
        ba.srcColorBlendFactor = desc->blend == HW_BLEND_LAID ? VK_BLEND_FACTOR_ONE
                                                              : VK_BLEND_FACTOR_SRC_ALPHA;
        ba.dstColorBlendFactor = desc->blend == 2 ? VK_BLEND_FACTOR_ONE
                               : VK_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA;
        ba.colorBlendOp        = VK_BLEND_OP_ADD;
        ba.srcAlphaBlendFactor = desc->blend == HW_BLEND_LAYER ? VK_BLEND_FACTOR_ONE
                                                               : VK_BLEND_FACTOR_ZERO;
        ba.dstAlphaBlendFactor = desc->blend == HW_BLEND_LAYER
                               ? VK_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA : VK_BLEND_FACTOR_ONE;
        ba.alphaBlendOp        = VK_BLEND_OP_ADD;
    }
    memset(&cb, 0, sizeof(cb));
    cb.sType           = VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO;
    cb.attachmentCount = 1;
    cb.pAttachments    = &ba;
    dyns[0] = VK_DYNAMIC_STATE_VIEWPORT;
    dyns[1] = VK_DYNAMIC_STATE_SCISSOR;
    memset(&dyn, 0, sizeof(dyn));
    dyn.sType             = VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO;
    dyn.dynamicStateCount = 2;
    dyn.pDynamicStates    = dyns;

    memset(&ci, 0, sizeof(ci));
    ci.sType               = VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO;
    ci.stageCount          = 2;
    ci.pStages             = stages;
    ci.pVertexInputState   = &vi;
    ci.pInputAssemblyState = &ia;
    ci.pViewportState      = &vps;
    ci.pRasterizationState = &rs;
    ci.pMultisampleState   = &ms;
    ci.pDepthStencilState  = &ds;
    ci.pColorBlendState    = &cb;
    ci.pDynamicState       = &dyn;
    ci.layout              = layout;
    ci.renderPass          = pass;
    vkf.CreateGraphicsPipelines(vk_dev, VK_NULL_HANDLE, 1, &ci, NULL, &p);
    return p;
}

static qboolean vk_render_passes(void)
{
    VkAttachmentDescription att[2];
    VkAttachmentReference   color_ref, depth_ref;
    VkSubpassDescription    sub;
    VkSubpassDependency    dep;
    VkRenderPassCreateInfo  ci;

    memset(att, 0, sizeof(att));
    att[0].format         = VK_FORMAT_R8G8B8A8_UNORM;
    att[0].samples        = VK_SAMPLE_COUNT_1_BIT;
    att[0].loadOp         = VK_ATTACHMENT_LOAD_OP_CLEAR;
    att[0].storeOp        = VK_ATTACHMENT_STORE_OP_STORE;
    att[0].stencilLoadOp  = VK_ATTACHMENT_LOAD_OP_DONT_CARE;
    att[0].stencilStoreOp = VK_ATTACHMENT_STORE_OP_DONT_CARE;
    att[0].initialLayout  = VK_IMAGE_LAYOUT_UNDEFINED;
    att[0].finalLayout    = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
    att[1]                = att[0];
    att[1].format         = vk_depth_format;
    att[1].finalLayout    = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
    color_ref.attachment  = 0;
    color_ref.layout      = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
    depth_ref.attachment  = 1;
    depth_ref.layout      = VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL;
    memset(&sub, 0, sizeof(sub));
    sub.pipelineBindPoint       = VK_PIPELINE_BIND_POINT_GRAPHICS;
    sub.colorAttachmentCount    = 1;
    sub.pColorAttachments       = &color_ref;
    sub.pDepthStencilAttachment = &depth_ref;
    memset(&ci, 0, sizeof(ci));
    ci.sType           = VK_STRUCTURE_TYPE_RENDER_PASS_CREATE_INFO;
    ci.attachmentCount = 2;
    ci.pAttachments    = att;
    ci.subpassCount    = 1;
    ci.pSubpasses      = &sub;
    /* What follows the pass samples its colour and its depth (the motion
     * vector pass here, the frontend and its upscaler after): the change
     * of layout at the pass's end is made to come before those reads. */
    memset(&dep, 0, sizeof(dep));
    dep.srcSubpass    = 0;
    dep.dstSubpass    = VK_SUBPASS_EXTERNAL;
    dep.srcStageMask  = VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT
                      | VK_PIPELINE_STAGE_LATE_FRAGMENT_TESTS_BIT;
    dep.dstStageMask  = VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT;
    dep.srcAccessMask = VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT
                      | VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT;
    dep.dstAccessMask = VK_ACCESS_SHADER_READ_BIT;
    ci.dependencyCount = 1;
    ci.pDependencies   = &dep;
    if (vkf.CreateRenderPass(vk_dev, &ci, NULL, &vk_pass) != VK_SUCCESS)
        return false;
    att[0].loadOp        = att[1].loadOp = VK_ATTACHMENT_LOAD_OP_LOAD;
    att[0].initialLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
    att[1].initialLayout = VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL;
    if (vkf.CreateRenderPass(vk_dev, &ci, NULL, &vk_pass_on) != VK_SUCCESS)
        return false;
    att[0].loadOp        = VK_ATTACHMENT_LOAD_OP_CLEAR;
    att[0].initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;

    att[0].format               = VK_FORMAT_R16G16_SFLOAT;
    sub.pDepthStencilAttachment = NULL;
    ci.attachmentCount          = 1;
    if (vkf.CreateRenderPass(vk_dev, &ci, NULL, &vk_mv_pass) != VK_SUCCESS)
        return false;
    att[0].format               = VK_FORMAT_R8_UNORM;
    if (vkf.CreateRenderPass(vk_dev, &ci, NULL, &vk_mask_pass) != VK_SUCCESS)
        return false;
    att[0].format               = VK_FORMAT_R8G8B8A8_UNORM;
    return vkf.CreateRenderPass(vk_dev, &ci, NULL, &vk_layer_pass) == VK_SUCCESS;
}

/* The buffers and pipelines of the compute renderer, once there are slots */
static qboolean vk_cs_create(void)
{
    static const hw_pipe_desc_t final_desc = { 0, 0, 0, 0, 0, 0 };
    static const hw_pipe_desc_t depth_desc = { 0, 1, 1, 0, 0, 0 };
    VkDescriptorSetLayoutBinding    b[3];
    VkDescriptorSetLayoutCreateInfo lci;
    VkPipelineLayoutCreateInfo      plci;
    VkPushConstantRange             range;
    VkDescriptorPoolSize            size;
    VkDescriptorPoolCreateInfo      dpci;
    VkComputePipelineCreateInfo     ci;
    unsigned i, k;

    if (   !vk_buffer_create(&vk_cs_frame, hw_cs->frame_size,
                             VK_BUFFER_USAGE_STORAGE_BUFFER_BIT, false)
        || !vk_buffer_create(&vk_cs_texels, hw_cs->texels_size,
                             VK_BUFFER_USAGE_STORAGE_BUFFER_BIT
                             | VK_BUFFER_USAGE_TRANSFER_DST_BIT, false))
        return false;
    memset(b, 0, sizeof(b));
    for (i = 0; i < 3; i++)
    {
        b[i].binding         = i;
        b[i].descriptorType  = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
        b[i].descriptorCount = 1;
        b[i].stageFlags      = VK_CS_STAGES;
    }
    memset(&lci, 0, sizeof(lci));
    lci.sType        = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO;
    lci.bindingCount = 3;
    lci.pBindings    = b;
    if (vkf.CreateDescriptorSetLayout(vk_dev, &lci, NULL, &vk_cs_set_layout) != VK_SUCCESS)
        return false;
    range.stageFlags = VK_CS_STAGES;
    range.offset     = 0;
    range.size       = sizeof(hw_cs->final_push);
    memset(&plci, 0, sizeof(plci));
    plci.sType                  = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO;
    plci.setLayoutCount         = 1;
    plci.pSetLayouts            = &vk_cs_set_layout;
    plci.pushConstantRangeCount = 1;
    plci.pPushConstantRanges    = &range;
    if (vkf.CreatePipelineLayout(vk_dev, &plci, NULL, &vk_cs_layout) != VK_SUCCESS)
        return false;

    size.type            = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
    size.descriptorCount = 3 * VK_FRAME_SLOTS;
    memset(&dpci, 0, sizeof(dpci));
    dpci.sType         = VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO;
    dpci.maxSets       = VK_FRAME_SLOTS;
    dpci.poolSizeCount = 1;
    dpci.pPoolSizes    = &size;
    if (vkf.CreateDescriptorPool(vk_dev, &dpci, NULL, &vk_cs_pool) != VK_SUCCESS)
        return false;
    for (i = 0; i < vk_num_slots; i++)
    {
        VkDescriptorSetAllocateInfo ai;
        VkDescriptorBufferInfo bi[3];
        VkWriteDescriptorSet w;

        memset(&ai, 0, sizeof(ai));
        ai.sType              = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO;
        ai.descriptorPool     = vk_cs_pool;
        ai.descriptorSetCount = 1;
        ai.pSetLayouts        = &vk_cs_set_layout;
        if (vkf.AllocateDescriptorSets(vk_dev, &ai, &vk_cs_set[i]) != VK_SUCCESS)
            return false;
        bi[0].buffer = vk_cs_frame.buf;
        bi[1].buffer = vk_slots[i].staging.buf;
        bi[2].buffer = vk_cs_texels.buf;
        for (k = 0; k < 3; k++)
        {
            bi[k].offset = 0;
            bi[k].range  = VK_WHOLE_SIZE;
        }
        memset(&w, 0, sizeof(w));
        w.sType           = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
        w.dstSet          = vk_cs_set[i];
        w.descriptorCount = 3;
        w.descriptorType  = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
        w.pBufferInfo     = bi;
        vkf.UpdateDescriptorSets(vk_dev, 1, &w, 0, NULL);
    }

    vk_cs_mod[HW_CS_SPANS]  = vk_module(spv_cs_spans_cs, spv_cs_spans_cs_size);
    vk_cs_mod[HW_CS_PIXELS] = vk_module(spv_cs_pixels_cs, spv_cs_pixels_cs_size);
    vk_cs_mod[HW_CS_WARP]   = vk_module(spv_cs_warp_cs, spv_cs_warp_cs_size);
    vk_cs_mod[HW_CS_MODELS] = vk_module(spv_cs_models_cs, spv_cs_models_cs_size);
    for (i = 0; i < HW_CS_COUNT; i++)
    {
        memset(&ci, 0, sizeof(ci));
        ci.sType        = VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO;
        ci.stage.sType  = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;
        ci.stage.stage  = VK_SHADER_STAGE_COMPUTE_BIT;
        ci.stage.module = vk_cs_mod[i];
        ci.stage.pName  = "main";
        ci.layout       = vk_cs_layout;
        if (vkf.CreateComputePipelines(vk_dev, VK_NULL_HANDLE, 1, &ci, NULL,
                                       &vk_cs_pipe[i]) != VK_SUCCESS)
            return false;
    }
    vk_cs_vs    = vk_module(spv_cs_final_vs, spv_cs_final_vs_size);
    vk_cs_fs[0] = vk_module(spv_cs_final_fs, spv_cs_final_fs_size);
    vk_cs_fs[1] = vk_module(spv_cs_depth_fs, spv_cs_depth_fs_size);
    vk_cs_fs[2] = vk_module(spv_cs_motion_fs, spv_cs_motion_fs_size);
    vk_cs_fs[3] = vk_module(spv_cs_mask_fs, spv_cs_mask_fs_size);
    vk_cs_final  = vk_pipeline(vk_cs_vs, vk_cs_fs[0], &final_desc, vk_pass, false, vk_cs_layout);
    vk_cs_depth  = vk_pipeline(vk_cs_vs, vk_cs_fs[1], &depth_desc, vk_pass, false, vk_cs_layout);
    vk_cs_motion = vk_pipeline(vk_cs_vs, vk_cs_fs[2], &final_desc, vk_mv_pass, false,
                               vk_cs_layout);
    vk_cs_mask   = vk_pipeline(vk_cs_vs, vk_cs_fs[3], &final_desc, vk_mask_pass, false,
                               vk_cs_layout);
    return vk_cs_final && vk_cs_depth && vk_cs_motion && vk_cs_mask;
}

static void vk_cs_destroy(void)
{
    unsigned i;

    for (i = 0; i < HW_CS_COUNT; i++)
    {
        if (vk_cs_pipe[i])
            vkf.DestroyPipeline(vk_dev, vk_cs_pipe[i], NULL);
        if (vk_cs_mod[i])
            vkf.DestroyShaderModule(vk_dev, vk_cs_mod[i], NULL);
        vk_cs_pipe[i] = VK_NULL_HANDLE;
        vk_cs_mod[i]  = VK_NULL_HANDLE;
    }
    if (vk_cs_final)      vkf.DestroyPipeline(vk_dev, vk_cs_final, NULL);
    if (vk_cs_depth)      vkf.DestroyPipeline(vk_dev, vk_cs_depth, NULL);
    if (vk_cs_motion)     vkf.DestroyPipeline(vk_dev, vk_cs_motion, NULL);
    if (vk_cs_mask)       vkf.DestroyPipeline(vk_dev, vk_cs_mask, NULL);
    if (vk_cs_vs)         vkf.DestroyShaderModule(vk_dev, vk_cs_vs, NULL);
    for (i = 0; i < 4; i++)
    {
        if (vk_cs_fs[i])
            vkf.DestroyShaderModule(vk_dev, vk_cs_fs[i], NULL);
        vk_cs_fs[i] = VK_NULL_HANDLE;
    }
    if (vk_cs_pool)       vkf.DestroyDescriptorPool(vk_dev, vk_cs_pool, NULL);
    if (vk_cs_layout)     vkf.DestroyPipelineLayout(vk_dev, vk_cs_layout, NULL);
    if (vk_cs_set_layout) vkf.DestroyDescriptorSetLayout(vk_dev, vk_cs_set_layout, NULL);
    vk_cs_final      = vk_cs_depth = vk_cs_motion = vk_cs_mask = VK_NULL_HANDLE;
    vk_cs_vs         = VK_NULL_HANDLE;
    vk_cs_pool       = VK_NULL_HANDLE;
    vk_cs_layout     = VK_NULL_HANDLE;
    vk_cs_set_layout = VK_NULL_HANDLE;
    vk_buffer_destroy(&vk_cs_frame);
    vk_buffer_destroy(&vk_cs_texels);
}

static qboolean vk_resources_create(void)
{
    VkCommandPoolCreateInfo         pci;
    VkDescriptorSetLayoutBinding    b;
    VkDescriptorSetLayoutCreateInfo lci;
    VkPipelineLayoutCreateInfo      plci;
    VkDescriptorSetLayout           layouts[3];
    VkDescriptorPoolSize            sizes[2];
    VkDescriptorPoolCreateInfo      dpci;
    VkSamplerCreateInfo             sci;
    VkCommandBufferAllocateInfo     cai;
    VkPhysicalDeviceProperties      props;
    VkFormatProperties              fp;
    unsigned i, mask;
    static const hw_pipe_desc_t mv_desc = { 0, 0, 0, 0, 0, 0 };
    static const hw_pipe_desc_t motion_desc[HW_IN_COUNT] = {
        { 0, 0, 0, 1, 0, HW_IN_VERTEX },
        { 0, 0, 0, 1, 0, HW_IN_POSES_WAS },
        { 0, 0, 0, 1, 0, HW_IN_PARTICLES_WAS }
    };

    vkf.GetPhysicalDeviceMemoryProperties(vk_gpu, &vk_memprops);
    vkf.GetPhysicalDeviceProperties(vk_gpu, &props);
    vk_ubo_stride = sizeof(hw_consts_t);
    if (props.limits.minUniformBufferOffsetAlignment > 1)
    {
        VkDeviceSize a = props.limits.minUniformBufferOffsetAlignment;
        vk_ubo_stride = (vk_ubo_stride + a - 1) / a * a;
    }
    vk_depth_format = VK_FORMAT_D32_SFLOAT;
    vkf.GetPhysicalDeviceFormatProperties(vk_gpu, vk_depth_format, &fp);
    if ((fp.optimalTilingFeatures
         & (VK_FORMAT_FEATURE_DEPTH_STENCIL_ATTACHMENT_BIT | VK_FORMAT_FEATURE_SAMPLED_IMAGE_BIT))
        != (VK_FORMAT_FEATURE_DEPTH_STENCIL_ATTACHMENT_BIT | VK_FORMAT_FEATURE_SAMPLED_IMAGE_BIT))
        vk_depth_format = VK_FORMAT_D16_UNORM;

    memset(&pci, 0, sizeof(pci));
    pci.sType            = VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO;
    pci.flags            = VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT;
    pci.queueFamilyIndex = vk_if->queue_index;
    if (vkf.CreateCommandPool(vk_dev, &pci, NULL, &vk_pool) != VK_SUCCESS)
        return false;

    memset(&b, 0, sizeof(b));
    b.binding         = 0;
    b.descriptorType  = VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER_DYNAMIC;
    b.descriptorCount = 1;
    b.stageFlags      = VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT;
    memset(&lci, 0, sizeof(lci));
    lci.sType        = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO;
    lci.bindingCount = 1;
    lci.pBindings    = &b;
    if (vkf.CreateDescriptorSetLayout(vk_dev, &lci, NULL, &vk_layout_ubo) != VK_SUCCESS)
        return false;
    b.descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
    b.stageFlags     = VK_SHADER_STAGE_FRAGMENT_BIT;
    for (i = 0; i < 2; i++)
    {
        b.binding = i + 1;
        if (vkf.CreateDescriptorSetLayout(vk_dev, &lci, NULL, &vk_layout_tex[i]) != VK_SUCCESS)
            return false;
    }
    layouts[0] = vk_layout_ubo;
    layouts[1] = vk_layout_tex[0];
    layouts[2] = vk_layout_tex[1];
    memset(&plci, 0, sizeof(plci));
    plci.sType          = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO;
    plci.setLayoutCount = 3;
    plci.pSetLayouts    = layouts;
    if (vkf.CreatePipelineLayout(vk_dev, &plci, NULL, &vk_pipe_layout) != VK_SUCCESS)
        return false;

    sizes[0].type            = VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER_DYNAMIC;
    sizes[0].descriptorCount = VK_MAX_SLOTS;
    sizes[1].type            = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
    sizes[1].descriptorCount = HW_MAX_TEXTURES * VK_TEX_SETS + VK_MAX_SLOTS * 2;
    memset(&dpci, 0, sizeof(dpci));
    dpci.sType         = VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO;
    dpci.flags         = VK_DESCRIPTOR_POOL_CREATE_FREE_DESCRIPTOR_SET_BIT;
    dpci.maxSets       = HW_MAX_TEXTURES * VK_TEX_SETS + VK_MAX_SLOTS * 3;
    dpci.poolSizeCount = 2;
    dpci.pPoolSizes    = sizes;
    if (vkf.CreateDescriptorPool(vk_dev, &dpci, NULL, &vk_desc_pool) != VK_SUCCESS)
        return false;

    memset(&sci, 0, sizeof(sci));
    sci.sType        = VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO;
    sci.magFilter    = VK_FILTER_NEAREST;
    sci.minFilter    = VK_FILTER_NEAREST;
    sci.mipmapMode   = VK_SAMPLER_MIPMAP_MODE_NEAREST;
    sci.addressModeU = sci.addressModeV = sci.addressModeW = VK_SAMPLER_ADDRESS_MODE_REPEAT;
    sci.maxLod       = 16.0f;
    if (vkf.CreateSampler(vk_dev, &sci, NULL, &vk_sampler[0]) != VK_SUCCESS)
        return false;
    for (i = 0; i < HW_FILTER_COUNT * HW_SHARP; i++)
    {
        sci.mipLodBias = HW_SHARP_BIAS(i / HW_FILTER_COUNT);
        sci.magFilter = sci.minFilter = (i & HW_FILTER_LINEAR) ? VK_FILTER_LINEAR
                                                               : VK_FILTER_NEAREST;
        sci.maxLod    = (i & HW_FILTER_NO_MIPS) ? 0.0f : 16.0f;
        if (vkf.CreateSampler(vk_dev, &sci, NULL, &vk_sampler[HW_SAMPLER_LEVEL(i)]) != VK_SUCCESS)
            return false;
    }
    sci.mipLodBias   = 0.0f;
    sci.maxLod       = 16.0f;
    sci.magFilter    = VK_FILTER_LINEAR;
    sci.minFilter    = VK_FILTER_LINEAR;
    sci.addressModeU = sci.addressModeV = sci.addressModeW = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
    if (vkf.CreateSampler(vk_dev, &sci, NULL, &vk_sampler[1]) != VK_SUCCESS)
        return false;

    if (!vk_render_passes())
        return false;

    vk_vs[0]            = vk_module(spv_hw_vs, spv_hw_vs_size);
    vk_vs[1]            = vk_module(spv_hw_model_vs, spv_hw_model_vs_size);
    vk_vs[2]            = vk_module(spv_hw_particle_vs, spv_hw_particle_vs_size);
    vk_fs[HW_FS_LIT]    = vk_module(spv_hw_lit_fs, spv_hw_lit_fs_size);
    vk_fs[HW_FS_TURB]   = vk_module(spv_hw_turb_fs, spv_hw_turb_fs_size);
    vk_fs[HW_FS_SKY]    = vk_module(spv_hw_sky_fs, spv_hw_sky_fs_size);
    vk_fs[HW_FS_FLAT]   = vk_module(spv_hw_flat_fs, spv_hw_flat_fs_size);
    vk_fs[HW_FS_WORLD]  = vk_module(spv_hw_world_fs, spv_hw_world_fs_size);
    vk_fs[HW_FS_LIGHT]  = vk_module(spv_hw_light_fs, spv_hw_light_fs_size);
    vk_fs[HW_FS_PHONG]  = vk_module(spv_hw_phong_fs, spv_hw_phong_fs_size);
    vk_mv_vs            = vk_module(spv_hw_mv_vs, spv_hw_mv_vs_size);
    vk_mv_fs            = vk_module(spv_hw_mv_fs, spv_hw_mv_fs_size);
    for (i = 0; i < HW_PIPE_COUNT; i++)
    {
        vk_pipes[i] = vk_pipeline(vk_vs[hw_pipe_desc[i].input], vk_fs[hw_pipe_desc[i].fs],
                                  &hw_pipe_desc[i], vk_pass, true, vk_pipe_layout);
        if (!vk_pipes[i])
            return false;
    }
    vk_mv_pipe = vk_pipeline(vk_mv_vs, vk_mv_fs, &mv_desc, vk_mv_pass, false,
                             vk_pipe_layout);
    if (!vk_mv_pipe)
        return false;
    vk_motion_vs[0] = vk_module(spv_hw_motion_vs, spv_hw_motion_vs_size);
    vk_motion_vs[1] = vk_module(spv_hw_motion_model_vs, spv_hw_motion_model_vs_size);
    vk_motion_vs[2] = vk_module(spv_hw_motion_particle_vs, spv_hw_motion_particle_vs_size);
    vk_motion_fs    = vk_module(spv_hw_motion_fs, spv_hw_motion_fs_size);
    vk_mask_fs[0]   = vk_module(spv_hw_mask_fs, spv_hw_mask_fs_size);
    vk_mask_fs[1]   = vk_module(spv_hw_mask_turb_fs, spv_hw_mask_turb_fs_size);
    vk_still_fs     = vk_module(spv_hw_still_fs, spv_hw_still_fs_size);
    vk_still_pipe   = vk_pipeline(vk_vs[HW_IN_VERTEX], vk_still_fs, &mv_desc, vk_mv_pass,
                                  true, vk_pipe_layout);
    vk_cut_fs       = vk_module(spv_hw_motion_cut_fs, spv_hw_motion_cut_fs_size);
    vk_cut_pipe     = vk_pipeline(vk_motion_vs[HW_IN_VERTEX], vk_cut_fs,
                                  &motion_desc[HW_IN_VERTEX], vk_mv_pass, true, vk_pipe_layout);
    if (!vk_still_pipe || !vk_cut_pipe)
        return false;
    vk_layer_fs = vk_module(spv_hw_layer_fs, spv_hw_layer_fs_size);
    for (i = 0; i < 2; i++)
    {
        hw_pipe_desc_t desc = hw_pipe_desc[i ? HW_PIPE_2D_ADD : HW_PIPE_2D];

        if (!i)
            desc.blend = HW_BLEND_LAYER;
        vk_layer_pipe[i] = vk_pipeline(vk_vs[desc.input], vk_fs[desc.fs], &desc, vk_layer_pass,
                                       true, vk_pipe_layout);
    }
    {
        hw_pipe_desc_t desc = mv_desc;

        desc.blend   = HW_BLEND_LAID;
        vk_laid_pipe = vk_pipeline(vk_mv_vs, vk_layer_fs, &desc, vk_pass, false, vk_pipe_layout);
    }
    if (!vk_layer_pipe[0] || !vk_layer_pipe[1] || !vk_laid_pipe)
        return false;
    for (i = 0; i < 4; i++)
    {
        hw_pipe_desc_t desc = i == 3 ? mv_desc : motion_desc[HW_IN_VERTEX];

        desc.cull       = i == 1 || i == 2;
        vk_mask_pipe[i] = vk_pipeline(vk_vs[HW_IN_VERTEX], i == 3 ? vk_still_fs : vk_mask_fs[i == 2],
                                      &desc, vk_mask_pass, true, vk_pipe_layout);
        if (!vk_mask_pipe[i])
            return false;
    }
    for (i = 0; i < HW_IN_COUNT; i++)
    {
        vk_motion_pipe[i] = vk_pipeline(vk_motion_vs[i], vk_motion_fs,
                                        &motion_desc[i], vk_mv_pass, true,
                                        vk_pipe_layout);
        if (!vk_motion_pipe[i])
            return false;
    }
    hw_gpu_poses = hw_gpu_lights = hw_gpu_particles = true;
    hw_can_grab  = 1;

    /* A fixed ring: the frame being drawn, and the three before it that
     * the frontend may still be showing or holding for its video thread. */
    (void)mask;
    vk_num_slots = VK_FRAME_SLOTS;
    vk_next_slot = 0;
    vk_slots  = (vk_slot_t *)calloc(vk_num_slots, sizeof(*vk_slots));
    if (!vk_slots)
        return false;

    memset(&cai, 0, sizeof(cai));
    cai.sType              = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO;
    cai.commandPool        = vk_pool;
    cai.level              = VK_COMMAND_BUFFER_LEVEL_PRIMARY;
    cai.commandBufferCount = 1;
    for (i = 0; i < vk_num_slots; i++)
    {
        vk_slot_t *s = &vk_slots[i];
        VkDescriptorSetAllocateInfo ai;
        VkDescriptorBufferInfo bi;
        VkWriteDescriptorSet w;

        if (vkf.AllocateCommandBuffers(vk_dev, &cai, &s->cmd) != VK_SUCCESS)
            return false;
        {
            VkFenceCreateInfo fci;
            memset(&fci, 0, sizeof(fci));
            fci.sType = VK_STRUCTURE_TYPE_FENCE_CREATE_INFO;
            if (vkf.CreateFence(vk_dev, &fci, NULL, &s->fence) != VK_SUCCESS)
                return false;
        }
        if (   !vk_buffer_create(&s->verts, sizeof(hw_vertex_t) * HW_MAX_VERTS,
                                 VK_BUFFER_USAGE_VERTEX_BUFFER_BIT, true)
            || !vk_buffer_create(&s->indices, sizeof(unsigned) * HW_MAX_INDICES,
                                 VK_BUFFER_USAGE_INDEX_BUFFER_BIT, true)
            || !vk_buffer_create(&s->ubo, vk_ubo_stride * (HW_MAX_CONSTS + 1),
                                 VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT, true)
            || !vk_buffer_create(&s->staging, VK_STAGING_SIZE,
                                 VK_BUFFER_USAGE_TRANSFER_SRC_BIT
                                 | (hw_cs ? VK_BUFFER_USAGE_STORAGE_BUFFER_BIT : 0), true))
            return false;
        memset(&ai, 0, sizeof(ai));
        ai.sType              = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO;
        ai.descriptorPool     = vk_desc_pool;
        ai.descriptorSetCount = 1;
        ai.pSetLayouts        = &vk_layout_ubo;
        if (vkf.AllocateDescriptorSets(vk_dev, &ai, &s->ubo_set) != VK_SUCCESS)
            return false;
        ai.pSetLayouts = &vk_layout_tex[0];
        if (vkf.AllocateDescriptorSets(vk_dev, &ai, &s->depth_set) != VK_SUCCESS
            || vkf.AllocateDescriptorSets(vk_dev, &ai, &s->layer_set) != VK_SUCCESS)
            return false;
        bi.buffer = s->ubo.buf;
        bi.offset = 0;
        bi.range  = sizeof(hw_consts_t);
        memset(&w, 0, sizeof(w));
        w.sType           = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
        w.dstSet          = s->ubo_set;
        w.descriptorCount = 1;
        w.descriptorType  = VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER_DYNAMIC;
        w.pBufferInfo     = &bi;
        vkf.UpdateDescriptorSets(vk_dev, 1, &w, 0, NULL);
    }
    return !hw_cs || vk_cs_create();
}

static void vk_resources_destroy(void)
{
    unsigned i;
    if (!vk_dev)
        return;
    vk_wait_idle_locked();
    vk_cur = NULL;
    vk_cs_destroy();
    for (i = 0; i < (unsigned)vk_num_late_tex; i++)
        vk_tex_free(&vk_late_tex[i]);
    for (i = 0; i < (unsigned)vk_num_late_buf; i++)
        vk_buffer_destroy(&vk_late_buf[i]);
    vk_num_late_tex = vk_num_late_buf = 0;
    for (i = 0; i < HW_MAX_TEXTURES; i++)
        if (vk_tex[i].used)
            vk_tex_free(&vk_tex[i]);
    for (i = 0; i < VK_MAX_VBS; i++)
        vk_buffer_destroy(&vk_vbs[i]);
    vk_targets_destroy();
    for (i = 0; i < vk_num_slots; i++)
    {
        vk_slot_t *s = &vk_slots[i];
        vk_slot_collect(s);
        if (s->fence)
            vkf.DestroyFence(vk_dev, s->fence, NULL);
        vk_buffer_destroy(&s->verts);
        vk_buffer_destroy(&s->indices);
        vk_buffer_destroy(&s->ubo);
        vk_buffer_destroy(&s->staging);
    }
    free(vk_slots);
    vk_slots     = NULL;
    vk_num_slots = 0;
    for (i = 0; i < HW_PIPE_COUNT; i++)
        if (vk_pipes[i])
            vkf.DestroyPipeline(vk_dev, vk_pipes[i], NULL);
    if (vk_mv_pipe)
        vkf.DestroyPipeline(vk_dev, vk_mv_pipe, NULL);
    for (i = 0; i < HW_IN_COUNT; i++)
    {
        if (vk_vs[i])
            vkf.DestroyShaderModule(vk_dev, vk_vs[i], NULL);
        if (vk_motion_pipe[i])
            vkf.DestroyPipeline(vk_dev, vk_motion_pipe[i], NULL);
        if (vk_motion_vs[i])
            vkf.DestroyShaderModule(vk_dev, vk_motion_vs[i], NULL);
    }
    for (i = 0; i < HW_FS_COUNT; i++)
        if (vk_fs[i])
            vkf.DestroyShaderModule(vk_dev, vk_fs[i], NULL);
    if (vk_still_pipe)
        vkf.DestroyPipeline(vk_dev, vk_still_pipe, NULL);
    if (vk_motion_fs) vkf.DestroyShaderModule(vk_dev, vk_motion_fs, NULL);
    for (i = 0; i < 4; i++)
        if (vk_mask_pipe[i])
            vkf.DestroyPipeline(vk_dev, vk_mask_pipe[i], NULL);
    for (i = 0; i < 2; i++)
        if (vk_layer_pipe[i])
            vkf.DestroyPipeline(vk_dev, vk_layer_pipe[i], NULL);
    if (vk_laid_pipe)
        vkf.DestroyPipeline(vk_dev, vk_laid_pipe, NULL);
    if (vk_layer_fs)
        vkf.DestroyShaderModule(vk_dev, vk_layer_fs, NULL);
    for (i = 0; i < 2; i++)
        if (vk_mask_fs[i])
            vkf.DestroyShaderModule(vk_dev, vk_mask_fs[i], NULL);
    if (vk_cut_pipe)
        vkf.DestroyPipeline(vk_dev, vk_cut_pipe, NULL);
    if (vk_cut_fs) vkf.DestroyShaderModule(vk_dev, vk_cut_fs, NULL);
    if (vk_still_fs) vkf.DestroyShaderModule(vk_dev, vk_still_fs, NULL);
    if (vk_mv_vs) vkf.DestroyShaderModule(vk_dev, vk_mv_vs, NULL);
    if (vk_mv_fs) vkf.DestroyShaderModule(vk_dev, vk_mv_fs, NULL);
    if (vk_pass) vkf.DestroyRenderPass(vk_dev, vk_pass, NULL);
    if (vk_pass_on) vkf.DestroyRenderPass(vk_dev, vk_pass_on, NULL);
    if (vk_mv_pass) vkf.DestroyRenderPass(vk_dev, vk_mv_pass, NULL);
    if (vk_mask_pass) vkf.DestroyRenderPass(vk_dev, vk_mask_pass, NULL);
    if (vk_layer_pass) vkf.DestroyRenderPass(vk_dev, vk_layer_pass, NULL);
    for (i = 0; i < HW_SAMPLER_LEVEL(HW_FILTER_COUNT * HW_SHARP); i++)
        if (vk_sampler[i])
            vkf.DestroySampler(vk_dev, vk_sampler[i], NULL);
    if (vk_desc_pool) vkf.DestroyDescriptorPool(vk_dev, vk_desc_pool, NULL);
    if (vk_pipe_layout) vkf.DestroyPipelineLayout(vk_dev, vk_pipe_layout, NULL);
    if (vk_layout_ubo) vkf.DestroyDescriptorSetLayout(vk_dev, vk_layout_ubo, NULL);
    for (i = 0; i < 2; i++)
        if (vk_layout_tex[i])
            vkf.DestroyDescriptorSetLayout(vk_dev, vk_layout_tex[i], NULL);
    if (vk_pool) vkf.DestroyCommandPool(vk_dev, vk_pool, NULL);
    memset(vk_pipes, 0, sizeof(vk_pipes));
    memset(vk_vs, 0, sizeof(vk_vs));
    memset(vk_fs, 0, sizeof(vk_fs));
    memset(vk_tex, 0, sizeof(vk_tex));
    vk_mv_pipe = VK_NULL_HANDLE;
    vk_mv_vs = vk_mv_fs = VK_NULL_HANDLE;
    memset(vk_motion_pipe, 0, sizeof(vk_motion_pipe));
    memset(vk_motion_vs, 0, sizeof(vk_motion_vs));
    vk_motion_fs  = vk_still_fs = vk_cut_fs = VK_NULL_HANDLE;
    vk_still_pipe = vk_cut_pipe = VK_NULL_HANDLE;
    memset(vk_mask_pipe, 0, sizeof(vk_mask_pipe));
    memset(vk_mask_fs, 0, sizeof(vk_mask_fs));
    vk_pass = vk_pass_on = vk_mv_pass = vk_mask_pass = vk_layer_pass = VK_NULL_HANDLE;
    memset(vk_layer_pipe, 0, sizeof(vk_layer_pipe));
    vk_laid_pipe = VK_NULL_HANDLE;
    vk_layer_fs  = VK_NULL_HANDLE;
    memset(vk_sampler, 0, sizeof(vk_sampler));
    vk_desc_pool = VK_NULL_HANDLE;
    vk_pipe_layout = VK_NULL_HANDLE;
    vk_layout_ubo = vk_layout_tex[0] = vk_layout_tex[1] = VK_NULL_HANDLE;
    vk_pool = VK_NULL_HANDLE;
}

static void hwvk_context_destroy(void)
{
    hw_render_context_lost();
    vk_generation = 0;
    vk_resources_destroy();
    vk_if  = NULL;
    vk_up  = NULL;
    vk_dev = VK_NULL_HANDLE;
    memset(&vkf, 0, sizeof(vkf));
}

static void hwvk_context_reset(void)
{
    const struct retro_hw_render_interface *base = NULL;
    const struct retro_hw_render_interface_vulkan *vki;
    qboolean ok = true;

    if (vk_dev)
        hwvk_context_destroy();
    if (   !environ_cb(RETRO_ENVIRONMENT_GET_HW_RENDER_INTERFACE, (void *)&base)
        || !base || base->interface_type != RETRO_HW_RENDER_INTERFACE_VULKAN)
    {
        if (log_cb)
            log_cb(RETRO_LOG_ERROR, "hw-vulkan: no Vulkan render interface\n");
        return;
    }
    vki    = (const struct retro_hw_render_interface_vulkan *)base;
    vk_if  = vki;
    vk_dev = vki->device;
    vk_gpu = vki->gpu;

#define X(n) vkf.n = (PFN_vk##n)vki->get_device_proc_addr(vk_dev, "vk" #n); \
             if (!vkf.n) ok = false;
    VKF_LIST(X)
#undef X
    vkf.GetPhysicalDeviceMemoryProperties = (PFN_vkGetPhysicalDeviceMemoryProperties)
        vki->get_instance_proc_addr(vki->instance, "vkGetPhysicalDeviceMemoryProperties");
    vkf.GetPhysicalDeviceProperties = (PFN_vkGetPhysicalDeviceProperties)
        vki->get_instance_proc_addr(vki->instance, "vkGetPhysicalDeviceProperties");
    vkf.GetPhysicalDeviceFormatProperties = (PFN_vkGetPhysicalDeviceFormatProperties)
        vki->get_instance_proc_addr(vki->instance, "vkGetPhysicalDeviceFormatProperties");
    if (   !ok || !vkf.GetPhysicalDeviceMemoryProperties
        || !vkf.GetPhysicalDeviceProperties || !vkf.GetPhysicalDeviceFormatProperties
        || !vk_resources_create())
    {
        if (log_cb)
            log_cb(RETRO_LOG_ERROR, "hw-vulkan: could not create resources\n");
        vk_resources_destroy();
        return;
    }

    vk_up = NULL;
    if (   !environ_cb(RETRO_ENVIRONMENT_GET_HW_RENDER_UPSCALER_INTERFACE, (void *)&vk_up)
        || !vk_up || vk_up->interface_version < 1)
        vk_up = NULL;

    vk_generation = ++vk_counter;
    if (log_cb)
        log_cb(RETRO_LOG_INFO, "hw-vulkan: context up, %u frame slots\n", vk_num_slots);
}

static qboolean hwvk_init(void)
{
    if (!environ_cb)
        return false;
    memset(&vk_hw, 0, sizeof(vk_hw));
    vk_hw.context_type    = RETRO_HW_CONTEXT_VULKAN;
    vk_hw.version_major   = VK_MAKE_VERSION(1, 0, 0);
    vk_hw.context_reset   = hwvk_context_reset;
    vk_hw.context_destroy = hwvk_context_destroy;
    if (!environ_cb(RETRO_ENVIRONMENT_SET_HW_RENDER, &vk_hw))
        return false;
    /* Asked here so that the frontend makes the context for its
     * upscaler; the interface itself comes in context_reset. */
    {
        const struct retro_hw_render_upscaler_interface *probe = NULL;
        environ_cb(RETRO_ENVIRONMENT_GET_HW_RENDER_UPSCALER_INTERFACE, (void *)&probe);
    }
    return true;
}

static void hwvk_shutdown(void)
{
    if (vk_dev)
    {
        vk_generation = 0;
        vk_resources_destroy();
    }
}

const hw_device_t hw_device_vulkan = {
    "vulkan", RHI_BACKEND_VULKAN, 0,
    hwvk_init, hwvk_shutdown, hwvk_generation,
    hwvk_tex_create, hwvk_tex_upload, hwvk_tex_destroy, hwvk_tex_lend,
    hwvk_vb_create, hwvk_vb_destroy,
    hwvk_frame_begin, hwvk_frame_end,
    hwvk_vb_lend, hwvk_vb_done
};

#else /* !RHI_HAVE_VULKAN */

static qboolean hwvk_init(void) { return false; }

const hw_device_t hw_device_vulkan = {
    "vulkan", RHI_BACKEND_VULKAN, 0,
    hwvk_init, NULL, NULL, NULL, NULL, NULL, NULL, NULL, NULL, NULL
};

#endif
