// SPDX-License-Identifier: GPL-3.0-or-later
// The backend the game draws with (gfx.h's backends): chosen at Video_Init from the settings,
// and the Gfx_ functions, which call the chosen one's. As Dolphin's VideoBackendBase
// (VideoCommon/VideoBackendBase.cpp: the list of backends this build has, the configured one,
// else the default), with a probe first so a backend this computer can't use is skipped
// instead of failing the start.
#include "gfx.h"
#include "gx_stats.h"
#include "video.h"
#include "../config.h"
#include "../log.h"

#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <algorithm>
#include <condition_variable>
#include <cstring>
#include <map>
#include <mutex>
#include <thread>
#include <unordered_map>
#include <atomic>
#include <type_traits>

#ifdef RECOMP_GFX_HAS_D3D11
extern const GfxBackend g_gfx_gfx_d3d11;
#endif
#ifdef RECOMP_GFX_HAS_VULKAN
extern const GfxBackend g_gfx_gfx_vk;
#endif
#ifdef RECOMP_GFX_HAS_OPENGL
extern const GfxBackend g_gfx_gfx_gl;
#endif

static const GfxBackend* s_gfx = nullptr;

const std::vector<const GfxBackend*>& Gfx_Backends()
{
    // the platform's usual one first: Auto picks it when it works (D3D11 is what Windows and
    // the Linux releases have drawn with all along; Android has only Vulkan)
    static const std::vector<const GfxBackend*> list = {
#ifdef RECOMP_GFX_HAS_D3D11
        &g_gfx_gfx_d3d11,
#endif
#ifdef RECOMP_GFX_HAS_VULKAN
        &g_gfx_gfx_vk,
#endif
#ifdef RECOMP_GFX_HAS_OPENGL
        &g_gfx_gfx_gl,
#endif
    };
    return list;
}

const GfxBackend* Gfx_FindBackend(const std::string& id)
{
    for (const GfxBackend* b : Gfx_Backends())
        if (id == b->id) return b;
    return nullptr;
}

// probe's answers, once per backend (probes make windows and devices: not every frame)
namespace
{
struct Answer
{
    bool ok;
    std::string why;
};
std::mutex s_answersLock;
std::map<const GfxBackend*, Answer> s_answers;
}

bool Gfx_BackendUsable(const GfxBackend* b, std::string* why)
{
    bool ok;
    if (Gfx_BackendKnown(b, ok, why)) return ok;
    // (probed without the lock held: OpenGL's probe waits for the main thread, which may be
    // asking Gfx_BackendKnown meanwhile)
    Answer a;
    a.ok = b->probe(a.why);
    LOG_INFO("graphics: {} {} ({})", b->name, a.ok ? "can be used" : "can't be used", a.why);
    std::lock_guard lk(s_answersLock);
    s_answers[b] = a;
    if (why) *why = a.why;
    return a.ok;
}

bool Gfx_BackendKnown(const GfxBackend* b, bool& ok, std::string* why)
{
    std::lock_guard lk(s_answersLock);
    auto it = s_answers.find(b);
    if (it == s_answers.end()) return false;
    ok = it->second.ok;
    if (why) *why = it->second.why;
    return true;
}

const GfxBackend* Gfx_Active() { return s_gfx; }

std::string g_videoFailReason;

