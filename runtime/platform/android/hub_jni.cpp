// SPDX-License-Identifier: GPL-3.0-or-later
// What the hub knows about consoles, handed to the app's screens (NativeLibrary): the table of
// consoles, a console family's settings rows, what was found in a folder, and the credits. The same
// lists, words and rules as the desktop hub's (consoles.h, family/family_settings.h, ui/found_games.h,
// credits.h), so nothing of them is written down again in Kotlin. A row is text with a tab between its
// fields, as everywhere between the app and this library.
#include "android.h"
#include "../../consoles.h"
#include "../../credits.h"
#include "../../family/family_settings.h"
#include "../../install/install.h"
#include "../../ui/found_games.h"

#include <jni.h>

#include <algorithm>
#include <cmath>
#include <filesystem>
#include <format>
#include <string>
#include <vector>

namespace fs = std::filesystem;

namespace
{
std::vector<std::string> List(JNIEnv* env, jobjectArray a)
{
    std::vector<std::string> out;
    for (jsize i = 0, n = a ? env->GetArrayLength(a) : 0; i < n; i++)
    {
        jstring s = (jstring)env->GetObjectArrayElement(a, i);
        out.push_back(Android_Utf8(env, s));
        env->DeleteLocalRef(s);
    }
    return out;
}

jobjectArray Rows(JNIEnv* env, const std::vector<std::string>& rows)
{
    jobjectArray out = env->NewObjectArray((jsize)rows.size(), env->FindClass("java/lang/String"), nullptr);
    for (jsize i = 0; i < (jsize)rows.size(); i++)
    {
        jstring s = Android_NewString(env, rows[i]);
        env->SetObjectArrayElement(out, i, s);
        env->DeleteLocalRef(s);
    }
    return out;
}

// A field of a row: no tabs or line breaks inside
std::string Field(std::string s)
{
    std::replace_if(s.begin(), s.end(), [](char c) { return c == '\t' || c == '\n' || c == '\r'; }, ' ');
    return s;
}

std::vector<std::string> Split(const std::string& row, char by)
{
    std::vector<std::string> out;
    for (size_t at = 0;;)
    {
        const size_t end = row.find(by, at);
        out.push_back(row.substr(at, end == std::string::npos ? end : end - at));
        if (end == std::string::npos) return out;
        at = end + 1;
    }
}

// (a file or folder of the app's is an address, "content://...": kept as it is in a path)
fs::path P(const std::string& s) { return fs::path(std::u8string(s.begin(), s.end())); }
std::string U8(const fs::path& p)
{
    const std::u8string u = p.u8string();
    return std::string(u.begin(), u.end());
}

int Byte(float v) { return (int)std::lround(std::clamp(v, 0.0f, 1.0f) * 255.0f); }
}   // namespace

#define NATIVE(ret, name) extern "C" JNIEXPORT ret JNICALL Java_io_github_flankrat_recomparch_NativeLibrary_##name

// This program's consoles, by name: "<id>\t<name>\t<its colour, RRGGBB>\t<what it installs from>\t<its
// family's id: "" for GameCube and Wii>\t<which key some of its games need (player_key.h), -1: none, or
// this app takes none>\t<that key's name>"
NATIVE(jobjectArray, consoles)(JNIEnv* env, jclass)
{
    std::vector<std::string> rows;
    for (size_t i = 0; i < Consoles_Count(); i++)
    {
        const ConsoleInfo& c = Consoles_At(i);
        const bool key = c.needsKey && PlayerKey_Supported();
        rows.push_back(std::format("{}\t{}\t{:02X}{:02X}{:02X}\t{}\t{}\t{}\t{}", c.id, c.name, Byte(c.color[0]), Byte(c.color[1]),
                                   Byte(c.color[2]), c.files, c.family, key ? (int)c.key : -1, key ? PlayerKey_Info(c.key).name : ""));
    }
    return Rows(env, rows);
}

// From how many consoles with games on the choice of one is shown (consoles.h)
NATIVE(jint, consoleListFrom)(JNIEnv*, jclass) { return (jint)kConsoleListFrom; }

// The endings of the files the installer takes, lower case, without the dot ("iso")
NATIVE(jobjectArray, gameFileEndings)(JNIEnv* env, jclass)
{
    std::string filter;
    for (const wchar_t* p = kInstallImageFilter; *p; p++) filter += (char)*p;   // (plain ASCII)
    std::vector<std::string> out;
    for (const std::string& pattern : Split(filter, ';'))
        // (not "default.xex": a game's folder can't be picked in the app)
        if (pattern.compare(0, 2, "*.") == 0) out.push_back(pattern.substr(2));
    return Rows(env, out);
}

