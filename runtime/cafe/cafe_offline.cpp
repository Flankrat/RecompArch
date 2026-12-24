// SPDX-License-Identifier: GPL-3.0-or-later
// The console without a network: nn_ac (going online) and nsysnet (sockets) answer what a console
// answers whose cable is out. Programs built with wut call them at their start without being asked to.
#include "cafe_life.h"

#include "coreinit/coreinit_Thread.h"

namespace cafe
{
namespace
{
// (results of nn functions: below zero is a failure. As Cemu builds them, nn_common.h: level "status", module nn_ac)
constexpr sint32 kFine = 0, kNotConnected = (sint32)(5u << 29 | 13u << 20 | 1);
constexpr sint32 kNoSuchNetwork = 0x21;      // what socketlasterr says (Cemu, nsysnet.cpp: WU_SO_EAFNOSUPPORT)
constexpr sint32 kNoSocket = 0x9;            // (WU_SO_ENOTCONN)
sint32 s_error = 0;                          // (one for all threads: there is never a socket)

sint32 ACInitialize() { return kFine; }
sint32 ACFinalize() { return kFine; }
sint32 ACConnect() { return kNotConnected; }
sint32 ACConnectAsync() { return kNotConnected; }
sint32 ACClose() { return kFine; }
sint32 ACIsApplicationConnected(uint32be* connected)
{
    if (connected) *connected = 0;
    return kFine;
}

sint32 socket_lib_init() { s_error = 0; return 0; }
sint32 socket_lib_finish() { return 0; }
sint32 set_multicast_state(uint32) { return 0; }
sint32 socketlasterr() { return s_error; }
sint32 socket(sint32, sint32, sint32) { s_error = kNoSuchNetwork; return -1; }
sint32 WithoutSocket() { s_error = kNoSocket; return -1; }
sint32 getaddrinfo(const char*, const char*, const void*, uint32be* found) { if (found) *found = 0; return 4; }      // (EAI_FAIL)
void freeaddrinfo(void*) {}
// the console's byte order is the network's
uint32 SameLong(uint32 value) { return value; }
uint32 SameShort(uint32 value) { return value & 0xFFFF; }
}

void InitializeOffline()
{
    cafeExportRegister("nn_ac", ACInitialize, 0);
    cafeExportRegister("nn_ac", ACFinalize, 0);
    cafeExportRegister("nn_ac", ACConnect, 0);
    cafeExportRegister("nn_ac", ACConnectAsync, 0);
    cafeExportRegister("nn_ac", ACClose, 0);
    cafeExportRegister("nn_ac", ACIsApplicationConnected, 0);

    cafeExportRegister("nsysnet", socket_lib_init, 0);
    cafeExportRegister("nsysnet", socket_lib_finish, 0);
    cafeExportRegister("nsysnet", set_multicast_state, 0);
    cafeExportRegister("nsysnet", socketlasterr, 0);
    cafeExportRegister("nsysnet", socket, 0);
    cafeExportRegister("nsysnet", getaddrinfo, 0);
    cafeExportRegister("nsysnet", freeaddrinfo, 0);
    for (const char* name : { "accept", "bind", "connect", "getpeername", "getsockname", "getsockopt", "listen", "recv", "recvfrom",
                              "send", "sendto", "setsockopt", "shutdown", "socketclose", "select" })
        cafeExportRegisterFunc(WithoutSocket, "nsysnet", name, 0);
    for (const char* name : { "htonl", "ntohl" }) cafeExportRegisterFunc(SameLong, "nsysnet", name, 0);
    for (const char* name : { "htons", "ntohs" }) cafeExportRegisterFunc(SameShort, "nsysnet", name, 0);
}
}
