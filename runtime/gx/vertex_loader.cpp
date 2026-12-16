// Copyright 2008 Dolphin Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later
//
// From Dolphin (https://github.com/dolphin-emu/dolphin), Source/Core/VideoCommon/ at commit
// 44f6a70, GPL-2.0-or-later: the software vertex loader, VertexLoader.cpp
// (CompileVertexTranslator, RunVertices, PosMtx_ReadDirect_UByte, TexMtx_ReadDirect_UByte,
// SkipVertex), VertexLoader_Position.cpp (Pos_ReadDirect, Pos_ReadIndex, PosScale),
// VertexLoader_Normal.cpp (FracAdjust, ReadIndirect, Normal_ReadDirect, Normal_ReadIndex_Offset,
// Normal_ReadIndex, Normal_ReadIndex_Indices3), VertexLoader_Color.cpp (SetCol, SetCol4444,
// SetCol6666, SetCol565, Read24, Color_ReadDirect_*, Color_ReadIndex_*, Color_Read_Dummy),
// VertexLoader_TextCoord.cpp (TCScale, TexCoord_ReadDirect, TexCoord_ReadIndex,
// TexCoord_Read_Dummy), VertexLoaderUtils.h (DataRead, DataGetPosition, DataSkip),
// VertexLoaderManager.cpp (UpdateVertexArrayPointers, cached_arraybases) and
// VertexLoaderBase.cpp (GetVertexComponents). Field layouts from CPMemory.h.
// RecompArch changes:
// - no JIT loaders (VertexLoaderX64/ARM64) and no loader cache (VertexLoaderManager's map): the
//   pipeline is built for each draw from the VertexLayout gx_fifo.cpp's GX_ComputeLayout made;
// - the GetFunction tables (Common::EnumMap) are switches with the same entries;
// - VertexLoader_Components gives VC_* bits (vertex_loader.h; values kept by the shader keys)
//   for Dolphin's VB_HAS_*, plus VC_POS3 for a three-element position;
// - the loader writes one fixed HostVertex (vertex_loader.h) per vertex in place of Dolphin's
//   packed per-format vertex: a vertex starts zeroed, and its matrix indices start as the CP
//   matrix index registers (Dolphin's vertex shader reads those when the vertex has none);
//   the texture matrix indices go to HostVertex::mtx, not into a third texture coordinate
//   (TexMtx_Write_Float* are left out);
// - the NBT vectors go to nrm, tan, bin (Dolphin's normals[0], [1], [2]);
// - the position / normal / tangent / binormal / matrix caches (VertexLoaderManager
//   position_cache, normal_cache, ...) are left out: renderer.cpp keeps its own;
// - SkipVertex marks the vertex in the skip list instead of rewinding the output;
// - array data is read through PhysPtr from the cached array bases, which follow
//   VertexLoaderManager.cpp's UpdateVertexArrayPointers (an indexed attribute's base is taken
//   only when it is in RAM, else the last good one stays; the stride is read each draw); a read
//   outside RAM, or before any base was good, reads zeros (Dolphin reads the host pointer);
// - Read24 reads three bytes (Dolphin reads four and masks the fourth);
// - a colour of an undefined format (6, 7; Dolphin asserts) loads nothing but keeps the colour
//   index in step, as Color_Read_Dummy.
#include "vertex_loader.h"
#include "../kernel/memory.h"

#include <cstring>
#include <limits>
#include <type_traits>

using u8 = uint8_t;
using s8 = int8_t;
using u16 = uint16_t;
using s16 = int16_t;
using u32 = uint32_t;

