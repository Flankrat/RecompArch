// SPDX-License-Identifier: GPL-3.0-or-later
// recomparch_snes_test: the SNES's cartridges (runtime/snes/snes_cartridge.c), and how runtime/snes/snes_smooth.c
// passes the sound chip's position on (the smoothing itself: smooth4_test.c).
//   1. known places of each wiring, written down by hand
//   2. made-up cartridges: C and Python (tools/snes/cartridge.py, which the recompiler uses) say the same
//   3. damaged and random files: nothing is read outside of them (run it with an address sanitizer)
#include "snes/snes_cartridge.h"
#include "snes/snes_smooth.h"
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <memory>
#include <vector>

struct Place { uint32_t address; int kind; uint32_t offset; };
struct Recipe
{
    uint32_t skip, size, at;
    const int* fields;
    int field_count, good;
    uint32_t told[8];
    const char* title;
    const Place* places;
    int place_count;
};
#include "snes_recipes.inc" // made by tools/snes_test/make_tests.py

static int g_failed = 0, g_checks = 0;
static void Check(bool ok, const char* what, int n)
{
    g_checks++;
    if (!ok && ++g_failed <= 20)
        printf("FAILED: %s (%d)\n", what, n);
}

static std::vector<uint8_t> Make(const Recipe& r) // as make() in make_tests.py
{
    std::vector<uint8_t> file(r.skip + r.size);
    for (uint32_t k = 0; k < r.size; k++)
        file[r.skip + k] = (uint8_t)((k & 0xFFFF) >> 8);
    for (int k = 0; k < r.field_count; k++)
        file[(size_t)((int64_t)r.skip + r.at + r.fields[2 * k])] = (uint8_t)r.fields[2 * k + 1];
    return file;
}

