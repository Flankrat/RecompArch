// Copyright 2002-2026 PCSX2 Dev Team
// SPDX-License-Identifier: GPL-3.0-or-later
//
// The PlayStation 2's graphics chip (the "Graphics Synthesizer"), drawn by the processor.
//
// WHAT THIS IS, IN PLAIN WORDS
// The chip has no programs. It is a list of registers and 4 MB of memory of its own, which holds everything: the
// picture that is shown, the one that is drawn, the depth buffer, textures and their colour tables. The main
// processor and vector unit 1 send it packets: a short head ("GIF tag") that says which registers follow, then their
// values. Writing a corner's position is what draws: with the third corner of a triangle the triangle is there.
//
// This one is small and exact about where things lie in memory (gs_rows.h draws the common shapes quickly): it is what tests compare with, and what draws
// until PCSX2's renderer is in. What it doesn't do yet it counts in `left_out`, so nobody takes a wrong picture for a
// right one. Not counted: `Shown` gives one output circuit by itself, not the two mixed with each other and the background.
//
// Modified for RecompArch: follows PCSX2 (pcsx2/GS at commit af2896354507, GPL-3.0+), written new:
//   GSRegs.h                     which bits of a register mean what; what a failed alpha test lets through
//   GSTables.cpp, GSLocalMemory  how pixels lie in the chip's memory; which colours the depth formats hold; widths of 0
//   GSClut.cpp                   the colour table: its 512 places, when it is loaded, how a texture finds its colour
//   GSState.cpp                  when a transfer takes over its registers
//   GSDrawingContext.cpp         textures that say they are larger than 1,024
//   Renderers/SW/GSRendererSW.cpp, GSRasterizer.cpp   no test of an alpha that isn't stored; which edges of a shape count
#pragma once
#include <cstddef>
#include <cstdint>
#include <memory>
#include <vector>

