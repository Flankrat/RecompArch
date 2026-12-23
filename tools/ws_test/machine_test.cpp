// SPDX-License-Identifier: GPL-3.0-or-later
// recomparch_ws_machine_test: a whole WonderSwan (runtime/retro_mesen, ws_machine.h) with a small program of our own:
// it starts without a start-up program, runs code from the cartridge, takes the picture interrupt, makes pictures and sound,
// plays the same way twice, and refuses bad files. No game file, no file from a console.
#include "ws_machine.h"
#include <cstdio>
#include <cstring>
#include <vector>

static int g_bad, g_done;
#define CHECK(x, ...) (g_done++, (x) ? 0 : (g_bad++, printf("FAILED line %d: %s: ", __LINE__, #x), printf(__VA_ARGS__), puts("")))

typedef std::vector<uint8_t> Bytes;

// Our program, at F000:0000 (the last 64 KB of a 256 KB cartridge):
//   no interrupts; DS = ES = SS = 0; SP = 2000; the picture interrupt (number 46h with base 40h) goes to `handler`;
//   word 0400 = 1234h; word 0406 = the flags after MUL; interrupts on; then for ever: word 0402 + 1.
//   handler: word 0404 + 1, acknowledges the interrupt, returns.
static Bytes Program(bool color)
{
    static const uint8_t code[] = {
        0xFA,                               // 00 cli
        0xB8, 0x00, 0x00,                   // 01 mov ax, 0
        0x8E, 0xD8, 0x8E, 0xC0, 0x8E, 0xD0, // 04 mov ds, ax / mov es, ax / mov ss, ax
        0xBC, 0x00, 0x20,                   // 0A mov sp, 2000h
        0xC7, 0x06, 0x18, 0x01, 0x3C, 0x00, // 0D mov word [46h*4], handler (offset 3Ch)
        0xC7, 0x06, 0x1A, 0x01, 0x00, 0xF0, // 13 mov word [46h*4+2], F000h
        0xC7, 0x06, 0x00, 0x04, 0x34, 0x12, // 19 mov word [0400], 1234h
        0xB8, 0x03, 0x00, 0xF7, 0xE0,       // 1F mov ax, 3 / mul ax
        0x9C, 0x8F, 0x06, 0x06, 0x04,       // 24 pushf / pop word [0406]: the flags the multiplication left
        0xB0, 0x40, 0xE6, 0xB0,             // 29 interrupt base 40h
        0xB0, 0xFF, 0xE6, 0xB6,             // 2D acknowledge all
        0xB0, 0x40, 0xE6, 0xB2,             // 31 only the picture interrupt
        0xFB,                               // 35 sti
        0xFF, 0x06, 0x02, 0x04,             // 36 loop: inc word [0402]
        0xEB, 0xFA,                         // 3A jmp loop
        0xFF, 0x06, 0x04, 0x04,             // 3C handler: inc word [0404]
        0x50, 0xB0, 0x40, 0xE6, 0xB6, 0x58, // 40 push ax / acknowledge it / pop ax
        0xCF,                               // 46 iret
    };
    Bytes rom(0x40000, 0xFF);
    memcpy(&rom[0x30000], code, sizeof code);
    // the header: jmp far F000:0000, then maker, Color or not, game number, version, ROM size, kept memory, flags, mapper, sum
    const uint8_t head[16] = {0xEA, 0x00, 0x00, 0x00, 0xF0, 0, 0, (uint8_t)color, 1, 0, 1, 0, 0, 0, 0, 0};
    memcpy(&rom[rom.size() - 16], head, 16);
    return rom;
}

static uint16_t Word(WsMachine* m, uint32_t a) { return (uint16_t)(ws_machine_peek(m, a) | ws_machine_peek(m, a + 1) << 8); }

static uint64_t Sum(const void* p, size_t n, uint64_t s = 14695981039346656037ull)
{
    for (const uint8_t *b = (const uint8_t*)p, *e = b + n; b < e; b++) s = (s ^ *b) * 1099511628211ull;
    return s;
}

