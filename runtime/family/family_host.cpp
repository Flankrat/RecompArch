// SPDX-License-Identifier: GPL-3.0-or-later
// The hub child's services for console families (family_host.h). Each RaHost function below
// is a thin door into code the GameCube/Wii games already use: the log (log.h), the game's
// folder (game_folder.h), the settings in use (config.h), the sound output (audio/audio_out.h),
// the Xbox controller mappings (input/xbox_mapping.h), the overlay's notices (notices.h).
// gc_wii itself doesn't need these doors (it is the same code); they are here, working, for the
// families that come next, and recomparch_family_test checks the parts that need no window.
#include "family/family_host.h"
#include "family/compositor.h"
#include "family/family_core.h"
#include "family/family_library.h"
#include "family/family_settings.h"
#include "family/gc_wii_family.h"
#include "family/screens_host.h"
#ifndef __ANDROID__
#include "gameboy/gb_family.h"
#include "gameboy/gba_family.h"
#include "retro_mesen/nes_family.h"
#include "retro_mesen/snes_family.h"
#include "retro_sega/md_family.h"
#include "retro_vb/vb_family.h"
#include "ps1/ps1_family.h"
#include "nds/nds_family.h"
#endif
#include "audio/audio_out.h"
#include "config.h"
#include "game_folder.h"
#include "hub_gone.h"
#include "hub_link.h"
#include "log.h"
#include "notices.h"
#include "input/gamepad.h"
#include "input/hotkeys.h"
#include "save_backup.h"
#include "save_guard.h"
#include "input/mapping.h"
#include "input/test_pad.h"
#include "input/xbox_mapping.h"
#include "install/player_bios.h"
#include "install/rom_games.h"
#include "motion/camera_gate.h"
#include "motion/camera_player.h"
#include "motion/motion_service.h"
#ifdef RECOMP_HAS_POSE
#include "motion/pose_onnx.h"
#endif
#ifdef __ANDROID__
#include "platform/android/android.h"
#endif
#include "platform/input.h"
#include "platform/platform.h"
#include "platform/window.h"
#include "version.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <map>
#include <mutex>
#include <set>
#include <string>
#include <thread>
#include <vector>

#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include "platform/quiet_load.h"
#else
#include <dlfcn.h>
#endif

namespace fs = std::filesystem;

// ---- the rest of the runtime (no header of their own here)
void Crash_Init();                                         // platform/*/crash.cpp
void AudioOut_Init();                                      // platform/*/audio_out.cpp
extern bool g_audioMute;                                   // --mute, --hidden, RECOMP_MUTE=1
extern int g_audioPeak, g_audioUnderruns, g_audioDrops, g_audioRepeats;   // the status line's sound part
extern uint64_t g_audioFrames;

