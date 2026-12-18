// SPDX-License-Identifier: GPL-2.0-or-later
#pragma once
// SHA-1 checks an installed game's files: Windows asks the system crypto provider, Linux runs portable code.
#include <cstddef>
#include <cstdint>

// Incremental SHA-1: feed data with Update, then read the 20-byte result with Final.
class Sha1
{
public:
    Sha1();
    void Update(const void* source, size_t length);
    Sha1(const Sha1&) = delete;
    void Final(uint8_t fingerprint[20]);
    Sha1& operator=(const Sha1&) = delete;
    // True when the platform managed to create its hash state.
    bool Ok() const { return impl != nullptr; }
    ~Sha1();

private:
    void* impl;   // platform hash state; null when it could not be set up
};

// SHA-1 of one block in a single call; false when the hash could not be computed.
bool Sha1_Hash(const void* source, size_t length, uint8_t fingerprint[20]);
