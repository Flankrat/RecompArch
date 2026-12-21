// SPDX-License-Identifier: GPL-3.0-or-later
// C3e acceptance tests: Direct3D 11 (WARP) rendering. Adapted from the project's harness
// renderer (reference/h6/shader_render.cpp): a 16 x 16 quad grid over a 32 x 32 target, fixed
// deterministic inputs (fixed seeds only). Groups: render (specialised vs ubershader, semantic
// checks with the spec's own arithmetic, golden record / check) and a1 (12.3 A1).
#include "c3e_common.h"

#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <d3d11.h>
#include <d3dcompiler.h>

#include <algorithm>
#include <cmath>
#include <fstream>
#include <iterator>
#include <limits>
#include <random>
#include <unordered_map>

static const UINT S = 32;        // render target size
static const int N = 16;         // quads per side
static const uint32_t kXfWords = 0x380;

template <class T> struct Ref
{
    T* p = nullptr;
    ~Ref() { if (p) p->Release(); }
    T** operator&() { return &p; }
    T* operator->() { return p; }
    operator T*() { return p; }
};

static uint32_t H(uint32_t a, uint32_t b, uint32_t c, uint32_t d)
{
    uint32_t h = 2166136261u;
    for (uint32_t v : { a, b, c, d })
        for (int k = 0; k < 4; k++) h = (h ^ ((v >> (8 * k)) & 255)) * 16777619u;
    h ^= h >> 15; h *= 0x2C1B3C6Du; h ^= h >> 12;
    return h;
}
static float U01(uint32_t h) { return (float)((h >> 8) & 0xFFFF) / 65535.0f; }
static float Sgn(uint32_t h) { return U01(h) * 2.0f - 1.0f; }

// ---------------- vertex data (2.2 formats, every element always present) ----------------
#pragma pack(push, 1)
struct Vtx
{
    float pos[3], nrm[3], bin[3], tan[3];
    uint8_t col0[4], col1[4];
    float tex[8][2];
    uint32_t mtx[3];
};
#pragma pack(pop)

// corner modes for V9: 0 none, 1 line, 2 line taller than wide, 3 point
static std::vector<Vtx> MakeVerts(int corner)
{
    std::vector<Vtx> v(N * N * 6);
    static const int cx[6] = { 0, 1, 0, 0, 1, 1 }, cy[6] = { 0, 0, 1, 1, 0, 1 };
    for (int q = 0; q < N * N; q++)
        for (int c = 0; c < 6; c++)
        {
            int gx = q % N + cx[c], gy = q / N + cy[c];
            Vtx& x = v[q * 6 + c];
            uint32_t g = (uint32_t)(gy * 64 + gx);
            x.pos[0] = -1.0f + 2.0f * gx / N;
            x.pos[1] = -1.0f + 2.0f * gy / N;
            x.pos[2] = 0.25f + 0.5f * U01(H(1, g, 0, 0));
            for (int k = 0; k < 3; k++)
            {
                x.nrm[k] = Sgn(H(2, g, k, 0));
                x.bin[k] = Sgn(H(3, g, k, 0));
                x.tan[k] = Sgn(H(4, g, k, 0));
            }
            for (int k = 0; k < 4; k++)
            {
                x.col0[k] = (uint8_t)(H(5, g, k, 0) >> 8);
                x.col1[k] = (uint8_t)(H(6, g, k, 0) >> 8);
            }
            for (int t = 0; t < 8; t++)
                for (int k = 0; k < 2; k++) x.tex[t][k] = -1.5f + 4.0f * U01(H(7, g, t, k));
            uint32_t b[9];
            for (int i = 0; i < 9; i++) b[i] = (H(8, g, i, 0) >> 8) % 21 * 3;   // rows 0..60, step 3
            x.mtx[0] = b[0] | b[1] << 8 | b[2] << 16 | b[3] << 24;
            x.mtx[1] = b[4] | b[5] << 8 | b[6] << 16 | b[7] << 24;
            uint32_t e = 0;
            if (corner)
            {
                e = (uint32_t)cx[c] | (uint32_t)cy[c] << 1;
                e |= corner == 3 ? 8u : 4u;
                if (corner == 2) e |= 16u;
            }
            x.mtx[2] = b[8] | e << 8;
        }
    return v;
}

// packed XF memory (2.6)
static std::vector<float> MakeXf()
{
    std::vector<float> w(kXfWords, 0.0f);
    for (uint32_t r = 0; r < 64; r++)   // position / texture matrices; rows 50, 53, .. 62 zero (V7.6 zero q)
    {
        float* p = &w[4 * r];
        for (int k = 0; k < 4; k++) p[k] = 0.05f * Sgn(H(20, r, k, 0));
        if (r % 3 == 0) p[0] += 1.0f;
        if (r % 3 == 1) p[1] += 1.0f;
        if (r % 3 == 2)
        {
            if (r >= 48) { for (int k = 0; k < 4; k++) p[k] = 0.0f; }
            else { p[2] += 0.5f; p[3] = -0.75f + 0.05f * Sgn(H(21, r, 0, 0)); }
        }
    }
    for (uint32_t i = 0; i < 0x100; i++)   // normal matrices, 3 words per row (9-word groups near identity)
        w[0x100 + i] = ((i % 9) % 4 == 0 ? 1.0f : 0.0f) + 0.1f * Sgn(H(22, i, 0, 0));
    for (uint32_t r = 0; r < 64; r++)   // post matrices
    {
        float* p = &w[0x200 + 4 * r];
        for (int k = 0; k < 4; k++) p[k] = 0.1f * Sgn(H(23, r, k, 0));
        p[r % 3] += 1.0f;
    }
    for (uint32_t l = 0; l < 8; l++)   // lights
    {
        float* p = &w[0x300 + 16 * l];
        uint32_t col = H(24, l, 0, 0) | 0x20202020u;
        memcpy(&p[3], &col, 4);
        p[4] = 1.0f; p[5] = 0.5f * U01(H(25, l, 0, 0)); p[6] = 0.25f * U01(H(25, l, 1, 0));
        p[7] = 1.0f; p[8] = 0.1f * U01(H(26, l, 0, 0)); p[9] = 0.01f * U01(H(26, l, 1, 0));
        p[10] = 2.0f * Sgn(H(27, l, 0, 0)); p[11] = 2.0f * Sgn(H(27, l, 1, 0)); p[12] = 1.0f + 2.0f * U01(H(27, l, 2, 0));
        float d[3] = { Sgn(H(28, l, 0, 0)), Sgn(H(28, l, 1, 0)), -1.0f };
        float n = std::sqrt(d[0] * d[0] + d[1] * d[1] + d[2] * d[2]);
        for (int k = 0; k < 3; k++) p[13 + k] = d[k] / n;
    }
    return w;
}

// Semantic geometry (FIX1 F3). The grid of MakeVerts gives every vertex its own random position
// matrix (V1/V2), so neighbouring triangles do not tile the target and some pixels stay at the
// clear value; the semantic checks expect every pixel drawn. They use kSemCorner: the same grid with
// every matrix index 0 and an XF copy whose rows 0..2 are exact, (1,0,0,0), (0,1,0,0), (0,0,0,-0.5):
// P = (x, y, -0.5, 1), so the quads tile the whole target and depth is 1 - 0.5 K (V11, V12.1),
// inside [0, 1]. The semantic VS constants have no pixel-centre offset (see SemVS).
static const int kSemCorner = 4;
static std::vector<Vtx> MakeSemVerts()
{
    std::vector<Vtx> v = MakeVerts(0);
    for (auto& x : v) x.mtx[0] = x.mtx[1] = x.mtx[2] = 0;
    return v;
}
static std::vector<float> MakeSemXf()
{
    std::vector<float> w = MakeXf();
    const float rows[3][4] = { { 1, 0, 0, 0 }, { 0, 1, 0, 0 }, { 0, 0, 0, -0.5f } };
    memcpy(&w[0], rows, sizeof rows);
    return w;
}

static const UINT kTexW[8] = { 64, 32, 16, 64, 128, 8, 32, 16 }, kTexH[8] = { 64, 32, 64, 16, 32, 8, 128, 16 };

// ---------------- constants ----------------
static VSConstants BaseVS(bool vround)
{
    VSConstants c;
    memset(&c, 0, sizeof c);
    for (int i = 0; i < 4; i++) c.proj[i][i] = 1.0f;
    c.depth[0] = c.depth[1] = c.depth[2] = c.depth[3] = 1.0f;
    for (int i = 0; i < 16; i++) c.materials[i / 4][i % 4] = (int32_t)(H(30, i, 0, 0) >> 24);
    c.pixelOffset[0] = 1.0f / 32; c.pixelOffset[1] = -1.0f / 32;
    float mc[4] = { 0.3f, 0.6f, 0.9f, 0.5f }, cn[4] = { 0.2f, 0.3f, 0.9f, 0 }, ct[4] = { 0.9f, 0.1f, 0.2f, 0 }, cb[4] = { 0.1f, 0.8f, 0.3f, 0 };
    memcpy(c.missingColor, mc, 16); memcpy(c.cachedNormal, cn, 16); memcpy(c.cachedTangent, ct, 16); memcpy(c.cachedBinormal, cb, 16);
    c.linePt[0] = 32; c.linePt[1] = -32; c.linePt[2] = 2; c.linePt[3] = 3;
    c.linePtTex[0] = 0x55; c.linePtTex[1] = 0xAA; c.linePtTex[2] = 4; c.linePtTex[3] = 8;
    c.vertexRound[0] = vround ? 1.0f : 0.0f; c.vertexRound[1] = 32; c.vertexRound[2] = 32;
    return c;
}
static PSConstants BasePS(const VSKey& vk, const VSConstants& vc)
{
    PSConstants c;
    memset(&c, 0, sizeof c);
    for (int i = 0; i < 16; i++) c.colors[i / 4][i % 4] = (int32_t)(H(31, i, 0, 0) % 1000) - 300;
    for (int i = 0; i < 16; i++) c.konst[i / 4][i % 4] = (int32_t)(H(32, i, 0, 0) >> 24);
    c.alphaRef[0] = 96; c.alphaRef[1] = 160; c.alphaRef[2] = 77;
    for (int m = 0; m < 8; m++) { c.texDim[m][0] = kTexW[m]; c.texDim[m][1] = kTexH[m]; c.texDim[m][2] = kTexW[m]; c.texDim[m][3] = kTexH[m]; }
    for (int s = 0; s < 4; s++) { c.indTexScale[s][0] = s % 3; c.indTexScale[s][1] = (s + 1) % 3; }
    for (int m = 0; m < 6; m++)
    {
        for (int k = 0; k < 3; k++) c.indTexMtx[m][k] = (int32_t)(H(33, m, k, 0) % 601) - 300;
        c.indTexMtx[m][3] = (int32_t)(m % 6) - 2;
    }
    c.zBias[0][0] = 1; c.zBias[0][1] = 256; c.zBias[0][2] = 65536; c.zBias[0][3] = 3; c.zBias[1][3] = 1000;
    c.fogF[0] = 0.75f; c.fogF[1] = 0.1f; c.fogF[2] = 0.0f; c.fogF[3] = (float)S;
    c.fogI[1] = 1 << 20; c.fogI[3] = 10;
    c.fogColor[0] = 200; c.fogColor[1] = 100; c.fogColor[2] = 50;
    for (int i = 0; i < 12; i++) c.fogRange[i / 4][i % 4] = 1.0f + 0.1f * i;
    c.depthParams[0] = 0.0f; c.depthParams[1] = 16777215.0f;
    c.zSlope[0] = 100.0f; c.zSlope[1] = 200.0f; c.zSlope[2] = 1000000.0f;
    c.efbScale[0] = c.efbScale[1] = 1.0f;
    for (int j = 0; j < 4; j++) c.lightChan[j] = vk.chan[j];
    memcpy(c.lightMat, vc.materials, sizeof c.lightMat);
    c.lightMisc[0] = vk.numColorChans;
    for (int m = 0; m < 8; m++)
    {
        c.texMode[m][0] = (int32_t)((m & 3) | ((m >> 1) & 3) << 2 | (m & 1) << 4 | ((m >> 1) & 1) << 5 | ((m >> 2) & 1) << 6 | ((m * 5 >> 2) & 1) << 7);
        c.texMode[m][1] = (m - 4) * 4;
        c.texMode[m][2] = 0;
        c.texMode[m][3] = 64;
    }
    return c;
}

// ---------------- device ----------------
struct Gpu
{
    bool ok = false;
    Ref<ID3D11Device> dev;
    Ref<ID3D11DeviceContext> ctx;
    Ref<ID3D11Texture2D> rt0f, rt0u, rt1, depth, st0, st1, std;
    Ref<ID3D11RenderTargetView> rtv0f, rtv0u, rtv1;
    Ref<ID3D11DepthStencilView> dsv;
    Ref<ID3D11DepthStencilState> dss;
    Ref<ID3D11RasterizerState> rs;
    Ref<ID3D11SamplerState> samp;
    std::vector<ID3D11ShaderResourceView*> tex;
    Ref<ID3D11Buffer> xfBuf, xfSemBuf;
    Ref<ID3D11ShaderResourceView> xf, xfSem;
    Ref<ID3D11Buffer> vb[5];   // corner modes 0..3 (V9) and kSemCorner
};
static Gpu* g_gpu;

