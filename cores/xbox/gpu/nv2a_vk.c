/* SPDX-License-Identifier: MIT (cores/xbox/LICENSE) */
/* PROTOTYPE: see nv2a_vk.h. One command buffer per frame, one ring of memory per frame for
 * vertices, indices and constants, every image in VK_IMAGE_LAYOUT_GENERAL. */
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#define VK_NO_PROTOTYPES
#include <vulkan/vulkan.h>
#ifdef _WIN32
#include <windows.h>
#else
#include <dlfcn.h>
#endif
#include "nv2a_backend.h"
#include "../d3d/d3d8_swizzle.h"
#include "nv2a_vk.h"
#include "shaders/nv2a_vert.h"   /* made from nv2a.vert / nv2a.frag by shaders/build_shaders.sh */
#include "shaders/nv2a_frag.h"

uint64_t xbox_HostNowNs(void);

#define VK_FUNCS_I(X) X(vkDestroyInstance) X(vkEnumeratePhysicalDevices) X(vkGetPhysicalDeviceProperties) \
    X(vkGetPhysicalDeviceQueueFamilyProperties) X(vkGetPhysicalDeviceMemoryProperties) X(vkGetPhysicalDeviceFormatProperties) \
    X(vkGetPhysicalDeviceFeatures2) X(vkCreateDevice) X(vkGetDeviceProcAddr)
#define VK_FUNCS_D(X) X(vkGetDeviceQueue) X(vkCreateCommandPool) X(vkAllocateCommandBuffers) X(vkBeginCommandBuffer) \
    X(vkEndCommandBuffer) X(vkQueueSubmit) X(vkQueueWaitIdle) X(vkCreateFence) X(vkWaitForFences) X(vkResetFences) \
    X(vkCreateBuffer) X(vkGetBufferMemoryRequirements) X(vkAllocateMemory) X(vkBindBufferMemory) X(vkMapMemory) \
    X(vkCreateImage) X(vkGetImageMemoryRequirements) X(vkBindImageMemory) X(vkCreateImageView) X(vkCreateSampler) \
    X(vkCreateDescriptorSetLayout) X(vkCreatePipelineLayout) X(vkCreateDescriptorPool) X(vkResetDescriptorPool) \
    X(vkAllocateDescriptorSets) X(vkUpdateDescriptorSets) X(vkCreateShaderModule) X(vkCreateGraphicsPipelines) \
    X(vkCreateQueryPool) X(vkGetQueryPoolResults) X(vkCmdResetQueryPool) X(vkCmdWriteTimestamp) X(vkCmdPipelineBarrier) \
    X(vkCmdCopyBufferToImage) X(vkCmdCopyImageToBuffer) X(vkCmdCopyImage) X(vkCmdBeginRendering) X(vkCmdEndRendering) \
    X(vkCmdBindPipeline) X(vkCmdBindDescriptorSets) X(vkCmdBindIndexBuffer) X(vkCmdDrawIndexed) X(vkCmdClearAttachments) \
    X(vkCmdSetViewport) X(vkCmdSetScissor) X(vkCmdSetBlendConstants) X(vkCmdSetStencilCompareMask) X(vkCmdSetStencilWriteMask) \
    X(vkCmdSetStencilReference) X(vkCmdSetCullMode) X(vkCmdSetFrontFace) X(vkCmdSetDepthTestEnable) X(vkCmdSetDepthWriteEnable) \
    X(vkCmdSetDepthCompareOp) X(vkCmdSetStencilTestEnable) X(vkCmdSetStencilOp)
#define DECL(f) static PFN_##f f;
static PFN_vkGetInstanceProcAddr vkGetInstanceProcAddr_;
VK_FUNCS_I(DECL)
VK_FUNCS_D(DECL)

#define FRAMES 3
#define RING_BYTES (64u << 20)
#define MAX_SETS 4096
#define ALIGN(x, a) (((x) + (a) - 1) & ~((uint32_t)(a) - 1))
#define CHECK(e) do { VkResult r_ = (e); if (r_ != VK_SUCCESS) { fprintf(stderr, "[NV2A-VK] %s: %d (line %d)\n", #e, (int)r_, __LINE__); s_failed = 1; } } while (0)

typedef struct { VkBuffer buf; uint8_t *map; } Buffer;
typedef struct {
    VkCommandBuffer cmd, up;          /* up: this frame's uploads, submitted first */
    VkFence fence;
    VkDescriptorPool pool;
    VkDescriptorSet set0;
    Buffer ring;
    uint32_t at;
    int submitted;
    struct { uint64_t key; VkDescriptorSet set; } sets[MAX_SETS];
} Frame;
/* opaque: the same image with alpha read as 1 (a surface read through a texture format without
 * alpha: Sonic Riders copies its picture that way for its speed blur) */
typedef struct { VkImage img; VkImageView view, opaque; uint32_t w, h; VkFormat fmt; } Image;
typedef struct { uint32_t va, bpp, pitch; int swizzled, written, uploaded; Image im; } Surface;
typedef struct { uint32_t va; int fresh; Image im; } Depth;
typedef struct { Nv2aRawTexture t; uint64_t hash; uint32_t frame; Image im; } Tex;
typedef struct { uint64_t key; VkPipeline p; } Pipe;

typedef struct {
    uint32_t attr[16][4];
    float current[16][4], target[4], depth[4];
    uint32_t mode[4];
    float fog[4];
    uint32_t fog_mode[4];
    float tex_scale[4][4];
} DrawBlock;
typedef struct {
    uint32_t icw[8][4];
    float c0[8][4], c1[8][4], fc0[4], fc1[4], fog_colour[4];
    uint32_t fin[4], alpha[4], clip[4], border[4];
} PixelBlock;

static uint8_t *s_guest;
static int s_failed, s_linear, s_cull, s_write_back, s_bc;
static VkInstance s_inst;
static VkPhysicalDevice s_phys;
static VkDevice s_dev;
static VkQueue s_queue;
static uint32_t s_family;
static VkPhysicalDeviceProperties s_props;
static VkPhysicalDeviceMemoryProperties s_mem;
static VkDescriptorSetLayout s_l0, s_l1;
static VkPipelineLayout s_layout;
static VkShaderModule s_vs, s_fs;
static VkQueryPool s_query;
static VkFormat s_depth_fmt;
static Frame s_fr[FRAMES], *s_f;
static uint32_t s_frame;
static Surface s_surf[64];
static Depth s_depth[16];
static Tex *s_tex;
static uint32_t s_nsurf, s_ndepth, s_ntex, s_captex, s_npipe;
static Pipe s_pipe[512];
static Image s_white2, s_whiteC, s_snap;
static VkSampler s_samp[2][5][5][3];
static Buffer s_read;
/* NV2A_VK_LATE=1: the picture copied back is the one of the frame before, so nothing waits for the
 * graphics card (what handing the image itself to the compositor will do, minus one frame of delay) */
static int s_late;
static struct { Buffer b; uint32_t frame, w, h, bpp; } s_back[FRAMES];
/* the open pass */
static int s_open;
static Surface *s_c;
static Depth *s_z;
/* what the last batch uploaded, reused while the revision stands */
static uint32_t s_prog_rev, s_const_rev, s_prog_at, s_const_at, s_inputs, s_inputs_rev, s_inputs_slot;
static struct {
    uint64_t frames, draws, passes, tex_made, tex_checked, tex_bytes, pipes, snaps, surf_as_tex, skipped, vtx_bytes, sets;
    double gpu_ms, gpu_best;
    uint32_t bad_fmt[16], nbad;
} s_st;

/* ---------------------------------------------------------------- memory */
static uint32_t mem_type(uint32_t bits, VkMemoryPropertyFlags want)
{
    uint32_t i;
    for (i = 0; i < s_mem.memoryTypeCount; i++)
        if ((bits >> i & 1) && (s_mem.memoryTypes[i].propertyFlags & want) == want) return i;
    return ~0u;
}

/* (images are never freed in this prototype: 128 MB blocks, filled in order) */
static void image_memory(VkImage img)
{
    static struct { VkDeviceMemory m; VkDeviceSize at, size; } block[32];
    VkMemoryRequirements r;
    VkMemoryAllocateInfo a = { VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO };
    uint32_t t;
    vkGetImageMemoryRequirements(s_dev, img, &r);
    t = mem_type(r.memoryTypeBits, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT);
    if (t >= 32) { s_failed = 1; return; }
    block[t].at = (block[t].at + r.alignment - 1) & ~(r.alignment - 1);
    if (!block[t].m || block[t].at + r.size > block[t].size) {
        a.memoryTypeIndex = t;
        a.allocationSize = r.size > (128u << 20) ? r.size : (128u << 20);
        CHECK(vkAllocateMemory(s_dev, &a, NULL, &block[t].m));
        block[t].at = 0;
        block[t].size = a.allocationSize;
    }
    CHECK(vkBindImageMemory(s_dev, img, block[t].m, block[t].at));
    block[t].at += r.size;
}

