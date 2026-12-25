// SPDX-License-Identifier: GPL-3.0-or-later
// What MesenCE's PC Engine chips ask of the rest of MesenCE: the console's own wiring (PceConsole, the processor's side, the
// pads, the backup memory) with MesenCE's names and our bodies (pce_machine.cpp), and empty ones for what RecompArch leaves out.
// cmake/pce.cmake makes a header of each of MesenCE's names that leads here.
// MesenCE: Copyright (C) 2014-2026 Sour, 2026 contributors, GPL-3.0-or-later (CREDITS.md). Modified for RecompArch.
//
// This console is a library of its own that shows nobody these names (recomparch_pce), so it doesn't take part in
// mesen_shared.h, whose classes the consoles inside the program share.
#pragma once
#include "pch.h"
#include <map>
#include "Debugger/AddressInfo.h"
#include "PCE/PceConstants.h"
#include "PCE/PceTypes.h"
#include "Shared/ControlDeviceState.h"
#include "Shared/CpuType.h"
#include "Shared/EventType.h"
#include "Shared/MemoryOperationType.h"
#include "Shared/MemoryType.h"
#include "Shared/RenderedFrame.h"
#include "Shared/SettingTypes.h"
#include "Utilities/HexUtilities.h"
#include "Utilities/ISerializable.h"
#include "Utilities/Serializer.h"
#include "huc6280/huc6280_state.h"
#include "pce_code.h"
#include "pce_machine.h"

#define LogDebug(message)
#define LogDebugIf(condition, message)

class IPceMapper;
class PceConsole;
class PceMemoryManager;
class PcePsg;
class PceTimer;
class PceVce;
class PceVdc;
class PceVpc;

// ---- left out: they answer "nothing to do" ----
enum class BreakSource { PceBreakOnInvalidVramAddress };
enum class ConsoleNotificationType { PpuFrameDone };
enum class RomFormat { Pce, PceHes }; // (a HES file is music alone)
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
class RandomHelper
{
public:
    static uint8_t GetValue(uint32_t, uint32_t) { return 0; }
};
class Timer // for pictures it would leave out when it runs too fast
{
public:
    void Reset() {}
    double GetElapsedMS() const { return 1000; }
};

// ---- settings: a console as it left the factory, with empty memory ----
class EmuSettings
{
public:
    EmuSettings() { _pce.DisableFrameSkipping = true; }
    PcEngineConfig& GetPcEngineConfig() { return _pce; }
    uint32_t GetEmulationSpeed() { return 100; }

private:
    PcEngineConfig _pce;
};

// The finished picture arrives here: PceConstants::MaxScreenWidth points for each of ScreenHeight lines, 9-bit colours, and
// behind them a line that holds each line's width of a point in clocks (4, 3 or 2).
class VideoDecoder
{
public:
    void UpdateFrame(RenderedFrame frame, bool, bool)
    {
        const uint16_t* p = (const uint16_t*)frame.FrameBuffer;
        Picture.assign(p, p + PceConstants::MaxScreenWidth * (PceConstants::ScreenHeight + 1));
    }
    vector<uint16_t> Picture = vector<uint16_t>(PceConstants::MaxScreenWidth * (PceConstants::ScreenHeight + 1));
};

// Sound arrives here: left and right in turn.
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
class Emulator
{
public:
    EmuSettings* GetSettings() { return &_settings; }
    CheatManager* GetCheatManager() { return &_cheats; }
    NotificationManager* GetNotificationManager() { return &_notes; }
    RewindManager* GetRewindManager() { return &_rewind; }
    VideoDecoder* GetVideoDecoder() { return &_picture; }
    VideoRenderer* GetVideoRenderer() { return &_renderer; }
    SoundMixer* GetSoundMixer() { return &_sound; }
    ConsoleMemoryInfo GetMemory(MemoryType type) { return _memory[type]; }
    void RegisterMemory(MemoryType type, void* memory, uint32_t size) { _memory[type] = {memory, size}; }
    bool IsRunAheadFrame() { return false; }
    void BreakIfDebugging(CpuType, BreakSource) {}
    void ProcessEvent(EventType, std::optional<CpuType> = std::nullopt) {}
    void ProcessEndOfFrame() {}
    template <CpuType> void ProcessPpuCycle() {}
    template <CpuType, uint8_t = 1, typename T> void ProcessMemoryRead(uint32_t, T&, MemoryOperationType) {}
    template <CpuType, uint8_t = 1, typename T> bool ProcessMemoryWrite(uint32_t, T&, MemoryOperationType) { return true; }
    template <CpuType, typename T> void ProcessPpuWrite(uint32_t, T&, MemoryType) {}
    template <CpuType, typename T> void ProcessPpuRead(uint32_t, T&, MemoryType, MemoryOperationType = MemoryOperationType::Read) {}

private:
    EmuSettings _settings;
    CheatManager _cheats;
    NotificationManager _notes;
    RewindManager _rewind;
    VideoDecoder _picture;
    VideoRenderer _renderer;
    SoundMixer _sound;
    std::map<MemoryType, ConsoleMemoryInfo> _memory;
};
class MessageManager
{
public:
    static void Log(const string& = "") {}
};

