// SPDX-License-Identifier: GPL-3.0-or-later
// Binary patches for game files (see patch_apply.h).
#include "patch_apply.h"

#include <algorithm>
#include <array>
#include <cctype>
#include <cerrno>
#include <cstring>
#include <new>
#include <stdexcept>

// xdelta3 3.1.0 (https://github.com/jmacd/xdelta-gpl, GPL-2.0-or-later), built by cmake/mod_deps.cmake with
// a 64-bit window size type, so its usize_t is 64 bits on every platform we build for
extern "C" int xd3_decode_memory(const uint8_t* input, uint64_t input_size, const uint8_t* source, uint64_t source_size,
                                 uint8_t* output, uint64_t* output_size, uint64_t avail_output, int flags);
extern "C" int xd3_encode_memory(const uint8_t* input, uint64_t input_size, const uint8_t* source, uint64_t source_size,
                                 uint8_t* output, uint64_t* output_size, uint64_t avail_output, int flags);

namespace
{
// xdelta3.h's flags and errors used here
constexpr int XD3_SEC_DJW = 1 << 5, XD3_SEC_FGK = 1 << 6, XD3_SEC_LZMA = 1 << 24, XD3_ADLER32 = 1 << 10;
constexpr int XD3_INVALID_INPUT = -17712, XD3_INTERNAL = -17710;

std::string Lower(std::string s)
{
    for (char& c : s) c = (char)std::tolower((unsigned char)c);
    return s;
}

// BPS/UPS number: 7 bits per byte, the high bit ends it, and each continuation adds one
// more "step" so every value has a single encoding
bool Varint(const std::vector<uint8_t>& p, size_t& pos, size_t end, uint64_t& v)
{
    uint64_t data = 0, shift = 1;
    for (int n = 0; n < 10; n++)
    {
        if (pos >= end) return false;
        uint8_t x = p[pos++];
        data += (uint64_t)(x & 0x7F) * shift;
        if (x & 0x80)
        {
            v = data;
            return true;
        }
        shift <<= 7;
        data += shift;
    }
    return false;
}

uint32_t Le32(const uint8_t* p) { return p[0] | (p[1] << 8) | (p[2] << 16) | ((uint32_t)p[3] << 24); }

// The three CRC32s at the end of a BPS/UPS patch: source, target, the patch before them
bool Footer(const std::vector<uint8_t>& patch, uint32_t& src, uint32_t& dst, std::string& error)
{
    size_t n = patch.size();
    if (Patch_Crc32(patch.data(), n - 4) != Le32(&patch[n - 4]))
    {
        error = "the patch is damaged (its own checksum does not match)";
        return false;
    }
    src = Le32(&patch[n - 12]);
    dst = Le32(&patch[n - 8]);
    return true;
}

const char* const kPatchTooBig = "the patch says its result is bigger than any such file: it is damaged";

std::string WrongSource(uint64_t size, uint32_t crc, const uint8_t* source, uint64_t sourceSize)
{
    char b[160];
    snprintf(b, sizeof(b), "made for another file (expects %llu bytes, CRC32 %08X; this one has %llu bytes, CRC32 %08X)",
             (unsigned long long)size, crc, (unsigned long long)sourceSize, Patch_Crc32(source, sourceSize));
    return b;
}

bool ApplyBps(const std::vector<uint8_t>& patch, const uint8_t* source, uint64_t sourceSize, PatchOutput& out,
              std::string& error, uint64_t maxSize)
{
    if (patch.size() < 4 + 3 + 12 || memcmp(patch.data(), "BPS1", 4) != 0)
    {
        error = "not a BPS patch (no BPS1 header)";
        return false;
    }
    uint32_t srcCrc, dstCrc;
    if (!Footer(patch, srcCrc, dstCrc, error)) return false;
    size_t pos = 4, end = patch.size() - 12;
    uint64_t srcSize, dstSize, meta;
    if (!Varint(patch, pos, end, srcSize) || !Varint(patch, pos, end, dstSize) || !Varint(patch, pos, end, meta))
    {
        error = "the BPS header is damaged";
        return false;
    }
    if (sourceSize != srcSize || Patch_Crc32(source, sourceSize) != srcCrc)
    {
        error = WrongSource(srcSize, srcCrc, source, sourceSize);
        return false;
    }
    pos += meta;   // metadata (text about the patch): not needed
    if (dstSize > maxSize)
    {
        error = kPatchTooBig;
        return false;
    }
    // the target's size is in the header: the output is made that size once, then filled
    uint8_t* dst = out.Resize(dstSize);
    if (!dst && dstSize)
    {
        error = kPatchNoRoom;
        return false;
    }
    uint64_t o = 0;                   // output position
    // SourceCopy / TargetCopy positions, moved by signed steps: counted modulo 2^64, so a step past
    // either end gives a huge position, which the checks below refuse
    uint64_t srcRel = 0, dstRel = 0;
    while (pos < end)
    {
        uint64_t data;
        if (!Varint(patch, pos, end, data)) break;
        uint64_t action = data & 3, length = (data >> 2) + 1;
        if (o + length > dstSize) break;
        if (action == 0)   // SourceRead: the source at the output position
        {
            if (o + length > sourceSize) break;
            memcpy(dst + o, source + o, length);
            o += length;
        }
        else if (action == 1)   // TargetRead: bytes from the patch
        {
            if (pos + length > end) break;
            memcpy(dst + o, patch.data() + pos, length);
            o += length;
            pos += length;
        }
        else
        {
            uint64_t d;
            if (!Varint(patch, pos, end, d)) break;
            const uint64_t delta = (d & 1) ? 0 - (d >> 1) : d >> 1;
            if (action == 2)   // SourceCopy: from anywhere in the source
            {
                srcRel += delta;
                if (srcRel > sourceSize || length > sourceSize - srcRel) break;
                memcpy(dst + o, source + srcRel, length);
                o += length;
                srcRel += length;
            }
            else   // TargetCopy: from earlier output, byte by byte (it may overlap itself)
            {
                dstRel += delta;
                if (dstRel >= o) break;
                for (uint64_t k = 0; k < length && dstRel < o; k++) dst[o++] = dst[dstRel++];
            }
        }
    }
    if (o != dstSize || Patch_Crc32(dst, dstSize) != dstCrc)
    {
        error = "the patched file does not match the patch's checksum (damaged patch)";
        return false;
    }
    return true;
}

bool ApplyUps(const std::vector<uint8_t>& patch, const uint8_t* source, uint64_t sourceSize, PatchOutput& out,
              std::string& error, uint64_t maxSize)
{
    if (patch.size() < 4 + 2 + 12 || memcmp(patch.data(), "UPS1", 4) != 0)
    {
        error = "not a UPS patch (no UPS1 header)";
        return false;
    }
    uint32_t srcCrc, dstCrc;
    if (!Footer(patch, srcCrc, dstCrc, error)) return false;
    size_t pos = 4, end = patch.size() - 12;
    uint64_t srcSize, dstSize;
    if (!Varint(patch, pos, end, srcSize) || !Varint(patch, pos, end, dstSize))
    {
        error = "the UPS header is damaged";
        return false;
    }
    if (sourceSize != srcSize || Patch_Crc32(source, sourceSize) != srcCrc)
    {
        error = WrongSource(srcSize, srcCrc, source, sourceSize);
        return false;
    }
    if (dstSize > maxSize)
    {
        error = kPatchTooBig;
        return false;
    }
    // the target starts as the source (cut or padded with zeros to its size); each block
    // skips some bytes, then XORs patch bytes in until a 0 byte, which stands for one
    // unchanged byte
    uint8_t* dst = out.Resize(dstSize);
    if (!dst && dstSize)
    {
        error = kPatchNoRoom;
        return false;
    }
    if (dstSize) memcpy(dst, source, (size_t)std::min(sourceSize, dstSize));
    uint64_t o = 0;
    while (pos < end)
    {
        uint64_t skip;
        if (!Varint(patch, pos, end, skip)) break;
        o += skip;
        while (pos < end)
        {
            uint8_t x = patch[pos++];
            if (o < dstSize) dst[o] ^= x;
            o++;
            if (!x) break;
        }
    }
    if (Patch_Crc32(dst, dstSize) != dstCrc)
    {
        error = "the patched file does not match the patch's checksum (damaged patch)";
        return false;
    }
    return true;
}

bool ApplyIps(const std::vector<uint8_t>& patch, const uint8_t* source, uint64_t sourceSize, PatchOutput& out,
              std::string& error)
{
    if (patch.size() < 8 || memcmp(patch.data(), "PATCH", 5) != 0)
    {
        error = "not an IPS patch (no PATCH header)";
        return false;
    }
    uint8_t* dst = out.Resize(sourceSize);   // starts as the source
    if (!dst && sourceSize)
    {
        error = kPatchNoRoom;
        return false;
    }
    if (sourceSize) memcpy(dst, source, (size_t)sourceSize);
    // a record past the end makes the file longer
    auto grow = [&](uint64_t n) {
        if (n <= out.Size()) return true;
        dst = out.Resize(n);
        return dst != nullptr;
    };
    size_t pos = 5;
    for (;;)
    {
        if (pos + 3 > patch.size())
        {
            error = "the IPS patch ends without EOF";
            return false;
        }
        if (memcmp(&patch[pos], "EOF", 3) == 0)
        {
            pos += 3;
            break;
        }
        if (pos + 5 > patch.size())
        {
            error = "the IPS patch ends inside a record";
            return false;
        }
        uint32_t off = (patch[pos] << 16) | (patch[pos + 1] << 8) | patch[pos + 2];
        uint32_t size = (patch[pos + 3] << 8) | patch[pos + 4];
        pos += 5;
        if (size)
        {
            if (pos + size > patch.size())
            {
                // (it used to stop here and report the patch as applied, half done)
                error = "the IPS patch ends inside a record";
                return false;
            }
            if (!grow((uint64_t)off + size))
            {
                error = kPatchNoRoom;
                return false;
            }
            memcpy(dst + off, patch.data() + pos, size);
            pos += size;
        }
        else   // a run: 2-byte count, 1 byte value
        {
            if (pos + 3 > patch.size())
            {
                error = "the IPS patch ends inside a record";
                return false;
            }
            uint32_t count = (patch[pos] << 8) | patch[pos + 1];
            if (!grow((uint64_t)off + count))
            {
                error = kPatchNoRoom;
                return false;
            }
            memset(dst + off, patch[pos + 2], count);
            pos += 3;
        }
    }
    if (pos + 3 <= patch.size())   // the truncation extension: the file's new size
    {
        // (a failed Resize used to be ignored here: the patch then counted as applied with the
        // file left at its longer size)
        const uint32_t newSize = (patch[pos] << 16) | (patch[pos + 1] << 8) | patch[pos + 2];
        if (!out.Resize(newSize) && newSize)
        {
            error = kPatchNoRoom;
            return false;
        }
    }
    return true;
}

bool ApplyVcdiff(const std::vector<uint8_t>& patch, const uint8_t* source, uint64_t sourceSize, PatchOutput& out,
                 std::string& error, uint64_t maxSize)
{
    if (patch.size() < 4 || patch[0] != 0xD6 || patch[1] != 0xC3 || patch[2] != 0xC4)
    {
        error = "not an xdelta/VCDIFF patch";
        return false;
    }
    // the target's size isn't in the header: start with room for the bigger of the two
    // and grow when xdelta3 says the output doesn't fit
    // (xdelta3 needs a little room past the end: a window's worth above the biggest result)
    const uint64_t most = maxSize + (16u << 20);
    uint64_t cap = std::min(most, std::max<uint64_t>({ sourceSize + sourceSize / 4, patch.size() * 4, 1 << 20 }));
    for (;;)
    {
        uint8_t* dst = out.Resize(cap);
        if (!dst)
        {
            error = kPatchNoRoom;
            return false;
        }
        uint64_t got = 0;
        // no source at all (a patch that only adds data) is passed as none
        int r = xd3_decode_memory(patch.data(), patch.size(), sourceSize ? source : nullptr, sourceSize, dst, &got,
                                  cap, 0);
        if (r == 0 && got <= maxSize)
        {
            // cut the output to what xdelta3 wrote; if that fails the file would keep its
            // zero tail, so the patch has not been applied
            if (!out.Resize(got) && got)
            {
                error = kPatchNoRoom;
                return false;
            }
            return true;
        }
        if (r == ENOSPC && cap < most)
        {
            cap = std::min(most, cap * 2);
            continue;
        }
        if (r == ENOSPC || r == 0)   // (more than the biggest result, one way or the other)
        {
            out.Resize(0);
            error = kPatchTooBig;
            return false;
        }
        out.Resize(0);
        error = r == XD3_INVALID_INPUT ? "the xdelta patch doesn't fit this file or is damaged"
              : r == XD3_INTERNAL      ? "the xdelta patch uses a feature this program can't read"
              : r == ENOMEM            ? "the xdelta patch is damaged or needs too much memory"
                                       : "the xdelta patch could not be applied (error " + std::to_string(r) + ")";
        return false;
    }
}

}   // namespace

