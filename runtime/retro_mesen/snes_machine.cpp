// SPDX-License-Identifier: GPL-3.0-or-later
// snes_machine.h: the wiring between MesenCE's SNES chips and RecompArch's processors.
// MesenCE: Copyright (C) 2014-2026 Sour, 2026 contributors, GPL-3.0-or-later (CREDITS.md).
// Derived from MesenCE b21adf2: what Core/SNES/SnesConsole.cpp does to start a console and to run a picture,
// SnesCpu.cpp's accesses and its look at the interrupt lines, Spc.cpp's registers, ports and time, and the pads'
// shift registers of SnesControlManager.cpp and SnesController.cpp, how BaseCartridge.cpp gives a Super FX or an SA-1 its
// pages and runs it, and Sa1Cpu.cpp's accesses and their cost. Modified for RecompArch: MesenCE's 65816 and SPC700 are
// not in it (its Super FX and SA-1 are, unchanged, the SA-1 with RecompArch's 65816 as its processor), and neither is the
// 64-byte program that Spc.h holds: snes/snes_boot.c speaks in its place.
#include "mesen_rest.h"
#include "SNES/Coprocessors/GSU/Gsu.h"
#include "SNES/Coprocessors/OBC1/Obc1.h"
#include "SNES/Coprocessors/SA1/Sa1.h"
#include "SNES/Coprocessors/SA1/Sa1Types.h"
#include "SNES/Coprocessors/SDD1/Sdd1.h"
#include "SNES/Coprocessors/SDD1/Sdd1Mmc.h"
#include "SNES/Coprocessors/SPC7110/Spc7110.h"
#include "SNES/RamHandler.h"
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
#include "Utilities/miniz.h"
#include "snes_machine.h"
#include <bit>

// ---- main processor ----
static inline SnesCpu* side(W65816* c) { return ((SnesClock*)c->user)->cpu; }
static inline void took(W65816* c) { ((SnesClock*)c->user)->now = side(c)->Memory->GetMasterClock(); }
static inline uint32_t cpu_read(W65816* c, uint32_t a, MemoryOperationType type)
{
    SnesMemoryManager* m = side(c)->Memory;
    m->SetCpuSpeed(m->GetCpuSpeed(a));
    side(c)->ProcessCpuCycle();
    const uint32_t v = m->Read(a, type);
    took(c);
    return v;
}
static inline Sa1Cpu* sa1(W65816* c) { return ((SnesClock*)c->user)->sa1; } // set: the SA-1's processor
extern "C"
{
uint32_t snes_cpu_rd(W65816* c, uint32_t a)
{
    if (Sa1Cpu* s = sa1(c))
        return s->Read(a);
    return cpu_read(c, a, MemoryOperationType::Read);
}
void snes_cpu_rd_known(W65816* c, uint32_t a)
{
    if (Sa1Cpu* s = sa1(c))
        return (void)s->Read(a);
    (void)cpu_read(c, a, MemoryOperationType::ExecOperand);
}
void snes_cpu_wr(W65816* c, uint32_t a, uint32_t v)
{
    if (Sa1Cpu* s = sa1(c))
        return s->Write(a, (uint8_t)v);
    SnesMemoryManager* m = side(c)->Memory;
    m->SetCpuSpeed(m->GetCpuSpeed(a));
    side(c)->ProcessCpuCycle();
    m->Write(a, (uint8_t)v, MemoryOperationType::Write);
    took(c);
    if ((a & 0x40FFFC) == 0x2220) // an SA-1's Super MMC (00-3F and 80-BF)
        side(c)->Cartridge()->BanksWritten();
    else if ((a & 0x40FF00) == 0x4800) // an S-DD1's or an SPC7110's registers (the same banks)
    {
        side(c)->Cartridge()->BanksWritten();
        side(c)->Cartridge()->ClockWritten(a, (uint8_t)v);
    }
    // The write may have moved the program (2220-2223), or started the Super FX with RON set (R15, or SCMR while it runs):
    // from the next instruction on the 65816 fetches other bytes, 0s and 1s through GsuRomHandler in the Super FX's case. It
    // may also have asked for a transfer that does so. Compiled code made from the real bytes stops before that instruction
    // (W65816_CHECK), and Run() interprets for as long as MustInterpret() says so.
    if (side(c)->MustInterpret())
        c->code_changed = 1;
}
void snes_cpu_idle(W65816* c)
{
    if (Sa1Cpu* s = sa1(c))
        return s->Idle();
    SnesMemoryManager* m = side(c)->Memory;
    m->SetCpuSpeed(6);
    side(c)->ProcessCpuCycle();
    m->IncMasterClock6();
    took(c);
}
void snes_cpu_sync(W65816* c)
{
    if (Sa1Cpu* s = sa1(c))
        return s->Sync();
    side(c)->Sync();
}

uint32_t snes_sound_rd(Spc700* c, uint32_t a) { return ((Spc*)c->user)->Read((uint16_t)a); }
void snes_sound_wr(Spc700* c, uint32_t a, uint32_t v) { ((Spc*)c->user)->Write((uint16_t)a, (uint8_t)v); }
void snes_sound_idle(Spc700* c, uint32_t n)
{
    while (n--)
        ((Spc*)c->user)->Idle();
}
void snes_sound_begin(Spc700* c, uint32_t at) { ((Spc*)c->user)->Begin((uint16_t)at); }
}
#define W65816_IMPLEMENT
#include "snes_code.h"
#include "spc700_interp.inc"
#include "w65816_interp.inc"

