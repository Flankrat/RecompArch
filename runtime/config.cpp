// SPDX-License-Identifier: GPL-3.0-or-later
// The settings and their config.ini file (config.h).
#include "config.h"
#include "app_info.h"
#include "log.h"
#include "family/family_settings.h"
#include "install/library_consoles.h"
#include "platform/utf8_text.h"

#include <algorithm>
#include <cctype>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <map>
#include <random>
#include <set>
#include <thread>
#include <utility>

#ifdef _WIN32
#include <process.h>   // (_getpid)
#else
#include <unistd.h>    // (getpid)
#endif

namespace fs = std::filesystem;

#ifdef _WIN32
extern "C" __declspec(dllimport) unsigned int __stdcall GetACP(void);   // (all this file needs of windows.h)
#endif

bool Platform_ReplaceFile(const std::string& from, const std::string& to);   // platform/platform.h

Config g_config;
bool g_hiddenRun = false;

const char* const kControllerTypes[8] = { "auto", "gamecube", "wiiremote", "realwiiremote",
                                          "none", "gc_adapter", "gba", "gba_emu" };
const char* const kBindActions[12] = { "jump", "slash", "wii_b", "shake_nunchuk", "guard", "nunchuk_c",
                                       "plus", "minus", "button_1", "button_2", "thrust", "pull_back" };
const char* const kShaderModes[4] = { "specialized", "skip", "hybrid", "ubershaders" };
const char* const kEfbCopyModes[3] = { "auto", "ram", "gpu" };
const char* const kKeyActions[21] = { "jump", "slash", "wii_b", "shake_nunchuk", "guard", "nunchuk_c",
                                      "plus", "minus", "button_1", "button_2", "thrust", "pull_back",
                                      "home", "dpad_up", "dpad_down", "dpad_left", "dpad_right",
                                      "move_up", "move_down", "move_left", "move_right" };

