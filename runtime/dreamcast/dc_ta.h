// SPDX-License-Identifier: GPL-3.0-or-later
// dc_ta.h: what a program sends to the graphics chip, collected and taken apart. Programs send lists
// of polygons as 32-byte pieces; the chip stores them and draws them when told to. Here the pieces
// are kept as they came, under the video memory address the program chose for them, and turned into
// triangles when the picture is drawn. Any renderer starts from the DcScene made here.
#pragma once
#include <cstdint>
#include <map>
#include <vector>

enum DcList { DC_LIST_OPAQUE = 0, DC_LIST_OPAQUE_VOLUME = 1, DC_LIST_TRANSLUCENT = 2, DC_LIST_TRANSLUCENT_VOLUME = 3, DC_LIST_PUNCH = 4 };

struct DcVertex
{
    float x = 0, y = 0, z = 0;          // place on the screen; z is 1/distance: larger is nearer
    float u = 0, v = 0;
    float base[4] = {}, offset[4] = {}; // alpha, red, green, blue; 0 to 1
};
// Triangles of one kind: vertices first..first+count, each three in a row one triangle, all wound
// the way the strip's first triangle was
struct DcBatch
{
    uint32_t control = 0;               // the header's four words: list and vertex form, depth and
    uint32_t isp = 0, tsp = 0, tcw = 0; // culling, shading and blending, the texture
    uint32_t first = 0, count = 0;
    bool textured() const { return control & 8; }
    bool has_offset() const { return control & 4; }
};
struct DcScene
{
    std::vector<DcVertex> vertices;
    std::vector<DcBatch> lists[5];
    uint32_t skipped = 0;               // pieces of a kind we don't draw (shadow volumes)
};

struct DcTa
{
    // Start a scene whose lists lie at `where` in video memory
    void Begin(uint32_t where);
    // One 32-byte piece. Returns the list (DcList) it ended, or -1.
    int Piece(const uint8_t* p);
    // The scene collected for `where`, taken apart; false when there is none
    bool Take(uint32_t where, DcScene& out) const;

private:
    std::map<uint32_t, std::vector<uint8_t>> scenes_;
    uint32_t where_ = 0;
    int list_ = -1;                     // the list being sent
    int half_ = 0;                      // 1: the next piece is the second half of a 64-byte one
    int vertex_pieces_ = 1;
};

struct DcMachine;
// Draws the scene the graphics registers point to into video memory, pixel by pixel. Slow and exact:
// the reference that faster renderers are compared with, and enough for tests.
void DcDraw(DcMachine& m);
