// SPDX-License-Identifier: GPL-3.0-or-later
// C3e acceptance tests: compilers (D3DCompile, vkd3d-shader loaded at run time), DXBC and
// reflection inspection, and the compile group (2.1 - 2.7, V11, P23, U1.4, U2, U8.2).
// Compiler messages are never read: the blobs / strings are released unread.
#include "c3e_common.h"

#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <d3d11.h>
#include <d3d11shader.h>
#include <d3dcompiler.h>
#include <vkd3d_shader.h>

#include <algorithm>
#include <chrono>
#include <iterator>
#include <memory>
#include <set>
#include <thread>
#include <unordered_map>

#pragma comment(lib, "d3d11.lib")
#pragma comment(lib, "d3dcompiler.lib")
#pragma comment(lib, "dxguid.lib")

// ---------------- D3DCompile ----------------
long D3DCompileText(const std::string& src, bool pixel, std::vector<uint8_t>& code)
{
    ID3DBlob* blob = nullptr;
    ID3DBlob* msgs = nullptr;
    HRESULT hr = D3DCompile(src.data(), src.size(), nullptr, nullptr, nullptr, "main", pixel ? "ps_5_0" : "vs_5_0",
                            D3DCOMPILE_OPTIMIZATION_LEVEL2 | D3DCOMPILE_IEEE_STRICTNESS, 0, &blob, &msgs);
    if (msgs) msgs->Release();   // unread (it quotes the text)
    code.clear();
    if (SUCCEEDED(hr) && blob) code.assign((uint8_t*)blob->GetBufferPointer(), (uint8_t*)blob->GetBufferPointer() + blob->GetBufferSize());
    if (blob) blob->Release();
    return hr;
}

static std::mutex s_cacheM;
static std::unordered_map<uint64_t, std::pair<long, std::vector<uint8_t>>> s_cache;
static size_t s_cacheBytes = 0;
bool CachedD3D(const std::string& src, bool pixel, std::vector<uint8_t>& code, long& hr)
{
    uint64_t key = TextHash(src) * 2 + (pixel ? 1 : 0);
    {
        std::lock_guard<std::mutex> l(s_cacheM);
        auto it = s_cache.find(key);
        if (it != s_cache.end()) { hr = it->second.first; code = it->second.second; return SUCCEEDED(hr); }
    }
    hr = D3DCompileText(src, pixel, code);
    std::lock_guard<std::mutex> l(s_cacheM);
    if (s_cacheBytes < (400u << 20)) { s_cache[key] = { hr, code }; s_cacheBytes += code.size() + 64; }
    return SUCCEEDED(hr);
}

// ---------------- vkd3d-shader ----------------
Vkd3d g_vkd3d;
void LoadVkd3d()
{
    if (g_opt.vkd3dDll.empty()) { g_vkd3d.why = "no --vkd3d <dll> given"; return; }
    HMODULE m = LoadLibraryA(g_opt.vkd3dDll.c_str());
    if (!m) { g_vkd3d.why = Fmt("LoadLibrary failed (error %lu)", GetLastError()); return; }
    g_vkd3d.compile = (void*)GetProcAddress(m, "vkd3d_shader_compile");
    g_vkd3d.freeMessages = (void*)GetProcAddress(m, "vkd3d_shader_free_messages");
    g_vkd3d.freeCode = (void*)GetProcAddress(m, "vkd3d_shader_free_shader_code");
    if (!g_vkd3d.compile || !g_vkd3d.freeMessages || !g_vkd3d.freeCode) { g_vkd3d.why = "entry points missing"; return; }
    auto ver = (PFN_vkd3d_shader_get_version)GetProcAddress(m, "vkd3d_shader_get_version");
    unsigned maj = 0, min = 0;
    if (ver) ver(&maj, &min);
    rep::Info(Fmt("vkd3d-shader %u.%u loaded", maj, min));
    g_vkd3d.loaded = true;
}

static const vkd3d_shader_compile_option kVkOpts[] = { { VKD3D_SHADER_COMPILE_OPTION_API_VERSION, VKD3D_SHADER_API_VERSION_1_19 } };

