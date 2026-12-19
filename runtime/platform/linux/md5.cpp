// SPDX-License-Identifier: GPL-3.0-or-later
// MD5 (RFC 1321) for Linux and Android: L. Peter Deutsch's md5.c, which rcheevos already carries
// (src/rhash/md5.c in the rcheevos commit pinned by cmake/rcheevos.cmake, v12.5.0) and the
// build links as recomp_rcheevos. This file only feeds it; it holds no MD5 code of its own.
#include "../md5.h"

#include <rhash/md5.h>

#include <cstdio>
#include <memory>
#include <vector>

bool Md5_Hash(const void* data, size_t len, uint8_t out[16])
{
    md5_state_t state;
    md5_init(&state);
    // (md5_append takes an int: feed it in pieces)
    const md5_byte_t* p = (const md5_byte_t*)data;
    while (len > 0)
    {
        const int n = (int)(len < (1u << 30) ? len : (1u << 30));
        md5_append(&state, p, n);
        p += n;
        len -= n;
    }
    md5_finish(&state, out);
    return true;
}

bool Md5_File(const std::filesystem::path& location, uint8_t fingerprint[16])
{
    // the stream is closed by the holder on every return path
    auto closeFile = [](FILE* stream) { std::fclose(stream); };
    std::unique_ptr<FILE, decltype(closeFile)> input(std::fopen(location.native().c_str(), "rb"), closeFile);
    if (!input) return false;

    md5_state_t running;
    md5_init(&running);
    constexpr size_t chunkBytes = size_t{ 1 } << 20;
    std::vector<md5_byte_t> chunk(chunkBytes);
    for (;;)
    {
        const size_t readCount = std::fread(chunk.data(), 1, chunkBytes, input.get());
        if (readCount != 0) md5_append(&running, chunk.data(), static_cast<int>(readCount));
        if (readCount < chunkBytes) break;   // end of file or a failed read
    }
    const bool readError = std::ferror(input.get()) != 0;
    md5_finish(&running, fingerprint);   // the digest is written even after a failed read
    return !readError;
}