static void make_buffer(Buffer *b, uint32_t bytes, VkBufferUsageFlags usage, int cached)
{
    VkBufferCreateInfo ci = { VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO };
    VkMemoryAllocateInfo a = { VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO };
    VkMemoryRequirements r;
    VkDeviceMemory m;
    const VkMemoryPropertyFlags host = VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT;
    ci.size = bytes;
    ci.usage = usage;
    CHECK(vkCreateBuffer(s_dev, &ci, NULL, &b->buf));
    vkGetBufferMemoryRequirements(s_dev, b->buf, &r);
    a.allocationSize = r.size;
    a.memoryTypeIndex = cached ? mem_type(r.memoryTypeBits, host | VK_MEMORY_PROPERTY_HOST_CACHED_BIT) : ~0u;
    if (a.memoryTypeIndex == ~0u) a.memoryTypeIndex = mem_type(r.memoryTypeBits, host);
    CHECK(vkAllocateMemory(s_dev, &a, NULL, &m));
    CHECK(vkBindBufferMemory(s_dev, b->buf, m, 0));
    CHECK(vkMapMemory(s_dev, m, 0, VK_WHOLE_SIZE, 0, (void **)&b->map));
}

static void barrier(VkCommandBuffer c)
{
    VkMemoryBarrier b = { VK_STRUCTURE_TYPE_MEMORY_BARRIER };
    b.srcAccessMask = VK_ACCESS_MEMORY_WRITE_BIT;
    b.dstAccessMask = VK_ACCESS_MEMORY_READ_BIT | VK_ACCESS_MEMORY_WRITE_BIT;
    vkCmdPipelineBarrier(c, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, 0, 1, &b, 0, NULL, 0, NULL);
}

static VkImageAspectFlags aspect_of(VkFormat f)
{
    return f == s_depth_fmt ? VK_IMAGE_ASPECT_DEPTH_BIT | VK_IMAGE_ASPECT_STENCIL_BIT : VK_IMAGE_ASPECT_COLOR_BIT;
}

static void make_image(Image *im, uint32_t w, uint32_t h, VkFormat fmt, VkImageUsageFlags usage, int cube)
{
    VkImageCreateInfo ci = { VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO };
    VkImageViewCreateInfo vi = { VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO };
    VkImageMemoryBarrier b = { VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER };
    ci.flags = cube ? VK_IMAGE_CREATE_CUBE_COMPATIBLE_BIT : 0;
    ci.imageType = VK_IMAGE_TYPE_2D;
    ci.format = fmt;
    ci.extent.width = w; ci.extent.height = h; ci.extent.depth = 1;
    ci.mipLevels = 1;
    ci.arrayLayers = cube ? 6 : 1;
    ci.samples = VK_SAMPLE_COUNT_1_BIT;
    ci.usage = usage | VK_IMAGE_USAGE_TRANSFER_DST_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT;
    CHECK(vkCreateImage(s_dev, &ci, NULL, &im->img));
    image_memory(im->img);
    vi.image = im->img;
    vi.viewType = cube ? VK_IMAGE_VIEW_TYPE_CUBE : VK_IMAGE_VIEW_TYPE_2D;
    vi.format = fmt;
    vi.subresourceRange.aspectMask = aspect_of(fmt);
    vi.subresourceRange.levelCount = 1;
    vi.subresourceRange.layerCount = ci.arrayLayers;
    CHECK(vkCreateImageView(s_dev, &vi, NULL, &im->view));
    if (fmt == VK_FORMAT_B8G8R8A8_UNORM && !cube) {
        vi.components.a = VK_COMPONENT_SWIZZLE_ONE;
        CHECK(vkCreateImageView(s_dev, &vi, NULL, &im->opaque));
    }
    b.newLayout = VK_IMAGE_LAYOUT_GENERAL;
    b.dstAccessMask = VK_ACCESS_MEMORY_READ_BIT | VK_ACCESS_MEMORY_WRITE_BIT;
    b.srcQueueFamilyIndex = b.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    b.image = im->img;
    b.subresourceRange = vi.subresourceRange;
    vkCmdPipelineBarrier(s_f->up, VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, 0, 0, NULL, 0, NULL, 1, &b);
    im->w = w; im->h = h; im->fmt = fmt;
}

/* room in this frame's ring; a frame that needs more than the ring holds is submitted in parts */
static void frame_submit(int wait);
static uint32_t ring(uint32_t bytes, uint32_t align)
{
    uint32_t at = ALIGN(s_f->at, align);
    if (at + bytes > RING_BYTES) {
        fprintf(stderr, "[NV2A-VK] a frame filled its ring\n");
        s_failed = 1;
        at = 0;
    }
    s_f->at = at + bytes;
    return at;
}

/* ---------------------------------------------------------------- frames */
static void frame_begin(void)
{
    VkCommandBufferBeginInfo bi = { VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO };
    VkDescriptorSetAllocateInfo ai = { VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO };
    VkWriteDescriptorSet w[5];
    VkDescriptorBufferInfo bo[5];
    static const uint32_t size[5] = { 0, 136 * 16, 192 * 16, sizeof(DrawBlock), sizeof(PixelBlock) };
    uint32_t i, k = s_frame % FRAMES;
    s_f = &s_fr[k];
    if (s_f->submitted) {
        uint64_t q[2];
        CHECK(vkWaitForFences(s_dev, 1, &s_f->fence, VK_TRUE, UINT64_MAX));
        if (vkGetQueryPoolResults(s_dev, s_query, k * 2, 2, sizeof q, q, 8, VK_QUERY_RESULT_64_BIT) == VK_SUCCESS) {
            double ms = (double)(q[1] - q[0]) * s_props.limits.timestampPeriod / 1e6;
            s_st.gpu_ms += ms;
            if (!s_st.gpu_best || ms < s_st.gpu_best) s_st.gpu_best = ms;
            s_st.frames++;
        }
        s_f->submitted = 0;
    }
    CHECK(vkResetFences(s_dev, 1, &s_f->fence));
    CHECK(vkResetDescriptorPool(s_dev, s_f->pool, 0));
    memset(s_f->sets, 0, sizeof s_f->sets);
    s_f->at = 0;
    bi.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
    CHECK(vkBeginCommandBuffer(s_f->cmd, &bi));
    CHECK(vkBeginCommandBuffer(s_f->up, &bi));
    vkCmdResetQueryPool(s_f->up, s_query, k * 2, 2);
    vkCmdWriteTimestamp(s_f->up, VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, s_query, k * 2);
    ai.descriptorPool = s_f->pool;
    ai.descriptorSetCount = 1;
    ai.pSetLayouts = &s_l0;
    CHECK(vkAllocateDescriptorSets(s_dev, &ai, &s_f->set0));
    memset(w, 0, sizeof w);
    for (i = 0; i < 5; i++) {
        bo[i].buffer = s_f->ring.buf;
        bo[i].offset = 0;
        bo[i].range = i ? size[i] : VK_WHOLE_SIZE;
        w[i].sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
        w[i].dstSet = s_f->set0;
        w[i].dstBinding = i;
        w[i].descriptorCount = 1;
        w[i].descriptorType = i ? VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER_DYNAMIC : VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
        w[i].pBufferInfo = &bo[i];
    }
    vkUpdateDescriptorSets(s_dev, 5, w, 0, NULL);
    s_prog_at = s_const_at = ~0u;
}

static void pass_end(void)
{
    if (!s_open) return;
    vkCmdEndRendering(s_f->cmd);
    s_open = 0;
}

static void frame_submit(int wait)
{
    VkSubmitInfo si = { VK_STRUCTURE_TYPE_SUBMIT_INFO };
    VkCommandBuffer c[2];
    pass_end();
    barrier(s_f->up);
    vkCmdWriteTimestamp(s_f->cmd, VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT, s_query, (s_frame % FRAMES) * 2 + 1);
    CHECK(vkEndCommandBuffer(s_f->up));
    CHECK(vkEndCommandBuffer(s_f->cmd));
    c[0] = s_f->up; c[1] = s_f->cmd;
    si.commandBufferCount = 2;
    si.pCommandBuffers = c;
    CHECK(vkQueueSubmit(s_queue, 1, &si, s_f->fence));
    s_f->submitted = 1;
    if (wait) CHECK(vkWaitForFences(s_dev, 1, &s_f->fence, VK_TRUE, UINT64_MAX));
    s_frame++;
    frame_begin();
}

/* ---------------------------------------------------------------- surfaces */
static void copy_in(VkImage img, uint32_t at, uint32_t w, uint32_t h, uint32_t row, uint32_t layers, uint32_t layer_bytes, VkCommandBuffer c)
{
    VkBufferImageCopy r[6];
    uint32_t i;
    memset(r, 0, sizeof r);
    for (i = 0; i < layers; i++) {
        r[i].bufferOffset = at + i * layer_bytes;
        r[i].bufferRowLength = row;
        r[i].imageSubresource.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
        r[i].imageSubresource.baseArrayLayer = i;
        r[i].imageSubresource.layerCount = 1;
        r[i].imageExtent.width = w; r[i].imageExtent.height = h; r[i].imageExtent.depth = 1;
    }
    vkCmdCopyBufferToImage(c, s_f->ring.buf, img, VK_IMAGE_LAYOUT_GENERAL, layers, r);
}

