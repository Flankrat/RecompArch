// SPDX-License-Identifier: GPL-3.0-or-later
// ws_machine.h: the wiring between MesenCE's WonderSwan chips and RecompArch's V30MZ.
// MesenCE: Copyright (C) 2014-2026 Sour, 2026 contributors, GPL-3.0-or-later (CREDITS.md).
// Derived from MesenCE b21adf2: when the processor and the other chips meet (WsCpu.cpp, WsMemoryManager.h) and what the
// buttons answer (WsControlManager.cpp). Modified for RecompArch: MesenCE's processor isn't in it. Its WsConsole.cpp is not
// downloaded; facts about the start state were looked up in it (InitPostBootRomState). What a cartridge's last bytes mean
// and how the start-up program leaves the ports: WSdev wiki.
#include "ws_rest.h"
#include "WS/APU/WsApu.h"
#include "WS/Carts/WsCart.h"
#include "WS/Carts/WsCartBandai2001.h"
#include "WS/Carts/WsCartBandai2003.h"
#include "WS/Carts/WsRtc.h"
#include "WS/WsDmaController.h"
#include "WS/WsEeprom.h"
#include "WS/WsMemoryManager.h"
#include "WS/WsPpu.h"
#include "WS/WsSerial.h"
#include "WS/WsTimer.h"

#ifndef WS_MESEN_CPU
// ---- the processor's side ----
// (the interpreter's accesses go straight to WsCpu; recompiled code comes to the same functions through ws_code.h)
#define WS_BUS(c) ((const WsCodeBus*)(c)->user)
#define V30_RD8(c, a) (Side(c)->Read(a, false))
#define V30_RD16(c, a) (Side(c)->Read(a, true))
#define V30_WR8(c, a, v) (Side(c)->Write(a, v, false))
#define V30_WR16(c, a, v) (Side(c)->Write(a, v, true))
#define V30_FETCH(c, a) (ws_code_fetch(WS_BUS(c), a))
#define V30_WORD_BUS(c, a) (WS_BUS(c)->wide[(a) >> 16 & 15])
#define V30_WAITS(c, a) (WS_BUS(c)->waits[(a) >> 16 & 15])
#define V30_IN8(c, p) (Side(c)->In(p, false))
#define V30_IN16(c, p) (Side(c)->In(p, true))
#define V30_OUT8(c, p, v) (Side(c)->Out(p, v, false))
#define V30_OUT16(c, p, v) (Side(c)->Out(p, v, true))
#define V30_WORD_PORT(c, p) ((p) < 0xC0)
#define V30_VECTOR(c) (Side(c)->Memory()->GetIrqVector())
static inline WsCpu* Side(V30* c) { return ((WsCpu::Bus*)c->user)->cpu; }
#include "v30mz/v30mz_blocks.h"
#include "v30mz_interp.inc"

WsCpu::WsCpu(Emulator*, WsConsole* console, WsMemoryManager* memory) : _memory(memory), _console(console)
{
    // the Color's processor leaves another zero flag after a multiplication (MesenCE: WsCpu::MulUnsigned, IsColorModel)
    Cpu.color = console->IsColorModel();
    // MesenCE's power-on values (WsCpu.cpp's constructor: what the processor holds before any start-up program runs), not
    // the state a start-up program leaves behind; the ports are set below as the WSdev wiki says that program leaves them
    Cpu.s[V30_CS] = 0xFFFF;
    Cpu.r[V30_BX] = 0x1C00, Cpu.r[V30_CX] = 4, Cpu.r[V30_SP] = 0x2000, Cpu.r[V30_DI] = 0x6FFF;
    Cpu.md = 1;
    Cpu.quiet_irq = Cpu.quiet_trap = UINT64_MAX;
    _bus.cpu = this;
    _bus.code.read = [](V30* c, uint32_t addr, int word) { return Side(c)->Read(addr, word); };
    _bus.code.write = [](V30* c, uint32_t addr, uint32_t value, int word) { Side(c)->Write(addr, value, word); };
    _bus.code.in = [](V30* c, uint32_t port, int word) { return Side(c)->In(port, word); };
    _bus.code.out = [](V30* c, uint32_t port, uint32_t value, int word) { Side(c)->Out(port, value, word); };
    _bus.code.vector = [](V30* c) -> uint32_t { return Side(c)->Memory()->GetIrqVector(); };
    Cpu.user = &_bus;
    v30_flush(&Cpu);
}
void WsCpu::Wire(WsPpu* ppu, WsDmaController* dma, WsSerial* serial, const vector<uint8_t>& rom)
{
    _ppu = ppu, _dma = dma, _serial = serial, _rom = rom.data(), _rom_size = (uint32_t)rom.size();
    Mapped();
}
void WsCpu::Mapped()
{
    for (uint32_t k = 0; k < 256; k++)
    {
        const uint32_t addr = k << 12;
        // (GetAbsoluteAddress takes the Color's upper 48 KB for there even while they are switched off)
        const AddressInfo at = _memory->GetAbsoluteAddress(addr);
        const bool off = addr >= 0x4000 && addr < 0x10000 && !_memory->IsColorEnabled();
        const ConsoleMemoryInfo from = _console->GetEmulator()->GetMemory(at.Type);
        _bus.code.pages[k] = off || at.Address < 0 || !from.Memory ? nullptr : (const uint8_t*)from.Memory + at.Address;
    }
    for (uint32_t k = 0; k < 16; k++)
        _bus.code.waits[k] = _memory->GetWaitStates(k << 16), _bus.code.wide[k] = _memory->IsWordBus(k << 16);
    _remapped = true;
}

