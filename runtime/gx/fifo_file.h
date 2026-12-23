// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
// Reading a FIFO recording's records (gx/fifo_record.h; playback, and its test). Recordings are
// shared to show a graphics problem, so the sizes in one are checked before memory is taken.
#include <cstdint>
#include <cstdio>
#include <vector>
#include <zlib.h>
#ifndef _WIN32
#include "../platform/compat.h"
#endif

struct FifoFileRecord
{
    char type = 0;
    uint32_t size = 0;
    std::vector<uint8_t> comp;   // (kept compressed: a long recording is big unpacked)
};

// The most a record unpacks to: far more than any this program writes (RAM comes in 4 MB records,
// a frame's commands are a few MB at most)
constexpr uint32_t kFifoFileMaxRecord = 512u << 20;

// The records from where f is to its end, or to the first that is cut off or damaged: what comes
// before it still plays. Returns the frames they hold.
inline int FifoFile_ReadRecords(FILE* f, std::vector<FifoFileRecord>& records)
{
    const int64_t at = _ftelli64(f);
    _fseeki64(f, 0, SEEK_END);
    int64_t left = _ftelli64(f) - at;
    _fseeki64(f, at, SEEK_SET);
    int frames = 0;
    for (;;)
    {
        FifoFileRecord r;
        uint32_t hdr[2];   // the payload's size, the compressed size
        if (left < 9 || fread(&r.type, 1, 1, f) != 1 || fread(hdr, 4, 2, f) != 2) break;
        left -= 9;
        // (zlib makes at most about 1032 bytes of one: a record that says more is damaged)
        if (hdr[1] > left || hdr[0] > kFifoFileMaxRecord || hdr[0] > (uint64_t)hdr[1] * 1040) break;
        left -= hdr[1];
        r.size = hdr[0];
        r.comp.resize(hdr[1]);
        if (hdr[1] && fread(r.comp.data(), 1, hdr[1], f) != hdr[1]) break;
        frames += r.type == 'F';
        records.push_back(std::move(r));
    }
    return frames;
}

inline bool FifoFile_Unpack(const FifoFileRecord& r, std::vector<uint8_t>& out)
{
    out.resize(r.size);
    if (!r.size) return true;
    uLongf n = r.size;
    return uncompress(out.data(), &n, r.comp.data(), (uLong)r.comp.size()) == Z_OK && n == r.size;
}