static Surface *surface_at(uint32_t va)
{
    uint32_t i;
    for (i = 0; i < s_nsurf; i++)
        if (s_surf[i].va == va) return &s_surf[i];
    return NULL;
}

static Surface *surface_for(const Nv2aRawTarget *t)
{
    Surface *s = surface_at(t->surface.color_va);
    int swz = ((t->format >> 8) & 0xF) == 2;
    uint32_t bpp = t->surface.bytes_per_pixel, w, h;
    VkFormat f = bpp == 2 ? VK_FORMAT_R5G6B5_UNORM_PACK16 : VK_FORMAT_B8G8R8A8_UNORM;
    if (bpp != 2 && bpp != 4) return NULL;
    w = swz ? 1u << ((t->format >> 16) & 0xF) : t->surface.pitch / bpp;
    h = swz ? 1u << ((t->format >> 24) & 0xF) : t->clip_y + t->surface.height;
    if (!swz && h < 480 && w >= 640) h = 480;
    if (!w || !h || w > 4096 || h > 4096) return NULL;
    if (s && s->im.w == w && s->im.h >= h && s->bpp == bpp && s->swizzled == swz) return s;
    pass_end();
    if (!s) {
        if (s_nsurf == 64) { s_failed = 1; return NULL; }
        s = &s_surf[s_nsurf++];
    }
    s->va = t->surface.color_va;
    s->bpp = bpp; s->pitch = t->surface.pitch; s->swizzled = swz;
    make_image(&s->im, w, h, f, VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_SAMPLED_BIT, 0);
    if (!swz) { /* what the game (or a movie) put there before */
        uint32_t at = ring(w * h * bpp, 16);
        memcpy(s_f->ring.map + at, s_guest + s->va, (size_t)w * h * bpp);
        copy_in(s->im.img, at, w, h, w, 1, 0, s_f->up);
        barrier(s_f->up);
    }
    s->written = 1;
    return s;
}

static Depth *depth_for(uint32_t va)
{
    uint32_t i;
    Depth *z;
    if (!va) return NULL;
    for (i = 0; i < s_ndepth; i++)
        if (s_depth[i].va == va) return &s_depth[i];
    if (s_ndepth == 16) { s_failed = 1; return NULL; }
    pass_end();
    z = &s_depth[s_ndepth++];
    z->va = va;
    z->fresh = 1;
    make_image(&z->im, 1280, 1024, s_depth_fmt, VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT, 0);
    return z;
}

static int pass_begin(const Nv2aRawTarget *t)
{
    Surface *c = surface_for(t);
    Depth *z = depth_for(t->state.zeta_va);
    VkRenderingAttachmentInfo ca = { VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO }, za;
    VkRenderingInfo ri = { VK_STRUCTURE_TYPE_RENDERING_INFO };
    VkViewport v;
    if (!c) return 0;
    if (z && (c->im.w > z->im.w || c->im.h > z->im.h)) z = NULL;
    if (s_open && c == s_c && z == s_z) return 1;
    pass_end();
    barrier(s_f->cmd);
    s_c = c; s_z = z;
    ca.imageView = c->im.view;
    ca.imageLayout = VK_IMAGE_LAYOUT_GENERAL;
    ca.loadOp = VK_ATTACHMENT_LOAD_OP_LOAD;
    ca.storeOp = VK_ATTACHMENT_STORE_OP_STORE;
    ri.renderArea.extent.width = c->im.w;
    ri.renderArea.extent.height = c->im.h;
    ri.layerCount = 1;
    ri.colorAttachmentCount = 1;
    ri.pColorAttachments = &ca;
    if (z) {
        za = ca;
        za.imageView = z->im.view;
        if (z->fresh) { za.loadOp = VK_ATTACHMENT_LOAD_OP_CLEAR; za.clearValue.depthStencil.depth = 1.0f; z->fresh = 0; }
        ri.pDepthAttachment = ri.pStencilAttachment = &za;
    }
    vkCmdBeginRendering(s_f->cmd, &ri);
    v.x = v.y = 0; v.width = (float)c->im.w; v.height = (float)c->im.h; v.minDepth = 0; v.maxDepth = 1;
    vkCmdSetViewport(s_f->cmd, 0, 1, &v);
    c->written = 1;
    s_open = 1;
    s_st.passes++;
    return 1;
}

/* ---------------------------------------------------------------- textures */
static uint64_t hash_bytes(const uint8_t *p, size_t n)
{
    uint64_t h[4] = { 0x9E3779B97F4A7C15ull, 0xC2B2AE3D27D4EB4Full, 0x165667B19E3779F9ull, 0x27D4EB2F165667C5ull }, v[4];
    size_t i;
    int k;
    for (i = 0; i + 32 <= n; i += 32) {
        memcpy(v, p + i, 32);
        for (k = 0; k < 4; k++) { h[k] = (h[k] ^ v[k]) * 0x9FB21C651E98DF25ull; h[k] ^= h[k] >> 29; }
    }
    for (; i < n; i++) h[0] = (h[0] ^ p[i]) * 0x100000001B3ull;
    for (k = 1; k < 4; k++) h[0] = (h[0] ^ h[k]) * 0x9FB21C651E98DF25ull;
    return h[0] ^ (h[0] >> 31);
}

static VkFormat bc_format(uint32_t c)
{
    return c == 0x0C ? VK_FORMAT_BC1_RGBA_UNORM_BLOCK : c == 0x0E ? VK_FORMAT_BC2_UNORM_BLOCK
         : c == 0x0F ? VK_FORMAT_BC3_UNORM_BLOCK : VK_FORMAT_UNDEFINED;
}

/* The bytes of one face's first level */
static uint32_t level_bytes(const Nv2aRawTexture *t)
{
    uint32_t bb = d3d8_format_dxt_block_bytes(t->color);
    if (bb) return ((t->width + 3) / 4) * ((t->height + 3) / 4) * bb;
    if (!d3d8_format_is_swizzled(t->color)) return t->pitch * t->height;
    switch (t->color) {
    case 0x00: case 0x01: case 0x0B: case 0x19: return t->width * t->height;
    case 0x02: case 0x03: case 0x04: case 0x05: return t->width * t->height * 2;
    default: return t->width * t->height * 4;
    }
}

static int decode(const Nv2aRawTexture *t, uint32_t face, uint32_t *out)
{
    Nv2aTexture n;
    uint32_t x, y;
    if (t->color == 0x0B) { /* 8-bit palette indices */
        const uint8_t *p = s_guest + t->offset + face * t->face_stride;
        const uint32_t *pal = (const uint32_t *)(s_guest + t->palette);
        if (!t->palette) return 0;
        for (y = 0; y < t->height; y++)
            for (x = 0; x < t->width; x++) out[y * t->width + x] = pal[p[swizzle_offset(x, y, t->width, t->height)]];
        return 1;
    }
    memset(&n, 0, sizeof n);
    n.offset = t->offset + face * t->face_stride;
    n.width = t->width; n.height = t->height; n.pitch = t->pitch; n.color = t->color;
    n.levels = 1;
    return nv2a_backend_decode_texture(&n, out);
}

static Image *texture_for(const Nv2aRawTexture *t)
{
    Tex *e = NULL;
    uint32_t i, faces = t->cube ? 6 : 1, bytes = level_bytes(t), at, size;
    uint64_t h;
    VkFormat bc = s_bc ? bc_format(t->color) : VK_FORMAT_UNDEFINED;
    if (!bytes || t->width > 4096 || t->height > 4096) return NULL;
    for (i = 0; i < s_ntex; i++) {
        const Nv2aRawTexture *o = &s_tex[i].t;
        if (o->offset == t->offset && o->color == t->color && o->width == t->width && o->height == t->height
            && o->pitch == t->pitch && o->palette == t->palette && o->cube == t->cube) { e = &s_tex[i]; break; }
    }
    if (e && e->frame == s_frame) return e->im.view ? &e->im : NULL;
    h = hash_bytes(s_guest + t->offset, bytes);
    for (i = 1; i < faces; i++) h = h * 31 + hash_bytes(s_guest + t->offset + i * t->face_stride, bytes);
    if (t->color == 0x0B && t->palette) h = h * 31 + hash_bytes(s_guest + t->palette, 1024);
    s_st.tex_checked++;
    s_st.tex_bytes += (uint64_t)bytes * faces;
    if (e && e->hash == h) { e->frame = s_frame; return e->im.view ? &e->im : NULL; }
    if (!e) {
        if (s_ntex == s_captex) {
            s_captex = s_captex ? s_captex * 2 : 1024;
            s_tex = (Tex *)realloc(s_tex, s_captex * sizeof *s_tex);
        }
        e = &s_tex[s_ntex++];
    }
    memset(e, 0, sizeof *e);
    e->t = *t; e->hash = h; e->frame = s_frame;
    s_st.tex_made++;
    size = bc ? bytes : t->width * t->height * 4;
    at = ring(size * faces, 16);
    for (i = 0; i < faces; i++) {
        if (bc) memcpy(s_f->ring.map + at + i * size, s_guest + t->offset + i * t->face_stride, size);
        else if (!decode(t, i, (uint32_t *)(s_f->ring.map + at + i * size))) {
            uint32_t k;
            for (k = 0; k < s_st.nbad && s_st.bad_fmt[k] != t->color; k++) {}
            if (k == s_st.nbad && k < 16) s_st.bad_fmt[s_st.nbad++] = t->color;
            return NULL;
        }
    }
    make_image(&e->im, t->width, t->height, bc ? bc : VK_FORMAT_B8G8R8A8_UNORM, VK_IMAGE_USAGE_SAMPLED_BIT, t->cube);
    copy_in(e->im.img, at, t->width, t->height, 0, faces, size, s_f->up);
    return &e->im;
}