static void TestKnownPlaces()
{
    struct { SnesMap map; uint32_t size, ram, address; SnesPlace kind; uint32_t offset; } known[] = {
        {SNES_MAP_LOROM, 0x100000, 0x2000, 0x008000, SNES_PLACE_ROM, 0},       {SNES_MAP_LOROM, 0x100000, 0x2000, 0x01FFFF, SNES_PLACE_ROM, 0xFFFF},
        {SNES_MAP_LOROM, 0x100000, 0x2000, 0x808000, SNES_PLACE_ROM, 0},       {SNES_MAP_LOROM, 0x100000, 0x2000, 0x208000, SNES_PLACE_ROM, 0},
        {SNES_MAP_LOROM, 0x100000, 0x2000, 0x700000, SNES_PLACE_RAM, 0},       {SNES_MAP_LOROM, 0x100000, 0x2000, 0x702001, SNES_PLACE_RAM, 1},
        {SNES_MAP_LOROM, 0x100000, 0x2000, 0x002100, SNES_PLACE_NONE, 0},      {SNES_MAP_LOROM, 0x100000, 0x2000, 0x7E8000, SNES_PLACE_NONE, 0},
        {SNES_MAP_LOROM, 0x100000, 0, 0x700000, SNES_PLACE_NONE, 0},           {SNES_MAP_LOROM, 0x400000, 0, 0xFFFFFF, SNES_PLACE_ROM, 0x3FFFFF},
        {SNES_MAP_HIROM, 0x200000, 0x2000, 0xC00000, SNES_PLACE_ROM, 0},       {SNES_MAP_HIROM, 0x200000, 0x2000, 0x00FFC0, SNES_PLACE_ROM, 0xFFC0},
        {SNES_MAP_HIROM, 0x200000, 0x2000, 0x410000, SNES_PLACE_ROM, 0x10000}, {SNES_MAP_HIROM, 0x200000, 0x2000, 0x306000, SNES_PLACE_RAM, 0},
        {SNES_MAP_HIROM, 0x200000, 0x2000, 0x006000, SNES_PLACE_NONE, 0},      {SNES_MAP_HIROM, 0x300000, 0, 0xF00000, SNES_PLACE_ROM, 0x200000},
        {SNES_MAP_EXHIROM, 0x600000, 0x2000, 0xC00000, SNES_PLACE_ROM, 0},     {SNES_MAP_EXHIROM, 0x600000, 0x2000, 0x00FFC0, SNES_PLACE_ROM, 0x40FFC0},
        {SNES_MAP_EXHIROM, 0x600000, 0x2000, 0x400000, SNES_PLACE_ROM, 0x400000}, {SNES_MAP_EXHIROM, 0x600000, 0x2000, 0x806000, SNES_PLACE_RAM, 0},
    };
    int n = 0;
    for (const auto& k : known)
    {
        SnesCartridge c = {};
        c.map = k.map, c.size = k.size, c.ram_size = k.ram;
        uint32_t offset;
        const SnesPlace kind = snes_cartridge_place(&c, k.address, &offset);
        Check(kind == k.kind && offset == k.offset, "a known place", n++);
    }
    // Super FX, from the mappings in MesenCE's Gsu constructor (b21adf2), written down by hand: 2 MB (Super FX 2, nothing at
    // 80-FF), 1 MB (Super FX 1: 80-BF, C0-DF and F0-F1 repeat), 4 MB (80-BF from 2 MB on); 32 KB of the chip's RAM, 4 KB once
    struct { uint32_t size, ram, address; SnesPlace kind; uint32_t offset; } fx[] = {
        {0x200000, 0x8000, 0x008000, SNES_PLACE_ROM, 0},        {0x200000, 0x8000, 0x3FFFFF, SNES_PLACE_ROM, 0x1FFFFF},
        {0x200000, 0x8000, 0x400000, SNES_PLACE_ROM, 0},        {0x200000, 0x8000, 0x5FFFFF, SNES_PLACE_ROM, 0x1FFFFF},
        {0x200000, 0x8000, 0x013000, SNES_PLACE_NONE, 0},       {0x200000, 0x8000, 0x006000, SNES_PLACE_RAM, 0},
        {0x200000, 0x8000, 0xBE7FFF, SNES_PLACE_RAM, 0x1FFF},   {0x200000, 0x8000, 0x3F6000, SNES_PLACE_NONE, 0},
        {0x200000, 0x8000, 0x700000, SNES_PLACE_RAM, 0},        {0x200000, 0x8000, 0x71FFFF, SNES_PLACE_RAM, 0x7FFF},
        {0x200000, 0x8000, 0x808000, SNES_PLACE_NONE, 0},       {0x200000, 0x8000, 0xC00000, SNES_PLACE_NONE, 0},
        {0x200000, 0x8000, 0xF00000, SNES_PLACE_NONE, 0},       {0x200000, 0x8000, 0x600000, SNES_PLACE_NONE, 0},
        {0x100000, 0x8000, 0x808000, SNES_PLACE_ROM, 0},        {0x100000, 0x8000, 0xC00000, SNES_PLACE_ROM, 0},
        {0x100000, 0x8000, 0xDFFFFF, SNES_PLACE_ROM, 0xFFFFF},  {0x100000, 0x8000, 0xF00010, SNES_PLACE_RAM, 0x10},
        {0x100000, 0x8000, 0xE00000, SNES_PLACE_NONE, 0},       {0x100000, 0x8000, 0x208000, SNES_PLACE_ROM, 0}, /* wraps */
        {0x400000, 0x8000, 0x808000, SNES_PLACE_ROM, 0x200000}, {0x400000, 0x8000, 0xBFFFFF, SNES_PLACE_ROM, 0x3FFFFF},
        {0x400000, 0x8000, 0xC00000, SNES_PLACE_NONE, 0},       {0x200000, 0x1000, 0x007000, SNES_PLACE_RAM, 0},
        {0x200000, 0, 0x700000, SNES_PLACE_NONE, 0},            {0x200000, 0, 0x006000, SNES_PLACE_NONE, 0},
    };
    for (const auto& k : fx)
    {
        SnesCartridge c = {};
        c.map = SNES_MAP_LOROM, c.chip = SNES_CHIP_SUPERFX, c.size = k.size, c.ram_size = k.ram;
        uint32_t offset;
        const SnesPlace kind = snes_cartridge_place(&c, k.address, &offset);
        Check(kind == k.kind && offset == k.offset, "a known Super FX place", n++);
    }
    // Which Super FX cartridges the machine takes: a power-of-two program of 4 KB or more (MesenCE pads others, which isn't
    // modelled), 4 KB or more of the chip's RAM, LoROM wiring
    struct { uint32_t size, ram; SnesMap map; int taken; } take[] = {
        {0x200000, 0x8000, SNES_MAP_LOROM, 1}, {0x100000, 0x1000, SNES_MAP_LOROM, 1}, {0x80000, 0x10000, SNES_MAP_LOROM, 1},
        {0x180000, 0x8000, SNES_MAP_LOROM, 0}, {0x200000 + 0x1000, 0x8000, SNES_MAP_LOROM, 0}, {0x200000, 0x800, SNES_MAP_LOROM, 0},
        {0x200000, 0x8000, SNES_MAP_HIROM, 0}, {0x800, 0x8000, SNES_MAP_LOROM, 0},
    };
    for (const auto& k : take)
    {
        SnesCartridge c = {};
        c.map = k.map, c.chip = SNES_CHIP_SUPERFX, c.size = k.size, c.ram_size = k.ram;
        Check(snes_cartridge_known(&c) == k.taken, "a Super FX cartridge taken or refused", n++);
    }
    // SA-1 after a reset, from MesenCE's Sa1 (constructor, UpdatePrgRomMappings, UpdateSaveRamMappings) over BaseCartridge's
    // LoROM wiring, written down by hand: 4 MB with 32 KB of BW-RAM; 1 MB (the four 1 MB parts wrap) with 8 KB
    struct { uint32_t size, ram, address; SnesPlace kind; uint32_t offset; } sa1[] = {
        {0x400000, 0x8000, 0x008000, SNES_PLACE_ROM, 0},        {0x400000, 0x8000, 0x1FFFFF, SNES_PLACE_ROM, 0x0FFFFF},
        {0x400000, 0x8000, 0x208000, SNES_PLACE_ROM, 0x100000}, {0x400000, 0x8000, 0x808000, SNES_PLACE_ROM, 0x200000},
        {0x400000, 0x8000, 0xA08000, SNES_PLACE_ROM, 0x300000}, {0x400000, 0x8000, 0xBFFFFF, SNES_PLACE_ROM, 0x3FFFFF},
        {0x400000, 0x8000, 0xC00000, SNES_PLACE_ROM, 0},        {0x400000, 0x8000, 0xD01234, SNES_PLACE_ROM, 0x101234},
        {0x400000, 0x8000, 0xFFFFFF, SNES_PLACE_ROM, 0x3FFFFF}, {0x400000, 0x8000, 0x003000, SNES_PLACE_NONE, 0},
        {0x400000, 0x8000, 0x002200, SNES_PLACE_NONE, 0},       {0x400000, 0x8000, 0x006000, SNES_PLACE_RAM, 0},
        {0x400000, 0x8000, 0xBF7FFF, SNES_PLACE_RAM, 0x1FFF},   {0x400000, 0x8000, 0x400000, SNES_PLACE_RAM, 0},
        {0x400000, 0x8000, 0x4F9ABC, SNES_PLACE_RAM, 0x1ABC},   {0x400000, 0x8000, 0x500000, SNES_PLACE_NONE, 0},
        {0x400000, 0x8000, 0x508000, SNES_PLACE_ROM, 0x280000}, {0x400000, 0x8000, 0x7D8000, SNES_PLACE_ROM, 0x3E8000},
        {0x400000, 0x8000, 0x700000, SNES_PLACE_NONE, 0},       {0x400000, 0x8000, 0x7E8000, SNES_PLACE_NONE, 0},
        {0x100000, 0x2000, 0x208000, SNES_PLACE_ROM, 0},        {0x100000, 0x2000, 0x80FFFF, SNES_PLACE_ROM, 0x7FFF},
        {0x100000, 0x2000, 0xF00000, SNES_PLACE_ROM, 0},        {0x100000, 0x2000, 0x427FFF, SNES_PLACE_RAM, 0x1FFF},
        // 1.5 MB is 1 MB and 512 KB, 3 MB is 2 MB and 1 MB: the smaller chip repeats (bsnes: SA1::ROM::read, Bus::mirror)
        {0x180000, 0x2000, 0xD7FFFF, SNES_PLACE_ROM, 0x17FFFF}, {0x180000, 0x2000, 0xD81234, SNES_PLACE_ROM, 0x101234},
        {0x180000, 0x2000, 0xE00000, SNES_PLACE_ROM, 0},        {0x180000, 0x2000, 0xF81234, SNES_PLACE_ROM, 0x101234},
        {0x180000, 0x2000, 0x31FFFF, SNES_PLACE_ROM, 0x10FFFF}, {0x180000, 0x2000, 0x808000, SNES_PLACE_ROM, 0},
        {0x300000, 0x2000, 0xE01234, SNES_PLACE_ROM, 0x201234}, {0x300000, 0x2000, 0xF01234, SNES_PLACE_ROM, 0x201234},
        {0x300000, 0x2000, 0xFFFFFF, SNES_PLACE_ROM, 0x2FFFFF}, {0x300000, 0x2000, 0xA08000, SNES_PLACE_ROM, 0x200000},
        {0x300000, 0x2000, 0x618000, SNES_PLACE_ROM, 0x208000}, {0x300000, 0x2000, 0x3FFFFF, SNES_PLACE_ROM, 0x1FFFFF},
    };
    for (const auto& k : sa1)
    {
        SnesCartridge c = {};
        c.map = SNES_MAP_LOROM, c.chip = SNES_CHIP_SA1, c.size = k.size, c.ram_size = k.ram;
        uint32_t offset;
        const SnesPlace kind = snes_cartridge_place(&c, k.address, &offset);
        Check(kind == k.kind && offset == k.offset, "a known SA-1 place", n++);
    }
    // Which SA-1 cartridges the machine takes: a program of 32 KB or more in one chip or two, 4 KB or more of BW-RAM, LoROM wiring
    struct { uint32_t size, ram; SnesMap map; int taken; } take_sa1[] = {
        {0x400000, 0x8000, SNES_MAP_LOROM, 1}, {0x8000, 0x1000, SNES_MAP_LOROM, 1},  {0x300000, 0x8000, SNES_MAP_LOROM, 1},
        {0x180000, 0x8000, SNES_MAP_LOROM, 1}, {0x380000, 0x8000, SNES_MAP_LOROM, 0}, {0x101000, 0x8000, SNES_MAP_LOROM, 0},
        {0x400000, 0x800, SNES_MAP_LOROM, 0},  {0x400000, 0, SNES_MAP_LOROM, 0},     {0x400000, 0x8000, SNES_MAP_HIROM, 0},
        {0x4000, 0x2000, SNES_MAP_LOROM, 0},
    };
    for (const auto& k : take_sa1)
    {
        SnesCartridge c = {};
        c.map = k.map, c.chip = SNES_CHIP_SA1, c.size = k.size, c.ram_size = k.ram;
        Check(snes_cartridge_known(&c) == k.taken, "an SA-1 cartridge taken or refused", n++);
    }
    // S-DD1, SPC7110 and OBC1 after a reset, written down by hand from the descriptions of their boards (S-DD1: 4 MB parts of 1 MB
    // at C0-FF, LoROM below; SPC7110: 1 MB of program at C0-CF, 1 MB parts of the data behind it at D0-FF)
    struct { SnesChip chip; uint32_t size, ram, address; SnesPlace kind; uint32_t offset; } more[] = {
        {SNES_CHIP_SDD1, 0x400000, 0, 0x008000, SNES_PLACE_ROM, 0},             {SNES_CHIP_SDD1, 0x400000, 0, 0x3FFFFF, SNES_PLACE_ROM, 0x1FFFFF},
        {SNES_CHIP_SDD1, 0x400000, 0, 0x808000, SNES_PLACE_ROM, 0},             {SNES_CHIP_SDD1, 0x400000, 0, 0xC01234, SNES_PLACE_ROM, 0x1234},
        {SNES_CHIP_SDD1, 0x400000, 0, 0xFFFFFF, SNES_PLACE_ROM, 0x3FFFFF},      {SNES_CHIP_SDD1, 0x400000, 0, 0x006000, SNES_PLACE_NONE, 0},
        {SNES_CHIP_SDD1, 0x400000, 0, 0x408000, SNES_PLACE_NONE, 0},            {SNES_CHIP_SDD1, 0x400000, 0, 0x700000, SNES_PLACE_NONE, 0},
        {SNES_CHIP_SDD1, 0x600000, 0x2000, 0x006010, SNES_PLACE_RAM, 0x10},     {SNES_CHIP_SDD1, 0x600000, 0x2000, 0xBF7FFF, SNES_PLACE_RAM, 0x1FFF},
        {SNES_CHIP_SDD1, 0x600000, 0x2000, 0x732001, SNES_PLACE_RAM, 1},        {SNES_CHIP_SDD1, 0x600000, 0x2000, 0x740000, SNES_PLACE_NONE, 0},
        {SNES_CHIP_SDD1, 0x600000, 0x2000, 0x004804, SNES_PLACE_NONE, 0},       {SNES_CHIP_SDD1, 0x600000, 0x2000, 0xF00001, SNES_PLACE_ROM, 0x300001},
        {SNES_CHIP_SPC7110, 0x300000, 0x2000, 0x00FFC0, SNES_PLACE_ROM, 0xFFC0}, {SNES_CHIP_SPC7110, 0x300000, 0x2000, 0x8F8000, SNES_PLACE_ROM, 0xF8000},
        {SNES_CHIP_SPC7110, 0x300000, 0x2000, 0xC01234, SNES_PLACE_ROM, 0x1234}, {SNES_CHIP_SPC7110, 0x300000, 0x2000, 0xD01234, SNES_PLACE_ROM, 0x101234},
        {SNES_CHIP_SPC7110, 0x300000, 0x2000, 0xE01234, SNES_PLACE_ROM, 0x201234}, {SNES_CHIP_SPC7110, 0x500000, 0x2000, 0xFFFFFF, SNES_PLACE_ROM, 0x3FFFFF},
        {SNES_CHIP_SPC7110, 0x300000, 0x2000, 0x006000, SNES_PLACE_RAM, 0},     {SNES_CHIP_SPC7110, 0x300000, 0x2000, 0x500000, SNES_PLACE_NONE, 0},
        {SNES_CHIP_SPC7110, 0x300000, 0x2000, 0x410000, SNES_PLACE_NONE, 0},    {SNES_CHIP_SPC7110, 0x300000, 0, 0x306000, SNES_PLACE_NONE, 0},
        {SNES_CHIP_OBC1, 0x200000, 0x2000, 0x007FF0, SNES_PLACE_RAM, 0x1FF0},   {SNES_CHIP_OBC1, 0x200000, 0x2000, 0x018000, SNES_PLACE_ROM, 0x8000},
        {SNES_CHIP_OBC1, 0x200000, 0x2000, 0x700010, SNES_PLACE_RAM, 0x10},
    };
    for (const auto& k : more)
    {
        SnesCartridge c = {};
        c.map = k.chip == SNES_CHIP_SPC7110 ? SNES_MAP_HIROM : SNES_MAP_LOROM, c.chip = k.chip, c.size = k.size, c.ram_size = k.ram;
        uint32_t offset;
        const SnesPlace kind = snes_cartridge_place(&c, k.address, &offset);
        Check(kind == k.kind && offset == k.offset, "a known S-DD1, SPC7110 or OBC1 place", n++);
        Check(snes_cartridge_known(&c), "such a cartridge taken", n);
    }
    struct { SnesChip chip; uint32_t size, ram; SnesMap map; } refused[] = {
        {SNES_CHIP_SDD1, 0x400000, 0x2000, SNES_MAP_HIROM},    {SNES_CHIP_SDD1, 0x700000, 0x2000, SNES_MAP_LOROM},    {SNES_CHIP_SDD1, 0x400000, 0x800, SNES_MAP_LOROM},
        {SNES_CHIP_SPC7110, 0x300000, 0x2000, SNES_MAP_LOROM}, {SNES_CHIP_SPC7110, 0x100000, 0x2000, SNES_MAP_HIROM}, {SNES_CHIP_SPC7110, 0x301000, 0x2000, SNES_MAP_HIROM},
        {SNES_CHIP_OBC1, 0x200000, 0, SNES_MAP_LOROM},         {SNES_CHIP_DSP, 0x100000, 0x2000, SNES_MAP_LOROM},     {SNES_CHIP_CX4, 0x200000, 0x2000, SNES_MAP_LOROM},
    };
    for (const auto& k : refused)
    {
        SnesCartridge c = {};
        c.map = k.map, c.chip = k.chip, c.size = k.size, c.ram_size = k.ram;
        Check(!snes_cartridge_known(&c), "a cartridge refused", n++);
    }
}

