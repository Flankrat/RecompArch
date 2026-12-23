// SPDX-License-Identifier: GPL-3.0-or-later
// The library sys_net, as a console without a network: it starts, but no name is found and no socket opens. Programs
// that can play without a network (ClassiCube asks for its servers' addresses in a thread of its own) go on.
// Function numbers, structures and error numbers from PSL1GHT's net/net.h, net/netdb.h and sprx/libnet (MIT, 44970be).
#include "../lv2/lv2.h"

namespace ps3::lv2
{
namespace
{
constexpr int32_t kNetDown = 50; // NET_ENETDOWN
constexpr int32_t kBadSocket = 9; // NET_EBADF
constexpr int32_t kTryAgain = 2; // TRY_AGAIN in net/netdb.h: what is left in "h_errno" when no name is found

// net_errno and net_h_errno: the console has one of each per thread; here one for all threads (unsettled). They lie in a
// piece of the program's memory taken when first asked for.
uint32_t s_numbers = 0;
bool Numbers()
{
    if (!s_numbers) s_numbers = Memory_NewStack(0x1000);
    return s_numbers != 0;
}
uint32_t Fail(int32_t number) // what a socket function gives back: -1, and the reason in net_errno
{
    if (Numbers()) Write<int32_t>(s_numbers, number);
    return uint32_t(-1);
}

// The two places are addresses, not error numbers: they go back as they are (the stacks' part of memory lies above
// 0x80000000, which LV2_CALL would widen as a negative number)
void ErrnoPlace(Ppu& c) { Answer(c, Numbers() ? s_numbers : 0); }
void HErrnoPlace(Ppu& c) { Answer(c, Numbers() ? s_numbers + 4 : 0); }
uint32_t Start(uint32_t parameters)
{
    if (!Memory_Usable(parameters, 12)) return kInvalid; // memory, its size, flags
    return kOk;
}
uint32_t Finish() { return kOk; }
uint32_t NoHost() // netGetHostByName, netGetHostByAddr: no name server answers
{
    if (Numbers()) Write<int32_t>(s_numbers + 4, kTryAgain);
    return 0;
}
uint32_t NoNetwork() { return Fail(kNetDown); } // a new socket
uint32_t NoSocket() { return Fail(kBadSocket); } // anything done with a socket: none was ever opened
} // namespace

void Net_Start()
{
    s_numbers = 0; // a new program: its memory starts empty
    AddLibrary({ { "sys_net", 0x139A9E9B, LV2_CALL(Start) }, { "sys_net", 0xB68D5625, LV2_CALL(Finish) },
                 { "sys_net", 0x6005CDE1, ErrnoPlace }, { "sys_net", 0xC9157D30, HErrnoPlace },
                 { "sys_net", 0x71F4C717, LV2_CALL(NoHost) }, { "sys_net", 0xF7AC8941, LV2_CALL(NoHost) },
                 { "sys_net", 0x9C056962, LV2_CALL(NoNetwork) },
                 { "sys_net", 0x64F66D35, LV2_CALL(NoSocket) }, { "sys_net", 0xDC751B40, LV2_CALL(NoSocket) }, { "sys_net", 0xFBA04F37, LV2_CALL(NoSocket) },
                 { "sys_net", 0x9647570B, LV2_CALL(NoSocket) }, { "sys_net", 0x1F953B9F, LV2_CALL(NoSocket) }, { "sys_net", 0x051EE3EE, LV2_CALL(NoSocket) },
                 { "sys_net", 0x6DB6E8CD, LV2_CALL(NoSocket) }, { "sys_net", 0xA50777C6, LV2_CALL(NoSocket) }, { "sys_net", 0x88F03575, LV2_CALL(NoSocket) },
                 { "sys_net", 0x5A045BD1, LV2_CALL(NoSocket) }, { "sys_net", 0xB0A59804, LV2_CALL(NoSocket) } });
}
} // namespace ps3::lv2
