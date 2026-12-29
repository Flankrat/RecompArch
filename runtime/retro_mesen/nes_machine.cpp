// SPDX-License-Identifier: GPL-3.0-or-later
// nes_machine.h: the wiring between MesenCE's NES chips and RecompArch's 6502.
// MesenCE: Copyright (C) 2014-2026 Sour, 2026 contributors, GPL-3.0-or-later (CREDITS.md).
// Derived from MesenCE b21adf2: how Core/NES/NesConsole.cpp starts a console and runs a picture, NesCpu.cpp's cycle,
// interrupt lines and memory copies, NesSoundMixer.cpp's sum of the channels, and the pads' shift registers of
// NesControlManager.cpp and Input/NesController.h. Modified for RecompArch: MesenCE's processor is not in it.
#include "nes_rest.h"
#include "NES/APU/NesApu.h"
#include "NES/BaseMapper.h"
#include "NES/DefaultNesPpu.h"
#include "NES/NesMemoryManager.h"
#include "NES/RomData.h"
#include "Utilities/miniz.h"
#include "nes_machine.h"
#include "nes_old_headers.h"

// ---- the processor's side ----
static inline NesCpu* side(M6502* c) { return ((NesCpu::Bus*)c->user)->side; }
#define M6502_RD(c, a) (side(c)->Read((uint16_t)(a)))
#define M6502_WR(c, a, v) (side(c)->Write((uint16_t)(a), (uint8_t)(v)))
#define M6502_KNOWN(c, a, v) ((void)side(c)->Read((uint16_t)(a)))
#define M6502_RD_OPCODE(c, a) (side(c)->Read((uint16_t)(a), true))
#define M6502_IMPLEMENT
#include "m6502/m6502_blocks.h"
#include "m6502_interp.inc"

static uint32_t code_read(M6502* c, uint32_t a) { return side(c)->Read((uint16_t)a); }
static uint32_t code_opcode(M6502* c, uint32_t a) { return side(c)->Read((uint16_t)a, true); }
static void code_write(M6502* c, uint32_t a, uint32_t v) { side(c)->Write((uint16_t)a, (uint8_t)v); }

// The place in the cartridge's program whose byte stands at an address now.
static uint32_t place_of(void* board, uint32_t a)
{
    if (a < 0x4020 || a > 0xFFFF)
        return 0xFFFFFFFF;
    const AddressInfo i = ((BaseMapper*)board)->GetAbsoluteAddress((uint16_t)a);
    return i.Type == MemoryType::NesPrgRom ? (uint32_t)i.Address : 0xFFFFFFFF;
}

NesCpu::NesCpu(NesConsole* console) : _console(console)
{
    bus.read = code_read;
    bus.opcode = code_opcode;
    bus.write = code_write;
    bus.side = this;
    Cpu.user = &bus;
}

size_t NesCpu::AddCode(const M6502Block* b, size_t count)
{
    for (const M6502Block* end = b + count; b < end; b++)
        if (b->run)
            Blocks[(uint64_t)b->place << 32 | b->addr] = b;
    return Blocks.size();
}

void NesCpu::SetMasterClockDivider(ConsoleRegion region)
{
    _before = region == ConsoleRegion::Pal ? 8 : region == ConsoleRegion::Dendy ? 7 : 6;
    _after = region == ConsoleRegion::Pal || region == ConsoleRegion::Dendy ? 8 : 6;
    _halt_at_opcode = region == ConsoleRegion::Pal;
}

