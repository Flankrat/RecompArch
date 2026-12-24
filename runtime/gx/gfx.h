// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
// The graphics API the GX renderer draws through (renderer.cpp, hires.cpp), so the same
// renderer runs on several backends, as Dolphin's VideoCommon runs on its D3D11, Vulkan and
// OpenGL backends through AbstractGfx/AbstractTexture/AbstractPipeline
// (Source/Core/VideoCommon/AbstractGfx.h, AbstractTexture.h, AbstractPipeline.h in Dolphin).
// Backends: gfx_d3d11.cpp (Windows, and Linux through dxvk-native), gfx_vulkan.cpp (Android,
// and Linux/Steam Deck without DXVK) and gfx_opengl.cpp (Linux without Vulkan).
//
// Shaders are HLSL (shadergen.cpp): D3D11 compiles them to DXBC, Vulkan and OpenGL to SPIR-V with
// vkd3d-shader. With native shaders on (RECOMP_NATIVE_SHADERS=1), the generated shaders and the
// ubershaders are GLSL on Vulkan and OpenGL instead (shader_language.h, native_shader.h). Their
// resource slots are the ones every backend binds:
//   vertex shader:  b0 constants, t0 the XF memory packed (kXfPackedWords floats, below)
//   pixel shader:   b0 constants, t0-t7 textures, s0-s7 samplers (t1 the depth copy for EFB copies)
// Everything here is called on the GPU (GX) thread, except Gfx_CompileShader and
// Gfx_CreateShader, which shader worker threads call too (and the renderer's start on the
// game thread, and Render_PresentRamXFB on the CPU thread while the GPU thread waits: see
// Gfx_ThreadDone).
#include <atomic>
#include <cstdint>
#include <string>
#include <vector>

enum class ShaderLanguage : uint8_t;   // (shader_language.h)

// ---------------------------------------------------------------- textures
enum class GfxFormat : uint8_t
{
    RGBA8,     // R, G, B, A bytes (the decoded GX textures, the EFB, copies)
    Depth32,   // 32-bit float depth target, sampled as one float (the EFB depth)
    R32F,      // one float, sampled (a copy of the EFB depth)
    BC1, BC2, BC3, BC7,   // texture pack .dds files (only where Gfx_Caps().bcTextures)
};

enum GfxTextureFlags : uint32_t
{
    GfxTex_RenderTarget = 1,   // drawn into (the EFB, EFB copies, the XFB)
    GfxTex_DepthTarget = 2,    // the EFB depth
    GfxTex_GenerateMips = 4,   // the levels below the first are made from it (texture packs)
    // (Gfx_CreateLayered only) what shaders see: a cube map (6 layers: +X, -X, +Y, -Y, +Z, -Z,
    // Direct3D's face order) or a 2D array (any layers, even 1); Dolphin's AbstractTextureType
    // Texture_CubeMap / Texture_2DArray, for graphics mods' material textures
    GfxTex_CubeMap = 8,
    GfxTex_Array = 16,
};

// A texture: counted references, freed by the backend when the last goes (a backend that
// draws ahead of the CPU frees it once the GPU is done with it).
struct GfxTexture
{
    std::atomic<int> refs{ 1 };
    uint32_t w = 0, h = 0, levels = 1;
    uint32_t layers = 1;    // > 1 or GfxTex_Array / GfxTex_CubeMap: made by Gfx_CreateLayered
    GfxFormat format = GfxFormat::RGBA8;
    uint32_t flags = 0;
    uint32_t samples = 1;   // > 1: multisampled (Gfx_CreateMultisampled)
    virtual ~GfxTexture() = default;
};
inline void Gfx_AddRef(GfxTexture* t)
{
    if (t) t->refs.fetch_add(1, std::memory_order_relaxed);
}
void Gfx_Release(GfxTexture* t);   // nullptr: nothing

// levelData: one pointer per level (nullptr: undefined contents), each level's rows packed
// (pitch = the level's width * 4 for RGBA8; whole 4x4 blocks for BC)
GfxTexture* Gfx_CreateTexture(uint32_t w, uint32_t h, uint32_t levels, GfxFormat format, uint32_t flags,
                              const void* const* levelData = nullptr);
