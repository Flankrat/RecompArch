// SPDX-License-Identifier: GPL-3.0-or-later
// Reads program files for the Saturn (saturn.h, ReadProgram): what free SH-2 compilers write.
#include "saturn.h"

namespace saturn {
namespace {
uint32_t Be(const std::vector<uint8_t>& f, size_t at, int bytes)
{
    uint32_t v = 0;
    for (int i = 0; i < bytes; i++) v = v << 8 | (at + i < f.size() ? f[at + i] : 0);
    return v;
}
// all of it in one of the two work RAMs (1 MB each)
bool InRam(uint32_t address, uint64_t size)
{
    const uint64_t a = address & 0x1FFFFFFF;
    return (a >= 0x06000000 && a + size <= 0x06100000) || (a >= 0x00200000 && a + size <= 0x00300000);
}
}

bool ReadProgram(const std::vector<uint8_t>& file, Program& out, std::string& error)
{
    out = {};
    if (file.size() < 4) { error = "the file is empty"; return false; }
    if (Be(file, 0, 4) != 0x7F454C46) // not an ELF: plain code
    {
        if (!InRam(0x06004000, file.size())) { error = "the program is too big for the console's memory"; return false; }
        out.parts.push_back({ 0x06004000, file });
        out.entry = 0x06004000;
        return true;
    }
    if (file.size() < 52 || file[4] != 1 || file[5] != 2 || Be(file, 18, 2) != 42)
    {
        error = "this ELF file isn't for the Saturn (32-bit, big-endian SuperH)";
        return false;
    }
    out.entry = Be(file, 24, 4);
    uint64_t whole = 0;
    const uint32_t table = Be(file, 28, 4), entry_size = Be(file, 42, 2), count = Be(file, 44, 2);
    for (uint32_t i = 0; i < count; i++)
    {
        const uint64_t p = uint64_t(table) + uint64_t(i) * entry_size;
        if (entry_size < 32 || p + 32 > file.size()) { error = "the ELF file is cut off"; return false; }
        const uint32_t offset = Be(file, p + 4, 4), address = Be(file, p + 8, 4), in_file = Be(file, p + 16, 4), in_memory = Be(file, p + 20, 4);
        if (Be(file, p, 4) != 1 || !in_memory) continue; // PT_LOAD
        if (uint64_t(offset) + in_file > file.size() || in_file > in_memory) { error = "the ELF file is cut off"; return false; }
        if (!InRam(address, in_memory)) { error = "the program wants memory the console doesn't have there"; return false; }
        whole += in_memory;
        if (whole > 0x200000) { error = "the program is too big for the console's memory"; return false; } // (both work RAMs)
        Program::Part part{ address, std::vector<uint8_t>(file.begin() + offset, file.begin() + offset + in_file) };
        part.data.resize(in_memory);
        out.parts.push_back(std::move(part));
    }
    if (out.parts.empty() || !InRam(out.entry, 2) || (out.entry & 1)) { error = "the ELF file has no program to start"; return false; }
    return true;
}

} // namespace saturn
