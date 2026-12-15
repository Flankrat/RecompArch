// SPDX-License-Identifier: GPL-2.0-only
// GX -> GPU renderer, drawing through gfx.h (the D3D11 backend, gfx_d3d11.cpp; Vulkan next).
#include "../notices.h"
#include "gx_state.h"
#include "gx_stats.h"
#include "gfx.h"
#include "shadergen.h"
#include "ubershader.h"
#include "texture_decode.h"
#include "xfb_encode.h"   // (display copies into RAM as YUYV: WriteRamCopy)
#include "vertex_loader.h"
#include "hires.h"
#include "../tas/tas.h"
#include "../input/hotkeys.h"
#include "../hub_link.h"
#include "../platform/image.h"
#include <algorithm>
#include <type_traits>
#include <chrono>
#include <thread>
#include <unordered_set>
#include <deque>
#include <condition_variable>
#include <atomic>
#include <cmath>
#include <mutex>
#include <filesystem>
#include "../config.h"
#include "../dolphin_flags.h"
#include "video.h"
#include "../kernel/memory.h"
#include "../cpu/cpu.h"   // (GuestTimeFreeze)
#include "postprocess.h"
#include "freelook.h"
#include "graphics_mods.h"
#include "../hw/hw.h"
#include "../hw/gba_core.h"
#include <optional>
#include "../log.h"
#include "../platform/platform.h"

#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <format>
#include <unordered_map>
#include <vector>

// ------------------------------------------------------------------ constants / helpers
static constexpr int EFB_W = 640, EFB_H = 528;

// A memory address in a BP register (texture, TLUT load, EFB copy): 24 bits counting
// 32-byte blocks. A GameCube ignores the upper bits (it has 24 MiB; Dolphin does the
// same). Some SDKs store the cached address (0x81...) shifted, so those bits are set:
// Melee's TLUT loads gave 0x8126C120 as 0x1926C120, past the end of memory, which crashed.
static inline uint32_t GxRamAddr(uint32_t field)
{
    uint32_t a = (field & 0xFFFFFF) << 5;
    return g_isGameCube ? a & 0x01FFFFFF : a;
}

static uint64_t Hash64(const void* data, size_t n, uint64_t seed = 0x9E3779B97F4A7C15ull)
{
    // 4 independent multiply/xorshift lanes over 32-byte blocks, then a scalar tail
    const uint8_t* p = (const uint8_t*)data;
    const uint64_t M = 0x9FB21C651E98DF25ull;
    uint64_t h0 = seed ^ (n * 0xff51afd7ed558ccdull), h1 = h0 ^ 0x2545F4914F6CDD1Dull, h2 = h0 ^ 0x632BE59BD9B4E019ull, h3 = h0 ^ 0x85EBCA77C2B2AE63ull;
    size_t i = 0;
    for (; i + 32 <= n; i += 32)
    {
        uint64_t v0, v1, v2, v3;
        memcpy(&v0, p + i, 8);
        memcpy(&v1, p + i + 8, 8);
        memcpy(&v2, p + i + 16, 8);
        memcpy(&v3, p + i + 24, 8);
        h0 = (h0 ^ v0) * M; h0 ^= h0 >> 29;
        h1 = (h1 ^ v1) * M; h1 ^= h1 >> 29;
        h2 = (h2 ^ v2) * M; h2 ^= h2 >> 29;
        h3 = (h3 ^ v3) * M; h3 ^= h3 >> 29;
    }
    uint64_t h = h0 ^ (h1 * 3) ^ (h2 * 5) ^ (h3 * 7);
    for (; i + 8 <= n; i += 8)
    {
        uint64_t v;
        memcpy(&v, p + i, 8);
        h = (h ^ v) * M;
        h ^= h >> 29;
    }
    for (; i < n; i++)
        h = (h ^ p[i]) * 0x100000001B3ull;
    h ^= h >> 32;
    h *= M;
    h ^= h >> 29;
    return h;
}

template <typename K>
struct KeyHash
{
    size_t operator()(const K& k) const { return (size_t)Hash64(&k, sizeof(K)); }
};

// Compiled shaders are cached on disk (shadercache/ in the user directory, which is next
// to the exe on Windows), keyed by a hash of the generated source, so areas seen before do
// not stutter on compilation.
static std::filesystem::path s_shaderCacheDir;   // --precompile-shaders <dir>

static std::filesystem::path ShaderCacheDir()
{
    static std::filesystem::path dir;
    if (dir.empty())
    {
        if (!s_shaderCacheDir.empty()) dir = s_shaderCacheDir;
        else dir = Platform_UserDir() / "shadercache";
        std::error_code ec;
        std::filesystem::create_directories(dir, ec);
    }
    return dir;
}

// The cache that ships with the game, when it is somewhere else (read-only, next to the
// executable in the Linux AppImage); empty when it is the one above. On Android: the
// app's shipped-shadercache folder, unpacked from the APK with its build kit
// (tools/package_android.sh, BuildKit.kt). Its compiled code saves the phone the HLSL compile of
// every shader it has (~17 ms each on a OnePlus 13, while the game waits for a new effect).
static const std::filesystem::path& ShippedShaderCacheDir()
{
    static std::filesystem::path dir = [] {
#ifdef __ANDROID__
        std::filesystem::path d = Platform_ExeDir() / "shipped-shadercache";
#else
        std::filesystem::path d = Platform_ExeDir() / "shadercache";
#endif
        std::error_code ec;
        bool same = !s_shaderCacheDir.empty() || std::filesystem::equivalent(d, ShaderCacheDir(), ec) || !std::filesystem::is_directory(d, ec);
        return same ? std::filesystem::path() : d;
    }();
    return dir;
}

// Opens a cache file for reading: the user's cache, else the shipped one (*shipped: which)
static FILE* OpenCacheFile(const std::filesystem::path& path, bool* shipped = nullptr)
{
    if (shipped) *shipped = false;
    if (FILE* f = _wfopen(path.c_str(), L"rb")) return f;
    if (ShippedShaderCacheDir().empty()) return nullptr;
    FILE* f = _wfopen((ShippedShaderCacheDir() / path.filename()).c_str(), L"rb");
    if (f && shipped) *shipped = true;
    return f;
}

static std::filesystem::path ShaderCachePath(const std::string& src, const char* target)
{
    uint64_t h = Hash64(src.data(), src.size(), 0x5ADE0001ull);
    return ShaderCacheDir() / std::format("{}_{:016x}_{:x}.cso", target, h, src.size());
}

// The first few compile failures are logged with their source, later ones by message.
// Under Wine/Proton D3DCompile is a reimplementation (vkd3d-shader), which has rejected
// generated shaders before: every draw was skipped, a black screen with audio playing.
static std::atomic<int> s_shaderFailures{ 0 };
static void LogShaderFailure(const char* target, const std::string& error, const std::string& src)
{
    int n = ++s_shaderFailures;
    if (n == 1)
        LOG_ERROR("shader compilation failed: draws that need the shader are skipped (missing graphics or a black screen)");
    if (n <= 3)
        LOG_ERROR("HLSL compile error ({}):\n{}\n---- source ----\n{}", target, error, src);
    else if (n <= 100)
        LOG_ERROR("HLSL compile error ({}, failure {}): {}", target, n, error);
}

// Writes a cache file whole or not at all: to <file>.tmp, then renamed over <file>.
static void WriteCacheFile(const std::filesystem::path& path, const std::vector<uint8_t>& code)
{
    std::filesystem::path tmp = path;
    tmp += L".tmp";
    if (FILE* f = _wfopen(tmp.c_str(), L"wb"))
    {
        bool ok = fwrite(code.data(), 1, code.size(), f) == code.size();
        ok = fclose(f) == 0 && ok;
        std::error_code ec;
        if (ok) std::filesystem::rename(tmp, path, ec);
    }
}

// A shader's code from the cache (the user's, else the shipped one), if it is there and whole
// Test aid RECOMP_COLD_SHADERS=1: a first start on a new device, to test what the shader modes do
// then (every shader and pipeline new): no compiled shaders read from the caches, no shaders or
// pipelines made ahead (the ubershaders' pipelines still are, as on a first start), no Vulkan
// pipeline cache read or written (gfx_vulkan.cpp). Shaders compiled meanwhile are still cached.
static bool ColdShaders() { static const bool c = [] { const char* e = getenv("RECOMP_COLD_SHADERS"); return e && *e == '1'; }(); return c; }

static bool LoadCachedCode(const std::string& src, GfxStage stage, std::vector<uint8_t>& code, bool* shipped = nullptr)
{
    code.clear();
    if (ColdShaders()) return false;
    if (FILE* f = OpenCacheFile(ShaderCachePath(src, Gfx_ShaderTag(stage)), shipped))
    {
        fseek(f, 0, SEEK_END);
        long n = ftell(f);
        fseek(f, 0, SEEK_SET);
        if (n > 0)
        {
            code.resize((size_t)n);
            if (fread(code.data(), 1, (size_t)n, f) != (size_t)n) code.clear();
        }
        fclose(f);
    }
    // a cut-off file counts as none: the shader is compiled again and the file rewritten
    if (!code.empty() && !Gfx_ShaderCodeValid(stage, code)) code.clear();
    return !code.empty();
}

// A shader's code: from the cache, else compiled (and cached)
static bool CompileHLSL(const std::string& src, GfxStage stage, std::vector<uint8_t>& code)
{
    if (LoadCachedCode(src, stage, code)) return true;
    std::string error;
    if (!Gfx_CompileShader(stage, src, "main", code, error))
    {
        LogShaderFailure(Gfx_ShaderTag(stage), error, src);
        return false;
    }
    WriteCacheFile(ShaderCachePath(src, Gfx_ShaderTag(stage)), code);   // replaces a cut-off one too
    return true;
}

static inline float AsFloat(uint32_t u)
{
    float f;
    memcpy(&f, &u, 4);
    return f;
}

// ------------------------------------------------------------------ device objects
static bool s_ready = false;
static GfxTexture* s_efbColor = nullptr;       // the EFB (internal resolution)
static GfxTexture* s_efbDepth = nullptr;
static GfxTexture* s_efbColorCopy = nullptr;   // a snapshot of the EFB, for redrawing the EFB from itself (format changes)
static GfxTexture* s_efbDepthCopy = nullptr;   // (the second texture those draws pass; not read)
// Anti-aliasing (Dolphin's FramebufferManager with MSAA / SSAA): the EFB's colour and depth
// have s_efbSamples samples per pixel. What reads the EFB as one value per pixel (EFB copies,
// peeks, captures) reads these resolved copies instead, made again when the EFB was drawn
// into since (Dolphin's ResolveEFBColorTexture / ResolveEFBDepthTexture).
static uint32_t s_efbSamples = 1;
static GfxTexture* s_efbColorResolved = nullptr;   // RGBA8, the samples averaged
static GfxTexture* s_efbDepthResolved = nullptr;   // R32F, the farthest sample
static bool s_efbColorStale = true, s_efbDepthStale = true;   // drawn into since they were made
static GfxShader* s_reinterpMSPS = nullptr;     // the format change, once per sample
static GfxShader* s_resolveDepthPS = nullptr;

// The EFB's textures at one size and sample count
struct EfbTargets
{
    GfxTexture *color = nullptr, *colorCopy = nullptr, *depth = nullptr, *depthCopy = nullptr;
    GfxTexture *colorResolved = nullptr, *depthResolved = nullptr;   // (multisampled only)
};
static bool MakeEFB(uint32_t w, uint32_t h, uint32_t samples, EfbTargets& t)
{
    t = {};
    // the EFB, and the snapshot a format change redraws it from (EFB copies read the EFB itself:
    // the depth snapshot is a 1x1 stand-in for the reinterpret shader's unused second texture)
    if (samples > 1)
    {
        // (the snapshot multisampled too: the format change works sample by sample)
        t.color = Gfx_CreateMultisampled(w, h, GfxFormat::RGBA8, GfxTex_RenderTarget, samples);
        t.colorCopy = Gfx_CreateMultisampled(w, h, GfxFormat::RGBA8, GfxTex_RenderTarget, samples);
        t.depth = Gfx_CreateMultisampled(w, h, GfxFormat::Depth32, GfxTex_DepthTarget, samples);
        t.colorResolved = Gfx_CreateTexture(w, h, 1, GfxFormat::RGBA8, GfxTex_RenderTarget);
        t.depthResolved = Gfx_CreateTexture(w, h, 1, GfxFormat::R32F, GfxTex_RenderTarget);
    }
    else
    {
        t.color = Gfx_CreateTexture(w, h, 1, GfxFormat::RGBA8, GfxTex_RenderTarget);
        t.colorCopy = Gfx_CreateTexture(w, h, 1, GfxFormat::RGBA8, 0);
        t.depth = Gfx_CreateTexture(w, h, 1, GfxFormat::Depth32, GfxTex_DepthTarget);
    }
    t.depthCopy = Gfx_CreateTexture(1, 1, 1, GfxFormat::Depth32, 0);
    bool ok = t.color && t.colorCopy && t.depth && t.depthCopy && (samples == 1 || (t.colorResolved && t.depthResolved));
    if (!ok)
    {
        for (GfxTexture* x : { t.color, t.colorCopy, t.depth, t.depthCopy, t.colorResolved, t.depthResolved }) Gfx_Release(x);
        t = {};
        return false;
    }
    float clear[4] = { 0, 0, 0, 0 };
    Gfx_ClearColor(t.color, clear);
    Gfx_ClearDepth(t.depth, 1.0f);
    return true;
}
static void UseEFB(const EfbTargets& t)
{
    s_efbColor = t.color;
    s_efbColorCopy = t.colorCopy;
    s_efbDepth = t.depth;
    s_efbDepthCopy = t.depthCopy;
    s_efbColorResolved = t.colorResolved;
    s_efbDepthResolved = t.depthResolved;
    s_efbColorStale = s_efbDepthStale = true;
}
// The EFB as one value per pixel (below: resolved when multisampled)
static GfxTexture* EFBColorForReading();
static GfxTexture* EFBDepthForReading();

// ------------------------------------------------------------------ stereoscopic 3D
// Dolphin's Stereoscopy (Graphics > Stereoscopy). Dolphin's EFB has two layers, one per eye, and
// a geometry shader draws every triangle into both with a horizontal offset proportional to its
// depth (GeometryShaderGen: pos.x += stereoparams[eye] * (pos.w - convergence), the offset only
// for perspective projections, GeometryShaderManager). The backends here have no layered
// targets or geometry shaders, so the same is done with two EFBs: each batch is drawn twice,
// once into each eye's EFB with that eye's offset in the vertex shader (VSConstants pixelOffset
// z / w); clears and format changes go to both; EFB copies and the XFB copy are made from both
// (an EFB copy read as a texture then gives each eye its own copy, as Dolphin's layered copies);
// what the CPU reads (peeks, copies into RAM, the bounding box) is the left eye's. The two XFB
// pictures are put side by side, one above the other, or through Dolphin's Anaglyph / Passive
// post-processing shaders when the frame is shown (StereoPresent).
// The globals above (s_efbColor ...) are the selected eye's EFB; the other eye's waits in
// s_otherEFB, and SelectEye swaps them.
static int s_stereoMode = 0;            // what the renderer runs (config.h stereoMode when it last applied it)
static int s_eye = 0;                   // the eye whose EFB the globals are
static EfbTargets s_otherEFB;           // the other eye's EFB (none while off)
static bool s_otherStale[2] = { true, true };
static void SelectEye(int eye)
{
    if (eye == s_eye || !s_otherEFB.color) return;
    EfbTargets cur{ s_efbColor, s_efbColorCopy, s_efbDepth, s_efbDepthCopy, s_efbColorResolved, s_efbDepthResolved };
    bool stale[2] = { s_efbColorStale, s_efbDepthStale };
    UseEFB(s_otherEFB);
    s_efbColorStale = s_otherStale[0];
    s_efbDepthStale = s_otherStale[1];
    s_otherEFB = cur;
    s_otherStale[0] = stale[0];
    s_otherStale[1] = stale[1];
    s_eye = eye;
}
// Runs f(eye) with each eye's EFB selected (only the left while off), then the left's again
template <class F> static void ForEachEye(F f)
{
    const int eyes = s_otherEFB.color ? 2 : 1;
    for (int e = 0; e < eyes; e++)
    {
        SelectEye(e);
        f(e);
    }
    SelectEye(0);
}
// The eye's horizontal offset and the convergence for the vertex shader (Dolphin's
// GeometryShaderManager::SetConstants: offsets only for perspective projections; its
// stereo_depth = depth x 100% x 0.00001, stereo_convergence = convergence x 100% x 0.01)
static void StereoParams(int eye, bool perspective, float& offset, float& convergence)
{
    const float depth = (float)g_config.stereoDepth * 100.0f * 0.00001f;
    offset = perspective ? ((eye == 0) != g_config.stereoSwapEyes ? -depth : depth) : 0.0f;
    // (the game's own convergence from Dolphin's settings while the setting is at its default, 20)
    const int conv = g_config.stereoConvergence == 20 && g_videoConfig.stereoConvergence >= 0 ? g_videoConfig.stereoConvergence
                                                                                              : g_config.stereoConvergence;
    convergence = (float)conv * 100.0f * 0.01f;
}

static GfxShader* s_quadVS = nullptr;
static GfxShader* s_clearPS = nullptr;
static void ApplyEfbPokes();   // the CPU's EFB pokes into the EFB (below, by EFB_Write32)
static void EfbTimingLog();    // (RECOMP_EFB_TIMING, below)
void EFB_Write32(uint32_t ea, uint32_t v);
static void EfbPokeLocked(uint32_t ea, uint32_t v);   // (a poke from the GX thread: its test aid)
static GfxShader* s_copyPS = nullptr;
static GfxShader* s_blitPS = nullptr;
static GfxShader* s_reinterpPS = nullptr;
static int s_scale = 3;
// Vertex rounding (Dolphin's VertexRounding, which its settings turn on for 25 games whose 2D
// pictures are pieced together and show seams or lines at a higher internal resolution): only
// above the native resolution, where it is needed (Dolphin's VideoConfig::UseVertexRounding)
static bool UseVertexRounding()
{
    return g_videoConfig.vertexRounding && s_scale != 1;
}
// settings that change while the game plays, applied between frames (end of this file)
static void ApplyLiveSettings();
static void ApplyStereo(bool remake = false);
static bool s_packOn = false;     // the texture pack setting the renderer has applied
static std::string s_packDir;

// The game being played (Renderer_SetGame); its shader keys and pipelines are kept per game
static std::string s_gameId;
static std::unordered_map<VSKey, GfxShader*, KeyHash<VSKey>> s_vsCache;
static std::unordered_map<PSKey, GfxShader*, KeyHash<PSKey>> s_psCache;
extern bool g_asyncShaders;
extern int g_shaderMode;
static void StartShaderWorkers();
static void StartUbershaders();
static void PreloadShaders();
static void StartPipelinesAhead();

// ------------------------------------------------------------------ TMEM (palettes)
static uint8_t s_tmem[1024 * 1024];
// TMEM for FIFO recordings (fifo_record.h): saved with the GP's state, put back on playback
uint8_t* Render_TMEM(size_t& size)
{
    size = sizeof(s_tmem);
    return s_tmem;
}

// ------------------------------------------------------------------ batch
enum class Topo { Tri, Line, Point };
// default constructor leaves the vertex uninitialised so resize() does not zero it
struct BatchVertex : HostVertex { BatchVertex() {} };
static_assert(sizeof(BatchVertex) == sizeof(HostVertex));   // (PackVertices steps by HostVertex)
static std::vector<BatchVertex> s_verts;
static std::vector<uint32_t> s_indices;
static Topo s_topo = Topo::Tri;
static VertexLayout s_batchLayout;
static uint32_t s_batchComponents = 0;
static bool s_xfDirty = true;
static std::vector<uint8_t> s_skip;
// The last normal, tangent and binormal loaded (zero before the first), for vertices without
// them: the hardware keeps them (Dolphin: VertexLoaderManager normal_cache / tangent_cache /
// binormal_cache, VertexShaderManager cached_normal ...)
static float s_cachedNormal[3], s_cachedTangent[3], s_cachedBinormal[3];
// z freeze (GenMode bit 19): the depth plane of the last triangle drawn without it, in EFB
// pixels (Dolphin: VertexManagerBase::CalculateZSlope); the frozen draws take their depth from it
static float s_zSlope[3] = { 0, 0, 0 };

// ------------------------------------------------------------------ textures
struct TexEntry
{
    GfxTexture* tex = nullptr;   // (one reference)
    uint32_t w = 0, h = 0;
    uint64_t hash = 0;
    uint32_t lastFrame = 0;
    bool efbCopy = false;
    uint64_t ramHash = 0;    // RAM content hash when an EFB copy was made
    uint32_t hashedFrame = ~0u;   // frame in which `hash` was last verified
    uint64_t sampleHash = 0;      // SampleHash of its RAM when last verified
    uint32_t ramSize = 0;
    uint64_t dataHash = 0;        // CI textures: hash of the index data alone
    uint32_t dataHashFrame = ~0u;
    uint64_t dataSample = 0;      // SampleHash of the index data when dataHash was taken
    // EFB copies read as a bigger texture than the copy (see PaddedCopy)
    uint32_t copySeq = 0;                 // which EFB copy wrote this entry last
    GfxTexture* padTex = nullptr;         // the copy in the top-left corner of the bigger size
    uint32_t padW = 0, padH = 0, padSeq = 0;
    bool pooled = false;                  // tex was made by CreateTexture: back to the pool when done
    bool arbitraryMips = false;           // its mip levels aren't shrunk copies of the top (ArbitraryMipmaps)
    // an EFB copy: the scale it was made at, across and down (its size is native x these): the
    // internal resolution's, 1, or a graphics mod's (graphics_mods.h scale)
    float copySX = 1.0f, copySY = 1.0f;
    std::string modName;                  // its name for graphics mods (only while one wants names)
    // stereoscopic 3D: an EFB copy's right-eye copy (left: tex), and its texture-size view
    GfxTexture* texR = nullptr;
    GfxTexture* padTexR = nullptr;
    uint32_t padSeqR = 0;
};
// The names of the textures the draw being set up uses, by map (GetTexture; empty: none or not
// worked out), for graphics mods' texture targets (graphics_mods.h)
static std::string s_texName[8];
// ... and, for an EFB copy made in stereo, its right eye's (nullptr: the same for both eyes)
static GfxTexture* s_texRight[8];
static std::unordered_map<uint64_t, TexEntry> s_texCache;   // key: addr | fmt | w | h (| palette slot for CI)
static std::unordered_map<uint32_t, TexEntry> s_efbCopies;   // key: dest address
static uint32_t s_frame = 0;
static std::vector<uint32_t> s_decodeBuf;

// Settings with an "auto" choice that follows Dolphin's settings for the game
// (g_videoConfig.dolphinFlags), worked out on each use so a change applies at once.
// EFB copies at the internal resolution (Graphics > Scaled EFB copies; Dolphin's EFBScaledCopy)
static bool ScaledEfbCopies()
{
    int c = g_config.scaledEfbCopies;
    return c == 1 || (c == 0 && !(g_videoConfig.dolphinFlags & DF_NO_SCALED_EFB_COPY));
}
// Hand-drawn mipmaps keep their 1x distance (Graphics > Arbitrary mipmap detection)
static bool ArbitraryMipmapsOn()
{
    int c = g_config.arbitraryMipmaps;
    return c == 1 || (c == 0 && (g_videoConfig.dolphinFlags & DF_ARBITRARY_MIPMAPS));
}

// Whether a texture's mip levels were drawn by hand rather than shrunk from the top level: games
// use such levels for effects that switch on at a distance (fog, water, the sky; Mario Galaxy's
// Observatory clouds). As Dolphin's ArbitraryMipmapDetector (TextureCacheBase.cpp): each level is
// shrunk with a 2x2 box filter (from the previous shrunk one, so the shrinking adds up) and
// compared with the next level, as the root mean square difference per channel scaled to 0..100;
// the average over the levels above 14 (Dolphin's ArbitraryMipmapDetectionThreshold default)
// means hand-drawn. levels: the decoded levels (32 bits a texel), level i of size w >> i, h >> i.
static bool DetectArbitraryMips(const std::vector<std::vector<uint32_t>>& lv, uint32_t w, uint32_t h)
{
    if (lv.size() < 2) return false;
    std::vector<uint32_t> prev, down;
    float total = 0.0f;
    uint32_t pw = w, ph = h;
    for (size_t i = 0; i + 1 < lv.size(); i++)
    {
        const uint32_t* src = i ? prev.data() : lv[i].data();
        uint32_t mw = std::max(1u, pw / 2), mh = std::max(1u, ph / 2);
        down.assign((size_t)mw * mh, 0);
        for (uint32_t y = 0; y < mh; y++)
            for (uint32_t x = 0; x < mw; x++)
            {
                // the 2x2 texels this one covers (kept inside the level at its edges)
                uint32_t x0 = std::min(x * 2, pw - 1), x1 = std::min(x * 2 + 1, pw - 1);
                uint32_t y0 = std::min(y * 2, ph - 1), y1 = std::min(y * 2 + 1, ph - 1);
                uint32_t s[4] = { src[y0 * pw + x0], src[y0 * pw + x1], src[y1 * pw + x0], src[y1 * pw + x1] };
                uint32_t out = 0;
                for (int c = 0; c < 32; c += 8)
                {
                    uint32_t sum = ((s[0] >> c) & 255) + ((s[1] >> c) & 255) + ((s[2] >> c) & 255) + ((s[3] >> c) & 255);
                    out |= ((sum + 2) / 4) << c;
                }
                down[y * mw + x] = out;
            }
        // the root mean square difference from the real next level, per channel, as 0..100
        uint64_t sum = 0;
        const std::vector<uint32_t>& next = lv[i + 1];
        for (size_t p = 0; p < down.size() && p < next.size(); p++)
            for (int c = 0; c < 32; c += 8)
            {
                int d = (int)((down[p] >> c) & 255) - (int)((next[p] >> c) & 255);
                sum += (uint64_t)(d * d);
            }
        total += std::sqrt((float)sum / (float)(down.size() * 4)) / 2.56f;
        prev.swap(down);
        pw = mw;
        ph = mh;
    }
    return total / (float)(lv.size() - 1) > 14.0f;
}

// The texture pool (Dolphin: TextureCacheBase's m_texture_pool, AllocateTexture /
// FindMatchingTextureFromPool / ReleaseToPool, TEXTURE_POOL_KILL_THRESHOLD). A texture the cache
// is done with (its contents changed, or it went unused) is kept instead of destroyed, and the
// next texture of the same size, levels and kind is filled into it (Gfx_UploadLevels) instead of
// a new one made: every animated or changed texture used to make a new GPU texture, and on phone
// drivers making one (memory, image, view) costs much more than filling one. As Dolphin's:
// - one let go this frame isn't handed out again until the next, so a texture isn't used with two
//   contents in one frame (draws recorded earlier this frame still read it)
// - one unused for 3 frames is destroyed, so the pool doesn't hold memory for long
struct PooledTex
{
    GfxTexture* tex;
    uint32_t freedFrame;   // s_frame when let go
};
static std::unordered_multimap<uint64_t, PooledTex> s_texPool;   // key: PoolKey

static uint64_t PoolKey(uint32_t w, uint32_t h, uint32_t levels, uint32_t flags)
{
    return (uint64_t)w | ((uint64_t)h << 16) | ((uint64_t)levels << 32) | ((uint64_t)flags << 40);
}

static GfxTexture* PoolTake(uint32_t w, uint32_t h, uint32_t levels, uint32_t flags)
{
    auto [b, e] = s_texPool.equal_range(PoolKey(w, h, levels, flags));
    for (auto it = b; it != e; ++it)
        if (it->second.freedFrame != s_frame)
        {
            GfxTexture* t = it->second.tex;
            s_texPool.erase(it);
            return t;
        }
    return nullptr;
}

static void PoolPut(GfxTexture* t)
{
    if (!t) return;
    // (still held elsewhere, e.g. by a batch being drawn: not reusable; let go as before)
    if (t->refs.load() != 1) { Gfx_Release(t); return; }
    s_texPool.emplace(PoolKey(t->w, t->h, t->levels, t->flags), PooledTex{ t, s_frame });
}

// once a frame: destroys what went unused for 3 frames
static void PoolCleanup()
{
    for (auto it = s_texPool.begin(); it != s_texPool.end();)
        if (s_frame - it->second.freedFrame > 3) { Gfx_Release(it->second.tex); it = s_texPool.erase(it); }
        else ++it;
}

static void PoolClear()
{
    for (auto& [k, p] : s_texPool) Gfx_Release(p.tex);
    s_texPool.clear();
}

static void ReleaseTex(TexEntry& e)
{
    if (e.pooled) PoolPut(e.tex);
    else Gfx_Release(e.tex);
    e.tex = nullptr;
    e.pooled = false;
    Gfx_Release(e.padTex);
    e.padTex = nullptr;
    e.padW = e.padH = 0;
    Gfx_Release(e.texR);
    Gfx_Release(e.padTexR);
    e.texR = e.padTexR = nullptr;
}

static void CreateTexture(TexEntry& e, uint32_t w, uint32_t h, uint32_t levels, const uint32_t* const* data, bool renderTarget)
{
    uint32_t flags = renderTarget ? GfxTex_RenderTarget : 0;
    // one from the pool, filled (a render target's contents are drawn over whole by its EFB copy)
    e.tex = PoolTake(w, h, levels, flags);
    if (e.tex)
    {
        gxstats::Count(GxCount::TexturesReused);
        if (data) Gfx_UploadLevels(e.tex, (const void* const*)data, levels);
    }
    else
    {
        gxstats::Count(GxCount::TexturesCreated);
        e.tex = Gfx_CreateTexture(w, h, levels, GfxFormat::RGBA8, flags, (const void* const*)data);
    }
    e.pooled = e.tex != nullptr;
    e.w = w;
    e.h = h;
}

static uint32_t s_copySeq = 0;   // counts EFB copies to textures

// An EFB copy read back as a texture of another size. Games copy the screen into a
// power-of-two texture (Zero Gravity: a 640x480 copy read as 1024x512, for its blur and
// heat-haze passes): the copy's row stride is set to the bigger width, so the copy fills
// the texture's top-left corner and the texture coordinates only reach 640/1024 across.
// Handing out the bare copy stretched it over the whole texture (a 1.6x bigger ghost
// image), so this keeps the copy in the top-left corner of a texture of the size read,
// refreshed whenever the copy is redone.
static GfxTexture* PaddedCopy(TexEntry& e, uint32_t w, uint32_t h, bool right = false)
{
    uint32_t pw = (uint32_t)((float)w * e.copySX), ph = (uint32_t)((float)h * e.copySY);   // (the scale the copy was made at)
    // (stereoscopic 3D: the right eye's copy has a view of its own, the same size)
    GfxTexture*& pad = right ? e.padTexR : e.padTex;
    uint32_t& padSeq = right ? e.padSeqR : e.padSeq;
    if (!pad || e.padW != pw || e.padH != ph)
    {
        Gfx_Release(pad);
        pad = Gfx_CreateTexture(pw, ph, 1, GfxFormat::RGBA8, GfxTex_RenderTarget);
        // the part outside the copy is whatever was in RAM; black is the usual case
        const float zero[4] = { 0, 0, 0, 0 };
        Gfx_ClearColor(pad, zero);
        if (!right)
        {
            e.padW = pw;
            e.padH = ph;
            Gfx_Release(e.padTexR);   // (the right eye's view is remade at the new size)
            e.padTexR = nullptr;
        }
        padSeq = 0;
    }
    if (padSeq != e.copySeq)
    {
        // copy the (scaled) EFB copy into the top-left corner, cut to the size read
        GfxTexture* src = right ? e.texR : e.tex;
        Gfx_CopyTexture(pad, 0, 0, src, 0, 0, std::min(e.w, pw), std::min(e.h, ph));
        padSeq = e.copySeq;
    }
    return pad;
}

