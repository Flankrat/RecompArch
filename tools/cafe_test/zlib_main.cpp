// SPDX-License-Identifier: GPL-3.0-or-later
// Calls the Wii U's zlib125 (runtime/cafe/cafe_zlib.cpp) as a game does: with a stream in the console's memory and byte order,
// piece by piece, two streams at the same time. Built and run by tools/tests/test_cafe_zlib.py, which compares with Python's zlib.
// Usage: zlib_main unpack|pack|whole|damaged <window bits> <bytes in at a time> <bytes out at a time> <file in> <file out>
// Prints what the last call answered and the two checksums of the input; exit status 0 unless something can't be done at all.
#include "cafe/cafe_base.h"
#include "cafe/cafe_life.h"
#include "cafe/cafe_loader.h"
#include "cafe/coreinit/coreinit_Alarm.h"
#include "cafe/coreinit/coreinit_MessageQueue.h"
#include "cafe/coreinit/coreinit_Spinlock.h"
#include "cafe/coreinit/coreinit_Thread.h"

#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <vector>
#ifdef _WIN32
#include <windows.h>
#else
#include <sys/mman.h>
#endif

void Log_Write(int level, const std::string& line) { if (level > 1) std::printf("    [log] %s\n", line.c_str()); }
[[noreturn]] void Fatal(const std::string& text)
{
    std::printf("FATAL: %s\n", text.c_str());
    std::fflush(stdout);
    std::_Exit(1);
}

static uint8_t* s_memory;
static constexpr uint32 kObjects = 0x10010000, kStreams = 0x10020000, kIn = 0x10100000, kOut = 0x10500000, kRoom = 0x00300000, kEnd = 0x10900000;
static std::string s_mode;
static int s_window, s_in, s_out;
static std::vector<uint8_t> s_input, s_output;

static void Put(uint32 at, uint32 value) { for (int i = 0; i < 4; i++) s_memory[at + i] = (uint8_t)(value >> (24 - 8 * i)); }
static uint32 Get(uint32 at) { return (uint32)s_memory[at] << 24 | (uint32)s_memory[at + 1] << 16 | (uint32)s_memory[at + 2] << 8 | s_memory[at + 3]; }
static sint32 Call(PPCContext& cpu, uint8_t* base, const char* name, std::initializer_list<uint32> arguments)
{
    const PPCFunc function = cafe::FindExport("zlib125", name);
    if (!function) Fatal(std::string("no ") + name);
    int r = 3;
    for (const uint32 one : arguments) cpu.r[r++] = one;
    function(cpu, base);
    return (sint32)cpu.r[3];
}
// The whole input through two streams in turn, each with its own output; they have to come out alike
static sint32 Streams(PPCContext& cpu, uint8_t* base, bool packs)
{
    const char* const work = packs ? "deflate" : "inflate";
    const uint32 size = (uint32)s_input.size();
    uint32 taken[2]{}, made[2]{};
    sint32 last[2]{};
    for (uint32 k = 0; k < 2; k++)
    {
        const uint32 stream = kStreams + 0x100 * k;
        std::memset(s_memory + stream, 0, 0x38);
        last[k] = packs ? Call(cpu, base, "deflateInit2_", { stream, 6, 8, (uint32)s_window, 8, 0, 0, 0x38 }) : Call(cpu, base, "inflateInit2_", { stream, (uint32)s_window, 0, 0x38 });
        if (last[k]) return last[k];
    }
    for (bool going = true; going;)
    {
        going = false;
        for (uint32 k = 0; k < 2; k++)
        {
            if (last[k]) continue;
            const uint32 stream = kStreams + 0x100 * k, in = std::min<uint32>((uint32)s_in + k, size - taken[k]), out = std::min<uint32>((uint32)s_out + 3 * k, kRoom / 2 - made[k]);
            Put(stream, kIn + taken[k]);
            Put(stream + 4, in);
            Put(stream + 0x0C, kOut + kRoom / 2 * k + made[k]);
            Put(stream + 0x10, out);
            last[k] = Call(cpu, base, work, { stream, packs && taken[k] + in == size ? 4u /* the end */ : 0u });
            const uint32 took = in - Get(stream + 4), gave = out - Get(stream + 0x10);
            taken[k] += took;
            made[k] += gave;
            if (Get(stream) != kIn + taken[k] || Get(stream + 8) != taken[k] || Get(stream + 0x14) != made[k]) Fatal("the stream's own numbers are wrong");
            if (last[k] == -5 && (took || gave)) last[k] = 0;
            going |= !last[k];
        }
    }
    for (uint32 k = 0; k < 2; k++)
    {
        const uint32 stream = kStreams + 0x100 * k;
        if (Call(cpu, base, packs ? "deflateEnd" : "inflateEnd", { stream })) Fatal("the end is refused");
        if (Call(cpu, base, work, { stream, 0 }) != -2) Fatal("a stream that has ended goes on");
    }
    if (last[0] != last[1] || made[0] != made[1] || std::memcmp(s_memory + kOut, s_memory + kOut + kRoom / 2, made[0])) std::printf("the two streams differ\n");
    s_output.assign(s_memory + kOut, s_memory + kOut + made[0]);
    return last[0];
}
static void Game(PPCContext& cpu, uint8_t* base)
{
    const uint32 size = (uint32)s_input.size(), number = kStreams + 0x200;
    std::memcpy(s_memory + kIn, s_input.data(), size);
    sint32 answer;
    if (s_mode == "whole")               // packed and unpacked in one call each; then with one byte too little room
    {
        Put(number, (uint32)Call(cpu, base, "compressBound", { size }));
        answer = Call(cpu, base, "compress2", { kOut, number, kIn, size, 9 });
        const uint32 packed = Get(number);
        Put(number, size);
        if (!answer) answer = Call(cpu, base, "uncompress", { kOut + kRoom / 2, number, kOut, packed });
        s_output.assign(s_memory + kOut + kRoom / 2, s_memory + kOut + kRoom / 2 + Get(number));
        Put(number, size - 1);
        std::printf("too little room: %d\n", Call(cpu, base, "uncompress", { kOut + kRoom / 2, number, kOut, packed }));
    }
    else answer = Streams(cpu, base, s_mode == "pack");
    std::printf("answer: %d\n", answer);
    std::printf("checksums: %08x %08x\n", (uint32)Call(cpu, base, "crc32", { 0, kIn, size }), (uint32)Call(cpu, base, "adler32", { 1, kIn, size }));
    cafe::StopThreads();
}

