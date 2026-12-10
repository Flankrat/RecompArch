// SPDX-License-Identifier: GPL-2.0-only
#include "config.h"
#include "app_info.h"
#include "log.h"
#include "platform/platform.h"

#include <algorithm>
#include <cstdio>
#include <filesystem>
#include <format>
#include <fstream>
#include <sstream>
#include <cstring>
#include <vector>

Config g_config;
bool g_hiddenRun = false;
static std::string s_path;
// layered settings (Config_UseLayered): the global settings and their file
static bool s_layered = false;
static Config s_global;
static std::string s_globalPath;
// the first line of a game's file written as differences only (older ones are full copies)
static const char kLayeredMark[] = "; game settings: only what differs from the global settings";

// Paths in [Paths] that lie inside the folder of config.ini (the exe's folder, or the data
// folder of an AppImage) are written relative to it ("game/RENE8P"), so a copied or moved
// program folder keeps finding its own game data instead of the original folder's. Paths
// elsewhere (a disc image in Downloads) stay absolute.
static std::string ToStored(const std::string& p)
{
    if (p.empty() || s_path.empty()) return p;
    namespace fs = std::filesystem;
    std::error_code ec;
    fs::path dir = fs::weakly_canonical(fs::path(s_path).parent_path(), ec);
    fs::path abs = fs::weakly_canonical(fs::path(p), ec);
    if (ec) return p;
    fs::path rel = abs.lexically_relative(dir);
    if (rel.empty() || rel.is_absolute() || *rel.begin() == "..") return p;   // outside the folder
    return rel.generic_string();
}

// The other direction: a relative path from config.ini is relative to config.ini's folder
// (not to the current directory, which depends on how the program was started).
static std::string FromStored(const std::string& v)
{
    if (v.empty() || s_path.empty()) return v;
    namespace fs = std::filesystem;
    fs::path p(v);
    if (p.is_absolute()) return v;
    return (fs::path(s_path).parent_path() / p).lexically_normal().string();
}

const char* const kShaderModes[4] = { "specialized", "skip", "hybrid", "ubershaders" };
// order matches Config::efbCopies
const char* const kEfbCopyModes[3] = { "auto", "ram", "gpu" };

// order matches Config::bind
const char* const kControllerTypes[8] = { "auto", "gamecube", "wiiremote", "realwiiremote", "none", "gc_adapter", "gba",
                                          "gba_emu" };
const char* const kBindActions[12] = { "jump", "slash", "wii_b", "shake_nunchuk", "guard", "nunchuk_c",
                                       "plus", "minus", "button_1", "button_2", "thrust", "pull_back" };

// order matches Config::keys
const char* const kKeyActions[21] = { "jump", "slash", "wii_b", "shake_nunchuk", "guard", "nunchuk_c", "plus", "minus",
                                      "button_1", "button_2", "thrust", "pull_back", "home", "dpad_up", "dpad_down",
                                      "dpad_left", "dpad_right", "move_up", "move_down", "move_left", "move_right" };

static const char* const kLanguages[] = { "japanese", "english", "german", "french", "spanish", "italian", "dutch" };

static const char* Bool(bool b) { return b ? "true" : "false"; }

// config.ini names of Config::mouseCursor and Config::aspectRatio
static const char* const kMouseCursors[] = { "movement", "always", "never" };
static const char* const kAspectRatios[] = { "auto", "16:9", "4:3", "stretch", "custom" };
static const char* const kTextureFilters[] = { "default", "nearest", "linear" };   // Config::textureFilter
static const char* const kAutoOnOff[] = { "auto", "on", "off" };   // Config::arbitraryMipmaps, scaledEfbCopies
static const char* const kColorSpaces[] = { "ntsc-m", "ntsc-j", "pal" };   // Config::gameColorSpace
static const char* const kFreeLookControls[] = { "six-axis", "first-person", "orbital" };   // Config::freeLookControl
static const char* const kSlotDevices[] = { "nothing", "memory-card", "microphone" };   // Config::gcSlotA/B
static const char* const kStereoModes[] = { "off", "side-by-side", "top-and-bottom", "anaglyph", "passive" };   // Config::stereoMode
static int ParseName(const std::string& val, const char* const* names, int count, int fallback)
{
    std::string v = val;
    for (char& ch : v) ch = (char)tolower((unsigned char)ch);
    for (int i = 0; i < count; i++)
        if (v == names[i]) return i;
    return fallback;
}