namespace
{
fs::path s_gameFolder;   // FamilyHost_SetGameFolder (empty: GameFolder_Current)
std::atomic<bool> s_libraryFamily{ false };   // FamilyHost_LoadLibrary gave a family (FamilyHost_LibraryFamily)

fs::path GameDir() { return s_gameFolder.empty() ? GameFolder_Current() : s_gameFolder; }

int Path(const RaHost*, RaPathKind kind, char* out, size_t outSize)
{
    if (!out || !outSize) return RA_ERR_ARGS;
    fs::path p;
    switch (kind)
    {
    case RA_PATH_GAME: p = GameDir(); break;
    case RA_PATH_SAVES: p = GameDir() / "saves"; break;
    case RA_PATH_CACHE: p = GameDir() / "cache"; break;
    case RA_PATH_LOGS:
    {
        // where the game's log is: a library family's game moves it into its game's folder
        // (main.cpp), so runs of different hubs or games never write the same files
        const std::string log = Log_Path();
        p = log.empty() ? Platform_UserDir() : fs::path(log).parent_path();   // (Log_Open's narrow path)
        break;
    }
    case RA_PATH_SCREENSHOTS: p = GameDir() / "screenshots"; break;   // (as input/hotkeys.cpp)
#ifndef __ANDROID__   // (the app has no console that asks for it, nor player_bios.cpp)
    case RA_PATH_SYSTEM_CARD: p = SystemCard_Path(); break;
#endif
    default: return RA_ERR_ARGS;
    }
    std::error_code ec;
    if (kind != RA_PATH_SYSTEM_CARD) fs::create_directories(p, ec);
    if (kind == RA_PATH_SYSTEM_CARD ? !fs::is_regular_file(p, ec) : !fs::is_directory(p, ec)) return RA_ERR_FAILED;
    const std::u8string text = p.u8string();
    if (text.size() + 1 > outSize) return RA_ERR_ARGS;
    std::memcpy(out, text.data(), text.size());
    out[text.size()] = '\0';
    return RA_OK;
}

// The texts setting() handed out, by key (family.h: valid until the next apply_settings). The texts
// themselves are kept for good, each different one once: new settings come on the hub's thread, and the
// game's own thread may still be reading a text it asked for just before.
std::mutex s_settingsLock;
std::set<std::string> s_settingWords;
std::map<std::string, const char*> s_settingTexts;

// The value of a shared setting as config.ini writes it ("key = value" in Config_Text), on/off
// as 1/0. False: no such key.
bool SharedSetting(const std::string& key, std::string& value)
{
    const std::string text = Config_Text(g_config);
    size_t at = 0;
    while (at < text.size())
    {
        size_t end = text.find('\n', at);
        if (end == std::string::npos) end = text.size();
        const std::string line = text.substr(at, end - at);
        at = end + 1;
        const size_t eq = line.find(" = ");
        if (eq == std::string::npos || line.compare(0, eq, key) != 0 || eq != key.size()) continue;
        value = line.substr(eq + 3);
        if (value == "true") value = "1";
        else if (value == "false") value = "0";
        return true;
    }
    return false;
}

// A family row's value ("<id>.<key>"): the one in the settings in use (the hub's, with the
// game's own on top: config.h Config_Family), for every row the hub knows
// (family/family_settings.h); a row only the family's own table has gives its default
bool FamilySetting(const std::string& key, std::string& value)
{
    const size_t dot = key.find('.');
    if (dot == std::string::npos) return false;
    if (FamilySettings_Row(key))
    {
        value = Config_Family(g_config, key);
        return true;
    }
    size_t count = 0;
    const RaFamily* const* list = FamilyHost_List(count);
    // (the compiled-in families, and the one playing: it may come from a library)
    for (size_t i = 0; i <= count; i++)
    {
        const RaFamily* f = i < count ? list[i] : Family_Active();
        if (!f) continue;
        if (key.compare(0, dot, f->id) != 0 || std::strlen(f->id) != dot) continue;
        for (uint32_t s = 0; s < f->setting_count; s++)
            if (key.compare(dot + 1, std::string::npos, f->settings[s].key) == 0)
            {
                value = f->settings[s].def;
                return true;
            }
    }
    return false;
}

const char* Setting(const RaHost*, const char* key)
{
    if (!key || !*key) return nullptr;
    std::lock_guard g(s_settingsLock);
    if (auto it = s_settingTexts.find(key); it != s_settingTexts.end()) return it->second;
    std::string value;
    // (the host's own facts, family.h: "adapter_luid", the compositor's graphics card)
    if (std::strcmp(key, "adapter_luid") == 0)
    {
        uint8_t luid[8];
        if (!Compositor_AdapterLuid(luid)) return nullptr;
        char hex[17] = {};
        for (int i = 0; i < 8; i++) std::snprintf(hex + 2 * i, 3, "%02x", luid[i]);
        value = hex;
    }
    else if (!FamilySetting(key, value) && !SharedSetting(key, value))
        return nullptr;
    return s_settingTexts[key] = s_settingWords.insert(std::move(value)).first->c_str();
}

// (the compositor, family/compositor.h: CPU and Direct3D 11 frames now; the other GPU kinds in
// batches 7 / 7b)
std::atomic<float> s_pictureShape{ 0 };   // the last frame's width / height on the screen, for Pointer(); 0: none shown yet
int Present(const RaHost*, const RaFrame* frame)
{
    const int result = Compositor_Present(frame);
    if (result == RA_OK && frame->height) s_pictureShape = frame->aspect > 0 ? frame->aspect : (float)frame->width / (float)frame->height;
    return result;
}

// (revision 4: the compositor makes a family's frame images; Android only, compositor.h)
int FrameTargets(const RaHost*, const RaFrameTargetRequest* request, RaFrameTargets* out)
{
    if (!request || !out || request->struct_size < sizeof(RaFrameTargetRequest) || out->struct_size < sizeof(RaFrameTargets))
        return RA_ERR_ARGS;
    return Compositor_FrameTargets(request, out);
}

int FrameTarget(const RaHost*, RaFrameTarget* out)
{
    if (!out || out->struct_size < sizeof(RaFrameTarget)) return RA_ERR_ARGS;
    int w = 0, h = 0;
    Window_ClientSize(w, h);   // (inside the hub: the game area, from the embed block)
    out->width = (uint32_t)std::max(w, 0);
    out->height = (uint32_t)std::max(h, 0);
    out->focused = Window_Focused() ? 1 : 0;
    out->vsync = g_config.vsync ? 1 : 0;
    out->refresh_mhz = 0;   // (not known to the host yet)
    return RA_OK;
}

int16_t ToS16(float v) { return (int16_t)std::lround(std::clamp(v, -1.0f, 1.0f) * 32767.0f); }

// One channel of frame f as a float, -1..1
float Sample(const RaAudioBlock& b, uint32_t frame, uint32_t channel)
{
    const size_t i = (size_t)frame * b.channels + channel;
    if (b.format == RA_SAMPLES_S16) return ((const int16_t*)b.samples)[i] / 32768.0f;
    return ((const float*)b.samples)[i];
}

int AudioPush(const RaHost*, const RaAudioBlock* b)
{
    if (!b || !b->samples || !b->rate || (b->format != RA_SAMPLES_S16 && b->format != RA_SAMPLES_F32) ||
        (b->channels != 1 && b->channels != 2 && b->channels != 6))
        return RA_ERR_ARGS;
    // Down to stereo 16-bit, the output's format. 5.1: centre and surrounds folded into left
    // and right at -3 dB (0.707), the bass channel left out, as a TV with two speakers does.
    std::vector<int16_t> lr((size_t)b->frames * 2);
    for (uint32_t f = 0; f < b->frames; f++)
    {
        float l, r;
        if (b->channels == 1) l = r = Sample(*b, f, 0);
        else if (b->channels == 2) l = Sample(*b, f, 0), r = Sample(*b, f, 1);
        else
        {
            const float c = Sample(*b, f, 2) * 0.707f;
            l = Sample(*b, f, 0) + c + Sample(*b, f, 4) * 0.707f;
            r = Sample(*b, f, 1) + c + Sample(*b, f, 5) * 0.707f;
        }
        lr[(size_t)f * 2] = ToS16(l);
        lr[(size_t)f * 2 + 1] = ToS16(r);
    }
    // The level is measured before the volume and mute, also with no device open (a muted run
    // opens none), so the status line's "peak" shows the real sound (audio/audio_family.cpp)
    AudioOut_PushFamily(lr.data(), b->frames, b->rate);
    return RA_OK;
}

int Pad(const RaHost*, uint32_t port, RaPad* out)
{
    if (port >= 4 || !out || out->struct_size < sizeof(RaPad)) return RA_ERR_ARGS;
    // which mapping the port reads, said in the log whenever it changes (a game's controller
    // profile from the hub's settings: config.h xboxProfile, set again on reload-config)
    {
        static std::mutex lock;
        static std::string seen[4];
        const std::string profile = Mapping_GameProfile(XboxPad_Kind(), (int)port);
        std::lock_guard g(lock);
        if (profile != seen[port])
        {
            seen[port] = profile;
            LOG_INFO("pad: port {} reads {}", port + 1, profile.empty() ? std::string("its own mapping") : "the profile '" + profile + "'");
        }
    }
    // (test runs: a scripted or fixed pad instead of the controllers, input/test_pad.h)
    XboxPadState s;
    if (!TestPad_Read((int)port, s)) s = XboxMapping_Read((int)port);
    out->connected = s.connected ? 1 : 0;
    out->buttons = s.buttons;
    out->lt = s.lt, out->rt = s.rt;
    out->lx = s.lx, out->ly = s.ly, out->rx = s.rx, out->ry = s.ry;
    return RA_OK;
}

int Rumble(const RaHost*, uint32_t port, uint16_t low, uint16_t high)
{
    if (port >= 4) return RA_ERR_ARGS;
    // (a fixed test pad has no motors: the rumble is logged instead, input/test_pad.h)
    if (TestPad_Fixed())
    {
        static uint16_t last[4][2] = {};
        if (last[port][0] != low || last[port][1] != high) LOG_INFO("test pad: port {} rumble {} {}", port + 1, low, high);
        last[port][0] = low, last[port][1] = high;
        return RA_OK;
    }
    XboxMapping_Rumble((int)port, low, high);
    return RA_OK;
}

// The mouse over the game (Windows, Linux: the cursor in the game area; its buttons count while the game has the
// keyboard) or a finger on it (Android: there only while it is down) on a picture of this shape: x, y 0..1 across
// it, y down. False: not on the picture
bool PicturePointer(float aspect, float& x, float& y, uint32_t& buttons)
{
    int sx = 0, sy = 0, aw = 0, ah = 0;
    float u = 0, v = 0;
    buttons = 0;
    if (!Window_Cursor(sx, sy) || !Window_CursorInClient(sx, sy, u, v)) return false;
    Window_ClientSize(aw, ah);
    // (the cursor is a whole pixel: its middle, not its corner, or half of them would point one dot too far up or left)
    if (aw > 0 && ah > 0) u += 0.5f / (float)aw, v += 0.5f / (float)ah;
#if defined(__ANDROID__)
    buttons = 1;
#else
    if (Window_Focused()) buttons = (Key_Down(VK_LBUTTON) ? 1 : 0) | (Key_Down(VK_RBUTTON) ? 2 : 0) | (Key_Down(VK_MBUTTON) ? 4 : 0);
#endif
    return Family_PicturePoint(u, v, aw, ah, aspect, x, y);
}

// Player 1's only: there is one mouse
int Pointer(const RaHost*, uint32_t port, RaPointer* out)
{
    if (port >= 4 || !out || out->struct_size < sizeof(RaPointer)) return RA_ERR_ARGS;
    const uint32_t size = out->struct_size;
    *out = {};
    out->struct_size = size;
    float x = 0, y = 0;
    uint32_t buttons = 0;
    // (test runs: a scripted pointer instead of the mouse, input/test_pad.h)
    if (port != 0 || !(TestPointer_Scripted() ? TestPointer_Read(x, y, buttons) : PicturePointer(s_pictureShape, x, y, buttons))) return RA_OK;
    out->valid = 1;
    out->x = x * 2 - 1;
    out->y = 1 - y * 2;
    out->buttons = buttons;
    return RA_OK;
}
float Action(const RaHost*, const char*) { return 0.0f; }                         // [later: batch 9]

// ---- motion (revision 2): Kinect input made from the controls (runtime/motion) ----
// Made on the first motion_tick, so nothing runs for a game that isn't a Kinect game. The pads
// are the same mapped pads as pad() (so the test pads of RECOMP_BRIDGE_SCRIPT drive it too).
std::mutex s_motionLock;
motion::MotionService* s_motion = nullptr;   // (lives until the process ends, like the host)

motion::MotionService* MotionStarted() { std::lock_guard g(s_motionLock); return s_motion; }

// ---- the body's source (batch 14): the game's [Input] body_input. Controller (the default):
// nothing camera-related runs at all. Webcam: a camera player (camera, then the pose model, on
// its own thread) for player 1; the camera rules are motion/camera_gate.h's. Kinect (batch 13):
// "kinect1" / "kinect2", below.
std::recursive_mutex s_bodyLock;   // (the settings reload, the game's first tick and the off switch)
std::shared_ptr<motion::CameraPlayer> s_camera;
std::string s_bodySource;   // what s_camera was started for: "mode|device|mirror"

void StopCamera(motion::MotionService& m)
{
    std::lock_guard g(s_bodyLock);
    m.SetCamera(nullptr);
    if (s_camera)
    {
        s_camera->Stop();   // (the camera closes before this returns: the light goes off)
        s_camera.reset();
        LOG_INFO("motion: the webcam is off; player 1's body comes from the controls");
    }
}

// ---- a real Kinect (batch 13): "kinect1" (Xbox 360 sensor, libfreenect) / "kinect2" (Xbox One
// sensor, libfreenect2), both players' bodies and the depth picture from the sensor
// (motion/sensor_kinect.h). The driver library is loaded, and USB devices listed, only here,
// after the player picked a Kinect; the sensor opens on a thread of its own (a USB device takes a
// moment) while the game plays on from the controls. Never freed at exit (the process's end
// closes the USB device; a library's threads must not be joined from a static destructor).
std::shared_ptr<motion::KinectSensor>* s_sensor = new std::shared_ptr<motion::KinectSensor>();
uint32_t s_sensorGeneration = 0;   // bumped by every stop: an open that finishes late is dropped

void StopSensor(motion::MotionService& m)
{
    std::shared_ptr<motion::KinectSensor> sensor;
    {
        std::lock_guard g(s_bodyLock);
        s_sensorGeneration++;
        m.SetSensor(nullptr);
        sensor.swap(*s_sensor);
    }
    if (!sensor) return;
    const std::string model = sensor->Model();
    sensor.reset();   // the last reference: the worker stops, the cameras close (~KinectSensor)
    motion::CameraGate::Closed();
    LOG_INFO("motion: the {} is off; the bodies come from the controls", model);
}

void StartSensor(motion::MotionService& m, uint32_t model)
{
    const uint32_t generation = s_sensorGeneration;
    motion::CameraGate::Note(motion::CameraStep::list_devices);
    motion::CameraGate::Note(motion::CameraStep::open_device);
    LOG_INFO("motion: {} chosen for this game: opening it (open driver; no picture is kept or sent)",
             model == RK_MODEL_V2 ? "Kinect v2" : "Kinect v1");
    std::thread([&m, model, generation] {
        std::string why;
        std::shared_ptr<motion::KinectSensor> sensor(motion::KinectSensor::Open(model, why).release());
        std::lock_guard g(s_bodyLock);
        if (!sensor)
        {
            LOG_WARN("motion: the Kinect did not open ({}); the controls play", why);
            Notice_Post(NoticeKind::Warning, "Kinect", "The Kinect did not open (" + why + "). The controller plays.");
            return;
        }
        if (generation != s_sensorGeneration) return;   // (turned off while it opened: dropped here, which closes it)
        *s_sensor = sensor;
        m.SetSensor(sensor);
        motion::CameraGate::Opened(std::string(sensor->Model()) + (sensor->HasPose() ? "" : ", no pose model"));
        if (!sensor->HasPose())
            LOG_WARN("motion: {}: no skeleton ({}): the game gets the depth picture with nobody in it", sensor->Model(), why);
        LOG_INFO("motion: camera on: {} (skeleton {}; at most 2 players)", sensor->Model(),
                 sensor->HasPose() ? "from the pose model" : "none");
    }).detach();
}

// The sensor stopped by itself (unplugged): back to the controls (checked once a second at most)
void CheckSensor(motion::MotionService& m)
{
    static auto last = std::chrono::steady_clock::now();
    const auto now = std::chrono::steady_clock::now();
    if (now - last < std::chrono::seconds(1)) return;
    last = now;
    std::shared_ptr<motion::KinectSensor> sensor;
    {
        std::lock_guard g(s_bodyLock);
        sensor = *s_sensor;
    }
    if (!sensor) return;
    const std::string failure = sensor->Failure();
    if (failure.empty()) return;
    LOG_WARN("motion: {}: {}; the controls play", sensor->Model(), failure);
    Notice_Post(NoticeKind::Warning, "Kinect", sensor->Model() + std::string(": ") + failure + ". The controller plays.");
    sensor.reset();
    StopSensor(m);
}

void StartBodySource(motion::MotionService& m)
{
    std::lock_guard g(s_bodyLock);
    const Config& c = g_config;
    const std::string want = c.bodyInput + "|" + c.cameraDevice + "|" + (c.cameraMirror ? "1" : "0");
    if (want == s_bodySource) return;
    s_bodySource = want;
    StopCamera(m);
    StopSensor(m);
    const uint32_t kinect = motion::KinectModelForSetting(c.bodyInput);
    if (!motion::BodyInputUsesWebcam(c.bodyInput) && !kinect) return;   // (Controller: nothing more)
    motion::CameraGate::SetLogSink([](const char* line) { LOG_INFO("{}", line); });   // (the camera code's lines into the log)
#ifdef RECOMP_HAS_POSE
#ifdef __ANDROID__
    motion::SetPoseFolder(Android_AppDir() / "pose");   // (the app copies the models there from its APK)
#else
    motion::SetPoseFolder(Platform_ExeDir() / "pose");
#endif
#endif
    if (kinect)
    {
        StartSensor(m, kinect);
        // the hub's "Camera on" badge, button and hotkey ("camera-off", hub_link.cpp): off at once
        motion::CameraGate::SetOffHandler([&m] {
            StopSensor(m);
            Notice_Post(NoticeKind::Info, "Camera off", "The Kinect is off for this game session; the controls play.");
        });
        return;
    }
    motion::CameraPlayer::Options o;
    o.device = c.cameraDevice;
    o.mirrored = c.cameraMirror;
    // test runs with no camera: a recorded picture stands in for it (never a device)
    if (const char* pic = std::getenv("RECOMP_CAMERA_TEST_PICTURE"); pic && *pic)
    {
        const std::string path = pic;
        o.openCapture = [path](std::string& why) { return motion::OpenRecordedPicture(path, why); };
        LOG_INFO("motion: RECOMP_CAMERA_TEST_PICTURE: the recorded picture {} stands in for the camera", path);
    }
    s_camera = motion::StartCameraFor(c.bodyInput, o);
    m.SetCamera(s_camera);
    // the hub's "Camera on" badge, button and hotkey ("camera-off", hub_link.cpp): off at once
    motion::CameraGate::SetOffHandler([&m] {
        StopCamera(m);
        Notice_Post(NoticeKind::Info, "Camera off", "The webcam is off for this game session; the controls play player 1.");
    });
    // (not its name, often "<somebody>'s phone": the log goes into crash reports)
    LOG_INFO("motion: webcam body tracking for player 1 ({} camera{}); opening the camera and the pose model",
             c.cameraDevice.empty() ? "the first" : "the chosen", c.cameraMirror ? ", mirrored" : "");
}

motion::MotionService& MotionStart()
{
    std::lock_guard g(s_motionLock);
    if (!s_motion)
    {
        s_motion = new motion::MotionService([](uint32_t port, motion::Pad& out) {
            RaPad p{};
            p.struct_size = sizeof(RaPad);
            if (Pad(nullptr, port, &p) != RA_OK || !p.connected) return false;
            out.connected = true;
            out.buttons = p.buttons, out.lt = p.lt, out.rt = p.rt;
            out.lx = p.lx, out.ly = p.ly, out.rx = p.rx, out.ry = p.ry;
            return true;
        });
        // (unattended test runs steer the menu cursor from the centre, as FRR's tests do)
        if (const char* c = std::getenv("RECOMP_MOTION_HAND_CENTRED"); c && *c && *c != '0') s_motion->SetStartCentred(true);
        LOG_INFO("motion: Kinect input made from the controls is on (posed body, at most 2 players)");
        StartBodySource(*s_motion);
    }
    return *s_motion;
}

// The mouse or a finger on the game's picture points the first player's menu cursor (batch 9). A Kinect game's picture
// is 1280x720; a pointer beside it is no pointer. Read once a sensor frame, before it.
void PollPointer()
{
#if defined(__ANDROID__)
    const bool touch = true;
#else
    const bool touch = false;
#endif
    float x = 0, y = 0;
    uint32_t buttons = 0;
    const bool valid = PicturePointer(16.0f / 9.0f, x, y, buttons);
    FamilyHost_MotionPointer(0, valid, touch, valid && (buttons & 1), valid ? x * 1280.0f : 0, valid ? y * 720.0f : 0);
}

int MotionTick(const RaHost*, const RaMotionTick* tick, RaMotionOut* out)
{
    if (!tick || !out) return RA_ERR_ARGS;
    motion::MotionService& m = MotionStart();
    PollPointer();
    CheckSensor(m);   // (a Kinect that stopped by itself: batch 13)
    return m.Tick(*tick, *out);
}

int MotionDepth(const RaHost*, RaMotionDepth* io)
{
    if (!io) return RA_ERR_ARGS;
    motion::MotionService* m = MotionStarted();
    return m ? m->Depth(*io) : RA_ERR_UNSUPPORTED;
}

int Body(const RaHost*, RaBodyFrame* out)
{
    if (!out) return RA_ERR_ARGS;
    motion::MotionService* m = MotionStarted();
    return m ? m->BodyFrame(*out) : RA_ERR_UNSUPPORTED;   // (a real sensor: batch 13)
}

void Log(const RaHost*, RaLogLevel level, const char* category, const char* text)
{
    const int lvl = std::clamp((int)level, 0, 3);
    if (category && *category) Log_Write(lvl, std::string(category) + ": " + (text ? text : ""));
    else Log_Write(lvl, text ? text : "");
}

void CrashNote(const RaHost*, const char* key, const char* value)
{
    // the log goes into every crash report (crash_report.h), so the note travels with it
    LOG_INFO("crash note: {} = {}", key ? key : "", value ? value : "");
}

void PostNotice(const RaHost*, RaNoticeKind kind, const char* title, const char* text)
{
    const NoticeKind k = kind == RA_NOTICE_ACHIEVEMENT ? NoticeKind::Achievement
                       : kind == RA_NOTICE_WARNING     ? NoticeKind::Warning
                                                       : NoticeKind::Info;
    Notice_Post(k, title ? title : "", text ? text : "");
}

const RaHost s_host = {
    sizeof(RaHost), RA_FAMILY_ABI, Path, Setting, Present, FrameTarget, AudioPush, Pad, Rumble, Pointer, Body, Action,
    Log, CrashNote, PostNotice, MotionTick, MotionDepth, FrameTargets, ScreensHost_Set, ScreensHost_Present, ScreensHost_Touch,
};
}  // namespace

