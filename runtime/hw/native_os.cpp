// Fully native: the OS library's reset code, natively (OSReset.c).
//
// OSGetResetCode tells the game how it was started: the code of a reset it made itself (kept in
// the boot parameters), else the processor interface's reset register's code bits (0xCC003024,
// shifted down by 3). Games poll it: Thousand-Year Door some 2,000-3,000 times in a 45 s boot,
// each a read of the emulated PI. Natively the same is read from the runtime's PI directly.
//
// Three builds, each checked word for word (only the boot parameters' address masked):
//   0 (2001-2002 GameCube SDKs, 13 games): a reset flag byte at 0x800030E2; set: 0x80000000
//   1 (the Wii SDK, 13 games): a {valid, code} pair in the OS's data; valid: code | 0x80000000;
//     else the register's value >> 3
//   2 (2003-2005 GameCube SDKs, 9 games): the pair as in 1, and the register's low 3 bits
//     cleared before the shift (the same result)

#include "hw.h"
#include "../kernel/memory.h"
#include "../game_addrs.h"
#include "../cpu/cpu.h"
#include "../log.h"

#include <cstdlib>
#include <iterator>

namespace {

struct Build
{
    const uint32_t (*words)[2];
    uint32_t n;
    int kind;            // 0: the flag byte; 1/2: the {valid, code} pair
    uint32_t hi, lo;     // the words holding the pair's address halves: lis, then addi or lwz (kind 1, 2)
};

const uint32_t kReset0[][2] = {
    { 0x3C608000, ~0u }, { 0x880330E2, ~0u }, { 0x28000000, ~0u }, { 0x4182000C, ~0u }, { 0x3C608000, ~0u },
    { 0x48000018, ~0u }, { 0x3C60CC00, ~0u }, { 0x38633000, ~0u }, { 0x80030024, ~0u }, { 0x54000038, ~0u },
    { 0x5403E8FE, ~0u }, { 0x4E800020, ~0u } };
const uint32_t kReset1[][2] = {
    { 0x3C600000, 0xFFFF0000 }, { 0x80030000, 0xFFFF0000 }, { 0x2C000000, ~0u }, { 0x41820014, ~0u },
    { 0x38630000, 0xFFFF0000 }, { 0x80030004, ~0u }, { 0x64038000, ~0u }, { 0x4E800020, ~0u },
    { 0x3C60CC00, ~0u }, { 0x80033024, ~0u }, { 0x5403E8FE, ~0u }, { 0x4E800020, ~0u } };
const uint32_t kReset2[][2] = {
    { 0x3C600000, 0xFFFF0000 }, { 0x38630000, 0xFFFF0000 }, { 0x80030000, ~0u }, { 0x2C000000, ~0u },
    { 0x41820010, ~0u }, { 0x80030004, ~0u }, { 0x64038000, ~0u }, { 0x48000018, ~0u }, { 0x3C60CC00, ~0u },
    { 0x38633000, ~0u }, { 0x80030024, ~0u }, { 0x54000038, ~0u }, { 0x5403E8FE, ~0u }, { 0x4E800020, ~0u } };

const Build kBuilds[] = {
    { kReset0, (uint32_t)std::size(kReset0), 0, 0, 0 },
    { kReset1, (uint32_t)std::size(kReset1), 1, 0, 1 },   // (lis at 0, its low half in the lwz at 1)
    { kReset2, (uint32_t)std::size(kReset2), 2, 0, 1 },
};

bool Matches(uint32_t f, const Build& b)
{
    for (uint32_t i = 0; i < b.n; i++)
        if ((Read32(f + 4 * i) & b.words[i][1]) != b.words[i][0]) return false;
    return true;
}

struct
{
    int build = -2;      // (-2: not looked at yet; -1: none, the game's own runs)
    uint32_t params = 0; // the boot parameters' {valid, code} (builds 1 and 2)
} s_reset;

} // namespace

// u32 OSGetResetCode(void)
PPC_OVERRIDE(OSGetResetCode)
{
    if (s_reset.build == -2)
    {
        s_reset.build = -1;
        const uint32_t f = GameAddr(GA::OSGetResetCode);
        for (int i = 0; f && !getenv("RECOMP_NO_NATIVE_OS") && i < (int)std::size(kBuilds); i++)
            if (Matches(f, kBuilds[i]))
            {
                s_reset.build = i;
                if (kBuilds[i].kind)
                    s_reset.params = (Read32(f + 4 * kBuilds[i].hi) << 16) +
                                     (uint32_t)(int16_t)(Read32(f + 4 * kBuilds[i].lo) & 0xFFFF);
                break;
            }
        LOG_INFO("native OS: OSGetResetCode {}", s_reset.build >= 0 ? "natively" : "stays the game's");
    }
    if (s_reset.build < 0)
    {
        PPC_ORIGINAL(OSGetResetCode);
        return;
    }
    if (kBuilds[s_reset.build].kind == 0)
        ctx.r[3] = Read8(0x800030E2) ? 0x80000000u : (PI_Read32(0x24) & ~7u) >> 3;   // (a reset the game made)
    else
        ctx.r[3] = Read32(s_reset.params) ? (Read32(s_reset.params + 4) | 0x80000000u) : PI_Read32(0x24) >> 3;
}
