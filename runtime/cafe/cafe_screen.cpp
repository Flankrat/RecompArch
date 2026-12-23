// SPDX-License-Identifier: GPL-3.0-or-later
#include "cafe_screen.h"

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
}