uint32_t Patch_Crc32(const uint8_t* data, uint64_t size)
{
    // (made once, thread-safely: a function-local static is initialised under a lock; a
    // plain flag let two threads patching at once read a half-made table)
    static const std::array<uint32_t, 256> table = [] {
        std::array<uint32_t, 256> t{};
        for (uint32_t i = 0; i < 256; i++)
        {
            uint32_t c = i;
            for (int k = 0; k < 8; k++) c = (c & 1) ? 0xEDB88320u ^ (c >> 1) : c >> 1;
            t[i] = c;
        }
        return t;
    }();
    uint32_t c = 0xFFFFFFFFu;
    for (uint64_t i = 0; i < size; i++) c = table[(c ^ data[i]) & 0xFF] ^ (c >> 8);
    return c ^ 0xFFFFFFFFu;
}

PatchFormat Patch_FormatOf(const std::string& fileName)
{
    std::string l = Lower(fileName);
    auto ends = [&](const char* e) { size_t n = strlen(e); return l.size() > n && l.compare(l.size() - n, n, e) == 0; };
    if (ends(".bps")) return PatchFormat::Bps;
    if (ends(".ups")) return PatchFormat::Ups;
    if (ends(".ips")) return PatchFormat::Ips;
    if (ends(".xdelta") || ends(".xdelta3") || ends(".vcdiff")) return PatchFormat::Vcdiff;
    return PatchFormat::None;
}

