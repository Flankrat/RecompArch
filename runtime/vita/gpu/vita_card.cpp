// SPDX-License-Identifier: GPL-3.0-or-later
// The renderer of vita_card.h. One scene is one hand-over to the card: picture there, all draws, picture back.
//
// Vertices are read here, by the processor, and go over as floats: the console's formats don't all exist on every card, and a place outside the program's
// memory is found before it does harm. What the settings' numbers mean: VitaSDK's public gxm.h.
// Vulkan is loaded while running (no library to link); its functions and numbers: Khronos' Vulkan-Headers.
//
// Assumed: a scene begins with what lies in its picture; depth begins with the surface's background depth and is thrown away at the end unless the program
// forces it to be kept; without a depth surface it begins with 1; clockwise is as the player sees it; the region clip is exact to the pixel (the
// console's works by tiles, says gxm.h; how it rounds isn't known here).
//
// Several samples a pixel (sceGxmCreateRenderTarget's multisampleMode, with a surface that takes their average: SCE_GXM_COLOR_SURFACE_SCALE_MSAA_DOWNSCALE):
// the draws go into an image with that many samples, whose average the card puts into the picture at the end. Such an image can't be filled from memory, so
// what was in the picture before is laid out first, with a triangle over all of it. Assumed: a fragment program runs once a pixel, and the samples lie where
// Vulkan's standard has them. A card that can't do two (only one and four are promised) takes four.
#include "vita_card.h"

#if defined(__has_include) && __has_include(<vulkan/vulkan.h>)
#define VK_NO_PROTOTYPES
#include <vulkan/vulkan.h>

#include <algorithm>
#include <array>
#include <bit>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <functional>
#include <map>
#include <set>
#include <utility>

#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#else
#include <dlfcn.h>
#endif

#include "vita_known.h"
#include "vita_shader.h"

