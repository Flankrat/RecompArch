// SPDX-License-Identifier: GPL-3.0-or-later
// SHA-1 on Windows: the system's CNG (bcrypt) provider. impl holds the BCRYPT_HASH_HANDLE
// (null if the provider failed: Ok() is false).
#include "../sha1.h"

#include <windows.h>
#include <bcrypt.h>

// Size of a SHA-1 result in bytes.
static constexpr ULONG digestByteCount = 20;

// A new SHA-1 hash object from the system's ready-made SHA-1 provider handle, or null if CNG refused.
static BCRYPT_HASH_HANDLE CreateSha1HashObject()
{
    BCRYPT_HASH_HANDLE hashObject = nullptr;
    const NTSTATUS status = BCryptCreateHash(BCRYPT_SHA1_ALG_HANDLE, &hashObject, nullptr, 0, nullptr, 0, 0);
    return BCRYPT_SUCCESS(status) ? hashObject : nullptr;
}

Sha1::Sha1() : impl(nullptr)
{
    if (BCRYPT_HASH_HANDLE created = CreateSha1HashObject()) impl = created;
}

Sha1::~Sha1()
{
    if (impl != nullptr) BCryptDestroyHash(impl);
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

void Sha1::Final(uint8_t fingerprint[20])
{
    // (whether finishing worked is not looked at here)
    if (impl != nullptr) BCryptFinishHash(impl, fingerprint, digestByteCount, 0);
}

// One-shot hash that reports every failure (install.cpp relies on it).
bool Sha1_Hash(const void* source, size_t length, uint8_t fingerprint[20])
{
    BCRYPT_HASH_HANDLE hashObject = CreateSha1HashObject();
    if (hashObject == nullptr) return false;
    // every step must succeed; the object is released whatever happened
    const bool succeeded =
        AddToHash(hashObject, source, length) &&
        BCRYPT_SUCCESS(BCryptFinishHash(hashObject, fingerprint, digestByteCount, 0));
    BCryptDestroyHash(hashObject);
    return succeeded;
}