namespace
{
// first line of a game's own file in layered mode; existing files are recognised by it
const char kLayeredMarker[] = "; game settings: only what differs from the global settings";

// value names of the settings stored as a number
const char* const kMouseCursor[] = { "movement", "always", "never" };
const char* const kAspectRatio[] = { "auto", "16:9", "4:3", "stretch", "custom" };
const char* const kTextureFilter[] = { "default", "nearest", "linear" };
const char* const kColorSpace[] = { "ntsc-m", "ntsc-j", "pal" };
const char* const kFreeLookControl[] = { "six-axis", "first-person", "orbital" };
const char* const kStereoMode[] = { "off", "side-by-side", "top-and-bottom", "anaglyph", "passive" };
const char* const kAutoOnOff[] = { "auto", "on", "off" };
const char* const kLanguage[] = { "japanese", "english", "german", "french", "spanish", "italian", "dutch" };
const char* const kSlotDevice[] = { "nothing", "memory-card", "microphone" };

std::string s_settingsFile;          // the file in use (Config_Path)
bool s_layered = false;      // game file on top of global settings
Config s_global;             // the global settings, while layered
std::string s_globalPath;    // the file they came from
Config s_below;              // what the file in use lies on, while layered: the global settings, with
                             // the game's console's own on top (a console's file: the global ones)
std::string s_consolePath;   // the console's file under a game's ("": none)
bool s_editConsole = false;  // the file in use is a console's (Config_UseConsole)

// The lines (section, key) the file in use holds as its own. A line stays until it is put back
// (Config_ResetToGlobal), also while its value happens to be the one below it: that one can change, and
// the game must keep what the player chose for it.
using LineKey = std::pair<std::string, std::string>;
std::set<LineKey> s_ownLines;
std::set<LineKey> s_consoleLines;   // the same of the console's file under a game's

// ---- small text helpers

std::string Trim(const std::string& s)
{
    const char* ws = " \t\r\n";
    size_t a = s.find_first_not_of(ws);
    if (a == std::string::npos) return {};
    size_t b = s.find_last_not_of(ws);
    return s.substr(a, b - a + 1);
}

std::string Lower(std::string s)
{
    for (char& ch : s) ch = (char)std::tolower((unsigned char)ch);
    return s;
}

// true for 1/true/yes/on in any case, false for everything else
bool ReadBool(const std::string& v)
{
    std::string l = Lower(v);
    return l == "1" || l == "true" || l == "yes" || l == "on";
}

int ReadInt(const std::string& v) { return std::atoi(v.c_str()); }
int ReadInt(const std::string& v, int lo, int hi) { return std::clamp(ReadInt(v), lo, hi); }
float ReadFloat(const std::string& v, float lo, float hi) { return std::clamp(std::strtof(v.c_str(), nullptr), lo, hi); }

// index of v (any case) in names, or fallback
template <size_t N>
int ReadName(const std::string& v, const char* const (&names)[N], int fallback)
{
    std::string l = Lower(v);
    for (size_t i = 0; i < N; i++)
        if (l == names[i]) return (int)i;
    return fallback;
}

// the name for value, after pulling value into the table's range
template <size_t N>
const char* NameOf(const char* const (&names)[N], int value)
{
    return names[std::clamp(value, 0, (int)N - 1)];
}

const char* BoolText(bool b) { return b ? "true" : "false"; }

// ---- paths: relative to the folder of the file in use, so a copied program folder finds its own data

// a path read from base's file, made absolute against base's folder
std::string ReadPath(const std::string& v, const std::string& base)
{
    if (v.empty() || base.empty()) return v;
    fs::path p(v);
    if (p.is_absolute()) return v;
    return (fs::path(base).parent_path() / p).lexically_normal().string();
}

// a path as written into base's file: relative when it lies inside that file's folder
std::string WritePath(const std::string& stored, const std::string& base)
{
    if (stored.empty() || base.empty()) return stored;
    std::error_code ec;
    fs::path dir = fs::path(base).parent_path();
    if (dir.empty()) dir = ".";
    fs::path folder = fs::weakly_canonical(dir, ec);
    if (ec) return stored;
    fs::path target = fs::weakly_canonical(fs::path(stored), ec);
    if (ec) return stored;
    // a path-wise comparison: "ProgramA2" never counts as inside "ProgramA"
    fs::path rel = target.lexically_relative(folder);
    if (rel.empty() || rel.is_absolute() || *rel.begin() == "..") return stored;
    return rel.generic_string();
}

// ---- reading

// One "key = value" line of a section into c. base is the file the text came from (for paths).
void ReadSetting(const std::string& section, const std::string& rawKey, const std::string& v, Config& c,
                 const std::string& base)
{
    const std::string key = Lower(rawKey);
    // helpers for the numbered keys (controller1, rom3, ...)
    auto numbered = [&](const char* fmtPrefix, const char* suffix, int& index) {
        for (int i = 0; i < 4; i++)
            if (key == std::string(fmtPrefix) + std::to_string(i + 1) + suffix) { index = i; return true; }
        return false;
    };
    int n = 0;

    if (section == "video")
    {
        if (key == "frame_rate") c.frameRate = ReadInt(v) >= 60 ? 60 : 30;
        else if (key == "internal_scale") c.internalScale = ReadInt(v, 1, 8);
        else if (key == "xbox_scale") c.xboxScale = ReadInt(v, 1, 4);
        else if (key == "window_width") c.windowWidth = std::max(ReadInt(v), 320);
        else if (key == "window_height") c.windowHeight = std::max(ReadInt(v), 240);
        else if (key == "fullscreen") c.fullscreen = ReadBool(v);
        else if (key == "vsync") c.vsync = ReadBool(v);
        else if (key == "widescreen") c.widescreen = ReadBool(v);
        else if (key == "render_to_main_window") c.renderToMain = ReadBool(v);
        else if (key == "keep_window_on_top") c.keepOnTop = ReadBool(v);
        else if (key == "mouse_cursor") c.mouseCursor = ReadName(v, kMouseCursor, 0);
        else if (key == "aspect_ratio") c.aspectRatio = ReadName(v, kAspectRatio, 0);
        else if (key == "custom_aspect_ratio")
        {
            int w = 0, h = 0;
            if (std::sscanf(v.c_str(), "%d:%d", &w, &h) == 2 && w > 0 && h > 0)
            {
                c.customAspectW = std::min(w, 1000);
                c.customAspectH = std::min(h, 1000);
            }
        }
        else if (key == "auto_adjust_window_size") c.autoAdjustWindow = ReadBool(v);
        else if (key == "show_fps") c.showFps = ReadBool(v);
        else if (key == "show_graphics_stats") c.showGxStats = ReadBool(v);
        else if (key == "crop") c.cropCustom = ReadBool(v);
        else if (key == "crop_pixels")
        {
            int e[4];
            if (std::sscanf(v.c_str(), "%d , %d , %d , %d", &e[0], &e[1], &e[2], &e[3]) == 4)
                for (int i = 0; i < 4; i++) c.crop[i] = std::clamp(e[i], 0, 200);
        }
        else if (key == "anisotropy") c.anisotropy = ReadInt(v, 1, 16);
        else if (key == "texture_filtering") c.textureFilter = ReadName(v, kTextureFilter, 0);
        else if (key == "disable_fog") c.disableFog = ReadBool(v);
        else if (key == "per_pixel_lighting") c.perPixelLighting = ReadBool(v);
        else if (key == "msaa")
        {
            int m = ReadInt(v);
            c.msaa = m >= 8 ? 8 : m >= 4 ? 4 : m >= 2 ? 2 : 1;
        }
        else if (key == "ssaa") c.ssaa = ReadBool(v);
        else if (key == "post_processing_shader") c.postProcessingShader = v;
        else if (key == "correct_color_space") c.correctColorSpace = ReadBool(v);
        else if (key == "game_color_space") c.gameColorSpace = ReadName(v, kColorSpace, 0);
        else if (key == "correct_gamma") c.correctGamma = ReadBool(v);
        else if (key == "game_gamma") c.gameGamma = ReadFloat(v, 1.0f, 4.0f);
        else if (key == "sdr_display_gamma_srgb") c.sdrDisplayGammaSRGB = ReadBool(v);
        else if (key == "sdr_display_custom_gamma") c.sdrDisplayCustomGamma = ReadFloat(v, 1.0f, 4.0f);
        else if (key == "free_look") c.freeLook = ReadBool(v);
        else if (key == "free_look_control") c.freeLookControl = ReadName(v, kFreeLookControl, 0);
        else if (key == "graphics_mods") c.graphicsMods = ReadBool(v);
        else if (key == "stereo_mode") c.stereoMode = ReadName(v, kStereoMode, 0);
        else if (key == "stereo_depth") c.stereoDepth = ReadInt(v, 0, 100);
        else if (key == "stereo_convergence") c.stereoConvergence = ReadInt(v, 0, 1000);
        else if (key == "stereo_swap_eyes") c.stereoSwapEyes = ReadBool(v);
        else if (key == "widescreen_hack") c.widescreenHack = ReadBool(v);
        else if (key == "arbitrary_mipmap_detection") c.arbitraryMipmaps = ReadName(v, kAutoOnOff, 0);
        else if (key == "scaled_efb_copies") c.scaledEfbCopies = ReadName(v, kAutoOnOff, 0);
        else if (key == "gpu_thread") c.gpuThread = ReadBool(v);
        else if (key == "shader_mode")
        {
            // exact names only; anything else leaves the mode as it was
            for (int i = 0; i < 4; i++)
                if (v == kShaderModes[i]) c.shaderMode = i;
        }
        else if (key == "async_shaders")
        {
            // an older key: turning it off meant the specialized mode
            if (!ReadBool(v)) c.shaderMode = 0;
        }
        else if (key == "efb_copies") c.efbCopies = ReadName(v, kEfbCopyModes, 0);
        else if (key == "backend") c.gfxBackend = v.empty() ? "auto" : Lower(v);
        else if (key == "texture_pack") c.texturePack = ReadBool(v);
        else if (key == "texture_pack_dir") c.texturePackDir = v;
    }
    else if (section == "system")
    {
        if (key == "language")
        {
            int l = ReadName(v, kLanguage, -1);
            if (l >= 0) c.language = l;
            else if (!v.empty() && std::isdigit((unsigned char)v[0])) c.language = ReadInt(v, 0, 6);
            else
            {
                LOG_WARN("config.ini: language \"{}\" is not known, using english", v);
                c.language = 1;
            }
        }
        else if (key == "pause_on_focus_loss") c.pauseOnFocusLoss = ReadBool(v);
        else if (key == "fully_native") c.fullyNative = ReadBool(v);
        else if (key == "emulation_speed") c.emulationSpeed = ReadInt(v, 10, 1000);
        else if (key == "fast_forward_speed") c.fastForwardSpeed = ReadInt(v, 10, 1000);
        else if (key == "gc_slot_a") c.gcSlotA = ReadName(v, kSlotDevice, 1);
        else if (key == "gc_slot_b") c.gcSlotB = ReadName(v, kSlotDevice, 0);
        else if (key == "emulate_skylander_portal") c.usbSkylanderPortal = ReadBool(v);
        else if (key == "emulate_infinity_base") c.usbInfinityBase = ReadBool(v);
        else if (key == "emulate_wii_speak") c.usbWiiSpeak = ReadBool(v);
        else if (key == "wii_speak_muted") c.wiiSpeakMuted = ReadBool(v);
        else if (key == "wii_speak_volume") c.wiiSpeakVolume = ReadInt(v, -50, 50);
        else if (numbered("emulate_logitech_mic", "", n)) c.usbLogitechMic[n] = ReadBool(v);
        else if (numbered("logitech_mic", "_muted", n)) c.logitechMicMuted[n] = ReadBool(v);
        else if (numbered("logitech_mic", "_volume", n)) c.logitechMicVolume[n] = ReadInt(v, -50, 50);
        else if (key == "usb_passthrough_devices") c.usbPassthroughDevices = v;
        else if (key == "usb_passthrough_disguise_playstation") c.usbDisguisePlayStation = ReadBool(v);
        else if (key == "volume") c.volume = ReadInt(v, 0, 100);
        else if (key == "dump_textures") c.dumpTextures = ReadBool(v);
        else if (key == "check_updates") c.checkUpdates = ReadBool(v);
        else if (key == "game_covers") c.gameCovers = ReadBool(v);
        else if (key == "console_list") c.consoleList = ReadBool(v);
        else if (key == "settings_version") c.settingsVersion = ReadInt(v);
        // (recompiled_sound: an older key with no effect any more, ignored like any unknown key)
    }
    else if (section == "input")
    {
        if (key == "rumble") c.rumble = ReadBool(v);
        else if (key == "rumble_strength") c.rumbleStrength = ReadInt(v, 10, 100);
        else if (key == "remote_speaker") c.remoteSpeaker = ReadBool(v);
        else if (key == "wiimote_scan") c.wiimoteScan = ReadBool(v);
        else if (key == "dsu_enabled") c.dsuEnabled = ReadBool(v);
        else if (key == "dsu_servers") c.dsuServers = v;
        else if (numbered("controller", "", n))
        {
            // exact names only; an unknown name keeps the old value
            for (int t = 0; t < 8; t++)
            {
                if (v != kControllerTypes[t]) continue;
                if (t == 2 || t == 3)
                {
                    // files from before Wii Remotes had settings of their own put them here
                    c.wiimoteType[n] = t;
                    c.controllerType[n] = 0;
                }
                else
                    c.controllerType[n] = t;
            }
        }
        else if (numbered("wiimote", "", n))
        {
            // only the kinds that make sense for a Wii Remote: auto, wiiremote, realwiiremote, none
            for (int t : { 0, 2, 3, 4 })
                if (v == kControllerTypes[t]) c.wiimoteType[n] = t;
        }
        else if (numbered("gcpad_profile", "", n)) c.padProfile[n] = v;
        else if (numbered("wiimote_profile", "", n)) c.wiimoteProfile[n] = v;
        else if (numbered("xbox_profile", "", n)) c.xboxProfile[n] = v;
        else if (key == "body_input") c.bodyInput = v.empty() ? "controller" : v;
        else if (key == "camera_device") c.cameraDevice = v;
        else if (key == "camera_mirror") c.cameraMirror = ReadBool(v);
        else
            for (int i = 0; i < 12; i++)
                if (key == kBindActions[i]) c.bind[i] = v;
    }
    else if (section == "keyboard")
    {
        for (int i = 0; i < 21; i++)
            if (key == kKeyActions[i]) c.keys[i] = v;
    }
    else if (section == "mods")
    {
        // each line adds one mod to the list
        if ((key == "on" || key == "off") && !v.empty()) c.mods.push_back({ v, key == "on" });
    }
    else if (section == "options")
    {
        // game IDs are upper case: the key is used as written
        const std::string optKey = Trim(rawKey);
        if (!optKey.empty()) c.gameOptions[optKey] = ReadBool(v);
    }
    else if (section == "paths")
    {
        if (key == "data") c.dataDir = ReadPath(v, base);
        else if (key == "iso") c.isoPath = ReadPath(v, base);
        else if (key == "mods") c.modsDir = ReadPath(v, base);
    }
    else if (section == "gba")
    {
        if (key == "bios") c.gbaBios = ReadPath(v, base);
        else if (numbered("rom", "", n)) c.gbaRom[n] = ReadPath(v, base);
    }
    else if (FamilySettings_ForId(section))
    {
        // a console family's row ([x360], [xbox]): kept when its row can hold the value, else
        // the row keeps its default; a key no row has (a newer program's) is kept as it is
        const std::string full = section + "." + key;
        std::string value = v;
        const RaSetting* row = FamilySettings_Row(full);
        if (!row || FamilySettings_Normalise(*row, value)) c.familySettings[full] = value;
        else LOG_WARN("settings: [{}] {} = {} is not a value it can have; its default is used", section, key, v);
    }
}

// Reads config.ini text into c (only what it holds); relative paths are taken from base's folder
void ParseInto(const std::string& text, Config& c, const std::string& base)
{
    std::string section;   // lower-cased; empty before the first header
    size_t pos = 0;
    while (pos <= text.size())
    {
        size_t end = text.find('\n', pos);
        if (end == std::string::npos) end = text.size();
        const std::string line = Trim(text.substr(pos, end - pos));
        pos = end + 1;

        if (line.empty() || line[0] == ';' || line[0] == '#') continue;
        if (line[0] == '[')
        {
            size_t close = line.find(']');
            section = Lower(Trim(line.substr(1, close == std::string::npos ? std::string::npos : close - 1)));
            continue;
        }
        size_t eq = line.find('=');
        if (eq == std::string::npos || section.empty()) continue;
        std::string value = Trim(line.substr(eq + 1));
#ifdef _WIN32
        // The program's narrow strings are UTF-8 (data/windows/recomparch.manifest), and a path made
        // of anything else throws. A file from before that, or one saved by an editor in the system's
        // code page, can have such a path: without this the program would end at every start.
        if (GetACP() == 65001) value = Utf8_FromForeign(value);
#endif
        ReadSetting(section, Trim(line.substr(0, eq)), value, c, base);
    }
}

// whole file as text; false when it can't be opened
bool ReadFile(const std::string& path, std::string& text)
{
    std::error_code ec;
    if (fs::is_directory(fs::path(path), ec)) return false;
    std::ifstream f(fs::path(path), std::ios::binary);
    if (!f) return false;
    text.assign(std::istreambuf_iterator<char>(f), std::istreambuf_iterator<char>());
    return true;
}

// Settings files that were there but gave nothing when they were loaded: empty, or not to be opened. The
// settings in memory aren't what they hold, so they aren't written over them unasked (Config_Save)
std::set<std::string> s_unread;

// A settings file is never empty: one that is, or can't be opened, is most likely being saved by another
// program just now (older versions could leave it empty for a moment), so it is looked at again for a fifth
// of a second. False: it still gives nothing. A file that isn't there is no such case (missing).
bool ReadSettings(const std::string& path, std::string& text, bool& missing)
{
    for (int i = 0;; i++)
    {
        std::error_code ec;
        missing = !fs::exists(fs::path(path), ec) && !ec;
        if (missing) return false;
        text.clear();
        if (ReadFile(path, text) && !Trim(text).empty()) return true;
        if (i == 10) return false;
        std::this_thread::sleep_for(std::chrono::milliseconds(20));
    }
}

bool StartsWithMarker(const std::string& text)
{
    return text.compare(0, sizeof(kLayeredMarker) - 1, kLayeredMarker) == 0;
}

// ---- writing

// Builds the file text line by line
struct Writer
{
    std::string out;
    void Comment(const std::string& text) { out += "; " + text + "\n"; }
    void Set(const std::string& key, const std::string& value) { out += key + " = " + value + "\n"; }
    void Section(const char* header)
    {
        if (!out.empty()) out += "\n";
        out += header;
        out += "\n";
    }
};

// A settings text's lines: (section header, setting line)
using Pair = std::pair<std::string, std::string>;
std::vector<Pair> Lines(const std::string& text)
{
    std::vector<Pair> list;
    std::string section;
    size_t pos = 0;
    while (pos < text.size())
    {
        size_t end = text.find('\n', pos);
        if (end == std::string::npos) end = text.size();
        std::string line = text.substr(pos, end - pos);
        pos = end + 1;
        if (line.empty() || line[0] == ';') continue;
        if (line[0] == '[') section = line;
        else list.emplace_back(section, line);
    }
    return list;
}

LineKey KeyOf(const Pair& line) { return { Lower(line.first), Lower(Trim(line.second.substr(0, line.second.find('=')))) }; }

// Whether a line can be a game's (or console's) own while it says what lies below it: not the program's
// own settings, which v0.1.54 put into games' files, nor what always follows other rules
bool CanStay(const LineKey& key)
{
    static const std::set<std::string> kHubs = { "settings_version", "check_updates", "game_covers", "console_list" };
    return key.first != "[mods]" && key.first != "[options]" && key.first != "[paths]" &&
           !(key.first == "[system]" && kHubs.count(key.second));
}

// Which game is played, with which disc image: never a console's
bool NotAConsoles(const LineKey& key) { return key.first == "[paths]" && (key.second == "data" || key.second == "iso"); }

// The whole text of a settings file for c, its paths written for base's folder. allFamilies: with the lines of
// every console family, also one whose consoles this build doesn't have and c holds nothing of. Two texts
// compared line by line both have them: with those of one side only, all of them would look changed.
std::string TextOf(const Config& c, const std::string& base, bool allFamilies);

// The lines a layered file holds, as far as they count: those written as `in use` (the settings read
// from it) would be. A damaged value was not taken, so it isn't the player's choice.
std::set<LineKey> LinesOf(const std::string& fileText, const Config& inUse, const std::string& file)
{
    const std::vector<Pair> used = Lines(TextOf(inUse, file, true));
    const std::set<Pair> usedSet(used.begin(), used.end());
    std::map<std::string, std::string> header;   // "[video]" -> "[Video]"
    for (const Pair& p : used) header[Lower(p.first)] = p.first;
    std::set<LineKey> own;
    for (const Pair& p : Lines(fileText))
    {
        const LineKey key = KeyOf({ Trim(p.first), p.second });
        const size_t eq = p.second.find('=');
        if (eq == std::string::npos || !CanStay(key)) continue;
        const std::string line = Trim(p.second.substr(0, eq)) + " = " + Trim(p.second.substr(eq + 1));
        if (usedSet.count({ header[key.first], line })) own.insert(key);
    }
    return own;
}

// The line a member of Config is written as (found once each by changing it in a spare Config)
LineKey LineOfMember(size_t offset, size_t size, bool text)
{
    static std::map<size_t, LineKey> known;
    if (auto it = known.find(offset); it != known.end()) return it->second;
    static const Config kDefault;
    Config other;
    if (text) *(std::string*)((char*)&other + offset) += "x";
    else if (size == 1) *((bool*)&other + offset) = !*((bool*)&other + offset);
    else *((unsigned char*)&other + offset) ^= 1;
    const std::vector<Pair> a = Lines(Config_Text(kDefault)), b = Lines(Config_Text(other));
    LineKey key;
    for (size_t i = 0; i < a.size() && i < b.size(); i++)
        if (a[i] != b[i]) key = KeyOf(a[i]);
    return known[offset] = key;
}

// (a line that holds several values, each a row on the page: a value counts as own when it differs)
bool OneValueLine(const LineKey& key) { return key.second != "crop_pixels" && key.second != "custom_aspect_ratio"; }

LineKey LineOfFamily(const std::string& key)
{
    const size_t dot = key.find('.');
    return { "[" + Lower(key.substr(0, dot)) + "]", dot == std::string::npos ? "" : Lower(key.substr(dot + 1)) };
}

// The layered game file: the marker, then only the game's own lines: those that differ from what lies
// under it, and those it had already (a console's file the same way)
// (config over below; own: those lines, afterwards those written; console: it is a console's file)
std::string LayeredText(const Config& config, const Config& below, std::set<LineKey>& own, bool console, const std::string& file)
{
    const std::vector<Pair> game = Lines(TextOf(config, file, true));
    const std::vector<Pair> global = Lines(TextOf(below, file, true));
    const std::set<Pair> globalSet(global.begin(), global.end());

    std::string out = std::string(kLayeredMarker) + "\n";
    out += console ? "; for every game of this console, unless the game has its own. Everything else comes from the\n"
                           "; global config.ini of the launcher (hub). Remove a line here to use the global value again.\n"
                         : "; Everything else comes from the console's file in consoles/, if it has one, and the global\n"
                           "; config.ini of the launcher (hub). Remove a line here to use that value again.\n";
    std::string current;   // section whose header was written last
    std::set<LineKey> written;
    for (const Pair& p : game)
    {
        // a game's mod list and options are always its own; other lines only when they differ
        const bool always = p.first == "[Mods]" || p.first == "[Options]";
        if (always && console) continue;   // (a console has neither)
        const LineKey key = KeyOf(p);
        if (console && NotAConsoles(key)) continue;
        if (!always && globalSet.count(p) && !own.count(key)) continue;
        if (CanStay(key)) written.insert(key);
        if (p.first != current)
        {
            out += "\n" + p.first + "\n";
            current = p.first;
        }
        out += p.second + "\n";
    }
    own = std::move(written);
    return out;
}

// whether [p, p + size) lies inside g_config; its offset goes to offset
bool InsideConfig(const void* p, size_t size, size_t& offset)
{
    const uintptr_t base = (uintptr_t)&g_config, at = (uintptr_t)p;
    if (at < base || at + size > base + sizeof(Config)) return false;
    offset = at - base;
    return true;
}

std::string TextOf(const Config& c, const std::string& base, bool allFamilies)
{
    Writer w;
    w.Comment(std::format("{}: its settings file. Most entries can also be changed in the program itself, in the launcher before a game starts or in the hub while one is running.",
                          AppInfo::kName));

    w.Section("[Video]");
    w.Comment("frames per second the game runs at: 30 or 60");
    w.Set("frame_rate", std::to_string(c.frameRate));
    w.Comment("rendering resolution as a multiple of the console's: 1 to 8 (Xbox games: 1 to 4)");
    w.Set("internal_scale", std::to_string(c.internalScale));
    w.Set("xbox_scale", std::to_string(c.xboxScale));
    w.Comment("window size in pixels (at least 320 x 240)");
    w.Set("window_width", std::to_string(c.windowWidth));
    w.Set("window_height", std::to_string(c.windowHeight));
    w.Comment("on/off switches: true or false");
    w.Set("fullscreen", BoolText(c.fullscreen));
    w.Set("vsync", BoolText(c.vsync));
    w.Set("widescreen", BoolText(c.widescreen));
    w.Set("render_to_main_window", BoolText(c.renderToMain));
    w.Set("keep_window_on_top", BoolText(c.keepOnTop));
    w.Comment("mouse pointer over the game: movement (shown while it moves), always, never");
    w.Set("mouse_cursor", NameOf(kMouseCursor, c.mouseCursor));
    w.Comment("picture shape: auto, 16:9, 4:3, stretch, custom (custom uses custom_aspect_ratio, W:H)");
    w.Set("aspect_ratio", NameOf(kAspectRatio, c.aspectRatio));
    w.Set("custom_aspect_ratio", std::format("{}:{}", c.customAspectW, c.customAspectH));
    w.Comment("resize the window to fit the picture; counters on screen");
    w.Set("auto_adjust_window_size", BoolText(c.autoAdjustWindow));
    w.Set("show_fps", BoolText(c.showFps));
    w.Set("show_graphics_stats", BoolText(c.showGxStats));
    w.Comment("cut pixels off the edges when crop is true: left, right, top, bottom (0 to 200 each)");
    w.Set("crop", BoolText(c.cropCustom));
    w.Set("crop_pixels", std::format("{}, {}, {}, {}", c.crop[0], c.crop[1], c.crop[2], c.crop[3]));
    w.Comment("anisotropic filtering: 1 to 16");
    w.Set("anisotropy", std::to_string(c.anisotropy));
    w.Comment("texture filtering: default (as the game asks), nearest, linear");
    w.Set("texture_filtering", NameOf(kTextureFilter, c.textureFilter));
    w.Set("disable_fog", BoolText(c.disableFog));
    w.Comment("per-pixel lighting and anti-aliasing take effect after a restart");
    w.Set("per_pixel_lighting", BoolText(c.perPixelLighting));
    w.Comment("anti-aliasing samples: 1, 2, 4 or 8; ssaa = true supersamples instead");
    w.Set("msaa", std::to_string(c.msaa));
    w.Set("ssaa", BoolText(c.ssaa));
    w.Comment("post-processing shader by name; leave empty for none");
    w.Set("post_processing_shader", c.postProcessingShader);
    w.Comment("color correction: the TV color space the game was made for (ntsc-m, ntsc-j, pal),");
    w.Comment("its gamma (1.0 to 4.0), and the display's gamma (sRGB, or a custom value 1.0 to 4.0)");
    w.Set("correct_color_space", BoolText(c.correctColorSpace));
    w.Set("game_color_space", NameOf(kColorSpace, c.gameColorSpace));
    w.Set("correct_gamma", BoolText(c.correctGamma));
    w.Set("game_gamma", std::format("{}", c.gameGamma));
    w.Set("sdr_display_gamma_srgb", BoolText(c.sdrDisplayGammaSRGB));
    w.Set("sdr_display_custom_gamma", std::format("{}", c.sdrDisplayCustomGamma));
    w.Comment("free camera; its controls: six-axis, first-person, orbital");
    w.Set("free_look", BoolText(c.freeLook));
    w.Set("free_look_control", NameOf(kFreeLookControl, c.freeLookControl));
    w.Set("graphics_mods", BoolText(c.graphicsMods));
    w.Comment("3D: off, side-by-side, top-and-bottom, anaglyph, passive; depth 0 to 100, convergence 0 to 1000");
    w.Set("stereo_mode", NameOf(kStereoMode, c.stereoMode));
    w.Set("stereo_depth", std::to_string(c.stereoDepth));
    w.Set("stereo_convergence", std::to_string(c.stereoConvergence));
    w.Set("stereo_swap_eyes", BoolText(c.stereoSwapEyes));
    w.Set("widescreen_hack", BoolText(c.widescreenHack));
    w.Comment("auto, on or off");
    w.Set("arbitrary_mipmap_detection", NameOf(kAutoOnOff, c.arbitraryMipmaps));
    w.Set("scaled_efb_copies", NameOf(kAutoOnOff, c.scaledEfbCopies));
    w.Comment("run graphics on a thread of their own");
    w.Set("gpu_thread", BoolText(c.gpuThread));
    w.Comment("how shaders are compiled: specialized, skip, hybrid, ubershaders");
    w.Set("shader_mode", NameOf(kShaderModes, c.shaderMode));
    w.Comment("where EFB copies go: auto (as Dolphin does for the game), ram, gpu");
    w.Set("efb_copies", NameOf(kEfbCopyModes, c.efbCopies));
    w.Comment("graphics API, or auto to pick one");
    w.Set("backend", c.gfxBackend.empty() ? "auto" : c.gfxBackend);
    w.Comment("texture packs, and the folder they are in (empty: the usual folder)");
    w.Set("texture_pack", BoolText(c.texturePack));
    w.Set("texture_pack_dir", c.texturePackDir);

    w.Section("[System]");
    w.Comment("console language: japanese, english, german, french, spanish, italian, dutch");
    w.Set("language", NameOf(kLanguage, c.language));
    w.Set("pause_on_focus_loss", BoolText(c.pauseOnFocusLoss));
    w.Set("fully_native", BoolText(c.fullyNative));
    w.Comment("speed in percent, 10 to 1000 (normal and fast-forward)");
    w.Set("emulation_speed", std::to_string(c.emulationSpeed));
    w.Set("fast_forward_speed", std::to_string(c.fastForwardSpeed));
    w.Comment("GameCube slots A and B: nothing, memory-card, microphone");
    w.Set("gc_slot_a", NameOf(kSlotDevice, c.gcSlotA));
    w.Set("gc_slot_b", NameOf(kSlotDevice, c.gcSlotB));
    w.Comment("emulated USB devices; microphone volumes -50 to 50");
    w.Set("emulate_skylander_portal", BoolText(c.usbSkylanderPortal));
    w.Set("emulate_infinity_base", BoolText(c.usbInfinityBase));
    w.Set("emulate_wii_speak", BoolText(c.usbWiiSpeak));
    w.Set("wii_speak_muted", BoolText(c.wiiSpeakMuted));
    w.Set("wii_speak_volume", std::to_string(c.wiiSpeakVolume));
    for (int i = 0; i < 4; i++)
    {
        w.Set(std::format("emulate_logitech_mic{}", i + 1), BoolText(c.usbLogitechMic[i]));
        w.Set(std::format("logitech_mic{}_muted", i + 1), BoolText(c.logitechMicMuted[i]));
        w.Set(std::format("logitech_mic{}_volume", i + 1), std::to_string(c.logitechMicVolume[i]));
    }
    w.Comment("real USB devices passed to the game (vendor:product, separated by commas)");
    w.Set("usb_passthrough_devices", c.usbPassthroughDevices);
    w.Set("usb_passthrough_disguise_playstation", BoolText(c.usbDisguisePlayStation));
    w.Comment("sound volume: 0 to 100");
    w.Set("volume", std::to_string(c.volume));
    w.Set("dump_textures", BoolText(c.dumpTextures));
    w.Set("check_updates", BoolText(c.checkUpdates));
    w.Set("game_covers", BoolText(c.gameCovers));
    w.Set("console_list", BoolText(c.consoleList));
    w.Comment("kept by the program itself to know which setting changes it has applied; leave it alone");
    w.Set("settings_version", std::to_string(c.settingsVersion));

    w.Section("[Input]");
    w.Set("rumble", BoolText(c.rumble));
    w.Set("rumble_strength", std::to_string(c.rumbleStrength));
    w.Set("remote_speaker", BoolText(c.remoteSpeaker));
    w.Set("wiimote_scan", BoolText(c.wiimoteScan));
    w.Comment("motion from DSU servers: host:port entries");
    w.Set("dsu_enabled", BoolText(c.dsuEnabled));
    w.Set("dsu_servers", c.dsuServers);
    w.Comment("GameCube ports 1-4: auto, gamecube, none, gc_adapter, gba, gba_emu");
    for (int i = 0; i < 4; i++) w.Set(std::format("controller{}", i + 1), NameOf(kControllerTypes, c.controllerType[i]));
    w.Comment("Wii Remotes 1-4: auto, wiiremote (emulated), realwiiremote, none");
    for (int i = 0; i < 4; i++) w.Set(std::format("wiimote{}", i + 1), NameOf(kControllerTypes, c.wiimoteType[i]));
    w.Comment("controller profiles per port, by name (empty: the default mapping)");
    for (int i = 0; i < 4; i++) w.Set(std::format("gcpad_profile{}", i + 1), c.padProfile[i]);
    for (int i = 0; i < 4; i++) w.Set(std::format("wiimote_profile{}", i + 1), c.wiimoteProfile[i]);
    for (int i = 0; i < 4; i++) w.Set(std::format("xbox_profile{}", i + 1), c.xboxProfile[i]);
    w.Comment("a Kinect game's body: controller (made from the controls, no camera) or webcam; set per game.");
    w.Comment("camera_device: the webcam by name (empty: the first); camera_mirror: it hands over a mirrored picture");
    w.Set("body_input", c.bodyInput);
    w.Set("camera_device", c.cameraDevice);
    w.Set("camera_mirror", BoolText(c.cameraMirror));
    w.Comment("controller button for each action. Buttons: A B X Y LB RB LT RT LS RS START BACK,");
    w.Comment("and the d-pad as UP DOWN LEFT RIGHT");
    for (int i = 0; i < 12; i++) w.Set(kBindActions[i], c.bind[i]);

    w.Section("[Keyboard]");
    w.Comment("keys for each action; list several separated by commas, NONE for no key.");
    w.Comment("Keys: A-Z, 0-9, F1-F12, NUMPAD0-NUMPAD9, SPACE, ENTER, BACKSPACE, TAB, LSHIFT, RSHIFT,");
    w.Comment("LCTRL, RCTRL, LALT, RALT, UP, DOWN, LEFT, RIGHT, INSERT, DELETE, HOME_KEY, END, PAGEUP,");
    w.Comment("PAGEDOWN; mouse buttons MOUSE1-MOUSE5");
    for (int i = 0; i < 21; i++) w.Set(kKeyActions[i], c.keys[i]);

    w.Section("[Mods]");
    w.Comment("one line per mod folder, in load order: on = <folder> or off = <folder>");
    for (const ModSetting& m : c.mods) w.Set(m.enabled ? "on" : "off", m.folder);

    w.Section("[Options]");
    w.Comment("game options: <game ID>.<option> = on or off");
    for (const auto& [key, on] : c.gameOptions) w.Set(key, on ? "on" : "off");

    w.Section("[Paths]");
    w.Comment("game data folder, disc image, mods folder. Empty: look next to the program.");
    w.Comment("Relative paths start from the folder this file is in.");
    w.Set("data", WritePath(c.dataDir, base));
    w.Set("iso", WritePath(c.isoPath, base));
    w.Set("mods", WritePath(c.modsDir, base));

    w.Section("[GBA]");
    w.Comment("Game Boy Advance BIOS file and a game file per port (paths as in [Paths])");
    w.Set("bios", WritePath(c.gbaBios, base));
    for (int i = 0; i < 4; i++) w.Set(std::format("rom{}", i + 1), WritePath(c.gbaRom[i], base));

    // The console families' own rows (family/family_settings.h): a section for each family whose
    // console this build has, or that the settings already hold rows of; every row with the
    // value in use (so a game's file can tell its own from the global ones line by line), then
    // any key no row has, as it was read
    size_t tableCount = 0;
    const FamilySettingsTable* tables = FamilySettings_Tables(tableCount);
    for (size_t t = 0; t < tableCount; t++)
    {
        const FamilySettingsTable& table = tables[t];
        const std::string prefix = std::string(table.id) + ".";
        const LibraryConsole* library = LibraryConsole_Find(table.console);
        const bool consoleBuilt = (std::strcmp(table.console, "x360") == 0 && AppInfo::kHasXbox360) ||
                                  (std::strcmp(table.console, "xbox") == 0 && AppInfo::kHasXbox) ||
                                  (std::strcmp(table.console, "gb") == 0 && AppInfo::kHasGameBoy) ||
                                  (std::strcmp(table.console, "gba") == 0 && AppInfo::kHasGba) ||
                                  (std::strcmp(table.console, "nes") == 0 && AppInfo::kHasNes) ||
                                  (std::strcmp(table.console, "snes") == 0 && AppInfo::kHasSnes) ||
                                  (std::strcmp(table.console, "md") == 0 && AppInfo::kHasGenesis) ||
                                  (std::strcmp(table.console, "vb") == 0 && AppInfo::kHasVirtualBoy) ||
                                  (std::strcmp(table.console, "ps1") == 0 && AppInfo::kHasPlayStation) ||
                                  (std::strcmp(table.console, "nds") == 0 && AppInfo::kHasNds) ||
                                  (library && !library->rom.unfinished);   // (a console the hub hides has no section either)
        auto held = c.familySettings.lower_bound(prefix);
        const bool holds = held != c.familySettings.end() && held->first.compare(0, prefix.size(), prefix) == 0;
        if (!consoleBuilt && !holds && !allFamilies) continue;
        w.Section(std::format("[{}]", table.id).c_str());
        w.Comment(std::format("{} games: their own settings (the hub's settings pages for {} games)", table.name, table.name));
        for (uint32_t i = 0; i < table.count; i++)
        {
            const RaSetting& row = table.rows[i];
            std::string what = row.label;
            if (row.type == RA_SETTING_BOOL) what += ": true or false";
            else if (row.type == RA_SETTING_CHOICE)
            {
                what += ":";
                for (const auto& [value, label] : FamilySettings_Choices(row))
                    what += " " + value + (value == label ? "" : " (" + label + ")") + ",";
                what.pop_back();
            }
            else if (row.type == RA_SETTING_INT || row.type == RA_SETTING_FLOAT)
                what += std::format(": {} to {}", row.min, row.max);
            w.Comment(what);
            std::string value = Config_Family(c, prefix + row.key);
            if (row.type == RA_SETTING_BOOL) value = value == "1" ? "true" : "false";
            w.Set(row.key, value);
        }
        for (auto it = held; it != c.familySettings.end() && it->first.compare(0, prefix.size(), prefix) == 0; ++it)
            if (!FamilySettings_Row(it->first)) w.Set(it->first.substr(prefix.size()), it->second);
    }
    return w.out;
}
}  // namespace

