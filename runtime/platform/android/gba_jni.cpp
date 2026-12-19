// SPDX-License-Identifier: GPL-3.0-or-later
// The app's GBA (Integrated) settings (SettingsActivity, Controls): the GBA BIOS and each
// port's cartridge, as the desktop hub's Controllers window offers them (ui/controllers_ui.cpp,
// Dolphin's GBA settings). Android hands the app a picked file as a descriptor, so it is copied
// into the app's folder: the BIOS to gba/gba_bios.bin (where the core looks when config.ini
// [GBA] bios is empty, hw/gba_core.cpp; Dolphin's GBA/gba_bios.bin) and a ROM to gba/roms/,
// whose path the app then saves as [GBA] romN. Saves go to gba/saves/ as on the PC.
#include "android.h"
#include "../../platform/platform.h"

#include <jni.h>

#include <filesystem>
#include <format>
#include <fstream>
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

std::string U8(const fs::path& p)
{
    const std::u8string u = p.u8string();
    return std::string(u.begin(), u.end());
}

fs::path GbaDir() { return Platform_UserDir() / "gba"; }

// The whole file at `source` (a /proc/self/fd/<n> path from the app)
bool ReadAll(const std::string& source, std::vector<char>& data)
{
    std::ifstream in(source, std::ios::binary);
    if (!in) return false;
    data.assign(std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>());
    return true;
}

bool WriteAll(const fs::path& file, const std::vector<char>& data)
{
    std::error_code ec;
    fs::create_directories(file.parent_path(), ec);
    std::ofstream out(file, std::ios::binary | std::ios::trunc);
    out.write(data.data(), (std::streamsize)data.size());
    return (bool)out;
}
}   // namespace

// Whether the GBA BIOS is in the app's folder (gba/gba_bios.bin)
NATIVE(jboolean, gbaHasBios)(JNIEnv*, jclass)
{
    std::error_code ec;
    return fs::is_regular_file(GbaDir() / "gba_bios.bin", ec);
}

// Copies a picked GBA BIOS into the app's folder. "" when done, else why not. A GBA BIOS is
// 16 KiB; anything else is refused rather than giving the core a file it can't boot.
NATIVE(jstring, gbaImportBios)(JNIEnv* env, jclass, jstring source)
{
    std::vector<char> data;
    if (!ReadAll(Str(env, source), data)) return Android_NewString(env, "The file couldn't be read.");
    if (data.size() != 16384)
        return Android_NewString(env, std::format("That isn't a GBA BIOS: a GBA BIOS is 16 KB (16384 bytes), this file is {} bytes.", data.size()).c_str());
    if (!WriteAll(GbaDir() / "gba_bios.bin", data)) return Android_NewString(env, "The BIOS couldn't be saved in the app's folder.");
    return Android_NewString(env, "");
}

// Copies a picked GBA ROM into the app's gba/roms folder under its own name (a file of that
// name already there is replaced: the same cartridge picked again). Returns the copy's path,
// for config.ini [GBA] romN, or "!why".
NATIVE(jstring, gbaImportRom)(JNIEnv* env, jclass, jstring source, jstring name)
{
    std::string n = Str(env, name);
    for (char& c : n)
        if (c == '/' || c == '\\') c = '_';   // (a name, never a path)
    if (n.empty() || n == "." || n == "..") n = "cartridge.gba";
    std::vector<char> data;
    if (!ReadAll(Str(env, source), data)) return Android_NewString(env, "!The file couldn't be read.");
    // (GBA ROMs are at most 32 MiB; a much bigger file is a disc image or the like)
    if (data.size() < 192 || data.size() > 32 * 1024 * 1024) return Android_NewString(env, "!That doesn't look like a GBA ROM (.gba).");
    const fs::path file = GbaDir() / "roms" / fs::u8path(n);
    if (!WriteAll(file, data)) return Android_NewString(env, "!The ROM couldn't be saved in the app's folder.");
    return Android_NewString(env, U8(file).c_str());
}
