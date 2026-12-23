// SPDX-License-Identifier: GPL-3.0-or-later
// snes_machine.h: the wiring between MesenCE's SNES chips and RecompArch's processors.
// MesenCE: Copyright (C) 2014-2026 Sour, 2026 contributors, GPL-3.0-or-later (CREDITS.md).
// Derived from MesenCE b21adf2: what Core/SNES/SnesConsole.cpp does to start a console and to run a picture,
// SnesCpu.cpp's accesses and its look at the interrupt lines, Spc.cpp's registers, ports and time, and the pads'
// shift registers of SnesControlManager.cpp and SnesController.cpp. Modified for RecompArch: MesenCE's processors are
// not in it, and neither is the 64-byte program that Spc.h holds.
#include "mesen_rest.h"
#include "SNES/DSP/Dsp.h"
#include "SNES/InternalRegisters.h"
#include "SNES/MemoryMappings.h"
#include "SNES/RegisterHandlerA.h"
#include "SNES/RegisterHandlerB.h"
#include "SNES/RomHandler.h"
#include "SNES/SnesDmaController.h"
#include "SNES/SnesMemoryManager.h"
#include "SNES/SnesPpu.h"
#include "SNES/SpcTimer.h"
#include "snes_machine.h"

// ---- main processor ----
static inline SnesCpu* side(W65816* c) { return (SnesCpu*)c->user; }
static uint32_t cpu_read(W65816* c, uint32_t a, MemoryOperationType type)
{
    SnesMemoryManager* m = side(c)->Memory;
    m->SetCpuSpeed(m->GetCpuSpeed(a));
    side(c)->ProcessCpuCycle();
    return m->Read(a, type);
}
static void cpu_write(W65816* c, uint32_t a, uint32_t v)
{
    SnesMemoryManager* m = side(c)->Memory;
    m->SetCpuSpeed(m->GetCpuSpeed(a));
    side(c)->ProcessCpuCycle();
    m->Write(a, (uint8_t)v, MemoryOperationType::Write);
}
static void cpu_idle(W65816* c)
{
    SnesMemoryManager* m = side(c)->Memory;
    m->SetCpuSpeed(6);
    side(c)->ProcessCpuCycle();
    m->IncMasterClock6();
}
// Memory transfers stop the processor in the middle of an instruction, so the time a cycle took is what the console's
// clock says afterwards, not only the access's own 6, 8 or 12.
#define W65816_RD(c, a) cpu_read(c, a, MemoryOperationType::Read)
#define W65816_RD_TIME(c, a, v) ((void)cpu_read(c, a, MemoryOperationType::ExecOperand))
#define W65816_WR(c, a, v) cpu_write(c, a, v)
#define W65816_IDLE(c) cpu_idle(c)
#define W65816_COST(c, a) (side(c)->Memory->GetMasterClock() - (c)->cycles)
#define W65816_COST_IDLE (side(c)->Memory->GetMasterClock() - c->cycles)
#define W65816_SYNC(c) side(c)->Sync()
#define W65816_IMPLEMENT
#include "w65816/w65816_ops.h"
#include "w65816_interp.inc"

void SnesCpu::ProcessCpuCycle()
{
    _cycles++;
    const bool stopped = _dma->HasPendingTransfer() && _dma->ProcessPendingTransfers();
    if (_nmi_delay && --_nmi_delay == 0)
    {
        if (stopped)
            _nmi_delay = 1; // behind a transfer the processor sees it one cycle later
        else
            Cpu.nmi_pending = 1;
    }
}

// The processor looks at the lines before an instruction's last cycle. MesenCE looks as that cycle begins, after a
// transfer that starts there, and then not at all; so a transfer that is about to start hides the lines here too.
void SnesCpu::Sync()
{
    const bool transfer = _dma->HasPendingTransfer();
    Cpu.irq_line = _irq != 0 && !transfer;
    if (_nmi_delay == 1 && !transfer)
        _nmi_delay = 0, Cpu.nmi_pending = 1;
}

void SnesCpu::PowerOn()
{
    Memory = _console->GetMemoryManager();
    _dma = _console->GetDmaController();
    Cpu = {};
    Cpu.user = this;
    Cpu.e = Cpu.i = Cpu.m8 = Cpu.x8 = 1;
    Cpu.s = 0x1FF;
    Cpu.pc = Memory->PeekWord(0xFFFC);
}

void SnesCpu::Exec()
{
    Cpu.cycles = Memory->GetMasterClock();
    w65816_step(&Cpu);
}

