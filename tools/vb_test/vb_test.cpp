// SPDX-License-Identifier: GPL-3.0-or-later
// The Virtual Boy part of recomparch_v810_test: four programs of our own (programs.py) on the whole console
// (runtime/retro_vb), recompiled against interpreted, and against checksums. The pictures behind the checksums
// were equal, dot by dot, to those of Beetle VB 3d8052c running the same cartridges.
//
//   recomparch_v810_test --vb-print     the checksums, for expected.inc, after a change that is meant
#include <cstdio>
#include <cstring>
#include <vector>

#include "retro_vb/vb_bus.h"
#include "retro_vb/vb_console.h"
#include "retro_vb/vb_picture.h"
#include "v810/v810_blocks.h"

namespace
{

struct RomPart
{
    uint32_t at, size;
    const uint8_t* bytes;
};
struct VbProgram
{
    const char* name;
    uint32_t size;
    const RomPart* parts;
    uint32_t part_count;
    const V810Block* blocks;
    uint32_t block_count;
};
#include "vb_programs.inc"

struct Expected
{
    const char* name;
    uint32_t pictures, sound, saved; // checksums
};
const Expected expected[] = {
#include "expected.inc"
};

constexpr int kPictures = 200;
int g_bad;

void Check(bool ok, const char* program, const char* what, int picture = -1)
{
    if (ok)
        return;
    if (g_bad++ < 20)
        printf("FAILED Virtual Boy, %s: %s (picture %d)\n", program, what, picture);
}

uint32_t Mix(uint32_t h, const void* data, size_t n) // FNV-1a
{
    const uint8_t* p = (const uint8_t*)data;
    while (n--)
        h = (h ^ *p++) * 16777619u;
    return h;
}

std::vector<uint8_t> Cartridge(const VbProgram& p)
{
    std::vector<uint8_t> rom(p.size, 0xFF);
    for (uint32_t i = 0; i < p.part_count; i++)
        memcpy(&rom[p.parts[i].at], p.parts[i].bytes, p.parts[i].size);
    return rom;
}

uint16_t Buttons(int picture) // held for a while, all of them at some time
{
    uint32_t v = (uint32_t)(picture / 11) * 2654435761u;
    return (uint16_t)((v >> 16 & v >> 13) & 0xFFFC);
}

struct One
{
    vb::Console* c;
    int16_t sound[2 * 2048] = {};
    size_t pairs = 0;
    explicit One(const std::vector<uint8_t>& rom, uint32_t rate = 48000) : c(vb::Open(rom.data(), rom.size(), rate)) {}
    void Next(int n) { vb::RunPicture(c, Buttons(n)), pairs = vb::Sound(c, sound, 2048); }
    size_t Bytes() const { return pairs * 4; }
};

uint64_t Clocks(const vb::Console* c)
{
    const vb::Counts& k = vb::Counted(c);
    return k.compiled_clocks + k.interpreted_clocks + k.waiting_clocks;
}

// Pinned counts (Linux clang and Windows, Dec 23 2026; --vb-print shows them): the "sound" program's interpreted instructions
// over kPictures pictures, and HaltAfterInterrupt's instructions in its second picture.
constexpr uint64_t kSoundInterpreted = 9257, kHaltPicture = 504;

void RunProgram(const VbProgram& p, const Expected* want, bool print)
{
    const std::vector<uint8_t> rom = Cartridge(p);
    // two consoles that take turns in one process: nothing may leak from one to the other
    One a(rom), b(rom);
    if (!a.c || !b.c)
        return Check(false, p.name, "doesn't open");
    Check(vb::SetCode(b.c, p.blocks, p.block_count) == p.block_count, p.name, "the recompiled code isn't taken");
    uint32_t pictures = 2166136261u, sound = 2166136261u;
    for (int n = 0; n < kPictures; n++)
    {
        a.Next(n), b.Next(n);
        for (int eye = 0; eye < 2; eye++)
        {
            Check(!memcmp(vb::Eye(a.c, eye), vb::Eye(b.c, eye), vb::kColumns * vb::kLines), p.name, "recompiled: another picture", n);
            pictures = Mix(pictures, vb::Eye(a.c, eye), vb::kColumns * vb::kLines);
        }
        Check(a.pairs == b.pairs && !memcmp(a.sound, b.sound, a.Bytes()), p.name, "recompiled: another sound", n);
        Check(Clocks(a.c) == Clocks(b.c), p.name, "recompiled: another time", n);
        sound = Mix(sound, a.sound, a.Bytes());
    }
    Check(!memcmp(vb::Save(a.c), vb::Save(b.c), 0x10000), p.name, "recompiled: other numbers saved");
    // "sound" waits in HALT between its interrupts: how many instructions the interpreter ran says how HALT behaved
    if (!strcmp(p.name, "sound"))
    {
        if (print)
            printf("sound: %llu instructions interpreted\n", (unsigned long long)vb::Counted(a.c).interpreted);
        else
            Check(vb::Counted(a.c).interpreted == kSoundInterpreted, p.name, "another number of instructions interpreted (HALT?)");
    }
    const uint32_t saved = Mix(2166136261u, vb::Save(a.c), 0x10000);
    if (print)
        printf("{\"%s\", 0x%08Xu, 0x%08Xu, 0x%08Xu},\n", p.name, pictures, sound, saved);
    else
        Check(want && !strcmp(want->name, p.name) && want->pictures == pictures && want->sound == sound && want->saved == saved, p.name,
              "not what it was (--vb-print shows the new checksums)");

    const vb::Counts& k = vb::Counted(b.c);
    const uint64_t work = k.compiled_clocks + k.interpreted_clocks;
    printf("  %-8s %3u entries, %5.1f %% of the working time recompiled, asleep %4.1f %%\n", p.name, p.block_count,
           work ? 100.0 * k.compiled_clocks / work : 0, 100.0 * k.waiting_clocks / (work + k.waiting_clocks));
    // "clocks" is interrupted every few loop rounds, and an interrupt goes back to the middle of recompiled code,
    // where it can't be entered: the interpreter finishes the round. "sound" works only about 60 clocks a picture, and
    // the interpreter takes each interrupt, with the fetch of the instruction it comes in front of (3 clocks when that
    // word isn't in the cache): a few clocks there are more than a tenth of the work.
    const uint64_t least = !strcmp(p.name, "clocks") ? 55 : !strcmp(p.name, "sound") ? 80 : 90;
    Check(k.compiled_clocks * 100 > work * least, p.name, "too little ran recompiled");

    // off and on again: the same once more; what the cartridge saved stays (so clear it), sound of before doesn't
    vb::RunPicture(b.c, 0);
    memset(vb::Save(b.c), 0x5A, 0x10000);
    vb::Reset(b.c);
    Check(vb::Sound(b.c, b.sound, 2048) == 0, p.name, "old sound is left after a reset");
    Check(vb::Save(b.c)[0] == 0x5A && vb::Save(b.c)[0xFFFF] == 0x5A, p.name, "a reset took what the cartridge had saved");
    memset(vb::Save(b.c), 0, 0x10000);
    uint32_t again = 2166136261u, heard = 2166136261u;
    for (int n = 0; n < kPictures; n++)
    {
        b.Next(n);
        for (int eye = 0; eye < 2; eye++)
            again = Mix(again, vb::Eye(b.c, eye), vb::kColumns * vb::kLines);
        heard = Mix(heard, b.sound, b.Bytes());
    }
    Check(again == pictures, p.name, "different after a reset");
    Check(heard == sound, p.name, "another sound after a reset");
    vb::Close(a.c), vb::Close(b.c);
}

// Sound nobody fetches, or not all of it (a muted or fast-forwarded game): the console drops the oldest, stays inside
// its buffer (build with -fsanitize=address to see that) and otherwise plays on as if everything had been fetched.
void SoundLeftAlone(const VbProgram& p, uint32_t rate)
{
    const std::vector<uint8_t> rom = Cartridge(p);
    One all(rom, rate), none(rom, rate), few(rom, rate);
    std::vector<int16_t> played, taken(2 * 16384);
    for (int n = 0; n < kPictures; n++)
    {
        vb::RunPicture(all.c, Buttons(n)), vb::RunPicture(none.c, Buttons(n)), vb::RunPicture(few.c, Buttons(n));
        const size_t got = vb::Sound(all.c, taken.data(), 16384);
        played.insert(played.end(), taken.begin(), taken.begin() + 2 * got);
        vb::Sound(few.c, taken.data(), 100);
        Check(!memcmp(vb::Eye(all.c, 0), vb::Eye(none.c, 0), vb::kColumns * vb::kLines), p.name, "sound left alone: another picture", n);
    }
    for (One* one : {&none, &few})
    {
        const size_t got = vb::Sound(one->c, taken.data(), one == &none ? ~size_t(0) : 16384); // everything
        Check(vb::Sound(one->c, nullptr, 0) == 0 && vb::Sound(one->c, taken.data(), 5) == 0, p.name, "sound out of nothing");
        Check(got > rate / 100 && got <= rate / 24, p.name, "sound left alone: not one or two pictures' worth is waiting");
        Check(2 * got <= played.size() && !memcmp(&played[played.size() - 2 * got], taken.data(), 4 * got), p.name,
              "sound left alone: what is left isn't the newest");
    }
    vb::Close(all.c), vb::Close(none.c), vb::Close(few.c);
}

void Refusals()
{
    std::vector<uint8_t> rom(1 << 16);
    Check(!vb::Open(nullptr, 1 << 16, 48000) && !vb::Open(rom.data(), 0, 48000) && !vb::Open(rom.data(), 128, 48000) &&
              !vb::Open(rom.data(), 3000, 48000) && !vb::Open(rom.data(), size_t(1) << 25, 48000) && !vb::Open(rom.data(), 1 << 16, 0),
          "bad files", "opened");
    vb::Close(nullptr);

    // any bytes at all, even as a program: it must run on without harm
    uint32_t r = 1;
    for (int k = 0; k < 6; k++)
    {
        rom.resize(k & 1 ? 256 : 1 << 16);
        for (uint8_t& x : rom)
            r = r * 1103515245u + 12345u, x = (uint8_t)(r >> 16);
        One c(rom, 32000);
        for (int n = 0; n < 12; n++)
            c.Next(n);
        vb::Close(c.c);
    }

    // code that would start outside the bytes it was made from
    const VbProgram& p = vb_programs[0];
    rom = Cartridge(p);
    for (uint32_t off : {p.blocks[0].first - 2, p.blocks[0].first + p.blocks[0].size})
    {
        V810Block block = p.blocks[0];
        block.addr = off;
        One c(rom);
        Check(vb::SetCode(c.c, &block, 1) == 0, p.name, "code that starts outside its bytes was taken");
        vb::Close(c.c);
    }

    // code made from another cartridge
    rom[p.blocks[0].first & (p.size - 1)] ^= 1;
    One c(rom);
    Check(vb::SetCode(c.c, p.blocks, p.block_count) == 0, p.name, "code of another cartridge was taken");
    c.Next(0);
    Check(vb::Counted(c.c).entered == 0, p.name, "code of another cartridge ran");
    vb::Close(c.c);
}

// HALT as Beetle VB has it: the processor goes on behind HALT until the time to the next event is up, and waits from then on.
// The cartridge: at the start address HALT, then a branch back to it; interrupts stay off (NP after switching on).
void HaltRunsOn()
{
    std::vector<uint8_t> rom(256, 0xFF);
    const uint16_t code[2] = {0x1A << 10, (uint16_t)(0x8000 | 5 << 9 | 0x1FE)}; // HALT / BR -2
    memcpy(&rom[256 - 16], code, sizeof code);
    vb::Console* c = vb::Open(rom.data(), rom.size(), 48000);
    Check(c != nullptr, "HALT", "the cartridge wasn't taken");
    if (!c)
        return;
    vb::RunPicture(c, 0);
    const vb::Counts& k = vb::Counted(c);
    // until the first event: HALT, BR, HALT, BR ... (stopping at once would leave one HALT); then only waiting
    Check(k.interpreted >= 50, "HALT", "the instructions behind HALT didn't go on until the next event");
    Check(k.interpreted < 10000 && k.waiting_clocks > 300000, "HALT", "after the next event it didn't wait");
    const uint64_t before = k.interpreted;
    vb::RunPicture(c, 0);
    Check(vb::Counted(c).interpreted == before, "HALT", "it ran on again in the next picture");
    vb::Close(c);
}

// The same after an interrupt: the timer wakes the processor, the handler acknowledges and returns with RETI to the branch
// back to HALT, and that HALT must again go on until the next event (it has to begin a halt of its own; the last one had
// ended in waiting). A fixed number of instructions per picture says so.
//   FFFF0000 LDSR r0, PSW (interrupts on) / MOVHI r2, 0200h / MOVEA r3, 50 / ST.B r3, 18h[r2] / ST.B r0, 1Ch[r2] (timer 50)
//            MOV r4, 9 / ST.B r4, 20h[r2] (timer on, with its interrupt) / HALT / BR -2
//   FFFFFE10 (timer interrupt) MOV r5, 13 / ST.B r5, 20h[r2] (acknowledge) / ADD r6, 1 / RETI
//   FFFFFFF0 (start) JR FFFF0000
void HaltAfterInterrupt(bool print)
{
    std::vector<uint8_t> rom(0x10000, 0xFF);
    auto put = [&](uint32_t at, std::initializer_list<uint16_t> halves) {
        for (uint16_t h : halves)
            memcpy(&rom[at], &h, 2), at += 2;
    };
    put(0x0000, {0x7005, 0xBC40, 0x0200, 0xA060, 0x0032, 0xD062, 0x0018, 0xD002, 0x001C, 0x4089, 0xD082, 0x0020, 0x6800, 0x8BFE});
    put(0xFE10, {0x40AD, 0xD0A2, 0x0020, 0x44C1, 0x6400});
    put(0xFFF0, {0xABFF, 0x0010});
    vb::Console* c = vb::Open(rom.data(), rom.size(), 48000);
    Check(c != nullptr, "HALT after RETI", "the cartridge wasn't taken");
    if (!c)
        return;
    vb::RunPicture(c, 0);
    const uint64_t first = vb::Counted(c).interpreted;
    vb::RunPicture(c, 0);
    const uint64_t second = vb::Counted(c).interpreted - first;
    if (print)
        printf("HALT after RETI: %llu instructions in the second picture\n", (unsigned long long)second);
    else
        Check(second == kHaltPicture, "HALT after RETI", "another number of instructions in a picture: the HALT behind RETI didn't go on");
    vb::Close(c);
}

void Colors()
{
    std::vector<uint8_t> l(vb::kColumns * vb::kLines), r(l.size());
    l[0] = 255, r[1] = 255, l[2] = r[2] = 64;
    vb::Picture p;
    vb::PictureOptions o;
    vb::MakePicture(l.data(), r.data(), o, p);
    Check(p.width == 384 && p.height == 224 && p.pixels[0] == 0xFFFF0000 && p.pixels[1] == 0xFF000000 && p.pixels[2] == 0xFF880000, "colours",
          "the default isn't one flat red picture");
    o.color = 0xFFFFFF, o.view = vb::View::kSideBySide;
    vb::MakePicture(l.data(), r.data(), o, p);
    Check(p.width == 768 && p.pixels[0] == 0xFFFFFFFF && p.pixels[1] == 0xFF000000 && p.pixels[385] == 0xFFFFFFFF, "colours", "side by side");
    o.view = vb::View::kGlasses, o.right_glass = 0x00FFFF;
    vb::MakePicture(l.data(), r.data(), o, p);
    Check(p.width == 384 && p.pixels[0] == 0xFFFF0000 && p.pixels[1] == 0xFF00FFFF && p.pixels[2] == 0xFF888888, "colours", "glasses");
    o.swap_eyes = true;
    vb::MakePicture(l.data(), r.data(), o, p);
    Check(p.pixels[0] == 0xFF00FFFF && p.pixels[1] == 0xFFFF0000, "colours", "eyes swapped");
}

} // namespace

int RunVbTests(bool print)
{
    const size_t have = sizeof(expected) / sizeof(expected[0]);
    size_t i = 0;
    for (const VbProgram& p : vb_programs)
    {
        RunProgram(p, i < have ? &expected[i] : nullptr, print);
        i++;
    }
    for (const VbProgram& p : vb_programs)
        SoundLeftAlone(p, 48000);
    for (uint32_t rate : {8000u, 192000u}) // the least and the most Open takes
        SoundLeftAlone(vb_programs[1], rate);
    Refusals();
    HaltRunsOn();
    HaltAfterInterrupt(print);
    Colors();
    printf("Virtual Boy: %zu programs, %d pictures each, %s\n", i, kPictures, g_bad ? "FAILED" : "OK");
    return g_bad;
}