// ---- the processor's side: RecompArch's HuC6280 on MesenCE's memory map ----
class PceCpu
{
public:
    explicit PceCpu(PceConsole* console);
    void Exec();                       // one instruction, or a piece of compiled code
    void RunIdleCpuCycle() { Cycle(); } // the picture chip keeps the processor waiting
    void PictureDone();
    // The picture chip kept the processor waiting for kLongestWait pictures without letting it have one cycle: with these
    // settings it never will (a real console stands still as well). From then on no access does anything, so whatever is
    // running comes back by itself. An exception couldn't end it: the recompiled code it would pass through is C.
    bool Stuck = false;
    static constexpr int kLongestWait = 60;

    void Cycle();
    uint8_t Read(uint16_t addr);
    void Write(uint16_t addr, uint8_t value);
    void Idle(uint32_t cycles);
    void Known(uint16_t addr, uint32_t bytes);
    void Vdc(uint16_t reg, uint8_t value);
    void Speed(bool fast);
    void Map(uint8_t which, uint8_t bank);
    uint8_t Mapped(uint8_t which);
    uint8_t Asking(); // who asks for an interrupt and may
    size_t AddCode(const Huc6280Block* blocks, size_t count); // returns how many places have code now

    struct Bus : PceCodeBus
    {
        PceCpu* side;
    } bus;
    Huc6280 Cpu = {};
    std::unordered_map<uint64_t, const Huc6280Block*> Blocks; // place << 32 | address
    std::unordered_set<uint64_t> Missed;
    PceMachineTime Time = {};
    PceWatch Watch = nullptr;
    void* WatchUser = nullptr;

private:
    void LookAtBank(); // does the running code's window still show its bank?
    PceConsole* _console;
    PceMemoryManager* _memory;
    const Huc6280Block* _running = nullptr;
    uint64_t _last_cycles = 0; // at the end of the picture before
    int _waited = 0;           // pictures since the processor's last cycle
};

// ---- pads: one, or up to five on a tap ----
class PceControlManager
{
public:
    uint8_t ReadInputPort();
    void WriteInputPort(uint8_t value);
    void UpdateInputState();   // before a picture (and at its end, which changes nothing): the buttons for it
    void UpdateControlDevices() {}
    vector<ControllerData> GetPortStates() { return {}; }
    PcePads Next = {}; // for the coming picture

private:
    struct Pad
    {
        bool six = false, quiet = false, cross = false, more = false;
        uint16_t held = 0;
        uint8_t Read() const;
        void Write(uint8_t value);
    } _pads[5];
    PcePads _now = {};
    uint8_t _port = 5, _before = 0; // the tap's
};

// ---- the CD unit, as far as a card sees it: memory a battery keeps, behind a lock, and work memory ----
class PceCdRom
{
public:
    PceCdRom(Emulator* emu, PceConsole* console);
    uint8_t Read(uint16_t addr);
    void Write(uint16_t addr, uint8_t value);
    void Exec() {}
    void InitMemoryBanks(uint8_t* read[0x100], uint8_t* write[0x100], MemoryType kind[0x100], uint8_t* unmapped);
    uint8_t Kept[0x2000]; // the first PCE_KEPT_SIZE bytes; behind them nothing answers (FF)

private:
    PceConsole* _console;
    bool _locked = false;
    uint8_t _asks = 0, _reset = 0;
    vector<uint8_t> _work = vector<uint8_t>(0x10000);
};

class PceConsole
{
public:
    PceConsole(const PceCard& card, bool supergrafx, const uint8_t* kept, uint32_t kept_size);
    ~PceConsole();
    void RunFrame();
    void ProcessEndOfFrame();
    void LetGo(); // ends the processor's wait for a picture chip
    bool IsSuperGrafx() { return _super; }
    RomFormat GetRomFormat() { return RomFormat::Pce; }
    uint64_t GetMasterClock();
    void InitializeRam(void* data, uint32_t length) { memset(data, 0, length); }
    Emulator* GetEmulator() { return &_rest; }
    PceCpu* GetCpu() { return _cpu.get(); }
    PceVce* GetVce() { return _vce.get(); }
    PcePsg* GetPsg() { return _psg.get(); }
    PceMemoryManager* GetMemoryManager() { return _memory.get(); }
    PceControlManager* GetControlManager() { return &_pads; }
    PceCdRom* GetCdRom() { return _unit.get(); }
    bool HasBoard() { return _board != nullptr; }

private:
    Emulator _rest;
    bool _super;
    PceControlManager _pads;
    unique_ptr<PceCdRom> _unit;
    unique_ptr<IPceMapper> _board;
    unique_ptr<PceVce> _vce;
    unique_ptr<PceVpc> _vpc;
    unique_ptr<PceVdc> _vdc, _vdc2;
    unique_ptr<PceTimer> _timer;
    unique_ptr<PcePsg> _psg;
    unique_ptr<PceMemoryManager> _memory;
    unique_ptr<PceCpu> _cpu;
};