static bool InitGpu()
{
    if (g_gpu) return g_gpu->ok;
    g_gpu = new Gpu;
    Gpu& g = *g_gpu;
    D3D_FEATURE_LEVEL fl = D3D_FEATURE_LEVEL_11_0;
    if (FAILED(D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_WARP, nullptr, 0, &fl, 1, D3D11_SDK_VERSION, &g.dev, nullptr, &g.ctx))) return false;
    auto tex2d = [&](DXGI_FORMAT f, UINT bind, D3D11_USAGE u, UINT cpu, ID3D11Texture2D** t) {
        D3D11_TEXTURE2D_DESC d{ S, S, 1, 1, f, { 1, 0 }, u, bind, cpu, 0 };
        return SUCCEEDED(g.dev->CreateTexture2D(&d, nullptr, t));
    };
    bool ok = tex2d(DXGI_FORMAT_R8G8B8A8_UNORM, D3D11_BIND_RENDER_TARGET, D3D11_USAGE_DEFAULT, 0, &g.rt0f) &&
              tex2d(DXGI_FORMAT_R8G8B8A8_UINT, D3D11_BIND_RENDER_TARGET, D3D11_USAGE_DEFAULT, 0, &g.rt0u) &&
              tex2d(DXGI_FORMAT_R8G8B8A8_UNORM, D3D11_BIND_RENDER_TARGET, D3D11_USAGE_DEFAULT, 0, &g.rt1) &&
              tex2d(DXGI_FORMAT_D32_FLOAT, D3D11_BIND_DEPTH_STENCIL, D3D11_USAGE_DEFAULT, 0, &g.depth) &&
              tex2d(DXGI_FORMAT_R8G8B8A8_TYPELESS, 0, D3D11_USAGE_STAGING, D3D11_CPU_ACCESS_READ, &g.st0) &&
              tex2d(DXGI_FORMAT_R8G8B8A8_UNORM, 0, D3D11_USAGE_STAGING, D3D11_CPU_ACCESS_READ, &g.st1) &&
              tex2d(DXGI_FORMAT_D32_FLOAT, 0, D3D11_USAGE_STAGING, D3D11_CPU_ACCESS_READ, &g.std);
    if (!ok) return false;
    g.dev->CreateRenderTargetView(g.rt0f, nullptr, &g.rtv0f);
    g.dev->CreateRenderTargetView(g.rt0u, nullptr, &g.rtv0u);
    g.dev->CreateRenderTargetView(g.rt1, nullptr, &g.rtv1);
    g.dev->CreateDepthStencilView(g.depth, nullptr, &g.dsv);
    D3D11_DEPTH_STENCIL_DESC dd{};
    dd.DepthEnable = TRUE;
    dd.DepthWriteMask = D3D11_DEPTH_WRITE_MASK_ALL;
    dd.DepthFunc = D3D11_COMPARISON_ALWAYS;
    g.dev->CreateDepthStencilState(&dd, &g.dss);
    D3D11_RASTERIZER_DESC rd{};
    rd.FillMode = D3D11_FILL_SOLID;
    rd.CullMode = D3D11_CULL_NONE;
    rd.DepthClipEnable = TRUE;
    g.dev->CreateRasterizerState(&rd, &g.rs);
    D3D11_SAMPLER_DESC sd{};
    sd.Filter = D3D11_FILTER_MIN_MAG_MIP_POINT;
    sd.AddressU = sd.AddressV = sd.AddressW = D3D11_TEXTURE_ADDRESS_WRAP;
    sd.MaxLOD = D3D11_FLOAT32_MAX;
    g.dev->CreateSamplerState(&sd, &g.samp);
    for (int m = 0; m < 8; m++)
    {
        std::vector<uint32_t> px(kTexW[m] * kTexH[m]);
        for (UINT i = 0; i < px.size(); i++) px[i] = H(40, m, i, 0);
        D3D11_TEXTURE2D_DESC td{ kTexW[m], kTexH[m], 1, 1, DXGI_FORMAT_R8G8B8A8_UNORM, { 1, 0 }, D3D11_USAGE_DEFAULT, D3D11_BIND_SHADER_RESOURCE, 0, 0 };
        D3D11_SUBRESOURCE_DATA init{ px.data(), kTexW[m] * 4, 0 };
        Ref<ID3D11Texture2D> t;
        ID3D11ShaderResourceView* v = nullptr;
        if (FAILED(g.dev->CreateTexture2D(&td, &init, &t)) || FAILED(g.dev->CreateShaderResourceView(t, nullptr, &v))) return false;
        g.tex.push_back(v);
    }
    std::vector<float> xf = MakeXf();
    D3D11_BUFFER_DESC bd{ (UINT)(xf.size() * 4), D3D11_USAGE_DEFAULT, D3D11_BIND_SHADER_RESOURCE, 0, 0, 0 };
    D3D11_SUBRESOURCE_DATA xi{ xf.data(), 0, 0 };
    if (FAILED(g.dev->CreateBuffer(&bd, &xi, &g.xfBuf))) return false;
    D3D11_SHADER_RESOURCE_VIEW_DESC sv{};
    sv.Format = DXGI_FORMAT_R32_FLOAT;
    sv.ViewDimension = D3D11_SRV_DIMENSION_BUFFER;
    sv.Buffer.NumElements = (UINT)xf.size();
    if (FAILED(g.dev->CreateShaderResourceView(g.xfBuf, &sv, &g.xf))) return false;
    std::vector<float> xs = MakeSemXf();
    D3D11_SUBRESOURCE_DATA xsi{ xs.data(), 0, 0 };
    if (FAILED(g.dev->CreateBuffer(&bd, &xsi, &g.xfSemBuf))) return false;
    if (FAILED(g.dev->CreateShaderResourceView(g.xfSemBuf, &sv, &g.xfSem))) return false;
    for (int c = 0; c < 5; c++)
    {
        std::vector<Vtx> v = c == kSemCorner ? MakeSemVerts() : MakeVerts(c);
        D3D11_BUFFER_DESC vd{ (UINT)(v.size() * sizeof(Vtx)), D3D11_USAGE_DEFAULT, D3D11_BIND_VERTEX_BUFFER, 0, 0, 0 };
        D3D11_SUBRESOURCE_DATA vi{ v.data(), 0, 0 };
        if (FAILED(g.dev->CreateBuffer(&vd, &vi, &g.vb[c]))) return false;
    }
    g.ok = true;
    return true;
}

static const D3D11_INPUT_ELEMENT_DESC kLayout[] = {
    { "POSITION", 0, DXGI_FORMAT_R32G32B32_FLOAT, 0, offsetof(Vtx, pos), D3D11_INPUT_PER_VERTEX_DATA, 0 },
    { "NORMAL", 0, DXGI_FORMAT_R32G32B32_FLOAT, 0, offsetof(Vtx, nrm), D3D11_INPUT_PER_VERTEX_DATA, 0 },
    { "BINORMAL", 0, DXGI_FORMAT_R32G32B32_FLOAT, 0, offsetof(Vtx, bin), D3D11_INPUT_PER_VERTEX_DATA, 0 },
    { "TANGENT", 0, DXGI_FORMAT_R32G32B32_FLOAT, 0, offsetof(Vtx, tan), D3D11_INPUT_PER_VERTEX_DATA, 0 },
    { "COLOR", 0, DXGI_FORMAT_R8G8B8A8_UNORM, 0, offsetof(Vtx, col0), D3D11_INPUT_PER_VERTEX_DATA, 0 },
    { "COLOR", 1, DXGI_FORMAT_R8G8B8A8_UNORM, 0, offsetof(Vtx, col1), D3D11_INPUT_PER_VERTEX_DATA, 0 },
    { "TEXCOORD", 0, DXGI_FORMAT_R32G32_FLOAT, 0, offsetof(Vtx, tex[0]), D3D11_INPUT_PER_VERTEX_DATA, 0 },
    { "TEXCOORD", 1, DXGI_FORMAT_R32G32_FLOAT, 0, offsetof(Vtx, tex[1]), D3D11_INPUT_PER_VERTEX_DATA, 0 },
    { "TEXCOORD", 2, DXGI_FORMAT_R32G32_FLOAT, 0, offsetof(Vtx, tex[2]), D3D11_INPUT_PER_VERTEX_DATA, 0 },
    { "TEXCOORD", 3, DXGI_FORMAT_R32G32_FLOAT, 0, offsetof(Vtx, tex[3]), D3D11_INPUT_PER_VERTEX_DATA, 0 },
    { "TEXCOORD", 4, DXGI_FORMAT_R32G32_FLOAT, 0, offsetof(Vtx, tex[4]), D3D11_INPUT_PER_VERTEX_DATA, 0 },
    { "TEXCOORD", 5, DXGI_FORMAT_R32G32_FLOAT, 0, offsetof(Vtx, tex[5]), D3D11_INPUT_PER_VERTEX_DATA, 0 },
    { "TEXCOORD", 6, DXGI_FORMAT_R32G32_FLOAT, 0, offsetof(Vtx, tex[6]), D3D11_INPUT_PER_VERTEX_DATA, 0 },
    { "TEXCOORD", 7, DXGI_FORMAT_R32G32_FLOAT, 0, offsetof(Vtx, tex[7]), D3D11_INPUT_PER_VERTEX_DATA, 0 },
    { "BLENDINDICES", 0, DXGI_FORMAT_R32G32B32_UINT, 0, offsetof(Vtx, mtx), D3D11_INPUT_PER_VERTEX_DATA, 0 },
};

struct Out
{
    std::string status = "not-run";   // "ok" or what failed (with return codes only)
    std::vector<uint8_t> rt0, rt1;
    std::vector<float> depth;
};

static const float kClear[4] = { 0.25f, 0.5f, 0.75f, 1.0f };
static const UINT kClearU[4] = { 7, 8, 9, 10 };

// Draw inputs a pinned check (follow-up T1 / T2) swaps in for one draw: its own vertex buffer (vb,
// in place of the corner mode's buffer; the XF copy still follows the corner argument) and its own
// texture for map 0 (tex0). Null: the shared resources. Set and cleared on the main thread only.
struct DrawOverride
{
    ID3D11Buffer* vb = nullptr;
    ID3D11ShaderResourceView* tex0 = nullptr;
    ID3D11ShaderResourceView* xf = nullptr;   // the packed XF memory in place of the corner mode's copy
};
static DrawOverride g_ovr;

static void Draw(const std::vector<uint8_t>& vs, const std::vector<uint8_t>& ps, const void* vcb, UINT vcbSize, const void* pcb,
                 UINT pcbSize, bool uintRT, int corner, Out& o)
{
    Gpu& g = *g_gpu;
    Ref<ID3D11VertexShader> v;
    Ref<ID3D11PixelShader> p;
    Ref<ID3D11InputLayout> il;
    HRESULT hr;
    if (FAILED(hr = g.dev->CreateVertexShader(vs.data(), vs.size(), nullptr, &v))) { o.status = Fmt("create-vs 0x%08lx", (unsigned long)hr); return; }
    if (FAILED(hr = g.dev->CreatePixelShader(ps.data(), ps.size(), nullptr, &p))) { o.status = Fmt("create-ps 0x%08lx", (unsigned long)hr); return; }
    if (FAILED(hr = g.dev->CreateInputLayout(kLayout, (UINT)std::size(kLayout), vs.data(), vs.size(), &il))) { o.status = Fmt("input-layout 0x%08lx", (unsigned long)hr); return; }
    Ref<ID3D11Buffer> cv, cp;
    D3D11_BUFFER_DESC bd{ (vcbSize + 15) & ~15u, D3D11_USAGE_DEFAULT, D3D11_BIND_CONSTANT_BUFFER, 0, 0, 0 };
    D3D11_SUBRESOURCE_DATA iv{ vcb, 0, 0 };
    g.dev->CreateBuffer(&bd, &iv, &cv);
    bd.ByteWidth = (pcbSize + 15) & ~15u;
    D3D11_SUBRESOURCE_DATA ip{ pcb, 0, 0 };
    g.dev->CreateBuffer(&bd, &ip, &cp);
    auto* ctx = g.ctx.p;
    ctx->ClearState();
    ID3D11RenderTargetView* rtv0 = uintRT ? g.rtv0u.p : g.rtv0f.p;
    if (uintRT)
    {
        float cu[4] = { (float)kClearU[0], (float)kClearU[1], (float)kClearU[2], (float)kClearU[3] };
        ctx->ClearRenderTargetView(rtv0, cu);
    }
    else ctx->ClearRenderTargetView(rtv0, kClear);
    ctx->ClearRenderTargetView(g.rtv1, kClear);
    ctx->ClearDepthStencilView(g.dsv, D3D11_CLEAR_DEPTH, 1.0f, 0);
    ID3D11RenderTargetView* rtvs[2] = { rtv0, g.rtv1.p };
    ctx->OMSetRenderTargets(2, rtvs, g.dsv);
    ctx->OMSetDepthStencilState(g.dss, 0);
    ctx->RSSetState(g.rs);
    D3D11_VIEWPORT vp{ 0, 0, (float)S, (float)S, 0, 1 };
    ctx->RSSetViewports(1, &vp);
    ctx->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
    ctx->IASetInputLayout(il);
    ID3D11Buffer* vbs[1] = { g_ovr.vb ? g_ovr.vb : g.vb[corner].p };
    UINT stride = sizeof(Vtx), off = 0;
    ctx->IASetVertexBuffers(0, 1, vbs, &stride, &off);
    ctx->VSSetShader(v, nullptr, 0);
    ctx->PSSetShader(p, nullptr, 0);
    ID3D11Buffer* b = cv.p;
    ctx->VSSetConstantBuffers(0, 1, &b);
    b = cp.p;
    ctx->PSSetConstantBuffers(0, 1, &b);
    ID3D11ShaderResourceView* x = g_ovr.xf ? g_ovr.xf : corner == kSemCorner ? g.xfSem.p : g.xf.p;
    ctx->VSSetShaderResources(0, 1, &x);
    ID3D11ShaderResourceView* srv[8];
    for (int m = 0; m < 8; m++) srv[m] = g.tex[m];
    if (g_ovr.tex0) srv[0] = g_ovr.tex0;
    ctx->PSSetShaderResources(0, 8, srv);
    ctx->PSSetShaderResources(8, 1, &x);
    ID3D11SamplerState* ss[8];
    for (auto& s : ss) s = g.samp.p;
    ctx->PSSetSamplers(0, 8, ss);
    ctx->Draw(N * N * 6, 0);
    ctx->CopyResource(g.st0, uintRT ? g.rt0u.p : g.rt0f.p);
    ctx->CopyResource(g.st1, g.rt1);
    ctx->CopyResource(g.std, g.depth);
    auto read = [&](ID3D11Texture2D* t, std::vector<uint8_t>& dst) {
        D3D11_MAPPED_SUBRESOURCE m{};
        if (FAILED(ctx->Map(t, 0, D3D11_MAP_READ, 0, &m))) return false;
        dst.resize(S * S * 4);
        for (UINT y = 0; y < S; y++) memcpy(&dst[y * S * 4], (uint8_t*)m.pData + (size_t)y * m.RowPitch, S * 4);
        ctx->Unmap(t, 0);
        return true;
    };
    std::vector<uint8_t> d;
    if (!read(g.st0, o.rt0) || !read(g.st1, o.rt1) || !read(g.std, d)) { o.status = "map-failed"; return; }
    o.depth.resize(S * S);
    memcpy(o.depth.data(), d.data(), d.size());
    o.status = "ok";
}

// ---------------- a pair: generate (under the current setting), compile (cached), draw ----------------
// --vkd3d-render (follow-up T3): while s_vkRender is set (main thread only), the pairs are compiled
// by vkd3d-shader to DXBC (the HLSL -> DXBC step of the Vulkan / OpenGL / Android path) and that
// DXBC is drawn on the same WARP device, so its pixels can be compared with the D3DCompile draw.
// Its own cache keyed like CachedD3D's; a failed compile keeps the vkd3d return code in the status.
static bool s_vkRender = false;
static std::mutex s_vkCacheM;
static std::unordered_map<uint64_t, std::pair<long, std::vector<uint8_t>>> s_vkCache;
static size_t s_vkCacheBytes = 0;
static void CachedVk(const std::string& src, bool pixel, std::vector<uint8_t>& code, long& hr)
{
    uint64_t key = TextHash(src) * 2 + (pixel ? 1 : 0);
    {
        std::lock_guard<std::mutex> l(s_vkCacheM);
        auto it = s_vkCache.find(key);
        if (it != s_vkCache.end()) { hr = it->second.first; code = it->second.second; return; }
    }
    int rc = g_vkd3d.CompileHlsl(src, pixel, code);
    hr = rc >= 0 ? 0 : (long)(0x80000000u | (uint32_t)(-rc & 0xFFFF));
    std::lock_guard<std::mutex> l(s_vkCacheM);
    if (s_vkCacheBytes < (400u << 20)) { s_vkCache[key] = { hr, code }; s_vkCacheBytes += code.size() + 64; }
}
struct Shader { std::string label; std::vector<uint8_t> code; long hr = 0; bool genOk = true; };
static void CompileText(const std::string& src, bool pixel, Shader& s)
{
    if (s_vkRender) { s.label = "vk-" + s.label; CachedVk(src, pixel, s.code, s.hr); }
    else CachedD3D(src, pixel, s.code, s.hr);
}
static Shader SpecVS(const VSKey& k) { Shader s{ "vs" }; std::string t = GenVS(k, s.genOk); if (s.genOk) CompileText(t, false, s); return s; }
static Shader SpecPS(const PSKey& k) { Shader s{ "ps" }; std::string t = GenPS(k, s.genOk); if (s.genOk) CompileText(t, true, s); return s; }
static Shader UberVS() { Shader s{ "ubervs" }; CompileText(GenerateUberVertexShader(), false, s); return s; }
static Shader UberPS() { Shader s{ "uberps" }; CompileText(GenerateUberPixelShader(), true, s); return s; }
static std::string ShaderStatus(const Shader& s)
{
    if (!s.genOk) return s.label + "-generate-threw";
    if (FAILED(s.hr)) return Fmt("%s-compile 0x%08lx", s.label.c_str(), (unsigned long)s.hr);
    return "";
}