BaseCartridge* SnesCpu::Cartridge() { return _console->GetCartridge(); }

// ---- the SA-1's processor (see mesen_rest.h). From MesenCE's Sa1Cpu.cpp and SnesCpu.Shared.h (b21adf2): the state after
// power-on and after a reset, the cost of each access (ProcessCpuCycle), the NMI's delay (DetectNmiSignalEdge), the
// interrupt addresses from the SA-1's registers (Sa1::ReadVector) ----
void Sa1Cpu::PowerOn()
{
    Cpu = {};
    _clock = {0, nullptr, this};
    Cpu.user = &_clock;
    Cpu.e = Cpu.i = Cpu.m8 = Cpu.x8 = 1;
    Cpu.s = 0x1FF;
    Cpu.pc = _sa1->ReadVector((uint16_t)ResetVector);
}

// MesenCE's SnesCpu::Reset: its time starts again at 0 (Sa1 adds the console's at once), the interrupt lines are cleared
void Sa1Cpu::Reset()
{
    Cpu.i = Cpu.m8 = Cpu.x8 = Cpu.e = 1;
    Cpu.dec = 0;
    Cpu.db = Cpu.pb = 0;
    Cpu.d = 0;
    Cpu.x &= 0xFF, Cpu.y &= 0xFF;
    Cpu.s = (uint16_t)(0x100 | (Cpu.s & 0xFF));
    Cpu.waiting = Cpu.stopped = Cpu.nmi_pending = Cpu.take = Cpu.irq_line = 0;
    _clock.now = 0;
    _irq = _nmi_delay = 0;
    Cpu.pc = _sa1->ReadVector((uint16_t)ResetVector);
}

void Sa1Cpu::Exec()
{
    Cpu.cycles = _clock.now;
    // An interrupt about to be taken (w65816_step takes it first) gets its address from the SA-1's registers for the native
    // NMI and IRQ, from the cartridge for the others, and both in no time: MesenCE's Sa1Cpu::ReadVector reads them through
    // Sa1::ReadVector, outside the bus.
    _vector = Cpu.take && !(Cpu.waiting | Cpu.stopped) ? (Cpu.nmi_pending ? (Cpu.e ? 0xFFFAu : 0xFFEAu) : (Cpu.e ? 0xFFFEu : 0xFFEEu)) : 0;
    w65816_step(&Cpu);
    _vector = 0;
}

// One access (MesenCE's Sa1Cpu::ProcessCpuCycle, before the access, so it sees where the access before went): 1 cycle; BW-RAM
// 2; when the main processor is on the same memory (not the registers) 1 more, BW-RAM 2 more, I-RAM while the main processor
// runs at the fast speed 2 more.
void Sa1Cpu::Cycle()
{
    const MemoryType mine = _sa1->GetSa1MemoryType();
    const bool both = _sa1->GetSnesCpuMemoryType() == mine && mine != MemoryType::SnesRegister;
    _clock.now++;
    if (mine == MemoryType::SnesSaveRam)
        _clock.now += both ? 3 : 1;
    else if (both)
        _clock.now += mine == MemoryType::Sa1InternalRam && _sa1->IsSnesCpuFastRomSpeed() ? 2 : 1;
    if (_nmi_delay && --_nmi_delay == 0)
        Cpu.nmi_pending = 1;
}
uint32_t Sa1Cpu::Read(uint32_t addr)
{
    if (_vector && (addr == _vector || addr == _vector + 1))
        return (uint8_t)(_sa1->ReadVector((uint16_t)_vector) >> (addr == _vector ? 0 : 8));
    Cycle();
    return _sa1->ReadSa1(addr, MemoryOperationType::Read);
}
void Sa1Cpu::Write(uint32_t addr, uint8_t value)
{
    Cycle();
    _sa1->WriteSa1(addr, value, MemoryOperationType::Write);
}
void Sa1Cpu::Idle() // "internal SA-1 cycles are still 10.74 MHz" (MesenCE)
{
    _clock.now++;
    if (_nmi_delay && --_nmi_delay == 0)
        Cpu.nmi_pending = 1;
}

