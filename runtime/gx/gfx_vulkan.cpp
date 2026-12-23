// SPDX-License-Identifier: GPL-3.0-or-later
// The Vulkan backend of gfx.h (RECOMP_GFX=vulkan: Android, and Linux without DXVK), with the
// device and swap chain (video.h's Video_Init) and presentation. Modelled on Dolphin's
// VideoBackends/Vulkan (VKGfx.cpp, CommandBufferManager.cpp, StateTracker.cpp, VKTexture.cpp):
//   - frames in flight, each with its command buffers (uploads run before the frame's draws),
//     a fence, rings of host memory for vertices/indices/constants/uploads, and the objects to
//     destroy once the GPU is done with that frame;
//   - every image stays in VK_IMAGE_LAYOUT_GENERAL, with a full memory barrier after each
//     render pass and copy (simple and always right; Dolphin tracks layouts per image instead);
//   - dynamic rendering (Vulkan 1.3) and push descriptors (VK_KHR_push_descriptor) instead of
//     render pass and descriptor set objects;
//   - shaders: GLSL into SPIR-V with glslang when native shaders are on (native_shader.h); else the same HLSL as D3D11, compiled to DXBC by vkd3d-shader (so the shader cache's
//     DXBC files are shared with the D3D11 backend), then DXBC -> SPIR-V when the shader is
//     created, with D3D's registers mapped to the bindings below;
//   - D3D's conventions kept: a negative-height viewport (Y down, as D3D), clockwise front faces,
//     depth clamping instead of clipping (D3D11 DepthClipEnable = FALSE).
// Bindings (one descriptor set, pushed per draw):
//   0 vertex b0 (uniform buffer)   1 pixel b0 (uniform buffer)   2 vertex t0 and pixel t8: the XF memory (texel buffer)
//   3-10 pixel t0-t7 (sampled images)   11-18 pixel s0-s7 (samplers), each a binding of its own
#include "gfx.h"
#include "native_shader.h"
#include "shader_language.h"
#include "gx_stats.h"
#include "shadergen.h"
#include "vertex_loader.h"
#include "video.h"
#include "vkd3d_util.h"
#include "../cpu/cpu.h"   // (Timebase_Freeze)
#include "../log.h"
#include "../platform/platform.h"
#include "../platform/embed.h"
#include "../platform/window.h"
#include "../ui/overlay.h"

#ifdef _WIN32
// (Windows: VK_KHR_external_memory_win32's types, for the hub's shared textures)
#include <windows.h>
#define VK_USE_PLATFORM_WIN32_KHR
#endif
#define VK_NO_PROTOTYPES
#include <vulkan/vulkan.h>
#ifdef RECOMP_HAS_OVERLAY
#include <imgui.h>
#include <imgui_impl_vulkan.h>   // (IMGUI_IMPL_VULKAN_NO_PROTOTYPES: loaded through ours)
#endif

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <memory>
#include <thread>
#include <condition_variable>
#include <deque>
#include <unordered_set>
#include <format>
#include <functional>
#include <map>
#include <atomic>
#include <chrono>
#include <mutex>
#include <unordered_map>
#include <vector>

#ifndef _WIN32
#include <dlfcn.h>
#endif

// ------------------------------------------------------------ Vulkan functions (loaded at run time)
#define VK_GLOBAL_FUNCS(X) X(vkCreateInstance) X(vkEnumerateInstanceExtensionProperties) X(vkEnumerateInstanceVersion)
#define VK_INSTANCE_FUNCS(X)                                                                                            \
    X(vkDestroyInstance) X(vkEnumeratePhysicalDevices) X(vkGetPhysicalDeviceProperties) X(vkGetPhysicalDeviceProperties2) \
    X(vkGetPhysicalDeviceFeatures2) X(vkGetPhysicalDeviceQueueFamilyProperties) X(vkGetPhysicalDeviceMemoryProperties)  \
    X(vkGetPhysicalDeviceFormatProperties) X(vkCreateDevice) X(vkGetDeviceProcAddr)                                     \
    X(vkEnumerateDeviceExtensionProperties) X(vkGetPhysicalDeviceSurfaceSupportKHR)                                     \
    X(vkGetPhysicalDeviceSurfaceCapabilitiesKHR) X(vkGetPhysicalDeviceSurfaceFormatsKHR)                                \
    X(vkGetPhysicalDeviceSurfacePresentModesKHR) X(vkDestroySurfaceKHR)
#define VK_DEVICE_FUNCS(X)                                                                                              \
    X(vkGetDeviceQueue) X(vkDeviceWaitIdle) X(vkCreateSwapchainKHR) X(vkDestroySwapchainKHR) X(vkGetSwapchainImagesKHR)  \
    X(vkAcquireNextImageKHR) X(vkQueuePresentKHR) X(vkQueueSubmit) X(vkCreateCommandPool) X(vkResetCommandPool)         \
    X(vkAllocateCommandBuffers) X(vkBeginCommandBuffer) X(vkEndCommandBuffer) X(vkCreateFence) X(vkDestroyFence)        \
    X(vkWaitForFences) X(vkResetFences) X(vkGetFenceStatus) X(vkCreateSemaphore) X(vkDestroySemaphore)                  \
    X(vkAllocateMemory) X(vkFreeMemory) X(vkMapMemory) X(vkInvalidateMappedMemoryRanges) X(vkCreateBuffer)              \
    X(vkDestroyBuffer) X(vkGetBufferMemoryRequirements) X(vkBindBufferMemory) X(vkCreateImage) X(vkDestroyImage)        \
    X(vkGetImageMemoryRequirements) X(vkBindImageMemory) X(vkCreateImageView) X(vkDestroyImageView)                     \
    X(vkCreateBufferView) X(vkDestroyBufferView) X(vkCreateSampler) X(vkCreateShaderModule)                             \
    X(vkCreateDescriptorSetLayout) X(vkCreatePipelineLayout) X(vkCreateGraphicsPipelines) X(vkCreatePipelineCache)      \
    X(vkGetPipelineCacheData)                                                                                     \
    X(vkCmdPipelineBarrier) X(vkCmdCopyBufferToImage) X(vkCmdCopyImage) X(vkCmdCopyImageToBuffer) X(vkCmdBlitImage) X(vkCmdResolveImage)     \
    X(vkCmdClearColorImage) X(vkCmdClearDepthStencilImage) X(vkCmdBeginRendering) X(vkCmdEndRendering)                  \
    X(vkCmdBindPipeline) X(vkCmdSetViewport) X(vkCmdSetScissor) X(vkCmdBindVertexBuffers) X(vkCmdBindIndexBuffer)       \
    X(vkCmdDrawIndexed) X(vkCmdDraw) X(vkCmdPushDescriptorSetKHR) X(vkCreateQueryPool) X(vkDestroyQueryPool)        \
    X(vkResetQueryPool) X(vkCmdBeginQuery) X(vkCmdEndQuery) X(vkGetQueryPoolResults)

#define VK_DECLARE(name) static PFN_##name name = nullptr;
static PFN_vkGetInstanceProcAddr vkGetInstanceProcAddr = nullptr;
VK_GLOBAL_FUNCS(VK_DECLARE)
VK_INSTANCE_FUNCS(VK_DECLARE)
VK_DEVICE_FUNCS(VK_DECLARE)
#undef VK_DECLARE

extern std::string g_gpuDescription;   // for crash reports (crash_report.cpp)

