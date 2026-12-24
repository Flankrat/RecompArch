// Recording fakes and stubs for renderer.cpp's outside world (see fakes.h). Nothing here draws;
// textures keep their level-0 bytes so read backs and pictures can be checked.
#include "fakes.h"
#include "gx/gx_state.h"
#include "gx/gx_stats.h"
#include "gx/quad_shaders.h"
#include "gx/shader_language.h"
#include "gx/shadergen.h"
#include "gx/ubershader.h"
#include "gx/texture_decode.h"
#include "gx/hires.h"
#include "gx/graphics_mods.h"
#include "gx/postprocess.h"
#include "gx/freelook.h"
#include "gx/video.h"
#include "config.h"
#include "notices.h"
#include "log.h"
#include "hub_link.h"
#include "tas/tas.h"
#include "input/hotkeys.h"
#include "platform/image.h"
#include "platform/platform.h"
#include "hw/gba_core.h"
#include "cpu/cpu.h"
#include "kernel/memory.h"
#include "../test_harness/run_folder.h"
#include <algorithm>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <format>
#include <stdexcept>

struct GfxShader
{
    GfxStage stage;
};

namespace fake
{
std::atomic<int> liveTextures{ 0 };
std::atomic<int> compiles{ 0 };
int drawsIndexed = 0, drawsQuad = 0, decodes = 0;
GfxDraw lastDraw;
std::vector<uint32_t> lastIndices;
std::vector<uint8_t> lastQuadConstants;
std::vector<uint8_t> skipFlags;
bool readbackReady = true;
std::vector<const GfxReadback*> notReady;
std::mutex logMutex;
std::vector<std::pair<int, std::string>> logLines;
std::vector<uint8_t> ram(0x02000000);
bool recordDecodes = false;
std::vector<std::vector<uint8_t>> decodeSrc;
bool encodeMark = false;
int shortWrites = 0;
static int nextId = 1;
void Reset()
{
    drawsIndexed = drawsQuad = decodes = 0;
    decodeSrc.clear();
    lastIndices.clear();
    lastQuadConstants.clear();
    skipFlags.clear();
    readbackReady = true;
    notReady.clear();
    std::lock_guard lk(logMutex);
    logLines.clear();
}
}

// ---------------------------------------------------------------- globals of other files
GXState g_gx;
Config g_config;
VideoConfig g_videoConfig;
std::string g_videoFailReason;
bool g_isGameCube = true;
uint8_t* g_base = (uint8_t*)((uintptr_t)fake::ram.data() - 0x80000000u);   // (PhysPtr adds 0x80000000)
bool g_dumpTextures = false;
bool g_pixelLighting = false, g_gxClipDistance = false, g_gxScalarTevMask = false;
ShaderLanguage g_shaderLanguage = ShaderLanguage::HLSL;
bool g_glslDualSource = true;
bool NativeShadersWanted() { return false; }
std::string QuadShaderText(const char* entry, uint32_t samples) { return std::format("// quad {} {}\n", entry, samples); }
const char* g_interpModifier = "";
bool g_gfxSampleShading = false;
uint32_t g_viFieldCount = 0;
std::atomic<int> g_frameAdvance{ 0 };
std::atomic<bool> g_pauseRequested{ false };
namespace gxstats
{
bool g_on = false;
thread_local bool t_gx = false;
std::atomic<uint64_t> g_counts[(int)GxCount::Count];
void Switch(GxStep, GxStep&) {}
void Restore(GxStep) {}
}