void SnesCpu::ProcessCpuCycle()
{
    _cycles++;
    const bool pending = _dma->HasPendingTransfer(), stopped = pending && _dma->ProcessPendingTransfers();
    _transfer_next = pending && !stopped;
    if (stopped) // a transfer can write the SA-1's 2220-2223 too (no compiled code runs meanwhile: MustInterpret)
        Cartridge()->BanksWritten();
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
// It starts in the second cycle after it was asked for: the first one is as if there were none. (With no channel on,
// the start of a picture asks for one that never comes.)
// Two cases MesenCE has that this doesn't model, both needing a register write within a cycle or two of another request:
// two requests under one start delay (MDMAEN written next to an HDMA start, or next to the picture start's HDMA init with
// channels on) run back to back in MesenCE, the second with the lines hidden; here _transfer_next is false after the cycle
// the first ran in, so the lines stay open for the second. And the picture start with no channel on plus a DMA asked for
// under the same delay: MesenCE does the init first, answers false and leaves the lines open; here DmaActive hides them.
// tools/snes_test/machine_test.cpp (Edge) checks the cases that are modelled.
void SnesCpu::Sync()
{
    bool transfer = _transfer_next && _dma->HasPendingTransfer();
    if (transfer && !_dma->GetState().HdmaChannels)
    {
        transfer = false;
        for (const DmaChannelConfig& c : _dma->GetState().Channel)
            transfer |= c.DmaActive;
    }
    Cpu.irq_line = _irq != 0 && !transfer;
    if (_nmi_delay == 1 && !transfer)
        _nmi_delay = 0, Cpu.nmi_pending = 1;
}

void SnesCpu::PowerOn()
{
    Memory = _console->GetMemoryManager();
    _dma = _console->GetDmaController();
    Cpu = {};
    _clock = {Memory->GetMasterClock(), this};
    Cpu.user = &_clock;
    Cpu.e = Cpu.i = Cpu.m8 = Cpu.x8 = 1;
    Cpu.s = 0x1FF;
    Cpu.pc = Memory->PeekWord(0xFFFC);
}

// Until the picture is finished: compiled code where there is some, else one instruction after the other.
void SnesCpu::Run()
{
    // (the picture may have ended anywhere: that place isn't one somebody came to)
    uint32_t last = W65816_KEY(&Cpu) - 1, *back = _back, &backs = _backs;
    Cpu.limit = ~0ull;
    while (Cpu.limit) // Stop() sets it to 0; compiled code looks at it before every instruction
    {
        Cpu.cycles = Memory->GetMasterClock();
        if (!(Cpu.take | Cpu.waiting | Cpu.stopped))
        {
            const uint32_t key = W65816_KEY(&Cpu);
            // While a Super FX owns the program, or an SA-1's parts are switched, the bytes compiled code was made from (the
            // program as it is after a reset) aren't what the 65816 would fetch: the interpreter goes on until the chip stops
            // or gives the program back, or the parts are back in place. Places seen meanwhile aren't noted.
            const bool held = MustInterpret();
            Cpu.code_changed = 0;
            if (const W65816Block* b = held ? nullptr : Code.Find(key))
            {
                Counts->cpu_functions++;
                b->run(&Cpu);
                last = 0;
                continue;
            }
            // Somebody came here from elsewhere: a place the next build should know. (Not the way back from an interrupt,
            // which can be anywhere, and not code in the console's RAM, which stays with the interpreter.)
            if (!held && key - last - 1 > 3 && Missed.size() < 65536 && std::find(back, back + 8, key) == back + 8 && _console->GetCartridge()->ProgramByte(key & 0xFFFFFF) >= 0)
                Missed.insert(key);
            last = key;
            Counts->cpu_interpreted++;
        }
        else if (Cpu.take)
            back[backs++ % 8] = W65816_KEY(&Cpu);
        w65816_step(&Cpu);
    }
}

// ---- sound side ----
struct Spc::Registers
{
    SpcTimer<128> timer0, timer1;
    SpcTimer<16> timer2;
    uint8_t in[4] = {}, next[4] = {}; // from the main processor; next: a write that isn't visible yet
    uint8_t out[4] = {};              // to it
    uint8_t wait = 0;                 // so many cycles until `next` is visible
    uint8_t ram[2] = {}, chip = 0, inside = 0, outside = 0;
    bool writable = true, start_program = true, on = true, off = false;

    // The instruction that is running: see Spc::Run
    Spc700 first;                    // the processor before it
    uint8_t seen[24], cycle = 0;     // what each of its cycles read; the one that comes next
    uint8_t again = 0;               // so many have happened already, before the last stop
    bool cut = false;                // its time is up: nothing it does from here on counts

    uint8_t code[0x10000] = {};      // 1: some compiled function was made from this byte
    uint32_t changes[256] = {};      // to such bytes, by page
    uint8_t told[0x10000] = {};      // so often a place was noted, see Miss
};

Spc::Spc(SnesConsole* console) : Ram(0x10000), _console(console), _regs(new Registers), _dsp(new Dsp(console->GetEmulator(), console, this))
{
    _dsp->Reset();
    _ratio = 32000.0 * 64 / console->GetMasterClockRate();
    Cpu.user = this;
    Converse(SNES_BOOT_RESET);
}
Spc::~Spc() = default;

void Spc::Load(uint16_t to, const uint8_t* bytes, uint32_t size, uint16_t entry)
{
    Run();
    for (uint32_t i = 0; i < size; i++)
        DspWriteRam((uint16_t)(to + i), bytes[i]);
    Cpu.pc = entry, Cpu.sp = 0xEF; // as after the conversation
    _regs->again = 0, _regs->cut = false;
    _talking = false;
    Cpu.stopped = 0;
    _regs->start_program = false;
}

// One cycle: at address `addr`, or inside the processor (-1). False: it doesn't happen now, because it has happened
// already or because it is still to come; `seen` holds what it read, if anything.
bool Spc::Pass(int32_t addr)
{
    static const uint8_t wait[4] = {2, 4, 10, 20}, step[4] = {2, 4, 8, 16};
    Registers& r = *_regs;
    if (r.cycle < r.again)
        return r.cycle++, false;
    if (r.cut |= _time >= _until)
        return r.seen[r.cycle] = 0, false;
    r.cycle++;
    if (r.wait && !--r.wait)
        memcpy(r.in, r.next, 4);
    const bool in = addr < 0 || (addr & 0xFFF0) == 0xF0 || (addr >= 0xFFC0 && r.start_program);
    const uint8_t speed = in ? r.inside : r.outside;
    _time += wait[speed];
    if (_time >= _until)
        Cpu.limit = 0;
    _dsp->Exec();
    r.timer0.Run(step[speed]);
    r.timer1.Run(step[speed]);
    r.timer2.Run(step[speed]);
    return true;
}
void Spc::Idle() { Pass(-1); }

void Spc::Begin(uint16_t at)
{
    Registers& r = *_regs;
    if (r.cycle) // (0: this is the instruction that was cut, once more)
        r.again = 0;
    r.cycle = 0;
    r.first = Cpu;
    r.first.pc = at;
}

// Compiled code was made from what these bytes were.
void Spc::Changed(uint16_t a)
{
    _regs->changes[a >> 8]++;
    Cpu.code_changed = 1;
}

uint8_t Spc::Read(uint16_t a)
{
    Registers& r = *_regs;
    if (Pass(a))
        r.seen[r.cycle - 1] = Look(a);
    else if (r.cut)
        return 0;
    return r.seen[r.cycle - 1];
}
uint8_t Spc::Look(uint16_t a)
{
    Registers& r = *_regs;
    if (a >= 0xFFC0 && r.start_program)
        return HiddenReads++, 0; // the chip's own program lies here: we have none to show
    if ((a & 0xFFF0) != 0xF0)
        return Ram[a];
    switch (a & 15)
    {
    case 2: return r.chip;
    case 3: return _dsp->Read(r.chip & 0x7F);
    case 4: case 5: case 6: case 7: return r.in[a & 3];
    case 8: case 9: return r.ram[a & 1];
    case 13: return r.timer0.GetOutput();
    case 14: return r.timer1.GetOutput();
    case 15: return r.timer2.GetOutput();
    default: return 0;
    }
}

void Spc::Write(uint16_t a, uint8_t v)
{
    if (Pass(a))
        Store(a, v);
}
void Spc::Store(uint16_t a, uint8_t v)
{
    Registers& r = *_regs;
    if (r.writable) // behind the registers there is memory too
        DspWriteRam(a, v);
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
        if (r.start_program != !!(v & 0x80))
            Cpu.code_changed = 1; // other memory at FFC0
        r.start_program = v & 0x80;
        break;
    case 2: r.chip = v; break;
    case 3:
        if (r.chip < 128)
            _dsp->Write(r.chip, v);
        break;
    case 4: case 5: case 6: case 7: r.out[a & 3] = v; break;
    case 8: case 9: r.ram[a & 1] = v; break;
    case 10: r.timer0.SetTarget(v); break;
    case 11: r.timer1.SetTarget(v); break;
    case 12: r.timer2.SetTarget(v); break;
    }
}