// A texture of several layers, only sampled (no render target, no generated mips): flags
// GfxTex_CubeMap (layers 6) or GfxTex_Array. levelData: layers * levels pointers, layer by layer
// (levelData[layer * levels + level]), packed as Gfx_CreateTexture's; all of them given. A
// pixel shader samples it as a TextureCube / Texture2DArray (samplerCube / sampler2DArray in a
// graphics mod's GLSL). nullptr: the backend can't make it (logged)
GfxTexture* Gfx_CreateLayered(uint32_t w, uint32_t h, uint32_t levels, uint32_t layers, GfxFormat format, uint32_t flags,
                              const void* const* levelData);
// A multisampled render target (MSAA: the EFB, Dolphin's FramebufferManager with
// g_ActiveConfig.iMultisamples > 1): RGBA8 with GfxTex_RenderTarget or Depth32 with
// GfxTex_DepthTarget, `samples` (2, 4, 8; at most Gfx_Caps().maxSamples) per pixel. Drawn into,
// cleared, copied whole to another of the same size and samples (Gfx_CopyTexture), and read
// by pixel shaders as Texture2DMS (Load with a sample index); other reads go through a resolved
// copy (Gfx_ResolveTexture, or a shader for depth).
GfxTexture* Gfx_CreateMultisampled(uint32_t w, uint32_t h, GfxFormat format, uint32_t flags, uint32_t samples);
// A multisampled RGBA8 texture's samples averaged into dst (same size, one sample, RGBA8)
void Gfx_ResolveTexture(GfxTexture* dst, GfxTexture* src);
// replaces level 0 (rows `pitch` bytes apart)
void Gfx_UpdateTexture(GfxTexture* t, const void* data, uint32_t pitch);
// New contents for every level of a texture made with levelData (tightly packed rows, as
// Gfx_CreateTexture's): a texture made before is filled again instead of a new one made
// (renderer.cpp's texture pool). Draws recorded before it still see the old contents
void Gfx_UploadLevels(GfxTexture* t, const void* const* levelData, uint32_t levels);
// copies a w x h rectangle of src's level 0 to dst's level 0 at (dx, dy); same format
void Gfx_CopyTexture(GfxTexture* dst, uint32_t dx, uint32_t dy, GfxTexture* src, uint32_t sx, uint32_t sy, uint32_t w, uint32_t h);
void Gfx_ClearColor(GfxTexture* t, const float rgba[4]);
void Gfx_ClearDepth(GfxTexture* t, float depth);
// Reads level 0 back now (waits for the GPU): rows `pitch` bytes apart. For captures and
// screenshots, not per frame.
bool Gfx_ReadTexture(GfxTexture* t, std::vector<uint8_t>& out, uint32_t& pitch);

// An asynchronous read back (the EFB peeks, EFB copies to RAM): Start copies the texture into
// it; Map gives the data without waiting once the GPU has done that, else false (try again
// later). With wait, Map waits for the GPU instead (submitting what is recorded if it must).
struct GfxReadback {};   // (each backend's own derives from it)
GfxReadback* Gfx_CreateReadback(GfxFormat format, uint32_t w, uint32_t h);
void Gfx_StartReadback(GfxReadback* r, GfxTexture* src);
bool Gfx_MapReadback(GfxReadback* r, const uint8_t*& data, uint32_t& pitch, bool wait = false);
void Gfx_UnmapReadback(GfxReadback* r);
// frees it (waits for a copy into it the GPU hasn't finished); nullptr: nothing
void Gfx_ReleaseReadback(GfxReadback* r);
// Hands what is recorded so far to the GPU without waiting for it, so it starts on it now
// (Dolphin's command buffer kick, VertexManagerBase::OnEFBCopyToRAM): a read back waited for
// later then finds it done or nearly, instead of the GPU starting on everything at the wait.
void Gfx_Kick();

// ---------------------------------------------------------------- occlusion counts
// Counts the samples of one draw (GfxDraw::query) that pass the depth test: an occlusion
// query, for the pixel engine's performance counters (renderer.cpp PerfQuery; Dolphin's
// PerfQuery, a query around each draw). Made once and used again after its result is read.
struct GfxQuery {};   // (each backend's own derives from it)
GfxQuery* Gfx_CreateQuery();   // nullptr: this backend or GPU can't count
// The count, once the GPU has drawn that draw: false while it hasn't. With wait, it submits
// what is recorded if it must and waits for the GPU instead.
bool Gfx_QueryResult(GfxQuery* q, uint64_t& samples, bool wait);
void Gfx_ReleaseQuery(GfxQuery* q);   // nullptr: nothing

