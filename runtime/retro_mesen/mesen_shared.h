// SPDX-License-Identifier: GPL-3.0-or-later
// What MesenCE's chips of every console ask of the rest of MesenCE, as little of it as they need, written for
// RecompArch. The classes have MesenCE's names because its files call them. Everything here is a part RecompArch leaves
// out (debugger, cheats, rewinding, its windows) and answers "nothing to do", or hands something over (settings, the
// finished picture, the saved memory). A program that holds several of these consoles needs one definition of each class:
// so all of them take this file, and what only one console needs stands in that console's own *_rest.h.
#pragma once
#include "pch.h"
#include <map>
#include "Debugger/AddressInfo.h"
#include "Shared/ControlDeviceState.h"
#include "Shared/CpuType.h"
#include "Shared/EventType.h"
#include "Shared/MemoryOperationType.h"
#include "Shared/MemoryType.h"
#include "Shared/RenderedFrame.h"
#include "Shared/SettingTypes.h"
#include "Utilities/ISerializable.h"
#include "Utilities/Serializer.h"

#define LogDebug(message)
#define LogDebugIf(condition, message)

// ---- left out ----
enum class BreakSource
{
    SnesInvalidPpuAccess, SnesReadDuringAutoJoy,
    NesBreakOnDecayedOamRead, NesBreakOnPpuScrollGlitch, NesBusConflict, NesBreakOnExtOutputMode, NesInvalidVramAccess,
    NesInvalidOamWrite
};
enum class ConsoleNotificationType { PpuFrameDone };
enum class DebugEventType { BgColorChange, SpriteZeroHit };

class CheatManager
{
public:
    template <CpuType> bool HasCheats() { return false; }
    template <CpuType> void ApplyCheat(uint32_t, uint8_t&) {}
};
class NotificationManager
{
public:
    void SendNotification(ConsoleNotificationType, void* = nullptr) {}
};
class RewindManager
{
public:
    bool IsRewinding() { return false; }
};
class VideoRenderer
{
public:
    bool IsRecording() { return false; }
};
class MessageManager
{
public:
    static void Log(const string& = "") {}
    static void DisplayMessage(const string&, const string&, const string& = "", const string& = "") {}
};

// ---- settings: a console as it left the factory, with empty memory ----
class EmuSettings
{
public:
    EmuSettings()
    {
        _snes.DisableFrameSkipping = true;
        _nes.RamPowerOnState = RamState::AllZeros;
        _nes.EnableHdPacks = false;
        _nes.DisableGameDatabase = true;
    }
    SnesConfig& GetSnesConfig() { return _snes; }
    NesConfig& GetNesConfig() { return _nes; }
    WsConfig& GetWsConfig() { return _ws; }
    GameConfig& GetGameConfig() { return _game; }
    uint32_t GetEmulationSpeed() { return 100; }
    uint32_t GetRandomValue(uint32_t) { return 0; }
    bool GetRandomBool() { return false; }

private:
    SnesConfig _snes;
    NesConfig _nes;
    WsConfig _ws;
    GameConfig _game;
};

// The finished picture arrives here.
class VideoDecoder
{
public:
    void UpdateFrame(RenderedFrame frame, bool, bool)
    {
        Width = frame.Width;
        Height = frame.Height;
        const uint16_t* p = (const uint16_t*)frame.FrameBuffer;
        Picture.assign(p, p + Width * Height);
    }
    uint32_t Width = 0, Height = 0;
    vector<uint16_t> Picture; // as the console's chip gives it: 15-bit colours, or the NES's colour numbers
};

// Memory a battery keeps, by MesenCE's names for it (".sav", ".eeprom", ...). Files are the program's business.
class BatteryManager
{
public:
    void SaveBattery(const string& name, uint8_t* data, uint32_t length) { Kept[name].assign(data, data + length); }
    void LoadBattery(const string& name, uint8_t* data, uint32_t length)
    {
        auto it = Kept.find(name);
        if (it != Kept.end())
            memcpy(data, it->second.data(), std::min<size_t>(length, it->second.size()));
    }
    vector<uint8_t> LoadBattery(const string& name)
    {
        auto it = Kept.find(name);
        return it == Kept.end() ? vector<uint8_t>() : it->second;
    }
    std::map<string, vector<uint8_t>> Kept;
};

