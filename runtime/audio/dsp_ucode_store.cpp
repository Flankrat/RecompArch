// SPDX-License-Identifier: GPL-2.0-or-later
#include "dsp_ucode_store.h"

#include <cstdio>
#include <filesystem>
#include <format>
#include <mutex>
#include <unordered_set>

#include "../ios/disc.h"
#include "../log.h"

namespace
{
// zlib's CRC-32
uint32_t Crc32(const uint8_t* p, uint32_t n)
{
    uint32_t c = 0xFFFFFFFFu;
    for (uint32_t i = 0; i < n; i++)
    {
        c ^= p[i];
        for (int k = 0; k < 8; k++) c = (c >> 1) ^ (0xEDB88320u & (0u - (c & 1)));
    }
    return ~c;
}
}  // namespace

void DspUcode_Save(const uint8_t* bigEndianWords, uint32_t bytes, uint16_t iramWord)
{
    static std::mutex lock;
    static std::unordered_set<uint64_t> saved;   // (this session's, so each is checked once)
    if (!bytes || Disc_DataDir().empty()) return;
    const uint32_t crc = Crc32(bigEndianWords, bytes);
    std::lock_guard g(lock);
    if (!saved.insert((uint64_t)crc << 16 | iramWord).second) return;
    namespace fs = std::filesystem;
    fs::path dir = fs::path(Disc_DataDir()) / "dsp_ucode";
    fs::path file = dir / std::format("{:08x}_{:04x}.bin", crc, iramWord);
    std::error_code ec;
    if (fs::exists(file, ec)) return;
    fs::create_directories(dir, ec);
    if (FILE* f = std::fopen(file.string().c_str(), "wb"))
    {
        std::fwrite(bigEndianWords, 1, bytes, f);
        std::fclose(f);
        LOG_INFO("DSP: microcode {:08x} ({} words at {:04x}) saved for the next build to recompile ({})", crc, bytes / 2,
                 iramWord, file.string());
    }
}