// ---------------------------------------------------------------- logging, platform
void Log_Write(int level, const std::string& s)
{
    std::lock_guard lk(fake::logMutex);
    fake::logLines.emplace_back(level, s);
}
void Fatal(const std::string& s) { throw std::runtime_error(s); }
// (the test's own folder: RENDERER_TEST_DIR when set, else a new one under the temp folder; its user/ and exe/
// folders are emptied at the start of every run)
static std::filesystem::path TestDir()
{
    const char* d = getenv("RENDERER_TEST_DIR");
    static const std::filesystem::path own = d ? std::filesystem::path(d) : NewRunFolder("recomparch_renderer_test");
    return own;
}
std::filesystem::path Platform_UserDir() { return TestDir() / "user"; }
std::filesystem::path Platform_ExeDir() { return TestDir() / "exe"; }
uint64_t Platform_TickMs()
{
    return (uint64_t)std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now().time_since_epoch()).count();
}
void Thread_SetPriority(ThreadPriority) {}
void Timebase_Freeze() {}
void Timebase_Thaw() {}
std::unique_lock<std::mutex> GX_SyncGPUFor(GameWait)
{
    static std::mutex m;
    return std::unique_lock<std::mutex>(m);
}
void Notice_Post(NoticeKind, const std::string&, const std::string&) {}
void Image_Init() {}
bool Image_SavePNG(const std::filesystem::path&, uint32_t, uint32_t, const uint32_t*) { return false; }
bool Hotkeys_TakeScreenshot(std::filesystem::path&) { return false; }
void HubLink_OnFrame() {}
void Tas_OnPresent(void (*)(const std::filesystem::path&)) {}
namespace GbaCores
{
bool Frames(std::vector<Frame>&) { return false; }
}

// ---------------------------------------------------------------- video, free look, mods, packs
bool Video_Init() { return true; }
void Video_WidescreenHack(float& x, float& y) { x = y = 1.0f; }
void FreeLook_Update() {}
void FreeLook_FovMultiplier(float& x, float& y) { x = y = 1.0f; }
void FreeLook_ApplyView(float (*)[4]) {}
GfxTexture* PostProcess_Apply(GfxTexture* src, GfxTexture*) { return src; }
bool PostProcess_DrawMaterial(const GraphicsModMaterial&, GfxTexture*, GfxTexture*, uint32_t) { return false; }
void GraphicsMods_Load(bool) {}
bool GraphicsMods_Changed(bool) { return false; }
bool GraphicsMods_WantTextureNames() { return false; }
void GraphicsMods_TextureLoaded(const std::string&) {}
bool GraphicsMods_SkipDraw(const std::string* const*, int) { return false; }
void GraphicsMods_Projection(bool, const std::string* const*, int, float (*)[4]) {}
bool GraphicsMods_BeforeEFB(uint32_t, uint32_t, uint32_t, uint32_t&, uint32_t&) { return false; }
const std::vector<const GraphicsModMaterial*>& GraphicsMods_AfterEFB(uint32_t, uint32_t, uint32_t)
{
    static const std::vector<const GraphicsModMaterial*> none;
    return none;
}
void HiRes_Init(const std::string&) {}
bool HiRes_Enabled() { return false; }
void HiRes_Shutdown() {}
GfxTexture* HiRes_Find(const uint8_t*, uint32_t, const uint8_t*, uint32_t, uint32_t, uint32_t, uint32_t, bool) { return nullptr; }
std::string HiRes_TextureName(const uint8_t*, uint32_t, const uint8_t*, uint32_t, uint32_t, uint32_t, uint32_t, bool) { return ""; }
void HiRes_Dump(const uint8_t*, uint32_t, const uint8_t*, uint32_t, uint32_t, uint32_t, uint32_t, bool, const uint32_t*) {}

// ---------------------------------------------------------------- shader generators (C3e's)
// Sources from a few fields only, so several keys share a source; numTevStages 13 makes a
// source the fake compiler rejects
std::string GenerateVertexShader(const VSKey& k) { return std::format("// vs\ncomponents {:x} texgens {}\n", k.components, k.numTexGens); }
std::string GeneratePixelShader(const PSKey& k)
{
    return std::format("// ps\nstages {} texgens {}{}\n", k.numTevStages, k.numTexGens, k.numTevStages == 13 ? " FAIL_ME" : "");
}
std::string GenerateUberVertexShader() { return "// uber vs\n"; }
std::string GenerateUberPixelShader() { return "// uber ps\n"; }
void Uber_FillVS(UberVSParams&, const VSKey&) {}
void Uber_FillPS(UberPSParams&, const PSKey&) {}
int AlphaTestPretest(uint32_t) { return -1; }

