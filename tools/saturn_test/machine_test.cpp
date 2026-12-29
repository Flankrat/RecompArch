// SPDX-License-Identifier: GPL-3.0-or-later
// recomparch_saturn_machine_test: the whole Saturn (runtime/saturn) without a window, on programs made here with the
// small assembler: the BIOS replacement's services, interrupts, both processors, the 68000, sound, both picture chips,
// pads, backup memory. No console file, no game.
// Usage: recomparch_saturn_machine_test [program file [frames [out.ppm]]]
//        recomparch_saturn_machine_test --compare CODE_LIBRARY program file [frames [cartridge MB]]
//        recomparch_saturn_machine_test --own own_program.elf [CODE_LIBRARY]
// The second runs the program twice, in the interpreter and with its compiled code (tools/saturn_sh2.py --library), and
// compares after every frame: registers, clocks, caches, memory, instruction counts, picture and sound. The third runs
// own_program.c, which checks itself, and looks at what it can't see: picture, sound and the save on the outside.
#include "family/family.h"
#include "platform/save_file.h"
#include "saturn/bios.h"
#include "saturn/saturn.h"
#include "saturn/sh2_code.h"
#include "saturn/sh2_asm.h"
#include "../test_harness/half_library.h"
#include "../test_harness/second_self.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <exception>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <map>
#include <mutex>
#include <random>
#include <string>
#include <thread>
#include <vector>
#ifdef _WIN32
#define NOMINMAX
#include <windows.h>
#else
#include <dlfcn.h>
#endif

extern "C" const RaFamily* ra_family_get(uint32_t host_abi);
namespace saturn_family { // (family.cpp)
bool ShareDue(uint64_t frames); // when the log gives the compiled share
bool IsDiscFile(const std::filesystem::path& file, uintmax_t size, const std::string& first);
}

namespace {

int g_checks, g_failed;
void Check(bool ok, const std::string& what)
{
    g_checks++;
    if (ok) return;
    g_failed++;
    std::printf("FAILED: %s\n", what.c_str());
}
void Same(uint32_t have, uint32_t want, const std::string& what)
{
    char text[64];
    std::snprintf(text, sizeof text, ": 0x%X instead of 0x%X", have, want);
    Check(have == want, what + (have == want ? "" : text));
}

std::map<int, std::vector<uint8_t>> g_saves;
std::string g_messages;

saturn::Callbacks TestCallbacks()
{
    saturn::Callbacks c{};
    c.log = [](void*, bool warning, const char* text) { g_messages += std::string(warning ? "warning: " : "") + text + "\n"; };
    c.load = [](void*, saturn::SaveKind kind, void* data, size_t size) {
        auto it = g_saves.find(int(kind));
        if (it == g_saves.end() || it->second.size() != size) return false;
        std::memcpy(data, it->second.data(), size);
        return true;
    };
    c.save = [](void*, saturn::SaveKind kind, const void* data, size_t size) {
        g_saves[int(kind)].assign(static_cast<const uint8_t*>(data), static_cast<const uint8_t*>(data) + size);
    };
    return c;
}

constexpr uint32_t kCode = 0x06004000, kResults = 0x06020000, kUncached = 0x20000000;

// A program under construction: the assembler plus what these tests repeat.
struct Code : saturn::Asm
{
    std::vector<uint16_t> memory;
    int result = 0;
    explicit Code(size_t halfwords = 0x4000) : Asm(nullptr, kCode, kCode), memory(halfwords) { words = memory.data(); }

