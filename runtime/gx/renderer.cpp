// SPDX-License-Identifier: GPL-3.0-or-later
// GX -> GPU renderer, drawing through gfx.h (the D3D11 backend, gfx_d3d11.cpp; Vulkan next).
// The logic-op blend table (kApprox, in the blend state) is Dolphin's logic-op approximation
// (VideoCommon/RenderState.cpp BlendingState::ApproximateLogicOpWithBlending, commit 44f6a70,
// GPL-2.0-or-later).
#include "../notices.h"
#include "gx_state.h"
#include "gx_stats.h"
#include "gfx.h"
#include "shader_language.h"
#include "shadergen.h"
#include "ubershader.h"
#include "xfb_yuyv.h"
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

// ------------------------------------------------------------------ file scope
// The embedded frame buffer's native size in pixels (YAGCD: 640 x 528)
static constexpr int EFB_W = 640;
static constexpr int EFB_H = 528;

// A memory address in a BP register (texture, TLUT load, EFB copy): 24 bits counting
// 32-byte blocks. A GameCube ignores the upper bits (it has 24 MiB; Dolphin does the
// same). Some SDKs store the cached address (0x81...) shifted, so those bits are set:
// Melee's TLUT loads gave 0x8126C120 as 0x1926C120, past the end of memory, which crashed.
static inline uint32_t GxRamAddr(uint32_t field)
{
    uint32_t a = (field & 0xFFFFFF) << 5;
    return g_isGameCube ? a & 0x01FFFFFF : a;
}

// A fast 64-bit hash for change detection (textures, RAM ranges, shader sources), not for
// security. Four independent lanes take 32 bytes per step, so the multiplies overlap; each lane
// step is a bijection of the lane for a fixed word and of the word for a fixed lane, so a
// change in one word always reaches the result. The finalizer is the SplitMix64 one (public
// domain). Words are copied out with memcpy: any alignment works.
static inline uint64_t HashRotl(uint64_t x, int r) { return (x << r) | (x >> (64 - r)); }
static inline uint64_t HashMix(uint64_t x)
{
    x ^= x >> 30;
    x *= 0xBF58476D1CE4E5B9ull;
    x ^= x >> 27;
    x *= 0x94D049BB133111EBull;
    return x ^ (x >> 31);
}
static inline uint64_t HashLane(uint64_t acc, uint64_t w)
{
    acc = (acc ^ w) * 0x9FB21C651E98DF25ull;   // (odd: bijective)
    return acc ^ (acc >> 29);
}
// Seeds: the usual one, and one kept apart for naming compiled shader files on disk
static constexpr uint64_t kDefaultHashSeed = 0x6A09E667F3BCC909ull;
static constexpr uint64_t kShaderSourceHashSeed = 0x5348414445524341ull;
static uint64_t Hash64(const void* bytes, size_t n, uint64_t seed = kDefaultHashSeed)
{
    const uint8_t* p = static_cast<const uint8_t*>(bytes);
    // lanes start from the seed, each differently
    uint64_t a = HashMix(seed + 0x9E3779B97F4A7C15ull), b = HashMix(seed + 0x3C6EF372FE94F82Aull);
    uint64_t c = HashMix(seed + 0xDAA66D2C7DDF743Full), d = HashMix(seed + 0x78DDE6E5FD29F054ull);
    size_t left = n;
    while (left >= 32)
    {
        uint64_t w[4];
        memcpy(w, p, 32);
        a = HashLane(a, w[0]);
        b = HashLane(b, w[1]);
        c = HashLane(c, w[2]);
        d = HashLane(d, w[3]);
        p += 32;
        left -= 32;
    }
    // the lanes and the length into one value
    uint64_t h = HashMix(seed ^ ((uint64_t)n * 0x9E3779B97F4A7C15ull));
    h = HashMix(h ^ a);
    h = HashMix(h ^ HashRotl(b, 17));
    h = HashMix(h ^ HashRotl(c, 31));
    h = HashMix(h ^ HashRotl(d, 47));
    // up to three more whole words, then the last 0-7 bytes
    while (left >= 8)
    {
        uint64_t w;
        memcpy(&w, p, 8);
        h = HashMix(h ^ w);
        p += 8;
        left -= 8;
    }
    if (left)
    {
        uint64_t w = 0;
        memcpy(&w, p, left);
        h = HashMix(h ^ w ^ ((uint64_t)left << 56));
    }
    return h;
}

// How many generated shaders the compiler has turned down so far (the logger below counts)
static std::atomic<int> s_brokenShaderTotal{ 0 };
// Where --precompile-shaders puts its output (Renderer_PrecompileShaders); empty means the
// user's own folder
static std::filesystem::path s_cacheDirOverride;

// Lets a shader key sit in an unordered container: every byte of the key goes into the hash
template <typename KeyType>
struct KeyHash
{
    size_t operator()(const KeyType& key) const
    {
        return static_cast<size_t>(Hash64(&key, sizeof(KeyType)));
    }
};

// The folder compiled shaders and key lists live in, worked out (and made) on first use
static std::filesystem::path ShaderCacheDir()
{
    static const std::filesystem::path chosenFolder = [] {
        std::filesystem::path folder = s_cacheDirOverride;
        if (folder.empty()) folder = Platform_UserDir() / "shadercache";
        std::error_code ignoredError;
        std::filesystem::create_directories(folder, ignoredError);   // (a failure shows up as files that don't open)
        return folder;
    }();
    return chosenFolder;
}

// Read-only compiled shaders installed next to the program; empty when there are none to use
static const std::filesystem::path& ShippedShaderCacheDir()
{
    static const std::filesystem::path shippedFolder = []() -> std::filesystem::path {
        if (!s_cacheDirOverride.empty()) return {};
        const std::filesystem::path besideProgram = Platform_ExeDir() /
#ifdef __ANDROID__
            "shipped-shadercache";
#else
            "shadercache";
#endif
        std::error_code probeError;
        if (!std::filesystem::is_directory(besideProgram, probeError)) return {};
        if (std::filesystem::equivalent(besideProgram, ShaderCacheDir(), probeError)) return {};
        return besideProgram;
    }();
    return shippedFolder;
}

// Binary read handle for one cache file. The user's folder wins; failing that, a file of equal
// name under the shipped folder is tried, and *fromShipped records that it was used
static FILE* OpenCacheFile(const std::filesystem::path& userFile, bool* fromShipped = nullptr)
{
    if (fromShipped) *fromShipped = false;
    if (FILE* userCopy = _wfopen(userFile.c_str(), L"rb")) return userCopy;
    const std::filesystem::path& shippedFolder = ShippedShaderCacheDir();
    if (shippedFolder.empty()) return nullptr;
    FILE* shippedCopy = _wfopen((shippedFolder / userFile.filename()).c_str(), L"rb");
    if (shippedCopy && fromShipped) *fromShipped = true;
    return shippedCopy;
}

// Where a compiled shader lives: the user's cache folder, under a name built from the stage
// tag, a digest of the whole source and its byte length
static std::filesystem::path ShaderCachePath(const std::string& source, const char* stageTag)
{
    const size_t sourceLength = source.size();
    const uint64_t sourceDigest = Hash64(source.data(), sourceLength, kShaderSourceHashSeed);
    const std::string fileName = std::format("{}_{:016x}_{:x}.cso", stageTag, sourceDigest, sourceLength);
    std::filesystem::path compiledShaderFile = ShaderCacheDir();
    compiledShaderFile /= fileName;
    return compiledShaderFile;
}

// A generated shader the HLSL compiler rejected: the first few with their source, then a
// shorter line, then nothing (a broken compiler would otherwise fill the log)
static void LogShaderFailure(const char* target, const std::string& error, const std::string& src)
{
    const int n = s_brokenShaderTotal.fetch_add(1) + 1;
    if (n == 1)
        LOG_ERROR("shader compilation failed: draws that need the failed shaders are left out "
                  "(missing graphics or a black screen); the compiler's messages follow");
    if (n <= 3)
        LOG_ERROR("shader {} not compiled: {}\n--- source ---\n{}", target, error, src);
    else if (n <= 100)
        LOG_ERROR("shader {} not compiled (failure {}): {}", target, n, error);
}