// The whole file, with comments, for the given settings (written on first run and
// whenever the launcher or the in-game settings change something).
std::string Config_Text(const Config& c)
{
    std::string s;
    s += std::string("; ") + AppInfo::kName + " settings (also editable in the launcher and in game: View button / F1)\n\n";
    s += "[Video]\n";
    s += "; 30 = original speed and pacing, 60 = doubled frame rate\n";
    s += std::format("frame_rate = {}\n", c.frameRate);
    s += "; internal resolution multiplier (1 = 640x528, 3 = 1920x1584)\n";
    s += std::format("internal_scale = {}\n", c.internalScale);
    s += "; Xbox 360 games: internal resolution multiplier (1 = 1280x720, 2 = 2560x1440, 3 = 3840x2160)\n";
    s += std::format("xbox_scale = {}\n", c.xboxScale);
    s += std::format("window_width = {}\nwindow_height = {}\n", c.windowWidth, c.windowHeight);
    s += "; F11 or Alt+Enter toggles fullscreen at runtime\n";
    s += std::format("fullscreen = {}\nvsync = {}\nwidescreen = {}\n", Bool(c.fullscreen), Bool(c.vsync), Bool(c.widescreen));
    s += "; the hub plays the game inside its own window (false: the game opens a window of its own)\n";
    s += std::format("render_to_main_window = {}\n", Bool(c.renderToMain));
    s += "; keep the game's window (or the hub's, with the game in it) above other windows\n";
    s += std::format("keep_window_on_top = {}\n", Bool(c.keepOnTop));
    s += "; mouse cursor over the game: movement (shown while it moves), always, never\n";
    s += std::format("mouse_cursor = {}\n", kMouseCursors[std::clamp(c.mouseCursor, 0, 2)]);
    s += "; GameCube / Wii picture shape: auto (the game's widescreen setting), 16:9, 4:3, stretch,\n";
    s += "; custom (custom_aspect_ratio, width:height)\n";
    s += std::format("aspect_ratio = {}\n", kAspectRatios[std::clamp(c.aspectRatio, 0, 4)]);
    s += std::format("custom_aspect_ratio = {}:{}\n", c.customAspectW, c.customAspectH);
    s += "; the game's own window takes the picture's size at the internal resolution\n";
    s += std::format("auto_adjust_window_size = {}\n", Bool(c.autoAdjustWindow));
    s += "; the frame rate in the picture's top left corner\n";
    s += std::format("show_fps = {}\n", Bool(c.showFps));
    s += "; under it: how long the graphics thread works per frame and waits for the graphics card\n";
    s += std::format("show_graphics_stats = {}\n", Bool(c.showGxStats));
    s += "; GameCube / Wii: cut the game's own pixels off the picture's edges (left, right, top, bottom)\n";
    s += std::format("crop = {}\ncrop_pixels = {}, {}, {}, {}\n", Bool(c.cropCustom), c.crop[0], c.crop[1], c.crop[2], c.crop[3]);
    s += "; force anisotropic texture filtering: 1 (off), 2, 4, 8, 16\n";
    s += std::format("anisotropy = {}\n", c.anisotropy);
    s += "; texture filtering: default (as the game sets it), nearest (sharp pixels), linear (smooth)\n";
    s += std::format("texture_filtering = {}\n", kTextureFilters[std::clamp(c.textureFilter, 0, 2)]);
    s += "; no fog (can break effects some games build on fog)\n";
    s += std::format("disable_fog = {}\n", Bool(c.disableFog));
    s += "; lighting for each pixel instead of each vertex: smoother lights on low-polygon models (needs a restart)\n";
    s += std::format("per_pixel_lighting = {}\n", Bool(c.perPixelLighting));
    s += "; anti-aliasing: samples per pixel 1 (off), 2, 4, 8; ssaa: shaded per sample too (smoother, slower) (needs a restart)\n";
    s += std::format("msaa = {}\nssaa = {}\n", c.msaa, Bool(c.ssaa));
    s += "; post-processing shader over the picture: the name of one of Dolphin's (e.g. FXAA, crt_lottes_fast) or of a\n";
    s += "; Dolphin-format .glsl in the shaders folder; empty: none (its options: postprocess.ini)\n";
    s += std::format("post_processing_shader = {}\n", c.postProcessingShader);
    s += "; colour correction: the game's colour space (ntsc-m, ntsc-j, pal) converted to the screen's, and the game's\n";
    s += "; gamma (2.35, a CRT TV's) to the screen's (sRGB, or sdr_display_custom_gamma with sdr_display_gamma_srgb = false)\n";
    s += std::format("correct_color_space = {}\ngame_color_space = {}\n", Bool(c.correctColorSpace),
                     kColorSpaces[std::clamp(c.gameColorSpace, 0, 2)]);
    s += std::format("correct_gamma = {}\ngame_gamma = {}\n", Bool(c.correctGamma), c.gameGamma);
    s += std::format("sdr_display_gamma_srgb = {}\nsdr_display_custom_gamma = {}\n", Bool(c.sdrDisplayGammaSRGB),
                     c.sdrDisplayCustomGamma);
    s += "; free look: a camera of your own moved with the Free Look controls (Shift + W/A/S/D/Q/E, right mouse drag);\n";
    s += "; its type: six-axis (moves and turns relative to itself), first-person, orbital (turns the world round its centre)\n";
    s += std::format("free_look = {}\nfree_look_control = {}\n", Bool(c.freeLook),
                     kFreeLookControls[std::clamp(c.freeLookControl, 0, 2)]);
    s += "; graphics mods (Dolphin's): the ones turned on in the game's Properties > Graphics Mods act (graphic_mods.json)\n";
    s += std::format("graphics_mods = {}\n", Bool(c.graphicsMods));
    s += "; stereoscopic 3D: off, side-by-side, top-and-bottom, anaglyph (red/cyan glasses), passive (alternate rows);\n";
    s += "; depth 0-100, convergence 0-1000 (as Dolphin's), swap eyes\n";
    s += std::format("stereo_mode = {}\nstereo_depth = {}\nstereo_convergence = {}\nstereo_swap_eyes = {}\n",
                     kStereoModes[std::clamp(c.stereoMode, 0, 4)], c.stereoDepth, c.stereoConvergence, Bool(c.stereoSwapEyes));
    s += "; 3D widened to the picture's shape (with aspect ratio 16:9, stretch or custom) instead of stretched\n";
    s += std::format("widescreen_hack = {}\n", Bool(c.widescreenHack));
    s += "; mipmaps a game drew by hand (distance effects) switch at the same distance at any resolution:\n";
    s += "; auto (the games Dolphin's settings turn it on for), on, off\n";
    s += std::format("arbitrary_mipmap_detection = {}\n", kAutoOnOff[std::clamp(c.arbitraryMipmaps, 0, 2)]);
    s += "; EFB copies (reflections, blur, bloom) at the internal resolution: auto (yes, but for the games\n";
    s += "; Dolphin's settings say no), on, off (the console's own resolution)\n";
    s += std::format("scaled_efb_copies = {}\n", kAutoOnOff[std::clamp(c.scaledEfbCopies, 0, 2)]);
    s += "; process graphics on a second CPU core (like Dolphin's dual core)\n";
    s += std::format("gpu_thread = {}\n", Bool(c.gpuThread));
    s += "; new shaders: specialized (the default, as Dolphin: the game waits for each), skip (made in the background, what needs one\n";
    s += "; isn't drawn meanwhile), hybrid (made in the background, drawn with ubershaders meanwhile),\n";
    s += "; ubershaders (always the ubershaders: no compiling while playing, slower on the GPU)\n";
    s += std::format("shader_mode = {}\n", kShaderModes[std::clamp(c.shaderMode, 0, 3)]);
    s += "; EFB copies also written to RAM, for games whose CPU reads them: auto (the games Dolphin's\n";
    s += "; settings mark), ram (every game: slower, most accurate), gpu (never: fastest, can break effects)\n";
    s += std::format("efb_copies = {}\n", kEfbCopyModes[std::clamp(c.efbCopies, 0, 2)]);
    s += "; graphics backend for GameCube / Wii games: auto (the first one this computer can use), d3d11,\n";
    s += "; vulkan, opengl (Linux has all three, Windows d3d11, Android vulkan)\n";
    s += std::format("backend = {}\n", c.gfxBackend.empty() ? "auto" : c.gfxBackend);
    s += "; Dolphin-format HD texture packs: <dir>/<game ID>/**/tex1_*.png|dds. Empty dir searches\n";
    s += "; textures/ next to the exe, game/textures and Documents/Dolphin Emulator/Load/Textures\n";
    s += std::format("texture_pack = {}\ntexture_pack_dir = {}\n\n", Bool(c.texturePack), c.texturePackDir);
    s += "[System]\n";
    s += "; english, german, french, spanish, italian, dutch, japanese\n";
    s += std::format("language = {}\n", kLanguages[std::clamp(c.language, 0, 6)]);
    s += "; freeze the game while its window is in the background\n";
    s += std::format("pause_on_focus_loss = {}\n", Bool(c.pauseOnFocusLoss));
    s += "; experimental: the game's code only recompiled, never interpreted (tools/build_game_code.py --native)\n";
    s += std::format("fully_native = {}\n", Bool(c.fullyNative));
    s += "; the game's sound from its own DSP code, recompiled into its code library (when the library has it)\n";
    s += std::format("recompiled_sound = {}\n", Bool(c.recompiledSound));
    s += "; game speed in percent of the console's (10-1000; VSync only at 100), and the speed the Fast Forward hotkey switches to\n";
    s += std::format("emulation_speed = {}\nfast_forward_speed = {}\n", c.emulationSpeed, c.fastForwardSpeed);
    s += "; a GameCube game's memory card slots: nothing, memory-card, microphone (a card alone in slot B keeps\n";
    s += "; using Card A's saves; with cards in both, slot B's are in Card B; the microphone records from the computer's)\n";
    s += std::format("gc_slot_a = {}\ngc_slot_b = {}\n", kSlotDevices[std::clamp(c.gcSlotA, 0, 2)],
                     kSlotDevices[std::clamp(c.gcSlotB, 0, 2)]);
    s += "; emulated USB devices for Wii games: a Skylanders portal of power, a Disney Infinity base\n";
    s += std::format("emulate_skylander_portal = {}\nemulate_infinity_base = {}\n", Bool(c.usbSkylanderPortal),
                     Bool(c.usbInfinityBase));
    s += "; emulated USB microphones for Wii games (they record from the computer's microphone): Wii Speak, and up to\n";
    s += "; four Logitech USB Microphones (SingStar, Rock Band...); each with mute and volume (dB added, -50 to 50)\n";
    s += std::format("emulate_wii_speak = {}\nwii_speak_muted = {}\nwii_speak_volume = {}\n", Bool(c.usbWiiSpeak),
                     Bool(c.wiiSpeakMuted), c.wiiSpeakVolume);
    for (int i = 0; i < 4; i++)
        s += std::format("emulate_logitech_mic{} = {}\nlogitech_mic{}_muted = {}\nlogitech_mic{}_volume = {}\n", i + 1,
                         Bool(c.usbLogitechMic[i]), i + 1, Bool(c.logitechMicMuted[i]), i + 1, c.logitechMicVolume[i]);
    s += "; real USB devices given to Wii games (Windows and Linux), \"vid:pid\" in hex, comma-separated; a device given\n";
    s += "; to a game is taken from the computer while the game runs. Disguise: PlayStation 3 Rock Band instruments are\n";
    s += "; shown to the game as the Wii versions\n";
    s += std::format("usb_passthrough_devices = {}\nusb_passthrough_disguise_playstation = {}\n", c.usbPassthroughDevices,
                     Bool(c.usbDisguisePlayStation));
    s += "; sound volume, 0-100\n";
    s += std::format("volume = {}\n", c.volume);
    s += "; write every texture the game uses as a PNG (dump/textures/<game ID>/), named as texture packs name them\n";
    s += std::format("dump_textures = {}\n", Bool(c.dumpTextures));
    s += "; the hub looks for a newer RecompArch on GitHub when it starts (Help > Check for updates)\n";
    s += std::format("check_updates = {}\n", Bool(c.checkUpdates));
    s += "; the hub's game list shows box art, downloaded once from art.gametdb.com (View > Box art)\n";
    s += std::format("game_covers = {}\n", Bool(c.gameCovers));
    s += "; (the program's own: which settings changes this file has had)\n";
    s += std::format("settings_version = {}\n\n", c.settingsVersion);
    s += "[Input]\n";
    s += std::format("rumble = {}\n", Bool(c.rumble));
    s += "; play sounds the game sends to the Wii Remote speaker\n";
    s += std::format("remote_speaker = {}\n", Bool(c.remoteSpeaker));
    s += "; keep looking for real Wii Remotes in pairing mode while a player set to one has none\n";
    s += std::format("wiimote_scan = {}\n", Bool(c.wiimoteScan));
    s += "; DSU (cemuhook) motion: listen to these servers, host:port with ; between\n";
    s += std::format("dsu_enabled = {}\ndsu_servers = {}\n", Bool(c.dsuEnabled), c.dsuServers);
    s += "; each player's GameCube controller port: auto (the game decides), gamecube (made from\n";
    s += "; this player's PC controller), gc_adapter (the real controller in this port of a\n";
    s += "; GameCube Controller Adapter for Wii U), gba, gba_emu, or none\n";
    for (int i = 0; i < 4; i++)
        s += std::format("controller{} = {}\n", i + 1, kControllerTypes[std::clamp(c.controllerType[i], 0, 7)]);
    s += "; each player's Wii Remote in Wii games: auto (the game decides), wiiremote (a Wii Remote\n";
    s += "; + Nunchuk emulated from this player's PC controller), realwiiremote (a real one:\n";
    s += "; Bluetooth or DolphinBar), or none\n";
    for (int i = 0; i < 4; i++)
        s += std::format("wiimote{} = {}\n", i + 1, kControllerTypes[std::clamp(c.wiimoteType[i], 0, 7)]);
    s += "; a controller profile (Options > Controllers) each player uses in a game instead of the\n";
    s += "; port's own mapping (set in the game's Properties; empty: the port's mapping)\n";
    for (int i = 0; i < 4; i++) s += std::format("gcpad_profile{} = {}\n", i + 1, c.padProfile[i]);
    for (int i = 0; i < 4; i++) s += std::format("wiimote_profile{} = {}\n", i + 1, c.wiimoteProfile[i]);
    for (int i = 0; i < 4; i++) s += std::format("xbox_profile{} = {}\n", i + 1, c.xboxProfile[i]);
    s += "; controller bindings: A B X Y LB RB LT RT START BACK LS RS UP DOWN LEFT RIGHT NONE\n";
    s += "; (Back+Start together is HOME;\n";
    s += ";  the right stick also flicks slashes)\n";
    for (int i = 0; i < 12; i++) s += std::format("{} = {}\n", kBindActions[i], c.bind[i]);
    s += "\n[Keyboard]\n";
    s += "; keyboard and mouse bindings, comma-separated: A-Z 0-9 F1-F12 SPACE ENTER BACKSPACE TAB\n";
    s += "; LSHIFT RSHIFT LCTRL RCTRL LALT RALT UP DOWN LEFT RIGHT INSERT DELETE HOME_KEY END PAGEUP\n";
    s += "; PAGEDOWN NUMPAD0-NUMPAD9 MOUSE1 (left) MOUSE2 (right) MOUSE3 (middle) MOUSE4 MOUSE5 NONE\n";
    s += "; (the hotkeys, F11 fullscreen etc., are in Hotkey Settings; the mouse also moves the pointer)\n";
    for (int i = 0; i < 21; i++) s += std::format("{} = {}\n", kKeyActions[i], c.keys[i]);
    s += "\n[Mods]\n";
    s += "; mod folders in load order, one per line: on = <folder> loads it, off = <folder> skips it.\n";
    s += "; When two enabled mods replace the same file, the one listed first wins. Mods not listed\n";
    s += "; here load after these, enabled. Also editable in the Mods tab.\n";
    for (auto& m : c.mods) s += std::format("{} = {}\n", m.enabled ? "on" : "off", m.folder);
    s += "\n[Options]\n";
    s += "; the game's options (Game options tab), <game ID>.<option> = on/off; options not\n";
    s += "; listed keep their default\n";
    for (auto& [k, v] : c.gameOptions) s += std::format("{} = {}\n", k, v ? "on" : "off");
    s += "\n[Paths]\n";
    s += "; leave empty to search next to the executable (game/extracted/DATA, game/*.iso;\n";
    s += "; mods: mods/ next to the executable and game/mods). Relative paths are relative to\n";
    s += "; this file's folder, so a copied or moved program folder keeps working.\n";
    s += std::format("data = {}\niso = {}\nmods = {}\n", ToStored(c.dataDir), ToStored(c.isoPath), ToStored(c.modsDir));
    s += "\n[GBA]\n";
    s += "; the integrated GBA (a controller port set to gba_emu): the GBA BIOS (empty: gba/gba_bios.bin next to this\n";
    s += "; file), and each port's cartridge ROM (empty: none; the GBA boots to its BIOS and takes what the game sends)\n";
    s += std::format("bios = {}\n", ToStored(c.gbaBios));
    for (int i = 0; i < 4; i++) s += std::format("rom{} = {}\n", i + 1, ToStored(c.gbaRom[i]));
    return s;
}