const RaHost* FamilyHost_Get() { return &s_host; }

void FamilyHost_MotionPointer(uint32_t port, bool valid, bool touch, bool down, float x, float y)
{
    // (only once a Kinect game started the motion service; before that a pointer means nothing)
    if (motion::MotionService* m = MotionStarted())
    {
        motion::Pointer p;
        p.valid = valid, p.touch = touch, p.down = down, p.x = x, p.y = y;
        m->SetPointer(port, p);
    }
}

const RaFamily* const* FamilyHost_List(size_t& count)
{
    static const RaFamily* const list[] = {
        GcWii_Family(RA_FAMILY_ABI),
#ifndef __ANDROID__   // (the app can't play these yet: install/rom_games.cpp)
        Gb_Family(RA_FAMILY_ABI),
        Gba_Family(RA_FAMILY_ABI),
        Nes_Family(RA_FAMILY_ABI),
        Snes_Family(RA_FAMILY_ABI),
        Md_Family(RA_FAMILY_ABI),
        Vb_Family(RA_FAMILY_ABI),
        Ps1_Family(RA_FAMILY_ABI),
        Nds_Family(RA_FAMILY_ABI),
#endif
    };
    count = sizeof(list) / sizeof(list[0]);
    return list;
}

void FamilyHost_SettingsChanged()
{
    {
        std::lock_guard g(s_settingsLock);
        s_settingTexts.clear();
    }
    ScreensHost_SettingsChanged();
    // the body's source, if a Kinect game started the motion service (Controller: the camera closes)
    if (motion::MotionService* m = MotionStarted()) StartBodySource(*m);
}