// ---------------------------------------------------------------- shaders
enum class GfxStage : uint8_t { Vertex, Pixel };
struct GfxShader;

// The shader cache's name for a compiled shader of this backend and stage (part of the file
// name, so each backend keeps its own: "vs_5_0" / "ps_5_0" for D3D11)
const char* Gfx_ShaderTag(GfxStage stage);
// HLSL (entry point `entry`), or GLSL in Gfx_Caps().nativeShaders' language (entry point main), to
// this backend's shader code. Thread-safe.
bool Gfx_CompileShader(GfxStage stage, const std::string& source, const char* entry, std::vector<uint8_t>& code,
                       std::string& error);
// Whether code read from the cache is whole (a program closed while writing a file leaves a
// cut-off one)
bool Gfx_ShaderCodeValid(GfxStage stage, const std::vector<uint8_t>& code);
// Thread-safe. nullptr: the backend refused the code (logged).
GfxShader* Gfx_CreateShader(GfxStage stage, std::vector<uint8_t>& code);

// ---------------------------------------------------------------- fixed-function state
enum class GfxBlendFactor : uint8_t
{
    Zero, One, SrcColor, InvSrcColor, SrcAlpha, InvSrcAlpha, DstColor, InvDstColor, DstAlpha, InvDstAlpha,
    Src1Alpha, InvSrc1Alpha,   // the pixel shader's second output (dual-source blending)
};
enum class GfxBlendOp : uint8_t { Add, RevSubtract };
enum GfxWriteMask : uint8_t { GfxWrite_R = 1, GfxWrite_G = 2, GfxWrite_B = 4, GfxWrite_A = 8, GfxWrite_RGB = 7, GfxWrite_All = 15 };

struct GfxBlend
{
    uint8_t enable = 0;
    uint8_t logicEnable = 0;   // only where Gfx_Caps().logicOp
    uint8_t logicOp = 3;       // GX order: clear, and, and reverse, copy, ... set (Vulkan's and OpenGL's; D3D11 maps it)
    GfxBlendFactor srcColor = GfxBlendFactor::One, dstColor = GfxBlendFactor::Zero;
    GfxBlendFactor srcAlpha = GfxBlendFactor::One, dstAlpha = GfxBlendFactor::Zero;
    GfxBlendOp colorOp = GfxBlendOp::Add, alphaOp = GfxBlendOp::Add;
    uint8_t writeMask = GfxWrite_All;
};

// compare functions in GX order (never, less, equal, lequal, greater, nequal, gequal, always)
struct GfxDepth
{
    uint8_t test = 0, write = 0, func = 7;
    uint8_t clip = 0;   // 1: clipped to the near and far planes; 0: clamped (renderer.cpp DepthRangeInViewport)
};

enum class GfxCull : uint8_t { None, Back, Front };   // GX front faces are clockwise on screen

enum class GfxAddress : uint8_t { Clamp, Wrap, Mirror };
struct GfxSampler
{
    GfxAddress u = GfxAddress::Clamp, v = GfxAddress::Clamp;
    uint8_t minLinear = 0, magLinear = 0, mipLinear = 0;
    uint8_t anisotropy = 1;   // > 1: anisotropic (with min and mag linear)
    float lodBias = 0, minLod = 0, maxLod = 0;   // maxLod 0: the first level only
};

