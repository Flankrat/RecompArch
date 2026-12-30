// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
// The signed file that says what the newest release is (docs/signed-updates.md):
//
//   recomparch-signed-update 1
//   sig <key id> <signature>        (one to eight lines)
//   <empty line>
//   { the manifest, JSON }
//
// The signature is Ed25519 over kSignedPrefix and every byte after the empty line. It is checked
// before the JSON is parsed, so data nobody signed never reaches the JSON parser. Everything
// here works on memory only: no files, no network, no clock (the caller gives the time).
#include <array>
#include <cstdint>
#include <string>
#include <vector>

namespace update
{
constexpr const char* kSignedFileName = "recomparch-update.txt";
constexpr const char* kSignedPrefix = "RecompArch update manifest 1\n";
constexpr size_t kMaxSignedFile = 512 * 1024;   // a larger answer is refused unread

// A public key the program trusts. The spare outranks the main key: only a file signed by a
// spare can retire a main key.
struct PublicKey
{
    std::array<uint8_t, 32> bytes{};
    bool spare = false;
    std::string id;   // KeyId(bytes)
};
// The first 8 bytes of the key's SHA-256, as 16 hex digits
std::string KeyId(const std::array<uint8_t, 32>& key);
// A key from its 64 hex digits; false for anything else
bool KeyFromHex(const std::string& hex, bool spare, PublicKey& out);
// The keys built into this program (update_keys.inc): empty in a build without signed updates
const std::vector<PublicKey>& BuiltInKeys();

struct Address
{
    enum class Kind { GitHub, Static };
    Kind kind = Kind::Static;
    std::string url;   // no / at its end
    bool operator==(const Address&) const = default;
};
// Whether an address may be used: https, a host, nothing odd in it. ("file:" addresses are for
// tests and never accepted from a signed file.)
bool AddressAllowed(const std::string& url);

struct FileRecord
{
    std::string platform;   // "windows-x64", "linux-x86_64", "android-arm64", "macos-arm64" (none released yet)
    std::string kind;       // "list" (the list of files), "zip" (the updater's), "apk", "download"
    std::string name;
    uint64_t size = 0;
    std::string sha256;     // lower-case hex
    uint64_t built = 0;     // when it was packaged (seconds since 1970): a redone release has a later one
};

struct Change
{
    std::string version, notes;
};

struct Manifest
{
    uint64_t sequence = 0;
    std::string version, commit, minimum;
    uint64_t created = 0, expires = 0;   // seconds since 1970
    std::string title, page;
    std::vector<Change> changes;         // newest first
    std::vector<Address> addresses;
    std::vector<FileRecord> files;
    std::vector<std::string> retired;    // key ids

    const FileRecord* Find(const std::string& platform, const std::string& kind) const;
};

// "v1.2.3" -> {1, 2, 3}; prefix: anything may follow ("v1.2.3-5-gabc"). False for anything else.
bool ParseVersion(const std::string& v, std::array<int, 3>& out, bool prefix = false);

enum class Check
{
    Good,
    NotSigned,        // not a signed file at all (an error page, a cut download)
    UnknownKey,       // signed, but by no key this program knows (or only by retired ones)
    WrongSignature,   // names a key we know, but the content isn't what that key signed
    BadContent,       // properly signed, but the manifest makes no sense
};

struct Opened
{
    std::string payload;                // the signed bytes
    std::vector<std::string> signers;   // ids of the keys whose signatures are right
    bool bySpare = false;               // ... one of them a spare
};

// Checks the signatures. One good signature by a known key that isn't retired is enough; a wrong
// one by a known key makes the whole file bad, whatever else it carries.
Check OpenSigned(const std::string& text, const std::vector<PublicKey>& keys, const std::vector<std::string>& retired,
                 Opened& out, std::string& error);
// The manifest from the signed bytes. False (error) when a field is missing, of a wrong type or
// makes no sense.
bool ParseManifest(const std::string& payload, Manifest& out, std::string& error);
// The manifest as the bytes to sign (ParseManifest reads them back)
std::string WriteManifest(const Manifest& m);

struct Signature
{
    std::string keyId;
    std::array<uint8_t, 64> bytes{};
};
// The bytes a signature covers
std::string SignedBytes(const std::string& payload);
std::string WriteSigned(const std::string& payload, const std::vector<Signature>& signatures);

std::string ToHex(const uint8_t* p, size_t n);
bool FromHex(const std::string& hex, uint8_t* out, size_t n);
std::string Sha256Hex(const std::string& data);
}   // namespace update
