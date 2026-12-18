// SPDX-License-Identifier: GPL-2.0-or-later
// A game drawn inside the hub's window through shared textures (platform/embed.h): Windows
// only so far; here a game always has a window of its own.
#include "../embed.h"

std::string Embed_TextureName(const std::string&, uint32_t, int) { return {}; }
std::string Embed_Create(EmbedShared**) { return {}; }
bool Embed_Open(const std::string&, EmbedShared**) { return false; }
void Embed_SignalFrame() {}
bool Embed_WaitFrame(uint32_t) { return false; }
void Embed_Close() {}
void Embed_Leave() {}
bool Embed_Active() { return false; }
const std::string& Embed_Name() { static std::string none; return none; }
EmbedShared* Embed_Block() { return nullptr; }