std::string Patch_TargetName(const std::string& fileName)
{
    if (Patch_FormatOf(fileName) == PatchFormat::None) return "";
    return fileName.substr(0, fileName.rfind('.'));
}

const char* const kPatchNoRoom = "not enough memory or disk space for the patched file";

uint8_t* PatchVectorOutput::Resize(uint64_t n)
{
    // (a patch's header says how big its output is: a huge size is length_error, not
    // bad_alloc, and an uncaught one ended the game at every start while the mod was on)
    if (n > v_.max_size()) n = UINT64_MAX;
    try
    {
        if (n == UINT64_MAX) throw std::length_error("patch output too big");
        v_.resize((size_t)n);
    }
    catch (const std::exception&)   // (bad_alloc, length_error)
    {
        v_.clear();
        v_.shrink_to_fit();
        return nullptr;
    }
    return v_.data();
}

bool Patch_Apply(PatchFormat format, const std::vector<uint8_t>& patch, const uint8_t* source, uint64_t sourceSize,
                 PatchOutput& out, std::string& error, uint64_t maxSize)
{
    switch (format)
    {
    case PatchFormat::Bps: return ApplyBps(patch, source, sourceSize, out, error, maxSize);
    case PatchFormat::Ups: return ApplyUps(patch, source, sourceSize, out, error, maxSize);
    case PatchFormat::Ips: return ApplyIps(patch, source, sourceSize, out, error);
    case PatchFormat::Vcdiff: return ApplyVcdiff(patch, source, sourceSize, out, error, maxSize);
    default: error = "not a patch format this program reads"; return false;
    }
}

