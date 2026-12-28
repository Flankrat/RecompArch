// SPDX-License-Identifier: GPL-3.0-or-later
// pce_machine.h: the wiring between MesenCE's PC Engine chips and RecompArch's HuC6280.
// MesenCE: Copyright (C) 2014-2026 Sour, 2026 contributors, GPL-3.0-or-later (CREDITS.md).
// Derived from MesenCE b21adf2: how Core/PCE/PceConsole.cpp starts a console and runs a picture, PceCpu.cpp's cycle and
// interrupts, the pads and the tap of Input/, the registers of CdRom/PceCdRom.cpp, the track questions of
// Shared/CdReader.h, and the widths of PceDefaultVideoFilter.h. Modified for RecompArch: MesenCE's processor is not in it.
#include "pce_rest.h"
#include "PCE/CdRom/PceArcadeCard.h"
#include "PCE/PceMemoryManager.h"
#include "PCE/PcePsg.h"
#include "PCE/PceSf2RomMapper.h"
#include "PCE/PceTimer.h"
#include "PCE/PceVce.h"
#include "PCE/PceVdc.h"
#include "PCE/PceVpc.h"

static_assert(PCE_POINTS == PceConstants::MaxScreenWidth && PCE_LINES == PceConstants::ScreenHeight);

// ---- the processor's side ----
static inline PceCpu* side(Huc6280* c) { return ((PceCpu::Bus*)c->user)->side; }
#define HUC6280_RD(c, a) (side(c)->Read((uint16_t)(a)))
#define HUC6280_WR(c, a, v) (side(c)->Write((uint16_t)(a), (uint8_t)(v)))
#define HUC6280_IDLE(c, n) (side(c)->Idle(n))
#define HUC6280_KNOWN(c, a, n) (side(c)->Known((uint16_t)(a), n))
#define HUC6280_VDC(c, reg, v) (side(c)->Vdc((uint16_t)(reg), (uint8_t)(v)))
#define HUC6280_SPEED(c, fast) (side(c)->Speed(fast))
#define HUC6280_TAM(c, which, v) (side(c)->Map((uint8_t)(which), (uint8_t)(v)))
#define HUC6280_TMA(c, which) (side(c)->Mapped((uint8_t)(which)))
#define HUC6280_LINES(c) (side(c)->Asking())
#include "huc6280/huc6280_blocks.h"
#include "huc6280_interp.inc"

static uint32_t code_read(Huc6280* c, uint32_t a) { return side(c)->Read((uint16_t)a); }
static void code_write(Huc6280* c, uint32_t a, uint32_t v) { side(c)->Write((uint16_t)a, (uint8_t)v); }
static void code_idle(Huc6280* c, uint32_t n) { side(c)->Idle(n); }
static void code_known(Huc6280* c, uint32_t a, uint32_t n) { side(c)->Known((uint16_t)a, n); }
static void code_set(Huc6280* c, uint32_t what, uint32_t v)
{
    if (what >= PCE_SET_MAP)
        side(c)->Map((uint8_t)what, (uint8_t)v);
    else if (what == PCE_SET_SPEED)
        side(c)->Speed(v != 0);
    else
        side(c)->Vdc((uint16_t)what, (uint8_t)v);
}
static uint32_t code_map(Huc6280* c, uint32_t which) { return side(c)->Mapped((uint8_t)which); }

// The place in the card whose byte stands at an address now.
static uint32_t place_of(void* memory, uint32_t a)
{
    const AddressInfo i = ((PceMemoryManager*)memory)->GetAbsoluteAddress(a);
    return i.Type == MemoryType::PcePrgRom ? (uint32_t)i.Address : 0xFFFFFFFF;
}

