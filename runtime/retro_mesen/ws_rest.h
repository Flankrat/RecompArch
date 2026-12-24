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
#include "v30mz/v30mz_state.h"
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
// RecompArch's V30MZ on MesenCE's memory. The processor counts its own time (Cpu.cycles) and runs ahead of the other chips
// inside an instruction; CatchUp lets them follow. Where one of them stops the processor (copies, sound samples), it gets later.
class WsCpu
{
public:
    WsCpu(Emulator* emu, WsConsole* console, WsMemoryManager* memory);
    void Exec(); // one instruction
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

private:
    void CatchUp(uint64_t behind);
    void Later(uint64_t cycles);
    WsMemoryManager* _memory;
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
    WsAudioMode GetAudioMode() { return WsAudioMode::Headphones; }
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
