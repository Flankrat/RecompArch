// SPDX-License-Identifier: GPL-3.0-or-later
// cellSysmodule and the start of cellSysutil. System libraries are ours and always there, so "loading" one only
// keeps the books. Numbers from PSL1GHT's sysmodule.h and sysutil.h (MIT).
#include "../lv2/lv2.h"

#include <atomic>
#include <deque>
#include <map>

namespace ps3::lv2
{
namespace
{
constexpr uint32_t kNotLoaded = 0x80012003;
std::map<uint32_t, int> s_loaded;

uint32_t Nothing() { return kOk; }
uint32_t LoadModule(uint32_t id)
{
    s_loaded[id]++;
    return kOk;
}
uint32_t UnloadModule(uint32_t id)
{
    const auto m = s_loaded.find(id);
    if (m == s_loaded.end()) return kNotLoaded;
    if (--m->second == 0) s_loaded.erase(m);
    return kOk;
}
uint32_t IsLoaded(uint32_t id) { return s_loaded.count(id) ? kOk : kNotLoaded; }

// ---- what the system tells a program: it calls the functions the program left, when the program asks for it
struct Callback
{
    uint32_t function = 0;
    uint64_t argument = 0;
};
Callback s_callbacks[4];
std::atomic<bool> s_exit_wanted{ false };
std::deque<uint32_t> s_news; // what else there is to tell

uint32_t Register(uint32_t slot, uint32_t function, uint64_t argument)
{
    if (slot > 3) return kInvalid;
    s_callbacks[slot] = { function, argument };
    return kOk;
}
uint32_t Unregister(uint32_t slot)
{
    if (slot > 3) return kInvalid;
    s_callbacks[slot] = {};
    return kOk;
}
void Check(Ppu& c)
{
    if (s_exit_wanted.exchange(false))
        for (const Callback& f : s_callbacks)
            if (f.function) CallProgram(c, f.function, { 0x0101, 0, f.argument });
    for (; !s_news.empty();)
    {
        const uint32_t what = s_news.front();
        s_news.pop_front();
        for (const Callback& f : s_callbacks)
            if (f.function) CallProgram(c, f.function, { what, 0, f.argument });
    }
    Dialogs_Check(c);
    AnswerError(c, kOk);
}
uint32_t Parameter(uint32_t which, uint32_t answer)
{
    if (!Memory_Usable(answer, 4)) return kInvalid;
    // language: English (US); the cross confirms; everything else as a console out of the box has it: off (unsettled)
    Write<uint32_t>(answer, which == 0x0111 || which == 0x0112 ? 1 : 0);
    return kOk;
}
} // namespace

void Modules_Tell(uint32_t what) { s_news.push_back(what); }
void RequestExit() { s_exit_wanted = true; }
bool ExitWaits() { return s_exit_wanted; }

void Modules_Start()
{
    s_news.clear();
    AddLibrary({ { "cellSysmodule", 0x63FF6FF9, LV2_CALL(Nothing) }, { "cellSysmodule", 0x96C07ADF, LV2_CALL(Nothing) }, { "cellSysmodule", 0x32267A31, LV2_CALL(LoadModule) },
                 { "cellSysmodule", 0x112A5EE9, LV2_CALL(UnloadModule) }, { "cellSysmodule", 0x5A59E258, LV2_CALL(IsLoaded) },
                 { "cellSysutil", 0x9D98AFA0, LV2_CALL(Register) }, { "cellSysutil", 0x02FF3C1B, LV2_CALL(Unregister) }, { "cellSysutil", 0x189A74DA, Check },
                 { "cellSysutil", 0x40E895D3, LV2_CALL(Parameter) } });
}
} // namespace ps3::lv2
