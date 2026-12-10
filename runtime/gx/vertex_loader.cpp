// SPDX-License-Identifier: GPL-2.0-only
// GX vertex stream -> HostVertex
//
// Hot path: per draw, attribute formats are fixed, so all per-format decisions are
// hoisted out of the vertex loop into small specialised readers.
#include "vertex_loader.h"
#include "../kernel/memory.h"

#include <cstring>

static inline uint16_t BE16(const uint8_t* p) { return (uint16_t)((p[0] << 8) | p[1]); }
static inline uint32_t BE32(const uint8_t* p) { return ((uint32_t)p[0] << 24) | ((uint32_t)p[1] << 16) | ((uint32_t)p[2] << 8) | p[3]; }
static inline float BEF(const uint8_t* p) { uint32_t u = BE32(p); float f; memcpy(&f, &u, 4); return f; }

// formats 5-7 aren't defined; the hardware reads them as floats (Dolphin's InvalidFloat5-7)
static const uint8_t kCompSize[8] = { 1, 1, 2, 2, 4, 4, 4, 4 };
static const uint8_t kColorSize[8] = { 2, 3, 4, 2, 3, 4, 0, 0 };

uint32_t VertexLoader_Components(const VertexLayout& l)
{
    uint32_t c = 0;
    if (l.posCnt) c |= VC_POS3;
    if (l.nrm) c |= VC_NRM;
    if (l.nrm && l.nrmCnt) c |= VC_NBT;
    if (l.col[0]) c |= VC_COL0;
    if (l.col[1]) c |= VC_COL1;
    if (l.posMtxIdx) c |= VC_POSMTX;
    for (int i = 0; i < 8; i++)
    {
        if (l.tex[i]) c |= VC_TEX0 << i;
        if (l.texMtxIdx[i]) c |= VC_TEXMTX0 << i;
    }
    return c;
}

// Readers for N components of one format, fully unrolled (N is a template parameter).
typedef void (*CompReader)(const uint8_t* p, float* out, float scale);

template <int FMT>
static inline float ReadOne(const uint8_t* p, int i, float scale)
{
    if constexpr (FMT == 0) return (float)p[i] * scale;
    else if constexpr (FMT == 1) return (float)(int8_t)p[i] * scale;
    else if constexpr (FMT == 2) return (float)BE16(p + 2 * i) * scale;
    else if constexpr (FMT == 3) return (float)(int16_t)BE16(p + 2 * i) * scale;
    else return BEF(p + 4 * i);
}

template <int FMT, int N>
static void ReadComps(const uint8_t* p, float* out, float scale)
{
    out[0] = ReadOne<FMT>(p, 0, scale);
    if constexpr (N > 1) out[1] = ReadOne<FMT>(p, 1, scale);
    if constexpr (N > 2) out[2] = ReadOne<FMT>(p, 2, scale);
}

template <int N>
static CompReader GetReaderN(uint32_t fmt)
{
    switch (fmt)
    {
    case 0: return ReadComps<0, N>;
    case 1: return ReadComps<1, N>;
    case 2: return ReadComps<2, N>;
    case 3: return ReadComps<3, N>;
    default: return ReadComps<4, N>;
    }
}

static CompReader GetReader(uint32_t fmt, uint32_t n)
{
    return n == 1 ? GetReaderN<1>(fmt) : n == 2 ? GetReaderN<2>(fmt) : GetReaderN<3>(fmt);
}

static inline uint32_t ReadColor(const uint8_t* p, uint32_t fmt)
{
    uint32_t r, g, b, a;
    switch (fmt)
    {
    case 0: { uint16_t v = BE16(p); r = (v >> 11) & 31; g = (v >> 5) & 63; b = v & 31; r = (r << 3) | (r >> 2); g = (g << 2) | (g >> 4); b = (b << 3) | (b >> 2); a = 255; break; }
    case 1: case 2: r = p[0]; g = p[1]; b = p[2]; a = 255; break;
    case 3: { uint16_t v = BE16(p); r = ((v >> 12) & 15) * 17; g = ((v >> 8) & 15) * 17; b = ((v >> 4) & 15) * 17; a = (v & 15) * 17; break; }
    case 4: { uint32_t v = ((uint32_t)p[0] << 16) | (p[1] << 8) | p[2]; r = (v >> 18) & 63; g = (v >> 12) & 63; b = (v >> 6) & 63; a = v & 63;
              r = (r << 2) | (r >> 4); g = (g << 2) | (g >> 4); b = (b << 2) | (b >> 4); a = (a << 2) | (a >> 4); break; }
    case 5: { uint32_t v; memcpy(&v, p, 4); return v; }   // RGBA8 bytes are already in R,G,B,A order
    default: return 0xFFFFFFFF;   // (formats 6, 7 don't exist: they take no bytes, so nothing to read)
    }
    return r | (g << 8) | (b << 16) | (a << 24);
}

