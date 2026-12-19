// SPDX-License-Identifier: GPL-3.0-or-later
// Pictures for the hub's game list of games whose code isn't built yet (a built game has the
// icon tools/game_icon.py made next to its code). GameCube discs carry a 96x32 banner in
// opening.bnr (the picture the GameCube's memory card screen shows); it is read from the
// installed files or the disc image and kept in the hub's library_art/<game ID>.rgba (raw
// pixels: no image codec needed, see ui_image.cpp). Wii channel icons are a layout of several
// pictures: the one tools/game_icon.py would pick (GameArt_DecodeWiiIcon). Xbox title images
// are in the executable: those come with a build for now.
#pragma once

#include <cstdint>
#include <filesystem>
#include <string>
#include <vector>

// The picture of a GameCube opening.bnr ("BNR1"/"BNR2"): 96x32 RGBA8, rows top to bottom
bool GameArt_DecodeBanner(const std::vector<uint8_t>& bnr, uint32_t& width, uint32_t& height, std::vector<uint8_t>& rgba);
// A Wii opening.bnr (IMET + U8): the Wii Menu icon's most telling picture, picked as
// tools/game_icon.py does (a texture named "logo" for the release's region, japan: a
// Japanese release, else the most colourful one)
bool GameArt_DecodeWiiIcon(const std::vector<uint8_t>& bnr, bool japan, uint32_t& width, uint32_t& height,
                           std::vector<uint8_t>& rgba);

// "file:<path>" of the game's kept picture (UiImage_Get), or "" when there is none yet
std::string GameArt_Url(const std::string& gameId);

// Makes the game's picture from its installed files (data: games/<game>/game/<ID>) or from a
// disc image, unless it already has one. Returns whether it has one now.
bool GameArt_FromInstall(const std::string& gameId, const std::filesystem::path& data);
bool GameArt_FromImage(const std::string& gameId, const std::filesystem::path& image);
