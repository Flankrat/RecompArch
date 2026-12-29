// SPDX-License-Identifier: GPL-3.0-or-later
// recomparch_snes_machine_test: a whole SNES (runtime/retro_mesen) with two programs of our own, one for each
// processor (tools/snes_test/make_machine.py): picture, memory transfer, interrupt, pad, save, time and sound. No game file, no
// file from a console. Sound programs arrive as games send them; "talk" gets its own directly (snes_machine_load_sound).
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <initializer_list>
#include <string>
#include <vector>
#include "snes_code.h"
#include "snes_machine.h"

// The Super FX's recompiled code (stage B) traces itself here after each instruction: the test compares that with MesenCE.
static std::vector<SnesGsuSeen>* g_gsu_trace;
static const uint8_t* g_gsu_rom; // the cartridge: the chip's program lies LoROM-wise from 8000
struct GsuRegs;
static void GsuRecord(const GsuRegs* g, uint16_t r15, uint8_t buf);
#define GSU_AFTER(g, r15, buf) GsuRecord(g, (uint16_t)(r15), (uint8_t)(buf))
#include "gsu/gsu_blocks.h"
#include "machine_programs.inc" // made by tools/snes_test/make_machine.py: our own programs, and their recompiled code

static int g_bad, g_done;
#define CHECK(x, ...) (g_done++, (x) ? 0 : (g_bad++, printf("FAILED line %d: %s: ", __LINE__, #x), printf(__VA_ARGS__), puts("")))

// Everything a run leaves behind, and what it was like after each picture.
struct Seen
{
    std::vector<uint64_t> pictures; // one number for each: time, picture, sound, memory
    std::vector<uint32_t> missed;
    std::vector<uint8_t> sound_program; // as tools/snes/recompile.py reads it
    SnesCounts counts;
};
template <uint32_t N, uint32_t M> static uint32_t Use(SnesMachine* m, const W65816Block (&code)[N], const Spc700Block (&sound)[M])
{
    return snes_machine_use_code(m, code, N, sound, M);
}
static Seen Watch(SnesMachine* m, int pictures)
{
    Seen seen = {};
    for (int k = 0; k < pictures; k++)
    {
        const uint16_t pads[2] = {(uint16_t)(k * 2654435761u >> 20 & 0xFFF0), 0};
        snes_machine_frame(m, pads);
        uint64_t sum = 0xCBF29CE484222325ull;
        auto add = [&sum](const void* what, size_t size) {
            for (size_t i = 0; i < size; i++)
                sum = (sum ^ ((const uint8_t*)what)[i]) * 0x100000001B3ull;
        };
        uint32_t w, h, n;
        const uint64_t clock = snes_machine_clock(m);
        const uint16_t* p = snes_machine_picture(m, &w, &h);
        add(&clock, sizeof clock), add(p, w * h * 2);
        const int16_t* s = snes_machine_sound(m, &n);
        add(s, n * 4);
        const uint8_t* memory;
        uint16_t places[64];
        for (uint32_t a = 0; a < (k % 16 ? 0x100u : 0x20000u); a++)
        {
            const uint8_t v = snes_machine_peek(m, a);
            add(&v, 1);
        }
        const uint32_t found = snes_machine_sound_missed(m, &memory, places, 64);
        if (k % 16 == 0)
            add(memory, 0x10000);
        if (found && seen.sound_program.empty())
            seen.sound_program.assign(memory, memory + 0x10000);
        for (uint32_t i = 0; i < found; i++)
            seen.sound_program.push_back((uint8_t)places[i]), seen.sound_program.push_back((uint8_t)(places[i] >> 8));
        seen.pictures.push_back(sum);
    }
    seen.missed.resize(1000);
    seen.missed.resize(snes_machine_missed(m, seen.missed.data(), 1000));
    seen.counts = snes_machine_counts(m);
    return seen;
}

// The same program interpreted and compiled: the same time, picture, sound and memory after every picture.
template <uint32_t N, uint32_t M> static void Compare(const char* name, const uint8_t* rom, const uint8_t* sound, uint32_t sound_size,
                                                      const W65816Block (&code)[N], const Spc700Block (&sound_code)[M], int pictures)
{
    Seen seen[2];
    for (int compiled = 0; compiled < 2; compiled++)
    {
        const char* why;
        SnesMachine* m = snes_machine_new(rom, 0x8000, &why);
        if (compiled)
            CHECK(Use(m, code, sound_code) == N, "%s: its own code was refused", name);
        if (sound)
            snes_machine_load_sound(m, 0x200, sound, sound_size, 0x200);
        seen[compiled] = Watch(m, pictures);
        snes_machine_free(m);
    }
    int k = 0;
    while (k < pictures && seen[0].pictures[k] == seen[1].pictures[k])
        k++;
    CHECK(k == pictures, "%s: compiled and interpreted differ in picture %d", name, k);
    const SnesCounts a = seen[0].counts, b = seen[1].counts;
    CHECK(!a.cpu_functions && !a.sound_functions, "%s: compiled code nobody gave", name);
    CHECK(seen[0].missed.size() > 1 && seen[0].sound_program.size() >= 0x10002u, "%s: places missed", name);
    CHECK(seen[1].missed.empty(), "%s: %zu places missed with compiled code, one is %07X", name, seen[1].missed.size(), seen[1].missed.empty() ? 0 : seen[1].missed[0]);
    for (size_t i = 0x10000; i < seen[1].sound_program.size(); i += 2) // only the part that writes over itself, at most 8 forms
        CHECK(seen[1].sound_program[i] >= 0x91 && seen[1].sound_program[i + 1] == 2 && i < 0x10000 + 2 * 2 * 8, "%s: sound program, %02X%02X missed", name,
              seen[1].sound_program[i + 1], seen[1].sound_program[i]);
    CHECK(b.cpu_functions && b.cpu_interpreted * 4 < a.cpu_interpreted && b.sound_interpreted * 2 <= a.sound_interpreted, "%s: too much was interpreted", name);
    printf("%s: %d pictures the same; of %llu and %llu instructions %llu and %llu were left to the interpreter\n", name, k, (unsigned long long)a.cpu_interpreted,
           (unsigned long long)a.sound_interpreted, (unsigned long long)b.cpu_interpreted, (unsigned long long)b.sound_interpreted);
}

