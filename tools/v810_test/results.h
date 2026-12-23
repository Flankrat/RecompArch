// SPDX-License-Identifier: GPL-3.0-or-later
// What each V810 instruction must leave behind, worked out by hand from the Sacred Tech Scroll's descriptions, not
// taken from a run. The interpreter and recompiled code are written from one text (tools/v810/semantics.py), so
// comparing them can't show a mistake in it; this table can.
//
// Every row: r6 (reg1) and r7 (reg2) before, r30 and the status word before; then r7, r30, the status word, the word at
// 0x1000, the next address and the clocks after (as Beetle VB counts them, with the cache off: the second
// halfword of a four-byte instruction costs 2 to fetch). Memory holds 81 82 83 84 05 06 07 08 at 0x1000. All other registers
// must stay as they were. The program lies at kAt.
#pragma once
#include <cstdint>

struct Result
{
    const char* text;
    uint16_t first, second;
    uint32_t r6, r7, r30, psw;
    uint32_t want7, want30, want_psw, want_memory, want_pc, want_clocks;
};

static constexpr uint32_t kAt = 0x07000100, kWord = 0x84838281, kHi = 0x30303030;

constexpr uint16_t RR(int op, int reg2 = 7, int reg1 = 6) // reg1 is also where a short constant stands
{
    return (uint16_t)(op << 10 | reg2 << 5 | (reg1 & 31));
}
constexpr uint16_t Fl(int sub) // the second half of a float instruction and its like
{
    return (uint16_t)(sub << 10);
}
// flags: 1 Z, 2 S, 4 OV, 8 CY
#define ROW2(text, h, r6, r7, psw, want7, want_psw, clocks) {text, h, 0, r6, r7, kHi, psw, want7, kHi, want_psw, kWord, kAt + 2, clocks}
#define ROW4(text, h, k, r6, r7, psw, want7, want_psw, clocks) {text, h, k, r6, r7, kHi, psw, want7, kHi, want_psw, kWord, kAt + 4, clocks}
#define ROW30(text, h, r6, r7, psw, want7, want30, want_psw, clocks) {text, h, 0, r6, r7, kHi, psw, want7, want30, want_psw, kWord, kAt + 2, clocks}
#define STORE(text, h, k, r6, r7, memory) {text, h, k, r6, r7, kHi, 15, r7, kHi, 15, memory, kAt + 4, 3}
#define FAULT(text, h, k, r6, r7, want7, want_psw, handler, clocks) {text, h, k, r6, r7, kHi, 0, want7, kHi, want_psw, kWord, handler, clocks}

