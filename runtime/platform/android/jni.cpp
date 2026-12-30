// SPDX-License-Identifier: GPL-3.0-or-later
// The game's side of the Kotlin app (android.h): io.github.flankrat.recomparch.NativeLibrary's
// native methods, and the app's methods the game calls back (message boxes). The game runs in
// a process of its own (the app's ":game" process, GameActivity), so ending it (exit) never
// takes the app's other screens with it.
#include "android.h"
#include "../../hub_link.h"
#include "../../gx/video.h"
#include "../../gx/gx_stats.h"
#include "../../family/compositor.h"
#include "../../family/family_core.h"
#include "../../family/family_host.h"
#include "../../family/screens_host.h"
#include "../../log.h"

#include <android/log.h>
#include <android/native_window_jni.h>
#include <sys/system_properties.h>
#include <jni.h>

#include <atomic>
#include <mutex>
#include <string>
#include <vector>

int RecompArch_Main(int argc, char** argv);   // main.cpp (main() on the other platforms)
extern std::atomic<bool> g_pauseRequested;     // cpu/cpu.cpp: the game waits while it's set

namespace
{
JavaVM* s_vm = nullptr;
jclass s_native = nullptr;          // NativeLibrary (a global reference: found once, on the app's thread)
jmethodID s_showMessage = nullptr;  // static int showMessage(String title, String text, int buttons, int icon)
jmethodID s_screenshot = nullptr;   // static void screenshotSaved(String path)
jmethodID s_notice = nullptr;       // static void notice(String title, String text)
std::mutex s_dirLock;
std::filesystem::path s_appDir;

// The JNI environment of this thread, attached to the VM if it isn't yet (the game's threads)
JNIEnv* Env()
{
    if (!s_vm) return nullptr;
    JNIEnv* env = nullptr;
    if (s_vm->GetEnv((void**)&env, JNI_VERSION_1_6) == JNI_EDETACHED) s_vm->AttachCurrentThread(&env, nullptr);
    return env;
}

std::string Str(JNIEnv* env, jstring s)
{
    if (!s) return {};
    const char* c = env->GetStringUTFChars(s, nullptr);
    std::string out = c ? c : "";
    if (c) env->ReleaseStringUTFChars(s, c);
    return out;
}
}   // namespace

JNIEnv* Android_Env() { return Env(); }
jclass Android_NativeClass() { return s_native; }

jstring Android_NewString(JNIEnv* env, std::string_view utf8)
{
    // UTF-8 to UTF-16 by hand (std has no non-deprecated converter): a lead byte gives the
    // length; continuation bytes must be 10xxxxxx; overlong forms, surrogates and values past
    // U+10FFFF are invalid. An invalid byte becomes U+FFFD and decoding goes on after it.
    std::u16string out;
    out.reserve(utf8.size());
    const auto* p = reinterpret_cast<const unsigned char*>(utf8.data());
    const size_t n = utf8.size();
    for (size_t i = 0; i < n;)
    {
        const unsigned c = p[i];
        int len = c < 0x80 ? 1 : (c & 0xE0) == 0xC0 ? 2 : (c & 0xF0) == 0xE0 ? 3 : (c & 0xF8) == 0xF0 ? 4 : 0;
        char32_t cp = len == 1 ? c : len == 2 ? (c & 0x1F) : len == 3 ? (c & 0x0F) : (c & 0x07);
        bool ok = len > 0 && i + len <= n;
        for (int k = 1; ok && k < len; k++)
        {
            ok = (p[i + k] & 0xC0) == 0x80;
            cp = (cp << 6) | (p[i + k] & 0x3F);
        }
        static constexpr char32_t kMin[5] = { 0, 0, 0x80, 0x800, 0x10000 };   // (overlong below these)
        ok = ok && cp >= kMin[len] && cp <= 0x10FFFF && !(cp >= 0xD800 && cp <= 0xDFFF);
        if (!ok)
        {
            out.push_back(u'\uFFFD');
            i += 1;
            continue;
        }
        if (cp >= 0x10000)
        {
            cp -= 0x10000;   // (a surrogate pair)
            out.push_back((char16_t)(0xD800 | (cp >> 10)));
            out.push_back((char16_t)(0xDC00 | (cp & 0x3FF)));
        }
        else
            out.push_back((char16_t)cp);
        i += len;
    }
    return env->NewString(reinterpret_cast<const jchar*>(out.data()), (jsize)out.size());
}

