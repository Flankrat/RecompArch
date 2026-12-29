// SPDX-License-Identifier: GPL-3.0-or-later
// dc_machine.cpp: the clock, the order of events, interrupts, the address map, and the main
// processor's own units (timers, transfers, serial port). See dc_machine.h.
#ifdef __clang__
#pragma STDC FENV_ACCESS ON         // the program chooses the PC's rounding here: nothing worked out beforehand or moved across that
#endif
#include "dreamcast/dc_machine.h"

#include <algorithm>
#include <cstddef>
#include <cstdio>
#include <cstring>

#include "superh/sh4_interp.inc"

static DcMachine& Of(ShCpu* cpu) { return *static_cast<DcMachine*>(static_cast<DcBusHead*>(cpu->user)); }

// Around everything of ours that runs while the program does: the flags the PC collects belong to the program
// (sh_fpu.h), and our own sums, or the library's, must not add to them.
struct HostCode
{
    const uint32_t flags = sh4_host_fpu_mark();
    HostCode() = default;
    HostCode(const HostCode&) = delete;
    ~HostCode() { sh4_host_fpu_back(flags); }
};

// ---- the hooks of dc_bus.h
uint32_t DcRead(ShCpu* cpu, uint32_t a, int size) { HostCode ours; return Of(cpu).Read(a, size); }
void DcWrite(ShCpu* cpu, uint32_t a, uint32_t v, int size) { HostCode ours; Of(cpu).Write(a, v, size); }
void DcSrWritten(ShCpu* cpu) { Of(cpu).attention = true; }     // (recompiled code returns by itself after these two)
void DcSleep(ShCpu* cpu) { Of(cpu).sleeping = Of(cpu).attention = true; }

// Into the program's own handler for something an instruction caused. That takes time like everything
// else: if it didn't, a handler that causes the same thing again would stop the clock, and Run() would
// never come back. While SR.BL is set the processor can't take another one; a console starts again from
// its BIOS then. There is nothing to start again from here, so the program has come to its end.
constexpr int EXCEPTION_COST = 8;                   // cycles, roughly
void DcMachine::Exception(uint32_t code, uint32_t return_pc)
{
    expevt = code;
    cpu.cycles -= EXCEPTION_COST;
    if (!(cpu.sr & SH_SR_BL)) return sh4_enter_exception(&cpu, return_pc, 0x100);
    cpu.pc = return_pc;
    char text[100];
    std::snprintf(text, sizeof text, "exception %03X at %08X while handling another one: the program has stopped", code, return_pc);
    HostCode ours;
    if (log && !stopped) log(text);
    Leave(DC_LEAVE_CRASHED);
}

void DcTrapa(ShCpu* cpu, uint32_t imm, uint32_t next_pc)
{
    Of(cpu).tra = imm << 2;
    Of(cpu).Exception(0x160, next_pc);
}
// The opcode a call into our own BIOS replacement lies behind (dc_bios.h); no SH-4 has it
constexpr uint32_t HOST_CALL = 0xFFFD;
void DcIllegal(ShCpu* cpu, uint32_t op, uint32_t pc, int in_slot)
{
    DcMachine& m = Of(cpu);
    if (op == HOST_CALL && !in_slot && pc >= DC_OWN_CALLS && pc < DC_OWN_VECTORS + 0x800)
    {
        cpu->cycles -= EXCEPTION_COST;
        m.OwnCall(pc);
        m.attention = true;
        return;
    }
    if (op == HOST_CALL && !in_slot && m.host_call)
    {
        cpu->pc = cpu->pr;                          // the call returns to its caller unless it decides otherwise
        cpu->cycles -= EXCEPTION_COST;              // (a caller at the call's own address mustn't stop the clock either)
        HostCode ours;
        m.host_call(int((pc & DC_RAM_MASK) / 2));
        m.attention = true;
        return;
    }
    if (++m.illegal <= DC_ILLEGAL_LOGGED && m.log)
    {
        HostCode ours;
        char text[80];
        std::snprintf(text, sizeof text, "illegal instruction %04X at %08X%s", op, pc, in_slot ? " in a delay slot" : "");
        m.log(text);
    }
    m.Exception(in_slot ? 0x1A0 : 0x180, in_slot ? pc - 2 : pc);
}
void DcFpuOff(ShCpu* cpu, uint32_t pc, int in_slot)
{
    Of(cpu).Exception(in_slot ? 0x820 : 0x800, in_slot ? pc - 2 : pc);
}
// PREF on E0000000-E3FFFFFF sends one of the two 32-byte store queues; elsewhere it only warms the cache
void DcPref(ShCpu* cpu, uint32_t a)
{
    if (a >> 26 != 0x38) return;
    DcMachine& m = Of(cpu);
    const uint32_t which = a >> 5 & 1, to = (m.qacr[which] & 0x1C) << 24 | (a & 0x03FFFFE0);
    const uint8_t* q = m.store_queue + which * 32;
    if (dc_is_ram(to)) { std::memcpy(m.ram + (to & DC_RAM_MASK), q, 32); return; }
    HostCode ours;
    if ((to >> 26 & 7) == 4) m.Area4(to, q, 32);
    else
        for (int i = 0; i < 32; i += 4)
        {
            uint32_t v;
            std::memcpy(&v, q + i, 4);
            m.Write(to + i, v, 4);
        }
}

// ---- making one
DcMachine::DcMachine()
    : ram_(0x1000000 + 16), vram(0x800000 + 16), sound_ram(0x200000 + 16), flash(DC_FLASH_SIZE + 16, 0xFF), on_chip_ram(0x2000 + 16), font(DcFont())
{                                                   // (16 bytes more, the flash too: an access may start on the last one)
    ram = ram_.data();
    time_up = false;
    cpu.user = static_cast<DcBusHead*>(this);
    aica.ram = sound_ram.data();
    arm.ram = sound_ram.data(), arm.bus = this, arm.io_read = ArmRead, arm.io_write = ArmWrite;
    Reset();
}

