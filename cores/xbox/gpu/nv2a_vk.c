/* SPDX-License-Identifier: MIT (cores/xbox/LICENSE) */
/* See nv2a_vk.h. One command buffer per frame, one ring of memory per frame for vertices, indices
 * and constants, every image in VK_IMAGE_LAYOUT_GENERAL. A timeline semaphore counts the frames.
 * Finished pictures are copied to memory by the graphics card and shown by a small thread of this
 * file (show_thread), so the thread that walks the pushbuffer, and with it the game, never waits
 * for the graphics card. Whatever fails, at the start or while a game runs, hands the drawing back
 * to xboxrecomp's software rasteriser (fail_over). */
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#define VK_NO_PROTOTYPES
#include <vulkan/vulkan_core.h>
#ifdef _WIN32
#include <windows.h>
#else
#include <dlfcn.h>
#include <pthread.h>
#include <time.h>
#endif
#include "nv2a_backend.h"
#include "../d3d/d3d8_swizzle.h"
#include "nv2a_vk.h"
#include "shaders/nv2a_vert.h"   /* made from nv2a.vert / nv2a.frag by shaders/build_shaders.sh */
#include "shaders/nv2a_frag.h"

void xbox_FramebufferWindowPresent(uint32_t fb_va, uint32_t pitch);
uint64_t xbox_HostNowNs(void);

#define VK_FUNCS_I(X) X(vkDestroyInstance) X(vkEnumeratePhysicalDevices) X(vkGetPhysicalDeviceProperties) \
    X(vkGetPhysicalDeviceQueueFamilyProperties) X(vkGetPhysicalDeviceMemoryProperties) X(vkGetPhysicalDeviceFormatProperties) \
    X(vkGetPhysicalDeviceFeatures2) X(vkCreateDevice) X(vkGetDeviceProcAddr)
#define VK_FUNCS_D(X) X(vkGetDeviceQueue) X(vkCreateCommandPool) X(vkAllocateCommandBuffers) X(vkBeginCommandBuffer) \
    X(vkEndCommandBuffer) X(vkQueueSubmit) X(vkCreateSemaphore) X(vkWaitSemaphores) X(vkFreeMemory) \
    X(vkCreateBuffer) X(vkGetBufferMemoryRequirements) X(vkAllocateMemory) X(vkBindBufferMemory) X(vkMapMemory) \
    X(vkCreateImage) X(vkDestroyImage) X(vkDestroyImageView) X(vkCmdBeginQuery) X(vkCmdEndQuery) X(vkGetImageMemoryRequirements) X(vkBindImageMemory) X(vkCreateImageView) X(vkCreateSampler) \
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
#define MAX_COUNTS 1024
#define MAX_TEX 8192
#define DRAW_BYTES (12u << 20)        /* the most one batch's vertices, indices and constants take in the ring */
#define SURFACE_BYTES (16u << 20)
#define ALIGN(x, a) (((x) + (a) - 1) & ~((uint32_t)(a) - 1))
#define CHECK(e) do { VkResult r_ = (e); if (r_ != VK_SUCCESS) { fprintf(stderr, "[NV2A-VK] %s: %d (line %d)\n", #e, (int)r_, __LINE__); s_failed = 1; } } while (0)

typedef struct { VkBuffer buf; uint8_t *map; } Buffer;
typedef struct {
    VkCommandBuffer cmd, up;          /* up: this frame's uploads, submitted first */
    uint64_t value;                   /* the semaphore's when this frame is done */
    VkDescriptorPool pool;
    VkDescriptorSet set0;
    Buffer ring;
    uint32_t at, nset;
    int submitted;
    struct { uint64_t key; VkDescriptorSet set; } sets[MAX_SETS];
} Frame;
/* opaque: the same image with alpha read as 1 (a surface read through a texture format without
 * alpha: Sonic Riders copies its picture that way for its speed blur) */
typedef struct { VkImage img; VkImageView view, opaque; uint32_t w, h, levels; VkFormat fmt; uint32_t block; VkDeviceSize at, size; } Image;
/* known: a hash of what guest memory held there when it last agreed with the image, or was written
 * by this file (known_ok). If it differs at a frame's first use, the game's processor wrote there:
 * a loading picture, or the memory now holds something else. shown: the finished picture is written
 * back there; its whole memory is compared, a sample of the others'. coming: pictures of it
 * that show_thread has still to write. */
typedef struct { uint32_t va, bpp, pitch, frame; int swizzled, written, shown, known_ok, coming; uint64_t known; Image im; } Surface;
typedef struct { uint32_t va, frame; int fresh; Image im; } Depth;
typedef struct { Nv2aRawTexture t; uint64_t hash; uint32_t frame, next; Image im; } Tex;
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
    uint32_t fin[4], alpha[4], clip[4], border[4], dot[4];
    float dot_scale[4][4];
} PixelBlock;

static uint8_t *s_guest;
static volatile int s_failed;
static int s_over, s_linear, s_cull, s_no_mips, s_write_back, s_bc, s_exact_counts, s_big_points, s_force_linear;
static float s_aniso;
static uint32_t s_fail_at, s_said;
static uint32_t s_patience = 1;        /* times 5 seconds until a wait counts as failed; more when Vulkan runs on the processor */
static int s_clock;                    /* the card can tell the time (frame times, for the statistics) */
static const char *s_why = "";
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
static VkQueryPool s_query, s_counts;
static VkSemaphore s_done;           /* a timeline: the value is the number of frames done */
static uint64_t s_value;
static VkFormat s_depth_fmt;
static Frame s_fr[FRAMES], *s_f;
static uint32_t s_frame;
static Surface s_surf[64];
static Depth s_depth[16];
static Tex s_tex[MAX_TEX];
static uint32_t s_tex_head[4096];      /* index + 1 of a chain's first entry */
static uint32_t s_nsurf, s_ndepth, s_ntex, s_npipe;
static Pipe s_pipe[512];
static Image s_white2, s_whiteC, s_snap;
static struct { uint64_t key; VkSampler s; } s_samp[1024];
static uint32_t s_nsamp;
static Buffer s_read;
/* finished pictures on their way to the window (show_thread): added at s_in, shown at s_out */
static struct { Buffer b; uint64_t value, at; uint32_t va, pitch, w, h, bpp; } s_back[FRAMES];
static uint32_t s_in, s_out;           /* under the lock, like every surface's known, known_ok */
/* images no longer used, kept until the frames that may read them are done */
static struct { Image im; uint32_t frame; } *s_old;
static uint32_t s_nold, s_capold;
/* visibility tests: this frame's queries, the first that counts, the pixels of the frames before */
static uint32_t s_nq, s_q0;
static uint64_t s_count;
/* the open pass */
static int s_open;
static Surface *s_c;
static Depth *s_z;
/* what the last batch uploaded, reused while the revision stands */
static uint32_t s_prog_rev, s_const_rev, s_prog_at, s_const_at, s_inputs, s_inputs_rev, s_inputs_slot;
static struct {
    uint64_t frames, draws, passes, tex_made, tex_updated, tex_freed, surf_updated, surf_dropped, surf_kept, waited, tex_checked, tex_bytes, pipes, snaps, surf_as_tex, skipped, vtx_bytes, sets;
    double gpu_ms, gpu_best;
    uint32_t bad_fmt[16], nbad;
} s_st;

/* ---------------------------------------------------------------- the lock */
#ifdef _WIN32
static SRWLOCK s_lk = SRWLOCK_INIT;
static CONDITION_VARIABLE s_cv = CONDITION_VARIABLE_INIT;
static void lock(void) { AcquireSRWLockExclusive(&s_lk); }
static void unlock(void) { ReleaseSRWLockExclusive(&s_lk); }
static void wake(void) { WakeAllConditionVariable(&s_cv); }
static int wait_5s(void) { return SleepConditionVariableSRW(&s_cv, &s_lk, 5000, 0) != 0; }
#else
static pthread_mutex_t s_lk = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t s_cv = PTHREAD_COND_INITIALIZER;
static void lock(void) { pthread_mutex_lock(&s_lk); }
static void unlock(void) { pthread_mutex_unlock(&s_lk); }
static void wake(void) { pthread_cond_broadcast(&s_cv); }
static int wait_5s(void)
{
    struct timespec t;
    clock_gettime(CLOCK_REALTIME, &t);
    t.tv_sec += 5;
    return pthread_cond_timedwait(&s_cv, &s_lk, &t) == 0;
}
#endif

/* Said once per kind and run: what a game asks for that is not drawn */
static void say(uint32_t kind, const char *what)
{
    if (s_said >> kind & 1) return;
    s_said |= 1u << kind;
    fprintf(stderr, "[NV2A-VK] not drawn right: this game uses %s, which the graphics-card renderer doesn't know yet\n", what);
}

/* Until the graphics card is done with the frame of that value. 0: it failed or hangs */
static int wait_value(uint64_t v)
{
    VkSemaphoreWaitInfo w = { VK_STRUCTURE_TYPE_SEMAPHORE_WAIT_INFO };
    VkResult r;
    w.semaphoreCount = 1;
    w.pSemaphores = &s_done;
    w.pValues = &v;
    r = vkWaitSemaphores(s_dev, &w, s_patience * 5000000000ull);
    if (r == VK_SUCCESS) return 1;
    if (!s_failed) fprintf(stderr, "[NV2A-VK] waiting for the graphics card: %d\n", (int)r);
    s_failed = 1;
    return 0;
}