// ------------------------------------------------------------------ CPMemory.h names
// (VertexComponentFormat, ComponentFormat, ColorFormat and the CP array numbers)
namespace
{
enum VertexComponentFormat : u8 { NotPresent = 0, Direct = 1, Index8 = 2, Index16 = 3 };
enum ComponentFormat : u8 { UByte = 0, Byte = 1, UShort = 2, Short = 3, Float = 4 };   // 5-7: InvalidFloat5-7
enum ColorFormat : u8 { RGB565 = 0, RGB888 = 1, RGB888x = 2, RGBA4444 = 3, RGBA6666 = 4, RGBA8888 = 5 };
enum CPArray : u32 { Position = 0, Normal = 1, Color0 = 2, TexCoord0 = 4 };

constexpr bool IsIndexed(u8 type) { return type >= Index8; }

class VertexLoader;
typedef void (*TPipelineFunction)(VertexLoader* loader);

// The loader's state (Dolphin's VertexLoader members the loader functions use)
class VertexLoader
{
public:
    float m_posScale;
    float m_tcScale[8];
    int m_tcIndex;
    int m_colIndex;
    // which HostVertex::mtx slot (1 + texture coordinate) each texture matrix index read goes
    // to, in stream order (stands for Dolphin's m_curtexmtx / m_texmtxwrite)
    u8 m_texmtxslot[8];
    int m_texmtxread;
    bool m_vertexSkip;
    // glue: where the loader reads and writes (Dolphin's g_video_buffer_read_ptr /
    // g_vertex_manager_write_ptr), and the array registers (cached_arraybases, array_strides)
    const u8* m_read;
    HostVertex* m_vtx;
    u32 m_arrayBase[12];
    u32 m_arrayStride[12];