void DcMachine::Reset()
{
    void* self = cpu.user;
    cpu = ShCpu{};
    cpu.user = self;
    cpu.sr = SH_SR_MD | SH_SR_RB | SH_SR_BL | SH_SR_IMASK;
    cpu.fpscr = SH_FPSCR_DN | 1;
    cpu.pc = 0xA0000000;
    std::fill(std::begin(due), std::end(due), DC_NEVER);
    slice_end = 0;
    sleeping = attention = stopped = false;
    comes_back_.clear();
    illegal = drawings = 0;
    trail = 0;
    most_fragments = 0;
    next_show = 0;
    plain.clear();
    // The four numbers marked [F] are credited to Flycast, see dc_machine.h
    plain[0x1F000030] = 0x040205C1;                 // which SH-4 this is [F]
    tra = expevt = intevt = ccr = mmucr = dmaor = 0;
    qacr[0] = qacr[1] = 0;
    icr = 0, tstr = 0, scif_control = 0;
    watch_count = watch_control = 0, watch_since = 0;
    for (auto& x : ipr) x = 0;
    for (auto& x : timer) x = DcTimer();
    for (auto& x : dma) x = DcDmaChannel();
    std::fill(std::begin(dma_end), std::end(dma_end), DC_NEVER);
    std::fill(&irq_state[0], &irq_state[3], 0u);
    std::fill(&irq_mask[0][0], &irq_mask[0][0] + 9, 0u);
    std::fill(std::begin(sb), std::end(sb), 0u);
    sb[0x888 / 4] = 1;                              // 13000000 is the other layout than 11000000 (Area4); programs may say otherwise
    std::fill(std::begin(pvr), std::end(pvr), 0u);
    pvr[0] = 0x17FD11DB, pvr[1] = 0x11;             // the graphics chip's name [F] and version
    pvr[0xCC / 4] = 0x00150104, pvr[0xD8 / 4] = 0x01060359, pvr[0xD0 / 4] = 0x100;     // [F], [F]; 262 lines, about 60 a second
    disc_sound = DcDiscSound();
    disc_head = 0;
    music_sector_ = ~0u;
    waiting_.clear(), interrupted_.clear();
    frame_start = 0;
    field = frames = 0;
    ta = DcTa();
    unknown.clear();
    unknown_more = 0;
    {                                               // the sound processor starts held in reset; its memory stays
        DcArm7 fresh;
        fresh.ram = arm.ram, fresh.bus = arm.bus, fresh.io_read = arm.io_read, fresh.io_write = arm.io_write;
        arm = fresh;
    }
    aica.Reset();
    arm_time = sound_samples = 0;
    sound_syncing_ = false;
    ScheduleLine();
}

bool DcMachine::LoadRam(uint32_t addr, const void* data, size_t size)
{
    uint8_t* p = size <= 0x1000000 ? Ptr(addr, uint32_t(size)) : nullptr;
    if (p && size) std::memcpy(p, data, size);      // (memcpy wants real pointers even for 0 bytes)
    code_check_++;
    return p;
}
uint8_t* DcMachine::Ptr(uint32_t a, uint32_t size)
{
    return dc_is_ram(a) && size <= 0x1000000 - (a & DC_RAM_MASK) ? ram + (a & DC_RAM_MASK) : nullptr;
}

void DcMachine::AddCode(const ShCode* code, unsigned count)
{
    interpreted_.resize((0x1000000 >> 6) + 1);
    for (unsigned i = 0; i < count; i++)
    {
        for (uint32_t k = 0; k < code[i].entry_count; k++) code_[code[i].entries[k]].push_back(uint32_t(pieces_.size()));
        pieces_.push_back({&code[i], 0, false});
    }
}
const ShCode* DcMachine::Native(uint32_t pc)
{
    const auto it = code_.find(pc);
    if (it == code_.end()) return nullptr;
    for (const uint32_t i : it->second)
    {
        Piece& p = pieces_[i];
        if (p.checked != code_check_)
        {
            const uint32_t size = p.code->end - p.code->start;
            const uint8_t* bytes = Ptr(p.code->start, size);
            p.fits = bytes && sh_code_hash(bytes, size) == p.code->hash;
            p.checked = code_check_;
        }
        if (p.fits) return p.code;
    }
    return nullptr;
}

// The interpreter's own ways in, as a table for a game's library: so compiled and interpreted code can't differ in them
const DcHostCalls& DcMachine_HostCalls()
{
    static_assert(offsetof(DcBusHead, ram) == 0 && offsetof(DcBusHead, time_up) == sizeof(void*));
    static const DcHostCalls calls = {sizeof(DcHostCalls), sizeof(ShCpu), DcRead, DcWrite, DcPref, DcSleep, DcTrapa, DcIllegal, DcFpuOff, DcSrWritten,
                                      [](float x, float y, float add) { return fmaf(x, y, add); }};
    return calls;
}

constexpr size_t BEGUN_LIMIT = 65536;               // a runaway program goes everywhere
void DcMachine::Interpreted(uint32_t pc, uint64_t cycles)
{
    interpreted_time_ += cycles;
    interpreted_[dc_is_ram(pc) ? (pc & DC_RAM_MASK) >> 6 : interpreted_.size() - 1]++;
    if (begins_ && dc_is_ram(pc))
    {
        HostCode ours;
        const auto back = comes_back_.find(pc);
        if (back != comes_back_.end()) { if (!--back->second) comes_back_.erase(back); }
        else if (begun_.size() < BEGUN_LIMIT || begun_.count(pc)) begun_[pc]++;
    }
    begins_ = false;
}
std::string DcMachine::NativeReport() const
{
    std::string out;
    char line[120];
    const uint64_t all = native_time_ + interpreted_time_;
    std::snprintf(line, sizeof line, "compiled %.4f %% of the program's time, %llu instructions interpreted, %zu pieces\n",
                  all ? 100.0 * double(native_time_) / double(all) : 0.0, (unsigned long long)instructions, pieces_.size());
    out += line;
    // the same order on every PC: the most first, then by address
    auto list = [&](const char* format, std::vector<std::pair<uint32_t, uint32_t>> rows, size_t most) {
        std::sort(rows.begin(), rows.end(), [](auto& a, auto& b) { return a.second != b.second ? a.second > b.second : a.first < b.first; });
        for (size_t i = 0; i < rows.size() && i < most; i++) std::snprintf(line, sizeof line, format, rows[i].first, rows[i].second), out += line;
    };
    std::vector<std::pair<uint32_t, uint32_t>> rows;
    // Compiled code stands for one address only, the usual one (8C...). A program that empties the caches runs through
    // another view of the same memory meanwhile: that stays with the interpreter, and the build step need not know.
    for (const auto& [at, times] : begun_) if (at >> 29 == 4) rows.push_back({at, times});
    list("start %08X %u\n", std::move(rows), BEGUN_LIMIT);
    rows.clear();
    for (const auto& [at, times] : begun_) if (at >> 29 != 4) rows.push_back({at, times});
    list("other view %08X %u\n", std::move(rows), 200);
    rows.clear();
    for (size_t i = 0; i + 1 < interpreted_.size(); i++)
        if (interpreted_[i]) rows.push_back({0x8C000000 + uint32_t(i << 6), interpreted_[i]});
    list("around %08X %u\n", std::move(rows), 200);
    if (!interpreted_.empty() && interpreted_.back()) std::snprintf(line, sizeof line, "outside main memory %u\n", interpreted_.back()), out += line;
    return out;
}