enum PairKind { kSpecSpec, kUberVSSpecPS, kSpecVSUberPS, kUberUber };
static Out RenderPair(PairKind kind, const VSKey& vk, const PSKey& pk, int corner, bool vround, const VSConstants* vcOverride = nullptr,
                      const PSConstants* pcOverride = nullptr)
{
    Out o;
    bool uv = kind == kUberVSSpecPS || kind == kUberUber, up = kind == kSpecVSUberPS || kind == kUberUber;
    Shader v = uv ? UberVS() : SpecVS(vk);
    Shader p = up ? UberPS() : SpecPS(pk);
    std::string st = ShaderStatus(v);
    if (st.empty()) st = ShaderStatus(p);
    if (!st.empty()) { o.status = st; return o; }
    UberVSConstants uvc;
    memset(&uvc, 0, sizeof uvc);
    uvc.base = vcOverride ? *vcOverride : BaseVS(vround);
    UberPSConstants upc;
    memset(&upc, 0, sizeof upc);
    upc.base = pcOverride ? *pcOverride : BasePS(vk, uvc.base);
    if (uv) Uber_FillVS(uvc.u, vk);
    if (up) Uber_FillPS(upc.u, pk);
    bool uintRT = !up && (pk.flags & PSF_UINT_OUT);
    Draw(v.code, p.code, &uvc, uv ? sizeof(UberVSConstants) : sizeof(VSConstants), &upc, up ? sizeof(UberPSConstants) : sizeof(PSConstants), uintRT,
         corner, o);
    return o;
}

static uint64_t PixHash(const Out& o)
{
    uint64_t h = 1469598103934665603ull;
    auto mix = [&](const void* p, size_t n) { for (size_t i = 0; i < n; i++) h = (h ^ ((const uint8_t*)p)[i]) * 1099511628211ull; };
    mix(o.status.data(), o.status.size());
    mix(o.rt0.data(), o.rt0.size());
    mix(o.rt1.data(), o.rt1.size());
    mix(o.depth.data(), o.depth.size() * 4);
    return h;
}

// first difference of two outputs, "" when equal
static std::string Diff(const Out& a, const Out& b, bool depth, const char* an, const char* bn)
{
    if (a.status != b.status) return Fmt("%s status %s, %s status %s", an, a.status.c_str(), bn, b.status.c_str());
    if (a.status != "ok") return "";
    for (int t = 0; t < 2; t++)
    {
        const auto& x = t ? a.rt1 : a.rt0;
        const auto& y = t ? b.rt1 : b.rt0;
        for (UINT i = 0; i < S * S; i++)
            if (memcmp(&x[4 * i], &y[4 * i], 4))
            {
                size_t n = 0;
                for (UINT j = 0; j < S * S; j++) n += memcmp(&x[4 * j], &y[4 * j], 4) != 0;
                return Fmt("target %d pixel (%u,%u): %s %u,%u,%u,%u vs %s %u,%u,%u,%u (%zu pixels differ)", t, i % S, i / S, an, x[4 * i], x[4 * i + 1],
                           x[4 * i + 2], x[4 * i + 3], bn, y[4 * i], y[4 * i + 1], y[4 * i + 2], y[4 * i + 3], n);
            }
    }
    if (depth)
        for (UINT i = 0; i < S * S; i++)
            if (memcmp(&a.depth[i], &b.depth[i], 4))
                return Fmt("depth pixel (%u,%u): %s %.9g vs %s %.9g", i % S, i / S, an, a.depth[i], bn, b.depth[i]);
    return "";
}

// ---------------- cases ----------------
struct Case
{
    std::string name;
    Setting set;
    VSKey vk;
    PSKey pk;
    int corner = 0;
    bool vround = false;
    bool vsCheck = false;      // true: spec VS vs uber VS (spec PS both); false: spec PS vs uber PS (spec VS both)
    std::string goldenOnly;    // non-empty: why (12.3) the uber comparison is not made
};

static bool IndPastTexgens(const PSKey& k)
{
    for (uint32_t s = 0; s < IndStagesOf(k); s++)
        if (((k.indOrder >> (6 * s + 3)) & 7) >= TexGensOf(k)) return true;
    return false;
}

// newOnly = false: every case except those on A5 keys; true: only the cases on A5 keys
// (NewOnlyVS / NewOnlyPS, addendum 2), judged on the key as rendered
static std::vector<Case> BuildCases(bool newOnly)
{
    std::vector<Case> cs;
    const VSKey dv = DisplayVSKey();
    size_t vStride = g_opt.quick ? 16 : 1, pStride = g_opt.quick ? 64 : 1, sStride = g_opt.quick ? 4 : 1;
    auto addPS = [&](const std::string& n, PSKey k, const Setting& s0) {
        if (NewOnlyPS(k) != newOnly) return;
        Case c;
        c.set = s0;
        if (k.flags & PSF_PIXEL_LIGHTING) c.set.pl = true;   // 2.3: such keys are used only with g_pixelLighting on
        if (c.set.pl) k.flags |= PSF_PIXEL_LIGHTING;
        c.name = n + "@" + c.set.Name();
        c.vk = dv;
        c.pk = k;
        if (k.flags & PSF_UINT_OUT) c.goldenOnly = "12.3: the ubershader has no integer output";
        else if (k.flags & PSF_MANUAL_SAMPLING) c.goldenOnly = "12.3: the ubershader has no manual sampling";
        else if ((k.flags & PSF_EARLY_Z) && !k.perPixelDepth && AlphaTestPretest(k.alphaFunc) == 0)
            c.goldenOnly = "12.3: the ubershader always evaluates the alpha test (spec omits it with early depth)";
        else if (IndPastTexgens(k)) c.goldenOnly = "12.3: indirect coordinate past the texgen count (ubershader gives zero)";
        // (round 1 also skipped PSF_DITHER / PSF_LOGIC_HELP / PSF_ZFREEZE here; addendum 2 A4: the
        // ubershader gets the flags in u_misc2.z and must agree, so those keys are compared again)
        cs.push_back(c);
    };
    auto addVS = [&](const std::string& n, const VSKey& k, const Setting& s, int corner, bool vround) {
        if (NewOnlyVS(k) != newOnly) return;
        Case c;
        c.set = s;
        c.name = n + "@" + s.Name() + (corner ? Fmt(".corner%d", corner) : "") + (vround ? ".vround" : "");
        c.vk = k;
        c.pk = DisplayPSKey(TexGensOf(k));
        if (s.pl) c.pk.flags |= PSF_PIXEL_LIGHTING;
        c.corner = corner;
        c.vround = vround;
        c.vsCheck = true;
        cs.push_back(c);
    };
    const Setting base = DefaultSetting(), all = AllOnSetting();
    for (size_t i = 0; i < g_psList.size(); i += pStride) addPS(g_psList[i].name, g_psList[i].k, base);
    for (size_t i = 0; i < g_vsList.size(); i += vStride) addVS(g_vsList[i].name, g_vsList[i].k, base, 0, false);
    auto sps = SyntheticPS();
    auto svs = SyntheticVS();
    for (size_t i = 0; i < sps.size(); i += sStride) addPS(sps[i].name, sps[i].k, base);
    for (size_t i = 0; i < svs.size(); i += sStride) addVS(svs[i].name, svs[i].k, base, 0, false);
    // V9 lines and points, V12.4 vertex rounding
    for (int c = 1; c <= 3; c++) addVS("syn.V9.display", dv, base, c, false);
    addVS("syn.V12.4.display", dv, base, 0, true);
    addVS("syn.V9/V12.4.display", dv, all, 3, true);
    // the all-on setting (pixel lighting, clip distance, scalar mask, centroid) for a share
    size_t aStride = g_opt.quick ? 8 : 4;
    for (size_t i = 0; i < g_psList.size(); i += pStride * aStride) addPS(g_psList[i].name, g_psList[i].k, all);
    for (size_t i = 0; i < g_vsList.size(); i += vStride * aStride) addVS(g_vsList[i].name, g_vsList[i].k, all, 0, false);
    for (size_t i = 0; i < sps.size(); i += sStride * aStride) addPS(sps[i].name, sps[i].k, all);
    for (size_t i = 0; i < svs.size(); i += sStride * aStride) addVS(svs[i].name, svs[i].k, all, 0, false);
    return cs;
}

// ---------------- golden files ----------------
static std::string SafeName(const std::string& n)
{
    std::string s;
    for (char c : n) s += (isalnum((unsigned char)c) || c == '.' || c == '-' || c == '_') ? c : '_';
    return s;
}
static void PutOut(std::ofstream& f, const Out& o)
{
    uint32_t n = (uint32_t)o.status.size();
    f.write((const char*)&n, 4);
    f.write(o.status.data(), n);
    uint32_t ok = o.status == "ok";
    f.write((const char*)&ok, 4);
    if (ok)
    {
        f.write((const char*)o.rt0.data(), o.rt0.size());
        f.write((const char*)o.rt1.data(), o.rt1.size());
        f.write((const char*)o.depth.data(), o.depth.size() * 4);
    }
}
static bool GetOut(std::ifstream& f, Out& o)
{
    uint32_t n = 0, ok = 0;
    if (!f.read((char*)&n, 4) || n > 256) return false;
    o.status.resize(n);
    f.read(&o.status[0], n);
    f.read((char*)&ok, 4);
    if (ok)
    {
        o.rt0.resize(S * S * 4);
        o.rt1.resize(S * S * 4);
        o.depth.resize(S * S);
        f.read((char*)o.rt0.data(), o.rt0.size());
        f.read((char*)o.rt1.data(), o.rt1.size());
        f.read((char*)o.depth.data(), o.depth.size() * 4);
    }
    return (bool)f;
}

// ---------------- semantic checks with the spec's own arithmetic ----------------
static int Fr(int i) { static const int f[8] = { 255, 223, 191, 159, 128, 96, 64, 32 }; return f[i & 7]; }
static void KonstOf(const PSConstants& c, uint32_t cs, uint32_t as, int out[4])
{
    int k = cs & 3;
    if (cs < 8) out[0] = out[1] = out[2] = Fr(cs);
    else if (cs < 12) out[0] = out[1] = out[2] = 0;
    else if (cs < 16) { out[0] = c.konst[k][0]; out[1] = c.konst[k][1]; out[2] = c.konst[k][2]; }
    else out[0] = out[1] = out[2] = c.konst[k][(cs - 16) / 4];   // .rrr .ggg .bbb .aaa
    int ka = as & 3;
    if (as < 8) out[3] = Fr(as);
    else if (as < 16) out[3] = 0;
    else out[3] = c.konst[ka][(as - 16) / 4];
}
// P11 - P13 for stages whose texture and raster values are zero (G = 0, channel 7)
static void TevModel(const PSKey& k, const PSConstants& c, int prev[4])
{
    int reg[4][4];
    memcpy(reg, c.colors, sizeof reg);
    for (uint32_t n = 0; n < k.numTevStages; n++)
    {
        uint32_t ks = k.ksel[n / 2];
        uint32_t csel = (n & 1) ? (ks >> 14) & 31 : (ks >> 4) & 31, asel = (n & 1) ? (ks >> 19) & 31 : (ks >> 9) & 31;
        int kon[4];
        KonstOf(c, csel, asel, kon);
        uint32_t cc = k.colorComb[n], ac = k.alphaComb[n];
        auto cin = [&](uint32_t s, int comp) -> int {
            switch (s)
            {
            case 0: return reg[0][comp]; case 1: return reg[0][3]; case 2: return reg[1][comp]; case 3: return reg[1][3];
            case 4: return reg[2][comp]; case 5: return reg[2][3]; case 6: return reg[3][comp]; case 7: return reg[3][3];
            case 12: return 255; case 13: return 128; case 14: return kon[comp]; default: return 0;   // 8..11 TEX / RAS: 0, 15: 0
            }
        };
        auto ain = [&](uint32_t s) -> int {
            switch (s) { case 0: return reg[0][3]; case 1: return reg[1][3]; case 2: return reg[2][3]; case 3: return reg[3][3]; case 6: return kon[3]; default: return 0; }
        };
        int A[4], B[4], C[4], D[4];
        for (int i = 0; i < 3; i++)
        {
            A[i] = cin((cc >> 12) & 15, i) & 255; B[i] = cin((cc >> 8) & 15, i) & 255; C[i] = cin((cc >> 4) & 15, i) & 255; D[i] = cin(cc & 15, i);
        }
        A[3] = ain((ac >> 13) & 7) & 255; B[3] = ain((ac >> 10) & 7) & 255; C[3] = ain((ac >> 7) & 7) & 255; D[3] = ain((ac >> 4) & 7);
        auto comb = [&](uint32_t w, int i0, int i1, int res[4]) {
            uint32_t bias = (w >> 16) & 3, op = (w >> 18) & 1, clamp = (w >> 19) & 1, scale = (w >> 20) & 3;
            for (int i = i0; i < i1; i++)
            {
                int r;
                if (bias != 3)
                {
                    int Bv = bias == 1 ? 128 : bias == 2 ? -128 : 0, sl = scale == 1 ? 1 : scale == 2 ? 2 : 0;
                    int X = (D[i] + Bv) << sl;
                    int Y = ((A[i] << 8) + (B[i] - A[i]) * (C[i] + (C[i] >> 7))) << sl;
                    if (scale != 3) Y += op ? 127 : 128;
                    Y >>= 8;
                    r = op ? X - Y : X + Y;
                    if (scale == 3) r >>= 1;
                }
                else
                {
                    bool hit;
                    auto cmp = [&](int a, int b) { return op ? a == b : a > b; };
                    if (scale == 0) hit = cmp(A[0], B[0]);
                    else if (scale == 1) hit = cmp(A[0] + 256 * A[1], B[0] + 256 * B[1]);
                    else if (scale == 2) hit = cmp(A[0] + 256 * A[1] + 65536 * A[2], B[0] + 256 * B[1] + 65536 * B[2]);
                    else hit = cmp(A[i], B[i]);
                    r = D[i] + (hit ? C[i] : 0);
                }
                res[i] = clamp ? std::clamp(r, 0, 255) : std::clamp(r, -1024, 1023);
            }
        };
        int res[4];
        comb(cc, 0, 3, res);
        comb(ac, 3, 4, res);
        uint32_t cd = (cc >> 22) & 3, ad = (ac >> 22) & 3;
        for (int i = 0; i < 3; i++) reg[cd][i] = res[i];
        reg[ad][3] = res[3];
    }
    for (int i = 0; i < 4; i++) prev[i] = reg[0][i] & 255;
}
static bool AlphaCmp(int a, int ref, uint32_t c)
{
    switch (c & 7) { case 0: return false; case 1: return a < ref; case 2: return a == ref; case 3: return a <= ref; case 4: return a > ref;
                     case 5: return a != ref; case 6: return a >= ref; default: return true; }
}
static uint8_t Unorm(float f) { return (uint8_t)std::lround(std::min(std::max(f, 0.0f), 1.0f) * 255.0f); }

