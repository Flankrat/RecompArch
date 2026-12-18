// SPDX-License-Identifier: GPL-2.0-or-later
// The OS overrides of runtime/kernel/hle_os.cpp that decide something: OSFatal (is r5 a
// message, or is this some other function the recipe took for OSFatal?) and
// VIGetRetraceCount (when does a game polling the field counter wait idle?).
#include "kernel_test.h"
#include "cpu/ppc_context.h"
#include "game_addrs.h"
#include "kernel/memory.h"

#include <cstring>
#include <stdexcept>
#include <string>

PPC_FUNC(ovr_OSFatal);
PPC_FUNC(ovr_VIGetRetraceCount);
extern PPCFunc g_ktOriginals[];

namespace
{
constexpr uint32_t FG = 0x80020000, BG = 0x80020004, MSG = 0x80021000;

int s_originalRuns = 0;
void CountedOriginal(PPCContext&, uint8_t*) { s_originalRuns++; }

// OSFatal(FG, BG, MSG) with `bytes` at MSG: "fatal: <its text>" when it stopped the game, or
// "original" when the game's own function ran instead
std::string OSFatalWith(const std::string& bytes)
{
    memset(GuestPtr(MSG), 0, 0x400);
    memcpy(GuestPtr(MSG), bytes.data(), bytes.size());
    PPCContext ctx{};
    ctx.r[3] = FG;
    ctx.r[4] = BG;
    ctx.r[5] = MSG;
    ctx.lr = 0x80123450;
    s_originalRuns = 0;
    try
    {
        ovr_OSFatal(ctx, g_base);
    }
    catch (const std::runtime_error& e)
    {
        const std::string what = e.what();
        const size_t colon = what.find("): ");
        return "fatal: " + (colon == std::string::npos ? what : what.substr(colon + 3));
    }
    return s_originalRuns == 1 ? "original" : "neither";
}

void OSFatalMessage()
{
    g_ktOriginals[(size_t)GA::OSFatal] = CountedOriginal;
    // ordinary messages: text with a NUL, line breaks and tabs allowed, the trailing ones dropped
    CHECK_EQ(OSFatalWith("Disc read error"), "fatal: Disc read error");
    CHECK_EQ(OSFatalWith("Line one\n\tLine two\r\n"), "fatal: Line one\n\tLine two");
    CHECK_EQ(OSFatalWith("ok"), "fatal: ok");
    // too short, or a control byte before the NUL: not a message
    CHECK_EQ(OSFatalWith("x"), "original");
    CHECK_EQ(OSFatalWith("abc\x01xyz"), "original");
    // no NUL and no control byte in the first 512 bytes: the look stops there and it is a
    // message all the same (its first 512 characters reported)
    CHECK_EQ(OSFatalWith(std::string(600, 'A')), "fatal: " + std::string(512, 'A'));
    CHECK_EQ(OSFatalWith(std::string(512, 'B')), "fatal: " + std::string(512, 'B'));
    // ... but a control byte inside those 512 still rules it out
    CHECK_EQ(OSFatalWith(std::string(511, 'C') + '\x02' + std::string(50, 'C')), "original");
}

// the field counter the game's VIGetRetraceCount answers
uint32_t s_retraceCount = 0;
void RetraceOriginal(PPCContext& ctx, uint8_t*) { ctx.r[3] = s_retraceCount; }

// VIGetRetraceCount: after more than 64 answers in a row with the same count (interrupts on),
// the game thread waits idle (each idle wait here is one Irq_Update, which ends it at once).
// The remembered count starts as all ones, so a first answer of 0 is a change, not a repeat.
// (Must run before anything else calls the override: its memory lasts for the run.)
void RetraceRepeats()
{
    g_ktOriginals[(size_t)GA::VIGetRetraceCount] = RetraceOriginal;
    PPCContext ctx{};
    ctx.msr = 0x8000;   // EE
    auto idleWaitsAfter = [&](int calls) {
        const int before = g_ktIrqUpdates;
        for (int i = 0; i < calls; i++) ovr_VIGetRetraceCount(ctx, g_base);
        return g_ktIrqUpdates - before;
    };
    s_retraceCount = 0;
    // the first 0 (a change) and 64 repeats: no wait yet
    CHECK_EQ(idleWaitsAfter(65), 0);
    // the 65th repeat waits, and so does every one after it
    CHECK_EQ(idleWaitsAfter(1), 1);
    CHECK_EQ(idleWaitsAfter(3), 3);
    // a new count starts over
    s_retraceCount = 1;
    CHECK_EQ(idleWaitsAfter(65), 0);
    // with interrupts off it never waits
    ctx.msr = 0;
    CHECK_EQ(idleWaitsAfter(10), 0);
}
}  // namespace

void HleOsSuite()
{
    RetraceRepeats();
    OSFatalMessage();
}
