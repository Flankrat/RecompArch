// SPDX-License-Identifier: GPL-3.0-or-later
#include "cafe_vk_picture.h"

#include "Cafe/HW/Latte/Renderer/Vulkan/VulkanRenderer.h"

namespace cafe
{
static constexpr VkFormat kFormat = VK_FORMAT_R8G8B8A8_UNORM;     // as cafe_screen.h has it

static void Must(VkResult result, const char* what)
{
    if (result != VK_SUCCESS) throw std::runtime_error(std::format("Vulkan can't make {} (error {})", what, (int)result));
}

bool VkPicture::Prepare(VulkanRenderer& renderer)
{
    if (image && extent.width == m_wanted.width && extent.height == m_wanted.height) return true;
    if (m_wanted.width == 0 || m_wanted.height == 0) return false;
    m_renderer = &renderer;
    m_device = renderer.GetLogicalDevice();
    if (image)
    {
        renderer.SubmitCommandBuffer();
        renderer.WaitDeviceIdle();
        FreeImage();
    }
    extent = m_wanted;

    VkImageCreateInfo imageInfo{ VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO };
    imageInfo.imageType = VK_IMAGE_TYPE_2D;
    imageInfo.format = kFormat;
    imageInfo.extent = { extent.width, extent.height, 1 };
    imageInfo.mipLevels = imageInfo.arrayLayers = 1;
    imageInfo.samples = VK_SAMPLE_COUNT_1_BIT;
    imageInfo.usage = VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT;
    Must(vkCreateImage(m_device, &imageInfo, nullptr, &image), "the picture");
    m_allocation = renderer.GetMemoryManager()->imageMemoryAllocate(image);

    VkImageViewCreateInfo viewInfo{ VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO };
    viewInfo.image = image;
    viewInfo.viewType = VK_IMAGE_VIEW_TYPE_2D;
    viewInfo.format = kFormat;
    viewInfo.subresourceRange = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1 };
    Must(vkCreateImageView(m_device, &viewInfo, nullptr, &m_view), "the picture's view");

    if (!renderPass)
    {
        VkAttachmentDescription color{};
        color.format = kFormat;
        color.samples = VK_SAMPLE_COUNT_1_BIT;
        color.loadOp = VK_ATTACHMENT_LOAD_OP_DONT_CARE;           // (every use fills the whole picture)
        color.storeOp = VK_ATTACHMENT_STORE_OP_STORE;
        color.stencilLoadOp = VK_ATTACHMENT_LOAD_OP_DONT_CARE;
        color.stencilStoreOp = VK_ATTACHMENT_STORE_OP_DONT_CARE;
        color.initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;
        color.finalLayout = VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL;
        const VkAttachmentReference reference{ 0, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL };
        VkSubpassDescription subpass{};
        subpass.pipelineBindPoint = VK_PIPELINE_BIND_POINT_GRAPHICS;
        subpass.colorAttachmentCount = 1;
        subpass.pColorAttachments = &reference;
        const VkSubpassDependency dependencies[2] = {
            // the last picture's copy is over before this one is drawn, and the copy waits for the drawing
            { VK_SUBPASS_EXTERNAL, 0, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT,
              VK_ACCESS_TRANSFER_READ_BIT | VK_ACCESS_TRANSFER_WRITE_BIT, VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT, 0 },
            { 0, VK_SUBPASS_EXTERNAL, VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT,
              VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT, VK_ACCESS_TRANSFER_READ_BIT, 0 },
        };
        VkRenderPassCreateInfo passInfo{ VK_STRUCTURE_TYPE_RENDER_PASS_CREATE_INFO };
        passInfo.attachmentCount = passInfo.subpassCount = 1;
        passInfo.pAttachments = &color;
        passInfo.pSubpasses = &subpass;
        passInfo.dependencyCount = 2;
        passInfo.pDependencies = dependencies;
        Must(vkCreateRenderPass(m_device, &passInfo, nullptr, &renderPass), "the picture's render pass");
    }

