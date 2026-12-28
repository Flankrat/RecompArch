// SPDX-License-Identifier: GPL-3.0-or-later
// A console's screens in one picture (screens_draw.h).
#include "family/screens_draw.h"

#include <algorithm>
#include <cmath>
#include <cstring>

ScreensMode Screens_ModeOf(const std::string& text)
{
    static const struct { const char* text; ScreensMode mode; } kModes[] = {
        { "windows", ScreensMode::Windows }, { "beside", ScreensMode::Beside },   { "corner", ScreensMode::Corner },     { "stacked", ScreensMode::Stacked },
        { "side", ScreensMode::SideBySide }, { "tv", ScreensMode::MainOnly },     { "gamepad", ScreensMode::SecondOnly },
    };
    for (const auto& m : kModes)
        if (text == m.text) return m.mode;
    return ScreensMode::Automatic;
}

ScreensMode Screens_Resolve(ScreensMode mode, bool phone, bool hidden, int monitors)
{
    if (phone && (mode == ScreensMode::Automatic || mode == ScreensMode::Windows)) return ScreensMode::MainOnly;
    if (mode != ScreensMode::Automatic) return mode;
    return monitors >= 2 && !hidden ? ScreensMode::Windows : ScreensMode::Beside;       // (a hidden test run: both in the one picture it saves)
}

ScreensPlan Screens_Plan(ScreensMode mode, bool swapped, const std::vector<ScreenDesc>& screens, const std::vector<ScreenPicture>& pictures, int windowW,
                         int windowH)
{
    ScreensPlan plan;
    std::vector<ScreenDesc> shown = screens;
    for (size_t i = 0; i < shown.size(); i++) shown[i].visible = shown[i].visible && i < pictures.size() && pictures[i].width && pictures[i].height;
    const int other = shown.size() > 1 && shown[1].visible ? 1 : 0;
    const bool second = (mode == ScreensMode::SecondOnly) != swapped;
    plan.options.main = second ? other : 0;
    int main = plan.options.main;
    if (main >= (int)shown.size() || !shown[main].visible)
    {
        main = -1;
        for (size_t i = 0; i < shown.size() && main < 0; i++)
            if (shown[i].visible) main = (int)i;
        if (main < 0) return plan;
        plan.options.main = main;
    }
    const ScreenPicture& large = pictures[main];
    const int more = (int)std::count_if(shown.begin(), shown.end(), [](const ScreenDesc& s) { return s.visible; }) - 1;
    if (mode == ScreensMode::MainOnly || mode == ScreensMode::SecondOnly || mode == ScreensMode::Windows) plan.options.layout = ScreenLayout::OneOnly;
    else if (mode == ScreensMode::Corner) plan.options.layout = ScreenLayout::PictureInPicture;
    else if (mode == ScreensMode::Stacked) plan.options.layout = ScreenLayout::Stacked;
    else if (mode == ScreensMode::SideBySide) plan.options.layout = ScreenLayout::SideBySide;
    else if (more > 0)
    {
        // Beside: 2/5 of the large one's width for the others, from the bottom up
        plan.options.layout = ScreenLayout::OneLarge;
        const uint32_t strip = std::max(large.width * 2 / 5, 1u);
        plan.width = large.width + strip;
        plan.height = large.height;
        plan.rects.resize(shown.size());
        plan.rects[main] = { 0, 0, (float)large.width, (float)large.height, 0 };
        float bottom = (float)plan.height;
        for (size_t i = 0; i < shown.size(); i++)
        {
            if ((int)i == main || !shown[i].visible) continue;
            const float h = std::max(std::floor(std::min(std::round(strip * shown[i].height / shown[i].width), (float)plan.height / more)), 1.0f);
            const float w = std::max(std::round(std::min((float)strip, h * shown[i].width / shown[i].height)), 1.0f);
            bottom -= h;
            plan.rects[i] = { (float)plan.width - w, std::max(bottom, 0.0f), w, h, 0 };
        }
        return plan;
    }
    else plan.options.layout = ScreenLayout::OneOnly;

    if (plan.options.layout == ScreenLayout::OneOnly || more == 0)
    {
        plan.width = large.width, plan.height = large.height;
        plan.rects.resize(shown.size());
        plan.rects[main] = { 0, 0, (float)large.width, (float)large.height, 0 };
        return plan;
    }
    // the window's shape, as large as makes the main screen its own size; at most about 4K, and never so flat or tall that a side is nothing
    float w = windowW > 0 && windowH > 0 ? (float)windowW : 16.0f, h = windowW > 0 && windowH > 0 ? (float)windowH : 9.0f;
    w = std::clamp(w, h / 8, h * 8);
    const std::vector<ScreenRect> unit = Screens_Layout(shown, w, h, plan.options);
    if (!(unit[main].w > 0)) return plan;
    const float scale = std::min({ large.width / unit[main].w, 3840 / w, 3840 / h });
    plan.width = (uint32_t)std::max(1L, std::lround(w * scale));
    plan.height = (uint32_t)std::max(1L, std::lround(h * scale));
    plan.rects = Screens_Layout(shown, (float)plan.width, (float)plan.height, plan.options);
    for (ScreenRect& r : plan.rects)       // (whole pixels, inside the picture)
    {
        if (!(r.w > 0)) continue;
        const float x0 = std::clamp(std::round(r.x), 0.0f, plan.width - 1.0f), y0 = std::clamp(std::round(r.y), 0.0f, plan.height - 1.0f);
        r.w = std::clamp(std::round(r.w), 1.0f, plan.width - x0);
        r.h = std::clamp(std::round(r.h), 1.0f, plan.height - y0);
        r.x = x0, r.y = y0;
    }
    return plan;
}

