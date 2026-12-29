// SPDX-License-Identifier: GPL-3.0-or-later
// What Android leaves to the Kotlin app (android.h), or doesn't have: the desktop hub's windows
// and dialogs (the app has its own screens), PNG files are written by the app. (USB HID devices:
// hid.cpp.) Each answers "not here" so the game's code that
// asks goes on without it.
#include "android.h"
#include "../image.h"
#include "../ui.h"
#include "../../log.h"

#include <jni.h>

#include <fstream>
#include <vector>

// ---- pictures (image_decode.cpp decodes with the system's libpng/libjpeg where there are any)
void Image_Init() {}
bool Image_LoadPNG(const std::filesystem::path& path, uint32_t& width, uint32_t& height, std::vector<uint8_t>& rgba)
{
    std::ifstream f(path, std::ios::binary);
    std::vector<char> data((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());
    return !data.empty() && Image_Decode(data.data(), data.size(), width, height, rgba);
}
// (written by the app: Android's own PNG encoder, NativeLibrary.savePng; pixels are R, G, B, A
// bytes, the app takes ARGB ints)
bool Image_SavePNG(const std::filesystem::path& path, uint32_t width, uint32_t height, const uint32_t* rgba)
{
    JNIEnv* env = Android_Env();
    jclass cls = Android_NativeClass();
    static jmethodID m = nullptr;
    if (env && cls && !m) m = env->GetStaticMethodID(cls, "savePng", "(Ljava/lang/String;II[I)Z");
    if (!env || !cls || !m)
    {
        if (env && env->ExceptionCheck()) env->ExceptionClear();
        return false;
    }
    size_t n = (size_t)width * height;
    std::vector<jint> argb(n);
    for (size_t i = 0; i < n; i++)
    {
        uint32_t v = rgba[i];   // 0xAABBGGRR
        argb[i] = (jint)((v & 0xFF00FF00u) | ((v & 0xFFu) << 16) | ((v >> 16) & 0xFFu));
    }
    jintArray a = env->NewIntArray((jsize)n);
    env->SetIntArrayRegion(a, 0, (jsize)n, argb.data());
    std::u8string u = path.u8string();
    jstring p = Android_NewString(env, std::string(u.begin(), u.end()).c_str());
    jboolean ok = env->CallStaticBooleanMethod(cls, m, p, (jint)width, (jint)height, a);
    env->DeleteLocalRef(a);
    env->DeleteLocalRef(p);
    if (env->ExceptionCheck())
    {
        env->ExceptionClear();
        return false;
    }
    return ok;
}

// ---- the desktop hub's windows and dialogs
void UiBackend_Init(void*) {}
void UiBackend_NewFrame() {}
void UiBackend_Shutdown() {}
void* UiWindow_Create(const char*, int, int) { return nullptr; }
void UiWindow_Show() {}
bool UiWindow_Pump(uint32_t&, uint32_t&) { return false; }
void UiWindow_KeepResponding() {}
bool UiWindow_CloseAsked() { return false; }
std::vector<std::filesystem::path> UiWindow_TakeDropped() { return {}; }
void UiWindow_Destroy() {}
void* UiWindow_Handle() { return nullptr; }
void UiWindow_SetFullscreen(bool) {}
bool UiWindow_Fullscreen() { return true; }
void UiWindow_SetOnTop(bool) {}
void Shell_OpenUrl(const std::string& url) { LOG_INFO("Android: open {} (from the app)", url); }
void Shell_OpenFolder(const std::filesystem::path&) {}
bool Dialog_PickDiscImage(std::filesystem::path&) { return false; }
bool Dialog_PickZip(std::filesystem::path&, const std::string&) { return false; }
bool Dialog_PickKeyFile(std::filesystem::path&, const std::string&) { return false; }
bool Dialog_PickFolder(std::filesystem::path&, const std::string&) { return false; }
bool Dialog_PickSaveFile(std::filesystem::path&, const std::string&) { return false; }
bool Dialog_PickGbaFile(std::filesystem::path&, const std::string&, bool) { return false; }
bool Dialog_PickFigureFile(std::filesystem::path&, const std::string&, bool) { return false; }
ProgressDialog::ProgressDialog(const std::string&, const std::string&, const std::string&) : impl(nullptr) {}
ProgressDialog::~ProgressDialog() {}
bool ProgressDialog::Update(uint64_t, uint64_t) { return true; }

// ---- the desktop hub's own entry points (main.cpp calls them; the app always starts the game
// with --skip-launcher and an installed game's --data)
bool Launcher_Run(std::string&, const std::string&, const std::filesystem::path&)
{
    LOG_ERROR("Android: the desktop launcher isn't here: the app starts games with --skip-launcher");
    return false;
}
bool InstallUI_Run(const std::filesystem::path&, const std::string&, const std::string&, std::filesystem::path&, bool)
{
    LOG_ERROR("Android: no game is installed (the app installs them)");
    return false;
}
void SettingsUI_SetRelease(const std::string&, const std::string&) {}   // (the app's settings screens)
