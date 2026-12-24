// SPDX-License-Identifier: GPL-3.0-or-later
// The compositor on Linux (compositor.h): RaHost.present() of family.h with Vulkan, into the
// game's own window (Linux has no drawing inside the hub's window yet: GameCube/Wii games play in
// a window of their own there too). Batch 11 of the Xbox cores plan (Dec 2026).
//
// The same rules as the Windows compositor (compositor.cpp), learned there:
//  - present() never waits for the display and never touches the graphics device: it records the
//    newest frame (a frame not drawn yet is simply replaced) and wakes the drawing thread;
//  - the drawing thread takes the newest frame, scales it to fit the window keeping its shape
//    (black bars), and presents;
//  - every frame that came with a release fence is released, also one that could not be drawn
//    (no window image, a minimized window): a family's ring of images must never fill up (batch
//    7: a frame given up without its release stopped the pictures for good). Fence values only
//    grow, so releasing the newest frame frees the older ones as well.
//
// What it shows:
//   RA_FRAME_CPU_BGRA8          pixels in memory (copied during present()); the original Xbox's
//                               software rasteriser, and the Xbox 360 when its graphics card can't
//                               share images (ReXGlue's frames through memory, patch 0030: e.g.
//                               Mesa's software lavapipe)
//   RA_FRAME_VULKAN_EXPORTED    with RA_HANDLE_OPAQUE_FD: images and two timeline semaphores a
//                               Vulkan device of the same graphics card exported as file
//                               descriptors (the Xbox 360 on Vulkan, ReXGlue patch 0002): imported
//                               here once per generation; the GPU waits for the family's fence,
//                               copies (scales) the image into the window's image, then signals
//                               the release fence
// The picture is drawn with transfer commands (clear + blit): no shaders, no pipelines. Over it go the
// overlay's notices and frame rate (ui/overlay.h), drawn by ImGui's Vulkan renderer as over a
// GameCube/Wii game (gx/gfx_vulkan.cpp); that needs Vulkan 1.3, and without it notices are only logged.
// A screenshot (family/frame_shot.h) is the family's frame copied into a buffer in the same drawing.
//
// Android (batch 12) uses this same compositor, with three differences (marked __ANDROID__):
//  - the window is the app's game surface (platform/android/window.cpp): it goes away while the
//    app is in the background (frames are still released, nothing is shown) and comes back as a
//    new surface (a new Vulkan surface and swap chain), as the GameCube/Wii renderer handles it
//    (gx/gfx_vulkan.cpp); the swap chain keeps the identity transform and treats Android's
//    "suboptimal" on every present as normal (the system's compositor turns the picture);
//  - RA_FRAME_VULKAN_EXPORTED with RA_HANDLE_AHARDWAREBUFFER: the images the family draws into are
//    made HERE (Compositor_FrameTargets, family.h revision 4): AHardwareBuffers, Android's own
//    kind of shared image, which every Vulkan phone driver imports (opaque memory file
//    descriptors are optional there), and two timeline semaphores this device exports as file
//    descriptors. This side keeps them, so nothing is imported per frame; a frame is waited for,
//    copied and released exactly as an exported one. Offered only when this device can export
//    timeline semaphores (checked at the start); otherwise the family sends its pixels through
//    memory (RA_FRAME_CPU_BGRA8);
//  - the images of an older size are freed by the drawing thread once its last drawing that
//    could use them is done (the family asks for new ones on its own thread).
#ifndef _WIN32
#include "family/compositor.h"
#include "family/family_host.h"
#include "family/frame_shot.h"
#include "config.h"
#include "log.h"

#include <cstddef>
#include <cstdint>

#include "input/hotkeys.h"
#include "platform/window.h"
#include "ui/overlay.h"

#ifdef __ANDROID__
#define VK_USE_PLATFORM_ANDROID_KHR
#include <android/hardware_buffer.h>
#endif
#define VK_NO_PROTOTYPES
#include <vulkan/vulkan.h>
#ifdef RECOMP_HAS_OVERLAY
#include <imgui.h>
#include <imgui_impl_vulkan.h>
#endif

#include <unistd.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstring>
#include <filesystem>
#include <map>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