// make_machine.py's edge(): 64 pictures, the interrupt one dot later in each (from dot `base`). Each step left the dot the
// interrupt was seen at and where the processor was (dma: the return address; hdma, start: the line). Written as
// "dots after the interrupt's own dot / where" with "xN" for N steps alike, so a change shows where the edge moved.
// The expected strings are this commit's results; its rule is MesenCE's (SnesCpu::Sync) and its accesses matched
// undisbeliever's inidisp_forgot_to_force_blank with MesenCE's processor. Each of these turns them: the lines hidden also in
// the cycle that waits for the transfer (the rule before), never hidden, or hidden for the picture start's empty request.
// dma's three "/80F8" steps: the IRQ comes between LDA #1 and STA 420B. Its handler keeps A since this change; before, it
// left C2 in A, the STA started transfers 1, 6 and 7 with 64 KB each and the processor stood still for frames.
static void Edge(const char* name, const uint8_t* rom, int base, const char* expected)
{
    const char* why;
    SnesMachine* m = snes_machine_new(rom, 0x8000, &why);
    const uint16_t none[2] = {0, 0};
    for (int k = 0; k < 66; k++)
        snes_machine_frame(m, none);
    std::string seen;
    char one[32], last[32] = "";
    int count = 0;
    for (int k = 0; k <= 64; k++)
    {
        one[0] = 0;
        if (k < 64)
        {
            const uint32_t a = 0x7E1000 + 4 * k, dot = snes_machine_peek(m, a) | (snes_machine_peek(m, a + 1) & 1) << 8;
            const uint32_t where = snes_machine_peek(m, a + 2) | snes_machine_peek(m, a + 3) << 8;
            snprintf(one, sizeof one, "%d/%X", (int)dot - base - k, where);
        }
        if (count && strcmp(one, last))
        {
            seen += seen.empty() ? "" : " ";
            seen += last;
            if (count > 1)
                seen += "x" + std::to_string(count);
            count = 0;
        }
        strcpy(last, one), count++;
    }
    snes_machine_free(m);
    CHECK(seen == expected, "%s: seen \"%s\"", name, seen.c_str());
    printf("edge %s: %s\n", name, seen.c_str());
}

// make_machine.py's superfx(): MesenCE's Super FX (GSU) on the cartridge, run by the memory manager's clock. The chip adds 1
// to 100 and stores 5050 in its RAM; the 65816 waits for it in the console's RAM and keeps what it read. Interpreted, then
// with the 65816's compiled code: the same results and the same time.
#define SUPERFX_TURNS 30u // this commit's count, interpreted and compiled alike (MesenCE's clock: the chip every 2 ticks)
static void SuperFx()
{
    uint64_t clock[2] = {};
    for (int compiled = 0; compiled < 2; compiled++)
    {
        const char* why = nullptr;
        SnesMachine* m = snes_machine_new(superfx_rom, sizeof superfx_rom, &why);
        CHECK(m && !why, "superfx: %s", why ? why : "");
        if (!m)
            return;
        if (compiled)
            CHECK(Use(m, superfx_blocks, superfx_sound_blocks), "superfx: its own code was refused");
        const uint16_t none[2] = {0, 0};
        for (int k = 0; k < 10; k++)
            snes_machine_frame(m, none);
        const uint32_t sum = snes_machine_peek(m, 0x7E0040) | snes_machine_peek(m, 0x7E0041) << 8;
        CHECK(sum == 5050, "superfx: the chip's sum read at 70:0100 is %u (%s)", sum, compiled ? "compiled" : "interpreted");
        CHECK(snes_machine_peek(m, 0x7E0042) & 0x80, "superfx: no interrupt flag after STOP (3031 = %02X)", snes_machine_peek(m, 0x7E0042));
        CHECK(snes_machine_peek(m, 0x7E0043) == 0xA0, "superfx: 40:A000 is %02X, not the program's A0", snes_machine_peek(m, 0x7E0043));
        // How long the 65816 waited, in turns of its loop: the chip's speed against its own. A chip that runs at another
        // rate (or is run too seldom: Gsu::Run catches up, so the sum still comes) changes it.
        const uint32_t turns = snes_machine_peek(m, 0x7E0046) | snes_machine_peek(m, 0x7E0047) << 8;
        CHECK(turns == SUPERFX_TURNS, "superfx: the 65816 waited %u turns for the chip, not %u (%s)", turns, SUPERFX_TURNS,
              compiled ? "compiled" : "interpreted");
        CHECK(snes_machine_peek(m, 0x7E0016) > 5, "superfx: the pictures after it didn't come (%u)", snes_machine_peek(m, 0x7E0016));
        uint32_t size;
        const uint8_t* save = snes_machine_save(m, &size); // the chip's own RAM is the save
        CHECK(size == 0x8000 && save[0x100] == 0xBA && save[0x101] == 0x13 && save[0x1234] == 0x5A, "superfx: save %u", size);
        if (compiled)
            CHECK(snes_machine_counts(m).cpu_functions > 0, "superfx: no compiled code ran");
        clock[compiled] = snes_machine_clock(m);
        snes_machine_free(m);
    }
    CHECK(clock[0] == clock[1], "superfx: compiled and interpreted took different time");
    printf("superfx: the chip's sum 5050 seen, interpreted and compiled alike\n");
}

