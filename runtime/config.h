// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
// The settings: the values in use (g_config) and the config.ini file they are kept in, with
// the option of a game's own file holding only what differs from the global settings
// (Config_UseLayered). The file's sections, keys and value names are read by other programs
// (the Android app, tools/build_game_code.py) and by players' existing files: keep them as
// they are.
#include "mods/mods.h"
#include <functional>
#include <map>
#include <string>
#include <vector>

struct Config
{
    // ---- [Video]
    int frameRate = 30;   // frames per second the game runs at (30 or 60)
    int internalScale = 3;               // render resolution as a multiple of the console's, 1..8
    int xboxScale = 1;                   // the same for Xbox games, 1..4
    int windowWidth = 1280;              // window size in pixels (at least 320 x 240)
    int windowHeight = 720;
    bool fullscreen = false;             // start in fullscreen
    bool vsync = false;                  // wait for the display's refresh
    bool widescreen = true;              // ask the game for 16:9
    bool renderToMain = true;            // draw the game in the launcher's window instead of a new one
    bool keepOnTop = false;              // keep the game window above other windows
    int mouseCursor = 0;                 // 0 hide while still, 1 always show, 2 never show
    int aspectRatio = 0;                 // 0 auto, 1 16:9, 2 4:3, 3 stretch, 4 custom
    int customAspectW = 21;              // the custom aspect ratio, W:H (each 1..1000)
    int customAspectH = 9;
    bool autoAdjustWindow = false;       // resize the window to the game's picture
    bool showFps = false;                // frame rate counter on screen
    bool showGxStats = false;            // graphics statistics on screen
    bool cropCustom = false;             // cut crop[] pixels off the picture's edges
    int crop[4] = { 0, 0, 0, 0 };        // pixels to cut: left, right, top, bottom (0..200 each)
    int anisotropy = 1;                  // anisotropic filtering level, 1..16
    int textureFilter = 0;               // 0 as the game asks, 1 nearest, 2 linear
    bool disableFog = false;             // leave fog out
    bool perPixelLighting = false;       // light per pixel instead of per vertex (restart needed)
    int msaa = 1;                        // multisampling: 1, 2, 4 or 8 samples (restart needed)
    bool ssaa = false;                   // supersampling instead of multisampling (restart needed)
    std::string postProcessingShader;    // post-processing shader name, empty for none
    bool correctColorSpace = false;      // convert from the game's TV colour space
    int gameColorSpace = 0;              // that colour space: 0 NTSC-M, 1 NTSC-J, 2 PAL
    bool correctGamma = false;           // convert from the game's TV gamma
    float gameGamma = 2.35f;             // the TV gamma the game was made for, 1.0..4.0
    bool sdrDisplayGammaSRGB = true;     // the display uses sRGB gamma (else sdrDisplayCustomGamma)
    float sdrDisplayCustomGamma = 2.2f;  // the display's gamma when not sRGB, 1.0..4.0
    bool freeLook = false;               // free camera
    int freeLookControl = 0;             // its controls: 0 six-axis, 1 first-person, 2 orbital
    bool graphicsMods = false;           // Dolphin graphics mods
    int stereoMode = 0;                  // 3D: 0 off, 1 side-by-side, 2 top-and-bottom, 3 anaglyph, 4 passive
    int stereoDepth = 20;                // 3D depth, 0..100
    int stereoConvergence = 20;          // 3D convergence, 0..1000
    bool stereoSwapEyes = false;         // swap left and right pictures
    bool widescreenHack = false;         // widen the game's view without the game's help
    int arbitraryMipmaps = 0;            // arbitrary mipmap detection: 0 auto, 1 on, 2 off
    int scaledEfbCopies = 0;             // EFB copies at the render resolution: 0 auto, 1 on, 2 off
    bool gpuThread = true;               // graphics on a thread of their own
    // index into kShaderModes: hybrid everywhere (draw with ubershaders while the specialized
    // shaders compile, so a new effect never makes the game wait)
    int shaderMode = 2;
    int efbCopies = 0;                   // index into kEfbCopyModes: 0 auto, 1 to RAM, 2 on the GPU
    std::string gfxBackend = "auto";     // graphics API name (lower case), or "auto"
    bool texturePack = true;             // use texture packs
    std::string texturePackDir;          // where they are, empty for the default folder