namespace
{
// ---- the Vulkan functions it uses (loaded through the window's loader: SDL's)
#define RA_VK_GLOBAL(X) X(vkCreateInstance) X(vkEnumerateInstanceVersion)
#define RA_VK_INSTANCE(X)                                                                                              \
    X(vkDestroyInstance) X(vkEnumeratePhysicalDevices) X(vkGetPhysicalDeviceProperties)                               \
    X(vkGetPhysicalDeviceProperties2) X(vkGetPhysicalDeviceFeatures2) X(vkGetPhysicalDeviceQueueFamilyProperties)    \
    X(vkGetPhysicalDeviceSurfaceSupportKHR) X(vkGetPhysicalDeviceSurfaceCapabilitiesKHR)                             \
    X(vkGetPhysicalDeviceSurfaceFormatsKHR) X(vkGetPhysicalDeviceSurfacePresentModesKHR)                             \
    X(vkGetPhysicalDeviceMemoryProperties) X(vkGetPhysicalDeviceFormatProperties)                                    \
    X(vkEnumerateDeviceExtensionProperties) X(vkCreateDevice) X(vkGetDeviceProcAddr) X(vkDestroySurfaceKHR)
#define RA_VK_DEVICE(X)                                                                                                \
    X(vkGetDeviceQueue) X(vkCreateSwapchainKHR) X(vkDestroySwapchainKHR) X(vkGetSwapchainImagesKHR)                   \
    X(vkAcquireNextImageKHR) X(vkQueuePresentKHR) X(vkCreateCommandPool) X(vkAllocateCommandBuffers)                  \
    X(vkBeginCommandBuffer) X(vkEndCommandBuffer) X(vkCmdPipelineBarrier) X(vkCmdBlitImage) X(vkCmdClearColorImage)  \
    X(vkCmdCopyBufferToImage) X(vkCmdCopyImageToBuffer) X(vkQueueSubmit) X(vkCreateFence) X(vkWaitForFences)         \
    X(vkResetFences)                                                                                                  \
    X(vkCreateSemaphore) X(vkDestroySemaphore) X(vkCreateImage) X(vkDestroyImage) X(vkGetImageMemoryRequirements)    \
    X(vkAllocateMemory) X(vkFreeMemory) X(vkBindImageMemory) X(vkCreateBuffer) X(vkDestroyBuffer)                    \
    X(vkGetBufferMemoryRequirements) X(vkBindBufferMemory) X(vkMapMemory) X(vkDeviceWaitIdle)
#ifdef __ANDROID__
// (the images made here for the family: AHardwareBuffers, and timeline semaphores exported)
#define RA_VK_DEVICE_OPTIONAL(X)                                                                                       \
    X(vkImportSemaphoreFdKHR) X(vkGetSemaphoreFdKHR) X(vkGetAndroidHardwareBufferPropertiesANDROID)
#define RA_VK_INSTANCE_OPTIONAL(X) X(vkGetPhysicalDeviceExternalSemaphoreProperties) X(vkGetPhysicalDeviceImageFormatProperties2)
#else
// (the overlay: dynamic rendering, Vulkan 1.3)
#define RA_VK_DEVICE_OPTIONAL(X)                                                                                       \
    X(vkImportSemaphoreFdKHR) X(vkCreateImageView) X(vkDestroyImageView) X(vkCmdBeginRendering) X(vkCmdEndRendering)
#define RA_VK_INSTANCE_OPTIONAL(X)
#endif
#define RA_VK_DECLARE(name) PFN_##name name = nullptr;
RA_VK_GLOBAL(RA_VK_DECLARE)
RA_VK_INSTANCE(RA_VK_DECLARE)
RA_VK_INSTANCE_OPTIONAL(RA_VK_DECLARE)
RA_VK_DEVICE(RA_VK_DECLARE)
RA_VK_DEVICE_OPTIONAL(RA_VK_DECLARE)
PFN_vkGetInstanceProcAddr s_gipa = nullptr;

// ---- the newest frame handed over and not drawn yet (s_frameLock)
struct Newest
{
    uint64_t seq = 0;              // +1 for every frame handed over
    uint32_t w = 0, h = 0;
    float aspect = 0;
    bool gpu = false;              // an exported Vulkan frame (else pixels)
    std::vector<uint8_t> pixels;   // CPU frames: rows packed, 4 bytes a pixel (B, G, R, x)
    // exported frames: the frame's handles (the family's numbers), its values and facts
    intptr_t image = -1, fence = -1, release = -1;
    uint64_t value = 0, generation = 0, memorySize = 0;
    uint32_t format = 0;
    uint32_t handleType = 0;   // RaHandleType (RA_HANDLE_AHARDWAREBUFFER: `image` is the buffer)
};
std::mutex s_frameLock;
std::condition_variable s_wake;
Newest s_newest;

// This side's own copies (dup) of the family's file descriptors of the current generation, made in
// present(): the family closes its own when it makes new images, maybe before the drawing thread
// got to them (s_frameLock)
struct Dups
{
    uint64_t generation = ~0ull;
    std::map<intptr_t, int> images;   // family's descriptor -> ours
    int fence = -1, release = -1;
    intptr_t fenceOf = -1, releaseOf = -1;
    void Close()
    {
        for (auto& [k, fd] : images) close(fd);
        images.clear();
        if (fence >= 0) close(fence);
        if (release >= 0) close(release);
        fence = release = -1;
        fenceOf = releaseOf = -1;
    }
};
Dups s_dups;

std::atomic<bool> s_started{ false };
std::atomic<uint64_t> s_shown{ 0 };

// ---- the device (the drawing thread only, after Compositor_Start)
VkInstance s_instance = VK_NULL_HANDLE;
VkPhysicalDevice s_gpu = VK_NULL_HANDLE;
VkDevice s_dev = VK_NULL_HANDLE;
VkQueue s_queue = VK_NULL_HANDLE;
uint32_t s_queueFamily = 0;
VkSurfaceKHR s_surface = VK_NULL_HANDLE;
VkPhysicalDeviceMemoryProperties s_memory = {};
uint8_t s_deviceUuid[VK_UUID_SIZE] = {};
bool s_canImport = false;   // external memory + semaphore file descriptors and timeline semaphores
VkCommandPool s_pool = VK_NULL_HANDLE;
VkCommandBuffer s_cmd = VK_NULL_HANDLE;
VkFence s_done = VK_NULL_HANDLE;
VkSemaphore s_acquired = VK_NULL_HANDLE;

// the window's swap chain
VkSwapchainKHR s_swap = VK_NULL_HANDLE;
VkFormat s_swapFormat = VK_FORMAT_UNDEFINED;
VkExtent2D s_swapExtent = {};
std::vector<VkImage> s_swapImages;
std::vector<VkSemaphore> s_drawn;   // one per window image: signaled by the drawing, waited by the present
bool s_swapBroken = false;          // can't be made (logged once)
#ifdef RECOMP_HAS_OVERLAY
// the overlay drawn over the picture
bool s_canOverlay = false;              // this device has dynamic rendering (CreateDevice)
std::vector<VkImageView> s_swapViews;   // one per window image; none when they can't be drawn into
VkFormat s_overlayFormat = VK_FORMAT_UNDEFINED;   // what ImGui's pipeline draws into
#endif

// CPU frames: a buffer the pixels are copied into, and an image they are copied to on the GPU
VkBuffer s_upload = VK_NULL_HANDLE;
VkDeviceMemory s_uploadMemory = VK_NULL_HANDLE;
void* s_uploadMapped = nullptr;
VkImage s_uploadImage = VK_NULL_HANDLE;
VkDeviceMemory s_uploadImageMemory = VK_NULL_HANDLE;
uint32_t s_uploadW = 0, s_uploadH = 0;

// exported frames: the images and both timeline semaphores of one generation, imported once
struct Imported
{
    uint64_t generation = ~0ull;
    std::map<intptr_t, std::pair<VkImage, VkDeviceMemory>> images;   // by the family's descriptor
    VkSemaphore fence = VK_NULL_HANDLE, release = VK_NULL_HANDLE;
    intptr_t fenceOf = -1, releaseOf = -1;
    bool broken = false;   // could not be imported (logged): nothing can be waited or released
};
Imported s_imported;

#ifdef __ANDROID__
// Android: the images made here for the family (Compositor_FrameTargets) and both timeline
// semaphores, one set per size. The current set is read by the drawing thread under s_frameLock;
// a replaced one waits in s_retired until the drawing thread has finished every drawing that
// could have used it (DrawThread frees it), then it is freed.
struct Provided
{
    uint64_t generation = 0;   // 0: none
    uint32_t count = 0;
    VkFormat format = VK_FORMAT_UNDEFINED;
    AHardwareBuffer* buffers[RA_FRAME_TARGETS_MAX] = {};
    VkImage images[RA_FRAME_TARGETS_MAX] = {};
    VkDeviceMemory memories[RA_FRAME_TARGETS_MAX] = {};
    VkSemaphore fence = VK_NULL_HANDLE, release = VK_NULL_HANDLE;
    int fenceFd = -1, releaseFd = -1;   // (handed to the family, which imports a dup())
};
Provided s_provided;               // (s_frameLock)
std::vector<Provided> s_retired;   // (s_frameLock)
std::mutex s_provideLock;          // one frame_targets call at a time
uint64_t s_providedSets = 0;       // (s_provideLock)
bool s_canProvide = false;         // AHardwareBuffers + exportable timeline semaphores (CreateDevice)

// The surface the Vulkan surface was made for (window.h Window_SurfaceGeneration), and the
// surface's transform and size the swap chain was made for (SameSurface)
int s_surfaceGeneration = -1;
VkSurfaceTransformFlagBitsKHR s_swapSurfaceTransform{};
VkExtent2D s_swapSurfaceExtent{};
#endif

uint32_t MemoryType(uint32_t bits, VkMemoryPropertyFlags want, VkMemoryPropertyFlags prefer = 0)
{
    for (int pass = 0; pass < 2; pass++)
        for (uint32_t i = 0; i < s_memory.memoryTypeCount; i++)
        {
            const VkMemoryPropertyFlags f = s_memory.memoryTypes[i].propertyFlags;
            if ((bits & (1u << i)) && (f & want) == want && (pass == 1 || (f & prefer) == prefer)) return i;
        }
    return UINT32_MAX;
}

bool HasExtension(const std::vector<VkExtensionProperties>& list, const char* name)
{
    for (const VkExtensionProperties& e : list)
        if (std::strcmp(e.extensionName, name) == 0) return true;
    return false;
}

// ---- start: instance, graphics card, device (on the thread that starts the compositor)
bool CreateDevice()
{
    s_gipa = (PFN_vkGetInstanceProcAddr)Window_VulkanGetInstanceProcAddr();
    if (!s_gipa)
    {
        LOG_ERROR("compositor: no Vulkan on this computer (the window's loader has none)");
        return false;
    }
#define RA_VK_LOAD_GLOBAL(name) name = (PFN_##name)s_gipa(VK_NULL_HANDLE, #name);
    RA_VK_GLOBAL(RA_VK_LOAD_GLOBAL)
    uint32_t apiVersion = VK_API_VERSION_1_0;
    if (vkEnumerateInstanceVersion) vkEnumerateInstanceVersion(&apiVersion);
    // 1.2: timeline semaphores and external memory/semaphores in the core (the exported frames)
    // 1.3 where the loader has it: the overlay's dynamic rendering
    uint32_t useVersion = apiVersion >= VK_API_VERSION_1_2 ? VK_API_VERSION_1_2 : VK_API_VERSION_1_0;
#ifdef RECOMP_HAS_OVERLAY
    if (apiVersion >= VK_API_VERSION_1_3) useVersion = VK_API_VERSION_1_3;
#endif
    std::vector<const char*> exts = Window_VulkanInstanceExtensions();
    VkApplicationInfo app = { VK_STRUCTURE_TYPE_APPLICATION_INFO };
    app.pApplicationName = "RecompArch compositor";
    app.apiVersion = useVersion;
    VkInstanceCreateInfo ici = { VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO };
    ici.pApplicationInfo = &app;
    ici.enabledExtensionCount = (uint32_t)exts.size();
    ici.ppEnabledExtensionNames = exts.data();
    if (!vkCreateInstance || vkCreateInstance(&ici, nullptr, &s_instance) != VK_SUCCESS)
    {
        LOG_ERROR("compositor: no Vulkan instance");
        return false;
    }
#define RA_VK_LOAD_INSTANCE(name) name = (PFN_##name)s_gipa(s_instance, #name);
    RA_VK_INSTANCE(RA_VK_LOAD_INSTANCE)
    RA_VK_INSTANCE_OPTIONAL(RA_VK_LOAD_INSTANCE)
#ifdef __ANDROID__
    s_surfaceGeneration = Window_SurfaceGeneration();   // (the surface made below is this one's)
#endif
    uint64_t surface = 0;
    if (!Window_VulkanCreateSurface(s_instance, &surface))
    {
        LOG_ERROR("compositor: no Vulkan surface for the window");
        return false;
    }
    s_surface = (VkSurfaceKHR)surface;

    // the graphics card: one with a queue that draws and presents to the window; a discrete one
    // first (ReXGlue's automatic choice takes the same order)
    uint32_t n = 0;
    vkEnumeratePhysicalDevices(s_instance, &n, nullptr);
    std::vector<VkPhysicalDevice> gpus(n);
    vkEnumeratePhysicalDevices(s_instance, &n, gpus.data());
    std::stable_sort(gpus.begin(), gpus.end(), [](VkPhysicalDevice a, VkPhysicalDevice b) {
        VkPhysicalDeviceProperties pa, pb;
        vkGetPhysicalDeviceProperties(a, &pa);
        vkGetPhysicalDeviceProperties(b, &pb);
        return (pa.deviceType == VK_PHYSICAL_DEVICE_TYPE_DISCRETE_GPU) > (pb.deviceType == VK_PHYSICAL_DEVICE_TYPE_DISCRETE_GPU);
    });
    for (VkPhysicalDevice g : gpus)
    {
        uint32_t qn = 0;
        vkGetPhysicalDeviceQueueFamilyProperties(g, &qn, nullptr);
        std::vector<VkQueueFamilyProperties> qs(qn);
        vkGetPhysicalDeviceQueueFamilyProperties(g, &qn, qs.data());
        for (uint32_t q = 0; q < qn && !s_gpu; q++)
        {
            VkBool32 present = VK_FALSE;
            vkGetPhysicalDeviceSurfaceSupportKHR(g, q, s_surface, &present);
            if ((qs[q].queueFlags & VK_QUEUE_GRAPHICS_BIT) && present) s_gpu = g, s_queueFamily = q;
        }
        if (s_gpu) break;
    }
    if (!s_gpu)
    {
        LOG_ERROR("compositor: no graphics card can draw into the window");
        return false;
    }
    VkPhysicalDeviceProperties props;
    vkGetPhysicalDeviceProperties(s_gpu, &props);
    vkGetPhysicalDeviceMemoryProperties(s_gpu, &s_memory);

    uint32_t en = 0;
    vkEnumerateDeviceExtensionProperties(s_gpu, nullptr, &en, nullptr);
    std::vector<VkExtensionProperties> available(en);
    vkEnumerateDeviceExtensionProperties(s_gpu, nullptr, &en, available.data());
    std::vector<const char*> dexts = { VK_KHR_SWAPCHAIN_EXTENSION_NAME };
    VkPhysicalDeviceVulkan12Features f12 = { VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_2_FEATURES };
    bool timeline = false;
    if (useVersion >= VK_API_VERSION_1_2 && props.apiVersion >= VK_API_VERSION_1_2 && vkGetPhysicalDeviceFeatures2)
    {
        VkPhysicalDeviceFeatures2 f2 = { VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2 };
        f2.pNext = &f12;
        vkGetPhysicalDeviceFeatures2(s_gpu, &f2);
        timeline = f12.timelineSemaphore == VK_TRUE;
    }
    const bool fdMemory = HasExtension(available, VK_KHR_EXTERNAL_MEMORY_FD_EXTENSION_NAME);
    const bool fdSemaphore = HasExtension(available, VK_KHR_EXTERNAL_SEMAPHORE_FD_EXTENSION_NAME);
    s_canImport = timeline && fdMemory && fdSemaphore;
    if (s_canImport)
    {
        dexts.push_back(VK_KHR_EXTERNAL_MEMORY_FD_EXTENSION_NAME);
        dexts.push_back(VK_KHR_EXTERNAL_SEMAPHORE_FD_EXTENSION_NAME);
    }
#ifdef __ANDROID__
    // Images made here for the family (Compositor_FrameTargets): AHardwareBuffers (the extension
    // needs VK_EXT_queue_family_foreign; its other needs are in a 1.1 device's core) and timeline
    // semaphores this device can export AND import as file descriptors (the family's device
    // imports them, so the same driver must take them back)
    s_canProvide = false;
    if (timeline && fdSemaphore && HasExtension(available, VK_ANDROID_EXTERNAL_MEMORY_ANDROID_HARDWARE_BUFFER_EXTENSION_NAME) &&
        HasExtension(available, VK_EXT_QUEUE_FAMILY_FOREIGN_EXTENSION_NAME) && vkGetPhysicalDeviceExternalSemaphoreProperties &&
        vkGetPhysicalDeviceImageFormatProperties2)
    {
        VkSemaphoreTypeCreateInfo type = { VK_STRUCTURE_TYPE_SEMAPHORE_TYPE_CREATE_INFO };
        type.semaphoreType = VK_SEMAPHORE_TYPE_TIMELINE;
        VkPhysicalDeviceExternalSemaphoreInfo si = { VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_EXTERNAL_SEMAPHORE_INFO };
        si.pNext = &type;
        si.handleType = VK_EXTERNAL_SEMAPHORE_HANDLE_TYPE_OPAQUE_FD_BIT;
        VkExternalSemaphoreProperties sp = { VK_STRUCTURE_TYPE_EXTERNAL_SEMAPHORE_PROPERTIES };
        vkGetPhysicalDeviceExternalSemaphoreProperties(s_gpu, &si, &sp);
        const VkExternalSemaphoreFeatureFlags both =
            VK_EXTERNAL_SEMAPHORE_FEATURE_EXPORTABLE_BIT | VK_EXTERNAL_SEMAPHORE_FEATURE_IMPORTABLE_BIT;
        // the Xbox 360's guest output format as an AHardwareBuffer image this device can import
        VkPhysicalDeviceExternalImageFormatInfo ei = { VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_EXTERNAL_IMAGE_FORMAT_INFO };
        ei.handleType = VK_EXTERNAL_MEMORY_HANDLE_TYPE_ANDROID_HARDWARE_BUFFER_BIT_ANDROID;
        VkPhysicalDeviceImageFormatInfo2 fi = { VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_IMAGE_FORMAT_INFO_2 };
        fi.pNext = &ei;
        fi.format = VK_FORMAT_A2B10G10R10_UNORM_PACK32;
        fi.type = VK_IMAGE_TYPE_2D;
        fi.tiling = VK_IMAGE_TILING_OPTIMAL;
        fi.usage = VK_IMAGE_USAGE_TRANSFER_SRC_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT | VK_IMAGE_USAGE_SAMPLED_BIT;
        VkExternalImageFormatProperties ep = { VK_STRUCTURE_TYPE_EXTERNAL_IMAGE_FORMAT_PROPERTIES };
        VkImageFormatProperties2 fp = { VK_STRUCTURE_TYPE_IMAGE_FORMAT_PROPERTIES_2 };
        fp.pNext = &ep;
        const bool image = vkGetPhysicalDeviceImageFormatProperties2(s_gpu, &fi, &fp) == VK_SUCCESS &&
                           (ep.externalMemoryProperties.externalMemoryFeatures & VK_EXTERNAL_MEMORY_FEATURE_IMPORTABLE_BIT);
        AHardwareBuffer_Desc probe = {};
        probe.width = 1280, probe.height = 720, probe.layers = 1;
        probe.format = AHARDWAREBUFFER_FORMAT_R10G10B10A2_UNORM;
        probe.usage = AHARDWAREBUFFER_USAGE_GPU_SAMPLED_IMAGE | AHARDWAREBUFFER_USAGE_GPU_COLOR_OUTPUT;
        const bool buffers = AHardwareBuffer_isSupported(&probe) == 1;
        s_canProvide = (sp.externalSemaphoreFeatures & both) == both && image && buffers;
        LOG_INFO("compositor: images for the family here: timeline semaphores as file descriptors {}, "
                 "AHardwareBuffer images {} (Vulkan) / {} (Android)",
                 (sp.externalSemaphoreFeatures & both) == both ? "yes" : "no", image ? "yes" : "no", buffers ? "yes" : "no");
    }
    if (s_canProvide)
    {
        if (!s_canImport) dexts.push_back(VK_KHR_EXTERNAL_SEMAPHORE_FD_EXTENSION_NAME);
        dexts.push_back(VK_EXT_QUEUE_FAMILY_FOREIGN_EXTENSION_NAME);
        dexts.push_back(VK_ANDROID_EXTERNAL_MEMORY_ANDROID_HARDWARE_BUFFER_EXTENSION_NAME);
    }
    const bool timelineUsed = s_canImport || s_canProvide;
#else
    const bool timelineUsed = s_canImport;
#endif
    VkPhysicalDeviceVulkan12Features enable12 = { VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_2_FEATURES };
    enable12.timelineSemaphore = timelineUsed ? VK_TRUE : VK_FALSE;
    const float priority = 1.0f;
    VkDeviceQueueCreateInfo qci = { VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO };
    qci.queueFamilyIndex = s_queueFamily;
    qci.queueCount = 1;
    qci.pQueuePriorities = &priority;
    VkDeviceCreateInfo dci = { VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO };
    dci.pNext = timelineUsed ? &enable12 : nullptr;
#ifdef RECOMP_HAS_OVERLAY
    VkPhysicalDeviceVulkan13Features enable13 = { VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_3_FEATURES };
    if (useVersion >= VK_API_VERSION_1_3 && props.apiVersion >= VK_API_VERSION_1_3 && vkGetPhysicalDeviceFeatures2)
    {
        VkPhysicalDeviceVulkan13Features f13 = { VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_3_FEATURES };
        VkPhysicalDeviceFeatures2 f2 = { VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2 };
        f2.pNext = &f13;
        vkGetPhysicalDeviceFeatures2(s_gpu, &f2);
        s_canOverlay = f13.dynamicRendering == VK_TRUE;
    }
    if (s_canOverlay)
    {
        enable13.dynamicRendering = VK_TRUE;
        enable13.pNext = const_cast<void*>(dci.pNext);
        dci.pNext = &enable13;
    }
#endif
    dci.queueCreateInfoCount = 1;
    dci.pQueueCreateInfos = &qci;
    dci.enabledExtensionCount = (uint32_t)dexts.size();
    dci.ppEnabledExtensionNames = dexts.data();
    if (vkCreateDevice(s_gpu, &dci, nullptr, &s_dev) != VK_SUCCESS)
    {
        LOG_ERROR("compositor: no Vulkan device on {}", std::string_view(props.deviceName));
        return false;
    }
#define RA_VK_LOAD_DEVICE(name) name = (PFN_##name)vkGetDeviceProcAddr(s_dev, #name);
    RA_VK_DEVICE(RA_VK_LOAD_DEVICE)
    RA_VK_DEVICE_OPTIONAL(RA_VK_LOAD_DEVICE)
#define RA_VK_CHECK(name) || !name
    if (false RA_VK_DEVICE(RA_VK_CHECK))
    {
        LOG_ERROR("compositor: the Vulkan device lacks a function it needs");
        return false;
    }
    if (s_canImport && !vkImportSemaphoreFdKHR) s_canImport = false;
#ifdef __ANDROID__
    if (s_canProvide && (!vkGetSemaphoreFdKHR || !vkGetAndroidHardwareBufferPropertiesANDROID)) s_canProvide = false;
#endif
    if (vkGetPhysicalDeviceProperties2)
    {
        VkPhysicalDeviceIDProperties id = { VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_ID_PROPERTIES };
        VkPhysicalDeviceProperties2 p2 = { VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2 };
        p2.pNext = &id;
        vkGetPhysicalDeviceProperties2(s_gpu, &p2);
        std::memcpy(s_deviceUuid, id.deviceUUID, VK_UUID_SIZE);
    }
    vkGetDeviceQueue(s_dev, s_queueFamily, 0, &s_queue);

    VkCommandPoolCreateInfo pci = { VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO };
    pci.flags = VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT;
    pci.queueFamilyIndex = s_queueFamily;
    VkCommandBufferAllocateInfo cai = { VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO };
    cai.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY;
    cai.commandBufferCount = 1;
    VkFenceCreateInfo fci = { VK_STRUCTURE_TYPE_FENCE_CREATE_INFO };
    fci.flags = VK_FENCE_CREATE_SIGNALED_BIT;
    VkSemaphoreCreateInfo sci = { VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO };
    if (vkCreateCommandPool(s_dev, &pci, nullptr, &s_pool) != VK_SUCCESS || (cai.commandPool = s_pool, false) ||
        vkAllocateCommandBuffers(s_dev, &cai, &s_cmd) != VK_SUCCESS || vkCreateFence(s_dev, &fci, nullptr, &s_done) != VK_SUCCESS ||
        vkCreateSemaphore(s_dev, &sci, nullptr, &s_acquired) != VK_SUCCESS)
    {
        LOG_ERROR("compositor: could not make its Vulkan objects");
        return false;
    }
    LOG_INFO("compositor: Vulkan on {} ({}); frames from another Vulkan device {}", std::string_view(props.deviceName),
             props.deviceType == VK_PHYSICAL_DEVICE_TYPE_CPU ? "software" : "hardware",
             s_canImport ? "are imported (file descriptors)" : "can't be imported here (only pictures in memory)");
#ifdef __ANDROID__
    LOG_INFO("compositor: images for the family {}", s_canProvide ? "are made here (AHardwareBuffer)"
                                                                  : "can't be made here (the family's own, or its pictures in memory)");
#endif
    return true;
}

#ifdef RECOMP_HAS_OVERLAY
// (the device idle) The window images' views, for the overlay: let go, and made for the current images
void FreeViews()
{
    for (VkImageView v : s_swapViews) vkDestroyImageView(s_dev, v, nullptr);
    s_swapViews.clear();
}

void MakeViews()
{
    for (VkImage image : s_swapImages)
    {
        VkImageViewCreateInfo vi = { VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO };
        vi.image = image;
        vi.viewType = VK_IMAGE_VIEW_TYPE_2D;
        vi.format = s_swapFormat;
        vi.subresourceRange = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1 };
        VkImageView view = VK_NULL_HANDLE;
        if (vkCreateImageView(s_dev, &vi, nullptr, &view) != VK_SUCCESS) return FreeViews();
        s_swapViews.push_back(view);
    }
}
#endif