// The function that begins or can be entered here and was made from what is in memory now.
const Spc700Block* Spc::Find(uint16_t at)
{
    for (const Spc700Block* b = Code.Find(at); b; b = Code.Next(b))
    {
        const uint32_t end = b->first + b->size;
        if (end > 0xFFC0 && (_regs->start_program || end > 0x10000))
            continue;
        uint64_t changes = 1; // it only grows, so the same number means the same bytes
        for (uint32_t page = b->first >> 8; page <= (end - 1) >> 8; page++)
            changes += _regs->changes[page];
        CodeKnown& k = _known[b - Code.Rows()];
        if (k.changes != changes)
            k.changes = changes, k.fits = mz_crc32(0, &Ram[b->first], b->size) == b->crc;
        if (k.fits)
            return b;
    }
    return nullptr;
}

void Spc::UseCode(const Spc700Block* rows, uint32_t count)
{
    memset(_regs->code, 0, sizeof _regs->code);
    Code.Use(rows, count, [&](const Spc700Block& b) {
        for (uint32_t a = b.first; b.run && a < b.first + b.size && a < 0x10000; a++)
            _regs->code[a] = 1;
        return b.run != nullptr;
    });
    _known.assign(count, {});
}
bool Spc::Compiled(uint16_t a) const { return _regs->code[a]; }

