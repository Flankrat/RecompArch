// SPDX-License-Identifier: GPL-3.0-or-later
// dsp_test: recompiled DSP programs (tools/dsp_recomp.py), built as a game's library builds them, against
// Dolphin's DSP interpreter (runtime/audio/dsp_lle): the same random slices, mails and starting states in
// two DSP cores, and everything the DSP has compared after every slice. The programs are made
// up (random_program.py); no game's is needed. tools/tests/test_dsp_recomp.py builds and runs it, and
// writes programs.inc, the list of programs.
//   dsp_test test [slices] [seed]   compare (exit 1 at a difference)
//   dsp_test speed <program> [frames] [aot|int]   time a program that waits for a mail once per sound frame
#include <ctime>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <random>
#include <string>
#include <vector>
#include "Core/DSP/DSPCore.h"
#include "Core/DSP/DSPHost.h"
#include "Core/DSP/DSPTables.h"
#include "Core/DSP/Interpreter/DSPInterpreter.h"
#include "aot/dsp_aot.h"
#include "dsp_roms.inc"
using namespace DSP;
#include "programs.inc"   // Prog kProgs[]: name, file, &FreeProgram2

void Log_Write(int, const std::string&) {}
static std::vector<uint8_t> g_mem(1 << 20);
static DSPCore* g_cores[2];
static DSPCore* g_now = nullptr;
struct Seen { uint64_t dma = 1469598103934665603ull, irqs = 0; };
static Seen g_seen[2];
static int Which() { return g_now == g_cores[1]; }
static void Mix(uint64_t& h, uint64_t v) { h = (h ^ v) * 1099511628211ull; }
namespace DSP::Host
{
u8 ReadHostMemory(u32 a) { return g_mem[a & (g_mem.size() - 1)]; }
void WriteHostMemory(u8 v, u32 a) { Mix(g_seen[Which()].dma, a ^ (uint64_t)v << 40); }
static bool Own(const u16* p, u32 size)
{
    SDSP& d = g_now->DSPState();
    return (p >= d.dram && p + size / 2 <= d.dram + DSP_DRAM_SIZE) || (p >= d.iram && p + size / 2 <= d.iram + DSP_IRAM_SIZE);
}
void DMAToDSP(u16* dst, u32 addr, u32 size)
{
    if (!Own(dst, size)) return;
    for (u32 i = 0; i < size / 2; i++)
        dst[i] = (u16)(g_mem[(addr + 2 * i) & (g_mem.size() - 1)] << 8 | g_mem[(addr + 2 * i + 1) & (g_mem.size() - 1)]);
}
void DMAFromDSP(const u16* src, u32 addr, u32 size)
{
    if (!Own(src, size)) return;
    Mix(g_seen[Which()].dma, addr);
    for (u32 i = 0; i < size / 2; i++) Mix(g_seen[Which()].dma, src[i]);
}
void OSD_AddMessage(std::string, u32) {}
bool OnThread() { return false; }
bool IsWiiHost() { return false; }
void InterruptRequest() { g_seen[Which()].irqs++; }
void CodeLoaded(DSPCore& c, u32, size_t) { c.DSPState().GetAnalyzer().Analyze(c.DSPState()); }
void CodeLoaded(DSPCore& c, const u8*, size_t) { CodeLoaded(c, (u32)0, (size_t)0); }
void CodeLoadedAt(DSPCore& c, u16 at, u32 words) { if (&c == g_cores[1]) Aot::IramLoaded(c.DSPState(), at, words); }
u64 TimeBase() { return 0; }
}  // namespace DSP::Host