std::string Config_Text(const Config& c) { return TextOf(c, s_settingsFile, false); }

std::string Config_Family(const Config& c, const std::string& key) { return FamilySettings_Value(c.familySettings, key); }

bool Config_SetFamily(const std::string& key, const std::string& value)
{
    const RaSetting* row = FamilySettings_Row(key);
    std::string v = value;
    if (!row || !FamilySettings_Normalise(*row, v)) return false;
    g_config.familySettings[key] = v;
    return true;
}

bool Config_FamilyIsGameOverride(const std::string& key)
{
    return s_layered && (Config_Family(g_config, key) != Config_Family(s_below, key) || s_ownLines.count(LineOfFamily(key)));
}

void Config_FamilyResetToGlobal(const std::string& key)
{
    if (!s_layered) return;
    g_config.familySettings[key] = Config_Family(s_below, key);
    s_ownLines.erase(LineOfFamily(key));
    Config_Save();
}

void Config_ParseText(const std::string& text, Config& c)
{
    ParseInto(text, c, s_settingsFile);
}

const std::string& Config_Path() { return s_settingsFile; }

// What the temporary files of this program have in their name: the process number, and a number made up once
// at the start. The process number alone isn't enough: in a sandbox (Flatpak) every start counts its processes
// from the beginning, so two programs often have the same one.
static const std::string& OwnName()
{
    static const std::string name = [] {
#ifdef _WIN32
        const int process = _getpid();
#else
        const int process = (int)getpid();
#endif
        std::random_device random;
        return std::format("{}-{:08x}", process, (uint32_t)random());
    }();
    return name;
}

