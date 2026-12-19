// SPDX-License-Identifier: GPL-3.0-or-later
// C3e acceptance tests: the GX shader generators (shadergen.h / shadergen.cpp) and the
// ubershader holes U1-U14 of ubershader.cpp, written from C3e-SPEC.md v2 + addenda 1 and 2 only.
//
// Build (Windows, clang-cl, C++20; vcvars64 environment):
//   tests\build.cmd <TREE> <OUT>
// which runs, in effect:
//   clang-cl /nologo /std:c++20 /EHsc /O2 /W3 /I<TREE>\runtime\gx /I<TREE>\runtime
//            /I<tests>\vkd3d-include tests\c3e_*.cpp <TREE>\runtime\gx\shadergen.cpp
//            <TREE>\runtime\gx\ubershader.cpp /Fe<OUT>\c3e_test.exe
//            d3d11.lib d3dcompiler.lib dxguid.lib
// (vkd3d-include: the folder holding the public vkd3d_shader.h and vkd3d_types.h; build.cmd
// takes it from %VKD3D_INCLUDE%, else from <tests>\..\reference\vkd3d\include.)
//
// Run:
//   c3e_test.exe --data <dir with vs_keys.bin, ps_keys.bin> [--vkd3d <libvkd3d-shader-1.dll> [--vkd3d-render]]
//                [--group iface|gen|compile|render|a1|newonly]... [--quick] [--exhaustive] [--jobs N]
//                [--record <dir> | --check <dir>]
//   --vkd3d-render (follow-up T3): every render / newonly case is drawn a second time from the DXBC
//   that vkd3d-shader makes of the same text (the compiler of the Vulkan, OpenGL and Android paths),
//   on the same WARP device, and compared pixel-exactly with the D3DCompile draw
//   ("render.vkd3d.equals-d3dcompile"). Off by default (it doubles the render time).
//   The render group also holds pinned edge cases (V3, V7.2, V11, V12.3-V12.5, P12 mode 2, P19
//   range centre) and newonly the manual-sampling edges (M2, M3, M5, M7): see "pinned edge cases"
//   in c3e_render.cpp. They carry their own expectations and need no golden record.
//   Default: every group except a1 and newonly (both new build only). newonly holds every
//   compile and render check on the keys of addendum 2 A5, chosen by key property: pixel keys with
//   PSF_MANUAL_SAMPLING and vertex keys whose texgen 0 is an emboss texgen; their ids start with
//   "newonly/" and they get no golden record. The default compile / render groups skip those keys.
//   --quick: the fixed subset documented in each group (a few minutes). Output: "PASS <id>", "FAIL <id>: <detail>", "SKIP <id>: <why>", "# ..." info lines,
//   then "RESULT passed=<n> failed=<n> skipped=<n>"; exit code 0 when nothing failed, else 1.
//
// Output rule (C3e test brief): the program never prints or writes generated shader text,
// compiler messages, disassembly or reflection names. Shader text is only searched for the tokens
// the spec fixes; compiler message blobs are released unread; only return codes are reported.
#include "c3e_common.h"

#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>

#include <chrono>
#include <cstdarg>
#include <thread>

Options g_opt;

namespace rep
{
static std::mutex s_m;
static std::atomic<int> s_pass{ 0 }, s_fail{ 0 }, s_skip{ 0 };
void Pass(const std::string& id, const std::string& d)
{
    std::lock_guard<std::mutex> l(s_m);
    s_pass++;
    if (d.empty()) printf("PASS %s\n", id.c_str()); else printf("PASS %s (%s)\n", id.c_str(), d.c_str());
    fflush(stdout);
}
void Fail(const std::string& id, const std::string& d)
{
    std::lock_guard<std::mutex> l(s_m);
    s_fail++;
    printf("FAIL %s: %s\n", id.c_str(), d.c_str());
    fflush(stdout);
}
void Skip(const std::string& id, const std::string& why)
{
    std::lock_guard<std::mutex> l(s_m);
    s_skip++;
    printf("SKIP %s: %s\n", id.c_str(), why.c_str());
    fflush(stdout);
}
void Check(bool ok, const std::string& id, const std::string& d) { if (ok) Pass(id); else Fail(id, d); }
void Info(const std::string& line)
{
    std::lock_guard<std::mutex> l(s_m);
    printf("# %s\n", line.c_str());
    fflush(stdout);
}
int Failed() { return s_fail; }
int Passed() { return s_pass; }
int Skipped() { return s_skip; }
}   // namespace rep