bool Video_Init()
{
    // the chosen one (Auto: none), then the rest in the usual order
    // (RECOMP_GFX_BACKEND=<id> overrides the setting: tests, and trying one without the hub,
    // as Dolphin's --video_backend)
    const char* env = getenv("RECOMP_GFX_BACKEND");
    const std::string wanted = env && *env ? env : g_config.gfxBackend;
    const GfxBackend* chosen = Gfx_FindBackend(wanted);
    if (!chosen && wanted != "auto" && !wanted.empty())
        LOG_WARN("graphics: backend \"{}\" isn't in this build: choosing one", wanted);
    std::vector<const GfxBackend*> order;
    if (chosen) order.push_back(chosen);
    for (const GfxBackend* b : Gfx_Backends())
        if (b != chosen) order.push_back(b);
    for (const GfxBackend* b : order)
    {
        // (a single backend isn't probed: there is nothing else to try, and its own start says
        // what is missing)
        if (order.size() > 1 && !Gfx_BackendUsable(b)) continue;
        if (chosen && b != chosen)
        {
            std::string why;
            Gfx_BackendUsable(chosen, &why);
            LOG_WARN("graphics: {} can't be used here ({}): drawing with {}", chosen->name, why, b->name);
        }
        s_gfx = b;
        LOG_INFO("graphics: drawing with {}", b->name);
        return b->videoInit();
    }
    LOG_ERROR("graphics: no backend can be used on this computer");
    return false;
}