PceCpu::PceCpu(PceConsole* console) : _console(console), _memory(console->GetMemoryManager())
{
    bus.read = code_read;
    bus.write = code_write;
    bus.idle = code_idle;
    bus.known = code_known;
    bus.set = code_set;
    bus.map = code_map;
    bus.side = this;
    Cpu.user = &bus;
    huc6280_set_p(&Cpu, 0);
    Cpu.i = 1;
    // read without a cycle: the other chips aren't to move for it
    Cpu.pc = _memory->Read(HUC6280_VECTOR_RESET);
    Cpu.pc |= _memory->Read(HUC6280_VECTOR_RESET + 1) << 8;
}

size_t PceCpu::AddCode(const Huc6280Block* b, size_t count)
{
    for (const Huc6280Block* end = b + count; b < end; b++)
        if (b->run)
            Blocks[(uint64_t)b->place << 32 | b->addr] = b;
    return Blocks.size();
}

void PceCpu::Cycle()
{
    Cpu.cycles++;
    _memory->Exec();
    Cpu.interrupt = Cpu.i ? 0 : _memory->GetPendingIrqs();
}
uint8_t PceCpu::Asking() { return _memory->GetPendingIrqs(); }
void PceCpu::PictureDone()
{
    Cpu.limit = 0;
    _waited = Cpu.cycles == _last_cycles ? _waited + 1 : 0;
    _last_cycles = Cpu.cycles;
    if (_waited >= kLongestWait)
        Stuck = true, _console->LetGo();
}
uint8_t PceCpu::Read(uint16_t addr)
{
    if (Stuck)
        return 0xFF;
    Cycle();
    const uint8_t value = _memory->Read(addr);
    if (Watch)
        Watch(WatchUser, _console->GetMasterClock(), addr, value, 0);
    return value;
}
void PceCpu::Write(uint16_t addr, uint8_t value)
{
    if (Stuck)
        return;
    Cycle();
    if (Watch)
        Watch(WatchUser, _console->GetMasterClock(), addr, value, 1);
    _memory->Write(addr, value, MemoryOperationType::Write);
    if (_running && _console->HasBoard())
        LookAtBank();
}
void PceCpu::Idle(uint32_t cycles)
{
    for (; cycles && !Stuck; cycles--)
        Cycle();
}
// (a card's bytes don't change and nothing notices that they are read)
void PceCpu::Known(uint16_t addr, uint32_t bytes)
{
    if (Watch)
        for (; bytes; bytes--)
            Read(addr++);
    else
        Idle(bytes);
}
void PceCpu::Vdc(uint16_t reg, uint8_t value)
{
    if (Stuck)
        return;
    Cycle();
    if (Watch)
        Watch(WatchUser, _console->GetMasterClock(), reg, value, 2);
    _memory->WriteVdc(reg, value);
}
void PceCpu::Speed(bool fast) { _memory->SetSpeed(!fast); }
void PceCpu::Map(uint8_t which, uint8_t bank)
{
    _memory->SetMprValue(which, bank);
    if (_running)
        LookAtBank();
}
uint8_t PceCpu::Mapped(uint8_t which) { return _memory->GetMprValue(which); }

void PceCpu::LookAtBank()
{
    if (!Cpu.code_changed && !huc6280_block_fits(_running, place_of, _memory))
        Cpu.code_changed = 1, Time.own_bank++;
}

void PceCpu::Exec()
{
    const Huc6280Block* b = nullptr;
    const uint32_t place = place_of(_memory, Cpu.pc);
    if (place != 0xFFFFFFFF)
    {
        const uint64_t key = (uint64_t)place << 32 | Cpu.pc;
        const auto it = Blocks.find(key);
        if (it != Blocks.end())
            b = it->second;
        else
            Missed.insert(key);
    }
    const uint64_t before = Cpu.cycles;
    if (b)
    {
        Cpu.limit = UINT64_MAX; // until the picture is done
        Cpu.code_changed = 0;
        _running = b;
        b->run(&Cpu);
        _running = nullptr;
        Time.compiled += Cpu.cycles - before;
        Time.entries++;
    }
    else
    {
        huc6280_step(&Cpu);
        if (place == 0xFFFFFFFF)
            Time.in_ram += Cpu.cycles - before;
    }
    // An interrupt is entered in the same call, as in MesenCE's PceCpu::Exec: so a picture that ends in the instruction
    // before it ends behind it, and the call for one picture stops at the same place.
    if (Cpu.interrupt)
        huc6280_interrupt(&Cpu);
    Time.all += Cpu.cycles - before;
}