static const Result results[] = {
    // moves: no flags
    ROW2("MOV", RR(0x00), 0x12345678, 9, 15, 0x12345678, 15, 1),
    ROW2("MOV -16", RR(0x10, 7, 0x10), 0, 9, 0, 0xFFFFFFF0, 0, 1),
    ROW2("MOV 15", RR(0x10, 7, 0x0F), 0, 9, 0, 15, 0, 1),
    ROW4("MOVEA -0x8000", RR(0x28), 0x8000, 0x00010000, 9, 15, 0x00008000, 15, 3),
    ROW4("MOVHI", RR(0x2F), 0x8001, 0x00001234, 9, 15, 0x80011234, 15, 3),

    // sums and differences
    ROW2("ADD, overflow", RR(0x01), 1, 0x7FFFFFFF, 0, 0x80000000, 6, 1),
    ROW2("ADD, carry", RR(0x01), 1, 0xFFFFFFFF, 0, 0, 9, 1),
    ROW2("ADD -1", RR(0x11, 7, 31), 0, 0, 15, 0xFFFFFFFF, 2, 1),
    ROW4("ADDI -1", RR(0x29), 0xFFFF, 0x80000000, 9, 0, 0x7FFFFFFF, 12, 3),
    ROW2("SUB, overflow", RR(0x02), 1, 0x80000000, 0, 0x7FFFFFFF, 4, 1),
    ROW2("SUB, borrow", RR(0x02), 2, 1, 0, 0xFFFFFFFF, 10, 1),
    ROW2("CMP, equal", RR(0x03), 5, 5, 14, 5, 1, 1),
    ROW2("CMP, less", RR(0x03), 2, 1, 0, 1, 10, 1),
    ROW2("CMP -1", RR(0x13, 7, 31), 0, 0, 0, 0, 8, 1),

    // products and quotients: r30 gets the upper half or the remainder; the carry stays
    ROW30("MUL, negative", RR(0x08), 3, 0xFFFFFFFE, 15, 0xFFFFFFFA, 0xFFFFFFFF, 10, 13),
    ROW30("MUL, 64 bits", RR(0x08), 0x10000, 0x10000, 0, 0, 1, 5, 13),
    ROW30("MULU", RR(0x0A), 3, 0xFFFFFFFE, 0, 0xFFFFFFFA, 2, 6, 13),
    ROW30("DIV", RR(0x09), 2, 0xFFFFFFF9, 13, 0xFFFFFFFD, 0xFFFFFFFF, 10, 38),
    ROW30("DIV, the one that doesn't fit", RR(0x09), 0xFFFFFFFF, 0x80000000, 0, 0x80000000, 0, 6, 38),
    ROW30("DIVU", RR(0x0B), 2, 0xFFFFFFF9, 15, 0x7FFFFFFC, 1, 8, 36),

    // bits: OV cleared, the carry stays; constants without a sign
    ROW2("OR", RR(0x0C), 0x0F000000, 0xF0F0F0F0, 15, 0xFFF0F0F0, 10, 1),
    ROW2("AND", RR(0x0D), 0x0F0F0F0F, 0xF0F0F0F0, 15, 0, 9, 1),
    ROW2("XOR", RR(0x0E), 0x0000FFFF, 0xFFFFFFFF, 7, 0xFFFF0000, 2, 1),
    ROW2("NOT", RR(0x0F), 0xFFFFFFFF, 9, 15, 0, 9, 1),
    ROW4("ORI", RR(0x2C), 0x8000, 1, 9, 15, 0x00008001, 8, 3),
    ROW4("ANDI", RR(0x2D), 0xFFFF, 0xFFFF8000, 9, 15, 0x00008000, 8, 3),
    ROW4("XORI", RR(0x2E), 0xFFFF, 0xFFFF0000, 9, 0, 0xFFFFFFFF, 2, 3),

    // shifts: five bits of distance; the carry is the last bit out, none for a distance of 0
    ROW2("SHL", RR(0x04), 0x21, 0x80000001, 0, 2, 8, 1),
    ROW2("SHL 0", RR(0x04), 0x20, 1, 15, 1, 0, 1),
    ROW2("SHL 31", RR(0x14, 7, 31), 0, 3, 0, 0x80000000, 10, 1),
    ROW2("SHR", RR(0x05), 1, 0x80000003, 0, 0x40000001, 8, 1),
    ROW2("SHR 4", RR(0x15, 7, 4), 0, 0xF8, 0, 15, 8, 1),
    ROW2("SAR", RR(0x07), 1, 0x80000003, 0, 0xC0000001, 10, 1),
    ROW2("SAR 31", RR(0x17, 7, 31), 0, 0x80000000, 15, 0xFFFFFFFF, 2, 1),
    ROW2("SETF Z, yes", RR(0x12, 7, 2), 0, 9, 1, 1, 1, 1),
    ROW2("SETF Z, no", RR(0x12, 7, 2), 0, 9, 14, 0, 14, 1),
    ROW2("SETF NC, no", RR(0x12, 7, 9), 0, 9, 8, 0, 8, 1),

    // memory and ports: addresses are made even, LD is signed, IN isn't
    ROW4("LD.B", RR(0x30), 0xFFFF, 0x1001, 9, 15, 0xFFFFFF81, 15, 5),
    ROW4("LD.B, positive", RR(0x30), 4, 0x1000, 9, 0, 5, 0, 5),
    ROW4("LD.H", RR(0x31), 0, 0x1003, 9, 15, 0xFFFF8483, 15, 5),
    ROW4("LD.H, positive", RR(0x31), 6, 0x1000, 9, 0, 0x0807, 0, 5),
    ROW4("LD.W", RR(0x33), 0, 0x1003, 9, 15, 0x84838281, 15, 7),
    ROW4("IN.B", RR(0x38), 0xFFFF, 0x1001, 9, 15, 0x81, 15, 5),
    ROW4("IN.H", RR(0x39), 0, 0x1003, 9, 15, 0x8483, 15, 5),
    ROW4("IN.W", RR(0x3B), 4, 0x1002, 9, 15, 0x08070605, 15, 7),
    STORE("ST.B", RR(0x34), 0xFFFF, 0x1002, 0xAABBCCDD, 0x8483DD81),
    STORE("ST.H", RR(0x35), 0, 0x1003, 0xAABBCCDD, 0xCCDD8281),
    STORE("ST.W", RR(0x37), 0, 0x1002, 0xAABBCCDD, 0xAABBCCDD),
    STORE("OUT.B", RR(0x3C), 1, 0x1002, 0xAABBCCDD, 0xDD838281),
    STORE("OUT.H", RR(0x3D), 0, 0x1001, 0xAABBCCDD, 0x8483CCDD),
    STORE("OUT.W", RR(0x3F), 0xFFFC, 0x1007, 0xAABBCCDD, 0xAABBCCDD),
    {"CAXI, equal", RR(0x3A), 0, 0x1000, kWord, 0x11223344, 0, kWord, 0x11223344, 1, 0x11223344, kAt + 4, 28},
    {"CAXI, not equal", RR(0x3A), 0, 0x1000, kWord - 1, 0x11223344, 0, kWord, 0x11223344, 10, kWord, kAt + 4, 28},

    // jumps
    {"JR back", RR(0x2A, 31, 31), 0xFFFC, 6, 7, kHi, 15, 7, kHi, 15, kWord, kAt - 4, 5},
    {"JR far", RR(0x2A, 15, 31), 0xFFFE, 6, 7, kHi, 15, 7, kHi, 15, kWord, kAt + 0x1FFFFFE, 5},
    {"JMP", RR(0x06), 0, 0x07001235, 7, kHi, 15, 7, kHi, 15, kWord, 0x07001234, 3},

    // floats: 1.0 is 3F800000; 0x10 rounded, 0x20 too small, 0x40 too big, 0x80 division by zero, 0x100 no result, 0x200 refused
    ROW4("CMPF.S, less", RR(0x3E), Fl(0), 0x40000000, 0x3F800000, 0, 0x3F800000, 10, 9),
    ROW4("CMPF.S, 0 and -0", RR(0x3E), Fl(0), 0x80000000, 0, 14, 0, 1, 9),
    ROW4("CVT.WS", RR(0x3E), Fl(2), 0xFFFFFFFE, 9, 0, 0xC0000000, 10, 8),
    ROW4("CVT.WS, rounded", RR(0x3E), Fl(2), 0x01000001, 9, 0, 0x4B800000, 0x10, 8),
    ROW4("CVT.SW, 1.5", RR(0x3E), Fl(3), 0x3FC00000, 9, 0, 2, 0x10, 11),
    ROW4("CVT.SW, 2.5", RR(0x3E), Fl(3), 0x40200000, 9, 0, 2, 0x10, 11),
    ROW4("CVT.SW, -1.5", RR(0x3E), Fl(3), 0xBFC00000, 9, 0, 0xFFFFFFFE, 0x12, 11),
    ROW4("TRNC.SW, 1.75", RR(0x3E), Fl(11), 0x3FE00000, 9, 0, 1, 0x10, 10),
    ROW4("TRNC.SW, -1.75", RR(0x3E), Fl(11), 0xBFE00000, 9, 0, 0xFFFFFFFF, 0x12, 10),
    ROW4("ADDF.S", RR(0x3E), Fl(4), 0x40000000, 0x3F800000, 15, 0x40400000, 0, 11),
    ROW4("SUBF.S", RR(0x3E), Fl(5), 0x40000000, 0x3F800000, 0, 0xBF800000, 10, 14),
    ROW4("MULF.S", RR(0x3E), Fl(6), 0x40000000, 0xC0400000, 0, 0xC0C00000, 10, 10),
    ROW4("DIVF.S", RR(0x3E), Fl(7), 0x40000000, 0x3F800000, 15, 0x3F000000, 0, 46),
    FAULT("ADDF.S, too big: the result stays, its exponent less 192", RR(0x3E), Fl(4), 0x7F7FFFFF, 0x7F7FFFFF, 0x1FFFFFFF, 0x5040, 0xFFFFFF60, 11),
    FAULT("DIVF.S by zero", RR(0x3E), Fl(7), 0, 0x3F800000, 0x3F800000, 0x5080, 0xFFFFFF60, 46),
    FAULT("MULF.S, refused", RR(0x3E), Fl(6), 0x7F800000, 0x3F800000, 0x3F800000, 0x5200, 0xFFFFFF60, 10),

    // Nintendo's additions: no flags
    ROW4("XB", RR(0x3E), Fl(8), 6, 0x11223344, 15, 0x11224433, 15, 4),
    ROW4("XH", RR(0x3E), Fl(9), 6, 0x11223344, 15, 0x33441122, 15, 4),
    ROW4("REV", RR(0x3E), Fl(10), 0x12345678, 9, 15, 0x1E6A2C48, 15, 4),
    ROW4("MPYHW, 17 bits", RR(0x3E), Fl(12), 0x0000FFFF, 2, 15, 0x0001FFFE, 15, 11),
    ROW4("MPYHW, negative", RR(0x3E), Fl(12), 0xFFFF8000, 3, 15, 0xFFFE8000, 15, 11),

    // the processor itself
    ROW2("CLI", RR(0x16, 0, 0), 6, 7, 0x1005, 7, 5, 1),
    ROW2("SEI", RR(0x1E, 0, 0), 6, 7, 5, 7, 0x1005, 1),
    ROW2("LDSR PSW", RR(0x1C, 7, 5), 6, 0x000F100A, 5, 0x000F100A, 0x000F100A, 1),
    ROW2("STSR PSW", RR(0x1D, 7, 5), 6, 7, 0x000F100A, 0x000F100A, 0x000F100A, 1),
    ROW2("HALT", RR(0x1A, 0, 0), 6, 7, 5, 7, 5, 1),
    FAULT("TRAP 3", RR(0x18, 0, 3), 0, 6, 7, 7, 0x5000, 0xFFFFFFA0, 15),
    FAULT("TRAP 31", RR(0x18, 0, 31), 0, 6, 7, 7, 0x5000, 0xFFFFFFB0, 15),
    FAULT("DIV by zero", RR(0x09), 0, 0, 7, 7, 0x5000, 0xFFFFFF80, 0),
    FAULT("DIVU by zero", RR(0x0B), 0, 0, 7, 7, 0x5000, 0xFFFFFF80, 0),
};