// make_machine.py's sa1(): MesenCE's SA-1 with RecompArch's 65816 as its processor, run by the memory manager's clock. The
// SA-1 adds 1 to 100 into its I-RAM, multiplies with its arithmetic unit, writes BW-RAM and asks the 65816 for an interrupt
// with a message; the 65816 waits for that in the cartridge and keeps what it read. Interpreted, then with the 65816's
// compiled code: the same results and the same time. At its end the 65816 switches a program part (2220): from then on no
// compiled code of it may run (BaseCartridge::Banked), so the compiled count stops growing.
#define SA1_TURNS 55u // this commit's count, interpreted and compiled alike (the SA-1's waits for the 65816 on the cartridge included)
static void Sa1Test()
{
    uint64_t clock[2] = {};
    for (int compiled = 0; compiled < 2; compiled++)
    {
        const char* how = compiled ? "compiled" : "interpreted";
        const char* why = nullptr;
        SnesMachine* m = snes_machine_new(sa1_rom, sizeof sa1_rom, &why);
        CHECK(m && !why, "sa1: %s", why ? why : "");
        if (!m)
            return;
        if (compiled)
            CHECK(Use(m, sa1_blocks, sa1_sound_blocks), "sa1: its own code was refused");
        const uint16_t none[2] = {0, 0};
        for (int k = 0; k < 10; k++)
            snes_machine_frame(m, none);
        const uint64_t compiled_at_10 = snes_machine_counts(m).cpu_functions;
        for (int k = 0; k < 10; k++)
            snes_machine_frame(m, none);
        auto peek = [m](uint32_t a) { return (uint32_t)snes_machine_peek(m, 0x7E0000 | a); };
        const uint32_t sum = peek(0x40) | peek(0x41) << 8, product = peek(0x4A) | peek(0x4B) << 8 | peek(0x4C) << 16 | peek(0x4D) << 24;
        CHECK(sum == 5050, "sa1: the SA-1's sum read at 3000 is %u (%s)", sum, how);
        CHECK(product == 0xFFFFC964u, "sa1: 1234 x -3 from the SA-1's arithmetic unit is %08X (%s)", product, how);
        CHECK(peek(0x42) == 0x85 && peek(0x48) == 0x05, "sa1: status 2300 %02X, after SIC %02X", peek(0x42), peek(0x48));
        CHECK(peek(0x43) == 0xA5 && peek(0x44) == 0xA5, "sa1: BW-RAM read %02X at 40:0010, %02X at 6010", peek(0x43), peek(0x44));
        const uint32_t turns = peek(0x46) | peek(0x47) << 8;
        printf("sa1: the 65816 waited %u turns for the SA-1 (%s)\n", turns, how);
        CHECK(turns == SA1_TURNS, "sa1: the 65816 waited %u turns for the SA-1, not %u (%s)", turns, SA1_TURNS, how);
        CHECK(peek(0x16) > 5, "sa1: the pictures after it didn't come (%u)", peek(0x16));
        uint32_t size;
        const uint8_t* save = snes_machine_save(m, &size); // BW-RAM is the save
        CHECK(size == 0x2000 && save[0x10] == 0xA5, "sa1: save %u", size);
        if (compiled)
        {
            CHECK(compiled_at_10 > 0, "sa1: no compiled code ran");
            CHECK(snes_machine_counts(m).cpu_functions == compiled_at_10, "sa1: compiled code ran after the program part was switched (%llu, then %llu)",
                  (unsigned long long)compiled_at_10, (unsigned long long)snes_machine_counts(m).cpu_functions);
        }
        clock[compiled] = snes_machine_clock(m);
        snes_machine_free(m);
    }
    CHECK(clock[0] == clock[1], "sa1: compiled and interpreted took different time");
    printf("sa1: sum 5050, product FFFFC964, BW-RAM and the interrupt seen, interpreted and compiled alike\n");
}

// make_machine.py's fxrom(): the 65816 starts the chip from the cartridge's program and runs on in it. While the chip holds
// the program the 65816 fetches 0s and 1s there (MesenCE's GsuRomHandler), so compiled code made from the real bytes must
// give way to the interpreter until the chip lets go: 7E:0044 = B3 (A2 if the real bytes ran), the same time both ways.
static void FxRom()
{
    uint64_t clock[2] = {};
    uint8_t seen[2] = {};
    for (int compiled = 0; compiled < 2; compiled++)
    {
        const char* why = nullptr;
        SnesMachine* m = snes_machine_new(fxrom_rom, sizeof fxrom_rom, &why);
        CHECK(m && !why, "fxrom: %s", why ? why : "");
        if (!m)
            return;
        if (compiled)
            CHECK(Use(m, fxrom_blocks, fxrom_sound_blocks), "fxrom: its own code was refused");
        const uint16_t none[2] = {0, 0};
        for (int k = 0; k < 10; k++)
            snes_machine_frame(m, none);
        const uint32_t sum = snes_machine_peek(m, 0x7E0040) | snes_machine_peek(m, 0x7E0041) << 8;
        seen[compiled] = snes_machine_peek(m, 0x7E0044);
        CHECK(sum == 5050, "fxrom: the chip's sum is %u (%s)", sum, compiled ? "compiled" : "interpreted");
        CHECK(seen[compiled] == 0xB3, "fxrom: 7E:0044 is %02X, not B3 (%s): the held program wasn't fetched as the chip shows it", seen[compiled],
              compiled ? "compiled" : "interpreted");
        CHECK(snes_machine_peek(m, 0x7E0016) > 5, "fxrom: the pictures after it didn't come (%u)", snes_machine_peek(m, 0x7E0016));
        if (compiled)
            CHECK(snes_machine_counts(m).cpu_functions > 0, "fxrom: no compiled code ran");
        clock[compiled] = snes_machine_clock(m);
        snes_machine_free(m);
    }
    CHECK(clock[0] == clock[1], "fxrom: compiled and interpreted took different time");
    printf("fxrom: the 65816 ran on in the chip's program as the chip shows it (%02X %02X), interpreted and compiled alike\n", seen[0], seen[1]);
}

// ---- the Super FX's own program recompiled (stage B, first slice), instruction by instruction against MesenCE's Gsu ----
// What compiled code costs: the chip reads its program from the cartridge (standard clock, outside the cache): 6 ticks a
// byte, as MesenCE's Gsu::ReadProgramByte. (The test programs lie at A000 and nothing caches them.)
extern "C" uint8_t gsu_peek(GsuRegs* g, uint16_t at)
{
    (void)g;
    return at >= 0x8000 ? g_gsu_rom[at - 0x8000] : 0;
}
// Where compiled code reads its program matters too (the real fetch fills the cache and waits for the ROM there), so the
// test notes the last address read and checks it at each state (GsuRecord).
static int32_t g_gsu_last = -1; // address of the last fetch (-1: none yet in this run)
static uint8_t g_gsu_last_byte; // what it found
static size_t g_gsu_misread;    // states whose byte read ahead came from the wrong place
static std::string g_gsu_misread_text;
extern "C" uint8_t gsu_fetch(GsuRegs* g, uint16_t at)
{
    g->cycles += 6;
    g_gsu_last = at, g_gsu_last_byte = gsu_peek(g, at);
    return g_gsu_last_byte;
}
static SnesGsuSeen Look(const GsuRegs* g, uint16_t r15, uint8_t buf)
{
    SnesGsuSeen v = {g->cycles, {}, g->z, g->c, g->s, g->ov, g->alt1, g->alt2, g->with, g->src, g->dst, buf, g->running};
    memcpy(v.r, g->r, sizeof v.r);
    v.r[15] = r15;
    return v;
}
// MesenCE's chip reads ahead at R15 and then moves R15 on, so after an instruction the byte it holds was read at R15 - 1.
// The one other state: right after a branch (2 bytes, opcode 05-0F) or LOOP (3C) whose instruction behind it is still to
// run, R15 is already the target and the byte was read behind the branch. Anything else read the wrong place.
static void GsuRecord(const GsuRegs* g, uint16_t r15, uint8_t buf)
{
    if (g->running && g_gsu_last >= 0)
    {
        GsuRegs* m = const_cast<GsuRegs*>(g);
        const uint16_t last = (uint16_t)g_gsu_last;
        const uint8_t two = gsu_peek(m, (uint16_t)(last - 2)), one = gsu_peek(m, (uint16_t)(last - 1));
        const bool ahead = last == (uint16_t)(r15 - 1), behind_branch = (two >= 0x05 && two <= 0x0F) || one == 0x3C;
        if (buf != g_gsu_last_byte || !(ahead || behind_branch))
        {
            if (!g_gsu_misread++)
            {
                char t[160];
                snprintf(t, sizeof t, "state %zu: R15 %04X holding %02X, but the last read was at %04X (%02X)", g_gsu_trace->size(), r15,
                         buf, last, g_gsu_last_byte);
                g_gsu_misread_text = t;
            }
        }
    }
    g_gsu_trace->push_back(Look(g, r15, buf));
}
static bool Same(const SnesGsuSeen& a, const SnesGsuSeen& b)
{
    return a.cycles == b.cycles && !memcmp(a.r, b.r, sizeof a.r) && a.z == b.z && a.c == b.c && a.s == b.s && a.ov == b.ov &&
           a.alt1 == b.alt1 && a.alt2 == b.alt2 && a.with == b.with && a.src == b.src && a.dst == b.dst && a.buf == b.buf &&
           a.running == b.running;
}
static void MesenSeen(void* user, const SnesGsuSeen* s)
{
    auto& v = *(std::vector<SnesGsuSeen>*)user;
    if (v.empty() || !Same(v.back(), *s))
        v.push_back(*s);
}
static std::string Show(const SnesGsuSeen& s)
{
    char t[300];
    int n = snprintf(t, sizeof t, "t%llu", (unsigned long long)s.cycles);
    for (int k = 0; k < 16; k++)
        n += snprintf(t + n, sizeof t - n, " %04X", s.r[k]);
    snprintf(t + n, sizeof t - n, " zcso %u%u%u%u alt %u%u with %u src %u dst %u buf %02X run %u", s.z, s.c, s.s, s.ov, s.alt1, s.alt2,
             s.with, s.src, s.dst, s.buf, s.running);
    return t;
}