// Plays `pictures` pictures and gives one check number for pictures, sound and memory.
static uint64_t Play(WsMachine* m, int pictures, uint64_t* pairs_total)
{
    uint64_t s = 7;
    *pairs_total = 0;
    for (int k = 0; k < pictures; k++)
    {
        ws_machine_frame(m, (uint16_t)(k & 1 ? WS_A : 0));
        s = Sum(ws_machine_picture(m), 224 * 144 * 2, s);
        uint32_t pairs = 0;
        const int16_t* snd = ws_machine_sound(m, &pairs);
        s = Sum(snd, pairs * 4, s);
        *pairs_total += pairs;
    }
    for (uint32_t a = 0; a < 0x4000; a++) { const uint8_t v = ws_machine_peek(m, a); s = Sum(&v, 1, s); }
    return s;
}

static void Runs(bool color)
{
    const Bytes rom = Program(color);
    const char* why = nullptr;
    WsMachine* m = ws_machine_new(rom.data(), rom.size(), nullptr, 0, &why);
    CHECK(m != nullptr, "color %d: %s", (int)color, why ? why : "?");
    if (!m) return;
    ws_machine_frame(m, 0);
    CHECK(Word(m, 0x400) == 0x1234, "color %d: word 0400 = %04X: the program didn't start at F000:0000", (int)color, Word(m, 0x400));
    // the console is always a Color (it plays both kinds), and the Color's V30MZ sets the zero flag after MUL (MesenCE's MulUnsigned)
    CHECK((Word(m, 0x406) & 0x40) != 0, "color %d: flags after MUL %04X: no zero flag", (int)color, Word(m, 0x406));
    const uint16_t a = Word(m, 0x402);
    ws_machine_frame(m, 0);
    const uint16_t b = Word(m, 0x402);
    CHECK(a != b, "color %d: the loop doesn't run (%04X)", (int)color, a);
    const uint16_t before = Word(m, 0x404);
    for (int k = 0; k < 10; k++) ws_machine_frame(m, 0);
    const int interrupts = (uint16_t)(Word(m, 0x404) - before);
    CHECK(interrupts == 10, "color %d: %d picture interrupts in 10 pictures", (int)color, interrupts);
    uint32_t pairs = 0;
    ws_machine_sound(m, &pairs);
    // 24000 pairs a second, 75.47 pictures a second: about 318 a picture
    CHECK(pairs >= 300 && pairs <= 340, "color %d: %u sound pairs in one picture", (int)color, pairs);
    CHECK(ws_machine_picture(m) != nullptr, "color %d: no picture", (int)color);
    CHECK(ws_machine_upright(m) == 0, "color %d: upright without the header's flag", (int)color);
    ws_machine_free(m);

    // the same file twice: the same pictures, sound and memory
    uint64_t p1 = 0, p2 = 0;
    WsMachine* x = ws_machine_new(rom.data(), rom.size(), nullptr, 0, &why);
    WsMachine* y = ws_machine_new(rom.data(), rom.size(), nullptr, 0, &why);
    CHECK(x && y, "color %d: second start", (int)color);
    if (x && y)
    {
        const uint64_t s1 = Play(x, 30, &p1), s2 = Play(y, 30, &p2);
        CHECK(s1 == s2 && p1 == p2, "color %d: two plays differ (%016llX %016llX)", (int)color, (unsigned long long)s1, (unsigned long long)s2);
    }
    ws_machine_free(x);
    ws_machine_free(y);
}

static void Refused(const Bytes& file, const char* what)
{
    const char* why = nullptr;
    WsMachine* m = ws_machine_new(file.empty() ? nullptr : file.data(), file.size(), nullptr, 0, &why);
    CHECK(m == nullptr && why != nullptr, "%s was taken", what);
    ws_machine_free(m);
}

static void BadFiles()
{
    Refused(Bytes(), "an empty file");
    Refused(Bytes(100, 0xEA), "a file of 100 bytes");
    Bytes rom = Program(true);
    Refused(Bytes(rom.begin(), rom.end() - 1), "a file one byte short");
    rom[rom.size() - 16] = 0x90;
    Refused(rom, "a file without the jump at its end");
    rom = Program(true);
    rom[rom.size() - 3] = 2;
    Refused(rom, "a cartridge of a kind we don't know");
}

int main()
{
    Runs(false);
    Runs(true);
    BadFiles();
    printf("%d of %d checks passed\n", g_done - g_bad, g_done);
    if (g_bad) return 1;
    puts("all WonderSwan machine tests passed");
    return 0;
}
