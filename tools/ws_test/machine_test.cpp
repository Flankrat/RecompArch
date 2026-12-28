// SPDX-License-Identifier: GPL-3.0-or-later
// recomparch_ws_machine_test: a whole WonderSwan (runtime/retro_mesen, ws_machine.h) with a small program of our own:
// it starts without a start-up program, runs code from the cartridge, takes the picture interrupt, makes pictures and sound,
// plays the same way twice, and refuses bad files. No game file, no file from a console.
#include "ws_machine.h"
#include <algorithm>
#include <cstdio>
#include <cstring>
#include <vector>

static int g_bad, g_done;
static bool g_print; // --print: show the check numbers of Play() instead of checking them
// Play(30 pictures)'s check numbers and sound pairs (Linux clang, Dec 23 2026; the same on Windows)
static const uint64_t kPinnedMono = 0x11240F9ACF5FE372ull, kPinnedColor = 0x1EDBE4A02B783772ull, kPinnedPairs = 9511;
#define CHECK(x, ...) (g_done++, (x) ? 0 : (g_bad++, printf("FAILED line %d: %s: ", __LINE__, #x), printf(__VA_ARGS__), puts("")))

typedef std::vector<uint8_t> Bytes;

// Our program, at F000:0000 (the last 64 KB of a 256 KB cartridge):
//   no interrupts; DS = ES = SS = 0; SP = 2000; the picture interrupt (number 46h with base 40h) goes to `handler`;
//   word 0400 = 1234h; word 0406 = the flags after MUL; interrupts on; then for ever, picture by picture in turn: either
//   count loop rounds in word 0402 until the interrupt, or wait for it in HLT.
//   handler: word 0404 + 1; word 0408 = the rounds of the picture that ended, 0402 = 0; the other way next picture;
//   word 040A = ports B4/B5 read as one word; acknowledges with a 16-bit OUT to B6/B7; returns.
// So the rounds a picture holds (word 0408) depend on every clock of the loop, the interrupt and the chips around it.
static Bytes Program(bool color, uint8_t save_type = 0)
{
    static const uint8_t code[] = {
        0xFA,                               // 00 cli
        0xB8, 0x00, 0x00,                   // 01 mov ax, 0
        0x8E, 0xD8, 0x8E, 0xC0, 0x8E, 0xD0, // 04 mov ds, ax / mov es, ax / mov ss, ax
        0xBC, 0x00, 0x20,                   // 0A mov sp, 2000h
        0xC7, 0x06, 0x18, 0x01, 0x48, 0x00, // 0D mov word [46h*4], handler (offset 48h)
        0xC7, 0x06, 0x1A, 0x01, 0x00, 0xF0, // 13 mov word [46h*4+2], F000h
        0xC7, 0x06, 0x00, 0x04, 0x34, 0x12, // 19 mov word [0400], 1234h
        0xB8, 0x03, 0x00, 0xF7, 0xE0,       // 1F mov ax, 3 / mul ax
        0x9C, 0x8F, 0x06, 0x06, 0x04,       // 24 pushf / pop word [0406]: the flags the multiplication left
        0xB0, 0x40, 0xE6, 0xB0,             // 29 interrupt base 40h
        0xB0, 0xFF, 0xE6, 0xB6,             // 2D acknowledge all
        0xB0, 0x40, 0xE6, 0xB2,             // 31 only the picture interrupt
        0xFB,                               // 35 sti
        0xF6, 0x06, 0x12, 0x04, 0x01,       // 36 loop: test byte [0412], 1
        0x74, 0x03,                         // 3B jz busy
        0xF4,                               // 3D hlt
        0xEB, 0xF6,                         // 3E jmp loop
        0xFF, 0x06, 0x02, 0x04,             // 40 busy: inc word [0402]
        0xE5, 0xB4,                         // 44 in ax, B4h: a 16-bit port, read as one word, in every round
        0xEB, 0xEE,                         // 46 jmp loop
        0x50,                               // 48 handler: push ax
        0xFF, 0x06, 0x04, 0x04,             // 49 inc word [0404]
        0xA1, 0x02, 0x04,                   // 4D mov ax, [0402]
        0xA3, 0x08, 0x04,                   // 50 mov [0408], ax
        0xC7, 0x06, 0x02, 0x04, 0x00, 0x00, // 53 mov word [0402], 0
        0x80, 0x36, 0x12, 0x04, 0x01,       // 59 xor byte [0412], 1
        0xE5, 0xB4,                         // 5E in ax, B4h
        0xA3, 0x0A, 0x04,                   // 60 mov [040A], ax
        0xB8, 0xFF, 0x00,                   // 63 mov ax, 00FFh
        0xE7, 0xB6,                         // 66 out B6h, ax: acknowledge all, B7 (NMI) 0
        0x58,                               // 68 pop ax
        0xCF,                               // 69 iret
    };
    Bytes rom(0x40000, 0xFF);
    memcpy(&rom[0x30000], code, sizeof code);
    // the header: jmp far F000:0000, then maker, Color or not, game number, version, ROM size, kept memory, flags, mapper, sum
    const uint8_t head[16] = {0xEA, 0x00, 0x00, 0x00, 0xF0, 0, 0, (uint8_t)color, 1, 0, 1, save_type, 0, 0, 0, 0};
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
    WsMachine* m = ws_machine_new(rom.data(), rom.size(), nullptr, 0, WS_COLOR, &why);
    CHECK(m != nullptr, "color %d: %s", (int)color, why ? why : "?");
    if (!m) return;
    ws_machine_frame(m, 0);
    CHECK(Word(m, 0x400) == 0x1234, "color %d: word 0400 = %04X: the program didn't start at F000:0000", (int)color, Word(m, 0x400));
    // the console is always a Color (it plays both kinds), and the Color's V30MZ sets the zero flag after MUL (MesenCE's MulUnsigned)
    CHECK((Word(m, 0x406) & 0x40) != 0, "color %d: flags after MUL %04X: no zero flag", (int)color, Word(m, 0x406));
    // pictures in turn: loop rounds counted, then HLT (0 rounds, or 1 if the interrupt came back to the INC); the counted ones are many
    ws_machine_frame(m, 0);
    const uint16_t a = Word(m, 0x408);
    ws_machine_frame(m, 0);
    const uint16_t b = Word(m, 0x408);
    CHECK((a <= 1 && b > 100) || (b <= 1 && a > 100), "color %d: rounds per picture %u and %u: not counted, then asleep", (int)color, a, b);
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
    WsMachine* x = ws_machine_new(rom.data(), rom.size(), nullptr, 0, WS_COLOR, &why);
    WsMachine* y = ws_machine_new(rom.data(), rom.size(), nullptr, 0, WS_COLOR, &why);
    CHECK(x && y, "color %d: second start", (int)color);
    if (x && y)
    {
        const uint64_t s1 = Play(x, 30, &p1), s2 = Play(y, 30, &p2);
        CHECK(s1 == s2 && p1 == p2, "color %d: two plays differ (%016llX %016llX)", (int)color, (unsigned long long)s1, (unsigned long long)s2);
        // and what it has to be: pinned on Linux (clang) and checked on Windows. A change that is meant changes these
        // (ws_machine_test --print shows the new ones); one that isn't meant shows here, even if both plays agree.
        static const uint64_t kPinned[2] = {kPinnedMono, kPinnedColor};
        if (g_print)
            printf("color %d: %016llX, %llu sound pairs\n", (int)color, (unsigned long long)s1, (unsigned long long)p1);
        else
            CHECK(s1 == kPinned[color] && p1 == kPinnedPairs, "color %d: check number %016llX, %llu pairs: not the pinned one", (int)color,
                  (unsigned long long)s1, (unsigned long long)p1);
    }
    ws_machine_free(x);
    ws_machine_free(y);
}