// A program that ends in the middle of a save leaves its temporary file behind, and no later one has the same
// name. So before the first save of a file the old ones beside it go: those with a name OwnName() makes, and
// (another program may be saving at this moment) only when nobody has written to them for an hour.
static void RemoveLeftovers(const std::string& path)
{
    static std::set<std::string> s_looked;
    if (!s_looked.insert(path).second) return;
    const fs::path file(path);
    const std::string start = file.filename().string() + ".";
    const auto now = fs::file_time_type::clock::now();
    std::error_code ec;
    std::vector<fs::path> old;
    for (fs::directory_iterator it(file.parent_path().empty() ? fs::path(".") : file.parent_path(), ec), end; !ec && it != end; it.increment(ec))
    {
        const std::string name = it->path().filename().string();
        if (!name.starts_with(start) || !name.ends_with(".tmp") || name.size() <= start.size() + 4) continue;
        const std::string middle = name.substr(start.size(), name.size() - start.size() - 4);   // "1234-0f3a99c1", older "1234"
        const size_t dash = middle.find('-');
        const std::string process = middle.substr(0, dash), number = dash == std::string::npos ? "" : middle.substr(dash + 1);
        if (process.empty() || process.find_first_not_of("0123456789") != std::string::npos) continue;
        if (dash != std::string::npos && (number.size() != 8 || number.find_first_not_of("0123456789abcdef") != std::string::npos)) continue;
        std::error_code bad;
        if (!it->is_regular_file(bad) || it->is_symlink(bad)) continue;
        const auto written = it->last_write_time(bad);
        if (!bad && now - written > std::chrono::hours(1)) old.push_back(it->path());
    }
    for (const fs::path& p : old) fs::remove(p, ec);
}

