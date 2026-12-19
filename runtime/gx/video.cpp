// SPDX-License-Identifier: GPL-3.0-or-later
// The game's picture in its window, the same for every backend (video.h).
#include "gx_stats.h"
#include "video.h"
#include "../config.h"
#include "../gecko/gecko.h"
#include "../cpu/ppc_context.h"
#include "../platform/window.h"

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstring>

VideoConfig g_videoConfig;

void Video_TakeDisplaySettings(const Config& c)
{
    VideoConfig& v = g_videoConfig;
    v.widescreen = c.widescreen;
    v.aspectRatio = c.aspectRatio;
    v.customAspectW = std::max(1, c.customAspectW);
    v.customAspectH = std::max(1, c.customAspectH);
    v.autoAdjustWindow = c.autoAdjustWindow;
    v.showFps = c.showFps;
    v.showGxStats = c.showGxStats;
    gxstats::SetShown(c.showGxStats);   // (timing on while it is shown)
    v.cropCustom = c.cropCustom;
    for (int i = 0; i < 4; i++) v.crop[i] = c.crop[i];
    v.widescreenHack = c.widescreenHack;
}

// Whether the game draws 16:9: the Widescreen setting, unless Dolphin's settings say the game
// is 4:3 only (SuggestedAspectRatio = 2, for 570 games) and it has no widescreen code to turn
// on. As Dolphin's WidescreenManager::GetWidescreenOverride, where that suggestion overrides
// the console's widescreen setting; before, a 4:3-only game with Widescreen on was stretched.
static bool GameWide(const VideoConfig& vc)
{
    if (!vc.widescreen) return false;
    if (vc.suggestedAspect != 2) return true;
    for (uint32_t i = 0; i < GameOptions_Count(); i++)
        if (!strcmp(GameOptions_Get(i).setting, "widescreen")) return true;   // a widescreen code
    return false;
}

// the window's shape as of the last frame shown (Video_WidescreenHack with Stretch)
static std::atomic<float> s_windowAspect{ 16.0f / 9.0f };

void Video_WidescreenHack(float& xScale, float& yScale)
{
    xScale = yScale = 1.0f;
    const VideoConfig& vc = g_videoConfig;
    if (!vc.widescreenHack) return;
    // the game's own shape, and the one it is shown at (as PictureShape, without the crop)
    float source = GameWide(vc) ? 16.0f / 9.0f : 4.0f / 3.0f;
    int mode = vc.aspectRatio;
    float shown = mode == 3 ? s_windowAspect.load()
                : mode == 4 ? (float)vc.customAspectW / vc.customAspectH
                : (mode == 1 || (mode == 0 && GameWide(vc))) ? 16.0f / 9.0f : 4.0f / 3.0f;
    float adjust = source / shown;
    if (adjust > 1.0f) yScale = 1.0f / adjust;   // a narrower picture: more above and below (Vert+)
    else xScale = adjust;                        // a wider one: more at the sides (Hor+)
}

// The shape and part of the picture to show (Display > GameCube / Wii: Aspect ratio, Crop),
// as Dolphin's Presenter (VideoCommon/Present.cpp CalculateDrawAspectRatio, GetCustomCrop,
// AdjustAspectRatioForCustomCrop). texW x texH: the texture region in its pixels, scale of them
// per game pixel. Crops u0..v1 and returns the aspect ratio to show it at (0: fill the window).
static float PictureShape(int texW, int texH, int scale, float& u0, float& v0, float& u1, float& v1)
{
    const VideoConfig& vc = g_videoConfig;
    int mode = vc.aspectRatio;
    float aspect = mode == 4 ? (float)vc.customAspectW / vc.customAspectH
                             : (mode == 1 || (mode == 0 && GameWide(vc))) ? 16.0f / 9.0f : 4.0f / 3.0f;
    if (vc.cropCustom && texW > 0 && texH > 0)
    {
        // the crop is in the game's own pixels (640-ish wide): each side at most what's left
        float gw = (float)texW / scale, gh = (float)texH / scale;
        float l = std::min((float)vc.crop[0], gw), r = std::min((float)vc.crop[1], gw - l);
        float t = std::min((float)vc.crop[2], gh), b = std::min((float)vc.crop[3], gh - t);
        float du = u1 - u0, dv = v1 - v0;
        u0 += du * l / gw;
        u1 -= du * r / gw;
        v0 += dv * t / gh;
        v1 -= dv * b / gh;
        // what's left keeps the picture's pixel shape: the shape changes by the share of the
        // width kept over the share of the height kept
        float kw = (gw - l - r) / gw, kh = (gh - t - b) / gh;
        if (kw > 0 && kh > 0) aspect *= kw / kh;
    }
    return mode == 3 ? 0.0f : aspect;
}