// Something took cycles away from the processor. What it was told to do at exactly this moment moves with it.
void WsCpu::Later(uint64_t cycles)
{
    if (Cpu.quiet_irq == Cpu.cycles)
        Cpu.quiet_irq += cycles;
    if (Cpu.quiet_trap == Cpu.cycles)
        Cpu.quiet_trap += cycles;
    Cpu.cycles += cycles;
}
void WsCpu::CatchUp(uint64_t behind)
{
    while (_now + behind < Cpu.cycles)
    {
        const uint64_t before = _now;
        _memory->Exec(); // one cycle; a sound sample's copy in it takes more
        if (_now - before > 1)
            Later(_now - before - 1);
    }
}
// An access is the last cycle so far: MesenCE's functions run that cycle themselves, and then the access.
uint32_t WsCpu::Read(uint32_t addr, bool word)
{
    CatchUp(1);
    const uint16_t seg = (addr >> 4) & 0xF000;
    const uint32_t v = word ? _memory->Read<uint16_t>(seg, (uint16_t)addr) : _memory->Read<uint8_t>(seg, (uint16_t)addr);
    Later(_now - Cpu.cycles);
    return v;
}
void WsCpu::Write(uint32_t addr, uint32_t value, bool word)
{
    CatchUp(1);
    const uint16_t seg = (addr >> 4) & 0xF000;
    if (word)
        _memory->Write<uint16_t>(seg, (uint16_t)addr, (uint16_t)value);
    else
        _memory->Write<uint8_t>(seg, (uint16_t)addr, (uint8_t)value);
    Later(_now - Cpu.cycles);
}
uint32_t WsCpu::In(uint32_t port, bool word)
{
    CatchUp(1);
    _console->AsksPort = true;
    const uint32_t v = word ? _memory->ReadPort<uint16_t>((uint16_t)port) : _memory->ReadPort<uint8_t>((uint16_t)port);
    _console->AsksPort = false;
    Later(_now - Cpu.cycles);
    return v;
}
void WsCpu::Out(uint32_t port, uint32_t value, bool word)
{
    // port 06h, how many sprites are drawn: the console holds 128, and MesenCE's WsPpu takes a larger number as it is and reads
    // past the end of its list. So 128 is the most it is given. (A word to 05h comes here as two bytes: v30_out16.)
    if (port == 0x06 && (value & 0xFF) > 128)
        value = (value & ~0xFFu) | 128;
    CatchUp(1);
    if (word)
        _memory->WritePort<uint16_t>((uint16_t)port, (uint16_t)value);
    else
        _memory->WritePort<uint8_t>((uint16_t)port, (uint8_t)value);
    Later(_now - Cpu.cycles); // (a copy it has started stops the processor)
    // the ports that say what is mapped where and how fast it is: 60h, A0h and the cartridge's banks
    for (const uint32_t p : {port & 0xFF, (port + (word ? 1 : 0)) & 0xFF})
        if (p == 0x60 || p == 0xA0 || (p >= 0xC0 && p < 0xC4) || (p >= 0xCE && p < 0xD6))
        {
            Mapped();
            break;
        }
    Cpu.limit = 0; // nearly every port can change when the next interrupt comes: recompiled code comes back here first
}