static bool WriteSettings(const std::string& path, const std::string& text)
{
    RemoveLeftovers(path);
    // The text goes to a temporary file first and is then renamed over config.ini, so if the program dies
    // or the power fails during a save, config.ini is either the complete old file or the complete new one.
    // The temporary file's name is this program's own: two programs that save at once (two hubs, or the hub
    // and its game) would otherwise write into the same one, and one of them could rename it into place while
    // the other has just emptied it.
    const std::string tmp = path + "." + OwnName() + ".tmp";
    std::ofstream f(fs::path(tmp), std::ios::binary | std::ios::trunc);
    if (!f)
    {
        LOG_WARN("settings not saved: the temporary file {} could not be made", tmp);
        return false;
    }
    f.write(text.data(), (std::streamsize)text.size());
    f.close();
    bool ok = !f.fail();
    if (ok)
    {
        // Windows refuses while another program has config.ini open, to read it or to save it as well: that is
        // over in a moment. Where it never works (the file is marked read-only), waiting is no use, and a slider
        // saves at every step: so after one wait in vain there is none until a save has worked again.
        static std::set<std::string> s_inVain;   // the files a wait was in vain for
        ok = Platform_ReplaceFile(tmp, path);
        for (int i = 0; !ok && i < 30 && !s_inVain.count(path); i++)
        {
            std::this_thread::sleep_for(std::chrono::milliseconds(10));
            ok = Platform_ReplaceFile(tmp, path);
        }
        if (ok) s_inVain.erase(path);
        else s_inVain.insert(path);
    }
    if (!ok)
    {
        LOG_WARN("saving the settings to {} failed", path);
        std::error_code ec;
        fs::remove(fs::path(tmp), ec);
    }
    return ok;
}

