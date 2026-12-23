// SPDX-License-Identifier: GPL-3.0-or-later
// What MesenCE's NES chips ask of the rest of MesenCE beside mesen_shared.h: the console's own wiring (NesConsole, the
// processor's side, the pads, the mixer) with MesenCE's names and our bodies (nes_machine.cpp), and empty ones for
// what RecompArch leaves out. cmake/mesen_nes.cmake makes a header of each of MesenCE's names that leads here.
#pragma once
#include "mesen_shared.h"
#include "NES/INesMemoryHandler.h"
#include "NES/NesConstants.h"
#include "NES/NesTypes.h"
#include "Utilities/Audio/blip_buf.h"
extern "C"
{
#include "nes/nes_file.h"
}
#include "m6502/m6502_state.h"
#include "nes_code.h"

class BaseMapper;
class BaseNesPpu;
class NesApu;
class NesConsole;
class NesMemoryManager;
class NesSoundMixer;
struct RenderedFrame;

// ---- left out ----
class Epsm : public INesMemoryHandler, public ISerializable // a sound chip some people add to the console's expansion port
{
public:
    Epsm(Emulator*, NesConsole*, vector<uint8_t>&) {}
    void GetMemoryRanges(MemoryRanges&) override {}
    uint8_t ReadRam(uint16_t) override { return 0; }
    void WriteRam(uint16_t, uint8_t) override {}
    void Exec() {}
    void Reset() {}
    void OnRegionChanged() {}
    void Serialize(Serializer&) override {}
};
class FirmwareHelper
{
public:
    static bool LoadYmf288AdpcmRom(Emulator*, vector<uint8_t>&) { return false; }
};
namespace FolderUtilities
{
    inline string GetSaveFolder() { return ""; }
    inline string GetFilename(const string& s, bool) { return s; }
    inline string CombinePath(const string&, const string& s) { return s; }
}
// MesenCE's file with the program in it; it looks there only to write a changed copy of a game file
struct VirtualFile
{
    operator string() const { return ""; }
    bool ReadFile(vector<uint8_t>&) { return false; }
};
enum class RomFormat { Unknown, iNes };
struct RomInfo
{
    VirtualFile RomFile;
    RomFormat Format = RomFormat::iNes;
};
struct VideoMergeResult // two consoles in one arcade cabinet
{
    RenderedFrame Frame;
};
class AvMergeUtilities
{
public:
    static VideoMergeResult MergeFrames(RenderedFrame& f, uint16_t*) { return {f}; }
};
class NesDefaultVideoFilter // colours: nes_machine_colours
{
public:
    static uint32_t GetDefaultPixelBrightness(uint16_t, PpuModel) { return 0; }
};

// ---- the processor's side: RecompArch's 6502 on MesenCE's memory ----
class NesCpu
{
public:
    static constexpr uint16_t NMIVector = 0xFFFA, ResetVector = 0xFFFC, IRQVector = 0xFFFE;
    explicit NesCpu(NesConsole* console);
    void Reset(bool soft, ConsoleRegion region);
    void Exec(); // one instruction, or a piece of compiled code
    void SetMasterClockDivider(ConsoleRegion region);

    uint64_t GetCycleCount() { return _cycles; }
    void SetNmiFlag() { _nmi_line = true; }
    void ClearNmiFlag() { _nmi_line = false; }
    void SetIrqMask(uint8_t mask) { _irq_mask = mask; }
    void SetIrqSource(IRQSource s) { _irq |= (uint8_t)s; }
    bool HasIrqSource(IRQSource s) { return _irq & (uint8_t)s; }
    void ClearIrqSource(IRQSource s) { _irq &= ~(uint8_t)s; }
    void RunDMATransfer(uint8_t page) { _sprites = true, _sprite_page = page, _halt = true; }
    void StartDmcTransfer() { _sample = _dummy = _halt = true; }
    void StopDmcTransfer();
    bool IsCpuWrite() { return _writing; }
    bool IsDmcDma() { return _sample_read; }

    size_t AddCode(const M6502Block* blocks, size_t count); // returns how many places have code now
    uint8_t Read(uint16_t addr, bool opcode = false);
    void Write(uint16_t addr, uint8_t value);

    struct Bus : NesCodeBus
    {
        NesCpu* side;
    } bus;
    M6502 Cpu = {};
    std::unordered_map<uint64_t, const M6502Block*> Blocks; // place << 32 | address
    std::unordered_set<uint64_t> Missed;
    NesMachineTime Time = {};
    void (*Watch)(void* user, uint64_t cycle, uint16_t addr, uint8_t value, int write) = nullptr;
    void* WatchUser = nullptr;

private:
    void Begin(bool read);
    void End(bool read);
    void Halted(uint16_t addr);
    uint8_t HaltedRead(uint16_t addr, bool inside);
    NesConsole* _console;
    const M6502Block* _running = nullptr;
    uint64_t _clock = 0, _cycles = 0;
    uint32_t _picture = 0;
    uint8_t _before = 6, _after = 6; // the picture chip's clocks before and after a cycle's access
    uint8_t _irq = 0, _irq_mask = 0xFF, _sprite_page = 0;
    bool _nmi_line = false, _nmi_was = false, _nmi = false;
    bool _halt_at_opcode = false; // a European console: copies begin only where the processor reads an opcode
    bool _halt = false, _sprites = false, _sample = false, _abort = false, _dummy = false, _writing = false, _sample_read = false;
};