// ---- pads ----
uint8_t PceControlManager::Pad::Read() const
{
    if (quiet)
        return six ? 0x0F : 0;
    if (six && more) // every second time: the four other buttons, and all directions at once as a sign
        return cross ? 0 : 0x0F & ~(held >> 8);
    return 0x0F & ~(cross ? held >> 4 : held);
}
void PceControlManager::Pad::Write(uint8_t value)
{
    if ((value & 2) && !quiet)
        more = !more;
    quiet = value & 2;
    cross = value & 1;
}
uint8_t PceControlManager::ReadInputPort()
{
    if (_now.tap)
        return _port < 5 && (_now.connected >> _port & 1) ? _pads[_port].Read() : 0x0F;
    return _now.connected & 1 ? _pads[0].Read() : 0x0F;
}
// The tap gives the lines to one pad after the other: SEL going up with CLR down counts on, CLR going up with SEL up
// begins again. The others see both lines up.
void PceControlManager::WriteInputPort(uint8_t value)
{
    if (!_now.tap)
        return _pads[0].Write(value);
    if (!(value & 2) && !(_before & 1) && (value & 1) && _port < 5)
        _port++;
    if ((value & 1) && !(_before & 2) && (value & 2))
        _port = 0;
    _before = value;
    for (int i = 0; i < 5; i++)
        _pads[i].Write(i == _port ? value : 3);
}
void PceControlManager::UpdateInputState()
{
    _now = Next;
    for (int i = 0; i < 5; i++)
        _pads[i].held = _now.held[i], _pads[i].six = _now.six >> i & 1;
}

// ---- disc ----
DiscInfo::DiscInfo(const PceDisc& disc) : _disc(disc)
{
    for (uint32_t i = 0; i < disc.count; i++)
    {
        const PceDiscTrack& t = disc.tracks[i];
        Tracks.push_back({t.audio ? TrackFormat::Audio : TrackFormat::Mode1, t.first, t.end - 1, DiscPosition::FromLba(t.first)});
        DiscSectorCount = t.end;
    }
    EndPosition = DiscPosition::FromLba(DiscSectorCount + 150);
}
int32_t DiscInfo::GetTrack(uint32_t sector) const
{
    for (size_t i = 0; i < Tracks.size(); i++)
        if (sector >= Tracks[i].FirstSector && sector <= Tracks[i].LastSector)
            return (int32_t)i;
    return -1;
}
// The track behind the last one starts where that one ends: a game (Tenshi no Uta II) asks for it to say "to the end"
int32_t DiscInfo::GetTrackFirstSector(int32_t track) const
{
    const int32_t count = (int32_t)Tracks.size();
    return track < 0 || track > count ? -1 : track == count ? Tracks[track - 1].LastSector : Tracks[track].FirstSector;
}
const int16_t* DiscInfo::Music(uint32_t sector)
{
    if (sector != _at)
    {
        _at = sector;
        const int32_t track = GetTrack(sector);
        if (track < 0 || Tracks[track].Format != TrackFormat::Audio || !_disc.music(_disc.user, sector, _music))
            memset(_music, 0, sizeof _music);
    }
    return _music;
}

