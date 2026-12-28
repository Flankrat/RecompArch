// SPDX-License-Identifier: GPL-3.0-or-later
// A console's two screens for the player (screens_host.h).
#include "family/screens_host.h"
#include "config.h"
#include "family/family_core.h"
#include "family/screens_draw.h"
#include "log.h"
#include "platform/second_window.h"
#include "platform/window.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstring>
#include <mutex>
#include <string>
#include <vector>

namespace
{
#ifdef __ANDROID__
constexpr bool kPhone = true;
#else
constexpr bool kPhone = false;
#endif
using Clock = std::chrono::steady_clock;

std::atomic<bool> s_ask{ true };             // the setting is to be looked up (again)
std::atomic<bool> s_swapped{ false };
std::atomic<uint32_t> s_count{ 0 };          // screens with a picture

std::mutex s_lock;                           // all below
std::vector<ScreenDesc> s_screens;
std::vector<std::string> s_names;
std::vector<ScreenPicture> s_pictures;
ScreensMode s_mode = ScreensMode::Beside;
ScreensPlan s_plan;                          // of the picture handed over last
std::vector<uint8_t> s_together;
Clock::time_point s_shown{};
int s_held = -1;                             // the screen the pointer was pressed on; -2: beside all of them

const char* NameOf(ScreensMode mode)
{
    switch (mode)
    {
    case ScreensMode::Windows: return "a window each";
    case ScreensMode::Beside: return "the second beside the first";
    case ScreensMode::Corner: return "the second in a corner";
    case ScreensMode::Stacked: return "one above the other";
    case ScreensMode::SideBySide: return "side by side";
    case ScreensMode::SecondOnly: return "the second only";
    default: return "the first only";
    }
}

// (holding s_lock)
void LookUpMode(const RaHost* host)
{
    if (!s_ask.exchange(false)) return;
    const RaFamily* family = Family_Active();
    const char* text = family ? host->setting(host, (std::string(family->id) + ".display").c_str()) : nullptr;
    const ScreensMode wanted = Screens_ModeOf(text ? text : "");
    const int monitors = wanted == ScreensMode::Automatic && !kPhone ? SecondWindow_Monitors() : 1;
    s_mode = Screens_Resolve(wanted, kPhone, g_hiddenRun, monitors);
    LOG_INFO("screens: {}{}", NameOf(s_mode), wanted == ScreensMode::Automatic && !kPhone ? " (automatic: " + std::to_string(monitors) + " monitor(s))" : "");
    if (s_mode != ScreensMode::Windows) SecondWindow_Close();
}

bool Take(const RaFrame* f, ScreenPicture& into)
{
    if (!f || f->kind != RA_FRAME_CPU_BGRA8 || !f->pixels || !f->width || !f->height || f->width > 16384 || f->height > 16384 || f->pitch < f->width * 4) return false;
    into.width = f->width, into.height = f->height;
    const size_t row = (size_t)f->width * 4;
    into.pixels.resize(row * f->height);
    for (uint32_t y = 0; y < f->height; y++) std::memcpy(&into.pixels[row * y], (const uint8_t*)f->pixels + (size_t)f->pitch * y, row);
    return true;
}

int HandOver(const RaHost* host, const uint8_t* pixels, uint32_t width, uint32_t height, float aspect, uint64_t done)
{
    RaFrame f{};
    f.struct_size = sizeof f;
    f.kind = RA_FRAME_CPU_BGRA8;
    f.width = width, f.height = height;
    f.aspect = aspect;
    f.pixels = pixels;
    f.pitch = width * 4;
    f.done_us = done;
    s_shown = Clock::now();
    return host->present(host, &f);
}
}  // namespace

int ScreensHost_Set(const RaHost*, uint32_t count, const RaScreenInfo* const* screens)
{
    if (!count || count > RA_SCREENS_MAX || !screens) return RA_ERR_ARGS;
    for (uint32_t i = 0; i < count; i++)
        if (!screens[i] || !screens[i]->width || !screens[i]->height) return RA_ERR_ARGS;
    std::lock_guard g(s_lock);
    s_screens.assign(count, {});
    s_names.assign(count, {});
    s_pictures.assign(count, {});
    s_plan = {};
    s_held = -1;
    uint32_t seen = 0;
    for (uint32_t i = 0; i < count; i++)
    {
        s_screens[i] = { (float)screens[i]->width, (float)screens[i]->height, screens[i]->touch != 0, screens[i]->picture != 0 };
        s_names[i] = screens[i]->name ? screens[i]->name : "";
        seen += screens[i]->picture != 0;
    }
    s_count = seen;
    s_swapped = false;
    return RA_OK;
}

