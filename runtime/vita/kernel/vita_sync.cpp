// SPDX-License-Identifier: GPL-3.0-or-later
// Event flags, condition variables, message pipes and callbacks as a recompiled Vita program calls them; how they work is in vita_kernel.cpp.
// Written from VitaSDK's public headers (names, numbers, structures).
//
// Assumed, as on the PSP or as elsewhere: sceKernelClearEventFlag keeps the bits it is given and clears the others (PSP: found by PPSSPP,
// Core/HLE/sceKernelEventFlag.cpp); a condition variable gives a mutex away altogether, however often it is locked, and brings it back like that.
#include <algorithm>
#include <cstring>

#include "vita_system.h"

namespace vita
{
namespace
{
using K = VitaKernel;
using C = VitaCpu;
using Object = K::Object;

uint32_t Fifth(K& k, const C& c) { return k.memory.Read<uint32_t>(c.r[13]); }       // the fifth argument lies on the stack

// An ...Info structure: its size, id and name[32], then `more`. The program says how much room there is and gets no more than that
uint32_t Tell(K& k, uint32_t to, int id, const std::string& name, std::initializer_list<uint32_t> more)
{
    uint32_t words[16] = {};
    const uint32_t size = 40 + 4 * (uint32_t)more.size(), room = k.memory.Read<uint32_t>(to);
    words[0] = size;
    words[1] = (uint32_t)id;
    std::memcpy(words + 2, name.c_str(), std::min<size_t>(name.size(), 31));
    std::copy(more.begin(), more.end(), words + 10);
    const uint32_t given = std::min(size, room);
    void* at = k.memory.At(to, std::max(given, 4u));
    if (!at) return kErrorIllegalAddress;
    if (given < 4) return kErrorIllegalSize;
    std::memcpy(at, words, given);
    return 0;
}

// ---- event flags ----
Object* Flag(K& k, uint32_t id) { return k.FindObject((int)id, Object::EventFlag); }
uint32_t CreateFlag(K& k, C& c)
{
    Object& o = k.NewObject(Object::EventFlag, k.memory.Text(c.r[0], 31), c.r[1]);
    o.bits = o.firstBits = c.r[2];
    return (uint32_t)o.id;
}
uint32_t SetFlag(K& k, C& c)
{
    Object* o = Flag(k, c.r[0]);
    return o ? k.SetBits(*o, c.r[1]) : kErrorUnknownEventFlag;
}
uint32_t ClearFlag(K& k, C& c)
{
    Object* o = Flag(k, c.r[0]);
    if (!o) return kErrorUnknownEventFlag;
    o->bits &= c.r[1];
    return 0;
}
template <bool Try> uint32_t WaitFlag(K& k, C& c)
{
    Object* o = Flag(k, c.r[0]);
    return o ? k.WaitBits(*o, c.r[1], c.r[2], c.r[3], Try ? 0 : Fifth(k, c), Try) : kErrorUnknownEventFlag;
}
uint32_t DeleteFlag(K& k, C& c)
{
    Object* o = Flag(k, c.r[0]);
    return o ? k.DeleteObject(*o) : kErrorUnknownEventFlag;
}
uint32_t FlagInfo(K& k, C& c)
{
    const Object* o = Flag(k, c.r[0]);
    return o ? Tell(k, c.r[1], o->id, o->name, {o->attributes, o->firstBits, o->bits, (uint32_t)o->waiting.size()}) : kErrorUnknownEventFlag;
}

// ---- condition variables ----
Object* Condition(K& k, uint32_t id) { return k.FindObject((int)id, Object::Condition); }
uint32_t CreateCondition(K& k, C& c)
{
    if (!k.FindObject((int)c.r[2], Object::Mutex)) return kErrorUnknownMutex;
    Object& o = k.NewObject(Object::Condition, k.memory.Text(c.r[0], 31), c.r[1]);
    o.lock = (int)c.r[2];
    return (uint32_t)o.id;
}
uint32_t DeleteCondition(K& k, C& c)
{
    Object* o = Condition(k, c.r[0]);
    return o ? k.DeleteObject(*o) : kErrorUnknownCondition;
}
uint32_t WaitCondition(K& k, C& c)
{
    Object* o = Condition(k, c.r[0]);
    return o ? k.WaitCondition(*o, c.r[1]) : kErrorUnknownCondition;
}
template <bool All> uint32_t SignalCondition(K& k, C& c)
{
    Object* o = Condition(k, c.r[0]);
    return o ? k.SignalCondition(*o, All) : kErrorUnknownCondition;
}
uint32_t SignalConditionTo(K& k, C& c)
{
    Object* o = Condition(k, c.r[0]);
    if (!o) return kErrorUnknownCondition;
    return c.r[1] ? k.SignalCondition(*o, false, (int)c.r[1]) : kErrorUnknownThread;
}

// The light ones are known by the address of a work area in the program's memory, their mutex as well
Object* Light(K& k, uint32_t work, Object::Kind kind = Object::LightCondition)
{
    const auto it = k.lightObjects.find(work);
    return it == k.lightObjects.end() ? nullptr : k.FindObject(it->second, kind);
}
uint32_t CreateLight(K& k, C& c)
{
    if (!k.memory.Has(c.r[0], 16)) return kErrorIllegalAddress;
    const Object* lock = Light(k, c.r[3], Object::LightMutex);
    if (!lock) return kErrorUnknownLightMutex;
    Object& o = k.NewObject(Object::LightCondition, k.memory.Text(c.r[1], 31), c.r[2]);
    o.lock = lock->id;
    k.lightObjects[c.r[0]] = o.id;
    return 0;
}
uint32_t DeleteLight(K& k, C& c)
{
    Object* o = Light(k, c.r[0]);
    if (!o) return kErrorUnknownLightCondition;
    k.lightObjects.erase(c.r[0]);
    return k.DeleteObject(*o);
}
uint32_t WaitLight(K& k, C& c)
{
    Object* o = Light(k, c.r[0]);
    return o ? k.WaitCondition(*o, c.r[1]) : kErrorUnknownLightCondition;
}
template <bool All> uint32_t SignalLight(K& k, C& c)
{
    Object* o = Light(k, c.r[0]);
    return o ? k.SignalCondition(*o, All) : kErrorUnknownLightCondition;
}
uint32_t SignalLightTo(K& k, C& c)
{
    Object* o = Light(k, c.r[0]);
    if (!o) return kErrorUnknownLightCondition;
    return c.r[1] ? k.SignalCondition(*o, false, (int)c.r[1]) : kErrorUnknownThread;
}

// ---- message pipes ----
Object* PipeOf(K& k, uint32_t id) { return k.FindObject((int)id, Object::Pipe); }
uint32_t CreatePipe(K& k, C& c)
{
    const uint32_t size = Fifth(k, c) ? k.memory.Read<uint32_t>(Fifth(k, c)) : 0;       // (of the options, which say how often it may be opened)
    if (c.r[1] != 0x40) return kErrorIllegalType;
    if (!c.r[3] || c.r[3] > 0x1000000 || size > 20) return kErrorIllegalSize;
    Object& o = k.NewObject(Object::Pipe, k.memory.Text(c.r[0], 31), c.r[2]);
    o.byPriority = false;
    o.most = (int)((c.r[3] + 0xFFF) & ~0xFFFu);
    return (uint32_t)o.id;
}
uint32_t DeletePipe(K& k, C& c)
{
    Object* o = PipeOf(k, c.r[0]);
    return o ? k.DeleteObject(*o) : kErrorUnknownPipe;
}
template <bool Send, bool Try> uint32_t Transfer(K& k, C& c)
{
    Object* o = PipeOf(k, c.r[0]);
    return o ? k.Transfer(*o, Send, c.r[1], c.r[2], c.r[3], Fifth(k, c), Try ? 0 : k.memory.Read<uint32_t>(c.r[13] + 4), Try) : kErrorUnknownPipe;
}
uint32_t CancelPipe(K& k, C& c)
{
    Object* o = PipeOf(k, c.r[0]);
    if (!o) return kErrorUnknownPipe;
    const bool send = !o->waiting.empty() && o->waiting.front()->sends;
    const uint32_t count = (uint32_t)o->waiting.size();
    k.CancelPipe(*o);
    if (c.r[1]) k.memory.Write(c.r[1], send ? count : 0);
    if (c.r[2]) k.memory.Write(c.r[2], send ? 0 : count);
    return 0;
}
uint32_t PipeInfo(K& k, C& c)
{
    const Object* o = PipeOf(k, c.r[0]);
    if (!o) return kErrorUnknownPipe;
    const uint32_t count = (uint32_t)o->waiting.size();
    const bool send = count && o->waiting.front()->sends;
    return Tell(k, c.r[1], o->id, o->name, {o->attributes, (uint32_t)o->most, (uint32_t)o->most - (uint32_t)o->bytes.size(), send ? count : 0, send ? 0 : count});
}

// ---- callbacks ----
uint32_t CreateCallback(K& k, C& c)
{
    if (!k.memory.Has(c.r[2] & ~1u, 2)) return kErrorIllegalAddress;
    return (uint32_t)k.NewCallback(k.memory.Text(c.r[0], 31), c.r[2], c.r[3]);
}
uint32_t DeleteCallback(K& k, C& c)
{
    if (!k.FindCallback((int)c.r[0])) return kErrorUnknownCallback;
    k.DeleteCallback((int)c.r[0]);
    k.Sys().powerCallbacks.erase((int)c.r[0]);
    return 0;
}
uint32_t NotifyCallback(K& k, C& c)
{
    K::Callback* b = k.FindCallback((int)c.r[0]);
    if (!b) return kErrorUnknownCallback;
    k.Notify(*b, (int)c.r[1]);
    return 0;
}
uint32_t CancelCallback(K& k, C& c)
{
    K::Callback* b = k.FindCallback((int)c.r[0]);
    if (!b) return kErrorUnknownCallback;
    b->count = 0;
    return 0;
}
uint32_t CallbackCount(K& k, C& c)
{
    const K::Callback* b = k.FindCallback((int)c.r[0]);
    return b ? (uint32_t)b->count : kErrorUnknownCallback;
}
uint32_t CallbackInfo(K& k, C& c)
{
    const K::Callback* b = k.FindCallback((int)c.r[0]);
    return b ? Tell(k, c.r[1], b->id, b->name, {(uint32_t)b->thread, b->function, b->common, (uint32_t)b->count, (uint32_t)b->argument}) : kErrorUnknownCallback;
}
// They run when this has come back to the kernel. 1: some did, 0: there was none
uint32_t CheckCallback(K& k, C&) { return !k.Current().pause && k.AnyCallback(k.Current()); }

constexpr VitaNamed kSync[] = {
    {"sceKernelCreateEventFlag", CreateFlag}, {"sceKernelSetEventFlag", SetFlag}, {"sceKernelClearEventFlag", ClearFlag}, {"sceKernelWaitEventFlag", WaitFlag<false>},
    {"sceKernelPollEventFlag", WaitFlag<true>}, {"sceKernelDeleteEventFlag", DeleteFlag}, {"sceKernelGetEventFlagInfo", FlagInfo},
    {"sceKernelCreateCond", CreateCondition}, {"sceKernelDeleteCond", DeleteCondition}, {"sceKernelWaitCond", WaitCondition}, {"sceKernelSignalCond", SignalCondition<false>},
    {"sceKernelSignalCondAll", SignalCondition<true>}, {"sceKernelSignalCondTo", SignalConditionTo},
    {"sceKernelCreateLwCond", CreateLight}, {"sceKernelDeleteLwCond", DeleteLight}, {"sceKernelWaitLwCond", WaitLight}, {"sceKernelSignalLwCond", SignalLight<false>},
    {"sceKernelSignalLwCondAll", SignalLight<true>}, {"sceKernelSignalLwCondTo", SignalLightTo},
    {"sceKernelCreateMsgPipe", CreatePipe}, {"sceKernelDeleteMsgPipe", DeletePipe}, {"sceKernelSendMsgPipe", Transfer<true, false>}, {"sceKernelTrySendMsgPipe", Transfer<true, true>},
    {"sceKernelReceiveMsgPipe", Transfer<false, false>}, {"sceKernelTryReceiveMsgPipe", Transfer<false, true>}, {"sceKernelCancelMsgPipe", CancelPipe}, {"sceKernelGetMsgPipeInfo", PipeInfo},
    {"sceKernelCreateCallback", CreateCallback}, {"sceKernelDeleteCallback", DeleteCallback}, {"sceKernelNotifyCallback", NotifyCallback}, {"sceKernelCancelCallback", CancelCallback},
    {"sceKernelGetCallbackCount", CallbackCount}, {"sceKernelGetCallbackInfo", CallbackInfo}, {"sceKernelCheckCallback", CheckCallback},
};
}   // namespace

std::span<const VitaNamed> VitaSync() { return kSync; }
}   // namespace vita