    TPipelineFunction m_PipelineStages[30];
    int m_numStages = 0;
    void WriteCall(TPipelineFunction func) { m_PipelineStages[m_numStages++] = func; }
};

// ------------------------------------------------------------------ VertexLoaderUtils.h
// Big-endian values to host ones (Common::FromBigEndian) with the tree's byte swaps
template <typename T>
inline T FromBigEndian(T v)
{
    if constexpr (sizeof(T) == 1)
        return v;
    else if constexpr (sizeof(T) == 2)
    {
        u16 x;
        std::memcpy(&x, &v, 2);
        x = _byteswap_ushort(x);
        std::memcpy(&v, &x, 2);
        return v;
    }
    else
    {
        u32 x;
        std::memcpy(&x, &v, 4);
        x = _byteswap_ulong(x);
        std::memcpy(&v, &x, 4);
        return v;
    }
}

// element i of a big-endian array of T (unaligned)
template <typename T>
inline T ReadBE(const u8* p, u32 i)
{
    T v;
    std::memcpy(&v, p + i * sizeof(T), sizeof(T));
    return FromBigEndian(v);
}

template <typename T>
inline T DataRead(VertexLoader* loader)
{
    T v = ReadBE<T>(loader->m_read, 0);
    loader->m_read += sizeof(T);
    return v;
}
inline const u8* DataGetPosition(VertexLoader* loader) { return loader->m_read; }
inline void DataSkip(VertexLoader* loader, u32 skip) { loader->m_read += skip; }

// The data of entry index of CP array arr, len bytes of it (Dolphin:
// cached_arraybases[arr] + index * array_strides[arr]); zeros where that isn't RAM
inline const u8* ArrayData(VertexLoader* loader, u32 arr, u32 index, u32 len)
{
    static const u8 zeros[64] = {};
    if (loader->m_arrayBase[arr] == ~0u) return zeros;   // no valid base was ever set
    u32 addr = loader->m_arrayBase[arr] + index * loader->m_arrayStride[arr];
    if (!PhysRangeOk(addr, len)) return zeros;
    return PhysPtr(addr);
}

// glue: puts a 6-bit matrix row index in its byte of HostVertex::mtx (slot 0 position,
// 1 + i texture coordinate i)
inline void SetMtxIndex(HostVertex* v, u32 slot, u32 value)
{
    u32 word = slot / 4, shift = (slot % 4) * 8;
    v->mtx[word] = (v->mtx[word] & ~(0xFFu << shift)) | (value << shift);
}

// ------------------------------------------------------------------ VertexLoader.cpp
void PosMtx_ReadDirect_UByte(VertexLoader* loader)
{
    u32 posmtx = DataRead<u8>(loader) & 0x3f;
    SetMtxIndex(loader->m_vtx, 0, posmtx);
}

void TexMtx_ReadDirect_UByte(VertexLoader* loader)
{
    u32 texmtx = DataRead<u8>(loader) & 0x3f;
    SetMtxIndex(loader->m_vtx, loader->m_texmtxslot[loader->m_texmtxread], texmtx);
    loader->m_texmtxread++;
}

// ------------------------------------------------------------------ VertexLoader_Position.cpp
template <typename T>
constexpr float PosScale(T val, float scale)
{
    return val * scale;
}

template <>
constexpr float PosScale(float val, float /* scale */)
{
    return val;
}

template <typename T, int N>
void Pos_ReadDirect(VertexLoader* loader)
{
    static_assert(N <= 3, "N > 3 is not sane!");
    const auto scale = loader->m_posScale;

    for (int i = 0; i < N; ++i)
    {
        const float value = PosScale(DataRead<T>(loader), scale);
        loader->m_vtx->pos[i] = value;
    }
}

template <typename I, typename T, int N>
void Pos_ReadIndex(VertexLoader* loader)
{
    static_assert(std::is_unsigned<I>::value, "Only unsigned I is sane!");
    static_assert(N <= 3, "N > 3 is not sane!");

    const auto index = DataRead<I>(loader);
    loader->m_vertexSkip = index == std::numeric_limits<I>::max();
    const u8* data = ArrayData(loader, CPArray::Position, index, N * sizeof(T));
    const auto scale = loader->m_posScale;

    for (int i = 0; i < N; ++i)
    {
        const float value = PosScale(ReadBE<T>(data, i), scale);
        loader->m_vtx->pos[i] = value;
    }
}

template <typename T, int N>
TPipelineFunction PosFunction(u8 type)
{
    switch (type)
    {
    case Direct: return Pos_ReadDirect<T, N>;
    case Index8: return Pos_ReadIndex<u8, T, N>;
    case Index16: return Pos_ReadIndex<u16, T, N>;
    default: return nullptr;
    }
}

template <int N>
TPipelineFunction PosFunction(u8 type, u8 format)
{
    switch (format)
    {
    case UByte: return PosFunction<u8, N>(type);
    case Byte: return PosFunction<s8, N>(type);
    case UShort: return PosFunction<u16, N>(type);
    case Short: return PosFunction<s16, N>(type);
    default: return PosFunction<float, N>(type);   // Float, InvalidFloat5-7
    }
}

// (VertexLoader_Position::GetFunction)
TPipelineFunction Position_GetFunction(u8 type, u8 format, u8 elements)
{
    return elements == 3 ? PosFunction<3>(type, format) : PosFunction<2>(type, format);
}

// ------------------------------------------------------------------ VertexLoader_Normal.cpp
template <typename T>
constexpr float FracAdjust(T val)
{
    // auto const S8FRAC = 1.f / (1u << 6);
    // auto const U8FRAC = 1.f / (1u << 7);
    // auto const S16FRAC = 1.f / (1u << 14);
    // auto const U16FRAC = 1.f / (1u << 15);

    // TODO: is this right?
    return val / float(1u << (sizeof(T) * 8 - std::is_signed_v<T> - 1));
}

template <>
constexpr float FracAdjust(float val)
{
    return val;
}

template <typename T, u32 N, u32 Offset>
void ReadIndirect(VertexLoader* loader, const u8* data)
{
    static_assert(3 == N || 9 == N, "N is only sane as 3 or 9!");
    static_assert(!(Offset != 0 && 9 == N), "N == 9 only makes sense if offset == 0");

    for (u32 i = Offset; i < N + Offset; ++i)
    {
        const float value = FracAdjust(ReadBE<T>(data, i));
        // normals[0], [1], [2]: normal, tangent, binormal
        if (i < 3)
            loader->m_vtx->nrm[i] = value;
        else if (i < 6)
            loader->m_vtx->tan[i - 3] = value;
        else
            loader->m_vtx->bin[i - 6] = value;
    }
}

template <typename T, u32 N>
void Normal_ReadDirect(VertexLoader* loader)
{
    const auto source = DataGetPosition(loader);
    ReadIndirect<T, N * 3, 0>(loader, source);
    DataSkip(loader, N * 3 * sizeof(T));
}

template <typename I, typename T, u32 N, u32 Offset>
void Normal_ReadIndex_Offset(VertexLoader* loader)
{
    static_assert(std::is_unsigned_v<I>, "Only unsigned I is sane!");

    const auto index = DataRead<I>(loader);
    const u8* data = ArrayData(loader, CPArray::Normal, index, (Offset * 3 + N * 3) * sizeof(T));
    ReadIndirect<T, N * 3, Offset * 3>(loader, data);
}

template <typename I, typename T, u32 N>
void Normal_ReadIndex(VertexLoader* loader)
{
    Normal_ReadIndex_Offset<I, T, N, 0>(loader);
}

template <typename I, typename T>
void Normal_ReadIndex_Indices3(VertexLoader* loader)
{
    Normal_ReadIndex_Offset<I, T, 1, 0>(loader);
    Normal_ReadIndex_Offset<I, T, 1, 1>(loader);
    Normal_ReadIndex_Offset<I, T, 1, 2>(loader);
}

template <typename T>
TPipelineFunction NormalFunction(u8 type, bool ntb, bool index3)
{
    switch (type)
    {
    case Direct:   // (index3 doesn't matter: there are no indices)
        return ntb ? Normal_ReadDirect<T, 3> : Normal_ReadDirect<T, 1>;
    case Index8:   // (index3 differs only for NTB)
        return !ntb ? Normal_ReadIndex<u8, T, 1> : index3 ? Normal_ReadIndex_Indices3<u8, T> : Normal_ReadIndex<u8, T, 3>;
    case Index16:
        return !ntb ? Normal_ReadIndex<u16, T, 1> : index3 ? Normal_ReadIndex_Indices3<u16, T> : Normal_ReadIndex<u16, T, 3>;
    default: return nullptr;
    }
}

// (VertexLoader_Normal::GetFunction; elements: 1 N, 3 NTB)
TPipelineFunction Normal_GetFunction(u8 type, u8 format, u8 elements, bool index3)
{
    bool ntb = elements == 3;
    switch (format)
    {
    case UByte: return NormalFunction<u8>(type, ntb, index3);
    case Byte: return NormalFunction<s8>(type, ntb, index3);
    case UShort: return NormalFunction<u16>(type, ntb, index3);
    case Short: return NormalFunction<s16>(type, ntb, index3);
    default: return NormalFunction<float>(type, ntb, index3);   // Float, InvalidFloat5-7
    }
}

// ------------------------------------------------------------------ VertexLoader_Color.cpp
void Color_Read_Dummy(VertexLoader* loader)
{
    loader->m_colIndex++;
}

constexpr u32 alpha_mask = 0xFF000000;

void SetCol(VertexLoader* loader, u32 val)
{
    loader->m_vtx->col[loader->m_colIndex] = val;
    loader->m_colIndex++;
}

// Color comes in format BARG in 16 bits
// BARG -> AABBGGRR
void SetCol4444(VertexLoader* loader, u16 val_)
{
    u32 col, val = val_;
    col = val & 0x00F0;           // col  = 000000R0;
    col |= (val & 0x000F) << 12;  // col |= 0000G000;
    col |= (val & 0xF000) << 8;   // col |= 00B00000;
    col |= (val & 0x0F00) << 20;  // col |= A0000000;
    col |= col >> 4;              // col  = A0B0G0R0 | 0A0B0G0R;
    SetCol(loader, col);
}

// Color comes in format RGBA
// RRRRRRGG GGGGBBBB BBAAAAAA
void SetCol6666(VertexLoader* loader, u32 val)
{
    u32 col = (val >> 16) & 0x000000FC;
    col |= (val >> 2) & 0x0000FC00;
    col |= (val << 12) & 0x00FC0000;
    col |= (val << 26) & 0xFC000000;
    col |= (col >> 6) & 0x03030303;
    SetCol(loader, col);
}

// Color comes in RGB
// RRRRRGGG GGGBBBBB
void SetCol565(VertexLoader* loader, u16 val_)
{
    u32 col, val = val_;
    col = (val >> 8) & 0x0000F8;
    col |= (val << 5) & 0x00FC00;
    col |= (val << 19) & 0xF80000;
    col |= (col >> 5) & 0x070007;
    col |= (col >> 6) & 0x000300;
    SetCol(loader, col | alpha_mask);
}

// the bytes as they are in memory (R first: the low byte on a little-endian host)
u32 Read32(const u8* addr)
{
    u32 value;
    std::memcpy(&value, addr, sizeof(u32));
    return value;
}

u32 Read24(const u8* addr)
{
    return ((u32)addr[0] | ((u32)addr[1] << 8) | ((u32)addr[2] << 16)) | alpha_mask;
}

// a big-endian 24-bit value (Common::swap24)
u32 swap24(const u8* data)
{
    return ((u32)data[0] << 16) | ((u32)data[1] << 8) | data[2];
}

template <typename I>
const u8* ColorAddress(VertexLoader* loader, u32 len)
{
    const auto index = DataRead<I>(loader);
    return ArrayData(loader, CPArray::Color0 + loader->m_colIndex, index, len);
}

template <typename I>
void Color_ReadIndex_16b_565(VertexLoader* loader)
{
    const u8* const address = ColorAddress<I>(loader, 2);
    SetCol565(loader, ReadBE<u16>(address, 0));
}

template <typename I>
void Color_ReadIndex_24b_888(VertexLoader* loader)
{
    const u8* address = ColorAddress<I>(loader, 3);
    SetCol(loader, Read24(address));
}

template <typename I>
void Color_ReadIndex_32b_888x(VertexLoader* loader)
{
    const u8* address = ColorAddress<I>(loader, 3);
    SetCol(loader, Read24(address));
}

template <typename I>
void Color_ReadIndex_16b_4444(VertexLoader* loader)
{
    const u8* const address = ColorAddress<I>(loader, 2);

    u16 value;
    std::memcpy(&value, address, sizeof(u16));

    SetCol4444(loader, value);
}

template <typename I>
void Color_ReadIndex_24b_6666(VertexLoader* loader)
{
    const u8* data = ColorAddress<I>(loader, 3);
    const u32 val = swap24(data);
    SetCol6666(loader, val);
}

template <typename I>
void Color_ReadIndex_32b_8888(VertexLoader* loader)
{
    const u8* address = ColorAddress<I>(loader, 4);
    SetCol(loader, Read32(address));
}

void Color_ReadDirect_24b_888(VertexLoader* loader)
{
    SetCol(loader, Read24(DataGetPosition(loader)));
    DataSkip(loader, 3);
}

void Color_ReadDirect_32b_888x(VertexLoader* loader)
{
    SetCol(loader, Read24(DataGetPosition(loader)));
    DataSkip(loader, 4);
}

void Color_ReadDirect_16b_565(VertexLoader* loader)
{
    SetCol565(loader, DataRead<u16>(loader));
}

void Color_ReadDirect_16b_4444(VertexLoader* loader)
{
    u16 value;
    std::memcpy(&value, DataGetPosition(loader), sizeof(u16));

    SetCol4444(loader, value);
    DataSkip(loader, 2);
}

void Color_ReadDirect_24b_6666(VertexLoader* loader)
{
    SetCol6666(loader, swap24(DataGetPosition(loader)));
    DataSkip(loader, 3);
}

void Color_ReadDirect_32b_8888(VertexLoader* loader)
{
    SetCol(loader, Read32(DataGetPosition(loader)));
    DataSkip(loader, 4);
}

template <typename I>
TPipelineFunction ColorIndexFunction(u8 format)
{
    switch (format)
    {
    case RGB565: return Color_ReadIndex_16b_565<I>;
    case RGB888: return Color_ReadIndex_24b_888<I>;
    case RGB888x: return Color_ReadIndex_32b_888x<I>;
    case RGBA4444: return Color_ReadIndex_16b_4444<I>;
    case RGBA6666: return Color_ReadIndex_24b_6666<I>;
    case RGBA8888: return Color_ReadIndex_32b_8888<I>;
    default: return nullptr;
    }
}

// (VertexLoader_Color::GetFunction)
TPipelineFunction Color_GetFunction(u8 type, u8 format)
{
    if (format > RGBA8888) return nullptr;
    switch (type)
    {
    case Direct:
        switch (format)
        {
        case RGB565: return Color_ReadDirect_16b_565;
        case RGB888: return Color_ReadDirect_24b_888;
        case RGB888x: return Color_ReadDirect_32b_888x;
        case RGBA4444: return Color_ReadDirect_16b_4444;
        case RGBA6666: return Color_ReadDirect_24b_6666;
        default: return Color_ReadDirect_32b_8888;
        }
    case Index8: return ColorIndexFunction<u8>(format);
    case Index16: return ColorIndexFunction<u16>(format);
    default: return nullptr;
    }
}

// ------------------------------------------------------------------ VertexLoader_TextCoord.cpp
void TexCoord_Read_Dummy(VertexLoader* loader)
{
    loader->m_tcIndex++;
}

template <typename T>
constexpr float TCScale(T val, float scale)
{
    return val * scale;
}

template <>
constexpr float TCScale(float val, float /* scale */)
{
    return val;
}

template <typename T, int N>
void TexCoord_ReadDirect(VertexLoader* loader)
{
    const auto scale = loader->m_tcScale[loader->m_tcIndex];

    for (int i = 0; i != N; ++i)
        loader->m_vtx->tex[loader->m_tcIndex][i] = TCScale(DataRead<T>(loader), scale);

    ++loader->m_tcIndex;
}

template <typename I, typename T, int N>
void TexCoord_ReadIndex(VertexLoader* loader)
{
    static_assert(std::is_unsigned<I>::value, "Only unsigned I is sane!");

    const auto index = DataRead<I>(loader);
    const u8* data = ArrayData(loader, CPArray::TexCoord0 + loader->m_tcIndex, index, N * sizeof(T));
    const auto scale = loader->m_tcScale[loader->m_tcIndex];

    for (int i = 0; i != N; ++i)
        loader->m_vtx->tex[loader->m_tcIndex][i] = TCScale(ReadBE<T>(data, i), scale);

    ++loader->m_tcIndex;
}

template <typename T, int N>
TPipelineFunction TexFunction(u8 type)
{
    switch (type)
    {
    case Direct: return TexCoord_ReadDirect<T, N>;
    case Index8: return TexCoord_ReadIndex<u8, T, N>;
    case Index16: return TexCoord_ReadIndex<u16, T, N>;
    default: return nullptr;
    }
}

template <int N>
TPipelineFunction TexFunction(u8 type, u8 format)
{
    switch (format)
    {
    case UByte: return TexFunction<u8, N>(type);
    case Byte: return TexFunction<s8, N>(type);
    case UShort: return TexFunction<u16, N>(type);
    case Short: return TexFunction<s16, N>(type);
    default: return TexFunction<float, N>(type);   // Float, InvalidFloat5-7
    }
}

// (VertexLoader_TextCoord::GetFunction; elements: 1 S, 2 ST)
TPipelineFunction TextCoord_GetFunction(u8 type, u8 format, u8 elements)
{
    return elements == 2 ? TexFunction<2>(type, format) : TexFunction<1>(type, format);
}

// ------------------------------------------------------------------ VertexLoader.cpp
// (VertexLoader::VertexLoader and CompileVertexTranslator: the stages that read one vertex;
// the native vertex declaration they also made is HostVertex here)
void CompileVertexTranslator(VertexLoader& loader, const VertexLayout& l)
{
    // generate frac factors
    loader.m_posScale = 1.0f / (1U << l.posShift);
    for (u32 i = 0; i < 8; i++)
        loader.m_tcScale[i] = 1.0f / (1U << l.texShift[i]);

    // Position Matrix Index
    if (l.posMtxIdx)
        loader.WriteCall(PosMtx_ReadDirect_UByte);

    int texmtx = 0;
    for (u32 i = 0; i < 8; i++)
    {
        if (l.texMtxIdx[i])
        {
            loader.m_texmtxslot[texmtx++] = (u8)(1 + i);
            loader.WriteCall(TexMtx_ReadDirect_UByte);
        }
    }

    // Write vertex position loader
    if (TPipelineFunction f = Position_GetFunction(l.pos, l.posFmt, l.posCnt))
        loader.WriteCall(f);

    // Normals
    if (l.nrm != NotPresent)
    {
        if (TPipelineFunction pFunc = Normal_GetFunction(l.nrm, l.nrmFmt, l.nrmCnt, l.nrmIndex3))
            loader.WriteCall(pFunc);
    }

    for (u32 i = 0; i < 2; i++)
    {
        TPipelineFunction pFunc = Color_GetFunction(l.col[i], l.colFmt[i]);

        if (pFunc != nullptr)
        {
            loader.WriteCall(pFunc);
        }
        else
        {
            // Keep colIndex in sync if color 0 is absent but color 1 is present
            // (and if color 0 has an undefined format)
            if (i == 0 && (l.col[0] != NotPresent || l.col[1] != NotPresent))
                loader.WriteCall(Color_Read_Dummy);
        }
    }

    for (u32 i = 0; i < 8; i++)
    {
        const u8 tc = l.tex[i];

        if (tc != NotPresent)
        {
            loader.WriteCall(TextCoord_GetFunction(tc, l.texFmt[i], l.texCnt[i]));
        }
        else
        {
            // if there's more tex coords later, have to write a dummy call
            bool has_more = false;
            for (u32 j = i + 1; j < 8; ++j)
            {
                if (l.tex[j] != NotPresent)
                {
                    has_more = true;
                    // Keep tcIndex in sync so that the correct array is used later
                    loader.WriteCall(TexCoord_Read_Dummy);
                    break;
                }
            }
            if (!has_more)
            {
                // no more tex coords, so exit loop (the matrix indices were read above)
                break;
            }
        }
    }
}
}  // namespace

