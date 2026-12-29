// SPDX-License-Identifier: GPL-3.0-or-later
// sms_machine.h: the wiring between MesenCE's Master System chips and RecompArch's Z80.
// MesenCE: Copyright (C) 2014-2026 Sour, 2026 contributors, GPL-3.0-or-later (CREDITS.md).
// Derived from MesenCE b21adf2: how Core/SMS/SmsConsole.cpp starts a console and runs a picture, the registers its SmsCpu.cpp
// starts with and when the processor's time passes, the pads of SmsControlManager.cpp, which saves SmsMemoryManager.cpp keeps, and
// the Game Gear's window. Modified for RecompArch: MesenCE's processor is not in it.
#include "sms_rest.h"
#include "SMS/Carts/SmsCodemasterCart.h"
#include "SMS/Carts/SmsKoreanCart.h"
#include "SMS/Carts/SmsMsxCart.h"
#include "SMS/Carts/SmsNemesisCart.h"
#include "SMS/Carts/SmsSegaCart.h"
#include "SMS/SmsMemoryManager.h"
#include "SMS/SmsPsg.h"
#include "SMS/SmsVdp.h"

// ---- the processor's side ----
static inline SmsCpu* side(Z80* c) { return ((SmsCpu::Bus*)c->user)->side; }
#define Z80_FETCH(c, a) (side(c)->Read((uint16_t)(a), 4))
#define Z80_FETCH_TIME(c, a) ((void)side(c)->Read((uint16_t)(a), 4))
#define Z80_PEEK(c, a) (side(c)->Peek((uint16_t)(a)))
#define Z80_RD(c, a) (side(c)->Read((uint16_t)(a), 3))
#define Z80_RD_TIME(c, a) ((void)side(c)->Read((uint16_t)(a), 3))
#define Z80_WR(c, a, v) (side(c)->Write((uint16_t)(a), (uint8_t)(v)))
#define Z80_IN(c, p) (side(c)->In((uint16_t)(p)))
#define Z80_OUT(c, p, v) (side(c)->Out((uint16_t)(p), (uint8_t)(v)))
#define Z80_IDLE(c, n) (side(c)->Pass(n))
#define Z80_INT_VECTOR(c) (side(c)->Vector())
#define Z80_IMPLEMENT
#include "z80/z80_ops.h"
#include "z80_interp.inc"

static uint32_t code_read(Z80* c, uint32_t a, uint32_t n) { return side(c)->Read((uint16_t)a, n); }
static void code_known(Z80* c, uint32_t a, uint32_t n) { side(c)->Read((uint16_t)a, n); } // (its value stays on the bus)
static void code_write(Z80* c, uint32_t a, uint32_t v) { side(c)->Write((uint16_t)a, (uint8_t)v); }
static uint32_t code_in(Z80* c, uint32_t p) { return side(c)->In((uint16_t)p); }
static void code_out(Z80* c, uint32_t p, uint32_t v) { side(c)->Out((uint16_t)p, (uint8_t)v); }
static void code_idle(Z80* c, uint32_t n) { side(c)->Pass(n); }

SmsCpu::SmsCpu(SmsConsole* console, SmsMemoryManager* memory) : _console(console), _memory(memory)
{
    bus.read = code_read;
    bus.known = code_known;
    bus.write = code_write;
    bus.in = code_in;
    bus.out = code_out;
    bus.idle = code_idle;
    bus.side = this;
    Cpu.user = &bus;
    z80_reset(&Cpu);
    Cpu.sp = 0xDFF0;
    Cpu.a = 0xAB, Cpu.f = 0x42, Cpu.b = 0x00, Cpu.c = 0x02, Cpu.d = 0xA5, Cpu.e = 0x1B, Cpu.h = Cpu.l = 0;
    Cpu.bc2 = 0x0200, Cpu.de2 = 0xC700, Cpu.hl2 = 0xC75F;
    Cpu.im = 1;
    Cpu.r = 29;
}

size_t SmsCpu::AddCode(const SmsBlock* b, size_t count)
{
    for (const SmsBlock* end = b + count; b < end; b++)
        if (b->run)
            _blocks[(uint64_t)b->place << 32 | b->addr] = b;
    return _blocks.size();
}