// ---------------------------------------------------------------- loaders and decoders (C3b, C3c)
// The fake layout's `size` is the component mask; the data are HostVertex structs as they are
uint32_t VertexLoader_Components(const VertexLayout& l) { return l.size; }
void VertexLoader_Decode(const VertexLayout&, const uint8_t* data, uint32_t count, HostVertex* out, std::vector<uint8_t>& skip)
{
    memcpy((void*)out, data, (size_t)count * sizeof(HostVertex));
    skip = fake::skipFlags;
}
uint32_t GXTex_BlockW(uint32_t fmt) { return fmt == TF_I4 || fmt == TF_C4 || fmt == TF_CMPR || fmt == TF_I8 || fmt == TF_IA4 || fmt == TF_C8 ? 8 : 4; }
uint32_t GXTex_BlockH(uint32_t fmt) { return fmt == TF_I4 || fmt == TF_C4 || fmt == TF_CMPR ? 8 : 4; }
uint32_t GXTex_Size(uint32_t fmt, uint32_t w, uint32_t h)
{
    const uint32_t bw = GXTex_BlockW(fmt), bh = GXTex_BlockH(fmt);
    return ((w + bw - 1) / bw) * ((h + bh - 1) / bh) * (fmt == TF_RGBA8 ? 64 : 32);
}
// "Decoding": the source bytes as they are (as many as fit), each pixel then xor the palette's
// first word, so a palette change shows
void GXTex_Decode(uint32_t* dst, const uint8_t* src, uint32_t w, uint32_t h, uint32_t fmt, const uint8_t* tlut, uint32_t)
{
    fake::decodes++;
    if (fake::recordDecodes) fake::decodeSrc.emplace_back(src, src + GXTex_Size(fmt, w, h));
    const size_t n = std::min<size_t>((size_t)w * h * 4, GXTex_Size(fmt, w, h));
    memset(dst, 0, (size_t)w * h * 4);
    memcpy(dst, src, n);
    if (tlut)
    {
        uint32_t t;
        memcpy(&t, tlut, 4);
        for (size_t i = 0; i < (size_t)w * h; i++) dst[i] ^= t;
    }
}
uint32_t GXTex_CopyTexFormat(uint32_t copyFmt) { return copyFmt <= 12 ? copyFmt & 7 : ~0u; }
void GXTex_EncodeCopy(uint8_t* dst, uint32_t bytes, uint32_t, const uint8_t*, uint32_t, uint32_t, uint32_t, uint32_t)
{
    if (fake::encodeMark && bytes) dst[0]++;   // (a RAM write the tests can place)
}
// A short write when asked (fewer items than count, the file still fine to close)
size_t TestFwrite(const void* p, size_t size, size_t count, FILE* f)
{
    if (fake::shortWrites > 0)
    {
        fake::shortWrites--;
        return fwrite(p, size, count / 2, f);
    }
    return fwrite(p, size, count, f);
}

