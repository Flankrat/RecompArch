// SPDX-License-Identifier: GPL-3.0-or-later
// Shared by the suites of recomparch_n3ds_test (tools/n3ds_test/main.cpp).
#pragma once
#include <cstdint>
#include <cstdio>
#include <string>

// Counts one check; prints `what` when it failed
void N3dsCheck(bool ok, const std::string& what);

inline std::string Hex(uint64_t v)
{
    char text[24];
    std::snprintf(text, sizeof text, "0x%llX", (unsigned long long)v);
    return text;
}
inline void N3dsEqual(uint64_t got, uint64_t want, const std::string& what)
{
    N3dsCheck(got == want, got == want ? std::string() : what + ": got " + Hex(got) + ", want " + Hex(want));
}
inline void N3dsEqualText(const std::string& got, const std::string& want, const std::string& what)
{
    N3dsCheck(got == want, got == want ? std::string() : what + ": got \"" + got + "\", want \"" + want + "\"");
}

// The same "random" numbers on every machine
struct N3dsRandom
{
    uint64_t state = 0x3D5;
    uint32_t Next()
    {
        state = state * 6364136223846793005ull + 1442695040888963407ull;
        return (uint32_t)((state ^ state >> 29) >> 24);
    }
    uint64_t Next64()
    {
        const uint64_t high = Next();
        return high << 32 | Next();
    }
};

void CpuSuite();      // cpu_test.cpp
void LoaderSuite();   // loader_test.cpp
void RulesSuite();    // rules_test.cpp