void NesCpu::Reset(bool soft, ConsoleRegion region)
{
    _nmi_line = _halt = _sprites = _sample = _abort = _sample_read = _writing = false;
    if (!soft) // (the chip's reset leaves these as they are)
        _nmi_was = _nmi = _dummy = false;
    _irq = 0;
    NesMemoryManager* m = _console->GetMemoryManager();
    // read without a cycle: the picture and sound chips aren't to move for it
    Cpu.pc = m->Read(ResetVector);
    Cpu.pc |= m->Read(ResetVector + 1) << 8;
    if (soft)
        Cpu.s -= 3;
    else
        Cpu.a = Cpu.x = Cpu.y = 0, Cpu.s = 0xFD, m6502_set_p(&Cpu, 0);
    Cpu.i = 1;
    Cpu.interrupt = Cpu.jammed = Cpu.lines = 0;
    _cycles = (uint64_t)-1;
    _clock = region == ConsoleRegion::Pal ? 16 : region == ConsoleRegion::Dendy ? 15 : 12;
    for (int i = 0; i < 8; i++) // what the chip does before the program's first instruction
        Begin(true), End(true);
}

// One cycle is the picture chip's clocks up to the access, the access, and those behind it. A write's access is later.
void NesCpu::Begin(bool read)
{
    _clock += read ? _before - 1 : _before + 1;
    _console->GetPpu()->Run(_clock - 1);
    _cycles++;
    _console->ProcessCpuClock();
}
void NesCpu::End(bool read)
{
    _clock += read ? _after + 1 : _after - 1;
    _console->GetPpu()->Run(_clock - 1);
    _nmi |= _nmi_line && !_nmi_was;
    _nmi_was = _nmi_line;
    Cpu.lines = (uint8_t)((_nmi ? M6502_NMI : 0) | (_irq & _irq_mask ? M6502_IRQ : 0));
}

uint8_t NesCpu::Read(uint16_t addr, bool opcode)
{
    if (!(Cpu.lines & M6502_NMI))
        _nmi = false; // the processor has seen to it
    if (_halt && (opcode || !_halt_at_opcode))
    {
        const uint64_t before = _cycles;
        Halted(addr);
        Cpu.cycles += _cycles - before;
        m6502_cycle_begins(&Cpu);
    }
    Begin(true);
    const uint8_t value = _console->GetMemoryManager()->Read(addr, MemoryOperationType::Read);
    End(true);
    if (Watch)
        Watch(WatchUser, _cycles, addr, value, 0);
    if (_console->GetPpu()->GetFrameCount() != _picture)
        Cpu.limit = 0; // the picture is done
    return value;
}
void NesCpu::Write(uint16_t addr, uint8_t value)
{
    if (!(Cpu.lines & M6502_NMI))
        _nmi = false;
    _writing = true;
    Begin(false);
    _console->GetMemoryManager()->Write(addr, value, MemoryOperationType::Write);
    End(false);
    _writing = false;
    if (addr >= 0x4020 && _running && !m6502_block_fits(_running, place_of, _console->GetMapper()))
        Cpu.code_changed = 1, Time.own_bank++;
    if (Watch)
        Watch(WatchUser, _cycles, addr, value, 1);
    if (_console->GetPpu()->GetFrameCount() != _picture)
        Cpu.limit = 0;
}

void NesCpu::StopDmcTransfer()
{
    if (!_sample)
        return;
    if (_halt) // not begun yet: it doesn't take place
        _sample = _dummy = _halt = false;
    else // begun: it can only be broken off in its first cycle
        _abort = true;
}

