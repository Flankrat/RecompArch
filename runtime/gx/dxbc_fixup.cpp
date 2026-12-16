// SPDX-License-Identifier: GPL-2.0-only
// DXBC container helpers (dxbc_fixup.h): the container checksum and the pixel shader
// declaration-order fix for DXVK 2.6.2.
//
// Container layout (little-endian): "DXBC", 16-byte checksum, version (1.0), total size, chunk
// count, then one offset per chunk; a chunk is a 4-character tag, its data size, its data. The
// program is in the "SHDR" (SM4) or "SHEX" (SM5) chunk as 32-bit tokens.
#include "dxbc_fixup.h"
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

uint32_t Rotl(uint32_t x, unsigned n) { return (x << n) | (x >> (32 - n)); }

// ------------------------------------------------------------ MD5 block step (RFC 1321, 3.4)
// The 64 additive constants: floor(2^32 * |sin(i)|), i = 1..64 (radians)
constexpr uint32_t kSine[64] = {
    0xd76aa478, 0xe8c7b756, 0x242070db, 0xc1bdceee, 0xf57c0faf, 0x4787c62a, 0xa8304613, 0xfd469501,
    0x698098d8, 0x8b44f7af, 0xffff5bb1, 0x895cd7be, 0x6b901122, 0xfd987193, 0xa679438e, 0x49b40821,
    0xf61e2562, 0xc040b340, 0x265e5a51, 0xe9b6c7aa, 0xd62f105d, 0x02441453, 0xd8a1e681, 0xe7d3fbc8,
    0x21e1cde6, 0xc33707d6, 0xf4d50d87, 0x455a14ed, 0xa9e3e905, 0xfcefa3f8, 0x676f02d9, 0x8d2a4c8a,
    0xfffa3942, 0x8771f681, 0x6d9d6122, 0xfde5380c, 0xa4beea44, 0x4bdecfa9, 0xf6bb4b60, 0xbebfbc70,
    0x289b7ec6, 0xeaa127fa, 0xd4ef3085, 0x04881d05, 0xd9d4d039, 0xe6db99e5, 0x1fa27cf8, 0xc4ac5665,
    0xf4292244, 0x432aff97, 0xab9423a7, 0xfc93a039, 0x655b59c3, 0x8f0ccc92, 0xffeff47d, 0x85845dd1,
    0x6fa87e4f, 0xfe2ce6e0, 0xa3014314, 0x4e0811a1, 0xf7537e82, 0xbd3af235, 0x2ad7d2bb, 0xeb86d391,
};

// rotation amounts: four per round, repeated four times within the round
constexpr unsigned kShift[4][4] = { { 7, 12, 17, 22 }, { 5, 9, 14, 20 }, { 4, 11, 16, 23 }, { 6, 10, 15, 21 } };

// Runs one 64-byte block through the compression function, updating state (A, B, C, D)
void Md5Block(uint32_t state[4], const uint8_t block[64])
{
    uint32_t x[16];
    for (int i = 0; i < 16; i++) x[i] = Load32(block + i * 4);
    uint32_t a = state[0], b = state[1], c = state[2], d = state[3];
    for (int i = 0; i < 64; i++)
    {
        const int round = i / 16;
        uint32_t f;
        int k;   // which message word this step adds
        switch (round)
        {
        case 0: f = (b & c) | (~b & d); k = i; break;                  // F
        case 1: f = (b & d) | (c & ~d); k = (5 * i + 1) & 15; break;   // G
        case 2: f = b ^ c ^ d; k = (3 * i + 5) & 15; break;            // H
        default: f = c ^ (b | ~d); k = (7 * i) & 15; break;            // I
        }
        // a = b + ((a + f + X[k] + T[i]) <<< s), then the words rotate one place
        const uint32_t sum = a + f + x[k] + kSine[i];
        const uint32_t next = b + Rotl(sum, kShift[round][i & 3]);
        a = d;
        d = c;
        c = b;
        b = next;
    }
    state[0] += a;
    state[1] += b;
    state[2] += c;
    state[3] += d;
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
    int lastInput = -1;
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
        if (IsInputDecl(op)) lastInput = (int)instrs.size();
        instrs.push_back({ pos, len, IsOutputDecl(op) });
        pos += len;
    }
    if (lastInput < 0) return false;

    // the new order of instructions 0..lastInput: everything else as it was, then the outputs
    std::vector<int> order;
    std::vector<int> outputs;
    for (int i = 0; i <= lastInput; i++) (instrs[i].output ? outputs : order).push_back(i);
    if (outputs.empty()) return false;
    order.insert(order.end(), outputs.begin(), outputs.end());

    // copy the affected range out, then write it back in the new order (same total size)
    const uint32_t rangeStart = instrs[0].start;
    const uint32_t rangeEnd = instrs[lastInput].start + instrs[lastInput].len;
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
    // MD5's starting words (RFC 1321, 3.3)
    uint32_t state[4] = { 0x67452301, 0xefcdab89, 0x98badcfe, 0x10325476 };
    // everything after the checksum field is hashed
    const uint8_t* p = (const uint8_t*)data + 20;
    const size_t n = size > 20 ? size - 20 : 0;
    const size_t whole = n & ~(size_t)63;
    for (size_t i = 0; i < whole; i += 64) Md5Block(state, p + i);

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

    for (uint32_t c = 0; c < chunks; c++)
    {
        const uint32_t off = Load32(blob + 32 + (size_t)c * 4);
        if ((uint64_t)off + 8 > size) return false;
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