#ifdef WS_TRACE_OPS
// comparisons only (built with -DWS_TRACE_OPS): called before every step that isn't asleep, to print where it is
void (*ws_trace_op)(const V30*) = nullptr;
#endif
// How long nothing can ask for an interrupt or take the processor's time, in cycles from _now, at least 1. The picture chip counts
// lines, their timer and the pictures in two of a line's 256 cycles; those are where all interrupts come from but the serial line's,
// which is due so many clocks after a byte was sent (WsSerial::UpdateState).
uint64_t WsCpu::Quiet()
{
    const uint32_t cycle = _ppu->GetCycle();
    uint64_t quiet = cycle <= 224 ? 225 - cycle : 256 - cycle;
    if (_dma->GetState().SdmaEnabled) // a sample is copied at clock 116 of the sound chip's 128, which are a line's, or one behind
        quiet = std::min<uint64_t>(quiet, cycle % 128 < 114 ? 114 - cycle % 128 : cycle % 128 < 118 ? 1 : 128 + 114 - cycle % 128);
    const WsSerialState& line = _serial->GetState();
    if (line.HasSendData && (_memory->GetState().EnabledIrqs & (uint8_t)WsIrqSource::UartSendReady))
    {
        const uint64_t sent = line.SendClock + (line.HighSpeed ? 800 : 3200) + 1;
        quiet = std::min<uint64_t>(quiet, sent > _now ? sent - _now : 1);
    }
    return quiet;
}
// Where in the cartridge's file the processor is; false: not in it
bool WsCpu::Place(uint32_t& place) const
{
    const uint32_t addr = v30_code_addr(&Cpu);
    const uint8_t* page = _bus.code.pages[addr >> 12];
    if (!page || page < _rom || page >= _rom + _rom_size)
        return false;
    place = (uint32_t)(page - _rom) + (addr & 0xFFF);
    return true;
}
static uint32_t Slot(uint32_t place, uint16_t ip) { return (uint32_t)((place * 0x9E3779B97F4A7C15ull ^ ip * 0xC2B2AE3D27D4EB4Full) >> 32); }
uint32_t WsCpu::SetCode(const V30Block* blocks, uint32_t count)
{
    _blocks = blocks;
    _index.clear();
    if (!count)
        return 0;
    size_t size = 16;
    while (size < (size_t)count * 2)
        size *= 2;
    _index.assign(size, 0);
    uint32_t taken = 0;
    for (uint32_t k = 0; k < count; k++)
    {
        const V30Block& b = blocks[k];
        if (!b.run || b.first >= _rom_size || b.size > _rom_size || b.addr >= _rom_size)
            continue;
        size_t at = Slot(b.addr, b.ip) & (size - 1);
        while (_index[at])
            at = (at + 1) & (size - 1);
        _index[at] = k + 1, taken++;
    }
    return taken;
}
const V30Block* WsCpu::Find(uint32_t place) const
{
    if (_index.empty())
        return nullptr;
    for (size_t at = Slot(place, Cpu.ip) & (_index.size() - 1); _index[at]; at = (at + 1) & (_index.size() - 1))
    {
        const V30Block& b = _blocks[_index[at] - 1];
        if (b.addr != place || b.ip != Cpu.ip)
            continue;
        // A function that goes on into the next 64 KB of the file may only run where that follows in memory too: not from the
        // two windows of one bank each
        const uint32_t addr = v30_code_addr(&Cpu);
        const bool alone = b.first >> 16 == (b.first + b.size - 1) >> 16;
        return alone || addr >= 0x40000 ? &b : nullptr;
    }
    return nullptr;
}
// A bank was switched, and the processor still holds bytes it fetched before: is that what lies there now?
bool WsCpu::QueueIsRight()
{
    if (_remapped)
        for (uint32_t k = 0; k < Cpu.q_size; k++)
            if (Cpu.q_data[(Cpu.ip + k) & 15] != ws_code_fetch(&_bus.code, (((uint32_t)Cpu.q_cs << 4) + (uint16_t)(Cpu.ip + k)) & 0xFFFFF))
                return false;
    _remapped = false;
    return true;
}
void WsCpu::Exec()
{
    const uint64_t from = Cpu.cycles;
    Cpu.irq = !_off && _memory->HasPendingIrq();
    // (from here, not from behind an interrupt: that may take the console over the end of a picture, where RunFrame has to stop)
    const uint64_t until = _now + Quiet();
    // an interrupt is taken here, not in v30_step, so that its handler's first instruction can already be recompiled code
    if (Cpu.irq && Cpu.intf && Cpu.quiet_irq != Cpu.cycles)
    {
        Cpu.halted = 0;
        const uint32_t vector = V30_VECTOR(&Cpu);
        Cpu.ip = (uint16_t)(Cpu.ip - Cpu.prefixes);
        _left[_left_at++ % 8] = (uint32_t)Cpu.s[V30_CS] << 16 | Cpu.ip;
        v30_interrupt(&Cpu, vector);
    }
    uint64_t* who = nullptr;
    if (Cpu.halted)
        who = &Time.asleep;
    else if (!_index.empty() || OnMissed)
    {
        uint32_t place;
        if (!Place(place))
            who = &Time.in_ram;
        else
        {
            Cpu.limit = until;
            const V30Block* b = Cpu.repeating || Cpu.q_cs != Cpu.s[V30_CS] ? nullptr : Find(place);
            if (b && v30_can_enter(&Cpu) && QueueIsRight())
            {
                _missing = false;
                b->run(&Cpu);
                CatchUp(0);
                Time.entries++;
                Time.compiled += Cpu.cycles - from;
                Time.all += Cpu.cycles - from;
                return;
            }
            // Nothing was fetched yet: a jump led here. (Back from an interrupt it is no place where code begins.)
            if (!b && !Cpu.q_size && !Cpu.repeating)
            {
                const uint32_t here = (uint32_t)Cpu.s[V30_CS] << 16 | Cpu.ip;
                _missing = std::find(_left, _left + 8, here) == _left + 8;
                if (_missing && OnMissed)
                    OnMissed(MissedUser, place, Cpu.ip);
            }
            if (_missing)
                who = &Time.missed;
        }
    }
    Cpu.limit = Cpu.cycles + 1; // halted: a cycle at a time
#ifdef WS_TRACE_OPS
    if (ws_trace_op && !Cpu.halted)
        ws_trace_op(&Cpu);
#endif
    v30_step(&Cpu);
    if (Cpu.halted && _memory->IsPowerOffRequested())
        _off = true;
    CatchUp(0);
    Time.all += Cpu.cycles - from;
    if (who)
        *who += Cpu.cycles - from;
}
#endif

