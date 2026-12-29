// SPDX-License-Identifier: GPL-3.0-or-later
// The save file of a cartridge in an integrated GBA (gba_core.cpp).
//
// mGBA's own way is to map the file into memory: the game writes straight into it. When the disk is
// full (or the network folder gone) the system can't tell the program that such a write failed, it
// ends it: with a bus error on Linux, an in-page error on Windows. Here the game writes into
// ordinary memory, and that goes to disk whenever mGBA says that a save is complete, and when the
// cartridge is taken out: to a file beside it first, then renamed, so a full disk never costs the
// old save either. If it can't be written the game goes on, and it's tried again at the next save.
#pragma once
#include <filesystem>
#include <functional>

#include "platform/save_file.h"

struct VFile;

// A save for mCore::loadSave, which closes it. No file yet: an empty one, written when there is
// something to save. nullptr: there is one that can't be read, or that is no save by its size
// (over 1 MB); it's left alone.
// told: called when writing fails (false), and when it works again (true).
// found: called when an earlier session left a newer save that another program had kept from its place.
VFile* GbaSave_Open(const std::filesystem::path& path, std::function<void(bool written)> told = {},
                    std::function<void(const SaveFileFound&)> found = {});