struct Array
{
    const uint8_t* base;
    uint32_t stride;
    const uint8_t* end;   // the end of the RAM the array is in: an index past it reads zeros
};

// what an index outside RAM reads (a corrupt array address or index would otherwise read
// unmapped host memory and crash the program; NFS Hot Pursuit 2's stream did)
alignas(16) static const uint8_t kZeroAttr[64] = {};

static Array MakeArray(uint32_t addr, uint32_t stride)
{
    uint32_t phys = addr & 0x1FFFFFFF;
    Array a{ PhysPtr(addr), stride, nullptr };
    if (phys < MEM1_SIZE) a.end = PhysPtr(0) + MEM1_SIZE;
    else if (phys >= 0x10000000 && phys < 0x10000000 + MEM2_SIZE) a.end = PhysPtr(0x10000000) + MEM2_SIZE;
    else a.end = a.base;   // nothing there: every index reads zeros
    return a;
}

// element idx of an array (plus offset bytes), or zeros when that's outside RAM
static inline const uint8_t* At(const Array& arr, uint32_t idx, uint32_t offset)
{
    const uint8_t* p = arr.base + (size_t)idx * arr.stride + offset;
    return p + sizeof(kZeroAttr) <= arr.end ? p : kZeroAttr;
}

// Fetch attribute data pointer: direct (in stream) or indexed (in array)
static inline const uint8_t* Fetch(uint8_t type, const uint8_t*& s, const Array& arr, uint32_t directSize, bool* nullIndex)
{
    if (type == 1)
    {
        const uint8_t* p = s;
        s += directSize;
        return p;
    }
    uint32_t idx;
    if (type == 2)
    {
        idx = *s++;
        *nullIndex = idx == 0xFF;
    }
    else
    {
        idx = BE16(s);
        s += 2;
        *nullIndex = idx == 0xFFFF;
    }
    const uint8_t* p = arr.base + (size_t)idx * arr.stride;
    return p + sizeof(kZeroAttr) <= arr.end ? p : kZeroAttr;
}