static std::atomic<uint64_t> s_endAsked{ 0 };   // when the player ended the game (Platform_TickMs; 0: not yet)

bool FamilyHost_Ending() { return s_endAsked != 0; }

void FamilyHost_EndGame()
{
    uint64_t none = 0;
    if (!s_endAsked.compare_exchange_strong(none, std::max<uint64_t>(Platform_TickMs(), 1))) return;
    Family_StopThenEnd([](bool stopped) {
        HubGone_FinishSaves();   // (also when the game hangs in its end: another thread may be writing a save)
        const uint64_t ms = Platform_TickMs() - s_endAsked;
        if (stopped) LOG_INFO("hub: stop: the game is ready to end ({} ms)", ms);
        else LOG_WARN("hub: stop: the game hangs in its end; the program ends without it ({} ms), after the saves that were under way. Progress since then is lost", ms);
        Gamepad_StopRumble();
        HubLink_Ended(stopped);   // (Windows can take seconds to clear the process away)
        Platform_Terminate(0);
    }, kFamilyStopLimitMs);
}

void FamilyHost_TakeFamilySettings(const std::map<std::string, std::string>& rows)
{
    std::lock_guard g(s_settingsLock);
    g_config.familySettings = rows;
    s_settingTexts.clear();
}

void FamilyHost_SetGameFolder(const fs::path& folder) { s_gameFolder = folder; }
fs::path FamilyHost_GameFolder() { return GameDir(); }

