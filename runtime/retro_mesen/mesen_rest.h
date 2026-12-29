// SPDX-License-Identifier: GPL-3.0-or-later
// What MesenCE's SNES chips ask of the rest of MesenCE, as little of it as they need, written for RecompArch: the
// classes have MesenCE's names because its files call them. Everything here is either the console's own wiring
// (SnesConsole, the two processors' sides, the cartridge, the pads) or a part RecompArch leaves out (debugger, cheats,
// rewinding, its windows), which answers "nothing to do". cmake/mesen.cmake makes a header of each of MesenCE's
// names that leads here.
#pragma once
#include "pch.h"
#include "Debugger/AddressInfo.h"
#include "SNES/SnesCpuTypes.h"
#include "Shared/ControlDeviceState.h"
#include "Shared/CpuType.h"
#include "Shared/EventType.h"
#include "Shared/MemoryOperationType.h"
#include "Shared/MemoryType.h"
#include "Shared/RenderedFrame.h"
#include "Shared/SettingTypes.h"
#include "Utilities/ISerializable.h"
#include "Utilities/Serializer.h"
extern "C"
{
#include "snes/snes_boot.h"
#include "snes/snes_cartridge.h"
#include "snes/snes_smooth.h"
}
#include "spc700/spc700_state.h"
#include "w65816/w65816_state.h"
#include "snes_machine.h"
#include <chrono>
#include <unordered_set>

using std::chrono::system_clock; // (Rtc4513.cpp takes it for granted)
#define LogDebug(message)
#define LogDebugIf(condition, message)

class Dsp;
class IMemoryHandler;
class InternalRegisters;
class MemoryMappings;
class SnesConsole;
class SnesDmaController;
class SnesMemoryManager;
class SnesPpu;

// ---- left out ----
enum class BreakSource { SnesInvalidPpuAccess, SnesReadDuringAutoJoy };
enum class ConsoleNotificationType { PpuFrameDone };

class SnesPpuTools
{
public:
    void SetPpuScanlineState(int, int, int, int, int, int) {}
    void SetPpuRowBuffers(int, int, int, uint16_t*, uint16_t*) {}
};
class Debugger
{
public:
    void* GetPpuTools(CpuType) { return &_tools; }

private:
    SnesPpuTools _tools;
};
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
class Sa1; // MesenCE's own (Core/SNES/Coprocessors/SA1), with RecompArch's 65816 as its processor: Sa1Cpu below
class BatteryManager // the Super FX's RAM is saved through snes_machine_save() instead
{
public:
    static constexpr uint32_t ClockSize = 24; // what the SPC7110's clock keeps: its 16 registers, and when they were right
    void LoadBattery(const std::string&, uint8_t*, uint32_t) {}
    void SaveBattery(const std::string& name, uint8_t* data, uint32_t size) // (of all that calls this, only the clock has something to keep)
    {
        if (Clock && size == ClockSize && name == ".rtc")
            memcpy(Clock, data, size);
    }
    vector<uint8_t> LoadBattery(const std::string&) // only the clock asks like this; nothing (all FF): it was never set
    {
        uint8_t* const end = Clock ? Clock + ClockSize : nullptr;
        return std::all_of(Clock, end, [](uint8_t b) { return b == 0xFF; }) ? vector<uint8_t>() : vector<uint8_t>(Clock, end);
    }
    uint8_t* Clock = nullptr; // behind the cartridge's RAM, in the same save
};
class Msu1
{
public:
    uint8_t Read(uint16_t) { return 0; }
    void Write(uint16_t, uint8_t) {}
};

// ---- settings: a console as it left the factory, with empty memory ----
class EmuSettings
{
public:
    EmuSettings() { _snes.DisableFrameSkipping = true; }
    SnesConfig& GetSnesConfig() { return _snes; }
    uint32_t GetEmulationSpeed() { return 100; }
    uint32_t GetRandomValue(uint32_t) { return 0; }
    bool GetRandomBool() { return false; }

private:
    SnesConfig _snes;
};

