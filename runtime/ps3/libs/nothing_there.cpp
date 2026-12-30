// SPDX-License-Identifier: GPL-3.0-or-later
// What isn't connected to this console: a network cable (cellNetCtl) and a mouse (sys_io). Games ask for both, and go on without.
// Functions, structures and numbers from PSL1GHT's net/netctl.h and io/mouse.h and its export lists (MIT, 44970be).
#include "../lv2/lv2.h"

#include <cstring>

namespace ps3::lv2
{
namespace
{
// ---- cellNetCtl
constexpr uint32_t kNotStarted = 0x80130101, kStartedAlready = 0x80130102, kTooManyHandlers = 0x80130103, kNoSuchHandler = 0x80130104, kBadCode = 0x80130106, kBadPlace = 0x80130107,
                   kNotConnected = 0x80130108, kNoNetwork = 0x80130182;
constexpr uint32_t kLoaded = 0x0801, kFinished = 0x0802, kUnloaded = 0x0803; // what the start dialog tells the program
bool s_net = false;
bool s_handlers[8] = {}; // (nothing ever changes, so they are only counted)

uint32_t NetStart()
{
    if (s_net) return kStartedAlready;
    s_net = true;
    return kOk;
}
uint32_t NetEnd()
{
    s_net = false;
    for (bool& h : s_handlers) h = false;
    return kOk;
}
uint32_t NetState(uint32_t at)
{
    if (!s_net) return kNotStarted;
    if (!Memory_Usable(at, 4)) return kBadPlace;
    Write<uint32_t>(at, 0); // disconnected
    return kOk;
}
uint32_t NetInfo(uint32_t code, uint32_t at)
{
    if (!s_net) return kNotStarted;
    if (code < 1 || code > 24) return kBadCode;
    if (!Memory_Usable(at, 8)) return kBadPlace;
    if (code != 1 && code != 2 && code != 4) return kNotConnected;
    std::memset(g_memory + at, 0, code == 2 ? 8 : 4); // a socket for a cable, without an address of its own, and no cable in it
    return kOk;
}
uint32_t NetNat(uint32_t) { return s_net ? kNotConnected : kNotStarted; }
uint32_t NetAddHandler(uint32_t, uint32_t, uint32_t answer)
{
    if (!s_net) return kNotStarted;
    for (uint32_t k = 0; k < 8; k++)
        if (!s_handlers[k])
        {
            Write<uint32_t>(answer, k);
            s_handlers[k] = true;
            return kOk;
        }
    return kTooManyHandlers;
}
uint32_t NetRemoveHandler(uint32_t id)
{
    if (!s_net) return kNotStarted;
    if (id >= 8 || !s_handlers[id]) return kNoSuchHandler;
    s_handlers[id] = false;
    return kOk;
}
// The dialog that connects the console: it opens, finds no network, and is over
uint32_t DialogLoad(uint32_t)
{
    Modules_Tell(kLoaded), Modules_Tell(kFinished);
    return kOk;
}
uint32_t DialogAbort() { return kOk; }
uint32_t DialogUnload(uint32_t at) // a size of 64 bits, then the result
{
    if (at && Memory_Usable(at, 12)) Write<uint32_t>(at + 8, kNoNetwork);
    Modules_Tell(kUnloaded);
    return kOk;
}

// ---- a mouse
constexpr uint32_t kMouseBad = 0x80121202, kMouseAgain = 0x80121203, kMouseNotStarted = 0x80121204, kNoMouse = 0x80121207; // (unsettled: as the controllers' numbers)
bool s_mice = false;
uint32_t s_most = 0;
uint32_t MouseStart(uint32_t most)
{
    if (s_mice) return kMouseAgain;
    if (most == 0 || most > 127) return kMouseBad;
    s_mice = true, s_most = most;
    return kOk;
}
uint32_t MouseEnd()
{
    if (!s_mice) return kMouseNotStarted;
    s_mice = false;
    return kOk;
}
uint32_t MouseInfo(uint32_t at)
{
    if (!s_mice) return kMouseNotStarted;
    if (!Memory_Usable(at, 12 + 127 * 5)) return kMouseBad;
    std::memset(g_memory + at, 0, 12 + 127 * 5);
    Write<uint32_t>(at, s_most);
    return kOk;
}
uint32_t MouseData(uint32_t port, uint32_t)
{
    if (!s_mice) return kMouseNotStarted;
    return port >= s_most ? kMouseBad : kNoMouse;
}
uint32_t MouseClear(uint32_t port) { return MouseData(port, 0); }
} // namespace

void NothingThere_Start()
{
    s_net = s_mice = false;
    for (bool& h : s_handlers) h = false;
    AddLibrary({ { "cellNetCtl", 0xBD5A59FC, LV2_CALL(NetStart) }, { "cellNetCtl", 0x105EE2CB, LV2_CALL(NetEnd) }, { "cellNetCtl", 0x8B3EBA69, LV2_CALL(NetState) },
                 { "cellNetCtl", 0x1E585B5D, LV2_CALL(NetInfo) }, { "cellNetCtl", 0x3A12865F, LV2_CALL(NetNat) }, { "cellNetCtl", 0x0CE13C6B, LV2_CALL(NetAddHandler) },
                 { "cellNetCtl", 0x901815C3, LV2_CALL(NetRemoveHandler) }, { "cellNetCtl", 0x04459230, LV2_CALL(DialogLoad) }, { "cellNetCtl", 0x71D53210, LV2_CALL(DialogAbort) },
                 { "cellNetCtl", 0x0F1F13D3, LV2_CALL(DialogUnload) } });
    AddLibrary({ { "sys_io", 0xC9030138, LV2_CALL(MouseStart) }, { "sys_io", 0xE10183CE, LV2_CALL(MouseEnd) }, { "sys_io", 0x5BAF30FB, LV2_CALL(MouseInfo) },
                 { "sys_io", 0x3138E632, LV2_CALL(MouseData) }, { "sys_io", 0x6BD131F0, LV2_CALL(MouseData) }, { "sys_io", 0xA328CC35, LV2_CALL(MouseData) },
                 { "sys_io", 0x3EF66B95, LV2_CALL(MouseClear) } });
}
} // namespace ps3::lv2
