// SPDX-License-Identifier: GPL-3.0-or-later
// The Direct3D 11 backend of gfx.h (Windows; Linux through dxvk-native). What used to be
// written straight into renderer.cpp: textures, state objects, buffers, shader compilation
// with D3DCompile (vkd3d-shader's reimplementation under Wine/dxvk-native), drawing.
// The device and swap chain are video.cpp's (g_device, g_ctx).
#include "gfx.h"
#include "dxbc_fixup.h"
#include "shadergen.h"
#include "vertex_loader.h"
#include "video_d3d11.h"
#include "../log.h"

#include <d3d11_1.h>
#include <d3dcompiler.h>

#include <algorithm>
#include <cstring>
#include <mutex>
#include <thread>   // (std::this_thread::yield while waiting for a query)
#include <unordered_map>

namespace gfx_d3d11
{

namespace
{
struct D3DTexture : GfxTexture
{
    ID3D11Texture2D* tex = nullptr;            // the texture itself
    ID3D11ShaderResourceView* srv = nullptr;   // for sampling
    ID3D11RenderTargetView* rtv = nullptr;   // GfxTex_RenderTarget
    // the same pixels as 8-bit integers (RGBA8 render targets, with D3D11.1 logic ops): D3D11.1
    // does logic ops only on UINT targets (on a UNORM one the result is up to the driver), so a
    // draw with a logic op renders through this view and its shader writes integers (as
    // Dolphin's DXFramebuffer integer RTV and uint_output)
    ID3D11RenderTargetView* rtvUint = nullptr;
    ID3D11DepthStencilView* dsv = nullptr;   // GfxTex_DepthTarget
    ~D3DTexture() override
    {
        if (dsv) dsv->Release();
        if (rtvUint) rtvUint->Release();
        if (rtv) rtv->Release();
        if (srv) srv->Release();
        if (tex) tex->Release();
    }
};

DXGI_FORMAT ToDxgi(GfxFormat f)
{
    switch (f)
    {
    case GfxFormat::RGBA8: return DXGI_FORMAT_R8G8B8A8_UNORM;
    case GfxFormat::Depth32: return DXGI_FORMAT_R32_TYPELESS;   // views: D32_FLOAT / R32_FLOAT
    case GfxFormat::R32F: return DXGI_FORMAT_R32_FLOAT;
    case GfxFormat::BC1: return DXGI_FORMAT_BC1_UNORM;
    case GfxFormat::BC2: return DXGI_FORMAT_BC2_UNORM;
    case GfxFormat::BC3: return DXGI_FORMAT_BC3_UNORM;
    case GfxFormat::BC7: return DXGI_FORMAT_BC7_UNORM;
    }
    return DXGI_FORMAT_R8G8B8A8_UNORM;
}

bool IsBC(GfxFormat f) { return f >= GfxFormat::BC1; }

// bytes in one row of a level: 4 per pixel, or whole 4x4 blocks
uint32_t RowPitch(GfxFormat f, uint32_t w)
{
    if (!IsBC(f)) return w * 4;
    uint32_t blocks = std::max(1u, (w + 3) / 4);
    return blocks * (f == GfxFormat::BC1 ? 8 : 16);
}

D3DTexture* D3D(GfxTexture* t) { return static_cast<D3DTexture*>(t); }

// ------------------------------------------------------------ state objects, cached by description
template <typename T>
uint64_t HashOf(const T& v)
{
    uint64_t h = 0xcbf29ce484222325ull;
    const uint8_t* p = (const uint8_t*)&v;
    for (size_t i = 0; i < sizeof(T); i++) h = (h ^ p[i]) * 0x100000001B3ull;
    return h;
}

std::unordered_map<uint64_t, ID3D11BlendState*> s_blends;
std::unordered_map<uint64_t, ID3D11DepthStencilState*> s_depths;
std::unordered_map<uint64_t, ID3D11RasterizerState*> s_rasters;
std::unordered_map<uint64_t, ID3D11SamplerState*> s_samplers;
ID3D11Device1* s_dev1 = nullptr;   // D3D11.1, for logic ops
GfxCaps s_caps;

D3D11_BLEND ToD3D(GfxBlendFactor f)
{
    switch (f)
    {
    case GfxBlendFactor::Zero: return D3D11_BLEND_ZERO;
    case GfxBlendFactor::One: return D3D11_BLEND_ONE;
    case GfxBlendFactor::SrcColor: return D3D11_BLEND_SRC_COLOR;
    case GfxBlendFactor::InvSrcColor: return D3D11_BLEND_INV_SRC_COLOR;
    case GfxBlendFactor::SrcAlpha: return D3D11_BLEND_SRC_ALPHA;
    case GfxBlendFactor::InvSrcAlpha: return D3D11_BLEND_INV_SRC_ALPHA;
    case GfxBlendFactor::DstColor: return D3D11_BLEND_DEST_COLOR;
    case GfxBlendFactor::InvDstColor: return D3D11_BLEND_INV_DEST_COLOR;
    case GfxBlendFactor::DstAlpha: return D3D11_BLEND_DEST_ALPHA;
    case GfxBlendFactor::InvDstAlpha: return D3D11_BLEND_INV_DEST_ALPHA;
    case GfxBlendFactor::Src1Alpha: return D3D11_BLEND_SRC1_ALPHA;
    case GfxBlendFactor::InvSrc1Alpha: return D3D11_BLEND_INV_SRC1_ALPHA;
    }
    return D3D11_BLEND_ONE;
}

UINT8 ToD3DMask(uint8_t m)
{
    return (UINT8)(((m & GfxWrite_R) ? D3D11_COLOR_WRITE_ENABLE_RED : 0) | ((m & GfxWrite_G) ? D3D11_COLOR_WRITE_ENABLE_GREEN : 0) |
                   ((m & GfxWrite_B) ? D3D11_COLOR_WRITE_ENABLE_BLUE : 0) | ((m & GfxWrite_A) ? D3D11_COLOR_WRITE_ENABLE_ALPHA : 0));
}

ID3D11BlendState* GetBlend(const GfxBlend& b)
{
    uint64_t key = HashOf(b);
    if (auto it = s_blends.find(key); it != s_blends.end()) return it->second;
    ID3D11BlendState* s = nullptr;
    if (b.logicEnable && s_dev1)
    {
        // native logic ops (D3D11.1; drawn through the target's UINT view, GfxDraw::uintTarget).
        // D3D11's enum has its own order (clear, set, copy, ...), not GX's (clear, and, and
        // reverse, ...: Vulkan's and OpenGL's), so GX's op is looked up, as Dolphin's D3DState
        // logic_ops table. (Cast straight across, GX's OR was D3D11's NAND: Mario Kart Wii's fog
        // mask came out all ones, a bright quarter of the screen.)
        static const D3D11_LOGIC_OP kLogicOps[16] = {
            D3D11_LOGIC_OP_CLEAR,          // 0  clear
            D3D11_LOGIC_OP_AND,            // 1  s & d
            D3D11_LOGIC_OP_AND_REVERSE,    // 2  s & ~d
            D3D11_LOGIC_OP_COPY,           // 3  s
            D3D11_LOGIC_OP_AND_INVERTED,   // 4  ~s & d
            D3D11_LOGIC_OP_NOOP,           // 5  d
            D3D11_LOGIC_OP_XOR,            // 6  s ^ d
            D3D11_LOGIC_OP_OR,             // 7  s | d
            D3D11_LOGIC_OP_NOR,            // 8  ~(s | d)
            D3D11_LOGIC_OP_EQUIV,          // 9  ~(s ^ d)
            D3D11_LOGIC_OP_INVERT,         // 10 ~d
            D3D11_LOGIC_OP_OR_REVERSE,     // 11 s | ~d
            D3D11_LOGIC_OP_COPY_INVERTED,  // 12 ~s
            D3D11_LOGIC_OP_OR_INVERTED,    // 13 ~s | d
            D3D11_LOGIC_OP_NAND,           // 14 ~(s & d)
            D3D11_LOGIC_OP_SET,            // 15 set
        };
        // (D3D11.1 forbids blending together with a logic op: blending stays off)
        D3D11_BLEND_DESC1 d1{};
        auto& lt = d1.RenderTarget[0];
        lt.LogicOpEnable = TRUE;
        lt.LogicOp = kLogicOps[b.logicOp & 15];
        lt.SrcBlend = lt.SrcBlendAlpha = D3D11_BLEND_ONE;
        lt.DestBlend = lt.DestBlendAlpha = D3D11_BLEND_ZERO;
        lt.BlendOp = lt.BlendOpAlpha = D3D11_BLEND_OP_ADD;
        lt.RenderTargetWriteMask = ToD3DMask(b.writeMask);
        ID3D11BlendState1* s1 = nullptr;
        if (SUCCEEDED(s_dev1->CreateBlendState1(&d1, &s1))) s = s1;
    }
    if (!s)
    {
        D3D11_BLEND_DESC d{};
        auto& rt = d.RenderTarget[0];
        rt.RenderTargetWriteMask = ToD3DMask(b.writeMask);
        if (b.enable)
        {
            rt.BlendEnable = TRUE;
            rt.SrcBlend = ToD3D(b.srcColor);
            rt.DestBlend = ToD3D(b.dstColor);
            rt.BlendOp = b.colorOp == GfxBlendOp::RevSubtract ? D3D11_BLEND_OP_REV_SUBTRACT : D3D11_BLEND_OP_ADD;
            rt.SrcBlendAlpha = ToD3D(b.srcAlpha);
            rt.DestBlendAlpha = ToD3D(b.dstAlpha);
            rt.BlendOpAlpha = b.alphaOp == GfxBlendOp::RevSubtract ? D3D11_BLEND_OP_REV_SUBTRACT : D3D11_BLEND_OP_ADD;
        }
        g_device->CreateBlendState(&d, &s);
    }
    s_blends[key] = s;
    return s;
}

ID3D11DepthStencilState* GetDepth(const GfxDepth& z)
{
    uint64_t key = HashOf(z);
    if (auto it = s_depths.find(key); it != s_depths.end()) return it->second;
    // GX compare functions in GX order
    static const D3D11_COMPARISON_FUNC funcs[8] = {
        D3D11_COMPARISON_NEVER,   D3D11_COMPARISON_LESS,      D3D11_COMPARISON_EQUAL,         D3D11_COMPARISON_LESS_EQUAL,
        D3D11_COMPARISON_GREATER, D3D11_COMPARISON_NOT_EQUAL, D3D11_COMPARISON_GREATER_EQUAL, D3D11_COMPARISON_ALWAYS,
    };
    D3D11_DEPTH_STENCIL_DESC d{};
    d.DepthEnable = z.test ? TRUE : FALSE;
    d.DepthFunc = funcs[z.func & 7];
    d.DepthWriteMask = z.write ? D3D11_DEPTH_WRITE_MASK_ALL : D3D11_DEPTH_WRITE_MASK_ZERO;
    ID3D11DepthStencilState* s = nullptr;   // (stays null if creation fails; cached as such)
    g_device->CreateDepthStencilState(&d, &s);
    s_depths[key] = s;
    return s;
}

D3D11_VIEWPORT s_vp{ 0, 0, 1, 1, 0.0f, 1.0f };   // the current viewport (its depth range is per draw)

ID3D11RasterizerState* GetRaster(GfxCull cull, bool clip)
{
    uint64_t key = (uint64_t)cull | ((uint64_t)clip << 8);
    if (auto it = s_rasters.find(key); it != s_rasters.end()) return it->second;
    D3D11_CULL_MODE faceCulling = D3D11_CULL_NONE;
    if (cull == GfxCull::Back) faceCulling = D3D11_CULL_BACK;
    else if (cull == GfxCull::Front) faceCulling = D3D11_CULL_FRONT;
    ID3D11RasterizerState* s = nullptr;   // left null when the device refuses the description
    {   // the description only lives as long as the creation needs it
        // clockwise winding counts as front; every draw is scissored; clamping replaces clipping when !clip
        const D3D11_RASTERIZER_DESC rasterizerDescription{
            .FillMode = D3D11_FILL_SOLID,
            .CullMode = faceCulling,
            .FrontCounterClockwise = FALSE,              // GX's front faces are clockwise on screen
            .DepthClipEnable = clip ? TRUE : FALSE,      // (clamped otherwise: GfxDepth::clip)
            .ScissorEnable = TRUE,                       // GX's scissor box (Gfx_SetScissor) applies to every draw
        };
        g_device->CreateRasterizerState(&rasterizerDescription, &s);
    }
    s_rasters[key] = s;
    return s;
}

ID3D11SamplerState* GetSampler(const GfxSampler& g)
{
    uint64_t key = HashOf(g);
    if (auto it = s_samplers.find(key); it != s_samplers.end()) return it->second;
    static const D3D11_TEXTURE_ADDRESS_MODE addr[3] = { D3D11_TEXTURE_ADDRESS_CLAMP, D3D11_TEXTURE_ADDRESS_WRAP,
                                                        D3D11_TEXTURE_ADDRESS_MIRROR };
    D3D11_SAMPLER_DESC d{};
    d.AddressU = addr[(int)g.u];
    d.AddressV = addr[(int)g.v];
    d.AddressW = D3D11_TEXTURE_ADDRESS_CLAMP;
    int f = (g.minLinear ? 0x10 : 0) | (g.magLinear ? 0x4 : 0) | (g.mipLinear ? 0x1 : 0);
    d.Filter = (D3D11_FILTER)f;
    if (g.anisotropy > 1 && g.minLinear && g.magLinear)
    {
        d.Filter = D3D11_FILTER_ANISOTROPIC;
        d.MaxAnisotropy = std::min<UINT>(16, g.anisotropy);
    }
    d.MipLODBias = g.lodBias;
    d.MinLOD = g.minLod;
    d.MaxLOD = g.maxLod;
    d.ComparisonFunc = D3D11_COMPARISON_NEVER;
    ID3D11SamplerState* s = nullptr;
    g_device->CreateSamplerState(&d, &s);
    s_samplers[key] = s;
    return s;
}

// ------------------------------------------------------------ buffers
ID3D11InputLayout* s_layout = nullptr;   // (made at start as a check that the layout works)
// The input layout of each vertex shader for each vertex mask its draws have (the vertices are
// packed: only the parts a draw has, gfx.h GfxVtx_*). D3D11 makes a layout against a shader's
// bytecode, so that is kept for each vertex shader (shaders are made on worker threads: locked)
std::mutex s_vsCodeLock;
std::unordered_map<ID3D11VertexShader*, std::vector<uint8_t>> s_vsCode;
std::unordered_map<uint64_t, ID3D11InputLayout*> s_layouts;   // key: shader pointer ^ mask << 48

D3D11_INPUT_ELEMENT_DESC VertexElementDesc(uint32_t e, uint32_t mask)
{
    static const char* names[] = { "POSITION", "NORMAL", "BINORMAL", "TANGENT" };
    DXGI_FORMAT f = e < 4 ? DXGI_FORMAT_R32G32B32_FLOAT : e < 6 ? DXGI_FORMAT_R8G8B8A8_UNORM : e < 14 ? DXGI_FORMAT_R32G32_FLOAT : DXGI_FORMAT_R32G32B32_UINT;
    const char* name = e < 4 ? names[e] : e < 6 ? "COLOR" : e < 14 ? "TEXCOORD" : "BLENDINDICES";
    UINT index = e < 4 ? 0 : e < 6 ? e - 4 : e < 14 ? e - 6 : 0;
    return { name, index, f, 0, Gfx_VertexOffset(mask, e), D3D11_INPUT_PER_VERTEX_DATA, 0 };
}

ID3D11InputLayout* LayoutFor(ID3D11VertexShader* vs, uint32_t mask)
{
    uint64_t key = (uint64_t)(uintptr_t)vs ^ ((uint64_t)mask << 48);
    if (auto it = s_layouts.find(key); it != s_layouts.end()) return it->second;
    std::vector<D3D11_INPUT_ELEMENT_DESC> ie;
    for (uint32_t e = 0; e < GfxVtx_Elements; e++)
        if (mask & (1u << e)) ie.push_back(VertexElementDesc(e, mask));
    ID3D11InputLayout* layout = nullptr;
    {
        std::lock_guard lk(s_vsCodeLock);
        auto c = s_vsCode.find(vs);
        if (c == s_vsCode.end() ||
            FAILED(g_device->CreateInputLayout(ie.data(), (UINT)ie.size(), c->second.data(), c->second.size(), &layout)))
        {
            static int n = 0;
            if (n++ < 10) LOG_ERROR("CreateInputLayout failed for vertex mask {:x}", mask);
            layout = nullptr;
        }
    }
    return s_layouts[key] = layout;
}
ID3D11Buffer* s_vb = nullptr;
ID3D11Buffer* s_ib = nullptr;
UINT s_vbCap = 0, s_ibCap = 0, s_vbPos = 0, s_ibPos = 0;
ID3D11Buffer* s_vsCB = nullptr;   // sized for the largest constants seen
ID3D11Buffer* s_psCB = nullptr;
UINT s_vsCBSize = 0, s_psCBSize = 0;
ID3D11Buffer* s_xfBuf = nullptr;
ID3D11ShaderResourceView* s_xfSRV = nullptr;
ID3D11ShaderResourceView* s_dummySRV = nullptr;   // unbound texture slots read white
ID3D11RenderTargetView* s_curRTV = nullptr;
ID3D11RenderTargetView* s_curRTVUint = nullptr;   // the target's UINT view, if it has one (D3DTexture::rtvUint)
ID3D11DepthStencilView* s_curDSV = nullptr;

void EnsureCB(ID3D11Buffer*& cb, UINT& cap, UINT bytes)
{
    bytes = (bytes + 15) & ~15u;
    if (cb && bytes <= cap) return;
    if (cb) cb->Release();
    D3D11_BUFFER_DESC bd{};
    bd.Usage = D3D11_USAGE_DYNAMIC;   // rewritten whole each time (WRITE_DISCARD)
    bd.CPUAccessFlags = D3D11_CPU_ACCESS_WRITE;
    bd.BindFlags = D3D11_BIND_CONSTANT_BUFFER;
    bd.ByteWidth = bytes;
    g_device->CreateBuffer(&bd, nullptr, &cb);
    cap = bytes;
}

void UploadCB(ID3D11Buffer*& cb, UINT& cap, const void* data, uint32_t bytes)
{
    EnsureCB(cb, cap, bytes);
    D3D11_MAPPED_SUBRESOURCE m;
    g_ctx->Map(cb, 0, D3D11_MAP_WRITE_DISCARD, 0, &m);
    memcpy(m.pData, data, bytes);
    g_ctx->Unmap(cb, 0);
}

// Makes one dynamic ring buffer big enough for `need` bytes (at least `minBytes`). A new buffer's
// position is set to its end, so the next append wraps and maps with WRITE_DISCARD.
void GrowRing(ID3D11Buffer*& buf, UINT& cap, UINT& pos, UINT need, UINT minBytes, UINT bind)
{
    if (need <= cap) return;
    if (buf)
    {
        buf->Release();
        buf = nullptr;
    }
    cap = std::max(need, minBytes);
    pos = cap;
    D3D11_BUFFER_DESC bd{};
    bd.ByteWidth = cap;
    bd.Usage = D3D11_USAGE_DYNAMIC;
    bd.BindFlags = bind;
    bd.CPUAccessFlags = D3D11_CPU_ACCESS_WRITE;
    g_device->CreateBuffer(&bd, nullptr, &buf);
}

// Vertex ring (32 MiB at least) and index ring (8 MiB at least) for the bytes asked for
void EnsureRings(UINT vertexBytes, UINT indexBytes)
{
    GrowRing(s_vb, s_vbCap, s_vbPos, vertexBytes, 32u << 20, D3D11_BIND_VERTEX_BUFFER);
    GrowRing(s_ib, s_ibCap, s_ibPos, indexBytes, 8u << 20, D3D11_BIND_INDEX_BUFFER);
}

void BindDrawState(const GfxDraw& d, bool quad)
{
    ID3D11ShaderResourceView* srvs[8];
    ID3D11SamplerState* samps[8];
    for (int i = 0; i < 8; i++)
    {
        D3DTexture* t = i < (int)d.numTextures ? D3D(d.textures[i]) : nullptr;
        srvs[i] = t && t->srv ? t->srv : s_dummySRV;
        samps[i] = GetSampler(d.samplers[i]);
    }
    g_ctx->VSSetShader((ID3D11VertexShader*)d.vs, nullptr, 0);
    g_ctx->PSSetShader((ID3D11PixelShader*)d.ps, nullptr, 0);
    if (quad)
    {
        // the utility quad: one constant buffer for both stages
        UploadCB(s_vsCB, s_vsCBSize, d.vsConstants, d.vsConstantsSize);
        g_ctx->VSSetConstantBuffers(0, 1, &s_vsCB);
        g_ctx->PSSetConstantBuffers(0, 1, &s_vsCB);
    }
    else
    {
        UploadCB(s_vsCB, s_vsCBSize, d.vsConstants, d.vsConstantsSize);
        UploadCB(s_psCB, s_psCBSize, d.psConstants, d.psConstantsSize);
        g_ctx->VSSetConstantBuffers(0, 1, &s_vsCB);
        g_ctx->VSSetShaderResources(0, 1, &s_xfSRV);   // the XF memory (vertex shaders' t0)
        g_ctx->PSSetConstantBuffers(0, 1, &s_psCB);
        // the XF memory for the pixel shaders too (t8: per-pixel lighting reads the lights)
        g_ctx->PSSetShaderResources(8, 1, &s_xfSRV);
    }
    UINT n = std::max<UINT>(d.numTextures, quad ? 2 : 8);
    g_ctx->PSSetShaderResources(0, n, srvs);
    g_ctx->PSSetSamplers(0, n, samps);
    g_ctx->RSSetState(GetRaster(d.cull, d.depth.clip != 0));
    // the viewport's depth range (GfxDraw::depthMin / depthMax)
    if (s_vp.MinDepth != d.depthMin || s_vp.MaxDepth != d.depthMax)
    {
        s_vp.MinDepth = d.depthMin;
        s_vp.MaxDepth = d.depthMax;
        g_ctx->RSSetViewports(1, &s_vp);
    }
    g_ctx->OMSetBlendState(GetBlend(d.blend), nullptr, 0xFFFFFFFF);
    g_ctx->OMSetDepthStencilState(GetDepth(d.depth), 0);
    // a draw whose shader writes integers for a logic op goes through the target's UINT view
    ID3D11RenderTargetView* rtv = d.uintTarget && s_curRTVUint ? s_curRTVUint : s_curRTV;
    g_ctx->OMSetRenderTargets(1, &rtv, s_curDSV);
}
}   // namespace

// ------------------------------------------------------------ init
const GfxCaps& Gfx_Caps() { return s_caps; }

void Gfx_ThreadDone(bool) {}   // (any thread may use the device)

// (the driver sends what the context holds to the GPU; Dolphin's D3D backend: ExecuteCommandBuffer)
void Gfx_Kick() { g_ctx->Flush(); }

// Occlusion counts: a D3D11_QUERY_OCCLUSION around the draw (Dolphin's DX11 PerfQuery)
struct D3DQuery : GfxQuery
{
    ID3D11Query* q = nullptr;
};

GfxQuery* Gfx_CreateQuery()
{
    D3D11_QUERY_DESC desc{ D3D11_QUERY_OCCLUSION, 0 };
    ID3D11Query* q = nullptr;
    if (FAILED(g_device->CreateQuery(&desc, &q))) return nullptr;
    auto* r = new D3DQuery;
    r->q = q;
    return r;
}

bool Gfx_QueryResult(GfxQuery* gq, uint64_t& samples, bool wait)
{
    auto* r = static_cast<D3DQuery*>(gq);
    UINT64 n = 0;
    // (without wait: DONOTFLUSH, only whether it's there; with it, GetData flushes the context
    // the first time and the loop waits for the GPU)
    HRESULT hr;
    while ((hr = g_ctx->GetData(r->q, &n, sizeof(n), wait ? 0 : D3D11_ASYNC_GETDATA_DONOTFLUSH)) == S_FALSE && wait)
        std::this_thread::yield();
    if (hr != S_OK) return false;
    samples = n;
    return true;
}

void Gfx_ReleaseQuery(GfxQuery* gq)
{
    auto* r = static_cast<D3DQuery*>(gq);
    if (r->q) r->q->Release();
    delete r;
}
// (no pipeline objects: the driver builds its state when it is first used, cached by state object)
bool Gfx_PrecompilePipeline(const GfxPipelineDesc&) { return false; }
bool Gfx_PipelineReady(const GfxPipelineDesc&, GfxReady) { return true; }

bool Gfx_Init()
{
    // logic ops: D3D11.1 with OutputMergerLogicOp (else the renderer approximates them)
    D3D11_FEATURE_DATA_D3D11_OPTIONS opts{};
    if (SUCCEEDED(g_device->CheckFeatureSupport(D3D11_FEATURE_D3D11_OPTIONS, &opts, sizeof(opts))) && opts.OutputMergerLogicOp)
        g_device->QueryInterface(__uuidof(ID3D11Device1), (void**)&s_dev1);
    s_caps.logicOp = s_dev1 != nullptr;
    // ...on UINT targets only: a logic-op draw's shader writes integers (GfxDraw::uintTarget)
    s_caps.logicOpUintTarget = s_caps.logicOp;
    s_caps.bcTextures = true;
    s_caps.clipDistance = true;   // (SV_ClipDistance: every Direct3D 10+ feature level)
    // MSAA: the most samples both the EFB's colour (RGBA8) and depth (D32) can have; per-sample
    // shading is in every feature level 10.1+ device
    for (UINT n = 2; n <= 8; n *= 2)
    {
        UINT qc = 0, qd = 0;
        g_device->CheckMultisampleQualityLevels(DXGI_FORMAT_R8G8B8A8_UNORM, n, &qc);
        g_device->CheckMultisampleQualityLevels(DXGI_FORMAT_D32_FLOAT, n, &qd);
        if (qc && qd) s_caps.maxSamples = n;
    }
    s_caps.sampleShading = g_device->GetFeatureLevel() >= D3D_FEATURE_LEVEL_10_1;

    // The input layout of HostVertex, checked against a representative vertex shader (every
    // generated vertex shader reads a subset of these elements)
    VSKey k{};
    k.components = VC_NRM | VC_COL0 | VC_COL1;
    std::vector<uint8_t> code;
    std::string error;
    if (!Gfx_CompileShader(GfxStage::Vertex, GenerateVertexShader(k), "main", code, error))
    {
        LOG_ERROR("vertex layout shader: {}", error);
        return false;
    }
    // (the semantics are the generated vertex shaders' input names, as VertexElementDesc's)
    const D3D11_INPUT_ELEMENT_DESC hostLayout[] = {
        { "POSITION", 0, DXGI_FORMAT_R32G32B32_FLOAT, 0, (UINT)offsetof(HostVertex, pos), D3D11_INPUT_PER_VERTEX_DATA, 0 },
        { "NORMAL", 0, DXGI_FORMAT_R32G32B32_FLOAT, 0, (UINT)offsetof(HostVertex, nrm), D3D11_INPUT_PER_VERTEX_DATA, 0 },
        { "BINORMAL", 0, DXGI_FORMAT_R32G32B32_FLOAT, 0, (UINT)offsetof(HostVertex, bin), D3D11_INPUT_PER_VERTEX_DATA, 0 },
        { "TANGENT", 0, DXGI_FORMAT_R32G32B32_FLOAT, 0, (UINT)offsetof(HostVertex, tan), D3D11_INPUT_PER_VERTEX_DATA, 0 },
        { "COLOR", 0, DXGI_FORMAT_R8G8B8A8_UNORM, 0, (UINT)offsetof(HostVertex, col[0]), D3D11_INPUT_PER_VERTEX_DATA, 0 },
        { "COLOR", 1, DXGI_FORMAT_R8G8B8A8_UNORM, 0, (UINT)offsetof(HostVertex, col[1]), D3D11_INPUT_PER_VERTEX_DATA, 0 },
        { "TEXCOORD", 0, DXGI_FORMAT_R32G32_FLOAT, 0, (UINT)offsetof(HostVertex, tex[0]), D3D11_INPUT_PER_VERTEX_DATA, 0 },
        { "TEXCOORD", 1, DXGI_FORMAT_R32G32_FLOAT, 0, (UINT)offsetof(HostVertex, tex[1]), D3D11_INPUT_PER_VERTEX_DATA, 0 },
        { "TEXCOORD", 2, DXGI_FORMAT_R32G32_FLOAT, 0, (UINT)offsetof(HostVertex, tex[2]), D3D11_INPUT_PER_VERTEX_DATA, 0 },
        { "TEXCOORD", 3, DXGI_FORMAT_R32G32_FLOAT, 0, (UINT)offsetof(HostVertex, tex[3]), D3D11_INPUT_PER_VERTEX_DATA, 0 },
        { "TEXCOORD", 4, DXGI_FORMAT_R32G32_FLOAT, 0, (UINT)offsetof(HostVertex, tex[4]), D3D11_INPUT_PER_VERTEX_DATA, 0 },
        { "TEXCOORD", 5, DXGI_FORMAT_R32G32_FLOAT, 0, (UINT)offsetof(HostVertex, tex[5]), D3D11_INPUT_PER_VERTEX_DATA, 0 },
        { "TEXCOORD", 6, DXGI_FORMAT_R32G32_FLOAT, 0, (UINT)offsetof(HostVertex, tex[6]), D3D11_INPUT_PER_VERTEX_DATA, 0 },
        { "TEXCOORD", 7, DXGI_FORMAT_R32G32_FLOAT, 0, (UINT)offsetof(HostVertex, tex[7]), D3D11_INPUT_PER_VERTEX_DATA, 0 },
        { "BLENDINDICES", 0, DXGI_FORMAT_R32G32B32_UINT, 0, (UINT)offsetof(HostVertex, mtx), D3D11_INPUT_PER_VERTEX_DATA, 0 },
    };
    const UINT hostElementCount = static_cast<UINT>(std::size(hostLayout));
    const HRESULT layoutResult =
        g_device->CreateInputLayout(hostLayout, hostElementCount, code.data(), code.size(), &s_layout);
    if (FAILED(layoutResult))
    {
        LOG_ERROR("Direct3D 11: device refused the host vertex input layout");
        return false;
    }

    // the packed XF words as one float per element; refreshed by UpdateSubresource, so no CPU access
    // (the XF memory, packed: gfx.h kXfPackedWords floats, read by the vertex shaders as t0)
    const D3D11_BUFFER_DESC transformMemoryDescription{
        .ByteWidth = kXfPackedWords * sizeof(float),
        .Usage = D3D11_USAGE_DEFAULT,
        .BindFlags = D3D11_BIND_SHADER_RESOURCE,
    };
    g_device->CreateBuffer(&transformMemoryDescription, nullptr, &s_xfBuf);
    D3D11_SHADER_RESOURCE_VIEW_DESC transformMemoryViewDescription{
        .Format = DXGI_FORMAT_R32_FLOAT,
        .ViewDimension = D3D11_SRV_DIMENSION_BUFFER,
    };
    transformMemoryViewDescription.Buffer.NumElements = kXfPackedWords;   // starting at element 0
    g_device->CreateShaderResourceView(s_xfBuf, &transformMemoryViewDescription, &s_xfSRV);

    // a white 1x1 texture for unused slots
    uint32_t white = 0xFFFFFFFF;
    const void* lv[1] = { &white };
    GfxTexture* dummy = Gfx_CreateTexture(1, 1, 1, GfxFormat::RGBA8, 0, lv);
    s_dummySRV = D3D(dummy)->srv;
    s_dummySRV->AddRef();
    Gfx_Release(dummy);
    return true;
}

// ------------------------------------------------------------ textures
void Gfx_Release(GfxTexture* t)
{
    // (D3D11 keeps what the pipeline still uses alive itself: freed now)
    if (t && t->refs.fetch_sub(1, std::memory_order_acq_rel) == 1) delete t;
}

GfxTexture* Gfx_CreateTexture(uint32_t w, uint32_t h, uint32_t levels, GfxFormat format, uint32_t flags, const void* const* levelData)
{
    auto* t = new D3DTexture();
    t->w = w;
    t->h = h;
    t->levels = levels;
    t->format = format;
    t->flags = flags;
    bool genMips = flags & GfxTex_GenerateMips;
    UINT textureBindings = D3D11_BIND_SHADER_RESOURCE;
    if (flags & (GfxTex_RenderTarget | GfxTex_GenerateMips)) textureBindings |= D3D11_BIND_RENDER_TARGET;   // mip generation draws into it
    if (flags & GfxTex_DepthTarget) textureBindings |= D3D11_BIND_DEPTH_STENCIL;
    // a mip count of 0 lets the device allocate the full chain it is about to generate
    D3D11_TEXTURE2D_DESC td{
        .Width = w,
        .Height = h,
        .MipLevels = genMips ? 0u : levels,
        .ArraySize = 1,
        .Format = ToDxgi(format),
        .SampleDesc = { .Count = 1, .Quality = 0 },
        .Usage = D3D11_USAGE_DEFAULT,
        .BindFlags = textureBindings,
        .MiscFlags = genMips ? static_cast<UINT>(D3D11_RESOURCE_MISC_GENERATE_MIPS) : 0u,
    };
    // an RGBA8 render target that may take logic ops: typeless, so it can have a UNORM view
    // (sampling, ordinary drawing) and a UINT one (logic ops) of the same pixels
    const bool uintView = s_dev1 && format == GfxFormat::RGBA8 && (flags & GfxTex_RenderTarget) && !genMips;
    if (uintView) td.Format = DXGI_FORMAT_R8G8B8A8_TYPELESS;
    std::vector<D3D11_SUBRESOURCE_DATA> init;
    bool haveData = levelData && !genMips;
    if (haveData)
    {
        init.resize(levels);
        uint32_t lw = w;
        for (uint32_t i = 0; i < levels; i++)
        {
            init[i].pSysMem = levelData[i];
            init[i].SysMemPitch = RowPitch(format, lw);
            lw = std::max(1u, lw / 2);
        }
    }
    if (FAILED(g_device->CreateTexture2D(&td, haveData ? init.data() : nullptr, &t->tex)))
    {
        delete t;
        return nullptr;
    }
    // views that read the storage as a given format, over the 2D texture just made
    auto makeShaderResourceView = [t](DXGI_FORMAT viewFormat, UINT mipLevelCount) {
        D3D11_SHADER_RESOURCE_VIEW_DESC description{ .Format = viewFormat, .ViewDimension = D3D11_SRV_DIMENSION_TEXTURE2D };
        description.Texture2D.MipLevels = mipLevelCount;   // from the top level down
        g_device->CreateShaderResourceView(t->tex, &description, &t->srv);
    };
    auto makeRenderTargetView = [t](DXGI_FORMAT viewFormat, ID3D11RenderTargetView** destination) {
        const D3D11_RENDER_TARGET_VIEW_DESC description{ .Format = viewFormat, .ViewDimension = D3D11_RTV_DIMENSION_TEXTURE2D };
        g_device->CreateRenderTargetView(t->tex, &description, destination);   // level 0 is drawn into
    };
    if (format == GfxFormat::Depth32)
    {
        // typeless storage: drawn into as D32_FLOAT, sampled as R32_FLOAT
        if (flags & GfxTex_DepthTarget)
        {
            const D3D11_DEPTH_STENCIL_VIEW_DESC depthStencilViewDescription{
                .Format = DXGI_FORMAT_D32_FLOAT,
                .ViewDimension = D3D11_DSV_DIMENSION_TEXTURE2D,
            };
            g_device->CreateDepthStencilView(t->tex, &depthStencilViewDescription, &t->dsv);
        }
        makeShaderResourceView(DXGI_FORMAT_R32_FLOAT, 1);   // depth is sampled as a single float
    }
    else if (uintView)
    {
        makeShaderResourceView(DXGI_FORMAT_R8G8B8A8_UNORM, levels);
        makeRenderTargetView(DXGI_FORMAT_R8G8B8A8_UNORM, &t->rtv);
        makeRenderTargetView(DXGI_FORMAT_R8G8B8A8_UINT, &t->rtvUint);   // logic-op draws land here
    }
    else
    {
        // the device works the views out from the texture itself
        g_device->CreateShaderResourceView(t->tex, nullptr, &t->srv);
        if (flags & GfxTex_RenderTarget) g_device->CreateRenderTargetView(t->tex, nullptr, &t->rtv);
    }
    if (genMips && levelData && levelData[0])
    {
        g_ctx->UpdateSubresource(t->tex, 0, nullptr, levelData[0], RowPitch(format, w), 0);
        g_ctx->GenerateMips(t->srv);
    }
    return t;
}

// A cube map or 2D array (graphics mods' material textures): one Texture2D with ArraySize
// layers, its subresources in D3D11's order (layer by layer, each with its levels: subresource
// layer * levels + level, which is the order levelData has), and a TextureCube /
// Texture2DArray view of it, the kind the shader declares (Dolphin's DXTexture with
// Texture_CubeMap / Texture_2DArray)
GfxTexture* Gfx_CreateLayered(uint32_t w, uint32_t h, uint32_t levels, uint32_t layers, GfxFormat format, uint32_t flags,
                              const void* const* levelData)
{
    const bool cube = flags & GfxTex_CubeMap;
    if (cube && layers != 6) return nullptr;
    auto* t = new D3DTexture();
    t->w = w;
    t->h = h;
    t->levels = levels;
    t->layers = layers;
    t->format = format;
    t->flags = flags & (GfxTex_CubeMap | GfxTex_Array);   // (sampled only)
    D3D11_TEXTURE2D_DESC td{};
    td.Width = w;
    td.Height = h;
    td.MipLevels = levels;
    td.ArraySize = layers;
    td.Format = ToDxgi(format);
    td.SampleDesc.Count = 1;
    td.Usage = D3D11_USAGE_DEFAULT;
    td.BindFlags = D3D11_BIND_SHADER_RESOURCE;
    td.MiscFlags = cube ? D3D11_RESOURCE_MISC_TEXTURECUBE : 0;
    std::vector<D3D11_SUBRESOURCE_DATA> init((size_t)layers * levels);
    for (uint32_t a = 0; a < layers; a++)
        for (uint32_t i = 0, lw = w; i < levels; i++, lw = std::max(1u, lw / 2))
        {
            init[a * levels + i].pSysMem = levelData[a * levels + i];
            init[a * levels + i].SysMemPitch = RowPitch(format, lw);
        }
    if (FAILED(g_device->CreateTexture2D(&td, init.data(), &t->tex)))
    {
        LOG_ERROR("Direct3D 11: cannot make a {}x{} {} of {} layers", w, h, cube ? "cube map" : "texture array", layers);
        delete t;
        return nullptr;
    }
    D3D11_SHADER_RESOURCE_VIEW_DESC srvd{};
    srvd.Format = td.Format;
    if (cube)
    {
        srvd.ViewDimension = D3D11_SRV_DIMENSION_TEXTURECUBE;
        srvd.TextureCube.MipLevels = levels;
    }
    else
    {
        srvd.ViewDimension = D3D11_SRV_DIMENSION_TEXTURE2DARRAY;
        srvd.Texture2DArray.MipLevels = levels;
        srvd.Texture2DArray.ArraySize = layers;
    }
    if (FAILED(g_device->CreateShaderResourceView(t->tex, &srvd, &t->srv)))
    {
        delete t;
        return nullptr;
    }
    return t;
}

void Gfx_UpdateTexture(GfxTexture* t, const void* data, uint32_t pitch)
{
    g_ctx->UpdateSubresource(D3D(t)->tex, 0, nullptr, data, pitch, 0);
}

void Gfx_UploadLevels(GfxTexture* t, const void* const* levelData, uint32_t levels)
{
    uint32_t lw = t->w;
    for (uint32_t i = 0; i < std::min(levels, t->levels); i++)
    {
        g_ctx->UpdateSubresource(D3D(t)->tex, i, nullptr, levelData[i], RowPitch(t->format, lw), 0);
        lw = std::max(1u, lw / 2);
    }
}

void Gfx_CopyTexture(GfxTexture* dst, uint32_t dx, uint32_t dy, GfxTexture* src, uint32_t sx, uint32_t sy, uint32_t w, uint32_t h)
{
    // (a texture bound as the target can't be read: unbind first, as the old code did)
    if (D3D(src)->rtv == s_curRTV || D3D(src)->dsv == s_curDSV) g_ctx->OMSetRenderTargets(0, nullptr, nullptr);
    if (dx == 0 && dy == 0 && sx == 0 && sy == 0 && w == src->w && h == src->h && w == dst->w && h == dst->h)
        g_ctx->CopyResource(D3D(dst)->tex, D3D(src)->tex);
    else
    {
        D3D11_BOX box{ sx, sy, 0, sx + w, sy + h, 1 };
        g_ctx->CopySubresourceRegion(D3D(dst)->tex, 0, dx, dy, 0, D3D(src)->tex, 0, &box);
    }
}

GfxTexture* Gfx_CreateMultisampled(uint32_t w, uint32_t h, GfxFormat format, uint32_t flags, uint32_t samples)
{
    auto* t = new D3DTexture();
    t->w = w;
    t->h = h;
    t->format = format;
    t->flags = flags;
    t->samples = samples;
    const bool depth = format == GfxFormat::Depth32;
    // storage without a fixed type: the sampled view and the target view each choose how to read it
    // (the depth has a D32 view to draw and an R32 one to read; the colour a UNORM and, with D3D11.1
    // logic ops, a UINT view, as Gfx_CreateTexture's)
    const DXGI_FORMAT storageFormat = depth ? DXGI_FORMAT_R32_TYPELESS : DXGI_FORMAT_R8G8B8A8_TYPELESS;
    const DXGI_FORMAT sampledFormat = depth ? DXGI_FORMAT_R32_FLOAT : DXGI_FORMAT_R8G8B8A8_UNORM;
    const UINT storageBindings =
        static_cast<UINT>(D3D11_BIND_SHADER_RESOURCE) | static_cast<UINT>(depth ? D3D11_BIND_DEPTH_STENCIL : D3D11_BIND_RENDER_TARGET);
    const D3D11_TEXTURE2D_DESC multisampledDescription{
        .Width = w,
        .Height = h,
        .MipLevels = 1,
        .ArraySize = 1,
        .Format = storageFormat,
        .SampleDesc = { .Count = samples, .Quality = 0 },
        .Usage = D3D11_USAGE_DEFAULT,
        .BindFlags = storageBindings,
    };
    if (FAILED(g_device->CreateTexture2D(&multisampledDescription, nullptr, &t->tex)))
    {
        LOG_ERROR("Direct3D 11: device refused a {}x{} multisampled texture of {} samples", w, h, samples);
        delete t;
        return nullptr;
    }

    const D3D11_SHADER_RESOURCE_VIEW_DESC shaderResourceViewDescription{
        .Format = sampledFormat,
        .ViewDimension = D3D11_SRV_DIMENSION_TEXTURE2DMS,
    };
    g_device->CreateShaderResourceView(t->tex, &shaderResourceViewDescription, &t->srv);
    if (depth)
    {
        const D3D11_DEPTH_STENCIL_VIEW_DESC depthStencilViewDescription{
            .Format = DXGI_FORMAT_D32_FLOAT,
            .ViewDimension = D3D11_DSV_DIMENSION_TEXTURE2DMS,
        };
        g_device->CreateDepthStencilView(t->tex, &depthStencilViewDescription, &t->dsv);
    }
    else
    {
        auto makeMultisampledTargetView = [t](DXGI_FORMAT viewFormat, ID3D11RenderTargetView** destination) {
            const D3D11_RENDER_TARGET_VIEW_DESC description{ .Format = viewFormat, .ViewDimension = D3D11_RTV_DIMENSION_TEXTURE2DMS };
            g_device->CreateRenderTargetView(t->tex, &description, destination);
        };
        makeMultisampledTargetView(DXGI_FORMAT_R8G8B8A8_UNORM, &t->rtv);
        // the integer twin only matters where Direct3D 11.1 logic ops exist
        if (s_dev1) makeMultisampledTargetView(DXGI_FORMAT_R8G8B8A8_UINT, &t->rtvUint);
    }
    return t;
}

void Gfx_ResolveTexture(GfxTexture* dst, GfxTexture* src)
{
    // (the hardware's resolve: the samples averaged, as Dolphin's D3D backend ResolveFromTexture)
    if (D3D(src)->rtv == s_curRTV) g_ctx->OMSetRenderTargets(0, nullptr, nullptr);
    g_ctx->ResolveSubresource(D3D(dst)->tex, 0, D3D(src)->tex, 0, DXGI_FORMAT_R8G8B8A8_UNORM);
}

void Gfx_ClearColor(GfxTexture* t, const float rgba[4])
{
    if (D3D(t)->rtv) g_ctx->ClearRenderTargetView(D3D(t)->rtv, rgba);
}

void Gfx_ClearDepth(GfxTexture* t, float depth)
{
    if (D3D(t)->dsv) g_ctx->ClearDepthStencilView(D3D(t)->dsv, D3D11_CLEAR_DEPTH, depth, 0);
}

bool Gfx_ReadTexture(GfxTexture* t, std::vector<uint8_t>& out, uint32_t& pitch)
{
    D3D11_TEXTURE2D_DESC d;
    D3D(t)->tex->GetDesc(&d);
    // same shape and format as the source, but a single level the CPU may read and nothing binds
    D3D11_TEXTURE2D_DESC stagingDescription = d;
    stagingDescription.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
    stagingDescription.Usage = D3D11_USAGE_STAGING;
    stagingDescription.MiscFlags = 0;
    stagingDescription.BindFlags = 0;
    stagingDescription.MipLevels = 1;
    ID3D11Texture2D* st = nullptr;
    if (FAILED(g_device->CreateTexture2D(&stagingDescription, nullptr, &st))) return false;
    D3D11_BOX box{ 0, 0, 0, d.Width, d.Height, 1 };
    g_ctx->CopySubresourceRegion(st, 0, 0, 0, 0, D3D(t)->tex, 0, &box);
    D3D11_MAPPED_SUBRESOURCE m;
    bool ok = SUCCEEDED(g_ctx->Map(st, 0, D3D11_MAP_READ, 0, &m));
    if (ok)
    {
        pitch = m.RowPitch;
        out.assign((const uint8_t*)m.pData, (const uint8_t*)m.pData + (size_t)m.RowPitch * d.Height);
        g_ctx->Unmap(st, 0);
    }
    st->Release();
    return ok;
}

struct Readback : ::GfxReadback
{
    ID3D11Texture2D* stage = nullptr;
    bool mapped = false;
};

GfxReadback* Gfx_CreateReadback(GfxFormat format, uint32_t w, uint32_t h)
{
    auto* r = new Readback();
    const D3D11_TEXTURE2D_DESC readbackDescription{
        .Width = w,
        .Height = h,
        .MipLevels = 1,
        .ArraySize = 1,
        .Format = ToDxgi(format),
        .SampleDesc = { .Count = 1 },
        .Usage = D3D11_USAGE_STAGING,
        .CPUAccessFlags = D3D11_CPU_ACCESS_READ,
    };
    g_device->CreateTexture2D(&readbackDescription, nullptr, &r->stage);   // null on failure; Map checks
    return r;
}

void Gfx_StartReadback(GfxReadback* rb, GfxTexture* src)
{
    auto* r = static_cast<Readback*>(rb);
    if (r->stage) g_ctx->CopyResource(r->stage, D3D(src)->tex);
}

bool Gfx_MapReadback(GfxReadback* rb, const uint8_t*& data, uint32_t& pitch, bool wait)
{
    auto* r = static_cast<Readback*>(rb);
    D3D11_MAPPED_SUBRESOURCE m;
    if (!r->stage || g_ctx->Map(r->stage, 0, D3D11_MAP_READ, wait ? 0 : D3D11_MAP_FLAG_DO_NOT_WAIT, &m) != S_OK) return false;
    data = (const uint8_t*)m.pData;
    pitch = m.RowPitch;
    r->mapped = true;
    return true;
}

void Gfx_UnmapReadback(GfxReadback* rb)
{
    auto* r = static_cast<Readback*>(rb);
    if (r->mapped) g_ctx->Unmap(r->stage, 0);
    r->mapped = false;
}

void Gfx_ReleaseReadback(GfxReadback* rb)
{
    auto* r = static_cast<Readback*>(rb);
    if (r->mapped) g_ctx->Unmap(r->stage, 0);
    if (r->stage) r->stage->Release();   // (D3D11 keeps it until a pending copy is done)
    delete r;
}

// ------------------------------------------------------------ shaders
const char* Gfx_ShaderTag(GfxStage stage) { return stage == GfxStage::Vertex ? "vs_5_0" : "ps_5_0"; }

bool Gfx_CompileShader(GfxStage stage, const std::string& hlsl, const char* entry, std::vector<uint8_t>& code, std::string& error)
{
    // these two flags shape the bytecode, and caches key on the HLSL text only: keep them as they are
    constexpr UINT compileFlags = D3DCOMPILE_OPTIMIZATION_LEVEL2 | D3DCOMPILE_IEEE_STRICTNESS;
    ID3DBlob* blob = nullptr;
    ID3DBlob* err = nullptr;
    const HRESULT hr = D3DCompile(hlsl.data(), hlsl.size(), nullptr, nullptr, nullptr, entry,
                                  gfx_d3d11::Gfx_ShaderTag(stage), compileFlags, 0, &blob, &err);
    if (FAILED(hr))
                            {
        error = std::string(err ? (const char*)err->GetBufferPointer() : "(no message)") +
                " (" + std::to_string((uint32_t)hr) + ")";
        if (err) err->Release();
        return false;
    }
    if (err) err->Release();
    code.assign((const uint8_t*)blob->GetBufferPointer(), (const uint8_t*)blob->GetBufferPointer() + blob->GetBufferSize());
    blob->Release();
    return true;
}

// A DXBC blob is whole: "DXBC" and its total size (offset 24) equal to its size. A program
// closed while writing one left a cut-off file (e.g. exactly 4096 bytes, one write buffer)
// that D3D refused every run, so that shader never drew.
bool Gfx_ShaderCodeValid(GfxStage, const std::vector<uint8_t>& code)
{
    if (code.size() < 32 || memcmp(code.data(), "DXBC", 4) != 0) return false;
    uint32_t total;
    memcpy(&total, code.data() + 24, 4);   // little-endian, as the file is
    return total == code.size();
}

GfxShader* Gfx_CreateShader(GfxStage stage, std::vector<uint8_t>& code)
{
    // Done here, not in Gfx_CompileShader: the shader caches keep the compiler's bytes, and blobs
    // cached under Proton 10.0 by older versions get fixed when they are loaded too
    if (FixDxbcDeclarationOrder(code.data(), code.size()))
    {
        static std::atomic<bool> told{ false };
        if (!told.exchange(true))
            LOG_INFO("Direct3D 11: pixel shader output declarations moved after the inputs (Wine/vkd3d compiler order) for DXVK");
    }
    HRESULT hr;
    void* shader = nullptr;
    if (stage == GfxStage::Vertex)
    {
        ID3D11VertexShader* vs = nullptr;
        hr = g_device->CreateVertexShader(code.data(), code.size(), nullptr, &vs);
        if (SUCCEEDED(hr))
        {
            // its bytecode, for the input layouts LayoutFor makes against it
            std::lock_guard lk(s_vsCodeLock);
            s_vsCode[vs] = code;
        }
        shader = vs;
    }
    else
    {
        ID3D11PixelShader* ps = nullptr;
        hr = g_device->CreatePixelShader(code.data(), code.size(), nullptr, &ps);
        shader = ps;
    }
    if (FAILED(hr) || !shader)
    {
        static std::atomic<int> failures{ 0 };
        if (failures.fetch_add(1) < 20)
            LOG_ERROR("Direct3D 11: {} shader creation failed ({:08x}, {} bytes of bytecode)", stage == GfxStage::Vertex ? "vertex" : "pixel",
                      (uint32_t)hr, code.size());
        return nullptr;
    }
    return (GfxShader*)shader;
}

// ------------------------------------------------------------ drawing
void Gfx_SetRenderTarget(GfxTexture* color, GfxTexture* depth)
{
    s_curRTV = color ? D3D(color)->rtv : nullptr;
    s_curRTVUint = color ? D3D(color)->rtvUint : nullptr;
    s_curDSV = depth ? D3D(depth)->dsv : nullptr;
    g_ctx->OMSetRenderTargets(s_curRTV ? 1 : 0, &s_curRTV, s_curDSV);
}

void Gfx_SetViewport(float x, float y, float w, float h)
{
    s_vp = D3D11_VIEWPORT{ x, y, w, h, s_vp.MinDepth, s_vp.MaxDepth };
    g_ctx->RSSetViewports(1, &s_vp);
}

void Gfx_SetScissor(int x0, int y0, int x1, int y1)
{
    D3D11_RECT r{ x0, y0, std::max(x0, x1), std::max(y0, y1) };
    g_ctx->RSSetScissorRects(1, &r);
}

void Gfx_SetXFMemory(const void* xf, uint32_t)
{
    g_ctx->UpdateSubresource(s_xfBuf, 0, nullptr, xf, 0, 0);
}

void Gfx_DrawIndexed(const GfxDraw& d, const void* vertices, uint32_t vertexBytes, uint32_t stride, const uint32_t* indices,
                     uint32_t indexCount)
{
    // The vertices and indices are appended to ring buffers (NO_OVERWRITE) and the buffers are
    // discarded only when they wrap, so the driver doesn't rename megabytes on every draw
    const uint32_t indexBytes = indexCount * 4;   // 32-bit indices
    EnsureRings(vertexBytes * 4, indexBytes * 4);
    if (!s_vb || !s_ib) return;   // (the buffers could not be made)
    D3D11_MAPPED_SUBRESOURCE m;

    // vertices: at the next multiple of the stride, or from 0 when they don't fit any more
    const UINT step = stride ? stride : 1;
    uint64_t vOff = ((uint64_t)s_vbPos + step - 1) / step * step;
    D3D11_MAP vMap = D3D11_MAP_WRITE_NO_OVERWRITE;
    if (vOff + vertexBytes > s_vbCap)
    {
        vOff = 0;
        vMap = D3D11_MAP_WRITE_DISCARD;
    }
    if (FAILED(g_ctx->Map(s_vb, 0, vMap, 0, &m))) return;
    memcpy((uint8_t*)m.pData + vOff, vertices, vertexBytes);
    g_ctx->Unmap(s_vb, 0);
    s_vbPos = (UINT)(vOff + vertexBytes);

    // indices: the same, without alignment beyond their own
    uint64_t iOff = s_ibPos;
    D3D11_MAP iMap = D3D11_MAP_WRITE_NO_OVERWRITE;
    if (iOff + indexBytes > s_ibCap)
    {
        iOff = 0;
        iMap = D3D11_MAP_WRITE_DISCARD;
    }
    if (FAILED(g_ctx->Map(s_ib, 0, iMap, 0, &m))) return;
    memcpy((uint8_t*)m.pData + iOff, indices, indexBytes);
    g_ctx->Unmap(s_ib, 0);
    s_ibPos = (UINT)(iOff + indexBytes);

    g_ctx->IASetInputLayout(LayoutFor((ID3D11VertexShader*)d.vs, d.vertexMask));
    const UINT vbOffset = (UINT)vOff;
    g_ctx->IASetVertexBuffers(0, 1, &s_vb, &stride, &vbOffset);
    g_ctx->IASetIndexBuffer(s_ib, DXGI_FORMAT_R32_UINT, (UINT)iOff);
    g_ctx->IASetPrimitiveTopology(d.topology == GfxTopology::Triangles ? D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST
                                  : d.topology == GfxTopology::Lines   ? D3D11_PRIMITIVE_TOPOLOGY_LINELIST
                                                                       : D3D11_PRIMITIVE_TOPOLOGY_POINTLIST);
    BindDrawState(d, false);
    // an occlusion query counts this draw only
    ID3D11Query* q = d.query ? static_cast<D3DQuery*>(d.query)->q : nullptr;
    if (q) g_ctx->Begin(q);
    g_ctx->DrawIndexed(indexCount, 0, 0);
    if (q) g_ctx->End(q);
}

void Gfx_DrawQuad(const GfxDraw& d)
{
    // the utility shaders make the corners from the vertex id: no vertex buffer or layout
    constexpr UINT quadVertexCount = 4;
    ID3D11ShaderResourceView* unboundSources[2]{};   // t0 and t1, all null: handed over after the draw
    g_ctx->IASetInputLayout(nullptr);
    g_ctx->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLESTRIP);
    BindDrawState(d, true);
    g_ctx->Draw(quadVertexCount, 0);
    // a copy's sources may be the next draw's target: let go of both slots at once
    g_ctx->PSSetShaderResources(0, static_cast<UINT>(std::size(unboundSources)), unboundSources);
}

void Gfx_Present(GfxTexture* t, float u0, float v0, float u1, float v1, int scale)
{
    Video_Present(D3D(t)->srv, u0, v0, u1, v1, scale);
    // (Video_Present binds the back buffer: the next draws set their target again)
    s_curRTV = nullptr;
    s_curRTVUint = nullptr;
    s_curDSV = nullptr;
}

}   // namespace gfx_d3d11

GFX_BACKEND_TABLE(gfx_d3d11, "d3d11", "Direct3D 11", gfx_d3d11::Probe);