int Vkd3d::CompileHlsl(const std::string& src, bool pixel, std::vector<uint8_t>& dxbc)
{
    vkd3d_shader_hlsl_source_info hi{};
    hi.type = VKD3D_SHADER_STRUCTURE_TYPE_HLSL_SOURCE_INFO;
    hi.entry_point = "main";
    hi.profile = pixel ? "ps_5_0" : "vs_5_0";
    vkd3d_shader_compile_info ci{};
    ci.type = VKD3D_SHADER_STRUCTURE_TYPE_COMPILE_INFO;
    ci.next = &hi;
    ci.source.code = src.data();
    ci.source.size = src.size();
    ci.source_type = VKD3D_SHADER_SOURCE_HLSL;
    ci.target_type = VKD3D_SHADER_TARGET_DXBC_TPF;
    ci.options = kVkOpts;
    ci.option_count = 1;
    ci.log_level = VKD3D_SHADER_LOG_NONE;
    vkd3d_shader_code out{};
    char* msgs = nullptr;
    int rc = ((PFN_vkd3d_shader_compile)compile)(&ci, &out, &msgs);
    if (msgs) ((PFN_vkd3d_shader_free_messages)freeMessages)(msgs);   // unread
    dxbc.clear();
    if (rc >= 0 && out.code) dxbc.assign((const uint8_t*)out.code, (const uint8_t*)out.code + out.size);
    if (out.code) ((PFN_vkd3d_shader_free_shader_code)freeCode)(&out);
    return rc;
}

int Vkd3d::DxbcToSpirv(const std::vector<uint8_t>& dxbc, bool pixel)
{
    (void)pixel;
    vkd3d_shader_spirv_target_info st{};
    st.type = VKD3D_SHADER_STRUCTURE_TYPE_SPIRV_TARGET_INFO;
    st.entry_point = "main";
    st.environment = VKD3D_SHADER_SPIRV_ENVIRONMENT_VULKAN_1_0;
    vkd3d_shader_compile_info ci{};
    ci.type = VKD3D_SHADER_STRUCTURE_TYPE_COMPILE_INFO;
    ci.next = &st;
    ci.source.code = dxbc.data();
    ci.source.size = dxbc.size();
    ci.source_type = VKD3D_SHADER_SOURCE_DXBC_TPF;
    ci.target_type = VKD3D_SHADER_TARGET_SPIRV_BINARY;
    ci.options = kVkOpts;
    ci.option_count = 1;
    ci.log_level = VKD3D_SHADER_LOG_NONE;
    vkd3d_shader_code out{};
    char* msgs = nullptr;
    int rc = ((PFN_vkd3d_shader_compile)compile)(&ci, &out, &msgs);
    if (msgs) ((PFN_vkd3d_shader_free_messages)freeMessages)(msgs);
    if (out.code) ((PFN_vkd3d_shader_free_shader_code)freeCode)(&out);
    return rc;
}