// ------------------------------------------------------------------ init
static const char* kQuadHLSL = R"(
cbuffer U : register(b0) { float4 rect; float4 uv; float4 color; float4 params; int4 iparams; uint4 filt; float4 copyp; };
struct V { float4 pos : SV_Position; float2 uv : TEXCOORD0; };
V vsmain(uint id : SV_VertexID)
{
    float2 t = float2(id & 1, id >> 1);
    V o;
    o.pos = float4(lerp(rect.x, rect.z, t.x), lerp(rect.y, rect.w, t.y), params.x, 1);
    o.uv = lerp(uv.xy, uv.zw, t);
    return o;
}
float4 psclear(V i) : SV_Target { return color; }
Texture2D src : register(t0);
Texture2D<float> srcDepth : register(t1);
SamplerState smp : register(s0);
// One row of the copy's source, as 8-bit values: the EFB colour at uv moved by yOff rows, the
// row kept inside copyp.xy (the copy's clamp_top / clamp_bottom, else the EFB's edges).
// iparams.w: the half-size box filter (the average of the 2x2 pixels the texel covers).
uint4 SampleEFB(float2 tc, float yOff)
{
    tc.y = clamp(tc.y + yOff * copyp.z, copyp.x, copyp.y);
    float4 c = src.SampleLevel(smp, tc, 0);
    if (iparams.w != 0)
    {
        float2 d = params.zw * 0.25;
        c = (src.SampleLevel(smp, tc + float2(-d.x, -d.y), 0) + src.SampleLevel(smp, tc + float2(d.x, -d.y), 0) +
             src.SampleLevel(smp, tc + float2(-d.x, d.y), 0) + src.SampleLevel(smp, tc + float2(d.x, d.y), 0)) * 0.25;
    }
    return uint4(c * 255.0 + 0.5);
}
// EFB pokes (ApplyEfbPokes): the CPU's writes into the EFB, drawn from native-size textures
// over the whole EFB; pixels that weren't poked are discarded. params.y: the EFB's scale.
// pspokecolor: src = the poked colours, srcDepth = 1 where a colour was poked.
float4 pspokecolor(V i) : SV_Target
{
    int3 p = int3(int2(i.pos.xy / params.y), 0);
    if (srcDepth.Load(p) < 0.5) discard;
    return src.Load(p);
}
// pspokedepth: src = the poked depths (rgb: the 24-bit value, a: 1 where poked), written as
// the clears write theirs (value / 2^24)
float4 pspokedepth(V i, out float depth : SV_Depth) : SV_Target
{
    float4 t = src.Load(int3(int2(i.pos.xy / params.y), 0));
    if (t.a < 0.5) discard;
    uint3 b = uint3(t.rgb * 255.0 + 0.5);
    depth = (float)(b.r * 65536u + b.g * 256u + b.b) / 16777216.0;
    return float4(0, 0, 0, 0);
}
)";
// The EFB's pixels read as another format when the game changes it (Dolphin's
// FramebufferShaderGen::GenerateFormatConversionShader). RGBA6 is kept as x / 63 per channel,
// so RGB8 <-> RGBA6 move the same 24 bits between the two layouts; the 565 cases need nothing.
// (Also in the multisampled EFB's shaders, kQuadMSHLSL.)
static const char* kReinterpHLSL = R"(
float4 ReinterpColor(float4 v)
{
    if (iparams.x == 0)   // RGB8 -> RGBA6
    {
        int4 s8 = int4(round(v * 255.0));
        int4 d6 = int4(s8.r >> 2, ((s8.r & 3) << 4) | (s8.g >> 4), ((s8.g & 15) << 2) | (s8.b >> 6), s8.b & 63);
        return float4(d6) / 63.0;
    }
    if (iparams.x == 1)   // RGBA6 -> RGB8
    {
        int4 s6 = int4(round(v * 63.0));
        int4 d8 = int4((s6.r << 2) | (s6.g >> 4), ((s6.g & 15) << 4) | (s6.b >> 2), ((s6.b & 3) << 6) | s6.a, 255);
        return float4(d8) / 255.0;
    }
    return v;
}
)";
static const char* kQuadHLSL2 = R"(
// a texture drawn as it is, filtered (stereoscopic 3D: an eye's picture into its half)
float4 psblit(V i) : SV_Target { return src.Sample(smp, i.uv); }
float4 psreinterp(V i) : SV_Target { return ReinterpColor(src.Load(int3(i.pos.xy, 0))); }
float4 pscopy(V i) : SV_Target
{
    // iparams.x: format (16: the XFB), iparams.y: intensity (YUV), iparams.z: depth source,
    // filt.xyz: the copy filter's rows (above, this, below; 64 = unchanged), filt.w: 1 when the
    // EFB has alpha, copyp.w: 1 / gamma. As Dolphin's TextureConverterShaderGen.
    float4 c;
    if (iparams.z != 0)
    {
        float d = srcDepth.SampleLevel(smp, i.uv, 0);
        uint z = (uint)(saturate(d) * 16777215.0);
        float h = ((z >> 16) & 0xFF) / 255.0, m = ((z >> 8) & 0xFF) / 255.0, l = (z & 0xFF) / 255.0;
        c = float4(h, m, l, h);
        switch (iparams.x)
        {
        case 0: case 1: case 8: c = float4(h, h, h, h); break;          // Z4 / Z8 (high)
        case 9: c = float4(m, m, m, m); break;                           // Z8M
        case 10: c = float4(l, l, l, l); break;                          // Z8L
        case 3: c = float4(m, m, m, h); break;                           // Z16 (RA8 layout)
        case 11: case 12: c = float4(m, l, l, m); break;                 // Z16L
        default: c = float4(h, m, l, 1.0); break;                        // Z24X8
        }
        return c;
    }
    uint4 cur = SampleEFB(i.uv, 0.0);
    uint3 rows = cur.rgb * filt.y;
    if (filt.x != 0 || filt.z != 0)
        rows += SampleEFB(i.uv, -1.0).rgb * filt.x + SampleEFB(i.uv, 1.0).rgb * filt.z;
    // the coefficients sum to 64 for no change in brightness
    uint4 t = uint4(rows >> 6, filt.w != 0 ? cur.a : 255u);
    if (filt.x + filt.y + filt.z >= 128) t &= 0x1FFu;   // (the hardware's clamp wraps past 511)
    t = min(t, uint4(255, 255, 255, 255));
    if (copyp.w != 1.0)
        t = uint4(round(pow(abs(float4(t) / 255.0), float4(copyp.w, copyp.w, copyp.w, 1.0)) * 255.0));
    if (iparams.y != 0)
    {
        // RGB -> YUV, the hardware's constants (Dolphin's hardware tests); rounded from x/256
        const float4 yk = float4(66, 129, 25, 16), uk = float4(-38, -74, 112, 128), vk = float4(112, -94, -18, 128);
        float4 f = float4(t.rgb, 256);
        uint3 yuv = uint3(int3(dot(yk, f), dot(uk, f), dot(vk, f)));
        t.rgb = (yuv >> 8) + ((yuv >> 7) & 1u);
    }
    float4 o = float4(t) / 255.0;
    switch (iparams.x)
    {
    case 0: { float r = (float)(t.r & 0xF0u) / 240.0; o = float4(r, r, r, r); break; }                 // R4
    case 1: case 8: o = o.rrrr; break;                                                                // R8
    case 2: { float2 ra = float2(t.ra & 0xF0u) / 240.0; o = ra.xxxy; break; }                         // RA4
    case 3: o = o.rrra; break;                                                                        // RA8
    case 4: o = float4(float2(t.rb & 0xF8u) / 248.0, (float)(t.g & 0xFCu) / 252.0, 1.0).xzyw; break;  // RGB565
    case 5: o = float4(float3(t.rgb & 0xF8u) / 248.0, (float)(t.a & 0xE0u) / 224.0); break;           // RGB5A3
    case 7: o = o.aaaa; break;                                                                        // A8
    case 9: o = o.gggg; break;                                                                        // G8
    case 10: o = o.bbbb; break;                                                                       // B8
    case 11: o = o.rrrg; break;                                                                       // RG8
    case 12: o = o.gggb; break;                                                                       // GB8
    case 16: o.a = 1.0; break;                                                                        // the XFB
    default: break;                                                                                   // RGBA8
    }
    return o;
}
)";

// The multisampled EFB's own (MSAA, Dolphin's FramebufferShaderGen with samples > 1), with
// SAMPLES defined before it. One entry each (their t0 are different kinds of texture).
// psreinterpms: the format change once per sample (SV_SampleIndex runs the shader per sample:
// Dolphin's GenerateFormatConversionShader with "sample" input), so the bits a game stores in
// the EFB stay exact at triangle edges too.
// psresolvedepth: the EFB depth with one value per pixel, for copies and peeks: the farthest of
// its samples (Dolphin's GenerateResolveDepthPixelShader takes the minimum, on its reversed
// depth, where far is small; here far is 1).
static const char* kQuadMSHLSL = R"(
cbuffer U : register(b0) { float4 rect; float4 uv; float4 color; float4 params; int4 iparams; uint4 filt; float4 copyp; };
struct V { float4 pos : SV_Position; float2 uv : TEXCOORD0; };
#ifdef REINTERP
Texture2DMS<float4> srcMS : register(t0);
float4 psreinterpms(V i, uint s : SV_SampleIndex) : SV_Target { return ReinterpColor(srcMS.Load(int2(i.pos.xy), s)); }
#else
Texture2DMS<float> depthMS : register(t0);
float psresolvedepth(V i) : SV_Target
{
    float d = depthMS.Load(int2(i.pos.xy), 0);
    [unroll] for (int s = 1; s < SAMPLES; s++) d = max(d, depthMS.Load(int2(i.pos.xy), s));
    return d;
}
#endif
)";

// One of kQuadHLSL's entry points as a shader (the utility shaders aren't cached: tiny), or
// with samples > 1 one of kQuadMSHLSL's for that many samples
static GfxShader* QuadShader(GfxStage stage, const char* entry, uint32_t samples = 1)
{
    std::vector<uint8_t> code;
    std::string error;
    std::string src;
    if (samples > 1)
    {
        bool reinterp = strcmp(entry, "psreinterpms") == 0;
        src = std::format("#define SAMPLES {}\n{}", samples, reinterp ? "#define REINTERP 1\n" : "");
        // (the format change's ReinterpColor reads the cbuffer: after it)
        std::string ms = kQuadMSHLSL;
        size_t at = ms.find("#ifdef REINTERP");
        src += ms.substr(0, at) + (reinterp ? kReinterpHLSL : "") + ms.substr(at);
    }
    else
        src = std::string(kQuadHLSL) + kReinterpHLSL + kQuadHLSL2;
    if (!Gfx_CompileShader(stage, src, entry, code, error))
    {
        LOG_ERROR("util shader {}: {}", entry, error);
        return nullptr;
    }
    return Gfx_CreateShader(stage, code);
}

static bool InitDevice()
{
    if (!Gfx_Init()) return false;
    s_scale = g_videoConfig.internalScale;
    uint32_t w = EFB_W * s_scale, h = EFB_H * s_scale;
    // anti-aliasing (Graphics > Anti-aliasing; Dolphin's MSAA / SSAA): the EFB with this many
    // samples per pixel, as many as the backend can (test aid: RECOMP_MSAA=n)
    s_efbSamples = 1;
    uint32_t want = (uint32_t)std::clamp(g_config.msaa, 1, 8);
    // no more than Dolphin's settings give the game (MSAA = 0 or 1 for the few whose picture
    // anti-aliasing breaks; main.cpp Video_ApplyGameSettings)
    if (g_videoConfig.maxMsaa > 0 && want > (uint32_t)g_videoConfig.maxMsaa)
    {
        LOG_INFO("GX: anti-aliasing off for this game (as Dolphin's settings for it)");
        want = (uint32_t)g_videoConfig.maxMsaa;
    }
    if (const char* m = getenv("RECOMP_MSAA")) want = (uint32_t)std::clamp(atoi(m), 1, 8);
    while (s_efbSamples * 2 <= want && s_efbSamples * 2 <= Gfx_Caps().maxSamples) s_efbSamples *= 2;
    if (want > 1 && s_efbSamples < want) LOG_WARN("GX: {}x anti-aliasing asked for, {}x is the most this GPU can do", want, s_efbSamples);
    EfbTargets t;
    if (!MakeEFB(w, h, s_efbSamples, t) && s_efbSamples > 1)
    {
        LOG_WARN("GX: no multisampled EFB ({} samples): without anti-aliasing", s_efbSamples);
        s_efbSamples = 1;
        if (!MakeEFB(w, h, 1, t)) return false;
    }
    else if (!t.color) return false;
    UseEFB(t);

    s_quadVS = QuadShader(GfxStage::Vertex, "vsmain");
    s_clearPS = QuadShader(GfxStage::Pixel, "psclear");
    s_copyPS = QuadShader(GfxStage::Pixel, "pscopy");
    s_blitPS = QuadShader(GfxStage::Pixel, "psblit");
    s_reinterpPS = QuadShader(GfxStage::Pixel, "psreinterp");
    if (s_efbSamples > 1)
    {
        s_reinterpMSPS = QuadShader(GfxStage::Pixel, "psreinterpms", s_efbSamples);
        s_resolveDepthPS = QuadShader(GfxStage::Pixel, "psresolvedepth", s_efbSamples);
        if (!s_reinterpMSPS || !s_resolveDepthPS) return false;
    }
    if (!s_quadVS || !s_clearPS || !s_copyPS) return false;
    return true;
}

void Renderer_Init()
{
    // (with the backend's reason when it gave one: a player on an unsupported phone GPU got
    // only "video init failed" for every game, Sentry RECOMPARCH-X)
    if (!Video_Init()) FATAL("video init failed{}", g_videoFailReason.empty() ? "" : ": " + g_videoFailReason);
    if (!InitDevice()) FATAL("renderer init failed");
    if (g_config.texturePack) HiRes_Init(g_config.texturePackDir);
    // (test aid: RECOMP_GRAPHICS_MODS=1 turns the setting on for this run)
    if (getenv("RECOMP_GRAPHICS_MODS")) g_config.graphicsMods = true;
    GraphicsMods_Load(g_config.graphicsMods);   // (graphics_mods.h; again when they change: ApplyLiveSettings)
    ApplyStereo();   // (stereoscopic 3D from the first frame; again when it changes: ApplyLiveSettings)
    s_packOn = g_config.texturePack;
    s_packDir = g_config.texturePackDir;
    g_shaderMode = g_config.shaderMode;
    // (test aid: RECOMP_SHADER_MODE=0..3 instead of the setting, e.g. exclusive ubershaders
    // against specialized shaders on the same TAS: tools/linux/wsl_uber_compare.sh)
    if (const char* m = getenv("RECOMP_SHADER_MODE")) g_shaderMode = std::clamp(atoi(m), 0, 3);
    // (specialized: compiled on the spot; the other modes compile in the background)
    g_asyncShaders = g_shaderMode != 0;
    // per-pixel lighting: decided before any shader is made (the generators read it), so a
    // change applies at the next start (test aid: RECOMP_PIXEL_LIGHTING=0/1)
    g_pixelLighting = g_config.perPixelLighting;
    // off where Dolphin's settings turn it off for the game (EnablePixelLighting = False:
    // Resident Evil CODE: Veronica X)
    if (g_pixelLighting && (g_videoConfig.dolphinFlags & DF_NO_PIXEL_LIGHTING))
    {
        g_pixelLighting = false;
        LOG_INFO("per-pixel lighting off for this game (as Dolphin's settings for it)");
    }
    if (const char* p = getenv("RECOMP_PIXEL_LIGHTING")) g_pixelLighting = atoi(p) != 0;
    if (g_pixelLighting) LOG_INFO("per-pixel lighting on");
    // GX's depth clipping with clip distances where the backend has them (shadergen.h
    // g_gxClipDistance; test aid: RECOMP_GX_CLIP_DISTANCE=0 to compare without)
    g_gxClipDistance = Gfx_Caps().clipDistance;
    if (const char* c = getenv("RECOMP_GX_CLIP_DISTANCE")) g_gxClipDistance = g_gxClipDistance && atoi(c) != 0;
    if (!g_gxClipDistance) LOG_INFO("GX depth clipping: no clip distances on this backend (depth clamped where GX's range doesn't fit the viewport)");
    // ARM Mali's broken vector AND: the TEV inputs masked one value at a time (shadergen.h
    // g_gxScalarTevMask; test aid: RECOMP_GX_SCALAR_TEV_MASK=1 to use it on any GPU, 0 never)
    g_gxScalarTevMask = Gfx_Caps().brokenVectorBitwiseAnd;
    if (const char* c = getenv("RECOMP_GX_SCALAR_TEV_MASK")) g_gxScalarTevMask = atoi(c) != 0;
    if (g_gxScalarTevMask) LOG_INFO("TEV inputs masked one value at a time (Dolphin's BUG_BROKEN_VECTOR_BITWISE_AND: ARM Mali)");
    // anti-aliasing (InitDevice made the EFB with s_efbSamples): MSAA interpolates the pixel
    // shaders' inputs at the centroid, SSAA runs them once per sample (test aid: RECOMP_SSAA=0/1)
    bool ssaa = g_config.ssaa;
    if (const char* a = getenv("RECOMP_SSAA")) ssaa = atoi(a) != 0;
    ssaa = ssaa && s_efbSamples > 1 && Gfx_Caps().sampleShading;
    g_interpModifier = s_efbSamples == 1 ? "" : "centroid ";
    if (ssaa && Gfx_Caps().pipelineSampleShading)
    {
        // the pipeline shades each sample (Vulkan, OpenGL): every input is evaluated at the
        // sample's position then, with no modifier (centroid would move it)
        g_gfxSampleShading = true;
        g_interpModifier = "";
    }
    else if (ssaa)
    {
        // the shaders' own "sample" inputs (Microsoft's HLSL compiler; vkd3d-shader's, D3D11 on
        // Linux, doesn't know the modifier: MSAA there)
        std::vector<uint8_t> code;
        std::string error;
        const char* probe = "struct I { float4 p : SV_Position; sample float2 t : TEXCOORD0; };\n"
                            "float4 main(I i) : SV_Target { return float4(i.t, 0, 1); }\n";
        if (Gfx_CompileShader(GfxStage::Pixel, probe, "main", code, error)) g_interpModifier = "sample ";
        else
        {
            LOG_WARN("GX: SSAA isn't possible with this HLSL compiler: MSAA instead");
            ssaa = false;
        }
    }
    if (s_efbSamples > 1) LOG_INFO("GX: {}x {}", s_efbSamples, ssaa ? "SSAA" : "MSAA");
    StartShaderWorkers();
    StartUbershaders();
    s_ready = true;
    StartPipelinesAhead();   // the game's shaders and pipelines (when the game is known already: Renderer_SetGame)
}

// ------------------------------------------------------------------ state -> keys
static uint32_t BP(uint32_t r) { return g_gx.bp[r]; }

static void BuildVSKey(VSKey& k)
{
    memset(&k, 0, sizeof(k));
    k.components = s_batchComponents;
    k.numTexGens = BP(0x00) & 15;
    k.numColorChans = (BP(0x00) >> 4) & 7;
    k.dualTex = g_gx.xfregs[XF_DUALTEX] & 1;
    for (uint32_t i = 0; i < k.numTexGens && i < 8; i++)
    {
        k.texMtxInfo[i] = g_gx.xfregs[XF_TEXMTXINFO + i] & 0x3FFFE;
        if (k.dualTex) k.postMtxInfo[i] = g_gx.xfregs[XF_POSTMTXINFO + i] & 0x13F;
    }
    for (int c = 0; c < 4; c++) k.chan[c] = g_gx.xfregs[XF_COLOR0CNTRL + (c >> 1) + (c & 1) * 2] & 0x7FFF;
    // order: color0, color1, alpha0, alpha1
    k.chan[0] = g_gx.xfregs[XF_COLOR0CNTRL] & 0x7FFF;
    k.chan[1] = g_gx.xfregs[XF_COLOR1CNTRL] & 0x7FFF;
    k.chan[2] = g_gx.xfregs[XF_ALPHA0CNTRL] & 0x7FFF;
    k.chan[3] = g_gx.xfregs[XF_ALPHA1CNTRL] & 0x7FFF;
    // lighting details only matter when lighting is enabled
    for (int c = 0; c < 4; c++)
        if (!(k.chan[c] & 2)) k.chan[c] &= 0x41;
}

static uint32_t PixelFormat() { return BP(0x43) & 7; }

static GfxBlend BuildBlend();   // (below: the draw's blend state, which BuildPSKey asks about a logic op)
static void BuildPSKey(PSKey& k)
{
    memset(&k, 0, sizeof(k));
    uint32_t gen = BP(0x00);
    k.numTexGens = gen & 15;
    k.numTevStages = ((gen >> 10) & 15) + 1;
    k.numIndStages = (gen >> 16) & 7;
    for (uint32_t i = 0; i < k.numTevStages; i++)
    {
        k.colorComb[i] = BP(0xC0 + 2 * i) & 0xFFFFFF;
        k.alphaComb[i] = BP(0xC1 + 2 * i) & 0xFFFFFF;
        k.tevInd[i] = BP(0x10 + i) & 0x1FFFFF;
    }
    for (uint32_t i = 0; i < 8; i++)
    {
        k.tevOrder[i] = (i * 2 < k.numTevStages) ? BP(0x28 + i) & 0xFFFFFF : 0;
        k.ksel[i] = BP(0xF6 + i) & 0xFFFFFF;
    }
    k.indOrder = k.numIndStages ? BP(0x27) & 0xFFFFFF : 0;
    uint32_t af = BP(0xF3);
    k.alphaFunc = ((af >> 16) & 7) | (((af >> 19) & 7) << 3) | (((af >> 22) & 3) << 6);
    k.zTexType = (BP(0xF5) & 3) | (((BP(0xF5) >> 2) & 3) << 2);
    uint32_t fogc = BP(0xF1);
    uint32_t fsel = (fogc >> 21) & 7;
    k.fogType = fsel | (((fogc >> 20) & 1) << 3) | (((BP(0xE8) >> 10) & 1) << 4);
    // (Graphics > Disable fog: as fog off, Dolphin's bDisableFog in PixelShaderManager)
    if (fsel < 2 || g_config.disableFog) k.fogType = 0;
    k.pixelFormat = PixelFormat();
    // constant alpha only where alpha is written (Dolphin: pixel_shader_uid_data::useDstAlpha)
    k.dstAlphaEnable = ((BP(0x42) >> 8) & 1) && ((BP(0x41) >> 4) & 1) && k.pixelFormat == 1;
    bool zEnable = BP(0x40) & 1;
    bool zfreeze = (gen >> 19) & 1;
    // dithering: RGBA6 only (Dolphin: uid_data->dither)
    if (((BP(0x41) >> 2) & 1) && k.pixelFormat == 1) k.flags |= PSF_DITHER;
    // A z texture changes the depth only when the depth test comes after texturing (PE
    // control bit 6, "z compare before texture", off). With the early test the hardware has
    // already tested and written the polygon's own depth (Dolphin: UseLateDepthTest). Thousand-
    // Year Door resets its depth buffer with a full-screen polygon far away that also has a
    // z texture set up; applying that texture (z = 0xFF) put the depth near the eye instead,
    // and everything drawn afterwards with a depth test (its curtains) disappeared.
    bool lateZ = !((BP(0x43) >> 6) & 1) || !zEnable;
    if (!lateZ) k.zTexType &= 3;   // z texture off for this draw
    // the early test itself: Dolphin's EmulatedZ::ForcedEarly (the depth comes from the
    // rasterizer then, as Dolphin's default "fast depth")
    if (!lateZ && !zfreeze) k.flags |= PSF_EARLY_Z;
    if (zfreeze) k.flags |= PSF_ZFREEZE;
    k.perPixelDepth = (((k.zTexType >> 2) & 3) != 0 && zEnable) || (zfreeze && zEnable) ? 1 : 0;
    // games Dolphin runs with fast depth off (FastDepthCalc = False: Def Jam: Fight for NY's menu
    // text): the depth worked out again per pixel from the clip position, as the console does,
    // not the rasterizer's interpolated one (Dolphin's PixelShaderGen, where an early depth test
    // keeps the rasterizer's)
    if ((g_videoConfig.dolphinFlags & DF_NO_FAST_DEPTH) && zEnable && !(k.flags & PSF_EARLY_Z)) k.perPixelDepth = 1;
    // a logic op the backend can't do itself, approximated by blending with the shader's help
    // (BuildBlend; Dolphin LogicOpApproximationWantsShaderHelp)
    uint32_t bm = BP(0x41);
    uint32_t lop = (bm >> 12) & 15;
    if (!(bm & 1) && ((bm >> 1) & 1) && lop != 5 && !Gfx_Caps().logicOp && (lop == 0 || lop == 15 || lop == 10 || lop == 12))
        k.flags |= PSF_LOGIC_HELP | (lop << PSF_LOGIC_SHIFT);
    // a native logic op that works only on an integer target (D3D11.1): the shader writes the
    // EFB's bytes as integers (draw.uintTarget). Asked of BuildBlend itself, so the shader and
    // the blend state always agree on when the logic op is used.
    if (Gfx_Caps().logicOpUintTarget && ((bm >> 1) & 1) && BuildBlend().logicEnable) k.flags |= PSF_UINT_OUT;
    // per-pixel lighting: every pixel shader then reads the vertex shaders' extra outputs
    if (g_pixelLighting) k.flags |= PSF_PIXEL_LIGHTING;
    // the console's own texture filtering for the games Dolphin runs with FastTextureSampling
    // off (shadergen.cpp kManualSampling; FillPSConstants texMode)
    if ((g_videoConfig.dolphinFlags & DF_NO_FAST_TEXTURE_SAMPLING) && k.numTexGens) k.flags |= PSF_MANUAL_SAMPLING;
}

// ------------------------------------------------------------------ shader cache
// New shaders compile on worker threads; until one is ready, draws that need it are
// skipped (as Dolphin's asynchronous mode does) instead of stalling the GX thread for
// tens of milliseconds per shader, which hitched the game and its audio when entering
// new areas. Shaders already on disk load synchronously (fast), and every key a game has
// used is remembered so its whole set is created when it starts.
// The key lists are per game, as Dolphin's UID caches ("<game id>.uidcache"):
// shadercache/vs_keys_<game id>.bin and ps_keys_<game id>.bin. One list for every game made each
// game create every other game's shaders at start too (on Android all games share the folder,
// and the shipped list has the shaders of the games it was made with): over 3,500 shaders,
// most of them never drawn. Without a game (--precompile-shaders): vs_keys.bin, ps_keys.bin.
// (The compiled code stays shared, named by the shader source's hash.)
static std::string KeyFile(const char* kind)
{
    return s_gameId.empty() ? std::format("{}_keys.bin", kind) : std::format("{}_keys_{}.bin", kind, s_gameId);
}

template <typename K>
static void RememberKey(const char* kind, const K& k)
{
    std::filesystem::path p = ShaderCacheDir() / KeyFile(kind);
    if (FILE* f = _wfopen(p.c_str(), L"ab")) { fwrite(&k, sizeof(K), 1, f); fclose(f); }
}

struct CompileJob { GfxStage stage; std::string src; std::vector<uint8_t> key; };
struct CompileDone { GfxStage stage; std::vector<uint8_t> key; GfxShader* shader; };
static std::mutex s_compileMutex;
static std::condition_variable s_compileCv;
static std::deque<CompileJob> s_compileJobs;
static std::vector<CompileDone> s_compileDone;
static std::atomic<int> s_compilePending{ 0 };
bool g_asyncShaders = true;
int g_shaderMode = 2;   // config.h shaderMode: 0 specialized, 1 skip drawing, 2 hybrid, 3 exclusive ubershaders

static void CompileWorker()
{
    Thread_SetPriority(ThreadPriority::BelowNormal);
    for (;;)
    {
        CompileJob j;
        {
            std::unique_lock lk(s_compileMutex);
            s_compileCv.wait(lk, [] { return !s_compileJobs.empty(); });
            j = std::move(s_compileJobs.front());
            s_compileJobs.pop_front();
        }
        GfxShader* sh = nullptr;
        std::vector<uint8_t> code;
        if (CompileHLSL(j.src, j.stage, code)) sh = Gfx_CreateShader(j.stage, code);
        std::lock_guard lk(s_compileMutex);
        s_compileDone.push_back({ j.stage, std::move(j.key), sh });
    }
}

static void CollectCompiledShaders()
{
    if (s_compilePending.load() == 0) return;
    std::vector<CompileDone> done;
    {
        std::lock_guard lk(s_compileMutex);
        done.swap(s_compileDone);
    }
    for (auto& d : done)
    {
        if (d.stage == GfxStage::Vertex) { VSKey k; memcpy(&k, d.key.data(), sizeof(k)); s_vsCache[k] = d.shader; }
        else { PSKey k; memcpy(&k, d.key.data(), sizeof(k)); s_psCache[k] = d.shader; }
        s_compilePending--;
    }
}

static void StartShaderWorkers()
{
    unsigned n = std::clamp<unsigned>(std::thread::hardware_concurrency() / 2, 1, 6);
    for (unsigned i = 0; i < n; i++) std::thread(CompileWorker).detach();
}

// The ubershaders (ubershader.h): made once on a worker thread at start (several seconds the
// first time, then from the shader cache like any other), used once both are there. Made
// whatever the mode, so switching to hybrid or exclusive while playing finds them.
static std::atomic<GfxShader*> s_uberVS{ nullptr }, s_uberPS{ nullptr };

static void StartUbershaders()
{
    std::thread([] {
        std::vector<uint8_t> code;
        GfxShader* vs = CompileHLSL(GenerateUberVertexShader(), GfxStage::Vertex, code) ? Gfx_CreateShader(GfxStage::Vertex, code) : nullptr;
        GfxShader* ps = CompileHLSL(GenerateUberPixelShader(), GfxStage::Pixel, code) ? Gfx_CreateShader(GfxStage::Pixel, code) : nullptr;
        if (vs && ps)
        {
            s_uberVS = vs;
            s_uberPS = ps;
            LOG_INFO("ubershaders ready");
        }
        else
            LOG_ERROR("ubershaders: could not be made (the log above says why); new shaders are waited for or skipped");
    }).detach();
}

template <typename K>
static void QueueCompile(GfxStage stage, std::string src, const K& k)
{
    CompileJob j{ stage, std::move(src), std::vector<uint8_t>((const uint8_t*)&k, (const uint8_t*)&k + sizeof(K)) };
    s_compilePending++;
    {
        std::lock_guard lk(s_compileMutex);
        s_compileJobs.push_back(std::move(j));
    }
    s_compileCv.notify_one();
}

// A key recorded on another backend that this one can't use: a pixel shader writing integers
// for a logic op (PSF_UINT_OUT) is D3D11's alone; elsewhere that draw's key never has the flag,
// so it is never looked up and isn't made ahead (a Vulkan or OpenGL pipeline with an integer
// output into a normalized target is invalid)
static bool KeyUsableHere(const VSKey&) { return true; }
static bool KeyUsableHere(const PSKey& k)
{
    // (and one recorded with per-pixel lighting on or off when now it's the other way: its
    // inputs aren't what this run's vertex shaders give)
    return (!(k.flags & PSF_UINT_OUT) || Gfx_Caps().logicOpUintTarget) && ((k.flags & PSF_PIXEL_LIGHTING) != 0) == g_pixelLighting;
}

// Creates every shader the game's list has (KeyFile). Keys whose code is missing
// (the generator changed, or a fresh key list) are compiled in the background.
template <typename K>
static int PreloadKind(const char* kind, std::unordered_map<K, GfxShader*, KeyHash<K>>& cache, std::string (*gen)(const K&),
                       GfxStage stage)
{
    // the game's own list (the shipped one and other games' aren't created ahead: a shader of
    // theirs this game draws is made when drawn, from its compiled code on disk if it's there)
    std::filesystem::path p = ShaderCacheDir() / KeyFile(kind);
    std::vector<K> keys, unusable;
    FILE* f = _wfopen(p.c_str(), L"rb");
    if (!f) return 0;
    {
        K k;
        while (fread(&k, sizeof(K), 1, f) == 1)
        {
            if (!KeyUsableHere(k))
            {
                // kept in the list for a run that can use them (another backend, the other
                // per-pixel lighting setting)
                if (std::find(unusable.begin(), unusable.end(), k) == unusable.end()) unusable.push_back(k);
            }
            else if (!cache.count(k)) { cache[k] = nullptr; keys.push_back(k); }
        }
        fclose(f);
    }
    int n = 0, queued = 0;
    std::vector<uint8_t> code;
    for (auto& key : keys)
    {
        std::string src = gen(key);
        if (!LoadCachedCode(src, stage, code))
        {
            if (g_asyncShaders) { QueueCompile(stage, std::move(src), key); queued++; }
            else cache.erase(key);   // compiled on first use
            continue;
        }
        cache[key] = Gfx_CreateShader(stage, code);
        n++;
    }
    if (queued) LOG_INFO("shader cache: compiling {} {} shaders without cached code in the background", queued, Gfx_ShaderTag(stage));
    if (FILE* o = _wfopen(p.c_str(), L"wb"))   // rewrite without duplicates
    {
        for (auto& kv : cache) fwrite(&kv.first, sizeof(K), 1, o);
        for (auto& k : unusable) fwrite(&k, sizeof(K), 1, o);
        fclose(o);
    }
    return n;
}

static void PreloadShaders()
{
    uint64_t t0 = Platform_TickMs();
    int nv = PreloadKind("vs", s_vsCache, &GenerateVertexShader, GfxStage::Vertex);
    int np = PreloadKind("ps", s_psCache, &GeneratePixelShader, GfxStage::Pixel);
    if (nv || np) LOG_INFO("shader cache: preloaded {} vertex and {} pixel shaders of {} in {} ms", nv, np, s_gameId, Platform_TickMs() - t0);
}

// ------------------------------------------------------------------ pipelines made ahead
// Dolphin's ShaderCache keeps a file per game of every pipeline the game drew with (its
// "<game id>.uidcache": AppendGXPipelineUID), and at start makes them all on worker threads
// (CompileMissingPipelines) before the game needs them. Shaders alone aren't enough on Vulkan:
// the driver compiles the shaders again into each pipeline (a combination of shaders, blending,
// depth and culling), and that compile was the hitch the first time an effect showed. The
// pipeline cache on disk (gfx_vulkan.cpp) makes a pipeline made before quick to make again,
// but only when asked for; this asks for them at start instead of mid-game.
// shadercache/pipelines_<game id>.bin: a header, then a PipelineRecord per pipeline, in the order
// the game first drew with them (so the first scenes' are made first)
struct PipelineRecord
{
    VSKey vk;
    PSKey pk;
    GfxBlend blend;
    GfxDepth depth;
    uint8_t cull;
    uint8_t pad[3];
};
struct PipelineFileHeader { char magic[4]; uint32_t version, vsKey, psKey, record; };
static const PipelineFileHeader kPipelineHeader = { { 'R', 'P', 'I', 'P' }, 1, sizeof(VSKey), sizeof(PSKey), sizeof(PipelineRecord) };
static std::unordered_set<uint64_t> s_pipelinesSeen;   // (the recording thread's) records in the file
static std::filesystem::path s_pipelineFile;
static bool s_pipelinesStarted = false;

static uint64_t HashBytes(const void* p, size_t n)
{
    uint64_t h = 1469598103934665603ull;   // FNV-1a
    for (size_t i = 0; i < n; i++) h = (h ^ ((const uint8_t*)p)[i]) * 1099511628211ull;
    return h;
}