// The start-up program's part. The processor has arrived at FFC0: from here snes_boot.c talks to the game, until the
// game has sent its sound program and says where it starts.
SnesBootMachine Spc::BootSide()
{
    return {_regs->in, _regs->out, Ram.data(), [](void* user, uint16_t a, uint8_t v) { ((Spc*)user)->Store(a, v); }, this};
}
void Spc::Converse(SnesBootReason why)
{
    const SnesBootMachine side = BootSide();
    snes_boot_begin(&_boot, &side, why);
    memcpy(_regs->next, _regs->in, 4); // what the game wrote before is gone, also for the next comparison
    _regs->wait = 0;
    _talking = true;
    _starting = false;
    _look = 0;
}
void Spc::Talk() // one cycle of it
{
    if (!_look && _starting)
    {
        Cpu.pc = _start.pc, Cpu.a = _start.a, Cpu.x = _start.x, Cpu.y = _start.y, Cpu.sp = _start.sp;
        spc700_set_psw(&Cpu, _start.flags);
        Cpu.stopped = 0;
        for (uint32_t& c : _regs->changes)
            c++; // the bytes went straight into memory: compiled code must be compared again
        _regs->again = 0, _regs->cut = false;
        _talking = false;
        return;
    }
    if (!_look)
    {
        const SnesBootMachine side = BootSide();
        unsigned cost;
        _starting = snes_boot_step(&_boot, &side, &_start, &cost) >= 0;
        _look = cost;
    }
    _regs->cycle = _regs->again = 0;
    Pass(-1);
    _look--;
}

// The sound processor runs exactly to the main processor's time and stops there, also in the middle of an instruction:
// the next thing the main processor does may be to write to a port that this very instruction reads. Compiled
// code can't be left halfway, so an instruction whose time is up runs to its end without doing anything (`cut`), its
// registers are put back, and next time it runs once more from its beginning, where the cycles that did happen
// (`again`) only give back what they read (`seen`).
void Spc::Run()
{
    Registers& r = *_regs;
    const uint64_t now = (uint64_t)(_console->GetMasterClock() * _ratio);
    _until = now ? now - 1 : 0;
    uint32_t last = Cpu.pc - 1u; // where it stopped isn't a place somebody came to
    while (_time < _until)
    {
        if (!_talking && Cpu.pc >= 0xFFC0 && r.start_program)
        {
            if (Cpu.pc == 0xFFC0)
                Converse(SNES_BOOT_RETURN);
            else
            {
                Lost = true; // into the middle of the start-up program: nothing of ours is there
                r.cycle = r.again = 0;
                Pass(-1);
                continue;
            }
        }
        if (_talking)
        {
            Talk();
            last = Cpu.pc + 0x10000u;
            continue;
        }
        Cpu.limit = ~0ull;
        Cpu.code_changed = 0;
        const bool resumed = r.again || r.cut;
        r.cut = false;
        if (const Spc700Block* b = Cpu.stopped ? nullptr : Find(Cpu.pc))
        {
            Counts->sound_functions++;
            b->run(&Cpu);
            last = 0x10000;
        }
        else
        {
            if (!resumed && !Cpu.stopped && Cpu.pc - last - 1 > 2)
                Miss(Cpu.pc);
            last = Cpu.pc;
            Counts->sound_interpreted++;
            Begin(Cpu.pc);
            spc700_step(&Cpu);
        }
        if (r.cut)
        {
            const uint8_t changed = Cpu.code_changed;
            Cpu = r.first;
            Cpu.code_changed = changed;
            r.again = r.cycle, r.cycle = 0;
        }
    }
}

// A place without compiled code, noted once for each program that is seen there.
void Spc::Miss(uint16_t at)
{
    uint64_t what = at;
    for (uint16_t k = 0; k < 6; k++)
        what = what << 8 | Ram[(uint16_t)(at + k)];
    if (_regs->told[at] < 8 && _told.insert(what).second) // (8: some write over themselves for ever)
        _regs->told[at]++, Missed.push_back(at);
}

