// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
// The Wii common key, which the player supplies (player_key.h: asking, checking and storing it).
// Wii discs are encrypted with title keys that are themselves encrypted with the Wii's common
// key, so installing an encrypted Wii disc image needs it. GameCube discs need none. The disc
// reader (nod, a build without built-in keys) gets it before every disc is opened.
#include "player_key.h"

// Stores a checked key and hands it to the disc reader (false: not the key, or not written)
bool WiiKey_Save(const KeyBytes& key, std::string& error);
// Hands the stored key (if any) to the disc reader; called before a disc image is opened
void WiiKey_Apply();