void FamilyHost_BackUpSaves(const RaFamily* family, const fs::path& install, const fs::path& library)
{
    const fs::path saves = GameDir() / "saves";   // (RA_PATH_SAVES)
    const std::string id = family->id;
    const fs::path old = library.parent_path().parent_path() / "user";
    if (id == "xbox" || id == "x360")
    {
        SaveGuardGame g;
        g.family = id, g.saves = saves, g.install = install, g.old = old;
        g.paused = Family_Paused;
        g.resume = [] { Family_Pause(false); };
        if (const fs::path copy = SaveGuard_Start(GameDir(), g); !copy.empty())
        {
            const std::u8string where = copy.lexically_relative(GameDir()).generic_u8string();
            Notice_Post(NoticeKind::Warning, "Check your save",
                        "The last session ended in the middle of a save. If it is damaged: the last whole copy is in " +
                            std::string(where.begin(), where.end()) + ".");
        }
        Family_SetBeforeStop([] { SaveGuard_Wait(); });
        HubGone_AlsoBusy(SaveGuard_Busy);
        Family_SetBeforeReset(SaveGuard_Wait);
    }
    std::vector<SavePart> parts;
    if (id == "xbox") parts = SaveBackup_XboxParts(saves, install);
    // (<app root>/user, the app root being the folder above the library's: x360_family.cpp MoveOldSaves)
    else if (id == "x360") parts = SaveBackup_X360Parts(saves, old);
    else parts = { { saves, {} } };
    SaveBackup_BeforeSession(parts, GameDir() / "save_backups" / "saves");
}