// ---- sound side ----
static inline Spc* sound(Spc700* c) { return (Spc*)c->user; }
static inline void sound_idle(Spc700* c, uint32_t n)
{
    while (n--)
        sound(c)->Idle();
}
#define SPC700_RD(c, a) sound(c)->Read((uint16_t)(a))
#define SPC700_RD_TIME(c, a) ((void)sound(c)->Read((uint16_t)(a)))
#define SPC700_WR(c, a, v) sound(c)->Write((uint16_t)(a), (uint8_t)(v))
#define SPC700_IDLE(c, n) sound_idle(c, n)
#include "spc700/spc700_ops.h"
#include "spc700_interp.inc"

struct Spc::Registers
{
    SpcTimer<128> timer0, timer1;
    SpcTimer<16> timer2;
    uint8_t in[4] = {}, next[4] = {};   // from the main processor; next: a write that isn't visible yet
    uint8_t out[4] = {}, before[4] = {}; // to it; before: until `since`
    uint64_t since[4] = {};
    uint8_t ram[2] = {}, chip = 0, inside = 0, outside = 0;
    bool waiting = false, writable = true, start_program = true, on = true, off = false;
};

Spc::Spc(SnesConsole* console) : Ram(0x10000), _console(console), _regs(new Registers), _dsp(new Dsp(console->GetEmulator(), console, this))
{
    _dsp->Reset();
    _ratio = 32000.0 * 64 / console->GetMasterClockRate();
    Cpu.user = this;
    Cpu.sp = 0xFF;
}
Spc::~Spc() = default;

void Spc::Load(uint16_t to, const uint8_t* bytes, uint32_t size, uint16_t entry)
{
    Run();
    for (uint32_t i = 0; i < size; i++)
        Ram[(uint16_t)(to + i)] = bytes[i];
    Cpu.pc = entry;
    Cpu.stopped = 0;
    _regs->start_program = false;
    Started = true;
}

// One cycle: at address `addr`, or inside the processor (-1).
void Spc::Pass(int32_t addr)
{
    static const uint8_t wait[4] = {2, 4, 10, 20}, step[4] = {2, 4, 8, 16};
    Registers& r = *_regs;
    const bool in = addr < 0 || (addr & 0xFFF0) == 0xF0 || (addr >= 0xFFC0 && r.start_program);
    const uint8_t speed = in ? r.inside : r.outside;
    if (r.waiting)
        memcpy(r.in, r.next, 4), r.waiting = false;
    _time += wait[speed];
    _dsp->Exec();
    r.timer0.Run(step[speed]);
    r.timer1.Run(step[speed]);
    r.timer2.Run(step[speed]);
}
void Spc::Idle() { Pass(-1); }

uint8_t Spc::Read(uint16_t a)
{
    Pass(a);
    Registers& r = *_regs;
    if ((a & 0xFFF0) != 0xF0)
        return Ram[a];
    switch (a & 15)
    {
    case 2: return r.chip;
    case 3: return _dsp->Read(r.chip & 0x7F);
    case 4: case 5: case 6: case 7:
        PortsReadEarly += _time > _until + 1;
        return r.in[a & 3];
    case 8: case 9: return r.ram[a & 1];
    case 13: return r.timer0.GetOutput();
    case 14: return r.timer1.GetOutput();
    case 15: return r.timer2.GetOutput();
    default: return 0;
    }
}

void Spc::Write(uint16_t a, uint8_t v)
{
    Pass(a);
    Registers& r = *_regs;
    if (r.writable)
        Ram[a] = v; // behind the registers there is memory too
    if ((a & 0xFFF0) != 0xF0)
        return;
    switch (a & 15)
    {
    case 0:
        if (Cpu.page)
            break;
        r.inside = v >> 6 & 3, r.outside = v >> 4 & 3;
        r.on = v & 8, r.off = v & 1, r.writable = v & 2;
        r.timer0.SetGlobalEnabled(r.on && !r.off);
        r.timer1.SetGlobalEnabled(r.on && !r.off);
        r.timer2.SetGlobalEnabled(r.on && !r.off);
        break;
    case 1:
        if (v & 0x10)
            r.in[0] = r.in[1] = r.next[0] = r.next[1] = 0;
        if (v & 0x20)
            r.in[2] = r.in[3] = r.next[2] = r.next[3] = 0;
        r.timer0.SetEnabled(v & 1);
        r.timer1.SetEnabled(v & 2);
        r.timer2.SetEnabled(v & 4);
        r.start_program = v & 0x80;
        break;
    case 2: r.chip = v; break;
    case 3:
        if (r.chip < 128)
            _dsp->Write(r.chip, v);
        break;
    case 4: case 5: case 6: case 7:
        r.before[a & 3] = r.out[a & 3];
        r.since[a & 3] = _time;
        r.out[a & 3] = v;
        break;
    case 8: case 9: r.ram[a & 1] = v; break;
    case 10: r.timer0.SetTarget(v); break;
    case 11: r.timer1.SetTarget(v); break;
    case 12: r.timer2.SetTarget(v); break;
    }
}