static void Init(DSPCore& c)
{
    DSPInitOptions o;
    for (u32 i = 0; i < DSP_IROM_SIZE; i++) o.irom_contents[i] = (u16)(kDspIrom[2 * i] << 8 | kDspIrom[2 * i + 1]);
    for (u32 i = 0; i < DSP_COEF_SIZE; i++) o.coef_contents[i] = (u16)(kDspCoef[2 * i] << 8 | kDspCoef[2 * i + 1]);
    o.core_type = DSPInitOptions::CoreType::Interpreter;
    if (!c.Initialize(o)) exit(2);
}
static std::vector<u16> Load(const Prog& p)
{
    std::vector<u16> v;
    FILE* f = fopen(p.file, "rb");
    if (!f) { printf("no %s\n", p.file); exit(2); }
    for (int h; (h = fgetc(f)) != EOF;) v.push_back((u16)(h << 8 | fgetc(f)));
    fclose(f);
    return v;
}
// A run as in a game's library made before runs ended after a mailbox access: it goes on
static Aot::FreeRunFn g_run;
static int OldRun(Aot::View* v, int budget, u16 end)
{
    int n = 0;
    while (n < budget && !(*v->control_reg & CR_HALT) && !(n && g_cores[1]->DSPState().GetAnalyzer().IsIdleSkip(*v->pc)))
    {
        int more = g_run(v, budget - n, end);
        if (more == 0)   // (a mailbox access left it inside a block, where only single steps go on)
        {
            if (*v->pc >= end || Aot::ExceptionDue(*v->exceptions, v->r->sr)) break;
            g_cores[1]->GetInterpreter().Step();
            more = 1;
        }
        n += more;
    }
    return n;
}
// words: how much of it is "uploaded" (a program found in main.dol is longer than what the game uploads)
static void Boot(const Prog& p, const std::vector<u16>& code, size_t words, bool old = false)
{
    Aot::ClearPrograms();
    static Aot::FreeProgram2 before;
    before = *p.prog;
    g_run = before.run;
    before.run = OldRun;
    Aot::RegisterFree2(old ? before : *p.prog, !old);
    for (DSPCore* c : g_cores)
    {
        c->Reset();
        SDSP& d = c->DSPState();
        d.r = {};
        for (auto& x : d.r.wr) x = 0xFFFF;
        memset(d.reg_stacks, 0, sizeof d.reg_stacks);
        memset(d.reg_stack_ptrs, 0, sizeof d.reg_stack_ptrs);
        d.exceptions = 0;
        d.control_reg = 0;
        memset(d.iram, 0, DSP_IRAM_SIZE * 2);
        for (size_t i = 0; i < words; i++) d.iram[i] = code[i];
        d.pc = 0;
        d.InitializeIFX();
        for (int i = 0; i < DSP_DRAM_SIZE; i++) d.dram[i] = (u16)(i * 40503u >> 3);
        for (u16 x = 0xffa0; x < 0xffb0; x++) d.WriteIFX(x, (u16)(x * 7919));
        d.WriteIFX(0xffd1, 0); d.WriteIFX(0xffda, 0); d.WriteIFX(0xffde, 0x800); d.WriteIFX(0xffdc, 0); d.WriteIFX(0xffdb, 0);
        d.WriteIFX(0xffc9, 0); d.WriteIFX(0xffcd, 0); d.WriteIFX(0xffce, 0); d.WriteIFX(0xffcf, 0);
        for (u16 x = 0xffd4; x < 0xffda; x++) d.WriteIFX(x, 0);
        c->DSPState().GetAnalyzer().Analyze(d);
    }
    Aot::IramLoaded(g_cores[1]->DSPState(), 0, (u32)words);
    g_seen[0] = g_seen[1] = Seen{};
}
static int Compare(const char* what, long where)
{
    SDSP &a = g_cores[0]->DSPState(), &b = g_cores[1]->DSPState();
    int bad = 0;
    auto diff = [&](const char* n, bool d) { if (d && bad++ < 6) printf("  %s %ld: %s differs\n", what, where, n); };
    diff("registers", memcmp(&a.r, &b.r, sizeof a.r) != 0);
    diff("pc", a.pc != b.pc);
    diff("stack pointers", memcmp(a.reg_stack_ptrs, b.reg_stack_ptrs, sizeof a.reg_stack_ptrs) != 0);
    diff("stacks", memcmp(a.reg_stacks, b.reg_stacks, sizeof a.reg_stacks) != 0);
    diff("data memory", memcmp(a.dram, b.dram, DSP_DRAM_SIZE * 2) != 0);
    diff("instruction memory", memcmp(a.iram, b.iram, DSP_IRAM_SIZE * 2) != 0);
    diff("exceptions", a.exceptions != b.exceptions);
    diff("control register", a.control_reg != b.control_reg);
    diff("step counter", *a.StepCounterPtr() != *b.StepCounterPtr());
    diff("mailboxes", a.PeekMailbox(Mailbox::CPU) != b.PeekMailbox(Mailbox::CPU) || a.PeekMailbox(Mailbox::DSP) != b.PeekMailbox(Mailbox::DSP));
    for (u16 x = 0xffa0; x < 0xffff; x++)
        if (x != 0xffdd && x != 0xffd3 && x < 0xfffc) diff("hardware registers", a.ReadIFX(x) != b.ReadIFX(x));
    diff("DMA out", g_seen[0].dma != g_seen[1].dma);
    diff("interrupts", g_seen[0].irqs != g_seen[1].irqs);
    return bad;
}
static void Show()
{
    SDSP &a = g_cores[0]->DSPState(), &b = g_cores[1]->DSPState();
    printf("    pc %04x/%04x sr %04x/%04x ac0 %llx/%llx ac1 %llx/%llx prod %llx/%llx steps %llu/%llu exc %x/%x\n", a.pc, b.pc, a.r.sr, b.r.sr,
           (long long)a.r.ac[0].val, (long long)b.r.ac[0].val, (long long)a.r.ac[1].val, (long long)b.r.ac[1].val,
           (long long)a.r.prod.val, (long long)b.r.prod.val, (long long)*a.StepCounterPtr(), (long long)*b.StepCounterPtr(), a.exceptions, b.exceptions);
}
static void Mail(u32 m)
{
    for (DSPCore* c : g_cores)
    {
        c->DSPState().WriteMailboxHigh(Mailbox::CPU, (u16)(m >> 16));
        c->DSPState().WriteMailboxLow(Mailbox::CPU, (u16)m);
    }
}
static int g_ask;   // what the pieces stop for: 0 the DSP waits (dsp_lle.cpp DSPLLE_Waiting), 1 it sent a mail, 2 it took ours
static bool Enough()
{
    const SDSP& d = g_now->DSPState();
    if (g_ask == 1) return (d.PeekMailbox(Mailbox::DSP) & 0x80000000) != 0;
    if (g_ask == 2) return (d.PeekMailbox(Mailbox::CPU) & 0x80000000) == 0;
    if (d.control_reg & CR_HALT) return true;
    return d.GetAnalyzer().IsIdleSkip(d.pc) && !(d.PeekMailbox(Mailbox::CPU) & 0x80000000);
}
// Interpreter::RunPieces against RunCycles called for each piece, in the interpreter and recompiled
static int Pieces(int max, int piece)
{
    int used[2] = {0, 0};
    g_now = g_cores[0]; Aot::SetEnabled(false);
    for (; used[0] < max && !Enough(); used[0]++) g_now->GetInterpreter().RunCycles(piece);
    g_now = g_cores[1]; Aot::SetEnabled(true);
    used[1] = g_now->GetInterpreter().RunPieces(max, piece, Enough);
    if (used[0] != used[1]) printf("  pieces of %d, at most %d: %d and %d used\n", piece, max, used[0], used[1]);
    return used[0] != used[1];
}
static int Slice(int n)
{
    g_now = g_cores[0]; Aot::SetEnabled(false);
    int l0 = g_cores[0]->GetInterpreter().RunCycles(n);
    g_now = g_cores[1]; Aot::SetEnabled(true);
    int l1 = g_cores[1]->GetInterpreter().RunCycles(n);
    return l0 != l1;
}

