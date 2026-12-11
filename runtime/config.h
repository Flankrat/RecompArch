// SPDX-License-Identifier: GPL-2.0-only
#pragma once
#include "mods/mods.h"

#include <map>
#include <string>
#include <vector>

// User settings loaded from config.ini next to the executable (created with
// defaults on first run). Command line options override them.
struct Config
{
    // [Video]
    int frameRate = 30;          // 30 (original) or 60
    int internalScale = 3;       // EFB resolution multiplier (1 = 640x528)
    int xboxScale = 1;           // Xbox 360 games (their own program): multiplier of 1280x720, 1-4
    int windowWidth = 1280;
    int windowHeight = 720;
    bool fullscreen = false;
    // the hub plays the game inside its own window (where the game list is), as Dolphin's
    // "Render to Main Window"; off: the game opens a window of its own (ui/hub_game.h). Windows.
    bool renderToMain = true;
    bool vsync = false;
    // the game's window (or the hub's, with the game in it) stays above other windows
    // (Dolphin's "Keep Window on Top")
    bool keepOnTop = false;
    // the mouse cursor over the game: 0 shown when the mouse moves, hidden after 3 s still,
    // 1 always shown, 2 never shown (Dolphin's "Show Mouse Cursor"; the Wii Remote pointer is
    // the game's own drawing)
    int mouseCursor = 0;
    // GameCube / Wii picture shape: 0 auto (the game's: Widescreen on = 16:9, off = 4:3),
    // 1 force 16:9, 2 force 4:3, 3 stretch to the window, 4 custom (customAspectW:H)
    // (Dolphin's Aspect Ratio)
    int aspectRatio = 0;
    int customAspectW = 21, customAspectH = 9;
    // the game's own window takes the picture's size at the internal resolution (Dolphin's
    // "Auto-Adjust Window Size"; not inside the hub's window or fullscreen)
    bool autoAdjustWindow = false;
    // the frame rate in the picture's top left corner (Dolphin's "Show FPS")
    bool showFps = false;
    // the graphics thread's time and the GPU waits under the frame rate (gx/gx_stats.h; Dolphin's
    // Graphics > Advanced > Show Statistics)
    bool showGxStats = false;
    // GameCube / Wii: cut these many of the game's own pixels off each edge of the picture
    // (overscan borders; Dolphin's Custom Crop: left, right, top, bottom)
    bool cropCustom = false;
    int crop[4] = { 0, 0, 0, 0 };
    bool widescreen = true;
    // 3D scenes widened to the picture's shape instead of stretched: a 4:3 game shown at 16:9
    // (Aspect ratio: Force 16:9, Stretch or Custom) shows more of its world at the sides (Dolphin's
    // Widescreen Hack; 2D, the HUD, is left as it is, so it stretches)
    bool widescreenHack = false;
    int anisotropy = 1;          // forced anisotropic filtering (1 = as the game sets it)
    // texture filtering: 0 as the game sets it, 1 force nearest (sharp pixels), 2 force linear
    // (smooth) (Dolphin's Texture Filtering: Default / Force Nearest / Force Linear)
    int textureFilter = 0;
    // no fog at all, the game's distance fog and its effects built on fog (Dolphin's Disable Fog;
    // can break effects that use fog for something else, e.g. Mario Kart Wii's depth blur)
    bool disableFog = false;
    // lighting worked out for each pixel instead of each vertex, so lights and highlights on
    // low-polygon models are smooth (Dolphin's Per-Pixel Lighting); applies at the next start
    bool perPixelLighting = false;
    // anti-aliasing (Dolphin's Anti-Aliasing: None / 2x / 4x / 8x MSAA or SSAA): the EFB with this
    // many samples per pixel (1: none); with ssaa the pixel shaders run once per sample too
    // (smoother textures and shading as well as edges, slower). Applies at the next start.
    int msaa = 1;
    bool ssaa = false;
    // a post-processing shader run over the picture before it's shown (Dolphin's Post-Processing
    // Effect: one of Dolphin's shaders, built in, or a Dolphin-format .glsl in the shaders folder;
    // gx/postprocess.h); empty: none. Its options are kept in postprocess.ini.
    std::string postProcessingShader;
    // colour correction (Dolphin's Graphics > Advanced > Color Correction, its
    // default_pre_post_process.glsl pass): the game's colours converted from the colour space it
    // was made for (0 NTSC-M, 1 NTSC-J, 2 PAL) to the screen's sRGB / Rec.709, and its gamma
    // (2.35, a CRT TV's) to the screen's: sRGB, or a custom gamma
    bool correctColorSpace = false;
    int gameColorSpace = 0;
    bool correctGamma = false;
    float gameGamma = 2.35f;
    bool sdrDisplayGammaSRGB = true;
    float sdrDisplayCustomGamma = 2.2f;
    // Free Look (Dolphin's Free Look settings; gx/freelook.h): a camera of the player's own that
    // its controls (Controllers > Free Look) move around the game's 3D scenes. freeLookControl
    // is Dolphin's camera type: 0 Six Axis, 1 First Person, 2 Orbital
    bool freeLook = false;
    int freeLookControl = 0;
    // graphics mods (Dolphin's Enable Graphics Mods; gx/graphics_mods.h): the game's mods that are
    // turned on in its Properties > Graphics Mods act (off: none does, whatever is turned on)
    bool graphicsMods = false;
    // stereoscopic 3D (Dolphin's Stereoscopy): 0 off, 1 side-by-side, 2 top-and-bottom, 3 anaglyph
    // (red/cyan glasses: the post-processing effect is then one of Dolphin's Anaglyph shaders),
    // 4 passive (alternate rows, for passive 3D screens: Dolphin's Passive shaders). Depth (0-100)
    // and convergence (0-1000, the distance at the screen's plane) as Dolphin's, which multiplies
    // them by its per-game percentages (100 here); swap eyes for a picture made the other way round
    int stereoMode = 0;
    int stereoDepth = 20;
    int stereoConvergence = 20;
    bool stereoSwapEyes = false;
    // what a GameCube game has in its memory card slots (Dolphin's Slot A / Slot B): 0 nothing,
    // 1 a memory card, 2 a GameCube Microphone (Mario Party 6 / 7 and the like want it in slot
    // A, with the memory card moved to slot B)
    int gcSlotA = 1;
    int gcSlotB = 0;
    // emulated USB devices plugged into the Wii (Dolphin's Emulate Skylander Portal / Emulate
    // Infinity Base; ios/usb/): the figures are put on them in Tools > Skylanders Portal /
    // Infinity Base
    bool usbSkylanderPortal = false;
    bool usbInfinityBase = false;
    // emulated USB microphones (Dolphin's Wii Speak and Logitech USB Microphone, up to 4), which
    // record from the computer's default microphone (audio/mic_in.h): each one's mute and volume
    // (dB added, -50..50, Dolphin's volume modifier)
    bool usbWiiSpeak = false;
    bool wiiSpeakMuted = false;
    int wiiSpeakVolume = 0;
    bool usbLogitechMic[4] = {};
    bool logitechMicMuted[4] = {};
    int logitechMicVolume[4] = {};
    // real USB devices handed to Wii games (Dolphin's Whitelisted USB Passthrough Devices,
    // ios/usb/libusb_device.cpp; Windows and Linux): "vid:pid" in hex, comma-separated, and
    // whether PlayStation 3 Rock Band instruments are shown to the game as their Wii versions
    std::string usbPassthroughDevices;
    bool usbDisguisePlayStation = true;
    // mipmaps a game drew by hand (not shrunk copies: distance fog, water and sky effects that
    // switch on at a distance) keep switching at the distance they do at 1x, at any internal
    // resolution (Dolphin's Arbitrary Mipmap Detection): 0 auto (the games Dolphin's settings
    // turn it on for), 1 on, 2 off
    int arbitraryMipmaps = 0;
    // EFB copies (the game's copies of its picture: reflections, blur, bloom) at the internal
    // resolution, or at the console's own (Dolphin's Scaled EFB Copy, off for a few games where
    // scaled copies look wrong): 0 auto (on, but for the games Dolphin's settings turn it off for),
    // 1 on, 2 off
    int scaledEfbCopies = 0;
    // how new shaders are made (Dolphin's Shader Compilation): 0 specialized (the game waits for
    // each), 1 skip drawing (compiled in the background; what needs it is skipped meanwhile),
    // 2 hybrid ubershaders (compiled in the background; drawn with the ubershaders meanwhile),
    // 3 exclusive ubershaders (always them: no compiling while playing, slower on the GPU)
    // Specialized by default on PCs, as Dolphin (GFX_SHADER_COMPILATION_MODE: Synchronous): the
    // packages ship compiled shaders for the states we know, and a PC driver makes a new pipeline
    // quickly. Hybrid on Android (settings version 3): a phone's driver takes 20-110 ms per new
    // pipeline (OnePlus 13), a hitch the player sees, while the ubershaders now run there at full
    // speed for the few frames they stand in (Dec 2026: a first start of Super Mario Sunshine
    // made 146 pipelines, 4.7 s of driver time, all in the background, at 30 FPS)
#ifdef __ANDROID__
    int shaderMode = 2;
#else
    int shaderMode = 0;
#endif
    // which graphics backend draws GameCube / Wii games (gx/gfx.h; Dolphin's Graphics > Backend):
    // "auto" (the first one this computer can use: Direct3D 11 where there is one), "d3d11",
    // "vulkan", "opengl" (the ones the build has: gx/gfx_backend.cpp). One this computer can't
    // use falls back to the next one that it can.
    std::string gfxBackend = "auto";
    bool gpuThread = true;       // GX processing/rendering on its own thread
    // EFB copies also written to RAM (Dolphin's "Store EFB Copies to Texture Only" unticked):
    // 0 auto (as Dolphin's settings run the game), 1 always, 2 never (GPU only)
    int efbCopies = 0;
    bool texturePack = true;     // load Dolphin-format custom textures if present
    std::string texturePackDir;  // empty: <exe>/textures, game/textures, Dolphin's Load/Textures
    // [System]
    int language = 1;                // Wii IPL.LNG: 0 ja, 1 en, 2 de, 3 fr, 4 es, 5 it, 6 nl
    bool pauseOnFocusLoss = false;   // freeze the game while the window is in the background
    // Experimental: the game's code runs only recompiled (cpu.cpp NativeMiss). Its build checks
    // that none of the code is left out (tools/build_game_code.py --native, which reads this
    // from the game's config.ini), and while playing, game code that isn't in the build is
    // noted for the next build (recomp_discovered.txt) and stops the game instead of running
    // in the interpreter. Cheat codes and code mods still run in the interpreter.
    bool fullyNative = false;
    // The game's sound made by its own DSP code, recompiled into the game's code library
    // (audio/dsp_lle/aot, tools/dsp_recomp.py), instead of our high-level versions of Nintendo's
    // sound microcodes: on whenever the game's library has its microcode recompiled (found in
    // main.dol when it is built, or saved while playing: audio/dsp_ucode_store.h). A microcode
    // the library doesn't have yet runs in Dolphin's DSP interpreter and is saved for the next
    // build. Off: our high-level audio, as before (games Dolphin runs with DSP LLE keep it)
    // (Android: off until it has been timed on a phone; the DSP at the instruction level costs
    // more CPU than the high-level sound, Dec 10 2026: Brawl's boot ~25% more on a PC)
#ifdef __ANDROID__
    bool recompiledSound = false;
#else
    bool recompiledSound = true;
#endif
    // Dolphin's Emulation Speed (percent of the console's speed; VSync only at 100%), the speed
    // the Fast Forward hotkey switches to (Dolphin's alternate speed), and its Volume (0-100)
    int emulationSpeed = 100;
    int fastForwardSpeed = 300;
    int volume = 100;
    // every texture the game decodes written as a PNG named as texture packs name them (Dolphin's
    // Dump Textures): <user dir>/dump/textures/<game ID>/
    bool dumpTextures = false;
    // which of the settings changes the file has had (Config_Load's MigrateSettings); not a
    // setting. Files from before it have none (0).
    int settingsVersion = 3;
    bool checkUpdates = true;        // the hub looks for a newer release on GitHub when it starts (ui/updater.h)
    bool gameCovers = true;          // the hub's game list shows box art from art.gametdb.com (ui/covers.h)
    // [Input]
    bool rumble = true;
    bool remoteSpeaker = true;   // play Wii Remote speaker sounds on the PC
    // look for real Wii Remotes in pairing mode every few seconds while a player set to Real
    // Wii Remote has none (Dolphin's "Continuous Scanning", input/wiimote_real.cpp)
    bool wiimoteScan = false;
    // DSU client (input/dsu_client.h), as Dolphin's Alternate Input Sources: listen to these
    // servers ("host:port", ';' between) for motion controllers
    bool dsuEnabled = false;
    std::string dsuServers = "127.0.0.1:26760";
    // what each PC controller (player 1-4) is to the game: 0 auto (a GameCube controller
    // in games that read one, else a Wii Remote + Nunchuk), 1 GameCube controller,
    // 2 Wii Remote + Nunchuk emulated from this controller, 3 a real Wii Remote
    // (input/wiimote_real.cpp), 4 none (the game sees no controller for this player),
    // 5 the real GameCube controller in this port of a GameCube Controller Adapter for Wii U
    // (input/gc_adapter.h; Auto also uses one plugged into the adapter in games played with a
    // GameCube controller).
    // 6 a Game Boy Advance on a link cable: another emulator connected over TCP (hw/si.cpp;
    // Dolphin's "GBA (TCP)"); the player's PC controller then drives nothing in this port.
    // 7 the integrated GBA: a GBA emulated in the program (hw/gba_core.h, Dolphin's "GBA
    // (Integrated)"), played with this player's PC controller (input/gba_mapping.h).
    // One device each, so a controller never counts as two players.
    // This is the GameCube port (as Dolphin's GameCube controller settings); the Wii Remote
    // is wiimoteType below. 2 and 3 are from before the two were apart: read as the Wii
    // Remote's (ParseStream moves them there).
    int controllerType[4] = { 0, 0, 0, 0 };
    // each player's Wii Remote in Wii games (Dolphin's Wii Remote settings, apart from the
    // GameCube ports as there): 0 auto (an emulated Wii Remote + Nunchuk, unless the game is
    // played with a GameCube controller or the player's GameCube port is None), 2 emulated
    // from this player's PC controller, 3 a real Wii Remote, 4 none. GameCube games have no
    // Wii Remotes: a Wii Remote setting never takes a GameCube game's controller away.
    int wiimoteType[4] = { 0, 0, 0, 0 };
    // a mapping profile (Options > Controllers, profiles/<kind>/<name>.ini) each player's
    // GameCube controller / Wii Remote uses in a game instead of the port's own mapping, as
    // Dolphin's per-game controller profiles; set in a game's Properties (empty: none).
    // xboxProfile: the same for the Xbox controllers of Xbox 360 and Xbox games.
    std::string padProfile[4], wiimoteProfile[4], xboxProfile[4];
    // button bindings, action -> controller button name (A, B, X, Y, LB, RB, LT, RT,
    // START, BACK, LS, RS, UP, DOWN, LEFT, RIGHT or NONE); see config.cpp for actions.
    // Wii "-" is the View (Back) button (it opened the settings overlay before the hub took
    // the settings over: ui/hub_game.h).
    std::string bind[12] = { "A", "X", "B", "Y", "RB", "LB", "START", "BACK", "LS", "RS", "RT", "LT" };
    // [Keyboard] keyboard and mouse bindings: the 12 actions above, then HOME, the D-pad
    // and the movement stick (see kKeyActions). Each is a comma-separated list of key
    // names (SPACE, J, LSHIFT, MOUSE1, ...; see input/gamepad.cpp) or NONE.
    std::string keys[21] = { "SPACE", "J, MOUSE1", "K", "L", "LSHIFT, MOUSE2", "Q", "ENTER", "BACKSPACE", "NONE", "NONE",
                             "U", "NONE", "H", "UP", "DOWN", "LEFT", "RIGHT", "W", "S", "A", "D" };
    // [Mods] load order and on/off state by mod folder (mods/mods.h); mods not listed load
    // after these, enabled
    std::vector<ModSetting> mods;
    // [Options] the game options switched on or off (PPCGameOption, gecko.h), by
    // "<game ID>.<option id>"; options not listed keep their default
    std::map<std::string, bool> gameOptions;
    // [Paths]
    std::string dataDir;
    std::string isoPath;
    std::string modsDir;   // empty: mods/ next to the exe or game/mods
    // [GBA]: the integrated GBA (controller type 7; hw/gba_core.h, Dolphin's [GBA] settings): the GBA
    // BIOS (empty: <user>/gba/gba_bios.bin) and the cartridge ROM in each port's GBA (empty: none,
    // the GBA boots to its BIOS and waits for the program the game sends it)
    std::string gbaBios;
    std::string gbaRom[4];
};

