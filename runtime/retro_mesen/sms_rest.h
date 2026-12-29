// SPDX-License-Identifier: GPL-3.0-or-later
// What MesenCE's Master System chips ask of the rest of MesenCE: the console's own wiring (SmsConsole, the processor's side, the
// pads) with MesenCE's names and our bodies (sms_machine.cpp), and empty ones for what RecompArch leaves out: its start-up
// program, its FM sound chip (MesenCE's needs a table of sounds out of the chip), the ColecoVision.
// cmake/sms.cmake makes a header of each of MesenCE's names that leads here.
// MesenCE: Copyright (C) 2014-2026 Sour, 2026 contributors, GPL-3.0-or-later (CREDITS.md). Modified for RecompArch.
//
// These consoles are libraries of their own that show nobody these names, so they don't take part in mesen_shared.h, whose classes
// the consoles inside the program share.
#pragma once
#include "pch.h"
#include <array>
#include <map>
#include <optional>
#include <set>
#include <unordered_map>
#include "Debugger/AddressInfo.h"
#include "SMS/SmsTypes.h"
#include "Shared/ColorUtilities.h"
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
#include "sms_code.h"
#include "sms_machine.h"

#define LogDebug(message)

class SmsCart;
class SmsConsole;
class SmsMemoryManager;
class SmsPsg;
class SmsVdp;
enum class SmsVdpMemAccess : uint8_t;

// ---- left out: they answer "nothing to do" ----
enum class ConsoleNotificationType { PpuFrameDone };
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
class RandomHelper
{
public:
    static uint8_t GetValue(uint32_t, uint32_t) { return 0; }
};
class SmsVdpTools
{
public:
    void SetMemoryAccessData(uint16_t, SmsVdpMemAccess*, uint16_t) {}
};
class Debugger
{
public:
    SmsVdpTools* GetPpuTools(CpuType) { return nullptr; }
};
class SmsBiosMapper : public ISerializable // (only ever made for a start-up program)
{
public:
    void Serialize(Serializer&) override {}
    explicit SmsBiosMapper(SmsMemoryManager*) {}
    void WriteRegister(uint16_t, uint8_t) {}
    void RefreshMappings(bool) {}
};
class SmsFmAudio
{
public:
    uint8_t Read() { return 0xFF; }
    void Write(uint8_t, uint8_t) {}
};
class CRC32
{
public:
    static uint32_t GetCRC(vector<uint8_t>& data) { return sms_crc(data.data(), data.size()); }
};

// ---- settings: a console as it left the factory, with empty memory ----
class EmuSettings
{
public:
    EmuSettings()
    {
        _sms.EnableFmAudio = false;
        for (uint32_t& v : _sms.ChannelVolumes)
            v = 100;
    }
    SmsConfig& GetSmsConfig() { return _sms; }
    CvConfig& GetCvConfig() { return _cv; }

private:
    SmsConfig _sms;
    CvConfig _cv;
};

// The finished picture arrives here: SMS_WIDTH points for each of SMS_LINES lines, five bits each of red, green and blue from below.
class VideoDecoder
{
public:
    void UpdateFrame(RenderedFrame frame, bool, bool) { memcpy(Picture.data(), frame.FrameBuffer, Picture.size() * sizeof(uint16_t)); }
    vector<uint16_t> Picture = vector<uint16_t>(SMS_WIDTH * SMS_LINES);
};

// Sound arrives here: left and right in turn.
class SoundMixer
{
public:
    void PlayAudioBuffer(int16_t* samples, uint32_t pairs, uint32_t) { Sound.insert(Sound.end(), samples, samples + pairs * 2); }
    vector<int16_t> Sound;
};

// What the cartridge's battery kept, before the console starts; it is read back by sms_machine_kept
class BatteryManager
{
public:
    void LoadBattery(string, uint8_t* data, uint32_t length) { std::copy_n(Kept.begin(), std::min<size_t>(length, Kept.size()), data); }
    void SaveBattery(string, uint8_t*, uint32_t) {}
    uint32_t GetBatteryFileSize(string) { return 0; }
    vector<uint8_t> Kept;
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
    SoundMixer* GetSoundMixer() { return &_sound; }
    BatteryManager* GetBatteryManager() { return &_battery; }
    Debugger* InternalGetDebugger() { return nullptr; }
    ConsoleMemoryInfo GetMemory(MemoryType type) { return _memory[(int)type]; }
    void RegisterMemory(MemoryType type, void* memory, uint32_t size) { _memory[(int)type] = {memory, size}; }
    bool IsDebugging() { return false; }
    template <CpuType, MemoryType, MemoryOperationType, typename T> void ProcessMemoryAccess(uint32_t, T&) {}
    void ProcessEvent(EventType, std::optional<CpuType> = std::nullopt) {}
    void ProcessEndOfFrame() {}
    template <CpuType> void ProcessPpuCycle() {}
    template <CpuType, uint8_t = 1, typename T> void ProcessMemoryRead(uint32_t, T&, MemoryOperationType) {}
    template <CpuType, uint8_t = 1, typename T> bool ProcessMemoryWrite(uint32_t, T&, MemoryOperationType) { return true; }
    template <CpuType, typename T> void ProcessPpuWrite(uint32_t, T&, MemoryType) {}

private:
    EmuSettings _settings;
    CheatManager _cheats;
    NotificationManager _notes;
    RewindManager _rewind;
    VideoDecoder _picture;
    SoundMixer _sound;
    BatteryManager _battery;
    std::map<int, ConsoleMemoryInfo> _memory;
};
class MessageManager
{
public:
    static void Log(const string& = "") {}
};

