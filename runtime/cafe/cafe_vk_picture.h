// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
// One of the console's two screens as the Vulkan renderer sees it: an image to draw the finished picture
// into, and memory the CPU can read, from which it goes to cafe_screen.h. There is no window here.
#include <vector>

#include <vulkan/vulkan_core.h>

#include "cafe_screen.h"

class VulkanRenderer;
struct VkImageMemAllocation;

namespace cafe
{
class VkPicture
{
public:
    explicit VkPicture(Screen screen) : m_screen(screen) {}
    VkPicture(const VkPicture&) = delete;
    // All on the graphics thread.
    void SetSize(uint32 width, uint32 height) { m_wanted = { width, height }; }
    bool Prepare(VulkanRenderer& renderer);   // makes the image if there is none of that size; false: no size yet
    void Send(VulkanRenderer& renderer);      // adds the copy into readable memory to the current commands
    void HandOver(VulkanRenderer& renderer);  // shows the pictures whose commands are done
    void Cleanup();                           // the device must be idle

    VkImage image{};
    VkRenderPass renderPass{};                // (of one format, so it stays the same whatever the size)
    VkFramebuffer framebuffer{};
    VkExtent2D extent{};
    bool drawn = false;                       // something was drawn since the last Send

private:
    struct Copy
    {
        VkBuffer buffer{};
        VkDeviceMemory memory{};
        const uint8* pixels = nullptr;
        VkDeviceSize size = 0;
        uint64 commands = 0;                  // the command buffer that fills it
        uint64 order = 0;                     // 0: free
        VkExtent2D extent{};
    };
    Copy& FreeCopy(VulkanRenderer& renderer);
    void FreeImage();

    const Screen m_screen;
    VkDevice m_device{};
    VulkanRenderer* m_renderer = nullptr;
    VkExtent2D m_wanted{};
    VkImageView m_view{};
    VkImageMemAllocation* m_allocation = nullptr;
    Copy m_copies[3];
    uint64 m_order = 0;
};
}