// make_machine.py's gsu0..gsu39: random programs of the slice's instructions (gsu_random). MesenCE's Gsu runs each in the
// whole machine; its state is noted every time the memory manager lets it catch up (one instruction at most each time: one
// costs 6 ticks or more, the chip is asked every 2). The recompiled functions then run the same program from the same start,
// noting their state after each instruction: both lists must be the same, registers, flags, prefixes, the byte read
// ahead and the clock, to the end (STOP), and each byte read ahead must have been read where the chip reads it (GsuRecord).
// Then they run again, stopped by the clock after every third state.
static void GsuLockstep()
{
    size_t instructions = 0, stops = 0;
    for (size_t p = 0; p < sizeof gsu_programs / sizeof *gsu_programs; p++)
    {
        const GsuProgram& prog = gsu_programs[p];
        std::vector<SnesGsuSeen> mesen, ours;
        const char* why = nullptr;
        SnesMachine* m = snes_machine_new(prog.rom, 0x8000, &why);
        CHECK(m && !why, "gsu%zu: %s", p, why ? why : "");
        if (!m)
            continue;
        snes_machine_gsu_watch(m, MesenSeen, &mesen);
        const uint16_t none[2] = {0, 0};
        for (int k = 0; k < 4; k++)
            snes_machine_frame(m, none);
        snes_machine_free(m);
        CHECK(mesen.size() > 50 && !mesen.back().running, "gsu%zu: MesenCE's chip didn't run to its STOP (%zu states)", p, mesen.size());
        if (mesen.empty())
            continue;

        // the same start; the chip first runs the NOP it holds from its last STOP (the interpreter's: no function enters there).
        // Runs until STOP or until the clock reaches `limit` (functions leave before an instruction then, GSU_CHECK).
        g_gsu_rom = prog.rom;
        auto run = [&](uint64_t limit, std::vector<SnesGsuSeen>& trace) {
            GsuRegs g = {};
            memcpy(g.r, mesen[0].r, sizeof g.r);
            g.z = mesen[0].z, g.c = mesen[0].c, g.s = mesen[0].s, g.ov = mesen[0].ov, g.buf = mesen[0].buf, g.running = 1;
            g.cycles = mesen[0].cycles, g.limit = limit;
            g_gsu_trace = &trace, g_gsu_last = -1;
            trace.push_back(Look(&g, g.r[15], g.buf));
            CHECK(g.buf == 0x01, "gsu%zu: the chip didn't start with a NOP read ahead (%02X)", p, g.buf);
            g.buf = gsu_fetch(&g, g.r[15]), g.r[15]++;
            GsuRecord(&g, g.r[15], g.buf);
            for (int turns = 0; g.running && g.cycles < g.limit && turns < 100000; turns++)
            {
                const GsuBlock* b = nullptr;
                for (uint32_t i = 0; i < prog.count && !b; i++)
                    if (prog.code[i].addr == (uint16_t)(g.r[15] - 1) && gsu_peek(&g, (uint16_t)(g.r[15] - 1)) == g.buf)
                        b = &prog.code[i];
                CHECK(b, "gsu%zu: no compiled code for %04X", p, g.r[15] - 1);
                if (!b)
                    break;
                b->run(&g);
            }
            return Look(&g, g.r[15], g.buf);
        };
        g_gsu_misread = 0;
        run(~0ull, ours);
        // Stopped by the clock between any two states: where a function leaves (GSU_CHECK, also between a taken branch and
        // the instruction behind it, or with a prefix pending), what it leaves must be MesenCE's state at that point
        for (size_t k = 2; k < mesen.size(); k += 3)
        {
            std::vector<SnesGsuSeen> scrap;
            const SnesGsuSeen left = run(mesen[k - 1].cycles + 1, scrap);
            CHECK(Same(left, mesen[k]), "gsu%zu: stopped by the clock after state %zu, compiled code left\n  %s\n  not %s", p, k - 1,
                  Show(left).c_str(), Show(mesen[k]).c_str());
            stops++;
        }
        CHECK(!g_gsu_misread, "gsu%zu: compiled code read ahead at the wrong address %zu times; first %s", p, g_gsu_misread,
              g_gsu_misread_text.c_str());
        size_t k = 0;
        while (k < mesen.size() && k < ours.size() && Same(mesen[k], ours[k]))
            k++;
        CHECK(k == mesen.size() && k == ours.size(), "gsu%zu: compiled and MesenCE part after state %zu of %zu/%zu:\n  mesen %s\n  ours  %s\n  before %s",
              p, k, mesen.size(), ours.size(), k < mesen.size() ? Show(mesen[k]).c_str() : "-", k < ours.size() ? Show(ours[k]).c_str() : "-",
              k ? Show(mesen[k - 1]).c_str() : "-");
        instructions += ours.size() - 1;
    }
    printf("gsu: %zu random Super FX programs, %zu instructions recompiled and run alike, state by state, as MesenCE's Gsu; "
           "stopped by the clock at %zu places, left as MesenCE\n", sizeof gsu_programs / sizeof *gsu_programs, instructions, stops);
}