enum class RomFormat { Sfc, Gb };
struct RomInfo
{
    RomFormat Format = RomFormat::Sfc;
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
    vector<uint16_t> Picture; // 5 bits each, red lowest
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
    Debugger* InternalGetDebugger() { return &_debugger; }
    RomInfo& GetRomInfo() { return _rom; }
    bool IsDebugging() { return false; }
    void BreakIfDebugging(CpuType, BreakSource) {}
    BatteryManager* GetBatteryManager() { return &_battery; }
    void ProcessEvent(EventType, std::optional<CpuType> = std::nullopt) {}
    void RegisterMemory(MemoryType type, void* data, uint32_t size) // the Super FX tells where its RAM is: that is the save
    {
        if (type == MemoryType::GsuWorkRam)
            ChipRam = (uint8_t*)data, ChipRamSize = size;
    }
    template <CpuType> void ProcessInstruction() {}
    template <CpuType> void ProcessPpuCycle() {}
    template <CpuType> void ProcessMemoryRead(uint32_t, uint8_t&, MemoryOperationType) {}
    template <CpuType> bool ProcessMemoryWrite(uint32_t, uint8_t&, MemoryOperationType) { return true; }
    template <CpuType, typename T> void ProcessPpuWrite(uint32_t, T&, MemoryType) {}
    template <CpuType, typename T> void ProcessPpuRead(uint32_t, T&, MemoryType) {}
    uint8_t* ChipRam = nullptr; // a cartridge chip's own RAM (Super FX), if there is one
    uint32_t ChipRamSize = 0;

private:
    BatteryManager _battery;
    EmuSettings _settings;
    CheatManager _cheats;
    NotificationManager _notes;
    RewindManager _rewind;
    VideoDecoder _picture;
    VideoRenderer _renderer;
    Debugger _debugger;
    RomInfo _rom;
};

// ---- compiled code: from a place in a program to the rows of a table that begin there ----
template <class Block> class CodeTable
{
public:
    // Takes the rows `good` agrees to; says how many. The table stays the caller's and has to live as long as this.
    template <class Good> uint32_t Use(const Block* rows, uint32_t count, Good good)
    {
        uint32_t size = 16, taken = 0;
        while (size < 2 * count)
            size *= 2;
        _rows = rows;
        _first.assign(size, 0);
        _next.assign(count, 0);
        for (uint32_t i = count; i--;)
            if (good(rows[i]))
            {
                uint32_t& first = _first[Slot(rows[i].addr)];
                _next[i] = first;
                first = i + 1;
                taken++;
            }
        return taken;
    }
    const Block* Rows() const { return _rows; }
    const Block* Find(uint32_t addr) const { return _rows ? Same(_first[Slot(addr)], addr) : nullptr; }
    const Block* Next(const Block* b) const { return Same(_next[b - _rows], b->addr); }

private:
    uint32_t Slot(uint32_t addr) const { return (addr * 0x9E3779B1u >> 7) & (uint32_t)(_first.size() - 1); }
    const Block* Same(uint32_t i, uint32_t addr) const
    {
        while (i && _rows[i - 1].addr != addr)
            i = _next[i - 1];
        return i ? &_rows[i - 1] : nullptr;
    }
    const Block* _rows = nullptr;
    vector<uint32_t> _first, _next; // indices + 1; 0: none
};

struct SnesClock // cpu->user, see snes_code.h
{
    uint64_t now;
    class SnesCpu* cpu;
    class Sa1Cpu* sa1; // set: this is the SA-1's processor (now counts its cycles), and its accesses go there
};