// The settings rows of a console's own family (family/family_settings.h), none for GameCube and Wii:
// "<config.ini's section/key>\t<label>\t<help>\t<page: graphics, controllers, audio, system>\t<kind:
// bool, choice, int, float, text>\t<smallest>\t<largest>\t<1: at once while playing>\t<choices:
// value=label, a \x1F between>"
NATIVE(jobjectArray, familyRows)(JNIEnv* env, jclass, jstring console)
{
    std::vector<std::string> rows;
    if (const FamilySettingsTable* t = FamilySettings_ForConsole(Android_Utf8(env, console).c_str()))
        for (uint32_t i = 0; i < t->count; i++)
        {
            const RaSetting& r = t->rows[i];
            const char* kind = r.type == RA_SETTING_BOOL     ? "bool"
                               : r.type == RA_SETTING_CHOICE ? "choice"
                               : r.type == RA_SETTING_INT    ? "int"
                               : r.type == RA_SETTING_FLOAT  ? "float"
                                                             : "text";
            std::string choices;
            if (r.type == RA_SETTING_CHOICE)
                for (const auto& [value, label] : FamilySettings_Choices(r)) choices += (choices.empty() ? "" : "\x1F") + value + "=" + label;
            rows.push_back(std::format("{}/{}\t{}\t{}\t{}\t{}\t{}\t{}\t{}\t{}", t->id, r.key, Field(r.label), Field(r.help ? r.help : ""),
                                       r.page, kind, r.min, r.max, r.live ? 1 : 0, Field(choices)));
        }
    return Rows(env, rows);
}

// What is in the folders the player added (ui/found_games.h FoundGames_List). folders, unknown, crashed:
// addresses; images: "<address>\t<game ID>"; games: "<ID>\t<title>\t<console's name>\t<address of the
// file its entry stands for>\t<1 installed>\t<1 no recipe>". One row per file, in the order to show:
// "<state: ready, installed, copy, norecipe, unreadable, unknown>\t<that in words>\t<why, or "">\t
// <address>\t<title, or "">\t<console, or "">"
NATIVE(jobjectArray, foundGames)(JNIEnv* env, jclass, jobjectArray folders, jobjectArray images, jobjectArray unknown, jobjectArray crashed,
                                 jobjectArray games)
{
    auto paths = [&](jobjectArray a) {
        std::vector<fs::path> out;
        for (const std::string& s : List(env, a)) out.push_back(P(s));
        return out;
    };
    std::vector<FoundImage> files;
    for (const std::string& row : List(env, images))
        if (const auto f = Split(row, '\t'); f.size() >= 2) files.push_back({ P(f[0]), f[1] });
    std::vector<KnownGame> known;
    for (const std::string& row : List(env, games))
        if (const auto f = Split(row, '\t'); f.size() >= 6) known.push_back({ f[0], f[1], f[2], P(f[3]), f[4] == "1", f[5] == "1" });
    std::vector<std::string> rows;
    for (const FoundGame& g : FoundGames_List(paths(folders), files, paths(unknown), paths(crashed), known))
    {
        const char* state = "unknown";
        switch (g.state)
        {
        case FoundGame::State::Ready: state = "ready"; break;
        case FoundGame::State::Installed: state = "installed"; break;
        case FoundGame::State::Copy: state = "copy"; break;
        case FoundGame::State::NoRecipe: state = "norecipe"; break;
        case FoundGame::State::Unreadable: state = "unreadable"; break;
        case FoundGame::State::Unknown: break;
        }
        rows.push_back(std::format("{}\t{}\t{}\t{}\t{}\t{}", state, FoundGame_StateText(g.state), FoundGame_Why(g.state), U8(g.file),
                                   Field(g.title), Field(g.console)));
    }
    return Rows(env, rows);
}

// The credits from CREDITS.md's text (credits.h; UTF-8, from the app's assets):
// "<section>\t<name>\t<link, or "">\t<what it is used for>\t<licence, or "">"
NATIVE(jobjectArray, credits)(JNIEnv* env, jclass, jbyteArray markdown)
{
    std::string text((size_t)env->GetArrayLength(markdown), '\0');
    env->GetByteArrayRegion(markdown, 0, (jsize)text.size(), (jbyte*)text.data());
    std::vector<std::string> rows;
    for (const CreditEntry& e : Credits_Parse(text))
        rows.push_back(std::format("{}\t{}\t{}\t{}\t{}", Field(e.section), Field(e.name), Field(e.url), Field(e.text), Field(e.licence)));
    return Rows(env, rows);
}