namespace
{
// One screen at its place: as it is where the sizes agree, else each point between the four nearest pixels, in 256ths
void DrawOne(const ScreenPicture& from, const ScreenRect& r, std::vector<uint8_t>& into, uint32_t allWidth)
{
    const uint32_t x0 = (uint32_t)r.x, y0 = (uint32_t)r.y, w = (uint32_t)r.w, h = (uint32_t)r.h;
    const size_t stride = (size_t)allWidth * 4, own = (size_t)from.width * 4;
    if (w == from.width && h == from.height)
    {
        for (uint32_t y = 0; y < h; y++) std::memcpy(&into[(y0 + y) * stride + (size_t)x0 * 4], &from.pixels[y * own], own);
        return;
    }
    struct Between { uint32_t first, second, part; };
    const auto along = [](uint32_t at, uint32_t size, uint32_t of) -> Between {
        const int64_t where = std::clamp<int64_t>((int64_t)(2 * (uint64_t)at + 1) * of * 128 / size - 128, 0, (int64_t)(of - 1) * 256);
        const uint32_t first = (uint32_t)(where >> 8);
        return { first, std::min(first + 1, of - 1), (uint32_t)(where & 255) };
    };
    std::vector<Between> columns(w);
    for (uint32_t x = 0; x < w; x++) columns[x] = along(x, w, from.width);
    for (uint32_t y = 0; y < h; y++)
    {
        const Between row = along(y, h, from.height);
        const uint8_t *upper = &from.pixels[row.first * own], *lower = &from.pixels[row.second * own];
        uint8_t* to = &into[(y0 + y) * stride + (size_t)x0 * 4];
        for (uint32_t x = 0; x < w; x++, to += 4)
        {
            const Between& c = columns[x];
            const uint8_t *a = upper + (size_t)c.first * 4, *b = upper + (size_t)c.second * 4, *d = lower + (size_t)c.first * 4, *e = lower + (size_t)c.second * 4;
            for (int k = 0; k < 4; k++)
                to[k] = (uint8_t)(((a[k] * (256 - c.part) + b[k] * c.part) * (256 - row.part) + (d[k] * (256 - c.part) + e[k] * c.part) * row.part) >> 16);
        }
    }
}
}  // namespace

void Screens_Draw(const ScreensPlan& plan, const std::vector<ScreenPicture>& pictures, std::vector<uint8_t>& into)
{
    const size_t size = (size_t)plan.width * plan.height * 4;
    into.resize(size);
    const auto place = [&](size_t i) { return i < plan.rects.size() && i < pictures.size() && plan.rects[i].w > 0 && plan.rects[i].h > 0; };
    const size_t main = (size_t)plan.options.main;
    const bool covers = place(main) && plan.rects[main].w == (float)plan.width && plan.rects[main].h == (float)plan.height;
    if (!covers) std::memset(into.data(), 0, size);
    // the large one first: the small ones may lie on it
    if (place(main)) DrawOne(pictures[main], plan.rects[main], into, plan.width);
    for (size_t i = 0; i < pictures.size(); i++)
        if (i != main && place(i)) DrawOne(pictures[i], plan.rects[i], into, plan.width);
}
