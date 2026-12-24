// SPDX-License-Identifier: GPL-3.0-or-later
// dc_ta.cpp: see dc_ta.h. The layouts of headers and vertices are as KallistiOS documents them
// (dc/pvr.h, dc/pvr/pvr_header.h); the code is ours.
#include "dreamcast/dc_ta.h"

#include <cstring>
#include <iterator>
#include <utility>

namespace
{
// The header's first word
constexpr uint32_t UV16 = 1, GOURAUD = 2, OFFSET = 4, TEXTURE = 8, TWO_VOLUMES = 0x40, STRIP_END = 0x10000000;
int Kind(uint32_t w) { return int(w >> 29); }                   // 0 end of list, 1 clip, 2 object list, 4 polygon, 5 sprite, 7 vertex
int ListOf(uint32_t w) { return int(w >> 24 & 7); }
int ColourForm(uint32_t w) { return int(w >> 4 & 3); }          // 0 packed, 1 floats, 2 brightness, 3 brightness of the previous colour
bool IsVolume(int list) { return list == DC_LIST_OPAQUE_VOLUME || list == DC_LIST_TRANSLUCENT_VOLUME; }

int HeaderPieces(uint32_t w, int list)
{
    if (Kind(w) != 4 || IsVolume(list) || ColourForm(w) != 2) return 1;
    return (w & TWO_VOLUMES) || ((w & TEXTURE) && (w & OFFSET)) ? 2 : 1;
}
int VertexPieces(uint32_t w, int list)
{
    if (IsVolume(list) || Kind(w) == 5) return 2;
    return (w & TEXTURE) && ((w & TWO_VOLUMES) || ColourForm(w) == 1) ? 2 : 1;
}

uint32_t U32(const uint8_t* p) { uint32_t v; std::memcpy(&v, p, 4); return v; }
float F32(const uint8_t* p) { float v; std::memcpy(&v, p, 4); return v; }
float Half(uint32_t v) { v <<= 16; float f; std::memcpy(&f, &v, 4); return f; }    // the upper half of a float
void Packed(uint32_t c, float out[4]) { for (int i = 0; i < 4; i++) out[i] = float(c >> (24 - i * 8) & 0xFF) / 255.0f; }
void Floats(const uint8_t* p, float out[4])
{
    for (int i = 0; i < 4; i++)
    {
        const float f = F32(p + i * 4);
        out[i] = f > 0 ? (f < 1 ? f : 1) : 0;       // (a NaN becomes 0 too)
    }
}
void Bright(const float face[4], float by, float out[4])
{
    by = by > 0 ? (by < 1 ? by : 1) : 0;
    out[0] = face[0];
    for (int i = 1; i < 4; i++) out[i] = face[i] * by;
}
} // namespace

void DcTa::Begin(uint32_t where)
{
    where_ = where;
    scenes_[where].clear();
    list_ = -1;
    half_ = 0;
    // a program uses two or three places in turn; forget what it left behind long ago
    if (scenes_.size() > 16)
        for (auto it = scenes_.begin(); it != scenes_.end();) it = it->first == where ? std::next(it) : scenes_.erase(it);
}

int DcTa::Piece(const uint8_t* p)
{
    std::vector<uint8_t>& s = scenes_[where_];
    if (s.size() >= 32u << 20) return -1;           // (more than the chip's memory holds: a runaway program)
    s.insert(s.end(), p, p + 32);
    if (half_)
    {
        half_ = 0;
        return -1;
    }
    const uint32_t w = U32(p);
    switch (Kind(w))
    {
    case 0:
    {
        const int ended = list_;
        list_ = -1;
        return ended;
    }
    case 4:
    case 5:
        if (list_ < 0) list_ = ListOf(w);
        half_ = HeaderPieces(w, list_) - 1;
        vertex_pieces_ = VertexPieces(w, list_);
        break;
    case 7:
        half_ = vertex_pieces_ - 1;
        break;
    }
    return -1;
}