struct GfxCaps
{
    bool logicOp = false;      // GfxBlend::logicEnable works
    // ...only through an integer view of the target (D3D11.1: logic ops are defined on UINT
    // targets only): a logic-op draw's pixel shader writes integers 0-255 and sets
    // GfxDraw::uintTarget. Vulkan and OpenGL do logic ops on normalized targets themselves.
    bool logicOpUintTarget = false;
    bool bcTextures = false;   // GfxFormat::BC* can be created
    // the most samples per pixel a multisampled EFB can have (colour and depth both; 1: none)
    uint32_t maxSamples = 1;
    // pixel shaders can run once per sample (SSAA)...
    bool sampleShading = false;
    // ...by the pipeline (Vulkan's sampleShadingEnable, OpenGL's GL_SAMPLE_SHADING: every input
    // evaluated at each sample's position), with g_gfxSampleShading; else through the shaders'
    // own "sample" inputs, where their HLSL compiler has that modifier (vkd3d-shader's hasn't)
    bool pipelineSampleShading = false;
    // vertex shaders can write two clip distances (SV_ClipDistance0): GX's depth clipping where
    // the depth is clamped (shadergen.h g_gxClipDistance; Vulkan's shaderClipDistance, OpenGL's
    // GL_CLIP_DISTANCE0/1, always in D3D11)
    bool clipDistance = false;
    // ARM Mali's shader compiler gets a bitwise AND of two integer vectors wrong when one is
    // not constant (the result is the constant vector): the TEV inputs are masked one value at
    // a time instead (shadergen.h g_gxScalarTevMask; Dolphin's BUG_BROKEN_VECTOR_BITWISE_AND,
    // VideoCommon/DriverDetails.h, set for ARM's driver on OpenGL and Vulkan)
    bool brokenVectorBitwiseAnd = false;
    // the language this backend can take its shaders in without vkd3d-shader (0: HLSL, that is none)
    ShaderLanguage nativeShaders{};
    // the pixel shader's second output blends (GfxBlendFactor::Src1Alpha); without it a GLSL shader
    // must not declare one
    bool dualSourceBlend = true;
    // a GLSL shader's code is its text: "compiling" it takes no time (the driver does that later, when
    // the program is made), so it isn't kept in the shader cache
    bool nativeCodeIsText = false;
};
const GfxCaps& Gfx_Caps();
// SSAA through the pipeline (GfxCaps::pipelineSampleShading): draws into multisampled targets
// shade every sample. Set once at start, before the first draw (renderer.cpp).
extern bool g_gfxSampleShading;

// After the window and device exist (Video_Init): the backend's own objects
bool Gfx_Init();

// The calling thread is done with the device for now. OpenGL lets its context go, so another
// thread can make it current (one thread at a time has it); D3D11 and Vulkan do nothing.
// onlyIfWanted: only when another thread waits for it (the GPU thread, whenever it waits
// for commands). Called by the game thread once the renderer has started (before the GPU
// thread), and by the CPU thread after it used the device while the GPU thread waited
// (Render_PresentRamXFB).
// While the graphics API calls run on a thread of their own (Gfx_CallsRecorded), it hands over
// the calls recorded so far, so only the thread that may record at that moment calls it: the
// one holding the GP's lock (gx/gx_fifo.cpp GX_SyncGPUFor).
void Gfx_ThreadDone(bool onlyIfWanted);
bool Gfx_CallsRecorded();

// ---------------------------------------------------------------- drawing
enum class GfxTopology : uint8_t { Triangles, Lines, Points, QuadStrip /* 4 vertices, no vertex buffer */ };

// Everything one draw uses besides its vertices. Textures and constants are bound by the
// call (the backend keeps the textures alive until the GPU has drawn).
// The parts of a vertex in a draw's vertex buffer: HostVertex's members (vertex_loader.h) in its
// order, only the ones the draw's vertices have, one after another (Dolphin: each vertex format
// is sent as itself, VertexLoaderBase / NativeVertexFormat, not as one vertex with every part).
// Elements: 0 position, 1 normal, 2 binormal, 3 tangent (3 floats each), 4-5 colours (RGBA8),
// 6-13 texture coordinates (2 floats), 14 matrix indices (3 uints)
enum : uint32_t
{
    GfxVtx_Pos = 1u << 0,
    GfxVtx_Nrm = 1u << 1,
    GfxVtx_Bin = 1u << 2,
    GfxVtx_Tan = 1u << 3,
    GfxVtx_Col0 = 1u << 4,   // and Col1 = 1 << 5
    GfxVtx_Tex0 = 1u << 6,   // 8 bits: texture coordinates i
    GfxVtx_Mtx = 1u << 14,
    GfxVtx_All = (1u << 15) - 1,   // the whole HostVertex
    GfxVtx_Elements = 15,
};
constexpr uint32_t Gfx_VertexElementSize(uint32_t e) { return e < 4 ? 12 : e < 6 ? 4 : e < 14 ? 8 : 12; }
// where element e is in a vertex of these elements; its stride
constexpr uint32_t Gfx_VertexOffset(uint32_t mask, uint32_t e)
{
    uint32_t o = 0;
    for (uint32_t i = 0; i < e; i++)
        if (mask & (1u << i)) o += Gfx_VertexElementSize(i);
    return o;
}
constexpr uint32_t Gfx_VertexStride(uint32_t mask) { return Gfx_VertexOffset(mask, GfxVtx_Elements); }
// The element a vertex shader input semantic reads (POSITION, NORMAL, BINORMAL, TANGENT, COLOR0-1,
// TEXCOORD0-7, BLENDINDICES); -1: none of them
inline int Gfx_VertexElement(const char* name, unsigned index)
{
    auto is = [&](const char* s) {
        const char* a = name;
        for (; *a && *s; a++, s++)
            if ((*a | 0x20) != (*s | 0x20)) return false;
        return !*a && !*s;
    };
    if (is("POSITION") && index == 0) return 0;
    if (is("NORMAL") && index == 0) return 1;
    if (is("BINORMAL") && index == 0) return 2;
    if (is("TANGENT") && index == 0) return 3;
    if (is("COLOR") && index < 2) return 4 + (int)index;
    if (is("TEXCOORD") && index < 8) return 6 + (int)index;
    if (is("BLENDINDICES") && index == 0) return 14;
    return -1;
}