uint8_t Spc::CpuReadRegister(uint16_t addr)
{
    Run();
    return _regs->out[addr & 3];
}

void Spc::CpuWriteRegister(uint32_t addr, uint8_t value)
{
    Run();
    Registers& r = *_regs;
    const uint32_t p = addr & 3;
    if (r.wait == 1) // the cycle that couldn't see the write before this one is over
        r.wait = 0, memcpy(r.in, r.next, 4);
    if (r.next[p] == value)
        return;
    r.next[p] = value;
    // A write in the first half of the sound processor's cycle is seen at once, else one cycle later (MesenCE found
    // that two games need both)
    if (_console->GetMasterClock() * _ratio - (double)_time <= 1)
        r.in[p] = value;
    else
        r.wait = 2;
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
    if (Header.chip == SNES_CHIP_SUPERFX)
    {
        // As MesenCE's BaseCartridge: the program in 4 KB pages, and the Super FX maps them, its RAM and its registers
        // itself (Gsu's constructor); snes_cartridge_place() describes the same wiring for the code finder. known() took
        // only whole pages, so no page is short.
        for (uint32_t at = 0; at < Program.size(); at += 0x1000)
            _rom.emplace_back(new RomHandler(Program.data(), at, (uint32_t)Program.size(), MemoryType::SnesPrgRom));
        _gsu.reset(new Gsu(Console, Header.ram_size, false));
        return;
    }
    if (Header.chip == SNES_CHIP_SDD1 || Header.chip == SNES_CHIP_SPC7110)
    {
        // These two place the program, the RAM and their registers themselves (Sdd1's and Spc7110's constructors), for the main
        // processor alone; the pages are as for an SA-1. Nothing else is there.
        Pages();
        if (Header.chip == SNES_CHIP_SDD1)
            _chip.reset(new Sdd1(Console));
        else
            _chip.reset(new Spc7110(Console, Header.clock));
        return;
    }
    if (Header.chip == SNES_CHIP_SA1)
    {
        // As MesenCE's BaseCartridge: the program and BW-RAM in 4 KB pages, the plain LoROM wiring (without RAM: the SA-1
        // places that itself), then the SA-1, which maps its registers, I-RAM, BW-RAM and its four program parts over it for
        // both processors (Sa1's constructor). snes_cartridge_place() describes the result after a reset.
        Pages();
        map.RegisterHandler(0x00, 0x7D, 0x8000, 0xFFFF, _rom);
        map.RegisterHandler(0x80, 0xFF, 0x8000, 0xFFFF, _rom);
        _sa1.reset(new Sa1(Console));
        return;
    }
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
    if (Header.chip == SNES_CHIP_OBC1) // on plain wiring, over 6000-7FFF
        _chip.reset(new Obc1(Console, SaveRam.data(), Header.ram_size));
}

// known() took only whole pages. A program of 1.5, 3, 5 or 6 MB is a large chip and a smaller one: the smaller one repeats until its part is
// as long as the large one, as wrap() in snes_cartridge.c has it and bsnes does. (MesenCE means to do the same, says its comment, but its
// loop repeats only the smaller chip's first 4 KB.)
void BaseCartridge::Pages()
{
    const uint32_t size = (uint32_t)Program.size(), large = std::bit_floor(size), whole = size == large ? size : 2 * large;
    for (uint32_t at = 0; at < whole; at += 0x1000)
        _rom.emplace_back(new RomHandler(Program.data(), at < size ? at : large + (at - large) % (size - large), size, MemoryType::SnesPrgRom));
    for (uint32_t at = 0; at < Header.ram_size; at += 0x1000)
        _ram.emplace_back(new RamHandler(SaveRam.data(), at, Header.ram_size, MemoryType::SnesSaveRam));
}

