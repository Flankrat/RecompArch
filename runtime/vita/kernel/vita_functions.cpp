// SPDX-License-Identifier: GPL-3.0-or-later
// The system functions a recompiled Vita program can call so far, by name (files: vita_files.cpp; the picture's beat, input and sound: vita_devices.cpp; event flags, condition variables and callbacks: vita_sync.cpp; date and power: vita_clock.cpp; graphics: vita_gxm.cpp, vita_gxm_drawing.cpp). Written from VitaSDK's public headers and
// from what its samples and its C library expect. A function that isn't here says so once in the console's text and returns an error.
#include <algorithm>
#include <cstring>
#include <string_view>

#include "vita_system.h"

namespace vita
{
namespace
{
using K = VitaKernel;
using C = VitaCpu;
using Object = K::Object;
using Thread = K::Thread;

// Arguments: r0 to r3, then the stack
uint32_t Arg(K& k, const C& c, int n) { return n < 4 ? c.r[n] : k.memory.Read<uint32_t>(c.r[13] + 4 * (uint32_t)(n - 4)); }

// printf's text with the program's arguments, from argument `next` on
std::string Format(K& k, const C& c, const std::string& format, int next)
{
    std::string out;
    const auto wide = [&] { next = (next + 1) & ~1; const uint64_t low = Arg(k, c, next), high = Arg(k, c, next + 1); next += 2; return high << 32 | low; };
    for (size_t i = 0; i < format.size(); i++)
    {
        if (format[i] != '%') { out += format[i]; continue; }
        std::string spec = "%";
        int longs = 0, shorts = 0;
        for (i++; i < format.size() && std::strchr("-+ #0123456789.*hlzjt", format[i]); i++)
        {
            if (format[i] == '*')
            {
                const int n = (int)Arg(k, c, next++);
                if (n >= 0 || spec.back() != '.') spec += std::to_string(n);
                else spec.pop_back();                   // (a negative precision is none)
            }
            else if (format[i] == 'l') longs++;
            else if (format[i] == 'h') shorts++;
            else if (format[i] == 'j') longs = 2;
            else if (!std::strchr("zt", format[i])) spec += format[i];
        }
        if (i >= format.size()) break;
        const char kind = format[i];
        char text[512] = "";
        if (kind == '%') { out += '%'; continue; }
        if (spec.size() > 24) return out;
        for (size_t at = 1, number = 0; at < spec.size(); at++)     // no width and no precision over 511: that is all there is room for
        {
            number = spec[at] >= '0' && spec[at] <= '9' ? number * 10 + (size_t)(spec[at] - '0') : 0;
            if (number > 511) return out;
        }
        if (std::strchr("diuxXoc", kind) && longs < 2)
        {
            uint32_t v = Arg(k, c, next++);
            const bool sign = kind == 'd' || kind == 'i';
            if (shorts && kind != 'c') v = shorts == 1 ? sign ? (uint32_t)(int16_t)v : (uint16_t)v : sign ? (uint32_t)(int8_t)v : (uint8_t)v;
            std::snprintf(text, sizeof text, (spec + kind).c_str(), v);
        }
        else if (std::strchr("diuxXo", kind)) std::snprintf(text, sizeof text, (spec + "ll" + kind).c_str(), (unsigned long long)wide());
        else if (std::strchr("fFeEgGaA", kind))
        {
            const uint64_t bits = wide();
            double v;
            std::memcpy(&v, &bits, sizeof v);
            std::snprintf(text, sizeof text, (spec + kind).c_str(), v);
        }
        else if (kind == 'p') std::snprintf(text, sizeof text, "0x%x", Arg(k, c, next++));
        else if (kind == 's')
        {
            const uint32_t at = Arg(k, c, next++);
            std::snprintf(text, sizeof text, (spec + 's').c_str(), at ? k.memory.Text(at, 500).c_str() : "(null)");
        }
        else
        {
            if (kind == 'n') next++;                    // (where it wants the length: not written, as most C libraries refuse it now)
            continue;
        }
        out += text;
    }
    return out;
}

// ---- the program and its threads ----
uint32_t ExitProcess(K& k, C& c) { k.ExitProcess((int)c.r[0]); return 0; }
uint32_t NothingToDo(K&, C&) { return 0; }
uint32_t CopyBytes(K& k, C& c)
{
    const void* from = k.memory.At(c.r[1], c.r[2]);
    void* to = k.memory.At(c.r[0], c.r[2]);
    if (c.r[2] && from && to) std::memmove(to, from, c.r[2]);
    return c.r[0];
}
uint32_t FillBytes(K& k, C& c)
{
    if (void* const to = c.r[2] ? k.memory.At(c.r[0], c.r[2]) : nullptr) std::memset(to, (int)(c.r[1] & 0xFF), c.r[2]);
    return c.r[0];
}
uint32_t CompareBytes(K& k, C& c)
{
    const void *a = k.memory.At(c.r[0], c.r[2]), *b = k.memory.At(c.r[1], c.r[2]);
    return c.r[2] && a && b ? (uint32_t)std::memcmp(a, b, c.r[2]) : 0;
}
// Numbers by chance (splitmix64, Sebastiano Vigna, public domain): the same in every run unless the host puts another beginning into System::random
uint32_t RandomNumber(K& k, C& c)
{
    const uint32_t size = c.r[1];
    uint8_t* const to = (uint8_t*)k.memory.At(c.r[0], size);
    if (size > 64) return kErrorInvalidArgument;            // (gxm.h's neighbour rng.h: at most 64 bytes)
    if (!to) return kErrorIllegalAddress;
    for (uint32_t i = 0; i < size; i += 8)
    {
        uint64_t z = k.Sys().random += 0x9E3779B97F4A7C15ull;
        z = (z ^ z >> 30) * 0xBF58476D1CE4E5B9ull, z = (z ^ z >> 27) * 0x94D049BB133111EBull, z ^= z >> 31;
        std::memcpy(to + i, &z, std::min(size - i, 8u));
    }
    return 0;
}
uint32_t ClibPrintf(K& k, C& c)
{
    const std::string text = Format(k, c, k.memory.Text(c.r[0]), 1);
    k.Sys().Say(text);
    return (uint32_t)text.size();
}
uint32_t ClibStrnlen(K& k, C& c) { return (uint32_t)k.memory.Text(c.r[0], c.r[1]).size(); }
uint32_t CreateThread(K& k, C& c) { return (uint32_t)k.NewThread(k.memory.Text(c.r[0], 31), c.r[1], (int)c.r[2], c.r[3], Arg(k, c, 5) >> 16); }
uint32_t StartThread(K& k, C& c)
{
    Thread* t = k.FindThread((int)c.r[0]);
    return t ? k.StartThread(*t, c.r[1], c.r[2]) : kErrorUnknownThread;
}
uint32_t ExitThread(K& k, C& c) { k.ExitThread((int)c.r[0], false); return 0; }
uint32_t ExitDeleteThread(K& k, C& c) { k.ExitThread((int)c.r[0], true); return 0; }
uint32_t DeleteThread(K& k, C& c)
{
    Thread* t = k.FindThread((int)c.r[0]);
    return t ? k.DeleteThread(*t) : kErrorUnknownThread;
}
uint32_t WaitThreadEnd(K& k, C& c)
{
    Thread* t = k.FindThread((int)c.r[0]);
    return t ? k.WaitThreadEnd(*t, c.r[1], c.r[2]) : kErrorUnknownThread;
}
uint32_t DelayThread(K& k, C& c) { k.Delay(c.r[0]); return 0; }
uint32_t ThreadId(K& k, C&) { return (uint32_t)k.Current().id; }
uint32_t ProcessId(K&, C&) { return 0x10005; }
uint32_t ChangePriority(K& k, C& c)
{
    Thread* t = k.FindThread((int)c.r[0]);
    return t ? k.SetPriority(*t, (int)c.r[1]) : kErrorUnknownThread;
}
uint32_t CurrentPriority(K& k, C&) { return (uint32_t)k.Current().priority; }
// Which cores a thread may run on, a bit for each from bit 16 on (0: any)
uint32_t ChangeCores(K& k, C& c)
{
    Thread* const t = k.FindThread((int)c.r[0]);
    if (!t) return kErrorUnknownThread;
    if (c.r[1] & ~0x70000u) return kErrorInvalidArgument;
    const uint32_t before = t->cores << 16;
    k.SetCores(*t, c.r[1] ? c.r[1] >> 16 : 7);
    return before;
}
uint32_t CoresOf(K& k, C& c)
{
    const Thread* const t = k.FindThread((int)c.r[0]);
    return t ? t->cores << 16 : (uint32_t)kErrorUnknownThread;
}
uint32_t ThreadInfo(K& k, C& c)
{
    const Thread* t = k.FindThread((int)c.r[0]);
    if (!t) return kErrorUnknownThread;
    // SceKernelThreadInfo's first fields: size, process, name[32], attributes, status, entry, stack, its size, priorities, cores
    uint8_t* to = (uint8_t*)k.memory.At(c.r[1], 124);
    if (!to) return kErrorIllegalAddress;
    std::memset(to + 4, 0, 120);
    const uint32_t status = t->state == Thread::Running ? 1 : t->state == Thread::Ready ? 2 : t->state == Thread::Waiting ? 8 : 16;
    const uint32_t values[] = {0, status, t->entry, t->stack, t->stackSize, (uint32_t)t->firstPriority, (uint32_t)t->priority, t->cores << 16, t->cores << 16};
    std::memcpy(to + 8, t->name.c_str(), std::min<size_t>(t->name.size(), 31));
    std::memcpy(to + 40, values, sizeof values);
    return 0;
}
uint32_t TlsAddress(K& k, C& c) { return c.r[0] < 0x400 ? k.Current().tls + 4 * c.r[0] : 0; }
uint32_t ThreadTlsAddress(K& k, C& c)
{
    const Thread* t = k.FindThread((int)c.r[0]);
    return t && c.r[1] < 0x400 ? t->tls + 4 * c.r[1] : 0;
}

// ---- locks ----
Object* Of(K& k, uint32_t id, Object::Kind kind) { return k.FindObject((int)id, kind); }
uint32_t CreateMutex(K& k, C& c)
{
    const int count = (int)c.r[2];
    if (count < 0 || (count > 1 && !(c.r[1] & 2))) return kErrorIllegalCount;
    Object& o = k.NewObject(Object::Mutex, k.memory.Text(c.r[0], 31), c.r[1]);
    if (count) o.owner = k.Current().id, o.count = count;
    return (uint32_t)o.id;
}
template <bool Try> uint32_t LockMutex(K& k, C& c)
{
    Object* o = Of(k, c.r[0], Object::Mutex);
    return o ? k.Lock(*o, (int)c.r[1], Try ? 0 : c.r[2], Try) : kErrorUnknownMutex;
}
uint32_t UnlockMutex(K& k, C& c)
{
    Object* o = Of(k, c.r[0], Object::Mutex);
    return o ? k.Unlock(*o, (int)c.r[1]) : kErrorUnknownMutex;
}
uint32_t DeleteMutex(K& k, C& c)
{
    Object* o = Of(k, c.r[0], Object::Mutex);
    return o ? k.DeleteObject(*o) : kErrorUnknownMutex;
}
Object* Light(K& k, uint32_t work)
{
    const auto it = k.lightObjects.find(work);
    return it == k.lightObjects.end() ? nullptr : k.FindObject(it->second, Object::LightMutex);
}
uint32_t CreateLight(K& k, C& c)
{
    const int count = (int)c.r[3];
    if (!k.memory.Has(c.r[0], 32)) return kErrorIllegalAddress;
    if (count < 0 || (count > 1 && !(c.r[2] & 2))) return kErrorIllegalCount;
    Object& o = k.NewObject(Object::LightMutex, k.memory.Text(c.r[1], 31), c.r[2]);
    if (count) o.owner = k.Current().id, o.count = count;
    k.lightObjects[c.r[0]] = o.id;
    return 0;
}
template <bool Try> uint32_t LockLight(K& k, C& c)
{
    Object* o = Light(k, c.r[0]);
    return o ? k.Lock(*o, (int)c.r[1], Try ? 0 : c.r[2], Try) : kErrorUnknownLightMutex;
}
uint32_t UnlockLight(K& k, C& c)
{
    Object* o = Light(k, c.r[0]);
    return o ? k.Unlock(*o, (int)c.r[1]) : kErrorUnknownLightMutex;
}
uint32_t DeleteLight(K& k, C& c)
{
    Object* o = Light(k, c.r[0]);
    if (!o) return kErrorUnknownLightMutex;
    k.lightObjects.erase(c.r[0]);
    return k.DeleteObject(*o);
}
uint32_t CreateSemaphore(K& k, C& c)
{
    const int count = (int)c.r[2], most = (int)c.r[3];
    if (most <= 0 || count < 0 || count > most) return kErrorIllegalCount;
    Object& o = k.NewObject(Object::Semaphore, k.memory.Text(c.r[0], 31), c.r[1]);
    o.count = count;
    o.most = most;
    return (uint32_t)o.id;
}
template <bool Try> uint32_t WaitSemaphore(K& k, C& c)
{
    Object* o = Of(k, c.r[0], Object::Semaphore);
    return o ? k.WaitSemaphore(*o, (int)c.r[1], Try ? 0 : c.r[2], Try) : kErrorUnknownSemaphore;
}
uint32_t SignalSemaphore(K& k, C& c)
{
    Object* o = Of(k, c.r[0], Object::Semaphore);
    return o ? k.Signal(*o, (int)c.r[1]) : kErrorUnknownSemaphore;
}
uint32_t DeleteSemaphore(K& k, C& c)
{
    Object* o = Of(k, c.r[0], Object::Semaphore);
    return o ? k.DeleteObject(*o) : kErrorUnknownSemaphore;
}

// ---- memory ----
uint32_t AllocBlock(K& k, C& c)
{
    const bool picture = c.r[1] >> 20 == 0x094;         // the graphics memory's kinds
    const uint32_t size = c.r[2];
    if (!size || size & 0xFFF) return kErrorIllegalSize;
    uint32_t align = picture ? 0x40000 : 0x1000;
    if (const uint32_t more = c.r[3]; more && k.memory.Read<uint32_t>(more + 4) & 4)     // an alignment is asked for
    {
        const uint32_t asked = k.memory.Read<uint32_t>(more + 8);
        if (asked & asked - 1) return kErrorInvalidArgument;
        align = std::max(align, asked);
    }
    const uint32_t at = picture ? k.memory.Find(0x60000000, 0x68000000, size, align) : k.memory.Find(0x90000000, 0xB0000000, size, align);
    if (!at || !k.memory.Give(at, size)) return kErrorNoMemory;
    auto& sys = k.Sys();
    const int id = sys.nextId;
    sys.nextId += 2;
    sys.blocks[id] = {k.memory.Text(c.r[0], 31), at, size};
    return (uint32_t)id;
}
uint32_t BlockBase(K& k, C& c)
{
    const auto it = k.Sys().blocks.find((int)c.r[0]);
    if (it == k.Sys().blocks.end()) return kErrorBlock;
    return k.memory.Write(c.r[1], it->second.base) ? 0 : kErrorIllegalAddress;
}
uint32_t FreeBlock(K& k, C& c)
{
    const auto it = k.Sys().blocks.find((int)c.r[0]);
    if (it == k.Sys().blocks.end()) return kErrorBlock;
    auto& sys = k.Sys();
    if (sys.picture.base - it->second.base < it->second.size)       // what is shown goes with it
    {
        if (sys.gone) sys.gone(sys.picture);
        sys.picture = {};
    }
    k.memory.Take(it->second.base, it->second.size);
    k.Sys().blocks.erase(it);
    return 0;
}
uint32_t FindBlock(K& k, C& c)
{
    for (const auto& [id, b] : k.Sys().blocks)
        if (c.r[0] - b.base < b.size) return (uint32_t)id;
    return kErrorBlock;
}

// ---- time ----
uint32_t ProcessTimeLow(K& k, C&) { return (uint32_t)k.Now(); }
uint32_t ProcessTimeWide(K& k, C& c)
{
    c.r[1] = (uint32_t)(k.Now() >> 32);
    return (uint32_t)k.Now();
}
uint32_t TimeOfDay(K& k, C& c)
{
    const uint64_t now = k.Sys().UnixTime(k);
    if (c.r[0] && !(k.memory.Write(c.r[0], (uint32_t)(now / 1000000)) && k.memory.Write(c.r[0] + 4, (uint32_t)(now % 1000000)))) return kErrorIllegalAddress;
    return 0;
}

// ---- picture ----
uint32_t SetFrameBuffer(K& k, C& c)
{
    auto& p = k.Sys().picture;
    K::System::Picture next;
    if (c.r[0])
    {
        uint32_t v[6];      // SceDisplayFrameBuf: its size, base, pitch, format, width, height
        const void* from = k.memory.At(c.r[0], sizeof v);
        if (!from) return kErrorIllegalAddress;
        std::memcpy(v, from, sizeof v);
        if (v[1])
        {
            if (v[4] > 960 || v[5] > 544 || v[2] < v[4] || v[2] > 0x1000 || !v[5] || !k.memory.Has(v[1], 4 * v[2] * v[5])) return kErrorInvalidArgument;
            next = {v[1], v[2], v[3], v[4], v[5]};
        }
    }
    if (p.base && p.base != next.base && k.Sys().gone) k.Sys().gone(p);
    p = next;
    k.Sys().pictureBeat = k.Cycles() / K::kBeat + 1;
    if (k.Sys().show) k.Sys().show(p);
    return 0;
}

uint32_t GetFrameBuffer(K& k, C& c)
{
    const auto& p = k.Sys().picture;
    const uint32_t v[5] = {p.base, p.pitch, p.format, p.width, p.height};
    void* const to = k.memory.At(c.r[0], 24);
    if (!to) return kErrorIllegalAddress;
    std::memcpy((uint8_t*)to + 4, v, sizeof v);
    return 0;
}

constexpr VitaNamed kFunctions[] = {
    {"sceClibMemcpy", CopyBytes}, {"sceClibMemmove", CopyBytes}, {"sceClibMemset", FillBytes}, {"sceClibMemcmp", CompareBytes},
    {"sceKernelGetRandomNumber", RandomNumber}, {"sceDisplayGetFrameBuf", GetFrameBuffer}, {"_sceDisplayGetFrameBuf", GetFrameBuffer},
    {"sceKernelChangeThreadCpuAffinityMask", ChangeCores}, {"sceKernelGetThreadCpuAffinityMask", CoresOf},
    {"sceKernelPowerTick", NothingToDo}, {"sceKernelPowerLock", NothingToDo}, {"sceKernelPowerUnlock", NothingToDo},
    {"sceKernelExitProcess", ExitProcess}, {"sceClibPrintf", ClibPrintf}, {"sceClibStrnlen", ClibStrnlen},
    {"sceKernelCreateThread", CreateThread}, {"sceKernelStartThread", StartThread}, {"sceKernelExitThread", ExitThread},
    {"sceKernelExitDeleteThread", ExitDeleteThread}, {"sceKernelDeleteThread", DeleteThread}, {"sceKernelWaitThreadEnd", WaitThreadEnd},
    {"sceKernelDelayThread", DelayThread}, {"sceKernelGetThreadId", ThreadId},
    {"sceKernelGetProcessId", ProcessId}, {"sceKernelChangeThreadPriority", ChangePriority}, {"sceKernelGetThreadCurrentPriority", CurrentPriority},
    {"sceKernelGetThreadInfo", ThreadInfo}, {"sceKernelGetTLSAddr", TlsAddress}, {"sceKernelGetThreadTLSAddr", ThreadTlsAddress},
    {"sceKernelCreateMutex", CreateMutex}, {"sceKernelLockMutex", LockMutex<false>}, {"sceKernelTryLockMutex", LockMutex<true>},
    {"sceKernelUnlockMutex", UnlockMutex}, {"sceKernelDeleteMutex", DeleteMutex},
    {"sceKernelCreateLwMutex", CreateLight}, {"sceKernelLockLwMutex", LockLight<false>}, {"sceKernelTryLockLwMutex", LockLight<true>},
    {"sceKernelUnlockLwMutex", UnlockLight}, {"sceKernelDeleteLwMutex", DeleteLight},
    {"sceKernelCreateSema", CreateSemaphore}, {"sceKernelWaitSema", WaitSemaphore<false>}, {"sceKernelPollSema", WaitSemaphore<true>},
    {"sceKernelSignalSema", SignalSemaphore}, {"sceKernelDeleteSema", DeleteSemaphore},
    {"sceKernelAllocMemBlock", AllocBlock}, {"sceKernelGetMemBlockBase", BlockBase}, {"sceKernelFreeMemBlock", FreeBlock}, {"sceKernelFindMemBlockByAddr", FindBlock},
    {"sceKernelGetProcessTimeLow", ProcessTimeLow}, {"sceKernelGetProcessTimeWide", ProcessTimeWide}, {"sceKernelGetSystemTimeWide", ProcessTimeWide}, {"sceKernelLibcGettimeofday", TimeOfDay},
    {"sceDisplaySetFrameBuf", SetFrameBuffer}, {"_sceDisplaySetFrameBuf", SetFrameBuffer},
};
}   // namespace

VitaKernel::Function VitaKernel::FindFunction(const char* name)
{
    for (const std::span<const VitaNamed> list : {std::span<const VitaNamed>(kFunctions), VitaFiles(), VitaDevices(), VitaSync(), VitaClock(), VitaMore(), VitaFont(), VitaGxm(), VitaGxmDrawing()})
        for (const VitaNamed& f : list)
            if (f.name == name) return f.function;
    // ...CB: the same function, and the thread's callbacks may run while it waits (VitaKernel::SystemFunction sees to that)
    const std::string_view whole = name;
    return whole.size() > 2 && whole.ends_with("CB") ? FindFunction(std::string(whole.substr(0, whole.size() - 2)).c_str()) : nullptr;
}
}   // namespace vita