// Whole instructions, so the last one may end a few cycles after the main processor's time. What it writes to the ports
// carries its time, and the main processor sees it only from then on. What it reads there after that time could be
// wrong, if the main processor writes within those few cycles: PortsReadEarly counts these reads. (MesenCE can stop
// in the middle of an instruction.)
void Spc::Run()
{
    const uint64_t now = (uint64_t)(_console->GetMasterClock() * _ratio);
    _until = now ? now - 1 : 0;
    while (_time < _until)
    {
        if (Cpu.pc >= 0xFFC0 && _regs->start_program)
            Started = false; // it wants the chip's start-up program, which we don't have
        if (Started)
            spc700_step(&Cpu);
        else
            Pass(-1);
    }
}

uint8_t Spc::CpuReadRegister(uint16_t addr)
{
    Run();
    Wanted |= !Started;
    const Registers& r = *_regs;
    const uint32_t p = addr & 3;
    return _until + 1 < r.since[p] ? r.before[p] : r.out[p];
}

void Spc::CpuWriteRegister(uint32_t addr, uint8_t value)
{
    Run();
    Registers& r = *_regs;
    const uint32_t p = addr & 3;
    if (r.next[p] == value)
        return;
    r.next[p] = value;
    // A write in the first half of the sound processor's cycle is seen at once, else in the next cycle (MesenCE found
    // that two games need both)
    if (_console->GetMasterClock() * _ratio - (double)_time <= 1)
        r.in[p] = value;
    else
        r.waiting = true;
}

void Spc::ProcessEndFrame()
{
    Run();
    const int16_t* s = _dsp->GetSamples();
    Sound.insert(Sound.end(), s, s + _dsp->GetSampleCount());
    _dsp->ResetOutput();
}

// ---- cartridge ----
BaseCartridge::~BaseCartridge() = default;
void BaseCartridge::Init(MemoryMappings& map)
{
    for (uint32_t page = 0; page < 0x1000; page++)
    {
        uint32_t offset;
        const SnesPlace place = snes_cartridge_place(&Header, page << 12, &offset);
        if (place == SNES_PLACE_ROM)
            _pages.emplace_back(new RomHandler(Program.data(), offset, (uint32_t)Program.size(), MemoryType::SnesPrgRom));
        else if (place == SNES_PLACE_RAM)
            _pages.emplace_back(new RamHandler(SaveRam.data(), offset, (uint32_t)SaveRam.size(), MemoryType::SnesSaveRam));
        else
            continue;
        const uint8_t bank = (uint8_t)(page >> 4);
        const uint16_t start = (uint16_t)(page << 12);
        map.RegisterHandler(bank, bank, start, start | 0xFFF, _pages.back().get());
    }
}

// ---- pads ----
void SnesControlManager::Latch()
{
    for (int i = 0; i < 2; i++)
        _shift[i] = Buttons[i], _past[i] = 0;
}
uint8_t SnesControlManager::Read(uint16_t addr, bool forAutoRead)
{
    if (!forAutoRead)
        _console->GetInternalRegisters()->ProcessAutoJoypad();
    if ((_written | (uint8_t)_auto) & 1)
        Latch();
    const uint32_t port = addr & 1;
    // the 16 buttons, then ones; the lines nothing is connected to keep what the bus held last
    const uint8_t bit = _past[port] < 16 ? _shift[port] >> 15 : 1;
    _shift[port] = (uint16_t)(_shift[port] << 1);
    _past[port] = (uint8_t)std::min(_past[port] + 1, 16);
    const uint8_t rest = _console->GetMemoryManager()->GetOpenBus() & (port ? 0xE0 : 0xFC);
    return rest | bit | (port ? 0x1C : 0);
}
void SnesControlManager::Write(uint16_t, uint8_t value)
{
    if (_written == value)
        return;
    _console->GetInternalRegisters()->ProcessAutoJoypad();
    const bool was = (_written | (uint8_t)_auto) & 1;
    _written = value;
    if (was && !((_written | (uint8_t)_auto) & 1))
        Latch();
}
void SnesControlManager::SetAutoReadStrobe(bool strobe)
{
    const bool was = (_written | (uint8_t)_auto) & 1;
    _auto = strobe;
    if (was && !((_written | (uint8_t)_auto) & 1))
        Latch();
}