static PSKey SemKey()
{
    PSKey k;
    memset(&k, 0, sizeof k);
    k.numTevStages = 1;
    k.colorComb[0] = 15 | 15 << 4 | 15 << 8 | 15 << 12;   // d a b c zero
    k.alphaComb[0] = 7 << 4 | 7 << 7 | 7 << 10 | 7 << 13;
    k.tevOrder[0] = 7 << 7 | 7 << 19;                    // raster channel zero
    k.alphaFunc = 7 | 7 << 3;
    return k;
}

struct Expect { std::vector<uint8_t> rt0, rt1; std::vector<float> depth; bool hasDepth = false; };
static const uint8_t kClearB[4] = { 64, 128, 191, 255 };
static const uint8_t kClearUB[4] = { 7, 8, 9, 10 };
// uintTarget: target 0 is the integer target (clear 7,8,9,10). FIX1 F3 guard: a pixel that holds
// the clear value of its target where a drawn value is expected is reported as "not drawn" (with
// the number of such pixels), not as a value mismatch.
static std::string CompareExpect(const Out& o, const Expect& e, bool uintTarget)
{
    if (o.status != "ok") return "render " + o.status;
    for (int t = 0; t < 2; t++)
    {
        const auto& x = t ? o.rt1 : o.rt0;
        const auto& y = t ? e.rt1 : e.rt0;
        const uint8_t* clr = (t == 0 && uintTarget) ? kClearUB : kClearB;
        size_t notDrawn = 0;
        UINT first = S * S;
        for (UINT i = 0; i < S * S; i++)
            if (memcmp(&x[4 * i], &y[4 * i], 4) && !memcmp(&x[4 * i], clr, 4) && memcmp(&y[4 * i], clr, 4))
            {
                if (!notDrawn) first = i;
                notDrawn++;
            }
        if (notDrawn)
            return Fmt("target %d pixel (%u,%u): not drawn (holds the clear value %u,%u,%u,%u; want %u,%u,%u,%u); %zu of %u pixels not drawn", t,
                       first % S, first / S, clr[0], clr[1], clr[2], clr[3], y[4 * first], y[4 * first + 1], y[4 * first + 2], y[4 * first + 3],
                       notDrawn, S * S);
        for (UINT i = 0; i < S * S; i++)
            if (memcmp(&x[4 * i], &y[4 * i], 4))
                return Fmt("target %d pixel (%u,%u): got %u,%u,%u,%u want %u,%u,%u,%u", t, i % S, i / S, x[4 * i], x[4 * i + 1], x[4 * i + 2], x[4 * i + 3],
                           y[4 * i], y[4 * i + 1], y[4 * i + 2], y[4 * i + 3]);
    }
    if (e.hasDepth)
        for (UINT i = 0; i < S * S; i++)
            if (memcmp(&o.depth[i], &e.depth[i], 4)) return Fmt("depth pixel (%u,%u): got %.9g want %.9g", i % S, i / S, o.depth[i], e.depth[i]);
    return "";
}
static Expect Uniform(const uint8_t c0[4], const uint8_t c1[4])
{
    Expect e;
    e.rt0.resize(S * S * 4);
    e.rt1.resize(S * S * 4);
    for (UINT i = 0; i < S * S; i++) { memcpy(&e.rt0[4 * i], c0, 4); memcpy(&e.rt1[4 * i], c1, 4); }
    return e;
}

// the final colour stage of P15, P21/P22 for one PREV value
static void OutBytes(const PSKey& k, const PSConstants& c, int prev[4], uint8_t o0[4], uint8_t o1[4])
{
    if (prev[3] == 1) prev[3] = 0;   // P15
    int aout = k.dstAlphaEnable ? c.alphaRef[2] : prev[3];
    if (k.flags & PSF_UINT_OUT)
    {
        int V[4] = { prev[0], prev[1], prev[2], aout };
        for (int i = 0; i < 4; i++) { if (k.pixelFormat == 1) V[i] = (V[i] & 0xFC) | (V[i] >> 6); o0[i] = (uint8_t)(V[i] & 255); }
    }
    else if (k.pixelFormat == 1)
    {
        for (int i = 0; i < 3; i++) o0[i] = Unorm((float)(prev[i] >> 2) / 63.0f);
        o0[3] = Unorm((float)(aout >> 2) / 63.0f);
    }
    else
    {
        for (int i = 0; i < 3; i++) o0[i] = Unorm((float)prev[i] / 255.0f);
        o0[3] = Unorm((float)aout / 255.0f);
    }
    o1[0] = o1[1] = o1[2] = 0;
    o1[3] = Unorm((float)prev[3] / 255.0f);
}

// semantic VS constants: BaseVS without the pixel-centre offset, so the quads of kSemCorner cover
// the 32 x 32 target exactly (V12.3 adds pixelOffset * w)
static VSConstants SemVS()
{
    VSConstants c = BaseVS(false);
    for (float& f : c.pixelOffset) f = 0.0f;
    return c;
}

// Specialised pair (FlatVSKey VS + key PS) and, with alsoUber, the ubershader pair filled for the
// same keys, on the semantic geometry. FlatVSKey's VS outputs SV_Position, COLOR0, COLOR1,
// TEXCOORD8 (2.3, G = 0, no pixel lighting / clip distance in the default setting); the semantic
// keys have G = 0 and no PSF_PIXEL_LIGHTING, so the pixel inputs are the same list (D3D11 links by
// register order and drops a draw whose linkage does not match). Depth test ALWAYS with writes,
// no culling, no blending, viewport 32 x 32 at (0,0), no scissor (Draw).
static void SemCheck(const std::string& id, const PSKey& k, const PSConstants& pc, const Expect& e, bool alsoUber, Agg& agg)
{
    VSKey fv = FlatVSKey();
    VSConstants vc = SemVS();
    Out o = RenderPair(kSpecSpec, fv, k, kSemCorner, false, &vc, &pc);
    std::string d = CompareExpect(o, e, (k.flags & PSF_UINT_OUT) != 0);
    agg.Add(d.empty(), id + " specialised: " + d + " " + KeyDesc(k));
    if (alsoUber)
    {
        Out u = RenderPair(kUberUber, fv, k, kSemCorner, false, &vc, &pc);
        // the ubershader always writes SV_Depth (12.3); its depth is compared only where the
        // expectation has one (a key with perPixelDepth, P16)
        std::string du = CompareExpect(u, e, false);
        agg.Add(du.empty(), id + " ubershader: " + du + " " + KeyDesc(k));
    }
}

static void SemanticChecks()
{
    const Setting base = DefaultSetting();
    base.Apply();
    VSConstants vc = BaseVS(false);
    std::mt19937 r(0xC3E5E4u);
    // P3 / P10 / P11 / P12 / P13 / P15 / P22: two random stages, constants only
    {
        Agg a("P11/P12/P13");
        int n = g_opt.quick ? 24 : 96;
        for (int i = 0; i < n; i++)
        {
            PSKey k = SemKey();
            k.numTevStages = 2;
            static const uint32_t cs[] = { 0, 1, 2, 3, 4, 5, 6, 7, 8, 10, 12, 13, 14, 15 };
            static const uint32_t as[] = { 0, 1, 2, 3, 4, 5, 6, 7 };
            for (uint32_t s = 0; s < 2; s++)
            {
                uint32_t a_ = cs[r() % 14], b_ = cs[r() % 14], c_ = cs[r() % 14], d_ = cs[r() % 14];
                uint32_t bias = r() % 4, op = r() % 2, cl = r() % 2, sc = r() % 4, dest = s == 1 ? 0 : r() % 4;
                k.colorComb[s] = d_ | c_ << 4 | b_ << 8 | a_ << 12 | bias << 16 | op << 18 | cl << 19 | sc << 20 | dest << 22;
                uint32_t aa = as[r() % 8], ab = as[r() % 8], acc = as[r() % 8], ad = as[r() % 8];
                bias = r() % 4; op = r() % 2; cl = r() % 2; sc = r() % 4; dest = s == 1 ? 0 : r() % 4;
                k.alphaComb[s] = ad << 4 | acc << 7 | ab << 10 | aa << 13 | bias << 16 | op << 18 | cl << 19 | sc << 20 | dest << 22;
            }
            k.ksel[0] = (r() % 32) << 4 | (r() % 32) << 9 | (r() % 32) << 14 | (r() % 32) << 19;
            PSConstants pc = BasePS(FlatVSKey(), vc);
            for (int j = 0; j < 16; j++) pc.colors[j / 4][j % 4] = (int32_t)(r() % 2048) - 1024;
            for (int j = 0; j < 16; j++) pc.konst[j / 4][j % 4] = (int32_t)(r() % 256);
            int prev[4];
            TevModel(k, pc, prev);
            uint8_t o0[4], o1[4];
            OutBytes(k, pc, prev, o0, o1);
            SemCheck(Fmt("case %d", i), k, pc, Uniform(o0, o1), true, a);
        }
        a.Emit();
    }
    // P14.2 / P15: alpha test with a constant alpha; early depth omits a never-passing test
    {
        Agg a("P14.2/P15");
        for (int i = 0; i < (g_opt.quick ? 16 : 48); i++)
        {
            PSKey k = SemKey();
            k.colorComb[0] = 2 | 15 << 4 | 15 << 8 | 15 << 12;      // d = C0.rgb
            k.alphaComb[0] = 1 << 4 | 7 << 7 | 7 << 10 | 7 << 13;   // d = C0.a
            k.alphaFunc = i < 8 ? (uint32_t)(i * 9 + (i & 1) * 64) : (r() & 255);
            bool early = i % 5 == 4;
            if (early) k.flags |= PSF_EARLY_Z;
            PSConstants pc = BasePS(FlatVSKey(), vc);
            int alpha = i % 7 == 0 ? 1 : (int)(r() % 256);
            pc.colors[1][0] = 10; pc.colors[1][1] = 200; pc.colors[1][2] = 33; pc.colors[1][3] = alpha;
            pc.alphaRef[0] = (int32_t)(r() % 256);
            pc.alphaRef[1] = i % 3 == 0 ? alpha : (int32_t)(r() % 256);
            int pre = RefAlphaPretest(k.alphaFunc);
            bool emitted = !(pre == 1 || (pre == 0 && early));
            bool p0 = AlphaCmp(alpha, pc.alphaRef[0], k.alphaFunc), p1 = AlphaCmp(alpha, pc.alphaRef[1], k.alphaFunc >> 3);
            uint32_t lg = (k.alphaFunc >> 6) & 3;
            bool pass = lg == 0 ? (p0 && p1) : lg == 1 ? (p0 || p1) : lg == 2 ? (p0 != p1) : (p0 == p1);
            if (!emitted) pass = true;
            int prev[4] = { 10, 200, 33, alpha };
            uint8_t o0[4], o1[4];
            OutBytes(k, pc, prev, o0, o1);
            Expect e = pass ? Uniform(o0, o1) : Uniform(kClearB, kClearB);
            SemCheck(Fmt("alphaFunc 0x%02x early %d alpha %d refs %d,%d", k.alphaFunc, early, alpha, pc.alphaRef[0], pc.alphaRef[1]), k, pc, e,
                     !early, a);
        }
        a.Emit();
    }
    // P21 / P22: formats, destination alpha, integer output
    {
        Agg a("P21/P22");
        for (uint32_t pf : { 0u, 1u, 2u })
            for (uint32_t da = 0; da < 2; da++)
                for (uint32_t ui = 0; ui < 2; ui++)
                {
                    if (da && pf != 1) continue;
                    PSKey k = SemKey();
                    k.colorComb[0] = 2 | 15 << 4 | 15 << 8 | 15 << 12;
                    k.alphaComb[0] = 1 << 4 | 7 << 7 | 7 << 10 | 7 << 13;
                    k.pixelFormat = pf;
                    k.dstAlphaEnable = da;
                    if (ui) k.flags |= PSF_UINT_OUT;
                    PSConstants pc = BasePS(FlatVSKey(), vc);
                    int prev[4] = { 0xC7, 0x3D, 0xFF, 0x82 };
                    for (int j = 0; j < 4; j++) pc.colors[1][j] = prev[j];
                    pc.alphaRef[2] = 0x5B;
                    uint8_t o0[4], o1[4];
                    OutBytes(k, pc, prev, o0, o1);
                    SemCheck(Fmt("format %u dst %u uint %u", pf, da, ui), k, pc, Uniform(o0, o1), !ui, a);
                }
        a.Emit();
    }
    // P20: logic-op help
    {
        Agg a("P20");
        for (uint32_t op = 0; op < 16; op++)
        {
            PSKey k = SemKey();
            k.colorComb[0] = 2 | 15 << 4 | 15 << 8 | 15 << 12;
            k.alphaComb[0] = 1 << 4 | 7 << 7 | 7 << 10 | 7 << 13;
            k.flags |= PSF_LOGIC_HELP | op << PSF_LOGIC_SHIFT;
            PSConstants pc = BasePS(FlatVSKey(), vc);
            int prev[4] = { 0x12, 0xE0, 0x7F, 0x90 };
            for (int j = 0; j < 4; j++) pc.colors[1][j] = prev[j];
            if (op == 0 || op == 5) for (int& x : prev) x = 0;
            else if (op == 12) for (int& x : prev) x ^= 255;
            else if (op == 15 || op == 10) for (int& x : prev) x = 255;
            uint8_t o0[4], o1[4];
            OutBytes(k, pc, prev, o0, o1);
            SemCheck(Fmt("logic op %u", op), k, pc, Uniform(o0, o1), true, a);   // A4: both kinds
        }
        a.Emit();
    }
    // P18: dither (RGBA6), per pixel
    {
        Agg a("P18");
        PSKey k = SemKey();
        k.colorComb[0] = 2 | 15 << 4 | 15 << 8 | 15 << 12;
        k.alphaComb[0] = 1 << 4 | 7 << 7 | 7 << 10 | 7 << 13;
        k.pixelFormat = 1;
        k.flags |= PSF_DITHER;
        PSConstants pc = BasePS(FlatVSKey(), vc);
        int base4[4] = { 0x41, 0xC2, 0xFE, 0x80 };
        for (int j = 0; j < 4; j++) pc.colors[1][j] = base4[j];
        Expect e;
        e.rt0.resize(S * S * 4);
        e.rt1.resize(S * S * 4);
        for (UINT y = 0; y < S; y++)
            for (UINT x = 0; x < S; x++)
            {
                int prev[4];
                memcpy(prev, base4, sizeof prev);
                int dx = x & 1, dy = y & 1;
                for (int i = 0; i < 3; i++) prev[i] = (prev[i] - (prev[i] >> 6)) + (dx ^ dy) * 2 + dy;
                OutBytes(k, pc, prev, &e.rt0[4 * (y * S + x)], &e.rt1[4 * (y * S + x)]);
            }
        SemCheck("dither", k, pc, e, true, a);   // A4: both kinds
        a.Emit();
    }
    // P16 / P17 / P19: z freeze depth, clamp, linear fog with exactly representable values
    {
        Agg a("P16/P17");
        struct Z { float dzdx, dzdy, z0; };
        for (Z z : { Z{ 2048.0f, 65536.0f, 1000.75f }, Z{ 0, 0, -5000.5f }, Z{ 0, 0, 2.0e7f }, Z{ -4096.0f, 1024.0f, 300000.25f } })
        {
            PSKey k = SemKey();
            k.colorComb[0] = 2 | 15 << 4 | 15 << 8 | 15 << 12;
            k.alphaComb[0] = 1 << 4 | 7 << 7 | 7 << 10 | 7 << 13;
            k.flags |= PSF_ZFREEZE;
            k.perPixelDepth = 1;
            PSConstants pc = BasePS(FlatVSKey(), vc);
            int prev[4] = { 9, 99, 199, 255 };
            for (int j = 0; j < 4; j++) pc.colors[1][j] = prev[j];
            pc.zSlope[0] = z.dzdx; pc.zSlope[1] = z.dzdy; pc.zSlope[2] = z.z0;
            uint8_t o0[4], o1[4];
            OutBytes(k, pc, prev, o0, o1);
            Expect e = Uniform(o0, o1);
            e.hasDepth = true;
            e.depth.resize(S * S);
            for (UINT y = 0; y < S; y++)
                for (UINT x = 0; x < S; x++)
                {
                    float sx = (x + 0.5f) * pc.efbScale[0], sy = (y + 0.5f) * pc.efbScale[1];
                    int Z = (int)((pc.zSlope[2] + pc.zSlope[0] * sx) + pc.zSlope[1] * sy);
                    Z = std::clamp(Z, 0, 16777215);
                    e.depth[y * S + x] = (float)Z / 16777216.0f;
                }
            SemCheck(Fmt("zfreeze %g %g %g", z.dzdx, z.dzdy, z.z0), k, pc, e, true, a);   // A4: both kinds
        }
        a.Emit();
    }
    {
        Agg a("P19.linear");
        struct F { uint32_t proj; float A, C; int z0; int B, shift; };
        for (F f : { F{ 0, 1.0f, 15.25f, 5000, 1 << 20, 31 }, F{ 0, 1.0f, 17.0f, 5000, 1 << 20, 31 }, F{ 0, 0.5f, 0.0f, 1 << 22, 1 << 21, 2 },
                     F{ 1, 1.0f, 0.25f, 1 << 23, 0, 0 }, F{ 1, 1.0f, -1.0f, 1 << 23, 0, 0 }, F{ 1, 2.0f, 0.875f, 1 << 22, 0, 0 } })
            for (uint32_t fn : { 2u, 3u })
            {
                PSKey k = SemKey();
                k.colorComb[0] = 2 | 15 << 4 | 15 << 8 | 15 << 12;
                k.alphaComb[0] = 1 << 4 | 7 << 7 | 7 << 10 | 7 << 13;
                k.flags |= PSF_ZFREEZE;
                k.perPixelDepth = 1;
                k.fogType = fn | f.proj << 3;
                PSConstants pc = BasePS(FlatVSKey(), vc);
                int prev[4] = { 20, 120, 220, 255 };
                for (int j = 0; j < 4; j++) pc.colors[1][j] = prev[j];
                pc.zSlope[0] = pc.zSlope[1] = 0;
                pc.zSlope[2] = (float)f.z0;
                pc.fogF[0] = f.A; pc.fogF[1] = f.C;
                pc.fogI[1] = f.B; pc.fogI[3] = f.shift;
                int Z = f.z0;
                float ze = f.proj ? (f.A * (float)Z) / 16777216.0f : (f.A * 16777216.0f) / (float)(f.B - (Z >> f.shift));
                float fr = std::clamp(ze - f.C, 0.0f, 1.0f);
                int i = (int)std::nearbyint(fr * 256.0f);
                for (int c = 0; c < 3; c++) prev[c] = (prev[c] * (256 - i) + pc.fogColor[c] * i) >> 8;
                uint8_t o0[4], o1[4];
                OutBytes(k, pc, prev, o0, o1);
                SemCheck(Fmt("fog %u proj %u A %g C %g Z %d", fn, f.proj, f.A, f.C, Z), k, pc, Uniform(o0, o1), true, a);   // fog with z freeze: both kinds (A4)
            }
        a.Emit();
    }
}