void DestroySwapchain()
{
    if (!s_swap) return;
    vkDeviceWaitIdle(s_dev);
#ifdef RECOMP_HAS_OVERLAY
    FreeViews();
#endif
    for (VkSemaphore s : s_drawn) vkDestroySemaphore(s_dev, s, nullptr);
    s_drawn.clear();
    s_swapImages.clear();
    vkDestroySwapchainKHR(s_dev, s_swap, nullptr);
    s_swap = VK_NULL_HANDLE;
}

#ifdef __ANDROID__
// Whether the surface still has the transform and size the swap chain was made for: Android
// calls a swap chain that isn't pre-rotated "suboptimal" on every present (Swapchain chooses
// that), which is a reason to make it again only when the surface itself changed
bool SameSurface()
{
    VkSurfaceCapabilitiesKHR caps;
    if (vkGetPhysicalDeviceSurfaceCapabilitiesKHR(s_gpu, s_surface, &caps) != VK_SUCCESS) return false;
    return caps.currentTransform == s_swapSurfaceTransform && caps.currentExtent.width == s_swapSurfaceExtent.width &&
           caps.currentExtent.height == s_swapSurfaceExtent.height;
}

// The app's game surface as it is now: none while the app is in the background (false: nothing
// is shown, frames are still released), and a new one when it comes back (a new Vulkan surface;
// the swap chain is made again for it)
bool SurfaceCurrent()
{
    const int generation = Window_SurfaceGeneration();
    if (generation < 0) return false;
    if (generation == s_surfaceGeneration && s_surface) return true;
    DestroySwapchain();
    if (s_surface) vkDestroySurfaceKHR(s_instance, s_surface, nullptr);
    s_surface = VK_NULL_HANDLE;
    uint64_t surface = 0;
    if (!Window_VulkanCreateSurface(s_instance, &surface)) return false;
    s_surface = (VkSurfaceKHR)surface;
    s_surfaceGeneration = generation;
    LOG_INFO("compositor: a new surface for the game's screen");
    return true;
}
#endif

