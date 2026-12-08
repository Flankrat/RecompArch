// SPDX-License-Identifier: GPL-2.0-only
#pragma once
// Box art (case covers) for the hub's game list, as Dolphin's "Download Game Covers from
// GameTDB.com": GameCube and Wii cover scans from art.gametdb.com, downloaded once on a
// worker thread and kept in the user folder's covers/<game ID>.png. Only while
// Config::gameCovers is on (View > Box art); a game GameTDB has no cover for is noted
// (covers/<ID>.none) and asked again after two weeks.

#include <string>

// "file:<path>" of the game's cover (for UiImage_Get) once it is here, else "" (asks for it
// in the background the first time, when covers are on). gameId: the 6-letter disc ID.
std::string Covers_Url(const std::string& gameId);