extern Config g_config;
// A hidden run (--hidden: the probe after a game's first build, tools/new_game.py): no window
// shown, no sound, nothing but its script's input (no real controllers, Wii Remotes, GameCube
// adapter, GBA links or DSU), and the settings are never written (Config_Load applies this
// over every file it reads)
extern bool g_hiddenRun;

extern const char* const kControllerTypes[8];   // config.ini names of Config::controllerType
extern const char* const kBindActions[12];
extern const char* const kShaderModes[4];   // config.ini shader_mode values
extern const char* const kEfbCopyModes[3];  // config.ini efb_copies values
extern const char* const kKeyActions[21];   // config.ini names of Config::keys

// Loads config.ini (writing the defaults if it does not exist) and remembers its path.
void Config_Load(const std::string& path);
// Writes the current g_config back to config.ini (with comments).
bool Config_Save();
// The settings in use read from their files again (the global ones and the game's own on top,
// when layered) into out, leaving g_config alone: a running game takes over what the hub
// changed (hub_link.h). false when no file is in use.
bool Config_ReadInUse(Config& out);
const std::string& Config_Path();
// Makes another file the settings in use (a hub game's own config.ini, game_folder.h): it is
// loaded from defaults, or, if it doesn't exist yet, created as a copy of the settings in use
void Config_Switch(const std::string& path);
// Sets only the data line (the last game played) of another config file, leaving the
// settings in use as they are
bool Config_SetDataIn(const std::string& path, const std::string& dataDir);