// ---- the CD unit ----
PceCdRom::PceCdRom(Emulator* emu, PceConsole* console, const PceDisc* disc) : _console(console)
{
    // Empty, but with the mark of memory that is ready for use: eight bytes that say "HUBM", where its end is and where the
    // next free byte. Some games take a memory without them for a broken one.
    static const uint8_t ready[8] = {'H', 'U', 'B', 'M', 0x00, 0xA0, 0x10, 0x80};
    memset(Kept, 0, PCE_KEPT_SIZE);
    memset(Kept + PCE_KEPT_SIZE, 0xFF, sizeof Kept - PCE_KEPT_SIZE);
    memcpy(Kept, ready, sizeof ready);
    emu->RegisterMemory(MemoryType::PceSaveRam, Kept, PCE_KEPT_SIZE);
    emu->RegisterMemory(MemoryType::PceCdromRam, _work.data(), (uint32_t)_work.size());
    if (disc)
        _drive.reset(new Drive(emu, console, this, *disc));
}
void PceCdRom::InitMemoryBanks(uint8_t* read[0x100], uint8_t* write[0x100], MemoryType kind[0x100], uint8_t* unmapped)
{
    for (int i = 0; i < 8; i++)
        read[0x80 + i] = write[0x80 + i] = _work.data() + i * PCE_BANK, kind[0x80 + i] = MemoryType::PceCdromRam;
    read[0xF7] = _locked ? unmapped : Kept;
    write[0xF7] = _locked ? nullptr : Kept; // (MesenCE writes into the bytes all unmapped banks share)
    kind[0xF7] = _locked ? MemoryType::None : MemoryType::PceSaveRam;
}
uint32_t PceCdRom::GetCurrentSector()
{
    return _drive->player.GetStatus() == CdAudioStatus::Inactive ? _drive->scsi.GetState().Sector : _drive->player.GetCurrentSector();
}
void PceCdRom::Ask()
{
    PceMemoryManager* memory = _console->GetMemoryManager();
    if (_asks & _drive->happened)
        memory->SetIrqSource(PceIrqSource::Irq2);
    else
        memory->ClearIrqSource(PceIrqSource::Irq2);
}
void PceCdRom::SetIrqSource(PceCdRomIrqSource source)
{
    if (_reset & 2) // the drive is held in its reset
        return;
    _drive->happened |= (uint8_t)source;
    Ask();
}
void PceCdRom::ClearIrqSource(PceCdRomIrqSource source)
{
    _drive->happened &= ~(uint8_t)source;
    Ask();
}
void PceCdRom::MixSound(vector<int16_t>& sound, uint32_t rate)
{
    if (!_drive || sound.empty()) // (what they have made waits for the next picture)
        return;
    _drive->player.MixAudio(sound.data(), (uint32_t)(sound.size() / 2), rate);
    _drive->adpcm.MixAudio(sound.data(), (uint32_t)(sound.size() / 2), rate);
}
uint8_t PceCdRom::ReadDrive(uint16_t reg)
{
    using namespace ScsiSignal;
    PceScsiBus& scsi = _drive->scsi;
    switch (reg)
    {
        case 0: return scsi.GetStatus();
        case 1: return scsi.GetDataPort();
        case 2: return _asks | (scsi.CheckSignal(Ack) ? 0x80 : 0);
        case 3: return _drive->happened | (_drive->right ? 0 : 2);
        case 5: return (uint8_t)_drive->sample;
        case 6: return (uint8_t)(_drive->sample >> 8);
        case 7: ClearIrqSource(PceCdRomIrqSource::SubCode); return 0;
        case 8:
        {
            const uint8_t value = scsi.GetDataPort();
            if (scsi.CheckSignal(Req) && scsi.CheckSignal(Io) && !scsi.CheckSignal(Cd))
                scsi.SetAckWithAutoClear(), scsi.UpdateState();
            return value;
        }
        case 15: return _drive->fader.Read();
        default: return _drive->adpcm.Read(reg); // 9 to 14
    }
}
void PceCdRom::WriteDrive(uint16_t reg, uint8_t value)
{
    using namespace ScsiSignal;
    PceScsiBus& scsi = _drive->scsi;
    switch (reg)
    {
        case 0:
            for (const bool on : {true, false})
                scsi.SetSignalValue(Sel, on), scsi.UpdateState();
            break;
        case 1: scsi.SetDataPort(value), scsi.UpdateState(); break;
        case 2:
            scsi.SetSignalValue(Ack, value & 0x80), scsi.UpdateState();
            _asks = value & 0x7F;
            Ask();
            break;
        case 4:
            scsi.SetSignalValue(Rst, value & 2), scsi.UpdateState();
            if (value & 2) // no more questions from the drive itself
                _asks &= 0x8F, Ask();
            break;
        case 5: // the other side's sample. A second time shortly after does nothing: 700 clocks by MesenCE's measurement
            if (_console->GetMasterClock() < _drive->next)
                break;
            _drive->right = !_drive->right;
            _drive->sample = _drive->right ? _drive->player.GetRightSample() : _drive->player.GetLeftSample();
            _drive->next = _console->GetMasterClock() + 700;
            break;
        case 15: _drive->fader.Write(value); break;
        default:
            if (reg >= 8)
                _drive->adpcm.Write(reg, value);
            break;
    }
}
uint8_t PceCdRom::Read(uint16_t addr)
{
    if (_drive && (addr & 0x3FF) < 0x10 && (addr & 0x3FF) != 4)
    {
        if ((addr & 0x3FF) == 3) // (as below)
            _locked = true, _console->GetMemoryManager()->UpdateCdRomBanks();
        return ReadDrive(addr & 0x3FF);
    }
    switch (addr & 0x3FF)
    {
        case 2: return _asks;
        case 3: // reading it locks the memory; bit 1: which side's sample a CD game would get
            _locked = true;
            _console->GetMemoryManager()->UpdateCdRomBanks();
            return 2;
        case 4: return _reset;
        case 0xC0: return 0x00; // what tells a Super CD-ROM unit from the first one
        case 0xC1: return 0xAA;
        case 0xC2: return 0x55;
        case 0xC3: return 0x03;
        default: return (addr & 0x3FF) < 0x10 ? 0x00 : 0xFF;
    }
}
void PceCdRom::Write(uint16_t addr, uint8_t value)
{
    const uint16_t reg = addr & 0x3FF;
    if (_drive && reg == 4)
        _reset = value & 15;
    if (_drive && reg < 0x10 && reg != 7)
        return WriteDrive(reg, value);
    switch (addr & 0x3FF)
    {
        case 2: _asks = value; break;
        case 4: _reset = value & 15; break;
        case 7:
            if (_locked == !(value & 0x80))
                break;
            _locked = !(value & 0x80);
            _console->GetMemoryManager()->UpdateCdRomBanks();
            break;
        default: break;
    }
}