// The processor stands still at its next read while sprites (page _sprite_page) or a sound sample's byte are copied.
// Copies read in even cycles and write in odd ones; in cycles nothing happens in, the read it stopped at is repeated.
// (On a European console this begins only where the processor reads an opcode, see Read; so the samples' reads never
// come between two reads of a pad there.)
void NesCpu::Halted(uint16_t addr)
{
    NesMemoryManager* m = _console->GetMemoryManager();
    const bool inside = (addr & 0xFFE0) == 0x4000; // the chip's own registers stay selected while it stands still
    const auto idle = [&] { m->Read(addr, MemoryOperationType::DmaRead), End(true); };
    _halt = false;
    Begin(true);
    idle();
    if (_abort)
    {
        _sample = _abort = false;
        if (!_sprites)
        {
            _dummy = false;
            return;
        }
    }
    // a sprite's cycle counts as one of the two a sample waits for
    const auto next = [&] {
        if (_abort)
            _sample = _abort = _dummy = _halt = false;
        else if (_halt)
            _halt = false;
        else
            _dummy = false;
        Begin(true);
    };
    uint32_t moved = 0; // half bytes of the sprites: a read, a write, ...
    uint8_t value = 0;
    while (_sample || _sprites)
    {
        if (!(_cycles & 1))
        {
            if (_sample && !_halt && !_dummy)
            {
                next();
                _sample_read = true;
                value = HaltedRead(_console->GetApu()->GetDmcReadAddress(), inside);
                _sample_read = false;
                End(true);
                _sample = _abort = false;
                _console->GetApu()->SetDmcReadBuffer(value);
                if (_halt) // on some chips another sample begins at once
                    Halted(addr);
            }
            else if (_sprites)
            {
                next();
                value = HaltedRead((uint16_t)(_sprite_page << 8 | moved >> 1), inside);
                End(true);
                moved++;
            }
            else
                next(), idle();
        }
        else if (_sprites && (moved & 1))
        {
            next();
            m->Write(0x2004, value, MemoryOperationType::DmaWrite);
            End(true);
            if (++moved == 0x200)
                _sprites = false;
        }
        else
            next(), idle();
    }
}

// A copy's read. If the processor stopped at one of its own registers, that register answers too, by the low five
// address lines: 4015 clears its flag, the pads move on, and the pads' lines and the cartridge's meet on the bus.
uint8_t NesCpu::HaltedRead(uint16_t addr, bool inside)
{
    NesMemoryManager* m = _console->GetMemoryManager();
    const MemoryOperationType copy = MemoryOperationType::DmaRead;
    if (!inside)
        return addr >= 0x4015 && addr <= 0x401A ? m->GetOpenBus() : m->Read(addr, copy);
    const uint16_t own = 0x4000 | (addr & 0x1F);
    if (own == 0x4015)
    {
        const uint8_t value = m->Read<NesCpuBusType::Internal>(own, copy);
        if (own != addr)
            m->Read<NesCpuBusType::External>(addr, copy);
        return value;
    }
    if (own != 0x4016 && own != 0x4017)
        return m->Read(addr, copy);
    const uint8_t pad = m->Read(own, copy);
    if (own == addr)
        return pad;
    const uint8_t rest = _console->GetControlManager()->GetOpenBusMask((uint8_t)(own & 1)), other = m->Read(addr, copy);
    m->SetOpenBus<NesCpuBusType::External>((uint8_t)((other & rest) | (pad & ~rest)));
    return (uint8_t)((other & rest) | (pad & other & ~rest));
}

void NesCpu::Exec()
{
    _picture = _console->GetPpu()->GetFrameCount();
    BaseMapper* board = _console->GetMapper();
    const M6502Block* b = nullptr;
    const uint32_t place = Cpu.interrupt || Cpu.jammed ? 0xFFFFFFFF : place_of(board, Cpu.pc);
    if (place != 0xFFFFFFFF)
    {
        const uint64_t key = (uint64_t)place << 32 | Cpu.pc;
        const auto it = Blocks.find(key);
        if (it != Blocks.end() && m6502_block_fits(it->second, place_of, board))
            b = it->second;
        else
            Missed.insert(key);
    }
    const uint64_t before = Cpu.cycles;
    const bool in_ram = Cpu.pc < 0x8000;
    if (b)
    {
        Cpu.limit = UINT64_MAX; // until the picture is done, see Read
        Cpu.code_changed = 0;
        _running = b;
        b->run(&Cpu);
        _running = nullptr;
        Time.compiled += Cpu.cycles - before;
        Time.entries++;
    }
    else
    {
        m6502_step(&Cpu);
        if (in_ram)
            Time.in_ram += Cpu.cycles - before;
    }
    // An interrupt that the last instruction asked for is entered in the same call, as MesenCE's NesCpu::Exec does
    // (NesCpu.cpp 170-184: IRQ() right after the instruction). So a picture that ends during the instruction ends
    // after the interrupt's seven cycles, and the frame call stops where MesenCE's does.
    if (Cpu.interrupt && !Cpu.jammed)
        m6502_step(&Cpu);
    Time.all += Cpu.cycles - before;
}