// Settings in layers, as Dolphin's (global settings, then a game's own changes on top): the
// hub's config.ini holds the global settings, and a game's config.ini only the settings that
// differ for that game. Config_UseLayered loads the global file, then the game's on top, and
// from then on Config_Save writes only what differs from the global settings into the game's
// file. A game file from before (a full copy of the settings) is cut down to its differences
// the first time. Config_Switch / Config_Load go back to one plain file.
void Config_UseLayered(const std::string& globalPath, const std::string& gamePath);
bool Config_Layered();
// The global settings while a game's are in use (Config_UseLayered); else the settings in use
const Config& Config_Global();
// Whether the setting at this address of g_config (a bool or int member) differs from the
// global one: set for this game only. False when not layered or not a member of g_config.
bool Config_IsGameOverride(const void* member, size_t size);
// Puts that setting back to the global value (and saves)
void Config_ResetToGlobal(void* member, size_t size);
// The same for a text setting (a button or key binding: a std::string member of g_config)
bool Config_IsGameOverride(const std::string* member);
void Config_ResetToGlobal(std::string* member);
std::string Config_Text(const Config& c);
// Reads config.ini text (Config_Text's format, or any part of it) into c, on top of what c
// holds: the Android app's settings screens change a setting by its config.ini line
void Config_ParseText(const std::string& text, Config& c);