// Which of the 16 states of the flags (bit n: state n) let each condition through.
static const uint16_t kConditions[16] = {0xF0F0, 0xFF00, 0xAAAA, 0xFFAA, 0xCCCC, 0xFFFF, 0x3C3C, 0xBEBE,
                                         0x0F0F, 0x00FF, 0x5555, 0x0055, 0x3333, 0x0000, 0xC3C3, 0x4141};

// Bit strings of one word: the source at 0x1000, the destination at 0x1100.
struct BitResult
{
    const char* text;
    int sub;
    uint32_t want;
};
static constexpr uint32_t kSource = 0xF0F0CCCC, kDestination = 0xFF00AAAA;
static const BitResult bit_results[] = {
    {"ORBSU", 8, 0xFFF0EEEE},   {"ANDBSU", 9, 0xF0008888},   {"XORBSU", 10, 0x0FF06666},  {"MOVBSU", 11, 0xF0F0CCCC},
    {"ORNBSU", 12, 0xFF0FBBBB}, {"ANDNBSU", 13, 0x0F002222}, {"XORNBSU", 14, 0xF00F9999}, {"NOTBSU", 15, 0x0F0F3333},
};
// Searches of 32 bits that pass over exactly four.
struct SearchResult
{
    const char* text;
    int sub;
    uint32_t word, from;
};
static const SearchResult search_results[] = {
    {"SCH0BSU", 0, 0x0000000F, 0}, {"SCH0BSD", 1, 0xF7FFFFFF, 31}, {"SCH1BSU", 2, 0x00000010, 0}, {"SCH1BSD", 3, 0x08000000, 31}};