// ---- time
void DcMachine::Schedule(DcEvent e, uint64_t at)
{
    due[e] = at;
    if (at < slice_end) Reslice();
}
// Something changed that may let an interrupt in: the processor stops at the next instruction, recompiled
// code too (cgen.py, 'exact': it looks at the cycles behind each access outside main memory)
void DcMachine::Attend()
{
    slice_end = now();
    cpu.cycles = 0;
    attention = true;
}
// Something is due before the processor would have stopped by itself: stop it earlier. The time that
// has passed stays the same; only the rest of the slice gets shorter.
void DcMachine::Reslice()
{
    const uint64_t t = now(), next = std::max(t, *std::min_element(std::begin(due), std::end(due)));
    if (next >= slice_end) return;
    cpu.cycles = int32_t(next - t);
    slice_end = next;
}

void DcMachine::Run(uint64_t until)
{
    const uint64_t host = sh4_host_fpu_enter(cpu.fpscr);
    while (now() < until)
    {
        // everything that is due, the earliest first; equals in the order of DcEvent
        for (;;)
        {
            const auto e = std::min_element(std::begin(due), std::end(due));
            if (*e > now()) break;
            *e = DC_NEVER;
            HostCode ours;
            Happen(int(e - std::begin(due)));
        }
        attention = false;
        begins_ |= TakeInterrupt();
        const uint64_t t = now(), next = std::min(until, *std::min_element(std::begin(due), std::end(due)));
        if (sleeping || stopped)                    // nothing runs until the next event
        {
            slice_end = std::max(t + 1, next);
            cpu.cycles = 0;
            continue;
        }
        const uint64_t length = std::min<uint64_t>(next - t, 1u << 20);
        cpu.cycles = int32_t(length);
        slice_end = t + length;
        // Recompiled code only runs what surely fits into the slice, and the interpreter the few instructions up
        // to its end. So whatever happens, happens at the same instruction with and without recompiled code.
        while (cpu.cycles > 0 && !attention)
        {
            if (!code_.empty())
            {
                if (const ShCode* code = Native(cpu.pc))
                {
                    const uint32_t pc = cpu.pc;
                    const int32_t before = cpu.cycles;
                    const uint64_t from = now();
                    time_up = false;
                    code->run(&cpu);
                    native_entries++;
                    native_time_ += now() - from;
                    begins_ = !time_up;
                    if (cpu.pc != pc || cpu.cycles != before) continue;
                }
                const uint32_t pc = cpu.pc;
                const uint32_t op = dc_is_ram(pc) ? SH_FETCH(&cpu, pc) : 0;
                const uint64_t from = now();
                instructions += uint64_t(sh4_step(&cpu));
                Interpreted(pc, now() - from);
                // jsr, jmp, bsr, bsrf: what they go to is the beginning of something
                begins_ = (op & 0xF0DF) == 0x400B || op >> 12 == 0xB || (op & 0xF0FF) == 0x0003;
                continue;
            }
            instructions += uint64_t(sh4_step(&cpu));
        }
    }
    sh4_host_fpu_keep(&cpu);
    sh4_host_fpu_leave(host);
}

void DcMachine::Happen(int event)
{
    switch (event)
    {
    case DC_EV_LINE: Line(); break;
    case DC_EV_TMU0: case DC_EV_TMU1: case DC_EV_TMU2: TimerSync(event - DC_EV_TMU0); TimerSchedule(event - DC_EV_TMU0); break;
    case DC_EV_RENDER:
        Raise(DC_IRQ_RENDER_VIDEO), Raise(DC_IRQ_RENDER_ISP), Raise(DC_IRQ_RENDER_TSP);
        break;
    case DC_EV_CH2:
        dma[2].control |= 2, dma[2].count = 0;      // the transfer is done
        sb[0x808 / 4] = 0;
        Raise(DC_IRQ_CH2);
        break;
    case DC_EV_PVR_DMA: sb[0x1C18 / 4] = 0; Raise(DC_IRQ_PVR_DMA); break;
    case DC_EV_MAPLE: sb[0xC18 / 4] = 0; Raise(DC_IRQ_MAPLE); break;
    case DC_EV_G2_0: case DC_EV_G2_1: case DC_EV_G2_2: case DC_EV_G2_3:
        sb[(0x1818 + (event - DC_EV_G2_0) * 0x20) / 4] = 0;
        Raise(DC_IRQ_G2_0 + event - DC_EV_G2_0);
        break;
    case DC_EV_DMAC:
        for (int i = 0; i < 4; i++)
            if (dma_end[i] <= now()) dma_end[i] = DC_NEVER, dma[i].control |= 2, dma[i].count = 0;
        Schedule(DC_EV_DMAC, *std::min_element(std::begin(dma_end), std::end(dma_end)));
        for (int i = 0; i < 4; i++) DmaTry(i);      // one that was asked for while another one moved starts now
        break;
    case DC_EV_WATCHDOG: WatchdogSync(); WatchdogSchedule(); break;
    case DC_EV_SOUND: SoundSync(); SoundSchedule(); break;
    default: break;
    }
}

// ---- interrupts
void DcMachine::Raise(int irq)
{
    irq_state[irq >> 5] |= 1u << (irq & 31);
    Attend();
}