// In a console's settings, c: what belongs to the program or to one game, whatever the console's file says
static void KeepGlobals(Config& c, const Config& global)
{
    c.settingsVersion = global.settingsVersion;
    c.checkUpdates = global.checkUpdates;
    c.gameCovers = global.gameCovers;
    c.consoleList = global.consoleList;
    c.mods = global.mods;
    c.gameOptions = global.gameOptions;
    c.dataDir = global.dataDir;
    c.isoPath = global.isoPath;
}

// Reading a game's file adds its [Mods] lines to the global list below it: keep the game's own entries
static void KeepOwnMods(Config& c, const std::vector<ModSetting>& global)
{
    std::vector<ModSetting> own;
    for (const ModSetting& m : c.mods)
        if (std::none_of(global.begin(), global.end(), [&](const ModSetting& g) { return g.folder == m.folder; })) own.push_back(m);
    if (!global.empty() && !own.empty()) c.mods = std::move(own);
}

// settings version 5 (BringUpToDate): an [xbox] renderer row holding software, the old default, moves
// to the new default, the graphics card; true when it moved
static bool MoveXboxRendererToDefault(Config& c)
{
    const auto it = c.familySettings.find("xbox.renderer");
    if (it == c.familySettings.end() || it->second != "software") return false;
    it->second = "gpu";
    return true;
}

// settings version 6: a [wiiu] cores row holding turns ("One after the other"), the old default, moves to auto; true when it moved
static bool MoveWiiUCoresToDefault(Config& c)
{
    const auto it = c.familySettings.find("wiiu.cores");
    if (it == c.familySettings.end() || it->second != "turns") return false;
    it->second = "auto";
    return true;
}

// What a file from before settings version 6 needs (versions 4, 5 and 6 below). (c.settingsVersion: the file's own line, 0 without one.)
// True when it was one. Version 4: hybrid is the default on every platform (it was specialized on PCs). A saved
// settings file always lists shader_mode, so a file cannot tell "never chosen" from "chose specialized" -- the
// same as the old phone-only version 3 move. A file from before version 4 that holds specialized is taken as
// the old default and moves to hybrid once; skip and the exclusive ubershaders were always a choice and stay;
// hybrid stays. After the move the file is version 4, so specialized chosen again later is kept. (Older
// versions' hybrid -> specialized move is gone: a file from before version 2 that holds hybrid ends on hybrid
// either way.) A game's own settings file (gameOnly) is not moved: whatever it lists is its own choice.
static bool BringUpToDate(Config& c, bool gameOnly)
{
    if (c.settingsVersion >= 6) return false;
    if (c.settingsVersion < 4 && !gameOnly && c.shaderMode == 0)
    {
        c.shaderMode = 2;
        LOG_INFO("settings: shader mode moved from specialized to the new default, hybrid");
    }
    // Version 5: original Xbox games draw on the graphics card by default (it was the software renderer). The
    // hub writes every [xbox] row into the file, so a file cannot tell "never chosen" from "chose software", the
    // same as version 4's move: software in a file from before version 5 is taken as the old default and moves
    // to the graphics card once (the software renderer still takes over by itself where the graphics card can't
    // be used). Software chosen again later is kept. A game's own settings file is not moved.
    if (c.settingsVersion < 5 && !gameOnly && MoveXboxRendererToDefault(c))
        LOG_INFO("settings: original Xbox renderer moved from software to the new default, the graphics card");
    // Version 6: the Wii U's cores run at the same time by default where the PC has the cores for it (it was one after the
    // other). The same again: turns in a file from before version 6 is taken as the old default and moves once.
    if (!gameOnly && MoveWiiUCoresToDefault(c))
        LOG_INFO("settings: the Wii U's processor cores moved from one after the other to the new default, automatic");
    c.settingsVersion = 6;
    return true;
}

// Before the first save over a settings file that gave nothing when it was loaded: it may give something now.
// Then `now` is what it holds, over `start`, with what was changed in `inUse` since on top. False: it still
// can't be opened. `text` stays empty when the file is empty for good, or gone: nothing to lose.
// asIs: a console's file, which is read as it stands (Config_UseConsole).
static bool ReadUnread(const std::string& path, const Config& start, const Config& inUse, Config& now, std::string& text, bool asIs = false)
{
    bool missing = false;
    now = inUse;
    if (!ReadSettings(path, text, missing))
    {
        const bool readable = missing || ReadFile(path, text);
        text.clear();
        if (!readable) LOG_WARN("settings not saved: {} is there but can't be opened, and what it holds isn't known", path);
        return readable;
    }
    const std::vector<Pair> before = Lines(Config_Text(start));
    now = start;
    if (!asIs) now.settingsVersion = 0;
    ParseInto(text, now, path);
    if (!asIs)
    {
        const bool gameOnly = StartsWithMarker(text);
        if (gameOnly && now.settingsVersion == 0) now.settingsVersion = start.settingsVersion;
        BringUpToDate(now, gameOnly);
    }
    KeepOwnMods(now, start.mods);
    for (const Pair& line : Lines(Config_Text(inUse)))
        if (line.first != "[Mods]" && std::find(before.begin(), before.end(), line) == before.end())
            ParseInto(line.first + "\n" + line.second + "\n", now, path);
    // The mods that were switched since. The Mods page lists every mod it finds, off when the settings say nothing
    // about it: so one that is off and wasn't on before tells nothing, and the file's word counts
    for (const ModSetting& m : inUse.mods)
    {
        auto same = [&](const ModSetting& o) { return o.folder == m.folder; };
        const auto was = std::find_if(start.mods.begin(), start.mods.end(), same);
        if (m.enabled == (was != start.mods.end() && was->enabled)) continue;
        if (const auto in = std::find_if(now.mods.begin(), now.mods.end(), same); in != now.mods.end()) in->enabled = m.enabled;
        else now.mods.push_back(m);
    }
    return true;
}

// The same for the file in use, which becomes the settings in use
static void ProgramsOwn();
static bool TakeUnread()
{
    std::string text;
    Config now;
    if (!ReadUnread(s_settingsFile, s_layered ? s_below : Config{}, g_config, now, text, s_layered && s_editConsole)) return false;
    if (!text.empty())
    {
        if (s_layered && s_editConsole) KeepGlobals(now, s_global);
        g_config = now;
        if (s_layered) ProgramsOwn();
        // (lines of its own that say the same as what lies below stay the file's own)
        if (s_layered && (s_editConsole || StartsWithMarker(text)))
            for (const LineKey& key : LinesOf(text, now, s_settingsFile)) s_ownLines.insert(key);
    }
    s_unread.erase(s_settingsFile);
    return true;
}

bool Config_Save()
{
    if (s_settingsFile.empty() || g_hiddenRun) return false;
    if (s_unread.count(s_settingsFile) && !TakeUnread()) return false;
    return WriteSettings(s_settingsFile, s_layered ? LayeredText(g_config, s_below, s_ownLines, s_editConsole, s_settingsFile) : Config_Text(g_config));
}