const std::string& Config_Path() { return s_path; }

void Config_Switch(const std::string& path)
{
    if (path == s_path && !s_layered) return;
    s_layered = false;
    std::error_code ec;
    if (!std::filesystem::exists(path, ec))
    {
        // a new file starts as a copy of the settings in use
        s_path = path;
        Config_Save();
        return;
    }
    g_config = Config{};   // (loading only sets what the file has, and adds to the mod list)
    Config_Load(path);
}

bool Config_SetDataIn(const std::string& path, const std::string& dataDir)
{
    // load that file aside (as one plain file), change its data line, put the settings in use back
    Config inUse = g_config;
    std::string inUsePath = s_path;
    bool inUseLayered = s_layered;
    s_layered = false;
    g_config = Config{};
    Config_Load(path);
    g_config.dataDir = dataDir;
    bool ok = Config_Save();
    if (path == s_globalPath && inUseLayered) s_global.dataDir = dataDir;
    g_config = inUse;
    s_path = inUsePath;
    s_layered = inUseLayered;
    return ok;
}

// The lines of a game's file: the settings that differ from the global ones, by section (the
// [Mods] and [Options] sections are the game's own and are always written whole). Comparing
// the two files' "key = value" lines keeps this in step with Config_Text by itself.
static std::string LayeredText(const Config& game, const Config& global)
{
    auto lines = [](const std::string& text) {
        std::vector<std::pair<std::string, std::string>> out;   // (section, line)
        std::string section, line;
        std::stringstream ss(text);
        while (std::getline(ss, line))
        {
            if (line.empty() || line[0] == ';') continue;
            if (line[0] == '[') { section = line; continue; }
            out.push_back({ section, line });
        }
        return out;
    };
    auto gameLines = lines(Config_Text(game)), globalLines = lines(Config_Text(global));
    std::string out = std::string(kLayeredMark) + "\n; (the global settings are in the hub's config.ini; delete a line to "
                                                   "use the global setting again)\n";
    std::string section;
    for (auto& [sec, line] : gameLines)
    {
        bool own = sec == "[Mods]" || sec == "[Options]";
        bool same = std::find(globalLines.begin(), globalLines.end(), std::make_pair(sec, line)) != globalLines.end();
        if (!own && same) continue;
        if (sec != section)
        {
            out += "\n" + sec + "\n";
            section = sec;
        }
        out += line + "\n";
    }
    return out;
}