// The window's swap chain at its current size (made again when the size changed). False: none
// now (a minimized window has no size)
bool Swapchain()
{
    int cw = 0, ch = 0;
    Window_ClientSize(cw, ch);
    if (cw <= 0 || ch <= 0) return false;
#ifdef __ANDROID__
    // (the window's size and the swap chain's can differ here: the surface reports its size
    // unturned; a changed surface shows at present time (SameSurface) or as a resize)
    if (Window_TakeResized() && s_swap && !SameSurface()) DestroySwapchain();
    if (s_swap) return true;
#endif
    if (s_swap && (uint32_t)cw == s_swapExtent.width && (uint32_t)ch == s_swapExtent.height) return true;
    VkSurfaceCapabilitiesKHR caps = {};
    if (vkGetPhysicalDeviceSurfaceCapabilitiesKHR(s_gpu, s_surface, &caps) != VK_SUCCESS) return false;
    VkExtent2D ext = caps.currentExtent;
    if (ext.width == 0xFFFFFFFFu)
        ext = { std::clamp((uint32_t)cw, caps.minImageExtent.width, caps.maxImageExtent.width),
                std::clamp((uint32_t)ch, caps.minImageExtent.height, caps.maxImageExtent.height) };
    if (!ext.width || !ext.height) return false;
    if (!(caps.supportedUsageFlags & VK_IMAGE_USAGE_TRANSFER_DST_BIT))
    {
        if (!s_swapBroken) LOG_ERROR("compositor: the window's images can't be copied into (no TRANSFER_DST)");
        s_swapBroken = true;
        return false;
    }
    uint32_t fn = 0;
    vkGetPhysicalDeviceSurfaceFormatsKHR(s_gpu, s_surface, &fn, nullptr);
    std::vector<VkSurfaceFormatKHR> formats(fn);
    vkGetPhysicalDeviceSurfaceFormatsKHR(s_gpu, s_surface, &fn, formats.data());
    if (formats.empty()) return false;
    VkSurfaceFormatKHR format = formats[0];
    for (const VkSurfaceFormatKHR& f : formats)
        if ((f.format == VK_FORMAT_B8G8R8A8_UNORM || f.format == VK_FORMAT_R8G8B8A8_UNORM) &&
            f.colorSpace == VK_COLOR_SPACE_SRGB_NONLINEAR_KHR)
        {
            format = f;
            break;
        }
    // the display's VSync (the hub's setting): FIFO; off: the quickest the window takes
    VkPresentModeKHR mode = VK_PRESENT_MODE_FIFO_KHR;
    if (!g_config.vsync)
    {
        uint32_t mn = 0;
        vkGetPhysicalDeviceSurfacePresentModesKHR(s_gpu, s_surface, &mn, nullptr);
        std::vector<VkPresentModeKHR> modes(mn);
        vkGetPhysicalDeviceSurfacePresentModesKHR(s_gpu, s_surface, &mn, modes.data());
        for (VkPresentModeKHR m : { VK_PRESENT_MODE_MAILBOX_KHR, VK_PRESENT_MODE_IMMEDIATE_KHR })
            if (std::find(modes.begin(), modes.end(), m) != modes.end())
            {
                mode = m;
                break;
            }
    }
    VkCompositeAlphaFlagBitsKHR alpha = VK_COMPOSITE_ALPHA_OPAQUE_BIT_KHR;
    for (VkCompositeAlphaFlagBitsKHR a : { VK_COMPOSITE_ALPHA_OPAQUE_BIT_KHR, VK_COMPOSITE_ALPHA_INHERIT_BIT_KHR,
                                           VK_COMPOSITE_ALPHA_PRE_MULTIPLIED_BIT_KHR, VK_COMPOSITE_ALPHA_POST_MULTIPLIED_BIT_KHR })
        if (caps.supportedCompositeAlpha & a)
        {
            alpha = a;
            break;
        }
    uint32_t count = std::max(caps.minImageCount + 1, 2u);
    if (caps.maxImageCount) count = std::min(count, caps.maxImageCount);
    VkSwapchainKHR old = s_swap;
    VkSwapchainCreateInfoKHR sci = { VK_STRUCTURE_TYPE_SWAPCHAIN_CREATE_INFO_KHR };
    sci.surface = s_surface;
    sci.minImageCount = count;
    sci.imageFormat = format.format;
    sci.imageColorSpace = format.colorSpace;
    sci.imageExtent = ext;
    sci.imageArrayLayers = 1;
    sci.imageUsage = VK_IMAGE_USAGE_TRANSFER_DST_BIT;
#ifdef RECOMP_HAS_OVERLAY
    const bool overlay = s_canOverlay && (caps.supportedUsageFlags & VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT);
    if (overlay) sci.imageUsage |= VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT;
#endif
    sci.imageSharingMode = VK_SHARING_MODE_EXCLUSIVE;
#ifdef __ANDROID__
    // identity wherever the surface allows it, at the size the surface reports, as the
    // GameCube/Wii renderer (gx/gfx_vulkan.cpp CreateSwapchain, tested on a OnePlus 13): the
    // system's compositor turns the picture for a phone held sideways. Android then calls every
    // present "suboptimal" (SameSurface decides when that means a new swap chain).
    sci.preTransform = (caps.supportedTransforms & VK_SURFACE_TRANSFORM_IDENTITY_BIT_KHR) ? VK_SURFACE_TRANSFORM_IDENTITY_BIT_KHR
                                                                                           : caps.currentTransform;
    s_swapSurfaceTransform = caps.currentTransform;
    s_swapSurfaceExtent = caps.currentExtent;
#else
    sci.preTransform = caps.currentTransform;
#endif
    sci.compositeAlpha = alpha;
    sci.presentMode = mode;
    sci.clipped = VK_TRUE;
    sci.oldSwapchain = old;
    VkSwapchainKHR made = VK_NULL_HANDLE;
    if (old) vkDeviceWaitIdle(s_dev);
    const VkResult r = vkCreateSwapchainKHR(s_dev, &sci, nullptr, &made);
    if (old)
    {
#ifdef RECOMP_HAS_OVERLAY
        FreeViews();
#endif
        for (VkSemaphore s : s_drawn) vkDestroySemaphore(s_dev, s, nullptr);
        s_drawn.clear();
        vkDestroySwapchainKHR(s_dev, old, nullptr);
        s_swap = VK_NULL_HANDLE;
    }
    if (r != VK_SUCCESS)
    {
        if (!s_swapBroken) LOG_ERROR("compositor: no swap chain for the window ({})", (int)r);
        s_swapBroken = true;
        return false;
    }
    s_swap = made;
    s_swapFormat = format.format;
    s_swapExtent = ext;
    uint32_t in = 0;
    vkGetSwapchainImagesKHR(s_dev, s_swap, &in, nullptr);
    s_swapImages.resize(in);
    vkGetSwapchainImagesKHR(s_dev, s_swap, &in, s_swapImages.data());
#ifdef RECOMP_HAS_OVERLAY
    if (overlay) MakeViews();
#endif
    VkSemaphoreCreateInfo semi = { VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO };
    s_drawn.resize(in);
    for (VkSemaphore& s : s_drawn) vkCreateSemaphore(s_dev, &semi, nullptr, &s);
    static bool said = false;
    if (!said) LOG_INFO("compositor: drawing the game in its own window ({}x{}, {} images)", ext.width, ext.height, in);
    said = true;
    return true;
}

// The CPU frames' buffer and image at w x h (made again when the size changes)
bool UploadTargets(uint32_t w, uint32_t h)
{
    if (s_upload && s_uploadW == w && s_uploadH == h) return true;
    vkDeviceWaitIdle(s_dev);
    if (s_upload) vkDestroyBuffer(s_dev, s_upload, nullptr), s_upload = VK_NULL_HANDLE;
    if (s_uploadMemory) vkFreeMemory(s_dev, s_uploadMemory, nullptr), s_uploadMemory = VK_NULL_HANDLE;
    if (s_uploadImage) vkDestroyImage(s_dev, s_uploadImage, nullptr), s_uploadImage = VK_NULL_HANDLE;
    if (s_uploadImageMemory) vkFreeMemory(s_dev, s_uploadImageMemory, nullptr), s_uploadImageMemory = VK_NULL_HANDLE;
    s_uploadMapped = nullptr;
    s_uploadW = s_uploadH = 0;
    VkBufferCreateInfo bci = { VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO };
    bci.size = (VkDeviceSize)w * h * 4;
    bci.usage = VK_BUFFER_USAGE_TRANSFER_SRC_BIT;
    VkImageCreateInfo ici = { VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO };
    ici.imageType = VK_IMAGE_TYPE_2D;
    ici.format = VK_FORMAT_B8G8R8A8_UNORM;
    ici.extent = { w, h, 1 };
    ici.mipLevels = 1;
    ici.arrayLayers = 1;
    ici.samples = VK_SAMPLE_COUNT_1_BIT;
    ici.tiling = VK_IMAGE_TILING_OPTIMAL;
    ici.usage = VK_IMAGE_USAGE_TRANSFER_DST_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT;
    ici.initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;
    if (vkCreateBuffer(s_dev, &bci, nullptr, &s_upload) != VK_SUCCESS || vkCreateImage(s_dev, &ici, nullptr, &s_uploadImage) != VK_SUCCESS)
        return false;
    VkMemoryRequirements br, ir;
    vkGetBufferMemoryRequirements(s_dev, s_upload, &br);
    vkGetImageMemoryRequirements(s_dev, s_uploadImage, &ir);
    VkMemoryAllocateInfo bai = { VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO };
    bai.allocationSize = br.size;
    bai.memoryTypeIndex = MemoryType(br.memoryTypeBits, VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT);
    VkMemoryAllocateInfo iai = { VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO };
    iai.allocationSize = ir.size;
    iai.memoryTypeIndex = MemoryType(ir.memoryTypeBits, 0, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT);
    if (bai.memoryTypeIndex == UINT32_MAX || iai.memoryTypeIndex == UINT32_MAX ||
        vkAllocateMemory(s_dev, &bai, nullptr, &s_uploadMemory) != VK_SUCCESS ||
        vkBindBufferMemory(s_dev, s_upload, s_uploadMemory, 0) != VK_SUCCESS ||
        vkMapMemory(s_dev, s_uploadMemory, 0, VK_WHOLE_SIZE, 0, &s_uploadMapped) != VK_SUCCESS ||
        vkAllocateMemory(s_dev, &iai, nullptr, &s_uploadImageMemory) != VK_SUCCESS ||
        vkBindImageMemory(s_dev, s_uploadImage, s_uploadImageMemory, 0) != VK_SUCCESS)
    {
        LOG_ERROR("compositor: no memory for a {}x{} picture", w, h);
        return false;
    }
    s_uploadW = w, s_uploadH = h;
    return true;
}

void ForgetImported()
{
    if (s_imported.images.empty() && !s_imported.fence && !s_imported.release) return;
    vkDeviceWaitIdle(s_dev);
    for (auto& [k, im] : s_imported.images)
    {
        vkDestroyImage(s_dev, im.first, nullptr);
        vkFreeMemory(s_dev, im.second, nullptr);
    }
    s_imported.images.clear();
    if (s_imported.fence) vkDestroySemaphore(s_dev, s_imported.fence, nullptr);
    if (s_imported.release) vkDestroySemaphore(s_dev, s_imported.release, nullptr);
    s_imported.fence = s_imported.release = VK_NULL_HANDLE;
    s_imported.fenceOf = s_imported.releaseOf = -1;
}