namespace gfx_vk
{

namespace
{
constexpr int kFrames = 3;                       // frames the CPU may be ahead of the GPU
constexpr VkDeviceSize kStreamSize = 48u << 20;  // per frame: vertices, indices, constants, XF
constexpr VkDeviceSize kStagingSize = 32u << 20; // per frame: texture uploads

VkInstance s_instance = VK_NULL_HANDLE;
VkPhysicalDevice s_gpu = VK_NULL_HANDLE;
VkDevice s_dev = VK_NULL_HANDLE;
VkQueue s_queue = VK_NULL_HANDLE;
uint32_t s_queueFamily = 0;
// The queue that presents to the window: usually the drawing queue itself, but a GPU may
// present only from another queue family (as Dolphin allows: VulkanContext.cpp, the
// graphics and present queue families, two queues when they differ)
VkQueue s_presentQueue = VK_NULL_HANDLE;
uint32_t s_presentFamily = 0;
// read-backs in coherent memory instead of cached (ARM Mali: Dolphin's
// BUG_SLOW_CACHED_READBACK_MEMORY, VideoCommon/DriverDetails.h: cached memory is much slower
// for read-backs in Mali's Vulkan driver, high CPU in the kernel's cache invalidation)
bool s_coherentReadback = false;
VkSurfaceKHR s_surface = VK_NULL_HANDLE;
#ifdef _WIN32
bool s_hub = false;   // the frames go to the hub's shared textures (PresentToHub)
PFN_vkGetMemoryWin32HandlePropertiesKHR s_getHandleProps = nullptr;
#endif
VkPhysicalDeviceProperties s_props{};
VkPhysicalDeviceMemoryProperties s_memProps{};
GfxCaps s_caps;
bool s_dualSource = false;   // SV_Target1 blends as the second source
bool s_depthClamp = false;   // depth clamped instead of clipped, as D3D11 here
bool s_anisotropy = false;
bool s_queries = false;   // exact occlusion counts with resets from the CPU (Gfx_CreateQuery)

#define VK_CHECK(call)                                                                                                  \
    do                                                                                                                  \
    {                                                                                                                   \
        VkResult r_ = (call);                                                                                           \
        if (r_ != VK_SUCCESS) LOG_ERROR("Vulkan: {} failed ({})", #call, (int)r_);                                     \
    } while (0)

// ------------------------------------------------------------ memory: blocks of 64 MB, first fit
// (a Vulkan device allows only a few thousand allocations: textures share large blocks)
struct Allocation
{
    VkDeviceMemory memory = VK_NULL_HANDLE;
    VkDeviceSize offset = 0, size = 0;
    int block = -1;              // -1: its own allocation
    uint8_t* mapped = nullptr;   // host-visible memory, mapped
};

struct MemBlock
{
    VkDeviceMemory memory = VK_NULL_HANDLE;
    uint32_t type = 0;
    bool image = false;          // images and buffers in separate blocks (no granularity rules)
    VkDeviceSize size = 0;
    std::map<VkDeviceSize, VkDeviceSize> free;   // offset -> size
    uint8_t* mapped = nullptr;
};
std::vector<MemBlock> s_blocks;
std::mutex s_memLock;
constexpr VkDeviceSize kBlockSize = 64u << 20;

uint32_t FindMemoryType(uint32_t bits, VkMemoryPropertyFlags want, VkMemoryPropertyFlags fallback = 0)
{
    for (VkMemoryPropertyFlags w : { want, fallback })
    {
        if (!w) continue;
        for (uint32_t i = 0; i < s_memProps.memoryTypeCount; i++)
            if ((bits & (1u << i)) && (s_memProps.memoryTypes[i].propertyFlags & w) == w) return i;
    }
    return UINT32_MAX;
}

// dedicated: an allocation of its own (read-back memory, mapped and invalidated on its own)
bool Allocate(const VkMemoryRequirements& req, VkMemoryPropertyFlags want, bool image, Allocation& out,
              VkMemoryPropertyFlags fallback = 0, bool dedicated = false)
{
    uint32_t type = FindMemoryType(req.memoryTypeBits, want, fallback);
    if (type == UINT32_MAX)
    {
        LOG_ERROR("Vulkan: no memory type for {} bytes", req.size);
        return false;
    }
    bool host = s_memProps.memoryTypes[type].propertyFlags & VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT;
    auto own = [&] {
        VkMemoryAllocateInfo ai{ VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, nullptr, req.size, type };
        if (vkAllocateMemory(s_dev, &ai, nullptr, &out.memory) != VK_SUCCESS) return false;
        out.offset = 0;
        out.size = req.size;
        out.block = -1;
        out.mapped = nullptr;
        if (host) vkMapMemory(s_dev, out.memory, 0, VK_WHOLE_SIZE, 0, (void**)&out.mapped);
        return true;
    };
    if (dedicated || req.size > kBlockSize / 4) return own();
    std::lock_guard lk(s_memLock);
    auto tryBlock = [&](int bi) {
        MemBlock& b = s_blocks[bi];
        for (auto it = b.free.begin(); it != b.free.end(); ++it)
        {
            VkDeviceSize start = (it->first + req.alignment - 1) / req.alignment * req.alignment;
            VkDeviceSize end = it->first + it->second;
            if (start + req.size > end) continue;
            VkDeviceSize before = start - it->first, after = end - (start + req.size), base = it->first;
            b.free.erase(it);
            if (before) b.free[base] = before;
            if (after) b.free[start + req.size] = after;
            out = { b.memory, start, req.size, bi, b.mapped ? b.mapped + start : nullptr };
            return true;
        }
        return false;
    };
    for (int i = 0; i < (int)s_blocks.size(); i++)
        if (s_blocks[i].type == type && s_blocks[i].image == image && tryBlock(i)) return true;
    MemBlock b;
    b.type = type;
    b.image = image;
    b.size = kBlockSize;
    VkMemoryAllocateInfo ai{ VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, nullptr, kBlockSize, type };
    if (vkAllocateMemory(s_dev, &ai, nullptr, &b.memory) != VK_SUCCESS)
    {
        LOG_ERROR("Vulkan: out of memory ({} MB blocks: {})", kBlockSize >> 20, s_blocks.size());
        return false;
    }
    if (host) vkMapMemory(s_dev, b.memory, 0, VK_WHOLE_SIZE, 0, (void**)&b.mapped);
    b.free[0] = kBlockSize;
    s_blocks.push_back(std::move(b));
    return tryBlock((int)s_blocks.size() - 1);
}

void Free(Allocation& a)
{
    if (!a.memory) return;
    if (a.block < 0)
        vkFreeMemory(s_dev, a.memory, nullptr);
    else
    {
        std::lock_guard lk(s_memLock);
        auto& f = s_blocks[a.block].free;
        VkDeviceSize off = a.offset, size = a.size;
        // merge with the free ranges on each side
        auto next = f.lower_bound(off);
        if (next != f.end() && next->first == off + size)
        {
            size += next->second;
            next = f.erase(next);
        }
        if (next != f.begin())
        {
            auto prev = std::prev(next);
            if (prev->first + prev->second == off)
            {
                off = prev->first;
                size += prev->second;
                f.erase(prev);
            }
        }
        f[off] = size;
    }
    a = {};
}

// A buffer with its memory (host-visible ones mapped)
struct Buffer
{
    VkBuffer buffer = VK_NULL_HANDLE;
    Allocation mem;
};

bool CreateBuffer(VkDeviceSize size, VkBufferUsageFlags usage, VkMemoryPropertyFlags want, Buffer& out,
                  VkMemoryPropertyFlags fallback = 0, bool dedicated = false)
{
    VkBufferCreateInfo bi{ VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO };
    bi.size = size;
    bi.usage = usage;
    if (vkCreateBuffer(s_dev, &bi, nullptr, &out.buffer) != VK_SUCCESS) return false;
    VkMemoryRequirements req;
    vkGetBufferMemoryRequirements(s_dev, out.buffer, &req);
    if (!Allocate(req, want, false, out.mem, fallback, dedicated)) return false;
    vkBindBufferMemory(s_dev, out.buffer, out.mem.memory, out.mem.offset);
    return true;
}

void DestroyBuffer(Buffer& b)
{
    if (b.buffer) vkDestroyBuffer(s_dev, b.buffer, nullptr);
    Free(b.mem);
    b.buffer = VK_NULL_HANDLE;
}

// ------------------------------------------------------------ frames in flight
struct Ring
{
    Buffer buf;
    VkDeviceSize size = 0, pos = 0;
    // room for n bytes at the given alignment: the offset, or UINT64_MAX when full
    VkDeviceSize Take(VkDeviceSize n, VkDeviceSize align)
    {
        VkDeviceSize at = (pos + align - 1) / align * align;
        if (at + n > size) return UINT64_MAX;
        pos = at + n;
        return at;
    }
};

struct Frame
{
    VkCommandPool pool = VK_NULL_HANDLE;
    VkCommandBuffer upload = VK_NULL_HANDLE;   // texture uploads, run before draw
    VkCommandBuffer draw = VK_NULL_HANDLE;
    VkFence fence = VK_NULL_HANDLE;
    VkSemaphore acquired = VK_NULL_HANDLE;     // the swap chain image is ready
    bool pending = false;                      // submitted, fence not yet waited for
    uint64_t serial = 0;                       // which submission it is
    bool uploadUsed = false;
    Ring stream, staging;
    std::vector<std::function<void()>> destroy;   // once the GPU is done with this frame
    // XF memory slots at the start of the stream ring, each with a texel view made once at
    // start-up: a draw after an XF change takes the next slot instead of creating (and later
    // destroying) a buffer view each time (TTYD: ~190 a frame, real driver work on a phone)
    std::vector<VkBufferView> xfViews;
    uint32_t xfUsed = 0;
};
constexpr uint32_t kXfSlots = 512;   // per submission; past it, a view is made as before
VkDeviceSize s_xfSlotBytes = 0;      // kXfPackedWords floats, rounded to the texel offset alignment
Frame s_frames[kFrames];
int s_frame = 0;
uint64_t s_serial = 1;            // the submission being recorded
uint64_t s_completedSerial = 0;   // every submission up to this one is done

Frame& Cur() { return s_frames[s_frame]; }

void BeginCommandBuffers(Frame& f)
{
    VkCommandBufferBeginInfo bi{ VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO };
    bi.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
    vkBeginCommandBuffer(f.upload, &bi);
    vkBeginCommandBuffer(f.draw, &bi);
    f.uploadUsed = false;
    f.stream.pos = f.xfViews.size() * s_xfSlotBytes;   // (the XF slots stay at the start)
    f.xfUsed = 0;
    f.staging.pos = 0;
    f.serial = s_serial;
}

// Waits for a frame's work and releases what it used
void Retire(Frame& f)
{
    if (!f.pending) return;
    {
        // (Show graphics statistics: a submission slot the GPU hasn't finished with yet)
        GxTimer t(GxStep::GpuWait);
        vkWaitForFences(s_dev, 1, &f.fence, VK_TRUE, UINT64_MAX);
    }
    vkResetFences(s_dev, 1, &f.fence);
    f.pending = false;
    s_completedSerial = std::max(s_completedSerial, f.serial);
    for (auto& d : f.destroy) d();
    f.destroy.clear();
}

// Destroys something once the GPU has finished the frame being recorded
void Defer(std::function<void()> fn) { Cur().destroy.push_back(std::move(fn)); }

// A full barrier: everything before is done and visible to everything after
void FullBarrier(VkCommandBuffer cb)
{
    VkMemoryBarrier mb{ VK_STRUCTURE_TYPE_MEMORY_BARRIER };
    mb.srcAccessMask = VK_ACCESS_MEMORY_WRITE_BIT;
    mb.dstAccessMask = VK_ACCESS_MEMORY_READ_BIT | VK_ACCESS_MEMORY_WRITE_BIT;
    vkCmdPipelineBarrier(cb, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, 0, 1, &mb, 0,
                         nullptr, 0, nullptr);
}

// ------------------------------------------------------------ textures
struct VkTex : GfxTexture
{
    VkImage image = VK_NULL_HANDLE;
    VkImageView view = VK_NULL_HANDLE;
    VkImageView attachView = VK_NULL_HANDLE;   // a 24-bit depth target's view of both its parts, to draw to
    Allocation mem;
    VkFormat vkFormat = VK_FORMAT_UNDEFINED;
    VkImageAspectFlags aspect = VK_IMAGE_ASPECT_COLOR_BIT;
    uint64_t lastUse = 0;   // the submission that last used it in its draws
    ~VkTex() override
    {
        // (the GPU may still be using it: destroyed with the frame being recorded)
        VkImage i = image;
        VkImageView v = view, a = attachView;
        Allocation m = mem;
        Defer([i, v, a, m]() mutable {
            if (a) vkDestroyImageView(s_dev, a, nullptr);
            if (v) vkDestroyImageView(s_dev, v, nullptr);
            if (i) vkDestroyImage(s_dev, i, nullptr);
            Free(m);
        });
    }
};
VkTex* V(GfxTexture* t) { return static_cast<VkTex*>(t); }

// The format of the EFB's depth (GfxFormat::Depth32): 32-bit float, except on Qualcomm's
// Android drivers, where clearing a 32-bit depth buffer has no effect. Dolphin works around it
// with a 24-bit depth buffer (DriverDetails BUG_BROKEN_D32F_CLEAR: "32-bit depth clears are
// broken in the Adreno Vulkan driver, and have no effect. To work around this, we use a D24_S8
// buffer instead"), and so does this (ChooseDepthFormat); its read-backs turn the 24-bit values
// into the floats the renderer reads (Gfx_MapReadback).
VkFormat s_depthFormat = VK_FORMAT_D32_SFLOAT;

bool HasStencil(VkFormat f) { return f == VK_FORMAT_D24_UNORM_S8_UINT; }

VkFormat ToVk(GfxFormat f)
{
    switch (f)
    {
    case GfxFormat::RGBA8: return VK_FORMAT_R8G8B8A8_UNORM;
    case GfxFormat::Depth32: return s_depthFormat;
    case GfxFormat::R32F: return VK_FORMAT_R32_SFLOAT;
    case GfxFormat::BC1: return VK_FORMAT_BC1_RGBA_UNORM_BLOCK;
    case GfxFormat::BC2: return VK_FORMAT_BC2_UNORM_BLOCK;
    case GfxFormat::BC3: return VK_FORMAT_BC3_UNORM_BLOCK;
    case GfxFormat::BC7: return VK_FORMAT_BC7_UNORM_BLOCK;
    }
    return VK_FORMAT_R8G8B8A8_UNORM;
}

bool IsBC(GfxFormat f) { return f >= GfxFormat::BC1; }

// bytes of one level: 4 per pixel, or whole 4x4 blocks
VkDeviceSize LevelBytes(GfxFormat f, uint32_t w, uint32_t h, uint32_t& pitch)
{
    if (!IsBC(f))
    {
        pitch = w * 4;
        return (VkDeviceSize)pitch * h;
    }
    uint32_t bw = std::max(1u, (w + 3) / 4), bh = std::max(1u, (h + 3) / 4);
    pitch = bw * (f == GfxFormat::BC1 ? 8 : 16);
    return (VkDeviceSize)pitch * bh;
}

VkImageSubresourceRange Range(VkTex* t, uint32_t levels = VK_REMAINING_MIP_LEVELS)
{
    return { t->aspect, 0, levels, 0, t->layers };   // (every layer: cube maps and arrays have more)
}

// Host memory for an upload of n bytes: in this frame's staging ring, or a buffer of its own
uint8_t* Staging(VkDeviceSize n, VkBuffer& buffer, VkDeviceSize& offset)
{
    Ring& r = Cur().staging;
    offset = r.Take(n, 16);
    if (offset != UINT64_MAX)
    {
        buffer = r.buf.buffer;
        return r.buf.mem.mapped + offset;
    }
    Buffer* b = new Buffer();
    if (!CreateBuffer(n, VK_BUFFER_USAGE_TRANSFER_SRC_BIT, VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT, *b))
    {
        delete b;
        return nullptr;
    }
    Defer([b] {
        DestroyBuffer(*b);
        delete b;
    });
    buffer = b->buffer;
    offset = 0;
    return b->mem.mapped;
}

// The render pass in progress (dynamic rendering), and what the next draws go to
VkTex* s_color = nullptr;
VkTex* s_depth = nullptr;
bool s_rendering = false;

void EndRendering()
{
    if (!s_rendering) return;
    vkCmdEndRendering(Cur().draw);
    FullBarrier(Cur().draw);   // what was drawn is visible to copies and to sampling
    s_rendering = false;
}

// The command buffer to change a texture's contents in: the frame's uploads (run before its
// draws) unless the draws already used the texture, then the draws themselves, in order
VkCommandBuffer ContentsCommands(VkTex* t)
{
    if (t->lastUse == s_serial)
    {
        EndRendering();
        return Cur().draw;
    }
    Cur().uploadUsed = true;
    return Cur().upload;
}

void ImageToGeneral(VkCommandBuffer cb, VkTex* t)
{
    VkImageMemoryBarrier ib{ VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER };
    ib.srcAccessMask = 0;
    ib.dstAccessMask = VK_ACCESS_MEMORY_READ_BIT | VK_ACCESS_MEMORY_WRITE_BIT;
    ib.oldLayout = VK_IMAGE_LAYOUT_UNDEFINED;
    ib.newLayout = VK_IMAGE_LAYOUT_GENERAL;
    ib.srcQueueFamilyIndex = ib.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    ib.image = t->image;
    ib.subresourceRange = Range(t);
    // (a depth/stencil image's layout covers both of its parts; everything else uses its depth)
    if (HasStencil(t->vkFormat)) ib.subresourceRange.aspectMask |= VK_IMAGE_ASPECT_STENCIL_BIT;
    vkCmdPipelineBarrier(cb, VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, 0, 0, nullptr, 0,
                         nullptr, 1, &ib);
}

// Copies level data (rows packed) from host memory into the image
// levelData: `levels` pointers per layer, layer by layer (levelData[layer * levels + level]; a
// texture of one layer: just its levels)
void UploadLevels(VkCommandBuffer cb, VkTex* t, const void* const* levelData, uint32_t levels)
{
    std::vector<VkBufferImageCopy> regions;
    // all levels of all layers in one staging allocation
    VkDeviceSize total = 0;
    uint32_t pitch;
    for (uint32_t i = 0, w = t->w, h = t->h; i < levels; i++, w = std::max(1u, w / 2), h = std::max(1u, h / 2))
        total += (LevelBytes(t->format, w, h, pitch) + 15) & ~15ull;
    total *= t->layers;
    VkBuffer buffer;
    VkDeviceSize offset;
    uint8_t* dst = Staging(total, buffer, offset);
    if (!dst) return;
    VkDeviceSize at = 0;
    for (uint32_t a = 0; a < t->layers; a++)
        for (uint32_t i = 0, w = t->w, h = t->h; i < levels; i++, w = std::max(1u, w / 2), h = std::max(1u, h / 2))
        {
            VkDeviceSize n = LevelBytes(t->format, w, h, pitch);
            const void* src = levelData[a * levels + i];
            if (src)
            {
                memcpy(dst + at, src, n);
                VkBufferImageCopy c{};
                c.bufferOffset = offset + at;
                c.imageSubresource = { t->aspect, i, a, 1 };   // (level i of layer a)
                c.imageExtent = { w, h, 1 };
                regions.push_back(c);
            }
            at += (n + 15) & ~15ull;
        }
    if (!regions.empty())
        vkCmdCopyBufferToImage(cb, buffer, t->image, VK_IMAGE_LAYOUT_GENERAL, (uint32_t)regions.size(), regions.data());
    FullBarrier(cb);
}

// The levels below the first, each a linear half-size blit of the one above (texture packs)
void GenerateMips(VkCommandBuffer cb, VkTex* t)
{
    for (uint32_t i = 1, w = t->w, h = t->h; i < t->levels; i++)
    {
        uint32_t nw = std::max(1u, w / 2), nh = std::max(1u, h / 2);
        VkImageBlit b{};
        b.srcSubresource = { t->aspect, i - 1, 0, 1 };
        b.srcOffsets[1] = { (int32_t)w, (int32_t)h, 1 };
        b.dstSubresource = { t->aspect, i, 0, 1 };
        b.dstOffsets[1] = { (int32_t)nw, (int32_t)nh, 1 };
        vkCmdBlitImage(cb, t->image, VK_IMAGE_LAYOUT_GENERAL, t->image, VK_IMAGE_LAYOUT_GENERAL, 1, &b, VK_FILTER_LINEAR);
        FullBarrier(cb);
        w = nw;
        h = nh;
    }
}
}   // namespace

void Gfx_Release(GfxTexture* t)
{
    if (t && t->refs.fetch_sub(1, std::memory_order_acq_rel) == 1) delete t;
}

// Gfx_CreateTexture, with samples > 1 Gfx_CreateMultisampled, and with layers (and
// GfxTex_CubeMap / GfxTex_Array) Gfx_CreateLayered
GfxTexture* MakeTexture(uint32_t w, uint32_t h, uint32_t levels, GfxFormat format, uint32_t flags, const void* const* levelData,
                        uint32_t samples, uint32_t layers = 1)
{
    auto* t = new VkTex();
    t->w = w;
    t->h = h;
    t->layers = layers;
    t->format = format;
    t->flags = flags;
    t->samples = samples;
    bool genMips = flags & GfxTex_GenerateMips;
    if (genMips)
    {
        levels = 1;
        for (uint32_t m = std::max(w, h); m > 1; m /= 2) levels++;
    }
    t->levels = levels;
    t->vkFormat = ToVk(format);
    t->aspect = format == GfxFormat::Depth32 ? VK_IMAGE_ASPECT_DEPTH_BIT : VK_IMAGE_ASPECT_COLOR_BIT;
    VkImageCreateInfo ci{ VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO };
    ci.imageType = VK_IMAGE_TYPE_2D;
    ci.format = t->vkFormat;
    ci.extent = { w, h, 1 };
    ci.mipLevels = levels;
    ci.arrayLayers = layers;
    // (a cube map's image must say so, or no cube view of it can be made)
    if (flags & GfxTex_CubeMap) ci.flags |= VK_IMAGE_CREATE_CUBE_COMPATIBLE_BIT;
    ci.samples = (VkSampleCountFlagBits)samples;
    ci.tiling = VK_IMAGE_TILING_OPTIMAL;
    ci.usage = VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT;
    if (flags & GfxTex_RenderTarget) ci.usage |= VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT;
    if (flags & GfxTex_DepthTarget) ci.usage |= VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT;
    ci.initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;
    if (vkCreateImage(s_dev, &ci, nullptr, &t->image) != VK_SUCCESS)
    {
        LOG_ERROR("Vulkan: cannot make a {}x{} texture (format {})", w, h, (int)format);
        t->image = VK_NULL_HANDLE;
        delete t;
        return nullptr;
    }
    VkMemoryRequirements req;
    vkGetImageMemoryRequirements(s_dev, t->image, &req);
    if (!Allocate(req, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT, true, t->mem, VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT))
    {
        delete t;
        return nullptr;
    }
    vkBindImageMemory(s_dev, t->image, t->mem.memory, t->mem.offset);
    VkImageViewCreateInfo vi{ VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO };
    vi.image = t->image;
    // (the view's type is what the shader's image type must match: vkd3d-shader declares a
    // TextureCube / Texture2DArray as a Cube / arrayed 2D image)
    vi.viewType = (flags & GfxTex_CubeMap) ? VK_IMAGE_VIEW_TYPE_CUBE
                : (flags & GfxTex_Array)   ? VK_IMAGE_VIEW_TYPE_2D_ARRAY
                                           : VK_IMAGE_VIEW_TYPE_2D;
    vi.format = t->vkFormat;
    vi.subresourceRange = Range(t);
    vkCreateImageView(s_dev, &vi, nullptr, &t->view);
    // (sampled through its depth only; drawn to through a view of depth and stencil, as an
    // attachment of a depth/stencil format has both)
    if (HasStencil(t->vkFormat) && (flags & GfxTex_DepthTarget))
    {
        vi.subresourceRange.aspectMask = VK_IMAGE_ASPECT_DEPTH_BIT | VK_IMAGE_ASPECT_STENCIL_BIT;
        vkCreateImageView(s_dev, &vi, nullptr, &t->attachView);
    }
    // to GENERAL (it stays there), and its data, in the frame's uploads
    Cur().uploadUsed = true;
    VkCommandBuffer cb = Cur().upload;
    ImageToGeneral(cb, t);
    if (levelData)
    {
        UploadLevels(cb, t, levelData, genMips ? 1 : levels);
        if (genMips) GenerateMips(cb, t);
    }
    return t;
}

GfxTexture* Gfx_CreateTexture(uint32_t w, uint32_t h, uint32_t levels, GfxFormat format, uint32_t flags, const void* const* levelData)
{
    return MakeTexture(w, h, levels, format, flags, levelData, 1);
}

// A cube map or 2D array (graphics mods' material textures; Dolphin's VKTexture with
// Texture_CubeMap / Texture_2DArray): only sampled, every level of every layer given
GfxTexture* Gfx_CreateLayered(uint32_t w, uint32_t h, uint32_t levels, uint32_t layers, GfxFormat format, uint32_t flags,
                              const void* const* levelData)
{
    if ((flags & GfxTex_CubeMap) && layers != 6) return nullptr;
    return MakeTexture(w, h, levels, format, flags & (GfxTex_CubeMap | GfxTex_Array), levelData, 1, layers);
}

GfxTexture* Gfx_CreateMultisampled(uint32_t w, uint32_t h, GfxFormat format, uint32_t flags, uint32_t samples)
{
    return MakeTexture(w, h, 1, format, flags, nullptr, samples);
}

void Gfx_ResolveTexture(GfxTexture* dst, GfxTexture* src)
{
    // (the samples averaged by the hardware, as Dolphin's VKTexture::ResolveFromTexture)
    EndRendering();
    VkTex *d = V(dst), *s = V(src);
    VkImageResolve r{};
    r.srcSubresource = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1 };
    r.dstSubresource = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1 };
    r.extent = { std::min(d->w, s->w), std::min(d->h, s->h), 1 };
    VkCommandBuffer cb = Cur().draw;
    vkCmdResolveImage(cb, s->image, VK_IMAGE_LAYOUT_GENERAL, d->image, VK_IMAGE_LAYOUT_GENERAL, 1, &r);
    FullBarrier(cb);
    s->lastUse = d->lastUse = s_serial;
}

void Gfx_UpdateTexture(GfxTexture* tex, const void* data, uint32_t pitch)
{
    VkTex* t = V(tex);
    uint32_t packed;
    VkDeviceSize n = LevelBytes(t->format, t->w, t->h, packed);
    std::vector<uint8_t> rows;
    if (pitch != packed)
    {
        // repack the rows (the upload copies tightly packed rows)
        uint32_t lines = (uint32_t)(n / packed);
        rows.resize(n);
        for (uint32_t y = 0; y < lines; y++) memcpy(rows.data() + (size_t)y * packed, (const uint8_t*)data + (size_t)y * pitch, packed);
        data = rows.data();
    }
    const void* lv[1] = { data };
    UploadLevels(ContentsCommands(t), t, lv, 1);
}

void Gfx_UploadLevels(GfxTexture* tex, const void* const* levelData, uint32_t levels)
{
    VkTex* t = V(tex);
    // (the frame's upload commands, unless this frame already drew with it: then in order after
    // those draws, ContentsCommands)
    UploadLevels(ContentsCommands(t), t, levelData, std::min(levels, t->levels));
}

void Gfx_CopyTexture(GfxTexture* dst, uint32_t dx, uint32_t dy, GfxTexture* src, uint32_t sx, uint32_t sy, uint32_t w, uint32_t h)
{
    EndRendering();
    VkTex *d = V(dst), *s = V(src);
    VkImageCopy c{};
    c.srcSubresource = { s->aspect, 0, 0, 1 };
    c.srcOffset = { (int32_t)sx, (int32_t)sy, 0 };
    c.dstSubresource = { d->aspect, 0, 0, 1 };
    c.dstOffset = { (int32_t)dx, (int32_t)dy, 0 };
    c.extent = { w, h, 1 };
    VkCommandBuffer cb = Cur().draw;
    vkCmdCopyImage(cb, s->image, VK_IMAGE_LAYOUT_GENERAL, d->image, VK_IMAGE_LAYOUT_GENERAL, 1, &c);
    FullBarrier(cb);
    s->lastUse = d->lastUse = s_serial;
}

void Gfx_ClearColor(GfxTexture* tex, const float rgba[4])
{
    EndRendering();
    VkTex* t = V(tex);
    VkClearColorValue v;
    memcpy(v.float32, rgba, 16);
    VkImageSubresourceRange r = Range(t, 1);
    vkCmdClearColorImage(Cur().draw, t->image, VK_IMAGE_LAYOUT_GENERAL, &v, 1, &r);
    FullBarrier(Cur().draw);
    t->lastUse = s_serial;
}

void Gfx_ClearDepth(GfxTexture* tex, float depth)
{
    EndRendering();
    VkTex* t = V(tex);
    VkClearDepthStencilValue v{ depth, 0 };
    VkImageSubresourceRange r = Range(t, 1);
    vkCmdClearDepthStencilImage(Cur().draw, t->image, VK_IMAGE_LAYOUT_GENERAL, &v, 1, &r);
    FullBarrier(Cur().draw);
    t->lastUse = s_serial;
}

// ------------------------------------------------------------ submitting
namespace
{
VkPipeline s_boundPipeline = VK_NULL_HANDLE;
bool s_dynamicDirty = true;      // viewport and scissor to set again (a new command buffer)
bool s_xfDirty = true;           // the XF memory to put in this frame's ring again
void NewCommandBufferState()
{
    s_boundPipeline = VK_NULL_HANDLE;
    s_dynamicDirty = true;
    s_xfDirty = true;
}

// Submits the frame being recorded (uploads, then draws) and starts the next one
// next: chained to the submit (the hub's keyed mutexes, PresentToHub)
void SubmitAndAdvance(VkSemaphore wait, VkSemaphore signal, const void* next = nullptr)
{
    EndRendering();
    Frame& f = Cur();
    FullBarrier(f.upload);
    vkEndCommandBuffer(f.upload);
    vkEndCommandBuffer(f.draw);
    VkCommandBuffer cbs[2] = { f.upload, f.draw };
    VkPipelineStageFlags waitStage = VK_PIPELINE_STAGE_ALL_COMMANDS_BIT;
    VkSubmitInfo si{ VK_STRUCTURE_TYPE_SUBMIT_INFO, next };
    si.waitSemaphoreCount = wait ? 1 : 0;
    si.pWaitSemaphores = &wait;
    si.pWaitDstStageMask = &waitStage;
    si.commandBufferCount = 2;
    si.pCommandBuffers = cbs;
    si.signalSemaphoreCount = signal ? 1 : 0;
    si.pSignalSemaphores = &signal;
    VkResult r = vkQueueSubmit(s_queue, 1, &si, f.fence);
    if (r != VK_SUCCESS)
    {
        static int n = 0;
        if (n++ < 5) LOG_ERROR("Vulkan: vkQueueSubmit failed ({}){}", (int)r, r == VK_ERROR_DEVICE_LOST ? ": the GPU device was lost" : "");
    }
    f.pending = r == VK_SUCCESS;
    s_serial++;
    s_frame = (s_frame + 1) % kFrames;
    Frame& n = Cur();
    Retire(n);
    vkResetCommandPool(s_dev, n.pool, 0);
    BeginCommandBuffers(n);
    NewCommandBufferState();
}

// Submits without presenting and waits until the GPU has done it all (reading back now)
void FlushAndWait()
{
    int submitted = s_frame;
    SubmitAndAdvance(VK_NULL_HANDLE, VK_NULL_HANDLE);
    Retire(s_frames[submitted]);
}

// Notes the frames the GPU has finished, without waiting
void PollFrames()
{
    for (Frame& f : s_frames)
        if (f.pending && vkGetFenceStatus(s_dev, f.fence) == VK_SUCCESS) Retire(f);
}
}   // namespace