// ---- console ----
PceConsole::PceConsole(const PceCard& card, const PceDisc* disc, bool arcade, bool supergrafx, const uint8_t* kept, uint32_t kept_size)
    : _super(supergrafx), _disc(disc != nullptr)
{
    vector<uint8_t> bytes(card.bytes, card.bytes + card.size);
    if (_super) // it was sold in Japan and France, never as a TurboGrafx: the pad port says so to a program that asks
        _rest.GetSettings()->GetPcEngineConfig().ConsoleType = PceConsoleType::SuperGrafx;
    _unit.reset(new PceCdRom(&_rest, this, disc));
    if (kept)
        memcpy(_unit->Kept, kept, std::min<uint32_t>(kept_size, PCE_KEPT_SIZE));
    if (_disc && arcade)
        _board.reset(new PceArcadeCard(this, &_rest));
    else if (card.size > 0x80 * PCE_BANK) // more than fits: the board Street Fighter II has
        _board.reset(new PceSf2RomMapper(this));
    _vce.reset(new PceVce(&_rest, this));
    _vpc.reset(new PceVpc(&_rest, this, _vce.get()));
    _vdc.reset(new PceVdc(&_rest, this, _vpc.get(), _vce.get(), false));
    if (_super)
        _vdc2.reset(new PceVdc(&_rest, this, _vpc.get(), _vce.get(), true));
    _vpc->ConnectVdc(_vdc.get(), _vdc2.get());
    _timer.reset(new PceTimer(this));
    _psg.reset(new PcePsg(&_rest, this));
    _memory.reset(new PceMemoryManager(&_rest, this, _vpc.get(), _vce.get(), &_pads, _psg.get(), _timer.get(), _board.get(), _unit.get(), bytes,
                                       _disc ? 0x30000 : card.memory ? 0x8000 : 0, _disc));
    _cpu.reset(new PceCpu(this));
}
PceConsole::~PceConsole() = default;
uint64_t PceConsole::GetMasterClock() { return _memory->GetState().CycleCount; }