// The picture chip runs up to the end of the access before the access is made, as in MesenCE
void SmsCpu::Pass(uint32_t cycles)
{
    Clock += cycles;
    _memory->Exec((uint8_t)(cycles * 3));
}
uint8_t SmsCpu::Read(uint16_t addr, uint32_t cycles)
{
    Pass(cycles);
    const uint8_t value = _memory->Read(addr, MemoryOperationType::Read);
    if (Watch)
        Watch(WatchUser, Clock, addr, value, 0);
    return value;
}
void SmsCpu::Write(uint16_t addr, uint8_t value)
{
    Pass(3);
    if (Watch)
        Watch(WatchUser, Clock, addr, value, 1);
    _memory->Write(addr, value);
    if (_running && _memory->GetState().IsWriteRegister[addr >> 8])
        LookAtBanks();
}
uint8_t SmsCpu::In(uint16_t port)
{
    Pass(4);
    const uint8_t value = _memory->ReadPort((uint8_t)port);
    if (Watch)
        Watch(WatchUser, Clock, port & 0xFF, value, 2);
    return value;
}
void SmsCpu::Out(uint16_t port, uint8_t value)
{
    Pass(4);
    if (Watch)
        Watch(WatchUser, Clock, port & 0xFF, value, 3);
    _memory->WritePort((uint8_t)port, value);
    if (_running && !(port & 0xC1)) // 3E switches the cartridge itself off and on
        LookAtBanks();
}
uint8_t SmsCpu::Peek(uint16_t addr) { return _memory->DebugRead(addr); }
uint8_t SmsCpu::Vector() { return _memory->GetOpenBus(); }

uint32_t SmsCpu::PlaceOf(uint32_t addr)
{
    const AddressInfo i = _memory->GetAbsoluteAddress((uint16_t)addr);
    return i.Type == MemoryType::SmsPrgRom ? (uint32_t)i.Address : 0xFFFFFFFF;
}
// (memory is mapped in pieces of 256 bytes)
bool SmsCpu::Fits(const SmsBlock* b)
{
    const uint32_t shift = b->place - b->addr;
    for (uint32_t a = b->first; a < b->first + b->size; a = (a | 0xFF) + 1)
        if (PlaceOf(a) != a + shift)
            return false;
    return true;
}
void SmsCpu::LookAtBanks()
{
    if (!Cpu.code_changed && !Fits(_running))
        Cpu.code_changed = 1, Time.own_bank++;
}

void SmsCpu::Exec()
{
    const uint64_t before = Clock;
    Cpu.limit = Until; // until the picture is done, mostly
    const SmsBlock* b = nullptr;
    const bool waits = Cpu.halted != 0;
    const uint32_t place = waits ? 0 : PlaceOf(Cpu.pc);
    if (!waits && place != 0xFFFFFFFF)
    {
        const uint64_t key = (uint64_t)place << 32 | Cpu.pc;
        const auto it = _blocks.find(key);
        if (it != _blocks.end() && Fits(it->second))
            b = it->second;
        else
            Missed.insert(key);
    }
    if (b)
    {
        Cpu.code_changed = 0;
        _running = b;
        b->run(&Cpu);
        _running = nullptr;
        Time.compiled += Clock - before;
        Time.entries++;
    }
    else
    {
        z80_step(&Cpu);
        if (waits)
            Time.waiting += Clock - before;
        else if (place == 0xFFFFFFFF)
            Time.in_ram += Clock - before;
    }
    // An interrupt is entered in the same call, as in MesenCE's SmsCpu::Exec: so the call for one picture stops at the same place.
    const uint64_t asked = Clock;
    if (z80_interrupt(&Cpu))
        Time.waiting += Clock - asked;
    Time.all += Clock - before;
}

// ---- pads ----
uint8_t SmsControlManager::Buttons(uint8_t port) const
{
    const uint8_t one = Held[0], two = _console->GetModel() == SmsModel::GameGear ? 0 : Held[1];
    return (uint8_t)~(port == 0 ? (one & 0x3F) | (two & 0x03) << 6 : (two & 0x3C) >> 2);
}
// which: 0 TR and 1 TH of the first socket, 2 and 3 of the second, as the bits of port 3F lie
bool SmsControlManager::Line(int which) const
{
    static const uint8_t bits[4] = {0x20, 0x40, 0x08, 0x80}; // (the first is in the first port)
    if (_control >> which & 1)
        return (Buttons(which ? 1 : 0) & bits[which]) != 0;
    return (_control >> (which + 4) & 1) != 0;
}
uint8_t SmsControlManager::ReadPort(uint8_t port)
{
    const uint8_t value = Buttons(port);
    if (port == 0)
        return (value & ~0x20) | (Line(0) ? 0x20 : 0);
    return (value & ~0xC8) | (Line(3) ? 0x80 : 0) | (Line(1) ? 0x40 : 0) | (Line(2) ? 0x08 : 0);
}
void SmsControlManager::WriteControlPort(uint8_t value)
{
    const bool a = Line(1), b = Line(3);
    _control = value;
    if ((!a && Line(1)) || (!b && Line(3)))
        _console->GetVdp()->LatchHorizontalCounter();
}

