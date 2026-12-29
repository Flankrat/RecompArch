/* SPDX-License-Identifier: GPL-3.0-or-later */
/* The Nintendo 64's hardware (runtime/n64/n64_console.h) without a game, a window or a graphics card: a small program
 * of our own (hardware.c) uses each part once, and what it saw must be what a console gives. */
#include "n64_console.h"
extern "C" {
#include "n64_library.h"
}

#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <cstring>

#include "hardware.inc"

/* the same program, compiled (make_hardware.py --library) */
extern "C" const N64Game* n64_game(uint32_t abi);

namespace
{
int g_wrong;
void Check(bool ok, const char* what)
{
    if (ok) return;
    g_wrong++;
    std::printf("WRONG: %s\n", what);
}
std::vector<uint8_t> Cartridge()
{
    std::vector<uint8_t> rom(0x4000);
    auto put = [&](size_t at, uint32_t w) { for (int i = 0; i < 4; i++) rom[at + i] = (uint8_t)(w >> (24 - 8 * i)); };
    for (size_t i = 0; i < std::size(kHeader); i++) put(4 * i, kHeader[i]);
    for (size_t i = 0; i < std::size(kCode); i++) put(0x1000 + 4 * i, kCode[i]);
    return rom;
}
struct Seen
{
    uint32_t result[17] = {};
    std::string said;
    n64core::Picture picture;
    std::vector<uint8_t> save;
    size_t sound = 0;
    int loudest = 0;
    uint64_t ran = 0, interpreted = 0;
    std::vector<uint64_t> moments;   /* after each picture: how many instructions, and a sum of the processor's registers */
};
uint64_t Registers()
{
    const n64core::CpuState s = n64core::Cpu();
    uint64_t sum = 14695981039346656037ull;
    auto add = [&](uint64_t v) { sum = (sum ^ v) * 1099511628211ull; };
    for (uint64_t v : { s.pc, s.hi, s.lo, s.epc, (uint64_t)s.status, (uint64_t)s.cause, (uint64_t)s.fcr31 }) add(v);
    for (int i = 0; i < 32; i++) add(s.r[i]), add(s.f[i]);
    return sum;
}
n64core::Pad Held()
{
    n64core::Pad pad;
    pad.a = pad.start = pad.c_left = true;
    pad.x = 40;
    pad.y = -50;
    return pad;
}
Seen Run(const n64core::Options& options, const n64core::Pad& pad = Held())
{
    Seen seen;
    std::string error;
    if (!n64core::Start(Cartridge(), options, error)) { Check(false, error.c_str()); return seen; }
    n64core::SetPad(0, pad);
    for (int frame = 0; frame < 90; frame++)
    {
        n64core::RunFrame();
        unsigned rate = 0;
        const auto sound = n64core::TakeSound(rate);
        seen.sound += sound.size() / 2;
        for (int s : sound) seen.loudest = std::max(seen.loudest, std::abs(s));
        seen.moments.push_back(n64core::Instructions());
        seen.moments.push_back(Registers());
    }
    uint8_t bytes[sizeof seen.result];
    n64core::ReadMemory(kResults, bytes, sizeof bytes);
    for (size_t i = 0; i < std::size(seen.result); i++)
        seen.result[i] = (uint32_t)bytes[4 * i] << 24 | bytes[4 * i + 1] << 16 | bytes[4 * i + 2] << 8 | bytes[4 * i + 3];
    seen.picture = n64core::TakePicture();
    seen.save = n64core::Save();
    seen.said = n64core::TakeLog();
    seen.ran = n64core::Instructions();
    seen.interpreted = n64core::Interpreted();
    n64core::Stop();
    return seen;
}

/* What the program saw, whoever ran it */
Seen Everything(const n64core::Options& options)
{
    const Seen a = Run(options);
    Check(a.result[15] == 0x600D600D, "the program reached its end");
    Check(a.result[0] == 128, "cartridge memory by DMA is the same as read word by word");
    Check(a.result[1] == 0x48574500, "cartridge bytes are in the right order");
    Check(a.result[2] == 512, "save memory gives back what was written");
    Check(a.result[3] == 0x23456789, "the signal processor added two numbers and stopped");
    Check(a.result[13] == (0x78345678 ^ 0x12), "single bytes of the signal processor's memory");
    Check((a.result[14] & 0xFFFF) == 0x1001, "a write that is repeated over 64 bytes, and the next one that isn't");
    Check(a.result[14] >> 16 == 10, "the picture's interrupt comes before the program goes on from its line");
    Check(a.result[4] == 0xFF010401 && a.result[5] >> 16 == 0x9002, "the pad's buttons");
    Check((a.result[5] & 0xFF) >= 0x80 && (int8_t)(a.result[5] >> 8) > 0, "the pad's stick: right and down");
    Check(a.result[6] >= 29 && a.result[6] <= 31, "half a second is 30 picture interrupts");
    Check(a.result[7] >= 97 && a.result[7] <= 100, "half a second is 99 timer interrupts of 5 ms");
    Check(a.result[8] == 0, "no other exceptions");
    Check(a.result[9] == 0x34000000, "the processor's state at the start");
    Check(a.result[10] == 0x800000 && a.result[11] == 4, "8 MB of memory, all of it there");
    Check(a.result[12] == 0x401273, "the cartridge's speed is the one its header asks for");
    Check(a.result[16] == 0x102, "code that a transfer has replaced is no longer run");
    Check(a.said.size() > 1000 && a.said.size() <= n64core::kLogMost && a.said.ends_with("...end\n"), "what the program prints: the end of it, not all for ever");
    Check(a.sound > 30000 && a.loudest > 6000 && a.loudest < 14000, "sound comes out at the volume written");
    Check(a.picture.width == 640 && a.picture.height >= 474, "the picture's size");
    static const uint32_t bars[] = { 0, 0xFF0000, 0x00FF00, 0xFFFF00, 0x0000FF, 0xFF00FF, 0x00FFFF, 0xFFFFFF };
    for (unsigned i = 0; i < 8 && a.picture.width == 640; i++)
        Check((a.picture.pixels[a.picture.width * (a.picture.height / 2) + i * 80 + 40] & 0xFFFFFF) == bars[i], "the picture's colours");
    unsigned kept = 0;
    for (size_t i = 0; i < 512 && i < a.save.size(); i++) kept += a.save[i] == (uint8_t)(i * 7 + 3);
    Check(a.save.size() == 32768 && kept == 512, "the save the hub would store");
    return a;
}
}