// ---- two ordinary pads ----
class DatachBarcodeReader;
class NesControlManager : public INesMemoryHandler
{
public:
    explicit NesControlManager(NesConsole* console) : _console(console) {}
    void GetMemoryRanges(MemoryRanges& ranges) override
    {
        ranges.AddHandler(MemoryOperation::Read, 0x4016, 0x4017);
        ranges.AddHandler(MemoryOperation::Write, 0x4016);
    }
    uint8_t ReadRam(uint16_t addr) override;
    void WriteRam(uint16_t addr, uint8_t value) override;
    uint8_t GetOpenBusMask(uint8_t) { return 0xE0; }
    void UpdateControlDevices() {}
    void UpdateInputState() { memcpy(_held, Buttons, 2); }
    vector<ControllerData> GetPortStates() { return {}; }
    template <typename T> void AddSystemControlDevice(const T&) {}
    bool HasPendingWrites() { return _pending != 0; }
    void ProcessWrites();
    uint8_t Buttons[2] = {}; // for the coming picture: A = 1, B, Select, Start, up, down, left, right = 80
    bool Connected[2] = {true, true};

private:
    NesConsole* _console;
    uint8_t _held[2] = {}, _shift[2] = {}, _last[2] = {}, _value = 0, _pending = 0;
    uint64_t _when[2] = {};
    uint16_t _where = 0;
    bool _strobe = false;
};

// ---- the mixer ----
class NesSoundMixer
{
public:
    static constexpr uint32_t CycleLength = 10000; // MesenCE's sound chip hands over that many cycles at most
    explicit NesSoundMixer(NesConsole* console);
    ~NesSoundMixer();
    void SetRegion(ConsoleRegion region);
    void Reset();
    void AddDelta(AudioChannel channel, uint32_t time, int16_t delta);
    void PlayAudioBuffer(uint32_t time);
    vector<int16_t> Sound; // of the last picture's time

private:
    int Mixed();
    blip_t* _steps;
    vector<uint32_t> _times;
    int16_t _change[11][CycleLength] = {}, _level[11] = {}, _before = 0;
};

class NesConsole
{
public:
    explicit NesConsole(unique_ptr<BaseMapper> board, struct RomData& data, const std::map<string, vector<uint8_t>>& kept);
    ~NesConsole();
    void RunFrame();
    void Reset();
    void ProcessCpuClock();
    uint8_t GetOpenBus();
    Emulator* GetEmulator() { return &_rest; }
    NesConfig& GetNesConfig() { return _rest.GetSettings()->GetNesConfig(); }
    NesCpu* GetCpu() { return _cpu.get(); }
    BaseNesPpu* GetPpu() { return _ppu.get(); }
    NesApu* GetApu() { return _apu.get(); }
    NesMemoryManager* GetMemoryManager() { return _memory.get(); }
    BaseMapper* GetMapper() { return _board.get(); }
    NesSoundMixer* GetSoundMixer() { return _mixer.get(); }
    NesControlManager* GetControlManager() { return _pads.get(); }
    Epsm* GetEpsm() { return nullptr; }
    NesConsole* GetVsMainConsole() { return nullptr; } // the arcade cabinets with two consoles
    NesConsole* GetVsSubConsole() { return nullptr; }
    bool IsVsMainConsole() { return true; }
    void SetNextFrameOverclockStatus(bool) {}
    ConsoleRegion GetRegion() { return _region; }
    uint64_t GetMasterClock() { return _cpu->GetCycleCount(); }
    uint32_t GetMasterClockRate() { return NesConstants::GetClockRate(_region); }
    void InitializeRam(void* data, uint32_t length) { memset(data, 0, length); }

private:
    Emulator _rest;
    ConsoleRegion _region;
    unique_ptr<BaseMapper> _board;
    unique_ptr<NesSoundMixer> _mixer;
    unique_ptr<NesMemoryManager> _memory;
    unique_ptr<NesCpu> _cpu;
    unique_ptr<NesApu> _apu;
    unique_ptr<NesControlManager> _pads;
    unique_ptr<BaseNesPpu> _ppu;
};

unique_ptr<BaseMapper> nes_board(const struct RomData& data); // nes_boards.cpp; null: not known
