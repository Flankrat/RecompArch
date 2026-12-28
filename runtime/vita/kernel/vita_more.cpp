// SPDX-License-Identifier: GPL-3.0-or-later
// Small system functions that VitaSDK's common libraries (SDL, vita2d) ask for: memory heaps, how much memory is free, the system's messages and
// keyboard, and devices RecompArch doesn't have for the Vita (microphone, network, USB keyboard and mouse). Written from VitaSDK's public headers.
//
// Assumed: messages are told to the player in a line of text and answered with OK at once; the keyboard is closed at once, as by a player who types nothing.
#include <algorithm>
#include <cstring>

#include "vita_system.h"

namespace vita
{
namespace
{
using K = VitaKernel;
using C = VitaCpu;

uint32_t Nothing(K&, C&) { return 0; }
uint32_t No(K&, C&) { return kErrorGeneral; }
uint32_t NoMicrophone(K&, C&) { return 0x80260101; }

// ---- heaps in a piece of memory the program gives. What is taken is listed here, not in the program's memory ----
constexpr uint32_t kGrain = 16;
K::System::Heap* HeapOf(K& k, uint32_t at)
{
    const auto it = k.Sys().heaps.find(at);
    return it == k.Sys().heaps.end() ? nullptr : &it->second;
}
uint32_t Take(K::System::Heap& h, uint32_t base, uint32_t size, uint32_t align)
{
    if (align & (align - 1) || size > h.size) return 0;
    size = std::max((size + kGrain - 1) & ~(kGrain - 1), kGrain), align = std::max(align, kGrain);
    const auto up = [align](uint64_t at) { return (at + align - 1) & ~(uint64_t)(align - 1); };
    uint64_t at = up(base);
    for (const auto& [start, length] : h.taken)
    {
        if (at + size <= start) break;
        at = up((uint64_t)start + length);
    }
    if (at + size > (uint64_t)base + h.size) return 0;
    h.taken[(uint32_t)at] = size;
    return (uint32_t)at;
}
uint32_t CreateHeap(K& k, C& c)
{
    if (!c.r[0] || !c.r[1] || !k.memory.Has(c.r[0], c.r[1])) return 0;
    k.Sys().heaps[c.r[0]] = {c.r[1], {}};
    return c.r[0];
}
uint32_t DestroyHeap(K& k, C& c) { k.Sys().heaps.erase(c.r[0]); return 0; }
uint32_t HeapTake(K& k, C& c)
{
    K::System::Heap* const h = HeapOf(k, c.r[0]);
    return h ? Take(*h, c.r[0], c.r[1], kGrain) : 0;
}
uint32_t HeapTakeAligned(K& k, C& c)
{
    K::System::Heap* const h = HeapOf(k, c.r[0]);
    return h ? Take(*h, c.r[0], c.r[2], c.r[1]) : 0;
}
uint32_t HeapTakeZeros(K& k, C& c)
{
    K::System::Heap* const h = HeapOf(k, c.r[0]);
    const uint64_t size = (uint64_t)c.r[1] * c.r[2];
    const uint32_t at = h && size <= h->size ? Take(*h, c.r[0], (uint32_t)size, kGrain) : 0;
    if (void* const to = at ? k.memory.At(at, (uint32_t)size) : nullptr) std::memset(to, 0, (size_t)size);
    return at;
}
uint32_t HeapGive(K& k, C& c)
{
    if (K::System::Heap* const h = HeapOf(k, c.r[0])) h->taken.erase(c.r[1]);
    return 0;
}
uint32_t HeapResize(K& k, C& c)
{
    K::System::Heap* const h = HeapOf(k, c.r[0]);
    if (!h) return 0;
    const auto old = h->taken.find(c.r[1]);
    if (old == h->taken.end()) return c.r[1] ? 0 : Take(*h, c.r[0], c.r[2], kGrain);
    const uint32_t size = old->second, at = Take(*h, c.r[0], c.r[2], kGrain), some = std::min(size, c.r[2]);
    if (!at) return 0;
    const void* const from = k.memory.At(c.r[1], some);
    void* const to = k.memory.At(at, some);
    if (some && from && to) std::memcpy(to, from, some);
    h->taken.erase(c.r[1]);
    return at;
}
uint32_t HeapEmpty(K& k, C& c)
{
    const K::System::Heap* const h = HeapOf(k, c.r[0]);
    return !h || h->taken.empty();
}

// How much is left: of what a game may have on the console (256 MB, and 112 MB of the graphics' memory)
uint32_t Left(K& k, bool picture)
{
    uint64_t taken = 0;
    for (const auto& [id, b] : k.Sys().blocks)
        if ((b.base >= 0x60000000 && b.base < 0x68000000) == picture) taken += b.size;
    const uint64_t most = (picture ? 112u : 256u) << 20;
    return taken < most ? (uint32_t)(most - taken) : 0;
}
uint32_t FreeMemory(K& k, C& c)
{
    uint8_t* const to = (uint8_t*)k.memory.At(c.r[0], 16);
    if (!to) return kErrorIllegalAddress;
    const uint32_t v[3] = {Left(k, false), Left(k, true), 26u << 20};
    std::memcpy(to + 4, v, sizeof v);
    return 0;
}
uint32_t SemaphoreInfo(K& k, C& c)
{
    const K::Object* const o = k.FindObject((int)c.r[0], K::Object::Semaphore);
    if (!o) return kErrorUnknownSemaphore;
    uint8_t* const to = (uint8_t*)k.memory.At(c.r[1], 60);      // size, id, name[32], attributes, first count, count, most, waiting threads
    if (!to) return kErrorIllegalAddress;
    const uint32_t v[5] = {o->attributes, (uint32_t)o->count, (uint32_t)o->count, (uint32_t)o->most, (uint32_t)o->waiting.size()};
    std::memset(to + 4, 0, 56);
    std::memcpy(to + 4, &o->id, 4);
    std::memcpy(to + 8, o->name.c_str(), std::min<size_t>(o->name.size(), 31));
    std::memcpy(to + 40, v, sizeof v);
    return 0;
}

// ---- the system's messages and its keyboard ----
constexpr uint32_t kNone = 0, kFinished = 2, kBusy = 0x80020401, kNoDialog = 0x80020404;
uint32_t ShowMessage(K& k, C& c)
{
    if (!k.memory.Has(c.r[0], 0x88)) return kErrorIllegalAddress;
    if (k.Sys().message != kNone) return kBusy;
    // SceMsgDialogParam: the mode (1: the program's own text) behind 0x4C bytes, then where that text's description is, which names it second
    const uint32_t mode = k.memory.Read<uint32_t>(c.r[0] + 0x4C), own = k.memory.Read<uint32_t>(c.r[0] + 0x50);
    if (mode == 1 && own) k.Sys().Tell(k.memory.Text(k.memory.Read<uint32_t>(own + 4), 512));
    k.Sys().message = kFinished, k.Sys().messageMode = mode;
    return 0;
}
uint32_t MessageState(K& k, C&) { return k.Sys().message; }
uint32_t MessageAnswer(K& k, C& c)
{
    uint8_t* const to = (uint8_t*)k.memory.At(c.r[0], 0x2C);
    if (!to) return kErrorIllegalAddress;
    if (k.Sys().message != kFinished) return kNoDialog;
    const uint32_t v[3] = {k.Sys().messageMode, 0, 1};          // (1: OK, or yes)
    std::memcpy(to, v, sizeof v);
    return 0;
}
uint32_t EndMessage(K& k, C&) { k.Sys().message = kNone; return 0; }
uint32_t OpenKeyboard(K& k, C&)
{
    if (k.Sys().keyboard != kNone) return kBusy;
    k.Sys().Tell("The program asked for text. RecompArch has no keyboard for the Vita yet, so it was closed.");
    k.Sys().keyboard = kFinished;
    return 0;
}
uint32_t KeyboardState(K& k, C&) { return k.Sys().keyboard; }
uint32_t KeyboardAnswer(K& k, C& c)
{
    uint8_t* const to = (uint8_t*)k.memory.At(c.r[0], 0x24);
    if (!to) return kErrorIllegalAddress;
    if (k.Sys().keyboard != kFinished) return kNoDialog;
    const uint32_t v[2] = {1, 1};                               // the player went away; with the button that closes it
    std::memcpy(to, v, sizeof v);
    return 0;
}
uint32_t EndKeyboard(K& k, C&) { k.Sys().keyboard = kNone; return 0; }

// The player's settings: English, a cross for yes
uint32_t Preference(K& k, C& c)
{
    return k.memory.Write<uint32_t>(c.r[1], c.r[0] == 1 || c.r[0] == 2) ? 0 : kErrorIllegalAddress;        // SCE_SYSTEM_PARAM_ID_: 1 language, 2 which button means yes
}
uint32_t PreferenceText(K& k, C& c)
{
    static constexpr char kPlayer[] = "Player";
    void* const to = c.r[2] >= sizeof kPlayer ? k.memory.At(c.r[1], sizeof kPlayer) : nullptr;
    if (!to) return kErrorInvalidArgument;
    std::memcpy(to, kPlayer, sizeof kPlayer);
    return 0;
}
// An event the system has for the program: none
uint32_t NoEvents(K& k, C& c)
{
    void* const to = k.memory.At(c.r[0], 0x80);
    if (!to) return kErrorIllegalAddress;
    std::memset(to, 0, 0x80);
    return 0;
}

constexpr VitaNamed kMore[] = {
    {"sceClibMspaceCreate", CreateHeap}, {"sceClibMspaceDestroy", DestroyHeap}, {"sceClibMspaceMalloc", HeapTake}, {"sceClibMspaceMemalign", HeapTakeAligned},
    {"sceClibMspaceCalloc", HeapTakeZeros}, {"sceClibMspaceFree", HeapGive}, {"sceClibMspaceRealloc", HeapResize}, {"sceClibMspaceIsHeapEmpty", HeapEmpty},
    {"sceKernelGetFreeMemorySize", FreeMemory}, {"sceAppMgrGetBudgetInfo", No}, {"sceKernelGetSemaInfo", SemaphoreInfo},
    {"sceMsgDialogInit", ShowMessage}, {"sceMsgDialogGetStatus", MessageState}, {"sceMsgDialogGetResult", MessageAnswer}, {"sceMsgDialogTerm", EndMessage},
    {"sceMsgDialogClose", Nothing}, {"sceMsgDialogAbort", Nothing},
    {"sceImeDialogInit", OpenKeyboard}, {"sceImeDialogGetStatus", KeyboardState}, {"sceImeDialogGetResult", KeyboardAnswer}, {"sceImeDialogTerm", EndKeyboard},
    {"sceImeDialogAbort", Nothing}, {"sceCommonDialogUpdate", Nothing}, {"sceCommonDialogSetConfigParam", Nothing}, {"sceCommonDialogIsRunning", Nothing},
    {"sceSysmoduleLoadModule", Nothing}, {"sceSysmoduleUnloadModule", Nothing}, {"sceSysmoduleIsLoaded", Nothing}, {"sceSysmoduleLoadModuleInternal", Nothing},
    {"sceSysmoduleUnloadModuleInternal", Nothing}, {"sceSysmoduleLoadModuleInternalWithArg", Nothing},
    {"sceAppUtilInit", Nothing}, {"sceAppUtilShutdown", Nothing}, {"sceAppUtilSystemParamGetInt", Preference}, {"sceAppUtilSystemParamGetString", PreferenceText},
    {"sceAppMgrReceiveSystemEvent", No}, {"_sceAppMgrGetAppState", NoEvents}, {"sceAppMgrSetInfobarState", Nothing}, {"sceShellUtilInitEvents", Nothing}, {"sceShellUtilLock", Nothing}, {"sceShellUtilUnlock", Nothing},
    {"sceCtrlSetActuator", Nothing}, {"sceCtrlSetLightBar", Nothing}, {"sceCtrlResetLightBar", Nothing}, {"sceCtrlGetBatteryInfo", No}, {"sceGxmSetYuvProfile", Nothing},
    {"sceHidKeyboardEnumerate", Nothing}, {"sceHidKeyboardRead", No}, {"sceHidMouseEnumerate", Nothing}, {"sceHidMouseRead", No},
    {"sceAudioInOpenPort", NoMicrophone}, {"sceAudioInInput", NoMicrophone}, {"sceAudioInReleasePort", NoMicrophone},
    {"sceIoChstat", Nothing}, {"sceIoChstatByFd", Nothing}, {"sceIoDevctl", No},
    {"sceGxmVshInitialize", No}, {"_sceSharedFbOpen", No}, {"sceSharedFbClose", No}, {"sceSharedFbBegin", No}, {"sceSharedFbEnd", No}, {"sceSharedFbGetInfo", No},
    {"sceCameraOpen", No}, {"sceCameraClose", No}, {"sceCameraStart", No}, {"sceCameraStop", No}, {"sceCameraRead", No}, {"sceCameraIsActive", No},
    {"sceNetCtlInetGetInfo", No}, {"sceNetCtlInetGetState", No},
    {"sceNetInit", No}, {"sceNetTerm", Nothing}, {"sceNetCtlInit", No}, {"sceNetCtlTerm", Nothing}, {"sceNetShowNetstat", No},
    {"sceNetRecv", No}, {"sceNetSend", No}, {"sceNetSocketClose", No}, {"sceNetSocket", No},
};
}   // namespace

std::span<const VitaNamed> VitaMore() { return kMore; }
}   // namespace vita