static const size_t kMaxFailLines = 25;
std::string g_aggPrefix;

void Agg::Ok() { std::lock_guard<std::mutex> l(m); items++; }
void Agg::Bad(const std::string& d)
{
    std::lock_guard<std::mutex> l(m);
    items++;
    fails++;
    if (lines.size() < kMaxFailLines) lines.push_back(d);
}
void Agg::Emit()
{
    if (items == 0) { rep::Skip(id, "no items"); return; }
    if (fails == 0) { rep::Pass(id, Fmt("%zu items", items)); return; }
    for (auto& l : lines) rep::Fail(id, l);
    if (fails > lines.size()) rep::Fail(id, Fmt("%zu more failing items not listed (%zu of %zu failed)", fails - lines.size(), fails, items));
}

std::string Fmt(const char* f, ...)
{
    char b[2048];
    va_list a;
    va_start(a, f);
    vsnprintf(b, sizeof b, f, a);
    va_end(a);
    return b;
}
std::string Hex(const void* p, size_t n)
{
    static const char* d = "0123456789abcdef";
    std::string s;
    const uint8_t* b = (const uint8_t*)p;
    for (size_t i = 0; i < n; i++) { s += d[b[i] >> 4]; s += d[b[i] & 15]; }
    return s;
}

bool GroupOn(const char* g)
{
    if (g_opt.groups.empty()) return std::string(g) != "a1" && std::string(g) != "newonly";
    for (auto& x : g_opt.groups) if (x == g) return true;
    return false;
}

std::string Setting::Name() const
{
    std::string i = interp;
    while (!i.empty() && i.back() == ' ') i.pop_back();
    return Fmt("pl=%d,cd=%d,sm=%d,interp=%s", pl, cd, sm, i.empty() ? "none" : i.c_str());
}
void Setting::Apply() const
{
    g_pixelLighting = pl;
    g_gxClipDistance = cd;
    g_gxScalarTevMask = sm;
    g_interpModifier = interp;
}
Setting DefaultSetting() { return Setting{}; }
std::vector<Setting> SingleFactorSettings()
{
    std::vector<Setting> v(6);
    v[1].pl = true;
    v[2].cd = true;
    v[3].sm = true;
    v[4].interp = "centroid ";
    v[5].interp = "sample ";
    return v;
}
Setting AllOnSetting()
{
    Setting s;
    s.pl = s.cd = s.sm = true;
    s.interp = "centroid ";
    return s;
}

uint64_t TextHash(const std::string& s)
{
    uint64_t h = 1469598103934665603ull;
    for (unsigned char c : s) h = (h ^ c) * 1099511628211ull;
    return h ^ ((uint64_t)s.size() << 48);
}
static bool IdChar(char c) { return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '_'; }
size_t CountToken(const std::string& t, const char* tok)
{
    size_t n = 0, L = strlen(tok);
    for (size_t p = t.find(tok); p != std::string::npos; p = t.find(tok, p + 1))
    {
        bool l = p == 0 || !IdChar(t[p - 1]) || !IdChar(tok[0]);
        bool r = p + L >= t.size() || !IdChar(t[p + L]) || !IdChar(tok[L - 1]);
        if (l && r) n++;
    }
    return n;
}
bool HasToken(const std::string& t, const char* tok) { return CountToken(t, tok) > 0; }

std::string GenVS(const VSKey& k, bool& ok)
{
    try { ok = true; return GenerateVertexShader(k); }
    catch (...) { ok = false; return std::string(); }
}
std::string GenPS(const PSKey& k, bool& ok)
{
    try { ok = true; return GeneratePixelShader(k); }
    catch (...) { ok = false; return std::string(); }
}

void ParallelFor(size_t n, const std::function<void(size_t)>& fn)
{
    unsigned t = g_opt.jobs ? g_opt.jobs : std::max(1u, std::thread::hardware_concurrency());
    std::atomic<size_t> next{ 0 };
    std::vector<std::thread> th;
    for (unsigned i = 0; i < t; i++)
        th.emplace_back([&] {
            for (size_t j; (j = next++) < n;) fn(j);
        });
    for (auto& x : th) x.join();
}

// ======================= group iface: 1.2 - 1.7, P14.1 =======================
static bool s_initPL, s_initCD, s_initSM;
static std::string s_initInterp;
static bool s_initInterpNull;