struct GfxDraw
{
    GfxShader* vs = nullptr;
    GfxShader* ps = nullptr;
    GfxTopology topology = GfxTopology::Triangles;
    GfxBlend blend;
    GfxDepth depth;
    float depthMin = 0.0f, depthMax = 1.0f;   // the viewport's depth range (0..1 maps onto it)
    GfxCull cull = GfxCull::None;
    // its pixel shader writes integers 0-255 for a logic op (GfxCaps::logicOpUintTarget): drawn
    // through the target's integer view
    uint8_t uintTarget = 0;
    // its vertex shader writes SV_ClipDistance0 (a GX draw with shadergen.h g_gxClipDistance):
    // OpenGL turns GL_CLIP_DISTANCE0/1 on for it only (on for a shader that doesn't write them,
    // OpenGL's clipping is undefined); D3D11 and Vulkan clip by what the shader writes
    uint8_t clipDistances = 0;
    uint32_t vertexMask = GfxVtx_All;    // what its vertices have (GfxVtx_*): its vertex shader reads those
    const void* vsConstants = nullptr;   // b0 of the vertex shader
    uint32_t vsConstantsSize = 0;
    const void* psConstants = nullptr;   // b0 of the pixel shader
    uint32_t psConstantsSize = 0;
    uint32_t numTextures = 0;            // t0.. / s0..
    GfxTexture* textures[8] = {};
    GfxSampler samplers[8];
    // counts the samples of this draw that pass the depth test (Gfx_DrawIndexed only; nullptr:
    // not counted)
    GfxQuery* query = nullptr;
};

// Where draws go: a color target and an optional depth target, both GfxTex_*Target
void Gfx_SetRenderTarget(GfxTexture* color, GfxTexture* depth);
// in target pixels; depth range 0..1
void Gfx_SetViewport(float x, float y, float w, float h);
void Gfx_SetScissor(int x0, int y0, int x1, int y1);
// The XF memory as the shaders read it (t0), packed: the hardware's XF memory has a hole at
// 0x100-0x3FF (no registers there), so only its used parts are uploaded, 0x380 words instead of
// 0x680 (3.5 KB instead of 6.5 KB per change; TTYD uploads it ~190 times a frame):
//   0x000-0x0FF position / texture matrices  (XF 0x000-0x0FF, same place)
//   0x100-0x15F normal matrices              (XF 0x400-0x45F)
//   0x200-0x2FF post (dual texgen) matrices  (XF 0x500-0x5FF)
//   0x300-0x37F lights                       (XF 0x600-0x67F)
// so a shader's XF address is the hardware's minus 0x300 from 0x400 up.
constexpr uint32_t kXfPackedWords = 0x380;
// the packed XF memory (kXfPackedWords floats); only when it changed
void Gfx_SetXFMemory(const void* xf, uint32_t bytes);
// A draw's fixed state, without the draw: the pipeline Gfx_DrawIndexed would make for it
// (into a target of these formats; GfxFormat + 1, 0: no such target)
struct GfxPipelineDesc
{
    GfxShader* vs = nullptr;
    GfxShader* ps = nullptr;
    GfxTopology topology = GfxTopology::Triangles;
    GfxBlend blend;
    GfxDepth depth;
    GfxCull cull = GfxCull::None;
    uint8_t colorFormat = 0, depthFormat = 0;
    uint8_t samples = 1;   // the targets' samples per pixel (GfxTexture::samples)
    uint32_t vertexMask = GfxVtx_All;   // as GfxDraw's
    uint32_t stride = 0;   // bytes per vertex (Gfx_VertexStride(vertexMask))
};
// Makes that pipeline now, so the first draw with it doesn't wait for the driver to compile it
// (Dolphin's ShaderCache::CompileMissingPipelines, from the pipelines a game used before). Any
// thread, any time after Video_Init; nothing on backends without pipeline objects (Direct3D 11,
// OpenGL: their drivers do this themselves). true: made, or it was there already
bool Gfx_PrecompilePipeline(const GfxPipelineDesc& d);
// Whether that pipeline is made already. If it isn't, it is started on a worker thread (once) and
// false comes back at once, so the caller can draw something else meanwhile (Dolphin's hybrid
// ubershaders: the ubershader's pipeline for the same state) instead of the graphics thread
// waiting for the driver (23-40 ms a pipeline on a OnePlus 13). Backends without pipeline
// objects: true (their drivers make what a draw needs themselves).
// How: Make (queued as above), Later (queued behind every Make: for a pipeline that is only a
// stand-in, such as the ubershaders' for a state the game hasn't drawn with before, made ahead at
// start otherwise; one takes the driver about as long as the draw's own on a phone, ~0.8 s on
// lavapipe, so it mustn't hold up the pipelines draws are waiting for), Peek (nothing started)
enum class GfxReady { Make, Later, Peek };
bool Gfx_PipelineReady(const GfxPipelineDesc& d, GfxReady how = GfxReady::Make);

