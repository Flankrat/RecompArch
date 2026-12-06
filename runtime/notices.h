// SPDX-License-Identifier: GPL-2.0-only
#pragma once
// Short notices shown over the game for a few seconds, as Dolphin's on-screen messages:
// RetroAchievements (an achievement unlocked, the game's set loaded, why achievements are off)
// and the interpreter-fallback notice. Posted from any thread; the in-game overlay shows them
// (ui/overlay.cpp, Direct3D 11), the Android app as a toast; every notice is logged too. A
// renderer without an overlay yet (Vulkan, OpenGL on the desktop) has them in the log only.
#include <cstdint>
#include <string>
#include <vector>

enum class NoticeKind
{
    Info,          // (blue border)
    Achievement,   // an achievement unlocked (gold border)
    Warning,       // something the player should know (amber border)
};

struct Notice
{
    NoticeKind kind = NoticeKind::Info;
    std::string title;
    std::string text;
    // a picture beside the text (an achievement's badge), RGBA8, rows top to bottom; none if empty
    uint32_t imageW = 0, imageH = 0;
    std::vector<uint8_t> image;
};

void Notice_Post(NoticeKind kind, const std::string& title, const std::string& text);
// The same with a picture from the web (an achievement's badge, a PNG): downloaded and decoded
// on a thread of its own, then posted (without the picture if that fails), so the caller (the
// game's CPU thread, for an unlock) never waits. Android: the text only (a toast).
void Notice_PostImage(NoticeKind kind, const std::string& title, const std::string& text, const std::string& imageUrl);
// The overlay: the oldest notice not taken yet (false: none)
bool Notice_Take(Notice& out);