// ------------------------------------------------------------------ VertexLoaderManager.cpp
// The array bases the loader reads through, kept from draw to draw (Dolphin's
// cached_arraybases; physical addresses here, ~0u: never set, reads zeros)
static u32 cached_arraybases[12] = { ~0u, ~0u, ~0u, ~0u, ~0u, ~0u, ~0u, ~0u, ~0u, ~0u, ~0u, ~0u };

// (UpdateVertexArrayPointers)
static void UpdateVertexArrayPointers(const VertexLayout& l)
{
    // Some games such as Burnout 2 can put invalid addresses into
    // the array base registers. (see issue 8591)
    // But the vertex arrays with invalid addresses aren't actually enabled.
    // Note: Only array bases 0 through 11 are used by the Vertex loaders.
    //       12 through 15 are used for loading data into xfmem.
    // We also only update the array base if the vertex description states we are going to use it.
    // (GetPointerForRange(base, sizeof(u32)) is PhysRangeOk(base, 4) here)
    auto update = [](u32 arr) {
        const u32 base = g_gx.cp[CP_ARRAY_BASE + arr];
        if (PhysRangeOk(base, sizeof(u32)))
            cached_arraybases[arr] = base;
    };
    if (IsIndexed(l.pos))
        update(CPArray::Position);
    if (IsIndexed(l.nrm))
        update(CPArray::Normal);
    for (u32 i = 0; i < 2; i++)
    {
        if (IsIndexed(l.col[i]))
            update(CPArray::Color0 + i);
    }
    for (u32 i = 0; i < 8; i++)
    {
        if (IsIndexed(l.tex[i]))
            update(CPArray::TexCoord0 + i);
    }
}