int main(int argc, char** argv)
{
    static DSPCore c0, c1;
    g_cores[0] = &c0; g_cores[1] = &c1;
    InitInstructionTable();
    std::mt19937 rng(argc > 3 ? atoi(argv[3]) : 1);
    for (auto& m : g_mem) m = (u8)rng();
    for (DSPCore* c : g_cores) { g_now = c; Init(*c); }
    if (argc > 1 && !strcmp(argv[1], "speed"))
    {
        const char* name = argv[2];
        const long frames = argc > 3 ? atol(argv[3]) : 2000;
        const bool aot = !(argc > 4 && !strcmp(argv[4], "int"));
        for (const Prog& p : kProgs)
        {
            if (strcmp(p.name, name)) continue;
            auto code = Load(p);
            Boot(p, code, code.size());
            g_now = g_cores[1];
            Aot::SetEnabled(aot);
            DSPCore& c = *g_now;
            uint64_t s0 = *c.DSPState().StepCounterPtr(), i0 = Aot::InterpretedSteps();
            const clock_t t0 = clock();
            for (long f = 0; f < frames; f++)
            {
                c.DSPState().WriteMailboxHigh(Mailbox::CPU, 0x8000);
                c.DSPState().WriteMailboxLow(Mailbox::CPU, (u16)f);
                for (int k = 0; k < 4000 && (k < 1 || !c.DSPState().GetAnalyzer().IsIdleSkip(c.DSPState().pc)); k++)
                    c.GetInterpreter().RunCycles(20000);
            }
            double ns = (double)(clock() - t0) * 1e9 / CLOCKS_PER_SEC;
            uint64_t steps = *c.DSPState().StepCounterPtr() - s0;
            uint64_t h = 14695981039346656037ull;
            for (int i = 0; i < DSP_DRAM_SIZE; i++) Mix(h, c.DSPState().dram[i]);
            printf("%s %s: %ld frames, %llu steps (%.0f a frame), %.2f ns/step, %.2f us/frame, interpreted %llu, state %016llx\n", p.name,
                   aot ? "recompiled" : "interpreted", frames, (long long)steps, (double)steps / frames, ns / steps, ns / frames / 1000,
                   (long long)(Aot::InterpretedSteps() - i0), (long long)h);
        }
        return 0;
    }
    const long slices = argc > 2 ? atol(argv[2]) : 3000;
    int bad = 0;
    for (const Prog& p : kProgs)
    {
        auto code = Load(p);
        // 1: from its start, in random slices, with mails now and then; whole, and with its end not uploaded;
        // then as a library made before runs ended after a mailbox access has it
        for (int part = 0; part < 4; part++)
        {
            const size_t words = part == 0 || part == 3 ? code.size() : code.size() - 1 - rng() % (code.size() / 4);
            Boot(p, code, words, part == 3);
            int b = 0;
            uint64_t c = Aot::CompiledSteps(), i = Aot::InterpretedSteps();
            for (long s = 0; s < slices && !b; s++)
            {
                if (rng() % 3 == 0) Mail(rng() | 0x80000000);
                if (rng() % 64 == 0) for (DSPCore* x : g_cores) { x->DSPState().ReadMailboxLow(Mailbox::DSP); }
                b += Slice(rng() % 4 ? 1 + rng() % 60 : 1 + rng() % 900);
                g_ask = rng() % 3;
                if (g_ask == 1) for (DSPCore* x : g_cores) x->DSPState().ReadMailboxLow(Mailbox::DSP);   // (none there yet)
                if (rng() % 2 == 0) b += Pieces(1 + rng() % 30, rng() % 2 ? 100 : 5 + rng() % 40);
                b += Compare(p.name, s);
                if (g_cores[0]->DSPState().control_reg & CR_HALT) for (DSPCore* x : g_cores) x->DSPState().control_reg &= ~CR_HALT;
            }
            if (b) Show();
            uint64_t steps = *g_cores[0]->DSPState().StepCounterPtr();
            printf("%s%s: %zu of %zu words, %llu steps, %d differences; recompiled %llu, single %llu\n", p.name,
                   part == 3 ? " (old library)" : "", words, code.size(),
                   (long long)steps, b, (long long)(Aot::CompiledSteps() - c), (long long)(Aot::InterpretedSteps() - i));
            bad += b;
        }
        // 2: from random states at random places
        int b2 = 0;
        long runs = 0;
        for (long s = 0; s < slices && b2 < 1; s++, runs++)
        {
            if (s % 200 == 0) Boot(p, code, code.size());
            DSP_Regs r{};
            auto r16 = [&] { return (u16)rng(); };
            for (int i = 0; i < 4; i++) { r.ar[i] = rng() % 40 ? r16() & 0x0FFF : r16() | 0xFFA0; r.ix[i] = (u16)(s16)(s8)r16(); r.wr[i] = rng() % 3 ? 0xFFFF : r16(); r.st[i] = r16() % code.size(); }
            r.cr = rng() % 2 ? 0xFF : rng() % 14;
            r.sr = r16() & 0xF7FF;
            r.prod.l = r16(); r.prod.m = r16(); r.prod.h = r16() & 0xFF; r.prod.m2 = r16();
            for (int i = 0; i < 2; i++)
            {
                r.ax[i].l = r16(); r.ax[i].h = r16(); r.ac[i].l = r16(); r.ac[i].m = r16();
                r.ac[i].h = rng() % 2 ? (u32)(s32)(s8)r16() : (r.ac[i].m & 0x8000 ? 0xFFFFFFFF : 0);
            }
            const u16 pc = (u16)(rng() % code.size());
            for (DSPCore* c : g_cores)
            {
                c->DSPState().r = r; c->DSPState().pc = pc; c->DSPState().exceptions = rng() % 64 == 0 ? 0 : 0;
                for (int k = 0; k < 4; k++) c->DSPState().reg_stack_ptrs[k] = (u8)(s + k) & 0x1f;
                c->DSPState().WriteIFX(0xffcd, 0); c->DSPState().WriteIFX(0xffc9, 0);
            }
            const int n = 1 + rng() % 200;
            b2 += Slice(n);
            b2 += Compare(p.name, s);
            if (b2)
            {
                // the first step where they part
                printf("  from pc %04x, %d steps:\n", pc, n);
                Show();
            }
        }
        printf("%s: %ld runs from random states, %d differences\n", p.name, runs, b2);
        bad += b2;
    }
    puts(bad ? "FAILED" : "PASSED");
    return bad != 0;
}
