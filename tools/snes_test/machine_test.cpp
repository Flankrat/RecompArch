// SPDX-License-Identifier: GPL-3.0-or-later
// recomparch_snes_machine_test: a whole SNES (runtime/retro_mesen) with two programs of our own, one for each
// processor, written here as bytes: picture, memory transfer, interrupt, pad, save, time and sound. No game file, no
// file from a console. The sound program is put into its memory directly (see snes_machine_load_sound).
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <initializer_list>
#include <vector>
#include "snes_machine.h"

static int g_bad, g_done;
#define CHECK(x, ...) (g_done++, (x) ? 0 : (g_bad++, printf("FAILED line %d: %s: ", __LINE__, #x), printf(__VA_ARGS__), puts("")))

struct Rom
{
    std::vector<uint8_t> bytes = std::vector<uint8_t>(0x8000, 0xEA);
    uint32_t at = 0;
    void To(uint32_t address) { at = address - 0x8000; }
    void Put(std::initializer_list<int> b) { for (int v : b) bytes[at++] = (uint8_t)v; }
    void Set(int reg, int v) { Put({0xA9, v, 0x8D, reg & 255, reg >> 8}); } // LDA #v, STA reg
};

static std::vector<uint8_t> OwnGame(bool ask_sound)
{
    Rom r;
    r.To(0x8000);
    r.Put({0x78, 0x18, 0xFB, 0xC2, 0x10, 0xE2, 0x20}); // SEI, CLC, XCE, REP #10, SEP #20: 16-bit X and Y, 8-bit A
    r.Put({0xA2, 0xFF, 0x1F, 0x9A});                   // LDX #1FFF, TXS
    r.Set(0x2100, 0x80);                               // picture off
    r.Set(0x2121, 0), r.Set(0x2122, 0x00), r.Set(0x2122, 0x7C), r.Set(0x2122, 0x1F), r.Set(0x2122, 0x00); // 0 blue, 1 red
    r.Set(0x2115, 0x80);                               // VRAM: next word after the upper byte
    r.Set(0x2116, 0x08), r.Set(0x2117, 0x10);          // word 1008: picture 1 of the set at 1000
    r.Set(0x4300, 0x01), r.Set(0x4301, 0x18);          // transfer 0: pairs to 2118, 2119
    r.Set(0x4302, 0x00), r.Set(0x4303, 0x90), r.Set(0x4304, 0x00); // from 00:9000
    r.Set(0x4305, 16), r.Set(0x4306, 0);
    r.Set(0x420B, 1);
    r.Set(0x2116, 98), r.Set(0x2117, 0);               // column 2, row 3 of the map at 0
    r.Set(0x2118, 1), r.Set(0x2119, 0);
    r.Set(0x2105, 0), r.Set(0x2107, 0), r.Set(0x210B, 1), r.Set(0x212C, 1);
    r.Put({0xA9, 0x5A, 0x8F, 0x34, 0x12, 0x70});       // LDA #5A, STA 70:1234: the save
    r.Set(0x2100, 0x0F), r.Set(0x4200, 0x81);          // picture on; interrupt and pads once a picture
    const uint32_t loop = r.at;
    r.Put({0xCB});                                     // WAI
    if (ask_sound)
        r.Put({0xA5, 0x10, 0x8D, 0x40, 0x21, 0xAD, 0x41, 0x21, 0x85, 0x14}); // LDA 10, STA 2140, LDA 2141, STA 14
    r.Put({0xE6, 0x16, 0x80, 0});                      // INC 16, BRA loop
    r.bytes[r.at - 1] = (uint8_t)(loop - r.at);
    r.To(0x8800); // the interrupt: count, wait until the pads are read, keep them
    r.Put({0x48, 0xE6, 0x10, 0xAD, 0x12, 0x42, 0x4A, 0x90, 0xFA, 0xAD, 0x12, 0x42, 0x4A, 0xB0, 0xFA}); // PHA, INC 10, LDA 4212, LSR ...
    r.Put({0xAD, 0x18, 0x42, 0x85, 0x12, 0xAD, 0x19, 0x42, 0x85, 0x13, 0x68, 0x40}); // LDA 4218, STA 12, ..., PLA, RTI
    r.To(0x9000);
    for (int i = 0; i < 8; i++)
        r.Put({0xFF, 0x00});
    r.To(0xFFC0);
    for (int i = 0; i < 21; i++)
        r.Put({"RECOMPARCH TEST      "[i]});
    r.Put({0x20, 0x02, 0x05, 0x03, 0x01, 0x00, 0x00, 0xFF, 0xFF, 0x00, 0x00}); // map, RAM with battery, 32 KB, 8 KB, checksum
    r.To(0xFFEA), r.Put({0x00, 0x88});
    r.To(0xFFFC), r.Put({0x00, 0x80});
    uint32_t sum = 0;
    for (uint8_t b : r.bytes)
        sum += b;
    r.To(0xFFDC), r.Put({(int)(~sum & 255), (int)(~sum >> 8 & 255), (int)(sum & 255), (int)(sum >> 8 & 255)});
    return r.bytes;
}

