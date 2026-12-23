// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
// The owner's side of signed updates (docs/signed-updates.md): the private key's file and signing.
// Never part of the program players get: only tools/update_sign and tools/update_test link it.
#include "update/manifest.h"

#include <filesystem>
#include <string>

namespace signing
{
// A private key in memory; wiped when it goes
struct PrivateKey
{
    std::array<uint8_t, 64> secret{};
    std::array<uint8_t, 32> publicKey{};
    bool spare = false;
    PrivateKey() = default;
    PrivateKey(const PrivateKey&) = delete;
    PrivateKey& operator=(const PrivateKey&) = delete;
    ~PrivateKey();
    std::string Id() const { return update::KeyId(publicKey); }
};

// How hard guessing the passphrase is made: memory in KiB and passes of Argon2id. The default
// takes about a second and 256 MB; tests use less.
struct Cost
{
    uint32_t kib = 256 * 1024;
    uint32_t passes = 3;
};

// Random bytes from the operating system; ends the program when it has none
void Random(uint8_t* p, size_t n);
// A new key
void NewKey(bool spare, PrivateKey& out);
// The key as the text of its file: the public part readable, the private part encrypted with
// the passphrase (Argon2id, XChaCha20-Poly1305)
std::string WriteKeyFile(const PrivateKey& key, const std::string& passphrase, const Cost& cost = {});
// What anyone can read in a key file
struct KeyFileInfo
{
    std::string publicHex;
    bool spare = false;
};
bool ReadKeyInfo(const std::string& text, KeyFileInfo& out, std::string& error);
// The private key; false for a wrong passphrase or a damaged file
bool OpenKeyFile(const std::string& text, const std::string& passphrase, PrivateKey& out, std::string& error);

update::Signature Sign(const std::string& payload, const PrivateKey& key);
}   // namespace signing
