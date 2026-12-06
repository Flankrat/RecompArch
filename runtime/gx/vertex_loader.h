// SPDX-License-Identifier: GPL-2.0-only
#pragma once
#include "gfx.h"
#include "gx_state.h"
#include <cstddef>
#include <vector>

// Canonical vertex fed to the host vertex shader.
struct HostVertex
{
    float pos[3];
    float nrm[3];
    float bin[3];
    float tan[3];
    uint32_t col[2];        // RGBA8, R in the low byte
    float tex[8][2];
    uint32_t mtx[3];        // packed 8-bit matrix indices: pos,t0,t1,t2 | t3..t6 | t7
};
// (gfx.h's vertex elements are HostVertex's members in order: all of them is HostVertex)
static_assert(Gfx_VertexStride(GfxVtx_All) == sizeof(HostVertex));
static_assert(Gfx_VertexOffset(GfxVtx_All, 4) == offsetof(HostVertex, col) && Gfx_VertexOffset(GfxVtx_All, 6) == offsetof(HostVertex, tex) &&
              Gfx_VertexOffset(GfxVtx_All, 14) == offsetof(HostVertex, mtx));

// Which components the current vertex format provides (part of the VS key).
enum : uint32_t
{
    VC_POS3 = 1 << 0,
    VC_NRM = 1 << 1,
    VC_NBT = 1 << 2,
    VC_COL0 = 1 << 3,
    VC_COL1 = 1 << 4,
    VC_POSMTX = 1 << 5,
    VC_TEX0 = 1 << 8,       // 8 bits: texcoord i present
    VC_TEXMTX0 = 1 << 16,   // 8 bits: per-vertex tex matrix index i present
};

uint32_t VertexLoader_Components(const VertexLayout& l);

// The parts of HostVertex a vertex of these components (VC_*) sends (gfx.h GfxVtx_*): position and
// matrix indices always (the indices come from the CP registers when the format has none)
inline uint32_t VertexMaskOf(uint32_t c)
{
    uint32_t m = GfxVtx_Pos | GfxVtx_Mtx;
    if (c & VC_NRM) m |= GfxVtx_Nrm;
    if (c & VC_NBT) m |= GfxVtx_Bin | GfxVtx_Tan;
    if (c & VC_COL0) m |= GfxVtx_Col0;
    if (c & VC_COL1) m |= GfxVtx_Col0 << 1;
    m |= ((c >> 8) & 0xFF) * GfxVtx_Tex0;   // VC_TEX0.. -> the texture coordinates
    return m;
}
// Decodes `count` vertices; returns false for vertices that must be skipped
// (position index 0xFF/0xFFFF) by marking them in `skip`.
void VertexLoader_Decode(const VertexLayout& l, const uint8_t* src, uint32_t count, HostVertex* out, std::vector<uint8_t>& skip);
