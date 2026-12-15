// SPDX-License-Identifier: GPL-2.0-or-later
// MD5 on Windows: the system's CNG (bcrypt) provider.
#include "../md5.h"

#include <cstdio>
#include <memory>
#include <vector>
#include <windows.h>
#include <bcrypt.h>

namespace
{
// A CNG hash object that is destroyed when it goes out of scope.
class CngMd5
{
public:
    CngMd5() { ok = BCryptCreateHash(BCRYPT_MD5_ALG_HANDLE, &h, nullptr, 0, nullptr, 0, 0) >= 0; }
    ~CngMd5()
    {
        if (h) BCryptDestroyHash(h);
    }
    CngMd5(const CngMd5&) = delete;
    CngMd5& operator=(const CngMd5&) = delete;
    // (CNG takes 32-bit lengths: anything longer goes in pieces below 1 GiB; nothing to add for 0 bytes)
    bool Add(const void* data, size_t len)
    {
        const uint8_t* p = (const uint8_t*)data;
        while (len > 0)
        {
            const ULONG piece = (ULONG)(len < 0x40000000 ? len : 0x40000000);
            if (BCryptHashData(h, (PUCHAR)p, piece, 0) < 0) return false;
            p += piece;
            len -= piece;
        }
        return true;
    }
    bool Finish(uint8_t out[16]) { return BCryptFinishHash(h, out, 16, 0) >= 0; }
    bool ok = false;

private:
    BCRYPT_HASH_HANDLE h = nullptr;
};
}   // namespace

bool Md5_Hash(const void* data, size_t len, uint8_t out[16])
{
    CngMd5 md5;
    return md5.ok && md5.Add(data, len) && md5.Finish(out);
}

bool Md5_File(const std::filesystem::path& file, uint8_t out[16])
{
    std::unique_ptr<FILE, int (*)(FILE*)> f(_wfopen(file.c_str(), L"rb"), fclose);
    if (!f) return false;
    CngMd5 md5;
    if (!md5.ok) return false;
    std::vector<uint8_t> buf(1 << 20);
    size_t n;
    while ((n = fread(buf.data(), 1, buf.size(), f.get())) > 0)
        if (!md5.Add(buf.data(), n)) return false;
    return !ferror(f.get()) && md5.Finish(out);
}