const RaFamily* FamilyHost_LoadLibrary(const fs::path& file, const fs::path& coreDir, std::string& error, bool global)
{
    const FamilyLibrary l = FamilyLibrary_Load(file, coreDir, global);
    error = l.why;
    if (!l.family) return nullptr;
    LOG_INFO("console family {} ({}) loaded from {}", l.family->name, l.family->id, file.string());
    HubGone_AlsoSaves(l.saves);
    s_libraryFamily = true;
    return l.family;
}

const RaFamily* FamilyHost_LoadConsole(const RomConsole& console, const std::string& game, std::string& error)
{
    const fs::path folder = Platform_ExeDir();
    const FamilyLibrary l = FamilyLibrary_LoadConsole(folder, console.library, console.family, console.name, game, error);
    if (!l.family)
    {
        LOG_ERROR("{}", l.why);
        return nullptr;
    }
    LOG_INFO("console family {} ({}) loaded from {}", l.family->name, l.family->id, (folder / FamilyLibrary_FileName(console.library)).string());
    HubGone_AlsoSaves(l.saves);
    if (l.build != (const char*)g_version)
        LOG_WARN("{} was built with version {} of this program, which is {}: the files are from two versions", FamilyLibrary_FileName(console.library),
                 l.build.empty() ? "?" : l.build, (const char*)g_version);
    s_libraryFamily = true;
    return l.family;
}