bool Config_Save()
{
    // (a hidden run changed settings for itself only: Config_Load)
    if (s_path.empty() || g_hiddenRun) return false;
    // write-then-rename so a crash never leaves a truncated file
    std::string tmp = s_path + ".tmp";
    FILE* f = fopen(tmp.c_str(), "wb");
    if (!f) { LOG_WARN("config: cannot write {}", tmp); return false; }
    std::string text = s_layered ? LayeredText(g_config, s_global) : Config_Text(g_config);
    bool ok = fwrite(text.data(), 1, text.size(), f) == text.size();
    ok = fclose(f) == 0 && ok;
    if (ok) ok = Platform_ReplaceFile(tmp, s_path);
    if (!ok) LOG_WARN("config: cannot save {}", s_path);
    return ok;
}

static std::string Trim(std::string s)
{
    auto ws = [](unsigned char c) { return c == ' ' || c == '\t' || c == '\r' || c == '\n'; };
    while (!s.empty() && ws(s.back())) s.pop_back();
    size_t i = 0;
    while (i < s.size() && ws(s[i])) i++;
    return s.substr(i);
}

static std::string Lower(std::string s)
{
    std::transform(s.begin(), s.end(), s.begin(), [](unsigned char c) { return (char)tolower(c); });
    return s;
}