bool DcMachine::TakeInterrupt()
{
    if (stopped) return false;
    // the system chip has three wires; the processor sees them as levels 6, 4 and 2
    int level = 0;
    uint32_t code = 0;
    auto offer = [&](int l, uint32_t c) { if (l > level) level = l, code = c; };
    for (int wire = 0; wire < 3; wire++)            // mask[0]: the strongest
        for (int r = 0; r < 3; r++)
            if (irq_state[r] & irq_mask[wire][r]) offer(6 - wire * 2, 0x320 + uint32_t(wire) * 0x40);
    // of several with the same level the first one here (the SH7750 manual, table 19.5)
    for (int i = 0; i < 4; i++)
        if ((dma[i].control & 6) == 6) offer(ipr[2] >> 8 & 15, 0x640 + uint32_t(i) * 0x20);
    for (int i = 0; i < 3; i++)
        if ((timer[i].control & 0x120) == 0x120) offer(ipr[0] >> (12 - i * 4) & 15, 0x400 + uint32_t(i) * 0x20);
    if (scif_control & 0x80) offer(ipr[2] >> 4 & 15, 0x760);     // serial port: always ready to send
    if ((watch_control & 0x48) == 8) offer(ipr[1] >> 12 & 15, 0x560);
    if (level <= int(cpu.sr >> 4 & 15) || (cpu.sr & SH_SR_BL && !sleeping)) return false;
    sleeping = false;
    interrupts++;
    intevt = code;
    for (const uint64_t x : {now(), uint64_t(cpu.pc) << 32 | code}) trail = (trail ^ x) * 0x9E3779B97F4A7C15ull, trail ^= trail >> 32;
    if (!code_.empty() && (comes_back_.size() < BEGUN_LIMIT || comes_back_.count(cpu.pc))) comes_back_[cpu.pc]++;
    sh4_enter_exception(&cpu, cpu.pc, 0x600);
    attention = false;
    return true;
}

// ---- the address map
uint32_t DcMachine::Read(uint32_t a, int size)
{
    auto from = [&](const std::vector<uint8_t>& v, uint32_t at) {
        uint32_t x = 0;
        std::memcpy(&x, &v[at], size_t(size));
        return x;
    };
    if (a >= 0xE0000000)
    {
        if (a >= 0xFC000000) return OnChipRead(a & 0x1FFFFFFF, size);
        if (a < 0xE4000000)
        {
            uint32_t x = 0;
            std::memcpy(&x, store_queue + std::min<uint32_t>(a & 63, 64 - uint32_t(size)), size_t(size));
            return x;
        }
        return 0;                                   // the caches' and address tables' own memory
    }
    if (a >= 0x7C000000 && a < 0x80000000) return from(on_chip_ram, (a >> (ccr & 0x80 ? 13 : 1) & 0x1000) | (a & 0xFFF));
    const uint32_t p = a & 0x1FFFFFFF;
    switch (p >> 26)
    {
    case 0:
        // The console's boot memory: nothing is there and we need nothing from it. KallistiOS reads all 2 MB once, which a real
        // drive waits for before it answers. Counted as one address, so that it doesn't push out what is worth knowing
        // Its first instruction isn't 0, as nothing that starts a computer begins with nothing: a program that reads a pointer from
        // address 0 (Rockbot: argv[0] of a library that gives no argv) finds one that isn't null there. Ours is a nop (0009)
        if (p < 0x00200000) { Unknown(0, false, 0); return p < 2 ? 0x0009u >> p * 8 : 0; }
        if (p >= 0x00800000 && p < 0x01000000) { SoundSync(); return from(sound_ram, p & 0x1FFFFF); }
        if (p >= 0x00200000 && p < 0x00240000) return from(flash, p & 0x1FFFF);
        if (p >= (DC_FONT_AT & 0x1FFFFFFF) && p < (DC_FONT_AT & 0x1FFFFFFF) + DC_FONT_SIZE) return from(font, p - (DC_FONT_AT & 0x1FFFFFFF));
        if (p >= 0x005F6000 && p < 0x005F8000) return SystemRead(p & 0x1FFC) >> (p & 3) * 8;
        if (p >= 0x005F8000 && p < 0x005FA000) return PvrRead(p & 0x1FFC);
        if (p == 0x00710000 || p == 0x00710004)     // the clock that runs on a battery, in two halves
        {
            const uint32_t seconds = clock_base + uint32_t(now() / DC_CLOCK);
            return p & 4 ? seconds & 0xFFFF : seconds >> 16;
        }
        if (p >= 0x00700000 && p < 0x00708000) { SoundSync(); return aica.Read(p & 0x7FFF, size); }     // the sound chip
        if (p >= 0x00700000 && p < 0x00710000) return Plain(p & ~3u) >> (p & 3) * 8;
        break;
    case 1:
        if (!(p & 0x01000000)) return from(vram, p & 0x7FFFFF);
        {
            uint32_t x = 0;
            for (int i = 0; i < size; i++) x |= uint32_t(vram[DcVram32(p + uint32_t(i))]) << i * 8;
            return x;
        }
    case 3: { uint32_t x = 0; std::memcpy(&x, ram + (p & DC_RAM_MASK), size_t(size)); return x; }
    case 7: return OnChipRead(p, size);
    }
    Unknown(p, false, 0);
    return 0;
}

void DcMachine::Write(uint32_t a, uint32_t v, int size)
{
    auto to = [&](std::vector<uint8_t>& m, uint32_t at) { std::memcpy(&m[at], &v, size_t(size)); };
    if (a >= 0xE0000000)
    {
        if (a >= 0xFC000000) OnChipWrite(a & 0x1FFFFFFF, v, size);
        else if (a < 0xE4000000) std::memcpy(store_queue + std::min<uint32_t>(a & 63, 64 - uint32_t(size)), &v, size_t(size));
        else if (a >> 24 == 0xF0) code_check_++;    // one line of the instruction cache
        return;
    }
    if (a >= 0x7C000000 && a < 0x80000000) return to(on_chip_ram, (a >> (ccr & 0x80 ? 13 : 1) & 0x1000) | (a & 0xFFF));
    const uint32_t p = a & 0x1FFFFFFF;
    switch (p >> 26)
    {
    case 0:
        if (p >= 0x00800000 && p < 0x01000000) { SoundSync(); return to(sound_ram, p & 0x1FFFFF); }
        if (p >= 0x005F6000 && p < 0x005F8000) return SystemWrite(p & 0x1FFC, v);
        if (p >= 0x005F8000 && p < 0x005FA000) return PvrWrite(p & 0x1FFC, v);
        if (p >= 0x00700000 && p < 0x00708000) { SoundSync(); return SoundWrite(p & 0x7FFF, v, size, false); }
        if (p >= 0x00700000 && p < 0x00710000) { plain[p & ~3u] = v; return; }
        break;
    case 1:
        if (!(p & 0x01000000)) return to(vram, p & 0x7FFFFF);
        for (int i = 0; i < size; i++) vram[DcVram32(p + uint32_t(i))] = uint8_t(v >> i * 8);
        return;
    case 3: std::memcpy(ram + (p & DC_RAM_MASK), &v, size_t(size)); return;
    case 4:                                         // single writes gather until 32 bytes are there
    {
        std::memcpy(gather_ + (p & 31), &v, size_t(std::min<uint32_t>(uint32_t(size), 32 - (p & 31))));
        if ((p & 31) + uint32_t(size) >= 32) Area4(p & ~31u, gather_, 32);
        return;
    }
    case 7: OnChipWrite(p, v, size); return;
    }
    Unknown(p, true, v);
}