// ---------------------------------------------------------------- the graphics API thread
// With it on (Direct3D 11 and Vulkan; RECOMP_GFX_THREAD=0 turns it off), the graphics API
// calls run on a thread of their own, as Aurora's render worker and Dolphin's Vulkan submission
// thread: the GX thread only records each call, with copies of the data it points to (vertices,
// indices, constants, the transform memory), into a batch, and hands the batch over every
// kHandAt bytes, at a present and at a kick; the worker runs it while the GX thread records the
// next one. The driver's work for a draw (state, descriptors, command recording, waiting for a
// submission slot, presenting) is then on another core than the GX thread's command decoding,
// which on a phone is the busiest graphics core.
// Calls that answer something run on the caller's thread, holding s_api (the worker holds it
// for each call it runs, so the backend is used by one thread at a time): a new texture, query
// or readback at once; a query's result or a readback's data once the draw or copy it depends
// on has run (not ready yet, as from a GPU that hasn't got there, when the caller doesn't
// wait). Texture uploads and reads, which hand over or read data that queued draws use, wait
// for everything recorded to have run first. Two batches, so the GX thread is at most one
// batch ahead; it hands its batch over when it goes idle too (Gfx_ThreadDone).
// Measured Dec 14 2026, TTYD Rogueport on Direct3D 11 (two A/B pairs, 180 s each, pictures
// pixel-identical on a FIFO recording on D3D11 and Vulkan): the GX thread 2.2 -> 1.97 ms a
// frame on the core, the game thread waiting for graphics 1.32 -> 1.01 ms a frame.
// OpenGL is left without it: its context belongs to the thread that made it.
// Only the GX thread records (and the CPU thread while the GX thread waits for it, a frame
// shown from RAM): the shader workers' calls (Gfx_CompileShader, Gfx_CreateShader) and the
// pipeline checks go to the backend directly, as before (they are thread-safe there).
namespace gw
{
using RunFn = void (*)(uint8_t* args);
struct Hdr
{
    RunFn fn;
    uint64_t len;   // the bytes after this header (a multiple of 16)
};
static_assert(sizeof(Hdr) == 16);
constexpr size_t A(size_t n) { return (n + 15) & ~size_t(15); }
constexpr size_t kHandAt = 256 << 10;

// a batch: grown as needed, never shrunk, not zeroed (std::vector's resize would zero it)
struct Buf
{
    uint8_t* p = nullptr;
    size_t size = 0, cap = 0;
    uint8_t* Take(size_t n)
    {
        if (size + n > cap)
        {
            size_t c = std::max(cap * 2, std::max<size_t>(size + n, 1 << 20));
            p = (uint8_t*)realloc(p, c);
            cap = c;
        }
        uint8_t* r = p + size;
        size += n;
        return r;
    }
};

bool s_on = false;
Buf s_buf[2];
int s_fill = 0;   // the batch being recorded
// (never destroyed: the worker may still wait on them while the program exits)
std::mutex& s_m = *new std::mutex;
std::condition_variable& s_cv = *new std::condition_variable;
int s_ready = -1;      // a batch handed over that the worker hasn't taken yet
bool s_busy = false;   // the worker is running a batch
// The backend, one call at a time: the worker holds it for each call it runs, and the calls
// made directly (answers that don't depend on what is still recorded) take it too, so those
// can run between the worker's calls instead of waiting for everything recorded
std::mutex& s_api = *new std::mutex;
uint64_t s_rec = 0;                 // calls recorded (the GX thread's count)
std::atomic<uint64_t> s_done{ 0 };  // calls the worker has run
// the last recorded call each query (its draw) or readback (its start) depends on
std::unordered_map<const void*, uint64_t> s_seqOf;

void Worker()
{
    std::unique_lock lk(s_m);
    for (;;)
    {
        s_cv.wait(lk, [] { return s_ready >= 0; });
        Buf& b = s_buf[s_ready];
        s_ready = -1;
        s_busy = true;
        lk.unlock();
        for (size_t at = 0; at < b.size;)
        {
            Hdr* h = (Hdr*)(b.p + at);
            {
                std::lock_guard api(s_api);
                h->fn(b.p + at + sizeof(Hdr));
            }
            s_done.store(s_done.load(std::memory_order_relaxed) + 1, std::memory_order_release);
            at += sizeof(Hdr) + h->len;
        }
        b.size = 0;
        lk.lock();
        s_busy = false;
        s_cv.notify_all();
    }
}

// Hands the batch being recorded to the worker, once it is done with the one before (whose
// buffer is recorded into next)
void Hand()
{
    if (!s_buf[s_fill].size) return;
    std::unique_lock lk(s_m);
    s_cv.wait(lk, [] { return s_ready < 0 && !s_busy; });
    s_ready = s_fill;
    s_fill ^= 1;
    s_cv.notify_all();
}

// Everything recorded has run: the backend may be called directly now
void Sync()
{
    if (!s_on) return;
    Hand();
    std::unique_lock lk(s_m);
    s_cv.wait(lk, [] { return s_ready < 0 && !s_busy; });
}

// The call recorded as seq has run (handing over the batch it is in if needed)
void WaitFor(uint64_t seq)
{
    if (s_done.load(std::memory_order_acquire) >= seq) return;
    Hand();
    std::unique_lock lk(s_m);
    s_cv.wait(lk, [seq] { return s_done.load(std::memory_order_acquire) >= seq; });
}
// What a query's or readback's answer depends on has run: true, or false when it hasn't and
// the caller doesn't want to wait (not ready yet, as a GPU that hasn't got there)
bool Ready(const void* obj, bool wait)
{
    auto it = s_seqOf.find(obj);
    if (it == s_seqOf.end() || s_done.load(std::memory_order_acquire) >= it->second) return true;
    if (!wait) return false;
    WaitFor(it->second);
    return true;
}

// Records a call: fn runs on the worker with the len bytes fill wrote
template <class F>
void Record(RunFn fn, size_t len, F&& fill)
{
    len = A(len);
    uint8_t* h = s_buf[s_fill].Take(sizeof(Hdr) + len);
    Hdr hdr{ fn, len };
    memcpy(h, &hdr, sizeof(hdr));
    fill(h + sizeof(Hdr));
    s_rec++;
    if (s_buf[s_fill].size >= kHandAt) Hand();
}
template <class T>
void RecordArgs(RunFn fn, const T& args)
{
    static_assert(std::is_trivially_copyable_v<T>);
    Record(fn, sizeof(T), [&](uint8_t* p) { memcpy(p, &args, sizeof(T)); });
}

void Start()
{
    const char* e = getenv("RECOMP_GFX_THREAD");
    const bool want = !(e && *e == '0');
    const std::string id = s_gfx->id;
    s_on = want && (id == "d3d11" || id == "vulkan");
    if (!s_on) return;
    std::thread(Worker).detach();
    // at exit the worker runs no more calls (the device goes away with the program): the
    // backend is held from then on, after the call running now, if any, and what is still
    // recorded is dropped; a call made during the exit goes to the backend directly again
    atexit([] {
        s_api.lock();
        s_on = false;
    });
    LOG_INFO("graphics: the graphics API calls run on a thread of their own");
}
}   // namespace gw