// ---- pads ----
uint8_t NesControlManager::ReadRam(uint16_t addr)
{
    const uint32_t port = addr & 1;
    const uint8_t rest = _console->GetMemoryManager()->GetOpenBus(GetOpenBusMask((uint8_t)port));
    if (!Connected[port])
    {
        _where = addr;
        return rest;
    }
    // reads in cycles that follow each other are one to the pad
    const uint64_t now = _console->GetMasterClock();
    if (_where != addr || _when[port] < now - 1)
    {
        if (_strobe)
            _shift[port] = _held[port];
        _last[port] = _shift[port] & 1;
        _shift[port] = (uint8_t)(_shift[port] >> 1 | 0x80); // behind the eight buttons: ones
    }
    _when[port] = now;
    _where = addr;
    return rest | _last[port];
}
void NesControlManager::WriteRam(uint16_t, uint8_t value)
{
    _value = value; // the lines change only as the next even cycle begins
    _pending = _console->GetMasterClock() & 1 ? 1 : 2;
}
void NesControlManager::ProcessWrites()
{
    if (--_pending)
        return;
    const bool was = _strobe;
    _strobe = _value & 1;
    if (was && !_strobe)
        memcpy(_shift, _held, 2);
}

// ---- mixer ----
NesSoundMixer::NesSoundMixer(NesConsole*) : _steps(blip_new(NES_SOUND_RATE)) {}
NesSoundMixer::~NesSoundMixer() { blip_delete(_steps); }
void NesSoundMixer::SetRegion(ConsoleRegion region) { blip_set_rates(_steps, NesConstants::GetClockRate(region), NES_SOUND_RATE); }
void NesSoundMixer::Reset()
{
    blip_clear(_steps);
    _times.clear();
    memset(_change, 0, sizeof _change);
    memset(_level, 0, sizeof _level);
    _before = 0;
}
void NesSoundMixer::AddDelta(AudioChannel channel, uint32_t time, int16_t delta)
{
    if (delta)
        _times.push_back(time), _change[(int)channel][time] += delta;
}
// The console's two converters aren't straight lines: the louder it is already, the less a channel adds.
int NesSoundMixer::Mixed()
{
    const auto level = [&](AudioChannel c) { return (double)_level[(int)c]; };
    const double pulses = level(AudioChannel::Square1) + level(AudioChannel::Square2);
    const double others = level(AudioChannel::DMC) + 2.7516713261 * level(AudioChannel::Triangle) + 1.8493587125 * level(AudioChannel::Noise);
    const uint32_t a = (uint16_t)(95.88 * 5000.0 / (8128.0 / pulses + 100.0)), b = (uint16_t)(159.79 * 5000.0 / (22638.0 / others + 100.0));
    double sum = a + b;
    for (AudioChannel c : {AudioChannel::MMC5, AudioChannel::Namco163, AudioChannel::Sunsoft5B, AudioChannel::VRC6})
        sum += level(c); // the cartridge's own channels, as they come out of MesenCE's boards
    return (int16_t)sum;
}
void NesSoundMixer::PlayAudioBuffer(uint32_t time)
{
    std::sort(_times.begin(), _times.end());
    _times.erase(std::unique(_times.begin(), _times.end()), _times.end());
    for (uint32_t t : _times)
    {
        for (int c = 0; c < 11; c++)
            _level[c] += _change[c][t], _change[c][t] = 0;
        const int16_t now = (int16_t)(Mixed() * 4);
        blip_add_delta(_steps, t, now - _before);
        _before = now;
    }
    _times.clear();
    blip_end_frame(_steps, time);
    const size_t had = Sound.size();
    Sound.resize(had + blip_samples_avail(_steps));
    blip_read_samples(_steps, Sound.data() + had, (int)(Sound.size() - had), 0);
}