// ---- buttons ----
uint8_t WsControlManager::Read()
{
    unsigned v = _select;
    for (int row = 0; row < 3; row++)
        if (_select & 0x10 << row)
            v |= _held >> row * 4 & 15;
    return (uint8_t)v;
}
void WsControlManager::UpdateInputState(uint16_t held)
{
    _held = held;
    const uint8_t now = Read();
    _irq |= (now & ~_before) != 0; // a new one: noticed at the end of the picture
    _before = now;
}
void WsControlManager::TriggerKeyIrq()
{
    if (_irq)
        _console->GetMemoryManager()->SetIrqSource(WsIrqSource::KeyPressed);
    _irq = false;
}

// ---- console ----
WsConsole::WsConsole(const uint8_t* file, size_t length, const std::map<string, vector<uint8_t>>& kept, bool color)
    : _color(color), _work(color ? 0x10000 : 0x4000), _own_eeprom(color ? 0x800 : 0x80)
{
    // the cartridge's end is what the processor sees at FFFFF; its size is taken as the next power of two
    size_t size = 0x10000;
    while (size < length)
        size *= 2;
    _rom.assign(size, 0xFF);
    memcpy(&_rom[size - length], file, length);
    const uint8_t* head = &_rom[size - 16];
    _vertical = head[12] & 1;
    // kept memory by the header's save type; 01h is 256 Kbit = 32 KB (WSdev wiki's header page: "often documented as 64 Kbit")
    static const struct { uint8_t type; uint32_t ram, eeprom; } sizes[] = {{1, 0x8000, 0}, {2, 0x8000, 0}, {3, 0x20000, 0}, {4, 0x40000, 0}, {5, 0x80000, 0},
                                                                           {0x10, 0, 0x80}, {0x20, 0, 0x800}, {0x50, 0, 0x400}};
    for (const auto& s : sizes)
        if (head[11] == s.type)
            _save.resize(s.ram), _eeprom.resize(s.eeprom);

    _rest.GetBatteryManager()->Kept = kept;
    const auto memory = [&](MemoryType type, vector<uint8_t>& v) { _rest.RegisterMemory(type, v.empty() ? nullptr : v.data(), (uint32_t)v.size()); };
    memory(MemoryType::WsPrgRom, _rom);
    memory(MemoryType::WsWorkRam, _work);
    memory(MemoryType::WsCartRam, _save);

    _memory.reset(new WsMemoryManager());
    _cpu.reset(new WsCpu(&_rest, this, _memory.get()));
    _buttons.reset(new WsControlManager(this));
    _timer.reset(new WsTimer());
    _dma.reset(new WsDmaController());
    _serial.reset(new WsSerial(this));
    _ppu.reset(new WsPpu(&_rest, this, _memory.get(), _timer.get(), _work.data()));
    _apu.reset(new WsApu(&_rest, this, _memory.get(), _dma.get()));
    _own_keeper.reset(new WsEeprom(&_rest, this, (WsEepromSize)_own_eeprom.size(), _own_eeprom.data(), true));
    if (!_eeprom.empty())
        _keeper.reset(new WsEeprom(&_rest, this, (WsEepromSize)_eeprom.size(), _eeprom.data(), false));
    const bool second = head[13] == 1; // the later cartridge chip, with a clock
    if (second)
        _clock.reset(new WsRtc(&_rest, this)), _cart.reset(new WsCartBandai2003(_clock.get()));
    else
        _cart.reset(new WsCartBandai2001(_keeper.get()));
    _cart->Init(&_rest, second ? WsCartType::Bandai2003 : WsCartType::Bandai2001, _memory.get(), _rom.data(), (uint32_t)_rom.size(), _save.empty() ? nullptr : _save.data(),
                (uint32_t)_save.size());
    _timer->Init(_memory.get());
    _dma->Init(_memory.get(), _apu.get());
    _memory->Init(&_rest, this, _cpu.get(), _ppu.get(), _buttons.get(), _cart.get(), _timer.get(), _dma.get(), _own_keeper.get(), _apu.get(), _serial.get());
    _own_keeper->LoadBattery();
    _cart->LoadBattery(); // with its own memory chip or clock

    // what the start-up program leaves behind: itself switched off, the cartridge's bus as its header says, the screen on
    if (_color && (head[7] & 1))
        _memory->InternalWritePort(0x60, 0x80, false);
    _memory->InternalWritePort(0xA0, (uint8_t)(1 | (head[12] & 0x0C)), false);
    _memory->InternalWritePort(0x14, 1, false);
    // Greys for a program that sets none of its own, or it would show an empty screen. Not the start-up program's numbers, which
    // nobody here has looked at: ours are the plainest ones, 8 of the 16 shades and 4 of these in every palette, evenly apart.
    static const uint8_t shades[8] = {0, 2, 4, 6, 9, 11, 13, 15}, four[4] = {0, 2, 5, 7};
    for (uint16_t k = 0; k < 4; k++)
        _memory->InternalWritePort(0x1C + k, shades[k * 2] | shades[k * 2 + 1] << 4, false);
    for (uint16_t k = 0; k < 32; k++)
        _memory->InternalWritePort(0x20 + k, four[k % 2 * 2] | four[k % 2 * 2 + 1] << 4, false);
#ifndef WS_MESEN_CPU
    _cpu->Wire(_ppu.get(), _dma.get(), _serial.get(), _rom);
#endif
}
WsConsole::~WsConsole() = default;

