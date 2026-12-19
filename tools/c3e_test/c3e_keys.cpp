// SPDX-License-Identifier: GPL-3.0-or-later
// C3e acceptance tests: the key lists on disk and the synthetic keys (one or more per row of the
// spec's coverage table, section 14, and per behaviour a key bit switches). Synthetic key names
// carry the spec item they cover: "syn.<item>.<variant>".
#include "c3e_common.h"

#include <algorithm>
#include <fstream>
#include <iterator>
#include <random>

std::vector<NamedVS> g_vsList;
std::vector<NamedPS> g_psList;

template <class K, class N>
static bool LoadList(const std::string& path, const char* name, std::vector<N>& out, std::string& err)
{
    std::ifstream f(path, std::ios::binary);
    if (!f) { err += "cannot open " + path + "; "; return false; }
    std::vector<char> b((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());
    if (b.size() % sizeof(K)) { err += Fmt("%s: %zu bytes is not a whole number of keys; ", name, b.size()); return false; }
    for (size_t i = 0; i < b.size() / sizeof(K); i++)
    {
        N n;
        n.name = Fmt("%s[%zu]", name, i);
        memcpy(&n.k, b.data() + i * sizeof(K), sizeof(K));
        out.push_back(n);
    }
    return true;
}

bool LoadKeyLists(std::string& err)
{
    bool a = LoadList<VSKey>(g_opt.dataDir + "\\vs_keys.bin", "vs_keys", g_vsList, err);
    bool b = LoadList<PSKey>(g_opt.dataDir + "\\ps_keys.bin", "ps_keys", g_psList, err);
    return a && b;
}

std::string KeyDesc(const VSKey& k) { return "vskey:" + Hex(&k, sizeof k); }
std::string KeyDesc(const PSKey& k) { return "pskey:" + Hex(&k, sizeof k); }
uint32_t TexGensOf(const VSKey& k) { return std::min(k.numTexGens, 8u); }
uint32_t TexGensOf(const PSKey& k) { return std::min(k.numTexGens, 8u); }
uint32_t IndStagesOf(const PSKey& k) { return std::min(k.numIndStages, 4u); }
// addendum 2 A5 (1): PSF_MANUAL_SAMPLING; (2): texgen 0 is an emboss texgen (texMtxInfo type
// field, bits 4..6, equal to 1)
bool NewOnlyPS(const PSKey& k) { return (k.flags & PSF_MANUAL_SAMPLING) != 0; }
bool NewOnlyVS(const VSKey& k) { return TexGensOf(k) > 0 && ((k.texMtxInfo[0] >> 4) & 7) == 1; }
PSKey ClampKeyPS(const PSKey& k)
{
    PSKey c = k;
    c.numTexGens = TexGensOf(k);
    c.numIndStages = IndStagesOf(k);
    return c;
}
VSKey ClampKeyVS(const VSKey& k)
{
    VSKey c = k;
    c.numTexGens = TexGensOf(k);
    return c;
}

// ---- field builders (section 3) ----
static uint32_t CC(uint32_t a, uint32_t b, uint32_t c, uint32_t d, uint32_t bias = 0, uint32_t op = 0, uint32_t clamp = 0,
                   uint32_t scale = 0, uint32_t dest = 0)
{
    return d | c << 4 | b << 8 | a << 12 | bias << 16 | op << 18 | clamp << 19 | scale << 20 | dest << 22;
}
static uint32_t AC(uint32_t a, uint32_t b, uint32_t c, uint32_t d, uint32_t bias = 0, uint32_t op = 0, uint32_t clamp = 0,
                   uint32_t scale = 0, uint32_t dest = 0, uint32_t rswap = 0, uint32_t tswap = 0)
{
    return rswap | tswap << 2 | d << 4 | c << 7 | b << 10 | a << 13 | bias << 16 | op << 18 | clamp << 19 | scale << 20 | dest << 22;
}
static uint32_t Ord(uint32_t map, uint32_t coord, uint32_t en, uint32_t chan) { return map | coord << 3 | en << 6 | chan << 7; }
static void SetOrd(PSKey& k, uint32_t n, uint32_t o)
{
    uint32_t sh = 12 * (n & 1);
    k.tevOrder[n / 2] = (k.tevOrder[n / 2] & ~(0xFFFu << sh)) | (o & 0xFFF) << sh;
}
static uint32_t Ind(uint32_t bt, uint32_t fmt, uint32_t bias, uint32_t bs, uint32_t mtx, uint32_t ws, uint32_t wt, uint32_t add)
{
    return bt | fmt << 2 | bias << 4 | bs << 7 | mtx << 9 | ws << 13 | wt << 16 | add << 20;
}
static void SetKonst(PSKey& k, uint32_t n, uint32_t csel, uint32_t asel)
{
    uint32_t& w = k.ksel[n / 2];
    if (n & 1) w = (w & ~(0x3FFu << 14)) | (csel & 31) << 14 | (asel & 31) << 19;
    else w = (w & ~(0x3FFu << 4)) | (csel & 31) << 4 | (asel & 31) << 9;
}
static void SwapTables(PSKey& k)
{
    // table 0 identity (R G B A), 1 R R R A, 2 G G G A, 3 B B B A
    const uint32_t lo[8] = { 0 | 1 << 2, 2 | 3 << 2, 0 | 0 << 2, 0 | 3 << 2, 1 | 1 << 2, 1 | 3 << 2, 2 | 2 << 2, 2 | 3 << 2 };
    for (int i = 0; i < 8; i++) k.ksel[i] = (k.ksel[i] & ~15u) | lo[i];
}
static uint32_t TexInfo(uint32_t proj, uint32_t form, uint32_t type, uint32_t src, uint32_t esrc = 0, uint32_t elight = 0)
{
    return (proj << 1 | form << 2 | type << 4 | src << 7 | esrc << 12 | elight << 15) & 0x3FFFEu;
}
static uint32_t Lit(uint32_t matsrc, uint32_t en, uint32_t lights, uint32_t ambsrc, uint32_t diff, uint32_t atten)
{
    uint32_t v = matsrc | en << 1 | (lights & 15) << 2 | ambsrc << 6 | diff << 7 | atten << 9 | (lights >> 4 & 15) << 11;
    return en ? (v & 0x7FFF) : (v & 0x41);   // 1.2: masked to 0x41 without lighting
}
// renderer-like normalisation of a key (1.2 / 1.3 rules), so synthetic keys look like real ones
static void NormVS(VSKey& k)
{
    for (uint32_t i = 0; i < 8; i++)
    {
        k.texMtxInfo[i] &= 0x3FFFEu;
        if (i >= k.numTexGens) k.texMtxInfo[i] = 0;
        k.postMtxInfo[i] = k.dualTex ? (k.postMtxInfo[i] & 0x13F) : 0;
    }
    for (auto& c : k.chan) c = (c & 2) ? (c & 0x7FFF) : (c & 0x41);
}
static void NormPS(PSKey& k)
{
    for (uint32_t n = 0; n < 16; n++)
    {
        k.colorComb[n] &= 0xFFFFFF;
        k.alphaComb[n] &= 0xFFFFFF;
        k.tevInd[n] &= 0x1FFFFF;
        if (n >= k.numTevStages) k.colorComb[n] = k.alphaComb[n] = k.tevInd[n] = 0;
    }
    for (auto& o : k.tevOrder) o &= 0xFFFFFF;
    for (auto& s : k.ksel) s &= 0xFFFFFF;
    k.indOrder &= 0xFFFFFF;
    if (k.numIndStages == 0) k.indOrder = 0;
    k.alphaFunc &= 0xFF;
    if (k.flags & PSF_EARLY_Z) k.zTexType &= 3;   // op cleared with the depth test before texturing
    if ((k.zTexType >> 2) || (k.flags & PSF_ZFREEZE)) k.perPixelDepth = 1;
}

VSKey DisplayVSKey()
{
    VSKey k;
    memset(&k, 0, sizeof k);
    k.components = VC_NRM_ | VC_NBT_ | VC_COL0_ | VC_COL1_ | (0xFFu * VC_TEX0_);
    k.numTexGens = 8;
    for (uint32_t i = 0; i < 8; i++) k.texMtxInfo[i] = TexInfo(i & 1, (i >> 1) & 1, 0, 5 + i);
    k.chan[0] = Lit(1, 1, 0xFF, 0, 2, 0);
    k.chan[1] = Lit(0, 1, 0x05, 1, 1, 1);
    k.chan[2] = Lit(1, 1, 0x03, 1, 2, 2);
    k.chan[3] = Lit(1, 0, 0, 1, 0, 0);
    k.numColorChans = 2;
    NormVS(k);
    return k;
}
VSKey FlatVSKey()
{
    VSKey k;
    memset(&k, 0, sizeof k);
    return k;
}
PSKey DisplayPSKey(uint32_t G)
{
    PSKey k;
    memset(&k, 0, sizeof k);
    G = std::min(G, 8u);
    k.numTexGens = G;
    k.numTevStages = std::max(2u, G);
    SwapTables(k);
    for (uint32_t n = 0; n < k.numTevStages; n++)
    {
        k.colorComb[n] = CC(10, 8, 14, n == 0 ? 10 : 0);
        k.alphaComb[n] = AC(5, 4, 6, n == 0 ? 5 : 0);
        SetOrd(k, n, Ord(n & 7, n & 7, n < G, n & 1));
        SetKonst(k, n, n % 8, (n + 3) % 8);
    }
    k.alphaFunc = 7 | 7 << 3;
    k.perPixelDepth = 1;
    NormPS(k);
    return k;
}

static uint32_t R(std::mt19937& r, uint32_t n) { return (uint32_t)(r() % n); }

std::vector<NamedVS> SyntheticVS()
{
    std::vector<NamedVS> v;
    auto add = [&](const std::string& n, VSKey k) { NormVS(k); v.push_back({ "syn." + n, k }); };
    const VSKey D = DisplayVSKey();
    {   // 2.2: the input-layout key of gfx_d3d11.cpp
        VSKey k;
        memset(&k, 0, sizeof k);
        k.components = VC_NRM_ | VC_COL0_ | VC_COL1_;
        add("2.2.d3d11-layout", k);
    }
    // 2.2 / V3 / V5 / V7.1: vertex formats
    const uint32_t comps[] = { 0, VC_NRM_, VC_NBT_, VC_NRM_ | VC_NBT_, VC_COL0_, VC_COL1_, VC_COL0_ | VC_COL1_, VC_TEX0_,
                               VC_TEX0_ * 0x55, VC_TEX0_ * 0xAA, VC_NRM_ | VC_COL1_ | VC_TEX0_ * 0x0F, D.components };
    for (size_t i = 0; i < std::size(comps); i++) { VSKey k = D; k.components = comps[i]; add(Fmt("V3/V5/V7.1.components.%zu", i), k); }
    // 2.3 / V7.7: texgen counts
    for (uint32_t g = 0; g <= 8; g++) { VSKey k = D; k.numTexGens = g; add(Fmt("V7.7.numTexGens.%u", g), k); }
    // V7.1 / V7.2 / V7.3: source rows, input forms, projections
    for (uint32_t src : { 0u, 1u, 2u, 3u, 4u, 5u, 6u, 7u, 8u, 9u, 10u, 11u, 12u, 13u, 20u, 31u })
        for (uint32_t form = 0; form < 2; form++)
            for (uint32_t proj = 0; proj < 2; proj++)
            {
                VSKey k = D;
                k.texMtxInfo[0] = TexInfo(proj, form, 0, src);
                k.texMtxInfo[5] = TexInfo(1 - proj, form, 0, src);
                add(Fmt("V7.1.src%u.form%u.proj%u", src, form, proj), k);
            }
    {
        VSKey k = D;
        k.components = 0;
        for (uint32_t i = 0; i < 8; i++) k.texMtxInfo[i] = TexInfo(i & 1, 1, 0, i < 5 ? i : 5 + i);
        add("V7.1.missing-sources", k);
    }
    // V7.4: emboss (source earlier, itself, later; every light), colour strips and types 4..7
    for (uint32_t l = 0; l < 8; l++) { VSKey k = D; k.texMtxInfo[0] = TexInfo(0, 0, 1, 5, 0, l); add(Fmt("V7.4.emboss0.light%u", l), k); }
    for (uint32_t s : { 0u, 2u, 3u, 5u })
    {
        VSKey k = D;
        k.texMtxInfo[3] = TexInfo(1, 1, 1, 5, s, 2);
        add(Fmt("V7.4.emboss3.src%u", s), k);
    }
    for (uint32_t t = 2; t < 8; t++) { VSKey k = D; k.texMtxInfo[1] = TexInfo(0, 0, t, 2); k.texMtxInfo[6] = TexInfo(1, 1, t, 0); add(Fmt("V7.4.type%u", t), k); }
    // V7.5 / V7.6: post-transform rows (wrap at 63), normalize; with other types mixed in
    for (uint32_t row : { 0u, 5u, 61u, 62u, 63u })
        for (uint32_t nz = 0; nz < 2; nz++)
        {
            VSKey k = D;
            k.dualTex = 1;
            for (uint32_t i = 0; i < 8; i++) k.postMtxInfo[i] = ((row + i * 7) & 63) | nz << 8;
            k.texMtxInfo[2] = TexInfo(0, 0, 2, 2);
            k.texMtxInfo[4] = TexInfo(1, 0, 1, 5, 1, 3);
            add(Fmt("V7.5.row%u.norm%u", row, nz), k);
        }
    // V6 / L1-L4: lighting registers
    for (uint32_t diff = 0; diff < 4; diff++)
        for (uint32_t att = 0; att < 4; att++)
        {
            VSKey k = D;
            k.chan[0] = Lit(diff & 1, 1, 0xFF, att & 1, diff, att);
            k.chan[1] = Lit(1 - (diff & 1), 1, 0x81 << (att & 1), 1 - (att & 1), (diff + 1) & 3, (att + 2) & 3);
            k.chan[2] = Lit(diff & 1, 1, 0x3C, att >> 1, (diff + 2) & 3, (att + 1) & 3);
            k.chan[3] = Lit((att & 1), 1, 0xC3, diff >> 1, diff, att);
            add(Fmt("L3/L4.diff%u.att%u", diff, att), k);
        }
    for (uint32_t l = 0; l < 8; l++)
    {
        VSKey k = D;
        k.chan[0] = Lit(0, 1, 1u << l, 0, 2, 3);
        k.chan[2] = Lit(1, 1, 1u << (7 - l), 0, 1, 1);
        add(Fmt("L3.light%u", l), k);
    }
    for (uint32_t m = 0; m < 4; m++)   // L1 / L2: material and ambient sources, alpha register differing
    {
        VSKey k = D;
        k.chan[0] = Lit(m & 1, 1, 0x11, m >> 1, 2, 2);
        k.chan[2] = Lit(1 - (m & 1), (m >> 1) ? 1 : 0, 0x11, 1 - (m >> 1), 2, 2);
        k.chan[1] = Lit(m & 1, 0, 0, m >> 1, 0, 0);
        k.chan[3] = Lit(1 - (m & 1), 1, 0x22, m & 1, 0, 0);
        add(Fmt("L1/L2.sources%u", m), k);
    }
    for (uint32_t n = 0; n < 3; n++) { VSKey k = D; k.numColorChans = n; add(Fmt("V6.numColorChans.%u", n), k); }
    {
        VSKey k = D;
        for (auto& c : k.chan) c = 0;
        add("V6.lighting-off", k);
    }
    // random keys (fixed seed)
    std::mt19937 r(0xC3E0001u);
    for (int i = 0; i < 48; i++)
    {
        VSKey k;
        memset(&k, 0, sizeof k);
        k.components = r() & (VC_NRM_ | VC_NBT_ | VC_COL0_ | VC_COL1_ | 0xFF00u);
        k.numTexGens = R(r, 9);
        k.dualTex = R(r, 2);
        for (int t = 0; t < 8; t++) { k.texMtxInfo[t] = TexInfo(R(r, 2), R(r, 2), R(r, 4), R(r, 14), R(r, 8), R(r, 8)); k.postMtxInfo[t] = r(); }
        for (auto& c : k.chan) c = r();
        k.numColorChans = R(r, 3);
        add(Fmt("random.vs.%d", i), k);
    }
    return v;
}

std::vector<NamedPS> SyntheticPS()
{
    std::vector<NamedPS> v;
    auto add = [&](const std::string& n, PSKey k) { NormPS(k); v.push_back({ "syn." + n, k }); };
    for (uint32_t g = 0; g <= 8; g++) add(Fmt("P4/P9.numTexGens.%u", g), DisplayPSKey(g));
    const PSKey D = DisplayPSKey(4);
    std::mt19937 r(0xC3E0002u);
    auto randStage = [&](PSKey& k, uint32_t n) {
        k.colorComb[n] = r() & 0xFFFFFF;
        k.alphaComb[n] = r() & 0xFFFFFF;
        SetOrd(k, n, r() & 0xFFF);
        SetKonst(k, n, R(r, 32), R(r, 32));
    };
    // P6: stage counts, random stages
    for (uint32_t s = 1; s <= 16; s++)
    {
        PSKey k = D;
        k.numTevStages = s;
        for (uint32_t n = 0; n < s; n++) randStage(k, n);
        add(Fmt("P6.numTevStages.%u", s), k);
    }
    // 3.3 / P11: every colour and alpha input selector in every position
    for (uint32_t pos = 0; pos < 4; pos++)
        for (uint32_t sel = 0; sel < 16; sel++)
        {
            PSKey k = D;
            uint32_t s[4] = { 10, 8, 14, 0 };
            s[pos] = sel;
            k.colorComb[1] = CC(s[0], s[1], s[2], s[3]);
            add(Fmt("P11.color.in%u.sel%u", pos, sel), k);
        }
    for (uint32_t pos = 0; pos < 4; pos++)
        for (uint32_t sel = 0; sel < 8; sel++)
        {
            PSKey k = D;
            uint32_t s[4] = { 5, 4, 6, 0 };
            s[pos] = sel;
            k.alphaComb[1] = AC(s[0], s[1], s[2], s[3]);
            add(Fmt("P11.alpha.in%u.sel%u", pos, sel), k);
        }
    // P12: bias, op, clamp, scale (compare modes included), dest
    for (uint32_t bias = 0; bias < 4; bias++)
        for (uint32_t op = 0; op < 2; op++)
            for (uint32_t cl = 0; cl < 2; cl++)
                for (uint32_t sc = 0; sc < 4; sc++)
                {
                    PSKey k = D;
                    k.colorComb[1] = CC(8, 10, 14, 0, bias, op, cl, sc);
                    k.alphaComb[1] = AC(4, 5, 6, 0, bias, op, cl, sc);
                    add(Fmt("P12.bias%u.op%u.clamp%u.scale%u", bias, op, cl, sc), k);
                }
    for (uint32_t d = 0; d < 4; d++)
    {
        PSKey k = D;
        k.colorComb[1] = CC(8, 10, 14, 0, 0, 0, 0, 0, d);
        k.alphaComb[1] = AC(4, 5, 6, 0, 0, 0, 0, 0, (d + 1) & 3);
        k.colorComb[2] = CC(2, 4, 13, 6);
        k.alphaComb[2] = AC(1, 2, 6, 3);
        add(Fmt("P12/P13.dest%u", d), k);
    }
    // P8 / P9 / 3.5: swap tables, raster channels, texture map / coord / enable
    for (uint32_t rs = 0; rs < 4; rs++)
        for (uint32_t ts = 0; ts < 4; ts++)
        {
            PSKey k = D;
            k.alphaComb[0] = AC(5, 4, 6, 5, 0, 0, 0, 0, 0, rs, ts);
            k.alphaComb[1] = AC(5, 4, 6, 0, 0, 0, 0, 0, 0, ts, rs);
            add(Fmt("P8/P9.swap.r%u.t%u", rs, ts), k);
        }
    for (uint32_t ch = 0; ch < 8; ch++)
    {
        PSKey k = D;
        SetOrd(k, 1, Ord(1, 1, 1, ch));
        k.colorComb[1] = CC(10, 11, 13, 0);
        k.alphaComb[1] = AC(5, 5, 6, 0);
        add(Fmt("P8.chan%u", ch), k);
    }
    {   // bump alpha raster channels with an indirect stage
        for (uint32_t ch : { 5u, 6u })
        {
            PSKey k = D;
            k.numIndStages = 1;
            k.indOrder = 2 | 1 << 3;
            k.tevInd[1] = Ind(0, 1, 0, 2, 0, 0, 0, 0);
            SetOrd(k, 1, Ord(1, 1, 1, ch));
            add(Fmt("P7/P8.bump.chan%u", ch), k);
        }
    }
    for (uint32_t m = 0; m < 8; m++)
        for (uint32_t en = 0; en < 2; en++)
        {
            PSKey k = DisplayPSKey(8);
            SetOrd(k, 2, Ord(m, (m + 3) & 7, en, 0));
            add(Fmt("P9.map%u.en%u", m, en), k);
        }
    for (uint32_t c = 0; c < 8; c++)
    {
        PSKey k = DisplayPSKey(3);
        SetOrd(k, 0, Ord(0, c, 1, 0));   // P6: coordinate >= G reads 0
        add(Fmt("P6.coord%u.G3", c), k);
    }
    // P10 / 3.5: konst selectors
    for (uint32_t s = 0; s < 32; s++)
    {
        PSKey k = D;
        SetKonst(k, 0, s, (s + 5) & 31);
        SetKonst(k, 1, (s + 9) & 31, s);
        add(Fmt("P10.konst%u", s), k);
    }
    // P5 / P7 / 3.4: indirect stages
    for (uint32_t I = 1; I <= 4; I++)
    {
        PSKey k = D;
        k.numIndStages = I;
        k.indOrder = 0;
        for (uint32_t s = 0; s < I; s++) k.indOrder |= ((s + 1) & 7) << (6 * s) | (s & 3) << (6 * s + 3);
        for (uint32_t n = 0; n < k.numTevStages; n++) k.tevInd[n] = Ind(n % I, n & 3, n & 7, (n + 1) & 3, 1 + (n % 3), n & 7, (n + 2) & 7, n & 1);
        add(Fmt("P5.numIndStages.%u", I), k);
    }
    for (uint32_t fmt = 0; fmt < 4; fmt++)
        for (uint32_t bs = 0; bs < 4; bs++)
        {
            PSKey k = D;
            k.numIndStages = 2;
            k.indOrder = 1 | 2 << 3 | 3 << 6 | 0 << 9;
            k.tevInd[0] = Ind(1, fmt, 7, bs, 1, 0, 0, 0);
            k.tevInd[1] = Ind(0, fmt, 2, bs, 2, 1, 3, 1);
            add(Fmt("P7.fmt%u.bs%u", fmt, bs), k);
        }
    for (uint32_t mtx = 0; mtx < 16; mtx++)
        for (uint32_t bias = 0; bias < 8; bias += 3)
        {
            PSKey k = D;
            k.numIndStages = 1;
            k.indOrder = 5 | 1 << 3;
            k.tevInd[0] = Ind(0, mtx & 3, bias, 0, mtx, 0, 0, 0);
            k.tevInd[1] = Ind(0, 0, bias, 0, mtx, 0, 0, 1);
            add(Fmt("P7.mtx%u.bias%u", mtx, bias), k);
        }
    for (uint32_t w = 0; w < 8; w++)
    {
        PSKey k = D;
        k.numIndStages = 1;
        k.indOrder = 3 | 2 << 3;
        k.tevInd[0] = Ind(0, 0, 0, 0, 1, w, 7 - w, 0);
        k.tevInd[1] = Ind(0, 1, 1, 0, 0, w, w, 1);
        add(Fmt("P7.wrap%u", w), k);
    }
    {
        PSKey k = D;   // bt >= I: no indirect
        k.numIndStages = 2;
        k.indOrder = 1 | 1 << 3 | 2 << 6 | 2 << 9;
        k.tevInd[0] = Ind(3, 0, 7, 1, 1, 1, 1, 1);
        k.tevInd[1] = Ind(2, 1, 7, 3, 6, 2, 2, 0);
        add("P7.bt-past-count", k);
        PSKey z = DisplayPSKey(0);   // G = 0: no offset, no coordinate change
        z.numIndStages = 1;
        z.tevInd[0] = Ind(0, 0, 7, 1, 1, 1, 1, 1);
        add("P5/P7.no-texgens", z);
        PSKey c = DisplayPSKey(2);   // P5: coordinate past the texgen count reads 0 (12.3: ubershader gives 0)
        c.numIndStages = 1;
        c.indOrder = 1 | 5 << 3;
        c.tevInd[0] = Ind(0, 0, 0, 0, 1, 0, 0, 0);
        add("P5.coord-past-G", c);
    }
    // P14: every alpha-function word, some with early depth
    for (uint32_t f = 0; f < 256; f++)
    {
        PSKey k = D;
        k.alphaFunc = f;
        k.perPixelDepth = (f & 1) ? 0 : 1;
        if ((f & 3) == 1) k.flags |= PSF_EARLY_Z;
        add(Fmt("P14.alphaFunc%02x", f), k);
    }
    // P16 / P17 / P23: z texture, depth output, early depth
    for (uint32_t fmt = 0; fmt < 4; fmt++)
        for (uint32_t op = 0; op < 4; op++)
        {
            PSKey k = D;
            k.zTexType = fmt | op << 2;
            k.perPixelDepth = 1;
            add(Fmt("P16.ztex.fmt%u.op%u", fmt, op), k);
        }
    for (uint32_t ppd = 0; ppd < 2; ppd++)
        for (uint32_t ez = 0; ez < 2; ez++)
        {
            PSKey k = D;
            k.perPixelDepth = ppd;
            if (ez) k.flags |= PSF_EARLY_Z;
            add(Fmt("P17/P23.ppd%u.early%u", ppd, ez), k);
        }
    {
        PSKey k = D;
        k.flags |= PSF_ZFREEZE;
        add("P16.zfreeze", k);
        k.zTexType = 2 | 1 << 2;
        add("P16.zfreeze.ztex", k);
    }
    // P19: fog functions, projection, range adjust
    for (uint32_t f = 0; f < 8; f++)
        for (uint32_t pr = 0; pr < 2; pr++)
            for (uint32_t ra = 0; ra < 2; ra++)
            {
                PSKey k = D;
                k.fogType = f < 2 ? 0 : (f | pr << 3 | ra << 4);
                if (f < 2 && (pr || ra)) continue;
                add(Fmt("P19.fog%u.proj%u.range%u", f, pr, ra), k);
            }
    // P21 / P22: formats, destination alpha, integer output
    for (uint32_t pf = 0; pf < 8; pf++)
        for (uint32_t da = 0; da < 2; da++)
        {
            PSKey k = D;
            k.pixelFormat = pf;
            k.dstAlphaEnable = da;
            add(Fmt("P22.format%u.dst%u", pf, da), k);
            k.flags |= PSF_UINT_OUT;
            if (pf <= 2) add(Fmt("P21.format%u.dst%u", pf, da), k);
        }
    // P18 dither, P20 logic ops
    {
        PSKey k = D;
        k.pixelFormat = 1;
        k.flags |= PSF_DITHER;
        add("P18.dither", k);
    }
    for (uint32_t op = 0; op < 16; op++)
    {
        PSKey k = D;
        k.flags |= PSF_LOGIC_HELP | op << PSF_LOGIC_SHIFT;
        add(Fmt("P20.logic%u", op), k);
    }
    // P2 / L6 per-pixel lighting; section 7 manual sampling (with indirect too)
    {
        PSKey k = D;
        k.flags |= PSF_PIXEL_LIGHTING;
        add("P2/L6.pixel-lighting", k);
        PSKey m = DisplayPSKey(8);
        m.flags |= PSF_MANUAL_SAMPLING;
        add("M.manual", m);
        m.numIndStages = 2;
        m.indOrder = 1 | 1 << 3 | 2 << 6 | 2 << 9;
        m.tevInd[0] = Ind(0, 0, 0, 0, 1, 0, 0, 0);
        m.tevInd[1] = Ind(1, 1, 3, 1, 2, 2, 3, 1);
        add("M.manual.indirect", m);
        m.flags |= PSF_PIXEL_LIGHTING;
        add("M.manual.pixel-lighting", m);
    }
    // random keys (fixed seed)
    for (int i = 0; i < 96; i++)
    {
        PSKey k;
        memset(&k, 0, sizeof k);
        k.numTevStages = 1 + R(r, 16);
        k.numTexGens = R(r, 9);
        k.numIndStages = R(r, 5);
        for (uint32_t n = 0; n < 16; n++) { k.colorComb[n] = r(); k.alphaComb[n] = r(); k.tevInd[n] = r(); }
        for (auto& o : k.tevOrder) o = r();
        for (auto& s : k.ksel) s = r();
        k.indOrder = r();
        k.alphaFunc = r();
        k.zTexType = R(r, 16);
        uint32_t f = R(r, 8);
        k.fogType = f < 2 ? 0 : (f | R(r, 4) << 3);
        k.pixelFormat = R(r, 3);
        k.dstAlphaEnable = k.pixelFormat == 1 ? R(r, 2) : 0;
        k.perPixelDepth = R(r, 2);
        uint32_t fl = 0;
        if (R(r, 4) == 0) fl |= PSF_DITHER;
        if (R(r, 4) == 0) fl |= PSF_EARLY_Z;
        if (R(r, 6) == 0) fl |= PSF_ZFREEZE;
        if (R(r, 4) == 0) fl |= PSF_LOGIC_HELP | R(r, 16) << PSF_LOGIC_SHIFT;
        if (R(r, 6) == 0) fl |= PSF_UINT_OUT;
        if (R(r, 6) == 0) fl |= PSF_PIXEL_LIGHTING;
        if (R(r, 6) == 0) fl |= PSF_MANUAL_SAMPLING;
        k.flags = fl;
        add(Fmt("random.ps.%d", i), k);
    }
    return v;
}