// The game's shaders (PreloadShaders), then its pipelines: reads the game's file, keeps what
// it has (so it isn't appended twice), and makes those pipelines on worker threads. On the thread that starts the game, before the graphics thread
// runs (the shader maps are read here, and that thread changes them)
static void StartPipelinesAhead()
{
    if (s_pipelinesStarted || s_gameId.empty() || !s_ready) return;
    s_pipelinesStarted = true;
    if (ColdShaders()) LOG_INFO("shader cache: RECOMP_COLD_SHADERS: no shaders or pipelines made ahead");
    else PreloadShaders();   // the game's shaders first: its pipelines are made from them
    s_pipelineFile = ShaderCacheDir() / std::format("pipelines_{}.bin", s_gameId);
    std::vector<PipelineRecord> records;
    std::unordered_set<uint64_t> listed;
    // a pipelines file's records (false: none, or another version's layout)
    auto read = [&](const std::filesystem::path& path, bool own) {
        FILE* f = _wfopen(path.c_str(), L"rb");
        if (!f) return false;
        PipelineFileHeader h;
        bool ok = fread(&h, sizeof(h), 1, f) == 1 && !memcmp(&h, &kPipelineHeader, sizeof(h));
        PipelineRecord r;
        while (ok && fread(&r, sizeof(r), 1, f) == 1)
        {
            uint64_t key = HashBytes(&r, sizeof(r));
            if (own) s_pipelinesSeen.insert(key);
            if (KeyUsableHere(r.pk) && listed.insert(key).second) records.push_back(r);
        }
        fclose(f);
        return ok;
    };
    // (another version's layout: started again; its pipelines are made as the game draws them)
    if (!read(s_pipelineFile, true)) std::filesystem::remove(s_pipelineFile);
    // and the ones shipped with the program for this game (data/shadercache, gathered in testing),
    // so even a game's first start has its known pipelines made ahead
    size_t own = records.size();
    if (!ShippedShaderCacheDir().empty()) read(ShippedShaderCacheDir() / std::format("pipelines_{}.bin", s_gameId), false);
    // their shaders: made by PreloadShaders when the game drew them here before; the others (the
    // shipped records' on a first start) made now from their compiled code, if there is any
    // (shipped with the program, or cached); without code, a record is left to be made when drawn
    int made = 0;
    std::vector<uint8_t> code;
    for (const PipelineRecord& r : records)
    {
        if (ColdShaders()) break;
        if (!s_vsCache.count(r.vk))
            if (LoadCachedCode(GenerateVertexShader(r.vk), GfxStage::Vertex, code)) { s_vsCache[r.vk] = Gfx_CreateShader(GfxStage::Vertex, code); made++; }
        if (!s_psCache.count(r.pk))
            if (LoadCachedCode(GeneratePixelShader(r.pk), GfxStage::Pixel, code)) { s_psCache[r.pk] = Gfx_CreateShader(GfxStage::Pixel, code); made++; }
    }
    if (records.size() > own) LOG_INFO("pipelines: {} more of {}'s shipped with the program ({} shaders made for them)", records.size() - own, s_gameId, made);
    // Hybrid (and exclusive) ubershaders: also the ubershaders' pipeline for each state the game
    // draws with (blending, depth, culling), so a draw whose own pipeline is still being made can
    // use it at once (Flush). As Dolphin, which makes its ubershader pipelines at start
    // (ShaderCache::CompileMissingPipelines with ubershaders). From every record, those without
    // compiled shaders too; made after the game's own, once the ubershaders are there
    // (StartUbershaders, a worker thread too).
    auto ubers = std::make_shared<std::vector<GfxPipelineDesc>>();
    if (g_shaderMode >= 2)
    {
        std::unordered_set<uint64_t> states;
        for (const PipelineRecord& r : records)
        {
            GfxPipelineDesc u;
            u.vs = u.ps = nullptr;   // (filled in once the ubershaders are made)
            u.blend = r.blend;
            u.depth = r.depth;
            u.cull = (GfxCull)r.cull;
            u.topology = GfxTopology::Triangles;
            u.colorFormat = (uint8_t)GfxFormat::RGBA8 + 1;
            u.depthFormat = (uint8_t)GfxFormat::Depth32 + 1;
            u.samples = (uint8_t)s_efbSamples;
            u.vertexMask = GfxVtx_All;
            u.stride = Gfx_VertexStride(GfxVtx_All);
            if (states.insert(HashBytes(&u.blend, sizeof(u.blend)) ^ HashBytes(&u.depth, sizeof(u.depth)) * 31 ^ (uint64_t)u.cull << 56).second)
                ubers->push_back(u);
        }
    }
    std::vector<GfxPipelineDesc> descs;
    for (const PipelineRecord& r : records)
    {
        if (ColdShaders()) break;
        auto v = s_vsCache.find(r.vk);
        auto p = s_psCache.find(r.pk);
        if (v == s_vsCache.end() || p == s_psCache.end() || !v->second || !p->second) continue;
        GfxPipelineDesc d;
        d.vs = v->second;
        d.ps = p->second;
        d.blend = r.blend;
        d.depth = r.depth;
        d.cull = (GfxCull)r.cull;
        d.topology = GfxTopology::Triangles;                   // (as Flush draws)
        d.colorFormat = (uint8_t)GfxFormat::RGBA8 + 1;         // the EFB's (InitDevice)
        d.depthFormat = (uint8_t)GfxFormat::Depth32 + 1;
        d.samples = (uint8_t)s_efbSamples;
        d.vertexMask = VertexMaskOf(r.vk.components);   // (as Flush sends them)
        d.stride = Gfx_VertexStride(d.vertexMask);
        descs.push_back(d);
    }
    if (descs.empty() && ubers->empty()) return;
    LOG_INFO("pipelines: making {} of {}'s pipelines ahead ({} recorded)", descs.size(), s_gameId, records.size());
    // two threads below normal priority: the game starts meanwhile, and a pipeline it needs
    // before they get to it is made on the spot as before
    auto list = std::make_shared<std::vector<GfxPipelineDesc>>(std::move(descs));
    auto next = std::make_shared<std::atomic<size_t>>(0);
    auto left = std::make_shared<std::atomic<int>>(2);
    uint64_t t0 = Platform_TickMs();
    for (int t = 0; t < 2; t++)
        std::thread([list, next, left, t0, ubers] {
            Thread_SetPriority(ThreadPriority::BelowNormal);
            for (size_t i; (i = next->fetch_add(1)) < list->size();) Gfx_PrecompilePipeline((*list)[i]);
            if (left->fetch_sub(1) != 1) return;
            LOG_INFO("pipelines: {} made ahead in {} ms", list->size(), Platform_TickMs() - t0);
            if (ubers->empty()) return;
            // the ubershaders' (waits for them to be made, up to a minute)
            for (int w = 0; w < 600 && !(s_uberVS.load() && s_uberPS.load()); w++) std::this_thread::sleep_for(std::chrono::milliseconds(100));
            GfxShader* uvs = s_uberVS.load();
            GfxShader* ups = s_uberPS.load();
            if (!uvs || !ups) return;
            uint64_t t1 = Platform_TickMs();
            for (GfxPipelineDesc& u : *ubers)
            {
                u.vs = uvs;
                u.ps = ups;
                Gfx_PrecompilePipeline(u);
            }
            LOG_INFO("pipelines: {} ubershader pipelines made ahead in {} ms", ubers->size(), Platform_TickMs() - t1);
        }).detach();
}

// The game whose pipelines to remember (main.cpp Video_ApplyGameSettings: the game, or a FIFO
// recording's); made ahead now if the renderer is up, else at the end of Renderer_Init
void Renderer_SetGame(const std::string& gameId)
{
    s_gameId = gameId;
    StartPipelinesAhead();
}

// The pipeline a draw into the EFB needs (as Flush draws: triangles, the EFB's formats)
static GfxPipelineDesc PipelineDescOf(const GfxDraw& draw, uint32_t vertexMask)
{
    GfxPipelineDesc d;
    d.vs = draw.vs;
    d.ps = draw.ps;
    d.blend = draw.blend;
    d.depth = draw.depth;
    d.cull = draw.cull;
    d.topology = draw.topology;
    d.colorFormat = (uint8_t)GfxFormat::RGBA8 + 1;   // the EFB's (InitDevice)
    d.depthFormat = (uint8_t)GfxFormat::Depth32 + 1;
    d.samples = (uint8_t)s_efbSamples;
    d.vertexMask = vertexMask;
    d.stride = Gfx_VertexStride(vertexMask);
    return d;
}

// The batch's vertices with only the parts in `mask` (gfx.h GfxVtx_*), packed: the vertex loader
// fills whole HostVertex structs (132 bytes), and most formats have a position, a normal, a
// colour and a texture coordinate or two (some 50 bytes). Sending only those, as Dolphin sends
// each format as itself, cuts the bytes copied to the GPU and read by its vertex fetch by more
// than half; on phones that bandwidth is shared with everything else. Every part is a whole
// number of 4-byte words, so a vertex is packed as a list of words gathered from HostVertex (one
// small memcpy per part per vertex cost more than the bytes it saved).
static const uint8_t* PackVertices(uint32_t mask, uint32_t& stride)
{
    stride = Gfx_VertexStride(mask);
    if (mask == GfxVtx_All) return (const uint8_t*)s_verts.data();
    static_assert(sizeof(HostVertex) % 4 == 0);
    static uint32_t wordsFor = ~0u;
    static uint8_t words[sizeof(HostVertex) / 4];   // for each word of the packed vertex: its word in HostVertex
    static uint32_t numWords = 0;
    if (wordsFor != mask)
    {
        numWords = 0;
        for (uint32_t e = 0; e < GfxVtx_Elements; e++)
            if (mask & (1u << e))
                for (uint32_t w = 0; w < Gfx_VertexElementSize(e) / 4; w++) words[numWords++] = (uint8_t)(Gfx_VertexOffset(GfxVtx_All, e) / 4 + w);
        wordsFor = mask;
    }
    static std::vector<uint32_t> packed;
    size_t n = s_verts.size();
    packed.resize(n * numWords);
    const uint32_t* src = (const uint32_t*)s_verts.data();
    uint32_t* dst = packed.data();
    for (size_t i = 0; i < n; i++, src += sizeof(HostVertex) / 4, dst += numWords)
        for (uint32_t k = 0; k < numWords; k++) dst[k] = src[words[k]];
    return (const uint8_t*)packed.data();
}

// A draw's pipeline, appended to the game's file if it's new (Dolphin's AppendGXPipelineUID)
static void RememberPipeline(const VSKey& vk, const PSKey& pk, const GfxDraw& draw)
{
    if (s_pipelineFile.empty()) return;
    PipelineRecord r;
    memset(&r, 0, sizeof(r));
    r.vk = vk;
    r.pk = pk;
    r.blend = draw.blend;
    r.depth = draw.depth;
    r.cull = (uint8_t)draw.cull;
    if (!s_pipelinesSeen.insert(HashBytes(&r, sizeof(r))).second) return;
    bool fresh = !std::filesystem::exists(s_pipelineFile);
    if (FILE* f = _wfopen(s_pipelineFile.c_str(), L"ab"))
    {
        if (fresh) fwrite(&kPipelineHeader, sizeof(kPipelineHeader), 1, f);
        fwrite(&r, sizeof(r), 1, f);
        fclose(f);
    }
}

// --precompile-shaders <dir>: compiles every key in <dir>/*_keys.bin that has no code yet,
// with no window or device. Packages ship this cache, so players never depend on the
// system's HLSL compiler for the shaders it covers (Wine's differs from Microsoft's).
template <typename K>
static int PrecompileKind(const char* file, std::string (*gen)(const K&), GfxStage stage, int& compiled)
{
    std::filesystem::path p = ShaderCacheDir() / file;
    std::vector<K> keys;
    if (FILE* f = _wfopen(p.c_str(), L"rb"))
    {
        std::unordered_map<K, int, KeyHash<K>> seen;
        K k;
        while (fread(&k, sizeof(K), 1, f) == 1)
            if (KeyUsableHere(k) && seen.emplace(k, 0).second) keys.push_back(k);
        fclose(f);
    }
    // many keys generate the same source (fields the generator ignores)
    std::vector<std::string> sources;
    {
        std::unordered_map<std::string, int> seen;
        for (auto& k : keys)
            if (std::string src = gen(k); seen.emplace(src, 0).second) sources.push_back(std::move(src));
    }
    std::atomic<size_t> next{ 0 };
    std::atomic<int> done{ 0 }, failed{ 0 };
    auto work = [&] {
        std::vector<uint8_t> code;
        for (size_t i; (i = next++) < sources.size();)
        {
            if (LoadCachedCode(sources[i], stage, code)) continue;
            if (CompileHLSL(sources[i], stage, code)) done++;
            else failed++;
        }
    };
    std::vector<std::thread> pool;
    for (unsigned t = 0; t < std::max(1u, std::thread::hardware_concurrency()); t++) pool.emplace_back(work);
    for (auto& t : pool) t.join();
    LOG_INFO("{}: {} keys, {} shaders, {} compiled, {} failed", file, keys.size(), sources.size(), done.load(), failed.load());
    if (FILE* o = _wfopen(p.c_str(), L"wb"))   // rewrite without duplicates
    {
        fwrite(keys.data(), sizeof(K), keys.size(), o);
        fclose(o);
    }
    compiled += done;
    return failed;
}

int Renderer_PrecompileShaders(const std::string& dir)
{
    s_shaderCacheDir = dir;
    int compiled = 0;
    int failed = PrecompileKind<VSKey>("vs_keys.bin", &GenerateVertexShader, GfxStage::Vertex, compiled) +
                 PrecompileKind<PSKey>("ps_keys.bin", &GeneratePixelShader, GfxStage::Pixel, compiled);
    // the ubershaders too: a published program then has them ready at its first start
    std::vector<uint8_t> code;
    for (auto [stage, src] : { std::pair{ GfxStage::Vertex, GenerateUberVertexShader() }, std::pair{ GfxStage::Pixel, GenerateUberPixelShader() } })
    {
        if (CompileHLSL(src, stage, code)) compiled++;
        else failed++;
    }
    LOG_INFO("shader cache {}: {} shaders compiled, {} failed", ShaderCacheDir().string(), compiled, failed);
    return failed;
}

template <typename K>
static GfxShader* GetShader(const K& k, std::unordered_map<K, GfxShader*, KeyHash<K>>& cache, std::string (*gen)(const K&),
                            GfxStage stage, const char* kind)
{
    auto it = cache.find(k);
    if (it != cache.end()) return it->second;   // nullptr while compiling (or failed)
    // (each step of making a new shader timed into the log: where the hitch of a new effect goes)
    using Clock = std::chrono::steady_clock;
    auto ms = [](Clock::time_point a, Clock::time_point b) { return std::chrono::duration<double, std::milli>(b - a).count(); };
    Clock::time_point t0 = Clock::now();
    std::string src = gen(k);
    RememberKey(kind, k);
    std::vector<uint8_t> code;
    gxstats::Count(GxCount::ShadersCreated);
    Clock::time_point t1 = Clock::now();
    bool shipped = false;
    bool cached = LoadCachedCode(src, stage, code, &shipped);
    Clock::time_point t2 = Clock::now();
    static int logged = 0;
    auto logTimes = [&](const char* how, Clock::time_point t3, Clock::time_point t4) {
        if (logged++ < 400)
            LOG_INFO("shader: new {} {}: source {:.1f} ms, cache {:.1f} ms, HLSL compile {:.1f} ms, made (DXBC to the backend) {:.1f} ms",
                     Gfx_ShaderTag(stage), how, ms(t0, t1), ms(t1, t2), ms(t2, t3), ms(t3, t4));
    };
    // Made here, with the game waiting (its code on disk, or compiled now: specialized shaders):
    // game time stands still meanwhile (cpu.h Timebase_Freeze: a console's GPU never stalls
    // like this, and Dolphin's emulated time doesn't move during it either)
    std::optional<GuestTimeFreeze> freeze;
    if (cached || !g_asyncShaders)
    {
        freeze.emplace();
        // (test aid: RECOMP_SHADER_STALL_MS=n makes each such shader n ms slower, as a slow PC's
        // compiler would)
        static const int stallMs = getenv("RECOMP_SHADER_STALL_MS") ? atoi(getenv("RECOMP_SHADER_STALL_MS")) : 0;
        if (stallMs > 0) std::this_thread::sleep_for(std::chrono::milliseconds(stallMs));
    }
    if (cached)
    {
        GfxShader* sh = Gfx_CreateShader(stage, code);
        logTimes(shipped ? "(code shipped with the app)" : "(cached code)", t2, Clock::now());
        return cache[k] = sh;
    }
    if (!g_asyncShaders)
    {
        std::string error;
        bool ok = Gfx_CompileShader(stage, src, "main", code, error);
        Clock::time_point t3 = Clock::now();
        if (!ok)
        {
            LogShaderFailure(Gfx_ShaderTag(stage), error, src);
            return cache[k] = nullptr;
        }
        WriteCacheFile(ShaderCachePath(src, Gfx_ShaderTag(stage)), code);
        GfxShader* sh = Gfx_CreateShader(stage, code);
        logTimes("(compiled, the game waiting)", t3, Clock::now());
        return cache[k] = sh;
    }
    cache[k] = nullptr;   // pending
    QueueCompile(stage, std::move(src), k);
    return nullptr;
}

static GfxShader* GetVS(const VSKey& k)
{
    // consecutive draws usually share state: check the previous key before hashing
    static VSKey lastKey;
    static GfxShader* lastVS = nullptr;
    if (lastVS && memcmp(&k, &lastKey, sizeof(k)) == 0) return lastVS;
    CollectCompiledShaders();
    GfxShader* vs = GetShader(k, s_vsCache, &GenerateVertexShader, GfxStage::Vertex, "vs");
    if (vs) { lastKey = k; lastVS = vs; }
    return vs;
}

static GfxShader* GetPS(const PSKey& k)
{
    static PSKey lastKey;
    static GfxShader* lastPS = nullptr;
    if (lastPS && memcmp(&k, &lastKey, sizeof(k)) == 0) return lastPS;
    CollectCompiledShaders();
    GfxShader* ps = GetShader(k, s_psCache, &GeneratePixelShader, GfxStage::Pixel, "ps");
    if (ps) { lastKey = k; lastPS = ps; }
    return ps;
}

// ------------------------------------------------------------------ fixed function state
// GX's blend mode (BP 0x41) as a backend-neutral blend state
static GfxBlend BuildBlend()
{
    uint32_t bm = BP(0x41);
    {
        static std::unordered_map<uint32_t, int> seen;
        if (seen.size() < 20 && !seen.count(bm)) { seen[bm] = 1; LOG_DEBUG("blend mode {:06x} zmode {:02x} pe {:x}", bm, BP(0x40), BP(0x43)); }
    }
    using F = GfxBlendFactor;
    uint32_t fmt = PixelFormat();
    bool hasAlpha = fmt == 1;   // RGBA6_Z24
    GfxBlend b;
    bool enable = bm & 1;
    bool logic = (bm >> 1) & 1;
    uint32_t dstF = (bm >> 5) & 7, srcF = (bm >> 8) & 7;
    bool sub = (bm >> 11) & 1;
    uint32_t logicMode = (bm >> 12) & 15;
    // An alpha test that can never pass writes no colour or alpha (only the depth, when the depth
    // test comes first): Dolphin's BlendingState::Generate (alpha_test_may_succeed)
    bool alphaMaySucceed = AlphaTestPretest(((BP(0xF3) >> 16) & 7) | (((BP(0xF3) >> 19) & 7) << 3) | (((BP(0xF3) >> 22) & 3) << 6)) != 0;
    bool colorUpd = ((bm >> 3) & 1) && alphaMaySucceed;
    bool alphaUpd = ((bm >> 4) & 1) && hasAlpha && alphaMaySucceed;
    bool dstAlpha = ((BP(0x42) >> 8) & 1) && alphaUpd;
    b.writeMask = 0;
    if (colorUpd) b.writeMask |= GfxWrite_RGB;
    if (alphaUpd) b.writeMask |= GfxWrite_A;
    auto srcColor = [&](uint32_t f) -> F {
        switch (f)
        {
        case 0: return F::Zero;
        case 1: return F::One;
        case 2: return F::DstColor;
        case 3: return F::InvDstColor;
        case 4: return F::Src1Alpha;
        case 5: return F::InvSrc1Alpha;
        case 6: return hasAlpha ? F::DstAlpha : F::One;
        default: return hasAlpha ? F::InvDstAlpha : F::Zero;
        }
    };
    auto dstColor = [&](uint32_t f) -> F {
        switch (f)
        {
        case 0: return F::Zero;
        case 1: return F::One;
        case 2: return F::SrcColor;
        case 3: return F::InvSrcColor;
        case 4: return F::Src1Alpha;
        case 5: return F::InvSrc1Alpha;
        case 6: return hasAlpha ? F::DstAlpha : F::One;
        default: return hasAlpha ? F::InvDstAlpha : F::Zero;
        }
    };
    auto toAlpha = [](F f) -> F {
        switch (f)
        {
        case F::SrcColor: return F::SrcAlpha;
        case F::InvSrcColor: return F::InvSrcAlpha;
        case F::DstColor: return F::DstAlpha;
        case F::InvDstColor: return F::InvDstAlpha;
        default: return f;
        }
    };
    if (enable)
    {
        b.enable = 1;
        if (sub)
        {
            b.srcColor = b.dstColor = F::One;
            b.colorOp = GfxBlendOp::RevSubtract;
        }
        else
        {
            b.srcColor = srcColor(srcF);
            b.dstColor = dstColor(dstF);
            b.colorOp = GfxBlendOp::Add;
        }
        b.srcAlpha = toAlpha(b.srcColor);
        b.dstAlpha = toAlpha(b.dstColor);
        b.alphaOp = b.colorOp;
    }
    else if (logic && logicMode == 5)
    {
        // no-op: nothing but the constant alpha, when it is on (Dolphin's fast path, for Kirby's
        // Return to Dreamland)
        b.writeMask = dstAlpha ? GfxWrite_A : 0;
        return b;
    }
    else if (logic && b.writeMask)
    {
        // (only when color or alpha is written: with both updates off there is nothing to
        // combine, and the plain state below writes no color; e.g. Thousand-Year Door's
        // depth-only reset polygon has a logic op set)
        // Native logic ops where the backend has them; otherwise Dolphin's approximation
        if (Gfx_Caps().logicOp)
        {
            b.logicEnable = 1;
            b.logicOp = (uint8_t)logicMode;
            return b;
        }
        struct Approx { bool enable, sub; F src, dst; };
        static const Approx kApprox[16] = {
            { false, false, F::One, F::Zero },                 // clear
            { true, false, F::DstColor, F::Zero },             // and
            { true, true, F::One, F::InvSrcColor },            // and reverse
            { false, false, F::One, F::Zero },                 // copy
            { true, true, F::DstColor, F::One },               // and inverted
            { true, false, F::Zero, F::One },                  // noop
            { true, false, F::InvDstColor, F::InvSrcColor },   // xor
            { true, false, F::InvDstColor, F::One },           // or
            { true, false, F::InvDstColor, F::InvSrcColor },   // nor
            { true, false, F::InvDstColor, F::Zero },          // equiv
            { true, false, F::InvDstColor, F::Zero },          // invert
            { true, false, F::One, F::InvDstAlpha },           // or reverse
            { false, false, F::One, F::Zero },                 // copy inverted
            { true, false, F::InvDstColor, F::One },           // or inverted
            { true, false, F::InvDstColor, F::InvSrcColor },   // nand
            { false, false, F::One, F::Zero },                 // set
        };
        const Approx& ap = kApprox[logicMode];
        if (ap.enable)
        {
            b.enable = 1;
            b.srcColor = ap.src;
            b.dstColor = ap.dst;
            b.colorOp = ap.sub ? GfxBlendOp::RevSubtract : GfxBlendOp::Add;
            b.srcAlpha = toAlpha(ap.src);
            b.dstAlpha = toAlpha(ap.dst);
            b.alphaOp = b.colorOp;
        }
    }
    // Constant alpha (BP 0x42 "dst alpha": the pixel shader writes its value as the EFB's
    // alpha) is written as it is, not blended: alpha takes ONE / ZERO whatever the colour
    // does, as Dolphin's BlendingState::Generate does (VideoCommon/RenderState.cpp). Blending
    // it left the EFB's old alpha where the constant was 0 (ONE x 0 + ONE x old), and Super
    // Mario Sunshine clears its alpha that way before drawing shadows and Mario's silhouette
    // with it: the scene's alpha stayed and darkened everything outside a box around Mario.
    if (b.enable && dstAlpha)
    {
        b.srcAlpha = F::One;
        b.dstAlpha = F::Zero;
        b.alphaOp = GfxBlendOp::Add;
    }
    return b;
}

int g_dbgNoDepth = 0, g_dbgNoCull = 0;
static GfxDepth BuildDepth()
{
    uint32_t zm = BP(0x40) & 0x1F;
    if (g_dbgNoDepth) zm &= ~1u;
    GfxDepth z;
    if (zm & 1)
    {
        z.test = 1;
        z.func = (zm >> 1) & 7;
        z.write = (zm & 0x10) ? 1 : 0;
    }
    return z;   // (off: no test, no write)
}

// GX cull mode: 1 = cull back (clockwise front), 2 = cull front
static GfxCull ToCull(uint32_t cull) { return cull == 1 ? GfxCull::Back : cull == 2 ? GfxCull::Front : GfxCull::None; }

// Settings changed (anisotropy): samplers pick it up on their next use. Render thread only.
void Renderer_ResetSamplers() {}

// (arbitraryMips: the texture's mip levels were drawn by hand, DetectArbitraryMips)
static GfxSampler BuildSampler(uint32_t mode0, uint32_t mode1, bool hasMips, bool arbitraryMips)
{
    // (wrap mode 3 behaves as clamp on hardware: Dolphin SamplerState::Generate)
    static const GfxAddress wrap[4] = { GfxAddress::Clamp, GfxAddress::Wrap, GfxAddress::Mirror, GfxAddress::Clamp };
    GfxSampler d;
    d.u = wrap[mode0 & 3];
    d.v = wrap[(mode0 >> 2) & 3];
    d.magLinear = (mode0 >> 4) & 1;
    uint32_t minF = (mode0 >> 5) & 7;
    d.minLinear = minF >= 4;
    d.mipLinear = (minF & 3) == 2;
    bool useMips = hasMips && (minF & 3) != 0;
    // Graphics > Texture filtering, as Dolphin's TextureCacheBase::GetSamplerState: force nearest
    // (min, mag and between mip levels), or force linear (between mip levels only where the game
    // uses mipmaps at all)
    // (Dolphin's settings take the forced filtering off for 74 games, whose pictures break with
    // it, such as text drawn from a font texture: ForceTextureFiltering = 0 in their files)
    const int filter = g_videoConfig.noForcedFiltering ? 0 : g_config.textureFilter;
    if (filter == 1)
        d.minLinear = d.magLinear = d.mipLinear = 0;
    else if (filter == 2)
    {
        d.minLinear = d.magLinear = 1;
        d.mipLinear = (minF & 3) != 0;
    }
    // the game's own anisotropy: 1, 2 or 4 (the fourth setting is none, as Dolphin reads it)
    uint32_t gameAniso = (mode0 >> 19) & 3;
    uint32_t aniso = gameAniso == 1 ? 2 : gameAniso == 2 ? 4 : 1;
    // user override, except for a game Dolphin's settings keep at its own (MaxAnisotropy = -1:
    // Spider-Man: Shattered Dimensions)
    if (!g_videoConfig.gameAnisotropy) aniso = std::max<uint32_t>(aniso, (uint32_t)g_config.anisotropy);
    d.anisotropy = (uint8_t)std::min(16u, aniso);
    d.lodBias = (float)(int8_t)((mode0 >> 9) & 0xFF) / 32.0f;
    // (the maximum is checked first: a minimum above it is the maximum, as Dolphin reads them)
    float maxLod = (float)((mode1 >> 8) & 0xFF) / 16.0f;
    d.minLod = useMips ? std::min((float)(mode1 & 0xFF) / 16.0f, maxLod) : 0.0f;
    d.maxLod = useMips ? maxLod : 0.0f;
    if (!useMips) d.lodBias = 0.0f;
    // Hand-drawn mip levels switch at the distance they do at 1x (Graphics > Arbitrary mipmap
    // detection; Dolphin's GetSamplerState): at a higher internal resolution the GPU would pick
    // finer levels (more pixels per texel), pushing such an effect (fog, water, sky) farther
    // away, so the bias adds log2 of the scale back; anisotropic filtering would push them away
    // too, so it is off for these textures
    if (useMips && arbitraryMips && ArbitraryMipmapsOn())
    {
        d.lodBias += std::log2((float)s_scale);
        d.anisotropy = 1;
    }
    return d;
}

// Manual texture sampling's description of a texture map's sampler (PSConstants::texMode), from
// the sampler made for it (BuildSampler: the game's filters, after the Texture filtering
// setting, and its LODs): what Dolphin's PixelShaderGen reads from its SamplerState
static int32_t s_texMode[8][4];
static void ManualSamplerMode(int m, const GfxSampler& d, uint32_t mode0)
{
    auto wrap = [](GfxAddress a) { return a == GfxAddress::Wrap ? 1 : a == GfxAddress::Mirror ? 2 : 0; };
    s_texMode[m][0] = wrap(d.u) | wrap(d.v) << 2 | d.magLinear << 4 | d.mipLinear << 5 | d.minLinear << 6 |
                      (int)((mode0 >> 8) & 1) << 7;
    s_texMode[m][1] = (int)std::lround(d.lodBias * 16.0f);
    s_texMode[m][2] = (int)std::lround(d.minLod * 16.0f);
    s_texMode[m][3] = (int)std::lround(d.maxLod * 16.0f);
}

// ------------------------------------------------------------------ texture lookup
static uint32_t TexReg(int map, uint32_t base03, uint32_t base47)
{
    return map < 4 ? BP(base03 + map) : BP(base47 + (map - 4));
}

// ------------------------------------------------------------------ TMEM texture reuse
// Dolphin's TMEM state per texture unit (VideoCommon/TMEM.cpp, used by TextureCacheBase::LoadImpl).
// On hardware a texture is read from RAM into the unit's TMEM space when it's first drawn; a
// later draw with the unit's registers unchanged uses what's still in TMEM, without reading RAM.
// When the texture fits in the TMEM space the game gave the unit (and that space doesn't overlap
// another unit's), Dolphin takes it as still there ("cached") and reuses the texture it bound
// last, even if the game has overwritten it in RAM since: Spyro: A Hero's Tail's bloom (and
// Sonic Riders and Godzilla, per Dolphin's notes) draw with textures already overwritten in RAM.
// Any change to the unit's registers, a TLUT load, a TMEM preload or GXInvalidateTexAll (BP 0x66)
// forgets it (the next draw looks the texture up again).
namespace tmem
{
enum class State : uint8_t { Invalid, Valid, Cached };
// one bank's space: cache width/height codes (TexImage1/2 bits 15-17, 18-20), byte offset, size
struct Bank
{
    uint32_t width = 0, height = 0, base = 0, size = 0;
    bool Overlaps(const Bank& o) const
    {
        if (!size || !o.size) return false;
        return (base <= o.base && base + size > o.base) || (o.base <= base && o.base + o.size > base);
    }
};
struct Unit
{
    Bank even, odd;
    State state = State::Invalid;
    bool Overlaps(const Unit& o) const
    {
        if (state == State::Invalid || o.state == State::Invalid) return false;
        return even.Overlaps(o.even) || even.Overlaps(o.odd) || odd.Overlaps(o.even) || odd.Overlaps(o.odd);
    }
};
static Unit s_unit[8];
// the texture each unit was last loaded with, and what GetTexture said of it (holds a reference)
struct Bound
{
    GfxTexture* tex = nullptr;
    GfxTexture* right = nullptr;   // (stereoscopic 3D: an EFB copy's right-eye copy)
    uint32_t w = 1, h = 1;
    bool mips = false, arbitrary = false;
    std::string name;
};
static Bound s_bound[8];

static void InvalidateAll()
{
    for (Unit& u : s_unit) u.state = State::Invalid;
}

// the texture cache emptied: no unit's texture is kept
static void Reset()
{
    InvalidateAll();
    for (Bound& b : s_bound)
    {
        Gfx_Release(b.tex);
        Gfx_Release(b.right);
        b = Bound();
    }
}

// a bank's size in bytes (Dolphin's CalculateUnitSize: the SDK's three square sizes, else a guess)
static uint32_t UnitSize(const Bank& b)
{
    if (b.width == b.height)
    {
        if (b.width == 3) return 32 * 1024;
        if (b.width == 4) return 128 * 1024;
        if (b.width == 5) return 512 * 1024;
    }
    return 512u << b.width << b.height;
}

// a texture unit register (BP 0x80-0xBF) written with a new value (Dolphin's ConfigurationChanged)
static void ConfigurationChanged(uint32_t addr, uint32_t value)
{
    uint32_t unit = (addr & 3) | ((addr & 0x20) ? 4 : 0);
    uint32_t reg = (addr & 0x1F) >> 2;   // 0 mode0, 1 mode1, 2-5 image 0-3, 6 TLUT
    if (reg > 6) return;                 // (0x9C-0x9F, 0xBC-0xBF: not a register Dolphin knows)
    Unit& u = s_unit[unit];
    u.state = State::Invalid;
    if (reg == 3) u.even = { (value >> 15) & 7, (value >> 18) & 7, (value & 0x7FFF) << 5, 0 };   // image 1: even bank
    else if (reg == 4) u.odd = { (value >> 15) & 7, (value >> 18) & 7, (value & 0x7FFF) << 5, 0 };   // image 2: odd bank
}

// a texture loaded into the unit (Dolphin's TMEM::Bind): cached if it fits in the unit's banks
static void Bind(int unit, uint32_t blocksX, uint32_t blocksY, bool mipmapped, bool is32)
{
    Unit& u = s_unit[unit];
    // every texture uses the even bank (level 0 and the other even levels)
    u.even.size = UnitSize(u.even);
    bool fits = blocksX * blocksY * 32u <= u.even.size;
    // the odd bank too when mipmapped (the odd levels) or 32-bit (RGBA8's GB halves)
    if (mipmapped || is32)
    {
        u.odd.size = UnitSize(u.odd);
        fits = fits && blocksX * blocksY * 32u <= u.odd.size;
    }
    else
        u.odd.size = 0;
    // mipmapping doubles the even bank (and a 32-bit texture's odd bank), as Dolphin takes it
    if (mipmapped)
    {
        u.even.size *= 2;
        if (is32) u.odd.size *= 2;
    }
    u.state = fits ? State::Cached : State::Valid;
}

// after a draw's textures are loaded (Dolphin's FinalizeBinds): a unit overlapping itself or
// another unit isn't cached (the other unit's load may have overwritten it)
static void FinalizeBinds(uint32_t used)
{
    for (int i = 0; i < 8; i++)
    {
        if (!(used & (1u << i))) continue;
        if (s_unit[i].even.Overlaps(s_unit[i].odd)) s_unit[i].state = State::Valid;
        for (int j = 0; j < 8; j++)
            if (j != i && s_unit[i].Overlaps(s_unit[j]))
            {
                s_unit[i].state = State::Valid;
                s_unit[j].state = State::Valid;
            }
    }
}

// a format's block size in texels (TexDecoder_GetBlockWidthInTexels / HeightInTexels)
static void BlockSize(uint32_t fmt, uint32_t& bw, uint32_t& bh)
{
    bw = bh = 4;
    if (fmt == TF_I4 || fmt == TF_C4 || fmt == TF_CMPR) bw = bh = 8;
    else if (fmt == TF_I8 || fmt == TF_IA4 || fmt == TF_C8) { bw = 8; bh = 4; }
}
}   // namespace tmem

// A quick look at whether a texture's RAM changed, for its later loads within a frame (the first
// load of the frame hashes it whole): 8-byte words spread evenly over it and its last word, as
// Dolphin checks every texture load (GetHash64 with SafeTextureCacheColorSamples words: 128 by
// default, the game's own from Dolphin's settings, 0 every byte: g_videoConfig.texSamples); a
// small texture is hashed whole
static uint64_t SampleHash(const uint8_t* p, uint32_t n)
{
    const uint32_t samples = (uint32_t)std::max(0, g_videoConfig.texSamples);
    if (samples == 0 || n <= samples * 8 * 4) return Hash64(p, n);
    const uint32_t step = (n / 8) / samples;   // (in 8-byte words)
    uint64_t h = 0x9E3779B97F4A7C15ull;
    for (uint32_t i = 0; i < samples; i++)
    {
        uint64_t v;
        memcpy(&v, p + (size_t)i * step * 8, 8);
        h = (h ^ v) * 0x100000001B3ull;
        h ^= h >> 29;
    }
    uint64_t last;
    memcpy(&last, p + n - 8, 8);
    return h ^ (last * 0x9E3779B97F4A7C15ull);
}

