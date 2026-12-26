// SPDX-License-Identifier: GPL-3.0-or-later
#include "cafe_screen.h"

#include <algorithm>
#include <condition_variable>
#include <mutex>

namespace cafe
{
static std::mutex s_lock;
static std::condition_variable s_new;
static Picture s_pictures[2];

void ShowPicture(Screen screen, uint32 width, uint32 height, uint32 pitch, const uint8* pixels)
{
    std::lock_guard lock(s_lock);
    Picture& picture = s_pictures[(int)screen];
    picture.width = width;
    picture.height = height;
    picture.number++;
    picture.pixels.resize((size_t)width * height * 4);
    for (uint32 y = 0; y < height; y++) memcpy(&picture.pixels[(size_t)y * width * 4], pixels + (size_t)y * pitch * 4, (size_t)width * 4);
    s_new.notify_all();
}
bool TakePicture(Screen screen, Picture& into)
{
    std::lock_guard lock(s_lock);
    const Picture& picture = s_pictures[(int)screen];
    if (picture.number == into.number) return false;
    into = picture;
    return true;
}
bool WaitForPicture(Screen screen, Picture& into, int milliseconds)
{
    std::unique_lock lock(s_lock);
    const Picture& picture = s_pictures[(int)screen];
    s_new.wait_for(lock, std::chrono::milliseconds(milliseconds), [&] { return picture.number != into.number; });
    if (picture.number == into.number) return false;
    into = picture;
    return true;
}
void ForgetPictures()
{
    std::lock_guard lock(s_lock);
    for (Picture& picture : s_pictures) picture = {};
}

PadPlace PlaceOfPad(const Picture& television)
{
    PadPlace p;
    p.width = std::max(television.width * 2 / 5, 1u);
    p.height = std::max(p.width * 9 / 16, 1u);           // (the GamePad's screen: 854 x 480)
    p.height = std::min(p.height, std::max(television.height, 1u));
    p.x = television.width;
    p.y = television.height - p.height;
    p.allWidth = television.width + p.width;
    p.allHeight = television.height;
    return p;
}
PadPlace DrawBoth(const Picture& television, const Picture& pad, std::vector<uint8>& into)
{
    const PadPlace p = PlaceOfPad(television);
    const size_t stride = (size_t)p.allWidth * 4;
    into.resize(stride * p.allHeight);
    const auto turned = [](uint8* to, const uint8* from) { to[0] = from[2]; to[1] = from[1]; to[2] = from[0]; to[3] = 0xFF; };
    for (uint32 y = 0; y < p.allHeight; y++)
    {
        uint8* row = &into[y * stride];
        const uint8* from = &television.pixels[(size_t)y * television.width * 4];
        for (uint32 x = 0; x < television.width; x++) turned(row + x * 4, from + x * 4);
        if (y >= p.y) continue;
        constexpr uint8 kBlack[3] = {};
        for (uint32 x = p.x; x < p.allWidth; x++) turned(row + x * 4, kBlack);
    }
    // the GamePad's: between the four nearest pixels, in 256ths
    const auto along = [](uint32 at, uint32 size, uint32 of) {
        const sint64 where = ((sint64)(2 * at + 1) * of * 128) / size - 128;
        return (uint32)std::clamp<sint64>(where, 0, (sint64)(of - 1) * 256);
    };
    if (!pad.width || !pad.height) return p;
    for (uint32 y = 0; y < p.height; y++)
    {
        const uint32 sy = along(y, p.height, pad.height), y0 = sy >> 8, y1 = std::min(y0 + 1, pad.height - 1), fy = sy & 255;
        const uint8* upper = &pad.pixels[(size_t)y0 * pad.width * 4];
        const uint8* lower = &pad.pixels[(size_t)y1 * pad.width * 4];
        uint8* row = &into[(p.y + y) * stride + (size_t)p.x * 4];
        for (uint32 x = 0; x < p.width; x++)
        {
            const uint32 sx = along(x, p.width, pad.width), x0 = (sx >> 8) * 4, x1 = std::min((sx >> 8) + 1, pad.width - 1) * 4, fx = sx & 255;
            uint8 mixed[3];
            for (uint32 c = 0; c < 3; c++)
                mixed[c] = (uint8)(((upper[x0 + c] * (256 - fx) + upper[x1 + c] * fx) * (256 - fy) + (lower[x0 + c] * (256 - fx) + lower[x1 + c] * fx) * fy) >> 16);
            turned(row + x * 4, mixed);
        }
    }
    return p;
}
}
