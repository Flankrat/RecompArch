// SPDX-License-Identifier: GPL-3.0-or-later
// RecompArch: libkirk's SHA-1 calls (SHA1.h) on top of the program's own SHA-1 (runtime/platform/sha1.h).
#include "SHA1.h"
#include "../../../../platform/sha1.h"
#include <cstring>
#include <new>

extern "C" void SHAInit(SHA_CTX* ctx)
{
    ctx->impl = new (std::nothrow) Sha1();
}

extern "C" void SHAUpdate(SHA_CTX* ctx, const unsigned char* buffer, int count)
{
    auto* h = static_cast<Sha1*>(ctx->impl);
    if (h && h->Ok() && count > 0) h->Update(buffer, (size_t)count);
}

extern "C" void SHAFinal(unsigned char* output, SHA_CTX* ctx)
{
    auto* h = static_cast<Sha1*>(ctx->impl);
    std::memset(output, 0, 20);   // a hash that could not be made compares unequal to any stored one
    if (h && h->Ok()) h->Final(output);
    delete h;
    ctx->impl = nullptr;
}
