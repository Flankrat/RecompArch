// SPDX-License-Identifier: GPL-3.0-or-later
// The console without a network: nn_ac (going online) and nsysnet (sockets) answer what a console
// answers whose cable is out. Programs built with wut call them at their start without being asked to.
#include "cafe_life.h"

#include <atomic>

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

sint32 Connect() { return kNotConnected; }                       // (by its C++ name. Mario Kart 8 calls it: what it asks afterwards stays as it was)
sint32 ACIsApplicationConnected(uint32be* connected)
{
    if (connected) *connected = 0;
    return kFine;
}

// Going online in the background: the call itself is fine, for it only begins. That there is no network is what the game hears when it
// asks how far it is: the state (as Bayonetta 2 reads it: 0 connected, -1 failed, else still at it) and the last error, for which any
// number but 0 will do; the first three digits are those of going online. A game may take a refused call for a fault of its own:
// Bayonetta 2 then ended the thread that does this, and at its end waited for that thread for good.
constexpr sint32 kFailedState = -1, kNoNetworkError = 1030001;
std::atomic<bool> s_tried{false};
sint32 Begin() { s_tried = false; return kFine; }                 // (Initialize, Finalize, Close)
sint32 BeginToConnect() { s_tried = true; return kFine; }
sint32 ACConnect() { s_tried = true; return kNotConnected; }      // (by the C names, which homebrew calls: refused, and the state says so too)
sint32 GetStatus(uint32be* state) { if (state) *state = s_tried ? (uint32)kFailedState : 0; return kFine; }
sint32 GetConnectResult(uint32be* result) { if (result) *result = (uint32)kNotConnected; return kNotConnected; }      // (a game may look at either)
sint32 GetLastErrorCode(uint32be* number) { if (number) *number = s_tried ? (uint32)kNoNetworkError : 0; return kFine; }
// (the same by their C++ names, which games call; the flag there is one byte)
sint32 IsConnected(uint8* connected) { if (connected) *connected = 0; return kFine; }
sint32 NoNumber(uint32be* number) { if (number) *number = 0; return kFine; }         // (the state of closing: done)
sint32 NoAddress(uint32be* address) { if (address) *address = 0; return kNotConnected; }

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
    for (const char* name : { "ACConnect", "ACConnectWithConfigId" }) cafeExportRegisterFunc(ACConnect, "nn_ac", name, 0);
    cafeExportRegister("nn_ac", ACIsApplicationConnected, 0);
    for (const char* name : { "Initialize__Q2_2nn2acFv", "Finalize__Q2_2nn2acFv", "Close__Q2_2nn2acFv", "ACInitialize", "ACFinalize", "ACClose" })
        cafeExportRegisterFunc(Begin, "nn_ac", name, 0);
    cafeExportRegisterFunc(Connect, "nn_ac", "Connect__Q2_2nn2acFv", 0);
    for (const char* name : { "ConnectAsync__Q2_2nn2acFv", "ACConnectAsync" }) cafeExportRegisterFunc(BeginToConnect, "nn_ac", name, 0);
    cafeExportRegisterFunc(GetConnectResult, "nn_ac", "GetConnectResult__Q2_2nn2acFPQ2_2nn6Result", 0);
    cafeExportRegisterFunc(IsConnected, "nn_ac", "IsApplicationConnected__Q2_2nn2acFPb", 0);
    for (const char* name : { "GetLastErrorCode__Q2_2nn2acFPUi", "ACGetLastErrorCode" }) cafeExportRegisterFunc(GetLastErrorCode, "nn_ac", name, 0);
    for (const char* name : { "GetStatus__Q2_2nn2acFPQ3_2nn2ac6Status", "GetConnectStatus__Q2_2nn2acFPQ3_2nn2ac6Status", "ACGetStatus", "ACGetConnectStatus" })
        cafeExportRegisterFunc(GetStatus, "nn_ac", name, 0);
    cafeExportRegisterFunc(NoNumber, "nn_ac", "GetCloseStatus__Q2_2nn2acFPQ3_2nn2ac6Status", 0);
    for (const char* name : { "GetAssignedAddress__Q2_2nn2acFPUl", "GetAssignedSubnet__Q2_2nn2acFPUl", "GetAssignedGateway__Q2_2nn2acFPUl",
                              "GetAssignedPreferedDns__Q2_2nn2acFPUl", "GetAssignedAlternativeDns__Q2_2nn2acFPUl" })
        cafeExportRegisterFunc(NoAddress, "nn_ac", name, 0);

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
