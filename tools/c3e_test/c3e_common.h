// SPDX-License-Identifier: GPL-3.0-or-later
// C3e acceptance tests: declarations shared by the test program's files (see c3e_test.cpp).
#pragma once
#include "shadergen.h"
#include "ubershader.h"

#include <atomic>
#include <cstdint>
#include <cstdio>
#include <functional>
#include <map>
#include <mutex>
#include <string>
#include <vector>

// ---- report: one PASS / FAIL / SKIP line per check, counted ----
namespace rep
{
void Pass(const std::string& id, const std::string& detail = "");
void Fail(const std::string& id, const std::string& detail);
void Skip(const std::string& id, const std::string& why);
void Check(bool ok, const std::string& id, const std::string& detail);
void Info(const std::string& line);   // "# ..." lines: progress, timing (no shader text)
int Failed();
int Passed();
int Skipped();
}   // namespace rep

// put in front of every Agg id made while it is set (the pinned checks' second pass through
// --vkd3d-render uses "vk.", so its results have their own ids); main thread only
extern std::string g_aggPrefix;

// a check made of many items (keys): PASS once when all passed, else one FAIL line per failing
// item (at most kMaxFailLines, then a summary FAIL line)
struct Agg
{
    std::string id;
    std::mutex m;
    size_t items = 0, fails = 0;
    std::vector<std::string> lines;
    explicit Agg(std::string i) : id(g_aggPrefix + std::move(i)) {}
    void Ok();
    void Bad(const std::string& detail);
    void Add(bool ok, const std::string& detailIfBad) { if (ok) Ok(); else Bad(detailIfBad); }
    void Emit();   // prints; SKIP when no items
};

std::string Fmt(const char* f, ...);
std::string Hex(const void* p, size_t n);

// ---- options ----
struct Options
{
    std::vector<std::string> groups;   // empty: all except a1
    bool quick = false;
    std::string vkd3dDll;              // empty: vkd3d checks SKIP
    std::string dataDir;               // folder holding vs_keys.bin, ps_keys.bin
    std::string recordDir, checkDir;   // render golden mode
    unsigned jobs = 0;                 // compile threads (0: hardware threads)
    bool exhaustive = false;           // compile group: every key under every single-factor setting
    bool vkd3dRender = false;          // render / newonly: also draw every case from vkd3d-shader's DXBC
                                       // and compare it pixel-exactly with the D3DCompile draw (needs --vkd3d)
};
extern Options g_opt;
bool GroupOn(const char* g);

// ---- the four globals of 1.7 as one setting ----
struct Setting
{
    bool pl = false, cd = false, sm = false;
    const char* interp = "";
    std::string Name() const;   // e.g. "pl=0,cd=1,sm=0,interp=centroid"
    void Apply() const;         // sets the globals (main thread only, never while generating)
    bool MsOnly() const { return std::string(interp) == "sample "; }
};
Setting DefaultSetting();
std::vector<Setting> SingleFactorSettings();   // base, pl, cd, sm, centroid, sample
Setting AllOnSetting();                        // pl, cd, sm, centroid