// One of make_machine.py's cartridges interpreted and compiled, 20 pictures each: `look` checks what it left behind, and time and
// memory must be the same both ways. All of its compiled code must fit the cartridge.
template <uint32_t N, uint32_t M> static void BothWays(const char* name, const std::vector<uint8_t>& rom, const W65816Block (&code)[N],
                                                       const Spc700Block (&sound)[M], void (*look)(SnesMachine*, const char* name, const char* how))
{
    uint64_t clock[2] = {};
    std::vector<uint8_t> memory[2];
    for (int compiled = 0; compiled < 2; compiled++)
    {
        const char *how = compiled ? "compiled" : "interpreted", *why = nullptr;
        SnesMachine* m = snes_machine_new(rom.data(), rom.size(), &why);
        CHECK(m && !why, "%s: %s", name, why ? why : "");
        if (!m)
            return;
        if (compiled)
        {
            const uint32_t taken = Use(m, code, sound);
            CHECK(taken == N, "%s: %u of its own %u places were taken", name, taken, N);
        }
        const uint16_t none[2] = {0, 0};
        for (int k = 0; k < 10; k++)
            snes_machine_frame(m, none);
        const uint64_t before = snes_machine_counts(m).cpu_functions;
        for (int k = 0; k < 10; k++)
            snes_machine_frame(m, none);
        look(m, name, how);
        CHECK(snes_machine_peek(m, 0x16) > 5, "%s: the pictures after it didn't come (%u, %s)", name, snes_machine_peek(m, 0x16), how);
        if (compiled) // also at the end: nothing keeps the program from it any more
            CHECK(before && snes_machine_counts(m).cpu_functions > before, "%s: compiled functions entered %llu, then %llu", name,
                  (unsigned long long)before, (unsigned long long)snes_machine_counts(m).cpu_functions);
        for (uint32_t a = 0; a < 0x2000; a++)
            memory[compiled].push_back(snes_machine_peek(m, a));
        clock[compiled] = snes_machine_clock(m);
        snes_machine_free(m);
    }
    CHECK(clock[0] == clock[1], "%s: compiled and interpreted took different time", name);
    CHECK(memory[0] == memory[1], "%s: compiled and interpreted left different memory", name);
    printf("%s: as it should be, interpreted and compiled alike\n", name);
}
#define WANT(a, v) CHECK(snes_machine_peek(m, (a)) == (v), "%s: 7E:%04X is %02X, not %02X (%s)", name, (uint32_t)(a), snes_machine_peek(m, (a)), (uint32_t)(v), how)
static uint32_t Word(SnesMachine* m, uint32_t a) { return snes_machine_peek(m, a) | snes_machine_peek(m, a + 1) << 8; }