static VkSampler sampler_for(const Nv2aRawTexture *t)
{
    uint32_t mag = (t->filter >> 24) & 0xF, min = (t->filter >> 16) & 0xFF;
    int lin = mag == 2 || min == 2 || min == 4 || min == 6;
    uint32_t u = t->addr_u > 4 ? 0 : t->addr_u, v = t->addr_v > 4 ? 0 : t->addr_v;
    int bc = !t->border_color ? 0 : (t->border >> 24) < 128 ? 0 : (t->border & 0xFF) < 128 ? 1 : 2;
    static const VkSamplerAddressMode mode[5] = { VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE, VK_SAMPLER_ADDRESS_MODE_REPEAT,
        VK_SAMPLER_ADDRESS_MODE_MIRRORED_REPEAT, VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE, VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_BORDER };
    static const VkBorderColor border[3] = { VK_BORDER_COLOR_FLOAT_TRANSPARENT_BLACK, VK_BORDER_COLOR_FLOAT_OPAQUE_BLACK, VK_BORDER_COLOR_FLOAT_OPAQUE_WHITE };
    VkSampler *s;
    if (!t->border_color) { if (u == 4) u = 3; if (v == 4) v = 3; }
    s = &s_samp[lin][u][v][bc];
    if (!*s) {
        VkSamplerCreateInfo ci = { VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO };
        ci.magFilter = ci.minFilter = lin ? VK_FILTER_LINEAR : VK_FILTER_NEAREST;
        ci.addressModeU = mode[u]; ci.addressModeV = mode[v]; ci.addressModeW = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
        ci.borderColor = border[bc];
        CHECK(vkCreateSampler(s_dev, &ci, NULL, s));
    }
    return *s;
}

/* ---------------------------------------------------------------- state */
static VkCompareOp compare(uint32_t f) { return f >= 0x200 && f <= 0x207 ? (VkCompareOp)(f - 0x200) : VK_COMPARE_OP_ALWAYS; }
static VkStencilOp stencil_op(uint32_t o)
{
    switch (o) {
    case 0x0000: return VK_STENCIL_OP_ZERO;
    case 0x1E01: return VK_STENCIL_OP_REPLACE;
    case 0x1E02: return VK_STENCIL_OP_INCREMENT_AND_CLAMP;
    case 0x1E03: return VK_STENCIL_OP_DECREMENT_AND_CLAMP;
    case 0x150A: return VK_STENCIL_OP_INVERT;
    case 0x8507: return VK_STENCIL_OP_INCREMENT_AND_WRAP;
    case 0x8508: return VK_STENCIL_OP_DECREMENT_AND_WRAP;
    }
    return VK_STENCIL_OP_KEEP;
}
static VkBlendFactor factor(uint32_t f)
{
    static const VkBlendFactor lo[9] = { VK_BLEND_FACTOR_SRC_COLOR, VK_BLEND_FACTOR_ONE_MINUS_SRC_COLOR, VK_BLEND_FACTOR_SRC_ALPHA,
        VK_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA, VK_BLEND_FACTOR_DST_ALPHA, VK_BLEND_FACTOR_ONE_MINUS_DST_ALPHA, VK_BLEND_FACTOR_DST_COLOR,
        VK_BLEND_FACTOR_ONE_MINUS_DST_COLOR, VK_BLEND_FACTOR_SRC_ALPHA_SATURATE };
    if (f >= 0x300 && f <= 0x308) return lo[f - 0x300];
    switch (f) {
    case 0: return VK_BLEND_FACTOR_ZERO;
    case 0x8001: return VK_BLEND_FACTOR_CONSTANT_COLOR;
    case 0x8002: return VK_BLEND_FACTOR_ONE_MINUS_CONSTANT_COLOR;
    case 0x8003: return VK_BLEND_FACTOR_CONSTANT_ALPHA;
    case 0x8004: return VK_BLEND_FACTOR_ONE_MINUS_CONSTANT_ALPHA;
    }
    return VK_BLEND_FACTOR_ONE;
}

static VkPipeline pipeline_for(const Nv2aRenderState *r, VkFormat cf, int has_z)
{
    int blend = r->blend_enable && !(r->blend_src == 1 && r->blend_dst == 0);
    VkBlendFactor sf = factor(r->blend_src), df = factor(r->blend_dst);
    VkBlendOp op = r->blend_eq == 0x800A ? VK_BLEND_OP_SUBTRACT : r->blend_eq == 0x800B ? VK_BLEND_OP_REVERSE_SUBTRACT
                 : r->blend_eq == 0x8007 ? VK_BLEND_OP_MIN : r->blend_eq == 0x8008 ? VK_BLEND_OP_MAX : VK_BLEND_OP_ADD;
    uint32_t mask = (r->color_mask & 0x10000 ? 1 : 0) | (r->color_mask & 0x100 ? 2 : 0) | (r->color_mask & 1 ? 4 : 0) | (r->color_mask & 0x1000000 ? 8 : 0);
    int alpha = r->alpha_test_enable != 0;
    uint64_t key = 1ull | (uint64_t)(cf == VK_FORMAT_B8G8R8A8_UNORM) << 1 | (uint64_t)has_z << 2 | (uint64_t)alpha << 3 | (uint64_t)mask << 4
                 | (blend ? 1ull << 8 | (uint64_t)sf << 16 | (uint64_t)df << 24 | (uint64_t)op << 32 : 0);
    uint32_t i;
    for (i = 0; i < s_npipe; i++)
        if (s_pipe[i].key == key) return s_pipe[i].p;
    if (s_npipe == 512) { s_failed = 1; return VK_NULL_HANDLE; }
    {
        VkSpecializationMapEntry me[2] = { { 0, 0, 4 }, { 1, 4, 4 } };
        VkBool32 sv[2];
        VkSpecializationInfo sp = { 2, me, sizeof sv, sv };
        VkPipelineShaderStageCreateInfo st[2];
        VkPipelineVertexInputStateCreateInfo vi = { VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO };
        VkPipelineInputAssemblyStateCreateInfo ia = { VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO };
        VkPipelineViewportStateCreateInfo vp = { VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO };
        VkPipelineRasterizationStateCreateInfo rs = { VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO };
        VkPipelineMultisampleStateCreateInfo ms = { VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO };
        VkPipelineDepthStencilStateCreateInfo ds = { VK_STRUCTURE_TYPE_PIPELINE_DEPTH_STENCIL_STATE_CREATE_INFO };
        VkPipelineColorBlendAttachmentState ba;
        VkPipelineColorBlendStateCreateInfo cb = { VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO };
        static const VkDynamicState dyn[] = { VK_DYNAMIC_STATE_VIEWPORT, VK_DYNAMIC_STATE_SCISSOR, VK_DYNAMIC_STATE_BLEND_CONSTANTS,
            VK_DYNAMIC_STATE_STENCIL_COMPARE_MASK, VK_DYNAMIC_STATE_STENCIL_WRITE_MASK, VK_DYNAMIC_STATE_STENCIL_REFERENCE,
            VK_DYNAMIC_STATE_CULL_MODE, VK_DYNAMIC_STATE_FRONT_FACE, VK_DYNAMIC_STATE_DEPTH_TEST_ENABLE, VK_DYNAMIC_STATE_DEPTH_WRITE_ENABLE,
            VK_DYNAMIC_STATE_DEPTH_COMPARE_OP, VK_DYNAMIC_STATE_STENCIL_TEST_ENABLE, VK_DYNAMIC_STATE_STENCIL_OP };
        VkPipelineDynamicStateCreateInfo dy = { VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO };
        VkPipelineRenderingCreateInfo rc = { VK_STRUCTURE_TYPE_PIPELINE_RENDERING_CREATE_INFO };
        VkGraphicsPipelineCreateInfo ci = { VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO };
        sv[0] = (VkBool32)s_linear; sv[1] = (VkBool32)alpha;
        memset(st, 0, sizeof st);
        memset(&ba, 0, sizeof ba);
        for (i = 0; i < 2; i++) {
            st[i].sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;
            st[i].stage = i ? VK_SHADER_STAGE_FRAGMENT_BIT : VK_SHADER_STAGE_VERTEX_BIT;
            st[i].module = i ? s_fs : s_vs;
            st[i].pName = "main";
        }
        st[1].pSpecializationInfo = &sp;
        ia.topology = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST;
        vp.viewportCount = vp.scissorCount = 1;
        rs.polygonMode = VK_POLYGON_MODE_FILL;
        rs.lineWidth = 1;
        /* The far plane doesn't cut (as in the software rasteriser): a game's full-screen quads lie
         * exactly on it, and rounding would drop them. The near plane is gl_ClipDistance[0]. */
        rs.depthClampEnable = VK_TRUE;
        ms.rasterizationSamples = VK_SAMPLE_COUNT_1_BIT;
        ba.blendEnable = (VkBool32)blend;
        ba.srcColorBlendFactor = ba.srcAlphaBlendFactor = sf;
        ba.dstColorBlendFactor = ba.dstAlphaBlendFactor = df;
        ba.colorBlendOp = ba.alphaBlendOp = op;
        ba.colorWriteMask = mask;
        cb.attachmentCount = 1;
        cb.pAttachments = &ba;
        dy.dynamicStateCount = sizeof dyn / sizeof dyn[0];
        dy.pDynamicStates = dyn;
        rc.colorAttachmentCount = 1;
        rc.pColorAttachmentFormats = &cf;
        rc.depthAttachmentFormat = rc.stencilAttachmentFormat = has_z ? s_depth_fmt : VK_FORMAT_UNDEFINED;
        ci.pNext = &rc;
        ci.stageCount = 2;
        ci.pStages = st;
        ci.pVertexInputState = &vi;
        ci.pInputAssemblyState = &ia;
        ci.pViewportState = &vp;
        ci.pRasterizationState = &rs;
        ci.pMultisampleState = &ms;
        ci.pDepthStencilState = &ds;
        ci.pColorBlendState = &cb;
        ci.pDynamicState = &dy;
        ci.layout = s_layout;
        s_pipe[s_npipe].key = key;
        CHECK(vkCreateGraphicsPipelines(s_dev, VK_NULL_HANDLE, 1, &ci, NULL, &s_pipe[s_npipe].p));
        s_st.pipes++;
        return s_pipe[s_npipe++].p;
    }
}

