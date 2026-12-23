// SPDX-License-Identifier: GPL-3.0-or-later
#include "code_shape.h"
#include "../sha256.h"

#include <algorithm>

namespace {

// Whether [f, f + bytes) stays in the memory f is in: main memory with its copies and the Wii's
// second memory, through each of their three address ranges, and the virtual memory window
// (kernel/memory.h). An address in none of them is left to the reader.
bool StaysInMemory(uint32_t f, uint32_t bytes)
{
    const uint64_t end = (uint64_t)f + bytes;
    if (f >= FAKE_VMEM_ADDR && f < 0x80000000u) return end <= 0x80000000ull;
    const uint32_t segment = f & 0xC0000000u, a = f & 0x3FFFFFFFu;
    if (segment == 0x40000000u) return end <= 0x100000000ull;
    if (a < MEM1_MAP_SIZE * MEM1_MIRRORS) return a + (uint64_t)bytes <= MEM1_MAP_SIZE * (uint64_t)MEM1_MIRRORS;
    if (a >= 0x10000000u && a < 0x10000000u + MEM2_SIZE) return a + (uint64_t)bytes <= 0x10000000ull + MEM2_SIZE;
    return end <= 0x100000000ull;
}

} // namespace

bool CodeIs(uint32_t f, const CodeShape& shape, uint32_t (*read)(uint32_t))
{
    if (!StaysInMemory(f, 4 * shape.words)) return false;
    // the calls first: most other functions have none at those words, and are told apart here
    // without hashing anything
    CodeRun run;
    for (const char* p = shape.vary; NextCodeRun(p, run);)
        for (uint32_t i = run.first; run.kind == 'b' && i <= run.last; i++)
            if ((read(f + 4 * i) & CodeRunMask('b')) != 0x48000001) return false;

    uint32_t w[kCodeShapeMaxWords];
    for (uint32_t i = 0; i < shape.words; i++) w[i] = read(f + 4 * i);
    for (const char* p = shape.vary; NextCodeRun(p, run);)
    {
        for (uint32_t i = run.first; i <= run.last; i++) w[i] &= CodeRunMask(run.kind);
        if (run.kind == 'u') std::sort(w + run.first, w + run.last + 1);
    }

    uint8_t bytes[4 * kCodeShapeMaxWords];
    for (uint32_t i = 0; i < shape.words; i++)
        for (int k = 0; k < 4; k++) bytes[4 * i + k] = (uint8_t)(w[i] >> (24 - 8 * k));
    Sha256 sha;
    sha.Add(bytes, 4 * (size_t)shape.words);
    const auto digest = sha.Digest();
    uint64_t hash[2] = {};
    for (int i = 0; i < 16; i++) hash[i / 8] = hash[i / 8] << 8 | digest[i];
    return hash[0] == shape.hash[0] && hash[1] == shape.hash[1];
}
