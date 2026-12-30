// SPDX-License-Identifier: GPL-3.0-or-later
// The console's graphics library as a recompiled Vita program calls it, everything around the drawing: vita_gxm.h says how it works.
// Names, numbers and structures: VitaSDK's public headers. Which errors come when, the two workers' order and the places of shader code are
// what Vita3K found out (modules/SceGxm/SceGxm.cpp, 187b09e, GPL-2.0-or-later); the code is ours.
//
// Assumed: how long a scene takes (SceneTime); what it needs is read the moment the graphics processor gets to it; a render target needs 256 KB; only whole blocks
// of our own are where handles point to, so a program that looks into one sees zeros.
#include <algorithm>
#include <cstring>
#include <memory>
#include <utility>
#include <vector>

#include "vita_gxm.h"
#include "vita_system.h"

namespace vita
{
VitaKernel::System::System() : graphics(std::make_unique<VitaGraphics>()) {}
VitaKernel::System::~System() { EndFiles(false); }

// ---- the two workers ----
bool VitaGraphics::Has(uint32_t sync, uint64_t event) const
{
    const auto it = syncs.find(sync);
    return it == syncs.end() || it->second.done >= event;       // (none, or the program has thrown it away: nothing to wait for)
}
void VitaGraphics::Happened(uint32_t sync, uint64_t event)
{
    if (const auto it = syncs.find(sync); it != syncs.end()) it->second.done = std::max(it->second.done, event);
}
// How long the graphics processor works on a scene, in the console's cycles: 2 ns for each pixel of the scene's valid region (half a billion pixels a second),
// a millisecond for a whole screen. A guess on the slow side: no public measurement is known, and specifications give 0.8 to 4 billion pixels a second. What
// is drawn in the scene isn't counted, so an empty one costs as much as a full one: its picture is fetched and stored all the same. That it is something at
// all matters: a program that never waits for the screen (SDL 3 does that unless it is told otherwise) is held back by nothing else. With no time at all it
// made hundreds of pictures between two of the screen's beats, and the PC had to draw every one of them
uint64_t VitaGraphics::SceneTime(const Scene& s) const { return std::max<uint64_t>(s.pixels * 2 * VitaKernel::kCyclesPerUs / 1000, 1); }
// The scenes the graphics processor is through with by now
void VitaGraphics::Finish(VitaKernel& k)
{
    while (!working.empty() && working.front().until <= k.Cycles())
    {
        const Working w = working.front();
        working.pop_front();
        Happened(w.sync, w.mark);
        for (const Notification& n : {w.vertex, w.fragment})
            if (n.address) k.memory.Write(n.address, n.value);
        // Those who wait for this scene's notification are asked now, before the next scene may write another value to the same word
        if (w.vertex.address || w.fragment.address)
            if (VitaKernel::Object* const o = k.FindObject(moment, VitaKernel::Object::Moment)) k.Look(*o);
    }
}
void VitaGraphics::Go(VitaKernel& k)
{
    for (uint64_t before = ~0ull; before != picturesGiven;)      // again when a thread that waited for a place in the display queue got one
    {
        before = picturesGiven;
        while (!scenes.empty() && Has(scenes.front().sync, scenes.front().after))
        {
            const Scene s = std::move(scenes.front());
            scenes.pop_front();
            if (draw) draw(s);
            scenesDrawn++;
            // (its picture is there at once, which no program can count on; that it is done is told when its time is over, one scene after the other)
            busyUntil = std::max(busyUntil, k.Cycles()) + SceneTime(s);
            working.push_back({s.sync, s.mark, busyUntil, s.vertex, s.fragment});
        }
        if (!showing && !queue.empty() && Has(queue.front().before, queue.front().beforeAt) && Has(queue.front().next, queue.front().nextAt))
            if (VitaKernel::Thread* const t = k.FindThread(thread); t && !k.StartThread(*t, 0, 0))
            {
                showing = true;
                t->registers.r[0] = queue.front().data;
            }
        if (VitaKernel::Object* const o = k.FindObject(moment, VitaKernel::Object::Moment)) k.Look(*o);
    }
    GiveBack();
    if (!working.empty())
        k.At(working.front().until, [&k]
        {
            VitaGraphics& g = *k.Sys().graphics;
            g.Finish(k);
            g.Go(k);
        });
}
bool VitaGraphics::Named(uint32_t sync) const
{
    if (held.count(sync)) return true;
    for (const Working& w : working)
        if (w.sync == sync) return true;
    for (const Scene& s : scenes)
        if (s.sync == sync) return true;
    for (const auto& [at, c] : contexts)
        if (c.inScene && c.scene.sync == sync) return true;
    for (const Shown& s : queue)
        if (s.before == sync || s.next == sync) return true;
    return false;
}
void VitaGraphics::GiveBack()
{
    for (auto it = released.begin(); it != released.end();)
        if (Named(it->first)) ++it;
        else freeHandles[it->first] = 0, it = released.erase(it);
}

uint32_t VitaGraphics::NewHandle()
{
    if (!freeHandles.empty())
    {
        const uint32_t h = freeHandles.begin()->first;
        freeHandles.erase(freeHandles.begin());
        return h;
    }
    if (nextHandle + 16 > driver + kDriver) return 0;
    return std::exchange(nextHandle, nextHandle + 16);
}

namespace
{
using K = VitaKernel;
using C = VitaCpu;
using G = VitaGraphics;

enum : uint32_t
{
    kOff = 0x805B0000, kOnAlready = 0x805B0001, kNoMemory = 0x805B0002, kValue = 0x805B0003, kPointer = 0x805B0004,
    kNoScene = 0x805B0006, kInScene = 0x805B0007, kDriverError = 0x805B0017,
};
constexpr uint32_t kBank = 0x800000, kBanks = 4, kFirstFragmentBank = 4;        // shader code: four banks of 8 MB each for vertex and fragment programs

G& Of(K& k) { return *k.Sys().graphics; }
uint32_t Arg(K& k, const C& c, int n) { return n < 4 ? c.r[n] : k.memory.Read<uint32_t>(c.r[13] + 4 * (uint32_t)(n - 4)); }
template <size_t N> bool ReadWords(K& k, uint32_t from, uint32_t (&to)[N])
{
    const void* at = from ? k.memory.At(from, sizeof to) : nullptr;
    if (at) std::memcpy(to, at, sizeof to);
    return at;
}

// ---- beginning and end ----
uint32_t Initialize(K& k, C& c)
{
    G& g = Of(k);
    uint32_t p[5];              // flags, most pictures waiting, function, size of its data, parameter buffer
    if (g.on) return kOnAlready;
    if (!ReadWords(k, c.r[0], p)) return kPointer;
    if ((p[0] && p[0] != 0x10000 && p[0] != 0x20000) || p[4] & 0x3FFFF) return kValue;
    if (p[3] && p[1] > 0x200 / p[3]) return kValue;
    if (p[2] && (!p[1] || p[1] > 16 || !p[3])) return kValue;
    const uint32_t at = k.memory.Find(0x90000000, 0xB0000000, G::kDriver, 0x1000);
    if (!at || !k.memory.Give(at, G::kDriver)) return kNoMemory;
    const int old = g.moment;           // (of the time before; nobody looks at it any more)
    auto hooks = std::move(g.draw);
    g = G{};
    g.draw = std::move(hooks);
    g.driver = at;
    g.nextHandle = at + G::kHandles;
    if (K::Object* const o = k.FindObject(old, K::Object::Moment); o && o->waiting.empty()) k.DeleteObject(*o);
    g.moment = k.NewObject(K::Object::Moment, "SceGxm", 0).id;
    if (p[2])
    {
        const int id = k.NewThread("SceGxmDisplayQueue", p[2], 64, 0x4000, 7);
        K::Thread* const t = id > 0 ? k.FindThread(id) : nullptr;
        if (!t)
        {
            k.DeleteObject(*k.FindObject(g.moment, K::Object::Moment));
            k.memory.Take(at, G::kDriver);
            return kNoMemory;
        }
        t->ended = [&k]
        {
            G& g = Of(k);
            if (!g.showing || g.queue.empty()) return;
            const G::Shown s = g.queue.front();
            g.queue.pop_front();
            g.showing = false;
            g.Happened(s.before, s.beforeAt + 1);
            g.Happened(s.next, s.nextAt + 1);
            g.Go(k);
        };
        g.thread = id;
        g.most = p[1];
        g.dataSize = p[3];
    }
    g.on = true;
    return 0;
}
uint32_t Terminate(K& k, C&)
{
    if (!Of(k).on) return kOff;
    // Everything on its way comes to its end first
    return k.WaitUntil(*k.FindObject(Of(k).moment, K::Object::Moment), [&k]
    {
        G& g = Of(k);
        if (!g.queue.empty() || !g.Idle()) return false;
        if (K::Thread* const t = g.thread ? k.FindThread(g.thread) : nullptr) k.DeleteThread(*t);
        k.memory.Take(g.driver, G::kDriver);
        auto hooks = std::move(g.draw);
        const int moment = g.moment;
        g = G{};
        g.draw = std::move(hooks);
        g.moment = moment;              // (somebody still looks at it; the next beginning makes a new one)
        return true;
    });
}

// ---- memory ----
template <int Heap> uint32_t Map(K& k, C& c)
{
    G& g = Of(k);
    const uint32_t base = c.r[0], size = c.r[1], attributes = Heap ? 1 : c.r[2], offsetTo = Heap ? c.r[2] : 0;
    if (!g.on) return kOff;
    if (!base || (Heap && !offsetTo)) return kPointer;
    if (Heap && size > kBank) return kValue;
    if (base & 0xFFF || size & 0xFFF || !(attributes & 3) || attributes & 0xFC || (Heap && !size) || (size && !k.memory.Has(base, size))) return kDriverError;
    auto& list = g.mapped[Heap];
    for (const auto& [at, m] : list)
        if (at == base || (at < (uint64_t)base + size && base < (uint64_t)at + m.size)) return kDriverError;
    uint32_t offset = 0;
    if (Heap)
    {
        // The first gap that is large enough, within one bank
        for (bool again = true; again;)
        {
            again = false;
            if (offset / kBank != (offset + size - 1) / kBank) offset = (offset / kBank + 1) * kBank, again = true;
            for (const auto& [at, m] : list)
                if (offset < m.offset + m.size && m.offset < offset + size) offset = m.offset + m.size, again = true;
        }
        if (offset + size > kBank * kBanks) return kDriverError;
        if (!k.memory.Write(offsetTo, offset % kBank | (offset / kBank + (Heap == 2 ? kFirstFragmentBank : 0)) << 24)) return kPointer;
    }
    list[base] = {size, attributes, offset};
    return 0;
}
template <int Heap> uint32_t Unmap(K& k, C& c)
{
    G& g = Of(k);
    if (!g.on) return kOff;
    if (!c.r[0]) return kPointer;
    return g.mapped[Heap].erase(c.r[0]) ? 0 : kDriverError;
}

// ---- sync objects, notifications, the display queue ----
uint32_t CreateSync(K& k, C& c)
{
    G& g = Of(k);
    if (!g.on) return kOff;
    if (!k.memory.Has(c.r[0], 4)) return kPointer;
    const uint32_t h = g.NewHandle();
    if (!h) return kNoMemory;
    g.syncs[h] = {};
    k.memory.Write(c.r[0], h);
    return 0;
}
uint32_t DestroySync(K& k, C& c)
{
    G& g = Of(k);
    if (!g.syncs.erase(c.r[0])) return kPointer;
    g.released[c.r[0]] = 0;             // (back to freeHandles once nothing names it: Go() ends with GiveBack)
    g.Go(k);
    return 0;
}
uint32_t NotificationRegion(K& k, C&) { return Of(k).driver; }
bool ReadNotification(K& k, uint32_t from, G::Notification& n)
{
    uint32_t v[2];
    if (!from) return true;
    if (!ReadWords(k, from, v)) return false;
    n = {v[0], v[1]};
    return true;
}
uint32_t WaitNotification(K& k, C& c)
{
    G& g = Of(k);
    G::Notification n;
    if (!g.on) return kOff;
    if (!c.r[0] || !ReadNotification(k, c.r[0], n)) return kPointer;
    if (n.address - g.driver > (G::kNotifications - 1) * 4) return kValue;
    return k.WaitUntil(*k.FindObject(g.moment, K::Object::Moment), [&k, n] { return k.memory.Read<uint32_t>(n.address) == n.value; });
}
uint32_t AddPicture(K& k, C& c)
{
    G& g = Of(k);
    if (!g.thread) return kOff;
    const uint32_t before = c.r[0], next = c.r[1], data = c.r[2];
    const uint8_t* const at = g.dataSize ? static_cast<const uint8_t*>(k.memory.At(data, g.dataSize)) : nullptr;
    if (!g.syncs.count(before) || !g.syncs.count(next) || (g.dataSize && !at)) return kPointer;
    // The data is taken now, while it is known to be there: the program may free it while this thread waits for a place
    std::vector<uint8_t> bytes = at ? std::vector<uint8_t>(at, at + g.dataSize) : std::vector<uint8_t>{};
    g.held[before]++, g.held[next]++;           // (their handles aren't given out again while we wait, even if the program destroys them)
    const auto letGo = [&k, before, next]
    {
        G& g = Of(k);
        for (const uint32_t h : {before, next})
            if (const auto it = g.held.find(h); it != g.held.end() && !--it->second) g.held.erase(it);
    };
    const auto done = std::make_shared<bool>(false);       // whether the wait below has ended (at once or later) and let go of the handles
    const uint32_t r = k.WaitFor(*k.FindObject(g.moment, K::Object::Moment), [&k, letGo, done, before, next, bytes = std::move(bytes)](uint32_t& result)
    {
        G& g = Of(k);
        if (!g.thread)                          // the library was ended meanwhile (sceGxmTerminate): the place will never come
        {
            letGo(), *done = true;
            result = kOff;
            return true;
        }
        if (g.queue.size() >= g.most) return false;
        letGo(), *done = true;
        if (!g.syncs.count(before) || !g.syncs.count(next))     // thrown away while we waited: nothing is queued, and the program is told so
        {
            result = kPointer;
            g.GiveBack();
            return true;
        }
        G::Sync &a = g.syncs[before], &b = g.syncs[next];
        const uint32_t copy = g.driver + 0x1000 + g.dataSize * g.slot;
        g.slot = (g.slot + 1) % g.most;
        if (!bytes.empty()) std::memcpy(k.memory.Base() + copy, bytes.data(), bytes.size());
        g.queue.push_back({before, next, a.given, b.given, copy});
        a.shown = ++a.given;
        if (before != next) b.shown = ++b.given;
        g.picturesGiven++;
        return true;
    });
    if (r && !*done) letGo();                   // the kernel refused to let this thread wait: nothing waits, so nothing holds the handles any more
    return r;
}
uint32_t AddPictureAndGo(K& k, C& c)
{
    const uint32_t r = AddPicture(k, c);
    if (!r) Of(k).Go(k);
    return r;
}
uint32_t AllShown(K& k, C&)
{
    if (!Of(k).thread) return kOff;
    return k.WaitUntil(*k.FindObject(Of(k).moment, K::Object::Moment), [&k] { return Of(k).queue.empty(); });
}
uint32_t Heartbeat(K&, C& c) { return c.r[0] && c.r[1] ? 0 : (uint32_t)kPointer; }

// ---- contexts, render targets, scenes ----
uint32_t CreateContext(K& k, C& c)
{
    G& g = Of(k);
    uint32_t p[11];             // host memory and size, three ring buffers with sizes, the fragment programs' own ring and size, its offset
    if (!g.on) return kOff;
    if (!ReadWords(k, c.r[0], p) || !p[0] || !k.memory.Has(c.r[1], 4)) return kPointer;
    if (p[1] < 0x800) return kValue;
    if ((p[10] >> 24) - kFirstFragmentBank >= kBanks) return kPointer;
    const uint32_t at = (p[0] + 7) & ~7u;
    G::Context& made = g.contexts[at] = {};
    for (int i = 0; i < 2; i++) made.ring[i] = p[4 + 2 * i], made.ringSize[i] = p[5 + 2 * i];
    k.memory.Write(c.r[1], at);
    return 0;
}
uint32_t DestroyContext(K& k, C& c)
{
    G& g = Of(k);
    const auto it = g.contexts.find(c.r[0]);
    if (it == g.contexts.end()) return kPointer;
    if (it->second.inScene) return kInScene;
    g.contexts.erase(it);
    return 0;
}
uint32_t FinishContext(K& k, C& c)
{
    G& g = Of(k);
    if (!g.contexts.count(c.r[0])) return kPointer;
    if (k.Current().id == g.thread) return 0x805B0018;      // INVALID_THREAD, as Vita3K has it
    return k.WaitUntil(*k.FindObject(g.moment, K::Object::Moment), [&k] { return Of(k).Idle(); });
}
// flags, width and height, scenes and multisampling, its places, memory block
uint32_t CheckTarget(K& k, uint32_t from, uint32_t (&p)[5])
{
    if (!ReadWords(k, from, p)) return kPointer;
    const uint32_t width = p[1] & 0xFFFF, height = p[1] >> 16, scenes = p[2] & 0xFFFF, samples = p[2] >> 16;
    if (p[0] & ~0xFF13u || !width || width > 4096 || !height || height > 4096 || !scenes || scenes > 8 || samples > 2) return kValue;
    if ((p[0] & 0x10 && !Of(k).thread) || (!(p[0] & 2) && p[0] & 0xFF00)) return kValue;
    if (!(p[0] & 2)) return 0;
    const uint32_t x = p[0] >> 8 & 15, y = p[0] >> 12 & 15;     // made of several parts side by side
    if (!x || x > 4 || !y || y > 4 || x * y == 1 || width % (128 * x) || height % (128 * y) || width / x > 1024 || height / y > 1024 || samples) return kValue;
    return 0;
}
uint32_t TargetSize(K& k, C& c)
{
    uint32_t p[5];
    if (const uint32_t error = CheckTarget(k, c.r[0], p)) return error;
    return k.memory.Write(c.r[1], 0x40000u) ? 0 : (uint32_t)kPointer;
}
uint32_t CreateTarget(K& k, C& c)
{
    G& g = Of(k);
    uint32_t p[5];
    if (!g.on) return kOff;
    if (const uint32_t error = CheckTarget(k, c.r[0], p)) return error;
    if (!k.memory.Has(c.r[1], 4)) return kPointer;
    if ((int)p[4] != -1)
        if (const auto it = k.Sys().blocks.find((int)p[4]); it == k.Sys().blocks.end() || it->second.size < 0x40000) return kValue;
    const uint32_t h = g.NewHandle();
    if (!h) return kNoMemory;
    g.targets[h] = {(uint16_t)p[1], (uint16_t)(p[1] >> 16), (int)p[4], p[2] >> 16};
    k.memory.Write(c.r[1], h);
    return 0;
}
uint32_t TargetBlock(K& k, C& c)
{
    const auto it = Of(k).targets.find(c.r[0]);
    return it != Of(k).targets.end() && k.memory.Write(c.r[1], it->second.block) ? 0 : (uint32_t)kPointer;
}
uint32_t DestroyTarget(K& k, C& c)
{
    G& g = Of(k);
    if (!g.targets.erase(c.r[0])) return kPointer;
    g.freeHandles[c.r[0]] = 0;
    return 0;
}
uint32_t BeginScene(K& k, C& c)
{
    // context, flags, target, region, vertex sync object (always none), fragment sync object, color surface, depth surface
    G& g = Of(k);
    const auto it = g.contexts.find(c.r[0]);
    const auto target = g.targets.find(c.r[2]);
    const uint32_t sync = Arg(k, c, 5), color = Arg(k, c, 6), depth = Arg(k, c, 7);
    if (it == g.contexts.end()) return kPointer;
    if (c.r[1] & ~0xFu) return kValue;
    if (target == g.targets.end() || Arg(k, c, 4) || (sync && !g.syncs.count(sync))) return kPointer;
    if (it->second.inScene) return kInScene;
    G::Scene s;
    uint32_t region[2] = {target->second.width - 1u, target->second.height - 1u};
    if ((c.r[3] && !ReadWords(k, c.r[3], region)) || (color && !ReadWords(k, color, s.colorSurface)) || (depth && !ReadWords(k, depth, s.depthSurface))) return kPointer;
    s.target = c.r[2];
    // (the largest x and y that count; a region larger than the target counts as the whole target)
    s.pixels = std::min<uint64_t>(region[0] + 1ull, target->second.width) * std::min<uint64_t>(region[1] + 1ull, target->second.height), s.samples = target->second.samples;
    s.sync = sync;
    s.after = sync ? g.syncs[sync].shown : 0;
    s.color = color, s.depth = depth;
    s.xMost = region[0], s.yMost = region[1];
    it->second.inScene = true;
    it->second.scene = std::move(s);
    // A scene begins with all of its picture open
    const float half[2] = {0.5f * (float)(region[0] + 1), 0.5f * (float)(region[1] + 1)}, viewport[6] = {half[0], half[0], half[1], -half[1], 0.5f, 0.5f};
    std::copy(viewport, viewport + 6, it->second.state.viewport);
    const uint32_t clip[5] = {0x80000000, 0, 0, region[0], region[1]};
    std::copy(clip, clip + 5, it->second.state.clip);
    return 0;
}
uint32_t Flush(K& k, C& c)
{
    G& g = Of(k);
    const auto it = g.contexts.find(c.r[0]);
    G::Notification n;
    if (it == g.contexts.end() || c.r[2]) return kPointer;
    if (c.r[1] & ~1u) return kValue;
    if (!it->second.inScene) return kNoScene;
    if (!ReadNotification(k, c.r[3], n)) return kPointer;
    if (n.address && !k.memory.Write(n.address, n.value)) return kPointer;     // (vertex work takes no time and waits for nothing)
    g.Go(k);
    return 0;
}
uint32_t EndScene(K& k, C& c)
{
    G& g = Of(k);
    const auto it = g.contexts.find(c.r[0]);
    if (it == g.contexts.end()) return kPointer;
    if (!it->second.inScene) return kNoScene;
    G::Scene& s = it->second.scene;
    if (!ReadNotification(k, c.r[1], s.vertex) || !ReadNotification(k, c.r[2], s.fragment)) return kPointer;
    if (const auto sync = g.syncs.find(s.sync); sync != g.syncs.end()) s.mark = ++sync->second.given;
    g.scenes.push_back(std::move(s));
    it->second.scene = {};
    it->second.inScene = false;
    g.Go(k);
    // Too many on their way: the program goes on when the graphics processor has caught up (kMostScenes). Not the display queue's own thread: the scenes may
    // wait for the very picture that it is about to show. (The scene is given in any case, so a thread that may not wait gets no error)
    if (k.Current().id == g.thread) return 0;
    k.WaitUntil(*k.FindObject(g.moment, K::Object::Moment), [&k] { return Of(k).scenes.size() + Of(k).working.size() <= G::kMostScenes; });
    return 0;
}

constexpr VitaNamed kGxm[] = {
    {"sceGxmInitialize", Initialize}, {"sceGxmTerminate", Terminate},
    {"sceGxmMapMemory", Map<0>}, {"sceGxmUnmapMemory", Unmap<0>}, {"sceGxmMapVertexUsseMemory", Map<1>}, {"sceGxmUnmapVertexUsseMemory", Unmap<1>},
    {"sceGxmMapFragmentUsseMemory", Map<2>}, {"sceGxmUnmapFragmentUsseMemory", Unmap<2>},
    {"sceGxmSyncObjectCreate", CreateSync}, {"sceGxmSyncObjectDestroy", DestroySync}, {"sceGxmGetNotificationRegion", NotificationRegion}, {"sceGxmNotificationWait", WaitNotification},
    {"sceGxmDisplayQueueAddEntry", AddPictureAndGo}, {"sceGxmDisplayQueueFinish", AllShown}, {"sceGxmPadHeartbeat", Heartbeat},
    {"sceGxmCreateContext", CreateContext}, {"sceGxmDestroyContext", DestroyContext}, {"sceGxmFinish", FinishContext},
    {"sceGxmGetRenderTargetMemSize", TargetSize}, {"sceGxmCreateRenderTarget", CreateTarget}, {"sceGxmRenderTargetGetDriverMemBlock", TargetBlock}, {"sceGxmDestroyRenderTarget", DestroyTarget},
    {"sceGxmBeginScene", BeginScene}, {"sceGxmMidSceneFlush", Flush}, {"sceGxmEndScene", EndScene},
};
}   // namespace

std::span<const VitaNamed> VitaGxm() { return kGxm; }
}   // namespace vita
