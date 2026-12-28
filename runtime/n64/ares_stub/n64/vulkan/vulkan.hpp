/* SPDX-License-Identifier: GPL-3.0-or-later */
/* The one place where the N64's drawing chip meets a renderer. The names are the ones ares's hardware code calls
 * (ares/n64/vulkan/vulkan.hpp, ISC), so its files need no change. n64_renderer_none.cpp is the renderer that draws
 * nothing: pictures the processor itself writes into memory are still shown. */
#pragma once

namespace ares::Nintendo64 {

struct Vulkan {
  auto load(Node::Object) -> bool;
  auto unload() -> void;
  auto render() -> bool;                                    //the commands the RDP has been given
  auto frame() -> void;
  auto writeWord(u32 address, u32 data) -> void;            //a video interface register was written
  auto scanoutAsync(bool field) -> bool;
  auto mapScanoutRead(const u8*& rgba, u32& width, u32& height) -> void;
  auto unmapScanoutRead() -> void;
  auto endScanout() -> void;
  auto crashed() -> const char*;

  bool enable = false;
  bool disableVideoInterfaceProcessing = false;
  bool weaveDeinterlacing = false;
  u32  internalUpscale = 1;
  bool supersampleScanout = false;
  u32  outputUpscale = 1;
};

extern Vulkan vulkan;

}