// A cache file written whole or not at all: into <path>.tmp first, then renamed over path only
// when every byte went out and the file closed cleanly (a cut-off file was once loaded as a
// broken shader). Any thread: each shader name has its own temporary file.
static void WriteCacheFile(const std::filesystem::path& target, const std::vector<uint8_t>& code)
{
    std::filesystem::path staging = target;
    staging += ".tmp";
    FILE* output = _wfopen(staging.c_str(), L"wb");
    if (!output) return;
    const bool everyByteWritten = code.empty() || fwrite(code.data(), 1, code.size(), output) == code.size();
    const bool closedCleanly = fclose(output) == 0;
    // a partial temporary file stays where it is; the real name is only ever whole
    if (!everyByteWritten || !closedCleanly) return;
    std::error_code renameError;
    std::filesystem::rename(staging, target, renameError);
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
    // OpenGL's native shaders: the code is the text itself, there at once and never on disk
    std::string error;
    if (ShaderIsGlsl() && Gfx_Caps().nativeCodeIsText) return Gfx_CompileShader(stage, src, "main", code, error);
    if (ColdShaders()) return false;
    if (FILE* f = OpenCacheFile(ShaderCachePath(src, Gfx_ShaderTag(stage)), shipped))
    {
        // its length: the end's position
        long n = 0;
        if (fseek(f, 0, SEEK_END) == 0) n = ftell(f);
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

// A register's 32 bits taken as an IEEE single, bit for bit
static inline float AsFloat(uint32_t registerBits)
{
    float asFloat;
    memcpy(&asFloat, &registerBits, sizeof(asFloat));
    return asFloat;
}

// set once start-up is complete; entry points return early before that
static bool s_ready = false;
// Frame-buffer colour: drawn into, its one-sample-per-pixel average, the snapshot that
// self-redraws read from, and whether drawing happened after the average was taken
static GfxTexture* s_efbColor = nullptr;
static GfxTexture* s_efbColorResolved = nullptr;
static GfxTexture* s_frameBufferColorSnapshot = nullptr;
static bool s_efbColorStale = true;
// Frame-buffer depth, the same set (its snapshot only fills the second binding of such redraws;
// the resolved one keeps the farthest sample)
static GfxTexture* s_frameBufferDepthTarget = nullptr;
static GfxTexture* s_efbDepthResolved = nullptr;
static GfxTexture* s_frameBufferDepthSnapshot = nullptr;
static bool s_efbDepthStale = true;
// Anti-aliasing (Dolphin's FramebufferManager with MSAA / SSAA): the EFB's colour and depth
// have s_efbSamples samples per pixel. What reads the EFB as one value per pixel (EFB copies,
// peeks, captures) reads the resolved copies above instead, made again when the EFB was drawn
// into since (Dolphin's ResolveEFBColorTexture / ResolveEFBDepthTexture).
static uint32_t s_efbSamples = 1;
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
    s_frameBufferColorSnapshot = t.colorCopy;
    s_frameBufferDepthTarget = t.depth;
    s_frameBufferDepthSnapshot = t.depthCopy;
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
    EfbTargets cur{ s_efbColor, s_frameBufferColorSnapshot, s_frameBufferDepthTarget, s_frameBufferDepthSnapshot, s_efbColorResolved, s_efbDepthResolved };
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

static GfxShader* s_fullScreenVertexShader = nullptr;
static GfxShader* s_fillClearPixelShader = nullptr;
static void ApplyEfbPokes();   // the CPU's EFB pokes into the EFB (below, by EFB_Write32)
static void EfbTimingLog();    // (RECOMP_EFB_TIMING, below)
void EFB_Write32(uint32_t ea, uint32_t v);
static void EfbPokeLocked(uint32_t ea, uint32_t v);   // (a poke from the GX thread: its test aid)
static GfxShader* s_textureCopyPixelShader = nullptr;
static GfxShader* s_presentPixelShader = nullptr;
static GfxShader* s_reinterpPS = nullptr;
static int s_scale = 3;   // the EFB's size over 640 x 528 (the internal resolution)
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
// The texture pack choice as it was last put into effect, and the folder it named
static std::string s_packDir;
static bool s_packOn = false;
// Id of the running game (empty when none is known; set by Renderer_SetGame). Its shader keys
// and pipelines are kept per game
static std::string s_gameId;
// Generated shaders looked up by key; a null value is a compile in flight or one that failed
static std::unordered_map<PSKey, GfxShader*, KeyHash<PSKey>> s_psCache;
static std::unordered_map<VSKey, GfxShader*, KeyHash<VSKey>> s_vsCache;
// shared with other files; the definitions come further down
extern int g_shaderMode;
extern bool g_asyncShaders;
// start-up steps defined further down
static void StartPipelinesAhead();
static void PreloadShaders();
static void StartUbershaders();
static void StartCompileWorkers();

// ------------------------------------------------------------------ TMEM
// The texture memory as the renderer keeps it (TLUT loads, preloaded textures); its size is
// part of the FIFO recordings' format (Render_TMEM)
static uint8_t s_tmem[1024 * 1024];
// TMEM for FIFO recordings (fifo_record.h): saved with the GP's state, put back on playback
uint8_t* Render_TMEM(size_t& size)
{
    size = sizeof(s_tmem);
    return s_tmem;
}

// ------------------------------------------------------------------ the batch
// What the batch's primitives are (lines and points are expanded to quads, ExpandLinesPoints)
enum class BatchKind : uint8_t { Triangles, Lines, Points };

// A batch vertex: a HostVertex whose default constructor leaves it as it is, so growing the
// batch doesn't zero what the vertex loader writes over at once
struct BatchVertex : HostVertex
{
    BatchVertex() {}
};
// (the packer walks the batch in HostVertex steps, so the two must match in size)
static_assert(sizeof(BatchVertex) == sizeof(HostVertex), "BatchVertex must not add bytes to HostVertex");
// What the batch is made of, and which vertex loader components its vertices carry
// (VertexLoader_Components: VC_*)
static BatchKind s_batchKind = BatchKind::Triangles;
static uint32_t s_batchVertexFields = 0;
// Its storage: vertices, the triangle list over them, and the loader's per-vertex drop marks
// (the "dropped" flags VertexLoader_Decode writes)
static std::vector<BatchVertex> s_verts;
static std::vector<uint32_t> s_indices;
static std::vector<uint8_t> s_skip;
// transform memory needs uploading again
static bool s_xfDirty = true;
// Attributes the hardware holds on to for vertices that leave them out: the last normal,
// tangent and binormal loaded, zero before the first (Dolphin: VertexLoaderManager normal_cache /
// tangent_cache / binormal_cache, VertexShaderManager cached_normal ...)
static float s_cachedNormal[3] = {}, s_cachedTangent[3] = {}, s_cachedBinormal[3] = {};
// z freeze (GenMode bit 19): depth plane (in frame-buffer pixels) of the latest triangle drawn
// while depth was not frozen (Dolphin: VertexManagerBase::CalculateZSlope); the frozen draws
// take their depth from it
static float s_zSlope[3] = {};

// One cached texture, or one frame-buffer copy living on the GPU
struct TexEntry
{
    // GPU objects (each holds one reference)
    GfxTexture* tex = nullptr;
    GfxTexture* padTex = nullptr;    // the copy sitting in the corner of a larger texture (see PaddedCopy)
    GfxTexture* texR = nullptr;      // right-eye copy (stereoscopic 3D)
    GfxTexture* padTexR = nullptr;   // right-eye larger texture
    bool pooled = false;             // tex is returned to the pool, not destroyed
    // sizes of tex and of the larger texture
    uint32_t w = 0, h = 0;
    uint32_t padW = 0, padH = 0;
    // frame-buffer copy bookkeeping
    bool isEfbCopy = false;
    uint32_t copySeq = 0;            // the copy that last wrote this entry
    uint32_t padSeq = 0, padSeqR = 0;   // copy numbers the larger textures were refreshed from
    // horizontal and vertical scale against native size: the internal resolution's, 1, or a
    // graphics mod's (graphics_mods.h scale)
    float copySX = 1.0f, copySY = 1.0f;
    uint64_t ramHash = 0;            // memory under the copy, hashed when made or last checked
    uint32_t ramSize = 0;            // bytes of memory the copy spans
    // content checks
    uint64_t hash = 0;               // the data (and the palette, for palette formats)
    uint32_t hashedFrame = 0xFFFFFFFFu;   // s_frame at the newest check that agreed with hash
    uint64_t sampleHash = 0;         // sparse hash of the memory at the last verification
    uint64_t dataHash = 0;           // palette formats: the index data on its own
    uint32_t dataHashFrame = 0xFFFFFFFFu;
    uint64_t dataSample = 0;         // spot-check digest of the palette indices, kept with dataHash
    uint32_t lastUsed = 0;           // frame counter at the most recent draw using it
    bool arbitraryMips = false;      // mip levels drawn by hand, not reduced from the top (DetectArbitraryMips)
    std::string modName;             // name handed to graphics mods (only when one asks)
};
// Frames finished by a display copy: texture checks and eviction count in these
static uint32_t s_frame = 0;
// Textures keyed by address, format, size and palette slot (the slot only for CI formats; the
// bits are packed by GetTexture's keyOf); frame-buffer copies by destination
static std::unordered_map<uint64_t, TexEntry> s_texCache;
static std::unordered_map<uint32_t, TexEntry> s_efbCopies;
// For each texture map of the draw being prepared: its texture's name (empty: none or not worked
// out; GetTexture) for graphics mods' texture targets (graphics_mods.h), and a separate
// right-eye texture (null: both eyes share one)
static std::string s_texName[8];
static GfxTexture* s_texRight[8] = {};

// Settings with an "auto" choice follow Dolphin's settings for the game
// (g_videoConfig.dolphinFlags), read again on each use so a change applies at once.
// Frame-buffer copies at the internal resolution (Graphics > Scaled EFB copies; Dolphin's
// EFBScaledCopy): setting 1 forces them, 0 follows the game's Dolphin flags, anything else
// turns them off
static bool ScaledEfbCopies()
{
    const int setting = g_config.scaledEfbCopies;
    if (setting == 1) return true;
    if (setting != 0) return false;
    return (g_videoConfig.dolphinFlags & DF_NO_SCALED_EFB_COPY) == 0;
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
static bool DetectArbitraryMips(const std::vector<std::vector<uint32_t>>& levels, uint32_t width, uint32_t height)
{
    const size_t levelCount = levels.size();
    if (levelCount < 2) return false;
    // The picture being reduced: level 0 first, then each step's own result, so reductions stack
    std::vector<uint32_t> shrunkTexels, previousShrunk;
    const uint32_t* currentTexels = levels[0].data();
    uint32_t currentWidth = width, currentHeight = height;
    float scoreTotal = 0.0f;
    for (size_t level = 0; level + 1 < levelCount; ++level)
    {
        const uint32_t shrunkWidth = std::max(1u, currentWidth / 2);
        const uint32_t shrunkHeight = std::max(1u, currentHeight / 2);
        // averages a 2x2 block (edges repeat), each byte lane on its own with rounding
        auto shrinkTexel = [&](uint32_t column, uint32_t row) {
            const uint32_t leftColumn = std::min(2 * column, currentWidth - 1);
            const uint32_t rightColumn = std::min(2 * column + 1, currentWidth - 1);
            const uint32_t upperRow = std::min(2 * row, currentHeight - 1);
            const uint32_t lowerRow = std::min(2 * row + 1, currentHeight - 1);
            const uint32_t corners[4] = {
                currentTexels[(size_t)upperRow * currentWidth + leftColumn],
                currentTexels[(size_t)upperRow * currentWidth + rightColumn],
                currentTexels[(size_t)lowerRow * currentWidth + leftColumn],
                currentTexels[(size_t)lowerRow * currentWidth + rightColumn],
            };
            uint32_t averaged = 0;
            for (uint32_t channelShift = 0; channelShift < 32; channelShift += 8)
            {
                uint32_t laneSum = 2;
                for (uint32_t corner : corners) laneSum += (corner >> channelShift) & 0xFFu;
                averaged |= (laneSum / 4) << channelShift;
            }
            return averaged;
        };
        shrunkTexels.resize((size_t)shrunkWidth * shrunkHeight);
        for (uint32_t row = 0; row < shrunkHeight; ++row)
            for (uint32_t column = 0; column < shrunkWidth; ++column)
                shrunkTexels[(size_t)row * shrunkWidth + column] = shrinkTexel(column, row);
        // squared per-lane error against the level the game supplied
        const std::vector<uint32_t>& realNext = levels[level + 1];
        const size_t shrunkCount = shrunkTexels.size();
        const size_t comparedCount = std::min(shrunkCount, realNext.size());
        uint64_t squaredSum = 0;
        for (size_t texel = 0; texel < comparedCount; ++texel)
            for (uint32_t channelShift = 0; channelShift < 32; channelShift += 8)
            {
                const int difference = (int)((shrunkTexels[texel] >> channelShift) & 0xFFu) - (int)((realNext[texel] >> channelShift) & 0xFFu);
                squaredSum += (uint64_t)(difference * difference);
            }
        scoreTotal += std::sqrt((float)squaredSum / (float)(shrunkCount * 4)) / 2.56f;
        // this result is what the next step reduces
        previousShrunk.swap(shrunkTexels);
        currentTexels = previousShrunk.data();
        currentWidth = shrunkWidth;
        currentHeight = shrunkHeight;
    }
    return scoreTotal / (float)(levelCount - 1) > 14.0f;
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

// The pool's key: width, height, level count and flags laid side by side in one 64-bit word
static uint64_t PoolKey(uint32_t width, uint32_t height, uint32_t levelCount, uint32_t flags)
{
    const uint64_t fieldValues[4] = { width, height, levelCount, flags };
    static constexpr unsigned fieldShifts[4] = { 0, 16, 32, 40 };
    uint64_t poolKey = 0;
    for (unsigned field = 0; field < 4; ++field) poolKey |= fieldValues[field] << fieldShifts[field];
    return poolKey;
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

// Destroys everything the pool is holding and leaves it empty
static void PoolClear()
{
    for (auto& slot : s_texPool) Gfx_Release(slot.second.tex);
    s_texPool.clear();
}

// Lets go of one texture reference and forgets the pointer
static void DropTexture(GfxTexture*& texture)
{
    Gfx_Release(texture);
    texture = nullptr;
}

// An entry's GPU textures given up: the main one to the pool if it came from there
static void ReleaseTex(TexEntry& entry)
{
    if (entry.pooled) PoolPut(entry.tex);
    else Gfx_Release(entry.tex);
    entry.tex = nullptr;
    entry.pooled = false;
    for (GfxTexture** extraTexture : { &entry.padTex, &entry.texR, &entry.padTexR }) DropTexture(*extraTexture);
    entry.padW = entry.padH = 0;
}

// An entry's texture, reusing a pooled one of the same shape when there is one
static void CreateTexture(TexEntry& entry, uint32_t width, uint32_t height, uint32_t levelCount, const uint32_t* const* levelData,
                          bool renderTarget)
{
    const uint32_t textureFlags = renderTarget ? (uint32_t)GfxTex_RenderTarget : 0u;
    const void* const* uploadData = reinterpret_cast<const void* const*>(levelData);
    GfxTexture* texture = PoolTake(width, height, levelCount, textureFlags);
    if (texture != nullptr)
    {
        gxstats::Count(GxCount::TexturesReused);
        // filled when there is data; without it (a render target) its EFB copy draws over all of it
        if (levelData) Gfx_UploadLevels(texture, uploadData, levelCount);
    }
    else
    {
        gxstats::Count(GxCount::TexturesCreated);
        texture = Gfx_CreateTexture(width, height, levelCount, GfxFormat::RGBA8, textureFlags, uploadData);
    }
    entry.tex = texture;
    entry.pooled = texture != nullptr;
    entry.w = width;
    entry.h = height;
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

// ------------------------------------------------------------------ utility shaders
// The full-target quad and what is drawn with it: clears, EFB copies, blits, EFB pokes. HLSL
// for every backend (shader model 5 only). The constant buffer is UtilCB's layout (below).
// QuadShader puts kQuadHLSL + kReinterpHLSL + kQuadHLSL2 together.
static const char* kQuadHLSL = R"(
cbuffer QuadConstants : register(b0)
{
    float4 rect;     // the quad in clip space: left, top, right, bottom
    float4 uv;       // its texture coordinates, the same way
    float4 color;    // clears: the colour
    float4 params;   // x clear depth, y EFB scale (pokes), zw one native pixel in uv
    int4 iparams;    // x copy format (16: display copy), y YUV, z depth source, w half size
    uint4 filt;      // copy filter weights: row above, this row, row below; w the EFB has alpha
    float4 copyp;    // x/y the top and bottom rows the filter reads, z one row, w 1/gamma
};

struct QuadOut
{
    float4 pos : SV_Position;
    float2 tc : TEXCOORD0;
};

// four vertices from the vertex index: bit 0 right, bit 1 bottom
QuadOut vsmain(uint id : SV_VertexID)
{
    float fx = (id & 1) ? 1.0 : 0.0;
    float fy = (id & 2) ? 1.0 : 0.0;
    QuadOut o;
    o.pos = float4(lerp(rect.x, rect.z, fx), lerp(rect.y, rect.w, fy), params.x, 1.0);
    o.tc = float2(lerp(uv.x, uv.z, fx), lerp(uv.y, uv.w, fy));
    return o;
}

float4 psclear(QuadOut i) : SV_Target
{
    return color;
}

// inputs every back end binds: colour source, depth source, and the one sampler
Texture2D<float4> src : register(t0);
Texture2D<float> srcDepth : register(t1);
SamplerState samp : register(s0);

// The frame-buffer row rowOffset rows from texCoord's, for the copy filter, as 0-255 integers
int4 CopyRow(float2 texCoord, int rowOffset)
{
    float rowCoordinate = clamp(texCoord.y + float(rowOffset) * copyp.z, copyp.x, copyp.y);
    float4 colour;
    if (iparams.w != 0)
    {
        // half-size copy: box of four reads a quarter native pixel around the point
        float2 halfStep = params.zw * 0.25;
        colour = src.SampleLevel(samp, float2(texCoord.x - halfStep.x, rowCoordinate - halfStep.y), 0);
        colour = colour + src.SampleLevel(samp, float2(texCoord.x + halfStep.x, rowCoordinate - halfStep.y), 0);
        colour = colour + src.SampleLevel(samp, float2(texCoord.x - halfStep.x, rowCoordinate + halfStep.y), 0);
        colour = colour + src.SampleLevel(samp, float2(texCoord.x + halfStep.x, rowCoordinate + halfStep.y), 0);
        colour = colour * 0.25;
    }
    else
    {
        colour = src.SampleLevel(samp, float2(texCoord.x, rowCoordinate), 0);
    }
    return int4(colour * 255.0 + 0.5);
}

// EFB pokes: the native pixel under this one
int2 PokePixel(float4 pos)
{
    return int2(pos.xy / params.y);
}

// colour pokes: where the mask (t1) is set
float4 pspokecolor(QuadOut i) : SV_Target
{
    int2 p = PokePixel(i.pos);
    if (srcDepth.Load(int3(p, 0)) < 0.5) discard;
    return src.Load(int3(p, 0));
}

// depth pokes: the 24-bit depth in r (high), g, b; a marks a poked pixel
struct PokeDepthOut
{
    float4 col : SV_Target;
    float depth : SV_Depth;
};
PokeDepthOut pspokedepth(QuadOut i)
{
    int2 p = PokePixel(i.pos);
    float4 c = src.Load(int3(p, 0));
    if (c.a < 0.5) discard;
    uint r = (uint)round(c.r * 255.0), g = (uint)round(c.g * 255.0), b = (uint)round(c.b * 255.0);
    PokeDepthOut o;
    o.col = float4(0.0, 0.0, 0.0, 0.0);
    o.depth = (float)((r << 16) | (g << 8) | b) / 16777216.0;
    return o;
}
)";
// The EFB's pixels read as another format when the game changes it (Dolphin's
// FramebufferShaderGen::GenerateFormatConversionShader). RGBA6 is kept as x / 63 per channel,
// so RGB8 <-> RGBA6 move the same 24 bits between the two layouts; the 565 cases need nothing.
// (Also in the multisampled EFB's shaders, kQuadMSHLSL.)
static const char* kReinterpHLSL = R"(
// (One return, of one select expression: an early "if (...) return" is compiled into a "returned"
// flag that NVIDIA's OpenGL driver does not always honour; see konstColor in ubershader.cpp, W3.
// Both conversions are computed and the unused one is thrown away.)
float4 ReinterpColor(float4 v)
{
    // RGB8 -> RGBA6
    int4 s8 = int4(round(v * 255.0));
    int4 d6 = int4(s8.r >> 2, ((s8.r & 3) << 4) | (s8.g >> 4), ((s8.g & 15) << 2) | (s8.b >> 6), s8.b & 63);
    // RGBA6 -> RGB8
    int4 s6 = int4(round(v * 63.0));
    int4 d8 = int4((s6.r << 2) | (s6.g >> 4), ((s6.g & 15) << 4) | (s6.b >> 2), ((s6.b & 3) << 6) | s6.a, 255);
    return iparams.x == 0 ? float4(d6) / 63.0 : iparams.x == 1 ? float4(d8) / 255.0 : v;
}
)";
// After kReinterpHLSL: the blit, the format change and the EFB copy (Dolphin's
// TextureConverterShaderGen: the copy filter, gamma, YUV and each copy format's precision)
static const char* kQuadHLSL2 = R"(
// a texture drawn as it is (stereo halves, the GBA screens)
float4 psblit(QuadOut i) : SV_Target
{
    return src.Sample(samp, i.tc);
}

// the EFB read as another pixel format
float4 psreinterp(QuadOut i) : SV_Target
{
    return ReinterpColor(src.Load(int3(int2(i.pos.xy), 0)));
}

// An EFB copy (iparams.x the copy format, 16 the display copy).
// One return at the end, of a value picked by a select chain, never an early "if (...) return"
// followed by more code: an early return is compiled into a "returned" flag that NVIDIA's OpenGL
// driver does not always honour (W3, see konstColor in ubershader.cpp). The depth copy and the
// colour copy are two branches that each set `result` (they are not both computed: each reads a
// different source texture, and only the one the copy uses is bound).
float4 pscopy(QuadOut i) : SV_Target
{
    int fmt = iparams.x;
    float4 result;
    if (iparams.z != 0)
    {
        // depth: 24 bits split into bytes
        float d = saturate(srcDepth.SampleLevel(samp, i.tc, 0));
        uint z = (uint)(d * 16777215.0);
        float hi = (float)((z >> 16) & 255) / 255.0;
        float mid = (float)((z >> 8) & 255) / 255.0;
        float lo = (float)(z & 255) / 255.0;
        result = (fmt == 0 || fmt == 1 || fmt == 8) ? float4(hi, hi, hi, hi)
               : fmt == 9 ? float4(mid, mid, mid, mid)
               : fmt == 10 ? float4(lo, lo, lo, lo)
               : fmt == 3 ? float4(mid, mid, mid, hi)
               : (fmt == 11 || fmt == 12) ? float4(mid, lo, lo, mid)
               : float4(hi, mid, lo, 1.0);
    }
    else
    {
    // the copy filter: this row, and the rows above and below when they count
    int4 cur = CopyRow(i.tc, 0);
    int r = cur.r * (int)filt.y, g = cur.g * (int)filt.y, b = cur.b * (int)filt.y;
    if (filt.x != 0 || filt.z != 0)
    {
        int4 up = CopyRow(i.tc, -1), down = CopyRow(i.tc, 1);
        r += up.r * (int)filt.x + down.r * (int)filt.z;
        g += up.g * (int)filt.x + down.g * (int)filt.z;
        b += up.b * (int)filt.x + down.b * (int)filt.z;
    }
    r >>= 6;
    g >>= 6;
    b >>= 6;
    int a = filt.w != 0 ? cur.a : 255;
    // weights of 128 or more: the hardware's clamp wraps above 511
    if (filt.x + filt.y + filt.z >= 128)
    {
        r &= 511;
        g &= 511;
        b &= 511;
    }
    r = min(r, 255);
    g = min(g, 255);
    b = min(b, 255);
    // gamma
    if (copyp.w != 1.0)
    {
        r = (int)round(255.0 * pow((float)r / 255.0, copyp.w));
        g = (int)round(255.0 * pow((float)g / 255.0, copyp.w));
        b = (int)round(255.0 * pow((float)b / 255.0, copyp.w));
    }
    // YUV (the hardware's integer constants, rounding half up)
    if (iparams.y != 0)
    {
        int y = 66 * r + 129 * g + 25 * b + 16 * 256;
        int u = -38 * r - 74 * g + 112 * b + 128 * 256;
        int v = 112 * r - 94 * g - 18 * b + 128 * 256;
        r = (y >> 8) + ((y >> 7) & 1);
        g = (u >> 8) + ((u >> 7) & 1);
        b = (v >> 8) + ((v >> 7) & 1);
    }
    // what the copy format keeps of each channel
    float fr = (float)r / 255.0, fg = (float)g / 255.0, fb = (float)b / 255.0, fa = (float)a / 255.0;
    float r4 = (float)(r & 0xF0) / 240.0, a4 = (float)(a & 0xF0) / 240.0;
    result = fmt == 0 ? float4(r4, r4, r4, r4)                       // R4
           : (fmt == 1 || fmt == 8) ? float4(fr, fr, fr, fr)         // R8
           : fmt == 2 ? float4(r4, r4, r4, a4)                       // RA4
           : fmt == 3 ? float4(fr, fr, fr, fa)                       // RA8
           : fmt == 4 ? float4((float)(r & 0xF8) / 248.0, (float)(g & 0xFC) / 252.0, (float)(b & 0xF8) / 248.0, 1.0)   // RGB565
           : fmt == 5 ? float4((float)(r & 0xF8) / 248.0, (float)(g & 0xF8) / 248.0, (float)(b & 0xF8) / 248.0, (float)(a & 0xE0) / 224.0)   // RGB5A3
           : fmt == 7 ? float4(fa, fa, fa, fa)                       // A8
           : fmt == 9 ? float4(fg, fg, fg, fg)                       // G8
           : fmt == 10 ? float4(fb, fb, fb, fb)                      // B8
           : fmt == 11 ? float4(fr, fr, fr, fg)                      // RG8
           : fmt == 12 ? float4(fg, fg, fg, fb)                      // GB8
           : fmt == 16 ? float4(fr, fg, fb, 1.0)                     // the display copy
           : float4(fr, fg, fb, fa);                                 // RGBA8 and the rest
    }
    return result;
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
cbuffer QuadConstants : register(b0)
{
    float4 rect;
    float4 uv;
    float4 color;
    float4 params;
    int4 iparams;
    uint4 filt;
    float4 copyp;
};

struct QuadOut
{
    float4 pos : SV_Position;
    float2 tc : TEXCOORD0;
};

#ifdef REINTERP
Texture2DMS<float4, SAMPLES> srcMS : register(t0);
float4 psreinterpms(QuadOut i, uint s : SV_SampleIndex) : SV_Target
{
    return ReinterpColor(srcMS.Load(int2(i.pos.xy), s));
}
#else
Texture2DMS<float, SAMPLES> depthMS : register(t0);
float psresolvedepth(QuadOut i) : SV_Target
{
    float d = 0.0;
    for (int s = 0; s < SAMPLES; s++) d = max(d, depthMS.Load(int2(i.pos.xy), s));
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

// The backend, the EFB and the utility shaders (main thread, at start)
static bool InitDevice()
{
    if (!Gfx_Init()) return false;
    // The language the shader generators write (shader_language.h): HLSL, or with
    // RECOMP_NATIVE_SHADERS=1 the backend's own where it takes one (Vulkan and OpenGL; Direct3D 11's
    // is HLSL). Off by default until the native shaders are proven on real drivers.
    const char* native = getenv("RECOMP_NATIVE_SHADERS");
    g_shaderLanguage = native && *native == '1' ? Gfx_Caps().nativeShaders : ShaderLanguage::HLSL;
    g_glslDualSource = Gfx_Caps().dualSourceBlend;
    if (ShaderIsGlsl()) LOG_INFO("GX shaders: written in this backend's own language (RECOMP_NATIVE_SHADERS)");
    s_scale = g_videoConfig.internalScale;   // internal resolution from the video settings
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

    s_fullScreenVertexShader = QuadShader(GfxStage::Vertex, "vsmain");
    s_fillClearPixelShader = QuadShader(GfxStage::Pixel, "psclear");
    s_textureCopyPixelShader = QuadShader(GfxStage::Pixel, "pscopy");
    s_presentPixelShader = QuadShader(GfxStage::Pixel, "psblit");
    s_reinterpPS = QuadShader(GfxStage::Pixel, "psreinterp");
    if (s_efbSamples > 1)
    {
        s_reinterpMSPS = QuadShader(GfxStage::Pixel, "psreinterpms", s_efbSamples);
        s_resolveDepthPS = QuadShader(GfxStage::Pixel, "psresolvedepth", s_efbSamples);
        if (!s_reinterpMSPS || !s_resolveDepthPS) return false;
    }
    if (!s_fullScreenVertexShader || !s_fillClearPixelShader || !s_textureCopyPixelShader) return false;
    return true;
}

void Renderer_Init()
{
    // (with the backend's reason when it gave one: a player on an unsupported phone GPU got
    // only "video init failed" for every game, Sentry RECOMPARCH-X)
    if (!Video_Init())
    {
        if (g_videoFailReason.empty()) FATAL("The video output could not be started");
        FATAL("The video output could not be started: {}", g_videoFailReason);
    }
    if (!InitDevice()) FATAL("The renderer could not be started on this graphics device");
    if (g_config.texturePack) HiRes_Init(g_config.texturePackDir);   // high-resolution replacements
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
    StartCompileWorkers();
    StartUbershaders();
    s_ready = true;
    StartPipelinesAhead();   // the game's shaders and pipelines (when the game is known already: Renderer_SetGame)
}

// ------------------------------------------------------------------ registers
// A BP register's value as the GP last wrote it
static inline uint32_t BP(uint32_t reg)
{
    return g_gx.bp[reg & 0xFF];
}

// ------------------------------------------------------------------ shader keys
// The keys pick the generated shaders and are stored in the key lists and pipeline records, so
// each field holds exactly these register bits (YAGCD; Dolphin's XFMemory.h / BPMemory.h).

// The vertex shader's key from the XF registers and the batch's vertex components
// fieldWidth bits of a register value starting at lowBit, moved down to bit 0
static constexpr uint32_t RegisterField(uint32_t value, uint32_t lowBit, uint32_t fieldWidth)
{
    return (value >> lowBit) & ((1u << fieldWidth) - 1u);
}

static void BuildVSKey(VSKey& key)
{
    memset(&key, 0, sizeof(key));   // whole-byte comparisons need the gaps zeroed too
    const uint32_t genMode = BP(0x00);
    key.components = s_batchVertexFields;
    key.numColorChans = RegisterField(genMode, 4, 3);
    key.numTexGens = RegisterField(genMode, 0, 4);
    key.dualTex = RegisterField(g_gx.xfregs[XF_DUALTEX], 0, 1);
    // lighting controls in key order; when lighting is off for a channel (bit 1 clear) only bits 0 and 6 stay
    static constexpr uint32_t kLightingChannelRegisters[4] = { XF_COLOR0CNTRL, XF_COLOR1CNTRL, XF_ALPHA0CNTRL, XF_ALPHA1CNTRL };
    for (uint32_t channel = 0; channel < 4; ++channel)
    {
        const uint32_t control = g_gx.xfregs[kLightingChannelRegisters[channel]] & 0x7FFFu;
        key.chan[channel] = RegisterField(control, 1, 1) ? control : (control & 0x41u);
    }
    // per generated coordinate: its matrix setup, and the second matrix setup with dual texturing
    const uint32_t generatedCount = std::min<uint32_t>(key.numTexGens, 8);
    for (uint32_t coordinate = 0; coordinate < generatedCount; ++coordinate)
    {
        // projection, input form, type, source row, emboss source and light (bits 1-17)
        key.texMtxInfo[coordinate] = g_gx.xfregs[XF_TEXMTXINFO + coordinate] & 0x3FFFEu;
        // the post matrix index and normalize
        if (key.dualTex) key.postMtxInfo[coordinate] = g_gx.xfregs[XF_POSTMTXINFO + coordinate] & 0x13Fu;
    }
}

// The EFB's pixel format (PE control, BP 0x43 bits 0-2)
static uint32_t PixelFormat()
{
    return BP(0x43) & 7;
}

static GfxBlend BuildBlend();

// The pixel shader's key from the BP registers
static void BuildPSKey(PSKey& k)
{
    memset(&k, 0, sizeof(k));   // compared and hashed byte for byte
    constexpr uint32_t kLow24Bits = 0xFFFFFFu;
    const uint32_t genMode = BP(0x00);
    k.numTexGens = RegisterField(genMode, 0, 4);
    k.numTevStages = RegisterField(genMode, 10, 4) + 1;
    k.numIndStages = RegisterField(genMode, 16, 3);
    bool zfreeze = RegisterField(genMode, 19, 1) != 0;
    bool zEnable = RegisterField(BP(0x40), 0, 1) != 0;
    // combiner pair and indirect setup of each stage in use
    for (uint32_t stage = 0; stage < k.numTevStages; ++stage)
    {
        k.tevInd[stage] = BP(0x10 + stage) & 0x1FFFFFu;
        k.colorComb[stage] = BP(0xC0 + 2 * stage) & kLow24Bits;
        k.alphaComb[stage] = BP(0xC1 + 2 * stage) & kLow24Bits;
    }
    // eight registers each: swap tables always, stage orders only for pairs that are in use (a
    // TEV order register holds stages 2i and 2i + 1)
    for (uint32_t pair = 0; pair < 8; ++pair)
    {
        k.ksel[pair] = BP(0xF6 + pair) & kLow24Bits;
        if (2 * pair < k.numTevStages) k.tevOrder[pair] = BP(0x28 + pair) & kLow24Bits;
    }
    if (k.numIndStages != 0) k.indOrder = BP(0x27) & kLow24Bits;
    // alpha test: three register fields (3, 3 and 2 bits wide) packed next to each other
    const uint32_t alphaTest = BP(0xF3);
    k.alphaFunc = RegisterField(alphaTest, 16, 3) + 8 * RegisterField(alphaTest, 19, 3) + 64 * RegisterField(alphaTest, 22, 2);
    // z texture: type (bits 0-1) and operation (bits 2-3)
    k.zTexType = RegisterField(BP(0xF5), 0, 4);
    // fog: the 3-bit kind with two single bits stacked above it; kinds below 2 (or fog disabled) give 0
    // (Graphics > Disable fog: as fog off, Dolphin's bDisableFog in PixelShaderManager)
    const uint32_t fogRegister = BP(0xF1);
    const uint32_t fogShape = RegisterField(fogRegister, 21, 3);
    if (fogShape >= 2 && !g_config.disableFog)
        k.fogType = fogShape + 8 * RegisterField(fogRegister, 20, 1) + 16 * RegisterField(BP(0xE8), 10, 1);
    k.pixelFormat = PixelFormat();
    // constant alpha and dithering apply only to the frame-buffer format that stores alpha
    const bool hasAlphaChannel = k.pixelFormat == 1;
    const uint32_t blendMode = BP(0x41);
    // constant alpha only where alpha is written (Dolphin: pixel_shader_uid_data::useDstAlpha)
    k.dstAlphaEnable = (hasAlphaChannel && RegisterField(BP(0x42), 8, 1) && RegisterField(blendMode, 4, 1)) ? 1u : 0u;
    // dithering: RGBA6 only (Dolphin: uid_data->dither)
    if (hasAlphaChannel && RegisterField(blendMode, 2, 1)) k.flags |= PSF_DITHER;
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
// A new shader is compiled on a worker thread; until it is there its draws are skipped or drawn
// with the ubershaders (g_shaderMode). The key of every shader a game has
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

// Adds one key to the end of this game's list for its stage ("vs" or "ps")
template <typename KeyType>
static void RememberKey(const char* kind, const KeyType& key)
{
    const std::filesystem::path listFile = ShaderCacheDir() / KeyFile(kind);
    FILE* listHandle = _wfopen(listFile.c_str(), L"ab");
    if (!listHandle) return;
    fwrite(&key, sizeof(KeyType), 1, listHandle);
    fclose(listHandle);
}

struct CompileJob { GfxStage stage; std::string src; std::vector<uint8_t> key; };
// A finished compile, handed back to the GX thread (shader null: it failed)
struct CompileResult
{
    GfxStage stage;
    std::vector<uint8_t> key;
    GfxShader* shader;
};
// The compile queue: jobs in, results out, both under the one lock
static std::mutex s_buildQueueLock;
static std::condition_variable s_compileWake;
static std::deque<CompileJob> s_buildRequests;
static std::vector<CompileResult> s_builtShaders;
static std::atomic<int> s_outstandingBuilds{ 0 };   // queued and not yet collected
bool g_asyncShaders = true;   // new shaders compiled in the background (false: on the spot, the game waiting)
int g_shaderMode = 2;   // config.h shaderMode: 0 specialized, 1 skip drawing, 2 hybrid, 3 exclusive ubershaders

// Blocks until the queue has work, then takes the job that has waited longest
static CompileJob WaitForCompileJob()
{
    std::unique_lock<std::mutex> guard(s_buildQueueLock);
    s_compileWake.wait(guard, [] { return !s_buildRequests.empty(); });
    CompileJob job = std::move(s_buildRequests.front());
    s_buildRequests.pop_front();
    return job;
}

// Body of each compile thread: never returns
static void ShaderBuildThread()
{
    Thread_SetPriority(ThreadPriority::BelowNormal);
    std::vector<uint8_t> codeBuffer;   // one buffer for every job this thread handles
    for (;;)
    {
        CompileJob job = WaitForCompileJob();
        GfxShader* shader = nullptr;
        if (CompileHLSL(job.src, job.stage, codeBuffer)) shader = Gfx_CreateShader(job.stage, codeBuffer);
        std::lock_guard<std::mutex> guard(s_buildQueueLock);
        s_builtShaders.push_back(CompileResult{ job.stage, std::move(job.key), shader });
    }
}

// Puts a finished shader into its map under the key rebuilt from the result's bytes
template <typename KeyType>
static void StoreCompiledShader(const CompileResult& result, std::unordered_map<KeyType, GfxShader*, KeyHash<KeyType>>& cache)
{
    KeyType key;
    memcpy(&key, result.key.data(), sizeof(KeyType));
    cache.insert_or_assign(key, result.shader);
}

// Moves what the workers finished into the shader maps (graphics thread; nearly free when idle).
// A failed one stays null: its draws stay skipped and it isn't tried again.
static void CollectCompiled()
{
    if (s_outstandingBuilds.load(std::memory_order_acquire) == 0) return;
    static std::vector<CompileResult> arrivals;   // capacity survives between calls
    {
        std::lock_guard<std::mutex> guard(s_buildQueueLock);
        arrivals.swap(s_builtShaders);
    }
    for (const CompileResult& result : arrivals)
    {
        const size_t keyBytes = result.key.size();
        if (result.stage == GfxStage::Vertex && keyBytes == sizeof(VSKey)) StoreCompiledShader(result, s_vsCache);
        else if (result.stage == GfxStage::Pixel && keyBytes == sizeof(PSKey)) StoreCompiledShader(result, s_psCache);
        s_outstandingBuilds.fetch_sub(1, std::memory_order_acq_rel);
    }
    arrivals.clear();
}

// Half the hardware threads, at least one and at most six, each running ShaderBuildThread detached
static void StartCompileWorkers()
{
    const unsigned workerCount = std::clamp(std::thread::hardware_concurrency() / 2, 1u, 6u);
    for (unsigned worker = 0; worker < workerCount; ++worker) std::thread(ShaderBuildThread).detach();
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

// A shader for the compile workers (counted pending before it is queued, so a collect never
// sees more done than pending)
template <typename K>
static void QueueCompile(GfxStage stage, std::string src, const K& k)
{
    const uint8_t* bytes = (const uint8_t*)&k;
    CompileJob job{ stage, std::move(src), std::vector<uint8_t>(bytes, bytes + sizeof(K)) };
    s_outstandingBuilds.fetch_add(1, std::memory_order_acq_rel);
    {
        std::lock_guard<std::mutex> lk(s_buildQueueLock);
        s_buildRequests.push_back(std::move(job));
    }
    s_compileWake.notify_one();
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

// A key list's bytes written back whole (keys in `first`, then those in `second`)
template <typename K, typename A, typename B>
static void WriteKeyList(const std::filesystem::path& file, const A& first, const B& second)
{
    std::vector<uint8_t> bytes;
    bytes.reserve((first.size() + second.size()) * sizeof(K));
    auto add = [&](const K& k) {
        const uint8_t* p = (const uint8_t*)&k;
        bytes.insert(bytes.end(), p, p + sizeof(K));
    };
    for (const auto& k : first) add(k);
    for (const auto& k : second) add(k);
    WriteCacheFile(file, bytes);
}

// The game's shaders of one stage made ahead from its key list ("vs" / "ps"; main thread, as a
// game starts): those with compiled code made now (counted), the others queued (or, compiling
// on the spot, left to their first draw). The list is written back without duplicates, keys this
// run can't use kept at its end for another run.
template <typename K>
static int PreloadKind(const char* kind, std::unordered_map<K, GfxShader*, KeyHash<K>>& cache, std::string (*gen)(const K&),
                       GfxStage stage)
{
    const std::filesystem::path file = ShaderCacheDir() / KeyFile(kind);
    FILE* f = _wfopen(file.c_str(), L"rb");
    if (!f) return 0;
    std::vector<K> listed, unusable;
    std::unordered_set<K, KeyHash<K>> unusableSeen;
    K k;
    while (fread(&k, sizeof(K), 1, f) == 1)
    {
        if (!KeyUsableHere(k))
        {
            if (unusableSeen.insert(k).second) unusable.push_back(k);
        }
        else if (cache.emplace(k, nullptr).second)
            listed.push_back(k);
    }
    fclose(f);
    int made = 0, queued = 0;
    std::vector<uint8_t> code;
    for (const K& key : listed)
    {
        std::string src = gen(key);
        if (LoadCachedCode(src, stage, code))
        {
            cache[key] = Gfx_CreateShader(stage, code);
            made++;
        }
        else if (g_asyncShaders)
        {
            QueueCompile(stage, std::move(src), key);
            queued++;
        }
        else
            cache.erase(key);   // (compiled when first drawn)
    }
    if (queued) LOG_INFO("shader cache: {} {} shaders have no compiled code yet: compiling them in the background", queued, Gfx_ShaderTag(stage));
    std::vector<K> present;
    present.reserve(cache.size());
    for (const auto& entry : cache) present.push_back(entry.first);
    WriteKeyList<K>(file, present, unusable);
    return made;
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
    // rebuilt only when a different set of parts is asked for
    if (wordsFor != mask)
    {
        numWords = 0;
        for (uint32_t element = 0; element < GfxVtx_Elements; ++element)
        {
            if ((mask & (1u << element)) == 0) continue;
            const uint32_t firstWord = Gfx_VertexOffset(GfxVtx_All, element) / 4;
            const uint32_t wordCount = Gfx_VertexElementSize(element) / 4;
            for (uint32_t word = 0; word < wordCount; ++word) words[numWords++] = (uint8_t)(firstWord + word);
        }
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
    // a file that is only now being made starts with the header
    const bool freshFile = !std::filesystem::exists(s_pipelineFile);
    if (FILE* recordFile = _wfopen(s_pipelineFile.c_str(), L"ab"))
    {
        // each piece goes out as a single item of its own size
        const auto appendPiece = [recordFile](const void* piece, size_t pieceBytes) {
            fwrite(piece, pieceBytes, 1, recordFile);
        };
        if (freshFile) appendPiece(&kPipelineHeader, sizeof(kPipelineHeader));
        appendPiece(&r, sizeof(r));
        fclose(recordFile);
    }
}

// Turns one key into the text of its shader
template <typename K>
using ShaderSourceGenerator = std::string (*)(const K&);

// --precompile-shaders, one key list: every distinct shader it names is compiled into the cache
// (unless already there) and the list is rewritten without repeats; successes are added to
// `compiled`, failures returned
template <typename K>
static int PrecompileKind(const char* file, ShaderSourceGenerator<K> gen, GfxStage stage, int& compiled)
{
    std::vector<K> keys;
    std::unordered_set<K, KeyHash<K>> alreadyListed;
    const std::filesystem::path path = ShaderCacheDir() / file;
    FILE* listHandle = _wfopen(path.c_str(), L"rb");
    if (!listHandle)
    {
        LOG_INFO("precompile: no {} in {}", file, ShaderCacheDir().string());
        return 0;
    }
    // keys this device can use, each only the first time it appears
    for (K candidate; fread(&candidate, sizeof(K), 1, listHandle) == 1;)
        if (KeyUsableHere(candidate) && alreadyListed.insert(candidate).second) keys.push_back(candidate);
    fclose(listHandle);
    // many keys give the same source: each source once
    std::vector<std::string> sources;
    std::unordered_set<std::string> seenSrc;
    for (const K& key : keys)
    {
        std::string s = gen(key);
        if (seenSrc.insert(s).second) sources.push_back(std::move(s));
    }
    std::atomic<size_t> next{ 0 };
    std::atomic<int> ok{ 0 }, bad{ 0 };
    const unsigned n = std::max(1u, std::thread::hardware_concurrency());
    std::vector<std::thread> threads;
    for (unsigned t = 0; t < n; t++)
        threads.emplace_back([&] {
            std::vector<uint8_t> code;
            for (size_t i; (i = next.fetch_add(1)) < sources.size();)
            {
                if (LoadCachedCode(sources[i], stage, code)) continue;   // (compiled already)
                if (CompileHLSL(sources[i], stage, code)) ok++;
                else bad++;
            }
        });
    for (std::thread& t : threads) t.join();
    LOG_INFO("precompile: {}: {} keys, {} distinct shaders, {} compiled, {} failed", file, keys.size(), sources.size(), ok.load(),
             bad.load());
    WriteKeyList<K>(path, keys, std::vector<K>{});   // deduplicated list back on disk
    compiled += ok.load();
    return bad.load();
}

// --precompile-shaders <folder> (no window, no device): both key lists in that folder, then the
// two ubershaders; the return value counts what failed
int Renderer_PrecompileShaders(const std::string& folder)
{
    s_cacheDirOverride = folder;
    int succeeded = 0;
    int failed = PrecompileKind<VSKey>("vs_keys.bin", &GenerateVertexShader, GfxStage::Vertex, succeeded);
    failed += PrecompileKind<PSKey>("ps_keys.bin", &GeneratePixelShader, GfxStage::Pixel, succeeded);
    // ubershaders, vertex before pixel, sharing one code buffer (precompiled too, so a published
    // program has them ready at its first start)
    struct UberStep
    {
        std::string (*generate)();
        GfxStage stage;
    };
    static constexpr UberStep kUberSteps[2] = { { &GenerateUberVertexShader, GfxStage::Vertex }, { &GenerateUberPixelShader, GfxStage::Pixel } };
    std::vector<uint8_t> uberCode;
    for (const UberStep& step : kUberSteps)
    {
        if (CompileHLSL(step.generate(), step.stage, uberCode)) ++succeeded;
        else ++failed;
    }
    LOG_INFO("precompile: shader cache {}: {} compiled, {} failed", ShaderCacheDir().string(), succeeded, failed);
    return failed;
}

template <typename K>
static GfxShader* GetShader(const K& k, std::unordered_map<K, GfxShader*, KeyHash<K>>& cache, std::string (*gen)(const K&),
                            GfxStage stage, const char* kind)
{
    // known: its shader, or null while it compiles or after it failed
    auto known = cache.find(k);
    if (known != cache.end()) return known->second;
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
    // background compile: a null entry marks the key as in progress until the worker reports back
    cache[k] = nullptr;
    QueueCompile(stage, std::move(src), k);
    return nullptr;
}

// Shader lookup that short-cuts repeats: back-to-back draws usually ask for the same key, so the
// last key that produced a shader (and that shader) are kept, one pair per key type
template <typename K>
static GfxShader* ShaderRememberingLastKey(const K& key, std::unordered_map<K, GfxShader*, KeyHash<K>>& cache,
                                           std::string (*gen)(const K&), GfxStage stage, const char* kind)
{
    static K previousKey{};
    static GfxShader* previousShader = nullptr;
    if (previousShader != nullptr && memcmp(&previousKey, &key, sizeof(K)) == 0) return previousShader;
    CollectCompiled();
    GfxShader* found = GetShader(key, cache, gen, stage, kind);
    if (found != nullptr)
    {
        memcpy(&previousKey, &key, sizeof(K));
        previousShader = found;
    }
    return found;
}

static GfxShader* VertexShaderFor(const VSKey& key)
{
    return ShaderRememberingLastKey(key, s_vsCache, &GenerateVertexShader, GfxStage::Vertex, "vs");
}

static GfxShader* PixelShaderFor(const PSKey& key)
{
    return ShaderRememberingLastKey(key, s_psCache, &GeneratePixelShader, GfxStage::Pixel, "ps");
}

// GX's blend mode (BP 0x41) as a backend-neutral blend state
static GfxBlend BuildBlend()
{
    using F = GfxBlendFactor;
    const uint32_t bm = BP(0x41);
    // (the first blend modes a game uses, once each, in the debug log)
    static uint32_t seenModes[20];
    static int numSeen = 0;
    if (numSeen < 20 && std::find(seenModes, seenModes + numSeen, bm) == seenModes + numSeen)
    {
        seenModes[numSeen++] = bm;
        LOG_DEBUG("GX blend mode {:06x} (z mode {:06x}, PE control {:06x})", bm, BP(0x40), BP(0x43));
    }
    const uint32_t pf = PixelFormat();
    const bool hasAlpha = pf == 1;   // RGBA6_Z24
    GfxBlend b;
    const bool enable = bm & 1;
    const bool logic = (bm >> 1) & 1;
    const uint32_t dstF = (bm >> 5) & 7;
    const uint32_t srcF = (bm >> 8) & 7;
    const bool sub = (bm >> 11) & 1;
    const uint32_t logicMode = (bm >> 12) & 15;
    // An alpha test that can never pass writes no colour or alpha (only the depth, when the depth
    // test comes first): Dolphin's BlendingState::Generate (alpha_test_may_succeed)
    bool alphaMaySucceed = AlphaTestPretest(((BP(0xF3) >> 16) & 7) | (((BP(0xF3) >> 19) & 7) << 3) | (((BP(0xF3) >> 22) & 3) << 6)) != 0;
    bool writesColorChannels = ((bm >> 3) & 1) && alphaMaySucceed;
    bool writesAlphaChannel = ((bm >> 4) & 1) && hasAlpha && alphaMaySucceed;
    bool dstAlpha = ((BP(0x42) >> 8) & 1) && writesAlphaChannel;
    b.writeMask = 0;
    if (writesColorChannels) b.writeMask |= GfxWrite_RGB;
    if (writesAlphaChannel) b.writeMask |= GfxWrite_A;
    // GX factor codes 0-7 per side; codes 6 and 7 read the frame buffer's alpha, which only
    // exists in the format that has one (otherwise they act as one and zero)
    const F alphaOrOne = hasAlpha ? F::DstAlpha : F::One;
    const F inverseAlphaOrZero = hasAlpha ? F::InvDstAlpha : F::Zero;
    const F sourceColumn[8] = { F::Zero, F::One, F::DstColor, F::InvDstColor, F::Src1Alpha, F::InvSrc1Alpha, alphaOrOne, inverseAlphaOrZero };
    const F destinationColumn[8] = { F::Zero, F::One, F::SrcColor, F::InvSrcColor, F::Src1Alpha, F::InvSrc1Alpha, alphaOrOne, inverseAlphaOrZero };
    auto srcColor = [&sourceColumn](uint32_t code) { return sourceColumn[std::min<uint32_t>(code, 7)]; };
    auto dstColor = [&destinationColumn](uint32_t code) { return destinationColumn[std::min<uint32_t>(code, 7)]; };
    // colour factors that have an alpha counterpart; everything else passes through
    auto alphaEquivalentOf = [](F factor) {
        static constexpr std::pair<F, F> kColorToAlphaPairs[4] = {
            { F::SrcColor, F::SrcAlpha }, { F::InvSrcColor, F::InvSrcAlpha }, { F::DstColor, F::DstAlpha }, { F::InvDstColor, F::InvDstAlpha },
        };
        for (const auto& pairing : kColorToAlphaPairs)
            if (pairing.first == factor) return pairing.second;
        return factor;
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
        b.srcAlpha = alphaEquivalentOf(b.srcColor);
        b.dstAlpha = alphaEquivalentOf(b.dstColor);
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
        const Approx& approximation = kApprox[logicMode];
        if (approximation.enable)
        {
            // the colour equation from the table; alpha follows it with the alpha forms
            b.enable = 1;
            b.srcColor = approximation.src;
            b.dstColor = approximation.dst;
            b.colorOp = approximation.sub ? GfxBlendOp::RevSubtract : GfxBlendOp::Add;
            b.alphaOp = b.colorOp;
            b.srcAlpha = alphaEquivalentOf(approximation.src);
            b.dstAlpha = alphaEquivalentOf(approximation.dst);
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
// debug aids (main.cpp --dbg-nodepth, --dbg-nocull): no depth test, no culling
int g_dbgNoDepth = 0, g_dbgNoCull = 0;

// GX's z mode (BP 0x40) as a depth state: bit 0 test on, bits 1-3 the comparison (GX's order,
// which GfxDepth takes as is), bit 4 write
static GfxDepth BuildDepth()
{
    uint32_t zm = BP(0x40) & 31;
    if (g_dbgNoDepth) zm &= ~1u;
    GfxDepth d;
    if (zm & 1)
    {
        d.test = 1;
        d.func = (uint8_t)((zm >> 1) & 7);
        d.write = (zm >> 4) & 1;
    }
    return d;
}

// GX cull mode: 1 = cull back (clockwise front), 2 = cull front
static GfxCull ToCull(uint32_t cull) { return cull == 1 ? GfxCull::Back : cull == 2 ? GfxCull::Front : GfxCull::None; }

// Settings changed (anisotropy): samplers pick it up on their next use. Render thread only.
void Renderer_SamplerResetStub() {}

// (arbitraryMips: the texture's mip levels were drawn by hand, DetectArbitraryMips)
static GfxSampler BuildSampler(uint32_t samplerStateWord, uint32_t lodClampWord, bool hasMips, bool arbitraryMips)
{
    // texture mode 0 wrap codes; code 3 behaves like code 0 (clamp) on the hardware (Dolphin:
    // SamplerState::Generate)
    static constexpr GfxAddress kWrapModes[4] = { GfxAddress::Clamp, GfxAddress::Wrap, GfxAddress::Mirror, GfxAddress::Clamp };
    GfxSampler d;
    d.u = kWrapModes[RegisterField(samplerStateWord, 0, 2)];
    d.v = kWrapModes[RegisterField(samplerStateWord, 2, 2)];
    d.magLinear = (uint8_t)RegisterField(samplerStateWord, 4, 1);
    const uint32_t minificationFilterCode = RegisterField(samplerStateWord, 5, 3);   // minification filter code
    d.minLinear = minificationFilterCode >= 4 ? 1 : 0;
    d.mipLinear = (minificationFilterCode & 3) == 2 ? 1 : 0;
    const bool samplesMipLevels = hasMips && (minificationFilterCode & 3) != 0;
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
        d.mipLinear = (minificationFilterCode & 3) != 0;
    }
    // the game's own anisotropy: 1, 2 or 4 (the fourth setting is none, as Dolphin reads it)
    uint32_t gameAniso = (samplerStateWord >> 19) & 3;
    uint32_t aniso = gameAniso == 1 ? 2 : gameAniso == 2 ? 4 : 1;
    // user override, except for a game Dolphin's settings keep at its own (MaxAnisotropy = -1:
    // Spider-Man: Shattered Dimensions)
    if (!g_videoConfig.gameAnisotropy) aniso = std::max<uint32_t>(aniso, (uint32_t)g_config.anisotropy);
    d.anisotropy = (uint8_t)std::min(16u, aniso);
    d.lodBias = (float)(int8_t)((samplerStateWord >> 9) & 0xFF) / 32.0f;
    // (the maximum is checked first: a minimum above it is the maximum, as Dolphin reads them)
    float maxLod = (float)((lodClampWord >> 8) & 0xFF) / 16.0f;
    d.minLod = samplesMipLevels ? std::min((float)(lodClampWord & 0xFF) / 16.0f, maxLod) : 0.0f;
    d.maxLod = samplesMipLevels ? maxLod : 0.0f;
    if (!samplesMipLevels) d.lodBias = 0.0f;
    // Hand-drawn mip levels switch at the distance they do at 1x (Graphics > Arbitrary mipmap
    // detection; Dolphin's GetSamplerState): at a higher internal resolution the GPU would pick
    // finer levels (more pixels per texel), pushing such an effect (fog, water, sky) farther
    // away, so the bias adds log2 of the scale back; anisotropic filtering would push them away
    // too, so it is off for these textures
    if (samplesMipLevels && arbitraryMips && ArbitraryMipmapsOn())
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
static void ManualSamplerMode(int m, const GfxSampler& sampler, uint32_t samplerStateWord)
{
    // wrap 1, mirror 2, any other addressing 0
    auto wrapCodeBits = [](GfxAddress address) -> int32_t {
        if (address == GfxAddress::Wrap) return 1;
        if (address == GfxAddress::Mirror) return 2;
        return 0;
    };
    int32_t* row = s_texMode[m];
    int32_t description = wrapCodeBits(sampler.u) | (wrapCodeBits(sampler.v) << 2);
    description |= (sampler.magLinear != 0 ? 1 : 0) << 4;
    description |= (sampler.mipLinear != 0 ? 1 : 0) << 5;
    description |= (sampler.minLinear != 0 ? 1 : 0) << 6;
    description |= (int32_t)RegisterField(samplerStateWord, 8, 1) << 7;
    row[0] = description;
    // level-of-detail values in sixteenths, nearest integer (halves away from zero)
    const float lodValues[3] = { sampler.lodBias, sampler.minLod, sampler.maxLod };
    for (int lodSlot = 0; lodSlot < 3; ++lodSlot) row[1 + lodSlot] = (int32_t)std::lround(lodValues[lodSlot] * 16.0f);
}

// ------------------------------------------------------------------ texture map registers
// A per-map register: maps 0-3 sit in the first bank, maps 4-7 in the second. For example
// TexReg(m, 0x88, 0xA8) is map m's image 0 register
static uint32_t TexReg(int map, uint32_t firstBankMapZero, uint32_t secondBankMapFour)
{
    return map < 4 ? BP(firstBankMapZero + map) : BP(secondBankMapFour + (map - 4));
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
// What a unit was last loaded with and what the texture lookup (GetTexture) reported for it
// (one reference held). Members stay in the sequence LoadTexture's brace assignment fills them in.
struct Bound
{
    GfxTexture* tex = nullptr;
    GfxTexture* right = nullptr;   // separate right-eye texture of a stereo copy
    uint32_t w = 1, h = 1;
    bool mips = false, arbitrary = false;
    std::string name;
};
static Bound s_bound[8];
// TMEM bookkeeping for each of the eight texture maps
static Unit s_unit[8];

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
extern uint32_t g_framesPresented;   // (below)
static void SaveTextureBMP(GfxTexture* tex, const std::filesystem::path& path);
static void ScreenshotIfAsked(GfxTexture* tex);

// A BMP file's two headers (Microsoft's BITMAPFILEHEADER and BITMAPINFOHEADER, 54 bytes,
// little-endian): w x h, bottom-up rows, uncompressed, `bpp` bits a pixel, imageSize bytes of
// pixels after them
static void PutBmpHeaders(uint8_t out[54], uint32_t w, uint32_t h, uint16_t bpp, uint32_t imageSize)
{
    auto put16 = [&](int at, uint32_t v) {
        out[at] = (uint8_t)v;
        out[at + 1] = (uint8_t)(v >> 8);
    };
    auto storeWordLittleEndian = [&](int at, uint32_t v) {
        put16(at, v & 0xFFFF);
        put16(at + 2, v >> 16);
    };
    memset(out, 0, 54);
    out[0] = 'B';
    out[1] = 'M';
    storeWordLittleEndian(2, 54 + imageSize);   // the file's size
    storeWordLittleEndian(10, 54);              // where the pixels start
    storeWordLittleEndian(14, 40);              // the info header's size
    storeWordLittleEndian(18, w);
    storeWordLittleEndian(22, h);               // positive: rows from the bottom up
    put16(26, 1);               // planes
    put16(28, bpp);
    storeWordLittleEndian(30, 0);               // BI_RGB
    storeWordLittleEndian(34, imageSize);
    // (resolutions, colours used and important colours stay 0)
}

// A picture file opened for writing through the path itself (wide on Windows), never through a
// narrow text form of it, so a folder name outside the ANSI code page works. Null: can't be made.
static FILE* OpenPictureFile(const std::filesystem::path& path)
{
#ifdef _WIN32
    return _wfopen(path.c_str(), L"wb");
#else
    return fopen(path.c_str(), "wb");
#endif
}

// A decoded texture level (R, G, B, A bytes) as a 32-bit BMP: pixels B, G, R, A, no row padding
static void SaveRGBA32BMP(const std::filesystem::path& path, const uint32_t* rgba, uint32_t w, uint32_t h)
{
    FILE* f = OpenPictureFile(path);
    if (!f) return;
    std::vector<uint8_t> file(54 + (size_t)w * h * 4);
    PutBmpHeaders(file.data(), w, h, 32, w * h * 4);
    uint8_t* px = file.data() + 54;
    for (uint32_t y = 0; y < h; y++)
    {
        const uint8_t* src = (const uint8_t*)(rgba + (size_t)(h - 1 - y) * w);   // (bottom row first)
        for (uint32_t x = 0; x < w; x++, px += 4, src += 4)
        {
            px[0] = src[2];
            px[1] = src[1];
            px[2] = src[0];
            px[3] = src[3];
        }
    }
    fwrite(file.data(), 1, file.size(), f);
    fclose(f);
}

// The texture a texture map reads (Dolphin's TextureCacheBase::GetTexture / LoadImpl /
// TextureInfo): an EFB copy at its address, else decoded from RAM (or TMEM, preloaded) and
// cached by address, format, size and palette slot, hashed to see whether it changed. The cache
// keeps the reference. Sets the size read, whether it has mip levels and whether those were
// drawn by hand. Null: nothing to read.
static GfxTexture* GetTexture(int map, uint32_t* widthDestination, uint32_t* heightDestination, bool* hasMips, bool* arbitraryMips)
{
    *arbitraryMips = false;
    *hasMips = false;
    const uint32_t imageSizeFormatWord = TexReg(map, 0x88, 0xA8);
    const uint32_t w = (imageSizeFormatWord & 0x3FF) + 1, h = ((imageSizeFormatWord >> 10) & 0x3FF) + 1, fmt = (imageSizeFormatWord >> 20) & 15;
    *widthDestination = w;
    *heightDestination = h;
    s_texName[map].clear();
    s_texRight[map] = nullptr;
    const uint32_t addr = GxRamAddr(TexReg(map, 0x94, 0xB4));
    const uint32_t samplerStateWord = TexReg(map, 0x80, 0xA0), lodClampWord = TexReg(map, 0x84, 0xA4);
    const uint32_t tlut = TexReg(map, 0x98, 0xB8);
    const uint32_t img1 = TexReg(map, 0x8C, 0xAC), img2 = TexReg(map, 0x90, 0xB0);
    const bool capturing = Capturing();

    // test aid RECOMP_TEX_LOG=<frame>,<n>: the first n lookups from that frame on
    static int texLogFrame = -1, texLogLeft = 0;
    static const bool texLogOn = [] {
        const char* e = getenv("RECOMP_TEX_LOG");
        return e && sscanf(e, "%d,%d", &texLogFrame, &texLogLeft) == 2 && texLogFrame >= 0;
    }();
    if (texLogOn && texLogLeft > 0 && g_framesPresented >= (uint32_t)texLogFrame)
    {
        texLogLeft--;
        LOG_INFO("tex lookup: frame {} addr {:08x} {}x{} format {} efb copy {}", g_framesPresented, addr, w, h, fmt,
                 s_efbCopies.count(addr) ? "yes" : "no");
    }

    if (auto found = s_efbCopies.find(addr); found != s_efbCopies.end())
    {
        TexEntry& copy = found->second;
        // trusted when already checked this frame, otherwise when the memory under it is unchanged
        const bool stillValid = copy.tex != nullptr &&
                                (copy.hashedFrame == s_frame ||
                                 (PhysRangeOk(addr, copy.ramSize) && Hash64(PhysPtr(addr), copy.ramSize) == copy.ramHash));
        if (stillValid)
        {
            copy.lastUsed = s_frame;
            copy.hashedFrame = s_frame;
            // read at the size it was copied at (after scaling), or placed in a texture of the size read
            const bool sameSize = (uint32_t)((float)w * copy.copySX) == copy.w && (uint32_t)((float)h * copy.copySY) == copy.h;
            GfxTexture* leftEye = sameSize ? copy.tex : PaddedCopy(copy, w, h);
            if (copy.texR != nullptr) s_texRight[map] = sameSize ? copy.texR : PaddedCopy(copy, w, h, true);
            return leftEye;
        }
        // the game has put something else at this address: forget the copy and decode normally
        ReleaseTex(copy);
        s_efbCopies.erase(found);
    }

    // mip levels: the maximum LOD (4.4 fixed point) rounded up, while a level is above 1x1
    const bool mipmapped = ((samplerStateWord >> 5) & 3) != 0;
    constexpr uint32_t kMaxLevels = 16;
    uint32_t levels = 1;
    uint32_t levelW[kMaxLevels], levelH[kMaxLevels], levelOff[kMaxLevels], levelSize[kMaxLevels];
    levelW[0] = w;
    levelH[0] = h;
    if (mipmapped)
    {
        const uint32_t maxLevel = (((lodClampWord >> 8) & 0xFF) + 15) / 16;
        while (levels <= maxLevel && levels < kMaxLevels && (levelW[levels - 1] > 1 || levelH[levels - 1] > 1))
        {
            levelW[levels] = std::max(1u, levelW[levels - 1] / 2);
            levelH[levels] = std::max(1u, levelH[levels - 1] / 2);
            levels++;
        }
    }
    uint32_t total = 0;
    for (uint32_t l = 0; l < levels; l++)
    {
        levelOff[l] = total;
        levelSize[l] = GXTex_Size(fmt, levelW[l], levelH[l]);
        total += levelSize[l];
    }

    // where the data is: TMEM for a preloaded texture (GXPreLoadEntireTexture), else RAM
    const bool preloaded = (img1 >> 21) & 1;
    const uint8_t* data = nullptr;
    uint32_t keyAddr = addr;
    if (preloaded)
    {
        static std::vector<uint8_t> scratch;
        scratch.assign(total, 0);
        // (reads stop at TMEM's end: the rest stays zero)
        auto fromTmem = [](uint8_t* dst, uint32_t pos, uint32_t n) {
            if (pos >= sizeof(s_tmem)) return;
            memcpy(dst, s_tmem + pos, std::min<uint32_t>(n, (uint32_t)sizeof(s_tmem) - pos));
        };
        uint32_t even = (img1 & 0x7FFF) * 32, odd = (img2 & 0x7FFF) * 32;
        for (uint32_t l = 0; l < levels; l++)
        {
            uint8_t* dst = scratch.data() + levelOff[l];
            if (l == 0 && fmt == TF_RGBA8)
            {
                // RGBA8: each 64-byte block is 32 bytes of AR from the even bank, 32 of GB from the odd
                for (uint32_t b = 0; b + 64 <= levelSize[0]; b += 64)
                {
                    fromTmem(dst + b, even + b / 2, 32);
                    fromTmem(dst + b + 32, odd + b / 2, 32);
                }
                even += levelSize[0];   // (the even bank's position moves by the whole level, as Dolphin)
            }
            else if (l & 1)
            {
                fromTmem(dst, odd, levelSize[l]);
                odd += levelSize[l];
            }
            else
            {
                fromTmem(dst, even, levelSize[l]);
                even += levelSize[l];
            }
        }
        data = scratch.data();
        keyAddr = 0xF0000000u | ((img1 & 0x7FFF) * 32);
    }
    else
    {
        if (!PhysRangeOk(addr, total)) return nullptr;   // (a corrupt address)
        data = PhysPtr(addr);
    }

    const bool isPal = fmt == TF_C4 || fmt == TF_C8 || fmt == TF_C14X2;
    const uint32_t palFmt = (tlut >> 10) & 3;
    // the cache key: address 0-31, format 32-35, width 36-46, height 47-57, mipmapped 58,
    // "is a palette format" 59 (the texture's own format is C4, C8 or C14X2, whatever the TLUT
    // format; the TLUT format is told apart by the content hash), palette slot 60-62
    // (WriteRamCopy decodes the first four)
    auto keyOf = [&](uint32_t slot) {
        return (uint64_t)keyAddr | ((uint64_t)fmt << 32) | ((uint64_t)(w & 0x7FF) << 36) | ((uint64_t)(h & 0x7FF) << 47) |
               ((uint64_t)(levels > 1) << 58) | ((uint64_t)(isPal ? 1 : 0) << 59) | ((uint64_t)(slot & 7) << 60);
    };

    // checked this frame already and its sample unchanged: as it was
    if (!isPal && !preloaded && !capturing)
    {
        auto it = s_texCache.find(keyOf(0));
        if (it != s_texCache.end() && it->second.tex && it->second.hashedFrame == s_frame &&
            it->second.sampleHash == SampleHash(data, total))
        {
            TexEntry& e = it->second;
            e.lastUsed = s_frame;
            *hasMips = levels > 1;
            *arbitraryMips = e.arbitraryMips;
            s_texName[map] = e.modName;
            return e.tex;
        }
    }

    // the palette, in TMEM
    const uint8_t* pal = nullptr;
    uint32_t palLeft = 0, palLen = 0;
    if (isPal)
    {
        const uint32_t off = ((tlut & 0x3FF) * 512) % (uint32_t)sizeof(s_tmem);
        pal = s_tmem + off;
        palLeft = (uint32_t)sizeof(s_tmem) - off;
        palLen = std::min<uint32_t>(fmt == TF_C4 ? 32 : fmt == TF_C8 ? 512 : 32768, palLeft);
    }

    // what it is made of: the data, and for palette formats the palette too (the index data's
    // hash taken once a frame, kept in the slot-0 entry)
    TexEntry& first = s_texCache[keyOf(0)];
    const uint64_t sample = SampleHash(data, total);
    uint64_t dataHash;
    if (isPal && !capturing && first.dataHashFrame == s_frame && first.dataSample == sample)
        dataHash = first.dataHash;
    else
    {
        dataHash = Hash64(data, total);
        if (isPal)
        {
            first.dataHash = dataHash;
            first.dataHashFrame = s_frame;
            first.dataSample = sample;
        }
    }
    const uint64_t contentHash = isPal ? Hash64(pal, palLen, dataHash) ^ palFmt : dataHash;

    // palette formats: one entry per palette, up to 8 (the one with this content, else a free
    // slot, else the one unused longest)
    TexEntry* ent = &first;
    if (isPal)
    {
        int match = -1, freeSlot = -1, oldest = -1;
        uint32_t oldestUsed = 0;
        for (uint32_t slot = 0; slot < 8 && match < 0; slot++)
        {
            auto it = s_texCache.find(keyOf(slot));
            if (it == s_texCache.end() || !it->second.tex)
            {
                if (freeSlot < 0) freeSlot = (int)slot;
            }
            else if (it->second.hash == contentHash)
                match = (int)slot;
            else if (oldest < 0 || it->second.lastUsed < oldestUsed)
            {
                oldest = (int)slot;
                oldestUsed = it->second.lastUsed;
            }
        }
        const int slot = match >= 0 ? match : freeSlot >= 0 ? freeSlot : oldest;
        ent = &s_texCache[keyOf((uint32_t)slot)];
    }
    TexEntry& e = *ent;
    e.sampleHash = sample;
    *hasMips = levels > 1;

    // made from the same: as it is
    if (e.tex && e.hash == contentHash && !capturing)
    {
        e.lastUsed = s_frame;
        e.hashedFrame = s_frame;
        *arbitraryMips = e.arbitraryMips;
        s_texName[map] = e.modName;
        return e.tex;
    }

    // made again
    ReleaseTex(e);
    e.arbitraryMips = false;
    e.modName.clear();
    if (GraphicsMods_WantTextureNames())
    {
        e.modName = HiRes_TextureName(data, levelSize[0], pal, palLeft, fmt, w, h, mipmapped);
        GraphicsMods_TextureLoaded(e.modName);
        s_texName[map] = e.modName;
    }
    // a texture pack's replacement
    if (HiRes_Enabled() && !capturing)
        if (GfxTexture* hd = HiRes_Find(data, levelSize[0], pal, palLeft, fmt, w, h, mipmapped))
        {
            e.tex = hd;
            e.pooled = false;
            e.w = w;
            e.h = h;
            e.hash = contentHash;
            e.lastUsed = s_frame;
            e.hashedFrame = s_frame;
            return hd;
        }
    // decoded, every level (the buffers keep their size between calls)
    static std::vector<std::vector<uint32_t>> decoded;
    decoded.resize(levels);
    const uint32_t* levelData[kMaxLevels];
    for (uint32_t l = 0; l < levels; l++)
    {
        decoded[l].resize((size_t)levelW[l] * levelH[l]);
        GXTex_Decode(decoded[l].data(), data + levelOff[l], levelW[l], levelH[l], fmt, pal, palFmt);
        levelData[l] = decoded[l].data();
    }
    CreateTexture(e, w, h, levels, levelData, false);
    gxstats::Count(GxCount::TexturesUploaded);
    e.arbitraryMips = DetectArbitraryMips(decoded, w, h);
    static int arbitraryLogged = 0;
    if (e.arbitraryMips && arbitraryLogged < 8)
    {
        arbitraryLogged++;
        LOG_INFO("texture {:08x} ({}x{}, {} levels): its mip levels are drawn by hand", addr, w, h, levels);
    }
    if (g_dumpTextures) HiRes_Dump(data, levelSize[0], pal, palLeft, fmt, w, h, mipmapped, decoded[0].data());
    // a captured frame keeps each uploaded texture's top level as a picture, named by its
    // address and format
    if (capturing)
    {
        const std::string pictureName = std::format("tex_{:08x}_f{}.bmp", addr, fmt);
        SaveRGBA32BMP(pictureName, decoded[0].data(), w, h);
    }
    static int uploadsLogged = 0;
    if (uploadsLogged < 40)
    {
        uploadsLogged++;
        LOG_DEBUG("texture upload: map {} addr {:08x} {}x{} format {} levels {} palette format {}", map, addr, w, h, fmt, levels, palFmt);
    }
    e.hash = contentHash;
    e.lastUsed = s_frame;
    e.hashedFrame = s_frame;
    *arbitraryMips = e.arbitraryMips;
    return e.tex;
}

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
    // the projection (YAGCD; Dolphin's VertexShaderManager::SetProjectionMatrix): six values and
    // its type (0 perspective)
    float p0 = AsFloat(g_gx.xfregs[XF_PROJECTION + 0]), p1 = AsFloat(g_gx.xfregs[XF_PROJECTION + 1]);
    float p2 = AsFloat(g_gx.xfregs[XF_PROJECTION + 2]), p3 = AsFloat(g_gx.xfregs[XF_PROJECTION + 3]);
    float p4 = AsFloat(g_gx.xfregs[XF_PROJECTION + 4]), p5 = AsFloat(g_gx.xfregs[XF_PROJECTION + 5]);
    const bool orthographic = g_gx.xfregs[XF_PROJECTION + 6] != 0;
    if (!orthographic)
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
        float m[4][4] = {
            { p0, 0.0f, p1, 0.0f },
            { 0.0f, p2, p3, 0.0f },
            { 0.0f, 0.0f, p4, p5 },
            { 0.0f, 0.0f, -1.0f, 0.0f },
        };
        FreeLook_ApplyView(m);
        memcpy(c.proj, m, sizeof(m));
    }
    else
    {
        const float m[4][4] = {
            { p0, 0.0f, 0.0f, p1 },
            { 0.0f, p2, 0.0f, p3 },
            { 0.0f, 0.0f, p4, p5 },
            { 0.0f, 0.0f, 0.0f, 1.0f },
        };
        memcpy(c.proj, m, sizeof(m));
    }
    // graphics mods' move and scale (graphics_mods.h), on the projection as it is now (Dolphin:
    // after LoadProjectionMatrix, so after Free Look too)
    {
        const std::string* names[8];
        for (int i = 0; i < 8; i++) names[i] = withTextures ? &s_texName[i] : nullptr;
        GraphicsMods_Projection(orthographic, names, 8, c.proj);
    }
    // depth: the viewport's far value and depth range in units of the 24-bit depth buffer (both 1
    // when the host viewport applies the range itself), then the x and y mirroring. In that case
    // the shader only moves z / w from GX's -1..0 into the host's 0..1, and the host viewport's
    // depth range, set up by Flush when DepthRangeInViewport says so, turns it into GX's depth
    auto viewportValue = [](uint32_t index) { return XFFloat(0x1000 + XF_VIEWPORT + index); };
    c.depth[0] = s_depthInViewport ? 1.0f : viewportValue(5) / 16777216.0f;
    c.depth[1] = s_depthInViewport ? 1.0f : viewportValue(2) / 16777216.0f;
    c.depth[2] = *flipX;
    c.depth[3] = *flipY;
    // ambient 0 / 1 and material 0 / 1 colours, R G B A from the top byte down
    static const uint32_t matRegs[4] = { XF_AMBIENT0, XF_AMBIENT1, XF_MATERIAL0, XF_MATERIAL1 };
    for (int i = 0; i < 4; i++)
    {
        const uint32_t v = g_gx.xfregs[matRegs[i]];
        c.materials[i][0] = (int32_t)(v >> 24);
        c.materials[i][1] = (int32_t)((v >> 16) & 0xFF);
        c.materials[i][2] = (int32_t)((v >> 8) & 0xFF);
        c.materials[i][3] = (int32_t)(v & 0xFF);
    }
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
    // the colour given to vertices that have none: the game's MissingColorValue from Dolphin's
    // per-game settings (the setting holds R in its top byte, A in its lowest)
    for (int missingChannel = 0; missingChannel < 4; missingChannel++)
        c.missingColor[missingChannel] = (float)((g_videoConfig.missingColor >> (24 - 8 * missingChannel)) & 0xFF) / 255.0f;
    // lines and points (BP 0x22), read by ExpandLinesPoints' shaders; these are the values
    // Dolphin's GeometryShaderManager keeps as lineptparams and texoffset. The viewport's full
    // extent, then per shape (0 lines, 1 points) its size in sixths of a pixel, which texture
    // coordinates it offsets (bit 18 / bit 19 of each coordinate's size register, BP 0x30 + 2i
    // for coordinate i) and by how much (a 3-bit code each)
    const uint32_t lineWord = BP(0x22);
    c.linePt[0] = 2.0f * wd;
    c.linePt[1] = -2.0f * ht;
    // the offset each 3-bit code stands for (Dolphin's LINE_PT_TEX_OFFSETS), code -> offset:
    //   0 -> 0, 1 -> 16, 2 -> 8, 3 -> 4, 4 -> 2, 5 -> 1, 6 -> 1, 7 -> 1
    auto textureOffsetForCode = [](uint32_t code) -> int32_t { return code == 0 ? 0 : 16 >> std::min<uint32_t>(code - 1, 4); };
    for (int shape = 0; shape < 2; shape++)
    {
        c.linePt[2 + shape] = (float)((lineWord >> (8 * shape)) & 0xFF) / 6.0f;
        c.linePtTex[2 + shape] = textureOffsetForCode((lineWord >> (16 + 3 * shape)) & 7);
        for (int coordinate = 0; coordinate < 8; coordinate++)
        {
            const uint32_t sizeRegister = BP(0x30 + 2 * coordinate);
            c.linePtTex[shape] |= (int32_t)(((sizeRegister >> (18 + shape)) & 1) << coordinate);
        }
    }
    for (int i = 0; i < 3; i++)
    {
        c.cachedNormal[i] = s_cachedNormal[i];
        c.cachedTangent[i] = s_cachedTangent[i];
        c.cachedBinormal[i] = s_cachedBinormal[i];
    }
}

// An n-bit two's-complement field as a signed int
static inline int32_t SignExtend(uint32_t v, int bits)
{
    const uint32_t m = 1u << (bits - 1);
    v &= (1u << bits) - 1;
    return (int32_t)(v ^ m) - (int32_t)m;
}

// A fog register's 20-bit float (mantissa bits 0-10, exponent 11-18, sign 19) as a 32-bit one
static inline float FogFloat(uint32_t v)
{
    return AsFloat(((v & 0x7FF) << 12) | (((v >> 11) & 0xFF) << 23) | (((v >> 19) & 1) << 31));
}

extern int32_t g_tevKonst[4][4];   // (below)

// The pixel shaders' constants, from the BP registers and the sizes of the textures each map
// reads (texW/texH, one per map); Dolphin fills the same block in its PixelShaderManager
static void FillPSConstants(PSConstants& c, const uint32_t* texW, const uint32_t* texH)
{
    // start from an all-zero block (padding bytes included), then take the konst table whole
    unsigned char* const constantBytes = reinterpret_cast<unsigned char*>(&c);
    std::fill_n(constantBytes, sizeof(PSConstants), (unsigned char)0);
    memcpy(c.konst, g_tevKonst, sizeof(c.konst));
    // TEV colour registers, two per colour: the first holds red and alpha, the second blue and
    // green, each an 11-bit signed field (low one at bit 0, high one at bit 12); per colour the
    // array below names the word, already shifted, that feeds each output slot in turn
    for (uint32_t pair = 0; pair < 4; pair++)
    {
        const uint32_t pairRegister = 0xE0 + 2 * pair;
        const uint32_t redAlpha = BP(pairRegister), blueGreen = BP(pairRegister + 1);
        const uint32_t channelSources[4] = { redAlpha, blueGreen >> 12, blueGreen, redAlpha >> 12 };
        for (int channel = 0; channel < 4; channel++) c.colors[pair][channel] = SignExtend(channelSources[channel], 11);
    }
    // alpha test references, the constant alpha
    const uint32_t ac = BP(0xF3);
    c.alphaRef[0] = (int32_t)(ac & 0xFF);
    c.alphaRef[1] = (int32_t)((ac >> 8) & 0xFF);
    c.alphaRef[2] = (int32_t)(BP(0x42) & 0xFF);
    // texture sizes, and the texture coordinates' scales (SU_SSIZE / SU_TSIZE)
    for (int i = 0; i < 8; i++)
    {
        c.texDim[i][0] = (int32_t)texW[i];
        c.texDim[i][1] = (int32_t)texH[i];
        c.texDim[i][2] = (int32_t)(BP(0x30 + 2 * i) & 0xFFFF) + 1;
        c.texDim[i][3] = (int32_t)(BP(0x31 + 2 * i) & 0xFFFF) + 1;
    }
    memcpy(c.texMode, s_texMode, sizeof(c.texMode));
    // indirect texture scales: two stages per register, 8 bits each (s, t)
    for (int i = 0; i < 4; i++)
    {
        const uint32_t v = BP(i < 2 ? 0x25 : 0x26) >> ((i & 1) ? 8 : 0);
        c.indTexScale[i][0] = (int32_t)(v & 15);
        c.indTexScale[i][1] = (int32_t)((v >> 4) & 15);
    }
    // indirect matrices: six signed 11-bit elements and a scale exponent spread over three registers
    for (int m = 0; m < 3; m++)
    {
        const uint32_t a = BP(0x06 + 3 * m), b = BP(0x07 + 3 * m), cc = BP(0x08 + 3 * m);
        const int32_t scale = (int32_t)(((a >> 22) & 3) | (((b >> 22) & 3) << 2) | (((cc >> 22) & 3) << 4)) - 17;
        int32_t* r0 = c.indTexMtx[2 * m];
        int32_t* r1 = c.indTexMtx[2 * m + 1];
        r0[0] = SignExtend(a, 11);
        r1[0] = SignExtend(a >> 11, 11);
        r0[1] = SignExtend(b, 11);
        r1[1] = SignExtend(b >> 11, 11);
        r0[2] = SignExtend(cc, 11);
        r1[2] = SignExtend(cc >> 11, 11);
        r0[3] = -scale;
        r1[3] = -scale;
    }
    // z texture: the weights of the texel's R, G, B, A, and the bias
    switch (BP(0xF5) & 3)
    {
    case 0: c.zBias[0][3] = 1; break;                                                    // 8-bit
    case 1: c.zBias[0][0] = 1; c.zBias[0][3] = 256; break;                               // 16-bit (R low, A high)
    default: c.zBias[0][0] = 65536; c.zBias[0][1] = 256; c.zBias[0][2] = 1; break;      // 24-bit
    }
    c.zBias[1][3] = (int32_t)(BP(0xF4) & 0xFFFFFF);
    // fog curve parameters A and C as floats. With both exponents all ones (infinite or NaN) the
    // curve becomes a step, so the GPU never sees a NaN and fog is all or nothing (Dolphin's
    // IsNaNCase): A is 0 and C is +infinity when either register's sign bit is set, otherwise
    // -infinity
    const uint32_t fogA = BP(0xEE), fogC = BP(0xF1);
    auto exponentAllOnes = [](uint32_t fogWord) { return ((fogWord >> 11) & 0xFF) == 0xFF; };
    if (exponentAllOnes(fogA) && exponentAllOnes(fogC))
    {
        const bool signSet = (((fogA | fogC) >> 19) & 1) != 0;
        c.fogF[0] = 0.0f;
        c.fogF[1] = signSet ? INFINITY : -INFINITY;
    }
    else
    {
        c.fogF[0] = FogFloat(fogA);
        c.fogF[1] = FogFloat(fogC);
    }
    c.fogI[1] = (int32_t)(BP(0xEF) & 0xFFFFFF);
    c.fogI[3] = (int32_t)(BP(0xF0) & 0x1F);
    const uint32_t fogColour = BP(0xF2);
    for (int channel = 0; channel < 3; channel++) c.fogColor[channel] = (int32_t)((fogColour >> (16 - 8 * channel)) & 0xFF);
    // depth row of the pixel side: viewport far value, then its depth range, both unscaled
    auto viewportValue = [](uint32_t index) { return XFFloat(0x1000 + XF_VIEWPORT + index); };
    c.depthParams[1] = viewportValue(2);
    c.depthParams[0] = viewportValue(5);
    // range fog (BP 0xE8 bit 10; Dolphin's SetFogRangeAdjustChanged): the screen centre column
    // and the five adjustment words, each giving two entries of the flat range table; while it
    // is off, the centre term stays 0 and the span term stays 1
    const uint32_t rangeWord = BP(0xE8);
    float rangeCentreTerm = 0.0f, rangeSpanTerm = 1.0f;
    if ((rangeWord >> 10) & 1)
    {
        const float viewportSpan = 2.0f * viewportValue(0);
        const float centre = (float)((int)(rangeWord & 0x3FF) - 342);
        const float screen = viewportSpan != 0.0f ? centre / viewportSpan : 0.5f;
        rangeCentreTerm = screen * 2.0f - 1.0f;
        rangeSpanTerm = viewportSpan * (float)s_scale;
        float* rangeTable = &c.fogRange[0][0];
        for (uint32_t adjustment = 0; adjustment < 5; adjustment++)
        {
            const uint32_t adjustmentWord = BP(0xE9 + adjustment);
            rangeTable[2 * adjustment] = (float)((adjustmentWord >> 12) & 0xFFF) / 256.0f * 4.0f;
            rangeTable[2 * adjustment + 1] = (float)(adjustmentWord & 0xFFF) / 256.0f * 4.0f;
        }
    }
    c.fogF[2] = rangeCentreTerm;
    c.fogF[3] = rangeSpanTerm;
    // the z freeze plane, and the size of one EFB pixel in native pixels (1 / the internal
    // resolution scale)
    memcpy(c.zSlope, s_zSlope, sizeof(s_zSlope));
    c.efbScale[0] = c.efbScale[1] = 1.0f / (float)s_scale;
}

// TEV konst colours as the BP writes left them: per konst register R, G, B, A (0-255)
int32_t g_tevKonst[4][4] = {};

// frames shown so far (every present counts)
uint32_t g_framesPresented = 0;

// --capture: the frame (counted from 1) whose draws go to capture.txt, 0 when not capturing;
// the file stays open once written to
uint32_t g_captureFrame = 0;
static FILE* s_captureFile = nullptr;
static bool Capturing()
{
    return g_captureFrame != 0 && g_framesPresented + 1 == g_captureFrame;
}
static void CaptureLog(const std::string& line)
{
    if (!s_captureFile) s_captureFile = fopen("capture.txt", "w");
    if (!s_captureFile) return;
    fputs(line.c_str(), s_captureFile);
    fputc('\n', s_captureFile);
    fflush(s_captureFile);   // (a crash keeps what was written)
}

static bool s_targetIsEFB = false;   // draws go into the EFB (its resolved copies then go stale)
// draws into the EFB
static void SetEFBTarget()
{
    Gfx_SetRenderTarget(s_efbColor, s_frameBufferDepthTarget);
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

// ------------------------------------------------------------------ draw counting
static uint32_t s_drawCount = 0;   // batches drawn (Flush)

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
static void BBoxAddBatch(float xOrig, float yOrig, float wd, float ht, float xoff, float yoff, int scissorLeft, int scissorTop, int scissorRight, int scissorBottom)
{
    const uint32_t* pp = &g_gx.xfregs[XF_PROJECTION];   // the projection's registers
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
    if (behind) { x0 = (float)scissorLeft; y0 = (float)scissorTop; x1 = (float)scissorRight; y1 = (float)scissorBottom; }
    if (x0 > x1 || y0 > y1) return;
    int l = std::max(scissorLeft, (int)std::floor(x0)), r = std::min(scissorRight - 1, (int)std::ceil(x1));
    int t = std::max(scissorTop, (int)std::floor(y0)), b = std::min(scissorBottom - 1, (int)std::ceil(y1));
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
    // the two z counters as they stand; the register picks one of them or their sum:
    //   0x18, 0x1C  depth test input / output, early test   (zloc)
    //   0x20, 0x24  depth test input / output, late test    (z)
    //   0x28        blend input                             (zloc + z)
    //   0x2C        EFB copy clocks: always 0, Dolphin doesn't count them either
    const uint32_t zloc = s_perfCount[PerfZCompLoc].load();
    const uint32_t z = s_perfCount[PerfZComp].load();
    const uint32_t registerIndex = (peOffset - 0x18u) / 4u;
    uint32_t selectedCount = 0;
    if (registerIndex < 2) selectedCount = zloc;
    else if (registerIndex < 4) selectedCount = z;
    else if (registerIndex == 4) selectedCount = zloc + z;
    const uint32_t v = selectedCount / 4;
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
    // the box's two corner words hold a column in bits 12-22 and a row in bits 0-10
    auto columnOf = [](uint32_t cornerWord) { return (int)((cornerWord >> 12) & 0x7FF); };
    auto rowOf = [](uint32_t cornerWord) { return (int)(cornerWord & 0x7FF); };
    const uint32_t topLeft = BP(0x20), bottomRight = BP(0x21);
    const int left = columnOf(topLeft), top = rowOf(topLeft);
    const int right = columnOf(bottomRight), bottom = rowOf(bottomRight);
    if (left > right || top > bottom) return false;
    // the offset, stored in units of two pixels: x in bits 0-9, y in bits 10-19
    const uint32_t offsetWord = BP(0x59);
    const int xo = (int)(offsetWord & 0x3FF) * 2, yo = (int)((offsetWord >> 10) & 0x3FF) * 2;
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

// ------------------------------------------------------------------ drawing a batch
// The textures a draw binds, each with a reference of its own until the draw is over: a later
// map's lookup can let go of an earlier map's texture (another palette at the same address, an
// EFB copy read at two sizes), and a draw that bound a freed view crashed NVIDIA's driver
struct DrawTextureHold
{
    GfxTexture* tex[8] = {};
    GfxTexture* right[8] = {};
    void Hold(int m, GfxTexture* t, GfxTexture* r)
    {
        Gfx_AddRef(t);
        Gfx_AddRef(r);
        tex[m] = t;
        right[m] = r;
    }
    ~DrawTextureHold()
    {
        for (int m = 0; m < 8; m++)
        {
            Gfx_Release(tex[m]);
            Gfx_Release(right[m]);
        }
    }
};

static uint32_t s_capturedDraws = 0;   // draws logged in the captured frame

// --capture: the draw about to be made, in capture.txt (and its shaders' sources)
static void CaptureDraw(const VSKey& vk, const PSKey& pk, const GfxDraw& draw, const VSConstants& vc, uint32_t used,
                        const uint32_t* texW, const uint32_t* texH, const float rect[4], bool uber)
{
    const uint32_t* xf = g_gx.xfregs;
    auto xff = [](uint32_t i) { return XFFloat(i); };
    std::string s = std::format("draw {}: {} indices, kind {}, components {:08x}, tev {} texgen {} ind {}, blend {:06x} zmode {:06x} "
                                "cull {}, fog {:x}, alpha func {:02x}, pixel format {}",
                                s_capturedDraws, s_indices.size(), (int)s_batchKind, vk.components, pk.numTevStages, pk.numTexGens,
                                pk.numIndStages, BP(0x41), BP(0x40), (int)draw.cull, pk.fogType, pk.alphaFunc, pk.pixelFormat);
    s += std::format("\n  color comb {:06x} {:06x} alpha comb {:06x} {:06x}", pk.colorComb[0], pk.colorComb[1], pk.alphaComb[0],
                     pk.alphaComb[1]);
    s += std::format("\n  viewport ({:.1f}, {:.1f}) {:.1f} x {:.1f}, projection type {}", rect[0], rect[1], rect[2], rect[3],
                     xf[XF_PROJECTION + 6]);
    s += std::format("\n  chan {:04x} {:04x} {:04x} {:04x}, mat0 {:08x} amb0 {:08x}, color0 ctl {:08x} alpha0 ctl {:08x}", vk.chan[0],
                     vk.chan[1], vk.chan[2], vk.chan[3], xf[XF_MATERIAL0], xf[XF_AMBIENT0], xf[XF_COLOR0CNTRL], xf[XF_ALPHA0CNTRL]);
    for (int m = 0; m < 8; m++)
        if (used & (1u << m))
        {
            const uint32_t imageSizeFormatWord = TexReg(m, 0x88, 0xA8);
            s += std::format("\n  map {}: addr {:08x} {}x{} format {}", m, GxRamAddr(TexReg(m, 0x94, 0xB4)), texW[m], texH[m],
                             (imageSizeFormatWord >> 20) & 15);
        }
    // texture generator 0, its matrix and post matrix
    const uint32_t tmi = s_verts.empty() ? 0 : (s_verts[0].mtx[0] >> 8) & 0xFF;
    const uint32_t post = xf[XF_POSTMTXINFO] & 0x3F;
    s += std::format("\n  texgen0 info {:08x} post {:08x} matrix {} (", xf[XF_TEXMTXINFO], xf[XF_POSTMTXINFO], tmi);
    for (uint32_t i = 0; i < 8; i++) s += std::format("{}{:.4f}", i ? " " : "", xff((tmi * 4 + i) & 0xFFF));
    s += ") post matrix (";
    for (uint32_t i = 0; i < 8; i++) s += std::format("{}{:.4f}", i ? " " : "", xff(0x500 + ((post * 4 + i) & 0xFF)));
    s += std::format(") map0 mode0 {:06x} mode1 {:06x} dualtex {}", BP(0x80), BP(0x84), xf[XF_DUALTEX]);
    s += "\n  projection";
    for (int i = 0; i < 6; i++) s += std::format(" {:.5f}", AsFloat(xf[XF_PROJECTION + i]));
    s += std::format(", depth range {:.1f} far {:.1f}", xff(0x1000 + XF_VIEWPORT + 2), xff(0x1000 + XF_VIEWPORT + 5));
    if (!s_verts.empty())
    {
        const uint32_t pm = (s_verts[0].mtx[0] & 0x3F) * 4;
        s += "\n  vertex 0 position matrix";
        for (uint32_t i = 0; i < 12; i++) s += std::format(" {:.4f}", xff(pm + i));
    }
    // the shaders' sources, for draws with a texture
    if (used)
    {
        std::error_code ec;
        std::filesystem::create_directories("capture_shaders", ec);
        char path[64];
        snprintf(path, sizeof(path), "capture_shaders/%03u_ps.hlsl", s_capturedDraws);
        if (FILE* f = fopen(path, "w"))
        {
            const std::string src = GeneratePixelShader(pk);
            fwrite(src.data(), 1, src.size(), f);
            fclose(f);
        }
        snprintf(path, sizeof(path), "capture_shaders/%03u_vs.hlsl", s_capturedDraws);
        if (FILE* f = fopen(path, "w"))
        {
            const std::string src = GenerateVertexShader(vk);
            fwrite(src.data(), 1, src.size(), f);
            fclose(f);
        }
        s += std::format("\n  shaders: capture_shaders/{:03}_ps.hlsl / _vs.hlsl", s_capturedDraws);
    }
    s += "\n  tev order";
    for (uint32_t i = 0; i < 8; i++) s += std::format(" {:06x}", BP(0x28 + i));
    s += std::format(", xf colors {} texgens {}, gen mode {:06x}, fog {:06x} range {:06x}, ksel", xf[XF_NUMCOLORS], xf[XF_NUMTEXGENS],
                     BP(0x00), BP(0xF1), BP(0xE8));
    for (uint32_t i = 0; i < 8; i++) s += std::format(" {:06x}", BP(0xF6 + i));
    // the batch's bounds after its transforms
    float x0 = 1e30f, x1 = -1e30f, y0 = 1e30f, y1 = -1e30f, z0 = 1e30f, z1 = -1e30f, wMin = 1e30f;
    for (const BatchVertex& v : s_verts)
    {
        float c[4];
        ToClipSpace(v, vc, c);
        wMin = std::min(wMin, c[3]);
        if (c[3] == 0.0f) continue;
        x0 = std::min(x0, c[0] / c[3]);
        x1 = std::max(x1, c[0] / c[3]);
        y0 = std::min(y0, c[1] / c[3]);
        y1 = std::max(y1, c[1] / c[3]);
        z0 = std::min(z0, c[2] / c[3]);
        z1 = std::max(z1, c[2] / c[3]);
    }
    s += std::format("\n  ndc x {:.3f}..{:.3f} y {:.3f}..{:.3f} z {:.4f}..{:.4f}, smallest w {:.4f}", x0, x1, y0, y1, z0, z1, wMin);
    if (!s_verts.empty())
    {
        const BatchVertex& v = s_verts[0];
        s += std::format("\n  vertex 0: color {:08x} tex0 ({:.4f}, {:.4f}) pos ({:.4f}, {:.4f}, {:.4f})", v.col[0], v.tex[0][0], v.tex[0][1],
                         v.pos[0], v.pos[1], v.pos[2]);
    }
    s += std::format("\n  ps flags {:x}, uint target {}, logic op {}, ubershaders {}", pk.flags, draw.uintTarget, (BP(0x41) >> 12) & 15,
                     uber ? "yes" : "no");
    CaptureLog(s);
}

// --capture: after the draw, the EFB's depth at its centre, and pictures of the EFB
static void CaptureAfterDraw()
{
    std::vector<uint8_t> px;
    uint32_t pitch = 0;
    GfxTexture* depth = EFBDepthForReading();
    if (depth && Gfx_ReadTexture(depth, px, pitch) && depth->w && depth->h)
    {
        float d;
        memcpy(&d, px.data() + (size_t)(depth->h / 2) * pitch + (size_t)(depth->w / 2) * 4, 4);
        CaptureLog(std::format("  efb depth at the centre {:.6f}", d));
    }
    char path[64];
    if (s_capturedDraws < 12)
    {
        snprintf(path, sizeof(path), "efbstep_%02u.bmp", s_capturedDraws);
        SaveTextureBMP(EFBColorForReading(), path);
    }
    // test aid RECOMP_CAPTURE_EFB=<first>-<last>: the EFB's colour and alpha after those draws
    static int first = -1, last = -1;
    static bool parsed = false;
    if (!parsed)
    {
        parsed = true;
        if (const char* e = getenv("RECOMP_CAPTURE_EFB"))
            if (sscanf(e, "%d-%d", &first, &last) != 2) first = last = -1;
    }
    if (first < 0) return;
    CaptureLog(std::format("  draw number {}", s_capturedDraws));
    if ((int)s_capturedDraws < first || (int)s_capturedDraws > last) return;
    GfxTexture* color = EFBColorForReading();
    snprintf(path, sizeof(path), "efbdraw_%04u_rgb.bmp", s_capturedDraws);
    SaveTextureBMP(color, path);
    if (!color || !Gfx_ReadTexture(color, px, pitch)) return;
    // alpha as grey, through a texture of its own
    std::vector<uint32_t> grey((size_t)color->w * color->h);
    for (uint32_t y = 0; y < color->h; y++)
        for (uint32_t x = 0; x < color->w; x++)
        {
            const uint32_t a = px[(size_t)y * pitch + x * 4 + 3];
            grey[(size_t)y * color->w + x] = a | (a << 8) | (a << 16) | 0xFF000000u;
        }
    const void* level = grey.data();
    if (GfxTexture* t = Gfx_CreateTexture(color->w, color->h, 1, GfxFormat::RGBA8, 0, &level))
    {
        snprintf(path, sizeof(path), "efbdraw_%04u_a.bmp", s_capturedDraws);
        SaveTextureBMP(t, path);
        Gfx_Release(t);
    }
}

// The batch drawn (Dolphin's VertexManagerBase::Flush): its shaders, state, textures and
// constants from the registers as they are now. Every way out leaves the batch empty.
static void Flush()
{
    GxTimer stateTimer(GxStep::State);
    struct EmptyBatch
    {
        ~EmptyBatch()
        {
            s_verts.clear();
            s_indices.clear();
        }
    } emptyBatch;
    if (s_indices.empty() || !s_ready) return;
    const uint32_t gen = BP(0x00);
    const uint32_t cullMode = (gen >> 14) & 3;
    const bool zfreeze = (gen >> 19) & 1;
    const bool triangles = s_batchKind == BatchKind::Triangles;
    // cull all: nothing drawn, but the depth plane for z freeze still follows it (as Dolphin)
    if (cullMode == 3 && triangles)
    {
        if (!zfreeze)
        {
            VSConstants vc;
            float one = 1.0f;
            FillVSConstants(vc, &one, &one);
            CalculateZSlope(vc);
        }
        return;
    }

    // shaders: specialized, or the ubershaders (exclusive mode, or standing in for missing ones)
    VSKey vk;
    PSKey pk;
    GfxShader* vs = nullptr;
    GfxShader* ps = nullptr;
    bool uber = false;          // drawn with the ubershaders
    bool uberOutright = false;  // ... chosen here, not standing in for a pipeline being made
    {
        GxTimer t(GxStep::Shaders);
        BuildVSKey(vk);
        BuildPSKey(pk);
        GfxShader* uvs = s_uberVS.load(std::memory_order_acquire);
        GfxShader* ups = s_uberPS.load(std::memory_order_acquire);
        if (g_shaderMode == 3 && uvs && ups)
        {
            vs = uvs;
            ps = ups;
            uber = uberOutright = true;
        }
        else
        {
            vs = VertexShaderFor(vk);
            ps = PixelShaderFor(pk);
            if ((!vs || !ps) && g_shaderMode >= 2 && uvs && ups)
            {
                vs = uvs;
                ps = ups;
                uber = uberOutright = true;
            }
        }
    }
    if (!vs || !ps) return;   // (left out until its shaders are there, as Dolphin's asynchronous mode)

    // XF memory, only when it changed: 0x000-0x0FF then 0x400-0x67F (gfx.h kXfPackedWords)
    if (s_xfDirty)
    {
        GxTimer t(GxStep::XFUpload);
        gxstats::Count(GxCount::XFUploads);
        static uint32_t packed[kXfPackedWords];
        static_assert(kXfPackedWords == 0x100 + 0x280);
        memcpy(packed, g_gx.xfmem, 0x100 * 4);
        memcpy(packed + 0x100, g_gx.xfmem + 0x400, 0x280 * 4);
        Gfx_SetXFMemory(packed, sizeof(packed));
        s_xfDirty = false;
    }

    // the viewport, after the scissor box that goes with it (BPFunctions SetViewport / SetScissor)
    const float wd = XFFloat(0x1000 + XF_VIEWPORT + 0), ht = XFFloat(0x1000 + XF_VIEWPORT + 1);
    const float xOrig = XFFloat(0x1000 + XF_VIEWPORT + 3), yOrig = XFFloat(0x1000 + XF_VIEWPORT + 4);
    ScissorBox box;
    if (!ScissorBest(xOrig - wd, xOrig + wd, yOrig - ht, yOrig + ht, box)) return;
    float left = xOrig - wd - (float)box.xoff, top = yOrig + ht - (float)box.yoff;
    float width = 2.0f * wd, height = -2.0f * ht;
    if (UseVertexRounding())
    {
        left = std::round(left);
        top = std::round(top);
        width = std::round(width);
        height = std::round(height);
    }
    // a mirrored viewport (negative extent) is drawn as its positive rectangle, the mirroring
    // left to the vertex shader through the flips
    float flipX = 1.0f, flipY = 1.0f;
    auto straightenAxis = [](float& start, float& extent, float& flip) {
        if (!(extent < 0.0f)) return;   // (NaN too stays as it is)
        start += extent;
        extent = -extent;
        flip = -1.0f;
    };
    straightenAxis(left, width, flipX);
    straightenAxis(top, height, flipY);
    static int viewportLogs = 0;
    if (viewportLogs < 6)
    {
        viewportLogs++;
        LOG_DEBUG("GX viewport: wd {} ht {} orig ({}, {}) offset ({}, {}) -> ({}, {}) {} x {}, projection {} ({} {} {} {} {} {})", wd, ht,
                  xOrig, yOrig, box.xoff, box.yoff, left, top, width, height, g_gx.xfregs[XF_PROJECTION + 6],
                  AsFloat(g_gx.xfregs[XF_PROJECTION + 0]), AsFloat(g_gx.xfregs[XF_PROJECTION + 1]),
                  AsFloat(g_gx.xfregs[XF_PROJECTION + 2]), AsFloat(g_gx.xfregs[XF_PROJECTION + 3]),
                  AsFloat(g_gx.xfregs[XF_PROJECTION + 4]), AsFloat(g_gx.xfregs[XF_PROJECTION + 5]));
    }
    const float sc = (float)s_scale;
    Gfx_SetViewport(left * sc, top * sc, width * sc, height * sc);
    Gfx_SetScissor(box.x0 * s_scale, box.y0 * s_scale, box.x1 * s_scale, box.y1 * s_scale);
    if (s_bboxActive) BBoxAddBatch(xOrig, yOrig, wd, ht, (float)box.xoff, (float)box.yoff, box.x0, box.y0, box.x1, box.y1);

    // textures (before the constants: graphics mods' projection targets name them)
    GfxDraw draw;
    uint32_t texW[8], texH[8];
    for (int m = 0; m < 8; m++)
    {
        texW[m] = texH[m] = 1;
        s_texName[m].clear();
        s_texRight[m] = nullptr;
    }
    DrawTextureHold held;
    uint32_t used = 0;
    if (pk.numTexGens)
    {
        // the maps the TEV stages sample: per stage a 12-bit order field (odd stages in the upper
        // half of the word), its bit 6 turning the map in bits 0-2 on
        for (uint32_t stage = 0; stage < pk.numTevStages; stage++)
        {
            const uint32_t orderField = (pk.tevOrder[stage / 2] >> ((stage & 1) * 12)) & 0xFFF;
            if (orderField & 0x40) used |= 1u << (orderField & 7);
        }
        // each indirect stage's map: 6-bit fields of the indirect order
        for (uint32_t st = 0; st < pk.numIndStages; st++) used |= 1u << ((pk.indOrder >> (6 * st)) & 7);
    }
    const bool manualSampling = pk.flags & PSF_MANUAL_SAMPLING;
    for (int m = 0; m < 8; m++)
    {
        if (!(used & (1u << m))) continue;
        GxTimer t(GxStep::Textures);
        bool mips = false, arbitrary = false;
        GfxTexture* tex = LoadTexture(m, &texW[m], &texH[m], &mips, &arbitrary);
        held.Hold(m, tex, s_texRight[m]);
        draw.textures[m] = tex;
        const uint32_t samplerStateWord = TexReg(m, 0x80, 0xA0);
        draw.samplers[m] = BuildSampler(samplerStateWord, TexReg(m, 0x84, 0xA4), mips, arbitrary);
        if (manualSampling) ManualSamplerMode(m, draw.samplers[m], samplerStateWord);
    }
    draw.numTextures = 8;   // (unused maps stay unbound)
    tmem::FinalizeBinds(used);

    // vertex constants (and the z freeze plane)
    s_depthInViewport = DepthRangeInViewport(pk);
    VSConstants vc;
    FillVSConstants(vc, &flipX, &flipY, true);
    if (!zfreeze && triangles) CalculateZSlope(vc);

    // graphics mods may leave the draw out (the state above is set all the same, as Dolphin's)
    const std::string* names[8];
    for (int m = 0; m < 8; m++) names[m] = &s_texName[m];
    if (GraphicsMods_SkipDraw(names, used ? 8 : 0)) return;

    // pixel constants; a captured frame also logs the ones its draws depend on most
    PSConstants pc;
    FillPSConstants(pc, texW, texH);
    const bool capturing = Capturing();
    if (capturing)
    {
        const float* fogFloats = pc.fogF;
        const int32_t* fogIntegers = pc.fogI;
        const float* depthValues = pc.depthParams;
        const float* firstRange = pc.fogRange[0];
        const int32_t (*konstRows)[4] = pc.konst;
        const int32_t* alphaRefs = pc.alphaRef;
        const int32_t* colourOne = pc.colors[1];
        const int32_t* zWeights = pc.zBias[0];
        const uint32_t alphaCompare = BP(0xF3), zTextureBias = BP(0xF4), zTextureMode = BP(0xF5);
        const uint32_t pixelEngineControl = BP(0x43);
        CaptureLog(std::format(
            "ps consts: fog f {} {} {} {} i {} {} {} {}, depth {} {}, range0 {} {} {} {}, konst {} {} {} {} / {} {} {} {} /"
            " {} {} {} {} / {} {} {} {}, alpha refs {} {} {} (cmp {:06x}), color1 {} {} {} {}, ztex {:06x} {:06x} pe {:06x},"
            " z weights {} {} {} {}",
            fogFloats[0], fogFloats[1], fogFloats[2], fogFloats[3], fogIntegers[0], fogIntegers[1], fogIntegers[2],
            fogIntegers[3], depthValues[0], depthValues[1], firstRange[0], firstRange[1], firstRange[2], firstRange[3],
            konstRows[0][0], konstRows[0][1], konstRows[0][2], konstRows[0][3], konstRows[1][0], konstRows[1][1],
            konstRows[1][2], konstRows[1][3], konstRows[2][0], konstRows[2][1], konstRows[2][2], konstRows[2][3],
            konstRows[3][0], konstRows[3][1], konstRows[3][2], konstRows[3][3], alphaRefs[0], alphaRefs[1], alphaRefs[2],
            alphaCompare, colourOne[0], colourOne[1], colourOne[2], colourOne[3], zTextureBias, zTextureMode,
            pixelEngineControl, zWeights[0], zWeights[1], zWeights[2], zWeights[3]));
    }
    // the shaders chosen above, and always a triangle list (lines and points were made into quads)
    draw.vs = vs;
    draw.ps = ps;
    draw.topology = GfxTopology::Triangles;
    draw.blend = BuildBlend();
    draw.depth = BuildDepth();
    draw.clipDistances = g_gxClipDistance ? 1 : 0;
    if (s_depthInViewport)
    {
        const float farZ = XFFloat(0x1000 + XF_VIEWPORT + 5), zRange = XFFloat(0x1000 + XF_VIEWPORT + 2);
        draw.depth.clip = 1;
        draw.depthMin = (farZ - zRange) / 16777216.0f;
        draw.depthMax = farZ / 16777216.0f;
    }
    draw.cull = triangles && !g_dbgNoCull ? ToCull(cullMode) : GfxCull::None;

    // its pipeline not made yet (skip drawing / hybrid, specialized shaders only)
    if (!uber && (g_shaderMode == 1 || g_shaderMode == 2) && !Gfx_PipelineReady(PipelineDescOf(draw, VertexMaskOf(vk.components))))
    {
        if (g_shaderMode == 1) return;
        GfxShader* uvs = s_uberVS.load(std::memory_order_acquire);
        GfxShader* ups = s_uberPS.load(std::memory_order_acquire);
        if (uvs && ups)
        {
            GfxDraw u = draw;
            u.vs = uvs;
            u.ps = ups;
            if (Gfx_PipelineReady(PipelineDescOf(u, GfxVtx_All), GfxReady::Later))
            {
                draw = u;
                uber = true;   // (standing in: the pipeline is still remembered below)
                gxstats::Count(GxCount::UberDraws);
            }
            else
            {
                // left out for the few frames the driver needs, instead of the game stopping
                gxstats::Count(GxCount::SkippedDraws);
                RememberPipeline(vk, pk, draw);
                return;
            }
        }
        // (no ubershaders yet: drawn with its own, the backend waiting for its pipeline)
    }

    const uint32_t mask = uber ? GfxVtx_All : VertexMaskOf(vk.components);
    draw.vertexMask = mask;
    draw.uintTarget = !uber && (pk.flags & PSF_UINT_OUT) ? 1 : 0;

    // per-pixel lighting's constants
    memcpy(pc.lightChan, vk.chan, sizeof(pc.lightChan));
    memcpy(pc.lightMat, vc.materials, sizeof(pc.lightMat));
    pc.lightMisc[0] = vk.numColorChans;
    pc.lightMisc[1] = pc.lightMisc[2] = pc.lightMisc[3] = 0;

    // constant buffers (the ubershaders' carry the state after the usual constants)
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
    else
    {
        draw.vsConstants = &vc;
        draw.vsConstantsSize = sizeof(vc);
        draw.psConstants = &pc;
        draw.psConstantsSize = sizeof(pc);
    }
    VSConstants& vcInUse = uber ? uvc.base : vc;

    SetEFBTarget();
    if (capturing)
    {
        const float rect[4] = { left, top, width, height };
        CaptureDraw(vk, pk, draw, vc, used, texW, texH, rect, uber);
    }

    // submitted
    {
        GxTimer t(GxStep::Submit);
        uint32_t stride = 0;
        const uint8_t* verts = PackVertices(mask, stride);
        const uint32_t vertexBytes = (uint32_t)s_verts.size() * stride;
        const uint32_t indexCount = (uint32_t)s_indices.size();
        gxstats::Count(GxCount::Batches);
        gxstats::Count(GxCount::VertexBytes, vertexBytes);
        gxstats::Count(GxCount::IndexBytes, (uint64_t)indexCount * 4);
        if (s_otherEFB.color)
        {
            // stereoscopic 3D: each eye's EFB with its offset, the right eye with its own EFB copies
            const bool perspective = g_gx.xfregs[XF_PROJECTION + 6] == 0;
            GfxTexture* leftTex[8];
            memcpy(leftTex, draw.textures, sizeof(leftTex));
            ForEachEye([&](int eye) {
                StereoParams(eye, perspective, vcInUse.pixelOffset[2], vcInUse.pixelOffset[3]);
                for (int m = 0; m < 8; m++)
                    draw.textures[m] = eye == 1 && (used & (1u << m)) && s_texRight[m] ? s_texRight[m] : leftTex[m];
                SetEFBTarget();
                DrawingIntoEFB();
                draw.query = eye == 0 ? PerfQueryForDraw() : nullptr;
                Gfx_DrawIndexed(draw, verts, vertexBytes, stride, s_indices.data(), indexCount);
                draw.query = nullptr;
            });
            memcpy(draw.textures, leftTex, sizeof(leftTex));
            SetEFBTarget();
        }
        else
        {
            DrawingIntoEFB();
            draw.query = PerfQueryForDraw();
            Gfx_DrawIndexed(draw, verts, vertexBytes, stride, s_indices.data(), indexCount);
            draw.query = nullptr;
        }
    }
    if (!uberOutright) RememberPipeline(vk, pk, draw);
    s_drawCount++;
    OnBatchDrawn();
    if (capturing)
    {
        CaptureAfterDraw();
        s_capturedDraws++;
    }
}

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
    // the primitive's own vertices are copied out and dropped from the batch: their quads replace them
    const auto firstVertex = s_verts.begin() + base;
    std::vector<BatchVertex> src(firstVertex, firstVertex + count);
    s_verts.resize(base);
    // the draw's vertex constants, for placing the ends on screen: their projection and viewport
    // size are what is used (the flips are not needed here)
    float unusedFlipX = 1.0f, unusedFlipY = 1.0f;
    VSConstants vc;
    FillVSConstants(vc, &unusedFlipX, &unusedFlipY);
    // a vertex's x and y after the perspective divide
    auto ndc = [&vc](const HostVertex& vertex, float out[2]) {
        float clip[4];
        ToClipSpace(vertex, vc, clip);
        out[0] = clip[0] / clip[3];
        out[1] = clip[1] / clip[3];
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

// the batch kind a GX primitive is drawn as
static BatchKind KindOfPrimitive(int gxPrim)
{
    switch (gxPrim)
    {
    case 5:   // lines
    case 6:   // line strip
        return BatchKind::Lines;
    case 7:   // points
        return BatchKind::Points;
    default:   // quads, triangles, strips, fans
        return BatchKind::Triangles;
    }
}

// whether the open batch must be drawn before this draw
static bool DrawEndsBatch(BatchKind drawKind, uint32_t drawComponents)
{
    if (s_indices.empty()) return false;
    const bool sameKind = drawKind == s_batchKind;
    const bool sameComponents = drawComponents == s_batchVertexFields;
    return !(sameKind && sameComponents);
}

void Render_Draw(int primitive, int vat, uint32_t vertexCount, const uint8_t* vertexData, const VertexLayout& vertexLayout)
{
    // (primitive the GX primitive, vat the vertex format (not needed: the layout is decoded), vertexCount the
    // vertex count, vertexData the vertices as the game wrote them, vertexLayout their layout)
    const int prim = primitive;
    (void)vat;
    uint32_t count = vertexCount;
    const VertexLayout& layout = vertexLayout;
    if (!s_ready) return;
    ApplyEfbPokes();   // (what the CPU poked lies under what is drawn now)
    GxTimer timer(GxStep::Indices);
    gxstats::Count(GxCount::Draws);
    gxstats::Count(GxCount::Vertices, count);

    // the batch takes one kind of primitive and one vertex format at a time
    const BatchKind kind = KindOfPrimitive(prim);
    const uint32_t components = VertexLoader_Components(layout);
    if (DrawEndsBatch(kind, components)) Flush();
    s_batchVertexFields = components;
    s_batchKind = kind;

    // the vertices, decoded at the batch's end
    const uint32_t base = (uint32_t)s_verts.size();
    s_verts.resize((size_t)base + count);
    {
        GxTimer t(GxStep::Decode);
        VertexLoader_Decode(layout, vertexData, count, s_verts.data() + base, s_skip);
    }
    // vertices the hardware drops (position index all ones) taken out; the primitive is made of
    // the rest (Dolphin's SkipVertex)
    if (!s_skip.empty())
    {
        uint32_t kept = 0;
        for (uint32_t i = 0; i < count; i++)
            if (!s_skip[i])
            {
                if (kept != i) s_verts[base + kept] = s_verts[base + i];
                kept++;
            }
        count = kept;
        s_verts.resize((size_t)base + count);
    }
    // the last normal, tangent and binormal, for later vertices without them
    if (count)
    {
        const BatchVertex& last = s_verts[base + count - 1];
        if (components & VC_NRM) memcpy(s_cachedNormal, last.nrm, sizeof(s_cachedNormal));
        if (components & VC_NBT)
        {
            memcpy(s_cachedTangent, last.tan, sizeof(s_cachedTangent));
            memcpy(s_cachedBinormal, last.bin, sizeof(s_cachedBinormal));
        }
    }

    // lines and points: quads of their own
    if (kind != BatchKind::Triangles)
    {
        ExpandLinesPoints(prim, base, count);
        if (s_verts.size() > 60000) Flush();
        return;
    }

    // the primitive as a triangle list (as Dolphin's IndexGenerator does): three batch indices
    // per triangle, relative to base
    auto appendTriangle = [base](uint32_t first, uint32_t second, uint32_t third) {
        const uint32_t corners[3] = { base + first, base + second, base + third };
        s_indices.insert(s_indices.end(), corners, corners + 3);
    };
    if (prim == 0 || prim == 1)   // quads: two triangles around each quad's first corner
    {
        for (uint32_t quadStart = 0; quadStart + 3 < count; quadStart += 4)
        {
            appendTriangle(quadStart, quadStart + 1, quadStart + 2);
            appendTriangle(quadStart, quadStart + 2, quadStart + 3);
        }
    }
    else if (prim == 2)   // separate triangles
    {
        for (uint32_t triangleStart = 0; triangleStart + 2 < count; triangleStart += 3)
            appendTriangle(triangleStart, triangleStart + 1, triangleStart + 2);
    }
    else if (prim == 3)   // strip: odd triangles get their first two corners swapped, one winding for culling
    {
        for (uint32_t stripIndex = 0; stripIndex + 2 < count; stripIndex++)
        {
            const uint32_t odd = stripIndex & 1;
            appendTriangle(stripIndex + odd, stripIndex + 1 - odd, stripIndex + 2);
        }
    }
    else if (prim == 4)   // fan: every triangle shares vertex 0
    {
        for (uint32_t spoke = 1; spoke + 1 < count; spoke++) appendTriangle(0, spoke, spoke + 1);
    }
    // a big batch is drawn now rather than grown further
    if (s_verts.size() > 60000) Flush();
}

// Draws whatever the batch holds now (for callers outside this file)
void Render_Flush()
{
    Flush();
}

// XF memory written: the shaders' copy is marked for upload when the words land in one of the
// two parts they read (0x000-0x0FF, 0x400-0x67F; the packed copy is gfx.h's kXfPackedWords)
void Render_OnXF(uint32_t firstAddress, uint32_t wordCount)
{
    if (wordCount == 0) return;
    const uint32_t endAddress = firstAddress + wordCount;
    const bool reachesLowBlock = firstAddress < 0x100;
    const bool reachesHighBlock = firstAddress < 0x680 && endAddress > 0x400;
    if (reachesLowBlock || reachesHighBlock) s_xfDirty = true;
}

// A CP register written: the matrix index registers (0x30-0x4F) change what the batch's
// vertices were loaded with, so the batch is drawn first (a vertex format is decoded per draw)
void Render_OnCP(uint32_t reg)
{
    if (reg >= 0x30 && reg <= 0x4F) Flush();
}

static void DoEFBCopy();
static void RefreshPeeks();

static void ReinterpretEFB(uint32_t pixelFormat);

// A BP register written (every one but the mask register), with its old and new value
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
    if (reg == 0x52)   // EFB copy (and clear)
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
        uint32_t guestMemoryAddress = GxRamAddr(BP(0x60));
        uint32_t even = BP(0x61) * 32, odd = BP(0x62) * 32;
        uint32_t count = newValue & 0x7FFF, type = (newValue >> 15) & 3;
        if (type != 3)
        {
            if (even < sizeof(s_tmem))
            {
                uint32_t n = std::min<uint32_t>(count * 32, (uint32_t)sizeof(s_tmem) - even);
                if (PhysRangeOk(guestMemoryAddress, n)) memcpy(s_tmem + even, PhysPtr(guestMemoryAddress), n);
            }
        }
        else
            for (uint32_t i = 0; i < count && even + 32 <= sizeof(s_tmem) && odd + 32 <= sizeof(s_tmem); i++)
            {
                if (!PhysRangeOk(guestMemoryAddress + i * 64, 64)) break;
                memcpy(s_tmem + even, PhysPtr(guestMemoryAddress + i * 64), 32);
                memcpy(s_tmem + odd, PhysPtr(guestMemoryAddress + i * 64 + 32), 32);
                even += 32;
                odd += 32;
            }
        tmem::InvalidateAll();   // (as Dolphin's BPMEM_PRELOAD_MODE)
        return;
    }
    if (reg == 0x65)
    {
        // TLUT load (Dolphin's BPMEM_LOADTLUT1): from RAM (BP 0x64) to TMEM at bits 0-9 x 512,
        // bits 10-20 x 32 bytes
        const uint32_t guestMemoryAddress = GxRamAddr(BP(0x64));
        const uint32_t textureMemoryOffset = (newValue & 0x3FF) * 512;
        const uint32_t bytes = ((newValue >> 10) & 0x7FF) * 32;
        if (textureMemoryOffset + bytes <= sizeof(s_tmem) && PhysRangeOk(guestMemoryAddress, bytes)) memcpy(s_tmem + textureMemoryOffset, PhysPtr(guestMemoryAddress), bytes);
        tmem::InvalidateAll();   // (as Dolphin's BPMEM_LOADTLUT1)
        return;
    }
    // TEV colour registers 0xE0-0xE7 (Dolphin's BPMEM_TEV_COLOR_RA / _BG) with bit 23 set: the
    // value lands in a konst colour instead, so the register's stored word is restored first.
    // This is the handler's last case, so every other write (bit 23 clear included) simply
    // falls out of the function here.
    const bool tevColourRegister = reg >= 0xE0 && reg <= 0xE7;
    const bool konstWrite = tevColourRegister && ((newValue >> 23) & 1) != 0;
    if (konstWrite)
    {
        g_gx.bp[reg] = oldValue;
        // even register: red (low) and alpha (high); odd register: blue (low) and green (high)
        const bool isBlueGreen = (reg & 1) != 0;
        const int lowSlot = isBlueGreen ? 2 : 0, highSlot = isBlueGreen ? 1 : 3;
        int32_t* konstRow = g_tevKonst[(reg - 0xE0) / 2];
        konstRow[highSlot] = (int32_t)((newValue >> 12) & 0xFF);
        konstRow[lowSlot] = (int32_t)(newValue & 0xFF);
    }
}

// ------------------------------------------------------------------ utility quad constants
// The utility shaders' constant buffer (kQuadHLSL's QuadConstants, the same layout)
struct UtilCB
{
    float rect[4];       // the quad in clip space: left, top, right, bottom
    float uv[4];         // its texture coordinates
    float color[4];      // a clear's colour
    float params[4];     // x clear depth, y EFB scale, zw one native pixel in uv
    int32_t iparams[4];  // copy format, YUV, depth source, half size
    uint32_t filt[4];    // copy filter weights (above, this row, below) and "the EFB has alpha"
    float copyp[4];      // the rows the filter may read, one row, 1/gamma
};
static_assert(sizeof(UtilCB) == 112);

// The utility quad (clears, EFB copies) with these constants, color writes and depth
// writes; srcs: the textures it samples (t0, t1) with a linear sampler
static void DrawQuad(GfxShader* ps, const UtilCB& cb, uint8_t writeMask, bool depthWrite, GfxTexture* src0 = nullptr,
                     GfxTexture* src1 = nullptr)
{
    GfxDraw d;
    d.vs = s_fullScreenVertexShader;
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
    if (s_efbSamples == 1) return s_frameBufferDepthTarget;
    if (s_efbDepthStale)
    {
        const bool wasEFB = s_targetIsEFB;   // (put back below)
        UtilCB cb{};
        cb.rect[0] = -1.0f;
        cb.rect[1] = 1.0f;
        cb.rect[2] = 1.0f;
        cb.rect[3] = -1.0f;
        SetTarget(s_efbDepthResolved, nullptr);
        Gfx_SetViewport(0, 0, (float)s_efbDepthResolved->w, (float)s_efbDepthResolved->h);
        Gfx_SetScissor(0, 0, (int)s_efbDepthResolved->w, (int)s_efbDepthResolved->h);
        DrawQuad(s_resolveDepthPS, cb, GfxWrite_All, false, s_frameBufferDepthTarget, nullptr);
        s_efbDepthStale = false;
        if (wasEFB) SetEFBTarget();   // (the caller's target back; its viewport and scissor are set per draw)
    }
    return s_efbDepthResolved;
}
// The same textures as they are (resolved already by the caller when it reads them): what the
// copy shader binds as t0 / t1, single-sampled whichever of them it reads
static GfxTexture* EFBColorTex() { return s_efbSamples > 1 ? s_efbColorResolved : s_efbColor; }
static GfxTexture* EFBDepthTex() { return s_efbSamples > 1 ? s_efbDepthResolved : s_frameBufferDepthTarget; }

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
    else return;   // (no bits move: nothing to do)
    UtilCB cb{};
    cb.rect[0] = -1.0f;
    cb.rect[1] = 1.0f;
    cb.rect[2] = 1.0f;
    cb.rect[3] = -1.0f;
    cb.iparams[0] = type;
    // (stereoscopic 3D: each eye's EFB)
    ForEachEye([&](int) {
        SetTarget(nullptr, nullptr);
        Gfx_CopyTexture(s_frameBufferColorSnapshot, 0, 0, s_efbColor, 0, 0, s_efbColor->w, s_efbColor->h);
        SetEFBTarget();
        Gfx_SetViewport(0, 0, (float)EFB_W * s_scale, (float)EFB_H * s_scale);
        Gfx_SetScissor(0, 0, EFB_W * s_scale, EFB_H * s_scale);
        // (anti-aliasing: once per sample, from the multisampled snapshot)
        if (s_efbSamples > 1) DrawQuad(s_reinterpMSPS, cb, GfxWrite_All, false, s_frameBufferColorSnapshot, nullptr);
        else DrawQuad(s_reinterpPS, cb, GfxWrite_All, false, s_frameBufferColorSnapshot, s_frameBufferDepthSnapshot);
    });
    SetEFBTarget();
}

// An EFB copy's clear of the rectangle x0..x1, y0..y1 (native pixels): the colour, alpha and
// depth the blend and z modes let it write, with the clear registers' values
static void ClearEFB(int x0, int y0, int x1, int y1)
{
    const uint32_t pixelFormat = PixelFormat();
    // what the clear may write: colour and alpha by the blend mode (alpha only where the format
    // keeps it), depth by the z mode
    const bool colourWrite = (BP(0x41) >> 3) & 1;
    const bool alphaWrite = ((BP(0x41) >> 4) & 1) && pixelFormat == 1;
    const bool writesDepth = (BP(0x40) >> 4) & 1;
    // the clear values (ARGB from two 16-bit halves: BP 0x4F alpha and red, 0x50 green and blue;
    // 24-bit depth), cut to the EFB format's precision, as Dolphin's ClearScreen does, since the
    // EFB can only hold what its format keeps: RGBA6 6 bits per channel, RGB565 5/6/5 bits with
    // a 16-bit depth
    uint32_t clearColour = ((BP(0x4F) & 0xFFFFu) << 16) | (BP(0x50) & 0xFFFFu);
    uint32_t clearDepth = BP(0x51) & 0xFFFFFFu;
    if (pixelFormat == 1)   // RGBA6
    {
        clearColour &= 0xFCFCFCFCu;
        clearColour |= (clearColour >> 6) & 0x03030303u;
    }
    else if (pixelFormat == 2)   // RGB565
    {
        clearColour &= 0x00F8FCF8u;
        clearColour |= (clearColour >> 5) & 0x00070007u;
        clearColour |= (clearColour >> 6) & 0x00000300u;
        clearDepth = (clearDepth & 0xFFFF00u) | (clearDepth >> 16);
    }
    UtilCB cb{};
    for (int channel = 0; channel < 3; channel++)
        cb.color[channel] = (float)((clearColour >> (16 - 8 * channel)) & 0xFF) / 255.0f;
    cb.color[3] = pixelFormat == 1 ? (float)(clearColour >> 24) / 255.0f : 1.0f;   // (opaque without alpha)
    cb.params[0] = (float)clearDepth / 16777216.0f;
    const float fullScreen[4] = { -1.0f, 1.0f, 1.0f, -1.0f };
    memcpy(cb.rect, fullScreen, sizeof(cb.rect));
    // formats without alpha get alpha written along with the colour, so it stays at 1
    uint8_t mask = 0;
    if (colourWrite) mask |= GfxWrite_RGB;
    if (alphaWrite || (colourWrite && pixelFormat != 1)) mask |= GfxWrite_A;
    // (stereoscopic 3D: each eye's EFB)
    ForEachEye([&](int) {
        SetEFBTarget();
        Gfx_SetViewport(0, 0, (float)EFB_W * s_scale, (float)EFB_H * s_scale);
        Gfx_SetScissor(x0 * s_scale, y0 * s_scale, x1 * s_scale, y1 * s_scale);
        DrawQuad(s_fillClearPixelShader, cb, mask, writesDepth);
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

static GfxTexture* s_displayedPictureTexture = nullptr;
static GfxTexture* s_xfbTexR = nullptr;   // stereoscopic 3D: the right eye's
static GfxTexture* StereoPresent(GfxTexture* left, GfxTexture* right);
static GfxTexture* GbaOverlay(GfxTexture* shown);
int g_screenshotEvery = 0;       // --shots: frames between automatic screenshots (0: none)
uint32_t g_screenshotStart = 0;  // --shots-start: the first frame that may be one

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

// A texture as a 24-bit BMP at half its size (pixel (x, y) is the texture's (2x, 2y), no
// filtering: tools/regress.py's baselines depend on it). Rows bottom-up, B G R, each padded to
// 4 bytes. Nothing when the texture can't be read or the file can't be made.
static void SaveTextureBMP(GfxTexture* tex, const std::filesystem::path& path)
{
    if (!tex) return;
    std::vector<uint8_t> data;
    uint32_t pitch = 0;
    if (!Gfx_ReadTexture(tex, data, pitch)) return;
    FILE* f = OpenPictureFile(path);
    if (!f) return;
    const uint32_t w = tex->w / 2, h = tex->h / 2;
    const uint32_t row = (w * 3 + 3) & ~3u;   // (rows padded to whole 4-byte words)
    std::vector<uint8_t> file(54 + (size_t)row * h, 0);
    PutBmpHeaders(file.data(), w, h, 24, row * h);
    for (uint32_t y = 0; y < h; y++)
    {
        uint8_t* dst = file.data() + 54 + (size_t)(h - 1 - y) * row;   // (the bottom row first)
        const uint8_t* src = data.data() + (size_t)(2 * y) * pitch;
        // each output pixel from every second texel of the row; the RGBA bytes stored reversed as B G R
        for (uint32_t column = 0; column < w; column++)
        {
            const uint8_t* texel = src + (size_t)column * 2 * 4;
            uint8_t* pixel = dst + (size_t)column * 3;
            for (int channel = 0; channel < 3; channel++) pixel[channel] = texel[2 - channel];
        }
    }
    fwrite(file.data(), 1, file.size(), f);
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

// A frame to the screen (a display copy shown at once, or the frame the VI shows)
static void ShowFrame(GfxTexture* left, GfxTexture* right)
{
    // post-processing and stereo first, then the GBA screens over it
    s_shownTex = GbaOverlay(StereoPresent(left, right));
    Gfx_Present(s_shownTex, 0, 0, 1, 1, s_scale);
    g_framesPresented++;
    CountShown();
    FreeLook_Update();
    // --shots: every n-th frame as shot_NNNN.bmp (the FIFO suites' pictures)
    if (g_screenshotEvery > 0 && g_framesPresented >= g_screenshotStart && g_framesPresented % (uint32_t)g_screenshotEvery == 0)
    {
        char path[32];
        snprintf(path, sizeof(path), "shot_%04u.bmp", g_framesPresented / (uint32_t)g_screenshotEvery);
        SaveTextureBMP(s_shownTex, path);
    }
    Tas_OnPresent([](const std::filesystem::path& path) { SaveTextureBMP(s_shownTex, path); });   // (the TAS shot lines)
    ScreenshotIfAsked(s_shownTex);
    HubLink_OnFrame();
    ApplyLiveSettings();
    // a statistics line in the log every 300 frames shown
    if (g_framesPresented % 300 == 0)
    {
        const size_t vertexShaders = s_vsCache.size(), pixelShaders = s_psCache.size();
        LOG_INFO("renderer: frame {} | shader cache {} (vertex {}, pixel {}) | texture cache {}", g_framesPresented,
                 vertexShaders + pixelShaders, vertexShaders, pixelShaders, s_texCache.size());
    }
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
// The newest display copy (where in RAM, bytes per line, native width and lines), for FIFO
// playback, where no VI runs to say which XFB is shown: Render_FifoPlayField
struct DisplayCopyPlace
{
    uint32_t addr = 0, stride = 0, w = 0, lines = 0;
};
static DisplayCopyPlace s_lastDisplayCopy;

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

// FIFO playback (gx/fifo_record.cpp), once per played frame: a game whose display copies the
// VI shows (Render_PresentsAtVI: Paper Mario: The Thousand-Year Door and the other games
// Dolphin runs with "Immediate XFB" off) keeps its copies until a VI field shows their XFB,
// but no VI runs in playback, so nothing was ever shown (0 frames, no shots). As Dolphin's
// FIFO player (VideoCommon/BPStructs.cpp: with immediate XFB off, each display copy calls
// VideoInterfaceManager::FakeVIUpdate, which points the VI at that copy's address with its
// width, stride and lines): the frame shows the XFB the newest display copy went to, with
// that copy's size, put together from the copies in it as a real field would be.
void Render_FifoPlayField()
{
    if (!Render_PresentsAtVI() || !s_lastDisplayCopy.addr) return;
    const DisplayCopyPlace& c = s_lastDisplayCopy;
    Render_PresentVIXFB(c.addr, c.w, c.stride, c.lines, std::max<uint32_t>(c.lines, 480));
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
    XfbYuyvToRgba(p, w, h, rgba.data());   // (xfb_yuyv.h: BT.601 studio range; an odd width is bounded there)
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
    Tas_OnPresent([](const std::filesystem::path& path) { SaveTextureBMP(s_shownTex, path); });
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
        const uint32_t bytesPerPictureRow = pc.tw * 2;
        const uint64_t bytes = (uint64_t)(pc.th - 1) * pc.stride + bytesPerPictureRow;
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
        uint32_t rows = (pc.th + bh - 1) / bh, bytesPerPictureRow = GXTex_Size(texFmt, pc.tw, bh);
        uint64_t bytes = (uint64_t)(rows - 1) * pc.stride + bytesPerPictureRow;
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
    DrawQuad(s_textureCopyPixelShader, cb, GfxWrite_All, false, EFBColorTex(), EFBDepthTex());   // (the EFB itself, as DoEFBCopy's)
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
    // seven 6-bit weights, four packed in BP 0x53 and three in BP 0x54, summed per source row
    uint32_t weights[7];
    for (uint32_t weightIndex = 0; weightIndex < 7; weightIndex++)
    {
        const uint32_t filterWord = BP(weightIndex < 4 ? 0x53 : 0x54);
        weights[weightIndex] = (filterWord >> (6 * (weightIndex % 4))) & 0x3F;
    }
    uint32_t above = weights[0] + weights[1];
    uint32_t middle = weights[2] + weights[3] + weights[4];
    uint32_t below = weights[5] + weights[6];
    if (!forRam)
    {
        // kept on the GPU: no blur, the whole sum on the copy's own row
        middle += above + below;
        above = below = 0;
    }
    const uint32_t rowSums[3] = { above, middle, below };
    memcpy(cb.filt, rowSums, sizeof(rowSums));
    cb.filt[3] = PixelFormat() == 1 ? 1u : 0u;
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

// ------------------------------------------------------------------ EFB copies
// BP 0x52 (Dolphin's BPStructs BPMEM_TRIGGER_EFB_COPY, TextureCacheBase::CopyRenderTargetToTexture):
// a display copy (to the XFB, shown) or a copy to a texture, and the clear that may go with it
static void DoEFBCopy()
{
    // test aid (RECOMP_TEST_EFB_POKE set to anything): before a display copy, a 64 x 64 magenta
    // block is poked into the EFB at native (32, 32), the way a game's CPU would poke it. It
    // exists because no game in the test hub pokes the EFB, so this is the only way to see that
    // pokes reach the screen: the square must show. The poke is the locked one because this
    // runs on the GX thread, not through the game thread's staging.
    static const bool pokeSquareTest = std::getenv("RECOMP_TEST_EFB_POKE") != nullptr;
    if (pokeSquareTest && ((BP(0x52) >> 14) & 1))
        for (uint32_t row = 32; row < 96; row++)
            for (uint32_t column = 32; column < 96; column++)
                EfbPokeLocked(0xC8000000u | (row << 12) | (column << 2), 0xFFFF00FFu);
    ApplyEfbPokes();   // (a copy reads what the CPU poked: Avatar's videos)
    GxTimer copyTimer(GxStep::EfbCopy);
    gxstats::Count(GxCount::EfbCopies);
    const uint32_t ctl = BP(0x52);                       // copy control
    const uint32_t srcReg = BP(0x49), sizeReg = BP(0x4A);
    int sx = (int)(srcReg & 0x3FF), sy = (int)((srcReg >> 10) & 0x3FF);
    int sw = (int)(sizeReg & 0x3FF) + 1, sh = (int)((sizeReg >> 10) & 0x3FF) + 1;
    const bool toXFB = (ctl >> 14) & 1;                  // display copy
    const bool clear = (ctl >> 11) & 1;
    const bool half = (ctl >> 9) & 1;                    // half size (2x2 box)
    const uint32_t destAddr = GxRamAddr(BP(0x4B));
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

    // under --capture, one line describing this copy and the registers it depends on
    if (Capturing())
        CaptureLog(std::format("copy from the frame buffer: source {}x{} at {},{}; target {:08x}; display {}; clear {};"
                               " pixel format {}; control {:06x}; blend {:06x}; depth mode {:06x}; clear colour {:04x}{:04x};"
                               " clear depth {:06x}",
                               sw, sh, sx, sy, destAddr, toXFB, clear, PixelFormat(), ctl, BP(0x41), BP(0x40),
                               BP(0x4F) & 0xFFFFu, BP(0x50) & 0xFFFFu, BP(0x51) & 0xFFFFFFu));
    // the copy shader samples the source rectangle given as fractions of the EFB: an integer
    // edge position (start, or start plus size) over the EFB's width or height
    auto efbFraction = [](auto edgePosition, auto efbExtent) { return (float)edgePosition / efbExtent; };
    const float u1 = efbFraction(sx + sw, EFB_W), u0 = efbFraction(sx, EFB_W);
    const float v1 = efbFraction(sy + sh, EFB_H), v0 = efbFraction(sy, EFB_H);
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
        // shown at once (s_displayedPictureTexture), or kept by its address until the VI shows that XFB
        // (Render_PresentsAtVI: XfbCopySlot)
        const bool atVI = Render_PresentsAtVI();
        if (atVI) s_lastDisplayCopy = { destAddr, (uint32_t)(BP(0x4D) & 0x3FF) * 32, (uint32_t)sw, lines };   // (FIFO playback: Render_FifoPlayField)
        GfxTexture*& xfb = atVI ? XfbCopySlot(destAddr, (BP(0x4D) & 0x3FF) * 32, sw, lines) : s_displayedPictureTexture;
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
        DrawQuad(s_textureCopyPixelShader, xcb, GfxWrite_All, false, EFBColorTex(), EFBDepthTex());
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
            DrawQuad(s_textureCopyPixelShader, xcb, GfxWrite_All, false, EFBColorTex(), EFBDepthTex());
            SelectEye(0);
        }
        RefreshPeeks();   // (the frame's end: peeks get it before the clear)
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
        if (!atVI && !capped) ShowFrame(s_displayedPictureTexture, s_otherEFB.color ? s_xfbTexR : nullptr);
        // one more frame: spare pooled textures tidied, and every 300 frames the texture cache and
        // the GPU-side copies lose whatever no draw touched in the last 600
        s_frame++;
        PoolCleanup();
        if (s_frame % 300 == 0)
        {
            auto staleReleased = [](auto& cacheItem) {
                if (s_frame - cacheItem.second.lastUsed <= 600) return false;
                ReleaseTex(cacheItem.second);
                return true;
            };
            std::erase_if(s_texCache, staleReleased);
            std::erase_if(s_efbCopies, staleReleased);
        }
    }
    else if (copies)
    {
        // copy to texture: the format is control bits 3-6 with its lowest bit moved to the top
        const uint32_t fmt = ((ctl >> 4) & 7) | (((ctl >> 3) & 1) << 3);
        const bool intensity = (ctl >> 15) & 1;
        const bool depthSrc = PixelFormat() == 3;   // Z24: the depth is copied
        const uint32_t tw = half ? (uint32_t)std::max(1, sw / 2) : (uint32_t)sw;
        const uint32_t th = half ? (uint32_t)std::max(1, sh / 2) : (uint32_t)sh;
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
            // the copy shader's constants: full-target quad, the source rectangle as uv, one EFB
            // pixel's uv step, and the copy's format, intensity, depth and half-size switches. The
            // intensity switch turns on the YUV conversion only for an intensity format with
            // automatic conversion (copy control bit 16), as Dolphin decides it
            // (is_intensity_format = intensity_fmt && auto_conv)
            UtilCB cb{};
            const float wholeTarget[4] = { -1.0f, 1.0f, 1.0f, -1.0f };
            const float sourceRect[4] = { u0, v0, u1, v1 };
            memcpy(cb.rect, wholeTarget, sizeof(cb.rect));
            memcpy(cb.uv, sourceRect, sizeof(cb.uv));
            cb.params[2] = 1.0f / EFB_W;
            cb.params[3] = 1.0f / EFB_H;
            const int32_t copyKind[4] = { (int32_t)fmt, (intensity && ((ctl >> 16) & 1)) ? 1 : 0, depthSrc ? 1 : 0,
                                          half ? 1 : 0 };
            memcpy(cb.iparams, copyKind, sizeof(cb.iparams));
            // into RAM as well when asked, with the filter a RAM copy gets (EFBCopyToRam queues
            // the work)
            if (g_videoConfig.efbCopiesToRam)
            {
                UtilCB ramConstants = cb;
                SetCopyParams(ramConstants, ctl, sy, sh, true);
                EFBCopyToRam(destAddr, ramConstants, fmt, tw, th);
            }
            SetCopyParams(cb, ctl, sy, sh, false);
            // the GPU-side copy for this address (made on first use, a render target taken from
            // the pool); an existing render target of exactly this copy's size is reused,
            // anything else is dropped and built anew
            TexEntry& e = s_efbCopies[destAddr];
            const bool targetFits = e.tex != nullptr && e.w == rw && e.h == rh;
            if (!targetFits)
            {
                ReleaseTex(e);
                CreateTexture(e, rw, rh, 1, nullptr, true);
            }
            SetTarget(e.tex, nullptr);
            Gfx_SetViewport(0, 0, (float)rw, (float)rh);
            Gfx_SetScissor(0, 0, (int)rw, (int)rh);
            DrawQuad(s_textureCopyPixelShader, cb, GfxWrite_All, false, EFBColorTex(), EFBDepthTex());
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
                DrawQuad(s_textureCopyPixelShader, cb, GfxWrite_All, false, EFBColorTex(), EFBDepthTex());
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
            // Bits per texel of the 16 copy formats, kept as 2-bit codes in one word (format n at
            // bits 2n..2n+1; code k stands for 4 << k bits). The word decodes to, format -> bits:
            //   0 -> 4, 1 -> 8, 2 -> 8, 3 -> 16, 4 -> 16, 5 -> 16, 6 -> 32, 7 -> 8,
            //   8 -> 8, 9 -> 8, 10 -> 8, 11 -> 16, 12 -> 16, 13 -> 16, 14 -> 16, 15 -> 16
            struct CopyTexelBits
            {
                uint32_t operator[](uint32_t format) const { return 4u << ((0xAA957A94u >> (2 * format)) & 3u); }
            };
            static constexpr CopyTexelBits bppTable{};
            // the RAM the copy stands for (at least one 32-byte line)
            e.ramSize = std::max<uint32_t>(32u, tw * th * bppTable[fmt & 15] / 8u);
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
                const uint32_t bytesPerPictureRow = e.ramSize / rows, stride = (BP(0x4D) & 0x3FF) * 32;
                for (uint32_t r = 0; r < rows; r++)
                {
                    const uint32_t at = destAddr + r * (stride ? stride : bytesPerPictureRow);
                    if (PhysRangeOk(at, bytesPerPictureRow)) memset(PhysPtr(at), g_videoConfig.efbClearByte, bytesPerPictureRow);
                }
            }
            e.ramHash = PhysRangeOk(destAddr, e.ramSize) ? Hash64(PhysPtr(destAddr), e.ramSize) : 0;
            e.hashedFrame = s_frame;   // (checked: RAM holds what the copy left)
            e.copySeq = ++s_copySeq;   // a texture-size view of it (PaddedCopy) needs refreshing
            e.isEfbCopy = true;
            e.lastUsed = s_frame;
            if (Capturing())
            {
                // (numbered in copy order: a game can copy to the same address twice in a frame)
                static unsigned copyNo = 0;
                char path[64];
                snprintf(path, sizeof(path), "efb_%02u_%08x_f%u.bmp", copyNo++, destAddr, fmt);
                SaveTextureBMP(e.tex, path);
            }
            e.w = rw;   // (the texture's real size)
            e.h = rh;
            e.copySX = (float)rw / (float)tw;
            e.copySY = (float)rh / (float)th;
        }
    }
    // a copy that also clears wipes the rectangle it read; either way the EFB takes the draws again
    if (clear) ClearEFB(sx, sy, sx + sw, sy + sh);
    SetEFBTarget();
}

// ------------------------------------------------------------------ EFB peeks
// The game's reads of EFB pixels are answered from a per-frame picture the GPU sends back:
// two read-back slots used in turn, so the GX thread never waits on the newest one. The reads
// are mostly occlusion tests, about 1,000 a frame in some games; when each one waited for the
// GPU, interrupts and sound ran late, which is why they now read last frame's picture.
static std::vector<uint32_t> s_readbackColors;    // one RGBA word per native pixel; empty until a picture arrived
static std::vector<uint32_t> s_readbackDepths;    // one 24-bit depth per native pixel; likewise
static std::mutex s_peekMutex;               // held while either picture is written or read
static GfxReadback* s_peekStage[2][2] = {};  // per slot: the colour and the depth read back
static bool s_peekPending[2] = {};           // a slot's read back started and not yet taken in
static int s_readbackNextSlot = 0;                   // the slot the next frame end starts
static std::atomic<int> s_peekIdle{ 1000 };  // frame ends since the game's last peek

// A slot's read backs into the snapshots, if the GPU has done them (no waiting)
static bool ReadPeekSlot(int slot)
{
    const uint8_t* color = nullptr;
    const uint8_t* depth = nullptr;
    uint32_t colorPitch = 0, depthPitch = 0;
    if (!Gfx_MapReadback(s_peekStage[slot][0], color, colorPitch)) return false;
    if (!Gfx_MapReadback(s_peekStage[slot][1], depth, depthPitch))
    {
        Gfx_UnmapReadback(s_peekStage[slot][0]);
        return false;
    }
    {
        std::lock_guard<std::mutex> lk(s_peekMutex);
        s_readbackColors.resize((size_t)EFB_W * EFB_H);
        s_readbackDepths.resize((size_t)EFB_W * EFB_H);
        // each native pixel from the middle of the pixels it covers at the internal resolution
        const uint32_t sc = (uint32_t)s_scale, mid = sc / 2;
        for (uint32_t y = 0; y < (uint32_t)EFB_H; y++)
        {
            const uint8_t* crow = color + (size_t)(y * sc + mid) * colorPitch;
            const uint8_t* drow = depth + (size_t)(y * sc + mid) * depthPitch;
            for (uint32_t x = 0; x < (uint32_t)EFB_W; x++)
            {
                const size_t at = (size_t)(x * sc + mid) * 4;
                uint32_t c;
                float d;
                memcpy(&c, crow + at, 4);
                memcpy(&d, drow + at, 4);
                double z = (double)d * 16777216.0;
                if (!(z >= 0.0)) z = 0.0;   // (NaN too)
                if (z > 16777215.0) z = 16777215.0;
                s_readbackColors[(size_t)y * EFB_W + x] = c;
                s_readbackDepths[(size_t)y * EFB_W + x] = (uint32_t)z;
            }
        }
    }
    Gfx_UnmapReadback(s_peekStage[slot][0]);
    Gfx_UnmapReadback(s_peekStage[slot][1]);
    return true;
}

static void CollectPeekSlot(int slot)
{
    if (!s_peekPending[slot]) return;
    if (!ReadPeekSlot(slot)) return;   // (still pending: tried again two frame ends later)
    s_peekPending[slot] = false;
}

// this slot's colour and depth read backs begin unless still pending
static void LaunchPeekSlot(int slot)
{
    if (s_peekPending[slot]) return;
    s_peekPending[slot] = true;
    GfxReadback* const* pair = s_peekStage[slot];
    Gfx_StartReadback(pair[0], EFBColorForReading());
    Gfx_StartReadback(pair[1], EFBDepthForReading());
}

// The end of a frame (before the display copy's clear): last frame's read back taken in if it
// is done, this frame's started. Nothing while the game doesn't peek.
static void RefreshPeeks()
{
    ApplyEfbPokes();   // (the frame's pokes are part of what peeks read)
    EfbTimingLog();
    if (s_peekIdle.fetch_add(1) > 120) return;
    if (!s_peekStage[0][0] || !s_peekStage[0][1] || !s_peekStage[1][0] || !s_peekStage[1][1])
    {
        const uint32_t w = EFB_W * (uint32_t)s_scale, h = EFB_H * (uint32_t)s_scale;
        // (the depth: the resolved float texture when multisampled, else the depth target)
        const GfxFormat depthFormat = s_efbSamples > 1 ? GfxFormat::R32F : GfxFormat::Depth32;
        for (int slot = 0; slot < 2; slot++)
        {
            if (!s_peekStage[slot][0]) s_peekStage[slot][0] = Gfx_CreateReadback(GfxFormat::RGBA8, w, h);
            if (!s_peekStage[slot][1]) s_peekStage[slot][1] = Gfx_CreateReadback(depthFormat, w, h);
        }
        if (!s_peekStage[0][0] || !s_peekStage[0][1] || !s_peekStage[1][0] || !s_peekStage[1][1]) return;
    }
    Flush();   // (the batch belongs in the snapshot)
    CollectPeekSlot(s_readbackNextSlot ^ 1);
    LaunchPeekSlot(s_readbackNextSlot);
    s_readbackNextSlot ^= 1;
}

// The CPU reads an EFB pixel (game thread; no GPU access): x in address bits 2-11, y in 12-21,
// bit 22 depth. From the last frame's snapshot.
uint32_t EFB_Read32(uint32_t effectiveAddress)
{
    const uint32_t ea = effectiveAddress;
    gxstats::Count(GxCount::EfbPeeks);
    s_peekIdle.store(0);
    const uint32_t x = (ea >> 2) & 0x3FF, y = (ea >> 12) & 0x3FF;
    if (x >= (uint32_t)EFB_W || y >= (uint32_t)EFB_H) return 0;
    const bool depth = (ea >> 22) & 1;
    std::lock_guard<std::mutex> lk(s_peekMutex);
    const size_t pixelIndex = (size_t)y * EFB_W + x;
    if (depth) return s_readbackDepths.empty() ? 0x00FFFFFFu : (s_readbackDepths[pixelIndex] & 0xFFFFFFu);
    if (s_readbackColors.empty()) return 0xFF000000u;
    // the snapshot keeps R, G, B, A from the low byte up; the game gets A R G B from the top
    const uint32_t texel = s_readbackColors[pixelIndex];
    const uint32_t alpha = PixelFormat() == 1 ? (texel >> 24) : 0xFFu;
    return (alpha << 24) | ((texel & 0xFFu) << 16) | (texel & 0xFF00u) | ((texel >> 16) & 0xFFu);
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
    const uint32_t x = (ea >> 2) & 0x3FF, y = (ea >> 12) & 0x3FF;
    if (x >= (uint32_t)EFB_W || y >= (uint32_t)EFB_H) return;   // (outside the EFB: ignored)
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
    cb.rect[0] = -1.0f;
    cb.rect[1] = 1.0f;
    cb.rect[2] = 1.0f;
    cb.rect[3] = -1.0f;
    cb.params[1] = (float)s_scale;   // (the poke shaders' native pixel)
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
    if (!right || !s_presentPixelShader) return PostProcess_Apply(left);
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
        cb.rect[0] = -1.0f;
        cb.rect[1] = 1.0f;
        cb.rect[2] = 1.0f;
        cb.rect[3] = -1.0f;
        cb.uv[2] = 1.0f;   // (the whole picture: 0,0 to 1,1)
        cb.uv[3] = 1.0f;
        if (s_stereoMode == 2) Gfx_SetViewport(0, eye * h / 2, w, h / 2);   // (top-and-bottom: left on top)
        else Gfx_SetViewport(eye * w / 2, 0, w / 2, h);
        DrawQuad(s_presentPixelShader, cb, GfxWrite_All, false, eye ? right : left, nullptr);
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
    if (!shown || !s_presentPixelShader || !GbaCores::Frames(frames)) return shown;
    if (!s_gbaOut || s_gbaOut->w != shown->w || s_gbaOut->h != shown->h)
    {
        Gfx_Release(s_gbaOut);
        s_gbaOut = Gfx_CreateTexture(shown->w, shown->h, 1, GfxFormat::RGBA8, GfxTex_RenderTarget);
        if (!s_gbaOut) return shown;
    }
    const float w = (float)shown->w, h = (float)shown->h;
    UtilCB cb{};
    cb.rect[0] = -1.0f;
    cb.rect[1] = 1.0f;
    cb.rect[2] = 1.0f;
    cb.rect[3] = -1.0f;
    cb.uv[2] = 1.0f;   // (the whole texture)
    cb.uv[3] = 1.0f;
    // (the picture first: the GBAs go over a copy of it, so the XFB itself is left alone)
    SetTarget(s_gbaOut, nullptr);
    Gfx_SetViewport(0, 0, w, h);
    Gfx_SetScissor(0, 0, (int)w, (int)h);
    DrawQuad(s_presentPixelShader, cb, GfxWrite_All, false, shown, nullptr);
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
        DrawQuad(s_presentPixelShader, cb, GfxWrite_All, false, t, nullptr);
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
    for (GfxTexture* o : { s_efbColor, s_frameBufferColorSnapshot, s_frameBufferDepthTarget, s_frameBufferDepthSnapshot, s_efbColorResolved, s_efbDepthResolved }) Gfx_Release(o);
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