void PceConsole::RunFrame()
{
    _rest.GetSoundMixer()->Sound.clear();
    if (_cpu->Stuck) // the last picture stays
        return;
    const uint32_t picture = _vdc->GetFrameCount();
    while (picture == _vdc->GetFrameCount())
        _cpu->Exec();
    if (_cpu->Stuck) // (the sound of all the pictures it waited for: too late to play)
        return _rest.GetSoundMixer()->Sound.clear();
    _psg->Run();
    _psg->PlayQueuedAudio();
    _unit->MixSound(_rest.GetSoundMixer()->Sound, _rest.GetSoundMixer()->Rate);
}
// (a long copy may run through several pictures: so the sound is fetched here as well)
void PceConsole::ProcessEndOfFrame()
{
    _psg->Run();
    _psg->PlayQueuedAudio();
    _cpu->PictureDone();
}
// With nothing to draw ("burst mode") a chip gives the processor every second access. It takes up the two switches at the next
// picture as well, so they are off too.
void PceConsole::LetGo()
{
    for (PceVdc* chip : {_vdc.get(), _vdc2.get()})
        if (chip)
        {
            PceVdcState& s = chip->GetState();
            s.BurstModeEnabled = true;
            s.NextBackgroundEnabled = s.NextSpritesEnabled = false;
        }
}

// ---- pce_machine.h ----
struct PceMachine
{
    unique_ptr<PceConsole> console;
};

static PceMachine* make(const PceCard* card, const PceDisc* disc, bool arcade, bool supergrafx, const uint8_t* kept, uint32_t kept_size)
{
    try
    {
        auto m = std::make_unique<PceMachine>();
        m->console.reset(new PceConsole(*card, disc, arcade, supergrafx, kept, kept_size));
        return m.release();
    }
    catch (const std::bad_alloc&)
    {
        return nullptr;
    }
}
PceMachine* pce_machine_new(const PceCard* card, int supergrafx, const uint8_t* kept, uint32_t kept_size)
{
    return make(card, nullptr, false, supergrafx != 0, kept, kept_size);
}
PceMachine* pce_machine_new_cd(const PceCard* system_card, const PceDisc* disc, int arcade, int supergrafx, const uint8_t* kept, uint32_t kept_size)
{
    return disc->count ? make(system_card, disc, arcade != 0, supergrafx != 0, kept, kept_size) : nullptr;
}
// What the console's own system looks for: the second sector of the first data track says "PC Engine CD-ROM SYSTEM" at 20h.
// "(for SuperGRAFX)" at 80h is homebrew's own mark (MesenCE's IsSuperGrafxCd).
int pce_disc_is_game(const PceDisc* disc, int* supergrafx)
{
    if (supergrafx)
        *supergrafx = 0;
    for (uint32_t i = 0; i < disc->count; i++)
        if (!disc->tracks[i].audio)
        {
            uint8_t bytes[2048];
            if (!disc->data(disc->user, disc->tracks[i].first + 1, bytes) || memcmp(bytes + 0x20, "PC Engine CD-ROM SYSTEM", 23))
                return 0;
            if (supergrafx)
                *supergrafx = !memcmp(bytes + 0x80, "(for SuperGRAFX)", 16);
            return 1;
        }
    return 0;
}
void pce_machine_free(PceMachine* m) { delete m; }
size_t pce_machine_code(PceMachine* m, const Huc6280Block* blocks, size_t count) { return m->console->GetCpu()->AddCode(blocks, count); }
void pce_machine_frame(PceMachine* m, const PcePads* pads)
{
    // (before the picture, not at its end as in MesenCE: the buttons count one picture earlier, and the pads are there from the
    // first moment on, when a program may look for a tap or a pad with six buttons)
    m->console->GetControlManager()->Next = *pads;
    m->console->GetControlManager()->UpdateInputState();
    m->console->RunFrame();
}
const uint16_t* pce_machine_points(const PceMachine* m) { return m->console->GetEmulator()->GetVideoDecoder()->Picture.data(); }

