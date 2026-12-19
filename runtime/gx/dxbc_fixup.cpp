// SPDX-License-Identifier: GPL-3.0-or-later
// DXBC container helpers (dxbc_fixup.h): the container checksum and the pixel shader
// declaration-order fix for DXVK 2.6.2.
//
// Container layout (little-endian): "DXBC", 16-byte checksum, version (1.0), total size, chunk
// count, then one offset per chunk; a chunk is a 4-character tag, its data size, its data. The
// program is in the "SHDR" (SM4) or "SHEX" (SM5) chunk as 32-bit tokens.
#include "dxbc_fixup.h"
#include <cmath>
#include <cstring>
#include <vector>

namespace
{
// little-endian 32-bit read / write at any alignment
uint32_t Load32(const uint8_t* p)
{
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

void Store32(uint8_t* p, uint32_t v)
{
    p[0] = (uint8_t)v;
    p[1] = (uint8_t)(v >> 8);
    p[2] = (uint8_t)(v >> 16);
    p[3] = (uint8_t)(v >> 24);
}

// RFC 1321 section 3.4, table T: entry k holds floor(2^32 * |sin(k + 1)|), k + 1 in radians.
// Built by the constructor of a function-local static, which C++ runs exactly once even when
// several shader threads arrive together.
struct Md5AdditiveConstants
{
    uint32_t entries[64];
    Md5AdditiveConstants()
    {
        for (int index = 0; index < 64; ++index)
        {
            const double magnitude = std::abs(std::sin(static_cast<double>(index + 1)));
            entries[index] = static_cast<uint32_t>(magnitude * 4294967296.0);   // truncation is the floor here
        }
    }
};

const Md5AdditiveConstants& AdditiveConstants()
{
    static const Md5AdditiveConstants table;
    return table;
}

uint32_t RotateWordLeft(uint32_t word, unsigned distance)
{
    return (word << distance) | (word >> (32u - distance));   // distance is 4..23 here, never 0
}

// One 64-byte block of RFC 1321 section 3.4 folded into state (A, B, C, D).
void Md5Block(uint32_t state[4], const uint8_t* block)
{
    // shift for each step position (step mod 4), one row per round
    static constexpr unsigned kRotationAmounts[4][4] = { { 7, 12, 17, 22 }, { 5, 9, 14, 20 }, { 4, 11, 16, 23 }, { 6, 10, 15, 21 } };
    // which message word a step reads: (start + stride * position) mod 16 within each round
    static constexpr unsigned kMessageWordStart[4] = { 0, 1, 5, 0 };
    static constexpr unsigned kMessageWordStride[4] = { 1, 5, 3, 7 };

    uint32_t message[16];
    for (unsigned wordIndex = 0; wordIndex < 16; ++wordIndex) message[wordIndex] = Load32(block + wordIndex * 4);

    const uint32_t* additive = AdditiveConstants().entries;
    uint32_t working[4] = { state[0], state[1], state[2], state[3] };
    for (unsigned step = 0; step < 64; ++step)
    {
        const unsigned roundIndex = step / 16;
        const unsigned position = step % 16;
        // instead of renaming the four words after each step, the updated slot walks back by one
        const unsigned target = (4 - step % 4) % 4;
        const uint32_t second = working[(target + 1) % 4];
        const uint32_t third = working[(target + 2) % 4];
        const uint32_t fourth = working[(target + 3) % 4];
        uint32_t mixed;
        switch (roundIndex)
        {
        case 0: mixed = (second & third) | (~second & fourth); break;   // F
        case 1: mixed = (second & fourth) | (third & ~fourth); break;   // G
        case 2: mixed = second ^ third ^ fourth; break;                 // H
        default: mixed = third ^ (second | ~fourth); break;             // I
        }
        const unsigned wordIndex = (kMessageWordStart[roundIndex] + kMessageWordStride[roundIndex] * position) % 16;
        const uint32_t sum = working[target] + mixed + message[wordIndex] + additive[step];
        working[target] = second + RotateWordLeft(sum, kRotationAmounts[roundIndex][step % 4]);
    }
    for (unsigned lane = 0; lane < 4; ++lane) state[lane] += working[lane];
}

// ------------------------------------------------------------ program tokens
constexpr uint32_t kOpCustomData = 0x35;   // its length is the next token, not bits 24-30

bool IsInputDecl(uint32_t op) { return op >= 0x5F && op <= 0x64; }    // dcl_input .. dcl_input_ps_siv
bool IsOutputDecl(uint32_t op) { return op >= 0x65 && op <= 0x67; }   // dcl_output .. dcl_output_siv

bool IsProgramTag(const uint8_t* tag) { return memcmp(tag, "SHDR", 4) == 0 || memcmp(tag, "SHEX", 4) == 0; }

// Reorders the declarations of one pixel shader program (tokens of the SHDR/SHEX chunk, in the
// container's byte order) in place. False, with nothing written, when there is nothing to do
// or the program doesn't walk cleanly.
bool ReorderProgram(uint8_t* prog, uint32_t chunkBytes)
{
    const uint32_t version = Load32(prog);
    if ((version >> 16) != 0) return false;   // pixel shaders only
    const uint32_t length = Load32(prog + 4);   // in tokens, the two header tokens included
    if (length > chunkBytes / 4) return false;

    struct Instr
    {
        uint32_t start, len;
        bool output;
    };
    std::vector<Instr> instrs;
    int latestDeclarationSlot = -1;
    for (uint32_t pos = 2; pos < length;)
    {
        const uint32_t token = Load32(prog + (size_t)pos * 4);
        const uint32_t op = token & 0x7FF;
        uint32_t len;
        if (op == kOpCustomData)
        {
            if (pos + 1 >= length) return false;
            len = Load32(prog + (size_t)(pos + 1) * 4);
        }
        else
            len = (token >> 24) & 0x7F;
        if (len == 0 || len > length - pos) return false;   // the walk would lose its place
        if (IsInputDecl(op)) latestDeclarationSlot = (int)instrs.size();
        instrs.push_back({ pos, len, IsOutputDecl(op) });
        pos += len;
    }
    if (latestDeclarationSlot < 0) return false;

    // the new order of instructions 0..latestDeclarationSlot: everything else as it was, then the outputs
    std::vector<int> order;
    std::vector<int> outputs;
    for (int i = 0; i <= latestDeclarationSlot; i++) (instrs[i].output ? outputs : order).push_back(i);
    if (outputs.empty()) return false;
    order.insert(order.end(), outputs.begin(), outputs.end());

    // copy the affected range out, then write it back in the new order (same total size)
    const uint32_t rangeStart = instrs[0].start;
    const uint32_t rangeEnd = instrs[latestDeclarationSlot].start + instrs[latestDeclarationSlot].len;
    std::vector<uint8_t> old(prog + (size_t)rangeStart * 4, prog + (size_t)rangeEnd * 4);
    uint8_t* out = prog + (size_t)rangeStart * 4;
    for (int i : order)
    {
        const size_t bytes = (size_t)instrs[i].len * 4;
        memcpy(out, old.data() + (size_t)(instrs[i].start - rangeStart) * 4, bytes);
        out += bytes;
    }
    return true;
}
}   // namespace

void DxbcChecksum(const void* data, size_t size, uint32_t out[4])
{
    // RFC 1321 section 3.3 starting words A, B, C, D
    uint32_t state[4] = { 0x67452301u, 0xEFCDAB89u, 0x98BADCFEu, 0x10325476u };
    // "DXBC" and the stored checksum itself are not hashed
    constexpr size_t kHashedRangeStart = 20;
    const uint8_t* p = static_cast<const uint8_t*>(data) + kHashedRangeStart;
    const size_t n = size > kHashedRangeStart ? size - kHashedRangeStart : 0;
    const size_t whole = n - n % 64;   // bytes in complete 64-byte blocks
    for (size_t blockStart = 0; blockStart < whole; blockStart += 64) Md5Block(state, p + blockStart);

    // the tail, padded the container's way (not RFC 1321's): the bit count goes at the front of
    // the last block and 2n + 1 at its end
    const size_t rest = n - whole;
    const uint32_t bits = (uint32_t)(n * 8);
    const uint32_t tailWord = (uint32_t)(n * 2 + 1);
    uint8_t block[64];
    memset(block, 0, sizeof(block));
    if (rest < 56)
    {
        Store32(block, bits);
        if (rest) memcpy(block + 4, p + whole, rest);
        block[4 + rest] = 0x80;
        Store32(block + 60, tailWord);
        Md5Block(state, block);
    }
    else
    {
        memcpy(block, p + whole, rest);
        block[rest] = 0x80;
        Md5Block(state, block);
        memset(block, 0, sizeof(block));
        Store32(block, bits);
        Store32(block + 60, tailWord);
        Md5Block(state, block);
    }
    for (int i = 0; i < 4; i++) out[i] = state[i];
}

bool FixDxbcDeclarationOrder(void* data, size_t size)
{
    uint8_t* blob = (uint8_t*)data;
    if (!blob || size < 32 || memcmp(blob, "DXBC", 4) != 0) return false;
    const uint32_t total = Load32(blob + 24);
    if (total > size) return false;
    const uint32_t chunks = Load32(blob + 28);
    if (32 + (uint64_t)chunks * 4 > size) return false;

    for (uint32_t tableEntry = 0; tableEntry < chunks; ++tableEntry)
    {
        const uint32_t off = Load32(blob + 32 + static_cast<size_t>(tableEntry) * 4);
        if (static_cast<uint64_t>(off) + 8 > size) return false;   // tag and length must fit
        if (!IsProgramTag(blob + off)) continue;
        // the first program chunk decides; later ones are never looked at
        const uint32_t bytes = Load32(blob + off + 4);
        if (bytes < 8 || (uint64_t)off + 8 + bytes > size) return false;
        if (!ReorderProgram(blob + off + 8, bytes)) return false;
        // new checksum over the container's own size (bytes 24-27)
        uint32_t sum[4];
        DxbcChecksum(blob, total, sum);
        for (int i = 0; i < 4; i++) Store32(blob + 4 + i * 4, sum[i]);
        return true;
    }
    return false;
}
