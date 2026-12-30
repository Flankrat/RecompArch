// SPDX-License-Identifier: GPL-3.0-or-later
// A game the hub plays, talking to it (hub_link.h).
#include "hub_link.h"
#include "config.h"
#include "hub_gone.h"
#include "log.h"
#include "cpu/cpu.h"
#include "family/family_core.h"
#include "family/family_host.h"
#include "family/screens_host.h"
#include "gx/postprocess.h"
#include "gx/video.h"
#include "input/gamepad.h"
#include "input/dsu_client.h"
#include "input/gc_adapter.h"
#include "input/hotkeys.h"
#include "input/mapping.h"
#include "input/pad_ports.h"
#include "input/gc_mapping.h"
#include "input/wii_mapping.h"
#include "input/wiimote_real.h"
#include "input/xbox_mapping.h"
#include "ios/usb/figures.h"
#include "motion/camera_gate.h"
#include "platform/platform.h"
#include "platform/window.h"

#include <atomic>
#include <chrono>
#include <cstring>
#include <format>
#include <mutex>
#include <string>
#include <thread>
#include <utility>

extern int g_shaderMode;                     // gx: how new shaders are made (config.h shaderMode)
extern bool g_asyncShaders;                  // gx: compile shaders in the background
void Renderer_SamplerResetStub();
namespace IOS::HLE
{
void USB_SetPassthroughSettings(const std::string& devices, bool disguisePlayStation);   // ios/usb/usb_compat.cpp
}