void VertexLoader_Decode(const VertexLayout& l, const uint8_t* src, uint32_t count, HostVertex* out, std::vector<uint8_t>& skip)
{
    uint32_t matA = g_gx.xfregs[XF_MATINDEX_A];
    uint32_t matB = g_gx.xfregs[XF_MATINDEX_B];
    uint8_t defMtx[9] = {
        (uint8_t)(matA & 63), (uint8_t)((matA >> 6) & 63), (uint8_t)((matA >> 12) & 63), (uint8_t)((matA >> 18) & 63),
        (uint8_t)((matA >> 24) & 63), (uint8_t)(matB & 63), (uint8_t)((matB >> 6) & 63), (uint8_t)((matB >> 12) & 63),
        (uint8_t)((matB >> 18) & 63),
    };
    // The arrays (0 position, 1 normal, 2-3 colours, 4-11 texture coordinates). As Dolphin's
    // VertexLoaderManager UpdateVertexArrayPointers: an array's base is looked at only when its
    // attribute is indexed, and a base outside RAM leaves the last good one in use ("Some games
    // such as Burnout 2 can put invalid addresses into the array base registers", Dolphin issue
    // 8591). Before any good base, an index reads zeros (At), where Dolphin would have none.
    static Array s_lastGood[12];
    static bool s_haveGood[12];
    const uint8_t use[12] = { l.pos, l.nrm, l.col[0], l.col[1], l.tex[0], l.tex[1], l.tex[2], l.tex[3],
                              l.tex[4], l.tex[5], l.tex[6], l.tex[7] };
    Array arr[12];
    for (int i = 0; i < 12; i++)
    {
        arr[i] = MakeArray(g_gx.cp[CP_ARRAY_BASE + i], g_gx.cp[CP_ARRAY_STRIDE + i]);
        if (use[i] < 2) continue;   // (not indexed: the array isn't read)
        if (arr[i].base + 4 <= arr[i].end)   // in RAM (Dolphin: GetPointerForRange(base, 4))
        {
            s_lastGood[i] = arr[i];
            s_haveGood[i] = true;
        }
        else if (s_haveGood[i])
        {
            // the last good base, with this draw's stride (Dolphin keeps only the base pointer;
            // the stride register is read each time)
            arr[i].base = s_lastGood[i].base;
            arr[i].end = s_lastGood[i].end;
        }
    }
    const float posScale = (l.posFmt < 4) ? 1.0f / (float)(1u << l.posShift) : 1.0f;
    const float nrmScale = (l.nrmFmt <= 1) ? 1.0f / 64.0f : (l.nrmFmt < 4 ? 1.0f / 16384.0f : 1.0f);
    const uint32_t posN = l.posCnt ? 3 : 2;
    const uint32_t posSize = kCompSize[l.posFmt] * posN;
    const uint32_t nrmCompSize = kCompSize[l.nrmFmt];
    const CompReader posRead = GetReader(l.posFmt, posN);
    const CompReader nrmRead = GetReader(l.nrmFmt, 3);
    CompReader texRead[8];
    float texScale[8];
    uint32_t texN[8], texSize[8];
    int numTex = 0;
    int texSlot[8];
    for (int t = 0; t < 8; t++)
    {
        if (!l.tex[t]) continue;
        texSlot[numTex++] = t;
        texN[t] = l.texCnt[t] ? 2 : 1;
        texRead[t] = GetReader(l.texFmt[t], texN[t]);
        texScale[t] = (l.texFmt[t] < 4) ? 1.0f / (float)(1u << l.texShift[t]) : 1.0f;
        texSize[t] = kCompSize[l.texFmt[t]] * texN[t];
    }
    const bool anyTexMtx = l.texMtxIdx[0] | l.texMtxIdx[1] | l.texMtxIdx[2] | l.texMtxIdx[3] | l.texMtxIdx[4] | l.texMtxIdx[5] | l.texMtxIdx[6] | l.texMtxIdx[7];
    const bool posIndexed = l.pos >= 2;
    if (posIndexed) skip.assign(count, 0);
    else skip.clear();
    const uint32_t defMtx0 = defMtx[0] | (defMtx[1] << 8) | (defMtx[2] << 16) | (defMtx[3] << 24);
    const uint32_t defMtx1 = defMtx[4] | (defMtx[5] << 8) | (defMtx[6] << 16) | (defMtx[7] << 24);

    const uint8_t* s = src;
    for (uint32_t v = 0; v < count; v++)
    {
        HostVertex& o = out[v];
        if (l.posMtxIdx || anyTexMtx)
        {
            uint8_t mtx[9];
            memcpy(mtx, defMtx, 9);
            if (l.posMtxIdx) mtx[0] = *s++ & 63;
            for (int i = 0; i < 8; i++)
                if (l.texMtxIdx[i]) mtx[1 + i] = *s++ & 63;
            o.mtx[0] = mtx[0] | (mtx[1] << 8) | (mtx[2] << 16) | (mtx[3] << 24);
            o.mtx[1] = mtx[4] | (mtx[5] << 8) | (mtx[6] << 16) | (mtx[7] << 24);
            o.mtx[2] = mtx[8];
        }
        else
        {
            o.mtx[0] = defMtx0;
            o.mtx[1] = defMtx1;
            o.mtx[2] = defMtx[8];
        }

        bool nullIdx = false;
        if (l.pos)
        {
            const uint8_t* p = Fetch(l.pos, s, arr[0], posSize, &nullIdx);
            posRead(p, o.pos, posScale);
            if (posN == 2) o.pos[2] = 0.0f;
            if (nullIdx && posIndexed) skip[v] = 1;
        }

        if (l.nrm)
        {
            if (l.nrm == 1)
            {
                const uint8_t* p = s;
                s += nrmCompSize * (l.nrmCnt ? 9 : 3);
                nrmRead(p, o.nrm, nrmScale);
                if (l.nrmCnt)
                {
                    nrmRead(p + 3 * nrmCompSize, o.bin, nrmScale);
                    nrmRead(p + 6 * nrmCompSize, o.tan, nrmScale);
                }
            }
            else
            {
                auto idx = [&]() -> uint32_t {
                    if (l.nrm == 2) return *s++;
                    uint32_t x = BE16(s);
                    s += 2;
                    return x;
                };
                if (l.nrmCnt && l.nrmIndex3)
                {
                    uint32_t i0 = idx(), i1 = idx(), i2 = idx();
                    nrmRead(At(arr[1], i0, 0), o.nrm, nrmScale);
                    nrmRead(At(arr[1], i1, 3 * nrmCompSize), o.bin, nrmScale);
                    nrmRead(At(arr[1], i2, 6 * nrmCompSize), o.tan, nrmScale);
                }
                else
                {
                    const uint8_t* p = At(arr[1], idx(), 0);
                    nrmRead(p, o.nrm, nrmScale);
                    if (l.nrmCnt)
                    {
                        nrmRead(p + 3 * nrmCompSize, o.bin, nrmScale);
                        nrmRead(p + 6 * nrmCompSize, o.tan, nrmScale);
                    }
                }
            }
        }

        for (int c = 0; c < 2; c++)
        {
            if (l.col[c])
            {
                bool dummy;
                const uint8_t* p = Fetch(l.col[c], s, arr[2 + c], kColorSize[l.colFmt[c]], &dummy);
                o.col[c] = ReadColor(p, l.colFmt[c]);
            }
            else
                o.col[c] = 0xFFFFFFFF;
        }

        for (int k = 0; k < numTex; k++)
        {
            int t = texSlot[k];
            bool dummy;
            const uint8_t* p = Fetch(l.tex[t], s, arr[4 + t], texSize[t], &dummy);
            texRead[t](p, o.tex[t], texScale[t]);
            if (texN[t] == 1) o.tex[t][1] = 0.0f;
        }
    }
}