static bool ParseBool(const std::string& v)
{
    std::string l = Lower(v);
    return l == "1" || l == "true" || l == "yes" || l == "on";
}

static int ParseLanguage(const std::string& v)
{
    std::string l = Lower(v);
    for (int i = 0; i < 7; i++)
        if (l == kLanguages[i]) return i;
    if (!l.empty() && isdigit((unsigned char)l[0])) return std::clamp(atoi(l.c_str()), 0, 6);
    LOG_WARN("config: unknown language '{}', using english", v);
    return 1;
}

// Reads a settings file's lines into c (only the settings it has)
static void ParseFile(const std::string& path, Config& c);

// Changes to settings older files hold. Version 2 (Dec 2026): the shader compilation default
// went from hybrid ubershaders to specialized (Dolphin's default; config.h shaderMode). A file
// from before saved the old default like any value, so hybrid there becomes specialized once;
// someone who wants hybrid sets it again and it stays. A game's own settings file (only what
// differs from the global ones) is left alone: a hybrid there was chosen for that game.
// Version 3 (Dec 2026): on Android the default went back to hybrid ubershaders (config.h
// shaderMode: the ubershaders run at full speed on phones since they loop over the TEV stages
// instead of being unrolled 16 times), so a phone's specialized (the old default) becomes hybrid
// once, the same way. PCs keep what they have.
static bool MigrateSettings(Config& c, bool gameOnly)
{
    if (c.settingsVersion >= 3) return false;
    if (c.settingsVersion < 2 && !gameOnly && c.shaderMode == 2)
    {
        c.shaderMode = 0;
        LOG_INFO("settings: shader compilation is now specialized, Dolphin's default (was hybrid ubershaders)");
    }
#ifdef __ANDROID__
    if (!gameOnly && c.shaderMode == 0)
    {
        c.shaderMode = 2;
        LOG_INFO("settings: shader compilation is now hybrid ubershaders, the default on Android (was specialized)");
    }
#endif
    c.settingsVersion = 3;
    return !gameOnly;
}