// ---------------- DXBC ----------------
bool DxbcShaderTokens(const std::vector<uint8_t>& c, const uint32_t*& tok, size_t& n)
{
    if (c.size() < 32 || memcmp(c.data(), "DXBC", 4)) return false;
    uint32_t count;
    memcpy(&count, c.data() + 28, 4);
    for (uint32_t i = 0; i < count && 32 + 4 * i + 4 <= c.size(); i++)
    {
        uint32_t off;
        memcpy(&off, c.data() + 32 + 4 * i, 4);
        if (off + 8 > c.size()) continue;
        if (!memcmp(c.data() + off, "SHEX", 4) || !memcmp(c.data() + off, "SHDR", 4))
        {
            uint32_t size;
            memcpy(&size, c.data() + off + 4, 4);
            if (off + 8 + size > c.size()) return false;
            tok = (const uint32_t*)(c.data() + off + 8);
            n = size / 4;
            return true;
        }
    }
    return false;
}
bool DxbcHasDword(const std::vector<uint8_t>& c, uint32_t v)
{
    const uint32_t* t;
    size_t n;
    if (!DxbcShaderTokens(c, t, n)) return false;
    for (size_t i = 2; i < n; i++) if (t[i] == v) return true;
    return false;
}
bool DxbcGlobalFlags(const std::vector<uint8_t>& c, uint32_t& flags)
{
    flags = 0;
    const uint32_t* t;
    size_t n;
    if (!DxbcShaderTokens(c, t, n)) return false;
    // instructions start after the version and length tokens; dcl_globalFlags is opcode 106
    for (size_t i = 2; i < n;)
    {
        uint32_t op = t[i] & 0x7FF;
        uint32_t len = (t[i] >> 24) & 0x7F;
        if (op == 0x35)   // customdata: length in the next token
            len = i + 1 < n ? t[i + 1] : 0;
        if (op == 106) { flags = t[i] & 0x00FFF800; return true; }
        if (len == 0) break;
        i += len;
    }
    return true;
}
uint32_t EarlyDepthFlagMask()
{
    static uint32_t mask = [] {
        const char* a = "float4 main(float4 p : SV_Position) : SV_Target0 { return p; }";
        const char* b = "[earlydepthstencil] float4 main(float4 p : SV_Position) : SV_Target0 { return p; }";
        std::vector<uint8_t> ca, cb;
        uint32_t fa = 0, fb = 0;
        if (D3DCompileText(a, true, ca) < 0 || D3DCompileText(b, true, cb) < 0) return 0u;
        DxbcGlobalFlags(ca, fa);
        DxbcGlobalFlags(cb, fb);
        return fa ^ fb;
    }();
    return mask;
}

// ---------------- reflection ----------------
const CbInfo* Refl::CbAt(unsigned slot) const
{
    for (auto& c : cbs) if (c.slot == slot) return &c;
    return nullptr;
}
const CbVar* Refl::Var(unsigned slot, const char* name) const
{
    const CbInfo* c = CbAt(slot);
    if (!c) return nullptr;
    for (auto& v : c->vars) if (v.name == name) return &v;
    return nullptr;
}
Refl Reflect(const std::vector<uint8_t>& code)
{
    Refl r;
    ID3D11ShaderReflection* rf = nullptr;
    if (FAILED(D3DReflect(code.data(), code.size(), IID_ID3D11ShaderReflection, (void**)&rf)) || !rf) return r;
    D3D11_SHADER_DESC sd{};
    rf->GetDesc(&sd);
    auto sig = [](const D3D11_SIGNATURE_PARAMETER_DESC& p) {
        SigElem e;
        e.sem = p.SemanticName ? p.SemanticName : "";
        e.idx = p.SemanticIndex;
        e.reg = p.Register;
        e.mask = p.Mask;
        e.sv = p.SystemValueType;
        e.type = p.ComponentType;
        return e;
    };
    for (UINT i = 0; i < sd.InputParameters; i++) { D3D11_SIGNATURE_PARAMETER_DESC p{}; rf->GetInputParameterDesc(i, &p); r.in.push_back(sig(p)); }
    for (UINT i = 0; i < sd.OutputParameters; i++) { D3D11_SIGNATURE_PARAMETER_DESC p{}; rf->GetOutputParameterDesc(i, &p); r.out.push_back(sig(p)); }
    for (UINT i = 0; i < sd.BoundResources; i++)
    {
        D3D11_SHADER_INPUT_BIND_DESC b{};
        rf->GetResourceBindingDesc(i, &b);
        if (b.Type == D3D_SIT_CBUFFER)
        {
            CbInfo c;
            c.name = b.Name ? b.Name : "";
            c.slot = b.BindPoint;
            ID3D11ShaderReflectionConstantBuffer* cb = rf->GetConstantBufferByName(b.Name);
            D3D11_SHADER_BUFFER_DESC cd{};
            if (cb && SUCCEEDED(cb->GetDesc(&cd)))
            {
                c.size = cd.Size;
                for (UINT v = 0; v < cd.Variables; v++)
                {
                    D3D11_SHADER_VARIABLE_DESC vd{};
                    cb->GetVariableByIndex(v)->GetDesc(&vd);
                    c.vars.push_back({ vd.Name ? vd.Name : "", vd.StartOffset, vd.Size });
                }
            }
            r.cbs.push_back(c);
        }
        else
            for (UINT k = 0; k < std::max(1u, b.BindCount); k++) r.res.push_back({ (unsigned)b.Type, (unsigned)b.Dimension, b.BindPoint + k });
    }
    rf->Release();
    r.ok = true;
    return r;
}