// ---- console ----
static unique_ptr<SmsCart> BoardOf(const SmsFile& file, SmsMemoryManager* memory)
{
    switch (file.board)
    {
        case SMS_BOARD_SEGA: return std::make_unique<SmsSegaCart>(memory);
        case SMS_BOARD_CODEMASTERS: return std::make_unique<SmsCodemasterCart>(memory);
        case SMS_BOARD_KOREAN: return std::make_unique<SmsKoreanCart>(memory);
        case SMS_BOARD_MSX: return std::make_unique<SmsMsxCart>(memory);
        case SMS_BOARD_NEMESIS: return std::make_unique<SmsNemesisCart>(memory, file.used);
        default: return std::make_unique<SmsCart>(memory);
    }
}
SmsConsole::SmsConsole(const SmsFile& file, int console, const SmsOptions& options, const uint8_t* kept, uint32_t kept_size)
    : _model(console == SMS_GAME_GEAR ? SmsModel::GameGear : console == SMS_SG1000 ? SmsModel::Sg : SmsModel::Sms),
      _region(_model == SmsModel::GameGear ? (options.japan ? ConsoleRegion::NtscJapan : ConsoleRegion::Ntsc)
              : _model == SmsModel::Sms && options.pal ? ConsoleRegion::Pal : ConsoleRegion::Ntsc),
      _pads(this)
{
    vector<uint8_t> bytes(file.bytes, file.bytes + file.size), none;
    if (kept)
        _kept_size = std::min<uint32_t>(kept_size, SMS_KEPT_SIZE), _rest.GetBatteryManager()->Kept.assign(kept, kept + _kept_size);
    SetOptions(options);
    SmsFmAudio* no_fm = nullptr; // (never asked: EmuSettings has it switched off)
    _vdp.reset(new SmsVdp());
    _memory.reset(new SmsMemoryManager());
    _cpu.reset(new SmsCpu(this, _memory.get()));
    _psg.reset(new SmsPsg(&_rest, this));
    _board = BoardOf(file, _memory.get());
    _memory->Init(&_rest, this, bytes, none, _vdp.get(), &_pads, _board.get(), _psg.get(), no_fm);
    _vdp->Init(&_rest, this, _cpu.get(), &_pads, _memory.get());
    _vdp->SetRegion(Pal() ? ConsoleRegion::Pal : ConsoleRegion::Ntsc);
    _psg->SetRegion(Pal() ? ConsoleRegion::Pal : ConsoleRegion::Ntsc);
    if (_model != SmsModel::Sg)
    {
        const uint8_t* memory = (const uint8_t*)_rest.GetMemory(MemoryType::SmsCartRam).Memory;
        _given.assign(memory, memory + SMS_KEPT_SIZE);
    }
}
SmsConsole::~SmsConsole() = default;

void SmsConsole::SetOptions(const SmsOptions& options)
{
    // (the picture chip takes them up at the end of its next picture)
    _rest.GetSettings()->GetSmsConfig().RemoveSpriteLimit = options.sprites != 0;
    _rest.GetSettings()->GetSmsConfig().UseSgPalette = !options.sms_colours;
}
void SmsConsole::RunFrame(uint8_t pad1, uint8_t pad2)
{
    _pads.Held[0] = pad1, _pads.Held[1] = pad2;
    if (_model == SmsModel::Sg) // its button makes the same interrupt as the Master System's, where the picture chip sees to it
        _cpu->SetNmiLevel(_pads.IsPausePressed());
    _rest.GetSoundMixer()->Sound.clear();
    // A picture is done when the chip comes to the line behind its last one. A program that changes the number of lines at the wrong moments
    // makes it miss that line every time. So this ends without it as well: at first after the longest time between two pictures (one of
    // 192 lines, then one of 240), then each time a television's picture has passed. What has been drawn is shown.
    const uint16_t picture = _vdp->GetFrameCount();
    _cpu->Until = _cpu->Clock + (uint64_t)(_vdp->GetScanlineCount() + (_late ? 0 : 240 - 192 + 1)) * 228;
    while (picture == _vdp->GetFrameCount() && _cpu->Clock < _cpu->Until)
        _cpu->Exec();
    _late = picture == _vdp->GetFrameCount();
    if (_late)
    {
        memcpy(_rest.GetVideoDecoder()->Picture.data(), _vdp->GetScreenBuffer(false), SMS_WIDTH * SMS_LINES * sizeof(uint16_t));
        Lines = _vdp->GetState().VisibleScanlineCount;
    }
    _psg->Run();
    _psg->PlayQueuedAudio();
}
void SmsConsole::ProcessEndOfFrame()
{
    Lines = _vdp->GetState().VisibleScanlineCount;
    _cpu->PictureDone();
}
// The size of the save by which parts were changed, as SmsMemoryManager::SaveBattery has it. It never shrinks: a game that saves and
// then deletes its save has the memory as it was at the start, and the file still has to hear of it
const uint8_t* SmsConsole::Kept(uint32_t* used)
{
    *used = 0;
    if (_given.empty())
        return nullptr;
    const uint8_t* now = (const uint8_t*)_rest.GetMemory(MemoryType::SmsCartRam).Memory;
    const auto changed = [&](uint32_t from, uint32_t size) { return memcmp(now + from, _given.data() + from, size) != 0; };
    *used = changed(0x4000, 0x4000) ? 0x8000 : changed(0x2000, 0x2000) ? 0x4000 : changed(0, 0x2000) ? 0x2000 : 0;
    *used = _kept_size = std::max(*used, _kept_size);
    return now;
}