// A program can sweep through all addresses, so both tables have an end: what nothing answers is
// counted by address for the first DC_UNKNOWN_LIMIT addresses and together after that.
void DcMachine::Unknown(uint32_t a, bool write, uint32_t v)
{
    const auto known = unknown.find(a);
    if (known != unknown.end()) { known->second++; return; }
    if (unknown.size() >= DC_UNKNOWN_LIMIT) { unknown_more++; return; }
    unknown[a] = 1;
    if (!log) return;
    char text[80];
    if (write) std::snprintf(text, sizeof text, "nothing takes a write of %08X to %08X (pc %08X)", v, a, cpu.pc);
    else std::snprintf(text, sizeof text, "nothing answers a read of %08X (pc %08X)", a, cpu.pc);
    log(text);
}

// A register that only holds what was written. Reading one never makes an entry.
uint32_t DcMachine::Plain(uint32_t a) const
{
    const auto it = plain.find(a);
    return it == plain.end() ? 0 : it->second;
}

// ---- timers: worked out from the clock when somebody looks, not counted
static uint64_t Tick(uint16_t control)              // processor cycles per count: 4, 16, 64, 256, 1024 of its 50 MHz bus
{
    const int k = control & 7;
    return k < 5 ? 16ull << 2 * k : 0;
}
void DcMachine::TimerSync(int i)
{
    DcTimer& t = timer[i];
    const uint64_t tick = Tick(t.control);
    if (!(tstr >> i & 1) || !tick) { t.since = now(); return; }
    uint64_t passed = (now() - t.since) / tick;
    t.since += passed * tick;
    if (passed > t.count)                           // ran below zero: starts again from the reload value
    {
        passed -= uint64_t(t.count) + 1;
        t.control |= 0x100;
        Attend();
        t.count = t.reload - uint32_t(passed % (uint64_t(t.reload) + 1));
    }
    else
        t.count -= uint32_t(passed);
}
void DcMachine::TimerSchedule(int i)
{
    const DcTimer& t = timer[i];
    const uint64_t tick = Tick(t.control);
    // (only when an interrupt is wanted: otherwise nobody needs to be told)
    const bool wanted = (tstr >> i & 1) && tick && (t.control & 0x20);
    Schedule(DcEvent(DC_EV_TMU0 + i), wanted ? t.since + (uint64_t(t.count) + 1) * tick : DC_NEVER);
}

// ---- the watchdog: eight bits that count the processor's clock divided by 32, 64, ... 4096, so one round takes
// 41 us to 5.25 ms. At the end of a round comes an interrupt; or, as a real watchdog, the console starts again
void DcMachine::WatchdogSync()
{
    if (!(watch_control & 0x80)) { watch_since = now(); return; }
    const uint64_t tick = 32ull << (watch_control & 7), passed = (now() - watch_since) / tick, count = watch_count + passed;
    watch_since += passed * tick;
    watch_count = uint8_t(count);
    if (count < 256) return;
    if (!(watch_control & 0x40)) { watch_control |= 8; return Attend(); }
    watch_control = uint8_t((watch_control | 0x10) & ~0x80);
    if (log && !stopped) log("the program's watchdog ran out: a console starts again");
    Leave(DC_LEAVE_RESTART);
}
void DcMachine::WatchdogSchedule()
{
    Schedule(DC_EV_WATCHDOG, watch_control & 0x80 ? watch_since + (256ull - watch_count) * (32ull << (watch_control & 7)) : DC_NEVER);
}

// ---- the sound chip and its processor (dc_aica.h, dc_arm7.h)
// Both are brought up to now(): sample n is counted before the processor's first instruction at or after its cycle
// 64 * n, and the processor runs while its cycles are behind now(). How often this is called changes nothing of
// what happens when: only now() decides, so compiled and interpreted code see the same.
void DcMachine::SoundSync()
{
    if (sound_syncing_) return;                     // (a write of the sound processor's that raises an interrupt comes back here)
    sound_syncing_ = true;
    const uint64_t want = now() * DC_ARM_NUM / DC_ARM_DEN;
    for (;;)
    {
        const uint64_t sample_at = sound_samples * DC_ARM_PER_SAMPLE;
        if (arm_time >= sample_at)
        {
            DiscMusic();
            aica.Sample();
            sound_samples++;
            SoundLines();
            continue;
        }
        if (arm_time >= want) break;
        const uint64_t stop = std::min(want, sample_at);
        if (aica.held) arm_time = stop;
        else
            while (arm_time < stop) arm_time += arm.Step();
    }
    sound_syncing_ = false;
}

// When the chip must be looked at although nobody touches it: every sample while the main processor takes one of its
// interrupts (so that it comes in the sample it belongs to), every 32 while only the sound processor runs, else never.
void DcMachine::SoundSchedule()
{
    const uint64_t step = aica.Reg(0x28B4) & 0x7FF ? 1 : !aica.held ? 32 : 0;
    if (!step) return Schedule(DC_EV_SOUND, DC_NEVER);
    const uint64_t sample = sound_samples + step - 1;
    Schedule(DC_EV_SOUND, std::max(now() + 1, (sample * 2'000'000 + 440) / 441));
}

void DcMachine::SoundLines()
{
    arm.fiq = aica.fiq;
    const uint32_t bit = 1u << (DC_IRQ_AICA & 31);
    if (!aica.MainLine()) irq_state[1] &= ~bit;
    else if (!(irq_state[1] & bit)) Raise(DC_IRQ_AICA);
}

void DcMachine::SoundWrite(uint32_t offset, uint32_t v, int size, bool from_sound_cpu)
{
    aica.Write(offset, v, size, from_sound_cpu);
    if (aica.released) aica.released = false, arm.Reset();     // let go: it starts again from address 0
    SoundLines();
    SoundSchedule();        // also for the sound processor's own writes: one of 28B4 changes how often the chip is looked at
}