void BaseCartridge::RunSa1() { _sa1->Run(); }
void BaseCartridge::BanksWritten()
{
    if (Header.chip == SNES_CHIP_SDD1) // (its registers can be read back; bit 7 of 4805 and 4807 lets 20-3F and A0-BF repeat 00-1F and 80-9F)
    {
        Banked = (_chip->Read(0x4805) | _chip->Read(0x4807)) & 0x80;
        for (uint8_t i = 0; i < 4; i++)
            Banked |= (_chip->Read(0x4804 + i) & 0x0F) != i;
        return;
    }
    if (Header.chip == SNES_CHIP_SPC7110)
    {
        Banked = _chip->Read(0x4831) != 0 || _chip->Read(0x4832) != 1 || _chip->Read(0x4833) != 2;
        return;
    }
    if (!_sa1)
        return;
    // after a reset part i is i (Sa1::Reset); bit 7 only chooses between that and the same number for 00-3F/80-BF
    const Sa1State& s = _sa1->GetState();
    Banked = false;
    for (uint8_t i = 0; i < 4; i++)
        Banked |= (s.Banks[i] & 7) != i;
}
// The clock beside an SPC7110 is asked in steps of 4 bits: 4840 = 1 begins, the first 4841 says what for (3 sets, C reads), the second where, and
// what follows are the values. Only when a game sets it does the save change: the clock goes on by itself from what is kept.
void BaseCartridge::ClockWritten(uint32_t addr, uint8_t value)
{
    if (!Header.clock || (addr & 0xFFFE) != 0x4840)
        return;
    if (!(addr & 1))
        _clock_step = value & 1 ? _clock_step : 0;
    else if (_clock_step < 2)
        _clock_mode = _clock_step++ ? _clock_mode : value & 15;
    else
        _clock_set |= _clock_mode == 3;
}
void BaseCartridge::ClockLoad()
{
    if (Header.clock && !_clock_loaded)
        _chip->LoadBattery();
    _clock_loaded = true;
}
void BaseCartridge::ClockSave()
{
    if (_clock_set)
        _chip->SaveBattery();
    _clock_set = false;
}
static void TellGsu(BaseCartridge* c, const GsuState& s)
{
    SnesGsuSeen v = {s.CycleCount, {}, s.SFR.Zero, s.SFR.Carry, s.SFR.Sign, s.SFR.Overflow, s.SFR.Alt1, s.SFR.Alt2, s.SFR.Prefix,
                     s.SrcReg, s.DestReg, s.ProgramReadBuffer, s.SFR.Running};
    memcpy(v.r, s.R, sizeof v.r);
    c->GsuWatch(c->GsuWatchUser, &v);
}
void BaseCartridge::RunGsu()
{
    const bool tell = GsuWatch && _gsu->GetState().SFR.Running;
    if (tell)
        TellGsu(this, _gsu->GetState());
    _gsu->Run();
    if (tell)
        TellGsu(this, _gsu->GetState());
}
// Transfers from the B bus to the A bus reach the cartridge's registers as well: they can start a Super FX or switch an SA-1's
// parts, in any cycle, so also between an instruction's bytes, where compiled code can't stop. So while one is asked for or
// runs, or HDMA of that kind is on, a cartridge with a chip is interpreted, which fetches each byte when its cycle comes. Only
// the 65816 itself can set up a transfer, so snes_cpu_wr sees each of them begin. (No game is known to do this; those from
// the A bus to the B bus, the usual ones, can't touch the cartridge.)
bool SnesCpu::MustInterpret() const
{
    const BaseCartridge* cart = _console->GetCartridge();
    if (cart->Header.chip == SNES_CHIP_NONE)
        return false;
    if (cart->Banked || cart->GsuHoldsRom())
        return true;
    const SnesDmaControllerState& s = _dma->GetState();
    for (int i = 0; i < 8; i++)
        if (s.Channel[i].InvertDirection && (s.Channel[i].DmaActive || s.HdmaChannels >> i & 1))
            return true;
    return false;
}
bool BaseCartridge::GsuHoldsRom() const
{
    if (!_gsu)
        return false;
    const GsuState& s = _gsu->GetState();
    return s.SFR.Running && s.GsuRomAccess; // GsuRomHandler::Read's own test
}

int BaseCartridge::ProgramByte(uint32_t address) const
{
    uint32_t offset;
    return snes_cartridge_place(&Header, address, &offset) == SNES_PLACE_ROM && offset < Program.size() ? Program[offset] : -1;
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
    // the order matters: each part asks the console for the ones before it (a Super FX, made in the cartridge's Init
    // during _memory->Initialize, asks for the memory manager and the processor)
    _cart->Console = this;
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
    _cart->ClockLoad();
    while (_running)
        _cpu->Run();
    _cart->ClockSave();
    _spc->ProcessEndFrame();
}
void SnesConsole::ProcessEndOfFrame()
{
    _spc->ProcessEndFrame(); // (a very long transfer can take several pictures)
    _regs->SetAutoJoypadReadClock();
    _running = false;
    _cpu->Stop();
}

// ---- snes_machine.h ----
struct SnesMachine
{
    explicit SnesMachine(BaseCartridge* c) : console(c) {}
    SnesConsole console;
    SnesCounts counts = {};
};

