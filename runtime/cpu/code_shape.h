// SPDX-License-Identifier: GPL-3.0-or-later
// Recognising a function of the game by its code. The native layers (hw/, gx/, audio/, kernel/)
// do an SDK function's work themselves only when the game's copy is a build they know, and then
// read the function's own variables and calls from it. A known build is a CodeShape: how many
// words the function has, which of them differ from game to game and in what way, and a hash of
// all the rest. tools/code_shape.py is the same in Python (it names functions at build time).
#pragma once
#include "../kernel/memory.h"

#include <cstdint>

// The words that vary are listed as "<word>[-<word>]<kind>", in order, with a space between:
//   b  a call (bl) to anywhere
//   h  the low 16 bits vary (a small-data offset, half of an address)
//   s  the low 16 bits and the base register vary (small data reached from r13 or r2)
//   d  the low 16 bits and the target register vary
//   n  the low 4 bits vary
//   x  the whole word varies (the caller looks at it)
//   u  these words are fixed, but come in any order
// Every other word is the same in each game with this build.
struct CodeRun
{
    uint32_t first = 0, last = 0;
    char kind = 0;
};

constexpr uint32_t kCodeShapeMaxWords = 640;
constexpr uint32_t kCodeShapeMaxOrder = 8;   // the longest "u" run

// The bits of a word that are compared, by its kind; 0xFFFFFFFF for "u", 1 for a kind there isn't
constexpr uint32_t CodeRunMask(char kind)
{
    switch (kind)
    {
    case 'b': return 0xFC000003;
    case 'h': return 0xFFFF0000;
    case 's': return 0xFFE00000;
    case 'd': return 0xFC1F0000;
    case 'n': return 0xFFFFFFF0;
    case 'x': return 0;
    case 'u': return 0xFFFFFFFF;
    default: return 1;
    }
}

// The next run of a list; false at its end (or at something that isn't one: CodeVaryIsValid)
constexpr bool NextCodeRun(const char*& p, CodeRun& run)
{
    const auto number = [&](uint32_t& n) {
        if (*p < '0' || *p > '9') return false;
        for (n = 0; *p >= '0' && *p <= '9'; p++) n = n * 10 + (uint32_t)(*p - '0');
        return true;
    };
    while (*p == ' ') p++;
    if (!number(run.first)) return false;
    run.last = run.first;
    if (*p == '-')
    {
        p++;
        if (!number(run.last)) return false;
    }
    if (!*p) return false;
    run.kind = *p++;
    return true;
}

// Whether a list can be used: known kinds, in order, inside the function
constexpr bool CodeVaryIsValid(uint32_t words, const char* vary)
{
    CodeRun run;
    uint32_t next = 0;
    while (NextCodeRun(vary, run))
    {
        if (CodeRunMask(run.kind) == 1 || run.first < next || run.last < run.first || run.last >= words) return false;
        if (run.kind == 'u' && (run.last == run.first || run.last - run.first >= kCodeShapeMaxOrder)) return false;
        next = run.last + 1;
    }
    return *vary == 0 && words > 0 && words <= kCodeShapeMaxWords;
}

struct CodeShape
{
    uint32_t words;      // the function's length
    const char* vary;    // the words that vary (above)
    uint64_t hash[2];    // the first 128 bits of the SHA-256 of its words, big-endian, the varying bits 0

    // (checked while compiling: a list that isn't valid is an error)
    consteval CodeShape(uint32_t n, const char* v, uint64_t hi, uint64_t lo) : words(n), vary(v), hash{ hi, lo }
    {
        if (!CodeVaryIsValid(n, v)) throw "a CodeShape's list of varying words is wrong";
    }
};

// Whether the function at f has this shape. read: how a word of the code is read (a game that
// runs its code from virtual memory needs more than a plain Read32). A function that would go on
// past the end of its memory hasn't.
bool CodeIs(uint32_t f, const CodeShape& shape, uint32_t (*read)(uint32_t) = Read32);