// ------------------------------------------------------------ reading back
// The memory read-back buffers want: cached (fast for the CPU to read), or coherent on ARM
// Mali (s_coherentReadback: Dolphin's BUG_SLOW_CACHED_READBACK_MEMORY). Any host-visible
// memory is the fallback either way.
static VkMemoryPropertyFlags ReadbackMemory()
{
    return VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT |
           (s_coherentReadback ? VK_MEMORY_PROPERTY_HOST_COHERENT_BIT : VK_MEMORY_PROPERTY_HOST_CACHED_BIT);
}

bool Gfx_ReadTexture(GfxTexture* tex, std::vector<uint8_t>& out, uint32_t& pitch)
{
    VkTex* t = V(tex);
    if (IsBC(t->format)) return false;
    EndRendering();
    pitch = t->w * 4;
    VkDeviceSize n = (VkDeviceSize)pitch * t->h;
    Buffer b;
    if (!CreateBuffer(n, VK_BUFFER_USAGE_TRANSFER_DST_BIT, ReadbackMemory(), b, VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT, true))
        return false;
    VkBufferImageCopy c{};
    c.imageSubresource = { t->aspect, 0, 0, 1 };
    c.imageExtent = { t->w, t->h, 1 };
    vkCmdCopyImageToBuffer(Cur().draw, t->image, VK_IMAGE_LAYOUT_GENERAL, b.buffer, 1, &c);
    FullBarrier(Cur().draw);
    FlushAndWait();
    VkMappedMemoryRange mr{ VK_STRUCTURE_TYPE_MAPPED_MEMORY_RANGE, nullptr, b.mem.memory, 0, VK_WHOLE_SIZE };
    vkInvalidateMappedMemoryRanges(s_dev, 1, &mr);
    out.assign(b.mem.mapped, b.mem.mapped + n);
    DestroyBuffer(b);
    return true;
}

struct Readback : ::GfxReadback
{
    Buffer buf;
    uint32_t w = 0, h = 0;
    uint64_t serial = 0;   // the submission with the copy (0: none)
    bool d24 = false;      // a copy of a 24-bit depth buffer: made floats when mapped
};

GfxReadback* Gfx_CreateReadback(GfxFormat, uint32_t w, uint32_t h)
{
    auto* r = new Readback();
    r->w = w;
    r->h = h;
    CreateBuffer((VkDeviceSize)w * h * 4, VK_BUFFER_USAGE_TRANSFER_DST_BIT, ReadbackMemory(), r->buf,
                 VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT, true);
    return r;
}

void Gfx_StartReadback(GfxReadback* rb, GfxTexture* src)
{
    auto* r = static_cast<Readback*>(rb);
    if (!r->buf.buffer) return;
    EndRendering();
    VkTex* t = V(src);
    VkBufferImageCopy c{};
    c.imageSubresource = { t->aspect, 0, 0, 1 };
    c.imageExtent = { std::min(r->w, t->w), std::min(r->h, t->h), 1 };
    c.bufferRowLength = r->w;
    vkCmdCopyImageToBuffer(Cur().draw, t->image, VK_IMAGE_LAYOUT_GENERAL, r->buf.buffer, 1, &c);
    FullBarrier(Cur().draw);
    t->lastUse = s_serial;
    r->serial = s_serial;
    r->d24 = t->vkFormat == VK_FORMAT_D24_UNORM_S8_UINT;
}

bool Gfx_MapReadback(GfxReadback* rb, const uint8_t*& data, uint32_t& pitch, bool wait)
{
    auto* r = static_cast<Readback*>(rb);
    if (!r->serial) return false;
    if (r->serial > s_completedSerial) PollFrames();
    if (wait && r->serial > s_completedSerial)
    {
        if (r->serial == s_serial) FlushAndWait();   // (the copy is in what is being recorded)
        else
            for (Frame& f : s_frames)   // (or in a submission the GPU is still on)
                if (f.pending && f.serial <= r->serial)
                {
                    vkWaitForFences(s_dev, 1, &f.fence, VK_TRUE, UINT64_MAX);
                    Retire(f);
                }
    }
    if (r->serial > s_completedSerial) return false;
    VkMappedMemoryRange mr{ VK_STRUCTURE_TYPE_MAPPED_MEMORY_RANGE, nullptr, r->buf.mem.memory, 0, VK_WHOLE_SIZE };
    vkInvalidateMappedMemoryRanges(s_dev, 1, &mr);
    data = r->buf.mem.mapped;
    pitch = r->w * 4;
    if (r->d24)
    {
        // a 24-bit depth copy holds the depth in each 32-bit word's low 24 bits (its top 8 are
        // undefined): the float 0..1 the renderer reads from a 32-bit float depth buffer
        auto* p = (uint32_t*)r->buf.mem.mapped;
        for (size_t i = 0, n = (size_t)r->w * r->h; i < n; i++)
        {
            float f = (float)(p[i] & 0xFFFFFF) / 16777215.0f;
            memcpy(&p[i], &f, 4);
        }
        r->d24 = false;   // (once per copy)
    }
    return true;
}

void Gfx_UnmapReadback(GfxReadback*) {}

void Gfx_ReleaseReadback(GfxReadback* rb)
{
    auto* r = static_cast<Readback*>(rb);
    // a copy into it still on the GPU: wait for it (only when the EFB's size changes)
    if (r->serial > s_completedSerial) vkDeviceWaitIdle(s_dev);
    PollFrames();
    DestroyBuffer(r->buf);
    delete r;
}

// ------------------------------------------------------------ shaders: HLSL -> DXBC -> SPIR-V
namespace
{
struct VkShader
{
    GfxStage stage;
    VkShaderModule module = VK_NULL_HANDLE;
    // vertex shaders: each input's location and the vertex element it reads (gfx.h GfxVtx_*;
    // where it is in the vertex depends on the draw's vertex mask: CreatePipeline)
    struct Input { uint32_t location, element; };
    std::vector<Input> inputs;
    bool combinedSamplers = false;   // native_shader.h kNativeCombinedSamplers: s_combinedPipeLayout
};

VkFormat VertexElementFormat(uint32_t e)
{
    return e < 4 ? VK_FORMAT_R32G32B32_SFLOAT : e < 6 ? VK_FORMAT_R8G8B8A8_UNORM : e < 14 ? VK_FORMAT_R32G32_SFLOAT : VK_FORMAT_R32G32B32_UINT;
}

// D3D registers -> the bindings of the descriptor set (see the top of the file)
std::vector<vkd3d_shader_resource_binding> ShaderBindings()
{
    std::vector<vkd3d_shader_resource_binding> b;
    auto add = [&](vkd3d_shader_descriptor_type type, unsigned reg, vkd3d_shader_visibility vis, unsigned flags, unsigned binding) {
        vkd3d_shader_resource_binding r{};
        r.type = type;
        r.register_space = 0;
        r.register_index = reg;
        r.shader_visibility = vis;
        r.flags = flags;
        r.binding = { 0, binding, 1 };
        b.push_back(r);
    };
    add(VKD3D_SHADER_DESCRIPTOR_TYPE_CBV, 0, VKD3D_SHADER_VISIBILITY_VERTEX, VKD3D_SHADER_BINDING_FLAG_BUFFER, 0);
    add(VKD3D_SHADER_DESCRIPTOR_TYPE_CBV, 0, VKD3D_SHADER_VISIBILITY_PIXEL, VKD3D_SHADER_BINDING_FLAG_BUFFER, 1);
    add(VKD3D_SHADER_DESCRIPTOR_TYPE_SRV, 0, VKD3D_SHADER_VISIBILITY_VERTEX, VKD3D_SHADER_BINDING_FLAG_BUFFER, 2);
    // the same XF memory as pixel t8 (per-pixel lighting reads the lights)
    add(VKD3D_SHADER_DESCRIPTOR_TYPE_SRV, 8, VKD3D_SHADER_VISIBILITY_PIXEL, VKD3D_SHADER_BINDING_FLAG_BUFFER, 2);
    for (unsigned i = 0; i < 8; i++)
    {
        add(VKD3D_SHADER_DESCRIPTOR_TYPE_SRV, i, VKD3D_SHADER_VISIBILITY_PIXEL, VKD3D_SHADER_BINDING_FLAG_IMAGE, 3 + i);
        add(VKD3D_SHADER_DESCRIPTOR_TYPE_SAMPLER, i, VKD3D_SHADER_VISIBILITY_PIXEL, 0, 11 + i);
    }
    return b;
}
}   // namespace

// The same DXBC as the D3D11 backend: the shader cache's files are shared between them
// (the native shaders' SPIR-V has names of its own)
const char* Gfx_ShaderTag(GfxStage stage)
{
    if (ShaderIsGlsl()) return stage == GfxStage::Vertex ? kNativeVertexTag : kNativePixelTag;
    return stage == GfxStage::Vertex ? "vs_5_0" : "ps_5_0";
}

bool Gfx_CompileShader(GfxStage stage, const std::string& source, const char* entry, std::vector<uint8_t>& code, std::string& error)
{
    if (Native_IsGlsl(source)) return Native_CompileGlsl(stage, source, true, code, error);
    return Vkd3d_CompileHLSL(stage, source, entry, code, error);
}

bool Gfx_ShaderCodeValid(GfxStage, const std::vector<uint8_t>& code) { return Native_IsCode(code) ? Native_CodeValid(code) : Vkd3d_DXBCValid(code); }

// The module of finished SPIR-V; a shader the driver refuses is logged and deleted (nullptr)
static GfxShader* MakeModule(VkShader* sh, const void* spirv, size_t bytes)
{
    VkShaderModuleCreateInfo mi{ VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO };
    mi.codeSize = bytes;
    mi.pCode = (const uint32_t*)spirv;
    VkResult r = vkCreateShaderModule(s_dev, &mi, nullptr, &sh->module);
    if (r == VK_SUCCESS) return (GfxShader*)sh;
    LOG_ERROR("Vulkan: vkCreateShaderModule failed ({})", (int)r);
    delete sh;
    return nullptr;
}

GfxShader* Gfx_CreateShader(GfxStage stage, std::vector<uint8_t>& code)
{
    static const std::vector<vkd3d_shader_resource_binding> bindings = ShaderBindings();
    auto* sh = new VkShader();
    sh->stage = stage;
    if (Native_IsCode(code))   // (native_shader.h: SPIR-V as it is; an input's location is its element)
    {
        const NativeShaderHeader& header = Native_Header(code);
        sh->combinedSamplers = header.shaderInterface.textures & kNativeCombinedSamplers;
        for (uint32_t element = 0; element < GfxVtx_Elements; element++)
            if (header.shaderInterface.vertexInputs & (1u << element)) sh->inputs.push_back({ element, element });
        return MakeModule(sh, Native_Payload(code), header.payloadBytes);
    }
    vkd3d_shader_code dxbc{ code.data(), code.size() };
    // vertex shaders: which HostVertex element each input register (= SPIR-V location) reads
    if (stage == GfxStage::Vertex)
    {
        vkd3d_shader_signature sig{};
        char* messages = nullptr;
        if (vkd3d_shader_parse_input_signature(&dxbc, &sig, &messages) >= 0)
        {
            for (unsigned i = 0; i < sig.element_count; i++)
            {
                const vkd3d_shader_signature_element& e = sig.elements[i];
                if (e.sysval_semantic != VKD3D_SHADER_SV_NONE) continue;   // SV_VertexID
                int el = Gfx_VertexElement(e.semantic_name, e.semantic_index);
                if (el < 0)
                {
                    LOG_ERROR("Vulkan: vertex input {}{} isn't in HostVertex", e.semantic_name, e.semantic_index);
                    continue;
                }
                sh->inputs.push_back({ e.register_index, (uint32_t)el });
            }
            vkd3d_shader_free_shader_signature(&sig);
        }
        vkd3d_shader_free_messages(messages);
    }
    // to SPIR-V, D3D's registers on our bindings
    vkd3d_shader_parameter pointSize{};
    pointSize.name = VKD3D_SHADER_PARAMETER_NAME_POINT_SIZE;   // (Vulkan points need a size; D3D11's are 1 pixel)
    pointSize.type = VKD3D_SHADER_PARAMETER_TYPE_IMMEDIATE_CONSTANT;
    pointSize.data_type = VKD3D_SHADER_PARAMETER_DATA_TYPE_FLOAT32;
    pointSize.u.immediate_constant.u.f32 = 1.0f;
    vkd3d_shader_spirv_target_info target{};
    target.type = VKD3D_SHADER_STRUCTURE_TYPE_SPIRV_TARGET_INFO;
    target.environment = VKD3D_SHADER_SPIRV_ENVIRONMENT_VULKAN_1_1;
    target.dual_source_blending = stage == GfxStage::Pixel && s_dualSource;   // SV_Target1: the second blend source
    if (stage == GfxStage::Vertex)
    {
        target.parameters = &pointSize;
        target.parameter_count = 1;
    }
    vkd3d_shader_interface_info iface{};
    iface.type = VKD3D_SHADER_STRUCTURE_TYPE_INTERFACE_INFO;
    iface.next = &target;
    iface.bindings = bindings.data();
    iface.binding_count = (unsigned)bindings.size();
    vkd3d_shader_compile_option options[] = { { VKD3D_SHADER_COMPILE_OPTION_API_VERSION, VKD3D_SHADER_API_VERSION_1_19 } };
    vkd3d_shader_compile_info info{};
    info.type = VKD3D_SHADER_STRUCTURE_TYPE_COMPILE_INFO;
    info.next = &iface;
    info.source = dxbc;
    info.source_type = VKD3D_SHADER_SOURCE_DXBC_TPF;
    info.target_type = VKD3D_SHADER_TARGET_SPIRV_BINARY;
    info.options = options;
    info.option_count = 1;
    info.log_level = VKD3D_SHADER_LOG_WARNING;
    vkd3d_shader_code spirv{};
    char* messages = nullptr;
    int ret = vkd3d_shader_compile(&info, &spirv, &messages);
    if (ret < 0)
    {
        static std::atomic<int> n{ 0 };
        if (n++ < 20) LOG_ERROR("Vulkan: DXBC -> SPIR-V failed ({}): {}", ret, messages ? messages : "");
        vkd3d_shader_free_messages(messages);
        delete sh;
        return nullptr;
    }
    vkd3d_shader_free_messages(messages);
    GfxShader* made = MakeModule(sh, spirv.code, spirv.size);
    vkd3d_shader_free_shader_code(&spirv);
    return made;
}

