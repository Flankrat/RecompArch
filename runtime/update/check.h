// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
// Finding the newest release through signed update files (manifest.h), from any of several
// addresses: which answer is believed, what is remembered between checks, and whether the
// release is newer than this program. Used by the hub (ui/updater.cpp) and the Android app
// (platform/android/update_jni.cpp); the rules are in docs/signed-updates.md.
#include "manifest.h"

#include <filesystem>
#include <functional>

namespace update
{
// this program's name in a manifest's list of files
#if defined(__ANDROID__)
constexpr const char* kPlatform = "android-arm64";
#elif defined(_WIN32)
constexpr const char* kPlatform = "windows-x64";
#elif defined(__APPLE__)
constexpr const char* kPlatform = "macos-arm64";   // (no release has files for it yet: a newer one is only named, with its page)
#else
constexpr const char* kPlatform = "linux-x86_64";
#endif

// Where every version looks, also when nothing is remembered yet
std::vector<Address> BuiltInAddresses();

// What is remembered between checks (update_state.json beside the program)
struct State
{
    uint64_t sequence = 0;              // of the newest file accepted
    std::string hash;                   // SHA-256 of its signed bytes
    std::string minimum;                // the highest "smallest allowed version" seen
    std::vector<std::string> signers;   // the keys that file was signed with
    std::vector<std::string> retired;   // main keys a spare has retired: for good
    std::vector<Address> addresses;     // where to look, from that file
    uint64_t askedAll = 0;              // when every address was last asked (and one answered)
};
// A missing or damaged file gives an empty state (then only the program's own version protects
// from older releases)
State LoadState(const std::filesystem::path& file);
bool SaveState(const std::filesystem::path& file, const State& state);

// What one address said
struct Answer
{
    Address address;
    bool reached = false;
    std::string text;    // the signed file
    std::string error;   // why it wasn't reached
};

enum class Outcome
{
    Good,          // manifest is the newest release's
    Unreachable,   // no address answered
    NotTrusted,    // answers, but none properly signed
    Old,           // only older files than one already accepted: replayed
    Expired,       // properly signed, but no longer valid
    Conflict,      // two different files signed under the same number
};

struct Decision
{
    Outcome outcome = Outcome::Unreachable;
    Manifest manifest;                // Good and Expired
    std::vector<Address> addresses;   // Good: where its files may be, the address that had it first
    std::string message;              // what to tell the player, unless Good
    std::vector<std::string> notes;   // for the log: what was wrong with which address
    State state;                      // to be remembered
};

// Which of the answers to believe. now: seconds since 1970.
Decision Decide(const std::vector<Answer>& answers, const std::vector<PublicKey>& keys, const State& state, uint64_t now);

// Downloads a small file into memory; false with an error
using FetchFn = std::function<bool(const std::string& url, std::string& body, std::string& error)>;

// Asks the addresses in order. It stops at the first good answer, except when all is set or
// the last time every address was asked is over a week ago: then an address that shows
// only old news is noticed.
Decision AskAddresses(const std::vector<Address>& addresses, const std::vector<PublicKey>& keys, const State& state, uint64_t now,
                      bool all, const FetchFn& fetch);
// The remembered addresses, then the built-in ones not among them
std::vector<Address> AddressesFor(const State& state);

// Where a release's file is at an address
std::string FileUrl(const Address& address, const std::string& version, const std::string& name);

enum class Offer
{
    None,
    Newer,
    Rebuilt,   // the same version, packaged again later
};
// ourBuilt: when this program was packaged (0: not known, then a different commit counts)
Offer OfferFor(const Manifest& m, const std::string& ourVersion, const std::string& ourCommit, uint64_t ourBuilt);
// What changed since ourVersion, newest first
std::string ChangesSince(const Manifest& m, const std::string& ourVersion);
}   // namespace update