// The header's save type says how much the cartridge keeps: 01h is 32 KB (256 Kbit), as 02h.
static void KeptSize(uint8_t type, uint32_t want)
{
    const Bytes rom = Program(true, type);
    const char* why = nullptr;
    WsMachine* m = ws_machine_new(rom.data(), rom.size(), nullptr, 0, WS_COLOR, &why);
    CHECK(m != nullptr, "save type %02X: %s", type, why ? why : "?");
    if (!m) return;
    ws_machine_frame(m, 0);
    uint32_t biggest = 0;
    WsKept k;
    for (uint32_t part = 0; ws_machine_kept(m, part, &k); part++)
        biggest = k.size > biggest ? k.size : biggest;
    CHECK(biggest == want, "save type %02X: %u bytes kept, want %u", type, biggest, want);
    ws_machine_free(m);
}

// STI lets the next instruction run before any interrupt, also when a chip takes the processor's time right after STI.
// A program keeps the picture interrupt waiting (IF off) and runs STI; CLI for ever, while sound DMA (Color) steals cycles
// all the time: the interrupt must never come in. (WsCpu::Later moves the "not now" mark with the time it takes away.)
static void StiShadow()
{
    static const uint8_t code[] = {
        0xFA,                                     // 00 cli
        0xB8, 0x00, 0x00, 0x8E, 0xD8, 0x8E, 0xD0, // 01 mov ax, 0 / mov ds, ax / mov ss, ax
        0xBC, 0x00, 0x20,                         // 08 mov sp, 2000h
        0xC7, 0x06, 0x18, 0x01, 0x3D, 0x00,       // 0B mov word [46h*4], handler (offset 3Dh)
        0xC7, 0x06, 0x1A, 0x01, 0x00, 0xF0,       // 11 mov word [46h*4+2], F000h
        0xB0, 0x00, 0xE6, 0x4A, 0xE6, 0x4B, 0xE6, 0x4C, // 17 sound DMA from 00000
        0xB0, 0xFF, 0xE6, 0x4E, 0xE6, 0x4F,       // 1F length FFFF
        0xB0, 0x00, 0xE6, 0x50,                   // 25
        0xB0, 0x8B, 0xE6, 0x52,                   // 29 on, repeating, every time it can
        0xB0, 0x40, 0xE6, 0xB0,                   // 2D interrupt base 40h
        0xB0, 0xFF, 0xE6, 0xB6,                   // 31 acknowledge all
        0xB0, 0x40, 0xE6, 0xB2,                   // 35 the picture interrupt only
        0xFB,                                     // 39 loop: sti
        0xFA,                                     // 3A cli
        0xEB, 0xFC,                               // 3B jmp loop
        0xFF, 0x06, 0x20, 0x04,                   // 3D handler: inc word [0420] (must never run)
        0x50, 0xB0, 0xFF, 0xE6, 0xB6, 0x58,       // 41 push ax / acknowledge / pop ax
        0xCF,                                     // 47 iret
    };
    Bytes rom = Program(true);
    std::fill(rom.begin() + 0x30000, rom.begin() + 0x30100, 0xFF);
    memcpy(&rom[0x30000], code, sizeof code);
    const char* why = nullptr;
    WsMachine* m = ws_machine_new(rom.data(), rom.size(), nullptr, 0, WS_COLOR, &why);
    CHECK(m != nullptr, "STI shadow: %s", why ? why : "?");
    if (!m) return;
    for (int k = 0; k < 20; k++) ws_machine_frame(m, 0);
    CHECK(Word(m, 0x420) == 0, "STI shadow: the interrupt came in %u times between STI and CLI", Word(m, 0x420));
    ws_machine_free(m);
}

