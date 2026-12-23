// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
// The Android platform (RECOMP_GFX=vulkan, NDK, arm64-v8a): the game runs inside the Kotlin
// app (android/ in the repo), which owns the window, the input and the dialogs, as Dolphin's
// Android app owns them (its NativeLibrary.java and jni/). This side gets them over JNI
// (jni.cpp): the app's folder, the game's surface (window.cpp), the controllers' state
// (input.cpp); audio goes out through AAudio (audio_out.cpp). The POSIX parts (threads,
// time, memory, child processes, crashes) are platform/linux's, which builds here too.
#include "../platform.h"

#include <filesystem>
#include <string>
#include <string_view>

struct ANativeWindow;
struct _JNIEnv;
class _jclass;
class _jstring;

// The Java side, for calls into the app from any thread (attached to the VM when needed):
// this thread's JNI environment and the NativeLibrary class (http.cpp); null without the app
_JNIEnv* Android_Env();
_jclass* Android_NativeClass();

// A Java String from the program's text (UTF-8, as everything in the program is): use this, not
// JNI's NewStringUTF. That one takes only valid "modified UTF-8" and aborts the app on anything
// else (a byte that isn't UTF-8, or a 4-byte character on some Android versions), and the
// program passes on text from discs (a Japanese title is Shift-JIS), file names and servers.
// Bytes that aren't UTF-8 become U+FFFD; the string is made from UTF-16 (NewString).
_jstring* Android_NewString(_JNIEnv* env, std::string_view utf8);
// The other way: a Java String as real UTF-8. JNI's GetStringUTFChars gives "modified UTF-8", where a
// character outside the first 65536 (an emoji in a file's name) is six bytes no one else understands.
std::string Android_Utf8(_JNIEnv* env, _jstring* s);

// The app's folder (Context.getFilesDir(), or the folder the player chose): settings, games,
// saves, the shader cache and the log; set before the game starts (NativeLibrary.setAppDir)
std::filesystem::path Android_AppDir();
void Android_SetAppDir(const std::string& dir);

// The app's native library folder (ApplicationInfo.nativeLibraryDir): the only place Android
// lets an app run programs from, so the build kit's Python and clang/lld are there as
// libpython_exe.so and libllvm.so (tools/package_android.sh). Set with the environment the
// kit's scripts need (NativeLibrary.setBuildEnv).
std::filesystem::path Android_NativeDir();

// A message box: the app shows it (NativeLibrary.showMessage, from any thread; it waits for
// the answer). Without the app (no Java VM attached): logged, and the default answer.
MsgResult Android_MessageBox(const std::string& title, const std::string& text, MsgButtons buttons, MsgIcon icon);

// The game's surface from the app's SurfaceView (window.cpp): nullptr while there is none
// (the app in the background); a new one bumps the generation (the swap chain and its Vulkan
// surface are made again)
void Android_SetSurface(ANativeWindow* window);

// A controller's state from the app (input.cpp): PAD_* buttons (input/gamepad.h) and the
// sticks/triggers, as input.h's PadState
void Android_SetPad(int index, bool connected, uint16_t buttons, int16_t lx, int16_t ly, int16_t rx, int16_t ry, uint8_t lt,
                    uint8_t rt);

// A finger on the game that isn't on an on-screen control: it aims the Wii Remote pointer, as
// the mouse does on a PC (platform/window.h Window_Cursor). x, y: 0..1 across the surface.
void Android_SetPointer(float x, float y, bool down);
// Where that finger is (false when none is down)
bool Android_Pointer(float& x, float& y);

// The phone's own motion sensors (the app's Motion controls), as a DSU controller sends them
// (input/dsu_client.h DsuPad: acceleration in g as the force of gravity in the controller's
// frame, X right, Y up, Z towards the player; rotation in degrees per second, pitch up, yaw
// right, roll), the phone held sideways and facing the player like a controller pointing at
// the screen; on = false when the app stopped reading them
void Android_SetMotion(bool on, const float accel[3], const float gyro[3]);
bool Android_Motion(float accel[3], float gyro[3]);

// A key of a keyboard (or a mouse button) connected to the phone, as a Windows virtual-key code
// (platform/keys.h), as the app reads it
void Android_SetKey(int vk, bool down);

// A screenshot was saved (the app copies it into the phone's pictures)
void Android_ScreenshotSaved(const std::string& path);