// where the last frame's picture went (Video_LastPicture), for the overlay drawn on it
static VideoRect s_lastPicture = { 0, 0, 0, 0 };

VideoRect Video_PlacePicture(int texW, int texH, int scale, float& u0, float& v0, float& u1, float& v1, float w,
                             float h)
{
    // letterbox to the picture's shape (Display > GameCube / Wii > Aspect ratio, as Dolphin's
    // AspectMode, VideoCommon/VideoConfig.h: Auto follows the game's widescreen setting, Force
    // 16:9 / 4:3, Custom, or Stretch fills the window), cropped if asked
    scale = std::max(1, scale);
    if (w > 0 && h > 0) s_windowAspect = w / h;   // (the widescreen hack with Stretch)
    float aspect = PictureShape(texW, texH, scale, u0, v0, u1, v1);
    // the whole window, less the longer side's excess over the picture's shape
    float dw = w, dh = h;
    if (aspect > 0)
    {
        const bool windowWider = w / h > aspect;
        if (windowWider)
            dw = h * aspect;   // full height, width cut to the shape
        else
            dh = w / aspect;   // full width, height cut to the shape
    }
    // Auto-adjust window size (Dolphin's Presenter::AutoAdjustWindowSize: the picture's size
    // at the internal resolution, the shorter side widened to the shape; asked only when it
    // changes, and the window ignores it inside the hub or fullscreen)
    const VideoConfig& vc = g_videoConfig;
    if (vc.autoAdjustWindow && texW > 0 && texH > 0)
    {
        float pw = (float)texW, ph = (float)texH;
        if (vc.cropCustom)
        {
            // (the part left after the crop, in texture pixels)
            float gw = (float)texW / scale, gh = (float)texH / scale;
            pw *= std::max(0.0f, gw - vc.crop[0] - vc.crop[1]) / gw;
            ph *= std::max(0.0f, gh - vc.crop[2] - vc.crop[3]) / gh;
        }
        float shape = aspect > 0 ? aspect : (GameWide(vc) ? 16.0f / 9.0f : 4.0f / 3.0f);
        if (ph >= 1 && pw >= 1)
        {
            if (pw / ph >= shape) ph = pw / shape;
            else pw = ph * shape;
        }
        static int lastW = 0, lastH = 0;
        int ww = (int)std::ceil(pw), wh = (int)std::ceil(ph);
        if (ww >= 160 && wh >= 120 && (ww != lastW || wh != lastH))
        {
            lastW = ww;
            lastH = wh;
            Window_SetSize(ww, wh);
        }
    }
    VideoRect r = { (w - dw) / 2, (h - dh) / 2, dw, dh };
    s_lastPicture = r;
    return r;
}

VideoRect Video_LastPicture() { return s_lastPicture; }

void Video_SetFullscreen(bool on) { Window_SetFullscreen(on); }
void Video_ToggleFullscreen() { Window_ToggleFullscreen(); }
void Video_SetWindowSize(int width, int height) { Window_SetSize(width, height); }