// ------------------------------------------------------------ pipelines and drawing
namespace
{
VkDescriptorSetLayout s_setLayout = VK_NULL_HANDLE;
VkPipelineLayout s_pipeLayout = VK_NULL_HANDLE;
// The same without the XF memory and with each texture and sampler as one descriptor, for the pixel
// shaders that ask for it (VkShader::combinedSamplers); game draws never use it
VkDescriptorSetLayout s_combinedSetLayout = VK_NULL_HANDLE;
VkPipelineLayout s_combinedPipeLayout = VK_NULL_HANDLE;
VkPipelineCache s_pipeCache = VK_NULL_HANDLE;

// The pipeline cache on disk (Dolphin's Vulkan ObjectCache: LoadPipelineCache / SavePipelineCache).
// Without it the driver compiled every pipeline again in every session, the first time each
// effect showed: a hitch each time, worst on phones. Loaded at start if it was made by this
// GPU and driver; saved once new pipelines stop coming for 2 s (a new area's effects are made),
// or every 15 s while they keep coming (the writing on a thread of its own): an app on Android
// may be ended without shutting down, so it isn't left to the end.
std::filesystem::path PipelineCachePath() { return Platform_UserDir() / "shadercache" / "vulkan-pipeline-cache.bin"; }
std::atomic<bool> s_pipeCacheDirty = false;   // (atomic: pipelines are also made on other threads)
uint64_t s_pipeCacheSavedAt = 0;   // (Platform_TickMs)
std::atomic<uint64_t> s_lastPipelineAt = 0;     // the last new pipeline

// the data was made by this device (Dolphin's ValidatePipelineCache)
bool PipelineCacheValid(const std::vector<uint8_t>& d)
{
    // VkPipelineCacheHeaderVersionOne: length, version, vendor, device, UUID
    if (d.size() < 16 + VK_UUID_SIZE) return false;
    uint32_t h[4];
    memcpy(h, d.data(), sizeof(h));
    return h[0] >= 16 + VK_UUID_SIZE && h[1] == VK_PIPELINE_CACHE_HEADER_VERSION_ONE && h[2] == s_props.vendorID &&
           h[3] == s_props.deviceID && memcmp(d.data() + 16, s_props.pipelineCacheUUID, VK_UUID_SIZE) == 0;
}

// Test aid RECOMP_COLD_SHADERS=1: as a first start on a new device (renderer.cpp ColdShaders): no
// pipeline cache read from disk, and none written back (the one there stays as it was)
static bool ColdShaders() { const char* c = getenv("RECOMP_COLD_SHADERS"); return c && *c == '1'; }

// fopen for a path (Windows: its wide name, so folders with any characters work)
static FILE* OpenPath(const std::filesystem::path& p, const char* mode)
{
#ifdef _WIN32
    return _wfopen(p.c_str(), std::wstring(mode, mode + strlen(mode)).c_str());
#else
    return fopen(p.c_str(), mode);
#endif
}

void CreatePipelineCache()
{
    std::vector<uint8_t> data;
    if (ColdShaders()) LOG_INFO("Vulkan: RECOMP_COLD_SHADERS: the pipeline cache on disk is left out");
    else if (FILE* f = OpenPath(PipelineCachePath(), "rb"))
    {
        fseek(f, 0, SEEK_END);
        long n = ftell(f);
        fseek(f, 0, SEEK_SET);
        if (n > 0) data.resize((size_t)n);
        if (data.empty() || fread(data.data(), 1, data.size(), f) != data.size()) data.clear();
        fclose(f);
        if (!data.empty() && !PipelineCacheValid(data))
        {
            LOG_INFO("Vulkan: the pipeline cache on disk is for another GPU or driver: starting a new one");
            data.clear();
        }
    }
    VkPipelineCacheCreateInfo pc{ VK_STRUCTURE_TYPE_PIPELINE_CACHE_CREATE_INFO };
    pc.initialDataSize = data.size();
    pc.pInitialData = data.empty() ? nullptr : data.data();
    if (vkCreatePipelineCache(s_dev, &pc, nullptr, &s_pipeCache) != VK_SUCCESS && !data.empty())
    {
        pc.initialDataSize = 0;   // (the driver refused the data: an empty one)
        pc.pInitialData = nullptr;
        vkCreatePipelineCache(s_dev, &pc, nullptr, &s_pipeCache);
        data.clear();
    }
    if (!data.empty()) LOG_INFO("Vulkan: pipeline cache loaded ({} KB)", data.size() / 1024);
}

// (the thread that records draws, after a present: the cache isn't in use by another call then)
void SavePipelineCacheIfDue()
{
    if (!s_pipeCacheDirty || !s_pipeCache || ColdShaders()) return;
    uint64_t now = Platform_TickMs();
    if (!s_pipeCacheSavedAt) s_pipeCacheSavedAt = s_lastPipelineAt;   // (the first: 15 s from the first pipeline)
    if (now - s_lastPipelineAt < 2000 && now - s_pipeCacheSavedAt < 15000) return;
    size_t n = 0;
    if (vkGetPipelineCacheData(s_dev, s_pipeCache, &n, nullptr) != VK_SUCCESS || !n) return;
    auto data = std::make_shared<std::vector<uint8_t>>(n);
    if (vkGetPipelineCacheData(s_dev, s_pipeCache, &n, data->data()) != VK_SUCCESS) return;
    data->resize(n);
    s_pipeCacheDirty = false;
    s_pipeCacheSavedAt = now;
    std::thread([data] {
        // write-then-rename: a crash never leaves half a file
        std::filesystem::path path = PipelineCachePath(), tmp = path;
        tmp += ".tmp";
        std::error_code ec;
        std::filesystem::create_directories(path.parent_path(), ec);
        if (FILE* f = OpenPath(tmp, "wb"))
        {
            bool ok = fwrite(data->data(), 1, data->size(), f) == data->size();
            ok = fclose(f) == 0 && ok;
            if (ok) std::filesystem::rename(tmp, path, ec);
        }
    }).detach();
}
VkTex* s_dummy = nullptr;                 // white 1x1, for unbound texture slots
std::unordered_map<uint64_t, VkSampler> s_samplers;
std::unordered_map<uint64_t, VkPipeline> s_pipelines;
float s_xf[kXfPackedWords];                        // the XF memory as last set
VkBufferView s_xfView = VK_NULL_HANDLE;   // ... in this frame's ring
VkViewport s_viewport{ 0, 0, 1, 1, 0, 1 };
VkRect2D s_scissor{ { 0, 0 }, { 1, 1 } };

template <typename T>
uint64_t HashOf(const T& v, uint64_t h = 0xcbf29ce484222325ull)
{
    const uint8_t* p = (const uint8_t*)&v;
    for (size_t i = 0; i < sizeof(T); i++) h = (h ^ p[i]) * 0x100000001B3ull;
    return h;
}

VkBlendFactor ToVk(GfxBlendFactor f)
{
    switch (f)
    {
    case GfxBlendFactor::Zero: return VK_BLEND_FACTOR_ZERO;
    case GfxBlendFactor::One: return VK_BLEND_FACTOR_ONE;
    case GfxBlendFactor::SrcColor: return VK_BLEND_FACTOR_SRC_COLOR;
    case GfxBlendFactor::InvSrcColor: return VK_BLEND_FACTOR_ONE_MINUS_SRC_COLOR;
    case GfxBlendFactor::SrcAlpha: return VK_BLEND_FACTOR_SRC_ALPHA;
    case GfxBlendFactor::InvSrcAlpha: return VK_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA;
    case GfxBlendFactor::DstColor: return VK_BLEND_FACTOR_DST_COLOR;
    case GfxBlendFactor::InvDstColor: return VK_BLEND_FACTOR_ONE_MINUS_DST_COLOR;
    case GfxBlendFactor::DstAlpha: return VK_BLEND_FACTOR_DST_ALPHA;
    case GfxBlendFactor::InvDstAlpha: return VK_BLEND_FACTOR_ONE_MINUS_DST_ALPHA;
    // (without dual-source blending: the first output's alpha, as Dolphin's fallback)
    case GfxBlendFactor::Src1Alpha: return s_dualSource ? VK_BLEND_FACTOR_SRC1_ALPHA : VK_BLEND_FACTOR_SRC_ALPHA;
    case GfxBlendFactor::InvSrc1Alpha: return s_dualSource ? VK_BLEND_FACTOR_ONE_MINUS_SRC1_ALPHA : VK_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA;
    }
    return VK_BLEND_FACTOR_ONE;
}

VkSampler GetSampler(const GfxSampler& g)
{
    uint64_t key = HashOf(g);
    if (auto it = s_samplers.find(key); it != s_samplers.end()) return it->second;
    static const VkSamplerAddressMode addr[3] = { VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE, VK_SAMPLER_ADDRESS_MODE_REPEAT,
                                                  VK_SAMPLER_ADDRESS_MODE_MIRRORED_REPEAT };
    VkSamplerCreateInfo si{ VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO };
    si.magFilter = g.magLinear ? VK_FILTER_LINEAR : VK_FILTER_NEAREST;
    si.minFilter = g.minLinear ? VK_FILTER_LINEAR : VK_FILTER_NEAREST;
    si.mipmapMode = g.mipLinear ? VK_SAMPLER_MIPMAP_MODE_LINEAR : VK_SAMPLER_MIPMAP_MODE_NEAREST;
    si.addressModeU = addr[(int)g.u];
    si.addressModeV = addr[(int)g.v];
    si.addressModeW = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
    si.mipLodBias = g.lodBias;
    if (g.anisotropy > 1 && g.minLinear && g.magLinear && s_anisotropy)
    {
        si.anisotropyEnable = VK_TRUE;
        si.maxAnisotropy = std::min<float>(std::min<float>(16, g.anisotropy), s_props.limits.maxSamplerAnisotropy);
    }
    si.minLod = g.minLod;
    si.maxLod = g.maxLod;
    VkSampler s = VK_NULL_HANDLE;
    vkCreateSampler(s_dev, &si, nullptr, &s);
    s_samplers[key] = s;
    return s;
}

// everything a pipeline is made from (zeroed first: hashed as bytes)
struct PipelineKey
{
    GfxShader* vs;
    GfxShader* ps;
    GfxBlend blend;
    GfxDepth depth;
    uint8_t topology, cull, colorFormat, depthFormat;   // formats: GfxFormat + 1, 0 none
    uint8_t samples;       // the targets' samples per pixel (multisampled EFB: rasterizationSamples)
    uint8_t pad0[1];       // (the padding as members: the key is hashed as bytes, and a copy of a
                           // struct needn't keep its padding bytes; a key copied into the background
                           // queue then hashed differently, and its pipeline was never found)
    uint32_t stride;
    uint32_t vertexMask;   // the parts of a vertex in the buffer (GfxVtx_*): where each input is
    uint32_t pad1;
};
static_assert(sizeof(PipelineKey) == 2 * sizeof(void*) + sizeof(GfxBlend) + sizeof(GfxDepth) + 6 + 12, "PipelineKey has hidden padding");

std::mutex s_pipelineLock;   // s_pipelines: the recording thread, and pipelines made ahead (Gfx_PrecompilePipeline)

// Makes the pipeline a key describes (any thread: the pipeline cache is internally synchronized)
// (set on the threads that make a pipeline a draw is waiting for in the background:
// PipelineWorker; the pipelines made ahead at start aren't logged one by one)
static thread_local bool t_forDraw = false;

VkPipeline CreatePipeline(const PipelineKey& k)
{
    auto* vs = (VkShader*)k.vs;
    auto* ps = (VkShader*)k.ps;
    const bool quad = k.topology == (uint8_t)GfxTopology::QuadStrip;
    const bool hasColor = k.colorFormat != 0, hasDepth = k.depthFormat != 0;
    VkPipelineShaderStageCreateInfo stages[2]{};
    stages[0] = { VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, nullptr, 0, VK_SHADER_STAGE_VERTEX_BIT, vs->module, "main" };
    stages[1] = { VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, nullptr, 0, VK_SHADER_STAGE_FRAGMENT_BIT, ps->module, "main" };
    VkVertexInputBindingDescription bind{ 0, k.stride, VK_VERTEX_INPUT_RATE_VERTEX };
    VkPipelineVertexInputStateCreateInfo vi{ VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO };
    // each input where the vertex has its element (packed: only the parts the draw has)
    std::vector<VkVertexInputAttributeDescription> attrs;
    for (const VkShader::Input& in : vs->inputs)
    {
        if (!(k.vertexMask & (1u << in.element)))
        {
            static std::atomic<int> n{ 0 };
            if (n++ < 10) LOG_ERROR("Vulkan: the vertex shader reads vertex element {}, which the draw's vertices (mask {:x}) don't have", in.element, k.vertexMask);
            continue;
        }
        attrs.push_back({ in.location, 0, VertexElementFormat(in.element), Gfx_VertexOffset(k.vertexMask, in.element) });
    }
    if (!quad)
    {
        vi.vertexBindingDescriptionCount = 1;
        vi.pVertexBindingDescriptions = &bind;
        vi.vertexAttributeDescriptionCount = (uint32_t)attrs.size();
        vi.pVertexAttributeDescriptions = attrs.data();
    }
    VkPipelineInputAssemblyStateCreateInfo ia{ VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO };
    ia.topology = quad ? VK_PRIMITIVE_TOPOLOGY_TRIANGLE_STRIP
                  : k.topology == (uint8_t)GfxTopology::Lines  ? VK_PRIMITIVE_TOPOLOGY_LINE_LIST
                  : k.topology == (uint8_t)GfxTopology::Points ? VK_PRIMITIVE_TOPOLOGY_POINT_LIST
                                                               : VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST;
    VkPipelineViewportStateCreateInfo vp{ VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO };
    vp.viewportCount = vp.scissorCount = 1;
    VkPipelineRasterizationStateCreateInfo rs{ VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO };
    rs.depthClampEnable = s_depthClamp && !k.depth.clip;   // D3D11 DepthClipEnable = FALSE, unless the draw clips
    rs.polygonMode = VK_POLYGON_MODE_FILL;
    rs.cullMode = k.cull == (uint8_t)GfxCull::Back ? VK_CULL_MODE_BACK_BIT : k.cull == (uint8_t)GfxCull::Front ? VK_CULL_MODE_FRONT_BIT : VK_CULL_MODE_NONE;
    rs.frontFace = VK_FRONT_FACE_CLOCKWISE;   // GX front faces are clockwise on screen (Y down, as the viewport)
    rs.lineWidth = 1.0f;
    VkPipelineMultisampleStateCreateInfo ms{ VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO };
    ms.rasterizationSamples = (VkSampleCountFlagBits)k.samples;
    // SSAA: every sample shaded, its inputs at its own position (gfx.h g_gfxSampleShading)
    if (g_gfxSampleShading && k.samples > 1)
    {
        ms.sampleShadingEnable = VK_TRUE;
        ms.minSampleShading = 1.0f;
    }
    VkPipelineDepthStencilStateCreateInfo ds{ VK_STRUCTURE_TYPE_PIPELINE_DEPTH_STENCIL_STATE_CREATE_INFO };
    ds.depthTestEnable = k.depth.test && hasDepth;
    ds.depthWriteEnable = k.depth.write && hasDepth;
    ds.depthCompareOp = (VkCompareOp)(k.depth.func & 7);   // GX's order is Vulkan's
    VkPipelineColorBlendAttachmentState att{};
    att.colorWriteMask = k.blend.writeMask;   // (R, G, B, A bits as Vulkan's)
    if (k.blend.enable && !(k.blend.logicEnable && s_caps.logicOp))
    {
        att.blendEnable = VK_TRUE;
        att.srcColorBlendFactor = ToVk(k.blend.srcColor);
        att.dstColorBlendFactor = ToVk(k.blend.dstColor);
        att.colorBlendOp = k.blend.colorOp == GfxBlendOp::RevSubtract ? VK_BLEND_OP_REVERSE_SUBTRACT : VK_BLEND_OP_ADD;
        att.srcAlphaBlendFactor = ToVk(k.blend.srcAlpha);
        att.dstAlphaBlendFactor = ToVk(k.blend.dstAlpha);
        att.alphaBlendOp = k.blend.alphaOp == GfxBlendOp::RevSubtract ? VK_BLEND_OP_REVERSE_SUBTRACT : VK_BLEND_OP_ADD;
    }
    VkPipelineColorBlendStateCreateInfo cb{ VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO };
    cb.logicOpEnable = k.blend.logicEnable && s_caps.logicOp;
    cb.logicOp = (VkLogicOp)(k.blend.logicOp & 15);   // GX's order is Vulkan's
    cb.attachmentCount = hasColor ? 1 : 0;
    cb.pAttachments = &att;
    VkDynamicState dyn[2] = { VK_DYNAMIC_STATE_VIEWPORT, VK_DYNAMIC_STATE_SCISSOR };
    VkPipelineDynamicStateCreateInfo dy{ VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO };
    dy.dynamicStateCount = 2;
    dy.pDynamicStates = dyn;
    VkFormat colorFormat = hasColor ? ToVk((GfxFormat)(k.colorFormat - 1)) : VK_FORMAT_UNDEFINED;
    VkPipelineRenderingCreateInfo ri{ VK_STRUCTURE_TYPE_PIPELINE_RENDERING_CREATE_INFO };
    ri.colorAttachmentCount = hasColor ? 1 : 0;
    ri.pColorAttachmentFormats = &colorFormat;
    ri.depthAttachmentFormat = hasDepth ? ToVk((GfxFormat)(k.depthFormat - 1)) : VK_FORMAT_UNDEFINED;
    VkGraphicsPipelineCreateInfo pi{ VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO };
    pi.pNext = &ri;
    pi.stageCount = 2;
    pi.pStages = stages;
    pi.pVertexInputState = &vi;
    pi.pInputAssemblyState = &ia;
    pi.pViewportState = &vp;
    pi.pRasterizationState = &rs;
    pi.pMultisampleState = &ms;
    pi.pDepthStencilState = &ds;
    pi.pColorBlendState = &cb;
    pi.pDynamicState = &dy;
    pi.layout = ps->combinedSamplers ? s_combinedPipeLayout : s_pipeLayout;
    VkPipeline p = VK_NULL_HANDLE;
    VkResult r;
    {
        // (Show graphics statistics: the driver compiling a pipeline the cache doesn't have; timed
        // on the graphics thread only)
        GxTimer t(GxStep::Pipeline);
        gxstats::Count(GxCount::Pipelines);
        auto t0 = std::chrono::steady_clock::now();
        // (on the graphics thread the game waits for it: game time stands still meanwhile, as
        // for a shader compile, cpu.h Timebase_Freeze)
        if (gxstats::t_gx) Timebase_Freeze();
        r = vkCreateGraphicsPipelines(s_dev, s_pipeCache, 1, &pi, nullptr, &p);
        if (gxstats::t_gx) Timebase_Thaw();
        // (into the log: the driver's part of a new effect's hitch, when it is the graphics thread's)
        double msTaken = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count();
        // (each one the game waited for or a draw is waiting on in the background; not the ones
        // made ahead at start: a few hundred lines at once got Android's log to drop lines, the
        // summaries after them too)
        static std::atomic<int> logged{ 0 };
        if ((gxstats::t_gx || t_forDraw) && logged++ < 400)
            LOG_INFO("Vulkan: new pipeline made in {:.1f} ms ({})", msTaken, gxstats::t_gx ? "the game waiting" : "in the background for a draw");
    }
    if (r != VK_SUCCESS) LOG_ERROR("Vulkan: vkCreateGraphicsPipelines failed ({})", (int)r);
    s_pipeCacheDirty = true;
    s_lastPipelineAt = Platform_TickMs();
    return p;
}

// The pipeline for a key, made now if there is none yet (made ahead on another thread meanwhile:
// that one is used)
VkPipeline FindOrCreatePipeline(const PipelineKey& k)
{
    uint64_t key = HashOf(k);
    {
        std::lock_guard lk(s_pipelineLock);
        if (auto it = s_pipelines.find(key); it != s_pipelines.end()) return it->second;
    }
    VkPipeline p = CreatePipeline(k);
    std::lock_guard lk(s_pipelineLock);
    auto [it, added] = s_pipelines.emplace(key, p);
    return it->second;   // (if another thread made it meanwhile, its pipeline; ours stays unused)
}

PipelineKey MakePipelineKey(GfxShader* vs, GfxShader* ps, const GfxBlend& blend, const GfxDepth& depth, GfxTopology topology, GfxCull cull,
                            uint8_t colorFormat, uint8_t depthFormat, uint32_t stride, uint32_t vertexMask, uint8_t samples)
{
    PipelineKey k;
    memset(&k, 0, sizeof(k));   // (padding too: the key is hashed as bytes)
    k.vs = vs;
    k.ps = ps;
    k.blend = blend;
    k.depth = depth;
    k.topology = (uint8_t)topology;
    k.cull = (uint8_t)cull;
    k.colorFormat = colorFormat;
    k.depthFormat = depthFormat;
    k.samples = samples ? samples : 1;
    k.stride = topology == GfxTopology::QuadStrip ? 0 : stride;
    k.vertexMask = topology == GfxTopology::QuadStrip ? 0 : vertexMask;
    return k;
}

VkPipeline GetPipeline(const GfxDraw& d, uint32_t stride, bool quad)
{
    return FindOrCreatePipeline(MakePipelineKey(d.vs, d.ps, d.blend, d.depth, quad ? GfxTopology::QuadStrip : d.topology, d.cull,
                                                s_color ? (uint8_t)s_color->format + 1 : 0, s_depth ? (uint8_t)s_depth->format + 1 : 0,
                                                stride, d.vertexMask, s_color ? (uint8_t)s_color->samples : s_depth ? (uint8_t)s_depth->samples : 1));
}

void BeginRendering()
{
    if (s_rendering) return;
    VkTex* sizeOf = s_color ? s_color : s_depth;
    if (!sizeOf) return;
    VkRenderingAttachmentInfo color{ VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO };
    VkRenderingAttachmentInfo depth{ VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO };
    VkRenderingInfo ri{ VK_STRUCTURE_TYPE_RENDERING_INFO };
    ri.renderArea = { { 0, 0 }, { sizeOf->w, sizeOf->h } };
    ri.layerCount = 1;
    if (s_color)
    {
        color.imageView = s_color->view;
        color.imageLayout = VK_IMAGE_LAYOUT_GENERAL;
        color.loadOp = VK_ATTACHMENT_LOAD_OP_LOAD;   // (clears are their own commands)
        color.storeOp = VK_ATTACHMENT_STORE_OP_STORE;
        ri.colorAttachmentCount = 1;
        ri.pColorAttachments = &color;
        s_color->lastUse = s_serial;
    }
    if (s_depth)
    {
        depth.imageView = s_depth->attachView ? s_depth->attachView : s_depth->view;
        depth.imageLayout = VK_IMAGE_LAYOUT_GENERAL;
        depth.loadOp = VK_ATTACHMENT_LOAD_OP_LOAD;
        depth.storeOp = VK_ATTACHMENT_STORE_OP_STORE;
        ri.pDepthAttachment = &depth;
        s_depth->lastUse = s_serial;
    }
    vkCmdBeginRendering(Cur().draw, &ri);
    s_rendering = true;
}

// Host memory in this frame's ring for n bytes (room is made first, by EnsureStream)
uint8_t* Stream(VkDeviceSize n, VkDeviceSize align, VkDeviceSize& offset)
{
    offset = Cur().stream.Take(n, align);
    return offset == UINT64_MAX ? nullptr : Cur().stream.buf.mem.mapped + offset;
}

// Before a draw: room in the ring for everything it puts there, so it all goes into one
// command buffer (a fuller ring submits the frame first and starts the next)
bool EnsureStream(VkDeviceSize n)
{
    n += 4096;   // (alignment of each piece)
    Ring& r = Cur().stream;
    if (r.pos + n <= r.size) return true;
    if (n > r.size)
    {
        LOG_ERROR("Vulkan: a draw of {} KB doesn't fit the {} MB ring", n >> 10, r.size >> 20);
        return false;
    }
    SubmitAndAdvance(VK_NULL_HANDLE, VK_NULL_HANDLE);
    return true;
}

// Constants for a uniform buffer binding
VkDescriptorBufferInfo Constants(const void* data, uint32_t size)
{
    static const uint8_t zeros[256] = {};
    if (!data || !size)
    {
        data = zeros;
        size = 16;
    }
    VkDeviceSize n = (size + 15) & ~15u, at;
    uint8_t* p = Stream(n, s_props.limits.minUniformBufferOffsetAlignment, at);
    if (!p) return { Cur().stream.buf.buffer, 0, 16 };
    memcpy(p, data, size);
    return { Cur().stream.buf.buffer, at, n };
}

void BindDrawState(const GfxDraw& d, uint32_t stride, bool quad)
{
    VkCommandBuffer cb = Cur().draw;
    // the XF memory in this frame's ring (a view of its own; it changes between draws)
    if (s_xfDirty && Cur().xfUsed < Cur().xfViews.size())
    {
        Frame& f = Cur();
        memcpy(f.stream.buf.mem.mapped + f.xfUsed * s_xfSlotBytes, s_xf, sizeof(s_xf));
        s_xfView = f.xfViews[f.xfUsed++];
        s_xfDirty = false;
    }
    if (s_xfDirty)
    {
        VkDeviceSize at;
        uint8_t* p = Stream(sizeof(s_xf), std::max<VkDeviceSize>(16, s_props.limits.minTexelBufferOffsetAlignment), at);
        if (p)
        {
            memcpy(p, s_xf, sizeof(s_xf));
            VkBufferViewCreateInfo bv{ VK_STRUCTURE_TYPE_BUFFER_VIEW_CREATE_INFO };
            bv.buffer = Cur().stream.buf.buffer;
            bv.format = VK_FORMAT_R32_SFLOAT;
            bv.offset = at;
            bv.range = sizeof(s_xf);
            vkCreateBufferView(s_dev, &bv, nullptr, &s_xfView);
            VkBufferView v = s_xfView;
            Defer([v] { vkDestroyBufferView(s_dev, v, nullptr); });
            s_xfDirty = false;
        }
    }
    BeginRendering();
    VkPipeline p = GetPipeline(d, stride, quad);
    if (p != s_boundPipeline)
    {
        vkCmdBindPipeline(cb, VK_PIPELINE_BIND_POINT_GRAPHICS, p);
        s_boundPipeline = p;
    }
    if (s_viewport.minDepth != d.depthMin || s_viewport.maxDepth != d.depthMax)
    {
        s_viewport.minDepth = d.depthMin;
        s_viewport.maxDepth = d.depthMax;
        s_dynamicDirty = true;
    }
    if (s_dynamicDirty)
    {
        vkCmdSetViewport(cb, 0, 1, &s_viewport);
        vkCmdSetScissor(cb, 0, 1, &s_scissor);
        s_dynamicDirty = false;
    }
    VkDescriptorBufferInfo vsc = Constants(d.vsConstants, d.vsConstantsSize);
    VkDescriptorBufferInfo psc = quad ? vsc : Constants(d.psConstants, d.psConstantsSize);
    VkDescriptorImageInfo images[8], samplers[8];
    for (int i = 0; i < 8; i++)
    {
        VkTex* t = i < (int)d.numTextures && d.textures[i] ? V(d.textures[i]) : s_dummy;
        t->lastUse = s_serial;
        images[i] = { VK_NULL_HANDLE, t->view, VK_IMAGE_LAYOUT_GENERAL };
        samplers[i] = { GetSampler(d.samplers[i]), VK_NULL_HANDLE, VK_IMAGE_LAYOUT_UNDEFINED };
    }
    const bool combined = reinterpret_cast<const VkShader*>(d.ps)->combinedSamplers;
    VkWriteDescriptorSet w[19]{};
    for (auto& x : w) x.sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
    w[0].dstBinding = 0;
    w[0].descriptorCount = 1;
    w[0].descriptorType = VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER;
    w[0].pBufferInfo = &vsc;
    w[1].dstBinding = 1;
    w[1].descriptorCount = 1;
    w[1].descriptorType = VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER;
    w[1].pBufferInfo = &psc;
    if (combined)
    {
        for (int i = 0; i < 8; i++)
        {
            images[i].sampler = samplers[i].sampler;
            w[2 + i].dstBinding = 3 + i;
            w[2 + i].descriptorCount = 1;
            w[2 + i].descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
            w[2 + i].pImageInfo = &images[i];
        }
        vkCmdPushDescriptorSetKHR(cb, VK_PIPELINE_BIND_POINT_GRAPHICS, s_combinedPipeLayout, 0, 10, w);
        return;
    }
    w[2].dstBinding = 2;
    w[2].descriptorCount = 1;
    w[2].descriptorType = VK_DESCRIPTOR_TYPE_UNIFORM_TEXEL_BUFFER;
    w[2].pTexelBufferView = &s_xfView;
    for (int i = 0; i < 8; i++)
    {
        w[3 + i].dstBinding = 3 + i;
        w[3 + i].descriptorCount = 1;
        w[3 + i].descriptorType = VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE;
        w[3 + i].pImageInfo = &images[i];
        w[11 + i].dstBinding = 11 + i;
        w[11 + i].descriptorCount = 1;
        w[11 + i].descriptorType = VK_DESCRIPTOR_TYPE_SAMPLER;
        w[11 + i].pImageInfo = &samplers[i];
    }
    vkCmdPushDescriptorSetKHR(cb, VK_PIPELINE_BIND_POINT_GRAPHICS, s_pipeLayout, 0, 19, w);
}
}   // namespace

