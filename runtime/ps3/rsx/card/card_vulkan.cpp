// SPDX-License-Identifier: GPL-3.0-or-later
// Draws what rsx_draw.cpp has gathered with Vulkan, and hands the pictures back.
//
// Pictures stay on the card (Keep) until somebody looks at them: the display, the processor's part of the RSX, or the program, which
// has to wait for a mark first. For comparing, and for targets that can't stay there, Draw brings a drawing's targets to the card and
// takes them back again: slow, and right after every single drawing.
//
// Texts become SPIR-V with glslang the way runtime/gx/native_shader.cpp does it, which has it from Dolphin (VideoCommon/Spirv.cpp,
// commit 413bd3d, Copyright 2022 Dolphin Emulator Project, GPL-2.0-or-later). The rest is ours.
//
// Vulkan is loaded while running (no library to link); its functions and numbers: Khronos' Vulkan-Headers.
#define VK_NO_PROTOTYPES
#include "card.h"

#include <vulkan/vulkan.h>

#include <SPIRV/GlslangToSpv.h>
#include <glslang/Public/ResourceLimits.h>
#include <glslang/Public/ShaderLang.h>

#include <algorithm>
#include <cmath>
#include <cstring>
#include <map>
#include <memory>

#ifdef _WIN32
#include <windows.h>
#else
#include <dlfcn.h>
#endif

