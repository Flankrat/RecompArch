// SPDX-License-Identifier: GPL-3.0-or-later
#include "psp_plain.h"
#include "psp_key_session.h"
#include <algorithm>
#include <cstring>
#if RECOMP_PLAYER_KEYS
#include <mutex>
#include "psp_decrypt/psp_key_slots.h"
#include "psp_decrypt/psp_prx_decrypt.h"
#endif

static uint32_t Le32(const PspBytes& b, size_t at) { uint32_t v; std::memcpy(&v, b.data() + at, 4); return v; }

bool PspPlain_IsEncrypted(const PspBytes& f) { return f.size() >= 0x150 && std::memcmp(f.data(), "~PSP", 4) == 0; }
bool PspPlain_IsPlainElf(const PspBytes& f) { return f.size() >= 52 && std::memcmp(f.data(), "\x7f" "ELF", 4) == 0; }

std::string PspPlain_HeaderModuleName(const PspBytes& e)
{
    if (!PspPlain_IsEncrypted(e)) return {};
    const char* p = (const char*)e.data() + 0x0A;
    return std::string(p, strnlen(p, 28));
}
uint32_t PspPlain_HeaderPlainSize(const PspBytes& e) { return PspPlain_IsEncrypted(e) ? Le32(e, 0x28) : 0; }

bool PspPlain_UsableBootBin(const PspBytes& b) { return PspPlain_IsPlainElf(b); }

PspCopyCheck PspPlain_CheckCopy(const PspBytes& encrypted, const PspBytes& copy)
{
    if (PspPlain_IsEncrypted(copy)) return PspCopyCheck::StillEncrypted;
    if (!PspPlain_IsPlainElf(copy)) return PspCopyCheck::NotAProgram;
    // The module's own name stands in its module info inside the program: look for the header's name there
    std::string name = PspPlain_HeaderModuleName(encrypted);
    if (name.empty() || std::search(copy.begin(), copy.end(), name.begin(), name.end()) == copy.end()) return PspCopyCheck::OtherGame;
    if (copy.size() != PspPlain_HeaderPlainSize(encrypted)) return PspCopyCheck::OtherSize;
    return PspCopyCheck::Ok;
}

std::string PspPlain_CopyMessage(PspCopyCheck r, const PspBytes& encrypted)
{
    switch (r)
    {
    case PspCopyCheck::Ok: return {};
    case PspCopyCheck::OtherSize: return "This copy may be from another version of the game. Use it anyway?";
    case PspCopyCheck::StillEncrypted: return "This copy is still encrypted.";
    case PspCopyCheck::NotAProgram: return "This file is damaged.";
    case PspCopyCheck::OtherGame:
    {
        std::string name = PspPlain_HeaderModuleName(encrypted);   // empty when the encrypted file names no module
        return name.empty() ? "This is the program of another game." : "This is the program of another game (not " + name + ").";
    }
    }
    return {};
}

#if RECOMP_PLAYER_KEYS
// The slot buffers are global (the adapted PPSSPP code reads its tables directly), so one decryption at a time:
// PspPlain_Decrypt holds g_lock for its whole run, and g_missing (where psp_key_need lists the missing names) only
// points at that run's list while it holds the lock.
static std::mutex g_lock;
static std::vector<std::string>* g_missing = nullptr;

static void ForSlots(void (*fn)(PspKeySlot&, void*), void* ctx)
{
    size_t n;
    PspKeySlot* s = psp_kirk_slots(&n);
    for (size_t i = 0; i < n; i++) fn(s[i], ctx);
    s = psp_prx_slots(&n);
    for (size_t i = 0; i < n; i++) fn(s[i], ctx);
    s = psp_save_slots(&n);                                    // save data (psp_save_crypt.cpp)
    for (size_t i = 0; i < n; i++) fn(s[i], ctx);
}

extern "C" int psp_key_need(const void* p)
{
    struct Find { const void* p; PspKeySlot* hit; } f{p, nullptr};
    ForSlots([](PspKeySlot& s, void* c) { auto* f = (Find*)c; if (s.buf == f->p) f->hit = &s; }, &f);
    if (!f.hit) return 0;                                      // not one of ours: never happens, refuse rather than use it
    if (f.hit->loaded) return 1;
    if (g_missing && std::find(g_missing->begin(), g_missing->end(), f.hit->name) == g_missing->end()) g_missing->push_back(f.hit->name);
    return 0;
}

static void Wipe(PspKeySlot& s, void*) { volatile uint8_t* b = (volatile uint8_t*)s.buf; for (size_t i = 0; i < s.size; i++) b[i] = 0; s.loaded = 0; }