void GroupIface()
{
#define OFF(T, f, v) rep::Check(offsetof(T, f) == (v), #T "." #f, Fmt("offset %zu, want %d", offsetof(T, f), (int)(v)))
    // 1.2
    rep::Check(sizeof(VSKey) == 96, "1.2.size", Fmt("sizeof(VSKey) = %zu, want 96", sizeof(VSKey)));
    OFF(VSKey, components, 0); OFF(VSKey, numTexGens, 4); OFF(VSKey, dualTex, 8); OFF(VSKey, texMtxInfo, 12);
    OFF(VSKey, postMtxInfo, 44); OFF(VSKey, chan, 76); OFF(VSKey, numColorChans, 92);
    // 1.3
    rep::Check(sizeof(PSKey) == 300, "1.3.size", Fmt("sizeof(PSKey) = %zu, want 300", sizeof(PSKey)));
    OFF(PSKey, numTevStages, 0); OFF(PSKey, numTexGens, 4); OFF(PSKey, numIndStages, 8); OFF(PSKey, colorComb, 12);
    OFF(PSKey, alphaComb, 76); OFF(PSKey, tevOrder, 140); OFF(PSKey, tevInd, 172); OFF(PSKey, ksel, 236);
    OFF(PSKey, indOrder, 268); OFF(PSKey, alphaFunc, 272); OFF(PSKey, zTexType, 276); OFF(PSKey, fogType, 280);
    OFF(PSKey, pixelFormat, 284); OFF(PSKey, dstAlphaEnable, 288); OFF(PSKey, perPixelDepth, 292); OFF(PSKey, flags, 296);
    // 1.2 / 1.3 equality: byte-wise over the whole struct
    {
        bool ok = true;
        for (size_t b = 0; b < sizeof(VSKey) * 8; b++)
        {
            VSKey a, c;
            memset(&a, 0, sizeof a);
            memset(&c, 0, sizeof c);
            ((uint8_t*)&c)[b / 8] ^= (uint8_t)(1u << (b % 8));
            if (a == c || !(a == a)) { ok = false; break; }
        }
        rep::Check(ok, "1.2.equality", "operator== is not byte-wise over all 96 bytes");
        ok = true;
        for (size_t b = 0; b < sizeof(PSKey) * 8; b++)
        {
            PSKey a, c;
            memset(&a, 0, sizeof a);
            memset(&c, 0, sizeof c);
            ((uint8_t*)&c)[b / 8] ^= (uint8_t)(1u << (b % 8));
            if (a == c || !(a == a)) { ok = false; break; }
        }
        rep::Check(ok, "1.3.equality", "operator== is not byte-wise over all 300 bytes");
    }
    // 1.4
    rep::Check(PSF_DITHER == 1u && PSF_EARLY_Z == 2u && PSF_ZFREEZE == 4u && PSF_LOGIC_HELP == 8u &&
                   PSF_LOGIC_SHIFT == 4u && PSF_UINT_OUT == 256u && PSF_PIXEL_LIGHTING == 512u && PSF_MANUAL_SAMPLING == 1024u,
               "1.4", Fmt("values %u %u %u %u %u %u %u %u", (unsigned)PSF_DITHER, (unsigned)PSF_EARLY_Z, (unsigned)PSF_ZFREEZE,
                          (unsigned)PSF_LOGIC_HELP, (unsigned)PSF_LOGIC_SHIFT, (unsigned)PSF_UINT_OUT,
                          (unsigned)PSF_PIXEL_LIGHTING, (unsigned)PSF_MANUAL_SAMPLING));
    // 1.5
    rep::Check(sizeof(VSConstants) == 272 && alignof(VSConstants) == 16, "1.5.size",
               Fmt("sizeof %zu align %zu, want 272 / 16", sizeof(VSConstants), alignof(VSConstants)));
    OFF(VSConstants, proj, 0); OFF(VSConstants, depth, 64); OFF(VSConstants, materials, 80); OFF(VSConstants, pixelOffset, 144);
    OFF(VSConstants, missingColor, 160); OFF(VSConstants, cachedNormal, 176); OFF(VSConstants, cachedTangent, 192);
    OFF(VSConstants, cachedBinormal, 208); OFF(VSConstants, linePt, 224); OFF(VSConstants, linePtTex, 240);
    OFF(VSConstants, vertexRound, 256);
    rep::Check(sizeof(UberVSConstants) == 368 && offsetof(UberVSConstants, u) == 272, "1.5.UberVSConstants",
               Fmt("size %zu, u at %zu", sizeof(UberVSConstants), offsetof(UberVSConstants, u)));
    rep::Check(272 + offsetof(UberVSParams, texMtxInfo) == 288 && 272 + offsetof(UberVSParams, postMtxInfo) == 320 &&
                   272 + offsetof(UberVSParams, chan) == 352, "1.5.UberVSParams", "misc/texMtxInfo/postMtxInfo/chan not at 272/288/320/352");
    // 1.6
    rep::Check(sizeof(PSConstants) == 848 && alignof(PSConstants) == 16, "1.6.size",
               Fmt("sizeof %zu align %zu, want 848 / 16", sizeof(PSConstants), alignof(PSConstants)));
    OFF(PSConstants, colors, 0); OFF(PSConstants, konst, 64); OFF(PSConstants, alphaRef, 128); OFF(PSConstants, texDim, 144);
    OFF(PSConstants, indTexScale, 272); OFF(PSConstants, indTexMtx, 336); OFF(PSConstants, zBias, 432); OFF(PSConstants, fogF, 464);
    OFF(PSConstants, fogI, 480); OFF(PSConstants, fogColor, 496); OFF(PSConstants, fogRange, 512); OFF(PSConstants, depthParams, 560);
    OFF(PSConstants, zero, 576); OFF(PSConstants, zSlope, 592); OFF(PSConstants, efbScale, 608); OFF(PSConstants, lightChan, 624);
    OFF(PSConstants, lightMat, 640); OFF(PSConstants, lightMisc, 704); OFF(PSConstants, texMode, 720);
    rep::Check(sizeof(UberPSConstants) == 1152 && offsetof(UberPSConstants, u) == 848, "1.6.UberPSConstants",
               Fmt("size %zu, u at %zu", sizeof(UberPSConstants), offsetof(UberPSConstants, u)));
    rep::Check(848 + offsetof(UberPSParams, misc1) == 864 && 848 + offsetof(UberPSParams, misc2) == 880 &&
                   848 + offsetof(UberPSParams, colorComb) == 896 && 848 + offsetof(UberPSParams, alphaComb) == 960 &&
                   848 + offsetof(UberPSParams, tevInd) == 1024 && 848 + offsetof(UberPSParams, tevOrder) == 1088 &&
                   848 + offsetof(UberPSParams, ksel) == 1120, "1.6.UberPSParams", "state words not at 848..1120 as 1.6 lists");
#undef OFF
    // 1.7 initial values (recorded at program start, before any setting was applied)
    rep::Check(!s_initPL, "1.7.g_pixelLighting.initial", "initial value true, want false");
    rep::Check(!s_initCD, "1.7.g_gxClipDistance.initial", "initial value true, want false");
    rep::Check(!s_initSM, "1.7.g_gxScalarTevMask.initial", "initial value true, want false");
    rep::Check(!s_initInterpNull && s_initInterp.empty(), "1.7.g_interpModifier.initial",
               s_initInterpNull ? "initial value null, want \"\"" : Fmt("initial length %zu, want 0", s_initInterp.size()));
    // 1.3 key file sizes (data)
    rep::Check(g_vsList.size() == 442, "1.2.vs_keys.bin", Fmt("%zu keys, want 442", g_vsList.size()));
    rep::Check(g_psList.size() == 4307, "1.3.ps_keys.bin", Fmt("%zu keys, want 4307 (1,292,100 bytes)", g_psList.size()));
    // P14.1: every alpha-function word of 8 bits (comp0, comp1, logic)
    {
        Agg a("P14.1");
        for (uint32_t f = 0; f < 256; f++)
        {
            int got = AlphaTestPretest(f), want = RefAlphaPretest(f);
            a.Add(got == want, Fmt("alphaFunc 0x%02x (comp0 %u comp1 %u logic %u): got %d, want %d", f, f & 7, (f >> 3) & 7, f >> 6, got, want));
        }
        a.Emit();
    }
}