std::string Android_Utf8(JNIEnv* env, jstring s)
{
    std::string out;
    if (!s) return out;
    const jsize n = env->GetStringLength(s);
    std::u16string u((size_t)n, u'\0');
    env->GetStringRegion(s, 0, n, reinterpret_cast<jchar*>(u.data()));
    for (size_t i = 0; i < u.size(); i++)
    {
        char32_t cp = u[i];
        if (cp >= 0xD800 && cp <= 0xDFFF)
        {
            // (a pair is one character; half of one is none)
            const bool pair = cp < 0xDC00 && i + 1 < u.size() && u[i + 1] >= 0xDC00 && u[i + 1] <= 0xDFFF;
            cp = pair ? 0x10000 + ((cp - 0xD800) << 10) + (u[++i] - 0xDC00) : 0xFFFD;
        }
        if (cp < 0x80) out += (char)cp;
        else if (cp < 0x800) { out += (char)(0xC0 | cp >> 6); out += (char)(0x80 | (cp & 0x3F)); }
        else
        {
            if (cp < 0x10000) out += (char)(0xE0 | cp >> 12);
            else { out += (char)(0xF0 | cp >> 18); out += (char)(0x80 | (cp >> 12 & 0x3F)); }
            out += (char)(0x80 | (cp >> 6 & 0x3F));
            out += (char)(0x80 | (cp & 0x3F));
        }
    }
    return out;
}

std::filesystem::path Android_AppDir()
{
    std::lock_guard lk(s_dirLock);
    return s_appDir;
}

void Android_SetAppDir(const std::string& dir)
{
    std::lock_guard lk(s_dirLock);
    s_appDir = std::filesystem::path(std::u8string(dir.begin(), dir.end()));
}

MsgResult Android_MessageBox(const std::string& title, const std::string& text, MsgButtons buttons, MsgIcon icon)
{
    __android_log_print(icon == MsgIcon::Error ? ANDROID_LOG_ERROR : ANDROID_LOG_INFO, "RecompArch", "%s: %s", title.c_str(),
                        text.c_str());
    MsgResult fallback = buttons == MsgButtons::Ok ? MsgResult::Ok : MsgResult::Cancel;
    JNIEnv* env = Env();
    if (!env || !s_native || !s_showMessage) return fallback;
    jstring t = Android_NewString(env, title.c_str()), m = Android_NewString(env, text.c_str());
    jint r = env->CallStaticIntMethod(s_native, s_showMessage, t, m, (jint)buttons, (jint)icon);
    env->DeleteLocalRef(t);
    env->DeleteLocalRef(m);
    if (env->ExceptionCheck())
    {
        env->ExceptionClear();
        return fallback;
    }
    return (MsgResult)r;   // (the app answers with MsgResult's values)
}

void Android_ScreenshotSaved(const std::string& path)
{
    JNIEnv* env = Env();
    if (!env || !s_native || !s_screenshot) return;
    jstring p = Android_NewString(env, path.c_str());
    env->CallStaticVoidMethod(s_native, s_screenshot, p);
    env->DeleteLocalRef(p);
    if (env->ExceptionCheck()) env->ExceptionClear();
}

// A notice over the game (notices.h): the app shows it as a toast
void Android_Notice(const std::string& title, const std::string& text)
{
    JNIEnv* env = Env();
    if (!env || !s_native || !s_notice) return;
    jstring t = Android_NewString(env, title.c_str()), m = Android_NewString(env, text.c_str());
    env->CallStaticVoidMethod(s_native, s_notice, t, m);
    env->DeleteLocalRef(t);
    env->DeleteLocalRef(m);
    if (env->ExceptionCheck()) env->ExceptionClear();
}