/* ---------------------------------------------------------------- drawing */
static uint32_t make_indices(const Nv2aRawBatch *b, const uint32_t *in, uint32_t base, uint32_t *o)
{
    uint32_t i, n = b->index_count, k = 0;
#define TRI(p, q, r) (o[k] = (in ? in[p] : (p)) - base, o[k + 1] = (in ? in[q] : (q)) - base, o[k + 2] = (in ? in[r] : (r)) - base, k += 3)
    switch (b->prim) { /* SET_BEGIN_END: 5 triangles, 6 strip, 7 fan, 8 quads, 9 quad strip, 10 polygon */
    case 5: for (i = 0; i + 2 < n; i += 3) TRI(i, i + 1, i + 2); break;
    case 6: for (i = 0; i + 2 < n; i++) { if (i & 1) TRI(i + 1, i, i + 2); else TRI(i, i + 1, i + 2); } break;
    case 7: case 10: for (i = 1; i + 1 < n; i++) TRI(0, i, i + 1); break;
    case 8: for (i = 0; i + 3 < n; i += 4) { TRI(i, i + 1, i + 2); TRI(i, i + 2, i + 3); } break;
    case 9: for (i = 0; i + 3 < n; i += 2) { TRI(i, i + 1, i + 3); TRI(i, i + 3, i + 2); } break;
    }
#undef TRI
    return k;
}

/* Which vertex attributes the program reads */
static uint32_t program_inputs(const uint32_t (*p)[4], uint32_t start)
{
    uint32_t s, m = 0;
    for (s = start; s < 136; s++) {
        if (((p[s][2] >> 26) & 3) == 2 || ((p[s][2] >> 11) & 3) == 2 || ((p[s][3] >> 28) & 3) == 2) m |= 1u << ((p[s][1] >> 9) & 15);
        if (p[s][3] & 1) break;
    }
    return m;
}