static void TestSmooth()
{
    static SnesSmooth w;
    snes_smooth_prepare(&w);
    const int16_t s[4] = {-3000, 12000, -8000, 20000}, back[4] = {20000, -8000, 12000, -3000};
    int32_t seen = 0;
    for (uint32_t p = 0; p < 4096; p++)
    {
        const int32_t v = snes_smooth(&w, p, s);
        Check(v == smooth4_apply(&w, s, (uint8_t)(p / 16)) && v == snes_smooth(&w, 4095 - p, back), "smoothing: the position", (int)p);
        seen += p && v != snes_smooth(&w, p - 1, s);
    }
    Check(seen > 200, "smoothing: it moves with the position", seen);
}

static void TestRecipes()
{
    int n = 0;
    for (const Recipe& r : recipes)
    {
        const std::vector<uint8_t> file = Make(r);
        SnesCartridge c;
        Check(snes_cartridge_read(file.data(), file.size(), &c) == r.good, "is it a game?", n);
        const uint32_t told[8] = {(uint32_t)c.map, (uint32_t)c.chip, c.ram_size, c.battery, c.fast, c.pal, c.checksum_ok, c.reset};
        if (r.good)
        {
            Check(!memcmp(told, r.told, sizeof told), "what the header says", n);
            Check(!strcmp(c.title, r.title), "the title", n);
            Check(c.size == r.size && c.skip == r.skip, "the size", n);
        }
        for (int k = 0; k < r.place_count; k++)
        {
            uint32_t offset;
            const SnesPlace kind = snes_cartridge_place(&c, r.places[k].address, &offset);
            Check((int)kind == r.places[k].kind && offset == r.places[k].offset, "a place", n);
            Check(kind != SNES_PLACE_ROM || offset < c.size, "a place outside of the file", n);
        }
        n++;
    }
}

