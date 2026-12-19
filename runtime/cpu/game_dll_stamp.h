// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
// The variant a game's code library was built as, read from the file without loading it
// (game_dll.cpp's load check, build_queue.cpp's "Build all"). Its own file so that a test
// program can feed it made-up files (tools/gamedll_test).
#include <cstddef>
#include <filesystem>
#include <string>

// tools/build_game_dll.py compiles the library's stamp into it as text: "gen:<..> lib:<..>
// cpu:<variant>.<hash of its options>", ending in a zero byte. This reads EVERY stamp-shaped
// string in the file ("gen:" then printable characters holding " lib:", at most 256 of them,
// then a zero byte) and answers:
// - "fma3" when any of them names the fma3 variant (" cpu:fma3"), wherever it is in the file and
//   whatever other stamp-shaped text comes before or after it: text a code mod or a recipe puts
//   into the library can make a plain library look like fma3 (then it is built again, which is
//   harmless) but never an fma3 library look plain (which would crash on a processor without
//   FMA3 instead of asking for a build);
// - otherwise the first stamp's variant, without its hash ("plain");
// - "plain" for a stamp without a cpu: part (built before variants: never built with FMA3) and
//   for a file without any stamp;
// - "" when the file can't be opened.
std::string GameDll_FileVariant(const std::filesystem::path& file);

// The size of the blocks the file is read in (a stamp may straddle two; the test puts one there)
inline constexpr std::size_t GAME_DLL_STAMP_BLOCK = std::size_t(1) << 20;