    // ---- [System]
    int language = 1;                    // 0 japanese .. 6 dutch (see the names in config.ini)
    bool pauseOnFocusLoss = false;   // suspend the game on focus loss
    bool fullyNative = false;            // run everything natively where possible
    int emulationSpeed = 100;            // speed in percent, 10..1000
    int fastForwardSpeed = 300;          // fast-forward speed in percent, 10..1000
    int gcSlotA = 1;                     // GameCube slot A: 0 nothing, 1 memory card, 2 microphone
    int gcSlotB = 0;                     // slot B, same values
    bool usbSkylanderPortal = false;     // emulated USB devices
    bool usbInfinityBase = false;
    bool usbWiiSpeak = false;
    bool wiiSpeakMuted = false;
    int wiiSpeakVolume = 0;              // -50..50
    bool usbLogitechMic[4] = {};         // emulated Logitech USB microphones 1-4
    bool logitechMicMuted[4] = {};
    int logitechMicVolume[4] = {};       // -50..50 each
    std::string usbPassthroughDevices;   // real USB devices handed to the game (vid:pid list)
    bool usbDisguisePlayStation = true;  // show PlayStation USB devices as their Wii versions
    int volume = 100;                    // sound volume, 0..100
    bool dumpTextures = false;           // write the game's textures to disk
    bool checkUpdates = true;            // look for program updates
    bool gameCovers = true;              // download cover pictures for the launcher
    bool consoleList = true;             // the hub: the list of consoles beside the games (from 5 consoles on)
    int settingsVersion = 4;             // the program's own record of setting migrations

    // ---- [Input]
    bool rumble = true;                  // controller vibration
    int rumbleStrength = 100;            // how strong, in percent (10..100)
    bool remoteSpeaker = true;           // sound through the Wii Remote speaker
    bool wiimoteScan = false;            // look for real Wii Remotes
    bool dsuEnabled = false;             // motion from DSU (cemuhook) servers
    std::string dsuServers = "127.0.0.1:26760";   // their addresses, host:port
    int controllerType[4] = {};          // GameCube port N: index into kControllerTypes
    int wiimoteType[4] = {};             // Wii Remote N: 0 auto, 2 emulated, 3 real, 4 none
    std::string padProfile[4];           // per-port controller profile names
    std::string wiimoteProfile[4];
    std::string xboxProfile[4];
    // a Kinect game's body (runtime/motion): "controller" (the default: posed from the controls,
    // no camera), "webcam" (batch 14: a webcam's picture, ONNX Runtime + the pose model); batch 13
    // adds "kinect1" / "kinect2". Meant per game: the hub offers the camera only in a game's settings.
    std::string bodyInput = "controller";
    std::string cameraDevice;            // the webcam by name ("": the first; Android: the front one)
    bool cameraMirror = false;           // the webcam hands over a mirrored picture
    std::string bind[12] = { "A", "X", "B", "Y", "RB", "LB", "START", "BACK", "LS", "RS", "RT", "LT" };   // per kBindActions

    // ---- [Keyboard]: per kKeyActions, comma-separated key names
    std::string keys[21] = { "SPACE", "J, MOUSE1", "K", "L", "LSHIFT, MOUSE2", "Q", "ENTER", "BACKSPACE", "NONE", "NONE", "U",
                             "NONE", "H", "UP", "DOWN", "LEFT", "RIGHT", "W", "S", "A", "D" };

    // ---- [Mods]: one entry for each mod folder, each either enabled or disabled; mods are applied in the order of the entries
    std::vector<ModSetting> mods;
    // ---- [Options]: "<game ID>.<option id>" -> on/off
    std::map<std::string, bool> gameOptions;
    // ---- [x360], [xbox]: the console families' own rows (family/family_settings.h), as
    // "<family id>.<key>" -> the value as text; a row not here has its default
    std::map<std::string, std::string> familySettings;

    // ---- [Paths] (relative to config.ini's folder in the file; absolute in memory)
    std::string dataDir;                 // installed game data
    std::string isoPath;                 // disc image
    std::string modsDir;                 // mods folder

    // ---- [GBA]
    std::string gbaBios;                 // Game Boy Advance BIOS file
    std::string gbaRom[4];               // GBA game per port
};

extern Config g_config;   // the settings in use
extern bool g_hiddenRun;  // a hidden run (--hidden): nothing real connected, nothing saved

extern const char* const kControllerTypes[8];   // value names of controllerType / wiimoteType
extern const char* const kBindActions[12];      // [Input] key names of bind[]
extern const char* const kShaderModes[4];       // value names of shaderMode
extern const char* const kEfbCopyModes[3];      // value names of efbCopies
extern const char* const kKeyActions[21];       // [Keyboard] key names of keys[]

// Makes path the file in use and reads it into g_config (on top of what g_config holds);
// writes it with the current settings when it doesn't exist yet. A file that is there but empty or can't be
// opened is left as it is; what is in memory counts until it can be read (looked at again before a save).
void Config_Load(const std::string& path);
// Writes g_config (or, while layered, the game's differences) to the file in use. False when
// there is none, in a hidden run, or when writing failed.
bool Config_Save();
// Reads the file in use (over the global file when layered) into out, starting from the
// defaults; g_config is not touched. False, and out as it was, when no file is in use or one of them is there
// but can't be opened.
bool Config_ReadInUse(Config& out);
// the file in use (empty before the first Config_Load)
const std::string& Config_Path();
// Makes path the file in use: loads it, or creates it from the current settings. Ends layering.
void Config_Switch(const std::string& path);
// Sets the [Paths] data line of another settings file, leaving the settings in use alone.
bool Config_SetDataIn(const std::string& path, const std::string& dataDir);

