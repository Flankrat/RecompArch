// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
// recomparch_mmu_test: what its two files share (main.cpp: the made-up paging game and the disc
// natives; gx.cpp: the graphics natives).
#include "cpu/cpu.h"
#include "cpu/ppc_context.h"
#include "game_addrs.h"

#include <cstdint>
#include <cstdio>
#include <functional>
#include <map>
#include <vector>

extern int g_checks, g_fails;
#define CHECK(c)                                                    \
    do                                                              \
    {                                                               \
        g_checks++;                                                 \
        if (!(c))                                                   \
        {                                                           \
            g_fails++;                                              \
            printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #c);     \
        }                                                           \
    } while (0)

// The paging game's memory: pages from kVirtual on, of which at most `frames` are in at a time; the
// one in longest goes out for the next
constexpr uint32_t kVirtual = 0x7E100000, kSmallData = 0x80100000, kStack = 0x80300000;
void ResetPager(int frames);
void PageIn(uint32_t ea);
void PageOut(uint32_t ea);
// the game's own view of a word, whether its page is in or not
uint32_t Peek(uint32_t ea);
void Poke(uint32_t ea, uint32_t v);
extern int g_faults, g_nativeFaults;   // page faults, and those a native itself made

// An access as the game's generated code makes it: a page fault where it has to be
uint32_t Load(PPCContext& ctx, uint32_t ea);
void Store(PPCContext& ctx, uint32_t ea, uint32_t v);

// The game's functions: its own version of one a native replaces (g_originalCalls counts the
// calls), and those natives call by address
extern PPCFunc g_originals[(size_t)GA::Count + 1];
extern std::map<uint32_t, std::function<void(PPCContext&)>> g_functions;
extern int g_originalCalls;
struct InGame   // (while it lives, the game's own code runs)
{
    bool before;
    InGame();
    ~InGame();
};

extern std::map<uint32_t, uint32_t> g_regs;   // the hardware's registers, by address
extern int g_regReads, g_regWrites;
PPCContext NewContext();

void GxTests();   // gx.cpp