namespace gs
{
constexpr uint32_t MEMORY = 4u << 20;
// How pixels are stored. The Z formats lie in memory as the ones without Z do, but with their blocks in another order.
enum Format : uint32_t
{
    CT32 = 0x00, CT24 = 0x01, CT16 = 0x02, CT16S = 0x0A, T8 = 0x13, T4 = 0x14, T8H = 0x1B, T4HL = 0x24, T4HH = 0x2C,
    Z32 = 0x30, Z24 = 0x31, Z16 = 0x32, Z16S = 0x3A
};
enum Register : uint32_t
{
    PRIM = 0x00, RGBAQ = 0x01, ST = 0x02, UV = 0x03, XYZF2 = 0x04, XYZ2 = 0x05, TEX0_1 = 0x06, TEX0_2 = 0x07, CLAMP_1 = 0x08, FOG = 0x0A,
    XYZF3 = 0x0C, XYZ3 = 0x0D, AD = 0x0E, NOP = 0x0F, TEX1_1 = 0x14, TEX2_1 = 0x16, TEX2_2 = 0x17, XYOFFSET_1 = 0x18, PRMODECONT = 0x1A,
    PRMODE = 0x1B, TEXCLUT = 0x1C, SCANMSK = 0x22, TEXA = 0x3B, FOGCOL = 0x3D, SCISSOR_1 = 0x40, ALPHA_1 = 0x42, DTHE = 0x45, COLCLAMP = 0x46,
    TEST_1 = 0x47, PABE = 0x49, FBA_1 = 0x4A, FRAME_1 = 0x4C, ZBUF_1 = 0x4E, BITBLTBUF = 0x50, TRXPOS = 0x51, TRXREG = 0x52, TRXDIR = 0x53,
    HWREG = 0x54, SIGNAL = 0x60, FINISH = 0x61, LABEL = 0x62
};
struct Vertex
{
    int32_t x, y; // sixteenths of a pixel, as they were sent
    uint32_t z;
    uint8_t rgba[4], fog;
    float s, t, q;
    int32_t u, v; // sixteenths of a texel
};
struct Path // one of the three ways into the chip; a packet may come in parts
{
    uint64_t tag, registers;
    uint32_t loops, field; // still to come: rows, and which register of a row is next
    bool inside;
};
class Crew;   // several threads that draw (gs_crew.h)
class Behind; // the chip on a thread of its own (gs_behind.h)
struct Machine // `Reset` comes first: it makes the memory
{
    std::vector<uint8_t> memory;
    uint64_t reg[0x80];
    Path path[3];
    Vertex now, corner[3]; // what the next position is sent with, and the corners so far
    uint32_t corners;
    float q; // comes with ST in a packet, and counts for the colour after it
    // A transfer that runs: BITBLTBUF, TRXPOS and TRXREG as they were when it began (later writes are for the next one),
    // where the next pixel goes, and what is left of one that came in two halves.
    uint64_t transfer[3];
    uint32_t moving, at_x, at_y;
    uint8_t part[16];
    uint32_t part_size;
    uint16_t table[512]; // the colour table that is loaded: colours of 16 bits, or the halves of 32
    uint32_t table_base[2];
    // The table's colours as the texture that was drawn last found them, and what they were worked out for.
    uint32_t table_changes, colors[256];
    uint64_t colors_for[2];
    // The registers of the picture's output, which the main processor writes itself.
    uint64_t pmode, smode2, dispfb[2], display[2];
    // What the chip tells the main processor: bits 0 SIGNAL and 1 FINISH, as in CSR, and the two marks beside them. A
    // second SIGNAL before the first was answered holds the chip up.
    uint32_t told, signal, label;
    bool halted;
    bool hands_out; // a transfer to the main processor has begun and hasn't been fetched (moving == 2; this is what the program's side may ask)
    uint64_t held;
    uint64_t left_out, triangles, pixels;
    // A way to stop: `work` counts the pixels that were looked at. Beyond `limit` (0: none; `Reset` keeps it) nothing is drawn or
    // moved any more, and `left_out` counts what was asked for, until somebody sets `work` back, for example with every picture.
    uint64_t work, limit = 0;
    // Once this answers true nothing is drawn any more, so that whoever waits for the end waits no longer than needed (`Reset` keeps it).
    // With `Share(..., apart)` it is the chip's own thread that asks.
    bool (*stop)(const void* user) = nullptr;
    const void* stop_user = nullptr;
    bool one_by_one = false; // for tests: every shape is drawn pixel by pixel, none by rows (`Reset` keeps it)
    std::shared_ptr<Crew> crew; // see `Share`; the last one here: it ends before the memory does (`Reset` keeps it)
    std::shared_ptr<Behind> behind; // the same; it ends before the crew
};
// Draws over `helpers` threads more from now on (0: none). The memory comes out the same to the bit, but only after `Finish` is everything in it that was asked for,
// and `pixels` counts it. Whatever reads the memory itself calls it first; everything here does.
// `apart`: the packets are worked off by a thread of their own as well; `path`, `hands_out`, `told`, `signal`, `label`, `halted` and `held` are always as they should be.
void Share(Machine& m, int helpers, bool apart = false);
void NextPicture(Machine& m); // `work` counts from 0 again
void Finish(Machine& m);
void Reset(Machine& m);
void ResetRegisters(Machine& m); // the memory stays as it is
void Answer(Machine& m, uint32_t bits); // the main processor has seen these bits of `told`
void Write(Machine& m, uint32_t number, uint64_t value); // one register, by its number
// A packet, or a part of one, over path 0 to 2; whole groups of 16 bytes. How many bytes were used: it stops behind the
// tag that says "end of packet", so that several packets in a row can be told apart, and where the chip is `halted`. With fewer
// than 16 bytes it uses none.
size_t Packet(Machine& m, uint32_t path, const uint8_t* data, size_t size);
// Pixels that a transfer to the main processor hands out (TRXDIR 1).
std::vector<uint8_t> ReadBack(Machine& m);

// A pixel of the memory as it is stored: base in blocks of 256 bytes, width in 64 pixels.
uint32_t ReadPixel(const Machine& m, uint32_t base, uint32_t width, uint32_t format, uint32_t x, uint32_t y);
void WritePixel(Machine& m, uint32_t base, uint32_t width, uint32_t format, uint32_t x, uint32_t y, uint32_t v);

struct Picture
{
    uint32_t width, height;
    std::vector<uint32_t> pixels; // 0xAABBGGRR
};
Picture Shown(const Machine& m, uint32_t circuit); // what output circuit 0 or 1 shows; empty when it is off
} // namespace gs