// ---- the processor's side: RecompArch's Z80 on MesenCE's memory map ----
class SmsCpu
{
public:
    SmsCpu(SmsConsole* console, SmsMemoryManager* memory);
    void Exec();  // one instruction, a piece of compiled code, or an interrupt
    void PictureDone() { Cpu.limit = 0; }
    uint64_t Until = UINT64_MAX; // (in cycles) no longer than this for a picture
    size_t AddCode(const SmsBlock* blocks, size_t count);

    // asked by the picture chip
    void SetIrqSource(SmsIrqSource) { Cpu.int_line = 1; }
    void ClearIrqSource(SmsIrqSource) { Cpu.int_line = 0; }
    void SetNmiLevel(bool level)
    {
        if (level && !_nmi)
            Cpu.nmi_pending = 1;
        _nmi = level;
    }

    // asked by the processor
    uint8_t Read(uint16_t addr, uint32_t cycles);
    void Write(uint16_t addr, uint8_t value);
    uint8_t In(uint16_t port);
    void Out(uint16_t port, uint8_t value);
    void Pass(uint32_t cycles); // time without an access
    uint8_t Peek(uint16_t addr);
    uint8_t Vector();

    struct Bus : SmsCodeBus // what Z80::user leads to: the functions first
    {
        SmsCpu* side;
    } bus;
    Z80 Cpu = {};
    uint64_t Clock = 0; // the processor's cycles, those of the access under way too
    std::set<uint64_t> Missed; // place << 32 | address
    SmsMachineTime Time = {};
    SmsWatch Watch = nullptr;
    void* WatchUser = nullptr;

private:
    uint32_t PlaceOf(uint32_t addr); // the place in the cartridge whose byte stands there now; 0xFFFFFFFF: none
    bool Fits(const SmsBlock* b);
    void LookAtBanks();

    SmsConsole* _console;
    SmsMemoryManager* _memory;
    std::unordered_map<uint64_t, const SmsBlock*> _blocks;
    const SmsBlock* _running = nullptr;
    bool _nmi = false;
};

// ---- pads. Derived from MesenCE b21adf2's Core/SMS/SmsControlManager.cpp and Input/SmsController.h ----
class SmsControlManager
{
public:
    explicit SmsControlManager(SmsConsole* console) : _console(console) {}
    uint8_t ReadPort(uint8_t port);
    void WriteControlPort(uint8_t value);
    bool IsPausePressed() { return ((Held[0] | Held[1]) & SMS_PAUSE) != 0; }
    vector<ControllerData> GetPortStates() { return {}; }
    uint8_t Held[2] = {};

private:
    uint8_t Buttons(uint8_t port) const; // as the two ports show them, 0: pressed
    bool Line(int which) const;          // TR and TH of both sockets: the pad's, or what the program puts there
    SmsConsole* _console;
    uint8_t _control = 0x0F; // port 3F: all four are inputs
};
using BaseControlManager = SmsControlManager;

// ---- the console ----
class SmsConsole
{
public:
    SmsConsole(const SmsFile& file, int console, const SmsOptions& options, const uint8_t* kept, uint32_t kept_size);
    ~SmsConsole();
    void RunFrame(uint8_t pad1, uint8_t pad2);
    void SetOptions(const SmsOptions& options);

    // asked by the chips
    SmsModel GetModel() { return _model; }
    SmsRevision GetRevision() { return _model == SmsModel::Sg ? SmsRevision::Sms1 : _model == SmsModel::GameGear ? SmsRevision::Sms2 : SmsRevision::Compatibility; }
    ConsoleRegion GetRegion() { return _region; }
    bool HasBios() { return false; }
    bool IsPsgAudioMuted() { return false; }
    void InitializeRam(void* data, uint32_t length) { memset(data, 0, length); }
    void ProcessEndOfFrame();
    uint64_t GetMasterClock() { return _cpu->Clock; }
    uint32_t GetMasterClockRate() { return Pal() ? 3546895 : 3579545; }
    SmsControlManager* GetControlManager() { return &_pads; }

    bool Pal() const { return _model != SmsModel::GameGear && _region == ConsoleRegion::Pal; }
    Emulator* GetEmulator() { return &_rest; }
    SmsCpu* GetCpu() { return _cpu.get(); }
    SmsVdp* GetVdp() { return _vdp.get(); }
    const uint8_t* Kept(uint32_t* used);
    uint32_t Lines = 192; // of the finished picture

private:
    Emulator _rest;
    SmsModel _model;
    ConsoleRegion _region;
    SmsControlManager _pads;
    vector<uint8_t> _given; // the cartridge's memory at the start
    uint32_t _kept_size = 0; // how much of it the game has used so far, or was given
    bool _late = false;
    unique_ptr<SmsVdp> _vdp;
    unique_ptr<SmsPsg> _psg;
    unique_ptr<SmsMemoryManager> _memory;
    unique_ptr<SmsCart> _board;
    unique_ptr<SmsCpu> _cpu;
};