void Config_Load(const std::string& path)
{
    s_path = path;
    std::ifstream f(path);
    if (!f)
    {
        Config_Save();   // first run: write the defaults
        return;
    }
    std::string first;
    std::getline(f, first);
    bool gameOnly = first.rfind(kLayeredMark, 0) == 0;
    f.close();
    // (a game's own file has no version line of its own: it has the global file's)
    int version = g_config.settingsVersion;
    g_config.settingsVersion = 0;
    ParseFile(path, g_config);
    if (gameOnly && g_config.settingsVersion == 0) g_config.settingsVersion = version;
    if (MigrateSettings(g_config, gameOnly)) Config_Save();
    if (g_hiddenRun)
    {
        // a hidden run: every port left to the game (its script plays it), nothing real
        // connected or looked for, no window above others, not fullscreen (never written back:
        // Config_Save)
        for (int i = 0; i < 4; i++) g_config.controllerType[i] = g_config.wiimoteType[i] = 0;
        g_config.wiimoteScan = false;
        g_config.dsuEnabled = false;
        g_config.fullscreen = false;
        g_config.keepOnTop = false;
    }
}

bool Config_ReadInUse(Config& out)
{
    if (s_path.empty()) return false;
    out = Config{};
    if (s_layered) ParseFile(s_globalPath, out);
    ParseFile(s_path, out);
    return true;
}

static void ParseStream(std::istream& f, Config& c);

static void ParseFile(const std::string& path, Config& c)
{
    std::ifstream f(path);
    if (f) ParseStream(f, c);
}

void Config_ParseText(const std::string& text, Config& c)
{
    std::istringstream f(text);
    ParseStream(f, c);
}

