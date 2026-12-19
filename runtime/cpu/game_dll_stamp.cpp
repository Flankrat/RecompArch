// SPDX-License-Identifier: GPL-3.0-or-later
// The variant a game library was built as, from the stamps in its file (game_dll_stamp.h).
#include "game_dll_stamp.h"

#include <fstream>
#include <vector>

namespace
{
constexpr std::size_t STAMP_MAX = 256;   // (longer printable text is not a stamp)

// The variant names in one stamp: every " cpu:<name>.<hash>" part (a real stamp has one; the
// last one counts as the stamp's variant). namesFma3: whether any of them is fma3.
std::string StampVariant(const std::string& stamp, bool& namesFma3)
{
    std::string last = "plain";   // (no cpu: part: built before variants)
    for (std::size_t v = stamp.find(" cpu:"); v != std::string::npos; v = stamp.find(" cpu:", v + 1))
    {
        std::string variant = stamp.substr(v + 5);
        variant = variant.substr(0, variant.find_first_of(". "));   // (up to its hash)
        namesFma3 |= variant == "fma3";
        last = variant;
    }
    return last;
}
}   // namespace

std::string GameDll_FileVariant(const std::filesystem::path& file)
{
    std::ifstream f(file, std::ios::binary);
    if (!f) return "";
    std::vector<char> buf(GAME_DLL_STAMP_BLOCK);
    // the end of the block before, then this one: a stamp may straddle two blocks. The kept end
    // is longer than a stamp, so a stamp cut off at a block's end is whole in the next look; one
    // already whole in it is seen twice, which changes nothing (the first is still the first).
    std::string data;
    std::string first;   // the first stamp's variant
    bool fma3 = false;
    while (f)
    {
        f.read(buf.data(), (std::streamsize)buf.size());
        std::streamsize n = f.gcount();
        if (n <= 0) break;
        data.append(buf.data(), (std::size_t)n);
        for (std::size_t at = data.find("gen:"); at != std::string::npos; at = data.find("gen:", at + 1))
        {
            std::size_t end = at;
            while (end < data.size() && end - at < STAMP_MAX && data[end] >= 0x20 && data[end] < 0x7F) end++;
            if (end >= data.size() || data[end] != '\0') continue;   // (not a stamp, or cut off: next block)
            std::string stamp = data.substr(at, end - at);
            if (stamp.find(" lib:") == std::string::npos) continue;
            std::string variant = StampVariant(stamp, fma3);
            if (fma3) return "fma3";   // (nothing after it can change the answer)
            if (first.empty()) first = variant;
        }
        if (data.size() > 2 * STAMP_MAX) data.erase(0, data.size() - 2 * STAMP_MAX);
    }
    return first.empty() ? "plain" : first;
}