SnesMachine* snes_machine_new(const uint8_t* file, size_t length, const char** why)
{
    auto cart = std::make_unique<BaseCartridge>();
    if (!snes_cartridge_read(file, length, &cart->Header))
        return *why = "This doesn't look like a Super Nintendo game.", nullptr;
    if (!snes_cartridge_known(&cart->Header))
        return *why = snes_chip_known(cart->Header.chip)
                          ? "RecompArch knows the extra chip in this game's cartridge, but not a cartridge like this one: the game's size or "
                            "the chip's memory is unusual."
                          : "This game's cartridge has an extra chip that RecompArch doesn't know yet.",
               nullptr;
    cart->Program.assign(file + cart->Header.skip, file + cart->Header.skip + cart->Header.size);
    // (a Super FX's RAM is the chip's own, made by it: snes_machine_save() gives that one)
    cart->SaveRam.assign(cart->Header.chip == SNES_CHIP_SUPERFX ? 0 : cart->Header.ram_size + (cart->Header.clock ? BatteryManager::ClockSize : 0), 0xFF);
    *why = nullptr;
    SnesMachine* m = new SnesMachine(cart.release());
    m->console.GetCpu()->Counts = m->console.GetSpc()->Counts = &m->counts;
    if (BaseCartridge* c = m->console.GetCartridge(); c->Header.clock) // the clock's part of the save, behind the RAM
        m->console.GetEmulator()->GetBatteryManager()->Clock = c->SaveRam.data() + c->Header.ram_size;
    return m;
}
uint32_t snes_machine_use_code(SnesMachine* m, const W65816Block* code, uint32_t count, const Spc700Block* sound, uint32_t sound_count)
{
    const BaseCartridge* cart = m->console.GetCartridge();
    m->console.GetSpc()->UseCode(sound, sound_count);
    // The program can't be written to. An SA-1 can switch its parts, and a Super FX can take it away, but no compiled code runs
    // then (BaseCartridge::Banked, SnesCpu::MustInterpret). So one look, at the program as it is after a reset, is enough
    const uint32_t* checked = nullptr;
    bool fits = false;
    return m->console.GetCpu()->Code.Use(code, count, [&](const W65816Block& b) {
        if (checked && !memcmp(checked, &b.first, 3 * sizeof(uint32_t)))
            return fits;
        checked = &b.first;
        fits = b.run && b.size;
        vector<uint8_t> bytes;
        for (uint32_t a = b.first; fits && a < b.first + b.size; a++)
        {
            const int v = cart->ProgramByte(a);
            fits = v >= 0;
            bytes.push_back((uint8_t)v);
        }
        return fits = fits && mz_crc32(0, bytes.data(), bytes.size()) == b.crc;
    });
}
SnesCounts snes_machine_counts(const SnesMachine* m) { return m->counts; }
void snes_machine_gsu_watch(SnesMachine* m, void (*seen)(void* user, const SnesGsuSeen* state), void* user)
{
    m->console.GetCartridge()->GsuWatch = seen;
    m->console.GetCartridge()->GsuWatchUser = user;
}
uint32_t snes_machine_missed(const SnesMachine* m, uint32_t* places, uint32_t most)
{
    uint32_t n = 0;
    for (uint32_t key : const_cast<SnesMachine*>(m)->console.GetCpu()->Missed)
        if (n < most)
            places[n++] = key;
    return n;
}
uint32_t snes_machine_sound_missed(SnesMachine* m, const uint8_t** memory, uint16_t* places, uint32_t most)
{
    Spc* s = m->console.GetSpc();
    const uint32_t n = std::min((uint32_t)s->Missed.size(), most);
    std::copy_n(s->Missed.begin(), n, places);
    s->Missed.erase(s->Missed.begin(), s->Missed.begin() + n);
    *memory = s->Ram.data();
    return n;
}
void snes_machine_free(SnesMachine* m) { delete m; }
SnesRun snes_machine_frame(SnesMachine* m, const uint16_t pads[2])
{
    m->console.GetControlManager()->Buttons[0] = pads[0];
    m->console.GetControlManager()->Buttons[1] = pads[1];
    m->console.RunFrame();
    return m->console.GetSpc()->Lost ? SNES_RUN_SOUND_LOST : SNES_RUN_OK;
}
const char* snes_machine_words(SnesRun result)
{
    return result == SNES_RUN_OK ? "" : "This game's sound program wants to go on inside the Super Nintendo's own start-up program. "
                                        "RecompArch has a replacement for that program, but only for its beginning, so the sound has stopped.";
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
    if (Emulator* e = m->console.GetEmulator(); e->ChipRam) // a Super FX's RAM
        return *size = e->ChipRamSize, e->ChipRam;
    vector<uint8_t>& s = m->console.GetCartridge()->SaveRam;
    *size = (uint32_t)s.size();
    return s.data();
}
void snes_machine_load_sound(SnesMachine* m, uint16_t to, const uint8_t* bytes, uint32_t size, uint16_t entry)
{
    m->console.GetSpc()->Load(to, bytes, size, entry);
}
uint8_t* snes_machine_ram(SnesMachine* m, uint32_t* size) { return *size = SnesMemoryManager::WorkRamSize, m->console.GetMemoryManager()->DebugGetWorkRam(); }
uint8_t snes_machine_peek(SnesMachine* m, uint32_t address) { return m->console.GetMemoryManager()->DebugGetWorkRam()[address & 0x1FFFF]; }
uint64_t snes_machine_clock(const SnesMachine* m) { return const_cast<SnesMachine*>(m)->console.GetMasterClock(); }