int RefAlphaPretest(uint32_t f)
{
    uint32_t c0 = f & 7, c1 = (f >> 3) & 7, lg = (f >> 6) & 3;
    bool a0 = c0 == 7, a1 = c1 == 7, n0 = c0 == 0, n1 = c1 == 0;
    switch (lg)
    {
    case 0:
        if (a0 && a1) return 1;
        if (n0 || n1) return 0;
        break;
    case 1:
        if (a0 || a1) return 1;
        if (n0 && n1) return 0;
        break;
    case 2:
        if ((a0 && n1) || (n0 && a1)) return 1;
        if ((a0 && a1) || (n0 && n1)) return 0;
        break;
    default:
        if ((a0 && n1) || (n0 && a1)) return 0;
        if ((a0 && a1) || (n0 && n1)) return 1;
        break;
    }
    return -1;
}

// ======================= group gen =======================
static const VSKey& FirstVS() { static VSKey k = g_vsList.empty() ? DisplayVSKey() : g_vsList[0].k; return k; }
static const PSKey& FirstPS() { static PSKey k = g_psList.empty() ? DisplayPSKey(2) : g_psList[0].k; return k; }

void GroupGen()
{
    std::vector<NamedVS> vs = g_vsList, svs = SyntheticVS();
    std::vector<NamedPS> ps = g_psList, sps = SyntheticPS();
    vs.insert(vs.end(), svs.begin(), svs.end());
    ps.insert(ps.end(), sps.begin(), sps.end());
    const Setting base = DefaultSetting();

    // 1.8 never throws (every list key and synthetic key, base and all-on settings)
    for (const Setting& s : { base, AllOnSetting() })
    {
        s.Apply();
        Agg a("1.8.nothrow[" + s.Name() + "]");
        for (auto& k : vs) { bool ok; GenVS(k.k, ok); a.Add(ok, "GenerateVertexShader threw for " + k.name + " key " + KeyDesc(k.k)); }
        for (auto& k : ps) { bool ok; GenPS(k.k, ok); a.Add(ok, "GeneratePixelShader threw for " + k.name + " key " + KeyDesc(k.k)); }
        a.Emit();
    }
    base.Apply();

    // 1.8 / 2.1 determinism: same key twice gives the same text
    std::vector<uint64_t> hv(vs.size()), hp(ps.size());
    {
        Agg a("2.1.deterministic");
        for (size_t i = 0; i < vs.size(); i++)
        {
            bool o1, o2;
            std::string t1 = GenVS(vs[i].k, o1), t2 = GenVS(vs[i].k, o2);
            hv[i] = TextHash(t1);
            a.Add(t1 == t2, "vertex text differs between two calls for " + vs[i].name);
        }
        for (size_t i = 0; i < ps.size(); i++)
        {
            bool o1, o2;
            std::string t1 = GenPS(ps[i].k, o1), t2 = GenPS(ps[i].k, o2);
            hp[i] = TextHash(t1);
            a.Add(t1 == t2, "pixel text differs between two calls for " + ps[i].name);
        }
        bool u = GenerateUberVertexShader() == GenerateUberVertexShader() && GenerateUberPixelShader() == GenerateUberPixelShader();
        a.Add(u, "an ubershader text differs between two calls");
        a.Add(PixelLightingHLSL() == PixelLightingHLSL(), "L6: PixelLightingHLSL differs between two calls");
        a.Emit();
    }
    // 1.8 thread safety: 8 threads generate every key at once; texts equal the one-thread texts
    {
        Agg a("1.8.threads");
        std::vector<std::vector<uint64_t>> tv(8, std::vector<uint64_t>(vs.size())), tp(8, std::vector<uint64_t>(ps.size()));
        std::vector<std::thread> th;
        for (int t = 0; t < 8; t++)
            th.emplace_back([&, t] {
                // each thread walks the lists from its own start so different keys overlap in time
                for (size_t j = 0; j < vs.size(); j++)
                {
                    size_t i = (j + t * 37) % vs.size();
                    bool ok;
                    tv[t][i] = TextHash(GenVS(vs[i].k, ok));
                }
                for (size_t j = 0; j < ps.size(); j++)
                {
                    size_t i = (j + t * 541) % ps.size();
                    bool ok;
                    tp[t][i] = TextHash(GenPS(ps[i].k, ok));
                }
            });
        for (auto& x : th) x.join();
        for (int t = 0; t < 8; t++)
        {
            for (size_t i = 0; i < vs.size(); i++) a.Add(tv[t][i] == hv[i], Fmt("thread %d: vertex text differs from one-thread text for ", t) + vs[i].name);
            for (size_t i = 0; i < ps.size(); i++) a.Add(tp[t][i] == hp[i], Fmt("thread %d: pixel text differs from one-thread text for ", t) + ps[i].name);
        }
        a.Emit();
    }
    // 1.7 each global changes the text where it applies
    {
        auto txtVS = [](const Setting& s, const VSKey& k) { s.Apply(); bool ok; return GenVS(k, ok); };
        auto txtPS = [](const Setting& s, const PSKey& k) { s.Apply(); bool ok; return GenPS(k, ok); };
        Setting pl = base, cd = base, sm = base, ce = base, sa = base;
        pl.pl = true; cd.cd = true; sm.sm = true; ce.interp = "centroid "; sa.interp = "sample ";
        const VSKey& kv = FirstVS();
        PSKey kp = FirstPS();
        rep::Check(txtVS(base, kv) != txtVS(pl, kv), "1.7.g_pixelLighting.vs", "vertex text unchanged by g_pixelLighting for vs_keys[0]");
        rep::Check(txtVS(base, kv) != txtVS(cd, kv), "1.7.g_gxClipDistance.vs", "vertex text unchanged by g_gxClipDistance for vs_keys[0]");
        rep::Check(txtPS(base, kp) != txtPS(sm, kp), "1.7.g_gxScalarTevMask.ps", "pixel text unchanged by g_gxScalarTevMask for ps_keys[0]");
        rep::Check(txtPS(base, kp) != txtPS(ce, kp), "1.7.g_interpModifier.ps.centroid", "pixel text unchanged by \"centroid \" for ps_keys[0]");
        rep::Check(txtPS(base, kp) != txtPS(sa, kp), "1.7.g_interpModifier.ps.sample", "pixel text unchanged by \"sample \" for ps_keys[0]");
        auto uv = [](const Setting& s) { s.Apply(); return GenerateUberVertexShader(); };
        auto up = [](const Setting& s) { s.Apply(); return GenerateUberPixelShader(); };
        rep::Check(uv(base) != uv(pl), "1.7.g_pixelLighting.ubervs", "uber vertex text unchanged by g_pixelLighting");
        rep::Check(uv(base) != uv(cd), "1.7.g_gxClipDistance.ubervs", "uber vertex text unchanged by g_gxClipDistance");
        rep::Check(up(base) != up(pl), "1.7.g_pixelLighting.uberps", "uber pixel text unchanged by g_pixelLighting");
        rep::Check(up(base) != up(sm), "1.7.g_gxScalarTevMask.uberps", "uber pixel text unchanged by g_gxScalarTevMask");
        rep::Check(up(base) != up(ce), "1.7.g_interpModifier.uberps", "uber pixel text unchanged by \"centroid \"");
        base.Apply();
    }
    // U8.3: the generated pixel ubershader holds no marker line (replaced by the L6 block or nothing)
    for (bool plOn : { false, true })
    {
        Setting s = base;
        s.pl = plOn;
        s.Apply();
        std::string u = GenerateUberPixelShader();
        rep::Check(u.find("//@@PIXEL_LIGHTING@@") == std::string::npos, Fmt("U8.3.marker[pl=%d]", plOn), "marker line still in the generated pixel ubershader");
        std::string blk = PixelLightingHLSL();
        bool has = !blk.empty() && u.find(blk) != std::string::npos;
        rep::Check(has == plOn, Fmt("U8.3.lighting-block[pl=%d]", plOn),
                   plOn ? "PixelLightingHLSL() text not in the pixel ubershader with g_pixelLighting on"
                        : "PixelLightingHLSL() text in the pixel ubershader with g_pixelLighting off");
    }
    base.Apply();
    // L6 block contents (names the spec fixes, and kGxLightingHLSL verbatim after the LIGHT_LOOP define)
    {
        std::string b = PixelLightingHLSL();
        size_t pk = b.find(kGxLightingHLSL);
        rep::Check(pk != std::string::npos, "L6.3", "kGxLightingHLSL not contained verbatim");
        size_t pd = b.find("LIGHT_LOOP"), pl = b.find("[loop]");
        rep::Check(pd != std::string::npos && pl != std::string::npos && pk != std::string::npos && pd < pk && pl < pk, "L6.1",
                   "LIGHT_LOOP / [loop] not defined before the kept lighting text");
        bool names = HasToken(b, "xf") && HasToken(b, "xf3") && HasToken(b, "xfu") && HasToken(b, "PixelLighting") &&
                     HasToken(b, "lightChan") && HasToken(b, "lightMat") && HasToken(b, "lightMisc") && HasToken(b, "lighting");
        rep::Check(names, "L6.2/L6.4", "a fixed name (xf, xf3, xfu, PixelLighting, lightChan, lightMat, lightMisc, lighting) is missing");
        size_t pf = b.rfind("PixelLighting");
        rep::Check(pf != std::string::npos && pk != std::string::npos && pf > pk, "L6.4.order", "PixelLighting not defined after the kept lighting text");
    }
    // names the spec fixes, present in the texts (2.1, 2.3, 2.4, P1, P2, section 9)
    {
        Agg a("2.1/2.3.tokens.vs");
        for (const Setting& s : { base, AllOnSetting() })
        {
            s.Apply();
            for (auto& k : vs)
            {
                bool ok;
                std::string t = GenVS(k.k, ok);
                bool good = HasToken(t, "main") && HasToken(t, "SV_Position") && HasToken(t, "COLOR0") && HasToken(t, "COLOR1") &&
                            HasToken(t, "TEXCOORD8") && HasToken(t, "POSITION") && HasToken(t, "BLENDINDICES");
                if (s.pl) good = good && HasToken(t, "TEXCOORD9") && HasToken(t, "TEXCOORD10");
                if (s.cd) good = good && HasToken(t, "SV_ClipDistance0");
                a.Add(good, k.name + " [" + s.Name() + "]: a fixed name (main, semantics of 2.2/2.3) is missing");
            }
        }
        a.Emit();
    }
    {
        Agg a("2.4/P1/P2.tokens.ps");
        for (const Setting& s : { base, AllOnSetting() })
        {
            s.Apply();
            std::string blk = PixelLightingHLSL();
            for (auto& k0 : ps)
            {
                PSKey k = k0.k;
                if (s.pl) k.flags |= PSF_PIXEL_LIGHTING; else k.flags &= ~PSF_PIXEL_LIGHTING;
                bool ok;
                std::string t = GenPS(k, ok);
                bool good = HasToken(t, "main") && HasToken(t, "SV_Target0") && HasToken(t, "SV_Target1") && HasToken(t, "SV_Position") &&
                            HasToken(t, "COLOR0") && HasToken(t, "COLOR1") && HasToken(t, "TEXCOORD8");
                if (k.perPixelDepth) good = good && HasToken(t, "SV_Depth");
                if (k.flags & PSF_PIXEL_LIGHTING) good = good && t.find(blk) != std::string::npos && HasToken(t, "TEXCOORD9") && HasToken(t, "TEXCOORD10");
                if (s.interp[0])   // P1: the modifier before each non-position input
                {
                    size_t want = 3 + TexGensOf(k) + ((k.flags & PSF_PIXEL_LIGHTING) ? 2 : 0);
                    good = good && CountToken(t, "centroid") >= want;
                }
                a.Add(good, k0.name + " [" + s.Name() + "]: a fixed name (main, 2.4 outputs, P1 modifier, P2 lighting block) is missing");
            }
        }
        a.Emit();
    }
    {
        base.Apply();
        std::string u = GenerateUberVertexShader();
        const char* req[] = { "VSConst", "proj", "depthp", "materials", "pixelOffset", "missingColor", "cachedNormal", "cachedTangent",
                              "cachedBinormal", "linePt", "linePtTex", "vertexRound", "u_misc", "u_texMtx", "u_postMtx", "u_chan",
                              "VertexRound", "texMtxInfo", "postMtxInfo", "VSIn", "VSOut", "texIn", "xrow", "nrow", "xf3", "xfu",
                              "isNaN", "pick4", "lightColor", "cmask", "amask", "pidx", "embossSrc", "embossLight", "clipPos", "main" };
        std::string miss;
        for (auto r : req) if (!HasToken(u, r)) miss += std::string(r) + " ";
        rep::Check(miss.empty(), "U1-U7.names", "names required by section 9 missing from the vertex ubershader: " + miss);
        std::string p = GenerateUberPixelShader();
        const char* reqp[] = { "PSConst", "colors", "konst", "alphaRef", "texDim", "indScale", "indMtx", "zBias", "fogF", "fogI",
                               "fogColor", "fogRange", "depthParams", "zero", "zSlope", "efbScale", "lightChan", "lightMat", "lightMisc",
                               "texMode", "u_misc0", "u_misc1", "u_misc2", "u_cc", "u_ac", "u_ind", "u_order", "u_ksel", "tex", "samp",
                               "idot", "pick4", "ipick4", "ipick3", "sampleTex", "swapped", "rg", "ba", "texmap", "texcoord", "texEnable",
                               "chan", "bt", "fmt", "bias", "bs", "mid", "sw", "tw", "fb", "hasInd", "ca", "cb", "ccc", "cd", "aa", "ab",
                               "acc", "ad", "rswap", "tswap", "cbias", "cop", "cclamp", "cscale", "cdest", "abias", "aop", "aclamp",
                               "ascale", "adest", "rc", "comp1", "logic", "p0", "fsel", "fproj", "frange", "main" };
        miss.clear();
        for (auto r : reqp) if (!HasToken(p, r)) miss += std::string(r) + " ";
        rep::Check(miss.empty(), "U8-U14.names", "names required by section 9 missing from the pixel ubershader: " + miss);
    }
    base.Apply();
}