const GfxCaps& Gfx_Caps() { return s_caps; }

void Gfx_ThreadDone(bool) {}   // (any thread may use the device)

// Submits the command buffers recorded so far and goes on in the next frame's (no wait), as
// Dolphin's Vulkan backend's ExecuteCommandBuffer(submit_off_thread, wait_for_completion=false)
void Gfx_Kick() { SubmitAndAdvance(VK_NULL_HANDLE, VK_NULL_HANDLE); }

// Occlusion counts: a pool of one occlusion query each (Gfx_DrawIndexed resets it from the CPU,
// then begins and ends it around the draw in the command buffer; Dolphin's VKPerfQuery)
struct VkQuery : GfxQuery
{
    VkQueryPool pool = VK_NULL_HANDLE;
    bool recorded = false;   // begun and ended around a draw since it was made or last read
};

GfxQuery* Gfx_CreateQuery()
{
    if (!s_queries || !s_dev) return nullptr;
    VkQueryPoolCreateInfo ci{ VK_STRUCTURE_TYPE_QUERY_POOL_CREATE_INFO };
    ci.queryType = VK_QUERY_TYPE_OCCLUSION;
    ci.queryCount = 1;
    VkQueryPool pool = VK_NULL_HANDLE;
    if (vkCreateQueryPool(s_dev, &ci, nullptr, &pool) != VK_SUCCESS) return nullptr;
    auto* q = new VkQuery;
    q->pool = pool;
    return q;
}

bool Gfx_QueryResult(GfxQuery* gq, uint64_t& samples, bool wait)
{
    auto* q = static_cast<VkQuery*>(gq);
    if (!q->recorded)   // (its draw drew nothing: nothing was counted)
    {
        samples = 0;
        return true;
    }
    uint64_t n = 0;
    VkResult r = vkGetQueryPoolResults(s_dev, q->pool, 0, 1, sizeof(n), &n, sizeof(n), VK_QUERY_RESULT_64_BIT);
    if (r == VK_NOT_READY && wait)
    {
        // (it may still be in the command buffer being recorded: that goes to the GPU first,
        // else waiting for it would wait forever)
        Gfx_Kick();
        r = vkGetQueryPoolResults(s_dev, q->pool, 0, 1, sizeof(n), &n, sizeof(n), VK_QUERY_RESULT_64_BIT | VK_QUERY_RESULT_WAIT_BIT);
    }
    if (r != VK_SUCCESS) return false;
    samples = n;
    q->recorded = false;   // (read: it can be used for another draw)
    return true;
}

void Gfx_ReleaseQuery(GfxQuery* gq)
{
    auto* q = static_cast<VkQuery*>(gq);
    // (a query a command buffer not yet done uses: the GPU is waited for first)
    if (q->recorded) vkDeviceWaitIdle(s_dev);
    vkDestroyQueryPool(s_dev, q->pool, nullptr);
    delete q;
}

// Pipelines made in the background for Gfx_PipelineReady: queued keys, two below-normal worker
// threads (started with the first), and the keys queued or being made (under s_pipelineLock), so
// each is queued once
std::mutex s_asyncLock;
std::condition_variable s_asyncCv;
std::deque<PipelineKey> s_asyncQueue, s_asyncLater;   // (Make, then GfxReady::Later: only when the first is empty)
std::unordered_set<uint64_t> s_pipelinesPending;

// (later: this worker also makes the GfxReady::Later ones, when no draw's own is queued; only one
// of the two does, so a long stand-in never holds up both while a draw's own waits)
void PipelineWorker(bool later)
{
    Thread_SetPriority(ThreadPriority::BelowNormal);
    t_forDraw = true;
    for (;;)
    {
        PipelineKey k;
        {
            std::unique_lock lk(s_asyncLock);
            s_asyncCv.wait(lk, [later] { return !s_asyncQueue.empty() || (later && !s_asyncLater.empty()); });
            std::deque<PipelineKey>& q = !s_asyncQueue.empty() ? s_asyncQueue : s_asyncLater;
            k = q.front();
            q.pop_front();
        }
        FindOrCreatePipeline(k);
        std::lock_guard lk(s_pipelineLock);
        s_pipelinesPending.erase(HashOf(k));
    }
}

bool Gfx_PipelineReady(const GfxPipelineDesc& d, GfxReady how)
{
    if (!d.vs || !d.ps || !s_dev) return false;
    PipelineKey k = MakePipelineKey(d.vs, d.ps, d.blend, d.depth, d.topology, d.cull, d.colorFormat, d.depthFormat, d.stride, d.vertexMask, d.samples);
    uint64_t h = HashOf(k);
    std::lock_guard lk(s_pipelineLock);
    if (s_pipelines.count(h)) return true;
    if (how != GfxReady::Peek && s_pipelinesPending.insert(h).second)
    {
        static std::once_flag started;
        std::call_once(started, [] {
            for (int i = 0; i < 2; i++) std::thread(PipelineWorker, i == 0).detach();
        });
        std::lock_guard qk(s_asyncLock);
        (how == GfxReady::Later ? s_asyncLater : s_asyncQueue).push_back(k);
        s_asyncCv.notify_all();   // (all: notify_one could wake the worker that doesn't take Later ones)
    }
    return false;
}

bool Gfx_PrecompilePipeline(const GfxPipelineDesc& d)
{
    if (!d.vs || !d.ps || !s_dev) return false;
    PipelineKey k = MakePipelineKey(d.vs, d.ps, d.blend, d.depth, d.topology, d.cull, d.colorFormat, d.depthFormat, d.stride, d.vertexMask, d.samples);
    {
        std::lock_guard lk(s_pipelineLock);
        if (s_pipelines.count(HashOf(k))) return true;
    }
    gxstats::Count(GxCount::PipelinesAhead);
    return FindOrCreatePipeline(k) != VK_NULL_HANDLE;
}

void Gfx_SetRenderTarget(GfxTexture* color, GfxTexture* depth)
{
    VkTex* c = color ? V(color) : nullptr;
    VkTex* z = depth ? V(depth) : nullptr;
    if (c == s_color && z == s_depth) return;
    EndRendering();
    s_color = c;
    s_depth = z;
}

void Gfx_SetViewport(float x, float y, float w, float h)
{
    // D3D's Y-down viewport: a negative height (Vulkan 1.1)
    VkViewport v{ x, y + h, w, -h, s_viewport.minDepth, s_viewport.maxDepth };
    if (memcmp(&v, &s_viewport, sizeof(v)) == 0) return;
    s_viewport = v;
    s_dynamicDirty = true;
}

void Gfx_SetScissor(int x0, int y0, int x1, int y1)
{
    // (Vulkan's scissor can't start left of or above the target)
    x0 = std::max(0, x0);
    y0 = std::max(0, y0);
    VkRect2D r{ { x0, y0 }, { (uint32_t)std::max(0, x1 - x0), (uint32_t)std::max(0, y1 - y0) } };
    if (memcmp(&r, &s_scissor, sizeof(r)) == 0) return;
    s_scissor = r;
    s_dynamicDirty = true;
}

void Gfx_SetXFMemory(const void* xf, uint32_t bytes)
{
    memcpy(s_xf, xf, std::min<size_t>(bytes, sizeof(s_xf)));
    s_xfDirty = true;
}

void Gfx_DrawIndexed(const GfxDraw& d, const void* vertices, uint32_t vbytes, uint32_t stride, const uint32_t* indices, uint32_t count)
{
    if (!d.vs || !d.ps || (!s_color && !s_depth)) return;
    if (!EnsureStream(sizeof(s_xf) + d.vsConstantsSize + d.psConstantsSize + vbytes + (VkDeviceSize)count * 4)) return;
    VkDeviceSize vat, iat;
    uint8_t* vp = Stream(vbytes, 16, vat);
    uint8_t* ip = Stream((VkDeviceSize)count * 4, 4, iat);
    if (!vp || !ip) return;
    memcpy(vp, vertices, vbytes);
    memcpy(ip, indices, (size_t)count * 4);
    BindDrawState(d, stride, false);
    VkCommandBuffer cb = Cur().draw;
    vkCmdBindVertexBuffers(cb, 0, 1, &Cur().stream.buf.buffer, &vat);
    vkCmdBindIndexBuffer(cb, Cur().stream.buf.buffer, iat, VK_INDEX_TYPE_UINT32);
    // counted: its query, reset from the CPU (it was read, so the GPU is done with it), begun
    // and ended around the draw inside the rendering BindDrawState began; exact counts
    auto* q = static_cast<VkQuery*>(d.query);
    if (q)
    {
        vkResetQueryPool(s_dev, q->pool, 0, 1);
        vkCmdBeginQuery(cb, q->pool, 0, VK_QUERY_CONTROL_PRECISE_BIT);
    }
    vkCmdDrawIndexed(cb, count, 1, 0, 0, 0);
    if (q)
    {
        vkCmdEndQuery(cb, q->pool, 0);
        q->recorded = true;
    }
}

void Gfx_DrawQuad(const GfxDraw& d)
{
    if (!d.vs || !d.ps || (!s_color && !s_depth)) return;
    if (!EnsureStream(sizeof(s_xf) + d.vsConstantsSize)) return;
    BindDrawState(d, 0, true);
    vkCmdDraw(Cur().draw, 4, 1, 0, 0);
}

// ------------------------------------------------------------ the swap chain
namespace
{
VkSwapchainKHR s_swapchain = VK_NULL_HANDLE;
std::vector<VkImage> s_swapImages;
std::vector<VkImageView> s_swapViews;  // (the overlay draws into them: DrawOverlay)
std::vector<VkSemaphore> s_rendered;   // per swap chain image: its frame is drawn
VkFormat s_swapFormat = VK_FORMAT_UNDEFINED;
VkExtent2D s_swapExtent{};
// the surface's transform and size the swap chain was made for: Android calls a swap chain
// that isn't pre-rotated "suboptimal" on every present (CreateSwapchain chooses that), which
// is only a reason to make it again when the surface itself changed
VkSurfaceTransformFlagBitsKHR s_swapSurfaceTransform{};
VkExtent2D s_swapSurfaceExtent{};

bool SameSurface()
{
    VkSurfaceCapabilitiesKHR caps;
    if (vkGetPhysicalDeviceSurfaceCapabilitiesKHR(s_gpu, s_surface, &caps) != VK_SUCCESS) return false;
    return caps.currentTransform == s_swapSurfaceTransform && caps.currentExtent.width == s_swapSurfaceExtent.width &&
           caps.currentExtent.height == s_swapSurfaceExtent.height;
}
bool s_swapDirty = false;
bool s_swapVsync = false;
int s_surfaceGeneration = 0;   // the window's surface the Vulkan surface was made for (window.h)

// A plain view of a colour image (the overlay draws through it)
VkImageView CreateColorView(VkImage image, VkFormat format)
{
    VkImageViewCreateInfo vi{ VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO };
    vi.image = image;
    vi.viewType = VK_IMAGE_VIEW_TYPE_2D;
    vi.format = format;
    vi.subresourceRange = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1 };
    VkImageView view = VK_NULL_HANDLE;
    vkCreateImageView(s_dev, &vi, nullptr, &view);
    return view;
}

#ifdef RECOMP_HAS_OVERLAY
// ------------------------------------------------------------ the in-game overlay (ui/overlay.h)
// ImGui's Vulkan renderer (imgui_impl_vulkan, dynamic rendering, functions through our loader),
// drawn into the shown image after the picture: Dolphin draws its on-screen display with ImGui
// on its Vulkan backend too. Its pipeline is for one colour format: made again when the target's
// differs (the swap chain's BGRA, the hub's shared RGBA textures).
VkFormat s_overlayFormat = VK_FORMAT_UNDEFINED;

void StartOverlay()
{
    if (!Overlay_Begin(Window_Handle())) return;
    ImGui_ImplVulkan_LoadFunctions(VK_API_VERSION_1_3, [](const char* name, void*) { return vkGetInstanceProcAddr(s_instance, name); });
    s_overlayFormat = VK_FORMAT_R8G8B8A8_UNORM;
    ImGui_ImplVulkan_InitInfo ii{};
    ii.ApiVersion = VK_API_VERSION_1_3;
    ii.Instance = s_instance;
    ii.PhysicalDevice = s_gpu;
    ii.Device = s_dev;
    ii.QueueFamily = s_queueFamily;
    ii.Queue = s_queue;
    ii.DescriptorPoolSize = 16;   // (its own pool: the font atlas and notices' pictures)
    ii.MinImageCount = 2;
    ii.ImageCount = kFrames;
    ii.UseDynamicRendering = true;
    ii.PipelineInfoMain.PipelineRenderingCreateInfo = { VK_STRUCTURE_TYPE_PIPELINE_RENDERING_CREATE_INFO };
    ii.PipelineInfoMain.PipelineRenderingCreateInfo.colorAttachmentCount = 1;
    ii.PipelineInfoMain.PipelineRenderingCreateInfo.pColorAttachmentFormats = &s_overlayFormat;
    if (ImGui_ImplVulkan_Init(&ii)) Overlay_SetReady();
    else LOG_WARN("Vulkan: the in-game overlay's renderer couldn't start");
}