// ---------------- signature expectations (2.2 - 2.4, U2) ----------------
struct Want { const char* sem; unsigned idx; unsigned comps; int type; };   // type -1: any
static unsigned Pop(unsigned m) { unsigned n = 0; for (; m; m >>= 1) n += m & 1; return n; }
static bool SemEq(const SigElem& e, const Want& w)
{
    return _stricmp(e.sem.c_str(), w.sem) == 0 && e.idx == w.idx && (w.comps == 0 || Pop(e.mask) == w.comps) &&
           (w.type < 0 || (int)e.type == w.type);
}
static std::string WantList(const std::vector<Want>& w)
{
    std::string s;
    for (auto& x : w) s += Fmt("%s%u/%u ", x.sem, x.idx, x.comps);
    return s;
}
// ordered: the signature must be exactly this list in this order
static bool OrderedSig(const std::vector<SigElem>& got, const std::vector<Want>& want, std::string& why)
{
    if (got.size() != want.size()) { why = Fmt("%zu elements, want %zu (%s)", got.size(), want.size(), WantList(want).c_str()); return false; }
    for (size_t i = 0; i < want.size(); i++)
        if (!SemEq(got[i], want[i]))
        {
            why = Fmt("element %zu is not %s%u with %u components (want order %s)", i, want[i].sem, want[i].idx, want[i].comps, WantList(want).c_str());
            return false;
        }
    return true;
}
// unordered: the same set
static bool SetSig(const std::vector<SigElem>& got, const std::vector<Want>& want, std::string& why)
{
    if (got.size() != want.size()) { why = Fmt("%zu elements, want %zu (%s)", got.size(), want.size(), WantList(want).c_str()); return false; }
    for (auto& w : want)
    {
        bool f = false;
        for (auto& g : got) f = f || SemEq(g, w);
        if (!f) { why = Fmt("%s%u (%u components) missing or of another type", w.sem, w.idx, w.comps); return false; }
    }
    return true;
}
static const int kU = D3D_REGISTER_COMPONENT_UINT32, kF = D3D_REGISTER_COMPONENT_FLOAT32;
static std::vector<Want> VSOutWant(uint32_t G, bool pl, bool cd)
{
    std::vector<Want> w = { { "SV_Position", 0, 4, kF }, { "COLOR", 0, 4, kF }, { "COLOR", 1, 4, kF }, { "TEXCOORD", 8, 4, kF } };
    if (pl) { w.push_back({ "TEXCOORD", 9, 3, kF }); w.push_back({ "TEXCOORD", 10, 3, kF }); }
    for (uint32_t t = 0; t < G; t++) w.push_back({ "TEXCOORD", t, 3, kF });
    if (cd) w.push_back({ "SV_ClipDistance", 0, 2, kF });
    return w;
}
static std::vector<Want> VSInWant(uint32_t comps)
{
    std::vector<Want> w = { { "POSITION", 0, 3, kF }, { "BLENDINDICES", 0, 3, kU } };
    if (comps & VC_NRM_) w.push_back({ "NORMAL", 0, 3, kF });
    if (comps & VC_NBT_) { w.push_back({ "BINORMAL", 0, 3, kF }); w.push_back({ "TANGENT", 0, 3, kF }); }
    if (comps & VC_COL0_) w.push_back({ "COLOR", 0, 4, kF });
    if (comps & VC_COL1_) w.push_back({ "COLOR", 1, 4, kF });
    for (uint32_t t = 0; t < 8; t++) if (comps & (VC_TEX0_ << t)) w.push_back({ "TEXCOORD", t, 2, kF });
    return w;
}
static std::vector<Want> PSInWant(uint32_t G, bool pl)
{
    std::vector<Want> w = { { "SV_Position", 0, 4, kF }, { "COLOR", 0, 4, kF }, { "COLOR", 1, 4, kF }, { "TEXCOORD", 8, 4, kF } };
    if (pl) { w.push_back({ "TEXCOORD", 9, 3, kF }); w.push_back({ "TEXCOORD", 10, 3, kF }); }
    for (uint32_t t = 0; t < G; t++) w.push_back({ "TEXCOORD", t, 3, kF });
    return w;
}
static std::vector<Want> PSOutWant(bool uintOut, bool depth)
{
    std::vector<Want> w = { { "SV_Target", 0, 4, uintOut ? kU : kF }, { "SV_Target", 1, 4, kF } };
    if (depth) w.push_back({ "SV_Depth", 0, 1, kF });
    return w;
}
static bool HasRes(const Refl& r, unsigned type, unsigned slot, int dim = -1)
{
    for (auto& x : r.res) if (x.type == type && x.slot == slot && (dim < 0 || (int)x.dim == dim)) return true;
    return false;
}
struct VarWant { const char* name; unsigned off; };
static bool CbLayout(const Refl& r, const char* cbName, unsigned size, const VarWant* v, size_t n, std::string& why)
{
    const CbInfo* c = r.CbAt(0);
    if (!c) { why = "no constant buffer at b0"; return false; }
    if (cbName && c->name != cbName) { why = Fmt("the b0 buffer is not named %s", cbName); return false; }
    if (c->size != size) { why = Fmt("b0 size %u, want %u", c->size, size); return false; }
    for (size_t i = 0; i < n; i++)
    {
        const CbVar* x = r.Var(0, v[i].name);
        if (!x) { why = Fmt("member %s not found", v[i].name); return false; }
        if (x->offset != v[i].off) { why = Fmt("member %s at %u, want %u", v[i].name, x->offset, v[i].off); return false; }
    }
    return true;
}
static const VarWant kUberVSVars[] = { { "proj", 0 }, { "depthp", 64 }, { "materials", 80 }, { "pixelOffset", 144 }, { "missingColor", 160 },
                                       { "cachedNormal", 176 }, { "cachedTangent", 192 }, { "cachedBinormal", 208 }, { "linePt", 224 },
                                       { "linePtTex", 240 }, { "vertexRound", 256 }, { "u_misc", 272 }, { "u_texMtx", 288 },
                                       { "u_postMtx", 320 }, { "u_chan", 352 } };