bool FamilyHost_LibraryFamily() { return s_libraryFamily; }

namespace
{
// Every 3 s while the game runs (not while it is held): the status line the hub reads, as the
// GameCube/Wii watchdog writes it (kernel/crash.cpp; its start "status: <rate> fps" is the
// hub's frame rate display), with the family's own part at the end
void StatusThread()
{
    uint64_t lastShown = Compositor_FramesShown(), lastFrames = g_audioFrames;
    auto last = std::chrono::steady_clock::now();
    for (;;)
    {
        std::this_thread::sleep_for(std::chrono::seconds(3));
        const auto now = std::chrono::steady_clock::now();
        const double secs = std::max(std::chrono::duration<double>(now - last).count(), 0.001);
        const uint64_t shown = Compositor_FramesShown(), frames = g_audioFrames;
        if (!Family_Paused())
        {
            std::string extra;
            const RaFamily* f = Family_Active();
            char part[256] = {};
            if (f && f->status && f->status(Family_ActiveGame(), part, sizeof(part)) == RA_OK && part[0])
                extra = std::string("; ") + part;
            LOG_INFO("status: {:.1f} fps; audio out {:.0f} frames/s, peak {}, {} underruns, {} dropped, {} repeated{}",
                     (shown - lastShown) / secs, (frames - lastFrames) / secs, g_audioPeak, g_audioUnderruns, g_audioDrops,
                     g_audioRepeats, extra);
        }
        g_audioPeak = 0, g_audioUnderruns = 0, g_audioDrops = 0, g_audioRepeats = 0;
        lastShown = shown, lastFrames = frames, last = now;
    }
}
}  // namespace

bool FamilyHost_StartServices(const RaFamily* family)
{
    // the crash handler first: a family's own fault handler (installed later) then runs before
    // it and passes on every fault that isn't its own (family.h crash_note)
    Crash_Init();
    // sound: none at all in a muted run (no device, no audio session); the level is still
    // measured (audio/audio_family.cpp). Unmuted: the output as for GameCube/Wii games.
    if (g_audioMute) LOG_INFO("audio: muted: no audio device is opened for {}", family->name);
    else AudioOut_Init();
    // pictures (family/compositor.h): the window, the device, the shared textures and the
    // drawing thread, all before the game starts
    const bool pictures = Compositor_Start();
    std::thread(StatusThread).detach();
    return pictures;
}
