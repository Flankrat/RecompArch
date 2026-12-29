// SPDX-License-Identifier: GPL-3.0-or-later
// recomparch_n3ds_test: checks the start of the Nintendo 3DS family (runtime/n3ds) without a game:
//   cpu_test.cpp     the ARM11's own instructions (ARMv6 media, LDREX/STREX, VFPv2), by worked
//                    examples and, for floating point, against the PC's own arithmetic
//   loader_test.cpp  game files made up on the spot: a card image, a program, homebrew, and every
//                    kind of file that has to be refused
//   rules_test.cpp   what the family decides without the console: the lower screen, Stop, a game's library, which graphics card
// Exit code 0: every check passed.
#include "n3ds_test.h"

namespace
{
int s_checks = 0, s_failures = 0;
}
void N3dsCheck(bool ok, const std::string& what)
{
    s_checks++;
    if (ok) return;
    if (++s_failures <= 50) std::printf("FAIL: %s\n", what.c_str());
}

int main()
{
    CpuSuite();
    LoaderSuite();
    RulesSuite();
    std::printf("recomparch_n3ds_test: %d checks, %d failed\n", s_checks, s_failures);
    return s_failures ? 1 : 0;
}
