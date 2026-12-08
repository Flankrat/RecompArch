// SPDX-License-Identifier: GPL-2.0-only
#pragma once
#include <string>
// The game window. The renderer draws into it with Direct3D 11 (gx/video_d3d11.cpp) or
// Vulkan (gx/gfx_vulkan.cpp); the platform owns the window itself, its events and its thread
// (Windows: a window thread; Linux: the main thread, see Platform_RunGame).
#include <cstdint>
#include <vector>

// Creates and shows the window (client area width x height, or fullscreen on the
// desktop's resolution). Called once, from the game thread.
bool Window_Create(int width, int height, bool fullscreen);
// What DXGI takes as the HWND (Windows: the HWND; dxvk-native: the SDL_Window*).
void* Window_Handle();
// Vulkan (gx/gfx_vulkan.cpp), after Window_Create: the loader's vkGetInstanceProcAddr
// (nullptr: no Vulkan), the instance extensions a surface for this window needs, and the
// surface itself (a VkSurfaceKHR, for the VkInstance given). Linux: SDL's; Windows: vulkan-1.dll
// and VK_KHR_win32_surface; Android: the app's surface.
void* Window_VulkanGetInstanceProcAddr();
std::vector<const char*> Window_VulkanInstanceExtensions();
bool Window_VulkanCreateSurface(void* instance, uint64_t* surface);
// OpenGL (gx/gfx_opengl.cpp; Linux: SDL's, Windows: WGL). Window_UseOpenGL before Window_Create makes an
// OpenGL window (an OpenGL 4.5 core context, double-buffered, no depth buffer of its own)
// instead of a Vulkan one. After it: a context for the window, current on the calling thread
// (nullptr: none could be made); making one current on the calling thread (nullptr: none);
// a function's address; showing the back buffer; and the swap interval (1: VSync).
void Window_UseOpenGL();
void* Window_GLCreateContext();
bool Window_GLMakeCurrent(void* context);
void* Window_GLGetProcAddress(const char* name);
void Window_GLSwap();
void Window_GLSetSwapInterval(int interval);
// Whether OpenGL can be used, without the game's window: a hidden window with a 4.5 core
// context, asked for its version, whether it takes SPIR-V shaders (4.6, or ARB_gl_spirv) and
// its renderer's name; all of it gone again after (gx/gfx_opengl.cpp's probe)
struct GLProbe
{
    bool context = false;   // a 4.5 core context could be made
    int major = 0, minor = 0;
    bool spirv = false;
    std::string renderer;
};
GLProbe Window_GLProbe();
// Which surface the window has: -1 while it has none (Android: the app in the background);
// another number than last time: the surface was made again, and the Vulkan surface and swap
// chain with it (Android). Elsewhere always 0.
int Window_SurfaceGeneration();
// Size of the area the swap chain covers, in pixels.
void Window_ClientSize(int& width, int& height);
// The client area changed size since the last call (the swap chain needs resizing).
bool Window_TakeResized();
// Settings changed while the game runs; safe from any thread.
void Window_SetFullscreen(bool on);
// Fullscreen on or off, from any thread (the hotkey, the hub's Fullscreen): decided on the
// window's own thread, which keeps g_config.fullscreen in step. Toggling g_config.fullscreen
// from the caller's thread lost a toggle when two came at once (Dec 5 bug scan).
void Window_ToggleFullscreen();
void Window_SetSize(int width, int height);
// Display > Keep window on top and Mouse cursor (g_config.keepOnTop / mouseCursor) taken over
// by the window (inside the hub's window: the hub is asked to keep its window on top)
void Window_ApplyDisplay();
// The window was made for drawing inside the hub (platform/embed.h, never shown) and becomes a
// window of its own: shown, framed, at the size Window_Create was given (Embed_Leave, when the
// backend can't draw for the hub). Windows; no-op elsewhere.
void Window_StandAlone();
// The window has the keyboard focus (keyboard/mouse input and rumble are only used then).
bool Window_Focused();
// Mouse cursor in some fixed coordinate space (it changes only when the mouse moves).
bool Window_Cursor(int& x, int& y);
// The cursor position (from Window_Cursor) in the client area: 0..1 each; false outside.
bool Window_CursorInClient(int x, int y, float& u, float& v);