void Config_ChangeGlobal(const std::function<void(Config&)>& change)
{
    change(g_config);
    if (s_layered)
    {
        change(s_global);
        change(s_below);
        if (!g_hiddenRun)
        {
            // (paths are written relative to the folder of the file in use: the global one's here)
            const std::string gameFile = s_settingsFile;
            s_settingsFile = s_globalPath;
            // (a global file that gave nothing when it was loaded: this one change goes into what it holds
            // now. The settings in use stay as they are until it is loaded again)
            Config all = s_global;
            std::string text;
            if (!s_unread.count(s_globalPath) || ReadUnread(s_globalPath, Config{}, s_global, all, text))
            {
                change(all);
                WriteSettings(s_globalPath, Config_Text(all));
            }
            s_settingsFile = gameFile;
        }
    }
    Config_Save();   // (the game's file: a line of its own about this goes)
}

void Config_Load(const std::string& path)
{
    s_settingsFile = path;
    std::string text;
    bool missing = false;
    s_unread.erase(path);
    if (!ReadSettings(path, text, missing))
    {
        // first start (or the file is gone): write what is in memory. Not over a file that is there: that it
        // gives nothing doesn't mean that the player has set nothing
        if (missing) Config_Save();
        else
        {
            LOG_WARN("the settings in {} can't be read (the file is empty or can't be opened): it is left as it is", path);
            s_unread.insert(path);
        }
        return;
    }
    const bool gameOnly = StartsWithMarker(text);

    // the version line tells which migrations the file has had; none means "before any"
    const int previousVersion = g_config.settingsVersion;
    g_config.settingsVersion = 0;
    ParseInto(text, g_config, s_settingsFile);
    if (gameOnly && g_config.settingsVersion == 0) g_config.settingsVersion = previousVersion;

    if (BringUpToDate(g_config, gameOnly) && !gameOnly) Config_Save();

    if (g_hiddenRun)
    {
        // a hidden run uses no real devices and opens no visible window state (never saved)
        for (int i = 0; i < 4; i++) g_config.controllerType[i] = g_config.wiimoteType[i] = 0;
        g_config.wiimoteScan = g_config.dsuEnabled = g_config.fullscreen = g_config.keepOnTop = false;
    }
}

bool Config_ReadInUse(Config& out)
{
    if (s_settingsFile.empty()) return false;
    Config c;
    // (the hub has just saved one of them, so it can be shut or empty for a moment, as when it is loaded)
    auto read = [&](const std::string& path) {
        std::string text;
        bool missing = false;
        if (ReadSettings(path, text, missing)) ParseInto(text, c, path);
        else if (!missing && !ReadFile(path, text))
        {
            LOG_WARN("the settings in {} can't be opened just now: the ones in use stay", path);
            return false;
        }
        return true;
    };
    if (s_layered && !read(s_globalPath)) return false;
    if (s_layered && !s_consolePath.empty() && !read(s_consolePath)) return false;
    if (!read(s_settingsFile)) return false;
    out = c;
    return true;
}

void Config_Switch(const std::string& path)
{
    if (path == s_settingsFile && !s_layered) return;
    s_layered = s_editConsole = false;
    std::error_code ec;
    if (!fs::exists(fs::path(path), ec))
    {
        // a new file starts as a copy of the settings in use
        s_settingsFile = path;
        Config_Save();
        return;
    }
    g_config = Config{};
    Config_Load(path);
}

bool Config_SetDataIn(const std::string& path, const std::string& dataDir)
{
    // keep everything about the settings in use, to put it back afterwards
    const Config keep = g_config;
    const std::string keepPath = s_settingsFile;
    const bool keepLayered = s_layered;
    const bool unread = s_unread.count(path);

    s_layered = false;
    g_config = Config{};
    Config_Load(path);
    g_config.dataDir = dataDir;
    const bool ok = Config_Save();
    if (keepLayered && path == s_globalPath) s_global.dataDir = s_below.dataDir = dataDir;

    g_config = keep;
    s_settingsFile = keepPath;
    s_layered = keepLayered;
    // (the settings that are back in use still aren't what the file holds, also when it could be read here)
    if (unread) s_unread.insert(path);
    return ok;
}

// The program's own settings (its list, looking for updates) are the global ones whatever a game's or a
// console's file says: v0.1.54 wrote them into the chosen game's file
static void ProgramsOwn()
{
    g_config.settingsVersion = s_global.settingsVersion;
    g_config.checkUpdates = s_global.checkUpdates;
    g_config.gameCovers = s_global.gameCovers;
    g_config.consoleList = s_global.consoleList;
}

// A console's file over the global settings, which c holds
static void ReadConsoles(const std::string& text, const std::string& file, const Config& global, Config& c)
{
    ParseInto(text, c, file);
    KeepGlobals(c, global);
}

void Config_UseLayered(const std::string& hubFile, const std::string& gameFile, const std::string& consoleFile)
{
    if (s_layered && !s_editConsole && s_globalPath == hubFile && s_settingsFile == gameFile && s_consolePath == consoleFile) return;

    // the global settings first
    s_ownLines.clear();
    s_consoleLines.clear();
    s_layered = s_editConsole = false;
    g_config = Config{};
    Config_Load(hubFile);
    s_global = g_config;
    s_globalPath = hubFile;

    // then the console's, when there is a file with some
    s_consolePath = consoleFile;
    bool noConsole = false, consoleRead = false;
    if (std::string own; !consoleFile.empty() && ReadSettings(consoleFile, own, noConsole))
    {
        consoleRead = true;
        ReadConsoles(own, consoleFile, s_global, g_config);
        s_consoleLines = LinesOf(own, g_config, consoleFile);
    }
    s_below = g_config;
    const bool belowKnown = !s_unread.count(hubFile) && (consoleFile.empty() || noConsole || consoleRead);

    // then the game's own on top
    std::string text;
    bool missing = false;
    const bool exists = ReadSettings(gameFile, text, missing);
    if (exists || missing) s_unread.erase(gameFile);
    else s_unread.insert(gameFile);   // (nothing to read in it: left as it is, and looked at again before a save)
    const bool marked = exists && StartsWithMarker(text);
    if (exists)
    {
        Config_Load(gameFile);
        KeepOwnMods(g_config, s_global.mods);
    }
    ProgramsOwn();
    s_settingsFile = gameFile;
    // (an older full copy keeps all its lines when the settings below it couldn't be read: one that says the same
    // as the defaults may well differ from them)
    if (marked || (exists && !belowKnown)) s_ownLines = LinesOf(text, g_config, gameFile);
    s_layered = true;

    if (exists && !marked)
    {
        // an older full copy of the settings: from now on it keeps only the game's differences
        LOG_INFO("{}: now holds only this game's differences from the global settings", gameFile);
        Config_Save();
    }
}

void Config_UseConsole(const std::string& hubFile, const std::string& consoleFile)
{
    if (s_layered && s_editConsole && s_globalPath == hubFile && s_settingsFile == consoleFile) return;
    s_layered = false;   // (read the global file again)
    Config_UseLayered(hubFile, "", "");
    // (read here, not as a game's file: without its first line that one is taken for a full copy of
    // the settings from an older version and brought up to date; a console's file never was one, so an
    // empty or hand-written one is read as it stands and nothing is written)
    bool missing = false;
    s_unread.erase(consoleFile);
    if (std::string own; ReadSettings(consoleFile, own, missing))
    {
        ReadConsoles(own, consoleFile, s_global, g_config);
        s_ownLines = LinesOf(own, g_config, consoleFile);
    }
    else if (!missing) s_unread.insert(consoleFile);   // (as with a game's file)
    s_settingsFile = consoleFile;
    s_editConsole = true;
}

bool Config_EditsConsole() { return s_layered && s_editConsole; }

const Config& Config_Below() { return s_layered ? s_below : g_config; }

bool Config_Layered() { return s_layered; }

const Config& Config_Global() { return s_layered ? s_global : g_config; }

bool Config_IsGameOverride(const void* member, size_t size)
{
    size_t offset;
    if (!s_layered || !InsideConfig(member, size, offset)) return false;
    if (std::memcmp(member, (const char*)&s_below + offset, size) != 0) return true;
    const LineKey key = LineOfMember(offset, size, false);
    return OneValueLine(key) && s_ownLines.count(key);
}

void Config_ResetToGlobal(void* member, size_t size)
{
    size_t offset;
    if (!s_layered || !InsideConfig(member, size, offset)) return;
    std::memcpy(member, (const char*)&s_below + offset, size);
    s_ownLines.erase(LineOfMember(offset, size, false));
    Config_Save();
}

bool Config_IsGameOverride(const std::string* member)
{
    size_t offset;
    if (!s_layered || !InsideConfig(member, sizeof(std::string), offset)) return false;
    return *member != *(const std::string*)((const char*)&s_below + offset) ||
           s_ownLines.count(LineOfMember(offset, sizeof(std::string), true));
}

void Config_ResetToGlobal(std::string* member)
{
    size_t offset;
    if (!s_layered || !InsideConfig(member, sizeof(std::string), offset)) return;
    *member = *(const std::string*)((const char*)&s_below + offset);
    s_ownLines.erase(LineOfMember(offset, sizeof(std::string), true));
    Config_Save();
}

