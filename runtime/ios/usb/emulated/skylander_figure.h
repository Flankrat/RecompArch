// Copyright 2023 Dolphin Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later
// From Dolphin (Source/Core/Core/IOS/USB/Emulated/Skylanders/SkylanderFigure.h), ported to RecompArch's IOS
// through usb_compat.h; kept close to Dolphin's.

#pragma once

#include <array>
#include <cstddef>

#include "../usb_compat.h"

namespace IOS::HLE::USB
{
constexpr std::size_t BLOCK_COUNT = 0x40;
constexpr std::size_t BLOCK_SIZE = 0x10;
constexpr std::size_t FIGURE_SIZE = BLOCK_COUNT * BLOCK_SIZE;

class SkylanderFigure
{
public:
  explicit SkylanderFigure(File::IOFile file);

  void Save();
  void Close();
  bool FileIsOpen() const;

  void GetBlock(u8 index, u8* dest) const;
  void SetBlock(u8 block, const u8* buf);

private:
  File::IOFile m_sky_file;
  std::array<u8, FIGURE_SIZE> m_data{};
};
}  // namespace IOS::HLE::USB