// ======================= main =======================
int main(int argc, char** argv)
{
    // 1.7: record the globals' initial values before anything changes them
    s_initPL = g_pixelLighting;
    s_initCD = g_gxClipDistance;
    s_initSM = g_gxScalarTevMask;
    s_initInterpNull = g_interpModifier == nullptr;
    s_initInterp = g_interpModifier ? g_interpModifier : "";

    g_opt.dataDir = "data";
    for (int i = 1; i < argc; i++)
    {
        std::string a = argv[i];
        auto next = [&]() -> std::string { return i + 1 < argc ? argv[++i] : std::string(); };
        if (a == "--group") g_opt.groups.push_back(next());
        else if (a == "--quick") g_opt.quick = true;
        else if (a == "--exhaustive") g_opt.exhaustive = true;
        else if (a == "--vkd3d") g_opt.vkd3dDll = next();
        else if (a == "--vkd3d-render") g_opt.vkd3dRender = true;
        else if (a == "--data") g_opt.dataDir = next();
        else if (a == "--record") g_opt.recordDir = next();
        else if (a == "--check") g_opt.checkDir = next();
        else if (a == "--jobs") g_opt.jobs = (unsigned)atoi(next().c_str());
        else if (a == "--help" || a == "-h")
        {
            printf("c3e_test --data <dir> [--vkd3d <dll> [--vkd3d-render]] [--group iface|gen|compile|render|a1|newonly]... [--quick]\n"
                   "         [--exhaustive] [--jobs N] [--record <dir> | --check <dir>]\n"
                   "  --vkd3d-render: the render and newonly cases are also drawn from vkd3d-shader's DXBC (WARP) and\n"
                   "                  compared pixel-exactly with the D3DCompile draw (check render.vkd3d.equals-d3dcompile)\n");
            return 0;
        }
        else { fprintf(stderr, "unknown option %s\n", a.c_str()); return 2; }
    }
    auto t0 = std::chrono::steady_clock::now();
    std::string err;
    if (!LoadKeyLists(err)) rep::Fail("data", err);
    rep::Info(Fmt("keys: %zu vertex, %zu pixel; synthetic: %zu vertex, %zu pixel; quick=%d", g_vsList.size(), g_psList.size(),
                  SyntheticVS().size(), SyntheticPS().size(), (int)g_opt.quick));
    LoadVkd3d();
    struct G { const char* name; void (*fn)(); };
    G groups[] = { { "iface", GroupIface }, { "gen", GroupGen }, { "compile", GroupCompile }, { "render", GroupRender }, { "a1", GroupA1 },
                   { "newonly", GroupNewOnly } };
    for (auto& g : groups)
    {
        if (!GroupOn(g.name)) continue;
        auto s = std::chrono::steady_clock::now();
        rep::Info(std::string("group ") + g.name);
        DefaultSetting().Apply();
        g.fn();
        rep::Info(Fmt("group %s done in %.1f s", g.name, std::chrono::duration<double>(std::chrono::steady_clock::now() - s).count()));
    }
    rep::Info(Fmt("total %.1f s", std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count()));
    printf("RESULT passed=%d failed=%d skipped=%d\n", rep::Passed(), rep::Failed(), rep::Skipped());
    return rep::Failed() ? 1 : 0;
}
