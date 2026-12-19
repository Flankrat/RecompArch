// SPDX-License-Identifier: GPL-3.0-or-later
// The app's Skylanders Portal / Infinity Base screen (FiguresActivity, in the game's process),
// as the desktop hub's Tools > Skylanders Portal / Infinity Base windows (ui/figures_ui.cpp)
// and Dolphin's SkylanderPortalWindow / InfinityBaseWindow: the figures Dolphin knows, the
// figure files in the app's folder, making a new one, and what each slot holds. Putting a
// figure on or taking it off goes through the hub's commands (NativeLibrary.gameCommand:
// skylander-load / -clear, infinity-load / -clear; ios/usb/figures.h).
#include "android.h"
#include "../../config.h"
#include "../../game.h"
#include "../../ios/usb/figures.h"

#include <jni.h>

#include <algorithm>
#include <filesystem>
#include <format>
#include <string>
#include <system_error>
#include <vector>

namespace fs = std::filesystem;

#define NATIVE(ret, name) extern "C" JNIEXPORT ret JNICALL Java_io_github_flankrat_recomparch_NativeLibrary_##name

namespace
{
std::string Str(JNIEnv* env, jstring s)
{
    if (!s) return {};
    const char* c = env->GetStringUTFChars(s, nullptr);
    std::string out = c ? c : "";
    if (c) env->ReleaseStringUTFChars(s, c);
    return out;
}

jobjectArray Array(JNIEnv* env, const std::vector<std::string>& rows)
{
    jobjectArray out = env->NewObjectArray((jsize)rows.size(), env->FindClass("java/lang/String"), nullptr);
    for (jsize i = 0; i < (jsize)rows.size(); i++)
    {
        jstring s = Android_NewString(env, rows[i].c_str());
        env->SetObjectArrayElement(out, i, s);
        env->DeleteLocalRef(s);
    }
    return out;
}

std::string U8(const fs::path& p)
{
    const std::u8string u = p.u8string();
    return std::string(u.begin(), u.end());
}

fs::path Folder(bool skylander) { return skylander ? Figures_SkylanderFolder() : Figures_InfinityFolder(); }
}   // namespace

// Whether the game playing is a Wii game (the game menu offers the USB toys' screens only then)
NATIVE(jboolean, gameIsWii)(JNIEnv*, jclass)
{
    return Game_Is(Game_Current(), "wii");
}

// Whether the portal / base is plugged into the game (config.ini [System]
// emulate_skylander_portal / emulate_infinity_base, Dolphin's Emulate switch): the game's own
// settings, which its USB device list looks at a few times a second (ios/usb/usb_scanner.h),
// so a change plugs it in or out at once; saved to the settings the game uses
NATIVE(jboolean, figureEmulated)(JNIEnv*, jclass, jboolean skylander)
{
    return skylander ? g_config.usbSkylanderPortal : g_config.usbInfinityBase;
}

NATIVE(void, figureSetEmulated)(JNIEnv*, jclass, jboolean skylander, jboolean on)
{
    (skylander ? g_config.usbSkylanderPortal : g_config.usbInfinityBase) = on;
    Config_Save();
}

// What each slot holds: the portal's 16 slots or the base's 9 positions (figures.h Figures_Shown:
// "" nothing yet, "-" taken off, a figure's name, "!why it failed")
NATIVE(jobjectArray, figureSlots)(JNIEnv* env, jclass, jboolean skylander)
{
    return Array(env, Figures_Shown(skylander));
}

// Every figure Dolphin knows, by name, in its list's order (the index is figureCreate's)
NATIVE(jobjectArray, figureNames)(JNIEnv* env, jclass, jboolean skylander)
{
    std::vector<std::string> rows;
    if (skylander)
        for (const SkylanderInfo& s : Figures_Skylanders()) rows.push_back(s.name);
    else
        for (const InfinityInfo& f : Figures_Infinity()) rows.push_back(f.name);
    return Array(env, rows);
}

// The figure files in the app's folder (<user>/skylanders or <user>/infinity), full paths,
// sorted by name
NATIVE(jobjectArray, figureFiles)(JNIEnv* env, jclass, jboolean skylander)
{
    std::vector<std::string> rows;
    std::error_code ec;
    for (const auto& e : fs::directory_iterator(Folder(skylander), ec))
        if (e.is_regular_file(ec)) rows.push_back(U8(e.path()));
    std::sort(rows.begin(), rows.end());
    return Array(env, rows);
}

// The folder new and copied-in figure files go to (made if it isn't there)
NATIVE(jstring, figureFolder)(JNIEnv* env, jclass, jboolean skylander)
{
    std::error_code ec;
    fs::create_directories(Folder(skylander), ec);
    return Android_NewString(env, U8(Folder(skylander)).c_str());
}

// Makes a new, empty figure file of the list's figure `index` in the app's folder, named after
// it (Dolphin's CreateSkyfile / CreateFigureDialog). Returns its path, or "!why" when it
// couldn't. A name already taken gets " (2)", " (3)"...
NATIVE(jstring, figureCreate)(JNIEnv* env, jclass, jboolean skylander, jint index)
{
    std::string name, why;
    if (skylander && index >= 0 && index < (jint)Figures_Skylanders().size())
        name = Figures_Skylanders()[index].name;
    else if (!skylander && index >= 0 && index < (jint)Figures_Infinity().size())
        name = Figures_Infinity()[index].name;
    else
        return Android_NewString(env, "!no such figure");
    // (characters a file name can't have become '_')
    for (char& c : name)
        if (c == '/' || c == '\\' || c == ':' || c == '*' || c == '?' || c == '"' || c == '<' || c == '>' || c == '|') c = '_';
    std::error_code ec;
    fs::create_directories(Folder(skylander), ec);
    const char* ext = skylander ? ".sky" : ".bin";
    fs::path file = Folder(skylander) / fs::u8path(name + ext);
    for (int n = 2; fs::exists(file, ec); n++) file = Folder(skylander) / fs::u8path(std::format("{} ({}){}", name, n, ext));
    const bool ok = skylander
        ? Figures_CreateSkylander(file, Figures_Skylanders()[index].id, Figures_Skylanders()[index].var, why)
        : Figures_CreateInfinity(file, Figures_Infinity()[index].number, why);
    return Android_NewString(env, ok ? U8(file).c_str() : ("!" + why).c_str());
}