// ---- the main processor's side: RecompArch's 65816 on MesenCE's memory ----
class SnesCpu
{
public:
    explicit SnesCpu(SnesConsole* console) : _console(console) {}
    void PowerOn();
    void Run();                       // a picture
    void Stop() { Cpu.limit = 0; } // after this instruction
    class BaseCartridge* Cartridge();
    void ProcessCpuCycle();
    void Sync();
    // The cartridge's program isn't what the 65816's compiled code was made from, or may stop being it within an instruction:
    // a Super FX runs and owns it, an SA-1's parts are switched, or a transfer is on that can do either (snes_machine.cpp)
    bool MustInterpret() const;
    uint64_t GetCycleCount() { return _cycles; }
    void SetNmiFlag(uint8_t delay) { _nmi_delay = delay; }
    void SetIrqSource(SnesIrqSource s) { _irq |= (uint8_t)s; }
    void ClearIrqSource(SnesIrqSource s) { _irq &= ~(uint8_t)s; }
    SnesMemoryManager* Memory = nullptr;
    W65816 Cpu = {};
    CodeTable<W65816Block> Code;
    std::unordered_set<uint32_t> Missed;
    SnesCounts* Counts = nullptr;

private:
    SnesConsole* _console;
    SnesDmaController* _dma = nullptr;
    uint64_t _cycles = 0; // each one, whatever it takes: the multiplier counts them
    uint8_t _irq = 0, _nmi_delay = 0;
    bool _transfer_next = false; // a transfer was asked for before the last cycle: it starts in the next one
    SnesClock _clock = {};
    uint32_t _back[8] = {}, _backs = 0; // where the last interrupts came
};

// ---- the SA-1's processor: RecompArch's 65816 once more, in the place of MesenCE's Sa1Cpu ----
// MesenCE's Sa1 (registers, wiring, DMA, arithmetic, character conversion; unchanged) asks this of its processor, and runs it
// from SnesMemoryManager's clock (BaseCartridge::SyncCoprocessors) until its cycles reach half the master clock: the SA-1 runs
// at 10.74 MHz. Its accesses cost what MesenCE's Sa1Cpu::ProcessCpuCycle charges: 1 cycle, BW-RAM 2, more when the main
// processor is on the same memory. Interpreted only, so far.
class Sa1Cpu : public ISerializable
{
public:
    static constexpr uint32_t NmiVector = 0x00FFEA, ResetVector = 0x00FFFC, IrqVector = 0x00FFEE;
    Sa1Cpu(Sa1* sa1, Emulator*) : _sa1(sa1) {}
    void PowerOn();
    void Reset();
    void Exec(); // one instruction, or one cycle of WAI or STP
    uint64_t GetCycleCount() const { return _clock.now; }
    template <uint64_t count> void IncreaseCycleCount() { _clock.now += count; }
    void IncreaseCycleCount(uint64_t count) { _clock.now += count; }
    void SetNmiFlag(uint8_t delay) { _nmi_delay = delay; }
    void SetIrqSource(SnesIrqSource s) { _irq |= (uint8_t)s; }
    void ClearIrqSource(SnesIrqSource s) { _irq &= ~(uint8_t)s; }
    SnesCpuState& GetState() { return _debug; } // (for MesenCE's debugger; nothing fills it)
    void Serialize(Serializer&) override {}     // (save states: not yet, as for the rest of the machine)
    // the 65816's bus (snes_cpu_rd and the others in snes_machine.cpp come here for this processor)
    uint32_t Read(uint32_t addr);
    void Write(uint32_t addr, uint8_t value);
    void Idle();
    void Sync() { Cpu.irq_line = _irq != 0; }
    W65816 Cpu = {};

private:
    void Cycle();
    Sa1* _sa1;
    SnesClock _clock = {};
    uint8_t _irq = 0, _nmi_delay = 0;
    uint32_t _vector = 0; // the interrupt being taken reads its address here: from the SA-1's registers, see Exec
    SnesCpuState _debug = {};
};

