// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
// The GP's register state as the command stream left it (BP, CP, XF), the vertex layout of a
// draw, the register numbers the renderer reads by name, and the calls between the command
// processor (gx_fifo.cpp) and the renderer (renderer.cpp).
#include <cstdint>
#include <cstring>

// Raw register state. FIFO recordings (fifo_record.cpp, record 'S') save this struct byte for
// byte, so its members, their order and sizes must never change.
struct GXState
{
    uint32_t bp[256];        // BP registers
    uint32_t cp[256];        // CP registers
    uint32_t xfmem[4096];    // XF memory: matrices and lights (XF addresses 0x0000-0x0FFF)
    uint32_t xfregs[256];    // XF registers (XF addresses 0x1000-0x10FF)
    uint32_t bpMaskValue;    // mask for the next BP write (0xFFFFFF: all bits)
};
static_assert(sizeof(GXState) == 19460, "GXState is stored in FIFO recordings: its size is fixed");

extern GXState g_gx;   // (gx_fifo.cpp)

// What one vertex of a draw holds and how it is stored, from the vertex descriptor and a VAT
// slot (GX_ComputeLayout). Counts are stored as numbers of components: posCnt 2 or 3,
// nrmCnt 1 (N) or 3 (NBT), texCnt 1 or 2; colCnt is the VAT's RGB / RGBA bit (unused: the
// colour format alone decides what is read, as in Dolphin).
struct VertexLayout
{
    uint32_t size;          // bytes per vertex in the command stream
    uint8_t posMtxIdx;      // 1: the vertex starts with a position matrix index byte
    uint8_t texMtxIdx[8];   // 1: the vertex carries texture matrix index byte i
    // attribute types: 0 none, 1 direct, 2 8-bit index, 3 16-bit index
    uint8_t pos, nrm, col[2], tex[8];
    uint8_t posCnt, posFmt, posShift;
    uint8_t nrmCnt, nrmFmt, nrmIndex3;
    uint8_t colCnt[2], colFmt[2];
    uint8_t texCnt[8], texFmt[8], texShift[8];
    bool byteDequant;
};

// The word at an XF address read as a float: memory below 0x1000, registers from there on
inline float XFFloat(uint32_t addr)
{
    const uint32_t w = addr < 0x1000 ? g_gx.xfmem[addr & 0xFFF] : g_gx.xfregs[(addr - 0x1000) & 0xFF];
    float f;
    std::memcpy(&f, &w, sizeof f);
    return f;
}

// CP register numbers (YAGCD; Dolphin CPMemory.h). VAT groups and arrays: add the format
// (0-7) or the array (0-15).
enum
{
    CP_MATINDEX_A = 0x30,
    CP_MATINDEX_B = 0x40,
    CP_VCD_LO = 0x50,
    CP_VCD_HI = 0x60,
    CP_VAT_A = 0x70,
    CP_VAT_B = 0x80,
    CP_VAT_C = 0x90,
    CP_ARRAY_BASE = 0xA0,
    CP_ARRAY_STRIDE = 0xB0,
};

// XF register numbers: indexes into g_gx.xfregs (XF address - 0x1000; Dolphin XFMemory.h).
// Only the registers the runtime reads are named here.
enum
{
    XF_NUMCOLORS = 0x09,     // read by renderer.cpp's state dump
    XF_AMBIENT0 = 0x0A,
    XF_AMBIENT1 = 0x0B,
    XF_MATERIAL0 = 0x0C,
    XF_MATERIAL1 = 0x0D,
    XF_COLOR0CNTRL = 0x0E,
    XF_COLOR1CNTRL = 0x0F,
    XF_ALPHA0CNTRL = 0x10,
    XF_ALPHA1CNTRL = 0x11,
    XF_DUALTEX = 0x12,
    XF_MATINDEX_A = 0x18,
    XF_VIEWPORT = 0x1A,      // 6 floats
    XF_PROJECTION = 0x20,    // 6 floats, then the projection type
    XF_NUMTEXGENS = 0x3F,    // read by renderer.cpp's state dump
    XF_TEXMTXINFO = 0x40,    // 8 entries
    XF_POSTMTXINFO = 0x50,   // 8 entries
};

// Fills `layout` for VAT slot `vat` with the current vertex descriptor (gx_fifo.cpp)
void GX_ComputeLayout(int vat, VertexLayout& layout);

// The renderer's side (renderer.cpp), called on the GP thread as commands run
void Render_Draw(int primitive, int vat, uint32_t count, const uint8_t* data, const VertexLayout& layout);
void Render_OnBP(uint32_t reg, uint32_t oldValue, uint32_t newValue);
void Render_OnXF(uint32_t addr, uint32_t count);
void Render_OnCP(uint32_t reg);
