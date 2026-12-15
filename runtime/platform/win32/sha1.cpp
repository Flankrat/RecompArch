// SPDX-License-Identifier: GPL-2.0-or-later
// SHA-1 on Windows: the system's CNG (bcrypt) provider. impl holds the BCRYPT_HASH_HANDLE
// (null if the provider failed: Ok() is false).
#include "../sha1.h"

#include <windows.h>
#include <bcrypt.h>

Sha1::Sha1() : impl(nullptr)
{
    BCRYPT_HASH_HANDLE h = nullptr;
    if (BCryptCreateHash(BCRYPT_SHA1_ALG_HANDLE, &h, nullptr, 0, nullptr, 0, 0) >= 0) impl = h;
}

Sha1::~Sha1()
{
    if (impl) BCryptDestroyHash(impl);
}

// Feeds len bytes to a CNG hash in pieces below 1 GiB (CNG takes 32-bit lengths); false on failure.
static bool AddToHash(void* hash, const void* data, size_t len)
{
    const UCHAR* p = (const UCHAR*)data;
    while (len > 0)
    {
        const ULONG piece = (ULONG)(len < 0x40000000 ? len : 0x40000000);
        if (BCryptHashData(hash, (PUCHAR)p, piece, 0) < 0) return false;
        p += piece;
        len -= piece;
    }
    return true;
}

void Sha1::Update(const void* data, size_t len)
{
    if (impl) AddToHash(impl, data, len);
}

void Sha1::Final(uint8_t out[20])
{
    if (impl) BCryptFinishHash(impl, out, 20, 0);
}

// One-shot hash that reports every failure (install.cpp relies on it).
bool Sha1_Hash(const void* data, size_t len, uint8_t out[20])
{
    BCRYPT_HASH_HANDLE hash = nullptr;
    if (BCryptCreateHash(BCRYPT_SHA1_ALG_HANDLE, &hash, nullptr, 0, nullptr, 0, 0) < 0) return false;
    const bool ok = AddToHash(hash, data, len) && BCryptFinishHash(hash, out, 20, 0) >= 0;
    BCryptDestroyHash(hash);
    return ok;
}
