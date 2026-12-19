// SPDX-License-Identifier: GPL-3.0-or-later
// The game's window on Android (platform/window.h): the app's SurfaceView surface (an
// ANativeWindow, NativeLibrary.surfaceChanged / surfaceDestroyed), drawn into with Vulkan
// (VK_KHR_android_surface; the loader is the system's libvulkan.so).
#include "android.h"
#include "../window.h"
#include "../../log.h"

#define VK_USE_PLATFORM_ANDROID_KHR
#define VK_NO_PROTOTYPES
#include <vulkan/vulkan.h>

#include <android/native_window.h>
#include <dlfcn.h>

#include <atomic>
#include <condition_variable>
#include <mutex>

namespace
{
std::mutex s_lock;
std::condition_variable s_changed;
ANativeWindow* s_drawSurface = nullptr;    // (one reference held while it's ours)
int s_generation = 0;                 // counts the surfaces given
std::atomic<bool> s_resized{ false };
}   // namespace

void Android_SetSurface(ANativeWindow* window)
{
    {
        std::lock_guard lk(s_lock);
        if (window == s_drawSurface)
        {
            if (window) ANativeWindow_release(window);   // (the same one again: its size changed)
        }
        else
        {
            if (s_drawSurface) ANativeWindow_release(s_drawSurface);
            s_drawSurface = window;
            s_generation++;
        }
        s_resized = true;
    }
    s_changed.notify_all();
    LOG_INFO("Android: game surface {}", window ? "ready" : "gone");
}

// Waits for the app's surface (the game's activity makes it as it opens)
bool Window_Create(int, int, bool)
{
    std::unique_lock lk(s_lock);
    if (!s_changed.wait_for(lk, std::chrono::seconds(30), [] { return s_drawSurface != nullptr; }))
    {
        LOG_ERROR("Android: the app gave no surface to draw into");
        return false;
    }
    return true;
}

void* Window_Handle()
{
    std::lock_guard lk(s_lock);
    return s_drawSurface;
}

void* Window_VulkanGetInstanceProcAddr()
{
    static void* lib = dlopen("libvulkan.so", RTLD_NOW | RTLD_LOCAL);
    return lib ? dlsym(lib, "vkGetInstanceProcAddr") : nullptr;
}

std::vector<const char*> Window_VulkanInstanceExtensions()
{
    return { VK_KHR_SURFACE_EXTENSION_NAME, VK_KHR_ANDROID_SURFACE_EXTENSION_NAME };
}

bool Window_VulkanCreateSurface(void* instance, uint64_t* surface)
{
    auto gipa = (PFN_vkGetInstanceProcAddr)Window_VulkanGetInstanceProcAddr();
    auto create = gipa ? (PFN_vkCreateAndroidSurfaceKHR)gipa((VkInstance)instance, "vkCreateAndroidSurfaceKHR") : nullptr;
    std::lock_guard lk(s_lock);
    if (!create || !s_drawSurface) return false;
    VkAndroidSurfaceCreateInfoKHR ci{ VK_STRUCTURE_TYPE_ANDROID_SURFACE_CREATE_INFO_KHR };
    ci.window = s_drawSurface;
    VkSurfaceKHR s = VK_NULL_HANDLE;
    VkResult r = create((VkInstance)instance, &ci, nullptr, &s);
    if (r != VK_SUCCESS)
    {
        LOG_ERROR("Vulkan: vkCreateAndroidSurfaceKHR failed ({})", (int)r);
        return false;
    }
    *surface = (uint64_t)s;
    return true;
}

int Window_SurfaceGeneration()
{
    std::lock_guard lk(s_lock);
    return s_drawSurface ? s_generation : -1;
}

void Window_ClientSize(int& width, int& height)
{
    std::lock_guard lk(s_lock);
    width = s_drawSurface ? ANativeWindow_getWidth(s_drawSurface) : 0;
    height = s_drawSurface ? ANativeWindow_getHeight(s_drawSurface) : 0;
}

bool Window_TakeResized() { return s_resized.exchange(false); }

// (the app's activity is always fullscreen; its size is the screen's)
void Window_SetFullscreen(bool) {}
void Window_ToggleFullscreen() {}
void Window_SetSize(int, int) {}
void Window_ApplyDisplay() {}
void Window_StandAlone() {}

bool Window_Focused()
{
    std::lock_guard lk(s_lock);
    return s_drawSurface != nullptr;
}

// The pointer: a finger on the game that isn't on an on-screen control (the app tells,
// Android_SetPointer), in ten-thousandths of the surface
bool Window_Cursor(int& x, int& y)
{
    float fx, fy;
    if (!Android_Pointer(fx, fy)) return false;
    x = (int)(fx * 10000.0f);
    y = (int)(fy * 10000.0f);
    return true;
}

bool Window_CursorInClient(int x, int y, float& u, float& v)
{
    if (x < 0 || y < 0 || x > 10000 || y > 10000) return false;
    u = x / 10000.0f;
    v = y / 10000.0f;
    return true;
}

void Window_RunEventLoop() {}   // (platform/linux/platform.cpp's desktop loop; the app has the events)