static void vk_draw(const Nv2aRawBatch *b)
{
    DrawBlock d;
    PixelBlock px;
    const Nv2aRenderState *r = &b->target.state;
    uint32_t lo = ~0u, hi = 0, i, k, n = b->index_count, iat, count, off[4];
    struct { uint32_t from, to, at; } range[16];
    uint32_t nrange = 0;
    Image *img[4] = { 0 };
    VkImageView view[4];
    VkSampler smp[4];
    VkDescriptorSet set;
    VkRect2D sc;
    VkPipeline pipe;
    int zfmt = (b->target.format >> 4) & 0xF, cull;
    float zmax = zfmt == 1 ? 65535.0f : 16777215.0f;

    if (s_failed || b->prim < 5 || b->prim > 10) { s_st.skipped++; return; }
    memset(&d, 0, sizeof d);
    memset(&px, 0, sizeof px);

    /* textures first: they may end the pass or need a surface drawn earlier */
    for (i = 0; i < 4; i++) {
        const Nv2aRawTexture *t = &b->texture[i];
        uint32_t mode = b->combiner ? (b->combiner->stage_program >> (i * 5)) & 31 : (i == 0 && b->textured ? 1 : 0);
        float su = 1, sv = 1;
        int normalised = d3d8_format_is_swizzled(t->color) || d3d8_format_dxt_block_bytes(t->color);
        d.tex_scale[i][2] = d.tex_scale[i][3] = 1;
        smp[i] = s_samp[0][3][3][0];
        if (t->valid && mode >= 1 && mode <= 3) {
            Surface *s = t->cube ? NULL : surface_at(t->offset);
            smp[i] = sampler_for(t);
            if (!normalised) { su = 1.0f / t->width; sv = 1.0f / t->height; }
            if (s && t->width <= s->im.w && t->height <= s->im.h) {
                s_st.surf_as_tex++;
                su *= (float)t->width / s->im.w;
                sv *= (float)t->height / s->im.h;
                if (s->va == b->target.surface.color_va) { /* it reads what it draws into: a copy */
                    VkImageCopy c;
                    pass_end();
                    if (s_snap.w != s->im.w || s_snap.h != s->im.h || s_snap.fmt != s->im.fmt)
                        make_image(&s_snap, s->im.w, s->im.h, s->im.fmt, VK_IMAGE_USAGE_SAMPLED_BIT, 0);
                    memset(&c, 0, sizeof c);
                    c.srcSubresource.aspectMask = c.dstSubresource.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
                    c.srcSubresource.layerCount = c.dstSubresource.layerCount = 1;
                    c.extent.width = s->im.w; c.extent.height = s->im.h; c.extent.depth = 1;
                    barrier(s_f->cmd);
                    vkCmdCopyImage(s_f->cmd, s->im.img, VK_IMAGE_LAYOUT_GENERAL, s_snap.img, VK_IMAGE_LAYOUT_GENERAL, 1, &c);
                    barrier(s_f->cmd);
                    img[i] = &s_snap;
                    s_st.snaps++;
                } else {
                    if (s->written && s_open) { pass_end(); }
                    s->written = 0;
                    img[i] = &s->im;
                }
            } else img[i] = texture_for(t);
            if (img[i]) px.border[i] = 2 | (t->cube ? 1 : 0);
        }
        view[i] = !img[i] ? s_white2.view : (t->color == 0x1E || t->color == 0x07) && img[i]->opaque ? img[i]->opaque : img[i]->view;
        d.tex_scale[i][0] = su;
        d.tex_scale[i][1] = sv;
    }
    if (!pass_begin(&b->target)) { s_st.skipped++; return; }

    /* vertices */
    if (b->transformed) {
        uint32_t at = ring(n * (uint32_t)sizeof(Nv2aVshOutput), 16);
        memcpy(s_f->ring.map + at, b->transformed, n * sizeof(Nv2aVshOutput));
        d.attr[0][0] = at;
        d.mode[0] = 1;
        lo = 0; hi = n - 1;
        s_st.vtx_bytes += n * sizeof(Nv2aVshOutput);
    } else {
        for (i = 0; i < n; i++) { uint32_t v = b->index[i]; if (v < lo) lo = v; if (v > hi) hi = v; }
        if (s_inputs_rev != b->program_revision || s_inputs_slot != b->start_slot) {
            s_inputs = program_inputs(b->program, b->start_slot);
            s_inputs_rev = b->program_revision; s_inputs_slot = b->start_slot;
        }
        for (i = 0; i < 16; i++) {
            const Nv2aRawAttr *a = &b->attr[i];
            uint32_t from, to, at;
            memcpy(d.current[i], b->current[i], 16);
            if (!a->size || !(s_inputs >> i & 1)) continue;
            from = a->offset + lo * a->stride;
            to = a->offset + (hi + 1) * a->stride;
            if (b->inline_data && to > b->inline_bytes) to = b->inline_bytes;
            for (k = 0; k < nrange; k++)
                if (from >= range[k].from && a->offset + hi * a->stride + 4 <= range[k].to) break;
            if (k == nrange) {
                at = ring(to - from + 8, 16) + (from & 3);
                memcpy(s_f->ring.map + at, (b->inline_data ? b->inline_data : s_guest) + from, to - from);
                range[k].from = from; range[k].to = to; range[k].at = at;
                nrange++;
                s_st.vtx_bytes += to - from;
            }
            d.attr[i][0] = range[k].at + (from - range[k].from);
            d.attr[i][1] = a->type; d.attr[i][2] = a->size; d.attr[i][3] = a->stride;
        }
        if (s_prog_at == ~0u || s_prog_rev != b->program_revision) {
            s_prog_at = ring(136 * 16, 256);
            memcpy(s_f->ring.map + s_prog_at, b->program, 136 * 16);
            s_prog_rev = b->program_revision;
        }
        if (s_const_at == ~0u || s_const_rev != b->constant_revision) {
            s_const_at = ring(192 * 16, 256);
            memcpy(s_f->ring.map + s_const_at, b->constants, 192 * 16);
            s_const_rev = b->constant_revision;
        }
        d.mode[1] = b->start_slot;
    }
    if (s_prog_at == ~0u) s_prog_at = ring(136 * 16, 256);
    if (s_const_at == ~0u) s_const_at = ring(192 * 16, 256);
    iat = ring(n * 12, 4);
    count = make_indices(b, b->transformed ? NULL : b->index, lo, (uint32_t *)(s_f->ring.map + iat));
    if (!count) return;

    d.target[0] = (float)s_c->im.w; d.target[1] = (float)s_c->im.h; d.target[2] = b->aa_sx; d.target[3] = b->aa_sy;
    d.depth[0] = 1.0f / zmax; d.depth[1] = b->near_z;
    d.fog[0] = b->fog_param[0]; d.fog[1] = b->fog_param[1];
    d.fog_mode[0] = b->fog_enable; d.fog_mode[1] = b->fog_mode;
    if (b->combiner) {
        const Nv2aCombiner *c = b->combiner;
        for (i = 0; i < 8; i++) {
            px.icw[i][0] = c->color_icw[i]; px.icw[i][1] = c->alpha_icw[i]; px.icw[i][2] = c->color_ocw[i]; px.icw[i][3] = c->alpha_ocw[i];
            nv2a_rc_unpack(c->factor0[i], px.c0[i]);
            nv2a_rc_unpack(c->factor1[i], px.c1[i]);
        }
        nv2a_rc_unpack(c->final_c0, px.fc0);
        nv2a_rc_unpack(c->final_c1, px.fc1);
        px.fin[0] = c->final0; px.fin[1] = c->final1; px.fin[2] = c->control; px.fin[3] = c->stage_program;
        px.clip[1] = 1;
    }
    nv2a_rc_unpack(b->fog_color, px.fog_colour);
    { float t = px.fog_colour[0]; px.fog_colour[0] = px.fog_colour[2]; px.fog_colour[2] = t; } /* (red is the low byte) */
    px.alpha[0] = r->alpha_test_enable; px.alpha[1] = r->alpha_func; px.alpha[2] = r->alpha_ref;
    px.clip[0] = b->clip_plane_mode; px.clip[2] = img[0] != NULL;

    off[0] = s_prog_at; off[1] = s_const_at;
    off[2] = ring(sizeof d, 256); memcpy(s_f->ring.map + off[2], &d, sizeof d);
    off[3] = ring(sizeof px, 256); memcpy(s_f->ring.map + off[3], &px, sizeof px);

    /* the textures' descriptor set, one per combination and frame */
    {
        uint64_t key = 1469598103934665603ull;
        uint32_t slot;
        for (i = 0; i < 4; i++) {
            VkImageView v = view[i];
            key = (key ^ (uint64_t)(uintptr_t)v) * 1099511628211ull;
            key = (key ^ (uint64_t)(uintptr_t)smp[i] ^ (px.border[i] & 1)) * 1099511628211ull;
        }
        key |= 1;
        for (slot = (uint32_t)(key >> 20) % MAX_SETS; s_f->sets[slot].key && s_f->sets[slot].key != key; slot = (slot + 1) % MAX_SETS) {}
        if (!s_f->sets[slot].key) {
            VkDescriptorSetAllocateInfo ai = { VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO };
            VkDescriptorImageInfo ii[8];
            VkWriteDescriptorSet w[2];
            ai.descriptorPool = s_f->pool;
            ai.descriptorSetCount = 1;
            ai.pSetLayouts = &s_l1;
            CHECK(vkAllocateDescriptorSets(s_dev, &ai, &s_f->sets[slot].set));
            memset(w, 0, sizeof w);
            for (i = 0; i < 4; i++) {
                int cube = img[i] && (px.border[i] & 1);
                ii[i].sampler = ii[4 + i].sampler = smp[i];
                ii[i].imageView = !cube ? view[i] : s_white2.view;
                ii[4 + i].imageView = cube ? img[i]->view : s_whiteC.view;
                ii[i].imageLayout = ii[4 + i].imageLayout = VK_IMAGE_LAYOUT_GENERAL;
            }
            for (i = 0; i < 2; i++) {
                w[i].sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
                w[i].dstSet = s_f->sets[slot].set;
                w[i].dstBinding = i;
                w[i].descriptorCount = 4;
                w[i].descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
                w[i].pImageInfo = &ii[i * 4];
            }
            vkUpdateDescriptorSets(s_dev, 2, w, 0, NULL);
            s_f->sets[slot].key = key;
            s_st.sets++;
        }
        set = s_f->sets[slot].set;
    }

    pipe = pipeline_for(r, s_c->im.fmt, s_z != NULL);
    if (s_failed) return;
    vkCmdBindPipeline(s_f->cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, pipe);
    vkCmdBindDescriptorSets(s_f->cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, s_layout, 0, 1, &s_f->set0, 4, off);
    vkCmdBindDescriptorSets(s_f->cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, s_layout, 1, 1, &set, 0, NULL);
    vkCmdBindIndexBuffer(s_f->cmd, s_f->ring.buf, iat, VK_INDEX_TYPE_UINT32);
    sc.offset.x = (int32_t)b->target.clip_x; sc.offset.y = (int32_t)b->target.clip_y;
    sc.extent.width = b->target.surface.width; sc.extent.height = b->target.surface.height;
    if (b->target.clip_x + sc.extent.width > s_c->im.w) sc.extent.width = s_c->im.w > b->target.clip_x ? s_c->im.w - b->target.clip_x : 0;
    if (b->target.clip_y + sc.extent.height > s_c->im.h) sc.extent.height = s_c->im.h > b->target.clip_y ? s_c->im.h - b->target.clip_y : 0;
    vkCmdSetScissor(s_f->cmd, 0, 1, &sc);
    { float c[4]; nv2a_rc_unpack(r->blend_color, c); vkCmdSetBlendConstants(s_f->cmd, c); }
    cull = r->cull_enable && (s_cull || r->stencil_enable);
    vkCmdSetCullMode(s_f->cmd, !cull ? VK_CULL_MODE_NONE : r->cull_face == 0x408 ? VK_CULL_MODE_FRONT_AND_BACK
                                    : r->cull_face == 0x404 ? VK_CULL_MODE_FRONT_BIT : VK_CULL_MODE_BACK_BIT);
    vkCmdSetFrontFace(s_f->cmd, r->front_face == 0x900 ? VK_FRONT_FACE_CLOCKWISE : VK_FRONT_FACE_COUNTER_CLOCKWISE);
    vkCmdSetDepthTestEnable(s_f->cmd, s_z && (r->depth_test_enable || r->depth_write));
    vkCmdSetDepthWriteEnable(s_f->cmd, s_z && r->depth_write);
    vkCmdSetDepthCompareOp(s_f->cmd, r->depth_test_enable ? compare(r->depth_func) : VK_COMPARE_OP_ALWAYS);
    vkCmdSetStencilTestEnable(s_f->cmd, s_z && r->stencil_enable && zfmt == 2);
    vkCmdSetStencilOp(s_f->cmd, VK_STENCIL_FACE_FRONT_AND_BACK, stencil_op(r->stencil_fail), stencil_op(r->stencil_zpass),
                      stencil_op(r->stencil_zfail), compare(r->stencil_func));
    vkCmdSetStencilCompareMask(s_f->cmd, VK_STENCIL_FACE_FRONT_AND_BACK, r->stencil_func_mask & 0xFF);
    vkCmdSetStencilWriteMask(s_f->cmd, VK_STENCIL_FACE_FRONT_AND_BACK, r->stencil_write_mask & 0xFF);
    vkCmdSetStencilReference(s_f->cmd, VK_STENCIL_FACE_FRONT_AND_BACK, r->stencil_ref & 0xFF);
    vkCmdDrawIndexed(s_f->cmd, count, 1, 0, 0, 0);
    s_c->written = 1;
    s_st.draws++;
}