// ---- console ----
NesConsole::NesConsole(unique_ptr<BaseMapper> board, RomData& data, const std::map<string, vector<uint8_t>>& kept) : _board(std::move(board))
{
    _region = data.Info.System == GameSystem::NesPal ? ConsoleRegion::Pal : data.Info.System == GameSystem::Dendy ? ConsoleRegion::Dendy : ConsoleRegion::Ntsc;
    _rest.GetBatteryManager()->Kept = kept;
    _board->Initialize(this, data);
    // the order matters: each part asks the console for the ones before it
    _mixer.reset(new NesSoundMixer(this));
    _memory.reset(new NesMemoryManager(this, _board.get()));
    _cpu.reset(new NesCpu(this));
    _apu.reset(new NesApu(this));
    _pads.reset(new NesControlManager(this));
    _ppu.reset(new DefaultNesPpu(this));
    _board->InitSpecificMapper(data);
    _memory->RegisterIODevice(_ppu.get());
    _memory->RegisterIODevice(_apu.get());
    _memory->RegisterIODevice(_pads.get());
    _memory->RegisterIODevice(_board.get());
    _cpu->SetMasterClockDivider(_region);
    _board->SetRegion(_region);
    _ppu->UpdateTimings(_region);
    _apu->SetRegion(_region);
    _mixer->SetRegion(_region);
    _mixer->Reset();
    _ppu->Reset(false);
    _apu->Reset(false);
    _memory->Reset(false);
    _cpu->Reset(false, _region);
    _board->OnAfterResetPowerOn();
}
NesConsole::~NesConsole() = default;
uint8_t NesConsole::GetOpenBus() { return _memory->GetOpenBus(); }

void NesConsole::Reset()
{
    _memory->Reset(true);
    _ppu->Reset(true);
    _apu->Reset(true);
    _cpu->Reset(true, _region);
    _mixer->Reset();
    _board->OnAfterResetPowerOn();
}
void NesConsole::ProcessCpuClock()
{
    if (_board->HasCpuClockHook())
        _board->ProcessCpuClock();
    _apu->ProcessCpuClock();
    if (_pads->HasPendingWrites())
        _pads->ProcessWrites();
}
void NesConsole::RunFrame()
{
    _mixer->Sound.clear();
    const uint32_t picture = _ppu->GetFrameCount();
    while (picture == _ppu->GetFrameCount())
        _cpu->Exec();
    _board->EndFrame();
    _apu->EndFrame();
}

// ---- nes_machine.h ----
struct NesMachine
{
    unique_ptr<NesConsole> console;
    bool flash = false; // it keeps its save in its own program chip
};
// A list of changes (IPS) from first to last byte, all of them inside the chip. Asked before MesenCE's reader gets it, which believes
// what a file says: a list cut off or one that shortens the chip would make it read past the end of its memory.
static bool whole_list(const uint8_t* p, size_t size, size_t chip)
{
    static const char begin[] = "PATCH", end[] = "EOF";
    if (size < 8 || memcmp(p, begin, 5))
        return false;
    size_t at = 5;
    while (size - at >= 5) // (a change is 6 bytes or more; the end is 3)
    {
        const size_t where = (size_t)p[at] << 16 | (size_t)p[at + 1] << 8 | p[at + 2];
        size_t count = (size_t)p[at + 3] << 8 | p[at + 4];
        at += 5;
        if (count)
        {
            if (size - at < count)
                return false;
            at += count;
        }
        else // so often the same byte
        {
            if (size - at < 3)
                return false;
            count = (size_t)p[at] << 8 | p[at + 1];
            at += 3;
        }
        if (where + count > chip)
            return false;
    }
    return size - at == 3 && !memcmp(p + at, end, 3);
}
static RomInfo no_file;
RomInfo& Emulator::GetRomInfo() { return no_file; }