// Global settings from hubFile with gameFile's differences on top; gameFile becomes the file in
// use and keeps only the differences from then on.
// consoleFile: the settings for every game of that console, between the two ("" or no such file:
// none, exactly as before there was this layer). The nearest wins: game, console, global. Each file
// holds only what differs from the ones under it.
void Config_UseLayered(const std::string& hubFile, const std::string& gameFile, const std::string& consoleFile = {});
// The console's own settings on top of the global ones, to change them (Options > Settings):
// consoleFile becomes the file in use, made at the first change (its folder must be there)
void Config_UseConsole(const std::string& hubFile, const std::string& consoleFile);
bool Config_EditsConsole();
// What lies under the file in use: the global settings with the console's on top (a console's file:
// the global ones); not layered: g_config. "Differs", "back to" and "game override" below mean this.
const Config& Config_Below();
// Whether that value is the console's, not the global one (never while a console's file is in use)
bool Config_BelowIsConsoles(const void* member, size_t size);
bool Config_BelowIsConsoles(const std::string* member);
bool Config_FamilyBelowIsConsoles(const std::string& key);
// whether layered settings are in use
bool Config_Layered();
// Changes something that belongs to the hub, not to a game (the game list's look, looking for updates):
// saved in the global file even while a game's settings are in use, and never as that game's own
// change runs on each layer, so it must set a value, not turn one round: a layer may hold another value
// than the one shown (a v0.1.54 game's file can hold its own box art line).
void Config_ChangeGlobal(const std::function<void(Config&)>& change);
// the global settings while layered, else g_config
const Config& Config_Global();
// While layered: whether the member of g_config at member (size bytes) differs from the value below it (Config_Below)
bool Config_IsGameOverride(const void* member, size_t size);
// While layered: put that member back to the value below and save
void Config_ResetToGlobal(void* member, size_t size);
// the same for a text member of g_config
bool Config_IsGameOverride(const std::string* member);
void Config_ResetToGlobal(std::string* member);

// A console family's row ("x360.anisotropy", family/family_settings.h): the value in use in c
// (its default when c doesn't hold one); setting it in g_config (checked against its row:
// false, and nothing changed, when the row can't hold it); while layered, whether the game's
// value differs from the global one, and putting the global one back (saved)
std::string Config_Family(const Config& c, const std::string& key);
bool Config_SetFamily(const std::string& key, const std::string& value);
bool Config_FamilyIsGameOverride(const std::string& key);
void Config_FamilyResetToGlobal(const std::string& key);

// A setting by its line in the file ("[Video]", "internal_scale"), as runtime/settings_table.h names it: its
// value in c as the file writes it ("": no such line). Not for paths, which are written relative to a file.
std::string Config_Line(const Config& c, const std::string& section, const std::string& key);
// Sets it in g_config (not saved yet). False, and nothing changed, when the setting can't hold that value.
bool Config_SetLine(const std::string& section, const std::string& key, const std::string& value);
// While layered, as for the members above: whether it is the own one of the file in use, whether the value
// below is the console's, and putting that one back (saved)
bool Config_LineIsOwn(const std::string& section, const std::string& key);
bool Config_LineBelowIsConsoles(const std::string& section, const std::string& key);
bool Config_ResetLine(const std::string& section, const std::string& key);   // (false: not saved)
// The value a console's games get, whatever file is in use; own: whether the console's file has one, or
// it is the global one. Nothing is written, and the settings in use aren't touched.
std::string Config_ConsolesLine(const std::string& hubFile, const std::string& consoleFile, const std::string& section,
                                const std::string& key, bool* own = nullptr);
// Sets it in the console's file, or takes it out there (value nullptr: the global one counts again). The
// settings in use stay the ones in use, also with changes not saved yet, and get this one value where they lie
// on top of that file. False, and nothing changed: not a value it can hold, or not written.
bool Config_SetConsolesLine(const std::string& hubFile, const std::string& consoleFile, const std::string& section,
                            const std::string& key, const std::string* value);

// All of them at once, for a page that shows many: by section and key in small letters, each with whether
// it is the file's own and, where it isn't, whether it is the console's
struct ConfigLine
{
    std::string value;
    bool own = false, consoles = false;
};
using ConfigLines = std::map<std::pair<std::string, std::string>, ConfigLine>;
ConfigLines Config_Lines();
// The same for a console's file, whatever file is in use
ConfigLines Config_ConsolesLines(const std::string& hubFile, const std::string& consoleFile);

// The whole config.ini text for c
std::string Config_Text(const Config& c);
// Reads config.ini text into c, setting only what the text has (single lines work too)
void Config_ParseText(const std::string& text, Config& c);