static void vk_clear(const Nv2aRawTarget *t, uint32_t flags)
{
    VkClearAttachment a[2];
    VkClearRect cr;
    uint32_t n = 0;
    int z16 = ((t->format >> 4) & 0xF) == 1;
    if (s_failed || !pass_begin(t)) return;
    memset(a, 0, sizeof a);
    memset(&cr, 0, sizeof cr);
    cr.layerCount = 1;
    cr.rect.extent.width = s_c->im.w; cr.rect.extent.height = s_c->im.h;
    if (s_z && (flags & 3)) {
        a[0].aspectMask = (flags & 1 ? VK_IMAGE_ASPECT_DEPTH_BIT : 0) | (flags & 2 ? VK_IMAGE_ASPECT_STENCIL_BIT : 0);
        a[0].clearValue.depthStencil.depth = z16 ? (t->zstencil_clear & 0xFFFF) / 65535.0f : (t->zstencil_clear >> 8) / 16777215.0f;
        a[0].clearValue.depthStencil.stencil = t->zstencil_clear & 0xFF;
        vkCmdClearAttachments(s_f->cmd, 1, a, 1, &cr);
    }
    if (flags & 0xF0) {
        a[n].aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
        a[n].colorAttachment = 0;
        nv2a_rc_unpack(t->clear_color, a[n].clearValue.color.float32);
        if (!s_c->swizzled) {
            uint32_t w = t->surface.width, h = t->surface.height;
            cr.rect.offset.x = (int32_t)t->clip_x; cr.rect.offset.y = (int32_t)t->clip_y;
            if (t->clip_x + w > s_c->im.w) w = s_c->im.w - t->clip_x;
            if (t->clip_y + h > s_c->im.h) h = s_c->im.h - t->clip_y;
            cr.rect.extent.width = w; cr.rect.extent.height = h;
        }
        vkCmdClearAttachments(s_f->cmd, 1, a, 1, &cr);
    }
}

static void vk_flip(uint32_t va, uint32_t pitch, uint32_t w, uint32_t h, uint32_t bpp)
{
    Surface *s = surface_at(va);
    if (s_failed) return;
    if (s_write_back && s_late && s && s->bpp == bpp && w <= s->im.w && h <= s->im.h && (size_t)w * h * bpp <= (8u << 20)) {
        VkBufferImageCopy c;
        uint32_t y, k = s_frame % FRAMES, o = (s_frame + FRAMES - 1) % FRAMES;
        pass_end();
        barrier(s_f->cmd);
        memset(&c, 0, sizeof c);
        c.imageSubresource.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
        c.imageSubresource.layerCount = 1;
        c.imageExtent.width = w; c.imageExtent.height = h; c.imageExtent.depth = 1;
        vkCmdCopyImageToBuffer(s_f->cmd, s->im.img, VK_IMAGE_LAYOUT_GENERAL, s_back[k].b.buf, 1, &c);
        barrier(s_f->cmd);
        s_back[k].frame = s_frame + 1; s_back[k].w = w; s_back[k].h = h; s_back[k].bpp = bpp;
        frame_submit(0);
        if (s_back[o].frame + 1 == s_back[k].frame && s_back[o].w == w && s_back[o].h == h && s_back[o].bpp == bpp) {
            CHECK(vkWaitForFences(s_dev, 1, &s_fr[o].fence, VK_TRUE, UINT64_MAX));
            for (y = 0; y < h; y++) memcpy(s_guest + va + (size_t)y * pitch, s_back[o].b.map + (size_t)y * w * bpp, w * bpp);
        }
        return;
    }
    if (s_write_back && s && s->bpp == bpp && w <= s->im.w && h <= s->im.h && (size_t)w * h * bpp <= (8u << 20)) {
        VkBufferImageCopy r;
        uint32_t y;
        pass_end();
        barrier(s_f->cmd);
        memset(&r, 0, sizeof r);
        r.imageSubresource.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
        r.imageSubresource.layerCount = 1;
        r.imageExtent.width = w; r.imageExtent.height = h; r.imageExtent.depth = 1;
        vkCmdCopyImageToBuffer(s_f->cmd, s->im.img, VK_IMAGE_LAYOUT_GENERAL, s_read.buf, 1, &r);
        barrier(s_f->cmd);
        frame_submit(1);
        for (y = 0; y < h; y++) memcpy(s_guest + va + (size_t)y * pitch, s_read.map + (size_t)y * w * bpp, w * bpp);
        return;
    }
    frame_submit(0);
}

int nv2a_vk_read_surface(uint32_t va, uint32_t *argb, uint32_t w, uint32_t h)
{
    Surface *s = surface_at(va);
    VkBufferImageCopy r;
    uint32_t i;
    if (!s || w > s->im.w || h > s->im.h || (size_t)w * h * 4 > (8u << 20)) return 0;
    pass_end();
    barrier(s_f->cmd);
    memset(&r, 0, sizeof r);
    r.imageSubresource.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
    r.imageSubresource.layerCount = 1;
    r.imageExtent.width = w; r.imageExtent.height = h; r.imageExtent.depth = 1;
    vkCmdCopyImageToBuffer(s_f->cmd, s->im.img, VK_IMAGE_LAYOUT_GENERAL, s_read.buf, 1, &r);
    barrier(s_f->cmd);
    frame_submit(1);
    for (i = 0; i < w * h; i++) {
        uint32_t t;
        if (s->bpp == 4) { argb[i] = ((const uint32_t *)s_read.map)[i] | 0xFF000000u; continue; }
        t = ((const uint16_t *)s_read.map)[i];
        argb[i] = 0xFF000000u | (t & 0xF800u) << 8 | (t & 0x07E0u) << 5 | (t & 0x1Fu) << 3;
    }
    return 1;
}

/* ---------------------------------------------------------------- start */
static VkShaderModule module_of(const uint32_t *code, size_t bytes)
{
    VkShaderModuleCreateInfo ci = { VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO };
    VkShaderModule m = VK_NULL_HANDLE;
    ci.codeSize = bytes;
    ci.pCode = code;
    CHECK(vkCreateShaderModule(s_dev, &ci, NULL, &m));
    return m;
}

static int pick_device(void)
{
    VkPhysicalDevice d[16];
    uint32_t n = 16, i, k;
    const char *want = getenv("NV2A_VK_DEVICE");
    int best = -1;
    if (vkEnumeratePhysicalDevices(s_inst, &n, d) < 0) return 0;
    for (i = 0; i < n; i++) {
        VkPhysicalDeviceProperties p;
        VkQueueFamilyProperties q[16];
        uint32_t nq = 16;
        int score;
        vkGetPhysicalDeviceProperties(d[i], &p);
        if (p.apiVersion < VK_API_VERSION_1_3 || (want && !strstr(p.deviceName, want))) continue;
        score = p.deviceType == VK_PHYSICAL_DEVICE_TYPE_DISCRETE_GPU ? 3 : p.deviceType == VK_PHYSICAL_DEVICE_TYPE_INTEGRATED_GPU ? 2 : 1;
        vkGetPhysicalDeviceQueueFamilyProperties(d[i], &nq, q);
        for (k = 0; k < nq; k++)
            if ((q[k].queueFlags & VK_QUEUE_GRAPHICS_BIT) && score > best) { best = score; s_phys = d[i]; s_family = k; s_props = p; break; }
    }
    return best > 0;
}