static const char* fill(RomData& d, const uint8_t* file, size_t length)
{
    NesFile f;
    const NesFileResult r = nes_file_read(file, length, &f);
    if (r != NES_FILE_OK)
        return nes_file_message(r);
    if (f.console != NES_CONSOLE_NES)
        return "This is an arcade version of a game, for a cabinet with other hardware than the NES's. RecompArch doesn't know it yet.";
    NesRomInfo& i = d.Info;
    i.Format = RomFormat::iNes;
    i.IsNes20Header = f.version == 2;
    i.MapperID = (uint16_t)f.mapper;
    i.SubMapperID = (uint8_t)f.submapper;
    i.HasBattery = f.battery;
    i.HasTrainer = f.trainer_size != 0;
    i.Mirroring = f.mirroring == NES_MIRROR_FOUR_SCREENS ? MirroringType::FourScreens
                  : f.mirroring == NES_MIRROR_VERTICAL   ? MirroringType::Vertical : MirroringType::Horizontal;
    i.System = f.timing == NES_TIMING_PAL ? GameSystem::NesPal : f.timing == NES_TIMING_DENDY ? GameSystem::Dendy : GameSystem::NesNtsc;
    memcpy((void*)&i.Header, file, sizeof i.Header);
    d.PrgRom.assign(f.prg, f.prg + f.prg_size);
    d.ChrRom.assign(f.chr, f.chr + f.chr_size);
    d.TrainerData.assign(f.trainer, f.trainer + f.trainer_size);
    if (f.version != 2) // an old header can't say everything: what is known of this very cartridge counts
        if (const NesOldHeader* known = nes_old_header((uint32_t)mz_crc32(mz_crc32(0, f.prg, f.prg_size), f.chr, f.chr_size)))
        {
            if (known->mapper)
                i.MapperID = known->mapper, i.SubMapperID = known->submapper;
            if (known->european)
                i.System = GameSystem::NesPal;
        }
    if (f.version == 2) // older files don't say; then the boards say what they usually have
        d.WorkRamSize = f.prg_ram, d.SaveRamSize = f.prg_save_ram, d.ChrRamSize = f.chr_ram, d.SaveChrRamSize = f.chr_save_ram;
    return nullptr;
}

NesMachine* nes_machine_new(const uint8_t* file, size_t length, const NesKept* kept, uint32_t parts, const char** why)
{
    RomData data;
    *why = fill(data, file, length);
    if (*why)
        return nullptr;
    unique_ptr<BaseMapper> board = nes_board(data);
    if (!board)
        return *why = "This game's cartridge has a board that RecompArch doesn't know yet.", nullptr;
    std::map<string, vector<uint8_t>> had;
    for (uint32_t k = 0; kept && k < parts; k++)   // (a part without a name, or without bytes, is left out)
        if (kept[k].name && (kept[k].bytes || !kept[k].size))
            had[kept[k].name].assign(kept[k].bytes, kept[k].bytes + kept[k].size);
    if (const auto list = had.find(NES_KEPT_FLASH); list != had.end() && !whole_list(list->second.data(), list->second.size(), data.PrgRom.size()))
        had.erase(list);
    auto m = std::make_unique<NesMachine>();
    m->flash = data.Info.MapperID == 111 || (data.Info.MapperID == 30 && data.Info.HasBattery);
    m->console.reset(new NesConsole(std::move(board), data, had));
    return m.release();
}
void nes_machine_free(NesMachine* m) { delete m; }
size_t nes_machine_code(NesMachine* m, const M6502Block* blocks, size_t count) { return m->console->GetCpu()->AddCode(blocks, count); }
void nes_machine_frame(NesMachine* m, const uint8_t pads[2])
{
    memcpy(m->console->GetControlManager()->Buttons, pads, 2);
    m->console->RunFrame();
}
void nes_machine_reset(NesMachine* m) { m->console->Reset(); }
const uint16_t* nes_machine_picture(const NesMachine* m) { return m->console->GetEmulator()->GetVideoDecoder()->Picture.data(); }
const int16_t* nes_machine_sound(const NesMachine* m, uint32_t* count)
{
    const vector<int16_t>& s = m->console->GetSoundMixer()->Sound;
    *count = (uint32_t)s.size();
    return s.data();
}
uint32_t nes_machine_rate(const NesMachine* m) { return m->console->GetRegion() == ConsoleRegion::Ntsc ? 60099 : 50007; }