// ---- sms_machine.h ----
struct SmsMachine
{
    unique_ptr<SmsConsole> console;
};

SmsMachine* sms_machine_new(const SmsFile* file, int console, const SmsOptions* options, const uint8_t* kept, uint32_t kept_size)
{
    try
    {
        auto m = std::make_unique<SmsMachine>();
        m->console.reset(new SmsConsole(*file, console, *options, kept, kept_size));
        return m.release();
    }
    catch (const std::bad_alloc&)
    {
        return nullptr;
    }
}
void sms_machine_free(SmsMachine* m) { delete m; }
void sms_machine_options(SmsMachine* m, const SmsOptions* options) { m->console->SetOptions(*options); }
size_t sms_machine_code(SmsMachine* m, const SmsBlock* blocks, size_t count) { return m->console->GetCpu()->AddCode(blocks, count); }
void sms_machine_frame(SmsMachine* m, uint8_t pad1, uint8_t pad2) { m->console->RunFrame(pad1, pad2); }

SmsPicture sms_machine_picture(const SmsMachine* m, uint32_t* out)
{
    const uint16_t* points = m->console->GetEmulator()->GetVideoDecoder()->Picture.data();
    // The Game Gear's small screen shows the middle of what the chip draws
    const bool small = m->console->GetModel() == SmsModel::GameGear;
    const uint32_t lines = m->console->Lines, w = small ? 160 : SMS_WIDTH, h = small ? 144 : lines;
    const uint32_t left = (SMS_WIDTH - w) / 2, top = (lines - h) / 2;
    for (uint32_t y = 0; y < h; y++)
        for (uint32_t x = 0; x < w; x++)
        {
            const uint32_t p = points[(top + y) * SMS_WIDTH + left + x];
            const auto part = [&](int at) { const uint32_t v = p >> at & 31; return v << 3 | v >> 2; };
            *out++ = 0xFF000000u | part(0) << 16 | part(5) << 8 | part(10);
        }
    // Its points are wider than high: the screen is 4:3. A television's are 8:7 at 60 pictures a second, and 11:8 at 50
    return {w, h, small ? 4.0f / 3 : (float)w * (m->console->Pal() ? 11.0f / 8 : 8.0f / 7) / (float)h};
}
const int16_t* sms_machine_sound(const SmsMachine* m, uint32_t* pairs)
{
    const vector<int16_t>& s = m->console->GetEmulator()->GetSoundMixer()->Sound;
    *pairs = (uint32_t)(s.size() / 2);
    return s.data();
}
double sms_machine_rate(const SmsMachine* m) { return (double)m->console->GetMasterClockRate() / 228 / m->console->GetVdp()->GetScanlineCount(); }
const uint8_t* sms_machine_kept(const SmsMachine* m, uint32_t* used) { return m->console->Kept(used); }

void sms_machine_time(const SmsMachine* m, SmsMachineTime* time) { *time = m->console->GetCpu()->Time; }
size_t sms_machine_missed(const SmsMachine* m, char* text, size_t size)
{
    // text always ends with a 0 (when size > 0) and holds the leading whole lines that fit: once one doesn't, none after it
    size_t need = 0, put = 0;
    bool full = false;
    if (text && size)
        text[0] = 0;
    for (uint64_t key : m->console->GetCpu()->Missed)
    {
        char line[32];
        const int n = snprintf(line, sizeof line, "%u %u\n", (uint32_t)(key >> 32), (uint32_t)key);
        need += n;
        full = full || !text || put + n >= size;
        if (!full)
            memcpy(text + put, line, n + 1), put += n;
    }
    return need;
}
void sms_machine_watch(SmsMachine* m, SmsWatch watch, void* user)
{
    m->console->GetCpu()->Watch = watch;
    m->console->GetCpu()->WatchUser = user;
}
const uint8_t* sms_machine_memory(SmsMachine* m, uint32_t* size)
{
    const ConsoleMemoryInfo i = m->console->GetEmulator()->GetMemory(MemoryType::SmsWorkRam);
    *size = i.Size;
    return (const uint8_t*)i.Memory;
}
const Z80* sms_machine_processor(const SmsMachine* m) { return &m->console->GetCpu()->Cpu; }