int main(int argc, char** argv)
{
    if (argc != 7) return std::printf("usage: zlib_main unpack|pack|whole|damaged <window bits> <bytes in at a time> <bytes out at a time> <file in> <file out>\n"), 1;
    s_mode = argv[1];
    s_window = std::atoi(argv[2]);
    s_in = std::atoi(argv[3]);
    s_out = std::atoi(argv[4]);
    if (FILE* file = std::fopen(argv[5], "rb"))
    {
        s_input.resize(kRoom / 2);
        s_input.resize(std::fread(s_input.data(), 1, s_input.size(), file));
        std::fclose(file);
    }
#ifdef _WIN32
    s_memory = (uint8_t*)VirtualAlloc(nullptr, 0x100000000ull, MEM_RESERVE, PAGE_NOACCESS);
    if (!s_memory || !VirtualAlloc(s_memory + cafe::kSystemArea, cafe::kSystemAreaEnd - cafe::kSystemArea, MEM_COMMIT, PAGE_READWRITE) ||
        !VirtualAlloc(s_memory + kObjects, kEnd - kObjects, MEM_COMMIT, PAGE_READWRITE))
        return std::printf("cannot reserve guest memory\n"), 1;
#else
    void* const memory = mmap(nullptr, 0x100000000ull, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS | MAP_NORESERVE, -1, 0);
    if (memory == MAP_FAILED) return std::printf("cannot reserve guest memory\n"), 1;
    s_memory = (uint8_t*)memory;
#endif
    cafe::SchedulerSettings settings;
    settings.realTime = false;
    cafe::StartThreads(s_memory, settings);
    coreinit::InitializeSpinlock();
    coreinit::InitializeMessageQueue();
    coreinit::InitializeAlarm();
    cafe::InitializeZlib();
    OSThread_t* const thread = (OSThread_t*)(s_memory + kObjects);
    if (!coreinit::OSCreateThread(thread, cafe::MakeCallable(Game), 0, nullptr, s_memory + kObjects + 0x8000, 0x4000, 16, 2)) return 1;
    coreinit::OSResumeThread(thread);
    cafe::RunThreads();
    cafe::EndThreads();
    cafe::ForgetZlib();
    if (FILE* file = std::fopen(argv[6], "wb"))
    {
        std::fwrite(s_output.data(), 1, s_output.size(), file);
        std::fclose(file);
    }
    std::fflush(stdout);
    std::_Exit(0);
}