// A timeline semaphore from a file descriptor (taken: the driver owns it afterwards)
VkSemaphore ImportSemaphore(int fd)
{
    VkSemaphoreTypeCreateInfo tci = { VK_STRUCTURE_TYPE_SEMAPHORE_TYPE_CREATE_INFO };
    tci.semaphoreType = VK_SEMAPHORE_TYPE_TIMELINE;
    VkSemaphoreCreateInfo sci = { VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO };
    sci.pNext = &tci;
    VkSemaphore s = VK_NULL_HANDLE;
    if (vkCreateSemaphore(s_dev, &sci, nullptr, &s) != VK_SUCCESS)
    {
        close(fd);
        return VK_NULL_HANDLE;
    }
    VkImportSemaphoreFdInfoKHR ii = { VK_STRUCTURE_TYPE_IMPORT_SEMAPHORE_FD_INFO_KHR };
    ii.semaphore = s;
    ii.handleType = VK_EXTERNAL_SEMAPHORE_HANDLE_TYPE_OPAQUE_FD_BIT;
    ii.fd = fd;
    if (vkImportSemaphoreFdKHR(s_dev, &ii) != VK_SUCCESS)
    {
        close(fd);
        vkDestroySemaphore(s_dev, s, nullptr);
        return VK_NULL_HANDLE;
    }
    return s;
}

// What the drawing thread took from present() for one exported frame: the frame and this side's
// own descriptors for whatever it hasn't imported yet (-1: already imported, or none)
struct Taken
{
    Newest n;
    int imageFd = -1, fenceFd = -1, releaseFd = -1;
#ifdef __ANDROID__
    Provided provided;   // RA_HANDLE_AHARDWAREBUFFER: the images made here, as they were when taken
#endif
};

// The exported frame's image and semaphores on this device (imported once per generation). The
// semaphores are kept even when the image can't be imported, so the frame can still be released
bool Import(Taken& t, VkImage& image)
{
    image = VK_NULL_HANDLE;
    if (t.n.generation != s_imported.generation)
    {
        ForgetImported();
        s_imported.generation = t.n.generation;
        s_imported.broken = false;
    }
    if (t.fenceFd >= 0)
    {
        if (s_imported.fence) vkDestroySemaphore(s_dev, s_imported.fence, nullptr);
        s_imported.fence = ImportSemaphore(t.fenceFd);
        s_imported.fenceOf = t.n.fence;
        t.fenceFd = -1;
    }
    if (t.releaseFd >= 0)
    {
        if (s_imported.release) vkDestroySemaphore(s_dev, s_imported.release, nullptr);
        s_imported.release = ImportSemaphore(t.releaseFd);
        s_imported.releaseOf = t.n.release;
        t.releaseFd = -1;
    }
    if (!s_imported.fence || !s_imported.release)
    {
        if (!s_imported.broken) LOG_ERROR("compositor: the family's Vulkan fences can't be imported; its pictures can't be shown");
        s_imported.broken = true;
        return false;
    }
    auto it = s_imported.images.find(t.n.image);
    if (it != s_imported.images.end())
    {
        image = it->second.first;
        return true;
    }
    if (t.imageFd < 0) return false;
    const int fd = t.imageFd;
    t.imageFd = -1;
    VkExternalMemoryImageCreateInfo emi = { VK_STRUCTURE_TYPE_EXTERNAL_MEMORY_IMAGE_CREATE_INFO };
    emi.handleTypes = VK_EXTERNAL_MEMORY_HANDLE_TYPE_OPAQUE_FD_BIT;
    // (exactly as the family made it: rex/gpu/frame_export.h)
    VkImageCreateInfo ici = { VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO };
    ici.pNext = &emi;
    ici.imageType = VK_IMAGE_TYPE_2D;
    ici.format = (VkFormat)t.n.format;
    ici.extent = { t.n.w, t.n.h, 1 };
    ici.mipLevels = 1;
    ici.arrayLayers = 1;
    ici.samples = VK_SAMPLE_COUNT_1_BIT;
    ici.tiling = VK_IMAGE_TILING_OPTIMAL;
    ici.usage = VK_IMAGE_USAGE_TRANSFER_DST_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT | VK_IMAGE_USAGE_SAMPLED_BIT;
    ici.initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;
    VkImage made = VK_NULL_HANDLE;
    VkDeviceMemory memory = VK_NULL_HANDLE;
    if (vkCreateImage(s_dev, &ici, nullptr, &made) != VK_SUCCESS)
    {
        close(fd);
        LOG_ERROR("compositor: could not make an image for the family's {}x{} picture", t.n.w, t.n.h);
        return false;
    }
    VkMemoryRequirements r;
    vkGetImageMemoryRequirements(s_dev, made, &r);
    VkMemoryDedicatedAllocateInfo ded = { VK_STRUCTURE_TYPE_MEMORY_DEDICATED_ALLOCATE_INFO };
    ded.image = made;
    VkImportMemoryFdInfoKHR imi = { VK_STRUCTURE_TYPE_IMPORT_MEMORY_FD_INFO_KHR };
    imi.pNext = &ded;
    imi.handleType = VK_EXTERNAL_MEMORY_HANDLE_TYPE_OPAQUE_FD_BIT;
    imi.fd = fd;
    VkMemoryAllocateInfo mai = { VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO };
    mai.pNext = &imi;
    mai.allocationSize = t.n.memorySize ? t.n.memorySize : r.size;
    mai.memoryTypeIndex = MemoryType(r.memoryTypeBits, 0, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT);
    if (mai.memoryTypeIndex == UINT32_MAX || vkAllocateMemory(s_dev, &mai, nullptr, &memory) != VK_SUCCESS)
    {
        close(fd);   // (not taken by a failed import)
        vkDestroyImage(s_dev, made, nullptr);
        static int said = 0;
        if (said++ < 3) LOG_ERROR("compositor: could not import the family's picture (is it on another graphics card?)");
        return false;
    }
    if (vkBindImageMemory(s_dev, made, memory, 0) != VK_SUCCESS)
    {
        vkDestroyImage(s_dev, made, nullptr);
        vkFreeMemory(s_dev, memory, nullptr);
        return false;
    }
    s_imported.images[t.n.image] = { made, memory };
    LOG_INFO("compositor: the family's picture imported: {}x{}, format {}, generation {}", t.n.w, t.n.h, t.n.format,
             t.n.generation);
    image = made;
    return true;
}

VkImageMemoryBarrier Barrier(VkImage image, VkImageLayout from, VkImageLayout to, VkAccessFlags src, VkAccessFlags dst,
                             uint32_t srcQueue = VK_QUEUE_FAMILY_IGNORED, uint32_t dstQueue = VK_QUEUE_FAMILY_IGNORED)
{
    VkImageMemoryBarrier b = { VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER };
    b.srcAccessMask = src;
    b.dstAccessMask = dst;
    b.oldLayout = from;
    b.newLayout = to;
    b.srcQueueFamilyIndex = srcQueue;
    b.dstQueueFamilyIndex = dstQueue;
    b.image = image;
    b.subresourceRange = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1 };
    return b;
}

#ifdef RECOMP_HAS_OVERLAY
// The overlay (ui/overlay.h) with ImGui's Vulkan renderer; as gx/gfx_vulkan.cpp StartOverlay. Its failure
// leaves the game running without it (notices are only logged then)
void StartOverlay()
{
    if (!s_canOverlay || !vkCreateImageView || !vkDestroyImageView || !vkCmdBeginRendering || !vkCmdEndRendering) return;
    if (!Overlay_Begin(Window_Handle())) return;
    ImGui_ImplVulkan_LoadFunctions(VK_API_VERSION_1_3, [](const char* name, void*) { return s_gipa(s_instance, name); });
    s_overlayFormat = VK_FORMAT_B8G8R8A8_UNORM;
    ImGui_ImplVulkan_InitInfo ii{};
    ii.ApiVersion = VK_API_VERSION_1_3;
    ii.Instance = s_instance;
    ii.PhysicalDevice = s_gpu;
    ii.Device = s_dev;
    ii.QueueFamily = s_queueFamily;
    ii.Queue = s_queue;
    ii.DescriptorPoolSize = 16;   // (its own pool: the font atlas and notices' pictures)
    ii.MinImageCount = 2;
    ii.ImageCount = 2;            // (drawings at once: one, Draw waits for the one before)
    ii.UseDynamicRendering = true;
    ii.PipelineInfoMain.PipelineRenderingCreateInfo = { VK_STRUCTURE_TYPE_PIPELINE_RENDERING_CREATE_INFO };
    ii.PipelineInfoMain.PipelineRenderingCreateInfo.colorAttachmentCount = 1;
    ii.PipelineInfoMain.PipelineRenderingCreateInfo.pColorAttachmentFormats = &s_overlayFormat;
    if (ImGui_ImplVulkan_Init(&ii)) Overlay_SetReady();
    else LOG_WARN("compositor: the in-game overlay's renderer couldn't start");
}

// The overlay over the window's image `index` (in TRANSFER_DST_OPTIMAL before and after)
void DrawOverlay(uint32_t index)
{
    if (!Overlay_Ready() || index >= s_swapViews.size()) return;
    ImDrawData* dd = Overlay_Frame((float)s_swapExtent.width, (float)s_swapExtent.height, ImGui_ImplVulkan_NewFrame);
    if (!dd) return;
    if (s_swapFormat != s_overlayFormat)
    {
        // (the window's images are of another format than ImGui's pipeline was made for)
        vkDeviceWaitIdle(s_dev);
        s_overlayFormat = s_swapFormat;
        ImGui_ImplVulkan_PipelineInfo pi{};
        pi.PipelineRenderingCreateInfo = { VK_STRUCTURE_TYPE_PIPELINE_RENDERING_CREATE_INFO };
        pi.PipelineRenderingCreateInfo.colorAttachmentCount = 1;
        pi.PipelineRenderingCreateInfo.pColorAttachmentFormats = &s_overlayFormat;
        ImGui_ImplVulkan_CreateMainPipeline(&pi);
    }
    VkImageMemoryBarrier b = Barrier(s_swapImages[index], VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
                                     VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL, VK_ACCESS_TRANSFER_WRITE_BIT,
                                     VK_ACCESS_COLOR_ATTACHMENT_READ_BIT | VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT);
    vkCmdPipelineBarrier(s_cmd, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT, 0, 0, nullptr, 0,
                         nullptr, 1, &b);
    VkRenderingAttachmentInfo ca = { VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO };
    ca.imageView = s_swapViews[index];
    ca.imageLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
    ca.loadOp = VK_ATTACHMENT_LOAD_OP_LOAD;   // (over the picture)
    ca.storeOp = VK_ATTACHMENT_STORE_OP_STORE;
    VkRenderingInfo ri = { VK_STRUCTURE_TYPE_RENDERING_INFO };
    ri.renderArea = { { 0, 0 }, s_swapExtent };
    ri.layerCount = 1;
    ri.colorAttachmentCount = 1;
    ri.pColorAttachments = &ca;
    vkCmdBeginRendering(s_cmd, &ri);
    ImGui_ImplVulkan_RenderDrawData(dd, s_cmd);
    vkCmdEndRendering(s_cmd);
    b = Barrier(s_swapImages[index], VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
                VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT, VK_ACCESS_TRANSFER_WRITE_BIT);
    vkCmdPipelineBarrier(s_cmd, VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT, 0, 0, nullptr, 0,
                         nullptr, 1, &b);
}
#endif