// ---------------------------------------------------------------- gfx.h, through the chosen one
bool Gfx_Init()
{
    if (!s_gfx->init()) return false;
    gw::Start();
    return true;
}
const GfxCaps& Gfx_Caps() { return s_gfx->caps(); }
bool Gfx_CallsRecorded() { return gw::s_on; }
void Gfx_ThreadDone(bool onlyIfWanted)
{
    if (!s_gfx) return;
    if (!gw::s_on) return s_gfx->threadDone(onlyIfWanted);
    // (the caller stops recording for now, often to wait for commands: what it recorded goes to
    // the worker instead of waiting for the batch to fill; D3D11 and Vulkan do nothing here)
    gw::Hand();
}
void Gfx_Release(GfxTexture* t)
{
    if (!t) return;
    if (!gw::s_on) return s_gfx->release(t);
    gw::RecordArgs([](uint8_t* p) { s_gfx->release(*(GfxTexture**)p); }, t);
}
GfxTexture* Gfx_CreateTexture(uint32_t w, uint32_t h, uint32_t levels, GfxFormat format, uint32_t flags, const void* const* levelData)
{
    std::unique_lock api(gw::s_api, std::defer_lock);
    if (gw::s_on) api.lock();
    return s_gfx->createTexture(w, h, levels, format, flags, levelData);
}
GfxTexture* Gfx_CreateLayered(uint32_t w, uint32_t h, uint32_t levels, uint32_t layers, GfxFormat format, uint32_t flags,
                              const void* const* levelData)
{
    std::unique_lock api(gw::s_api, std::defer_lock);
    if (gw::s_on) api.lock();
    return s_gfx->createLayered(w, h, levels, layers, format, flags, levelData);
}
void Gfx_UpdateTexture(GfxTexture* t, const void* data, uint32_t pitch)
{
    gw::Sync();
    s_gfx->updateTexture(t, data, pitch);
}
void Gfx_UploadLevels(GfxTexture* t, const void* const* levelData, uint32_t levels)
{
    gw::Sync();
    s_gfx->uploadLevels(t, levelData, levels);
}
void Gfx_CopyTexture(GfxTexture* dst, uint32_t dx, uint32_t dy, GfxTexture* src, uint32_t sx, uint32_t sy, uint32_t w, uint32_t h)
{
    if (!gw::s_on) return s_gfx->copyTexture(dst, dx, dy, src, sx, sy, w, h);
    struct Args { GfxTexture *dst, *src; uint32_t dx, dy, sx, sy, w, h; };
    gw::RecordArgs([](uint8_t* p) { auto* a = (Args*)p; s_gfx->copyTexture(a->dst, a->dx, a->dy, a->src, a->sx, a->sy, a->w, a->h); },
                   Args{ dst, src, dx, dy, sx, sy, w, h });
}
bool g_gfxSampleShading = false;
GfxTexture* Gfx_CreateMultisampled(uint32_t w, uint32_t h, GfxFormat format, uint32_t flags, uint32_t samples)
{
    std::unique_lock api(gw::s_api, std::defer_lock);
    if (gw::s_on) api.lock();
    return s_gfx->createMultisampled(w, h, format, flags, samples);
}
void Gfx_ResolveTexture(GfxTexture* dst, GfxTexture* src)
{
    if (!gw::s_on) return s_gfx->resolveTexture(dst, src);
    struct Args { GfxTexture *dst, *src; };
    gw::RecordArgs([](uint8_t* p) { auto* a = (Args*)p; s_gfx->resolveTexture(a->dst, a->src); }, Args{ dst, src });
}
void Gfx_ClearColor(GfxTexture* t, const float rgba[4])
{
    if (!gw::s_on) return s_gfx->clearColor(t, rgba);
    struct Args { GfxTexture* t; float c[4]; };
    Args a{ t, { rgba[0], rgba[1], rgba[2], rgba[3] } };
    gw::RecordArgs([](uint8_t* p) { auto* a = (Args*)p; s_gfx->clearColor(a->t, a->c); }, a);
}
void Gfx_ClearDepth(GfxTexture* t, float depth)
{
    if (!gw::s_on) return s_gfx->clearDepth(t, depth);
    struct Args { GfxTexture* t; float d; };
    gw::RecordArgs([](uint8_t* p) { auto* a = (Args*)p; s_gfx->clearDepth(a->t, a->d); }, Args{ t, depth });
}
bool Gfx_ReadTexture(GfxTexture* t, std::vector<uint8_t>& out, uint32_t& pitch)
{
    gw::Sync();
    return s_gfx->readTexture(t, out, pitch);
}
GfxReadback* Gfx_CreateReadback(GfxFormat format, uint32_t w, uint32_t h)
{
    std::unique_lock api(gw::s_api, std::defer_lock);
    if (gw::s_on) api.lock();
    return s_gfx->createReadback(format, w, h);
}
void Gfx_StartReadback(GfxReadback* r, GfxTexture* src)
{
    if (!gw::s_on) return s_gfx->startReadback(r, src);
    struct Args { GfxReadback* r; GfxTexture* src; };
    gw::RecordArgs([](uint8_t* p) { auto* a = (Args*)p; s_gfx->startReadback(a->r, a->src); }, Args{ r, src });
    gw::s_seqOf[r] = gw::s_rec;
}
bool Gfx_MapReadback(GfxReadback* r, const uint8_t*& data, uint32_t& pitch, bool wait)
{
    std::unique_lock api(gw::s_api, std::defer_lock);
    if (gw::s_on)
    {
        if (!gw::Ready(r, wait)) return false;   // (its copy hasn't run yet)
        api.lock();
    }
    return s_gfx->mapReadback(r, data, pitch, wait);
}
void Gfx_UnmapReadback(GfxReadback* r)
{
    std::unique_lock api(gw::s_api, std::defer_lock);
    if (gw::s_on) api.lock();
    s_gfx->unmapReadback(r);
}
void Gfx_Kick()
{
    if (!gw::s_on) return s_gfx->kick();
    gw::Record([](uint8_t*) { s_gfx->kick(); }, 0, [](uint8_t*) {});
    gw::Hand();
}
GfxQuery* Gfx_CreateQuery()
{
    if (!s_gfx) return nullptr;
    std::unique_lock api(gw::s_api, std::defer_lock);
    if (gw::s_on) api.lock();
    return s_gfx->createQuery();
}
bool Gfx_QueryResult(GfxQuery* q, uint64_t& samples, bool wait)
{
    std::unique_lock api(gw::s_api, std::defer_lock);
    if (gw::s_on)
    {
        if (!gw::Ready(q, wait)) return false;   // (its draw hasn't run yet)
        api.lock();
    }
    return s_gfx->queryResult(q, samples, wait);
}
void Gfx_ReleaseQuery(GfxQuery* q)
{
    if (!q) return;
    if (!gw::s_on) return s_gfx->releaseQuery(q);
    gw::RecordArgs([](uint8_t* p) { s_gfx->releaseQuery(*(GfxQuery**)p); }, q);
    gw::s_seqOf.erase(q);
}
bool Gfx_PrecompilePipeline(const GfxPipelineDesc& d) { return s_gfx && s_gfx->precompilePipeline(d); }
bool Gfx_PipelineReady(const GfxPipelineDesc& d, GfxReady how) { return !s_gfx || s_gfx->pipelineReady(d, how); }
void Gfx_ReleaseReadback(GfxReadback* r)
{
    if (!r) return;
    if (!gw::s_on) return s_gfx->releaseReadback(r);
    gw::RecordArgs([](uint8_t* p) { s_gfx->releaseReadback(*(GfxReadback**)p); }, r);
    gw::s_seqOf.erase(r);
}
// Compiling shaders needs no device: before Video_Init (--precompile-shaders, which the
// release packaging runs to fill the shipped shader cache, has no window) the platform's usual
// backend's compiler does it, as when it was the only one
static const GfxBackend* Compiler() { return s_gfx ? s_gfx : Gfx_Backends().front(); }
const char* Gfx_ShaderTag(GfxStage stage) { return Compiler()->shaderTag(stage); }
bool Gfx_CompileShader(GfxStage stage, const std::string& hlsl, const char* entry, std::vector<uint8_t>& code, std::string& error)
{
    return Compiler()->compileShader(stage, hlsl, entry, code, error);
}
bool Gfx_ShaderCodeValid(GfxStage stage, const std::vector<uint8_t>& code) { return Compiler()->shaderCodeValid(stage, code); }
GfxShader* Gfx_CreateShader(GfxStage stage, std::vector<uint8_t>& code) { return s_gfx->createShader(stage, code); }
void Gfx_SetRenderTarget(GfxTexture* color, GfxTexture* depth)
{
    if (!gw::s_on) return s_gfx->setRenderTarget(color, depth);
    struct Args { GfxTexture *c, *d; };
    gw::RecordArgs([](uint8_t* p) { auto* a = (Args*)p; s_gfx->setRenderTarget(a->c, a->d); }, Args{ color, depth });
}
void Gfx_SetViewport(float x, float y, float w, float h)
{
    if (!gw::s_on) return s_gfx->setViewport(x, y, w, h);
    struct Args { float x, y, w, h; };
    gw::RecordArgs([](uint8_t* p) { auto* a = (Args*)p; s_gfx->setViewport(a->x, a->y, a->w, a->h); }, Args{ x, y, w, h });
}
void Gfx_SetScissor(int x0, int y0, int x1, int y1)
{
    if (!gw::s_on) return s_gfx->setScissor(x0, y0, x1, y1);
    struct Args { int x0, y0, x1, y1; };
    gw::RecordArgs([](uint8_t* p) { auto* a = (Args*)p; s_gfx->setScissor(a->x0, a->y0, a->x1, a->y1); }, Args{ x0, y0, x1, y1 });
}
void Gfx_SetXFMemory(const void* xf, uint32_t bytes)
{
    if (!gw::s_on) return s_gfx->setXFMemory(xf, bytes);
    gw::Record([](uint8_t* p) { uint32_t n; memcpy(&n, p, 4); s_gfx->setXFMemory(p + 16, n); }, 16 + (size_t)bytes,
               [&](uint8_t* p) { memcpy(p, &bytes, 4); memcpy(p + 16, xf, bytes); });
}
// A draw's own data in the batch, after its arguments: the constants (the GfxDraw copy's
// pointers are set to them where it runs), then the vertices and indices
namespace gw
{
static_assert(std::is_trivially_copyable_v<GfxDraw>);
struct DrawArgs
{
    GfxDraw d;
    uint32_t vbytes, stride, icount, vsOff, psOff, vOff, iOff;
};
size_t DrawLen(const GfxDraw& d, size_t extra) { return A(sizeof(DrawArgs)) + A(d.vsConstantsSize) + A(d.psConstantsSize) + extra; }
void FillDraw(uint8_t* p, const GfxDraw& d, DrawArgs& a)
{
    a.d = d;
    size_t at = A(sizeof(DrawArgs));
    a.vsOff = (uint32_t)at;
    if (d.vsConstants && d.vsConstantsSize) memcpy(p + at, d.vsConstants, d.vsConstantsSize);
    at += A(d.vsConstantsSize);
    a.psOff = (uint32_t)at;
    if (d.psConstants && d.psConstantsSize) memcpy(p + at, d.psConstants, d.psConstantsSize);
    at += A(d.psConstantsSize);
    a.vOff = (uint32_t)at;
}
GfxDraw DrawOf(uint8_t* p)
{
    auto* a = (DrawArgs*)p;
    GfxDraw d = a->d;
    if (d.vsConstants) d.vsConstants = p + a->vsOff;
    if (d.psConstants) d.psConstants = p + a->psOff;
    return d;
}
}
void Gfx_DrawIndexed(const GfxDraw& d, const void* vertices, uint32_t vertexBytes, uint32_t stride, const uint32_t* indices,
                     uint32_t indexCount)
{
    if (!gw::s_on) return s_gfx->drawIndexed(d, vertices, vertexBytes, stride, indices, indexCount);
    const size_t ib = (size_t)indexCount * 4;
    gw::Record(
        [](uint8_t* p) {
            auto* a = (gw::DrawArgs*)p;
            GfxDraw d = gw::DrawOf(p);
            s_gfx->drawIndexed(d, p + a->vOff, a->vbytes, a->stride, (const uint32_t*)(p + a->iOff), a->icount);
        },
        gw::DrawLen(d, gw::A(vertexBytes) + ib),
        [&](uint8_t* p) {
            gw::DrawArgs a;
            gw::FillDraw(p, d, a);
            a.vbytes = vertexBytes;
            a.stride = stride;
            a.icount = indexCount;
            memcpy(p + a.vOff, vertices, vertexBytes);
            a.iOff = a.vOff + (uint32_t)gw::A(vertexBytes);
            memcpy(p + a.iOff, indices, ib);
            memcpy(p, &a, sizeof(a));
        });
    if (d.query) gw::s_seqOf[d.query] = gw::s_rec;
}
void Gfx_DrawQuad(const GfxDraw& d)
{
    if (!gw::s_on) return s_gfx->drawQuad(d);
    gw::Record([](uint8_t* p) { s_gfx->drawQuad(gw::DrawOf(p)); }, gw::DrawLen(d, 0),
               [&](uint8_t* p) {
                   gw::DrawArgs a{};
                   gw::FillDraw(p, d, a);
                   memcpy(p, &a, sizeof(a));
               });
}
// RECOMP_FRAMETIMES=<file>: the time between shown frames in ms, one line each, as Dolphin's
// "Log Render Time to File" writes them (VideoCommon/PerformanceTracker.cpp, render_times.txt),
// so the two can be compared frame by frame. Measured after each present returns (with the
// graphics API thread: after it was handed over).
static void LogFrameTime()
{
    static FILE* f = [] { const char* p = getenv("RECOMP_FRAMETIMES"); return p && *p ? fopen(p, "w") : nullptr; }();
    if (!f) return;
    using Clock = std::chrono::steady_clock;
    static Clock::time_point last;
    Clock::time_point now = Clock::now();
    if (last != Clock::time_point{})
        fprintf(f, "%.8f\n", std::chrono::duration<double, std::milli>(now - last).count());
    last = now;
    fflush(f);
}
void Gfx_Present(GfxTexture* t, float u0, float v0, float u1, float v1, int scale)
{
    {
        GxTimer timer(GxStep::Present);
        if (!gw::s_on) s_gfx->present(t, u0, v0, u1, v1, scale);
        else
        {
            struct Args { GfxTexture* t; float u0, v0, u1, v1; int scale; };
            gw::RecordArgs([](uint8_t* p) { auto* a = (Args*)p; s_gfx->present(a->t, a->u0, a->v0, a->u1, a->v1, a->scale); },
                           Args{ t, u0, v0, u1, v1, scale });
            gw::Hand();
        }
    }
    LogFrameTime();
    gxstats::FrameShown();
}