    void Service(uint32_t pointer) { Const(0, pointer); Load(0, 0); Call(0); }
    void Bup(int function) { Const(0, 0x06000354); Load(0, 0); LoadAt(0, 0, function * 4); Call(0); }
    int Keep(int reg) { Const(1, kUncached | (kResults + result * 4)); Store(1, reg); PoolHere(); return result++; }
    void Write32(uint32_t address, uint32_t v) { Const(1, address); Const(0, v); Store(1, 0); }
    void Write16(uint32_t address, uint32_t v) { Const(1, address); Const(0, v); StoreW(1, 0); }
    void Write8(uint32_t address, int v) { Const(1, address); Set(0, v); StoreB(1, 0); }
    void WaitSmpc() { Const(1, 0x20100063); const uint32_t again = pc; LoadB(0, 1); Op(0xC801); BranchBack(false, again); }
    void Smpc(int command) { WaitSmpc(); Write8(0x20100063, 1); Write8(0x2010001F, command); }
    saturn::Program Done()
    {
        Pool();
        saturn::Program p;
        p.entry = kCode;
        std::vector<uint8_t> bytes;
        for (uint32_t a = kCode; a < pc; a += 2) { bytes.push_back(uint8_t(Word(a) >> 8)); bytes.push_back(uint8_t(Word(a))); }
        p.parts.push_back({ kCode, bytes });
        return p;
    }
};

uint32_t Result(int i) { return saturn::Peek32(kResults + i * 4); }

void PutText(uint32_t address, const char* text) { for (size_t i = 0; i <= std::strlen(text); i++) saturn::Poke(address + uint32_t(i), uint8_t(text[i])); }

struct Run { saturn::Frame last{}; int peak = 0; double seconds = 0; uint64_t sound_frames = 0; };
Run Frames(int n)
{
    Run r;
    for (int i = 0; i < n; i++)
    {
        saturn::RunFrame(r.last);
        r.seconds += r.last.seconds;
        r.sound_frames += r.last.sound_frames;
        for (uint32_t s = 0; s < r.last.sound_frames * 2; s++) r.peak = std::max(r.peak, std::abs(int(r.last.sound[s])));
    }
    return r;
}

constexpr uint32_t kTicks = 0x06021000, kInfo = 0x06022000, kData = 0x06022100, kBack = 0x06022800, kDirectory = 0x06023000,
                   kLibrary = 0x06024000, kConfig = 0x06023F00, kSlaveCount = 0x06021010, kTrapFlag = 0x06021020, kDate = 0x06023E00;

void TestMachine(bool pal)
{
    const std::string where = pal ? "50 Hz: " : "60 Hz: ";
    g_saves.clear(); g_messages.clear();
    saturn::Config config;
    config.pal = pal;
    if (pal) config.cache = saturn::Config::Cache::Full;                 // (both ways Mednafen has for the cache)
    saturn::Open(config, TestCallbacks());

    Code a;
    // handlers first, jumped over
    const uint32_t start = a.Op(0xA000);
    a.Nop();
    const uint32_t vblank = a.pc;            // (called as a function)
    a.Const(1, kUncached | kTicks); a.Load(0, 1); a.Add(0, 1); a.Store(1, 0);
    a.Const(1, kUncached | 0x06021300); a.Op(0x0002); a.Store(1, 0);  // stc sr,r0: what is held back meanwhile
    a.Const(1, 0x06000348); a.Load(0, 1); a.Const(1, kUncached | 0x06021304); a.Store(1, 0);
    a.Op(0x401E);                            // ldc r0,gbr: the program must have its own back afterwards
    a.Return();
    const uint32_t trap = a.pc;              // (the processor's own vector: ends with RTE)
    a.Push(0); a.Push(1); a.Const(1, kUncached | kTrapFlag); a.Const(0, 0xCAFE); a.Store(1, 0); a.Pop(1); a.Pop(0); a.ReturnFromInterrupt();
    const uint32_t second = a.pc;            // the second processor's program
    a.Const(1, kUncached | 0x06021308); a.Store(1, 15);
    a.Const(1, kUncached | kSlaveCount);
    const uint32_t again = a.pc;
    a.Load(0, 1); a.Add(0, 1); a.Store(1, 0); a.Bra(again); a.Nop();
    a.Pool();
    a.Word(start) |= uint16_t((a.pc - start - 4) / 2);

    // the 352-dot clock (halts everything, ends with an NMI)
    a.Set(4, 1); a.Service(0x06000320);
    a.Const(0, 0x06000324); a.Load(2, 0); const int clock = a.Keep(2);
    // interrupts: registered, read back, opened
    a.Set(4, 0x40); a.Const(5, vblank); a.Service(0x06000300);
    a.Set(4, 0x40); a.Service(0x06000304); const int handler = a.Keep(0);
    if (pal) { a.Const(4, 0x06021400); a.Service(0x06000280); } // (other levels and masks: put there below)
    a.Set(4, -2); a.Set(5, 0); a.Service(0x06000344);
    a.Const(0, 0x06000348); a.Load(2, 0); const int mask = a.Keep(2);
    a.Const(4, 0xFFFFFFEF); a.Set(5, 0x10); a.Service(0x06000344); // open and hold the same one: held
    a.Const(0, 0x06000348); a.Load(2, 0); const int mask2 = a.Keep(2);
    // semaphores
    a.Set(4, 5); a.Service(0x06000330); const int sem1 = a.Keep(0);
    a.Set(4, 5); a.Service(0x06000330); const int sem2 = a.Keep(0);
    a.Set(4, 5); a.Service(0x06000334);
    a.Set(4, 5); a.Service(0x06000330); const int sem3 = a.Keep(0);
    // a vector of the processor's own
    a.Set(4, 0x20); a.Const(5, trap); a.Service(0x06000310);
    a.Set(4, 0x20); a.Service(0x06000314); const int trap_back = a.Keep(0);
    a.Op(0xC320);                            // trapa #0x20
    // the second processor
    a.Write32(kUncached | 0x06000250, second);
    if (pal) a.Write32(kUncached | 0x060002AC, 0x060A0000); // (with a stack of its own)
    a.Smpc(0x02); a.PoolHere();
    // backup memory
    a.Const(4, 0x06025000); a.Const(5, kLibrary); a.Const(6, kConfig); a.Service(0x06000358);
    a.Set(4, 0); a.Set(5, 0); a.Bup(1); const int select = a.Keep(0);
    a.Set(4, 2); a.Set(5, 0); a.Bup(1); const int floppy = a.Keep(0);
    a.Set(4, 0); a.Const(5, 1000); a.Const(6, 0x06023D00); a.Bup(3); const int stat = a.Keep(0);
    a.Set(4, 0); a.Const(5, kInfo); a.Const(6, kBack); a.Bup(5); const int missing = a.Keep(0);
    a.Set(4, 0); a.Const(5, kInfo); a.Const(6, kData); a.Set(7, 1); a.Bup(4); const int write1 = a.Keep(0);
    a.Set(4, 0); a.Const(5, kInfo); a.Const(6, kData); a.Set(7, 1); a.Bup(4); const int write2 = a.Keep(0);
    a.Set(4, 1); a.Const(5, kInfo); a.Const(6, kData); a.Set(7, 0); a.Bup(4); const int write3 = a.Keep(0);
    a.Const(1, 0xFFFFFE92); a.Set(0, 0x11); a.StoreB(1, 0); // the cache on, with the old memory in it
    a.Const(1, kBack); a.Load(0, 1); const int before = a.Keep(0);
    a.Set(4, 0); a.Const(5, kInfo); a.Const(6, kBack); a.Bup(5); const int read = a.Keep(0);
    a.Const(1, kBack); a.Load(0, 1); const int after = a.Keep(0);
    a.Set(4, 0); a.Const(5, kInfo); a.Const(6, kData); a.Bup(8); const int verify = a.Keep(0);
    a.Set(4, 0); a.Const(5, 0x06022080); a.Set(6, 4); a.Const(7, kDirectory); a.Bup(7); const int listed = a.Keep(0);
    a.Set(4, 1); a.Const(5, kInfo); a.Bup(6); const int removed = a.Keep(0);
    a.Set(4, 1); a.Const(5, kInfo); a.Bup(6); const int removed2 = a.Keep(0);
    a.Const(4, 0x01797F2B); a.Const(5, kDate); a.Bup(9);
    a.Const(4, kDate); a.Bup(10); const int date = a.Keep(0);
    // the 68000: its vectors and program into sound memory, then on
    a.Smpc(0x07);
    a.WaitSmpc();
    a.Write16(0x25B00400, 0x020F);
    a.Write32(0x25A00000, 0x00000800); a.Write32(0x25A00004, 0x00000400);
    a.Write32(0x25A00400, 0x33FC1234); a.Write32(0x25A00404, 0x00001000); a.Write16(0x25A00408, 0x60FE); // move.w #$1234,$1000; bra *
    a.PoolHere();
    a.Smpc(0x06); a.PoolHere();
    // sound: noise on slot 0, straight out
    static const uint16_t slot[] = { 0x0000, 0x0000, 0x0000, 0x0100, 0x001F, 0x001F, 0x0000, 0x0000, 0x0000, 0x0000, 0x0000, 0xE000 };
    for (int i = 11; i > 0; i--) a.Write16(0x25B00000 + i * 2, slot[i]);
    a.Write16(0x25B00000, 0x18A0);
    a.PoolHere();
    // the background picture chip: a blue backdrop, no layers, sprites in front
    a.Write16(0x25E08000, 0xFC00); a.Write16(0x25F80020, 0x0000); a.Write16(0x25F800AC, 0x0000); a.Write16(0x25F800AE, 0x4000);
    a.Write16(0x25F800F0, 0x0707); a.Write16(0x25F800E0, 0x0020); a.Write16(0x25F80000, 0x8001);
    a.PoolHere();
    // the sprite chip: clip, origin, a green rectangle, end
    static const uint16_t list[4][16] = {
        { 0x0009, 0, 0, 0, 0, 0, 0, 0, 0, 0, 351, 223 },
        { 0x000A },
        { 0x0004, 0, 0x00C0, 0x83E0, 0, 0, 50, 60, 149, 60, 149, 99, 50, 99 },
        { 0x8000 },
    };
    for (int c = 0; c < 4; c++)
    {
        for (int i = 0; i < 16; i++) a.Write16(0x25C00000 + c * 32 + i * 2, list[c][i]);
        a.PoolHere();
    }
    a.Write16(0x25D00000, 0); a.Write16(0x25D00002, 0); a.Write16(0x25D00006, 0); a.Write16(0x25D00008, 0);
    a.Write16(0x25D0000A, 0x58FF); a.Write16(0x25D00004, 2);
    a.PoolHere();
    a.Const(0, 0x12345678); a.Op(0x401E);    // ldc r0,gbr: interrupts must keep it
    // for ever: once a frame ask for the pads and copy the answer
    const uint32_t forever = a.pc;
    a.Const(2, kUncached | kTicks); a.Load(3, 2);
    const uint32_t same = a.pc;
    a.Load(0, 2); a.Op(0x3030);              // cmp/eq r3,r0
    a.BranchBack(true, same);
    a.WaitSmpc();
    a.Write8(0x20100001, 0); a.Write8(0x20100003, 8); a.Write8(0x20100005, int8_t(0xF0));
    a.Smpc(0x10); a.WaitSmpc();
    a.Const(1, 0x20100021); a.Const(2, kUncached | 0x06021100); a.Set(3, 8);
    const uint32_t copy = a.pc;
    a.LoadB(0, 1); a.StoreB(2, 0); a.Add(1, 2); a.Add(2, 1); a.Op(0x4310); // dt r3
    a.BranchBack(false, copy);
    a.Const(1, 0x25A01000); a.Op(0x6011); a.Const(2, kUncached | 0x06021200); a.Store(2, 0); // mov.w @r1,r0
    a.Op(0x0012); a.Const(2, 0x12345678); a.Op(0x202A);              // stc gbr,r0; xor r2,r0
    a.Const(2, kUncached | 0x06021204); a.Load(3, 2); a.Or(0, 3); a.Store(2, 0); // (any difference in any frame stays)
    a.PoolHere();
    a.Const(0, forever); a.Jump(0);
    const saturn::Program program = a.Done();

    saturn::Start(program);
    for (int i = 0; i < 1000; i++) saturn::Poke(kData + i, uint8_t(i * 7 + 3));
    PutText(kInfo, "OWNTEST_01");
    PutText(kInfo + 12, "a comment");
    saturn::Poke(kInfo + 22, 1);
    saturn::Poke(kInfo + 30, 1000 >> 8); saturn::Poke(kInfo + 31, 1000 & 0xFF);
    PutText(0x06022080, "OWN");
    for (int s = 0; s < 32; s++) { saturn::Poke(0x06021400 + s * 4 + 1, 0xA0); saturn::Poke(0x06021400 + s * 4 + 2, 0x80); saturn::Poke(0x06021400 + s * 4 + 3, 0x01); }
    saturn::SetPad(0, true, saturn::kA | saturn::kRight | saturn::kL);
    const Run run = Frames(40);

    Same(Result(clock), 1, where + "clock change is remembered");
    Same(Result(handler), vblank, where + "interrupt handler read back");
    Same(Result(mask), 0xFFFFFFFE, where + "interrupt mask");
    Same(Result(mask2), 0xFFFFFFFE, where + "interrupt mask, opened and held at once");
    Same(saturn::Peek32(0x06021204), 0, where + "an interrupt keeps the program's registers");
    Same(saturn::Peek32(0x06021300) & 0xF0, pal ? 0xA0 : 0xF0, where + "the processor's level while an interrupt is handled");
    Same(saturn::Peek32(0x06021304), 0xFFFFFFFF, where + "the SCU's mask meanwhile");
    Same(saturn::Peek32(0x06021308), pal ? 0x060A0000 : 0x06001000, where + "the second processor's stack");
    Same(Result(sem1), 1, where + "semaphore free");
    Same(Result(sem2), 0, where + "semaphore taken");
    Same(Result(sem3), 1, where + "semaphore free again");
    Same(Result(trap_back), trap, where + "processor vector read back");
    Same(saturn::Peek32(kTrapFlag), 0xCAFE, where + "trap handler ran");
    const uint32_t ticks = saturn::Peek32(kTicks);
    Check(ticks >= 30 && ticks <= 40, where + "one interrupt a frame (" + std::to_string(ticks) + ")");
    Check(saturn::Peek32(kSlaveCount) > 100000, where + "second processor runs (" + std::to_string(saturn::Peek32(kSlaveCount)) + ")");
    Same(Result(select), 0, where + "backup memory there");
    Same(Result(floppy), 1, where + "floppy drive not there");
    Same(Result(stat), 0, where + "backup status");
    Same(saturn::Peek32(0x06023D00), 0x8000, where + "backup size");
    Same(saturn::Peek32(0x06023D04), 512, where + "backup blocks");
    Same(saturn::Peek32(0x06023D08), 64, where + "backup block size");
    Same(saturn::Peek32(0x06023D10), 510, where + "backup free blocks");
    Same(Result(missing), 5, where + "reading what isn't there");
    Same(Result(write1), 0, where + "write");
    Same(Result(write2), 6, where + "write without overwriting");
    Same(Result(write3), 0, where + "write to the cartridge");
    Same(Result(read), 0, where + "read");
    Same(Result(before), 0, where + "nothing there before");
    Same(Result(after), 0x030A1118, where + "the cache doesn't hide what was read");
    bool equal = true;
    for (int i = 0; i < 1000; i++) equal &= saturn::Peek(kBack + i) == uint8_t(i * 7 + 3);
    Check(equal, where + "what was read is what was written");
    Same(Result(verify), 0, where + "verify");
    Same(Result(listed), 1, where + "directory count");
    std::string name;
    for (int i = 0; i < 11 && saturn::Peek(kDirectory + i); i++) name += char(saturn::Peek(kDirectory + i));
    Check(name == "OWNTEST_01", where + "directory name '" + name + "'");
    Same(saturn::Peek32(kDirectory + 28), 1000, where + "directory size");
    Same(saturn::Peek32(kDirectory + 32) >> 16, 18, where + "directory blocks");
    Same(Result(removed), 0, where + "delete");
    Same(Result(removed2), 5, where + "delete again");
    Same(Result(date), 0x01797F2B, where + "date there and back");
    Same(saturn::Peek32(kDate), 0x2F010E07, where + "year, month, day, hour"); // Thursday, 2027-1-14 07:07
    Same(saturn::Peek32(kDate + 4) >> 16, 0x0704, where + "minute, day of the week");
    Same(saturn::Peek32(0x06021200) & 0xFFFF, 0x1234, where + "68000's program ran");
    Check(run.peak > 1000 && run.peak <= 32768, where + "sound (peak " + std::to_string(run.peak) + ")");
    Same(saturn::Peek(0x06021100), 0xF1, where + "one pad on the first socket");
    Same(saturn::Peek(0x06021101), 0x02, where + "it's a standard pad");
    Same(saturn::Peek(0x06021102), 0x7B, where + "A and right pressed");
    Same(saturn::Peek(0x06021103) & 0xF8, 0xF0, where + "L pressed");
    Same(saturn::Peek(0x06021104), 0xF0, where + "nothing on the second socket");
    const saturn::Frame& f = run.last;
    Same(f.width, 352, where + "picture width");
    Same(f.height, pal ? 288 : 240, where + "picture height");
    const uint32_t border = (f.height - 224) / 2;
    const auto at = [&](uint32_t x, uint32_t y) { return f.pixels[(y + border) * f.pitch + x] & 0xFFFFFF; };
    if (f.width == 352)
    {
        Check((at(10, 10) & 0xFF) >= 0xF8 && !(at(10, 10) & 0xFFFF00), where + "blue backdrop");
        Check(((at(100, 80) >> 8) & 0xFF) >= 0xF8 && !(at(100, 80) & 0xFF00FF), where + "green rectangle");
        Same(at(49, 80), at(10, 10), where + "left of the rectangle");
        Same(at(50, 60), at(100, 80), where + "its corner");
        Same(at(149, 99), at(100, 80), where + "its other corner");
        Same(at(150, 80), at(10, 10), where + "right of it");
        Same(at(100, 100), at(10, 10), where + "below it");
    }
    const double rate = 40 / run.seconds;
    Check(std::fabs(rate - (pal ? 50.0 : 59.9)) < 0.7, where + "frame rate " + std::to_string(rate));
    Check(std::fabs(run.sound_frames / run.seconds - 44100) < 100, where + "sound rate " + std::to_string(run.sound_frames / run.seconds));
    Check(g_messages.empty(), where + "messages: " + g_messages);

    saturn::Close();
    Check(g_saves[0].size() == 0x8000 && g_saves[1].size() == 0x80000 && g_saves[2].size() == 12, where + "saves were kept");
    // on again: the save is still there
    saturn::Open(config, TestCallbacks());
    Code b;
    b.Const(4, 0x06025000); b.Const(5, kLibrary); b.Const(6, kConfig); b.Service(0x06000358);
    b.Set(4, 0); b.Const(5, kInfo); b.Const(6, kBack); b.Bup(5); const int read2 = b.Keep(0);
    b.Op(0xFFFF);                            // an instruction that doesn't exist
    saturn::Start(b.Done());
    PutText(kInfo, "OWNTEST_01");
    Frames(5);
    Same(Result(read2), 0, where + "save read after switching off");
    Same(saturn::Peek(kBack + 999), uint8_t(999 * 7 + 3), where + "its last byte");
    Check(g_messages.find("stopped") != std::string::npos, where + "a fault is said: " + g_messages);
    saturn::Close();
}

void TestReader()
{
    saturn::Program p;
    std::string error;
    Check(!saturn::ReadProgram({}, p, error) && !error.empty(), "empty file refused");
    std::vector<uint8_t> flat(100, 9);
    Check(saturn::ReadProgram(flat, p, error) && p.entry == 0x06004000 && p.parts.size() == 1, "plain code");
    Check(!saturn::ReadProgram(std::vector<uint8_t>(0x100000), p, error), "too big refused");
    std::vector<uint8_t> elf(52 + 32 + 8);
    const auto put = [&](size_t at, uint32_t v, int n) { for (int i = 0; i < n; i++) elf[at + i] = uint8_t(v >> 8 * (n - 1 - i)); };
    put(0, 0x7F454C46, 4); elf[4] = 1; elf[5] = 2; put(18, 42, 2); put(24, 0x06004000, 4); put(28, 52, 4); put(42, 32, 2); put(44, 1, 2);
    put(52, 1, 4); put(56, 84, 4); put(60, 0x06004000, 4); put(68, 8, 4); put(72, 64, 4); put(84, 0xAFFE0009, 4);
    Check(saturn::ReadProgram(elf, p, error) && p.parts.size() == 1 && p.parts[0].data.size() == 64 && p.parts[0].data[0] == 0xAF, "ELF: " + error);
    for (size_t cut = 4; cut < elf.size(); cut++) // must refuse, not crash
        Check(!saturn::ReadProgram(std::vector<uint8_t>(elf.begin(), elf.begin() + cut), p, error), "cut ELF refused");
    put(60, 0x06100000 - 8, 4);
    Check(!saturn::ReadProgram(elf, p, error), "outside memory refused");
    put(60, 0x06004000, 4);
    put(24, 0x06100000, 4);
    Check(!saturn::ReadProgram(elf, p, error), "start outside memory refused");
    put(24, 0x06004000, 4); put(72, 4, 4);
    Check(!saturn::ReadProgram(elf, p, error), "a part bigger in the file than in memory refused");
    put(72, 64, 4); elf[5] = 1;
    Check(!saturn::ReadProgram(elf, p, error), "little-endian refused");
    // a small file that names far more memory than the console has
    elf.assign(52 + 32 * 3000, 0);
    put(0, 0x7F454C46, 4); elf[4] = 1; elf[5] = 2; put(18, 42, 2); put(24, 0x06004000, 4); put(28, 52, 4); put(42, 32, 2); put(44, 3000, 2);
    for (size_t at = 52; at < elf.size(); at += 32) { put(at, 1, 4); put(at + 8, 0x06000000, 4); put(at + 20, 0x100000, 4); }
    Check(!saturn::ReadProgram(elf, p, error) && p.parts.size() <= 2, "3000 parts of 1 MB refused");
}

// ---- the backup memory's services against a model of them, on random calls -----------------------

uint32_t Ask(uint32_t service, uint32_t r4, uint32_t r5, uint32_t r6, uint32_t r7) // (bios.cpp: the frame a stub makes)
{
    const uint32_t frame = 0x06030000, words[8] = { service, r4, r5, r6, r7, 0, 0, 0 };
    for (int i = 0; i < 32; i++) saturn::Poke(frame + i, uint8_t(words[i / 4] >> (24 - 8 * (i % 4))));
    saturn::BiosCall(frame);
    return saturn::Peek32(frame + 20);
}
enum { kAskWrite = 6, kAskRead, kAskDelete, kAskDirectory, kAskVerify, kAskStatus = 5 };
constexpr uint32_t kAskInfo = 0x06031000, kAskData = 0x06040000, kAskBack = 0x06060000, kAskList = 0x06032000;

void AskAbout(const std::string& name, uint32_t size)
{
    for (int i = 0; i < 36; i++) saturn::Poke(kAskInfo + i, i < int(name.size()) ? uint8_t(name[i]) : 0);
    for (int i = 0; i < 4; i++) saturn::Poke(kAskInfo + 28 + i, uint8_t(size >> (24 - 8 * i)));
}

saturn::Program Idle() // (a program that does nothing: bra to itself)
{
    saturn::Program p;
    std::string error;
    saturn::ReadProgram({ 0xAF, 0xFE, 0x00, 0x09 }, p, error);
    return p;
}

void TestBackupMemory()
{
    struct Memory
    {
        uint32_t blocks, block;
        std::map<std::string, std::vector<uint8_t>> saves;
        uint32_t Needs(size_t bytes) const // the first block has room for block - 34, the others for block - 4; 2 a block for the list
        {
            uint32_t n = 1;
            while (bytes + 2 * n > (block - 34) + size_t(n - 1) * (block - 4)) n++;
            return n;
        }
        uint32_t Free() const { uint32_t n = blocks - 2; for (const auto& s : saves) n -= Needs(s.second.size()); return n; }
    } memory[2] = { { 512, 64, {} }, { 1024, 512, {} } };
    g_saves.clear(); g_messages.clear();
    saturn::Open({}, TestCallbacks());
    saturn::Start(Idle());
    std::mt19937 random(1994);
    int wrong = 0, full = 0;
    const auto expect = [&](uint32_t have, uint32_t want, const std::string& what) {
        if (have != want && ++wrong <= 5) std::printf("  backup memory, %s: %d instead of %d\n", what.c_str(), int(have), int(want));
    };
    for (int call = 0; call < 3000; call++)
    {
        const uint32_t device = random() % 2;
        Memory& m = memory[device];
        const std::string name = random() % 6 ? "GAME_" + std::to_string(random() % 30) : "ELEVENCHAR" + std::string(1, char('A' + random() % 3));
        const auto there = m.saves.find(name);
        const bool has = there != m.saves.end();
        switch (random() % 6)
        {
        case 0: case 1: case 2:
        {
            std::vector<uint8_t> data(random() % 8 ? random() % (device ? 60000 : 3000) : random() % 70);
            for (size_t i = 0; i < data.size(); i++) saturn::Poke(kAskData + uint32_t(i), data[i] = uint8_t(random()));
            AskAbout(name, uint32_t(data.size()));
            const bool keep = random() % 3 == 0;
            const uint32_t room = m.Free() + (has ? m.Needs(there->second.size()) : 0);
            const uint32_t want = has && keep ? 6 : m.Needs(data.size()) > room ? 4 : 0;
            expect(Ask(kAskWrite, device, kAskInfo, kAskData, keep), want, "write " + name);
            full += want == 4;
            if (!want) m.saves[name] = data;
            break;
        }
        case 3:
            AskAbout(name, 0);
            expect(Ask(kAskRead, device, kAskInfo, kAskBack, 0), has ? 0 : 5, "read " + name);
            if (!has) break;
            for (size_t i = 0; i < there->second.size(); i++)
                if (saturn::Peek(kAskBack + uint32_t(i)) != there->second[i]) { expect(uint32_t(i), uint32_t(there->second.size()), "contents of " + name); break; }
            expect(Ask(kAskVerify, device, kAskInfo, kAskBack, 0), 0, "verify " + name);
            if (there->second.empty()) break;
            saturn::Poke(kAskBack + uint32_t(there->second.size()) - 1, uint8_t(~there->second.back()));
            expect(Ask(kAskVerify, device, kAskInfo, kAskBack, 0), 7, "verify, last byte different, " + name);
            break;
        case 4:
            AskAbout(name, 0);
            expect(Ask(kAskDelete, device, kAskInfo, 0, 0), has ? 0 : 5, "delete " + name);
            if (has) m.saves.erase(there);
            break;
        default:
        {
            AskAbout("GAME_1", 0);
            uint32_t count = 0;
            for (const auto& s : m.saves) count += s.first.starts_with("GAME_1");
            expect(Ask(kAskDirectory, device, kAskInfo, 40, kAskList), count, "directory");
            if (count)
            {
                saturn::Poke(kAskList, 0xEE);
                expect(Ask(kAskDirectory, device, kAskInfo, count - 1, kAskList), uint32_t(-int(count)), "directory, table too small");
                expect(saturn::Peek(kAskList), 0xEE, "a table that is too small stays as it was");
            }
            Ask(kAskStatus, device, 0, 0x06033000, 0);
            expect(saturn::Peek32(0x06033010), m.Free(), "free blocks");
        }
        }
    }
    Same(uint32_t(wrong), 0, "backup memory: 3000 random calls as the model");
    Check(full > 20, "backup memory: some found no room (" + std::to_string(full) + ")");

    // both memories are written when the console is switched off at once, and everything is there afterwards
    g_saves.clear();
    AskAbout("LAST", 4);
    for (const uint32_t device : { 0u, 1u })
    {
        for (auto it = memory[device].saves.begin(); it != memory[device].saves.end() && memory[device].Free() < 1; it = memory[device].saves.erase(it))
        {
            AskAbout(it->first, 0);
            Ask(kAskDelete, device, kAskInfo, 0, 0);
        }
        AskAbout("LAST", 4);
        Same(Ask(kAskWrite, device, kAskInfo, kAskData, 0), 0, "backup memory: a last save");
        memory[device].saves["LAST"] = { saturn::Peek(kAskData), saturn::Peek(kAskData + 1), saturn::Peek(kAskData + 2), saturn::Peek(kAskData + 3) };
    }
    saturn::Close();
    saturn::Open({}, TestCallbacks());
    saturn::Start(Idle());
    int lost = 0;
    for (const uint32_t device : { 0u, 1u })
        for (const auto& s : memory[device].saves)
        {
            AskAbout(s.first, 0);
            bool same = Ask(kAskRead, device, kAskInfo, kAskBack, 0) == 0;
            for (size_t i = 0; same && i < s.second.size(); i++) same = saturn::Peek(kAskBack + uint32_t(i)) == s.second[i];
            lost += !same;
        }
    Same(uint32_t(lost), 0, "backup memory: saves missing after switching off and on");
    // a save whose chain of blocks leads nowhere is said to be broken, not read
    saturn::Close();
    std::vector<uint8_t>& kept = g_saves[0];
    for (size_t at = 128; at < kept.size(); at += 64)
        if (!std::memcmp(&kept[at + 4], "LAST", 5)) { kept[at + 34] = 0x7F; kept[at + 35] = 0xFF; }
    saturn::Open({}, TestCallbacks());
    saturn::Start(Idle());
    AskAbout("LAST", 0);
    Same(Ask(kAskRead, 0, kAskInfo, kAskBack, 0), 8, "backup memory: a broken save");
    Check(g_messages.empty(), "backup memory: messages: " + g_messages);
    saturn::Close();
}

// Both rotation layers on (BGON bit 4 RBG0, bit 5 RBG1) with the rotation parameter mode RPMD = 2 or 3, as NiGHTS' runaway copy once
// left the registers. RBG1 takes parameter set B, so RBG0 must use set A only; the picture chip's tables for the sets have two
// entries. Before dc027a8a every dot got set 3: a read past KTCTL and a write past a two-entry local on the render thread's
// stack (Windows: exit 0xC0000409). Without the address checker the bad reads usually pass unseen; with it (asan_wsl.sh) this fails.
void TestRotationModes()
{
    g_messages.clear();
    for (const uint16_t rpmd : { 2, 3 })
    {
        saturn::Open(saturn::Config{}, TestCallbacks());
        Code a;
        a.Write16(0x25F800B0, rpmd);         // RPMD: rotation parameter mode 2 or 3
        a.Write16(0x25F80020, 0x0030);       // BGON: RBG0 and RBG1 on
        a.Write16(0x25F80000, 0x8000);       // TVMD: display on, 320 dots
        a.PoolHere();
        const uint32_t self = a.pc;
        a.Bra(self); a.Nop();                // then wait for ever
        saturn::Start(a.Done());
        const Run run = Frames(5);           // DrawLine -> SetupRotVars on every visible line
        Check(run.last.width >= 320 && run.last.height >= 224, "rotation layers, RPMD " + std::to_string(rpmd) + ": a picture comes"); // (320 dots + Mednafen's overscan)
        saturn::Close();
    }
    Check(g_messages.empty(), "rotation layers: messages: " + g_messages);
}

// When the family's log gives the compiled share: at 600 frames and each time the count doubles, never between.
// (Before, only at frame 600 and at the end: the hub, whose window closing ends the program, showed only a share from the logos.)
void TestShareDue()
{
    for (uint64_t f : { 0ull, 1ull, 300ull, 599ull, 601ull, 1800ull, 3000ull, 3600ull, 6000ull, 9599ull })
        Check(!saturn_family::ShareDue(f), "compiled share: not said at frame " + std::to_string(f));
    for (uint64_t f : { 600ull, 1200ull, 2400ull, 4800ull, 9600ull, 19200ull, 600ull << 20 })
        Check(saturn_family::ShareDue(f), "compiled share: said at frame " + std::to_string(f));
}

void TestDiscOrProgram()
{
    const std::string elf = "\x7F" "ELF", sync("\0\xFF\xFF\xFF", 4), code("\xAF\xFE\0\x09", 4);
    constexpr uintmax_t kLarge = 5u << 20;
    using saturn_family::IsDiscFile;
    Check(!IsDiscFile("rom.bin", 4000, elf) && !IsDiscFile("rom.bin", kLarge, elf), "disc or program: an installed program, small and large");
    Check(!IsDiscFile("rom.bin", 4000, code), "disc or program: plain code");
    Check(IsDiscFile("game.bin", kLarge, sync) && IsDiscFile("small.bin", 4000, sync) && IsDiscFile("game.IMG", kLarge, "SEGA"), "disc or program: a disc's tracks");
    Check(IsDiscFile("game.cue", 90, "FILE") && IsDiscFile("game.chd", 90, "MCom") && IsDiscFile("game.iso", 90, "SEGA"), "disc or program: list file, packed, plain");
}

// The console family's library as the hub uses it, with a stand-in for the hub.
std::filesystem::path g_folder;
std::atomic<int> g_pictures{ 0 }, g_sound_frames{ 0 };
std::atomic<uint32_t> g_picture_size{ 0 };
void TestFamily()
{
    namespace fs = std::filesystem;
    g_folder = fs::temp_directory_path() / ("saturn_test_" + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
    fs::create_directories(g_folder);
    RaHost host{};
    host.struct_size = sizeof(host);
    host.abi = RA_FAMILY_ABI;
    host.path = [](const RaHost*, RaPathKind, char* out, size_t size) {
        const std::u8string s = g_folder.u8string();
        if (s.size() >= size) return RA_ERR_ARGS;
        std::memcpy(out, s.c_str(), s.size() + 1);
        return RA_OK;
    };
    host.setting = [](const RaHost*, const char* key) -> const char* { return std::strcmp(key, "saturn.television") ? nullptr : "50"; };
    host.present = [](const RaHost*, const RaFrame* f) { g_pictures++; g_picture_size = f->width << 16 | f->height; return RA_OK; };
    host.audio_push = [](const RaHost*, const RaAudioBlock* b) { g_sound_frames += int(b->frames); return RA_OK; };
    host.pad = [](const RaHost*, uint32_t port, RaPad* p) { p->connected = port == 0; p->buttons = 0x1007; return RA_OK; }; // A, left, up and down
    host.log = [](const RaHost*, RaLogLevel, const char*, const char* text) { g_messages += std::string(text) + "\n"; };
    g_messages.clear();

    const RaFamily* f = ra_family_get(RA_FAMILY_ABI);
    Check(f && !ra_family_get(RA_FAMILY_ABI + 1), "family: only its own interface version");
    if (!f) return;
    RaGameInfo game{};
    game.struct_size = sizeof(game);
    game.console = "gc";
    Check(f->probe(&host, &game) == 0, "family: another console's game");
    game.console = "saturn";
    Check(f->probe(&host, &game) == 1, "family: its own console");
    char error[256] = "";
    const std::string nothing = (g_folder / "none.elf").string();
    game.disc_image = nothing.c_str();
    Check(!f->open(&host, &game, error, sizeof error) && *error, "family: a missing file is said");

    Code a;                                  // writes a save, then stays
    a.Const(4, 0x06025000); a.Const(5, kLibrary); a.Const(6, kConfig); a.Service(0x06000358);
    a.Set(4, 0); a.Const(5, kCode + 0x1000); a.Const(6, kCode); a.Set(7, 0); a.Bup(4);
    a.PoolHere();
    const uint32_t stay = a.pc;              // asks for the pads over and over
    a.WaitSmpc();
    a.Write8(0x20100001, 0); a.Write8(0x20100003, 8); a.Write8(0x20100005, int8_t(0xF0));
    a.Smpc(0x10); a.WaitSmpc();
    a.Const(1, 0x20100021); a.LoadB(0, 1); a.Op(0x88F1);             // cmp/eq #-15,r0: one pad has answered
    const uint32_t not_yet = a.BranchLater(false);
    a.Const(1, 0x20100025); a.LoadB(0, 1); a.Const(2, kUncached | 0x06021100); a.StoreB(2, 0);
    a.Land(not_yet);
    a.PoolHere();
    a.Const(0, stay); a.Jump(0);
    std::vector<uint8_t> bytes = a.Done().parts[0].data;
    bytes.resize(0x1000 + 32);
    std::memcpy(&bytes[0x1000], "FAMILYTEST", 10);
    bytes[0x1000 + 31] = 100;
    const std::string file = (g_folder / "program.bin").string();
    std::ofstream(file, std::ios::binary).write(reinterpret_cast<const char*>(bytes.data()), std::streamsize(bytes.size()));
    game.disc_image = file.c_str();
    RaGame* g = f->open(&host, &game, error, sizeof error);
    Check(g != nullptr, std::string("family: opens: ") + error);
    if (!g) return;
    std::thread player([&] { f->start(g); });
    const auto wait = [](auto ready) { for (int i = 0; i < 1000 && !ready(); i++) std::this_thread::sleep_for(std::chrono::milliseconds(20)); return ready(); };
    Check(wait([&] { return g_pictures > 20; }), "family: pictures come");
    Same(g_picture_size & 0xFFFF, 288, "family: the setting for 50 Hz is used");
    Check(g_sound_frames > 10000, "family: sound comes");
    const auto saved_now = [] {
        std::ifstream in(g_folder / "backup.bkr", std::ios::binary);
        return std::string((std::istreambuf_iterator<char>(in)), {}).find("FAMILYTEST") != std::string::npos;
    };
    Check(wait([&] { return g_pictures > 45; }) && saved_now(), "family: a save is on the disk within a second");
    f->pause(g, 1);
    Check(f->state(g) == RA_STATE_PAUSED, "family: pauses");
    const int before = g_pictures;
    std::this_thread::sleep_for(std::chrono::milliseconds(200));
    Check(g_pictures == before, "family: nothing runs while paused");
    f->pause(g, 0);
    Check(wait([&] { return g_pictures > before + 3; }), "family: goes on");
    f->reset(g);
    // (until its save has rested: a stop before that lets the console run on, with no button held)
    Check(wait([&] { return g_pictures > before + 60; }), "family: goes on after a reset");
    Same(uint32_t(f->stop(g)), RA_OK, "family: stops");
    Same(uint32_t(f->state(g)), RA_STATE_STOPPING, "family: and only comes back when it has");
    Same(saturn::Peek(0x06021100), 0xBB, "family: the pad: A and left, and not up and down at once");
    player.join();
    std::error_code ec;
    Same(uint32_t(fs::file_size(g_folder / "backup.bkr", ec)), 0x8000, "family: the save is there after stopping");
    std::ifstream in(g_folder / "backup.bkr", std::ios::binary);
    const std::string saved((std::istreambuf_iterator<char>(in)), {});
    Check(saved.find("FAMILYTEST") != std::string::npos, "family: with the game's name in it");
    in.close();
    Check(g_messages.empty(), "family: messages: " + g_messages);
    fs::remove_all(g_folder, ec);
}

// ---- the player's save file: never lost, whatever state it is in ---------------------------------

std::mutex g_told_lock;
std::string g_told;
std::string g_family_log, g_family_code; // (what the family logged; the library of compiled code it is given)
bool g_family_interpret = false;         // the setting: no compiled code
std::string Told() { std::lock_guard<std::mutex> l(g_told_lock); return g_told; }

std::string Bytes(const std::filesystem::path& file)
{
    std::ifstream in(file, std::ios::binary);
    return { std::istreambuf_iterator<char>(in), {} };
}

// Plays `program` through the family's own functions until `done` (at most some seconds). "": all right, else the reason.
RaGame* g_family_game;
const char* g_program_name = "program.bin";
template <class F> std::string PlayFamily(const std::vector<uint8_t>& program, F done)
{
    static RaHost host = [] {
        RaHost h{};
        h.struct_size = sizeof(h);
        h.abi = RA_FAMILY_ABI;
        h.path = [](const RaHost*, RaPathKind, char* out, size_t size) {
            const std::u8string s = g_folder.u8string();
            if (s.size() >= size) return RA_ERR_ARGS;
            std::memcpy(out, s.c_str(), s.size() + 1);
            return RA_OK;
        };
        h.setting = [](const RaHost*, const char* key) -> const char* { return g_family_interpret && !std::strcmp(key, "saturn.compiled") ? "0" : nullptr; };
        h.present = [](const RaHost*, const RaFrame*) { g_pictures++; return RA_OK; };
        h.audio_push = [](const RaHost*, const RaAudioBlock*) { return RA_OK; };
        h.pad = [](const RaHost*, uint32_t, RaPad* p) { p->connected = 0; return RA_OK; };
        h.log = [](const RaHost*, RaLogLevel, const char*, const char* text) { std::lock_guard<std::mutex> l(g_told_lock); g_family_log += std::string(text) + "\n"; };
        h.notice = [](const RaHost*, RaNoticeKind, const char*, const char* text) { std::lock_guard<std::mutex> l(g_told_lock); g_told += std::string(text) + "\n"; };
        return h;
    }();
    const std::string file = (g_folder / g_program_name).string();
    std::ofstream(file, std::ios::binary).write(reinterpret_cast<const char*>(program.data()), std::streamsize(program.size()));
    { std::lock_guard<std::mutex> l(g_told_lock); g_told.clear(); g_family_log.clear(); }
    g_pictures = 0;
    RaGameInfo game{};
    game.struct_size = sizeof(game);
    game.console = "saturn";
    game.disc_image = file.c_str();
    game.game_code_lib = g_family_code.c_str();
    char error[256] = "";
    const RaFamily* f = ra_family_get(RA_FAMILY_ABI);
    RaGame* g = f->open(&host, &game, error, sizeof error);
    if (!g) return *error ? error : "?";
    g_family_game = g;
    std::thread player([&] { f->start(g); });
    for (int i = 0; i < 1500 && !(g_pictures > 40 && done()); i++) std::this_thread::sleep_for(std::chrono::milliseconds(20));
    const bool stopped = f->stop(g) == RA_OK;
    player.join();
    return stopped ? "" : "did not stop";
}

// The program of its own that is ended by force: 64 bytes all alike in the current folder's save, then a rest of 0.6 seconds, over and over
int Saver()
{
    g_folder = std::filesystem::current_path();
    Code a;
    a.Set(0, 1);
    const uint32_t anew = a.pc;
    a.Const(1, 0x20180001 + 0x7F00 * 2); a.Set(3, 0x40);
    a.PoolHere();
    const uint32_t again = a.pc;
    a.StoreB(1, 0); a.Add(1, 2);
    a.Op(0x4310);                            // dt r3
    a.BranchBack(false, again);
    a.Const(2, 4300000);
    a.PoolHere();
    const uint32_t wait = a.pc;
    a.Op(0x4210);                            // dt r2
    a.BranchBack(false, wait);
    a.Add(0, 1);
    a.Bra(anew); a.Nop();
    g_program_name = "saver.bin";
    while (true) PlayFamily(a.Done().parts[0].data, [] { return false; });
}

void TestFamilySaves()
{
    namespace fs = std::filesystem;
    const fs::path file = g_folder / "backup.bkr", first = g_folder / "backup.damaged1.bkr", second = g_folder / "backup.damaged2.bkr";
    const std::vector<uint8_t> idle = { 0xAF, 0xFE, 0x00, 0x09 }; // never touches a save
    const auto at_once = [] { return true; };
    std::error_code ec;
    fs::remove_all(g_folder, ec);
    fs::create_directories(g_folder);
    const auto put = [&](const std::string& bytes) { std::ofstream(file, std::ios::binary | std::ios::trunc).write(bytes.data(), std::streamsize(bytes.size())); };

    // a memory with a save in it
    g_saves.clear();
    saturn::Open({}, TestCallbacks());
    saturn::Start(Idle());
    AskAbout("MYSAVE_1", 200);
    Same(Ask(kAskWrite, 0, kAskInfo, kAskData, 0), 0, "save file: a save");
    saturn::Close();
    const std::string good(g_saves[0].begin(), g_saves[0].end());
    std::string cut = good.substr(0, 0x7F00), longer = good + std::string(16, '\0'), no_format = good, bit = good;
    std::memset(&no_format[0], 0x55, 64);
    bit[5] ^= 1;

    put(good);
    Same(uint32_t(PlayFamily(idle, at_once).size()), 0, "save file: plays");
    Check(Bytes(file) == good && Told().empty(), "save file: a good one stays as it is, nothing is said");

    const struct { const char* what; const std::string& bytes; } damaged[] = { { "cut off", cut }, { "too long", longer }, { "without its format", no_format } };
    for (const auto& d : damaged)
    {
        const std::string what = std::string("save file ") + d.what + ": ";
        fs::remove(first, ec); fs::remove(second, ec);
        put(d.bytes);
        Same(uint32_t(PlayFamily(idle, at_once).size()), 0, what + "plays");
        Check(Bytes(first) == d.bytes, what + "kept under another name, byte for byte");
        Check(Bytes(file).size() == good.size() && Bytes(file).find("MYSAVE_1") == std::string::npos, what + "a new memory in its place");
        Check(Told().find("backup.damaged1.bkr") != std::string::npos, what + "the player is told: " + Told());
        put(d.bytes + "again");
        PlayFamily(idle, at_once);
        Check(Bytes(first) == d.bytes && Bytes(second) == d.bytes + "again", what + "the next one doesn't replace the one kept before");
    }
    fs::remove(first, ec); fs::remove(second, ec);

    put(bit);
    PlayFamily(idle, at_once);
    Check(Bytes(file) == good && !fs::exists(first) && Told().empty(), "save file with one wrong bit in the format's name: put right, saves still there");
    put(std::string(0x8000, '\0'));
    PlayFamily(idle, at_once);
    Check(Bytes(file).starts_with("BackUpRam Format") && !fs::exists(first) && Told().empty(), "save file full of zeros: nothing to keep");

    // there, but it can't be read (a folder of that name, which no system lets a program read as a file)
    fs::remove(file, ec);
    fs::create_directories(file / "inside");
    const std::string why = PlayFamily(idle, at_once);
    Check(why.find("backup.bkr") != std::string::npos, "save file that can't be read: the game isn't started, and why: " + why);
    Check(fs::exists(file / "inside"), "save file that can't be read: left alone");
    fs::remove_all(file, ec);

    // a save that can't be written for a while
    const auto refuse = [](bool on) { g_saveFileFailClose = on ? +[](const fs::path&) { return true; } : nullptr; };
    refuse(true);
    bool freed = false, while_running = false;
    PlayFamily(idle, [&] {
        if (!freed && Told().find("can't be written") != std::string::npos) { refuse(false); freed = true; }
        return while_running = freed && fs::exists(file);
    });
    Check(while_running, "save that can't be written: tried again while the game runs");
    Check(freed, "save that can't be written: the player is told");
    Check(Bytes(file).starts_with("BackUpRam Format"), "save that can't be written: written when it can be");
    Check(Told().find("written now") != std::string::npos, "save that can't be written: and the player hears that too: " + Told());
    // ... and one that can only be written after the player has stopped the game
    fs::remove(file, ec);
    refuse(true);
    std::thread later;
    PlayFamily(idle, [&] { later = std::thread([&] { std::this_thread::sleep_for(std::chrono::milliseconds(700)); refuse(false); }); return true; });
    later.join();
    Check(Bytes(file).starts_with("BackUpRam Format"), "save that can't be written: tried again at the end");
    // compiled code that isn't there, and a file that is no library: the game runs all the same, and the log says why
    for (const char* name : { "nothing.so", "program.bin" })
    {
        g_family_code = (g_folder / name).string();
        Same(uint32_t(PlayFamily(idle, at_once).size()), 0, std::string("compiled code that can't be used, ") + name + ": plays");
        Check(g_family_log.find("runs interpreted") != std::string::npos, std::string("compiled code that can't be used, ") + name + ": said in the log: " + g_family_log);
    }
#ifndef __APPLE__
    // half a library, as a stopped build leaves it: Linux' loader alone would take it, and the program would end
    Check(HalfLibrary(g_folder / "half.lib"), "half a library");
    g_family_code = (g_folder / "half.lib").string();
    Same(uint32_t(PlayFamily(idle, at_once).size()), 0, "compiled code cut short: plays");
    Check(g_family_log.find("runs interpreted: it is damaged (part of the file is missing)") != std::string::npos, "compiled code cut short: said in the log: " + g_family_log);
#endif
    // switched off in the settings: not even looked at
    g_family_interpret = true;
    Same(uint32_t(PlayFamily(idle, at_once).size()), 0, "compiled code switched off: plays");
    Check(g_family_log.find("switched off") != std::string::npos && g_family_log.find("can't be used") == std::string::npos, "compiled code switched off: said in the log: " + g_family_log);
    g_family_interpret = false;
    g_family_code.clear();

    // an ELF file larger than the console's memory (its symbols count too) as the hub installs it, under a disc track's name
    {
        std::vector<uint8_t> elf(52 + 32, 0);
        const auto put16 = [&](size_t at, uint32_t v) { elf[at] = uint8_t(v >> 8); elf[at + 1] = uint8_t(v); };
        const auto put32 = [&](size_t at, uint32_t v) { put16(at, v >> 16); put16(at + 2, v & 0xFFFF); };
        std::memcpy(elf.data(), "\x7F" "ELF\x01\x02\x01", 7);
        put16(16, 2); put16(18, 42); put32(20, 1); put32(24, 0x06004000); put32(28, 52); put16(40, 52); put16(42, 32); put16(44, 1);
        put32(52, 1); put32(56, 84); put32(60, 0x06004000); put32(64, 0x06004000); put32(68, uint32_t(idle.size())); put32(72, uint32_t(idle.size()));
        elf.insert(elf.end(), idle.begin(), idle.end());
        elf.resize(3u << 20);
        const std::string why_not = PlayFamily(elf, at_once);
        Check(why_not.empty(), "program file of 3 MB: plays: " + why_not);
    }

    // the cartridge's memory gets the same care
    const fs::path cartridge = g_folder / "cartridge.bcr";
    const std::string broken(1000, 'C');
    std::ofstream(cartridge, std::ios::binary | std::ios::trunc) << broken;
    PlayFamily(idle, at_once);
    Check(Bytes(g_folder / "cartridge.damaged1.bcr") == broken, "damaged cartridge file: kept");
    Check(Told().find("cartridge.damaged1.bcr") != std::string::npos, "damaged cartridge file: the player is told: " + Told());

    // a damaged file that can't be renamed (all names are taken, which works on every system): never written over
    fs::remove_all(g_folder, ec);
    fs::create_directories(g_folder);
    for (int n = 1; n < 1000; n++) std::ofstream(g_folder / ("backup.damaged" + std::to_string(n) + ".bkr")) << n;
    put(cut);
    PlayFamily(idle, at_once);
    Check(Bytes(file) == cut, "damaged file that can't be renamed: stays as it is");
    Check(Told().find("can't be used") != std::string::npos && Told().find("written now") == std::string::npos, "damaged file that can't be renamed: the player is told: " + Told());
    // ... until somebody takes it away while the game runs
    bool taken = false;
    PlayFamily(idle, [&] { if (!taken) taken = fs::remove(file, ec); return Bytes(file).size() == good.size(); });
    Check(taken && Bytes(file).starts_with("BackUpRam Format") && Told().find("written now") != std::string::npos, "damaged file taken away meanwhile: saves are written again: " + Told());
    fs::remove_all(g_folder, ec);
    fs::create_directories(g_folder);

    // programs that write their memory without end: a counter at 0x20180001 + 2 * `at`
    const auto writer = [](int at, int step) {
        Code a;
        a.Const(1, 0x20180001 + at * 2); a.Set(0, 0x41);
        const uint32_t again = a.pc;
        a.StoreB(1, 0); a.Add(0, step);
        a.Const(2, 20000);
        const uint32_t wait = a.pc;
        a.Op(0x4210);                        // dt r2
        a.BranchBack(false, wait);
        a.Bra(again); a.Nop();
        return a.Done().parts[0].data;
    };
    const auto changed = [&] { const std::string now = Bytes(file); return now.size() == good.size() && now != good; };
    put(good);
    bool in_time = false;
    PlayFamily(writer(0x7FFF, 1), [&] { in_time = changed(); return in_time || g_pictures > 1500; });
    Check(in_time && g_pictures > 1100, "memory written without end: on the disk after 20 seconds (" + std::to_string(g_pictures) + " pictures)");
    put(good);
    bool when_paused = false;
    PlayFamily(writer(0x7FFF, 1), [&] { // (long before those 20 seconds: one place that changes again and again is a counter, no save)
        if (g_pictures < 90) return false;
        const bool early = changed();
        ra_family_get(RA_FAMILY_ABI)->pause(g_family_game, 1);
        when_paused = !early && changed();
        ra_family_get(RA_FAMILY_ABI)->pause(g_family_game, 0);
        return true;
    });
    Check(when_paused, "pause: what changed is on the disk");

    const auto slow_save = [](int value) {        // 100 bytes of `value`, one every 11 ms or so
        Code a;
        a.Const(1, 0x20180001 + 0x7F00 * 2); a.Set(0, value); a.Set(3, 100);
        const uint32_t again = a.pc;
        a.StoreB(1, 0); a.Add(1, 2);
        a.Const(2, 80000);
        const uint32_t wait = a.pc;
        a.Op(0x4210);                    // dt r2
        a.BranchBack(false, wait);
        a.Op(0x4310);                    // dt r3
        a.BranchBack(false, again);
        const uint32_t stay = a.pc;
        a.Bra(stay); a.Nop();
        return a.Done().parts[0].data;
    };
    // a save that takes a second and a half, byte by byte, and the player stops, pauses or resets in the middle of it: 24 times
    {
        put(good);
        int half = 0, ran_on = 0, late = 0;
        for (int i = 1; i <= 24; i++)
        {
            const char value = char(i);
            const auto written = [&] { const std::string now = Bytes(file); return now.size() == good.size() ? int(std::count(now.begin() + 0x7F00, now.begin() + 0x7F64, value)) : -1; };
            PlayFamily(slow_save(i), [&] { // (after about 41 pictures)
                std::this_thread::sleep_for(std::chrono::milliseconds(i * 7));
                const RaFamily* f = ra_family_get(RA_FAMILY_ABI);
                if (i % 3 == 1) { f->pause(g_family_game, 1); half += written() % 100 != 0; }
                if (i % 3 == 2) f->reset(g_family_game);
                ran_on += written() == 0;
                return true;
            });
            // (a PC too busy to get to the save's end within two seconds: the old one stays, and that is said)
            const bool said = Told().find("still saving") != std::string::npos;
            late += said;
            half += written() != (said ? 0 : 100);
        }
        Same(uint32_t(half), 0, "stopped in the middle of a save, 24 times: files that aren't whole");
        Check(ran_on > 0, "stopped in the middle of a save: never in the middle");
        Check(late < 24, "stopped in the middle of a save: finished within the two seconds");
        if (late) std::printf("note: %d of 24 saves weren't finished within two seconds (a busy PC?)\n", late);
    }

    // one that never gets to its end: 16 KB, a byte every 0.2 seconds, over and over
    {
        const auto endless = [] {
            Code a;
            a.Set(0, 0x31);
            const uint32_t anew = a.pc;
            a.Const(1, 0x20180001 + 0x3000 * 2); a.Const(3, 0x4000);
            a.PoolHere();
            const uint32_t again = a.pc;
            a.StoreB(1, 0); a.Add(1, 2);
            a.Const(2, 500000);
            a.PoolHere();
            const uint32_t wait = a.pc;
            a.Op(0x4210);                    // dt r2
            a.BranchBack(false, wait);
            a.Op(0x4310);                    // dt r3
            a.BranchBack(false, again);
            a.Add(0, 1);
            a.Bra(anew); a.Nop();
            return a.Done().parts[0].data;
        }();
        const auto kept = [&] {              // files with the unfinished save
            int n = 0;
            for (fs::directory_iterator it(g_folder / "save_backups", ec), end; !ec && it != end; it.increment(ec))
                n += it->path().filename().string().starts_with("unfinished_backup_") && Bytes(it->path()).size() == good.size() && Bytes(it->path())[0x3000] == 0x31;
            return n;
        };
        put(good);
        const auto begin = std::chrono::steady_clock::now();
        PlayFamily(endless, at_once);
        Check(Bytes(file) == good, "stopped in a save without end: the file is the last whole one");
        Check(kept() == 1 && Told().find("still saving") != std::string::npos, "stopped in a save without end: what there was is kept, and the player hears it: " + Told());
        Check(std::chrono::steady_clock::now() - begin < std::chrono::seconds(12), "stopped in a save without end: the stop doesn't take long");
        int then = -1;
        PlayFamily(endless, [&] {            // a reset: the console's memory is the file's again, so nothing half goes there later
            if (then < 0) { then = g_pictures; ra_family_get(RA_FAMILY_ABI)->reset(g_family_game); }
            return g_pictures > then + 30;
        });
        Check(Bytes(file) == good && kept() == 3, "reset in a save without end: the same (" + std::to_string(kept()) + " kept)");
        // ... and "the file's" is what was saved last, not what was there at the start: the program saves a byte, and then never gets to
        // an end; after the reset it finds that byte, writes another one and rests
        Code b;
        b.Const(1, 0x20180001 + 0x2F00 * 2); b.LoadB(0, 1); b.Op(0x2008);  // tst r0,r0
        const uint32_t first_time = b.BranchLater(true);
        b.Add(1, 2); b.Set(0, 0x66); b.StoreB(1, 0);
        const uint32_t rest = b.pc;
        b.Bra(rest); b.Nop();
        b.Land(first_time);
        b.Set(0, 0x55); b.StoreB(1, 0);
        b.Const(2, 8000000);                 // (over a second)
        b.PoolHere();
        const uint32_t quiet = b.pc;
        b.Op(0x4210);                        // dt r2
        b.BranchBack(false, quiet);
        const uint32_t behind = b.pc - 0x06004000;
        std::vector<uint8_t> both = b.Done().parts[0].data;
        both.resize(behind);
        both.insert(both.end(), endless.begin(), endless.end());
        put(good);
        then = -1;
        PlayFamily(both, [&] {
            if (then < 0 && Bytes(file)[0x2F00] == 0x55 && g_pictures > 150) { then = g_pictures; ra_family_get(RA_FAMILY_ABI)->reset(g_family_game); }
            return then >= 0 && g_pictures > then + 60;
        });
        Check(Bytes(file)[0x2F00] == 0x55 && Bytes(file)[0x2F01] == 0x66 && Bytes(file)[0x3000] == 0, "reset in a save without end: what was saved before it in the same game is there");
        // stopped right after a pause: a pause doesn't run the game on, the stop does
        PlayFamily(slow_save(0x32), [&] { ra_family_get(RA_FAMILY_ABI)->pause(g_family_game, 1); return Bytes(file) == good; });
        Check(Bytes(file) != good, "paused in the middle of a save, then stopped: the save is whole");
        fs::remove_all(g_folder / "save_backups", ec);
    }

    // another program has the file open: for a moment, for the whole game, and still at the next start
    {
        static std::atomic<int> refused, most;   // so many times it can't be replaced
        const auto hold = [](bool on) {
            most = 1 << 30;
            g_saveFileFailRename = on ? +[](const fs::path&, const fs::path& to) { return to.filename() == "backup.bkr" && refused < most && ++refused; } : nullptr;
        };
        const auto files = [&] {             // helpers beside the save
            int n = 0;
            for (const auto& e : fs::directory_iterator(g_folder)) n += SaveFile_IsHelper(e.path()) || e.path().extension() == ".new";
            return n;
        };
        const auto writes = [](int value) {  // one byte, once
            Code a;
            a.Const(1, 0x20180001 + 0x7000 * 2); a.Set(0, value); a.StoreB(1, 0);
            const uint32_t stay = a.pc;
            a.Bra(stay); a.Nop();
            return a.Done().parts[0].data;
        };
        put(good);
        refused = 0;
        hold(true);
        most = 5;                            // (about 0.1 seconds)
        PlayFamily(writes(0x11), [&] { return Bytes(file) != good; });
        hold(false);
        Check(refused == 5 && Bytes(file)[0x7000] == 0x11 && Told().empty() && !files(), "file held for a moment: written all the same, and nothing is said: " + Told());
        const std::string before = Bytes(file);
        hold(true);
        PlayFamily(writes(0x12), [&] { return Told().find("can't be written") != std::string::npos; });
        Check(Bytes(file) == before && files() == 1, "file held for good: the old one is whole, the new one beside it");
        Check(Told().find("another program") != std::string::npos, "file held for good: why, for the player: " + Told());
        PlayFamily(idle, at_once);
        Check(Bytes(file) == before && files() == 1 && Told().find("newer save") != std::string::npos, "file still held at the next start: the newer one is read: " + Told());
        hold(false);
        PlayFamily(idle, at_once);
        Check(Bytes(file).size() == good.size() && Bytes(file)[0x7000] == 0x12 && !files(), "file free at the start after that: the newer save is in its place");
        // a full disk: the old file is whole, nothing lies beside it
        const std::string last = Bytes(file);
        refuse(true);
        PlayFamily(writes(0x13), [&] { return Told().find("can't be written") != std::string::npos; });
        refuse(false);
        Check(Bytes(file) == last && !files(), "full disk to the end: the old file is whole, nothing beside it");
    }

    // ended by force while it saves all the time, at 24 moments: always a whole save
    {
        put(good);
        int torn = 0, moved = 0;
        std::string was;
        for (int i = 0; i < 24; i++)
        {
            {
                SecondSelf saver("--saver", g_folder);
                const auto until = std::chrono::steady_clock::now() + std::chrono::seconds(30);
                const std::string at_start = Bytes(file);
                while (saver.Runs() && Bytes(file) == at_start && std::chrono::steady_clock::now() < until) std::this_thread::sleep_for(std::chrono::milliseconds(5));
                std::this_thread::sleep_for(std::chrono::milliseconds(i * 37));
                torn += !saver.Runs();
            }
            const std::string now = Bytes(file);
            torn += now.size() != good.size() || std::count(now.begin() + 0x7F00, now.begin() + 0x7F40, now[0x7F00]) != 0x40 || now.substr(0, 0x7F00) != good.substr(0, 0x7F00);
            moved += now != was;
            was = now;
        }
        Same(uint32_t(torn), 0, "ended by force, 24 times: files that aren't whole");
        Check(moved > 12, "ended by force: in the middle of its saves (" + std::to_string(moved) + ")");
        PlayFamily(idle, at_once);
        Check(Told().empty() && Bytes(file) == was, "ended by force: the next start is as any other: " + Told());
    }

    // a game that destroys the format while it runs, then a reset: the BIOS empties the memory, the player's file is kept
    {
        Code a;
        a.Const(1, 0x20180001); a.Set(0, 0x55); a.Set(2, 64);
        const uint32_t again = a.pc;
        a.StoreB(1, 0); a.Add(1, 2); a.Op(0x4210); a.BranchBack(false, again);
        a.Set(0, 0); a.Const(1, 0x20180001 + 0x7FFF * 2);
        const uint32_t stay = a.pc;
        a.StoreB(1, 0); a.Add(0, 1); a.Bra(stay); a.Nop();
        const std::vector<uint8_t> destroyer = a.Done().parts[0].data;
        put(good);
        PlayFamily(destroyer, [] { return g_pictures > 60; });
        Check(Bytes(file) == good && !fs::exists(first), "format destroyed, then the game is stopped: the file stays as it was");
        Check(Told().find("stays as it is") != std::string::npos, "format destroyed, then the game is stopped: the player is told: " + Told());
        const auto times = [](const char* what) { int n = 0; const std::string all = Told(); for (size_t at = 0; (at = all.find(what, at)) != std::string::npos; at++) n++; return n; };
        // the same with the cartridge's memory, and it stays so while the game goes on writing: said once, after ten seconds
        const fs::path cart = g_folder / "cartridge.bcr";
        fs::remove(file, ec); fs::remove(cart, ec);
        PlayFamily(idle, at_once);
        const std::string empty = Bytes(file);
        std::string cart_good;               // (an untouched cartridge has no file)
        for (int i = 0; i < 32; i++) cart_good += "BackUpRam Format";
        cart_good.resize(0x80000);
        cart_good[0x1000] = 0x41;
        const auto put_cart = [&] { std::ofstream(cart, std::ios::binary | std::ios::trunc).write(cart_good.data(), std::streamsize(cart_good.size())); };
        // destroys a memory's format, then writes one place in it without end, or (device: 0 or 1) formats it with the BIOS after a second
        const auto breaker = [](bool of_cartridge, bool formats) {
            Code b;
            b.Const(4, 0x06025000); b.Const(5, kLibrary); b.Const(6, kConfig); b.Service(0x06000358);
            b.PoolHere();
            b.Const(1, of_cartridge ? 0x24000001 : 0x20180001); b.Set(0, 0x55); b.Const(2, of_cartridge ? 512 : 64);
            const uint32_t wreck = b.pc;
            b.StoreB(1, 0); b.Add(1, 2); b.Op(0x4210); b.BranchBack(false, wreck);
            b.PoolHere();
            if (formats)
            {
                b.Const(2, 9000000);
                b.PoolHere();
                const uint32_t wait = b.pc;
                b.Op(0x4210); b.BranchBack(false, wait);
                b.Set(4, of_cartridge); b.Bup(2);
                b.PoolHere();
                const uint32_t end = b.pc;
                b.Bra(end); b.Nop();
            }
            else
            {
                b.Const(1, (of_cartridge ? 0x24000001 : 0x20180001) + 0x7FFF * 2); b.Set(0, 0);
                b.PoolHere();
                const uint32_t on = b.pc;
                b.StoreB(1, 0); b.Add(0, 1);
                b.Const(2, 7000000);         // (a second or so: each of these rests)
                b.PoolHere();
                const uint32_t wait = b.pc;
                b.Op(0x4210); b.BranchBack(false, wait);
                b.Bra(on); b.Nop();
            }
            return b.Done().parts[0].data;
        };
        put_cart();
        int early = -1;
        PlayFamily(breaker(true, false), [&] { if (g_pictures > 300 && early < 0) early = times("no format"); return g_pictures > 900; });
        Check(Bytes(cart) == cart_good && early == 0 && times("no format") == 1 && times("cartridge.bcr") == 1, "cartridge's format destroyed for good: the file stays, said once and not at once: " + Told());
        PlayFamily(breaker(true, false), [] { return g_pictures > 60; });
        Check(Bytes(cart) == cart_good && times("no format") == 1, "cartridge's format destroyed, then Stop: the file stays, and it is said: " + Told());
        // the game formats a memory itself, slowly: the player's saves go under another name before the empty one is written
        for (const bool of_cartridge : { false, true })
        {
            const std::string what = of_cartridge ? "cartridge formatted by the game: " : "memory formatted by the game: ";
            const fs::path here = of_cartridge ? cart : file, kept = g_folder / (of_cartridge ? "cartridge.before1.bcr" : "backup.before1.bkr");
            const std::string& old = of_cartridge ? cart_good : good;
            put(good); put_cart();
            PlayFamily(breaker(of_cartridge, true), [&] { return fs::exists(kept) && fs::exists(here); });
            Check(Bytes(kept) == old, what + "the saves from before are kept");
            Check(Bytes(here).starts_with("BackUpRam Format") && Bytes(here).size() == old.size() && Bytes(here) != old, what + "the new memory is the file");
            Check(times("before1") == 1 && times("no format") == 0 && times("damaged") == 0, what + "said as it is: " + Told());
            fs::remove(kept, ec);
        }
        // the same in a new game, which has no saves to lose: nothing is kept and nothing said
        fs::remove(cart, ec);
        put(empty);
        PlayFamily(breaker(false, true), [] { return g_pictures > 200; });
        Check(Bytes(file) == empty && !fs::exists(g_folder / "backup.before1.bkr") && Told().empty(), "memory formatted by a new game: nothing is said: " + Told());
        put(good);
        bool reset = false;
        int then = 0;
        PlayFamily(destroyer, [&] {
            if (!reset) { reset = true; then = g_pictures; ra_family_get(RA_FAMILY_ABI)->reset(g_family_game); }
            return g_pictures > then + 60;
        });
        Check(Bytes(first) == good, "format destroyed, then a reset: the player's saves are kept, as they were before");
        Check(Told().find("backup.damaged1.bkr") != std::string::npos, "format destroyed, then a reset: the player is told: " + Told());
        fs::remove(first, ec);
    }

    // a link in the file's place (Windows needs a right for making one: then not checked)
    fs::remove(file, ec);
    const fs::path real = g_folder / "elsewhere" / "real.bkr";
    fs::create_symlink(real, file, ec);
    if (!ec)
    {
        Check(!PlayFamily(idle, at_once).empty() && fs::is_symlink(file), "link to a place that isn't there: the game isn't started, the link stays");
        fs::create_directories(real.parent_path());
        std::ofstream(real, std::ios::binary) << good;
        PlayFamily(writer(0x7FFF, 1), at_once);
        Check(fs::is_symlink(file) && Bytes(real).size() == good.size() && Bytes(real) != good, "link to a real file: that one is written, the link stays");
    }
    fs::remove_all(g_folder, ec);
}

int Play(const char* file, int frames, const char* picture)
{
    std::ifstream in(file, std::ios::binary);
    const std::vector<uint8_t> bytes((std::istreambuf_iterator<char>(in)), {});
    saturn::Program p;
    std::string error;
    if (!saturn::ReadProgram(bytes, p, error)) { std::printf("%s: %s\n", file, error.c_str()); return 1; }
    saturn::Open({}, TestCallbacks());
    saturn::Start(p);
    saturn::SetPad(0, true, 0);
    Run r;
    for (int i = 0; i < frames; i++) // the A button now and then, for programs that wait for it
    {
        saturn::SetPad(0, true, i % 120 >= 60 && i % 120 < 66 ? saturn::kA : 0);
        const Run one = Frames(1);
        r.last = one.last;
        r.peak = std::max(r.peak, one.peak);
        r.seconds += one.seconds;
    }
    std::printf("%s: %d frames, %.2f a second on the console, picture %ux%u, sound peak %d\n%s", file, frames, frames / r.seconds, r.last.width,
                r.last.height, r.peak, g_messages.c_str());
    if (picture)
    {
        std::ofstream out(picture, std::ios::binary);
        out << "P6\n" << r.last.width << " " << r.last.height << "\n255\n";
        for (uint32_t y = 0; y < r.last.height; y++)
            for (uint32_t x = 0; x < r.last.width; x++)
            {
                const uint32_t c = r.last.pixels[y * r.last.pitch + x];
                out.put(char(c >> 16)).put(char(c >> 8)).put(char(c));
            }
    }
    saturn::Close();
    return 0;
}

const saturn::SatLibrary* LoadCode(const char* file)
{
    using Get = const saturn::SatLibrary* (*)();
#ifdef _WIN32
    const HMODULE module = LoadLibraryA(file);
    const Get get = module ? reinterpret_cast<Get>(GetProcAddress(module, "saturn_code")) : nullptr;
#else
    void* module = dlopen(file, RTLD_NOW | RTLD_LOCAL);
    if (!module) std::printf("%s\n", dlerror());
    const Get get = module ? reinterpret_cast<Get>(dlsym(module, "saturn_code")) : nullptr;
#endif
    return get ? get() : nullptr;
}

uint64_t HashOf(const void* data, size_t size, uint64_t h = 0xCBF29CE484222325ull)
{
    for (const uint8_t* p = static_cast<const uint8_t*>(data); size--; p++) h = (h ^ *p) * 0x100000001B3ull;
    return h;
}

// What a frame leaves behind.
struct Trace { uint64_t state, first, second, picture, sound; double seconds; };

std::vector<Trace> Record(const saturn::Program& p, const saturn::Config& config, const saturn::SatLibrary* code, int frames, saturn::Counts& counts, double& took)
{
    g_saves.clear();
    saturn::Open(config, TestCallbacks());
    if (!saturn::UseCode(code)) { std::printf("the compiled code is for another version\n"); std::exit(1); }
    saturn::Start(p);
    std::vector<Trace> out;
    took = 0;
    for (int i = 0; i < frames; i++)
    {
        saturn::SetPad(0, true, i % 120 >= 60 && i % 120 < 66 ? saturn::kA : i % 97 < 9 ? saturn::kRight : i % 89 < 7 ? saturn::kStart : 0);
        saturn::Frame f;
        const auto begin = std::chrono::steady_clock::now();
        saturn::RunFrame(f);
        took += std::chrono::duration<double>(std::chrono::steady_clock::now() - begin).count();
        const saturn::Counts c = saturn::CountInstructions();
        uint64_t picture = f.width << 16 | f.height;
        for (uint32_t y = 0; y < f.height; y++) picture = HashOf(f.pixels + y * f.pitch, f.width * 4, picture);
        out.push_back({ saturn::StateHash(), c.compiled[0] + c.interpreted[0], c.compiled[1] + c.interpreted[1], picture,
                        HashOf(f.sound, f.sound_frames * 4), f.seconds });
    }
    counts = saturn::CountInstructions();
    saturn::Close();
    return out;
}

int Compare(const char* library, const char* file, int frames, int cartridge)
{
    std::ifstream in(file, std::ios::binary);
    const std::vector<uint8_t> bytes((std::istreambuf_iterator<char>(in)), {});
    saturn::Program p;
    std::string error;
    if (!saturn::ReadProgram(bytes, p, error)) { std::printf("%s: %s\n", file, error.c_str()); return 1; }
    const saturn::SatLibrary* code = LoadCode(library);
    if (!code) { std::printf("%s: no compiled code in it\n", library); return 1; }
    saturn::Config config;
    config.clock = 1000000000;
    config.cartridge_mb = cartridge;
    saturn::Counts plain, mixed;
    double plain_time, mixed_time;
    const std::vector<Trace> a = Record(p, config, nullptr, frames, plain, plain_time), b = Record(p, config, code, frames, mixed, mixed_time);
    for (int i = 0; i < frames; i++)
    {
        const std::pair<const char*, bool> same[] = { { "state", a[i].state == b[i].state }, { "first processor's count", a[i].first == b[i].first },
            { "second processor's count", a[i].second == b[i].second }, { "picture", a[i].picture == b[i].picture }, { "sound", a[i].sound == b[i].sound },
            { "time", a[i].seconds == b[i].seconds } };
        std::string wrong;
        for (const auto& [what, ok] : same) if (!ok) wrong += std::string(wrong.empty() ? "" : ", ") + what;
        if (wrong.empty()) continue;
        std::printf("DIFFERENT in frame %d: %s\n  instructions %llu / %llu and %llu / %llu\n", i, wrong.c_str(), (unsigned long long)a[i].first,
                    (unsigned long long)b[i].first, (unsigned long long)a[i].second, (unsigned long long)b[i].second);
        return 1;
    }
    std::printf("EQUAL: %d frames\n", frames);
    for (int n = 0; n < 2; n++)
        std::printf("  processor %d: %llu instructions, %.3f %% of them compiled\n", n + 1, (unsigned long long)(mixed.compiled[n] + mixed.interpreted[n]),
                    100.0 * mixed.compiled[n] / std::max<uint64_t>(1, mixed.compiled[n] + mixed.interpreted[n]));
    std::printf("  ms a frame: %.3f interpreted, %.3f compiled\n", plain_time * 1000 / frames, mixed_time * 1000 / frames);
    return 0;
}

int Own(const char* file, const char* library)
{
    std::ifstream in(file, std::ios::binary);
    const std::vector<uint8_t> bytes((std::istreambuf_iterator<char>(in)), {});
    saturn::Program p;
    std::string error;
    if (!saturn::ReadProgram(bytes, p, error)) { std::printf("%s: %s\n", file, error.c_str()); return 1; }
    const saturn::SatLibrary* code = library ? LoadCode(library) : nullptr;
    Check(!library || code, "own program: compiled code");
    g_saves.clear(); g_messages.clear();
    saturn::Open({}, TestCallbacks());
    Check(saturn::UseCode(code), "own program: compiled code of this version");
    saturn::Start(p);
    constexpr uint32_t kOwn = 0x060F0000;
    saturn::SetPad(0, true, 0);
    int frames = 0;
    while (frames < 1200 && saturn::Peek32(kOwn) != 0x5341544E) { Frames(1); frames++; }
    Check(saturn::Peek32(kOwn) == 0x5341544E, "own program: gets to its end (" + std::to_string(frames) + " frames)");
    Same(saturn::Peek32(kOwn + 8), 0, "own program: checks that failed, the first one number " + std::to_string(saturn::Peek32(kOwn + 12)));
    Same(saturn::Peek32(kOwn + 4), 21, "own program: checks it made");
    Frames(30);
    Same(saturn::Peek32(kOwn + 16), 0, "own program: no button yet");
    saturn::SetPad(0, true, saturn::kA);
    const Run run = Frames(30);
    Same(saturn::Peek32(kOwn + 16), 1, "own program: sees the A button");
    const uint32_t middle = run.last.pixels[run.last.height / 2 * run.last.pitch + run.last.width / 2] & 0xFFFFFF;
    Check(((middle >> 8) & 0xFF) >= 0xF8 && !(middle & 0xFF00FF), "own program: a green picture");
    Check(run.peak > 1000, "own program: sound (peak " + std::to_string(run.peak) + ")");
    int turns = 0; // of a 441 Hz wave in the last picture's sound
    for (uint32_t i = 1; i < run.last.sound_frames; i++) turns += (run.last.sound[i * 2] < 0) != (run.last.sound[i * 2 - 2] < 0);
    Check(turns >= 13 && turns <= 16, "own program: of 441 Hz (" + std::to_string(turns) + " changes of sign in a frame)");
    if (code)
    {
        const saturn::Counts c = saturn::CountInstructions();
        for (int n = 0; n < 2; n++)
        {
            const double share = 100.0 * double(c.compiled[n]) / double(std::max<uint64_t>(1, c.compiled[n] + c.interpreted[n]));
            Check(share > 80, "own program: processor " + std::to_string(n + 1) + " runs compiled code (" + std::to_string(share) + " %)");
        }
    }
    Check(g_messages.empty(), "own program: messages: " + g_messages);
    saturn::Close();
    Check(std::string(g_saves[0].begin(), g_saves[0].end()).find("OWNPROGRAM") != std::string::npos, "own program: its save");
    if (code) // once more the way the hub plays it
    {
        g_folder = std::filesystem::temp_directory_path() / ("saturn_own_" + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
        std::filesystem::create_directories(g_folder);
        g_family_code = library;
        Same(uint32_t(PlayFamily(bytes, [] { return g_pictures > 300; }).size()), 0, "own program: plays in the family");
        const size_t at = g_family_log.find("compiled code did ");
        Check(at != std::string::npos && std::atof(g_family_log.c_str() + at + 18) > 90, "own program: compiled in the family too: " + g_family_log);
        const size_t after = g_family_log.rfind("after ", at); // the line names how many frames its share covers (here: up to the stop, > 300)
        Check(after != std::string::npos && std::atoll(g_family_log.c_str() + after + 6) > 300, "own program: the share says its frames: " + g_family_log);
        Check(Bytes(g_folder / "backup.bkr").find("OWNPROGRAM") != std::string::npos, "own program: its save in the family's file");
        std::error_code ec;
        std::filesystem::remove_all(g_folder, ec);
    }
    std::printf("%d checks, %d failed\n", g_checks, g_failed);
    return g_failed ? 1 : 0;
}

} // namespace

int main(int argc, char** argv)
{
    try
    {
        if (argc > 3 && !std::strcmp(argv[1], "--compare"))
            return Compare(argv[2], argv[3], argc > 4 ? std::max(1, std::atoi(argv[4])) : 300, argc > 5 ? std::atoi(argv[5]) : 0);
        if (argc > 1 && !std::strcmp(argv[1], "--saver")) return Saver(); // (ours)
        if (argc > 2 && !std::strcmp(argv[1], "--own")) return Own(argv[2], argc > 3 ? argv[3] : nullptr);
        if (argc > 1) return Play(argv[1], argc > 2 ? std::max(1, std::atoi(argv[2])) : 300, argc > 3 ? argv[3] : nullptr);
        TestReader();
        TestMachine(false);
        TestMachine(true);
        TestBackupMemory();
        TestRotationModes();
        TestShareDue();
        TestDiscOrProgram();
        TestFamily();
        TestFamilySaves();
    }
    catch (const std::exception& e)
    {
        std::printf("FAILED: %s\n", e.what());
        return 1;
    }
    std::printf("%d checks, %d failed\n", g_checks, g_failed);
    return g_failed ? 1 : 0;
}