static void ParseStream(std::istream& f, Config& c)
{
    std::string line, section;
    while (std::getline(f, line))
    {
        line = Trim(line);
        if (line.empty() || line[0] == ';' || line[0] == '#') continue;
        if (line[0] == '[')
        {
            section = Lower(Trim(line.substr(1, line.find(']') - 1)));
            continue;
        }
        size_t eq = line.find('=');
        if (eq == std::string::npos) continue;
        std::string key = Lower(Trim(line.substr(0, eq)));
        std::string val = Trim(line.substr(eq + 1));
        if (section == "video")
        {
            if (key == "frame_rate") c.frameRate = atoi(val.c_str()) >= 60 ? 60 : 30;
            else if (key == "internal_scale") c.internalScale = std::clamp(atoi(val.c_str()), 1, 8);
            else if (key == "xbox_scale") c.xboxScale = std::clamp(atoi(val.c_str()), 1, 4);
            else if (key == "window_width") c.windowWidth = std::max(320, atoi(val.c_str()));
            else if (key == "window_height") c.windowHeight = std::max(240, atoi(val.c_str()));
            else if (key == "fullscreen") c.fullscreen = ParseBool(val);
            else if (key == "render_to_main_window") c.renderToMain = ParseBool(val);
            else if (key == "vsync") c.vsync = ParseBool(val);
            else if (key == "keep_window_on_top") c.keepOnTop = ParseBool(val);
            else if (key == "mouse_cursor") c.mouseCursor = ParseName(val, kMouseCursors, 3, 0);
            else if (key == "aspect_ratio") c.aspectRatio = ParseName(val, kAspectRatios, 5, 0);
            else if (key == "custom_aspect_ratio")
            {
                int w = 0, h = 0;
                if (sscanf(val.c_str(), "%d:%d", &w, &h) == 2 && w > 0 && h > 0)
                {
                    c.customAspectW = std::min(w, 1000);
                    c.customAspectH = std::min(h, 1000);
                }
            }
            else if (key == "auto_adjust_window_size") c.autoAdjustWindow = ParseBool(val);
            else if (key == "show_fps") c.showFps = ParseBool(val);
            else if (key == "show_graphics_stats") c.showGxStats = ParseBool(val);
            else if (key == "crop") c.cropCustom = ParseBool(val);
            else if (key == "crop_pixels")
            {
                int v[4] = {};
                if (sscanf(val.c_str(), "%d , %d , %d , %d", &v[0], &v[1], &v[2], &v[3]) == 4)
                    for (int i = 0; i < 4; i++) c.crop[i] = std::clamp(v[i], 0, 200);
            }
            else if (key == "widescreen") c.widescreen = ParseBool(val);
            else if (key == "texture_pack") c.texturePack = ParseBool(val);
            else if (key == "gpu_thread") c.gpuThread = ParseBool(val);
            else if (key == "shader_mode")
            {
                for (int i = 0; i < 4; i++)
                    if (val == kShaderModes[i]) c.shaderMode = i;
            }
            // (before shader_mode: off = specialized; on stays the new default, hybrid)
            else if (key == "async_shaders") { if (!ParseBool(val)) c.shaderMode = 0; }
            else if (key == "efb_copies") c.efbCopies = ParseName(val, kEfbCopyModes, 3, 0);
            else if (key == "anisotropy") c.anisotropy = std::clamp(atoi(val.c_str()), 1, 16);
            else if (key == "texture_filtering") c.textureFilter = ParseName(val, kTextureFilters, 3, 0);
            else if (key == "disable_fog") c.disableFog = ParseBool(val);
            else if (key == "per_pixel_lighting") c.perPixelLighting = ParseBool(val);
            else if (key == "msaa")
            {
                int n = atoi(val.c_str());
                c.msaa = n >= 8 ? 8 : n >= 4 ? 4 : n >= 2 ? 2 : 1;
            }
            else if (key == "ssaa") c.ssaa = ParseBool(val);
            else if (key == "post_processing_shader") c.postProcessingShader = val;
            else if (key == "correct_color_space") c.correctColorSpace = ParseBool(val);
            else if (key == "game_color_space") c.gameColorSpace = ParseName(val, kColorSpaces, 3, 0);
            else if (key == "correct_gamma") c.correctGamma = ParseBool(val);
            // (the settings' sliders go 2.2-2.8; a hand-edited value only has to be sane)
            else if (key == "game_gamma") c.gameGamma = std::clamp(strtof(val.c_str(), nullptr), 1.0f, 4.0f);
            else if (key == "sdr_display_gamma_srgb") c.sdrDisplayGammaSRGB = ParseBool(val);
            else if (key == "sdr_display_custom_gamma") c.sdrDisplayCustomGamma = std::clamp(strtof(val.c_str(), nullptr), 1.0f, 4.0f);
            else if (key == "free_look") c.freeLook = ParseBool(val);
            else if (key == "graphics_mods") c.graphicsMods = ParseBool(val);
            else if (key == "stereo_mode") c.stereoMode = ParseName(val, kStereoModes, 5, 0);
            else if (key == "stereo_depth") c.stereoDepth = std::clamp(atoi(val.c_str()), 0, 100);
            else if (key == "stereo_convergence") c.stereoConvergence = std::clamp(atoi(val.c_str()), 0, 1000);
            else if (key == "stereo_swap_eyes") c.stereoSwapEyes = ParseBool(val);
            else if (key == "free_look_control") c.freeLookControl = ParseName(val, kFreeLookControls, 3, 0);
            else if (key == "widescreen_hack") c.widescreenHack = ParseBool(val);
            else if (key == "arbitrary_mipmap_detection") c.arbitraryMipmaps = ParseName(val, kAutoOnOff, 3, 0);
            else if (key == "scaled_efb_copies") c.scaledEfbCopies = ParseName(val, kAutoOnOff, 3, 0);
            else if (key == "texture_pack_dir") c.texturePackDir = val;
            else if (key == "backend") c.gfxBackend = val.empty() ? "auto" : Lower(val);
        }
        else if (section == "system")
        {
            if (key == "language") c.language = ParseLanguage(val);
            else if (key == "pause_on_focus_loss") c.pauseOnFocusLoss = ParseBool(val);
            else if (key == "fully_native") c.fullyNative = ParseBool(val);
            else if (key == "recompiled_sound") c.recompiledSound = ParseBool(val);
            else if (key == "check_updates") c.checkUpdates = ParseBool(val);
            else if (key == "game_covers") c.gameCovers = ParseBool(val);
            else if (key == "emulation_speed") c.emulationSpeed = std::clamp(atoi(val.c_str()), 10, 1000);
            else if (key == "fast_forward_speed") c.fastForwardSpeed = std::clamp(atoi(val.c_str()), 10, 1000);
            else if (key == "volume") c.volume = std::clamp(atoi(val.c_str()), 0, 100);
            else if (key == "dump_textures") c.dumpTextures = ParseBool(val);
            else if (key == "gc_slot_a") c.gcSlotA = ParseName(val, kSlotDevices, 3, 1);
            else if (key == "gc_slot_b") c.gcSlotB = ParseName(val, kSlotDevices, 3, 0);
            else if (key == "emulate_skylander_portal") c.usbSkylanderPortal = ParseBool(val);
            else if (key == "emulate_infinity_base") c.usbInfinityBase = ParseBool(val);
            else if (key == "emulate_wii_speak") c.usbWiiSpeak = ParseBool(val);
            else if (key == "usb_passthrough_devices") c.usbPassthroughDevices = val;
            else if (key == "usb_passthrough_disguise_playstation") c.usbDisguisePlayStation = ParseBool(val);
            else if (key == "wii_speak_muted") c.wiiSpeakMuted = ParseBool(val);
            else if (key == "wii_speak_volume") c.wiiSpeakVolume = std::clamp(atoi(val.c_str()), -50, 50);
            for (int i = 0; i < 4; i++)
            {
                if (key == std::format("emulate_logitech_mic{}", i + 1)) c.usbLogitechMic[i] = ParseBool(val);
                else if (key == std::format("logitech_mic{}_muted", i + 1)) c.logitechMicMuted[i] = ParseBool(val);
                else if (key == std::format("logitech_mic{}_volume", i + 1)) c.logitechMicVolume[i] = std::clamp(atoi(val.c_str()), -50, 50);
            }
            if (key == "settings_version") c.settingsVersion = atoi(val.c_str());
        }
        else if (section == "input")
        {
            if (key == "rumble") c.rumble = ParseBool(val);
            if (key == "remote_speaker") c.remoteSpeaker = ParseBool(val);
            if (key == "wiimote_scan") c.wiimoteScan = ParseBool(val);
            if (key == "dsu_enabled") c.dsuEnabled = ParseBool(val);
            if (key == "dsu_servers") c.dsuServers = val;
            for (int i = 0; i < 4; i++)
            {
                if (key == std::format("controller{}", i + 1))
                    for (int t = 0; t < 8; t++)
                        if (val == kControllerTypes[t])
                        {
                            // a Wii Remote here is from before the GameCube ports and the Wii
                            // Remotes were apart: it's the player's Wii Remote, and the port
                            // goes back to auto (a GameCube game had no controller there)
                            if (t == 2 || t == 3) c.wiimoteType[i] = t, c.controllerType[i] = 0;
                            else c.controllerType[i] = t;
                        }
                // (only the Wii Remote kinds: auto, wiiremote, realwiiremote, none)
                if (key == std::format("wiimote{}", i + 1))
                    for (int t : { 0, 2, 3, 4 })
                        if (val == kControllerTypes[t]) c.wiimoteType[i] = t;
            }
            for (int i = 0; i < 4; i++)
            {
                if (key == std::format("gcpad_profile{}", i + 1)) c.padProfile[i] = val;
                if (key == std::format("wiimote_profile{}", i + 1)) c.wiimoteProfile[i] = val;
                if (key == std::format("xbox_profile{}", i + 1)) c.xboxProfile[i] = val;
            }
            for (int i = 0; i < 12; i++)
                if (key == kBindActions[i]) c.bind[i] = val;
        }
        else if (section == "keyboard")
        {
            for (int i = 0; i < 21; i++)
                if (key == kKeyActions[i]) c.keys[i] = val;
        }
        else if (section == "mods")
        {
            if (!val.empty() && (key == "on" || key == "off")) c.mods.push_back({ val, key == "on" });
        }
        else if (section == "options")
        {
            // the key as written (not lower-cased like the others): game IDs are upper case
            std::string raw = Trim(line.substr(0, eq));
            if (!raw.empty()) c.gameOptions[raw] = ParseBool(val);
        }
        else if (section == "paths")
        {
            if (key == "data") c.dataDir = FromStored(val);
            else if (key == "iso") c.isoPath = FromStored(val);
            else if (key == "mods") c.modsDir = FromStored(val);
        }
        else if (section == "gba")
        {
            if (key == "bios") c.gbaBios = FromStored(val);
            for (int i = 0; i < 4; i++)
                if (key == std::format("rom{}", i + 1)) c.gbaRom[i] = FromStored(val);
        }
    }
}