// ---- the sound side: RecompArch's SPC700, the ports, the timers, and MesenCE's sound chip ----
class Spc
{
public:
    explicit Spc(SnesConsole* console);
    ~Spc();
    void Run(); // up to the main processor's time
    void SetSpcState(bool) {} // (for overclocking)
    uint8_t CpuReadRegister(uint16_t addr);
    void CpuWriteRegister(uint32_t addr, uint8_t value);
    uint8_t DspReadRam(uint16_t addr) { return Ram[addr]; }
    void DspWriteRam(uint16_t addr, uint8_t value)
    {
        if (Compiled(addr) && Ram[addr] != value)
            Changed(addr);
        Ram[addr] = value;
    }
    void ProcessEndFrame();

    uint8_t Read(uint16_t addr);
    void Write(uint16_t addr, uint8_t value);
    void Idle();
    void Begin(uint16_t at); // an instruction
    void UseCode(const Spc700Block* rows, uint32_t count);
    void Load(uint16_t to, const uint8_t* bytes, uint32_t size, uint16_t entry);

    vector<uint8_t> Ram;
    vector<int16_t> Sound; // left, right, ...; of the last picture's time
    bool Lost = false;        // the sound program jumped into the chip's start-up program, but not to its beginning
    uint64_t HiddenReads = 0; // of the start-up program as data; the answer is 0
    Spc700 Cpu = {};
    CodeTable<Spc700Block> Code;
    vector<uint16_t> Missed;
    SnesCounts* Counts = nullptr;

private:
    struct Registers;
    struct CodeKnown
    {
        uint64_t changes = 0; // when it was last compared
        bool fits = false;
    };
    bool Pass(int32_t addr);
    uint8_t Look(uint16_t addr);
    void Store(uint16_t addr, uint8_t value);
    SnesBootMachine BootSide();
    void Converse(SnesBootReason why);
    void Talk();
    void Changed(uint16_t addr);
    bool Compiled(uint16_t addr) const;
    const Spc700Block* Find(uint16_t at);
    void Miss(uint16_t at);
    SnesConsole* _console;
    unique_ptr<Registers> _regs;
    unique_ptr<Dsp> _dsp;
    double _ratio = 0;
    uint64_t _time = 0, _until = 0; // in halves of a cycle, as MesenCE counts
    SnesBoot _boot = {};
    SnesBootStart _start = {};
    uint32_t _look = 0;                      // cycles until snes_boot.c looks at the ports again
    bool _talking = false, _starting = false; // the start-up conversation; it is over after this look
    vector<CodeKnown> _known;       // for each row of Code
    std::unordered_set<uint64_t> _told;
};

// ---- the cartridge: snes_cartridge.c says what lies where ----
class Gsu;
class BaseCoprocessor;
struct SnesGsuSeen;
class BaseCartridge
{
public:
    ~BaseCartridge();
    void Init(MemoryMappings& map);
    int ProgramByte(uint32_t address) const; // -1: no program there, as snes_cartridge_place() says
    bool GsuHoldsRom() const;                // the Super FX runs with RON set (GsuRomHandler hands the 65816 0s and 1s)
    Sa1* GetSa1() { return _sa1.get(); }
    // The memory manager calls this every two of the master clock's ticks (SnesMemoryManager::Exec): a Super FX or an SA-1
    // catches up
    void SyncCoprocessors()
    {
        if (_gsu)
            RunGsu();
        else if (_sa1)
            RunSa1();
    }
    void RunCoprocessors() {}
    vector<unique_ptr<IMemoryHandler>>& GetPrgRomHandlers() { return _rom; } // the program in 4 KB pages, for the chips
    vector<unique_ptr<IMemoryHandler>>& GetSaveRamHandlers() { return _ram; } // the RAM in 4 KB pages, for the SA-1
    uint8_t* DebugGetPrgRom() { return Program.data(); } // (the SPC7110 unpacks out of it)
    uint32_t DebugGetPrgRomSize() { return (uint32_t)Program.size(); }
    uint8_t* DebugGetSaveRam() { return SaveRam.data(); }
    uint32_t DebugGetSaveRamSize() { return (uint32_t)SaveRam.size(); }
    // A game wrote the registers that move its program (an SA-1's Super MMC 2220-2223, an S-DD1's 4804-4807, an SPC7110's
    // 4831-4833): true while it isn't where it was after the reset, which snes_cartridge_place() describes and the main
    // processor's compiled code was checked against
    void BanksWritten();
    void ClockWritten(uint32_t addr, uint8_t value); // an SPC7110's clock: 4840, 4841
    void ClockLoad();  // before the first picture: the save is there by then
    void ClockSave();  // behind each picture: when the game has set the clock
    bool Banked = false;
    SnesConsole* Console = nullptr; // set by SnesConsole before Init
    void (*GsuWatch)(void*, const struct SnesGsuSeen*) = nullptr; // snes_machine_gsu_watch (tests)
    void* GsuWatchUser = nullptr;
    SnesCartridge Header = {};
    vector<uint8_t> Program, SaveRam;

private:
    void RunGsu();
    void RunSa1();
    void Pages(); // the program and the RAM in 4 KB pages, as MesenCE's chips want them
    vector<unique_ptr<IMemoryHandler>> _pages, _rom, _ram;
    unique_ptr<BaseCoprocessor> _chip; // S-DD1, SPC7110, OBC1: they do something only when they are asked
    uint8_t _clock_step = 0, _clock_mode = 0;
    bool _clock_set = false, _clock_loaded = false;
    unique_ptr<Gsu> _gsu;
    unique_ptr<Sa1> _sa1;
};