// fxrom() started by a transfer: 01 (or 20) | 11 | 22, or 23 (22) without the held part; 46 stays 0 because the byte behind the transfer is
// the one the chip shows, not the program's
static void LookFxRom(SnesMachine* m, const char* name, const char* how)
{
    CHECK(Word(m, 0x40) == 5050, "%s: the chip's sum is %u (%s)", name, Word(m, 0x40), how);
    WANT(0x44, 0x33);
    WANT(0x46, 0x00);
}
static void LookIrq(SnesMachine* m, const char* name, const char* how)
{
    WANT(0x50, 2);    // the SA-1 was woken twice
    WANT(0x52, 0x83); // its status in the IRQ: asked for, message 3
    WANT(0x53, 0x15); // in the NMI: asked for, message 5
    WANT(0x54, 1);
    WANT(0x56, 1);
    WANT(0x5A, 0xD7); // the 65816's: IRQ asked for, both addresses from the SA-1, message 7
    WANT(0x5C, 1);
    CHECK(snes_machine_peek(m, 0x5E) > 5, "%s: %u NMIs at the SA-1's address (%s)", name, snes_machine_peek(m, 0x5E), how);
}
// A row of 8 dots (4 bits each) as the picture chip wants it: bits 0 and 1 together, 2 and 3 sixteen bytes behind
static void Planar(uint8_t* out, const uint8_t* dots)
{
    for (int bit = 0; bit < 4; bit++)
        for (int x = 0; x < 8; x++)
            out[(bit >> 1) * 16 + (bit & 1)] |= (dots[x] >> bit & 1) << (7 - x);
}
static void LookDma(SnesMachine* m, const char* name, const char* how)
{
    WANT(0x60, 0xFF), WANT(0x61, 0xFF), WANT(0x62, 0x33), WANT(0x63, 0x44); // BW-RAM: protected twice, then not
    WANT(0x64, 0x00), WANT(0x65, 0x55);                                     // I-RAM
    WANT(0x68, 0x20), WANT(0x69, 0x00), WANT(0x6A, 0x21), WANT(0x6B, 0x01);
    for (uint32_t k = 0; k < 16; k++)
        for (uint32_t at : {0x400u, 0x410u, 0x440u})
            WANT(at + k, (uint8_t)(k * 7 + 3));
    const uint8_t rows[2][8] = {{1, 2, 3, 4, 5, 6, 7, 8}, {15, 0, 9, 6, 3, 12, 10, 5}};
    uint8_t two[32] = {}, one[32] = {};
    for (int y = 0; y < 2; y++)
        Planar(two + 2 * y, rows[y]);
    for (int y = 0; y < 8; y++)
    {
        uint8_t dots[8];
        for (int x = 0; x < 8; x++)
            dots[x] = (uint8_t)((y * 4 + x / 2) * 37 + 11) >> (x & 1) * 4 & 15;
        Planar(one + 2 * y, dots);
    }
    for (uint32_t k = 0; k < 32; k++)
    {
        WANT(0x420 + k, two[k]);
        WANT(0x500 + k, one[k]);
    }
}
// BW-RAM takes the SA-1 2 of its cycles an access, everything else 1 (the published description: 5.37 against 10.74 MHz). So 4000
// reads there take 4000 cycles, 8000 ticks of the master clock, longer than from I-RAM. A turn of the 65816's loop takes 82
// ticks (INX 8+6, LDA 2300 3*8+6, AND # 2*8, BEQ 2*8+6), and of 1364 ticks the console's RAM keeps 40 for itself: 94.7 turns.
static void LookSpeed(SnesMachine* m, const char* name, const char* how)
{
    const int i_ram = (int)Word(m, 0x40), bw_ram = (int)Word(m, 0x42);
    printf("%s: %d turns with I-RAM, %d with BW-RAM (%s)\n", name, i_ram, bw_ram, how);
    CHECK(bw_ram - i_ram >= 94 && bw_ram - i_ram <= 95, "%s: 4000 reads of BW-RAM took %d turns longer than of I-RAM, not 94 or 95 (%s)", name,
          bw_ram - i_ram, how);
}
static void LookMove(SnesMachine* m, const char* name, const char* how)
{
    WANT(0x71, 0xAA), WANT(0x72, 0xBB), WANT(0x73, 0xAA); // called before, during and after a switch
    WANT(0x74, 0xBB);                                     // the routine that switched goes on in the other part
    WANT(0x75, 0xBB), WANT(0x76, 0xBB);                   // switched by DMA
    WANT(0x77, 0xBB), WANT(0x78, 0xBB);                   // switched by HDMA
    WANT(0x79, 0xAA);
    WANT(0x7A, 0xBB);                                     // switched through 80:2220
}
static void LookUsual(SnesMachine* m, const char* name, const char* how)
{
    WANT(0x1800, 0x51), WANT(0x180F, 0xBA); // the loop's transfer
}
// The 512 KB piece that shows in each of SIZE_BANKS; the first 16 banks go twice through the four 1 MB parts
template <int Large, int Small> static void LookSize(SnesMachine* m, const char* name, const char* how)
{
    static const uint8_t place[19] = {0, 1, 2, 3, 4, 5, 6, 7, 0, 1, 2, 3, 4, 5, 6, 7, 5, 6, 7};
    for (uint32_t k = 0; k < 19; k++)
    {
        const int piece = place[k] % (2 * Large), shown = piece < Large ? piece : Large + (piece - Large) % Small;
        WANT(0x400 + k, 0x10 + shown);
        if (k < 16)
            WANT(0x420 + k, 0x10 + shown); // the SA-1's view
    }
    WANT(0x6F, 0x5C);
}
static void LookSdd1(SnesMachine* m, const char* name, const char* how)
{
    WANT(0x40, 0x5A);                                     // the save
    WANT(0x72, 0xA0), WANT(0x73, 0xA1), WANT(0x74, 0xA0); // the routine at C0:9100 before, during and after a switch
    WANT(0x47, 0x77), WANT(0x48, 0x78);                   // 20:8000 of its own, then as 00:8000 (the program's first instruction)
    WANT(0x75, 0xB1), WANT(0x76, 0xB0), WANT(0x77, 0xB1); // the same with a routine at 20:9100
    for (uint32_t k = 0; k < sizeof sdd1_unpacked; k++)
        WANT(0x600 + k, sdd1_unpacked[k]);
    WANT(0x46, 0x00);
}
static void LookSpc7110(SnesMachine* m, const char* name, const char* how)
{
    WANT(0x40, 0x5C);
    WANT(0x41, 0x3C), WANT(0x42, 0xC3);
    CHECK((Word(m, 0x43) | Word(m, 0x45) << 16) == 0xFFFFC964, "%s: 1234 times -3 (%s)", name, how);
    CHECK(Word(m, 0x47) == 14285 && snes_machine_peek(m, 0x49) == 5, "%s: 100000 / 7 = %u, %u left (%s)", name, Word(m, 0x47), snes_machine_peek(m, 0x49), how);
    WANT(0x72, 0xA0), WANT(0x73, 0xA1), WANT(0x74, 0xA0);
}
// The clock: minutes, hours, the day, month and year, each two digits, the lower one first
static void LookClock(SnesMachine* m, const char* name, const char* how)
{
    static const uint8_t set[10] = {4, 3, 2, 1, 1, 0, 3, 0, 9, 9};
    for (uint32_t k = 0; k < 10; k++)
        CHECK((snes_machine_peek(m, 0x50 + k) & 15) == set[k] || k < 2, "%s: digit %u of the clock is %u (%s)", name, k, snes_machine_peek(m, 0x50 + k), how);
}
static void LookObc1(SnesMachine* m, const char* name, const char* how)
{
    WANT(0x40, 0x11), WANT(0x41, 0x22), WANT(0x42, 0x33), WANT(0x43, 0x44);
    WANT(0x44, 0xBF); // entry 3's two bits are the upper ones: 10, and the rest as it lay there
    WANT(0x45, 0x22);
}
template <size_t L, size_t N> static std::vector<uint8_t> Larger(const uint8_t (&low)[L], size_t size, const Piece (&pieces)[N])
{
    std::vector<uint8_t> rom(size, 0xDB);
    memcpy(rom.data(), low, sizeof low);
    for (const Piece& p : pieces)
        memcpy(&rom[p.at], p.code, p.size);
    return rom;
}
// The clock beside an SPC7110: set by the program, kept behind the RAM in the save, and an hour later an hour further
static void Clock()
{
    const std::vector<uint8_t> rom = Larger(spc7110clock_rom, 0x300000, spc7110clock_pieces);
    const uint16_t none[2] = {0, 0};
    const char* why = nullptr;
    std::vector<uint8_t> kept, first;
    for (int start = 0; start < 3; start++)
    {
        const char* how = start == 0 ? "never set" : start == 1 ? "kept" : "an hour later";
        SnesMachine* m = snes_machine_new(rom.data(), rom.size(), &why);
        CHECK(m && !why, "clock: %s", why ? why : "");
        if (!m)
            return;
        uint32_t size;
        uint8_t* save = snes_machine_save(m, &size);
        CHECK(size == 0x2000 + 24, "clock: a save of %u bytes", size);
        if (start == 2) // the last 8 bytes: when the clock was right, in seconds, the highest byte first
            for (int k = 23, less = 3600; k > 15; k--)
            {
                const int v = kept[0x2000 + k] - (less & 255);
                kept[0x2000 + k] = (uint8_t)v, less = (less >> 8) + (v < 0);
            }
        if (start)
            std::copy(kept.begin(), kept.end(), save);
        for (int k = 0; k < 12; k++)
            snes_machine_frame(m, none);
        const std::vector<uint8_t> after(save, save + size);
        if (start == 0)
            CHECK(std::vector<uint8_t>(after.end() - 24, after.end()) != std::vector<uint8_t>(24, 0xFF), "clock: nothing kept");
        else
            CHECK(after == kept, "clock: the save changed though nobody set the clock (%s)", how);
        kept = after;
        if (start == 0)
            first = after;
        if (start < 2)
            LookClock(m, "clock", how);
        else
            CHECK((snes_machine_peek(m, 0x52) & 15) == 3 && (snes_machine_peek(m, 0x53) & 15) == 1, "clock: %u%u o'clock instead of 13", snes_machine_peek(m, 0x53) & 15, snes_machine_peek(m, 0x52) & 15);
        LookSpc7110(m, "spc7110clock", how);
        snes_machine_free(m);
    }
    // The PC's clock was put back since: by a minute (a second would be over before a slow
    // test asks) and by a year. The game's clock
    // goes on from where it was; it used to jump 136 years
    for (const uint64_t ahead : {60ull, 31536000ull})
    {
        SnesMachine* m = snes_machine_new(rom.data(), rom.size(), &why);
        if (!m)
            return;
        uint32_t size;
        uint8_t* save = snes_machine_save(m, &size);
        std::vector<uint8_t> later = first;
        const uint64_t when = (uint64_t)std::chrono::duration_cast<std::chrono::seconds>(std::chrono::system_clock::now().time_since_epoch()).count() + ahead;
        for (int k = 0; k < 8; k++)
            later[0x2000 + 16 + k] = (uint8_t)(when >> 8 * (7 - k));
        std::copy(later.begin(), later.end(), save);
        for (int k = 0; k < 12; k++)
            snes_machine_frame(m, none);
        LookClock(m, "clock", "the PC's clock put back");
        snes_machine_free(m);
    }
    printf("clock: set, kept, gone on, and calm when the PC's is put back\n");
}
#define ALL(name) {name##_rom, name##_rom + sizeof name##_rom}, name##_blocks, name##_sound_blocks
static void MoreChips()
{
    BothWays("fxromdma", ALL(fxromdma), LookFxRom);
    BothWays("fxromhdma", ALL(fxromhdma), LookFxRom);
    BothWays("sa1irq", ALL(sa1irq), LookIrq);
    BothWays("sa1dma", ALL(sa1dma), LookDma);
    BothWays("sa1speed", ALL(sa1speed), LookSpeed);
    BothWays("usualsa1", ALL(usualsa1), LookUsual);
    BothWays("usualfx", ALL(usualfx), LookUsual);
    BothWays("sa1move", Larger(sa1move_rom, 0x200000, sa1move_pieces), sa1move_blocks, sa1move_sound_blocks, LookMove);
    BothWays("sa1size15", Larger(sa1size15_rom, 0x180000, sa1size15_pieces), sa1size15_blocks, sa1size15_sound_blocks, LookSize<2, 1>);
    BothWays("sa1size30", Larger(sa1size30_rom, 0x300000, sa1size30_pieces), sa1size30_blocks, sa1size30_sound_blocks, LookSize<4, 2>);
    BothWays("sdd1", Larger(sdd1_rom, 0x200000, sdd1_pieces), sdd1_blocks, sdd1_sound_blocks, LookSdd1);
    BothWays("spc7110", Larger(spc7110_rom, 0x300000, spc7110_pieces), spc7110_blocks, spc7110_sound_blocks, LookSpc7110);
    BothWays("obc1", ALL(obc1), LookObc1);
    Clock();

    // Refused, with the reason: an SA-1 cartridge of three chips (1.75 MB), one without BW-RAM, and a chip nobody has written yet
    const char* why = nullptr;
    const char* unusual = "RecompArch knows the extra chip in this game's cartridge, but not a cartridge like this one: the game's size or "
                          "the chip's memory is unusual.";
    std::vector<uint8_t> odd(0x1C0000, 0xDB), bare(sa1_rom, sa1_rom + sizeof sa1_rom), other = bare;
    memcpy(odd.data(), sa1_rom, sizeof sa1_rom);
    CHECK(!snes_machine_new(odd.data(), odd.size(), &why) && why && !strcmp(why, unusual), "1.75 MB: %s", why ? why : "taken");
    bare[0x7FD8] = 0;
    CHECK(!snes_machine_new(bare.data(), bare.size(), &why) && why && !strcmp(why, unusual), "no BW-RAM: %s", why ? why : "taken");
    other[0x7FD6] = 0x03;
    CHECK(!snes_machine_new(other.data(), other.size(), &why) && why &&
              !strcmp(why, "This game's cartridge has an extra chip that RecompArch doesn't know yet."), "a DSP: %s", why ? why : "taken");
}

