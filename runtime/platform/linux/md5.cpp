// SPDX-License-Identifier: GPL-2.0-or-later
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

bool Md5_File(const std::filesystem::path& file, uint8_t out[16])
{
    std::unique_ptr<FILE, int (*)(FILE*)> f(fopen(file.c_str(), "rb"), fclose);
    if (!f) return false;
    md5_state_t state;
    md5_init(&state);
    std::vector<md5_byte_t> buf(1 << 20);
    size_t n;
    while ((n = fread(buf.data(), 1, buf.size(), f.get())) > 0) md5_append(&state, buf.data(), (int)n);
    const bool ok = !ferror(f.get());   // (the loop also ends on a read error)
    md5_finish(&state, out);
    return ok;
}