// Port 06h (how many sprites) never gets more than the 128 the console holds, by a byte or as either half of a word: the
// picture chip would read past its list. 128 and less stay as they are. The program reads the port back after each write.
static void SpriteCount()
{
    static const uint8_t code[] = {
        0xFA, 0xB8, 0x00, 0x00, 0x8E, 0xD8,                         // cli / mov ax, 0 / mov ds, ax
        0xB0, 0xFF, 0xE6, 0x06, 0xE4, 0x06, 0xA2, 0x20, 0x04,       // out 06h, FFh / in al, 06h / mov [0420], al
        0xB0, 0x64, 0xE6, 0x06, 0xE4, 0x06, 0xA2, 0x21, 0x04,       // 100
        0xB0, 0x80, 0xE6, 0x06, 0xE4, 0x06, 0xA2, 0x22, 0x04,       // 128
        0xB8, 0xFF, 0x00, 0xE7, 0x06, 0xE4, 0x06, 0xA2, 0x23, 0x04, // a word to 06h: the low half
        0xB8, 0x03, 0x81, 0xE7, 0x05, 0xE4, 0x06, 0xA2, 0x24, 0x04, // a word to 05h: the high half
        0xE4, 0x05, 0xA2, 0x25, 0x04,                               // and port 05h keeps its own
        0xEB, 0xFE,                                                 // for ever
    };
    static const uint8_t want[6] = {128, 100, 128, 128, 128, 3};
    Bytes rom = Program(true);
    std::fill(rom.begin() + 0x30000, rom.begin() + 0x30100, 0xFF);
    memcpy(&rom[0x30000], code, sizeof code);
    const char* why = nullptr;
    WsMachine* m = ws_machine_new(rom.data(), rom.size(), nullptr, 0, WS_COLOR, &why);
    CHECK(m != nullptr, "sprite count: %s", why ? why : "?");
    if (!m) return;
    ws_machine_frame(m, 0);
    for (uint32_t k = 0; k < 6; k++)
        CHECK(ws_machine_peek(m, 0x420 + k) == want[k], "sprite count: write %u left %u, want %u", k, ws_machine_peek(m, 0x420 + k), want[k]);
    ws_machine_free(m);
}