// The overlay over image (in TRANSFER_DST_OPTIMAL before and after, w x h, through view)
void DrawOverlay(VkCommandBuffer cb, VkImage image, VkImageView view, VkFormat format, uint32_t w, uint32_t h)
{
    if (!Overlay_Ready() || !view) return;
    ImDrawData* dd = Overlay_Frame((float)w, (float)h, ImGui_ImplVulkan_NewFrame);
    if (!dd) return;
    if (format != s_overlayFormat)
    {
        // (rare: the hub's window left, or entered; the old pipeline may still be in flight)
        vkDeviceWaitIdle(s_dev);
        s_overlayFormat = format;
        ImGui_ImplVulkan_PipelineInfo pi{};
        pi.PipelineRenderingCreateInfo = { VK_STRUCTURE_TYPE_PIPELINE_RENDERING_CREATE_INFO };
        pi.PipelineRenderingCreateInfo.colorAttachmentCount = 1;
        pi.PipelineRenderingCreateInfo.pColorAttachmentFormats = &s_overlayFormat;
        ImGui_ImplVulkan_CreateMainPipeline(&pi);
    }
    VkImageMemoryBarrier ib{ VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER };
    ib.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
    ib.dstAccessMask = VK_ACCESS_COLOR_ATTACHMENT_READ_BIT | VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT;
    ib.oldLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
    ib.newLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
    ib.srcQueueFamilyIndex = ib.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    ib.image = image;
    ib.subresourceRange = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1 };
    vkCmdPipelineBarrier(cb, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT, 0, 0, nullptr, 0,
                         nullptr, 1, &ib);
    VkRenderingAttachmentInfo ca{ VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO };
    ca.imageView = view;
    ca.imageLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
    ca.loadOp = VK_ATTACHMENT_LOAD_OP_LOAD;   // (over the picture)
    ca.storeOp = VK_ATTACHMENT_STORE_OP_STORE;
    VkRenderingInfo ri{ VK_STRUCTURE_TYPE_RENDERING_INFO };
    ri.renderArea = { { 0, 0 }, { w, h } };
    ri.layerCount = 1;
    ri.colorAttachmentCount = 1;
    ri.pColorAttachments = &ca;
    vkCmdBeginRendering(cb, &ri);
    ImGui_ImplVulkan_RenderDrawData(dd, cb);
    vkCmdEndRendering(cb);
    ib.srcAccessMask = VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT;
    ib.dstAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT | VK_ACCESS_MEMORY_READ_BIT;
    ib.oldLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
    ib.newLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
    vkCmdPipelineBarrier(cb, VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, 0, 0, nullptr, 0,
                         nullptr, 1, &ib);
}
#else
void StartOverlay() {}
void DrawOverlay(VkCommandBuffer, VkImage, VkImageView, VkFormat, uint32_t, uint32_t) {}
#endif

void DestroySwapViews()
{
    for (VkImageView v : s_swapViews) vkDestroyImageView(s_dev, v, nullptr);
    s_swapViews.clear();
}

void DestroySwapchain()
{
    DestroySwapViews();
    if (s_swapchain) vkDestroySwapchainKHR(s_dev, s_swapchain, nullptr);
    for (VkSemaphore sem : s_rendered) vkDestroySemaphore(s_dev, sem, nullptr);
    s_swapchain = VK_NULL_HANDLE;
    s_rendered.clear();
    s_swapImages.clear();
}

bool CreateSwapchain()
{
    VkSurfaceCapabilitiesKHR caps;
    vkGetPhysicalDeviceSurfaceCapabilitiesKHR(s_gpu, s_surface, &caps);
    VkExtent2D extent = caps.currentExtent;
    if (extent.width == UINT32_MAX)
    {
        int w, h;
        Window_ClientSize(w, h);
        extent = { (uint32_t)std::max(1, w), (uint32_t)std::max(1, h) };
    }
    if (extent.width == 0 || extent.height == 0) return false;   // (minimized)
    // The transform: identity wherever the surface allows it, as Dolphin's Vulkan swap chain
    // chooses (Source/Core/VideoBackends/Vulkan/VKSwapChain.cpp CreateSwapChain, "Prefer
    // identity transform if possible"), at the surface's current size as it reports it. A phone
    // held sideways reports a 90 or 270 degree transform; giving that back as preTransform tells
    // the system the picture is already drawn rotated, which it isn't (the game showed turned on
    // its side), and swapping the size for it squeezed the picture into a band on a OnePlus 13.
    // With identity the system's compositor turns the picture. Android then calls every present
    // "suboptimal" (Dolphin's CommandBufferManager.cpp ignores that there too): SameSurface.
    VkSurfaceTransformFlagBitsKHR transform = (caps.supportedTransforms & VK_SURFACE_TRANSFORM_IDENTITY_BIT_KHR)
                                                  ? VK_SURFACE_TRANSFORM_IDENTITY_BIT_KHR
                                                  : caps.currentTransform;
    s_swapSurfaceTransform = caps.currentTransform;
    s_swapSurfaceExtent = caps.currentExtent;
    extent.width = std::clamp(extent.width, caps.minImageExtent.width, caps.maxImageExtent.width);
    extent.height = std::clamp(extent.height, caps.minImageExtent.height, caps.maxImageExtent.height);
    uint32_t n = 0;
    vkGetPhysicalDeviceSurfaceFormatsKHR(s_gpu, s_surface, &n, nullptr);
    std::vector<VkSurfaceFormatKHR> formats(n);
    vkGetPhysicalDeviceSurfaceFormatsKHR(s_gpu, s_surface, &n, formats.data());
    // 8-bit UNORM, as D3D11's back buffer (not sRGB: the game's colours are shown as they are)
    VkSurfaceFormatKHR format = formats.empty() ? VkSurfaceFormatKHR{ VK_FORMAT_B8G8R8A8_UNORM, VK_COLOR_SPACE_SRGB_NONLINEAR_KHR } : formats[0];
    for (auto& f : formats)
        if (f.format == VK_FORMAT_B8G8R8A8_UNORM || f.format == VK_FORMAT_R8G8B8A8_UNORM)
        {
            format = f;
            break;
        }
    vkGetPhysicalDeviceSurfacePresentModesKHR(s_gpu, s_surface, &n, nullptr);
    std::vector<VkPresentModeKHR> modes(n);
    vkGetPhysicalDeviceSurfacePresentModesKHR(s_gpu, s_surface, &n, modes.data());
    auto has = [&](VkPresentModeKHR m) { return std::find(modes.begin(), modes.end(), m) != modes.end(); };
    s_swapVsync = g_videoConfig.vsync;
    VkPresentModeKHR mode = VK_PRESENT_MODE_FIFO_KHR;   // (always there: VSync)
    if (!s_swapVsync)
        mode = has(VK_PRESENT_MODE_MAILBOX_KHR) ? VK_PRESENT_MODE_MAILBOX_KHR
             : has(VK_PRESENT_MODE_IMMEDIATE_KHR) ? VK_PRESENT_MODE_IMMEDIATE_KHR
                                                  : VK_PRESENT_MODE_FIFO_KHR;
    VkSwapchainCreateInfoKHR ci{ VK_STRUCTURE_TYPE_SWAPCHAIN_CREATE_INFO_KHR };
    ci.surface = s_surface;
    ci.minImageCount = caps.maxImageCount ? std::min(caps.minImageCount + 1, caps.maxImageCount) : caps.minImageCount + 1;
    ci.imageFormat = format.format;
    ci.imageColorSpace = format.colorSpace;
    ci.imageExtent = extent;
    ci.imageArrayLayers = 1;
    ci.imageUsage = VK_IMAGE_USAGE_TRANSFER_DST_BIT | VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT;
    // drawn on one queue family and presented on another: the images are shared by both (as
    // Dolphin's SwapChain.cpp does when the graphics and present families differ)
    uint32_t families[2] = { s_queueFamily, s_presentFamily };
    if (s_presentFamily != s_queueFamily)
    {
        ci.imageSharingMode = VK_SHARING_MODE_CONCURRENT;
        ci.queueFamilyIndexCount = 2;
        ci.pQueueFamilyIndices = families;
    }
    else ci.imageSharingMode = VK_SHARING_MODE_EXCLUSIVE;
    ci.preTransform = transform;
    ci.compositeAlpha = (caps.supportedCompositeAlpha & VK_COMPOSITE_ALPHA_OPAQUE_BIT_KHR) ? VK_COMPOSITE_ALPHA_OPAQUE_BIT_KHR
                                                                                           : VK_COMPOSITE_ALPHA_INHERIT_BIT_KHR;
    ci.presentMode = mode;
    ci.clipped = VK_TRUE;
    ci.oldSwapchain = s_swapchain;
    VkSwapchainKHR sc = VK_NULL_HANDLE;
    VkResult r = vkCreateSwapchainKHR(s_dev, &ci, nullptr, &sc);
    DestroySwapViews();
    if (s_swapchain) vkDestroySwapchainKHR(s_dev, s_swapchain, nullptr);
    for (VkSemaphore sem : s_rendered) vkDestroySemaphore(s_dev, sem, nullptr);
    s_rendered.clear();
    s_swapchain = sc;
    if (r != VK_SUCCESS)
    {
        LOG_ERROR("Vulkan: vkCreateSwapchainKHR failed ({})", (int)r);
        return false;
    }
    vkGetSwapchainImagesKHR(s_dev, s_swapchain, &n, nullptr);
    s_swapImages.resize(n);
    vkGetSwapchainImagesKHR(s_dev, s_swapchain, &n, s_swapImages.data());
    for (VkImage image : s_swapImages)
        s_swapViews.push_back(CreateColorView(image, format.format));
    s_rendered.resize(n);
    VkSemaphoreCreateInfo si{ VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO };
    for (auto& sem : s_rendered) vkCreateSemaphore(s_dev, &si, nullptr, &sem);
    s_swapFormat = format.format;
    s_swapExtent = extent;
    s_swapDirty = false;
    LOG_INFO("Vulkan: swap chain {}x{}, {} images, format {}, present mode {}", extent.width, extent.height, n,
             (int)format.format, (int)mode);
    return true;
}

void SwapImageBarrier(VkCommandBuffer cb, VkImage image, VkImageLayout from, VkImageLayout to)
{
    VkImageMemoryBarrier ib{ VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER };
    ib.srcAccessMask = VK_ACCESS_MEMORY_WRITE_BIT;
    ib.dstAccessMask = VK_ACCESS_MEMORY_READ_BIT | VK_ACCESS_MEMORY_WRITE_BIT;
    ib.oldLayout = from;
    ib.newLayout = to;
    ib.srcQueueFamilyIndex = ib.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    ib.image = image;
    ib.subresourceRange = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1 };
    vkCmdPipelineBarrier(cb, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, 0, 0, nullptr, 0,
                         nullptr, 1, &ib);
}
// The shown picture: image (w x h, in TRANSFER_DST_OPTIMAL) cleared to black, then the
// texture's region scaled into its place with linear filtering (vkCmdBlitImage)
void DrawPicture(VkCommandBuffer cb, VkImage image, float w, float h, GfxTexture* tex, float u0, float v0, float u1, float v1,
                 int scale)
{
    VkClearColorValue black{};
    black.float32[3] = 1.0f;
    VkImageSubresourceRange all{ VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1 };
    vkCmdClearColorImage(cb, image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, &black, 1, &all);
    if (!tex) return;
    VkTex* t = V(tex);
    int texW = (int)(t->w * (u1 - u0)), texH = (int)(t->h * (v1 - v0));
    VideoRect place = Video_PlacePicture(texW, texH, scale, u0, v0, u1, v1, w, h);
    SwapImageBarrier(cb, image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL);
    VkImageBlit b{};
    b.srcSubresource = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1 };
    b.srcOffsets[0] = { (int32_t)std::lround(u0 * t->w), (int32_t)std::lround(v0 * t->h), 0 };
    b.srcOffsets[1] = { (int32_t)std::lround(u1 * t->w), (int32_t)std::lround(v1 * t->h), 1 };
    b.dstSubresource = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1 };
    b.dstOffsets[0] = { (int32_t)std::lround(place.x), (int32_t)std::lround(place.y), 0 };
    b.dstOffsets[1] = { (int32_t)std::lround(place.x + place.w), (int32_t)std::lround(place.y + place.h), 1 };
    if (b.dstOffsets[1].x > b.dstOffsets[0].x && b.dstOffsets[1].y > b.dstOffsets[0].y)
        vkCmdBlitImage(cb, t->image, VK_IMAGE_LAYOUT_GENERAL, image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &b, VK_FILTER_LINEAR);
    t->lastUse = s_serial;
}

#ifdef _WIN32
// ------------------------------------------------------------ drawing inside the hub's window
// The hub's shared Direct3D 11 textures (platform/embed.h), imported as Vulkan images
// (VK_KHR_external_memory_win32, handle type D3D11_TEXTURE), each frame's picture blitted into
// the one the hub isn't reading, its keyed mutex taken and let go by the frame's own submit
// (VK_KHR_win32_keyed_mutex), as a D3D11 device would. No swap chain while this is on.
struct HubImage
{
    VkImage image = VK_NULL_HANDLE;
    VkDeviceMemory memory = VK_NULL_HANDLE;
    VkImageView view = VK_NULL_HANDLE;   // (the overlay draws through it)
};
HubImage s_hubImages[kEmbedBuffers];
uint32_t s_hubGeneration = 0;   // the textures' generation imported (0: none)

void DestroyHubImages()
{
    for (HubImage& h : s_hubImages)
    {
        if (h.view) vkDestroyImageView(s_dev, h.view, nullptr);
        if (h.image) vkDestroyImage(s_dev, h.image, nullptr);
        if (h.memory) vkFreeMemory(s_dev, h.memory, nullptr);
        h = HubImage{};
    }
    s_hubGeneration = 0;
}

bool ImportHubImages()
{
    DestroyHubImages();
    const VkExternalMemoryHandleTypeFlagBits type = VK_EXTERNAL_MEMORY_HANDLE_TYPE_D3D11_TEXTURE_BIT;
    for (int i = 0; i < kEmbedBuffers; i++)
    {
        HubImage& h = s_hubImages[i];
        HANDLE handle = (HANDLE)Embed_Texture(i).handle;
        VkExternalMemoryImageCreateInfo ext{ VK_STRUCTURE_TYPE_EXTERNAL_MEMORY_IMAGE_CREATE_INFO };
        ext.handleTypes = type;
        VkImageCreateInfo ci{ VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO, &ext };
        ci.imageType = VK_IMAGE_TYPE_2D;
        ci.format = VK_FORMAT_R8G8B8A8_UNORM;   // (the textures' DXGI_FORMAT_R8G8B8A8_UNORM)
        ci.extent = { Embed_TexturesWidth(), Embed_TexturesHeight(), 1 };
        ci.mipLevels = ci.arrayLayers = 1;
        ci.samples = VK_SAMPLE_COUNT_1_BIT;
        ci.tiling = VK_IMAGE_TILING_OPTIMAL;
        ci.usage = VK_IMAGE_USAGE_TRANSFER_DST_BIT | VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT;
        ci.sharingMode = VK_SHARING_MODE_EXCLUSIVE;
        ci.initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;
        VkResult r = vkCreateImage(s_dev, &ci, nullptr, &h.image);
        VkMemoryWin32HandlePropertiesKHR hp{ VK_STRUCTURE_TYPE_MEMORY_WIN32_HANDLE_PROPERTIES_KHR };
        if (r == VK_SUCCESS) r = s_getHandleProps(s_dev, type, handle, &hp);
        if (r != VK_SUCCESS)
        {
            LOG_WARN("Vulkan: cannot import the hub's shared texture {} ({})", i, (int)r);
            DestroyHubImages();
            return false;
        }
        VkMemoryRequirements req;
        vkGetImageMemoryRequirements(s_dev, h.image, &req);
        uint32_t bits = req.memoryTypeBits & hp.memoryTypeBits;
        if (!bits) bits = hp.memoryTypeBits;
        uint32_t typeIndex = 0;
        while (typeIndex < 32 && !(bits & (1u << typeIndex))) typeIndex++;
        // (a Direct3D 11 texture is imported as a dedicated allocation of its own)
        VkMemoryDedicatedAllocateInfo dedicated{ VK_STRUCTURE_TYPE_MEMORY_DEDICATED_ALLOCATE_INFO };
        dedicated.image = h.image;
        VkImportMemoryWin32HandleInfoKHR import{ VK_STRUCTURE_TYPE_IMPORT_MEMORY_WIN32_HANDLE_INFO_KHR, &dedicated };
        import.handleType = type;
        import.handle = handle;   // (importing doesn't take the handle: it stays the texture's)
        VkMemoryAllocateInfo ai{ VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, &import };
        ai.allocationSize = req.size;
        ai.memoryTypeIndex = typeIndex;
        r = typeIndex < 32 ? vkAllocateMemory(s_dev, &ai, nullptr, &h.memory) : VK_ERROR_FEATURE_NOT_PRESENT;
        if (r == VK_SUCCESS) r = vkBindImageMemory(s_dev, h.image, h.memory, 0);
        if (r != VK_SUCCESS)
        {
            LOG_WARN("Vulkan: cannot import the hub's shared texture {} ({})", i, (int)r);
            DestroyHubImages();
            return false;
        }
        h.view = CreateColorView(h.image, VK_FORMAT_R8G8B8A8_UNORM);
    }
    s_hubGeneration = Embed_TexturesGeneration();
    LOG_INFO("Vulkan: drawing into the hub's window ({}x{} shared textures)", Embed_TexturesWidth(), Embed_TexturesHeight());
    return true;
}

// Gives up drawing for the hub: the game window becomes one of its own and gets a swap chain
void LeaveHub()
{
    vkDeviceWaitIdle(s_dev);
    DestroyHubImages();
    Embed_ReleaseTextures();
    s_hub = false;
    Embed_Leave();
    s_swapDirty = true;
}

void PresentToHub(GfxTexture* tex, float u0, float v0, float u1, float v1, int scale)
{
    // (first frame, the hub's game area resized, or the textures lost: made and imported again)
    if (Window_TakeResized() || !s_hubGeneration)
    {
        int cw, ch;
        Window_ClientSize(cw, ch);
        vkDeviceWaitIdle(s_dev);
        DestroyHubImages();
        if (!Embed_MakeTextures(nullptr, (uint32_t)std::max(1, cw), (uint32_t)std::max(1, ch)) || !ImportHubImages())
        {
            LeaveHub();
            SubmitAndAdvance(VK_NULL_HANDLE, VK_NULL_HANDLE);
            return;
        }
    }
    int index = Embed_NextTexture();
    VkImage image = s_hubImages[index].image;
    VkCommandBuffer cb = Cur().draw;
    // taken over from Direct3D 11 (its contents don't matter: cleared), drawn, given back
    VkImageMemoryBarrier ib{ VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER };
    ib.srcAccessMask = 0;
    ib.dstAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
    ib.oldLayout = VK_IMAGE_LAYOUT_UNDEFINED;
    ib.newLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
    ib.srcQueueFamilyIndex = VK_QUEUE_FAMILY_EXTERNAL;
    ib.dstQueueFamilyIndex = s_queueFamily;
    ib.image = image;
    ib.subresourceRange = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1 };
    vkCmdPipelineBarrier(cb, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT, 0, 0, nullptr, 0, nullptr, 1, &ib);
    DrawPicture(cb, image, (float)Embed_TexturesWidth(), (float)Embed_TexturesHeight(), tex, u0, v0, u1, v1, scale);
    DrawOverlay(cb, image, s_hubImages[index].view, VK_FORMAT_R8G8B8A8_UNORM, Embed_TexturesWidth(), Embed_TexturesHeight());
    ib.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
    ib.dstAccessMask = 0;
    ib.oldLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
    ib.newLayout = VK_IMAGE_LAYOUT_GENERAL;
    ib.srcQueueFamilyIndex = s_queueFamily;
    ib.dstQueueFamilyIndex = VK_QUEUE_FAMILY_EXTERNAL;
    vkCmdPipelineBarrier(cb, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT, 0, 0, nullptr, 0, nullptr, 1, &ib);
    // the keyed mutex: key 0 taken before this submit's work, let go after it (the hub holds it
    // only while it copies the newest frame, never this one for long)
    VkDeviceMemory memory = s_hubImages[index].memory;
    const uint64_t key = 0;
    const uint32_t timeout = INFINITE;
    VkWin32KeyedMutexAcquireReleaseInfoKHR km{ VK_STRUCTURE_TYPE_WIN32_KEYED_MUTEX_ACQUIRE_RELEASE_INFO_KHR };
    km.acquireCount = km.releaseCount = 1;
    km.pAcquireSyncs = km.pReleaseSyncs = &memory;
    km.pAcquireKeys = km.pReleaseKeys = &key;
    km.pAcquireTimeouts = &timeout;
    SubmitAndAdvance(VK_NULL_HANDLE, VK_NULL_HANDLE, &km);
    Embed_Publish(index, g_videoConfig.vsync);
    s_color = s_depth = nullptr;
}
#endif
}   // namespace