// Overwrites the stack below the caller, where the decryption's own frames were (copies of values in local arrays
// that the adapted code doesn't wipe itself). noinline so it gets its own frame there; volatile so it isn't dropped.
#if defined(_MSC_VER)
__declspec(noinline)
#else
__attribute__((noinline))
#endif
static void ScrubStack()
{
    volatile uint8_t junk[32 * 1024];
    for (size_t i = 0; i < sizeof(junk); i++) junk[i] = 0;
}

// The same steps as PspPlain_Decrypt's, for the other users of the buffers (psp_key_session.h)
static void Fill(PspKeySlot& s, void* c)
{
    auto* k = (const NamedKeys*)c;
    auto it = k->find(s.name);
    if (it != k->end() && it->second.size() == s.size) { std::memcpy(s.buf, it->second.data(), s.size); s.loaded = 1; }
}
PspKeySession::PspKeySession(const NamedKeys& keys, std::vector<std::string>& missing) : lock_(g_lock)
{
    missing.clear();
    ForSlots(Wipe, nullptr);
    ForSlots(Fill, (void*)&keys);
    g_missing = &missing;
}
PspKeySession::~PspKeySession()
{
    g_missing = nullptr;
    ForSlots(Wipe, nullptr);
    ScrubStack();
}
#endif

PspDecrypt PspPlain_Decrypt(const PspBytes& encrypted, const NamedKeys& keys, PspBytes& plain, std::vector<std::string>& missing)
{
    plain.clear();
    missing.clear();
#if RECOMP_PLAYER_KEYS
    if (!PspPlain_IsEncrypted(encrypted) || encrypted.size() > 0x7fff0000) return PspDecrypt::WrongValues;
    std::lock_guard<std::mutex> one_at_a_time(g_lock);
    // Fill the buffers from the player's values (a value of the wrong size is left out and so counts as missing)
    ForSlots(Wipe, nullptr);
    ForSlots([](PspKeySlot& s, void* c) {
        auto* k = (const NamedKeys*)c;
        auto it = k->find(s.name);
        if (it != k->end() && it->second.size() == s.size) { std::memcpy(s.buf, it->second.data(), s.size); s.loaded = 1; }
    }, (void*)&keys);
    PspBytes in = encrypted;                                   // the decryption works in place on its input
    // The output is exactly the file's size, with no room past it: KIRK is given only the file's own bytes (a signed
    // block's signature covers all of them), kirk_cmd1_fits refuses a block whose data, rounded up to 16 bytes as KIRK
    // reads it, doesn't fit in the file, and that data then always fits in an output of the file's size. (A real file
    // holds its padding to 16 bytes: a file cut to the program's own length is refused. tools/psp_key_test OddLengths.)
    PspBytes out(in.size());
    g_missing = &missing;
    int len = pspDecryptPRX(in.data(), out.data(), (u32)encrypted.size(), (u32)out.size(), nullptr);
    g_missing = nullptr;
    // No value stays in memory after this: the slot buffers are wiped here, KIRK's state and its commands' keys and
    // AES schedules inside the decryption itself, and ScrubStack overwrites what its stack frames left behind
    ForSlots(Wipe, nullptr);                                   // the values, after use
    ScrubStack();
    std::fill(in.begin(), in.end(), 0);
    // The game is the check: an ELF of exactly the length the open header states
    // (checked on the whole buffer before it is cut to len, so a refused result is wiped in full below, not only its
    // first len bytes; IsPlainElf reads only the first 52 bytes, hence len >= 52)
    const bool opened = len >= 52 && (size_t)len <= out.size() && PspPlain_IsPlainElf(out) &&
                        (uint32_t)len == PspPlain_HeaderPlainSize(encrypted);
    if (opened)
    {
        std::fill(out.begin() + len, out.end(), 0);            // the room past the program, before it is cut off
        out.resize(len);
        // Each decryption type looks the tag up before it knows the file is its type, and a few tags stand in both
        // tables: a value an earlier type asked for may not be the one the game uses. It opened, so nothing is missing.
        missing.clear();
        plain = std::move(out);
        return PspDecrypt::Ok;
    }
    std::fill(out.begin(), out.end(), 0);
    if (!missing.empty()) return PspDecrypt::MissingValues;
    return PspDecrypt::WrongValues;
#else
    (void)encrypted; (void)keys;
    return PspDecrypt::NotSupported;
#endif
}

