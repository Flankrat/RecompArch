// SPDX-License-Identifier: GPL-2.0-only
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
#include <map>
#include <mutex>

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

// ---------------------------------------------------------------- gfx.h, through the chosen one
bool Gfx_Init() { return s_gfx->init(); }
const GfxCaps& Gfx_Caps() { return s_gfx->caps(); }
void Gfx_ThreadDone(bool onlyIfWanted) { if (s_gfx) s_gfx->threadDone(onlyIfWanted); }
void Gfx_Release(GfxTexture* t) { if (t) s_gfx->release(t); }
GfxTexture* Gfx_CreateTexture(uint32_t w, uint32_t h, uint32_t levels, GfxFormat format, uint32_t flags, const void* const* levelData)
{
    return s_gfx->createTexture(w, h, levels, format, flags, levelData);
}
GfxTexture* Gfx_CreateLayered(uint32_t w, uint32_t h, uint32_t levels, uint32_t layers, GfxFormat format, uint32_t flags,
                              const void* const* levelData)
{
    return s_gfx->createLayered(w, h, levels, layers, format, flags, levelData);
}
void Gfx_UpdateTexture(GfxTexture* t, const void* data, uint32_t pitch) { s_gfx->updateTexture(t, data, pitch); }
void Gfx_UploadLevels(GfxTexture* t, const void* const* levelData, uint32_t levels) { s_gfx->uploadLevels(t, levelData, levels); }
void Gfx_CopyTexture(GfxTexture* dst, uint32_t dx, uint32_t dy, GfxTexture* src, uint32_t sx, uint32_t sy, uint32_t w, uint32_t h)
{
    s_gfx->copyTexture(dst, dx, dy, src, sx, sy, w, h);
}
bool g_gfxSampleShading = false;
GfxTexture* Gfx_CreateMultisampled(uint32_t w, uint32_t h, GfxFormat format, uint32_t flags, uint32_t samples)
{
    return s_gfx->createMultisampled(w, h, format, flags, samples);
}
void Gfx_ResolveTexture(GfxTexture* dst, GfxTexture* src) { s_gfx->resolveTexture(dst, src); }
void Gfx_ClearColor(GfxTexture* t, const float rgba[4]) { s_gfx->clearColor(t, rgba); }
void Gfx_ClearDepth(GfxTexture* t, float depth) { s_gfx->clearDepth(t, depth); }
bool Gfx_ReadTexture(GfxTexture* t, std::vector<uint8_t>& out, uint32_t& pitch) { return s_gfx->readTexture(t, out, pitch); }
GfxReadback* Gfx_CreateReadback(GfxFormat format, uint32_t w, uint32_t h) { return s_gfx->createReadback(format, w, h); }
void Gfx_StartReadback(GfxReadback* r, GfxTexture* src) { s_gfx->startReadback(r, src); }
bool Gfx_MapReadback(GfxReadback* r, const uint8_t*& data, uint32_t& pitch, bool wait) { return s_gfx->mapReadback(r, data, pitch, wait); }
void Gfx_UnmapReadback(GfxReadback* r) { s_gfx->unmapReadback(r); }
void Gfx_Kick() { s_gfx->kick(); }
GfxQuery* Gfx_CreateQuery() { return s_gfx ? s_gfx->createQuery() : nullptr; }
bool Gfx_QueryResult(GfxQuery* q, uint64_t& samples, bool wait) { return s_gfx->queryResult(q, samples, wait); }
void Gfx_ReleaseQuery(GfxQuery* q) { if (q) s_gfx->releaseQuery(q); }
bool Gfx_PrecompilePipeline(const GfxPipelineDesc& d) { return s_gfx && s_gfx->precompilePipeline(d); }
bool Gfx_PipelineReady(const GfxPipelineDesc& d, GfxReady how) { return !s_gfx || s_gfx->pipelineReady(d, how); }
void Gfx_ReleaseReadback(GfxReadback* r) { if (r) s_gfx->releaseReadback(r); }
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
void Gfx_SetRenderTarget(GfxTexture* color, GfxTexture* depth) { s_gfx->setRenderTarget(color, depth); }
void Gfx_SetViewport(float x, float y, float w, float h) { s_gfx->setViewport(x, y, w, h); }
void Gfx_SetScissor(int x0, int y0, int x1, int y1) { s_gfx->setScissor(x0, y0, x1, y1); }
void Gfx_SetXFMemory(const void* xf, uint32_t bytes) { s_gfx->setXFMemory(xf, bytes); }
void Gfx_DrawIndexed(const GfxDraw& d, const void* vertices, uint32_t vertexBytes, uint32_t stride, const uint32_t* indices,
                     uint32_t indexCount)
{
    s_gfx->drawIndexed(d, vertices, vertexBytes, stride, indices, indexCount);
}
void Gfx_DrawQuad(const GfxDraw& d) { s_gfx->drawQuad(d); }
// RECOMP_FRAMETIMES=<file>: the time between shown frames in ms, one line each, as Dolphin's
// "Log Render Time to File" writes them (VideoCommon/PerformanceTracker.cpp, render_times.txt),
// so the two can be compared frame by frame. Measured after each present returns.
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
        s_gfx->present(t, u0, v0, u1, v1, scale);
    }
    LogFrameTime();
    gxstats::FrameShown();
}
