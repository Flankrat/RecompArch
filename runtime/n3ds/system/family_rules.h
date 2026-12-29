// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
// What the family (n3ds_family.cpp) decides without the console: nothing here needs Azahar, so that recomparch_n3ds_test
// (tools/n3ds_test/rules_test.cpp) can check it in every build.
#include <atomic>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <format>
#include <string>
#include <vector>

#include "n3ds/loader/n3ds_program.h"
#include "n3ds/loader/sha256.h"
#include "n3ds/n3ds_library.h"

namespace n3ds
{
// ------------------------------------------------------------------ the picture
// Both screens are one picture of 400x480: the top one above, the bottom one centred under it
constexpr uint32_t kTopWidth = 400, kBottomWidth = 320, kScreenHeight = 240;
constexpr uint32_t kWidth = kTopWidth, kHeight = 2 * kScreenHeight, kBottomLeft = (kTopWidth - kBottomWidth) / 2;

// Where a pointer on the whole picture (-1..1, y up) is on the bottom screen (0..1, y down); false: not on it
inline bool OnBottomScreen(float x, float y, float& across, float& down)
{
    across = ((x + 1) / 2 * kWidth - kBottomLeft) / kBottomWidth;
    down = ((1 - y) / 2 * kHeight - kScreenHeight) / kScreenHeight;
    return across >= 0 && across < 1 && down >= 0 && down < 1;
}

// ------------------------------------------------------------------ the end
// When the console is switched off after the player pressed Stop: not in the middle of a save, for as long as
// `mayStop` (Azahar's core/recomparch/saving.h) allows, counted from the first time it is asked here. `atOnce`: the
// process is ending, so nothing is waited for
class StopRule
{
public:
    using Clock = std::chrono::steady_clock;
    template <class MayStop> bool Now(bool stopping, bool atOnce, Clock::time_point now, const MayStop& mayStop)
    {
        if (!stopping) return false;
        if (atOnce) return true;
        if (m_told == Clock::time_point{}) m_told = now;
        return mayStop(now - m_told);
    }

private:
    Clock::time_point m_told{};
};

// A program can keep one of the console's own functions busy for ever, by a senseless number: then RunLoop never comes back to
// where StopRule is asked. Whatever the family is called for from in there asks this, and leaves with an exception when the
// player has been waiting for longer than any save may take (2 s), but before Stop gives up (4 s)
class StuckRule
{
public:
    using Clock = std::chrono::steady_clock;
    void Asked(Clock::time_point now)       // the player pressed Stop
    {
        Clock::rep none = 0;
        m_since.compare_exchange_strong(none, now.time_since_epoch().count());
    }
    bool Now(Clock::time_point now) const
    {
        const Clock::rep since = m_since;
        return since && now.time_since_epoch() - Clock::duration(since) > std::chrono::milliseconds(2700);
    }

private:
    std::atomic<Clock::rep> m_since{ 0 };
};

// ------------------------------------------------------------------ the game's library
inline std::string ProgramHash(const Program& program)
{
    Sha256 hash;
    for (const Segment* s : { &program.text, &program.readOnly, &program.data }) hash.Add(s->bytes.data(), s->bytes.size());
    std::string text;
    for (const uint8_t b : hash.Finish()) text += std::format("{:02x}", b);
    return text;
}

// Whether compiled code reads our lists the way we write them (n3ds_library.h N3dsLayout)
inline bool ReadsOurLists(const N3dsLibrary& library)
{
    if (!N3ds_SameLayout(library.layout, N3ds_LayoutHere())) return false;
    static const ArmEntry entries[] = { { 0x100000, 0, [](ArmCtx*, uint32_t) {} }, { 0x100011, 0x20, [](ArmCtx*, uint32_t) {} } };
    static const ArmModule module = { "look-up test", entries, 2, 0x20, -1 };
    ArmCode code;
    code.Add(module);
    const ArmCode::Slot* found = library.layout.find(&code, 0x100011);
    return found && found == code.Find(0x100011) && found->at == 0x20 && !library.layout.find(&code, 0x100012);
}

// "" when this library's code is this program's, else why it isn't used
inline std::string WhyNot(const N3dsLibrary* library, const Program& program)
{
    if (!library || library->abi != kN3dsLibraryAbi || !ReadsOurLists(*library)) return "its library was built for another version of RecompArch: build the game again";
    if (ProgramHash(program) != library->source) return "its library was built from another program: build the game again";
    return "";
}

// ------------------------------------------------------------------ the graphics card
// In which order the PC's cards are tried: the one the hub draws on first (family.h "adapter_luid"; null: not known), then
// the others as the driver lists them. luids: each card's, written as the hub writes it, or "" where it has none
inline std::vector<uint32_t> CardOrder(const std::vector<std::string>& luids, const char* hub)
{
    std::vector<uint32_t> order;
    const auto isHubs = [&](uint32_t i) { return hub && *hub && luids[i] == hub; };
    for (uint32_t i = 0; i < luids.size(); i++)
        if (isHubs(i)) order.push_back(i);
    for (uint32_t i = 0; i < luids.size(); i++)
        if (!isHubs(i)) order.push_back(i);
    return order;
}
inline std::string LuidText(const uint8_t (&luid)[8])
{
    std::string text;
    for (const uint8_t b : luid) text += std::format("{:02x}", b);
    return text;
}
}   // namespace n3ds
