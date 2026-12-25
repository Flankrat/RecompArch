// SPDX-License-Identifier: GPL-3.0-or-later
// What MesenCE's PC Engine chips ask of the rest of MesenCE: the console's own wiring (PceConsole, the processor's side, the
// pads, the CD unit's registers and the disc) with MesenCE's names and our bodies (pce_machine.cpp), and empty ones for what RecompArch leaves out.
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
#include <deque>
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
enum class RomFormat { Pce, PceHes, PceCdRom }; // (a HES file is music alone)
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
    bool IsDebugging() { return false; }
    void DebugLog(const string&) {}
    uint32_t GetMasterClockRate() { return PceConstants::MasterClockRate; }
    template <CpuType, MemoryType, MemoryOperationType, typename T> void ProcessMemoryAccess(uint32_t, T&) {}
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

// ---- the disc, with the names MesenCE's drive asks for (its Shared/CdReader.h reads files; here the program does that) ----
enum class TrackFormat { Audio, Mode1 };
struct DiscPosition // minutes, seconds and 1/75 seconds
{
    uint32_t Minutes = 0, Seconds = 0, Frames = 0;
    uint32_t ToLba() const { return (Minutes * 60 + Seconds) * 75 + Frames; }
    static DiscPosition FromLba(uint32_t n) { return {n / 4500, n / 75 % 60, n % 75}; }
};
struct TrackInfo
{
    TrackFormat Format;
    uint32_t FirstSector, LastSector;
    DiscPosition StartPosition;
};
struct DiscInfo
{
    explicit DiscInfo(const PceDisc& disc);
    vector<TrackInfo> Tracks;
    vector<uint8_t> SubCode; // (graphics beside the music, which only CD+G discs have: not read)
    uint32_t DiscSectorCount = 0;
    DiscPosition EndPosition;

    int32_t GetTrack(uint32_t sector) const; // -1: in a gap between two, or behind the last
    int32_t GetTrackFirstSector(int32_t track) const;
    int32_t GetTrackLastSector(int32_t track) const { return track >= 0 && track < (int32_t)Tracks.size() ? Tracks[track].LastSector : -1; }
    template <typename T> void ReadDataSector(uint32_t sector, T& out)
    {
        uint8_t bytes[2048];
        if (!_disc.data(_disc.user, sector, bytes))
            memset(bytes, 0, sizeof bytes);
        out.insert(out.end(), bytes, bytes + sizeof bytes);
    }
    int16_t ReadLeftSample(uint32_t sector, uint32_t sample) { return Music(sector)[sample * 2]; }
    int16_t ReadRightSample(uint32_t sector, uint32_t sample) { return Music(sector)[sample * 2 + 1]; }

private:
    const int16_t* Music(uint32_t sector); // silence in a data track, a gap, or where it can't be read
    PceDisc _disc;
    uint32_t _at = UINT32_MAX; // the sector in _music
    int16_t _music[1176] = {};
};
class CdReader
{
public:
    static uint8_t ToBcd(uint8_t v) { return (uint8_t)(v / 10 << 4 | v % 10); }
    static uint8_t FromBcd(uint8_t v) { return (uint8_t)((v >> 4) * 10 + (v & 15)); }
};

#include "PCE/CdRom/PceAdpcm.h"
#include "PCE/CdRom/PceAudioFader.h"
#include "PCE/CdRom/PceCdAudioPlayer.h"
#include "PCE/CdRom/PceScsiBus.h"

// ---- the CD unit: memory a battery keeps, behind a lock, and work memory; with a disc also MesenCE's drive, its sound chip and
// its fader. A card sees only the memory ----
class PceCdRom
{
public:
    PceCdRom(Emulator* emu, PceConsole* console, const PceDisc* disc);
    uint8_t Read(uint16_t addr);
    void Write(uint16_t addr, uint8_t value);
    void Exec() // (only called with a disc: PceMemoryManager's cdromUnitEnabled)
    {
        if (_drive->scsi.NeedExec())
            _drive->scsi.Exec();
        if (_drive->adpcm.NeedExec())
            _drive->adpcm.Exec();
        _drive->player.Exec();
    }
    void InitMemoryBanks(uint8_t* read[0x100], uint8_t* write[0x100], MemoryType kind[0x100], uint8_t* unmapped);
    void MixSound(vector<int16_t>& sound, uint32_t rate); // the drive's music and the sound chip's, added to the console's own
    // what the drive's parts ask of each other
    void SetIrqSource(PceCdRomIrqSource source);
    void ClearIrqSource(PceCdRomIrqSource source);
    void SetScsiGoodStatus() { _drive->scsi.SetStatusMessage(ScsiStatus::Good, 0); }
    uint32_t GetCurrentSector();
    PceCdAudioPlayer& GetAudioPlayer() { return _drive->player; }
    PceAudioFader& GetAudioFader() { return _drive->fader; }

    uint8_t Kept[0x2000]; // the first PCE_KEPT_SIZE bytes; behind them nothing answers (FF)

private:
    struct Drive
    {
        Drive(Emulator* emu, PceConsole* console, PceCdRom* unit, const PceDisc& d)
            : disc(d), scsi(emu, console, unit, disc), adpcm(console, emu, unit, &scsi), fader(console), player(emu, unit, disc)
        {
        }
        DiscInfo disc;
        PceScsiBus scsi;
        PceAdpcm adpcm;
        PceAudioFader fader;
        PceCdAudioPlayer player;
        uint8_t happened = 0; // which interrupts it wants, of those `_asks` lets through
        bool right = false;   // the side whose sample was taken last
        int16_t sample = 0;
        uint64_t next = 0;    // no new sample before this
    };
    void Ask();
    uint8_t ReadDrive(uint16_t reg);
    void WriteDrive(uint16_t reg, uint8_t value);
    PceConsole* _console;
    unique_ptr<Drive> _drive;
    bool _locked = false;
    uint8_t _asks = 0, _reset = 0;
    vector<uint8_t> _work = vector<uint8_t>(0x10000);
};

class PceConsole
{
public:
    PceConsole(const PceCard& card, const PceDisc* disc, bool arcade, bool supergrafx, const uint8_t* kept, uint32_t kept_size);
    ~PceConsole();
    void RunFrame();
    void ProcessEndOfFrame();
    void LetGo(); // ends the processor's wait for a picture chip
    bool IsSuperGrafx() { return _super; }
    RomFormat GetRomFormat() { return _disc ? RomFormat::PceCdRom : RomFormat::Pce; }
    uint64_t GetMasterClock();
    uint32_t GetMasterClockRate() { return PceConstants::MasterClockRate; }
    void InitializeRam(void* data, uint32_t length) { memset(data, 0, length); }
    Emulator* GetEmulator() { return &_rest; }
    PceCpu* GetCpu() { return _cpu.get(); }
    PceVce* GetVce() { return _vce.get(); }
    PcePsg* GetPsg() { return _psg.get(); }
    PceMemoryManager* GetMemoryManager() { return _memory.get(); }
    PceControlManager* GetControlManager() { return &_pads; }
    PceCdRom* GetCdRom() { return _unit.get(); }
    bool HasBoard() { return _board != nullptr && !_disc; } // one that changes which code stands where

private:
    Emulator _rest;
    bool _super, _disc;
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
