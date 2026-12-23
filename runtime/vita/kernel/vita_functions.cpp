// SPDX-License-Identifier: GPL-3.0-or-later
// The system functions a recompiled Vita program can call so far, by name. Written from VitaSDK's public headers and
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

constexpr uint32_t kNoFile = 0x80010002, kBadFile = 0x80010009, kNoAccess = 0x8001000D, kBadArgument = 0x80010016;    // 0x80010000 + errno
constexpr uint32_t kUnixTime = 1766000000;      // the clock begins here: the same in every run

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
        int longs = 0;
        for (i++; i < format.size() && std::strchr("-+ #0123456789.*hlzjt", format[i]); i++)
        {
            if (format[i] == '*') spec += std::to_string((int)Arg(k, c, next++));
            else if (format[i] == 'l') longs++;
            else if (format[i] == 'j') longs = 2;
            else if (!std::strchr("hzt", format[i])) spec += format[i];
        }
        if (i >= format.size()) break;
        const char kind = format[i];
        char text[512];
        if (kind == '%') { out += '%'; continue; }
        if (spec.size() > 24) return out;       // (no width a real program asks for)
        if (std::strchr("diuxXoc", kind) && longs < 2) std::snprintf(text, sizeof text, (spec + kind).c_str(), Arg(k, c, next++));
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
        else continue;
        out += text;
    }
    return out;
}