namespace vita
{
namespace
{
using G = VitaGraphics;
#define VITA_VULKAN(F) \
    F(DestroyInstance) F(EnumeratePhysicalDevices) F(GetPhysicalDeviceProperties) F(GetPhysicalDeviceQueueFamilyProperties) F(GetPhysicalDeviceMemoryProperties) \
    F(GetPhysicalDeviceFormatProperties) F(CreateDevice) F(DestroyDevice) F(GetDeviceQueue) F(CreateCommandPool) F(DestroyCommandPool) F(AllocateCommandBuffers) \
    F(BeginCommandBuffer) F(EndCommandBuffer) F(ResetCommandPool) F(QueueSubmit) F(CreateFence) F(DestroyFence) F(WaitForFences) F(ResetFences) F(CreateBuffer) \
    F(DestroyBuffer) F(GetBufferMemoryRequirements) F(AllocateMemory) F(FreeMemory) F(BindBufferMemory) F(MapMemory) F(CreateImage) F(DestroyImage) \
    F(GetImageMemoryRequirements) F(BindImageMemory) F(CreateImageView) F(DestroyImageView) F(CreateShaderModule) F(DestroyShaderModule) \
    F(CreateDescriptorSetLayout) F(DestroyDescriptorSetLayout) F(CreatePipelineLayout) F(DestroyPipelineLayout) F(CreateDescriptorPool) F(DestroyDescriptorPool) \
    F(ResetDescriptorPool) F(AllocateDescriptorSets) F(UpdateDescriptorSets) F(CreateRenderPass) F(DestroyRenderPass) F(CreateFramebuffer) F(DestroyFramebuffer) \
    F(CreateGraphicsPipelines) F(DestroyPipeline) F(CmdPipelineBarrier) F(CmdCopyBufferToImage) F(CmdCopyImageToBuffer) F(CmdBeginRenderPass) F(CmdEndRenderPass) \
    F(CmdBindPipeline) F(CmdBindDescriptorSets) F(CmdBindVertexBuffers) F(CmdBindIndexBuffer) F(CmdSetViewport) F(CmdSetScissor) F(CmdPushConstants) \
    F(CmdDrawIndexed) F(DeviceWaitIdle) F(CreateSampler) F(DestroySampler)

constexpr VkDeviceSize kUniforms = 65536;               // of one program, as far as a card must let it see

template <class T> void Key(std::string& key, const T& value) { key.append(reinterpret_cast<const char*>(&value), sizeof value); }
// Puts something behind what is in `data`, at a place the card can take any of it from (256 bytes: the most any card asks of buffer offsets). Where it lies
uint32_t Put(std::vector<uint8_t>& data, const void* what, size_t length)
{
    const size_t at = (data.size() + 255) & ~size_t(255);
    data.resize(at + length);
    if (length) std::memcpy(data.data() + at, what, length);
    return (uint32_t)at;
}

float FromHalf(uint16_t h)
{
    const int e = h >> 10 & 31, m = h & 1023;
    const float size = e == 31 ? (m ? NAN : INFINITY) : e ? std::ldexp((float)(m + 1024), e - 25) : std::ldexp((float)m, -24);
    return h & 0x8000 ? -size : size;
}
// One component of a vertex: SceGxmAttributeFormat. Sizes in bytes; 0: not known here
constexpr uint32_t kSizes[11] = {1, 1, 2, 2, 1, 1, 2, 2, 2, 4, 0};
float Component(const uint8_t* at, uint32_t format)
{
    uint8_t b = at[0];
    uint16_t w = 0;
    float f = 0;
    if (kSizes[format] >= 2) std::memcpy(&w, at, 2);
    if (kSizes[format] == 4) std::memcpy(&f, at, 4);
    switch (format)
    {
    case 0: return b;
    case 1: return (int8_t)b;
    case 2: return w;
    case 3: return (int16_t)w;
    case 4: return (float)b / 255;
    case 5: return std::max((float)(int8_t)b / 127, -1.0f);
    case 6: return (float)w / 65535;
    case 7: return std::max((float)(int16_t)w / 32767, -1.0f);
    case 8: return FromHalf(w);
    default: return f;
    }
}
struct Fixed            // what a pipeline is made for
{
    VkShaderModule vertex, fragment;
    uint32_t attributes, cull, depthOrder, depthWrite, blends, blend, mask;             // (no gap at the end: this is a key, byte by byte)
    uint32_t corners;                                                                   // of one piece: 3 a triangle, 2 a line, 1 a point
    uint32_t stencil[7];                                                                // order; fail, depth fail, pass; masks for comparing and writing; the value
    uint32_t samples;
};
static_assert(sizeof(Fixed) == 2 * sizeof(VkShaderModule) + 16 * 4);
struct Ready            // a draw as it goes over
{
    VkPipeline pipeline;
    VkRect2D clip;
    float place[8];
    uint32_t vertices, indices, uniforms[2], count, instances;     // where they begin in the shared memory
    uint32_t textures;                                              // a bit for each texture the fragment program samples
    int32_t texture[kTextures];                                     // which of the scene's textures that is
};
// A texture as the card has it, made from its four words (VitaSDK's SceGxmTexture)
struct Texel
{
    uint32_t width, height, line, data;                             // line: texels from one line to the next
    uint32_t form, letters, bytes;                                  // SceGxmTextureBaseFormat >> 24, its swizzle's number, of one texel
    bool asItIs;                                                    // eight-bit colors: the card reads them as they lie. Else Unfold makes them so
    uint32_t palette;                                               // where it is, or 0
    VkFormat format;
    VkComponentMapping order;
    VkFilter magnify, minify;
    VkSamplerAddressMode u, v;
};
constexpr uint32_t kGray = 0x00, kFour = 0x02, kOneFive = 0x04, kFiveSix = 0x05, kTwo = 0x07, kEight = 0x0C, kPalette = 0x95, kThree = 0x98;
// What the four words say, or why the card can't have it yet. Only what the console's own sceGxmTextureInit* make of a linear texture
std::string ReadTexture(const uint32_t* w, Texel& t)
{
    const uint32_t type = w[1] >> 29, strided = type == 6;
    if (type != 3 && !strided) return "a texture that isn't in lines (swizzled, tiled or a cube)";
    t.form = (w[0] >> 31) << 7 | (w[1] >> 24 & 31), t.letters = w[3] >> 28 & 7;
    switch (t.form)
    {
    case kGray: case kPalette: t.bytes = 1; break;
    case kFour: case kOneFive: case kFiveSix: case kTwo: t.bytes = 2; break;
    case kThree: t.bytes = 3; break;
    case kEight: t.bytes = 4; break;
    default: return "a texture of this form";
    }
    // (letters that name only one or two components: what the others are isn't in the public header)
    if ((t.form == kGray && !t.letters) || (t.form == kTwo && (!t.letters || t.letters > 5)) || ((t.form == kFiveSix || t.form == kThree) && t.letters > 1)) return "a texture with this order of components";
    t.asItIs = t.form == kEight, t.palette = t.form == kPalette ? (w[3] & 0x3FFFFFF) << 6 : 0;
    if (w[0] >> 27 & 3) return "a texture with gamma";
    if (!(w[3] >> 31)) return "a texture of another normalize mode";
    t.width = (w[1] >> 12 & 0xFFF) + 1, t.height = (w[1] & 0xFFF) + 1, t.data = w[2] & ~3u;
    if (strided)
    {
        t.line = ((w[0] >> 9 & 7) | (w[0] >> 17 & 0x3FF) << 3 | (w[0] >> 1 & 3) << 13) + 1;       // (in words of four bytes)
        if (4 * t.line % t.bytes) return "a texture whose lines end inside a texel";
        t.line = 4 * t.line / t.bytes;
    }
    else
    {
        if (w[0] >> 17 & 15) return "a texture with mipmaps";
        // A line goes on to the next multiple of 8 texels: so vita2d lays its textures out (MIT; vita2d_texture.c at 7b59ed1), and SDL
        t.line = (t.width + 7) & ~7u;
    }
    if (t.line < t.width) return "a texture whose lines are shorter than it is wide";
    // Its four eight-bit parts in memory are, from the lowest byte up, the swizzle's letters read from the right (gxm.h: ABGR = red in the lowest byte)
    static constexpr const char* kOrders[8] = {"ABGR", "ARGB", "RGBA", "BGRA", "1BGR", "1RGB", "RGB1", "BGR1"};
    const char* const order = kOrders[t.asItIs || t.palette ? t.letters : 0];           // (a palette holds eight-bit colors in one of these orders)
    static constexpr VkComponentSwizzle kByte[4] = {VK_COMPONENT_SWIZZLE_R, VK_COMPONENT_SWIZZLE_G, VK_COMPONENT_SWIZZLE_B, VK_COMPONENT_SWIZZLE_A};
    VkComponentSwizzle parts[4];
    for (int c = 0; c < 4; c++)             // red, green, blue, alpha: where each lies
    {
        const char* const at = std::strchr(order, "RGBA"[c]);
        parts[c] = at ? kByte[3 - (at - order)] : VK_COMPONENT_SWIZZLE_ONE;
    }
    t.format = VK_FORMAT_R8G8B8A8_UNORM, t.order = {parts[0], parts[1], parts[2], parts[3]};
    const uint32_t magnify = w[0] >> 12 & 3, minify = strided ? magnify : w[0] >> 10 & 3;
    if (magnify > 1 || minify > 1) return "a texture filtered by mipmaps";
    t.magnify = magnify ? VK_FILTER_LINEAR : VK_FILTER_NEAREST, t.minify = minify ? VK_FILTER_LINEAR : VK_FILTER_NEAREST;
    static constexpr VkSamplerAddressMode kModes[3] = {VK_SAMPLER_ADDRESS_MODE_REPEAT, VK_SAMPLER_ADDRESS_MODE_MIRRORED_REPEAT, VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE};
    const uint32_t u = w[0] >> 6 & 7, v = w[0] >> 3 & 7;
    if (u > 2 || v > 2) return "a texture with this way of addressing";
    t.u = kModes[u], t.v = kModes[v];
    return "";
}
// The texels of any other form as eight-bit colors, red in the lowest byte (of a palette: as its words are). In 16 and 24 bits the swizzle's letters
// name the components from the highest bit down, as gxm.h's names of whole formats do (U5U5U5U1_RGBA: alpha is the lowest bit)
void Unfold(const Texel& t, const uint8_t* from, const uint8_t* palette, std::vector<uint32_t>& out)
{
    out.resize((size_t)t.width * t.height);
    const auto wide = [](uint32_t v, uint32_t most) { return (v * 255 + most / 2) / most; };
    const auto color = [](uint32_t r, uint32_t g, uint32_t b, uint32_t a) { return r | g << 8 | b << 16 | a << 24; };
    static constexpr const char* kOne[8] = {"", "000R", "111R", "RRRR", "0RRR", "1RRR", "R000", "R111"};
    static constexpr const char* kPair[6] = {"", "00GR", "GRRR", "RGGG", "GRGR", "00RG"};
    static constexpr const char* kAll[8] = {"ABGR", "ARGB", "RGBA", "BGRA", "1BGR", "1RGB", "RGB1", "BGR1"};
    // of a whole texel: which value each of alpha, blue, green, red takes (in this order, as the letters stand)
    const auto by = [&](const char* letters, uint32_t r, uint32_t g)
    {
        uint32_t c[4];
        for (int i = 0; i < 4; i++) c[i] = letters[i] == 'R' ? r : letters[i] == 'G' ? g : letters[i] == '1' ? 255 : 0;
        return color(c[3], c[2], c[1], c[0]);
    };
    for (uint32_t y = 0; y < t.height; y++)
    {
        const uint8_t* at = from + (size_t)y * t.line * t.bytes;
        uint32_t* to = out.data() + (size_t)y * t.width;
        for (uint32_t x = 0; x < t.width; x++, at += t.bytes)
        {
            const uint32_t v = t.bytes == 1 ? at[0] : at[0] | (uint32_t)at[1] << 8 | (t.bytes == 3 ? (uint32_t)at[2] << 16 : 0);
            switch (t.form)
            {
            case kGray: to[x] = by(kOne[t.letters], v, 0); break;
            case kTwo: to[x] = by(kPair[t.letters], v & 255, v >> 8); break;
            case kPalette: std::memcpy(&to[x], palette + 4 * v, 4); break;
            case kThree: to[x] = t.letters ? color(v >> 16, v >> 8 & 255, v & 255, 255) : v | 0xFF000000; break;
            case kFiveSix:
            {
                const uint32_t high = wide(v >> 11, 31), middle = wide(v >> 5 & 63, 63), low = wide(v & 31, 31);
                to[x] = t.letters ? color(high, middle, low, 255) : color(low, middle, high, 255);
                break;
            }
            default:
            {
                // four pieces from the highest bit down; with five bits the lone bit is alpha's, at whichever end that stands
                const char* const letters = kAll[t.letters];
                const bool alphaFirst = letters[0] == 'A' || letters[0] == '1';
                uint32_t part[4], shift = 16, c[4] = {0, 0, 0, 255};
                for (int i = 0; i < 4; i++)
                {
                    const uint32_t bits = t.form == kFour ? 4 : i == (alphaFirst ? 0 : 3) ? 1 : 5;
                    shift -= bits;
                    part[i] = wide(v >> shift & ((1u << bits) - 1), (1u << bits) - 1);
                    if (letters[i] != '1') c[std::strchr("RGBA", letters[i]) - "RGBA"] = part[i];
                }
                to[x] = color(c[0], c[1], c[2], c[3]);
            }
            }
        }
    }
}
// A sum over bytes that notices any change: whether a texture is still what the card has
uint64_t Sum(const uint8_t* at, size_t length)
{
    uint64_t h = length * 0x9E3779B97F4A7C15ull;
    for (; length >= 8; at += 8, length -= 8)
    {
        uint64_t w;
        std::memcpy(&w, at, 8);
        h = (h ^ w) * 0xD6E8FEB86659FD93ull;
        h ^= h >> 32;
    }
    for (; length; at++, length--) h = (h ^ *at) * 0x100000001B3ull;
    return h ^ h >> 29;
}
}   // namespace

struct VitaCard::Inside
{
#define VITA_DECLARE(name) PFN_vk##name vk##name = nullptr;
    VITA_VULKAN(VITA_DECLARE)
#undef VITA_DECLARE
    struct Picture { VkImage image = VK_NULL_HANDLE; VkDeviceMemory memory = VK_NULL_HANDLE; VkImageView view = VK_NULL_HANDLE; };
    VkInstance instance = VK_NULL_HANDLE;
    VkPhysicalDevice card = VK_NULL_HANDLE;
    VkPhysicalDeviceProperties properties{};
    VkPhysicalDeviceMemoryProperties memories{};
    VkDevice device = VK_NULL_HANDLE;
    VkQueue queue = VK_NULL_HANDLE;
    VkCommandPool commands = VK_NULL_HANDLE;
    VkCommandBuffer list = VK_NULL_HANDLE;
    VkFence done = VK_NULL_HANDLE;
    VkDescriptorSetLayout setLayout = VK_NULL_HANDLE;
    VkPipelineLayout layout = VK_NULL_HANDLE;
    VkDescriptorPool sets = VK_NULL_HANDLE;
    VkFormat depthFormat = VK_FORMAT_UNDEFINED;
    // One piece of memory both sides see, for all that goes over and comes back
    VkBuffer shared = VK_NULL_HANDLE;
    VkDeviceMemory sharedMemory = VK_NULL_HANDLE;
    uint8_t* bytes = nullptr;
    VkDeviceSize size = 0;
    std::map<std::pair<VkFormat, uint32_t>, VkRenderPass> passes;   // by the picture's form and samples a pixel, 1, 2 or 4
    VkDescriptorSetLayout textureLayout = VK_NULL_HANDLE;            // set 1: the fragment program's textures
    struct Translated { VkShaderModule module = VK_NULL_HANDLE; uint32_t textures = 0; };
    std::map<std::string, Translated> shaders;                      // by what is in the program. Null: it can't be had
    std::map<const KnownShader*, VkShaderModule> known;
    // Textures the card has, by their four words and a sum over their texels: a program draws with the same ones in every scene. Those nobody
    // used for a while go
    struct Sampled { Picture picture; VkSampler sampler = VK_NULL_HANDLE; uint32_t at = 0, line = 0, width = 0, height = 0; bool fresh = true; uint64_t used = 0; bool whole = false; };     // whole: the picture that lies at the beginning of the shared memory
    static constexpr uint64_t kKeptFor = 120;                       // scenes
    // With several samples a pixel: `many` is drawn into, `color` gets the average, `before` is what the picture was
    struct Target { Picture color, depth, many; Sampled before; VkFramebuffer frame = VK_NULL_HANDLE; };
    std::map<std::string, Sampled> kept;
    uint64_t scene = 0;
    std::vector<Sampled*> sampled;                                  // this scene's
    std::map<std::string, int32_t> sampledBy;                       // by its four words
    VkDescriptorPool texturePool = VK_NULL_HANDLE;
    // Samplers are shared by their settings (two filters, two address modes: at most 2 x 2 x 3 x 3 = 36), kept until Stop:
    // so a scene never asks for more than maxSamplerAllocationCount (4000 or so), however many textures it has
    std::map<std::array<uint32_t, 4>, VkSampler> samplers;
    // Each texture is its own image with its own piece of memory, and vkAllocateMemory past maxMemoryAllocationCount is undefined (no error has to come back).
    // So a scene has at most this many; the other half of the allowance stays for pictures, targets and the shared buffer
    static constexpr uint32_t kTexturesInScene = 1024;
    VkSampleCountFlags Samples() const { return properties.limits.framebufferColorSampleCounts & properties.limits.framebufferDepthSampleCounts & properties.limits.framebufferStencilSampleCounts; }
    uint32_t TexturesInScene() const { return std::min<uint32_t>(kTexturesInScene, properties.limits.maxMemoryAllocationCount / 2); }
    std::map<std::string, VkPipeline> pipelines;
    std::map<std::array<uint32_t, 4>, Target> targets;              // by form, size and samples
    std::set<std::string> told;
    std::function<void(const std::string&)>* missing = nullptr;