// ---------------------------------------------------------------- the graphics backend
static GfxCaps s_caps;
const GfxCaps& Gfx_Caps() { return s_caps; }
bool Gfx_Init() { return true; }
void Gfx_ThreadDone(bool) {}
static FakeTex* MakeTex(uint32_t w, uint32_t h, uint32_t levels, GfxFormat format, uint32_t flags, uint32_t samples)
{
    FakeTex* t = new FakeTex;
    t->w = w;
    t->h = h;
    t->levels = levels;
    t->format = format;
    t->flags = flags;
    t->samples = samples;
    t->pixels.assign((size_t)w * h * 4, 0);
    t->id = fake::nextId++;
    fake::liveTextures++;
    return t;
}
void Gfx_Release(GfxTexture* t)
{
    if (!t) return;
    if (t->refs.fetch_sub(1) == 1)
    {
        fake::liveTextures--;
        delete static_cast<FakeTex*>(t);
    }
}
GfxTexture* Gfx_CreateTexture(uint32_t w, uint32_t h, uint32_t levels, GfxFormat format, uint32_t flags, const void* const* levelData)
{
    FakeTex* t = MakeTex(w, h, levels, format, flags, 1);
    if (levelData && levelData[0]) memcpy(t->pixels.data(), levelData[0], t->pixels.size());
    return t;
}
GfxTexture* Gfx_CreateMultisampled(uint32_t w, uint32_t h, GfxFormat format, uint32_t flags, uint32_t samples)
{
    return MakeTex(w, h, 1, format, flags, samples);
}
void Gfx_ResolveTexture(GfxTexture*, GfxTexture*) {}
void Gfx_UpdateTexture(GfxTexture* t, const void* data, uint32_t pitch)
{
    FakeTex* f = static_cast<FakeTex*>(t);
    for (uint32_t y = 0; y < t->h; y++) memcpy(f->pixels.data() + (size_t)y * t->w * 4, (const uint8_t*)data + (size_t)y * pitch, t->w * 4);
}
void Gfx_UploadLevels(GfxTexture* t, const void* const* levelData, uint32_t)
{
    FakeTex* f = static_cast<FakeTex*>(t);
    if (levelData && levelData[0]) memcpy(f->pixels.data(), levelData[0], f->pixels.size());
}
void Gfx_CopyTexture(GfxTexture*, uint32_t, uint32_t, GfxTexture*, uint32_t, uint32_t, uint32_t, uint32_t) {}
void Gfx_ClearColor(GfxTexture*, const float*) {}
void Gfx_ClearDepth(GfxTexture*, float) {}
bool Gfx_ReadTexture(GfxTexture* t, std::vector<uint8_t>& out, uint32_t& pitch)
{
    if (!t) return false;
    out = static_cast<FakeTex*>(t)->pixels;
    pitch = t->w * 4;
    return true;
}
GfxReadback* Gfx_CreateReadback(GfxFormat, uint32_t, uint32_t) { return new FakeReadback; }
void Gfx_StartReadback(GfxReadback* r, GfxTexture* src)
{
    FakeReadback* f = static_cast<FakeReadback*>(r);
    f->data = static_cast<FakeTex*>(src)->pixels;
    f->pitch = src->w * 4;
}
bool Gfx_MapReadback(GfxReadback* r, const uint8_t*& data, uint32_t& pitch, bool)
{
    if (!fake::readbackReady) return false;
    if (std::find(fake::notReady.begin(), fake::notReady.end(), r) != fake::notReady.end()) return false;
    FakeReadback* f = static_cast<FakeReadback*>(r);
    data = f->data.data();
    pitch = f->pitch;
    return true;
}
void Gfx_UnmapReadback(GfxReadback*) {}
void Gfx_ReleaseReadback(GfxReadback* r) { delete static_cast<FakeReadback*>(r); }
void Gfx_Kick() {}
GfxQuery* Gfx_CreateQuery() { return nullptr; }
bool Gfx_QueryResult(GfxQuery*, uint64_t& n, bool)
{
    n = 0;
    return true;
}
bool Gfx_PrecompilePipeline(const GfxPipelineDesc&) { return true; }
bool Gfx_PipelineReady(const GfxPipelineDesc&, GfxReady) { return true; }
const char* Gfx_ShaderTag(GfxStage s) { return s == GfxStage::Vertex ? "vs_t" : "ps_t"; }
bool Gfx_CompileShader(GfxStage, const std::string& hlsl, const char*, std::vector<uint8_t>& code, std::string& error)
{
    fake::compiles++;
    if (hlsl.find("FAIL_ME") != std::string::npos)
    {
        error = "fake compiler: rejected";
        return false;
    }
    code.assign(hlsl.begin(), hlsl.end());   // ("compiled" code: the source's bytes)
    return true;
}
bool Gfx_ShaderCodeValid(GfxStage, const std::vector<uint8_t>& code) { return !code.empty(); }
GfxShader* Gfx_CreateShader(GfxStage stage, std::vector<uint8_t>&) { return new GfxShader{ stage }; }
void Gfx_SetRenderTarget(GfxTexture*, GfxTexture*) {}
void Gfx_SetViewport(float, float, float, float) {}
void Gfx_SetScissor(int, int, int, int) {}
void Gfx_SetXFMemory(const void*, uint32_t) {}
void Gfx_DrawIndexed(const GfxDraw& d, const void*, uint32_t, uint32_t, const uint32_t* indices, uint32_t count)
{
    fake::drawsIndexed++;
    fake::lastDraw = d;
    fake::lastIndices.assign(indices, indices + count);
}
void Gfx_DrawQuad(const GfxDraw& d)
{
    fake::drawsQuad++;
    const uint8_t* p = (const uint8_t*)d.vsConstants;
    fake::lastQuadConstants.assign(p, p + d.vsConstantsSize);
}
void Gfx_Present(GfxTexture*, float, float, float, float, int) {}
