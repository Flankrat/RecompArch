// SPDX-License-Identifier: GPL-2.0-or-later
// The vertex loader's interface. vertex_loader.cpp is ported from Dolphin's
// VideoCommon/VertexLoader*.cpp (commit 44f6a70); in place of Dolphin's per-format
// PortableVertexDeclaration every vertex is one fixed HostVertex, and the VC_* bits stand for
// Dolphin's VB_HAS_* components (VertexLoaderBase::GetVertexComponents).
#pragma once
#include "gfx.h"
#include "gx_state.h"
#include <cstddef>
#include <vector>

// One decoded vertex, every part a GX vertex can have (what a part the format lacks holds is
// undefined; VertexLoader_Components says which parts were loaded)
struct HostVertex
{
    float pos[3];       // position (z = 0 for an XY format)
    float nrm[3];       // normal
    float bin[3];       // binormal (NBT formats: the third vector)
    float tan[3];       // tangent (NBT formats: the second vector)
    uint32_t col[2];    // colours: byte 0 = R, byte 1 = G, byte 2 = B, byte 3 = A
    float tex[8][2];    // texture coordinates (t = 0 for an S-only format)
    uint32_t mtx[3];    // matrix row indices: [0] = pos | tex0 << 8 | tex1 << 16 | tex2 << 24,
                        // [1] = tex3..tex6 the same way, [2] = tex7 (bits 8+: renderer's own use)
};
// (gfx.h's vertex elements are HostVertex's members in order: all of them is HostVertex)
static_assert(Gfx_VertexStride(GfxVtx_All) == sizeof(HostVertex));
static_assert(Gfx_VertexOffset(GfxVtx_All, 4) == offsetof(HostVertex, col) && Gfx_VertexOffset(GfxVtx_All, 6) == offsetof(HostVertex, tex) &&
              Gfx_VertexOffset(GfxVtx_All, 1) == offsetof(HostVertex, nrm) && Gfx_VertexOffset(GfxVtx_All, 2) == offsetof(HostVertex, bin) &&
              Gfx_VertexOffset(GfxVtx_All, 3) == offsetof(HostVertex, tan) && Gfx_VertexOffset(GfxVtx_All, 14) == offsetof(HostVertex, mtx));

// The parts a vertex format has (Dolphin's VB_HAS_* bits). These values are kept by the shader
// keys (shadercache vs/ps_keys files) and the ubershader's #defines: don't renumber them
enum : uint32_t
{
    VC_POS3 = 1u << 0,      // the position has three elements (else XY)
    VC_NRM = 1u << 1,       // a normal
    VC_NBT = 1u << 2,       // also a tangent and binormal (set with VC_NRM)
    VC_COL0 = 1u << 3,      // colour 0
    VC_COL1 = 1u << 4,      // colour 1
    VC_POSMTX = 1u << 5,    // the vertex carries its position matrix index
    VC_TEX0 = 1u << 8,      // 8 bits: texture coordinates i (VC_TEX0 << i)
    VC_TEXMTX0 = 1u << 16,  // 8 bits: the vertex carries texture matrix index i (VC_TEXMTX0 << i)
};
// the loader sets colour i's flag as VC_COL0 << i, so colour 1's flag must stay colour 0's shifted by one
static_assert(VC_COL1 == (VC_COL0 << 1), "VC_COL1 must equal VC_COL0 << 1: VertexLoader_Components sets colour i as VC_COL0 << i");

// The VC_* parts a vertex of this layout has (Dolphin: VertexLoaderBase::GetVertexComponents)
uint32_t VertexLoader_Components(const VertexLayout& l);
// Decodes count vertices of layout l (big-endian, as the game wrote them) from data into out.
// skip comes back empty, or with count entries where a non-zero one marks a vertex the
// hardware drops (its position index is all ones; Dolphin: SkipVertex)
void VertexLoader_Decode(const VertexLayout& l, const uint8_t* data, uint32_t count, HostVertex* out, std::vector<uint8_t>& skip);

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