PcePicture pce_machine_picture(const PceMachine* m, int edges, uint32_t* out)
{
    // Three bits each for green, red and blue, from the top. The console makes a television's signal of them; these are the
    // even steps in between.
    const auto colour = [](uint32_t p) {
        const auto part = [&](int at) { return ((p >> at & 7) * 255 + 3) / 7; };
        const uint32_t g = part(6), r = part(3), b = part(0);
        if (p & 0x200)
            return 0xFF000000u | (299 * r + 587 * g + 114 * b) / 1000 * 0x010101u;
        return 0xFF000000u | r << 16 | g << 8 | b;
    };
    uint32_t colours[0x400];
    for (uint32_t p = 0; p < 0x400; p++)
        colours[p] = colour(p);
    const uint16_t *points = pce_machine_points(m), *widths = points + PCE_POINTS * PCE_LINES;
    const uint32_t top = edges ? 0 : 7, lines = PCE_LINES - top - (edges ? 0 : 3);
    const uint32_t side = edges ? 0 : PceConstants::RowOverscanSize, wide = 256 + 2 * (PceConstants::RowOverscanSize - side); // in the widest points
    uint32_t same = widths[top];
    for (uint32_t y = top; y < top + lines; y++)
        if (widths[y] != same)
            same = 0;
    PcePicture p = {same ? wide * 4 / same : wide * 4, lines, (float)wide * 8 / 7 / (float)lines};
    for (uint32_t y = 0; y < lines; y++)
    {
        const uint32_t clocks = widths[top + y] >= 2 && widths[top + y] <= 4 ? widths[top + y] : 4;
        const uint16_t* row = points + (top + y) * PCE_POINTS + PceConstants::GetLeftOverscan((uint8_t)clocks) + side * 4 / clocks;
        for (uint32_t x = 0; x < p.width; x++)
            *out++ = colours[row[same ? x : x / clocks] & 0x3FF];
    }
    return p;
}
const int16_t* pce_machine_sound(const PceMachine* m, uint32_t* pairs)
{
    const vector<int16_t>& s = m->console->GetEmulator()->GetSoundMixer()->Sound;
    *pairs = (uint32_t)(s.size() / 2);
    return s.data();
}
double pce_machine_rate(const PceMachine* m)
{
    return (double)PceConstants::MasterClockRate / PceConstants::ClockPerScanline / m->console->GetVce()->GetScanlineCount();
}
int pce_machine_stuck(const PceMachine* m) { return m->console->GetCpu()->Stuck; }
const uint8_t* pce_machine_kept(const PceMachine* m) { return m->console->GetCdRom()->Kept; }

void pce_machine_time(const PceMachine* m, PceMachineTime* time) { *time = m->console->GetCpu()->Time; }
size_t pce_machine_missed(const PceMachine* m, char* text, size_t size)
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
void pce_machine_watch(PceMachine* m, PceWatch watch, void* user)
{
    m->console->GetCpu()->Watch = watch;
    m->console->GetCpu()->WatchUser = user;
}
const uint8_t* pce_machine_memory(PceMachine* m, uint32_t* size)
{
    const ConsoleMemoryInfo i = m->console->GetEmulator()->GetMemory(MemoryType::PceWorkRam);
    *size = i.Size;
    return (const uint8_t*)i.Memory;
}
const Huc6280* pce_machine_processor(const PceMachine* m) { return &m->console->GetCpu()->Cpu; }
