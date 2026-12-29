// SPDX-License-Identifier: GPL-3.0-or-later
// The private key's file and signing (signing.h).
#include "signing.h"

#include <monocypher-ed25519.h>
#include <monocypher.h>

#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <memory>
#include <sstream>
#include <vector>
#ifdef _WIN32
#include <windows.h>
#include <bcrypt.h>
#elif defined(__APPLE__)
#include <stdlib.h>
#else
#include <sys/random.h>
#endif

namespace signing
{
namespace
{
constexpr const char* kFirstLine = "recomparch-update-key 1";

struct File
{
    bool spare = false;
    std::string publicHex;
    Cost cost;
    uint8_t salt[16], nonce[24], mac[16], sealed[32];
};

// what the encryption also vouches for, so nobody can swap the readable lines
std::string Readable(const File& f)
{
    return std::string(kFirstLine) + "\nkind " + (f.spare ? "spare" : "main") + "\npublic " + f.publicHex + "\n";
}

// The key the passphrase stands for
bool Derive(const std::string& passphrase, const File& f, uint8_t out[32])
{
    // (Argon2 works in blocks of 1 KiB; malloc, so too little memory is an answer, not an exception)
    std::unique_ptr<void, void (*)(void*)> work(std::malloc((size_t)f.cost.kib * 1024), std::free);
    if (!work) return false;
    crypto_argon2_config config{ CRYPTO_ARGON2_ID, f.cost.kib, f.cost.passes, 1 };
    crypto_argon2_inputs inputs{ (const uint8_t*)passphrase.data(), f.salt, (uint32_t)passphrase.size(), sizeof(f.salt) };
    crypto_argon2(out, 32, work.get(), config, inputs, crypto_argon2_no_extras);
    return true;
}

bool Parse(const std::string& text, File& f, std::string& error)
{
    error = "this isn't a RecompArch update key file, or it is damaged";
    std::istringstream in(text);
    std::string line, word, kind, salt, nonce, mac, sealed;
    if (!std::getline(in, line)) return false;
    if (!line.empty() && line.back() == '\r') line.pop_back();
    if (line != kFirstLine) return false;
    if (!(in >> word >> kind) || word != "kind" || (kind != "main" && kind != "spare")) return false;
    if (!(in >> word >> f.publicHex) || word != "public") return false;
    if (!(in >> word >> f.cost.kib >> f.cost.passes) || word != "argon2id") return false;
    if (!(in >> word >> salt) || word != "salt" || !update::FromHex(salt, f.salt, sizeof(f.salt))) return false;
    if (!(in >> word >> nonce) || word != "nonce" || !update::FromHex(nonce, f.nonce, sizeof(f.nonce))) return false;
    if (!(in >> word >> mac) || word != "mac" || !update::FromHex(mac, f.mac, sizeof(f.mac))) return false;
    if (!(in >> word >> sealed) || word != "sealed" || !update::FromHex(sealed, f.sealed, sizeof(f.sealed))) return false;
    f.spare = kind == "spare";
    update::PublicKey k;
    if (!update::KeyFromHex(f.publicHex, f.spare, k)) return false;
    // (Argon2 needs 8 blocks; more than 4 GB or 100 passes is no file of ours)
    if (f.cost.kib < 8 || f.cost.kib > 4u << 20 || f.cost.passes < 1 || f.cost.passes > 100) return false;
    error.clear();
    return true;
}
}   // namespace

PrivateKey::~PrivateKey() { crypto_wipe(secret.data(), secret.size()); }

void Random(uint8_t* p, size_t n)
{
#ifdef _WIN32
    const bool ok = BCryptGenRandom(nullptr, p, (ULONG)n, BCRYPT_USE_SYSTEM_PREFERRED_RNG) >= 0;
#elif defined(__APPLE__)
    arc4random_buf(p, n);   // (macOS has no getrandom; this one can't fail)
    const bool ok = true;
#else
    const bool ok = getrandom(p, n, 0) == (ssize_t)n;
#endif
    if (ok) return;
    std::fprintf(stderr, "the operating system gave no random numbers\n");
    std::abort();
}

void NewKey(bool spare, PrivateKey& out)
{
    uint8_t seed[32];
    Random(seed, sizeof(seed));
    crypto_ed25519_key_pair(out.secret.data(), out.publicKey.data(), seed);   // (wipes the seed)
    out.spare = spare;
}

std::string WriteKeyFile(const PrivateKey& key, const std::string& passphrase, const Cost& cost)
{
    File f;
    f.spare = key.spare;
    f.publicHex = update::ToHex(key.publicKey.data(), key.publicKey.size());
    f.cost = cost;
    Random(f.salt, sizeof(f.salt));
    Random(f.nonce, sizeof(f.nonce));
    uint8_t lock[32];
    if (!Derive(passphrase, f, lock)) return {};
    const std::string head = Readable(f);
    // (an Ed25519 secret key is its 32-byte seed, then the public key: the seed is all there is to keep)
    crypto_aead_lock(f.sealed, f.mac, lock, f.nonce, (const uint8_t*)head.data(), head.size(), key.secret.data(), 32);
    crypto_wipe(lock, sizeof(lock));
    return head + "argon2id " + std::to_string(cost.kib) + " " + std::to_string(cost.passes) + "\nsalt " +
           update::ToHex(f.salt, sizeof(f.salt)) + "\nnonce " + update::ToHex(f.nonce, sizeof(f.nonce)) + "\nmac " +
           update::ToHex(f.mac, sizeof(f.mac)) + "\nsealed " + update::ToHex(f.sealed, sizeof(f.sealed)) + "\n";
}

bool ReadKeyInfo(const std::string& text, KeyFileInfo& out, std::string& error)
{
    File f;
    if (!Parse(text, f, error)) return false;
    out = { f.publicHex, f.spare };
    return true;
}

bool OpenKeyFile(const std::string& text, const std::string& passphrase, PrivateKey& out, std::string& error)
{
    File f;
    if (!Parse(text, f, error)) return false;
    uint8_t lock[32], seed[32];
    if (!Derive(passphrase, f, lock))
    {
        error = "not enough free memory to open the key";
        return false;
    }
    const std::string head = Readable(f);
    const int bad = crypto_aead_unlock(seed, f.mac, lock, f.nonce, (const uint8_t*)head.data(), head.size(), f.sealed, sizeof(f.sealed));
    crypto_wipe(lock, sizeof(lock));
    if (bad)
    {
        error = "wrong passphrase (or the key file is damaged)";
        return false;
    }
    crypto_ed25519_key_pair(out.secret.data(), out.publicKey.data(), seed);
    out.spare = f.spare;
    if (update::ToHex(out.publicKey.data(), out.publicKey.size()) == f.publicHex) return true;
    error = "the key file's two parts don't belong together";
    return false;
}

update::Signature Sign(const std::string& payload, const PrivateKey& key)
{
    update::Signature s;
    s.keyId = key.Id();
    const std::string covered = update::SignedBytes(payload);
    crypto_ed25519_sign(s.bytes.data(), key.secret.data(), (const uint8_t*)covered.data(), covered.size());
    return s;
}
}   // namespace signing