static bool Capturing();
static void SaveTextureBMP(GfxTexture* tex, const char* path);
static void ScreenshotIfAsked(GfxTexture* tex);
// The texture a map reads (no reference for the caller: the cache keeps it)
// (*arbitraryMips: its mip levels were drawn by hand, DetectArbitraryMips)
static GfxTexture* GetTexture(int map, uint32_t* outW, uint32_t* outH, bool* hasMips, bool* arbitraryMips)
{
    *arbitraryMips = false;
    uint32_t img0 = TexReg(map, 0x88, 0xA8);
    uint32_t img3 = TexReg(map, 0x94, 0xB4);
    uint32_t mode1 = TexReg(map, 0x84, 0xA4);
    uint32_t tlutReg = TexReg(map, 0x98, 0xB8);
    uint32_t w = (img0 & 0x3FF) + 1;
    uint32_t h = ((img0 >> 10) & 0x3FF) + 1;
    uint32_t fmt = (img0 >> 20) & 15;
    uint32_t addr = GxRamAddr(img3);
    *outW = w;
    *outH = h;
    *hasMips = false;
    s_texName[map].clear();
    s_texRight[map] = nullptr;
    // RECOMP_TEX_LOG=<frame>,<n>: the first n textures drawn with from that frame shown on (where
    // in RAM, size, format, and whether an EFB copy is there), for a picture that comes out wrong
    {
        extern uint32_t g_framesPresented;   // (the frames shown: defined further down)
        static uint32_t logFrom = 0;
        static int logLeft = [] {
            const char* e = getenv("RECOMP_TEX_LOG");
            if (!e) return 0;
            int n = 0;
            if (sscanf(e, "%u,%d", &logFrom, &n) != 2) return 0;
            return n;
        }();
        if (logLeft > 0 && g_framesPresented >= logFrom)
        {
            logLeft--;
            LOG_INFO("GX: frame {} texture {:08x} {}x{} format {}{}", g_framesPresented, addr, w, h, fmt,
                     s_efbCopies.count(addr) ? " (an EFB copy)" : "");
        }
    }

    // EFB copy at this address?
    auto ec = s_efbCopies.find(addr);
    if (ec != s_efbCopies.end())
    {
        TexEntry& e = ec->second;
        if (e.hashedFrame == s_frame || (PhysRangeOk(addr, e.ramSize) && e.ramHash == Hash64(PhysPtr(addr), e.ramSize)))
        {
            e.lastFrame = s_frame;
            e.hashedFrame = s_frame;
            // read as the size it was copied at, or as part of a bigger texture (stereoscopic 3D:
            // the right eye's copy too, for the right eye's draw)
            const bool whole = (uint32_t)((float)w * e.copySX) == e.w && (uint32_t)((float)h * e.copySY) == e.h;
            GfxTexture* left = whole ? e.tex : PaddedCopy(e, w, h);   // (first: it sets the view's size)
            if (e.texR) s_texRight[map] = whole ? e.texR : PaddedCopy(e, w, h, true);
            return left;
        }
        ReleaseTex(e);
        s_efbCopies.erase(ec);
    }

    // the mip levels: max LOD (4.4 fixed point) rounded up, as Dolphin's TextureInfo
    // ((max_lod + 0xF) / 0x10; this rounded down, so a max LOD of 1.5 lost a level), no more
    // than down to 1x1
    uint32_t maxLod = (((mode1 >> 8) & 0xFF) + 15) >> 4;
    uint32_t levels = 1;
    uint32_t mode0 = TexReg(map, 0x80, 0xA0);
    if (((mode0 >> 5) & 3) != 0 && maxLod > 0)
    {
        uint32_t lw = w, lh = h;
        while (levels <= maxLod && (lw > 1 || lh > 1))
        {
            lw = std::max(1u, lw / 2);
            lh = std::max(1u, lh / 2);
            levels++;
        }
    }
    // total encoded size
    uint32_t total = 0;
    {
        uint32_t lw = w, lh = h;
        for (uint32_t i = 0; i < levels; i++)
        {
            total += GXTex_Size(fmt, lw, lh);
            lw = std::max(1u, lw / 2);
            lh = std::max(1u, lh / 2);
        }
    }
    // A texture the game preloaded into TMEM itself (GXPreLoadEntireTexture: image 1 bit 21,
    // "cache manually managed") is read from there, not from RAM, as Dolphin's TextureInfo:
    // the even LODs one after another from the even bank's line (image 1), the odd ones from
    // the odd bank's (image 2). RGBA8's top level keeps its AR halves in the even bank and its
    // GB halves in the odd one (Render_OnBP 0x63); it is put back together as in RAM.
    const uint8_t* src;
    static std::vector<uint8_t> tmemTex;
    const bool fromTmem = (TexReg(map, 0x8C, 0xAC) >> 21) & 1;
    if (fromTmem)
    {
        uint32_t even = (TexReg(map, 0x8C, 0xAC) & 0x7FFF) * 32, odd = (TexReg(map, 0x90, 0xB0) & 0x7FFF) * 32;
        tmemTex.assign(total, 0);
        auto bank = [](uint32_t a, uint8_t* dst, uint32_t n) {
            if (a < sizeof(s_tmem)) memcpy(dst, s_tmem + a, std::min<uint32_t>(n, (uint32_t)sizeof(s_tmem) - a));
        };
        uint32_t lw = w, lh = h, off = 0, pos[2] = { even, odd };
        for (uint32_t i = 0; i < levels; i++)
        {
            uint32_t n = GXTex_Size(fmt, lw, lh);
            if (i == 0 && fmt == TF_RGBA8)
                for (uint32_t b = 0; b * 64 < n; b++)
                {
                    bank(even + b * 32, tmemTex.data() + b * 64, 32);
                    bank(odd + b * 32, tmemTex.data() + b * 64 + 32, 32);
                }
            else
                bank(pos[i & 1], tmemTex.data() + off, n);
            pos[i & 1] += n;   // (RGBA8's top level too, as Dolphin: by the level's whole size)
            off += n;
            lw = std::max(1u, lw / 2);
            lh = std::max(1u, lh / 2);
        }
        src = tmemTex.data();
        addr = 0xF0000000u | even;   // (its cache key: not a RAM address)
    }
    else
    {
        // a texture outside RAM (a corrupt address) has nothing to read: no texture
        if (!PhysRangeOk(addr, total)) return nullptr;
        src = PhysPtr(addr);
    }
    bool isCI = fmt == TF_C4 || fmt == TF_C8 || fmt == TF_C14X2;
    uint64_t key0 = (uint64_t)addr | ((uint64_t)fmt << 32) | ((uint64_t)w << 36) | ((uint64_t)h << 47) | ((uint64_t)(levels > 1) << 58) | ((uint64_t)isCI << 59);
    if (!isCI && !fromTmem && !Capturing())   // (TMEM can be reloaded within a frame)
    {
        // (verified this frame already: a sampled look at its RAM still, so a texture the game
        // rewrites between two draws of one frame is seen; Metroid Prime and Castlevania do,
        // as Dolphin's notes on its texture cache say)
        auto fast = s_texCache.find(key0);
        if (fast != s_texCache.end() && fast->second.tex && fast->second.hashedFrame == s_frame &&
            fast->second.sampleHash == SampleHash(src, total))
        {
            *hasMips = levels > 1;
            *arbitraryMips = fast->second.arbitraryMips;
            s_texName[map] = fast->second.modName;
            return fast->second.tex;
        }
    }
    uint32_t tlutOff = (tlutReg & 0x3FF) << 9;
    uint32_t tlutFmt = (tlutReg >> 10) & 3;
    uint32_t palSize = fmt == TF_C4 ? 32 : fmt == TF_C8 ? 512 : 0x8000;
    const uint8_t* pal = s_tmem + (tlutOff & (sizeof(s_tmem) - 1));
    TexEntry& first = s_texCache[key0];
    // the index data is verified once per frame; the palette (small) on every use
    uint64_t dataHash;
    // (and its later loads in the frame a sampled look, as the fast path above)
    const uint64_t ciSample = isCI ? SampleHash(src, total) : 0;
    if (isCI && first.dataHashFrame == s_frame && first.dataSample == ciSample && !Capturing())
        dataHash = first.dataHash;
    else
    {
        dataHash = Hash64(src, total);
        if (isCI)
        {
            first.dataHash = dataHash;
            first.dataHashFrame = s_frame;
            first.dataSample = ciSample;
        }
    }
    uint64_t hash = dataHash;
    if (isCI) hash = Hash64(pal, std::min<uint32_t>(palSize, (uint32_t)sizeof(s_tmem) - (tlutOff & (sizeof(s_tmem) - 1))), hash) ^ tlutFmt;
    // A palette texture drawn with more than one palette gets an entry per palette, as in
    // Dolphin's texture cache (TextureCacheBase::GetTexture keeps every entry at an address and
    // takes the one whose palette hash matches). With one entry per address, Excite Truck's
    // menu (one 512x512 C4 picture drawn with two palettes, again and again) decoded and
    // uploaded it at every draw: ~130 ms a frame, 6 fps. Up to kPalSlots palettes per address
    // (key bits 60-62; the address, format and size bits stay as they are for the EFB copy
    // invalidation); past that the one used longest ago is replaced.
    TexEntry* ep = &first;
    if (isCI)
    {
        constexpr uint64_t kPalSlots = 8;
        TexEntry* oldest = nullptr;
        TexEntry* empty = nullptr;
        ep = nullptr;
        for (uint64_t slot = 0; slot < kPalSlots && !ep; slot++)
        {
            auto it = s_texCache.find(key0 | (slot << 60));
            if (it == s_texCache.end() || !it->second.tex)
            {
                if (!empty) empty = it == s_texCache.end() ? &s_texCache[key0 | (slot << 60)] : &it->second;
                continue;
            }
            if (it->second.hash == hash) ep = &it->second;
            else if (!oldest || it->second.lastFrame < oldest->lastFrame) oldest = &it->second;
        }
        if (!ep) ep = empty ? empty : oldest;
    }
    TexEntry& e = *ep;
    e.sampleHash = SampleHash(src, total);   // (for the frame's later loads: the fast path above)

    *hasMips = levels > 1;
    if (e.tex && e.hash == hash && !Capturing())
    {
        e.lastFrame = s_frame;
        e.hashedFrame = s_frame;
        *arbitraryMips = e.arbitraryMips;
        s_texName[map] = e.modName;
        return e.tex;
    }
    ReleaseTex(e);
    e.arbitraryMips = false;   // (an HD texture's own levels are taken as they are)
    // its name, as Dolphin's texture cache works it out for graphics mods (TextureCacheBase::Load:
    // texture_info_name, and their OnTextureLoad), only while a mod acts on textures by name
    e.modName.clear();
    if (GraphicsMods_WantTextureNames())
    {
        uint32_t tOff = tlutOff & (sizeof(s_tmem) - 1);
        e.modName = HiRes_TextureName(src, GXTex_Size(fmt, w, h), s_tmem + tOff, (uint32_t)sizeof(s_tmem) - tOff, fmt, w, h,
                                      ((mode0 >> 5) & 3) != 0);
        GraphicsMods_TextureLoaded(e.modName);
    }
    s_texName[map] = e.modName;
    if (HiRes_Enabled() && !Capturing())
    {
        uint32_t tOff = tlutOff & (sizeof(s_tmem) - 1);
        if (GfxTexture* hd = HiRes_Find(src, GXTex_Size(fmt, w, h), s_tmem + tOff, (uint32_t)sizeof(s_tmem) - tOff, fmt, w, h,
                                        ((mode0 >> 5) & 3) != 0))
        {
            e.tex = hd;   // (HiRes_Find's reference)
            e.w = w;
            e.h = h;
            e.hash = hash;
            e.lastFrame = s_frame;
            e.hashedFrame = s_frame;
            return e.tex;
        }
    }
    std::vector<std::vector<uint32_t>> lv(levels);
    std::vector<const uint32_t*> ptrs(levels);
    uint32_t lw = w, lh = h, off = 0;
    for (uint32_t i = 0; i < levels; i++)
    {
        lv[i].resize(lw * lh);
        GXTex_Decode(lv[i].data(), src + off, lw, lh, fmt, pal, tlutFmt);
        ptrs[i] = lv[i].data();
        off += GXTex_Size(fmt, lw, lh);
        lw = std::max(1u, lw / 2);
        lh = std::max(1u, lh / 2);
    }
    CreateTexture(e, w, h, levels, ptrs.data(), false);
    gxstats::Count(GxCount::TexturesUploaded);
    // hand-drawn mip levels (worked out whatever the setting, so turning it on applies at once)
    e.arbitraryMips = DetectArbitraryMips(lv, w, h);
    *arbitraryMips = e.arbitraryMips;
    if (e.arbitraryMips)
    {
        static int logged = 0;
        if (logged++ < 8) LOG_INFO("GX: texture {:08x} ({}x{}, {} levels) has hand-drawn mipmaps", addr, w, h, levels);
    }
    if (g_dumpTextures)
    {
        uint32_t tOff = tlutOff & (sizeof(s_tmem) - 1);
        HiRes_Dump(src, GXTex_Size(fmt, w, h), s_tmem + tOff, (uint32_t)sizeof(s_tmem) - tOff, fmt, w, h, ((mode0 >> 5) & 3) != 0, lv[0].data());
    }
    if (Capturing())
    {
        char path[64];
        snprintf(path, sizeof(path), "tex_%08x_f%u.bmp", addr, fmt);
        FILE* f = fopen(path, "wb");
        if (f)
        {
            uint32_t rowBytes = w * 4, img = rowBytes * h;
            uint8_t hdr[54] = { 'B', 'M' };
            auto put32 = [&](int o, uint32_t v) { memcpy(hdr + o, &v, 4); };
            put32(2, 54 + img); put32(10, 54); put32(14, 40); put32(18, w); put32(22, h);
            hdr[26] = 1; hdr[28] = 32; put32(34, img);
            fwrite(hdr, 1, 54, f);
            for (int y = (int)h - 1; y >= 0; y--)
                for (uint32_t x = 0; x < w; x++)
                {
                    uint32_t c = lv[0][y * w + x];
                    uint8_t px[4] = { (uint8_t)(c >> 16), (uint8_t)(c >> 8), (uint8_t)c, (uint8_t)(c >> 24) };
                    fwrite(px, 1, 4, f);
                }
            fclose(f);
        }
    }
    {
        static int n = 0;
        if (n++ < 40) LOG_DEBUG("tex map{} addr={:08x} {}x{} fmt={} levels={} tlutfmt={}", map, addr, w, h, fmt, levels, tlutFmt);
    }
    e.hash = hash;
    e.lastFrame = s_frame;
    e.hashedFrame = s_frame;
    return e.tex;
}

// ------------------------------------------------------------------ constants
// Whether GX's depth range can be the viewport's (the host then clips to it, as GX does), as
// Dolphin's VertexShaderManager::UseVertexDepthRange in reverse: not when it is bigger than the
// depth buffer, inverted (zRange < 0, or above farZ: the backends here don't all take a
// reversed viewport range), or when the pixel shader writes the depth itself (a z texture or
// z freeze: its value must not be squeezed into the viewport's range). Those are clipped by the
// vertex shaders' clip distances, as Dolphin's (shadergen.h g_gxClipDistance: vkd3d-shader 2.0+
// for Vulkan/OpenGL; only clamped on a backend without them).
static bool s_depthInViewport = false;   // the current batch's (Flush; read by FillVSConstants)
static bool DepthRangeInViewport(const PSKey& pk)
{
    float zRange = XFFloat(0x1000 + XF_VIEWPORT + 2), farZ = XFFloat(0x1000 + XF_VIEWPORT + 5);
    return !pk.perPixelDepth && zRange >= 0.0f && zRange <= farZ && farZ <= 16777215.0f;
}

// withTextures: for a draw whose textures GetTexture has just looked up (s_texName), which
// graphics mods' projection targets may name
static void FillVSConstants(VSConstants& c, float* flipX, float* flipY, bool withTextures = false)
{
    memset(&c, 0, sizeof(c));
    const uint32_t* p = &g_gx.xfregs[XF_PROJECTION];
    float p0 = AsFloat(p[0]), p1 = AsFloat(p[1]), p2 = AsFloat(p[2]), p3 = AsFloat(p[3]), p4 = AsFloat(p[4]), p5 = AsFloat(p[5]);
    if (p[6] == 0)   // perspective
    {
        // Graphics > Widescreen hack: the 3D scene widened to the shape the picture is shown at
        // (as Dolphin's VertexShaderManager::LoadProjectionMatrix with fAspectRatioHackW/H; 2D,
        // drawn with orthographic projections, is left alone)
        float hx, hy;
        Video_WidescreenHack(hx, hy);
        // Free Look (freelook.h): its field of view scales the same terms, and its camera's
        // view goes in after the projection (proj * view), as Dolphin's LoadProjectionMatrix
        float fx, fy;
        FreeLook_FovMultiplier(fx, fy);
        p0 *= hx * fx;
        p1 *= hx * fx;
        p2 *= hy * fy;
        p3 *= hy * fy;
        float m[4][4] = { { p0, 0, p1, 0 }, { 0, p2, p3, 0 }, { 0, 0, p4, p5 }, { 0, 0, -1, 0 } };
        FreeLook_ApplyView(m);
        memcpy(c.proj, m, sizeof(m));
    }
    else
    {
        float m[4][4] = { { p0, 0, 0, p1 }, { 0, p2, 0, p3 }, { 0, 0, p4, p5 }, { 0, 0, 0, 1 } };
        memcpy(c.proj, m, sizeof(m));
    }
    // graphics mods' move and scale (graphics_mods.h), on the projection as it is now (Dolphin:
    // after LoadProjectionMatrix, so after Free Look too)
    {
        const std::string* names[8];
        for (int i = 0; i < 8; i++) names[i] = withTextures ? &s_texName[i] : nullptr;
        GraphicsMods_Projection(p[6] != 0, names, 8, c.proj);
    }
    float zRange = XFFloat(0x1000 + XF_VIEWPORT + 2);
    float farZ = XFFloat(0x1000 + XF_VIEWPORT + 5);
    c.depth[0] = farZ / 16777216.0f;
    c.depth[1] = zRange / 16777216.0f;
    if (s_depthInViewport)
    {
        // z / w from -1..0 to the host's 0..1 (o.pos.z = w * depth.x + z * depth.y); the
        // viewport's depth range then gives GX's depth (Flush, DepthRangeInViewport)
        c.depth[0] = 1.0f;
        c.depth[1] = 1.0f;
    }
    c.depth[2] = *flipX;
    c.depth[3] = *flipY;
    auto col = [](uint32_t v, int32_t* o) { o[0] = v >> 24; o[1] = (v >> 16) & 0xFF; o[2] = (v >> 8) & 0xFF; o[3] = v & 0xFF; };
    col(g_gx.xfregs[XF_AMBIENT0], c.materials[0]);
    col(g_gx.xfregs[XF_AMBIENT1], c.materials[1]);
    col(g_gx.xfregs[XF_MATERIAL0], c.materials[2]);
    col(g_gx.xfregs[XF_MATERIAL1], c.materials[3]);
    // The console samples a pixel at 7/12 of it, the host at 1/2: the geometry moves by the
    // difference, 1/12 of a render target pixel (Dolphin: VertexShaderManager's
    // pixelcentercorrection, subtracted in VertexShaderGen; its signs follow the viewport's)
    float wd = XFFloat(0x1000 + XF_VIEWPORT + 0), ht = XFFloat(0x1000 + XF_VIEWPORT + 1);
    const float correction = 7.0f / 12.0f - 0.5f;
    // (with vertex rounding, a native pixel's: Dolphin's VertexShaderManager does the same)
    const float pixScale = UseVertexRounding() ? 1.0f : (float)s_scale;
    c.pixelOffset[0] = wd != 0.0f ? -correction / (wd * pixScale) : 0.0f;
    c.pixelOffset[1] = ht != 0.0f ? -correction / (ht * pixScale) : 0.0f;
    // vertex rounding (shadergen.cpp VertexRound): on, and the viewport's size in native pixels
    if (UseVertexRounding() && wd != 0.0f && ht != 0.0f)
    {
        c.vertexRound[0] = 1.0f;
        c.vertexRound[1] = std::fabs(2.0f * wd);
        c.vertexRound[2] = std::fabs(2.0f * ht);
    }
    // a vertex without a colour: the game's MissingColorValue (RGBA) in Dolphin's settings
    uint32_t mc = g_videoConfig.missingColor;
    c.missingColor[0] = (float)(mc >> 24) / 255.0f;
    c.missingColor[1] = (float)((mc >> 16) & 0xFF) / 255.0f;
    c.missingColor[2] = (float)((mc >> 8) & 0xFF) / 255.0f;
    c.missingColor[3] = (float)(mc & 0xFF) / 255.0f;
    // lines and points (ExpandLinesPoints): Dolphin's GeometryShaderManager lineptparams /
    // texoffset. BP 0x22: line width and point size in 1/6 pixels, then the texture offsets'
    // sizes (Dolphin's LINE_PT_TEX_OFFSETS); BP 0x30 + 2i bits 18 / 19: texcoord i gets them
    static const int kLinePtTexOffsets[8] = { 0, 16, 8, 4, 2, 1, 1, 1 };
    uint32_t lp = BP(0x22);
    c.linePt[0] = 2.0f * wd;
    c.linePt[1] = -2.0f * ht;
    c.linePt[2] = (float)(lp & 0xFF) / 6.0f;
    c.linePt[3] = (float)((lp >> 8) & 0xFF) / 6.0f;
    for (int i = 0; i < 8; i++)
    {
        c.linePtTex[0] |= (int32_t)((BP(0x30 + 2 * i) >> 18) & 1) << i;
        c.linePtTex[1] |= (int32_t)((BP(0x30 + 2 * i) >> 19) & 1) << i;
    }
    c.linePtTex[2] = kLinePtTexOffsets[(lp >> 16) & 7];
    c.linePtTex[3] = kLinePtTexOffsets[(lp >> 19) & 7];
    for (int i = 0; i < 3; i++)
    {
        c.cachedNormal[i] = s_cachedNormal[i];
        c.cachedTangent[i] = s_cachedTangent[i];
        c.cachedBinormal[i] = s_cachedBinormal[i];
    }
}

static void FillPSConstants(PSConstants& c, const uint32_t* texW, const uint32_t* texH)
{
    memset(&c, 0, sizeof(c));
    for (int i = 0; i < 4; i++)
    {
        uint32_t lo = BP(0xE0 + 2 * i), hi = BP(0xE1 + 2 * i);
        auto s11 = [](uint32_t v) { return (int32_t)(v << 21) >> 21; };
        c.colors[i][0] = s11(lo & 0x7FF);
        c.colors[i][3] = s11((lo >> 12) & 0x7FF);
        c.colors[i][2] = s11(hi & 0x7FF);
        c.colors[i][1] = s11((hi >> 12) & 0x7FF);
    }
    extern int32_t g_tevKonst[4][4];
    memcpy(c.konst, g_tevKonst, sizeof(c.konst));
    uint32_t af = BP(0xF3);
    c.alphaRef[0] = af & 0xFF;
    c.alphaRef[1] = (af >> 8) & 0xFF;
    c.alphaRef[2] = BP(0x42) & 0xFF;
    for (int i = 0; i < 8; i++)
    {
        c.texDim[i][0] = texW[i];
        c.texDim[i][1] = texH[i];
        // texture coordinate i's rasterizer scale: SU_SSIZE / SU_TSIZE (BP 0x30 + 2i, 0x31 + 2i),
        // size - 1 in the low 16 bits (Dolphin: BPMemory TCInfo scale_minus_1,
        // PixelShaderManager::SetTexCoordChanged -> texdims[n].zw)
        c.texDim[i][2] = (int)(BP(0x30 + 2 * i) & 0xFFFF) + 1;
        c.texDim[i][3] = (int)(BP(0x31 + 2 * i) & 0xFFFF) + 1;
    }
    memcpy(c.texMode, s_texMode, sizeof(c.texMode));   // (manual texture sampling's samplers)
    for (int i = 0; i < 4; i++)
    {
        uint32_t ss = BP(0x25 + (i >> 1));
        uint32_t v = (i & 1) ? (ss >> 8) : ss;
        c.indTexScale[i][0] = v & 15;
        c.indTexScale[i][1] = (v >> 4) & 15;
    }
    for (int m = 0; m < 3; m++)
    {
        uint32_t ra = BP(0x06 + 3 * m), rb = BP(0x07 + 3 * m), rc = BP(0x08 + 3 * m);
        auto s11 = [](uint32_t v) { return (int32_t)(v << 21) >> 21; };
        int32_t ma = s11(ra & 0x7FF), mb = s11((ra >> 11) & 0x7FF);
        int32_t mc = s11(rb & 0x7FF), md = s11((rb >> 11) & 0x7FF);
        int32_t me = s11(rc & 0x7FF), mf = s11((rc >> 11) & 0x7FF);
        int32_t scale = (int32_t)(((ra >> 22) & 3) | (((rb >> 22) & 3) << 2) | (((rc >> 22) & 3) << 4)) - 17;
        // rows: [ma mc me], [mb md mf]
        c.indTexMtx[2 * m][0] = ma; c.indTexMtx[2 * m][1] = mc; c.indTexMtx[2 * m][2] = me; c.indTexMtx[2 * m][3] = -scale;
        c.indTexMtx[2 * m + 1][0] = mb; c.indTexMtx[2 * m + 1][1] = md; c.indTexMtx[2 * m + 1][2] = mf; c.indTexMtx[2 * m + 1][3] = -scale;
    }
    // z texture
    uint32_t ztype = BP(0xF5) & 3;
    static const int32_t zw[3][4] = { { 0, 0, 0, 1 }, { 1, 256, 0, 0 }, { 1, 256, 65536, 0 } };
    // component weights on (r,g,b,a) of the texture: u8 uses alpha? (hardware uses specific channels)
    // The weights of the texture's (unswapped) R, G, B, A: as Dolphin's
    // PixelShaderManager::SetZTextureTypeChanged. U16 is R + A * 256: an IA8 texel decodes to
    // (low byte, ..., high byte) (this had R * 256 + A, the bytes the wrong way round).
    if (ztype == 0) { c.zBias[0][0] = 0; c.zBias[0][1] = 0; c.zBias[0][2] = 0; c.zBias[0][3] = 1; }
    else if (ztype == 1) { c.zBias[0][0] = 1; c.zBias[0][1] = 0; c.zBias[0][2] = 0; c.zBias[0][3] = 256; }
    else { c.zBias[0][0] = 65536; c.zBias[0][1] = 256; c.zBias[0][2] = 1; c.zBias[0][3] = 0; }
    (void)zw;
    c.zBias[1][3] = BP(0xF4) & 0xFFFFFF;
    // fog
    uint32_t fa = BP(0xEE), fbm = BP(0xEF), fbs = BP(0xF0), fc = BP(0xF1);
    auto fogFloat = [](uint32_t v) {
        // 11-bit mantissa, 8-bit exponent, sign (s e8 m11) in 20 bits
        uint32_t m = v & 0x7FF, e = (v >> 11) & 0xFF, s = (v >> 19) & 1;
        uint32_t bits = (s << 31) | (e << 23) | (m << 12);
        float f;
        memcpy(&f, &bits, 4);
        return f;
    };
    c.fogF[0] = fogFloat(fa);
    c.fogF[1] = fogFloat(fc);
    // A and C both infinite or NaN: the hardware fogs fully or not at all (Dolphin
    // FogParams::IsNaNCase / GetA / GetC), without handing the GPU a NaN
    if (((fa >> 11) & 0xFF) == 255 && ((fc >> 11) & 0xFF) == 255)
    {
        bool aNeg = (fa >> 19) & 1, cNeg = (fc >> 19) & 1;
        c.fogF[0] = 0.0f;
        c.fogF[1] = !aNeg && !cNeg ? -INFINITY : INFINITY;
    }
    c.fogI[1] = fbm & 0xFFFFFF;
    c.fogI[3] = fbs & 31;
    uint32_t fcol = BP(0xF2);
    c.fogColor[0] = (fcol >> 16) & 0xFF;
    c.fogColor[1] = (fcol >> 8) & 0xFF;
    c.fogColor[2] = fcol & 0xFF;
    uint32_t rangeBase = BP(0xE8);
    float vpw = 2.0f * XFFloat(0x1000 + XF_VIEWPORT);
    if ((rangeBase >> 10) & 1)
    {
        int center = (int)(rangeBase & 0x3FF) - 342;
        float ssc = vpw != 0.0f ? center / vpw : 0.5f;
        c.fogF[2] = ssc * 2.0f - 1.0f;
        c.fogF[3] = vpw * (float)s_scale;
        for (int i = 0; i < 5; i++)
        {
            uint32_t r = BP(0xE9 + i);
            c.fogRange[(2 * i) / 4][(2 * i) % 4] = (float)((r >> 12) & 0xFFF) / 256.0f * 4.0f;           // LO
            c.fogRange[(2 * i + 1) / 4][(2 * i + 1) % 4] = (float)(r & 0xFFF) / 256.0f * 4.0f;           // HI
        }
    }
    else
    {
        c.fogF[2] = 0.0f;
        c.fogF[3] = 1.0f;
    }
    c.depthParams[0] = XFFloat(0x1000 + XF_VIEWPORT + 5);
    c.depthParams[1] = XFFloat(0x1000 + XF_VIEWPORT + 2);
    c.zSlope[0] = s_zSlope[0];
    c.zSlope[1] = s_zSlope[1];
    c.zSlope[2] = s_zSlope[2];
    c.efbScale[0] = c.efbScale[1] = 1.0f / (float)s_scale;
}

int32_t g_tevKonst[4][4];
uint32_t g_framesPresented = 0;
uint32_t g_captureFrame = 0;     // frame number to log every draw of (0 = off)
static FILE* s_capture = nullptr;
static bool Capturing() { return g_captureFrame && g_framesPresented + 1 == g_captureFrame; }
static void CaptureLog(const std::string& line)
{
    if (!s_capture) s_capture = fopen("capture.txt", "w");
    if (s_capture) { fputs(line.c_str(), s_capture); fputc(10, s_capture); fflush(s_capture); }
}

static bool s_targetIsEFB = false;   // draws go into the EFB (its resolved copies then go stale)
static void SetEFBTarget()
{
    Gfx_SetRenderTarget(s_efbColor, s_efbDepth);
    s_targetIsEFB = true;
}
// any other target (EFB copies, the XFB, the resolved EFB)
static void SetTarget(GfxTexture* color, GfxTexture* depth)
{
    Gfx_SetRenderTarget(color, depth);
    s_targetIsEFB = false;
}
static inline void DrawingIntoEFB()
{
    if (s_targetIsEFB) s_efbColorStale = s_efbDepthStale = true;
}

// ------------------------------------------------------------------ flush
static uint32_t s_drawCalls = 0;

// ------------------------------------------------------------------ bounding box
// The pixel engine keeps a rectangle around every pixel drawn since the game last reset it
// (BP 0x55/0x56, GXClearBoundingBox); the game reads it back from PE 0x10-0x16
// (GXReadBoundingBox). Paper Mario: The Thousand-Year Door draws a model off screen, reads
// the rectangle and copies just that part of the EFB to a texture (offscreen entries: the
// Rogueport boat that flips around). The rectangle here is the screen bounds of the
// batches' vertices, clipped to the scissor box: a little larger than the drawn pixels can
// be, which only copies a bit more. Like Dolphin, reading it stops the tracking until the
// next reset. Written on the GX thread, read on the CPU thread (after a draw sync).
static std::atomic<bool> s_bboxActive{ false };
static std::atomic<int> s_bbox[4] = { 0x3FF, 0, 0x3FF, 0 };   // left, right, top, bottom

static void BBoxReset(uint32_t reg, uint32_t v)
{
    int i = reg == 0x55 ? 0 : 2;   // 0x55: left/right, 0x56: top/bottom
    s_bbox[i] = (int)(v & 0x3FF);
    s_bbox[i + 1] = (int)((v >> 10) & 0x3FF);
    s_bboxActive = true;
}

static void BBoxGrow(int& v, int x, bool isMax)
{
    if (isMax ? x > v : x < v) v = x;
}

// widens the rectangle by the batch in s_verts (screen = viewport math of GX:
// xOrig - offset + ndc * wd, yOrig - offset + ndc * ht), clipped to the scissor box
static void BBoxAddBatch(float xOrig, float yOrig, float wd, float ht, float xoff, float yoff, int sx0, int sy0, int sx1, int sy1)
{
    const uint32_t* pp = &g_gx.xfregs[XF_PROJECTION];
    bool ortho = g_gx.xfregs[XF_PROJECTION + 6] != 0;
    float x0 = 1e9f, x1 = -1e9f, y0 = 1e9f, y1 = -1e9f;
    bool behind = false;
    for (auto& v : s_verts)
    {
        uint32_t m = (v.mtx[0] & 0xFF) * 4;
        float e[3];
        for (int r = 0; r < 3; r++)
            e[r] = XFFloat(m + r * 4) * v.pos[0] + XFFloat(m + r * 4 + 1) * v.pos[1] + XFFloat(m + r * 4 + 2) * v.pos[2] + XFFloat(m + r * 4 + 3);
        float w = ortho ? 1.0f : -e[2];
        if (w <= 1e-6f) { behind = true; continue; }   // crosses the eye plane: any part of the screen
        float cx = AsFloat(pp[0]) * e[0] + (ortho ? AsFloat(pp[1]) : AsFloat(pp[1]) * e[2]);
        float cy = AsFloat(pp[2]) * e[1] + (ortho ? AsFloat(pp[3]) : AsFloat(pp[3]) * e[2]);
        float sx = xOrig - xoff + cx / w * wd, sy = yOrig - yoff + cy / w * ht;
        x0 = std::min(x0, sx); x1 = std::max(x1, sx); y0 = std::min(y0, sy); y1 = std::max(y1, sy);
    }
    if (behind) { x0 = (float)sx0; y0 = (float)sy0; x1 = (float)sx1; y1 = (float)sy1; }
    if (x0 > x1 || y0 > y1) return;
    int l = std::max(sx0, (int)std::floor(x0)), r = std::min(sx1 - 1, (int)std::ceil(x1));
    int t = std::max(sy0, (int)std::floor(y0)), b = std::min(sy1 - 1, (int)std::ceil(y1));
    if (l > r || t > b) return;   // nothing inside the scissor box
    int cur[4] = { s_bbox[0], s_bbox[1], s_bbox[2], s_bbox[3] };
    BBoxGrow(cur[0], l, false); BBoxGrow(cur[1], r, true); BBoxGrow(cur[2], t, false); BBoxGrow(cur[3], b, true);
    for (int i = 0; i < 4; i++) s_bbox[i] = cur[i];
}

// PE 0x10 left, 0x12 right, 0x14 top, 0x16 bottom (CPU thread)
uint16_t Render_ReadBBox(uint32_t peOffset)
{
    s_bboxActive = false;
    return (uint16_t)s_bbox[((peOffset - 0x10) / 2) & 3];
}