// ---- console ----
SnesConsole::SnesConsole(BaseCartridge* cart) : _cart(cart)
{
    // the order matters: each part asks the console for the ones before it
    _regs.reset(new InternalRegisters());
    _memory.reset(new SnesMemoryManager());
    _ppu.reset(new SnesPpu(&_rest, this));
    _pads.reset(new SnesControlManager(this));
    _dma.reset(new SnesDmaController(_memory.get()));
    _spc.reset(new Spc(this));
    _cpu.reset(new SnesCpu(this));
    _memory->Initialize(this);
    _regs->Initialize(this);
    _ppu->PowerOn();
    _cpu->PowerOn();
    _memory->IncMasterClockStartup(); // the chips run before the processor gets out of its reset
}
SnesConsole::~SnesConsole() = default;
uint64_t SnesConsole::GetMasterClock() { return _memory->GetMasterClock(); }
void SnesConsole::RunFrame()
{
    _running = true;
    _spc->Sound.clear();
    while (_running)
        _cpu->Exec();
    _spc->ProcessEndFrame();
}
void SnesConsole::ProcessEndOfFrame()
{
    _spc->ProcessEndFrame(); // (a very long transfer can take several pictures)
    _regs->SetAutoJoypadReadClock();
    _running = false;
}

// ---- snes_machine.h ----
struct SnesMachine
{
    explicit SnesMachine(BaseCartridge* c) : console(c) {}
    SnesConsole console;
};

SnesMachine* snes_machine_new(const uint8_t* file, size_t length, const char** why)
{
    auto cart = std::make_unique<BaseCartridge>();
    if (!snes_cartridge_read(file, length, &cart->Header))
        return *why = "This doesn't look like a Super Nintendo game.", nullptr;
    if (!snes_cartridge_known(&cart->Header))
        return *why = "This game's cartridge has an extra chip that RecompArch doesn't know yet.", nullptr;
    cart->Program.assign(file + cart->Header.skip, file + cart->Header.skip + cart->Header.size);
    cart->SaveRam.assign(cart->Header.ram_size, 0xFF);
    *why = nullptr;
    return new SnesMachine(cart.release());
}
void snes_machine_free(SnesMachine* m) { delete m; }
SnesRun snes_machine_frame(SnesMachine* m, const uint16_t pads[2])
{
    m->console.GetControlManager()->Buttons[0] = pads[0];
    m->console.GetControlManager()->Buttons[1] = pads[1];
    m->console.RunFrame();
    return m->console.GetSpc()->Wanted ? SNES_RUN_NO_SOUND_START : SNES_RUN_OK;
}
const char* snes_machine_words(SnesRun result)
{
    return result == SNES_RUN_OK ? "" : "This game needs a small program from inside the Super Nintendo's sound chip to start its sound. "
                                        "RecompArch's own replacement for it isn't ready yet.";
}
const uint16_t* snes_machine_picture(const SnesMachine* m, uint32_t* width, uint32_t* height)
{
    VideoDecoder* v = const_cast<SnesMachine*>(m)->console.GetEmulator()->GetVideoDecoder();
    *width = v->Width, *height = v->Height;
    return v->Picture.data();
}
const int16_t* snes_machine_sound(const SnesMachine* m, uint32_t* frames)
{
    const vector<int16_t>& s = const_cast<SnesMachine*>(m)->console.GetSpc()->Sound;
    *frames = (uint32_t)(s.size() / 2);
    return s.data();
}
uint8_t* snes_machine_save(SnesMachine* m, uint32_t* size)
{
    vector<uint8_t>& s = m->console.GetCartridge()->SaveRam;
    *size = (uint32_t)s.size();
    return s.data();
}
void snes_machine_load_sound(SnesMachine* m, uint16_t to, const uint8_t* bytes, uint32_t size, uint16_t entry)
{
    m->console.GetSpc()->Load(to, bytes, size, entry);
}
uint8_t snes_machine_peek(SnesMachine* m, uint32_t address) { return m->console.GetMemoryManager()->DebugGetWorkRam()[address & 0x1FFFF]; }
uint64_t snes_machine_clock(const SnesMachine* m) { return const_cast<SnesMachine*>(m)->console.GetMasterClock(); }
uint64_t snes_machine_ports_early(const SnesMachine* m) { return const_cast<SnesMachine*>(m)->console.GetSpc()->PortsReadEarly; }