uint32_t DcMachine::ArmRead(void* m, uint32_t a, int size)
{
    DcMachine& d = *static_cast<DcMachine*>(m);
    if ((a & 0xFFFF8000u) == 0x00800000) return d.aica.Read(a & 0x7FFF, size);
    d.arm.strays++;
    return 0;               // our choice (MAME's map answers all ones); KallistiOS's idle loop runs through here either way
}
void DcMachine::ArmWrite(void* m, uint32_t a, uint32_t v, int size)
{
    DcMachine& d = *static_cast<DcMachine*>(m);
    if ((a & 0xFFFF8000u) == 0x00800000) return d.SoundWrite(a & 0x7FFF, v, size, true);
    d.arm.strays++;
}

// ---- the processor's own registers (addresses with the top three bits off)
uint32_t DcMachine::OnChipRead(uint32_t a, int)
{
    if (a >= 0x1FD80008 && a < 0x1FD8002C)
    {
        const uint32_t i = (a - 0x1FD80008) / 12;
        TimerSync(int(i));
        const DcTimer& t = timer[i];
        switch ((a - 0x1FD80008) % 12) { case 0: return t.reload; case 4: return t.count; default: return t.control; }
    }
    if (a >= 0x1FA00000 && a < 0x1FA00040)
    {
        const DcDmaChannel& d = dma[a >> 4 & 3];
        switch (a & 12) { case 0: return d.source; case 4: return d.target; case 8: return d.count; default: return d.control; }
    }
    switch (a)
    {
    case 0x1F000010: return mmucr;
    case 0x1F00001C: return ccr;
    case 0x1F000020: return tra;
    case 0x1F000024: return expevt;
    case 0x1F000028: return intevt;
    case 0x1F000038: return qacr[0];
    case 0x1F00003C: return qacr[1];
    case 0x1F800030: return Plain(a) & ~0x300u;   // port A: bits 8 and 9 say which cable: 0 = VGA
    case 0x1FA00040: return dmaor;
    case 0x1FC00008: WatchdogSync(); return watch_count;
    case 0x1FC0000C: WatchdogSync(); return watch_control;
    case 0x1FD00000: return icr;
    case 0x1FD00004: case 0x1FD00008: case 0x1FD0000C: return ipr[(a - 0x1FD00004) / 4];
    case 0x1FD80004: return tstr;
    case 0x1FE80008: return scif_control;
    case 0x1FE80010: return 0x60;                   // serial port: everything sent, room for more
    case 0x1FE8001C: return 0;
    }
    return Plain(a);
}

void DcMachine::OnChipWrite(uint32_t a, uint32_t v, int size)
{
    if (a >= 0x1FD80008 && a < 0x1FD8002C)
    {
        const int i = int(a - 0x1FD80008) / 12;
        TimerSync(i);
        DcTimer& t = timer[i];
        switch ((a - 0x1FD80008) % 12)
        {
        case 0: t.reload = v; break;
        case 4: t.count = v; break;
        default: t.control = uint16_t((v & 0xFF) | (t.control & v & 0x100)); break;     // the underflow flag can only be cleared
        }
        Attend();
        return TimerSchedule(i);
    }
    if (a >= 0x1FA00000 && a < 0x1FA00040)
    {
        const int i = int(a >> 4 & 3);
        DcDmaChannel& d = dma[i];
        switch (a & 12)
        {
        case 0: d.source = v; break;
        case 4: d.target = v; break;
        case 8: d.count = v & 0xFFFFFF; break;
        default:
            d.control = (v & ~2u) | (d.control & v & 2);            // "done" can only be cleared
            if (!(v & 1)) dma_end[i] = DC_NEVER;    // switched off before its end: no end is told
            break;
        }
        return DmaTry(i);
    }
    switch (a)
    {
    case 0x1F000010: mmucr = v; if ((v & 1) && log) log("the program turned address translation on: not done yet"); return;
    case 0x1F00001C: ccr = v & ~0x808u; if (v & 0x800) code_check_++; return;     // ("empty the caches" reads as 0)
    case 0x1F000020: tra = v; return;
    case 0x1F000024: expevt = v; return;
    case 0x1F000028: intevt = v; return;
    case 0x1F000038: qacr[0] = v; return;
    case 0x1F00003C: qacr[1] = v; return;
    case 0x1FA00040: dmaor = v; for (int i = 0; i < 4; i++) DmaTry(i); return;
    case 0x1FC00008: case 0x1FC0000C:               // only 16 bits at a time and with a word of its own in the upper half
        if (size != 2 || (v >> 8 & 0xFF) != (a & 4 ? 0xA5u : 0x5Au)) return;
        WatchdogSync();
        if (a & 4) watch_control = uint8_t((v & 0xE7) | (watch_control & v & 0x18));     // the two "round is over" flags can only be cleared
        else watch_count = uint8_t(v);
        watch_since = now();
        Attend();
        return WatchdogSchedule();
    case 0x1FD00000: icr = uint16_t(v); return;
    case 0x1FD00004: case 0x1FD00008: case 0x1FD0000C: ipr[(a - 0x1FD00004) / 4] = uint16_t(v); Attend(); return;
    case 0x1FD80004:
        for (int i = 0; i < 3; i++) TimerSync(i);
        tstr = uint8_t(v & 7);
        for (int i = 0; i < 3; i++) timer[i].since = now(), TimerSchedule(i);
        return;
    case 0x1FE80008: scif_control = uint16_t(v); Attend(); return;
    case 0x1FE8000C: if (serial) serial(uint8_t(v)); return;
    }
    // (the processor has far fewer registers than addresses here; the sound chip's 16384 words always fit)
    if (plain.size() < DC_PLAIN_LIMIT || plain.count(a)) plain[a] = v;
    else Unknown(a, true, v);
}

// A transfer the program starts by itself (channel 2 belongs to the graphics chip: Channel2). The
// bytes move at once; "done" is told when the console would have finished.
// The target may be these very registers. So nothing starts while bytes move: a channel can't start
// itself again, and another channel it asks for starts when this transfer's time is over (Happen).
// (Its end is told even if the program switches the whole unit off meanwhile: the bytes have moved.)
void DcMachine::DmaTry(int i)
{
    if (dma_moving_) return;
    DcDmaChannel& d = dma[i];
    if (dma_end[i] != DC_NEVER || !(dmaor & 1) || (d.control & 3) != 1 || (d.control >> 8 & 15) != 4) return;     // on, not done, "start by itself"
    static const uint32_t sizes[8] = {8, 1, 2, 4, 32, 4, 4, 4};
    const uint32_t size = sizes[d.control >> 4 & 7];
    const uint64_t units = d.count ? d.count : 0x1000000;
    auto step = [&](uint32_t mode) { return mode == 1 ? size : mode == 2 ? 0u - size : 0u; };
    const uint32_t s = step(d.control >> 12 & 3), t = step(d.control >> 14 & 3), part = std::min(size, 4u);
    dma_moving_ = true;
    for (uint64_t k = 0; k < units; k++, d.source += s, d.target += t)
        for (uint32_t o = 0; o < size; o += part) DcWrite(&cpu, d.target + o, DcRead(&cpu, d.source + o, int(part)), int(part));
    dma_moving_ = false;
    dma_end[i] = now() + units * 8;
    Schedule(DC_EV_DMAC, *std::min_element(std::begin(dma_end), std::end(dma_end)));
}