static void TestDamaged()
{
    uint32_t rnd = 1, read = 0;
    for (int n = 0; n < 300; n++)
    {
        auto next = [&] { return rnd = rnd * 1664525u + 1013904223u, rnd >> 8; };
        const size_t size = n < 40 ? (size_t)n * 0x1001 : 0x7F00 + next() % 0x20000;
        std::unique_ptr<uint8_t[]> file(new uint8_t[size + 1]); // its own block, so that a sanitizer sees a step too far
        for (size_t k = 0; k < size; k++)
            file[k] = (uint8_t)next();
        SnesCartridge c;
        if (!snes_cartridge_read(file.get(), size, &c))
            continue;
        read++;
        for (int k = 0; k < 200; k++)
        {
            uint32_t offset;
            const SnesPlace kind = snes_cartridge_place(&c, next(), &offset);
            Check(kind == SNES_PLACE_ROM ? offset + c.skip < size : kind != SNES_PLACE_RAM || offset < c.ram_size, "a place in a random file", n);
        }
    }
    SnesCartridge c;
    Check(!snes_cartridge_read(nullptr, 0, &c), "an empty file", 0);
    printf("300 random files: %u taken for a game\n", read);
}

int main()
{
    TestKnownPlaces();
    TestSmooth();
    TestRecipes();
    TestDamaged();
    printf(g_failed ? "%d of %d checks FAILED\n" : "all SNES cartridge tests passed%.0d (%d checks)\n", g_failed, g_checks);
    return g_failed ? 1 : 0;
}