// ---- the pads: two ordinary ones ----
class SnesControlManager
{
public:
    explicit SnesControlManager(SnesConsole* console) : _console(console) {}
    uint8_t Read(uint16_t addr, bool forAutoRead = false);
    void Write(uint16_t addr, uint8_t value);
    void SetAutoReadStrobe(bool strobe);
    void SetInputReadFlag() {}
    vector<ControllerData> GetPortStates() { return {}; }
    uint16_t Buttons[2] = {}; // as the console shifts them out, B first = highest bit

private:
    void Latch();
    SnesConsole* _console;
    uint8_t _written = 0;
    bool _auto = false;
    uint16_t _shift[2] = {};
    uint8_t _past[2] = {}; // bits read since the last latch
};

class SnesConsole
{
public:
    explicit SnesConsole(BaseCartridge* cart); // takes it over
    ~SnesConsole();
    void RunFrame();
    void ProcessEndOfFrame(); // the picture chip calls it
    SnesCpu* GetCpu() { return _cpu.get(); }
    SnesPpu* GetPpu() { return _ppu.get(); }
    Spc* GetSpc() { return _spc.get(); }
    BaseCartridge* GetCartridge() { return _cart.get(); }
    SnesMemoryManager* GetMemoryManager() { return _memory.get(); }
    InternalRegisters* GetInternalRegisters() { return _regs.get(); }
    SnesControlManager* GetControlManager() { return _pads.get(); }
    SnesDmaController* GetDmaController() { return _dma.get(); }
    Msu1* GetMsu1() { return nullptr; }
    Emulator* GetEmulator() { return &_rest; }
    uint64_t GetMasterClock();
    uint32_t GetMasterClockRate() { return GetRegion() == ConsoleRegion::Pal ? 21281370 : 21477270; }
    ConsoleRegion GetRegion() { return _cart->Header.pal ? ConsoleRegion::Pal : ConsoleRegion::Ntsc; }
    void InitializeRam(void* data, uint32_t length) { memset(data, 0, length); }

private:
    Emulator _rest;
    unique_ptr<BaseCartridge> _cart;
    unique_ptr<SnesMemoryManager> _memory;
    unique_ptr<InternalRegisters> _regs;
    unique_ptr<SnesPpu> _ppu;
    unique_ptr<SnesControlManager> _pads;
    unique_ptr<SnesDmaController> _dma;
    unique_ptr<Spc> _spc;
    unique_ptr<SnesCpu> _cpu;
    bool _running = false;
};
