/* SPDX-License-Identifier: GPL-3.0-or-later */
/* A renderer that draws nothing (ares_stub/n64/vulkan/vulkan.hpp): for tests without a graphics card. */
#include <n64/n64.hpp>

namespace ares::Nintendo64 {

Vulkan vulkan;

//the memory's ninth bits, which only the RDP and the VI see, belong to the renderer
static u8 ninthBits[8_MiB / 2];

auto Vulkan::load(Node::Object) -> bool { rdram.hidden.data = ninthBits; return enable = false; }
auto Vulkan::unload() -> void { rdram.hidden.data = nullptr; }
auto Vulkan::render() -> bool { return false; }
auto Vulkan::frame() -> void {}
auto Vulkan::writeWord(u32, u32) -> void {}
auto Vulkan::scanoutAsync(bool) -> bool { return false; }
auto Vulkan::mapScanoutRead(const u8*& rgba, u32& width, u32& height) -> void { rgba = nullptr; width = height = 0; }
auto Vulkan::unmapScanoutRead() -> void {}
auto Vulkan::endScanout() -> void {}
auto Vulkan::crashed() -> const char* { return nullptr; }

}