int ScreensHost_Present(const RaHost* host, uint32_t count, const RaScreenFrame* const* frames)
{
    if (!frames) return RA_ERR_ARGS;
    std::lock_guard g(s_lock);
    LookUpMode(host);
    uint32_t fresh = 0;                      // a bit for each screen with a new picture
    uint64_t done = 0;
    for (uint32_t i = 0; i < count; i++)
    {
        const RaScreenFrame* f = frames[i];
        if (!f || f->screen >= s_screens.size()) return RA_ERR_ARGS;
        if (f->eye) continue;                // (no picture in depth yet)
        s_screens[f->screen].visible = f->state != RA_SCREEN_OFF && f->state != RA_SCREEN_SAME_AS_0;
        if (f->state != RA_SCREEN_NEW) continue;
        if (!f->frame || f->frame->kind != RA_FRAME_CPU_BGRA8) return RA_ERR_UNSUPPORTED;       // (only pictures in memory until a family needs more)
        if (!Take(f->frame, s_pictures[f->screen])) return RA_ERR_ARGS;
        fresh |= 1u << f->screen;
        done = f->frame->done_us;
    }
    if (!fresh) return RA_OK;

    ScreensMode mode = s_mode;
    if (mode == ScreensMode::Windows && s_screens.size() > 1 && s_pictures[1].width)
    {
        // (opened with its first picture: a game that only uses the television gets one window)
        if (SecondWindow_Closed() || !SecondWindow_Open(s_names[1] + " (right click: full screen)", (uint32_t)s_screens[1].width, (uint32_t)s_screens[1].height,
                                                        g_config.fullscreen))
            mode = s_mode = ScreensMode::Beside;
        else if (fresh & 2) SecondWindow_Show(s_pictures[1].pixels.data(), s_pictures[1].width, s_pictures[1].height);
    }
    int areaW = 0, areaH = 0;
    Window_ClientSize(areaW, areaH);
    s_plan = Screens_Plan(mode, s_swapped, s_screens, s_pictures, areaW, areaH);
    if (!s_plan.width) return RA_OK;
    // Shown with each new picture of the large screen. The other one's alone only when that one stands still, or a
    // game whose screens take turns would be drawn, and counted, twice
    const int main = s_plan.options.main;
    const bool largeCame = fresh >> main & 1;
    bool otherCame = false;
    for (size_t i = 0; i < s_plan.rects.size(); i++) otherCame |= (int)i != main && s_plan.rects[i].w > 0 && (fresh >> i & 1);
    if (!largeCame && !(otherCame && Clock::now() - s_shown > std::chrono::milliseconds(40))) return RA_OK;
    const ScreenPicture& large = s_pictures[main];
    const ScreenDesc& shape = s_screens[main];
    // (a pixel is as wide as the large screen's are: the picture of a television can be 1920 or 1280 wide)
    const float pixel = (shape.width / shape.height) / ((float)large.width / (float)large.height);
    if (s_plan.width == large.width && s_plan.height == large.height && s_plan.options.layout == ScreenLayout::OneOnly)
        return HandOver(host, large.pixels.data(), large.width, large.height, shape.width / shape.height, done);
    Screens_Draw(s_plan, s_pictures, s_together);
    return HandOver(host, s_together.data(), s_plan.width, s_plan.height,
                    s_plan.options.layout == ScreenLayout::OneLarge ? pixel * s_plan.width / s_plan.height : (float)s_plan.width / (float)s_plan.height, done);
}

int ScreensHost_Touch(const RaHost* host, uint32_t screen, RaTouch* const* out, uint32_t max)
{
    if (max && !out) return RA_ERR_ARGS;
    std::lock_guard g(s_lock);
    if (screen >= s_screens.size()) return RA_ERR_ARGS;
    if (!s_screens[screen].touch) return 0;
    ScreenHit hit;
    float u = 0, v = 0;
    if (screen == 1 && SecondWindow_Pressed(u, v))
    {
        const std::vector<ScreenRect> whole = { {}, { 0, 0, 1, 1, 0 } };
        hit = Screens_Hold(s_screens, whole, 1, u, v);
    }
    else
    {
        RaPointer p{};
        p.struct_size = sizeof p;
        const bool there = s_plan.width && host->pointer(host, 0, &p) == RA_OK && p.valid;
        if (!there || !(p.buttons & 1)) s_held = -1;
        else
        {
            const float px = (p.x + 1) / 2 * s_plan.width, py = (1 - p.y) / 2 * s_plan.height;
            // what is pressed first keeps the finger: one that slides off a screen stays at its edge
            if (s_held == -1)
            {
                const ScreenHit first = Screens_Hit(s_screens, s_plan.rects, s_plan.options, px, py);
                s_held = first.screen >= 0 ? first.screen : -2;
            }
            if (s_held == (int)screen) hit = Screens_Hold(s_screens, s_plan.rects, s_held, px, py);
        }
    }
    if (hit.screen < 0) return 0;
    if (max && out[0])
    {
        RaTouch t{};
        t.struct_size = out[0]->struct_size;
        t.id = 1;
        t.x = hit.x, t.y = hit.y;
        t.pressure = 1;
        t.time_us = (uint64_t)std::chrono::duration_cast<std::chrono::microseconds>(Clock::now().time_since_epoch()).count();
        std::memcpy(out[0], &t, std::min<size_t>(t.struct_size, sizeof t));
    }
    return 1;
}

void ScreensHost_SettingsChanged() { s_ask = true; }
void ScreensHost_Swap()
{
    if (!ScreensHost_CanSwap()) return;
    s_swapped = !s_swapped;
    LOG_INFO("screens: swapped");
}
bool ScreensHost_CanSwap() { return s_count > 1; }