WsAudioMode WsConsole::GetAudioMode()
{
#ifndef MESEN_WATCH // (comparisons with MesenCE's processor, which has no AsksPort)
    if (!AsksPort && _apu && _apu->GetState().SpeakerEnabled && !_apu->GetState().HeadphoneEnabled)
        return WsAudioMode::Speakers;
#endif
    return WsAudioMode::Headphones;
}
bool WsConsole::IsColorMode() { return _memory && _memory->IsColorEnabled(); }
void WsConsole::ProcessEndOfFrame()
{
    _apu->PlayQueuedAudio();
    _buttons->UpdateInputState(_input);
}
void WsConsole::RunFrame(uint16_t held)
{
    _rest.GetSoundMixer()->Sound.clear();
    _input = held;
    const uint32_t picture = _ppu->GetFrameCount();
    while (picture == _ppu->GetFrameCount())
        _cpu->Exec();
}
void WsConsole::SaveBattery()
{
    // (an EEPROM carries out a write only when one of its ports is used again: the last word isn't lost if the game never does)
    _own_keeper->ReadPort(4);
    if (_keeper) _keeper->ReadPort(4);
    _own_keeper->SaveBattery();
    _cart->SaveBattery();
}

// ---- ws_machine.h ----
struct WsMachine
{
    unique_ptr<WsConsole> console;
};

