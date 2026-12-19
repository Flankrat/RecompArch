// SPDX-License-Identifier: GPL-3.0-or-later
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

bool Md5_File(const std::filesystem::path& location, uint8_t fingerprint[16])
{
    // the holder closes the stream whichever way the function is left
    auto closeFile = [](FILE* stream) { std::fclose(stream); };
    std::unique_ptr<FILE, decltype(closeFile)> input(_wfopen(location.native().c_str(), L"rb"), closeFile);
    if (!input) return false;

    CngMd5 hasher;
    if (!hasher.ok) return false;
    constexpr size_t chunkBytes = size_t{ 1 } << 20;
    std::vector<uint8_t> chunk(chunkBytes);
    for (;;)
    {
        const size_t readCount = std::fread(chunk.data(), 1, chunkBytes, input.get());
        if (readCount != 0 && !hasher.Add(chunk.data(), readCount)) return false;
        if (readCount < chunkBytes) break;   // end of file or a failed read
    }
    if (std::ferror(input.get()) != 0) return false;
    return hasher.Finish(fingerprint);
}
