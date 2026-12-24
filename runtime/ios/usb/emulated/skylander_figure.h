// Copyright 2023 Dolphin Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later
// From Dolphin (Source/Core/Core/IOS/USB/Emulated/Skylanders/SkylanderFigure.h), ported to RecompArch's IOS
// through usb_compat.h; kept close to Dolphin's.

#pragma once

#include <cstddef>
#include <memory>

#include "../figure_file.h"
#include "../usb_compat.h"

namespace IOS::HLE::USB
{
constexpr std::size_t BLOCK_COUNT = 0x40;
constexpr std::size_t BLOCK_SIZE = 0x10;
constexpr std::size_t FIGURE_SIZE = BLOCK_COUNT * BLOCK_SIZE;

class SkylanderFigure
{
public:
  explicit SkylanderFigure(std::shared_ptr<FigureFile> file);

  void Save();
  void Close();
  bool FileIsOpen() const;

  void GetBlock(u8 index, u8* dest) const;
  void SetBlock(u8 block, const u8* buf);

private:
  std::shared_ptr<FigureFile> m_sky_file;  // (RecompArch: it holds the figure's bytes too)
  bool m_open = true;
};
}  // namespace IOS::HLE::USB
