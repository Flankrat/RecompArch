// Copyright 2023 Dolphin Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later
// From Dolphin (Source/Core/Core/IOS/USB/Emulated/Skylanders/SkylanderFigure.cpp), ported to RecompArch's IOS
// through usb_compat.h; kept close to Dolphin's. Dolphin's code that makes new figure files, reads what is in
// one and edits it is left out: RecompArch puts the player's own files on the portal, as they are.

#include "../emulated/skylander_figure.h"

#include <utility>

#include "../usb_compat.h"

namespace IOS::HLE::USB
{
SkylanderFigure::SkylanderFigure(std::shared_ptr<FigureFile> file) : m_sky_file{std::move(file)}
{
}

// (RecompArch: only what the game changed and couldn't be written before)
void SkylanderFigure::Save()
{
  m_sky_file->Save();
}

void SkylanderFigure::GetBlock(u8 index, u8* dest) const
{
  m_sky_file->Read(index * BLOCK_SIZE, dest, BLOCK_SIZE);
}

void SkylanderFigure::Close()
{
  m_open = false;
}

// (RecompArch: into the file at once. The game may still ask for a figure for a moment after it came off:
// it can be read then, but the file is the player's again)
void SkylanderFigure::SetBlock(u8 block, const u8* buf)
{
  if (m_open)
    m_sky_file->Write(block * BLOCK_SIZE, buf, BLOCK_SIZE);
}

bool SkylanderFigure::FileIsOpen() const
{
  return m_open;
}
}  // namespace IOS::HLE::USB
