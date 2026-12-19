// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
// The game's picture in its window: the Display settings it follows and where in the window it
// goes (video.cpp), and the backend's device and swap chain (video_d3d11.cpp for Direct3D 11,
// gfx_vulkan.cpp for Vulkan, gfx_opengl.cpp for OpenGL; gfx.h's Gfx_Present shows a frame
// through it).
#include <cstdint>
#include <string>

// The Display settings the picture follows
struct VideoConfig
{
    int windowWidth = 1280;
    int windowHeight = 720;
    int internalScale = 3;     // EFB resolution as a multiple of the console's
    bool vsync = false;        // off: the game keeps its own pace from the VI interrupts
    bool widescreen = true;    // the picture is shown 16:9
    int aspectRatio = 0;       // Config::aspectRatio: 0 auto (widescreen), 1 16:9, 2 4:3, 3 stretch, 4 custom
    int customAspectW = 21, customAspectH = 9;
    bool autoAdjustWindow = false;   // the window takes the picture's size (Config::autoAdjustWindow)
    bool showFps = false;
    bool showGxStats = false;        // Config::showGxStats (gx/gx_stats.h Summary)
    bool cropCustom = false;         // Config::crop: native pixels off left, right, top, bottom
    int crop[4] = { 0, 0, 0, 0 };
    bool fullscreen = false;
    // EFB copies are also written into the game's RAM, as on the console (renderer.cpp
    // EFBCopyToRam): for games Dolphin runs with "Store EFB Copies to Texture Only" off
    // (dolphin_flags.h DF_EFB_COPY_TO_RAM), set at start (main.cpp)
    bool efbCopiesToRam = false;
    bool efbCopiesNoDefer = false;   // EFB copies to RAM written at once, not at the next draw-done / token / frame end
    // display copies written into RAM too, as YUYV (renderer.cpp WriteRamCopy): for games Dolphin
    // runs with "Store XFB Copies to Texture Only" off (DF_XFB_TO_RAM), set at start (main.cpp)
    bool xfbToRam = false;
    bool efbFormatChanges = false;   // convert the EFB when its pixel format changes (Dolphin's EFBEmulateFormatChanges)
    uint32_t missingColor = 0xFFFFFFFF;   // RGBA a vertex without a colour gets (Dolphin's MissingColorValue)
    bool vertexRounding = false;     // 2D vertices on whole native pixels (Dolphin's VertexRounding, renderer.cpp)
    bool noForcedFiltering = false;  // the forced texture filtering setting doesn't apply (Dolphin's ForceTextureFiltering = 0)
    int stereoConvergence = -1;      // the game's stereoscopic 3D convergence in Dolphin's settings (-1: none)
    int suggestedAspect = 0;         // Dolphin's SuggestedAspectRatio: 0 none, 2 the game is 4:3 only (video.cpp)
    int maxMsaa = 0;                 // anti-aliasing samples the game allows (Dolphin's MSAA; 0: any, renderer.cpp)
    int efbClearByte = -1;           // byte RAM gets under an EFB copy kept on the GPU (EFBToTextureClearByte; -1: left alone)
    bool gameAnisotropy = false;     // the anisotropy setting doesn't apply: the game's own (Dolphin's MaxAnisotropy = -1)
    int texSamples = 128;            // words checked on a texture's later loads in a frame (SafeTextureCacheColorSamples; 0: all)
    // what Dolphin's settings give the game (dolphin_flags.h DF_*), set at start (main.cpp): the
    // "auto" choice of the settings that follow them (Config::arbitraryMipmaps, scaledEfbCopies)
    // is worked out from these whenever it is read, so changing the setting applies at once
    uint32_t dolphinFlags = 0;
    bool widescreenHack = false;   // Config::widescreenHack (Video_WidescreenHack)
};
struct Config;
// The Display settings the picture uses, from the settings (at start, and on the render thread
// when the hub changed them while the game plays)
void Video_TakeDisplaySettings(const Config& c);

extern VideoConfig g_videoConfig;   // (video.cpp)

// The window and the backend's device (once, from the GPU thread): the backend chosen in the
// settings (Config::gfxBackend) when this computer can use it, else the next usable one
// (gfx_backend.cpp)
bool Video_Init();
// Why Video_Init failed, in words for the player when a backend knows (gfx_backend.cpp; set
// by the backend: Vulkan names the GPU and what it lacks). Shown in the fatal error box.
extern std::string g_videoFailReason;

// Where the picture goes in a winW x winH window, in window pixels (letterboxed to the
// picture's shape: Display > Aspect ratio and Crop, as Dolphin's Presenter). texW x texH: the
// shown region (u0, v0)-(u1, v1) of the texture in its pixels, scale of them per game pixel;
// the region is cropped in place. Asks the window to take the picture's size when Display >
// Auto-adjust window size is on.
struct VideoRect
{
    float x, y, w, h;
};
// Where the last frame's picture went in its window (Video_PlacePicture's answer; 0 x 0 before
// the first): the overlay (ui/overlay.cpp) draws the frame rate and notices on the picture
VideoRect Video_LastPicture();
VideoRect Video_PlacePicture(int texW, int texH, int scale, float& u0, float& v0, float& u1, float& v1, float winW,
                             float winH);

// The widescreen hack's factors for a perspective projection's x and y (both 1 when it is off or
// the picture keeps the game's own shape): as Dolphin's Presenter::UpdateDrawRectangle, the game's
// shape (4:3, or 16:9 when it is in widescreen) over the shape the picture is shown at (Aspect
// ratio; with Stretch, the window's as of the last frame shown). Wider: x shrinks ("Hor+"), the
// scene shows more at the sides; narrower: y shrinks instead. (gx/renderer.cpp FillVSConstants)
void Video_WidescreenHack(float& xScale, float& yScale);

// For settings changed while the game runs: applied on the window thread
void Video_SetFullscreen(bool on);
void Video_ToggleFullscreen();   // (platform/window.h Window_ToggleFullscreen)
void Video_SetWindowSize(int width, int height);