void Config_UseLayered(const std::string& globalPath, const std::string& gamePath)
{
    if (s_layered && s_path == gamePath && s_globalPath == globalPath) return;
    // the global settings (written with the defaults if there are none yet)
    s_layered = false;
    g_config = Config{};
    Config_Load(globalPath);
    s_global = g_config;
    s_globalPath = globalPath;
    // the game's own settings on top (only what its file has)
    std::error_code ec;
    bool exists = std::filesystem::exists(gamePath, ec);
    bool layeredFile = false;
    if (exists)
    {
        std::ifstream f(gamePath);
        std::string first;
        std::getline(f, first);
        layeredFile = first.rfind(kLayeredMark, 0) == 0;
        f.close();
        Config_Load(gamePath);
        // a game's mods are its own, not the global list's too (Config_Load adds to the list)
        if (!s_global.mods.empty())
        {
            std::vector<ModSetting> own;
            for (auto& m : g_config.mods)
            {
                bool inGlobal = std::any_of(s_global.mods.begin(), s_global.mods.end(),
                                            [&](const ModSetting& x) { return x.folder == m.folder; });
                if (!inGlobal) own.push_back(m);
            }
            if (!own.empty()) g_config.mods = own;
        }
    }
    s_path = gamePath;
    s_layered = true;
    // a game file from before (a full copy of the settings then): cut down to what differs
    if (exists && !layeredFile)
    {
        LOG_INFO("settings: {} now holds only what differs from the global settings", gamePath);
        Config_Save();
    }
}

bool Config_Layered() { return s_layered; }

const Config& Config_Global() { return s_layered ? s_global : g_config; }

static bool MemberOffset(const void* member, size_t size, size_t& off)
{
    const char* p = (const char*)member;
    const char* base = (const char*)&g_config;
    if (p < base || p + size > base + sizeof(Config)) return false;
    off = (size_t)(p - base);
    return true;
}

bool Config_IsGameOverride(const void* member, size_t size)
{
    size_t off;
    if (!s_layered || !MemberOffset(member, size, off)) return false;
    return memcmp((const char*)&g_config + off, (const char*)&s_global + off, size) != 0;
}

void Config_ResetToGlobal(void* member, size_t size)
{
    size_t off;
    if (!s_layered || !MemberOffset(member, size, off)) return;
    memcpy((char*)&g_config + off, (const char*)&s_global + off, size);
    Config_Save();
}

bool Config_IsGameOverride(const std::string* member)
{
    size_t off;
    if (!s_layered || !MemberOffset(member, sizeof(std::string), off)) return false;
    return *member != *(const std::string*)((const char*)&s_global + off);
}

void Config_ResetToGlobal(std::string* member)
{
    size_t off;
    if (!s_layered || !MemberOffset(member, sizeof(std::string), off)) return;
    *member = *(const std::string*)((const char*)&s_global + off);
    Config_Save();
}