// A batch of GX vertices (HostVertex, vertex_loader.h) and 32-bit indices
void Gfx_DrawIndexed(const GfxDraw& d, const void* vertices, uint32_t vertexBytes, uint32_t stride, const uint32_t* indices,
                     uint32_t indexCount);
// Four vertices made by the vertex shader from SV_VertexID (the utility quad); constants
// in d.vsConstants go to both stages' b0
void Gfx_DrawQuad(const GfxDraw& d);

// ---------------------------------------------------------------- the window
// Shows the region (u0, v0)-(u1, v1) of the texture in the window. scale: texture pixels per
// game pixel (the internal resolution; 1 for an XFB the CPU wrote). Backend: video.cpp.
void Gfx_Present(GfxTexture* t, float u0, float v0, float u1, float v1, int scale);

// ---------------------------------------------------------------- the backends
// Which backend draws is chosen when the game starts (Display > GameCube / Wii > Backend, as
// Dolphin's Graphics > General > Backend), among the ones this build has: Windows D3D11;
// Linux D3D11 (dxvk-native), Vulkan and OpenGL; Android Vulkan. Each backend's functions are
// in a namespace of their own (gfx_d3d11::Gfx_..., gfx_vk::..., gfx_gl::...) and reach the
// rest of the renderer through this table: the Gfx_ functions above call the chosen one's
// (gfx_backend.cpp).
struct GfxBackend
{
    const char* id;     // config.ini's backend = <id>: "d3d11", "vulkan", "opengl"
    const char* name;   // for people: "Direct3D 11", "Vulkan", "OpenGL"
    // Whether this computer can draw with it, tried without a window or device left behind
    // (the hub's Backend list, and before the game picks it); why: what's missing, or the GPU
    bool (*probe)(std::string& why);
    bool (*videoInit)();   // video.h's Video_Init: its window and device
    bool (*init)();
    const GfxCaps& (*caps)();
    void (*threadDone)(bool);
    void (*release)(GfxTexture*);
    GfxTexture* (*createTexture)(uint32_t, uint32_t, uint32_t, GfxFormat, uint32_t, const void* const*);
    GfxTexture* (*createLayered)(uint32_t, uint32_t, uint32_t, uint32_t, GfxFormat, uint32_t, const void* const*);
    void (*updateTexture)(GfxTexture*, const void*, uint32_t);
    void (*uploadLevels)(GfxTexture*, const void* const*, uint32_t);
    void (*copyTexture)(GfxTexture*, uint32_t, uint32_t, GfxTexture*, uint32_t, uint32_t, uint32_t, uint32_t);
    GfxTexture* (*createMultisampled)(uint32_t, uint32_t, GfxFormat, uint32_t, uint32_t);
    void (*resolveTexture)(GfxTexture*, GfxTexture*);
    void (*clearColor)(GfxTexture*, const float*);
    void (*clearDepth)(GfxTexture*, float);
    bool (*readTexture)(GfxTexture*, std::vector<uint8_t>&, uint32_t&);
    GfxReadback* (*createReadback)(GfxFormat, uint32_t, uint32_t);
    void (*startReadback)(GfxReadback*, GfxTexture*);
    bool (*mapReadback)(GfxReadback*, const uint8_t*&, uint32_t&, bool);
    void (*unmapReadback)(GfxReadback*);
    void (*releaseReadback)(GfxReadback*);
    void (*kick)();
    GfxQuery* (*createQuery)();
    bool (*queryResult)(GfxQuery*, uint64_t&, bool);
    void (*releaseQuery)(GfxQuery*);
    bool (*precompilePipeline)(const GfxPipelineDesc&);
    bool (*pipelineReady)(const GfxPipelineDesc&, GfxReady);
    const char* (*shaderTag)(GfxStage);
    bool (*compileShader)(GfxStage, const std::string&, const char*, std::vector<uint8_t>&, std::string&);
    bool (*shaderCodeValid)(GfxStage, const std::vector<uint8_t>&);
    GfxShader* (*createShader)(GfxStage, std::vector<uint8_t>&);
    void (*setRenderTarget)(GfxTexture*, GfxTexture*);
    void (*setViewport)(float, float, float, float);
    void (*setScissor)(int, int, int, int);
    void (*setXFMemory)(const void*, uint32_t);
    void (*drawIndexed)(const GfxDraw&, const void*, uint32_t, uint32_t, const uint32_t*, uint32_t);
    void (*drawQuad)(const GfxDraw&);
    void (*present)(GfxTexture*, float, float, float, float, int);
};