// ------------------------------------------------------------------ PE performance counters
// The pixel engine counts the pixels that go through its depth test and blending, and a few
// games read the counts (PE registers 0x18-0x2E): Super Mario Sunshine's "Scrubbing Sirena
// Beach" counts the goop left from them (with no count it is all gone, and the episode ends as
// it starts), TimeSplitters: Future Perfect sizes its light flares by how much of the light
// shows. As Dolphin's PerfQuery (VertexManagerBase::Flush, D3DPerfQuery), for the games its
// settings name (DF_PERF_QUERIES: PerfQueriesEnable): an occlusion query around each draw
// (gfx.h GfxQuery), counted under the depth test it was drawn with (early: before texturing,
// "ZCOMPLOC"; else after it), scaled to native pixels; BP 0x57 sets the counts to zero.
enum PerfGroup { PerfZCompLoc, PerfZComp, PerfGroups };
struct PendingQuery
{
    GfxQuery* q;
    int group;   // its PerfGroup, or -1: counted before the last reset (its count is dropped)
};
static std::vector<GfxQuery*> s_queryFree;
static std::deque<PendingQuery> s_queryPending;
static std::atomic<uint32_t> s_perfCount[PerfGroups];

static bool PerfCounting()
{
    // (asked once: whether the game needs it and the backend can count)
    static const bool on = [] {
        if (!(g_videoConfig.dolphinFlags & DF_PERF_QUERIES)) return false;
        GfxQuery* q = Gfx_CreateQuery();
        if (!q)
        {
            LOG_WARN("GX: the game reads the pixel engine's performance counters, but this graphics backend can't count: they read 0");
            return false;
        }
        s_queryFree.push_back(q);
        LOG_INFO("GX: pixel engine performance counters on (as Dolphin's settings for this game)");
        return true;
    }();
    return on;
}

// The counts of the queries the GPU has done, oldest first (wait: all of them, waiting)
static void PerfCollect(bool wait)
{
    while (!s_queryPending.empty())
    {
        PendingQuery p = s_queryPending.front();
        uint64_t n = 0;
        if (!Gfx_QueryResult(p.q, n, wait)) break;
        s_queryPending.pop_front();
        s_queryFree.push_back(p.q);
        if (p.group < 0) continue;
        // in native pixels: the EFB is s_scale times as wide and as high, and anti-aliasing
        // counts each sample (Dolphin's FlushOne)
        n /= (uint64_t)s_scale * (uint64_t)s_scale;
        if (s_efbSamples > 1) n /= s_efbSamples;
        s_perfCount[p.group].fetch_add((uint32_t)n, std::memory_order_relaxed);
    }
}

// A query for the draw about to be made, under its depth test (BP 0x43 bit 6: early)
static GfxQuery* PerfQueryForDraw()
{
    if (!PerfCounting()) return nullptr;
    if (s_queryPending.size() >= 256) PerfCollect(false);   // (done ones back for reuse)
    if (s_queryPending.size() >= 1024) PerfCollect(true);   // (and never more than this many waiting)
    GfxQuery* q = nullptr;
    if (!s_queryFree.empty())
    {
        q = s_queryFree.back();
        s_queryFree.pop_back();
    }
    else if (!(q = Gfx_CreateQuery()))
        return nullptr;
    const int group = ((BP(0x43) >> 6) & 1) ? PerfZCompLoc : PerfZComp;
    s_queryPending.push_back({ q, group });
    return q;
}

// BP 0x57 (GXClearPixMetric writes 0xAAA; Sunshine writes 0 and 0xAAA by turns): the counts
// start again from zero, and draws counted before don't add to them (Dolphin's ResetQuery)
static void PerfReset()
{
    if (!PerfCounting()) return;
    for (PendingQuery& p : s_queryPending) p.group = -1;
    for (auto& c : s_perfCount) c.store(0, std::memory_order_relaxed);
}

// The CPU reads a counter register (gx_fifo.cpp PE_Read16): every draw so far drawn and
// counted, as Dolphin's Video_GetQueryResult (SyncGPU, then FlushResults). Each counter is 32
// bits in two registers (low half at the lower address); the counts are a quarter of the
// pixels, as Dolphin's (GetQueryResult: result / 4).
uint16_t Render_ReadPerfCounter(uint32_t peOffset)
{
    if (!(g_videoConfig.dolphinFlags & DF_PERF_QUERIES)) return 0;
    void Render_Flush();
    std::unique_lock<std::mutex> GX_SyncGPUFor(GameWait why);
    {
        // (the GPU thread idle, so its draws are all in and the device is ours; PerfCounting
        // too may make a query, so it is asked only now)
        auto lk = GX_SyncGPUFor(GameWait::Graphics);
        struct Done { ~Done() { Gfx_ThreadDone(false); } } done;
        if (!PerfCounting()) return 0;
        Render_Flush();   // (the batch not drawn yet)
        PerfCollect(true);
    }
    const uint32_t zloc = s_perfCount[PerfZCompLoc].load(), z = s_perfCount[PerfZComp].load();
    uint32_t v = 0;
    switch ((peOffset - 0x18) / 4)
    {
    case 0: case 1: v = zloc; break;     // 0x18, 0x1C: depth test input / output, early test
    case 2: case 3: v = z; break;        // 0x20, 0x24: depth test input / output, late test
    case 4: v = zloc + z; break;         // 0x28: blend input
    default: v = 0; break;               // 0x2C: EFB copy clocks (Dolphin doesn't count them either)
    }
    v /= 4;
    // the first few reads in the log: shows the game does read them, and what it gets
    static std::atomic<int> s_readsLogged{ 0 };
    if (s_readsLogged.fetch_add(1, std::memory_order_relaxed) < 8)
        LOG_INFO("GX: perf counter read PE {:02x} = {} (early z {}, late z {}, frame {})",
                 peOffset, v, zloc / 4, z / 4, g_framesPresented);
    return (uint16_t)((peOffset & 2) ? v >> 16 : v & 0xFFFF);
}

void Render_Flush();
// Z freeze (gen mode bit 19): the hardware keeps the depth plane of the last triangle drawn
// without it, and later triangles take their depth from that plane. As Dolphin's
// VertexManagerBase::CalculateZSlope: the last three vertices loaded, moved to screen space
// on the CPU, give the plane z = f0 + dfdx * x + dfdy * y (in EFB pixels).
// A vertex's position in clip space, as the vertex shader makes it (its position matrix, then
// the projection), on the CPU (Dolphin: VertexShaderManager::TransformToClipSpace)
static void ToClipSpace(const HostVertex& v, const VSConstants& vc, float clip[4])
{
    uint32_t row = (v.mtx[0] & 0x3F) * 4;   // its position matrix (12 floats from row * 4)
    float t[3];
    for (int r = 0; r < 3; r++)
        t[r] = v.pos[0] * XFFloat(row + r * 4 + 0) + v.pos[1] * XFFloat(row + r * 4 + 1) + v.pos[2] * XFFloat(row + r * 4 + 2) + XFFloat(row + r * 4 + 3);
    for (int r = 0; r < 4; r++)
        clip[r] = t[0] * vc.proj[r][0] + t[1] * vc.proj[r][1] + t[2] * vc.proj[r][2] + vc.proj[r][3];
}

static void CalculateZSlope(const VSConstants& vc)
{
    if (s_verts.size() < 3) return;
    float zRange = XFFloat(0x1000 + XF_VIEWPORT + 2), farZ = XFFloat(0x1000 + XF_VIEWPORT + 5);
    float wd = XFFloat(0x1000 + XF_VIEWPORT + 0), ht = XFFloat(0x1000 + XF_VIEWPORT + 1);
    // (the scissor offset as set, not the one ScissorBest picks: as Dolphin)
    uint32_t so = BP(0x59);
    float offX = XFFloat(0x1000 + XF_VIEWPORT + 3) - (float)((so & 0x3FF) * 2);
    float offY = XFFloat(0x1000 + XF_VIEWPORT + 4) - (float)(((so >> 10) & 0x3FF) * 2);
    float out[3][3];
    for (int i = 0; i < 3; i++)
    {
        float clip[4];
        ToClipSpace(s_verts[s_verts.size() - 3 + i], vc, clip);
        float invW = 1.0f / clip[3];
        out[i][0] = clip[0] * invW * wd + offX;
        out[i][1] = clip[1] * invW * ht + offY;
        out[i][2] = clip[2] * invW * zRange + farZ;
    }
    float dx31 = out[2][0] - out[0][0], dx12 = out[0][0] - out[1][0];
    float dy12 = out[0][1] - out[1][1], dy31 = out[2][1] - out[0][1];
    float DF31 = out[2][2] - out[0][2], DF21 = out[1][2] - out[0][2];
    float a = DF31 * -dy12 - DF21 * dy31;
    float b = dx31 * DF21 + dx12 * DF31;
    float c = -dx12 * dy31 - dx31 * -dy12;
    if (c == 0 || !std::isfinite(c)) return;   // a degenerate triangle: keep the last plane
    s_zSlope[0] = -a / c;
    s_zSlope[1] = -b / c;
    s_zSlope[2] = out[0][2] - (out[0][0] * s_zSlope[0] + out[0][1] * s_zSlope[1]);
}

// The scissor box and the offset that goes with it, as Dolphin's BPFunctions::ScissorResult:
// the box (BP 0x20/0x21, inclusive) and the offset (BP 0x59, in units of 2) are both 11-bit
// counters on the hardware, so the box can reach the EFB through the offset as it is or
// wrapped by a multiple of 1024. Each candidate offset gives a box cut to the EFB; the one that
// covers most of the viewport wins (then the biggest). The viewport moves with the offset
// chosen. A box with left > right or top > bottom draws nothing (returns false).
struct ScissorBox { int x0, y0, x1, y1, xoff, yoff; };
static bool ScissorBest(float vpX0, float vpX1, float vpY0, float vpY1, ScissorBox& best)
{
    uint32_t tl = BP(0x20), br = BP(0x21), so = BP(0x59);
    int left = (int)((tl >> 12) & 0x7FF), top = (int)(tl & 0x7FF);
    int right = (int)((br >> 12) & 0x7FF), bottom = (int)(br & 0x7FF);
    if (left > right || top > bottom) return false;
    int xo = (int)(so & 0x3FF) * 2, yo = (int)((so >> 10) & 0x3FF) * 2;
    struct Range { int off, a, b; };
    auto ranges = [](int start, int end, int offset, int dim, Range* out) {
        int n = 0;
        for (int extra = -4096; extra <= 4096; extra += 1024)
        {
            int off = offset + extra;
            int a = std::clamp(start - off, 0, dim), b = std::clamp(end - off + 1, 0, dim);
            if (a < b) out[n++] = { off, a, b };
        }
        return n;
    };
    Range xr[9], yr[9];
    int nx = ranges(left, right, xo, EFB_W, xr), ny = ranges(top, bottom, yo, EFB_H, yr);
    if (!nx || !ny) return false;
    if (vpX0 > vpX1) std::swap(vpX0, vpX1);
    if (vpY0 > vpY1) std::swap(vpY0, vpY1);
    auto vpArea = [&](const Range& x, const Range& y) {
        int a = std::clamp<int>(x.a + x.off, (int)vpX0, (int)vpX1), b = std::clamp<int>(x.b + x.off, (int)vpX0, (int)vpX1);
        int c = std::clamp<int>(y.a + y.off, (int)vpY0, (int)vpY1), d = std::clamp<int>(y.b + y.off, (int)vpY0, (int)vpY1);
        return (b - a) * (d - c);
    };
    int bestVp = -1, bestArea = -1;
    for (int i = 0; i < nx; i++)
        for (int j = 0; j < ny; j++)
        {
            int v = vpArea(xr[i], yr[j]), area = (xr[i].b - xr[i].a) * (yr[j].b - yr[j].a);
            if (v > bestVp || (v == bestVp && area >= bestArea))
            {
                bestVp = v;
                bestArea = area;
                best = { xr[i].a, yr[j].a, xr[i].b, yr[j].b, xr[i].off, yr[j].off };
            }
        }
    return true;
}

// The texture a draw reads from a map, as Dolphin's TextureCacheBase::LoadImpl: the unit's last
// texture again while TMEM still has it (tmem above), else looked up (GetTexture: hashed, so a
// texture changed in RAM is decoded again) and bound to the unit
static GfxTexture* LoadTexture(int m, uint32_t* w, uint32_t* h, bool* mips, bool* arbitrary)
{
    tmem::Bound& b = tmem::s_bound[m];
    const tmem::State state = tmem::s_unit[m].state;
    if (b.tex && state == tmem::State::Cached && !Capturing())
    {
        *w = b.w;
        *h = b.h;
        *mips = b.mips;
        *arbitrary = b.arbitrary;
        s_texName[m] = b.name;
        s_texRight[m] = b.right;
        return b.tex;
    }
    GfxTexture* t = GetTexture(m, w, h, mips, arbitrary);
    if (!t) return nullptr;
    // the same texture the unit had, its registers unchanged: still bound, as it was (Dolphin
    // returns it without binding it again)
    if (state == tmem::State::Valid && t == b.tex) return t;
    Gfx_AddRef(t);
    Gfx_AddRef(s_texRight[m]);
    Gfx_Release(b.tex);
    Gfx_Release(b.right);
    b = { t, s_texRight[m], *w, *h, *mips, *arbitrary, s_texName[m] };
    // into the unit's TMEM: its size in blocks of its format
    const uint32_t fmt = (TexReg(m, 0x88, 0xA8) >> 20) & 15;
    uint32_t bw, bh;
    tmem::BlockSize(fmt, bw, bh);
    tmem::Bind(m, (*w + bw - 1) / bw, (*h + bh - 1) / bh, *mips, fmt == TF_RGBA8);
    return t;
}

static void OnBatchDrawn();
static void Flush()
{
    GxTimer stateTimer(GxStep::State);   // (the parts below with their own step are taken out)
    if (s_indices.empty() || !s_ready)
    {
        s_verts.clear();
        s_indices.clear();
        return;
    }
    uint32_t cull = (BP(0x00) >> 14) & 3;
    if (cull == 3 && s_topo == Topo::Tri)
    {
        // nothing is drawn, but the triangles still set the depth plane for z freeze (Dolphin
        // loads cull-all geometry for this alone)
        if (!((BP(0x00) >> 19) & 1))
        {
            VSConstants vc;
            float fx = 1.0f, fy = 1.0f;
            FillVSConstants(vc, &fx, &fy);
            CalculateZSlope(vc);
        }
        s_verts.clear();
        s_indices.clear();
        return;
    }

    VSKey vk;
    PSKey pk;
    // the shaders: the specialized ones for this state, or the ubershaders (hybrid: while those
    // are compiling; exclusive: always), as Dolphin's ShaderCache / Hybrid Ubershaders
    bool uber = g_shaderMode == 3 && s_uberPS.load();
    GfxShader* vs;
    GfxShader* ps;
    {
        GxTimer t(GxStep::Shaders);
        BuildVSKey(vk);
        BuildPSKey(pk);
        vs = uber ? nullptr : GetVS(vk);
        ps = uber ? nullptr : GetPS(pk);
    }
    if ((!vs || !ps) && g_shaderMode >= 2 && s_uberPS.load())
    {
        uber = true;
        vs = s_uberVS.load();
        ps = s_uberPS.load();
    }
    if (!vs || !ps)
    {
        s_verts.clear();
        s_indices.clear();
        return;
    }

    // XF memory
    if (s_xfDirty)
    {
        GxTimer t(GxStep::XFUpload);
        gxstats::Count(GxCount::XFUploads);
        // packed (gfx.h kXfPackedWords): XF 0x000-0x0FF, then 0x400-0x67F; the hole between
        // holds nothing the hardware uses
        static uint32_t packed[kXfPackedWords];
        memcpy(packed, g_gx.xfmem, 0x100 * 4);
        memcpy(packed + 0x100, g_gx.xfmem + 0x400, 0x280 * 4);
        Gfx_SetXFMemory(packed, sizeof(packed));
        s_xfDirty = false;
    }

    // viewport
    float wd = XFFloat(0x1000 + XF_VIEWPORT + 0);
    float ht = XFFloat(0x1000 + XF_VIEWPORT + 1);
    float xOrig = XFFloat(0x1000 + XF_VIEWPORT + 3);
    float yOrig = XFFloat(0x1000 + XF_VIEWPORT + 4);
    // the scissor box first: the offset it picks moves the viewport too
    ScissorBox sc;
    if (!ScissorBest(xOrig - wd, xOrig + wd, yOrig - ht, yOrig + ht, sc))
    {
        s_verts.clear();
        s_indices.clear();
        return;
    }
    float xoff = (float)sc.xoff;
    float yoff = (float)sc.yoff;
    float vx = xOrig - wd - xoff;
    float vy = yOrig + ht - yoff;
    float vw = 2.0f * wd;
    float vh = -2.0f * ht;
    if (UseVertexRounding())
    {
        // the viewport on whole native pixels too (Dolphin's BPFunctions SetViewport: this
        // takes a line out of Wii Sports Resort's archery at 3x and higher)
        vx = std::round(vx);
        vy = std::round(vy);
        vw = std::round(vw);
        vh = std::round(vh);
    }
    float flipX = 1.0f, flipY = 1.0f;
    if (vw < 0) { vx += vw; vw = -vw; flipX = -1.0f; }
    if (vh < 0) { vy += vh; vh = -vh; flipY = -1.0f; }
    {
        static int logged = 0;
        if (logged < 6)
        {
            logged++;
            const uint32_t* pp = &g_gx.xfregs[XF_PROJECTION];
            LOG_DEBUG("GX vp: wd={} ht={} xo={} yo={} off=({},{}) -> ({},{},{},{}) proj type={} p={} {} {} {} {} {}", wd, ht, xOrig, yOrig, xoff, yoff, vx, vy, vw, vh, pp[6],
                     AsFloat(pp[0]), AsFloat(pp[1]), AsFloat(pp[2]), AsFloat(pp[3]), AsFloat(pp[4]), AsFloat(pp[5]));
        }
    }
    Gfx_SetViewport(vx * s_scale, vy * s_scale, vw * s_scale, vh * s_scale);

    // scissor (ScissorBest: already cut to the EFB)
    Gfx_SetScissor(sc.x0 * s_scale, sc.y0 * s_scale, sc.x1 * s_scale, sc.y1 * s_scale);
    if (s_bboxActive)   // the game is measuring what it draws (GXClearBoundingBox)
        BBoxAddBatch(xOrig, yOrig, wd, ht, xoff, yoff, sc.x0, sc.y0, sc.x1, sc.y1);

    // textures (looked up before the constants: graphics mods' projection targets name them)
    uint32_t texW[8] = { 1, 1, 1, 1, 1, 1, 1, 1 }, texH[8] = { 1, 1, 1, 1, 1, 1, 1, 1 };
    for (std::string& n : s_texName) n.clear();   // (a map this draw doesn't use has no name)
    GfxDraw draw;
    // Holds a reference on each texture until the draw has bound them (the backend then keeps
    // its own). A later map's GetTexture can release one an earlier map got: the same address
    // read with another palette (one cache entry) remakes the entry, and an EFB copy read at
    // two sizes remakes its padded texture.
    // The draw then bound a freed view, and the NVIDIA driver crashed on it in a worker thread
    // (Dragon Ball Z: Sagas, NFS Carbon, Teen Titans, Star Fox Assault).
    struct TexHold
    {
        GfxTexture* p[8] = {};
        void Keep(int i, GfxTexture* v) { Gfx_AddRef(v); Gfx_Release(p[i]); p[i] = v; }
        ~TexHold() { for (auto* v : p) Gfx_Release(v); }
    } texHold;
    uint32_t usedMaps = 0;
    for (uint32_t st = 0; st < pk.numTevStages; st++)
    {
        uint32_t ord = (pk.tevOrder[st / 2] >> ((st & 1) * 12)) & 0xFFF;
        if ((ord >> 6) & 1) usedMaps |= 1 << (ord & 7);
    }
    for (uint32_t is = 0; is < pk.numIndStages; is++)
        usedMaps |= 1 << ((pk.indOrder >> (6 * is)) & 7);
    if (pk.numTexGens == 0) usedMaps = 0;
    draw.numTextures = 8;
    for (int m = 0; m < 8; m++)
    {
        if (!(usedMaps & (1 << m))) continue;   // (unbound: the backend's white texture)
        GxTimer t(GxStep::Textures);
        bool mips = false, arbitrary = false;
        draw.textures[m] = LoadTexture(m, &texW[m], &texH[m], &mips, &arbitrary);
        texHold.Keep(m, draw.textures[m]);
        draw.samplers[m] = BuildSampler(TexReg(m, 0x80, 0xA0), TexReg(m, 0x84, 0xA4), mips, arbitrary);
        if (pk.flags & PSF_MANUAL_SAMPLING) ManualSamplerMode(m, draw.samplers[m], TexReg(m, 0x80, 0xA0));
    }
    tmem::FinalizeBinds(usedMaps);   // (units sharing TMEM space aren't taken as cached)

    VSConstants vc;
    s_depthInViewport = DepthRangeInViewport(pk);
    FillVSConstants(vc, &flipX, &flipY, true);
    // the depth slope of this batch's last triangle, for a later draw with z freeze on
    if (!((BP(0x00) >> 19) & 1) && s_topo == Topo::Tri)
        CalculateZSlope(vc);
    // graphics mods (graphics_mods.h; Dolphin's OnDrawStarted): a draw with a texture a mod
    // skips isn't drawn (what it did to the state above, the depth slope and the bounding box,
    // still happens, as Dolphin's "emulated state should still be impacted")
    {
        const std::string* names[8];
        for (int i = 0; i < 8; i++) names[i] = &s_texName[i];
        if (GraphicsMods_SkipDraw(names, (usedMaps ? 8 : 0)))
        {
            s_verts.clear();
            s_indices.clear();
            return;
        }
    }


    PSConstants pc;
    FillPSConstants(pc, texW, texH);
    if (Capturing())
        CaptureLog(std::format("  psconst fogF=({},{},{},{}) fogI=({},{},{},{}) depth=({},{}) range0=({},{},{},{})", pc.fogF[0], pc.fogF[1], pc.fogF[2], pc.fogF[3],
                               pc.fogI[0], pc.fogI[1], pc.fogI[2], pc.fogI[3], pc.depthParams[0], pc.depthParams[1], pc.fogRange[0][0], pc.fogRange[0][1],
                               pc.fogRange[0][2], pc.fogRange[0][3]) +
                   std::format(" konst=({},{},{},{})({},{},{},{})({},{},{},{})({},{},{},{}) aref=({},{}) afunc={:06x} c0=({},{},{},{}) ztex=({:06x},{:06x}) pe={:06x} zw=({},{},{},{})",
                               pc.konst[0][0], pc.konst[0][1], pc.konst[0][2], pc.konst[0][3], pc.konst[1][0], pc.konst[1][1], pc.konst[1][2], pc.konst[1][3],
                               pc.konst[2][0], pc.konst[2][1], pc.konst[2][2], pc.konst[2][3], pc.konst[3][0], pc.konst[3][1], pc.konst[3][2], pc.konst[3][3],
                               pc.alphaRef[0], pc.alphaRef[1], BP(0xF3), pc.colors[1][0], pc.colors[1][1], pc.colors[1][2], pc.colors[1][3],
                               BP(0xF4), BP(0xF5), BP(0x43), pc.zBias[0][0], pc.zBias[0][1], pc.zBias[0][2], pc.zBias[0][3]));

    draw.vs = vs;
    draw.ps = ps;
    draw.topology = GfxTopology::Triangles;   // (lines and points are quads: ExpandLinesPoints)
    draw.blend = BuildBlend();
    draw.depth = BuildDepth();
    // GX clips to its depth range (-w <= z <= 0). Where that range fits the host's, the
    // viewport's depth range does the GX depth mapping and the host clips as GX does; else
    // (DepthRangeInViewport false) the vertex shader maps it and the depth is clamped, and the
    // vertex shader's clip distances clip it as GX does (shadergen.h g_gxClipDistance; Dolphin's
    // VertexShaderManager::UseVertexDepthRange cases with its clipDist0/1)
    draw.clipDistances = g_gxClipDistance ? 1 : 0;
    if (s_depthInViewport)
    {
        draw.depth.clip = 1;
        draw.depthMin = (XFFloat(0x1000 + XF_VIEWPORT + 5) - XFFloat(0x1000 + XF_VIEWPORT + 2)) / 16777216.0f;
        draw.depthMax = XFFloat(0x1000 + XF_VIEWPORT + 5) / 16777216.0f;
    }
    draw.cull = ToCull(s_topo == Topo::Tri && !g_dbgNoCull ? cull : 0);
    // A specialized draw whose Vulkan pipeline isn't made yet (the driver's compile, 23-40 ms on
    // a phone, was the main part of a new effect's hitch) doesn't wait for it: it is made on a
    // worker thread (Gfx_PipelineReady) and meanwhile, as Dolphin's hybrid ubershaders, the draw
    // uses the ubershaders' pipeline for the same state (made ahead at start for every state the
    // game used before: StartPipelinesAhead); "skip drawing" skips it. If the ubershaders'
    // pipeline isn't made either, the draw is skipped while its own is made; only before the
    // ubershaders themselves are there does it wait for its own, as before.
    bool waitedOut = false;   // (drawn with the ubershaders while its own pipeline is made)
    if (!uber && (g_shaderMode == 1 || g_shaderMode == 2))
    {
        GfxPipelineDesc pd = PipelineDescOf(draw, VertexMaskOf(vk.components));
        if (!Gfx_PipelineReady(pd))
        {
            if (g_shaderMode == 1)
            {
                s_verts.clear();
                s_indices.clear();
                return;
            }
            GfxShader* uvs = s_uberVS.load();
            GfxShader* ups = s_uberPS.load();
            GfxDraw ud = draw;
            ud.vs = uvs;
            ud.ps = ups;
            if (uvs && ups && Gfx_PipelineReady(PipelineDescOf(ud, GfxVtx_All), GfxReady::Later))
            {
                uber = waitedOut = true;
                draw.vs = vs = uvs;
                draw.ps = ps = ups;
                gxstats::Count(GxCount::UberDraws);
            }
            else if (uvs && ups)
            {
                // no ubershader pipeline for this state (one this game hasn't drawn with before: they
                // are made ahead at start): its own is being made, and the draw is left out for
                // those frames (a few: 23-40 ms on a phone), as "skip drawing", instead of the game
                // stopping for the driver. (Dolphin makes a missing ubershader pipeline on the spot,
                // ShaderCache::GetUberPipelineForUid; on a phone that is as long a wait as the draw's
                // own.) The ubershaders' pipeline for the state is queued too, behind the draws'
                // own (GfxReady::Later), so the state's next new effect can use it.
                gxstats::Count(GxCount::SkippedDraws);
                s_verts.clear();
                s_indices.clear();
                RememberPipeline(vk, pk, draw);
                return;
            }
        }
    }
    // the parts of a vertex sent: the ones this vertex format has, which its vertex shader declares
    // (shadergen.cpp); the ubershader reads all of them
    draw.vertexMask = uber ? GfxVtx_All : VertexMaskOf(vk.components);
    // a logic op through the target's integer view (D3D11.1): its own shader writes integers
    // (PSF_UINT_OUT); the ubershader writes floats, so a draw it stands in for keeps the usual
    // view (the logic op is then the driver's guess there, as before, until its own is ready)
    draw.uintTarget = !uber && (pk.flags & PSF_UINT_OUT) ? 1 : 0;
    // per-pixel lighting's constants: what the vertex shader's lighting has (its key's channel
    // registers, its constants' material and ambient colours)
    memcpy(pc.lightChan, vk.chan, sizeof(pc.lightChan));
    memcpy(pc.lightMat, vc.materials, sizeof(pc.lightMat));
    pc.lightMisc[0] = vk.numColorChans;
    pc.lightMisc[1] = pc.lightMisc[2] = pc.lightMisc[3] = 0;
    draw.vsConstants = &vc;
    draw.vsConstantsSize = sizeof(vc);
    draw.psConstants = &pc;
    draw.psConstantsSize = sizeof(pc);
    // the ubershaders: the usual constants, then the state the specialized shaders have built in
    UberVSConstants uvc;
    UberPSConstants upc;
    if (uber)
    {
        uvc.base = vc;
        Uber_FillVS(uvc.u, vk);
        upc.base = pc;
        Uber_FillPS(upc.u, pk);
        draw.vsConstants = &uvc;
        draw.vsConstantsSize = sizeof(uvc);
        draw.psConstants = &upc;
        draw.psConstantsSize = sizeof(upc);
    }
    SetEFBTarget();
    if (Capturing())
    {
        std::string t;
        for (int m = 0; m < 8; m++)
            if (usedMaps & (1 << m))
            {
                uint32_t img0 = TexReg(m, 0x88, 0xA8), img3 = TexReg(m, 0x94, 0xB4);
                t += std::format(" t{}={:08x}:{}x{}f{}", m, (img3 & 0xFFFFFF) << 5, (img0 & 0x3FF) + 1, ((img0 >> 10) & 0x3FF) + 1, (img0 >> 20) & 15);
            }
        {
            uint32_t matA = g_gx.xfregs[XF_MATINDEX_A];
            uint32_t ti = (matA >> 6) & 63;
            t += std::format(" texgen0={:08x} post0={:08x} tm0idx={} row=", g_gx.xfregs[0x40], g_gx.xfregs[0x50], ti);
            for (int r = 0; r < 8; r++) t += std::format("{:.3f},", XFFloat(ti * 4 + r));
            t += " post=";
            uint32_t pb = 0x500 + (g_gx.xfregs[0x50] & 0x3F) * 4;
            for (int r = 0; r < 12; r++) t += std::format("{:.3f},", XFFloat(pb + r));
            t += std::format(" mode0={:06x} mode1={:06x} dual={}", TexReg(0, 0x80, 0xA0), TexReg(0, 0x84, 0xA4), g_gx.xfregs[0x12]);
        }
        {
            const uint32_t* pp = &g_gx.xfregs[XF_PROJECTION];
            t += std::format(" projv={:.4f},{:.4f},{:.4f},{:.4f},{:.6f},{:.6f} vpz={:.1f},{:.1f}", AsFloat(pp[0]), AsFloat(pp[1]), AsFloat(pp[2]), AsFloat(pp[3]), AsFloat(pp[4]), AsFloat(pp[5]),
                             XFFloat(0x1000 + XF_VIEWPORT + 2), XFFloat(0x1000 + XF_VIEWPORT + 5));
            if (!s_verts.empty())
            {
                uint32_t pidx = s_verts[0].mtx[0] & 0xFF;
                t += std::format(" pmtx{}=", pidx);
                for (int r = 0; r < 12; r++) t += std::format("{:.3f},", XFFloat(pidx * 4 + r));
            }
        }
        {
            // the shaders of every draw of the frame with a texture (capture_shaders/<draw>_ps.hlsl
            // and _vs.hlsl), to compare a draw that looks wrong against its state
            static int drawNo = 0;
            if (usedMaps)
            {
                std::error_code ec;
                std::filesystem::create_directories("capture_shaders", ec);
                if (FILE* f = fopen(std::format("capture_shaders/{:03}_ps.hlsl", drawNo).c_str(), "w")) { fputs(GeneratePixelShader(pk).c_str(), f); fclose(f); }
                if (FILE* f = fopen(std::format("capture_shaders/{:03}_vs.hlsl", drawNo).c_str(), "w")) { fputs(GenerateVertexShader(vk).c_str(), f); fclose(f); }
                t += std::format(" shaders={:03}", drawNo);
            }
            drawNo++;
            t += std::format(" tref={:06x},{:06x} xfchans={} xftex={} genmode={:06x}", BP(0x28), BP(0x29), g_gx.xfregs[0x09], g_gx.xfregs[0x3F], BP(0x00));
        }
        t += std::format(" fogregs={:06x},{:06x},{:06x},{:06x},{:06x} range={:06x},{:06x},{:06x},{:06x},{:06x},{:06x}", BP(0xEE), BP(0xEF), BP(0xF0), BP(0xF1), BP(0xF2),
                         BP(0xE8), BP(0xE9), BP(0xEA), BP(0xEB), BP(0xEC), BP(0xED));
        t += std::format(" ksel={:06x},{:06x},{:06x},{:06x},{:06x},{:06x},{:06x},{:06x}", BP(0xF6), BP(0xF7), BP(0xF8), BP(0xF9), BP(0xFA), BP(0xFB), BP(0xFC), BP(0xFD));
        // where the batch lands: bounds of every vertex after its position matrix and the
        // projection (normalized device x/y, -1..1 on screen; w <= 0: behind the eye)
        if (!s_verts.empty())
        {
            const uint32_t* pp = &g_gx.xfregs[XF_PROJECTION];
            bool ortho = g_gx.xfregs[XF_PROJECTION + 6] != 0;
            float x0 = 1e9f, x1 = -1e9f, y0 = 1e9f, y1 = -1e9f, w0 = 1e9f, d0 = 1e9f, d1 = -1e9f;
            float far24 = XFFloat(0x1000 + XF_VIEWPORT + 5) / 16777216.0f, range24 = XFFloat(0x1000 + XF_VIEWPORT + 2) / 16777216.0f;
            for (auto& v : s_verts)
            {
                uint32_t m = (v.mtx[0] & 0xFF) * 4;
                float e[3];
                for (int r = 0; r < 3; r++)
                    e[r] = XFFloat(m + r * 4) * v.pos[0] + XFFloat(m + r * 4 + 1) * v.pos[1] + XFFloat(m + r * 4 + 2) * v.pos[2] + XFFloat(m + r * 4 + 3);
                float w = ortho ? 1.0f : -e[2];
                float cx = AsFloat(pp[0]) * e[0] + (ortho ? AsFloat(pp[1]) : AsFloat(pp[1]) * e[2]);
                float cy = AsFloat(pp[2]) * e[1] + (ortho ? AsFloat(pp[3]) : AsFloat(pp[3]) * e[2]);
                float cz = AsFloat(pp[4]) * e[2] + AsFloat(pp[5]);
                if (w != 0)
                {
                    x0 = std::min(x0, cx / w); x1 = std::max(x1, cx / w); y0 = std::min(y0, cy / w); y1 = std::max(y1, cy / w);
                    float dz = far24 + range24 * cz / w;   // the depth the vertex should get (0 near .. 1 far)
                    d0 = std::min(d0, dz); d1 = std::max(d1, dz);
                }
                w0 = std::min(w0, w);
            }
            t += std::format(" ndc=x[{:.2f},{:.2f}] y[{:.2f},{:.2f}] minw={:.2f} depth=[{:.7f},{:.7f}]", x0, x1, y0, y1, w0, d0, d1);
        }
        if (!s_verts.empty()) t += std::format(" v0col={:08x} v0uv=({:.3f},{:.3f}) v0pos=({:.1f},{:.1f},{:.1f})", s_verts[0].col[0], s_verts[0].tex[0][0], s_verts[0].tex[0][1],
                                               s_verts[0].pos[0], s_verts[0].pos[1], s_verts[0].pos[2]);
        // (psflags: the pixel shader key's PSF_* flags; uint: drawn through the target's integer
        // view; logic: a native logic op; uber: drawn with the ubershaders)
        t += std::format(" psflags={:x} uint={} logic={} uber={}", pk.flags, draw.uintTarget, draw.blend.logicEnable, uber);
        // (mat0/amb0: channel 0's material and ambient colours, RGBA; ctl: its colour/alpha
        // control registers, which say whether they or the vertex colour are used)
        CaptureLog(std::format("draw idx={} topo={} vc={:x} tev={} gens={} ind={} blend={:06x} z={:02x} cull={} fog={:x} af={:x} pf={} cc0={:06x} ac0={:06x} cc1={:06x} ac1={:06x} vp=({},{},{},{}) proj={} chan={:x}/{:x} mat0={:08x} amb0={:08x} ctl={:x}/{:x}{}",
            s_indices.size(), (int)s_topo, s_batchComponents, pk.numTevStages, pk.numTexGens, pk.numIndStages, BP(0x41) & 0xFFFF, BP(0x40) & 0x1F, cull,
            pk.fogType, pk.alphaFunc, pk.pixelFormat, pk.colorComb[0], pk.alphaComb[0], pk.colorComb[1], pk.alphaComb[1], vx, vy, vw, vh,
            g_gx.xfregs[XF_PROJECTION + 6], vk.chan[0], vk.chan[2], g_gx.xfregs[XF_MATERIAL0], g_gx.xfregs[XF_AMBIENT0],
            g_gx.xfregs[XF_COLOR0CNTRL], g_gx.xfregs[XF_ALPHA0CNTRL], t));
    }
    {
        GxTimer t(GxStep::Submit);
        uint32_t stride;
        const uint8_t* vdata = PackVertices(draw.vertexMask, stride);
        uint32_t vbytes = (uint32_t)(s_verts.size() * stride);
        gxstats::Count(GxCount::Batches);
        gxstats::Count(GxCount::VertexBytes, vbytes);
        gxstats::Count(GxCount::IndexBytes, s_indices.size() * 4);
        if (s_otherEFB.color)
        {
            // stereoscopic 3D (above: SelectEye): the batch into each eye's EFB, with that eye's
            // offset (perspective projections only) and that eye's EFB copies as textures
            const bool perspective = g_gx.xfregs[XF_PROJECTION + 6] == 0;
            VSConstants& eyeVC = uber ? uvc.base : vc;
            GfxTexture* leftTex[8];
            memcpy(leftTex, draw.textures, sizeof(leftTex));
            ForEachEye([&](int eye) {
                StereoParams(eye, perspective, eyeVC.pixelOffset[2], eyeVC.pixelOffset[3]);
                for (int m = 0; m < 8; m++) draw.textures[m] = eye && s_texRight[m] ? s_texRight[m] : leftTex[m];
                SetEFBTarget();
                DrawingIntoEFB();
                // (the performance counters count the left eye's pixels: one picture's, as the
                // console's; what the CPU reads is the left eye's)
                draw.query = eye == 0 ? PerfQueryForDraw() : nullptr;
                Gfx_DrawIndexed(draw, vdata, vbytes, stride, s_indices.data(), (uint32_t)s_indices.size());
            });
            draw.query = nullptr;
            memcpy(draw.textures, leftTex, sizeof(leftTex));
            SetEFBTarget();
        }
        else
        {
            DrawingIntoEFB();
            draw.query = PerfQueryForDraw();   // (counted for the PE performance counters, if the game reads them)
            Gfx_DrawIndexed(draw, vdata, vbytes, stride, s_indices.data(), (uint32_t)s_indices.size());
            draw.query = nullptr;
        }
    }
    if (!uber || waitedOut) RememberPipeline(vk, pk, draw);   // (its own pipeline, for next time)
    s_drawCalls++;
    OnBatchDrawn();
    if (Capturing())
    {
        // the depth at the EFB's center after the draw (0 near .. 1 far), to see what a
        // draw left in the depth buffer
        std::vector<uint8_t> px;
        uint32_t pitch = 0;
        if (Gfx_ReadTexture(EFBDepthForReading(), px, pitch))
        {
            size_t cx = EFB_W / 2 * s_scale, cy = EFB_H / 2 * s_scale;
            float d;
            memcpy(&d, px.data() + cy * pitch + cx * 4, 4);
            CaptureLog(std::format("  depth@center={:.7f}", d));
        }
        static int step = 0;
        if (step < 12)
        {
            char path[64];
            snprintf(path, sizeof(path), "efbstep_%02d.bmp", step++);
            SaveTextureBMP(EFBColorForReading(), path);
        }
        // (test aid: RECOMP_CAPTURE_EFB=<first>-<last> saves the EFB's colour and, as grey, its
        // alpha after those draws of the captured frame, counted from 0: efbdraw_<n>_rgb/_a.bmp;
        // the draw's number is in capture.txt as "#<n>")
        static int drawNo = 0;
        static int dumpLo = -1, dumpHi = -2;
        if (drawNo == 0)
            if (const char* r = getenv("RECOMP_CAPTURE_EFB")) sscanf(r, "%d-%d", &dumpLo, &dumpHi);
        CaptureLog(std::format("  #{}", drawNo));
        if (drawNo >= dumpLo && drawNo <= dumpHi)
        {
            char path[64];
            snprintf(path, sizeof(path), "efbdraw_%04d_rgb.bmp", drawNo);
            SaveTextureBMP(EFBColorForReading(), path);
            std::vector<uint8_t> c;
            uint32_t cp = 0;
            if (Gfx_ReadTexture(EFBColorForReading(), c, cp))
            {
                uint32_t w = s_efbColor->w, h = s_efbColor->h;
                for (uint32_t y = 0; y < h; y++)
                    for (uint32_t x = 0; x < w; x++)
                    {
                        uint8_t* p = &c[y * cp + x * 4];
                        p[0] = p[1] = p[2] = p[3];
                        p[3] = 255;
                    }
                GfxTexture* t = Gfx_CreateTexture(w, h, 1, GfxFormat::RGBA8, 0);
                if (t)
                {
                    Gfx_UpdateTexture(t, c.data(), cp);
                    snprintf(path, sizeof(path), "efbdraw_%04d_a.bmp", drawNo);
                    SaveTextureBMP(t, path);
                    Gfx_Release(t);
                }
            }
        }
        drawNo++;
    }

    s_verts.clear();
    s_indices.clear();
}