bool Patch_Apply(PatchFormat format, const std::vector<uint8_t>& patch, const std::vector<uint8_t>& source,
                 std::vector<uint8_t>& out, std::string& error)
{
    PatchVectorOutput o(out);
    return Patch_Apply(format, patch, source.data(), source.size(), o, error, kPatchMaxFile);
}

bool Patch_MakeVcdiff(const std::vector<uint8_t>& source, const std::vector<uint8_t>& target,
                      const std::string& secondary, std::vector<uint8_t>& out, std::string& error)
{
    int flags = secondary == "djw" ? XD3_SEC_DJW : secondary == "fgk" ? XD3_SEC_FGK : secondary == "lzma" ? XD3_SEC_LZMA : 0;
    // a checksum per window, as the xdelta3 tool writes by default: applying the patch to the
    // wrong file then fails instead of giving a wrong one (xdelta3's in-memory encoder only
    // adds it when asked)
    flags |= XD3_ADLER32;
    uint64_t cap = target.size() * 2 + 1024;
    static const uint8_t empty = 0;
    out.resize(cap);
    uint64_t got = 0;
    int r = xd3_encode_memory(target.empty() ? &empty : target.data(), target.size(),
                              source.empty() ? nullptr : source.data(), source.size(), out.data(), &got, cap, flags);
    if (r)
    {
        error = "xdelta3 could not make the patch (error " + std::to_string(r) + ")";
        out.clear();
        return false;
    }
    out.resize(got);
    return true;
}