static std::vector<uint8_t> OwnSound() // for 0200 to 0408
{
    std::vector<uint8_t> p;
    auto chip = [&](int reg, int v) { for (int b : {0x8F, reg, 0xF2, 0x8F, v, 0xF3}) p.push_back((uint8_t)b); };
    const int set[][2] = {{0x6C, 0x20}, {0x5C, 0}, {0x0C, 0x7F}, {0x1C, 0x7F}, {0x2C, 0}, {0x3C, 0}, {0x4D, 0}, {0x3D, 0}, {0x2D, 0},
                          {0x5D, 3}, {0x00, 0x7F}, {0x01, 0x40}, {0x02, 0}, {0x03, 0x10}, {0x04, 0}, {0x05, 0}, {0x07, 0x7F}, {0x4C, 1}};
    for (auto& s : set)
        chip(s[0], s[1]);
    for (int b : {0xE4, 0xF4, 0xBC, 0xC4, 0xF5, 0x2F, 0xF9}) // port 0 plus one goes to port 1, for ever
        p.push_back((uint8_t)b);
    p.resize(0x100);
    for (int b : {0, 4, 0, 4})
        p.push_back((uint8_t)b);
    p.resize(0x200);
    for (int b : {0xC3, 0x77, 0x77, 0x77, 0x77, 0x88, 0x88, 0x88, 0x88}) // 8 samples up, 8 down, again and again
        p.push_back((uint8_t)b);
    return p;
}

