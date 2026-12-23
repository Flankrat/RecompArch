// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
// Binary patches a mod brings for a game file (tools/patches.py is the build's twin):
//   .bps   byuu's BPS: checksummed (source, target, patch CRC32), so it refuses another file
//   .ups   byuu's UPS: XOR blocks, checksummed like BPS
//   .ips   IPS: records and runs, no checks (applied to the file it is named after)
//   .xdelta / .vcdiff   VCDIFF (RFC 3284) as xdelta3 writes it, with its secondary
//          compressors (DJW, FGK, LZMA); decoded by the xdelta3 library
// A patch for a disc file is named after it: <file>.<ext> (rel/aaa.rel.bps patches
// files/rel/aaa.rel), runtime/mods/mods.cpp applies those when it builds the overlay.
#include <cstdint>
#include <string>
#include <vector>

enum class PatchFormat { None, Bps, Ups, Ips, Vcdiff };

// The format by the file name's extension (case-insensitive); None if it isn't a patch
// this program reads. Ppf (disc images) and others are None.
PatchFormat Patch_FormatOf(const std::string& fileName);
// The name with the patch extension taken off ("rel/aaa.rel.bps" -> "rel/aaa.rel"), or ""
// if it isn't a patch name.
std::string Patch_TargetName(const std::string& fileName);

// Applies a patch to source. On failure returns false with a short reason in error (made
// for another file, damaged, unsupported VCDIFF feature, not enough memory, ...). For one file of a
// disc: a result of at most kPatchMaxFile bytes.
bool Patch_Apply(PatchFormat format, const std::vector<uint8_t>& patch, const std::vector<uint8_t>& source,
                 std::vector<uint8_t>& out, std::string& error);

// Where a patch writes its result: memory, or a file mapped into memory for whole disc
// images on PCs with little RAM (runtime/mods/file_map.h).
class PatchOutput
{
public:
    virtual ~PatchOutput() = default;
    // Makes the output n bytes long, keeping what it holds (new bytes are zero); its start,
    // or null when there is no room (memory or disk).
    virtual uint8_t* Resize(uint64_t n) = 0;
    virtual uint8_t* Data() = 0;
    virtual uint64_t Size() const = 0;
};

// The error a patch gives when its output didn't fit (memory or disk).
extern const char* const kPatchNoRoom;

// The biggest result of a patch: a file of a disc has a 32-bit size; a whole disc image is at most
// 8.5 GB (a dual-layer Wii disc). A patch says itself how big its result is, and a few bytes can
// stand for any size: more than these is a damaged patch, refused before memory or disk is taken.
constexpr uint64_t kPatchMaxFile = 0xFFFFFFFFull;
constexpr uint64_t kPatchMaxImage = 10ull << 30;

// The output in a vector; null instead of an exception when memory runs out.
class PatchVectorOutput : public PatchOutput
{
public:
    explicit PatchVectorOutput(std::vector<uint8_t>& v) : v_(v) {}
    uint8_t* Resize(uint64_t n) override;
    uint8_t* Data() override { return v_.data(); }
    uint64_t Size() const override { return v_.size(); }

private:
    std::vector<uint8_t>& v_;
};

// The same into any output, from a source anywhere in memory (a mapped file too).
// maxSize: the biggest result it may have.
bool Patch_Apply(PatchFormat format, const std::vector<uint8_t>& patch, const uint8_t* source, uint64_t sourceSize,
                 PatchOutput& out, std::string& error, uint64_t maxSize = kPatchMaxImage);

// Makes a VCDIFF patch with xdelta3 (tests and tools/patches.py's test vectors):
// secondary is "none", "djw", "fgk" or "lzma".
bool Patch_MakeVcdiff(const std::vector<uint8_t>& source, const std::vector<uint8_t>& target,
                      const std::string& secondary, std::vector<uint8_t>& out, std::string& error);

uint32_t Patch_Crc32(const uint8_t* data, uint64_t size);