/* ---------------------------------------------------------------- memory */
static uint32_t mem_type(uint32_t bits, VkMemoryPropertyFlags want)
{
    uint32_t i;
    for (i = 0; i < s_mem.memoryTypeCount; i++)
        if ((bits >> i & 1) && (s_mem.memoryTypes[i].propertyFlags & want) == want) return i;
    return ~0u;
}

/* Images share blocks of 64 MB; a block's free parts are its holes, joined again when freed */
#define MAX_HOLES 512
typedef struct { VkDeviceMemory m; uint32_t type, nhole; struct { VkDeviceSize at, size; } hole[MAX_HOLES]; } Block;
static Block *s_block[128];
static uint32_t s_nblock;

static int take(Block *b, VkDeviceSize size, VkDeviceSize align, VkDeviceSize *out)
{
    uint32_t i;
    for (i = 0; i < b->nhole; i++) {
        VkDeviceSize from = b->hole[i].at, end = from + b->hole[i].size, at = (from + align - 1) & ~(align - 1);
        if (at + size > end) continue;
        if (at > from && at + size < end) { /* a hole on both sides */
            if (b->nhole == MAX_HOLES) continue;
            b->hole[b->nhole].at = at + size;
            b->hole[b->nhole++].size = end - at - size;
            b->hole[i].size = at - from;
        } else if (at > from) b->hole[i].size = at - from;
        else if (at + size < end) { b->hole[i].at = at + size; b->hole[i].size = end - at - size; }
        else b->hole[i] = b->hole[--b->nhole];
        *out = at;
        return 1;
    }
    return 0;
}

static void give_back(Block *b, VkDeviceSize at, VkDeviceSize size)
{
    uint32_t i;
    for (i = 0; i < b->nhole;) {
        if (b->hole[i].at + b->hole[i].size == at) { at = b->hole[i].at; size += b->hole[i].size; }
        else if (at + size == b->hole[i].at) size += b->hole[i].size;
        else { i++; continue; }
        b->hole[i] = b->hole[--b->nhole];
        i = 0;
    }
    if (b->nhole < MAX_HOLES) { b->hole[b->nhole].at = at; b->hole[b->nhole++].size = size; } /* (else lost until the end) */
}

static void image_memory(Image *im)
{
    VkMemoryRequirements r;
    uint32_t t, i;
    vkGetImageMemoryRequirements(s_dev, im->img, &r);
    t = mem_type(r.memoryTypeBits, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT);
    if (t >= 32) { s_failed = 1; return; }
    for (i = 0; i < s_nblock; i++)
        if (s_block[i]->type == t && take(s_block[i], r.size, r.alignment, &im->at)) break;
    if (i == s_nblock) {
        VkMemoryAllocateInfo a = { VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO };
        Block *b = i < 128 ? (Block *)calloc(1, sizeof *b) : NULL;
        if (!b) { fprintf(stderr, "[NV2A-VK] out of memory blocks\n"); s_failed = 1; return; }
        a.memoryTypeIndex = t;
        a.allocationSize = r.size > (64u << 20) ? r.size : (64u << 20);
        CHECK(vkAllocateMemory(s_dev, &a, NULL, &b->m));
        if (s_failed) { free(b); return; }
        b->type = t;
        b->nhole = 1;
        b->hole[0].size = a.allocationSize;
        s_block[s_nblock++] = b;
        take(b, r.size, r.alignment, &im->at);
    }
    im->block = i;
    im->size = r.size;
    CHECK(vkBindImageMemory(s_dev, im->img, s_block[i]->m, im->at));
}

/* The image goes when no frame can still read it; *im is empty at once */
static void retire(Image *im)
{
    if (im->img) {
        if (s_nold == s_capold) {
            void *p = realloc(s_old, (s_capold + 256) * sizeof *s_old);
            if (!p) { s_failed = 1; return; }
            s_old = p;
            s_capold += 256;
        }
        s_old[s_nold].im = *im;
        s_old[s_nold++].frame = s_frame;
    }
    memset(im, 0, sizeof *im);
}

static void free_retired(void)
{
    uint32_t i;
    for (i = 0; i < s_nold;) {
        Image *im = &s_old[i].im;
        if (s_old[i].frame + FRAMES > s_frame) { i++; continue; }
        if (im->view) vkDestroyImageView(s_dev, im->view, NULL);
        if (im->opaque) vkDestroyImageView(s_dev, im->opaque, NULL);
        vkDestroyImage(s_dev, im->img, NULL);
        if (im->size) give_back(s_block[im->block], im->at, im->size);
        s_old[i] = s_old[--s_nold];
    }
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

/* (what *im held before is retired) */
static void make_image(Image *im, uint32_t w, uint32_t h, uint32_t levels, VkFormat fmt, VkImageUsageFlags usage, int cube)
{
    VkImageCreateInfo ci = { VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO };
    VkImageViewCreateInfo vi = { VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO };
    VkImageMemoryBarrier b = { VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER };
    retire(im);
    ci.flags = cube ? VK_IMAGE_CREATE_CUBE_COMPATIBLE_BIT : 0;
    ci.imageType = VK_IMAGE_TYPE_2D;
    ci.format = fmt;
    ci.extent.width = w; ci.extent.height = h; ci.extent.depth = 1;
    ci.mipLevels = levels;
    ci.arrayLayers = cube ? 6 : 1;
    ci.samples = VK_SAMPLE_COUNT_1_BIT;
    ci.usage = usage | VK_IMAGE_USAGE_TRANSFER_DST_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT;
    CHECK(vkCreateImage(s_dev, &ci, NULL, &im->img));
    if (s_failed) return;
    image_memory(im);
    if (s_failed) return;
    vi.image = im->img;
    vi.viewType = cube ? VK_IMAGE_VIEW_TYPE_CUBE : VK_IMAGE_VIEW_TYPE_2D;
    vi.format = fmt;
    vi.subresourceRange.aspectMask = aspect_of(fmt);
    vi.subresourceRange.levelCount = levels;
    vi.subresourceRange.layerCount = ci.arrayLayers;
    CHECK(vkCreateImageView(s_dev, &vi, NULL, &im->view));
    if ((fmt == VK_FORMAT_B8G8R8A8_UNORM || fmt == VK_FORMAT_A1R5G5B5_UNORM_PACK16) && !cube) {
        vi.components.a = VK_COMPONENT_SWIZZLE_ONE;
        CHECK(vkCreateImageView(s_dev, &vi, NULL, &im->opaque));
    }
    b.newLayout = VK_IMAGE_LAYOUT_GENERAL;
    b.dstAccessMask = VK_ACCESS_MEMORY_READ_BIT | VK_ACCESS_MEMORY_WRITE_BIT;
    b.srcQueueFamilyIndex = b.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    b.image = im->img;
    b.subresourceRange = vi.subresourceRange;
    vkCmdPipelineBarrier(s_f->up, VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, 0, 0, NULL, 0, NULL, 1, &b);
    im->w = w; im->h = h; im->levels = levels; im->fmt = fmt;
}

/* room in this frame's ring (a frame that needs more is submitted in parts: room_for_a_draw) */
static void frame_submit(int wait);
static uint32_t ring(uint32_t bytes, uint32_t align)
{
    uint32_t at = ALIGN(s_f->at, align);
    if ((uint64_t)at + bytes > RING_BYTES) {
        fprintf(stderr, "[NV2A-VK] a frame filled its ring\n");
        s_failed = 1;
        at = 0;
    }
    s_f->at = at + bytes;
    return at;
}

/* Is there room for that much, and `keep` after it? What a game sends can ask for anything: ask before ring() */
static int fits(uint64_t bytes, uint32_t keep) { return s_f->at + 256 + bytes + keep <= RING_BYTES; }

/* ---------------------------------------------------------------- frames */
static void forget_textures(uint32_t frames);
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
        if (!wait_value(s_f->value)) return;
        if (s_clock && vkGetQueryPoolResults(s_dev, s_query, k * 2, 2, sizeof q, q, 8, VK_QUERY_RESULT_64_BIT) == VK_SUCCESS) {
            double ms = (double)(q[1] - q[0]) * s_props.limits.timestampPeriod / 1e6;
            s_st.gpu_ms += ms;
            if (!s_st.gpu_best || ms < s_st.gpu_best) s_st.gpu_best = ms;
            s_st.frames++;
        }
        s_f->submitted = 0;
    }
    free_retired();
    if (s_frame % 256 == 0) forget_textures(600);
    CHECK(vkResetDescriptorPool(s_dev, s_f->pool, 0));
    memset(s_f->sets, 0, sizeof s_f->sets);
    s_f->at = s_f->nset = 0;
    s_nq = s_q0 = 0;
    bi.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
    CHECK(vkBeginCommandBuffer(s_f->cmd, &bi));
    CHECK(vkBeginCommandBuffer(s_f->up, &bi));
    vkCmdResetQueryPool(s_f->up, s_query, k * 2, 2);
    vkCmdResetQueryPool(s_f->up, s_counts, k * MAX_COUNTS, MAX_COUNTS);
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
    VkTimelineSemaphoreSubmitInfo ti = { VK_STRUCTURE_TYPE_TIMELINE_SEMAPHORE_SUBMIT_INFO };
    VkCommandBuffer c[2];
    uint32_t k = s_frame % FRAMES;
    pass_end();
    barrier(s_f->up);
    vkCmdWriteTimestamp(s_f->cmd, VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT, s_query, k * 2 + 1);
    CHECK(vkEndCommandBuffer(s_f->up));
    CHECK(vkEndCommandBuffer(s_f->cmd));
    if (s_failed) return;
    c[0] = s_f->up; c[1] = s_f->cmd;
    s_f->value = ++s_value;
    ti.signalSemaphoreValueCount = 1;
    ti.pSignalSemaphoreValues = &s_f->value;
    si.pNext = &ti;
    si.commandBufferCount = 2;
    si.pCommandBuffers = c;
    si.signalSemaphoreCount = 1;
    si.pSignalSemaphores = &s_done;
    CHECK(vkQueueSubmit(s_queue, 1, &si, VK_NULL_HANDLE));
    if (s_failed) return;
    s_f->submitted = 1;
    if (wait || s_nq > s_q0) {
        s_st.waited++;
        if (!wait_value(s_f->value)) return;
    }
    if (s_nq > s_q0) { /* the pixels a running visibility test has counted so far */
        uint64_t n[MAX_COUNTS];
        uint32_t i;
        CHECK(vkGetQueryPoolResults(s_dev, s_counts, k * MAX_COUNTS + s_q0, s_nq - s_q0, (s_nq - s_q0) * 8, n, 8, VK_QUERY_RESULT_64_BIT | VK_QUERY_RESULT_WAIT_BIT));
        for (i = 0; i < s_nq - s_q0 && !s_failed; i++) s_count += n[i];
    }
    s_frame++;
    frame_begin();
}