// ------------------------------------------------------------------ GX callbacks
// Lines and points as quads, the GX way (Dolphin's VS expansion: IndexGenerator
// AddLines_VSExpand / AddPoints_VSExpand and ShaderGenCommon.cpp's line and point offsets):
// each line becomes four vertices, its first vertex at the top two corners and its second at
// the bottom two, and the vertex shader moves them out by half the line width (BP 0x22, in
// 1/6 pixels; the LinePtOffset helper). GX's line caps aren't square: a line more tall than
// wide on screen grows left and right, any other up and down, so that is worked out here
// from the two ends in clip space (as Dolphin's GenerateLineOffset does in the shader with the
// other end's position, which our vertices don't carry). A point becomes four corners around
// it, the point size across. The corner and kind go in the vertex's mtx[2] bits 8-12, unused
// otherwise (only bits 0-7 hold texture matrix 7's index). Before this, lines and points were
// drawn one pixel wide whatever the game set.
static void ExpandLinesPoints(int prim, uint32_t base, uint32_t count)
{
    std::vector<BatchVertex> src(s_verts.begin() + base, s_verts.begin() + base + count);
    s_verts.resize(base);
    VSConstants vc;
    float fx = 1.0f, fy = 1.0f;
    FillVSConstants(vc, &fx, &fy);   // (its projection and viewport size)
    auto ndc = [&](const HostVertex& v, float n[2]) {
        float c[4];
        ToClipSpace(v, vc, c);
        n[0] = c[0] / c[3];
        n[1] = c[1] / c[3];
    };
    auto quad = [&](const BatchVertex& top, const BatchVertex& bottom, uint32_t kind) {
        uint32_t q = (uint32_t)s_verts.size();
        for (uint32_t corner = 0; corner < 4; corner++)   // bit 0: right, bit 1: bottom
        {
            s_verts.push_back(corner < 2 ? top : bottom);
            s_verts.back().mtx[2] = (s_verts.back().mtx[2] & 0xFF) | ((corner | kind) << 8);
        }
        const uint32_t idx[6] = { q, q + 1, q + 2, q + 1, q + 2, q + 3 };
        s_indices.insert(s_indices.end(), idx, idx + 6);
    };
    if (prim == 7)   // points
    {
        for (uint32_t i = 0; i < count; i++) quad(src[i], src[i], 8);
        return;
    }
    // lines (5) take vertices two by two, line strips (6) each one with the next
    for (uint32_t i = 0; i + 1 < count; i += prim == 5 ? 2 : 1)
    {
        float a[2], b[2];
        ndc(src[i], a);
        ndc(src[i + 1], b);
        bool tall = vc.linePt[1] * std::fabs(a[1] - b[1]) > vc.linePt[0] * std::fabs(a[0] - b[0]);
        quad(src[i], src[i + 1], 4 | (tall ? 16 : 0));
    }
}

void Render_Draw(int prim, int vat, uint32_t count, const uint8_t* data, const VertexLayout& layout)
{
    if (!s_ready) return;
    ApplyEfbPokes();   // (what the CPU poked into the EFB is under what's drawn now)
    GxTimer drawTimer(GxStep::Indices);
    gxstats::Count(GxCount::Draws);
    gxstats::Count(GxCount::Vertices, count);
    uint32_t comps = VertexLoader_Components(layout);
    Topo topo = prim == 5 || prim == 6 ? Topo::Line : prim == 7 ? Topo::Point : Topo::Tri;
    if (!s_indices.empty() && (topo != s_topo || comps != s_batchComponents))
        Flush();
    s_topo = topo;
    s_batchComponents = comps;

    uint32_t base = (uint32_t)s_verts.size();
    s_verts.resize(base + count);
    {
        GxTimer t(GxStep::Decode);
        VertexLoader_Decode(layout, data, count, s_verts.data() + base, s_skip);
    }
    // A vertex whose position index is all ones (0xFF / 0xFFFF) is dropped from the stream, and
    // the primitive is made from the vertices that are left, as Dolphin's vertex loader
    // (SkipVertex; this used to drop only the triangles that touched it)
    if (!s_skip.empty())
    {
        uint32_t kept = 0;
        for (uint32_t i = 0; i < count; i++)
            if (!s_skip[i]) s_verts[base + kept++] = s_verts[base + i];
        count = kept;
        s_verts.resize(base + count);
    }
    // A later draw whose vertices have no normal (or binormal / tangent) uses the last one
    // loaded (Dolphin: VertexLoaderManager's normal_cache / tangent_cache / binormal_cache)
    if (count)
    {
        const HostVertex& last = s_verts[base + count - 1];
        if (comps & VC_NRM) memcpy(s_cachedNormal, last.nrm, sizeof(s_cachedNormal));
        if (comps & VC_NBT)
        {
            memcpy(s_cachedTangent, last.tan, sizeof(s_cachedTangent));
            memcpy(s_cachedBinormal, last.bin, sizeof(s_cachedBinormal));
        }
    }
    if (topo != Topo::Tri)
    {
        ExpandLinesPoints(prim, base, count);
        if (s_verts.size() > 60000)
            Flush();
        return;
    }
    // reserve the worst case and write indices through a pointer
    size_t start = s_indices.size();
    s_indices.resize(start + (size_t)count * 3 + 3);   // strips/fans: 3 * (count - 2) at most
    uint32_t* out = s_indices.data() + start;
    auto tri = [&](uint32_t a, uint32_t b, uint32_t c) {
        out[0] = base + a;
        out[1] = base + b;
        out[2] = base + c;
        out += 3;
    };
    switch (prim)
    {
    case 0: case 1:   // quads
        for (uint32_t i = 0; i + 3 < count; i += 4)
        {
            tri(i, i + 1, i + 2);
            tri(i, i + 2, i + 3);
        }
        break;
    case 2:   // triangles
        for (uint32_t i = 0; i + 2 < count; i += 3) tri(i, i + 1, i + 2);
        break;
    case 3:   // strip
        for (uint32_t i = 0; i + 2 < count; i++)
        {
            if (i & 1) tri(i + 1, i, i + 2);
            else tri(i, i + 1, i + 2);
        }
        break;
    case 4:   // fan
        for (uint32_t i = 1; i + 1 < count; i++) tri(0, i, i + 1);
        break;
    }
    s_indices.resize(out - s_indices.data());
    if (s_verts.size() > 60000)
        Flush();
}

void Render_Flush() { Flush(); }

void Render_OnXF(uint32_t addr, uint32_t count)
{
    // (only the parts the shaders read: 0x000-0x0FF and 0x400-0x67F, gfx.h kXfPackedWords)
    uint32_t end = addr + count;
    if ((addr < 0x100 && end > 0) || (addr < 0x680 && end > 0x400)) s_xfDirty = true;
}

void Render_OnCP(uint32_t reg)
{
    // vertex format changes only affect future draws (layout is decoded per draw)
    if (reg >= 0x30 && reg < 0x50) Flush();
}

static void DoEFBCopy();
static void EFBPeek_FrameEnd();

static void ReinterpretEFB(uint32_t pixelFormat);

void Render_OnBP(uint32_t reg, uint32_t oldValue, uint32_t newValue)
{
    // TMEM state (tmem above), as Dolphin's BPWritten: a texture unit register written with a
    // new value (an unchanged write is skipped, as Dolphin skips them) forgets the unit's texture;
    // GXInvalidateTexAll (BP 0x66) forgets every unit's
    if (reg >= 0x80 && reg <= 0xBF)
    {
        if (oldValue != newValue) tmem::ConfigurationChanged(reg, newValue);
        return;
    }
    if (reg == 0x66)
    {
        tmem::InvalidateAll();
        return;
    }
    if (reg == 0x43 && g_videoConfig.efbFormatChanges)
    {
        ReinterpretEFB(newValue & 7);
        return;
    }
    if (reg == 0x52)
    {
        DoEFBCopy();
        return;
    }
    if (reg == 0x55 || reg == 0x56)   // bounding box reset (GXClearBoundingBox)
    {
        BBoxReset(reg, newValue);
        return;
    }
    if (reg == 0x57)   // the PE performance counters back to zero (GXClearPixMetric)
    {
        PerfReset();
        return;
    }
    if (reg == 0x63 && newValue != 0)
    {
        // TMEM preload (GXPreLoadEntireTexture), as Dolphin's BPMEM_PRELOAD_MODE: `count`
        // 32-byte lines from RAM (BP 0x60) to the even bank's line (0x61); RGBA8 tiles (type 3)
        // go 32 bytes to the even bank (AR) and the next 32 to the odd one (GB, line 0x62)
        uint32_t ramAddr = GxRamAddr(BP(0x60));
        uint32_t even = BP(0x61) * 32, odd = BP(0x62) * 32;
        uint32_t count = newValue & 0x7FFF, type = (newValue >> 15) & 3;
        if (type != 3)
        {
            if (even < sizeof(s_tmem))
            {
                uint32_t n = std::min<uint32_t>(count * 32, (uint32_t)sizeof(s_tmem) - even);
                if (PhysRangeOk(ramAddr, n)) memcpy(s_tmem + even, PhysPtr(ramAddr), n);
            }
        }
        else
            for (uint32_t i = 0; i < count && even + 32 <= sizeof(s_tmem) && odd + 32 <= sizeof(s_tmem); i++)
            {
                if (!PhysRangeOk(ramAddr + i * 64, 64)) break;
                memcpy(s_tmem + even, PhysPtr(ramAddr + i * 64), 32);
                memcpy(s_tmem + odd, PhysPtr(ramAddr + i * 64 + 32), 32);
                even += 32;
                odd += 32;
            }
        tmem::InvalidateAll();   // (as Dolphin's BPMEM_PRELOAD_MODE)
        return;
    }
    if (reg == 0x65)   // TLUT load
    {
        uint32_t ramAddr = GxRamAddr(g_gx.bp[0x64]);
        uint32_t tmemAddr = (newValue & 0x3FF) << 9;
        uint32_t count = ((newValue >> 10) & 0x7FF) * 32;
        if (tmemAddr + count <= sizeof(s_tmem) && PhysRangeOk(ramAddr, count))   // (outside RAM: nothing)
            memcpy(s_tmem + tmemAddr, PhysPtr(ramAddr), count);
        tmem::InvalidateAll();   // (as Dolphin's BPMEM_LOADTLUT1)
        return;
    }
    if (reg >= 0xE0 && reg <= 0xE7)
    {
        // TEV color/konst registers: type bit 23 selects konst
        uint32_t idx = (reg - 0xE0) >> 1;
        bool isKonst = (newValue >> 23) & 1;
        if (isKonst)
        {
            if ((reg & 1) == 0)
            {
                g_tevKonst[idx][0] = newValue & 0xFF;
                g_tevKonst[idx][3] = (newValue >> 12) & 0xFF;
            }
            else
            {
                g_tevKonst[idx][2] = newValue & 0xFF;
                g_tevKonst[idx][1] = (newValue >> 12) & 0xFF;
            }
            // konst writes do not change the color register itself
            g_gx.bp[reg] = oldValue;
        }
        return;
    }
}

// ------------------------------------------------------------------ EFB copy / clear / present
struct UtilCB { float rect[4]; float uv[4]; float color[4]; float params[4]; int32_t iparams[4]; uint32_t filt[4]; float copyp[4]; };

// The utility quad (clears, EFB copies) with these constants, color writes and depth
// writes; srcs: the textures it samples (t0, t1) with a linear sampler
static void DrawQuad(GfxShader* ps, const UtilCB& cb, uint8_t writeMask, bool depthWrite, GfxTexture* src0 = nullptr,
                     GfxTexture* src1 = nullptr)
{
    GfxDraw d;
    d.vs = s_quadVS;
    d.ps = ps;
    d.topology = GfxTopology::QuadStrip;
    d.blend.writeMask = writeMask;
    d.depth.test = depthWrite ? 1 : 0;   // (always passes: writes the clear depth)
    d.depth.write = depthWrite ? 1 : 0;
    d.depth.func = 7;
    d.vsConstants = &cb;
    d.vsConstantsSize = sizeof(cb);
    if (src0)
    {
        d.numTextures = 2;
        d.textures[0] = src0;
        d.textures[1] = src1;
        for (int i = 0; i < 2; i++) d.samplers[i].minLinear = d.samplers[i].magLinear = d.samplers[i].mipLinear = 1;
    }
    DrawingIntoEFB();
    Gfx_DrawQuad(d);
}

// The EFB as one value per pixel for what reads it so (copies, peeks, captures): itself, or with
// anti-aliasing its samples resolved, again only if it was drawn into since (Dolphin's
// FramebufferManager::ResolveEFBColorTexture: the hardware's average; ResolveEFBDepthTexture:
// a shader, depth can't be averaged)
static GfxTexture* EFBColorForReading()
{
    if (s_efbSamples == 1) return s_efbColor;
    if (s_efbColorStale)
    {
        Gfx_ResolveTexture(s_efbColorResolved, s_efbColor);
        s_efbColorStale = false;
    }
    return s_efbColorResolved;
}
static GfxTexture* EFBDepthForReading()
{
    if (s_efbSamples == 1) return s_efbDepth;
    if (s_efbDepthStale)
    {
        bool wasEFB = s_targetIsEFB;
        UtilCB cb{};
        cb.rect[0] = -1; cb.rect[1] = 1; cb.rect[2] = 1; cb.rect[3] = -1;
        SetTarget(s_efbDepthResolved, nullptr);
        Gfx_SetViewport(0, 0, (float)s_efbDepthResolved->w, (float)s_efbDepthResolved->h);
        Gfx_SetScissor(0, 0, (int)s_efbDepthResolved->w, (int)s_efbDepthResolved->h);
        DrawQuad(s_resolveDepthPS, cb, GfxWrite_All, false, s_efbDepth, nullptr);
        s_efbDepthStale = false;
        if (wasEFB) SetEFBTarget();   // (the caller's target back; its viewport and scissor are set per draw)
    }
    return s_efbDepthResolved;
}
// The same textures as they are (resolved already by the caller when it reads them): what the
// copy shader binds as t0 / t1, single-sampled whichever of them it reads
static GfxTexture* EFBColorTex() { return s_efbSamples > 1 ? s_efbColorResolved : s_efbColor; }
static GfxTexture* EFBDepthTex() { return s_efbSamples > 1 ? s_efbDepthResolved : s_efbDepth; }

// A change of the EFB's pixel format leaves its bits as they are, so they read as the new
// format: games that depend on it (Dolphin's EFBEmulateFormatChanges setting: what we follow,
// VideoConfig::efbFormatChanges) get the EFB converted, as Dolphin's OnPixelFormatChange. Our
// EFB keeps RGB8 as x / 255 and RGBA6 as x / 63 per channel, Dolphin's layout, so only RGB8 /
// Z24 <-> RGBA6 move bits; RGB565 is stored as 8 bits a channel and needs nothing.
static int s_lastPixelFormat = -1;
static void ReinterpretEFB(uint32_t pf)
{
    int old = s_lastPixelFormat;
    s_lastPixelFormat = (int)pf;
    if (old < 0 || old == (int)pf || !s_reinterpPS) return;
    auto rgb8 = [](int f) { return f == 0 || f == 3; };   // RGB8_Z24 and Z24 read alike
    int type;
    if (rgb8(old) && pf == 1) type = 0;
    else if (old == 1 && rgb8((int)pf)) type = 1;
    else return;
    UtilCB cb{};
    cb.rect[0] = -1; cb.rect[1] = 1; cb.rect[2] = 1; cb.rect[3] = -1;
    cb.iparams[0] = type;
    // (stereoscopic 3D: each eye's EFB)
    ForEachEye([&](int) {
        SetTarget(nullptr, nullptr);
        Gfx_CopyTexture(s_efbColorCopy, 0, 0, s_efbColor, 0, 0, s_efbColor->w, s_efbColor->h);
        SetEFBTarget();
        Gfx_SetViewport(0, 0, (float)EFB_W * s_scale, (float)EFB_H * s_scale);
        Gfx_SetScissor(0, 0, EFB_W * s_scale, EFB_H * s_scale);
        // (anti-aliasing: once per sample, from the multisampled snapshot)
        if (s_efbSamples > 1) DrawQuad(s_reinterpMSPS, cb, GfxWrite_All, false, s_efbColorCopy, nullptr);
        else DrawQuad(s_reinterpPS, cb, GfxWrite_All, false, s_efbColorCopy, s_efbDepthCopy);
    });
    SetEFBTarget();
}

static void ClearEFB(int x0, int y0, int x1, int y1)
{
    bool colorUpd = (BP(0x41) >> 3) & 1;
    bool alphaUpd = ((BP(0x41) >> 4) & 1) && PixelFormat() == 1;
    bool zUpd = (BP(0x40) >> 4) & 1;
    uint32_t ar = BP(0x4F), gb = BP(0x50);
    // ARGB; the EFB keeps only what its format holds, so the clear value loses the rest, as
    // Dolphin's ClearScreen: RGBA6 keeps 6 bits a channel, RGB565 5/6/5 bits and a 16-bit depth
    uint32_t col = ((ar & 0xFFFF) << 16) | (gb & 0xFFFF), z = BP(0x51) & 0xFFFFFF;
    if (PixelFormat() == 1)
    {
        col &= 0xFCFCFCFC;
        col |= (col >> 6) & 0x03030303;
    }
    else if (PixelFormat() == 2)
    {
        col &= 0xF8FCF8;
        col |= (col >> 5) & 0x070007;
        col |= (col >> 6) & 0x000300;
        z = (z & 0xFFFF00) | (z >> 16);
    }
    UtilCB cb{};
    cb.color[0] = ((col >> 16) & 0xFF) / 255.0f;
    cb.color[1] = ((col >> 8) & 0xFF) / 255.0f;
    cb.color[2] = (col & 0xFF) / 255.0f;
    cb.color[3] = (col >> 24) / 255.0f;
    if (PixelFormat() != 1) cb.color[3] = 1.0f;   // (no alpha: it reads as opaque)
    cb.params[0] = (float)z / 16777216.0f;
    cb.rect[0] = -1; cb.rect[1] = 1; cb.rect[2] = 1; cb.rect[3] = -1;
    uint8_t mask = (colorUpd ? GfxWrite_RGB : 0) | (alphaUpd ? GfxWrite_A : 0);
    if (PixelFormat() != 1 && colorUpd) mask |= GfxWrite_A;   // keep alpha at 1 in formats without alpha
    // (stereoscopic 3D: each eye's EFB)
    ForEachEye([&](int) {
        SetEFBTarget();
        Gfx_SetViewport(0, 0, (float)EFB_W * s_scale, (float)EFB_H * s_scale);
        Gfx_SetScissor(x0 * s_scale, y0 * s_scale, x1 * s_scale, y1 * s_scale);
        DrawQuad(s_clearPS, cb, mask, zUpd);
    });
    SetEFBTarget();
}

// Frames the player sees: a new display copy (or an XFB the CPU wrote) counts once per VI
// field at most, which is all the screen can show. g_framesPresented counts every copy to
// the XFB: Crash Tag Team Racing's title loop copies a frame ~20 times a field (our GP
// keeps no pace), and Dragon Ball Z: Sagas makes two copies a frame (one to an XFB the VI
// doesn't show), so their status lines read 1266 and 120 fps. The status line reports this.
uint32_t g_framesShown = 0;
static void CountShown()
{
    extern uint32_t g_viFieldCount;
    static uint32_t lastField = ~0u;
    uint32_t f = g_viFieldCount;   // (written by the CPU thread: a moment stale is fine)
    if (f != lastField)
    {
        lastField = f;
        g_framesShown++;
        // Frame Advance (input/hotkeys.cpp): the frame it let run is shown, so pause again
        extern std::atomic<int> g_frameAdvance;
        extern std::atomic<bool> g_pauseRequested;
        if (g_frameAdvance.exchange(0)) g_pauseRequested = true;
    }
}

static GfxTexture* s_xfbTex = nullptr;
static GfxTexture* s_xfbTexR = nullptr;   // stereoscopic 3D: the right eye's
static GfxTexture* StereoPresent(GfxTexture* left, GfxTexture* right);
static GfxTexture* GbaOverlay(GfxTexture* shown);
int g_screenshotEvery = 0;   // frames between automatic screenshots (0 = off)
uint32_t g_screenshotStart = 0;

// The screenshot hotkey (input/hotkeys.h): the frame just presented, at the internal
// resolution, as a PNG in the game's screenshots folder (as Dolphin's Take Screenshot)
static void ScreenshotIfAsked(GfxTexture* tex)
{
    std::filesystem::path path;
    if (!tex || !Hotkeys_TakeScreenshot(path)) return;
    std::vector<uint8_t> data;
    uint32_t pitch = 0;
    if (!Gfx_ReadTexture(tex, data, pitch)) return;
    // RGBA8 rows (the XFB textures are RGBA8), alpha made opaque
    std::vector<uint32_t> px((size_t)tex->w * tex->h);
    for (uint32_t y = 0; y < tex->h; y++)
    {
        const uint32_t* src = (const uint32_t*)(data.data() + (size_t)y * pitch);
        for (uint32_t x = 0; x < tex->w; x++) px[(size_t)y * tex->w + x] = src[x] | 0xFF000000u;
    }
    Image_Init();   // (the PNG writer, on this thread)
    if (Image_SavePNG(path, tex->w, tex->h, px.data()))
    {
        LOG_INFO("screenshot: {}", path.string());
#ifndef __ANDROID__
        // on screen too, with where it went (the user: the screenshot hotkey said nothing).
        // (Android: the app's own toast below says it, and where it went in the phone's pictures)
        std::u8string u = path.u8string();
        Notice_Post(NoticeKind::Info, "Screenshot saved", std::string(u.begin(), u.end()));
#else
        { void Android_ScreenshotSaved(const std::string&); Android_ScreenshotSaved(path.string()); }   // (into the phone's pictures)
#endif
    }
    else
    {
        LOG_WARN("screenshot: cannot write {}", path.string());
        std::u8string u = path.u8string();
        Notice_Post(NoticeKind::Warning, "Screenshot not saved", "Couldn't write " + std::string(u.begin(), u.end()));
    }
}

static void SaveTextureBMP(GfxTexture* tex, const char* path)
{
    std::vector<uint8_t> data;
    uint32_t pitch = 0;
    if (!tex || !Gfx_ReadTexture(tex, data, pitch)) return;
    // downscale 2x for smaller files
    uint32_t w = tex->w / 2, h = tex->h / 2;
    FILE* f = fopen(path, "wb");
    if (!f) return;
    uint32_t rowBytes = w * 3, pad = (4 - rowBytes % 4) % 4, img = (rowBytes + pad) * h;
    uint8_t hdr[54] = { 'B', 'M' };
    auto put32 = [&](int o, uint32_t v) { memcpy(hdr + o, &v, 4); };
    put32(2, 54 + img); put32(10, 54); put32(14, 40); put32(18, w); put32(22, h);
    hdr[26] = 1; hdr[28] = 24; put32(34, img);
    fwrite(hdr, 1, 54, f);
    std::vector<uint8_t> row(rowBytes + pad);
    for (int y = (int)h - 1; y >= 0; y--)
    {
        const uint8_t* src = data.data() + (size_t)(y * 2) * pitch;
        for (uint32_t x = 0; x < w; x++)
        {
            row[x * 3 + 0] = src[x * 8 + 2];
            row[x * 3 + 1] = src[x * 8 + 1];
            row[x * 3 + 2] = src[x * 8 + 0];
        }
        fwrite(row.data(), 1, row.size(), f);
    }
    fclose(f);
}

// A frame the CPU wrote straight into the XFB in RAM, without an EFB copy: movie players
// do this (Batman: Dark Tomorrow's HVQM4 movies), decoding into the XFB and pointing the VI
// at it. The VI shows that RAM, so we show it too (Dolphin's "real XFB"): the XFB is YUYV
// (Y0 U Y1 V per two pixels, BT.601 video range). Called by the VI (hw/vi.cpp) only when no
// EFB-copy frame has come for a few frames and the RAM changed, so games that draw with the
// GPU never come here.
static GfxTexture* s_ramXfbTex = nullptr;
// the frame shown last, with its post-processing (postprocess.h): what screenshots save
static GfxTexture* s_shownTex = nullptr;
std::unique_lock<std::mutex> GX_SyncGPU();

// A frame to the screen: the post-processing shader and colour correction (postprocess.h) on
// what is shown and in every kind of screenshot, as Dolphin's; in stereo the two eyes'
// pictures put together first (StereoPresent). Then what happens once per frame shown: the
// counts, Free Look, the screenshots (automatic, TAS, the hotkey), the hub link and the live
// settings. The display copy (shown at once) and the VI (Render_PresentVIXFB) come here.
static void ShowFrame(GfxTexture* left, GfxTexture* right)
{
    s_shownTex = GbaOverlay(StereoPresent(left, right));
    Gfx_Present(s_shownTex, 0, 0, 1, 1, s_scale);   // (at the internal resolution)
    g_framesPresented++;
    CountShown();
    FreeLook_Update();   // (the Free Look camera's controls: once per frame shown)
    if (g_screenshotEvery && g_framesPresented >= g_screenshotStart && (g_framesPresented % g_screenshotEvery) == 0)
    {
        char path[64];
        snprintf(path, sizeof(path), "shot_%04u.bmp", g_framesPresented / g_screenshotEvery);
        SaveTextureBMP(s_shownTex, path);
    }
    Tas_OnPresent([](const char* path) { SaveTextureBMP(s_shownTex, path); });
    ScreenshotIfAsked(s_shownTex);
    HubLink_OnFrame();
    ApplyLiveSettings();
    if ((g_framesPresented % 300) == 0)
        LOG_INFO("GX: {} frames, {} shaders (vs {} / ps {}), {} textures", g_framesPresented, s_vsCache.size() + s_psCache.size(),
                 s_vsCache.size(), s_psCache.size(), s_texCache.size());
}

// ---- Frames shown as the VI scans them out (Dolphin's default: "Immediate XFB" off)
// Normally each display copy goes to the screen the moment it is made. That is Dolphin's
// "Immediate XFB", which its settings turn off for 275 games (Hacks ImmediateXFBEnable =
// False: DF_NO_IMMEDIATE_XFB), because they make one picture out of several copies. Star Wars
// Rogue Squadron II renders each frame in two halves of 226 lines and copies each into its
// place in the XFB (plus two small copies to a scratch area): shown as they came, the menus
// were half pictures stretched to the full screen, flickering between the halves. For those
// games each display copy is kept by its RAM address (XfbCopySlot), and once a field the VI
// says which XFB it shows (hw/vi.cpp OutputField): the copies that land in it are put
// together at their lines, newest last, as Dolphin's texture cache stitches XFB copies
// (TextureCacheBase::GetXFBTexture), and that is shown. RECOMP_VI_XFB=1 / 0 turns it on / off
// for any game (to try it).
struct XfbCopy
{
    uint32_t addr = 0, stride = 0, w = 0, lines = 0;   // where in RAM, bytes per line, size (native)
    uint64_t seq = 0;                                   // when it was made (newer covers older)
    uint64_t ramHash = 0;                               // what its RAM held then (XfbRamHash)
    GfxTexture* tex = nullptr;                          // the copy (at the internal resolution)
};
// A look at the RAM a display copy went to (every 64th word): our copies stay on the GPU, so
// that RAM keeps what was in it before. When it changes after the copy, the CPU wrote a
// picture there itself and the copy is no longer what the XFB holds, as Dolphin's texture
// cache drops an XFB copy whose RAM hash changed. Batman: Dark Tomorrow plays its logos and
// movies by decoding them into XFBs its menus' copies had gone to: shown from the copies,
// they were black.
static uint64_t XfbRamHash(uint32_t addr, uint32_t bytes)
{
    if (!PhysRangeOk(addr, bytes)) return 0;
    const uint32_t* p = (const uint32_t*)PhysPtr(addr);
    uint64_t hash = 1469598103934665603ull;
    for (uint32_t i = 0; i < bytes / 4; i += 64) hash = (hash ^ p[i]) * 1099511628211ull;
    return hash;
}
static XfbCopy s_xfbCopies[16];
static uint64_t s_xfbSeq = 0;
static std::atomic<uint64_t> s_xfbSeqMade{ 0 };   // s_xfbSeq for the CPU thread (no copy since: nothing to do)
static uint64_t s_xfbShownSeq = 0;    // the newest copy in the frame last shown
static uint32_t s_xfbShownAddr = 0;   // the XFB last shown
static GfxTexture* s_viXfbTex = nullptr;

bool Render_PresentsAtVI()
{
    static const int force = [] { const char* e = getenv("RECOMP_VI_XFB"); return e ? atoi(e) : -1; }();
    if (force >= 0) return force != 0;
    return (g_videoConfig.dolphinFlags & DF_NO_IMMEDIATE_XFB) != 0;
}