namespace
{
// the settings as last read from their files: a reload applies only what changed in them
// (so a key the player pressed in the game, F11, isn't undone by an unrelated change)
Config s_fileConfig;
std::mutex s_lock;
Config s_pendingFrame;            // what the render thread applies (HubLink_OnFrame)
std::atomic<bool> s_framePending{ false };

// The hub changed the settings: take over what changed and can change while playing (the rest
// is for the next start; the hub says so)
void ReloadConfig()
{
    Config n;
    if (!Config_ReadInUse(n)) return;
    Config& o = s_fileConfig;
    Config& c = g_config;
    bool frame = false;
    if (n.fullscreen != o.fullscreen) { c.fullscreen = n.fullscreen; Video_SetFullscreen(c.fullscreen); }
    if (n.windowWidth != o.windowWidth || n.windowHeight != o.windowHeight)
    {
        c.windowWidth = n.windowWidth;
        c.windowHeight = n.windowHeight;
        Video_SetWindowSize(c.windowWidth, c.windowHeight);
    }
    if (n.vsync != o.vsync || n.anisotropy != o.anisotropy || n.shaderMode != o.shaderMode || n.aspectRatio != o.aspectRatio ||
        n.customAspectW != o.customAspectW || n.customAspectH != o.customAspectH || n.autoAdjustWindow != o.autoAdjustWindow ||
        n.showFps != o.showFps || n.showGxStats != o.showGxStats || n.cropCustom != o.cropCustom || memcmp(n.crop, o.crop, sizeof(n.crop)) ||
        n.internalScale != o.internalScale || n.texturePack != o.texturePack || n.texturePackDir != o.texturePackDir ||
        n.textureFilter != o.textureFilter || n.disableFog != o.disableFog || n.arbitraryMipmaps != o.arbitraryMipmaps ||
        n.scaledEfbCopies != o.scaledEfbCopies || n.widescreenHack != o.widescreenHack ||
        n.postProcessingShader != o.postProcessingShader || n.correctColorSpace != o.correctColorSpace ||
        n.gameColorSpace != o.gameColorSpace || n.correctGamma != o.correctGamma || n.gameGamma != o.gameGamma ||
        n.sdrDisplayGammaSRGB != o.sdrDisplayGammaSRGB || n.sdrDisplayCustomGamma != o.sdrDisplayCustomGamma)
        frame = true;
    // (the hub may have saved a shader's options too: postprocess.ini, read again next frame)
    PostProcess_OptionsChanged();
    if (n.keepOnTop != o.keepOnTop || n.mouseCursor != o.mouseCursor)
    {
        c.keepOnTop = n.keepOnTop;
        c.mouseCursor = n.mouseCursor;
        Window_ApplyDisplay();
    }
    c.rumble = n.rumble;
    c.rumbleStrength = n.rumbleStrength;
    c.remoteSpeaker = n.remoteSpeaker;
    // the console families' own rows (config.h familySettings): the family takes what it can
    // while playing in its apply_settings (Command below), the rest at the next start
    FamilyHost_TakeFamilySettings(n.familySettings);   // (under the lock RaHost.setting reads them with)
    c.xboxScale = n.xboxScale;
    for (int i = 0; i < 4; i++) Mapping_SetGameProfile(XboxPad_Kind(), i, n.xboxProfile[i]);
    c.pauseOnFocusLoss = n.pauseOnFocusLoss;
    c.wiimoteScan = n.wiimoteScan;
    // the emulated USB devices: plugged in or out at once (ios/usb/usb_scanner.h polls these)
    c.usbSkylanderPortal = n.usbSkylanderPortal;
    c.usbInfinityBase = n.usbInfinityBase;
    c.usbWiiSpeak = n.usbWiiSpeak;
    c.wiiSpeakMuted = n.wiiSpeakMuted;
    c.wiiSpeakVolume = n.wiiSpeakVolume;
    // the passthrough devices: the scan thread picks the list up at its next look
    IOS::HLE::USB_SetPassthroughSettings(n.usbPassthroughDevices, n.usbDisguisePlayStation);   // (under the USB code's lock)
    for (int i = 0; i < 4; i++)
    {
        c.usbLogitechMic[i] = n.usbLogitechMic[i];
        c.logitechMicMuted[i] = n.logitechMicMuted[i];
        c.logitechMicVolume[i] = n.logitechMicVolume[i];
    }
    // speed, volume, texture dumping: at once (Hotkeys_ApplySettings; its VSync too)
    c.emulationSpeed = n.emulationSpeed;
    c.fastForwardSpeed = n.fastForwardSpeed;
    c.volume = n.volume;
    c.dumpTextures = n.dumpTextures;
    // a Kinect game's body (webcam or controls): the motion service takes it at once
    // (FamilyHost_SettingsChanged, after this; Controller closes the camera)
    c.bodyInput = n.bodyInput;
    c.cameraDevice = n.cameraDevice;
    c.cameraMirror = n.cameraMirror;
    Hotkeys_ApplySettings();
    DsuClient_Configure(n.dsuEnabled, n.dsuServers);   // (it keeps its own copy)
    for (int i = 0; i < 4; i++)
    {
        c.controllerType[i] = n.controllerType[i];
        c.wiimoteType[i] = n.wiimoteType[i];
        Mapping_SetGameProfile(GcPad_Kind(), i, n.padProfile[i]);
        Mapping_SetGameProfile(Wiimote_Kind(), i, n.wiimoteProfile[i]);
    }
    // a GameCube/Wii game whose ports were all set away from the adapter at its start and now
    // has one on Auto or the adapter: the adapter is opened now (any other family: still never)
    if (!g_hiddenRun)
        if (const RaFamily* f = Family_Active(); f && GcAdapter_WantedFor(f->id, c.controllerType))
            GcAdapter_StartFor(f->id, c.controllerType);
    bool binds = false;
    for (int i = 0; i < 12; i++) binds |= c.bind[i] != n.bind[i];
    for (int i = 0; i < 21; i++) binds |= c.keys[i] != n.keys[i];
    if (binds)
    {
        // (under the input thread's lock, which then reads them again)
        Gamepad_SetBindings(n.bind, n.keys);
    }
    if (frame)
    {
        std::lock_guard g(s_lock);
        s_pendingFrame = n;
        s_framePending = true;
    }
    o = n;
    LOG_INFO("hub: settings reloaded");
}

// one hub command (the hub's pipe, or the Android app's game menu)
void Command(const std::string& cmd)
{
    // (the family saves on its own thread now, and nothing else may ask it for anything)
    if (FamilyHost_Ending())
    {
        LOG_INFO("hub: {} (too late: the game ends)", Figures_ForLog(cmd));
        return;
    }
    LOG_INFO("hub: {}", Figures_ForLog(cmd));
    // pause, resume, stop and reload-config go to the console family playing the game
    // (family/family_core.h; GameCube/Wii's holds its game thread as before)
    if (cmd == "pause") Family_Pause(true);
    else if (cmd == "resume") Family_Pause(false);
    else if (cmd == "toggle-pause") Family_TogglePause();
    else if (cmd == "swap-screens") ScreensHost_Swap();   // (the Android app's game menu)
    // back to power-on without a new process, where the family can (the hub sends it only
    // after "@@hub reset-in-place 1", below); if it can't after all, the hub restarts the game
    else if (cmd == "reset")
    {
        if (!Family_Reset()) Platform_ParentSend("@@hub reset-failed");
    }
    else if (cmd == "stop")
    {
        // (the family saves what it must, then the process ends; this thread goes on and tells the hub
        // that it is ending, or the hub would take it for stuck)
        FamilyHost_EndGame();
    }
    else if (cmd == "fullscreen")
    {
        Video_ToggleFullscreen();   // (decided on the window's thread)
    }
    else if (cmd == "screenshot") Hotkeys_RequestScreenshot();
    else if (cmd == "fifo-record") Hotkeys_ToggleFifoRecording();
    else if (cmd == "toggle-fast-forward") Hotkeys_ToggleFastForward();
    else if (cmd == "frame-advance") Hotkeys_FrameAdvance();
    else if (cmd == "reload-config")
    {
        ReloadConfig();   // (the host's own settings: window, picture, sound, controllers)
        FamilyHost_SettingsChanged();
        Family_ApplySettings();
    }
    else if (cmd == "reload-controllers") Mapping_ReloadAll();
    // the hub's "Camera on" badge / button / hotkey: the camera closes at once, the game goes on
    // with the controls (until the game starts again or the setting is picked again)
    else if (cmd == "camera-off") motion::CameraGate::TurnOff();
    else if (cmd.rfind("wiimote-scan ", 0) == 0) WiimoteReal_Scan(cmd.back() == '1');
    else if (cmd.rfind("fullscreen-is ", 0) == 0) g_config.fullscreen = cmd.back() == '1';
    else Figures_Command(cmd);   // (figures put on the emulated portal / base: ios/usb/figures.h)
}

void Thread()
{
    using namespace std::chrono;
    auto nextState = steady_clock::now(), nextRemotes = steady_clock::now();
    std::string lastScan, lastPads, lastRemotes;
    bool toldReset = false, toldEnding = false;
    uint32_t cameraGen = 0;
    for (;;)
    {
        for (const std::string& cmd : Platform_ParentLines()) Command(cmd);
        // the hub is gone without a "stop" (it crashed or was ended from outside): nobody shows this
        // game or can stop it any more, so it saves and ends, as at Stop (if this thread hangs: hub_gone.h)
        if (Platform_ParentGone() && !FamilyHost_Ending())
        {
            LOG_WARN("hub: the hub has gone; the game saves and ends");
            FamilyHost_EndGame();
        }
        auto now = steady_clock::now();
        // which port each controller has, for the hub to have the same: at once on a change, and again now
        // and then, as the hub may have seen another one come and go meanwhile (not before those the hub
        // knew were looked for: input/pad_ports.h)
        const auto tellPorts = [&](const char* what, const PadPorts& ports, std::string& last) {
            if (!ports.Settled()) return;
            const std::string text = ports.Text();
            if (text.empty() || (text == last && now < nextRemotes)) return;
            last = text;
            Platform_ParentSend(std::format("@@hub {} {}", what, text));
        };
        tellPorts("pads", g_padPorts, lastPads);
        tellPorts("remotes", g_remotePorts, lastRemotes);
        if (FamilyHost_Ending() && !std::exchange(toldEnding, true)) nextState = now;   // (at once)
        if (now >= nextState)
        {
            nextState = now + milliseconds(500);
            // the playing family resets in place (family.h RaFamily.reset): said once, so the
            // hub's Reset sends "reset" instead of starting a new process
            if (!toldReset && Family_Active() && Family_Active()->reset)
            {
                Platform_ParentSend("@@hub reset-in-place 1");
                toldReset = true;
            }
            Platform_ParentSend(std::string("@@hub state ") + (toldEnding ? "ending" : Family_Paused() ? "paused" : "running"));
            // the camera's state for the hub's "Camera on" indicator: on each change, and again
            // every half second while it is on (a hub that missed a line still shows it)
            const uint32_t gen = motion::CameraGate::Generation();
            if (gen != cameraGen || motion::CameraGate::IsOn())
            {
                cameraGen = gen;
                Platform_ParentSend(motion::CameraGate::IsOn() ? "@@hub camera 1 " + motion::CameraGate::OnName() : std::string("@@hub camera 0"));
            }
            std::string scan = WiimoteReal_ScanMessage();
            if (scan != lastScan)
            {
                lastScan = scan;
                Platform_ParentSend("@@hub scan " + scan);
            }
        }
        if (now >= nextRemotes)
        {
            nextRemotes = now + seconds(2);
            for (int c = 0; c < 4; c++)
                if (Gamepad_Type(c) == PadType::RealWiiRemote)
                    Platform_ParentSend(std::format("@@hub wiimote {} {} {}", c, WiimoteReal_Battery(c), (int)WiimoteReal_Extension(c)));
            // the GameCube adapter: open or not, and its ports with a controller
            int ports = 0;
            for (int p = 0; p < 4; p++) ports |= GcAdapter_PortConnected(p) ? 1 << p : 0;
            Platform_ParentSend(std::format("@@hub gcadapter {} {}", GcAdapter_Open() ? 1 : 0, ports));
        }
        std::this_thread::sleep_for(milliseconds(30));
    }
}
}   // namespace