// ---- the disc and our own system calls
// Rough: the arm needs 20 to 200 ms depending on how far it goes, then about 1.8 MB a second arrive.
// A program may ask for any number. What lies outside the disc never gets to the reader or to the music: a read fails, after the
// time it takes the arm to get to the disc's end.
uint32_t DcMachine::DiscEnd() const
{
    uint64_t end = 0;
    if (disc)
        for (const DcTrack& t : disc->tracks) end = std::max(end, uint64_t(t.start) + t.sectors);
    return uint32_t(std::min<uint64_t>(end, 0xFFFFFFFF));
}
uint32_t DcMachine::DiscTime(uint32_t sector, uint32_t count) const
{
    const uint32_t end = DiscEnd();
    sector = std::min(sector, end), count = std::min(count, end - sector);
    const uint64_t far = sector > disc_head ? sector - disc_head : disc_head - sector;
    const uint64_t seek = far ? DC_CLOCK / 50 + far * (DC_CLOCK * 9 / 50) / 549150 : 0;
    return uint32_t(std::min<uint64_t>(seek + uint64_t(count) * (DC_CLOCK / 880), 0xFFFFFFFF));
}

int DcMachine::DiscSound(uint32_t* sector) const
{
    const DcDiscSound& s = disc_sound;
    if (s.state == DC_SOUND_NONE) return DC_SOUND_NONE;
    const uint64_t passed = s.passed + (s.state == DC_SOUND_PLAYING ? now() - s.since : 0), at = passed / (DC_CLOCK / 75), length = s.end - s.first;
    const bool over = s.repeats >= 0 && at >= length * (uint64_t(s.repeats) + 1);
    if (sector) *sector = over ? s.end : s.first + uint32_t(at % length);
    return over ? int(DC_SOUND_ENDED) : s.state;
}

// Sample n is due at n / 44,100 s of the console's clock, whenever it is made: whoever changes disc_sound calls SoundSync() first, so
// that what was due before still comes from the old state. A sector that can't be read, or that is data, is silence.
void DcMachine::DiscMusic()
{
    aica.disc_music[0] = aica.disc_music[1] = 0;
    const DcDiscSound& s = disc_sound;
    const uint64_t due_at = sound_samples * 2'000'000 / 441;        // (DC_CLOCK / 44,100)
    if (s.state != DC_SOUND_PLAYING || !disc || due_at < s.since) return;
    const uint64_t n = (s.passed + due_at - s.since) * 441 / 2'000'000, at = n / 588, length = s.end - s.first;
    if (s.repeats >= 0 && at >= length * (uint64_t(s.repeats) + 1)) return;
    const uint32_t sector = s.first + uint32_t(at % length);
    if (sector != music_sector_)
    {
        music_sector_ = sector;
        const auto music = [&](const DcTrack& t) { return t.audio && sector >= t.start && sector - t.start < t.sectors; };
        if (std::none_of(disc->tracks.begin(), disc->tracks.end(), music) || !disc->ReadWhole(sector, 1, music_.data())) std::fill(music_.begin(), music_.end(), uint8_t(0));
    }
    for (int side = 0; side < 2; side++)
    {
        const uint8_t* b = &music_[size_t(n % 588) * 4 + size_t(side) * 2];
        aica.disc_music[side] = int16_t(b[0] | b[1] << 8);
    }
}

// Our words: behind each call of dc_bios.h, for "the program has ended" and "a function is done", and
// handlers for a program that crashes before it has set up its own
void DcMachine::PrepareBios()
{
    auto put = [&](uint32_t at) { const uint16_t word = HOST_CALL; std::memcpy(Ptr(at, 2), &word, 2); };
    for (uint32_t i = 0; i < DC_OWN_COUNT; i++) put(DC_OWN_CALLS + i * 32);
    for (const uint32_t offset : {0x100u, 0x400u, 0x600u}) put(DC_OWN_VECTORS + offset);
    // How a console's start leaves the transfer unit: switched on, channel 2 (the graphics chip's) first and ready. Programs count
    // on it and don't switch it on themselves: KallistiOS, kernel/arch/dreamcast/hardware/dmac.c, dma_init. The "done" bit is
    // our conclusion: the same file waits for a channel that is on and not done, so a console can't leave it like that.
    dmaor = 0x8201;
    dma[2].control = 0x1203;
    code_check_++;
}

void DcMachine::OwnCall(uint32_t pc)
{
    if (pc >= DC_OWN_VECTORS)
    {
        char text[80];
        const bool interrupt = pc - DC_OWN_VECTORS >= 0x600;
        std::snprintf(text, sizeof text, "%s %03X at %08X and no handler: the program has stopped", interrupt ? "interrupt" : "exception", interrupt ? intevt : expevt, cpu.spc);
        if (log) log(text);
        return Leave(DC_LEAVE_CRASHED);
    }
    const uint32_t call = (pc - DC_OWN_CALLS) / 32;
    if (call == DC_OWN_END) return Leave(DC_LEAVE_ENDED);
    if (call == DC_OWN_BACK)
    {
        if (interrupted_.empty()) return Leave(DC_LEAVE_CRASHED);
        // A program can switch between threads meanwhile: the one that comes back is known by its stack
        size_t i = interrupted_.size() - 1;
        for (size_t k = interrupted_.size(); k-- > 0;)
            if (interrupted_[k].r[15] == cpu.r[15]) { i = k; break; }
        ShCpu before = interrupted_[i];
        interrupted_.erase(interrupted_.begin() + ptrdiff_t(i));
        before.cycles = cpu.cycles, before.user = cpu.user;
        cpu = before;
        sh4_host_fpu_set(cpu.fpscr);
        return NextFunction();
    }
    DcBiosRegs regs;
    sh4_host_fpu_keep(&cpu);
    std::memcpy(regs.r, cpu.r, sizeof regs.r);
    regs.pc = regs.pr = cpu.pr;
    regs.sr = sh_get_sr(&cpu), regs.vbr = cpu.vbr, regs.fpscr = cpu.fpscr;
    if (bios_call) { HostCode ours; bios_call(int(call), regs); }
    else regs.r[0] = ~0u;                           // nobody there: "not available"
    std::memcpy(cpu.r, regs.r, sizeof regs.r);
    cpu.pr = regs.pr, cpu.pc = regs.pc;
    if (!stopped) NextFunction();
}