// A backend's table, from its own namespace's functions (at the end of each backend's file;
// extern: a const at namespace scope would be the file's own)
#define GFX_BACKEND_TABLE(ns, id, name, probe)                                                                              \
    extern const GfxBackend g_gfx_##ns;                                                                                     \
    const GfxBackend g_gfx_##ns = { id, name, probe, ns::Video_Init, ns::Gfx_Init, ns::Gfx_Caps, ns::Gfx_ThreadDone,         \
                                    ns::Gfx_Release, ns::Gfx_CreateTexture, ns::Gfx_CreateLayered, ns::Gfx_UpdateTexture, ns::Gfx_UploadLevels, ns::Gfx_CopyTexture,     \
                                    ns::Gfx_CreateMultisampled, ns::Gfx_ResolveTexture,                                     \
                                    ns::Gfx_ClearColor, ns::Gfx_ClearDepth, ns::Gfx_ReadTexture, ns::Gfx_CreateReadback,    \
                                    ns::Gfx_StartReadback, ns::Gfx_MapReadback, ns::Gfx_UnmapReadback, ns::Gfx_ReleaseReadback,        \
                                    ns::Gfx_Kick, ns::Gfx_CreateQuery, ns::Gfx_QueryResult, ns::Gfx_ReleaseQuery,           \
                                    ns::Gfx_PrecompilePipeline, ns::Gfx_PipelineReady, ns::Gfx_ShaderTag,                                                                   \
                                    ns::Gfx_CompileShader, ns::Gfx_ShaderCodeValid, ns::Gfx_CreateShader,                    \
                                    ns::Gfx_SetRenderTarget, ns::Gfx_SetViewport, ns::Gfx_SetScissor, ns::Gfx_SetXFMemory,  \
                                    ns::Gfx_DrawIndexed, ns::Gfx_DrawQuad, ns::Gfx_Present }

// The backends this build has, in the order Auto tries them (the platform's usual one first)
const std::vector<const GfxBackend*>& Gfx_Backends();
const GfxBackend* Gfx_FindBackend(const std::string& id);   // nullptr: not in this build
// probe's answer, asked once per backend and remembered (why: as probe's)
bool Gfx_BackendUsable(const GfxBackend* b, std::string* why = nullptr);
// The same answer only if it is known already (false: not asked yet), without waiting
bool Gfx_BackendKnown(const GfxBackend* b, bool& ok, std::string* why = nullptr);
// The one drawing (after Video_Init; nullptr before)
const GfxBackend* Gfx_Active();
