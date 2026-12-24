// Copyright 2023 Dolphin Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later
// From Dolphin (Source/Core/Core/IOS/USB/Emulated/Skylanders/SkylanderFigure.cpp), ported to RecompArch's IOS
// through usb_compat.h; kept close to Dolphin's. Dolphin's code that makes new figure files, reads what is in
// one and edits it is left out: RecompArch puts the player's own files on the portal, as they are.

#include "../emulated/skylander_figure.h"

#include <cstring>
#include <utility>

#include "../usb_compat.h"

namespace IOS::HLE::USB
{
SkylanderFigure::SkylanderFigure(File::IOFile file) : m_sky_file{std::move(file)}
{
  m_sky_file.Seek(0, File::SeekOrigin::Begin);
  m_sky_file.ReadBytes(m_data.data(), m_data.size());
}

void SkylanderFigure::Save()
{
  m_sky_file.Seek(0, File::SeekOrigin::Begin);
  m_sky_file.WriteBytes(m_data.data(), FIGURE_SIZE);
  // (RecompArch: into the file at once. The same file put on again is read from the disk, and a game that
  // ends without taking its figures off must not lose what it saved)
  m_sky_file.Flush();
}

void SkylanderFigure::GetBlock(u8 index, u8* dest) const
{
  memcpy(dest, m_data.data() + (index * BLOCK_SIZE), BLOCK_SIZE);
}

void SkylanderFigure::Close()
{
  m_sky_file.Close();
}

void SkylanderFigure::SetBlock(u8 block, const u8* buf)
{
  memcpy(m_data.data() + (block * BLOCK_SIZE), buf, BLOCK_SIZE);
}

bool SkylanderFigure::FileIsOpen() const
{
  return m_sky_file.IsOpen();
}
}  // namespace IOS::HLE::USB