bool DcTa::Take(uint32_t where, DcScene& out) const
{
    out = DcScene();
    const auto it = scenes_.find(where);
    if (it == scenes_.end()) return false;
    const std::vector<uint8_t>& s = it->second;

    int list = -1;
    DcBatch b;
    float face[4] = {1, 1, 1, 1}, face_offset[4] = {}, face2[4] = {1, 1, 1, 1};
    DcVertex strip[2];
    DcInside strip2[2];
    int in_strip = 0;
    bool open = false;                              // b is in out.lists already and grows
    auto triangle = [&](const DcVertex& p, const DcVertex& q, const DcVertex& r) {
        std::vector<DcBatch>& to = out.lists[list];
        if (!open)
        {
            b.first = uint32_t(out.vertices.size()), b.inside = uint32_t(out.inside.size());
            b.count = 0;
            to.push_back(b);
            open = true;
        }
        out.vertices.insert(out.vertices.end(), {p, q, r});
        to.back().count += 3;
    };

    for (size_t at = 0; at + 32 <= s.size(); at += 32)
    {
        const uint8_t* p = &s[at];
        const uint32_t w = U32(p);
        const int kind = Kind(w);
        if (kind == 0)
        {
            list = -1;
            open = false;
            continue;
        }
        if (kind == 4 || kind == 5)
        {
            if (list < 0) list = ListOf(w);
            const int pieces = HeaderPieces(w, list);
            if (at + pieces * 32 > s.size()) break;
            open = false;
            in_strip = 0;
            b.control = w;
            b.isp = U32(p + 4), b.tsp = U32(p + 8), b.tcw = U32(p + 12);
            b.tsp2 = b.tcw2 = 0;
            if (kind == 4 && !IsVolume(list) && (w & TWO_VOLUMES)) b.tsp2 = U32(p + 16), b.tcw2 = U32(p + 20);
            if (kind == 5) b.control &= ~TWO_VOLUMES;           // (a sprite has one set)
            if (kind == 5)
            {
                Packed(U32(p + 16), face);
                Packed(U32(p + 20), face_offset);
            }
            else if (!IsVolume(list) && ColourForm(w) == 2)
            {
                Floats(p + (pieces == 2 ? 32 : 16), face);
                if (pieces == 2) Floats(p + 48, w & TWO_VOLUMES ? face2 : face_offset);
            }
            at += (pieces - 1) * 32;
            continue;
        }
        if (kind != 7 || list < 0 || list > 4) continue;    // clip areas and object lists: not used here
        const uint32_t c = b.control;
        const int pieces = VertexPieces(c, list);
        if (at + pieces * 32 > s.size()) break;
        at += (pieces - 1) * 32;
        if (IsVolume(list))                         // one triangle
        {
            DcVertex v[3];
            for (int i = 0; i < 3; i++) v[i].x = F32(p + 4 + i * 12), v[i].y = F32(p + 8 + i * 12), v[i].z = F32(p + 12 + i * 12);
            triangle(v[0], v[1], v[2]);
            continue;
        }
        if (Kind(c) == 5)                           // a sprite: four corners, the last one's depth and texture place
        {                                           // follow from the other three
            DcVertex v[4];
            for (int i = 0; i < 3; i++) v[i].x = F32(p + 4 + i * 12), v[i].y = F32(p + 8 + i * 12), v[i].z = F32(p + 12 + i * 12);
            v[3].x = F32(p + 40), v[3].y = F32(p + 44);
            for (int i = 0; i < 3 && (c & TEXTURE); i++) v[i].u = Half(U32(p + 52 + i * 4) >> 16), v[i].v = Half(U32(p + 52 + i * 4) & 0xFFFF);
            const float x1 = v[0].x - v[1].x, y1 = v[0].y - v[1].y, x2 = v[2].x - v[1].x, y2 = v[2].y - v[1].y;
            const float area = x1 * y2 - x2 * y1;
            if (area == 0) continue;
            const float px = v[3].x - v[1].x, py = v[3].y - v[1].y;
            const float s0 = (px * y2 - x2 * py) / area, s2 = (x1 * py - px * y1) / area;
            v[3].z = v[1].z + s0 * (v[0].z - v[1].z) + s2 * (v[2].z - v[1].z);
            v[3].u = v[1].u + s0 * (v[0].u - v[1].u) + s2 * (v[2].u - v[1].u);
            v[3].v = v[1].v + s0 * (v[0].v - v[1].v) + s2 * (v[2].v - v[1].v);
            for (DcVertex& x : v) std::memcpy(x.base, face, sizeof face), std::memcpy(x.offset, face_offset, sizeof face_offset);
            triangle(v[0], v[1], v[2]);
            triangle(v[0], v[2], v[3]);
            continue;
        }
        DcVertex v;
        v.x = F32(p + 4), v.y = F32(p + 8), v.z = F32(p + 12);
        const bool two = c & TWO_VOLUMES;           // a second set follows, for inside a shadow volume
        DcInside v2;
        const int form = ColourForm(c);
        if (c & TEXTURE)
        {
            if (c & UV16)
                v.u = Half(U32(p + 16) >> 16), v.v = Half(U32(p + 16) & 0xFFFF);
            else
                v.u = F32(p + 16), v.v = F32(p + 20);
            if (form == 0) Packed(U32(p + 24), v.base), Packed(U32(p + 28), v.offset);
            else if (form == 1) Floats(p + 32, v.base), Floats(p + 48, v.offset);
            else Bright(face, F32(p + 24), v.base), Bright(face_offset, F32(p + 28), v.offset);
        }
        else if (form == 0) Packed(U32(p + (two ? 16 : 24)), v.base);
        else if (form == 1) Floats(p + 16, v.base);
        else Bright(face, F32(p + (two ? 16 : 24)), v.base);
        if (two && (c & TEXTURE))
        {
            if (c & UV16) v2.u = Half(U32(p + 32) >> 16), v2.v = Half(U32(p + 32) & 0xFFFF);
            else v2.u = F32(p + 32), v2.v = F32(p + 36);
            if (form == 0) Packed(U32(p + 40), v2.base), Packed(U32(p + 44), v2.offset);
            else if (form >= 2) Bright(face2, F32(p + 40), v2.base), Bright(face_offset, F32(p + 44), v2.offset);
        }
        else if (two && form == 0) Packed(U32(p + 20), v2.base);
        else if (two && form >= 2) Bright(face2, F32(p + 20), v2.base);

        if (in_strip >= 2)
        {
            DcVertex p0 = strip[0], p1 = strip[1], p2 = v;
            if (!(c & GOURAUD))                     // one colour a triangle: its last vertex's
                for (DcVertex* x : {&p0, &p1}) std::memcpy(x->base, v.base, sizeof v.base), std::memcpy(x->offset, v.offset, sizeof v.offset);
            if (in_strip & 1) triangle(p1, p0, p2);
            else triangle(p0, p1, p2);
            if (two)
            {
                DcInside q0 = strip2[0], q1 = strip2[1];
                if (!(c & GOURAUD))
                    for (DcInside* x : {&q0, &q1}) std::memcpy(x->base, v2.base, sizeof v2.base), std::memcpy(x->offset, v2.offset, sizeof v2.offset);
                if (in_strip & 1) std::swap(q0, q1);
                out.inside.insert(out.inside.end(), {q0, q1, v2});
            }
        }
        if (in_strip >= 2) strip[0] = strip[1], strip2[0] = strip2[1];
        strip[in_strip ? 1 : 0] = v, strip2[in_strip ? 1 : 0] = v2;
        in_strip = w & STRIP_END ? 0 : in_strip + 1;
    }
    return true;
}