extern "C" JNIEXPORT jint JNI_OnLoad(JavaVM* vm, void*)
{
    s_vm = vm;
    JNIEnv* env = nullptr;
    if (vm->GetEnv((void**)&env, JNI_VERSION_1_6) != JNI_OK) return JNI_ERR;
    // (classes can be found by name only from the app's own threads: here, once)
    if (jclass c = env->FindClass("io/github/flankrat/recomparch/NativeLibrary"))
    {
        s_native = (jclass)env->NewGlobalRef(c);
        s_showMessage = env->GetStaticMethodID(c, "showMessage", "(Ljava/lang/String;Ljava/lang/String;II)I");
        if (env->ExceptionCheck()) env->ExceptionClear();
        s_screenshot = env->GetStaticMethodID(c, "screenshotSaved", "(Ljava/lang/String;)V");
        if (env->ExceptionCheck()) env->ExceptionClear();
        s_notice = env->GetStaticMethodID(c, "notice", "(Ljava/lang/String;Ljava/lang/String;)V");
        if (env->ExceptionCheck()) env->ExceptionClear();
    }
    else
        env->ExceptionClear();
    return JNI_VERSION_1_6;
}

#define NATIVE(ret, name) extern "C" JNIEXPORT ret JNICALL Java_io_github_flankrat_recomparch_NativeLibrary_##name

NATIVE(void, setAppDir)(JNIEnv* env, jclass, jstring dir) { Android_SetAppDir(Str(env, dir)); }

// Runs the game with these command line arguments (as RecompArch's: --data <folder>,
// --skip-launcher, ...) on the calling thread (the app's game thread) until it ends; the
// process ends with it
NATIVE(jint, runGame)(JNIEnv* env, jclass, jobjectArray args)
{
    // Testing aid: the system property debug.recomparch.env sets environment variables for the
    // game, as RECOMP_... variables are set on a PC ("RECOMP_SHADER_MODE=2;RECOMP_COLD_SHADERS=1";
    // set over adb with "adb shell setprop debug.recomparch.env '...'", cleared with an empty value).
    // Only the RECOMP_ ones: the app's own (PYTHONHOME, HOME, ...) stay as the app set them.
    char prop[PROP_VALUE_MAX] = {};
    if (__system_property_get("debug.recomparch.env", prop) > 0)
    {
        std::string all = prop;
        for (size_t at = 0; at < all.size();)
        {
            size_t end = all.find(';', at);
            if (end == std::string::npos) end = all.size();
            std::string kv = all.substr(at, end - at);
            size_t eq = kv.find('=');
            if (eq != std::string::npos && kv.rfind("RECOMP_", 0) == 0)
            {
                setenv(kv.substr(0, eq).c_str(), kv.substr(eq + 1).c_str(), 1);
                __android_log_print(ANDROID_LOG_INFO, "RecompArch", "test setting from debug.recomparch.env: %s", kv.c_str());
            }
            at = end + 1;
        }
    }
    std::vector<std::string> a = { "recomparch" };
    jsize n = args ? env->GetArrayLength(args) : 0;
    for (jsize i = 0; i < n; i++)
    {
        auto s = (jstring)env->GetObjectArrayElement(args, i);
        a.push_back(Str(env, s));
        env->DeleteLocalRef(s);
    }
    std::vector<char*> argv;
    for (auto& s : a) argv.push_back(s.data());
    argv.push_back(nullptr);
    return RecompArch_Main((int)a.size(), argv.data());
}

NATIVE(void, surfaceChanged)(JNIEnv* env, jclass, jobject surface)
{
    Android_SetSurface(surface ? ANativeWindow_fromSurface(env, surface) : nullptr);
}

NATIVE(void, surfaceDestroyed)(JNIEnv*, jclass) { Android_SetSurface(nullptr); }

NATIVE(void, setPad)(JNIEnv*, jclass, jint index, jboolean connected, jint buttons, jint lx, jint ly, jint rx, jint ry, jint lt,
                     jint rt)
{
    Android_SetPad(index, connected, (uint16_t)buttons, (int16_t)lx, (int16_t)ly, (int16_t)rx, (int16_t)ry, (uint8_t)lt,
                   (uint8_t)rt);
}