static std::atomic<bool> s_started{ false };
void HubLink_Ended(bool stopped)
{
    if (s_started) Platform_ParentSend(stopped ? "@@hub state ended" : "@@hub state gave-up");
}

bool HubLink_AskRestart()
{
    if (s_started) Platform_ParentSend("@@hub reset-failed");
    return s_started;
}

void HubLink_Start()
{
    s_started = true;
    HubLink_Init();
    HubGone_Watch();
    LOG_INFO("hub: playing for the hub (commands on the input)");
    std::thread(Thread).detach();
}

void HubLink_Init()
{
    if (!Config_ReadInUse(s_fileConfig)) s_fileConfig = g_config;
}

void HubLink_Command(const std::string& cmd) { Command(cmd); }

void HubLink_OnFrame()
{
    if (!s_framePending.exchange(false)) return;
    Config n;
    {
        std::lock_guard g(s_lock);
        n = s_pendingFrame;
    }
    // (as the settings window applied them, on this thread: the samplers are the renderer's)
    g_config.vsync = n.vsync;
    g_config.anisotropy = n.anisotropy;
    g_config.textureFilter = n.textureFilter;   // (read by every draw's samplers and shader key)
    g_config.disableFog = n.disableFog;
    g_config.arbitraryMipmaps = n.arbitraryMipmaps;   // (samplers: the next draw)
    g_config.scaledEfbCopies = n.scaledEfbCopies;     // (the next EFB copy)
    g_config.widescreenHack = n.widescreenHack;       // (Video_TakeDisplaySettings below)
    // (the post-processing: gx/postprocess.cpp reads them as each frame is shown, on this thread)
    g_config.postProcessingShader = n.postProcessingShader;
    g_config.correctColorSpace = n.correctColorSpace;
    g_config.gameColorSpace = n.gameColorSpace;
    g_config.correctGamma = n.correctGamma;
    g_config.gameGamma = n.gameGamma;
    g_config.sdrDisplayGammaSRGB = n.sdrDisplayGammaSRGB;
    g_config.sdrDisplayCustomGamma = n.sdrDisplayCustomGamma;
    g_config.shaderMode = n.shaderMode;
    g_config.aspectRatio = n.aspectRatio;
    g_config.customAspectW = n.customAspectW;
    g_config.customAspectH = n.customAspectH;
    g_config.autoAdjustWindow = n.autoAdjustWindow;
    g_config.showFps = n.showFps;
    g_config.showGxStats = n.showGxStats;
    g_config.cropCustom = n.cropCustom;
    memcpy(g_config.crop, n.crop, sizeof(n.crop));
    g_videoConfig.vsync = n.vsync && Timebase_Speed() == 100;   // (VSync at 100% speed only: Hotkeys_ApplySettings)
    // (the picture's shape, crop, window size and frame rate: Video_Present reads them on
    // this thread; the widescreen setting stays as the game started, it needs a restart)
    bool wide = g_videoConfig.widescreen;
    Video_TakeDisplaySettings(g_config);
    g_videoConfig.widescreen = wide;
    g_shaderMode = n.shaderMode;
    g_asyncShaders = n.shaderMode != 0;
    // internal resolution and texture packs: the renderer applies them right after this
    // (gx/renderer.cpp ApplyLiveSettings), between two frames
    g_config.internalScale = n.internalScale;
    g_videoConfig.internalScale = n.internalScale;
    g_config.texturePack = n.texturePack;
    g_config.texturePackDir = n.texturePackDir;
    Renderer_SamplerResetStub();
}
