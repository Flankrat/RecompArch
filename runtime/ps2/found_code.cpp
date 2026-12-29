// SPDX-License-Identifier: GPL-3.0-or-later
// Written for RecompArch. See found_code.h.
#include "found_code.h"

#include <algorithm>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <iterator>
#include <utility>

namespace ps2
{
namespace
{
constexpr char MARK[4] = {'P', 'S', '2', 'F'};
constexpr uint32_t FORMAT = 2, MOST_ENTRIES = FoundCode::BLOCK / 4;
constexpr uint32_t VU_SIZES[2] = {0x1000, 0x4000};
} // namespace

// Everything the program can reach from its start and from where jumps by a register have gone.
void FoundCode::VuProgram::Walk(const uint8_t* code)
{
    const uint32_t size = VU_SIZES[unit], mask = size - 1;
    std::vector<uint8_t> reached(size / 8);
    std::vector<uint32_t> todo(jumps.begin(), jumps.end());
    todo.push_back(start);
    while (!todo.empty())
    {
        const uint32_t at = todo.back();
        todo.pop_back();
        if (reached[at / 8] & 1)
            continue;
        reached[at / 8] |= 1;
        uint32_t low, high;
        std::memcpy(&low, code + at, 4), std::memcpy(&high, code + at + 4, 4);
        const uint32_t next = (at + 8) & mask, behind = (at + 16) & mask, kind = high >> 31 ? 0 : low >> 25; // (bit 31: the lower half is a number)
        const bool jumps_on = kind >= 0x20 && kind <= 0x2F && kind != 0x22 && kind != 0x23 && kind != 0x26 && kind != 0x27 && kind != 0x2A && kind != 0x2B, by_register = kind == 0x24 || kind == 0x25;
        if (!jumps_on && !(high >> 30 & 1))
        {
            todo.push_back(next);
            continue;
        }
        reached[next / 8] |= 2; // (the pair behind a branch or an end runs too, but doesn't lead on)
        if (jumps_on && !by_register)
            todo.push_back((at + 8 + ((low & 0x7FF) ^ 0x400) * 8 - 0x400 * 8) & mask);
        if (jumps_on && kind != 0x20 && kind != 0x24) // (a call comes back, a question may be answered with no; 0x24 goes back)
            todo.push_back(behind);
    }
    stretches.clear(), bytes.clear();
    for (uint32_t at = 0; at < size; at += 8)
        if (reached[at / 8])
        {
            if (at && reached[at / 8 - 1])
                stretches.back() += 8;
            else
                stretches.push_back(at), stretches.push_back(8);
            bytes.insert(bytes.end(), code + at, code + at + 8);
        }
}
bool FoundCode::VuProgram::Same(const uint8_t* code) const
{
    size_t from = 0;
    for (size_t n = 0; n < stretches.size(); from += stretches[n + 1], n += 2)
        if (std::memcmp(code + stretches[n], &bytes[from], stretches[n + 1]))
            return false;
    return true;
}
void FoundCode::NoteVu(uint32_t unit, uint32_t start, const uint8_t* code, uint32_t jump)
{
    if (unit > 1)
        return;
    start &= (VU_SIZES[unit] - 1) & ~7u;
    auto p = std::find_if(programs_.begin(), programs_.end(), [&](const VuProgram& x) { return x.unit == unit && x.start == start && x.Same(code); });
    if (p == programs_.end())
    {
        if (programs_.size() >= MOST_PROGRAMS)
            return;
        p = programs_.insert(p, {unit, start, {}, {}, {}});
        p->Walk(code), grown_ = true;
    }
    if (jump != NO_JUMP && p->jumps.insert(jump & (VU_SIZES[unit] - 1) & ~7u).second)
        p->Walk(code), grown_ = true;
}
void FoundCode::Look(uint32_t at, const uint8_t* ram)
{
    const uint32_t block = at / BLOCK * BLOCK, inside = at - block, some = std::min(32u, BLOCK - inside);
    std::vector<Version>& all = blocks_[block];
    // The version whose code is the same here. (Not the whole block: data lies between the code, and changes.)
    auto v = std::find_if(all.begin(), all.end(), [&](const Version& x) { return !std::memcmp(&x.bytes[inside], ram + at, some); });
    if (v == all.end())
    {
        if (all.size() >= MOST_VERSIONS || count_ >= MOST_BLOCKS)
            return;
        count_++;
        all.push_back({std::vector<uint8_t>(ram + block, ram + block + BLOCK), {}});
        v = all.end() - 1;
    }
    grown_ = v->entries.insert(at).second || grown_;
}
size_t FoundCode::Entries() const
{
    size_t n = 0;
    for (const auto& b : blocks_)
        for (const Version& v : b.second)
            n += v.entries.size();
    return n;
}
bool FoundCode::Read(const std::filesystem::path& file)
{
    std::ifstream in(file, std::ios::binary);
    const auto word = [&] { uint32_t v = 0; in.read((char*)&v, 4); return v; };
    char mark[4]{};
    in.read(mark, 4);
    if (!in || std::memcmp(mark, MARK, 4))
        return false;
    const uint32_t format = word();
    if (format < 1 || format > FORMAT)
        return false;
    FoundCode got;
    const uint32_t count = word();
    if (!in || count > MOST_BLOCKS)
        return false;
    for (uint32_t n = 0; n < count; n++)
    {
        const uint32_t block = word(), entries = word();
        if (!in || block % BLOCK || block < FROM || block >= RAM || entries > MOST_ENTRIES || got.blocks_[block].size() >= MOST_VERSIONS)
            return false;
        Version v;
        for (uint32_t k = 0; k < entries; k++)
            if (const uint32_t at = word(); (at & 3) || at / BLOCK * BLOCK != block)
                return false;
            else
                v.entries.insert(at);
        v.bytes.resize(BLOCK);
        if (!in.read((char*)v.bytes.data(), BLOCK))
            return false;
        got.blocks_[block].push_back(std::move(v));
    }
    const uint32_t programs = format >= 2 ? word() : 0;
    if (!in || programs > MOST_PROGRAMS)
        return false;
    for (uint32_t n = 0; n < programs; n++)
    {
        VuProgram p{word(), word(), {}, {}, {}};
        const uint32_t stretches = word(), jumps = word();
        if (!in || p.unit > 1 || p.start >= VU_SIZES[p.unit] || (p.start & 7) || !stretches || stretches > VU_SIZES[p.unit] / 8 || jumps > VU_SIZES[p.unit] / 8)
            return false;
        uint32_t bytes = 0, end = 0;
        for (uint32_t k = 0; k < stretches; k++)
        {
            const uint32_t at = word(), some = word();
            if (!in || (at & 7) || (some & 7) || !some || at < end || at >= VU_SIZES[p.unit] || some > VU_SIZES[p.unit] - at)
                return false;
            p.stretches.push_back(at), p.stretches.push_back(some), bytes += some, end = at + some;
        }
        for (uint32_t k = 0; k < jumps; k++)
            if (const uint32_t to = word(); !in || (to & 7) || to >= VU_SIZES[p.unit])
                return false;
            else
                p.jumps.insert(to);
        p.bytes.resize(bytes);
        if (!in.read((char*)p.bytes.data(), bytes))
            return false;
        got.programs_.push_back(std::move(p));
    }
    blocks_ = std::move(got.blocks_), programs_ = std::move(got.programs_), count_ = count, grown_ = false, seen_.clear();
    return true;
}
bool FoundCode::Write(const std::filesystem::path& file) const
{
    std::filesystem::path fresh = file;
    fresh += ".new";
    std::error_code ec;
    {
        std::ofstream out(fresh, std::ios::binary | std::ios::trunc);
        const auto word = [&](uint32_t v) { out.write((const char*)&v, 4); };
        out.write(MARK, 4), word(FORMAT), word((uint32_t)count_);
        for (const auto& [block, versions] : blocks_)
            for (const Version& v : versions)
            {
                word(block), word((uint32_t)v.entries.size());
                for (const uint32_t at : v.entries)
                    word(at);
                out.write((const char*)v.bytes.data(), BLOCK);
            }
        word((uint32_t)programs_.size());
        for (const VuProgram& p : programs_)
        {
            word(p.unit), word(p.start), word((uint32_t)p.stretches.size() / 2), word((uint32_t)p.jumps.size());
            for (const uint32_t v : p.stretches)
                word(v);
            for (const uint32_t v : p.jumps)
                word(v);
            out.write((const char*)p.bytes.data(), (std::streamsize)p.bytes.size());
        }
        if (!out.flush())
            ec = std::make_error_code(std::errc::io_error);
    }
    if (!ec)
        std::filesystem::rename(fresh, file, ec);
    if (!ec)
        return true;
    std::error_code gone;
    std::filesystem::remove(fresh, gone);
    return false;
}
std::string FoundCode::List() const
{
    std::string t;
    char line[80];
    for (const auto& [block, versions] : blocks_)
        for (size_t n = 0; n < versions.size(); n++)
            for (const uint32_t at : versions[n].entries)
                std::snprintf(line, sizeof line, "start %08X %u\n", at, (unsigned)n), t += line;
    for (const VuProgram& p : programs_)
        std::snprintf(line, sizeof line, "vector unit %u start %04X %u bytes %u jumps\n", p.unit, p.start, (unsigned)p.bytes.size(), (unsigned)p.jumps.size()), t += line;
    return t;
}
} // namespace ps2