    void Missing(const std::string& what)
    {
        if (told.insert(what).second && *missing) (*missing)(what);
    }
    bool Fine(VkResult r, const char* what)
    {
        if (r != VK_SUCCESS) Missing(std::string("Vulkan: ") + what + " failed");
        return r == VK_SUCCESS;
    }
    uint32_t MemoryKind(uint32_t allowed, VkMemoryPropertyFlags wanted) const
    {
        for (uint32_t k = 0; k < memories.memoryTypeCount; k++)
            if (allowed >> k & 1 && (memories.memoryTypes[k].propertyFlags & wanted) == wanted) return k;
        return ~0u;
    }
    bool Room(VkDeviceSize wanted);
    bool Make(Picture& p, VkFormat format, uint32_t width, uint32_t height, VkImageUsageFlags usage, VkImageAspectFlags aspect, VkComponentMapping order = {}, uint32_t samples = 1);
    void Drop(Picture& p);
    void Drop(Target& t) { vkDestroyFramebuffer(device, t.frame, nullptr), Drop(t.color), Drop(t.depth), Drop(t.many), Drop(t.before.picture); }
    VkSampler SamplerFor(VkFilter magnify, VkFilter minify, VkSamplerAddressMode u, VkSamplerAddressMode v);
    int32_t Texture(const VitaMemory& memory, const uint32_t* words, std::vector<uint8_t>& data);
    void DropTextures();
    VkRenderPass Pass(VkFormat color, uint32_t samples);
    Target* TargetFor(VkFormat format, uint32_t width, uint32_t height, uint32_t samples);
    bool LayOut(Target& target, VkRenderPass pass, uint32_t samples, std::vector<uint8_t>& data, Ready& ready);
    VkShaderModule Known(const KnownShader& k);
    Translated Shader(const VitaMemory& memory, uint32_t at, const std::vector<ShaderAttribute>& attributes);
    std::span<const uint8_t> FileOf(const VitaMemory& memory, uint32_t at);
    static constexpr uint64_t kMostBytes = 512ull << 20;            // of the card's memory for textures
    bool MoreRoom(uint64_t bytes);
    VkPipeline Pipeline(const Fixed& f, VkRenderPass pass);
    void Move(VkImage image, VkImageAspectFlags aspect, VkImageLayout from, VkImageLayout to);
    bool Prepare(const VitaMemory& memory, const G& g, const G::Draw& d, VkRenderPass pass, uint32_t samples, uint32_t width, uint32_t height, std::vector<uint8_t>& data, Ready& ready);
    void Stop();
};

VitaCard::VitaCard() : m(std::make_unique<Inside>()) { m->missing = &missing; }
VitaCard::~VitaCard() { m->Stop(); }

bool VitaCard::Start(std::string& what)
{
    Inside& v = *m;
    if (v.device) return what = v.properties.deviceName, true;
#ifdef _WIN32
    const HMODULE library = LoadLibraryA("vulkan-1.dll");
    const auto get = library ? reinterpret_cast<PFN_vkGetInstanceProcAddr>(reinterpret_cast<void*>(GetProcAddress(library, "vkGetInstanceProcAddr"))) : nullptr;
#else
    void* library = dlopen("libvulkan.so.1", RTLD_NOW | RTLD_LOCAL);
    const auto get = library ? reinterpret_cast<PFN_vkGetInstanceProcAddr>(dlsym(library, "vkGetInstanceProcAddr")) : nullptr;
#endif
    if (!get) return what = "Vulkan isn't installed", false;
    const auto create = reinterpret_cast<PFN_vkCreateInstance>(get(nullptr, "vkCreateInstance"));
    VkApplicationInfo app{VK_STRUCTURE_TYPE_APPLICATION_INFO};
    app.pApplicationName = "RecompArch", app.apiVersion = VK_API_VERSION_1_1;
    VkInstanceCreateInfo i{VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO};
    i.pApplicationInfo = &app;
    if (!create || create(&i, nullptr, &v.instance) != VK_SUCCESS) return v.instance = VK_NULL_HANDLE, what = "Vulkan doesn't start", false;
    bool all = true;
#define VITA_GET(name) all = (v.vk##name = reinterpret_cast<PFN_vk##name>(get(v.instance, "vk" #name))) != nullptr && all;
    VITA_VULKAN(VITA_GET)
#undef VITA_GET
    if (!all) return what = "Vulkan lacks functions", false;
    // The strongest one that can draw
    VkPhysicalDevice cards[16];
    uint32_t count = 16, family = 0;
    if (v.vkEnumeratePhysicalDevices(v.instance, &count, cards) < 0) count = 0;
    int best = -1;
    for (uint32_t k = 0; k < count; k++)
    {
        VkPhysicalDeviceProperties p;
        v.vkGetPhysicalDeviceProperties(cards[k], &p);
        VkQueueFamilyProperties families[16];
        uint32_t n = 16, f = 0;
        v.vkGetPhysicalDeviceQueueFamilyProperties(cards[k], &n, families);
        while (f < n && !(families[f].queueFlags & VK_QUEUE_GRAPHICS_BIT)) f++;
        const int worth = p.deviceType == VK_PHYSICAL_DEVICE_TYPE_DISCRETE_GPU ? 3 : p.deviceType == VK_PHYSICAL_DEVICE_TYPE_INTEGRATED_GPU ? 2 : p.deviceType == VK_PHYSICAL_DEVICE_TYPE_VIRTUAL_GPU ? 1 : 0;
        if (f < n && worth > best) best = worth, v.card = cards[k], v.properties = p, family = f;
    }
    if (best < 0) return what = "no graphics card with Vulkan", false;
    v.vkGetPhysicalDeviceMemoryProperties(v.card, &v.memories);
    const float one = 1;
    VkDeviceQueueCreateInfo q{VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO};
    q.queueFamilyIndex = family, q.queueCount = 1, q.pQueuePriorities = &one;
    VkDeviceCreateInfo d{VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO};
    d.queueCreateInfoCount = 1, d.pQueueCreateInfos = &q;
    if (v.vkCreateDevice(v.card, &d, nullptr, &v.device) != VK_SUCCESS) return v.device = VK_NULL_HANDLE, what = "the graphics card doesn't start", false;
    v.vkGetDeviceQueue(v.device, family, 0, &v.queue);
    VkCommandPoolCreateInfo p{VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO};
    p.queueFamilyIndex = family;
    v.vkCreateCommandPool(v.device, &p, nullptr, &v.commands);
    VkCommandBufferAllocateInfo a{VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO};
    a.commandPool = v.commands, a.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY, a.commandBufferCount = 1;
    if (v.commands) v.vkAllocateCommandBuffers(v.device, &a, &v.list);
    const VkFenceCreateInfo f{VK_STRUCTURE_TYPE_FENCE_CREATE_INFO};
    v.vkCreateFence(v.device, &f, nullptr, &v.done);
    // The two default uniform buffers; where each draw's lie is said at the draw
    VkDescriptorSetLayoutBinding b[2]{};
    for (uint32_t k = 0; k < 2; k++) b[k] = {k, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER_DYNAMIC, 1, (VkShaderStageFlags)(k ? VK_SHADER_STAGE_FRAGMENT_BIT : VK_SHADER_STAGE_VERTEX_BIT), nullptr};
    VkDescriptorSetLayoutCreateInfo s{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO};
    s.bindingCount = 2, s.pBindings = b;
    v.vkCreateDescriptorSetLayout(v.device, &s, nullptr, &v.setLayout);
    // The fragment program's sixteen textures, each an image with its sampler; a draw writes only those its program samples
    VkDescriptorSetLayoutBinding t[kTextures]{};
    for (uint32_t k = 0; k < kTextures; k++) t[k] = {k, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1, VK_SHADER_STAGE_FRAGMENT_BIT, nullptr};
    s.bindingCount = kTextures, s.pBindings = t;
    v.vkCreateDescriptorSetLayout(v.device, &s, nullptr, &v.textureLayout);
    const VkPushConstantRange push{VK_SHADER_STAGE_VERTEX_BIT, 0, 32};
    const VkDescriptorSetLayout both[2] = {v.setLayout, v.textureLayout};
    VkPipelineLayoutCreateInfo l{VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO};
    l.setLayoutCount = 2, l.pSetLayouts = both, l.pushConstantRangeCount = 1, l.pPushConstantRanges = &push;
    if (v.setLayout && v.textureLayout) v.vkCreatePipelineLayout(v.device, &l, nullptr, &v.layout);
    const VkDescriptorPoolSize sizes{VK_DESCRIPTOR_TYPE_STORAGE_BUFFER_DYNAMIC, 2};
    VkDescriptorPoolCreateInfo o{VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO};
    o.maxSets = 1, o.poolSizeCount = 1, o.pPoolSizes = &sizes;
    v.vkCreateDescriptorPool(v.device, &o, nullptr, &v.sets);
    VkFormatProperties deep;
    v.vkGetPhysicalDeviceFormatProperties(v.card, VK_FORMAT_D32_SFLOAT_S8_UINT, &deep);        // (every card has this one or the other)
    v.depthFormat = deep.optimalTilingFeatures & VK_FORMAT_FEATURE_DEPTH_STENCIL_ATTACHMENT_BIT ? VK_FORMAT_D32_SFLOAT_S8_UINT : VK_FORMAT_D24_UNORM_S8_UINT;
    what = v.properties.deviceName;
    if (v.list && v.done && v.layout && v.sets) return true;
    return what = "the graphics card doesn't start", v.Stop(), false;
}

void VitaCard::Inside::Stop()
{
    if (device)
    {
        vkDeviceWaitIdle(device);
        DropTextures();
        for (auto& [k, s] : kept) Drop(s.picture);
        for (auto& [k, s] : known) vkDestroyShaderModule(device, s, nullptr);
        for (auto& [k, s] : samplers) vkDestroySampler(device, s, nullptr);
        for (auto& [k, p] : pipelines) vkDestroyPipeline(device, p, nullptr);
        for (auto& [k, p] : shaders) vkDestroyShaderModule(device, p.module, nullptr);
        vkDestroyDescriptorSetLayout(device, textureLayout, nullptr);
        for (auto& [k, t] : targets) Drop(t);
        for (auto& [k, p] : passes) vkDestroyRenderPass(device, p, nullptr);
        vkDestroyBuffer(device, shared, nullptr), vkFreeMemory(device, sharedMemory, nullptr);
        vkDestroyDescriptorPool(device, sets, nullptr), vkDestroyPipelineLayout(device, layout, nullptr), vkDestroyDescriptorSetLayout(device, setLayout, nullptr);
        vkDestroyFence(device, done, nullptr), vkDestroyCommandPool(device, commands, nullptr);
        vkDestroyDevice(device, nullptr);
    }
    if (instance && vkDestroyInstance) vkDestroyInstance(instance, nullptr);
    kept.clear(), known.clear(), pipelines.clear(), shaders.clear(), targets.clear(), passes.clear(), samplers.clear();
    device = VK_NULL_HANDLE, instance = VK_NULL_HANDLE, shared = VK_NULL_HANDLE, textureLayout = VK_NULL_HANDLE, size = 0;
}
bool VitaCard::Inside::Room(VkDeviceSize wanted)
{
    if (wanted <= size) return true;
    vkDestroyBuffer(device, shared, nullptr), vkFreeMemory(device, sharedMemory, nullptr);
    shared = VK_NULL_HANDLE, sharedMemory = VK_NULL_HANDLE, size = 0;
    wanted = std::max<VkDeviceSize>(wanted + wanted / 2, 8 << 20);
    VkBufferCreateInfo b{VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO};
    b.size = wanted;
    b.usage = VK_BUFFER_USAGE_TRANSFER_SRC_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT | VK_BUFFER_USAGE_STORAGE_BUFFER_BIT | VK_BUFFER_USAGE_VERTEX_BUFFER_BIT | VK_BUFFER_USAGE_INDEX_BUFFER_BIT;
    if (!Fine(vkCreateBuffer(device, &b, nullptr, &shared), "making a buffer")) return false;
    VkMemoryRequirements needs;
    vkGetBufferMemoryRequirements(device, shared, &needs);
    VkMemoryAllocateInfo a{VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO};
    a.allocationSize = needs.size;
    // (the processor reads the picture back: much faster from memory it has a cache for)
    constexpr VkMemoryPropertyFlags kBase = VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT;
    a.memoryTypeIndex = MemoryKind(needs.memoryTypeBits, kBase | VK_MEMORY_PROPERTY_HOST_CACHED_BIT);
    if (a.memoryTypeIndex == ~0u) a.memoryTypeIndex = MemoryKind(needs.memoryTypeBits, kBase);
    void* to = nullptr;
    if (!Fine(vkAllocateMemory(device, &a, nullptr, &sharedMemory), "getting memory") || !Fine(vkBindBufferMemory(device, shared, sharedMemory, 0), "giving memory")
        || !Fine(vkMapMemory(device, sharedMemory, 0, VK_WHOLE_SIZE, 0, &to), "opening memory")) return false;
    bytes = static_cast<uint8_t*>(to), size = wanted;
    return true;
}
void VitaCard::Inside::Drop(Picture& p)
{
    vkDestroyImageView(device, p.view, nullptr), vkDestroyImage(device, p.image, nullptr), vkFreeMemory(device, p.memory, nullptr);
    p = {};
}
// One texture of this scene: made once for its four words, its texels put behind `data` for the scene's first copy. Its number, or -1: somebody was told why not
int32_t VitaCard::Inside::Texture(const VitaMemory& memory, const uint32_t* words, std::vector<uint8_t>& data)
{
    std::string key;
    for (int k = 0; k < 4; k++) Key(key, words[k]);
    if (const auto it = sampledBy.find(key); it != sampledBy.end()) return it->second;
    if (sampled.size() >= TexturesInScene()) return Missing("this many textures in one scene"), -1;
    Texel t;
    if (const std::string why = ReadTexture(words, t); !why.empty()) return Missing(why), -1;
    if (std::max(t.width, t.height) > properties.limits.maxImageDimension2D) return Missing("a texture of this size"), -1;
    const uint64_t span = t.bytes * ((uint64_t)t.line * (t.height - 1) + t.width);         // (in 64 bits, as for the picture)
    const void* const texels = span <= 0xFFFFFFFF ? memory.At(t.data, (uint32_t)span) : nullptr;
    const void* const palette = t.palette ? memory.At(t.palette, 1024) : nullptr;
    if (!texels || (t.palette && !palette)) return Missing("a texture outside the program's memory"), -1;
    if (data.size() + 4 * (uint64_t)t.line * t.height > 1u << 30) return Missing("this many textures at once"), -1;
    // Does the card have it already, just as it is now?
    std::string whole = key;
    Key(whole, Sum(static_cast<const uint8_t*>(texels), (size_t)span));
    if (palette) Key(whole, Sum(static_cast<const uint8_t*>(palette), 1024));
    if (const auto it = kept.find(whole); it != kept.end())
    {
        it->second.used = scene;
        sampled.push_back(&it->second);
        return sampledBy[key] = (int32_t)sampled.size() - 1;
    }
    if (!MoreRoom(4ull * t.width * t.height)) return Missing("this many textures in one scene"), -1;
    Sampled s;
    s.used = scene;
    s.width = t.width, s.height = t.height, s.line = t.asItIs ? t.line : t.width;
    if (!Make(s.picture, t.format, t.width, t.height, VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT, VK_IMAGE_ASPECT_COLOR_BIT, t.order)) return Drop(s.picture), -1;
    // Its sampler: the one with the same settings, made the first time they are asked for.
    // (Our hand-made shaders sample at a level of detail of 0, where the card always magnifies: minFilter counts for the known shaders only)
    if (!(s.sampler = SamplerFor(t.magnify, t.minify, t.u, t.v))) return Drop(s.picture), -1;
    if (t.asItIs) s.at = Put(data, texels, (size_t)span);
    else
    {
        std::vector<uint32_t> plain;
        Unfold(t, static_cast<const uint8_t*>(texels), static_cast<const uint8_t*>(palette), plain);
        s.at = Put(data, plain.data(), 4 * plain.size());
    }
    sampled.push_back(&(kept[whole] = s));
    return sampledBy[key] = (int32_t)sampled.size() - 1;
}
VkSampler VitaCard::Inside::SamplerFor(VkFilter magnify, VkFilter minify, VkSamplerAddressMode u, VkSamplerAddressMode v)
{
    VkSampler& sampler = samplers[{(uint32_t)magnify, (uint32_t)minify, (uint32_t)u, (uint32_t)v}];
    if (sampler) return sampler;
    VkSamplerCreateInfo i{VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO};
    i.magFilter = magnify, i.minFilter = minify, i.mipmapMode = VK_SAMPLER_MIPMAP_MODE_NEAREST;
    i.addressModeU = u, i.addressModeV = v, i.addressModeW = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
    i.maxLod = 0;                               // (one level only)
    if (!Fine(vkCreateSampler(device, &i, nullptr, &sampler), "making a sampler")) sampler = VK_NULL_HANDLE;
    return sampler;
}
// A place for one more texture among those kept: those that weren't used for the longest time go, until it fits. False: this scene uses them all, and there are
// too many. (Too many bytes are no reason to refuse one: the card says itself when it has no more)
bool VitaCard::Inside::MoreRoom(uint64_t bytes)
{
    for (const auto& [key, s] : kept) bytes += 4ull * s.width * s.height;
    while (kept.size() >= TexturesInScene() || bytes > kMostBytes)
    {
        const auto oldest = std::min_element(kept.begin(), kept.end(), [](const auto& a, const auto& b) { return a.second.used < b.second.used; });
        if (oldest == kept.end() || oldest->second.used == scene) return kept.size() < TexturesInScene();
        bytes -= 4ull * oldest->second.width * oldest->second.height;
        Drop(oldest->second.picture);
        kept.erase(oldest);
    }
    return true;
}
void VitaCard::Inside::DropTextures()
{
    // (the samplers stay: shared, dropped in Stop)
    for (auto it = kept.begin(); it != kept.end();)
        if (it->second.used + kKeptFor >= scene && !it->second.fresh) ++it;             // (fresh still: its scene was never drawn, so the card never got it)
        else Drop(it->second.picture), it = kept.erase(it);
    scene++;
    vkDestroyDescriptorPool(device, texturePool, nullptr);
    sampled.clear(), sampledBy.clear(), texturePool = VK_NULL_HANDLE;
}
bool VitaCard::Inside::Make(Picture& p, VkFormat format, uint32_t width, uint32_t height, VkImageUsageFlags usage, VkImageAspectFlags aspect, VkComponentMapping order, uint32_t samples)
{
    VkImageCreateInfo i{VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO};
    i.imageType = VK_IMAGE_TYPE_2D, i.format = format, i.extent = {width, height, 1}, i.mipLevels = i.arrayLayers = 1;
    i.samples = (VkSampleCountFlagBits)samples, i.tiling = VK_IMAGE_TILING_OPTIMAL, i.usage = usage, i.initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;
    if (!Fine(vkCreateImage(device, &i, nullptr, &p.image), "making a picture")) return false;
    VkMemoryRequirements needs;
    vkGetImageMemoryRequirements(device, p.image, &needs);
    VkMemoryAllocateInfo a{VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO};
    a.allocationSize = needs.size;
    a.memoryTypeIndex = MemoryKind(needs.memoryTypeBits, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT);
    if (a.memoryTypeIndex == ~0u) a.memoryTypeIndex = MemoryKind(needs.memoryTypeBits, 0);
    if (!Fine(vkAllocateMemory(device, &a, nullptr, &p.memory), "getting memory") || !Fine(vkBindImageMemory(device, p.image, p.memory, 0), "giving memory")) return false;
    VkImageViewCreateInfo w{VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO};
    w.image = p.image, w.viewType = VK_IMAGE_VIEW_TYPE_2D, w.format = format, w.components = order, w.subresourceRange = {aspect, 0, 1, 0, 1};
    return Fine(vkCreateImageView(device, &w, nullptr, &p.view), "looking at a picture");
}
VkRenderPass VitaCard::Inside::Pass(VkFormat color, uint32_t samples)
{
    VkRenderPass& pass = passes[{color, samples}];
    if (pass) return pass;
    VkAttachmentDescription a[3]{};
    a[0].format = color, a[0].loadOp = VK_ATTACHMENT_LOAD_OP_LOAD, a[0].storeOp = VK_ATTACHMENT_STORE_OP_STORE;
    a[0].stencilLoadOp = VK_ATTACHMENT_LOAD_OP_DONT_CARE, a[0].stencilStoreOp = VK_ATTACHMENT_STORE_OP_DONT_CARE;
    a[0].initialLayout = a[0].finalLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
    a[1].format = depthFormat, a[1].loadOp = a[1].stencilLoadOp = VK_ATTACHMENT_LOAD_OP_CLEAR, a[1].storeOp = a[1].stencilStoreOp = VK_ATTACHMENT_STORE_OP_DONT_CARE;
    a[1].initialLayout = VK_IMAGE_LAYOUT_UNDEFINED, a[1].finalLayout = VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL;
    a[0].samples = a[1].samples = (VkSampleCountFlagBits)samples;
    // Several samples a pixel: they begin with nothing (LayOut's triangle fills them) and are thrown away; their average goes into the picture, the third one
    a[2] = a[0];
    a[2].samples = VK_SAMPLE_COUNT_1_BIT, a[2].loadOp = VK_ATTACHMENT_LOAD_OP_DONT_CARE;
    if (samples > 1) a[0].loadOp = VK_ATTACHMENT_LOAD_OP_DONT_CARE, a[0].storeOp = VK_ATTACHMENT_STORE_OP_DONT_CARE, a[0].initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;
    const VkAttachmentReference to{0, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL}, deep{1, VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL}, average{2, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL};
    VkSubpassDescription s{};
    s.colorAttachmentCount = 1, s.pColorAttachments = &to, s.pDepthStencilAttachment = &deep;
    if (samples > 1) s.pResolveAttachments = &average;
    // (the picture's own way there and back is in Move; this one is for the depth, which the scene before may still be using)
    VkSubpassDependency before{};
    before.srcSubpass = VK_SUBPASS_EXTERNAL;
    before.srcStageMask = before.dstStageMask = VK_PIPELINE_STAGE_EARLY_FRAGMENT_TESTS_BIT | VK_PIPELINE_STAGE_LATE_FRAGMENT_TESTS_BIT;
    before.srcAccessMask = VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT, before.dstAccessMask = VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_READ_BIT | VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT;
    VkRenderPassCreateInfo i{VK_STRUCTURE_TYPE_RENDER_PASS_CREATE_INFO};
    i.attachmentCount = samples > 1 ? 3 : 2, i.pAttachments = a, i.subpassCount = 1, i.pSubpasses = &s, i.dependencyCount = 1, i.pDependencies = &before;
    if (!Fine(vkCreateRenderPass(device, &i, nullptr, &pass), "describing the surfaces")) pass = VK_NULL_HANDLE;
    return pass;
}
VitaCard::Inside::Target* VitaCard::Inside::TargetFor(VkFormat format, uint32_t width, uint32_t height, uint32_t samples)
{
    const std::array<uint32_t, 4> key{(uint32_t)format, width, height, samples};
    Target& t = targets[key];
    if (t.frame) return &t;
    const VkRenderPass pass = Pass(format, samples);
    bool fine = pass && Make(t.color, format, width, height, VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT, VK_IMAGE_ASPECT_COLOR_BIT)
                && Make(t.depth, depthFormat, width, height, VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT, VK_IMAGE_ASPECT_DEPTH_BIT | VK_IMAGE_ASPECT_STENCIL_BIT, {}, samples);
    if (fine && samples > 1)
    {
        t.before.width = t.before.line = width, t.before.height = height, t.before.whole = true;
        fine = Make(t.many, format, width, height, VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT, VK_IMAGE_ASPECT_COLOR_BIT, {}, samples)
               && Make(t.before.picture, format, width, height, VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT, VK_IMAGE_ASPECT_COLOR_BIT)
               && (t.before.sampler = SamplerFor(VK_FILTER_NEAREST, VK_FILTER_NEAREST, VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE, VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE));
    }
    if (fine)
    {
        const VkImageView views[3] = {samples > 1 ? t.many.view : t.color.view, t.depth.view, t.color.view};
        VkFramebufferCreateInfo i{VK_STRUCTURE_TYPE_FRAMEBUFFER_CREATE_INFO};
        i.renderPass = pass, i.attachmentCount = samples > 1 ? 3 : 2, i.pAttachments = views, i.width = width, i.height = height, i.layers = 1;
        fine = Fine(vkCreateFramebuffer(device, &i, nullptr, &t.frame), "bringing the surfaces together");
    }
    if (fine) return &t;
    Drop(t);
    targets.erase(key);
    return nullptr;
}
// The first draw of a scene with several samples a pixel: every sample gets what its pixel was before
bool VitaCard::Inside::LayOut(Target& target, VkRenderPass pass, uint32_t samples, std::vector<uint8_t>& data, Ready& ready)
{
    Fixed f{};
    f.vertex = Known(PlainTexture(false)), f.fragment = Known(PlainTexture(true));
    if (!f.vertex || !f.fragment) return false;
    f.attributes = 2, f.corners = 3, f.depthOrder = VK_COMPARE_OP_ALWAYS, f.mask = 15, f.stencil[0] = VK_COMPARE_OP_ALWAYS, f.samples = samples;
    if (!(ready.pipeline = Pipeline(f, pass))) return false;
    // One triangle twice as wide and high as the picture, already in Vulkan's places; the shader's matrix changes nothing
    static constexpr float kCorners[3][8] = {{-1, -1, 0, 1, 0, 0, 0, 0}, {3, -1, 0, 1, 2, 0, 0, 0}, {-1, 3, 0, 1, 0, 2, 0, 0}};
    static constexpr float kSame[4][4] = {{1, 0, 0, 0}, {0, 1, 0, 0}, {0, 0, 1, 0}, {0, 0, 0, 1}};
    static constexpr uint32_t kOrder[3] = {0, 1, 2};
    ready.vertices = Put(data, kCorners, sizeof kCorners), ready.indices = Put(data, kOrder, sizeof kOrder), ready.uniforms[0] = ready.uniforms[1] = Put(data, kSame, sizeof kSame);
    ready.count = 3, ready.instances = 1;
    ready.clip = {{}, {target.before.width, target.before.height}};
    std::fill(ready.place, ready.place + 8, 0.0f);
    std::fill(ready.place, ready.place + 4, 1.0f);
    std::fill(ready.texture, ready.texture + kTextures, -1);
    ready.textures = 1, ready.texture[0] = (int32_t)sampled.size();
    target.before.fresh = true;
    sampled.push_back(&target.before);
    return true;
}
VkShaderModule VitaCard::Inside::Known(const KnownShader& k)
{
    VkShaderModule& module = known[&k];
    VkShaderModuleCreateInfo i{VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO};
    i.codeSize = k.spirv.size_bytes(), i.pCode = k.spirv.data();
    if (!module && !Fine(vkCreateShaderModule(device, &i, nullptr, &module), "taking a shader")) module = VK_NULL_HANDLE;
    return module;
}
std::span<const uint8_t> VitaCard::Inside::FileOf(const VitaMemory& memory, uint32_t at)
{
    const uint32_t length = memory.Read<uint32_t>(at + 8);
    const uint8_t* const program = length < 1u << 24 ? static_cast<const uint8_t*>(memory.At(at, length)) : nullptr;
    return program ? std::span<const uint8_t>(program, length) : std::span<const uint8_t>{};
}
VitaCard::Inside::Translated VitaCard::Inside::Shader(const VitaMemory& memory, uint32_t at, const std::vector<ShaderAttribute>& attributes)
{
    const std::span<const uint8_t> file = FileOf(memory, at);
    const uint8_t* const program = file.data();
    const uint32_t length = (uint32_t)file.size();
    if (!program) return Missing("a shader outside the program's memory"), Translated{};
    if (const KnownShader* const k = FindKnownShader(file)) return {Known(*k), k->textures};
    std::string key(reinterpret_cast<const char*>(program), length);
    for (const ShaderAttribute& a : attributes) Key(key, a);
    const auto [place, fresh] = shaders.try_emplace(std::move(key), Translated{});
    if (!fresh) return place->second;
    std::vector<uint32_t> spirv;
    std::string why;
    if (!TranslateShader({program, length}, attributes, spirv, why, &place->second.textures)) return Missing("a shader with " + why), Translated{};
    // For checking the translator with spirv-val: RECOMP_VITA_SPIRV names a folder that gets each translated program, named by what it was made from
    if (const char* const folder = std::getenv("RECOMP_VITA_SPIRV"); folder && *folder)
    {
        char name[24];
        std::snprintf(name, sizeof name, "/%016llx.spv", (unsigned long long)std::hash<std::string>{}(place->first));
        if (FILE* const f = std::fopen((folder + std::string(name)).c_str(), "wb")) std::fwrite(spirv.data(), 4, spirv.size(), f), std::fclose(f);
    }
    VkShaderModuleCreateInfo i{VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO};
    i.codeSize = 4 * spirv.size(), i.pCode = spirv.data();
    if (!Fine(vkCreateShaderModule(device, &i, nullptr, &place->second.module), "taking a shader")) place->second = {};
    return place->second;
}
VkPipeline VitaCard::Inside::Pipeline(const Fixed& f, VkRenderPass pass)
{
    std::string key;
    Key(key, f), Key(key, pass);
    VkPipeline& pipeline = pipelines[key];
    if (pipeline) return pipeline;
    static constexpr VkBlendFactor kFactors[16] = {VK_BLEND_FACTOR_ZERO, VK_BLEND_FACTOR_ONE, VK_BLEND_FACTOR_SRC_COLOR, VK_BLEND_FACTOR_ONE_MINUS_SRC_COLOR, VK_BLEND_FACTOR_SRC_ALPHA, VK_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA,
                                                   VK_BLEND_FACTOR_DST_COLOR, VK_BLEND_FACTOR_ONE_MINUS_DST_COLOR, VK_BLEND_FACTOR_DST_ALPHA, VK_BLEND_FACTOR_ONE_MINUS_DST_ALPHA, VK_BLEND_FACTOR_SRC_ALPHA_SATURATE};
    static constexpr VkBlendOp kHow[8] = {VK_BLEND_OP_ADD, VK_BLEND_OP_ADD, VK_BLEND_OP_SUBTRACT, VK_BLEND_OP_REVERSE_SUBTRACT, VK_BLEND_OP_MIN, VK_BLEND_OP_MAX};
    VkPipelineColorBlendAttachmentState b{};
    b.colorWriteMask = (f.mask >> 1 & 7) | (f.mask & 1) << 3;          // (alpha is the lowest bit there and the highest here)
    if (f.blends)
    {
        // Without a function the program's color goes in as it is: times one, and nothing added
        const uint32_t color = f.blend >> 8 & 15, alpha = f.blend >> 12 & 15;
        b.blendEnable = VK_TRUE;
        b.colorBlendOp = kHow[color & 7], b.alphaBlendOp = kHow[alpha & 7];
        b.srcColorBlendFactor = color ? kFactors[f.blend >> 16 & 15] : VK_BLEND_FACTOR_ONE, b.dstColorBlendFactor = color ? kFactors[f.blend >> 20 & 15] : VK_BLEND_FACTOR_ZERO;
        b.srcAlphaBlendFactor = alpha ? kFactors[f.blend >> 24 & 15] : VK_BLEND_FACTOR_ONE, b.dstAlphaBlendFactor = alpha ? kFactors[f.blend >> 28 & 15] : VK_BLEND_FACTOR_ZERO;
    }
    VkPipelineColorBlendStateCreateInfo blend{VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO};
    blend.attachmentCount = 1, blend.pAttachments = &b;
    VkPipelineShaderStageCreateInfo stages[2]{};
    for (uint32_t k = 0; k < 2; k++)
        stages[k].sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, stages[k].stage = k ? VK_SHADER_STAGE_FRAGMENT_BIT : VK_SHADER_STAGE_VERTEX_BIT, stages[k].module = k ? f.fragment : f.vertex, stages[k].pName = "main";
    const VkVertexInputBindingDescription binding{0, 16 * f.attributes, VK_VERTEX_INPUT_RATE_VERTEX};
    VkVertexInputAttributeDescription inputs[16];
    for (uint32_t k = 0; k < 16; k++) inputs[k] = {k, 0, VK_FORMAT_R32G32B32A32_SFLOAT, 16 * k};
    VkPipelineVertexInputStateCreateInfo i{VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO};
    i.vertexBindingDescriptionCount = f.attributes ? 1 : 0, i.pVertexBindingDescriptions = &binding, i.vertexAttributeDescriptionCount = f.attributes, i.pVertexAttributeDescriptions = inputs;
    VkPipelineInputAssemblyStateCreateInfo a{VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO};
    a.topology = f.corners == 1 ? VK_PRIMITIVE_TOPOLOGY_POINT_LIST : f.corners == 2 ? VK_PRIMITIVE_TOPOLOGY_LINE_LIST : VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST;
    VkPipelineViewportStateCreateInfo w{VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO};
    w.viewportCount = w.scissorCount = 1;
    VkPipelineRasterizationStateCreateInfo r{VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO};
    r.polygonMode = VK_POLYGON_MODE_FILL, r.lineWidth = 1, r.frontFace = VK_FRONT_FACE_COUNTER_CLOCKWISE;
    r.cullMode = f.cull == 1 ? VK_CULL_MODE_BACK_BIT : f.cull == 2 ? VK_CULL_MODE_FRONT_BIT : VK_CULL_MODE_NONE;       // (1: clockwise ones, 2: the others)
    VkPipelineMultisampleStateCreateInfo s{VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO};
    s.rasterizationSamples = (VkSampleCountFlagBits)f.samples;
    VkPipelineDepthStencilStateCreateInfo d{VK_STRUCTURE_TYPE_PIPELINE_DEPTH_STENCIL_STATE_CREATE_INFO};
    static_assert(VK_COMPARE_OP_LESS == 1 && VK_COMPARE_OP_EQUAL == 2 && VK_COMPARE_OP_LESS_OR_EQUAL == 3 && VK_COMPARE_OP_GREATER == 4 && VK_COMPARE_OP_NOT_EQUAL == 5 && VK_COMPARE_OP_GREATER_OR_EQUAL == 6 && VK_COMPARE_OP_ALWAYS == 7);
    d.depthTestEnable = VK_TRUE, d.depthWriteEnable = f.depthWrite, d.depthCompareOp = (VkCompareOp)f.depthOrder;       // (the same numbers)
    static_assert(VK_STENCIL_OP_KEEP == 0 && VK_STENCIL_OP_ZERO == 1 && VK_STENCIL_OP_REPLACE == 2 && VK_STENCIL_OP_INCREMENT_AND_CLAMP == 3 && VK_STENCIL_OP_DECREMENT_AND_CLAMP == 4 && VK_STENCIL_OP_INVERT == 5 && VK_STENCIL_OP_INCREMENT_AND_WRAP == 6 && VK_STENCIL_OP_DECREMENT_AND_WRAP == 7);
    d.stencilTestEnable = VK_TRUE;
    d.front = {(VkStencilOp)f.stencil[1], (VkStencilOp)f.stencil[3], (VkStencilOp)f.stencil[2], (VkCompareOp)f.stencil[0], f.stencil[4], f.stencil[5], f.stencil[6]};     // (the same numbers too)
    d.back = d.front;
    const VkDynamicState dynamic[] = {VK_DYNAMIC_STATE_VIEWPORT, VK_DYNAMIC_STATE_SCISSOR};
    VkPipelineDynamicStateCreateInfo y{VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO};
    y.dynamicStateCount = 2, y.pDynamicStates = dynamic;
    VkGraphicsPipelineCreateInfo g{VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO};
    g.stageCount = 2, g.pStages = stages, g.pVertexInputState = &i, g.pInputAssemblyState = &a, g.pViewportState = &w, g.pRasterizationState = &r;
    g.pMultisampleState = &s, g.pDepthStencilState = &d, g.pColorBlendState = &blend, g.pDynamicState = &y, g.layout = layout, g.renderPass = pass;
    if (!Fine(vkCreateGraphicsPipelines(device, VK_NULL_HANDLE, 1, &g, nullptr, &pipeline), "putting shaders together")) pipeline = VK_NULL_HANDLE;
    return pipeline;
}
void VitaCard::Inside::Move(VkImage image, VkImageAspectFlags aspect, VkImageLayout from, VkImageLayout to)
{
    VkImageMemoryBarrier b{VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER};
    b.srcAccessMask = VK_ACCESS_MEMORY_WRITE_BIT, b.dstAccessMask = VK_ACCESS_MEMORY_READ_BIT | VK_ACCESS_MEMORY_WRITE_BIT;
    b.oldLayout = from, b.newLayout = to, b.srcQueueFamilyIndex = b.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    b.image = image, b.subresourceRange = {aspect, 0, 1, 0, 1};
    vkCmdPipelineBarrier(list, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, 0, 0, nullptr, 0, nullptr, 1, &b);
}

// Everything a draw needs, put behind what is in `data` already. False: it is left out, and somebody was told why
bool VitaCard::Inside::Prepare(const VitaMemory& memory, const G& g, const G::Draw& d, VkRenderPass pass, uint32_t samples, uint32_t width, uint32_t height, std::vector<uint8_t>& data, Ready& ready)
{
    const auto no = [this](const char* what) { return Missing(what), false; };
    const G::State& s = d.state;
    const G::Program *vertex = g.FindProgram(s.program[0]), *fragment = g.FindProgram(s.program[1]);
    if (!vertex || !fragment) return no("a draw whose programs were thrown away before its turn");
    if (fragment->maskOnly) return no("a draw into the mask");
    if (fragment->output > 1) return no("a color of this form");
    if (d.shape > 0x10000000) return no("a triangle's edges");
    const uint32_t many = d.shape == 0x04000000 ? 2 : d.shape == 0x08000000 ? 1 : 3;
    if (many == 3 && (s.polygons[0] || (s.twoSided && s.polygons[1]))) return no("triangles that aren't filled");
    if (many < 3 && s.lineWidth[0] > 1) Missing("lines and points wider than a pixel (drawn as one)");
    if (many < 3 && (FindKnownShader(FileOf(memory, vertex->code)) == nullptr)) return no("lines and points with a shader of the program's own");
    if (s.viewportOff || s.wBuffer) return no("places that are on the screen already, and depth by w");
    if (s.depthBias[0][0] || s.depthBias[0][1]) return no("pushed depth");
    if (s.stencil[0].func & ~0x0E000000u || s.stencil[0].fail > 7 || s.stencil[0].depthFail > 7 || s.stencil[0].pass > 7) return no("this way of using the stencil");
    if (s.twoSided) return no("two sides drawn in two ways");
    if (s.clip[0] != 0 && s.clip[0] != 0x80000000) return no("a clip that keeps the outside or nothing");
    if (s.clip[0] && (s.clip[1] > s.clip[3] || s.clip[2] > s.clip[4])) return no("a clip turned round");
    const uint32_t blendOf = fragment->blend;
    if (fragment->blends && ((blendOf >> 8 & 15) > 5 || (blendOf >> 12 & 15) > 5 || (blendOf >> 16 & 15) > 10 || (blendOf >> 20 & 15) > 10 || (blendOf >> 24 & 15) > 10 || (blendOf >> 28) > 10)) return no("this way of blending");

    // The triangles, each corner by its number, all of them as single triangles
    std::vector<uint32_t> numbers(d.count), corners;
    const uint8_t* const from = static_cast<const uint8_t*>(memory.At(d.indices, d.count * (d.indexFormat ? 4 : 2)));
    if (!from) return no("indices outside the program's memory");
    for (uint32_t k = 0; k < d.count; k++)
    {
        uint16_t w = 0;
        if (d.indexFormat) std::memcpy(&numbers[k], from + 4 * (size_t)k, 4);
        else std::memcpy(&w, from + 2 * (size_t)k, 2), numbers[k] = w;
    }
    if (d.shape == 0 || many < 3) corners.assign(numbers.begin(), numbers.end() - d.count % many);
    else
        for (uint32_t k = 2; k < d.count; k++)
        {
            const bool fan = d.shape == 0x10000000, odd = !fan && k & 1;        // (every second one of a strip runs the other way round)
            corners.insert(corners.end(), {fan ? numbers[0] : numbers[k - (odd ? 1 : 2)], fan ? numbers[k - 1] : numbers[k - (odd ? 2 : 1)], numbers[k]});
        }
    if (corners.empty()) return false;
    const auto [low, high] = std::minmax_element(corners.begin(), corners.end());
    const uint32_t first = *low;
    const uint64_t count = (uint64_t)*high - first + 1, attributes = vertex->attributes.size() / 2;
    if (count * std::max<uint64_t>(attributes, 1) > 1u << 24 || data.size() > 1u << 30) return no("this many vertices at once");

    // Each vertex's attributes, as floats
    std::vector<ShaderAttribute> places(attributes);
    // (our own version of a known shader has its inputs in the order of their registers, whatever order the program names them in)
    const KnownShader *const knownVertex = FindKnownShader(FileOf(memory, vertex->code)), *const knownFragment = FindKnownShader(FileOf(memory, fragment->code));
    if (!knownVertex != !knownFragment || (knownFragment && knownFragment->takes & ~knownVertex->gives)) return no("a known shader together with one of the program's own");
    if (knownVertex && (attributes < knownVertex->inputs || attributes > 8)) return no("a known shader without all its attributes");
    std::vector<uint32_t> order(attributes);
    for (uint32_t a = 0; a < attributes; a++) order[a] = a;
    if (knownVertex) std::stable_sort(order.begin(), order.end(), [&](uint32_t a, uint32_t b) { return vertex->attributes[2 * a + 1] >> 16 < vertex->attributes[2 * b + 1] >> 16; });
    std::vector<float> values(4 * count * attributes, 0.0f);
    for (uint32_t a = 0; a < attributes; a++)
    {
        const uint32_t which = order[a];
        if (knownVertex && a < knownVertex->inputs && vertex->attributes[2 * which + 1] >> 16 != 4 * a) return no("a known shader without all its attributes");
        const uint32_t where = vertex->attributes[2 * which], what = vertex->attributes[2 * which + 1], format = what & 0xFF, many = what >> 8 & 0xFF, bytes = kSizes[format];
        const uint32_t stream = where & 0xFFFF, stride = vertex->streams[stream] & 0xFFFF;
        if (!bytes) return no("vertices without a type");
        if (vertex->streams[stream] >> 16 > 1) return no("vertices counted by instances");
        places[a] = {what >> 16, many};
        const uint64_t base = (uint64_t)s.streams[stream] + (where >> 16) + ((uint64_t)first + d.firstVertex) * stride, length = (count - 1) * stride + many * bytes;
        if (base + length > 0xFFFFFFFF || !memory.Has((uint32_t)base, (uint32_t)length)) return no("vertices outside the program's memory");
        const uint8_t* const at = memory.Base() + base;
        for (uint64_t n = 0; n < count; n++)
            for (uint32_t c = 0; c < many; c++) values[4 * (n * attributes + a) + c] = Component(at + n * stride + c * bytes, format);
    }
    for (uint32_t& c : corners) c -= first;

    Fixed f{};
    const Translated vertexIs = Shader(memory, vertex->code, places), fragmentIs = Shader(memory, fragment->code, {});
    f.vertex = vertexIs.module, f.fragment = fragmentIs.module;
    if (!f.vertex || !f.fragment) return false;
    // The textures the fragment program samples: those the program set with sceGxmSetFragmentTexture, as the draw was made
    ready.textures = fragmentIs.textures;
    for (uint32_t n = 0; n < kTextures; n++)
        if (ready.texture[n] = -1; ready.textures >> n & 1 && (ready.texture[n] = Texture(memory, s.textures[1][n], data)) < 0) return false;
    f.attributes = (uint32_t)attributes, f.corners = many, f.samples = samples;
    // (without a surface for it every place passes, as with depth)
    const auto& stencil = s.stencil[0];
    const uint32_t how[7] = {stencil.func >> 25, stencil.fail, stencil.depthFail, stencil.pass, stencil.compare, stencil.write, s.stencilRef[0] & 0xFF};
    std::copy(how, how + 7, f.stencil);
    f.cull = s.cull, f.depthOrder = s.depthFunc[0] >> 22 & 7, f.depthWrite = !s.depthWrite[0];
    f.mask = s.fragments[0] ? 0 : fragment->blends ? fragment->blend & 15 : 15;
    f.blends = fragment->blends && fragment->blend & 0xFF00, f.blend = fragment->blend;
    if (!(ready.pipeline = Pipeline(f, pass))) return false;

    const auto put = [&data](const void* what, size_t length) { return Put(data, what, length); };
    if (4 * std::max(d.uniforms[0].size(), d.uniforms[1].size()) > kUniforms) return no("this many uniforms");
    // (a program whose head asks for uniforms that were never set: it sees zeros. The space behind the last one is there, see Draw)
    for (int side = 0; side < 2; side++)
    {
        std::vector<uint32_t> u = d.uniforms[side];
        u.resize(std::max<size_t>(u.size(), std::min<size_t>(memory.Read<uint32_t>((side ? fragment : vertex)->code + 100), kUniforms / 4)));
        ready.uniforms[side] = put(u.data(), 4 * u.size());
    }
    ready.vertices = put(values.data(), 4 * values.size()), ready.indices = put(corners.data(), 4 * corners.size());
    ready.count = (uint32_t)corners.size(), ready.instances = d.instances;
    // The console: screen place = viewport's place + scale * x / w, in pixels, y downwards. Vulkan's viewport is the whole picture, -1 to 1
    const float* const v = s.viewport;
    const float place[8] = {2 * v[1] / (float)width, 2 * v[3] / (float)height, v[5], 0, 2 * v[0] / (float)width - 1, 2 * v[2] / (float)height - 1, v[4], 0};
    std::copy(place, place + 8, ready.place);
    const uint32_t right = s.clip[0] ? std::min(s.clip[3], width - 1) + 1 : width, bottom = s.clip[0] ? std::min(s.clip[4], height - 1) + 1 : height;
    const uint32_t left = s.clip[0] ? std::min(s.clip[1], right) : 0, top = s.clip[0] ? std::min(s.clip[2], bottom) : 0;
    ready.clip = {{(int32_t)left, (int32_t)top}, {right - left, bottom - top}};
    return true;
}

void VitaCard::Draw(const VitaMemory& memory, const G& g, const G::Scene& scene)
{
    Inside& v = *m;
    if (!v.device) return;
    v.DropTextures();                       // (the last scene's: the card was waited for at its end)
    const uint32_t* const c = scene.colorSurface;
    if (!scene.color || !(c[2] >> 31)) return v.Missing("a scene without a picture");
    const uint32_t width = c[3] & 0xFFFF, height = c[3] >> 16, stride = c[4];
    if (c[1] != 0 && c[1] != 0x00100000) return v.Missing("a picture of this form");
    if (c[2] & 0x7FFFFFFE) return v.Missing("a picture that isn't in lines");
    uint32_t samples = 1;
    if (scene.samples && c[2] & 1) samples = scene.samples == 1 && v.Samples() & VK_SAMPLE_COUNT_2_BIT ? 2 : 4;
    else if (scene.samples) v.Missing("several samples a pixel, each kept by itself (drawn with one)");
    if (scene.depth && scene.depthSurface[0] & 6) v.Missing("depth that is kept from scene to scene");
    // (the surface's words are the program's own, copied at the scene's beginning: whatever sceGxmColorSurfaceInit checked may have been written over since)
    if (!width || !height || stride < width) return v.Missing("a picture without a size, or with lines shorter than it is wide");
    if (std::max(width, height) > v.properties.limits.maxImageDimension2D) return v.Missing("a picture of this size");
    const uint64_t span = 4 * ((uint64_t)stride * (height - 1) + width);           // (in 64 bits: a huge stride must not wrap round to a small span)
    uint8_t* const picture = span <= 0xFFFFFFFF ? static_cast<uint8_t*>(memory.At(c[0], (uint32_t)span)) : nullptr;
    if (!picture) return v.Missing("a picture outside the program's memory");
    const VkFormat format = c[1] ? VK_FORMAT_B8G8R8A8_UNORM : VK_FORMAT_R8G8B8A8_UNORM;
    Inside::Target* const target = v.TargetFor(format, width, height, samples);
    if (!target) return;

    // The picture lies at the beginning of the shared memory, everything else behind it
    const VkRenderPass pass = v.Pass(format, samples);
    std::vector<Ready> draws;
    std::vector<uint8_t> data;
    if (Ready r; samples > 1)
    {
        if (!v.LayOut(*target, pass, samples, data, r)) return;
        draws.push_back(r);
    }
    const size_t before = draws.size();
    for (const G::Draw& d : scene.draws)
        if (Ready r; v.Prepare(memory, g, d, pass, samples, width, height, data, r)) draws.push_back(r);
    if (draws.size() == before) return;
    const VkDeviceSize pixels = 4 * (VkDeviceSize)width * height, behind = (pixels + 255) & ~VkDeviceSize(255);
    if (!v.Room(behind + data.size() + kUniforms)) return;          // (each draw sees kUniforms bytes from its uniforms on)
    for (uint32_t y = 0; y < height; y++) std::memcpy(v.bytes + 4 * (size_t)width * y, picture + 4 * (size_t)stride * y, 4 * (size_t)width);
    std::memcpy(v.bytes + behind, data.data(), data.size());

    v.vkResetCommandPool(v.device, v.commands, 0);
    v.vkResetDescriptorPool(v.device, v.sets, 0);
    VkDescriptorSet set = VK_NULL_HANDLE;
    VkDescriptorSetAllocateInfo sa{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO};
    sa.descriptorPool = v.sets, sa.descriptorSetCount = 1, sa.pSetLayouts = &v.setLayout;
    if (!v.Fine(v.vkAllocateDescriptorSets(v.device, &sa, &set), "listing uniforms")) return;
    const VkDescriptorBufferInfo seen{v.shared, 0, kUniforms};
    VkWriteDescriptorSet writes[2]{};
    for (uint32_t k = 0; k < 2; k++)
        writes[k].sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, writes[k].dstSet = set, writes[k].dstBinding = k, writes[k].descriptorCount = 1, writes[k].descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER_DYNAMIC, writes[k].pBufferInfo = &seen;
    v.vkUpdateDescriptorSets(v.device, 2, writes, 0, nullptr);
    // Each draw that samples gets a list of its textures (set 1), from a pool made for this scene
    std::vector<VkDescriptorSet> textureSets(draws.size(), VK_NULL_HANDLE);
    uint32_t sampling = 0;
    for (const Ready& d : draws) sampling += d.textures != 0;
    if (sampling)
    {
        const VkDescriptorPoolSize kinds{VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, sampling * kTextures};
        VkDescriptorPoolCreateInfo o{VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO};
        o.maxSets = sampling, o.poolSizeCount = 1, o.pPoolSizes = &kinds;
        if (!v.Fine(v.vkCreateDescriptorPool(v.device, &o, nullptr, &v.texturePool), "making room for textures")) return;
        for (size_t k = 0; k < draws.size(); k++)
        {
            if (!draws[k].textures) continue;
            VkDescriptorSetAllocateInfo ta{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO};
            ta.descriptorPool = v.texturePool, ta.descriptorSetCount = 1, ta.pSetLayouts = &v.textureLayout;
            if (!v.Fine(v.vkAllocateDescriptorSets(v.device, &ta, &textureSets[k]), "listing textures")) return;
            VkDescriptorImageInfo images[kTextures]{};
            VkWriteDescriptorSet tw[kTextures]{};
            uint32_t n = 0;
            for (uint32_t t = 0; t < kTextures; t++)
            {
                if (!(draws[k].textures >> t & 1)) continue;
                const Inside::Sampled& s = *v.sampled[draws[k].texture[t]];
                images[n] = {s.sampler, s.picture.view, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL};
                tw[n].sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, tw[n].dstSet = textureSets[k], tw[n].dstBinding = t, tw[n].descriptorCount = 1;
                tw[n].descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, tw[n].pImageInfo = &images[n];
                n++;
            }
            v.vkUpdateDescriptorSets(v.device, n, tw, 0, nullptr);
        }
    }

    VkCommandBufferBeginInfo begin{VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO};
    begin.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
    v.vkBeginCommandBuffer(v.list, &begin);
    VkBufferImageCopy copy{};
    copy.imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1}, copy.imageExtent = {width, height, 1};
    if (samples > 1) v.Move(target->color.image, VK_IMAGE_ASPECT_COLOR_BIT, VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL);     // (the old picture goes up as a texture, below)
    else
    {
        v.Move(target->color.image, VK_IMAGE_ASPECT_COLOR_BIT, VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL);
        v.vkCmdCopyBufferToImage(v.list, v.shared, target->color.image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &copy);
        v.Move(target->color.image, VK_IMAGE_ASPECT_COLOR_BIT, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL);
    }
    for (Inside::Sampled* const texture : v.sampled)        // the texels of those the card doesn't have yet, line by line as they lie in the program's memory
    {
        const Inside::Sampled& s = *texture;
        if (!std::exchange(texture->fresh, false)) continue;
        VkBufferImageCopy up{};
        up.bufferOffset = s.whole ? 0 : behind + s.at, up.bufferRowLength = s.line;
        up.imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1}, up.imageExtent = {s.width, s.height, 1};
        v.Move(s.picture.image, VK_IMAGE_ASPECT_COLOR_BIT, VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL);
        v.vkCmdCopyBufferToImage(v.list, v.shared, s.picture.image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &up);
        v.Move(s.picture.image, VK_IMAGE_ASPECT_COLOR_BIT, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);
    }
    VkClearValue first[2]{};
    const float background = scene.depth ? std::bit_cast<float>(scene.depthSurface[3]) : 1.0f;       // (the program's own word: it may be no number at all)
    first[1].depthStencil = {std::isnan(background) ? 1.0f : std::clamp(background, 0.0f, 1.0f), scene.depth ? scene.depthSurface[4] & 0xFF : 0};
    VkRenderPassBeginInfo rb{VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO};
    rb.renderPass = pass, rb.framebuffer = target->frame, rb.renderArea = {{}, {width, height}}, rb.clearValueCount = 2, rb.pClearValues = first;
    v.vkCmdBeginRenderPass(v.list, &rb, VK_SUBPASS_CONTENTS_INLINE);
    const VkViewport viewport{0, 0, (float)width, (float)height, 0, 1};
    v.vkCmdSetViewport(v.list, 0, 1, &viewport);
    for (size_t k = 0; k < draws.size(); k++)
    {
        const Ready& d = draws[k];
        const uint32_t uniforms[2] = {(uint32_t)behind + d.uniforms[0], (uint32_t)behind + d.uniforms[1]};
        const VkDeviceSize vertices = behind + d.vertices;
        v.vkCmdBindPipeline(v.list, VK_PIPELINE_BIND_POINT_GRAPHICS, d.pipeline);
        v.vkCmdBindDescriptorSets(v.list, VK_PIPELINE_BIND_POINT_GRAPHICS, v.layout, 0, 1, &set, 2, uniforms);
        if (textureSets[k]) v.vkCmdBindDescriptorSets(v.list, VK_PIPELINE_BIND_POINT_GRAPHICS, v.layout, 1, 1, &textureSets[k], 0, nullptr);
        v.vkCmdPushConstants(v.list, v.layout, VK_SHADER_STAGE_VERTEX_BIT, 0, sizeof d.place, d.place);
        v.vkCmdSetScissor(v.list, 0, 1, &d.clip);
        v.vkCmdBindVertexBuffers(v.list, 0, 1, &v.shared, &vertices);
        v.vkCmdBindIndexBuffer(v.list, v.shared, behind + d.indices, VK_INDEX_TYPE_UINT32);
        v.vkCmdDrawIndexed(v.list, d.count, d.instances, 0, 0, 0);
    }
    v.vkCmdEndRenderPass(v.list);
    v.Move(target->color.image, VK_IMAGE_ASPECT_COLOR_BIT, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL);
    v.vkCmdCopyImageToBuffer(v.list, target->color.image, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, v.shared, 1, &copy);
    VkMemoryBarrier back{VK_STRUCTURE_TYPE_MEMORY_BARRIER};
    back.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT, back.dstAccessMask = VK_ACCESS_HOST_READ_BIT;
    v.vkCmdPipelineBarrier(v.list, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_HOST_BIT, 0, 1, &back, 0, nullptr, 0, nullptr);
    if (!v.Fine(v.vkEndCommandBuffer(v.list), "writing down a scene")) return;
    v.vkResetFences(v.device, 1, &v.done);
    VkSubmitInfo submit{VK_STRUCTURE_TYPE_SUBMIT_INFO};
    submit.commandBufferCount = 1, submit.pCommandBuffers = &v.list;
    if (!v.Fine(v.vkQueueSubmit(v.queue, 1, &submit, v.done), "handing over a scene")) return;
    if (!v.Fine(v.vkWaitForFences(v.device, 1, &v.done, VK_TRUE, 20'000'000'000), "drawing a scene")) return (void)v.vkDeviceWaitIdle(v.device);
    for (uint32_t y = 0; y < height; y++) std::memcpy(picture + 4 * (size_t)stride * y, v.bytes + 4 * (size_t)width * y, 4 * (size_t)width);
}
}   // namespace vita

#else       // built without Vulkan's headers
namespace vita
{
struct VitaCard::Inside {};
VitaCard::VitaCard() = default;
VitaCard::~VitaCard() = default;
bool VitaCard::Start(std::string& what) { return what = "built without Vulkan", false; }
void VitaCard::Draw(const VitaMemory&, const VitaGraphics&, const VitaGraphics::Scene&) {}
}   // namespace vita
#endif