// section 7 vs P24: manual nearest sampling (repeat, no mips, texDim = texture size) equals the
// normal path. New build only (addendum 2 A5: the old build cannot compile manual sampling).
static void ManualSamplingCheck()
{
    DefaultSetting().Apply();
    {
        Agg a("newonly/M2-M6/P24.nearest");
        for (uint32_t ind = 0; ind < 2; ind++)
        {
            PSKey k = DisplayPSKey(8);
            if (ind)
            {
                k.numIndStages = 1;
                k.indOrder = 2 | 1 << 3;
                k.tevInd[1] = 0 | 1 << 2 | 1 << 9;   // bt 0, ITF_5, matrix 0
            }
            VSKey dv = DisplayVSKey();
            VSConstants v = BaseVS(false);
            PSConstants pc = BasePS(dv, v);
            for (int m = 0; m < 8; m++) { pc.texMode[m][0] = 1 | 1 << 2; pc.texMode[m][1] = 0; pc.texMode[m][2] = 0; pc.texMode[m][3] = 0; }
            Out n = RenderPair(kSpecSpec, dv, k, 0, false, &v, &pc);
            PSKey km = k;
            km.flags |= PSF_MANUAL_SAMPLING;
            Out m = RenderPair(kSpecSpec, dv, km, 0, false, &v, &pc);
            std::string d = Diff(m, n, true, "manual", "normal");
            a.Add(d.empty() && n.status == "ok", Fmt("indirect %u: ", ind) + (d.empty() ? n.status : d));
        }
        a.Emit();
    }
}

// ======================= pinned edge cases (follow-up T1 / T2) =======================
// Behaviours the key-list renders never reach (found by the C3e reviews' mutants). Each check holds
// its own expectation: the spec's arithmetic, or a second render the spec makes equal (or moved by
// a known number of pixels), plus the ubershader pair where the ubershader has the behaviour, and a
// vacuity guard where a pass could otherwise mean the edge input did not change the picture. They
// need no golden record.

static ID3D11Buffer* NewVB(const std::vector<Vtx>& v)
{
    ID3D11Buffer* b = nullptr;
    D3D11_BUFFER_DESC vd{ (UINT)(v.size() * sizeof(Vtx)), D3D11_USAGE_DEFAULT, D3D11_BIND_VERTEX_BUFFER, 0, 0, 0 };
    D3D11_SUBRESOURCE_DATA vi{ v.data(), 0, 0 };
    return SUCCEEDED(g_gpu->dev->CreateBuffer(&vd, &vi, &b)) ? b : nullptr;
}
// RenderPair with the check's own vertex buffer (corner picks the XF copy: kSemCorner or 0)
static Out RenderVB(ID3D11Buffer* vb, PairKind kind, const VSKey& vk, const PSKey& pk, int corner, const VSConstants* vc,
                    const PSConstants* pc)
{
    if (!vb) { Out o; o.status = "vertex-buffer-failed"; return o; }
    g_ovr.vb = vb;
    Out o = RenderPair(kind, vk, pk, corner, false, vc, pc);
    g_ovr.vb = nullptr;
    return o;
}
// "" when b is a moved dx columns to the right: b(x + dx, y) == a(x, y) on both targets and the
// depth, and b's first dx columns hold the clear values (colour and depth 1.0)
static std::string ShiftDiff(const Out& a, const Out& b, int dx)
{
    if (a.status != "ok" || b.status != "ok") return "render " + a.status + " / " + b.status;
    for (UINT y = 0; y < S; y++)
        for (UINT x = 0; x < S; x++)
        {
            UINT i = y * S + x;
            bool clear = (int)x < dx;
            const uint8_t* w0 = clear ? kClearB : &a.rt0[4 * (i - dx)];
            const uint8_t* w1 = clear ? kClearB : &a.rt1[4 * (i - dx)];
            float wd = clear ? 1.0f : a.depth[i - dx];
            if (memcmp(&b.rt0[4 * i], w0, 4) || memcmp(&b.rt1[4 * i], w1, 4) || memcmp(&b.depth[i], &wd, 4))
                return Fmt("pixel (%u,%u) of the moved render: target 0 %u,%u,%u,%u depth %.9g, want %u,%u,%u,%u depth %.9g (%s)", x, y, b.rt0[4 * i],
                           b.rt0[4 * i + 1], b.rt0[4 * i + 2], b.rt0[4 * i + 3], b.depth[i], w0[0], w0[1], w0[2], w0[3], wd,
                           clear ? "an uncovered column" : Fmt("pixel (%u,%u) unmoved", x - dx, y).c_str());
        }
    return "";
}
// pixels whose depth lies strictly between lo and hi
static size_t DepthCount(const Out& o, float lo, float hi)
{
    size_t n = 0;
    if (o.status == "ok")
        for (float d : o.depth) n += d > lo && d < hi;
    return n;
}
// every pixel written (depth below the clear 1.0)
static bool AllDrawn(const Out& o) { return o.status == "ok" && DepthCount(o, -1.0f, 1.0f) == (size_t)S * S; }

// V3: no VC_NRM, lit channels, cachedNormal (0,0,0): the normal is (0,0,1) (OLD-DIFFERS D1)
static void PinV3()
{
    Agg a("V3.cached-normal-zero");
    VSKey vk = DisplayVSKey();
    vk.components &= ~VC_NRM_;
    PSKey pk = DisplayPSKey(TexGensOf(vk));
    VSConstants zero = BaseVS(false), unit = zero, side = zero;
    const float z4[4] = { 0, 0, 0, 0 }, u4[4] = { 0, 0, 1, 0 }, s4[4] = { 0, 1, 0, 0 };
    memcpy(zero.cachedNormal, z4, 16);
    memcpy(unit.cachedNormal, u4, 16);
    memcpy(side.cachedNormal, s4, 16);
    PSConstants pc = BasePS(vk, zero);
    Out rz = RenderPair(kSpecSpec, vk, pk, 0, false, &zero, &pc), ru = RenderPair(kSpecSpec, vk, pk, 0, false, &unit, &pc);
    Out rs = RenderPair(kSpecSpec, vk, pk, 0, false, &side, &pc), uz = RenderPair(kUberVSSpecPS, vk, pk, 0, false, &zero, &pc);
    std::string d = Diff(rz, ru, true, "cached (0,0,0)", "cached (0,0,1)");
    a.Add(d.empty() && rz.status == "ok", "specialised: " + (d.empty() ? rz.status : d));
    d = Diff(rz, uz, true, "specialised", "ubershader");
    a.Add(d.empty(), "cached normal (0,0,0): " + d);
    a.Add(rs.status == "ok" && !Diff(rs, ru, true, "", "").empty(),
          "vacuity: cached normal (0,1,0) renders as (0,0,1), so the lit colours do not show the normal");
    a.Emit();
}

// V7.2: input form 1 (ABC1) from the raw tangent (row 3); a NaN in the source's z becomes 1.0
static void PinV72()
{
    Agg a("V7.2.nan-source-z");
    VSKey vk = DisplayVSKey();
    vk.texMtxInfo[0] = 1u << 2 | 3u << 7;   // regular, ST, input form 1, source row 3 (TANGENT, VC_NBT set)
    PSKey pk = DisplayPSKey(TexGensOf(vk));
    VSConstants vc = BaseVS(false);
    PSConstants pc = BasePS(vk, vc);
    auto withZ = [](float z) {
        std::vector<Vtx> v = MakeVerts(0);
        for (auto& x : v) x.tan[2] = z;
        return NewVB(v);
    };
    ID3D11Buffer* bn = withZ(std::numeric_limits<float>::quiet_NaN());
    ID3D11Buffer* b1 = withZ(1.0f);
    ID3D11Buffer* b0 = withZ(0.0f);
    Out rn = RenderVB(bn, kSpecSpec, vk, pk, 0, &vc, &pc), r1 = RenderVB(b1, kSpecSpec, vk, pk, 0, &vc, &pc);
    Out r0 = RenderVB(b0, kSpecSpec, vk, pk, 0, &vc, &pc), un = RenderVB(bn, kUberVSSpecPS, vk, pk, 0, &vc, &pc);
    std::string d = Diff(rn, r1, true, "z NaN", "z 1.0");
    a.Add(d.empty() && rn.status == "ok", "specialised: " + (d.empty() ? rn.status : d));
    d = Diff(rn, un, true, "specialised", "ubershader");
    a.Add(d.empty(), "z NaN: " + d);
    a.Add(r0.status == "ok" && !Diff(r0, r1, true, "", "").empty(), "vacuity: source z 0.0 renders as z 1.0, so texgen 0 does not show s.z");
    for (ID3D11Buffer* b : { bn, b1, b0 })
        if (b) b->Release();
    a.Emit();
}

// V11: clip distances on, part of the grid beyond GX's far plane (z' > 0): the second distance -z'
// removes it. Depth mapping 0.5 w + 0.5 z' (V12.1) keeps those pixels inside D3D's depth range, so
// only the clip distance can remove them; the depth target holds the rasterised depth (no SV_Depth).
static void PinV11()
{
    Agg a("V11.clip-distance-far-plane");
    VSKey vk = DisplayVSKey();
    PSKey pk = DisplayPSKey(TexGensOf(vk));
    pk.perPixelDepth = 0;
    VSConstants vc = BaseVS(false);
    vc.proj[2][3] = 0.5f;   // C.z = P.z + 0.5
    vc.depth[0] = vc.depth[1] = 0.5f;
    PSConstants pc = BasePS(vk, vc);
    Setting cd = DefaultSetting();
    cd.cd = true;
    cd.Apply();
    Out on = RenderPair(kSpecSpec, vk, pk, 0, false, &vc, &pc), onU = RenderPair(kUberVSSpecPS, vk, pk, 0, false, &vc, &pc);
    DefaultSetting().Apply();
    Out off = RenderPair(kSpecSpec, vk, pk, 0, false, &vc, &pc);
    size_t kept = DepthCount(on, 0.5f + 1e-5f, 1.0f), drawn = DepthCount(on, -1.0f, 0.5f), beyond = DepthCount(off, 0.5f + 1e-3f, 1.0f);
    a.Add(on.status == "ok" && kept == 0, Fmt("specialised (%s): %zu pixels beyond the far plane (depth > 0.5) kept with clip distances on",
                                              on.status.c_str(), kept));
    std::string d = Diff(on, onU, true, "specialised", "ubershader");
    a.Add(d.empty(), "clip distances on: " + d);
    a.Add(beyond >= 8 && drawn >= 8, Fmt("vacuity: %zu pixels beyond the far plane without clip distances, %zu drawn with them (want 8 or more each)",
                                         beyond, drawn));
    a.Emit();
}

// V12.4: vertexRound.x = 1 at w = 2: no rounding (only w == 1 exactly is rounded)
static void PinV124()
{
    Agg a("V12.4.vertex-round-w2");
    VSKey vk = DisplayVSKey();
    PSKey pk = DisplayPSKey(TexGensOf(vk));
    auto consts = [](bool round, float w) {
        VSConstants c = BaseVS(round);
        c.vertexRound[1] = c.vertexRound[2] = 8.0f;   // a coarse grid (h = 4), so rounding would move vertices visibly
        c.proj[3][3] = w;                             // C.w = w
        return c;
    };
    VSConstants r2 = consts(true, 2.0f), n2 = consts(false, 2.0f), r1 = consts(true, 1.0f), n1 = consts(false, 1.0f);
    PSConstants pc = BasePS(vk, r2);
    Out a2 = RenderPair(kSpecSpec, vk, pk, 0, false, &r2, &pc), b2 = RenderPair(kSpecSpec, vk, pk, 0, false, &n2, &pc);
    Out u2 = RenderPair(kUberVSSpecPS, vk, pk, 0, false, &r2, &pc);
    Out a1 = RenderPair(kSpecSpec, vk, pk, 0, false, &r1, &pc), b1 = RenderPair(kSpecSpec, vk, pk, 0, false, &n1, &pc);
    std::string d = Diff(a2, b2, true, "rounding on", "rounding off");
    a.Add(d.empty() && a2.status == "ok", "specialised, w = 2: " + (d.empty() ? a2.status : d));
    d = Diff(a2, u2, true, "specialised", "ubershader");
    a.Add(d.empty(), "w = 2, rounding on: " + d);
    a.Add(a1.status == "ok" && !Diff(a1, b1, true, "", "").empty(), "vacuity: at w = 1 rounding on renders as rounding off");
    a.Emit();
}