// The VI shows each field at the end of its active lines instead of its start (hw/vi.cpp;
// dolphin_flags.h DF_LATE_XFB_OUTPUT, Dolphin's EarlyXFBOutput = False); only with
// Render_PresentsAtVI, as in Dolphin, where it changes nothing while copies show at once
bool Render_LateXfbOutput() { return (g_videoConfig.dolphinFlags & DF_LATE_XFB_OUTPUT) != 0; }

// The texture a display copy to addr goes into: the one already there for the same place and
// size (made again), else the oldest kept
static GfxTexture*& XfbCopySlot(uint32_t addr, uint32_t stride, uint32_t w, uint32_t lines)
{
    XfbCopy* slot = nullptr;
    for (XfbCopy& c : s_xfbCopies)
        if (c.tex && c.addr == addr && c.stride == stride && c.w == w && c.lines == lines) slot = &c;
    if (!slot)
    {
        slot = &s_xfbCopies[0];
        for (XfbCopy& c : s_xfbCopies)
            if (c.seq < slot->seq) slot = &c;
    }
    slot->addr = addr;
    slot->stride = stride;
    slot->w = w;
    slot->lines = lines;
    slot->seq = ++s_xfbSeq;
    slot->ramHash = XfbRamHash(addr, lines * stride);   // (the RAM as it is at the copy)
    s_xfbSeqMade.store(s_xfbSeq);
    return slot->tex;
}

// The VI shows the XFB at addr this field (w x h, stride bytes a line): the display copies
// in it put together and shown, when one of them is newer than the frame last shown or it's
// another XFB. CPU thread (hw/vi.cpp), with the GPU thread idle, as Render_PresentRamXFB.
std::unique_lock<std::mutex> GX_SyncGPUFor(GameWait why);
// screen: the lines of the whole picture (the TV's: 480 or 574), the XFB's h of them in its
// middle, black above and below (a VI made to scan fewer lines letterboxes, as on a TV).
void Render_PresentVIXFB(uint32_t addr, uint32_t w, uint32_t stride, uint32_t h, uint32_t screen)
{
    if (!w || !h || !stride || w > 1024 || h > 1024) return;
    // the same XFB and no display copy made since it was shown: nothing new, and no wait for
    // the GPU thread (this comes every field)
    static uint64_t seenSeq = 0;
    uint64_t made = s_xfbSeqMade.load();
    if (addr == s_xfbShownAddr && made == seenSeq) return;
    seenSeq = made;
    auto lk = GX_SyncGPUFor(GameWait::GfxXfb);   // (the copies made so far are all in)
    struct Done { ~Done() { Gfx_ThreadDone(false); } } done;
    const uint64_t end = (uint64_t)addr + (uint64_t)h * stride;
    std::vector<const XfbCopy*> in;
    uint64_t newest = 0;
    for (const XfbCopy& c : s_xfbCopies)
        if (c.tex && c.stride == stride && c.addr < end && (uint64_t)c.addr + (uint64_t)c.lines * stride > addr &&
            c.ramHash == XfbRamHash(c.addr, c.lines * c.stride))   // (not overwritten by the CPU since)
        {
            in.push_back(&c);
            newest = std::max(newest, c.seq);
        }
    // nothing drawn into it (a CPU-written XFB: hw/vi.cpp CheckRamXFB shows those), or
    // nothing new since it was last shown
    static int missLogs = 0;
    if (in.empty() && missLogs < 12)
    {
        // (once in a while, with the copies there are: a game whose copies never meet the VI's XFB)
        missLogs++;
        std::string kept;
        for (const XfbCopy& c : s_xfbCopies)
            if (c.tex) kept += std::format(" {:08x}/{}x{}/{}", c.addr, c.w, c.lines, c.stride);
        LOG_INFO("GX: the VI shows the XFB at {:08x} ({}x{}, {} bytes a line), no display copy is in it; kept:{}", addr, w, h,
                 stride, kept);
    }
    if (in.empty() || (addr == s_xfbShownAddr && newest <= s_xfbShownSeq)) return;
    s_xfbShownAddr = addr;
    s_xfbShownSeq = newest;
    if (screen < h || screen > 1024) screen = h;
    const uint32_t top = (screen - h) / 2;   // (the XFB's first line on the screen)
    const uint32_t W = w * s_scale, H = screen * s_scale;
    if (!s_viXfbTex || s_viXfbTex->w != W || s_viXfbTex->h != H)
    {
        Gfx_Release(s_viXfbTex);
        s_viXfbTex = Gfx_CreateTexture(W, H, 1, GfxFormat::RGBA8, GfxTex_RenderTarget);
        if (!s_viXfbTex) return;
    }
    static const float black[4] = { 0, 0, 0, 1 };
    Gfx_ClearColor(s_viXfbTex, black);   // (lines no copy covers: black, as the game's cleared XFB)
    std::sort(in.begin(), in.end(), [](const XfbCopy* a, const XfbCopy* b) { return a->seq < b->seq; });
    for (const XfbCopy* c : in)
    {
        // its first line in this XFB (before the XFB's start: its top cut off)
        int64_t line = ((int64_t)c->addr - (int64_t)addr) / (int64_t)stride;
        int64_t from = std::max<int64_t>(0, -line), to = std::min<int64_t>(c->lines, (int64_t)h - line);
        if (to <= from) continue;
        uint32_t cw = std::min(c->tex->w, W);
        Gfx_CopyTexture(s_viXfbTex, 0, (uint32_t)((top + line + from) * s_scale), c->tex, 0, (uint32_t)(from * s_scale), cw,
                        (uint32_t)((to - from) * s_scale));
    }
    ShowFrame(s_viXfbTex, nullptr);
}

void Render_PresentRamXFB(uint32_t addr, uint32_t w, uint32_t h)
{
    if (!w || !h || w > 1024 || h > 1024) return;
    std::unique_lock<std::mutex> GX_SyncGPUFor(GameWait);
    auto lk = GX_SyncGPUFor(GameWait::GfxXfb);   // the GPU thread is idle while we use the device
    struct Done { ~Done() { Gfx_ThreadDone(false); } } done;   // (then let the device go: OpenGL's context back to the GPU thread)
    static std::vector<uint32_t> rgba;
    rgba.resize((size_t)w * h);
    const uint8_t* p = PhysPtr(addr);
    auto clamp8 = [](int v) { return (uint32_t)(v < 0 ? 0 : v > 255 ? 255 : v); };
    for (uint32_t y = 0; y < h; y++)
        for (uint32_t x = 0; x < w; x += 2)
        {
            const uint8_t* q = p + ((size_t)y * w + x) * 2;
            int u = q[1] - 128, v = q[3] - 128;
            for (int k = 0; k < 2; k++)
            {
                int c = 298 * ((k ? q[2] : q[0]) - 16);
                uint32_t r = clamp8((c + 409 * v + 128) >> 8);
                uint32_t g = clamp8((c - 100 * u - 208 * v + 128) >> 8);
                uint32_t b = clamp8((c + 516 * u + 128) >> 8);
                rgba[(size_t)y * w + x + k] = r | (g << 8) | (b << 16) | 0xFF000000u;
            }
        }
    if (!s_ramXfbTex || s_ramXfbTex->w != w || s_ramXfbTex->h != h)
    {
        Gfx_Release(s_ramXfbTex);
        s_ramXfbTex = Gfx_CreateTexture(w, h, 1, GfxFormat::RGBA8, 0);
        LOG_INFO("GX: showing a frame the CPU wrote to the XFB at {:08x} ({}x{})", addr, w, h);
    }
    if (!s_ramXfbTex) return;
    Gfx_UpdateTexture(s_ramXfbTex, rgba.data(), w * 4);
    gxstats::Count(GxCount::TexturesUploaded);
    // (as a frame the GPU drew: the XFB copy below; in stereo the same picture for both eyes)
    s_shownTex = GbaOverlay(StereoPresent(s_ramXfbTex, s_otherEFB.color ? s_ramXfbTex : nullptr));
    Gfx_Present(s_shownTex, 0, 0, 1, 1, 1);
    g_framesPresented++;
    CountShown();
    FreeLook_Update();   // (the Free Look camera's controls: once per frame shown)
    Tas_OnPresent([](const char* path) { SaveTextureBMP(s_shownTex, path); });
    ScreenshotIfAsked(s_shownTex);
    HubLink_OnFrame();
    ApplyLiveSettings();
}

// EFB copies into RAM, as on the console, for the games Dolphin runs with "Store EFB Copies to
// Texture Only" off (dolphin_flags.h DF_EFB_COPY_TO_RAM, g_videoConfig.efbCopiesToRam).
// Otherwise a copy lives only on the GPU and is found again by its exact address, which is
// enough for most games. Some read their copies with the CPU (Super Mario Sunshine: Dolphin's
// testers found parts of its gameplay depend on it), or build one texture out of several
// copies.
//
// As Dolphin's hybrid EFB copies with deferred writes (TextureCacheBase::CopyRenderTargetToRam,
// FlushEFBCopies; its default bDeferEFBCopies): the copy is made twice, once on the GPU as
// any copy (s_efbCopies, what textures at that address use while RAM still holds what was
// written there) and once at the game's own resolution with the RAM filter, which is read
// back without waiting (Gfx_StartReadback) and queued. The queue is written into RAM, in the
// copy format's texture format, only when the game can look: at a draw-done or a PE token
// (the game waits on those before it reads what the GPU made) and at the end of a frame
// (FlushRamCopies). This waited for the GPU and re-made the texture from RAM after every
// copy, several times a frame in Sunshine, which made it run slower than in Dolphin (above
// all on phones, whose GPU works a frame or more behind). Games Dolphin marks
// DF_NO_DEFER_EFB_COPIES have each copy written at once.
struct RamCopyTarget { GfxTexture* tex = nullptr; GfxReadback* rb = nullptr; };
struct PendingRamCopy { RamCopyTarget t; uint32_t destAddr, tw, th, fmt, stride; };
// The copy format of a display copy into RAM (EFBCopyToRam, WriteRamCopy): the XFB itself, YUYV,
// for the games Dolphin runs with "Store XFB Copies to Texture Only" off (DF_XFB_TO_RAM)
static constexpr uint32_t kXfbRamFormat = 0x100;
static std::unordered_map<uint32_t, std::vector<RamCopyTarget>> s_ramCopyFree;   // by w << 16 | h
static std::vector<PendingRamCopy> s_pendingRamCopies;

// Kicking the GPU for copies into RAM, as Dolphin (VertexManagerBase::OnEFBCopyToRAM / OnDraw):
// once a copy is drawn, what is recorded goes to the GPU at once, so when the game syncs
// (draw done, a token: FlushRamCopies) the GPU has done it or nearly, instead of starting on
// the whole frame then while this thread waits. Not with fewer than 10 batches since the last
// copy (Dolphin's MINIMUM_DRAW_CALLS_PER_COMMAND_BUFFER_FOR_READBACK): those wait for 10 more.
static constexpr uint32_t kMinDrawsPerKick = 10;
static uint32_t s_batchCounter = 0;      // batches drawn (Flush)
static uint32_t s_lastCopyBatch = 0;     // the counter at the last copy into RAM
static bool s_copyKickPending = false;   // a copy waits for enough batches to be kicked

// (test aid: RECOMP_COPY_KICK=0 turns the kicks off, to compare)
static const bool s_copyKicks = [] {
    const char* e = getenv("RECOMP_COPY_KICK");
    return !e || *e != '0';
}();

static void Kick()
{
    gxstats::Count(GxCount::Kicks);
    Gfx_Kick();
}

static void OnCopyToRam()
{
    if (g_videoConfig.efbCopiesNoDefer || !s_copyKicks) return;   // (no defer: written at once, the wait is right there)
    if (s_batchCounter - s_lastCopyBatch < kMinDrawsPerKick)
        s_copyKickPending = true;
    else
    {
        Kick();
        s_copyKickPending = false;
    }
    s_lastCopyBatch = s_batchCounter;
}

static void OnBatchDrawn()
{
    s_batchCounter++;
    if (s_copyKickPending && s_batchCounter - s_lastCopyBatch >= kMinDrawsPerKick)
    {
        Kick();
        s_copyKickPending = false;
    }
}

static void WriteRamCopy(PendingRamCopy& pc)
{
    GxTimer writeTimer(GxStep::RamWrite);
    gxstats::Count(GxCount::RamCopies);
    const uint8_t* data = nullptr;
    uint32_t pitch = 0;
    uint32_t texFmt = GXTex_CopyTexFormat(pc.fmt);
    bool mapped;
    {
        GxTimer t(GxStep::RamWait);
        mapped = Gfx_MapReadback(pc.t.rb, data, pitch, true);
    }
    if (mapped && pc.fmt == kXfbRamFormat)
    {
        // The XFB: two pixels in four bytes, Y0 U Y1 V (U and V from the pair's average), rows
        // `stride` bytes apart, as Dolphin's XFB encoder (TextureConversionShader
        // WriteXFBEncoder: its constants from hardware tests, on colours 0..1, /256)
        const uint32_t rowBytes = pc.tw * 2;
        const uint64_t bytes = (uint64_t)(pc.th - 1) * pc.stride + rowBytes;
        if (pc.th && PhysRangeOk(pc.destAddr, (uint32_t)std::min<uint64_t>(bytes, 0xFFFFFFFFu)))
        {
            uint8_t* ram = PhysPtr(pc.destAddr);
            for (uint32_t y = 0; y < pc.th; y++)   // (xfb_encode.h: one row at a time)
                XfbEncodeRow(data + (size_t)y * pitch, pc.tw, ram + (size_t)y * pc.stride);
            // the frames shown as the VI scans them out keep the copies that went there: they
            // still are what the XFB holds (XfbCopy::ramHash, taken again)
            for (XfbCopy& c : s_xfbCopies)
                if (c.tex && c.addr == pc.destAddr) c.ramHash = XfbRamHash(c.addr, c.lines * c.stride);
            // textures read from that memory (a game drawing its last frame behind a pause menu)
            // decode again from RAM, as below for EFB copies
            const uint64_t end = (uint64_t)pc.destAddr + bytes;
            for (auto& [key, e] : s_texCache)
            {
                uint32_t a = (uint32_t)key, f = (uint32_t)(key >> 32) & 15;
                uint32_t w = (uint32_t)(key >> 36) & 0x7FF, h = (uint32_t)(key >> 47) & 0x7FF;
                if (a < end && (uint64_t)a + GXTex_Size(f, w, h) > pc.destAddr) e.hashedFrame = e.dataHashFrame = ~0u;
            }
        }
        Gfx_UnmapReadback(pc.t.rb);
    }
    else if (mapped)
    {
        // (an EFB without alpha reads as opaque: the copy shader sees to it, SetCopyParams)
        // where it goes: rows of blocks `stride` bytes apart (BP 0x4D, in 32-byte units)
        uint32_t bh = GXTex_BlockH(texFmt);
        uint32_t rows = (pc.th + bh - 1) / bh, rowBytes = GXTex_Size(texFmt, pc.tw, bh);
        uint64_t bytes = (uint64_t)(rows - 1) * pc.stride + rowBytes;
        if (PhysRangeOk(pc.destAddr, (uint32_t)std::min<uint64_t>(bytes, 0xFFFFFFFFu)))
        {
            GXTex_EncodeCopy(PhysPtr(pc.destAddr), (uint32_t)bytes, pc.stride, data, pitch, pc.tw, pc.th, pc.fmt);
            // textures over the range decode again from RAM, even ones already checked this frame
            uint64_t end = (uint64_t)pc.destAddr + bytes;
            for (auto& [key, e] : s_texCache)
            {
                uint32_t a = (uint32_t)key, f = (uint32_t)(key >> 32) & 15;
                uint32_t w = (uint32_t)(key >> 36) & 0x7FF, h = (uint32_t)(key >> 47) & 0x7FF;
                if (a < end && (uint64_t)a + GXTex_Size(f, w, h) > pc.destAddr) e.hashedFrame = e.dataHashFrame = ~0u;
            }
            // the GPU copy at that address stays good while RAM holds what was just written
            // (Dolphin re-hashes it once the RAM is written: FlushEFBCopy)
            auto ec = s_efbCopies.find(pc.destAddr);
            if (ec != s_efbCopies.end() && PhysRangeOk(pc.destAddr, ec->second.ramSize))
                ec->second.ramHash = Hash64(PhysPtr(pc.destAddr), ec->second.ramSize);
        }
        Gfx_UnmapReadback(pc.t.rb);
    }
    s_ramCopyFree[(pc.tw << 16) | pc.th].push_back(pc.t);
}

// The queued copies into RAM, in the order they were made (a later one to the same place wins)
static void FlushRamCopies()
{
    if (s_pendingRamCopies.empty()) return;
    gxstats::Count(GxCount::RamWaits);
    for (PendingRamCopy& pc : s_pendingRamCopies) WriteRamCopy(pc);
    s_pendingRamCopies.clear();
}
void Render_FlushRamCopies() { FlushRamCopies(); }

static void EFBCopyToRam(uint32_t destAddr, const UtilCB& cb, uint32_t fmt, uint32_t tw, uint32_t th)
{
    // (a display copy may be taller than the EFB: its lines scaled up, up to 1024)
    const bool xfb = fmt == kXfbRamFormat;
    uint32_t texFmt = xfb ? 0 : GXTex_CopyTexFormat(fmt);
    if (texFmt == ~0u || tw > EFB_W || th > (xfb ? 1024u : EFB_H)) return;
    std::vector<RamCopyTarget>& free = s_ramCopyFree[(tw << 16) | th];
    RamCopyTarget t;
    if (!free.empty())
    {
        t = free.back();
        free.pop_back();
    }
    else
    {
        t.tex = Gfx_CreateTexture(tw, th, 1, GfxFormat::RGBA8, GfxTex_RenderTarget);
        t.rb = Gfx_CreateReadback(GfxFormat::RGBA8, tw, th);
        if (!t.tex || !t.rb) return;
    }
    SetTarget(t.tex, nullptr);
    Gfx_SetViewport(0, 0, (float)tw, (float)th);
    Gfx_SetScissor(0, 0, (int)tw, (int)th);
    DrawQuad(s_copyPS, cb, GfxWrite_All, false, EFBColorTex(), EFBDepthTex());   // (the EFB itself, as DoEFBCopy's)
    Gfx_StartReadback(t.rb, t.tex);
    s_pendingRamCopies.push_back({ t, destAddr, tw, th, fmt, (BP(0x4D) & 0x3FF) * 32 });
    if (g_videoConfig.efbCopiesNoDefer) FlushRamCopies();
    else OnCopyToRam();
}

// The copy shader's filter, gamma and clamp (Dolphin's TextureCacheBase::CopyEFBToCacheEntry).
// The copy filter (BP 0x53/0x54, seven 6-bit weights: two for the row above, three for this row,
// two for the row below; 64 in all = unchanged) is the hardware's deflicker filter. A copy kept
// on the GPU (forRam false) gets all of it on its own row, as Dolphin's default "disable copy
// filter": the blur is gone but the sum still sets the brightness, which some games use. A copy
// into RAM gets the filter itself (Dolphin's RAM coefficients), as the CPU may read it.
static void SetCopyParams(UtilCB& cb, uint32_t ctl, int sy, int sh, bool forRam)
{
    uint32_t f0 = BP(0x53), f1 = BP(0x54);
    uint32_t w[7] = { f0 & 63, (f0 >> 6) & 63, (f0 >> 12) & 63, (f0 >> 18) & 63, f1 & 63, (f1 >> 6) & 63, (f1 >> 12) & 63 };
    uint32_t above = w[0] + w[1], mid = w[2] + w[3] + w[4], below = w[5] + w[6];
    if (!forRam)
    {
        mid += above + below;
        above = below = 0;
    }
    cb.filt[0] = above;
    cb.filt[1] = mid;
    cb.filt[2] = below;
    cb.filt[3] = PixelFormat() == 1 ? 1 : 0;   // the EFB has alpha (RGBA6); else it reads as 255
    // the rows the filter may read: the copy's own top and bottom when it clamps there (copy
    // control bits 0, 1), else the EFB's (the hardware reads the bus past them)
    float rows = (float)(EFB_H * s_scale);
    int top = (ctl & 1) ? sy : 0, bottom = (ctl & 2) ? sy + sh : EFB_H;
    cb.copyp[0] = ((float)(top * s_scale) + 0.5f) / rows;
    cb.copyp[1] = ((float)(bottom * s_scale - 1) + 0.5f) / rows;
    cb.copyp[2] = forRam ? 1.0f / EFB_H : 1.0f / rows;   // one row
    // gamma (copy control bits 7-8): 1.0, 1.7, 2.2 (and 2.2 for the reserved value)
    static const float kGamma[4] = { 1.0f, 1.7f, 2.2f, 2.2f };
    cb.copyp[3] = 1.0f / kGamma[(ctl >> 7) & 3];
}

static void DoEFBCopy()
{
    // test aid RECOMP_TEST_EFB_POKE=1: a 64x64 magenta square poked at (32,32) before every
    // display copy, as a game's CPU would (no game in the test hub pokes the EFB); it must show
    static const bool testPoke = getenv("RECOMP_TEST_EFB_POKE") != nullptr;
    if (testPoke && ((BP(0x52) >> 14) & 1))
        for (uint32_t y = 32; y < 96; y++)
            for (uint32_t x = 32; x < 96; x++) EfbPokeLocked(0xC8000000u | (y << 12) | (x << 2), 0xFFFF00FFu);   // (this is the GX thread: not the game thread's staging)
    ApplyEfbPokes();   // (a copy reads what the CPU poked: Avatar's videos)
    GxTimer copyTimer(GxStep::EfbCopy);
    gxstats::Count(GxCount::EfbCopies);
    uint32_t ctl = BP(0x52);
    uint32_t src = BP(0x49), size = BP(0x4A);
    int sx = src & 0x3FF, sy = (src >> 10) & 0x3FF;
    int sw = (size & 0x3FF) + 1, sh = ((size >> 10) & 0x3FF) + 1;
    bool toXFB = (ctl >> 14) & 1;
    bool clear = (ctl >> 11) & 1;
    bool half = (ctl >> 9) & 1;
    uint32_t destAddr = GxRamAddr(BP(0x4B));
    // A display copy ends the bounding box's measuring, as Dolphin's (BPStructs,
    // BPMEM_TRIGGER_EFB_COPY: an XFB copy disables it, and so does one it drops for starting
    // outside the EFB, "to match the side effects of the non-failure path")
    if (toXFB) s_bboxActive = false;
    // A copy past the EFB's edge (the sizes are 10 bits): the hardware reads junk past it.
    // As Dolphin (BPStructs, BPMEM_TRIGGER_EFB_COPY): a copy that starts outside the EFB does
    // nothing at all (not even its clear), and one that runs past the edge is cut there. The
    // arcade Virtual Console games make these; Mario Kart Wii online a 4x4 one at (328,1020).
    if (sx + sw > EFB_W || sy + sh > EFB_H)
    {
        if (sx >= EFB_W || sy >= EFB_H) return;
        sw = std::min(sw, EFB_W - sx);
        sh = std::min(sh, EFB_H - sy);
    }
    // a copy with no destination stride (BP 0x4D) writes nothing (its clear still happens)
    const bool copies = (BP(0x4D) & 0x3FF) != 0;

    // The copies below read the EFB itself (Dolphin: TextureCacheBase::CopyRenderTargetToTexture
    // samples the EFB framebuffer's own textures): they draw into other textures, so the EFB is
    // only unbound as the target first. Before, every copy first copied the whole EFB, colour and
    // depth at the internal resolution, into snapshot textures and read those: two full-screen
    // copies per EFB copy, whatever its size (at 3x some 24 MB of copying each; Super Mario
    // Sunshine makes about three a frame).
    SetTarget(nullptr, nullptr);
    // (with anti-aliasing they read the EFB resolved: the part this copy needs, made now)
    if (copies && s_efbSamples > 1)
    {
        if (!toXFB && PixelFormat() == 3) EFBDepthForReading();
        else EFBColorForReading();
    }

    float u0 = (float)sx / EFB_W, v0 = (float)sy / EFB_H, u1 = (float)(sx + sw) / EFB_W, v1 = (float)(sy + sh) / EFB_H;

    if (Capturing())
        CaptureLog(std::format("efbcopy ctl={:06x} src=({},{} {}x{}) dest={:08x} xfb={} clear={} pf={} blend={:06x} zmode={:06x} "
                               "clearcol={:04x}{:04x} clearz={:06x}",
                               ctl, sx, sy, sw, sh, destAddr, toXFB, clear, PixelFormat(), BP(0x41), BP(0x40), BP(0x4F) & 0xFFFF,
                               BP(0x50) & 0xFFFF, BP(0x51) & 0xFFFFFF));
    if (copies && toXFB)
    {
        // The display copy: through the copy shader (its filter, gamma, alpha made opaque),
        // scaled vertically by the copy's y scale (BP 0x4E; control bit 10 inverts it): lines =
        // 1 + (source height - 1) * scale, as Dolphin. Games rendering at half height (field
        // rendering, 3x MSAA) stretch it back here.
        uint32_t ys = BP(0x4E) & 0x1FF;
        float yScale = ys == 0 ? 1.0f : (ctl >> 10) & 1 ? 256.0f / (float)ys : (float)ys / 256.0f;
        uint32_t lines = std::clamp<uint32_t>((uint32_t)(1.0f + (float)(sh - 1) * yScale), 1, 1024);
        uint32_t w = sw * s_scale, h = lines * s_scale;
        // RECOMP_XFB_LOG=<n>: the first n display copies (where from, where to, the lines and
        // stride), for a game whose picture is made of several copies
        static int xfbLogLeft = [] { const char* e = getenv("RECOMP_XFB_LOG"); return e ? atoi(e) : 0; }();
        if (xfbLogLeft > 0 && xfbLogLeft--)
            LOG_INFO("GX: display copy src=({},{} {}x{}) -> {:08x}, {} lines, stride {} bytes, y scale {:03x}, ctl {:06x}",
                     sx, sy, sw, sh, destAddr, lines, (BP(0x4D) & 0x3FF) * 32, ys, ctl);
        // shown at once (s_xfbTex), or kept by its address until the VI shows that XFB
        // (Render_PresentsAtVI: XfbCopySlot)
        const bool atVI = Render_PresentsAtVI();
        GfxTexture*& xfb = atVI ? XfbCopySlot(destAddr, (BP(0x4D) & 0x3FF) * 32, sw, lines) : s_xfbTex;
        if (!xfb || xfb->w != w || xfb->h != h)
        {
            Gfx_Release(xfb);
            xfb = Gfx_CreateTexture(w, h, 1, GfxFormat::RGBA8, GfxTex_RenderTarget);
        }
        UtilCB xcb{};
        xcb.rect[0] = -1; xcb.rect[1] = 1; xcb.rect[2] = 1; xcb.rect[3] = -1;
        xcb.uv[0] = u0; xcb.uv[1] = v0; xcb.uv[2] = u1; xcb.uv[3] = v1;
        xcb.iparams[0] = 16;   // the XFB
        SetCopyParams(xcb, ctl, sy, sh, false);
        SetTarget(xfb, nullptr);
        Gfx_SetViewport(0, 0, (float)w, (float)h);
        Gfx_SetScissor(0, 0, (int)w, (int)h);
        DrawQuad(s_copyPS, xcb, GfxWrite_All, false, EFBColorTex(), EFBDepthTex());
        // into RAM too, as YUYV, at the game's own size and with the copy filter (a game that
        // reads its XFB: Dolphin's "Store XFB Copies to Texture Only" off, DF_XFB_TO_RAM;
        // written with the other copies into RAM, at the end of this frame: FlushRamCopies)
        if (g_videoConfig.xfbToRam)
        {
            UtilCB rcb = xcb;
            SetCopyParams(rcb, ctl, sy, sh, true);
            EFBCopyToRam(destAddr, rcb, kXfbRamFormat, sw, lines);
        }
        // stereoscopic 3D: the right eye's picture from its EFB too (shown at once only: the
        // frames the VI shows are made of one eye's copies)
        if (s_otherEFB.color && !atVI)
        {
            if (!s_xfbTexR || s_xfbTexR->w != w || s_xfbTexR->h != h)
            {
                Gfx_Release(s_xfbTexR);
                s_xfbTexR = Gfx_CreateTexture(w, h, 1, GfxFormat::RGBA8, GfxTex_RenderTarget);
            }
            SelectEye(1);
            SetTarget(nullptr, nullptr);
            if (s_efbSamples > 1) EFBColorForReading();
            SetTarget(s_xfbTexR, nullptr);
            Gfx_SetViewport(0, 0, (float)w, (float)h);
            Gfx_SetScissor(0, 0, (int)w, (int)h);
            DrawQuad(s_copyPS, xcb, GfxWrite_All, false, EFBColorTex(), EFBDepthTex());
            SelectEye(0);
        }
        EFBPeek_FrameEnd();
        FlushRamCopies();   // (the end of a frame: as Dolphin's OnFrameEnd)
        // shown at once; for a game Dolphin's settings cap (CapImmediateXFB: Lost Kingdoms II,
        // Xenoblade Chronicles) only the first copy of a VI field, as its Presenter::ImmediateSwap
        bool capped = false;
        if (!atVI && (g_videoConfig.dolphinFlags & DF_CAP_IMMEDIATE_XFB))
        {
            extern uint32_t g_viFieldCount;
            static uint32_t shownField = ~0u;
            const uint32_t field = g_viFieldCount;   // (the CPU thread's: a moment stale is fine)
            capped = field == shownField;
            shownField = field;
        }
        if (!atVI && !capped) ShowFrame(s_xfbTex, s_otherEFB.color ? s_xfbTexR : nullptr);
        s_frame++;
        PoolCleanup();
        // evict textures and EFB copies unused for ~600 frames so VRAM stays bounded
        if ((s_frame % 300) == 0)
        {
            for (auto* cache : { &s_texCache })
                for (auto it = cache->begin(); it != cache->end();)
                {
                    if (s_frame - it->second.lastFrame > 600) { ReleaseTex(it->second); it = cache->erase(it); }
                    else ++it;
                }
            for (auto it = s_efbCopies.begin(); it != s_efbCopies.end();)
            {
                if (s_frame - it->second.lastFrame > 600) { ReleaseTex(it->second); it = s_efbCopies.erase(it); }
                else ++it;
            }
        }
    }
    else if (copies)
    {
        // copy to texture: the format is control bits 3-6 with its lowest bit moved to the top
        uint32_t tp = (ctl >> 3) & 0xF;
        uint32_t fmt;
        fmt = (tp >> 1) | ((tp & 1) << 3);
        bool intensity = (ctl >> 15) & 1;
        bool depthSrc = PixelFormat() == 3;
        uint32_t tw = half ? std::max(1, sw / 2) : sw;
        uint32_t th = half ? std::max(1, sh / 2) : sh;
        // at the internal resolution, or the console's own (Graphics > Scaled EFB copies: off, each
        // copy texel is read from the middle of the EFB pixels it covers, as Dolphin's copy at 1x)
        const uint32_t copyScale = ScaledEfbCopies() ? (uint32_t)s_scale : 1u;
        uint32_t rw = tw * copyScale, rh = th * copyScale;
        // graphics mods (graphics_mods.h; Dolphin's BeforeEFB, before the copy into RAM too): this
        // copy left out, or made at another size (scale: 1 = the console's resolution, as
        // Dolphin's native-resolution bloom mods). Left out, the game reads what RAM holds there.
        if (GraphicsMods_BeforeEFB(tw, th, GXTex_CopyTexFormat(fmt), rw, rh))
        {
            auto old = s_efbCopies.find(destAddr);
            if (old != s_efbCopies.end())
            {
                ReleaseTex(old->second);
                s_efbCopies.erase(old);
            }
        }
        else if (rw > 0 && rh > 0)
        {
            UtilCB cb{};
            cb.rect[0] = -1; cb.rect[1] = 1; cb.rect[2] = 1; cb.rect[3] = -1;
            cb.uv[0] = u0; cb.uv[1] = v0; cb.uv[2] = u1; cb.uv[3] = v1;
            cb.params[2] = 1.0f / EFB_W;
            cb.params[3] = 1.0f / EFB_H;
            cb.iparams[0] = fmt;
            // the YUV conversion: intensity formats with automatic conversion (control bit 16), as
            // Dolphin (is_intensity_format = intensity_fmt && auto_conv)
            cb.iparams[1] = intensity && ((ctl >> 16) & 1) ? 1 : 0;
            cb.iparams[2] = depthSrc ? 1 : 0;
            cb.iparams[3] = half ? 1 : 0;
            if (g_videoConfig.efbCopiesToRam)
            {
                // into RAM as well (EFBCopyToRam: queued, with the RAM copy filter)
                UtilCB rcb = cb;
                SetCopyParams(rcb, ctl, sy, sh, true);
                EFBCopyToRam(destAddr, rcb, fmt, tw, th);
            }
            SetCopyParams(cb, ctl, sy, sh, false);

            TexEntry& e = s_efbCopies[destAddr];
            if (!e.tex || e.w != rw || e.h != rh)
            {
                ReleaseTex(e);
                CreateTexture(e, rw, rh, 1, nullptr, true);
            }
            SetTarget(e.tex, nullptr);
            Gfx_SetViewport(0, 0, (float)rw, (float)rh);
            Gfx_SetScissor(0, 0, (int)rw, (int)rh);
            DrawQuad(s_copyPS, cb, GfxWrite_All, false, EFBColorTex(), EFBDepthTex());
            // stereoscopic 3D: the right eye's copy from its EFB too (as Dolphin's layered copy);
            // a depth copy of a game Dolphin's settings give "mono depth" (StereoEFBMonoDepth:
            // Luigi's Mansion) is the left eye's for both, as its TextureConverterShaderGen
            if (s_otherEFB.color && !(depthSrc && (g_videoConfig.dolphinFlags & DF_STEREO_MONO_DEPTH)))
            {
                if (!e.texR || e.texR->w != rw || e.texR->h != rh)
                {
                    Gfx_Release(e.texR);
                    e.texR = Gfx_CreateTexture(rw, rh, 1, GfxFormat::RGBA8, GfxTex_RenderTarget);
                }
                SelectEye(1);
                SetTarget(nullptr, nullptr);
                if (s_efbSamples > 1)
                {
                    if (depthSrc) EFBDepthForReading();
                    else EFBColorForReading();
                }
                SetTarget(e.texR, nullptr);
                Gfx_SetViewport(0, 0, (float)rw, (float)rh);
                Gfx_SetScissor(0, 0, (int)rw, (int)rh);
                DrawQuad(s_copyPS, cb, GfxWrite_All, false, EFBColorTex(), EFBDepthTex());
                SelectEye(0);
            }
            else if (e.texR)
            {
                Gfx_Release(e.texR);
                e.texR = nullptr;
            }
            // graphics mods' custom_pipeline (Dolphin's AfterEFB and ApplyMaterialToCacheEntry): each
            // material of the copy's mods drawn over it, then the next of its chain over that. The
            // result goes to another texture (one can't be read and drawn into at once), which then
            // takes the copy's place; the old one goes back to the pool for the next pass.
            for (const GraphicsModMaterial* first : GraphicsMods_AfterEFB(tw, th, GXTex_CopyTexFormat(fmt)))
                for (const GraphicsModMaterial* m = first; m; m = m->next.get())
                {
                    GfxTexture* out = PoolTake(rw, rh, 1, GfxTex_RenderTarget);
                    if (!out) out = Gfx_CreateTexture(rw, rh, 1, GfxFormat::RGBA8, GfxTex_RenderTarget);
                    if (!out) break;
                    if (!PostProcess_DrawMaterial(*m, e.tex, out, (uint32_t)s_scale))
                    {
                        PoolPut(out);
                        break;   // (its shaders don't compile: the copy stays as it was)
                    }
                    std::swap(e.tex, out);
                    if (e.pooled) PoolPut(out);
                    else Gfx_Release(out);
                    e.pooled = true;
                    // (stereoscopic 3D: the right eye's copy the same way)
                    if (e.texR)
                        if (GfxTexture* outR = Gfx_CreateTexture(rw, rh, 1, GfxFormat::RGBA8, GfxTex_RenderTarget))
                        {
                            if (PostProcess_DrawMaterial(*m, e.texR, outR, (uint32_t)s_scale)) std::swap(e.texR, outR);
                            Gfx_Release(outR);
                        }
                }
            // remember the RAM content so later CPU-side uploads invalidate the copy
            static const uint32_t bppTable[16] = { 4, 8, 8, 16, 16, 16, 32, 8, 8, 8, 8, 16, 16, 16, 16, 16 };
            e.ramSize = std::max<uint32_t>(32, tw * th * bppTable[fmt & 15] / 8);
            // The RAM under the copy is filled with the clear byte (EFBToTextureClearByte: 0 unless
            // Dolphin's settings for the game give another), as Dolphin's UninitializeEFBMemory
            // does for every copy kept on the GPU. The hardware writes the copy there, so a game
            // that later puts other data over part of it and reads that (a texture loaded over
            // only some of the copy's memory) sees what was copied, not RAM from before. Left
            // alone, Rogue Leader drew a frame of colour noise on the way to mission select: CMPR
            // textures it reads at 00d85ca0 and 00d9b1e0 lie in a 640x480 copy's memory at
            // 00d2a7a0 that our RAM still had old data in (zeros decode as black, as Dolphin
            // shows). Rhythm Heaven Fever fills that memory with zeros itself, so RAM already
            // zero wouldn't change and the copy would stay in use; Excite Truck reads the RAM,
            // which 255 resembles more
            // (a row of blocks at a time, with the copy's own stride, BP 0x4D, as Dolphin: blocks
            // are 8 lines high for 4-bit formats, 4 for the others)
            if (g_videoConfig.efbClearByte >= 0 && !g_videoConfig.efbCopiesToRam)
            {
                const uint32_t blockH = bppTable[fmt & 15] == 4 ? 8 : 4;
                const uint32_t rows = std::max(1u, (th + blockH - 1) / blockH);
                const uint32_t rowBytes = e.ramSize / rows, stride = (BP(0x4D) & 0x3FF) * 32;
                for (uint32_t r = 0; r < rows; r++)
                {
                    const uint32_t at = destAddr + r * (stride ? stride : rowBytes);
                    if (PhysRangeOk(at, rowBytes)) memset(PhysPtr(at), g_videoConfig.efbClearByte, rowBytes);
                }
            }
            e.ramHash = PhysRangeOk(destAddr, e.ramSize) ? Hash64(PhysPtr(destAddr), e.ramSize) : 0;
            e.hashedFrame = s_frame;
            e.efbCopy = true;
            e.copySeq = ++s_copySeq;   // a texture-size view of it (PaddedCopy) needs refreshing
            e.lastFrame = s_frame;
            if (Capturing())
            {
                // (numbered in copy order: a game can copy to the same address twice in a frame)
                static unsigned copyNo = 0;
                char path[64];
                snprintf(path, sizeof(path), "efb_%02u_%08x_f%u.bmp", copyNo++, destAddr, fmt);
                SaveTextureBMP(e.tex, path);
            }
            // also report actual texel dimensions (unscaled) through w/h used for texDim
            e.w = rw;
            e.h = rh;
            e.copySX = (float)rw / (float)tw;
            e.copySY = (float)rh / (float)th;
        }
    }

    if (clear)
        ClearEFB(sx, sy, sx + sw, sy + sh);
    SetEFBTarget();
}