// A screenshot being taken: a buffer the family's frame is copied into with the drawing (Draw)
struct Shot
{
    std::filesystem::path file;   // where it goes (empty: none asked for)
    VkBuffer buffer = VK_NULL_HANDLE;
    VkDeviceMemory memory = VK_NULL_HANDLE;
    uint32_t w = 0, h = 0;
    FramePixels kind = FramePixels::Unknown;
};

// The buffer for a w x h frame of this format. False: no such format, or no memory
bool MakeShot(Shot& s, uint32_t w, uint32_t h, VkFormat format)
{
    s.w = w, s.h = h;
    s.kind = format == VK_FORMAT_B8G8R8A8_UNORM                   ? FramePixels::Bgra8
             : format == VK_FORMAT_R8G8B8A8_UNORM                 ? FramePixels::Rgba8
             : format == VK_FORMAT_A2B10G10R10_UNORM_PACK32       ? FramePixels::Rgb10A2
                                                                  : FramePixels::Unknown;
    if (s.kind == FramePixels::Unknown)
    {
        LOG_WARN("compositor: a frame of format {} can't be read for a screenshot", (int)format);
        return false;
    }
    VkBufferCreateInfo bci = { VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO };
    bci.size = (VkDeviceSize)w * h * 4;
    bci.usage = VK_BUFFER_USAGE_TRANSFER_DST_BIT;
    if (vkCreateBuffer(s_dev, &bci, nullptr, &s.buffer) != VK_SUCCESS) return false;
    VkMemoryRequirements r;
    vkGetBufferMemoryRequirements(s_dev, s.buffer, &r);
    VkMemoryAllocateInfo mai = { VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO };
    mai.allocationSize = r.size;
    mai.memoryTypeIndex = MemoryType(r.memoryTypeBits, VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT,
                                     VK_MEMORY_PROPERTY_HOST_CACHED_BIT);
    return mai.memoryTypeIndex != UINT32_MAX && vkAllocateMemory(s_dev, &mai, nullptr, &s.memory) == VK_SUCCESS &&
           vkBindBufferMemory(s_dev, s.buffer, s.memory, 0) == VK_SUCCESS;
}

// The drawing was handed to the graphics card (drawn), or not: the picture read and saved, or the player told
void FinishShot(Shot& s, bool drawn)
{
    std::vector<uint32_t> rgba;
    void* mapped = nullptr;
    // (2 s, as Draw. Not done by then: the card may still write into the buffer, so it is left alone)
    if (drawn && vkWaitForFences(s_dev, 1, &s_done, VK_TRUE, 2'000'000'000ull) != VK_SUCCESS) return FrameShot_Failed(s.file);
    if (drawn && vkMapMemory(s_dev, s.memory, 0, VK_WHOLE_SIZE, 0, &mapped) == VK_SUCCESS)
        FrameShot_Rgba((const uint8_t*)mapped, (size_t)s.w * s.h * 4, (size_t)s.w * 4, s.w, s.h, s.kind, rgba);
    if (s.buffer) vkDestroyBuffer(s_dev, s.buffer, nullptr);
    if (s.memory) vkFreeMemory(s_dev, s.memory, nullptr);   // (unmaps it)
    if (rgba.empty()) FrameShot_Failed(s.file);
    else FrameShot_Save(s.file, s.w, s.h, rgba);
}

// One frame: drawn into the window when it has an image now, and (an exported frame) released
// either way
void Draw(Taken& t, std::vector<uint8_t>& pixels)
{
    // (the previous drawing: this thread only. A device that stopped answering is given 2 s a
    // frame and the frame is dropped meanwhile (its command buffer may still be in use): logged,
    // never a silent hang)
    if (vkWaitForFences(s_dev, 1, &s_done, VK_TRUE, 2'000'000'000ull) != VK_SUCCESS)
    {
        static int said = 0;
        if (said++ < 3) LOG_ERROR("compositor: the previous drawing did not finish within 2 s; a frame is dropped");
        return;
    }
    VkImage source = VK_NULL_HANDLE;
    bool exported = false;   // an imported image to wait for and release
    VkSemaphore fence = VK_NULL_HANDLE, release = VK_NULL_HANDLE;   // (the family's two, on this device)
#ifdef __ANDROID__
    if (t.n.gpu && t.n.handleType == RA_HANDLE_AHARDWAREBUFFER)
    {
        // one of the images made here: of the set current when the frame was taken, or of an
        // older size (then the family has let go of it already: nothing to draw or release)
        for (uint32_t i = 0; i < t.provided.count; i++)
            if ((intptr_t)t.provided.buffers[i] == t.n.image) source = t.provided.images[i];
        if (!source) return;
        exported = true;
        fence = t.provided.fence, release = t.provided.release;
    }
    else
#endif
    if (t.n.gpu)
    {
        exported = Import(t, source) || (s_imported.fence && s_imported.release);
        if (!s_imported.fence || !s_imported.release) exported = false;
        fence = s_imported.fence, release = s_imported.release;
    }
    else if (UploadTargets(t.n.w, t.n.h) && pixels.size() >= (size_t)t.n.w * t.n.h * 4)
    {
        std::memcpy(s_uploadMapped, pixels.data(), (size_t)t.n.w * t.n.h * 4);
        source = s_uploadImage;
    }
    if (!source && !exported) return;

    // the window's next image (none: the frame is still released below)
    uint32_t index = UINT32_MAX;
#ifdef __ANDROID__
    const bool surface = SurfaceCurrent();   // (none while the app is in the background)
#else
    const bool surface = true;
#endif
    if (source && surface && Swapchain())
    {
        VkResult r = vkAcquireNextImageKHR(s_dev, s_swap, 100'000'000ull, s_acquired, VK_NULL_HANDLE, &index);
        if (r == VK_ERROR_OUT_OF_DATE_KHR)
        {
            DestroySwapchain();
            index = UINT32_MAX;
        }
        else if (r != VK_SUCCESS && r != VK_SUBOPTIMAL_KHR)
            index = UINT32_MAX;
    }

    // a screenshot asked for: this frame (also while the window shows none)
    Shot shot;
    const bool copyShot = source && Hotkeys_TakeScreenshotIn(FamilyHost_GameFolder(), shot.file) &&
                          MakeShot(shot, t.n.w, t.n.h, t.n.gpu ? (VkFormat)t.n.format : VK_FORMAT_B8G8R8A8_UNORM);

    vkResetFences(s_dev, 1, &s_done);
    VkCommandBufferBeginInfo bi = { VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO };
    bi.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
    vkBeginCommandBuffer(s_cmd, &bi);
    VkImageLayout sourceLayout = VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL;
    if (source && !t.n.gpu)
    {
        // the pixels to the GPU image
        VkImageMemoryBarrier b = Barrier(source, VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 0,
                                         VK_ACCESS_TRANSFER_WRITE_BIT);
        vkCmdPipelineBarrier(s_cmd, VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT, 0, 0, nullptr, 0, nullptr, 1, &b);
        VkBufferImageCopy region = {};
        region.imageSubresource = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1 };
        region.imageExtent = { t.n.w, t.n.h, 1 };
        vkCmdCopyBufferToImage(s_cmd, s_upload, source, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &region);
        b = Barrier(source, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
                    VK_ACCESS_TRANSFER_WRITE_BIT, VK_ACCESS_TRANSFER_READ_BIT);
        vkCmdPipelineBarrier(s_cmd, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT, 0, 0, nullptr, 0, nullptr, 1, &b);
    }
    else if (source)
    {
        // the family's image, taken over from the other device (it left it GENERAL, released to
        // the external queue family; frame_export.h)
        VkImageMemoryBarrier b = Barrier(source, VK_IMAGE_LAYOUT_GENERAL, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, 0,
                                         VK_ACCESS_TRANSFER_READ_BIT, VK_QUEUE_FAMILY_EXTERNAL, s_queueFamily);
        vkCmdPipelineBarrier(s_cmd, VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT, 0, 0, nullptr, 0, nullptr, 1, &b);
    }
    if (copyShot)
    {
        VkBufferImageCopy region = {};
        region.imageSubresource = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1 };
        region.imageExtent = { t.n.w, t.n.h, 1 };
        vkCmdCopyImageToBuffer(s_cmd, source, sourceLayout, shot.buffer, 1, &region);
        VkBufferMemoryBarrier toCpu = { VK_STRUCTURE_TYPE_BUFFER_MEMORY_BARRIER };
        toCpu.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
        toCpu.dstAccessMask = VK_ACCESS_HOST_READ_BIT;
        toCpu.srcQueueFamilyIndex = toCpu.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
        toCpu.buffer = shot.buffer;
        toCpu.size = VK_WHOLE_SIZE;
        vkCmdPipelineBarrier(s_cmd, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_HOST_BIT, 0, 0, nullptr, 1, &toCpu, 0, nullptr);
    }
    if (index != UINT32_MAX)
    {
        // black, then the picture scaled into the largest rectangle of its shape, centred
        const VkImage target = s_swapImages[index];
        VkImageMemoryBarrier b = Barrier(target, VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 0,
                                         VK_ACCESS_TRANSFER_WRITE_BIT);
        vkCmdPipelineBarrier(s_cmd, VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT, 0, 0, nullptr, 0, nullptr, 1, &b);
        const VkClearColorValue black = { { 0.0f, 0.0f, 0.0f, 1.0f } };
        const VkImageSubresourceRange all = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1 };
        vkCmdClearColorImage(s_cmd, target, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, &black, 1, &all);
        b = Barrier(target, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
                    VK_ACCESS_TRANSFER_WRITE_BIT, VK_ACCESS_TRANSFER_WRITE_BIT);
        vkCmdPipelineBarrier(s_cmd, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT, 0, 0, nullptr, 0, nullptr, 1, &b);
        const float tw = (float)s_swapExtent.width, th = (float)s_swapExtent.height;
        const float a = t.n.aspect > 0 ? t.n.aspect : (float)t.n.w / (float)t.n.h;
        float vw = tw, vh = tw / a;
        if (vh > th) vh = th, vw = th * a;
        const int32_t x0 = (int32_t)((tw - vw) * 0.5f), y0 = (int32_t)((th - vh) * 0.5f);
        VkImageBlit blit = {};
        blit.srcSubresource = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1 };
        blit.srcOffsets[1] = { (int32_t)t.n.w, (int32_t)t.n.h, 1 };
        blit.dstSubresource = blit.srcSubresource;
        blit.dstOffsets[0] = { x0, y0, 0 };
        blit.dstOffsets[1] = { std::max(x0 + (int32_t)vw, x0 + 1), std::max(y0 + (int32_t)vh, y0 + 1), 1 };
        vkCmdBlitImage(s_cmd, source, sourceLayout, target, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &blit, VK_FILTER_LINEAR);
#ifdef RECOMP_HAS_OVERLAY
        DrawOverlay(index);
#endif
        b = Barrier(target, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, VK_IMAGE_LAYOUT_PRESENT_SRC_KHR, VK_ACCESS_TRANSFER_WRITE_BIT, 0);
        vkCmdPipelineBarrier(s_cmd, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT, 0, 0, nullptr, 0, nullptr, 1, &b);
    }
    if (source && t.n.gpu)
    {
        // back to the family's device, as it left it
        VkImageMemoryBarrier b = Barrier(source, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, VK_IMAGE_LAYOUT_GENERAL,
                                         VK_ACCESS_TRANSFER_READ_BIT, 0, s_queueFamily, VK_QUEUE_FAMILY_EXTERNAL);
        vkCmdPipelineBarrier(s_cmd, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT, 0, 0, nullptr, 0, nullptr, 1, &b);
    }
    vkEndCommandBuffer(s_cmd);

    // waits: the window's image, the family's fence; signals: drawn (for the present), release
    VkSemaphore waits[2], signals[2];
    VkPipelineStageFlags stages[2];
    uint64_t waitValues[2] = {}, signalValues[2] = {};
    uint32_t nw = 0, ns = 0;
    if (index != UINT32_MAX) waits[nw] = s_acquired, stages[nw] = VK_PIPELINE_STAGE_TRANSFER_BIT, waitValues[nw++] = 0;
    if (exported)
    {
        waits[nw] = fence, stages[nw] = VK_PIPELINE_STAGE_TRANSFER_BIT, waitValues[nw++] = t.n.value;
        signalValues[ns] = t.n.value, signals[ns++] = release;
    }
    if (index != UINT32_MAX) signalValues[ns] = 0, signals[ns++] = s_drawn[index];
    VkTimelineSemaphoreSubmitInfo tsi = { VK_STRUCTURE_TYPE_TIMELINE_SEMAPHORE_SUBMIT_INFO };
    tsi.waitSemaphoreValueCount = nw;
    tsi.pWaitSemaphoreValues = waitValues;
    tsi.signalSemaphoreValueCount = ns;
    tsi.pSignalSemaphoreValues = signalValues;
    VkSubmitInfo si = { VK_STRUCTURE_TYPE_SUBMIT_INFO };
    si.pNext = exported ? &tsi : nullptr;
    si.waitSemaphoreCount = nw;
    si.pWaitSemaphores = waits;
    si.pWaitDstStageMask = stages;
    si.commandBufferCount = 1;
    si.pCommandBuffers = &s_cmd;
    si.signalSemaphoreCount = ns;
    si.pSignalSemaphores = signals;
    if (vkQueueSubmit(s_queue, 1, &si, s_done) != VK_SUCCESS)
    {
        static int said = 0;
        if (said++ < 3) LOG_ERROR("compositor: a drawing could not be submitted");
        // (the fence was reset above: signalled again by an empty submission, or the next wait
        // for it would never end)
        vkQueueSubmit(s_queue, 0, nullptr, s_done);
        if (!shot.file.empty()) FinishShot(shot, false);
        return;
    }
    if (index == UINT32_MAX)
    {
        if (!shot.file.empty()) FinishShot(shot, copyShot);
        return;
    }
    VkPresentInfoKHR pi = { VK_STRUCTURE_TYPE_PRESENT_INFO_KHR };
    pi.waitSemaphoreCount = 1;
    pi.pWaitSemaphores = &s_drawn[index];
    pi.swapchainCount = 1;
    pi.pSwapchains = &s_swap;
    pi.pImageIndices = &index;
    const VkResult r = vkQueuePresentKHR(s_queue, &pi);
#ifdef __ANDROID__
    // ("suboptimal" is every present's answer there: only a changed surface means a new swap chain)
    if (r == VK_ERROR_OUT_OF_DATE_KHR || (r == VK_SUBOPTIMAL_KHR && !SameSurface())) DestroySwapchain();
#else
    if (r == VK_ERROR_OUT_OF_DATE_KHR || r == VK_SUBOPTIMAL_KHR) DestroySwapchain();
#endif
    s_shown++;
    if (!shot.file.empty()) FinishShot(shot, copyShot);   // (last: the frame is on its way to the screen)
}