// Sound arrives here: left and right in turn, a rate of its own per console.
class SoundMixer
{
public:
    void PlayAudioBuffer(int16_t* samples, uint32_t pairs, uint32_t rate) { Sound.insert(Sound.end(), samples, samples + pairs * 2), Rate = rate; }
    vector<int16_t> Sound;
    uint32_t Rate = 0;
};

struct ConsoleMemoryInfo
{
    void* Memory;
    uint32_t Size;
};
struct RomInfo;
class Debugger;
class Emulator
{
public:
    EmuSettings* GetSettings() { return &_settings; }
    CheatManager* GetCheatManager() { return &_cheats; }
    NotificationManager* GetNotificationManager() { return &_notes; }
    RewindManager* GetRewindManager() { return &_rewind; }
    VideoDecoder* GetVideoDecoder() { return &_picture; }
    VideoRenderer* GetVideoRenderer() { return &_renderer; }
    BatteryManager* GetBatteryManager() { return &_battery; }
    SoundMixer* GetSoundMixer() { return &_sound; }
    ConsoleMemoryInfo GetMemory(MemoryType type) { return _memory[type]; }
    Debugger* InternalGetDebugger() { return nullptr; } // asked for only while IsDebugging()
    RomInfo& GetRomInfo();                              // each console's own file says what it holds
    bool IsDebugging() { return false; }
    bool IsEmulationThread() { return true; }
    void BreakIfDebugging(CpuType, BreakSource) {}
    void ProcessEvent(EventType, std::optional<CpuType> = std::nullopt) {}
    void ProcessEndOfFrame() {}
    void RegisterMemory(MemoryType type, void* memory, uint32_t size) { _memory[type] = {memory, size}; }
    void DebugLog(const string&) {}
    template <CpuType> void AddDebugEvent(DebugEventType) {}
    template <CpuType> void ProcessPpuCycle() {}
    template <CpuType> void ProcessHaltedCpu() {}
    template <CpuType> void ProcessInstruction() {}
    template <CpuType> void ProcessInterrupt(uint32_t, uint32_t, bool) {}  // the debugger's note of an interrupt (WsCpu.cpp)
#ifdef MESEN_WATCH // comparisons see every access; a program that plays has no use for that
    template <CpuType, MemoryType where, MemoryOperationType what, typename T> void ProcessMemoryAccess(uint32_t a, T& v) { Watch(WatchUser, a | 0x100000, v, what); }
    template <CpuType, uint8_t = 1, typename T> void ProcessMemoryRead(uint32_t a, T& v, MemoryOperationType what) { Watch(WatchUser, a, v, what); }
    template <CpuType, uint8_t = 1, typename T> bool ProcessMemoryWrite(uint32_t a, T& v, MemoryOperationType what) { return Watch(WatchUser, a, v, what), true; }
    void (*Watch)(void* user, uint32_t addr, uint32_t value, MemoryOperationType what) = [](void*, uint32_t, uint32_t, MemoryOperationType) {};
    void* WatchUser = nullptr;
#else
    template <CpuType, MemoryType, MemoryOperationType, typename T> void ProcessMemoryAccess(uint32_t, T&) {}
    template <CpuType, uint8_t = 1, typename T> void ProcessMemoryRead(uint32_t, T&, MemoryOperationType) {}
    template <CpuType, uint8_t = 1, typename T> bool ProcessMemoryWrite(uint32_t, T&, MemoryOperationType) { return true; }
#endif
    template <CpuType, typename T> void ProcessPpuWrite(uint32_t, T&, MemoryType) {}
    template <CpuType, typename T> void ProcessPpuRead(uint32_t, T&, MemoryType, MemoryOperationType = MemoryOperationType::Read) {}

private:
    EmuSettings _settings;
    CheatManager _cheats;
    NotificationManager _notes;
    RewindManager _rewind;
    VideoDecoder _picture;
    VideoRenderer _renderer;
    BatteryManager _battery;
    SoundMixer _sound;
    std::map<MemoryType, ConsoleMemoryInfo> _memory;
};