// ---- the program and its threads ----
uint32_t ExitProcess(K& k, C& c) { k.ExitProcess((int)c.r[0]); return 0; }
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
uint32_t ThreadInfo(K& k, C& c)
{
    const Thread* t = k.FindThread((int)c.r[0]);
    if (!t) return kErrorUnknownThread;
    // SceKernelThreadInfo's first fields: size, process, name[32], attributes, status, entry, stack, its size, priorities, cores
    uint8_t* to = (uint8_t*)k.memory.At(c.r[1], 124);
    if (!to) return kErrorIllegalAddress;
    std::memset(to + 4, 0, 120);
    const uint32_t status = t->state == Thread::Running ? 1 : t->state == Thread::Ready ? 2 : t->state == Thread::Waiting ? 4 : 16;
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
    if (count) o.owner = &k.Current(), o.count = count;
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
    const auto it = k.lightMutexes.find(work);
    return it == k.lightMutexes.end() ? nullptr : k.FindObject(it->second, Object::LightMutex);
}
uint32_t CreateLight(K& k, C& c)
{
    const int count = (int)c.r[3];
    if (!k.memory.Has(c.r[0], 32)) return kErrorIllegalAddress;
    if (count < 0 || (count > 1 && !(c.r[2] & 2))) return kErrorIllegalCount;
    Object& o = k.NewObject(Object::LightMutex, k.memory.Text(c.r[1], 31), c.r[2]);
    if (count) o.owner = &k.Current(), o.count = count;
    k.lightMutexes[c.r[0]] = o.id;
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
    k.lightMutexes.erase(c.r[0]);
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

// ---- files ----
// "ux0:data/x" -> a file below the player's folder for it. "" for a path that would leave that folder, or a device there is no folder for
std::string HostPath(K& k, const std::string& path)
{
    const size_t colon = path.find(':');
    const std::string device = colon == std::string::npos ? "" : path.substr(0, colon);
    const std::string& root = device == "app0" ? k.Sys().gameFolder : k.Sys().dataFolder;
    if (device.empty() || root.empty() || device.find_first_not_of("abcdefghijklmnopqrstuvwxyz0123456789") != std::string::npos) return "";
    std::string out = device == "app0" ? root : root + "/" + device, part;
    for (const char ch : path.substr(colon + 1) + "/")
    {
        if ((unsigned char)ch < 32 || std::strchr("\\:*?\"<>|", ch)) return "";
        if (ch != '/') { part += ch; continue; }
        if (!part.empty() && part.back() == '.' && part != ".") return "";      // "..", and names Windows would shorten
        if (!part.empty() && part != ".") out += "/" + part;
        part.clear();
    }
    return out;
}
uint32_t Open(K& k, C& c)
{
    const std::string path = k.memory.Text(c.r[0], 1024);
    const uint32_t flags = c.r[1];
    auto& sys = k.Sys();
    if (path.rfind("tty", 0) == 0)
    {
        sys.files[sys.nextFile] = {nullptr, true, false};
        return (uint32_t)sys.nextFile++;
    }
    const std::string host = HostPath(k, path);
    if (host.empty()) return kNoFile;
    const bool write = flags & 2;
    if (write && path.rfind("app0:", 0) == 0) return kNoAccess;             // the game's own files stay as they are
    FILE* f = flags & 0x400 && write ? nullptr : std::fopen(host.c_str(), write ? "r+b" : "rb");
    if (!f && write && flags & 0x600)
    {
        if (!(flags & 0x200))                                               // (emptied, but only if it is there)
        {
            f = std::fopen(host.c_str(), "rb");
            if (!f) return kNoFile;
            std::fclose(f);
        }
        f = std::fopen(host.c_str(), "w+b");
    }
    if (!f) return kNoFile;
    sys.files[sys.nextFile] = {f, false, (flags & 0x100) != 0};
    return (uint32_t)sys.nextFile++;
}
K::System::File* FileOf(K& k, uint32_t id)
{
    const auto it = k.Sys().files.find((int)id);
    return it == k.Sys().files.end() ? nullptr : &it->second;
}
uint32_t Close(K& k, C& c)
{
    auto* f = FileOf(k, c.r[0]);
    if (!f) return kBadFile;
    if (f->host) std::fclose(f->host);
    k.Sys().files.erase((int)c.r[0]);
    return 0;
}
uint32_t Write(K& k, C& c)
{
    const uint32_t size = c.r[2];
    const void* from = size ? k.memory.At(c.r[1], size) : "";
    if (!from) return kErrorIllegalAddress;
    auto* f = FileOf(k, c.r[0]);
    if (c.r[0] == 1 || c.r[0] == 2 || (f && f->console))
    {
        k.Sys().Say(std::string((const char*)from, size));
        return size;
    }
    if (!f) return kBadFile;
    std::fseek(f->host, 0, f->append ? SEEK_END : SEEK_CUR);        // (C wants a seek between reading and writing)
    return (uint32_t)std::fwrite(from, 1, size, f->host);
}
uint32_t Read(K& k, C& c)
{
    const uint32_t size = c.r[2];
    if (!size) return 0;
    void* to = k.memory.At(c.r[1], size);
    if (!to) return kErrorIllegalAddress;
    auto* f = FileOf(k, c.r[0]);
    if (!f && c.r[0] > 2) return kBadFile;
    if (!f || !f->host) return 0;
    std::fseek(f->host, 0, SEEK_CUR);
    return (uint32_t)std::fread(to, 1, size, f->host);
}
int64_t Seek(K& k, uint32_t id, int64_t to, uint32_t from)
{
    auto* f = FileOf(k, id);
    if (!f || !f->host) return (int64_t)(int32_t)kBadFile;
    if (from > 2 || std::fseek(f->host, (long)to, from == 0 ? SEEK_SET : from == 1 ? SEEK_CUR : SEEK_END)) return (int64_t)(int32_t)kBadArgument;
    return std::ftell(f->host);
}
uint32_t Seek64(K& k, C& c)
{
    const int64_t at = Seek(k, c.r[0], (int64_t)((uint64_t)c.r[3] << 32 | c.r[2]), Arg(k, c, 4));
    c.r[1] = (uint32_t)((uint64_t)at >> 32);
    return (uint32_t)at;
}
uint32_t Seek32(K& k, C& c) { return (uint32_t)Seek(k, c.r[0], (int32_t)c.r[1], c.r[2]); }
uint32_t Remove(K& k, C& c)
{
    const std::string path = k.memory.Text(c.r[0], 1024), host = HostPath(k, path);
    if (path.rfind("app0:", 0) == 0) return kNoAccess;
    return !host.empty() && !std::remove(host.c_str()) ? 0 : kNoFile;
}
uint32_t FileState(K& k, uint32_t to, FILE* f)
{
    uint8_t* s = (uint8_t*)k.memory.At(to, 88);
    if (!s) return kErrorIllegalAddress;
    std::memset(s, 0, 88);
    const uint32_t mode = f ? 0x21B6 : 0x4000 | 0x1B6;          // a file that may be read and written, or a device
    int64_t size = 0;
    if (f)
    {
        const long at = std::ftell(f);
        std::fseek(f, 0, SEEK_END);
        size = std::ftell(f);
        std::fseek(f, at, SEEK_SET);
    }
    std::memcpy(s, &mode, 4);
    std::memcpy(s + 8, &size, 8);
    return 0;
}
uint32_t State(K& k, C& c)
{
    const std::string host = HostPath(k, k.memory.Text(c.r[0], 1024));
    FILE* f = host.empty() ? nullptr : std::fopen(host.c_str(), "rb");
    if (!f) return kNoFile;
    const uint32_t result = FileState(k, c.r[1], f);
    std::fclose(f);
    return result;
}
uint32_t StateByFile(K& k, C& c)
{
    auto* f = FileOf(k, c.r[0]);
    if (!f && c.r[0] > 2) return kBadFile;
    return FileState(k, c.r[1], f ? f->host : nullptr);
}
uint32_t Sync(K& k, C& c)
{
    auto* f = FileOf(k, c.r[0]);
    if (!f) return kBadFile;
    if (f->host) std::fflush(f->host);
    return 0;
}
uint32_t Stdin(K&, C&) { return 0; }
uint32_t Stdout(K&, C&) { return 1; }
uint32_t Stderr(K&, C&) { return 2; }

// ---- time ----
uint32_t ProcessTimeLow(K& k, C&) { return (uint32_t)k.Now(); }
uint32_t ProcessTimeWide(K& k, C& c)
{
    c.r[1] = (uint32_t)(k.Now() >> 32);
    return (uint32_t)k.Now();
}
uint32_t TimeOfDay(K& k, C& c)
{
    if (c.r[0] && !(k.memory.Write(c.r[0], kUnixTime + (uint32_t)(k.Now() / 1000000)) && k.memory.Write(c.r[0] + 4, (uint32_t)(k.Now() % 1000000)))) return kErrorIllegalAddress;
    return 0;
}

// ---- picture and buttons ----
uint32_t SetFrameBuffer(K& k, C& c)
{
    auto& p = k.Sys().picture;
    p = {};
    if (c.r[0])
    {
        uint32_t v[6];      // SceDisplayFrameBuf: its size, base, pitch, format, width, height
        const void* from = k.memory.At(c.r[0], sizeof v);
        if (!from) return kErrorIllegalAddress;
        std::memcpy(v, from, sizeof v);
        if (v[1])
        {
            if (v[4] > 960 || v[5] > 544 || v[2] < v[4] || v[2] > 0x1000 || !v[5] || !k.memory.Has(v[1], 4 * v[2] * v[5])) return kErrorInvalidArgument;
            p = {v[1], v[2], v[3], v[4], v[5]};
        }
    }
    if (k.Sys().show) k.Sys().show(p);
    return 0;
}

struct Named { std::string_view name; uint32_t (*function)(K&, C&); };
constexpr Named kFunctions[] = {
    {"sceKernelExitProcess", ExitProcess}, {"sceClibPrintf", ClibPrintf}, {"sceClibStrnlen", ClibStrnlen},
    {"sceKernelCreateThread", CreateThread}, {"sceKernelStartThread", StartThread}, {"sceKernelExitThread", ExitThread},
    {"sceKernelExitDeleteThread", ExitDeleteThread}, {"sceKernelDeleteThread", DeleteThread}, {"sceKernelWaitThreadEnd", WaitThreadEnd},
    {"sceKernelDelayThread", DelayThread}, {"sceKernelDelayThreadCB", DelayThread}, {"sceKernelGetThreadId", ThreadId},
    {"sceKernelGetProcessId", ProcessId}, {"sceKernelChangeThreadPriority", ChangePriority}, {"sceKernelGetThreadCurrentPriority", CurrentPriority},
    {"sceKernelGetThreadInfo", ThreadInfo}, {"sceKernelGetTLSAddr", TlsAddress}, {"sceKernelGetThreadTLSAddr", ThreadTlsAddress},
    {"sceKernelCreateMutex", CreateMutex}, {"sceKernelLockMutex", LockMutex<false>}, {"sceKernelTryLockMutex", LockMutex<true>},
    {"sceKernelUnlockMutex", UnlockMutex}, {"sceKernelDeleteMutex", DeleteMutex},
    {"sceKernelCreateLwMutex", CreateLight}, {"sceKernelLockLwMutex", LockLight<false>}, {"sceKernelTryLockLwMutex", LockLight<true>},
    {"sceKernelUnlockLwMutex", UnlockLight}, {"sceKernelDeleteLwMutex", DeleteLight},
    {"sceKernelCreateSema", CreateSemaphore}, {"sceKernelWaitSema", WaitSemaphore<false>}, {"sceKernelPollSema", WaitSemaphore<true>},
    {"sceKernelSignalSema", SignalSemaphore}, {"sceKernelDeleteSema", DeleteSemaphore},
    {"sceKernelAllocMemBlock", AllocBlock}, {"sceKernelGetMemBlockBase", BlockBase}, {"sceKernelFreeMemBlock", FreeBlock}, {"sceKernelFindMemBlockByAddr", FindBlock},
    {"sceIoOpen", Open}, {"sceIoClose", Close}, {"sceIoWrite", Write}, {"sceIoRead", Read}, {"sceIoLseek", Seek64}, {"sceIoLseek32", Seek32},
    {"sceIoRemove", Remove}, {"sceIoGetstat", State}, {"sceIoGetstatByFd", StateByFile}, {"sceIoSyncByFd", Sync},
    {"sceKernelGetStdin", Stdin}, {"sceKernelGetStdout", Stdout}, {"sceKernelGetStderr", Stderr},
    {"sceKernelGetProcessTimeLow", ProcessTimeLow}, {"sceKernelGetProcessTimeWide", ProcessTimeWide}, {"sceKernelGetSystemTimeWide", ProcessTimeWide}, {"sceKernelLibcGettimeofday", TimeOfDay},
    {"sceDisplaySetFrameBuf", SetFrameBuffer}, {"_sceDisplaySetFrameBuf", SetFrameBuffer},
};
}   // namespace

VitaKernel::Function VitaKernel::FindFunction(const char* name)
{
    for (const Named& f : kFunctions)
        if (f.name == name) return f.function;
    return nullptr;
}
}   // namespace vita
