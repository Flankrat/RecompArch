// SPDX-License-Identifier: GPL-3.0-or-later
// Written for RecompArch. See found_code.h.
#include "found_code.h"

#include <algorithm>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <iterator>

namespace ps2
{
namespace
{
constexpr char MARK[4] = {'P', 'S', '2', 'F'};
constexpr uint32_t FORMAT = 1, MOST_ENTRIES = FoundCode::BLOCK / 4;
} // namespace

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
    if (!in || std::memcmp(mark, MARK, 4) || word() != FORMAT)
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
    blocks_ = std::move(got.blocks_), count_ = count, grown_ = false, seen_.clear();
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
    char line[40];
    for (const auto& [block, versions] : blocks_)
        for (size_t n = 0; n < versions.size(); n++)
            for (const uint32_t at : versions[n].entries)
                std::snprintf(line, sizeof line, "start %08X %u\n", at, (unsigned)n), t += line;
    return t;
}
} // namespace ps2
