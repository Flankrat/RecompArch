// SPDX-License-Identifier: GPL-3.0-or-later
// What MesenCE's WonderSwan chips ask of the rest of MesenCE beside mesen_shared.h: the console's own wiring (WsConsole, the
// processor's side, the buttons) with MesenCE's names and our bodies (ws_machine.cpp). cmake/mesen_ws.cmake makes a header of
// each of MesenCE's names that leads here. WS_MESEN_CPU puts MesenCE's own processor into this console: for comparing only.
#pragma once
#include "mesen_shared.h"
#include "WS/WsTypes.h"
#include <chrono>
using std::chrono::system_clock; // (the clock chip's file says it this way)
#include "ws_machine.h"
#ifndef WS_MESEN_CPU
#include "ws_code.h"
#endif

class WsApu;
class WsCart;
class WsConsole;
class WsDmaController;
class WsEeprom;
class WsMemoryManager;
class WsPpu;
class WsRtc;
class WsSerial;
class WsTimer;

#ifdef WS_MESEN_CPU
#include "WS/WsCpu.h"
#else
struct V30Block;
// RecompArch's V30MZ on MesenCE's memory. The processor counts its own time (Cpu.cycles) and runs ahead of the other chips
// inside an instruction; CatchUp lets them follow. Where one of them stops the processor (copies, sound samples), it gets later.
// Recompiled code runs ahead further: up to the next cycle at which a chip could ask for an interrupt or take time (Quiet).
class WsCpu
{
public:
    WsCpu(Emulator* emu, WsConsole* console, WsMemoryManager* memory);
    void Exec(); // one instruction, or a stretch of recompiled code
    void Wire(WsPpu* ppu, WsDmaController* dma, WsSerial* serial, const vector<uint8_t>& rom); // once the other chips are there
    uint32_t SetCode(const V30Block* blocks, uint32_t count);
    void Mapped(); // what the processor sees where may have changed
    void (*OnMissed)(void* user, uint32_t place, uint16_t ip) = nullptr;
    void* MissedUser = nullptr;
    WsMachineTime Time = {};
    void IncCycleCount() { _now++; } // WsMemoryManager::Exec: a cycle for all chips
    uint64_t GetCycleCount() { return _now; }
    WsCpuState& GetState() { return _state.CS = Cpu.s[V30_CS], _state; } // asked for the segment only
    bool IsPowerOff() { return _off; }
    V30 Cpu = {};

    uint32_t Read(uint32_t addr, bool word);
    void Write(uint32_t addr, uint32_t value, bool word);
    uint32_t In(uint32_t port, bool word);
    void Out(uint32_t port, uint32_t value, bool word);
    WsMemoryManager* Memory() { return _memory; }

    // what Cpu.user points to (a plain struct, so that a pointer to it is one to the WsCodeBus it begins with)
    struct Bus
    {
        WsCodeBus code;
        WsCpu* cpu;
    };

private:
    void CatchUp(uint64_t behind);
    void Later(uint64_t cycles);
    uint64_t Quiet();
    bool Place(uint32_t& place) const;
    const V30Block* Find(uint32_t place) const;
    bool QueueIsRight();
    WsMemoryManager* _memory;
    WsConsole* _console;
    WsPpu* _ppu = nullptr;
    WsDmaController* _dma = nullptr;
    WsSerial* _serial = nullptr;
    const uint8_t* _rom = nullptr;
    uint32_t _rom_size = 0;
    Bus _bus = {};
    const V30Block* _blocks = nullptr;
    vector<uint32_t> _index; // where in _blocks, + 1: open addressing by place and offset
    bool _missing = false;   // the last jump led to code that isn't recompiled
    bool _remapped = false;  // the bytes fetched ahead may come from what was mapped before
    uint32_t _left[8] = {};  // where interrupts came in last (segment, offset): coming back there is no jump
    uint32_t _left_at = 0;
    WsCpuState _state = {};
    uint64_t _now = 0;
    bool _off = false;
};
#endif

class WsControlManager
{
public:
    explicit WsControlManager(WsConsole* console) : _console(console) {}
    uint8_t Read();
    void Write(uint8_t value) { _select = value & 0x70; }
    void SetInputReadFlag() {}
    void TriggerKeyIrq();
    void UpdateInputState(uint16_t held);
    vector<ControllerData> GetPortStates() { return {}; }

private:
    WsConsole* _console;
    uint16_t _held = 0;
    uint8_t _select = 0, _before = 0;
    bool _irq = false;
};

class WsConsole
{
public:
    WsConsole(const uint8_t* file, size_t length, const std::map<string, vector<uint8_t>>& kept, bool color);
    ~WsConsole();
    void RunFrame(uint16_t held);
    void SaveBattery();
    void ProcessEndOfFrame();
    bool IsColorMode();
    bool IsColorModel() { return _color; }
    bool IsPowerOff() { return _cpu->IsPowerOff(); }
    bool HasBootRom() { return false; }
    bool IsVertical() { return _vertical; }
    // Headphones are plugged in, for their full sound. But a program that feeds the speaker alone would be silent with them, and on
    // a console without them it isn't: the player hears the speaker then. The program itself (AsksPort) always sees headphones.
    WsAudioMode GetAudioMode();
    bool AsksPort = false;
    WsModel GetModel() { return _color ? WsModel::Color : WsModel::Monochrome; }
    uint64_t GetMasterClock() { return _cpu->GetCycleCount(); }
    uint64_t GetCartridgeClock() { return _cpu->GetCycleCount() / 8; } // 384 kHz
    Emulator* GetEmulator() { return &_rest; }
    WsCpu* GetCpu() { return _cpu.get(); }
    WsPpu* GetPpu() { return _ppu.get(); }
    WsApu* GetApu() { return _apu.get(); }
    WsMemoryManager* GetMemoryManager() { return _memory.get(); }
    WsControlManager* GetControlManager() { return _buttons.get(); }
    vector<uint8_t>& WorkRam() { return _work; }

private:
    Emulator _rest;
    bool _color, _vertical;
    uint16_t _input = 0;
    vector<uint8_t> _rom, _work, _save, _own_eeprom, _eeprom;
    unique_ptr<WsMemoryManager> _memory;
    unique_ptr<WsCpu> _cpu;
    unique_ptr<WsControlManager> _buttons;
    unique_ptr<WsTimer> _timer;
    unique_ptr<WsDmaController> _dma;
    unique_ptr<WsSerial> _serial;
    unique_ptr<WsPpu> _ppu;
    unique_ptr<WsApu> _apu;
    unique_ptr<WsEeprom> _own_keeper, _keeper;
    unique_ptr<WsRtc> _clock;
    unique_ptr<WsCart> _cart;
};