WsMachine* ws_machine_new(const uint8_t* file, size_t length, const WsKept* kept, uint32_t parts, int model, const char** why)
{
    *why = nullptr;
    // a cartridge ends with the jump the processor starts with (EA, FFFF:0000)
    if (length < 0x10000 || length > 0x1000000 || length % 0x10000 || file[length - 16] != 0xEA)
        return *why = "This isn't a WonderSwan game file, or it is cut off.", nullptr;
    if (file[length - 3] > 1)
        return *why = "This game's cartridge has hardware that RecompArch doesn't know yet.", nullptr;
    std::map<string, vector<uint8_t>> had;
    for (uint32_t k = 0; k < parts; k++)
        if (kept[k].name && (kept[k].bytes || !kept[k].size)) // a part without a name (or without its bytes) is left out
            had[kept[k].name].assign(kept[k].bytes, kept[k].bytes + kept[k].size);
    auto m = std::make_unique<WsMachine>();
    m->console.reset(new WsConsole(file, length, had, model != WS_MONO || (file[length - 9] & 1)));
    return m.release();
}
void ws_machine_free(WsMachine* m) { delete m; }
void ws_machine_frame(WsMachine* m, uint16_t held) { m->console->RunFrame(held); }
const uint16_t* ws_machine_picture(const WsMachine* m) { return m->console->GetEmulator()->GetVideoDecoder()->Picture.data(); }
int ws_machine_upright(const WsMachine* m) { return m->console->IsVertical(); }
int ws_machine_in_colour(const WsMachine* m) { return m->console->GetPpu()->GetState().Mode != WsVideoMode::Monochrome; }
#ifndef WS_MESEN_CPU
uint32_t ws_machine_code(WsMachine* m, const V30Block* blocks, uint32_t count) { return m->console->GetCpu()->SetCode(blocks, count); }
void ws_machine_on_missed(WsMachine* m, void (*missed)(void* user, uint32_t place, uint16_t ip), void* user)
{
    m->console->GetCpu()->OnMissed = missed;
    m->console->GetCpu()->MissedUser = user;
}
void ws_machine_time(const WsMachine* m, WsMachineTime* t) { *t = m->console->GetCpu()->Time; }
#endif
const int16_t* ws_machine_sound(const WsMachine* m, uint32_t* pairs)
{
    const vector<int16_t>& s = m->console->GetEmulator()->GetSoundMixer()->Sound;
    *pairs = (uint32_t)(s.size() / 2);
    return s.data();
}
int ws_machine_kept(WsMachine* m, uint32_t part, WsKept* kept)
{
    if (!part)
        m->console->SaveBattery();
    for (auto& p : m->console->GetEmulator()->GetBatteryManager()->Kept)
        if (!part--)
            return *kept = {p.first.c_str(), p.second.data(), (uint32_t)p.second.size()}, 1;
    return 0;
}
uint8_t ws_machine_peek(WsMachine* m, uint32_t address)
{
    const vector<uint8_t>& v = m->console->WorkRam();
    return v[address % v.size()];
}