/* Before a draw: a frame about to outgrow its memory, its descriptor sets or its counts goes on in a new one */
static void room_for_a_draw(void)
{
    if (s_f->at > RING_BYTES / 4 || s_f->nset + 8 > MAX_SETS || s_nq + 8 > MAX_COUNTS) frame_submit(0);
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

static uint64_t hash_bytes(const uint8_t *p, size_t n);
static Surface *surface_at(uint32_t va)
{
    uint32_t i;
    for (i = 0; i < s_nsurf && va; i++)
        if (s_surf[i].va == va) return &s_surf[i];
    return NULL;
}

/* What guest memory holds where s lies: all of it, or for one never shown 64 bytes of every 4 KB */
static uint64_t guest_hash(const Surface *s)
{
    const uint8_t *p = s_guest + s->va;
    size_t n = (size_t)s->im.w * s->im.h * s->bpp, i;
    uint64_t h = 0;
    if (s->shown) return hash_bytes(p, n);
    for (i = 0; i + 64 <= n; i += 4096) h = h * 31 + hash_bytes(p + i, 64);
    return h;
}

static void copy_guest_in(Surface *s)
{
    uint32_t n = s->im.w * s->im.h * s->bpp, at;
    if (!fits(n, DRAW_BYTES)) { say(4, "more pictures from its processor in one batch than there is room for"); return; }
    at = ring(n, 16);
    if (s_failed) return;
    memcpy(s_f->ring.map + at, s_guest + s->va, n);
    barrier(s_f->up);
    copy_in(s->im.img, at, s->im.w, s->im.h, s->im.w, 1, 0, s_f->up);
    barrier(s_f->up);
}

/* At a frame's first use of s: has the game's processor written there? Then an ordinary surface takes
 * that picture. 0: a swizzled one, whose memory now holds something else. */
static int surface_check(Surface *s)
{
    uint64_t h, known;
    int ok;
    if (s->frame == s_frame) return 1;
    s->frame = s_frame;
    lock();
    ok = s->known_ok;
    known = s->known;
    unlock();
    if (!ok) return 1; /* (its picture is still on its way to guest memory) */
    h = guest_hash(s);
    if (h == known) return 1;
    lock();
    s->known = h;
    unlock();
    if (s->swizzled) return 0;
    copy_guest_in(s);
    s_st.surf_updated++;
    return 1;
}

static Surface *surface_for(const Nv2aRawTarget *t)
{
    Surface *s = surface_at(t->surface.color_va);
    Image old;     /* a re-created surface's old image: what the graphics card drew there (retired, alive FRAMES frames) */
    Image nim;     /* its new image, made outside the lock and put in under it (show_thread reads s->im) */
    uint32_t coming = 0, keep = 0;
    int swz = ((t->format >> 8) & 0xF) == 2;
    uint32_t bpp = t->surface.bytes_per_pixel, w, h, i;
    int five = bpp == 2 && ((t->format & 0xF) == 1 || (t->format & 0xF) == 2); /* X1R5G5B5 */
    VkFormat f = five ? VK_FORMAT_A1R5G5B5_UNORM_PACK16 : bpp == 2 ? VK_FORMAT_R5G6B5_UNORM_PACK16 : VK_FORMAT_B8G8R8A8_UNORM;
    if (bpp != 2 && bpp != 4) { say(0, "a surface that isn't 16 or 32 bits deep"); return NULL; }
    w = swz ? 1u << ((t->format >> 16) & 0xF) : t->surface.pitch / bpp;
    h = swz ? 1u << ((t->format >> 24) & 0xF) : t->clip_y + t->surface.height;
    if (!swz && h < 480 && w >= 640 && nv2a_guest_span_ok(t->surface.color_va, (uint64_t)w * 480 * bpp)) h = 480;
    if (!w || !h || w > 4096 || h > 4096 || w * h * bpp > SURFACE_BYTES || !nv2a_guest_span_ok(t->surface.color_va, w * h * bpp)) return NULL;
    if (s && s->im.w == w && s->im.h >= h && s->im.fmt == f && s->swizzled == swz) { surface_check(s); return s; }
    pass_end();
    lock();
    memset(&old, 0, sizeof old);
    if (s) coming = s->coming; /* (same address: its pictures on their way to guest memory still land there) */
    if (s && !s->swizzled && !swz && s->im.fmt == f && s->pitch == t->surface.pitch) { /* the same render target, only taller: keep its picture */
        old = s->im;
        keep = 1;
    }
    if (!s) {
        for (i = 0; i < s_nsurf && s_surf[i].va; i++) {}
        if (i == s_nsurf && s_nsurf < 64) s_nsurf++;
        else if (i == s_nsurf) { /* the one used longest ago */
            uint32_t k;
            for (i = 0, k = 1; k < 64; k++) if (s_surf[k].frame < s_surf[i].frame) i = k;
        }
        s = &s_surf[i];
    }
    s->va = t->surface.color_va;
    s->bpp = bpp; s->pitch = t->surface.pitch; s->swizzled = swz;
    s->known_ok = s->shown = 0;
    s->coming = coming; /* (a picture of it still on its way to guest memory: show_thread hashes it when it lands) */
    s->frame = s_frame;
    unlock();
    memset(&nim, 0, sizeof nim);
    make_image(&nim, w, h, 1, f, VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_SAMPLED_BIT, 0);
    if (s_failed) return NULL;
    lock();        /* (a write-back landing now hashes guest memory by s->im's size: never a half-written one) */
    {
        Image was = s->im;
        s->im = nim;
        unlock();
        retire(&was);
    }
    if (!swz) copy_guest_in(s); /* what the game (or a movie) put there before (runs first: in the upload buffer) */
    if (keep && old.img) { /* then, after everything already drawn into the old image, its picture on top */
        VkImageCopy c;
        memset(&c, 0, sizeof c);
        c.srcSubresource.aspectMask = c.dstSubresource.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
        c.srcSubresource.layerCount = c.dstSubresource.layerCount = 1;
        c.extent.width = old.w < w ? old.w : w;
        c.extent.height = old.h < h ? old.h : h;
        c.extent.depth = 1;
        barrier(s_f->cmd);
        vkCmdCopyImage(s_f->cmd, old.img, VK_IMAGE_LAYOUT_GENERAL, s->im.img, VK_IMAGE_LAYOUT_GENERAL, 1, &c);
        barrier(s_f->cmd);
        s_st.surf_kept++;
    }
    lock();
    if (!s->coming) {
        s->known = guest_hash(s);
        s->known_ok = 1;
    }
    unlock();
    s->written = 1;
    return s;
}

static Depth *depth_for(uint32_t va, uint32_t w, uint32_t h)
{
    uint32_t i, k;
    Depth *z = NULL;
    if (!va) return NULL;
    for (i = 0; i < s_ndepth && !z; i++)
        if (s_depth[i].va == va) z = &s_depth[i];
    if (w < 1280) w = 1280;
    if (h < 1024) h = 1024;
    if (z && z->im.w >= w && z->im.h >= h) { z->frame = s_frame; return z; }
    pass_end();
    if (!z && s_ndepth < 16) z = &s_depth[s_ndepth++];
    if (!z)
        for (z = &s_depth[0], k = 1; k < 16; k++) if (s_depth[k].frame < z->frame) z = &s_depth[k];
    z->va = va;
    z->frame = s_frame;
    z->fresh = 1;
    make_image(&z->im, w, h, 1, s_depth_fmt, VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT, 0);
    return s_failed ? NULL : z;
}

static int pass_begin(const Nv2aRawTarget *t)
{
    Surface *c = surface_for(t);
    Depth *z = c ? depth_for(t->state.zeta_va, c->im.w, c->im.h) : NULL;
    VkRenderingAttachmentInfo ca = { VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO }, za;
    VkRenderingInfo ri = { VK_STRUCTURE_TYPE_RENDERING_INFO };
    VkViewport v;
    if (!c || s_failed) return 0;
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

/* The bytes of level lv of one face */
static uint32_t level_bytes(const Nv2aRawTexture *t, uint32_t lv)
{
    uint32_t bb = d3d8_format_dxt_block_bytes(t->color), w = t->width >> lv, h = t->height >> lv;
    if (!w) w = 1;
    if (!h) h = 1;
    if (bb) return ((w + 3) / 4) * ((h + 3) / 4) * bb;
    if (!d3d8_format_is_swizzled(t->color)) return lv ? 0 : t->pitch * t->height;
    /* (the last texel is the furthest; w * h of them only when both are powers of two, and a size sent after the format needn't be) */
    w = swizzle_offset(w - 1, h - 1, w, h) + 1;
    switch (t->color) {
    case 0x00: case 0x01: case 0x0B: case 0x19: return w;
    case 0x02: case 0x03: case 0x04: case 0x05: return w * 2;
    default: return w * 4;
    }
}

/* Levels to upload: more than one when the game samples with a mip filter (SET_TEXTURE_FILTER min 3 to 6) */
static uint32_t levels_of(const Nv2aRawTexture *t)
{
    uint32_t min = (t->filter >> 16) & 0xFF, n = 1, m = t->width > t->height ? t->width : t->height;
    if (s_no_mips || min < 3 || min > 6 || t->levels < 2) return 1;
    if (!d3d8_format_is_swizzled(t->color) && !d3d8_format_dxt_block_bytes(t->color)) return 1;
    while (m > 1) { m >>= 1; n++; }
    return n < t->levels ? n : t->levels;
}

static int decode(const Nv2aRawTexture *t, uint32_t offset, uint32_t w, uint32_t h, uint32_t *out)
{
    Nv2aTexture n;
    uint32_t x, y;
    if (t->color == 0x0B) { /* 8-bit palette indices */
        const uint8_t *p = s_guest + offset;
        const uint32_t *pal = (const uint32_t *)(s_guest + t->palette);
        if (!t->palette) return 0;
        for (y = 0; y < h; y++)
            for (x = 0; x < w; x++) out[y * w + x] = pal[p[swizzle_offset(x, y, w, h)]];
        return 1;
    }
    if (t->color >= 0x3A && t->color <= 0x3C) { /* swizzled A8B8G8R8, B8G8R8A8, R8G8B8A8: xboxrecomp reads none of them */
        const uint32_t *p = (const uint32_t *)(s_guest + offset);
        for (y = 0; y < h; y++)
            for (x = 0; x < w; x++) {
                uint32_t v = p[swizzle_offset(x, y, w, h)];
                if (t->color == 0x3A) v = (v & 0xFF00FF00u) | (v & 0xFF) << 16 | (v >> 16 & 0xFF);
                else if (t->color == 0x3B) v = v << 24 | (v >> 8 & 0xFF) << 16 | (v >> 16 & 0xFF) << 8 | v >> 24;
                else v = v << 24 | v >> 8;
                out[y * w + x] = v;
            }
        return 1;
    }
    memset(&n, 0, sizeof n);
    n.offset = offset;
    n.width = w; n.height = h; n.pitch = t->pitch; n.color = t->color;
    n.levels = 1;
    return nv2a_backend_decode_texture(&n, out);
}

/* Does all of the texture lie in the game's memory? *room: what its pixels take in the ring */
static int texture_ok(const Nv2aRawTexture *t, uint32_t faces, uint32_t levels, int bc, uint64_t *room)
{
    uint64_t in = 0, out = 0;
    uint32_t l;
    if (!t->width || !t->height || t->width > 4096 || t->height > 4096 || (t->cube && t->width != t->height)) return 0;
    for (l = 0; l < levels; l++) {
        uint32_t w = t->width >> l ? t->width >> l : 1, h = t->height >> l ? t->height >> l : 1, size = level_bytes(t, l);
        in += size;
        out += bc ? size : w * h * 4;
    }
    if (!d3d8_format_is_swizzled(t->color) && !d3d8_format_dxt_block_bytes(t->color)) { /* a row may be longer than the pitch says */
        uint32_t texel = t->color == 0x13 || t->color == 0x1F ? 1 : t->color == 0x10 || t->color == 0x11 || t->color == 0x1C || t->color == 0x1D
                         || t->color == 0x24 || t->color == 0x25 ? 2 : 4;
        uint64_t last = (uint64_t)t->pitch * (t->height - 1) + (uint64_t)t->width * texel;
        if (last > in) in = last;
    }
    *room = out * faces;
    return nv2a_guest_span_ok(t->offset, (uint64_t)(faces - 1) * t->face_stride + in)
        && (t->color != 0x0B || !t->palette || nv2a_guest_span_ok(t->palette, 1024));
}

static uint32_t chain_of(const Nv2aRawTexture *t)
{
    uint32_t h = (t->offset >> 7) * 0x9E3779B1u ^ t->color * 0x85EBCA6Bu ^ (t->width << 16 | t->height) * 0xC2B2AE35u ^ t->palette;
    return (h ^ h >> 15) & 4095;
}

/* Textures not used for that many frames are given up */
static void forget_textures(uint32_t frames)
{
    uint32_t i;
    for (i = 0; i < s_ntex;) {
        if (s_tex[i].frame + frames >= s_frame) { i++; continue; }
        retire(&s_tex[i].im);
        s_tex[i] = s_tex[--s_ntex];
        s_st.tex_freed++;
    }
    memset(s_tex_head, 0, sizeof s_tex_head);
    for (i = 0; i < s_ntex; i++) {
        uint32_t c = chain_of(&s_tex[i].t);
        s_tex[i].next = s_tex_head[c];
        s_tex_head[c] = i + 1;
    }
}

/* All faces and levels, through this frame's ring */
static int fill_texture(Tex *e, uint32_t faces, uint32_t levels, int bc)
{
    const Nv2aRawTexture *t = &e->t;
    VkBufferImageCopy r[6 * 13];
    uint32_t f, l, n = 0, total = 0, at, from;
    for (l = 0; l < levels; l++) {
        uint32_t w = t->width >> l ? t->width >> l : 1, h = t->height >> l ? t->height >> l : 1;
        total += bc ? level_bytes(t, l) : w * h * 4;
    }
    at = ring(total * faces, 16);
    if (s_failed) return 0;
    memset(r, 0, sizeof r);
    for (f = 0; f < faces; f++) {
        from = t->offset + f * t->face_stride;
        for (l = 0; l < levels; l++) {
            uint32_t w = t->width >> l ? t->width >> l : 1, h = t->height >> l ? t->height >> l : 1, size = level_bytes(t, l);
            if (bc) memcpy(s_f->ring.map + at, s_guest + from, size);
            else if (!decode(t, from, w, h, (uint32_t *)(s_f->ring.map + at))) return 0;
            r[n].bufferOffset = at;
            r[n].imageSubresource.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
            r[n].imageSubresource.mipLevel = l;
            r[n].imageSubresource.baseArrayLayer = f;
            r[n].imageSubresource.layerCount = 1;
            r[n].imageExtent.width = w; r[n].imageExtent.height = h; r[n].imageExtent.depth = 1;
            n++;
            from += size;
            at += bc ? size : w * h * 4;
        }
    }
    vkCmdCopyBufferToImage(s_f->up, s_f->ring.buf, e->im.img, VK_IMAGE_LAYOUT_GENERAL, n, r);
    return 1;
}

static Image *texture_for(const Nv2aRawTexture *t)
{
    Tex *e = NULL;
    uint32_t i, faces = t->cube ? 6 : 1, bytes = level_bytes(t, 0), levels = levels_of(t), c = chain_of(t);
    uint64_t h, room;
    VkFormat bc = s_bc ? bc_format(t->color) : VK_FORMAT_UNDEFINED;
    if (!bytes) return NULL;
    for (i = s_tex_head[c]; i; i = s_tex[i - 1].next) {
        const Nv2aRawTexture *o = &s_tex[i - 1].t;
        if (o->offset == t->offset && o->color == t->color && o->width == t->width && o->height == t->height
            && o->pitch == t->pitch && o->palette == t->palette && o->cube == t->cube && o->levels == levels) { e = &s_tex[i - 1]; break; }
    }
    if (e && e->frame == s_frame) return e->im.view ? &e->im : NULL;
    if (!texture_ok(t, faces, levels, bc != VK_FORMAT_UNDEFINED, &room)) { say(5, "a texture that lies outside the console's memory, or a cube that isn't one"); return NULL; }
    h = hash_bytes(s_guest + t->offset, bytes);
    for (i = 1; i < faces; i++) h = h * 31 + hash_bytes(s_guest + t->offset + i * t->face_stride, bytes);
    if (t->color == 0x0B && t->palette) h = h * 31 + hash_bytes(s_guest + t->palette, 1024);
    s_st.tex_checked++;
    s_st.tex_bytes += (uint64_t)bytes * faces;
    if (e && e->hash == h) { e->frame = s_frame; return e->im.view ? &e->im : NULL; }
    if (!fits(room, DRAW_BYTES)) { say(6, "larger textures in one batch than there is room for"); return NULL; } /* (drawn white; tried again next time) */
    if (e) { /* the game wrote a new picture there (an animated texture, a movie): into the same image */
        e->hash = h; e->frame = s_frame;
        if (!e->im.view) return NULL;
        barrier(s_f->up);
        if (!fill_texture(e, faces, levels, bc != VK_FORMAT_UNDEFINED)) return NULL;
        s_st.tex_updated++;
        return &e->im;
    }
    if (s_ntex == MAX_TEX) { say(1, "more textures at once than it keeps"); return NULL; }
    e = &s_tex[s_ntex++];
    memset(e, 0, sizeof *e);
    e->t = *t; e->t.levels = levels; e->hash = h; e->frame = s_frame;
    e->next = s_tex_head[c];
    s_tex_head[c] = s_ntex;
    s_st.tex_made++;
    make_image(&e->im, t->width, t->height, levels, bc ? bc : VK_FORMAT_B8G8R8A8_UNORM, VK_IMAGE_USAGE_SAMPLED_BIT, t->cube);
    if (s_failed) return NULL;
    if (!fill_texture(e, faces, levels, bc != VK_FORMAT_UNDEFINED)) {
        uint32_t k;
        for (k = 0; k < s_st.nbad && s_st.bad_fmt[k] != t->color; k++) {}
        if (k == s_st.nbad && k < 16) {
            s_st.bad_fmt[s_st.nbad++] = t->color;
            fprintf(stderr, "[NV2A-VK] not drawn right: this game uses texture format 0x%02X, which can't be read yet (it is drawn white)\n", t->color);
        }
        retire(&e->im);
        return NULL;
    }
    return &e->im;
}

/* A texture's coordinates outside 0..1, its filter and its mip settings. mips: the image has levels */
static VkSampler sampler_for(const Nv2aRawTexture *t, int mips)
{
    uint32_t mag = (t->filter >> 24) & 0xF, min = (t->filter >> 16) & 0xFF, i;
    int lin = s_force_linear || mag == 2 || min == 2 || min == 4 || min == 6;
    uint32_t u = t->addr_u > 4 ? 0 : t->addr_u, v = t->addr_v > 4 ? 0 : t->addr_v;
    int bc = !t->border_color ? 0 : (t->border >> 24) < 128 ? 0 : (t->border & 0xFF) < 128 ? 1 : 2;
    uint32_t bias = mips ? t->filter & 0x1FFF : 0, lo = mips ? t->control0 >> 18 & 0xFFF : 0, hi = mips ? t->control0 >> 6 & 0xFFF : 0;
    uint64_t key;
    static const VkSamplerAddressMode mode[5] = { VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE, VK_SAMPLER_ADDRESS_MODE_REPEAT,
        VK_SAMPLER_ADDRESS_MODE_MIRRORED_REPEAT, VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE, VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_BORDER };
    static const VkBorderColor border[3] = { VK_BORDER_COLOR_FLOAT_TRANSPARENT_BLACK, VK_BORDER_COLOR_FLOAT_OPAQUE_BLACK, VK_BORDER_COLOR_FLOAT_OPAQUE_WHITE };
    if (!t->border_color) { if (u == 4) u = 3; if (v == 4) v = 3; }
    key = 1ull | (uint64_t)lin << 1 | (uint64_t)u << 2 | (uint64_t)v << 5 | (uint64_t)bc << 8 | (uint64_t)(mips && min >= 5) << 10
        | (uint64_t)bias << 11 | (uint64_t)lo << 24 | (uint64_t)hi << 36;
    for (i = 0; i < s_nsamp; i++)
        if (s_samp[i].key == key) return s_samp[i].s;
    if (s_nsamp == 1024) return s_samp[0].s;
    {
        VkSamplerCreateInfo ci = { VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO };
        float most = s_props.limits.maxSamplerLodBias;
        ci.magFilter = ci.minFilter = lin ? VK_FILTER_LINEAR : VK_FILTER_NEAREST;
        ci.mipmapMode = mips && min >= 5 ? VK_SAMPLER_MIPMAP_MODE_LINEAR : VK_SAMPLER_MIPMAP_MODE_NEAREST;
        ci.addressModeU = mode[u]; ci.addressModeV = mode[v]; ci.addressModeW = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
        ci.borderColor = border[bc];
        ci.mipLodBias = (float)((int)(bias ^ 0x1000) - 0x1000) / 256.0f; /* 13 bits, signed, 8 of them after the point */
        if (ci.mipLodBias > most) ci.mipLodBias = most;
        if (ci.mipLodBias < -most) ci.mipLodBias = -most;
        ci.minLod = (float)lo / 256.0f;
        ci.maxLod = hi < lo ? ci.minLod : (float)hi / 256.0f;
        if (s_aniso > 1 && lin && mips) { ci.anisotropyEnable = VK_TRUE; ci.maxAnisotropy = s_aniso; }
        CHECK(vkCreateSampler(s_dev, &ci, NULL, &s_samp[s_nsamp].s));
        s_samp[s_nsamp].key = key;
        return s_samp[s_nsamp++].s;
    }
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

/* shape: 0 triangles, 1 lines, 2 points */
static VkPipeline pipeline_for(const Nv2aRenderState *r, VkFormat cf, int has_z, int shape)
{
    int blend = r->blend_enable && !(r->blend_src == 1 && r->blend_dst == 0);
    VkBlendFactor sf = factor(r->blend_src), df = factor(r->blend_dst);
    VkBlendOp op = r->blend_eq == 0x800A ? VK_BLEND_OP_SUBTRACT : r->blend_eq == 0x800B ? VK_BLEND_OP_REVERSE_SUBTRACT
                 : r->blend_eq == 0x8007 ? VK_BLEND_OP_MIN : r->blend_eq == 0x8008 ? VK_BLEND_OP_MAX : VK_BLEND_OP_ADD;
    uint32_t mask = (r->color_mask & 0x10000 ? 1 : 0) | (r->color_mask & 0x100 ? 2 : 0) | (r->color_mask & 1 ? 4 : 0) | (r->color_mask & 0x1000000 ? 8 : 0);
    int alpha = r->alpha_test_enable != 0;
    uint64_t key = 1ull | (uint64_t)(cf == VK_FORMAT_B8G8R8A8_UNORM) << 1 | (uint64_t)has_z << 2 | (uint64_t)alpha << 3 | (uint64_t)mask << 4 | (uint64_t)shape << 40
                 | (blend ? 1ull << 8 | (uint64_t)sf << 16 | (uint64_t)df << 24 | (uint64_t)op << 32 : 0);
    uint32_t i;
    for (i = 0; i < s_npipe; i++)
        if (s_pipe[i].key == key) return s_pipe[i].p;
    if (s_npipe == 512) { say(7, "more kinds of blending than it keeps"); return VK_NULL_HANDLE; }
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
        ia.topology = shape == 2 ? VK_PRIMITIVE_TOPOLOGY_POINT_LIST : shape ? VK_PRIMITIVE_TOPOLOGY_LINE_LIST : VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST;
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
#define ONE(p) (o[k++] = (in ? in[p] : (p)) - base)
    switch (b->prim) { /* SET_BEGIN_END: 1 points, 2 lines, 3 line loop, 4 line strip, 5 triangles, 6 strip, 7 fan, 8 quads, 9 quad strip, 10 polygon */
    case 1: for (i = 0; i < n; i++) ONE(i); break;
    case 2: for (i = 0; i + 1 < n; i += 2) { ONE(i); ONE(i + 1); } break;
    case 3: case 4: for (i = 0; i + 1 < n; i++) { ONE(i); ONE(i + 1); } if (b->prim == 3 && n > 2) { ONE(n - 1); ONE(0); } break;
    case 5: for (i = 0; i + 2 < n; i += 3) TRI(i, i + 1, i + 2); break;
    case 6: for (i = 0; i + 2 < n; i++) { if (i & 1) TRI(i + 1, i, i + 2); else TRI(i, i + 1, i + 2); } break;
    case 7: case 10: for (i = 1; i + 1 < n; i++) TRI(0, i, i + 1); break;
    case 8: for (i = 0; i + 3 < n; i += 4) { TRI(i, i + 1, i + 2); TRI(i, i + 2, i + 3); } break;
    case 9: for (i = 0; i + 3 < n; i += 2) { TRI(i, i + 1, i + 3); TRI(i, i + 3, i + 2); } break;
    }
#undef TRI
#undef ONE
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

/* Bytes one element of a vertex array takes, as the shader's fetch reads it */
static uint32_t element_bytes(const Nv2aRawAttr *a)
{
    uint32_t n = a->size < 4 ? a->size : 4;
    return a->type == 0 || a->type == 6 ? 4 : a->type == 1 || a->type == 5 ? 2 * n : a->type == 4 ? n : 4 * n;
}

/* The graphics card or its driver failed: from the next batch on xboxrecomp's software rasteriser draws */
static void fail_over(void)
{
    if (s_over) return;
    s_over = 1;
    fprintf(stderr, "[NV2A-VK] drawing on the graphics card failed after %u frames; the processor draws from here on\n", s_frame);
    nv2a_raw_backend_register(NULL);
}

static void vk_draw(const Nv2aRawBatch *b)
{
    DrawBlock d;
    PixelBlock px;
    const Nv2aRenderState *r = &b->target.state;
    uint32_t lo = ~0u, hi = 0, i, k, n = b->index_count, iat, count, off[4];
    struct { uint64_t from, to; uint32_t at; } range[16];
    uint32_t nrange = 0;
    Image *img[4] = { 0 };
    VkImageView view[4];
    VkSampler smp[4];
    VkDescriptorSet set;
    VkRect2D sc;
    VkPipeline pipe;
    int zfmt = (b->target.format >> 4) & 0xF, cull;
    float zmax = zfmt == 1 ? 65535.0f : 16777215.0f;

    if (s_failed) { fail_over(); return; }
    if (b->prim < 1 || b->prim > 10) { s_st.skipped++; return; }
    room_for_a_draw();
    if (s_failed) { fail_over(); return; }
    if (b->prim == 1 && b->point_sprites) say(2, "point sprites");
    memset(&d, 0, sizeof d);
    memset(&px, 0, sizeof px);

    /* textures first: they may end the pass or need a surface drawn earlier */
    for (i = 0; i < 4; i++) {
        const Nv2aRawTexture *t = &b->texture[i];
        uint32_t mode = b->combiner ? (b->combiner->stage_program >> (i * 5)) & 31 : (i == 0 && b->textured ? 1 : 0);
        float su = 1, sv = 1;
        int normalised = d3d8_format_is_swizzled(t->color) || d3d8_format_dxt_block_bytes(t->color);
        d.tex_scale[i][2] = d.tex_scale[i][3] = 1;
        smp[i] = s_samp[0].s;
        if (mode >= 6 && mode != 9 && mode != 17) say(3, "bump mapping or a kind of dot-product textures");
        if (t->valid && ((mode >= 1 && mode <= 3) || mode == 9)) {
            Surface *s = t->cube ? NULL : surface_at(t->offset);
            if (s && t->width <= s->im.w && t->height <= s->im.h && s->va != b->target.surface.color_va && !surface_check(s)) {
                pass_end(); /* its memory holds something else by now: an ordinary texture */
                if (s == s_c) s_c = NULL;
                lock();
                s->va = 0;
                unlock();
                retire(&s->im);
                s_st.surf_dropped++;
                s = NULL;
            }
            if (!normalised) { su = 1.0f / t->width; sv = 1.0f / t->height; }
            if (s && t->width <= s->im.w && t->height <= s->im.h) {
                s_st.surf_as_tex++;
                su *= (float)t->width / s->im.w;
                sv *= (float)t->height / s->im.h;
                if (s->va == b->target.surface.color_va) { /* it reads what it draws into: a copy */
                    VkImageCopy c;
                    pass_end();
                    if (s_snap.w != s->im.w || s_snap.h != s->im.h || s_snap.fmt != s->im.fmt)
                        make_image(&s_snap, s->im.w, s->im.h, 1, s->im.fmt, VK_IMAGE_USAGE_SAMPLED_BIT, 0);
                    if (s_failed) { fail_over(); return; }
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
            if (img[i]) px.border[i] = 2 | (t->cube ? 1 : 0) | (img[i]->levels > 1 ? 4 : 0);
            smp[i] = sampler_for(t, img[i] && img[i]->levels > 1);
        }
        view[i] = !img[i] ? s_white2.view : (t->color == 0x1E || t->color == 0x07 || t->color == 0x1C || t->color == 0x03) && img[i]->opaque ? img[i]->opaque : img[i]->view;
        px.dot_scale[i][0] = su;
        px.dot_scale[i][1] = sv;
        if (mode == 9 || mode == 17) su = sv = 1; /* (a dot product takes the coordinates as they are) */
        d.tex_scale[i][0] = su;
        d.tex_scale[i][1] = sv;
    }
    if (!pass_begin(&b->target)) {
        s_st.skipped++;
        if (s_failed) fail_over();
        return;
    }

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
        if (hi - lo > 0xFFFFFF) { s_st.skipped++; return; } /* (more than a graphics card has to count to) */
        if (s_inputs_rev != b->program_revision || s_inputs_slot != b->start_slot) {
            s_inputs = program_inputs(b->program, b->start_slot);
            s_inputs_rev = b->program_revision; s_inputs_slot = b->start_slot;
        }
        for (i = 0; i < 16; i++) {
            const Nv2aRawAttr *a = &b->attr[i];
            uint32_t at, el = element_bytes(a), have;
            uint64_t from, to, end;
            memcpy(d.current[i], b->current[i], 16);
            if (!a->size || !(s_inputs >> i & 1)) continue;
            from = a->offset + (uint64_t)lo * a->stride;
            end = a->offset + (uint64_t)hi * a->stride + el; /* of the last vertex's element */
            to = a->stride > el ? end - el + a->stride : end;
            if (!b->inline_data) {
                if (!nv2a_guest_span_ok(from, to - from)) to = end;
                if (!a->offset || !nv2a_guest_span_ok(from, to - from)) { /* not in the game's memory: absent, as the rasteriser reads it */
                    d.current[i][0] = d.current[i][1] = d.current[i][2] = 0;
                    d.current[i][3] = 1;
                    continue;
                }
            }
            for (k = 0; k < nrange; k++)
                if (from >= range[k].from && end <= range[k].to) break;
            if (k == nrange) {
                if (!fits(to - from + 8, 2u << 20)) { say(8, "a batch with more vertices than there is room for"); s_st.skipped++; return; }
                have = (uint32_t)(!b->inline_data || to <= b->inline_bytes ? to - from : from < b->inline_bytes ? b->inline_bytes - from : 0);
                at = ring((uint32_t)(to - from) + 8, 16) + (from & 3);
                if (s_failed) { fail_over(); return; }
                memcpy(s_f->ring.map + at, (b->inline_data ? b->inline_data : s_guest) + from, have);
                memset(s_f->ring.map + at + have, 0, (size_t)(to - from) - have);
                range[k].from = from; range[k].to = to; range[k].at = at;
                nrange++;
                s_st.vtx_bytes += to - from;
            }
            d.attr[i][0] = range[k].at + (uint32_t)(from - range[k].from);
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
    if (!count || s_failed) return;

    d.target[0] = (float)s_c->im.w; d.target[1] = (float)s_c->im.h; d.target[2] = b->aa_sx; d.target[3] = b->aa_sy;
    d.depth[0] = 1.0f / zmax; d.depth[1] = b->near_z; d.depth[2] = s_big_points && b->point_size > 1 ? b->point_size : 1;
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
    px.dot[0] = b->dot_mapping; px.dot[1] = b->other_input;
    if ((px.dot[1] >> 20 & 3) == 3) px.dot[1] &= ~(3u << 20); /* (3 names no earlier stage: stage 0, as in the rasteriser) */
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
            s_f->nset++;
            s_st.sets++;
        }
        set = s_f->sets[slot].set;
    }

    pipe = pipeline_for(r, s_c->im.fmt, s_z != NULL, b->prim == 1 ? 2 : b->prim < 5);
    if (s_failed) { fail_over(); return; }
    if (!pipe) { s_st.skipped++; return; }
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
    if (b->count_pixels) vkCmdBeginQuery(s_f->cmd, s_counts, (s_frame % FRAMES) * MAX_COUNTS + s_nq, s_exact_counts ? VK_QUERY_CONTROL_PRECISE_BIT : 0);
    vkCmdDrawIndexed(s_f->cmd, count, 1, 0, 0, 0);
    if (b->count_pixels) vkCmdEndQuery(s_f->cmd, s_counts, (s_frame % FRAMES) * MAX_COUNTS + s_nq++);
    s_c->written = 1;
    s_st.draws++;
}

static void vk_clear(const Nv2aRawTarget *t, uint32_t flags)
{
    VkClearAttachment a[2];
    VkClearRect cr;
    uint32_t n = 0;
    int z16 = ((t->format >> 4) & 0xF) == 1;
    if (!s_failed) room_for_a_draw();
    if (s_failed || !pass_begin(t)) {
        if (s_failed) fail_over();
        return;
    }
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
            if (t->clip_x + w > s_c->im.w) w = s_c->im.w > t->clip_x ? s_c->im.w - t->clip_x : 0;
            if (t->clip_y + h > s_c->im.h) h = s_c->im.h > t->clip_y ? s_c->im.h - t->clip_y : 0;
            if (!w || !h) return;
            cr.rect.extent.width = w; cr.rect.extent.height = h;
        }
        vkCmdClearAttachments(s_f->cmd, 1, a, 1, &cr);
    }
}

/* A 2D copy whose source was drawn here: between the images. (Written by the processor since? surface_for
 * and surface_check take that in first.) */
static int vk_copy(uint32_t src, uint32_t sp, uint32_t sx, uint32_t sy, uint32_t dst, uint32_t dp, uint32_t dx, uint32_t dy, uint32_t w, uint32_t h, uint32_t bpp)
{
    Surface *s = surface_at(src), *d;
    Nv2aRawTarget t;
    VkImageCopy c;
    if (s_failed) return 0;
    if (!s || s->swizzled || src == dst || s->bpp != bpp || s->pitch != sp || sx + w > s->im.w || sy + h > s->im.h) return 0;
    if (!surface_check(s)) return 0;
    memset(&t, 0, sizeof t);
    t.surface.color_va = dst; t.surface.pitch = dp; t.surface.bytes_per_pixel = bpp;
    t.surface.width = dx + w; t.surface.height = dy + h;
    t.format = 0x100 | (s->im.fmt == VK_FORMAT_A1R5G5B5_UNORM_PACK16 ? 1 : 3); /* (linear) */
    d = surface_for(&t);
    s = surface_at(src); /* (surface_for may have given a surface up) */
    if (s_failed || !d || !s || dx + w > d->im.w || dy + h > d->im.h) return 0;
    pass_end();
    memset(&c, 0, sizeof c);
    c.srcSubresource.aspectMask = c.dstSubresource.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
    c.srcSubresource.layerCount = c.dstSubresource.layerCount = 1;
    c.srcOffset.x = (int32_t)sx; c.srcOffset.y = (int32_t)sy;
    c.dstOffset.x = (int32_t)dx; c.dstOffset.y = (int32_t)dy;
    c.extent.width = w; c.extent.height = h; c.extent.depth = 1;
    barrier(s_f->cmd);
    vkCmdCopyImage(s_f->cmd, s->im.img, VK_IMAGE_LAYOUT_GENERAL, d->im.img, VK_IMAGE_LAYOUT_GENERAL, 1, &c);
    barrier(s_f->cmd);
    return 1;
}

static uint32_t vk_pixels_passed(int clear)
{
    if (s_failed) return 0x1000;
    if (clear) {
        s_count = 0;
        s_q0 = s_nq;
        return 0;
    }
    if (s_nq > s_q0) frame_submit(1);
    return s_count > 0xFFFFFFFFu ? 0xFFFFFFFFu : (uint32_t)s_count;
}

/* The finished picture is copied by the graphics card into a buffer; show_thread waits for it, puts it
 * where the game's framebuffer is and hands it to the window. Nobody else waits, unless three pictures
 * are on their way already. */
static int vk_flip(uint32_t va, uint32_t pitch, uint32_t w, uint32_t h, uint32_t bpp)
{
    Surface *s = surface_at(va);
    VkBufferImageCopy c;
    uint32_t j;
    uint32_t tries = 0;
    if (s_fail_at && s_frame >= s_fail_at) s_failed = 1; /* (test aid) */
    if (s_failed) { fail_over(); return 0; }
    if (!s_write_back || !s || s->bpp != bpp || !w || !h || w > s->im.w || h > s->im.h || (size_t)w * h * bpp > (8u << 20)
        || !nv2a_guest_span_ok(va, (uint64_t)pitch * (h - 1) + w * bpp)) {
        frame_submit(0);
        if (s_failed) fail_over();
        return 0;
    }
    lock();
    while (s_in - s_out >= FRAMES && !s_failed) {
        s_st.waited++;
        if (!wait_5s() && s_in - s_out >= FRAMES && ++tries >= s_patience) s_failed = 1;
    }
    s->known_ok = 0; /* (until show_thread has written there) */
    s->coming++;
    s->shown = 1;
    j = s_in % FRAMES;
    unlock();
    if (s_failed) { fail_over(); return 0; }
    pass_end();
    barrier(s_f->cmd);
    memset(&c, 0, sizeof c);
    c.imageSubresource.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
    c.imageSubresource.layerCount = 1;
    c.imageExtent.width = w; c.imageExtent.height = h; c.imageExtent.depth = 1;
    vkCmdCopyImageToBuffer(s_f->cmd, s->im.img, VK_IMAGE_LAYOUT_GENERAL, s_back[j].b.buf, 1, &c);
    barrier(s_f->cmd);
    s_back[j].va = va; s_back[j].pitch = pitch; s_back[j].w = w; s_back[j].h = h; s_back[j].bpp = bpp;
    s_back[j].at = xbox_HostNowNs();
    s_back[j].value = s_value + 1; /* (the frame about to be submitted) */
    frame_submit(0);
    if (s_failed) { fail_over(); return 0; }
    lock();
    s_in++;
    wake();
    unlock();
    return 1;
}

#ifdef _WIN32
static DWORD WINAPI show_thread(LPVOID unused)
#else
static void *show_thread(void *unused)
#endif
{
    /* RECOMP_NV2A_TIMES: also how long a finished picture takes to the window, all this adds to the
     * delay between a button and the screen */
    const int times = getenv("RECOMP_NV2A_TIMES") != NULL;
    uint64_t sum = 0, most = 0;
    uint32_t n = 0;
    (void)unused;
    for (;;) {
        uint32_t j, y;
        Surface *s;
        lock();
        while (s_in == s_out) wait_5s();
        j = s_out % FRAMES;
        unlock();
        if (wait_value(s_back[j].value)) {
            const uint32_t row = s_back[j].w * s_back[j].bpp, va = s_back[j].va, pitch = s_back[j].pitch;
            for (y = 0; y < s_back[j].h; y++) memcpy(s_guest + va + (size_t)y * pitch, s_back[j].b.map + (size_t)y * row, row);
            /* (the surface can't be given up or change its shape while the lock is held: surface_for puts a
             * re-created surface's new image, and its size, in under the lock too) */
            lock();
            s = surface_at(va);
            if (s && s->coming > 0 && --s->coming == 0) {
                s->known = guest_hash(s);
                s->known_ok = 1;
            }
            unlock();
            xbox_FramebufferWindowPresent(va, pitch);
            if (times) {
                const uint64_t took = xbox_HostNowNs() - s_back[j].at;
                sum += took;
                if (took > most) most = took;
                if (++n == 600) {
                    fprintf(stderr, "[NV2A-VK] from the end of a frame to the window: %.2f ms on average, %.2f at most (600 frames)\n",
                            (double)sum / 6e8, (double)most / 1e6);
                    sum = most = n = 0;
                }
            }
        }
        lock();
        s_out++;
        wake();
        unlock();
    }
#ifndef _WIN32
    return NULL;
#endif
}

int nv2a_vk_read_surface(uint32_t va, uint32_t *argb, uint32_t w, uint32_t h)
{
    Surface *s = surface_at(va);
    VkBufferImageCopy r;
    uint32_t i;
    if (s_failed || !s || w > s->im.w || h > s->im.h || (size_t)w * h * 4 > (8u << 20)) return 0;
    pass_end();
    barrier(s_f->cmd);
    memset(&r, 0, sizeof r);
    r.imageSubresource.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
    r.imageSubresource.layerCount = 1;
    r.imageExtent.width = w; r.imageExtent.height = h; r.imageExtent.depth = 1;
    vkCmdCopyImageToBuffer(s_f->cmd, s->im.img, VK_IMAGE_LAYOUT_GENERAL, s_read.buf, 1, &r);
    barrier(s_f->cmd);
    frame_submit(1);
    if (s_failed) return 0;
    for (i = 0; i < w * h; i++) {
        uint32_t t;
        if (s->bpp == 4) { argb[i] = ((const uint32_t *)s_read.map)[i] | 0xFF000000u; continue; }
        t = ((const uint16_t *)s_read.map)[i];
        if (s->im.fmt == VK_FORMAT_A1R5G5B5_UNORM_PACK16) { argb[i] = 0xFF000000u | (t & 0x7C00u) << 9 | (t & 0x3E0u) << 6 | (t & 0x1Fu) << 3; continue; }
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
        /* (a Vulkan that runs on the processor is slower than xboxrecomp's rasteriser: only when named) */
        if (p.deviceType == VK_PHYSICAL_DEVICE_TYPE_CPU && !want) continue;
        score = p.deviceType == VK_PHYSICAL_DEVICE_TYPE_DISCRETE_GPU ? 3 : p.deviceType == VK_PHYSICAL_DEVICE_TYPE_INTEGRATED_GPU ? 2 : 1;
        vkGetPhysicalDeviceQueueFamilyProperties(d[i], &nq, q);
        for (k = 0; k < nq; k++)
            if ((q[k].queueFlags & VK_QUEUE_GRAPHICS_BIT) && score > best) { best = score; s_phys = d[i]; s_family = k; s_props = p; s_clock = q[k].timestampValidBits != 0; break; }
    }
    if (best > 0 && s_props.deviceType == VK_PHYSICAL_DEVICE_TYPE_CPU) s_patience = 12;
    return best > 0;
}

int nv2a_vk_start(uint8_t *guest)
{
    static const Nv2aRawBackend back = { vk_clear, vk_draw, vk_flip, vk_pixels_passed, vk_copy };
    VkApplicationInfo app = { VK_STRUCTURE_TYPE_APPLICATION_INFO };
    VkInstanceCreateInfo ic = { VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO };
    VkDeviceQueueCreateInfo qc = { VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO };
    VkDeviceCreateInfo dc = { VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO };
    VkPhysicalDeviceVulkan13Features f13 = { VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_3_FEATURES };
    VkPhysicalDeviceVulkan12Features f12 = { VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_2_FEATURES };
    VkPhysicalDeviceFeatures2 f2 = { VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2 }, have = { VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2 };
    static const char *validation[] = { "VK_LAYER_KHRONOS_validation" };
    PFN_vkCreateInstance create;
    float prio = 1;
    uint32_t i, k;
    const char *e;
    s_why = "there is no Vulkan on this computer";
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
    s_no_mips = getenv("NV2A_VK_NO_MIPS") != NULL;
    s_fail_at = (e = getenv("NV2A_VK_FAIL_AT")) != NULL ? (uint32_t)atoi(e) : 0;
    create = (PFN_vkCreateInstance)vkGetInstanceProcAddr_(NULL, "vkCreateInstance");
    app.apiVersion = VK_API_VERSION_1_3;
    ic.pApplicationInfo = &app;
    if (getenv("NV2A_VK_VALIDATE")) { ic.enabledLayerCount = 1; ic.ppEnabledLayerNames = validation; }
    if (!create || create(&ic, NULL, &s_inst) != VK_SUCCESS) return 0;
    s_why = "the graphics driver is too old (Vulkan 1.3 is needed)";
#define LOAD_I(f) if (!(f = (PFN_##f)vkGetInstanceProcAddr_(s_inst, #f))) return 0;
#define LOAD_D(f) if (!(f = (PFN_##f)vkGetDeviceProcAddr(s_dev, #f))) { fprintf(stderr, "[NV2A-VK] no %s\n", #f); return 0; }
    VK_FUNCS_I(LOAD_I)
    s_why = "no graphics card with Vulkan 1.3 was found";
    if (!pick_device()) { vkDestroyInstance(s_inst, NULL); return 0; }
    vkGetPhysicalDeviceMemoryProperties(s_phys, &s_mem);
    vkGetPhysicalDeviceFeatures2(s_phys, &have);
    s_why = "the graphics card can't clip or clamp depth as needed";
    if (!have.features.shaderClipDistance || !have.features.depthClamp) return 0;
    s_why = "the graphics driver refused to start";
    s_bc = have.features.textureCompressionBC != 0;
    s_exact_counts = have.features.occlusionQueryPrecise != 0;
    s_big_points = have.features.largePoints != 0;
    /* the software rasteriser's switches for sharper or smoother textures than the game asks for */
    s_force_linear = (e = getenv("RECOMP_TEX_BILINEAR")) != NULL && *e && *e != '0';
    if ((e = getenv("RECOMP_TEX_ANISO")) != NULL && atoi(e) > 1 && have.features.samplerAnisotropy) {
        s_aniso = (float)atoi(e) < s_props.limits.maxSamplerAnisotropy ? (float)atoi(e) : s_props.limits.maxSamplerAnisotropy;
        s_force_linear = 1;
        f2.features.samplerAnisotropy = VK_TRUE;
    }
    f2.features.occlusionQueryPrecise = have.features.occlusionQueryPrecise;
    f2.features.largePoints = have.features.largePoints;
    f12.timelineSemaphore = VK_TRUE;
    f13.pNext = &f12;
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
        qi.queryType = VK_QUERY_TYPE_OCCLUSION;
        qi.queryCount = FRAMES * MAX_COUNTS;
        CHECK(vkCreateQueryPool(s_dev, &qi, NULL, &s_counts));
        {
            VkSemaphoreTypeCreateInfo st = { VK_STRUCTURE_TYPE_SEMAPHORE_TYPE_CREATE_INFO };
            VkSemaphoreCreateInfo sc = { VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO };
            st.semaphoreType = VK_SEMAPHORE_TYPE_TIMELINE;
            sc.pNext = &st;
            CHECK(vkCreateSemaphore(s_dev, &sc, NULL, &s_done));
        }
        cp.flags = VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT;
        cp.queueFamilyIndex = s_family;
        CHECK(vkCreateCommandPool(s_dev, &cp, NULL, &pool));
        for (k = 0; k < FRAMES; k++) {
            VkCommandBufferAllocateInfo ca = { VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO };
            VkDescriptorPoolSize ps[3] = { { VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1 }, { VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER_DYNAMIC, 4 },
                                           { VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, MAX_SETS * 8 } };
            VkDescriptorPoolCreateInfo dp = { VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO };
            VkCommandBuffer c[2];
            ca.commandPool = pool;
            ca.commandBufferCount = 2;
            CHECK(vkAllocateCommandBuffers(s_dev, &ca, c));
            s_fr[k].cmd = c[0]; s_fr[k].up = c[1];
            dp.maxSets = MAX_SETS + 1;
            dp.poolSizeCount = 3;
            dp.pPoolSizes = ps;
            CHECK(vkCreateDescriptorPool(s_dev, &dp, NULL, &s_fr[k].pool));
            make_buffer(&s_fr[k].ring, RING_BYTES, VK_BUFFER_USAGE_STORAGE_BUFFER_BIT | VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT
                        | VK_BUFFER_USAGE_INDEX_BUFFER_BIT | VK_BUFFER_USAGE_TRANSFER_SRC_BIT, 0);
        }
    }
    make_buffer(&s_read, 8u << 20, VK_BUFFER_USAGE_TRANSFER_DST_BIT, 1);
    for (k = 0; k < FRAMES; k++) make_buffer(&s_back[k].b, 8u << 20, VK_BUFFER_USAGE_TRANSFER_DST_BIT, 1);
    s_vs = module_of(nv2a_vert, sizeof nv2a_vert);
    s_fs = module_of(nv2a_frag, sizeof nv2a_frag);
    if (s_failed) return 0;
    frame_begin();
    { /* white stand-ins for stages without a texture, and the plain sampler */
        Nv2aRawTexture t;
        uint32_t at = ring(6 * 4, 16);
        memset(s_f->ring.map + at, 0xFF, 24);
        make_image(&s_white2, 1, 1, 1, VK_FORMAT_B8G8R8A8_UNORM, VK_IMAGE_USAGE_SAMPLED_BIT, 0);
        make_image(&s_whiteC, 1, 1, 1, VK_FORMAT_B8G8R8A8_UNORM, VK_IMAGE_USAGE_SAMPLED_BIT, 1);
        copy_in(s_white2.img, at, 1, 1, 0, 1, 4, s_f->up);
        copy_in(s_whiteC.img, at, 1, 1, 0, 6, 4, s_f->up);
        memset(&t, 0, sizeof t);
        t.addr_u = t.addr_v = 3;
        sampler_for(&t, 0);
    }
    if (s_failed) return 0;
#ifdef _WIN32
    {
        HANDLE th = CreateThread(NULL, 0, show_thread, NULL, 0, NULL);
        if (!th) return 0;
        CloseHandle(th);
    }
#else
    {
        pthread_t th;
        if (pthread_create(&th, NULL, show_thread, NULL)) return 0;
        pthread_detach(th);
    }
#endif
    fprintf(stderr, "[NV2A-VK] %s, Vulkan %u.%u, depth %s, BC textures %s\n", s_props.deviceName, VK_API_VERSION_MAJOR(s_props.apiVersion),
            VK_API_VERSION_MINOR(s_props.apiVersion), s_depth_fmt == VK_FORMAT_D24_UNORM_S8_UINT ? "24+8" : "32F+8", s_bc ? "yes" : "no");
    nv2a_console_fixes = 1; /* (what patches 0022 to 0029 put right; also for the rasteriser, should it take over) */
    nv2a_raw_backend_register(&back);
    return 1;
}

const char *nv2a_vk_why(void) { return s_why; }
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
    printf("\n  %llu textures updated, %llu given up, %u kept; %llu surfaces changed by the processor, %llu given up, %llu kept their picture as they grew; %u memory blocks; waited %llu times",
           (unsigned long long)s_st.tex_updated, (unsigned long long)s_st.tex_freed, s_ntex, (unsigned long long)s_st.surf_updated,
           (unsigned long long)s_st.surf_dropped, (unsigned long long)s_st.surf_kept, s_nblock, (unsigned long long)s_st.waited);
    for (i = 0; i < s_st.nbad; i++) printf("%s0x%02X", i ? ", " : "\n  texture formats not read: ", s_st.bad_fmt[i]);
    printf("\n");
}