// ---- the game menu and the pointer (GameActivity)

// A finger aiming the Wii Remote pointer (0..1 across the surface; down = false: lifted)
NATIVE(void, setPointer)(JNIEnv*, jclass, jfloat x, jfloat y, jboolean down) { Android_SetPointer(x, y, down); }

// The phone's motion sensors as a DSU controller sends them (android.h Android_SetMotion)
NATIVE(void, setMotion)(JNIEnv*, jclass, jboolean on, jfloat ax, jfloat ay, jfloat az, jfloat pitch, jfloat yaw, jfloat roll)
{
    const float accel[3] = { ax, ay, az }, gyro[3] = { pitch, yaw, roll };
    Android_SetMotion(on, accel, gyro);
}

// One of the desktop hub's commands to the game it plays (hub_link.h): pause, resume,
// toggle-pause, screenshot, reload-config (settings changed), reload-controllers
NATIVE(void, gameCommand)(JNIEnv* env, jclass, jstring cmd)
{
    HubLink_Command(Str(env, cmd));
}

// Whether the game shows two screens, one at a time (the menu's Swap screens)
NATIVE(jboolean, gameHasTwoScreens)(JNIEnv*, jclass) { return ScreensHost_CanSwap(); }

// Whether the game is paused (the menu's Pause / Resume). A game of a family from a library (the
// Xbox 360, batch 12) answers through the family (family.h state()), as the desktop hub asks it.
NATIVE(jboolean, gamePaused)(JNIEnv*, jclass)
{
    if (FamilyHost_LibraryFamily()) return Family_Paused();
    return g_pauseRequested.load();
}

// For the frame rate counter (Settings, Show frame rate): the frames the game has shown so far,
// or -1 while the setting is off. The desktop draws its counter in the picture (ui/overlay.cpp,
// not in the app); the app shows the same "FPS: n" over the game (GameActivity.updateFps). A
// library family's frames are the ones its compositor drew (family/compositor.h).
NATIVE(jint, gameFrames)(JNIEnv*, jclass)
{
    extern uint32_t g_framesShown;
    if (!g_videoConfig.showFps) return -1;
    if (FamilyHost_LibraryFamily()) return (jint)(Compositor_FramesShown() & 0x7FFFFFFF);
    return (jint)(g_framesShown & 0x7FFFFFFF);
}

// The game menu's Quit, for a game of a family from a library (the Xbox 360): the family is told
// to stop first (it saves what it must and flushes its log, family.h stop()), as the desktop
// hub's Stop does; true: done, the app ends the process now. False for every other game (the
// GameCube/Wii runtime: the app ends the process as before).
NATIVE(jboolean, gameStop)(JNIEnv*, jclass)
{
    if (!FamilyHost_LibraryFamily()) return false;
    LOG_INFO("Android: quit: the family stops");
    if (!Family_Stop()) LOG_WARN("Android: quit: the game hangs in its end. What it hadn't saved is lost");
    return true;
}

// The game menu's Reset for a game whose family resets in place (the Xbox 360: ReXGlue restarts
// the title in this process, as the desktop hub does it). True: done; false: the app starts the
// game again in a new process (every other game, or the family couldn't).
NATIVE(jboolean, gameResetInPlace)(JNIEnv*, jclass)
{
    if (!FamilyHost_LibraryFamily() || !Family_Active() || !Family_Active()->reset) return false;
    return Family_Reset();
}

// Show graphics statistics: the lines to show under the frame rate ("" while it's off or
// before the first numbers; gx/gx_stats.h Summary)
NATIVE(jstring, gameStats)(JNIEnv* env, jclass)
{
    std::string s = g_videoConfig.showGxStats ? gxstats::Summary() : std::string();
    return Android_NewString(env, s.c_str());
}

// A keyboard key or mouse button (a Windows virtual-key code) down or up
NATIVE(void, setKey)(JNIEnv*, jclass, jint vk, jboolean down) { Android_SetKey(vk, down); }