    VkFramebufferCreateInfo framebufferInfo{ VK_STRUCTURE_TYPE_FRAMEBUFFER_CREATE_INFO };
    framebufferInfo.renderPass = renderPass;
    framebufferInfo.attachmentCount = 1;
    framebufferInfo.pAttachments = &m_view;
    framebufferInfo.width = extent.width;
    framebufferInfo.height = extent.height;
    framebufferInfo.layers = 1;
    Must(vkCreateFramebuffer(m_device, &framebufferInfo, nullptr, &framebuffer), "the picture's framebuffer");
    drawn = false;
    return true;
}

VkPicture::Copy& VkPicture::FreeCopy(VulkanRenderer& renderer)
{
    Copy* oldest = &m_copies[0];
    for (Copy& copy : m_copies)
        if (copy.order < oldest->order) oldest = &copy;
    if (oldest->order)                        // the PC's graphics card is that far behind: wait for it
    {
        renderer.WaitCommandBufferFinished(oldest->commands);
        HandOver(renderer);
    }
    const VkDeviceSize size = (VkDeviceSize)extent.width * extent.height * 4;
    if (oldest->size < size)
    {
        VKRMemoryManager& memory = *renderer.GetMemoryManager();
        if (oldest->buffer) memory.DeleteBuffer(oldest->buffer, oldest->memory);
        *oldest = {};
        const VkMemoryPropertyFlags readable = VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT;
        if (!memory.CreateBuffer(size, VK_BUFFER_USAGE_TRANSFER_DST_BIT, readable | VK_MEMORY_PROPERTY_HOST_CACHED_BIT, oldest->buffer, oldest->memory) &&
            !memory.CreateBuffer(size, VK_BUFFER_USAGE_TRANSFER_DST_BIT, readable, oldest->buffer, oldest->memory))
            throw std::runtime_error("Vulkan has no memory the picture can be read from");
        void* mapped = nullptr;
        Must(vkMapMemory(m_device, oldest->memory, 0, VK_WHOLE_SIZE, 0, &mapped), "the picture readable");
        oldest->pixels = (const uint8*)mapped;
        oldest->size = size;
    }
    return *oldest;
}

void VkPicture::Send(VulkanRenderer& renderer)
{
    if (!drawn) return;                       // (nothing new: the last picture stays)
    drawn = false;
    Copy& copy = FreeCopy(renderer);
    const VkCommandBuffer commands = renderer.CommandsOutsideRenderPass();
    VkBufferImageCopy region{};
    region.imageSubresource = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1 };
    region.imageExtent = { extent.width, extent.height, 1 };
    vkCmdCopyImageToBuffer(commands, image, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, copy.buffer, 1, &region);
    VkMemoryBarrier barrier{ VK_STRUCTURE_TYPE_MEMORY_BARRIER };
    barrier.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
    barrier.dstAccessMask = VK_ACCESS_HOST_READ_BIT;
    vkCmdPipelineBarrier(commands, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_HOST_BIT, 0, 1, &barrier, 0, nullptr, 0, nullptr);
    copy.commands = renderer.GetCurrentCommandBufferId();
    copy.extent = extent;
    copy.order = ++m_order;
}

void VkPicture::HandOver(VulkanRenderer& renderer)
{
    for (;;)
    {
        Copy* next = nullptr;                 // the oldest first
        for (Copy& copy : m_copies)
            if (copy.order && (!next || copy.order < next->order)) next = &copy;
        if (!next || !renderer.HasCommandBufferFinished(next->commands)) return;
        ShowPicture(m_screen, next->extent.width, next->extent.height, next->extent.width, next->pixels);
        next->order = 0;
    }
}

void VkPicture::FreeImage()
{
    if (!image) return;
    vkDestroyFramebuffer(m_device, framebuffer, nullptr);
    vkDestroyImageView(m_device, m_view, nullptr);
    vkDestroyImage(m_device, image, nullptr);
    m_renderer->GetMemoryManager()->imageMemoryFree(m_allocation);
    framebuffer = {};
    m_view = {};
    image = {};
    m_allocation = nullptr;
    extent = {};
}

void VkPicture::Cleanup()
{
    FreeImage();
    if (renderPass) vkDestroyRenderPass(m_device, renderPass, nullptr);
    renderPass = {};
    for (Copy& copy : m_copies)
    {
        if (copy.buffer) m_renderer->GetMemoryManager()->DeleteBuffer(copy.buffer, copy.memory);
        copy = {};
    }
    m_wanted = {};
}
}