static const VarWant kUberPSVars[] = { { "colors", 0 }, { "konst", 64 }, { "alphaRef", 128 }, { "texDim", 144 }, { "indScale", 272 },
                                       { "indMtx", 336 }, { "zBias", 432 }, { "fogF", 464 }, { "fogI", 480 }, { "fogColor", 496 },
                                       { "fogRange", 512 }, { "depthParams", 560 }, { "zero", 576 }, { "zSlope", 592 }, { "efbScale", 608 },
                                       { "lightChan", 624 }, { "lightMat", 640 }, { "lightMisc", 704 }, { "texMode", 720 },
                                       { "u_misc0", 848 }, { "u_misc1", 864 }, { "u_misc2", 880 }, { "u_cc", 896 }, { "u_ac", 960 },
                                       { "u_ind", 1024 }, { "u_order", 1088 }, { "u_ksel", 1120 } };
static const VarWant kLightVars[] = { { "lightChan", 624 }, { "lightMat", 640 }, { "lightMisc", 704 } };

// ---------------- the compile group ----------------
enum Kind { kVS, kPS, kUberVS, kUberPS };
struct Job
{
    Kind kind;
    std::string label;   // key name + setting
    Setting set;
    VSKey vk{};
    PSKey pk{};
    std::string text;
};

struct CompileAggs
{
    std::map<std::string, std::unique_ptr<Agg>> m;
    std::mutex mm;
    std::string prefix;   // "newonly/" in the new-build-only group
    Agg& Get(const std::string& id)
    {
        std::lock_guard<std::mutex> l(mm);
        auto& p = m[id];
        if (!p) p.reset(new Agg(prefix + id));
        return *p;
    }
};