void Gfx_Present(GfxTexture* tex, float u0, float v0, float u1, float v1, int scale)
{
    EndRendering();
    SavePipelineCacheIfDue();   // (new pipelines since the last save: to disk, now and then)
#ifdef _WIN32
    if (s_hub)
    {
        PresentToHub(tex, u0, v0, u1, v1, scale);
        return;
    }
#endif
    // Android: no surface while the app is in the background (the frame's work still goes to
    // the GPU), and a new one when it comes back (a new Vulkan surface and swap chain)
    int generation = Window_SurfaceGeneration();
    if (generation < 0)
    {
        SubmitAndAdvance(VK_NULL_HANDLE, VK_NULL_HANDLE);
        return;
    }
    if (generation != s_surfaceGeneration)
    {
        vkDeviceWaitIdle(s_dev);
        DestroySwapchain();
        vkDestroySurfaceKHR(s_instance, s_surface, nullptr);
        s_surface = VK_NULL_HANDLE;
        uint64_t surface = 0;
        if (!Window_VulkanCreateSurface(s_instance, &surface))
        {
            SubmitAndAdvance(VK_NULL_HANDLE, VK_NULL_HANDLE);
            return;
        }
        s_surface = (VkSurfaceKHR)surface;
        s_surfaceGeneration = generation;
        s_swapDirty = true;
        LOG_INFO("Vulkan: a new surface for the window");
    }
    if (Window_TakeResized() || s_swapVsync != g_videoConfig.vsync) s_swapDirty = true;
    if (s_swapDirty || !s_swapchain)
    {
        vkDeviceWaitIdle(s_dev);
        if (!CreateSwapchain())
        {
            // (minimized, or no swap chain: the frame's work still goes to the GPU)
            SubmitAndAdvance(VK_NULL_HANDLE, VK_NULL_HANDLE);
            return;
        }
    }
    Frame& f = Cur();
    uint32_t index = 0;
    VkResult r = vkAcquireNextImageKHR(s_dev, s_swapchain, UINT64_MAX, f.acquired, VK_NULL_HANDLE, &index);
    if (r == VK_ERROR_OUT_OF_DATE_KHR)
    {
        s_swapDirty = true;
        SubmitAndAdvance(VK_NULL_HANDLE, VK_NULL_HANDLE);
        return;
    }
    if (r == VK_SUBOPTIMAL_KHR && !SameSurface()) s_swapDirty = true;   // (shown; made again next frame)
    VkCommandBuffer cb = f.draw;
    VkImage image = s_swapImages[index];
    SwapImageBarrier(cb, image, VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL);
    DrawPicture(cb, image, (float)s_swapExtent.width, (float)s_swapExtent.height, tex, u0, v0, u1, v1, scale);
    DrawOverlay(cb, image, index < s_swapViews.size() ? s_swapViews[index] : VK_NULL_HANDLE, s_swapFormat, s_swapExtent.width,
                s_swapExtent.height);
    SwapImageBarrier(cb, image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, VK_IMAGE_LAYOUT_PRESENT_SRC_KHR);
    VkSemaphore rendered = s_rendered[index];
    SubmitAndAdvance(f.acquired, rendered);
    VkPresentInfoKHR pi{ VK_STRUCTURE_TYPE_PRESENT_INFO_KHR };
    pi.waitSemaphoreCount = 1;
    pi.pWaitSemaphores = &rendered;
    pi.swapchainCount = 1;
    pi.pSwapchains = &s_swapchain;
    pi.pImageIndices = &index;
    r = vkQueuePresentKHR(s_presentQueue, &pi);   // (s_queue itself unless the GPU presents from another family)
    if (r == VK_ERROR_OUT_OF_DATE_KHR || (r == VK_SUBOPTIMAL_KHR && !SameSurface())) s_swapDirty = true;
    else if (r != VK_SUCCESS && r != VK_SUBOPTIMAL_KHR)
    {
        static int n = 0;
        if (n++ < 5) LOG_ERROR("Vulkan: vkQueuePresentKHR failed ({})", (int)r);
    }
    // (the next draws set their target again, as after the D3D11 present)
    s_color = s_depth = nullptr;
}

// ------------------------------------------------------------ the device
namespace
{
bool HasExtension(const std::vector<VkExtensionProperties>& list, const char* name)
{
    for (auto& e : list)
        if (!strcmp(e.extensionName, name)) return true;
    return false;
}

// A Vulkan loader hides drivers that run on another API and lack a few features (MoltenVK, on
// Apple's Metal) unless the program says it knows about them (VK_KHR_portability_enumeration).
// Everything such a driver may lack here is asked for before it is used (CreateDevice's features).
void AskForPortabilityDrivers(VkInstanceCreateInfo& ici, std::vector<const char*>& extensions, PFN_vkGetInstanceProcAddr gipa)
{
#ifdef __APPLE__
    auto list = (PFN_vkEnumerateInstanceExtensionProperties)gipa(VK_NULL_HANDLE, "vkEnumerateInstanceExtensionProperties");
    uint32_t n = 0;
    if (!list || list(nullptr, &n, nullptr) != VK_SUCCESS) return;
    std::vector<VkExtensionProperties> have(n);
    list(nullptr, &n, have.data());
    if (!HasExtension(have, VK_KHR_PORTABILITY_ENUMERATION_EXTENSION_NAME)) return;
    extensions.push_back(VK_KHR_PORTABILITY_ENUMERATION_EXTENSION_NAME);
    ici.flags |= VK_INSTANCE_CREATE_ENUMERATE_PORTABILITY_BIT_KHR;
    ici.enabledExtensionCount = (uint32_t)extensions.size();
    ici.ppEnabledExtensionNames = extensions.data();
#else
    (void)ici, (void)extensions, (void)gipa;
#endif
}

bool CreateDevice()
{
    vkGetInstanceProcAddr = (PFN_vkGetInstanceProcAddr)Window_VulkanGetInstanceProcAddr();
    if (!vkGetInstanceProcAddr)
    {
        LOG_ERROR("Vulkan: no Vulkan loader (install the GPU's Vulkan driver)");
        return false;
    }
#define VK_LOAD_GLOBAL(name) name = (PFN_##name)vkGetInstanceProcAddr(VK_NULL_HANDLE, #name);
    VK_GLOBAL_FUNCS(VK_LOAD_GLOBAL)
#undef VK_LOAD_GLOBAL
    uint32_t version = VK_API_VERSION_1_0;
    if (vkEnumerateInstanceVersion) vkEnumerateInstanceVersion(&version);
    if (version < VK_API_VERSION_1_3)
    {
        LOG_ERROR("Vulkan: version {}.{} found; 1.3 is needed", VK_API_VERSION_MAJOR(version), VK_API_VERSION_MINOR(version));
        return false;
    }
    std::vector<const char*> extensions = Window_VulkanInstanceExtensions();
    VkApplicationInfo app{ VK_STRUCTURE_TYPE_APPLICATION_INFO };
    app.pApplicationName = "RecompArch";
    app.pEngineName = "RecompArch";
    app.apiVersion = VK_API_VERSION_1_3;
    VkInstanceCreateInfo ici{ VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO };
    ici.pApplicationInfo = &app;
    ici.enabledExtensionCount = (uint32_t)extensions.size();
    ici.ppEnabledExtensionNames = extensions.data();
    // RECOMP_VK_VALIDATION=1: Khronos's validation layer, when it is installed (development)
    const char* layer = "VK_LAYER_KHRONOS_validation";
    if (const char* v = getenv("RECOMP_VK_VALIDATION"); v && *v == '1')
    {
        ici.enabledLayerCount = 1;
        ici.ppEnabledLayerNames = &layer;
    }
    AskForPortabilityDrivers(ici, extensions, vkGetInstanceProcAddr);
    VkResult r = vkCreateInstance(&ici, nullptr, &s_instance);
    if (r != VK_SUCCESS && ici.enabledLayerCount)
    {
        LOG_WARN("Vulkan: the validation layer isn't installed: going on without it");
        ici.enabledLayerCount = 0;
        r = vkCreateInstance(&ici, nullptr, &s_instance);
    }
    if (r != VK_SUCCESS)
    {
        LOG_ERROR("Vulkan: vkCreateInstance failed ({})", (int)r);
        return false;
    }
#define VK_LOAD_INSTANCE(name) name = (PFN_##name)vkGetInstanceProcAddr(s_instance, #name);
    VK_INSTANCE_FUNCS(VK_LOAD_INSTANCE)
#undef VK_LOAD_INSTANCE
    uint64_t surface = 0;
    s_surfaceGeneration = Window_SurfaceGeneration();
    if (!Window_VulkanCreateSurface(s_instance, &surface)) return false;
    s_surface = (VkSurfaceKHR)surface;

    // the GPU: Vulkan 1.3 with a queue that draws and presents, push descriptors and a swap
    // chain; a discrete one first
    uint32_t n = 0;
    vkEnumeratePhysicalDevices(s_instance, &n, nullptr);
    std::vector<VkPhysicalDevice> gpus(n);
    vkEnumeratePhysicalDevices(s_instance, &n, gpus.data());
    int bestScore = -1;
#ifdef _WIN32
    // drawing inside the hub's window (platform/embed.h): the GPU the hub draws with, able to
    // import its Direct3D 11 textures and take their keyed mutexes, comes first
    bool bestHub = false;
    uint8_t hubLuid[8];
    bool hubLuidKnown = Embed_Active() && Embed_HubLuid(hubLuid);
#endif
    for (VkPhysicalDevice g : gpus)
    {
        VkPhysicalDeviceProperties p;
        vkGetPhysicalDeviceProperties(g, &p);
        uint32_t en = 0;
        vkEnumerateDeviceExtensionProperties(g, nullptr, &en, nullptr);
        std::vector<VkExtensionProperties> exts(en);
        vkEnumerateDeviceExtensionProperties(g, nullptr, &en, exts.data());
        if (p.apiVersion < VK_API_VERSION_1_3 || !HasExtension(exts, VK_KHR_SWAPCHAIN_EXTENSION_NAME) ||
            !HasExtension(exts, VK_KHR_PUSH_DESCRIPTOR_EXTENSION_NAME))
        {
            // (which of the three it lacks, and the version it has: an Android phone's report
            // said only that it can't be used, Sentry RECOMPARCH-11)
            LOG_INFO("Vulkan: {} can't be used (needs Vulkan 1.3, swap chains and push descriptors): Vulkan {}.{}.{}, "
                     "swap chains {}, push descriptors {}", std::string_view(p.deviceName), VK_API_VERSION_MAJOR(p.apiVersion),
                     VK_API_VERSION_MINOR(p.apiVersion), VK_API_VERSION_PATCH(p.apiVersion),
                     HasExtension(exts, VK_KHR_SWAPCHAIN_EXTENSION_NAME), HasExtension(exts, VK_KHR_PUSH_DESCRIPTOR_EXTENSION_NAME));
            g_videoFailReason = std::format("the GPU {} lacks what the Vulkan renderer needs (Vulkan 1.3, swap chains, "
                                            "push descriptors)", std::string_view(p.deviceName));
            continue;
        }
        g_videoFailReason = std::format("the GPU {} can't show pictures in this window (no queue that can present)",
                                        std::string_view(p.deviceName));
        uint32_t qn = 0;
        vkGetPhysicalDeviceQueueFamilyProperties(g, &qn, nullptr);
        std::vector<VkQueueFamilyProperties> qs(qn);
        vkGetPhysicalDeviceQueueFamilyProperties(g, &qn, qs.data());
        // The queue families: one that draws, and one that presents to this window,
        // preferably the same one (Dolphin, VideoBackends/Vulkan/VulkanContext.cpp: "Prefer
        // one queue family index that does both graphics and present"; otherwise the first
        // of each, as two queues). Each family is logged with what it can do and the query's
        // result, so a GPU that fails here says exactly why in the player's report.
        uint32_t drawFamily = qn, presentFamily = qn;
        for (uint32_t q = 0; q < qn; q++)
        {
            bool draws = (qs[q].queueFlags & VK_QUEUE_GRAPHICS_BIT) != 0;
            VkBool32 present = VK_FALSE;
            VkResult pr = vkGetPhysicalDeviceSurfaceSupportKHR(g, q, s_surface, &present);
#ifdef __ANDROID__
            // On Android every queue family of every GPU can present to any window (the
            // Vulkan spec, VK_KHR_android_surface: "all physical devices and queue families
            // must be capable of presentation with any native window"). A driver whose query
            // fails or says no (one has been seen reporting no queue that presents, Sentry
            // RECOMPARCH-X) is taken at the spec's word; a real problem with the window then
            // shows when the swap chain is made, with its own error.
            if (pr != VK_SUCCESS || !present)
            {
                LOG_WARN("Vulkan: {} queue family {}: the present query said {} (result {}); Android presents from every "
                         "family, so it is used", std::string_view(p.deviceName), q, (bool)present, (int)pr);
                present = VK_TRUE;
            }
#endif
            LOG_INFO("Vulkan: {} queue family {}: flags {:x}, {} queue(s), draws {}, presents {} (result {})", std::string_view(p.deviceName), q,
                     (uint32_t)qs[q].queueFlags, qs[q].queueCount, draws, (bool)present, (int)pr);
            if (draws && present)
            {
                drawFamily = presentFamily = q;
                break;
            }
            if (draws && drawFamily == qn) drawFamily = q;
            if (present && presentFamily == qn) presentFamily = q;
        }
        if (drawFamily == qn)
        {
            g_videoFailReason = std::format("the GPU {} has no queue that can draw", std::string_view(p.deviceName));
            continue;
        }
        if (presentFamily == qn) continue;   // (g_videoFailReason: no queue that can present)
        // test aid RECOMP_VK_PRESENT_FAMILY=<n>: present from family n (when it can), to try
        // the two-queue path on a GPU that doesn't need it
        if (const char* pf = getenv("RECOMP_VK_PRESENT_FAMILY"); pf && *pf)
        {
            uint32_t want = (uint32_t)atoi(pf);
            VkBool32 ok = VK_FALSE;
            if (want < qn && vkGetPhysicalDeviceSurfaceSupportKHR(g, want, s_surface, &ok) == VK_SUCCESS && ok)
            {
                presentFamily = want;
                LOG_INFO("Vulkan: RECOMP_VK_PRESENT_FAMILY: presenting from queue family {}", want);
            }
            else LOG_WARN("Vulkan: RECOMP_VK_PRESENT_FAMILY: queue family {} can't present here", want);
        }
        {
            uint32_t q = drawFamily;
            int score = p.deviceType == VK_PHYSICAL_DEVICE_TYPE_DISCRETE_GPU ? 3 : p.deviceType == VK_PHYSICAL_DEVICE_TYPE_INTEGRATED_GPU ? 2 : 1;
#ifdef _WIN32
            bool hub = false;
            if (Embed_Active() && HasExtension(exts, VK_KHR_EXTERNAL_MEMORY_WIN32_EXTENSION_NAME) &&
                HasExtension(exts, VK_KHR_WIN32_KEYED_MUTEX_EXTENSION_NAME))
            {
                VkPhysicalDeviceIDProperties id{ VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_ID_PROPERTIES };
                VkPhysicalDeviceProperties2 p2{ VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2, &id };
                vkGetPhysicalDeviceProperties2(g, &p2);
                hub = !hubLuidKnown || (id.deviceLUIDValid && memcmp(id.deviceLUID, hubLuid, 8) == 0);
            }
            if (hub) score += 10;
#endif
            if (score > bestScore)
            {
                bestScore = score;
                s_gpu = g;
                s_queueFamily = q;
                s_presentFamily = presentFamily;
#ifdef _WIN32
                bestHub = hub;
#endif
            }
        }
    }
    if (!s_gpu)
    {
        LOG_ERROR("Vulkan: no GPU that can draw and present here");
        // (the reason the last GPU gave, set above; with only "video init failed" a report
        // can't tell why every game failed on a device, Sentry RECOMPARCH-X)
        return false;
    }
    g_videoFailReason.clear();
    vkGetPhysicalDeviceProperties(s_gpu, &s_props);
    vkGetPhysicalDeviceMemoryProperties(s_gpu, &s_memProps);
    if (s_presentFamily != s_queueFamily)
        LOG_INFO("Vulkan: draws on queue family {}, presents on queue family {}", s_queueFamily, s_presentFamily);
    // ARM Mali (Dolphin's vendor check, VideoBackends/Vulkan/VulkanContext.cpp: vendor ID
    // 0x13B6 or "Mali" in the name; 0x13B5 is ARM's own PCI vendor ID): read-backs in coherent
    // memory (s_coherentReadback)
    s_coherentReadback = s_props.vendorID == 0x13B5 || s_props.vendorID == 0x13B6 || strstr(s_props.deviceName, "Mali");
    if (s_coherentReadback) LOG_INFO("Vulkan: ARM Mali: read-backs in coherent memory (Dolphin's BUG_SLOW_CACHED_READBACK_MEMORY)");
    // ...and its shader compiler's broken vector AND (GfxCaps::brokenVectorBitwiseAnd: Dolphin's
    // BUG_BROKEN_VECTOR_BITWISE_AND, which it sets for ARM's driver on Vulkan too)
    s_caps.brokenVectorBitwiseAnd = s_coherentReadback;
    // Qualcomm (PCI vendor 0x5143) on Android: 24-bit depth (s_depthFormat), when it can be
    // drawn to, sampled and copied. RECOMP_VK_DEPTH24=1 uses it anywhere (to test it on a PC).
    bool qualcommAndroid = false;
#ifdef __ANDROID__
    qualcommAndroid = s_props.vendorID == 0x5143;
#endif
    const char* forceD24 = getenv("RECOMP_VK_DEPTH24");
    if (qualcommAndroid || (forceD24 && *forceD24 == '1'))
    {
        VkFormatProperties fp;
        vkGetPhysicalDeviceFormatProperties(s_gpu, VK_FORMAT_D24_UNORM_S8_UINT, &fp);
        VkFormatFeatureFlags need = VK_FORMAT_FEATURE_DEPTH_STENCIL_ATTACHMENT_BIT | VK_FORMAT_FEATURE_SAMPLED_IMAGE_BIT |
                                    VK_FORMAT_FEATURE_TRANSFER_SRC_BIT | VK_FORMAT_FEATURE_TRANSFER_DST_BIT;
        if ((fp.optimalTilingFeatures & need) == need)
        {
            s_depthFormat = VK_FORMAT_D24_UNORM_S8_UINT;
            LOG_INFO("Vulkan: 24-bit depth ({})", qualcommAndroid ? "Qualcomm on Android: its 32-bit depth clears have no effect"
                                                                  : "RECOMP_VK_DEPTH24");
        }
        else LOG_WARN("Vulkan: 24-bit depth isn't supported here; 32-bit float depth");
    }
    VkPhysicalDeviceVulkan13Features f13{ VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_3_FEATURES };
    VkPhysicalDeviceVulkan12Features f12{ VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_2_FEATURES, &f13 };
    VkPhysicalDeviceVulkan11Features f11{ VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_1_FEATURES, &f12 };
    VkPhysicalDeviceFeatures2 f2{ VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2, &f11 };
    vkGetPhysicalDeviceFeatures2(s_gpu, &f2);
    if (!f13.dynamicRendering || !f11.shaderDrawParameters)
    {
        LOG_ERROR("Vulkan: {} lacks dynamic rendering or shader draw parameters", std::string_view(s_props.deviceName));
        return false;
    }
    // what we use of what it has
    VkPhysicalDeviceFeatures want{};
    want.depthClamp = f2.features.depthClamp;
    want.dualSrcBlend = f2.features.dualSrcBlend;
    want.logicOp = f2.features.logicOp;
    want.samplerAnisotropy = f2.features.samplerAnisotropy;
    want.textureCompressionBC = f2.features.textureCompressionBC;
    s_depthClamp = want.depthClamp;
    s_anisotropy = want.samplerAnisotropy;
    s_caps.logicOp = want.logicOp;
    s_caps.bcTextures = want.textureCompressionBC;
    // GX's depth clipping where the depth is clamped (shadergen.h g_gxClipDistance)
    want.shaderClipDistance = f2.features.shaderClipDistance;
    s_caps.clipDistance = want.shaderClipDistance;
    s_dualSource = s_caps.dualSourceBlend = want.dualSrcBlend;
    s_caps.nativeShaders = ShaderLanguage::GlslVulkan;
    // anti-aliasing: the most samples the EFB's colour and depth can be drawn and read with, and
    // per-sample shading (SSAA: the pixel shaders' "sample" inputs need sampleRateShading)
    want.sampleRateShading = f2.features.sampleRateShading;
    s_caps.sampleShading = s_caps.pipelineSampleShading = want.sampleRateShading;
    {
        const VkPhysicalDeviceLimits& l = s_props.limits;
        VkSampleCountFlags n = l.framebufferColorSampleCounts & l.framebufferDepthSampleCounts & l.sampledImageColorSampleCounts &
                               l.sampledImageDepthSampleCounts;
        s_caps.maxSamples = 1;
        for (uint32_t c = 2; c <= 8; c *= 2)
            if (n & c) s_caps.maxSamples = c;
    }
    // occlusion counts (Gfx_CreateQuery, the pixel engine's performance counters): exact counts
    // (occlusionQueryPrecise; without it a query may only say "some" or "none") and resetting a
    // query from the CPU before it is used again (hostQueryReset, which Vulkan 1.2 requires)
    want.occlusionQueryPrecise = f2.features.occlusionQueryPrecise;
    s_queries = want.occlusionQueryPrecise && f12.hostQueryReset;
    VkPhysicalDeviceVulkan13Features use13{ VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_3_FEATURES };
    use13.dynamicRendering = VK_TRUE;
    VkPhysicalDeviceVulkan12Features use12{ VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_2_FEATURES, &use13 };
    use12.hostQueryReset = f12.hostQueryReset;
    // (vkd3d-shader's SPIR-V reads SV_VertexID through the draw parameters)
    VkPhysicalDeviceVulkan11Features use11{ VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_1_FEATURES, &use12 };
    use11.shaderDrawParameters = VK_TRUE;
    VkPhysicalDeviceFeatures2 use{ VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2, &use11 };
    use.features = want;
    // one queue, or two when the presenting family isn't the drawing one (as Dolphin:
    // VulkanContext.cpp, queueCreateInfoCount 2 when the families differ)
    float priority = 1.0f;
    VkDeviceQueueCreateInfo qis[2]{};
    for (uint32_t i = 0; i < 2; i++)
    {
        qis[i].sType = VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO;
        qis[i].queueFamilyIndex = i == 0 ? s_queueFamily : s_presentFamily;
        qis[i].queueCount = 1;
        qis[i].pQueuePriorities = &priority;
    }
    std::vector<const char*> devExts = { VK_KHR_SWAPCHAIN_EXTENSION_NAME, VK_KHR_PUSH_DESCRIPTOR_EXTENSION_NAME };
#ifdef _WIN32
    // (test aid RECOMP_EMBED_OWN_WINDOW=1: as a GPU that can't, the game's own window instead)
    const char* own = getenv("RECOMP_EMBED_OWN_WINDOW");
    s_hub = bestHub && !(own && *own == '1');
    if (s_hub) devExts.insert(devExts.end(), { VK_KHR_EXTERNAL_MEMORY_WIN32_EXTENSION_NAME, VK_KHR_WIN32_KEYED_MUTEX_EXTENSION_NAME });
    else if (Embed_Active()) LOG_INFO("Vulkan: {} can't take the hub's shared textures (VK_KHR_external_memory_win32 and VK_KHR_win32_keyed_mutex on the hub's GPU)", std::string_view(s_props.deviceName));
#endif
#ifdef __APPLE__
    // (Vulkan's rule: a device that offers this extension wants to hear that its limits are known)
    {
        uint32_t en = 0;
        vkEnumerateDeviceExtensionProperties(s_gpu, nullptr, &en, nullptr);
        std::vector<VkExtensionProperties> exts(en);
        vkEnumerateDeviceExtensionProperties(s_gpu, nullptr, &en, exts.data());
        if (HasExtension(exts, "VK_KHR_portability_subset")) devExts.push_back("VK_KHR_portability_subset");
    }
#endif
    VkDeviceCreateInfo dci{ VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO, &use };
    dci.queueCreateInfoCount = s_presentFamily != s_queueFamily ? 2 : 1;
    dci.pQueueCreateInfos = qis;
    dci.enabledExtensionCount = (uint32_t)devExts.size();
    dci.ppEnabledExtensionNames = devExts.data();
    r = vkCreateDevice(s_gpu, &dci, nullptr, &s_dev);
    if (r != VK_SUCCESS)
    {
        LOG_ERROR("Vulkan: vkCreateDevice failed ({})", (int)r);
        return false;
    }
#define VK_LOAD_DEVICE(name) name = (PFN_##name)vkGetDeviceProcAddr(s_dev, #name);
    VK_DEVICE_FUNCS(VK_LOAD_DEVICE)
#undef VK_LOAD_DEVICE
    vkGetDeviceQueue(s_dev, s_queueFamily, 0, &s_queue);
    vkGetDeviceQueue(s_dev, s_presentFamily, 0, &s_presentQueue);   // (the same queue when the families match)
#ifdef _WIN32
    if (s_hub)
    {
        s_getHandleProps = (PFN_vkGetMemoryWin32HandlePropertiesKHR)vkGetDeviceProcAddr(s_dev, "vkGetMemoryWin32HandlePropertiesKHR");
        if (!s_getHandleProps) s_hub = false;
    }
#endif

    // for the log and crash reports (crash_report.cpp): the GPU, Vulkan and driver versions
    VkPhysicalDeviceDriverProperties driver{ VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_DRIVER_PROPERTIES };
    VkPhysicalDeviceProperties2 p2{ VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2, &driver };
    vkGetPhysicalDeviceProperties2(s_gpu, &p2);
    g_gpuDescription = std::format("{} (Vulkan {}.{}.{}, {} {})", std::string_view(s_props.deviceName), VK_API_VERSION_MAJOR(s_props.apiVersion),
                                   VK_API_VERSION_MINOR(s_props.apiVersion), VK_API_VERSION_PATCH(s_props.apiVersion),
                                   std::string_view(driver.driverName), std::string_view(driver.driverInfo));
    LOG_INFO("Vulkan device: {}; depth clamp {}, clip distances {}, dual-source blending {}, logic ops {}, BC textures {}",
             g_gpuDescription, (bool)want.depthClamp, (bool)want.shaderClipDistance, (bool)want.dualSrcBlend, (bool)want.logicOp,
             (bool)want.textureCompressionBC);

    // the frames in flight
    for (Frame& f : s_frames)
    {
        VkCommandPoolCreateInfo pi{ VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO };
        pi.flags = VK_COMMAND_POOL_CREATE_TRANSIENT_BIT;
        pi.queueFamilyIndex = s_queueFamily;
        vkCreateCommandPool(s_dev, &pi, nullptr, &f.pool);
        VkCommandBufferAllocateInfo ai{ VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO };
        ai.commandPool = f.pool;
        ai.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY;
        ai.commandBufferCount = 2;
        VkCommandBuffer cbs[2];
        vkAllocateCommandBuffers(s_dev, &ai, cbs);
        f.upload = cbs[0];
        f.draw = cbs[1];
        VkFenceCreateInfo fi{ VK_STRUCTURE_TYPE_FENCE_CREATE_INFO };
        vkCreateFence(s_dev, &fi, nullptr, &f.fence);
        VkSemaphoreCreateInfo si{ VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO };
        vkCreateSemaphore(s_dev, &si, nullptr, &f.acquired);
        const VkMemoryPropertyFlags host = VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT;
        if (!CreateBuffer(kStreamSize,
                          VK_BUFFER_USAGE_VERTEX_BUFFER_BIT | VK_BUFFER_USAGE_INDEX_BUFFER_BIT | VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT |
                              VK_BUFFER_USAGE_UNIFORM_TEXEL_BUFFER_BIT,
                          host, f.stream.buf, 0, true) ||
            !CreateBuffer(kStagingSize, VK_BUFFER_USAGE_TRANSFER_SRC_BIT, host, f.staging.buf, 0, true))
        {
            LOG_ERROR("Vulkan: cannot make the frame buffers");
            return false;
        }
        f.stream.size = kStreamSize;
        f.staging.size = kStagingSize;
        // the XF slots' views (see Frame::xfViews)
        s_xfSlotBytes = (kXfPackedWords * 4 + 255) & ~VkDeviceSize(255);
        VkDeviceSize align = std::max<VkDeviceSize>(16, s_props.limits.minTexelBufferOffsetAlignment);
        s_xfSlotBytes = (s_xfSlotBytes + align - 1) / align * align;
        f.xfViews.resize(kXfSlots);
        for (uint32_t i = 0; i < kXfSlots; i++)
        {
            VkBufferViewCreateInfo bv{ VK_STRUCTURE_TYPE_BUFFER_VIEW_CREATE_INFO };
            bv.buffer = f.stream.buf.buffer;
            bv.format = VK_FORMAT_R32_SFLOAT;
            bv.offset = i * s_xfSlotBytes;
            bv.range = kXfPackedWords * 4;
            if (vkCreateBufferView(s_dev, &bv, nullptr, &f.xfViews[i]) != VK_SUCCESS)
            {
                f.xfViews.resize(i);   // (fewer slots; the rest falls back to a view per change)
                break;
            }
        }
    }
    BeginCommandBuffers(Cur());
    return true;
}
}   // namespace

