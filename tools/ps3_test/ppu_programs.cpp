// SPDX-License-Identifier: GPL-3.0-or-later
// Runs a test program of tools/ps3_test/programs, translated or interpreted:
//   ppu_programs PROGRAM.elf              only the interpreter
//   ppu_programs PROGRAM.elf --translated with the translated functions this was built with (PS3_TRANSLATED)
// It prints what the program prints and ends as it ends, so the output can be compared with QEMU's.
// The number of interpreted instructions goes to stderr.
#include "../../runtime/ps3/ppu/ppu_run.h"

#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <iterator>
#include <vector>

#ifdef _WIN32
#include <io.h>
#include <fcntl.h>
#endif

#ifdef PS3_TRANSLATED
extern const ps3::PpuFunctionEntry g_translated[];
extern const size_t g_translated_count;
#endif

namespace
{
// The console's memory, as far as these programs use it: 16 MiB for the program, 1 MiB for the stack
constexpr int64_t kBudget = 1ll << 60;
constexpr uint32_t kBase = 0x10000000, kSize = 17 << 20, kStop = 0xFFFFFFF0;

void SystemCall(ps3::Ppu& c)
{
    if (c.r[0] == 4) std::fwrite(c.memory + uint32_t(c.r[4]), 1, c.r[5], stdout), c.r[3] = c.r[5];
    else
    {
        std::fflush(stdout);
        std::fprintf(stderr, "interpreted %llu counted %lld\n", (unsigned long long)ps3::g_ppu_interpreted.load(), (long long)(kBudget - c.budget));
        std::exit(c.r[0] == 1 ? int(c.r[3] & 255) : 99);
    }
}
} // namespace

int main(int argc, char** argv)
{
#ifdef _WIN32
    _setmode(_fileno(stdout), _O_BINARY);
#endif
    if (argc < 2) return 98;
    std::ifstream f(argv[1], std::ios::binary);
    const std::vector<uint8_t> file((std::istreambuf_iterator<char>(f)), {});
    static std::vector<uint8_t> memory(kSize);
    static ps3::Ppu c{};
    c.memory = reinterpret_cast<uint8_t*>(uintptr_t(memory.data()) - kBase);
    const auto number = [&](size_t at, int bytes) {
        uint64_t v = 0;
        for (int k = 0; k < bytes; k++) v = v << 8 | file.at(at + size_t(k));
        return v;
    };
    // (our own files, so without the care runtime/ps3/loader takes)
    for (uint64_t k = 0; k < number(56, 2); k++)
    {
        const size_t h = number(32, 8) + k * 56;
        if (number(h, 4) == 1) std::memcpy(memory.data() + (number(h + 16, 8) - kBase), file.data() + number(h + 8, 8), number(h + 32, 8));
    }
    const uint32_t start = uint32_t(number(24, 8));
    c.budget = kBudget;
    c.r[1] = kBase + kSize - 256;
    c.r[2] = ps3::Load<uint64_t>(c, start + 8);
    ps3::g_ppu_system_call = SystemCall;
#ifdef PS3_TRANSLATED
    if (argc > 2 && std::strcmp(argv[2], "--translated") == 0) ps3::AddPpuFunctions(g_translated, g_translated_count);
#endif
    ps3::Run(c, uint32_t(ps3::Load<uint64_t>(c, start)), kStop);
    return 97; // the programs end with a system call
}