static const char* KindName(Kind k) { return k == kVS ? "vs" : k == kPS ? "ps" : k == kUberVS ? "ubervs" : "uberps"; }

static void CheckJob(Job& j, CompileAggs& A, uint32_t earlyMask)
{
    bool pixel = j.kind == kPS || j.kind == kUberPS;
    std::string kn = KindName(j.kind);
    std::vector<uint8_t> code;
    long hr = 0;
    CachedD3D(j.text, pixel, code, hr);
    std::string where = j.label + " [" + j.set.Name() + "]";
    std::string keyd = j.kind == kVS ? " " + KeyDesc(j.vk) : j.kind == kPS ? " " + KeyDesc(j.pk) : "";
    A.Get("2.1.d3dcompile." + kn).Add(SUCCEEDED(hr), Fmt("hr 0x%08lx for ", (unsigned long)hr) + where + keyd);
    if (g_vkd3d.loaded && !j.set.MsOnly())
    {
        std::vector<uint8_t> dx;
        int rc = g_vkd3d.CompileHlsl(j.text, pixel, dx);
        A.Get("2.1.vkd3d-hlsl." + kn).Add(rc >= 0, Fmt("vkd3d rc %d for ", rc) + where + keyd);
        if (rc >= 0)
        {
            int rs = g_vkd3d.DxbcToSpirv(dx, pixel);
            A.Get("2.1.vkd3d-spirv." + kn).Add(rs >= 0, Fmt("vkd3d rc %d (DXBC to SPIR-V) for ", rs) + where);
            if (j.kind == kVS) A.Get("V11.K.vkd3d").Add(DxbcHasDword(dx, 0x3F7FFFFEu), "constant 0x3F7FFFFE not in the vkd3d DXBC of " + where);
            if (j.kind == kPS && earlyMask)
            {
                uint32_t f = 0;
                DxbcGlobalFlags(dx, f);
                bool want = (j.pk.flags & PSF_EARLY_Z) && !j.pk.perPixelDepth;
                A.Get("P23.vkd3d").Add(((f & earlyMask) != 0) == want, Fmt("early depth attribute %s, want %s, ", (f & earlyMask) ? "on" : "off", want ? "on" : "off") + where);
            }
        }
    }
    if (FAILED(hr)) return;
    Refl r = Reflect(code);
    if (!r.ok) { A.Get("reflect").Bad("D3DReflect failed for " + where); return; }
    std::string why;
    switch (j.kind)
    {
    case kVS:
    {
        uint32_t G = TexGensOf(j.vk);
        A.Get("2.2.vs-inputs").Add(SetSig(r.in, VSInWant(j.vk.components), why), where + ": " + why);
        A.Get("2.3.vs-outputs").Add(OrderedSig(r.out, VSOutWant(G, j.set.pl, j.set.cd), why), where + ": " + why);
        const CbInfo* c = r.CbAt(0);
        A.Get("1.5/2.5.vs-b0").Add(c && c->size == 272, where + Fmt(": b0 size %u, want 272", c ? c->size : 0));
        A.Get("2.5/2.6.vs-t0-xf").Add(HasRes(r, D3D_SIT_TEXTURE, 0, D3D_SRV_DIMENSION_BUFFER), where + ": no Buffer at t0");
        A.Get("V11.K.d3dcompile").Add(DxbcHasDword(code, 0x3F7FFFFEu), "constant 0x3F7FFFFE not in the DXBC of " + where);
        break;
    }
    case kPS:
    {
        uint32_t G = TexGensOf(j.pk);
        bool pl = (j.pk.flags & PSF_PIXEL_LIGHTING) != 0, ms = (j.pk.flags & PSF_MANUAL_SAMPLING) != 0;
        A.Get("2.3.ps-inputs").Add(OrderedSig(r.in, PSInWant(G, pl), why), where + ": " + why);
        A.Get("2.4.ps-outputs").Add(SetSig(r.out, PSOutWant((j.pk.flags & PSF_UINT_OUT) != 0, j.pk.perPixelDepth != 0), why), where + ": " + why);
        // Reflection lists only the buffers and resources the compiled code uses (FIX1 F2): a shader
        // that reads no constant has no b0, and a lighting block whose result is unused leaves no
        // t8. So b0 may be absent; when present its size is the specified one. t8 may be absent
        // with PSF_PIXEL_LIGHTING, must be a Buffer when present, and is never present without it.
        const CbInfo* c = r.CbAt(0);
        unsigned want = ms ? 848 : pl ? 720 : 624;
        A.Get("2.7.ps-b0-size").Add(!c || c->size == want, where + Fmt(": b0 size %u, want %u (or no b0)", c ? c->size : 0, want));
        if ((pl || ms) && c) A.Get("2.7.ps-light-names").Add(CbLayout(r, nullptr, want, kLightVars, 3, why), where + ": " + why);
        bool t8any = false;
        for (auto& x : r.res) t8any = t8any || (x.slot == 8 && x.type != D3D_SIT_SAMPLER);
        bool t8buf = HasRes(r, D3D_SIT_TEXTURE, 8, D3D_SRV_DIMENSION_BUFFER);
        A.Get("2.5/L6.ps-t8-xf").Add(pl ? (!t8any || t8buf) : !t8any,
                                    where + (pl ? ": t8 is not a Buffer with PSF_PIXEL_LIGHTING" : ": a resource at t8 without PSF_PIXEL_LIGHTING"));
        if (earlyMask)
        {
            uint32_t f = 0;
            DxbcGlobalFlags(code, f);
            bool w = (j.pk.flags & PSF_EARLY_Z) && !j.pk.perPixelDepth;
            A.Get("P23.d3dcompile").Add(((f & earlyMask) != 0) == w, Fmt("early depth attribute %s, want %s, ", (f & earlyMask) ? "on" : "off", w ? "on" : "off") + where);
        }
        break;
    }
    case kUberVS:
        A.Get("U1.3/U1.4.VSConst").Add(CbLayout(r, "VSConst", 368, kUberVSVars, std::size(kUberVSVars), why), where + ": " + why);
        A.Get("U2.3.VSIn").Add(SetSig(r.in, VSInWant(VC_NRM_ | VC_NBT_ | VC_COL0_ | VC_COL1_ | 0xFF00u), why), where + ": " + why);
        A.Get("U2.5-U2.8.VSOut").Add(OrderedSig(r.out, VSOutWant(8, j.set.pl, j.set.cd), why), where + ": " + why);
        A.Get("U1.3.xf-t0").Add(HasRes(r, D3D_SIT_TEXTURE, 0, D3D_SRV_DIMENSION_BUFFER), where + ": no Buffer at t0");
        break;
    case kUberPS:
        A.Get("U8.1/U8.2.PSConst").Add(CbLayout(r, "PSConst", 1152, kUberPSVars, std::size(kUberPSVars), why), where + ": " + why);
        A.Get("12.3.uberps-outputs").Add(SetSig(r.out, PSOutWant(false, true), why), where + ": " + why);
        break;
    }
}