// ---- keys ----
constexpr uint32_t VC_NRM_ = 2, VC_NBT_ = 4, VC_COL0_ = 8, VC_COL1_ = 16, VC_TEX0_ = 256;
struct NamedVS { std::string name; VSKey k; };
struct NamedPS { std::string name; PSKey k; };
extern std::vector<NamedVS> g_vsList;   // data\vs_keys.bin
extern std::vector<NamedPS> g_psList;   // data\ps_keys.bin
bool LoadKeyLists(std::string& err);
std::vector<NamedVS> SyntheticVS();
std::vector<NamedPS> SyntheticPS();
VSKey DisplayVSKey();                      // all inputs, 8 texgens, lighting on: feeds any PS key
PSKey DisplayPSKey(uint32_t numTexGens);   // shows a VS's colours, texcoords and depth
VSKey FlatVSKey();                         // no inputs used beyond position, no texgens
PSKey ClampKeyPS(const PSKey& k);          // 12.3 A1: counts limited to 8 / 4
VSKey ClampKeyVS(const VSKey& k);
std::string KeyDesc(const VSKey& k);       // hex bytes
std::string KeyDesc(const PSKey& k);
uint32_t TexGensOf(const VSKey& k);
uint32_t TexGensOf(const PSKey& k);
uint32_t IndStagesOf(const PSKey& k);
int RefAlphaPretest(uint32_t f);           // P14.1 as the spec states it
// addendum 2 A5: keys the old build cannot compile (recorded old-build defects). Checks on them
// run only in the new-build-only group "newonly", chosen by these key properties (never by name).
bool NewOnlyVS(const VSKey& k);            // texgen 0 exists and is an emboss texgen (type 1)
bool NewOnlyPS(const PSKey& k);            // PSF_MANUAL_SAMPLING

// ---- text helpers (no text is ever printed) ----
uint64_t TextHash(const std::string& s);   // internal identity only, never printed
bool HasToken(const std::string& text, const char* token);
size_t CountToken(const std::string& text, const char* token);

// generation that never lets an exception escape; ok=false when it threw
std::string GenVS(const VSKey& k, bool& ok);
std::string GenPS(const PSKey& k, bool& ok);

// ---- compilers ----
// D3DCompile, entry main, vs_5_0 / ps_5_0, optimisation level 2 + IEEE strictness (2.1).
// The message blob is released unread.
long D3DCompileText(const std::string& src, bool pixel, std::vector<uint8_t>& code);
struct Vkd3d
{
    bool loaded = false;
    std::string why;
    int CompileHlsl(const std::string& src, bool pixel, std::vector<uint8_t>& dxbc);   // vkd3d rc
    int DxbcToSpirv(const std::vector<uint8_t>& dxbc, bool pixel);                       // vkd3d rc
    void* compile = nullptr;
    void* freeMessages = nullptr;
    void* freeCode = nullptr;
};
extern Vkd3d g_vkd3d;
void LoadVkd3d();

// compiled-code cache keyed by (stage, text identity); render reuses compile results
bool CachedD3D(const std::string& src, bool pixel, std::vector<uint8_t>& code, long& hr);

// DXBC inspection (binary only)
bool DxbcShaderTokens(const std::vector<uint8_t>& code, const uint32_t*& tok, size_t& n);
bool DxbcHasDword(const std::vector<uint8_t>& code, uint32_t value);
bool DxbcGlobalFlags(const std::vector<uint8_t>& code, uint32_t& flags);
uint32_t EarlyDepthFlagMask();   // found by compiling two probe shaders of the author's own

// reflection summary (names stay in memory, never printed)
struct SigElem { std::string sem; unsigned idx = 0, reg = 0, mask = 0, sv = 0, type = 0; };
struct CbVar { std::string name; unsigned offset = 0, size = 0; };
struct CbInfo { std::string name; unsigned slot = 0, size = 0; std::vector<CbVar> vars; };
struct ResInfo { unsigned type = 0, dim = 0, slot = 0; };
struct Refl
{
    bool ok = false;
    std::vector<SigElem> in, out;
    std::vector<CbInfo> cbs;
    std::vector<ResInfo> res;
    const CbInfo* CbAt(unsigned slot) const;
    const CbVar* Var(unsigned slot, const char* name) const;
};
Refl Reflect(const std::vector<uint8_t>& code);

// ---- compile-thread pool ----
void ParallelFor(size_t n, const std::function<void(size_t)>& fn);

// ---- groups ----
void GroupIface();
void GroupGen();
void GroupCompile();
void GroupRender();
void GroupA1();
// new build only (addendum 2 A5): the compile and render checks on NewOnlyVS / NewOnlyPS keys,
// under ids prefixed "newonly/"
void GroupNewOnly();
void GroupCompileKeys(bool newOnly);
void GroupRenderKeys(bool newOnly);