// CPU EFB peeks (occlusion tests for flares and particles). Reading the EFB back on
// demand blocks the game thread until the GPU has finished the frame (several ms during
// effect-heavy scenes), which delayed interrupts and made the audio stutter. Instead,
// the end of each frame starts an asynchronous copy into staging textures; a frame
// later it is mapped without waiting and kept as a native-resolution snapshot. Peeks
// read the latest snapshot (one frame old) and never touch the GPU.
static std::mutex s_peekMutex;
static std::vector<uint32_t> s_peekDepth, s_peekColor;
static std::atomic<int> s_peekIdleFrames{ 1000 };   // frames since the last peek
static GfxReadback* s_peekStage[2][2];              // [slot][0 color, 1 depth]
static bool s_peekPending[2];
static int s_peekSlot = 0;

static bool PeekReadback(int slot)
{
    const uint8_t *cdata, *ddata;
    uint32_t cpitch, dpitch;
    if (!Gfx_MapReadback(s_peekStage[slot][0], cdata, cpitch)) return false;
    if (!Gfx_MapReadback(s_peekStage[slot][1], ddata, dpitch))
    {
        Gfx_UnmapReadback(s_peekStage[slot][0]);
        return false;
    }
    {
        std::lock_guard lk(s_peekMutex);
        s_peekDepth.resize(EFB_W * EFB_H);
        s_peekColor.resize(EFB_W * EFB_H);
        for (uint32_t y = 0; y < EFB_H; y++)
        {
            size_t sy = (size_t)(y * s_scale + s_scale / 2);
            const uint32_t* crow = (const uint32_t*)(cdata + sy * cpitch);
            const float* drow = (const float*)(ddata + sy * dpitch);
            for (uint32_t x = 0; x < EFB_W; x++)
            {
                uint32_t sx = x * s_scale + s_scale / 2;
                s_peekColor[y * EFB_W + x] = crow[sx];
                s_peekDepth[y * EFB_W + x] = (uint32_t)std::clamp(drow[sx] * 16777216.0f, 0.0f, 16777215.0f);
            }
        }
    }
    Gfx_UnmapReadback(s_peekStage[slot][0]);
    Gfx_UnmapReadback(s_peekStage[slot][1]);
    return true;
}

// GX thread, at the end of a frame (before the XFB copy clears the EFB).
static void EFBPeek_FrameEnd()
{
    ApplyEfbPokes();   // (the frame's pokes are in the EFB its peeks read)
    EfbTimingLog();    // (RECOMP_EFB_TIMING: about once a second)
    if (s_peekIdleFrames.fetch_add(1) > 120) return;   // the game is not peeking: no cost
    if (!s_peekStage[0][0])
        for (int i = 0; i < 2; i++)
        {
            s_peekStage[i][0] = Gfx_CreateReadback(GfxFormat::RGBA8, EFB_W * s_scale, EFB_H * s_scale);
            // (with anti-aliasing from the resolved depth, an R32F texture: the same float per pixel)
            s_peekStage[i][1] = Gfx_CreateReadback(s_efbSamples > 1 ? GfxFormat::R32F : GfxFormat::Depth32, EFB_W * s_scale, EFB_H * s_scale);
        }
    Flush();
    int prev = s_peekSlot ^ 1;
    if (s_peekPending[prev] && PeekReadback(prev)) s_peekPending[prev] = false;
    if (!s_peekPending[s_peekSlot])
    {
        Gfx_StartReadback(s_peekStage[s_peekSlot][0], EFBColorForReading());
        Gfx_StartReadback(s_peekStage[s_peekSlot][1], EFBDepthForReading());
        s_peekPending[s_peekSlot] = true;
    }
    s_peekSlot ^= 1;
}

// Game thread (MMIO); no GPU access.
uint32_t EFB_Read32(uint32_t ea)
{
    gxstats::Count(GxCount::EfbPeeks);
    s_peekIdleFrames = 0;
    uint32_t x = (ea >> 2) & 0x3FF, y = (ea >> 12) & 0x3FF;
    if (x >= EFB_W || y >= EFB_H) return 0;
    bool depth = (ea & 0x00400000) != 0;
    std::lock_guard lk(s_peekMutex);
    if (s_peekDepth.empty()) return depth ? 0x00FFFFFF : 0xFF000000;   // no snapshot yet
    if (depth) return s_peekDepth[y * EFB_W + x];
    uint32_t c = s_peekColor[y * EFB_W + x];   // R,G,B,A bytes
    uint32_t r = c & 0xFF, g = (c >> 8) & 0xFF, b = (c >> 16) & 0xFF, a = c >> 24;
    if (PixelFormat() != 1) a = 0xFF;
    return (a << 24) | (r << 16) | (g << 8) | b;
}

// CPU EFB pokes: writes through the EFB's address range (0xC8000000: x in bits 2-11, y in
// 12-21, bit 22 depth), as Dolphin's EFB_Write (PowerPC/MMU.cpp) -> PokeEFB. Avatar: The Last
// Airbender writes its videos into the EFB this way, through locked-cache DMA (cpu.cpp DMA_L).
// They used to be dropped. A video frame is ~300,000 pokes, so they are gathered (game thread)
// into native-size pictures and drawn into the EFB in one go by the GX thread before it next
// uses the EFB (ApplyEfbPokes: a draw, an EFB copy, the end of a frame).
namespace
{
struct PokeBuffer
{
    std::vector<uint32_t> color;    // RGBA bytes, as the texture holds them
    std::vector<uint8_t> colorSet;  // 255 where a colour was poked
    std::vector<uint32_t> depth;    // rgb: the 24-bit depth (high byte first), a: 255 where poked
    bool any = false;
    bool anyColor = false, anyDepth = false;   // (which of the two textures ApplyEfbPokes needs)
    uint32_t minY = EFB_H, maxY = 0;           // the rows poked (Clear wipes only those)
    void Init()
    {
        if (color.empty())
        {
            color.assign(EFB_W * EFB_H, 0);
            colorSet.assign(EFB_W * EFB_H * 4, 0);   // (as an RGBA8 texture: r is read)
            depth.assign(EFB_W * EFB_H, 0);
        }
    }
    // Back to no pokes: the masks of the rows poked zeroed (a clean buffer costs nothing; a
    // whole one is 2.7 MB of stores). The colours stay: only where the mask is set are they read
    void Clear()
    {
        if (any && minY <= maxY)
        {
            std::fill(colorSet.begin() + (size_t)minY * EFB_W * 4, colorSet.begin() + (size_t)(maxY + 1) * EFB_W * 4, 0);
            std::fill(depth.begin() + (size_t)minY * EFB_W, depth.begin() + (size_t)(maxY + 1) * EFB_W, 0);
        }
        any = anyColor = anyDepth = false;
        minY = EFB_H;
        maxY = 0;
    }
};
}
static std::mutex s_pokeMutex;
static PokeBuffer s_pokes[2];                    // [game thread's, GX thread's]
static std::atomic<bool> s_pokesPending{ false };
static GfxTexture *s_pokeColorTex, *s_pokeMaskTex, *s_pokeDepthTex;
static GfxShader *s_pokeColorPS, *s_pokeDepthPS;

// One poke into a buffer (its lock held, or the GX thread's own). fmt: the EFB's pixel format
static void PokeInto(PokeBuffer& b, uint32_t ea, uint32_t v, uint32_t fmt)
{
    uint32_t x = (ea >> 2) & 0x3FF, y = (ea >> 12) & 0x3FF;
    if (x >= EFB_W || y >= EFB_H) return;
    if (ea & 0x00800000) return;   // Z + colour at once: unimplemented in Dolphin too (logged there)
    size_t i = (size_t)y * EFB_W + x;
    b.minY = std::min(b.minY, y);   // (the rows Clear has to wipe)
    b.maxY = std::max(b.maxY, y);
    if (ea & 0x00400000)
    {
        uint32_t z = v & 0xFFFFFF;
        b.depth[i] = (z >> 16) | (z & 0xFF00) | ((z & 0xFF) << 16) | 0xFF000000u;   // r = high byte
        b.anyDepth = true;
    }
    else
    {
        // ARGB from the CPU, kept as the EFB's format holds it (as ClearEFB does with its value)
        uint32_t c = v;
        if (fmt == 1)
        {
            c &= 0xFCFCFCFC;
            c |= (c >> 6) & 0x03030303;
        }
        uint32_t a = fmt == 1 ? c >> 24 : 0xFF;
        b.color[i] = ((c >> 16) & 0xFF) | (c & 0xFF00) | ((c & 0xFF) << 16) | (a << 24);   // R,G,B,A bytes
        b.colorSet[i * 4] = 255;
        b.anyColor = true;
    }
    b.any = true;
}

// The game thread's pokes not yet in s_pokes[0]: kept here without a lock and moved in under it a
// batch at a time. A poke is one guest store, and a game can make a great many: 4x4 Evolution 2
// blacks its "Licensed by Nintendo" screen pixel by pixel, 229,376 a frame (native_gx.cpp
// GXPokeARGB), where a lock per poke was most of their cost. Moved in when the batch is full and
// before the game thread hands the GX thread anything: commands (gx_fifo.cpp Gather), a register
// write, a GPU sync or idling (hw/mmio.cpp, GX_PipeTake): hw.h EFB_FlushPokes. So a draw or copy
// the game sends after its pokes still finds them in the EFB, as before. Like the command port's
// staging (g_ppcPipeBuf), it is the game thread's: guest code runs on one host thread (its
// threads are fibers there); a flush asked for on another thread is left to that one.
namespace
{
struct StagedPoke { uint32_t ea, v; };
constexpr uint32_t kPokeStage = 4096;
StagedPoke s_pokeStage[kPokeStage];
std::atomic<std::thread::id> s_pokeThread{};   // the thread that stages (the game's)
}
std::atomic<uint32_t> g_efbPokeStaged{ 0 };   // pokes in s_pokeStage (hw.h EFB_FlushPokes checks it inline)

// RECOMP_EFB_TIMING: what the CPU's EFB pokes cost, logged about once a second by the GX thread
// (EfbTimingLog, at the end of each frame) while there are pokes: the game thread's batches
// (EFB_FlushPokesNow: pokes, the time in it, of which waiting for the lock), the GX thread's
// applies (ApplyEfbPokes: count, time, of which in the lock, rows wiped). Off: one predicted
// branch per batch and per apply. The game's own time for its poke calls is not in it (a
// clock read per poke would cost more than the poke): thread_sample.py in the toolbox
// (perf/) shows that one.
namespace
{
namespace efbtiming
{
const bool on = [] {
    const char* e = getenv("RECOMP_EFB_TIMING");
    return e && *e && *e != '0';
}();
using Clock = std::chrono::steady_clock;
std::atomic<uint64_t> flushes{ 0 }, pokes{ 0 }, flushNs{ 0 }, flushLockNs{ 0 };   // (game thread)
uint64_t applies = 0, applyNs = 0, applyLockNs = 0, rowsWiped = 0;                 // (GX thread's own)
Clock::time_point last = Clock::now();
uint64_t Ns(Clock::time_point a, Clock::time_point b) { return (uint64_t)std::chrono::duration_cast<std::chrono::nanoseconds>(b - a).count(); }
}   // namespace efbtiming
}

void EFB_FlushPokesNow()
{
    const uint32_t n = g_efbPokeStaged.load(std::memory_order_relaxed);
    if (!n || s_pokeThread.load(std::memory_order_relaxed) != std::this_thread::get_id()) return;
    const auto t0 = efbtiming::on ? efbtiming::Clock::now() : efbtiming::Clock::time_point{};
    g_efbPokeStaged.store(0, std::memory_order_relaxed);
    gxstats::Count(GxCount::EfbPokes, n);
    // (the pixel format once per batch: the GX thread's register, read on the game thread as
    // each poke used to read it; a game doesn't change it in the middle of poking)
    const uint32_t fmt = PixelFormat();
    {
        std::lock_guard lk(s_pokeMutex);
        const auto t1 = efbtiming::on ? efbtiming::Clock::now() : efbtiming::Clock::time_point{};
        PokeBuffer& b = s_pokes[0];
        b.Init();
        for (uint32_t i = 0; i < n; i++) PokeInto(b, s_pokeStage[i].ea, s_pokeStage[i].v, fmt);
        if (efbtiming::on) efbtiming::flushLockNs.fetch_add(efbtiming::Ns(t0, t1), std::memory_order_relaxed);
    }
    s_pokesPending.store(true, std::memory_order_release);
    if (efbtiming::on)
    {
        efbtiming::flushes.fetch_add(1, std::memory_order_relaxed);
        efbtiming::pokes.fetch_add(n, std::memory_order_relaxed);
        efbtiming::flushNs.fetch_add(efbtiming::Ns(t0, efbtiming::Clock::now()), std::memory_order_relaxed);
    }
}

// GX thread, at the end of a frame: the RECOMP_EFB_TIMING line, about once a second while the
// game pokes (per second of real time: the batches' and applies' counts and milliseconds)
static void EfbTimingLog()
{
    using namespace efbtiming;
    if (!on) return;
    const auto now = Clock::now();
    const double secs = std::chrono::duration<double>(now - last).count();
    if (secs < 1.0) return;
    last = now;
    const uint64_t f = flushes.exchange(0), p = pokes.exchange(0), fns = flushNs.exchange(0), flns = flushLockNs.exchange(0);
    if (p || applies)
        LOG_INFO("EFB timing per s: pokes {:.0f} in {:.0f} batches, game thread {:.2f} ms (lock wait {:.2f}) | "
                 "applies {:.0f}, GX thread {:.2f} ms (in the lock {:.2f}), rows wiped {:.0f}",
                 p / secs, f / secs, fns / 1e6 / secs, flns / 1e6 / secs, applies / secs, applyNs / 1e6 / secs,
                 applyLockNs / 1e6 / secs, rowsWiped / secs);
    applies = applyNs = applyLockNs = rowsWiped = 0;
}

// Game thread (MMIO, the native GXPokeARGB / GXPokeZ, and locked-cache DMA into the EFB)
void EFB_Write32(uint32_t ea, uint32_t v)
{
    const uint32_t n = g_efbPokeStaged.load(std::memory_order_relaxed);
    if (n == 0) s_pokeThread.store(std::this_thread::get_id(), std::memory_order_relaxed);   // (a new batch: whose it is)
    s_pokeStage[n] = { ea, v };
    g_efbPokeStaged.store(n + 1, std::memory_order_relaxed);
    if (n + 1 == kPokeStage) EFB_FlushPokesNow();
}

// A poke straight into the buffer under its lock, from any thread (the GX thread's test aid)
static void EfbPokeLocked(uint32_t ea, uint32_t v)
{
    gxstats::Count(GxCount::EfbPokes);
    const uint32_t fmt = PixelFormat();
    {
        std::lock_guard lk(s_pokeMutex);
        s_pokes[0].Init();
        PokeInto(s_pokes[0], ea, v, fmt);
    }
    s_pokesPending.store(true, std::memory_order_release);
}

// GX thread: draws the pokes gathered since the last time into the EFB
static void ApplyEfbPokes()
{
    if (!s_pokesPending.load(std::memory_order_acquire)) return;
    const auto t0 = efbtiming::on ? efbtiming::Clock::now() : efbtiming::Clock::time_point{};
    {
        // (only the swap in the lock: the buffer the game thread gets back was wiped when it was
        // last drawn, below, outside the lock. Wiping it in here, 2.7 MB of stores, kept the game
        // thread's flushes waiting: 4x4 Evolution 2 pokes 229,376 a frame, 56 batches)
        std::lock_guard lk(s_pokeMutex);
        std::swap(s_pokes[0], s_pokes[1]);
        s_pokes[0].Init();
        s_pokesPending = false;
    }
    PokeBuffer& b = s_pokes[1];
    // (the GX thread's own buffer from here on: wiped once drawn, on every way out)
    struct WipeAfter
    {
        PokeBuffer& b;
        std::chrono::steady_clock::time_point t0;
        ~WipeAfter()
        {
            if (efbtiming::on)
            {
                efbtiming::applies++;
                if (b.any && b.minY <= b.maxY) efbtiming::rowsWiped += b.maxY - b.minY + 1;
            }
            b.Clear();
            if (efbtiming::on) efbtiming::applyNs += efbtiming::Ns(t0, efbtiming::Clock::now());
        }
    } wipe{ b, t0 };
    if (efbtiming::on) efbtiming::applyLockNs += efbtiming::Ns(t0, efbtiming::Clock::now());
    if (!b.any) return;
    if (!s_pokeColorPS)
    {
        s_pokeColorPS = QuadShader(GfxStage::Pixel, "pspokecolor");
        s_pokeDepthPS = QuadShader(GfxStage::Pixel, "pspokedepth");
        s_pokeColorTex = Gfx_CreateTexture(EFB_W, EFB_H, 1, GfxFormat::RGBA8, 0);
        s_pokeMaskTex = Gfx_CreateTexture(EFB_W, EFB_H, 1, GfxFormat::RGBA8, 0);
        s_pokeDepthTex = Gfx_CreateTexture(EFB_W, EFB_H, 1, GfxFormat::RGBA8, 0);
    }
    if (!s_pokeColorPS || !s_pokeDepthPS || !s_pokeColorTex || !s_pokeMaskTex || !s_pokeDepthTex) return;
    Flush();   // (what was drawn before the pokes stays under them)
    const bool anyColor = b.anyColor, anyDepth = b.anyDepth;   // (kept by PokeInto: no scan of the picture)
    UtilCB cb{};
    cb.rect[0] = -1; cb.rect[1] = 1; cb.rect[2] = 1; cb.rect[3] = -1;
    cb.params[1] = (float)s_scale;
    if (anyColor)
    {
        Gfx_UpdateTexture(s_pokeColorTex, b.color.data(), EFB_W * 4);
        Gfx_UpdateTexture(s_pokeMaskTex, b.colorSet.data(), EFB_W * 4);
    }
    if (anyDepth) Gfx_UpdateTexture(s_pokeDepthTex, b.depth.data(), EFB_W * 4);
    ForEachEye([&](int) {
        SetEFBTarget();
        Gfx_SetViewport(0, 0, (float)EFB_W * s_scale, (float)EFB_H * s_scale);
        Gfx_SetScissor(0, 0, EFB_W * s_scale, EFB_H * s_scale);
        if (anyColor) DrawQuad(s_pokeColorPS, cb, GfxWrite_All, false, s_pokeColorTex, s_pokeMaskTex);
        if (anyDepth) DrawQuad(s_pokeDepthPS, cb, 0, true, s_pokeDepthTex, nullptr);
    });
    SetEFBTarget();
    static int logs = 0;
    if (logs < 3) { logs++; LOG_INFO("EFB pokes drawn (colour {}, depth {})", anyColor, anyDepth); }
}

// The picture shown (and saved in screenshots): the post-processing of the XFB, or in stereo
// (right non-null) the two eyes' pictures put together as Dolphin's Presenter does:
//   side-by-side / top-and-bottom: each eye squeezed into its half (Dolphin's
//     ConvertStereoRectangle), then the post-processing over the whole (Dolphin runs it per eye
//     into each half: the same for effects that work pixel by pixel)
//   anaglyph / passive: the post-processing effect is one of Dolphin's Anaglyph / Passive
//     shaders, which read both eyes (SampleLayer: postprocess.h)
static GfxTexture* s_stereoOut = nullptr;
static GfxTexture* StereoPresent(GfxTexture* left, GfxTexture* right)
{
    if (!right || !s_blitPS) return PostProcess_Apply(left);
    if (s_stereoMode == 3 || s_stereoMode == 4) return PostProcess_Apply(left, right);
    if (!s_stereoOut || s_stereoOut->w != left->w || s_stereoOut->h != left->h)
    {
        Gfx_Release(s_stereoOut);
        s_stereoOut = Gfx_CreateTexture(left->w, left->h, 1, GfxFormat::RGBA8, GfxTex_RenderTarget);
        if (!s_stereoOut) return PostProcess_Apply(left);
    }
    SetTarget(s_stereoOut, nullptr);
    const float w = (float)left->w, h = (float)left->h;
    Gfx_SetScissor(0, 0, (int)w, (int)h);
    for (int eye = 0; eye < 2; eye++)
    {
        UtilCB cb{};
        cb.rect[0] = -1; cb.rect[1] = 1; cb.rect[2] = 1; cb.rect[3] = -1;
        cb.uv[0] = 0; cb.uv[1] = 0; cb.uv[2] = 1; cb.uv[3] = 1;
        if (s_stereoMode == 2) Gfx_SetViewport(0, eye * h / 2, w, h / 2);   // (top-and-bottom: left on top)
        else Gfx_SetViewport(eye * w / 2, 0, w / 2, h);
        DrawQuad(s_blitPS, cb, GfxWrite_All, false, eye ? right : left, nullptr);
    }
    return PostProcess_Apply(s_stereoOut);
}

// The integrated GBAs' screens (hw/gba_core.h), drawn over the picture along its bottom edge,
// left to right by port, each a third of the picture's height (smaller when they wouldn't fit
// side by side). Dolphin shows each in a window of its own; here they share the game's, which
// also puts them in screenshots and TAS shots. With no integrated GBA running: the picture as it is.
static GfxTexture* s_gbaOut = nullptr;
static GfxTexture* s_gbaTex[4] = {};
static uint64_t s_gbaSerial[4] = {};
static GfxTexture* GbaOverlay(GfxTexture* shown)
{
    static std::vector<GbaCores::Frame> frames;
    if (!shown || !s_blitPS || !GbaCores::Frames(frames)) return shown;
    if (!s_gbaOut || s_gbaOut->w != shown->w || s_gbaOut->h != shown->h)
    {
        Gfx_Release(s_gbaOut);
        s_gbaOut = Gfx_CreateTexture(shown->w, shown->h, 1, GfxFormat::RGBA8, GfxTex_RenderTarget);
        if (!s_gbaOut) return shown;
    }
    const float w = (float)shown->w, h = (float)shown->h;
    UtilCB cb{};
    cb.rect[0] = -1; cb.rect[1] = 1; cb.rect[2] = 1; cb.rect[3] = -1;
    cb.uv[0] = 0; cb.uv[1] = 0; cb.uv[2] = 1; cb.uv[3] = 1;
    // (the picture first: the GBAs go over a copy of it, so the XFB itself is left alone)
    SetTarget(s_gbaOut, nullptr);
    Gfx_SetViewport(0, 0, w, h);
    Gfx_SetScissor(0, 0, (int)w, (int)h);
    DrawQuad(s_blitPS, cb, GfxWrite_All, false, shown, nullptr);
    const float margin = std::max(4.0f, h / 100);
    const int n = (int)frames.size();
    for (int i = 0; i < n; i++)
    {
        const GbaCores::Frame& f = frames[i];
        if (!f.width || !f.height) continue;
        GfxTexture*& t = s_gbaTex[f.port & 3];
        if (!t || t->w != f.width || t->h != f.height)
        {
            Gfx_Release(t);
            t = Gfx_CreateTexture(f.width, f.height, 1, GfxFormat::RGBA8, 0);
            s_gbaSerial[f.port & 3] = ~0ull;
            if (!t) continue;
        }
        if (s_gbaSerial[f.port & 3] != f.serial)
        {
            Gfx_UpdateTexture(t, f.rgba.data(), f.width * 4);
            s_gbaSerial[f.port & 3] = f.serial;
        }
        const float aspect = (float)f.width / (float)f.height;
        float gh = h / 3;
        float gw = gh * aspect;
        const float fit = (w - margin * (n + 1)) / n;   // (side by side, all of them)
        if (gw > fit)
        {
            gw = fit;
            gh = gw / aspect;
        }
        Gfx_SetViewport(margin + i * (gw + margin), h - margin - gh, gw, gh);
        DrawQuad(s_blitPS, cb, GfxWrite_All, false, t, nullptr);
    }
    return s_gbaOut;
}

// Stereoscopic 3D turned on, off or to another mode (or the EFB made again: ResizeEFB): the
// right eye's EFB made or dropped, at the EFB's size and samples. EFB copies made before keep a
// single copy (both eyes) until the game makes them again.
static void ApplyStereo(bool remake)
{
    int mode = std::clamp(g_config.stereoMode, 0, 4);
    // (test aid: RECOMP_STEREO=1..4 for this run)
    static const char* test = getenv("RECOMP_STEREO");
    if (test) mode = g_config.stereoMode = std::clamp(atoi(test), 0, 4);   // (the setting too: postprocess.cpp reads it)
    if (mode == s_stereoMode && !remake) return;
    SelectEye(0);
    if ((mode == 0) != (s_stereoMode == 0) || remake)
    {
        for (GfxTexture* o : { s_otherEFB.color, s_otherEFB.colorCopy, s_otherEFB.depth, s_otherEFB.depthCopy,
                               s_otherEFB.colorResolved, s_otherEFB.depthResolved })
            Gfx_Release(o);
        s_otherEFB = {};
        s_otherStale[0] = s_otherStale[1] = true;
        if (mode != 0 && s_efbColor && !MakeEFB(s_efbColor->w, s_efbColor->h, s_efbSamples, s_otherEFB))
        {
            LOG_WARN("GX: no second EFB for stereoscopic 3D (out of video memory?): off");
            mode = 0;
        }
    }
    static const char* const kNames[] = { "off", "side-by-side", "top-and-bottom", "anaglyph", "passive" };
    if (mode != s_stereoMode) LOG_INFO("GX: stereoscopic 3D {}", kNames[mode]);
    s_stereoMode = mode;
}

// ------------------------------------------------------------------ live settings
// Internal resolution and texture packs change while the game plays, as in Dolphin (they
// needed a restart before). Called on this thread after each presented frame, so nothing is
// half drawn: the hub's settings reach g_videoConfig / g_config there first (HubLink_OnFrame).

// The EFB at another internal resolution: new render targets of the new size (cleared: the
// game draws its next frame over them anyway), the EFB copies the game made dropped (they were
// at the old size; the game makes them again, most every frame), and the peeks' read backs
// made again at the next frame end. Old textures are freed once the GPU is done with them.
static void ResizeEFB(int scale)
{
    Flush();
    SetTarget(nullptr, nullptr);
    uint32_t w = EFB_W * scale, h = EFB_H * scale;
    EfbTargets t;
    if (!MakeEFB(w, h, s_efbSamples, t))
    {
        // (out of video memory at that size, say: keep playing at the old one)
        LOG_WARN("GX: cannot render at {}x ({}x{}); staying at {}x", scale, w, h, s_scale);
        g_videoConfig.internalScale = s_scale;
        SetEFBTarget();
        return;
    }
    SelectEye(0);
    for (GfxTexture* o : { s_efbColor, s_efbColorCopy, s_efbDepth, s_efbDepthCopy, s_efbColorResolved, s_efbDepthResolved }) Gfx_Release(o);
    UseEFB(t);
    if (s_stereoMode) ApplyStereo(true);   // (the right eye's EFB at the new size too)
    for (auto& [addr, e] : s_efbCopies) ReleaseTex(e);
    s_efbCopies.clear();
    PoolClear();   // (the EFB copies' textures were at the old resolution)
    for (auto& [key, e] : s_texCache)
    {
        // (a texture-size view of an EFB copy is at the old size too)
        Gfx_Release(e.padTex);
        e.padTex = nullptr;
        e.padW = e.padH = 0;
    }
    {
        std::lock_guard lk(s_peekMutex);
        for (auto& slot : s_peekStage)
            for (GfxReadback*& r : slot)
            {
                Gfx_ReleaseReadback(r);
                r = nullptr;
            }
        s_peekPending[0] = s_peekPending[1] = false;
    }
    LOG_INFO("GX: internal resolution {}x -> {}x ({}x{})", s_scale, scale, w, h);
    s_scale = scale;
    SetEFBTarget();
}

// Test aid: RECOMP_LIVE_TEST="<frame>:scale=<n>,<frame>:pack=on|off,..." changes the settings
// at those presented frames, as the hub would (tools: wsl_live_settings_test.sh plays a FIFO
// recording with it and checks the screenshots' sizes)
static void LiveTestSteps()
{
    static const char* steps = getenv("RECOMP_LIVE_TEST");
    if (!steps) return;
    for (const char* p = steps; *p;)
    {
        unsigned frame = 0;
        char what[16] = {}, value[16] = {};
        if (sscanf(p, "%u:%15[a-z]=%15[a-z0-9]", &frame, what, value) == 3 && frame == g_framesPresented)
        {
            if (!strcmp(what, "scale")) g_videoConfig.internalScale = atoi(value);
            else if (!strcmp(what, "pack")) g_config.texturePack = !strcmp(value, "on");
            LOG_INFO("live test: frame {}: {} = {}", frame, what, value);
        }
        const char* comma = strchr(p, ',');
        if (!comma) break;
        p = comma + 1;
    }
}

static void ApplyLiveSettings()
{
    LiveTestSteps();
    ApplyStereo();
    // graphics mods turned on or off (the setting, or the game's graphic_mods.json: looked at
    // twice a second): loaded again, and every texture decoded again, so each gets its name if a
    // mod now wants names (EFB copies have none: they stay)
    static uint32_t modsChecked = 0;
    if (g_framesPresented - modsChecked >= 30)
    {
        modsChecked = g_framesPresented;
        if (GraphicsMods_Changed(g_config.graphicsMods))
        {
            Flush();
            GraphicsMods_Load(g_config.graphicsMods);
            tmem::Reset();   // (as Dolphin's texture-cache invalidation: TMEM::InvalidateAll)
            for (auto& [key, e] : s_texCache) ReleaseTex(e);
            s_texCache.clear();
        }
    }
    int scale = std::clamp(g_videoConfig.internalScale, 1, 8);
    if (scale != s_scale)
    {
        ResizeEFB(scale);
        tmem::Reset();   // (EFB copies are made again at the new scale: none kept from before)
    }
    if (g_config.texturePack != s_packOn || g_config.texturePackDir != s_packDir)
    {
        // the pack again from its folder (or none), and every texture decoded again, so each
        // is looked up in the new pack (EFB copies aren't the pack's: they stay)
        Flush();
        HiRes_Shutdown();
        s_packOn = g_config.texturePack;
        s_packDir = g_config.texturePackDir;
        if (s_packOn) HiRes_Init(s_packDir);
        tmem::Reset();
        for (auto& [key, e] : s_texCache) ReleaseTex(e);
        s_texCache.clear();
        LOG_INFO("texture pack: {}", s_packOn ? (HiRes_Enabled() ? "on" : "on, none found for this game") : "off");
    }
}