int nv2a_vk_start(uint8_t *guest)
{
    static const Nv2aRawBackend back = { vk_clear, vk_draw, vk_flip };
    VkApplicationInfo app = { VK_STRUCTURE_TYPE_APPLICATION_INFO };
    VkInstanceCreateInfo ic = { VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO };
    VkDeviceQueueCreateInfo qc = { VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO };
    VkDeviceCreateInfo dc = { VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO };
    VkPhysicalDeviceVulkan13Features f13 = { VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_3_FEATURES };
    VkPhysicalDeviceFeatures2 f2 = { VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2 }, have = { VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2 };
    static const char *validation[] = { "VK_LAYER_KHRONOS_validation" };
    PFN_vkCreateInstance create;
    float prio = 1;
    uint32_t i, k;
#ifdef _WIN32
    HMODULE lib = LoadLibraryA("vulkan-1.dll");
    if (!lib) return 0;
    vkGetInstanceProcAddr_ = (PFN_vkGetInstanceProcAddr)(void *)GetProcAddress(lib, "vkGetInstanceProcAddr");
#else
    void *lib = dlopen("libvulkan.so.1", RTLD_NOW | RTLD_LOCAL);
    if (!lib) return 0;
    vkGetInstanceProcAddr_ = (PFN_vkGetInstanceProcAddr)dlsym(lib, "vkGetInstanceProcAddr");
#endif
    if (!vkGetInstanceProcAddr_) return 0;
    s_guest = guest;
    s_linear = getenv("NV2A_VK_LINEAR_COLOUR") != NULL;
    s_cull = getenv("NV2A_VK_CULL") != NULL;
    create = (PFN_vkCreateInstance)vkGetInstanceProcAddr_(NULL, "vkCreateInstance");
    app.apiVersion = VK_API_VERSION_1_3;
    ic.pApplicationInfo = &app;
    if (getenv("NV2A_VK_VALIDATE")) { ic.enabledLayerCount = 1; ic.ppEnabledLayerNames = validation; }
    if (!create || create(&ic, NULL, &s_inst) != VK_SUCCESS) return 0;
#define LOAD_I(f) if (!(f = (PFN_##f)vkGetInstanceProcAddr_(s_inst, #f))) return 0;
#define LOAD_D(f) if (!(f = (PFN_##f)vkGetDeviceProcAddr(s_dev, #f))) { fprintf(stderr, "[NV2A-VK] no %s\n", #f); return 0; }
    VK_FUNCS_I(LOAD_I)
    if (!pick_device()) { vkDestroyInstance(s_inst, NULL); return 0; }
    vkGetPhysicalDeviceMemoryProperties(s_phys, &s_mem);
    vkGetPhysicalDeviceFeatures2(s_phys, &have);
    s_bc = have.features.textureCompressionBC != 0;
    f2.features.shaderClipDistance = VK_TRUE;
    f2.features.depthClamp = VK_TRUE;
    f2.features.textureCompressionBC = have.features.textureCompressionBC;
    f13.dynamicRendering = VK_TRUE;
    f2.pNext = &f13;
    qc.queueFamilyIndex = s_family;
    qc.queueCount = 1;
    qc.pQueuePriorities = &prio;
    dc.pNext = &f2;
    dc.queueCreateInfoCount = 1;
    dc.pQueueCreateInfos = &qc;
    if (vkCreateDevice(s_phys, &dc, NULL, &s_dev) != VK_SUCCESS) return 0;
    VK_FUNCS_D(LOAD_D)
    vkGetDeviceQueue(s_dev, s_family, 0, &s_queue);
    {
        VkFormatProperties p;
        vkGetPhysicalDeviceFormatProperties(s_phys, VK_FORMAT_D24_UNORM_S8_UINT, &p);
        s_depth_fmt = p.optimalTilingFeatures & VK_FORMAT_FEATURE_DEPTH_STENCIL_ATTACHMENT_BIT ? VK_FORMAT_D24_UNORM_S8_UINT : VK_FORMAT_D32_SFLOAT_S8_UINT;
    }
    {
        VkDescriptorSetLayoutBinding b[5];
        VkDescriptorSetLayoutCreateInfo lc = { VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO };
        VkPipelineLayoutCreateInfo pc = { VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO };
        VkDescriptorSetLayout l[2];
        VkQueryPoolCreateInfo qi = { VK_STRUCTURE_TYPE_QUERY_POOL_CREATE_INFO };
        VkCommandPoolCreateInfo cp = { VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO };
        VkCommandPool pool;
        memset(b, 0, sizeof b);
        for (i = 0; i < 5; i++) {
            b[i].binding = i;
            b[i].descriptorCount = 1;
            b[i].descriptorType = i ? VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER_DYNAMIC : VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
            b[i].stageFlags = i == 4 ? VK_SHADER_STAGE_FRAGMENT_BIT : VK_SHADER_STAGE_VERTEX_BIT;
        }
        lc.bindingCount = 5;
        lc.pBindings = b;
        CHECK(vkCreateDescriptorSetLayout(s_dev, &lc, NULL, &s_l0));
        for (i = 0; i < 2; i++) {
            b[i].descriptorCount = 4;
            b[i].descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
            b[i].stageFlags = VK_SHADER_STAGE_FRAGMENT_BIT;
        }
        lc.bindingCount = 2;
        CHECK(vkCreateDescriptorSetLayout(s_dev, &lc, NULL, &s_l1));
        l[0] = s_l0; l[1] = s_l1;
        pc.setLayoutCount = 2;
        pc.pSetLayouts = l;
        CHECK(vkCreatePipelineLayout(s_dev, &pc, NULL, &s_layout));
        qi.queryType = VK_QUERY_TYPE_TIMESTAMP;
        qi.queryCount = FRAMES * 2;
        CHECK(vkCreateQueryPool(s_dev, &qi, NULL, &s_query));
        cp.flags = VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT;
        cp.queueFamilyIndex = s_family;
        CHECK(vkCreateCommandPool(s_dev, &cp, NULL, &pool));
        for (k = 0; k < FRAMES; k++) {
            VkCommandBufferAllocateInfo ca = { VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO };
            VkFenceCreateInfo fc = { VK_STRUCTURE_TYPE_FENCE_CREATE_INFO };
            VkDescriptorPoolSize ps[3] = { { VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1 }, { VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER_DYNAMIC, 4 },
                                           { VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, MAX_SETS * 8 } };
            VkDescriptorPoolCreateInfo dp = { VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO };
            VkCommandBuffer c[2];
            ca.commandPool = pool;
            ca.commandBufferCount = 2;
            CHECK(vkAllocateCommandBuffers(s_dev, &ca, c));
            s_fr[k].cmd = c[0]; s_fr[k].up = c[1];
            CHECK(vkCreateFence(s_dev, &fc, NULL, &s_fr[k].fence));
            dp.maxSets = MAX_SETS + 1;
            dp.poolSizeCount = 3;
            dp.pPoolSizes = ps;
            CHECK(vkCreateDescriptorPool(s_dev, &dp, NULL, &s_fr[k].pool));
            make_buffer(&s_fr[k].ring, RING_BYTES, VK_BUFFER_USAGE_STORAGE_BUFFER_BIT | VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT
                        | VK_BUFFER_USAGE_INDEX_BUFFER_BIT | VK_BUFFER_USAGE_TRANSFER_SRC_BIT, 0);
        }
    }
    make_buffer(&s_read, 8u << 20, VK_BUFFER_USAGE_TRANSFER_DST_BIT, 1);
    s_late = getenv("NV2A_VK_LATE") != NULL;
    for (k = 0; k < FRAMES && s_late; k++) make_buffer(&s_back[k].b, 8u << 20, VK_BUFFER_USAGE_TRANSFER_DST_BIT, 1);
    s_vs = module_of(nv2a_vert, sizeof nv2a_vert);
    s_fs = module_of(nv2a_frag, sizeof nv2a_frag);
    if (s_failed) return 0;
    frame_begin();
    { /* white stand-ins for stages without a texture, and the plain sampler */
        Nv2aRawTexture t;
        uint32_t at = ring(6 * 4, 16);
        memset(s_f->ring.map + at, 0xFF, 24);
        make_image(&s_white2, 1, 1, VK_FORMAT_B8G8R8A8_UNORM, VK_IMAGE_USAGE_SAMPLED_BIT, 0);
        make_image(&s_whiteC, 1, 1, VK_FORMAT_B8G8R8A8_UNORM, VK_IMAGE_USAGE_SAMPLED_BIT, 1);
        copy_in(s_white2.img, at, 1, 1, 0, 1, 4, s_f->up);
        copy_in(s_whiteC.img, at, 1, 1, 0, 6, 4, s_f->up);
        memset(&t, 0, sizeof t);
        t.addr_u = t.addr_v = 3;
        sampler_for(&t);
    }
    if (s_failed) return 0;
    fprintf(stderr, "[NV2A-VK] %s, Vulkan %u.%u, depth %s, BC textures %s\n", s_props.deviceName, VK_API_VERSION_MAJOR(s_props.apiVersion),
            VK_API_VERSION_MINOR(s_props.apiVersion), s_depth_fmt == VK_FORMAT_D24_UNORM_S8_UINT ? "24+8" : "32F+8", s_bc ? "yes" : "no");
    nv2a_raw_backend_register(&back);
    return 1;
}

void nv2a_vk_write_back(int on) { s_write_back = on; }

void nv2a_vk_report(void)
{
    double f = s_frame ? (double)s_frame : 1;
    uint32_t i;
    printf("  gpu frame time: mean %.3f ms, best %.3f ms (%llu frames timed)%s\n", s_st.frames ? s_st.gpu_ms / s_st.frames : 0, s_st.gpu_best,
           (unsigned long long)s_st.frames, s_failed ? "; SOMETHING FAILED, see the log" : "");
    printf("  a frame: %.0f draws, %.1f passes, %.0f KB of vertices, %.1f texture sets, %.0f textures checked (%.1f MB)\n", s_st.draws / f, s_st.passes / f,
           s_st.vtx_bytes / f / 1024, s_st.sets / f, s_st.tex_checked / f, s_st.tex_bytes / f / 1048576);
    printf("  in all: %llu textures made, %llu pipelines, %llu surfaces used as textures, %llu self-copies, %llu batches skipped, %u surfaces, %u depth buffers",
           (unsigned long long)s_st.tex_made, (unsigned long long)s_st.pipes, (unsigned long long)s_st.surf_as_tex, (unsigned long long)s_st.snaps,
           (unsigned long long)s_st.skipped, s_nsurf, s_ndepth);
    for (i = 0; i < s_st.nbad; i++) printf("%s0x%02X", i ? ", " : "\n  texture formats not read: ", s_st.bad_fmt[i]);
    printf("\n");
}