// A tone for the headphones, for the speaker alone, for neither: heard, heard, silent. The program always sees headphones (port 91h).
static void Outputs()
{
    static const uint8_t code[] = {
        0xFA, 0xB8, 0x00, 0x00, 0x8E, 0xD8, 0x8E, 0xC0,             // cli / DS = ES = 0
        0xFC, 0xBF, 0x00, 0x0E, 0xB8, 0xFF, 0xFF, 0xB9, 0x04, 0x00, 0xF3, 0xAB, // half of a wave at 0E00: all high
        0x33, 0xC0, 0xB1, 0x04, 0xF3, 0xAB,                         // the other half: 0
        0xB0, 0x38, 0xE6, 0x8F,                                     // the wave's place
        0xB8, 0x00, 0x07, 0xE7, 0x80, 0xB0, 0xFF, 0xE6, 0x88,       // channel 1: pitch, volume
        0xB0, 0x01, 0xE6, 0x90,                                     // on
        0xB0, 0x00, 0xE6, 0x91,                                     // the output (which one: at kOutput)
        0xE4, 0x91, 0xA2, 0x20, 0x04, 0xEB, 0xFE,                   // in al, 91h / mov [0420], al / for ever
    };
    const size_t kOutput = sizeof code - 10;
    const size_t kVolume = sizeof code - 18;
    static const struct { uint8_t out, volume; bool left, right; } ways[] = {{0x08, 0xFF, true, true}, {0x01, 0xFF, true, true},
        {0x09, 0xFF, true, true}, {0x00, 0xFF, false, false}, {0x08, 0xF0, true, false}, {0x08, 0x0F, false, true}};
    for (const auto& w : ways)
    {
        Bytes rom = Program(true);
        std::fill(rom.begin() + 0x30000, rom.begin() + 0x30100, 0xFF);
        memcpy(&rom[0x30000], code, sizeof code);
        rom[0x30000 + kOutput] = w.out;
        rom[0x30000 + kVolume] = w.volume;
        const char* why = nullptr;
        WsMachine* m = ws_machine_new(rom.data(), rom.size(), nullptr, 0, WS_COLOR, &why);
        CHECK(m != nullptr, "outputs: %s", why ? why : "?");
        if (!m) return;
        for (int k = 0; k < 20; k++) ws_machine_frame(m, 0);
        uint32_t pairs = 0, loud[2] = {};
        const int16_t* s = ws_machine_sound(m, &pairs);
        for (uint32_t k = 0; k < pairs * 2; k++) loud[k & 1] += s[k] > 500 || s[k] < -500;
        CHECK((w.left ? loud[0] > pairs / 2 : !loud[0]) && (w.right ? loud[1] > pairs / 2 : !loud[1]),
              "output %02X, volume %02X: %u left and %u right of %u samples are loud", w.out, w.volume, loud[0], loud[1], pairs);
        CHECK(ws_machine_peek(m, 0x420) == (0x80 | w.out), "output %02X: the program reads %02X", w.out, ws_machine_peek(m, 0x420));
        ws_machine_free(m);
    }
}

// A program without colours that sets no greys shows something all the same: the four of a palette, from light to dark
static void Greys()
{
    static const uint8_t code[] = {
        0xFA, 0xFC, 0xB8, 0x00, 0x00, 0x8E, 0xD8, 0x8E, 0xC0,                               // cli / cld / DS = ES = 0
        0xBF, 0x00, 0x10, 0xB9, 0x00, 0x04, 0xF3, 0xAB,                                     // an empty map at 1000
        0xBF, 0x00, 0x20, 0xB9, 0x08, 0x00, 0xF3, 0xAB,                                     // tile 0: colour 0
        0xC7, 0x06, 0x02, 0x10, 0x01, 0x00,                                                 // the second place: tile 1
        0xB8, 0x33, 0x0F, 0xB9, 0x08, 0x00, 0xF3, 0xAB,                                     // in which colours 0, 1, 2, 3 stand side by side
        0xE4, 0xA0, 0xA2, 0x30, 0x04,                                                       // in al, A0h / mov [0430], al
        0xB0, 0x02, 0xE6, 0x07, 0xB0, 0x01, 0xE6, 0x00, 0xEB, 0xFE,                         // show it / for ever
    };
    Bytes rom = Program(false);
    std::fill(rom.begin() + 0x30000, rom.begin() + 0x30100, 0xFF);
    memcpy(&rom[0x30000], code, sizeof code);
    for (const int model : {WS_COLOR, WS_MONO})
    {
        const char* why = nullptr;
        WsMachine* m = ws_machine_new(rom.data(), rom.size(), nullptr, 0, model, &why);
        CHECK(m != nullptr, "greys: %s", why ? why : "?");
        if (!m) return;
        for (int k = 0; k < 4; k++) ws_machine_frame(m, 0);
        const uint16_t* p = ws_machine_picture(m) + 224 * 3;
        // (port A0 says which console it is)
        CHECK(ws_machine_peek(m, 0x430) == (model == WS_COLOR ? 0x83 : 0x81), "model %d: port A0 is %02X", model, ws_machine_peek(m, 0x430));
        CHECK(!ws_machine_in_colour(m) && p[0] == 0xFFF && p[8] == p[0] && p[10] < p[8] && p[12] < p[10] && p[14] < p[12] && p[14] == 0,
              "model %d: %03X | %03X %03X %03X %03X", model, p[0], p[8], p[10], p[12], p[14]);
        ws_machine_free(m);
    }
}