// V12.5 stereo offset and V12.3 pixel offset times w, on the semantic grid (exact positions, every
// pixel drawn): each offset moves the whole picture by exactly 2 pixels (one grid quad). The picture
// is each quad's own vertex colour (the same COLOR0 on its six vertices, channel 0 unlit with the
// vertex colour as material, P8 raster colour out), so interpolation is exact wherever the quad lands
// (interpolated texture coordinates can round differently at a moved position).
static void PinV12Offsets()
{
    VSKey vk;
    memset(&vk, 0, sizeof vk);
    vk.components = VC_COL0_;
    vk.chan[0] = vk.chan[2] = 1;   // material from the vertex colour, lighting off
    vk.numColorChans = 1;
    PSKey pk = SemKey();
    pk.colorComb[0] = 10 | 15 << 4 | 15 << 8 | 15 << 12;   // d = raster colour
    pk.alphaComb[0] = 5 << 4 | 7 << 7 | 7 << 10 | 7 << 13;   // d = raster alpha
    pk.tevOrder[0] = 0;                                    // raster channel 0 (COLOR0)
    pk.ksel[0] = 0u | 1u << 2;                             // swap table 0: R G B A
    pk.ksel[1] = 2u | 3u << 2;
    std::vector<Vtx> verts = MakeSemVerts();
    for (int q = 0; q < N * N; q++)
        for (int c = 1; c < 6; c++) memcpy(verts[q * 6 + c].col0, verts[q * 6].col0, 4);
    ID3D11Buffer* vb = NewVB(verts);
    {
        Agg a("V12.5.stereo-offset");
        VSConstants v0 = SemVS(), v1 = v0;
        v1.pixelOffset[2] = 0.25f;   // x += 0.25 * (w - 0.5) = 0.125 clip units = 2 pixels at w = 1
        v1.pixelOffset[3] = 0.5f;
        PSConstants pc = BasePS(vk, v0);
        Out r0 = RenderVB(vb, kSpecSpec, vk, pk, kSemCorner, &v0, &pc), r1 = RenderVB(vb, kSpecSpec, vk, pk, kSemCorner, &v1, &pc);
        Out u1 = RenderVB(vb, kUberVSSpecPS, vk, pk, kSemCorner, &v1, &pc);
        a.Add(AllDrawn(r0), "vacuity: the unmoved render does not cover the target (" + r0.status + ")");
        std::string d = ShiftDiff(r0, r1, 2);
        a.Add(d.empty(), "specialised: " + d);
        d = Diff(r1, u1, true, "specialised", "ubershader");
        a.Add(d.empty(), "stereo offset: " + d);
        a.Emit();
    }
    {
        Agg a("V12.3.pixel-offset-w2");
        VSConstants v0 = SemVS();
        v0.proj[0][0] = v0.proj[1][1] = v0.proj[3][3] = 2.0f;   // C = (2x, 2y, z, 2): the same picture at w = 2
        VSConstants v1 = v0;
        v1.pixelOffset[0] = 0.125f;   // x += 0.125 * w = 0.25 clip units = 0.125 after the divide = 2 pixels
        PSConstants pc = BasePS(vk, v0);
        Out r0 = RenderVB(vb, kSpecSpec, vk, pk, kSemCorner, &v0, &pc), r1 = RenderVB(vb, kSpecSpec, vk, pk, kSemCorner, &v1, &pc);
        Out u1 = RenderVB(vb, kUberVSSpecPS, vk, pk, kSemCorner, &v1, &pc);
        a.Add(AllDrawn(r0), "vacuity: the unmoved render does not cover the target (" + r0.status + ")");
        std::string d = ShiftDiff(r0, r1, 2);
        a.Add(d.empty(), "specialised: " + d);
        d = Diff(r1, u1, true, "specialised", "ubershader");
        a.Add(d.empty(), "pixel offset at w = 2: " + d);
        a.Emit();
    }
    {
        // V12.5 at w = 2 pins the w in the stereo term: x += 0.25 * (2 - 0.5) = 0.375 clip units,
        // 0.1875 after the divide = 3 pixels (with w taken as 1 it would be 1 pixel)
        Agg a("V12.5.stereo-offset-w2");
        VSConstants v0 = SemVS();
        v0.proj[0][0] = v0.proj[1][1] = v0.proj[3][3] = 2.0f;
        VSConstants v1 = v0;
        v1.pixelOffset[2] = 0.25f;
        v1.pixelOffset[3] = 0.5f;
        PSConstants pc = BasePS(vk, v0);
        Out r0 = RenderVB(vb, kSpecSpec, vk, pk, kSemCorner, &v0, &pc), r1 = RenderVB(vb, kSpecSpec, vk, pk, kSemCorner, &v1, &pc);
        Out u1 = RenderVB(vb, kUberVSSpecPS, vk, pk, kSemCorner, &v1, &pc);
        a.Add(AllDrawn(r0), "vacuity: the unmoved render does not cover the target (" + r0.status + ")");
        std::string d = ShiftDiff(r0, r1, 3);
        a.Add(d.empty(), "specialised: " + d);
        d = Diff(r1, u1, true, "specialised", "ubershader");
        a.Add(d.empty(), "stereo offset at w = 2: " + d);
        a.Emit();
    }
    if (vb) vb->Release();
}

// P12 compare mode 2 (A.r + 256 A.g + 65536 A.b) at the edges where the blue weight decides
static void PinP12Mode2()
{
    Agg a("P12.compare-mode2");
    VSConstants vc = BaseVS(false);
    struct T { int A[3], B[3]; };
    const T ts[] = { { { 0, 0, 1 }, { 255, 255, 0 } }, { { 255, 255, 0 }, { 0, 0, 1 } }, { { 0, 0, 2 }, { 255, 255, 1 } },
                     { { 9, 0, 7 }, { 8, 255, 6 } }, { { 3, 4, 5 }, { 3, 4, 5 } } };
    for (const T& t : ts)
        for (uint32_t op = 0; op < 2; op++)
        {
            PSKey k = SemKey();
            // colour: mode 2 compares C0.rgb (a) with C1.rgb (b); a hit adds C2.rgb (c) to PREV.rgb (d); clamped
            k.colorComb[0] = 0u | 6u << 4 | 4u << 8 | 2u << 12 | 3u << 16 | op << 18 | 1u << 19 | 2u << 20;
            // alpha: the same mode (it compares the colour a and b, P12); a hit adds C2.a to PREV.a
            k.alphaComb[0] = 0u << 4 | 3u << 7 | 2u << 10 | 1u << 13 | 3u << 16 | op << 18 | 1u << 19 | 2u << 20;
            PSConstants pc = BasePS(FlatVSKey(), vc);
            const int prev0[4] = { 5, 6, 7, 40 }, c2[4] = { 11, 22, 33, 44 };
            for (int j = 0; j < 4; j++) { pc.colors[0][j] = prev0[j]; pc.colors[3][j] = c2[j]; }
            for (int j = 0; j < 3; j++) { pc.colors[1][j] = t.A[j]; pc.colors[2][j] = t.B[j]; }
            pc.colors[1][3] = 90;
            pc.colors[2][3] = 91;
            int prev[4];
            TevModel(k, pc, prev);
            uint8_t o0[4], o1[4];
            OutBytes(k, pc, prev, o0, o1);
            SemCheck(Fmt("A %d,%d,%d B %d,%d,%d op %u", t.A[0], t.A[1], t.A[2], t.B[0], t.B[1], t.B[2], op), k, pc, Uniform(o0, o1), true, a);
        }
    a.Emit();
}

// "" when o is within tol of e on target 0's colour and equal elsewhere (float arithmetic of P19)
static std::string NearExpect(const Out& o, const Expect& e, int tol)
{
    if (o.status != "ok") return "render " + o.status;
    for (UINT i = 0; i < S * S; i++)
    {
        bool ok = !memcmp(&o.rt1[4 * i], &e.rt1[4 * i], 4) && o.rt0[4 * i + 3] == e.rt0[4 * i + 3];
        for (int c = 0; c < 3; c++) ok = ok && std::abs((int)o.rt0[4 * i + c] - (int)e.rt0[4 * i + c]) <= tol;
        if (!ok)
            return Fmt("pixel (%u,%u): got %u,%u,%u,%u want %u,%u,%u,%u (colour within %d)", i % S, i / S, o.rt0[4 * i], o.rt0[4 * i + 1],
                       o.rt0[4 * i + 2], o.rt0[4 * i + 3], e.rt0[4 * i], e.rt0[4 * i + 1], e.rt0[4 * i + 2], e.rt0[4 * i + 3], tol);
    }
    return "";
}

// P19 range adjust with a range centre off the middle: the fog is least where 2 x / width - 1 equals
// the centre. Linear fog, projection 1, z freeze plane at Z = 2^23 (ze = 0.5 before the adjust); the
// expectation is P19 in double precision, colour within 2 (float sqrt / divide / rounding to i).
static void PinP19Range()
{
    Agg a("P19.range-centre");
    VSConstants vc = SemVS();
    for (float centre : { 0.5f, -0.25f })
    {
        PSKey k = SemKey();
        k.colorComb[0] = 2 | 15 << 4 | 15 << 8 | 15 << 12;
        k.alphaComb[0] = 1 << 4 | 7 << 7 | 7 << 10 | 7 << 13;
        k.flags |= PSF_ZFREEZE;
        k.perPixelDepth = 1;
        k.fogType = 2u | 1u << 3 | 1u << 4;   // linear, projection 1, range adjust
        PSConstants pc = BasePS(FlatVSKey(), vc);
        const int base[4] = { 20, 120, 220, 255 };
        for (int j = 0; j < 4; j++) pc.colors[1][j] = base[j];
        pc.zSlope[0] = pc.zSlope[1] = 0.0f;
        pc.zSlope[2] = (float)(1 << 23);
        pc.fogF[0] = 1.0f;
        pc.fogF[1] = 0.0f;
        pc.fogF[2] = centre;
        pc.fogF[3] = (float)S;
        auto kr = [&](int j) { return (double)pc.fogRange[j >> 2][j & 3]; };
        Expect e;
        e.rt0.resize(S * S * 4);
        e.rt1.resize(S * S * 4);
        for (UINT x = 0; x < S; x++)
        {
            double o = 2.0 * ((x + 0.5) / pc.fogF[3]) - 1.0 - centre;
            double fi = std::clamp(9.0 - std::fabs(o) * 9.0, 0.0, 9.0);
            int lo = (int)fi;
            double kk = kr(lo) + (kr(lo + 1) - kr(lo)) * (fi - lo);
            double ze = (1.0 * (double)(1 << 23) / 16777216.0) * (std::sqrt(o * o + kk * kk) / kk);
            double f = std::clamp(ze - pc.fogF[1], 0.0, 1.0);
            int i = (int)std::nearbyint(f * 256.0);
            for (UINT y = 0; y < S; y++)
            {
                int prev[4];
                for (int c = 0; c < 3; c++) prev[c] = (base[c] * (256 - i) + pc.fogColor[c] * i) >> 8;
                prev[3] = base[3];
                OutBytes(k, pc, prev, &e.rt0[4 * (y * S + x)], &e.rt1[4 * (y * S + x)]);
            }
        }
        Out sp = RenderPair(kSpecSpec, FlatVSKey(), k, kSemCorner, false, &vc, &pc);
        Out ub = RenderPair(kUberUber, FlatVSKey(), k, kSemCorner, false, &vc, &pc);
        std::string d = NearExpect(sp, e, 2);
        a.Add(d.empty(), Fmt("centre %g specialised: ", centre) + d);
        d = NearExpect(ub, e, 2);
        a.Add(d.empty(), Fmt("centre %g ubershader: ", centre) + d);
    }
    a.Emit();
}

// L6: a light exactly on a vertex (light position == the vertex's view position, directional or no
// attenuation, a diffuse function): the direction to the light has length zero and the lighting uses
// the vertex normal instead (spec L lighting; the follow-up-1 reviewer's mutant l06 removed it and
// no check noticed). The vertex normal is (0,0,1) everywhere, so the result must equal the one with the
// light 1e-5 away along +z (direction (0,0,1) at that vertex; the other vertices' directions move by
// about 1e-4 of a level), within 2 levels. The vacuity guard: the light 1e-5 away along +x gives
// direction (1,0,0) at that vertex, a clearly different picture.
static ID3D11ShaderResourceView* NewXfSrv(const std::vector<float>& w, ID3D11Buffer** keep)
{
    D3D11_BUFFER_DESC bd{ (UINT)(w.size() * 4), D3D11_USAGE_DEFAULT, D3D11_BIND_SHADER_RESOURCE, 0, 0, 0 };
    D3D11_SUBRESOURCE_DATA xi{ w.data(), 0, 0 };
    D3D11_SHADER_RESOURCE_VIEW_DESC sv{};
    sv.Format = DXGI_FORMAT_R32_FLOAT;
    sv.ViewDimension = D3D11_SRV_DIMENSION_BUFFER;
    sv.Buffer.NumElements = (UINT)w.size();
    ID3D11ShaderResourceView* v = nullptr;
    if (FAILED(g_gpu->dev->CreateBuffer(&bd, &xi, keep))) return nullptr;
    return SUCCEEDED(g_gpu->dev->CreateShaderResourceView(*keep, &sv, &v)) ? v : nullptr;
}
static int MaxChanDiff(const Out& a, const Out& b, size_t* count)
{
    int m = 0;
    *count = 0;
    for (int t = 0; t < 2; t++)
    {
        const auto& x = t ? a.rt1 : a.rt0;
        const auto& y = t ? b.rt1 : b.rt0;
        for (UINT i = 0; i < S * S * 4; i++)
        {
            int d = std::abs((int)x[i] - (int)y[i]);
            if (d > m) m = d;
            *count += d > 2;
        }
    }
    return m;
}
static void PinL06()
{
    Agg a("L6.light-on-vertex");
    VSKey vk = DisplayVSKey();
    vk.chan[0] = 2 | 1u << 2 | 2u << 7 | 2u << 9;   // colour 0: register material and ambient, light 0, clamped diffuse, no attenuation
    vk.chan[1] = vk.chan[2] = vk.chan[3] = 0x41;     // the other channels unlit
    PSKey pk = DisplayPSKey(TexGensOf(vk));
    VSConstants vc = BaseVS(false);
    for (int i = 0; i < 16; i++) vc.materials[i / 4][i % 4] = 100;
    PSConstants pc = BasePS(vk, vc);
    std::vector<Vtx> verts = MakeSemVerts();
    for (auto& x : verts) { x.nrm[0] = 0; x.nrm[1] = 0; x.nrm[2] = 1; }
    ID3D11Buffer* vb = NewVB(verts);
    // the vertex at grid (N/2, N/2): pos (0, 0), view position (0, 0, -0.5) in the semantic XF copy
    const float on[3] = { 0.0f, 0.0f, -0.5f }, nearZ[3] = { 0.0f, 0.0f, -0.5f + 1e-5f }, nearX[3] = { 1e-5f, 0.0f, -0.5f };
    ID3D11Buffer* xb[3] = {};
    ID3D11ShaderResourceView* xs[3] = {};
    const float* at[3] = { on, nearZ, nearX };
    for (int i = 0; i < 3; i++)
    {
        std::vector<float> w = MakeSemXf();
        float* l = &w[0x300];   // light 0: colour white, no spot or distance terms in use, position
        uint32_t white = 0xFFFFFFFFu;
        memcpy(&l[3], &white, 4);
        memcpy(&l[10], at[i], 12);
        xs[i] = NewXfSrv(w, &xb[i]);
    }
    auto render = [&](int i, PairKind kind) {
        g_ovr.xf = xs[i];
        Out o = xs[i] ? RenderVB(vb, kind, vk, pk, kSemCorner, &vc, &pc) : Out();
        g_ovr.xf = nullptr;
        return o;
    };
    Out rOn = render(0, kSpecSpec), rZ = render(1, kSpecSpec), rX = render(2, kSpecSpec), uOn = render(0, kUberVSSpecPS);
    size_t n = 0;
    int m = rOn.status == "ok" && rZ.status == "ok" ? MaxChanDiff(rOn, rZ, &n) : 255;
    a.Add(rOn.status == "ok" && m <= 2 && n == 0,
          Fmt("specialised (%s / %s): the light on the vertex differs from the light 1e-5 away along the normal by up to %d levels (%zu values over 2)",
              rOn.status.c_str(), rZ.status.c_str(), m, n));
    m = uOn.status == "ok" && rZ.status == "ok" ? MaxChanDiff(uOn, rZ, &n) : 255;
    a.Add(uOn.status == "ok" && m <= 2 && n == 0,
          Fmt("ubershader (%s): the light on the vertex differs from the specialised light 1e-5 away along the normal by up to %d levels (%zu values over 2)",
              uOn.status.c_str(), m, n));
    std::string d = Diff(rOn, uOn, true, "specialised", "ubershader");
    a.Add(d.empty(), "light on the vertex: " + d);
    m = rX.status == "ok" && rZ.status == "ok" ? MaxChanDiff(rX, rZ, &n) : 0;
    a.Add(m >= 8 && n > 0, Fmt("vacuity: the light 1e-5 away along +x differs from the one along +z by only %d levels (%zu values over 2)", m, n));
    for (int i = 0; i < 3; i++)
    {
        if (xs[i]) xs[i]->Release();
        if (xb[i]) xb[i]->Release();
    }
    if (vb) vb->Release();
    a.Emit();
}