int nes_machine_kept(NesMachine* m, uint32_t part, NesKept* kept)
{
    auto& parts = m->console->GetEmulator()->GetBatteryManager()->Kept;
    if (!part)
    {
        // MesenCE hands over a list only when something differs from the file. So the one from before goes first (a save that the game
        // deleted would stay in it), and an empty one is a list too: with none the family would take the game for one that keeps nothing
        if (m->flash)
            parts.erase(NES_KEPT_FLASH);
        m->console->GetMapper()->SaveBattery();
        if (m->flash && parts.empty())
            parts[NES_KEPT_FLASH] = {'P', 'A', 'T', 'C', 'H', 'E', 'O', 'F'};
    }
    for (auto& p : parts)
        if (!part--)
            return *kept = {p.first.c_str(), p.second.data(), (uint32_t)p.second.size()}, 1;
    return 0;
}

void nes_machine_time(const NesMachine* m, NesMachineTime* time) { *time = m->console->GetCpu()->Time; }
size_t nes_machine_missed(const NesMachine* m, char* text, size_t size)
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
void nes_machine_watch(NesMachine* m, void (*watch)(void*, uint64_t, uint16_t, uint8_t, int), void* user)
{
    m->console->GetCpu()->Watch = watch;
    m->console->GetCpu()->WatchUser = user;
}
uint8_t nes_machine_peek(NesMachine* m, uint32_t address) { return m->console->GetMemoryManager()->GetInternalRam()[address & 0x7FF]; }

// The chip has no colours in it, it makes the signal of an American television: twelve steps for one turn of the colour
// wave, each at one of two heights that belong to the brightness (bits 4 and 5), and where the wave is high says the hue
// (bits 0 to 3). Bits 6 to 8 make a third of the turn weaker each. The heights are measurements (nesdev.org, "NTSC video").
void nes_machine_colours(uint32_t rgb[512])
{
    static const double low[4] = {0.228, 0.312, 0.552, 0.880}, high[4] = {0.616, 0.840, 1.100, 1.100};
    for (int n = 0; n < 512; n++)
    {
        const int hue = n & 15, level = hue > 13 ? 1 : n >> 4 & 3;
        double y = 0, i = 0, q = 0;
        for (int t = 0; t < 12; t++)
        {
            const auto in = [&](int from) { return (from + t) % 12 < 6; };
            double v = hue == 0 || (hue < 13 && in(hue)) ? high[level] : low[level];
            if (hue < 14 && (((n & 0x40) && in(0)) || ((n & 0x80) && in(4)) || ((n & 0x100) && in(8))))
                v *= 0.746;
            v = (v - 0.312) / (1.100 - 0.312) / 12;
            const double turn = 3.14159265358979 * (t + 4) / 6; // where the television's colour wave begins
            y += v, i += 2 * v * cos(turn), q += 2 * v * sin(turn);
        }
        const auto part = [&](double v) { return (uint32_t)(255 * std::min(1.0, std::max(0.0, v)) + 0.5); };
        rgb[n] = part(y + 0.956 * i + 0.621 * q) << 16 | part(y - 0.272 * i - 0.647 * q) << 8 | part(y - 1.106 * i + 1.703 * q);
    }
}