std::string PspPlain_DecryptMessage(PspDecrypt r, const std::vector<std::string>& missing)
{
    std::string names;
    for (auto& n : missing) names += (names.empty() ? "" : ", ") + n;
    switch (r)
    {
    case PspDecrypt::Ok: return {};
    case PspDecrypt::MissingValues: return "This game needs " + std::string(missing.size() == 1 ? "a value that isn't" : "values that aren't") + " in your key file: " + names + ".";
    case PspDecrypt::WrongValues: return "These values don't open this game: one of them is wrong, or the game's file is damaged.";
    case PspDecrypt::NotSupported: return "This PSP game is encrypted, which this version of the program doesn't read.";
    }
    return {};
}

PspOpenResult PspPlain_Open(const PspBytes& program, const PspBytes* bootbin, const PspBytes* copy, bool takeOtherVersion,
                            PspBytes& plain)
{
    PspOpenResult r;
    plain.clear();
    // 1. a plain BOOT.BIN on the disc
    if (bootbin && PspPlain_UsableBootBin(*bootbin))
    {
        plain = *bootbin;
        r.what = PspOpen::Plain;
        return r;
    }
    // a program that isn't encrypted at all needs nothing
    if (!PspPlain_IsEncrypted(program))
    {
        if (PspPlain_IsPlainElf(program)) { plain = program; r.what = PspOpen::Plain; }
        else r.message = "This file is damaged.";   // neither: no PSP program (Refused)
        return r;
    }
    // 2. the player's decrypted copy, checked against the disc's header
    if (copy)
    {
        const PspCopyCheck c = PspPlain_CheckCopy(program, *copy);
        if (c == PspCopyCheck::Ok || (c == PspCopyCheck::OtherSize && takeOtherVersion))
        {
            plain = *copy;
            r.what = PspOpen::Plain;
        }
        else
        {
            r.what = c == PspCopyCheck::OtherSize ? PspOpen::AskOtherVersion : PspOpen::Refused;
            r.message = PspPlain_CopyMessage(c, program);
        }
        return r;
    }
    // 3. the stored key file. Without player keys or without a stored file: the prompt (the copy is offered in both).
    r.what = PspOpen::AskKeyOrCopy;
    const std::string what = "This PSP game";
    KeyBytes text;
    if (!PlayerKey_Supported() || !PlayerKey_Load(PlayerKey::Psp, text))
    {
        PlayerKey_Wipe(text.data(), text.size());
        // "... is encrypted: the PSP key file is needed." (PlayerKey_IsMissingError knows it), or without player keys
        // "... is encrypted, which this version of the program doesn't read."; the copy works in both
        r.message = PlayerKey_NeededError(PlayerKey::Psp, what) + " A decrypted copy of its program works too.";
        return r;
    }
    NamedKeys keys;
    std::string error;
    std::string s(text.begin(), text.end());
    const bool parsed = PlayerKey_ParseNamed(s, keys, error);   // (PlayerKey_Load checked its form already)
    PlayerKey_Wipe(s.data(), s.size());
    PlayerKey_Wipe(text.data(), text.size());
    if (!parsed)
    {
        r.message = error;
        return r;
    }
    const PspDecrypt d = PspPlain_Decrypt(program, keys, plain, r.missing);
    PlayerKey_WipeNamed(keys);
    if (d == PspDecrypt::Ok) r.what = PspOpen::Plain;
    else r.message = PspPlain_DecryptMessage(d, r.missing);
    return r;
}

std::vector<std::pair<std::string, size_t>> PspPlain_KeyNames()
{
    std::vector<std::pair<std::string, size_t>> names;
#if RECOMP_PLAYER_KEYS
    ForSlots([](PspKeySlot& s, void* c) { ((std::vector<std::pair<std::string, size_t>>*)c)->push_back({s.name, s.size}); }, &names);
#endif
    return names;
}

// The PSP key file's check before it is saved (player_key.h PlayerKey_SetValueCheck): every value whose name the
// decryption knows must have that value's size ("The value psp_x has 30 hex digits; it needs 32."), so a mistyped
// value is refused when the file is added, not first at a game. Names it doesn't know are kept (values for later parts).
static bool CheckPspValues(const NamedKeys& values, std::string& error)
{
    for (auto& [name, size] : PspPlain_KeyNames())
        if (values.count(name) && !PlayerKey_CheckNamedSize(values, name, size, error)) return false;
    return true;
}
// Set wherever this file is linked in (the slot it fills is constant-initialised, so the start order doesn't matter)
[[maybe_unused]] static const bool g_pspValueCheckSet = (PlayerKey_SetValueCheck(PlayerKey::Psp, CheckPspValues), true);