namespace ps3::rsx::card
{
namespace
{
#define FUNCTIONS(F) \
    F(DestroyInstance) F(EnumeratePhysicalDevices) F(GetPhysicalDeviceProperties) F(GetPhysicalDeviceFeatures) F(GetPhysicalDeviceQueueFamilyProperties) \
    F(GetPhysicalDeviceMemoryProperties) F(GetPhysicalDeviceFormatProperties) F(EnumerateDeviceExtensionProperties) F(CreateDevice) F(DestroyDevice) \
    F(GetDeviceQueue) F(CreateCommandPool) F(DestroyCommandPool) F(AllocateCommandBuffers) F(BeginCommandBuffer) F(EndCommandBuffer) F(ResetCommandPool) \
    F(QueueSubmit) F(CreateFence) F(DestroyFence) F(WaitForFences) F(ResetFences) F(CreateBuffer) F(DestroyBuffer) F(GetBufferMemoryRequirements) \
    F(AllocateMemory) F(FreeMemory) F(BindBufferMemory) F(MapMemory) F(CreateImage) F(DestroyImage) F(GetImageMemoryRequirements) F(BindImageMemory) \
    F(CreateImageView) F(DestroyImageView) F(CreateSampler) F(DestroySampler) F(CreateShaderModule) F(DestroyShaderModule) F(CreateDescriptorSetLayout) \
    F(DestroyDescriptorSetLayout) F(CreatePipelineLayout) F(DestroyPipelineLayout) F(CreateDescriptorPool) F(DestroyDescriptorPool) F(ResetDescriptorPool) \
    F(AllocateDescriptorSets) F(UpdateDescriptorSets) F(CreateRenderPass) F(DestroyRenderPass) F(CreateFramebuffer) F(DestroyFramebuffer) \
    F(CreateGraphicsPipelines) F(DestroyPipeline) F(CmdPipelineBarrier) F(CmdCopyBufferToImage) F(CmdCopyImageToBuffer) F(CmdBeginRenderPass) F(CmdEndRenderPass) \
    F(CmdBindPipeline) F(CmdBindDescriptorSets) F(CmdBindVertexBuffers) F(CmdBindIndexBuffer) F(CmdSetViewport) F(CmdSetScissor) F(CmdSetDepthBias) \
    F(CmdSetBlendConstants) F(CmdSetStencilReference) F(CmdSetStencilCompareMask) F(CmdSetStencilWriteMask) F(CmdDrawIndexed) F(CmdClearAttachments) F(DeviceWaitIdle)
#define DECLARE(name) PFN_vk##name vk##name;
FUNCTIONS(DECLARE)
#undef DECLARE

constexpr uint32_t kTextures = 16, kDrawings = 1024; // drawings in one list, at most
struct Picture
{
    VkImage image = VK_NULL_HANDLE;
    VkDeviceMemory memory = VK_NULL_HANDLE;
    VkImageView view = VK_NULL_HANDLE;
};
struct
{
    VkInstance instance = VK_NULL_HANDLE;
    VkPhysicalDevice card = VK_NULL_HANDLE;
    VkPhysicalDeviceMemoryProperties memories;
    VkPhysicalDeviceProperties properties;
    VkPhysicalDeviceFeatures features;
    bool custom_border = false;
    VkDevice device = VK_NULL_HANDLE;
    VkQueue queue = VK_NULL_HANDLE;
    VkCommandPool commands = VK_NULL_HANDLE;
    VkCommandBuffer list = VK_NULL_HANDLE;
    VkFence done = VK_NULL_HANDLE;
    VkDescriptorSetLayout set_layout = VK_NULL_HANDLE;
    VkPipelineLayout layout = VK_NULL_HANDLE;
    VkDescriptorPool sets = VK_NULL_HANDLE;
    VkFormat deep = VK_FORMAT_UNDEFINED; // for 24 bits of depth and 8 of stencil
    // one piece of memory both sides see, for everything that goes over or comes back in a drawing
    VkBuffer shared = VK_NULL_HANDLE;
    VkDeviceMemory shared_memory = VK_NULL_HANDLE;
    uint8_t* bytes = nullptr;
    VkDeviceSize size = 0;
    std::map<std::string, VkShaderModule> programs; // by their text
    std::map<std::string, VkPipeline> pipelines;    // by everything that is fixed in them
    std::map<std::vector<uint32_t>, VkRenderPass> passes;
    std::map<std::string, VkSampler> samplers;
    std::map<std::string, Picture> textures; // by what is in them
    std::map<std::vector<uint32_t>, Picture> targets; // by size and kind, one each (Draw)
    std::map<std::vector<uint64_t>, VkFramebuffer> frames; // by the pictures in them
    bool open = false;                                // the list takes commands
    VkFramebuffer frame = VK_NULL_HANDLE;             // whose pass it is in the middle of
    VkDeviceSize used = 0;                            // of the shared memory, by this list
    uint32_t drawings = 0;                            // in this list
} v;

// After a list that failed, or whose end never came, nothing of the card's may be touched again: it may still be using it
bool s_lost = false;
bool Fine(VkResult r, const char* what)
{
    if (r == VK_SUCCESS) return true;
    Missing((std::string("Vulkan: ") + what + " failed").c_str());
    return false;
}
uint32_t MemoryKind(uint32_t allowed, VkMemoryPropertyFlags wanted)
{
    for (uint32_t k = 0; k < v.memories.memoryTypeCount; k++)
        if (allowed >> k & 1 && (v.memories.memoryTypes[k].propertyFlags & wanted) == wanted) return k;
    return ~0u;
}
bool Room(VkDeviceSize size) // in the shared memory
{
    if (size <= v.size) return true;
    if (v.shared) vkDestroyBuffer(v.device, v.shared, nullptr), vkFreeMemory(v.device, v.shared_memory, nullptr);
    v.shared = VK_NULL_HANDLE, v.shared_memory = VK_NULL_HANDLE, v.size = 0;
    size = std::max<VkDeviceSize>(size + size / 2, 16 << 20);
    VkBufferCreateInfo b{ VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO };
    b.size = size;
    b.usage = VK_BUFFER_USAGE_TRANSFER_SRC_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT | VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT | VK_BUFFER_USAGE_VERTEX_BUFFER_BIT | VK_BUFFER_USAGE_INDEX_BUFFER_BIT;
    if (!Fine(vkCreateBuffer(v.device, &b, nullptr, &v.shared), "making a buffer")) return false;
    VkMemoryRequirements needs;
    vkGetBufferMemoryRequirements(v.device, v.shared, &needs);
    VkMemoryAllocateInfo a{ VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO };
    a.allocationSize = needs.size;
    // (read back by the processor: memory it has a cache for is many times faster at that)
    constexpr VkMemoryPropertyFlags kBase = VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT;
    a.memoryTypeIndex = MemoryKind(needs.memoryTypeBits, kBase | VK_MEMORY_PROPERTY_HOST_CACHED_BIT);
    if (a.memoryTypeIndex == ~0u) a.memoryTypeIndex = MemoryKind(needs.memoryTypeBits, kBase);
    void* bytes;
    if (!Fine(vkAllocateMemory(v.device, &a, nullptr, &v.shared_memory), "getting memory")) return false;
    vkBindBufferMemory(v.device, v.shared, v.shared_memory, 0);
    if (!Fine(vkMapMemory(v.device, v.shared_memory, 0, VK_WHOLE_SIZE, 0, &bytes), "opening memory")) return false;
    v.bytes = static_cast<uint8_t*>(bytes), v.size = size;
    return true;
}
void Drop(Picture& p)
{
    if (p.view) vkDestroyImageView(v.device, p.view, nullptr);
    if (p.image) vkDestroyImage(v.device, p.image, nullptr);
    if (p.memory) vkFreeMemory(v.device, p.memory, nullptr);
    p = {};
}
bool Make(Picture& p, VkFormat format, uint32_t width, uint32_t height, uint32_t levels, VkImageUsageFlags usage, VkImageAspectFlags aspect)
{
    VkImageCreateInfo i{ VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO };
    i.imageType = VK_IMAGE_TYPE_2D, i.format = format, i.extent = { width, height, 1 }, i.mipLevels = levels, i.arrayLayers = 1;
    i.samples = VK_SAMPLE_COUNT_1_BIT, i.tiling = VK_IMAGE_TILING_OPTIMAL, i.usage = usage, i.initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;
    if (!Fine(vkCreateImage(v.device, &i, nullptr, &p.image), "making a picture")) return false;
    VkMemoryRequirements needs;
    vkGetImageMemoryRequirements(v.device, p.image, &needs);
    VkMemoryAllocateInfo a{ VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO };
    a.allocationSize = needs.size;
    a.memoryTypeIndex = MemoryKind(needs.memoryTypeBits, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT);
    if (a.memoryTypeIndex == ~0u) a.memoryTypeIndex = MemoryKind(needs.memoryTypeBits, 0);
    if (!Fine(vkAllocateMemory(v.device, &a, nullptr, &p.memory), "getting memory")) return false;
    vkBindImageMemory(v.device, p.image, p.memory, 0);
    VkImageViewCreateInfo w{ VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO };
    w.image = p.image, w.viewType = VK_IMAGE_VIEW_TYPE_2D, w.format = format, w.subresourceRange = { aspect, 0, levels, 0, 1 };
    return Fine(vkCreateImageView(v.device, &w, nullptr, &p.view), "looking at a picture");
}
VkShaderModule Program(const std::string& text, bool pixel)
{
    const auto known = v.programs.find(text);
    if (known != v.programs.end()) return known->second;
    static const bool ready = glslang::InitializeProcess();
    VkShaderModule& module = v.programs[text]; // (one that can't be made isn't tried again)
    if (!ready) return module;
    constexpr auto kRules = EShMessages(EShMsgDefault | EShMsgSpvRules | EShMsgVulkanRules);
    const EShLanguage language = pixel ? EShLangFragment : EShLangVertex;
    const char* const source = text.data();
    const int length = int(text.size());
    glslang::TShader shader(language);
    glslang::TProgram program;
    shader.setStringsWithLengths(&source, &length, 1);
    shader.setEnvTarget(glslang::EShTargetSpv, glslang::EShTargetSpv_1_0);
    if (!shader.parse(GetDefaultResources(), 450, ECoreProfile, false, true, kRules)) return Missing((std::string("a small program glslang won't take: ") + shader.getInfoLog()).c_str()), module;
    program.addShader(&shader);
    if (!program.link(kRules)) return Missing((std::string("a small program glslang won't take: ") + program.getInfoLog()).c_str()), module;
    std::vector<unsigned int> spirv;
    glslang::SpvOptions options;
    options.disableOptimizer = true, options.stripDebugInfo = true;
    glslang::GlslangToSpv(*program.getIntermediate(language), spirv, &options);
    VkShaderModuleCreateInfo m{ VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO };
    m.codeSize = spirv.size() * 4, m.pCode = spirv.data();
    if (!Fine(vkCreateShaderModule(v.device, &m, nullptr, &module), "taking a small program")) module = VK_NULL_HANDLE;
    return module;
}
VkBlendFactor Factor(uint32_t what, bool solid) // (solid: the target has no alpha and counts as 1)
{
    switch (what)
    {
    case 0: return VK_BLEND_FACTOR_ZERO;
    case 0x300: return VK_BLEND_FACTOR_SRC_COLOR;
    case 0x301: return VK_BLEND_FACTOR_ONE_MINUS_SRC_COLOR;
    case 0x302: return VK_BLEND_FACTOR_SRC_ALPHA;
    case 0x303: return VK_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA;
    case 0x304: return solid ? VK_BLEND_FACTOR_ONE : VK_BLEND_FACTOR_DST_ALPHA;
    case 0x305: return solid ? VK_BLEND_FACTOR_ZERO : VK_BLEND_FACTOR_ONE_MINUS_DST_ALPHA;
    case 0x306: return VK_BLEND_FACTOR_DST_COLOR;
    case 0x307: return VK_BLEND_FACTOR_ONE_MINUS_DST_COLOR;
    case 0x308: return solid ? VK_BLEND_FACTOR_ZERO : VK_BLEND_FACTOR_SRC_ALPHA_SATURATE;
    case 0x8001: return VK_BLEND_FACTOR_CONSTANT_COLOR;
    case 0x8002: return VK_BLEND_FACTOR_ONE_MINUS_CONSTANT_COLOR;
    case 0x8003: return VK_BLEND_FACTOR_CONSTANT_ALPHA;
    case 0x8004: return VK_BLEND_FACTOR_ONE_MINUS_CONSTANT_ALPHA;
    default: return VK_BLEND_FACTOR_ONE;
    }
}
VkBlendOp How(uint32_t what)
{
    switch (what)
    {
    case 0x8007: return VK_BLEND_OP_MIN;
    case 0x8008: return VK_BLEND_OP_MAX;
    case 0x800A: return VK_BLEND_OP_SUBTRACT;
    case 0x800B: return VK_BLEND_OP_REVERSE_SUBTRACT;
    default: return VK_BLEND_OP_ADD;
    }
}
VkStencilOp After(uint32_t what)
{
    switch (what)
    {
    case 0: return VK_STENCIL_OP_ZERO;
    case 0x150A: return VK_STENCIL_OP_INVERT;
    case 0x1E01: return VK_STENCIL_OP_REPLACE;
    case 0x1E02: return VK_STENCIL_OP_INCREMENT_AND_CLAMP;
    case 0x1E03: return VK_STENCIL_OP_DECREMENT_AND_CLAMP;
    case 0x8507: return VK_STENCIL_OP_INCREMENT_AND_WRAP;
    case 0x8508: return VK_STENCIL_OP_DECREMENT_AND_WRAP;
    default: return VK_STENCIL_OP_KEEP;
    }
}
// The tests 1 less, 2 equal, 4 greater in any mixture have the same numbers as Vulkan's
static_assert(VK_COMPARE_OP_NEVER == 0 && VK_COMPARE_OP_LESS == 1 && VK_COMPARE_OP_EQUAL == 2 && VK_COMPARE_OP_GREATER == 4 && VK_COMPARE_OP_ALWAYS == 7);

VkFormat ColourFormat(const CardDrawing& c) { return c.small ? VK_FORMAT_R5G6B5_UNORM_PACK16 : VK_FORMAT_B8G8R8A8_UNORM; }
VkRenderPass Pass(const CardDrawing& c, VkFormat depth)
{
    VkRenderPass& pass = v.passes[{ uint32_t(c.colours), c.small, uint32_t(depth) }];
    if (pass) return pass;
    VkAttachmentDescription a[5]{};
    VkAttachmentReference r[5]{};
    uint32_t count = 0;
    for (; count < uint32_t(c.colours); count++)
    {
        a[count].format = ColourFormat(c);
        a[count].initialLayout = a[count].finalLayout = r[count].layout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
    }
    if (depth)
    {
        a[count].format = depth;
        a[count].initialLayout = a[count].finalLayout = r[count].layout = VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL;
        count++;
    }
    for (uint32_t k = 0; k < count; k++)
    {
        r[k].attachment = k, a[k].samples = VK_SAMPLE_COUNT_1_BIT;
        a[k].loadOp = a[k].stencilLoadOp = VK_ATTACHMENT_LOAD_OP_LOAD, a[k].storeOp = a[k].stencilStoreOp = VK_ATTACHMENT_STORE_OP_STORE;
    }
    VkSubpassDescription s{};
    s.colorAttachmentCount = uint32_t(c.colours), s.pColorAttachments = r;
    if (depth) s.pDepthStencilAttachment = &r[count - 1];
    VkRenderPassCreateInfo i{ VK_STRUCTURE_TYPE_RENDER_PASS_CREATE_INFO };
    i.attachmentCount = count, i.pAttachments = a, i.subpassCount = 1, i.pSubpasses = &s;
    if (!Fine(vkCreateRenderPass(v.device, &i, nullptr, &pass), "describing the targets")) pass = VK_NULL_HANDLE;
    return pass;
}
template <class T> void Key(std::string& key, const T& value) { key.append(reinterpret_cast<const char*>(&value), sizeof value); }

// Cut at ends beyond 0 and 1: the card would cut at 0 and 1 by itself. So it is told to hold depths there instead, and the vertex program cuts
bool CutBeyond(const CardDrawing& c) { return !c.clamp_depth && (c.near_ < 0 || c.far_ > 1); }

VkPipeline Pipeline(const CardDrawing& c, VkShaderModule vertex, VkShaderModule pixel, VkRenderPass pass)
{
    std::string key;
    Key(key, vertex), Key(key, pixel), Key(key, pass);
    VkPipelineRasterizationStateCreateInfo r{ VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO };
    r.polygonMode = VK_POLYGON_MODE_FILL, r.lineWidth = c.shape == 2 ? c.line_width : 1;
    r.cullMode = VkCullModeFlags(c.cull_front ? VK_CULL_MODE_FRONT_BIT : VK_CULL_MODE_NONE) | VkCullModeFlags(c.cull_back ? VK_CULL_MODE_BACK_BIT : VK_CULL_MODE_NONE);
    r.frontFace = c.front_clockwise ? VK_FRONT_FACE_CLOCKWISE : VK_FRONT_FACE_COUNTER_CLOCKWISE;
    r.depthBiasEnable = c.push, r.depthClampEnable = c.clamp_depth || CutBeyond(c);
    Key(key, c.shape), Key(key, r.lineWidth), Key(key, r.cullMode), Key(key, r.frontFace), Key(key, r.depthBiasEnable), Key(key, r.depthClampEnable);
    VkPipelineDepthStencilStateCreateInfo d{ VK_STRUCTURE_TYPE_PIPELINE_DEPTH_STENCIL_STATE_CREATE_INFO };
    d.depthTestEnable = c.depth_test, d.depthWriteEnable = c.depth_write, d.depthCompareOp = VkCompareOp(c.depth_order), d.stencilTestEnable = c.stencil;
    Key(key, d.depthTestEnable), Key(key, d.depthWriteEnable), Key(key, d.depthCompareOp), Key(key, d.stencilTestEnable);
    for (int k = 0; k < 2; k++)
    {
        VkStencilOpState& s = k ? d.back : d.front;
        s.failOp = After(c.side[k].fails), s.depthFailOp = After(c.side[k].behind), s.passOp = After(c.side[k].passes), s.compareOp = VkCompareOp(c.side[k].order);
        Key(key, s.failOp), Key(key, s.depthFailOp), Key(key, s.passOp), Key(key, s.compareOp);
    }
    VkPipelineColorBlendAttachmentState b[4]{};
    for (int t = 0; t < c.colours; t++)
    {
        b[t].blendEnable = c.colour[t].blend, b[t].colorWriteMask = c.colour[t].mask; // (1 red, 2 green, 4 blue, 8 alpha here too)
        b[t].srcColorBlendFactor = Factor(c.blend_from & 0xFFFF, c.solid), b[t].dstColorBlendFactor = Factor(c.blend_to & 0xFFFF, c.solid);
        b[t].srcAlphaBlendFactor = Factor(c.blend_from >> 16, c.solid), b[t].dstAlphaBlendFactor = Factor(c.blend_to >> 16, c.solid);
        b[t].colorBlendOp = How(c.blend_how & 0xFFFF), b[t].alphaBlendOp = How(c.blend_how >> 16);
        Key(key, b[t]);
    }
    VkPipeline& pipeline = v.pipelines[key];
    if (pipeline) return pipeline;

    VkPipelineShaderStageCreateInfo stages[2]{};
    for (int k = 0; k < 2; k++)
    {
        stages[k].sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;
        stages[k].stage = k ? VK_SHADER_STAGE_FRAGMENT_BIT : VK_SHADER_STAGE_VERTEX_BIT, stages[k].module = k ? pixel : vertex, stages[k].pName = "main";
    }
    const VkVertexInputBindingDescription binding{ 0, sizeof(Four) * 16, VK_VERTEX_INPUT_RATE_VERTEX };
    VkVertexInputAttributeDescription inputs[16];
    for (uint32_t k = 0; k < 16; k++) inputs[k] = { k, 0, VK_FORMAT_R32G32B32A32_SFLOAT, uint32_t(sizeof(Four)) * k };
    VkPipelineVertexInputStateCreateInfo i{ VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO };
    i.vertexBindingDescriptionCount = 1, i.pVertexBindingDescriptions = &binding, i.vertexAttributeDescriptionCount = 16, i.pVertexAttributeDescriptions = inputs;
    VkPipelineInputAssemblyStateCreateInfo a{ VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO };
    a.topology = c.shape == 1 ? VK_PRIMITIVE_TOPOLOGY_POINT_LIST : c.shape == 2 ? VK_PRIMITIVE_TOPOLOGY_LINE_LIST : VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST;
    VkPipelineViewportStateCreateInfo w{ VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO };
    w.viewportCount = w.scissorCount = 1;
    VkPipelineMultisampleStateCreateInfo m{ VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO };
    m.rasterizationSamples = VK_SAMPLE_COUNT_1_BIT;
    VkPipelineColorBlendStateCreateInfo blend{ VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO };
    blend.attachmentCount = uint32_t(c.colours), blend.pAttachments = b;
    const VkDynamicState dynamic[] = { VK_DYNAMIC_STATE_VIEWPORT, VK_DYNAMIC_STATE_SCISSOR, VK_DYNAMIC_STATE_DEPTH_BIAS, VK_DYNAMIC_STATE_BLEND_CONSTANTS,
                                       VK_DYNAMIC_STATE_STENCIL_REFERENCE, VK_DYNAMIC_STATE_STENCIL_COMPARE_MASK, VK_DYNAMIC_STATE_STENCIL_WRITE_MASK };
    VkPipelineDynamicStateCreateInfo y{ VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO };
    y.dynamicStateCount = uint32_t(std::size(dynamic)), y.pDynamicStates = dynamic;
    VkGraphicsPipelineCreateInfo g{ VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO };
    g.stageCount = 2, g.pStages = stages, g.pVertexInputState = &i, g.pInputAssemblyState = &a, g.pViewportState = &w, g.pRasterizationState = &r;
    g.pMultisampleState = &m, g.pDepthStencilState = &d, g.pColorBlendState = &blend, g.pDynamicState = &y, g.layout = v.layout, g.renderPass = pass;
    if (!Fine(vkCreateGraphicsPipelines(v.device, VK_NULL_HANDLE, 1, &g, nullptr, &pipeline), "putting the small programs together")) pipeline = VK_NULL_HANDLE;
    return pipeline;
}
VkSamplerAddressMode Wrap(uint32_t how)
{
    switch (how)
    {
    case 1: return VK_SAMPLER_ADDRESS_MODE_REPEAT;
    case 2: return VK_SAMPLER_ADDRESS_MODE_MIRRORED_REPEAT;
    case 4: case 5: case 7: case 8: return VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_BORDER; // (from 5 on the pixel program changes the place first, card_glsl.cpp)
    default: return VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
    }
}
VkSampler Looks(const CardTexture& t)
{
    std::string key;
    Key(key, t.wrap), Key(key, t.smaller), Key(key, t.larger), Key(key, t.least), Key(key, t.most), Key(key, t.bias), Key(key, t.border);
    VkSampler& sampler = v.samplers[key];
    if (sampler) return sampler;
    const bool levels = t.smaller >= 3 && t.smaller <= 6;
    VkSamplerCreateInfo s{ VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO };
    s.magFilter = t.larger != 1 ? VK_FILTER_LINEAR : VK_FILTER_NEAREST;
    s.minFilter = t.smaller != 1 && t.smaller != 3 && t.smaller != 5 ? VK_FILTER_LINEAR : VK_FILTER_NEAREST;
    s.mipmapMode = t.smaller >= 5 && levels ? VK_SAMPLER_MIPMAP_MODE_LINEAR : VK_SAMPLER_MIPMAP_MODE_NEAREST;
    s.addressModeU = Wrap(t.wrap[0]), s.addressModeV = Wrap(t.wrap[1]), s.addressModeW = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
    s.mipLodBias = std::clamp(t.bias, -v.properties.limits.maxSamplerLodBias, v.properties.limits.maxSamplerLodBias);
    // (without smaller versions the size still decides between the two ways of looking: 0.25 is enough to be "smaller")
    s.minLod = levels ? t.least : std::min(t.least, 0.25f), s.maxLod = std::max(s.minLod, levels ? t.most : std::min(t.most, 0.25f));
    VkSamplerCustomBorderColorCreateInfoEXT border{ VK_STRUCTURE_TYPE_SAMPLER_CUSTOM_BORDER_COLOR_CREATE_INFO_EXT };
    const float grey = t.border[0] + t.border[1] + t.border[2];
    if (v.custom_border)
    {
        std::copy(t.border.begin(), t.border.end(), border.customBorderColor.float32);
        border.format = VK_FORMAT_R8G8B8A8_UNORM;
        s.pNext = &border, s.borderColor = VK_BORDER_COLOR_FLOAT_CUSTOM_EXT;
    }
    else s.borderColor = grey > 1.5f ? VK_BORDER_COLOR_FLOAT_OPAQUE_WHITE : t.border[3] > 0.5f ? VK_BORDER_COLOR_FLOAT_OPAQUE_BLACK : VK_BORDER_COLOR_FLOAT_TRANSPARENT_BLACK;
    if (!Fine(vkCreateSampler(v.device, &s, nullptr, &sampler), "making a way to look at a texture")) sampler = VK_NULL_HANDLE;
    return sampler;
}
void Move(VkImage image, VkImageAspectFlags aspect, uint32_t levels, VkImageLayout from, VkImageLayout to)
{
    VkImageMemoryBarrier b{ VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER };
    b.srcAccessMask = b.dstAccessMask = VK_ACCESS_MEMORY_READ_BIT | VK_ACCESS_MEMORY_WRITE_BIT;
    b.oldLayout = from, b.newLayout = to, b.srcQueueFamilyIndex = b.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    b.image = image, b.subresourceRange = { aspect, 0, levels, 0, 1 };
    vkCmdPipelineBarrier(v.list, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, 0, 0, nullptr, 0, nullptr, 1, &b);
}
bool GiveUp() // in the middle of a drawing: textures noted as here may not have come over
{
    if (s_lost) return false;
    vkDeviceWaitIdle(v.device);
    for (auto& [k, p] : v.textures) Drop(p);
    v.textures.clear();
    return false;
}
} // namespace

void (*g_lost)() = nullptr;
int g_fail_after = 0;

uint32_t MostNumbers() { return uint32_t((v.properties.limits.maxUniformBufferRange - sizeof(PixelBlock)) / sizeof(Four)); }
bool Start(std::string& what)
{
    if (s_lost) return what = "the graphics card has stopped answering", false;
    if (v.device) return true;
#ifdef _WIN32
    const HMODULE library = LoadLibraryA("vulkan-1.dll");
    const auto get = library ? reinterpret_cast<PFN_vkGetInstanceProcAddr>(reinterpret_cast<void*>(GetProcAddress(library, "vkGetInstanceProcAddr"))) : nullptr;
#else
    void* library = dlopen("libvulkan.so.1", RTLD_NOW | RTLD_LOCAL);
    if (!library) library = dlopen("libvulkan.so", RTLD_NOW | RTLD_LOCAL);
    const auto get = library ? reinterpret_cast<PFN_vkGetInstanceProcAddr>(dlsym(library, "vkGetInstanceProcAddr")) : nullptr;
#endif
    if (!get) return what = "Vulkan isn't installed", false;
    const auto create = reinterpret_cast<PFN_vkCreateInstance>(get(nullptr, "vkCreateInstance"));
    VkApplicationInfo app{ VK_STRUCTURE_TYPE_APPLICATION_INFO };
    app.pApplicationName = "RecompArch", app.apiVersion = VK_API_VERSION_1_1;
    VkInstanceCreateInfo i{ VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO };
    i.pApplicationInfo = &app;
    if (!create || create(&i, nullptr, &v.instance) != VK_SUCCESS) return what = "Vulkan doesn't start", v.instance = VK_NULL_HANDLE, false;
    bool all = true;
#define GET(name) all = (vk##name = reinterpret_cast<PFN_vk##name>(get(v.instance, "vk" #name))) != nullptr && all;
    FUNCTIONS(GET)
#undef GET
    if (!all) return what = "Vulkan lacks functions", false;
    VkPhysicalDevice cards[16];
    uint32_t count = 16;
    vkEnumeratePhysicalDevices(v.instance, &count, cards);
    int best = -1;
    uint32_t family = 0;
    for (uint32_t k = 0; k < count; k++)
    {
        VkPhysicalDeviceProperties p;
        vkGetPhysicalDeviceProperties(cards[k], &p);
        VkQueueFamilyProperties families[16];
        uint32_t n = 16;
        vkGetPhysicalDeviceQueueFamilyProperties(cards[k], &n, families);
        uint32_t f = 0;
        while (f < n && !(families[f].queueFlags & VK_QUEUE_GRAPHICS_BIT)) f++;
        if (f == n) continue;
        const int worth = p.deviceType == VK_PHYSICAL_DEVICE_TYPE_DISCRETE_GPU ? 3 : p.deviceType == VK_PHYSICAL_DEVICE_TYPE_INTEGRATED_GPU ? 2 : p.deviceType == VK_PHYSICAL_DEVICE_TYPE_VIRTUAL_GPU ? 1 : 0;
        if (worth > best) best = worth, v.card = cards[k], v.properties = p, family = f;
    }
    if (best < 0) return what = "no graphics card with Vulkan", false;
    vkGetPhysicalDeviceMemoryProperties(v.card, &v.memories);
    vkGetPhysicalDeviceFeatures(v.card, &v.features);

    uint32_t extensions = 0;
    vkEnumerateDeviceExtensionProperties(v.card, nullptr, &extensions, nullptr);
    std::vector<VkExtensionProperties> list(extensions);
    vkEnumerateDeviceExtensionProperties(v.card, nullptr, &extensions, list.data());
    VkPhysicalDeviceCustomBorderColorFeaturesEXT border{ VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_CUSTOM_BORDER_COLOR_FEATURES_EXT };
    const char* wanted[1];
    if (std::any_of(list.begin(), list.end(), [](const VkExtensionProperties& e) { return !std::strcmp(e.extensionName, VK_EXT_CUSTOM_BORDER_COLOR_EXTENSION_NAME); }))
    {
        VkPhysicalDeviceFeatures2 f{ VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2 };
        f.pNext = &border;
        if (const auto ask = reinterpret_cast<PFN_vkGetPhysicalDeviceFeatures2>(get(v.instance, "vkGetPhysicalDeviceFeatures2"))) ask(v.card, &f);
        v.custom_border = border.customBorderColors, border.customBorderColorWithoutFormat = VK_FALSE;
        wanted[0] = VK_EXT_CUSTOM_BORDER_COLOR_EXTENSION_NAME;
    }
    const float one = 1;
    VkDeviceQueueCreateInfo q{ VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO };
    q.queueFamilyIndex = family, q.queueCount = 1, q.pQueuePriorities = &one;
    VkPhysicalDeviceFeatures features{};
    features.shaderClipDistance = v.features.shaderClipDistance, features.depthClamp = v.features.depthClamp, features.independentBlend = v.features.independentBlend;
    features.wideLines = v.features.wideLines, features.largePoints = v.features.largePoints;
    VkDeviceCreateInfo d{ VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO };
    d.queueCreateInfoCount = 1, d.pQueueCreateInfos = &q, d.pEnabledFeatures = &features;
    if (v.custom_border) d.pNext = &border, d.enabledExtensionCount = 1, d.ppEnabledExtensionNames = wanted;
    if (vkCreateDevice(v.card, &d, nullptr, &v.device) != VK_SUCCESS) return what = "the graphics card doesn't start", v.device = VK_NULL_HANDLE, false;
    vkGetDeviceQueue(v.device, family, 0, &v.queue);
    VkCommandPoolCreateInfo p{ VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO };
    p.queueFamilyIndex = family;
    vkCreateCommandPool(v.device, &p, nullptr, &v.commands);
    VkCommandBufferAllocateInfo a{ VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO };
    a.commandPool = v.commands, a.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY, a.commandBufferCount = 1;
    vkAllocateCommandBuffers(v.device, &a, &v.list);
    const VkFenceCreateInfo f{ VK_STRUCTURE_TYPE_FENCE_CREATE_INFO };
    vkCreateFence(v.device, &f, nullptr, &v.done);
    VkDescriptorSetLayoutBinding b[2 + kTextures]{};
    for (uint32_t k = 0; k < std::size(b); k++)
        b[k] = { k, k < 2 ? VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER : VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1, VkShaderStageFlags(k == 0 ? VK_SHADER_STAGE_VERTEX_BIT : VK_SHADER_STAGE_FRAGMENT_BIT), nullptr };
    VkDescriptorSetLayoutCreateInfo s{ VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO };
    s.bindingCount = uint32_t(std::size(b)), s.pBindings = b;
    vkCreateDescriptorSetLayout(v.device, &s, nullptr, &v.set_layout);
    VkPipelineLayoutCreateInfo l{ VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO };
    l.setLayoutCount = 1, l.pSetLayouts = &v.set_layout;
    vkCreatePipelineLayout(v.device, &l, nullptr, &v.layout);
    const VkDescriptorPoolSize sizes[2] = { { VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, 2 * kDrawings }, { VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, kTextures * kDrawings } };
    VkDescriptorPoolCreateInfo o{ VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO };
    o.maxSets = kDrawings, o.poolSizeCount = 2, o.pPoolSizes = sizes;
    vkCreateDescriptorPool(v.device, &o, nullptr, &v.sets);
    VkFormatProperties deep;
    vkGetPhysicalDeviceFormatProperties(v.card, VK_FORMAT_D24_UNORM_S8_UINT, &deep);
    v.deep = deep.optimalTilingFeatures & VK_FORMAT_FEATURE_DEPTH_STENCIL_ATTACHMENT_BIT ? VK_FORMAT_D24_UNORM_S8_UINT : VK_FORMAT_D32_SFLOAT_S8_UINT;
    what = v.properties.deviceName;
    return v.commands && v.list && v.done && v.set_layout && v.layout && v.sets;
}

// ---------------------------------------------------------------- one drawing, whoever's targets it goes to
namespace
{
struct Ready // what a drawing needs, and where its numbers lie in the shared memory
{
    PixelText pixel;
    VkFormat depth = VK_FORMAT_UNDEFINED;
    VkRenderPass pass = VK_NULL_HANDLE;
    VkPipeline pipeline = VK_NULL_HANDLE;
    VkDeviceSize corners = 0, triangles = 0, vertex_block = 0, pixel_block = 0, pixel_size = 0, texture_at[kTextures] = {};
    std::string names[kTextures];
};
const CardTexture& Nothing()
{
    static CardTexture nothing;
    if (nothing.levels.empty()) nothing.levels.push_back({ 1, 1, { 0xFF000000 } }), nothing.remap = 0xAAE4;
    return nothing;
}
const CardTexture& TextureOf(const CardDrawing& c, uint32_t n) { return c.texture[n].there ? c.texture[n] : Nothing(); }
VkDeviceSize Round(VkDeviceSize v_) { return (v_ + 255) & ~VkDeviceSize(255); }

// False: this card, or this way of drawing, can't do it
bool Prepare(CardDrawing& c, Ready& r)
{
    if (s_lost || !v.device || !c.width || !c.height || std::max(c.width, c.height) > v.properties.limits.maxImageDimension2D) return false;
    if ((c.planes & 0x333333 && !v.features.shaderClipDistance) || ((c.clamp_depth || CutBeyond(c)) && !v.features.depthClamp)) return false;
    bool same = true;
    for (int t = 1; t < c.colours; t++) same = same && c.colour[t].mask == c.colour[0].mask && c.colour[t].blend == c.colour[0].blend;
    if (!same && !v.features.independentBlend) return false;
    const VkPhysicalDeviceLimits& most = v.properties.limits;
    if (c.shape == 2 && c.line_width > 1 && (!v.features.wideLines || c.line_width > most.lineWidthRange[1])) return false;
    if (c.shape == 1 && (c.point_sizes || c.point_size > 1) && (!v.features.largePoints || c.point_size > most.pointSizeRange[1])) return false;
    const bool cut_depth = CutBeyond(c) || (!c.clamp_depth && (c.near_ > 0 || c.far_ < 1));
    if (cut_depth && !v.features.shaderClipDistance) return false;
    for (const CardTexture& t : c.texture)
        if (t.there && t.levels.size() > 1 && std::max(t.wrap[0], t.wrap[1]) >= 7) return Missing("mirrored once, with a border and smaller versions (the processor draws it)"), false;

    std::string vertex_text;
    if (!VertexText(*c.vertex, c.planes, cut_depth, c.shape != 1 ? Points::None : c.point_sizes ? Points::OwnSizes : Points::OneSize, vertex_text)) return Missing("a vertex program the graphics card can't have (the processor draws it)"), false;
    if (!Translate(c, r.pixel)) return Missing("a pixel program the graphics card can't have (the processor draws it)"), false;
    if (r.pixel.constants.size() > MostNumbers()) return Missing("a small program with this many numbers of its own on the graphics card (the processor draws it)"), false;
    // A card that doesn't answer for seconds is taken away from the program. The processor stops at a set amount of work (Work)
    const uint64_t squares = uint64_t(c.area.right - c.area.left) * (c.area.bottom - c.area.top) / 4 + 1;
    if (r.pixel.work > (1ull << 34) / squares) return Missing("a small program with this many turns on the graphics card (the processor draws it)"), false;
    r.depth = c.has_depth ? c.deep ? v.deep : VK_FORMAT_D16_UNORM : VK_FORMAT_UNDEFINED;
    const VkShaderModule vertex_program = Program(vertex_text, false), pixel_program = Program(r.pixel.text, true);
    r.pass = Pass(c, r.depth);
    if (!vertex_program || !pixel_program || !r.pass) return false;
    r.pipeline = Pipeline(c, vertex_program, pixel_program, r.pass);
    if (!r.pipeline) return false;
    r.pixel_size = sizeof(PixelBlock) + r.pixel.constants.size() * sizeof(Four);
    for (uint32_t n = 0; n < kTextures; n++)
    {
        const CardTexture& t = TextureOf(c, n);
        if (!t.name.empty()) r.names[n] = t.name;
        else
            for (const CardTexture::Level& l : t.levels)
            {
                Key(r.names[n], l.width), Key(r.names[n], l.height);
                r.names[n].append(reinterpret_cast<const char*>(l.pixels.data()), l.pixels.size() * 4);
            }
    }
    return true;
}
// How much shared memory it takes, from "at" on: its places are set
VkDeviceSize Place(const CardDrawing& c, Ready& r, VkDeviceSize at)
{
    const auto room = [&](VkDeviceSize size) {
        const VkDeviceSize here = at;
        at = Round(at + size);
        return here;
    };
    r.corners = room(c.corners.size() * sizeof c.corners[0]), r.triangles = room(c.triangles.size() * 4);
    r.vertex_block = room(sizeof(VertexBlock)), r.pixel_block = room(r.pixel_size);
    for (uint32_t n = 0; n < kTextures; n++)
        if (!v.textures.count(r.names[n]))
        {
            size_t size = 0;
            for (const CardTexture::Level& l : TextureOf(c, n).levels) size += l.pixels.size() * 4;
            r.texture_at[n] = room(size);
        }
    return at;
}
void Fill(const CardDrawing& c, const Ready& r) // the shared memory
{
    std::memcpy(v.bytes + r.corners, c.corners.data(), c.corners.size() * sizeof c.corners[0]);
    for (size_t k = 0; c.shape < 3 && k + 2 < c.triangles.size(); k += 3) // points and lines have fewer corners
    {
        const uint32_t* const from = &c.triangles[k];
        const uint32_t two[2] = { from[c.shape == 2 && c.flat], from[c.shape == 2 && !c.flat] };
        std::memcpy(v.bytes + r.triangles + 4 * (k / 3 * size_t(c.shape)), two, 4 * size_t(c.shape));
    }
    for (size_t k = 0; c.shape == 3 && k + 2 < c.triangles.size(); k += 3) // (for flat colours Vulkan takes the first corner, the RSX the last: turned by one)
    {
        const uint32_t turned[3] = { c.triangles[k + 2], c.triangles[k], c.triangles[k + 1] };
        std::memcpy(v.bytes + r.triangles + 4 * k, turned, sizeof turned);
    }
    VertexBlock& vb = *reinterpret_cast<VertexBlock*>(v.bytes + r.vertex_block);
    std::copy(std::begin(c.vertex->constants), std::end(c.vertex->constants), vb.constants);
    const float wide = 2 / float(c.width), high = 2 / float(c.height), deep = c.clamp_depth && c.far_ - c.near_ > 1e-9f ? 1 / (c.far_ - c.near_) : 1, from = c.clamp_depth ? c.near_ : 0;
    vb.stretch = { c.stretch[0] * wide, c.stretch[1] * high, c.stretch[2] * deep, c.stretch[2] };
    vb.move = { c.move[0] * wide - 1, c.move[1] * high - 1, (c.move[2] - from) * deep, c.move[2] };
    vb.near_ = std::max(c.near_, -1e20f), vb.far_ = std::min(c.far_, 1e20f); // (the program multiplies them)
    vb.booleans = c.vertex->booleans, vb.point_size = c.point_size;
    PixelBlock& pb = *reinterpret_cast<PixelBlock*>(v.bytes + r.pixel_block);
    for (uint32_t n = 0; n < kTextures; n++)
    {
        const CardTexture& t = TextureOf(c, n);
        pb.scale[n] = { 1, 1, 0, 0 }, pb.remap[n] = t.remap;
        // (a card knows places to 1/256 of a pixel: so far from the end it is still the last one, and as good as half border when smooth)
        const float across = float(t.levels[0].width), down = float(t.levels[0].height);
        pb.most[n] = { 1 - 1 / (256 * across), 1 - 1 / (256 * down), 0.5f / across, 0.5f / down };
        if (t.in_pixels) pb.scale[n] = { 1 / float(t.levels[0].width), 1 / float(t.levels[0].height), 0, 0 };
    }
    pb.alpha_order = c.alpha_test ? c.alpha_order : 7, pb.alpha_limit = c.alpha_limit;
    if (!r.pixel.constants.empty()) std::memcpy(v.bytes + r.pixel_block + sizeof(PixelBlock), r.pixel.constants.data(), r.pixel.constants.size() * sizeof(Four));
}
// Lists what the programs look at; textures the card doesn't have yet go over. Not between the beginning and the end of a pass
bool Describe(const CardDrawing& c, const Ready& r, VkDescriptorSet& set)
{
    VkDescriptorSetAllocateInfo sa{ VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO };
    sa.descriptorPool = v.sets, sa.descriptorSetCount = 1, sa.pSetLayouts = &v.set_layout;
    if (!Fine(vkAllocateDescriptorSets(v.device, &sa, &set), "listing textures")) return false;
    const VkDescriptorBufferInfo blocks[2] = { { v.shared, r.vertex_block, sizeof(VertexBlock) }, { v.shared, r.pixel_block, r.pixel_size } };
    VkDescriptorImageInfo looks[kTextures];
    VkWriteDescriptorSet writes[2 + kTextures]{};
    for (uint32_t k = 0; k < std::size(writes); k++)
    {
        writes[k].sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, writes[k].dstSet = set, writes[k].dstBinding = k, writes[k].descriptorCount = 1;
        writes[k].descriptorType = k < 2 ? VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER : VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
        if (k < 2)
        {
            writes[k].pBufferInfo = &blocks[k];
            continue;
        }
        const uint32_t n = k - 2;
        const CardTexture& t = TextureOf(c, n);
        const uint32_t levels = uint32_t(t.levels.size());
        const auto [place, fresh] = v.textures.try_emplace(r.names[n]);
        Picture& p = place->second;
        if (fresh)
        {
            if (!Make(p, VK_FORMAT_R8G8B8A8_UNORM, t.levels[0].width, t.levels[0].height, levels, VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT, VK_IMAGE_ASPECT_COLOR_BIT))
            {
                Drop(p), v.textures.erase(place);
                return false;
            }
            Move(p.image, VK_IMAGE_ASPECT_COLOR_BIT, levels, VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL);
            VkDeviceSize at = r.texture_at[n];
            for (uint32_t l = 0; l < levels; l++)
            {
                std::memcpy(v.bytes + at, t.levels[l].pixels.data(), t.levels[l].pixels.size() * 4);
                const VkBufferImageCopy copy{ at, 0, 0, { VK_IMAGE_ASPECT_COLOR_BIT, l, 0, 1 }, {}, { t.levels[l].width, t.levels[l].height, 1 } };
                vkCmdCopyBufferToImage(v.list, v.shared, p.image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &copy);
                at += t.levels[l].pixels.size() * 4;
            }
            Move(p.image, VK_IMAGE_ASPECT_COLOR_BIT, levels, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);
        }
        looks[n] = { Looks(t), p.view, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL };
        writes[k].pImageInfo = &looks[n];
    }
    vkUpdateDescriptorSets(v.device, uint32_t(std::size(writes)), writes, 0, nullptr);
    return true;
}
void Strokes(const CardDrawing& c, const Ready& r, VkDescriptorSet set) // inside a pass
{
    vkCmdBindPipeline(v.list, VK_PIPELINE_BIND_POINT_GRAPHICS, r.pipeline);
    vkCmdBindDescriptorSets(v.list, VK_PIPELINE_BIND_POINT_GRAPHICS, v.layout, 0, 1, &set, 0, nullptr);
    const VkViewport viewport{ 0, 0, float(c.width), float(c.height), c.clamp_depth ? std::clamp(c.near_, 0.f, 1.f) : 0.f, c.clamp_depth ? std::clamp(c.far_, 0.f, 1.f) : 1.f };
    const VkRect2D scissor{ { int32_t(c.area.left), int32_t(c.area.top) }, { c.area.right - c.area.left, c.area.bottom - c.area.top } };
    vkCmdSetViewport(v.list, 0, 1, &viewport), vkCmdSetScissor(v.list, 0, 1, &scissor);
    vkCmdSetDepthBias(v.list, c.push_steps, 0, c.push_slope), vkCmdSetBlendConstants(v.list, c.blend_colour.data());
    for (int k = 0; k < 2; k++)
    {
        const VkStencilFaceFlags face = k ? VK_STENCIL_FACE_BACK_BIT : VK_STENCIL_FACE_FRONT_BIT;
        vkCmdSetStencilReference(v.list, face, c.side[k].reference), vkCmdSetStencilCompareMask(v.list, face, c.side[k].read), vkCmdSetStencilWriteMask(v.list, face, c.side[k].write);
    }
    vkCmdBindVertexBuffers(v.list, 0, 1, &v.shared, &r.corners);
    vkCmdBindIndexBuffer(v.list, v.shared, r.triangles, VK_INDEX_TYPE_UINT32);
    vkCmdDrawIndexed(v.list, uint32_t(c.triangles.size() / 3 * size_t(c.shape)), 1, 0, 0, 0);
}

// ---------------------------------------------------------------- many commands in one list, handed over when somebody has to see what comes of them
void Lost();
bool Open()
{
    if (s_lost) return false;
    if (v.open) return true;
    vkResetCommandPool(v.device, v.commands, 0);
    vkResetDescriptorPool(v.device, v.sets, 0);
    VkCommandBufferBeginInfo begin{ VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO };
    begin.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
    v.used = 0, v.drawings = 0;
    return v.open = Fine(vkBeginCommandBuffer(v.list, &begin), "beginning a list");
}
void EndPass()
{
    if (v.frame) vkCmdEndRenderPass(v.list);
    v.frame = VK_NULL_HANDLE;
}
bool HandOver() // and waits until it is done
{
    if (!v.open) return !s_lost;
    EndPass();
    VkMemoryBarrier seen{ VK_STRUCTURE_TYPE_MEMORY_BARRIER };
    seen.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT, seen.dstAccessMask = VK_ACCESS_HOST_READ_BIT;
    vkCmdPipelineBarrier(v.list, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_HOST_BIT, 0, 1, &seen, 0, nullptr, 0, nullptr);
    vkEndCommandBuffer(v.list);
    v.open = false;
    vkResetFences(v.device, 1, &v.done);
    VkSubmitInfo submit{ VK_STRUCTURE_TYPE_SUBMIT_INFO };
    submit.commandBufferCount = 1, submit.pCommandBuffers = &v.list;
    const bool planned = g_fail_after && --g_fail_after == 0;
    if (!planned && Fine(vkQueueSubmit(v.queue, 1, &submit, v.done), "handing over a drawing") && Fine(vkWaitForFences(v.device, 1, &v.done, VK_TRUE, 20'000'000'000), "drawing")) return true;
    Lost();
    return false;
}
void DropFrames()
{
    for (auto& [k, f] : v.frames) vkDestroyFramebuffer(v.device, f, nullptr);
    v.frames.clear();
}
bool BeginPass(VkRenderPass pass, const std::vector<VkImageView>& views, uint32_t width, uint32_t height)
{
    std::vector<uint64_t> key{ uint64_t(uintptr_t(pass)), uint64_t(width) << 32 | height };
    for (VkImageView w : views) key.push_back(uint64_t(uintptr_t(w)));
    VkFramebuffer& frame = v.frames[key];
    if (!frame)
    {
        VkFramebufferCreateInfo f{ VK_STRUCTURE_TYPE_FRAMEBUFFER_CREATE_INFO };
        f.renderPass = pass, f.attachmentCount = uint32_t(views.size()), f.pAttachments = views.data(), f.width = width, f.height = height, f.layers = 1;
        if (!Fine(vkCreateFramebuffer(v.device, &f, nullptr, &frame), "bringing the targets together")) return frame = VK_NULL_HANDLE, false;
    }
    if (frame == v.frame) return true;
    EndPass();
    VkMemoryBarrier b{ VK_STRUCTURE_TYPE_MEMORY_BARRIER };
    b.srcAccessMask = b.dstAccessMask = VK_ACCESS_MEMORY_READ_BIT | VK_ACCESS_MEMORY_WRITE_BIT;
    vkCmdPipelineBarrier(v.list, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, 0, 1, &b, 0, nullptr, 0, nullptr);
    VkRenderPassBeginInfo rb{ VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO };
    rb.renderPass = pass, rb.framebuffer = frame, rb.renderArea = { {}, { width, height } };
    vkCmdBeginRenderPass(v.list, &rb, VK_SUBPASS_CONTENTS_INLINE);
    v.frame = frame;
    return true;
}

// ---------------------------------------------------------------- pictures that stay on the card
// The console's memory and the card may both have a picture. "here": the card's is good. "newer": the card has drawn into it since memory
// was last written. "seen" holds what memory had when both were the same. The program may have written there with the processor, which nobody tells
// us; it can only do that sensibly after a mark it waited for, so from every mark on ("doubt") memory is compared before the card's is used again.
struct Held
{
    CardPlace place;
    uint32_t width = 0, height = 0, bytes = 4;
    bool is_depth = false, deep = false, here = false, newer = false, doubt = false;
    Picture picture;
    std::vector<uint8_t> seen;
    uint64_t last = 0; // when it was used
    VkDeviceSize back_at = 0;

    uint64_t Size() const { return uint64_t(place.pitch) * (height - 1) + uint64_t(width) * bytes; }
    bool Touches(uint32_t at, uint64_t size) const { return at < place.at + Size() && place.at < at + size; }
    size_t Line() const { return size_t(width) * bytes; }
    size_t Room() const { return size_t(Round(size_t(width) * height * bytes)) + (deep ? size_t(width) * height : 0); }
    VkFormat Format() const { return is_depth ? deep ? v.deep : VK_FORMAT_D16_UNORM : bytes == 2 ? VK_FORMAT_R5G6B5_UNORM_PACK16 : VK_FORMAT_B8G8R8A8_UNORM; }
    VkImageAspectFlags Aspect() const { return is_depth ? VK_IMAGE_ASPECT_DEPTH_BIT | VkImageAspectFlags(deep ? VK_IMAGE_ASPECT_STENCIL_BIT : VK_IMAGE_ASPECT_NONE) : VkImageAspectFlags(VK_IMAGE_ASPECT_COLOR_BIT); }
    VkImageLayout Drawing() const { return is_depth ? VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL : VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL; }
    const uint8_t* Memory(uint32_t y) const { return lv2::g_memory + place.at + size_t(y) * place.pitch; }
};
std::vector<std::unique_ptr<Held>> s_held;
uint64_t s_now = 0;
// What only the card had is gone. The console's memory has what each picture was when it last came back
void Lost()
{
    s_lost = true;
    for (const auto& h : s_held) h->here = h->newer = false;
    if (g_lost) g_lost();
}

void Copies(const Held& h, VkDeviceSize at, VkBufferImageCopy (&copy)[2], uint32_t& count)
{
    copy[0] = copy[1] = { at, 0, 0, { VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1 }, {}, { h.width, h.height, 1 } };
    count = h.deep ? 2 : 1;
    if (h.is_depth) copy[0].imageSubresource.aspectMask = VK_IMAGE_ASPECT_DEPTH_BIT;
    copy[1].bufferOffset = at + Round(size_t(h.width) * h.height * h.bytes), copy[1].imageSubresource.aspectMask = VK_IMAGE_ASPECT_STENCIL_BIT;
}
bool Need(VkDeviceSize size) // shared memory behind what this list uses already; if there is none left, the list goes first
{
    if (s_lost || (v.open && v.used + size > v.size && !HandOver())) return false;
    if (!v.open && !Room(std::max<VkDeviceSize>(size, 64 << 20))) return false;
    return Open();
}
// These go back to the console's memory
bool Back(const std::vector<Held*>& pictures)
{
    VkDeviceSize size = 0;
    for (const Held* h : pictures) size += h->Room();
    if (pictures.empty()) return true;
    if (!Need(size))
    {
        if (!s_lost) Lost(); // (no memory left to bring them back through: it would stay so)
        return false;
    }
    EndPass();
    for (Held* h : pictures)
    {
        h->back_at = v.used, v.used = Round(v.used + h->Room());
        VkBufferImageCopy copy[2];
        uint32_t count;
        Copies(*h, h->back_at, copy, count);
        Move(h->picture.image, h->Aspect(), 1, h->Drawing(), VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL);
        vkCmdCopyImageToBuffer(v.list, h->picture.image, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, v.shared, count, copy);
        Move(h->picture.image, h->Aspect(), 1, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, h->Drawing());
    }
    const bool fine = HandOver();
    g_memory_changes++;
    for (Held* h : pictures)
    {
        h->newer = false;
        if (!fine || !lv2::Memory_Usable(h->place.at, h->Size()))
        {
            h->here = false;
            continue;
        }
        const bool known = h->seen.size() == h->Line() * h->height;
        h->seen.resize(h->Line() * h->height);
        std::vector<uint32_t> line(h->width);
        const uint8_t* const from = v.bytes + h->back_at;
        const uint8_t* const stencil = from + Round(size_t(h->width) * h->height * h->bytes);
        for (uint32_t y = 0; y < h->height; y++)
        {
            uint8_t* const to = reinterpret_cast<uint8_t*>(line.data());
            const size_t start = size_t(y) * h->width;
            if (h->bytes == 2)
                for (uint32_t x = 0; x < h->width; x++) reinterpret_cast<uint16_t*>(to)[x] = Swap(reinterpret_cast<const uint16_t*>(from)[start + x]);
            else if (!h->deep)
                for (uint32_t x = 0; x < h->width; x++) reinterpret_cast<uint32_t*>(to)[x] = Swap(reinterpret_cast<const uint32_t*>(from)[start + x]);
            else if (v.deep == VK_FORMAT_D24_UNORM_S8_UINT)
                for (uint32_t x = 0; x < h->width; x++) reinterpret_cast<uint32_t*>(to)[x] = Swap(reinterpret_cast<const uint32_t*>(from)[start + x] << 8 | stencil[start + x]);
            else
                for (uint32_t x = 0; x < h->width; x++)
                    reinterpret_cast<uint32_t*>(to)[x] = Swap(uint32_t(double(reinterpret_cast<const float*>(from)[start + x]) * 0xFFFFFF + 0.5) << 8 | stencil[start + x]);
            // (a line that nobody drew in stays as it is in memory: the program may have written there since)
            uint8_t* const seen = h->seen.data() + h->Line() * y;
            if (known && std::memcmp(seen, to, h->Line()) == 0) continue;
            std::memcpy(seen, to, h->Line());
            std::memcpy(const_cast<uint8_t*>(h->Memory(y)), to, h->Line());
        }
    }
    return fine;
}
void Forget(size_t k)
{
    if (!HandOver()) return;
    DropFrames();
    Drop(s_held[k]->picture);
    s_held.erase(s_held.begin() + ptrdiff_t(k));
}
bool Fresh(Held& h) // from memory to the card
{
    h.seen.resize(h.Line() * h.height);
    for (uint32_t y = 0; y < h.height; y++) std::memcpy(h.seen.data() + h.Line() * y, h.Memory(y), h.Line());
    if (!Need(h.Room())) return false;
    EndPass();
    const VkDeviceSize at = v.used;
    v.used = Round(v.used + h.Room());
    const size_t pixels = size_t(h.width) * h.height;
    uint8_t* const to = v.bytes + at;
    if (h.bytes == 2)
        for (size_t k = 0; k < pixels; k++) reinterpret_cast<uint16_t*>(to)[k] = Swap(reinterpret_cast<const uint16_t*>(h.seen.data())[k]);
    else if (!h.deep)
        for (size_t k = 0; k < pixels; k++) reinterpret_cast<uint32_t*>(to)[k] = Swap(reinterpret_cast<const uint32_t*>(h.seen.data())[k]);
    else
    {
        uint8_t* const stencil = to + Round(pixels * 4);
        for (size_t k = 0; k < pixels; k++)
        {
            const uint32_t both = Swap(reinterpret_cast<const uint32_t*>(h.seen.data())[k]);
            if (v.deep == VK_FORMAT_D24_UNORM_S8_UINT) reinterpret_cast<uint32_t*>(to)[k] = both >> 8;
            else reinterpret_cast<float*>(to)[k] = float(double(both >> 8) / 0xFFFFFF);
            stencil[k] = uint8_t(both);
        }
    }
    VkBufferImageCopy copy[2];
    uint32_t count;
    Copies(h, at, copy, count);
    Move(h.picture.image, h.Aspect(), 1, VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL);
    vkCmdCopyBufferToImage(v.list, v.shared, h.picture.image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, count, copy);
    Move(h.picture.image, h.Aspect(), 1, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, h.Drawing());
    h.here = true, h.newer = h.doubt = false;
    return true;
}
// The card's picture of this place, good to be drawn into. "whole": all of it is about to be overwritten
Held* Hold(CardPlace place, uint32_t width, uint32_t height, uint32_t bytes, bool is_depth, bool whole)
{
    if (s_lost) return nullptr;
    Held wanted;
    wanted.place = place, wanted.width = width, wanted.height = height, wanted.bytes = bytes, wanted.is_depth = is_depth;
    Held* h = nullptr;
    std::vector<Held*> others;
    for (const auto& o : s_held)
        if (o->place.at == place.at && o->place.pitch == place.pitch && o->width == width && o->height == height && o->bytes == bytes && o->is_depth == is_depth) h = o.get();
        else if (o->Touches(place.at, wanted.Size()) && o->newer) others.push_back(o.get());
    if (!Back(others)) return nullptr;
    for (const auto& o : s_held)
        if (o.get() != h && o->Touches(place.at, wanted.Size())) o->here = false;
    if (!h)
    {
        if (s_held.size() >= 24)
        {
            size_t oldest = 0;
            for (size_t k = 1; k < s_held.size(); k++)
                if (s_held[k]->last < s_held[oldest]->last) oldest = k;
            if (s_held[oldest]->newer && !Back({ s_held[oldest].get() })) return nullptr;
            Forget(oldest);
            if (s_lost) return nullptr;
        }
        auto made = std::make_unique<Held>(std::move(wanted));
        made->deep = is_depth && bytes == 4;
        if (!Make(made->picture, made->Format(), width, height, 1, VK_IMAGE_USAGE_TRANSFER_SRC_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT | (is_depth ? VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT : VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT), made->Aspect()))
            return Drop(made->picture), nullptr;
        h = made.get();
        s_held.push_back(std::move(made));
    }
    h->last = ++s_now;
    if (whole)
    {
        if (!h->here)
        {
            if (!Need(0)) return nullptr;
            EndPass();
            Move(h->picture.image, h->Aspect(), 1, VK_IMAGE_LAYOUT_UNDEFINED, h->Drawing());
        }
        h->here = true, h->doubt = false;
        h->seen.clear();
        return h;
    }
    if (h->here && h->doubt && !h->newer)
        for (uint32_t y = 0; y < height && h->here; y++) h->here = std::memcmp(h->seen.data() + h->Line() * y, h->Memory(y), h->Line()) == 0;
    h->doubt = false;
    return h->here || Fresh(*h) ? h : nullptr;
}
void Look(uint32_t at, uint64_t size)
{
    std::vector<Held*> pictures;
    for (const auto& h : s_held)
        if (h->newer && h->Touches(at, size)) pictures.push_back(h.get());
    Back(pictures);
}
void Take(uint32_t at, uint64_t size)
{
    Look(at, size);
    for (const auto& h : s_held)
        if (h->Touches(at, size)) h->here = false;
}
void Doubt()
{
    for (const auto& h : s_held) h->doubt = true;
}
void Mark()
{
    std::vector<Held*> pictures;
    for (const auto& h : s_held)
    {
        if (h->newer) pictures.push_back(h.get());
        h->doubt = true;
    }
    Back(pictures);
}
bool Known(const std::string& name) { return v.textures.count(name) != 0; }

// The targets of a drawing or a clearing, all good. False: they can't be kept (they lie in each other)
bool HoldAll(const CardDrawing& c, bool whole, std::vector<Held*>& held)
{
    struct
    {
        uint64_t from, to;
    } parts[5];
    size_t n = 0;
    const auto add = [&](const CardPlace& p, uint32_t bytes) { parts[n++] = { p.at, p.at + uint64_t(p.pitch) * (c.height - 1) + uint64_t(c.width) * bytes }; };
    for (int t = 0; t < c.colours; t++) add(c.colour[t].place, c.small ? 2 : 4);
    if (c.has_depth) add(c.depth_place, c.deep ? 4 : 2);
    for (size_t a = 0; a < n; a++)
        for (size_t b = 0; b < a; b++)
            if (parts[a].from < parts[b].to && parts[b].from < parts[a].to) return false;
    held.clear();
    for (int t = 0; t < c.colours; t++) held.push_back(Hold(c.colour[t].place, c.width, c.height, c.small ? 2 : 4, false, whole));
    if (c.has_depth) held.push_back(Hold(c.depth_place, c.width, c.height, c.deep ? 4 : 2, true, whole));
    return std::none_of(held.begin(), held.end(), [](const Held* h) { return !h || !h->here; });
}
bool Pass(VkRenderPass pass, const std::vector<Held*>& held, uint32_t width, uint32_t height)
{
    std::vector<VkImageView> views;
    for (const Held* h : held) views.push_back(h->picture.view);
    return BeginPass(pass, views, width, height);
}
bool ClearKept(const CardDrawing& c, uint32_t colour, uint32_t depth, bool clear_depth, bool clear_stencil)
{
    if (s_lost || !v.device || !c.width || !c.height || std::max(c.width, c.height) > v.properties.limits.maxImageDimension2D) return false;
    const bool whole = !c.area.left && !c.area.top && c.area.right >= c.width && c.area.bottom >= c.height && (!c.has_depth || (clear_depth && (clear_stencil || !c.deep)));
    std::vector<Held*> held;
    if (!HoldAll(c, whole, held) || !Need(0)) return false;
    const VkRenderPass pass = Pass(c, c.has_depth ? c.deep ? v.deep : VK_FORMAT_D16_UNORM : VK_FORMAT_UNDEFINED);
    if (!pass || !Pass(pass, held, c.width, c.height)) return false;
    VkClearAttachment a[5]{};
    uint32_t n = 0;
    for (; n < uint32_t(c.colours); n++)
    {
        a[n].aspectMask = VK_IMAGE_ASPECT_COLOR_BIT, a[n].colorAttachment = n;
        const Four f = c.small ? Four{ float(colour >> 19 & 31) / 31, float(colour >> 10 & 63) / 63, float(colour >> 3 & 31) / 31, 1 }
                               : Four{ float(colour >> 16 & 255) / 255, float(colour >> 8 & 255) / 255, float(colour & 255) / 255, float(colour >> 24) / 255 };
        std::copy(f.begin(), f.end(), a[n].clearValue.color.float32);
    }
    if (c.has_depth)
    {
        a[n].aspectMask = VkImageAspectFlags(clear_depth ? VK_IMAGE_ASPECT_DEPTH_BIT : VK_IMAGE_ASPECT_NONE) | VkImageAspectFlags(clear_stencil && c.deep ? VK_IMAGE_ASPECT_STENCIL_BIT : VK_IMAGE_ASPECT_NONE);
        a[n].clearValue.depthStencil = { c.deep ? float(double(depth >> 8) / 0xFFFFFF) : float(depth & 0xFFFF) / 0xFFFF, depth & 255 };
        if (a[n].aspectMask) n++;
    }
    const VkClearRect where{ { { int32_t(c.area.left), int32_t(c.area.top) }, { std::min(c.area.right, c.width) - c.area.left, std::min(c.area.bottom, c.height) - c.area.top } }, 0, 1 };
    if (n) vkCmdClearAttachments(v.list, n, a, 1, &where);
    for (Held* h : held) h->newer = true;
    return true;
}
bool DrawKept(CardDrawing& c)
{
    Ready r;
    if (!Prepare(c, r)) return false;
    if (v.textures.size() > 512)
    {
        // (this drawing's may be among them, without their pixels: the caller tries again)
        if (!HandOver()) return false;
        for (auto& [k, p] : v.textures) Drop(p);
        v.textures.clear();
    }
    for (uint32_t n = 0; n < kTextures; n++)
        if (!v.textures.count(r.names[n]) && TextureOf(c, n).levels[0].pixels.empty()) return c.again = true, false;
    std::vector<Held*> held;
    if (!HoldAll(c, false, held)) return false;
    if (v.open && v.drawings >= kDrawings && !HandOver()) return false;
    if (!Need(Place(c, r, 0))) return false;
    v.used = Place(c, r, v.used);
    Fill(c, r);
    bool fresh = false;
    for (const std::string& name : r.names) fresh = fresh || !v.textures.count(name);
    if (fresh) EndPass();
    VkDescriptorSet set;
    if (!Describe(c, r, set)) return HandOver(), false;
    v.drawings++;
    if (!Pass(r.pass, held, c.width, c.height)) return false;
    Strokes(c, r, set);
    for (Held* h : held) h->newer = true;
    return true;
}
const CardKeep kKeep = { DrawKept, ClearKept, Look, Take, Mark, Doubt, Known };
} // namespace

const CardKeep* Keep() { return &kKeep; }

void Stop()
{
    if (!v.device || s_lost) return;
    vkDeviceWaitIdle(v.device);
    DropFrames();
    for (auto& h : s_held) Drop(h->picture);
    s_held.clear();
    for (auto& [k, p] : v.pipelines) vkDestroyPipeline(v.device, p, nullptr);
    for (auto& [k, p] : v.programs) vkDestroyShaderModule(v.device, p, nullptr);
    for (auto& [k, p] : v.passes) vkDestroyRenderPass(v.device, p, nullptr);
    for (auto& [k, p] : v.samplers) vkDestroySampler(v.device, p, nullptr);
    for (auto& [k, p] : v.textures) Drop(p);
    for (auto& [k, p] : v.targets) Drop(p);
    vkDestroyBuffer(v.device, v.shared, nullptr), vkFreeMemory(v.device, v.shared_memory, nullptr);
    vkDestroyDescriptorPool(v.device, v.sets, nullptr), vkDestroyPipelineLayout(v.device, v.layout, nullptr), vkDestroyDescriptorSetLayout(v.device, v.set_layout, nullptr);
    vkDestroyFence(v.device, v.done, nullptr), vkDestroyCommandPool(v.device, v.commands, nullptr);
    vkDestroyDevice(v.device, nullptr), vkDestroyInstance(v.instance, nullptr);
    v = {};
}

// Every target there and back, for a single drawing: to compare with the processor's, and for targets that can't be kept
bool Draw(CardDrawing& c)
{
    c.has_depth = !c.depth.empty();
    Ready r;
    if (!Prepare(c, r) || !HandOver()) return false;
    if (v.textures.size() > 512)
    {
        for (auto& [k, p] : v.textures) Drop(p);
        v.textures.clear();
    }
    const size_t pixels = size_t(c.width) * c.height, colour_size = pixels * (c.small ? 2 : 4), depth_size = pixels * (c.deep ? 4 : 2);
    VkDeviceSize end = Place(c, r, 0);
    const auto room = [&](VkDeviceSize size) {
        const VkDeviceSize at = end;
        end = Round(end + size);
        return at;
    };
    const VkFormat depth = r.depth;
    VkDeviceSize colour_at[4], depth_at = 0, stencil_at = 0;
    for (int t = 0; t < c.colours; t++) colour_at[t] = room(colour_size);
    if (depth) depth_at = room(depth_size), stencil_at = room(c.deep ? pixels : 0);
    if (!Room(end)) return false;
    Fill(c, r);

    const auto lines = [&](std::vector<uint32_t>& list, VkDeviceSize at, bool two, bool back) {
        if (!two) back ? std::memcpy(list.data(), v.bytes + at, pixels * 4) : std::memcpy(v.bytes + at, list.data(), pixels * 4);
        else
            for (size_t k = 0; k < pixels; k++)
                if (back) list[k] = reinterpret_cast<const uint16_t*>(v.bytes + at)[k];
                else reinterpret_cast<uint16_t*>(v.bytes + at)[k] = uint16_t(list[k]);
    };
    // A target without alpha counts as solid when it is mixed with, whatever its fourth byte holds. That byte stays where nothing was drawn
    const auto solid = [&](int t) { return c.solid && c.colour[t].blend; };
    std::vector<uint32_t> fourth[4];
    for (int t = 0; t < c.colours; t++)
    {
        if (solid(t))
        {
            fourth[t] = c.colour[t].pixels;
            for (uint32_t& p : c.colour[t].pixels) p |= 0xFF000000;
        }
        lines(c.colour[t].pixels, colour_at[t], c.small, false);
    }
    if (depth && !c.deep) lines(c.depth, depth_at, true, false);
    if (depth && c.deep)
        for (size_t k = 0; k < pixels; k++)
        {
            const uint32_t bits = c.depth[k] >> 8;
            const float value = float(double(bits) / 0xFFFFFF);
            std::memcpy(v.bytes + depth_at + 4 * k, depth == VK_FORMAT_D24_UNORM_S8_UINT ? static_cast<const void*>(&bits) : &value, 4);
            v.bytes[stencil_at + k] = uint8_t(c.depth[k]);
        }

    if (!Open()) return false;
    const auto give_up = [] { return HandOver(), GiveUp(); };
    VkDescriptorSet set;
    if (!Describe(c, r, set)) return give_up();

    // the targets: there and back
    struct Side
    {
        Picture* picture;
        VkImageAspectFlags aspect;
        VkImageLayout drawing;
        VkBufferImageCopy copy[2];
        uint32_t copies;
    } sides[5];
    uint32_t count = 0;
    const auto target = [&](uint32_t number, VkFormat format, VkImageUsageFlags usage, VkImageAspectFlags aspect) -> Side* {
        const auto [place, fresh] = v.targets.try_emplace({ number, uint32_t(format), c.width, c.height });
        if (fresh && !Make(place->second, format, c.width, c.height, 1, usage | VK_IMAGE_USAGE_TRANSFER_SRC_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT, aspect))
        {
            Drop(place->second), v.targets.erase(place);
            return nullptr;
        }
        Side& s = sides[count++];
        s = { &place->second, aspect, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL, {}, 1 };
        s.copy[0] = s.copy[1] = { 0, 0, 0, { VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1 }, {}, { c.width, c.height, 1 } };
        return &s;
    };
    for (int t = 0; t < c.colours; t++)
    {
        Side* const s = target(uint32_t(t), ColourFormat(c), VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT, VK_IMAGE_ASPECT_COLOR_BIT);
        if (!s) return give_up();
        s->copy[0].bufferOffset = colour_at[t];
    }
    if (depth)
    {
        Side* const s = target(4, depth, VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT, VK_IMAGE_ASPECT_DEPTH_BIT | VkImageAspectFlags(c.deep ? VK_IMAGE_ASPECT_STENCIL_BIT : VK_IMAGE_ASPECT_NONE));
        if (!s) return give_up();
        s->drawing = VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL, s->copies = c.deep ? 2 : 1;
        s->copy[0].bufferOffset = depth_at, s->copy[0].imageSubresource.aspectMask = VK_IMAGE_ASPECT_DEPTH_BIT;
        s->copy[1].bufferOffset = stencil_at, s->copy[1].imageSubresource.aspectMask = VK_IMAGE_ASPECT_STENCIL_BIT;
    }
    std::vector<VkImageView> views;
    for (uint32_t k = 0; k < count; k++)
    {
        const Side& s = sides[k];
        views.push_back(s.picture->view);
        Move(s.picture->image, s.aspect, 1, VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL);
        vkCmdCopyBufferToImage(v.list, v.shared, s.picture->image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, s.copies, s.copy);
        Move(s.picture->image, s.aspect, 1, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, s.drawing);
    }
    if (!BeginPass(r.pass, views, c.width, c.height)) return give_up();
    Strokes(c, r, set);
    EndPass();
    for (uint32_t k = 0; k < count; k++)
    {
        const Side& s = sides[k];
        Move(s.picture->image, s.aspect, 1, s.drawing, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL);
        vkCmdCopyImageToBuffer(v.list, s.picture->image, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, v.shared, s.copies, s.copy);
    }
    if (!HandOver()) return GiveUp();

    for (int t = 0; t < c.colours; t++)
    {
        lines(c.colour[t].pixels, colour_at[t], c.small, true);
        if (solid(t))
            for (size_t k = 0; k < pixels; k++)
                if (c.colour[t].pixels[k] == (fourth[t][k] | 0xFF000000)) c.colour[t].pixels[k] = fourth[t][k];
    }
    if (depth && !c.deep) lines(c.depth, depth_at, true, true);
    if (depth && c.deep)
        for (size_t k = 0; k < pixels; k++)
        {
            uint32_t bits;
            float value;
            std::memcpy(&bits, v.bytes + depth_at + 4 * k, 4), std::memcpy(&value, v.bytes + depth_at + 4 * k, 4);
            if (depth != VK_FORMAT_D24_UNORM_S8_UINT) bits = uint32_t(std::floor(double(value) * 0xFFFFFF + 0.5));
            c.depth[k] = (bits & 0xFFFFFF) << 8 | v.bytes[stencil_at + k];
        }
    return true;
}
} // namespace ps3::rsx::card