int main(int argc, char** argv)
{
    const char* why = nullptr;
    const uint16_t none[2] = {0, 0}, held[2] = {SNES_START | SNES_A, 0};

    SnesMachine* m = snes_machine_new(picture_rom, sizeof picture_rom, &why);
    CHECK(m && !why, "%s", why ? why : "");
    if (!m)
        return 1;
    std::vector<int16_t> heard;
    uint64_t start = 0;
    for (int k = 0; k < 120; k++)
    {
        if (k == 60)
            start = snes_machine_clock(m);
        CHECK(snes_machine_frame(m, k < 30 ? none : held) == SNES_RUN_OK, "picture %d", k);
        uint32_t n;
        const int16_t* s = snes_machine_sound(m, &n);
        heard.insert(heard.end(), s, s + 2 * n);
        if (k == 29)
            CHECK(!snes_machine_peek(m, 0x7E0012) && !snes_machine_peek(m, 0x7E0013), "a button without a finger");
    }
    const uint64_t each = (snes_machine_clock(m) - start) / 60;
    CHECK(each > 357340 && each < 357380, "%llu clocks a picture", (unsigned long long)each); // 262 lines of 1364, 4 less every second

    uint32_t w, h, red = 0, blue = 0, placed = 0;
    const uint16_t* p = snes_machine_picture(m, &w, &h);
    CHECK(w == 256 && h == 239, "%u x %u", w, h);
    for (uint32_t i = 0; i < w * h; i++)
    {
        red += p[i] == 0x001F, blue += p[i] == 0x7C00;
        // column 2 is points 16 to 23; row 3 is lines 24 to 31, the first line shown is 1, and 7 empty ones are above
        placed += p[i] == 0x001F && i % w / 8 == 2 && i / w >= 30 && i / w < 38;
    }
    CHECK(red == 64 && placed == 64, "%u red points, %u in place", red, placed);
    CHECK(blue == 256 * 224 - 64, "%u blue points", blue);

    const uint8_t shown = snes_machine_peek(m, 0x7E0010), rounds = snes_machine_peek(m, 0x7E0016);
    CHECK(shown >= 115 && shown <= 118, "%u interrupts", shown); // sending the sound program takes the first two or three pictures
    CHECK(rounds == shown || rounds + 1 == shown, "%u rounds, %u interrupts", rounds, shown);
    CHECK(snes_machine_peek(m, 0x7E0012) == 0x80 && snes_machine_peek(m, 0x7E0013) == 0x10, "pad %02X%02X", snes_machine_peek(m, 0x7E0013), snes_machine_peek(m, 0x7E0012));
    const uint8_t echo = snes_machine_peek(m, 0x7E0014); // answers the number of the round before: it had no time yet
    CHECK(echo == rounds || echo == (uint8_t)(rounds + 1), "the sound side answered %u in round %u", echo, rounds);
    uint32_t size;
    const uint8_t* save = snes_machine_save(m, &size);
    CHECK(size == 0x2000 && save[0x1234] == 0x5A && save[0x1235] == 0xFF, "save %u", size);

    CHECK(heard.size() / 2 > 63500 && heard.size() / 2 < 64300, "%zu sound frames in 2 seconds", heard.size() / 2);
    int top = 0, again = 0, louder = 0, turns = 0;
    const size_t from = heard.size() - 2 * 1600;
    for (size_t i = from; i + 32 < heard.size(); i += 2)
    {
        top = heard[i] > top ? heard[i] : top;
        again += heard[i] == heard[i + 32];
        louder += abs(heard[i]) >= abs(heard[i + 1]);
        turns += (heard[i] < 0) != (heard[i + 2] < 0);
    }
    CHECK(top > 8000, "loudest %d", top);
    CHECK(again == 1584 && turns >= 197 && turns <= 199, "2,000 a second: %d of 1584 the same 16 later, %d turns", again, turns);
    CHECK(louder == 1584, "left is louder: %d", louder);
    printf("%d pictures, %llu clocks each, loudest %d\n", 120, (unsigned long long)each, top);
    if (argc > 1)
        if (FILE* f = fopen(argv[1], "wb"))
        {
            fprintf(f, "P6 %u %u 255\n", w, h);
            for (uint32_t i = 0; i < w * h; i++)
                fputc((p[i] & 31) << 3, f), fputc((p[i] >> 5 & 31) << 3, f), fputc((p[i] >> 10 & 31) << 3, f);
            fclose(f);
        }

    // the same again gives the same, bit for bit
    SnesMachine* twin = snes_machine_new(picture_rom, sizeof picture_rom, &why);
    std::vector<int16_t> second;
    for (int k = 0; k < 120; k++)
    {
        snes_machine_frame(twin, k < 30 ? none : held);
        uint32_t n;
        const int16_t* s = snes_machine_sound(twin, &n);
        second.insert(second.end(), s, s + 2 * n);
    }
    CHECK(second == heard && snes_machine_clock(twin) == snes_machine_clock(m), "two runs differ");
    snes_machine_free(twin);
    snes_machine_free(m);

    // a sound program sent as games do it arrives whole, also a second one after the first has gone back to the start
    for (const uint8_t* rom : {picture_rom, twice_rom})
    {
        m = snes_machine_new(rom, 0x8000, &why);
        for (int k = 0; k < 60; k++)
            CHECK(snes_machine_frame(m, none) == SNES_RUN_OK, "picture %d", k);
        const uint8_t* memory;
        snes_machine_sound_missed(m, &memory, nullptr, 0);
        CHECK(!memcmp(memory + 0x200, picture_sound, sizeof picture_sound), "the sound program didn't arrive");
        CHECK(!memcmp(picture_sound, twice_sound, sizeof picture_sound) && snes_machine_peek(m, 0x7E0016) > 30, "it didn't go on");
        snes_machine_free(m);
    }
    Compare("picture", picture_rom, nullptr, 0, picture_blocks, picture_sound_blocks, 120);
    Compare("twice", twice_rom, nullptr, 0, twice_blocks, twice_sound_blocks, 120);
    Compare("talk", talk_rom, talk_sound, sizeof talk_sound, talk_blocks, talk_sound_blocks, 600);
    m = snes_machine_new(talk_rom, sizeof talk_rom, &why);
    const uint32_t fits = Use(m, picture_blocks, picture_sound_blocks); // (both have the same interrupt)
    CHECK(fits && fits < sizeof picture_blocks / sizeof *picture_blocks, "another game's code: %u places taken", fits);
    snes_machine_free(m);

    // a game without sound; and one whose sound program jumps to where RecompArch has nothing
    m = snes_machine_new(silent_rom, sizeof silent_rom, &why);
    SnesRun got = SNES_RUN_OK;
    for (int k = 0; k < 20 && got == SNES_RUN_OK; k++)
        got = snes_machine_frame(m, none);
    CHECK(got == SNES_RUN_OK && snes_machine_peek(m, 0x7E0016) > 15, "a silent game doesn't run");
    snes_machine_free(m);
    m = snes_machine_new(lost_rom, sizeof lost_rom, &why);
    for (int k = 0; k < 20 && got == SNES_RUN_OK; k++)
        got = snes_machine_frame(m, none);
    CHECK(got == SNES_RUN_SOUND_LOST && strlen(snes_machine_words(got)) > 20, "%d", got);
    snes_machine_free(m);

    // an interrupt that comes one dot later each picture, past the cycle a transfer starts in (snes_machine.cpp, SnesCpu::Sync)
    Edge("dma", edge_dma_rom, 120,
         "41/80EDx2 39/80EDx2 40/80EEx2 38/80EEx2 40/80EFx2 38/80EFx2 39/80F0 36/80EF 34/80EFx2 35/80F0 32/80EF 30/80EFx2 31/80F0x2 "
         "29/80F0x2 31/80F1x2 29/80F1x2 30/80F2x2 28/80F2x2 30/80F3x2 31/80F4x2 29/80F4x2 31/80F5x2 29/80F5x2 30/80F6x2 28/80F6x2 "
         "30/80F8 29/80F8 28/80F8 50/80FB 48/80FB 47/80FB 45/80FB 46/80FB 43/80FBx3 47/80FDx3 46/80FD 43/80FDx3");
    Edge("hdma", edge_hdma_rom, 250,
         "14/64x3 15/64 14/64 15/64 14/64 15/64x3 14/64x4 22/64 21/64x2 22/64 23/64 24/64 22/64 24/64 25/64 24/64x2 23/64 20/64 19/64 "
         "18/64 17/64x2 16/64x2 15/64x2 14/64x4 15/64x2 14/64x4 15/64x2 14/64x4 15/64x2 14/64x4 15/64x2 14/64 13/64 14/64x3");
    Edge("start", edge_start_rom, 0,
         "14/0x4 15/0x2 14/0x4 15/0x2 14/0x4 15/0x2 14/0x4 15/0x2 14/0x4 15/0x2 14/0x4 15/0x2 14/0x4 15/0x2 14/0x4 15/0x2 14/0x4 "
         "15/0x2 14/0x4 15/0x2 14/0x4");

    SuperFx();
    FxRom();
    Sa1Test();
    MoreChips();
    GsuLockstep();

    std::vector<uint8_t> nothing(0x8000, 0);
    CHECK(!snes_machine_new(nothing.data(), nothing.size(), &why) && why, "zeros were taken for a game");
    if (g_bad)
        printf("%d of %d checks FAILED\n", g_bad, g_done);
    else
        printf("all SNES machine tests passed (%d checks)\n", g_done);
    return g_bad != 0;
}