#ifdef __ANDROID__
// A set of images made for the family, and their semaphores, given back (none of this device's
// drawings may still use them)
void FreeProvided(Provided& p)
{
    for (uint32_t i = 0; i < p.count; i++)
    {
        if (p.images[i]) vkDestroyImage(s_dev, p.images[i], nullptr);
        if (p.memories[i]) vkFreeMemory(s_dev, p.memories[i], nullptr);
        if (p.buffers[i]) AHardwareBuffer_release(p.buffers[i]);
    }
    if (p.fence) vkDestroySemaphore(s_dev, p.fence, nullptr);
    if (p.release) vkDestroySemaphore(s_dev, p.release, nullptr);
    if (p.fenceFd >= 0) close(p.fenceFd);
    if (p.releaseFd >= 0) close(p.releaseFd);
    p = Provided{};
}

// The sets of an older size: freed once the last drawing (which may have used them) is done.
// Called by the drawing thread before it takes a frame, so no frame it takes afterwards can use
// them (it takes the current set with it).
void FreeRetired()
{
    std::vector<Provided> retired;
    {
        std::lock_guard l(s_frameLock);
        if (s_retired.empty()) return;
        retired.swap(s_retired);
    }
    // (as Draw: a device that stopped answering is given 2 s; then the sets wait for the next try)
    if (vkWaitForFences(s_dev, 1, &s_done, VK_TRUE, 2'000'000'000ull) != VK_SUCCESS)
    {
        std::lock_guard l(s_frameLock);
        for (Provided& p : retired) s_retired.push_back(p);
        return;
    }
    for (Provided& p : retired) FreeProvided(p);
}
#endif

// The drawing thread: the newest frame, when there is one
void DrawThread()
{
#ifdef RECOMP_HAS_OVERLAY
    StartOverlay();
#endif
    std::vector<uint8_t> drawn;   // (the buffer the newest frame's pixels are swapped into)
    uint64_t seen = 0;
    for (;;)
    {
#ifdef __ANDROID__
        FreeRetired();   // (before a frame is taken: none taken from here on can use them)
#endif
        Taken t;
        {
            std::unique_lock lock(s_frameLock);
            s_wake.wait_for(lock, std::chrono::milliseconds(100), [&] { return s_newest.seq != seen; });
            if (s_newest.seq == seen) continue;
            seen = s_newest.seq;
            t.n.w = s_newest.w, t.n.h = s_newest.h, t.n.aspect = s_newest.aspect, t.n.gpu = s_newest.gpu;
            t.n.image = s_newest.image, t.n.fence = s_newest.fence, t.n.release = s_newest.release;
            t.n.value = s_newest.value, t.n.generation = s_newest.generation, t.n.memorySize = s_newest.memorySize;
            t.n.format = s_newest.format;
            t.n.handleType = s_newest.handleType;
#ifdef __ANDROID__
            if (t.n.gpu && t.n.handleType == RA_HANDLE_AHARDWAREBUFFER) t.provided = s_provided;   // (handles only)
            else
#endif
            if (!t.n.gpu) std::swap(drawn, s_newest.pixels);   // (present() fills the other one next time)
            else if (s_dups.generation == t.n.generation)
            {
                // this side's own copies of what isn't imported yet (each import takes one)
                const bool sameGen = s_imported.generation == t.n.generation;
                if (!sameGen || !s_imported.images.count(t.n.image))
                    if (auto it = s_dups.images.find(t.n.image); it != s_dups.images.end()) t.imageFd = dup(it->second);
                if ((!sameGen || s_imported.fenceOf != t.n.fence) && s_dups.fence >= 0) t.fenceFd = dup(s_dups.fence);
                if ((!sameGen || s_imported.releaseOf != t.n.release) && s_dups.release >= 0) t.releaseFd = dup(s_dups.release);
            }
        }
        Draw(t, drawn);
        for (int fd : { t.imageFd, t.fenceFd, t.releaseFd })
            if (fd >= 0) close(fd);   // (not taken by an import)
    }
}

#ifdef __ANDROID__
// A frame in one of the images made here (RA_HANDLE_AHARDWAREBUFFER): only recorded, as every
// frame; the drawing thread finds the image (or finds it belongs to an older size: skipped)
int PresentProvided(const RaFrame* f)
{
    if (!f->shared_handle) return RA_ERR_ARGS;
    {
        std::lock_guard l(s_frameLock);
        s_newest.w = f->width, s_newest.h = f->height, s_newest.aspect = f->aspect, s_newest.gpu = true;
        s_newest.image = (intptr_t)f->shared_handle, s_newest.fence = -1, s_newest.release = -1;
        s_newest.value = f->fence_value, s_newest.generation = f->generation, s_newest.memorySize = 0;
        s_newest.format = f->format, s_newest.handleType = RA_HANDLE_AHARDWAREBUFFER;
        s_newest.seq++;
    }
    s_wake.notify_one();
    return RA_OK;
}
#endif

int PresentExported(const RaFrame* f)
{
#ifdef __ANDROID__
    if (RA_HAS_FIELD(RaFrame, f, driver_uuid) && f->handle_type == RA_HANDLE_AHARDWAREBUFFER) return PresentProvided(f);
#endif
    if (!RA_HAS_FIELD(RaFrame, f, driver_uuid) || f->handle_type != RA_HANDLE_OPAQUE_FD)
    {
        static bool said = false;
        if (!said) LOG_WARN("compositor: Vulkan frames with handles of kind {} can't be shown here", RA_HAS_FIELD(RaFrame, f, handle_type) ? (int)f->handle_type : 0);
        said = true;
        return RA_ERR_UNSUPPORTED;
    }
    if (!s_canImport)
    {
        static bool said = false;
        if (!said) LOG_ERROR("compositor: this graphics card can't import another device's pictures; the game's pictures "
                             "can't be shown (its frames should come through memory instead)");
        said = true;
        return RA_ERR_UNSUPPORTED;
    }
    bool anyUuid = false;
    for (uint8_t b : f->device_uuid) anyUuid |= b != 0;
    if (anyUuid && std::memcmp(f->device_uuid, s_deviceUuid, VK_UUID_SIZE) != 0)
    {
        static bool said = false;
        if (!said) LOG_ERROR("compositor: the game renders on another graphics card than the window's; its pictures can't be "
                             "shown");
        said = true;
        return RA_ERR_UNSUPPORTED;
    }
    if (!f->shared_handle || !f->fence_handle || !f->release_fence_handle) return RA_ERR_ARGS;
    const intptr_t image = (intptr_t)f->shared_handle, fence = (intptr_t)f->fence_handle, release = (intptr_t)f->release_fence_handle;
    {
        std::lock_guard l(s_frameLock);
        // this side's own copies of the descriptors, made now: the family may close its own once
        // it makes new images (a new generation), maybe before the drawing thread imported them
        if (s_dups.generation != f->generation)
        {
            s_dups.Close();
            s_dups.generation = f->generation;
        }
        if (s_dups.fenceOf != fence)
        {
            if (s_dups.fence >= 0) close(s_dups.fence);
            s_dups.fence = dup((int)fence), s_dups.fenceOf = fence;
        }
        if (s_dups.releaseOf != release)
        {
            if (s_dups.release >= 0) close(s_dups.release);
            s_dups.release = dup((int)release), s_dups.releaseOf = release;
        }
        if (!s_dups.images.count(image)) s_dups.images[image] = dup((int)image);
        s_newest.w = f->width, s_newest.h = f->height, s_newest.aspect = f->aspect, s_newest.gpu = true;
        s_newest.image = image, s_newest.fence = fence, s_newest.release = release;
        s_newest.value = f->fence_value, s_newest.generation = f->generation, s_newest.memorySize = f->memory_size;
        s_newest.format = f->format, s_newest.handleType = RA_HANDLE_OPAQUE_FD;
        s_newest.seq++;
    }
    s_wake.notify_one();
    return RA_OK;
}

#ifdef __ANDROID__
// One AHardwareBuffer of the family's images, made and imported on this device (for reading)
bool MakeProvidedImage(Provided& p, uint32_t i, uint32_t w, uint32_t h, uint32_t ahbFormat, VkImageUsageFlags familyUsage)
{
    AHardwareBuffer_Desc desc = {};
    desc.width = w, desc.height = h, desc.layers = 1;
    desc.format = ahbFormat;
    desc.usage = AHARDWAREBUFFER_USAGE_GPU_SAMPLED_IMAGE | AHARDWAREBUFFER_USAGE_GPU_COLOR_OUTPUT;
    if (AHardwareBuffer_allocate(&desc, &p.buffers[i]) != 0) return false;
    VkAndroidHardwareBufferPropertiesANDROID props = { VK_STRUCTURE_TYPE_ANDROID_HARDWARE_BUFFER_PROPERTIES_ANDROID };
    if (vkGetAndroidHardwareBufferPropertiesANDROID(s_dev, p.buffers[i], &props) != VK_SUCCESS) return false;
    VkExternalMemoryImageCreateInfo emi = { VK_STRUCTURE_TYPE_EXTERNAL_MEMORY_IMAGE_CREATE_INFO };
    emi.handleTypes = VK_EXTERNAL_MEMORY_HANDLE_TYPE_ANDROID_HARDWARE_BUFFER_BIT_ANDROID;
    VkImageCreateInfo ici = { VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO };
    ici.pNext = &emi;
    ici.imageType = VK_IMAGE_TYPE_2D;
    ici.format = p.format;
    ici.extent = { w, h, 1 };
    ici.mipLevels = 1;
    ici.arrayLayers = 1;
    ici.samples = VK_SAMPLE_COUNT_1_BIT;
    ici.tiling = VK_IMAGE_TILING_OPTIMAL;
    // (this side only copies from it; the family's usage too, as the same driver sees one image)
    ici.usage = familyUsage | VK_IMAGE_USAGE_TRANSFER_SRC_BIT;
    ici.initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;
    if (vkCreateImage(s_dev, &ici, nullptr, &p.images[i]) != VK_SUCCESS) return false;
    // (an AHardwareBuffer image's memory: the buffer's own size and kinds, dedicated)
    VkMemoryDedicatedAllocateInfo ded = { VK_STRUCTURE_TYPE_MEMORY_DEDICATED_ALLOCATE_INFO };
    ded.image = p.images[i];
    VkImportAndroidHardwareBufferInfoANDROID imp = { VK_STRUCTURE_TYPE_IMPORT_ANDROID_HARDWARE_BUFFER_INFO_ANDROID };
    imp.pNext = &ded;
    imp.buffer = p.buffers[i];
    VkMemoryAllocateInfo mai = { VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO };
    mai.pNext = &imp;
    mai.allocationSize = props.allocationSize;
    mai.memoryTypeIndex = MemoryType(props.memoryTypeBits, 0, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT);
    return mai.memoryTypeIndex != UINT32_MAX && vkAllocateMemory(s_dev, &mai, nullptr, &p.memories[i]) == VK_SUCCESS &&
           vkBindImageMemory(s_dev, p.images[i], p.memories[i], 0) == VK_SUCCESS;
}

// A timeline semaphore (starting at 0) this device shares as a file descriptor
bool MakeSharedTimeline(VkSemaphore& s, int& fd)
{
    VkSemaphoreTypeCreateInfo type = { VK_STRUCTURE_TYPE_SEMAPHORE_TYPE_CREATE_INFO };
    type.semaphoreType = VK_SEMAPHORE_TYPE_TIMELINE;
    VkExportSemaphoreCreateInfo exp = { VK_STRUCTURE_TYPE_EXPORT_SEMAPHORE_CREATE_INFO };
    exp.pNext = &type;
    exp.handleTypes = VK_EXTERNAL_SEMAPHORE_HANDLE_TYPE_OPAQUE_FD_BIT;
    VkSemaphoreCreateInfo sci = { VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO };
    sci.pNext = &exp;
    if (vkCreateSemaphore(s_dev, &sci, nullptr, &s) != VK_SUCCESS) return false;
    VkSemaphoreGetFdInfoKHR get = { VK_STRUCTURE_TYPE_SEMAPHORE_GET_FD_INFO_KHR };
    get.semaphore = s;
    get.handleType = VK_EXTERNAL_SEMAPHORE_HANDLE_TYPE_OPAQUE_FD_BIT;
    return vkGetSemaphoreFdKHR(s_dev, &get, &fd) == VK_SUCCESS && fd >= 0;
}
#endif
}  // namespace

bool Compositor_Start()
{
    if (s_started) return true;
    if (!Window_Handle() && !Window_Create(g_config.windowWidth, g_config.windowHeight, g_config.fullscreen)) return false;
    if (!CreateDevice())
    {
        LOG_ERROR("compositor: the game's pictures can't be shown on this computer");
        return false;
    }
    std::thread(DrawThread).detach();
    s_started = true;
    return true;
}

bool Compositor_Started() { return s_started; }

int Compositor_Present(const RaFrame* f)
{
    if (!f || f->struct_size < offsetof(RaFrame, pitch) + sizeof(f->pitch)) return RA_ERR_ARGS;
    if (!s_started) return RA_ERR_UNSUPPORTED;
    if (!f->width || !f->height || f->width > 16384 || f->height > 16384) return RA_ERR_ARGS;
    switch (f->kind)
    {
    case RA_FRAME_CPU_BGRA8:
    {
        if (!f->pixels || f->pitch < f->width * 4) return RA_ERR_ARGS;
        {
            std::lock_guard g(s_frameLock);
            const size_t row = (size_t)f->width * 4;
            s_newest.pixels.resize(row * f->height);
            const uint8_t* src = (const uint8_t*)f->pixels;
            if (f->pitch == row) std::memcpy(s_newest.pixels.data(), src, row * f->height);
            else
                for (uint32_t y = 0; y < f->height; y++) std::memcpy(s_newest.pixels.data() + row * y, src + (size_t)f->pitch * y, row);
            s_newest.w = f->width, s_newest.h = f->height, s_newest.aspect = f->aspect, s_newest.gpu = false;
            s_newest.handleType = 0;
            s_newest.seq++;
        }
        s_wake.notify_one();
        return RA_OK;
    }
    case RA_FRAME_VULKAN_EXPORTED: return PresentExported(f);
    // Direct3D frames exist only on Windows
    case RA_FRAME_D3D11_NT:
    case RA_FRAME_D3D12_FENCED: return RA_ERR_UNSUPPORTED;
    default: return RA_ERR_ARGS;
    }
}

uint64_t Compositor_FramesShown() { return s_shown; }
bool Compositor_AdapterLuid(uint8_t*) { return false; }   // (LUIDs are Windows')

#ifdef __ANDROID__
// RaHost.frame_targets (family.h revision 4): the family's images made here. On the family's
// rendering thread; the drawing thread keeps drawing meanwhile (creating Vulkan objects needs no
// lock; the swap of the current set is under s_frameLock, and the old set is freed by the drawing
// thread once its drawings that could use it are done)
int Compositor_FrameTargets(const RaFrameTargetRequest* request, RaFrameTargets* out)
{
    if (!s_started || !s_canProvide) return RA_ERR_UNSUPPORTED;
    if (request->image_count == 0) return RA_OK;   // ("would you?")
    const uint32_t w = request->width, h = request->height, n = request->image_count;
    if (!w || !h || w > 16384 || h > 16384 || n > RA_FRAME_TARGETS_MAX) return RA_ERR_ARGS;
    // the formats an AHardwareBuffer has and this compositor can copy from
    uint32_t ahbFormat = 0;
    if (request->vk_format == VK_FORMAT_A2B10G10R10_UNORM_PACK32) ahbFormat = AHARDWAREBUFFER_FORMAT_R10G10B10A2_UNORM;
    else if (request->vk_format == VK_FORMAT_R8G8B8A8_UNORM) ahbFormat = AHARDWAREBUFFER_FORMAT_R8G8B8A8_UNORM;
    else
    {
        LOG_WARN("compositor: no images of format {} for the family", request->vk_format);
        return RA_ERR_UNSUPPORTED;
    }
    std::lock_guard pl(s_provideLock);
    Provided p;
    p.count = n;
    p.format = (VkFormat)request->vk_format;
    bool ok = true;
    for (uint32_t i = 0; i < n && ok; i++) ok = MakeProvidedImage(p, i, w, h, ahbFormat, request->vk_usage);
    ok = ok && MakeSharedTimeline(p.fence, p.fenceFd) && MakeSharedTimeline(p.release, p.releaseFd);
    if (!ok)
    {
        LOG_ERROR("compositor: could not make {} {}x{} images for the family", n, w, h);
        FreeProvided(p);   // (never used by a drawing)
        return RA_ERR_FAILED;
    }
    p.generation = ++s_providedSets;
    {
        std::lock_guard l(s_frameLock);
        if (s_provided.generation) s_retired.push_back(s_provided);
        s_provided = p;
    }
    out->handle_type = RA_HANDLE_AHARDWAREBUFFER;
    out->image_count = n;
    for (uint32_t i = 0; i < n; i++) out->images[i] = p.buffers[i];
    out->fence_handle = (void*)(intptr_t)p.fenceFd;
    out->release_fence_handle = (void*)(intptr_t)p.releaseFd;
    out->generation = p.generation;
    LOG_INFO("compositor: {} {}x{} images (AHardwareBuffer, format {}) made for the family, set {}", n, w, h, request->vk_format,
             p.generation);
    return RA_OK;
}
#else
// (Linux: the family makes and exports its own images)
int Compositor_FrameTargets(const RaFrameTargetRequest*, RaFrameTargets*) { return RA_ERR_UNSUPPORTED; }
#endif

#endif