void GroupCompile() { GroupCompileKeys(false); }

// newOnly = false: every key except the A5 ones (default group "compile"); true: only the A5 keys
// (NewOnlyVS / NewOnlyPS), ids prefixed "newonly/", no ubershaders (group "newonly").
void GroupCompileKeys(bool newOnly)
{
    const std::string pre = newOnly ? "newonly/" : "";
    uint32_t earlyMask = EarlyDepthFlagMask();
    if (!earlyMask) rep::Fail(pre + "P23.probe", "could not find the early-depth flag with the probe shaders");
    if (!g_vkd3d.loaded) rep::Skip(pre + "2.1.vkd3d", g_vkd3d.why);
    std::vector<NamedVS> vsAll, vsSub;
    std::vector<NamedPS> psAll, psSub;
    size_t vStride = g_opt.quick ? 16 : 1, pStride = g_opt.quick ? 64 : 1;
    // the stride applies to the keys of this group (so --quick still covers some A5 list keys)
    std::vector<NamedVS> vsl;
    std::vector<NamedPS> psl;
    for (auto& k : g_vsList) if (NewOnlyVS(k.k) == newOnly) vsl.push_back(k);
    for (auto& k : g_psList) if (NewOnlyPS(k.k) == newOnly) psl.push_back(k);
    for (size_t i = 0; i < vsl.size(); i += vStride) vsAll.push_back(vsl[i]);
    for (size_t i = 0; i < psl.size(); i += pStride) psAll.push_back(psl[i]);
    for (auto& k : SyntheticVS()) if (NewOnlyVS(k.k) == newOnly) vsAll.push_back(k);
    for (auto& k : SyntheticPS()) if (NewOnlyPS(k.k) == newOnly) psAll.push_back(k);
    rep::Info(Fmt("compile%s: %zu vertex and %zu pixel keys (A5 keys %s)", newOnly ? " (newonly)" : "", vsAll.size(), psAll.size(),
                  newOnly ? "only" : "excluded"));
    // keys for the single-factor settings: all with --exhaustive; else every 4th list key and all
    // synthetic keys (full) or every 4th of the quick set (quick)
    size_t sub = g_opt.exhaustive ? 1 : 4;
    for (size_t i = 0; i < vsAll.size(); i++) if (i % sub == 0 || (!g_opt.quick && vsAll[i].name.rfind("syn.", 0) == 0)) vsSub.push_back(vsAll[i]);
    for (size_t i = 0; i < psAll.size(); i++) if (i % sub == 0 || (!g_opt.quick && psAll[i].name.rfind("syn.", 0) == 0)) psSub.push_back(psAll[i]);

    struct Plan { Setting s; bool all; };
    std::vector<Plan> plans = { { DefaultSetting(), true }, { AllOnSetting(), true } };
    for (auto& s : SingleFactorSettings()) if (s.pl || s.cd || s.sm || s.interp[0]) plans.push_back({ s, false });

    std::vector<Job> jobs;
    std::set<uint64_t> seen;
    for (auto& p : plans)
    {
        p.s.Apply();
        auto& vl = p.all ? vsAll : vsSub;
        auto& pl = p.all ? psAll : psSub;
        for (auto& k : vl)
        {
            bool ok;
            Job j{ kVS, k.name, p.s, k.k, {}, GenVS(k.k, ok) };
            if (!ok || !seen.insert(TextHash(j.text) * 2).second) continue;
            jobs.push_back(std::move(j));
        }
        for (auto& k : pl)
        {
            bool ok;
            Job j{ kPS, k.name, p.s, {}, k.k, GenPS(k.k, ok) };
            if (!ok || !seen.insert(TextHash(j.text) * 2 + 1).second) continue;
            jobs.push_back(std::move(j));
        }
        if (newOnly) continue;   // the ubershaders are checked in the default group
        Job u{ kUberVS, "ubervs", p.s, {}, {}, GenerateUberVertexShader() };
        if (seen.insert(TextHash(u.text) * 2).second) jobs.push_back(std::move(u));
        Job q{ kUberPS, "uberps", p.s, {}, {}, GenerateUberPixelShader() };
        if (seen.insert(TextHash(q.text) * 2 + 1).second) jobs.push_back(std::move(q));
    }
    DefaultSetting().Apply();
    rep::Info(Fmt("compile: %zu distinct sources (%zu settings), %u threads", jobs.size(), plans.size(),
                  g_opt.jobs ? g_opt.jobs : std::thread::hardware_concurrency()));
    CompileAggs A;
    A.prefix = pre;
    std::atomic<size_t> done{ 0 };
    auto t0 = std::chrono::steady_clock::now();
    ParallelFor(jobs.size(), [&](size_t i) {
        CheckJob(jobs[i], A, earlyMask);
        jobs[i].text.clear();
        jobs[i].text.shrink_to_fit();
        size_t d = ++done;
        if (d % 1000 == 0)
            rep::Info(Fmt("compile: %zu / %zu (%.0f s)", d, jobs.size(), std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count()));
    });
    for (auto& kv : A.m) kv.second->Emit();
}