void DcMachine::CallProgram(uint32_t address, uint32_t r4)
{
    if (waiting_.size() + interrupted_.size() < 64) waiting_.push_back({address, r4});
    else if (log) log("too many functions of the program wait for their turn: one is left out");
}
// The next function that waits runs as if it had been called right here
void DcMachine::NextFunction()
{
    if (waiting_.empty()) return;
    const Waiting f = waiting_.front();
    waiting_.erase(waiting_.begin());
    interrupted_.push_back(cpu);
    cpu.r[4] = f.r4;
    cpu.pr = DC_OWN_CALLS + DC_OWN_BACK * 32;
    cpu.pc = f.address;
}

void DcMachine::Leave(int reason)
{
    if (stopped) return;                            // it has left already: its watchdog, say, may still run out
    stopped = true;
    Attend();
    if (leave_game) leave_game(reason);
}

DcBiosHost DcMachine::BiosHost()
{
    using M = DcMachine;
    DcBiosHost h{};
    h.m = this;
    h.ram = [](void* m, uint32_t addr, uint32_t size) { return static_cast<M*>(m)->Ptr(addr, size); };
    h.now = [](void* m) { return static_cast<M*>(m)->now(); };
    h.log = [](void* m, const char* line) { if (static_cast<M*>(m)->log) static_cast<M*>(m)->log(line); };
    for (uint32_t i = 0; i < DC_CALL_COUNT; i++) h.call_address[i] = DC_OWN_CALLS + i * 32;
    h.end_address = DC_OWN_CALLS + DC_OWN_END * 32;
    h.vector_base = DC_OWN_VECTORS;
    h.restore_entries = [](void* m) { if (static_cast<M*>(m)->restore_entries) static_cast<M*>(m)->restore_entries(); };
    h.disc_kind = [](void* m) { const DcDisc* d = static_cast<M*>(m)->disc; return d ? d->kind : int(DC_DISC_NONE); };
    h.disc_tracks = [](void* m, DcTrack* out, int max) {
        const DcDisc* d = static_cast<M*>(m)->disc;
        if (!d) return 0;
        for (int i = 0; i < max && i < int(d->tracks.size()); i++) out[i] = d->tracks[size_t(i)];
        return int(d->tracks.size());
    };
    h.disc_read = [](void* m, uint32_t sector, uint32_t count, uint8_t* out) {
        M& x = *static_cast<M*>(m);
        if (!x.OnDisc(sector, count) || !x.disc || !x.disc->Read(sector, count, out)) return 0;
        x.disc_head = sector + count;
        return 1;
    };
    h.disc_has_whole = [](void* m) { const DcDisc* d = static_cast<M*>(m)->disc; return int(d && d->HasWhole()); };
    h.disc_read_whole = [](void* m, uint32_t sector, uint32_t count, uint8_t* out) {
        M& x = *static_cast<M*>(m);
        if (!x.OnDisc(sector, count) || !x.disc || !x.disc->ReadWhole(sector, count, out)) return 0;
        x.disc_head = sector + count;
        return 1;
    };
    h.disc_ready_at = [](void* m, uint32_t sector, uint32_t count) { return static_cast<M*>(m)->DiscTime(sector, count); };
    h.disc_dma_done = [](void* m) { static_cast<M*>(m)->Raise(DC_IRQ_DISC_DMA); };
    // the unit saw the end reported: clear that one bit, as a program's write of a 1 to it does; nothing else
    h.disc_dma_seen = [](void* m) { static_cast<M*>(m)->irq_state[DC_IRQ_DISC_DMA >> 5] &= ~(1u << (DC_IRQ_DISC_DMA & 31)); };
    h.sound_play = [](void* m, uint32_t first, uint32_t end, int repeats) {
        M& x = *static_cast<M*>(m);
        x.SoundSync();
        x.disc_sound = DcDiscSound();
        x.music_sector_ = ~0u;
        if (first < end && x.OnDisc(first, end - first)) x.disc_sound = {DC_SOUND_PLAYING, repeats, first, end, x.now(), 0};
    };
    h.sound_pause = [](void* m) {
        M& x = *static_cast<M*>(m);
        x.SoundSync();
        DcDiscSound& s = x.disc_sound;
        if (x.DiscSound(nullptr) == DC_SOUND_PLAYING) s.passed += x.now() - s.since, s.state = DC_SOUND_PAUSED;
    };
    h.sound_resume = [](void* m) {
        M& x = *static_cast<M*>(m);
        x.SoundSync();
        if (x.disc_sound.state == DC_SOUND_PAUSED) x.disc_sound.since = x.now(), x.disc_sound.state = DC_SOUND_PLAYING;
    };
    h.sound_stop = [](void* m) { static_cast<M*>(m)->SoundSync(), static_cast<M*>(m)->disc_sound = DcDiscSound(); };
    h.sound_state = [](void* m, uint32_t* sector) { return static_cast<M*>(m)->DiscSound(sector); };
    h.call_program = [](void* m, uint32_t address, uint32_t r4) { static_cast<M*>(m)->CallProgram(address, r4); };
    h.flash = flash.data();
    // Where the five parts lie: for now simply one after the other. No source we may use says how a console has
    // them; a program that asks for them works with any order. If a source turns up, change it here.
    static const DcSettingsPart parts[5] = {{0, 0x2000}, {0x2000, 0x2000}, {0x4000, 0x4000}, {0x8000, 0x8000}, {0x10000, 0x10000}};
    std::copy(parts, parts + 5, h.settings_part);
    h.settings_changed = [](void* m) { if (static_cast<M*>(m)->settings_changed) static_cast<M*>(m)->settings_changed(); };
    std::memcpy(h.system_info, "RECOMPAR", 8);      // the console's number: ours, always the same; the other 16 bytes are 0
    h.system_number_at = 0;
    h.font_address = DC_FONT_AT;
    h.leave_game = [](void* m, int reason) { static_cast<M*>(m)->Leave(reason); };
    return h;
}
