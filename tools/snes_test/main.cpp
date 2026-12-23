// SPDX-License-Identifier: GPL-3.0-or-later
// recomparch_snes_test: the SNES's cartridges (runtime/snes/snes_cartridge.c).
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
    const int16_t s[4] = {9, -1000, 3096, 9};
    Check(snes_smooth(0, s) == -1000 && snes_smooth(2048, s) == 1048 && snes_smooth(4095, s) == 3095, "the stand-in for the sound chip's smoothing", 0);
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
    TestRecipes();
    TestDamaged();
    printf(g_failed ? "%d of %d checks FAILED\n" : "all SNES cartridge tests passed%.0d (%d checks)\n", g_failed, g_checks);
    return g_failed ? 1 : 0;
}