bool Video_Init()
{
    Platform_LogHost();
    if (!Window_Create(g_videoConfig.windowWidth, g_videoConfig.windowHeight, g_videoConfig.fullscreen)) return false;
    if (!CreateDevice()) return false;
    StartOverlay();   // (in-game notices: ui/overlay.h)
#ifdef _WIN32
    // inside the hub's window: its shared textures, no swap chain (PresentToHub); a GPU that
    // can't take them plays in a window of its own
    if (s_hub) return true;
    if (Embed_Active()) Embed_Leave();
#endif
    CreateSwapchain();   // (minimized: made at the first frame shown)
    return true;
}

bool Gfx_Init()
{
    // one descriptor set, pushed per draw (bindings at the top of the file)
    // (each texture and sampler register a binding of its own, as vkd3d-shader maps them: a
    // Vulkan array would be one binding)
    VkDescriptorSetLayoutBinding b[19]{};
    b[0] = { 0, VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, 1, VK_SHADER_STAGE_VERTEX_BIT, nullptr };
    b[1] = { 1, VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, 1, VK_SHADER_STAGE_FRAGMENT_BIT, nullptr };
    // (the XF memory: vertex t0, and pixel t8 for per-pixel lighting)
    b[2] = { 2, VK_DESCRIPTOR_TYPE_UNIFORM_TEXEL_BUFFER, 1, VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT, nullptr };
    for (uint32_t i = 0; i < 8; i++)
    {
        b[3 + i] = { 3 + i, VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE, 1, VK_SHADER_STAGE_FRAGMENT_BIT, nullptr };
        b[11 + i] = { 11 + i, VK_DESCRIPTOR_TYPE_SAMPLER, 1, VK_SHADER_STAGE_FRAGMENT_BIT, nullptr };
    }
    VkDescriptorSetLayoutCreateInfo li{ VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO };
    li.flags = VK_DESCRIPTOR_SET_LAYOUT_CREATE_PUSH_DESCRIPTOR_BIT_KHR;
    li.bindingCount = 19;
    li.pBindings = b;
    if (vkCreateDescriptorSetLayout(s_dev, &li, nullptr, &s_setLayout) != VK_SUCCESS) return false;
    VkPipelineLayoutCreateInfo pl{ VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO };
    pl.setLayoutCount = 1;
    pl.pSetLayouts = &s_setLayout;
    if (vkCreatePipelineLayout(s_dev, &pl, nullptr, &s_pipeLayout) != VK_SUCCESS) return false;
    // the layout with combined samplers (bindings 0, 1 and 3 to 10)
    VkDescriptorSetLayoutBinding combined[10] = { b[0], b[1] };
    for (uint32_t i = 0; i < 8; i++)
        combined[2 + i] = { 3 + i, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1, VK_SHADER_STAGE_FRAGMENT_BIT, nullptr };
    li.bindingCount = 10;
    li.pBindings = combined;
    if (vkCreateDescriptorSetLayout(s_dev, &li, nullptr, &s_combinedSetLayout) != VK_SUCCESS) return false;
    pl.pSetLayouts = &s_combinedSetLayout;
    if (vkCreatePipelineLayout(s_dev, &pl, nullptr, &s_combinedPipeLayout) != VK_SUCCESS) return false;
    CreatePipelineCache();
    // a white 1x1 texture for unused slots
    uint32_t white = 0xFFFFFFFF;
    const void* lv[1] = { &white };
    s_dummy = V(gfx_vk::Gfx_CreateTexture(1, 1, 1, GfxFormat::RGBA8, 0, lv));
    if (!s_dummy) return false;
    // XF memory: zeros until the game sets it (a view so the binding is never empty)
    memset(s_xf, 0, sizeof(s_xf));
    s_xfDirty = true;
    return true;
}

// Whether this computer can draw with Vulkan (gfx.h's GfxBackend::probe), without a window:
// the loader, an instance, and a GPU with what CreateDevice asks for (Vulkan 1.3, swap chains,
// push descriptors, a queue that draws). Whether that queue can present to the game's window
// is only known with the window; every desktop and Android driver's drawing queue can.
// Its own function pointers: a running device's stay as they are.
bool Probe(std::string& why)
{
    // (without native shaders they go through vkd3d-shader: Windows loads it, gx/vkd3d_util.h)
    if (!NativeShadersWanted() && !Vkd3d_Load(why)) return false;
#if defined(_WIN32)
    // (the window's loader, vulkan-1.dll: on Windows it needs no window to be loaded)
    auto gipa = (PFN_vkGetInstanceProcAddr)Window_VulkanGetInstanceProcAddr();
#elif defined(__ANDROID__)
    static void* lib = dlopen("libvulkan.so", RTLD_NOW | RTLD_LOCAL);
    auto gipa = lib ? (PFN_vkGetInstanceProcAddr)dlsym(lib, "vkGetInstanceProcAddr") : nullptr;
#else
    static void* lib = dlopen("libvulkan.so.1", RTLD_NOW | RTLD_LOCAL);
    auto gipa = lib ? (PFN_vkGetInstanceProcAddr)dlsym(lib, "vkGetInstanceProcAddr") : nullptr;
#endif
    if (!gipa)
    {
        why = "no Vulkan driver (the Vulkan loader)";
        return false;
    }
    auto enumVersion = (PFN_vkEnumerateInstanceVersion)gipa(VK_NULL_HANDLE, "vkEnumerateInstanceVersion");
    auto createInstance = (PFN_vkCreateInstance)gipa(VK_NULL_HANDLE, "vkCreateInstance");
    uint32_t version = VK_API_VERSION_1_0;
    if (enumVersion) enumVersion(&version);
    if (!createInstance || version < VK_API_VERSION_1_3)
    {
        why = std::format("Vulkan {}.{}, 1.3 is needed", VK_API_VERSION_MAJOR(version), VK_API_VERSION_MINOR(version));
        return false;
    }
    VkApplicationInfo app{ VK_STRUCTURE_TYPE_APPLICATION_INFO };
    app.pApplicationName = "RecompArch";
    app.apiVersion = VK_API_VERSION_1_3;
    VkInstanceCreateInfo ici{ VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO };
    ici.pApplicationInfo = &app;
    std::vector<const char*> extensions;
    AskForPortabilityDrivers(ici, extensions, gipa);
    VkInstance inst = VK_NULL_HANDLE;
    if (createInstance(&ici, nullptr, &inst) != VK_SUCCESS)
    {
        why = "vkCreateInstance failed";
        return false;
    }
    auto destroy = (PFN_vkDestroyInstance)gipa(inst, "vkDestroyInstance");
    auto enumGpus = (PFN_vkEnumeratePhysicalDevices)gipa(inst, "vkEnumeratePhysicalDevices");
    auto props = (PFN_vkGetPhysicalDeviceProperties)gipa(inst, "vkGetPhysicalDeviceProperties");
    auto enumExts = (PFN_vkEnumerateDeviceExtensionProperties)gipa(inst, "vkEnumerateDeviceExtensionProperties");
    auto queues = (PFN_vkGetPhysicalDeviceQueueFamilyProperties)gipa(inst, "vkGetPhysicalDeviceQueueFamilyProperties");
    uint32_t n = 0;
    if (enumGpus) enumGpus(inst, &n, nullptr);
    std::vector<VkPhysicalDevice> gpus(n);
    if (n) enumGpus(inst, &n, gpus.data());
    std::string found, unsuitable;
    for (VkPhysicalDevice g : gpus)
    {
        VkPhysicalDeviceProperties p;
        props(g, &p);
        uint32_t en = 0;
        enumExts(g, nullptr, &en, nullptr);
        std::vector<VkExtensionProperties> exts(en);
        enumExts(g, nullptr, &en, exts.data());
        uint32_t qn = 0;
        queues(g, &qn, nullptr);
        std::vector<VkQueueFamilyProperties> qs(qn);
        queues(g, &qn, qs.data());
        bool draws = std::any_of(qs.begin(), qs.end(), [](const VkQueueFamilyProperties& q) { return (q.queueFlags & VK_QUEUE_GRAPHICS_BIT) != 0; });
        if (p.apiVersion >= VK_API_VERSION_1_3 && draws && HasExtension(exts, VK_KHR_SWAPCHAIN_EXTENSION_NAME) &&
            HasExtension(exts, VK_KHR_PUSH_DESCRIPTOR_EXTENSION_NAME))
        {
            // (a discrete GPU named first, as CreateDevice picks it)
            if (found.empty() || p.deviceType == VK_PHYSICAL_DEVICE_TYPE_DISCRETE_GPU) found = p.deviceName;
        }
        else if (unsuitable.empty())
            unsuitable = std::string(p.deviceName) + " lacks Vulkan 1.3, swap chains or push descriptors";
    }
    if (destroy) destroy(inst, nullptr);
    if (!found.empty())
    {
        why = found;
        return true;
    }
    why = unsuitable.empty() ? "no Vulkan GPU" : unsuitable;
    return false;
}

}   // namespace gfx_vk

GFX_BACKEND_TABLE(gfx_vk, "vulkan", "Vulkan", gfx_vk::Probe);
