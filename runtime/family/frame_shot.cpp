// SPDX-License-Identifier: GPL-3.0-or-later
// Screenshots of a console family's game (frame_shot.h).
#include "family/frame_shot.h"
#include "log.h"
#include "notices.h"
#include "platform/image.h"

#include <cstring>
#include <string>
#include <utility>

#ifdef __ANDROID__
void Android_ScreenshotSaved(const std::string& path);   // platform/android/jni.cpp
#endif

namespace
{
std::string Utf8(const std::filesystem::path& p)
{
    const std::u8string u = p.u8string();
    return std::string(u.begin(), u.end());
}
}   // namespace

bool FrameShot_Rgba(const uint8_t* rows, size_t size, size_t pitch, uint32_t w, uint32_t h, FramePixels kind,
                    std::vector<uint32_t>& rgba)
{
    if (!rows || !w || !h || kind == FramePixels::Unknown || pitch < (size_t)w * 4 || size < pitch * (h - 1) + (size_t)w * 4)
        return false;
    rgba.resize((size_t)w * h);
    for (uint32_t y = 0; y < h; y++)
        for (uint32_t x = 0; x < w; x++)
        {
            uint32_t v;
            std::memcpy(&v, rows + pitch * y + (size_t)x * 4, 4);
            uint32_t r = v & 0xFF, g = v >> 8 & 0xFF, b = v >> 16 & 0xFF;
            if (kind == FramePixels::Bgra8) std::swap(r, b);
            else if (kind == FramePixels::Rgb10A2)
            {
                // (0..1023 to 0..255, rounded)
                auto to8 = [](uint32_t c) { return ((c & 0x3FF) * 255 + 511) / 1023; };
                r = to8(v), g = to8(v >> 10), b = to8(v >> 20);
            }
            rgba[(size_t)y * w + x] = r | g << 8 | b << 16 | 0xFF000000u;
        }
    return true;
}

void FrameShot_Save(const std::filesystem::path& file, uint32_t w, uint32_t h, const std::vector<uint32_t>& rgba)
{
    Image_Init();   // (the PNG writer, on this thread)
    if (rgba.size() < (size_t)w * h || !Image_SavePNG(file, w, h, rgba.data())) return FrameShot_Failed(file);
    LOG_INFO("screenshot: {} ({}x{})", Utf8(file), w, h);
#ifdef __ANDROID__
    Android_ScreenshotSaved(file.string());   // (into the phone's pictures; the app says so itself)
#else
    Notice_Post(NoticeKind::Info, "Screenshot saved", Utf8(file));
#endif
}

void FrameShot_Failed(const std::filesystem::path& file)
{
    LOG_WARN("screenshot: cannot write {}", Utf8(file));
    Notice_Post(NoticeKind::Warning, "Screenshot not saved", "Couldn't write " + Utf8(file));
}