bool Config_BelowIsConsoles(const void* member, size_t size)
{
    size_t offset;
    if (!s_layered || s_editConsole || !InsideConfig(member, size, offset)) return false;
    if (std::memcmp((const char*)&s_below + offset, (const char*)&s_global + offset, size) != 0) return true;
    const LineKey key = LineOfMember(offset, size, false);
    return OneValueLine(key) && s_consoleLines.count(key);
}

bool Config_BelowIsConsoles(const std::string* member)
{
    size_t offset;
    if (!s_layered || s_editConsole || !InsideConfig(member, sizeof(std::string), offset)) return false;
    return *(const std::string*)((const char*)&s_below + offset) != *(const std::string*)((const char*)&s_global + offset) ||
           s_consoleLines.count(LineOfMember(offset, sizeof(std::string), true));
}

bool Config_FamilyBelowIsConsoles(const std::string& key)
{
    return s_layered && !s_editConsole &&
           (Config_Family(s_below, key) != Config_Family(s_global, key) || s_consoleLines.count(LineOfFamily(key)));
}

// ---- settings by their line (settings_table.h)

namespace
{
LineKey Named(const std::string& section, const std::string& key) { return { Lower(section), Lower(key) }; }

// Whether c has that line, and its value
bool FindLine(const Config& c, const LineKey& wanted, std::string& value)
{
    for (const Pair& p : Lines(TextOf(c, s_settingsFile, true)))
    {
        if (KeyOf(p) != wanted) continue;
        value = Trim(p.second.substr(p.second.find('=') + 1));
        return true;
    }
    return false;
}

// Sets one line in c. False, and c unchanged, when there is no such line or it can't hold the value
bool SetLineIn(Config& c, const std::string& section, const std::string& key, const std::string& value)
{
    const std::string line = section + "\n" + key + " = " + value + "\n";
    // (read, clamped or refused as from a file: taken only when it comes out as it went in)
    Config tried = c;
    ParseInto(line, tried, s_settingsFile);
    std::string back;
    if (!FindLine(tried, Named(section, key), back) || back != value) return false;
    // (read into c again, not tried moved over it: only this value is written, and nothing else is touched
    // that another thread may be reading)
    ParseInto(line, c, s_settingsFile);
    return true;
}

// A console's settings, worked out without touching the ones in use: what lies below them (the global
// settings), they themselves, and the lines its file holds as its own
struct ConsoleSettings
{
    Config below, config;
    std::set<LineKey> own;
    bool unread = false;   // its file is there but gives nothing: not to be written over
};
// (toWrite: wait a moment for a file another program is saving just now; drawing a page doesn't)
ConsoleSettings SettingsOfConsole(const std::string& hubFile, const std::string& consoleFile, bool toWrite = false)
{
    ConsoleSettings s;
    std::string text;
    // (what is in memory counts before the file: it can hold a change that isn't saved yet)
    if (s_layered && s_globalPath == hubFile) s.below = s_global;
    else if (!s_layered && s_settingsFile == hubFile) s.below = g_config;
    else if (ReadFile(hubFile, text))
    {
        s.below.settingsVersion = 0;
        ParseInto(text, s.below, hubFile);
        if (s.below.settingsVersion < 4 && s.below.shaderMode == 0) s.below.shaderMode = 2;   // (as Config_Load does)
        if (s.below.settingsVersion < 5) MoveXboxRendererToDefault(s.below);                  // (the same)
        if (s.below.settingsVersion < 6) MoveWiiUCoresToDefault(s.below);                     // (the same)
        s.below.settingsVersion = std::max(s.below.settingsVersion, 6);
    }
    if (s_layered && s_editConsole && s_settingsFile == consoleFile)
    {
        s.config = g_config;
        s.own = s_ownLines;
        return s;
    }
    s.config = s.below;
    bool missing = false;
    if (toWrite ? !ReadSettings(consoleFile, text, missing) : !ReadFile(consoleFile, text))
    {
        s.unread = toWrite && !missing && !ReadFile(consoleFile, text);
        return s;
    }
    ReadConsoles(text, consoleFile, s.below, s.config);
    s.own = LinesOf(text, s.config, consoleFile);
    return s;
}
}   // namespace

std::string Config_Line(const Config& c, const std::string& section, const std::string& key)
{
    std::string value;
    FindLine(c, Named(section, key), value);
    return value;
}

bool Config_SetLine(const std::string& section, const std::string& key, const std::string& value)
{
    return SetLineIn(g_config, section, key, value);
}

bool Config_LineIsOwn(const std::string& section, const std::string& key)
{
    return s_layered && (Config_Line(g_config, section, key) != Config_Line(s_below, section, key) || s_ownLines.count(Named(section, key)));
}

bool Config_LineBelowIsConsoles(const std::string& section, const std::string& key)
{
    return s_layered && !s_editConsole && (Config_Line(s_below, section, key) != Config_Line(s_global, section, key) ||
                                           s_consoleLines.count(Named(section, key)));
}

bool Config_ResetLine(const std::string& section, const std::string& key)
{
    if (!s_layered || !SetLineIn(g_config, section, key, Config_Line(s_below, section, key))) return false;
    s_ownLines.erase(Named(section, key));
    return Config_Save();
}

// Every line of config with whose it is. below: what lies under it (nullptr: nothing), own: its own lines;
// global, consoles: the same for what lies under a game's file (nullptr: it isn't one)
static ConfigLines LinesWith(const Config& config, const Config* below, const std::set<LineKey>& own, const Config* global, const std::set<LineKey>& consoles)
{
    const auto values = [](const Config* c) {
        std::map<LineKey, std::string> out;
        if (c)
            for (const Pair& p : Lines(TextOf(*c, s_settingsFile, true))) out[KeyOf(p)] = Trim(p.second.substr(p.second.find('=') + 1));
        return out;
    };
    std::map<LineKey, std::string> under = values(below), all = values(global);
    ConfigLines out;
    for (const auto& [key, value] : values(&config))
    {
        ConfigLine line{ value };
        line.own = below && (value != under[key] || own.count(key));
        line.consoles = !line.own && global && (under[key] != all[key] || consoles.count(key));
        out[key] = line;
    }
    return out;
}

ConfigLines Config_Lines()
{
    return LinesWith(g_config, s_layered ? &s_below : nullptr, s_ownLines, s_layered && !s_editConsole ? &s_global : nullptr, s_consoleLines);
}

ConfigLines Config_ConsolesLines(const std::string& hubFile, const std::string& consoleFile)
{
    const ConsoleSettings s = SettingsOfConsole(hubFile, consoleFile);
    return LinesWith(s.config, &s.below, s.own, nullptr, {});
}

std::string Config_ConsolesLine(const std::string& hubFile, const std::string& consoleFile, const std::string& section,
                                const std::string& key, bool* own)
{
    const ConsoleSettings s = SettingsOfConsole(hubFile, consoleFile);
    const std::string value = Config_Line(s.config, section, key);
    if (own) *own = s.own.count(Named(section, key)) || value != Config_Line(s.below, section, key);
    return value;
}

bool Config_SetConsolesLine(const std::string& hubFile, const std::string& consoleFile, const std::string& section,
                            const std::string& key, const std::string* value)
{
    const LineKey line = Named(section, key);
    if (s_layered && s_editConsole && s_settingsFile == consoleFile && s_unread.count(consoleFile) && !TakeUnread()) return false;
    ConsoleSettings s = SettingsOfConsole(hubFile, consoleFile, true);
    if (s.unread)
    {
        LOG_WARN("settings not saved: {} is there but can't be opened, and what it holds isn't known", consoleFile);
        return false;
    }
    if (!value && !s.own.count(line) && Config_Line(s.config, section, key) == Config_Line(s.below, section, key)) return true;   // (it has none)
    const std::string next = value ? *value : Config_Line(s.below, section, key);
    if (!SetLineIn(s.config, section, key, next)) return false;
    if (value) s.own.insert(line);   // (chosen for this console, also when it equals the global one)
    else s.own.erase(line);
    if (consoleFile.empty() || g_hiddenRun) return false;
    std::error_code ec;
    fs::create_directories(fs::path(consoleFile).parent_path(), ec);   // (its first setting)
    if (!WriteSettings(consoleFile, LayeredText(s.config, s.below, s.own, true, consoleFile))) return false;
    // The settings in use, where they lie on that file or are it: this one value, nothing read again, so
    // that a change not saved yet (the volume keys) stays
    if (!s_layered) return true;
    if (s_editConsole && s_settingsFile == consoleFile)
    {
        SetLineIn(g_config, section, key, next);
        s_ownLines = std::move(s.own);
    }
    else if (!s_editConsole && s_consolePath == consoleFile)
    {
        const bool gamesOwn = Config_LineIsOwn(section, key);
        SetLineIn(s_below, section, key, next);
        s_consoleLines = std::move(s.own);
        if (!gamesOwn) SetLineIn(g_config, section, key, next);
    }
    return true;
}