static void PinChecks()
{
    DefaultSetting().Apply();
    PinL06();
    PinV3();
    PinV72();
    PinV11();
    PinV124();
    PinV12Offsets();
    PinP12Mode2();
    PinP19Range();
    DefaultSetting().Apply();
}

// ---- manual sampling (section 7), new build only: map 0 is a 32 x 32 texture with 3 levels ----
static const int kMipW = 32, kMipLevels = 3;
static uint32_t MipTexel(int level, int x, int y) { return H(60, (uint32_t)level, (uint32_t)(y * (kMipW >> level) + x), 0); }
static ID3D11ShaderResourceView* MipTexture()
{
    std::vector<std::vector<uint32_t>> lv(kMipLevels);
    D3D11_SUBRESOURCE_DATA init[kMipLevels];
    for (int L = 0; L < kMipLevels; L++)
    {
        int w = kMipW >> L;
        lv[L].resize((size_t)w * w);
        for (int y = 0; y < w; y++)
            for (int x = 0; x < w; x++) lv[L][(size_t)y * w + x] = MipTexel(L, x, y);
        init[L] = { lv[L].data(), (UINT)(w * 4), 0 };
    }
    D3D11_TEXTURE2D_DESC td{ (UINT)kMipW, (UINT)kMipW, (UINT)kMipLevels, 1, DXGI_FORMAT_R8G8B8A8_UNORM, { 1, 0 }, D3D11_USAGE_DEFAULT,
                             D3D11_BIND_SHADER_RESOURCE, 0, 0 };
    Ref<ID3D11Texture2D> t;
    ID3D11ShaderResourceView* v = nullptr;
    if (FAILED(g_gpu->dev->CreateTexture2D(&td, init, &t)) || FAILED(g_gpu->dev->CreateShaderResourceView(t, nullptr, &v))) return nullptr;
    return v;   // the view keeps the texture
}
// M5 (nm: the non-negative modulo)
static int Nm(int a, int d) { return a >= 0 ? a % d : (d - 1) - ((~a) % d); }
static int MWrap(int c, int mode, int s)
{
    s = std::max(s, 1);
    if (mode == 1) return Nm(c, s);
    if (mode == 2) return Nm(Nm(c, 2 * s) >= s ? ~c : c, s);
    return std::clamp(c, 0, s - 1);
}
// M4: a texel fetch outside the level (or of a level the texture lacks) reads 0, as D3D11's Load does
static void MRead(int x, int y, int L, int out[4])
{
    int w = kMipW >> L;
    bool in = L >= 0 && L < kMipLevels && x >= 0 && y >= 0 && x < w && y < w;
    uint32_t t = in ? MipTexel(L, x, y) : 0;
    for (int k = 0; k < 4; k++) out[k] = (int)((t >> (8 * k)) & 255);
}
struct MMode
{
    int wrapS = 1, wrapT = 1;
    bool mag = false, mip = false, min = false, diag = false;
    int bias = 0, minLod = 0, maxLod = 255;
};
// M2, M3, M6, M7 for map 0 at fixed-point U (texDim.xy = the texture size, so M2's rescale is 1);
// md is M3's footprint (0: none)
static void MSample(const MMode& m, int Ux, int Uy, double md, int out[4])
{
    int maxLod = std::min(m.maxLod, (kMipLevels - 1) << 4);
    int lod = md == 0.0 ? m.minLod : (int)std::floor(std::log2(md) * 16.0) + m.bias;
    bool lin = lod > 0 ? m.min : m.mag;
    lod = std::min(std::max(lod, m.minLod), maxLod);
    int base = lod >> 4, frac = lod & 15;
    if (!m.mip && frac >= 8) base++;
    auto at = [&](int L, int r[4]) {
        int w = kMipW >> L;
        if (!lin)
        {
            MRead(MWrap(Ux >> (7 + L), m.wrapS, w), MWrap(Uy >> (7 + L), m.wrapT, w), L, r);
            return;
        }
        int ux = Ux >> L, uy = Uy >> L;
        int ax = MWrap((ux - 64) >> 7, m.wrapS, w), ay = MWrap((uy - 64) >> 7, m.wrapT, w);
        int bx = MWrap((ux + 64) >> 7, m.wrapS, w), by = MWrap((uy + 64) >> 7, m.wrapT, w);
        int fx = (ux - 64) & 0x7F, fy = (uy - 64) & 0x7F;
        int t00[4], t10[4], t01[4], t11[4];
        MRead(ax, ay, L, t00);
        MRead(bx, ay, L, t10);
        MRead(ax, by, L, t01);
        MRead(bx, by, L, t11);
        for (int k = 0; k < 4; k++)
            r[k] = (t00[k] * (128 - fx) * (128 - fy) + t10[k] * fx * (128 - fy) + t01[k] * (128 - fx) * fy + t11[k] * fx * fy) >> 14;
    };
    at(base, out);
    if (m.mip && frac != 0)
    {
        int n[4];
        at(base + 1, n);
        for (int k = 0; k < 4; k++) out[k] = (out[k] * (16 - frac) + n[k] * frac) >> 4;
    }
}
// one texgen: TEXCOORD0 as it is (regular, ST, form AB11, source row 5; XF rows 0..1 of the semantic copy are exact)
static VSKey SampVS()
{
    VSKey k;
    memset(&k, 0, sizeof k);
    k.components = VC_TEX0_;
    k.numTexGens = 1;
    k.texMtxInfo[0] = 5u << 7;
    return k;
}
// one stage whose result is the manual sample of map 0 at coordinate 0 (colour d = TEXC, alpha d = TEXA)
static PSKey SampPS()
{
    PSKey k;
    memset(&k, 0, sizeof k);
    k.numTexGens = 1;
    k.numTevStages = 1;
    k.colorComb[0] = 8u | 15u << 4 | 15u << 8 | 15u << 12;
    k.alphaComb[0] = 4u << 4 | 7u << 7 | 7u << 10 | 7u << 13;
    k.tevOrder[0] = 0u | 0u << 3 | 1u << 6 | 7u << 7;   // map 0, coordinate 0, enabled, raster zero
    k.ksel[0] = 0u | 1u << 2;                          // swap table 0: R G B A
    k.ksel[1] = 2u | 3u << 2;
    k.alphaFunc = 7 | 7 << 3;
    k.flags = PSF_MANUAL_SAMPLING;
    return k;
}
// pixel (x, y) of the 32 x 32 target lies in grid quad x / 2 + 16 * ((31 - y) / 2) (MakeVerts' order)
static int QuadOf(int x, int y) { return x / 2 + N * ((int)(S - 1 - y) / 2); }
// the semantic grid with TEXCOORD0 constant over each quad: every 2 x 2 pixel block (the coarse
// derivatives' block) sees one coordinate, so the footprint is 0 (M3: lod = min LOD), and with
// texDim.zw = 32 the coordinate (U +- 0.5) / 4096 gives exactly U (P4 truncates toward zero)
static ID3D11Buffer* QuadUVB(const std::function<void(int, int&, int&)>& uOfQuad)
{
    std::vector<Vtx> v = MakeSemVerts();
    auto tc = [](int u) { return (float)((u + (u < 0 ? -0.5 : 0.5)) / (128.0 * kMipW)); };
    for (int q = 0; q < N * N; q++)
    {
        int ux, uy;
        uOfQuad(q, ux, uy);
        for (int c = 0; c < 6; c++) { v[q * 6 + c].tex[0][0] = tc(ux); v[q * 6 + c].tex[0][1] = tc(uy); }
    }
    return NewVB(v);
}
static void ManualCase(Agg& a, const std::string& name, const MMode& m, const std::function<void(int, int, int&, int&)>& uOfPixel, double md,
                       ID3D11Buffer* vb, int su, ID3D11ShaderResourceView* tex)
{
    VSKey vk = SampVS();
    PSKey pk = SampPS();
    VSConstants vc = SemVS();
    PSConstants pc = BasePS(vk, vc);
    pc.texDim[0][0] = pc.texDim[0][1] = kMipW;
    pc.texDim[0][2] = pc.texDim[0][3] = su;
    pc.texMode[0][0] = m.wrapS | m.wrapT << 2 | (int)m.mag << 4 | (int)m.mip << 5 | (int)m.min << 6 | (int)m.diag << 7;
    pc.texMode[0][1] = m.bias;
    pc.texMode[0][2] = m.minLod;
    pc.texMode[0][3] = m.maxLod;
    Expect e;
    e.rt0.resize(S * S * 4);
    e.rt1.resize(S * S * 4);
    for (UINT y = 0; y < S; y++)
        for (UINT x = 0; x < S; x++)
        {
            int ux, uy, prev[4];
            uOfPixel((int)x, (int)y, ux, uy);
            MSample(m, ux, uy, md, prev);
            OutBytes(pk, pc, prev, &e.rt0[4 * (y * S + x)], &e.rt1[4 * (y * S + x)]);
        }
    g_ovr.tex0 = tex;
    Out o = RenderVB(vb, kSpecSpec, vk, pk, kSemCorner, &vc, &pc);
    g_ovr.tex0 = nullptr;
    std::string d = CompareExpect(o, e, false);
    a.Add(d.empty(), name + ": " + d);
}

static void PinManual()
{
    DefaultSetting().Apply();
    ID3D11ShaderResourceView* tex = MipTexture();
    if (!tex) { rep::Fail("newonly/M.pinned", "the 3-level test texture could not be created"); return; }
    {
        // M5: mirror wrap where c is exactly s (mod 2s): texel columns -96..159 and rows -32..63 with s = 32
        Agg a("newonly/M5.mirror-wrap-edge");
        auto u = [](int q, int& ux, int& uy) { ux = 128 * (q - 96) + 64; uy = 128 * ((q * 5) % 96 - 32) + 64; };
        ID3D11Buffer* vb = QuadUVB(u);
        MMode m;
        m.wrapS = m.wrapT = 2;   // nearest; footprint 0, lod = min LOD 0
        ManualCase(a, "mirror", m, [&](int x, int y, int& ux, int& uy) { u(QuadOf(x, y), ux, uy); }, 0.0, vb, kMipW, tex);
        if (vb) vb->Release();
        a.Emit();
    }
    {
        // M3: lod exactly 0 (footprint 0, min LOD 0) takes the magnification filter; min != mag both ways
        Agg a("newonly/M3.lod-zero-filter");
        auto u = [](int q, int& ux, int& uy) { ux = 128 * (q % 40 - 4) + 100; uy = 128 * (q / 7 - 3) + 30; };
        ID3D11Buffer* vb = QuadUVB(u);
        for (int magLin = 0; magLin < 2; magLin++)
        {
            MMode m;
            m.mag = magLin != 0;
            m.min = magLin == 0;
            ManualCase(a, Fmt("mag linear %d min linear %d", magLin, 1 - magLin), m, [&](int x, int y, int& ux, int& uy) { u(QuadOf(x, y), ux, uy); },
                       0.0, vb, kMipW, tex);
        }
        if (vb) vb->Release();
        a.Emit();
    }
    {
        // M7: linear weights over the whole 7-bit fraction (0..127)
        Agg a("newonly/M7.linear-weights");
        auto u = [](int q, int& ux, int& uy) {
            ux = 128 * (q % 37 - 5) + 64 + (q * 37) % 128;
            uy = 128 * (q % 23 - 3) + 64 + (q * 53 + 11) % 128;
        };
        ID3D11Buffer* vb = QuadUVB(u);
        for (int wrap : { 1, 2, 0 })
        {
            MMode m;
            m.wrapS = m.wrapT = wrap;
            m.mag = true;   // lod 0: magnification, linear
            ManualCase(a, Fmt("wrap %d", wrap), m, [&](int x, int y, int& ux, int& uy) { u(QuadOf(x, y), ux, uy); }, 0.0, vb, kMipW, tex);
        }
        if (vb) vb->Release();
        a.Emit();
    }
    {
        // M3: without mip linear a fraction of 8 or more rounds up to the next level (min LOD 7 stays on
        // level 0, 8 goes to level 1, 24 to level 2)
        Agg a("newonly/M3.nearest-level-rounding");
        auto u = [](int q, int& ux, int& uy) { ux = 128 * (q % 40 - 4) + 77; uy = 128 * (q / 9 - 2) + 19; };
        ID3D11Buffer* vb = QuadUVB(u);
        for (int minLod : { 7, 8, 24 })
        {
            MMode m;
            m.minLod = minLod;
            ManualCase(a, Fmt("min LOD %d", minLod), m, [&](int x, int y, int& ux, int& uy) { u(QuadOf(x, y), ux, uy); }, 0.0, vb, kMipW, tex);
        }
        if (vb) vb->Release();
        a.Emit();
    }
    {
        // M2: max LOD limited to (levels - 1) * 16. TEXCOORD0 = (gx / 32 + 1/512, gy / 32 + 1/512) at grid
        // vertex (gx, gy) and texDim.zw = 1024 give U = (2048 x + 1280, 64768 - 2048 y) at pixel (x, y):
        // 16 texels a pixel, lod 64 (level 4) before the limit, level 2 after it. U >> 9 sits mid-block,
        // so a one-unit interpolation error cannot change the texel.
        Agg a("newonly/M2.max-lod-levels");
        std::vector<Vtx> v = MakeSemVerts();
        for (auto& p : v)
        {
            float gx = (p.pos[0] + 1.0f) * N / 2, gy = (p.pos[1] + 1.0f) * N / 2;
            p.tex[0][0] = gx / 32.0f + 1.0f / 512.0f;
            p.tex[0][1] = gy / 32.0f + 1.0f / 512.0f;
        }
        ID3D11Buffer* vb = NewVB(v);
        MMode m;   // nearest, bias 0, min LOD 0, max LOD 255
        ManualCase(a, "lod 64 on 3 levels", m, [](int x, int y, int& ux, int& uy) { ux = 2048 * x + 1280; uy = 64768 - 2048 * y; }, 16.0, vb, 1024, tex);
        if (vb) vb->Release();
        a.Emit();
    }
    tex->Release();
    DefaultSetting().Apply();
}