// (VertexLoaderBase::GetVertexComponents, as VC_* bits; VC_POS3 is RecompArch's own: Dolphin
// keeps the position's element count in the vertex declaration)
uint32_t VertexLoader_Components(const VertexLayout& l)
{
    uint32_t components = 0;
    if (l.posCnt == 3)
        components |= VC_POS3;
    if (l.posMtxIdx)
        components |= VC_POSMTX;
    for (u32 i = 0; i < 8; i++)
    {
        if (l.texMtxIdx[i])
            components |= VC_TEXMTX0 << i;
    }
    if (l.nrm != NotPresent)
    {
        components |= VC_NRM;
        if (l.nrmCnt == 3)
            components |= VC_NBT;
    }
    for (u32 i = 0; i < 2; i++)
    {
        if (l.col[i] != NotPresent)
            components |= VC_COL0 << i;
    }
    for (u32 i = 0; i < 8; i++)
    {
        if (l.tex[i] != NotPresent)
            components |= VC_TEX0 << i;
    }
    return components;
}

// (VertexLoader::RunVertices)
void VertexLoader_Decode(const VertexLayout& l, const uint8_t* data, uint32_t count, HostVertex* out, std::vector<uint8_t>& skip)
{
    VertexLoader loader;
    CompileVertexTranslator(loader, l);
    UpdateVertexArrayPointers(l);
    for (u32 i = 0; i < 12; i++)
    {
        loader.m_arrayBase[i] = cached_arraybases[i];
        loader.m_arrayStride[i] = g_gx.cp[CP_ARRAY_STRIDE + i] & 0xFF;   // (read each draw)
    }
    // the matrix indices a vertex without its own uses: the CP's (Dolphin's vertex shader reads
    // g_main_cp_state.matrix_index_a / _b), in HostVertex::mtx's layout
    const u32 ma = g_gx.cp[CP_MATINDEX_A], mb = g_gx.cp[CP_MATINDEX_B];
    u32 defaultMtx[3];
    defaultMtx[0] = (ma & 0x3F) | ((ma >> 6) & 0x3F) << 8 | ((ma >> 12) & 0x3F) << 16 | ((ma >> 18) & 0x3F) << 24;
    defaultMtx[1] = ((ma >> 24) & 0x3F) | (mb & 0x3F) << 8 | ((mb >> 6) & 0x3F) << 16 | ((mb >> 12) & 0x3F) << 24;
    defaultMtx[2] = (mb >> 18) & 0x3F;
    const bool canSkip = IsIndexed(l.pos);   // indexed position formats may skip the vertex

    skip.clear();
    loader.m_read = data;
    for (u32 v = 0; v < count; v++)
    {
        HostVertex* vtx = &out[v];
        std::memset(vtx, 0, sizeof(HostVertex));
        std::memcpy(vtx->mtx, defaultMtx, sizeof(defaultMtx));
        loader.m_vtx = vtx;
        loader.m_tcIndex = 0;
        loader.m_colIndex = 0;
        loader.m_texmtxread = 0;
        loader.m_vertexSkip = false;
        for (int s = 0; s < loader.m_numStages; s++)
            loader.m_PipelineStages[s](&loader);
        // (SkipVertex)
        if (canSkip && loader.m_vertexSkip)
        {
            if (skip.empty()) skip.assign(count, 0);
            skip[v] = 1;
        }
    }
}
