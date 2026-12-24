// SPDX-License-Identifier: MIT (cores/xbox/LICENSE)
// Part of recomparch_xbox_check on x86-64 Linux: trapped hardware registers (toolkit patch 0014).
// A register of the emulated chips is a page nothing may touch; the access arrives as a signal and
// xboxrecomp's decoder carries the instruction out. Each instruction below runs twice, on ordinary
// memory and on such a page, and must leave the same register, memory and flags.
#if defined(__x86_64__) && defined(__linux__)
#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif
#include <signal.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <sys/mman.h>
#include <ucontext.h>

#include "platform/mmio_decode_x86_64.h"

static uint8_t *s_page;              /* the trapped page */
static uint8_t s_chip[4096];         /* what the "chip" holds */
static int s_traps;

static uint64_t chip_read(void *dev, uint32_t off, int size)
{
    uint64_t v = 0;
    (void)dev;
    memcpy(&v, s_chip + off, (size_t)size);
    return v;
}

static void chip_write(void *dev, uint32_t off, uint64_t v, int size)
{
    (void)dev;
    memcpy(s_chip + off, &v, (size_t)size);
}

static void on_fault(int sig, siginfo_t *si, void *uc)
{
    const uintptr_t at = (uintptr_t)si->si_addr;
    if (at >= (uintptr_t)s_page && at < (uintptr_t)s_page + 4096 &&
        mmio_emulate_x86_64(uc, (uint32_t)(at - (uintptr_t)s_page), NULL, chip_read, chip_write)) {
        s_traps++;
        return;
    }
    signal(sig, SIG_DFL);   /* not decoded: the check ends here, by that signal */
}

struct state { uint64_t reg, mem, flags; };

/* One instruction: %1 = [mem], %0 = the register; flags as they come in and go out */
#define FORM(name, insn)                                                                     \
    static void name(uint8_t *m, struct state *s)                                            \
    {                                                                                        \
        uint64_t r = s->reg, f = s->flags;                                                   \
        __asm__ volatile("subq $256, %%rsp\n\tpushq %1\n\tpopfq\n\t" insn                    \
                         "\n\tpushfq\n\tpopq %1\n\taddq $256, %%rsp"                         \
                         : "+a"(r), "+c"(f) : "D"(m) : "memory", "cc");                      \
        s->reg = r;                                                                          \
        s->flags = f & 0x8D5;                                                                \
    }
#define BOTH(op)                                             \
    FORM(op##_rm4, #op "l (%2), %%eax")                      \
    FORM(op##_mr4, #op "l %%eax, 4(%2)")                     \
    FORM(op##_rm1, #op "b (%2), %%ah")                       \
    FORM(op##_mr2, #op "w %%ax, 0x10(%2)")                   \
    FORM(op##_mi4, #op "l $0x80000001, (%2)")                \
    FORM(op##_mi1, #op "l $-3, (%2)")                        \
    FORM(op##_bi1, #op "b $0x81, 1(%2)")                     \
    FORM(op##_rm8, #op "q (%2), %%rax")
BOTH(add) BOTH(or) BOTH(and) BOTH(sub) BOTH(xor) BOTH(cmp)
FORM(test_mr4, "testl %%eax, (%2)")
FORM(test_mr1, "testb %%al, (%2)")
FORM(test_mi4, "testl $0x8000C000, (%2)")
FORM(test_mi1, "testb $0x80, 3(%2)")
FORM(inc4, "incl (%2)")
FORM(dec1, "decb (%2)")
FORM(movsxd, "movslq (%2), %%rax")
FORM(cmovz, "cmovzl (%2), %%eax")
FORM(cmovnz, "cmovnzl (%2), %%eax")
FORM(cmovl, "cmovll (%2), %%eax")
FORM(cmovg, "cmovgq (%2), %%rax")
FORM(cmova, "cmovaw (%2), %%ax")
FORM(movzx, "movzbl 2(%2), %%eax")
FORM(mov, "movl (%2), %%eax")

#define ROW(f) { #f, f }
#define ROWS(op) ROW(op##_rm4), ROW(op##_mr4), ROW(op##_rm1), ROW(op##_mr2), ROW(op##_mi4), ROW(op##_mi1), ROW(op##_bi1), ROW(op##_rm8)
static const struct { const char *name; void (*run)(uint8_t *, struct state *); } kForms[] = {
    ROWS(add), ROWS(or), ROWS(and), ROWS(sub), ROWS(xor), ROWS(cmp), ROW(test_mr4), ROW(test_mr1), ROW(test_mi4),
    ROW(test_mi1), ROW(inc4), ROW(dec1), ROW(movsxd), ROW(cmovz), ROW(cmovnz), ROW(cmovl), ROW(cmovg), ROW(cmova),
    ROW(movzx), ROW(mov),
};

int trapped_registers(void)
{
    static const uint64_t values[] = { 0, 1, 0x7F, 0x80, 0xFF, 0x7FFFFFFF, 0x80000000u, 0xFFFFFFFFu, 0xA7782EDF,
                                       0x8000000000000000ull, 0x123456789ABCDEF0ull, ~0ull };
    enum { N = sizeof(values) / sizeof(values[0]) };
    struct sigaction sa, old;
    unsigned i, a, b, c, runs = 0;
    int bad = 0;
    s_page = mmap(NULL, 4096, PROT_NONE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    memset(&sa, 0, sizeof(sa));
    sa.sa_sigaction = on_fault;
    sa.sa_flags = SA_SIGINFO;
    sigaction(SIGSEGV, &sa, &old);
    for (i = 0; i < sizeof(kForms) / sizeof(kForms[0]); i++)
        for (a = 0; a < N; a++)
            for (b = 0; b < N; b++)
                for (c = 0; c < 2; c++) {
                    static uint8_t plain[4096];
                    struct state want = { values[a], 0, c ? 0x8D5 : 0 }, got = want;
                    int k;
                    for (k = 0; k < 4; k++) {
                        memcpy(plain + k * 8, &values[b], 8);
                        memcpy(s_chip + k * 8, &values[b], 8);
                    }
                    kForms[i].run(plain, &want);
                    kForms[i].run(s_page, &got);
                    runs++;
                    /* (AF is undefined after the logic instructions and TEST) */
                    if (want.reg != got.reg || ((want.flags ^ got.flags) & 0x8C5) || memcmp(plain, s_chip, 32)) {
                        if (bad++ < 10)
                            printf("  FAILED: %s: %016llx op %016llx: %016llx %03llx, not %016llx %03llx\n", kForms[i].name,
                                   (unsigned long long)values[a], (unsigned long long)values[b], (unsigned long long)got.reg,
                                   (unsigned long long)got.flags, (unsigned long long)want.reg, (unsigned long long)want.flags);
                    }
                }
    sigaction(SIGSEGV, &old, NULL);
    munmap(s_page, 4096);
    if (s_traps != (int)runs) {
        printf("  FAILED: %d traps for %u accesses\n", s_traps, runs);
        bad++;
    }
    printf("RecompArch Xbox core: trapped registers %s (%u instructions)\n", bad ? "FAILED" : "OK", runs);
    return bad != 0;
}
#else
int trapped_registers(void) { return 0; }
#endif
