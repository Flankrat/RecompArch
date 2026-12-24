// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
namespace CafeSystem
{
uint64 GetForegroundTitleId();       // the game's number (cafe_graphics.cpp)
// Games Cemu treats in a way of their own; the numbers are those in its CafeSystem.cpp (cf79c586)
enum class TitleCompatibility { Default, TekkenTagTournament2 };
inline TitleCompatibility GetForegroundTitleCompatibility()
{
    const uint64 title = GetForegroundTitleId();
    return title == 0x0005000010100600 || title == 0x000500001010F800 || title == 0x0005000010110000 ? TitleCompatibility::TekkenTagTournament2
                                                                                                     : TitleCompatibility::Default;
}
inline uint32 GetRPXHashBase() { return 0; }
inline bool IsTitleRunning() { return true; }
}