// The first WonderSwan can't play a game made for the Color alone: that gets a Color whatever was asked for
static void ColorAlone()
{
    const Bytes rom = Program(true);
    const char* why = nullptr;
    WsMachine* m = ws_machine_new(rom.data(), rom.size(), nullptr, 0, WS_MONO, &why);
    CHECK(m != nullptr, "a Color game: %s", why ? why : "?");
    if (!m) return;
    for (int k = 0; k < 4; k++) ws_machine_frame(m, 0);
    CHECK(ws_machine_in_colour(m), "a Color game without colours");
    ws_machine_free(m);
}

// A part handed in without a name or without its bytes is left out, not read
static void OddParts()
{
    const Bytes rom = Program(true, 1);
    const uint8_t bytes[4] = {1, 2, 3, 4};
    const WsKept parts[2] = {{nullptr, bytes, 4}, {"x", nullptr, 4}};
    const char* why = nullptr;
    WsMachine* m = ws_machine_new(rom.data(), rom.size(), parts, 2, WS_COLOR, &why);
    CHECK(m != nullptr, "parts without a name or bytes: %s", why ? why : "?");
    ws_machine_free(m);
}

// A write to an EEPROM is kept also when the program never looks at its ports again (MesenCE carries it out at their next use)
static void LastWord(bool own)
{
    const uint8_t data = own ? 0xBA : 0xC4, command = own ? 0xBC : 0xC6, control = own ? 0xBE : 0xC8;
    const uint8_t code[] = {
        0xFA,
        0xB8, 0x30, 0x01, 0xE7, command, 0xB0, 0x40, 0xE6, control, // writes allowed
        0xB8, 0x34, 0x12, 0xE7, data,                               // 1234h
        0xB8, 0x45, 0x01, 0xE7, command, 0xB0, 0x20, 0xE6, control, // to word 5
        0xEB, 0xFE,                                                 // for ever
    };
    Bytes rom = Program(!own, own ? 0 : 0x10); // (with colours on, the console's own takes longer commands)
    std::fill(rom.begin() + 0x30000, rom.begin() + 0x30100, 0xFF);
    memcpy(&rom[0x30000], code, sizeof code);
    const char* why = nullptr;
    WsMachine* m = ws_machine_new(rom.data(), rom.size(), nullptr, 0, WS_COLOR, &why);
    CHECK(m != nullptr, "last word: %s", why ? why : "?");
    if (!m) return;
    ws_machine_frame(m, 0);
    int found = 0;
    WsKept k;
    for (uint32_t part = 0; ws_machine_kept(m, part, &k); part++)
        if (!strcmp(k.name, own ? ".ieeprom" : ".eeprom")) found = k.size > 11 && k.bytes[10] == 0x34 && k.bytes[11] == 0x12;
    CHECK(found, "the last word written to the %s EEPROM isn't kept", own ? "console's" : "cartridge's");
    ws_machine_free(m);
}

static void Refused(const Bytes& file, const char* what)
{
    const char* why = nullptr;
    WsMachine* m = ws_machine_new(file.empty() ? nullptr : file.data(), file.size(), nullptr, 0, WS_COLOR, &why);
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

int main(int argc, char** argv)
{
    g_print = argc > 1 && !strcmp(argv[1], "--print");
    Runs(false);
    Runs(true);
    KeptSize(1, 0x8000);
    KeptSize(2, 0x8000);
    KeptSize(3, 0x20000);
    OddParts();
    LastWord(false);
    LastWord(true);
    StiShadow();
    SpriteCount();
    Outputs();
    Greys();
    ColorAlone();
    BadFiles();
    printf("%d of %d checks passed\n", g_done - g_bad, g_done);
    if (g_bad) return 1;
    puts("all WonderSwan machine tests passed");
    return 0;
}