int main(int argc, char** argv)
{
    const char* why = nullptr;
    const uint16_t none[2] = {0, 0}, held[2] = {SNES_START | SNES_A, 0};
    const std::vector<uint8_t> game = OwnGame(true), quiet = OwnGame(false), sound = OwnSound();

    SnesMachine* m = snes_machine_new(game.data(), game.size(), &why);
    CHECK(m && !why, "%s", why ? why : "");
    if (!m)
        return 1;
    snes_machine_load_sound(m, 0x200, sound.data(), (uint32_t)sound.size(), 0x200);
    std::vector<int16_t> heard;
    uint64_t start = 0;
    for (int k = 0; k < 120; k++)
    {
        if (k == 60)
            start = snes_machine_clock(m);
        CHECK(snes_machine_frame(m, k < 30 ? none : held) == SNES_RUN_OK, "picture %d", k);
        uint32_t n;
        const int16_t* s = snes_machine_sound(m, &n);
        heard.insert(heard.end(), s, s + 2 * n);
        if (k == 29)
            CHECK(!snes_machine_peek(m, 0x7E0012) && !snes_machine_peek(m, 0x7E0013), "a button without a finger");
    }
    const uint64_t each = (snes_machine_clock(m) - start) / 60;
    CHECK(each > 357340 && each < 357380, "%llu clocks a picture", (unsigned long long)each); // 262 lines of 1364, 4 less every second

    uint32_t w, h, red = 0, blue = 0, placed = 0;
    const uint16_t* p = snes_machine_picture(m, &w, &h);
    CHECK(w == 256 && h == 239, "%u x %u", w, h);
    for (uint32_t i = 0; i < w * h; i++)
    {
        red += p[i] == 0x001F, blue += p[i] == 0x7C00;
        // column 2 is points 16 to 23; row 3 is lines 24 to 31, the first line shown is 1, and 7 empty ones are above
        placed += p[i] == 0x001F && i % w / 8 == 2 && i / w >= 30 && i / w < 38;
    }
    CHECK(red == 64 && placed == 64, "%u red points, %u in place", red, placed);
    CHECK(blue == 256 * 224 - 64, "%u blue points", blue);

    const uint8_t shown = snes_machine_peek(m, 0x7E0010), rounds = snes_machine_peek(m, 0x7E0016);
    CHECK(shown >= 118 && shown <= 120, "%u interrupts", shown);
    CHECK(rounds == shown || rounds + 1 == shown, "%u rounds, %u interrupts", rounds, shown);
    CHECK(snes_machine_peek(m, 0x7E0012) == 0x80 && snes_machine_peek(m, 0x7E0013) == 0x10, "pad %02X%02X", snes_machine_peek(m, 0x7E0013), snes_machine_peek(m, 0x7E0012));
    const uint8_t echo = snes_machine_peek(m, 0x7E0014); // answers the number of the round before: it had no time yet
    CHECK(echo == rounds || echo == (uint8_t)(rounds + 1), "the sound side answered %u in round %u", echo, rounds);
    uint32_t size;
    const uint8_t* save = snes_machine_save(m, &size);
    CHECK(size == 0x2000 && save[0x1234] == 0x5A && save[0x1235] == 0xFF, "save %u", size);

    CHECK(heard.size() / 2 > 63500 && heard.size() / 2 < 64300, "%zu sound frames in 2 seconds", heard.size() / 2);
    int top = 0, again = 0, louder = 0, turns = 0;
    const size_t from = heard.size() - 2 * 1600;
    for (size_t i = from; i + 32 < heard.size(); i += 2)
    {
        top = heard[i] > top ? heard[i] : top;
        again += heard[i] == heard[i + 32];
        louder += abs(heard[i]) >= abs(heard[i + 1]);
        turns += (heard[i] < 0) != (heard[i + 2] < 0);
    }
    CHECK(top > 8000, "loudest %d", top);
    CHECK(again == 1584 && turns >= 197 && turns <= 199, "2,000 a second: %d of 1584 the same 16 later, %d turns", again, turns);
    CHECK(louder == 1584, "left is louder: %d", louder);
    printf("%d pictures, %llu clocks each, loudest %d, %llu ports read early\n", 120, (unsigned long long)each, top, (unsigned long long)snes_machine_ports_early(m));
    if (argc > 1)
        if (FILE* f = fopen(argv[1], "wb"))
        {
            fprintf(f, "P6 %u %u 255\n", w, h);
            for (uint32_t i = 0; i < w * h; i++)
                fputc((p[i] & 31) << 3, f), fputc((p[i] >> 5 & 31) << 3, f), fputc((p[i] >> 10 & 31) << 3, f);
            fclose(f);
        }

    // the same again gives the same, bit for bit
    SnesMachine* twin = snes_machine_new(game.data(), game.size(), &why);
    snes_machine_load_sound(twin, 0x200, sound.data(), (uint32_t)sound.size(), 0x200);
    std::vector<int16_t> second;
    for (int k = 0; k < 120; k++)
    {
        snes_machine_frame(twin, k < 30 ? none : held);
        uint32_t n;
        const int16_t* s = snes_machine_sound(twin, &n);
        second.insert(second.end(), s, s + 2 * n);
    }
    CHECK(second == heard && snes_machine_clock(twin) == snes_machine_clock(m), "two runs differ");
    snes_machine_free(twin);
    snes_machine_free(m);

    // without a sound program: a game that never asks runs, one that asks gets the sentence
    m = snes_machine_new(quiet.data(), quiet.size(), &why);
    SnesRun got = SNES_RUN_OK;
    for (int k = 0; k < 20 && got == SNES_RUN_OK; k++)
        got = snes_machine_frame(m, none);
    CHECK(got == SNES_RUN_OK, "a silent game was refused");
    snes_machine_free(m);
    m = snes_machine_new(game.data(), game.size(), &why);
    for (int k = 0; k < 20 && got == SNES_RUN_OK; k++)
        got = snes_machine_frame(m, none);
    CHECK(got == SNES_RUN_NO_SOUND_START && strlen(snes_machine_words(got)) > 20, "%d", got);
    snes_machine_free(m);

    std::vector<uint8_t> nothing(0x8000, 0);
    CHECK(!snes_machine_new(nothing.data(), nothing.size(), &why) && why, "zeros were taken for a game");
    if (g_bad)
        printf("%d of %d checks FAILED\n", g_bad, g_done);
    else
        printf("all SNES machine tests passed (%d checks)\n", g_done);
    return g_bad != 0;
}