int main()
{
    std::string error;
    Check(!n64core::Start(std::vector<uint8_t>(0x2000), {}, error) && !error.empty(), "a file that is no game is refused with a sentence");

    n64core::Options options;
    options.save = n64core::SaveType::Sram;
    Everything(options);

    /* the same again in the same process: nothing left over, nothing random */
    const Seen a = Run(options), b = Run(options);
    Check(!std::memcmp(a.result, b.result, sizeof a.result) && a.sound == b.sound && a.picture.pixels == b.picture.pixels, "a second run is the same");

    options.expansion_pak = false;
    options.pads = 0;
    const Seen c = Run(options);
    Check(c.result[15] == 0x600D600D && c.result[2] == 512, "4 MB of memory");
    Check(c.result[10] == 0x400000 && c.result[11] == 2, "4 MB, all of it there");
    Check(c.result[4] >> 8 == 0xFF0184 || (c.result[4] & 0xC0) != 0, "no pad is plugged in");
    options.pads = 1;
    n64core::Pad pad;
    pad.b = pad.l = pad.up = pad.left = pad.c_up = pad.c_right = true;
    Check(Run(options, pad).result[5] >> 16 == 0x4A29, "the pad's other buttons, first half");
    pad = {};
    pad.z = pad.start = pad.r = pad.down = pad.right = pad.c_down = true;
    Check(Run(options, pad).result[5] >> 16 == 0x3514, "the pad's other buttons, second half");

    /* RecompArch's own processor on the same console, without and with the compiled program */
    options = {};
    options.save = n64core::SaveType::Sram;
    options.own_processor = true;
    const Seen own = Everything(options);
    Check(own.ran > 10000000 && own.interpreted == own.ran, "without a library everything is interpreted");
    options.code = n64_game(N64_LIBRARY_ABI);
    Check(options.code && options.code->count == 1 && !n64_game(N64_LIBRARY_ABI + 1), "the library is for this version only");
    for (int again = 0; again < 2; again++)
    {
        const Seen compiled = Everything(options);
        Check(compiled.ran > 10000000 && compiled.interpreted * 100 < compiled.ran, "nearly everything ran compiled");
        /* instruction for instruction the same: a device sees the same time, an interrupt comes at the same place */
        for (size_t i = 0; i < std::size(own.result); i++) Check(compiled.result[i] == own.result[i], "compiled sees the same as interpreted");
        const size_t first = std::mismatch(own.moments.begin(), own.moments.end(), compiled.moments.begin(), compiled.moments.end()).first - own.moments.begin();
        if (first != own.moments.size()) std::printf("the first picture after which the processor is elsewhere: %zu\n", first / 2);
        Check(compiled.moments == own.moments, "after every picture the compiled program is at the same instruction, with the same registers");
        Check(compiled.sound == own.sound, "compiled makes as much sound as interpreted");
        Check(compiled.picture.pixels == own.picture.pixels, "compiled shows the same as interpreted");
        std::printf("sound %zu %zu, ran %llu\n", compiled.sound, own.sound, (unsigned long long)own.ran);
        std::printf("%llu instructions, %llu interpreted\n", (unsigned long long)compiled.ran, (unsigned long long)compiled.interpreted);
    }
    options.live_signal_processor = true;
    Everything(options);
    /* a picture that never begins: RunFrame (90 times in Run) comes back all the same, with sound for the time that has passed */
    pad = {};
    pad.a = pad.b = pad.z = pad.start = true;
    for (const N64Game* code : { (const N64Game*)nullptr, options.code })
    {
        options.code = code;
        const Seen none = Run(options, pad);
        Check(none.result[15] == 0x600D600D && none.sound > 90 * 1000 && none.sound < 90 * 2500, "a picture that never begins doesn't hold the console up");
    }
    std::printf(g_wrong ? "%d wrong\n" : "the Nintendo 64's hardware: all right\n", g_wrong);
    return g_wrong != 0;
}