// ---------------- vacuity (FIX1 F4) ----------------
// a target whose 32 x 32 pixels all hold one value
static bool SingleValued(const std::vector<uint8_t>& t)
{
    for (UINT i = 1; i < S * S; i++) if (memcmp(&t[0], &t[4 * i], 4)) return false;
    return !t.empty();
}
static bool SingleValuedDepth(const std::vector<float>& d)
{
    for (UINT i = 1; i < S * S; i++) if (memcmp(&d[0], &d[i], 4)) return false;
    return !d.empty();
}
// something reached the targets: a colour pixel differs from its clear value or a depth from 1.0
static bool Drawn(const Out& o, bool uintRT)
{
    if (o.status != "ok") return false;
    const uint8_t* c0 = uintRT ? kClearUB : kClearB;
    for (UINT i = 0; i < S * S; i++)
        if (memcmp(&o.rt0[4 * i], c0, 4) || memcmp(&o.rt1[4 * i], kClearB, 4) || o.depth[i] != 1.0f) return true;
    return false;
}
// render.vacuity threshold: at least this share of the list-key cases (ps_keys / vs_keys) must draw
// with the specialised pair, so a harness that draws nothing cannot pass a pair comparison
static const double kDrawnShare = 0.80;

// ---------------- group render ----------------
void GroupRender() { GroupRenderKeys(false); }

void GroupNewOnly()
{
    GroupCompileKeys(true);
    GroupRenderKeys(true);
}

// newOnly = false: semantic checks, render (a) and golden on every non-A5 case (group "render");
// true: manual sampling vs the normal path and render (a) on the A5 cases, no golden, ids prefixed
// "newonly/" (group "newonly", new build only)
void GroupRenderKeys(bool newOnly)
{
    const std::string pre = newOnly ? "newonly/" : "";
    if (!InitGpu()) { rep::Fail(pre + "render.device", "no WARP Direct3D 11 device"); return; }
    if (!newOnly && !g_opt.recordDir.empty() && !g_opt.checkDir.empty()) { rep::Fail("render.options", "--record and --check together"); return; }
    if (newOnly)
    {
        ManualSamplingCheck();
        PinManual();
    }
    else
    {
        SemanticChecks();
        PinChecks();
    }
    // --vkd3d-render: the pinned edge cases once more with every shader of each draw compiled by
    // vkd3d-shader (ids "vk.<id>"), so NaN handling, clip distances, compare mode 2 and the manual
    // sampling edges are held to the same expected values on that compiler too
    if (g_opt.vkd3dRender && g_vkd3d.loaded)
    {
        s_vkRender = true;
        g_aggPrefix = "vk.";
        if (newOnly) PinManual();
        else PinChecks();
        g_aggPrefix.clear();
        s_vkRender = false;
    }
    std::vector<Case> cs = BuildCases(newOnly);
    rep::Info(Fmt("render%s: %zu cases", newOnly ? " (newonly)" : "", cs.size()));
    // --vkd3d-render (T3): every case is drawn a second time from vkd3d-shader's DXBC
    if (g_opt.vkd3dRender && !g_vkd3d.loaded) rep::Fail(pre + "render.vkd3d", "--vkd3d-render needs a loaded vkd3d-shader: " + g_vkd3d.why);
    const bool vkOn = g_opt.vkd3dRender && g_vkd3d.loaded;
    // compile every shader first, in parallel (the cache keeps the code)
    {
        std::vector<std::pair<std::string, bool>> texts;
        std::string last;
        for (auto& c : cs)
        {
            c.set.Apply();
            bool ok;
            texts.push_back({ GenVS(c.vk, ok), false });
            texts.push_back({ GenPS(c.pk, ok), true });
            if (c.set.Name() != last)
            {
                last = c.set.Name();
                texts.push_back({ GenerateUberVertexShader(), false });
                texts.push_back({ GenerateUberPixelShader(), true });
            }
        }
        DefaultSetting().Apply();
        ParallelFor(texts.size(), [&](size_t i) {
            std::vector<uint8_t> code;
            long hr;
            CachedD3D(texts[i].first, texts[i].second, code, hr);
            if (vkOn) CachedVk(texts[i].first, texts[i].second, code, hr);
        });
    }
    Agg aVk(pre + "render.vkd3d.equals-d3dcompile");
    Agg aVS(pre + "render.a.V/L.specialised-vs-equals-ubervs"), aPS(pre + "render.a.P.specialised-ps-equals-uberps");
    Agg aSt(pre + "render.status");   // newonly: cases without a pair comparison must still render
    Agg gold(g_opt.recordDir.empty() ? "render.b.golden-check" : "render.b.golden-record");
    const bool golden = !newOnly && (!g_opt.recordDir.empty() || !g_opt.checkDir.empty());
    size_t goldenOnly = 0, single0 = 0, singleBoth = 0, listCases = 0, listDrawn = 0, mixedSingle = 0;
    std::ofstream hashes;
    if (golden && !g_opt.recordDir.empty())
    {
        CreateDirectoryA(g_opt.recordDir.c_str(), nullptr);
        hashes.open(g_opt.recordDir + "\\hashes.txt", std::ios::binary);
    }
    for (auto& c : cs)
    {
        c.set.Apply();
        Out spec = RenderPair(kSpecSpec, c.vk, c.pk, c.corner, c.vround);
        Out mixed = RenderPair(c.vsCheck ? kUberVSSpecPS : kSpecVSUberPS, c.vk, c.pk, c.corner, c.vround);
        // F4 vacuity counts (specialised pair; target 0 of a PSF_UINT_OUT key is the integer target)
        bool uintRT = (c.pk.flags & PSF_UINT_OUT) != 0;
        if (spec.status == "ok" && SingleValued(spec.rt0))
        {
            single0++;
            if (SingleValuedDepth(spec.depth)) singleBoth++;
        }
        if (mixed.status == "ok" && SingleValued(mixed.rt0)) mixedSingle++;
        if (c.name.rfind("syn.", 0) != 0)
        {
            listCases++;
            if (Drawn(spec, uintRT)) listDrawn++;
        }
        if (!c.goldenOnly.empty())
        {
            goldenOnly++;
            if (newOnly) aSt.Add(spec.status == "ok", c.name + ": specialised status " + spec.status + " " + KeyDesc(c.pk));
        }
        else if (c.vsCheck)
        {
            std::string d = Diff(spec, mixed, true, "specialised", "ubershader");
            aVS.Add(d.empty() && spec.status == "ok", c.name + ": " + (d.empty() ? spec.status : d) + " " + KeyDesc(c.vk));
        }
        else
        {
            std::string d = Diff(spec, mixed, c.pk.perPixelDepth != 0, "specialised", "ubershader");
            aPS.Add(d.empty() && spec.status == "ok", c.name + ": " + (d.empty() ? spec.status : d) + " " + KeyDesc(c.pk));
        }
        if (vkOn)
        {
            s_vkRender = true;
            Out sv = RenderPair(kSpecSpec, c.vk, c.pk, c.corner, c.vround);
            Out mv = RenderPair(c.vsCheck ? kUberVSSpecPS : kSpecVSUberPS, c.vk, c.pk, c.corner, c.vround);
            s_vkRender = false;
            std::string d1 = Diff(spec, sv, true, "d3dcompile", "vkd3d"), d2 = Diff(mixed, mv, true, "d3dcompile", "vkd3d");
            aVk.Add(d1.empty() && d2.empty(), c.name + ": " + (d1.empty() ? "mixed pair: " + d2 : "specialised pair: " + d1));
        }
        std::string file = SafeName(c.name) + ".bin";
        if (!golden) continue;
        if (!g_opt.recordDir.empty())
        {
            std::ofstream f(g_opt.recordDir + "\\" + file, std::ios::binary);
            PutOut(f, spec);
            PutOut(f, mixed);
            hashes << c.name << " " << Fmt("%016llx %016llx", (unsigned long long)PixHash(spec), (unsigned long long)PixHash(mixed)) << "\n";
            gold.Add((bool)f, "cannot write " + file);
        }
        else if (!g_opt.checkDir.empty())
        {
            std::ifstream f(g_opt.checkDir + "\\" + file, std::ios::binary);
            Out rs, rm;
            if (!f || !GetOut(f, rs) || !GetOut(f, rm)) { gold.Bad(c.name + ": no recorded case " + file); continue; }
            std::string d1 = Diff(rs, spec, true, "recorded", "now"), d2 = Diff(rm, mixed, true, "recorded", "now");
            gold.Add(d1.empty() && d2.empty(), c.name + ": " + (d1.empty() ? "mixed pair: " + d2 : "specialised pair: " + d1));
        }
    }
    DefaultSetting().Apply();
    // newonly: the A5 pixel keys all use manual sampling, which 12.3 keeps out of the pair
    // comparison, so an empty aggregate there is expected and not reported as SKIP
    if (!newOnly || aVS.items) aVS.Emit();
    if (!newOnly || aPS.items) aPS.Emit();
    if (newOnly) aSt.Emit();
    if (vkOn) aVk.Emit();
    rep::Info(Fmt("render%s: %zu cases without a pair comparison (12.3 permitted differences)", newOnly ? " (newonly)" : "", goldenOnly));
    rep::Info(Fmt("render%s vacuity: %zu of %zu cases have a single-valued colour target 0 with the specialised pair (%zu of them also a "
                  "single-valued depth), %zu with the mixed pair",
                  newOnly ? " (newonly)" : "", single0, cs.size(), singleBoth, mixedSingle));
    if (listCases)
    {
        double share = (double)listDrawn / (double)listCases;
        rep::Check(share >= kDrawnShare, pre + "render.vacuity.list-keys-drawn>=80%",
                   Fmt("only %zu of %zu list-key cases drew anything with the specialised pair (%.1f%%)", listDrawn, listCases, 100.0 * share));
        rep::Info(Fmt("render%s vacuity: %zu of %zu list-key cases drew (%.1f%%)", newOnly ? " (newonly)" : "", listDrawn, listCases, 100.0 * share));
    }
    if (newOnly) return;   // A5 keys get no old-build golden
    if (!golden) rep::Skip("render.b.golden", "no --record / --check directory given");
    else gold.Emit();
}

// ---------------- group a1 (new build only) ----------------
void GroupA1()
{
    if (!InitGpu()) { rep::Fail("A1.device", "no WARP Direct3D 11 device"); return; }
    DefaultSetting().Apply();
    Agg gen("A1.generate"), cmp("A1.compile.d3dcompile"), vk("A1.compile.vkd3d"), cb("A1.cbuffer-size"), eq("A1.render-equals-clamped");
    auto doVS = [&](const std::string& n, const VSKey& k) {
        bool ok;
        std::string t = GenVS(k, ok);
        gen.Add(ok, n + " threw");
        if (!ok) return;
        std::vector<uint8_t> code;
        long hr;
        CachedD3D(t, false, code, hr);
        cmp.Add(SUCCEEDED(hr), n + Fmt(": hr 0x%08lx", (unsigned long)hr));
        if (g_vkd3d.loaded) { std::vector<uint8_t> d; int rc = g_vkd3d.CompileHlsl(t, false, d); vk.Add(rc >= 0, n + Fmt(": rc %d", rc)); }
        if (FAILED(hr)) return;
        Refl r = Reflect(code);
        const CbInfo* c = r.CbAt(0);
        cb.Add(c && c->size == 272, n + Fmt(": b0 size %u, want 272", c ? c->size : 0));
        PSKey dp = DisplayPSKey(8);
        Out a = RenderPair(kSpecSpec, k, dp, 0, false), b = RenderPair(kSpecSpec, ClampKeyVS(k), dp, 0, false);
        std::string d = Diff(a, b, true, "key", "clamped key");
        eq.Add(d.empty() && a.status == "ok", n + ": " + (d.empty() ? a.status : d));
    };
    auto doPS = [&](const std::string& n, const PSKey& k) {
        bool ok;
        std::string t = GenPS(k, ok);
        gen.Add(ok, n + " threw");
        if (!ok) return;
        std::vector<uint8_t> code;
        long hr;
        CachedD3D(t, true, code, hr);
        cmp.Add(SUCCEEDED(hr), n + Fmt(": hr 0x%08lx", (unsigned long)hr));
        if (g_vkd3d.loaded) { std::vector<uint8_t> d; int rc = g_vkd3d.CompileHlsl(t, true, d); vk.Add(rc >= 0, n + Fmt(": rc %d", rc)); }
        if (FAILED(hr)) return;
        Refl r = Reflect(code);
        const CbInfo* c = r.CbAt(0);
        cb.Add(!c || c->size == 624, n + Fmt(": b0 size %u, want 624 (or no b0, FIX1 F2)", c ? c->size : 0));
        VSKey dv = DisplayVSKey();
        Out a = RenderPair(kSpecSpec, dv, k, 0, false), b = RenderPair(kSpecSpec, dv, ClampKeyPS(k), 0, false);
        std::string d = Diff(a, b, true, "key", "clamped key");
        eq.Add(d.empty() && a.status == "ok", n + ": " + (d.empty() ? a.status : d));
    };
    for (uint32_t g = 9; g <= 15; g += 3)
    {
        VSKey k = DisplayVSKey();
        k.numTexGens = g;
        doVS(Fmt("A1.vs.numTexGens%u", g), k);
        PSKey p = DisplayPSKey(8);
        p.numTexGens = g;
        doPS(Fmt("A1.ps.numTexGens%u", g), p);
    }
    for (uint32_t I = 5; I <= 7; I++)
    {
        PSKey p = DisplayPSKey(8);
        p.numIndStages = I;
        p.indOrder = 0xFFFFFF & 0x2D2D2D;
        for (uint32_t n = 0; n < p.numTevStages; n++) p.tevInd[n] = (n % 7) | 1 << 2 | 1 << 9 | 1 << 20;
        doPS(Fmt("A1.ps.numIndStages%u", I), p);
        p.numTexGens = 12;
        doPS(Fmt("A1.ps.numIndStages%u.numTexGens12", I), p);
    }
    gen.Emit(); cmp.Emit();
    if (g_vkd3d.loaded) vk.Emit(); else rep::Skip("A1.compile.vkd3d", g_vkd3d.why);
    cb.Emit(); eq.Emit();
}
